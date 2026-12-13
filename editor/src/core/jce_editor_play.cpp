/*
 * jce_editor_play.cpp  Play mode simulation and entity clipboard.
 *
 * Manages play/pause/stop state transitions, physics world lifetime,
 * audio playback, ECS system ticking, snapshot save/restore around
 * play sessions, and copy/paste of entities.
 *
 * Reads everything directly from the engine ECS (JceScene) — no editor
 * mirror store.
 */

#include "jce_editor_state_internal.h"
#include "jce_editor_assert_bridge.h"
#include "jce_editor_operation_metrics.h"
#include "jce_editor_play_transaction.h"
#include "jce_editor_play_presentation.h"
#include "jce_editor_cadence.h"
#include "jce_editor_play_module.h"
#include "jce_editor_play_viewport.h"
#include "jce_editor_play_input_owner.h"
#include "jce_editor_gameplay_input.h"
#include "jce_editor_game_input_bridge.h"
#include "jce_editor_play_store_host.h"
#include "jce_editor_toast.h"
#include "jce_editor_i18n.h"
#include <jce/application/jce_runtime_host_policy.inc.h>
#include "jce_editor_effective_render_settings.h"
#include "jce_editor_project.h"
#include "scene/jce_editor_scene_render.h"
#include "scene/jce_editor_scene_asset_cache.h" /* resolve_mesh_path (collider) */
#include "ui/jce_editor_panels.h"
#include "ui/jce_editor_layout.h"

extern "C" {
#include <jce/middleware/audio/jce_audio.h>
#include <jce/middleware/physics/jce_physics.h>
#include <jce/middleware/physics/jce_physics_debug.h>
#include <jce/middleware/scene/jce_scene.h>
#include <jce/middleware/scene/jce_scene_components_json.h>
#include <jce/resource/jce_world_streamer.h>   /* editor-Play world streaming */
#include <jce/renderer/jce_scene_renderer.h>   /* set_anim_sm_active */
#include <jce/os/core/jce_json.h>
#include <jce/os/core/jce_filesystem.h>
#include <jce/os/core/jce_thread.h>            /* async chunk-load thread pool */
#include <jce/os/core/jce_alloc.h>
}

#include "core/jce_assetdb.h"
#include "core/jce_project_settings.h"
#include "core/jce_editor_config.h"   /* jce_editor_dotjce_path (~/.jce) */
#include "scene/jce_editor_game_render.h"  /* hand Play runtime to UI dispatch */
#include "core/jce_editor_native_preview.h" /* optional project pre-Runtime hooks */
#include "core/jce_editor_game_play_quality.h" /* shared Play quality */

#include <string>
#include <cstring>
#include <cstdlib>   /* getenv/atof for streaming bench toggles (M2) */
#include <limits>

/* ── Play mode: runtime-driven ───────────────────────────────────── */

#include <jce/application/jce_runtime_stats_host.h>
#include <jce/application/jce_host_store.h>
#include <jce/application/jce_engine.h>
#include <jce/renderer/jce_lighting_system.h>
#include <jce/renderer/jce_particles.h>
#include <jce/renderer/jce_camera.h>

/* Open-project root — owned by dialog_project.cpp (explicit-root pattern,
 * see jce_project_settings.cpp). */
extern char s_current_project_root[512];

static EditorHistorySnapshot s_play_snapshot;
static bool                  s_play_snapshot_valid = false;

/* Runtime/stats and temporary presentation changes share one Play owner. */
struct EditorPlayHost {
    JceRuntimeStatsHost runtime_stats;
    JceHostStore *store = nullptr;
    bool store_ready = false, stop_pending = false, stop_detached = false;
    bool stop_advancing = false, constructing = false, stop_requested = false;
    bool store_status_reported = false;
    JceHostStoreStatus store_status = JCE_HOST_STORE_OK;
    JceEditorPlayPresentationState presentation;
    JceEditorPlayModule module;
    JceRuntimeHostPolicy policy;
    JceEditorPlayViewport viewport;
    int requested_paused_fps = 0, requested_background_fps = 0;
    float render_dt = 0.0f;
    JceEditorGameplayReplayState replay_input;
};
static EditorPlayHost s_play_host = {};
/* A project script transport may need to be installed BEFORE runtime_create,
 * because runtime_create synchronously invokes Script.on_start(). Register
 * these optional callbacks at editor startup; activate only for the selected
 * module AND the matching current project. This is project-agnostic: no game
 * names, source paths or DLL loading policy in the editor host. */
struct JceEditorPreRuntimeHook {
    const char *target;
    const char *project_id;
    bool (*begin)(void);
    void (*end)(void);
};
static JceEditorPreRuntimeHook s_pre_runtime_hooks[16] = {};
static unsigned s_pre_runtime_hook_count = 0;
static int s_pre_runtime_active = -1;

extern "C" bool jce_editor_native_preview_register_bundle_pre_runtime(
    const char *target, const char *project_id, bool (*begin)(void), void (*end)(void))
{
    if (!target || !target[0] || !begin || !end ||
        s_pre_runtime_active >= 0 || s_pre_runtime_hook_count >= 16) return false;
    if (project_id) {
        const size_t size = std::strlen(project_id);
        if (jce_project_identity_compare(project_id, size, project_id, size) !=
            JCE_PROJECT_IDENTITY_VALID) return false;
    }
    for (unsigned i = 0; i < s_pre_runtime_hook_count; ++i) {
        const auto &hook = s_pre_runtime_hooks[i];
        if (std::strcmp(hook.target, target) == 0 ||
            (project_id && hook.project_id && std::strcmp(hook.project_id, project_id) == 0))
            return false;
    }
    s_pre_runtime_hooks[s_pre_runtime_hook_count++] = {target, project_id, begin, end};
    return true;
}

extern "C" bool jce_editor_native_preview_register_pre_runtime(
    const char *target, bool (*begin)(void), void (*end)(void))
{
    return jce_editor_native_preview_register_bundle_pre_runtime(target, nullptr, begin, end);
}

extern "C" JcePakArchive *jce_editor_native_preview_bundle_pak(void)
{
    return s_pre_runtime_active >= 0 ? jce_state_standalone_bundle_pak() : nullptr;
}

extern "C" bool jce_editor_native_preview_pre_runtime_active(const char *target)
{
    return target && s_pre_runtime_active >= 0 &&
        std::strcmp(s_pre_runtime_hooks[s_pre_runtime_active].target, target) == 0;
}

static int play_native_find_hook(const char *target, const char *bundle_id)
{
    const char *key = bundle_id ? bundle_id : target;
    if (!key) return -1;
    for (unsigned i = 0; i < s_pre_runtime_hook_count; ++i) {
        const auto &hook = s_pre_runtime_hooks[i];
        const char *registered = bundle_id ? hook.project_id : hook.target;
        if (registered && std::strcmp(registered, key) == 0) return static_cast<int>(i);
    }
    return -1;
}

static bool play_native_before_runtime_create(int hook_index)
{
    if (s_pre_runtime_active >= 0) return false; /* no nested Play leases */
    if (hook_index < 0) return true;
    const auto &hook = s_pre_runtime_hooks[hook_index];
    /* The active lease is visible while begin runs, allowing the module
     * to verify admission in its later init(). Failure always retires. */
    s_pre_runtime_active = hook_index;
    if (!hook.begin()) {
        s_pre_runtime_active = -1;
        hook.end();
        LOG_ERROR("editor.play", "project pre-Runtime hook refused: %s", hook.target);
        return false;
    }
    LOG_INFO("editor.play", "project pre-Runtime hook ready BEFORE script on_start: %s", hook.target);
    return true;
}

static void play_native_after_runtime(void)
{
    if (s_pre_runtime_active < 0) return;
    const int active = s_pre_runtime_active;
    s_pre_runtime_active = -1; /* clear first: idempotent, reentry-safe */
    s_pre_runtime_hooks[active].end();
}
static JceAudio   *s_play_audio   = NULL;   /* owned alongside the runtime */
static bool play_close_store(uint32_t timeout_ms);
static bool        s_play_resync_clock = false;
static float       s_play_resync_dt = 1.0f / 60.0f;

/* World streaming for editor Play.  The runtime itself never ticks a streamer
 * (engine gap — jce_runtime_step has no streaming), so the Play harness owns
 * one for the session, mirroring jce_default_init_world_streaming in the
 * shipped game: built from the scene's authored streaming block, driven by the
 * live player position, torn down on Stop.  Inert unless the scene has a
 * streaming block with enabled + chunks, so non-streaming scenes are
 * byte-identical to before. */
static JceWorldStreamer *s_play_streamer        = NULL;
static JceFileSystem    *s_play_stream_fs       = NULL;
static jce_vec3          s_play_stream_pos       = { 0.0f, 0.0f, 0.0f };
static bool              s_play_stream_pos_valid = false;

/* Editor-only audio resolver: probe a few host-FS roots (VFS bundle path,
 * project root, scene-dir, and a few parents) before giving up.  Matches
 * the legacy editor Play behaviour so showcase scenes that put music
 * next to assets/ still load when opened outside a project context.    */
extern "C" {
#include <jce/os/core/jce_filesystem.h>
}

/* Resolve a scene-stored (project-relative) model/collider path to a readable
 * host path — the SAME resolution the scene renderer uses for the visual mesh
 * (ed_load_model_cb -> jce_editor_scene_asset_cache_resolve_mesh_path), so a
 * model-based collider (Compound / Mesh) resolves to the exact file its mesh
 * renders from.  Without this the runtime read the raw relative path against
 * the process CWD (the editor never chdir's) and model colliders silently
 * failed to spawn while the mesh still rendered.  Falls back to the generic
 * asset-path resolver. */
