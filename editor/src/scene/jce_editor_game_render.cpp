/*
 * jce_editor_game_render.cpp  Implementation for the embedded "Game View"
 * renderer (free-fly FPS camera, dedicated off-screen target, shares the
 * engine scene renderer instance with the main scene viewport).
 */

#include "scene/jce_editor_game_render.h"
#include "scene/jce_editor_scene_render.h"
#include "scene/jce_editor_scene_asset_cache.h"  /* finalize() — GPU-upload async loads */
#include "scene/jce_editor_viewport_common.h"
#include "core/jce_editor_native_preview.h"    /* plumbing shared with Scene View */
#include "core/jce_editor_game_play_quality.h"  /* Play-quality snapshot */
#include "jce_editor_physics_overlay.h"
#include "jce_editor_physics_debug_settings.h"
#include "core/jce_editor_state.h"
#include "core/jce_editor_viewport_trace.h"
#include "core/jce_editor_frame_observation.h"

#include "jce_scene_content_context.h"   /* project content roots (C++ linkage) */
#include "core/jce_editor_project.h"
#include "core/jce_editor_game_input_bridge.h"
#include "core/jce_editor_game_ui_diag.h"
#include <jce/tools/jce_imgui.hpp>

extern "C" {
#include <jce/os/core/jce_allocator.h>
#include <jce/middleware/scene/jce_scene_probe_capture.h>
#include <jce/middleware/scene/jce_scene_camera.h>
#include <jce/os/core/jce_console.h>  /* r.taa cvar query for game-view TAA */
#include <jce/os/core/jce_log.h>
#include <jce/os/core/jce_perf_phase.h>
#include <jce/os/core/jce_math.h>
#include <jce/renderer/jce_render_pipeline.h>  /* scene_extent: one answer, shared with the shipped runtime */
#include <jce/os/core/jce_timer.h>
#include <jce/os/platform/jce_window.h>
#include <jce/renderer/jce_camera.h>
#include <jce/renderer/jce_debug_draw.h>
#include <jce/renderer/jce_lowlevel.h>
#include <jce/renderer/jce_occlusion_culler.h>
#include <jce/renderer/jce_impostor.h>   /* modal bake owns the frame */
#include <jce/renderer/jce_offscreen_target.h>
#include <jce/renderer/jce_postfx.h>
#include <jce/renderer/jce_renderer.h>
#include <jce/renderer/jce_scene_renderer.h>
#include <jce/renderer/jce_taa.h>
#include <jce/renderer/jce_views.h>
#include <jce/middleware/scene/jce_scene.h>
#include <jce/middleware/scene/jce_ui_canvas.h>
#include <jce/application/jce_rml_scene_overlay.h>
#include <jce/middleware/scene/jce_vcam_system.h>
#include <jce/os/core/jce_filesystem.h>          /* active FS policy */
#include <jce/os/platform/jce_input.h>
#include <jce/runtime/jce_game_module.h>
#include <jce/application/jce_runtime.h>  /* UI widget → script dispatch in Play */
#include <jce/resource/jce_pak_loader.h>  /* native project PAK lifetime */
}

#include <cmath>
#include <cstddef>   /* offsetof: safely admit original V1 native hook structs */
#include <cstdlib>   /* getenv — JCE_KPI_OCCLUSION_LOG forensic toggle */
#include <string>
#include <filesystem>  /* checked project assets; no Release PAK required */
#include <cstring>

#define LOG_TAG "game_render"

namespace {

struct GameRenderState {
    bool                   initialized       = false;
    bool                   homogeneous_depth = false;
    bool                   mouse_captured    = false;
    JceRenderer           *renderer          = nullptr;
    JceWindow             *window            = nullptr;
    JceOffscreenTarget    *bridge            = nullptr; /* scene-resolution 3D HDR */
    JceOffscreenTarget    *presentation_bridge = nullptr; /* full output (native split only) */
    bool                   presentation_active = false;  /* this frame only */
    bool                   presentation_required = false;
    JceCamera             *camera            = nullptr;  /* stopped preview */
    JceCamera             *play_camera       = nullptr;  /* Play-owned; never aliases preview */
    uint64_t               preview_scene_epoch = 0u; /* existing history-session identity */
    JcePostFXPipeline     *postfx            = nullptr;  /* game-view own pipeline */
    uint16_t               postfx_output_tex = UINT16_MAX;
    uint16_t               render_width      = 0;
    uint16_t               render_height     = 0;
    JceRenderSettings      play_quality      = {};
    bool                   play_quality_valid = false;
    /* The renderer frame in which render_width/height were last written, and
     * whether they have EVER been written.  A SIZE ALONE IS NOT ENOUGH.
     *
     * The panel only calls jce_editor_game_render_frame() when ImGui::Begin
     * returns true, which it does not for a background tab -- and nothing
     * clears the extent when the panel stops drawing.  So a Game View that
     * was in front once and is now behind another tab leaves a perfectly
     * plausible 1380x898 sitting here forever, describing a frame nobody is
     * drawing.  A size guard cannot tell that apart from a live panel; only
     * "was this written for the frame we are capturing" can. */
    uint32_t               extent_frame      = 0u;
    bool                   extent_written    = false;
    bool                   stats_frame_completed = false; /* CPU-only HUD freshness. */
    bool physics_overlay_budget_warned;

    /* GPU-query occlusion culler (Play / game-view).  The game view shares the
     * ENGINE scene renderer with the scene view but renders in its own pass with
     * its own camera, so it needs its OWN culler instance (per-entity visibility
     * history must not be shared with the scene-view camera).  Uses a DISTINCT
     * proxy view id (253) from the scene-view culler (which keeps the config
     * default, 252) so the two never clobber each other's depth-only proxy pass
     * when both panels render in the same bgfx frame.  NULL when
     * occlusion is disabled or hardware queries are unsupported (silent
     * always-visible fallback). */
    JceOcclusionCuller    *occlusion_culler  = nullptr;

    /* TAA (game view): own jitter/history state so the first-person view also
     * benefits from temporal AA with per-object motion-vector de-ghosting.
     * Mirrors the scene-view TAA driver but against g.postfx. */
    JceTaaState            taa_state         = {};
    jce_mat4               taa_prev_view     = {};
    jce_mat4               taa_prev_proj     = {};
    bool                   taa_prev_valid    = false;
    bool                   camera_cut_pending = true;

    /* ECS-UI (Canvas) renderer — draws Canvas/UIImage/UIText/UIButton on
     * top of the game view and hit-tests the pointer. */
    JceUICanvas           *ui_canvas         = nullptr;
    const JcePakArchive    *rml_pak           = nullptr;
    JceRmlSceneOverlay     rml_overlay        = {};
    bool                   document_blocked   = false;
    bool                   virtual_camera_active = false;
    JceSceneCameraResolveResult camera_warning_result = JCE_SCENE_CAMERA_RESOLVE_OK;
    std::string            rml_assets_root;
    uint64_t               rml_content_epoch = 0;
    uintptr_t              rml_fs_identity = 0; /* comparison only, never a borrowed FS */
    bool                   rml_isolated = false;
    bool                   rml_checked        = false;
    JceUIPointer           ui_pointer        = {};
    /* OS text-input enable mirror: true while an InputField is focused so we
     * only toggle jce_window_start/stop_text_input on a focus-state change. */
    bool                   ui_text_input_on  = false;
    /* The live Play-mode runtime (set by jce_editor_game_render_set_play_runtime
     * while Play is active, NULL in edit mode).  When set, drained canvas UI
     * events are dispatched to its gameplay script VM — exactly like the shipped
     * default-main app loop — so in-editor Play exercises UI on_click /
     * on_value_changed / on_submit handlers, not just visual feedback. */
    JceRuntime            *play_runtime      = nullptr;
};

GameRenderState g;
JceEditorFrameObservation s_game_frame_observation;

/* Use a view ID well above the editor scene + shadow + post FX range.
 * Engine scene renderer expects shadow views at base+10..+13 and post
 * stages around base+20, so picking 80 keeps us out of every other slot
 * the editor uses. */
/* The base itself now lives in jce_editor_viewport_common.h, beside the
 * Scene View's, so the view-id spacing assertions can see both. */
constexpr uint16_t GAME_VIEW_BASE = JCE_EDITOR_GAME_VIEW_BASE;

/* Linked project-native callbacks are owned by editor Play. The Cinderwatch
 * consumer contributes their bodies; engine/runtime remains singleton. */
static JceEditorNativePreviewHooks s_project_native_hooks = {};
static bool s_project_native_installed = false;
static bool s_project_native_prev_down = false;
/* Per-Play bounded native effect stage diagnostics. */
static unsigned s_project_native_hdr_reported = 0u;
/* Native previews consume the current project's authoring assets directly.
 * No Release PAK, no project-specific path, and no module directory scanning.
 * All path probes are scoped to the project manifest and reject symlink escapes.
 * Files are not copied, cooked, repacked or generated by this resolver. */
static uint32_t s_project_native_compose_failures = 0;
static uint32_t s_project_native_compose_cooldown = 0;
namespace fs = std::filesystem;
static fs::path native_preview_utf8path(const char *text)
{
    return fs::path(std::u8string(reinterpret_cast<const char8_t *>(text)));
}
static bool native_preview_within(const fs::path &base, const fs::path &path)
{
    const fs::path rel = path.lexically_relative(base);
    if (rel.is_absolute()) return false;
    if (rel.empty() || rel == ".") return path == base;
    for (const auto &part : rel)
        if (part == "..") return false;
    return true;
}
static bool native_preview_copy_path(const fs::path &path, char *out, size_t cap)
{
    if (!out || cap == 0) return false;
    const std::u8string u8 = path.generic_u8string();
    if (u8.size() >= cap) return false;
    memcpy(out, u8.data(), u8.size());
    out[u8.size()] = '\0';
    return true;
}
extern "C" bool jce_editor_native_preview_asset_root(char *out, size_t cap)
{
    if (out && cap) out[0] = '\0';
    if (!out || !cap || jce_fs_get_active_policy() == JCE_FS_ACTIVE_ISOLATED)
        return false;
    const JceProject *project = jce_editor_project_get();
    if (!project || !project->project_root || !project->project_root[0]) return false;
    const char *dir = project->source_assets && project->source_assets[0]
                    ? project->source_assets : "assets";
    const fs::path source = native_preview_utf8path(dir);
    if (source.is_absolute()) return false;
    std::error_code ec;
    const fs::path root = fs::weakly_canonical(native_preview_utf8path(project->project_root), ec);
    if (ec || !fs::is_directory(root, ec)) return false;
    const fs::path assets = fs::weakly_canonical(root / source, ec);
    if (ec || !fs::is_directory(assets, ec) ||
        !native_preview_within(root, assets)) return false;
    return native_preview_copy_path(assets, out, cap);
}
extern "C" bool jce_editor_native_preview_resolve_asset(
    const char *relative, char *out, size_t cap)
{
    if (out && cap) out[0] = '\0';
    if (!relative || !relative[0] || !out || cap == 0) return false;
    const fs::path virtual_path = native_preview_utf8path(relative);
    if (virtual_path.is_absolute() || virtual_path.has_root_name()) return false;
    for (const auto &part : virtual_path)
        if (part == ".." || part == ".") return false;
    char root_utf8[2048];
    if (!jce_editor_native_preview_asset_root(root_utf8, sizeof root_utf8))
        return false;
    std::error_code ec;
    const fs::path root = fs::weakly_canonical(native_preview_utf8path(root_utf8), ec);
    if (ec) return false;
    const fs::path candidate = fs::weakly_canonical(root / virtual_path, ec);
    if (ec || !native_preview_within(root, candidate) ||
        !fs::is_regular_file(candidate, ec)) return false;
    return native_preview_copy_path(candidate, out, cap);
}
extern "C" bool jce_editor_native_preview_matches_target(const char *target)
{
    if (!target || !target[0] ||
        jce_fs_get_active_policy() == JCE_FS_ACTIVE_ISOLATED) return false;
    const JceProject *project = jce_editor_project_get();
    if (!project) return false;
    const char *actual = project->target_name && project->target_name[0]
                       ? project->target_name : project->name;
    return actual && strcmp(actual, target) == 0;
}
extern "C" bool jce_editor_native_preview_install(const JceEditorNativePreviewHooks *hooks)
{
    if (!hooks || s_project_native_installed) return false;
    /* Preserve the original linked-client ABI. A V1 consumer built against
     * the old header has no trailing extent pointer; never read past its
     * struct_size. A V2 consumer supplies the optional callback. */
    constexpr size_t kV1Size = offsetof(JceEditorNativePreviewHooks, scene_extent);
    const bool legacy = hooks->version == JCE_EDITOR_NATIVE_PREVIEW_LEGACY_VERSION &&
                        hooks->struct_size == kV1Size;
    const bool current = hooks->version == JCE_EDITOR_NATIVE_PREVIEW_VERSION &&
                         hooks->struct_size == sizeof(JceEditorNativePreviewHooks);
    if (!legacy && !current) return false;
    s_project_native_hooks = {};
    std::memcpy(&s_project_native_hooks, hooks, legacy ? kV1Size : sizeof(*hooks));
    s_project_native_installed = true;
    s_project_native_prev_down = false;
    s_project_native_hdr_reported = 0u;
    s_project_native_compose_failures = 0;
    s_project_native_compose_cooldown = 0;
    return true;
}
extern "C" void jce_editor_native_preview_uninstall(void)
{
    s_project_native_hooks = {};
    g.presentation_active = false;
    g.presentation_required = false;
    s_project_native_installed = false;
    s_project_native_prev_down = false;
    s_project_native_hdr_reported = 0u;
    s_project_native_compose_failures = 0;
    s_project_native_compose_cooldown = 0;
}
extern "C" JceSceneRenderer *jce_editor_native_preview_scene_renderer(void)
{
    return jce_editor_get_scene_renderer();
}
extern "C" JceCamera *jce_editor_native_preview_camera(void)
{
    return g.play_camera;
}
extern "C" bool jce_editor_native_preview_pointer(JceEditorNativePointer *out)
{
    if (!out) return false;
    *out = {};
    out->width = g.render_width;
    out->height = g.render_height;
    out->valid = g.ui_pointer.valid && g.play_camera;
    out->x = g.ui_pointer.x;
    out->y = g.ui_pointer.y;
    out->down = out->valid && g.ui_pointer.down;
    out->pressed = out->down && !s_project_native_prev_down;
    out->released = !out->down && s_project_native_prev_down;
    s_project_native_prev_down = out->down;
    return out->width > 0 && out->height > 0;
}

JceCameraDesc game_default_camera_desc_internal(void)
{
    JceCameraDesc desc = {};
    desc.mode       = JCE_CAMERA_PERSPECTIVE;
    desc.position   = jce_v3(0.0f, 1.7f, 6.0f);
    desc.target     = jce_v3(0.0f, 1.5f, 0.0f);
    desc.up         = jce_v3(0.0f, 1.0f, 0.0f);
    desc.fov_deg    = 60.0f;
    desc.near_plane = 0.05f;
    desc.far_plane  = 1000.0f;
    return desc;
}

/* The scene object and entity indices can be reused by both file loads and
 * Play rollback. History's existing session identity distinguishes a new
 * authoring scene while keeping rollback and free-preview navigation stable.
 * Resolve once per admitted scene, never every frame or on camera edits. */
void game_seed_preview_camera_internal(void)
{
    JceScene *scene = jce_state_get_scene();
    const uint64_t epoch = jce_state_history_identity_epoch();
    if (!g.camera || !scene || !epoch || g.preview_scene_epoch == epoch || jce_state_is_scene_loading())
        return;
    g.preview_scene_epoch = epoch;
    if (jce_scene_camera_apply_primary(scene, g.camera, nullptr) ==
        JCE_SCENE_CAMERA_RESOLVE_OK) {
        g.taa_prev_valid = false;
        g.camera_cut_pending = true;
    }
}

JceCamera *game_display_camera_internal(void)
{
    if (!g.play_camera) game_seed_preview_camera_internal();
    return g.play_camera ? g.play_camera : g.camera;
}

void game_reset_camera_internal(void)
{
    JceCamera *camera = game_display_camera_internal();
    if (!camera) return;
    jce_camera_set_position(camera, jce_v3(0.0f, 1.7f, 6.0f));
    jce_camera_set_target  (camera, jce_v3(0.0f, 1.5f, 0.0f));
    jce_camera_set_fov     (camera, 60.0f);
    jce_camera_set_near_far(camera, 0.05f, 1000.0f);
}

} /* anon namespace */

