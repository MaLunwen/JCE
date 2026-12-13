/* Complete actual owner with deterministic typed ports. These controls do not
 * substitute for real threads, native leases or two-process persistence. */
#include "unity.h"
#include <jce/os/core/jce_log.h>
#include <jce/os/core/jce_trace.h>
#include "host_store_test_ports.h"

#ifndef JCE_TEST_HOST_STORE_OWNER
#define JCE_TEST_HOST_STORE_OWNER "../../engine/src/application/jce_host_store.c"
#endif
#include JCE_TEST_HOST_STORE_OWNER

static const char test_id[] = "1234567890abcdef1234567890abcdef";
static JceHostStore *test_owner;
static struct {
    unsigned warnings;
    bool running, unlocked, lease_live, truncated;
    uint64_t task;
    char message[192];
} diagnosis;

/* Actual logger observer, not an instrumented call counter. No logger/Store
 * API, assertion, retained record pointer or unbounded work inside the sink. */
static void observe_write_log(const JceLogRecord *record, void *user)
{
    (void)user;
    if (record->level != JCE_LOG_LEVEL_WARN || strcmp(record->tag, "host_store") ||
        strncmp(record->message, "write failed ", 13)) return;
    ++diagnosis.warnings;
    const size_t size = strlen(record->message);
    const size_t copied = size < sizeof(diagnosis.message) - 1 ? size : sizeof(diagnosis.message) - 1;
    memcpy(diagnosis.message, record->message, copied);
    diagnosis.message[copied] = '\0';
    diagnosis.truncated = size != copied;
    diagnosis.unlocked = test_owner && test_owner->mutex->held == 0;
    diagnosis.lease_live = test_owner && ports.lease_releases == 0;
    if (test_owner)
        for (uint32_t i = 0; i < test_owner->max_requests; ++i)
            if (test_owner->rows[i].state == HOST_STORE_ROW_RUNNING) diagnosis.running = true;
}

static void begin_write_observation(bool trace)
{
    jce_trace_set_enabled(trace);
    if (trace) {
        /* Typed executor ports do not emit async spans. This real public task
         * supplies a known parent to check the real counter emitter's TLS. */
        diagnosis.task = jce_trace_next_id();
        jce_trace_task_submit(diagnosis.task, 0, JCE_TRACE_TASK_ASYNC, "host-store-test");
        jce_trace_task_begin(diagnosis.task, diagnosis.task, "host-store-test", 0);
    }
    jce_log_set_sink(observe_write_log, NULL);
}

static unsigned write_status_events(JcePlatformTextStatus expected)
{
    JceTraceCursor cursor;
    JceTraceEvent events[16];
    unsigned count = 0;
    jce_trace_cursor_init(&cursor);
    uint32_t read;
    while ((read = jce_trace_read(&cursor, events, 16)) != 0)
        for (uint32_t i = 0; i < read; ++i)
            if (events[i].type == JCE_TRACE_EVENT_COUNTER &&
                strcmp(events[i].name, "host_store.write.core_status") == 0) {
                ++count;
                TEST_ASSERT_EQUAL_UINT64((uint64_t)expected, events[i].value_u64);
                TEST_ASSERT_EQUAL_UINT64(diagnosis.task, events[i].id);
                TEST_ASSERT_EQUAL_UINT64(diagnosis.task, events[i].parent_id);
            }
    TEST_ASSERT_EQUAL_UINT64(0, cursor.lost_events);
    return count;
}

void setUp(void)
{
    host_store_ports_reset();
    test_owner = NULL;
    memset(&diagnosis, 0, sizeof(diagnosis));
    jce_log_set_sink(NULL, NULL);
    jce_log_set_level(JCE_LOG_LEVEL_WARN);
    jce_log_set_colors(false);
    jce_trace_set_enabled(false);
    jce_trace_reset();
}

