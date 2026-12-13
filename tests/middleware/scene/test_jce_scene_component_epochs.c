#include "unity.h"
#include <jce/api_scene.h>
#include <jce/os/core/jce_json.h>
#include "middleware/scene/jce_sr_nodraw.h"
#include "middleware/scene/jce_component_registry_internal.h"
#include "middleware/scene/jce_scene_internal.h"
#include <stdlib.h>
#include <string.h>

void setUp(void) {}
void tearDown(void) {}

static void test_component_membership_changes_invalidate_structural_cache(void)
{
    JceScene *scene = jce_scene_create();
    JceEntity entity = jce_scene_create_entity(scene, "component");
    JceRigidBodyComponent body = {0};
    uint64_t generation = jce_scene_get_structural_epoch(scene);
    jce_scene_set_rigidbody(scene, entity, &body);
    TEST_ASSERT_TRUE(jce_scene_get_structural_epoch(scene) > generation);
    generation = jce_scene_get_structural_epoch(scene);
    jce_scene_set_rigidbody(scene, entity, &body);
    TEST_ASSERT_EQUAL_UINT64(generation, jce_scene_get_structural_epoch(scene));
    jce_scene_remove_rigidbody(scene, entity);
    TEST_ASSERT_TRUE(jce_scene_get_structural_epoch(scene) > generation);
    generation = jce_scene_get_structural_epoch(scene);
    jce_scene_remove_rigidbody(scene, entity);
    TEST_ASSERT_EQUAL_UINT64(generation, jce_scene_get_structural_epoch(scene));
    jce_scene_destroy(scene);
}

static void test_world_component_membership_and_motion_have_distinct_epochs(void)
{
    JceScene *scene = jce_scene_create();
    JceEntity entity = jce_scene_create_entity(scene, "world");
    JceTransform transform = *jce_scene_get_transform(scene, entity);
    uint64_t generation = jce_scene_get_structural_epoch(scene);
    transform.position.x = 5;
    jce_scene_set_transform(scene, entity, &transform);
    TEST_ASSERT_EQUAL_UINT64(generation, jce_scene_get_structural_epoch(scene));
    jce_scene_remove_transform(scene, entity);
    TEST_ASSERT_TRUE(jce_scene_get_structural_epoch(scene) > generation);
    generation = jce_scene_get_structural_epoch(scene);
    jce_scene_set_transform(scene, entity, &transform);
    TEST_ASSERT_TRUE(jce_scene_get_structural_epoch(scene) > generation);
    JcePivotComponent pivot = {0};
    generation = jce_scene_get_structural_epoch(scene);
    jce_scene_set_pivot(scene, entity, &pivot);
    TEST_ASSERT_TRUE(jce_scene_get_structural_epoch(scene) > generation);
    jce_scene_destroy(scene);
}

static void test_mesh_membership_and_field_edits_invalidate_correct_keys(void)
{
    JceScene *scene = jce_scene_create();
    JceEntity entity = jce_scene_create_entity(scene, "mesh");
    JceMeshRenderer mesh = {0};
    uint64_t structure = jce_scene_get_structural_epoch(scene);
    jce_scene_set_mesh_renderer(scene, entity, &mesh);
    TEST_ASSERT_TRUE(jce_scene_get_structural_epoch(scene) > structure);
    structure = jce_scene_get_structural_epoch(scene);
    uint64_t fields = jce_scene_get_cull_data_gen(scene);
    mesh.shadow_cast_off = true;
    jce_scene_set_mesh_renderer(scene, entity, &mesh);
    TEST_ASSERT_EQUAL_UINT64(structure, jce_scene_get_structural_epoch(scene));
    TEST_ASSERT_TRUE(jce_scene_get_cull_data_gen(scene) > fields);
    jce_scene_remove_mesh_renderer(scene, entity);
    TEST_ASSERT_TRUE(jce_scene_get_structural_epoch(scene) > structure);
    jce_scene_destroy(scene);
}