static bool editor_play_resolve_path(void * /*ud*/, const char *in,
                                     char *out, int out_size)
{
    if (!in || !in[0] || !out || out_size <= 0) return false;
    JceFileSystem *active_fs = jce_fs_get_active();
    if (active_fs &&
        jce_fs_get_active_policy() == JCE_FS_ACTIVE_ISOLATED) {
        if (!jce_fs_exists(active_fs, in)) return false;
        snprintf(out, (size_t)out_size, "%s", in);
        return true;
    }
    if (jce_editor_scene_asset_cache_resolve_mesh_path(in, out, out_size))
        return true;
    return jce_editor_resolve_asset_path(in, out, out_size);
}

static uint32_t editor_play_audio_load(void * /*ud*/, JceAudio *audio,
                                       const char *clip_path)
{
    if (!audio || !clip_path || !clip_path[0]) return JCE_SOUND_INVALID;

    JceFileSystem *active_fs = jce_fs_get_active();
    if (active_fs) {
        uint64_t size = 0;
        void *data = jce_fs_read_all(active_fs, clip_path, &size);
        if (data && size > 0 &&
            size <= (uint64_t)std::numeric_limits<uint32_t>::max()) {
            JceSound sound = jce_audio_load_memory(
                audio, data, (uint32_t)size, clip_path);
            jce_fs_buffer_free(data);
            return sound;
        }
        if (data) jce_fs_buffer_free(data);

        if (jce_fs_get_active_policy() == JCE_FS_ACTIVE_ISOLATED) {
            LOG_WARN(LOG_TAG,
                "bundle preview missing audio dependency '%s'", clip_path);
            return JCE_SOUND_INVALID;
        }
    }

    char candidates[8][1024];
    int  cand_n = 0;

    /* Direct host path first; an active overlay VFS was already attempted. */
    snprintf(candidates[cand_n++], sizeof(candidates[0]), "%s", clip_path);

    const char *project_root = jce_assetdb_get_root();
    if (project_root && project_root[0] && cand_n < 8) {
        snprintf(candidates[cand_n++], sizeof(candidates[0]), "%s/%s",
                 project_root, clip_path);
    }

    char scene_dir[512] = {0};
    const char *scene_path = jce_state_get_current_scene_path();
    if (scene_path && scene_path[0]) {
        snprintf(scene_dir, sizeof(scene_dir), "%s", scene_path);
        jce_editor_path_trim_to_parent(scene_dir);
        if (scene_dir[0] && cand_n < 8) {
            snprintf(candidates[cand_n++], sizeof(candidates[0]), "%s/%s",
                     scene_dir, clip_path);
        }
        char up[512];
        snprintf(up, sizeof(up), "%s", scene_dir);
        for (int level = 0; level < 5 && cand_n < 8; ++level) {
            jce_editor_path_trim_to_parent(up);
            if (!up[0]) break;
            snprintf(candidates[cand_n++], sizeof(candidates[0]), "%s/%s",
                     up, clip_path);
        }
    }

    void    *data  = NULL;
    uint64_t fsize = 0;
    for (int i = 0; i < cand_n; ++i) {
        data = jce_fs_host_read_all(candidates[i], &fsize);
        if (data && fsize > 0) break;
        if (data) { jce_fs_buffer_free(data); data = NULL; fsize = 0; }
    }
    if (!data || fsize == 0) {
        LOG_WARN(LOG_TAG, "play audio: could not read '%s' (tried %d roots)",
                 clip_path, cand_n);
        if (data) jce_fs_buffer_free(data);
        return JCE_SOUND_INVALID;
    }

    if (fsize > (uint64_t)std::numeric_limits<uint32_t>::max()) {
        LOG_WARN(LOG_TAG, "play audio: file too large '%s'", clip_path);
        jce_fs_buffer_free(data);
        return JCE_SOUND_INVALID;
    }

    JceSound snd = jce_audio_load_memory(audio, data, (uint32_t)fsize, clip_path);
    jce_fs_buffer_free(data);
    return snd;
}

/* ── Contact statistics (Physics Debugger) ───────────────────────── */

static int s_active_contacts = 0;

static void editor_contact_cb(const JceContactEvent *ev, void * /*ud*/)
{
    if (!ev) return;
    if (ev->type == JCE_CONTACT_BEGIN)      ++s_active_contacts;
    else if (ev->type == JCE_CONTACT_END && s_active_contacts > 0)
        --s_active_contacts;
}

int jce_editor_play_get_active_contacts(void) { return s_active_contacts; }

/* Renderer anim-event hook → runtime script dispatch (P1 anim-events), the
 * editor Play twin of the shipped default_main wiring.  The editor's scene
 * renderer (jce_editor_get_scene_renderer) advances the per-clip animation
 * event tracks each frame; while Play is active we point its hook here so each
 * fired event reaches the firing entity's on_anim_event script handler through
 * the play runtime.  `user` is the JceRuntime*. */
static void editor_anim_event_cb(uint64_t entity, const JceAnimEvent *ev,
                                 void *user)
{
    jce_runtime_dispatch_anim_event((JceRuntime *)user, entity, ev);
}

/* Renderer anim-state hook → runtime script dispatch (state-enter/exit), the
 * editor Play twin of the shipped default_main wiring.  While Play is active we
 * point the renderer's anim-state hook here so each SM active-state change
 * reaches the entity's on_state_exit / on_state_enter handlers through the play
 * runtime.  `user` is the JceRuntime*. */
static void editor_anim_state_cb(uint64_t entity, const char *from_state,
                                 const char *to_state, void *user)
{
    jce_runtime_dispatch_anim_state((JceRuntime *)user, entity,
                                    from_state, to_state);
}

/* Foot IK: renderer ground-query hook -> play runtime physics raycast, so
 * FootIk components adapt feet to terrain in editor Play (cleared on Stop). */
static bool editor_ground_query_cb(uint64_t entity, const float origin[3],
                                   const float dir[3], float max_dist,
                                   float *out_hit_y, float out_normal[3],
                                   void *user)
{
    (void)entity;
    return jce_runtime_ground_raycast((JceRuntime *)user, origin, dir, max_dist,
                                      out_hit_y, out_normal);
}

/* ── Play mode API ───────────────────────────────────────────────── */

/* World-streamer entity callbacks for editor Play (streaming M3).  A streamed
 * chunk's entities must (a) appear in the editor hierarchy/selection mirror AND
 * (b) be wired into the live Play runtime so a script / trigger / NPC authored
 * in the cell actually runs (on_start / on_update, trigger observer, body) — the
 * plain attach helper only does (a).  These combined callbacks run BOTH; `user`
 * is the Play runtime.  Spawn: wire runtime gameplay first, then mirror.  Despawn
 * (fired BEFORE the streamer destroys the entities): release runtime gameplay
 * first (so no body/script/trigger dangles), then mirror-remove. */
static void play_streamer_spawn_cb(const uint64_t *ids, uint32_t count, void *user)
{
    JceRuntime *rt = (JceRuntime *)user;
    if (rt) jce_runtime_spawn_gameplay_for_ids(rt, ids, count);
    jce_state_streamer_mirror_spawn(ids, count);
}

static void play_streamer_despawn_cb(const uint64_t *ids, uint32_t count, void *user)
{
    JceRuntime *rt = (JceRuntime *)user;
    if (rt) jce_runtime_despawn_gameplay_for_ids(rt, ids, count);
    jce_state_streamer_mirror_despawn(ids, count);
}

/* ── World streaming (editor Play) ───────────────────────────────────
 * Mirrors jce_default_init_world_streaming (jce_default_main.inc.h) so the
 * editor Play button streams chunks exactly like the shipped game. */