void tearDown(void)
{
    ports.worker_blocked = false;
    ports.refuse_submit = false;
    ports.lease_release = JCE_PROCESS_LEASE_STATE_RETIRED;
    ports.owner_thread = 1;
    if (test_owner) {
        test_owner->runtime_borrows = 0; /* Case isolation after an assertion. */
        TEST_ASSERT_EQUAL_INT(JCE_HOST_STORE_OK,
            jce_host_store_try_close(&test_owner, JCE_HOST_STORE_ABORT, 100));
    }
    jce_log_flush();
    jce_log_set_sink(NULL, NULL);
    if (diagnosis.task) {
        jce_trace_task_end(diagnosis.task, diagnosis.task, "host-store-test", JCE_TRACE_TASK_SUCCEEDED, 0);
        jce_trace_task_restore_id(0);
    }
    jce_trace_set_enabled(false);
    TEST_ASSERT_EQUAL_UINT(0, ports.live_allocations);
}

static void open_store(uint32_t count, uint64_t bytes)
{
    JceHostStoreConfig config;
    jce_host_store_config_init(&config);
    config.project_id = test_id;
    config.project_id_size = sizeof(test_id) - 1;
    config.max_requests = count;
    config.max_retained_bytes = bytes;
    TEST_ASSERT_EQUAL_INT(JCE_HOST_STORE_OK,
        jce_host_store_open_owned(&config, &test_owner));
    TEST_ASSERT_NOT_NULL(test_owner);
}

static void test_identity_and_thread_capability_fail_before_storage(void)
{
    JceHostStoreConfig config;
    jce_host_store_config_init(&config);
    TEST_ASSERT_EQUAL_UINT(8, config.max_requests);
    TEST_ASSERT_EQUAL_UINT64(4u * 1024u * 1024u, config.max_retained_bytes);
    const char *invalid[] = {NULL, "00000000000000000000000000000000",
        "1234567890ABCDEF1234567890ABCDEF", "../1234567890abcdef1234567890abc"};
    for (size_t i = 0; i < sizeof(invalid) / sizeof(invalid[0]); ++i) {
        config.project_id = invalid[i];
        config.project_id_size = invalid[i] ? strlen(invalid[i]) : 0;
        TEST_ASSERT_EQUAL_INT(JCE_HOST_STORE_INVALID_ARGUMENT,
            jce_host_store_open_owned(&config, &test_owner));
        TEST_ASSERT_NULL(test_owner);
    }
    TEST_ASSERT_EQUAL_UINT(0, ports.path_calls);
    config.project_id = test_id;
    config.project_id_size = 32;
    ports.force_cooperative = true;
    TEST_ASSERT_EQUAL_INT(JCE_HOST_STORE_UNAVAILABLE,
        jce_host_store_open_owned(&config, &test_owner));
    TEST_ASSERT_NULL(test_owner);
    TEST_ASSERT_EQUAL_UINT(0, ports.core_opens);
    TEST_ASSERT_EQUAL_UINT(0, ports.lease_acquires);
}

static void test_namespace_and_lease_precede_worker_core_open(void)
{
    open_store(8, 4u * 1024u * 1024u);
    TEST_ASSERT_EQUAL_STRING("JCE", ports.org);
    TEST_ASSERT_EQUAL_STRING("ProjectStore", ports.app);
    TEST_ASSERT_NOT_NULL(strstr(ports.lock_path, test_id));
    TEST_ASSERT_NOT_NULL(strstr(ports.lock_path, "writer.lock"));
    TEST_ASSERT_EQUAL_UINT(1, ports.core_opens);
    TEST_ASSERT_EQUAL_UINT(0, ports.core_calls_on_owner);
    char copied[33];
    TEST_ASSERT_EQUAL_INT(JCE_PROJECT_IDENTITY_VALID,
        jce_host_store_project_identity(test_owner, copied, sizeof(copied)));
    TEST_ASSERT_EQUAL_STRING(test_id, copied);
}