static void test_shadow_only_mesh_patch_and_removal_preserve_explicit_mode(void)
{
    JceScene *scene = jce_scene_create();
    TEST_ASSERT_NOT_NULL(scene);
    JceEntity entity = jce_scene_create_entity(scene, "caster");
    JceEntity copy = jce_scene_create_entity(scene, "copy");
    TEST_ASSERT_FALSE(jce_scene_has_shadow_only_meshes(scene));

    const uint64_t old_generation = jce_scene_shadow_only_generation(scene);
    TEST_ASSERT_TRUE(jce_scene_component_apply_json(scene, entity, "MeshRenderer",
        "{\"shadowOnly\":true,\"visible\":true,\"castsShadow\":true}"));
    TEST_ASSERT_TRUE(jce_scene_mesh_renderer_shadow_only(scene, entity));
    TEST_ASSERT_TRUE(jce_scene_has_shadow_only_meshes(scene));
    TEST_ASSERT_TRUE(jce_scene_shadow_only_generation(scene) > old_generation);
    const JceMeshRenderer *mesh = jce_scene_get_mesh_renderer_const(scene, entity);
    TEST_ASSERT_NOT_NULL(mesh);
    TEST_ASSERT_TRUE(mesh->visible);
    TEST_ASSERT_FALSE(mesh->shadow_cast_off);

    const uint64_t generation = jce_scene_shadow_only_generation(scene);
    TEST_ASSERT_TRUE(jce_scene_component_apply_json(scene, entity, "MeshRenderer",
        "{\"castsShadow\":false}"));
    TEST_ASSERT_TRUE(jce_scene_mesh_renderer_shadow_only(scene, entity));
    TEST_ASSERT_TRUE(jce_scene_get_mesh_renderer_const(scene, entity)->shadow_cast_off);
    TEST_ASSERT_EQUAL_UINT64(generation, jce_scene_shadow_only_generation(scene));

    char *json = jce_scene_component_to_json(scene, entity, "MeshRenderer");
    TEST_ASSERT_NOT_NULL(json);
    TEST_ASSERT_NOT_NULL(strstr(json, "\"shadowOnly\""));
    TEST_ASSERT_TRUE(jce_scene_component_apply_json(scene, copy, "MeshRenderer", json));
    jce_scene_json_free(json);
    TEST_ASSERT_TRUE(jce_scene_mesh_renderer_shadow_only(scene, copy));

    const uint64_t before_opt_out = jce_scene_shadow_only_generation(scene);
    TEST_ASSERT_TRUE(jce_scene_component_apply_json(scene, entity, "MeshRenderer",
        "{\"shadowOnly\":false}"));
    TEST_ASSERT_FALSE(jce_scene_mesh_renderer_shadow_only(scene, entity));
    TEST_ASSERT_TRUE(jce_scene_shadow_only_generation(scene) > before_opt_out);
    json = jce_scene_component_to_json(scene, entity, "MeshRenderer");
    TEST_ASSERT_NOT_NULL(json);
    TEST_ASSERT_NULL(strstr(json, "\"shadowOnly\""));
    jce_scene_json_free(json);

    jce_scene_remove_mesh_renderer(scene, copy);
    TEST_ASSERT_FALSE(jce_scene_mesh_renderer_shadow_only(scene, copy));
    TEST_ASSERT_FALSE(jce_scene_has_shadow_only_meshes(scene));
    TEST_ASSERT_TRUE(jce_scene_component_apply_json(scene, copy, "MeshRenderer",
        "{\"visible\":true}"));
    TEST_ASSERT_FALSE(jce_scene_mesh_renderer_shadow_only(scene, copy));
    jce_scene_destroy(scene);
}