static void play_streaming_begin(void)
{
    s_play_streamer = NULL;
    s_play_stream_fs = NULL;
    s_play_stream_pos_valid = false;
    if (!s.scene) return;

    const JceSceneStreamingSettings *st = jce_scene_get_streaming_settings(s.scene);
    if (!st || !st->enabled || st->chunk_count == 0) return;

    /* Avoid a double streamer if the scene-view Preview toggle left one live. */
    jce_editor_scene_render_streaming_teardown();

    /* Mount the source ASSET ROOT so chunk fragment paths resolve project-
     * relative — SHARED with the scene-view preview streamer via
     * jce_editor_streaming_fs_base() so both viewports stream identical content
     * (no scene-view vs game-view divergence). */
    char base[1024] = { 0 };
    if (!jce_editor_streaming_fs_base(base, sizeof base)) {
        LOG_WARN(LOG_TAG, "world streaming: no asset root resolved — disabled");
        return;
    }

    JceFileSystem *fs = jce_fs_create();
    if (!fs) return;
    if (!jce_fs_mount_dir(fs, "", base)) {
        jce_fs_destroy(fs);
        LOG_WARN(LOG_TAG, "world streaming: cannot mount asset root '%s' — disabled",
                 base);
        return;
    }

    JceWorldStreamConfig wsc = jce_world_stream_config_default();
    wsc.mode            = (st->mode == 1) ? JCE_STREAM_RECTANGULAR : JCE_STREAM_RADIAL;
    wsc.load_radius     = st->load_radius;
    wsc.unload_radius   = st->unload_radius;
    wsc.max_pending     = st->max_pending;
    wsc.budget_mb       = st->budget_mb;
    wsc.frame_budget_ms = st->frame_budget_ms;

    /* Streaming owns a bounded structured executor for blocking reads. Web
     * advances the same contract cooperatively from update(). */
    bool force_sync = false;
#if !JCE_PLATFORM_WEB
    /* Bench/diagnostic toggle (M2 A/B): JCE_STREAM_SYNC=1 forces the
     * cooperative chunk-load path so the async benefit can be measured,
     * and as a safety hatch if background loading ever misbehaves.
     * Mirrors JCE_DISABLE_WCACHE for the render-cache A/B. */
    const char *stream_sync = getenv("JCE_STREAM_SYNC");
    force_sync = (stream_sync && stream_sync[0] && stream_sync[0] != '0');
    if (force_sync)
        LOG_INFO(LOG_TAG,
                 "JCE_STREAM_SYNC=1: forcing cooperative chunk loads");
#else
    force_sync = true;
#endif
    wsc.single_thread = force_sync;

    s_play_streamer = jce_world_streamer_create(&wsc, s.scene, fs, NULL);
    if (!s_play_streamer) {
        jce_fs_destroy(fs);
        LOG_WARN(LOG_TAG, "play world streamer creation failed — streaming disabled");
        return;
    }
    s_play_stream_fs = fs;
    jce_world_streamer_register_from_scene_settings(s_play_streamer, st);
    /* Mirror Play-streamed entities into the editor hierarchy/selection AND wire
     * them into the live Play runtime gameplay (streaming M3) — a script /
     * trigger / NPC authored in a streamed cell must actually run, not just
     * render.  These combined callbacks do both; the plain attach helper (used by
     * the scene-view preview, which has no runtime) does only the mirror. */
    jce_world_streamer_set_entity_callbacks(s_play_streamer,
                                            play_streamer_spawn_cb,
                                            play_streamer_despawn_cb,
                                            s_play_host.runtime_stats.runtime);
    /* Toggle the always-resident HLOD far-skyline proxies as chunks (un)load. */
    jce_state_attach_streamer_hlod(s_play_streamer);
    LOG_INFO(LOG_TAG,
             "editor Play world streaming active (%u chunks, r=%.0f/%.0f, root=%s)",
             jce_world_streamer_chunk_count(s_play_streamer),
             wsc.load_radius, wsc.unload_radius, base);
}

static void play_streaming_tick(void)
{
    if (!s_play_streamer || !s_play_host.runtime_stats.runtime) return;
    jce_vec3 pos;
    if (jce_runtime_get_player_position(s_play_host.runtime_stats.runtime, &pos)) {
        s_play_stream_pos = pos;
        s_play_stream_pos_valid = true;
    }
    /* KPI bench driver (M2 traversal): JCE_KPI_TRAVERSE=1 advances the streaming
     * center deterministically along +X so cells continuously load/unload while
     * the autoplay player stays stationary — the only way to exercise the
     * streamer's load/unload churn under the headless KPI harness. Overrides the
     * streamer center directly (the runtime player never moves under autoplay).
     *   JCE_KPI_TRAVERSE_STEP   world units advanced per tick (default 2.0)
     *   JCE_KPI_TRAVERSE_START  starting X (default 0.0; e.g. -2700 to sweep
     *                           from the world's -X edge through the populated band) */
    static int s_traverse = -1;
    if (s_traverse < 0) {
        const char *tv = getenv("JCE_KPI_TRAVERSE");
        s_traverse = (tv && tv[0] && tv[0] != '0') ? 1 : 0;
    }
    if (s_traverse) {
        static int s_trav_init = 0;
        static float s_trav_x = 0.0f;
        const char *step_env  = getenv("JCE_KPI_TRAVERSE_STEP");
        const char *start_env = getenv("JCE_KPI_TRAVERSE_START");
        const float step = (step_env && step_env[0]) ? (float)atof(step_env) : 2.0f;
        if (!s_trav_init) {
            s_trav_x = (start_env && start_env[0]) ? (float)atof(start_env) : 0.0f;
            s_trav_init = 1;
        }
        s_trav_x += step;             /* +X each tick → continuous load/unload churn */
        s_play_stream_pos.x = s_trav_x;
        s_play_stream_pos_valid = true;
    }
    /* Until a CharacterController exists, hold last-known (or origin) so the
     * inner ring around spawn still streams in on frame 0. */
    jce_world_streamer_update(s_play_streamer, s_play_stream_pos);
}

static void play_streaming_end(void)
{
    /* The streamer joins its private executor before returning, so the mounted
     * filesystem can be destroyed immediately afterwards. */
    if (s_play_streamer)   { jce_world_streamer_destroy(s_play_streamer); s_play_streamer = NULL; }
    if (s_play_stream_fs)  { jce_fs_destroy(s_play_stream_fs);            s_play_stream_fs = NULL; }
    s_play_stream_pos_valid = false;
    /* Re-show all HLOD proxies so the master skyline is whole again after Play. */
    jce_state_detach_streamer_hlod();
}

/* Copy one explicit content authority; the Runtime constructor freezes it. */
static JceProjectIdentityStatus play_read_identity(char *out, size_t capacity)
{
    if (out && capacity) out[0] = '\0';
    if (!out || capacity < JCE_PROJECT_IDENTITY_CAPACITY)
        return JCE_PROJECT_IDENTITY_INVALID;
    JceProjectIdentityStatus status = JCE_PROJECT_IDENTITY_ABSENT;
    if (jce_state_bundle_project_identity(&status, out, capacity)) return status;
    /* An isolated content owner without an admitted Bundle manager is not
     * permission to borrow an unrelated authoring project's identity. */
    if (jce_fs_get_active() && jce_fs_get_active_policy() == JCE_FS_ACTIVE_ISOLATED)
        return JCE_PROJECT_IDENTITY_INVALID;
    const JceProject *project = jce_editor_project_get();
    return project ? jce_project_read_identity(project, out, capacity)
                   : JCE_PROJECT_IDENTITY_ABSENT;
}

/* Apply the same authored composition the packager and viewport resolve,
 * including custom source/cooked roots and isolated Bundle Preview. */
static JceEditorCadenceRates play_apply_presentation_settings(void)
{
    JceRenderSettings settings = jce_render_settings_default();
    JceFileSystem *active_fs = jce_fs_get_active();
    const bool isolated = active_fs != nullptr &&
        jce_fs_get_active_policy() == JCE_FS_ACTIVE_ISOLATED;
    const JceProject *project = jce_editor_project_get();
    const bool resolved = jce_editor_effective_render_settings(
        isolated, project ? project->project_root : nullptr,
        &settings, nullptr,
        project ? project->source_assets : nullptr,
        project ? project->cooked_assets : nullptr,
        jce_editor_scene_content_root());
    /* A single Play-session quality snapshot, shared by presentation and the
     * Game View scene config. Never feed stale values on an unresolved root. */
    jce_editor_game_render_set_play_quality(resolved ? &settings : nullptr);
    JceEditorConfig config;
    (void)jce_editor_config_load(&config);
    const auto rates = jce_editor_cadence_rates(config);
    s_play_host.requested_paused_fps = rates.idle;
    s_play_host.requested_background_fps = rates.background;
    jce_editor_play_presentation_begin(s_play_host.presentation,
        jce_editor_get_renderer(), settings, rates.play, resolved);
    return rates;
}

void jce_editor_play_bind_services(const JceServices *services)
{
    s_play_host.module.services = services;
}
void jce_editor_play_host_tick(int paused_fps, int background_fps, int preview_fps)
{
    if (s.play_state == JCE_PLAY_STOPPED) return;
    s_play_host.requested_paused_fps = paused_fps;
    s_play_host.requested_background_fps = background_fps;
    if (jce_editor_play_presentation_preview_cap(s_play_host.presentation, preview_fps)) {
        const int target = s_play_host.presentation.running_target_fps;
        s_play_host.policy.running_fps = target;
        // A temporary cap owns the current target until focus/Pause releases it.
        if (!s_play_host.policy.temporary_fps && jce_engine_get_target_fps() != target)
            jce_engine_set_target_fps(target);
    }
    /* Recompute from project/preview and raw preferences, never a temporary target. */
    s_play_host.policy.paused_fps = jce_editor_play_preview_fps(
        s_play_host.presentation.running_target_fps, paused_fps);
    s_play_host.policy.background_fps = jce_editor_play_preview_fps(
        s_play_host.presentation.running_target_fps, background_fps);
    if (s.play_state == JCE_PLAY_PAUSED)
        s_play_host.policy.background_fps = jce_editor_play_preview_fps(
            s_play_host.policy.background_fps, s_play_host.policy.paused_fps);
    jce_runtime_host_policy_tick(&s_play_host.policy, s.play_state == JCE_PLAY_PAUSED);
}
float jce_editor_play_render_delta(void) { return s_play_host.render_dt; }
void jce_editor_play_draw_module(void)
{
    if (s.play_state == JCE_PLAY_PLAYING &&
        jce_runtime_host_policy_focus_step_allowed(&s_play_host.policy))
        jce_editor_play_module_draw(s_play_host.module, s.scene, s_play_host.render_dt);
}
const JceGameModule *jce_editor_play_get_module(void)
{
    return s_play_host.module.selected ? s_play_host.module.selected : jce_game_module_default();
}
void jce_editor_play_set_module(const JceGameModule *module)
{
    /* A frozen cleanup owner cannot admit a replacement module session. */
    if (s_play_host.stop_pending || s_play_host.constructing || s_play_host.stop_advancing) return;
    if (s_play_host.module.selected == module) return;
    if (s_pre_runtime_active >= 0) {
        LOG_WARN("editor.play", "%s", "project pre-Runtime module switch requires Stop and Play");
        return;
    }
    jce_editor_play_module_end(s_play_host.module);
    s_play_host.module.selected = module;
    if (s.play_state != JCE_PLAY_STOPPED &&
        !jce_editor_play_module_begin(s_play_host.module, s_play_host.module.services, s.scene)) {
        LOG_ERROR(LOG_TAG, "%s", "replacement Play module init failed; stopping session");
        jce_state_stop();
    }
}