/* A NAMED FUNCTION WITH THE EXPLICIT CONVENTION, not a lambda.
 *
 * JceAutoCaptureFn carries JCE_CALL, which is `__cdecl` on Windows.  A
 * capture-less lambda converts to a function pointer with the compiler's
 * DEFAULT convention, and on x64 that happens to be the same -- so a lambda
 * would work here and silently not on x86, where __cdecl and the default
 * differ and the mismatch is a corrupted stack rather than a compile error.
 *
 * AND C LANGUAGE LINKAGE, which is the second half of the same point.
 * JceAutoCaptureFn is declared inside jce_renderer.h's JCE_EXTERN_C_BEGIN,
 * so it is a pointer to a C-LINKAGE function.  Assigning a C++-linkage one
 * to it is formally ill-formed -- every compiler in this tree accepts it,
 * which is exactly why it would go unnoticed until one did not.
 *
 * Declining is normal rather than a failure: no Game View panel means no
 * offscreen target, and the renderer then falls back to the backbuffer,
 * which is exactly what this editor did before the hook existed. */
extern "C" {
static bool JCE_CALL game_view_auto_capture(void *user, const char *path)
{
    (void)user;
    return jce_editor_game_render_screenshot(path, nullptr);
}
}

bool jce_editor_game_render_init(JceRenderer *renderer, JceWindow *window,
                                 const JcePakArchive *pak)
{
    if (g.initialized) return true;
    g.stats_frame_completed = false;
    if (!renderer) return false;

    g.renderer = renderer;
    g.window   = window;
    g.rml_pak  = pak;
    JceGfxCaps caps = jce_gfx_caps();
    g.homogeneous_depth = caps.homogeneous_depth;

    const JceCameraDesc desc = game_default_camera_desc_internal();
    g.camera = jce_camera_create(&desc);
    if (!g.camera) {
        LOG_WARN(LOG_TAG, "[init] failed to create game-view camera");
        return false;
    }

    g.bridge = jce_offscreen_target_create(renderer, GAME_VIEW_BASE);
    if (!g.bridge) {
        LOG_WARN(LOG_TAG, "[init] failed to create game-view offscreen target");
        jce_camera_destroy(g.camera);
        g.camera = nullptr;
        return false;
    }

    g.initialized = true;
    LOG_INFO(LOG_TAG, "[init] game view renderer ready (view id=%u)",
             (unsigned)GAME_VIEW_BASE);

    /* THE AUTOMATED CAPTURE (JCE_CAPTURE_FRAME) NOW PHOTOGRAPHS THE GAME
     * VIEW, not the backbuffer.
     *
     * The backbuffer in this process carries the ImGui layer, so an
     * automated capture of it contains the editor rather than the project --
     * and the profiler panel draws a CLOCK into it: measured, 53,089 of
     * 3,911,680 pixels differ between two runs of one input digest, every one
     * inside rows 1080..1526, with the rendered scene above byte-identical.
     * That band is why an editor-sourced run directory cannot be
     * byte-reproducible, and app.run says so in its result today.
     *
     * jce_editor_game_render_screenshot reads the texture the Game View
     * DISPLAYS -- postfx output when there is one, else the bridge's colour
     * attachment, with the y-flip that belongs to whichever it is.  That is
     * the distinction a framebuffer-index API could not express, and is why
     * this is a hook. */
    jce_renderer_set_auto_capture_hook(game_view_auto_capture, nullptr);

    /* ECS-UI Canvas renderer (Screen-Space Overlay over the game view). */
    g.ui_canvas = jce_ui_canvas_create(renderer, pak);
    if (!g.ui_canvas)
        LOG_WARN(LOG_TAG, "[init] failed to create UI canvas renderer");

    /* Create a dedicated PostFX pipeline for the game view so it can
     * apply the same effects as the scene view without conflicting on
     * bgfx view IDs.  Uses view IDs starting at GAME_VIEW_BASE +
     * JCE_VIEW_POST_BASE (= 100) — well clear of the scene view's range
     * (20-29) and of the editor overlay (50) and ImGui (250). */
    g.postfx = jce_postfx_create(jce_allocator_default(), 1, 1);
    if (g.postfx) {
        jce_postfx_set_view_base(g.postfx,
                                 (uint16_t)(GAME_VIEW_BASE +
                                     JCE_EDITOR_VP_POSTFX_BASE_OFFSET));
        if (pak) {
            jce_postfx_load_shaders(g.postfx, pak);
        }
    } else {
        LOG_WARN(LOG_TAG, "[init] failed to create game view PostFX pipeline");
    }

    /* Occlusion culler (Play / game-view): GPU-query two-pass coherence culling,
     * mirroring the scene-view (jce_editor_scene_render.cpp).  Activating it here
     * is what makes Play / shipped-equivalent rendering skip fully-hidden
     * geometry in a dense world (previously occlusion ran ONLY in the editor
     * scene-view).  Opt-IN via JCE_ENABLE_OCCLUSION=1 for A/B measurement and
     * as a safety hatch (mirrors JCE_DISABLE_WCACHE / JCE_STREAM_SYNC).  Degrades
     * silently to always-visible when hardware queries are unsupported. */
    if (!jce_editor_viewport_occlusion_enabled()) {
        LOG_INFO(LOG_TAG,
                 "[init] %s occlusion culling OFF (%s)", "game-view",
                 jce_editor_viewport_occlusion_forced_by_env()
                     ? "JCE_ENABLE_OCCLUSION=0"
                     : "off by default; enable with Preferences > Viewport > occlusion culling, or JCE_ENABLE_OCCLUSION=1");
    } else {
        /* Proxy view 253 — distinct from the scene-view culler's so both can
         * run in the same bgfx frame without clobbering each other. */
        g.occlusion_culler =
            jce_editor_viewport_create_occlusion_culler(
                renderer, JCE_VIEW_EDITOR_GAME_OCCLUSION);
        if (!g.occlusion_culler)
            LOG_WARN(LOG_TAG,
                     "[init] occlusion culler creation failed (game-view culling disabled)");
    }

    return true;
}

void jce_editor_game_render_reset_occlusion(void)
{
    /* See jce_editor_scene_render_reset_occlusion: the game-view culler is
     * keyed by entity id and must drop its slots whenever the ECS world is
     * recreated (Play-stop snapshot restore), or recreated entities inherit
     * dead cull verdicts and the query pool leaks across Play sessions. */
    if (g.occlusion_culler)
        jce_occlusion_culler_reset(g.occlusion_culler);
    /* The shared engine scene renderer's entity-keyed environment caches
     * (foliage/grass/water/canopies) go stale on the same trigger — see
     * jce_editor_scene_render_reset_occlusion.  Idempotent when the
     * scene-view reset already ran. */
    jce_scene_renderer_reset_entity_caches(jce_editor_get_scene_renderer());
}

void jce_editor_game_render_shutdown(void)
{
    g.stats_frame_completed = false;
    if (g.window) {
        jce_window_set_mouse_rect(g.window, 0, 0, 0, 0);
    }
    /* CLEAR THE HOOK FIRST, before anything it reads is destroyed.
     *
     * The renderer holds a pointer to game_view_auto_capture, which reads
     * g.bridge and g.postfx_output_tex.  A capture requested after this
     * function frees them would run the hook against a destroyed target --
     * and a hook that outlives its state does not fail loudly, it reads
     * whatever is at that address now. */
    jce_renderer_set_auto_capture_hook(nullptr, nullptr);

    if (g.mouse_captured && g.window) {
        jce_window_set_relative_mouse_mode(g.window, false);
        jce_window_set_mouse_grab(g.window, false);
        g.mouse_captured = false;
    }
    if (g.occlusion_culler) {
        jce_occlusion_culler_destroy(g.occlusion_culler);
        g.occlusion_culler = nullptr;
    }
    jce_editor_game_render_release_document_context();
    /* Native previews own no secondary PAK lease to release. */
    g.rml_pak = nullptr;
    if (g.ui_canvas) { jce_ui_canvas_destroy(g.ui_canvas); g.ui_canvas = nullptr; }
    if (g.presentation_bridge) {
        jce_offscreen_target_destroy(g.presentation_bridge);
        g.presentation_bridge = nullptr;
    }
    g.presentation_active = g.presentation_required = false;
    if (g.bridge) { jce_offscreen_target_destroy(g.bridge); g.bridge = nullptr; }
    jce_editor_game_render_end_play_camera();
    g.play_runtime = nullptr;
    if (g.camera) { jce_camera_destroy(g.camera); g.camera = nullptr; }
    if (g.postfx) { jce_postfx_destroy(g.postfx); g.postfx = nullptr; }
    g.postfx_output_tex = UINT16_MAX;
    g.renderer = nullptr;
    g.window   = nullptr;
    g.initialized = false;
}

