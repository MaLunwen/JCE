#include "renderer/jce_csm_internal.h"
#include "unity.h"

#include <math.h>

void setUp(void) {}
void tearDown(void) {}

static JceCamera *make_camera(float width, float height)
{
    const JceCameraDesc desc = {
        .mode = JCE_CAMERA_ORTHO,
        .position = {0.3f, 0.3f, 5.0f},
        .target = {0.3f, 0.3f, 4.0f},
        .up = {0.0f, 1.0f, 0.0f},
        .fov_deg = 45.0f,
        .near_plane = 1.0f,
        .far_plane = 210.0f,
        .ortho_w = width,
        .ortho_h = height,
    };
    JceCamera *camera = jce_camera_create(&desc);
    TEST_ASSERT_NOT_NULL(camera);
    return camera;
}

static JceCsmData fit(const JceCamera *camera, float aspect,
                      float near, float far, uint32_t cascades,
                      uint16_t map_size, bool homogeneous)
{
    const JceCsmProjection lens = jce_csm_camera_projection(camera, aspect, homogeneous);
    const jce_mat4 view = jce_camera_view(camera);
    const jce_vec3 light = jce_v3(0.0f, 0.0f, 1.0f);
    JceCsmData result;
    jce_csm_compute_projected(&result, cascades, near, far, &lens, &view, &light,
                              homogeneous, map_size, 0.7f, NULL, NULL);
    return result;
}

static void check_corners(const JceCamera *camera, float width, float height,
                          const JceCsmData *csm, bool homogeneous)
{
    const jce_mat4 view = jce_camera_view(camera);
    const jce_mat4 inv_view = jce_m4_inverse(&view);
    for (uint32_t c = 0; c < csm->cascade_count; ++c) {
        const float near = csm->splits[c], far = csm->splits[c + 1];
        const float ideal_diameter = sqrtf(width * width + height * height +
                                            (far - near) * (far - near));
        TEST_ASSERT_TRUE(csm->radius[c] >= ideal_diameter * 0.5f - 1e-4f);
        TEST_ASSERT_TRUE(csm->radius[c] < ideal_diameter * 0.5f + 2.0f);
        for (int corner = 0; corner < 8; ++corner) {
            const jce_vec4 eye = jce_v4((corner & 1) ? width * 0.5f : -width * 0.5f,
                                       (corner & 2) ? height * 0.5f : -height * 0.5f,
                                       (corner & 4) ? -far : -near, 1.0f);
            const jce_vec4 p = jce_m4_mul_v4(&inv_view, eye);
            const jce_vec3 ws = jce_v3(p.x, p.y, p.z);
            const jce_vec4 clip = jce_m4_mul_v4(&csm->vp[c], p);
            TEST_ASSERT_TRUE_MESSAGE(jce_v3_len(jce_v3_sub(ws, csm->center[c])) <=
                                     csm->radius[c] + 1e-4f,
                                     "a slice corner falls outside its snapped sphere");
            TEST_ASSERT_TRUE_MESSAGE(fabsf(clip.x / clip.w) <= 1.0001f &&
                                     fabsf(clip.y / clip.w) <= 1.0001f,
                                     "a slice corner falls outside its cascade atlas tile");
            const float depth = clip.z / clip.w;
            TEST_ASSERT_TRUE(depth >= (homogeneous ? -1.0001f : -0.0001f));
            TEST_ASSERT_TRUE(depth <= 1.0001f);
        }
    }
}

static void test_near_and_far_slices_cover_the_same_width_and_height(void)
{
    JceCamera *camera = make_camera(48.0f, 27.0f);
    TEST_ASSERT_TRUE(jce_camera_set_pose(camera, jce_v3(49.0f, 57.0f, 47.0f),
                                        jce_v3(-0.55f, -0.62f, -0.55f),
                                        jce_v3(0.12f, 1.0f, 0.08f)));
    for (int homogeneous = 0; homogeneous < 2; ++homogeneous) {
        const JceCsmData csm = fit(camera, 16.0f / 9.0f, 1.0f, 210.0f, 4, 1536,
                                   homogeneous != 0);
        TEST_ASSERT_EQUAL_UINT32(4, csm.cascade_count);
        TEST_ASSERT_FLOAT_WITHIN(1e-4f, 1.0f, csm.splits[0]);
        TEST_ASSERT_FLOAT_WITHIN(1e-4f, 210.0f, csm.splits[csm.cascade_count]);
        check_corners(camera, 48.0f, 27.0f, &csm, homogeneous != 0);
    }
    jce_camera_destroy(camera);
}