static void play_begin_ready(void)
{
    JceEditorCpuScope play_scope("editor.play.begin");
    play_scope.result(JCE_TRACE_TASK_CANCELLED);
    if (s.play_state != JCE_PLAY_STOPPED || s_play_host.constructing || s_play_host.stop_advancing) return;
    if (s_play_snapshot_valid || s_play_host.stop_pending || s_play_host.store) {
        LOG_ERROR(LOG_TAG, "play refused while failed stop snapshot awaits retry");
        return;
    }
    play_scope.result(JCE_TRACE_TASK_FAILED);

    /* JCE_ENSURE reports once PER SITE for the life of the process.  Without
     * this an invariant that broke in the previous Play session would stay
     * silent in this one, which is the opposite of what the user wants after
     * changing something and pressing Play again. */
    jce_editor_assert_bridge_reset_ensures();

    {
        JceEditorOperationScope operation("ed_play_capture");
        if (!jce_editor_play_capture(s_play_snapshot_valid,
                [] { return history_capture_snapshot(&s_play_snapshot); },
                [] { s_play_snapshot = EditorHistorySnapshot(); })) {
            operation.result(JCE_TRACE_TASK_FAILED);
            LOG_ERROR(LOG_TAG, "play refused: failed to capture play-mode snapshot");
            return;
        }
    }

    s_play_audio = jce_audio_create();
    if (!s_play_audio)
        LOG_WARN(LOG_TAG, "failed to create audio engine for play mode");

    /* Project Settings → play session.  Pull the cached snapshot once and
     * govern this run with it (Time fixed timestep, Physics gravity, Audio
     * master mix).  RuntimeDesc has no audio field, so audio settings are
     * applied directly to the engine we just created — before the runtime
     * spawns its AudioSource voices below. */
    const JceProjectSettings *ps = jce_project_settings_current();

    if (s_play_audio && ps) {
        if (ps->audio.disable_audio) {
            jce_audio_set_master_volume(s_play_audio, 0.0f);
        } else {
            jce_audio_set_master_volume(s_play_audio, ps->audio.master_volume);
            jce_audio_set_doppler_factor(s_play_audio, ps->audio.doppler_factor);
        }
    }

    /* Bridge the project Layer Collision Matrix + layer names into the
     * engine's process-wide physics matrix.  jce_physics_body_set_layer
     * (applied per body at spawn inside jce_runtime_create below) reads
     * this engine matrix, so the push must happen first.  Same conversion
     * the cooked-build export uses — Play and ship cannot drift. */
    jce_project_settings_push_physics_layers(ps);

    JceRuntimeDesc rd;
    memset(&rd, 0, sizeof(rd));
    rd.scene          = s.scene;
    rd.pak            = NULL;                       /* editor uses host FS */
    rd.audio          = s_play_audio;
    rd.enable_physics = true;
    rd.audio_load_fn  = editor_play_audio_load;
    rd.resolve_path_fn = editor_play_resolve_path;
    rd.user_data      = NULL;
    /* Govern the sim with Project Settings (Time / Physics).  Leave 0 for
     * any field the project doesn't override — jce_runtime_create falls
     * back to its own defaults (1/60 timestep, -9.81 gravity). */
    if (ps) {
        rd.fixed_timestep = ps->time.fixed_timestep;
        /* Full gravity vector — the old rd.gravity_y silently dropped X/Z, so
         * a project with tilted / non-Y gravity ran straight-down in Play. */
        rd.gravity[0]     = ps->physics.gravity[0];
        rd.gravity[1]     = ps->physics.gravity[1];
        rd.gravity[2]     = ps->physics.gravity[2];
        /* Physics tuning + time clamp + manual-sim gate (Project Settings). */
        rd.solver_iterations    = ps->physics.default_solver_iterations;
        rd.sleep_threshold      = ps->physics.sleep_threshold;
        rd.disable_auto_physics = !ps->physics.auto_simulation;
        rd.max_frame_dt         = ps->time.max_allowed_timestep;
        /* 2D physics gets its OWN gravity (was reusing the 3D vector). */
        rd.gravity2d[0]         = ps->physics2d.gravity[0];
        rd.gravity2d[1]         = ps->physics2d.gravity[1];
    }
    /* Seed the runtime mixer from the same audio_mixer.json the Audio Mixer
     * panel writes (<root>/Settings/, project-scoped), so Music/SFX/Voice
     * slider edits drive Play-mode bus volumes.  Sessions that predate the
     * panel's one-time migration still read the legacy per-user ~/.jce copy.
     * Missing file => runtime falls back to default buses. */
    static char s_mixer_cfg[1024];
    s_mixer_cfg[0] = '\0';
    if (s_current_project_root[0])
        snprintf(s_mixer_cfg, sizeof(s_mixer_cfg),
                 "%s/Settings/audio_mixer.json", s_current_project_root);
    /* Only confirmed absence selects the legacy/default route. UNKNOWN keeps
     * the real read, including inaccessible authored files, observable. */
    if (s_mixer_cfg[0] &&
        jce_fs_probe_read(s_mixer_cfg) != JCE_FS_PRESENCE_ABSENT) {
        rd.mixer_config_path = s_mixer_cfg;
    } else {
        s_mixer_cfg[0] = '\0';
        if (jce_editor_dotjce_path("audio_mixer.json", s_mixer_cfg,
                                  sizeof(s_mixer_cfg)) && s_mixer_cfg[0] &&
            jce_fs_probe_read(s_mixer_cfg) != JCE_FS_PRESENCE_ABSENT)
            rd.mixer_config_path = s_mixer_cfg;
    }
    /* Navmesh: hand the runtime the .navmesh.bin baked by the NavMesh panel
     * as a sibling of the current scene (same basename, .navmesh.bin).  The
     * runtime loads it + stands up the nav-agent set; missing file disables
     * navigation. */
    static char s_navmesh_bin[1024];
    const char *play_scene_path = jce_state_get_current_scene_path();
    if (play_scene_path && play_scene_path[0]) {
        std::string np = play_scene_path;
        const char *sfxs[] = { ".scene.json", ".json" };
        for (const char *sfx : sfxs) {
            size_t sl = strlen(sfx);
            if (np.size() >= sl && np.compare(np.size() - sl, sl, sfx) == 0) {
                np.erase(np.size() - sl);
                break;
            }
        }
        np += ".navmesh.bin";
        if (jce_fs_host_exists_file(np.c_str())) {
            snprintf(s_navmesh_bin, sizeof(s_navmesh_bin), "%s", np.c_str());
            rd.navmesh_path = s_navmesh_bin;
        }
    }
    /* Save snapshots: write SavePoint checkpoints to "<project>/saves" — the
     * same directory the Save Browser panel scans.  Missing project => leave
     * empty (the runtime still registers the snapshot provider). */
    static char s_saves_dir[1024];
    const char *proj_root = jce_editor_assets_get_project();
    if (proj_root && proj_root[0]) {
        snprintf(s_saves_dir, sizeof(s_saves_dir), "%s/saves", proj_root);
        rd.saves_dir = s_saves_dir;
    }
    /* Share the admitted identity with Runtime. Package Play selects linked
     * code only by the active Bundle declaration, even with an open project. */
    char project_identity[JCE_PROJECT_IDENTITY_CAPACITY] = {0};
    const JceProjectIdentityStatus identity_status =
        play_read_identity(project_identity, sizeof project_identity);
    const bool isolated = jce_fs_get_active() &&
        jce_fs_get_active_policy() == JCE_FS_ACTIVE_ISOLATED;
    const JceProject *host_project = jce_editor_project_get();
    const char *module_name = !isolated && host_project ? host_project->name : nullptr;
    const char *target = module_name && host_project->target_name && host_project->target_name[0]
        ? host_project->target_name : module_name;
    const char *bundle_identity = isolated && identity_status == JCE_PROJECT_IDENTITY_VALID &&
        jce_state_standalone_bundle_pak() ? project_identity : nullptr;
    int native_hook = play_native_find_hook(target, bundle_identity);
    if (isolated && native_hook >= 0) module_name = s_pre_runtime_hooks[native_hook].target;
    const JceGameModule *linked = module_name ? jce_game_module_find(module_name) : nullptr;
#if defined(JCE_EDITOR_LINK_CINDERWATCH)
    if (module_name && std::strcmp(module_name, "Cinderwatch") == 0 && !linked) {
        LOG_ERROR(LOG_TAG, "%s", "PROJECT_HOST_UNAVAILABLE: native Cinderwatch module missing");
        return;
    }
#endif
    if (linked) s_play_host.module.selected = linked;
    else if (s_play_host.module.selected &&
             s_play_host.module.selected != jce_game_module_default())
        s_play_host.module.selected = nullptr;
    if (!linked || native_hook < 0 || std::strcmp(module_name, s_pre_runtime_hooks[native_hook].target) != 0)
        native_hook = -1;

    /* Capture succeeds before this point. Failed runtime construction below
     * restores presentation before attempting authored-scene rollback. */
    const auto cadence_rates = play_apply_presentation_settings();
    uint32_t viewport_w = 0, viewport_h = 0;
    jce_editor_game_render_resolve_extent(s_play_host.viewport.width,
        s_play_host.viewport.height, &viewport_w, &viewport_h);
    const JceRuntimeCreateOptions create_options = {(float)viewport_w, (float)viewport_h};
    const bool configured = jce_runtime_stats_host_attach_env(&s_play_host.runtime_stats);
    const bool capable = !s_play_host.runtime_stats.stats || jce_platform_stats_available(s_play_host.runtime_stats.stats);
    if (!configured || !capable)
        LOG_WARN(LOG_TAG, "runtime stats configuration unavailable");
    const bool created = jce_editor_play_create(s_play_snapshot_valid,
        [&] {
            JceEditorOperationScope operation("ed_play_create");
            operation.result(JCE_TRACE_TASK_FAILED);
            if (!jce_editor_game_render_begin_play_camera()) return false;
            if (!play_native_before_runtime_create(native_hook)) return false;
            s_play_host.store_ready = false;
            if (identity_status == JCE_PROJECT_IDENTITY_VALID && jce_engine_has_app_prepare_exit()) {
                JceHostStoreConfig config;
                jce_host_store_config_init(&config);
                config.project_id = project_identity;
                config.project_id_size = JCE_PROJECT_IDENTITY_HEX_BYTES;
                const JceHostStoreStatus opened = jce_host_store_open_owned(&config, &s_play_host.store);
                s_play_host.store_ready = opened == JCE_HOST_STORE_OK;
                if (!s_play_host.store_ready)
                    LOG_WARN(LOG_TAG, "Play persistence unavailable status=%d; session-only runtime", (int)opened);
            }
            s_play_host.constructing = true;
            s_play_host.runtime_stats.runtime = jce_runtime_create_with_store(
                &rd, configured && capable ? s_play_host.runtime_stats.stats : NULL,
                &create_options, sizeof create_options, identity_status,
                project_identity, identity_status == JCE_PROJECT_IDENTITY_VALID
                    ? JCE_PROJECT_IDENTITY_HEX_BYTES : 0u,
                s_play_host.store_ready ? s_play_host.store : nullptr);
            s_play_host.constructing = false;
            if (s_play_host.runtime_stats.runtime) operation.result(JCE_TRACE_TASK_SUCCEEDED);
            return s_play_host.runtime_stats.runtime != NULL;
        },
        [] {
            JceEditorOperationScope operation("ed_play_teardown");
            LOG_ERROR(LOG_TAG, "failed to create play runtime");
            play_native_after_runtime();
            jce_editor_game_render_end_play_camera();
            jce_editor_play_presentation_restore(s_play_host.presentation);
            if (!jce_runtime_stats_host_close(&s_play_host.runtime_stats))
                LOG_WARN(LOG_TAG, "runtime stats flush failed after create failure");
            if (s_play_audio) {
                jce_audio_destroy(s_play_audio);
                s_play_audio = NULL;
            }
            if (!play_close_store(25)) {
                s_play_host.stop_pending = true;
                s_play_host.stop_detached = true;
                s.play_state = JCE_PLAY_PAUSED;
            }
        },
        [] {
            JceEditorOperationScope operation("ed_play_restore");
            if (s_play_host.stop_pending) return false; /* Retain snapshot until Store retires. */
            const bool restored = history_restore_snapshot(
                s_play_snapshot, "play-create-rollback");
            if (!restored) {
                operation.result(JCE_TRACE_TASK_FAILED);
                LOG_ERROR(LOG_TAG, "play create scene restoration failed; snapshot retained");
            }
            return restored;
        },
        [] { s_play_snapshot = EditorHistorySnapshot(); });
    if (!created) { s_play_host.stop_requested = false; return; }
    if (s_play_host.stop_requested) {
        s_play_host.stop_requested = false;
        jce_state_stop();
        return;
    }

    /* Runtime construction performs synchronous scene/script/resource setup.
     * That wall-clock delay is not simulation time: consume one authored fixed
     * tick on the first Play frame, then resume normal host dt sampling. */
    s_play_resync_clock = true;
    s_play_resync_dt = rd.fixed_timestep > 0.0f
                           ? rd.fixed_timestep
                           : (1.0f / 60.0f);

    /* Additional authored simulation/render settings remain Play-only. */
    if (ps) {
        int ql = ps->quality.current_level;
        if (ql < 0) ql = 0;
        if (ql >= JCE_PS_MAX_QUALITY_LEVELS) ql = JCE_PS_MAX_QUALITY_LEVELS - 1;
        /* Same reasoning for the per-pixel light budget: a designer capping
         * lights for a low-end target must SEE the capped lighting in Play,
         * not only in the shipped exe. */
        const int plc = ps->quality.levels[ql].pixel_light_count;
        jce_lighting_set_pixel_light_count(plc > 0 ? plc : 0);
        /* ...and soft particles, for the same reason again: the hard seam
         * where a billboard cuts the floor is precisely what an author is
         * looking at when they tick the box, so Play must show the fade. */
        jce_particles_set_soft_fade_distance(
            ps->quality.levels[ql].soft_particles
                ? JCE_PARTICLES_SOFT_FADE_DEFAULT : 0.0f);
    }

    /* Subscribe to contact events so the Physics Debugger can show live
     * active-contact counts (also activates engine manifold diffing). */
    s_active_contacts = 0;
    jce_runtime_set_contact_listener(s_play_host.runtime_stats.runtime, editor_contact_cb, NULL);

    /* Phase 0.2: seed the runtime's global time scale from the project's Time
     * settings (Unity-style default timeScale — previously built-but-unwired).
     * Scripts (jce.set_time_scale / jce.pause) override it live during play. */
    if (ps && ps->time.time_scale > 0.0f)
        jce_runtime_set_time_scale(s_play_host.runtime_stats.runtime, ps->time.time_scale);

    /* Project Settings > Time > Maximum Particle Timestep.  The slider, the
     * default and both halves of its serializer have existed since it was
     * added; nothing read it, so the control did nothing in either host. */
    if (ps)
        jce_particles_set_max_timestep(
            ps->time.maximum_particle_timestep_ms > 0
                ? (float)ps->time.maximum_particle_timestep_ms * 0.001f
                : 0.0f);
    /* Read back rather than echoed: a non-positive request is stored as 0
     * (no cap), and a reader needs to see which of the two they got. */
    LOG_INFO("editor.play", "max particle timestep: %.0f ms (0 = uncapped)",
             (double)(jce_particles_get_max_timestep() * 1000.0f));

    jce_editor_scene_reset_anim_timer();
    /* Let bound animation state machines own active_clip while playing (in the
     * editor they stay idle so manual clip preview keeps working). */
    jce_scene_renderer_set_anim_sm_active(jce_editor_get_scene_renderer(), true);
    /* Route animation frame events into the play runtime's script VM so
     * authored on_anim_event handlers fire in editor Play just like a shipped
     * game (cleared on Stop below). */
    jce_scene_renderer_set_anim_event_fn(jce_editor_get_scene_renderer(),
                                         editor_anim_event_cb, s_play_host.runtime_stats.runtime);
    /* Route SM state changes into the play runtime's script VM so authored
     * on_state_enter / on_state_exit handlers fire in editor Play just like a
     * shipped game (cleared on Stop below). */
    jce_scene_renderer_set_anim_state_fn(jce_editor_get_scene_renderer(),
                                         editor_anim_state_cb, s_play_host.runtime_stats.runtime);
    /* Foot IK ground-query hook (cleared on Stop below, before runtime destroy). */
    jce_scene_renderer_set_ground_query_fn(jce_editor_get_scene_renderer(),
                                           editor_ground_query_cb, s_play_host.runtime_stats.runtime);
    /* Hand the game renderer the live runtime so canvas UI events (button
     * clicks, slider/toggle/dropdown value changes, input-field edits + submit)
     * dispatch to the gameplay script VM in editor Play, exactly like a shipped
     * game (detached on Stop below). */
    jce_editor_game_render_set_play_runtime(s_play_host.runtime_stats.runtime);
    /* World streaming for this Play session (inert unless the scene authored a
     * streaming block) — the runtime has no streamer of its own. */
    play_streaming_begin();
    s.play_state = JCE_PLAY_PLAYING;
    if (!jce_runtime_host_policy_begin(&s_play_host.policy,
            s_play_host.runtime_stats.runtime, ps ? ps->player.run_in_background : false,
            s_play_host.module.services && s_play_host.module.services->window,
            jce_editor_play_preview_fps(s_play_host.presentation.running_target_fps, cadence_rates.idle),
            jce_editor_play_preview_fps(s_play_host.presentation.running_target_fps, cadence_rates.background)) ||
        !jce_editor_play_module_begin(s_play_host.module, s_play_host.module.services, s.scene)) {
        LOG_ERROR(LOG_TAG, "%s", "Play host/module initialization failed; rolling back session");
        jce_state_stop();
        return;
    }
    jce_editor_layout_request_focus_game_view();
    LOG_INFO(LOG_TAG, "play mode started");
    play_scope.result(JCE_TRACE_TASK_SUCCEEDED);
}

