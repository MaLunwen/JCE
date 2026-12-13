/* One host lifetime: identity -> official path -> lease -> worker-owned Core. */
#include "jce_host_store_internal.h"
#include <jce/os/core/jce_alloc.h>
#include <jce/os/core/jce_async.h>
#include <jce/os/core/jce_filesystem.h>
#include <jce/os/core/jce_log.h>
#include <jce/os/core/jce_path.h>
#include <jce/os/core/jce_thread.h>
#include <jce/os/core/jce_timer.h>
#include <jce/os/core/jce_trace.h>
#include <jce/os/platform/jce_host_paths.h>
#include <jce/os/platform/jce_single_instance.h>
#include <inttypes.h>
#include <string.h>

#if JCE_PLATFORM_WEB && !defined(__EMSCRIPTEN_PTHREADS__)
#include <emscripten.h>
#define HOST_STORE_BROWSER 1

EM_JS(int, host_store_browser_available, (void), {
    try { return typeof indexedDB !== "undefined" && !!indexedDB; }
    catch (error) { return 0; }
});

EM_JS(void, host_store_browser_start, (uintptr_t owner, const char *project,
    const char *key, size_t key_size, int write, int create_new,
    const char *payload, size_t payload_size, size_t max_bytes), {
    if (!Module["jceHostStoreRequests"]) Module["jceHostStoreRequests"] = new Map();
    const active = Module["jceHostStoreRequests"];
    const result = { code: 0, bytes: null };
    active.set(owner, result);
    const end = (code, bytes = null) => { result.bytes = bytes; result.code = code; };
    const name = UTF8ToString(key, key_size);
    if (name.length !== key_size || !/^[a-z0-9_-]+$/.test(name)) { end(-4); return; }
    const slot = UTF8ToString(project) + "/" + name;
    let data;
    try {
        if (write) {
            data = HEAPU8.slice(payload, payload + payload_size);
            if (data.includes(0)) { end(-6); return; }
            try { new TextDecoder("utf-8", {fatal: true}).decode(data); }
            catch (error) { end(-6); return; }
        }
        const open = indexedDB.open("JCE.ProjectStore", 1);
        open.onupgradeneeded = () => {
            if (result.code) open.transaction.abort();
            else open.result.createObjectStore("text");
        };
        open.onerror = () => end(-3);
        open.onblocked = () => end(-3);
        open.onsuccess = () => {
            const db = open.result;
            if (result.code) { db.close(); return; }
            try {
                const tx = db.transaction("text", write ? "readwrite" : "readonly");
                const store = tx.objectStore("text");
                const req = write ? (create_new ? store.add(data, slot) : store.put(data, slot)) : store.get(slot);
                tx.onabort = () => {
                    db.close();
                    end(req.error?.name === "ConstraintError" ? -2 : -7);
                };
                tx.oncomplete = () => {
                    db.close();
                    if (write) { end(1); return; }
                    const bytes = req.result;
                    if (bytes === undefined) { end(-1); return; }
                    if (!(bytes instanceof Uint8Array)) { end(-6); return; }
                    if (bytes.length > max_bytes) { end(-5); return; }
                    if (bytes.includes(0)) { end(-6); return; }
                    try { new TextDecoder("utf-8", {fatal: true}).decode(bytes); }
                    catch (error) { end(-6); return; }
                    end(bytes.length + 1, bytes);
                };
            } catch (error) { db.close(); end(-7); }
        };
    } catch (error) { end(-3); }
});

EM_JS(int, host_store_browser_status, (uintptr_t owner), {
    return Module["jceHostStoreRequests"].get(owner).code;
});

EM_JS(void, host_store_browser_retire, (uintptr_t owner, char *destination), {
    const active = Module["jceHostStoreRequests"];
    const result = active.get(owner);
    if (destination && result.bytes) HEAPU8.set(result.bytes, destination);
    active.delete(owner);
});
#endif

#define HOST_STORE_PATH_BYTES 1024u
#define HOST_STORE_READ_RESERVATION ((uint64_t)JCE_PLATFORM_TEXT_MAX_BYTES + 1u)

