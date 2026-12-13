/*
 * jce_editor_scene_serial.cpp  Scene JSON serialization — thin wrapper.
 *
 * All component-level JSON serialization lives in the engine's
 * jce_scene_serial module.  This file handles editor-specific
 * concerns: prefab tree serialization, file I/O with dialogs,
 * undo/redo snapshot integration, mesh asset validation, and
 * round-trip verification.
 */

#include "jce_editor_file_util.h"
#include "core/jce_editor_state_internal.h"
#include "core/jce_editor_config.h"
#include "core/jce_editor_project_state.h"   /* per-project last_scene */
#include "core/jce_build_manager.h"
#include "core/jce_editor_toast.h"
#include "core/jce_editor_i18n.h"
#include "core/jce_editor_scene_rendering_defaults.h"
#include "core/jce_editor_script_backends.h"   /* project script modules */
#include "core/jce_editor_scene_file_watch.h"
#include "scene/jce_editor_scene_render.h"
#include "scene/jce_editor_game_render.h"
#include "scene/jce_editor_scene_asset_cache.h"
#include "ui/jce_editor_panels.h"

extern "C" {
#include <jce/middleware/scene/jce_scene_components_json.h>
#include <jce/middleware/scene/jce_material_override.h>
#include <jce/middleware/scene/jce_component_registry.h>
#include <jce/middleware/scene/jce_scene.h>   /* jce_scene_particles_set_asset_root */
#include <jce/os/core/jce_filesystem.h>
#include <jce/os/core/jce_path.h>
#include <jce/os/core/jce_alloc.h>
#include <jce/os/core/jce_async.h>
#include <jce/os/core/jce_timer.h>
#include <jce/os/core/jce_thread.h>
#include <jce/renderer/jce_model.h>
#include <jce/renderer/jce_pbr_material.h>
}

#include "scene/jce_asset_path_index.h"
#include "io/jce_editor_prefab_override.h"
#include "io/jce_editor_mesh_predecode.h"
#include "io/jce_editor_bundle_render_pipeline.h"



#include <cmath>
#include <cstring>
#include <memory>
#include <string>
#include <unordered_set>
#include <vector>

#include <jce/os/core/jce_str.h>
#include "core/jce_editor_project.h"
#include "core/jce_editor_project_context.h"
#include "core/jce_editor_scene_route.h"

/* Project-root switch (dialogs/jce_dialog_project.cpp) — reloads the
 * manifest, asset DB root, PAK key, and game string tables. */
bool jce_editor_prepare_project_switch(const char *next_root);
bool set_current_project_root(const char *path);

/* Remember the just-loaded/saved scene as this project's resume target
 * (per-project store), alongside the global last_scene_path that drives
 * cold-boot restore.  No-op when no project store is active. */
static void mirror_last_scene_to_project(const char *scene_path)
{
    if (scene_path && scene_path[0] && jce_editor_pstate_active())
        jce_editor_pstate_set_str("last_scene", scene_path);
}

/* ── Project-root follow on scene open ─────────────────────────────
 *
 * Opening a scene IS opening its project.  Without this, the project
 * root stays at whatever was opened last (often a different project
 * from recents) and every root-based mechanism silently degrades:
 * path relativization falls back to absolute paths, the model
 * importer's extracted textures stay CWD-relative, and the bundle
 * packer treats the project's own assets as "external".  Walk up from
 * the scene file through the public project resolver. A Bundle keeps a valid
 * explicit authoring context because archive storage is independent of it. */
static bool prepare_scene_project_switch(const char *content_path,
                                         bool preserve_current_project = false)
{
    char candidate[512];
    if (!jce_editor_project_context_select(content_path,
            jce_editor_current_project_root(), preserve_current_project,
            candidate, sizeof(candidate))) {
        if (preserve_current_project) return true;
        return jce_editor_prepare_project_switch(nullptr);
    }
    return jce_editor_prepare_project_switch(candidate);
}

static bool scene_document_admitted(const JceJson *root, const char *path)
{
    if (!jce_json_is_object(root)) {
        LOG_WARN(LOG_TAG, "scene load failed (JSON object): %s", path);
        return false;
    }
    int major = (int)JCE_SCENE_CONTRACT_MAJOR;
    int minor = (int)JCE_SCENE_CONTRACT_MINOR;
    parse_scene_contract_version(root, &major, &minor);
    if (!jce_scene_contract_major_compatible((uint32_t)major)) {
        LOG_WARN(LOG_TAG, "scene load failed: unsupported contract major %d: %s", major, path);
        return false;
    }
    return true;
}

static bool follow_scene_project_root(const char *scene_path,
                                      bool preserve_current_project = false)
{
    char norm[512];
    if (!jce_editor_project_context_select(scene_path,
            jce_editor_current_project_root(), preserve_current_project,
            norm, sizeof(norm))) {
        /* An already-opened Bundle owns its temporary mount/pipeline here.
         * Its absent authoring manifest is not a plain-source project close. */
        if (preserve_current_project) return true;
        /* No manifest is a real transition away from an old project. Retire
         * its modules/settings through the existing transaction, not a string
         * assignment, while keeping the scene's content base independent. */
        if (!set_current_project_root(nullptr)) return false;
        update_scene_dir_from_path(scene_path);
        jce_editor_assets_set_project(jce_editor_scene_content_root());
        return true;
    }

    /* Switch manifest-driven subsystems only on a real change. */
    extern char s_current_project_root[512];
    if (!jce_editor_project_path_equal(s_current_project_root, norm)) {
        LOG_INFO(LOG_TAG,
                 "scene belongs to project '%s' — following as "
                 "current project root", norm);
        if (!set_current_project_root(norm)) return false;
    }

    /* The canonical asset base (what saved refs are relative to)
     * is <project>/<source_assets>, not the project dir itself. */
    const JceProject *jp = jce_editor_project_get();
    const char *src = (jp && jp->source_assets && jp->source_assets[0])
                      ? jp->source_assets : "assets";
    /* JCE_PROJECT_SCENE_ROUTE_V2: source_assets may be absolute; joining
     * project_root + absolute source silently fabricated a nonexistent path. */
    std::string assets_base = jce_editor_scene_route::asset_root(norm, src);
    if (assets_base.empty() || !jce_fs_host_exists_dir(assets_base.c_str())) {
        LOG_WARN(LOG_TAG,
                 "Scene project source_assets missing/invalid ('%s'); using %s",
                 src, norm);
        assets_base = norm;
    }
    const char *cur = jce_editor_assets_get_project();
    if (!cur || !jce_editor_project_path_equal(cur, assets_base.c_str()))
        jce_editor_assets_set_project(assets_base.c_str());

    /* Bind render settings and component-relative assets before the
     * scene starts building lazy renderer/particle state. */
    if (!preserve_current_project)
        update_scene_dir_from_path(scene_path);
    else
        jce_editor_scene_render_refresh_content_context();

    /* The project's NATIVE script modules are manifest-driven too.
     *
     * jce_editor_script_backends.h states the contract as "every time
     * the current project changes", and this is such a time -- but
     * the only callers were the project DIALOG, so following a scene
     * into its project adopted the root for paths, assets and render
     * settings and left the script modules belonging to whatever was
     * open before (usually nothing).
     *
     * The cost is not a warning.  A C or C++ script is a CLASS in a
     * shared object named in jce_project.json, so with no module
     * loaded every .jcec and .jcecpp component in the scene is
     * refused by name -- "NO NATIVE SCRIPT MODULE IS LOADED IN THIS
     * PROCESS" -- while the shipped game, which links the same
     * modules into its own executable, runs them from the same scene
     * file.  Measured on a seven-language project: the editor ran
     * three of the seven languages, and the two native ones failed
     * here.
     *
     * Safe to call repeatedly and with a project that declares no
     * modules, which the header says explicitly. */
    jce_editor_script_modules_reload(norm);
    return true;
}

/* ── Prefab source instantiation (scratch scene, for override diff) ────
 *
 * Load a prefab .prefab.json into a private throwaway scene and parse its
 * root node's components onto a single scratch entity.  Returns that
 * entity (the caller diffs the live instance against it, then destroys the
 * scratch scene).  Children are NOT instantiated — per-component override
 * tracking is root-level for the MVP.  Returns 0 on any failure (caller
 * then falls back to the legacy full snapshot — backward compatible). */
struct PrefabSource {
    JceScene *scene = nullptr;
    JceEntity root  = 0;
};

static bool load_prefab_source(const char *prefab_path, PrefabSource *out)
{
    if (!prefab_path || !prefab_path[0] || !out) return false;

    JceJson *root_json = jce_json_parse_file(prefab_path);
    if (!root_json) return false;

    const JceJson *node = find_prefab_root_node(root_json);
    if (!node) { jce_json_free(root_json); return false; }

    JceScene *scratch = jce_scene_create();
    if (!scratch) { jce_json_free(root_json); return false; }

    JceEntity e = jce_scene_create_entity(scratch, "prefab_source");
    if (e == 0) {
        jce_scene_destroy(scratch);
        jce_json_free(root_json);
        return false;
    }
    /* Overlay the source's components onto the scratch entity through the
     * engine's per-component parsers (same path the live instantiation
     * uses), so the byte layout matches the live instance exactly. */
    jce_scene_parse_entity_json(scratch, e, node);
    jce_json_free(root_json);

    out->scene = scratch;
    out->root  = e;
    return true;
}

static void free_prefab_source(PrefabSource *src)
{
    if (src && src->scene) {
        jce_scene_destroy(src->scene);
        src->scene = nullptr;
        src->root  = 0;
    }
}

/* ── Serialize entity tree to JSON (recursive, for prefabs) ──────────
 *
 * `emit_overrides`: when true AND the entity is a prefab instance whose
 * source .prefab.json loads, emit the additive Unity/Godot override form
 * (an "overrides":[componentNames] array + ONLY the differing components)
 * instead of the full component snapshot.  When false (prefab-FILE save,
 * clipboard copy) or the source cannot be loaded, the legacy full snapshot
 * is written — so existing callers and legacy files are byte-unchanged. */
static JceJson *serialize_entity_tree_json_ex(uint32_t entity_id,
                                              bool emit_overrides);