/* Captured mouse-button bitmask (bit per button: 0=left,1=right,2=mid,...).
 * Tracked while the Game View holds FPS capture, because the editor's ImGui
 * event pump intentionally STOPS forwarding mouse buttons to ImGui during
 * capture ("clicks belong to the game", jce_editor.cpp).  Reading ImGui's
 * button state during Play would therefore stick: the button-up that ends the
 * capture-acquiring click arrives AFTER capture engaged and is swallowed, so
 * ImGui's MouseLeft stays down forever.  The game-view player-input gather
 * reads THIS (fed the up/down even during capture) instead of ImGui. */
static uint32_t s_captured_mouse_buttons = 0;

bool jce_editor_game_render_set_mouse_capture(bool capture)
{
    if (!capture) s_captured_mouse_buttons = 0; /* idempotent Stop release */
    if (!g.window) { g.mouse_captured = false; return false; }
    if (capture) {
        uint32_t flags = 0;
        /* Dock focus does not imply host input focus. Recheck even when the
         * previous frame captured, so a hidden or inactive host releases it. */
        capture = jce_window_get_flags(g.window, &flags) &&
                  (flags & JCE_WINDOW_INPUT_FOCUS) != 0 &&
                  (flags & (JCE_WINDOW_HIDDEN | JCE_WINDOW_MINIMIZED |
                            JCE_WINDOW_NOT_FOCUSABLE)) == 0;
    }
    if (capture == g.mouse_captured) return g.mouse_captured;
    jce_window_set_relative_mouse_mode(g.window, capture);
    /* Hard-grab so the cursor cannot escape the editor window even if the
     * relative-mouse mode is loosened by the OS during focus transitions. */
    jce_window_set_mouse_grab(g.window, capture);
    g.mouse_captured = capture;
    if (!capture) s_captured_mouse_buttons = 0;  /* never strand a held button across toggles */
    return g.mouse_captured;
}

bool jce_editor_game_render_is_mouse_captured(void)
{
    return g.mouse_captured;
}

bool jce_editor_game_render_prepare_document_input(JceScene *scene,
    const JceInput *input, const JceInputActions *actions)
{
    const bool profile = jce_perf_phase_enabled() != 0;
    const uint64_t phase_start = profile ? jce_time_perf_counter() : 0u;
    const auto &viewport = jce_editor_game_input_bridge_shared()->viewport;
    const bool replay_keyboard = g.play_runtime && input &&
        jce_input_snapshot_was_replayed(input);
    const JceInput *ui_input = viewport.visible &&
        (viewport.keyboard_focused || replay_keyboard) ? input : nullptr;
    auto &ui_diag = jce_editor_game_ui_diag_state();
    const bool diagnostic = jce_editor_game_ui_diag_sample_take(ui_diag,
        jce_editor_game_ui_diag_enabled(),false,ImGui::GetFrameCount());
    int diag_binding = -1, diag_held = 0;
    JceUITextComponent *diag_mailbox = nullptr;
    char diag_before[64] = {};
    if (diagnostic && scene && g.rml_overlay.ui) {
        for (int i = 0; i < g.rml_overlay.bind_count; ++i) {
            const auto &binding = g.rml_overlay.binds[i];
            if ((binding.kind != 7 && binding.kind != 8) || binding.key_code != ui_diag.key) continue;
            diag_binding = i; diag_held = binding.key_held ? 1 : 0;
            const JceEntity target = jce_scene_find_with_tag(scene,binding.tag);
            diag_mailbox = target ? jce_scene_get_ui_text(scene,target) : nullptr;
            if (diag_mailbox) snprintf(diag_before,sizeof diag_before,"%.63s",diag_mailbox->text);
            break;
        }
    }
    jce_rml_scene_overlay_prepare_input(&g.rml_overlay, scene, ui_input);
    g.document_blocked = jce_rml_scene_overlay_blocks_gameplay(
        &g.rml_overlay, scene, input, actions);
    if (g.document_blocked && g.mouse_captured)
        jce_editor_game_render_set_mouse_capture(false);
    if (diagnostic) {
        jce_log_write(JCE_LOG_LEVEL_INFO,"editor-input",__FILE__,__LINE__,
            "game_ui_diag prepare seq=%u frame=%d app_lost=%d visible=%d keyboard=%d ui_input=%d raw_esc_down=%d raw_esc_pressed=%d raw_m_down=%d raw_j_down=%d binding=%d held_before=%d held_after=%d mailbox=%d before=%s after=%.63s blocked=%d captured=%d",
            ui_diag.sequence,ImGui::GetFrameCount(),ImGui::GetIO().AppFocusLost ? 1 : 0,
            viewport.visible ? 1 : 0,viewport.keyboard_focused ? 1 : 0,ui_input ? 1 : 0,
            input && jce_input_key_down(input,JCE_KEY_ESCAPE) ? 1 : 0,
            input && jce_input_key_pressed(input,JCE_KEY_ESCAPE) ? 1 : 0,
            input && jce_input_key_down(input,JCE_KEY_M) ? 1 : 0,
            input && jce_input_key_down(input,JCE_KEY_J) ? 1 : 0,diag_binding,diag_held,
            diag_binding >= 0 && g.rml_overlay.binds[diag_binding].key_held ? 1 : 0,
            diag_mailbox ? 1 : 0,diag_before,diag_mailbox ? diag_mailbox->text : "",
            g.document_blocked ? 1 : 0,g.mouse_captured ? 1 : 0);
    }
    if (profile)
        jce_perf_phase_add("rml_input",jce_time_perf_to_ms(phase_start,jce_time_perf_counter()));
    return g.document_blocked;
}

bool jce_editor_game_render_has_virtual_camera(void)
{
    return g.play_runtime && g.virtual_camera_active;
}

bool jce_editor_game_render_document_wants_input(void)
{
    const bool profile = jce_perf_phase_enabled() != 0;
    const uint64_t phase_start = profile ? jce_time_perf_counter() : 0u;
    const bool wanted = g.document_blocked || jce_rml_scene_overlay_wants_input(
        &g.rml_overlay, jce_state_get_scene());
    if (profile)
        jce_perf_phase_add("rml_focus",jce_time_perf_to_ms(phase_start,jce_time_perf_counter()));
    return wanted;
}

bool jce_editor_game_render_document_owns_free_pointer(void)
{
    return !g.mouse_captured &&
        jce_rml_scene_overlay_has_modal_controls(&g.rml_overlay);
}

void jce_editor_game_render_set_ui_pointer(float x, float y,
                                           bool down, bool valid)
{
    g.ui_pointer.x     = x;
    g.ui_pointer.y     = y;
    g.ui_pointer.down  = down;
    g.ui_pointer.valid = valid;
}

/* Camera allocation participates in Play admission, independently of whether
 * the Game panel draws. Keeping the preview object untouched preserves its
 * complete projection, orthographic extent and rolled pose without a partial
 * snapshot built from getters. All calls run on the Editor owner thread. */
bool jce_editor_game_render_begin_play_camera(void)
{
    if (g.play_camera) return true;
    game_seed_preview_camera_internal();
    const JceCameraDesc desc = game_default_camera_desc_internal();
    JceCamera *camera = g.camera ? jce_camera_clone(g.camera)
                                 : jce_camera_create(&desc);
    if (!camera) {
        LOG_ERROR(LOG_TAG, "failed to create Play camera");
        return false;
    }
    g.play_camera = camera;
    g.camera_warning_result = JCE_SCENE_CAMERA_RESOLVE_OK;
    g.taa_prev_valid = false;
    g.camera_cut_pending = true;
    return true;
}

void jce_editor_game_render_end_play_camera(void)
{
    JceCamera *camera = g.play_camera;
    g.play_camera = nullptr;
    g.camera_warning_result = JCE_SCENE_CAMERA_RESOLVE_OK;
    if (camera) jce_camera_destroy(camera);
    g.taa_prev_valid = false;
    g.camera_cut_pending = true;
}

void jce_editor_game_render_release_document_context(void)
{
    /* Called on the owner thread before any borrowed scene or content mount
     * retires, even when the Game View is hidden or has never entered Play. */
    jce_rml_scene_overlay_close(&g.rml_overlay);
    g.document_blocked = false;
    g.rml_assets_root.clear();
    g.rml_content_epoch = 0;
    g.rml_fs_identity = 0;
    g.rml_isolated = false;
    g.rml_checked = false;
    g.ui_pointer = {};
}

/* Hand the game renderer the live Play-mode runtime (or NULL to detach on
 * stop).  While set, canvas UI events drained after the overlay render are
 * dispatched to its gameplay script VM (UIButton on_click / widget
 * on_value_changed / InputField on_submit).  Called by jce_editor_play.cpp. */
/* A snapshot, never a borrowed pointer. No filesystem parsing per GPU frame. */
void jce_editor_game_render_set_play_quality(const JceRenderSettings *quality)
{
    g.play_quality_valid = quality != nullptr;
    g.play_quality = quality ? *quality : JceRenderSettings{};
    if (quality)
        LOG_INFO(LOG_TAG, "[parity-quality] Game View Play shadow_quality=%d shadow=%d cascades=%d distance=%.2f",
                 quality->shadow_quality, quality->shadow_map_size,
                 quality->shadow_cascades, (double)quality->shadow_distance);
}

void jce_editor_game_render_set_play_runtime(JceRuntime *rt)
{
    if (g.play_runtime != rt || !rt) {
        /* Scene pointers and modal key edges never survive Stop/restart,
         * including when the viewport is hidden during the transition. */
        jce_editor_game_render_release_document_context();
        g.virtual_camera_active = false;
    }
    g.play_runtime = rt;
    if (!rt) jce_editor_game_render_set_play_quality(nullptr);
}

bool jce_editor_game_render_apply_cursor(void)
{
    return g.play_runtime && g.ui_pointer.valid &&
        jce_runtime_apply_cursor(g.play_runtime);
}

/* Forward a UTF-8 text-input chunk into the focused ECS-UI InputField.  The
 * Game View panel sources these from ImGui's per-frame character queue (its
 * natural event source, exactly like the pointer above) only while the panel
 * is hovered/focused in Play.  Fire-and-forget: a no-op when no field is
 * focused, and it never consumes events the rest of the editor needs. */
void jce_editor_game_render_text_input(const char *utf8)
{
    if (g.ui_canvas) jce_ui_canvas_text_input(g.ui_canvas, utf8);
}

/* Forward an editing key (JCE_KEY_*) into the focused InputField. */
void jce_editor_game_render_key_edit(int scancode, unsigned short mod)
{
    if (g.ui_canvas) jce_ui_canvas_key_edit(g.ui_canvas, scancode, (uint16_t)mod);
}

/* Forward a mouse-wheel delta into the ECS-UI ScrollView under the pointer.
 * Fire-and-forget (no-op when no scroll view is hovered). */
void jce_editor_game_render_scroll(float dx, float dy)
{
    if (g.ui_canvas) jce_ui_canvas_scroll(g.ui_canvas, dx, dy);
}

void jce_editor_game_render_warp_cursor(int x, int y)
{
    if (!g.window) return;
    jce_window_warp_mouse(g.window, x, y);
}

void jce_editor_game_render_set_cursor_rect(int x, int y, int w, int h)
{
    if (!g.window) return;
    jce_window_set_mouse_rect(g.window, x, y, w, h);
}

/* Accumulated relative mouse delta (pixels) coming from SDL_EVENT_MOUSE_MOTION
 * via the editor's main event handler.  Reads/writes happen on the same
 * thread (main loop), so a plain pair of floats is enough. */
static float s_mouse_dx_accum = 0.0f;
static float s_mouse_dy_accum = 0.0f;

void jce_editor_game_render_push_mouse_delta(float xrel, float yrel)
{
    if (!g.mouse_captured) return;  /* Only accumulate while in FPS capture. */
    s_mouse_dx_accum += xrel;
    s_mouse_dy_accum += yrel;
}

void jce_editor_game_render_consume_mouse_delta(float *dx, float *dy)
{
    if (dx) *dx = s_mouse_dx_accum;
    if (dy) *dy = s_mouse_dy_accum;
    s_mouse_dx_accum = 0.0f;
    s_mouse_dy_accum = 0.0f;
}

/* Captured mouse-button state (set from the editor event pump while the Game
 * View holds FPS capture; see s_captured_mouse_buttons).  btn: 0=left, 1=right,
 * 2=middle, 3=x1, 4=x2 (mirrors the ImGui button indices). */
