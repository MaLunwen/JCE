/* Actual shared-shader selectors and renderer uniform block, with typed ports.
 * No shader noise/derivatives, real scene/FFT evolution, pixels or GPU proof. */
#include "unity.h"
#include <stdbool.h>
#include <stdint.h>
#include <string.h>
#include <jce/middleware/scene/jce_scene_water_normal_detail.h>
#include JCE_WATER_DETAIL_VALIDATION

typedef struct { float x, y, z, w; } WaterDetailUniform;
static float clamp(float value, float low, float high)
{
    return value < low ? low : value > high ? high : value;
}
#include JCE_WATER_DETAIL_ACTUAL

typedef struct { uint16_t idx; } WaterBindingHandle;
typedef struct { WaterBindingHandle u_water_normal_detail; } WaterBindingRenderer;
static JceWaterNormalDetailComponent binding_value;
static bool binding_present, binding_enabled, binding_bad_name;
static unsigned binding_calls, binding_gets, binding_phases;
static float binding_tuple[4];
static double binding_phase;
static const JceWaterNormalDetailComponent *binding_get(JceScene *scene, JceEntity entity)
{
    (void)scene; (void)entity; ++binding_gets;
    return binding_present ? &binding_value : NULL;
}
static int binding_find(const char *name)
{
    binding_bad_name |= strcmp(name, "WaterNormalDetail") != 0;
    return 17;
}
static bool binding_is_enabled(JceScene *scene, JceEntity entity, int component)
{
    (void)scene; (void)entity; binding_bad_name |= component != 17;
    return binding_enabled;
}
static double binding_field_phase(const void *field)
{
    binding_bad_name |= field == NULL; ++binding_phases;
    return binding_phase;
}
static void binding_set_uniform(WaterBindingHandle handle, const void *value, uint16_t count)
{
    binding_bad_name |= handle.idx != 3 || count != 1;
    memcpy(binding_tuple, value, sizeof(binding_tuple)); ++binding_calls;
}

#define BGFX_HANDLE_IS_VALID(handle) ((handle).idx != UINT16_MAX)
#define jce_scene_get_water_normal_detail binding_get
#define jce_component_find binding_find
#define jce_scene_comp_enabled binding_is_enabled
#define jce_water_field_phase binding_field_phase
#define bgfx_set_uniform binding_set_uniform
static void bind_actual(int authored, int actual, bool field, bool legacy, bool valid_handle, float time)
{
    JceWaterComponent water = {0};
    water.water_mode = authored;
    const JceWaterComponent *wc = &water;
    WaterBindingRenderer renderer = {{(uint16_t)(valid_handle ? 3 : UINT16_MAX)}};
    WaterBindingRenderer *sr = &renderer;
    const bool legacy_gl21 = legacy;
    const int water_mode = actual;
    const void *wfield = field ? &binding_phase : NULL;
    float wtime[4] = {time, 0.0f, 0.0f, 0.0f};
    JceScene *scene = NULL;
    JceEntity e = 0;
#include JCE_WATER_DETAIL_BIND_ACTUAL
}
#undef BGFX_HANDLE_IS_VALID
#undef jce_scene_get_water_normal_detail
#undef jce_component_find
#undef jce_scene_comp_enabled
#undef jce_water_field_phase
#undef bgfx_set_uniform

static void assert_binding(float low, float high, float strength, float phase)
{
    const float expected[4] = {low, high, strength, phase};
    TEST_ASSERT_EQUAL_MEMORY(expected, binding_tuple, sizeof(expected));
    TEST_ASSERT_FALSE(binding_bad_name);
}
void setUp(void)
{
    memset(&binding_value, 0, sizeof(binding_value));
    binding_value.struct_size = sizeof(binding_value);
    binding_value.version = JCE_WATER_NORMAL_DETAIL_COMPONENT_VERSION;
    binding_value.frequency_low = 6.0f; binding_value.frequency_high = 16.0f;
    binding_value.strength = .14f;
    binding_present = binding_enabled = true; binding_bad_name = false;
    binding_calls = binding_gets = binding_phases = 0;
    binding_phase = 12.5;
    for (unsigned i = 0; i < 4; ++i) binding_tuple[i] = 777.0f;
}
void tearDown(void) {}

/* 0=no micro branch, 1=authored branch, 2=legacy static branch. A selected
 * authored branch with strength zero still produces zero authored slope. */
static int select_branch(float mode, float radius_inverse, float low, float high,
    float strength, float eye_y, float submerged, float ice)
{
    const WaterDetailUniform water_mode = {mode, 128.0f, 0.0f, 0.0f};
    const WaterDetailUniform params = {0.0f, 0.015f, 0.0f, radius_inverse};
    const WaterDetailUniform absorb = {0.0f, 0.0f, 0.0f, submerged};
    const WaterDetailUniform eye = {33.0f, eye_y, -48.0f, 0.0f};
    const WaterDetailUniform detail = {low, high, strength, 2.0f};
    const WaterDetailUniform shading = {0.0f, 0.0f, 0.0f, ice};
    return water_detail_actual_selector(water_mode, params, absorb, eye, detail, shading);
}

