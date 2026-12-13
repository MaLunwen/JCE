/* Included only by jce_window.c. UIKit permits one window per display.
 * Switch surfaces only during renderer selection, before input is attached. */
static bool apple_make_current(void *user)
{
    JceWindow *win = user;
    return SDL_GL_MakeCurrent(win->sdl_win, win->apple_gl);
}
static bool apple_swap(void *user)
{
    return SDL_GL_SwapWindow(((JceWindow *)user)->sdl_win);
}
static JceAppleGlProc apple_get_proc(void *user, const char *name)
{
    (void)user;
    return (JceAppleGlProc)SDL_GL_GetProcAddress(name);
}
static uint32_t apple_framebuffer(void *user)
{
#if JCE_PLATFORM_IOS
    const SDL_PropertiesID props = SDL_GetWindowProperties(((JceWindow *)user)->sdl_win);
    const Sint64 value = SDL_GetNumberProperty(props, SDL_PROP_WINDOW_UIKIT_OPENGL_FRAMEBUFFER_NUMBER, -1);
    return value > 0 && value < UINT32_MAX ? (uint32_t)value : UINT32_MAX;
#else
    (void)user;
    return 0;
#endif
}
static bool apple_swap_interval(void *user, int interval)
{
    (void)user;
    return SDL_GL_SetSwapInterval(interval);
}

void jce_window_apple_gl_release(JceWindow *win)
{
    if (win && win->apple_gl) {
        SDL_GL_DestroyContext(win->apple_gl);
        win->apple_gl = NULL;
        memset(&win->apple_bridge, 0, sizeof(win->apple_bridge));
    }
}

static void apple_close_surface(JceWindow *win)
{
    jce_window_apple_gl_release(win);
    if (win->metal_view) SDL_Metal_DestroyView(win->metal_view);
    win->metal_view = NULL;
    if (win->sdl_win) SDL_DestroyWindow(win->sdl_win);
    win->sdl_win = NULL;
}

static bool apple_open_surface(JceWindow *win, const char *title, int w, int h, bool gl)
{
    /* SDL rejects any combination of these three bits. Both the Metal and
     * Vulkan providers here receive the same CAMetalLayer, never a VkSurface. */
    const SDL_WindowFlags base = win->apple_flags &
        ~(SDL_WINDOW_OPENGL | SDL_WINDOW_METAL | SDL_WINDOW_VULKAN);
    win->sdl_win = SDL_CreateWindow(title, w, h, base | (gl ? SDL_WINDOW_OPENGL : SDL_WINDOW_METAL));
    if (!win->sdl_win) return false;
    if (!gl) {
        win->metal_view = SDL_Metal_CreateView(win->sdl_win);
        if (!win->metal_view || !SDL_Metal_GetLayer(win->metal_view)) {
            apple_close_surface(win);
            return false;
        }
    }
    window_cache_point_size(win);
    int pw = 0, ph = 0;
    if (SDL_GetWindowSizeInPixels(win->sdl_win, &pw, &ph) && pw > 0 && ph > 0) {
        win->pixel_w = (uint32_t)pw;
        win->pixel_h = (uint32_t)ph;
#if JCE_PLATFORM_IOS
        win->logical_w = pw;
        win->logical_h = ph;
#endif
    }
    return true;
}

static bool apple_open_gl_context(JceWindow *win)
{
#if JCE_PLATFORM_IOS
    const int versions[] = {30};
    const int profile = SDL_GL_CONTEXT_PROFILE_ES;
#else
    const int versions[] = {41, 32};
    const int profile = SDL_GL_CONTEXT_PROFILE_CORE;
#endif
    for (size_t i = 0; i < sizeof(versions)/sizeof(versions[0]); ++i) {
        if (!SDL_GL_SetAttribute(SDL_GL_CONTEXT_PROFILE_MASK, profile) ||
            !SDL_GL_SetAttribute(SDL_GL_CONTEXT_FLAGS, 0) ||
            !SDL_GL_SetAttribute(SDL_GL_CONTEXT_MAJOR_VERSION, versions[i] / 10) ||
            !SDL_GL_SetAttribute(SDL_GL_CONTEXT_MINOR_VERSION, versions[i] % 10) ||
            !SDL_GL_SetAttribute(SDL_GL_DOUBLEBUFFER, 1) ||
            !SDL_GL_SetAttribute(SDL_GL_DEPTH_SIZE, 24) ||
            !SDL_GL_SetAttribute(SDL_GL_STENCIL_SIZE, 8)) continue;
        win->apple_gl = SDL_GL_CreateContext(win->sdl_win);
        if (!win->apple_gl) continue;
        if (apple_make_current(win) && apple_framebuffer(win) != UINT32_MAX) {
            const JceAppleGlBridge bridge = {
                win, apple_make_current, apple_swap, apple_get_proc,
                apple_framebuffer, apple_swap_interval
            };
            win->apple_bridge = bridge;
            return true;
        }
        jce_window_apple_gl_release(win);
    }
    return false;
}

bool jce_window_apple_prepare(JceWindow *win, bool gl, JceAppleGlBridge **out)
{
    *out = NULL;
    if (!win || !win->sdl_win) return false;
    if (gl != (win->metal_view == NULL)) {
        const char *title = SDL_GetWindowTitle(win->sdl_win);
        if (!title) return false;
        const size_t size = strlen(title) + 1;
        char *copy = JCE_MALLOC(size);
        if (!copy) return false;
        memcpy(copy, title, size);
        const int w = win->point_w ? (int)win->point_w : win->logical_w;
        const int h = win->point_h ? (int)win->point_h : win->logical_h;
        apple_close_surface(win);
        const bool ok = apple_open_surface(win, copy, w, h, gl);
        if (!ok) (void)apple_open_surface(win, copy, w, h, !gl);
        JCE_FREE(copy);
        if (!ok) return false;
    }
    if (!gl) return true;
    if (!win->apple_gl && !apple_open_gl_context(win)) return false;
    *out = &win->apple_bridge;
    return true;
}
