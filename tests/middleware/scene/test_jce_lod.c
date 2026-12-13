/* test_jce_lod.c
 *
 * Pure-math unit tests for the distance-based LOD selector.  The picker
 * is a hysteresis-driven state machine, so we exercise every transition:
 *   - nominal selection (no prior level)
 *   - step-down when distance crosses thr*(1+h)
 *   - step-up when distance crosses thr_prev*(1-h)
 *   - dead-zone preservation
 *   - cull beyond the last level (only when explicit, not FLT_MAX)
 *   - hysteresis clamping (sane default when caller passes garbage)
 *
 * No real JceMesh is allocated; the picker never dereferences the mesh
 * pointer, so we hand it small sentinel structures.
 */

#include <jce/middleware/scene/jce_lod.h>

#include <float.h>
#include <string.h>

#include "unity.h"

void setUp(void)    {}
void tearDown(void) {}

struct JceMesh { int id; };
static struct JceMesh high_mesh = { 1 };
static struct JceMesh mid_mesh  = { 2 };
static struct JceMesh low_mesh  = { 3 };

static void test_init_resets_and_defaults(void)
{
    JceLodGroup g;
    memset(&g, 0xAA, sizeof(g));
    jce_lod_init(&g);
    TEST_ASSERT_EQUAL_INT(0, g.count);
    TEST_ASSERT_FLOAT_WITHIN(1e-6f, 0.05f, g.hysteresis);

    jce_lod_init(NULL);
}

static void test_setup_packs_levels_and_caps_last(void)
{
    JceLodGroup g;
    jce_lod_setup(&g, &high_mesh, 10.0f, &mid_mesh, 30.0f, &low_mesh, 80.0f);
    TEST_ASSERT_EQUAL_INT(3, g.count);
    TEST_ASSERT_EQUAL_PTR(&high_mesh, g.levels[0].mesh);
    TEST_ASSERT_EQUAL_PTR(&mid_mesh,  g.levels[1].mesh);
    TEST_ASSERT_EQUAL_PTR(&low_mesh,  g.levels[2].mesh);
    TEST_ASSERT_FLOAT_WITHIN(1e-4f, 10.0f, g.levels[0].distance);
    TEST_ASSERT_FLOAT_WITHIN(1e-4f, 30.0f, g.levels[1].distance);
    TEST_ASSERT_TRUE(g.levels[2].distance >= FLT_MAX * 0.5f);
}

static void test_setup_skips_null_slots(void)
{
    JceLodGroup g;
    jce_lod_setup(&g, &high_mesh, 25.0f, NULL, 0.0f, NULL, 0.0f);
    TEST_ASSERT_EQUAL_INT(1, g.count);
    TEST_ASSERT_EQUAL_PTR(&high_mesh, g.levels[0].mesh);
    TEST_ASSERT_TRUE(g.levels[0].distance >= FLT_MAX * 0.5f);
}

static void test_pick_returns_minus_one_for_empty(void)
{
    JceLodGroup g;
    jce_lod_init(&g);
    TEST_ASSERT_EQUAL_INT(-1, jce_lod_pick(&g, 5.0f, -1));
    TEST_ASSERT_EQUAL_INT(-1, jce_lod_pick(NULL, 5.0f, -1));
}

static void test_pick_nominal_no_prev(void)
{
    JceLodGroup g;
    jce_lod_setup(&g, &high_mesh, 10.0f, &mid_mesh, 30.0f, &low_mesh, 80.0f);
    TEST_ASSERT_EQUAL_INT(0, jce_lod_pick(&g,  5.0f, -1));
    TEST_ASSERT_EQUAL_INT(1, jce_lod_pick(&g, 20.0f, -1));
    TEST_ASSERT_EQUAL_INT(2, jce_lod_pick(&g, 1.0e9f, -1));
}

static void test_pick_step_down_requires_hysteresis(void)
{
    JceLodGroup g;
    jce_lod_setup(&g, &high_mesh, 10.0f, &mid_mesh, 30.0f, &low_mesh, 80.0f);
    g.hysteresis = 0.10f;
    TEST_ASSERT_EQUAL_INT(0, jce_lod_pick(&g, 10.5f, 0));
    TEST_ASSERT_EQUAL_INT(1, jce_lod_pick(&g, 11.5f, 0));
    TEST_ASSERT_EQUAL_INT(1, jce_lod_pick(&g, 200.0f, 0));
}

