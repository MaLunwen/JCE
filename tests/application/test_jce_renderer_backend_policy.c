/* Startup policy only. No graphics provider, window, config writes or process
 * environment changes are needed to exercise these decisions. */
#include "unity.h"
#include "renderer/jce_renderer_backend_policy_internal.h"

void setUp(void) {}
void tearDown(void) {}

static void backend_tokens_reject_unknown_and_preserve_auto(void)
{
    const struct { const char *name; int backend; } cases[] = {
        {NULL,-1}, {"",-1}, {"unknown",-1}, {"VulkanExtraLongToken",-1},
        {"glx",-1}, {"gl-",-1}, {"gl-stablex",-1}, {"opengl-legacy",-1},
        {"gl-modern",JCE_BACKEND_OPENGL}, {"OPENGL-COMPATIBILITY",JCE_BACKEND_OPENGL}, {"Auto",JCE_BACKEND_AUTO}, {"D3D12",JCE_BACKEND_D3D12},
        {"d3d11",JCE_BACKEND_D3D11}, {"Vulkan",JCE_BACKEND_VULKAN},
        {"Vk",JCE_BACKEND_VULKAN}, {"GL",JCE_BACKEND_OPENGL},
        {"openGL",JCE_BACKEND_OPENGL}, {"GLES",JCE_BACKEND_OPENGLES},
        {"Opengles",JCE_BACKEND_OPENGLES}, {"Metal",JCE_BACKEND_METAL},
        {"WebGPU",JCE_BACKEND_WEBGPU}, {"NOOP",JCE_BACKEND_NOOP}
    };
    char *args[] = {"Demo.exe", "--scene=map", "--jce-backend=gl-compatibility", "--backend=vk", "--"};
    TEST_ASSERT_NULL(jce_renderer_backend_argument(4, NULL));
    TEST_ASSERT_EQUAL_STRING("gl-compatibility", jce_renderer_backend_argument(5, args));
    args[2] = "--backend=bad";
    TEST_ASSERT_EQUAL_STRING("vk", jce_renderer_backend_argument(5, args));
    args[2] = "--";
    TEST_ASSERT_NULL(jce_renderer_backend_argument(5, args));
    const char *tiers[] = {"GL-current","Opengl-modern","gl-stable","OpenGL-Compatibility","gl-compat","gl"};
    const int starts[] = {46,43,31,21,21,46};
    for (size_t i = 0; i < sizeof tiers / sizeof tiers[0]; ++i) {
        int first = -1;
        TEST_ASSERT_EQUAL_INT(JCE_BACKEND_OPENGL, jce_renderer_parse_launch(tiers[i], &first));
        TEST_ASSERT_EQUAL_INT(starts[i], first);
    }
    for (size_t i = 0; i < sizeof cases / sizeof cases[0]; ++i)
        TEST_ASSERT_EQUAL_INT(cases[i].backend, jce_renderer_parse_backend_override(cases[i].name));
}

static void fixed_config_survives_host_auto_and_launch_overrides(void)
{
    JceRendererBackendPolicy p = jce_renderer_backend_policy(
        JCE_BACKEND_D3D11, JCE_BACKEND_VULKAN, JCE_BACKEND_AUTO, -1);
    TEST_ASSERT_EQUAL_INT(JCE_BACKEND_D3D11, p.requested);
    TEST_ASSERT_FALSE(p.remember);
    TEST_ASSERT_FALSE(p.cached);
#if JCE_PLATFORM_WINDOWS && (!defined(JCE_WINXP_LEGACY) || !JCE_WINXP_LEGACY)
    TEST_ASSERT_TRUE(p.gl_window);
#else
    TEST_ASSERT_FALSE(p.gl_window);
#endif
    p = jce_renderer_backend_policy(JCE_BACKEND_OPENGL, JCE_BACKEND_D3D12,
                                    JCE_BACKEND_VULKAN, -1);
    TEST_ASSERT_EQUAL_INT(JCE_BACKEND_VULKAN, p.requested);
    TEST_ASSERT_FALSE(p.remember);
    p = jce_renderer_backend_policy(JCE_BACKEND_D3D12, JCE_BACKEND_D3D11,
                                    JCE_BACKEND_VULKAN, jce_renderer_parse_backend_override("gl"));
    TEST_ASSERT_EQUAL_INT(JCE_BACKEND_OPENGL, p.requested);
    TEST_ASSERT_TRUE(p.gl_window);
    TEST_ASSERT_FALSE(p.remember);
}