void jce_editor_game_render_push_mouse_button(int btn, bool down)
{
    if (btn < 0 || btn > 31) return;
    if (down) s_captured_mouse_buttons |=  (1u << btn);
    else      s_captured_mouse_buttons &= ~(1u << btn);
}

bool jce_editor_game_render_mouse_button(int btn)
{
    if (btn < 0 || btn > 31) return false;
    return (s_captured_mouse_buttons & (1u << btn)) != 0;
}

JceCamera *jce_editor_game_render_get_camera(void)
{
    return game_display_camera_internal();
}

void jce_editor_game_render_reset_camera(void)
{
    game_reset_camera_internal();
}

uint16_t jce_editor_game_render_get_texture(void)
{
    if (!g.bridge || (g.presentation_required &&
                      (!g.presentation_active || !g.stats_frame_completed)))
        return UINT16_MAX;
    if (g.presentation_active)
        return jce_offscreen_target_get_color_texture(g.presentation_bridge);
    /* Return PostFX output when available (same as scene viewport). */
    if (g.postfx_output_tex != UINT16_MAX)
        return g.postfx_output_tex;
    return jce_offscreen_target_get_color_texture(g.bridge);
}

/* Below this in EITHER dimension the Game View panel is collapsed, not a view,
 * and its target is not a picture of anything.
 *
 * MEASURED, and it is why this constant exists rather than a bare `!= 0`.
 * The first version of the automated-capture hook tested only for zero, and
 * an `app.run` through the editor -- a hidden window, so the panel gets
 * whatever ImGui's minimum content region is -- captured a 16x16, 328-byte
 * PNG.  The run before the hook shipped captured 2560x1528 at 970 KB.  So the
 * hook replaced a full frame that had a clock in the bottom band with an image
 * containing nothing at all, which is strictly worse: the clock made the frame
 * non-reproducible, the 16x16 makes it non-evidence.
 *
 * NOTHING CAUGHT IT.  The capture was non-blank, written to the right path,
 * reported as a success, and app.run's own content guard returned
 * `has_content: null` with "guard could not run: sampled no pixels -- the crop
 * window is outside the image (16x16)" -- a guard that cannot run reports
 * neither pass nor fail, so the gate stayed green over a capture of nothing.
 * 64 is not a tuned number: it is an order of magnitude below any real panel
 * and an order of magnitude above the degenerate case that was observed. */
#define JCE_EDITOR_GAME_VIEW_MIN_CAPTURE_PX 64

/* How many renderer frames old the Game View's extent may be and still
 * describe the frame being captured.
 *
 * MEASURED AT 0, AND MY FIRST EXPLANATION FOR IT WAS WRONG.  I reasoned
 * that the capture site (jce_renderer.c:1954, inside jce_renderer_end_frame)
 * runs AFTER bgfx_frame() advances s_bgfx_frame_index at :1878, so the age
 * would always be at least 1 and a strict equality would decline every time.
 * Then I forced this constant to 0 and rebuilt: the capture still fired.
 * :1878 is the tail of jce_renderer_begin_frame -- the 2D/fallback path the
 * editor does not take.  The editor goes through begin_frame_3d, so the only
 * advance is at :2037, AFTER the capture.  Age is 0.
 *
 * 1, not 0, only so the 2D begin_frame path -- where the index does advance
 * once before end_frame -- is also covered.  Both numbers come from
 * measurement, not from taste.  A panel that has stopped drawing exceeds
 * this on the very next frame and then diverges without bound, so the window
 * separates one frame of pipeline from a dead panel by orders of magnitude. */
#define JCE_EDITOR_GAME_VIEW_EXTENT_MAX_AGE 1

bool jce_editor_game_render_screenshot(
    const char *path, JceEditorGameScreenshotFrame *frame)
{
    if (!g.initialized || !g.bridge || !path || !path[0] ||
        (g.presentation_required &&
         (!g.presentation_active || !g.stats_frame_completed)) ||
        g.render_width == 0 || g.render_height == 0) {
        return false;
    }
    if (g.render_width  < JCE_EDITOR_GAME_VIEW_MIN_CAPTURE_PX ||
        g.render_height < JCE_EDITOR_GAME_VIEW_MIN_CAPTURE_PX) {
        /* DECLINE, which is a normal answer: the caller falls back to the
         * backbuffer, and a backbuffer frame carrying the editor is at least
         * a photograph of something.  Logged because "the automated capture
         * quietly became the other path" is exactly the kind of change that
         * is invisible until someone compares two run directories. */
        LOG_INFO(LOG_TAG, "[capture] Game View is %ux%u -- below %d px, "
                          "declining so the capture falls back to the "
                          "backbuffer rather than photographing a collapsed "
                          "panel",
                 (unsigned)g.render_width, (unsigned)g.render_height,
                 JCE_EDITOR_GAME_VIEW_MIN_CAPTURE_PX);
        return false;
    }
    /* IS THE EXTENT ABOUT THE FRAME WE ARE CAPTURING?
     *
     * The size guard above catches a panel that has NEVER drawn at a usable
     * size.  It cannot catch the other half: a Game View that WAS in front,
     * wrote 1380x898 here, and is now the background tab.  ImGui::Begin
     * returns false for a background tab, so the panel body is skipped and
     * jce_editor_game_render_frame() stops being called -- and nothing clears
     * the extent.  The stale value is large, plausible, and describes a frame
     * nobody is drawing, so the capture would photograph a frozen target and
     * report success.  A stale-but-plausible reading and a live one are
     * indistinguishable by size; only the frame they belong to separates
     * them.
     *
     * THE WINDOW IS MEASURED, NOT GUESSED -- see
     * JCE_EDITOR_GAME_VIEW_EXTENT_MAX_AGE, whose comment records that the
     * observed age on the editor's path is 0 and that my first reasoning for
     * why it could not be 0 was wrong. */
    const uint32_t now = g.renderer ? jce_renderer_get_frame_index(g.renderer)
                                    : 0u;
    /* Unsigned: a wrapped or reordered counter must not read as "fresh". */
    const uint32_t age = (now >= g.extent_frame) ? (now - g.extent_frame)
                                                 : UINT32_MAX;
    if (!g.extent_written || age > JCE_EDITOR_GAME_VIEW_EXTENT_MAX_AGE) {
        LOG_INFO(LOG_TAG, "[capture] Game View extent is from frame %u, this "
                          "is frame %u (age %u > %d, written=%d) -- the panel "
                          "is not drawing, declining so the capture falls "
                          "back to the backbuffer rather than photographing a "
                          "frozen target",
                 (unsigned)g.extent_frame, (unsigned)now, (unsigned)age,
                 JCE_EDITOR_GAME_VIEW_EXTENT_MAX_AGE, (int)g.extent_written);
        return false;
    }

    JceOffscreenTarget *capture_target = g.presentation_active
        ? g.presentation_bridge : g.bridge;
    if (!jce_editor_viewport_screenshot_submit(
            capture_target, GAME_VIEW_BASE,
            g.presentation_active ? UINT16_MAX : g.postfx_output_tex,
            g.render_width, g.render_height, path,
            JCE_EDITOR_SCREENSHOT_GAME))
        return false;
    if (frame) {
        frame->source_frame = g.extent_frame;
        frame->submit_frame = now;
    }
    return true;
}

int jce_editor_game_render_capture_poll(void)
{
    return jce_editor_viewport_capture_poll(JCE_EDITOR_SCREENSHOT_GAME);
}

/* Dimensions are resolved by the shared pipeline extent owner before this
 * function. The panel maps ImGui points into these Canvas/FBO pixels and
 * publishes the same extent to Play before input or first script startup.
 * Never apply render_scale a second time here. */
void jce_editor_game_render_observation_begin(bool enabled)
{
    s_game_frame_observation.begin(enabled);
}

void jce_editor_game_render_observation_policy(uint32_t reason)
{
    s_game_frame_observation.policy(static_cast<JceEditorViewportPolicyReason>(reason));
}

void jce_editor_game_render_observation_request(uint32_t width, uint32_t height)
{
    s_game_frame_observation.request(width, height);
}

void jce_editor_game_render_observation_image(uint16_t texture)
{
    if (!s_game_frame_observation.enabled() || texture == UINT16_MAX) return;
    uint32_t allocated_width = 0, allocated_height = 0;
    JceOffscreenTarget *display = g.presentation_active
        ? g.presentation_bridge : g.bridge;
    const bool bridge_extent = jce_offscreen_target_get_extent(
        display, &allocated_width, &allocated_height);
    uint32_t display_width = 0, display_height = 0;
    if (texture == jce_offscreen_target_get_color_texture(display)) {
        if (bridge_extent) {
            display_width = allocated_width;
            display_height = allocated_height;
        }
    } else if (g.postfx && texture == g.postfx_output_tex) {
        JcePostFXOutputTarget output{};
        output.struct_size = sizeof(output);
        output.version = JCE_POSTFX_OUTPUT_TARGET_VERSION;
        if (jce_postfx_get_output_target(g.postfx, &output) &&
            output.kind == JCE_POSTFX_OUTPUT_OWNED && output.texture.idx == texture) {
            display_width = output.width;
            display_height = output.height;
        }
    }
    s_game_frame_observation.image(texture, allocated_width, allocated_height,
                                   display_width, display_height);
}

bool jce_editor_game_render_observation_copy(JceFrameViewportObservation *out)
{
    return s_game_frame_observation.copy(out);
}

bool jce_editor_game_render_get_committed_extent(uint32_t *width, uint32_t *height)
{
    if (width) *width = 0;
    if (height) *height = 0;
    if (!width || !height || !g.initialized || !g.renderer || !g.bridge ||
        !g.stats_frame_completed || !g.extent_written ||
        g.extent_frame != jce_renderer_get_frame_index(g.renderer))
        return false;
    return jce_offscreen_target_get_extent(
        g.presentation_active ? g.presentation_bridge : g.bridge, width, height);
}

void jce_editor_game_render_resolve_extent(uint32_t width, uint32_t height,
                                          uint32_t *out_w, uint32_t *out_h)
{
    /* V2 native compositors see the requested DISPLAY resolution, while
     * scene_extent independently chooses the scene texture pixel budget.
     * The stock path retains the existing Render Scale / GPU-tier policy. */
    if (s_project_native_installed && s_project_native_hooks.scene_extent) {
        if (out_w) *out_w = width;
        if (out_h) *out_h = height;
        return;
    }
    jce_render_pipeline_scene_extent(width, height, out_w, out_h);
}

