/* Actual complete cloud noise/shadow owners; CPU bytes and work only. */
#include "cloud_shape_rejection_fixture.h"

#include <float.h>
#include <math.h>
#include <string.h>

#include "unity.h"

static const JceCloudShapeTestOwner *current;
static const JceCloudShapeTestOwner *reference;

void setUp(void)
{
    current = jce_cloud_shape_test_current();
    reference = jce_cloud_shape_test_reference();
    current->base_port(false, 0.0f);
    reference->base_port(false, 0.0f);
    current->reset_calls();
    reference->reset_calls();
}

void tearDown(void) {}

static void equal_float_bits(float expected, float actual)
{
    TEST_ASSERT_EQUAL_MEMORY(&expected, &actual, sizeof(actual));
}

static float compare_shape(const JceCloudNoiseParams *p, float u, float v, float w,
                           float height, float coverage, float type, float rain)
{
    float old_gain = -9.0f, new_gain = -8.0f;
    const float old_shape = reference->shape(p, u, v, w, height, coverage, type,
                                              rain, &old_gain);
    const float new_shape = current->shape(p, u, v, w, height, coverage, type,
                                           rain, &new_gain);
    equal_float_bits(old_shape, new_shape);
    equal_float_bits(old_gain, new_gain);
    TEST_ASSERT_TRUE(isfinite(new_shape));
    TEST_ASSERT_TRUE(new_shape >= 0.0f && new_shape <= 1.0f);
    return new_shape;
}

static void test_empty_height_skips_base_and_keeps_gain(void)
{
    JceCloudNoiseParams p;
    const float heights[] = {-1.0f, 0.0f, 1.0f, 2.0f, NAN};
    jce_cloud_noise_params_default(&p);
    p.density_scale = 8.0f;
    p.curl_metres = 256.0f;
    for (unsigned h = 0; h < sizeof(heights) / sizeof(heights[0]); ++h) {
        for (unsigned t = 0; t < 5u; ++t) {
            equal_float_bits(0.0f, compare_shape(&p, 0.17f, 0.43f, 0.91f,
                heights[h], 1.0f, (float)t * 0.25f, 1.0f));
        }
    }
    TEST_ASSERT_EQUAL_UINT64(25u, reference->base_calls());
    TEST_ASSERT_EQUAL_UINT64_MESSAGE(0u, current->base_calls(),
        "exact empty height must not evaluate the base noise");
    float gain = 0.0f;
    equal_float_bits(0.0f, current->shape(&p, 0.2f, 0.5f, 0.7f,
                                        0.5f, 0.8f, 0.0f, 0.0f, &gain));
    equal_float_bits(1.0f, gain);
}

static void test_coverage_rounding_and_positive_boundary(void)
{
    JceCloudNoiseParams p;
    jce_cloud_noise_params_default(&p);
    const float coverage[] = {
        -INFINITY, -1.0f, -0.0f, 0.0f, nextafterf(0.0f, 1.0f),
        FLT_EPSILON * 0.25f, FLT_EPSILON * 0.5f,
        nextafterf(0.000001f, 0.0f), 0.000001f,
        nextafterf(0.000001f, 1.0f), 0.00001f,
        nextafterf(0.5f, 0.0f), 0.5f, nextafterf(0.5f, 1.0f),
        nextafterf(1.0f, 0.0f), 1.0f, 2.0f, INFINITY, NAN
    };
    const float base[] = {0.0f, nextafterf(0.0f, 1.0f), 0.5f,
                          nextafterf(1.0f, 0.0f), 1.0f};
    for (unsigned b = 0; b < sizeof(base) / sizeof(base[0]); ++b) {
        current->base_port(true, base[b]);
        reference->base_port(true, base[b]);
        for (unsigned c = 0; c < sizeof(coverage) / sizeof(coverage[0]); ++c) {
            /* The actual stratus envelope is exactly 0.5 at height .025. */
            compare_shape(&p, 0.2f, 0.4f, 0.7f, 0.025f, coverage[c], 0.0f, 0.0f);
            compare_shape(&p, 0.2f, 0.4f, 0.7f, 0.1f, coverage[c], 0.0f, 0.0f);
        }
    }
    current->base_port(true, 1.0f);
    reference->base_port(true, 1.0f);
    current->reset_calls();
    reference->reset_calls();
    equal_float_bits(0.0f, compare_shape(&p, 0.2f, 0.4f, 0.7f,
                                        0.025f, 0.5f, 0.0f, 0.0f));
    TEST_ASSERT_EQUAL_UINT64(0u, current->base_calls());
    TEST_ASSERT_EQUAL_UINT64(1u, reference->base_calls());
    /* One representable step inside survives. An epsilon-expanded gate loses it. */
    TEST_ASSERT_TRUE(compare_shape(&p, 0.2f, 0.4f, 0.7f, 0.025f,
                                  nextafterf(0.5f, 1.0f), 0.0f, 0.0f) > 0.0f);
    TEST_ASSERT_EQUAL_UINT64(1u, current->base_calls());
    /* A small open coverage window must not be mistaken for the remap's
     * separate existing degenerate-window policy. */
    TEST_ASSERT_TRUE(compare_shape(&p, 0.2f, 0.4f, 0.7f, 0.1f,
                                  0.00001f, 0.0f, 0.0f) > 0.0f);
}