static void auto_uses_only_persistable_results(void)
{
    JceRendererBackendPolicy p = jce_renderer_backend_policy(
        JCE_BACKEND_AUTO, JCE_BACKEND_D3D11, JCE_BACKEND_AUTO, -1);
    TEST_ASSERT_TRUE(p.remember);
    TEST_ASSERT_TRUE(p.gl_window);
#if defined(JCE_WINXP_LEGACY) && JCE_WINXP_LEGACY
    TEST_ASSERT_FALSE(p.cached);
    TEST_ASSERT_EQUAL_INT(JCE_BACKEND_AUTO, p.requested);
#else
    TEST_ASSERT_TRUE(p.cached);
    TEST_ASSERT_EQUAL_INT(JCE_BACKEND_D3D11, p.requested);
#endif
    TEST_ASSERT_FALSE(jce_renderer_cacheable_backend(JCE_BACKEND_AUTO));
    TEST_ASSERT_FALSE(jce_renderer_cacheable_backend(JCE_BACKEND_NOOP));
    TEST_ASSERT_FALSE(jce_renderer_cacheable_backend(JCE_BACKEND_WEBGPU));
#if JCE_PLATFORM_WINDOWS
    TEST_ASSERT_FALSE(jce_renderer_cacheable_backend(JCE_BACKEND_METAL));
    TEST_ASSERT_FALSE(jce_renderer_cacheable_backend(JCE_BACKEND_OPENGLES));
#endif
    p = jce_renderer_backend_policy(JCE_BACKEND_AUTO, JCE_BACKEND_NOOP, -1, -1);
    TEST_ASSERT_FALSE(p.cached);
    TEST_ASSERT_TRUE(p.remember);
    TEST_ASSERT_EQUAL_INT(JCE_BACKEND_AUTO, p.requested);
    p = jce_renderer_backend_policy(JCE_BACKEND_AUTO, JCE_BACKEND_AUTO, -1, -1);
    TEST_ASSERT_EQUAL_INT(JCE_BACKEND_AUTO, p.requested);
    TEST_ASSERT_TRUE(p.gl_window);
    TEST_ASSERT_TRUE(p.remember);
}

static void temporary_launch_never_rewrites_auto_cache(void)
{
    TEST_ASSERT_EQUAL_INT(7, JCE_BACKEND_NOOP);
    TEST_ASSERT_EQUAL_INT(8, JCE_BACKEND_WEBGPU);
    for (int i = JCE_BACKEND_AUTO; i <= JCE_BACKEND_WEBGPU; ++i) {
        JceRendererBackendPolicy p = jce_renderer_backend_policy(
            JCE_BACKEND_AUTO, JCE_BACKEND_D3D12, -1, i);
        TEST_ASSERT_EQUAL_INT(i, p.requested);
        TEST_ASSERT_FALSE(p.cached);
        TEST_ASSERT_FALSE(p.remember);
#if JCE_PLATFORM_WINDOWS && (!defined(JCE_WINXP_LEGACY) || !JCE_WINXP_LEGACY)
        TEST_ASSERT_EQUAL_INT(i != JCE_BACKEND_NOOP, p.gl_window);
#else
        TEST_ASSERT_EQUAL_INT(i == JCE_BACKEND_OPENGL || i == JCE_BACKEND_OPENGLES ||
                              i == JCE_BACKEND_AUTO, p.gl_window);
#endif
    }
}

int main(void)
{
    UNITY_BEGIN();
    RUN_TEST(backend_tokens_reject_unknown_and_preserve_auto);
    RUN_TEST(fixed_config_survives_host_auto_and_launch_overrides);
    RUN_TEST(auto_uses_only_persistable_results);
    RUN_TEST(temporary_launch_never_rewrites_auto_cache);
    return UNITY_END();
}