JceJson *serialize_entity_tree_json(uint32_t entity_id)
{
    /* Default callers (prefab-file save, copy/paste clipboard) keep the
     * full-snapshot behaviour — only an explicit override-aware caller
     * opts into the diff form. */
    return serialize_entity_tree_json_ex(entity_id, false);
}

/* Override-aware scene serializer: embeds prefab instances as override
 * diffs.  Used by the tree-format scene writer + the override test. */
JceJson *serialize_entity_tree_json_overrides(uint32_t entity_id)
{
    return serialize_entity_tree_json_ex(entity_id, true);
}

static JceJson *serialize_entity_tree_json_ex(uint32_t entity_id,
                                              bool emit_overrides)
{
    if (!s.scene || entity_id == 0) return NULL;
    JceEntity e = (JceEntity)entity_id;
    JceEditorMeta *meta = jce_scene_get_editor_meta(s.scene, e);
    if (!meta) return NULL;

    JceJson *node = jce_json_object();
    if (!node) return NULL;

    jce_json_set_string(node, "name", meta->name);
    jce_json_set_bool(node, "enabled", meta->enabled);
    /* Per-component enable toggles.  The scan lives in the engine now
     * (jce_scene_write_disabled_components): this file used to carry a
     * hand-copied duplicate whose comment ASSERTED it matched the
     * engine writer — a claim maintained by hand, which is exactly how
     * the two drift. */
    jce_scene_write_disabled_components(node, s.scene, e);

    jce_json_set_number(node, "tagColor", (double)meta->tag_color);
    if (meta->tag[0] != '\0')
        jce_json_set_string(node, "tag", meta->tag);
    /* Entity LAYER (the ECS component, NOT JceEditorMeta.layer).  Same
     * gate and same source as the engine writer — shared outright now
     * rather than mirrored, so "byte-identical nodes" is a property of
     * one implementation instead of a promise in two comments. */
    jce_scene_write_entity_layer(node, s.scene, e);

    if (meta->prefab_instance) {
        jce_json_set_bool(node, "prefabInstance", true);
        if (meta->prefab_path[0] != '\0')
            jce_json_set_string(node, "prefabPath", meta->prefab_path);
    }

    /* Component serialization.
     *
     * Override path: a prefab INSTANCE with a loadable source emits the
     * additive "overrides":[...] array + ONLY the components that differ
     * byte-wise from the source (Transform is diffed like any other row).
     * Everything else (regular entities, instances whose source is
     * missing, prefab-FILE saves, clipboard copies) falls through to the
     * legacy FULL snapshot — keeping old scenes/files byte-identical. */
    bool wrote_overrides = false;
    std::vector<jce_prefab_override::ChildOverride> child_ovs;
    if (emit_overrides && meta->prefab_instance && meta->prefab_path[0]) {
        PrefabSource src;
        if (load_prefab_source(meta->prefab_path, &src)) {
            /* THE SHAPE GATE.  A child is addressed by INDEX PATH, which is
             * only meaningful while the instance still has the source's
             * shape: jce_scene_get_children returns creation order, but
             * destroying a middle child SWAP-REMOVES (A B C D E -> A B E D).
             * Once an author has added or deleted a child anywhere inside the
             * instance, no path can be trusted, so the whole override form is
             * declined for this node and the legacy FULL snapshot below runs
             * instead -- which preserves the entire subtree exactly as it
             * does today.  Compactness is what is lost, never the edits. */
            if (jce_prefab_override::subtree_shape_matches(s.scene, e,
                                                           src.scene, src.root)) {
                wrote_overrides = jce_prefab_override::write_override_node(
                    node, s.scene, e, src.scene, src.root);
                if (wrote_overrides)
                    child_ovs = jce_prefab_override::compute_child_overrides(
                        s.scene, e, src.scene, src.root);
            }
            free_prefab_source(&src);
        }
    }
    if (!wrote_overrides) {
        /* Delegate full component serialization to the engine. */
        JceJson *comps = jce_scene_serialize_entity_components(s.scene, e);
        if (comps)
            jce_json_set_child(node, "components", comps);
    }

    JceJson *children = jce_json_array();
    if (!children) {
        jce_json_free(node);
        return NULL;
    }
    jce_json_set_child(node, "children", children);

    /* In override mode an instance root's children come ENTIRELY from the
     * source on load (instantiate_prefab rebuilds the subtree), so we do NOT
     * re-serialize them as child nodes — that would duplicate them.
     *
     * But they are not written off either.  Every DESCENDANT that differs
     * from its source counterpart is emitted into "childOverrides" below,
     * addressed by index path.  Until that existed this branch simply dropped
     * them: move an instance root one metre and every edit the author had
     * made to any child vanished on save, silently, with the file still
     * loading cleanly.
     *
     * Regular entities (and the full-snapshot path) recurse as before. */
    if (wrote_overrides && !child_ovs.empty()) {
        JceJson *arr = jce_json_array();
        if (arr) {
            for (const auto &co : child_ovs) {
                JceJson *row = jce_json_object();
                if (!row) continue;
                JceJson *path = jce_json_array();
                for (int idx : co.path)
                    jce_json_array_push(path, jce_json_number((double)idx));
                jce_json_set_child(row, "path", path);
                /* The name is a WITNESS, not an address: the loader checks it
                 * and skips the row when it disagrees, so a file written
                 * against an older prefab degrades to "this override did not
                 * apply" instead of landing on the wrong child. */
                jce_json_set_string(row, "name", co.name.c_str());
                JceJson *comps = jce_scene_serialize_entity_components(
                    s.scene,
                    jce_prefab_override::resolve_child_path(s.scene, e, co.path));
                if (comps)
                    jce_json_set_child(row, "components", comps);
                jce_json_array_push(arr, row);
            }
            jce_json_set_child(node, "childOverrides", arr);
        }
    }
    if (!wrote_overrides) {
        JceEntity child_buf[JCE_MAX_CHILDREN];
        int cn = jce_scene_get_children(s.scene, e, child_buf,
                                        JCE_MAX_CHILDREN);
        for (int i = 0; i < cn; i++) {
            JceJson *child = serialize_entity_tree_json_ex(
                (uint32_t)child_buf[i], emit_overrides);
            if (child)
                jce_json_array_push(children, child);
        }
    }

    return node;
}

/* ── Build full scene JSON root (delegates to engine) ──────────────── */

JceJson *build_scene_json_root(void)
{
    /* The engine serializer emits the contract envelope format. */
    return jce_scene_save_json(s.scene);
}

JceJson *build_prefab_json_root(uint32_t entity_id)
{
    JceJson *root = jce_json_object();
    JceJson *contract = jce_json_object();
    JceJson *prefab = jce_json_object();
    JceJson *root_node = serialize_entity_tree_json(entity_id);
    if (!root || !contract || !prefab || !root_node) {
        jce_json_free(root);
        jce_json_free(contract);
        jce_json_free(prefab);
        jce_json_free(root_node);
        return NULL;
    }

    jce_json_set_child(root, JCE_SCENE_CONTRACT_KEY, contract);
    jce_json_set_string(contract, JCE_SCENE_CONTRACT_NAME_KEY,
                        JCE_SCENE_CONTRACT_NAME);
    jce_json_set_int(contract, JCE_SCENE_CONTRACT_MAJOR_KEY,
                     JCE_SCENE_CONTRACT_MAJOR);
    jce_json_set_int(contract, JCE_SCENE_CONTRACT_MINOR_KEY,
                     JCE_SCENE_CONTRACT_MINOR);

    jce_json_set_child(root, "prefab", prefab);
    jce_json_set_int(prefab, JCE_SCENE_VERSION_KEY,
                     JCE_SCENE_CONTRACT_MAJOR);
    jce_json_set_child(prefab, "root", root_node);
    return root;
}

/* ── Find prefab root node in parsed JSON ────────────────────────── */

const JceJson *find_prefab_root_node(const JceJson *root)
{
    if (!root) return NULL;

    if (jce_json_is_object(root)) {
        const JceJson *prefab = jce_json_get(root, "prefab");
        if (jce_json_is_object(prefab)) {
            const JceJson *node = jce_json_get(prefab, "root");
            if (jce_json_is_object(node))
                return node;
        }
        if (looks_like_entity_object(root))
            return root;
    }

    return NULL;
}

/* ── Mark entity subtree as prefab instance ──────────────────────── */

void mark_prefab_instance_recursive(uint32_t entity_id, const char *prefab_path)
{
    if (!s.scene || entity_id == 0) return;
    JceEditorMeta *m = jce_scene_get_editor_meta(s.scene, (JceEntity)entity_id);
    if (!m) return;

    if (prefab_path && prefab_path[0] != '\0') {
        m->prefab_instance = true;
        m->prefab_path = jce_scene_intern(s.scene, prefab_path);
    } else {
        m->prefab_instance = false;
        m->prefab_path = jce_scene_intern(s.scene, "");
    }

    uint32_t child_ids[JCE_MAX_CHILDREN];
    int child_count = jce_state_entity_children(entity_id, child_ids, JCE_MAX_CHILDREN);
    for (int i = 0; i < child_count; i++)
        mark_prefab_instance_recursive(child_ids[i], prefab_path);
}

/* ── Mesh asset validation (glTF/GLB via engine cgltf) ────────────── */

static bool is_gltf_extension(const char *path)
{
    const char *dot = strrchr(path, '.');
    if (!dot) return false;
    return (strcmp(dot, ".gltf") == 0 || strcmp(dot, ".glb") == 0 ||
            strcmp(dot, ".GLTF") == 0 || strcmp(dot, ".GLB") == 0);
}

/* ── Async post-save mesh-asset validation ────────────────────────────
 *
 * Verifying that every referenced glTF still loads through the engine's
 * cgltf path means an open-read + full CPU parse per mesh — pure I/O +
 * compute with no ECS / GPU touch.  That's exactly the work the engine's
 * own async loader keeps OFF the main thread (jce_scene_async.c).  We
 * snapshot the resolved mesh paths on the main thread (cheap ECS walk),
 * then read+parse them on a worker; results go to the engine logger,
 * which is thread-safe.  The round-trip validation stays synchronous
 * because it instantiates a flecs scene (entity creation is main-thread
 * only — same constraint the engine respects). */