typedef enum HostStoreRowState {
    HOST_STORE_ROW_EMPTY,
    HOST_STORE_ROW_QUEUED,
    HOST_STORE_ROW_RUNNING,
    HOST_STORE_ROW_COMPLETED,
    HOST_STORE_ROW_CANCELLED
} HostStoreRowState;

typedef struct HostStoreRow {
    JceHostStoreRequest token;
    HostStoreRowState state;
    bool visible;
    bool write;
    char key[JCE_PLATFORM_TEXT_KEY_MAX_BYTES + 1u];
    size_t key_size;
    char *payload;
    size_t payload_size;
    char *result;
    size_t result_size;
    uint64_t reservation;
    JcePlatformTextWriteMode mode;
    JcePlatformTextStatus text_status;
} HostStoreRow;

typedef enum HostStoreWork {
    HOST_STORE_OPEN,
    HOST_STORE_REQUESTS,
    HOST_STORE_CLOSE
} HostStoreWork;

struct JceHostStore {
    uint64_t owner_thread;
    JceMutex *mutex;
    JceAsyncExecutor *executor;
    JceAsyncTask *task; /* Owner-thread reference; workers never inspect it. */
    HostStoreWork work;
    JceProcessLease *lease;
    JcePlatformServices *service;
    HostStoreRow *rows;
#ifdef HOST_STORE_BROWSER
    HostStoreRow *browser_row;
#endif
    uint32_t max_requests;
    uint32_t runtime_borrows;
    uint64_t max_retained_bytes;
    uint64_t retained_bytes;
    JceHostStoreRequest next_request;
    bool ready;
    bool closing;
    bool aborting;
    char project_id[JCE_PROJECT_IDENTITY_CAPACITY];
    char directory[HOST_STORE_PATH_BYTES];
};

static bool host_store_owner(const JceHostStore *store)
{
    return store && store->owner_thread == jce_thread_current_id();
}

static uint32_t host_store_remaining(uint64_t started, uint32_t timeout)
{
    const uint64_t elapsed = jce_time_ticks_ms() - started;
    return elapsed >= timeout ? 0u : timeout - (uint32_t)elapsed;
}

static void host_store_free_row(JceHostStore *store, HostStoreRow *row)
{
    jce_free(row->payload);
    jce_free(row->result);
    store->retained_bytes -= row->reservation;
    memset(row, 0, sizeof(*row));
}

/* Called with the store mutex. No task wait, IO or callback occurs here. */
static void host_store_collect(JceHostStore *store)
{
    for (uint32_t i = 0; i < store->max_requests; ++i) {
        HostStoreRow *row = &store->rows[i];
        if (!row->visible && (row->state == HOST_STORE_ROW_COMPLETED ||
                             row->state == HOST_STORE_ROW_CANCELLED))
            host_store_free_row(store, row);
    }
}

static HostStoreRow *host_store_find(JceHostStore *store, JceHostStoreRequest token)
{
    if (!token) return NULL;
    for (uint32_t i = 0; i < store->max_requests; ++i)
        if (store->rows[i].visible && store->rows[i].token == token)
            return &store->rows[i];
    return NULL;
}

static bool host_store_pending(JceHostStore *store)
{
    bool pending = false;
    jce_mutex_lock(store->mutex);
    for (uint32_t i = 0; i < store->max_requests; ++i)
        if (store->rows[i].state == HOST_STORE_ROW_QUEUED) { pending = true; break; }
    jce_mutex_unlock(store->mutex);
    return pending;
}

/* Observe each entered write once, before its row becomes collectable. This
 * is the Core outcome, independent of async execution or host retirement. */
static void host_store_observe_write(JceHostStoreRequest request,
    JcePlatformTextWriteMode mode, JcePlatformTextStatus result)
{
    if (jce_trace_enabled())
        jce_trace_counter(JCE_TRACE_CATEGORY_CORE, "host_store.write.core_status", (int64_t)result);
    if (result != JCE_PLATFORM_TEXT_OK)
        LOG_WARN("host_store", "write failed request=%016" PRIx64 " mode=%s core_status=%d",
            request, mode == JCE_PLATFORM_TEXT_CREATE_NEW ? "create_new" : "replace", (int)result);
}

