/*
 * jce_h264_decode.c  OpenH264-backed H.264 decoder.
 *
 * ┌─────────────────────────────────────────────────────────────┐
 * │ ⚠ PATENT NOTICE — H.264 / AVC                               │
 * │ H.264 is covered by patents in the MPEG-LA AVC pool.        │
 * │ Cisco's OpenH264 includes a binary distribution where Cisco │
 * │ pays royalties on behalf of the user, but only when shipped │
 * │ as the official Cisco binary. Re-compiled OpenH264 (which   │
 * │ is what we link statically here) DOES NOT inherit that      │
 * │ coverage and may require licenses for distribution.         │
 * │                                                             │
 * │ Prefer the royalty-free AV1 path (jce_av1_decode.h) for     │
 * │ NEW assets. This loader is retained ONLY to import legacy   │
 * │ H.264 content and SHOULD NOT be the default cooker output.  │
 * └─────────────────────────────────────────────────────────────┘
 *
 * - Parses the avcC box to extract SPS/PPS NAL units.
 * - Converts AVCC-formatted samples to Annex B on the fly.
 * - Feeds Annex B NALs to OpenH264 ISVCDecoder.
 * - Converts I420 output to packed RGBA8.
 */

#include "jce_h264_decode.h"

#ifdef JCE_ENABLE_PATENTED_CODECS

#include <jce/os/core/jce_log.h>

#include "jce_yuv_convert.h"
#include "jce_h264_planes.h"
#include "jce_h264_resync.h"
#include "os/core/jce_memory.h"

#include <string.h>
#include <wels/codec_api.h>
#include <wels/codec_def.h>

#define LOG_TAG "jce_h264"

/* ── avcC → Annex B helper ────────────────────────────────────────── */

static const uint8_t k_start_code[4] = {0, 0, 0, 1};

/* Read a big-endian length of |len_size| bytes from |p|. */
static uint32_t read_be(const uint8_t *p, uint8_t len_size)
{
    uint32_t v = 0;
    for (uint8_t i = 0; i < len_size; ++i)
        v = (v << 8) | p[i];
    return v;
}

/* Convert AVCC-formatted sample data to Annex B (start-code prefixed).
 * Writes into |dst| which must be at least |src_bytes + overhead| bytes.
 * Returns total bytes written, or 0 on failure. */
static uint32_t avcc_to_annexb(const uint8_t *src, uint32_t src_bytes,
                               uint8_t nal_length_size,
                               uint8_t *dst, uint32_t dst_cap)
{
    uint32_t pos = 0;
    uint32_t out = 0;

    if (!src || !dst || nal_length_size < 1 || nal_length_size > 4)
        return 0;

    while (src_bytes - pos >= nal_length_size) {
        uint32_t nal_len = read_be(src + pos, nal_length_size);
        pos += nal_length_size;

        /* Never feed a partially parsed / truncated AU into OpenH264. */
        if (nal_len == 0u || nal_len > src_bytes - pos)
            return 0;
        if (out > dst_cap || dst_cap - out < 4u ||
            nal_len > dst_cap - out - 4u)
            return 0;

        memcpy(dst + out, k_start_code, 4);
        out += 4;
        memcpy(dst + out, src + pos, nal_len);
        out += nal_len;
        pos += nal_len;
    }
    return pos == src_bytes ? out : 0u;
}

/* ── Decoder struct ───────────────────────────────────────────────── */

struct JceH264Decoder {
    bool draining;
    bool yuv_output;
    JceH264Planes planes, pending_planes;
    ISVCDecoder *svc;

    uint8_t  *annexb_buf;     /* reusable conversion buffer */
    uint32_t  annexb_cap;

    uint8_t  *rgba_buf;       /* output RGBA frame */
    uint32_t  rgba_cap;
    uint32_t  last_w;
    uint32_t  last_h;

    /* SPS/PPS in Annex B form (fed to decoder at init and after flush). */
    uint8_t  *param_sets;
    uint32_t  param_sets_len;

