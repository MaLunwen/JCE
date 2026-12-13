#include "unity.h"
#include "jce_scene_internal.h"

void setUp(void) {}
void tearDown(void) {}

static void test_plain_mesh_requires_live_direct_root(void)
{
    JceScene *scene = jce_scene_create();
    TEST_ASSERT_NOT_NULL(scene);
    JceEntity e = jce_scene_create_entity(scene, "mesh");
    TEST_ASSERT_NULL(jce_scene_internal_plain_root_mesh(scene, e));
    JceMeshRenderer mesh = {0};
    mesh.visible = true;
    jce_scene_set_mesh_renderer(scene, e, &mesh);
    TEST_ASSERT_NOT_NULL(jce_scene_internal_plain_root_mesh(scene, e));
    TEST_ASSERT_EQUAL_PTR(jce_scene_get_mesh_renderer_const(scene, e),
                          jce_scene_internal_plain_root_mesh(scene, e));
    jce_scene_set_component_enabled(scene, e, JCE_COMP_FLAG_MESH_RENDERER, false);
    mesh.shadow_cast_off = true;
    jce_scene_set_mesh_renderer(scene, e, &mesh);
    const JceMeshRenderer *mr = jce_scene_internal_plain_root_mesh(scene, e);
    TEST_ASSERT_NOT_NULL(mr);
    TEST_ASSERT_TRUE(mr->shadow_cast_off);

    JceEntity parent = jce_scene_create_entity(scene, "parent");
    jce_scene_set_parent(scene, e, parent);
    TEST_ASSERT_NULL(jce_scene_internal_plain_root_mesh(scene, e));
    jce_scene_set_parent(scene, e, JCE_ENTITY_INVALID);
    TEST_ASSERT_NOT_NULL(jce_scene_internal_plain_root_mesh(scene, e));
    JcePointLight light = {0};
    jce_scene_set_point_light(scene, e, &light);
    TEST_ASSERT_NULL(jce_scene_internal_plain_root_mesh(scene, e));
    jce_scene_remove_point_light(scene, e);
    JceRigidBodyComponent body = {0};
    jce_scene_set_rigidbody(scene, e, &body);
    TEST_ASSERT_NULL(jce_scene_internal_plain_root_mesh(scene, e));
    jce_scene_remove_rigidbody(scene, e);
    TEST_ASSERT_NOT_NULL(jce_scene_internal_plain_root_mesh(scene, e));
    jce_scene_remove_mesh_renderer(scene, e);
    TEST_ASSERT_NULL(jce_scene_internal_plain_root_mesh(scene, e));
    jce_scene_destroy_entity(scene, e);
    TEST_ASSERT_NULL(jce_scene_internal_plain_root_mesh(scene, e));
    jce_scene_destroy(scene);
}

int main(void)
{
    UNITY_BEGIN();
    RUN_TEST(test_plain_mesh_requires_live_direct_root);
    return UNITY_END();
}