static JceAsyncRunResult host_store_work(JceAsyncContext *context, void *user)
{
    JceHostStore *store = (JceHostStore *)user;
    if (store->work == HOST_STORE_OPEN) {
        JcePlatformServices *service = jce_platform_init_local_saves(store->directory);
        jce_mutex_lock(store->mutex);
        store->service = service;
        jce_mutex_unlock(store->mutex);
        return service ? JCE_ASYNC_RUN_SUCCESS : JCE_ASYNC_RUN_FAILED;
    }
    if (store->work == HOST_STORE_CLOSE) {
        jce_platform_shutdown(store->service);
        jce_mutex_lock(store->mutex);
        store->service = NULL;
        jce_mutex_unlock(store->mutex);
        return JCE_ASYNC_RUN_SUCCESS;
    }

    /* One bounded batch, not a resident service loop. Rows admitted while this
     * batch runs are selected by token order. The owner dispatches a later
     * batch from admission/poll if this fixed work bound has been reached. */
    for (uint32_t processed = 0; processed < store->max_requests; ++processed) {
        HostStoreRow *row = NULL;
        jce_mutex_lock(store->mutex);
        for (uint32_t i = 0; i < store->max_requests; ++i) {
            HostStoreRow *candidate = &store->rows[i];
            if (candidate->state == HOST_STORE_ROW_QUEUED &&
                (!row || candidate->token < row->token)) row = candidate;
        }
        if (!row) { jce_mutex_unlock(store->mutex); break; }
        if (store->aborting || jce_async_context_cancel_requested(context)) {
            row->state = HOST_STORE_ROW_CANCELLED;
            jce_mutex_unlock(store->mutex);
            continue;
        }
        row->state = HOST_STORE_ROW_RUNNING;
        jce_mutex_unlock(store->mutex);

        const bool write = row->write;
        const JceHostStoreRequest request = row->token;
        const JcePlatformTextWriteMode write_mode = row->mode;
        JcePlatformTextStatus result;
        char *text = NULL;
        size_t text_size = 0;
        if (row->write) {
            result = jce_platform_save_text_write(store->service,
                row->key, row->key_size, row->payload, row->payload_size, row->mode);
        } else {
            result = jce_platform_save_text_read(store->service,
                row->key, row->key_size, &text, &text_size);
        }
        /* No Store lock or VM callback is held. A released RUNNING row remains
         * owned; publishing COMPLETED below permits its immediate collection. */
        if (write) host_store_observe_write(request, write_mode, result);
        jce_mutex_lock(store->mutex);
        row->text_status = result;
        row->result = text;
        row->result_size = text_size;
        /* Cancellation cannot undo an entered Core operation. Its actual
         * return remains authoritative even when JceAsync ends CANCELLED. */
        row->state = HOST_STORE_ROW_COMPLETED;
        jce_mutex_unlock(store->mutex);
    }
    return JCE_ASYNC_RUN_SUCCESS;
}

static bool host_store_dispatch(JceHostStore *store, HostStoreWork work)
{
    JceAsyncTaskDesc desc;
    jce_async_task_desc_init(&desc);
    desc.work = host_store_work;
    desc.user_data = store;
    desc.debug_name = "host-store";
    desc.priority = JCE_ASYNC_PRIORITY_BACKGROUND;
    /* No completion or cleanup hook retains a VM, Runtime or store borrow. */
    desc.complete = NULL;
    desc.cleanup = NULL;
    store->work = work;
    store->task = jce_async_submit(store->executor, &desc);
    return store->task != NULL;
}

/* Threaded executors do not execute work from pump. This bounded pump has no
 * user callbacks; request results are stored in rows, independently of reaping. */