static void test_all_height_band_edges_and_weather_channels(void)
{
    JceCloudNoiseParams p;
    jce_cloud_noise_params_default(&p);
    const float edges[] = {0.0f, 0.05f, 0.08f, 0.13f, 0.14f, 0.18f,
                          0.2f, 0.65f, 0.7f, 0.78f, 0.82f, 0.88f, 0.97f, 1.0f};
    const float types[] = {-1.0f, 0.0f, nextafterf(0.5f, 0.0f), 0.5f,
                          nextafterf(0.5f, 1.0f), 1.0f, 2.0f, NAN};
    const float rain[] = {-1.0f, 0.0f, 0.5f, 1.0f, INFINITY, NAN};
    const float coverage[] = {0.0f, 0.25f, 0.5f, 0.75f, 1.0f};
    current->base_port(true, 1.0f);
    reference->base_port(true, 1.0f);
    for (unsigned e = 0; e < sizeof(edges) / sizeof(edges[0]); ++e) {
        const float heights[] = {nextafterf(edges[e], -INFINITY), edges[e],
                                  nextafterf(edges[e], INFINITY)};
        for (unsigned h = 0; h < 3u; ++h) {
            for (unsigned t = 0; t < sizeof(types) / sizeof(types[0]); ++t) {
                for (unsigned r = 0; r < sizeof(rain) / sizeof(rain[0]); ++r) {
                    for (unsigned c = 0; c < sizeof(coverage) / sizeof(coverage[0]); ++c) {
                        p.anvil_bias = (c & 1u) ? 0.0f : 1.0f;
                        compare_shape(&p, 0.1f, 0.9f, 0.3f, heights[h],
                                      coverage[c], types[t], rain[r]);
                    }
                }
            }
        }
    }
}

static JceCloudNoiseParams parameter_case(unsigned which)
{
    JceCloudNoiseParams p;
    jce_cloud_noise_params_default(&p);
    switch (which) {
    case 1u:
        p.period_x = NAN; p.period_y = INFINITY; p.period_z = -1.0f;
        p.base_freq = NAN; p.base_octaves = -100; p.lacunarity = INFINITY;
        p.gain = NAN; p.detail_freq = NAN; p.detail_octaves = 100;
        p.detail_strength = NAN; p.curl_metres = INFINITY;
        p.weather_freq = NAN; p.weather_coverage_bias = NAN;
        p.density_scale = NAN; p.anvil_bias = NAN;
        break;
    case 2u:
        p.period_x = 0.001001f; p.period_y = 0.125f; p.period_z = 0.005f;
        p.base_freq = -1.0f; p.base_octaves = 0; p.lacunarity = 0.0f;
        p.gain = 0.0f; p.detail_freq = 0.0f; p.detail_octaves = 0;
        p.detail_strength = -1.0f; p.curl_metres = -1.0f;
        p.weather_freq = 0.0f; p.weather_coverage_bias = -2.0f;
        p.density_scale = -1.0f; p.anvil_bias = -1.0f;
        break;
    case 3u:
        p.seed = UINT32_MAX;
        p.period_x = 100000000.0f; p.period_y = 100000000.0f;
        p.period_z = 100000000.0f; p.base_freq = 1000.0f;
        p.base_octaves = 99; p.lacunarity = 99.0f; p.gain = 2.0f;
        p.detail_freq = 1000.0f; p.detail_octaves = 99;
        p.detail_strength = 2.0f; p.curl_metres = 999.0f;
        p.weather_freq = 999.0f; p.weather_coverage_bias = 2.0f;
        p.density_scale = 99.0f; p.anvil_bias = 2.0f;
        break;
    case 4u:
        p.seed = 0u; p.period_x = 512.0f; p.period_y = 8192.0f;
        p.period_z = 2048.0f; p.base_freq = 7.5f; p.base_octaves = 5;
        p.detail_freq = 31.5f; p.detail_octaves = 1;
        p.lacunarity = 1.75f; p.gain = 0.3f; p.curl_metres = 123.0f;
        p.density_scale = 2.3f; p.anvil_bias = 0.7f;
        break;
    default: break;
    }
    return p;
}