    uint32_t  decode_calls;   /* diagnostic counter */
    bool      codec_usable;   /* reset failure must stop decode */
    bool      awaiting_idr;   /* lost parameters/references: skip inter frames */
    uint32_t  resync_dropped; /* AU count, saturating */
    uint32_t  resync_attempts;
    bool      awaiting_recovery_picture;  /* IDR submit != decoded picture */
    uint32_t  recovery_empty_packets;

    /* Legacy pending storage retained for the existing wrapper API.
     * NoDelay emits frames directly; delayed EOF output comes from
     * FlushFrame, not an eager per-access-unit NULL drain. */
    uint8_t  *pending_rgba;
    uint32_t  pending_cap;
    uint32_t  pending_w;
    uint32_t  pending_h;
    bool      has_pending;
    uint64_t  input_timestamp, output_timestamp, pending_timestamp;
};

/* Parse avcC blob, extract SPS/PPS NAL units as Annex B.
 * Returns malloc'd buffer + length, or NULL on failure. */
static uint8_t *parse_avcc_params(const uint8_t *avcc, uint32_t avcc_bytes,
                                  uint32_t *out_len)
{
    uint32_t cap, pos, out;
    uint8_t *buf;
    uint8_t num_sps, num_pps;
    int i;

    *out_len = 0;
    if (!avcc || avcc_bytes < 7) return NULL;

    /* avcc[0] = configurationVersion (must be 1)
     * avcc[5] bits[4:0] = numSPS
     * then SPS entries, then numPPS, then PPS entries. */
    if (avcc[0] != 1) return NULL;

    num_sps = avcc[5] & 0x1Fu;
    pos = 6;

    /* Estimate upper bound for output buffer. */
    cap = avcc_bytes + (uint32_t)(num_sps + 32) * 4;
    buf = (uint8_t *)JCE_MALLOC(cap);
    if (!buf) return NULL;
    out = 0;

    /* SPS entries. */
    for (i = 0; i < (int)num_sps; ++i) {
        uint16_t nal_len;
        if (pos + 2 > avcc_bytes) { JCE_FREE(buf); return NULL; }
        nal_len = (uint16_t)((avcc[pos] << 8) | avcc[pos + 1]);
        pos += 2;
        if (pos + nal_len > avcc_bytes) { JCE_FREE(buf); return NULL; }
        if (out + 4 + nal_len > cap) {
            cap = (out + 4 + nal_len) * 2;
            uint8_t *tmp = (uint8_t *)JCE_REALLOC(buf, cap);
            if (!tmp) { JCE_FREE(buf); return NULL; }
            buf = tmp;
        }
        memcpy(buf + out, k_start_code, 4); out += 4;
        memcpy(buf + out, avcc + pos, nal_len); out += nal_len;
        pos += nal_len;
    }

    /* PPS count. */
    if (pos >= avcc_bytes) { JCE_FREE(buf); return NULL; }
    num_pps = avcc[pos]; pos++;

    for (i = 0; i < (int)num_pps; ++i) {
        uint16_t nal_len;
        if (pos + 2 > avcc_bytes) { JCE_FREE(buf); return NULL; }
        nal_len = (uint16_t)((avcc[pos] << 8) | avcc[pos + 1]);
        pos += 2;
        if (pos + nal_len > avcc_bytes) { JCE_FREE(buf); return NULL; }
        if (out + 4 + nal_len > cap) {
            cap = (out + 4 + nal_len) * 2;
            uint8_t *tmp = (uint8_t *)JCE_REALLOC(buf, cap);
            if (!tmp) { JCE_FREE(buf); return NULL; }
            buf = tmp;
        }
        memcpy(buf + out, k_start_code, 4); out += 4;
        memcpy(buf + out, avcc + pos, nal_len); out += nal_len;
        pos += nal_len;
    }

    *out_len = out;
    return buf;
}

/* Reset after seek or lost parameter sets. A damaged predicted picture cannot
 * be resumed without its reference chain; the caller first locates an IDR AU.
 * The same SPS/PPS are re-injected from avcC (in-band sets remain supported). */