static void host_store_reap(JceHostStore *store)
{
    if (!store->executor) return;
    if (store->task && jce_async_task_is_terminal(store->task)) {
        jce_async_task_release(store->task);
        store->task = NULL;
    }
    JceAsyncPumpBudget budget = {0, 2, 1000};
    (void)jce_async_executor_pump(store->executor, &budget);
    jce_mutex_lock(store->mutex);
    host_store_collect(store);
    jce_mutex_unlock(store->mutex);
}

#ifdef HOST_STORE_BROWSER
static void host_store_browser_pump(JceHostStore *store)
{
    const uintptr_t owner = (uintptr_t)store;
    HostStoreRow *row = store->browser_row;
    if (row) {
        const int code = host_store_browser_status(owner);
        if (!code) return;
        JcePlatformTextStatus status = code < 0 ? (JcePlatformTextStatus)-code : JCE_PLATFORM_TEXT_OK;
        if (code > 0 && !row->write) {
            row->result = jce_malloc((size_t)code);
            if (!row->result) status = JCE_PLATFORM_TEXT_NO_MEMORY;
            else {
                row->result_size = (size_t)code - 1u;
                row->result[row->result_size] = '\0';
            }
        }
        host_store_browser_retire(owner, row->result);
        if (row->write) host_store_observe_write(row->token, row->mode, status);
        row->text_status = status;
        row->state = HOST_STORE_ROW_COMPLETED;
        store->browser_row = NULL;
        host_store_collect(store);
    }

    row = NULL;
    for (uint32_t i = 0; i < store->max_requests; ++i) {
        HostStoreRow *candidate = &store->rows[i];
        if (candidate->state == HOST_STORE_ROW_QUEUED &&
            (!row || candidate->token < row->token)) row = candidate;
    }
    if (!row) return;
    row->state = HOST_STORE_ROW_RUNNING;
    store->browser_row = row;
    host_store_browser_start(owner, store->project_id, row->key,
        row->key_size, row->write, row->mode == JCE_PLATFORM_TEXT_CREATE_NEW,
        row->payload, row->payload_size, JCE_PLATFORM_TEXT_MAX_BYTES);
}
#endif

static void host_store_maintain(JceHostStore *store)
{
#ifdef HOST_STORE_BROWSER
    if (store->ready && !store->closing) host_store_browser_pump(store);
    return;
#endif
    host_store_reap(store);
    if (!store->task && store->ready && !store->closing && host_store_pending(store))
        (void)host_store_dispatch(store, HOST_STORE_REQUESTS);
}

void JCE_CALL jce_host_store_config_init(JceHostStoreConfig *config)
{
    if (!config) return;
    memset(config, 0, sizeof(*config));
    config->struct_size = (uint32_t)sizeof(*config);
    config->max_requests = 8;
    config->max_retained_bytes = 4u * 1024u * 1024u;
    config->open_timeout_ms = 1000;
}

static JceHostStoreStatus host_store_open_failure(JceHostStore **owner,
    JceHostStoreStatus reason, uint64_t started, uint32_t timeout)
{
    JceHostStoreStatus cleanup = jce_host_store_try_close(owner,
        JCE_HOST_STORE_ABORT, host_store_remaining(started, timeout));
    return cleanup == JCE_HOST_STORE_OK ? reason
        : cleanup == JCE_HOST_STORE_TIMED_OUT ? cleanup : JCE_HOST_STORE_CLEANUP_REQUIRED;
}