/* `seen` is not an optimisation, it is the difference between 40 files and
 * 1789.  The gather walks ENTITIES, and a scene places the same handful of
 * props thousands of times -- hidden_cove has 1789 MeshRenderers referencing
 * 40 distinct glTF files.  Without dedup this pass decoded each of those 40
 * about 45 times over, which is why it could never finish before the first
 * frame needed the results. */
struct MeshGatherCtx { std::vector<std::string> abs; std::vector<std::string> rel;
                       std::unordered_set<std::string> seen;
                       const char *scene_dir; };

static void mesh_gather_cb(JceScene *sc, JceEntity e, void *ud)
{
    auto *ctx = static_cast<MeshGatherCtx *>(ud);

    JceMeshRenderer *mr = jce_scene_get_mesh_renderer(sc, e);
    if (!mr || mr->mesh_path[0] == '\0') return;
    if (!is_gltf_extension(mr->mesh_path)) return;
    if (!ctx->seen.insert(mr->mesh_path).second) return;   /* already queued */

    /* Resolve exactly the way ed_load_model_cb does, or this pass reads files
     * that are not there.  Joining scene_dir was wrong for every scene whose
     * meshes do not sit beside it: hidden_cove references
     * "models/nature/Bush_Common.gltf" from assets/scenes/, so the join
     * produced assets/scenes/models/nature/... -- and jce_fs_host_read_all
     * failed on all 49, `checked` stayed 0, and mesh_valid_finalize logs
     * nothing when checked is 0.  A validation pass that validated nothing and
     * said nothing, for as long as it has existed. */
    char abs_path[1024];
    char resolved[512];
    if (jce_editor_scene_asset_cache_resolve_mesh_path(
            mr->mesh_path, resolved, (int)sizeof(resolved))) {
        snprintf(abs_path, sizeof(abs_path), "%s", resolved);
    } else if (!jce_path_is_absolute(mr->mesh_path) && ctx->scene_dir && ctx->scene_dir[0]) {
        jce_path_join(abs_path, sizeof(abs_path), ctx->scene_dir, mr->mesh_path);
    } else {
        snprintf(abs_path, sizeof(abs_path), "%s", mr->mesh_path);
    }
    ctx->abs.emplace_back(abs_path);
    ctx->rel.emplace_back(mr->mesh_path);
}

/* Shared by every shard.  One task looping over all 49 files only ever
 * occupies ONE worker, which is why raising the pool's worker count changed
 * nothing: 4.5 s of decode stayed 4.5 s of wall clock.  The list is read-only
 * once submitted; the two counters are the only mutable state and take the
 * lock. */
struct MeshValidJob {
    std::vector<std::string> abs;   /* resolved absolute paths */
    std::vector<std::string> rel;   /* scene-relative, for logging */
    int                      checked = 0;
    int                      failed  = 0;
    int                      shards_left = 0;
    JceMutex                *lock = nullptr;
};

enum { MV_MAX_SHARDS = 8 };
static JceAsyncTask *g_mv_tasks[MV_MAX_SHARDS] = {nullptr};
static int           g_mv_task_count = 0;
static MeshValidJob *g_mv_job    = nullptr;

/* Wall clock, so the startup report can say where the time went instead of
 * only how many decodes were claimed.  A hit count answers "did the store
 * work"; it does not answer "is decoding still the long pole", and those are
 * different questions with different fixes.  g_mv_decode_ms is submit ->
 * last shard done; g_mv_clock.blocked_ms is how long the main thread actually sat
 * in the wait, which is the only part the user sees as a frozen window. */
static struct MeshValidClock {
    uint64_t submit_pc;    /* stamped at submit                       */
    uint64_t last_pc;      /* stamped by whichever shard finishes last */
    double   blocked_ms;   /* how long the main thread sat in the wait */
} g_mv_clock;

/* Stamped by the WORKER, not by the completion callback.  The first version
 * stamped it in mesh_valid_finalize() and reported 0 ms every run: a
 * completion callback runs from the owner-thread pump, which happens AFTER
 * jce_async_task_wait_timeout() returns, so the report read the timer before
 * anything wrote it.  Same shape as the tear-down bug this round fixed --
 * "the task is done" and "its callback has run" are different facts.
 * jce_async_task_discard() covers the free-under-the-callback half; this is
 * the read-before-the-callback half, and only the call site can fix it. */

/* Which stride this shard walks.  Passed as the task user_data alongside the
 * shared job, so a shard is (job, index) with no per-shard allocation. */
struct MeshValidShard { MeshValidJob *job; int index; int stride; };

/* WORKER: read + CPU-decode each mesh (no ECS or bgfx object creation). */
static JceAsyncRunResult mesh_valid_worker(JceAsyncContext *ctx, void *arg)
{
    MeshValidShard *sh = (MeshValidShard *)arg;
    MeshValidJob   *j  = sh->job;
    struct ShardStamp {
        MeshValidJob *j;
        ~ShardStamp() {
            jce_mutex_lock(j->lock);
            const uint64_t now = jce_time_perf_counter();
            if (now > g_mv_clock.last_pc) g_mv_clock.last_pc = now;
            jce_mutex_unlock(j->lock);
        }
    } stamp{j};
    for (size_t i = (size_t)sh->index; i < j->abs.size();
         i += (size_t)sh->stride) {
        if (jce_async_context_cancel_requested(ctx))
            return JCE_ASYNC_RUN_CANCELLED;

        uint64_t file_size = 0;
        void *data = jce_fs_host_read_all(j->abs[i].c_str(), &file_size);
        if (!data) continue;
        jce_mutex_lock(j->lock); j->checked++; jce_mutex_unlock(j->lock);
        if (file_size > UINT32_MAX) {
            jce_free(data);
            jce_mutex_lock(j->lock); j->failed++; jce_mutex_unlock(j->lock);
            LOG_WARN(LOG_TAG, "mesh validation skipped oversized asset '%s'",
                     j->rel[i].c_str());
            continue;
        }
        /* Pass the resolved absolute path so the loader resolves any
         * external .bin buffer from the asset's own directory. */
        JceModelCpu *model = jce_model_decode_gltf_cpu_memory(
            data, (uint32_t)file_size, j->abs[i].c_str());
        jce_free(data);
        if (!model) {
            jce_mutex_lock(j->lock); j->failed++; jce_mutex_unlock(j->lock);
            LOG_WARN(LOG_TAG, "engine cgltf cannot load mesh '%s' — "
                     "runtime may fail to display this model",
                     j->rel[i].c_str());
        } else if (!jce_editor_mesh_predecode_put(j->rel[i].c_str(), model)) {
            /* Store full or already holding this key -- ownership stayed here. */
            jce_model_gltf_cpu_free(model);
        }
        /* On success the store owns it and ed_load_model_cb will claim it, so
         * the first frame pays only the GPU upload instead of decoding the
         * same file a second time on the main thread. */
    }
    return JCE_ASYNC_RUN_SUCCESS;
}

/* Runs once per shard on the owner thread.  Only the last one reports and
 * tears down -- the shards share one job and one set of counters. */
static void mesh_valid_finalize(JceAsyncTask *task, void *arg)
{
    MeshValidShard *sh = (MeshValidShard *)arg;
    if (!sh) return;
    MeshValidJob *j = sh->job;
    const bool ok = jce_async_task_state(task) == JCE_ASYNC_STATE_SUCCEEDED;
    delete sh;
    if (!j) return;

    jce_mutex_lock(j->lock);
    const bool last = (--j->shards_left) <= 0;
    const int checked = j->checked, failed = j->failed;
    jce_mutex_unlock(j->lock);
    if (!last) return;

    if (ok && checked > 0 && failed == 0) {
        LOG_SUCCESS(LOG_TAG, "mesh asset validation passed: %d glTF "
                    "files verified with engine cgltf", checked);
    } else if (failed > 0) {
        LOG_WARN(LOG_TAG, "mesh asset validation: %d/%d glTF files "
                 "failed engine cgltf load", failed, checked);
    }

    g_mv_job = nullptr;
    for (int t = 0; t < g_mv_task_count; ++t) {
        if (g_mv_tasks[t]) jce_async_task_release(g_mv_tasks[t]);
        g_mv_tasks[t] = nullptr;
    }
    g_mv_task_count = 0;
    if (j->lock) jce_mutex_destroy(j->lock);
    delete j;
}

/* Block until this scene's meshes are decoded, or `timeout_ms` elapses.
 *
 * Called once before the first scene render.  Without it the first frame and
 * the decode workers race INSIDE the frame: measured on hidden_cove, all 49
 * models were in the store by the time the frame ended, but only ~14 had been
 * claimed -- the other 35 were decoded a second time, on the main thread,
 * because the frame asked for them before the worker got there.
 *
 * Waiting looks like the opposite of an optimisation and is not: the work is
 * the same work, and doing it on 8 workers takes about an eighth as long as
 * doing it serially on the thread that is holding the window.  A timeout keeps
 * a stuck decode from becoming a hang; on expiry the old behaviour resumes,
 * and `timeout_ms` bounds the WHOLE call, not each shard. */