static bool h264_reset_and_seed(JceH264Decoder *dec)
{
    if (!dec || !dec->svc) return false;
    dec->codec_usable = false;
    dec->draining = false;
    dec->has_pending = false;
    dec->planes.valid = dec->pending_planes.valid = false;
    (*dec->svc)->Uninitialize(dec->svc);

    SDecodingParam param;
    memset(&param, 0, sizeof(param));
    param.sVideoProperty.eVideoBsType = VIDEO_BITSTREAM_AVC;
    param.eEcActiveIdc = ERROR_CON_FRAME_COPY;
    if ((*dec->svc)->Initialize(dec->svc, &param) != 0) return false;

    {
        int log_level = WELS_LOG_QUIET;
        (*dec->svc)->SetOption(dec->svc, DECODER_OPTION_TRACE_LEVEL, &log_level);
    }
    if (dec->param_sets && dec->param_sets_len) {
        SBufferInfo info;
        uint8_t *yuv[3] = {0};
        DECODING_STATE ds;
        memset(&info, 0, sizeof(info));
        ds = (*dec->svc)->DecodeFrameNoDelay(dec->svc, dec->param_sets,
                                             (int)dec->param_sets_len,
                                             yuv, &info);
        if (ds & (dsInvalidArgument | dsInitialOptExpected | dsOutOfMemory))
            return false;
    }
    dec->codec_usable = true;
    return true;
}

/* ── Public API ───────────────────────────────────────────────────── */

JceH264Decoder *jce_h264_decoder_open(const void *avcc,
                                      uint32_t avcc_bytes)
{
    JceH264Decoder *dec;
    SDecodingParam param;

    if (!avcc || avcc_bytes < 7) return NULL;

    dec = (JceH264Decoder *)JCE_CALLOC(1, sizeof(*dec));
    if (!dec) return NULL;

    if (WelsCreateDecoder(&dec->svc) != 0 || !dec->svc) {
        JCE_FREE(dec);
        return NULL;
    }

    memset(&param, 0, sizeof(param));
    param.sVideoProperty.eVideoBsType = VIDEO_BITSTREAM_AVC;
    param.eEcActiveIdc = ERROR_CON_FRAME_COPY;

    if ((*dec->svc)->Initialize(dec->svc, &param) != 0) {
        WelsDestroyDecoder(dec->svc);
        JCE_FREE(dec);
        return NULL;
    }
    dec->codec_usable = true;

    /* Suppress verbose B-frame warnings from OpenH264's internal logging.
     * B-Slice reference-loss warnings are expected for streams with B-frames
     * and do not prevent successful decode of I/P frames. */
    {
        int log_level = WELS_LOG_QUIET;
        (*dec->svc)->SetOption(dec->svc, DECODER_OPTION_TRACE_LEVEL, &log_level);
    }

    /* Parse avcC → Annex B parameter sets and feed to decoder.
     * Use DecodeFrameNoDelay for SPS/PPS so they are synchronously
     * processed (DecodeFrame2's pipeline delay would leave them
     * "pending" and cause dsNoParamSets on the next frame). */
    dec->param_sets = parse_avcc_params((const uint8_t *)avcc,
                                        avcc_bytes, &dec->param_sets_len);
    if (dec->param_sets && dec->param_sets_len > 0) {
        SBufferInfo info;
        uint8_t *yuv[3] = {0};
        DECODING_STATE ds;
        memset(&info, 0, sizeof(info));
        ds = (*dec->svc)->DecodeFrameNoDelay(dec->svc,
                                             dec->param_sets,
                                             (int)dec->param_sets_len,
                                             yuv, &info);
        LOG_INFO(LOG_TAG, "SPS/PPS feed: %u bytes, ds=0x%X, bufStatus=%d",
                 dec->param_sets_len, (unsigned)ds, info.iBufferStatus);
    } else {
        LOG_WARN(LOG_TAG, "parse_avcc_params failed: avcc_bytes=%u", avcc_bytes);
    }

    return dec;
}

