/* CPU only. Exercise the colour gather's actual eligibility and ordering code.
 * Scene access, fade table lookup and the resident model cache are typed ports.
 * Keep the public mesh renderer and the view transform math real. */
#include "unity.h"
#include <jce/middleware/scene/jce_scene.h>
#include <jce/renderer/jce_pbr_material.h>
#include <string.h>

enum { SR_RK_OTHER, SR_RK_MODEL };
typedef struct {
    int render_kind, lod_level;
    bool world_valid, lod_culled;
    float lod_fade;
} SrEntityCull;
typedef struct { JceEntity *entities; int count; } EntityList;
typedef struct { uint32_t entity; bool done; } FadeSlot;
typedef struct {
    SrEntityCull *ecull;
    jce_mat4 *ecull_world;
    float fade_time;
    FadeSlot *fade_state;
    uint32_t fade_state_cap;
    const char *tile_material, *tile_root;
    size_t tile_root_len;
} JceSceneRenderer;
typedef struct { bool blended, masked; } JceModel;
struct JceScene {
    JceMeshRenderer *mesh;
    JceEntity missing, disabled, shadow_only;
};

static const JceMeshRenderer *mesh_port(const JceScene *s, JceEntity e)
{
    return e == s->missing ? NULL : &s->mesh[e];
}

static bool enabled_port(const JceScene *s, JceEntity e, uint64_t flag)
{
    return flag == JCE_COMP_FLAG_MESH_RENDERER && e != s->disabled;
}

static bool jce_scene_mesh_renderer_shadow_only(const JceScene *s, JceEntity e)
{
    return e == s->shadow_only;
}

static const JceModel *jce_scene_renderer_get_model(JceSceneRenderer *sr, const char *path)
{
    static const JceModel opaque = {false, false}, blend = {true, false}, mask = {false, true};
    (void)sr;
    if (!strcmp(path, "tiles/missing")) return NULL;
    if (!strcmp(path, "tiles/glass")) return &blend;
    if (!strcmp(path, "tiles/leaves")) return &mask;
    return &opaque;
}

static bool jce_model_has_blended_primitives(const JceModel *m) { return m->blended; }
static bool jce_model_depth_masked(const JceModel *m) { return m->masked; }
static uint32_t sr_fade_slot(const JceSceneRenderer *sr, uint32_t e)
{
    return e & (sr->fade_state_cap - 1u);
}

#define jce_scene_get_mesh_renderer_const mesh_port
#define jce_scene_component_enabled enabled_port
#include "jce_sr_opaque_tiles.h"
#undef jce_scene_component_enabled
#undef jce_scene_get_mesh_renderer_const

enum { COUNT_MAX = SR_TILE_WINDOW * 2 + 3 };
static JceEntity ids[COUNT_MAX];
static JceMeshRenderer mesh[COUNT_MAX + 1];
static SrEntityCull cull[COUNT_MAX];
static jce_mat4 world[COUNT_MAX], view;
static FadeSlot fades[256];
static EntityList list;
static JceScene scene;
static JceSceneRenderer sr;

static void setup_tiles(int n)
{
    memset(&scene, 0, sizeof(scene));
    memset(&sr, 0, sizeof(sr));
    memset(cull, 0, sizeof(cull));
    memset(mesh, 0, sizeof(mesh));
    memset(fades, 0, sizeof(fades));
    view = jce_m4_identity();
    list.entities = ids;
    list.count = n;
    scene.mesh = mesh;
    sr.tile_material = "floor.mat.json";
    sr.tile_root = "tiles/";
    sr.tile_root_len = strlen(sr.tile_root);
    sr.ecull = cull;
    sr.ecull_world = world;
    sr.fade_state = fades;
    sr.fade_state_cap = sizeof(fades) / sizeof(fades[0]);
    for (int i = 0; i < n; ++i) {
        /* Entity ID and cull/world index belong to different domains. */
        const int e = n - i;
        ids[i] = (JceEntity)e;
        mesh[e].visible = true;
        mesh[e].material_path = sr.tile_material;
        mesh[e].mesh_path = "tiles/stone";
        cull[i].render_kind = SR_RK_MODEL;
        cull[i].world_valid = true;
        cull[i].lod_fade = 1.0f;
        world[i] = jce_m4_identity();
        world[i].col[3] = jce_v4((float)i, 0, -(float)e, 1);
        fades[e].entity = (uint32_t)e;
        fades[e].done = true;
    }
}