JceHostStoreStatus JCE_CALL jce_host_store_open_owned(
    const JceHostStoreConfig *config, JceHostStore **out_owner)
{
    if (!out_owner || *out_owner || !config || config->struct_size < sizeof(*config) ||
        config->max_requests < 1 || config->max_requests > JCE_HOST_STORE_MAX_REQUESTS ||
        !config->max_retained_bytes || config->max_retained_bytes > JCE_HOST_STORE_MAX_RETAINED_BYTES ||
        config->open_timeout_ms == JCE_ASYNC_WAIT_INFINITE ||
        jce_project_identity_compare(config->project_id, config->project_id_size,
            config->project_id, config->project_id_size) != JCE_PROJECT_IDENTITY_VALID)
        return JCE_HOST_STORE_INVALID_ARGUMENT;
    const uint64_t started = jce_time_ticks_ms();
    JceHostStore *store = (JceHostStore *)jce_malloc(sizeof(*store));
    if (!store) return JCE_HOST_STORE_NO_MEMORY;
    memset(store, 0, sizeof(*store));
    store->owner_thread = jce_thread_current_id();
    store->max_requests = config->max_requests;
    store->max_retained_bytes = config->max_retained_bytes;
    store->next_request = 1;
    memcpy(store->project_id, config->project_id, JCE_PROJECT_IDENTITY_HEX_BYTES);
    store->mutex = jce_mutex_create();
    store->rows = (HostStoreRow *)jce_malloc(sizeof(*store->rows) * store->max_requests);
    if (!store->mutex || !store->rows) {
        jce_free(store->rows);
        if (store->mutex) jce_mutex_destroy(store->mutex);
        jce_free(store);
        return JCE_HOST_STORE_NO_MEMORY;
    }
    memset(store->rows, 0, sizeof(*store->rows) * store->max_requests);
    *out_owner = store;

#ifdef HOST_STORE_BROWSER
    if (!host_store_browser_available())
        return host_store_open_failure(out_owner, JCE_HOST_STORE_UNAVAILABLE,
            started, config->open_timeout_ms);
    store->ready = true;
    return JCE_HOST_STORE_OK;
#endif

    JceAsyncExecutorConfig executor_config;
    jce_async_executor_config_init(&executor_config);
    executor_config.mode = JCE_ASYNC_EXECUTION_THREADED;
    executor_config.worker_count = 1;
    executor_config.max_tasks = 2;
    executor_config.reserve_latency_worker = false;
    executor_config.debug_name = "host-store";
    store->executor = jce_async_executor_create(&executor_config);
    if (!store->executor)
        return host_store_open_failure(out_owner, JCE_HOST_STORE_UNAVAILABLE,
            started, config->open_timeout_ms);
    JceAsyncExecutorStats stats;
    jce_async_executor_get_stats(store->executor, &stats);
    if (jce_async_executor_mode(store->executor) != JCE_ASYNC_EXECUTION_THREADED || stats.worker_count != 1)
        return host_store_open_failure(out_owner, JCE_HOST_STORE_UNAVAILABLE,
            started, config->open_timeout_ms);

    char official[HOST_STORE_PATH_BYTES], normalized[HOST_STORE_PATH_BYTES];
    char lock_path[HOST_STORE_PATH_BYTES], longest_slot[HOST_STORE_PATH_BYTES];
    char suffix[sizeof("cloudsaves/text-.bin") + JCE_PLATFORM_TEXT_KEY_MAX_BYTES];
    memcpy(suffix, "cloudsaves/text-", 16);
    memset(suffix + 16, 'a', JCE_PLATFORM_TEXT_KEY_MAX_BYTES);
    memcpy(suffix + 16 + JCE_PLATFORM_TEXT_KEY_MAX_BYTES, ".bin", 5);
    if (!jce_host_get_app_data_folder("JCE", "ProjectStore", official, sizeof(official)) ||
        !jce_path_normalize_host_absolute(normalized, sizeof(normalized), official) ||
        !jce_path_join(store->directory, sizeof(store->directory), normalized, store->project_id) ||
        !jce_path_join(longest_slot, sizeof(longest_slot), store->directory, suffix) ||
        !jce_path_join(lock_path, sizeof(lock_path), store->directory, "writer.lock"))
        return host_store_open_failure(out_owner, JCE_HOST_STORE_UNAVAILABLE,
            started, config->open_timeout_ms);
    if (!jce_fs_host_create_directory(store->directory))
        return host_store_open_failure(out_owner, JCE_HOST_STORE_IO_ERROR,
            started, config->open_timeout_ms);
    const JceProcessLeaseResult lease_result = jce_process_lease_try_acquire(lock_path, &store->lease);
    if (lease_result != JCE_PROCESS_LEASE_ACQUIRED)
        return host_store_open_failure(out_owner,
            lease_result == JCE_PROCESS_LEASE_BUSY ? JCE_HOST_STORE_BUSY : JCE_HOST_STORE_UNAVAILABLE,
            started, config->open_timeout_ms);
    if (!host_store_dispatch(store, HOST_STORE_OPEN))
        return host_store_open_failure(out_owner, JCE_HOST_STORE_UNAVAILABLE,
            started, config->open_timeout_ms);
    const JceAsyncWaitResult wait = jce_async_task_wait_timeout(store->task,
        host_store_remaining(started, config->open_timeout_ms));
    if (wait != JCE_ASYNC_WAIT_COMPLETED)
        return host_store_open_failure(out_owner,
            wait == JCE_ASYNC_WAIT_TIMED_OUT ? JCE_HOST_STORE_TIMED_OUT : JCE_HOST_STORE_CLEANUP_REQUIRED,
            started, config->open_timeout_ms);
    host_store_reap(store);
    if (!store->service)
        return host_store_open_failure(out_owner, JCE_HOST_STORE_IO_ERROR,
            started, config->open_timeout_ms);
    store->ready = true;
    return JCE_HOST_STORE_OK;
}

