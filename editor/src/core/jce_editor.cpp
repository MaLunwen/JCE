/*
 * jce_editor.cpp  Editor overlay module implementation.
 *
 * Manages the ImGui lifecycle, SDL3 input integration, and
 * coordinates the bgfx rendering backend.
 */

#include "jce_editor.h"
#include "jce_editor_document_launch.h"
#include "jce_editor_key_event.h"
#include "jce_editor_external_files.h"
#include "jce_editor_external_session.h"
#include "jce_editor_viewport_work.h"
#include "jce_editor_hotkey_diag.h"
#include "jce_editor_game_ui_diag.h"
#include "viewers/jce_file_viewer.h"

#include <cstdlib>
#include <cmath>
#include <cfloat>

#include <jce/middleware/llm/jce_llm.h>
#include <jce/os/core/jce_str.h>
#include <jce/os/core/jce_timer.h>
#include <jce/os/core/jce_perf_phase.h>

#include "gizmo/jce_gizmo.h"
#include "jce_editor_alloc.h"
#include "jce_editor_config.h"
#include "jce_editor_host_services.h"
#include "jce_editor_lan_discovery.h"
#include "jce_editor_game_input_bridge.h"
#include "jce_editor_project_state.h"
#include "jce_editor_project_context.h"
#include "jce_editor_project.h"
#include "jce_editor_scene_route.h"
#include "jce_editor_i18n.h"
#include "jce_editor_kpi_game_capture.h"
#include "jce_editor_screenshot_completion.h"
#include "jce_editor_toast.h"
#include "jce_editor_script_backends.h"
#include "ui/jce_editor_layout.h"
#include "ui/jce_editor_panels.h"
#include "jce_editor_state.h"
#include "ui/jce_editor_style.h"
#include "jce_project_settings.h"
#include <jce/ui/jce_imgui_renderer.h>
#include <jce/application/jce_screenshot.h>
#include <jce/renderer/jce_renderer.h>
#include "jce_build_manager.h"
#include "jce_cook_manager.h"
#include "jce_editor_recorder.h"
#include "jce_run_manager.h"
#include "jce_editor_operation_metrics.h"
#include "io/jce_editor_json_reveal.h"   /* JCE_DBG_VIEWJSON QA hook */
extern "C" {
#include <jce/middleware/scene/jce_scene.h>   /* JCE_DBG_MOVE QA hook */
}
#include "panels/jce_panel_assets_thumb.h"
#include "scene/jce_editor_game_render.h"
#include "scene/jce_editor_scene_render.h"   /* renderer/model accessors for impostor bake */
#include <jce/renderer/jce_impostor.h>
#include <jce/renderer/jce_scene_renderer.h>

extern "C" void jce_reflect_register_builtin(void);
/* jce_panel_static_batch.cpp -- the JCE_STATIC_BATCH_BAKE seam below. */
extern "C" void jce_editor_panel_static_batch_bake_now(void);
extern "C" void jce_hotkeys_init(void);
extern "C" void jce_editor_benchmark_run(int kind, int count);  /* Benchmark panel */
extern "C" void jce_workspace_init(void);
extern "C" void jce_editor_prefs_load_and_apply(void);
extern "C" int  jce_editor_prefs_autosave_interval_sec(void);
/* jce_panel_project_settings.cpp — per-project quality tier boot re-apply
 * (settings-persistence audit, gap #14). */
void jce_editor_quality_tier_boot_apply(void);
/* Existing project transaction; restore before loading any scene. */
bool set_current_project_root(const char *path);

#include <jce/tools/jce_imgui.hpp>
#include <stdio.h>
#include <string.h>

extern "C" {
#include <jce/os/core/jce_filesystem.h>
#include <jce/os/core/jce_log.h>
#include <jce/resource/jce_pak_loader.h>
#include <jce/os/core/jce_str.h>
#include <jce/os/platform/jce_clipboard.h>
#include <jce/os/platform/jce_cursor.h>
#include <jce/os/platform/jce_window.h>
#include <jce/renderer/jce_image.h>
#include <jce/renderer/jce_views.h>
}

#define LOG_TAG "editor"

/* ── Static state ──────────────────────────────────────────────────── */

static struct {
    bool        initialized;
    bool        active;         /* editor overlay visible? */
    bool        overview_diagnostics;
    bool        static_batch_bake_requested;
    int         overview_focus_frames;
    int         static_batch_bake_frames;
    uint64_t    last_time;      /* for delta-time computation */
    JceCursor  *cursors[ImGuiMouseCursor_COUNT];
    JceWindow  *window;         /* opaque engine window for text input API */
    bool        text_input_active;
    const JcePakArchive *pak;      /* stored for font rebuild */
    float       font_size;      /* current font size in pixels */

    char        frame_kpi_path[1024];
    uint32_t    frame_kpi_index;
    uint32_t    frame_kpi_limit;
    bool        frame_kpi_shot_done; /* JCE_KPI_SHOT one-shot guard */
    uint32_t    autoplay_frame;

    jce_editor_files::Session external_files;
    JceEditorScreenshotOwner screenshot;
    JceEditorScreenshotSlot screenshot_slot;
    float       autosave_accum;   /* seconds since last autosave tick */
} s_editor;

jce_editor_files::Session &jce_editor_files::session()
{
    return s_editor.external_files;
}

/* Launch-only presence selectors; the editor lifecycle owns their snapshots. */
static void editor_launch_diagnostics_begin(void)
{
    s_editor.overview_diagnostics = getenv("JCE_DBG_OVERVIEW") != nullptr;
    s_editor.static_batch_bake_requested = getenv("JCE_STATIC_BATCH_BAKE") != nullptr;
    s_editor.overview_focus_frames = 0;
    s_editor.static_batch_bake_frames = 0;
}

static void screenshot_poll_()
{
    jce_editor_screenshot_complete(s_editor.screenshot,
        [] { return jce_editor_screenshot_slot_poll(s_editor.screenshot_slot,
            JCE_EDITOR_SCREENSHOT_BACKBUFFER, [] { return jce_screenshot_poll(); }); },
        [](const JceEditorScreenshotOwner &request, int result) {
            if (result == 1) {
                LOG_INFO(LOG_TAG, "screenshot completed source=%u path=%s",
                         request.source, request.path);
                if (request.interactive)
                    jce_toast_success(jce_editor_i18n("toast.screenshot"), request.path);
            } else {
                LOG_ERROR(LOG_TAG, "screenshot write failed source=%u path=%s",
                          request.source, request.path);
                if (request.interactive)
                    jce_toast_error("%s", jce_editor_i18n("toast.screenshotFailed"));
            }
        });
}

bool jce_editor_request_screenshot(const char *path, bool interactive,
                                   unsigned source)
{
    const bool accepted = s_editor.initialized && jce_editor_screenshot_request(
        s_editor.screenshot, path, interactive, source,
        [](const char *destination) {
            return jce_editor_screenshot_slot_submit(s_editor.screenshot_slot,
                JCE_EDITOR_SCREENSHOT_BACKBUFFER, [destination] {
                    return jce_screenshot_save(destination, JCE_SCREENSHOT_PNG);
                });
        });
    if (accepted)
        LOG_INFO(LOG_TAG, "screenshot submitted source=%u path=%s", source, path);
    else {
        LOG_WARN(LOG_TAG, "screenshot request rejected source=%u", source);
        if (interactive)
            jce_toast_error("%s", jce_editor_i18n("toast.screenshotFailed"));
    }
    return accepted;
}

bool jce_editor_request_viewport_screenshot(unsigned owner, uint16_t texture,
    uint16_t view, uint16_t width, uint16_t height, const char *path, int yflip)
{
    if (!s_editor.initialized || (owner != JCE_EDITOR_SCREENSHOT_SCENE &&
                                 owner != JCE_EDITOR_SCREENSHOT_GAME)) return false;
    return jce_editor_screenshot_slot_submit(s_editor.screenshot_slot, owner,
        [=] { return jce_renderer_readback_capture_submit(
            texture, view, width, height, path, yflip); });
}

int jce_editor_viewport_capture_poll(unsigned owner)
{
    if (owner != JCE_EDITOR_SCREENSHOT_SCENE &&
        owner != JCE_EDITOR_SCREENSHOT_GAME) return -1;
    return jce_editor_screenshot_legacy_poll(s_editor.screenshot_slot, owner,
        [] { return jce_renderer_readback_capture_poll(); });
}

/* ── Key mapping (JCE → ImGui) ─────────────────────────────────────── */

