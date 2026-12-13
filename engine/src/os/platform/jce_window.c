/*
 * jce_window.c  Cross-platform SDL3 window management.
 */

#include <jce/os/core/jce_log.h>
#include <jce/os/core/jce_env.h>
#include <jce/os/platform/jce_window.h>

#include "jce_window_internal.h"
#include "os/core/jce_memory.h"

#include <SDL3/SDL_metal.h>
#include <string.h>
#include <math.h>
#if defined(_WIN32)
#include <windows.h>
#endif
#if JCE_PLATFORM_WEB && defined(__EMSCRIPTEN__)
#include <emscripten/emscripten.h>

EM_JS(int, jce_web_prefers_reduced_motion, (void), {
    return typeof globalThis.matchMedia === 'function' &&
        globalThis.matchMedia('(prefers-reduced-motion: reduce)').matches ? 1 : 0;
});

/* SDL leaves fixed CSS pixel dimensions on a fill-document canvas when
 * moving from high DPI back to 1x. The backing store still resizes. */
EM_JS(void, jce_web_restore_fill_extent, (const char *selector), {
    const canvas = document.querySelector(UTF8ToString(selector));
    if (canvas) {
        canvas.style.width = '100%';
        canvas.style.height = '100%';
    }
});

EM_JS(void, jce_web_notify_sdl_resize, (void), {
    window.dispatchEvent(new Event('resize'));
});
#endif

/* Verify JCE_WINDOW_* flags match SDL_WINDOW_* at compile time (C99-safe). */
#define JCE_SASSERT(cond, tag) typedef char jce_sa_##tag[(cond) ? 1 : -1]
JCE_SASSERT(JCE_WINDOW_FULLSCREEN == SDL_WINDOW_FULLSCREEN, win_fs);
JCE_SASSERT(JCE_WINDOW_RESIZABLE == SDL_WINDOW_RESIZABLE, win_rs);
JCE_SASSERT(JCE_WINDOW_MAXIMIZED == SDL_WINDOW_MAXIMIZED, win_mx);
JCE_SASSERT(JCE_WINDOW_BORDERLESS == SDL_WINDOW_BORDERLESS, win_bl);
JCE_SASSERT(JCE_WINDOW_HIDDEN == SDL_WINDOW_HIDDEN, win_hd);
JCE_SASSERT(JCE_WINDOW_OPENGL == SDL_WINDOW_OPENGL, win_gl);
JCE_SASSERT(JCE_WINDOW_NOT_FOCUSABLE == SDL_WINDOW_NOT_FOCUSABLE, win_nf);
JCE_SASSERT(JCE_WINDOW_INPUT_FOCUS == SDL_WINDOW_INPUT_FOCUS, win_if);
#undef JCE_SASSERT

#define LOG_TAG "jce_window"

#ifdef __APPLE__
#include <TargetConditionals.h>
#endif

struct JceWindow {
    SDL_Window *sdl_win;
#if JCE_PLATFORM_APPLE
    SDL_MetalView metal_view;
    SDL_WindowFlags apple_flags;
    SDL_GLContext apple_gl;
    JceAppleGlBridge apple_bridge;
#endif
    int         logical_w;
    int         logical_h;
    uint32_t    pixel_w;
    uint32_t    pixel_h;
    uint32_t    point_w;
    uint32_t    point_h;
#if JCE_PLATFORM_WEB && defined(__EMSCRIPTEN__)
    float       web_pixel_ratio;
#endif
};

/* SDL point size is actual event space, not configured logical layout. */
static void window_cache_point_size(JceWindow *win)
{
    int w = 0, h = 0;
    win->point_w = win->point_h = 0;
    if (win->sdl_win && SDL_GetWindowSize(win->sdl_win, &w, &h) && w > 0 && h > 0) {
        win->point_w = (uint32_t)w;
        win->point_h = (uint32_t)h;
    }
}

#if JCE_PLATFORM_APPLE
#include "jce_window_apple.inc.h"
#endif