static void test_accepted_write_owns_payload_and_retains_unpumped_result(void)
{
    open_store(8, 4u * 1024u * 1024u);
    char key[] = "session", text[] = "old";
    JceHostStoreRequest request = 0;
    TEST_ASSERT_EQUAL_INT(JCE_HOST_STORE_OK, jce_host_store_write(test_owner,
        key, 7, text, 3, JCE_PLATFORM_TEXT_REPLACE, &request));
    TEST_ASSERT_NOT_EQUAL(0, request);
    memset(key, 'x', 7); memset(text, 'x', 3);
    TEST_ASSERT_EQUAL_UINT(0, ports.core_writes);
    host_store_ports_advance(); /* No owner pump between completion and poll. */
    TEST_ASSERT_EQUAL_STRING("session", ports.last_key);
    TEST_ASSERT_EQUAL_STRING("old", ports.last_text);
    JcePlatformTextStatus status;
    const char *view; size_t size;
    TEST_ASSERT_EQUAL_INT(JCE_HOST_STORE_REQUEST_COMPLETED,
        jce_host_store_poll(test_owner, request, &status, &view, &size));
    TEST_ASSERT_EQUAL_INT(JCE_PLATFORM_TEXT_OK, status);
    TEST_ASSERT_EQUAL_INT(JCE_HOST_STORE_REQUEST_COMPLETED,
        jce_host_store_poll(test_owner, request, &status, &view, &size));
    TEST_ASSERT_TRUE(jce_host_store_release(test_owner, request));
    TEST_ASSERT_EQUAL_INT(JCE_HOST_STORE_REQUEST_INVALID,
        jce_host_store_poll(test_owner, request, &status, &view, &size));
}

static void test_read_view_survives_poll_until_explicit_release(void)
{
    open_store(8, 4u * 1024u * 1024u);
    JceHostStoreRequest request;
    TEST_ASSERT_EQUAL_INT(JCE_HOST_STORE_OK,
        jce_host_store_read(test_owner, "session", 7, &request));
    host_store_ports_advance();
    JcePlatformTextStatus status; const char *view; size_t size;
    TEST_ASSERT_EQUAL_INT(JCE_HOST_STORE_REQUEST_COMPLETED,
        jce_host_store_poll(test_owner, request, &status, &view, &size));
    TEST_ASSERT_EQUAL_STRING("retained", view);
    TEST_ASSERT_EQUAL_UINT(8, size);
    const char *same = view;
    TEST_ASSERT_EQUAL_INT(JCE_HOST_STORE_REQUEST_COMPLETED,
        jce_host_store_poll(test_owner, request, &status, &view, &size));
    TEST_ASSERT_EQUAL_PTR(same, view);
    TEST_ASSERT_TRUE(jce_host_store_release(test_owner, request));
}

static void test_bounds_and_submit_refusal_never_hide_acceptance(void)
{
    open_store(1, 4);
    JceHostStoreRequest first, second = 99;
    TEST_ASSERT_EQUAL_INT(JCE_HOST_STORE_OK, jce_host_store_write(test_owner,
        "s", 1, "123", 3, JCE_PLATFORM_TEXT_REPLACE, &first));
    TEST_ASSERT_EQUAL_INT(JCE_HOST_STORE_LIMIT, jce_host_store_write(test_owner,
        "s", 1, "x", 1, JCE_PLATFORM_TEXT_REPLACE, &second));
    TEST_ASSERT_EQUAL_UINT64(0, second);
    TEST_ASSERT_TRUE(jce_host_store_release(test_owner, first));
    host_store_ports_advance();
    TEST_ASSERT_EQUAL_INT(JCE_HOST_STORE_LIMIT,
        jce_host_store_read(test_owner, "s", 1, &second));
    ports.refuse_submit = true;
    TEST_ASSERT_EQUAL_INT(JCE_HOST_STORE_UNAVAILABLE,
        jce_host_store_write(test_owner, "s", 1, "x", 1,
            JCE_PLATFORM_TEXT_REPLACE, &second));
    TEST_ASSERT_EQUAL_UINT64(0, second);
    TEST_ASSERT_EQUAL_UINT(0, ports.core_writes);
}

