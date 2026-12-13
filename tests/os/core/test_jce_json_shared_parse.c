/* Complete Core JSON owner, real parser/mutexes and bounded scheduling ports.
 * Failed overlap controls refuse the second vendor call, avoiding a race as
 * the test oracle. This is not a TSan or arbitrary scheduling certificate. */
#include <jce/os/core/jce_json.h>
#include <jce/os/core/jce_thread.h>
#include <jce/os/core/jce_filesystem.h>
#include <jce/os/core/jce_allocator.h>
#include <jce/os/core/jce_alloc.h>
#include <cjson/cJSON.h>
#include <SDL3/SDL.h>
#include <unity.h>
#include <stdio.h>
#include <string.h>

static SDL_AtomicInt active_parse, overlap, vendor_calls, create_calls;
static SDL_AtomicInt destroy_calls, live_mutexes, fail_create, held_first;
static SDL_AtomicInt hold_next, wait_failed, skip_host_read;
static JceSemaphore *entered, *contender, *release_first;
static bool timing_only;
static SDL_AtomicInt token_alloc_calls, live_tokens, fail_token;
static SDL_AtomicInt fail_create_number, bad_host_document;
static void *observed_token_alloc(size_t bytes)
{
    if (!timing_only) {
        SDL_AddAtomicInt(&token_alloc_calls, 1);
        if (SDL_CompareAndSwapAtomicInt(&fail_token, 1, 0)) return NULL;
    }
    void *token = jce_malloc(bytes);
    if (token && !timing_only) SDL_AddAtomicInt(&live_tokens, 1);
    return token;
}
static void observed_token_free(void *token)
{
    if (token && !timing_only) SDL_AddAtomicInt(&live_tokens, -1);
    jce_free(token);
}

static JceMutex *observed_mutex_create(void)
{
    if (timing_only) return jce_mutex_create();
    int attempt = SDL_AddAtomicInt(&create_calls, 1) + 1;
    if (attempt == SDL_GetAtomicInt(&fail_create_number)) return NULL;
    if (SDL_CompareAndSwapAtomicInt(&fail_create, 1, 0)) return NULL;
    JceMutex *mutex = jce_mutex_create();
    if (mutex) SDL_AddAtomicInt(&live_mutexes, 1);
    return mutex;
}
static void observed_mutex_destroy(JceMutex *mutex)
{
    if (!timing_only && mutex) {
        SDL_AddAtomicInt(&destroy_calls, 1);
        SDL_AddAtomicInt(&live_mutexes, -1);
    }
    jce_mutex_destroy(mutex);
}
static void observed_mutex_lock(JceMutex *mutex)
{
    if (!timing_only && SDL_GetAtomicInt(&held_first))
        jce_semaphore_signal(contender);
    jce_mutex_lock(mutex);
}
static void observed_mutex_unlock(JceMutex *mutex) { jce_mutex_unlock(mutex); }
static bool parse_enter(void)
{
    if (timing_only) return true;
    SDL_AddAtomicInt(&vendor_calls, 1);
    if (SDL_AddAtomicInt(&active_parse, 1) != 0) {
        SDL_SetAtomicInt(&overlap, 1);
        jce_semaphore_signal(contender);
        SDL_AddAtomicInt(&active_parse, -1);
        return false;
    }
    if (SDL_CompareAndSwapAtomicInt(&hold_next, 1, 0)) {
        SDL_SetAtomicInt(&held_first, 1);
        jce_semaphore_signal(entered);
        if (!jce_semaphore_wait_timeout(release_first, 3000))
            SDL_SetAtomicInt(&wait_failed, 1);
        SDL_SetAtomicInt(&held_first, 0);
    }
    return true;
}
static void parse_leave(void)
{
    if (!timing_only) SDL_AddAtomicInt(&active_parse, -1);
}
static cJSON *observed_parse_length(const char *text, size_t size,
                                   const char **end, cJSON_bool terminated)
{
    if (!parse_enter()) return NULL;
    cJSON *root = cJSON_ParseWithLengthOpts(text, size, end, terminated);
    parse_leave();
    return root;
}
static cJSON *observed_parse_nul(const char *text, const char **end,
                                cJSON_bool terminated)
{
    if (!parse_enter()) return NULL;
    cJSON *root = cJSON_ParseWithOpts(text, end, terminated);
    parse_leave();
    return root;
}
static void *observed_read_all(const char *path, uint64_t *size)
{
    if (SDL_CompareAndSwapAtomicInt(&bad_host_document, 1, 0)) {
        char *bad = jce_malloc(5);
        if (bad) memcpy(bad, "{bad", 5);
        if (size) *size = bad ? 4 : 0;
        return bad;
    }
    if (SDL_CompareAndSwapAtomicInt(&skip_host_read, 1, 0)) {
        if (size) *size = 0;
        return NULL;
    }
    return jce_fs_host_read_all(path, size);
}
#define jce_malloc observed_token_alloc
#define jce_free observed_token_free
#define jce_mutex_create observed_mutex_create
#define jce_mutex_destroy observed_mutex_destroy
#define jce_mutex_lock observed_mutex_lock
#define jce_mutex_unlock observed_mutex_unlock
#define cJSON_ParseWithLengthOpts observed_parse_length
#define cJSON_ParseWithOpts observed_parse_nul
#define jce_fs_host_read_all observed_read_all
#ifndef JCE_JSON_SHARED_OWNER
#define JCE_JSON_SHARED_OWNER "os/core/jce_json.c"
#endif
#include JCE_JSON_SHARED_OWNER
#undef jce_malloc
#undef jce_free
#undef jce_mutex_create
#undef jce_mutex_destroy
#undef jce_mutex_lock
#undef jce_mutex_unlock
#undef cJSON_ParseWithLengthOpts
#undef cJSON_ParseWithOpts
#undef jce_fs_host_read_all
#ifndef JCE_JSON_TEST_PATH
#define JCE_JSON_TEST_PATH "_ut_json_shared_parse.json"
#endif
static const char good[] = "{\"ok\":true}";

