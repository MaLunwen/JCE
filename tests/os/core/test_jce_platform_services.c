/* test_jce_platform_services.c
 *
 * Unit tests for the platform-services facade + LOCAL backend
 * (jce_platform_services).  Exercises the REAL file-backed local backend in a
 * temp directory; typed read ports add controlled boundary cases:
 *   - init / user id / backend identity
 *   - achievement define + unlock + is_unlocked, idempotent double-unlock,
 *     progress -> auto-unlock
 *   - persistence across a shutdown + re-init reload
 *   - stats set/get with default
 *   - leaderboard submit (best-per-user) + top-N ordering + tie-break
 *   - cloud-save write/read round-trips identical bytes; list reflects slots;
 *     delete removes the slot
 */

#include <jce/os/core/jce_platform_services.h>
#include <jce/os/core/jce_alloc.h>

#include <jce/os/core/jce_filesystem.h>

#include "unity.h"

#include <stdio.h>
#include <string.h>

/* Compile the complete real owner. Typed ports forward normal file IO and
 * forbid unbounded reads only in the controlled size/race cases below. */
static JceFsPresence text_test_probe(const char *path);
static bool text_test_write_new(const char *path, const void *data, uint64_t size);
static bool text_test_write_atomic(const char *path, const void *data, uint64_t size);
static void *text_test_malloc(size_t size);
static void text_test_free(void *bytes);
#define jce_fs_probe_read text_test_probe
#define jce_fs_host_write_new text_test_write_new
#define jce_fs_host_write_all_atomic text_test_write_atomic
#define jce_malloc text_test_malloc
#define jce_free text_test_free
static bool read_bounds_get_size(const char *path, uint64_t *out_size);
static void *read_bounds_read_all(const char *path, uint64_t *out_size);
static void *read_bounds_read_capped(const char *path, uint64_t max_bytes,
                                   uint64_t *out_read, uint64_t *out_total);
static void read_bounds_buffer_free(void *buffer);
#define jce_fs_host_get_size read_bounds_get_size
#define jce_fs_host_read_all read_bounds_read_all
#define jce_fs_host_read_capped read_bounds_read_capped
#define jce_fs_buffer_free read_bounds_buffer_free
#ifndef JCE_TEST_PLATFORM_SERVICES_OWNER
#define JCE_TEST_PLATFORM_SERVICES_OWNER "../../../engine/src/os/core/jce_platform_services.c"
#endif
#include JCE_TEST_PLATFORM_SERVICES_OWNER
#undef jce_fs_host_get_size
#undef jce_fs_host_read_all
#undef jce_fs_host_read_capped
#undef jce_fs_buffer_free
#undef jce_fs_probe_read
#undef jce_fs_host_write_new
#undef jce_fs_host_write_all_atomic
#undef jce_malloc
#undef jce_free


static struct {
    bool active, metadata_ok, read_ok;
    uint64_t metadata_size, opened_size, read_size, requested_limit;
    unsigned metadata_calls, unbounded_calls, capped_calls, frees;
} read_bounds_io;
static JcePlatformServices *read_bounds_active_service;
static const unsigned char read_bounds_payload[] = {0xDE,0xAD,0,0xBE,0xEF,0x42,0,0x99};

static bool read_bounds_get_size(const char *path, uint64_t *out_size)
{
    if (!read_bounds_io.active) return jce_fs_host_get_size(path, out_size);
    ++read_bounds_io.metadata_calls;
    if (!read_bounds_io.metadata_ok) return false;
    if (out_size) *out_size = read_bounds_io.metadata_size;
    return true;
}
static void *read_bounds_read_all(const char *path, uint64_t *out_size)
{
    if (!read_bounds_io.active) return jce_fs_host_read_all(path, out_size);
    /* Never allocate a fake multi-GB buffer or let the old owner over-copy.
     * Attempting this forbidden payload route is itself a counted violation. */
    ++read_bounds_io.unbounded_calls;
    if (out_size) *out_size = 0;
    return NULL;
}
static void *read_bounds_read_capped(const char *path, uint64_t max_bytes,
                                   uint64_t *out_read, uint64_t *out_total)
{
    unsigned char *buffer;
    if (!read_bounds_io.active)
        return jce_fs_host_read_capped(path, max_bytes, out_read, out_total);
    ++read_bounds_io.capped_calls;
    read_bounds_io.requested_limit = max_bytes;
    if (out_read) *out_read = 0;
    if (out_total) *out_total = 0;
    if (!read_bounds_io.read_ok) return NULL;
    TEST_ASSERT_TRUE(read_bounds_io.read_size <= sizeof read_bounds_payload);
    TEST_ASSERT_TRUE(read_bounds_io.read_size <= max_bytes);
    if (out_read) *out_read = read_bounds_io.read_size;
    if (out_total) *out_total = read_bounds_io.opened_size;
    /* Extra tiny initialized backing keeps old-copy negative controls defined;
     * the returned read count, not backing capacity, remains the IO contract. */
    buffer = jce_malloc(32);
    TEST_ASSERT_NOT_NULL(buffer);
    memset(buffer, 0xA5, 32);
    memcpy(buffer, read_bounds_payload, sizeof read_bounds_payload);
    buffer[read_bounds_io.read_size] = 0;
    return buffer;
}
static void read_bounds_buffer_free(void *buffer)
{
    if (read_bounds_io.active && buffer) ++read_bounds_io.frees;
    jce_fs_buffer_free(buffer);
}


static struct {
    bool force_presence, refuse_new, partial_new, refuse_atomic, refuse_alloc;
    JceFsPresence presence;
    unsigned probes, new_writes, atomic_writes, alloc_attempts, alloc_successes, frees;
} text_io;
static void *text_live[32];
static JceFsPresence text_test_probe(const char *path)
{
    ++text_io.probes;
    return text_io.force_presence ? text_io.presence : jce_fs_probe_read(path);
}
static bool text_test_write_new(const char *path, const void *data, uint64_t size)
{
    ++text_io.new_writes;
    if (text_io.partial_new) {
        (void)jce_fs_host_write_new(path,"PARTIAL",7);
        return false;
    }
    return !text_io.refuse_new && jce_fs_host_write_new(path,data,size);
}
static bool text_test_write_atomic(const char *path, const void *data, uint64_t size)
{
    ++text_io.atomic_writes;
    return !text_io.refuse_atomic && jce_fs_host_write_all_atomic(path,data,size);
}
static void *text_test_malloc(size_t size)
{
    ++text_io.alloc_attempts;
    if (text_io.refuse_alloc) return NULL;
    void *bytes=jce_malloc(size);
    if (bytes) {
        for (size_t i=0;i<32;++i) if (!text_live[i]) {
            text_live[i]=bytes;++text_io.alloc_successes;return bytes;
        }
        jce_free(bytes);return NULL;
    }
    return NULL;
}
static void text_test_free(void *bytes)
{
    if (bytes) {
        ++text_io.frees;
        for (size_t i=0;i<32;++i) if (text_live[i]==bytes) text_live[i]=NULL;
    }
    jce_free(bytes);
}
static void text_release_returned(void *bytes)
{
    /* API result is freed by the real public allocator, not the owner port. */
    for (size_t i=0;i<32;++i) if (text_live[i]==bytes) text_live[i]=NULL;
    jce_free(bytes);
}

