/* Complete actual ambient diagnostic owner; real Core logger, no GPU device.
 * Only the surrounding renderer fields/light-env application are typed ports. */
#include "unity.h"
#include <jce/renderer/jce_lighting_system.h>
#include <jce/os/core/jce_log.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
    JceLightEnv *light_env;
    bool ambient_override_active, skybox_active, amb_logged;
    jce_vec3 amb_logged_color;
    float amb_logged_intensity;
    const char *amb_logged_source;
} JceSceneRenderer;

static unsigned applied;
static jce_vec3 applied_rgb;
static float applied_intensity;
static void apply_ambient_port(JceLightEnv *env, jce_vec3 rgb, float intensity)
{
    (void)env;
    ++applied; applied_rgb = rgb; applied_intensity = intensity;
}
#define LOG_TAG "scene_renderer"
#define jce_light_env_set_ambient apply_ambient_port
#include JCE_TEST_AMBIENT_OWNER
#undef jce_light_env_set_ambient

static JceLogLevel threshold, expected_level;
static unsigned emitted, expected;
static bool bad_record;
static char message[192];
static void observe(const JceLogRecord *record, void *user)
{
    (void)user;
    if (strcmp(record->tag, "scene_renderer")) return;
    ++emitted;
    const size_t size = strlen(record->message);
    bad_record = bad_record || record->level != expected_level || size >= sizeof(message);
    if (size < sizeof(message)) memcpy(message, record->message, size + 1);
}

void setUp(void)
{
    applied = emitted = 0; bad_record = false; message[0] = '\0';
    jce_log_set_level(threshold);
    jce_log_set_colors(false);
    /* Use the actual logger's synchronous pre-init path, with no file/worker. */
    jce_log_set_sink(observe, NULL);
}
void tearDown(void) { jce_log_flush(); jce_log_set_sink(NULL, NULL); }

static void test_level_changes_neither_lighting_nor_exact_change_cache(void)
{
    JceSceneRenderer renderer = {0};
    renderer.ambient_override_active = true;
    jce_vec3 color = jce_v3(.5255f,.7608f,1.3193f);
    jce_sr_apply_resolved_ambient(NULL,color,.38f,true,true);
    TEST_ASSERT_EQUAL_UINT(0, applied);
    jce_sr_apply_resolved_ambient(&renderer,color,.38f,true,true);
    jce_sr_apply_resolved_ambient(&renderer,color,.38f,true,true);
    /* Below displayed precision, but the original exact cache must notice. */
    color.x = nextafterf(color.x,1.0f);
    jce_sr_apply_resolved_ambient(&renderer,color,.38f,true,true);
    TEST_ASSERT_EQUAL_UINT(3, applied);
    TEST_ASSERT_TRUE(renderer.amb_logged);
    TEST_ASSERT_TRUE(renderer.amb_logged_color.x == color.x);
    TEST_ASSERT_TRUE(applied_rgb.x == color.x && applied_rgb.y == color.y && applied_rgb.z == color.z);
    TEST_ASSERT_TRUE(applied_intensity == .38f && renderer.amb_logged_intensity == .38f);
    TEST_ASSERT_EQUAL_STRING("override",renderer.amb_logged_source);
    TEST_ASSERT_EQUAL_UINT(expected,emitted);
    TEST_ASSERT_FALSE(bad_record);
    if (expected)
        TEST_ASSERT_EQUAL_STRING("ambient from override rgb=(0.5255, 0.7608, 1.3193) intensity=0.3800 sky_fill=yes",message);
}

int main(int argc, char **argv)
{
    if (argc > 2) return 2;
    const char *mode = argc == 2 ? argv[1] : "info";
    const char *loud = getenv("JCE_LOG_AMBIENT");
    const bool requested = loud && loud[0] && loud[0] != '0';
    if (!strcmp(mode,"info") && !requested) {
        threshold = JCE_LOG_LEVEL_INFO; expected_level = JCE_LOG_LEVEL_DEBUG; expected = 0;
    } else if (!strcmp(mode,"debug") && !requested) {
        threshold = JCE_LOG_LEVEL_DEBUG; expected_level = JCE_LOG_LEVEL_DEBUG;
#ifdef JCE_DIST
        expected = 0;
#else
        expected = 2;
#endif
    } else if (!strcmp(mode,"warn") && requested) {
        threshold = expected_level = JCE_LOG_LEVEL_WARN; expected = 2;
    } else return 2;
    UNITY_BEGIN();
    RUN_TEST(test_level_changes_neither_lighting_nor_exact_change_cache);
    return UNITY_END();
}