JceWindow *jce_window_create(const JceWindowConfig *cfg)
{
    JceWindow *win = (JceWindow *)JCE_CALLOC(1, sizeof(*win));
    if (!win) return NULL;

    win->logical_w = cfg->logical_w;
    win->logical_h = cfg->logical_h;

    uint64_t flags = cfg->flags;
#if JCE_PLATFORM_WEB
    /* SDL owns the full-document CSS extent and the physical backing store.
     * Keep input in logical points while presenting at the browser's scale. */
    if (cfg->flags & JCE_WINDOW_RESIZABLE)
        flags |= SDL_WINDOW_FILL_DOCUMENT | SDL_WINDOW_HIGH_PIXEL_DENSITY;
#endif
#if JCE_PLATFORM_APPLE
    win->apple_flags = flags;
    const bool gl = (flags & SDL_WINDOW_OPENGL) != 0;
    if (!apple_open_surface(win, cfg->title, cfg->logical_w, cfg->logical_h, gl))
        (void)apple_open_surface(win, cfg->title, cfg->logical_w, cfg->logical_h, !gl);
#else
    win->sdl_win = SDL_CreateWindow(cfg->title,
                                    cfg->logical_w, cfg->logical_h,
                                    flags);
#endif
    if (!win->sdl_win) {
        LOG_ERROR(LOG_TAG, "SDL_CreateWindow failed: %s", SDL_GetError());
        JCE_FREE(win);
        return NULL;
    }

    /* Query actual pixel size (may differ from logical on HiDPI). */
    int pw, ph;
    SDL_GetWindowSizeInPixels(win->sdl_win, &pw, &ph);
    win->pixel_w = (uint32_t)pw;
    win->pixel_h = (uint32_t)ph;
    window_cache_point_size(win);
#if JCE_PLATFORM_WEB && defined(__EMSCRIPTEN__)
    if (flags & SDL_WINDOW_RESIZABLE)
        win->web_pixel_ratio = (float)emscripten_get_device_pixel_ratio();
#endif

    /* Explicit performance observation survives DIST INFO stripping. The
     * usual window bootstrap retains its ordinary log policy. */
    if (jce_env_flag_enabled(SDL_getenv("JCE_PERF_LOG"))) {
        jce_log_write(JCE_LOG_LEVEL_INFO, LOG_TAG, __FILE__, __LINE__,
            "window created (%ux%u logical, %ux%u points, %ux%u pixels)",
            win->logical_w, win->logical_h, win->point_w, win->point_h, win->pixel_w, win->pixel_h);
    } else {
        LOG_INFO(LOG_TAG, "window created (%ux%u logical, %ux%u points, %ux%u pixels)",
                 win->logical_w, win->logical_h, win->point_w, win->point_h, win->pixel_w, win->pixel_h);
    }

    return win;
}

bool jce_window_prefers_reduced_motion(void)
{
#if JCE_PLATFORM_WEB && defined(__EMSCRIPTEN__)
    return jce_web_prefers_reduced_motion() != 0;
#elif defined(_WIN32) && defined(SPI_GETCLIENTAREAANIMATION)
    BOOL enabled = TRUE;
    return SystemParametersInfoW(SPI_GETCLIENTAREAANIMATION, 0, &enabled, 0) && !enabled;
#else
    return false;
#endif
}

uint32_t JCE_CALL jce_window_get_id(const JceWindow *win)
{
    return win && win->sdl_win ? SDL_GetWindowID(win->sdl_win) : 0;
}

bool jce_window_get_flags(const JceWindow *win, uint32_t *out_flags)
{
    if (!win || !win->sdl_win || !out_flags) return false;
    const uint32_t supported = JCE_WINDOW_FULLSCREEN | JCE_WINDOW_OPENGL |
        JCE_WINDOW_HIDDEN | JCE_WINDOW_BORDERLESS | JCE_WINDOW_RESIZABLE |
        JCE_WINDOW_MINIMIZED | JCE_WINDOW_MAXIMIZED | JCE_WINDOW_HIGH_PIXEL_DENSITY |
        JCE_WINDOW_NOT_FOCUSABLE | JCE_WINDOW_INPUT_FOCUS;
    const SDL_WindowFlags observed = SDL_GetWindowFlags(win->sdl_win);
    *out_flags = (uint32_t)(observed & (uint64_t)supported);
    return true;
}

void jce_window_destroy(JceWindow *win)
{
    if (!win) return;
    LOG_INFO(LOG_TAG, "window destroyed");
#if JCE_PLATFORM_APPLE
    apple_close_surface(win);
#else
    if (win->sdl_win) SDL_DestroyWindow(win->sdl_win);
#endif
    JCE_FREE(win);
}

SDL_Window *jce_window_sdl(JceWindow *win)
{
    return win ? win->sdl_win : NULL;
}

void jce_window_get_size(JceWindow *win, uint32_t *w, uint32_t *h)
{
    if (w) *w = win ? win->pixel_w : 0;
    if (h) *h = win ? win->pixel_h : 0;
}