void jce_state_play(void)
{
    JceEditorCpuScope play_scope("editor.play.request");
    if (s.play_state != JCE_PLAY_STOPPED || s_play_host.viewport.pending ||
        s_play_host.constructing || s_play_host.stop_advancing ||
        s_play_host.stop_pending || s_play_host.store || s_play_snapshot_valid) {
        play_scope.result(JCE_TRACE_TASK_CANCELLED); return;
    }
    jce_editor_play_viewport_request(s_play_host.viewport);
    jce_editor_layout_request_focus_game_view();
    LOG_INFO(LOG_TAG, "play requested; waiting for Game View layout");
}

void jce_editor_play_publish_viewport(uint32_t width, uint32_t height)
{
    if (!jce_editor_play_viewport_publish(s_play_host.viewport, width, height)) return;
    (void)jce_editor_play_viewport_begin_pending(s_play_host.viewport, [] { play_begin_ready(); });
    uint32_t actual_w = 0, actual_h = 0;
    jce_editor_game_render_resolve_extent(width, height, &actual_w, &actual_h);
    if (s_play_host.runtime_stats.runtime)
        (void)jce_runtime_set_viewport_size(s_play_host.runtime_stats.runtime,
            (float)actual_w, (float)actual_h);
}

void jce_state_pause(void)
{
    if (s_play_host.stop_pending || s_play_host.stop_requested) return;
    if (s.play_state == JCE_PLAY_PLAYING) {
        s.play_state = JCE_PLAY_PAUSED;
        s_play_host.render_dt = 0.0f;
        jce_editor_play_host_tick(s_play_host.requested_paused_fps,
            s_play_host.requested_background_fps, s_play_host.presentation.preview_cap);
        LOG_INFO(LOG_TAG, "play mode paused");
    } else if (s.play_state == JCE_PLAY_PAUSED) {
        s.play_state = JCE_PLAY_PLAYING;
        jce_editor_play_host_tick(s_play_host.requested_paused_fps,
            s_play_host.requested_background_fps, s_play_host.presentation.preview_cap);
        LOG_INFO(LOG_TAG, "play mode resumed");
    }
}