static void test_public_invalid_inputs_and_sanitized_parameters(void)
{
    const float coordinates[] = {0.0f, -0.0f, -4096.5f, 99999.0f,
                                 FLT_MAX, -FLT_MAX, INFINITY, -INFINITY, NAN};
    const float heights[] = {-1.0f, 0.0f, 0.025f, 0.5f, 1.0f, 2.0f, INFINITY, NAN};
    const float coverage[] = {-INFINITY, -1.0f, -0.0f, 0.0f,
        nextafterf(0.0f, 1.0f), 0.000001f, 0.35f, 1.0f, 2.0f, INFINITY, NAN};
    for (unsigned k = 0; k < 5u; ++k) {
        const JceCloudNoiseParams p = parameter_case(k);
        JceCloudNoiseParams sp;
        jce_cloud_noise_params_sanitize(&p, &sp);
        for (unsigned x = 0; x < sizeof(coordinates) / sizeof(coordinates[0]); ++x) {
            for (unsigned h = 0; h < sizeof(heights) / sizeof(heights[0]); ++h) {
                for (unsigned c = 0; c < sizeof(coverage) / sizeof(coverage[0]); ++c) {
                    const float z = coordinates[(x + 2u) % 9u];
                    const float type = (c & 1u) ? NAN : 0.5f;
                    const float old = reference->density(&p, coordinates[x],
                        400.0f, z, heights[h], coverage[c], type);
                    const float actual = current->density(&p, coordinates[x],
                        400.0f, z, heights[h], coverage[c], type);
                    equal_float_bits(old, actual);
                    equal_float_bits(old, current->prepared(&sp, coordinates[x],
                        400.0f, z, heights[h], coverage[c], type));
                    TEST_ASSERT_TRUE(isfinite(actual));
                }
                equal_float_bits(reference->weather(&p, coordinates[x], 400.0f,
                    12.5f, heights[h]), current->weather(&p, coordinates[x],
                    400.0f, 12.5f, heights[h]));
            }
        }
    }
    equal_float_bits(reference->density(NULL, 10.0f, 300.0f, -7.0f, 0.3f, 1.0f, 0.5f),
                     current->density(NULL, 10.0f, 300.0f, -7.0f, 0.3f, 1.0f, 0.5f));
    equal_float_bits(0.0f, current->prepared(NULL, 0.0f, 0.0f, 0.0f, 0.5f, 1.0f, 0.5f));
}

static float next_fraction(uint32_t *state)
{
    *state = *state * 1664525u + 1013904223u;
    return (float)(*state >> 8) * (1.0f / 16777216.0f);
}

static void test_real_noise_mixed_shape_samples(void)
{
    uint32_t state = 0x43e18a7du;
    unsigned nonzero = 0u;
    for (unsigned k = 0; k < 5u; ++k) {
        const JceCloudNoiseParams p = parameter_case(k);
        JceCloudNoiseParams sp;
        jce_cloud_noise_params_sanitize(&p, &sp);
        for (unsigned i = 0; i < 512u; ++i) {
            const float u = next_fraction(&state), v = next_fraction(&state);
            const float w = next_fraction(&state);
            const float h = next_fraction(&state) * 1.5f - 0.25f;
            const float cov = next_fraction(&state) * 1.25f - 0.125f;
            const float type = next_fraction(&state) * 1.25f - 0.125f;
            const float rain = next_fraction(&state) * 1.25f - 0.125f;
            if (compare_shape(&sp, u, v, w, h, cov, type, rain) > 0.0f) ++nonzero;
        }
    }
    TEST_ASSERT_TRUE_MESSAGE(nonzero > 100u, "real reference must include surviving clouds");
    TEST_ASSERT_TRUE_MESSAGE(current->base_calls() < reference->base_calls(),
        "mixed real samples must eliminate actual base evaluations");
}