static void test_queue_cancel_and_released_generation_do_not_enter_core(void)
{
    open_store(2, 32);
    JceHostStoreRequest first, second;
    TEST_ASSERT_EQUAL_INT(JCE_HOST_STORE_OK, jce_host_store_write(test_owner,
        "s", 1, "one", 3, JCE_PLATFORM_TEXT_REPLACE, &first));
    TEST_ASSERT_TRUE(jce_host_store_cancel(test_owner, first));
    JcePlatformTextStatus status; const char *view; size_t size;
    TEST_ASSERT_EQUAL_INT(JCE_HOST_STORE_REQUEST_CANCELLED,
        jce_host_store_poll(test_owner, first, &status, &view, &size));
    TEST_ASSERT_TRUE(jce_host_store_release(test_owner, first));
    TEST_ASSERT_EQUAL_INT(JCE_HOST_STORE_OK, jce_host_store_write(test_owner,
        "s", 1, "two", 3, JCE_PLATFORM_TEXT_REPLACE, &second));
    TEST_ASSERT_TRUE(second > first);
    host_store_ports_advance();
    TEST_ASSERT_EQUAL_UINT(1, ports.core_writes);
    TEST_ASSERT_EQUAL_STRING("two", ports.last_text);
    TEST_ASSERT_EQUAL_INT(JCE_HOST_STORE_REQUEST_INVALID,
        jce_host_store_poll(test_owner, first, &status, &view, &size));
}

static void test_late_cancel_preserves_actual_committed_result(void)
{
    open_store(2, 32);
    JceHostStoreRequest request;
    TEST_ASSERT_EQUAL_INT(JCE_HOST_STORE_OK, jce_host_store_write(test_owner,
        "s", 1, "commit", 6, JCE_PLATFORM_TEXT_REPLACE, &request));
    ports.cancel_store = test_owner;
    ports.cancel_request = request;
    host_store_ports_advance();
    TEST_ASSERT_EQUAL_UINT(1, ports.core_writes);
    JcePlatformTextStatus status; const char *view; size_t size;
    TEST_ASSERT_EQUAL_INT(JCE_HOST_STORE_REQUEST_COMPLETED,
        jce_host_store_poll(test_owner, request, &status, &view, &size));
    TEST_ASSERT_EQUAL_INT(JCE_PLATFORM_TEXT_OK, status);
}

static void test_close_timeout_borrow_and_lease_uncertainty_retain_owner(void)
{
    open_store(2, 32);
    TEST_ASSERT_FALSE(jce_host_store_bind_runtime_internal(test_owner,
        JCE_PROJECT_IDENTITY_VALID, "abcdef1234567890abcdef1234567890", 32));
    TEST_ASSERT_TRUE(jce_host_store_bind_runtime_internal(test_owner,
        JCE_PROJECT_IDENTITY_VALID, test_id, 32));
    TEST_ASSERT_EQUAL_INT(JCE_HOST_STORE_BUSY,
        jce_host_store_try_close(&test_owner, JCE_HOST_STORE_DRAIN, 10));
    TEST_ASSERT_NOT_NULL(test_owner);
    TEST_ASSERT_EQUAL_UINT(0, ports.lease_releases);
    jce_host_store_unbind_runtime_internal(test_owner);
    JceHostStoreRequest request;
    TEST_ASSERT_EQUAL_INT(JCE_HOST_STORE_OK, jce_host_store_write(test_owner,
        "s", 1, "one", 3, JCE_PLATFORM_TEXT_REPLACE, &request));
    ports.worker_blocked = true;
    TEST_ASSERT_EQUAL_INT(JCE_HOST_STORE_TIMED_OUT,
        jce_host_store_try_close(&test_owner, JCE_HOST_STORE_DRAIN, 1));
    TEST_ASSERT_NOT_NULL(test_owner);
    TEST_ASSERT_EQUAL_UINT(0, ports.lease_releases);
    ports.worker_blocked = false;
    ports.lease_release = JCE_PROCESS_LEASE_STATE_UNCERTAIN;
    TEST_ASSERT_EQUAL_INT(JCE_HOST_STORE_CLEANUP_REQUIRED,
        jce_host_store_try_close(&test_owner, JCE_HOST_STORE_DRAIN, 100));
    TEST_ASSERT_NOT_NULL(test_owner);
    TEST_ASSERT_EQUAL_UINT(1, ports.core_closes);
    TEST_ASSERT_EQUAL_UINT(1, ports.executor_destroys);
    TEST_ASSERT_EQUAL_INT(JCE_HOST_STORE_UNAVAILABLE,
        jce_host_store_write(test_owner, "s", 1, "x", 1,
            JCE_PLATFORM_TEXT_REPLACE, &request));
}