bool jce_h264_decode_frame(JceH264Decoder *dec,
                           const void *avcc_sample,
                           uint32_t sample_bytes,
                           uint8_t nal_length_size,
                           const uint8_t **out_rgba,
                           uint32_t *out_width,
                           uint32_t *out_height)
{
    uint32_t annexb_need;
    uint32_t annexb_len;
    SBufferInfo buf_info;
    uint8_t *yuv[3] = {0};
    DECODING_STATE ds;

    if (!dec || !dec->svc || !dec->codec_usable || !avcc_sample || sample_bytes == 0 ||
        (nal_length_size != 1 && nal_length_size != 2 && nal_length_size != 4))
        return false;

    dec->planes.valid = false;
    dec->decode_calls++;
    const bool is_idr = jce_h264_avcc_sample_contains_idr(
        avcc_sample, sample_bytes, nal_length_size);
    bool seeded_this_packet = false;

    /* Once SPS/PPS state is lost, inter pictures have no complete reference
     * chain. Wait for an actual IDR and restart the decoder at that boundary.
     * Non-IDR AUs are skipped without retrying/logging every video frame. */
    if (dec->awaiting_idr) {
        if (!is_idr) {
            if (dec->resync_dropped != UINT32_MAX) ++dec->resync_dropped;
            return false;
        }
        ++dec->resync_attempts;
        if (!h264_reset_and_seed(dec)) {
            LOG_WARN(LOG_TAG, "H.264 recovery failed: decoder reinitialization; decode stopped");
            return false;
        }
        seeded_this_packet = true;
    }

    /* Ensure Annex B buffer is large enough.
     * Worst case: each NAL adds 4 start-code bytes. */
    {
        uint64_t need64 = (uint64_t)sample_bytes +
            (((uint64_t)sample_bytes / nal_length_size + 1u) * 4u);
        if (need64 > UINT32_MAX) return false;
        annexb_need = (uint32_t)need64;
    }
    if (annexb_need > dec->annexb_cap) {
        JCE_FREE(dec->annexb_buf);
        dec->annexb_cap = annexb_need;
        dec->annexb_buf = (uint8_t *)JCE_MALLOC(dec->annexb_cap);
        if (!dec->annexb_buf) { dec->annexb_cap = 0; return false; }
    }

    annexb_len = avcc_to_annexb((const uint8_t *)avcc_sample, sample_bytes,
                                nal_length_size,
                                dec->annexb_buf, dec->annexb_cap);
    if (annexb_len == 0) {
        LOG_WARN(LOG_TAG, "avcc_to_annexb failed: sample_bytes=%u nal_len_size=%u",
                 sample_bytes, (unsigned)nal_length_size);
        return false;
    }

    /* Log first few decode calls for diagnostics. */
    if (dec->decode_calls <= 5) {
        const uint8_t *p = dec->annexb_buf;
        LOG_INFO(LOG_TAG, "decode[%u]: avcc=%u annexb=%u first8=[%02X %02X %02X %02X %02X %02X %02X %02X]",
                 dec->decode_calls, sample_bytes, annexb_len,
                 annexb_len > 0 ? p[0] : 0, annexb_len > 1 ? p[1] : 0,
                 annexb_len > 2 ? p[2] : 0, annexb_len > 3 ? p[3] : 0,
                 annexb_len > 4 ? p[4] : 0, annexb_len > 5 ? p[5] : 0,
                 annexb_len > 6 ? p[6] : 0, annexb_len > 7 ? p[7] : 0);
    }

    /* Decode one complete MP4 access unit through OpenH264's supported
     * NoDelay entrypoint (which handles B-frame completion/reordering).
     * Do not add a separate unconditional NULL-input DecodeFrame2 after
     * this call. FlushFrame is used only for the actual end of stream.
     * See the OpenH264 API usage example and FFmpeg's OpenH264 adapter. */

    /* Submit complete AU. An IDR with missing parameter sets may be
     * retried once after reset, never in an unbounded loop. */
h264_feed_packet:
    memset(yuv, 0, sizeof(yuv));
    memset(&buf_info, 0, sizeof(buf_info));
    buf_info.uiInBsTimeStamp = dec->input_timestamp;
    ds = (*dec->svc)->DecodeFrameNoDelay(dec->svc,
                                          dec->annexb_buf,
                                          (int)annexb_len,
                                          yuv, &buf_info);

    if (dec->decode_calls <= 5) {
        LOG_INFO(LOG_TAG, "decode[%u]: feed ds=0x%X bufStatus=%d",
                 dec->decode_calls, (unsigned)ds, buf_info.iBufferStatus);
    }

    if (ds & dsNoParamSets) {
        /* If the failing AU itself is random-access, first try that same
         * IDR with a fresh codec + the avcC SPS/PPS. Only one retry. */
        if (is_idr && !seeded_this_packet) {
            ++dec->resync_attempts;
            if (!h264_reset_and_seed(dec)) {
                LOG_WARN(LOG_TAG, "H.264 recovery failed: decoder reinitialization; decode stopped");
                return false;
            }
            seeded_this_packet = true;
            goto h264_feed_packet;
        }
        if (!dec->awaiting_idr) {
            dec->awaiting_idr = true;
            dec->resync_dropped = 1u;
            LOG_WARN(LOG_TAG,
                "H.264 lost parameter-set state (ds=0x%X call=%u); waiting for IDR resync",
                (unsigned)ds, dec->decode_calls);
        } else if (is_idr &&
                   (dec->resync_attempts <= 3u || (dec->resync_attempts % 32u) == 0u)) {
            LOG_WARN(LOG_TAG,
                "H.264 IDR resync still pending (attempt=%u skipped=%u ds=0x%X)",
                dec->resync_attempts, dec->resync_dropped, (unsigned)ds);
        }
        return false;
    }
    if (seeded_this_packet) {
        /* A valid return only means the IDR access unit was accepted;
         * it does NOT establish that a displayed picture was produced. */
        LOG_INFO(LOG_TAG,
                 "H.264 IDR submitted after re-seed (attempt=%u skipped=%u call=%u; awaiting picture)",
                 dec->resync_attempts, dec->resync_dropped, dec->decode_calls);
        dec->awaiting_idr = false;
        dec->awaiting_recovery_picture = true;
        dec->recovery_empty_packets = 0u;
        dec->resync_dropped = 0u;
    }

    /* The decoder owns each decoded picture until the next call. */
    bool have_frame = false;
    if (buf_info.iBufferStatus == 1 && yuv[0] && yuv[1] && yuv[2]) {
        uint32_t fw = (uint32_t)buf_info.UsrData.sSystemBuffer.iWidth;
        uint32_t fh = (uint32_t)buf_info.UsrData.sSystemBuffer.iHeight;
        if (fw > 0 && fh > 0) {
            if (dec->yuv_output) {
                if (!jce_h264_planes_copy(&dec->planes, yuv,
                    buf_info.UsrData.sSystemBuffer.iStride[0],
                    buf_info.UsrData.sSystemBuffer.iStride[1], fw, fh)) return false;
            } else {
                uint32_t need = fw * fh * 4;
                if (need > dec->rgba_cap) {
                    JCE_FREE(dec->rgba_buf);
                    dec->rgba_cap = need;
                    dec->rgba_buf = (uint8_t *)JCE_MALLOC(need);
                    if (!dec->rgba_buf) { dec->rgba_cap = 0; return false; }
                }
                jce_yuv420_to_rgba(yuv[0], buf_info.UsrData.sSystemBuffer.iStride[0],
                                   yuv[1], buf_info.UsrData.sSystemBuffer.iStride[1],
                                   yuv[2], buf_info.UsrData.sSystemBuffer.iStride[1],
                                   dec->rgba_buf, fw, fh);
            }
            dec->output_timestamp = buf_info.uiOutYuvTimeStamp;
            dec->last_w = fw;
            dec->last_h = fh;
            have_frame = true;
        }
    }

    /* Do not drain between access units. Pending output is held by OpenH264
     * and emitted by NoDelay on following AUs or FlushFrame at actual EOF. */

    if (!have_frame) {
        if (dec->awaiting_recovery_picture) {
            if (dec->recovery_empty_packets < UINT32_MAX)
                ++dec->recovery_empty_packets;
            if (dec->recovery_empty_packets == 90u) {
                LOG_WARN(LOG_TAG,
                    "H.264 IDR re-seed still has no decoded picture after 90 AUs;"
                    " codec/bitstream compatibility unresolved");
            }
        }
        return false;
    }

    if (dec->awaiting_recovery_picture) {
        LOG_INFO(LOG_TAG,
                 "H.264 recovered decoded picture (call=%u, %ux%u, after=%u AUs)",
                 dec->decode_calls, dec->last_w, dec->last_h,
                 dec->recovery_empty_packets);
        dec->awaiting_recovery_picture = false;
        dec->recovery_empty_packets = 0u;
    }

    if (out_rgba)   *out_rgba   = dec->yuv_output ? NULL : dec->rgba_buf;
    if (out_width)  *out_width  = dec->last_w;
    if (out_height) *out_height = dec->last_h;
    return true;
}