static ImGuiKey jce_key_to_imgui_key(JceKey sc)
{
    switch (sc) {
    case JCE_KEY_TAB:          return ImGuiKey_Tab;
    case JCE_KEY_LEFT:         return ImGuiKey_LeftArrow;
    case JCE_KEY_RIGHT:        return ImGuiKey_RightArrow;
    case JCE_KEY_UP:           return ImGuiKey_UpArrow;
    case JCE_KEY_DOWN:         return ImGuiKey_DownArrow;
    case JCE_KEY_PAGEUP:       return ImGuiKey_PageUp;
    case JCE_KEY_PAGEDOWN:     return ImGuiKey_PageDown;
    case JCE_KEY_HOME:         return ImGuiKey_Home;
    case JCE_KEY_END:          return ImGuiKey_End;
    case JCE_KEY_INSERT:       return ImGuiKey_Insert;
    case JCE_KEY_DELETE:       return ImGuiKey_Delete;
    case JCE_KEY_BACKSPACE:    return ImGuiKey_Backspace;
    case JCE_KEY_SPACE:        return ImGuiKey_Space;
    case JCE_KEY_RETURN:       return ImGuiKey_Enter;
    case JCE_KEY_ESCAPE:       return ImGuiKey_Escape;
    case JCE_KEY_APOSTROPHE:   return ImGuiKey_Apostrophe;
    case JCE_KEY_COMMA:        return ImGuiKey_Comma;
    case JCE_KEY_MINUS:        return ImGuiKey_Minus;
    case JCE_KEY_PERIOD:       return ImGuiKey_Period;
    case JCE_KEY_SLASH:        return ImGuiKey_Slash;
    case JCE_KEY_SEMICOLON:    return ImGuiKey_Semicolon;
    case JCE_KEY_EQUALS:       return ImGuiKey_Equal;
    case JCE_KEY_LEFTBRACKET:  return ImGuiKey_LeftBracket;
    case JCE_KEY_BACKSLASH:    return ImGuiKey_Backslash;
    case JCE_KEY_RIGHTBRACKET: return ImGuiKey_RightBracket;
    case JCE_KEY_GRAVE:        return ImGuiKey_GraveAccent;
    case JCE_KEY_CAPSLOCK:     return ImGuiKey_CapsLock;
    case JCE_KEY_SCROLLLOCK:   return ImGuiKey_ScrollLock;
    case JCE_KEY_NUMLOCKCLEAR: return ImGuiKey_NumLock;
    case JCE_KEY_PRINTSCREEN:  return ImGuiKey_PrintScreen;
    case JCE_KEY_PAUSE:        return ImGuiKey_Pause;
    case JCE_KEY_LCTRL:        return ImGuiKey_LeftCtrl;
    case JCE_KEY_LSHIFT:       return ImGuiKey_LeftShift;
    case JCE_KEY_LALT:         return ImGuiKey_LeftAlt;
    case JCE_KEY_LGUI:         return ImGuiKey_LeftSuper;
    case JCE_KEY_RCTRL:        return ImGuiKey_RightCtrl;
    case JCE_KEY_RSHIFT:       return ImGuiKey_RightShift;
    case JCE_KEY_RALT:         return ImGuiKey_RightAlt;
    case JCE_KEY_RGUI:         return ImGuiKey_RightSuper;
    case JCE_KEY_KP_0:         return ImGuiKey_Keypad0;
    case JCE_KEY_KP_1:         return ImGuiKey_Keypad1;
    case JCE_KEY_KP_2:         return ImGuiKey_Keypad2;
    case JCE_KEY_KP_3:         return ImGuiKey_Keypad3;
    case JCE_KEY_KP_4:         return ImGuiKey_Keypad4;
    case JCE_KEY_KP_5:         return ImGuiKey_Keypad5;
    case JCE_KEY_KP_6:         return ImGuiKey_Keypad6;
    case JCE_KEY_KP_7:         return ImGuiKey_Keypad7;
    case JCE_KEY_KP_8:         return ImGuiKey_Keypad8;
    case JCE_KEY_KP_9:         return ImGuiKey_Keypad9;
    case JCE_KEY_KP_PERIOD:    return ImGuiKey_KeypadDecimal;
    case JCE_KEY_KP_DIVIDE:    return ImGuiKey_KeypadDivide;
    case JCE_KEY_KP_MULTIPLY:  return ImGuiKey_KeypadMultiply;
    case JCE_KEY_KP_MINUS:     return ImGuiKey_KeypadSubtract;
    case JCE_KEY_KP_PLUS:      return ImGuiKey_KeypadAdd;
    case JCE_KEY_KP_ENTER:     return ImGuiKey_KeypadEnter;
    case JCE_KEY_KP_EQUALS:    return ImGuiKey_KeypadEqual;
    case JCE_KEY_A: return ImGuiKey_A; case JCE_KEY_B: return ImGuiKey_B;
    case JCE_KEY_C: return ImGuiKey_C; case JCE_KEY_D: return ImGuiKey_D;
    case JCE_KEY_E: return ImGuiKey_E; case JCE_KEY_F: return ImGuiKey_F;
    case JCE_KEY_G: return ImGuiKey_G; case JCE_KEY_H: return ImGuiKey_H;
    case JCE_KEY_I: return ImGuiKey_I; case JCE_KEY_J: return ImGuiKey_J;
    case JCE_KEY_K: return ImGuiKey_K; case JCE_KEY_L: return ImGuiKey_L;
    case JCE_KEY_M: return ImGuiKey_M; case JCE_KEY_N: return ImGuiKey_N;
    case JCE_KEY_O: return ImGuiKey_O; case JCE_KEY_P: return ImGuiKey_P;
    case JCE_KEY_Q: return ImGuiKey_Q; case JCE_KEY_R: return ImGuiKey_R;
    case JCE_KEY_S: return ImGuiKey_S; case JCE_KEY_T: return ImGuiKey_T;
    case JCE_KEY_U: return ImGuiKey_U; case JCE_KEY_V: return ImGuiKey_V;
    case JCE_KEY_W: return ImGuiKey_W; case JCE_KEY_X: return ImGuiKey_X;
    case JCE_KEY_Y: return ImGuiKey_Y; case JCE_KEY_Z: return ImGuiKey_Z;
    case JCE_KEY_0: return ImGuiKey_0; case JCE_KEY_1: return ImGuiKey_1;
    case JCE_KEY_2: return ImGuiKey_2; case JCE_KEY_3: return ImGuiKey_3;
    case JCE_KEY_4: return ImGuiKey_4; case JCE_KEY_5: return ImGuiKey_5;
    case JCE_KEY_6: return ImGuiKey_6; case JCE_KEY_7: return ImGuiKey_7;
    case JCE_KEY_8: return ImGuiKey_8; case JCE_KEY_9: return ImGuiKey_9;
    case JCE_KEY_F1:  return ImGuiKey_F1;  case JCE_KEY_F2:  return ImGuiKey_F2;
    case JCE_KEY_F3:  return ImGuiKey_F3;  case JCE_KEY_F4:  return ImGuiKey_F4;
    case JCE_KEY_F5:  return ImGuiKey_F5;  case JCE_KEY_F6:  return ImGuiKey_F6;
    case JCE_KEY_F7:  return ImGuiKey_F7;  case JCE_KEY_F8:  return ImGuiKey_F8;
    case JCE_KEY_F9:  return ImGuiKey_F9;  case JCE_KEY_F10: return ImGuiKey_F10;
    case JCE_KEY_F11: return ImGuiKey_F11; case JCE_KEY_F12: return ImGuiKey_F12;
    default: return ImGuiKey_None;
    }
}

/* Shared scancode → ImGuiKey bridge.  JCE_KEY_* values ARE SDL scancodes
 * (see jce_keys.h), so the complete table above doubles as the editor's
 * single scancode translation map.  Panels that resolve authored
 * scancode bindings (e.g. the Input Manager's play-in-editor queries)
 * must call this instead of keeping their own table. */
extern "C" int jce_editor_scancode_to_imgui_key(int scancode)
{
    return (int)jce_key_to_imgui_key((JceKey)scancode);
}

/* ── Clipboard (JCE <-> ImGui) ────────────────────────────────────── */

static const char *clipboard_get(void *)
{
    return jce_clipboard_get_text();
}

static void clipboard_set(void *, const char *text)
{
    jce_clipboard_set_text(text);
}

/* ── Cursor mapping ────────────────────────────────────────────────── */

static void create_cursors(void)
{
    s_editor.cursors[ImGuiMouseCursor_Arrow]      = jce_cursor_create_system(JCE_CURSOR_ARROW);
    s_editor.cursors[ImGuiMouseCursor_TextInput]  = jce_cursor_create_system(JCE_CURSOR_TEXT);
    s_editor.cursors[ImGuiMouseCursor_ResizeAll]  = jce_cursor_create_system(JCE_CURSOR_MOVE);
    s_editor.cursors[ImGuiMouseCursor_ResizeNS]   = jce_cursor_create_system(JCE_CURSOR_NS_RESIZE);
    s_editor.cursors[ImGuiMouseCursor_ResizeEW]   = jce_cursor_create_system(JCE_CURSOR_EW_RESIZE);
    s_editor.cursors[ImGuiMouseCursor_ResizeNESW] = jce_cursor_create_system(JCE_CURSOR_NESW_RESIZE);
    s_editor.cursors[ImGuiMouseCursor_ResizeNWSE] = jce_cursor_create_system(JCE_CURSOR_NWSE_RESIZE);
    s_editor.cursors[ImGuiMouseCursor_Hand]       = jce_cursor_create_system(JCE_CURSOR_HAND);
    s_editor.cursors[ImGuiMouseCursor_NotAllowed] = jce_cursor_create_system(JCE_CURSOR_NOT_ALLOWED);
}

static void update_cursor(void)
{
    JceCursor *preview = jce_file_viewer_cursor_for_frame();
    ImGuiIO &io = ImGui::GetIO();
    if (io.ConfigFlags & ImGuiConfigFlags_NoMouseCursorChange)
        return;

    if (!io.MouseDrawCursor && !jce_editor_game_render_is_mouse_captured()
            && jce_editor_game_render_apply_cursor()) {
        jce_cursor_show(true);
        return;
    }
    ImGuiMouseCursor cursor = ImGui::GetMouseCursor();
    if (cursor == ImGuiMouseCursor_None || io.MouseDrawCursor) {
        jce_cursor_show(false);
    } else {
        JceCursor *c = s_editor.cursors[cursor]
            ? s_editor.cursors[cursor]
            : s_editor.cursors[ImGuiMouseCursor_Arrow];
        if (preview && cursor == ImGuiMouseCursor_Arrow
                && !jce_editor_game_render_is_mouse_captured()) c = preview;
        jce_cursor_set(c);
        jce_cursor_show(true);
    }
}

/* ── Public API ────────────────────────────────────────────────────── */

