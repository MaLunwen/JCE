/* A neutral character must rest on walkable slopes without suppressing
 * gravity, jumps, unsupported falls, or collision impulses. Real Bullet;
 * positions and velocities are sampled AFTER each public physics step. */
#include <jce/middleware/physics/jce_physics.h>
#include <jce/os/core/jce_math.h>
#include <math.h>
#include <stdio.h>
#include <string.h>
#include "unity.h"

void setUp(void) {}
void tearDown(void) {}

#define DT (1.0f / 60.0f)
#define SLOPE_RAD (18.0f * JCE_DEG2RAD)

static JcePhysicsWorld *make_world(void)
{
    JcePhysicsWorldDesc d;
    memset(&d, 0, sizeof d);
    d.gravity = jce_v3(0, -9.81f, 0);
    d.fixed_timestep = DT;
    d.max_sub_steps = 4;
    d.max_bodies = 32;
    return jce_physics_create(&d);
}

static JceBodyHandle make_slope(JcePhysicsWorld *w, float radians)
{
    JceBodyDesc d;
    memset(&d, 0, sizeof d);
    d.type = JCE_BODY_STATIC;
    d.shape = JCE_SHAPE_BOX;
    d.half_extents = jce_v3(20, 1, 20);
    d.rotation = jce_q_from_axis_angle(jce_v3(1, 0, 0), radians);
    /* Top plane crosses the origin; its normal leans toward -Z. */
    d.position = jce_v3(0, -1.0f / cosf(radians), 0);
    d.friction = 1.0f;
    JceBodyHandle b = jce_physics_body_create(w, &d);
    TEST_ASSERT_TRUE(jce_body_valid(b));
    return b;
}

static JceCharacterHandle make_character(JcePhysicsWorld *w, jce_vec3 p)
{
    JceCharacterDesc d;
    memset(&d, 0, sizeof d);
    d.position = p;
    d.height = 1.8f;
    d.radius = 0.34f;
    d.step_height = 0.3f;
    d.max_slope_deg = 45;
    d.accel = 35;
    d.jump_speed = 5;
    d.gravity = 9.81f;
    JceCharacterHandle ch = jce_physics_character_create(w, &d);
    TEST_ASSERT_TRUE(jce_character_valid(ch));
    return ch;
}

static void neutral_steps(JcePhysicsWorld *w, JceCharacterHandle ch, int count)
{
    for (int i = 0; i < count; ++i) {
        jce_physics_character_move(w, ch, jce_v3(0, 0, 0), DT);
        jce_physics_step(w, DT);
    }
}

static jce_vec3 position(JcePhysicsWorld *w, JceCharacterHandle ch)
{
    jce_vec3 p = jce_v3(0, 0, 0);
    jce_physics_character_get_position(w, ch, &p);
    return p;
}

static jce_vec3 velocity(JcePhysicsWorld *w, JceCharacterHandle ch)
{
    jce_vec3 v = jce_v3(0, 0, 0);
    jce_physics_character_get_velocity(w, ch, &v);
    return v;
}

static void assert_idle_on_slope(float radians)
{
    JcePhysicsWorld *w = make_world();
    TEST_ASSERT_NOT_NULL(w);
    make_slope(w, radians);
    JceCharacterHandle ch = make_character(w, jce_v3(0, 2, 0));
    neutral_steps(w, ch, 120);
    TEST_ASSERT_TRUE_MESSAGE(jce_physics_character_is_grounded(w, ch),
                             "fixture never reached walkable support");
    jce_vec3 a = position(w, ch);
    neutral_steps(w, ch, 300);
    jce_vec3 b = position(w, ch), v = velocity(w, ch);
    jce_physics_destroy(w);
    float horizontal = hypotf(b.x - a.x, b.z - a.z);
    printf("slope.idle degrees=%.2f delta=(%.6f,%.6f,%.6f) poststep_velocity=(%.6f,%.6f,%.6f)\n",
           (double)(radians * JCE_RAD2DEG), (double)(b.x - a.x),
           (double)(b.y - a.y), (double)(b.z - a.z),
           (double)v.x, (double)v.y, (double)v.z);
    TEST_ASSERT_FLOAT_WITHIN_MESSAGE(0.01f, 0, horizontal,
                                     "zero command drifted on walkable support for five seconds");
    TEST_ASSERT_FLOAT_WITHIN_MESSAGE(0.005f, 0, hypotf(v.x, v.z),
                                     "contact regenerated downhill post-step velocity");
}