JceProjectIdentityStatus JCE_CALL jce_host_store_project_identity(
    const JceHostStore *store, char *out, size_t capacity)
{
    if (out && capacity) out[0] = '\0';
    if (!host_store_owner(store) || !out || capacity < JCE_PROJECT_IDENTITY_CAPACITY)
        return JCE_PROJECT_IDENTITY_INVALID;
    memcpy(out, store->project_id, JCE_PROJECT_IDENTITY_CAPACITY);
    return JCE_PROJECT_IDENTITY_VALID;
}

static JceHostStoreStatus host_store_admit(JceHostStore *store,
    const char *key, size_t key_size, const char *text, size_t text_size,
    bool write, JcePlatformTextWriteMode mode, JceHostStoreRequest *out_request)
{
    if (out_request) *out_request = 0;
    if (!store || !out_request || !key || !key_size || key_size > JCE_PLATFORM_TEXT_KEY_MAX_BYTES ||
        (text_size && !text) || (write && mode != JCE_PLATFORM_TEXT_CREATE_NEW && mode != JCE_PLATFORM_TEXT_REPLACE))
        return JCE_HOST_STORE_INVALID_ARGUMENT;
    if (!host_store_owner(store)) return JCE_HOST_STORE_WRONG_THREAD;
    if (!store->ready || store->closing) return JCE_HOST_STORE_UNAVAILABLE;
    if (text_size > JCE_PLATFORM_TEXT_MAX_BYTES) return JCE_HOST_STORE_LIMIT;
    host_store_maintain(store);
    const uint64_t reservation = write ? (uint64_t)text_size + 1u : HOST_STORE_READ_RESERVATION;
    jce_mutex_lock(store->mutex);
    HostStoreRow *row = NULL;
    for (uint32_t i = 0; i < store->max_requests; ++i)
        if (store->rows[i].state == HOST_STORE_ROW_EMPTY) { row = &store->rows[i]; break; }
    if (!row || !store->next_request || reservation > store->max_retained_bytes - store->retained_bytes) {
        jce_mutex_unlock(store->mutex);
        return JCE_HOST_STORE_LIMIT;
    }
    char *payload = NULL;
    if (write) {
        payload = (char *)jce_malloc(text_size + 1u);
        if (!payload) { jce_mutex_unlock(store->mutex); return JCE_HOST_STORE_NO_MEMORY; }
        if (text_size) memcpy(payload, text, text_size);
        payload[text_size] = '\0';
    }
    row->token = store->next_request;
    store->next_request = store->next_request == UINT64_MAX ? 0 : store->next_request + 1;
    row->state = HOST_STORE_ROW_QUEUED;
    row->visible = true;
    row->write = write;
    memcpy(row->key, key, key_size);
    row->key[key_size] = '\0';
    row->key_size = key_size;
    row->payload = payload;
    row->payload_size = text_size;
    row->mode = mode;
    row->reservation = reservation;
    row->text_status = JCE_PLATFORM_TEXT_UNAVAILABLE;
    store->retained_bytes += reservation;
    const JceHostStoreRequest token = row->token;
    jce_mutex_unlock(store->mutex);
#ifdef HOST_STORE_BROWSER
    host_store_browser_pump(store);
#else
    if (!store->task && !host_store_dispatch(store, HOST_STORE_REQUESTS)) {
        jce_mutex_lock(store->mutex);
        host_store_free_row(store, row);
        jce_mutex_unlock(store->mutex);
        return JCE_HOST_STORE_UNAVAILABLE;
    }
#endif
    *out_request = token;
    return JCE_HOST_STORE_OK;
}

