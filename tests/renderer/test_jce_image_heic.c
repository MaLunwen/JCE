/* CPU-side image service integration; no renderer device required. */
#include "unity.h"
#include <jce/renderer/jce_image.h>
#include "resource/codec_ports/heic/jce_heic.h"
#include <stdint.h>

#include <string.h>

static const uint8_t quadrants[] = {
#include "jce_heic_quadrants.inc"
};
static uint8_t *pixels;
void setUp(void) { pixels = NULL; }
void tearDown(void) { jce_image_free_rgba8(pixels); }

static void test_ftyp_bounds_and_compatible_brands(void)
{
    uint8_t box[] = {0,0,0,20, 'f','t','y','p', 'm','i','f','1',
                     'h','e','i','c', 'a','v','i','f'};
    TEST_ASSERT_TRUE(jce_heic_has_brand(quadrants, sizeof quadrants));
    TEST_ASSERT_FALSE(jce_heic_has_brand(box, sizeof box)); /* minor version */
    memcpy(box + 16, "heix", 4);
    TEST_ASSERT_TRUE(jce_heic_has_brand(box, sizeof box));
    box[3] = 16; /* HEVC brand outside ftyp */
    TEST_ASSERT_FALSE(jce_heic_has_brand(box, sizeof box));
    box[3] = 21;
    TEST_ASSERT_FALSE(jce_heic_has_brand(box, sizeof box));
    box[3] = 20;
    memcpy(box + 8, "avif", 4);
    TEST_ASSERT_FALSE(jce_heic_has_brand(box, sizeof box));
    uint8_t mixed[] = {0,0,0,24, 'f','t','y','p', 'm','i','f','1',
                       0,0,0,0, 'a','v','i','f', 'h','e','i','c'};
    TEST_ASSERT_FALSE(jce_heic_has_brand(mixed, sizeof mixed));
    memcpy(mixed + 16, "heicavif", 8);
    TEST_ASSERT_FALSE(jce_heic_has_brand(mixed, sizeof mixed));
    memcpy(mixed + 20, "avis", 4);
    TEST_ASSERT_FALSE(jce_heic_has_brand(mixed, sizeof mixed));
    mixed[3] = 20; /* AVIF brand outside ftyp must not veto HEIC. */
    TEST_ASSERT_TRUE(jce_heic_has_brand(mixed, sizeof mixed));
    uint8_t wide[] = {0,0,0,1, 'f','t','y','p', 0,0,0,0, 0,0,0,24,
                      'h','e','i','c', 0,0,0,0};
    TEST_ASSERT_TRUE(jce_heic_has_brand(wide, sizeof wide));
    wide[8] = 1;
    TEST_ASSERT_FALSE(jce_heic_has_brand(wide, sizeof wide));
}
static void test_optional_decoder_outputs(void)
{
    int w = -7, h = -8;
    TEST_ASSERT_NULL(jce_heic_rgba8(quadrants, 28, &w, &h, NULL));
    TEST_ASSERT_EQUAL_INT(-7, w);
    TEST_ASSERT_EQUAL_INT(-8, h);
    pixels = jce_heic_rgba8(quadrants, sizeof quadrants, NULL, NULL, NULL);
#if defined(JCE_ENABLE_PATENTED_CODECS) && JCE_ENABLE_PATENTED_CODECS
    TEST_ASSERT_NOT_NULL(pixels);
#else
    TEST_ASSERT_NULL(pixels);
#endif
}