bool jce_editor_init(const JcePakArchive *pak, JceWindow *window)
{
    if (s_editor.initialized) return true;
    editor_launch_diagnostics_begin();

    /* Create ImGui context.
     * Route ImGui's IM_ALLOC/IM_FREE through the editor allocator (mimalloc-
     * backed, Tracy-tracked) BEFORE CreateContext so the context itself and
     * every subsequent ImGui allocation (including FontDataOwnedByAtlas
     * buffers freed by ImGui) flow through ED_MALLOC/ED_FREE. */
    IMGUI_CHECKVERSION();
    ImGui::SetAllocatorFunctions(
        [](size_t sz, void * /*ud*/) -> void * { return ED_MALLOC(sz); },
        [](void *p, void * /*ud*/) { ED_FREE(p); },
        nullptr);
    ImGui::CreateContext();

    ImGuiIO &io = ImGui::GetIO();
    io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;
    io.ConfigFlags |= ImGuiConfigFlags_DockingEnable;
    io.ConfigWindowsMoveFromTitleBarOnly = true;
    io.ConfigDragClickToInputText = true;  /* single-click on DragFloat enters text-input mode */

    /* Ensure .jce config dir exists, then let ImGui persist layout/docking
     * state there.  imgui.ini lives in the per-user config dir resolved by
     * jce_editor_dotjce_path (~/.jce via SDL HOME; CWD-relative .jce only
     * if HOME is unresolvable) alongside editor-preferences.json /
     * editor-session.json.  Static buffer: ImGui keeps the IniFilename
     * pointer for the program lifetime. */
    jce_editor_config_ensure_dir();
    static char s_imgui_ini[1024];
    jce_editor_dotjce_path("imgui.ini", s_imgui_ini, sizeof(s_imgui_ini));
    io.IniFilename = s_imgui_ini;
    io.IniSavingRate = 1.0f;

    /* Optional log-file sink for headless diagnosis (the editor is a windowed
     * app — stdout is detached). JCE_LOG_FILE=<path> mirrors all engine logs to
     * a file so automated capture runs can inspect scene-load / terrain / asset
     * warnings after the fact. */
    /* Not redundant with the identical block in jce_engine_create(): the
     * editor does not go through it, and the sink opens in append mode, so a
     * binary that somehow reaches both keeps every line. Delete neither. */
    {
        const char *log_file = getenv("JCE_LOG_FILE");
        if (log_file && log_file[0]) jce_log_set_file(log_file);
    }

    /* Script VMs for Play.  HERE, and not later, for two reasons that are
     * both about ordering: a scene's Script components are instantiated
     * inside jce_runtime_create(), so a language registered after the first
     * scene load is a language every entity has already been refused by; and
     * this sits just below the JCE_LOG_FILE sink so a headless run captures
     * the registration line and every refusal.
     * See editor/src/core/jce_editor_script_backends.cpp. */
    jce_editor_register_script_backends();

    /* Clipboard. */
    io.SetClipboardTextFn = clipboard_set;
    io.GetClipboardTextFn = clipboard_get;

    /* Display size (updated each frame). */
    uint32_t w, h;
    jce_window_get_size(window, &w, &h);
    io.DisplaySize = ImVec2((float)w, (float)h);
    io.DisplayFramebufferScale = ImVec2(1.0f, 1.0f);

    /* Apply JCE dark theme and load custom font. */
    jce_editor_setup_style();

    /* Load editor config once; reuse for theme, font, and scene restore. */
    JceEditorConfig ecfg = {};
    const bool have_ecfg = jce_editor_config_load(&ecfg);

    /* Apply persisted theme from editor config. setup_style applies the
       default dark theme; this overrides if the user previously chose
       Light/SSMS so the saved preference takes effect at startup. */
    if (have_ecfg) {
        jce_editor_apply_theme(jce_editor_theme_from_string(ecfg.theme));
    }

    /* Cursors. */
    create_cursors();

    /* bgfx renderer backend. */
    if (!jce_imgui_renderer_init(pak, JCE_VIEW_IMGUI)) {
        ImGui::DestroyContext();
        return false;
    }

    /* Load custom font (after bgfx backend is ready).  Bounds match the
     * canonical schema everywhere else: default 24 (jce_editor_config
     * defaults) and the Preferences UI range 12..32 — boot used to accept
     * 12..48 with a 14.0 fallback, silently disagreeing with both. */
    {
        float fs = (ecfg.font_size >= 12 && ecfg.font_size <= 32)
                       ? (float)ecfg.font_size : 24.0f;
        jce_editor_load_fonts(pak, fs,
                              ecfg.font_en_path, ecfg.font_zh_path);
        /* Use ImGui 1.92 FontScaleMain (not legacy FontGlobalScale)
         * so the value composes correctly with style.FontSizeBase. */
        ImGui::GetStyle().FontScaleMain = (ecfg.ui_scale > 0.1f) ? ecfg.ui_scale : 1.0f;
        ImGui::GetIO().FontGlobalScale = 1.0f;
        s_editor.pak       = pak;
        s_editor.font_size = fs;
    }

    /* i18n. */
    jce_editor_i18n_init(pak);

    /* Initialize editor state and panels.  If a valid last scene will be
     * restored just below, skip building the throwaway demo scene (it would
     * be destroyed milliseconds later) — keeps that churn off the
     * time-to-first-frame path. */
    /* JCE_SCENE=<path> forces loading a specific scene headless, bypassing the
     * last-scene restore — lets QA / profiling open any scene (e.g. a heavy
     * streaming world) without touching the user's editor config.  Falls back to
     * the normal last-scene restore when unset or the file is missing. */
    const char *env_scene = getenv("JCE_SCENE");
    const bool jce_route_explicit_scene = env_scene && env_scene[0];
    const bool jce_route_explicit_valid =
        jce_route_explicit_scene && jce_fs_host_exists_file(env_scene);
    if (jce_route_explicit_scene && !jce_route_explicit_valid)
        LOG_ERROR(LOG_TAG, "JCE_SCENE path is missing; refusing fallback: %s",
                  env_scene);
    /* Last-scene auto-restore honors Preferences > General > startup:
     * only "Last scene" (0) reopens it.  "Empty" and "Show picker" used
     * to reopen the last scene anyway — the pref only gated the Welcome
     * dialog, never this restore.  JCE_SCENE (QA/profiling) always wins. */
    const bool document_launch = jce_editor_document_launch_requested();
    const bool restore_last = !document_launch && have_ecfg && ecfg.startup_mode == 0;
    const char *restore_path =
        jce_route_explicit_scene
            ? (jce_route_explicit_valid ? env_scene : nullptr)
        : (restore_last && ecfg.last_scene_path[0] != '\0' &&
           jce_fs_host_exists_file(ecfg.last_scene_path))
            ? ecfg.last_scene_path
            : nullptr;
    /* JCE_STRESS_CUBES / JCE_STRESS_SKINNED force the built-in demo scene (which
     * spawns the stress grid) for headless performance/limits testing, bypassing
     * scene restore (otherwise the editor restores the last scene and the stress
     * entities are never rendered — e.g. it silently falls back to meadow). */
    const bool force_demo = (getenv("JCE_STRESS_CUBES") != NULL)
                         || (getenv("JCE_STRESS_SKINNED") != NULL);
    bool will_restore = !force_demo && (restore_path != NULL);
    const bool initial_will_restore = will_restore;
    jce_editor_state_init(/*with_demo_scene=*/!will_restore && (!document_launch || force_demo));
    jce_editor_panels_init();
    jce_run_manager_init();
    jce_build_manager_init();
    jce_cook_manager_init();
    jce_reflect_register_builtin();
    jce_hotkeys_init();
    jce_workspace_init();
    jce_editor_prefs_load_and_apply();
    jce_gizmo_init();

    /* A restored scene can live outside its authoring project, especially a
     * relocated Bundle. Bind the validated declared project through the same
     * transaction as Open Project, after state/VM owners exist and before any
     * scene is deserialized. Without an effective restore, startup preferences
     * and forced demo behavior remain unchanged. */
    if (!force_demo && (will_restore || restore_last) &&
        !jce_route_explicit_valid && have_ecfg && ecfg.last_project[0]) {
        char project_root[512];
        if (jce_editor_project_context_resolve(ecfg.last_project, project_root,
                                                sizeof(project_root))) {
            if (set_current_project_root(project_root)) {
                LOG_INFO(LOG_TAG, "restored authoring project '%s'", project_root);
            } else {
                LOG_ERROR(LOG_TAG, "authoring project restore refused: outgoing state is pending");
            }
        } else {
            LOG_WARN(LOG_TAG, "saved authoring project is unavailable: '%s'",
                     ecfg.last_project);
        }
    }

    /* JCE_PROJECT_SCENE_ROUTE_V2: reconcile cold-boot project/scene identity
     * AFTER the saved project has been admitted via its existing transaction,
     * and BEFORE deserializing the scene. The explicit JCE_SCENE override is
     * project-independent and must still win (or visibly fail). */
    char jce_route_startup_path[2048] = {};
    bool jce_route_has_startup = false;
    if (!force_demo && !jce_route_explicit_scene && restore_last &&
        have_ecfg && ecfg.last_project[0]) {
        char expected_root[512] = {};
        const char *current_root = jce_editor_current_project_root();
        const bool matching_project =
            jce_editor_project_context_resolve(ecfg.last_project,
                                               expected_root, sizeof(expected_root)) &&
            jce_editor_scene_route::same_absolute(current_root, expected_root);
        if (matching_project) {
            const JceProject *manifest = jce_editor_project_get();
            const char *source =
                (manifest && manifest->source_assets && manifest->source_assets[0])
                    ? manifest->source_assets : "assets";
            if (manifest && manifest->startup_scene && manifest->startup_scene[0]) {
                const std::string startup =
                    jce_editor_scene_route::startup_scene_path(
                        current_root, source, manifest->startup_scene);
                if (!startup.empty() &&
                    jce_fs_host_exists_file(startup.c_str()) &&
                    startup.size() < sizeof(jce_route_startup_path)) {
                    memcpy(jce_route_startup_path, startup.c_str(), startup.size() + 1);
                    jce_route_has_startup = true;
                }
            }
            if (!restore_path || !jce_editor_scene_route::project_scene(
                    current_root, source, restore_path)) {
                if (jce_route_has_startup) {
                    LOG_INFO(LOG_TAG,
                        "cold boot: stale/foreign last_scene; loading startup_scene %s",
                        jce_route_startup_path);
                    restore_path = jce_route_startup_path;
                    will_restore = true;
                } else {
                    LOG_ERROR(LOG_TAG,
                        "cold boot: last_scene unavailable/foreign and no valid "
                        "project startup_scene (no old scene will be opened)");
                    restore_path = nullptr;
                    will_restore = false;
                }
            }
        } else {
            LOG_ERROR(LOG_TAG,
                "cold boot: saved project could not be restored; refusing "
                "unrelated last_scene");
            restore_path = nullptr;
            will_restore = false;
        }
    }

    /* Pre-warm project settings cache so panels can use
     * jce_project_settings_current() without a per-panel disk read. */
    {
        JceProjectSettings ps;
        jce_project_settings_load(&ps);
        (void)ps; /* result already cached inside jce_project_settings_load */
    }

    /* Set window icon from embedded PAK. */
    {
        const JcePakAsset *icon = jce_pak_find(pak, "JCE_icon.png");
        if (icon) {
            void *buf = ED_MALLOC((size_t)icon->original_size);
            if (buf) {
                size_t sz = jce_pak_decompress(icon, buf,
                                           (size_t)icon->original_size);
                if (sz > 0) {
                    /* Decode through the image SERVICE, not in the platform
                     * layer: it is the single place that routes the
                     * libpng-hostile 16-bit-greyscale class away from
                     * SDL_image instead of overrunning the heap on it. */
                    int iw = 0, ih = 0;
                    uint8_t *px = jce_image_load_rgba8_from_memory(
                        buf, (uint64_t)sz, &iw, &ih);
                    if (px) {
                        jce_window_set_icon_rgba8(window, px, iw, ih);
                        jce_image_free_rgba8(px);
                    } else {
                        LOG_WARN(LOG_TAG, "editor icon failed to decode");
                    }
                }
                ED_FREE(buf);
            }
        } else {
            LOG_WARN(LOG_TAG, "JCE_icon.png not found in PAK");
        }
    }

    s_editor.last_time   = jce_time_perf_counter();
    s_editor.window      = window;
    s_editor.text_input_active = false;
    s_editor.autosave_accum = 0.0f;
    s_editor.frame_kpi_path[0] = '\0';
    s_editor.frame_kpi_index = 0;
    s_editor.frame_kpi_limit = 0;
    s_editor.frame_kpi_shot_done = false;
    s_editor.autoplay_frame = 0;

    jce_editor_game_input_bridge_reset(
        jce_editor_game_input_bridge_shared());
    jce_editor_kpi_game_capture_global_disable();
    {
        const char *shots = getenv("JCE_KPI_GAME_SHOTS");
        const char *size = getenv("JCE_KPI_GAME_CAPTURE_SIZE");
        if ((shots && shots[0]) || (size && size[0])) {
            char error[192] = {};
            if (!shots || !shots[0] ||
                !jce_editor_kpi_game_capture_global_configure(
                    shots, size, error, sizeof(error))) {
                LOG_ERROR(LOG_TAG, "Game View capture disabled: %s",
                          error[0] ? error :
                          "JCE_KPI_GAME_SHOTS is required");
                jce_editor_kpi_game_capture_global_disable();
            } else {
                LOG_INFO(LOG_TAG,
                         "Game View capture enabled");
            }
        }
    }

    /* JCE_KPI_DRAW_LOG, and it used to be JCE_KPI_FRAME_LOG -- which the ENGINE
     * already owned.
     *
     * Two writers, two schemas, ONE path.  jce_engine.c opens that variable
     * with "w" for its all-phase table (frame_index,phase,ms), which
     * tools/frame_budget.py parses; this one truncated the same file and wrote
     * frame_index,frame_ms,num_draw.  In the editor BOTH run, so whichever
     * initialised last owned the file and the other's rows were simply gone --
     * and neither said anything, because each was writing successfully.
     * Measured: asking for a draw-call capture produced a 37,000-line phase
     * table with no num_draw column anywhere in it.
     *
     * The engine keeps the name its tracked consumer uses.  This one is renamed
     * for what it actually carries. */
    const char *frame_kpi_path = getenv("JCE_KPI_DRAW_LOG");
    if (frame_kpi_path && frame_kpi_path[0]) {
        /* Truncate then write CSV header. */
        /* THE SCENE'S OWN SUBMIT COUNT, beside the frame-wide one.
         *
         * num_draw is bgfx's whole-frame numDraw, and in the EDITOR that is
         * dominated by the editor itself: MEASURED, it reads 43 for a scene
         * of 10 props and 43 for the same scene with 40, so it cannot answer
         * a question about the scene at all.  rq_commands / rq_submits come
         * from jce_scene_renderer_get_rq_stats -- the render queue's own
         * commands in and bgfx_submit calls out -- which is the number a
         * batching change moves. */
        static const char hdr[] = "frame_index,frame_ms,num_draw,rq_commands,rq_submits,rq_enabled,"
            "cull_total,cull_visible,cull_disabled,gpu_stats_available\n";
        if (jce_fs_host_write_all(frame_kpi_path, hdr, sizeof(hdr) - 1)) {
            jce_strlcpy(s_editor.frame_kpi_path, frame_kpi_path,
                        sizeof(s_editor.frame_kpi_path));
            const char *frame_count = getenv("JCE_KPI_DRAW_COUNT");
            if (frame_count && frame_count[0]) {
                const int parsed = atoi(frame_count);
                if (parsed > 0) s_editor.frame_kpi_limit = (uint32_t)parsed;
            }
            LOG_INFO(LOG_TAG, "draw-call KPI capture enabled "
                              "(JCE_KPI_DRAW_LOG) -> %s", frame_kpi_path);
        } else {
            LOG_WARN(LOG_TAG, "failed to open draw-call KPI log: %s",
                     frame_kpi_path);
        }
    }

    s_editor.active      = true;
    s_editor.initialized = true;

    /* Auto-restore last opened scene.  We skipped the demo scene above when
     * will_restore was true; if the restore unexpectedly fails, fall back to
     * the default scene so the editor never opens to a blank state.
     *
     * Use the frame-sliced opener so a very large scene (e.g. street_demo's
     * ~17.5k-entity world) does NOT block the editor's first frame: it parses
     * up front, then creates entities in chunks across the first frames while
     * a "Loading scene…" overlay keeps the window responsive.  Small scenes
     * complete synchronously inside this call (no overlay). */
    if (will_restore) {
        /* Explicit maintenance setup only: UI operation measurements start
         * after the existing synchronous opener finishes, never on a partly
         * loaded scene. Interactive startup keeps the time-sliced path. */
        const char *sync = getenv("JCE_DBG_SCENE_LOAD_SYNC");
        const bool load_sync = sync && strcmp(sync, "1") == 0;
        bool loaded = load_sync ? jce_state_load_scene_file(restore_path)
                                : jce_state_load_scene_file_async(restore_path);
        if (!loaded && !jce_route_explicit_scene && jce_route_has_startup &&
            !jce_editor_scene_route::same_absolute(restore_path,
                                                    jce_route_startup_path)) {
            LOG_WARN(LOG_TAG,
                     "cold boot: last_scene failed to load; retrying startup_scene %s",
                     jce_route_startup_path);
            loaded = load_sync ? jce_state_load_scene_file(jce_route_startup_path)
                               : jce_state_load_scene_file_async(jce_route_startup_path);
        }
        if (!loaded) {
            LOG_ERROR(LOG_TAG, "cold boot: scene load failed; using default scene");
            jce_state_new_default_scene();
        }
    } else if (initial_will_restore) {
        /* The initial scene restore was vetoed by project admission; state
         * init intentionally skipped creating a demo. Restore the normal
         * default instead of leaving a half-initialized empty viewport. */
        jce_state_new_default_scene();
    }

    return true;
}