static void test_failed_open_retains_only_uncertain_cleanup_owner(void)
{
    JceHostStoreConfig config;
    jce_host_store_config_init(&config);
    config.project_id = test_id; config.project_id_size = 32;
    ports.lease_result = JCE_PROCESS_LEASE_UNAVAILABLE;
    ports.lease_failed_owner = true;
    ports.lease_release = JCE_PROCESS_LEASE_STATE_UNCERTAIN;
    TEST_ASSERT_EQUAL_INT(JCE_HOST_STORE_CLEANUP_REQUIRED,
        jce_host_store_open_owned(&config, &test_owner));
    TEST_ASSERT_NOT_NULL(test_owner);
    TEST_ASSERT_EQUAL_UINT(0, ports.core_opens);
    TEST_ASSERT_FALSE(jce_host_store_bind_runtime_internal(test_owner,
        JCE_PROJECT_IDENTITY_VALID, test_id, 32));
}

static void test_token_exhaustion_never_reuses_a_stale_token(void)
{
    open_store(2, 32);
    test_owner->next_request = UINT64_MAX;
    JceHostStoreRequest last, refused = 99;
    TEST_ASSERT_EQUAL_INT(JCE_HOST_STORE_OK, jce_host_store_write(test_owner,
        "s", 1, "x", 1, JCE_PLATFORM_TEXT_REPLACE, &last));
    TEST_ASSERT_EQUAL_UINT64(UINT64_MAX, last);
    TEST_ASSERT_TRUE(jce_host_store_release(test_owner, last));
    TEST_ASSERT_EQUAL_INT(JCE_HOST_STORE_LIMIT, jce_host_store_write(test_owner,
        "s", 1, "x", 1, JCE_PLATFORM_TEXT_REPLACE, &refused));
    TEST_ASSERT_EQUAL_UINT64(0, refused);
}

static void test_constructor_oom_and_explicit_open_timeout(void)
{
    JceHostStoreConfig config;
    jce_host_store_config_init(&config);
    config.project_id = test_id; config.project_id_size = 32;
    for (int failed = 0; failed < 6; ++failed) {
        ports.fail_allocation_after = failed;
        TEST_ASSERT_NOT_EQUAL(JCE_HOST_STORE_OK,
            jce_host_store_open_owned(&config, &test_owner));
        ports.fail_allocation_after = -1;
        if (test_owner) TEST_ASSERT_EQUAL_INT(JCE_HOST_STORE_OK,
            jce_host_store_try_close(&test_owner, JCE_HOST_STORE_ABORT, 100));
        TEST_ASSERT_EQUAL_UINT(0, ports.live_allocations);
    }
    ports.worker_blocked = true; config.open_timeout_ms = 1;
    TEST_ASSERT_EQUAL_INT(JCE_HOST_STORE_TIMED_OUT,
        jce_host_store_open_owned(&config, &test_owner));
    TEST_ASSERT_NOT_NULL(test_owner);
    JceHostStoreRequest request = 9;
    TEST_ASSERT_EQUAL_INT(JCE_HOST_STORE_UNAVAILABLE,
        jce_host_store_read(test_owner, "s", 1, &request));
    TEST_ASSERT_EQUAL_UINT64(0, request);
    ports.worker_blocked = false;
}