static void test_decode_size_and_malformed_input(void)
{
    TEST_ASSERT_EQUAL_UINT32(8192u * 8192u * 4u, jce_heic_rgba_bytes(8192, 8192));
    TEST_ASSERT_EQUAL(0, jce_heic_rgba_bytes(8193, 8192));
    TEST_ASSERT_EQUAL(0, jce_heic_rgba_bytes(16384, 1));
    TEST_ASSERT_EQUAL(0, jce_heic_rgba_bytes(2, 0));
    int w = -7, h = -8;
    pixels = jce_image_load_rgba8_from_memory(quadrants, 28, &w, &h); /* ftyp only */
    TEST_ASSERT_NULL(pixels);
    TEST_ASSERT_EQUAL(-7, w);
    TEST_ASSERT_EQUAL(-8, h);
}
#if defined(JCE_ENABLE_PATENTED_CODECS) && JCE_ENABLE_PATENTED_CODECS
static const uint8_t grid[] = {
#include "jce_heic_grid.inc"
};
static void test_cropped_picture_colors(void)
{
    int w = -7, h = -8;
    pixels = jce_image_load_rgba8_from_memory(quadrants, sizeof quadrants, &w, &h);
    TEST_ASSERT_NOT_NULL(pixels);
    TEST_ASSERT_EQUAL_INT(48, w);
    TEST_ASSERT_EQUAL_INT(32, h);
    const uint8_t expected[4][4] = {
        {255, 0, 0, 255}, {0, 255, 0, 255}, {0, 0, 255, 255}, {255, 255, 255, 255}
    };
    for (int i = 0; i < 4; ++i) {
        size_t at = ((size_t)(8 + (i / 2) * 16) * (size_t)w + 12u + (i % 2) * 24u) * 4u;
        for (int c = 0; c < 3; ++c)
            TEST_ASSERT_UINT8_WITHIN(15, expected[i][c], pixels[at + c]);
        TEST_ASSERT_EQUAL_UINT8(255, pixels[at + 3]);
    }
}
static void test_clipped_grid_rotation_mirror_and_fragmented_tile(void)
{
    int w = 0, h = 0;
    pixels = jce_image_load_rgba8_from_memory(grid, sizeof grid, &w, &h);
    TEST_ASSERT_NOT_NULL(pixels);
    TEST_ASSERT_EQUAL_INT(84, w);
    TEST_ASSERT_EQUAL_INT(100, h);
    /* Centers from independent libheif decoding of the original fixture. */
    static const unsigned sample[][5] = {
        {5,5, 255,0,0}, {5,42, 0,255,0}, {5,75, 0,255,0},
        {67,5, 0,255,0}, {67,42, 255,0,0}, {67,75, 255,0,0},
        {37,91, 255,255,255}, {38,50, 255,255,255}, {37,12, 0,0,255}
    };
    for (unsigned i = 0; i < sizeof sample / sizeof sample[0]; ++i) {
        const uint8_t *pixel = pixels + (sample[i][1]*w + sample[i][0])*4;
        for (unsigned ch = 0; ch < 3; ++ch)
            TEST_ASSERT_UINT8_WITHIN(3, sample[i][ch+2], pixel[ch]);
        TEST_ASSERT_EQUAL_UINT8(255, pixel[3]);
    }
}

static void test_main10_is_rejected_before_decode(void)
{
    uint8_t main10[sizeof quadrants];
    memcpy(main10, quadrants, sizeof main10);
    size_t i;
    for (i = 0; i + 23 < sizeof main10; ++i)
        if (memcmp(main10+i, "hvcC", 4) == 0)
            break;
    TEST_ASSERT_TRUE(i + 23 < sizeof main10);
    main10[i+4+17] |= 2; /* bitDepthLumaMinus8 */
    int w = -7, h = -8;
    pixels = jce_image_load_rgba8_from_memory(main10, sizeof main10, &w, &h);
    TEST_ASSERT_NULL(pixels);
    TEST_ASSERT_EQUAL_INT(-7, w);
    TEST_ASSERT_EQUAL_INT(-8, h);
}
#else
static void test_disabled_gate_rejects_complete_heic(void)
{
    int w = -7, h = -8;
    const char *reason = NULL;
    TEST_ASSERT_NULL(jce_heic_rgba8(quadrants, sizeof quadrants, &w, &h, &reason));
    TEST_ASSERT_NOT_NULL(reason);
    TEST_ASSERT_NOT_NULL(strstr(reason, "disabled"));
    pixels = jce_image_load_rgba8_from_memory(quadrants, sizeof quadrants, &w, &h);
    TEST_ASSERT_NULL(pixels);
    TEST_ASSERT_EQUAL_INT(-7, w);
    TEST_ASSERT_EQUAL_INT(-8, h);
}
#endif
int main(void)
{
    UNITY_BEGIN();
    RUN_TEST(test_ftyp_bounds_and_compatible_brands);
    RUN_TEST(test_optional_decoder_outputs);
    RUN_TEST(test_decode_size_and_malformed_input);
#if defined(JCE_ENABLE_PATENTED_CODECS) && JCE_ENABLE_PATENTED_CODECS
    RUN_TEST(test_cropped_picture_colors);
    RUN_TEST(test_clipped_grid_rotation_mirror_and_fragmented_tile);
    RUN_TEST(test_main10_is_rejected_before_decode);
#else
    RUN_TEST(test_disabled_gate_rejects_complete_heic);
#endif
    return UNITY_END();
}