static void test_punctual_softening_load_patch_rollback_and_clear(void)
{
    JceScene *scene = jce_scene_create();
    TEST_ASSERT_NOT_NULL(scene);
    TEST_ASSERT_NULL(jce_scene_rendering_to_json(scene));
    TEST_ASSERT_NOT_NULL(jce_scene_get_rendering_settings_mut(scene));
    char *json = jce_scene_rendering_to_json(scene);
    TEST_ASSERT_NOT_NULL(json);
    TEST_ASSERT_NULL(strstr(json, "punctualInverseSquareSoftening"));
    TEST_ASSERT_NULL(strstr(json, "spotShadowNear"));
    TEST_ASSERT_NULL(strstr(json, "pointShadowNear"));
    TEST_ASSERT_NULL(strstr(json, "pointShadowDistanceBias"));
    TEST_ASSERT_NULL(strstr(json, "pointShadowNormalBias"));
    jce_scene_json_free(json);

    const char source[] = "{\"scene\":{\"version\":1,\"entities\":[],\"rendering\":"
                          "{\"look\":{\"punctualInverseSquareSoftening\":1.6,\"spotShadowNear\":0.4,\"pointShadowNear\":0.5,\"pointShadowDistanceBias\":0.318,\"pointShadowNormalBias\":0.05}}}}";
    JceJson *root = jce_json_parse(source, sizeof source - 1);
    TEST_ASSERT_NOT_NULL(root);
    TEST_ASSERT_EQUAL_INT(0, jce_scene_load_json(scene, root));
    jce_json_free(root);
    const JceSceneRenderLook *look = jce_scene_internal_get_render_look(scene);
    TEST_ASSERT_EQUAL_FLOAT(1.6f, look->punctual_inverse_square_softening);
    TEST_ASSERT_EQUAL_FLOAT(0.5f, look->point_shadow_near);

    json = jce_scene_rendering_to_json(scene);
    TEST_ASSERT_NOT_NULL(json);
    root = jce_json_parse(json, 0);
    jce_scene_json_free(json);
    TEST_ASSERT_NOT_NULL(root);
    const JceJson *saved = jce_json_get(root, "look");
    TEST_ASSERT_EQUAL_FLOAT(1.6f, (float)jce_json_get_number(saved,
        "punctualInverseSquareSoftening", 0));
    TEST_ASSERT_EQUAL_FLOAT(0.4f, (float)jce_json_get_number(saved, "spotShadowNear", 0));
    TEST_ASSERT_EQUAL_FLOAT(0.5f, (float)jce_json_get_number(saved, "pointShadowNear", 0));
    TEST_ASSERT_EQUAL_FLOAT(.318f, (float)jce_json_get_number(saved, "pointShadowDistanceBias", 0));
    TEST_ASSERT_EQUAL_FLOAT(.05f, (float)jce_json_get_number(saved, "pointShadowNormalBias", 0));
    jce_json_free(root);

    TEST_ASSERT_FALSE(jce_scene_rendering_apply_json(scene,
        "{\"look\":{\"pointShadowDistanceBias\":0.4,\"pointShadowNormalBias\":-1}}"));
    TEST_ASSERT_EQUAL_FLOAT(.318f, look->point_shadow_distance_bias);
    TEST_ASSERT_EQUAL_FLOAT(.05f, look->point_shadow_normal_bias);
    TEST_ASSERT_TRUE(jce_scene_rendering_apply_json(scene, "{\"look\":{\"wrap\":0.1}}"));
    TEST_ASSERT_EQUAL_FLOAT(1.6f, look->punctual_inverse_square_softening);
    TEST_ASSERT_FALSE(jce_scene_rendering_apply_json(scene,
        "{\"look\":{\"punctualInverseSquareSoftening\":-1,\"wrap\":0.8}}"));
    TEST_ASSERT_FALSE(jce_scene_rendering_apply_json(scene,
        "{\"look\":{\"punctualInverseSquareSoftening\":\"1.6\"}}"));
    TEST_ASSERT_EQUAL_FLOAT(1.6f, look->punctual_inverse_square_softening);
    TEST_ASSERT_FALSE(jce_scene_rendering_apply_json(scene,
        "{\"look\":{\"pointShadowNear\":-0.5,\"wrap\":0.8}}"));
    TEST_ASSERT_EQUAL_FLOAT(0.5f, look->point_shadow_near);
    TEST_ASSERT_FALSE(jce_scene_rendering_apply_json(scene,
        "{\"look\":{\"spotShadowNear\":-1,\"wrap\":0.7}}"));
    TEST_ASSERT_EQUAL_FLOAT(0.4f, look->spot_shadow_near);
    TEST_ASSERT_EQUAL_FLOAT(0.1f, jce_scene_get_rendering_settings(scene)->wrap_factor);

    TEST_ASSERT_TRUE(jce_scene_rendering_apply_json(scene,
        "{\"look\":{\"punctualInverseSquareSoftening\":0}}"));
    TEST_ASSERT_EQUAL_FLOAT(0.0f, look->punctual_inverse_square_softening);
    TEST_ASSERT_TRUE(jce_scene_rendering_apply_json(scene,
        "{\"look\":{\"punctualInverseSquareSoftening\":1.6}}"));
    jce_scene_clear_rendering_settings(scene);
    TEST_ASSERT_EQUAL_FLOAT(0.0f, look->punctual_inverse_square_softening);
    TEST_ASSERT_EQUAL_FLOAT(0.0f, look->spot_shadow_near);
    TEST_ASSERT_EQUAL_FLOAT(0.0f, look->point_shadow_near);
    TEST_ASSERT_EQUAL_FLOAT(0.0f, look->point_shadow_distance_bias);
    TEST_ASSERT_EQUAL_FLOAT(0.0f, look->point_shadow_normal_bias);
    jce_scene_destroy(scene);
}