static void test_requests_keep_order_core_failure_and_allocation_refusal(void)
{
    open_store(4, 64);
    ports.fail_allocation_after = 0;
    JceHostStoreRequest refused = 9;
    TEST_ASSERT_EQUAL_INT(JCE_HOST_STORE_NO_MEMORY, jce_host_store_write(test_owner,
        "s", 1, "a", 1, JCE_PLATFORM_TEXT_REPLACE, &refused));
    TEST_ASSERT_EQUAL_UINT64(0, refused); ports.fail_allocation_after = -1;
    JceHostStoreRequest requests[3];
    for (unsigned i = 0; i < 3; ++i) {
        const char text = (char)('a' + i);
        TEST_ASSERT_EQUAL_INT(JCE_HOST_STORE_OK, jce_host_store_write(test_owner,
            "s", 1, &text, 1, JCE_PLATFORM_TEXT_REPLACE, &requests[i]));
    }
    ports.write_status = JCE_PLATFORM_TEXT_IO_ERROR;
    host_store_ports_advance();
    TEST_ASSERT_EQUAL_STRING("abc", ports.write_order);
    for (unsigned i = 0; i < 3; ++i) {
        JcePlatformTextStatus status; const char *view; size_t size;
        TEST_ASSERT_EQUAL_INT(JCE_HOST_STORE_REQUEST_COMPLETED,
            jce_host_store_poll(test_owner, requests[i], &status, &view, &size));
        TEST_ASSERT_EQUAL_INT(JCE_PLATFORM_TEXT_IO_ERROR, status);
    }
}

static void test_foreign_thread_never_borrows_or_retires_store(void)
{
    open_store(2, 32);
    ports.owner_thread = 3;
    JceHostStoreRequest request = 9;
    TEST_ASSERT_EQUAL_INT(JCE_HOST_STORE_WRONG_THREAD, jce_host_store_write(test_owner,
        "s", 1, "a", 1, JCE_PLATFORM_TEXT_REPLACE, &request));
    TEST_ASSERT_EQUAL_UINT64(0, request);
    TEST_ASSERT_EQUAL_INT(JCE_HOST_STORE_WRONG_THREAD,
        jce_host_store_try_close(&test_owner, JCE_HOST_STORE_ABORT, 100));
    TEST_ASSERT_NOT_NULL(test_owner);
    TEST_ASSERT_FALSE(jce_host_store_bind_runtime_internal(test_owner,
        JCE_PROJECT_IDENTITY_VALID, test_id, 32));
    TEST_ASSERT_EQUAL_UINT(0, ports.core_writes);
    TEST_ASSERT_EQUAL_UINT(0, ports.lease_releases);
    ports.owner_thread = 1;
}

