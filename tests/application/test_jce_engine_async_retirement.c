/* Actual headless Engine and default executor. The only subsystem port adds
 * a real test descriptor before the real registry's initial init_all call. */
#include "unity.h"
#include <jce/application/jce_engine.h>
#include <jce/application/jce_app_interface.h>
#include <jce/application/jce_subsystem.h>
#include <jce/os/core/jce_async.h>
#include <jce/os/core/jce_thread.h>
#include <jce/os/core/jce_json.h>
#include <jce/os/core/jce_trace.h>
#include <jce/os/core/jce_filesystem.h>
#include <SDL3/SDL.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

static unsigned json_acquires, json_releases, json_exports;
static bool json_refuse, json_release_before_drain, json_export_without_lease;
static JceJsonParserLease *json_orphan;
static JceJsonParserLease *retirement_json_acquire(void)
{
    ++json_acquires;
    if (json_refuse) return NULL;
    json_orphan = jce_json_parser_acquire();
    return json_orphan;
}
static void retirement_json_release(JceJsonParserLease **owner)
{
    if (owner && *owner) {
        ++json_releases;
        if (jce_async_default_executor() || jce_thread_pool_shared())
            json_release_before_drain = true;
        if (json_orphan == *owner) json_orphan = NULL;
    }
    jce_json_parser_release(owner);
}
static bool retirement_trace_export(const char *path)
{
    ++json_exports;
    if (!json_orphan) json_export_without_lease = true;
    return jce_trace_export_chrome_json(path);
}
#define jce_json_parser_acquire retirement_json_acquire
#define jce_json_parser_release retirement_json_release
#define jce_trace_export_chrome_json retirement_trace_export
const unsigned char assets_pak_data[1] = {0};
const size_t assets_pak_data_size = 0;
static bool retirement_init_subsystems(jce_subsystem_registry_t *registry,
                                       const JceServices *services);
#define jce_subsystem_init_all retirement_init_subsystems
#ifndef JCE_TEST_ASYNC_RETIREMENT_ENGINE
#define JCE_TEST_ASYNC_RETIREMENT_ENGINE "application/jce_engine.c"
#endif
#include JCE_TEST_ASYNC_RETIREMENT_ENGINE
#undef jce_subsystem_init_all
#undef jce_json_parser_acquire
#undef jce_json_parser_release
#undef jce_trace_export_chrome_json

typedef struct AsyncRetirementProbe {
    bool fail_init, close_during_init;
    bool initialized, registered, initial_executor, initial_shared_pool;
    bool borrow_retained, borrow_refused, constructor_stopped, constructor_denied;
    bool constructor_shared_denied;
    unsigned exit_count, quiesce_count, shutdown_count;
    unsigned prepare_failures, prepare_calls;
    bool use_prepare, prepare_nested_refused, prepare_kept_owner;
    bool init_prepare_capability;
    bool prepare_default_retired, prepare_exit_early;
    bool exit_had_json, deferred_had_json;
    unsigned unexpected_executor, emergency_shutdown_failure;
    unsigned unexpected_shared_pool;
} AsyncRetirementProbe;
static AsyncRetirementProbe retirement_probe;
static JceEngine *retirement_owner;
static int retirement_set_fps_env(const char *value)
{
#ifdef _WIN32
    return _putenv_s("JCE_LAUNCH_TARGET_FPS", value);
#else
    return setenv("JCE_LAUNCH_TARGET_FPS", value, 1);
#endif
}

/* A behavioral mutant may recreate a pool. Drain that actual pool immediately
 * so an ordinary assertion, never leaked workers/process exit, is the oracle. */
