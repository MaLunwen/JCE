/* Real threaded executor and current Core/Platform owners. No Engine or GPU. */
#include <jce/application/jce_host_store.h>
#include <jce/os/core/jce_async.h>
#include <jce/os/core/jce_thread.h>
#include <jce/os/core/jce_timer.h>
#include <stdio.h>
#include <string.h>

static uint64_t main_thread;
static unsigned core_owner_calls, core_worker_calls;
static JceSemaphore *entered, *resume;

static void observe_core(void)
{
    if (jce_thread_current_id() == main_thread) ++core_owner_calls;
    else ++core_worker_calls;
}
static JcePlatformServices *native_open(const char *path)
{
    observe_core(); return jce_platform_init_local_saves(path);
}
static void native_close(JcePlatformServices *service)
{
    observe_core(); jce_platform_shutdown(service);
}
static JcePlatformTextStatus native_read(JcePlatformServices *service,
    const char *key, size_t key_size, char **out, size_t *out_size)
{
    observe_core(); return jce_platform_save_text_read(service, key, key_size, out, out_size);
}
static JcePlatformTextStatus native_write(JcePlatformServices *service,
    const char *key, size_t key_size, const char *text, size_t text_size,
    JcePlatformTextWriteMode mode)
{
    observe_core();
    if (entered) { jce_semaphore_signal(entered); jce_semaphore_wait(resume); }
    return jce_platform_save_text_write(service, key, key_size, text, text_size, mode);
}
#define jce_platform_init_local_saves native_open
#define jce_platform_shutdown native_close
#define jce_platform_save_text_read native_read
#define jce_platform_save_text_write native_write
#include "../../../engine/src/application/jce_host_store.c"
#undef jce_platform_init_local_saves
#undef jce_platform_shutdown
#undef jce_platform_save_text_read
#undef jce_platform_save_text_write

static const char payload[] = "{\"session\":\"persisted\",\"route\":\"\xe6\xb9\x96\xe8\xb0\xb7\",\"note\":\"a\\n\\\"b\"}";

static int completed(JceHostStore *store, JceHostStoreRequest request,
    JcePlatformTextStatus expected, bool compare)
{
    const uint64_t start = jce_time_ticks_ms();
    while (jce_time_ticks_ms() - start < 3000) {
        JcePlatformTextStatus status; const char *view; size_t size;
        JceHostStoreRequestOutcome outcome = jce_host_store_poll(store, request, &status, &view, &size);
        if (outcome == JCE_HOST_STORE_REQUEST_COMPLETED) {
            if (status != expected) return 1;
            if (compare && (!view || size != sizeof(payload) - 1 ||
                memcmp(view, payload, size) != 0 || view[size] != 0)) return 2;
            return 0;
        }
        if (outcome != JCE_HOST_STORE_REQUEST_PENDING) return 3;
        jce_thread_sleep_ms(1);
    }
    return 4;
}

int main(int argc, char **argv)
{
    if (argc != 3) return 20;
    main_thread = jce_thread_current_id();
    JceHostStoreConfig config;
    jce_host_store_config_init(&config);
    config.project_id = argv[2]; config.project_id_size = strlen(argv[2]);
    JceHostStore *store = NULL;
    JceHostStoreStatus opened = jce_host_store_open_owned(&config, &store);
    if (strcmp(argv[1], "busy") == 0) {
        if (store) (void)jce_host_store_try_close(&store, JCE_HOST_STORE_ABORT, 1000);
        printf("BUSY_STATUS %d\n", (int)opened);
        return opened == JCE_HOST_STORE_BUSY && !store && !core_worker_calls ? 0 : 21;
    }
    if (opened != JCE_HOST_STORE_OK) {
        if (store) (void)jce_host_store_try_close(&store, JCE_HOST_STORE_ABORT, 1000);
        printf("OPEN_FAILURE %d\n", (int)opened); return 22;
    }
    int result = 0;
    JceHostStoreRequest request = 0;
    if (strcmp(argv[1], "hold") == 0) {
        puts("READY"); fflush(stdout); (void)getchar();
    } else if (strcmp(argv[1], "read") == 0 || strcmp(argv[1], "absent") == 0) {
        result = jce_host_store_read(store, "session", 7, &request) != JCE_HOST_STORE_OK ? 23
            : completed(store, request, strcmp(argv[1], "read") == 0
                ? JCE_PLATFORM_TEXT_OK : JCE_PLATFORM_TEXT_NOT_FOUND,
                strcmp(argv[1], "read") == 0);
    } else if (strcmp(argv[1], "write") == 0) {
        result = jce_host_store_write(store, "session", 7, payload, sizeof(payload) - 1,
            JCE_PLATFORM_TEXT_REPLACE, &request) != JCE_HOST_STORE_OK ? 24
            : completed(store, request, JCE_PLATFORM_TEXT_OK, false);
    } else if (strcmp(argv[1], "gated") == 0) {
        entered = jce_semaphore_create(0); resume = jce_semaphore_create(0);
        if (!entered || !resume) result = 25;
        else if (jce_host_store_write(store, "session", 7, payload, sizeof(payload) - 1,
                JCE_PLATFORM_TEXT_REPLACE, &request) != JCE_HOST_STORE_OK ||
            !jce_semaphore_wait_timeout(entered, 1000)) result = 26;
        else {
            if (jce_host_store_try_close(&store, JCE_HOST_STORE_ABORT, 1) != JCE_HOST_STORE_TIMED_OUT || !store)
                result = 27;
            else { puts("RETENTION_READY"); fflush(stdout); (void)getchar(); }
        }
        if (resume) jce_semaphore_signal(resume);
        if (!result) result = completed(store, request, JCE_PLATFORM_TEXT_OK, false);
        if (!result) puts("COMMITTED_AFTER_ABORT");
    } else result = 28;
    if (request) (void)jce_host_store_release(store, request);
    JceHostStoreStatus closed = jce_host_store_try_close(&store, JCE_HOST_STORE_DRAIN, 1000);
    if (closed != JCE_HOST_STORE_OK || store) result = 29;
    if (entered) jce_semaphore_destroy(entered);
    if (resume) jce_semaphore_destroy(resume);
    if (core_owner_calls) result = 30;
    printf("CORE_CALLS owner=%u worker=%u\n", core_owner_calls, core_worker_calls);
    return result;
}