static void test_pick_step_up_requires_hysteresis(void)
{
    JceLodGroup g;
    jce_lod_setup(&g, &high_mesh, 10.0f, &mid_mesh, 30.0f, &low_mesh, 80.0f);
    g.hysteresis = 0.10f;
    TEST_ASSERT_EQUAL_INT(1, jce_lod_pick(&g, 9.5f, 1));
    TEST_ASSERT_EQUAL_INT(0, jce_lod_pick(&g, 8.5f, 1));
}

static void test_pick_dead_zone_keeps_prev(void)
{
    JceLodGroup g;
    jce_lod_setup(&g, &high_mesh, 10.0f, &mid_mesh, 30.0f, &low_mesh, 80.0f);
    g.hysteresis = 0.10f;
    TEST_ASSERT_EQUAL_INT(1, jce_lod_pick(&g, 20.0f, 1));
    TEST_ASSERT_EQUAL_INT(1, jce_lod_pick(&g, 31.0f, 1));
}

static void test_pick_cull_only_when_last_threshold_finite(void)
{
    JceLodGroup g;
    jce_lod_init(&g);
    g.levels[0].mesh = &high_mesh;
    g.levels[0].distance = 10.0f;
    g.levels[1].mesh = &low_mesh;
    g.levels[1].distance = 50.0f;
    g.count = 2;
    g.hysteresis = 0.10f;
    TEST_ASSERT_EQUAL_INT(-1, jce_lod_pick(&g, 1000.0f, 1));
    g.levels[1].distance = FLT_MAX;
    TEST_ASSERT_EQUAL_INT(1, jce_lod_pick(&g, 1000.0f, 1));
}

static void test_pick_invalid_hysteresis_falls_back_to_default(void)
{
    JceLodGroup g;
    jce_lod_setup(&g, &high_mesh, 10.0f, &mid_mesh, 30.0f, NULL, 0.0f);
    g.hysteresis = -1.0f;
    TEST_ASSERT_EQUAL_INT(0, jce_lod_pick(&g, 10.4f, 0));
    TEST_ASSERT_EQUAL_INT(1, jce_lod_pick(&g, 10.6f, 0));
    g.hysteresis = 0.9f;
    TEST_ASSERT_EQUAL_INT(1, jce_lod_pick(&g, 10.6f, 0));
}

static void test_pick_invalid_prev_treated_as_first_call(void)
{
    JceLodGroup g;
    jce_lod_setup(&g, &high_mesh, 10.0f, &mid_mesh, 30.0f, NULL, 0.0f);
    TEST_ASSERT_EQUAL_INT(0, jce_lod_pick(&g, 5.0f, 99));
    TEST_ASSERT_EQUAL_INT(1, jce_lod_pick(&g, 25.0f, -42));
}

/* Exercise the renderer's actual state tables without a graphics context.
 * These private ports only supply storage, time and counted allocation. */
#include <stdbool.h>
#include <stdlib.h>
typedef struct { uint32_t entity; uint8_t value; bool touched; } SrLodStateEntry;
typedef struct { uint32_t entity; float first_seen; bool touched, done; } SrFadeStateEntry;
typedef struct {
    SrLodStateEntry *lod_state;
    SrFadeStateEntry *fade_state;
    uint32_t lod_state_cap, lod_state_count, fade_state_cap, fade_state_count;
    float fade_time;
} JceSceneRenderer;
static unsigned state_allocs;
static bool refuse_growth;
static void *state_calloc(size_t count, size_t size)
{
    ++state_allocs;
    return refuse_growth ? NULL : calloc(count, size);
}
#define JCE_CALLOC state_calloc
#define JCE_FREE free
#define JCE_SR_FADE_DURATION 0.4f
#define sr_lod_state_prune test_lod_prune
#define sr_fade_state_prune test_fade_prune
#define sr_fade_factor_for_entity test_fade_factor
#include "../../../engine/src/middleware/scene/jce_sr_lod_state.inc.h"
#undef sr_lod_state_prune
#undef sr_fade_state_prune
#undef sr_fade_factor_for_entity
#undef JCE_SR_FADE_DURATION
#undef JCE_CALLOC
#undef JCE_FREE