void jce_editor_wait_for_mesh_predecode(unsigned timeout_ms)
{
    /* Retain across the wait, and do not read g_mv_tasks[] inside it.
     *
     * mesh_valid_finalize() releases every handle in g_mv_tasks[] and zeroes
     * the count.  It is a completion callback, so it runs from the owner
     * thread's pump -- and jce_async_task_wait_timeout() PUMPS when the
     * executor is cooperative (jce_async.c: the pumping branch is guarded on
     * JCE_ASYNC_EXECUTION_COOPERATIVE).  On such an executor the last shard's
     * finalize can run inside this very call, drop the caller reference this
     * loop is holding, and let the reap drop the executor's -- destroying the
     * task while the wait is still standing on it.
     *
     * The default executor resolves AUTO -> THREADED on desktop, where the
     * wait blocks on a condition variable and pumps nothing, so today this
     * cannot happen.  That is safety by executor mode, not by construction:
     * AUTO is COOPERATIVE on Web, and a single-thread machine class picks it
     * explicitly elsewhere in the tree.  A reference of our own costs two
     * atomics and removes the dependency. */
    JceAsyncTask *local[MV_MAX_SHARDS];
    const int      n  = g_mv_task_count;
    const uint64_t t0 = jce_time_perf_counter();

    for (int t = 0; t < n; ++t)
        local[t] = g_mv_tasks[t] ? jce_async_task_retain(g_mv_tasks[t]) : NULL;
    /* One DEADLINE for the whole set, not one timeout per shard.  Passing
     * timeout_ms to each of up to MV_MAX_SHARDS waits makes the real bound
     * 8 x timeout_ms; the caller asks for 8000 ms as a hang guard and would
     * get 64 s of frozen window instead.  A guard whose bound is eight times
     * what it says is not a guard. */
    for (int t = 0; t < n; ++t) {
        if (!local[t])
            continue;
        {
            const double spent = jce_time_perf_to_ms(t0, jce_time_perf_counter());
            const double left  = (double)timeout_ms - spent;
            if (left <= 0.0)
                break;
            jce_async_task_wait_timeout(local[t], (uint32_t)left);
        }
    }
    for (int t = 0; t < n; ++t)
        if (local[t])
            jce_async_task_release(local[t]);

    g_mv_clock.blocked_ms += jce_time_perf_to_ms(t0, jce_time_perf_counter());
}

/* Reported at the first-frame KPI; see the comment on the timers. */
void jce_editor_mesh_predecode_timings(double *decode_ms, double *blocked_ms)
{
    if (decode_ms)
        *decode_ms = (g_mv_clock.submit_pc && g_mv_clock.last_pc > g_mv_clock.submit_pc)
                     ? jce_time_perf_to_ms(g_mv_clock.submit_pc, g_mv_clock.last_pc) : 0.0;
    if (blocked_ms) *blocked_ms = g_mv_clock.blocked_ms;
}

static void validate_mesh_assets(const char *scene_path)
{
    /* A prior validation still running: let it finish on its own (it
     * covers a near-identical scene state); skip starting a second. */
    if (g_mv_task_count > 0) return;

    char scene_dir[1024] = "";
    if (scene_path) {
        jce_path_parent(scene_dir, sizeof(scene_dir), scene_path);
    }

    MeshGatherCtx gctx;
    gctx.scene_dir = scene_dir[0] ? scene_dir : NULL;
    jce_scene_each_entity(s.scene, mesh_gather_cb, &gctx);
    if (gctx.abs.empty()) return;

    /* A previous scene's unclaimed decodes are dead weight — free them before
     * this scene fills the store. */
    jce_editor_mesh_predecode_reset();
    MeshValidJob *j = new MeshValidJob();
    j->abs  = std::move(gctx.abs);
    j->rel  = std::move(gctx.rel);
    j->lock = jce_mutex_create();

    /* One shard per worker, never more than there are files.  A single task
     * looping over the whole list occupies exactly one worker no matter how
     * large the pool is -- that is why the pool's worker count had no effect
     * until this was sharded. */
    int shards = (int)j->abs.size();
    if (shards > MV_MAX_SHARDS) shards = MV_MAX_SHARDS;
    if (shards < 1) shards = 1;
    j->shards_left = shards;
    g_mv_task_count = 0;
    g_mv_clock.submit_pc  = jce_time_perf_counter();
    g_mv_clock.last_pc    = 0;
    g_mv_clock.blocked_ms = 0.0;

    for (int sidx = 0; sidx < shards; ++sidx) {
    MeshValidShard *sh = new MeshValidShard{j, sidx, shards};
    JceAsyncTaskDesc desc;
    jce_async_task_desc_init(&desc);
    desc.work       = mesh_valid_worker;
    desc.complete   = mesh_valid_finalize;
    desc.user_data  = sh;
    desc.debug_name = "editor.mesh.validate";
    /* NORMAL, not LOW: on load this is on the critical path to a responsive
     * first frame -- at LOW it loses to whatever else the pool is doing and
     * the main thread decodes the same files itself. */
    desc.priority   = JCE_ASYNC_PRIORITY_NORMAL;
    JceAsyncTask *task =
        jce_async_submit(jce_async_default_executor(), &desc);
    if (!task) {
        delete sh;
        jce_mutex_lock(j->lock);
        j->shards_left--;
        jce_mutex_unlock(j->lock);
        LOG_WARN(LOG_TAG, "mesh validation task queue is full");
        continue;
    }
    g_mv_tasks[g_mv_task_count++] = task;
    }
    if (g_mv_task_count == 0) {
        if (j->lock) jce_mutex_destroy(j->lock);
        delete j;
        return;
    }
    g_mv_job = j;
}

/* Retained compatibility pump; completion is delivered by jce_async. */
extern "C" void jce_state_scene_serial_poll(void)
{
}

/* ── Post-load asset path repair (O(1) per path via asset index) ──── */
struct PathRepairCtx { int mesh_repaired; int mat_repaired; int mat_backfilled; };

static void repair_paths_cb(JceScene * /*sc*/, JceEntity e, void *ud)
{
    auto *ctx = static_cast<PathRepairCtx *>(ud);
    JceMeshRenderer *mr = jce_scene_get_mesh_renderer(s.scene, e);
    if (!mr) return;

    char resolved[512];

    /* A relative asset can exist under the selected content root without
     * existing under the process CWD. Use the regular exact-path resolver
     * before its legacy fuzzy repair; basename alone can select another asset. */
    if (mr->mesh_path[0] != '\0' && !jce_fs_host_exists_file(mr->mesh_path)) {
        if (jce_editor_scene_asset_cache_resolve_mesh_path(mr->mesh_path, resolved, (int)sizeof(resolved))) {
            mr->mesh_path = jce_scene_intern(s.scene, resolved);
            ctx->mesh_repaired++;
        }
    }

    if (mr->material_path[0] == '\0') return;

    bool repaired_mat = false;
    if (!jce_fs_host_exists_file(mr->material_path)) {
        if (jce_editor_scene_asset_cache_resolve_material_path(mr->material_path, resolved, (int)sizeof(resolved))) {
            mr->material_path = jce_scene_intern(s.scene, resolved);
            ctx->mat_repaired++;
            repaired_mat = true;
        }
    }

    /* Re-run material backfill so baseColor / texture refs get applied
     * even when the engine-side parser couldn't resolve the path.  We
     * always reapply when a real material file exists — material is the
     * single source of truth (Unity semantics).  Texture refs on the
     * renderer that the material does NOT specify are preserved below.
     * Use VFS-aware check so bundle-relative material paths also work. */
    {
        JceFileSystem *_afs = jce_fs_get_active();
        bool mat_accessible = (_afs && jce_fs_exists(_afs, mr->material_path))
                              || jce_fs_host_exists_file(mr->material_path);
        if (!mat_accessible) return;
    }
    (void)repaired_mat;

    JcePbrMaterial pbr = {};
    char tex_paths[5][256] = {};
    if (!jce_pbr_material_load_json(mr->material_path, &pbr, tex_paths))
        return;

    if (tex_paths[0][0]) mr->albedo_tex = jce_scene_intern(s.scene, tex_paths[0]);
    if (tex_paths[1][0]) mr->mr_tex = jce_scene_intern(s.scene, tex_paths[1]);
    if (tex_paths[2][0]) mr->normal_tex = jce_scene_intern(s.scene, tex_paths[2]);
    if (tex_paths[3][0]) mr->ao_tex = jce_scene_intern(s.scene, tex_paths[3]);
    if (tex_paths[4][0]) mr->emissive_tex = jce_scene_intern(s.scene, tex_paths[4]);
    /* ONLY WHAT THIS RENDERER DOES NOT OVERRIDE.  There was no guard at all
     * here, and the comment above justified it as "material is the single
     * source of truth (Unity semantics)" -- which is backwards about Unity,
     * where MaterialPropertyBlock exists precisely so per-instance overrides
     * and a shared material coexist. */
    jce_mesh_renderer_apply_material_pbr(mr, &pbr);
    ctx->mat_backfilled++;
}

static void repair_scene_asset_paths(void)
{
    if (!s.scene) return;
    if (jce_asset_path_index_size() == 0) return;
    PathRepairCtx ctx = { 0, 0, 0 };
    jce_scene_each_entity(s.scene, repair_paths_cb, &ctx);
    if (ctx.mesh_repaired || ctx.mat_repaired || ctx.mat_backfilled) {
        LOG_INFO(LOG_TAG,
                 "scene asset paths repaired: mesh=%d mat=%d mat_backfill=%d",
                 ctx.mesh_repaired, ctx.mat_repaired, ctx.mat_backfilled);
    }
}

/* ── Round-trip validation ────────────────────────────────────────── */

static void count_entity_cb(JceScene * /*s*/, JceEntity /*e*/, void *ud)
{
    (*(int *)ud)++;
}

static bool validate_scene_round_trip(const char *path)
{
    JceScene *verify = jce_scene_create();
    if (!verify) {
        LOG_ERROR(LOG_TAG, "round-trip validation: cannot create temp scene");
        return false;
    }

    bool ok = jce_scene_serial_load_file(verify, path);
    if (!ok) {
        LOG_ERROR(LOG_TAG, "round-trip validation FAILED: saved file cannot "
                  "be loaded back (%s)", path);
        jce_scene_destroy(verify);
        return false;
    }

    int loaded_count = 0;
    jce_scene_each_entity(verify, count_entity_cb, &loaded_count);

    int expected = (int)g_entity_order.size();
    if (loaded_count != expected) {
        LOG_WARN(LOG_TAG, "round-trip validation: entity count mismatch "
                 "(saved %d, loaded %d) in %s",
                 expected, loaded_count, path);
    } else {
        LOG_SUCCESS(LOG_TAG, "round-trip validation passed: %d entities (%s)",
                    loaded_count, path);
    }

    jce_scene_destroy(verify);
    return true;
}

/* ── Path relativization sweep (#4) ──────────────────────────────── */