static char g_root[1024];   /* temp data dir for the LOCAL backend */

void setUp(void)
{
    char base[768];
    memset(&read_bounds_io, 0, sizeof read_bounds_io);
    memset(&text_io, 0, sizeof text_io);
    base[0] = '\0';
    (void)jce_fs_host_get_current_dir(base, sizeof(base));
    snprintf(g_root, sizeof(g_root), "%s/_ut_platsvc", base);
    (void)jce_fs_host_remove_recursive(g_root);   /* clean slate each test */
}

void tearDown(void)
{
    if (read_bounds_active_service) {
        read_bounds_io.active = false;
        jce_platform_shutdown(read_bounds_active_service);
        read_bounds_active_service = NULL;
    }
    for (size_t i=0;i<32;++i) if (text_live[i]) {
        jce_free(text_live[i]);text_live[i]=NULL;
    }
    (void)jce_fs_host_remove_recursive(g_root);
}

/* ── Init / identity ─────────────────────────────────────────────────────── */

static void test_init_and_user_id(void)
{
    char id[128];
    JcePlatformServices *svc = jce_platform_init_local(g_root);
    TEST_ASSERT_NOT_NULL(svc);

    TEST_ASSERT_EQUAL_INT(JCE_PLATFORM_BACKEND_LOCAL, jce_platform_backend_kind(svc));
    TEST_ASSERT_EQUAL_STRING("local", jce_platform_backend_name(svc));

    id[0] = '\0';
    TEST_ASSERT_TRUE(jce_platform_user_id(svc, id, sizeof id));
    TEST_ASSERT_TRUE(id[0] != '\0');           /* a stable non-empty id */

    jce_platform_shutdown(svc);
}

/* ── Achievements ────────────────────────────────────────────────────────── */

static void test_achievement_unlock_and_idempotent(void)
{
    JcePlatformServices *svc = jce_platform_init_local(g_root);
    TEST_ASSERT_NOT_NULL(svc);

    TEST_ASSERT_TRUE(jce_platform_ach_define(svc, "first_blood", "First Blood", 1));
    TEST_ASSERT_FALSE(jce_platform_ach_is_unlocked(svc, "first_blood"));

    TEST_ASSERT_TRUE(jce_platform_ach_unlock(svc, "first_blood"));
    TEST_ASSERT_TRUE(jce_platform_ach_is_unlocked(svc, "first_blood"));

    /* Double-unlock is idempotent (still success, still unlocked). */
    TEST_ASSERT_TRUE(jce_platform_ach_unlock(svc, "first_blood"));
    TEST_ASSERT_TRUE(jce_platform_ach_is_unlocked(svc, "first_blood"));

    /* Unknown achievement reads as locked. */
    TEST_ASSERT_FALSE(jce_platform_ach_is_unlocked(svc, "does_not_exist"));

    jce_platform_shutdown(svc);
}

static void test_achievement_progress_autounlock(void)
{
    JcePlatformServices *svc = jce_platform_init_local(g_root);
    TEST_ASSERT_NOT_NULL(svc);

    TEST_ASSERT_TRUE(jce_platform_ach_define(svc, "marathon", "Run 10km", 10));
    TEST_ASSERT_TRUE(jce_platform_ach_set_progress(svc, "marathon", 4));
    TEST_ASSERT_EQUAL_INT(4, jce_platform_ach_progress(svc, "marathon"));
    TEST_ASSERT_FALSE(jce_platform_ach_is_unlocked(svc, "marathon"));

    /* Reaching the target auto-unlocks; over-shoot clamps to target. */
    TEST_ASSERT_TRUE(jce_platform_ach_set_progress(svc, "marathon", 999));
    TEST_ASSERT_EQUAL_INT(10, jce_platform_ach_progress(svc, "marathon"));
    TEST_ASSERT_TRUE(jce_platform_ach_is_unlocked(svc, "marathon"));

    jce_platform_shutdown(svc);
}

/* ── Persistence across reload ───────────────────────────────────────────── */

static void test_persistence_across_reload(void)
{
    char id_a[128], id_b[128];
    JcePlatformServices *svc = jce_platform_init_local(g_root);
    TEST_ASSERT_NOT_NULL(svc);

    TEST_ASSERT_TRUE(jce_platform_ach_define(svc, "boss_down", "Boss Down", 1));
    TEST_ASSERT_TRUE(jce_platform_ach_unlock(svc, "boss_down"));
    TEST_ASSERT_TRUE(jce_platform_stat_set(svc, "kills", 42));
    id_a[0] = '\0';
    TEST_ASSERT_TRUE(jce_platform_user_id(svc, id_a, sizeof id_a));

    /* Shutdown flushes to disk. */
    jce_platform_shutdown(svc);

    /* Re-init the SAME dir: state must reload. */
    svc = jce_platform_init_local(g_root);
    TEST_ASSERT_NOT_NULL(svc);
    TEST_ASSERT_TRUE(jce_platform_ach_is_unlocked(svc, "boss_down"));
    TEST_ASSERT_EQUAL_INT64(42, jce_platform_stat_get(svc, "kills", -1));
    TEST_ASSERT_EQUAL_INT64(-1, jce_platform_stat_get(svc, "missing", -1));

    id_b[0] = '\0';
    TEST_ASSERT_TRUE(jce_platform_user_id(svc, id_b, sizeof id_b));
    TEST_ASSERT_EQUAL_STRING(id_a, id_b);      /* stable user id */

    jce_platform_shutdown(svc);
}

/* ── Leaderboards ────────────────────────────────────────────────────────── */

