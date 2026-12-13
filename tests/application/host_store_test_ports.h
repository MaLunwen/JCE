/* Deterministic typed boundaries around the complete HostStore owner. */
#ifndef JCE_HOST_STORE_TEST_PORTS_H
#define JCE_HOST_STORE_TEST_PORTS_H

#include <jce/application/jce_host_store.h>
#include <jce/os/core/jce_alloc.h>
#include <jce/os/core/jce_async.h>
#include <jce/os/core/jce_filesystem.h>
#include <jce/os/core/jce_path.h>
#include <jce/os/core/jce_thread.h>
#include <jce/os/core/jce_timer.h>
#include <jce/os/platform/jce_host_paths.h>
#include <jce/os/platform/jce_single_instance.h>
#include <string.h>

struct JceMutex { unsigned held; };
struct JceProcessLease { unsigned owned; };
struct JcePlatformServices { unsigned live; };
struct JceAsyncTask {
    JceAsyncTaskDesc desc;
    JceAsyncState state;
    unsigned refs;
    bool cancel;
};
struct JceAsyncExecutor {
    JceAsyncExecutionMode mode;
    JceAsyncTask *task;
};
struct JceAsyncContext { JceAsyncTask *task; };

static struct {
    uint64_t owner_thread, clock_ms;
    bool force_cooperative, refuse_submit, worker_blocked, core_open_refused;
    bool lease_failed_owner, executor_live, refuse_directory, refuse_path;
    int fail_allocation_after;
    unsigned live_allocations, allocations, path_calls, directory_calls;
    unsigned lease_acquires, lease_releases, core_opens, core_closes;
    unsigned core_reads, core_writes, core_calls_on_owner, executor_destroys;
    unsigned live_core;
    JceProcessLeaseResult lease_result;
    JceProcessLeaseState lease_release;
    JcePlatformTextStatus read_status, write_status;
    JceAsyncExecutor *executor;
    JceHostStore *cancel_store;
    JceHostStoreRequest cancel_request;
    char org[32], app[32], lock_path[1024], last_key[65], last_text[128];
    char write_order[65];
    void *live[256];
} ports;
static JceProcessLease ports_lease;

static void host_store_ports_reset(void)
{
    memset(&ports, 0, sizeof(ports));
    memset(&ports_lease, 0, sizeof(ports_lease));
    ports.owner_thread = 1;
    ports.fail_allocation_after = -1;
    ports.lease_result = JCE_PROCESS_LEASE_ACQUIRED;
    ports.lease_release = JCE_PROCESS_LEASE_STATE_RETIRED;
    ports.read_status = ports.write_status = JCE_PLATFORM_TEXT_OK;
}
static void *ports_malloc(size_t bytes)
{
    if (ports.fail_allocation_after == 0) return NULL;
    if (ports.fail_allocation_after > 0) --ports.fail_allocation_after;
    void *p = jce_malloc(bytes);
    if (!p) return NULL;
    for (size_t i = 0; i < 256; ++i) if (!ports.live[i]) {
        ports.live[i] = p; ++ports.live_allocations; ++ports.allocations; return p;
    }
    jce_free(p); TEST_FAIL_MESSAGE("bounded test allocation inventory full");
    return NULL;
}
static void ports_free(void *p)
{
    if (!p) return;
    bool found = false;
    for (size_t i = 0; i < 256; ++i) if (ports.live[i] == p) {
        ports.live[i] = NULL; --ports.live_allocations; found = true; break;
    }
    TEST_ASSERT_TRUE(found);
    jce_free(p);
}
static JceMutex *ports_mutex_create(void)
{
    JceMutex *m = ports_malloc(sizeof(*m));
    if (m) m->held = 0;
    return m;
}
static void ports_mutex_destroy(JceMutex *m) { ports_free(m); }
static void ports_mutex_lock(JceMutex *m) { TEST_ASSERT_EQUAL_UINT(0, m->held); ++m->held; }
static void ports_mutex_unlock(JceMutex *m) { TEST_ASSERT_EQUAL_UINT(1, m->held); --m->held; }
static uint64_t ports_thread_id(void) { return ports.owner_thread; }
static uint64_t ports_ticks_ms(void) { return ports.clock_ms; }