static void rel_in_place(char *field, size_t cap, const char *base_dir)
{
    if (!field || field[0] == '\0') return;
    char tmp[1024];
    jce_editor_path_to_relative_to(tmp, sizeof(tmp), field, base_dir);
    if (tmp[0]) snprintf(field, cap, "%s", tmp);

    /* Self-contained-bundle warning: after relativization, an absolute path
     * (drive letter or UNC) means the asset lives outside the project root
     * and will NOT travel with a bundle.  Keep the path so the editor / Play
     * mode still resolves it on this machine; warn the user so they can
     * relocate the asset before packing a bundle. */
    bool is_abs = false;
    if (field[0] && field[1] == ':' &&
        ((field[0] >= 'A' && field[0] <= 'Z') || (field[0] >= 'a' && field[0] <= 'z'))) {
        is_abs = true;
    } else if (field[0] == '\\' && field[1] == '\\') {
        is_abs = true;
    } else if (field[0] == '/' && field[1] == '/') {
        is_abs = true;
    }
    if (is_abs) {
        LOG_WARN(LOG_TAG,
                 "scene references an asset outside the project root: '%s' "
                 "(kept; move it under the project root before packing a bundle)",
                 field);
    }
}

struct RelSweepCtx { JceScene *scene; const char *base_dir; };

/* rel_in_place for an interned field: the string is shared and immutable, so
 * the relative form is built in a scratch buffer and interned back. */
static void rel_interned(JceScene *sc, const char **field, const char *base)
{
    if (!field || !*field || !(*field)[0]) return;
    char tmp[512];
    snprintf(tmp, sizeof(tmp), "%s", *field);
    rel_in_place(tmp, sizeof(tmp), base);
    *field = jce_scene_intern(sc, tmp);
}

static void normalize_entity_paths_cb(JceScene *sc, JceEntity e, void *ud)
{
    RelSweepCtx *ctx = (RelSweepCtx *)ud;
    (void)sc;
    const char *base = ctx->base_dir;
    JceScene *scene = ctx->scene;

    JceEditorMeta *meta = jce_scene_get_editor_meta(scene, e);
    /* rel_interned, not rel_in_place: an interned string is shared and
     * immutable, so it cannot be rewritten in place.  The helper three
     * functions above was written for exactly this when MeshRenderer's paths
     * were interned. */
    if (meta) rel_interned(scene, &meta->prefab_path, base);

    if (JceMeshRenderer *mr = jce_scene_get_mesh_renderer(scene, e)) {
        /* Interned paths are immutable and shared, so an in-place rewrite is
         * not available: relativise into a scratch buffer and re-intern. */
        rel_interned(scene, &mr->mesh_path,     base);
        rel_interned(scene, &mr->material_path, base);
        rel_interned(scene, &mr->albedo_tex,    base);
        rel_interned(scene, &mr->mr_tex,        base);
        rel_interned(scene, &mr->normal_tex,    base);
        rel_interned(scene, &mr->ao_tex,        base);
        rel_interned(scene, &mr->emissive_tex,  base);
    }
    if (JceCompoundColliderComponent *cc = jce_scene_get_compound_collider(scene, e)) {
        rel_in_place(cc->model_path, sizeof(cc->model_path), base);
    }
    if (JceSpriteRendererComponent *sr = jce_scene_get_sprite_renderer(scene, e)) {
        rel_in_place(sr->sprite_path, sizeof(sr->sprite_path), base);
    }
    if (JceSpriteAnimatorComponent *sa = jce_scene_get_sprite_animator(scene, e)) {
        rel_in_place(sa->sheet_path, sizeof(sa->sheet_path), base);
        rel_in_place(sa->atlas_path, sizeof(sa->atlas_path), base);
    }
    if (JceSkeletalAnimatorComponent *ska = jce_scene_get_skeletal_animator(scene, e)) {
        rel_in_place(ska->skeleton_path, sizeof(ska->skeleton_path), base);
    }
    if (JceScriptComponent *scp = jce_scene_get_script(scene, e)) {
        rel_in_place(scp->script_path, sizeof(scp->script_path), base);
    }
    if (JceSkyboxComponent *sky = jce_scene_get_skybox(scene, e)) {
        rel_in_place(sky->hdr_path, sizeof(sky->hdr_path), base);
    }
    if (JceSequencePlayerComponent *sp = jce_scene_get_sequence_player(scene, e)) {
        rel_in_place(sp->seq_path, sizeof(sp->seq_path), base);
    }
}

static void normalize_all_scene_paths_to_relative(const char *scene_path)
{
    if (!s.scene || !scene_path) return;
    /* Relativize against the PROJECT ROOT, not the scene's parent dir.
     * Scenes commonly live in subdirectories (.jce/, scenes/) while
     * meshes/textures live under the project root sibling folders;
     * relative-to-scene-dir would produce "../foo/..." which the path
     * util rejects, leaking absolute paths into saved files. */
    const char *project = jce_editor_assets_get_project();
    char base[512] = {0};
    if (project && project[0]) {
        snprintf(base, sizeof(base), "%s", project);
    } else if (!jce_path_parent(base, sizeof(base), scene_path)) {
        return;
    }
    RelSweepCtx ctx{ s.scene, base };
    jce_scene_each_entity(s.scene, normalize_entity_paths_cb, &ctx);
}

/* ── Scene file save ─────────────────────────────────────────────── */

bool jce_state_save_scene_file(const char *scene_path)
{
    return jce_state_save_scene_file_ex(scene_path, 0);
}

bool jce_state_save_scene_file_ex(const char *scene_path, uint32_t flags)
{
    if (!scene_path || scene_path[0] == '\0')
        return false;

    /* SAVE SAFETY, and the biggest one: NEVER WRITE THE PLAY-MODE SCENE.
     *
     * During Play, s.scene IS the live simulated scene -- physics-settled
     * transforms, entities jce.spawn created, every value a script mutated.
     * Saving it overwrites the authored level with a frozen frame of a
     * playtest.  Stop then restores the authored scene into memory with
     * scene_modified CLEARED (history_restore_snapshot runs under a
     * HistorySuspendScope), so no "unsaved changes" prompt ever fires and the
     * good version is gone with no warning at all.
     *
     * Ctrl+S is muscle memory, and its handler only bails when the Game View
     * has captured the mouse -- so it fires from the Scene View, while paused,
     * or in any game that does not capture.  With auto_repack_on_save on, it
     * also rebuilt the shipped PAK from that state.
     *
     * The editor already knew: the AUTOSAVE timer is play-gated
     * (jce_editor.cpp:690, "don't bake play-time mutations into the file").
     * The manual save it was protecting against never was.  Guarded here, at
     * the single choke point, so Ctrl+S, the File menu and Save As are all
     * covered rather than three call sites that can drift apart -- the same
     * reason the two guards below live here.
     *
     * Refusing is the safe direction and matches Unity: there is no version of
     * "save the pre-play snapshot instead" that is not a surprise. */
    if (jce_state_get_play_state() != JCE_PLAY_STOPPED) {
        jce_editor_console_log_level(JCE_CONSOLE_WARNING,
            "Scene NOT saved: Play is running, and saving now would write the "
            "simulated scene over '%s'. Press Stop first.", scene_path);
        jce_toast_warn("%s", jce_editor_i18n_or("toast.saveBlockedByPlay",
                                                "Stop Play before saving"));
        return false;
    }

    /* The Sequencer panel's live preview writes evaluated track values
     * straight into scene components; restore the authored originals
     * before serializing so previewed values never reach disk. */
    jce_panel_sequencer_preview_flush();

    /* SAVE SAFETY: the world-streaming preview spawns chunk entities
     * directly into the live scene.  Destroy the streamer (which removes
     * every streamed entity) BEFORE serializing so streamed chunk content
     * never bakes into the main scene file; rebuild right after. */
    jce_editor_scene_render_streaming_teardown();

    /* Convert all path fields to scene-relative before writing. */
    normalize_all_scene_paths_to_relative(scene_path);

    const bool save_ok = jce_scene_serial_save_file(s.scene, scene_path);
    jce_editor_scene_render_streaming_rebuild();
    if (!save_ok) {
        LOG_WARN(LOG_TAG, "scene save failed: %s", scene_path);
        return false;
    }

    /* Autosave (JCE_SAVE_AUTOSAVE): skip the synchronous full-scene
     * round-trip re-load — it is a purely diagnostic load-after-save (the
     * return value is discarded) that roughly doubles the save hitch on a
     * big scene, and the periodic timer save does not need it.  Explicit
     * manual saves keep the full validation. */
    if (!(flags & JCE_SAVE_AUTOSAVE))
        validate_scene_round_trip(scene_path);
    validate_mesh_assets(scene_path);

    update_scene_dir_from_path(scene_path);
    set_current_scene_path_internal(scene_path);
    s.scene_modified = false;
    /* The editor just wrote this file; adopting its mtime here is what
     * stops the watcher reloading the editor's own save. */
    jce_editor_scene_file_watch_restamp();

    /* Persist as the most-recently used scene so the next editor launch
     * can re-open it automatically. */
    JceEditorConfig _ecfg;
    bool _ecfg_loaded = jce_editor_config_load(&_ecfg);
    if (_ecfg_loaded) {
        snprintf(_ecfg.last_scene_path, sizeof(_ecfg.last_scene_path),
                 "%s", scene_path);
        jce_editor_config_add_recent_scene(&_ecfg, scene_path);
        jce_editor_config_save(&_ecfg);
    }
    mirror_last_scene_to_project(scene_path);
    LOG_INFO(LOG_TAG, "scene saved to %s (%d entities)",
             scene_path, (int)g_entity_order.size());

    /* Auto-rebuild the game PAK so external ck.exe picks up the change
     * without a manual `cmake --build … --target PackGameAssets`.
     * Gated behind a Preferences toggle (default off) since the compile
     * can be slow on low-end machines.  CMake's mtime tracking makes the
     * cost near-zero when no inputs actually changed. */
    if (!(flags & JCE_SAVE_AUTOSAVE) &&
        _ecfg_loaded && _ecfg.auto_repack_on_save &&
        _ecfg.build_preset[0] != '\0') {
        if (jce_build_manager_repack_game_assets(_ecfg.build_preset)) {
            jce_toast_info("%s", jce_editor_i18n("save.autoRepack.started"));
        } else {
            jce_toast_warn("%s", jce_editor_i18n("save.autoRepack.skipped"));
        }
    }
    return true;
}