static void test_no_draw_presence_admission_survives_specialized_mutations(void)
{
    JceScene *scene = jce_scene_create();
    JceEntity entity = jce_scene_create_entity(scene, "presence");
    TEST_ASSERT_TRUE(sr_entity_has_no_draw(scene, entity));
    TEST_ASSERT_FALSE(sr_nodraw_flags(JCE_COMP_FLAG_TRANSFORM, true));
    TEST_ASSERT_FALSE(sr_nodraw_flags(JCE_COMP_FLAG_MESH_RENDERER, false));
    const char *types[] = {"MeshRenderer", "Terrain", "Tilemap", "VegetationScatter",
        "LineRenderer", "TrailRenderer", "Water", "FoliageCluster", "GrassField",
        "SpriteRenderer", "BillboardRenderer", "VideoPlayer", "SkeletalAnimator",
        "SpriteAnimator", "LODGroup"};
    for (unsigned i = 0; i < sizeof(types) / sizeof(types[0]); ++i) {
        const int id = jce_component_find(types[i]);
        TEST_ASSERT_TRUE(id >= 0);
        const JceComponentDesc *desc = jce_component_desc(id);
        TEST_ASSERT_NOT_NULL(desc);
        TEST_ASSERT_TRUE(desc->struct_size > 0 && desc->set && desc->remove);
        void *value = calloc(1, desc->struct_size);
        TEST_ASSERT_NOT_NULL(value);
        const uint64_t epoch = jce_scene_get_structural_epoch(scene);
        TEST_ASSERT_TRUE(jce_scene_set_comp(scene, entity, id, value));
        TEST_ASSERT_TRUE(jce_scene_get_structural_epoch(scene) > epoch);
        TEST_ASSERT_FALSE(sr_entity_has_no_draw(scene, entity));
        jce_scene_set_comp_enabled(scene, entity, id, false);
        TEST_ASSERT_FALSE(sr_entity_has_no_draw(scene, entity));
        const uint64_t added = jce_scene_get_structural_epoch(scene);
        jce_scene_remove_comp(scene, entity, id);
        TEST_ASSERT_TRUE(jce_scene_get_structural_epoch(scene) > added);
        TEST_ASSERT_TRUE(sr_entity_has_no_draw(scene, entity));
        free(value);
    }
    jce_scene_destroy(scene);
}