static void test_leaderboard_top_n_ordering(void)
{
    int64_t scores[8];
    char    users[8][32];
    int     n;
    JcePlatformServices *svc = jce_platform_init_local(g_root);
    TEST_ASSERT_NOT_NULL(svc);

    TEST_ASSERT_TRUE(jce_platform_lb_submit(svc, "hi", "alice", 100));
    TEST_ASSERT_TRUE(jce_platform_lb_submit(svc, "hi", "bob",   300));
    TEST_ASSERT_TRUE(jce_platform_lb_submit(svc, "hi", "carol", 200));
    TEST_ASSERT_TRUE(jce_platform_lb_submit(svc, "hi", "dave",  250));

    /* Best-score-per-user: a lower resubmission must NOT replace the best. */
    TEST_ASSERT_TRUE(jce_platform_lb_submit(svc, "hi", "alice", 50));
    /* A higher resubmission DOES replace. */
    TEST_ASSERT_TRUE(jce_platform_lb_submit(svc, "hi", "alice", 275));

    n = jce_platform_lb_query_top(svc, "hi", 8, scores, &users[0][0], 32);
    TEST_ASSERT_EQUAL_INT(4, n);

    /* Expected order: bob 300, alice 275, dave 250, carol 200. */
    TEST_ASSERT_EQUAL_INT64(300, scores[0]); TEST_ASSERT_EQUAL_STRING("bob",   users[0]);
    TEST_ASSERT_EQUAL_INT64(275, scores[1]); TEST_ASSERT_EQUAL_STRING("alice", users[1]);
    TEST_ASSERT_EQUAL_INT64(250, scores[2]); TEST_ASSERT_EQUAL_STRING("dave",  users[2]);
    TEST_ASSERT_EQUAL_INT64(200, scores[3]); TEST_ASSERT_EQUAL_STRING("carol", users[3]);

    /* Top-N truncation. */
    n = jce_platform_lb_query_top(svc, "hi", 2, scores, &users[0][0], 32);
    TEST_ASSERT_EQUAL_INT(2, n);
    TEST_ASSERT_EQUAL_INT64(300, scores[0]);
    TEST_ASSERT_EQUAL_INT64(275, scores[1]);

    /* Missing board -> 0. */
    TEST_ASSERT_EQUAL_INT(0, jce_platform_lb_query_top(svc, "nope", 8, scores, NULL, 0));

    jce_platform_shutdown(svc);
}

static void test_leaderboard_tie_break_stable(void)
{
    int64_t scores[4];
    char    users[4][32];
    int     n;
    JcePlatformServices *svc = jce_platform_init_local(g_root);
    TEST_ASSERT_NOT_NULL(svc);

    /* Equal scores: earlier submission ranks first (stable). */
    TEST_ASSERT_TRUE(jce_platform_lb_submit(svc, "tie", "first",  500));
    TEST_ASSERT_TRUE(jce_platform_lb_submit(svc, "tie", "second", 500));
    TEST_ASSERT_TRUE(jce_platform_lb_submit(svc, "tie", "third",  500));

    n = jce_platform_lb_query_top(svc, "tie", 4, scores, &users[0][0], 32);
    TEST_ASSERT_EQUAL_INT(3, n);
    TEST_ASSERT_EQUAL_STRING("first",  users[0]);
    TEST_ASSERT_EQUAL_STRING("second", users[1]);
    TEST_ASSERT_EQUAL_STRING("third",  users[2]);

    jce_platform_shutdown(svc);
}

/* ── Cloud-save slots ────────────────────────────────────────────────────── */

static void test_cloud_save_roundtrip_and_list(void)
{
    /* Binary payload incl. embedded NUL to prove byte-exactness. */
    const unsigned char payload[] = { 0xDE, 0xAD, 0x00, 0xBE, 0xEF, 0x42, 0x00, 0x99 };
    unsigned char readback[64];
    uint32_t got = 0;
    char names[8][64];
    int  count, i;
    bool saw_a = false, saw_b = false;

    JcePlatformServices *svc = jce_platform_init_local(g_root);
    TEST_ASSERT_NOT_NULL(svc);

    TEST_ASSERT_FALSE(jce_platform_save_exists(svc, "slot_a"));

    TEST_ASSERT_TRUE(jce_platform_save_write(svc, "slot_a", payload, (uint32_t)sizeof payload));
    TEST_ASSERT_TRUE(jce_platform_save_exists(svc, "slot_a"));

    /* Size-only query. */
    got = 0;
    TEST_ASSERT_FALSE(jce_platform_save_read(svc, "slot_a", NULL, 0, &got));
    TEST_ASSERT_EQUAL_UINT32((uint32_t)sizeof payload, got);

    /* Full read returns identical bytes. */
    memset(readback, 0, sizeof readback);
    got = 0;
    TEST_ASSERT_TRUE(jce_platform_save_read(svc, "slot_a", readback, sizeof readback, &got));
    TEST_ASSERT_EQUAL_UINT32((uint32_t)sizeof payload, got);
    TEST_ASSERT_EQUAL_MEMORY(payload, readback, sizeof payload);

    /* A second slot, then list reflects both. */
    TEST_ASSERT_TRUE(jce_platform_save_write(svc, "slot_b", "hello", 5));
    count = jce_platform_save_list(svc, &names[0][0], 8, 64);
    TEST_ASSERT_EQUAL_INT(2, count);
    for (i = 0; i < count; ++i) {
        if (strcmp(names[i], "slot_a") == 0) saw_a = true;
        if (strcmp(names[i], "slot_b") == 0) saw_b = true;
    }
    TEST_ASSERT_TRUE(saw_a);
    TEST_ASSERT_TRUE(saw_b);

    /* Delete removes the slot. */
    TEST_ASSERT_TRUE(jce_platform_save_delete(svc, "slot_a"));
    TEST_ASSERT_FALSE(jce_platform_save_exists(svc, "slot_a"));
    TEST_ASSERT_EQUAL_INT(1, jce_platform_save_list(svc, NULL, 0, 0));

    /* Read of a missing slot fails and zeroes the size out. */
    got = 123;
    TEST_ASSERT_FALSE(jce_platform_save_read(svc, "slot_a", readback, sizeof readback, &got));
    TEST_ASSERT_EQUAL_UINT32(0, got);

    jce_platform_shutdown(svc);
}

static void test_cloud_save_persists_across_reload(void)
{
    unsigned char readback[32];
    uint32_t got = 0;
    JcePlatformServices *svc = jce_platform_init_local(g_root);
    TEST_ASSERT_NOT_NULL(svc);

    TEST_ASSERT_TRUE(jce_platform_save_write(svc, "campaign", "SAVEDATA", 8));
    TEST_ASSERT_TRUE(jce_platform_save_write(svc, "empty", readback, 0));
    jce_platform_shutdown(svc);

    svc = jce_platform_init_local(g_root);
    TEST_ASSERT_NOT_NULL(svc);
    TEST_ASSERT_TRUE(jce_platform_save_exists(svc, "campaign"));
    memset(readback, 0xCC, sizeof readback);
    TEST_ASSERT_FALSE(jce_platform_save_read(svc, "campaign", readback, 3, &got));
    TEST_ASSERT_EQUAL_UINT32(8, got);
    TEST_ASSERT_EACH_EQUAL_HEX8(0xCC, readback, sizeof readback);
    TEST_ASSERT_TRUE(jce_platform_save_exists(svc, "empty"));
    got = 99;
    TEST_ASSERT_FALSE(jce_platform_save_read(svc, "empty", NULL, 0, &got));
    TEST_ASSERT_EQUAL_UINT32(0, got);
    TEST_ASSERT_TRUE(jce_platform_save_read(svc, "empty", readback, 0, &got));
    TEST_ASSERT_EQUAL_UINT32(0, got);
    TEST_ASSERT_EACH_EQUAL_HEX8(0xCC, readback, sizeof readback);
    memset(readback, 0, sizeof readback);
    TEST_ASSERT_TRUE(jce_platform_save_read(svc, "campaign", readback, sizeof readback, &got));
    TEST_ASSERT_EQUAL_UINT32(8, got);
    TEST_ASSERT_EQUAL_MEMORY("SAVEDATA", readback, 8);

    jce_platform_shutdown(svc);
}

