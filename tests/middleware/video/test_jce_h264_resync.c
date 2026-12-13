/* AVCC IDR-admission and long multi-GOP OpenH264 regression. */
#include "unity.h"
#include "jce_h264_resync.h"
#include <stdint.h>
#include <stddef.h>

void setUp(void) {}
void tearDown(void) {}

static void test_idr_detection_for_avcc_widths(void)
{
    /* SEI + non-IDR slice + IDR, all in a single access unit. */
    const uint8_t n1[] = {1, 0x06, 2, 0x41, 0x11, 2, 0x65, 0x88};
    const uint8_t n2[] = {0, 1, 0x06, 0, 2, 0x41, 0x11, 0, 2, 0x65, 0x88};
    const uint8_t n4[] = {0, 0, 0, 1, 0x06, 0, 0, 0, 2, 0x41, 0x11,
                          0, 0, 0, 2, 0x65, 0x88};
    const uint8_t p4[] = {0, 0, 0, 2, 0x41, 0x99};
    TEST_ASSERT_TRUE(jce_h264_avcc_sample_contains_idr(n1, sizeof(n1), 1));
    TEST_ASSERT_TRUE(jce_h264_avcc_sample_contains_idr(n2, sizeof(n2), 2));
    TEST_ASSERT_TRUE(jce_h264_avcc_sample_contains_idr(n4, sizeof(n4), 4));
    TEST_ASSERT_FALSE(jce_h264_avcc_sample_contains_idr(p4, sizeof(p4), 4));
}

static void test_idr_detection_rejects_malformed_access_units(void)
{
    const uint8_t truncated_prefix[] = {0, 0, 0};
    const uint8_t huge_nal[] = {0, 0, 0, 9, 0x65};
    const uint8_t trailing_bad[] = {0, 1, 0x65, 0, 4, 0x41};
    const uint8_t zero_nal[] = {0, 0, 0, 0, 0x65};
    TEST_ASSERT_FALSE(jce_h264_avcc_sample_contains_idr(NULL, 3, 1));
    TEST_ASSERT_FALSE(jce_h264_avcc_sample_contains_idr(huge_nal, 0, 4));
    TEST_ASSERT_FALSE(jce_h264_avcc_sample_contains_idr(huge_nal, sizeof(huge_nal), 3));
    TEST_ASSERT_FALSE(jce_h264_avcc_sample_contains_idr(truncated_prefix,
                                                         sizeof(truncated_prefix), 4));
    TEST_ASSERT_FALSE(jce_h264_avcc_sample_contains_idr(huge_nal,
                                                         sizeof(huge_nal), 4));
    TEST_ASSERT_FALSE(jce_h264_avcc_sample_contains_idr(trailing_bad,
                                                         sizeof(trailing_bad), 2));
    TEST_ASSERT_FALSE(jce_h264_avcc_sample_contains_idr(zero_nal,
                                                         sizeof(zero_nal), 4));
}

#ifdef JCE_ENABLE_PATENTED_CODECS
#include "jce_h264_decode.h"
#include "jce_mp4_source.h"
#include <jce/os/core/jce_filesystem.h>
#include "os/core/jce_memory.h"

/* Original synthetic 240-frame 30 FPS, 8 s Main-profile / two B-frames,
 * IDR every 90 frames. Not a substitute for the user's failing MP4. */
static void decode_long_fixture(JceH264Decoder *dec, JceMp4Parser *parser,
                                const JceMp4VideoTrackInfo *track,
                                const uint8_t *blob, uint64_t bytes)
{
    uint32_t pictures = 0u;
    uint64_t last_pts = 0u;
    for (uint32_t i = 0u; i < track->sample_count; ++i) {
        JceMp4SampleInfo sample;
        uint64_t pts = 0u;
        const uint8_t *rgba = NULL;
        uint32_t w = 0u, h = 0u;
        TEST_ASSERT_TRUE(jce_mp4_parser_get_video_sample(parser, i, &sample));
        TEST_ASSERT_TRUE(jce_mp4_parser_video_presentation_time(parser, i, &pts));
        TEST_ASSERT_TRUE(sample.offset <= bytes && sample.size_bytes <= bytes - sample.offset);
        jce_h264_decoder_set_timestamp(dec, pts);
        if (jce_h264_decode_frame(dec, blob + sample.offset, sample.size_bytes,
                                  track->nal_length_size, &rgba, &w, &h)) {
            JceYuv420Frame yuv;
            TEST_ASSERT_TRUE(jce_h264_decoder_get_yuv(dec, &yuv));
            TEST_ASSERT_EQUAL_UINT32(96u, w);
            TEST_ASSERT_EQUAL_UINT32(160u, h);
            uint64_t got_pts = jce_h264_decoder_frame_timestamp(dec);
            if (pictures > 0u) TEST_ASSERT_TRUE(got_pts > last_pts);
            last_pts = got_pts;
            ++pictures;
        }
        while (jce_h264_decoder_drain_pending(dec, &rgba, &w, &h)) {
            JceYuv420Frame yuv;
            TEST_ASSERT_TRUE(jce_h264_decoder_get_yuv(dec, &yuv));
            uint64_t got_pts = jce_h264_decoder_frame_timestamp(dec);
            if (pictures > 0u) TEST_ASSERT_TRUE(got_pts > last_pts);
            last_pts = got_pts;
            ++pictures;
        }
    }
    {
        const uint8_t *rgba = NULL;
        uint32_t w = 0u, h = 0u;
        while (jce_h264_decoder_drain(dec, &rgba, &w, &h)) {
            JceYuv420Frame yuv;
            TEST_ASSERT_TRUE(jce_h264_decoder_get_yuv(dec, &yuv));
            uint64_t got_pts = jce_h264_decoder_frame_timestamp(dec);
            if (pictures > 0u) TEST_ASSERT_TRUE(got_pts > last_pts);
            last_pts = got_pts;
            ++pictures;
        }
    }
    TEST_ASSERT_EQUAL_UINT32(track->sample_count, pictures);
}

static void test_long_multi_gop_with_flush(void)
{
    uint64_t size = 0u;
    uint8_t *blob = (uint8_t *)jce_fs_host_read_all(
        JCE_TEST_H264_RESYNC_DIR "/h264_resync_long.mp4", &size);
    TEST_ASSERT_NOT_NULL(blob);
    JceMp4Info info;
    JceMp4VideoTrackInfo track;
    JceMp4Parser *parser = jce_mp4_parser_open_memory(blob, (size_t)size, &info);
    TEST_ASSERT_NOT_NULL(parser);
    TEST_ASSERT_TRUE(jce_mp4_parser_get_video_track_info(parser, &track));
    TEST_ASSERT_EQUAL_UINT32(240u, track.sample_count);
    JceH264Decoder *dec = jce_h264_decoder_open(track.decoder_config,
                                                 track.decoder_config_bytes);
    TEST_ASSERT_NOT_NULL(dec);
    jce_h264_decoder_set_yuv_output(dec, true);
    decode_long_fixture(dec, parser, &track, blob, size);
    jce_h264_decoder_flush(dec);
    decode_long_fixture(dec, parser, &track, blob, size);
    jce_h264_decoder_close(dec);
    jce_mp4_parser_close(parser);
    JCE_FREE(blob);
}
#endif

int main(void)
{
    UNITY_BEGIN();
    RUN_TEST(test_idr_detection_for_avcc_widths);
    RUN_TEST(test_idr_detection_rejects_malformed_access_units);
#ifdef JCE_ENABLE_PATENTED_CODECS
    RUN_TEST(test_long_multi_gop_with_flush);
#endif
    return UNITY_END();
}
