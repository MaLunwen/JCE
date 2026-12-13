/*
 * jce_video.h  Cross-platform video metadata/playback handle API.
 *
 * Backend always parses MP4/ISO-BMFF metadata in-engine (no external
 * codec library). On platforms with a native decode backend available,
 * frame decode is enabled; otherwise playback falls back to metadata-only.
 *
 * Typical usage:
 *
 *     // load from a full in-memory asset
 *     JceVideo v = jce_video_load_memory(bytes, size, "intro.mp4");
 *
 *     // query metadata
 *     JceVideoInfo info;
 *     jce_video_get_info(v, &info);
 *
 *     // transport/timeline
 *     jce_video_advance(v, delta_seconds);
 *     jce_video_seek(v, 12.5, true);
 *
 *     // cleanup
 *     jce_video_unload(v);
 */

#ifndef JCE_VIDEO_H
#define JCE_VIDEO_H


#include <jce/middleware/video/jce_video_types.h>
#include <jce/os/core/jce_defs.h>
#include <jce/os/core/jce_read_source.h>

#include <stdbool.h>
#include <stdint.h>

JCE_EXTERN_C_BEGIN

/* Per-clip metadata snapshot. */
typedef struct {
    int    width;
    int    height;
    double duration;       /* seconds, 0 if unknown */
    double framerate;      /* frames per second */
    bool   has_audio;
    int    samplerate;     /* 0 if no audio */
    int    audio_channels; /* 0 if no audio */
    bool   metadata_only;  /* true when parsed but no decode backend is active */
    char   video_codec[5]; /* fourcc (e.g. avc1, hvc1, av01) */
    char   audio_codec[5]; /* fourcc (e.g. mp4a) */
} JceVideoInfo;

typedef enum {
    JCE_VIDEO_AUDIO_STATUS_NONE = 0,
    JCE_VIDEO_AUDIO_STATUS_READY,
    JCE_VIDEO_AUDIO_STATUS_DECODING,
    JCE_VIDEO_AUDIO_STATUS_UNSUPPORTED_CODEC,
    JCE_VIDEO_AUDIO_STATUS_DECODER_UNAVAILABLE,
    JCE_VIDEO_AUDIO_STATUS_DEMUX_ERROR,
} JceVideoAudioStatus;

/* -- Lifecycle ----------------------------------------------------- */

/* Load a video clip from raw file bytes in memory (MP4/ISO-BMFF).
 * The module copies the bytes internally; caller retains ownership of
 * the input buffer.  Returns JCE_VIDEO_INVALID on failure. */
JCE_API JceVideo jce_video_load_memory(const void *data, uint32_t size,
                                const char *hint_path);

/* Host-file playback. Encoded input is read on demand with 64-bit offsets;
 * decoder, metadata and frame queues have separate bounded budgets. */
JCE_API JceVideo jce_video_load_file(const char *path);
/* Retains a source. Video and embedded audio share it until unload. */
JCE_API JceVideo jce_video_load_source(JceReadSource *source, const char *hint_path);

/* Release a clip.  Safe to call with JCE_VIDEO_INVALID. */
JCE_API void     jce_video_unload(JceVideo v);

/* -- Queries ------------------------------------------------------- */

JCE_API bool     jce_video_get_info(JceVideo v, JceVideoInfo *out);
JCE_API double   jce_video_get_time(JceVideo v);
JCE_API double   jce_video_get_duration(JceVideo v);
/* Owner-thread playback gate: a published current-generation picture
 * covering the video/PCM deadline and buffered current-generation audio
 * (when present). Queued presentation timestamps account for variable
 * frame durations. During seeks call
 * advance(v, 0) to publish without advancing transport; keep the output voice
 * paused until this returns true. Flush or recreate any device-side buffered
 * voice after a seek, so cached pre-seek PCM cannot play on resume.
 * No decoder work occurs in this query. */
JCE_API bool jce_video_is_ready_to_play(JceVideo v);

JCE_API bool     jce_video_has_ended(JceVideo v);

/* Width / height reported by parsed stream metadata. */
JCE_API void     jce_video_get_size(JceVideo v, int *out_w, int *out_h);

/* -- Transport ----------------------------------------------------- */

/* Advance the internal clock by dt seconds and decode any frames that
 * fall within that window. With dt == 0, publish an available initial/seek
 * preview without advancing the clock; skip the call to retain the old frame. */
JCE_API void     jce_video_advance(JceVideo v, double dt_seconds);

/* Seek to an absolute time.  If exact is false this snaps to the
 * nearest preceding intra-frame (fast).  If true, performs an exact
 * seek (may decode many frames to land on the target). */
JCE_API void     jce_video_seek(JceVideo v, double time_sec, bool exact);

/* Reset to the beginning of the clip. */
JCE_API void     jce_video_rewind(JceVideo v);

/* Enable / disable looped playback (default: off). */
JCE_API void     jce_video_set_loop(JceVideo v, bool loop);

