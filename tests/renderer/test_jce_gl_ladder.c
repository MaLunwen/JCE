/* Exercise the shipping WGL context owner without a window or graphics driver.
 * Caps supplies normalized versions here. Its parser has separate tests. */
#include "unity.h"
#include <SDL3/SDL_video.h>
#include <bgfx/c99/bgfx.h>
#include "os/platform/jce_gl_entry_native_internal.h"
#include "renderer/jce_renderer_backend_policy_internal.h"

static const char *s_backend_argument;
static bgfx_init_t init;
static struct {
    const char *environment;
    JceRendererApiInfo reply;
    int major, minor, flags, mask, returned_mask, highest_request;
    int requests[12], count, created, destroyed, resets, bindings;
    bool meets_floor, fail_detach, live, current;
} driver;

static bool set_attribute(SDL_GLAttr attr, int value)
{
    switch (attr) {
    case SDL_GL_CONTEXT_FLAGS: driver.flags = value; break;
    case SDL_GL_CONTEXT_PROFILE_MASK: driver.mask = value; break;
    case SDL_GL_CONTEXT_MAJOR_VERSION: driver.major = value; break;
    case SDL_GL_CONTEXT_MINOR_VERSION: driver.minor = value; break;
    default: TEST_FAIL_MESSAGE("Unexpected GL context attribute");
    }
    return true;
}

static SDL_GLContext create_context(SDL_Window *window)
{
    const int rung = driver.major * 10 + driver.minor;
    TEST_ASSERT_NOT_NULL(window);
    TEST_ASSERT_FALSE(driver.live);
    TEST_ASSERT_EQUAL_INT(0, driver.flags);
    TEST_ASSERT_EQUAL_INT(rung >= 32 ? SDL_GL_CONTEXT_PROFILE_CORE : 0, driver.mask);
    driver.flags = driver.mask = -1;
    TEST_ASSERT_LESS_THAN_INT(12, driver.count);
    driver.requests[driver.count++] = rung;
    if (rung > driver.highest_request) return NULL;
    ++driver.created;
    driver.current = driver.live = true;
    return (SDL_GLContext)&driver;
}

static bool detach(SDL_Window *window, SDL_GLContext context)
{
    TEST_ASSERT_NOT_NULL(window);
    TEST_ASSERT_NULL(context);
    TEST_ASSERT_TRUE(driver.current);
    if (driver.fail_detach) return false;
    driver.current = false;
    return true;
}

static void destroy_context(SDL_GLContext context)
{
    TEST_ASSERT_EQUAL_PTR(&driver, context);
    TEST_ASSERT_TRUE(driver.live);
    driver.current = driver.live = false;
    ++driver.destroyed;
}

static const GLubyte *GLAPIENTRY query_string(GLenum key)
{
    TEST_ASSERT_TRUE(driver.current);
    TEST_ASSERT_TRUE(key == GL_VERSION || key == GL_RENDERER || key == GL_SHADING_LANGUAGE_VERSION);
    return (const GLubyte *)"controlled reply";
}

static void GLAPIENTRY query_profile(GLenum key, GLint *mask)
{
    TEST_ASSERT_TRUE(driver.current);
    TEST_ASSERT_EQUAL_HEX32(0x9126, key);
    *mask = driver.returned_mask;
}

static SDL_FunctionPointer lookup(const char *name)
{
    if (!strcmp(name, "glGetString")) return (SDL_FunctionPointer)query_string;
    TEST_ASSERT_EQUAL_STRING("glGetIntegerv", name);
    return (SDL_FunctionPointer)query_profile;
}

static bool identify(const char *renderer, uint16_t *vendor, uint16_t *device)
{
    TEST_ASSERT_NOT_NULL(renderer);
    TEST_ASSERT_EQUAL_INT(0, *vendor);
    TEST_ASSERT_EQUAL_INT(0, *device);
    ++driver.bindings;
    return false;
}