static bool play_close_store(uint32_t timeout_ms)
{
    JceEditorCpuScope retirement_scope("editor.play.retire_store");
    s_play_host.store_ready = false;
    const JceHostStoreStatus status = jce_host_store_try_close(
        &s_play_host.store, JCE_HOST_STORE_DRAIN, timeout_ms);
    if (status == JCE_HOST_STORE_OK && !s_play_host.store) {
        s_play_host.store_status_reported = false;
        return true;
    }
    retirement_scope.result(JCE_TRACE_TASK_FAILED);
    if (!s_play_host.store_status_reported || s_play_host.store_status != status) {
        s_play_host.store_status_reported = true;
        s_play_host.store_status = status;
        LOG_WARN(LOG_TAG, "Play Stop pending status=%d; store owner and restore point retained", (int)status);
        if (status == JCE_HOST_STORE_CLEANUP_REQUIRED) {
            jce_toast_error("%s", jce_editor_i18n_or("toast.playStoreCleanup",
                "Play cleanup is unresolved. The save owner is retained; new Play and scene changes are blocked."));
        } else {
            jce_toast_warn("%s", jce_editor_i18n_or("toast.playStorePending",
                "Stopping Play: waiting for save work to retire."));
        }
    }
    return false;
}

static bool play_request_stop(void)
{
    s_play_host.viewport.pending = false;
    if (s_play_host.constructing) {
        s_play_host.stop_requested = true;
        return false;
    }
    if (s_play_host.stop_pending) return true;
    if (s.play_state == JCE_PLAY_STOPPED && !s_play_snapshot_valid &&
        !s_play_host.runtime_stats.runtime && !s_play_host.store) return false;
    s_play_host.stop_detached = s.play_state == JCE_PLAY_STOPPED &&
        !s_play_host.runtime_stats.runtime && !s_play_host.store;
    s_play_host.stop_pending = true;
    s.play_state = JCE_PLAY_PAUSED; /* Runtime is frozen; do not claim Stop yet. */
    return true;
}

bool jce_editor_play_cleanup_pending(void)
{
    return s_play_host.stop_pending;
}

bool jce_editor_play_advance_stop(uint32_t timeout_ms)
{
    if (!s_play_host.stop_pending) return true;
    if (s_play_host.constructing || s_play_host.stop_advancing) return false;
    struct AdvanceGuard {
        bool &active;
        explicit AdvanceGuard(bool &value) : active(value) { active = true; }
        ~AdvanceGuard() { active = false; }
    } guard(s_play_host.stop_advancing);
    JceEditorCpuScope play_scope("editor.play.stop_finalize");
    if (!s_play_host.stop_detached) {
        s_play_host.stop_detached = true; /* Reentry cannot run teardown twice. */
        JceEditorOperationScope operation("ed_play_teardown");
        jce_editor_game_view_release_play_input();
        jce_editor_play_prepare_frame_input(); /* stop_pending cancels the prior replay borrow */
        jce_editor_play_module_end(s_play_host.module);
        play_native_after_runtime();
        jce_runtime_host_policy_end(&s_play_host.policy);
        s_play_host.render_dt = 0.0f;
        jce_scene_renderer_set_anim_event_fn(jce_editor_get_scene_renderer(), NULL, NULL);
        jce_scene_renderer_set_anim_state_fn(jce_editor_get_scene_renderer(), NULL, NULL);
        jce_scene_renderer_set_ground_query_fn(jce_editor_get_scene_renderer(), NULL, NULL);
        jce_editor_game_render_set_play_runtime(NULL);
        jce_editor_game_render_end_play_camera();
        /* Stream despawn still borrows Runtime; on_destroy may save while the
         * independent Store remains ready and bound. */
        play_streaming_end();
        jce_editor_play_presentation_restore(s_play_host.presentation);
        jce_lighting_set_pixel_light_count(0);
        if (s_play_host.runtime_stats.runtime) {
            jce_runtime_destroy(s_play_host.runtime_stats.runtime);
            s_play_host.runtime_stats.runtime = NULL;
        }
        if (!jce_runtime_stats_host_close(&s_play_host.runtime_stats))
            LOG_WARN(LOG_TAG, "runtime stats flush failed");
        if (s_play_audio) { jce_audio_destroy(s_play_audio); s_play_audio = NULL; }
        s_active_contacts = 0;
        s_play_resync_clock = false;
    }
    if (!play_close_store(timeout_ms)) {
        play_scope.result(JCE_TRACE_TASK_FAILED);
        return false;
    }

    bool restored = true;
    if (s_play_snapshot_valid) {
        JceEditorOperationScope operation("ed_play_restore");
        restored = jce_editor_play_restore(s_play_snapshot_valid,
            [] { return history_restore_snapshot(s_play_snapshot, "play-stop-restore"); },
            [] { s_play_snapshot = EditorHistorySnapshot(); });
        if (!restored) {
            operation.result(JCE_TRACE_TASK_FAILED);
            play_scope.result(JCE_TRACE_TASK_FAILED);
            LOG_ERROR(LOG_TAG, "Play runtime retired; authoring restore failed and its snapshot remains retained");
        }
    }
    s_play_host.stop_pending = false;
    s_play_host.stop_detached = false;
    s_play_host.stop_requested = false;
    s.play_state = JCE_PLAY_STOPPED;
    jce_editor_scene_reset_anim_timer();
    jce_scene_renderer_set_anim_sm_active(jce_editor_get_scene_renderer(), false);
    jce_editor_scene_render_streaming_rebuild();
    if (restored) LOG_INFO(LOG_TAG, "play mode stopped");
    return true; /* Store retirement is complete even if authoring restore failed. */
}

void jce_state_stop(void)
{
    JceEditorCpuScope play_scope("editor.play.stop");
    if (s_play_host.stop_advancing) return;
    if (play_request_stop() && !jce_editor_play_advance_stop(25))
        play_scope.result(JCE_TRACE_TASK_FAILED);
}

bool jce_editor_play_prepare_exit(uint32_t timeout_ms)
{
    if (s_play_host.constructing || s_play_host.stop_advancing) return false;
    if (!s_play_host.runtime_stats.runtime && !s_play_host.store && !s_play_host.stop_pending &&
        !s_play_host.viewport.pending && s.play_state == JCE_PLAY_STOPPED) return true;
    if (play_request_stop() && !jce_editor_play_advance_stop(timeout_ms)) return false;
    return !s_play_host.runtime_stats.runtime && !s_play_host.store && !s_play_host.stop_pending;
}

JcePlayState jce_state_get_play_state(void) { return s.play_state; }

/* Final state destruction has no future restore destination. Ordinary scene
 * transitions must never call this terminal-only discard path. */
void jce_editor_play_finish_shutdown(void)
{
    JceEditorCpuScope shutdown_scope("editor.play.finish_shutdown");
    if (s_play_host.runtime_stats.runtime || s_play_host.store || s_play_host.stop_pending) {
        if (!jce_editor_play_prepare_exit(25)) {
            shutdown_scope.result(JCE_TRACE_TASK_FAILED);
            return; /* No terminal discard while Store cleanup remains owned. */
        }
    } else if (s.play_state != JCE_PLAY_STOPPED || s_play_host.viewport.pending ||
               s_play_snapshot_valid) {
        jce_state_stop();
    }
    if (s_play_snapshot_valid) {
        shutdown_scope.result(JCE_TRACE_TASK_FAILED);
        LOG_ERROR(LOG_TAG, "editor shutdown: authoring restoration failed; releasing final restore point without claiming restoration");
        s_play_snapshot = EditorHistorySnapshot();
        s_play_snapshot_valid = false;
    }
}