void jce_editor_game_render_frame(uint32_t width, uint32_t height)
{
    g.stats_frame_completed = false;
    g.presentation_active = false;
    g.presentation_required = false;
    s_game_frame_observation.render_begin(width, height);
    JceEditorViewportRenderTrace render_trace("editor.game.render", "editor.game.render.reason",
        "editor.game.render.admitted");
    if (!g.initialized || !g.renderer) {
        s_game_frame_observation.refuse(JceEditorViewportRenderReason::Unavailable);
        render_trace.reason(JceEditorViewportRenderReason::Unavailable); return;
    }
    if (width == 0 || height == 0) {
        s_game_frame_observation.refuse(JceEditorViewportRenderReason::EmptyExtent);
        render_trace.reason(JceEditorViewportRenderReason::EmptyExtent); return;
    }

    /* THE size of the offscreen chain, asked once.  See the note above the
     * function: the panel size is for the ImGui image and nothing else. */
    const uint32_t output_w = width, output_h = height;
    uint32_t render_w = output_w, render_h = output_h;
    if (s_project_native_installed && s_project_native_hooks.scene_extent) {
        s_project_native_hooks.scene_extent(output_w, output_h,
                                            &render_w, &render_h);
        if (!render_w || !render_h || render_w > UINT16_MAX ||
            render_h > UINT16_MAX || output_w > UINT16_MAX ||
            output_h > UINT16_MAX) {
            LOG_ERROR(LOG_TAG, "native scene_extent returned invalid dimensions: "
                               "scene=%ux%u output=%ux%u",
                      (unsigned)render_w, (unsigned)render_h,
                      (unsigned)output_w, (unsigned)output_h);
            s_game_frame_observation.refuse(JceEditorViewportRenderReason::EmptyExtent);
            return;
        }
    }
    /* The HUD, pointer and screenshot target use OUTPUT coordinates, never
     * the scaled 3D scene texture coordinates. */
    g.render_width = static_cast<uint16_t>(output_w);
    g.render_height = static_cast<uint16_t>(output_h);
    g.presentation_required = render_w != output_w || render_h != output_h;
    if (std::getenv("JCE_LOG_SCENE_EXTENT")) {
        static uint32_t prev_rw=0, prev_rh=0, prev_ow=0, prev_oh=0;
        if (render_w != prev_rw || render_h != prev_rh ||
            output_w != prev_ow || output_h != prev_oh) {
            LOG_WARN(LOG_TAG, "parity scene extent: host=editor scene=%ux%u "
                              "output=%ux%u native=%d",
                     (unsigned)render_w, (unsigned)render_h,
                     (unsigned)output_w, (unsigned)output_h,
                     s_project_native_installed && s_project_native_hooks.compose ? 1 : 0);
            prev_rw=render_w; prev_rh=render_h;
            prev_ow=output_w; prev_oh=output_h;
        }
    }

    /* A modal impostor bake owns the frame's view ids (127..227), which is
     * inside this viewport's range under any base that fits in 256 views.
     * Yield rather than share: the panel shows its last frame for the two or
     * three frames a bake takes.  That is what an Unreal HLOD build and a
     * Unity lightmap bake do with the live viewport, and the alternative is
     * the failure this whole band of work exists to remove -- two owners on
     * one view id and one of them silently producing nothing.
     *
     * The bake is driven from the Inspector / the QA harness, not from here,
     * so skipping this render does not stall it. */
    if (jce_impostor_bake_in_flight()) {
        s_game_frame_observation.refuse(JceEditorViewportRenderReason::ImpostorBusy);
        render_trace.reason(JceEditorViewportRenderReason::ImpostorBusy); return;
    }
    /* ...and to a probe capture, for the same reason: it renders the scene
     * from a viewport base id while it runs. The admitted host pump drives it;
     * this viewport also yields on the pump's completion/failure frame. */
    if (jce_editor_scene_render_probe_busy()) {
        s_game_frame_observation.refuse(JceEditorViewportRenderReason::ProbeBusy);
        render_trace.reason(JceEditorViewportRenderReason::ProbeBusy); return;
    }

    /* Match Scene View: do not allocate geometry under pre-repair asset keys.
     * Scene polling and its loading overlay remain owned by the editor frame. */
    if (jce_state_is_scene_loading()) {
        s_game_frame_observation.refuse(JceEditorViewportRenderReason::SceneLoading);
        render_trace.reason(JceEditorViewportRenderReason::SceneLoading); return;
    }

    JceSceneRenderer *engine_sr = jce_editor_get_scene_renderer();
    JceScene         *scene     = jce_state_get_scene();
    const int play_state = (int)jce_state_get_play_state();
    const bool play_active = play_state == 1 || play_state == 2;
    JceCamera *camera = game_display_camera_internal();
    /* A failed/missing Play admission must never fall back to mutating preview. */
    if (!engine_sr || !scene || !camera || !g.bridge ||
        (play_active && !g.play_camera)) {
        s_game_frame_observation.refuse(JceEditorViewportRenderReason::MissingSceneOwner);
        render_trace.reason(JceEditorViewportRenderReason::MissingSceneOwner); return;
    }
    render_trace.admitted();
    const float frame_dt = jce_editor_play_render_delta();
    /* Module drawing is view work; init/update/exit belong to Play, which
     * continues when this viewport is hidden or clipped. */
    jce_editor_play_draw_module();

    /* WYSIWYG with the standalone runtime: during Play, if the scene has a
     * playable character (CharacterController → runtime player position), drive
     * the Game View camera with the SAME third-person follow as jce_default_main
     * (jce_camera_third_person_follow) instead of the free-fly debug camera, so
     * editor-Play and the shipped runtime frame the scene identically.  Falls
     * back to free-fly when not playing or the scene has no character. */
    bool has_player_follow = false;
    if (play_active && g.play_runtime) {
        jce_vec3 player_pos;
        if (jce_runtime_get_player_position(g.play_runtime, &player_pos)) {
            jce_camera_third_person_follow(camera, player_pos);
            has_player_follow = true;
        }
    }

    /* Resolve the authored scene camera after the Play runtime has stepped and
     * before matrices are built.  The panel used to evaluate it after this
     * render call, which made editor Play exactly one visual frame late. */
    if (play_active) {
        /* THE AUTHORED CAMERA FIRST, which nothing here used to apply.
         *
         * This block only ever asked the VCam system, so a scene whose view
         * is an ordinary authored Camera component -- no VirtualCamera
         * anywhere -- was rendered by Play from game_reset_camera_internal's
         * default: eye level at (0, 1.7, 6) looking at the origin, 60-degree
         * perspective.  The shipped game meanwhile called
         * jce_scene_camera_apply_primary() and used the camera the scene
         * authored.
         *
         * So the two halves rendered the same scene from two different
         * cameras, and the logic was IDENTICAL while doing it -- measured on
         * a top-down board game: the per-tick trace matched the shipped exe
         * tick for tick, and 99.989% of the pixels differed, because Play was
         * looking at the board edge-on from ground level.
         *
         * The VCam override below still wins, exactly as it does in the
         * runtime: authored pose first, virtual camera on top of it. */
        JceSceneCameraPose cpose;
        const JceSceneCameraResolveResult cres =
            jce_scene_camera_apply_primary(scene, camera, &cpose);
        JceVcamOutput output;
        bool has_vcam = false;
        jce_vcam_system_evaluate(scene, frame_dt, &output, &has_vcam);
        g.virtual_camera_active = has_vcam;
        if (has_vcam) {
            jce_camera_set_position(
                camera, jce_v3(output.position[0], output.position[1],
                                 output.position[2]));
            jce_camera_look_at(
                camera, jce_v3(output.target[0], output.target[1],
                                 output.target[2]));
            jce_camera_set_fov(camera, output.fov_deg);
        }
        /* Diagnose the final source, after all existing camera owners ran.
         * A VCam or an actual player follow resolves a missing primary. With
         * no source, retain the current pose (which may be preview navigation
         * or the previous resolved pose), not necessarily the default camera.
         * Recovery and Play lifetime boundaries re-arm this bounded warning. */
        const JceSceneCameraResolveResult unresolved =
            has_vcam || has_player_follow ? JCE_SCENE_CAMERA_RESOLVE_OK : cres;
        if (unresolved != JCE_SCENE_CAMERA_RESOLVE_OK &&
            unresolved != g.camera_warning_result) {
            const char *why =
                unresolved == JCE_SCENE_CAMERA_RESOLVE_NOT_FOUND
                    ? "no entity has a primary Camera"
                : unresolved == JCE_SCENE_CAMERA_RESOLVE_AMBIGUOUS
                    ? "more than one primary Camera"
                : unresolved == JCE_SCENE_CAMERA_RESOLVE_INVALID_POSE
                    ? "the primary Camera's transform is not a valid pose"
                    : "invalid argument";
            LOG_WARN(LOG_TAG,
                     "Play has no resolved camera source: %s; no active "
                     "VirtualCamera or player follow. Keeping the current "
                     "camera pose.", why);
        }
        g.camera_warning_result = unresolved;
    } else {
        g.virtual_camera_active = false;
        g.camera_warning_result = JCE_SCENE_CAMERA_RESOLVE_OK;
        jce_vcam_system_reset();
    }

    float aspect = (float)output_w / (float)output_h;
    jce_mat4 view = jce_camera_view(camera);
    jce_mat4 proj = jce_camera_proj(camera, aspect, g.homogeneous_depth);

    /* Camera.clearFlags, resolved ONCE here because both halves of the answer
     * are needed and they are needed at different moments: what the target
     * clears is decided by the prepare below, and whether the sky draws is
     * decided by the render config further down.  Resolving twice would let a
     * scene edit between the two land in one answer and not the other. */
    JceSceneCameraPose base_pose;
    memset(&base_pose, 0, sizeof base_pose);
    bool have_base_pose = false;
    {
        JceScene *cscene = jce_state_get_scene();
        if (cscene && jce_scene_camera_resolve_primary(cscene, &base_pose) ==
                          JCE_SCENE_CAMERA_RESOLVE_OK)
            have_base_pose = true;
    }
    bool base_keep_color = false, base_keep_depth = false;
    if (have_base_pose)
        jce_scene_camera_clear_keeps(base_pose.clear_mode,
                                     &base_keep_color, &base_keep_depth);

    /* ── TAA (game view) ──────────────────────────────────────────────
     * When r.taa is on, sub-pixel-jitter THIS view's colour-pass projection and
     * arm g.postfx's TAA resolve against per-object motion vectors produced by
     * the shared scene renderer's velocity pre-pass.  Jitter only the colour
     * pass; the motion vectors use the CLEAN (un-jittered) matrices. */
    /* TAA, on the SAME condition the shipped runtime uses.
     *
     * Between 2026-09-22 and this commit this was pinned off, because the
     * runtime could not resolve TAA at all: jce_scene_renderer_taa_begin_frame()
     * had exactly one caller in the tree and it was the editor's Scene view, so
     * this panel -- whose entire job is to show what the player will see -- was
     * showing a temporally anti-aliased image no build produced.  Measured then:
     * forcing it off on both sides took a static frame from 12.50% of pixels
     * differing to 2.98%.
     *
     * jce_default_main.inc.h now drives TAA the way jce_scene_renderer.h
     * documents, so r.taa is once more the right condition on both sides and
     * the pin is gone.  examples/snake_seven/parity.py asserts the two hosts
     * agree about it, so a future divergence is a named FAIL and not a pixel
     * count. */
    /* Native compositors replace the stock PostFX/TAA chain in the
     * shipped default-main host. Their Game View counterpart must
     * likewise not jitter the colour projection or request a
     * velocity buffer for a resolve that will not run. */
    const bool project_owns_postfx = play_active &&
        s_project_native_installed &&
        s_project_native_hooks.compose != nullptr &&
        s_project_native_compose_cooldown == 0 &&
        std::getenv("JCE_EDITOR_NATIVE_POSTFX_OFF") == nullptr;
    const bool game_taa_on =
        !project_owns_postfx &&
        jce_scene_renderer_taa_requested(engine_sr) &&
        jce_postfx_taa_supported();
    jce_mat4 color_proj = proj;
    if (game_taa_on && g.postfx) {
        jce_taa_advance(&g.taa_state, render_w, render_h);
        jce_taa_apply_jitter(&color_proj, g.taa_state.current_jitter);

        jce_mat4 view_proj = jce_m4_multiply(&proj, &view);
        jce_mat4 inv_vp    = jce_m4_inverse(&view_proj);
        jce_mat4 prev_vp   = g.taa_prev_valid
            ? jce_m4_multiply(&g.taa_prev_proj, &g.taa_prev_view)
            : view_proj;
        jce_postfx_set_taa_matrices(g.postfx, &inv_vp, &prev_vp);
        /* Authorable TAA tuning (0 = engine defaults: feedback 0.9, clamps 1.0). */
        float taa_fb = 0.9f, taa_lc = 1.0f, taa_mc = 1.0f;
        if (scene) {
            const JceSceneRenderingSettings *rs = jce_scene_get_rendering_settings(scene);
            if (rs) {
                if (rs->taa_feedback     > 0.0f) taa_fb = rs->taa_feedback;
                if (rs->taa_luma_clamp   > 0.0f) taa_lc = rs->taa_luma_clamp;
                if (rs->taa_motion_clamp > 0.0f) taa_mc = rs->taa_motion_clamp;
            }
        }
        /* A camera cut must not blend the previous camera's colour history.
         * Keep this pending across hidden/skipped views until an actual apply. */
        jce_postfx_set_taa(g.postfx, true,
            g.camera_cut_pending ? 0.0f : taa_fb, taa_lc, taa_mc);
        /* Request the shared renderer write a per-object/per-bone velocity
         * buffer this frame (the game view is the sole renderer when the Scene
         * tab is hidden; when both are visible the scene path's prev-state is
         * shared, a documented v1 limitation). */
        jce_scene_renderer_set_taa_velocity_enabled(engine_sr, true);
    } else if (g.postfx) {
        jce_postfx_set_taa(g.postfx, false, 0.9f, 1.0f, 1.0f);
    }

    /* The Game view renders at the SHIPPED resolution, not at the panel's:
     * jce_render_pipeline_scene_extent composes the authored render_scale with
     * the low-tier pixel budget exactly as the standalone runtime does, so a
     * designer dragging that slider sees what the player will see and the two
     * cannot disagree.  The Scene view deliberately does NOT do this -- its
     * picking and gizmos are calibrated to the panel, and Unity draws the same
     * line: URP's Render Scale applies to the Game view only.
     *
     * The texture is presented stretched to the panel either way, and the only
     * consumer of the recorded extent is the screenshot path, so a scaled
     * target changes no input mapping. */
    bool prepared_native_target = false;
    float native_linear_clear[4] = {};
    if (play_active && s_project_native_installed &&
        s_project_native_hooks.linear_clear &&
        s_project_native_hooks.linear_clear(native_linear_clear)) {
        prepared_native_target = jce_offscreen_target_prepare_keep_linear(
            g.bridge, static_cast<int>(render_w), static_cast<int>(render_h),
            view.raw[0], color_proj.raw[0], 0x000000FFu,
            native_linear_clear, base_keep_color, base_keep_depth,
            "EditorNativeLinearScene");
    } else {
        prepared_native_target = jce_offscreen_target_prepare_keep(
            g.bridge, static_cast<int>(render_w), static_cast<int>(render_h),
            view.raw[0], color_proj.raw[0],   /* jittered when game TAA on */
            /* THE SAME CLEAR COLOUR THE RUNTIME USES, not an editor tone.
             *
             * This was 0x202028FF -- a dark editor slate.  The shipped game
             * clears a scene camera's view to 0x000000FF
             * (jce_sr_camera_stack.c), so the Game View, whose entire job is
             * to show what the player will see, showed it on a different
             * background from the player's.
             *
             * Measured on a board that does not fill the frame: 23% of all
             * differing pixels between a Game View capture and the shipped
             * game's frame were this one colour, everywhere the scene does
             * not draw. */
            0x000000FFu,
            base_keep_color, base_keep_depth,
            "EditorGame");
    }
    if (!prepared_native_target) {
        s_game_frame_observation.refuse(JceEditorViewportRenderReason::TargetRefused);
        render_trace.reason(JceEditorViewportRenderReason::TargetRefused);
        return;
    }
    if (g.presentation_required) {
        if (!g.presentation_bridge) {
            /* The +51 view belongs to the post-compositor presentation pass;
             * it never overlaps the source scene's base or project passes. */
            g.presentation_bridge = jce_offscreen_target_create(
                g.renderer, (uint16_t)(GAME_VIEW_BASE +
                    JCE_EDITOR_VP_POSTFX_COMPOSITE_OFFSET));
        }
        if (!g.presentation_bridge || !jce_offscreen_target_prepare(
                g.presentation_bridge, output_w, output_h,
                view.raw[0], proj.raw[0], 0x000000FFu, "EditorGamePresentation")) {
            LOG_ERROR(LOG_TAG, "cannot allocate native full-resolution presentation target");
            s_game_frame_observation.refuse(JceEditorViewportRenderReason::TargetRefused);
            return;
        }
        g.presentation_active = true;
    }
    if (s_game_frame_observation.enabled()) {
        uint32_t allocated_w = 0, allocated_h = 0;
        (void)jce_offscreen_target_get_extent(
            g.presentation_active ? g.presentation_bridge : g.bridge,
            &allocated_w, &allocated_h);
        s_game_frame_observation.prepared(allocated_w, allocated_h);
    }
    g.render_width = static_cast<uint16_t>(output_w);
    g.render_height = static_cast<uint16_t>(output_h);
    /* Stamp the frame this extent belongs to.  Read by the screenshot path to
     * refuse an extent left behind by a panel that has stopped drawing. */
    g.extent_frame = g.renderer ? jce_renderer_get_frame_index(g.renderer) : 0u;
    g.extent_written = true;

    /* GPU-upload any completed async mesh/texture loads before the engine
     * renderer queries them this frame. Previously only the Scene View did
     * this (jce_editor_scene_render_frame), so a fresh launch with only the
     * Game View visible showed missing meshes/textures until you clicked the
     * Scene tab once. */
    jce_editor_scene_asset_cache_finalize();
    if (!jce_scene_renderer_prepare_resources(engine_sr, scene)) {
        s_game_frame_observation.refuse(JceEditorViewportRenderReason::ResourcesRefused);
        render_trace.reason(JceEditorViewportRenderReason::ResourcesRefused); return;
    }

    /* Same story, one step further along: the particle-descriptor and canvas
     * font roots are process-wide statics that only the Scene View was
     * setting. With just the Game View shown, *.particles.json never resolved
     * and every emitter came up empty -- an engine plume that burned in the
     * standalone runtime and not in the editor. Set them here too, from the
     * same project paths, so the Game View is self-sufficient. */
    {
        const bool isolated =
            jce_fs_get_active_policy() == JCE_FS_ACTIVE_ISOLATED;
        const JceProject *proj = jce_editor_project_get();
        const JceEditorSceneContentPaths paths =
            jce_editor_scene_content_paths(
                isolated,
                proj ? proj->project_root : nullptr,
                proj ? proj->source_assets : nullptr,
                proj ? proj->cooked_assets : nullptr,
                jce_editor_scene_content_root());
        const char *root = paths.particle_asset_root.empty()
                               ? nullptr
                               : paths.particle_asset_root.c_str();
        jce_scene_particles_set_asset_root(root);
        jce_ui_canvas_set_asset_root(root);
        jce_postfx_set_custom_asset_root(g.postfx, isolated ? nullptr : root);
        /* FullscreenEffect uses its own scene renderer shader directory;
         * PostFX/Custom above does not cover these ECS effect components. */
        jce_scene_renderer_set_project_shader_dir(
            engine_sr, isolated ? nullptr : root);
        /* The project's fallback face for any UIText with an empty fontPath.
         * It used to be reachable only from a project's own main(), so the
         * editor rendered such text in the engine's built-in font while the
         * shipped exe rendered it in the project's -- different outlines,
         * different advance widths, therefore different line breaks. */
        jce_ui_canvas_set_default_font(proj ? proj->ui_default_font : nullptr);
        jce_ui_canvas_set_font_fallbacks(proj ? proj->ui_font_fallbacks
                                            : nullptr);

        /* Optional DOCUMENT UI: projects opt in with assets/ui/hud.rml and
         * hud.bindings. Native RmlUi renders on the Game View FBO, sharing the
         * already-authoritative scene state (UIText/UIProgressBar values).
         * This remains editor-owned; no CK-specific code enters engine. */
        const std::string next_root = isolated ? std::string() : paths.particle_asset_root;
        JceFileSystem *const content_fs = isolated ? jce_fs_get_active() : nullptr;
        const uintptr_t next_fs_identity = reinterpret_cast<uintptr_t>(content_fs);
        const uint64_t next_epoch = jce_state_history_identity_epoch();
        if (g.rml_assets_root != next_root || g.rml_isolated != isolated ||
            g.rml_fs_identity != next_fs_identity || g.rml_content_epoch != next_epoch) {
            jce_editor_game_render_release_document_context();
            g.rml_assets_root = next_root;
            g.rml_isolated = isolated;
            g.rml_fs_identity = next_fs_identity;
            g.rml_content_epoch = next_epoch;
            g.rml_checked = false;
        }
        if (!g.rml_checked && (isolated || !g.rml_assets_root.empty())) {
            /* A miss/refusal is terminal for this admitted content identity.
             * Scene epoch also distinguishes reused FS addresses after swaps.
             * An opened isolated UI then borrows that fixed content source until
             * the explicit document-release hook returns before mount teardown. */
            g.rml_checked = true;
            uint64_t ndoc = 0, nmap = 0;
            void *rml = nullptr, *map = nullptr;
            bool present = false, refused = false, complete = isolated;
            if (isolated) {
                /* Archive-only avoids process-global PhysFS directories and
                 * host fallback. Both limits apply before decode/allocation. */
                const auto doc_result = jce_fs_read_pak_bounded(content_fs,
                    "ui/hud.rml", 1024u * 1024u, &rml, &ndoc);
                const auto map_result = jce_fs_read_pak_bounded(content_fs,
                    "ui/hud.bindings", 8192u, &map, &nmap);
                present = doc_result == JCE_FS_PAK_READ_OK || map_result == JCE_FS_PAK_READ_OK;
                refused = doc_result == JCE_FS_PAK_READ_FAILED ||
                    doc_result == JCE_FS_PAK_READ_OVER_LIMIT ||
                    map_result == JCE_FS_PAK_READ_FAILED || map_result == JCE_FS_PAK_READ_OVER_LIMIT;
            } else {
                const std::string doc_path = g.rml_assets_root + "/ui/hud.rml";
                const std::string map_path = g.rml_assets_root + "/ui/hud.bindings";
                const bool doc_exists = jce_fs_host_exists_file(doc_path.c_str());
                const bool map_exists = jce_fs_host_exists_file(map_path.c_str());
                present = doc_exists || map_exists;
                if (doc_exists && map_exists) {
                    uint64_t doc_total = 0, map_total = 0;
                    rml = jce_fs_host_read_capped(doc_path.c_str(), 1024u * 1024u + 1u, &ndoc, &doc_total);
                    map = jce_fs_host_read_capped(map_path.c_str(), 8193u, &nmap, &map_total);
                    complete = ndoc == doc_total && nmap == map_total;
                }
            }
            const bool loaded = complete && rml && map && ndoc <= 1024u * 1024u && nmap <= 8192u &&
                (isolated ? jce_rml_scene_overlay_open_with_fs(&g.rml_overlay,g.renderer,
                    (JcePakArchive *)g.rml_pak,content_fs,JCE_UI_CONTENT_PAK_ONLY,
                    (const char *)rml,(size_t)ndoc,(const char *)map,(size_t)nmap,output_w,output_h)
                : jce_rml_scene_overlay_open_with_host_root(&g.rml_overlay,g.renderer,
                    (JcePakArchive *)g.rml_pak,g.rml_assets_root.c_str(),
                    (const char *)rml,(size_t)ndoc,
                    (const char *)map,(size_t)nmap,output_w,output_h));
            if (loaded) {
                LOG_INFO(LOG_TAG,"[rml] scene document UI loaded from %s",
                         isolated ? "isolated content archive" : "project assets");
            } else if (present || refused) {
                LOG_WARN(LOG_TAG,"[rml] UI document/bindings refused in %s; check ui/hud.rml and ui/hud.bindings",
                         isolated ? "isolated content archive" : "project assets");
            }
            jce_fs_buffer_free(rml);
            jce_fs_buffer_free(map);
        }
    }

    /* Game view always uses the shipped "shaded" pipeline — no debug
     * wireframe overrides, all engine features (shadows, IBL, postfx)
     * enabled by default. */
    JceSceneRenderConfig cfg = jce_scene_render_config_default();
    cfg.view_mode = JCE_SCENE_VIEW_SHADED;
    /* The shipped default-main folds project-level quality into cfg BEFORE
     * the scene renderer consumes any per-scene values. Game View must use
     * the same order: quality shadow overrides are explicit code-level
     * inputs (including size/cascades/distance), not simply renderer state.
     * Scene View intentionally remains an authoring surface. */
    if (play_active && g.play_quality_valid) {
        const JceRenderSettings &quality = g.play_quality;
        if (quality.shadow_quality <= 0) cfg.draw_shadows = false;
        if (quality.shadow_map_size > 0 && quality.shadow_map_size <= UINT16_MAX)
            cfg.shadow_map_size = static_cast<uint16_t>(quality.shadow_map_size);
        if (quality.shadow_cascades > 0 && quality.shadow_cascades <= UINT8_MAX)
            cfg.csm_cascades = static_cast<uint8_t>(quality.shadow_cascades);
        if (quality.shadow_distance > 0.0f)
            cfg.shadow_distance = quality.shadow_distance;
    }

    /* Camera culling mask (Unity's Camera.cullingMask), from the scene's
     * authored primary camera -- the same source the shipped drop-in main
     * reads, so what Play shows is what the build renders.
     *
     * GAME VIEW ONLY.  It is deliberately NOT in
     * jce_editor_viewport_apply_shared_config, which the Scene View also
     * calls: hiding masked objects from the Scene View would make them
     * unselectable and un-editable, and Unity keeps them visible there.  That
     * is why this sits at the call site instead of the shared helper whose
     * comment otherwise demands both viewports agree.
     *
     * Re-resolved per frame rather than cached because the Inspector can
     * change the mask between frames and the designer expects to see it; the
     * scan is skipped entirely when no scene is open. */
    static JceSceneCameraPose s_overlay_pose[JCE_VIEW_SR_CAMERA_OVERLAY_MAX];
    static uint8_t             s_overlay_count = 0;
    {
        JceScene *gscene = jce_state_get_scene();
        cfg.camera_culling_mask = 0u;
        /* CAMERA STACKING.  Resolved BEFORE the base render because the count
         * decides the view ORDER: the overlay views have to be named ahead of
         * everything that reads the scene colour they draw into.  Re-resolved
         * per frame for the same reason the mask is -- the Inspector can add
         * an overlay between frames. */
        s_overlay_count = 0;
        if (gscene &&
            jce_scene_camera_resolve_stack(gscene, s_overlay_pose,
                                           JCE_VIEW_SR_CAMERA_OVERLAY_MAX,
                                           &s_overlay_count) !=
            JCE_SCENE_CAMERA_RESOLVE_OK)
            s_overlay_count = 0;   /* ambiguous / degenerate: draw the base alone */
        cfg.camera_overlay_count = s_overlay_count;
        if (have_base_pose) {
            {
                const JceSceneCameraPose &gpose = base_pose;
                cfg.camera_culling_mask = gpose.culling_mask;
                /* Camera.clearFlags, from the SAME resolve.  The Game View is
                 * the runtime-parity surface, so it answers this the way the
                 * shipped exe does; the Scene View keeps the Show > Skybox
                 * flag (jce_editor_scene_render.cpp), which is a viewing aid
                 * and not something the scene authored. */
                cfg.draw_skybox =
                    jce_scene_camera_clear_draws_skybox(gpose.clear_mode);
            }
        }
    }

    /* Bridge FBO, panel resolution, volumetric fog, SSR and GI — the plumbing
     * that must be identical on both editor render paths (see
     * jce_editor_viewport_common.h). */
    jce_editor_viewport_apply_shared_config(&cfg, g.bridge, render_w, render_h,
                                            jce_state_get_scene());

    cfg.viewport_id = 0;   /* Game viewport slot (Scene = 1): own TAA prev camera */

    /* The editor's Game View is meant to preview "what the player
     * would see", so always draw the skybox / sprites and never inject
     * the editor grid overlay. */
    cfg.on_after_sky    = nullptr;
    cfg.on_after_sky_ud = nullptr;

    /* Two-pass GPU-query occlusion culling (Play / game-view).  Mirrors the
     * scene-view: the renderer drives begin_frame / entity_visible / submit_query
     * internally from this pointer.  NULL when occlusion is disabled or
     * hardware queries are unsupported (always-visible fallback). */
    cfg.occlusion_culler = g.occlusion_culler;

    /* Ambient override from the editor Lighting panel — applied on both
     * viewports so panel changes reach whichever one renders. */
    jce_editor_viewport_apply_ambient_override(engine_sr);

    /* Focus-bounded entity collection ("draw distance"): only entities within
     * cull_radius (horizontal) of the play camera are collected, so every
     * downstream renderer pass becomes O(near) instead of O(all entities) —
     * what keeps a full-loaded big world playable in the Game View / Play.
     * Focus = the play (free-fly/FPS) camera position. */
    {
        jce_vec3 cam_pos = jce_camera_get_position(camera);
        cfg.cull_focus_enabled = true;
        cfg.cull_focus_x = cam_pos.x;
        cfg.cull_focus_y = cam_pos.y;
        cfg.cull_focus_z = cam_pos.z;
        cfg.cull_radius  = 900.0f;
    }

    uint16_t base = jce_offscreen_target_get_view_id(g.bridge);
    /* Pass real dt only while actually PLAYING — paused/stopped states
     * should freeze animation, matching Unity's Game View semantics. */
    float render_dt = (play_state == 1) ? frame_dt : 0.0f;
    /* Before the main render -- see the note in the Scene View. */
    jce_scene_renderer_render_planar_reflection(engine_sr, scene, camera,
                                                 render_dt);
    /* THE OVERLAY CAMERAS, SUBMITTED FIRST.  They are DRAWN last -- bgfx runs
     * views in the order the view-order pass set, and base+64..66 sit after the
     * base camera's whole run -- but they are SUBMITTED first, because each one
     * is a second scene render and whichever render runs last is the one whose
     * per-frame renderer state survives into the composites below.  Submitting
     * them after the base render left jce_editor_viewport_composite_fog_ssr and
     * the fullscreen-effect pass reading an overlay's state instead of the base
     * camera's: an overlay masked to an empty layer, clearing nothing and
     * drawing nothing, still moved 47% of the pixels around the silhouettes.
     * Same rule, same reason, as the planar reflection's "FIRST" note in the
     * shipped runtime.
     *
     * One reusable JceCamera: an overlay's pose is applied to it and consumed
     * inside the call, so there is no per-overlay lifetime. */
    if (s_overlay_count > 0) {
        static JceCamera *s_overlay_cam = nullptr;
        if (!s_overlay_cam) {
            JceCameraDesc d;
            memset(&d, 0, sizeof d);
            d.position = jce_v3(0.0f, 0.0f, 0.0f);
            d.target   = jce_v3(0.0f, 0.0f, -1.0f);
            d.up       = jce_v3(0.0f, 1.0f, 0.0f);
            d.fov_deg  = 60.0f;
            d.near_plane = 0.1f;
            d.far_plane  = 1000.0f;
            s_overlay_cam = jce_camera_create(&d);
        }
        for (uint8_t oi = 0; oi < s_overlay_count && s_overlay_cam; ++oi) {
            if (!jce_scene_camera_apply_pose(s_overlay_cam, &s_overlay_pose[oi]))
                continue;
            JceSceneRenderConfig ocfg = cfg;
            ocfg.camera_culling_mask = s_overlay_pose[oi].culling_mask;
            ocfg.camera_clear_mode   = s_overlay_pose[oi].clear_mode;
            jce_scene_renderer_render_camera_overlay(
                engine_sr, scene, s_overlay_cam, base, oi, render_dt, &ocfg);
        }
    }

    /* Native, depth-tested HDR effects (project particles, impact geometry,
     * weather overlays) are CAMERA-STACK overlays, not editor gizmos.
     * Match the shipping default_main host precisely: reserve the next named
     * scene-renderer camera-overlay slot AND increment camera_overlay_count
     * BEFORE jce_scene_renderer_render() installs its bgfx view remap.
     *
     * The old +29 slot was an unnamed FILLER in bgfx_set_view_order(). It
     * therefore ran after named camera overlays and after some scene-owned
     * passes; numeric view IDs are NOT execution order. The earlier +64
     * attempt was also wrong because it forgot to register that view in cfg,
     * leaving it to sort behind PostFX/present. Both paths drop native FX.
     *
     * The offscreen target retains colour/depth, so this stage contributes to
     * the linear scene BEFORE fullscreen effects and post-processing. */
    static_assert(JCE_VIEW_SR_CAMERA_OVERLAY_OFFSET +
                  JCE_VIEW_SR_CAMERA_OVERLAY_MAX <= JCE_VIEW_SR_WATER_CAUSTIC_OFFSET,
                  "native HDR must stay in the camera-overlay reservation");
    uint16_t project_hdr_view = UINT16_MAX;
    const bool skip_native_hdr = std::getenv("JCE_EDITOR_NATIVE_HDR_OFF") != nullptr;
    if (!skip_native_hdr && play_active && s_project_native_installed &&
        s_project_native_hooks.hdr_ready && s_project_native_hooks.hdr_draw) {
        if (!s_project_native_hooks.hdr_ready()) {
            if (!(s_project_native_hdr_reported & 1u)) {
                LOG_WARN(LOG_TAG, "%s", "project native HDR effect stage not ready");
                s_project_native_hdr_reported |= 1u;
            }
        } else if (cfg.camera_overlay_count >= JCE_VIEW_SR_CAMERA_OVERLAY_MAX) {
            if (!(s_project_native_hdr_reported & 2u)) {
                LOG_WARN(LOG_TAG, "%s", "project native HDR unavailable: camera overlay slots full");
                s_project_native_hdr_reported |= 2u;
            }
        } else {
            const uint16_t candidate = static_cast<uint16_t>(
                base + JCE_VIEW_SR_CAMERA_OVERLAY_OFFSET + cfg.camera_overlay_count);
            if (jce_offscreen_target_prepare_overlay_view(g.bridge, candidate,
                    view.raw[0], color_proj.raw[0], "EditorProjectHDR")) {
                project_hdr_view = candidate;
                ++cfg.camera_overlay_count; /* REQUIRED: installs the named bgfx view order. */
                if (!(s_project_native_hdr_reported & 4u)) {
                    LOG_INFO(LOG_TAG, "project native HDR stage submitted at view=%u", (unsigned)candidate);
                    s_project_native_hdr_reported |= 4u;
                }
            } else if (!(s_project_native_hdr_reported & 8u)) {
                LOG_WARN(LOG_TAG, "%s", "project native HDR target refused");
                s_project_native_hdr_reported |= 8u;
            }
        }
    }
    jce_scene_renderer_render(engine_sr, scene, camera, base,
                              render_dt, &cfg);
    /* Submission may occur now; the renderer's named overlay executes after
     * scene colour/depth and before all HDR fullscreen/postfx consumers. */
    if (project_hdr_view != UINT16_MAX)
        s_project_native_hooks.hdr_draw(project_hdr_view, g.rml_pak);

    /* Forensic occlusion KPI (JCE_KPI_OCCLUSION_LOG=1) for the GAME-view
     * offscreen path — parity with the scene-view log so a headless run can
     * confirm occlusion is live (occluded>0) in the game-view bridge FBO too. */
    {
        static int s_occ_log = -1;
        if (s_occ_log < 0)
            s_occ_log = (getenv("JCE_KPI_OCCLUSION_LOG") != nullptr) ? 1 : 0;
        if (s_occ_log) {
            static unsigned s_gocc_frame = 0;
            if ((s_gocc_frame++ % 60u) == 0u) {
                JceSceneOcclusionStats ocs = {};
                jce_scene_renderer_get_occlusion_stats(engine_sr, &ocs);
                LOG_INFO(LOG_TAG,
                    "[occ-kpi game] mode=%s tested=%u visible=%u occluded=%u "
                    "warm_up=%u no_result=%u", ocs.enabled ? "ON" : "OFF",
                    ocs.total, ocs.visible, ocs.occluded, ocs.warm_up,
                    ocs.no_result);
            }
        }
    }

    /* Composite volumetric fog (base+16) and SSR (base+19) back over the bridge
     * — same passes, same offsets as the scene view. */
    jce_editor_viewport_composite_fog_ssr(engine_sr, g.bridge, base,
                                          cfg.fog_enabled);
    jce_editor_viewport_apply_fullscreen_effects(
        engine_sr, scene, camera, g.bridge, base, 0,
        render_w, render_h, render_dt);

    /* ── PostFX ─────────────────────────────────────────────────────
     * Sync enabled flags and params from the shared scene renderer
     * pipeline so PostFX panel changes are reflected in the game view.
     * Uses the game view's OWN pipeline (different view IDs) to avoid
     * conflicts with the scene view applying PostFX in the same frame. */
    g.postfx_output_tex = UINT16_MAX;
    bool project_composed = false;
    bool project_compose_attempted = false;
    if (s_project_native_compose_cooldown)
        --s_project_native_compose_cooldown;
    else if (std::getenv("JCE_EDITOR_NATIVE_POSTFX_OFF") == nullptr &&
             play_active && s_project_native_installed && s_project_native_hooks.compose) {
        /* Native and stock PostFX ALTERNATE on the SAME viewport-owned band.
         * Both must run before +51 composite and +58 Canvas UI.  The old
         * 237..247 stage range ran after composite/UI, displaying stale or
         * uninitialized output (often a white Game View). */
        constexpr uint16_t kNativePassCount = 11u;
        static_assert(JCE_EDITOR_VP_POSTFX_BASE_OFFSET + kNativePassCount <=
                      JCE_EDITOR_VP_POSTFX_COMPOSITE_OFFSET,
                      "native project PostFX overlaps final composite");
        project_compose_attempted = true;
        JceEditorNativeComposeFrame cf = {};
        cf.color.idx = jce_offscreen_target_get_color_texture(g.bridge);
        cf.depth.idx = jce_offscreen_target_get_depth_texture(g.bridge);
        cf.camera = camera;
        cf.pak = g.rml_pak; /* Loose authored stages are resolved by shader loader. */
        cf.render_width = render_w; cf.render_height = render_h;
        cf.output_width = output_w; cf.output_height = output_h;
        cf.first_view = static_cast<uint16_t>(
            base + JCE_EDITOR_VP_POSTFX_BASE_OFFSET);
        cf.view_count = kNativePassCount;
        const JceTextureHandle out = s_project_native_hooks.compose(&cf);
        if (jce_gfx_texture_valid(out)) {
            g.postfx_output_tex = out.idx;
            project_composed = true;
            s_project_native_compose_failures = 0;
        } else {
            ++s_project_native_compose_failures;
            if (s_project_native_compose_failures == 1 ||
                s_project_native_compose_failures == 3)
                LOG_WARN(LOG_TAG,
                         "native composition failed (%u consecutive); stock PostFX fallback; "
                         "GPU parity NOT achieved", s_project_native_compose_failures);
            /* A failure on one frame must not hammer the same missing shader
             * again every frame. Retry after a bounded cooldown so a live
             * asset repair can recover without hiding the original error. */
            if (s_project_native_compose_failures >= 3)
                s_project_native_compose_cooldown = 120;
        }
    }
    /* A failed native compose may already have submitted GPU work. Do not
     * launch stock PostFX on the same view IDs in that frame: preserve the raw
     * scene bridge for this one frame, then use stock during the cooldown. */
    if (!project_composed && !project_compose_attempted && g.postfx) {
        JcePostFXPipeline *shared_pfx =
            jce_scene_renderer_get_postfx(engine_sr);
        if (shared_pfx) {
            /* Replay the shared pipeline's authorable look onto the game view's
             * own pipeline.  Single conversion — see
             * jce_editor_viewport_postfx_mirror for what it does and does NOT
             * copy (view base / chain size / TAA stay per-viewport). */
            jce_editor_viewport_postfx_mirror(g.postfx, shared_pfx);

                /* The "HDR target => force tone mapping" guard used to sit here.  It is
                 * gone on purpose, and NOT because it was in the wrong place.
                 *
                 * 2e5174e3 moved it after jce_scene_renderer_render so the
                 * renderer's per-frame rewrite of scene_rendering->postfx_enabled[]
                 * could no longer stomp it.  That made it live -- and live, it
                 * overrides what a scene explicitly authored.  Its own rationale
                 * was that an untonemapped HDR target reads washed out; bisected
                 * against real content, forcing it ON is what washes out:
                 *
                 *   caged_kingdom/graveyard, same camera, PNG size as a proxy
                 *     ec933eb8 (guard dead)  1,126,840 -> correct
                 *     2e5174e3 (guard live)  1,494,787 -> washed out
                 *
                 * and the split across projects is exactly postfx.tonemap:
                 * elemental_serenity and space author it TRUE (forcing it is a
                 * no-op there, and they always looked right), while caged_kingdom
                 * and street_demo author it FALSE and had their exposure and
                 * lights tuned that way.  A new scene defaults to false, which is
                 * why every newly created scene came up white too.
                 *
                 * Silently overriding an explicit authored value to protect
                 * against a hypothetical is the wrong trade: honour the scene.  A
                 * scene that wants tone mapping says so. */

            bool any_effect = jce_editor_viewport_postfx_any_effect(shared_pfx);

            /* TAA (game view): bind the shared renderer's per-object velocity
             * buffer as the motion source so animated/skinned geometry stops
             * ghosting, then ensure the chain runs even if TAA is the only
             * effect (TAA is not a JCE_POSTFX_COUNT effect, so any_effect may be
             * false). */
            if (game_taa_on) {
                JceTextureHandle vt = { UINT16_MAX };
                vt.idx = jce_scene_renderer_get_velocity_texture(engine_sr);
                jce_postfx_set_taa_motion_tex(g.postfx, vt);
            }

            if (any_effect || game_taa_on) {
                jce_postfx_resize(g.postfx, render_w, render_h);
                JceTextureHandle game_color = { UINT16_MAX };
                JceTextureHandle game_depth = { UINT16_MAX };
                game_color.idx = jce_offscreen_target_get_color_texture(g.bridge);
                game_depth.idx = jce_offscreen_target_get_depth_texture(g.bridge);
                if (jce_gfx_texture_valid(game_color)) {
                    jce_postfx_apply(g.postfx, game_color, game_depth);
                    g.camera_cut_pending = false;
                    JceTextureHandle out = jce_postfx_get_output(g.postfx);
                    if (jce_gfx_texture_valid(out))
                        g.postfx_output_tex = out.idx;
                }
            }
        }
    }

    /* Fold the tone-mapped PostFX output back into the bridge so the canvas UI
     * (drawn next) lands AFTER post-fx, matching the standalone game
     * pixel-for-pixel (modulo content). */
    /* Same declaration as the Scene View -- see the comment there. */
    jce_editor_viewport_claim_view_band("editor-game-view", GAME_VIEW_BASE);

    uint16_t postfx_ui_fb = UINT16_MAX;
    const bool physics_overlay_requested = jce_state_get_show_physics_debug() ||
        (jce_physics_debug_get_flags() & ~uint32_t(JCE_PHYS_DBG_WIREFRAME));
    bool postfx_overlay = false;
    bool postfx_composited = false;
    if (g.presentation_active) {
        /* Never compose a reduced scene or an RGBA8 native output back into
         * the reduced scene FBO: that discards the project's upsampling pass.
         * The presentation FBO gets the final output-size image and owns
         * subsequent UI + screenshot, like the shipping backbuffer. */
        const uint16_t src = g.postfx_output_tex != UINT16_MAX
            ? g.postfx_output_tex : jce_offscreen_target_get_color_texture(g.bridge);
        if (src == UINT16_MAX) {
            LOG_ERROR(LOG_TAG, "scene/native compositor produced no presentation texture");
            s_game_frame_observation.refuse(JceEditorViewportRenderReason::TargetRefused);
            return;
        }
        jce_offscreen_target_composite_texture(
            g.presentation_bridge,
            (uint16_t)(GAME_VIEW_BASE + JCE_EDITOR_VP_POSTFX_COMPOSITE_OFFSET),
            src, (uint16_t)output_w, (uint16_t)output_h,
            jce_renderer_origin_bottom_left());
        postfx_composited = true;
        g.postfx_output_tex = UINT16_MAX;
    } else {
        postfx_overlay = g.ui_canvas && jce_editor_game_postfx_overlay_target(
            g.bridge, g.postfx, g.postfx_output_tex, render_w, render_h,
            g.renderer, scene, physics_overlay_requested, &postfx_ui_fb);
        postfx_composited = !postfx_overlay && jce_editor_viewport_composite_postfx(
            g.bridge, GAME_VIEW_BASE, g.postfx_output_tex, render_w, render_h,
            g.renderer, scene, g.ui_canvas != nullptr, physics_overlay_requested);
        if (postfx_composited)
            g.postfx_output_tex = UINT16_MAX; /* bridge is now the final frame */
    }

    /* ── ECS-UI (Canvas) overlay ────────────────────────────────────
     * Draw Canvas/UIImage/UIText/UIButton on top of the rendered game
     * view, into the admitted current PostFX FBO or the bridge. With PostFX active
     * the overlay draws after the composite pass above (crisp, un-tonemapped
     * UI, matching the runtime); without PostFX it draws right after the
     * scene color (base) and fog composite (base+16). */
    if (g.ui_canvas && scene) {
        uint16_t ui_view = jce_editor_viewport_ui_overlay_view(GAME_VIEW_BASE,
                                                               postfx_composited);
        uint16_t ui_fb = postfx_overlay ? postfx_ui_fb
            : jce_offscreen_target_get_frame_buffer(
                g.presentation_active ? g.presentation_bridge : g.bridge);
        const JceUIPointer *ptr = g.ui_pointer.valid ? &g.ui_pointer : nullptr;
        /* render_w/render_h, not the panel size: the canvas is rasterised
         * INTO the admitted full-size target, so its logical extent must match or the
         * whole UI lands in a corner of a scaled target.
         *
         * This is the one place the Game view cannot match the shipped
         * runtime, and it is worth naming rather than discovering: the
         * standalone host draws the ECS-UI straight to the BACKBUFFER at
         * native resolution, precisely so text stays crisp while the scene
         * scales.  The editor presents through a single texture, so here the
         * UI shares the scene's resolution -- at render_scale below 1.0 the
         * Game view's text is softer than the player's will be. */
        const bool profile_canvas = jce_perf_phase_enabled() != 0;
        const uint64_t canvas_start = profile_canvas ? jce_time_perf_counter() : 0u;
        jce_ui_canvas_render(g.ui_canvas, scene, ui_view, ui_fb,
                             (float)output_w, (float)output_h, ptr, render_dt);
        /* Native consumer HUD: the same project-owned renderer and commands
         * as standalone, but with the Game View's UI view/orthographic frame. */
        if (play_active && s_project_native_installed && s_project_native_hooks.ui_draw) {
            /* JCE_PARITY_NATIVE_UI_V1: report the HOST callback admission,
             * not a claimed GPU draw. The user's module owns the actual HUD
             * and can decline to submit its own sprites. No project names. */
            if (std::getenv("JCE_LOG_NATIVE_UI")) {
                static unsigned s_ui_reports = 0u;
                if (s_ui_reports++ < 2u)
                    LOG_WARN(LOG_TAG,
                        "parity native ui: callback=1 view=%u framebuffer=%u "
                        "output=%ux%u presentation=%d (CPU only)",
                        (unsigned)ui_view, (unsigned)ui_fb,
                        (unsigned)output_w, (unsigned)output_h,
                        g.presentation_active ? 1 : 0);
            }
            s_project_native_hooks.ui_draw(ui_view, output_w, output_h);
        }
        if (profile_canvas)
            jce_perf_phase_add("game_canvas",jce_time_perf_to_ms(canvas_start,jce_time_perf_counter()));
        if (g.rml_overlay.ui) {
            jce_rml_scene_overlay_frame(&g.rml_overlay,scene,ui_view,
                output_w,output_h,render_dt,g.ui_pointer.valid,
                g.ui_pointer.x,g.ui_pointer.y,g.ui_pointer.down,
                jce_editor_game_input_bridge_shared()->viewport.focused && g.play_runtime
                    ? jce_editor_engine_input() : nullptr);
        }

        /* OS text-input follows InputField focus: start SDL text input only
         * when a field becomes focused, stop it when focus clears.  Toggle on
         * the edge so we don't spam the platform layer every frame. */
        if (g.window) {
            bool want = jce_ui_canvas_focused_input(g.ui_canvas) != 0;
            if (want != g.ui_text_input_on) {
                if (want) jce_window_start_text_input(g.window);
                else      jce_window_stop_text_input(g.window);
                g.ui_text_input_on = want;
            }
        }

        /* In-editor Play: drain the canvas UI events recorded this frame and
         * fire each widget's authored handler through the Play runtime's script
         * VM.  This is now LITERALLY the same code the shipped default-main app
         * loop runs (jce_runtime_dispatch_ui_events), not a second transcription
         * of the same four-channel list -- the two copies had already drifted
         * apart on which channels were gated on having a pointer.
         * Clean no-op in edit mode (play_runtime is nullptr); the canvas's
         * clear-on-read channels are still drained so nothing latches. */
        jce_runtime_dispatch_ui_events(g.play_runtime, g.ui_canvas, scene);
    }

    /* Physics debug wireframes (toggled via scene-view View menu). */
    /* Draw admitted native bodies, not authoring boxes or render bounds. */
    const bool show_physics_wireframe = jce_state_get_show_physics_debug();
    if (scene && physics_overlay_requested) {
        const bool profile_debug = jce_perf_phase_enabled() != 0;
        const uint64_t debug_start = profile_debug ? jce_time_perf_counter() : 0u;
        jce_vec3 physics_center{};
        const bool player_center = jce_editor_physics_debug_settings::player_center(g.play_runtime, physics_center);
        jce_editor_physics_overlay_draw(jce_editor_play_get_physics_world(),
            view, color_proj, base, g.renderer, show_physics_wireframe,
            g.physics_overlay_budget_warned,
            jce_editor_physics_debug_settings::radius(),
            jce_editor_physics_debug_settings::frustum(),
            jce_runtime_get_player_character(g.play_runtime), player_center ? &physics_center : nullptr);
        if (profile_debug)
            jce_perf_phase_add("game_physdbg",jce_time_perf_to_ms(debug_start,jce_time_perf_counter()));
    }

    /* TAA end-of-frame (game view): stash the UN-JITTERED camera for next
     * frame's reproject and disable TAA on g.postfx so it never leaks into a
     * later apply.  Mirrors jce_scene_renderer_taa_end_frame. */
    if (game_taa_on) {
        g.taa_prev_view  = view;
        g.taa_prev_proj  = proj;
        g.taa_prev_valid = true;
    } else {
        g.taa_prev_valid = false;
    }
    if (g.postfx)
        jce_postfx_set_taa(g.postfx, false, 0.9f, 1.0f, 1.0f);
    /* Clear the shared renderer's velocity request so it isn't reused by a
     * later scene/pick render this frame. */
    jce_scene_renderer_set_taa_velocity_enabled(engine_sr, false);
    s_game_frame_observation.completed();
    g.stats_frame_completed = true;
}

void jce_editor_game_render_set_module(const JceGameModule *mod)
{
    jce_editor_play_set_module(mod);
}

const JceGameModule *jce_editor_game_render_get_module(void)
{
    return jce_editor_play_get_module();
}