bool jce_h264_decoder_drain_pending(JceH264Decoder *dec,
                                     const uint8_t **out_rgba,
                                     uint32_t *out_width,
                                     uint32_t *out_height)
{
    if (!dec || !dec->has_pending) return false;

    dec->has_pending = false;
    if (dec->yuv_output) {
        JceH264Planes swap = dec->planes;
        dec->planes = dec->pending_planes;
        dec->pending_planes = swap;
        dec->pending_planes.valid = false;
        dec->last_w = dec->pending_w; dec->last_h = dec->pending_h;
    }
    dec->output_timestamp = dec->pending_timestamp;
    if (out_rgba)   *out_rgba   = dec->yuv_output ? NULL : dec->pending_rgba;
    if (out_width)  *out_width  = dec->pending_w;
    if (out_height) *out_height = dec->pending_h;
    return true;
}

bool jce_h264_decoder_drain(JceH264Decoder *dec, const uint8_t **out_rgba,
                             uint32_t *out_width, uint32_t *out_height)
{
    SBufferInfo info;
    uint8_t *yuv[3] = {0};
    uint32_t w, h, need;
    if (!dec || !dec->svc) return false;
    dec->planes.valid = false;
    if (!dec->draining) {
        int ended = 1;
        if ((*dec->svc)->SetOption(dec->svc, DECODER_OPTION_END_OF_STREAM, &ended) != cmResultSuccess)
            return false;
        dec->draining = true;
    }
    memset(&info, 0, sizeof(info));
    (*dec->svc)->FlushFrame(dec->svc, yuv, &info);
    if (info.iBufferStatus != 1 || !yuv[0] || !yuv[1] || !yuv[2]) return false;
    w = (uint32_t)info.UsrData.sSystemBuffer.iWidth;
    h = (uint32_t)info.UsrData.sSystemBuffer.iHeight;
    if (!w || !h || w > INT_MAX || h > INT_MAX) return false;
    if (!dec->yuv_output && (w > UINT32_MAX / h / 4u)) return false;
    if (dec->yuv_output) {
        if (!jce_h264_planes_copy(&dec->planes, yuv,
            info.UsrData.sSystemBuffer.iStride[0],
            info.UsrData.sSystemBuffer.iStride[1], w, h)) return false;
    } else {
        need = w * h * 4u;
        if (need > dec->rgba_cap) {
            uint8_t *pixels = JCE_REALLOC(dec->rgba_buf, need);
            if (!pixels) return false;
            dec->rgba_buf = pixels;
            dec->rgba_cap = need;
        }
        jce_yuv420_to_rgba(yuv[0], info.UsrData.sSystemBuffer.iStride[0],
            yuv[1], info.UsrData.sSystemBuffer.iStride[1], yuv[2],
            info.UsrData.sSystemBuffer.iStride[1], dec->rgba_buf, w, h);
    }
    dec->last_w = w;
    dec->last_h = h;
    dec->output_timestamp = info.uiOutYuvTimeStamp;
    if (out_rgba) *out_rgba = dec->yuv_output ? NULL : dec->rgba_buf;
    if (out_width) *out_width = w;
    if (out_height) *out_height = h;
    return true;
}

