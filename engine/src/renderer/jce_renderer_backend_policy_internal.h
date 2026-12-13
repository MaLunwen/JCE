/* Private launch selection shared by the renderer and the engine window owner. */
#ifndef JCE_RENDERER_BACKEND_POLICY_INTERNAL_H
#define JCE_RENDERER_BACKEND_POLICY_INTERNAL_H
#include <jce/renderer/jce_renderer_caps.h>
#include <string.h>

/* A tier specifies the first context request. Drivers may return a newer
 * version, particularly for a legacy WGL context without a profile mask. */
static inline int jce_renderer_parse_launch(const char *value, int *gl_start)
{
    if (gl_start) *gl_start = 46;
    if (!value || !*value) return -1;
    char name[32];
    size_t i;
    for (i = 0; value[i]; ++i) {
        if (i + 1 >= sizeof(name)) return -1;
        const char c = value[i];
        name[i] = (char)(c >= 'A' && c <= 'Z' ? c + ('a' - 'A') : c);
    }
    name[i] = '\0';
    if (!strcmp(name, "auto")) return JCE_BACKEND_AUTO;
    if (!strcmp(name, "d3d11")) return JCE_BACKEND_D3D11;
    if (!strcmp(name, "d3d12")) return JCE_BACKEND_D3D12;
    if (!strcmp(name, "vulkan") || !strcmp(name, "vk")) return JCE_BACKEND_VULKAN;
    if (!strcmp(name, "opengl") || !strcmp(name, "gl")) return JCE_BACKEND_OPENGL;
    if (!strncmp(name, "gl-", 3) || !strncmp(name, "opengl-", 7)) {
        const char *tier = name + (name[0] == 'g' ? 3 : 7);
        int start;
        if (!strcmp(tier, "current")) start = 46;
        else if (!strcmp(tier, "modern")) start = 43;
        else if (!strcmp(tier, "stable")) start = 31;
        else if (!strcmp(tier, "compatibility") || !strcmp(tier, "compat")) start = 21;
        else return -1;
        if (gl_start) *gl_start = start;
        return JCE_BACKEND_OPENGL;
    }
    if (!strcmp(name, "opengles") || !strcmp(name, "gles")) return JCE_BACKEND_OPENGLES;
    if (!strcmp(name, "metal")) return JCE_BACKEND_METAL;
    if (!strcmp(name, "webgpu")) return JCE_BACKEND_WEBGPU;
    if (!strcmp(name, "noop")) return JCE_BACKEND_NOOP;
    return -1;
}

/* A real AUTO request differs from an absent or unrecognized override. */
static inline int jce_renderer_parse_backend_override(const char *value)
{
    return jce_renderer_parse_launch(value, NULL);
}

/* Only consume inline engine switches. A split value could be the app's
 * first document, and everything following -- belongs to the application. */
static inline const char *jce_renderer_backend_argument(int argc, char *const argv[])
{
    for (int i = 1; argv && i < argc; ++i) {
        const char *arg = argv[i];
        if (!arg) continue;
        if (!strcmp(arg, "--")) break;
        const char *value = !strncmp(arg, "--jce-backend=", 14) ? arg + 14 :
                            !strncmp(arg, "--backend=", 10) ? arg + 10 : NULL;
        if (value && jce_renderer_parse_backend_override(value) >= 0) return value;
    }
    return NULL;
}

/* Borrowed only during synchronous window and renderer initialization. */
void jce_renderer_set_launch_argument_internal(const char *token);

/* Browser URL takes precedence over the environment. Only the renderer
 * enforces a WebGL-only request and emits override diagnostics. */
int jce_renderer_backend_override_internal(bool *webgl_only);

typedef struct JceRendererBackendPolicy {
    JceRendererBackend requested;
    bool remember, cached, gl_window;
} JceRendererBackendPolicy;

static inline bool jce_renderer_cacheable_backend(JceRendererBackend backend)
{
    /* Keep to the backend names the INI codec can round-trip. */
#if JCE_PLATFORM_WINDOWS
    return backend == JCE_BACKEND_D3D12 || backend == JCE_BACKEND_D3D11 ||
           backend == JCE_BACKEND_VULKAN || backend == JCE_BACKEND_OPENGL;
#else
    return backend >= JCE_BACKEND_D3D11 && backend <= JCE_BACKEND_METAL;
#endif
}

static inline JceRendererBackendPolicy jce_renderer_backend_policy(
    JceRendererBackend configured, JceRendererBackend remembered, int host, int launch)
{
    JceRendererBackendPolicy policy = {0};
    /* Host AUTO clears the override. Environment/URL AUTO deliberately
     * walks the chain again for this launch only. */
    policy.requested = launch >= 0 ? (JceRendererBackend)launch :
        host > JCE_BACKEND_AUTO ? (JceRendererBackend)host : configured;
    policy.remember = launch < 0 && policy.requested == JCE_BACKEND_AUTO;
#if !defined(JCE_WINXP_LEGACY) || !JCE_WINXP_LEGACY
    if (policy.remember && jce_renderer_cacheable_backend(remembered)) {
        policy.cached = true;
        policy.requested = remembered;
    }
#else
    (void)remembered;
#endif
    policy.gl_window = policy.cached || policy.requested == JCE_BACKEND_AUTO ||
        policy.requested == JCE_BACKEND_OPENGL || policy.requested == JCE_BACKEND_OPENGLES;
#if JCE_PLATFORM_WINDOWS && (!defined(JCE_WINXP_LEGACY) || !JCE_WINXP_LEGACY)
    /* A failed explicit request can also reach the WGL version ladder. */
    policy.gl_window = policy.requested != JCE_BACKEND_NOOP;
#elif JCE_PLATFORM_APPLE
    /* Fresh Auto starts on a CAMetalLayer. UIKit cannot host a probe
     * window alongside the primary window on the same display. */
    policy.gl_window = policy.requested == JCE_BACKEND_OPENGL ||
                       policy.requested == JCE_BACKEND_OPENGLES;
#endif
    return policy;
}
#endif