void jce_editor_shutdown(void)
{
    if (!s_editor.initialized) { jce_editor_external_clear(); return; }

    /* Closing the observer does not certify an unfinished backend write. */
    s_editor.screenshot.interactive = false;
    jce_renderer_readback_capture_flush();
    screenshot_poll_();
    if (s_editor.screenshot.active) {
        LOG_WARN(LOG_TAG, "screenshot observer closed unresolved source=%u path=%s",
                 s_editor.screenshot.source, s_editor.screenshot.path);
        s_editor.screenshot.active = false;
    }

    if (s_editor.text_input_active && s_editor.window) {
        if (!jce_window_stop_text_input(s_editor.window)) {
            LOG_WARN(LOG_TAG, "jce_window_stop_text_input failed during shutdown");
        }
        s_editor.text_input_active = false;
    }

    if (ImGui::GetCurrentContext()) {
        ImGuiIO &io = ImGui::GetIO();
        if (io.IniFilename && io.IniFilename[0])
            ImGui::SaveIniSettingsToDisk(io.IniFilename);
    }

    /* Flush any config changes still inside the debounce window. */
    jce_editor_config_flush_now();
    if (!jce_editor_pstate_flush_now())
        LOG_ERROR(LOG_TAG, "shutdown continues with unpublished project editor state");

    jce_gizmo_shutdown();
    jce_cook_manager_shutdown();
    jce_build_manager_shutdown();
    jce_run_manager_shutdown();
    /* Kill any language-model request still in flight.  Without this the child
     * outlives the editor as an orphan holding a pipe nobody drains -- the
     * same class of leak jce_run_manager_shutdown exists to prevent. */
    jce_llm_shutdown();
    jce_editor_panels_shutdown();
    jce_thumb_shutdown();
    jce_editor_state_shutdown();
    jce_editor_script_modules_reload(nullptr);
    jce_editor_i18n_shutdown();
    jce_imgui_renderer_shutdown();

    jce_editor_game_input_bridge_reset(
        jce_editor_game_input_bridge_shared());
    jce_editor_kpi_game_capture_global_disable();

    s_editor.frame_kpi_path[0] = '\0';

    for (int i = 0; i < ImGuiMouseCursor_COUNT; i++) {
        if (s_editor.cursors[i]) {
            jce_cursor_destroy(s_editor.cursors[i]);
            s_editor.cursors[i] = NULL;
        }
    }

    ImGui::DestroyContext();
    s_editor = {};

    LOG_INFO(LOG_TAG, "editor shutdown");
}

bool jce_editor_process_event(const JceEvent *event)
{
    if (jce_editor_hotkey_diag_enabled() &&
        (event->type == JCE_EVENT_KEY_DOWN || event->type == JCE_EVENT_KEY_UP)) {
        jce_editor_hotkey_diag_event(*event, (int)jce_key_to_imgui_key(event->key.scancode),
            ImGui::GetCurrentContext() ? ImGui::GetFrameCount() : -1,
            s_editor.initialized, s_editor.active);
    }
    if (!s_editor.initialized) return false;

    ImGuiIO &io = ImGui::GetIO();

    if (!s_editor.active) return false;

    if (jce_editor_external_event(*event, s_editor.window)) return true;

    jce_editor_game_input_bridge_handle_event(
        jce_editor_game_input_bridge_shared(), event);

    if (jce_editor_game_ui_diag_enabled()) {
        const bool key_event = event->type == JCE_EVENT_KEY_DOWN || event->type == JCE_EVENT_KEY_UP;
        const bool relevant_key = key_event && (event->key.scancode == JCE_KEY_ESCAPE ||
            event->key.scancode == JCE_KEY_M || event->key.scancode == JCE_KEY_J);
        const bool focus_event = event->type == JCE_EVENT_WINDOW_FOCUS_LOST ||
                                 event->type == JCE_EVENT_WINDOW_FOCUS_GAINED;
        auto &diag = jce_editor_game_ui_diag_state();
        const int frame = ImGui::GetFrameCount();
        if ((relevant_key || focus_event) && jce_editor_game_ui_diag_event_take(
                diag, true, frame, relevant_key ? (int)event->key.scancode : 0)) {
            const auto &v = jce_editor_game_input_bridge_shared()->viewport;
            jce_log_write(JCE_LOG_LEVEL_INFO,"editor-input",__FILE__,__LINE__,
                "game_ui_diag raw seq=%u frame=%d type=%d key=%d down=%d app_lost=%d visible=%d keyboard=%d pointer_focus=%d captured=%d",
                diag.sequence,frame,(int)event->type,diag.key,
                event->type == JCE_EVENT_KEY_DOWN ? 1 : 0,io.AppFocusLost ? 1 : 0,
                v.visible ? 1 : 0,v.keyboard_focused ? 1 : 0,v.focused ? 1 : 0,v.captured ? 1 : 0);
        }
    }

    /* When the Game View has captured the cursor (FPS-look mode using SDL
     * relative-mouse-mode), the OS still emits absolute MOUSE_MOTION events
     * pinned to the warp point.  Forwarding them to ImGui makes its virtual
     * cursor hover/click whatever panel sits behind that warp point — the
     * user sees other panels react while playing.  Gate ImGui pointer
     * events with the capture flag (Unity ImGUIEvents-during-Play model)
     * and still forward xrel/yrel to the FPS accumulator. */
    const bool game_capture = jce_editor_game_render_is_mouse_captured();

    switch (event->type) {
    case JCE_EVENT_MOUSE_MOTION:
        if (game_capture) {
            /* Tell ImGui there is no mouse — official sentinel. */
            io.AddMousePosEvent(-FLT_MAX, -FLT_MAX);
        } else {
            io.AddMousePosEvent(event->motion.x, event->motion.y);
        }
        /* Always forward relative deltas: when SDL relative-mouse-mode is
         * on, the absolute position is pinned and ImGui's MouseDelta is
         * zero, so we need xrel/yrel to drive FPS look. */
        jce_editor_game_render_push_mouse_delta(event->motion.xrel,
                                                 event->motion.yrel);
        break;

    case JCE_EVENT_MOUSE_WHEEL: {
        if (game_capture) break; /* wheel belongs to the game while captured */
        /* Distinguish touchpad from mouse-wheel by checking whether wheel.x
           is fractional. Windows Precision Touchpad reports values in the
           0.05..0.95 range per event; classic mouse wheels (incl. tilt)
           report integer ±1.0. Only the touchpad case is flipped — the
           mouse wheel is handled elsewhere via invert_scroll_zoom. */
        float wx = event->wheel.x;
        float frac = fabsf(wx) - floorf(fabsf(wx));
        bool is_touchpad_h = (wx != 0.0f) && (frac > 0.01f && frac < 0.99f);
        if (is_touchpad_h && jce_editor_pref_touchpad_h_invert) {
            wx = -wx;
        }
        io.AddMouseWheelEvent(wx, event->wheel.y);
        break;
    }

    case JCE_EVENT_MOUSE_BUTTON_DOWN:
    case JCE_EVENT_MOUSE_BUTTON_UP: {
        int btn = -1;
        switch (event->button.button) {
        case JCE_MOUSE_BUTTON_LEFT:   btn = 0; break;
        case JCE_MOUSE_BUTTON_RIGHT:  btn = 1; break;
        case JCE_MOUSE_BUTTON_MIDDLE: btn = 2; break;
        case JCE_MOUSE_BUTTON_X1:     btn = 3; break;
        case JCE_MOUSE_BUTTON_X2:     btn = 4; break;
        default: break;
        }
        const bool down = (event->type == JCE_EVENT_MOUSE_BUTTON_DOWN);
        if (game_capture) {
            /* Clicks belong to the GAME while captured: don't drive ImGui (its
             * cursor is the off-screen sentinel) — but TRACK the button so the
             * Game View's gameplay input (e.g. melee on left-mouse) sees real
             * down/up.  Forwarding to ImGui here would leave its MouseLeft
             * stuck down (the capture-acquire click's release is swallowed). */
            if (btn >= 0) jce_editor_game_render_push_mouse_button(btn, down);
            break;
        }
        if (btn >= 0) {
            /* Button events carry the same host-window coordinates as motion,
             * including a click or release with no preceding motion event. */
            io.AddMousePosEvent(event->button.x, event->button.y);
            io.AddMouseButtonEvent(btn, down);
        }
        break;
    }

    case JCE_EVENT_TEXT_INPUT:
        io.AddInputCharactersUTF8(event->text.text);
        break;

    case JCE_EVENT_KEY_DOWN:
    case JCE_EVENT_KEY_UP: {
        if (event->type == JCE_EVENT_KEY_DOWN &&
            event->key.scancode == JCE_KEY_ESCAPE && game_capture)
            jce_editor_game_view_release_play_input();
        jce_editor_submit_key_event(*event, jce_key_to_imgui_key(event->key.scancode));
        break;
    }

    case JCE_EVENT_WINDOW_FOCUS_GAINED:
        io.AddFocusEvent(true);
        break;
    case JCE_EVENT_WINDOW_FOCUS_LOST:
        /* Platform focus loss must revoke mouse lock even if the Game View
         * panel is hidden and will not run its per-frame input policy. */
        jce_editor_game_view_release_play_input();
        io.AddFocusEvent(false);
        break;

    default:
        break;
    }

    /* If ImGui wants keyboard/mouse, signal that the event is consumed. */
    return io.WantCaptureMouse || io.WantCaptureKeyboard;
}

/* CPU-only host maintenance; independent of ImGui/render frame admission. */
void jce_editor_tick_cpu_services(float dt, bool refresh_ui_clock)
{
    if (!s_editor.initialized) return;
    JCE_EDITOR_HOST_SERVICE_CALL("editor.cpu_services.lan_discovery", jce_editor_lan_discovery_update());
    JCE_EDITOR_HOST_SERVICE_CALL("editor.cpu_services.recorder", jce_editor_recorder_update());
    JCE_EDITOR_HOST_SERVICE_CALL("editor.cpu_services.config_flush", jce_editor_config_flush_tick(dt));
    JCE_EDITOR_HOST_SERVICE_CALL("editor.cpu_services.state_flush", jce_editor_pstate_flush_tick(dt));
    /* Refresh only skipped UI intervals. A visible frame keeps its full dt. */
    if (refresh_ui_clock || !s_editor.active)
        s_editor.last_time = jce_time_perf_counter();
}