static JceAsyncExecutor *ports_executor_create(const JceAsyncExecutorConfig *config)
{
    TEST_ASSERT_EQUAL_UINT(1, config->worker_count);
    TEST_ASSERT_EQUAL_INT(JCE_ASYNC_EXECUTION_THREADED, config->mode);
    JceAsyncExecutor *e = ports_malloc(sizeof(*e));
    if (e) {
        e->mode = ports.force_cooperative ? JCE_ASYNC_EXECUTION_COOPERATIVE : config->mode;
        e->task = NULL; ports.executor = e; ports.executor_live = true;
    }
    return e;
}
static JceAsyncExecutionMode ports_executor_mode(const JceAsyncExecutor *e) { return e->mode; }
static void ports_executor_stats(const JceAsyncExecutor *e, JceAsyncExecutorStats *out)
{
    memset(out, 0, sizeof(*out)); out->mode = e->mode;
    out->worker_count = e->mode == JCE_ASYNC_EXECUTION_THREADED ? 1 : 0;
}
static bool ports_task_terminal(const JceAsyncTask *task)
{
    return task && task->state >= JCE_ASYNC_STATE_SUCCEEDED;
}
static void ports_task_release(JceAsyncTask *task)
{
    TEST_ASSERT_TRUE(task->refs > 0);
    if (--task->refs == 0) ports_free(task);
}
static uint32_t ports_executor_pump(JceAsyncExecutor *e, const JceAsyncPumpBudget *budget)
{
    (void)budget;
    if (!e->task || !ports_task_terminal(e->task)) return 0;
    JceAsyncTask *task = e->task; e->task = NULL;
    TEST_ASSERT_NULL(task->desc.complete);
    TEST_ASSERT_NULL(task->desc.cleanup);
    ports_task_release(task); return 1;
}
static JceAsyncTask *ports_submit(JceAsyncExecutor *e, const JceAsyncTaskDesc *desc)
{
    if (ports.refuse_submit || e->task) return NULL;
    JceAsyncTask *task = ports_malloc(sizeof(*task));
    if (!task) return NULL;
    memset(task, 0, sizeof(*task)); task->desc = *desc;
    task->state = JCE_ASYNC_STATE_QUEUED; task->refs = 2;
    e->task = task; return task;
}
static void host_store_ports_advance(void)
{
    JceAsyncTask *task = ports.executor ? ports.executor->task : NULL;
    if (!task || ports_task_terminal(task) || ports.worker_blocked) return;
    const uint64_t old_thread = ports.owner_thread;
    ports.owner_thread = 2;
    task->state = JCE_ASYNC_STATE_RUNNING;
    JceAsyncContext context = {task};
    JceAsyncRunResult result = task->cancel ? JCE_ASYNC_RUN_CANCELLED
        : task->desc.work(&context, task->desc.user_data);
    task->state = task->cancel || result == JCE_ASYNC_RUN_CANCELLED ? JCE_ASYNC_STATE_CANCELLED
        : result == JCE_ASYNC_RUN_FAILED ? JCE_ASYNC_STATE_FAILED : JCE_ASYNC_STATE_SUCCEEDED;
    ports.owner_thread = old_thread;
}
static JceAsyncWaitResult ports_wait(JceAsyncTask *task, uint32_t timeout)
{
    if (ports_task_terminal(task)) return JCE_ASYNC_WAIT_COMPLETED;
    if (!timeout || ports.worker_blocked) {
        ports.clock_ms += timeout; return JCE_ASYNC_WAIT_TIMED_OUT;
    }
    host_store_ports_advance(); ++ports.clock_ms;
    return ports_task_terminal(task) ? JCE_ASYNC_WAIT_COMPLETED : JCE_ASYNC_WAIT_TIMED_OUT;
}
static bool ports_task_cancel(JceAsyncTask *task)
{
    if (ports_task_terminal(task)) return false;
    task->cancel = true; return true;
}
static bool ports_context_cancelled(const JceAsyncContext *ctx) { return ctx->task->cancel; }
static bool ports_executor_shutdown(JceAsyncExecutor *e, JceAsyncShutdownMode mode, uint32_t timeout)
{
    (void)mode;
    if (e->task && !ports_task_terminal(e->task) &&
        ports_wait(e->task, timeout) != JCE_ASYNC_WAIT_COMPLETED) return false;
    (void)ports_executor_pump(e, NULL); return true;
}
static void ports_executor_destroy(JceAsyncExecutor *e)
{
    TEST_ASSERT_NULL(e->task); ++ports.executor_destroys;
    ports.executor_live = false; ports.executor = NULL; ports_free(e);
}