/* -- Frame access -------------------------------------------------- */

/* Opt-in CPU preview downsampling for AV1/VP8/VP9/HEVC. Zero (default) preserves
 * native resolution; otherwise the longest output edge is capped, with aspect
 * ratio preserved to even pixels. Metadata and presentation timestamps remain
 * unchanged. Applies to newly prepared frames; already queued pictures retain
 * their previous size. Seek to flush the queue when changing output policy.
 * Call on the same thread
 * as advance/get_frame_rgba. Returns false for invalid handles, limits of 1,
 * or unsupported codecs. This reduces conversion/upload cost, not decode cost. */
JCE_API bool jce_video_set_preview_max_dimension(JceVideo v, uint32_t max_dimension);

/* Returns a pointer to the most recently published frame in packed RGBA8
 * (top-left origin, stride = width * 4). NULL until a frame is published;
 * call advance(v, 0) to publish a paused initial/seek preview. The pointer
 * remains valid until the next advance, seek, rewind or unload on the owner
 * thread. Decoder-worker storage is never returned to the caller.
 *
 * If out_frame_time is non-NULL it receives the presentation time of
 * the returned frame in seconds. */
JCE_API const uint8_t *jce_video_get_frame_rgba(JceVideo v,
                                         int *out_w, int *out_h,
                                         double *out_frame_time);

/* Monotonic frame counter incremented when a new frame is published.
 * Metadata-only mode returns 0. */
JCE_API uint64_t jce_video_get_frame_counter(JceVideo v);

/* -- Audio status -------------------------------------------------- */

/* Returns high-level embedded-audio availability for the clip. */
JCE_API JceVideoAudioStatus jce_video_get_audio_status(JceVideo v);

/* Human-readable reason for current audio status.
 * Returned pointer is owned by the video handle and remains valid
 * until jce_video_unload(). */
JCE_API const char *jce_video_get_audio_status_text(JceVideo v);

/* Number of encoded samples in the selected MP4 audio track (0 if none/unknown). */
JCE_API uint32_t jce_video_get_audio_sample_count(JceVideo v);

/* DEPRECATED: returns the full-clip PCM blob if one is currently
 * resident. With the streaming pipeline this returns NULL for codec
 * paths that have been migrated (e.g. WebM/Opus). New code should use
 * jce_video_audio_pull(). */
JCE_API const int16_t *jce_video_get_audio_pcm(JceVideo v,
                                        uint32_t *out_frame_count,
                                        uint32_t *out_channels,
                                        uint32_t *out_samplerate);

/* -- Streaming audio (pull-based) --------------------------------- */

/* Returns format metadata for the embedded audio track, regardless of
 * whether playback has started. Returns false if no audio is available
 * (status != READY). */
JCE_API bool jce_video_get_audio_format(JceVideo v,
                                 uint32_t *out_channels,
                                 uint32_t *out_samplerate,
                                 double   *out_duration_sec);

/* Pull up to `frames` interleaved s16 frames from the streaming
 * decoder. Returns the number written. May return less than requested
 * (under-run); callers that need continuous output should fill the
 * remainder with silence. Safe to call from the audio device thread. */
JCE_API uint32_t jce_video_audio_pull(JceVideo v,
                               int16_t *out, uint32_t frames);

/* Seek the audio stream to `time_sec`. */
JCE_API void jce_video_audio_seek(JceVideo v, double time_sec);

/* Audio playback time, in seconds, derived from frames pulled. */
JCE_API double jce_video_audio_get_time(JceVideo v);

/* True iff the streaming source has reached EOF and the buffer is drained. */
JCE_API bool jce_video_audio_eof(JceVideo v);

/* -- Performance probes (debug; S1) ------------------------------- */

/* EMA-smoothed per-frame timings (microseconds) and queue/frame
 * counters for the playback worker. Returns false if the handle is
 * invalid or playback has not been started (no worker). */
typedef struct {
    /* Worker thread (per decoded frame). */
    double   decode_us_ema;
    double   decode_us_last;
    double   convert_us_ema;     /* YUV conversion: UI for queued YUV, worker otherwise */
    double   convert_us_last;
    double   push_us_ema;        /* enqueue under lock */
    double   push_us_last;
    /* UI thread (per advance). */
    double   pop_us_ema;         /* includes conversion for queued YUV */
    double   pop_us_last;
    /* Frame queue snapshot. */
    int      q_count;
    int      q_capacity;
    /* Counters since slot init. */
    uint64_t frames_decoded;
    uint64_t frames_displayed;
    uint64_t frames_dropped;     /* late frames skipped during pop */
    /* Worker state. */
    bool     worker_running;
    bool     worker_eof;
    bool     queue_yuv_mode;     /* false: RGBA queue (current path) */
} JceVideoPerfStats;

JCE_API bool jce_video_get_perf_stats(JceVideo v, JceVideoPerfStats *out);

JCE_EXTERN_C_END

#endif /* JCE_VIDEO_H */