#undef JCE_BGFX_OPENGL_VERSION
#define JCE_BGFX_OPENGL_VERSION JCE_TEST_GL_FLOOR
#define getenv(key) driver.environment
#define SDL_GL_SetAttribute set_attribute
#define SDL_GL_CreateContext create_context
#define SDL_GL_GetProcAddress lookup
#define SDL_GL_MakeCurrent detach
#define SDL_GL_DestroyContext destroy_context
#define SDL_GetError() "unavailable"
#define jce_renderer_get_api_info() driver.reply
#define jce_renderer_caps_api_publish_probe(backend,api,sl) ((api) && (sl) && driver.meets_floor)
#define jce_renderer_caps_api_reset() (++driver.resets)
#define jce_window_match_gl_renderer identify
static void log_port(const char *format, ...) { (void)format; }
#define jce_log_write(level,tag,file,line,...) log_port(__VA_ARGS__)
#include "renderer/jce_renderer_gl_ladder.inc.h"

void setUp(void)
{
    memset(&init, 0, sizeof init);
    memset(&driver, 0, sizeof driver);
    driver.reply.runtime_version_verified = driver.reply.shader_language_version_verified = true;
    driver.reply.runtime_version = driver.reply.shader_language_version = (JceGraphicsApiVersion){4,6,0};
    driver.meets_floor = true;
    driver.returned_mask = 1;
    driver.flags = driver.mask = -1;
    driver.highest_request = 46;
    init.vendorId = init.deviceId = 1;
    s_backend_argument = NULL;
    s_gl_ladder_window = (SDL_Window *)&init;
}

void tearDown(void)
{
    gl_ladder_release();
    gl_ladder_release();
    TEST_ASSERT_NULL(s_gl_ladder_context);
    TEST_ASSERT_EQUAL_INT(0, s_gl_ladder_version);
    TEST_ASSERT_FALSE(driver.current);
    TEST_ASSERT_EQUAL_INT(driver.created, driver.destroyed);
}

static void failed_backend_retries_descending_then_stops(void)
{
    static const int order[] = {46,
#if JCE_TEST_GL_FLOOR <= 43
        45, 44, 43,
#endif
#if JCE_TEST_GL_FLOOR <= 31
        42, 41, 40, 33, 32, 31,
#endif
        21};
    int maximum = 46;
    for (size_t i = 0; i < sizeof order / sizeof order[0]; ++i) {
        if (order[i] == 21) driver.returned_mask = 2;
        int rung = gl_ladder_acquire(&init, maximum);
        TEST_ASSERT_EQUAL_INT(order[i], rung);
        TEST_ASSERT_EQUAL_PTR(&driver, init.platformData.context);
        TEST_ASSERT_FALSE(driver.current);
        gl_ladder_release();
        init.platformData.context = NULL;
        maximum = rung - 1;
    }
    TEST_ASSERT_EQUAL_INT(-1, gl_ladder_acquire(&init, maximum));
    TEST_ASSERT_EQUAL_INT(sizeof order / sizeof order[0], driver.count);
}

static void explicit_argument_precedes_environment_and_skips_unavailable(void)
{
    driver.environment = "gl-compatibility";
    s_backend_argument = "gl-modern";
    driver.highest_request = 21;
    driver.returned_mask = 2;
    TEST_ASSERT_EQUAL_INT(21, gl_ladder_acquire(&init, 46));
    TEST_ASSERT_EQUAL_INT(JCE_TEST_GL_FLOOR > 43 ? 21 : 43, driver.requests[0]);
    TEST_ASSERT_EQUAL_INT(1, driver.created);
    gl_ladder_release();
    s_backend_argument = NULL;
    driver.highest_request = 46;
    TEST_ASSERT_EQUAL_INT(21, gl_ladder_acquire(&init, 46));
}