typedef struct WeatherPort {
    JceCloudWeather value;
    uint32_t calls;
    uint32_t inputs;
} WeatherPort;

static void weather_port(void *user, float x, float z, JceCloudWeather *out)
{
    WeatherPort *port = (WeatherPort *)user;
    uint32_t xb, zb;
    memcpy(&xb, &x, sizeof(xb));
    memcpy(&zb, &z, sizeof(zb));
    ++port->calls;
    port->inputs = (port->inputs * 16777619u ^ xb) * 16777619u ^ zb;
    *out = port->value;
}

typedef struct ProgressPort {
    uint32_t stop_after;
    uint32_t calls;
    uint32_t completed;
    uint32_t total;
} ProgressPort;

static bool progress_port(void *user, uint32_t completed, uint32_t total)
{
    ProgressPort *port = (ProgressPort *)user;
    ++port->calls;
    port->completed = completed;
    port->total = total;
    return completed < port->stop_after;
}

static void test_complete_volume_atlas_gain_and_cancel_bytes(void)
{
    enum { NX = 7, NY = 11, NZ = 5, TILES = 3, ATLAS = 7 * 11 * 6 };
    float old[ATLAS * 2], actual[ATLAS * 2];
    const JceCloudWeather weather[] = {
        {0.12f, 0.0f, 0.0f}, {1.0f, 0.5f, 0.0f},
        {0.73f, 1.0f, 1.0f}, {NAN, INFINITY, -1.0f}
    };
    for (unsigned k = 0; k < 5u; ++k) {
        JceCloudNoiseParams p = parameter_case(k == 0u ? 0u : 4u);
        WeatherPort wp = {{0}, 0u, 0u}, wr = {{0}, 0u, 0u};
        if (k > 0u) {
            wp.value = wr.value = weather[k - 1u];
            p.weather_fn = weather_port;
        }
        p.weather_user = &wr;
        TEST_ASSERT_TRUE(reference->volume(&p, old, NX, NY, NZ));
        p.weather_user = &wp;
        TEST_ASSERT_TRUE(current->volume(&p, actual, NX, NY, NZ));
        TEST_ASSERT_EQUAL_MEMORY(old, actual, NX * NY * NZ * sizeof(float));
        for (unsigned stop = 0u; stop < 3u; ++stop) {
            const uint32_t stop_after[] = {0u, 2u, UINT32_MAX};
            ProgressPort pr = {stop_after[stop], 0u, 0u, 0u};
            ProgressPort pc = pr;
            memset(old, 0x37, sizeof(old));
            memset(actual, 0xa9, sizeof(actual));
            p.weather_user = &wr;
            const bool expected = reference->atlas(&p, old, NX, NY, NZ, TILES,
                                                   progress_port, &pr);
            p.weather_user = &wp;
            TEST_ASSERT_EQUAL(expected, current->atlas(&p, actual, NX, NY, NZ,
                                                       TILES, progress_port, &pc));
            TEST_ASSERT_EQUAL_MEMORY(old, actual, ATLAS * sizeof(float));
            TEST_ASSERT_EQUAL_MEMORY(&pr, &pc, sizeof(pr));
            pr = (ProgressPort){stop_after[stop], 0u, 0u, 0u};
            pc = pr;
            p.weather_user = &wr;
            const bool shape_expected = reference->shape_atlas(&p, old,
                NX, NY, NZ, TILES, progress_port, &pr);
            p.weather_user = &wp;
            TEST_ASSERT_EQUAL(shape_expected, current->shape_atlas(&p, actual,
                NX, NY, NZ, TILES, progress_port, &pc));
            TEST_ASSERT_EQUAL_MEMORY(old, actual, sizeof(old));
            TEST_ASSERT_EQUAL_MEMORY(&pr, &pc, sizeof(pr));
        }
        TEST_ASSERT_EQUAL_UINT32(wr.calls, wp.calls);
        TEST_ASSERT_EQUAL_UINT32(wr.inputs, wp.inputs);
    }
    TEST_ASSERT_TRUE(current->base_calls() < reference->base_calls());
}

static JceCloudShadowDesc shadow_desc(const JceCloudNoiseParams *p)
{
    JceCloudShadowDesc d;
    memset(&d, 0, sizeof(d));
    d.noise = p;
    d.sun_dir[0] = 0.4f; d.sun_dir[1] = 0.8f; d.sun_dir[2] = -0.25f;
    d.layer_bottom_m = 1500.0f;
    d.layer_top_m = 4000.0f;
    d.extinction = 0.001f;
    d.world_extent_m = 4000.0f;
    d.center_x = 123.0f; d.center_z = -371.0f;
    d.resolution = 16u;
    return d;
}

