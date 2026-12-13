/* Exercise the private grid maintenance path with real space queries.
 * Count only renderer scratch storage, not allocations inside the grid. */
#include "unity.h"
#include "jce_sr_internal.h"
#include <stdlib.h>
#include <string.h>

enum { N = 540 };
static JceSceneRenderer sr;
static JceEntity keys[N];
static JceAABB boxes[N], world;
static bool kept[N];
static unsigned allocations;
static bool refuse;

static void *map_alloc(size_t n, size_t size)
{
    ++allocations;
    return refuse ? NULL : calloc(n, size);
}

static void *hits_resize(void *old, size_t size)
{
    ++allocations;
    return refuse ? NULL : realloc(old, size);
}

#undef JCE_CALLOC
#undef JCE_REALLOC
#undef JCE_FREE
#define JCE_CALLOC map_alloc
#define JCE_REALLOC hits_resize
#define JCE_FREE free
#include "jce_sr_cull_grid.inc.h"

void setUp(void)
{
    memset(&sr, 0, sizeof sr);
    memset(kept, 0, sizeof kept);
    refuse = false;
    allocations = 0;
    world = (JceAABB){ { -10, -10, -10 }, { 10, 10, 10 } };
    JceSpaceConfig config = {0};
    config.type = JCE_SPACE_GRID;
    config.max_objects = N;
    config.world_bounds = world;
    sr.cull_space = jce_space_create(&config);
    TEST_ASSERT_NOT_NULL(sr.cull_space);
    sr.cull_space_built = true;
    for (unsigned i = 0; i < N; ++i) {
        keys[i] = i + 1u;
        boxes[i] = (JceAABB){ { 1, 1, 1 }, { 2, 2, 2 } };
    }
}

void tearDown(void)
{
    jce_space_destroy(sr.cull_space);
    free(sr.cull_map);
    free(sr.cull_hit_buf);
}

static void sync_grid(int n)
{
    EntityList list = { keys, n, N };
    sr.stat_cull_inserted = sr.stat_cull_updated = sr.stat_cull_removed = 0;
    sr_cull_grid_sync(&sr, &list, boxes, kept);
}

static void check_ids(int n)
{
    uint32_t ids[N];
    bool seen[N] = {0};
    uint32_t count = jce_space_query_aabb(sr.cull_space, world, ids, N);
    TEST_ASSERT_EQUAL_UINT(sr.cull_map_count, count);
    for (uint32_t i = 0; i < count; ++i) {
        TEST_ASSERT_TRUE(ids[i] < (uint32_t)n);
        TEST_ASSERT_FALSE(seen[ids[i]]);
        seen[ids[i]] = true;
    }
    for (int i = 0; i < n; ++i) {
        TEST_ASSERT_EQUAL_INT(!kept[i], seen[i]);
        if (!kept[i]) TEST_ASSERT_NOT_NULL(sr_cull_map_find(&sr, (uint32_t)keys[i]));
    }
}

static void test_replace_at_half_capacity(void)
{
    sync_grid(511);
    TEST_ASSERT_EQUAL_UINT(1024, sr.cull_map_cap);
    unsigned initial = allocations;
    for (unsigned i = 0; i < 64; ++i) {
        keys[i] = 3000 + i;
        sync_grid(511);
        TEST_ASSERT_EQUAL_UINT(1, sr.stat_cull_inserted);
        TEST_ASSERT_EQUAL_UINT(1, sr.stat_cull_removed);
        TEST_ASSERT_EQUAL_UINT(511, sr.cull_map_count);
        check_ids(511);
    }
    TEST_ASSERT_EQUAL_UINT(initial, allocations);
    sync_grid(512);
    TEST_ASSERT_EQUAL_UINT(initial, allocations);
    refuse = true;
    sync_grid(513);
    TEST_ASSERT_TRUE(kept[512]);
    check_ids(513);
    refuse = false;
    kept[512] = false;
    sync_grid(513);
    TEST_ASSERT_EQUAL_UINT(2048, sr.cull_map_cap);
    check_ids(513);
}

static void test_wrapped_clusters_and_gen_rollover(void)
{
    unsigned last = 1;
    while ((sr_cull_map_hash(last) & 1023u) != 1023u) ++last;
    for (unsigned i = 0; i < 12; ++i) keys[i] = last + i * 1024u;
    keys[3] = 1024; /* home zero, displaced by the wrapped chain */
    sr.cull_gen = UINT32_MAX - 1u;
    sync_grid(12);
    uint32_t handle = sr_cull_map_find(&sr, (uint32_t)keys[11])->handle;
    refuse = true;
    allocations = 0;
    keys[0] = keys[11];
    keys[1] = keys[3];
    keys[2] = last + 14u * 1024u;
    boxes[0].max.x = 4;
    sync_grid(3);
    TEST_ASSERT_EQUAL_UINT(10, sr.stat_cull_removed);
    TEST_ASSERT_EQUAL_UINT(1, sr.stat_cull_updated);
    TEST_ASSERT_EQUAL_UINT(0, allocations);
    TEST_ASSERT_TRUE(sr.cull_space_built);
    TEST_ASSERT_EQUAL_UINT(handle, sr_cull_map_find(&sr, (uint32_t)keys[0])->handle);
    check_ids(3);
    kept[0] = true;
    sync_grid(3);
    check_ids(3);
    keys[1] = keys[2]; /* duplicate must not hide a missing key */
    sync_grid(3);
    TEST_ASSERT_EQUAL_UINT(1, sr.cull_map_count);
    sync_grid(0);
    check_ids(0);
    sr_cull_map_clear(&sr);
    TEST_ASSERT_EQUAL_UINT(0, sr.cull_map_count);
}

static void test_hit_buffer_refusal_keeps_prior_storage(void)
{
    TEST_ASSERT_TRUE(sr_cull_hits_reserve(&sr, 256));
    uint32_t *saved = sr.cull_hit_buf;
    saved[0] = 123;
    refuse = true;
    TEST_ASSERT_FALSE(sr_cull_hits_reserve(&sr, 257));
    TEST_ASSERT_EQUAL_PTR(saved, sr.cull_hit_buf);
    TEST_ASSERT_EQUAL_UINT(256, sr.cull_hit_cap);
    TEST_ASSERT_EQUAL_UINT(123, saved[0]);
    TEST_ASSERT_TRUE(sr_cull_hits_reserve(&sr, 256));
    refuse = false;
    TEST_ASSERT_TRUE(sr_cull_hits_reserve(&sr, 257));
    TEST_ASSERT_EQUAL_UINT(512, sr.cull_hit_cap);
}

int main(void)
{
    UNITY_BEGIN();
    RUN_TEST(test_replace_at_half_capacity);
    RUN_TEST(test_wrapped_clusters_and_gen_rollover);
    RUN_TEST(test_hit_buffer_refusal_keeps_prior_storage);
    return UNITY_END();
}