void jce_window_get_point_size(const JceWindow *win, uint32_t *w, uint32_t *h)
{
    if (w) *w = win ? win->point_w : 0;
    if (h) *h = win ? win->point_h : 0;
}

bool jce_window_point_to_pixels(const JceWindow *win, float x, float y,
                                float *out_x, float *out_y)
{
    if (!win || !out_x || !out_y || !win->point_w || !win->point_h ||
        !win->pixel_w || !win->pixel_h || !isfinite(x) || !isfinite(y)) return false;
    const float px = (float)((double)x * win->pixel_w / win->point_w);
    const float py = (float)((double)y * win->pixel_h / win->point_h);
    if (!isfinite(px) || !isfinite(py)) return false;
    *out_x = px; *out_y = py;
    return true;
}

void jce_window_get_safe_area(JceWindow *win, int *x, int *y, int *w, int *h)
{
    /* The fallback is the FULL DRAWABLE, not zero.  A caller that has to
     * distinguish "no safe area reported" from "the safe area is empty" would
     * write that test once per call site and get it wrong somewhere; a rect
     * that is always usable removes the question.  On desktop this fallback IS
     * the correct answer, which is why the desktop path needs no branch. */
    int sx = 0, sy = 0;
    int sw = win ? (int)win->pixel_w : 0;
    int sh = win ? (int)win->pixel_h : 0;

    if (win && win->sdl_win) {
        SDL_Rect r;
        if (SDL_GetWindowSafeArea(win->sdl_win, &r) &&
            r.w > 0 && r.h > 0) {
            /* SDL reports the safe area in the window's LOGICAL coordinates
             * while pixel_w/pixel_h are the drawable's, and on a HiDPI phone
             * those differ by the display scale.  Scaling here keeps every
             * caller in one coordinate space -- pixels -- because a rect that
             * silently changes units between platforms is the kind of thing
             * that lays out correctly on the machine it was written on. */
            int lw = 0, lh = 0;
            SDL_GetWindowSize(win->sdl_win, &lw, &lh);
            if (lw > 0 && lh > 0 && sw > 0 && sh > 0) {
                const float fx = (float)sw / (float)lw;
                const float fy = (float)sh / (float)lh;
                sx = (int)((float)r.x * fx);
                sy = (int)((float)r.y * fy);
                sw = (int)((float)r.w * fx);
                sh = (int)((float)r.h * fy);
            } else {
                sx = r.x; sy = r.y; sw = r.w; sh = r.h;
            }
        }
    }

    if (x) *x = sx;
    if (y) *y = sy;
    if (w) *w = sw;
    if (h) *h = sh;
}

void jce_window_set_title(JceWindow *win, const char *title)
{
    if (!win || !win->sdl_win || !title) return;
    SDL_SetWindowTitle(win->sdl_win, title);
}

void jce_window_get_logical(JceWindow *win, int *w, int *h)
{
    if (w) *w = win ? win->logical_w : 0;
    if (h) *h = win ? win->logical_h : 0;
}

void jce_window_get_native(const JceWindow *win, JceNativeWindow *out)
{
    if (!win || !out) return;
    memset(out, 0, sizeof(*out));

    SDL_PropertiesID props = SDL_GetWindowProperties(win->sdl_win);

#if defined(__ANDROID__)
    out->nwh = SDL_GetPointerProperty(props,
        SDL_PROP_WINDOW_ANDROID_WINDOW_POINTER, NULL);

#elif defined(__APPLE__)
    if (win->metal_view) {
        out->nwh = SDL_Metal_GetLayer(win->metal_view);
    } else {
  #if TARGET_OS_IPHONE
        out->nwh = SDL_GetPointerProperty(props,
            SDL_PROP_WINDOW_UIKIT_WINDOW_POINTER, NULL);
  #else
        out->nwh = SDL_GetPointerProperty(props,
            SDL_PROP_WINDOW_COCOA_WINDOW_POINTER, NULL);
  #endif
    }

#elif defined(__EMSCRIPTEN__)
    /* bgfx's HTML5 GL context uses nwh as a CSS selector string.
       Must match the <canvas id="canvas"> in web-shell.html. */
    out->nwh = (void *)"#canvas";

#elif defined(_WIN32)
    out->nwh = SDL_GetPointerProperty(props,
        SDL_PROP_WINDOW_WIN32_HWND_POINTER, NULL);

#elif defined(__linux__)
    /* Try Wayland first, fall back to X11. */
    void *wl_display = SDL_GetPointerProperty(props,
        SDL_PROP_WINDOW_WAYLAND_DISPLAY_POINTER, NULL);
    if (wl_display) {
        out->ndt = wl_display;
        out->nwh = SDL_GetPointerProperty(props,
            SDL_PROP_WINDOW_WAYLAND_SURFACE_POINTER, NULL);
    } else {
        out->ndt = SDL_GetPointerProperty(props,
            SDL_PROP_WINDOW_X11_DISPLAY_POINTER, NULL);
        out->nwh = (void *)(uintptr_t)SDL_GetNumberProperty(props,
            SDL_PROP_WINDOW_X11_WINDOW_NUMBER, 0);
    }
#endif
}