static void test_bounded_fft_explicit(void)
{ TEST_ASSERT_EQUAL_INT(1, select_branch(1, 0, 6, 16, .14f, 3, 0, 0)); }
static void test_bounded_fft_reversed_frequencies(void)
{ TEST_ASSERT_EQUAL_INT(1, select_branch(1, 0, 16, 6, .14f, 3, 0, 0)); }
static void test_bounded_fft_absent_or_disabled_zero_transport(void)
{ TEST_ASSERT_EQUAL_INT(0, select_branch(1, 0, 0, 0, 0, 3, 0, 0)); }
static void test_bounded_fft_full_strength(void)
{ TEST_ASSERT_EQUAL_INT(1, select_branch(1, 0, 6, 16, 1, 3, 0, 0)); }
static void test_bounded_fft_zero_strength(void)
{ TEST_ASSERT_EQUAL_INT(0, select_branch(1, 0, 6, 16, 0, 3, 0, 0)); }
static void test_gerstner_admits_explicit_transport(void)
{ TEST_ASSERT_EQUAL_INT(1, select_branch(0, 0, 6, 16, .14f, 3, 0, 0)); }
static void test_gerstner_absent_and_zero_strength_stay_off(void)
{
    TEST_ASSERT_EQUAL_INT(0, select_branch(0, 0, 0, 0, 0, 3, 0, 0));
    TEST_ASSERT_EQUAL_INT(0, select_branch(0, 0, 6, 16, 0, 3, 0, 0));
}
static void test_gerstner_preserves_eye_and_ice_gates(void)
{
    TEST_ASSERT_EQUAL_INT(0, select_branch(0, 0, 6, 16, .14f, 3, 1, 0));
    TEST_ASSERT_EQUAL_INT(0, select_branch(0, 0, 6, 16, .14f, 0, 0, 0));
    TEST_ASSERT_EQUAL_INT(0, select_branch(0, 0, 6, 16, .14f, 3, 0, 1));
    TEST_ASSERT_EQUAL_INT(1, select_branch(0, 0, 6, 16, .14f, .015f, 0, .5f));
}
static void test_stylized_rejects_explicit_transport(void)
{ TEST_ASSERT_EQUAL_INT(0, select_branch(2, 0, 6, 16, .14f, 3, 0, 0)); }
static void test_analytic_fallback_zero_transport(void)
{ TEST_ASSERT_EQUAL_INT(0, select_branch(0, 0, 0, 0, 0, 3, 0, 0)); }
static void test_bounded_fft_submerged(void)
{ TEST_ASSERT_EQUAL_INT(0, select_branch(1, 0, 6, 16, .14f, 3, 1, 0)); }
static void test_bounded_fft_eye_below_base(void)
{ TEST_ASSERT_EQUAL_INT(0, select_branch(1, 0, 6, 16, .14f, 0, 0, 0)); }
static void test_bounded_fft_full_ice(void)
{ TEST_ASSERT_EQUAL_INT(0, select_branch(1, 0, 6, 16, .14f, 3, 0, 1)); }
static void test_bounded_fft_partial_ice(void)
{ TEST_ASSERT_EQUAL_INT(1, select_branch(1, 0, 6, 16, .14f, 3, 0, .5f)); }
static void test_ocean_keeps_legacy_static(void)
{ TEST_ASSERT_EQUAL_INT(2, select_branch(1, .001f, 0, 0, 0, 3, 0, 0)); }
static void test_ocean_keeps_explicit(void)
{ TEST_ASSERT_EQUAL_INT(1, select_branch(1, .001f, 6, 16, .14f, 3, 0, 0)); }
static void test_ocean_zero_strength_does_not_restore_static(void)
{ TEST_ASSERT_EQUAL_INT(1, select_branch(1, .001f, 6, 16, 0, 3, 0, 0)); }
static void test_ocean_submerged(void)
{ TEST_ASSERT_EQUAL_INT(0, select_branch(1, .001f, 6, 16, .14f, 3, 1, 0)); }
static void test_bounded_fft_eye_exactly_at_base(void)
{ TEST_ASSERT_EQUAL_INT(1, select_branch(1, 0, 6, 16, .14f, .015f, 0, 0)); }