/* Controlled boundaries execute the same complete LOCAL owner with tiny
 * buffers; metadata values, not real files, represent oversized/racing IO. */
static JcePlatformServices *read_bounds_service(uint64_t metadata, uint64_t total,
                                              uint64_t actual)
{
    JcePlatformServices *svc = jce_platform_init_local(g_root);
    TEST_ASSERT_NOT_NULL(svc);
    read_bounds_active_service = svc;
    memset(&read_bounds_io, 0, sizeof read_bounds_io);
    read_bounds_io.active = read_bounds_io.metadata_ok = read_bounds_io.read_ok = true;
    read_bounds_io.metadata_size = metadata;
    read_bounds_io.opened_size = total;
    read_bounds_io.read_size = actual;
    return svc;
}
static void read_bounds_finish(JcePlatformServices *svc)
{
    read_bounds_active_service = NULL;
    jce_platform_shutdown(svc);
}
static void read_bounds_no_payload(void)
{
    TEST_ASSERT_EQUAL_UINT(1, read_bounds_io.metadata_calls);
    TEST_ASSERT_EQUAL_UINT(0, read_bounds_io.unbounded_calls);
    TEST_ASSERT_EQUAL_UINT(0, read_bounds_io.capped_calls);
    TEST_ASSERT_EQUAL_UINT(0, read_bounds_io.frees);
}
static void test_cloud_size_query_has_no_payload_read(void)
{
    uint32_t got = 99;
    JcePlatformServices *svc = read_bounds_service(8, 8, 8);
    TEST_ASSERT_FALSE(jce_platform_save_read(svc, "probe", NULL, 0, &got));
    TEST_ASSERT_EQUAL_UINT32(8, got);
    read_bounds_no_payload();
    read_bounds_finish(svc);
}
static void test_cloud_insufficient_capacity_has_no_payload_read(void)
{
    unsigned char output[8];
    uint32_t got = 99;
    JcePlatformServices *svc = read_bounds_service(8, 8, 8);
    memset(output, 0xCC, sizeof output);
    TEST_ASSERT_FALSE(jce_platform_save_read(svc, "probe", output, 3, &got));
    TEST_ASSERT_EQUAL_UINT32(8, got);
    TEST_ASSERT_EACH_EQUAL_HEX8(0xCC, output, sizeof output);
    read_bounds_no_payload();
    read_bounds_finish(svc);
}
static void test_cloud_uint32_overflow_has_no_payload_read(void)
{
    uint32_t got = 99;
    JcePlatformServices *svc = read_bounds_service(UINT64_C(0x100000008), 0, 0);
    TEST_ASSERT_FALSE(jce_platform_save_read(svc, "probe", NULL, 0, &got));
    TEST_ASSERT_EQUAL_UINT32(0, got);
    read_bounds_no_payload();
    read_bounds_finish(svc);
}
static void test_cloud_bounded_binary_read_preserves_guard(void)
{
    unsigned char output[16];
    uint32_t got = 99;
    JcePlatformServices *svc = read_bounds_service(8, 8, 8);
    memset(output, 0xCC, sizeof output);
    TEST_ASSERT_TRUE(jce_platform_save_read(svc, "probe", output, sizeof output, &got));
    TEST_ASSERT_EQUAL_UINT32(8, got);
    TEST_ASSERT_EQUAL_MEMORY(read_bounds_payload, output, 8);
    TEST_ASSERT_EACH_EQUAL_HEX8(0xCC, output + 8, 8);
    TEST_ASSERT_EQUAL_UINT(0, read_bounds_io.unbounded_calls);
    TEST_ASSERT_EQUAL_UINT(1, read_bounds_io.capped_calls);
    TEST_ASSERT_EQUAL_UINT64(8, read_bounds_io.requested_limit);
    TEST_ASSERT_EQUAL_UINT(1, read_bounds_io.frees);
    read_bounds_finish(svc);
}
static void test_cloud_short_read_does_not_modify_output(void)
{
    unsigned char output[16];
    uint32_t got = 99;
    JcePlatformServices *svc = read_bounds_service(8, 8, 3);
    memset(output, 0xCC, sizeof output);
    TEST_ASSERT_FALSE(jce_platform_save_read(svc, "probe", output, sizeof output, &got));
    TEST_ASSERT_EQUAL_UINT32(8, got);
    TEST_ASSERT_EACH_EQUAL_HEX8(0xCC, output, sizeof output);
    TEST_ASSERT_EQUAL_UINT(1, read_bounds_io.frees);
    TEST_ASSERT_EQUAL_UINT(0, read_bounds_io.unbounded_calls);
    read_bounds_finish(svc);
}
static void test_cloud_growth_retains_the_metadata_allocation_bound(void)
{
    unsigned char output[16];
    uint32_t got = 99;
    JcePlatformServices *svc = read_bounds_service(8, 16, 8);
    memset(output, 0xCC, sizeof output);
    TEST_ASSERT_FALSE(jce_platform_save_read(svc, "probe", output, sizeof output, &got));
    TEST_ASSERT_EQUAL_UINT32(16, got);
    TEST_ASSERT_EACH_EQUAL_HEX8(0xCC, output, sizeof output);
    TEST_ASSERT_EQUAL_UINT64(8, read_bounds_io.requested_limit);
    TEST_ASSERT_EQUAL_UINT(1, read_bounds_io.frees);
    TEST_ASSERT_EQUAL_UINT(0, read_bounds_io.unbounded_calls);
    read_bounds_finish(svc);
}
static void test_cloud_growth_above_uint32_never_wraps(void)
{
    unsigned char output[16];
    uint32_t got = 99;
    JcePlatformServices *svc = read_bounds_service(8, UINT64_C(0x100000008), 8);
    memset(output, 0xCC, sizeof output);
    TEST_ASSERT_FALSE(jce_platform_save_read(svc, "probe", output, sizeof output, &got));
    TEST_ASSERT_EQUAL_UINT32(0, got);
    TEST_ASSERT_EACH_EQUAL_HEX8(0xCC, output, sizeof output);
    TEST_ASSERT_EQUAL_UINT64(8, read_bounds_io.requested_limit);
    TEST_ASSERT_EQUAL_UINT(1, read_bounds_io.frees);
    TEST_ASSERT_EQUAL_UINT(0, read_bounds_io.unbounded_calls);
    read_bounds_finish(svc);
}
static void test_cloud_shrink_uses_the_complete_opened_file(void)
{
    unsigned char output[16];
    uint32_t got = 99;
    JcePlatformServices *svc = read_bounds_service(8, 3, 3);
    memset(output, 0xCC, sizeof output);
    TEST_ASSERT_TRUE(jce_platform_save_read(svc, "probe", output, sizeof output, &got));
    TEST_ASSERT_EQUAL_UINT32(3, got);
    TEST_ASSERT_EQUAL_MEMORY(read_bounds_payload, output, 3);
    TEST_ASSERT_EACH_EQUAL_HEX8(0xCC, output + 3, 13);
    TEST_ASSERT_EQUAL_UINT(1, read_bounds_io.frees);
    read_bounds_finish(svc);
}
static void test_cloud_failed_metadata_or_read_never_copies(void)
{
    unsigned char output[16];
    uint32_t got = 99;
    JcePlatformServices *svc = read_bounds_service(8, 8, 8);
    memset(output, 0xCC, sizeof output);
    read_bounds_io.metadata_ok = false;
    TEST_ASSERT_FALSE(jce_platform_save_read(svc, "probe", output, sizeof output, &got));
    TEST_ASSERT_EQUAL_UINT32(0, got);
    read_bounds_no_payload();
    read_bounds_io.metadata_ok = true;
    read_bounds_io.read_ok = false;
    TEST_ASSERT_FALSE(jce_platform_save_read(svc, "probe", output, sizeof output, &got));
    TEST_ASSERT_EACH_EQUAL_HEX8(0xCC, output, sizeof output);
    TEST_ASSERT_EQUAL_UINT(1, read_bounds_io.capped_calls);
    TEST_ASSERT_EQUAL_UINT(0, read_bounds_io.frees);
    read_bounds_finish(svc);
}
static void test_cloud_zero_byte_slot_keeps_size_query_contract(void)
{
    unsigned char guard = 0xCC;
    uint32_t got = 99;
    JcePlatformServices *svc = read_bounds_service(0, 0, 0);
    TEST_ASSERT_FALSE(jce_platform_save_read(svc, "probe", NULL, 0, &got));
    TEST_ASSERT_EQUAL_UINT32(0, got);
    read_bounds_no_payload();
    TEST_ASSERT_TRUE(jce_platform_save_read(svc, "probe", &guard, 0, &got));
    TEST_ASSERT_EQUAL_HEX8(0xCC, guard);
    TEST_ASSERT_EQUAL_UINT(1, read_bounds_io.capped_calls);
    TEST_ASSERT_EQUAL_UINT64(0, read_bounds_io.requested_limit);
    TEST_ASSERT_EQUAL_UINT(1, read_bounds_io.frees);
    read_bounds_finish(svc);
}
static void test_cloud_invalid_slot_has_no_io(void)
{
    uint32_t got = 99;
    JcePlatformServices *svc = read_bounds_service(8, 8, 8);
    TEST_ASSERT_FALSE(jce_platform_save_read(svc, "", NULL, 0, &got));
    TEST_ASSERT_EQUAL_UINT32(0, got);
    TEST_ASSERT_EQUAL_UINT(0, read_bounds_io.metadata_calls);
    TEST_ASSERT_EQUAL_UINT(0, read_bounds_io.unbounded_calls);
    TEST_ASSERT_EQUAL_UINT(0, read_bounds_io.capped_calls);
    read_bounds_finish(svc);
}