static void test_neutral_character_rests_on_flat_support(void)
{
    assert_idle_on_slope(0);
}

static void test_neutral_character_rests_on_walkable_slope(void)
{
    assert_idle_on_slope(SLOPE_RAD);
}

static void test_unwalkable_slope_still_slides(void)
{
    JcePhysicsWorld *w = make_world();
    TEST_ASSERT_NOT_NULL(w);
    make_slope(w, 60.0f * JCE_DEG2RAD);
    JceCharacterHandle ch = make_character(w, jce_v3(0, 3, 0));
    neutral_steps(w, ch, 90);
    jce_vec3 a = position(w, ch);
    bool grounded = jce_physics_character_is_grounded(w, ch);
    neutral_steps(w, ch, 60);
    jce_vec3 b = position(w, ch);
    jce_physics_destroy(w);
    TEST_ASSERT_FALSE_MESSAGE(grounded, "steep fixture incorrectly reports walkable support");
    TEST_ASSERT_TRUE_MESSAGE(b.y < a.y - 0.10f && b.z > a.z + 0.10f,
                             "idle stabilization prevented steep-slope sliding");
}

static void test_jump_leaves_walkable_support(void)
{
    JcePhysicsWorld *w = make_world();
    TEST_ASSERT_NOT_NULL(w);
    make_slope(w, SLOPE_RAD);
    JceCharacterHandle ch = make_character(w, jce_v3(0, 2, 0));
    neutral_steps(w, ch, 120);
    jce_vec3 a = position(w, ch);
    TEST_ASSERT_TRUE(jce_physics_character_jump(w, ch));
    neutral_steps(w, ch, 12);
    jce_vec3 b = position(w, ch), v = velocity(w, ch);
    bool grounded = jce_physics_character_is_grounded(w, ch);
    jce_physics_destroy(w);
    TEST_ASSERT_FALSE(grounded);
    TEST_ASSERT_TRUE_MESSAGE(b.y > a.y + 0.5f && v.y > 2,
                             "idle stabilization consumed the upward jump");
}

static void test_nearby_support_does_not_hold_an_unsupported_capsule(void)
{
    JcePhysicsWorld *w = make_world();
    TEST_ASSERT_NOT_NULL(w);
    make_slope(w, SLOPE_RAD);
    /* Within the probe's 20 cm reach, but not in contact with the plane. */
    JceCharacterHandle ch = make_character(w, jce_v3(0, 1.03f, 0));
    jce_vec3 a = position(w, ch);
    neutral_steps(w, ch, 3);
    jce_vec3 b = position(w, ch), v = velocity(w, ch);
    jce_physics_destroy(w);
    TEST_ASSERT_TRUE_MESSAGE(b.y < a.y - 0.01f && v.y < -0.4f,
                             "a nearby ray hit suppressed unsupported falling");
    TEST_ASSERT_FLOAT_WITHIN_MESSAGE(0.001f, 0, b.z - a.z,
                                     "idle support force was applied before contact");
}

static void test_collision_impulse_can_move_a_neutral_character(void)
{
    JcePhysicsWorld *w = make_world();
    TEST_ASSERT_NOT_NULL(w);
    make_slope(w, SLOPE_RAD);
    JceCharacterHandle ch = make_character(w, jce_v3(0, 2, 0));
    neutral_steps(w, ch, 120);
    jce_vec3 a = position(w, ch);
    JceBodyDesc d;
    memset(&d, 0, sizeof d);
    d.type = JCE_BODY_DYNAMIC;
    d.shape = JCE_SHAPE_SPHERE;
    d.half_extents = jce_v3(0.35f, 0, 0);
    d.position = jce_v3(a.x - 1.2f, a.y, a.z);
    d.rotation = jce_q_identity();
    d.mass = 20;
    d.friction = 0;
    JceBodyHandle striker = jce_physics_body_create(w, &d);
    TEST_ASSERT_TRUE(jce_body_valid(striker));
    jce_physics_body_set_velocity(w, striker, jce_v3(8, 0, 0));
    float peak_x = 0;
    for (int i = 0; i < 12; ++i) {
        neutral_steps(w, ch, 1);
        jce_vec3 v = velocity(w, ch);
        if (v.x > peak_x) peak_x = v.x;
    }
    jce_vec3 b = position(w, ch);
    jce_physics_destroy(w);
    TEST_ASSERT_TRUE_MESSAGE(peak_x > 1 && b.x > a.x + 0.1f,
                             "idle stabilization suppressed a real collision impulse");
}