static void test_projection_cache_identity_follows_effective_dimensions(void)
{
    JceCamera *camera = make_camera(48.0f, 27.0f);
    const JceCsmProjection original = jce_csm_camera_projection(camera, 2.0f, false);
    const JceCsmProjection resized_viewport = jce_csm_camera_projection(camera, 1.0f, false);
    const JceCsmData original_fit = fit(camera, 2.0f, 1.0f, 210.0f, 4, 1536, false);
    TEST_ASSERT_TRUE(jce_csm_projection_equal(&original, &resized_viewport));
    jce_camera_set_fov(camera, 60.0f);
    const JceCsmProjection changed_fov = jce_csm_camera_projection(camera, 2.0f, false);
    TEST_ASSERT_TRUE(jce_csm_projection_equal(&original, &changed_fov));

    jce_camera_set_ortho_size(camera, 24.0f, 27.0f);
    const JceCsmProjection narrower = jce_csm_camera_projection(camera, 2.0f, false);
    TEST_ASSERT_FALSE(jce_csm_projection_equal(&original, &narrower));
    const JceCsmData narrower_fit = fit(camera, 2.0f, 1.0f, 210.0f, 4, 1536, false);
    TEST_ASSERT_TRUE(narrower_fit.radius[0] < original_fit.radius[0]);
    TEST_ASSERT_TRUE(narrower_fit.radius[3] < original_fit.radius[3]);

    jce_camera_set_ortho_size(camera, 24.0f, 12.0f);
    const JceCsmProjection shorter = jce_csm_camera_projection(camera, 2.0f, false);
    TEST_ASSERT_FALSE(jce_csm_projection_equal(&narrower, &shorter));
    const JceCsmData shorter_fit = fit(camera, 2.0f, 1.0f, 210.0f, 4, 1536, false);
    TEST_ASSERT_TRUE(shorter_fit.radius[0] < narrower_fit.radius[0]);

    jce_camera_set_ortho_height(camera, 12.0f);
    const JceCsmProjection auto_wide = jce_csm_camera_projection(camera, 2.0f, false);
    const JceCsmProjection auto_square = jce_csm_camera_projection(camera, 1.0f, false);
    TEST_ASSERT_TRUE(jce_csm_projection_equal(&shorter, &auto_wide));
    TEST_ASSERT_FALSE(jce_csm_projection_equal(&auto_wide, &auto_square));
    const JceCsmData square_fit = fit(camera, 1.0f, 1.0f, 210.0f, 4, 1536, false);
    check_corners(camera, 12.0f, 12.0f, &square_fit, false);
    TEST_ASSERT_TRUE(square_fit.radius[0] < shorter_fit.radius[0]);

    jce_camera_set_mode(camera, JCE_CAMERA_PERSPECTIVE);
    const JceCsmProjection perspective = jce_csm_camera_projection(camera, 1.0f, false);
    TEST_ASSERT_FALSE(jce_csm_projection_equal(&auto_square, &perspective));
    const JceCsmData perspective_fit = fit(camera, 1.0f, 1.0f, 210.0f, 4, 1536, false);
    const jce_mat4 view = jce_camera_view(camera);
    const jce_vec3 light = jce_v3(0.0f, 0.0f, 1.0f);
    JceCsmData legacy_fit;
    jce_csm_compute(&legacy_fit, 4, 1.0f, 210.0f, jce_camera_get_fov(camera), 1.0f,
                    &view, &light, false, 1536, 0.7f, NULL, NULL);
    TEST_ASSERT_EQUAL_MEMORY(&legacy_fit, &perspective_fit, sizeof(legacy_fit));
    jce_camera_destroy(camera);
}

static void test_radius_bucket_retains_all_corners_after_snapping(void)
{
    /* An ideal radius of exactly 7 m has no rounding slack. The translated
     * camera pushes at least one corner out unless the snap is budgeted. */
    JceCamera *camera = make_camera(4.0f, 6.0f);
    const JceCsmData snapped = fit(camera, 1.0f, 1.0f, 13.0f, 1, 32, false);
    check_corners(camera, 4.0f, 6.0f, &snapped, false);
    const JceCsmData tiny_map = fit(camera, 1.0f, 1.0f, 13.0f, 1, 1, false);
    check_corners(camera, 4.0f, 6.0f, &tiny_map, false);
    jce_camera_destroy(camera);
}

int main(void)
{
    UNITY_BEGIN();
    RUN_TEST(test_near_and_far_slices_cover_the_same_width_and_height);
    RUN_TEST(test_projection_cache_identity_follows_effective_dimensions);
    RUN_TEST(test_radius_bucket_retains_all_corners_after_snapping);
    return UNITY_END();
}