/* ── Scene path accessor ─────────────────────────────────────────── */

const char *jce_state_get_current_scene_path(void)
{
    return s.current_scene_path;
}

/* ── Scene file load ─────────────────────────────────────────────── */

namespace {
void close_active_bundle_mount();
bool ends_with_ci_local(const char *path, const char *suffix);

bool is_bundle_scene_path(const char *path)
{
    return ends_with_ci_local(path, ".jbundle") ||
           ends_with_ci_local(path, ".jbundle.json");
}
}

bool jce_state_load_scene_file(const char *scene_path)
{
    if (!scene_path || scene_path[0] == '\0')
        return false;

    /* Restore any Sequencer live-preview values BEFORE the swap — after
     * it the cached entity ids would point into the new scene. */
    jce_panel_sequencer_preview_flush();

    /* Opening a scene during Play would swap the JceScene out from under a
     * running runtime — tear the runtime down first. */
    if (!stop_play_before_scene_swap()) return false;

    if (is_bundle_scene_path(scene_path))
        return jce_state_load_scene_from_jbundle(scene_path);

    uint64_t input_size = 0;
    void *input = jce_fs_host_read_all(scene_path, &input_size);
    if (!input) {
        LOG_WARN(LOG_TAG, "scene load failed (read): %s", scene_path);
        return false;
    }
    std::unique_ptr<void, decltype(&jce_fs_buffer_free)> input_owner(input, jce_fs_buffer_free);
    JceJson *document = jce_json_parse((const char *)input, (size_t)input_size);
    const bool admitted = scene_document_admitted(document, scene_path);
    jce_json_free(document);
    if (!admitted) return false;
    if (!prepare_scene_project_switch(scene_path)) return false;

    /* Admit host bytes and outgoing publication before retiring old content. */
    jce_editor_scene_render_streaming_teardown();
    close_active_bundle_mount();
    if (!follow_scene_project_root(scene_path)) return false;
    char parser_base[1024];
    jce_scene_serial_set_base_dir(jce_path_parent(parser_base, sizeof(parser_base), scene_path)
        ? parser_base : nullptr);
    jce_scene_serial_set_asset_vfs(nullptr);

    bool ok = false;
    {
        HistorySuspendScope suspend;

        clear_scene_entities();

        /* Scene-switch cache reset: the renderer/pick model caches and the
         * negative resolve-miss cache survive a scene swap and cache load
         * FAILURES, so a model that failed (or whose basename collided with a
         * missing asset) under the previous scene would never reload without an
         * editor restart.  Drop them so the new scene resolves + loads fresh —
         * this is what makes switching scenes behave like a fresh start. */
        jce_editor_scene_render_invalidate_model_caches();
        jce_editor_scene_asset_cache_clear_resolve_misses();

        ok = jce_scene_serial_load(s.scene, (const char *)input, (size_t)input_size);
        if (ok) {
            /* Deliberately NOT ensure_rendering_settings(): a LOADED scene
             * must render exactly what its file says.  Fabricating defaults
             * on open gave the editor an ambient the shipped exe cannot
             * obtain, which is a parity defect by construction.  New/demo
             * scenes still get defaults (jce_editor_state.cpp) -- those are
             * authored here and get saved.  The project texture state is the
             * other half of what ensure() used to do and is still wanted. */
            jce_editor_scene_apply_project_texture_state();
            rebuild_entity_order_from_ecs();
            set_current_scene_path_internal(scene_path);
            repair_scene_asset_paths();
            /* Persist as last-opened scene for next editor launch.  Skip the
             * write when nothing actually changed — on the startup
             * auto-restore the scene is already last_scene_path AND already
             * at the front of the recents, so re-serializing both config
             * files would be a pure redundant disk hit on the
             * time-to-first-frame path. */
            {
                JceEditorConfig _ecfg;
                if (jce_editor_config_load(&_ecfg)) {
                    const bool path_changed =
                        strcmp(_ecfg.last_scene_path, scene_path) != 0;
                    const bool was_front =
                        _ecfg.recent_scene_count > 0 &&
                        strcmp(_ecfg.recent_scene_paths[0], scene_path) == 0;
                    snprintf(_ecfg.last_scene_path,
                             sizeof(_ecfg.last_scene_path),
                             "%s", scene_path);
                    jce_editor_config_add_recent_scene(&_ecfg, scene_path);
                    if (path_changed || !was_front)
                        jce_editor_config_save(&_ecfg);
                }
            }
            mirror_last_scene_to_project(scene_path);
            LOG_INFO(LOG_TAG, "scene loaded from %s (%d entities)",
                     scene_path, (int)g_entity_order.size());
        } else {
            LOG_WARN(LOG_TAG, "scene load failed: %s", scene_path);
        }
    }
    if (ok) {
        jce_state_history_clear();
        s.scene_modified = false;
        jce_editor_scene_file_watch_restamp();
        s_history_edit_nesting = 0;
        s_history_outer_edit_pushed_snapshot = false;
        s_history_manual_batch_depth = 0;
        s_transaction.active = false;
        s_transaction.label[0] = '\0';
        s_transaction.before.scene_json.clear();
        s_transaction.before.scene_path.clear();

        /* Land the viewport camera where the user last left it in THIS
         * scene (no stored pose = keep the current framing). */
        jce_editor_scene_camera_restore_pose(scene_path);

        /* Show the streamed world in the editor scene view for streaming scenes
         * (auto-enables preview so the editor matches Play instead of looking
         * empty); user can toggle it off in the World Streaming panel. */
        jce_editor_scene_render_streaming_autostart();
    }
    jce_scene_serial_set_asset_vfs(nullptr);
    jce_scene_serial_set_base_dir(nullptr);
    return ok;
}

/* ── Frame-sliced (non-blocking) scene-file open ─────────────────────
 *
 * For very large scenes (street_demo: ~17.5k entities, 20 MB) the
 * synchronous open above creates every entity in one call and blocks the
 * editor's first frame.  This path parses the JSON up front (the smaller
 * half of the cost) then drives the engine's incremental loader
 * (jce_scene_load_stream_*) a chunk of entities per editor frame, keeping
 * the frame loop alive.  Editor interaction is gated by a modal overlay
 * (jce_editor_layout.cpp) until the load reaches DONE, so nothing ever
 * operates on a half-built scene.  The post-load finalize is the SAME set
 * of steps the synchronous path runs.
 *
 * Threshold: scenes with <= the cutoff load synchronously so the common
 * case (small scenes) stays instant with no overlay flicker. */
extern "C" {
#include <jce/resource/jce_scene_contract.h>
}

namespace {

constexpr int   kAsyncEntityThreshold = 2000;  /* below this: load sync   */
constexpr int   kEntitiesPerSlice     = 128;   /* batch between budget checks */

struct DeferredSceneLoad {
    bool                active     = false;
    JceJson            *root       = nullptr;  /* owned until finalize     */
    JceSceneLoadStream *stream     = nullptr;  /* engine stream handle     */
    int                 total      = 0;
    std::string         scene_path;
};
DeferredSceneLoad g_dsl;

/* Run the editor-side finalize steps that follow a successful engine load —
 * identical to the tail of jce_state_load_scene_file().  Called once the
 * incremental create pass + engine ref-fixups have completed. */
void finalize_deferred_scene_load()
{
    const std::string path = g_dsl.scene_path;

    {
        HistorySuspendScope suspend;

        /* No ensure_rendering_settings() -- see jce_state_load_scene_file(). */
        jce_editor_scene_apply_project_texture_state();
        rebuild_entity_order_from_ecs();
        set_current_scene_path_internal(path.c_str());
        repair_scene_asset_paths();

        /* Persist as last-opened scene for next editor launch (mirrors the
         * synchronous path; the redundant-write guard is kept). */
        {
            JceEditorConfig _ecfg;
            if (jce_editor_config_load(&_ecfg)) {
                const bool path_changed =
                    strcmp(_ecfg.last_scene_path, path.c_str()) != 0;
                const bool was_front =
                    _ecfg.recent_scene_count > 0 &&
                    strcmp(_ecfg.recent_scene_paths[0], path.c_str()) == 0;
                snprintf(_ecfg.last_scene_path,
                         sizeof(_ecfg.last_scene_path), "%s", path.c_str());
                jce_editor_config_add_recent_scene(&_ecfg, path.c_str());
                if (path_changed || !was_front)
                    jce_editor_config_save(&_ecfg);
            }
        }
        mirror_last_scene_to_project(path.c_str());
        LOG_INFO(LOG_TAG, "scene loaded from %s (%d entities)",
                 path.c_str(), (int)g_entity_order.size());
        /* Decode this scene's meshes on workers NOW, so the first frame claims
         * them instead of decoding 40 glTF files on the main thread with the
         * window frozen (measured: 3.35 s of the 4.2 s first frame).  This runs
         * on LOAD; the identical pass on save was validation only. */
        validate_mesh_assets(path.c_str());
    }

    jce_state_history_clear();
    s.scene_modified = false;
    jce_editor_scene_file_watch_restamp();
    s_history_edit_nesting = 0;
    s_history_outer_edit_pushed_snapshot = false;
    s_history_manual_batch_depth = 0;
    s_transaction.active = false;
    s_transaction.label[0] = '\0';
    s_transaction.before.scene_json.clear();
    s_transaction.before.scene_path.clear();

    /* Same per-scene camera restore as the synchronous path. */
    jce_editor_scene_camera_restore_pose(path.c_str());

    jce_editor_scene_render_streaming_autostart();
}

/* Tear down + reset the deferred-load record. */
void clear_deferred_scene_load()
{
    if (g_dsl.stream) {
        /* Should already be finalized by callers; guard against leaks if a
         * caller bails mid-stream. */
        (void)jce_scene_load_stream_finalize(g_dsl.stream);
        g_dsl.stream = nullptr;
    }
    if (g_dsl.root) {
        jce_json_free(g_dsl.root);
        g_dsl.root = nullptr;
    }
    g_dsl.active = false;
    g_dsl.total  = 0;
    g_dsl.scene_path.clear();
}

} /* anonymous namespace */