static void retirement_try_recreate(void)
{
    JceAsyncExecutor *unexpected = jce_async_default_executor();
    if (unexpected) {
        ++retirement_probe.unexpected_executor;
        if (!jce_async_default_shutdown(JCE_ASYNC_SHUTDOWN_CANCEL_ALL,
                                        JCE_ASYNC_WAIT_INFINITE))
            ++retirement_probe.emergency_shutdown_failure;
    }
    /* The real shared pool must not reappear after its actual join either. */
    if (jce_thread_pool_shared()) {
        ++retirement_probe.unexpected_shared_pool;
        jce_thread_pool_shared_shutdown();
    }
}
static void retirement_subsystem_quiesce(void *context)
{
    AsyncRetirementProbe *probe = context;
    ++probe->quiesce_count;
    retirement_try_recreate();
}
static void retirement_subsystem_shutdown(void *context)
{
    AsyncRetirementProbe *probe = context;
    ++probe->shutdown_count;
    retirement_try_recreate();
}
static bool retirement_init_subsystems(jce_subsystem_registry_t *registry,
                                       const JceServices *services)
{
    jce_subsystem_desc_t desc = {0};
    desc.name = "async-retirement-probe";
    desc.priority = 300;
    desc.ctx = &retirement_probe;
    desc.quiesce = retirement_subsystem_quiesce;
    desc.shutdown = retirement_subsystem_shutdown;
    retirement_probe.registered = jce_subsystem_register(registry, &desc);
    return retirement_probe.registered && jce_subsystem_init_all(registry, services);
}
static bool retirement_app_init(const JceServices *services, void *context)
{
    AsyncRetirementProbe *probe = context;
    (void)services;
    probe->initialized = true;
    probe->init_prepare_capability = jce_engine_has_app_prepare_exit();
    probe->initial_executor = jce_async_default_executor() != NULL;
    probe->initial_shared_pool = jce_thread_pool_shared() != NULL;
    if (probe->close_during_init) {
        JceEngine *before = retirement_owner;
        probe->borrow_refused = !jce_engine_try_destroy(&retirement_owner);
        probe->borrow_retained = before && retirement_owner == before;
        probe->deferred_had_json = before && before->json_parser_lease != NULL;
        probe->constructor_stopped = jce_async_default_shutdown(
            JCE_ASYNC_SHUTDOWN_CANCEL_ALL, JCE_ASYNC_WAIT_INFINITE);
        probe->constructor_denied = jce_async_default_executor() == NULL;
        if (!probe->constructor_denied) retirement_try_recreate();
        jce_thread_pool_shared_shutdown();
        probe->constructor_shared_denied = jce_thread_pool_shared() == NULL;
        if (!probe->constructor_shared_denied) jce_thread_pool_shared_shutdown();
    }
    return !probe->fail_init;
}
static void retirement_app_exit(void *context)
{
    AsyncRetirementProbe *probe = context;
    ++probe->exit_count;
    probe->exit_had_json = retirement_owner && retirement_owner->json_parser_lease != NULL;
    /* Teardown may retire the frame pool before callbacks finish. The session
     * latch must outlive this join until a genuinely new Engine is admitted. */
    jce_thread_pool_shared_shutdown();
    retirement_try_recreate();
}
static bool retirement_app_prepare_exit(void *context)
{
    AsyncRetirementProbe *probe = context;
    ++probe->prepare_calls;
    probe->prepare_default_retired = jce_async_default_executor() == NULL;
    probe->prepare_exit_early |= probe->exit_count != 0;
    JceEngine *before = retirement_owner;
    probe->prepare_nested_refused = !jce_engine_try_destroy(&retirement_owner);
    probe->prepare_kept_owner = before && retirement_owner == before;
    if (probe->prepare_failures) { --probe->prepare_failures; return false; }
    return true;
}
static JceAppResult retirement_create(void)
{
    JceAppDesc app = {0};
    char arg[] = "test-engine-async-retirement";
    char *argv[] = {arg, NULL};
    app.name = "async-retirement";
    app.headless = true;
    app.init = retirement_app_init;
    app.exit = retirement_app_exit;
    if (retirement_probe.use_prepare) app.prepare_exit = retirement_app_prepare_exit;
    app.user_data = &retirement_probe;
    jce_engine_set_app_desc(&app);
    return jce_engine_create_owned(1, argv, &retirement_owner);
}
void setUp(void)
{
    memset(&retirement_probe, 0, sizeof(retirement_probe));
    retirement_owner = NULL;
    json_acquires = json_releases = json_exports = 0;
    json_refuse = json_release_before_drain = json_export_without_lease = false;
    json_orphan = NULL;
}
void tearDown(void)
{
    if (retirement_owner) (void)jce_engine_try_destroy(&retirement_owner);
    (void)jce_async_default_shutdown(JCE_ASYNC_SHUTDOWN_CANCEL_ALL,
                                    JCE_ASYNC_WAIT_INFINITE);
    jce_thread_pool_shared_shutdown();
    (void)retirement_set_fps_env("0");
    /* Omitted-release mutants are reclaimed after observing the failure. */
    jce_json_parser_release(&json_orphan);
#ifdef _WIN32
    (void)_putenv_s("JCE_TRACE_EXPORT", "");
#else
    (void)setenv("JCE_TRACE_EXPORT", "", 1);
#endif
#ifndef JCE_JSON_ENGINE_TRACE_PATH
#define JCE_JSON_ENGINE_TRACE_PATH "_ut_engine_json_trace.json"
#endif
    (void)jce_fs_host_remove_file(JCE_JSON_ENGINE_TRACE_PATH);
}
static void retirement_assert_callbacks(void)
{
    TEST_ASSERT_TRUE(retirement_probe.initialized);
    TEST_ASSERT_TRUE(retirement_probe.registered);
    TEST_ASSERT_TRUE(retirement_probe.initial_executor);
    TEST_ASSERT_TRUE(retirement_probe.initial_shared_pool);
    TEST_ASSERT_EQUAL_UINT(1, retirement_probe.exit_count);
    TEST_ASSERT_EQUAL_INT(retirement_probe.use_prepare, retirement_probe.init_prepare_capability);
    TEST_ASSERT_EQUAL_UINT(1, retirement_probe.quiesce_count);
    TEST_ASSERT_EQUAL_UINT(1, retirement_probe.shutdown_count);
    TEST_ASSERT_EQUAL_UINT(0, retirement_probe.emergency_shutdown_failure);
    TEST_ASSERT_EQUAL_UINT(0, retirement_probe.unexpected_executor);
    TEST_ASSERT_EQUAL_UINT(0, retirement_probe.unexpected_shared_pool);
    TEST_ASSERT_NULL(retirement_owner);
    TEST_ASSERT_TRUE(retirement_probe.exit_had_json);
    TEST_ASSERT_EQUAL_UINT(json_acquires, json_releases);
    TEST_ASSERT_FALSE(json_release_before_drain);
}
static void retirement_assert_gap_and_next_boot(void)
{
    char arg[] = "test-engine-async-reject";
    char *argv[] = {arg, NULL};
    JceEngine *occupied = (JceEngine *)(uintptr_t)1;
    TEST_ASSERT_NULL(jce_async_default_executor());
    TEST_ASSERT_NULL(jce_thread_pool_shared());
    TEST_ASSERT_EQUAL_INT(JCE_APP_FAILURE, jce_engine_create_owned(1, argv, NULL));
    TEST_ASSERT_EQUAL_INT(JCE_APP_FAILURE, jce_engine_create_owned(1, argv, &occupied));
    TEST_ASSERT_EQUAL_PTR((JceEngine *)(uintptr_t)1, occupied);
    TEST_ASSERT_NULL(jce_async_default_executor());
    TEST_ASSERT_NULL(jce_thread_pool_shared());
    TEST_ASSERT_EQUAL_INT(0, retirement_set_fps_env("invalid"));
    TEST_ASSERT_EQUAL_INT(JCE_APP_FAILURE, retirement_create());
    TEST_ASSERT_NULL(retirement_owner);
    TEST_ASSERT_NULL(jce_async_default_executor());
    TEST_ASSERT_NULL(jce_thread_pool_shared());
    TEST_ASSERT_EQUAL_INT(0, retirement_set_fps_env("0"));
    memset(&retirement_probe, 0, sizeof(retirement_probe));
    TEST_ASSERT_EQUAL_INT(JCE_APP_CONTINUE, retirement_create());
    TEST_ASSERT_NOT_NULL(jce_async_default_executor());
    TEST_ASSERT_NOT_NULL(jce_thread_pool_shared());
    JceEngine *duplicate = NULL;
    TEST_ASSERT_EQUAL_INT(JCE_APP_FAILURE, jce_engine_create_owned(1, argv, &duplicate));
    TEST_ASSERT_NULL(duplicate);
    TEST_ASSERT_NOT_NULL(jce_async_default_executor());
    TEST_ASSERT_NOT_NULL(jce_thread_pool_shared());
    TEST_ASSERT_TRUE(jce_engine_try_destroy(&retirement_owner));
    retirement_assert_callbacks();
    TEST_ASSERT_NULL(jce_async_default_executor());
    TEST_ASSERT_NULL(jce_thread_pool_shared());
}
static void test_exit_and_subsystem_callbacks_cannot_restart_default_pool(void)
{
    TEST_ASSERT_EQUAL_INT(JCE_APP_CONTINUE, retirement_create());
    TEST_ASSERT_TRUE(jce_engine_try_destroy(&retirement_owner));
    retirement_assert_callbacks();
    retirement_assert_gap_and_next_boot();
}
static void test_failed_init_closes_default_admission_until_next_owner(void)
{
    retirement_probe.fail_init = true;
    TEST_ASSERT_EQUAL_INT(JCE_APP_FAILURE, retirement_create());
    retirement_assert_callbacks();
    retirement_assert_gap_and_next_boot();
}
static void test_constructor_borrow_closes_admission_before_deferred_teardown(void)
{
    retirement_probe.close_during_init = true;
    TEST_ASSERT_EQUAL_INT(JCE_APP_FAILURE, retirement_create());
    TEST_ASSERT_TRUE(retirement_probe.borrow_refused);
    TEST_ASSERT_TRUE(retirement_probe.borrow_retained);
    TEST_ASSERT_TRUE(retirement_probe.deferred_had_json);
    TEST_ASSERT_TRUE(retirement_probe.constructor_stopped);
    TEST_ASSERT_TRUE(retirement_probe.constructor_denied);
    TEST_ASSERT_TRUE(retirement_probe.constructor_shared_denied);
    retirement_assert_callbacks();
    retirement_assert_gap_and_next_boot();
}
static void test_json_lease_refusal_rolls_back_before_app_init(void)
{
    json_refuse = true;
    TEST_ASSERT_EQUAL_INT(JCE_APP_FAILURE, retirement_create());
    TEST_ASSERT_NULL(retirement_owner);
    TEST_ASSERT_FALSE(retirement_probe.initialized);
    TEST_ASSERT_EQUAL_UINT(1, json_acquires);
    TEST_ASSERT_EQUAL_UINT(0, json_releases);
    TEST_ASSERT_NULL(json_orphan);
    json_refuse = false;
    TEST_ASSERT_EQUAL_INT(JCE_APP_CONTINUE, retirement_create());
    TEST_ASSERT_TRUE(jce_engine_try_destroy(&retirement_owner));
    TEST_ASSERT_EQUAL_UINT(2, json_acquires);
    TEST_ASSERT_EQUAL_UINT(1, json_releases);
}
static void test_trace_export_runs_before_engine_lease_retirement(void)
{
#ifdef _WIN32
    TEST_ASSERT_EQUAL_INT(0, _putenv_s("JCE_TRACE_EXPORT", JCE_JSON_ENGINE_TRACE_PATH));
#else
    TEST_ASSERT_EQUAL_INT(0, setenv("JCE_TRACE_EXPORT", JCE_JSON_ENGINE_TRACE_PATH, 1));
#endif
    TEST_ASSERT_EQUAL_INT(JCE_APP_CONTINUE, retirement_create());
    TEST_ASSERT_TRUE(jce_engine_try_destroy(&retirement_owner));
    TEST_ASSERT_EQUAL_UINT(1, json_exports);
    TEST_ASSERT_FALSE(json_export_without_lease);
    TEST_ASSERT_TRUE(jce_fs_host_exists_file(JCE_JSON_ENGINE_TRACE_PATH));
    retirement_assert_callbacks();
}
static void test_prepare_exit_retains_owner_until_third_actual_retry(void)
{
    retirement_probe.use_prepare = true;
    retirement_probe.prepare_failures = 2;
    TEST_ASSERT_EQUAL_INT(JCE_APP_CONTINUE, retirement_create());
    TEST_ASSERT_TRUE(retirement_probe.init_prepare_capability);
    TEST_ASSERT_TRUE(jce_engine_has_app_prepare_exit());
    JceEngine *before = retirement_owner;
    for (unsigned i = 0; i < 2; ++i) {
        TEST_ASSERT_FALSE(jce_engine_try_destroy(&retirement_owner));
        TEST_ASSERT_EQUAL_PTR(before, retirement_owner);
        TEST_ASSERT_EQUAL_INT(JCE_ENGINE_DRAINING, retirement_owner->owner_state);
        TEST_ASSERT_EQUAL_UINT(0, retirement_probe.exit_count);
        TEST_ASSERT_EQUAL_UINT(0, retirement_probe.shutdown_count);
    }
    TEST_ASSERT_TRUE(jce_engine_try_destroy(&retirement_owner));
    TEST_ASSERT_EQUAL_UINT(3, retirement_probe.prepare_calls);
    TEST_ASSERT_TRUE(retirement_probe.prepare_default_retired);
    TEST_ASSERT_TRUE(retirement_probe.prepare_nested_refused);
    TEST_ASSERT_TRUE(retirement_probe.prepare_kept_owner);
    TEST_ASSERT_FALSE(retirement_probe.prepare_exit_early);
    retirement_assert_callbacks();
    TEST_ASSERT_TRUE(jce_engine_try_destroy(&retirement_owner));
    TEST_ASSERT_EQUAL_UINT(3, retirement_probe.prepare_calls);
    TEST_ASSERT_FALSE(jce_engine_has_app_prepare_exit());
}
static void test_failed_init_can_retain_app_retirement_for_explicit_retry(void)
{
    retirement_probe.use_prepare = true;
    retirement_probe.prepare_failures = 1;
    retirement_probe.fail_init = true;
    TEST_ASSERT_EQUAL_INT(JCE_APP_FAILURE, retirement_create());
    TEST_ASSERT_NOT_NULL(retirement_owner);
    TEST_ASSERT_EQUAL_UINT(1, retirement_probe.prepare_calls);
    TEST_ASSERT_EQUAL_UINT(0, retirement_probe.exit_count);
    TEST_ASSERT_TRUE(jce_engine_try_destroy(&retirement_owner));
    TEST_ASSERT_EQUAL_UINT(2, retirement_probe.prepare_calls);
    retirement_assert_callbacks();
}
static void test_prepare_exit_sized_descriptor_refuses_partial_callback_pointer(void)
{
    JceAppDesc app = {0};
    app.prepare_exit = retirement_app_prepare_exit;
    size_t offset = offsetof(JceAppDesc, prepare_exit);
    jce_engine_set_app_desc_sized(&app, offset);
    TEST_ASSERT_NULL(g_app_desc.prepare_exit);
    jce_engine_set_app_desc_sized(&app, offset + sizeof(app.prepare_exit) / 2);
    TEST_ASSERT_NULL(g_app_desc.prepare_exit);
    jce_engine_set_app_desc_sized(&app, sizeof(app));
    TEST_ASSERT_TRUE(g_app_desc.prepare_exit == retirement_app_prepare_exit);
    struct { JceAppDesc app; uint64_t future; } larger = {0};
    larger.app.prepare_exit = retirement_app_prepare_exit;
    larger.future = UINT64_MAX;
    jce_engine_set_app_desc_sized(&larger.app, sizeof(larger));
    TEST_ASSERT_TRUE(g_app_desc.prepare_exit == retirement_app_prepare_exit);
    jce_engine_set_app_desc_sized(NULL, 0);
}
int main(void)
{
    UNITY_BEGIN();
    RUN_TEST(test_prepare_exit_retains_owner_until_third_actual_retry);
    RUN_TEST(test_failed_init_can_retain_app_retirement_for_explicit_retry);
    RUN_TEST(test_prepare_exit_sized_descriptor_refuses_partial_callback_pointer);
    RUN_TEST(test_exit_and_subsystem_callbacks_cannot_restart_default_pool);
    RUN_TEST(test_failed_init_closes_default_admission_until_next_owner);
    RUN_TEST(test_constructor_borrow_closes_admission_before_deferred_teardown);
    RUN_TEST(test_json_lease_refusal_rolls_back_before_app_init);
    RUN_TEST(test_trace_export_runs_before_engine_lease_retirement);
    return UNITY_END();
}