bool stop_play_before_scene_swap(void)
{
    if (jce_state_get_play_state() != JCE_PLAY_STOPPED || s_play_host.viewport.pending ||
        s_play_host.stop_pending || s_play_host.store ||
        s_play_snapshot_valid) {
        LOG_INFO(LOG_TAG, "auto-stopping play mode before scene swap "
                          "(new/open/load during Play)");
        jce_state_stop();
    }
    const bool retired = jce_state_get_play_state() == JCE_PLAY_STOPPED &&
        !s_play_host.stop_pending && !s_play_host.store &&
        !s_play_host.viewport.pending && !s_play_snapshot_valid;
    if (!retired && !s_play_host.stop_pending)
        LOG_ERROR(LOG_TAG, "scene switch refused: Play authoring restore remains pending");
    return retired;
}

static bool play_replay_input_admitted(void)
{
    return jce_editor_gameplay_replay_admitted(
        jce_input_snapshot_was_replayed(jce_editor_engine_input()),
        jce_editor_game_input_bridge_shared()->viewport.visible,
        s_play_host.runtime_stats.runtime && !s_play_host.stop_pending &&
            s.play_state != JCE_PLAY_STOPPED);
}

static void play_cancel_replay_input(void)
{
    if (s_play_host.replay_input.active && s_play_host.runtime_stats.runtime) {
        jce_runtime_set_input(s_play_host.runtime_stats.runtime, nullptr);
        jce_runtime_set_actions(s_play_host.runtime_stats.runtime, nullptr);
    }
    s_play_host.replay_input.cancel();
}

void jce_editor_play_input_begin_frame(void)
{
    s_play_host.replay_input.begin_frame();
    if (!play_replay_input_admitted()) play_cancel_replay_input();
}

void jce_editor_play_prepare_frame_input(void)
{
    if (!play_replay_input_admitted()) { play_cancel_replay_input(); return; }
    JceRuntimeInput sample{};
    if (!s_play_host.replay_input.sample_valid) {
        const JceInput *input = jce_editor_engine_input();
        auto keys = jce_editor_gameplay_keys(input,true);
        jce_vec3 player{};
        JceCamera *camera = jce_editor_game_render_get_camera();
        const bool has_player = jce_runtime_get_player_position(s_play_host.runtime_stats.runtime,&player);
        const jce_vec3 forward = camera && has_player ? jce_camera_get_forward(camera) : jce_v3(0,0,0);
        const jce_vec3 right = camera && has_player ? jce_camera_get_right(camera) : jce_v3(0,0,0);
        sample = jce_editor_gameplay_sample(keys,forward,right,input);
    }
    sample = s_play_host.replay_input.prepare(sample);
    /* Whole sample precedes bridge pointer/touch/action writes. Never put this
     * after their commit: set_input copies every RuntimeInput channel. */
    jce_runtime_set_input(s_play_host.runtime_stats.runtime,&sample);
}

void jce_state_step(float dt)
{
    if (s.play_state != JCE_PLAY_PAUSED ||
        !jce_runtime_host_policy_focus_step_allowed(&s_play_host.policy)) return;
    if (s_play_host.runtime_stats.runtime) {
        const float step_dt = dt > 0 ? dt : 1.0f/60.0f;
        jce_editor_play_prepare_frame_input();
        const bool document_blocked = jce_editor_game_render_prepare_document_input(s.scene,
            jce_editor_engine_input(), jce_editor_engine_actions());
        if (jce_editor_gameplay_masked(document_blocked,
                jce_editor_game_render_document_owns_free_pointer(),play_replay_input_admitted())) {
            jce_runtime_set_input(s_play_host.runtime_stats.runtime, nullptr);
            jce_runtime_set_actions(s_play_host.runtime_stats.runtime, nullptr);
            s_play_host.replay_input.consume_edges();
        }
        jce_runtime_step(s_play_host.runtime_stats.runtime, step_dt);
        s_play_host.replay_input.consume_edges();
        jce_editor_play_module_tick(s_play_host.module, s.scene, step_dt);
        if (s.play_state == JCE_PLAY_STOPPED || !s_play_host.runtime_stats.runtime) return;
        if (jce_runtime_quit_requested(s_play_host.runtime_stats.runtime)) { jce_state_stop(); return; }
        jce_state_prune_dead();   /* sync mirror list with runtime jce.destroy */
        play_streaming_tick();    /* load/unload chunks around the player */
    }
}

void jce_state_play_mode_tick(float dt)
{
    s_play_host.render_dt = 0.0f;
    if (s.play_state != JCE_PLAY_PLAYING ||
        !jce_runtime_host_policy_step(&s_play_host.policy, false, &dt)) return;
    if (s_play_host.runtime_stats.runtime) {
        if (s_play_resync_clock) {
            dt = s_play_resync_dt;
            s_play_resync_clock = false;
        }
        /* JCE_FRAME_DT_FIXED=<seconds>: pin the Play step, as the standalone
         * runtime already does (jce_engine.c).
         *
         * Without it the editor's Play advances by the WALL-CLOCK frame time,
         * so two runs of the same build reach different physics and animation
         * states at the same frame index. Measured: two captures of one build,
         * same scene, same camera path, differed by a mean of 31.58 grey levels
         * with 584275 pixels over threshold -- the entire viewport. Against
         * that, an A/B of two builds differing by 135 pixels says nothing at
         * all, and the shadow fix it was meant to test could not be measured
         * either way.
         *
         * The engine has had this switch since it was needed for benchmarks;
         * the editor's Play was simply never wired to it, which made the one
         * mode where movers actually move the one mode nothing could be
         * measured in. */
        {
            static int   s_fdt  = -1;
            static float s_fdtv = 0.0f;
            if (s_fdt < 0) {
                const char *v = getenv("JCE_FRAME_DT_FIXED");
                if (v && v[0]) {
                    s_fdtv = (float)atof(v);
                    s_fdt  = (s_fdtv > 0.0f) ? 1 : 0;
                } else {
                    s_fdt = 0;
                }
            }
            if (s_fdt) dt = s_fdtv;
        }
        s_play_host.render_dt = dt;
        const bool document_blocked = jce_editor_game_render_prepare_document_input(s.scene,
            jce_editor_engine_input(), jce_editor_engine_actions());
        if (jce_editor_gameplay_masked(document_blocked,
                jce_editor_game_render_document_owns_free_pointer(),play_replay_input_admitted())) {
            /* A released cursor owns the UI, including action-map mouse binds. */
            jce_runtime_set_input(s_play_host.runtime_stats.runtime, nullptr);
            jce_runtime_set_actions(s_play_host.runtime_stats.runtime, nullptr);
            s_play_host.replay_input.consume_edges();
        }
        jce_runtime_step(s_play_host.runtime_stats.runtime, dt);
        s_play_host.replay_input.consume_edges();
        if (jce_runtime_quit_requested(s_play_host.runtime_stats.runtime)) { jce_state_stop(); return; }
        jce_editor_play_module_tick(s_play_host.module, s.scene, dt);
        if (s.play_state != JCE_PLAY_PLAYING) return;
        jce_state_prune_dead();   /* drop runtime-destroyed entities (jce.destroy)
                                   * so the hierarchy never touches a dead handle */
        play_streaming_tick();    /* load/unload chunks around the player */
    }
}

/* ── External hooks (game view / scene render) ──────────────────── */

void jce_editor_play_set_player_input(float walk_x, float walk_z,
                                      bool jump_pressed, bool jump_held,
                                      bool sprint, bool attack,
                                      struct JceInput *keyboard)
{
    if (!s_play_host.runtime_stats.runtime) return;
    JceRuntimeInput in = {};
    in.walk_x         = walk_x;
    in.walk_z         = walk_z;
    in.jump_pressed   = jump_pressed;
    in.jump_held      = jump_held;
    in.sprint         = sprint;
    in.attack_pressed = attack;
    in.speed_mult     = 1.0f;   /* sprint scaling is authored on the component */
    in.keyboard       = keyboard;   /* NULL when the view lacks capture */
    jce_runtime_set_input(s_play_host.runtime_stats.runtime, &in);
}

void jce_editor_play_set_pointer_input(float dx, float dy, float wheel,
                                       unsigned int buttons)
{
    if (!s_play_host.runtime_stats.runtime) return;
    jce_runtime_set_pointer_input(s_play_host.runtime_stats.runtime, dx, dy, wheel, buttons);
}

void jce_editor_play_set_touch_input(const JceRuntimeTouch *touches, int count)
{
    if (!s_play_host.runtime_stats.runtime) return;
    jce_runtime_set_touch_input(s_play_host.runtime_stats.runtime, touches, count);
}

void jce_editor_play_set_pointer_position(float x, float y, float width, float height)
{
    if (s_play_host.runtime_stats.runtime)
        jce_runtime_set_pointer_position(s_play_host.runtime_stats.runtime, x, y, width, height);
}

/* Top 6: bind the live editor action map so editor-Play scripts can query
 * authored actions by name (jce.is_action_down / get_axis), like a shipped
 * game.  The runtime borrows the pointer for this frame. */
void jce_editor_play_set_actions(const JceInputActions *actions)
{
    if (!s_play_host.runtime_stats.runtime) return;
    jce_runtime_set_actions(s_play_host.runtime_stats.runtime, actions);
}