static void stable_request_and_lower_than_requested_reply(void)
{
    s_backend_argument = "gl-stable";
    driver.returned_mask = 2;
    TEST_ASSERT_EQUAL_INT(JCE_TEST_GL_FLOOR <= 31 ? 31 : 21, gl_ladder_acquire(&init, 46));
    gl_ladder_release();
#if JCE_TEST_GL_FLOOR <= 43
    s_backend_argument = "gl-current";
    driver.returned_mask = 1;
    driver.reply.runtime_version = (JceGraphicsApiVersion){4,3,0};
    TEST_ASSERT_EQUAL_INT(43, gl_ladder_acquire(&init, 46));
    TEST_ASSERT_EQUAL_INT(3, driver.resets);
#endif
}

static void wrong_profiles_and_missing_proof_are_rejected(void)
{
    driver.environment = "gl-compatibility";
    for (int mask = 0; mask <= 3; ++mask) {
        if (mask == 2) continue;
        driver.returned_mask = mask;
        TEST_ASSERT_EQUAL_INT(-1, gl_ladder_acquire(&init, 46));
    }
    driver.returned_mask = 2;
    driver.meets_floor = false;
    TEST_ASSERT_EQUAL_INT(-1, gl_ladder_acquire(&init, 46));
    driver.meets_floor = true;
    driver.reply.runtime_version_verified = false;
    TEST_ASSERT_EQUAL_INT(-1, gl_ladder_acquire(&init, 46));
    driver.reply.runtime_version_verified = true;
    driver.reply.shader_language_version_verified = false;
    TEST_ASSERT_EQUAL_INT(-1, gl_ladder_acquire(&init, 46));
    TEST_ASSERT_NULL(init.platformData.context);
    TEST_ASSERT_EQUAL_INT(0, driver.bindings);
    TEST_ASSERT_EQUAL_INT(6, driver.resets);
}

static void compatibility_request_requires_application_shader_tier(void)
{
    s_backend_argument = "gl-compat";
    driver.returned_mask = 2;
    JceGraphicsApiVersion *sl = &driver.reply.shader_language_version;
#if JCE_TEST_GL_FLOOR == 21
    *sl = (JceGraphicsApiVersion){1,2,0};
#elif JCE_TEST_GL_FLOOR == 31
    *sl = (JceGraphicsApiVersion){1,4,0};
#elif JCE_TEST_GL_FLOOR == 43
    *sl = (JceGraphicsApiVersion){4,3,0};
#endif
    --sl->minor;
    TEST_ASSERT_EQUAL_INT(-1, gl_ladder_acquire(&init, 46));
    TEST_ASSERT_NULL(init.platformData.context);
    ++sl->minor;
    TEST_ASSERT_EQUAL_INT(21, gl_ladder_acquire(&init, 46));
}

static void wrong_core_profile_retries_and_detach_failure_releases(void)
{
    driver.returned_mask = 2;
    TEST_ASSERT_EQUAL_INT(JCE_TEST_GL_FLOOR <= 31 ? 31 : 21, gl_ladder_acquire(&init, 46));
    TEST_ASSERT_EQUAL_INT(driver.created - 1, driver.resets);
    gl_ladder_release();
    init.platformData.context = NULL;
    driver.fail_detach = true;
    s_backend_argument = "gl-compat";
    TEST_ASSERT_EQUAL_INT(-1, gl_ladder_acquire(&init, 46));
    TEST_ASSERT_NULL(init.platformData.context);
    TEST_ASSERT_EQUAL_INT(driver.created, driver.destroyed);
}

int main(void)
{
    UNITY_BEGIN();
    RUN_TEST(failed_backend_retries_descending_then_stops);
    RUN_TEST(explicit_argument_precedes_environment_and_skips_unavailable);
    RUN_TEST(stable_request_and_lower_than_requested_reply);
    RUN_TEST(wrong_profiles_and_missing_proof_are_rejected);
    RUN_TEST(compatibility_request_requires_application_shader_tier);
    RUN_TEST(wrong_core_profile_retries_and_detach_failure_releases);
    return UNITY_END();
}
