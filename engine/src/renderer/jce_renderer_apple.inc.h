/* A Metal layer can be reused for Vulkan. GL and ES need their own SDL
 * context. Do all negotiation before starting allocation/profiler traces. */
static JceWindow *s_apple_gl_owner;

static bool apple_platform_data(JceWindow *window, bgfx_renderer_type_t type,
                                bgfx_platform_data_t *pd, uint32_t *w, uint32_t *h)
{
    if (type == BGFX_RENDERER_TYPE_NOOP) return true;
    const bool desktop = type == BGFX_RENDERER_TYPE_OPENGL;
    const bool gl = desktop || type == BGFX_RENDERER_TYPE_OPENGLES;
    JceAppleGlBridge *bridge = NULL;
    if (!jce_window_apple_prepare(window, gl, &bridge)) {
        LOG_WARN(LOG_TAG, "Apple surface unavailable for %s: %s",
                 bgfx_get_renderer_name(type), SDL_GetError());
        return false;
    }
    JceNativeWindow native = {0};
    jce_window_get_native(window, &native);
    jce_window_get_size(window, w, h);
    if (!native.nwh || !*w || !*h) {
        jce_window_apple_gl_release(window);
        return false;
    }
    if (gl) {
        JceNativeGlGetStringFn gs = (JceNativeGlGetStringFn)bridge->get_proc(bridge->user,"glGetString");
        const char *api = gs ? (const char *)gs(0x1F02u) : NULL;
        const char *lang = gs ? (const char *)gs(0x8B8Cu) : NULL;
        const bool admitted = jce_renderer_caps_api_publish_probe(
            desktop ? JCE_BACKEND_OPENGL : JCE_BACKEND_OPENGLES, api, lang);
        const JceRendererApiInfo info = jce_renderer_get_api_info();
        const int version = info.runtime_version.major * 10 + info.runtime_version.minor;
        const int shader = info.shader_language_version.major * 10 + info.shader_language_version.minor;
        if (!admitted || !info.runtime_version_verified || !info.shader_language_version_verified ||
            version < (desktop ? 32 : 30) || shader < (desktop ? 15 : 30)) {
            jce_window_apple_gl_release(window);
            jce_renderer_caps_api_reset();
            return false;
        }
        s_apple_gl_owner = window;
    }
    pd->nwh = native.nwh;
    pd->ndt = native.ndt;
    pd->context = bridge;
    bgfx_set_platform_data(pd);
    return true;
}