void setUp(void)
{
    timing_only = false;
    SDL_SetAtomicInt(&token_alloc_calls, 0); SDL_SetAtomicInt(&live_tokens, 0);
    SDL_SetAtomicInt(&fail_token, 0); SDL_SetAtomicInt(&fail_create_number, 0);
    SDL_SetAtomicInt(&bad_host_document, 0);
    SDL_SetAtomicInt(&active_parse, 0); SDL_SetAtomicInt(&overlap, 0);
    SDL_SetAtomicInt(&vendor_calls, 0); SDL_SetAtomicInt(&create_calls, 0);
    SDL_SetAtomicInt(&destroy_calls, 0); SDL_SetAtomicInt(&live_mutexes, 0);
    SDL_SetAtomicInt(&fail_create, 0); SDL_SetAtomicInt(&held_first, 0);
    SDL_SetAtomicInt(&hold_next, 0); SDL_SetAtomicInt(&wait_failed, 0);
    SDL_SetAtomicInt(&skip_host_read, 0);
    entered = jce_semaphore_create(0);
    contender = jce_semaphore_create(0);
    release_first = jce_semaphore_create(0);
    TEST_ASSERT_NOT_NULL(entered); TEST_ASSERT_NOT_NULL(contender);
    TEST_ASSERT_NOT_NULL(release_first);
    TEST_ASSERT_TRUE(jce_fs_host_write_all(JCE_JSON_TEST_PATH, good, sizeof good - 1));
}
void tearDown(void)
{
    jce_semaphore_destroy(entered); jce_semaphore_destroy(contender);
    jce_semaphore_destroy(release_first);
    entered = contender = release_first = NULL;
    (void)jce_fs_host_remove_file(JCE_JSON_TEST_PATH);
    TEST_ASSERT_EQUAL_INT(0, SDL_GetAtomicInt(&live_tokens));
    TEST_ASSERT_EQUAL_INT(0, SDL_GetAtomicInt(&active_parse));
    TEST_ASSERT_EQUAL_INT(0, SDL_GetAtomicInt(&live_mutexes));
    TEST_ASSERT_EQUAL_INT(0, SDL_GetAtomicInt(&wait_failed));
}
static void test_all_parse_routes_preserve_ordinary_semantics(void)
{
    JceJson *root = jce_json_parse(good, 0);
    TEST_ASSERT_NOT_NULL(root); jce_json_free(root);
    root = jce_json_parse("{\"a\":1} trailing", 7);
    TEST_ASSERT_NOT_NULL(root); jce_json_free(root);
    TEST_ASSERT_NULL(jce_json_parse_strict("{} trailing", 0));
    root = jce_json_parse_strict("{} \r\n", 0);
    TEST_ASSERT_NOT_NULL(root); jce_json_free(root);
    root = jce_json_parse_file(JCE_JSON_TEST_PATH);
    TEST_ASSERT_NOT_NULL(root); jce_json_free(root);
    SDL_SetAtomicInt(&skip_host_read, 1);
    root = jce_json_parse_file(JCE_JSON_TEST_PATH); /* Real SDL IO fallback. */
    TEST_ASSERT_NOT_NULL(root); jce_json_free(root);
    TEST_ASSERT_NULL(jce_json_parse(NULL, 4));
    TEST_ASSERT_NULL(jce_json_parse_strict(NULL, 4));
    TEST_ASSERT_NULL(jce_json_parse_file(NULL));
    TEST_ASSERT_EQUAL_INT(6, SDL_GetAtomicInt(&vendor_calls));
    TEST_ASSERT_EQUAL_INT(6, SDL_GetAtomicInt(&create_calls));
    TEST_ASSERT_EQUAL_INT(6, SDL_GetAtomicInt(&destroy_calls));
}
static void test_mutex_failure_refuses_then_next_epoch_recovers(void)
{
    SDL_SetAtomicInt(&fail_create, 1);
    JceJson *root = jce_json_parse(good, sizeof good - 1);
    if (root) jce_json_free(root);
    TEST_ASSERT_NULL(root);
    TEST_ASSERT_EQUAL_INT(0, SDL_GetAtomicInt(&vendor_calls));
    TEST_ASSERT_TRUE(jce_json_last_error()[0] != '\0');
    TEST_ASSERT_EQUAL_size_t((size_t)-1, jce_json_last_error_offset());
    root = jce_json_parse_strict(good, sizeof good - 1);
    TEST_ASSERT_NOT_NULL(root); jce_json_free(root);
    TEST_ASSERT_EQUAL_INT(2, SDL_GetAtomicInt(&create_calls));
    TEST_ASSERT_EQUAL_INT(1, SDL_GetAtomicInt(&destroy_calls));
    TEST_ASSERT_EQUAL_STRING("", jce_json_last_error());
}
static void test_failed_vendor_parse_unlocks_and_retires(void)
{
    TEST_ASSERT_NULL(jce_json_parse("{bad", 0));
    TEST_ASSERT_TRUE(jce_json_last_error()[0] != '\0');
    JceJson *root = jce_json_parse(good, 0);
    TEST_ASSERT_NOT_NULL(root); jce_json_free(root);
    TEST_ASSERT_EQUAL_STRING("", jce_json_last_error());
    TEST_ASSERT_EQUAL_INT(2, SDL_GetAtomicInt(&create_calls));
    TEST_ASSERT_EQUAL_INT(2, SDL_GetAtomicInt(&destroy_calls));
}
typedef struct WorkerResult { int ok; unsigned loops; } WorkerResult;
static void parse_once(void *arg)
{
    WorkerResult *result = (WorkerResult *)arg;
    JceJson *root = jce_json_parse_strict(good, sizeof good - 1);
    result->ok = root && jce_json_get_bool(root, "ok", false);
    jce_json_free(root);
}
static void test_waiting_borrower_shares_and_retires_one_mutex(void)
{
    WorkerResult first = {0}, second = {0};
    SDL_SetAtomicInt(&hold_next, 1);
    JceThread *a = jce_thread_create(parse_once, &first, "json.first");
    bool a_entered = a && jce_semaphore_wait_timeout(entered, 3000);
    JceThread *b = a_entered ? jce_thread_create(parse_once, &second, "json.second") : NULL;
    bool b_contended = b && jce_semaphore_wait_timeout(contender, 3000);
    jce_semaphore_signal(release_first);
    if (a) jce_thread_join(a);
    if (b) jce_thread_join(b);
    TEST_ASSERT_TRUE(a_entered); TEST_ASSERT_TRUE(b_contended);
    TEST_ASSERT_TRUE(first.ok); TEST_ASSERT_TRUE(second.ok);
    TEST_ASSERT_EQUAL_INT(0, SDL_GetAtomicInt(&overlap));
    TEST_ASSERT_EQUAL_INT(1, SDL_GetAtomicInt(&create_calls));
    TEST_ASSERT_EQUAL_INT(1, SDL_GetAtomicInt(&destroy_calls));
}
static void mixed_worker(void *arg)
{
    WorkerResult *result = (WorkerResult *)arg;
    result->ok = 1;
    for (unsigned i = 0; i < result->loops; ++i) {
        JceJson *root = jce_json_parse(good, 0);
        if (!root) result->ok = 0;
        jce_json_free(root);
        if (jce_json_parse_strict("{} trailing", 0)) result->ok = 0;
        if (!jce_json_last_error()[0]) result->ok = 0;
        root = jce_json_parse_file(JCE_JSON_TEST_PATH);
        if (!root || jce_json_last_error()[0]) result->ok = 0;
        jce_json_free(root);
        if (jce_json_parse("{bad", 0)) result->ok = 0;
        root = jce_json_parse_strict(good, sizeof good - 1);
        if (!root || jce_json_last_error()[0]) result->ok = 0;
        jce_json_free(root);
    }
}
static void test_bounded_native_threads_mix_valid_invalid_strict_and_file(void)
{
    WorkerResult result[4]; JceThread *threads[4] = {0};
    for (unsigned i = 0; i < 4; ++i) {
        result[i].ok = 0; result[i].loops = 48;
        threads[i] = jce_thread_create(mixed_worker, &result[i], "json.mixed");
    }
    for (unsigned i = 0; i < 4; ++i) if (threads[i]) jce_thread_join(threads[i]);
    for (unsigned i = 0; i < 4; ++i) {
        TEST_ASSERT_NOT_NULL(threads[i]); TEST_ASSERT_TRUE(result[i].ok);
    }
    TEST_ASSERT_EQUAL_INT(0, SDL_GetAtomicInt(&overlap));
    TEST_ASSERT_EQUAL_INT(960, SDL_GetAtomicInt(&vendor_calls));
    TEST_ASSERT_EQUAL_INT(SDL_GetAtomicInt(&create_calls), SDL_GetAtomicInt(&destroy_calls));
}
static void error_worker(void *arg)
{
    WorkerResult *result = (WorkerResult *)arg;
    JceJson *root = jce_json_parse("{bad", 0);
    jce_json_free(root);
    char error[192]; SDL_strlcpy(error, jce_json_last_error(), sizeof error);
    size_t offset = jce_json_last_error_offset();
    jce_semaphore_signal(entered);
    bool signalled = jce_semaphore_wait_timeout(release_first, 3000);
    result->ok = !root && signalled && error[0] &&
        !strcmp(error, jce_json_last_error()) && offset == jce_json_last_error_offset();
}
static void test_another_threads_success_does_not_clear_local_error(void)
{
    WorkerResult result = {0};
    JceThread *thread = jce_thread_create(error_worker, &result, "json.error");
    bool signalled = thread && jce_semaphore_wait_timeout(entered, 3000);
    JceJson *root = jce_json_parse(good, 0);
    bool own_ok = root && !jce_json_last_error()[0];
    jce_json_free(root);
    jce_semaphore_signal(release_first);
    if (thread) jce_thread_join(thread);
    TEST_ASSERT_TRUE(signalled); TEST_ASSERT_TRUE(own_ok); TEST_ASSERT_TRUE(result.ok);
}
static void test_retained_host_reuses_mutex_without_per_parse_heap(void)
{
    JceJsonParserLease *lease = jce_json_parser_acquire();
    bool acquired = lease != NULL;
    uint64_t ignored, allocs, bytes;
    jce_alloc_frame_delta(&ignored, &ignored);
    bool parsed = true;
    for (unsigned i = 0; i < 32; ++i) {
        JceJson *root = jce_json_parse(good, 0);
        parsed = parsed && root != NULL;
        jce_json_free(root);
    }
    jce_alloc_frame_delta(&allocs, &bytes);
    int creates = SDL_GetAtomicInt(&create_calls);
    int premature_destroys = SDL_GetAtomicInt(&destroy_calls);
    jce_json_parser_release(&lease);
    jce_json_parser_release(&lease);
    jce_json_parser_release(NULL);
    TEST_ASSERT_TRUE(acquired); TEST_ASSERT_TRUE(parsed); TEST_ASSERT_NULL(lease);
    TEST_ASSERT_EQUAL_INT(1, creates); TEST_ASSERT_EQUAL_INT(0, premature_destroys);
    TEST_ASSERT_EQUAL_UINT64(0, allocs); TEST_ASSERT_EQUAL_UINT64(0, bytes);
    TEST_ASSERT_EQUAL_INT(1, SDL_GetAtomicInt(&destroy_calls));
    TEST_ASSERT_EQUAL_INT(1, SDL_GetAtomicInt(&token_alloc_calls));
}
static void test_independent_hosts_release_only_their_retention(void)
{
    JceJsonParserLease *a = jce_json_parser_acquire();
    JceJsonParserLease *b = jce_json_parser_acquire();
    bool acquired = a && b;
    JceJson *root = jce_json_parse(good, 0);
    bool parsed = root != NULL; jce_json_free(root);
    jce_json_parser_release(&a);
    int after_a = SDL_GetAtomicInt(&destroy_calls);
    root = jce_json_parse_strict(good, 0);
    parsed = parsed && root != NULL; jce_json_free(root);
    int creates = SDL_GetAtomicInt(&create_calls);
    jce_json_parser_release(&b);
    TEST_ASSERT_TRUE(acquired); TEST_ASSERT_TRUE(parsed);
    TEST_ASSERT_NULL(a); TEST_ASSERT_NULL(b);
    TEST_ASSERT_EQUAL_INT(0, after_a); TEST_ASSERT_EQUAL_INT(1, creates);
    TEST_ASSERT_EQUAL_INT(1, SDL_GetAtomicInt(&destroy_calls));
}
static void test_lease_allocation_and_mutex_failure_roll_back_then_recover(void)
{
    SDL_SetAtomicInt(&fail_token, 1);
    JceJsonParserLease *a = jce_json_parser_acquire();
    bool token_failed = a == NULL;
    int initial_creates = SDL_GetAtomicInt(&create_calls);
    jce_json_parser_release(&a);
    SDL_SetAtomicInt(&fail_create, 1);
    a = jce_json_parser_acquire();
    bool mutex_failed = a == NULL;
    int after_failed_live = SDL_GetAtomicInt(&live_tokens);
    jce_json_parser_release(&a);
    a = jce_json_parser_acquire();
    bool recovered = a != NULL;
    SDL_SetAtomicInt(&fail_token, 1);
    JceJsonParserLease *b = jce_json_parser_acquire();
    bool second_failed = b == NULL;
    JceJson *root = jce_json_parse(good, 0);
    recovered = recovered && root != NULL; jce_json_free(root);
    jce_json_parser_release(&b); jce_json_parser_release(&a);
    TEST_ASSERT_TRUE(token_failed); TEST_ASSERT_EQUAL_INT(0, initial_creates);
    TEST_ASSERT_TRUE(mutex_failed); TEST_ASSERT_EQUAL_INT(0, after_failed_live);
    TEST_ASSERT_TRUE(recovered); TEST_ASSERT_TRUE(second_failed);
    TEST_ASSERT_EQUAL_INT(2, SDL_GetAtomicInt(&create_calls));
    TEST_ASSERT_EQUAL_INT(1, SDL_GetAtomicInt(&destroy_calls));
}
static void test_last_host_release_preserves_active_parser_and_waiter(void)
{
    JceJsonParserLease *lease = jce_json_parser_acquire();
    bool acquired = lease != NULL;
    WorkerResult first = {0}, second = {0};
    SDL_SetAtomicInt(&hold_next, 1);
    JceThread *a = jce_thread_create(parse_once, &first, "json.lease.first");
    bool entered_ok = a && jce_semaphore_wait_timeout(entered, 3000);
    JceThread *b = entered_ok ? jce_thread_create(parse_once, &second, "json.lease.second") : NULL;
    bool waiter_ok = b && jce_semaphore_wait_timeout(contender, 3000);
    jce_json_parser_release(&lease);
    int while_active = SDL_GetAtomicInt(&destroy_calls);
    jce_semaphore_signal(release_first);
    if (a) jce_thread_join(a);
    if (b) jce_thread_join(b);
    TEST_ASSERT_TRUE(acquired); TEST_ASSERT_NULL(lease);
    TEST_ASSERT_TRUE(entered_ok); TEST_ASSERT_TRUE(waiter_ok);
    TEST_ASSERT_TRUE(first.ok); TEST_ASSERT_TRUE(second.ok);
    TEST_ASSERT_EQUAL_INT(0, while_active);
    TEST_ASSERT_EQUAL_INT(1, SDL_GetAtomicInt(&create_calls));
    TEST_ASSERT_EQUAL_INT(1, SDL_GetAtomicInt(&destroy_calls));
    TEST_ASSERT_EQUAL_INT(0, SDL_GetAtomicInt(&overlap));
}
static void test_fallback_admission_failure_replaces_previous_parse_error(void)
{
    SDL_SetAtomicInt(&bad_host_document, 1);
    SDL_SetAtomicInt(&fail_create_number, 2);
    JceJson *root = jce_json_parse_file(JCE_JSON_TEST_PATH);
    bool refused = root == NULL; jce_json_free(root);
    TEST_ASSERT_TRUE(refused);
    TEST_ASSERT_EQUAL_INT(1, SDL_GetAtomicInt(&vendor_calls));
    TEST_ASSERT_EQUAL_INT(2, SDL_GetAtomicInt(&create_calls));
    TEST_ASSERT_EQUAL_size_t((size_t)-1, jce_json_last_error_offset());
    TEST_ASSERT_NOT_NULL(strstr(jce_json_last_error(), "mutex"));
    root = jce_json_parse_file(JCE_JSON_TEST_PATH);
    TEST_ASSERT_NOT_NULL(root); jce_json_free(root);
    TEST_ASSERT_EQUAL_STRING("", jce_json_last_error());
}
static void test_repeated_hosts_and_unleased_parse_across_sdl_restart(void)
{
    bool good_epochs = true;
    for (unsigned i = 0; i < 3; ++i) {
        JceJsonParserLease *lease = jce_json_parser_acquire();
        good_epochs = good_epochs && lease != NULL;
        JceJson *root = jce_json_parse(good, 0);
        good_epochs = good_epochs && root != NULL; jce_json_free(root);
        jce_json_parser_release(&lease);
        root = jce_json_parse(good, 0); /* Compatibility fallback still works. */
        good_epochs = good_epochs && root != NULL; jce_json_free(root);
    }
    bool sdl_ok = SDL_Init(0);
    SDL_Quit();
    JceJson *root = jce_json_parse(good, 0);
    good_epochs = good_epochs && root != NULL; jce_json_free(root);
    TEST_ASSERT_TRUE(good_epochs); TEST_ASSERT_TRUE(sdl_ok);
    TEST_ASSERT_EQUAL_INT(7, SDL_GetAtomicInt(&create_calls));
    TEST_ASSERT_EQUAL_INT(7, SDL_GetAtomicInt(&destroy_calls));
}
static int benchmark(bool leased)
{
    char medium[8192]; size_t used = 0;
    used += (size_t)snprintf(medium + used, sizeof medium - used, "{");
    for (unsigned i = 0; i < 128; ++i)
        used += (size_t)snprintf(medium + used, sizeof medium - used,
            "%s\"value%u\":%u", i ? "," : "", i, i);
    used += (size_t)snprintf(medium + used, sizeof medium - used, "}");
    const char *docs[] = {good, medium}; const unsigned counts[] = {100000, 4096};
    timing_only = true;
    for (unsigned d = 0; d < 2; ++d) {
        size_t length = strlen(docs[d]);
        timing_only = false;
        JceJsonParserLease *lease = leased ? jce_json_parser_acquire() : NULL;
        if (leased && !lease) return 10;
        timing_only = true;
        for (unsigned i = 0; i < 128; ++i) {
            JceJson *root = jce_json_parse(docs[d], length);
            if (!root) return 9;
            jce_json_free(root);
        }
        uint64_t start = SDL_GetPerformanceCounter();
        for (unsigned i = 0; i < counts[d]; ++i) {
            JceJson *root = jce_json_parse(docs[d], length);
            if (!root) return 9;
            jce_json_free(root);
        }
        uint64_t elapsed = SDL_GetPerformanceCounter() - start;
        timing_only = false;
        SDL_SetAtomicInt(&create_calls, 0); SDL_SetAtomicInt(&destroy_calls, 0);
        uint64_t ignored, allocs, bytes; jce_alloc_frame_delta(&ignored, &ignored);
        for (unsigned i = 0; i < 256; ++i) {
            JceJson *root = jce_json_parse(docs[d], length);
            if (!root) return 9;
            jce_json_free(root);
        }
        jce_alloc_frame_delta(&allocs, &bytes);
        printf("{\"bytes\":%zu,\"timed_parses\":%u,\"milliseconds\":%.9f,"
               "\"traffic_parses\":256,\"mutex_create\":%d,\"mutex_destroy\":%d,"
               "\"engine_heap_allocations\":%llu,\"engine_heap_requested_bytes\":%llu}\n",
               length, counts[d], 1000.0 * (double)elapsed / (double)SDL_GetPerformanceFrequency(),
               SDL_GetAtomicInt(&create_calls), SDL_GetAtomicInt(&destroy_calls),
               (unsigned long long)allocs, (unsigned long long)bytes);
        jce_json_parser_release(&lease);
        timing_only = true;
    }
    return 0;
}
int main(int argc, char **argv)
{
    if (argc == 2 && !strcmp(argv[1], "--benchmark")) return benchmark(false);
    if (argc == 2 && !strcmp(argv[1], "--benchmark-leased")) return benchmark(true);
    UNITY_BEGIN();
    RUN_TEST(test_all_parse_routes_preserve_ordinary_semantics);
    RUN_TEST(test_mutex_failure_refuses_then_next_epoch_recovers);
    RUN_TEST(test_failed_vendor_parse_unlocks_and_retires);
    RUN_TEST(test_waiting_borrower_shares_and_retires_one_mutex);
    RUN_TEST(test_bounded_native_threads_mix_valid_invalid_strict_and_file);
    RUN_TEST(test_another_threads_success_does_not_clear_local_error);
    RUN_TEST(test_retained_host_reuses_mutex_without_per_parse_heap);
    RUN_TEST(test_independent_hosts_release_only_their_retention);
    RUN_TEST(test_lease_allocation_and_mutex_failure_roll_back_then_recover);
    RUN_TEST(test_last_host_release_preserves_active_parser_and_waiter);
    RUN_TEST(test_fallback_admission_failure_replaces_previous_parse_error);
    RUN_TEST(test_repeated_hosts_and_unleased_parse_across_sdl_restart);
    return UNITY_END();
}