/* ── NULL-safety ─────────────────────────────────────────────────────────── */

static void test_null_safety(void)
{
    jce_platform_shutdown(NULL);                                  /* no crash */
    TEST_ASSERT_FALSE(jce_platform_flush(NULL));
    TEST_ASSERT_FALSE(jce_platform_stats_available(NULL));
    TEST_ASSERT_FALSE(jce_platform_ach_unlock(NULL, "x"));
    TEST_ASSERT_FALSE(jce_platform_ach_is_unlocked(NULL, "x"));
    TEST_ASSERT_EQUAL_INT64(7, jce_platform_stat_get(NULL, "x", 7));
    TEST_ASSERT_EQUAL_INT(0, jce_platform_lb_query_top(NULL, "b", 4, NULL, NULL, 0));
    TEST_ASSERT_FALSE(jce_platform_save_exists(NULL, "x"));
    TEST_ASSERT_EQUAL_INT(0, jce_platform_save_list(NULL, NULL, 0, 0));
}

static int capability_calls;
static void *capability_create(const char *config)
{
    (void)config;
    return &capability_calls;
}
static bool capability_set(void *self, const char *id, int64_t value)
{
    (void)self; (void)id; (void)value;
    ++capability_calls;
    return false;
}
static int64_t capability_get(void *self, const char *id, int64_t fallback)
{
    (void)self; (void)id;
    ++capability_calls;
    return fallback;
}
static bool capability_flush(void *self)
{
    (void)self;
    ++capability_calls;
    return false;
}
static void test_stats_capability_is_pure_and_not_io_success(void)
{
    JcePlatformBackend backend = {0};
    backend.kind = JCE_PLATFORM_BACKEND_CUSTOM;
    backend.name = "capability-probe";
    backend.create = capability_create;
    capability_calls = 0;
    JcePlatformServices *svc = jce_platform_init_backend(&backend, "");
    TEST_ASSERT_NOT_NULL(svc);
    TEST_ASSERT_FALSE(jce_platform_stats_available(svc));
    TEST_ASSERT_EQUAL_INT(0, capability_calls);
    jce_platform_shutdown(svc);
    backend.stat_set = capability_set;
    backend.stat_get = capability_get;
    backend.flush = capability_flush;
    svc = jce_platform_init_backend(&backend, "");
    TEST_ASSERT_NOT_NULL(svc);
    TEST_ASSERT_TRUE(jce_platform_stats_available(svc));
    TEST_ASSERT_EQUAL_INT(0, capability_calls);
    TEST_ASSERT_FALSE(jce_platform_stat_set(svc, "x", 1));
    TEST_ASSERT_FALSE(jce_platform_flush(svc));
    TEST_ASSERT_EQUAL_INT64(17, jce_platform_stat_get(svc, "x", 17));
    TEST_ASSERT_EQUAL_INT(3, capability_calls);
    jce_platform_shutdown(svc);
}


static unsigned blob_invalid_callbacks;
static bool counted_safe_blob_write(void *self,const char *slot,const void *data,uint32_t size)
{
    (void)self;(void)slot;++blob_invalid_callbacks;
    return !size || data!=NULL; /* Missing facade guard fails a count, not OOB. */
}
static void test_blob_null_positive_size_never_reaches_backend(void)
{
    JcePlatformBackend backend={0};backend.kind=JCE_PLATFORM_BACKEND_CUSTOM;
    backend.name="counted-safe-blob";backend.create=capability_create;
    backend.save_write=counted_safe_blob_write;
    read_bounds_active_service=jce_platform_init_backend(&backend,"");
    TEST_ASSERT_NOT_NULL(read_bounds_active_service);blob_invalid_callbacks=0;
    TEST_ASSERT_FALSE(jce_platform_save_write(read_bounds_active_service,"slot",NULL,1));
    TEST_ASSERT_EQUAL_UINT(0,blob_invalid_callbacks);
    TEST_ASSERT_TRUE(jce_platform_save_write(read_bounds_active_service,"slot",NULL,0));
    TEST_ASSERT_EQUAL_UINT(1,blob_invalid_callbacks);
    TEST_ASSERT_TRUE(jce_platform_save_write(read_bounds_active_service,"slot","x",1));
    TEST_ASSERT_EQUAL_UINT(2,blob_invalid_callbacks);
    jce_platform_shutdown(read_bounds_active_service);read_bounds_active_service=NULL;
    read_bounds_active_service=jce_platform_init_local_saves(g_root);
    TEST_ASSERT_NOT_NULL(read_bounds_active_service);
    TEST_ASSERT_FALSE(k_saves_backend.save_write(read_bounds_active_service->self,"direct",NULL,1));
    TEST_ASSERT_EQUAL_UINT(0,text_io.atomic_writes);
}