void jce_h264_decoder_set_yuv_output(JceH264Decoder *dec, bool enabled)
{
    if (dec && (!dec->decode_calls || dec->yuv_output == enabled)) {
        dec->yuv_output = enabled; dec->planes.valid = false;
    }
}

bool jce_h264_decoder_get_yuv(const JceH264Decoder *dec, JceYuv420Frame *out)
{
    if (!dec || !out || !dec->yuv_output || !dec->planes.valid) return false;
    *out = dec->planes.frame;
    return true;
}

void jce_h264_decoder_set_timestamp(JceH264Decoder *dec, uint64_t timestamp)
{
    if (dec) dec->input_timestamp = timestamp;
}

uint64_t jce_h264_decoder_frame_timestamp(const JceH264Decoder *dec)
{
    return dec ? dec->output_timestamp : 0u;
}

void jce_h264_decoder_flush(JceH264Decoder *dec)
{
    if (!dec || !dec->svc) return;

    dec->awaiting_idr = false;
    dec->awaiting_recovery_picture = false;
    dec->recovery_empty_packets = 0u;
    dec->resync_dropped = 0u;
    if (!h264_reset_and_seed(dec))
        LOG_WARN(LOG_TAG, "H.264 flush failed: decoder reinitialization; decode stopped");
}