JceHostStoreStatus JCE_CALL jce_host_store_read(JceHostStore *store,
    const char *key, size_t key_size, JceHostStoreRequest *out_request)
{
    return host_store_admit(store, key, key_size, NULL, 0, false,
        JCE_PLATFORM_TEXT_REPLACE, out_request);
}

JceHostStoreStatus JCE_CALL jce_host_store_write(JceHostStore *store,
    const char *key, size_t key_size, const char *text, size_t text_size,
    JcePlatformTextWriteMode mode, JceHostStoreRequest *out_request)
{
    return host_store_admit(store, key, key_size, text, text_size, true, mode, out_request);
}

JceHostStoreRequestOutcome JCE_CALL jce_host_store_poll(JceHostStore *store,
    JceHostStoreRequest token, JcePlatformTextStatus *out_text_status,
    const char **out_text, size_t *out_size)
{
    if (out_text_status) *out_text_status = JCE_PLATFORM_TEXT_UNAVAILABLE;
    if (out_text) *out_text = NULL;
    if (out_size) *out_size = 0;
    if (!host_store_owner(store) || !out_text_status || !out_text || !out_size)
        return JCE_HOST_STORE_REQUEST_INVALID;
    host_store_maintain(store);
    jce_mutex_lock(store->mutex);
    const HostStoreRow *row = host_store_find(store, token);
    JceHostStoreRequestOutcome result = JCE_HOST_STORE_REQUEST_INVALID;
    if (row) {
        result = JCE_HOST_STORE_REQUEST_PENDING;
        if (row->state == HOST_STORE_ROW_CANCELLED) result = JCE_HOST_STORE_REQUEST_CANCELLED;
        if (row->state == HOST_STORE_ROW_COMPLETED) {
            result = JCE_HOST_STORE_REQUEST_COMPLETED;
            *out_text_status = row->text_status;
            *out_text = row->result;
            *out_size = row->result_size;
        }
    }
    jce_mutex_unlock(store->mutex);
    return result;
}

bool JCE_CALL jce_host_store_cancel(JceHostStore *store, JceHostStoreRequest token)
{
    if (!host_store_owner(store)) return false;
    jce_mutex_lock(store->mutex);
    HostStoreRow *row = host_store_find(store, token);
    bool found = row != NULL;
    if (row && row->state == HOST_STORE_ROW_QUEUED) row->state = HOST_STORE_ROW_CANCELLED;
    jce_mutex_unlock(store->mutex);
    return found;
}

bool JCE_CALL jce_host_store_release(JceHostStore *store, JceHostStoreRequest token)
{
    if (!host_store_owner(store)) return false;
    jce_mutex_lock(store->mutex);
    HostStoreRow *row = host_store_find(store, token);
    bool found = row != NULL;
    if (row) {
        row->visible = false;
        if (row->state == HOST_STORE_ROW_QUEUED) row->state = HOST_STORE_ROW_CANCELLED;
        host_store_collect(store);
    }
    jce_mutex_unlock(store->mutex);
    return found;
}