#if JCE_PLATFORM_WEB && defined(__EMSCRIPTEN__)
void jce_window_sync_web_pixel_ratio(JceWindow *win)
{
    if (!win || win->web_pixel_ratio <= 0.0f) return;
    const float ratio = (float)emscripten_get_device_pixel_ratio();
    if (!(ratio > 0.0f) || !isfinite(ratio) || ratio == win->web_pixel_ratio)
        return;
    /* SDL's Emscripten window resize callback skips fullscreen. Recheck the
     * browser ratio after it exits so the current canvas policy can apply it. */
    if (SDL_GetWindowFlags(win->sdl_win) & SDL_WINDOW_FULLSCREEN) return;

    win->web_pixel_ratio = ratio;
    if (ratio == 1.0f) {
        const char *selector = SDL_GetStringProperty(SDL_GetWindowProperties(win->sdl_win),
            SDL_PROP_WINDOW_EMSCRIPTEN_CANVAS_ID_STRING, NULL);
        if (selector) jce_web_restore_fill_extent(selector);
    }
    int w = 0, h = 0, pw = 0, ph = 0;
    if (SDL_GetWindowSize(win->sdl_win, &w, &h) &&
        SDL_GetWindowSizeInPixels(win->sdl_win, &pw, &ph) &&
        w > 0 && h > 0 && pw == SDL_lroundf((float)w * ratio) &&
        ph == SDL_lroundf((float)h * ratio))
        return; /* The browser's own resize already refreshed SDL. */

    /* A browser can change DPR without window.resize or a media-query change.
     * Let SDL update its internal ratio, canvas, and logical input space. */
    jce_web_notify_sdl_resize();
}
#endif

void jce_window_handle_resize(JceWindow *win, uint32_t w, uint32_t h)
{
    if (!win) return;
    win->pixel_w = w;
    win->pixel_h = h;
    window_cache_point_size(win);
#if defined(__APPLE__) && TARGET_OS_IPHONE
    /* Keep logical size in sync with iOS drawable size. */
    win->logical_w = (int)w;
    win->logical_h = (int)h;
#else
    /* Keep logical height fixed, adapt width to new aspect ratio. */
    if (h > 0)
        win->logical_w = (int)((float)win->logical_h * (float)w / (float)h);
#endif
}

void jce_window_calc_viewport(const JceWindow *win,
                              uint16_t *vp_x, uint16_t *vp_y,
                              uint16_t *vp_w, uint16_t *vp_h)
{
    if (!win) return;
    /* Full backbuffer  no letterboxing. */
    if (vp_x) *vp_x = 0;
    if (vp_y) *vp_y = 0;
    if (vp_w) *vp_w = (uint16_t)win->pixel_w;
    if (vp_h) *vp_h = (uint16_t)win->pixel_h;
}