static JcePlatformServices *text_open(void)
{
    read_bounds_active_service=jce_platform_init_local_saves(g_root);
    TEST_ASSERT_NOT_NULL(read_bounds_active_service);
    return read_bounds_active_service;
}
static void text_path(char *out,size_t capacity,const char *slot)
{
    snprintf(out,capacity,"%s/cloudsaves/text-%s.bin",g_root,slot);
}
static void test_text_compact_store_never_touches_services_json(void)
{
    TEST_ASSERT_TRUE(jce_fs_host_create_directory(g_root));
    char path[1200];snprintf(path,sizeof(path),"%s/services.json",g_root);
    static const char corrupt[]="unrelated corrupt metadata\0retained";
    TEST_ASSERT_TRUE(jce_fs_host_write_all(path,corrupt,sizeof(corrupt)));
    JcePlatformServices *svc=text_open();
    TEST_ASSERT_TRUE(sizeof(PsvcSaveLocal)<2048u);
    TEST_ASSERT_TRUE(sizeof(PsvcSaveLocal)*100u<sizeof(PsvcLocal));
    TEST_ASSERT_FALSE(jce_platform_stats_available(svc));
    TEST_ASSERT_EQUAL_STRING("local-saves",jce_platform_backend_name(svc));
    TEST_ASSERT_EQUAL_INT(JCE_PLATFORM_TEXT_OK,jce_platform_save_text_write(
        svc,"session",7,"{}",2,JCE_PLATFORM_TEXT_CREATE_NEW));
    TEST_ASSERT_TRUE(jce_platform_flush(svc));
    jce_platform_shutdown(svc);read_bounds_active_service=NULL;
    uint64_t size=0;void *bytes=jce_fs_host_read_all(path,&size);
    TEST_ASSERT_NOT_NULL(bytes);TEST_ASSERT_EQUAL_UINT64(sizeof(corrupt),size);
    TEST_ASSERT_EQUAL_MEMORY(corrupt,bytes,sizeof(corrupt));jce_fs_buffer_free(bytes);
    TEST_ASSERT_NULL(jce_platform_init_local_saves("relative-store"));
    TEST_ASSERT_NULL(jce_platform_init_local_saves(NULL));
}
static void test_text_roundtrip_and_explicit_create_replace(void)
{
    JcePlatformServices *svc=text_open();char *text=(char *)1;size_t size=99;
    TEST_ASSERT_EQUAL_INT(JCE_PLATFORM_TEXT_NOT_FOUND,
        jce_platform_save_text_read(svc,"session",7,&text,&size));
    TEST_ASSERT_NULL(text);TEST_ASSERT_EQUAL_UINT(0,size);
    const char value[]="{\"route\":\"\xe6\xb9\x96\xe8\xb0\xb7\",\"note\":\"a\\n\\\"b\"}";
    TEST_ASSERT_EQUAL_INT(JCE_PLATFORM_TEXT_OK,jce_platform_save_text_write(
        svc,"session",7,value,sizeof(value)-1,JCE_PLATFORM_TEXT_CREATE_NEW));
    TEST_ASSERT_EQUAL_INT(JCE_PLATFORM_TEXT_EXISTS,jce_platform_save_text_write(
        svc,"session",7,"changed",7,JCE_PLATFORM_TEXT_CREATE_NEW));
    TEST_ASSERT_EQUAL_INT(JCE_PLATFORM_TEXT_OK,
        jce_platform_save_text_read(svc,"session",7,&text,&size));
    TEST_ASSERT_EQUAL_UINT(sizeof(value)-1,size);TEST_ASSERT_EQUAL_MEMORY(value,text,sizeof(value));
    text_release_returned(text);
    TEST_ASSERT_EQUAL_INT(JCE_PLATFORM_TEXT_OK,jce_platform_save_text_write(
        svc,"session",7,NULL,0,JCE_PLATFORM_TEXT_REPLACE));
    TEST_ASSERT_EQUAL_INT(JCE_PLATFORM_TEXT_OK,
        jce_platform_save_text_read(svc,"session",7,&text,&size));
    TEST_ASSERT_EQUAL_STRING("",text);TEST_ASSERT_EQUAL_UINT(0,size);text_release_returned(text);
    TEST_ASSERT_EQUAL_INT(JCE_PLATFORM_TEXT_OK,jce_platform_save_text_write(
        svc,"upsert",6,"new",3,JCE_PLATFORM_TEXT_REPLACE));
    TEST_ASSERT_EQUAL_UINT(1,text_io.new_writes);TEST_ASSERT_EQUAL_UINT(2,text_io.atomic_writes);
}
static void test_text_keys_reject_aliases_without_file_io(void)
{
    JcePlatformServices *svc=text_open();
    const char *bad[]={"","Session","../x","a/b","a\\b","a.b"," a","a:","a?","\xc3\xa9"};
    for(size_t i=0;i<sizeof(bad)/sizeof(bad[0]);++i) {
        char *text=(char *)1;size_t size=9;
        TEST_ASSERT_EQUAL_INT(JCE_PLATFORM_TEXT_INVALID_ARGUMENT,jce_platform_save_text_write(
            svc,bad[i],strlen(bad[i]),"x",1,JCE_PLATFORM_TEXT_REPLACE));
        TEST_ASSERT_EQUAL_INT(JCE_PLATFORM_TEXT_INVALID_ARGUMENT,
            jce_platform_save_text_read(svc,bad[i],strlen(bad[i]),&text,&size));
        TEST_ASSERT_NULL(text);TEST_ASSERT_EQUAL_UINT(0,size);
    }
    const char nul_key[]={'a',0,'b'};char large[65];memset(large,'a',sizeof(large));
    TEST_ASSERT_EQUAL_INT(JCE_PLATFORM_TEXT_INVALID_ARGUMENT,jce_platform_save_text_write(
        svc,nul_key,sizeof(nul_key),"x",1,JCE_PLATFORM_TEXT_REPLACE));
    TEST_ASSERT_EQUAL_INT(JCE_PLATFORM_TEXT_INVALID_ARGUMENT,jce_platform_save_text_write(
        svc,large,sizeof(large),"x",1,JCE_PLATFORM_TEXT_REPLACE));
    TEST_ASSERT_EQUAL_UINT(0,text_io.probes);TEST_ASSERT_EQUAL_UINT(0,text_io.atomic_writes);
    TEST_ASSERT_EQUAL_UINT(0,text_io.new_writes);
    TEST_ASSERT_EQUAL_INT(JCE_PLATFORM_TEXT_OK,jce_platform_save_text_write(
        svc,"con",3,"safe",4,JCE_PLATFORM_TEXT_CREATE_NEW));
    char path[1200];text_path(path,sizeof(path),"con");TEST_ASSERT_TRUE(jce_fs_host_exists_file(path));
    TEST_ASSERT_EQUAL_INT(JCE_PLATFORM_TEXT_OK,jce_platform_save_text_write(
        svc,large,64,"64",2,JCE_PLATFORM_TEXT_CREATE_NEW));
}
static void test_text_utf8_nul_and_size_are_admitted_before_write(void)
{
    JcePlatformServices *svc=text_open();
    const char *invalid[]={"\xc0\xaf","\xed\xa0\x80","\xf4\x90\x80\x80","\xe2\x82","\x80","\xf5\x80\x80\x80"};
    for(size_t i=0;i<sizeof(invalid)/sizeof(invalid[0]);++i)
        TEST_ASSERT_EQUAL_INT(JCE_PLATFORM_TEXT_INVALID_TEXT,jce_platform_save_text_write(
            svc,"session",7,invalid[i],strlen(invalid[i]),JCE_PLATFORM_TEXT_REPLACE));
    const char nul[]={ 'a',0,'b' };
    TEST_ASSERT_EQUAL_INT(JCE_PLATFORM_TEXT_INVALID_TEXT,jce_platform_save_text_write(
        svc,"session",7,nul,sizeof(nul),JCE_PLATFORM_TEXT_REPLACE));
    char *oversized=jce_malloc(JCE_PLATFORM_TEXT_MAX_BYTES+1u);
    TEST_ASSERT_NOT_NULL(oversized);memset(oversized,'x',JCE_PLATFORM_TEXT_MAX_BYTES+1u);
    TEST_ASSERT_EQUAL_INT(JCE_PLATFORM_TEXT_TOO_LARGE,jce_platform_save_text_write(
        svc,"session",7,oversized,JCE_PLATFORM_TEXT_MAX_BYTES+1u,JCE_PLATFORM_TEXT_REPLACE));
    jce_free(oversized);
    TEST_ASSERT_EQUAL_UINT(0,text_io.atomic_writes);TEST_ASSERT_EQUAL_UINT(0,text_io.probes);
    char path[1200];text_path(path,sizeof(path),"session");
    TEST_ASSERT_TRUE(jce_fs_host_write_all(path,nul,sizeof(nul)));
    unsigned allocs=text_io.alloc_successes,frees=text_io.frees;char *text=(char *)1;size_t size=9;
    TEST_ASSERT_EQUAL_INT(JCE_PLATFORM_TEXT_INVALID_TEXT,
        jce_platform_save_text_read(svc,"session",7,&text,&size));
    TEST_ASSERT_NULL(text);TEST_ASSERT_EQUAL_UINT(0,size);
    TEST_ASSERT_EQUAL_UINT(1,text_io.alloc_successes-allocs);TEST_ASSERT_EQUAL_UINT(1,text_io.frees-frees);
}
static void test_text_unknown_read_and_partial_create_never_become_fresh_or_exists(void)
{
    JcePlatformServices *svc=text_open();char *text=(char *)1;size_t size=9;
    text_io.force_presence=true;text_io.presence=JCE_FS_PRESENCE_UNKNOWN;
    TEST_ASSERT_EQUAL_INT(JCE_PLATFORM_TEXT_IO_ERROR,
        jce_platform_save_text_read(svc,"session",7,&text,&size));
    TEST_ASSERT_NULL(text);TEST_ASSERT_EQUAL_UINT(0,size);
    TEST_ASSERT_EQUAL_INT(JCE_PLATFORM_TEXT_IO_ERROR,jce_platform_save_text_write(
        svc,"session",7,"new",3,JCE_PLATFORM_TEXT_CREATE_NEW));
    TEST_ASSERT_EQUAL_UINT(0,text_io.new_writes);
    text_io.force_presence=false;text_io.partial_new=true;
    TEST_ASSERT_EQUAL_INT(JCE_PLATFORM_TEXT_IO_ERROR,jce_platform_save_text_write(
        svc,"session",7,"new",3,JCE_PLATFORM_TEXT_CREATE_NEW));
    TEST_ASSERT_EQUAL_UINT(1,text_io.new_writes);TEST_ASSERT_EQUAL_UINT(0,text_io.atomic_writes);
    char path[1200];text_path(path,sizeof(path),"session");uint64_t bytes=0;
    void *data=jce_fs_host_read_all(path,&bytes);TEST_ASSERT_NOT_NULL(data);
    TEST_ASSERT_EQUAL_UINT(7,bytes);TEST_ASSERT_EQUAL_MEMORY("PARTIAL",data,7);jce_fs_buffer_free(data);
}
static void test_text_known_alloc_refusal_and_ambiguous_backend_failure(void)
{
    JcePlatformServices *svc=text_open();
    TEST_ASSERT_EQUAL_INT(JCE_PLATFORM_TEXT_OK,jce_platform_save_text_write(
        svc,"session",7,"old",3,JCE_PLATFORM_TEXT_CREATE_NEW));
    char *text=(char *)1;size_t size=9;
    text_io.refuse_alloc=true;
    TEST_ASSERT_EQUAL_INT(JCE_PLATFORM_TEXT_NO_MEMORY,
        jce_platform_save_text_read(svc,"session",7,&text,&size));
    TEST_ASSERT_NULL(text);TEST_ASSERT_EQUAL_UINT(0,size);text_io.refuse_alloc=false;
    read_bounds_io.active=true;read_bounds_io.metadata_ok=true;
    read_bounds_io.metadata_size=3;read_bounds_io.read_ok=false;
    TEST_ASSERT_EQUAL_INT(JCE_PLATFORM_TEXT_IO_ERROR,
        jce_platform_save_text_read(svc,"session",7,&text,&size));
    TEST_ASSERT_NULL(text);TEST_ASSERT_EQUAL_UINT(0,size);
    read_bounds_io.active=false;text_io.refuse_atomic=true;
    TEST_ASSERT_EQUAL_INT(JCE_PLATFORM_TEXT_IO_ERROR,jce_platform_save_text_write(
        svc,"session",7,"new",3,JCE_PLATFORM_TEXT_REPLACE));
    text_io.refuse_atomic=false;
    TEST_ASSERT_EQUAL_INT(JCE_PLATFORM_TEXT_OK,
        jce_platform_save_text_read(svc,"session",7,&text,&size));
    TEST_ASSERT_EQUAL_STRING("old",text);text_release_returned(text);
}
static void test_text_size_caps_read_before_allocation_and_accepts_boundary(void)
{
    JcePlatformServices *svc=text_open();
    text_io.force_presence=true;text_io.presence=JCE_FS_PRESENCE_PRESENT;
    read_bounds_io.active=true;read_bounds_io.metadata_ok=true;
    read_bounds_io.metadata_size=JCE_PLATFORM_TEXT_MAX_BYTES+1u;
    unsigned allocs=text_io.alloc_attempts;char *text=(char *)1;size_t size=9;
    TEST_ASSERT_EQUAL_INT(JCE_PLATFORM_TEXT_TOO_LARGE,
        jce_platform_save_text_read(svc,"session",7,&text,&size));
    TEST_ASSERT_EQUAL_UINT(allocs,text_io.alloc_attempts);TEST_ASSERT_NULL(text);
    TEST_ASSERT_EQUAL_UINT(0,read_bounds_io.capped_calls);
    read_bounds_io.active=false;text_io.force_presence=false;
    char *large=jce_malloc(JCE_PLATFORM_TEXT_MAX_BYTES);TEST_ASSERT_NOT_NULL(large);
    memset(large,'x',JCE_PLATFORM_TEXT_MAX_BYTES);
    TEST_ASSERT_EQUAL_INT(JCE_PLATFORM_TEXT_OK,jce_platform_save_text_write(
        svc,"boundary",8,large,JCE_PLATFORM_TEXT_MAX_BYTES,JCE_PLATFORM_TEXT_CREATE_NEW));
    TEST_ASSERT_EQUAL_INT(JCE_PLATFORM_TEXT_OK,
        jce_platform_save_text_read(svc,"boundary",8,&text,&size));
    TEST_ASSERT_EQUAL_UINT(JCE_PLATFORM_TEXT_MAX_BYTES,size);
    TEST_ASSERT_EQUAL_MEMORY(large,text,size);TEST_ASSERT_EQUAL_CHAR(0,text[size]);
    jce_free(large);text_release_returned(text);
}
static void test_text_legacy_and_forged_local_have_no_private_capability(void)
{
    read_bounds_active_service=jce_platform_init_local(g_root);
    TEST_ASSERT_NOT_NULL(read_bounds_active_service);char *text=(char *)1;size_t size=9;
    TEST_ASSERT_EQUAL_INT(JCE_PLATFORM_TEXT_UNAVAILABLE,
        jce_platform_save_text_read(read_bounds_active_service,"session",7,&text,&size));
    TEST_ASSERT_NULL(text);TEST_ASSERT_EQUAL_UINT(0,size);
    jce_platform_shutdown(read_bounds_active_service);read_bounds_active_service=NULL;
    text_io.atomic_writes=0;
    JcePlatformBackend fake=k_saves_backend;fake.kind=JCE_PLATFORM_BACKEND_LOCAL;
    read_bounds_active_service=jce_platform_init_backend(&fake,g_root);
    TEST_ASSERT_NOT_NULL(read_bounds_active_service);
    TEST_ASSERT_EQUAL_INT(JCE_PLATFORM_TEXT_UNAVAILABLE,jce_platform_save_text_write(
        read_bounds_active_service,"session",7,"x",1,JCE_PLATFORM_TEXT_REPLACE));
    TEST_ASSERT_EQUAL_UINT(0,text_io.atomic_writes);
}