static bool ports_app_data(const char *org, const char *app, char *out, size_t capacity)
{
    ++ports.path_calls;
    strcpy(ports.org, org); strcpy(ports.app, app);
    if (ports.refuse_path) return false;
#if JCE_PLATFORM_WINDOWS
    const char *path = "C:/jce-host-store-port";
#else
    const char *path = "/tmp/jce-host-store-port";
#endif
    if (strlen(path) >= capacity) return false;
    strcpy(out, path); return true;
}
static bool ports_mkdir(const char *path)
{
    TEST_ASSERT_NOT_NULL(path); ++ports.directory_calls; return !ports.refuse_directory;
}
static JceProcessLeaseResult ports_lease_acquire(const char *path, JceProcessLease **out)
{
    ++ports.lease_acquires; strcpy(ports.lock_path, path);
    if (ports.lease_result == JCE_PROCESS_LEASE_ACQUIRED || ports.lease_failed_owner) {
        ports_lease.owned = 1; *out = &ports_lease;
    }
    return ports.lease_result;
}
static JceProcessLeaseState ports_lease_release(JceProcessLease **owner)
{
    TEST_ASSERT_FALSE(ports.executor_live);
    TEST_ASSERT_EQUAL_UINT(0, ports.live_core);
    ++ports.lease_releases;
    if (!*owner) return JCE_PROCESS_LEASE_STATE_RETIRED;
    if (ports.lease_release == JCE_PROCESS_LEASE_STATE_RETIRED) {
        ports_lease.owned = 0; *owner = NULL;
    }
    return ports.lease_release;
}
static void ports_core_thread(void)
{
    if (ports.owner_thread == 1) ++ports.core_calls_on_owner;
    TEST_ASSERT_EQUAL_UINT(2, ports.owner_thread);
    TEST_ASSERT_EQUAL_UINT(1, ports_lease.owned);
}
static JcePlatformServices *ports_core_open(const char *directory)
{
    (void)directory; ports_core_thread(); ++ports.core_opens;
    if (ports.core_open_refused) return NULL;
    JcePlatformServices *service = ports_malloc(sizeof(*service));
    if (service) { service->live = 1; ++ports.live_core; }
    return service;
}
static void ports_core_close(JcePlatformServices *service)
{
    ports_core_thread(); ++ports.core_closes; --ports.live_core; ports_free(service);
}
static JcePlatformTextStatus ports_core_read(JcePlatformServices *service,
    const char *key, size_t key_size, char **out, size_t *out_size)
{
    (void)service; (void)key; (void)key_size; ports_core_thread(); ++ports.core_reads;
    *out = NULL; *out_size = 0;
    if (ports.read_status != JCE_PLATFORM_TEXT_OK) return ports.read_status;
    *out = ports_malloc(9); if (!*out) return JCE_PLATFORM_TEXT_NO_MEMORY;
    memcpy(*out, "retained", 9); *out_size = 8; return JCE_PLATFORM_TEXT_OK;
}
static JcePlatformTextStatus ports_core_write(JcePlatformServices *service,
    const char *key, size_t key_size, const char *text, size_t text_size,
    JcePlatformTextWriteMode mode)
{
    (void)service; (void)mode; ports_core_thread(); ++ports.core_writes;
    TEST_ASSERT_TRUE(ports.core_writes < sizeof(ports.write_order));
    ports.write_order[ports.core_writes - 1] = text_size ? text[0] : '-';
    TEST_ASSERT_TRUE(key_size < sizeof(ports.last_key));
    TEST_ASSERT_TRUE(text_size < sizeof(ports.last_text));
    memcpy(ports.last_key, key, key_size); ports.last_key[key_size] = 0;
    memcpy(ports.last_text, text, text_size); ports.last_text[text_size] = 0;
    if (ports.cancel_store) {
        ports.owner_thread = 1;
        TEST_ASSERT_TRUE(jce_host_store_cancel(ports.cancel_store, ports.cancel_request));
        /* An explicit ABORT may also cancel the enclosing async task after
         * Core admission. The actual Core return must survive that late flag. */
        ports.executor->task->cancel = true;
        ports.owner_thread = 2; ports.cancel_store = NULL;
    }
    return ports.write_status;
}

#define jce_malloc ports_malloc
#define jce_free ports_free
#define jce_mutex_create ports_mutex_create
#define jce_mutex_destroy ports_mutex_destroy
#define jce_mutex_lock ports_mutex_lock
#define jce_mutex_unlock ports_mutex_unlock
#define jce_thread_current_id ports_thread_id
#define jce_time_ticks_ms ports_ticks_ms
#define jce_async_executor_create ports_executor_create
#define jce_async_executor_mode ports_executor_mode
#define jce_async_executor_get_stats ports_executor_stats
#define jce_async_executor_pump ports_executor_pump
#define jce_async_executor_shutdown ports_executor_shutdown
#define jce_async_executor_destroy ports_executor_destroy
#define jce_async_submit ports_submit
#define jce_async_task_is_terminal ports_task_terminal
#define jce_async_task_release ports_task_release
#define jce_async_task_wait_timeout ports_wait
#define jce_async_task_cancel ports_task_cancel
#define jce_async_context_cancel_requested ports_context_cancelled
#define jce_host_get_app_data_folder ports_app_data
#define jce_fs_host_create_directory ports_mkdir
#define jce_process_lease_try_acquire ports_lease_acquire
#define jce_process_lease_try_release ports_lease_release
#define jce_platform_init_local_saves ports_core_open
#define jce_platform_shutdown ports_core_close
#define jce_platform_save_text_read ports_core_read
#define jce_platform_save_text_write ports_core_write

#endif