static void test_binding_gerstner_uses_existing_scene_time_without_field(void)
{
    bind_actual(0, 0, false, false, true, 31.25f);
    TEST_ASSERT_EQUAL_UINT(1, binding_calls);
    TEST_ASSERT_EQUAL_UINT(0, binding_phases);
    assert_binding(6, 16, .14f, 31.25f);
}
static void test_binding_gerstner_does_not_borrow_retained_fft_phase(void)
{
    bind_actual(0, 0, true, false, true, 99.0f);
    TEST_ASSERT_EQUAL_UINT(0, binding_phases);
    assert_binding(6, 16, .14f, 99);
}
static void test_binding_fft_keeps_evaluated_frozen_phase(void)
{
    binding_phase = 0;
    bind_actual(1, 1, true, false, true, 99);
    assert_binding(6, 16, .14f, 0);
    bind_actual(1, 1, true, false, true, 101);
    TEST_ASSERT_EQUAL_UINT(2, binding_phases);
    assert_binding(6, 16, .14f, 0);
}
static void test_binding_fft_analytic_fallback_stays_zero_with_or_without_field(void)
{
    bind_actual(1, 0, false, false, true, 99);
    assert_binding(0, 0, 0, 0);
    bind_actual(1, 0, true, false, true, 101);
    TEST_ASSERT_EQUAL_UINT(0, binding_gets);
    TEST_ASSERT_EQUAL_UINT(0, binding_phases);
    assert_binding(0, 0, 0, 0);
}
static void test_binding_missing_component_resets_prior_gerstner_tuple(void)
{
    bind_actual(0, 0, false, false, true, 99);
    binding_present = false;
    bind_actual(0, 0, false, false, true, 100);
    TEST_ASSERT_EQUAL_UINT(2, binding_calls);
    assert_binding(0, 0, 0, 0);
}
static void test_binding_disabled_or_invalid_component_resets_tuple(void)
{
    binding_enabled = false;
    bind_actual(0, 0, false, false, true, 99);
    assert_binding(0, 0, 0, 0);
    binding_enabled = true; binding_value.frequency_low = .09f;
    bind_actual(0, 0, false, false, true, 100);
    assert_binding(0, 0, 0, 0);
}
static void test_binding_zero_strength_remains_authored_zero_not_legacy_fallback(void)
{
    binding_value.strength = 0;
    bind_actual(0, 0, false, false, true, 99);
    assert_binding(6, 16, 0, 99);
    bind_actual(1, 1, true, false, true, 101);
    assert_binding(6, 16, 0, 12.5f);
}
static void test_binding_stylized_and_no_actual_fft_field_stay_zero(void)
{
    bind_actual(2, 2, true, false, true, 99);
    assert_binding(0, 0, 0, 0);
    bind_actual(1, 1, false, false, true, 101);
    assert_binding(0, 0, 0, 0);
}
static void test_binding_compatibility_and_missing_uniform_do_not_submit(void)
{
    bind_actual(0, 0, false, true, true, 99);
    bind_actual(0, 0, false, false, false, 99);
    TEST_ASSERT_EQUAL_UINT(0, binding_calls);
    TEST_ASSERT_EQUAL_UINT(0, binding_gets);
}

int main(void)
{
    UNITY_BEGIN();
    RUN_TEST(test_bounded_fft_explicit);
    RUN_TEST(test_bounded_fft_reversed_frequencies);
    RUN_TEST(test_bounded_fft_absent_or_disabled_zero_transport);
    RUN_TEST(test_bounded_fft_full_strength);
    RUN_TEST(test_bounded_fft_zero_strength);
    RUN_TEST(test_gerstner_admits_explicit_transport);
    RUN_TEST(test_gerstner_absent_and_zero_strength_stay_off);
    RUN_TEST(test_gerstner_preserves_eye_and_ice_gates);
    RUN_TEST(test_stylized_rejects_explicit_transport);
    RUN_TEST(test_analytic_fallback_zero_transport);
    RUN_TEST(test_bounded_fft_submerged);
    RUN_TEST(test_bounded_fft_eye_below_base);
    RUN_TEST(test_bounded_fft_full_ice);
    RUN_TEST(test_bounded_fft_partial_ice);
    RUN_TEST(test_ocean_keeps_legacy_static);
    RUN_TEST(test_ocean_keeps_explicit);
    RUN_TEST(test_ocean_zero_strength_does_not_restore_static);
    RUN_TEST(test_ocean_submerged);
    RUN_TEST(test_bounded_fft_eye_exactly_at_base);
    RUN_TEST(test_binding_gerstner_uses_existing_scene_time_without_field);
    RUN_TEST(test_binding_gerstner_does_not_borrow_retained_fft_phase);
    RUN_TEST(test_binding_fft_keeps_evaluated_frozen_phase);
    RUN_TEST(test_binding_fft_analytic_fallback_stays_zero_with_or_without_field);
    RUN_TEST(test_binding_missing_component_resets_prior_gerstner_tuple);
    RUN_TEST(test_binding_disabled_or_invalid_component_resets_tuple);
    RUN_TEST(test_binding_zero_strength_remains_authored_zero_not_legacy_fallback);
    RUN_TEST(test_binding_stylized_and_no_actual_fft_field_stay_zero);
    RUN_TEST(test_binding_compatibility_and_missing_uniform_do_not_submit);
    return UNITY_END();
}