bool jce_editor_play_get_player_position(float *out_x, float *out_y, float *out_z)
{
    if (!s_play_host.runtime_stats.runtime) return false;
    jce_vec3 p;
    if (!jce_runtime_get_player_position(s_play_host.runtime_stats.runtime, &p)) return false;
    if (out_x) *out_x = p.x;
    if (out_y) *out_y = p.y;
    if (out_z) *out_z = p.z;
    return true;
}

bool jce_editor_play_get_player_forward(float *out_x, float *out_y, float *out_z)
{
    if (!s_play_host.runtime_stats.runtime) return false;
    jce_vec3 f;
    if (!jce_runtime_get_player_forward(s_play_host.runtime_stats.runtime, &f)) return false;
    if (out_x) *out_x = f.x;
    if (out_y) *out_y = f.y;
    if (out_z) *out_z = f.z;
    return true;
}

JcePhysicsWorld *jce_editor_play_get_physics_world(void)
{
    return s_play_host.runtime_stats.runtime ? jce_runtime_physics(s_play_host.runtime_stats.runtime) : NULL;
}

/* The 2D world Play stands up when a scene uses RigidBody2D.  The Physics
 * Debugger has had a 2D layer-collision matrix all along while its Runtime
 * Stats reported only the 3D world -- so a 2D project could configure
 * collisions and never see a single number about them. */
JcePhysics2D *jce_editor_play_get_physics2d_world(void)
{
    return s_play_host.runtime_stats.runtime ? jce_runtime_physics2d(s_play_host.runtime_stats.runtime) : NULL;
}

JceRuntime *jce_editor_play_get_runtime(void)
{
    return s_play_host.runtime_stats.runtime;
}

/* ── Entity Clipboard ────────────────────────────────────────────── */

struct ClipEntry {
    uint32_t    id;
    char        name[JCE_MAX_ENTITY_NAME];
    /* Source entity's prefab path (captured at copy time so Paste As Instance
     * works even after the source is deleted). "" = not a prefab instance. */
    char        prefab_path[256];
    /* Full subtree snapshot (entity tree node JSON: name/components/children).
     * Captured via serialize_entity_tree_json() so copy/paste preserves the
     * entire child hierarchy and every component type, not just a flat
     * component array on a single entity. */
    std::string tree_json;
};

#include <vector>
#include <string>
static std::vector<ClipEntry> s_clip_entries;
static bool                   s_clip_cut = false;

/* Single-entity legacy fields kept zero-initialised so existing callers of
 * jce_state_has_copied() still observe the multi clipboard. */
static struct {
    uint32_t    id;
} s_clipboard;

static bool clip_capture(uint32_t id, ClipEntry *out)
{
    if (!jce_state_entity_exists(id)) return false;
    const char *name = jce_state_entity_name(id);
    out->id = id;
    snprintf(out->name, sizeof(out->name), "%s", name ? name : "Entity");
    const char *pp = jce_state_entity_prefab_path(id);
    snprintf(out->prefab_path, sizeof(out->prefab_path), "%s", pp ? pp : "");
    out->tree_json.clear();

    if (s.scene) {
        /* Serialize the full subtree (root + transitive children + every
         * component type) — single source of truth for prefab/scene save. */
        JceJson *node = serialize_entity_tree_json(id);
        if (node) {
            char *txt = jce_json_print(node, false);
            if (txt) {
                out->tree_json.assign(txt);
                jce_json_free_string(txt);
            }
            jce_json_free(node);
        }
    }
    return true;
}

static uint32_t clip_paste_one(const ClipEntry &e, uint32_t parent_id,
                                const char *name_suffix)
{
    if (!s.scene || e.tree_json.empty()) return 0;

    JceJson *node = jce_json_parse(e.tree_json.c_str(), e.tree_json.size());
    if (!node) return 0;

    /* Apply the paste suffix to the root node's name before rebuilding. */
    if (name_suffix && name_suffix[0] != '\0') {
        const char *base = jce_json_get_string(node, "name", e.name);
        char paste_name[JCE_MAX_ENTITY_NAME];
        snprintf(paste_name, sizeof(paste_name), "%s%s",
                 base ? base : e.name, name_suffix);
        jce_json_set_string(node, "name", paste_name);
    }

    /* Rebuild the entire subtree (root + children + all components). */
    uint32_t new_id = load_entity_tree_node(node, parent_id);
    jce_json_free(node);
    return new_id;
}

void jce_state_copy_entity(uint32_t id)
{
    ClipEntry e;
    if (!clip_capture(id, &e)) return;
    s_clip_entries.clear();
    s_clip_entries.push_back(e);
    s_clip_cut = false;
    s_clipboard.id = id;
    LOG_INFO(LOG_TAG, "copied entity %u (%s)", id, e.name);
}

uint32_t jce_state_paste_entity(uint32_t parent_id)
{
    if (s_clip_entries.empty()) return 0;
    uint32_t new_id = clip_paste_one(s_clip_entries[0], parent_id, " (Paste)");
    if (new_id) LOG_INFO(LOG_TAG, "pasted entity as %u", new_id);
    if (s_clip_cut && new_id) {
        jce_state_delete_entity(s_clip_entries[0].id);
        s_clip_entries.clear();
        s_clip_cut = false;
        s_clipboard.id = 0;
    }
    return new_id;
}

bool jce_state_has_copied(void)
{
    return !s_clip_entries.empty();
}

/* True if `id` has any ancestor that is itself present in the selection.
 * Such an entity is already captured inside its ancestor's subtree, so
 * capturing it again would paste a duplicate. */
static bool clip_id_in_set(const uint32_t *ids, int count, uint32_t id)
{
    for (int i = 0; i < count; i++)
        if (ids[i] == id) return true;
    return false;
}

static bool clip_has_selected_ancestor(const uint32_t *ids, int count,
                                        uint32_t id)
{
    uint32_t p = jce_state_entity_parent(id);
    while (p != 0) {
        if (clip_id_in_set(ids, count, p)) return true;
        p = jce_state_entity_parent(p);
    }
    return false;
}

void jce_state_copy_entities(const uint32_t *ids, int count, bool cut)
{
    s_clip_entries.clear();
    s_clip_cut = false;
    s_clipboard.id = 0;
    if (!ids || count <= 0) return;
    s_clip_entries.reserve((size_t)count);
    for (int i = 0; i < count; i++) {
        /* Skip entities already nested under another selected entity —
         * subtree capture would otherwise duplicate them. */
        if (clip_has_selected_ancestor(ids, count, ids[i]))
            continue;
        ClipEntry e;
        if (clip_capture(ids[i], &e))
            s_clip_entries.push_back(e);
    }
    s_clip_cut = cut;
    if (!s_clip_entries.empty()) {
        s_clipboard.id = s_clip_entries[0].id;
        LOG_INFO(LOG_TAG, "%s %d entit%s",
                 cut ? "cut" : "copied",
                 (int)s_clip_entries.size(),
                 s_clip_entries.size() == 1 ? "y" : "ies");
    }
}

int jce_state_clipboard_count(void)
{
    return (int)s_clip_entries.size();
}

bool jce_state_clipboard_is_cut(void)
{
    return s_clip_cut && !s_clip_entries.empty();
}

const uint32_t *jce_state_clipboard_source_ids(int *out_count)
{
    if (out_count) *out_count = (int)s_clip_entries.size();
    if (s_clip_entries.empty()) return NULL;
    /* Build a stable scratch array. */
    static std::vector<uint32_t> scratch;
    scratch.clear();
    scratch.reserve(s_clip_entries.size());
    for (const auto &e : s_clip_entries) scratch.push_back(e.id);
    return scratch.data();
}

int jce_state_paste_entities(uint32_t parent_id,
                             uint32_t *out_ids, int max_out)
{
    if (s_clip_entries.empty()) return 0;
    int n = 0;
    jce_state_begin_batch_edit();
    for (const auto &e : s_clip_entries) {
        const char *suffix = s_clip_cut ? "" : " (Paste)";
        uint32_t new_id = clip_paste_one(e, parent_id, suffix);
        if (new_id == 0) continue;
        if (out_ids && n < max_out) out_ids[n] = new_id;
        ++n;
    }
    if (s_clip_cut) {
        for (const auto &e : s_clip_entries)
            jce_state_delete_entity(e.id);
    }
    jce_state_end_batch_edit();
    if (s_clip_cut) {
        s_clip_entries.clear();
        s_clip_cut = false;
        s_clipboard.id = 0;
    }
    LOG_INFO(LOG_TAG, "pasted %d entities under %u", n, parent_id);
    return n;
}

/* Paste As Instance: for each clipboard entry whose source was a prefab
 * instance, instantiate a fresh LINKED instance of that prefab (so it tracks
 * the prefab asset); non-prefab entries fall back to a normal subtree paste.
 * Never consumes a cut clipboard (instancing is a copy-like op). */
int jce_state_paste_entities_as_instance(uint32_t parent_id,
                                         uint32_t *out_ids, int max_out)
{
    if (s_clip_entries.empty()) return 0;
    int n = 0;
    jce_state_begin_batch_edit();
    for (const auto &e : s_clip_entries) {
        uint32_t new_id = (e.prefab_path[0] != '\0')
            ? jce_state_instantiate_prefab(e.prefab_path, parent_id)
            : clip_paste_one(e, parent_id, " (Paste)");
        if (new_id == 0) continue;
        if (out_ids && n < max_out) out_ids[n] = new_id;
        ++n;
    }
    jce_state_end_batch_edit();
    LOG_INFO(LOG_TAG, "pasted %d entities as instances under %u", n, parent_id);
    return n;
}
