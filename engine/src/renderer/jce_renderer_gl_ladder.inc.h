/* The app window, so the GL context ladder below can build on the real one.
 * Set by jce_renderer_create() before any attempt; NULL when headless. */
static SDL_Window   *s_gl_ladder_window  = NULL;
static SDL_GLContext s_gl_ladder_context = NULL;
static int           s_gl_ladder_version = 0;

/* SDL hands bgfx an external, unbound WGL context. The last Windows
 * request intentionally has no profile mask. Legacy wglCreateContext may
 * negotiate a much newer compatibility context than its 2.1 request.
 * Every context must still satisfy the loaded shader stock's API floor. */
static int gl_ladder_acquire(bgfx_init_t *init, int maximum)
{
    static const int rungs[] = {46,45,44,43,42,41,40,33,32,31,
#if JCE_PLATFORM_WINDOWS
        21,
#endif
    };
    int start;
    (void)jce_renderer_parse_launch(s_backend_argument ? s_backend_argument : getenv("JCE_BACKEND"), &start);
#if JCE_PLATFORM_WINDOWS
    /* Do not combine a requested PCI ID with a different WGL vendor. */
    init->vendorId = init->deviceId = 0;
#else
    if (JCE_BGFX_OPENGL_VERSION < 31) return 0;
#endif
    if (!s_gl_ladder_window) return 0;
    if (s_gl_ladder_context) {
        init->platformData.context = s_gl_ladder_context;
        return s_gl_ladder_version;
    }

    for (size_t i = 0; i < sizeof(rungs) / sizeof(rungs[0]); ++i) {
        const int rung = rungs[i];
        if (rung > maximum || rung > start) continue;
        if (rung != 21 && rung < JCE_BGFX_OPENGL_VERSION) continue;
        const char *tier = rung == 46 ? "current" : rung >= 43 ? "modern" :
                           rung >= 31 ? "stable" : "compatibility";
        /* Context profiles are defined starting with 3.2. In particular
         * 2.1 needs both mask and flags zero to use the legacy SDL path. */
        if (!SDL_GL_SetAttribute(SDL_GL_CONTEXT_FLAGS, 0) ||
            !SDL_GL_SetAttribute(SDL_GL_CONTEXT_PROFILE_MASK,
                                 rung >= 32 ? SDL_GL_CONTEXT_PROFILE_CORE : 0) ||
            !SDL_GL_SetAttribute(SDL_GL_CONTEXT_MAJOR_VERSION, rung / 10) ||
            !SDL_GL_SetAttribute(SDL_GL_CONTEXT_MINOR_VERSION, rung % 10)) continue;
        SDL_GLContext c = SDL_GL_CreateContext(s_gl_ladder_window);
        if (!c) {
            jce_log_write(JCE_LOG_LEVEL_INFO, LOG_TAG, __FILE__, __LINE__,
                          "GL request=%d.%d unavailable: %s", rung / 10, rung % 10, SDL_GetError());
            continue;
        }
        JceNativeGlGetStringFn gs = (JceNativeGlGetStringFn)SDL_GL_GetProcAddress("glGetString");
        const char *api = gs ? (const char *)gs(0x1F02u) : NULL;
        const char *sl = gs ? (const char *)gs(0x8B8Cu) : NULL;
        const bool meets_floor = jce_renderer_caps_api_publish_probe(JCE_BACKEND_OPENGL, api, sl);
        const JceRendererApiInfo info = jce_renderer_get_api_info();
        const int actual = info.runtime_version.major * 10 + info.runtime_version.minor;
        const char *profile = "unspecified";
        bool profile_ok = true;
        if (actual >= 32) {
            typedef void (GLAPIENTRY *GetInteger)(GLenum, GLint *);
            GetInteger get_integer = (GetInteger)SDL_GL_GetProcAddress("glGetIntegerv");
            GLint mask = 0;
            if (get_integer) get_integer(0x9126u, &mask);
            if (mask & 1) profile = "core";
            else if (mask & 2) profile = "compatibility";
#if JCE_PLATFORM_WINDOWS
            /* A legacy request granted a modern context must retain the
             * compatibility profile. GL 3.1 predates profile selection. */
            if (rung >= 32) profile_ok = (mask & 3) == 1;
            if (rung == 21) profile_ok = (mask & 3) == 2;
#endif
        }
        /* caps normalizes GLSL 1.40 to {1,4}. Require the shader version
         * promised by the application tier even for legacy requests. */
        const int min_glsl = JCE_BGFX_OPENGL_VERSION == 21 ? 12 :
                             JCE_BGFX_OPENGL_VERSION == 31 ? 14 : JCE_BGFX_OPENGL_VERSION;
        const int glsl = info.shader_language_version.major * 10 + info.shader_language_version.minor;
        const bool usable = meets_floor && info.runtime_version_verified && actual >= rung &&
                            info.shader_language_version_verified && glsl >= min_glsl && profile_ok;
        jce_log_write(JCE_LOG_LEVEL_INFO, LOG_TAG, __FILE__, __LINE__,
                      "GL tier=%s request=%d.%d actual=%s profile=%s GLSL=%s usable=%d",
                      tier, rung / 10, rung % 10, api ? api : "unknown", profile,
                      sl ? sl : "unknown", (int)usable);
#if JCE_PLATFORM_WINDOWS
        if (usable) {
            const char *renderer = (const char *)gs(0x1F01u);
            const bool identified = jce_window_match_gl_renderer(renderer, &init->vendorId, &init->deviceId);
            jce_log_write(JCE_LOG_LEVEL_INFO, LOG_TAG, __FILE__, __LINE__,
                "GL context renderer=%s dxgi_unique_match=%d",
                renderer ? renderer : "unknown", (int)identified);
        }
#endif
        /* bgfx binds on its own render thread. Never pass a context which
         * is still current on this thread, including after an error. */
        if (!SDL_GL_MakeCurrent(s_gl_ladder_window, NULL) || !usable) {
            SDL_GL_DestroyContext(c);
            jce_renderer_caps_api_reset();
            continue;
        }
        s_gl_ladder_context = c;
        s_gl_ladder_version = rung;
        init->platformData.context = c;
        return rung;
    }
#if JCE_PLATFORM_WINDOWS
    /* Never let bgfx silently retry an unverified context after exhausting
     * WGL. That path can terminate the process on missing entry points. */
    return -1;
#else
    return 0;
#endif
}

static void gl_ladder_release(void)
{
#if JCE_PLATFORM_APPLE
    if (s_apple_gl_owner) {
        jce_window_apple_gl_release(s_apple_gl_owner);
        s_apple_gl_owner = NULL;
    }
#endif
    if (s_gl_ladder_context) {
        SDL_GL_DestroyContext(s_gl_ladder_context);
        s_gl_ladder_context = NULL;
        s_gl_ladder_version = 0;
    }
}