static void test_repeated_move_replaces_its_pending_support_force(void)
{
    JcePhysicsWorld *w = make_world();
    TEST_ASSERT_NOT_NULL(w);
    make_slope(w, SLOPE_RAD);
    JceCharacterHandle ch = make_character(w, jce_v3(0, 2, 0));
    neutral_steps(w, ch, 120);
    jce_vec3 a = position(w, ch);
    for (int i = 0; i < 300; ++i) {
        jce_physics_character_move(w, ch, jce_v3(0, 0, 0), DT);
        jce_physics_character_move(w, ch, jce_v3(0, 0, 0), DT);
        jce_physics_step(w, DT);
    }
    jce_vec3 b = position(w, ch);
    jce_physics_destroy(w);
    TEST_ASSERT_FLOAT_WITHIN_MESSAGE(0.01f, 0, hypotf(b.x - a.x, b.z - a.z),
                                     "repeated move accumulated support forces");
}

/* mode 0: runtime's move->jump in one tick; 1: Bullet step(0) clears
 * forces; 2: an accumulator-only step also clears them; 3: refused NULL
 * world step owns no forces and must leave the real world's force pending. */
static void assert_jump_after_step_boundary(int mode)
{
    JcePhysicsWorld *w = make_world();
    TEST_ASSERT_NOT_NULL(w);
    make_slope(w, SLOPE_RAD);
    JceCharacterHandle ch = make_character(w, jce_v3(0, 2, 0));
    neutral_steps(w, ch, 120);
    jce_physics_character_move(w, ch, jce_v3(0, 0, 0), DT);
    if (mode == 1) jce_physics_step(w, 0);
    if (mode == 2) jce_physics_step(w, DT * 0.25f);
    if (mode == 3) jce_physics_step(NULL, DT);
    TEST_ASSERT_TRUE(jce_physics_character_jump(w, ch));
    jce_physics_step(w, mode == 2 ? DT * 0.75f : DT);
    jce_vec3 v = velocity(w, ch);
    jce_physics_destroy(w);
    TEST_ASSERT_FLOAT_WITHIN_MESSAGE(0.0001f, 5.0f - 9.81f * DT, v.y,
                                     "support bookkeeping changed jump gravity");
    TEST_ASSERT_FLOAT_WITHIN_MESSAGE(0.0001f, 0, hypotf(v.x, v.z),
                                     "withdrawal left a phantom tangential jump force");
}

static void test_move_then_jump_withdraws_support_force(void)
{
    assert_jump_after_step_boundary(0);
}

static void test_zero_step_retires_support_force(void)
{
    assert_jump_after_step_boundary(1);
}

static void test_accumulator_only_step_retires_support_force(void)
{
    assert_jump_after_step_boundary(2);
}

static void test_refused_null_world_step_preserves_real_pending_force(void)
{
    assert_jump_after_step_boundary(3);
}

/* Support can disappear after move() submits its force but before the
 * solver runs. That must become ordinary free fall, with no uphill impulse. */
static void assert_support_removed_between_move_and_step(int mode)
{
    JcePhysicsWorld *w = make_world();
    TEST_ASSERT_NOT_NULL(w);
    JceBodyHandle support = make_slope(w, SLOPE_RAD);
    JceCharacterHandle ch = make_character(w, jce_v3(0, 2, 0));
    neutral_steps(w, ch, 120);
    if (mode == 2) {
        /* The fan's +X ray still hits the moved box, but the old contact
         * anchor lies 20.15 m away along its plane. The capsule is separated
         * from the new edge, so no support force is justified this tick. */
        jce_physics_body_set_transform(w, support,
            jce_v3(20.15f, -1.0f / cosf(SLOPE_RAD), 0),
            jce_q_from_axis_angle(jce_v3(1, 0, 0), SLOPE_RAD));
    }
    jce_physics_character_move(w, ch, jce_v3(0, 0, 0), DT);
    jce_vec3 before = velocity(w, ch);
    if (mode == 0) {
        jce_physics_body_destroy(w, support);
    } else if (mode == 1) {
        jce_physics_body_set_transform(w, support, jce_v3(0, -100, 0),
            jce_q_from_axis_angle(jce_v3(1, 0, 0), SLOPE_RAD));
    }
    jce_physics_step(w, DT);
    jce_vec3 after = velocity(w, ch);
    jce_physics_destroy(w);
    printf("slope.support_removed mode=%d before=(%.6f,%.6f,%.6f) after=(%.6f,%.6f,%.6f)\n",
           mode, (double)before.x, (double)before.y, (double)before.z,
           (double)after.x, (double)after.y, (double)after.z);
    TEST_ASSERT_FLOAT_WITHIN_MESSAGE(0.0001f, before.y - 9.81f * DT, after.y,
                                     "lost support left a pending vertical compensation");
    TEST_ASSERT_FLOAT_WITHIN_MESSAGE(0.0001f, before.z, after.z,
                                     "lost support left a pending uphill compensation");
}

