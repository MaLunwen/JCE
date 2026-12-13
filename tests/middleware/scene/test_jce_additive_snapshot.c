/* Exercise the actual additive loader and compare its output with the live
 * transform query. In particular, do not assume contiguous entity numbers,
 * monotonic generations or that the prefab's first row is last in the world. */
#include "unity.h"
#include <jce/middleware/scene/jce_scene.h>
#include <jce/resource/jce_scene_serial.h>
#include <string.h>

void setUp(void) {}
void tearDown(void) {}

typedef struct {
    JceEntity ids[640];
    uint32_t count;
} EntityList;

static void capture(JceScene *scene, JceEntity e, void *user)
{
    (void)scene;
    EntityList *list = user;
    if (list->count < 640) list->ids[list->count] = e;
    ++list->count;
}

static bool contains(const EntityList *list, JceEntity e)
{
    for (uint32_t i = 0; i < list->count; ++i)
        if (list->ids[i] == e) return true;
    return false;
}

static const char single[] =
    "{\"scene\":{\"version\":1,\"entities\":[{\"id\":1,\"name\":\"piece\","
    "\"components\":[{\"type\":\"Transform\"},{\"type\":\"MeshRenderer\"}]}]}}";

#define ROW(id) "{\"id\":" #id ",\"components\":[{\"type\":\"Transform\"}]}"
static const char batch[] =
    "{\"scene\":{\"version\":1,\"entities\":[" ROW(1) "," ROW(2) "," ROW(3) ","
    ROW(4) "," ROW(5) "," ROW(6) "," ROW(7) "," ROW(8) "]}}";
#undef ROW

static void check_append(JceScene *scene, const char *json, uint32_t expected)
{
    EntityList before = {0}, after = {0};
    jce_scene_each_entity(scene, capture, &before);
    JceEntity *out = NULL;
    uint32_t count = 0;
    TEST_ASSERT_TRUE(jce_scene_serial_load_additive(scene, json, strlen(json), &out, &count));
    TEST_ASSERT_EQUAL_UINT32(expected, count);
    TEST_ASSERT_NOT_NULL(out);
    jce_scene_each_entity(scene, capture, &after);
    TEST_ASSERT_TRUE(after.count <= 640);
    TEST_ASSERT_EQUAL_UINT32(before.count + expected, after.count);
    uint32_t seen = 0;
    for (uint32_t i = 0; i < after.count; ++i) {
        if (contains(&before, after.ids[i])) continue;
        TEST_ASSERT_TRUE(seen < count);
        TEST_ASSERT_EQUAL_UINT64(after.ids[i], out[seen]);
        ++seen;
    }
    TEST_ASSERT_EQUAL_UINT32(count, seen);
    for (uint32_t i = 0; i < count; ++i) jce_scene_destroy_entity(scene, out[i]);
    jce_scene_serial_free_entities(out);
}

static void test_additive_preserves_query_order_and_full_handles(void)
{
    JceScene *scene = jce_scene_create();
    TEST_ASSERT_NOT_NULL(scene);
    check_append(scene, single, 1);
    JceMeshRenderer mesh;
    jce_mesh_renderer_init(&mesh);
    /* Keep a later archetype populated so an insertion can precede old rows. */
    for (unsigned i = 0; i < 513; ++i) {
        JceEntity entity = jce_scene_create_entity(scene, NULL);
        TEST_ASSERT_NOT_EQUAL_UINT64(0, entity);
        if (i % 3 == 0) jce_scene_set_mesh_renderer(scene, entity, &mesh);
        if (i % 7 == 0) jce_scene_destroy_entity(scene, entity);
    }
    for (unsigned repeat = 0; repeat < 4; ++repeat) {
        check_append(scene, batch, 8);
        check_append(scene, single, 1);
    }
    jce_scene_destroy(scene);
}

static void test_additive_without_collection_and_invalid_document(void)
{
    JceScene *scene = jce_scene_create();
    JceEntity *out = NULL;
    uint32_t count = 17;
    TEST_ASSERT_TRUE(jce_scene_serial_load_additive(scene, single, strlen(single), NULL, NULL));
    TEST_ASSERT_TRUE(jce_scene_serial_load_additive(scene, single, strlen(single), NULL, &count));
    TEST_ASSERT_EQUAL_UINT32(17, count);
    TEST_ASSERT_TRUE(jce_scene_serial_load_additive(scene, single, strlen(single), &out, NULL));
    TEST_ASSERT_NULL(out);
    TEST_ASSERT_FALSE(jce_scene_serial_load_additive(scene, "{", 1, &out, &count));
    EntityList list = {0};
    jce_scene_each_entity(scene, capture, &list);
    TEST_ASSERT_EQUAL_UINT32(3, list.count);
    check_append(scene, batch, 8);
    jce_scene_destroy(scene);
}

int main(void)
{
    UNITY_BEGIN();
    RUN_TEST(test_additive_preserves_query_order_and_full_handles);
    RUN_TEST(test_additive_without_collection_and_invalid_document);
    return UNITY_END();
}