void setUp(void) { setup_tiles(5); }
void tearDown(void) {}

static void check_order(const int *expected, const char *reason)
{
    /* Each camera pass owns its cursor, exactly as in the gather loop. */
    SrTileRun run = {0};
    JceEntity before[COUNT_MAX];
    memcpy(before, ids, sizeof(before));
    for (int at = 0; at < list.count; ++at) {
        const int i = sr_tile_index(&run, &sr, &scene, &list, at, &view);
        TEST_ASSERT_EQUAL_INT_MESSAGE(expected[at], i, reason);
    }
    TEST_ASSERT_EQUAL_MEMORY_MESSAGE(before, ids, sizeof(before), reason);
}

static void test_eye_depth_stable_ties_and_fresh_views(void)
{
    const int ties[] = {4, 1, 3, 0, 2};
    const int side[] = {0, 1, 2, 3, 4};
    const int moved[] = {4, 0, 1, 2, 3};
    world[2].col[3].z = world[0].col[3].z;
    world[1].col[3].z = world[3].col[3].z;
    check_order(ties, "equal eye depth retains submission order");
    view.col[0] = jce_v4(0, 0, -1, 0);
    view.col[2] = jce_v4(1, 0, 0, 0);
    view.col[3].z = -5;
    check_order(side, "second camera looks along positive X");
    world[4].col[3].x = -2;
    check_order(moved, "next frame sees transform changes");
    view = jce_m4_identity();
    check_order(ties, "previous gathers keep cache slots intact");
}

static void test_ineligible_entries_split_both_sides(void)
{
    const int fenced[] = {1, 0, 2, 4, 3};
    JceMeshRenderer *mid = &mesh[ids[2]];
#define FENCE(change) do { setup_tiles(5); change; check_order(fenced, #change); } while (0)
    FENCE(mid->material_path = "floor.mat.json.copy");
    FENCE(mid->material_path = NULL);
    FENCE(mid->mesh_path = "tiles-other/stone");
    FENCE(mid->mesh_path = NULL);
    FENCE(mid->mesh_path = "tiles/missing");
    FENCE(mid->mesh_path = "tiles/glass");
    FENCE(mid->mesh_path = "tiles/leaves");
    FENCE(mid->alpha_mode = JCE_ALPHA_MASK);
    FENCE(mid->alpha_mode = JCE_ALPHA_BLEND);
    FENCE(mid->visible = false);
    FENCE(mid->stencil_func = 1);
    FENCE(mid->toon = true);
    FENCE(mid->has_albedo_runtime = true);
    FENCE(mid->render_priority = -1);
    FENCE(scene.missing = ids[2]);
    FENCE(scene.disabled = ids[2]);
    FENCE(scene.shadow_only = ids[2]);
    FENCE(cull[2].render_kind = SR_RK_OTHER);
    FENCE(cull[2].world_valid = false);
    FENCE(cull[2].lod_level = 1);
    FENCE(cull[2].lod_culled = true);
    FENCE(cull[2].lod_fade = 0.99f);
    FENCE(cull[2].lod_fade = NAN);
    FENCE(world[2].col[3].z = NAN);
    FENCE(world[2].col[3].z = INFINITY);
#undef FENCE
}