static void test_destroyed_support_withdraws_pending_compensation(void)
{
    assert_support_removed_between_move_and_step(0);
}

static void test_moved_support_withdraws_pending_compensation(void)
{
    assert_support_removed_between_move_and_step(1);
}

static void test_shifted_contact_anchor_does_not_count_as_support(void)
{
    assert_support_removed_between_move_and_step(2);
}

static void test_retired_support_handle_cannot_invalidate_reused_slot(void)
{
    JcePhysicsWorld *w = make_world();
    TEST_ASSERT_NOT_NULL(w);
    JceBodyHandle retired = make_slope(w, SLOPE_RAD);
    jce_physics_body_destroy(w, retired);
    /* Force the rotating allocator back onto the original slot. */
    for (int i = 0; i < 31; ++i) {
        JceBodyDesc d;
        memset(&d, 0, sizeof d);
        d.type = JCE_BODY_STATIC;
        d.shape = JCE_SHAPE_BOX;
        d.position = jce_v3(100 + 3.0f * i, -100, 0);
        d.rotation = jce_q_identity();
        d.half_extents = jce_v3(1, 1, 1);
        TEST_ASSERT_TRUE(jce_body_valid(jce_physics_body_create(w, &d)));
    }
    JceBodyHandle support = make_slope(w, SLOPE_RAD);
    TEST_ASSERT_EQUAL_UINT32(jce_body_handle_slot(retired), jce_body_handle_slot(support));
    TEST_ASSERT_NOT_EQUAL(retired.idx, support.idx);
    JceCharacterHandle ch = make_character(w, jce_v3(0, 2, 0));
    neutral_steps(w, ch, 120);
    jce_physics_character_move(w, ch, jce_v3(0, 0, 0), DT);
    jce_physics_body_set_transform(w, retired, jce_v3(0, -100, 0), jce_q_identity());
    jce_physics_body_destroy(w, retired);
    jce_physics_step(w, DT);
    jce_vec3 v = velocity(w, ch);
    jce_physics_destroy(w);
    TEST_ASSERT_FLOAT_WITHIN_MESSAGE(0.0001f, 0, hypotf(v.x, v.z),
                                     "stale support handle invalidated a new generation's force");
}

int main(void)
{
    UNITY_BEGIN();
    RUN_TEST(test_neutral_character_rests_on_flat_support);
    RUN_TEST(test_neutral_character_rests_on_walkable_slope);
    RUN_TEST(test_unwalkable_slope_still_slides);
    RUN_TEST(test_jump_leaves_walkable_support);
    RUN_TEST(test_nearby_support_does_not_hold_an_unsupported_capsule);
    RUN_TEST(test_collision_impulse_can_move_a_neutral_character);
    RUN_TEST(test_repeated_move_replaces_its_pending_support_force);
    RUN_TEST(test_move_then_jump_withdraws_support_force);
    RUN_TEST(test_zero_step_retires_support_force);
    RUN_TEST(test_accumulator_only_step_retires_support_force);
    RUN_TEST(test_refused_null_world_step_preserves_real_pending_force);
    RUN_TEST(test_destroyed_support_withdraws_pending_compensation);
    RUN_TEST(test_moved_support_withdraws_pending_compensation);
    RUN_TEST(test_shifted_contact_anchor_does_not_count_as_support);
    RUN_TEST(test_retired_support_handle_cannot_invalidate_reused_slot);
    return UNITY_END();
}