static void test_unpolled_final_failure_is_observed_once_before_drain_retirement(void)
{
    open_store(2, 256);
    test_owner->next_request = UINT64_C(0xfedcba9876543210);
    JceHostStoreRequest request;
    ports.write_status = JCE_PLATFORM_TEXT_IO_ERROR;
    ports.worker_blocked = true;
    begin_write_observation(true);
    TEST_ASSERT_EQUAL_INT(JCE_HOST_STORE_OK, jce_host_store_write(test_owner,
        "private-key", 11, "private-payload", 15, JCE_PLATFORM_TEXT_CREATE_NEW, &request));
    TEST_ASSERT_EQUAL_INT(JCE_HOST_STORE_TIMED_OUT,
        jce_host_store_try_close(&test_owner, JCE_HOST_STORE_DRAIN, 0));
    TEST_ASSERT_NOT_NULL(test_owner);
    TEST_ASSERT_EQUAL_UINT(0, ports.core_writes);
    TEST_ASSERT_EQUAL_UINT(0, diagnosis.warnings);
    ports.worker_blocked = false;
    TEST_ASSERT_EQUAL_INT(JCE_HOST_STORE_OK,
        jce_host_store_try_close(&test_owner, JCE_HOST_STORE_DRAIN, 100));
    TEST_ASSERT_NULL(test_owner);
    TEST_ASSERT_EQUAL_UINT(1, ports.core_writes);
    TEST_ASSERT_EQUAL_UINT(1, write_status_events(JCE_PLATFORM_TEXT_IO_ERROR));
    TEST_ASSERT_EQUAL_UINT(1, diagnosis.warnings);
    TEST_ASSERT_TRUE(diagnosis.running && diagnosis.unlocked && diagnosis.lease_live);
    TEST_ASSERT_FALSE(diagnosis.truncated);
    TEST_ASSERT_NOT_NULL(strstr(diagnosis.message, "request=fedcba9876543210"));
    TEST_ASSERT_NOT_NULL(strstr(diagnosis.message, "mode=create_new core_status=7"));
    TEST_ASSERT_NULL(strstr(diagnosis.message, "private-key"));
    TEST_ASSERT_NULL(strstr(diagnosis.message, "private-payload"));
    TEST_ASSERT_NULL(strstr(diagnosis.message, test_id));
    TEST_ASSERT_NULL(strstr(diagnosis.message, "jce-host-store-port"));
    TEST_ASSERT_EQUAL_INT(JCE_HOST_STORE_OK,
        jce_host_store_try_close(&test_owner, JCE_HOST_STORE_DRAIN, 0));
    TEST_ASSERT_EQUAL_UINT(1, diagnosis.warnings);
    TEST_ASSERT_EQUAL_UINT(1, write_status_events(JCE_PLATFORM_TEXT_IO_ERROR));
}

static void test_successful_unpolled_write_has_core_result_without_warning(void)
{
    open_store(2, 32);
    begin_write_observation(true);
    JceHostStoreRequest request;
    TEST_ASSERT_EQUAL_INT(JCE_HOST_STORE_OK, jce_host_store_write(test_owner,
        "s", 1, "ok", 2, JCE_PLATFORM_TEXT_REPLACE, &request));
    TEST_ASSERT_EQUAL_INT(JCE_HOST_STORE_OK,
        jce_host_store_try_close(&test_owner, JCE_HOST_STORE_DRAIN, 100));
    TEST_ASSERT_EQUAL_UINT(1, write_status_events(JCE_PLATFORM_TEXT_OK));
    TEST_ASSERT_EQUAL_UINT(0, diagnosis.warnings);
}

static void test_queued_cancel_emits_no_core_result_or_warning(void)
{
    open_store(2, 32);
    begin_write_observation(true);
    JceHostStoreRequest request;
    TEST_ASSERT_EQUAL_INT(JCE_HOST_STORE_OK, jce_host_store_write(test_owner,
        "s", 1, "cancel", 6, JCE_PLATFORM_TEXT_REPLACE, &request));
    TEST_ASSERT_TRUE(jce_host_store_cancel(test_owner, request));
    TEST_ASSERT_EQUAL_INT(JCE_HOST_STORE_OK,
        jce_host_store_try_close(&test_owner, JCE_HOST_STORE_DRAIN, 100));
    TEST_ASSERT_EQUAL_UINT(0, ports.core_writes);
    TEST_ASSERT_EQUAL_UINT(0, write_status_events(JCE_PLATFORM_TEXT_UNAVAILABLE));
    TEST_ASSERT_EQUAL_UINT(0, diagnosis.warnings);
}