static void test_program_boundaries_and_invalid_handles(void)
{
    const int split[] = {1, 0, 3, 2, 5, 4, 7, 6};
    const int same[] = {7, 6, 5, 4, 3, 2, 1, 0};
    const int invalid[] = {1, 0, 2, 3, 7, 6, 5, 4};
    setup_tiles(8);
    for (int i = 0; i < 8; ++i) {
        JceMeshRenderer *mr = &mesh[ids[i]];
        mr->has_custom_program = i != 4 && i != 5;
        mr->custom_program_idx = (uint16_t)(i < 2 ? 0 : 7);
    }
    mesh[ids[4]].custom_program_idx = 19; /* ignored without a resolved program */
    check_order(split, "zero is valid, path-only and distinct handles split runs");
    mesh[ids[0]].custom_program_idx = mesh[ids[1]].custom_program_idx = 7;
    mesh[ids[4]].has_custom_program = mesh[ids[5]].has_custom_program = true;
    mesh[ids[4]].custom_program_idx = 7;
    check_order(same, "a single prelinked program is sortable");
    mesh[ids[2]].custom_program_idx = mesh[ids[3]].custom_program_idx = UINT16_MAX;
    check_order(invalid, "two adjacent invalid handles stay in order");
}

static void test_fade_lookup_is_read_only_and_rechecked(void)
{
    const int all[] = {4, 3, 2, 1, 0};
    const int none[] = {0, 1, 2, 3, 4};
    const int split[] = {1, 0, 2, 4, 3};
    FadeSlot saved[256];
    sr.fade_time = 1;
    fades[ids[2]].done = false;
    memcpy(saved, fades, sizeof(saved));
    check_order(split, "unfinished fade");
    TEST_ASSERT_EQUAL_MEMORY(saved, fades, sizeof(saved));
    fades[ids[2]].done = true;
    check_order(all, "settled fade");
    fades[ids[2]].entity = 0;
    memcpy(saved, fades, sizeof(saved));
    check_order(split, "missing entity despite stale done bit");
    TEST_ASSERT_EQUAL_MEMORY(saved, fades, sizeof(saved));
    sr.fade_state_cap = 0;
    sr.fade_state = NULL;
    check_order(none, "no table while streaming");
    sr.fade_time = 0;
    check_order(all, "streaming disabled");
}

static void test_live_count_and_windows_after_barriers(void)
{
    const int prefix[] = {2, 1, 0};
    int expected[COUNT_MAX];
    list.count = 3; /* Two nearer residents remain in the allocation past count. */
    check_order(prefix, "only use the active list");
    setup_tiles(COUNT_MAX);
    for (int i = 0; i < COUNT_MAX; i += SR_TILE_WINDOW + 1) {
        mesh[ids[i]].alpha_mode = JCE_ALPHA_MASK;
        expected[i] = i;
        if (i == COUNT_MAX - 1) break;
        for (int j = 1; j <= SR_TILE_WINDOW; ++j)
            expected[i + j] = i + SR_TILE_WINDOW + 1 - j;
    }
    check_order(expected, "a full new window starts after each fixed entry");
}

static void test_capacity_and_tail(void)
{
    const int lengths[] = {1, SR_TILE_WINDOW - 1, SR_TILE_WINDOW,
                           SR_TILE_WINDOW + 1, 2 * SR_TILE_WINDOW, COUNT_MAX};
    int expected[COUNT_MAX];
    for (size_t k = 0; k < sizeof(lengths) / sizeof(lengths[0]); ++k) {
        const int n = lengths[k];
        setup_tiles(n);
        for (int start = 0; start < n; start += SR_TILE_WINDOW) {
            int end = start + SR_TILE_WINDOW;
            if (end > n) end = n;
            for (int at = start; at < end; ++at) expected[at] = end - 1 - (at - start);
        }
        check_order(expected, "no crossing a full window or partial tail");
    }
}

int main(void)
{
    UNITY_BEGIN();
    RUN_TEST(test_eye_depth_stable_ties_and_fresh_views);
    RUN_TEST(test_ineligible_entries_split_both_sides);
    RUN_TEST(test_program_boundaries_and_invalid_handles);
    RUN_TEST(test_fade_lookup_is_read_only_and_rechecked);
    RUN_TEST(test_live_count_and_windows_after_barriers);
    RUN_TEST(test_capacity_and_tail);
    return UNITY_END();
}