void jce_window_set_icon_rgba8(JceWindow *win, const void *pixels, int w, int h)
{
    if (!win || !win->sdl_win || !pixels || w <= 0 || h <= 0) return;

#ifdef __EMSCRIPTEN__
    /* SDL3's Emscripten SDL_SetWindowIcon uses MAIN_THREAD_EM_ASM with an
       `instanceof SharedArrayBuffer` guard that throws ReferenceError when
       the browser lacks cross-origin isolation.  Browser favicons should be
       set in the HTML shell instead. */
    (void)pixels; (void)w; (void)h;
    return;
#else
    /* SDL_CreateSurfaceFrom does not copy, and SDL_SetWindowIcon does not
     * retain — so the surface only has to outlive the call, and the caller's
     * buffer only has to outlive this function. */
    SDL_Surface *icon = SDL_CreateSurfaceFrom(w, h, SDL_PIXELFORMAT_RGBA32,
                                              (void *)pixels, w * 4);
    if (!icon) {
        LOG_WARN(LOG_TAG, "icon surface failed: %s", SDL_GetError());
        return;
    }
    SDL_SetWindowIcon(win->sdl_win, icon);
    SDL_DestroySurface(icon);
#endif
}
void jce_window_toggle_fullscreen(JceWindow *win)
{
    if (!win || !win->sdl_win) return;

    bool is_fs = (SDL_GetWindowFlags(win->sdl_win) & SDL_WINDOW_FULLSCREEN) != 0;
    /* SDL3: passing NULL display mode = borderless desktop fullscreen.
     * The transition is async; do NOT call SDL_SyncWindow here — it pumps
     * events recursively which re-enters the resize watcher / render frame
     * and crashes. SDL will deliver SDL_EVENT_WINDOW_ENTER_FULLSCREEN /
     * PIXEL_SIZE_CHANGED on the next normal event pump and the watcher
     * picks it up safely. */
    SDL_SetWindowFullscreen(win->sdl_win, !is_fs);
    /* Do NOT proactively query SDL_GetWindowSizeInPixels here.
     * On Windows, SetWindowPos (called by SDL_SetWindowFullscreen) sends
     * WM_SIZE synchronously, which means GetClientRect already returns the
     * new fullscreen size before SDL_SetWindowFullscreen returns.  Updating
     * win->pixel_w/h to the new size while bgfx still has the old backbuffer
     * fools the reconcile check in jce_engine_iterate into seeing no mismatch
     * (both JceWindow and SDL report the new size), so bgfx_reset is never
     * called.  The result is view rects set for 1920x1080 in a 1280x720
     * backbuffer: old content in the top-left corner, rest black.
     *
     * Leave win->pixel_w/h at the old size.  The resize watcher (fired between
     * frames when s_in_render_frame==0) or the iterate reconcile check will
     * detect the SDL vs JceWindow mismatch and call jce_renderer_resize. */
}

bool jce_window_is_fullscreen(const JceWindow *win)
{
    if (!win || !win->sdl_win) return false;
    return (SDL_GetWindowFlags(win->sdl_win) & SDL_WINDOW_FULLSCREEN) != 0;
}

void jce_window_set_relative_mouse_mode(JceWindow *win, bool enabled)
{
    if (!win || !win->sdl_win) return;
    SDL_SetWindowRelativeMouseMode(win->sdl_win, enabled);
}

void jce_window_set_mouse_grab(JceWindow *win, bool enabled)
{
    if (!win || !win->sdl_win) return;
    SDL_SetWindowMouseGrab(win->sdl_win, enabled);
}

void jce_window_warp_mouse(JceWindow *win, int x, int y)
{
    if (!win || !win->sdl_win) return;
    SDL_WarpMouseInWindow(win->sdl_win, (float)x, (float)y);
}

void jce_window_set_mouse_rect(JceWindow *win, int x, int y, int w, int h)
{
    if (!win || !win->sdl_win) return;
    if (w <= 0 || h <= 0) {
        SDL_SetWindowMouseRect(win->sdl_win, NULL);
        return;
    }
    SDL_Rect r;
    r.x = x; r.y = y; r.w = w; r.h = h;
    SDL_SetWindowMouseRect(win->sdl_win, &r);
}

float jce_window_get_dpi_scale(const JceWindow *win)
{
    if (!win || !win->sdl_win) return 1.0f;

    /* SDL3: display content scale factor is the ratio between
       physical pixels and device-independent points.  This is
       the most reliable DPI indicator across platforms. */
    SDL_DisplayID display = SDL_GetDisplayForWindow(win->sdl_win);
    if (display) {
        float scale = SDL_GetDisplayContentScale(display);
        if (scale > 0.0f) return scale;
    }

    /* Fallback: derive from pixel/logical size ratio. */
    if (win->logical_w > 0 && win->pixel_w > 0) {
        float ratio = (float)win->pixel_w / (float)win->logical_w;
        if (ratio > 0.5f) return ratio;
    }

    return 1.0f;
}

bool jce_window_start_text_input(JceWindow *win)
{
    if (!win || !win->sdl_win) return false;
    return SDL_StartTextInput(win->sdl_win);
}

bool jce_window_stop_text_input(JceWindow *win)
{
    if (!win || !win->sdl_win) return false;
    return SDL_StopTextInput(win->sdl_win);
}
