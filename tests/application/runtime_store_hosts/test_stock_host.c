/* Actual complete stock Store include with typed host boundaries. */
#include "unity.h"
#include <jce/application/jce_host_store.h>
#include <jce/application/jce_app_interface.h>
#include <jce/application/jce_runtime_stats_host.h>
#include <jce/application/jce_runtime_host_policy.inc.h>
#include <jce/application/jce_runtime_boot.h>
#include <jce/renderer/jce_scene_renderer.h>
#include <jce/resource/jce_world_streamer.h>
#include <string.h>
struct JceRuntime { bool store_bound; };
struct JceHostStore { bool admitted; };
struct JcePlatformServices { unsigned marker; };
static struct JceRuntime runtime;
static struct JceHostStore store;
static struct JcePlatformServices stats;
static struct {
    JceRuntimeStatsHost stats;
    JceRuntimeHostPolicy policy;
    JceHostStore *store;
    bool store_ready, preparing_exit, store_status_reported;
    JceHostStoreStatus store_status;
} s_default_host;
#define s_runtime_host (s_default_host.stats)
static JcePakArchive *s_engine_pak;
static JceWorldStreamer *s_world_streamer;
static JceSceneRenderer *s_scene_renderer;
static const char identity[] = "1234567890abcdef1234567890abcdef";
static struct {
    bool prepare, failed_create, cleanup_open, nested;
    JceProjectIdentityStatus identity_status;
    JceHostStoreStatus opened, closed;
    unsigned opens, creates, destroys, stream_destroys, closes, final_writes, renderer_detaches, warnings;
} host;
static bool app_prepare_exit(void *user);
static bool port_prepare(void) { return host.prepare; }
static bool port_stats_attach(JceRuntimeStatsHost *owner) { owner->stats = &stats; return true; }
static bool port_stats_close(JceRuntimeStatsHost *owner) { owner->stats = NULL; return true; }
static JceProjectIdentityStatus port_identity(JcePakArchive *pak, char *out, size_t capacity)
{
    (void)pak; TEST_ASSERT_TRUE(capacity >= 33);
    if (host.identity_status == JCE_PROJECT_IDENTITY_VALID) memcpy(out, identity, 33);
    return host.identity_status;
}
static void port_config(JceHostStoreConfig *config) { memset(config, 0, sizeof(*config)); }
static JceHostStoreStatus port_open(const JceHostStoreConfig *config, JceHostStore **out)
{
    ++host.opens; TEST_ASSERT_EQUAL_UINT(32, config->project_id_size);
    TEST_ASSERT_EQUAL_MEMORY(identity, config->project_id, 32);
    if (host.opened == JCE_HOST_STORE_OK || host.cleanup_open) *out = &store;
    return host.opened;
}
static JceRuntime *port_create(const JceRuntimeDesc *desc, JcePlatformServices *service,
    const JceRuntimeCreateOptions *options, size_t options_size, JceProjectIdentityStatus status,
    const char *id, size_t id_size, JceHostStore *saves)
{
    (void)desc; (void)options; ++host.creates;
    TEST_ASSERT_EQUAL_PTR(&stats, service);
    TEST_ASSERT_EQUAL_UINT(sizeof(*options), options_size);
    TEST_ASSERT_EQUAL_INT(host.identity_status, status);
    if (status == JCE_PROJECT_IDENTITY_VALID) TEST_ASSERT_EQUAL_MEMORY(identity, id, id_size);
    TEST_ASSERT_EQUAL_PTR(host.opened == JCE_HOST_STORE_OK && host.prepare &&
        status == JCE_PROJECT_IDENTITY_VALID ? &store : NULL, saves);
    runtime.store_bound = saves != NULL;
    return host.failed_create ? NULL : &runtime;
}
static void port_destroy(JceRuntime *owner)
{
    TEST_ASSERT_EQUAL_PTR(&runtime, owner); ++host.destroys;
    if (owner->store_bound) { TEST_ASSERT_EQUAL_PTR(&store, s_default_host.store); ++host.final_writes; }
    if (host.nested) TEST_ASSERT_FALSE(app_prepare_exit(NULL));
    owner->store_bound = false;
}
static void port_stream_destroy(JceWorldStreamer *stream)
{
    TEST_ASSERT_NOT_NULL(stream); ++host.stream_destroys;
    TEST_ASSERT_EQUAL_PTR(&runtime, s_runtime_host.runtime);
    if (runtime.store_bound) { TEST_ASSERT_EQUAL_PTR(&store, s_default_host.store); ++host.final_writes; }
}
static JceHostStoreStatus port_close(JceHostStore **owner, JceHostStoreCloseMode mode, uint32_t timeout)
{
    (void)timeout; TEST_ASSERT_EQUAL_INT(JCE_HOST_STORE_DRAIN, mode);
    TEST_ASSERT_NULL(s_runtime_host.runtime); TEST_ASSERT_NULL(s_world_streamer);
    if (!*owner) return JCE_HOST_STORE_OK;
    ++host.closes; if (host.closed == JCE_HOST_STORE_OK) *owner = NULL;
    return host.closed;
}
static void port_policy_end(JceRuntimeHostPolicy *policy) { (void)policy; }
static void port_anim_event(JceSceneRenderer *renderer, JceSceneRendererAnimEventFn callback, void *user)
{ (void)renderer; TEST_ASSERT_NULL(callback); TEST_ASSERT_NULL(user); ++host.renderer_detaches; }
static void port_anim_state(JceSceneRenderer *renderer, JceSceneRendererAnimStateFn callback, void *user)
{ (void)renderer; TEST_ASSERT_NULL(callback); TEST_ASSERT_NULL(user); ++host.renderer_detaches; }
static void port_ground(JceSceneRenderer *renderer, JceSceneRendererGroundQueryFn callback, void *user)
{ (void)renderer; TEST_ASSERT_NULL(callback); TEST_ASSERT_NULL(user); ++host.renderer_detaches; }
#define jce_engine_has_app_prepare_exit port_prepare
#define jce_runtime_stats_host_attach_env port_stats_attach
#define jce_runtime_stats_host_close port_stats_close
#define jce_runtime_boot_project_identity_load_pak port_identity
#define jce_host_store_config_init port_config
#define jce_host_store_open_owned port_open
#define jce_runtime_create_with_store port_create
#define jce_runtime_destroy port_destroy
#define jce_world_streamer_destroy port_stream_destroy
#define jce_host_store_try_close port_close
#define jce_runtime_host_policy_end port_policy_end
#define jce_scene_renderer_set_anim_event_fn port_anim_event
#define jce_scene_renderer_set_anim_state_fn port_anim_state
#define jce_scene_renderer_set_ground_query_fn port_ground
#undef LOG_WARN
#undef LOG_ERROR
#define LOG_WARN(...) (++host.warnings)
#define LOG_ERROR(...) (++host.warnings)
#ifndef JCE_STOCK_STORE_HOST_OWNER
#define JCE_STOCK_STORE_HOST_OWNER <jce/application/jce_default_store_host.inc.h>
#endif
#include JCE_STOCK_STORE_HOST_OWNER
void setUp(void)
{
    memset(&host, 0, sizeof(host)); memset(&s_default_host, 0, sizeof(s_default_host));
    memset(&runtime, 0, sizeof(runtime)); memset(&store, 0, sizeof(store));
    host.prepare = true; host.identity_status = JCE_PROJECT_IDENTITY_VALID;
    host.opened = host.closed = JCE_HOST_STORE_OK;
    s_engine_pak = (JcePakArchive *)&host; s_scene_renderer = NULL; s_world_streamer = NULL;
}
void tearDown(void) { }
static void create(void)
{
    JceRuntimeDesc desc = {0}; JceRuntimeCreateOptions options = {640, 360};
    default_create_runtime(&desc, NULL, &options);
}
static void test_legacy_and_absent_identity_preserve_gameplay_and_stats(void)
{
    host.prepare = false; create(); TEST_ASSERT_EQUAL_UINT(0, host.opens);
    TEST_ASSERT_NOT_NULL(s_runtime_host.runtime); TEST_ASSERT_TRUE(app_prepare_exit(NULL));
    setUp(); host.identity_status = JCE_PROJECT_IDENTITY_ABSENT; create();
    TEST_ASSERT_EQUAL_UINT(0, host.opens); TEST_ASSERT_NOT_NULL(s_runtime_host.runtime);
}
static void test_same_identity_store_and_stats_are_ready_before_start(void)
{
    create(); TEST_ASSERT_EQUAL_UINT(1, host.opens); TEST_ASSERT_EQUAL_UINT(1, host.creates);
    TEST_ASSERT_TRUE(s_default_host.store_ready); TEST_ASSERT_EQUAL_PTR(&store, s_default_host.store);
}
static void test_cleanup_only_owner_never_admits_and_survives_failed_close(void)
{
    host.opened = JCE_HOST_STORE_UNAVAILABLE; host.cleanup_open = true;
    host.closed = JCE_HOST_STORE_TIMED_OUT; create();
    TEST_ASSERT_FALSE(s_default_host.store_ready); TEST_ASSERT_EQUAL_PTR(&store, s_default_host.store);
    TEST_ASSERT_FALSE(app_prepare_exit(NULL)); TEST_ASSERT_EQUAL_PTR(&store, s_default_host.store);
    TEST_ASSERT_EQUAL_UINT(0, host.final_writes);
}
static void test_final_callbacks_precede_drain_and_retry_destroys_once(void)
{
    create(); host.nested = true; host.closed = JCE_HOST_STORE_TIMED_OUT;
    s_world_streamer = (JceWorldStreamer *)&host; s_scene_renderer = (JceSceneRenderer *)&host;
    TEST_ASSERT_FALSE(app_prepare_exit(NULL)); TEST_ASSERT_EQUAL_UINT(2, host.final_writes);
    TEST_ASSERT_EQUAL_UINT(1, host.destroys); TEST_ASSERT_EQUAL_UINT(1, host.stream_destroys);
    unsigned warnings = host.warnings; TEST_ASSERT_FALSE(app_prepare_exit(NULL));
    TEST_ASSERT_EQUAL_UINT(warnings, host.warnings);
    host.closed = JCE_HOST_STORE_OK; TEST_ASSERT_TRUE(app_prepare_exit(NULL));
    TEST_ASSERT_NULL(s_default_host.store); TEST_ASSERT_EQUAL_UINT(1, host.destroys);
}
static void test_failed_construction_retains_cleanup_and_blocks_replacement(void)
{
    host.failed_create = true; host.closed = JCE_HOST_STORE_TIMED_OUT; create();
    TEST_ASSERT_NULL(s_runtime_host.runtime); TEST_ASSERT_EQUAL_PTR(&store, s_default_host.store);
    unsigned creates = host.creates; create(); TEST_ASSERT_EQUAL_UINT(creates, host.creates);
    host.closed = JCE_HOST_STORE_OK; TEST_ASSERT_TRUE(app_prepare_exit(NULL));
}
int main(void)
{
    UNITY_BEGIN();
    RUN_TEST(test_legacy_and_absent_identity_preserve_gameplay_and_stats);
    RUN_TEST(test_same_identity_store_and_stats_are_ready_before_start);
    RUN_TEST(test_cleanup_only_owner_never_admits_and_survives_failed_close);
    RUN_TEST(test_final_callbacks_precede_drain_and_retry_destroys_once);
    RUN_TEST(test_failed_construction_retains_cleanup_and_blocks_replacement);
    return UNITY_END();
}