void jce_h264_decoder_close(JceH264Decoder *dec)
{
    if (!dec) return;
    if (dec->svc) {
        (*dec->svc)->Uninitialize(dec->svc);
        WelsDestroyDecoder(dec->svc);
    }
    JCE_FREE(dec->param_sets);
    JCE_FREE(dec->annexb_buf);
    JCE_FREE(dec->rgba_buf);
    JCE_FREE(dec->pending_rgba);
    JCE_FREE(dec->planes.bytes); JCE_FREE(dec->pending_planes.bytes);
    JCE_FREE(dec);
}

#else /* !JCE_ENABLE_PATENTED_CODECS */

void jce_h264_decoder_set_yuv_output(JceH264Decoder *dec, bool enabled)
{ (void)dec; (void)enabled; }
bool jce_h264_decoder_get_yuv(const JceH264Decoder *dec, JceYuv420Frame *out)
{ (void)dec; (void)out; return false; }

JceH264Decoder *jce_h264_decoder_open(const void *avcc, uint32_t avcc_bytes)
{ (void)avcc; (void)avcc_bytes; return (JceH264Decoder *)0; }

bool jce_h264_decode_frame(JceH264Decoder *dec, const void *avcc_sample,
                           uint32_t sample_bytes, uint8_t nal_length_size,
                           const uint8_t **out_rgba,
                           uint32_t *out_width, uint32_t *out_height)
{
    (void)dec; (void)avcc_sample; (void)sample_bytes; (void)nal_length_size;
    if (out_rgba)   *out_rgba   = (const uint8_t *)0;
    if (out_width)  *out_width  = 0u;
    if (out_height) *out_height = 0u;
    return false;
}

bool jce_h264_decoder_drain_pending(JceH264Decoder *dec,
                                     const uint8_t **out_rgba,
                                     uint32_t *out_width, uint32_t *out_height)
{
    (void)dec;
    if (out_rgba)   *out_rgba   = (const uint8_t *)0;
    if (out_width)  *out_width  = 0u;
    if (out_height) *out_height = 0u;
    return false;
}

bool jce_h264_decoder_drain(JceH264Decoder *dec, const uint8_t **out_rgba,
                             uint32_t *out_width, uint32_t *out_height)
{ (void)dec; (void)out_rgba; (void)out_width; (void)out_height; return false; }
void jce_h264_decoder_set_timestamp(JceH264Decoder *dec, uint64_t timestamp)
{ (void)dec; (void)timestamp; }
uint64_t jce_h264_decoder_frame_timestamp(const JceH264Decoder *dec)
{ (void)dec; return 0u; }

void jce_h264_decoder_flush(JceH264Decoder *dec) { (void)dec; }
void jce_h264_decoder_close(JceH264Decoder *dec) { (void)dec; }

#endif /* JCE_ENABLE_PATENTED_CODECS */