bool jce_state_load_scene_file_async(const char *scene_path)
{
    if (!scene_path || scene_path[0] == '\0')
        return false;

    if (!stop_play_before_scene_swap()) return false;

    /* Startup restoration uses the same isolated bundle loader as Open Bundle. */
    if (is_bundle_scene_path(scene_path))
        return jce_state_load_scene_from_jbundle(scene_path);

    /* If a previous async load is somehow still in flight, finish it
     * synchronously before swapping — never overlap two loads. */
    if (g_dsl.active) {
        if (g_dsl.stream) {
            jce_scene_load_stream_step(g_dsl.stream, /*all=*/0);
            jce_scene_load_stream_finalize(g_dsl.stream);
            g_dsl.stream = nullptr;
            finalize_deferred_scene_load();
        }
        clear_deferred_scene_load();
    }

    /* Same pre-swap teardown as the synchronous path. */
    jce_panel_sequencer_preview_flush();

    /* Parse the file (read + cJSON) before touching the live scene, so a
     * read/parse failure leaves the current scene intact. */
    JceJson *root = jce_json_parse_file(scene_path);
    if (!root) {
        LOG_WARN(LOG_TAG, "scene load failed (parse): %s", scene_path);
        return false;
    }
    std::unique_ptr<JceJson, decltype(&jce_json_free)> root_owner(root, jce_json_free);
    if (!scene_document_admitted(root, scene_path)) return false;
    if (!prepare_scene_project_switch(scene_path)) return false;
    jce_editor_scene_render_streaming_teardown();
    close_active_bundle_mount();
    if (!follow_scene_project_root(scene_path)) return false;

    /* Inform the engine parser of the scene's base directory so sibling
     * material backfill resolves (jce_scene_serial_load_file does this; we
     * bypass it, so set it ourselves). */
    {
        const char *sep = strrchr(scene_path, '/');
        const char *bs  = strrchr(scene_path, '\\');
        if (bs > sep) sep = bs;
        if (sep) {
            char dir[1024];
            size_t L = (size_t)(sep - scene_path);
            if (L >= sizeof(dir)) L = sizeof(dir) - 1;
            memcpy(dir, scene_path, L);
            dir[L] = '\0';
            jce_scene_serial_set_base_dir(dir);
        } else {
            jce_scene_serial_set_base_dir(nullptr);
        }
    }

    /* Parse and project admission succeeded — now drop the old scene. */
    {
        HistorySuspendScope suspend;
        clear_scene_entities();
    }

    /* Scene-switch cache reset (same rationale as the sync path): drop the
     * renderer/pick model caches + the negative resolve-miss cache so stale
     * failed-load flags from the previous scene cannot block the new scene's
     * models.  Without this, switching scenes with the editor open left models
     * failing to load until a restart. */
    jce_editor_scene_render_invalidate_model_caches();
    jce_editor_scene_asset_cache_clear_resolve_misses();

    /* Begin the incremental load on the now-empty scene. */
    int total = 0;
    JceSceneLoadStream *stream =
        jce_scene_load_stream_begin(s.scene, root, &total);
    if (!stream) {
        /* Empty/invalid entity array, or OOM.  Treat like an empty scene:
         * finalize editor state against whatever exists (nothing) so the
         * editor is in a clean, consistent state rather than half-torn. */
        g_dsl.scene_path = scene_path;
        finalize_deferred_scene_load();
        clear_deferred_scene_load();
        LOG_WARN(LOG_TAG, "scene load: no entity data in %s", scene_path);
        return true;
    }

    /* Small scenes: finish in one shot (identical timing to the sync path)
     * so we never show a loading overlay for trivial loads. */
    if (total <= kAsyncEntityThreshold) {
        jce_scene_load_stream_step(stream, /*all=*/0);
        jce_scene_load_stream_finalize(stream);
        g_dsl.scene_path = scene_path;
        finalize_deferred_scene_load();
        clear_deferred_scene_load();
        return true;
    }

    /* Large scene: defer the create across frames. */
    g_dsl.active     = true;
    g_dsl.root       = root_owner.release(); /* keep alive until finalize */
    g_dsl.stream     = stream;
    g_dsl.total      = total;
    g_dsl.scene_path = scene_path;
    LOG_INFO(LOG_TAG, "scene open (deferred): %s — %d entities, time-sliced",
             scene_path, total);
    return true;
}

void jce_state_scene_load_poll(void)
{
    if (!g_dsl.active || !g_dsl.stream)
        return;

    /* Time-sliced entity creation.  We step small batches until a per-frame
     * wall-clock budget is spent rather than a fixed entity count: the first
     * batches pay the cold-cache cost (first read+parse of each unique mesh /
     * .mat.json), which a pure count budget cannot bound — a single 1500-entity
     * slice that happens to touch every unique material stalled the frame it
     * landed on.  A time budget caps any single frame's load cost and spreads
     * the rest across the next few frames, while the "Loading scene…" overlay
     * stays responsive.  Mirrors jce_world_streamer_update()'s apply budget and
     * honours the engine async doctrine (frame-slice; never block the main loop
     * on variable-latency disk work). */
    const uint64_t freq      = jce_time_perf_freq();
    const uint64_t t0        = jce_time_perf_counter();
    const double   budget_ms = 4.0;
    for (;;) {
        jce_scene_load_stream_step(g_dsl.stream, kEntitiesPerSlice);
        if (jce_scene_load_stream_done(g_dsl.stream))
            break;
        const double elapsed_ms =
            freq ? (double)(jce_time_perf_counter() - t0) / (double)freq * 1000.0
                 : budget_ms;
        if (elapsed_ms >= budget_ms)
            break;   /* resume next frame */
    }

    if (jce_scene_load_stream_done(g_dsl.stream)) {
        jce_scene_load_stream_finalize(g_dsl.stream);
        g_dsl.stream = nullptr;
        finalize_deferred_scene_load();
        clear_deferred_scene_load();
    }
}

bool jce_state_is_scene_loading(void)
{
    return g_dsl.active;
}

float jce_state_scene_load_progress(void)
{
    if (!g_dsl.active || g_dsl.total <= 0)
        return 0.0f;
    int processed = jce_scene_load_stream_processed(g_dsl.stream);
    float p = (float)processed / (float)g_dsl.total;
    if (p < 0.0f) p = 0.0f;
    if (p > 1.0f) p = 1.0f;
    return p;
}

extern "C" {
#include <jce/resource/jce_bundle_loader.h>
}

/* ── Scene from bundle (read-only) ───────────────────────────────────
 *
 * We keep at most one bundle mounted at a time for scene-preview.
 * Opening another bundle (or a plain .scene.json) closes the previous
 * handle so the VFS doesn't accumulate stale mounts.
 */

namespace {
struct BundleMount {
    JceEditorBundlePipeline pipeline;
    JceFileSystem    *fs   = nullptr;   /* private fs for this mount   */
    JceBundleFile    *bf   = nullptr;   /* single-file mode handle     */
    JceBundleCatalog *cat  = nullptr;   /* catalog mode handle         */
    std::string       active_bundle_id; /* mounted via cat (for unmount)*/
};
BundleMount g_bm;

bool ends_with_ci_local(const char *path, const char *suffix)
{
    if (!path || !suffix) return false;
    size_t n = std::strlen(path);
    size_t m = std::strlen(suffix);
    if (n < m) return false;
    const char *tail = path + n - m;
    for (size_t i = 0; i < m; ++i) {
        char a = tail[i];
        char b = suffix[i];
        if (a >= 'A' && a <= 'Z') a = (char)(a - 'A' + 'a');
        if (b >= 'A' && b <= 'Z') b = (char)(b - 'A' + 'a');
        if (a != b) return false;
    }
    return true;
}

bool bundle_path_from_sidecar(const char *sidecar, char *out, size_t outsz)
{
    if (!ends_with_ci_local(sidecar, ".jbundle.json") ||
        !out || outsz == 0) {
        return false;
    }
    size_t n = std::strlen(sidecar);
    size_t keep = n - std::strlen(".json");
    if (keep >= outsz)
        return false;
    std::memcpy(out, sidecar, keep);
    out[keep] = '\0';
    return true;
}

void close_active_bundle_mount()
{
    const bool had_bundle = g_bm.fs != nullptr || g_bm.cat != nullptr ||
                            g_bm.bf != nullptr;

    /* Rml teardown may still read this fixed content source. This also retires
     * an Edit preview without a Play runtime, before clearing active identity. */
    jce_editor_game_render_release_document_context();

    /* Clear global asset-loader fallback first so any in-flight read
     * doesn't hit a torn-down fs. */
    if (jce_fs_get_active() == g_bm.fs) jce_fs_set_active(nullptr);

    if (g_bm.cat) {
        if (!g_bm.active_bundle_id.empty())
            jce_bundle_unmount(g_bm.cat, g_bm.active_bundle_id.c_str());
        jce_bundle_catalog_close(g_bm.cat);
        g_bm.cat = nullptr;
    }
    if (g_bm.bf) {
        jce_bundle_file_close(g_bm.bf);
        g_bm.bf = nullptr;
    }
    if (g_bm.fs) {
        jce_fs_destroy(g_bm.fs);
        g_bm.fs = nullptr;
    }
    g_bm.active_bundle_id.clear();
    jce_editor_bundle_pipeline_close(&g_bm.pipeline);

    if (had_bundle)
        jce_editor_scene_render_refresh_content_context();
}

bool apply_scene_bytes(const char *display_path,
                       const char *bytes, size_t size)
{
    /* Loading a scene (bundle / memory) during Play would swap the
     * JceScene out from under a running runtime — stop it first. */
    if (!stop_play_before_scene_swap()) return false;

    /* Streamer holds entity handles into the old scene — destroy first. */
    jce_editor_scene_render_streaming_teardown();

    bool ok = false;
    {
        HistorySuspendScope suspend;
        clear_scene_entities();
        ok = jce_scene_serial_load(s.scene, bytes, size);
        if (ok) {
            /* No ensure_rendering_settings() -- see jce_state_load_scene_file(). */
            jce_editor_scene_apply_project_texture_state();
            rebuild_entity_order_from_ecs();
            update_scene_dir_from_path(display_path);
            set_current_scene_path_internal(display_path);
            repair_scene_asset_paths();
            LOG_INFO(LOG_TAG, "scene loaded from %s (%d entities)",
                     display_path, (int)g_entity_order.size());
        } else {
            LOG_WARN(LOG_TAG, "scene load failed: %s", display_path);
        }
    }
    if (ok) {
        jce_state_history_clear();
        s.scene_modified = false;
        jce_editor_scene_file_watch_restamp();
        s_history_edit_nesting = 0;
        s_history_outer_edit_pushed_snapshot = false;
        s_history_manual_batch_depth = 0;
        s_transaction.active = false;
        s_transaction.label[0] = '\0';
        s_transaction.before.scene_json.clear();
        s_transaction.before.scene_path.clear();

        /* Show the streamed world in the editor scene view for streaming scenes
         * (auto-enables preview so the editor matches Play). */
        jce_editor_scene_render_streaming_autostart();
    }
    return ok;
}
} /* namespace */

