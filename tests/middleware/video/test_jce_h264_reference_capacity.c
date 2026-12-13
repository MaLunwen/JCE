/*
 * Opt-in JCE H264 decoder integration test over an EXTERNAL user's MP4.
 * No private media is checked in. Pass environment variable
 * JCE_TEST_H264_REF_REPRO_FILE=<path to QQ899.mp4> to enable 215-AU witness.
 * Validated data identity belongs to the invoking test runner (size and
 * SHA256 of first 64 KiB); this C test checks the actual JCE codec path.
 */
#include "unity.h"
#include "jce_h264_decode.h"
#include "jce_mp4_source.h"
#include "os/core/jce_memory.h"
#include <jce/os/core/jce_filesystem.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

void setUp(void) {}
void tearDown(void) {}

static void test_original_h264_prefix_references_do_not_exhaust(void)
{
#ifndef JCE_ENABLE_PATENTED_CODECS
    TEST_IGNORE_MESSAGE("patented H.264 decoder disabled; not a PASS");
#else
    const char *path = getenv("JCE_TEST_H264_REF_REPRO_FILE");
    if (!path || !path[0])
        TEST_IGNORE_MESSAGE("no external H264 reproduction selected; not a PASS");

    uint64_t bytes = 0;
    uint8_t *blob = (uint8_t *)jce_fs_host_read_all(path, &bytes);
    TEST_ASSERT_NOT_NULL_MESSAGE(blob, "failed to read external MP4 fixture");
    TEST_ASSERT_TRUE_MESSAGE(bytes > 0 && bytes <= SIZE_MAX,
                             "invalid external MP4 length");

    JceMp4Info info;
    JceMp4VideoTrackInfo track;
    memset(&info, 0, sizeof(info));
    memset(&track, 0, sizeof(track));
    JceMp4Parser *parser = jce_mp4_parser_open_memory(blob, (size_t)bytes, &info);
    TEST_ASSERT_NOT_NULL_MESSAGE(parser, "real MP4 parser failed to open fixture");
    TEST_ASSERT_TRUE(jce_mp4_parser_get_video_track_info(parser, &track));
    TEST_ASSERT_TRUE_MESSAGE(track.sample_count >= 215u, "need at least 215 video access units");
    TEST_ASSERT_TRUE_MESSAGE(track.decoder_config_bytes >= 7u, "missing AVC config");
    TEST_ASSERT_TRUE_MESSAGE(track.nal_length_size == 4u, "reference fixture uses 4-byte AVCC lengths");
    TEST_ASSERT_EQUAL_INT(720, track.width);
    TEST_ASSERT_EQUAL_INT(1280, track.height);
    TEST_ASSERT_EQUAL_STRING("avc1", track.codec);

    JceH264Decoder *dec = jce_h264_decoder_open(track.decoder_config,
                                                track.decoder_config_bytes);
    TEST_ASSERT_NOT_NULL_MESSAGE(dec, "OpenH264 failed to open real AVC config");
    jce_h264_decoder_set_yuv_output(dec, true);

    uint32_t pictures = 0, feed_pictures = 0, delayed_pictures = 0;
    for (uint32_t i = 0; i < 215u; ++i) {
        JceMp4SampleInfo sample;
        uint64_t pts = 0u;
        TEST_ASSERT_TRUE(jce_mp4_parser_get_video_sample(parser, i, &sample));
        TEST_ASSERT_TRUE(jce_mp4_parser_video_presentation_time(parser, i, &pts));
        TEST_ASSERT_TRUE_MESSAGE(sample.offset <= bytes &&
            sample.size_bytes <= bytes - sample.offset,
            "MP4 sample out of bounds");
        const uint8_t *rgba = NULL;
        uint32_t w = 0u, h = 0u;
        jce_h264_decoder_set_timestamp(dec, pts);
        if (jce_h264_decode_frame(dec, blob + sample.offset, sample.size_bytes,
                track.nal_length_size, &rgba, &w, &h)) {
            JceYuv420Frame frame;
            TEST_ASSERT_TRUE(jce_h264_decoder_get_yuv(dec, &frame));
            TEST_ASSERT_NULL(rgba);
            TEST_ASSERT_EQUAL_UINT32(720u, w);
            TEST_ASSERT_EQUAL_UINT32(1280u, h);
            ++pictures;
            ++feed_pictures;
        }
        while (jce_h264_decoder_drain_pending(dec, &rgba, &w, &h)) {
            JceYuv420Frame frame;
            TEST_ASSERT_TRUE(jce_h264_decoder_get_yuv(dec, &frame));
            TEST_ASSERT_NULL(rgba);
            ++pictures;
            ++feed_pictures;
        }
    }
    for (int i = 0; i < 16; ++i) {
        const uint8_t *rgba = NULL;
        uint32_t w = 0u, h = 0u;
        if (!jce_h264_decoder_drain(dec, &rgba, &w, &h)) break;
        JceYuv420Frame frame;
        TEST_ASSERT_TRUE(jce_h264_decoder_get_yuv(dec, &frame));
        TEST_ASSERT_NULL(rgba);
        ++pictures;
        ++delayed_pictures;
    }

    /* The baseline OpenH264 refs+2 loses 64 decoded pictures at AU 91.
     * An IDR retry at AU 150 is NOT enough: 215 frames is required. */
    TEST_ASSERT_EQUAL_UINT32_MESSAGE(215u, pictures,
        "H264 reference/reorder pool lost or stalled original pictures");
    TEST_ASSERT_TRUE_MESSAGE(feed_pictures > 0u && delayed_pictures > 0u,
        "B-frame feed and EOF reorder paths must both produce pictures");

    jce_h264_decoder_close(dec);
    jce_mp4_parser_close(parser);
    JCE_FREE(blob);
#endif
}

int main(void)
{
    UNITY_BEGIN();
    RUN_TEST(test_original_h264_prefix_references_do_not_exhaust);
    return UNITY_END();
}