/* Bounded native two-process controls use only this explicit fixture directory;
 * this does not certify HostStore identity, writer exclusion or App/VM saves. */
static int text_process_mode(const char *mode,const char *directory)
{
    static const char payload[]="{\"route\":\"\xe6\xb9\x96\xe8\xb0\xb7\",\"crop\":3,\"note\":\"a\\n\\\"b\"}";
    JcePlatformServices *svc=jce_platform_init_local_saves(directory);
    if(!svc)return 2;
    int result=1;
    if(strcmp(mode,"--text-write")==0) {
        result=jce_platform_save_text_write(svc,"session",7,payload,sizeof(payload)-1,
            JCE_PLATFORM_TEXT_REPLACE)==JCE_PLATFORM_TEXT_OK?0:3;
    } else if(strcmp(mode,"--text-read")==0) {
        char *text=NULL;size_t size=0;
        JcePlatformTextStatus status=jce_platform_save_text_read(svc,"session",7,&text,&size);
        result=status==JCE_PLATFORM_TEXT_OK && size==sizeof(payload)-1 &&
            memcmp(text,payload,size)==0 && text[size]==0?0:4;
        text_release_returned(text);
    }
    jce_platform_shutdown(svc);return result;
}

int main(int argc,char **argv)
{
    if(argc==3)return text_process_mode(argv[1],argv[2]);
    UNITY_BEGIN();
    RUN_TEST(test_blob_null_positive_size_never_reaches_backend);
    RUN_TEST(test_text_compact_store_never_touches_services_json);
    RUN_TEST(test_text_roundtrip_and_explicit_create_replace);
    RUN_TEST(test_text_keys_reject_aliases_without_file_io);
    RUN_TEST(test_text_utf8_nul_and_size_are_admitted_before_write);
    RUN_TEST(test_text_unknown_read_and_partial_create_never_become_fresh_or_exists);
    RUN_TEST(test_text_known_alloc_refusal_and_ambiguous_backend_failure);
    RUN_TEST(test_text_size_caps_read_before_allocation_and_accepts_boundary);
    RUN_TEST(test_text_legacy_and_forged_local_have_no_private_capability);

    RUN_TEST(test_init_and_user_id);
    RUN_TEST(test_achievement_unlock_and_idempotent);
    RUN_TEST(test_achievement_progress_autounlock);
    RUN_TEST(test_persistence_across_reload);
    RUN_TEST(test_leaderboard_top_n_ordering);
    RUN_TEST(test_leaderboard_tie_break_stable);
    RUN_TEST(test_cloud_save_roundtrip_and_list);
    RUN_TEST(test_cloud_save_persists_across_reload);
    RUN_TEST(test_cloud_size_query_has_no_payload_read);
    RUN_TEST(test_cloud_insufficient_capacity_has_no_payload_read);
    RUN_TEST(test_cloud_uint32_overflow_has_no_payload_read);
    RUN_TEST(test_cloud_bounded_binary_read_preserves_guard);
    RUN_TEST(test_cloud_short_read_does_not_modify_output);
    RUN_TEST(test_cloud_growth_retains_the_metadata_allocation_bound);
    RUN_TEST(test_cloud_growth_above_uint32_never_wraps);
    RUN_TEST(test_cloud_shrink_uses_the_complete_opened_file);
    RUN_TEST(test_cloud_failed_metadata_or_read_never_copies);
    RUN_TEST(test_cloud_zero_byte_slot_keeps_size_query_contract);
    RUN_TEST(test_cloud_invalid_slot_has_no_io);
    RUN_TEST(test_null_safety);
    RUN_TEST(test_stats_capability_is_pure_and_not_io_success);
    return UNITY_END();
}