bool jce_state_bundle_project_identity(JceProjectIdentityStatus *status,
                                       char *out, size_t capacity)
{
    const bool mounted = g_bm.fs != nullptr || g_bm.bf != nullptr || g_bm.cat != nullptr;
    if (out && capacity) out[0] = '\0';
    if (!status) return mounted;
    *status = JCE_PROJECT_IDENTITY_INVALID;
    if (!out || capacity < JCE_PROJECT_IDENTITY_CAPACITY) return mounted;
    if (!mounted) {
        *status = JCE_PROJECT_IDENTITY_ABSENT;
        return false;
    }
    if (g_bm.fs && g_bm.bf && !g_bm.cat)
        *status = jce_bundle_file_project_identity(g_bm.bf, out, capacity);
    else if (g_bm.fs && g_bm.cat && !g_bm.bf && !g_bm.active_bundle_id.empty())
        *status = jce_bundle_catalog_project_identity(g_bm.cat,
            g_bm.active_bundle_id.c_str(), out, capacity);
    return true;
}

JcePakArchive *jce_state_standalone_bundle_pak(void)
{
    if (!g_bm.bf || g_bm.cat || !g_bm.fs || jce_fs_get_active() != g_bm.fs ||
        jce_fs_get_active_policy() != JCE_FS_ACTIVE_ISOLATED) return nullptr;
    return jce_bundle_file_pak(g_bm.bf);
}

bool jce_state_close_bundle_preview(void)
{
    /* A project switch may have no following scene load. Retire borrowers here,
     * while the outgoing root and Bundle still own their modules/resources. */
    if (!stop_play_before_scene_swap()) return false;
    jce_editor_scene_render_streaming_teardown();
    close_active_bundle_mount();
    return true;
}

bool jce_state_load_scene_from_jbundle(const char *jbundle_path)
{
    if (!jbundle_path || jbundle_path[0] == '\0') return false;

    char sibling_bundle[1024];
    if (bundle_path_from_sidecar(jbundle_path, sibling_bundle,
                                 sizeof(sibling_bundle))) {
        if (!jce_fs_host_exists_file(sibling_bundle)) {
            LOG_WARN(LOG_TAG, "bundle sidecar has no sibling .jbundle: %s",
                     jbundle_path);
            return false;
        }
        LOG_INFO(LOG_TAG, "bundle sidecar selected; opening %s",
                 sibling_bundle);
        jbundle_path = sibling_bundle;
    }

    /* A content archive's physical directory is not its authoring context.
     * Preserve a valid explicitly opened/restored project; only discover the
     * physical package owner when no valid context exists. */
    if (!stop_play_before_scene_swap()) return false;
    if (!prepare_scene_project_switch(jbundle_path, true)) return false;
    close_active_bundle_mount();
    /* Project adoption retires the active preview. Keep this Bundle private
     * until that transition has completed so it cannot retire the incoming
     * filesystem, its scene path or its prepared pipeline. */
    std::unique_ptr<JceFileSystem, decltype(&jce_fs_destroy)> fs(
        jce_fs_create(), jce_fs_destroy);
    if (!fs) return false;

    std::unique_ptr<JceBundleFile, decltype(&jce_bundle_file_close)> bundle(
        jce_bundle_file_open(fs.get(), jbundle_path, nullptr), jce_bundle_file_close);
    if (!bundle) {
        LOG_WARN(LOG_TAG, "open bundle failed: %s", jbundle_path);
        return false;
    }
    JceEditorBundlePipeline pipeline{};
    if (!jce_editor_bundle_pipeline_prepare(&pipeline, fs.get())) return false;
    const char *scene_vpath = jce_bundle_file_scene_path(bundle.get());
    if (!scene_vpath || scene_vpath[0] == '\0') {
        LOG_WARN(LOG_TAG, "bundle has no scene path: %s", jbundle_path);
        return false;
    }

    uint64_t size = 0;
    std::unique_ptr<void, decltype(&jce_fs_buffer_free)> bytes(
        jce_fs_read_all(fs.get(), scene_vpath, &size), jce_fs_buffer_free);
    if (!bytes) {
        LOG_WARN(LOG_TAG, "cannot read scene '%s' from bundle %s",
                 scene_vpath, jbundle_path);
        return false;
    }
    std::unique_ptr<JceJson, decltype(&jce_json_free)> document(
        jce_json_parse(static_cast<const char *>(bytes.get()), (size_t)size), jce_json_free);
    if (!scene_document_admitted(document.get(), jbundle_path)) return false;
    document.reset();
    if (!follow_scene_project_root(jbundle_path, true)) return false;

    char display[1024];
    snprintf(display, sizeof(display), "bundle://%s!%s",
             jbundle_path, scene_vpath);
    g_bm.pipeline = pipeline;
    g_bm.fs = fs.release();
    g_bm.bf = bundle.release();
    jce_fs_set_active_policy(g_bm.fs, JCE_FS_ACTIVE_ISOLATED);
    if (!jce_editor_bundle_pipeline_apply(&g_bm.pipeline)) {
        close_active_bundle_mount();
        return false;
    }
    jce_editor_scene_render_refresh_content_context();
    const bool ok = apply_scene_bytes(display, static_cast<const char *>(bytes.get()),
                                      (size_t)size);
    if (!ok) close_active_bundle_mount();
    return ok;
}

bool jce_state_load_scene_from_catalog(const char *catalog_path,
                                       const char *bundle_id_or_scene)
{
    if (!catalog_path || catalog_path[0] == '\0') return false;

    char sibling_bundle[1024];
    if (bundle_path_from_sidecar(catalog_path, sibling_bundle,
                                 sizeof(sibling_bundle)))
        return jce_state_load_scene_from_jbundle(sibling_bundle);

    if (!stop_play_before_scene_swap()) return false;
    close_active_bundle_mount();
    g_bm.fs = jce_fs_create();
    if (!g_bm.fs) return false;

    g_bm.cat = jce_bundle_catalog_open(g_bm.fs, catalog_path);
    if (!g_bm.cat) {
        LOG_WARN(LOG_TAG, "open catalog failed: %s", catalog_path);
        close_active_bundle_mount();
        return false;
    }
    /* Resolve which bundle to mount. */
    const char *bundle_id = nullptr;
    if (bundle_id_or_scene && bundle_id_or_scene[0] != '\0') {
        /* Either a scene vpath (mount via scene_path lookup) or a
         * literal bundle id. */
        bundle_id = jce_bundle_mount_for_scene(g_bm.cat, bundle_id_or_scene);
        if (!bundle_id) {
            /* Treat as bundle id directly. */
            if (jce_bundle_mount(g_bm.cat, bundle_id_or_scene))
                bundle_id = bundle_id_or_scene;
        }
    } else {
        /* Pick the first scene-bundle. */
        uint32_t n = jce_bundle_catalog_count(g_bm.cat);
        for (uint32_t i = 0; i < n; ++i) {
            const char *id   = jce_bundle_catalog_id_at(g_bm.cat, i);
            const char *kind = id ? jce_bundle_catalog_kind(g_bm.cat, id) : nullptr;
            if (kind && strcmp(kind, "scene") == 0) {
                if (jce_bundle_mount(g_bm.cat, id)) { bundle_id = id; break; }
            }
        }
    }
    if (!bundle_id) {
        LOG_WARN(LOG_TAG, "catalog has no mountable scene bundle");
        close_active_bundle_mount();
        return false;
    }
    g_bm.active_bundle_id = bundle_id;
    if (!jce_editor_bundle_pipeline_prepare(&g_bm.pipeline, g_bm.fs)) {
        close_active_bundle_mount();
        return false;
    }

    const char *scene_vpath = jce_bundle_catalog_scene_path(g_bm.cat, bundle_id);
    if (!scene_vpath || scene_vpath[0] == '\0') {
        LOG_WARN(LOG_TAG, "bundle '%s' has no scene_path in catalog", bundle_id);
        close_active_bundle_mount();
        return false;
    }
    uint64_t  sz  = 0;
    void     *raw = jce_fs_read_all(g_bm.fs, scene_vpath, &sz);
    if (!raw) {
        LOG_WARN(LOG_TAG, "cannot read scene '%s' from catalog bundle %s",
                 scene_vpath, bundle_id);
        close_active_bundle_mount();
        return false;
    }
    char display[1024];
    snprintf(display, sizeof(display), "catalog://%s#%s",
             catalog_path, bundle_id);
    jce_fs_set_active_policy(g_bm.fs, JCE_FS_ACTIVE_ISOLATED);
    if (!jce_editor_bundle_pipeline_apply(&g_bm.pipeline)) {
        jce_fs_buffer_free(raw);
        close_active_bundle_mount();
        return false;
    }
    jce_editor_scene_render_refresh_content_context();
    bool ok = apply_scene_bytes(display, (const char *)raw, (size_t)sz);
    jce_fs_buffer_free(raw);
    if (!ok) close_active_bundle_mount();
    return ok;
}