static bool late_custom_presence(const JceScene *scene, JceEntity entity)
{
    return jce_scene_has_transform(scene, entity);
}

static void late_custom_remove(JceScene *scene, JceEntity entity)
{
    (void)scene;
    (void)entity;
}

static void test_late_registry_append_invalidates_no_draw_admission(void)
{
    JceScene *scene = jce_scene_create();
    JceEntity entity = jce_scene_create_entity(scene, "late");
    int snapshot = jce_component_count();
    TEST_ASSERT_TRUE(sr_entity_has_no_draw(scene, entity));
    TEST_ASSERT_TRUE(sr_nodraw_cache_current(snapshot, snapshot));
    JceComponentDesc desc = {0};
    desc.name = "LateCustomRenderPresence";
    desc.has = late_custom_presence;
    desc.remove = late_custom_remove;
    TEST_ASSERT_TRUE(jce_component_register(&desc) >= 0);
    TEST_ASSERT_FALSE(sr_nodraw_cache_current(snapshot, jce_component_count()));
    TEST_ASSERT_FALSE(sr_entity_has_no_draw(scene, entity));
    const uint64_t before = jce_scene_get_structural_epoch(scene);
    TEST_ASSERT_TRUE(sr_nodraw_refresh_registry(scene, &snapshot, jce_component_count()));
    TEST_ASSERT_TRUE(jce_scene_get_structural_epoch(scene) > before);
    TEST_ASSERT_TRUE(sr_nodraw_cache_current(snapshot, jce_component_count()));
    TEST_ASSERT_FALSE(sr_entity_has_no_draw(scene, entity));
    const uint64_t refreshed = jce_scene_get_structural_epoch(scene);
    TEST_ASSERT_FALSE(sr_nodraw_refresh_registry(scene, &snapshot, jce_component_count()));
    TEST_ASSERT_FALSE(sr_nodraw_refresh_registry(NULL, &snapshot, snapshot + 1));
    TEST_ASSERT_EQUAL_UINT64(refreshed, jce_scene_get_structural_epoch(scene));
    jce_scene_destroy(scene);
}

static void test_dispatch_registry_admission_is_monotonic(void)
{
    bool valid = sr_nodraw_dispatch_current(true, 0, 0);
    TEST_ASSERT_TRUE(valid);
    /* An earlier OTHER dispatch may register before the next cached NONE. */
    valid = sr_nodraw_dispatch_current(valid, 0, 1);
    TEST_ASSERT_FALSE(valid);
    TEST_ASSERT_FALSE(sr_nodraw_dispatch_current(valid, 1, 1));
    TEST_ASSERT_FALSE(sr_nodraw_dispatch_current(true, -1, -1));
    TEST_ASSERT_TRUE(sr_nodraw_dispatch_current(true, 1, 1));
}

int main(void)
{
    UNITY_BEGIN();
    RUN_TEST(test_no_draw_presence_admission_survives_specialized_mutations);
    RUN_TEST(test_component_membership_changes_invalidate_structural_cache);
    RUN_TEST(test_world_component_membership_and_motion_have_distinct_epochs);
    RUN_TEST(test_mesh_membership_and_field_edits_invalidate_correct_keys);
    RUN_TEST(test_shadow_only_mesh_patch_and_removal_preserve_explicit_mode);
    RUN_TEST(test_punctual_softening_load_patch_rollback_and_clear);
    RUN_TEST(test_late_registry_append_invalidates_no_draw_admission);
    RUN_TEST(test_dispatch_registry_admission_is_monotonic);
    return UNITY_END();
}