static void test_real_complete_shadow_and_sliced_publication_bytes(void)
{
    float old[16 * 16], actual[16 * 16];
    for (unsigned k = 0u; k < 4u; ++k) {
        JceCloudNoiseParams p = parameter_case(k == 3u ? 4u : 0u);
        p.weather_coverage_bias = -0.35f + 0.25f * (float)k;
        JceCloudShadowDesc d = shadow_desc(&p);
        if (k == 1u) {
            d.sun_dir[0] = 0.0f; d.sun_dir[1] = 1.0f; d.sun_dir[2] = 0.0f;
        } else if (k == 2u) {
            d.sun_dir[0] = 0.99f; d.sun_dir[1] = 0.06f; d.sun_dir[2] = 0.0f;
            d.layer_bottom_m = -10.0f; d.layer_top_m = 17.0f;
        }
        TEST_ASSERT_TRUE(reference->shadow(&d, old));
        TEST_ASSERT_TRUE(current->shadow(&d, actual));
        TEST_ASSERT_EQUAL_MEMORY(old, actual, sizeof(old));
        memset(actual, 0x91, sizeof(actual));
        TEST_ASSERT_TRUE(current->rows(&d, actual, 5u, 13u));
        TEST_ASSERT_TRUE(current->rows(&d, actual, 13u, 99u));
        TEST_ASSERT_TRUE(current->rows(&d, actual, 0u, 5u));
        TEST_ASSERT_EQUAL_MEMORY(old, actual, sizeof(old));
    }
    TEST_ASSERT_TRUE_MESSAGE(current->base_calls() < reference->base_calls() * 2u,
        "full and sliced maps must remove zero-contribution base evaluations");
}

static void test_shadow_descriptor_and_height_boundary_compatibility(void)
{
    float old[16 * 16], actual[16 * 16];
    for (unsigned k = 0u; k < 13u; ++k) {
        JceCloudShadowDesc d = shadow_desc(NULL);
        switch (k) {
        case 0u: d.resolution = 0u; break;
        case 1u: d.resolution = 1025u; break;
        case 2u: d.world_extent_m = NAN; break;
        case 3u: d.world_extent_m = 0.0f; break;
        case 4u: d.sun_dir[1] = NAN; break;
        case 5u: d.sun_dir[1] = -1.0f; break;
        case 6u: d.layer_top_m = d.layer_bottom_m; break;
        case 7u: d.layer_top_m = NAN; break;
        case 8u: d.layer_top_m = INFINITY; break;
        case 9u: d.layer_bottom_m = -INFINITY; break;
        case 10u: d.center_x = NAN; break;
        case 11u: d.layer_top_m = nextafterf(d.layer_bottom_m, INFINITY); break;
        default: break;
        }
        memset(old, 0x62, sizeof(old));
        memset(actual, 0x62, sizeof(actual));
        TEST_ASSERT_EQUAL(reference->shadow(&d, old), current->shadow(&d, actual));
        TEST_ASSERT_EQUAL_MEMORY(old, actual, sizeof(old));
        TEST_ASSERT_EQUAL(reference->rows(&d, old, 10u, 3u),
                          current->rows(&d, actual, 10u, 3u));
        TEST_ASSERT_EQUAL_MEMORY(old, actual, sizeof(old));
    }
    TEST_ASSERT_FALSE(current->shadow(NULL, actual));
    JceCloudShadowDesc d = shadow_desc(NULL);
    TEST_ASSERT_FALSE(current->shadow(&d, NULL));
}

int main(void)
{
    UNITY_BEGIN();
    RUN_TEST(test_empty_height_skips_base_and_keeps_gain);
    RUN_TEST(test_coverage_rounding_and_positive_boundary);
    RUN_TEST(test_all_height_band_edges_and_weather_channels);
    RUN_TEST(test_public_invalid_inputs_and_sanitized_parameters);
    RUN_TEST(test_real_noise_mixed_shape_samples);
    RUN_TEST(test_complete_volume_atlas_gain_and_cancel_bytes);
    RUN_TEST(test_real_complete_shadow_and_sliced_publication_bytes);
    RUN_TEST(test_shadow_descriptor_and_height_boundary_compatibility);
    return UNITY_END();
}