void jce_editor_update(JceWindow *window)
{
    if (!s_editor.initialized) return;
    screenshot_poll_();
    if (!s_editor.active) return;

    ImGuiIO &io = ImGui::GetIO();

    /* Update display size. */
    uint32_t w, h;
    jce_window_get_size(window, &w, &h);
    io.DisplaySize = ImVec2((float)w, (float)h);

    /* Delta time. */
    uint64_t now  = jce_time_perf_counter();
    uint64_t freq = jce_time_perf_freq();
    float dt = (float)((double)(now - s_editor.last_time) / (double)freq);
    if (dt <= 0.0f) dt = 1.0f / 60.0f;
    io.DeltaTime = dt;
    s_editor.last_time = now;

    /* Autosave: a real timer driven by Preferences > General > autosave.
     * Only when not in Play (don't bake play-time mutations into the file)
     * and the active scene is dirty + has a path.  The interval accumulates
     * regardless so a save fires every N seconds of edit-mode wall time. */
    /* The engine rotates the completed frame's perf-phase snapshot before
     * this callback. A second rotation here erased per-frame KPI samples. */
    {
        const int interval = jce_editor_prefs_autosave_interval_sec();
        if (interval > 0 &&
            jce_state_get_play_state() == JCE_PLAY_STOPPED) {
            s_editor.autosave_accum += dt;
            if (s_editor.autosave_accum >= (float)interval) {
                s_editor.autosave_accum = 0.0f;
                const char *sp = jce_state_get_current_scene_path();
                if (sp && sp[0] && jce_state_is_scene_modified()) {
                    if (jce_state_save_scene_file_ex(sp, JCE_SAVE_AUTOSAVE))
                        LOG_INFO(LOG_TAG, "autosaved scene %s", sp);
                }
            }
        } else {
            s_editor.autosave_accum = 0.0f;
        }
    }

    /* Config/project-state flushing runs in the pre-render host service poll. */
    /* Drive an in-flight language-model request.  Here and not in the
     * panel's draw: a closed or background-tabbed panel does not draw,
     * and a child whose stdout is never drained blocks in write() and
     * then never exits -- the request would hang for exactly as long as
     * the window stayed hidden. */
    jce_editor_ai_assistant_tick();

    /* One-shot: re-apply the quality tier the user last applied in Project
     * Settings > Quality once the per-project store is live — strictly after
     * editor_app_init's boot .rp.json / tier-preset resolution, so the
     * persisted choice layers on top (settings-persistence audit, gap #14). */
    jce_editor_quality_tier_boot_apply();

    {
        JceEditorKpiPlayState capture_play = JCE_EDITOR_KPI_PLAY_STOPPED;
        const JcePlayState play = jce_state_get_play_state();
        if (play == JCE_PLAY_PLAYING)
            capture_play = JCE_EDITOR_KPI_PLAY_PLAYING;
        else if (play == JCE_PLAY_PAUSED)
            capture_play = JCE_EDITOR_KPI_PLAY_PAUSED;
        /* THE CAPTURE CLOCK TAKES THE FIXED STEP TOO, when one is asked for.
         *
         * `dt` above is a performance-counter delta, so without this the
         * moment a "deterministic Game View capture" fires depends on how
         * fast this machine ran the preceding frames.  Measured 2026-09-22:
         * the same editor, same scene, same 400-frame budget, captured on the
         * OpenGL backend and captured NOTHING on Direct3D 12 -- D3D12's first
         * frame costs ~950 ms of shader warm-up, which the wall clock spends
         * and the simulation does not, so the schedule never reached the
         * requested second before the frame budget ran out.  The comparison
         * it exists to serve then reported a missing capture, which reads as
         * a capture bug rather than as a clock that is not the sim's.
         *
         * Same switch, same reasoning and the same oversight as Play itself
         * (jce_editor_play.cpp: "the editor's Play was simply never wired to
         * it"); this is the next clock down the same chain. */
        float capture_dt = dt;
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
            if (s_fdt) capture_dt = s_fdtv;
        }
        jce_editor_kpi_game_capture_global_tick(capture_play, capture_dt);
        if (jce_editor_kpi_game_capture_global_needs_focus())
            jce_editor_layout_request_focus_game_view();
    }

    /* Headless overview-capture hook (JCE_DBG_OVERVIEW=1): bring the Scene View
     * tab to the front for the first few frames so its content (and thus the
     * bird's-eye overview camera armed in jce_editor_scene_render_frame) is what
     * the KPI screenshot captures — a docked background tab never runs its body.
     * Inert when unset; only affects which tab is foregrounded at startup. */
    if (s_editor.overview_diagnostics) {
        if (s_editor.overview_focus_frames < 10) {
            jce_editor_layout_request_focus_scene_view();
            s_editor.overview_focus_frames++;
        }
    }

    /* JCE_EDITOR_FOREGROUND_GAME_VIEW=1: the Game View's half of the hook
     * above, and it exists because the same sentence applies -- a docked
     * background tab never runs its body.
     *
     * MEASURED, which is why this is not a convenience.  An automated capture
     * through the editor (JCE_CAPTURE_FRAME) asks the host for a UI-free
     * image, and the host declines when the Game View is not drawing.  In the
     * operator's saved layout game_view is tab 1 behind scene_view, so on the
     * automated path the hook could never fire: 34,977 of 3,911,680 px
     * differed between two runs of one input digest, every one inside the
     * profiler band.  With the Game View in front the same two runs differ by
     * ZERO of 1,239,240 px.  The seam was correct the whole time; nothing on
     * that path ever let it run.
     *
     * NOT IN tools/jce_determinism.py's DETERMINISM, deliberately.  That
     * recipe pins what must hold for ANY capture -- frame dt, stream sync,
     * TAA jitter phase, not stealing the desktop.  WHICH PANEL IS IN FRONT is
     * a statement about the SUBJECT, and the hook directly above this one
     * exists to foreground a DIFFERENT panel.  A recipe-wide version would
     * silently repoint every measuring tool in tools/ at the Game View, and
     * they would go on producing images that are non-blank, correctly sized,
     * written to the right path, and of the wrong panel.  Opt-in per caller;
     * app.run sets it when it is capturing through the editor stand-in.
     *
     * Ten frames, matching the hook above: the request is deferred through
     * the dock-tab pump, and one frame is not enough for the layout to have
     * been built on a cold start. */
    if (getenv("JCE_EDITOR_FOREGROUND_GAME_VIEW")) {
        /* THE OVERVIEW SWITCH WINS, AND SAYS SO.  Both hooks request a dock
         * tab, this one runs second, and "last request wins" would mean a
         * human who set JCE_DBG_OVERVIEW by hand to photograph the Scene View
         * silently gets the Game View instead -- a capture that is non-blank,
         * correctly sized, written to the right path, and of the wrong panel.
         * That is the exact failure this variable exists to remove, so it is
         * not allowed to cause it.  JCE_DBG_OVERVIEW is set by a person
         * debugging; this one is set by app.run.  Deliberate intent wins over
         * automatic, and the stand-down is logged ONCE so the capture is never
         * quietly of something else. */
        static bool s_gameview_focus_yielded = false;
        if (s_editor.overview_diagnostics) {
            if (!s_gameview_focus_yielded) {
                s_gameview_focus_yielded = true;
                /* SAY WHAT THE CAPTURE IS, not only what it is not: "not the
                 * Game View" is equally true of a blank frame, a crashed
                 * renderer and a closed panel, so it tells a reader nothing
                 * about what they are holding. */
                LOG_WARN(LOG_TAG,
                         "JCE_EDITOR_FOREGROUND_GAME_VIEW and JCE_DBG_OVERVIEW "
                         "are both set -- standing down: this capture is of the "
                         "SCENE VIEW, which JCE_DBG_OVERVIEW asked for, not the "
                         "Game View");
            }
        } else {
            static int s_gameview_focus_frames = 0;
            if (s_gameview_focus_frames < 10) {
                jce_editor_layout_request_focus_game_view();
                s_gameview_focus_frames++;
            }
        }
    }

    /* JCE_STATIC_BATCH_BAKE=1: run the static-mesh merge once, a few frames in,
     * and log what it did.
     *
     * A MEASUREMENT SEAM, and it exists because of what this feature is for.
     * Static batching's whole claim is a draw-call count, and a draw-call count
     * only exists in a running engine -- so if the bake could only be reached
     * by clicking a button, the only evidence for it would be its own report of
     * what it did.  With this, the SAME scene captured with and without the
     * variable differs in exactly one thing, and JCE_KPI_DRAW_LOG's num_draw
     * column says by how much.
     *
     * A FEW FRAMES IN, not at load: the bake resolves every candidate's mesh
     * through the asset cache, and on frame 0 that cache is still filling. */
    if (s_editor.static_batch_bake_requested) {
        if (s_editor.static_batch_bake_frames <= 30 &&
            ++s_editor.static_batch_bake_frames == 30) {
            LOG_INFO("editor", "%s", "JCE_STATIC_BATCH_BAKE set - baking static "
                                     "batches once");
            jce_editor_panel_static_batch_bake_now();
        }
    }

    if (s_editor.frame_kpi_path[0]) {
        if (s_editor.frame_kpi_limit == 0 ||
            s_editor.frame_kpi_index < s_editor.frame_kpi_limit) {
            const double frame_ms = (double)dt * 1000.0;
            /* Draw-call KPI: bgfx aggregates the PREVIOUS frame's submits in
             * its stats block (numDraw) — the headline metric for batching
             * wins (e.g. per-instance-tint collapsing solo draws into one
             * instanced submit).  Appended as a third CSV column. */
            /* Available counts are latched whole-frame values including editor UI;
             * shared rq/cull snapshots are not an exact frame or viewport join. */
            JceGpuStats gpu_stats{};
            const bool gpu_stats_available = jce_renderer_get_gpu_stats(&gpu_stats);
            const uint32_t num_draw = gpu_stats_available ? gpu_stats.num_draw : 0u;
            /* AND the collected / visible entity counts.  rq_* is zero
             * whenever the render-queue path is not taken -- MEASURED: a
             * plain prop scene in the Scene View reports rq_enabled=0 --
             * so a batching measurement needs a number that is always
             * produced.  cull_total is what the colour pass collected and
             * cull_visible what survived the frustum; merging forty
             * renderers into one moves both. */
            JceSceneRqStats rq{};
            JceSceneCullStats cull{};
            if (JceSceneRenderer *sr = jce_editor_get_scene_renderer()) {
                jce_scene_renderer_get_rq_stats(sr, &rq);
                jce_scene_renderer_get_cull_stats(sr, &cull);
            }
            char kpi_line[128];
            int kpi_len = snprintf(kpi_line, sizeof(kpi_line),
                                   "%u,%.3f,%u,%u,%u,%d,%u,%u,%u,%d\n",
                                   s_editor.frame_kpi_index, frame_ms, num_draw,
                                   rq.commands_in, rq.submits_out,
                                   rq.enabled ? 1 : 0,
                                   cull.total, cull.visible,
                                   cull.disabled_skipped, gpu_stats_available ? 1 : 0);
            if (kpi_len > 0)
                jce_fs_host_append(s_editor.frame_kpi_path, kpi_line, (size_t)kpi_len);
            s_editor.frame_kpi_index++;
        } else if (!s_editor.frame_kpi_shot_done) {
            /* Frame limit reached: optional one-shot autonomous screenshot
             * (visual regression / SSAO verification).  Captured at this
             * frame's bgfx submit; the editor keeps running so the async
             * screenshot callback has frames to write the PNG. */
            const char *shot = getenv("JCE_KPI_SHOT");
            if (shot && shot[0]) {
                /* Self-capture path: grab the OFFSCREEN scene FBO (no swap-chain
                   present needed, so it works headless), fall back to backbuffer. */
                if (!jce_editor_scene_render_screenshot(shot))
                    jce_editor_request_screenshot(shot, false, 1);
            }
            s_editor.frame_kpi_shot_done = true;
        }
    }

    /* The renderer owns one asynchronous readback slot.  Route completion to
     * the submitting viewport so a Game View result cannot be consumed by the
     * legacy Scene View poller. */
    if (jce_editor_screenshot_poll_game(s_editor.screenshot_slot,
        jce_editor_kpi_game_capture_global_in_flight())) {
        const bool scheduled = jce_editor_kpi_game_capture_global_in_flight();
        const int result = jce_editor_game_render_capture_poll();
        if (result == 1 || result == 2) {
            if (scheduled)
                jce_editor_kpi_game_capture_global_mark_complete(result == 1);
            if (result == 1)
                LOG_INFO(LOG_TAG, "Game View capture completed");
            else
                LOG_ERROR(LOG_TAG, "Game View capture write failed");
        }
    } else {
        const int result = jce_editor_scene_render_capture_poll();
        if (result == 1) LOG_INFO(LOG_TAG, "Scene View capture completed");
        else if (result == 2) LOG_ERROR(LOG_TAG, "Scene View capture write failed");
    }

    /* Headless octahedral-impostor bake (JCE_IMPOSTOR_BAKE): reproducible,
     * window-driven GPU bake for tooling / dogfood / verification.  Format:
     *   <modelRel>;<grid>;<atlasHost>;<metaHost>;<atlasRel>
     * Once the scene has settled (the model is resolved into the renderer cache)
     * submit the bake, poll it each frame, and quit when DONE/FAILED. */
    {
        static int  s_imp_state = 0;   /* 0=idle 1=submitted 2=done */
        static char s_imp_spec[1024] = {0};
        if (s_imp_state == 0) {
            const char *spec = getenv("JCE_IMPOSTOR_BAKE");
            if (spec && spec[0] && s_editor.frame_kpi_index >= 20) {
                snprintf(s_imp_spec, sizeof s_imp_spec, "%s", spec);
                char modelRel[256] = {0}, atlasHost[512] = {0},
                     metaHost[512] = {0}, atlasRel[256] = {0};
                int grid = 8;
                /* Parse ';'-separated fields. */
                char tmp[1024]; snprintf(tmp, sizeof tmp, "%s", s_imp_spec);
                char *t = strtok(tmp, ";");
                int fi = 0;
                while (t) {
                    switch (fi) {
                    case 0: snprintf(modelRel, sizeof modelRel, "%s", t); break;
                    case 1: grid = atoi(t); break;
                    case 2: snprintf(atlasHost, sizeof atlasHost, "%s", t); break;
                    case 3: snprintf(metaHost, sizeof metaHost, "%s", t); break;
                    case 4: snprintf(atlasRel, sizeof atlasRel, "%s", t); break;
                    default: break;
                    }
                    t = strtok(NULL, ";"); fi++;
                }
                JceSceneRenderer *sr = jce_editor_get_scene_renderer();
                JceRenderer      *r  = jce_editor_get_renderer();
                JceModel *model = (sr && modelRel[0])
                    ? jce_scene_renderer_get_model(sr, modelRel) : NULL;
                /* Say why, once.  Four independent conditions gate this bake
                 * and every one of them fails in silence: no renderer, no
                 * model resolved under that exact path key, or -- the one that
                 * actually bit -- the whole block sitting behind
                 * frame_kpi_index >= 20, a counter that only advances when the
                 * UNRELATED JCE_KPI_DRAW_LOG is also set.  Without this the
                 * bake simply produces no file and no output. */
                if (!sr || !r) {
                    LOG_WARN("editor", "JCE_IMPOSTOR_BAKE: no scene renderer/renderer yet");
                } else if (!model) {
                    LOG_WARN("editor",
                        "JCE_IMPOSTOR_BAKE: model '%s' is not in the renderer "
                        "cache -- the path must match a MeshRenderer meshPath "
                        "in the loaded scene EXACTLY, and that model must have "
                        "been drawn at least once", modelRel);
                }
                if (sr && r && model) {
                    JceImpostorBakeDesc d; memset(&d, 0, sizeof d);
                    d.model = model; d.renderer = r;
                    d.grid_n = grid > 0 ? grid : 8; d.cell_px = 256;
                    snprintf(d.atlas_path_host, sizeof d.atlas_path_host, "%s", atlasHost);
                    snprintf(d.meta_path_host,  sizeof d.meta_path_host,  "%s", metaHost);
                    snprintf(d.atlas_path_rel,  sizeof d.atlas_path_rel,  "%s", atlasRel);
                    if (jce_impostor_bake_submit(&d)) {
                        LOG_INFO("editor", "JCE_IMPOSTOR_BAKE: submitted %s -> %s",
                                 modelRel, metaHost);
                        s_imp_state = 1;
                    }
                } else if (s_editor.frame_kpi_index > 900) {
                    LOG_WARN("editor", "JCE_IMPOSTOR_BAKE: model '%s' not resident "
                             "after 900 frames; aborting", modelRel);
                    s_imp_state = 2;
                    jce_editor_layout_request_quit();
                }
            }
        } else if (s_imp_state == 1) {
            JceImpostorBakeStatus st = jce_impostor_bake_poll();
            if (st == JCE_IMPOSTOR_BAKE_DONE || st == JCE_IMPOSTOR_BAKE_FAILED) {
                LOG_INFO("editor", "JCE_IMPOSTOR_BAKE: %s",
                         st == JCE_IMPOSTOR_BAKE_DONE ? "DONE" : "FAILED");
                s_imp_state = 2;
                jce_editor_layout_request_quit();
            }
        }
    }

    /* Autonomous Play for gameplay verification (JCE_KPI_AUTOPLAY): enter Play
     * once the scene has settled (frame 30) so a later JCE_KPI_SHOT captures
     * live gameplay (scripts running, AI, HUD updating). */
    if (getenv("JCE_KPI_AUTOPLAY") &&
        jce_state_get_play_state() == JCE_PLAY_STOPPED) {
        if (++s_editor.autoplay_frame == 30u)
            jce_state_play();
    }

    jce_editor_operation_tick();

    /* JCE_DBG_PLAY_STOP_AT=N — headless Play STOP at frame N (pairs with
     * JCE_KPI_AUTOPLAY): reproduces the user flow "benchmark spawn -> Play ->
     * stop -> quit" that the plain run-to-MAX_FRAMES exit path skips. */
    {
        static int s_stop_at = -2;
        if (s_stop_at == -2) {
            const char *v = getenv("JCE_DBG_PLAY_STOP_AT");
            s_stop_at = v ? atoi(v) : -1;
        }
        static uint32_t s_stop_frame = 0;
        if (s_stop_at > 0 &&
            jce_state_get_play_state() == JCE_PLAY_PLAYING &&
            (int)++s_stop_frame == s_stop_at)
            jce_state_stop();
    }

    /* JCE_BENCH_AUTOSPAWN="kind,count" — headless trigger for the Performance
     * Benchmark panel's spawn (same code path as the UI button), so the
     * benchmark is runnable from the CLI for CI / QA.  One-shot after a few
     * frames so the scene has loaded. */
    {
        static int  bench_frame = 0;
        static bool bench_done  = false;
        if (!bench_done) {
            const char *e = getenv("JCE_BENCH_AUTOSPAWN");
            if (!e) { bench_done = true; }
            else if (++bench_frame >= 5) {
                int k = 0, n = 0;
                if (sscanf(e, "%d,%d", &k, &n) == 2 && n > 0) {
                    jce_editor_benchmark_run(k, n);
                    if (getenv("JCE_BENCH_ISOLATE")) jce_state_benchmark_isolate(1);
                }
                bench_done = true;
            }
        }
    }

    /* JCE_BENCH_AUTOCYCLE="kind,count" — headless stress of the benchmark
     * spawn/clear path (a QA repro for the entity-mirror leak that crashed the
     * hierarchy panel): every 25 frames, alternately spawn then clear, a few
     * times.  With the hierarchy panel enumerating roots each frame, a leaked
     * freed id surfaces immediately. */
    {
        static int cyc_frame = 0;
        static int cyc_left  = -1;   /* spawn+clear half-steps remaining */
        const char *e = getenv("JCE_BENCH_AUTOCYCLE");
        if (e && cyc_left != 0) {
            if (cyc_left < 0) cyc_left = 8;          /* 4 spawn/clear pairs */
            if (++cyc_frame >= 25) {
                cyc_frame = 0;
                if (cyc_left & 1) {                  /* spawn on odd step */
                    int k = 0, n = 0;
                    if (sscanf(e, "%d,%d", &k, &n) == 2 && n > 0)
                        jce_state_benchmark_spawn(k, n);
                } else {
                    jce_state_benchmark_clear();
                }
                --cyc_left;
            }
        }
    }

    /* Headless whole-window capture hook (JCE_WINCAP_FRAME=N + JCE_WINCAP_PATH):
       request the offscreen ImGui-FBO capture once the frame index reaches N.
       Same role as JCE_CAPTURE_FRAME but for the reliable whole-window path —
       used by tooling / autonomous visual QA (F12 uses the same request API). */
    {
        static int  s_wincap_frame = -2;   /* -2 unparsed, -1 disabled */
        static char s_wincap_path[512];
        static bool s_wincap_done = false;
        static uint32_t s_wincap_tick = 0;
        ++s_wincap_tick;
        if (s_wincap_frame == -2) {
            const char *f = getenv("JCE_WINCAP_FRAME");
            const char *p = getenv("JCE_WINCAP_PATH");
            if (f && f[0] && p && p[0]) {
                s_wincap_frame = atoi(f);
                snprintf(s_wincap_path, sizeof s_wincap_path, "%s", p);
            } else {
                s_wincap_frame = -1;
            }
        }
        if (s_wincap_frame >= 0 && !s_wincap_done &&
            s_wincap_tick >= (uint32_t)s_wincap_frame) {
            jce_imgui_renderer_request_capture(s_wincap_path);
            s_wincap_done = true;
        }
    }

    /* Open through the same viewer route as an explicit asset double-click. */
    {
        static unsigned preview_tick = 0u;
        if (++preview_tick == 30u) {
            const char *path = getenv("JCE_DBG_FILE_PREVIEW");
            if (path && path[0]) jce_file_viewer_open(path);
        }
    }

    /* Headless Play hook (JCE_DBG_AUTOPLAY=N): press Play at frame N.
     *
     * The scene has to have finished loading first -- jce_state_play snapshots
     * the whole world for the restore on Stop -- so this is a frame count
     * rather than a call at startup. It runs once: jce_state_play already
     * returns early unless the state is STOPPED, but the guard here is what
     * keeps the intent readable.
     *
     * Paired with JCE_DBG_FOCUS_GAME. Either is useful alone: Play with the
     * scene view foregrounded shows what the editor camera sees of a running
     * game, which is a different question and occasionally the one being
     * asked. */
    {
        static int      s_autoplay = -2;
        static uint32_t s_autoplay_tick = 0;
        static bool     s_autoplay_done = false;
        ++s_autoplay_tick;
        if (s_autoplay == -2) {
            const char *e = getenv("JCE_DBG_AUTOPLAY");
            s_autoplay = (e && e[0]) ? atoi(e) : -1;
        }
        if (s_autoplay >= 0 && !s_autoplay_done &&
            s_autoplay_tick >= (uint32_t)s_autoplay) {
            jce_state_play();
            s_autoplay_done = true;
            /* This branch is an explicit QA request, never default chatter. */
            jce_log_write(JCE_LOG_LEVEL_INFO, LOG_TAG, __FILE__, __LINE__,
                     "autoplay: entered Play at frame %u",
                     s_autoplay_tick);
        }
    }

    /* Headless F12 hook (JCE_SHOT_FRAME=N[,STRIDE] + JCE_SHOT_PATH): drives the
       BACKBUFFER screenshot path, which is what F12 actually uses and which
       JCE_WINCAP_FRAME above does NOT -- wincap goes through the ImGui-FBO
       capture instead. Measuring the wrong one of those two is easy: both
       write a plausible PNG, and the cost is in the one that was not run.
       STRIDE repeats the shot every STRIDE frames so a stall can be seen as a
       recurring spike rather than inferred from a single sample. */
    {
        static int  s_shot_frame = -2;
        static int  s_shot_stride = 0;
        static char s_shot_path[512];
        static uint32_t s_shot_tick = 0;
        static uint32_t s_shot_n = 0;
        ++s_shot_tick;
        if (s_shot_frame == -2) {
            const char *f = getenv("JCE_SHOT_FRAME");
            const char *p = getenv("JCE_SHOT_PATH");
            if (f && f[0] && p && p[0]) {
                s_shot_frame = atoi(f);
                const char *c = strchr(f, ',');
                s_shot_stride = c ? atoi(c + 1) : 0;
                snprintf(s_shot_path, sizeof s_shot_path, "%s", p);
            } else {
                s_shot_frame = -1;
            }
        }
        if (s_shot_frame >= 0 && s_shot_tick >= (uint32_t)s_shot_frame) {
            const bool first = (s_shot_n == 0);
            const bool again = s_shot_stride > 0 &&
                ((s_shot_tick - (uint32_t)s_shot_frame) %
                 (uint32_t)s_shot_stride) == 0u;
            if (first || again) {
                char pp[560];
                snprintf(pp, sizeof pp, "%s", s_shot_path);
                if (s_shot_stride > 0) {
                    char *dot = strrchr(pp, '.');
                    if (dot) {
                        char tail[32];
                        snprintf(tail, sizeof tail, "_%u%s", s_shot_n, dot);
                        snprintf(dot, sizeof pp - (size_t)(dot - pp), "%s", tail);
                    }
                }
                if (jce_editor_request_screenshot(pp, false, 2)) {
                    ++s_shot_n;
                    /* SAY WHAT WAS IN FRAME.  A capture that contains none of
                     * its subject is not blank -- it has sky, grid and gizmos --
                     * so the blank-image guard passes it and every number read
                     * off it describes the wrong pixels.  That is not
                     * hypothetical: a 'per-draw material state never binds in
                     * the Scene view' finding was raised, instrumented and
                     * written into the parity ledger on a capture whose two
                     * subject spheres were outside the frustum.  The probe
                     * counted zero because there was nothing to draw.
                     *
                     * The renderer already knows: `visible` is what survived
                     * culling.  Printing it beside the file makes the capture
                     * self-describing, and lets envshot refuse `visible=0`
                     * instead of handing back a picture of the sky. */
                    JceSceneRenderer *shot_sr = jce_editor_get_scene_renderer();
                    JceSceneCullStats cs;
                    memset(&cs, 0, sizeof cs);
                    if (shot_sr) jce_scene_renderer_get_cull_stats(shot_sr, &cs);
                    LOG_INFO("editor", "SHOT %s visible=%u total=%u culled=%u",
                             pp, cs.visible, cs.total, cs.culled);
                }
            }
        }
    }

    /* Headless "Reload Shaders" (JCE_DBG_RELOAD_SHADERS="<frame>"): fires the
       menu action without input, so the recompile-from-source sweep can be
       measured rather than described.  No-op when the variable is absent. */
    {
        static int      s_rs_frame = -2;   /* -2 unparsed, -1 disabled/fired */
        static uint32_t s_rs_tick  = 0;
        if (s_rs_frame == -2) {
            const char *v = getenv("JCE_DBG_RELOAD_SHADERS");
            s_rs_frame = (v && v[0]) ? atoi(v) : -1;
        }
        if (s_rs_frame >= 0 && ++s_rs_tick >= (uint32_t)s_rs_frame) {
            s_rs_frame = -1;
            jce_editor_reload_shaders();
        }
    }

    /* Headless Shader Graph authoring hook (JCE_DBG_GRAPH_COMPILE): drives the
       material graph panel's own two compile entry points without input, so a
       graph material can be authored, cooked and shipped in one automated run.
       No-op when the variable is absent. */
    jce_panel_material_graph_headless_tick();

    /* Headless "View in Scene JSON" hook (JCE_DBG_VIEWJSON="<entity>@<frame>"):
       drives the hierarchy right-click reveal action without input — locates
       the named entity's block in the scene file and opens the Code Viewer
       there.  Pairs with JCE_WINCAP_* for autonomous visual QA of the code
       viewer (jump highlight, JSON syntax colors, type badge). */
    {
        static int  s_vj_frame = -2;   /* -2 unparsed, -1 disabled/fired */
        static char s_vj_name[JCE_MAX_ENTITY_NAME];
        static uint32_t s_vj_tick = 0;
        ++s_vj_tick;
        if (s_vj_frame == -2) {
            s_vj_frame = -1;
            const char *v = getenv("JCE_DBG_VIEWJSON");
            const char *at = v ? strrchr(v, '@') : NULL;
            if (at && at > v) {
                size_t n = (size_t)(at - v);
                if (n >= sizeof(s_vj_name)) n = sizeof(s_vj_name) - 1;
                memcpy(s_vj_name, v, n);
                s_vj_name[n] = '\0';
                s_vj_frame = atoi(at + 1);
            }
        }
        if (s_vj_frame >= 0 && s_vj_tick >= (uint32_t)s_vj_frame) {
            s_vj_frame = -1;
            int count = jce_state_get_entity_count();
            for (int i = 0; i < count; i++) {
                uint32_t id = jce_state_get_entity_id_by_index(i);
                const char *nm = jce_state_entity_name(id);
                if (nm && strcmp(nm, s_vj_name) == 0) {
                    jce_editor_reveal_entity_in_scene_json(id);
                    break;
                }
            }
        }
    }

    /* Headless entity-select hook (JCE_DBG_SELECT="<entity>@<frame>"):
       selects the named entity and focuses the Inspector — pairs with
       JCE_WINCAP_* for autonomous visual QA of inspector sections. */
    {
        static int  s_sel_frame = -2;  /* -2 unparsed, -1 disabled/fired */
        static char s_sel_name[JCE_MAX_ENTITY_NAME];
        static uint32_t s_sel_tick = 0;
        ++s_sel_tick;
        if (s_sel_frame == -2) {
            s_sel_frame = -1;
            const char *v = getenv("JCE_DBG_SELECT");
            const char *at = v ? strrchr(v, '@') : NULL;
            if (at && at > v) {
                size_t n = (size_t)(at - v);
                if (n >= sizeof(s_sel_name)) n = sizeof(s_sel_name) - 1;
                memcpy(s_sel_name, v, n);
                s_sel_name[n] = '\0';
                s_sel_frame = atoi(at + 1);
            }
        }
        if (s_sel_frame >= 0 && s_sel_tick >= (uint32_t)s_sel_frame) {
            s_sel_frame = -1;
            int count = jce_state_get_entity_count();
            for (int i = 0; i < count; i++) {
                uint32_t id = jce_state_get_entity_id_by_index(i);
                const char *nm = jce_state_entity_name(id);
                if (nm && strcmp(nm, s_sel_name) == 0) {
                    jce_state_select_entity(id, false);
                    jce_editor_inspector_request_sync();
                    jce_editor_layout_request_focus_inspector();
                    break;
                }
            }
        }
    }

    /* Headless undo hook (JCE_DBG_UNDO="<frame>"): fires jce_state_undo()
       once at frame N — pairs with JCE_DBG_MOVE (which records an undo
       snapshot) to reproduce edit→undo sequences without input. */
    {
        static int s_ud_frames[8];
        static int s_ud_n = -1;        /* -1 unparsed */
        static int s_ud_next = 0;
        static uint32_t s_ud_tick = 0;
        ++s_ud_tick;
        if (s_ud_n == -1) {
            s_ud_n = 0;
            const char *v = getenv("JCE_DBG_UNDO");
            while (v && *v && s_ud_n < 8) {
                s_ud_frames[s_ud_n++] = atoi(v);
                const char *c = strchr(v, ',');
                v = c ? c + 1 : NULL;
            }
        }
        if (s_ud_next < s_ud_n && s_ud_tick >= (uint32_t)s_ud_frames[s_ud_next]) {
            s_ud_next++;
            /* Probe: does the world recreate renumber ECS ids?  Track one
             * known entity's u64 id across the undo (generation bits shift
             * = every entity-keyed renderer cache slot goes stale). */
            auto probe_ecs_id = [](const char *name) -> uint64_t {
                int count = jce_state_get_entity_count();
                for (int i = 0; i < count; i++) {
                    uint32_t id = jce_state_get_entity_id_by_index(i);
                    const char *nm = jce_state_entity_name(id);
                    if (nm && strcmp(nm, name) == 0)
                        return (uint64_t)jce_state_to_ecs_entity(id);
                }
                return 0;
            };
            uint64_t ecs_before = probe_ecs_id("GrassNW");
            int before = jce_state_get_entity_count();
            LOG_INFO(LOG_TAG, "[dbg-undo] firing jce_state_undo() (entities=%d)",
                     before);
            jce_state_undo();
            uint64_t ecs_after = probe_ecs_id("GrassNW");
            LOG_INFO(LOG_TAG, "[dbg-undo] done (entities=%d -> %d) "
                     "GrassNW ecs id %llu -> %llu%s",
                     before, jce_state_get_entity_count(),
                     (unsigned long long)ecs_before,
                     (unsigned long long)ecs_after,
                     (ecs_before && ecs_before != ecs_after) ? " [SHIFTED]" : "");
        }
    }

    /* Headless redo hook (JCE_DBG_REDO="<f1>,<f2>,..."): fires
       jce_state_redo() at each listed frame — pairs with JCE_DBG_UNDO to
       reproduce undo->redo sequences without input. */
    {
        static int s_rd_frames[8];
        static int s_rd_n = -1;        /* -1 unparsed */
        static int s_rd_next = 0;
        static uint32_t s_rd_tick = 0;
        ++s_rd_tick;
        if (s_rd_n == -1) {
            s_rd_n = 0;
            const char *v = getenv("JCE_DBG_REDO");
            while (v && *v && s_rd_n < 8) {
                s_rd_frames[s_rd_n++] = atoi(v);
                const char *c = strchr(v, ',');
                v = c ? c + 1 : NULL;
            }
        }
        if (s_rd_next < s_rd_n && s_rd_tick >= (uint32_t)s_rd_frames[s_rd_next]) {
            s_rd_next++;
            int before = jce_state_get_entity_count();
            LOG_INFO(LOG_TAG, "[dbg-redo] firing jce_state_redo() (entities=%d)",
                     before);
            jce_state_redo();
            LOG_INFO(LOG_TAG, "[dbg-redo] done (entities=%d -> %d)",
                     before, jce_state_get_entity_count());
        }
    }

    /* Headless delete hook (JCE_DBG_DELETE="<entity>@<frame>"): deletes the
       named entity — repro tool for delete->undo sequences. */
    {
        static int  s_dl_frame = -2;
        static char s_dl_name[JCE_MAX_ENTITY_NAME];
        static uint32_t s_dl_tick = 0;
        ++s_dl_tick;
        if (s_dl_frame == -2) {
            s_dl_frame = -1;
            const char *v = getenv("JCE_DBG_DELETE");
            const char *at = v ? strrchr(v, '@') : NULL;
            if (at && at > v) {
                size_t n = (size_t)(at - v);
                if (n >= sizeof(s_dl_name)) n = sizeof(s_dl_name) - 1;
                memcpy(s_dl_name, v, n);
                s_dl_name[n] = 0;
                s_dl_frame = atoi(at + 1);
            }
        }
        if (s_dl_frame >= 0 && s_dl_tick >= (uint32_t)s_dl_frame) {
            s_dl_frame = -1;
            int count = jce_state_get_entity_count();
            for (int i = 0; i < count; i++) {
                uint32_t id = jce_state_get_entity_id_by_index(i);
                const char *nm = jce_state_entity_name(id);
                if (nm && strcmp(nm, s_dl_name) == 0) {
                    LOG_INFO(LOG_TAG, "[dbg-delete] deleting '%s' (id=%u)",
                             s_dl_name, id);
                    jce_state_delete_entity(id);
                    break;
                }
            }
        }
    }

    /* Headless transform-nudge hook
       (JCE_DBG_MOVE="<entity>@<frame>:<dx>,<dy>,<dz>[;<entity>@<frame>:...]"):
       translates the named entity's transform at frame N, exactly like an
       inspector edit — for visual QA of transform-follow behavior
       (grass/foliage/water caches).  Multiple ';'-separated specs allow
       repeated edit→undo cycles in one run (paired with JCE_DBG_UNDO). */
    {
        enum { MV_MAX = 16 };
        static int   s_mv_frame[MV_MAX];
        static char  s_mv_name[MV_MAX][JCE_MAX_ENTITY_NAME];
        static float s_mv_d[MV_MAX][3];
        static int   s_mv_n = -1;      /* -1 unparsed */
        static int   s_mv_next = 0;
        static uint32_t s_mv_tick = 0;
        ++s_mv_tick;
        if (s_mv_n == -1) {
            s_mv_n = 0;
            const char *v = getenv("JCE_DBG_MOVE");
            while (v && *v && s_mv_n < MV_MAX) {
                const char *end = strchr(v, ';');
                size_t len = end ? (size_t)(end - v) : strlen(v);
                const char *at  = NULL, *col = NULL;
                for (size_t k = 0; k < len; k++) {
                    if (v[k] == '@') at = v + k;
                    else if (at && v[k] == ':' && !col) col = v + k;
                }
                if (at && at > v && col) {
                    size_t n = (size_t)(at - v);
                    if (n >= sizeof(s_mv_name[0])) n = sizeof(s_mv_name[0]) - 1;
                    memcpy(s_mv_name[s_mv_n], v, n);
                    s_mv_name[s_mv_n][n] = '\0';
                    s_mv_frame[s_mv_n] = atoi(at + 1);
                    s_mv_d[s_mv_n][0] = s_mv_d[s_mv_n][1] = s_mv_d[s_mv_n][2] = 0.0f;
                    sscanf(col + 1, "%f,%f,%f", &s_mv_d[s_mv_n][0],
                           &s_mv_d[s_mv_n][1], &s_mv_d[s_mv_n][2]);
                    s_mv_n++;
                }
                v = end ? end + 1 : NULL;
            }
        }
        if (s_mv_next < s_mv_n && s_mv_tick >= (uint32_t)s_mv_frame[s_mv_next]) {
            const int mi = s_mv_next++;
            JceScene *scene = jce_state_get_scene();
            int count = jce_state_get_entity_count();
            for (int i = 0; i < count && scene; i++) {
                uint32_t id = jce_state_get_entity_id_by_index(i);
                const char *nm = jce_state_entity_name(id);
                if (!nm || strcmp(nm, s_mv_name[mi]) != 0) continue;
                JceTransform *t = jce_scene_get_transform(scene,
                                                          jce_state_to_ecs_entity(id));
                if (t) {
                    /* Batch-edit brackets record an undo snapshot, so the
                     * nudge behaves exactly like an inspector edit (and
                     * JCE_DBG_UNDO below can revert it).  Write through
                     * jce_scene_set_transform — the gizmo's path — so the
                     * per-entity xform generation bumps exactly like a real
                     * user edit (a direct field write would skip the
                     * renderer's persistent world-matrix invalidation). */
                    jce_state_begin_batch_edit();
                    JceTransform nt = *t;
                    nt.position.x += s_mv_d[mi][0];
                    nt.position.y += s_mv_d[mi][1];
                    nt.position.z += s_mv_d[mi][2];
                    jce_scene_set_transform(scene,
                                            jce_state_to_ecs_entity(id), &nt);
                    jce_state_mark_scene_modified();
                    jce_state_end_batch_edit();
                    LOG_INFO(LOG_TAG, "[dbg-move] '%s' += (%.1f,%.1f,%.1f)",
                             s_mv_name[mi], s_mv_d[mi][0], s_mv_d[mi][1],
                             s_mv_d[mi][2]);
                }
                break;
            }
        }
    }

    /* RenderDoc GPU capture (JCE_RDOC_FRAME=N) now lives in the engine renderer
       (jce_gpu_capture_tick in jce_renderer_end_frame), so it works for every
       consumer + headless, not just the editor. See jce/renderer/jce_gpu_capture.h. */

    /* Headless recording hook (JCE_REC_FRAMES=N + JCE_REC_PATH): record N frames
       starting at frame 60 then stop — F9 whole-window recording verification. */
    {
        static int      s_rec_n    = -2;   /* -2 unparsed, -1 disabled */
        static char     s_rec_path[512];
        static int      s_rec_stop = -1;
        static uint32_t s_rec_tick = 0;
        ++s_rec_tick;
        if (s_rec_n == -2) {
            const char *n = getenv("JCE_REC_FRAMES");
            const char *p = getenv("JCE_REC_PATH");
            if (n && n[0] && p && p[0]) {
                s_rec_n = atoi(n);
                snprintf(s_rec_path, sizeof s_rec_path, "%s", p);
            } else {
                s_rec_n = -1;
            }
        }
        if (s_rec_n >= 0) {
            if (s_rec_tick == 60) {
                JceRenderer *r = jce_editor_get_renderer();
                if (r && jce_editor_recorder_start(r, s_rec_path))
                    s_rec_stop = 60 + s_rec_n;
            } else if (s_rec_stop > 0 && (int)s_rec_tick == s_rec_stop) {
                jce_editor_recorder_stop();
                s_rec_n = -1;
            }
        }
    }

    /* Setup bgfx view. */
    jce_imgui_renderer_setup_view((uint16_t)w, (uint16_t)h);

    /* Sync OS window title with scene name + dirty marker. Only push to
       SDL when the composed string actually changes — avoids per-frame
       allocation / windowing churn. */
    {
        static char s_last_title[256] = {0};
        char        title[256];
        const char *spath = jce_state_get_current_scene_path();
        const bool  dirty = jce_state_is_scene_modified();

        const char *base = (spath && spath[0]) ? spath : NULL;
        const char *name = base ? jce_editor_path_basename_view(base) : NULL;

        if (name) {
            snprintf(title, sizeof(title), "JCE Editor %s %s%s",
                     "\xe2\x80\x94", name, dirty ? " *" : "");
        } else {
            snprintf(title, sizeof(title), "JCE Editor%s",
                     dirty ? " *" : "");
        }

        if (strcmp(title, s_last_title) != 0) {
            jce_window_set_title(window, title);
            snprintf(s_last_title, sizeof(s_last_title), "%s", title);
        }
    }

    /* Headless scene-SWITCH repro hook (JCE_DBG_SWITCH_SCENE="<path>@<frame>"):
     * loads a second scene mid-session to reproduce switch-specific state
     * bugs (a direct JCE_SCENE load misses everything that survives a scene
     * swap — renderer caches, anim slots, wcache).  Inert when unset. */
    {
        static int  s_sw_frame = -2;   /* -2 unread, -1 disabled/fired */
        static char s_sw_path[1024];
        static int  s_sw_tick = 0;
        if (s_sw_frame == -2) {
            s_sw_frame = -1;
            const char *sw = getenv("JCE_DBG_SWITCH_SCENE");
            if (sw && sw[0]) {
                const char *at = strrchr(sw, '@');
                if (at && at[1]) {
                    size_t n = (size_t)(at - sw);
                    if (n < sizeof(s_sw_path)) {
                        memcpy(s_sw_path, sw, n);
                        s_sw_path[n] = '\0';
                        s_sw_frame = atoi(at + 1);
                    }
                }
            }
        }
        if (s_sw_frame >= 0 && s_sw_tick++ == s_sw_frame) {
            LOG_INFO(LOG_TAG, "DBG_SWITCH_SCENE: loading '%s' at frame %d",
                     s_sw_path, s_sw_frame);
            jce_state_load_scene_file(s_sw_path);
            s_sw_frame = -1;
        }
    }

    /* Apply any pending font reload BEFORE starting the next frame. */
    jce_editor_apply_pending_font_reload();

    /* Begin ImGui frame. */
    jce_editor_viewport_sync_window_focus(window);
    ImGui::NewFrame();

    /* Horizontal scroll direction is decided per-event in the wheel
       handler above based on touchpad vs mouse-wheel detection
       (jce_editor_pref_touchpad_h_invert). No global flip here. */

    /* Render-admitted modal capture maintenance. Never move to CPU services. */
    jce_editor_scene_render_maintenance(w > 0 && h > 0);

    /* Draw editor panels.  ed_layout spans the whole UI build INCLUDING the
     * Scene/Game view panels (which run the scene_render inside); subtract
     * the scene_render phase to get the pure-UI share.  ed_submit is the
     * ImGui draw-data encode + bgfx submit. */
    jce_editor_game_render_observation_begin(jce_engine_frame_observation_enabled());
    uint64_t _t0_layout = jce_time_perf_counter();
    jce_editor_layout_draw();
    uint64_t _t0_submit = jce_time_perf_counter();
    jce_perf_phase_add("ed_layout", jce_time_perf_to_ms(_t0_layout, _t0_submit));

    /* Render and submit to bgfx. */
    ImGui::Render();
    JceFrameViewportObservation game_observation{};
    if (jce_editor_game_render_observation_copy(&game_observation)) {
        JceImGuiDrawObservation ui_observation{};
        const bool watched = (game_observation.flags & JCE_FRAME_VIEWPORT_TEXTURE_VALID) != 0;
        if (jce_imgui_renderer_draw_observed(watched
                ? static_cast<uint16_t>(game_observation.texture_index) : UINT16_MAX,
                &ui_observation, sizeof(ui_observation))) {
            if (ui_observation.flags & JCE_IMGUI_DRAW_QUEUE_OBSERVED) {
                game_observation.flags |= JCE_FRAME_VIEWPORT_QUEUE_COUNT_VALID;
                game_observation.queued_commands = ui_observation.queued_commands;
            }
            if (ui_observation.flags & JCE_IMGUI_DRAW_SUBMISSIONS_OBSERVED) {
                game_observation.flags |= JCE_FRAME_VIEWPORT_SUBMIT_COUNTS_VALID;
                game_observation.main_submits = ui_observation.main_submits;
                game_observation.recording_submits = ui_observation.recording_submits;
            }
        }
        (void)jce_engine_report_frame_observations(&game_observation, 1, sizeof(game_observation));
    } else {
        jce_imgui_renderer_draw();
    }
    jce_perf_phase_add("ed_submit", jce_time_perf_to_ms(_t0_submit,
                                                        jce_time_perf_counter()));

    /* Decode a small slice of pending asset thumbnails this frame.
       Budget chosen so a folder of ~100 images warms in ~2 s without a
       perceptible spike on the editor's old-hardware target. */
    jce_thumb_pump(2);

    /* The platform window does not emit text-input events unless text
       input is started.  Mirror ImGui's WantTextInput here. */
    if (s_editor.window) {
        if (io.WantTextInput && !s_editor.text_input_active) {
            if (jce_window_start_text_input(s_editor.window)) {
                s_editor.text_input_active = true;
            } else {
                LOG_WARN(LOG_TAG, "jce_window_start_text_input failed");
            }
        } else if (!io.WantTextInput && s_editor.text_input_active) {
            if (jce_window_stop_text_input(s_editor.window)) {
                s_editor.text_input_active = false;
            } else {
                LOG_WARN(LOG_TAG, "jce_window_stop_text_input failed");
            }
        }
    }

    /* Update mouse cursor. */
    update_cursor();
}

bool jce_editor_is_active(void)
{
    return s_editor.active;
}

void jce_editor_toggle(void)
{
    s_editor.active = !s_editor.active;
    if (!s_editor.active && s_editor.text_input_active && s_editor.window) {
        if (jce_window_stop_text_input(s_editor.window)) {
            s_editor.text_input_active = false;
        } else {
            LOG_WARN(LOG_TAG, "jce_window_stop_text_input failed while hiding editor");
        }
    }
    LOG_INFO(LOG_TAG, "editor %s", s_editor.active ? "shown" : "hidden");
}

void jce_editor_toggle_fullscreen(void)
{
    if (!s_editor.initialized || !s_editor.window)
        return;

    jce_window_toggle_fullscreen(s_editor.window);
}

float jce_editor_get_font_size(void)
{
    return s_editor.font_size;
}

const JcePakArchive *jce_editor_get_pak(void)
{
    return s_editor.pak;
}