static void test_late_cancel_and_repeated_poll_preserve_one_failed_core_result(void)
{
    open_store(2, 32);
    begin_write_observation(true);
    JceHostStoreRequest request;
    ports.write_status = JCE_PLATFORM_TEXT_IO_ERROR;
    TEST_ASSERT_EQUAL_INT(JCE_HOST_STORE_OK, jce_host_store_write(test_owner,
        "s", 1, "fail", 4, JCE_PLATFORM_TEXT_REPLACE, &request));
    ports.cancel_store = test_owner; ports.cancel_request = request;
    host_store_ports_advance();
    for (unsigned i = 0; i < 2; ++i) {
        JcePlatformTextStatus status; const char *text; size_t size;
        TEST_ASSERT_EQUAL_INT(JCE_HOST_STORE_REQUEST_COMPLETED,
            jce_host_store_poll(test_owner, request, &status, &text, &size));
        TEST_ASSERT_EQUAL_INT(JCE_PLATFORM_TEXT_IO_ERROR, status);
    }
    TEST_ASSERT_TRUE(jce_host_store_release(test_owner, request));
    TEST_ASSERT_EQUAL_UINT(1, write_status_events(JCE_PLATFORM_TEXT_IO_ERROR));
    TEST_ASSERT_EQUAL_UINT(1, diagnosis.warnings);
    TEST_ASSERT_NOT_NULL(strstr(diagnosis.message, "mode=replace core_status=7"));
    TEST_ASSERT_EQUAL_INT(JCE_HOST_STORE_OK,
        jce_host_store_try_close(&test_owner, JCE_HOST_STORE_DRAIN, 100));
    TEST_ASSERT_EQUAL_UINT(1, diagnosis.warnings);
    TEST_ASSERT_EQUAL_UINT(1, write_status_events(JCE_PLATFORM_TEXT_IO_ERROR));
}

static void test_trace_disabled_failure_still_reaches_real_warning_sink(void)
{
    open_store(2, 32);
    begin_write_observation(false);
    JceHostStoreRequest request;
    ports.write_status = JCE_PLATFORM_TEXT_IO_ERROR;
    TEST_ASSERT_EQUAL_INT(JCE_HOST_STORE_OK, jce_host_store_write(test_owner,
        "s", 1, "fail", 4, JCE_PLATFORM_TEXT_REPLACE, &request));
    TEST_ASSERT_EQUAL_INT(JCE_HOST_STORE_OK,
        jce_host_store_try_close(&test_owner, JCE_HOST_STORE_DRAIN, 100));
    TEST_ASSERT_EQUAL_UINT(0, write_status_events(JCE_PLATFORM_TEXT_IO_ERROR));
    TEST_ASSERT_EQUAL_UINT(1, diagnosis.warnings);
}

int main(void)
{
    UNITY_BEGIN();
    RUN_TEST(test_identity_and_thread_capability_fail_before_storage);
    RUN_TEST(test_namespace_and_lease_precede_worker_core_open);
    RUN_TEST(test_accepted_write_owns_payload_and_retains_unpumped_result);
    RUN_TEST(test_read_view_survives_poll_until_explicit_release);
    RUN_TEST(test_bounds_and_submit_refusal_never_hide_acceptance);
    RUN_TEST(test_queue_cancel_and_released_generation_do_not_enter_core);
    RUN_TEST(test_late_cancel_preserves_actual_committed_result);
    RUN_TEST(test_close_timeout_borrow_and_lease_uncertainty_retain_owner);
    RUN_TEST(test_failed_open_retains_only_uncertain_cleanup_owner);
    RUN_TEST(test_token_exhaustion_never_reuses_a_stale_token);
    RUN_TEST(test_constructor_oom_and_explicit_open_timeout);
    RUN_TEST(test_requests_keep_order_core_failure_and_allocation_refusal);
    RUN_TEST(test_foreign_thread_never_borrows_or_retires_store);
    RUN_TEST(test_unpolled_final_failure_is_observed_once_before_drain_retirement);
    RUN_TEST(test_successful_unpolled_write_has_core_result_without_warning);
    RUN_TEST(test_queued_cancel_emits_no_core_result_or_warning);
    RUN_TEST(test_late_cancel_and_repeated_poll_preserve_one_failed_core_result);
    RUN_TEST(test_trace_disabled_failure_still_reaches_real_warning_sink);
    return UNITY_END();
}