bool jce_host_store_bind_runtime_internal(JceHostStore *store,
    JceProjectIdentityStatus status, const char *project_id, size_t project_id_size)
{
    if (!host_store_owner(store) || !store->ready || store->closing ||
        store->runtime_borrows == UINT32_MAX || status != JCE_PROJECT_IDENTITY_VALID ||
        jce_project_identity_compare(store->project_id, JCE_PROJECT_IDENTITY_HEX_BYTES,
            project_id, project_id_size) != JCE_PROJECT_IDENTITY_VALID) return false;
    ++store->runtime_borrows;
    return true;
}

void jce_host_store_unbind_runtime_internal(JceHostStore *store)
{
    if (host_store_owner(store) && store->runtime_borrows) --store->runtime_borrows;
}

JceHostStoreStatus JCE_CALL jce_host_store_try_close(JceHostStore **owner,
    JceHostStoreCloseMode mode, uint32_t timeout_ms)
{
    if (!owner || (mode != JCE_HOST_STORE_DRAIN && mode != JCE_HOST_STORE_ABORT) ||
        timeout_ms == JCE_ASYNC_WAIT_INFINITE) return JCE_HOST_STORE_INVALID_ARGUMENT;
    JceHostStore *store = *owner;
    if (!store) return JCE_HOST_STORE_OK;
    if (!host_store_owner(store)) return JCE_HOST_STORE_WRONG_THREAD;
    if (store->runtime_borrows) return JCE_HOST_STORE_BUSY;
    const uint64_t started = jce_time_ticks_ms();
    store->closing = true;
    store->ready = false;
    jce_mutex_lock(store->mutex);
    store->aborting = store->aborting || mode == JCE_HOST_STORE_ABORT;
    if (store->aborting) {
        for (uint32_t i = 0; i < store->max_requests; ++i)
            if (store->rows[i].state == HOST_STORE_ROW_QUEUED)
                store->rows[i].state = HOST_STORE_ROW_CANCELLED;
    }
    jce_mutex_unlock(store->mutex);

#ifdef HOST_STORE_BROWSER
    host_store_browser_pump(store);
    if (store->browser_row) return JCE_HOST_STORE_TIMED_OUT;
#endif
    while (store->executor) {
        host_store_reap(store);
        if (store->task) {
            if (store->aborting && store->work != HOST_STORE_CLOSE)
                (void)jce_async_task_cancel(store->task);
            JceAsyncWaitResult wait = jce_async_task_wait_timeout(store->task,
                host_store_remaining(started, timeout_ms));
            if (wait != JCE_ASYNC_WAIT_COMPLETED)
                return wait == JCE_ASYNC_WAIT_TIMED_OUT
                    ? JCE_HOST_STORE_TIMED_OUT : JCE_HOST_STORE_CLEANUP_REQUIRED;
            continue;
        }
        if (!store->aborting && host_store_pending(store)) {
            if (!host_store_dispatch(store, HOST_STORE_REQUESTS)) return JCE_HOST_STORE_UNAVAILABLE;
            continue;
        }
        if (store->service) {
            if (!host_store_dispatch(store, HOST_STORE_CLOSE)) return JCE_HOST_STORE_UNAVAILABLE;
            continue;
        }
        if (!jce_async_executor_shutdown(store->executor, JCE_ASYNC_SHUTDOWN_DRAIN,
                host_store_remaining(started, timeout_ms))) return JCE_HOST_STORE_TIMED_OUT;
        jce_async_executor_destroy(store->executor);
        store->executor = NULL;
    }
    /* Retire every retained payload/result before the last native lease close.
     * Keep only the cleanup owner, mutex and identity if close is uncertain. */
    for (uint32_t i = 0; i < store->max_requests; ++i)
        host_store_free_row(store, &store->rows[i]);
    jce_free(store->rows);
    store->rows = NULL;
    store->max_requests = 0;
    /* No worker, callback, Core service, result or executor remains here. */
    if (store->lease && jce_process_lease_try_release(&store->lease) != JCE_PROCESS_LEASE_STATE_RETIRED)
        return JCE_HOST_STORE_CLEANUP_REQUIRED;
    jce_mutex_destroy(store->mutex);
    jce_free(store);
    *owner = NULL;
    return JCE_HOST_STORE_OK;
}
