#include "unity.h"
#include <jce/os/core/jce_math.h>

void setUp(void) {}
void tearDown(void) {}

static void test_mirrored_trs_round_trip(void)
{
    const jce_vec3 position = jce_v3(1.5f, -2.0f, 3.25f);
    const jce_quat rotation = jce_q_from_euler(0.37f, -1.12f, 2.08f);
    for (unsigned mask = 0; mask < 8; ++mask) {
        const jce_vec3 authored = jce_v3(mask & 1 ? -0.7f : 0.7f,
                                        mask & 2 ? -2.2f : 2.2f,
                                        mask & 4 ? -1.4f : 1.4f);
        const jce_mat4 original = jce_m4_from_trs(position, rotation, authored);
        jce_vec3 t, s, scale_only;
        jce_quat q, rotation_only;
        TEST_ASSERT_TRUE(jce_m4_try_decompose_trs(&original, &t, &q, &s));
        jce_m4_decompose(&original, NULL, NULL, &scale_only);
        jce_m4_decompose(&original, NULL, &rotation_only, NULL);
        TEST_ASSERT_EQUAL_INT(authored.x * authored.y * authored.z < 0, s.x < 0);
        TEST_ASSERT_TRUE(s.y > 0 && s.z > 0);
        const jce_mat4 restored = jce_m4_from_trs(t, q, s);
        const jce_mat4 separate = jce_m4_from_trs(t, rotation_only, scale_only);
        for (int col = 0; col < 4; ++col) {
            for (int row = 0; row < 4; ++row) {
                TEST_ASSERT_FLOAT_WITHIN(0.00001f, original.raw[col][row], restored.raw[col][row]);
                TEST_ASSERT_FLOAT_WITHIN(0.00001f, original.raw[col][row], separate.raw[col][row]);
            }
        }
    }
}

static void assert_rejected_without_write(jce_mat4 input)
{
    jce_vec3 t = {1, 2, 3}, s = {4, 5, 6};
    jce_quat q = {7, 8, 9, 10};
    const jce_vec3 prior_t = t, prior_s = s;
    const jce_quat prior_q = q;
    TEST_ASSERT_FALSE(jce_m4_try_decompose_trs(&input, &t, &q, &s));
    TEST_ASSERT_EQUAL_MEMORY(&prior_t, &t, sizeof t);
    TEST_ASSERT_EQUAL_MEMORY(&prior_q, &q, sizeof q);
    TEST_ASSERT_EQUAL_MEMORY(&prior_s, &s, sizeof s);
}

static void test_checked_trs_rejects_unrepresentable_inputs(void)
{
    jce_mat4 m = jce_m4_identity();
    TEST_ASSERT_TRUE(jce_m4_try_decompose_trs(&m, NULL, NULL, NULL));
    m.raw[1][0] = 0.125f;
    assert_rejected_without_write(m);
    m = jce_m4_identity(); m.raw[1][1] = 0;
    assert_rejected_without_write(m);
    m = jce_m4_identity(); m.raw[0][3] = 0.01f;
    assert_rejected_without_write(m);
    m = jce_m4_identity(); m.raw[2][2] = NAN;
    assert_rejected_without_write(m);
    m = jce_m4_identity(); m.raw[3][0] = INFINITY;
    assert_rejected_without_write(m);
}

int main(void)
{
    UNITY_BEGIN();
    RUN_TEST(test_mirrored_trs_round_trip);
    RUN_TEST(test_checked_trs_rejects_unrepresentable_inputs);
    return UNITY_END();
}