static void test_state_overwrites_do_not_resize(void)
{
    JceSceneRenderer sr = {0};
    sr.fade_time = 1;
    refuse_growth = false;
    for (uint32_t i = 1; i <= 511; ++i) {
        sr_lod_state_set(&sr, i, 2);
        test_fade_factor(&sr, i);
    }
    state_allocs = 0;
    for (uint32_t i = 1; i <= 511; ++i) {
        sr_lod_state_set(&sr, i, 3);
        test_fade_factor(&sr, i);
    }
    unsigned retries = state_allocs;
    sr_lod_state_set(&sr, 512, 1);
    test_fade_factor(&sr, 512);
    refuse_growth = true;
    sr.fade_time = 1.2f;
    sr_lod_state_set(&sr, 1, 4);
    float age = test_fade_factor(&sr, 1);
    unsigned updates = state_allocs;
    sr_lod_state_set(&sr, 513, 5);
    test_fade_factor(&sr, 513);
    refuse_growth = false;
    TEST_ASSERT_EQUAL_UINT(512, sr.lod_state_count);
    TEST_ASSERT_EQUAL_UINT(512, sr.fade_state_count);
    state_allocs = 0;
    sr_lod_state_set(&sr, 513, 5);
    test_fade_factor(&sr, 513);
    uint8_t previous = sr_lod_state_get(&sr, 1);
    free(sr.lod_state);
    free(sr.fade_state);
    TEST_ASSERT_EQUAL_UINT(0, retries);
    TEST_ASSERT_EQUAL_UINT(0, updates);
    TEST_ASSERT_EQUAL_UINT(2, state_allocs);
    TEST_ASSERT_EQUAL_UINT(4, previous);
    TEST_ASSERT_FLOAT_WITHIN(1e-5f, .5f, age);
}

/* Same home bucket 15, then wrap to 0 and 1. Retire both predecessors. */
static void test_lod_prune_keeps_colliding_survivor(void)
{
    SrLodStateEntry entries[16] = {0};
    JceSceneRenderer sr = {0};
    sr.lod_state = entries;
    sr.lod_state_cap = 16;
    sr_lod_state_set(&sr, 15, 2);
    sr_lod_state_set(&sr, 31, 3);
    sr_lod_state_set(&sr, 47, 4);
    test_lod_prune(&sr);
    TEST_ASSERT_EQUAL_UINT(4, sr_lod_state_get(&sr, 47));
    test_lod_prune(&sr);
    TEST_ASSERT_EQUAL_UINT(1, sr.lod_state_count);
    TEST_ASSERT_EQUAL_UINT(4, sr_lod_state_get(&sr, 47));
    sr_lod_state_set(&sr, 47, 2);
    TEST_ASSERT_EQUAL_UINT(1, sr.lod_state_count);
}

static void test_fade_prune_preserves_age_and_completion(void)
{
    SrFadeStateEntry entries[16] = {0};
    JceSceneRenderer sr = {0};
    sr.fade_state = entries;
    sr.fade_state_cap = 16;
    sr.fade_time = 1;
    test_fade_factor(&sr, 15);
    test_fade_factor(&sr, 31);
    test_fade_factor(&sr, 47);
    test_fade_prune(&sr);
    sr.fade_time = 1.1f;
    test_fade_factor(&sr, 47);
    test_fade_prune(&sr);
    sr.fade_time = 1.2f;
    TEST_ASSERT_FLOAT_WITHIN(1e-5f, .5f, test_fade_factor(&sr, 47));
    sr.fade_time = 2;
    TEST_ASSERT_EQUAL_FLOAT(1, test_fade_factor(&sr, 47));
    test_fade_prune(&sr);
    test_fade_prune(&sr);
    TEST_ASSERT_EQUAL_FLOAT(1, test_fade_factor(&sr, 47));
    TEST_ASSERT_EQUAL_UINT(1, sr.fade_state_count);
}

int main(void)
{
    UNITY_BEGIN();
    RUN_TEST(test_init_resets_and_defaults);
    RUN_TEST(test_setup_packs_levels_and_caps_last);
    RUN_TEST(test_setup_skips_null_slots);
    RUN_TEST(test_pick_returns_minus_one_for_empty);
    RUN_TEST(test_pick_nominal_no_prev);
    RUN_TEST(test_pick_step_down_requires_hysteresis);
    RUN_TEST(test_pick_step_up_requires_hysteresis);
    RUN_TEST(test_pick_dead_zone_keeps_prev);
    RUN_TEST(test_pick_cull_only_when_last_threshold_finite);
    RUN_TEST(test_pick_invalid_hysteresis_falls_back_to_default);
    RUN_TEST(test_pick_invalid_prev_treated_as_first_call);
    RUN_TEST(test_state_overwrites_do_not_resize);
    RUN_TEST(test_lod_prune_keeps_colliding_survivor);
    RUN_TEST(test_fade_prune_preserves_age_and_completion);
    return UNITY_END();
}
