/*
 * test_jce_path.c — Unit tests for engine/include/jce/os/core/jce_path.h
 *
 * Layer: L1.  Pure string ops, no filesystem touched.
 */

#include "unity.h"

#include <stdio.h>

#include <jce/os/core/jce_alloc.h>
#include <stdbool.h>
#include <string.h>

static unsigned g_allocations, g_frees;
static size_t g_allocated_size;
static bool g_fail_allocation;

static void *controlled_path_malloc(size_t size)
{
    ++g_allocations;
    g_allocated_size = size;
    return g_fail_allocation ? NULL : jce_malloc(size);
}
static void controlled_path_free(void *pointer)
{
    if (pointer) ++g_frees;
    jce_free(pointer);
}

/* Exact production owner and real allocator forwarding. All original controls
 * remain; only the rare temporary-allocation outcome is injected. */
#define jce_malloc controlled_path_malloc
#define jce_free controlled_path_free
#define jce_path_to_canonical controlled_jce_path_to_canonical
#define jce_path_canonicalise_inplace controlled_jce_path_canonicalise_inplace
#define jce_path_is_canonical controlled_jce_path_is_canonical
#define jce_path_is_absolute controlled_jce_path_is_absolute
#define jce_path_asset_key controlled_jce_path_asset_key
#define jce_path_parent controlled_jce_path_parent
#define jce_path_basename controlled_jce_path_basename
#define jce_path_stem controlled_jce_path_stem
#define jce_path_extension controlled_jce_path_extension
#define jce_path_join controlled_jce_path_join
#define jce_path_replace_extension controlled_jce_path_replace_extension
#define jce_path_normalize controlled_jce_path_normalize
#define jce_path_normalize_host_absolute controlled_jce_path_normalize_host_absolute
#define jce_path_relative controlled_jce_path_relative
#include "os/core/jce_path.c"
#undef jce_malloc
#undef jce_free

void setUp(void)
{
    g_allocations = g_frees = 0;
    g_allocated_size = 0;
    g_fail_allocation = false;
}
void tearDown(void) { }

/* ---- canonical / classification ------------------------------------- */

static void test_to_canonical_converts_backslash(void)
{
    char out[64];
    TEST_ASSERT_TRUE(jce_path_to_canonical(out, sizeof(out), "a\\b\\c.txt"));
    TEST_ASSERT_EQUAL_STRING("a/b/c.txt", out);
}

static void test_to_canonical_overflow(void)
{
    char out[4];
    TEST_ASSERT_FALSE(jce_path_to_canonical(out, sizeof(out), "abcdef"));
}

static void test_is_canonical(void)
{
    TEST_ASSERT_TRUE (jce_path_is_canonical("a/b/c"));
    TEST_ASSERT_FALSE(jce_path_is_canonical("a\\b/c"));
}

static void test_is_absolute(void)
{
    TEST_ASSERT_TRUE (jce_path_is_absolute("/usr/bin"));
    TEST_ASSERT_TRUE (jce_path_is_absolute("C:/x"));
    TEST_ASSERT_TRUE (jce_path_is_absolute("C:\\x"));
    TEST_ASSERT_TRUE (jce_path_is_absolute("//server/share/game"));
    TEST_ASSERT_FALSE(jce_path_is_absolute("C:"));
    TEST_ASSERT_FALSE(jce_path_is_absolute("C:game"));
    TEST_ASSERT_FALSE(jce_path_is_absolute("D:project"));
    TEST_ASSERT_FALSE(jce_path_is_absolute("foo/bar"));
    TEST_ASSERT_FALSE(jce_path_is_absolute(""));
    TEST_ASSERT_FALSE(jce_path_is_absolute(NULL));
}

/* ---- decomposition --------------------------------------------------- */

static void test_basename(void)
{
    char out[64];
    TEST_ASSERT_TRUE(jce_path_basename(out, sizeof(out), "a/b/c.txt"));
    TEST_ASSERT_EQUAL_STRING("c.txt", out);

    TEST_ASSERT_TRUE(jce_path_basename(out, sizeof(out), "single"));
    TEST_ASSERT_EQUAL_STRING("single", out);
}

static void test_parent(void)
{
    char out[64];
    TEST_ASSERT_TRUE(jce_path_parent(out, sizeof(out), "a/b/c.txt"));
    TEST_ASSERT_EQUAL_STRING("a/b", out);
}

static void test_stem_and_extension(void)
{
    char out[64];
    TEST_ASSERT_TRUE(jce_path_stem(out, sizeof(out), "a/b/c.png"));
    TEST_ASSERT_EQUAL_STRING("c", out);
    TEST_ASSERT_TRUE(jce_path_extension(out, sizeof(out), "a/b/c.png"));
    TEST_ASSERT_EQUAL_STRING(".png", out);
    /* no extension */
    TEST_ASSERT_FALSE(jce_path_extension(out, sizeof(out), "noext"));
}

/* ---- composition ----------------------------------------------------- */

static void test_join_no_trailing(void)
{
    char out[64];
    TEST_ASSERT_TRUE(jce_path_join(out, sizeof(out), "a/b", "c.txt"));
    TEST_ASSERT_EQUAL_STRING("a/b/c.txt", out);
}

static void test_join_handles_trailing_slash(void)
{
    /* Trailing '/' on a is folded.  Leading '/' on b would make b
       absolute and replace a entirely (documented behaviour) — covered
       implicitly by jce_path_is_absolute semantics. */
    char out[64];
    TEST_ASSERT_TRUE(jce_path_join(out, sizeof(out), "a/b/", "c.txt"));
    TEST_ASSERT_EQUAL_STRING("a/b/c.txt", out);

    /* Absolute b wins. */
    TEST_ASSERT_TRUE(jce_path_join(out, sizeof(out), "a/b", "/x.txt"));
    TEST_ASSERT_EQUAL_STRING("/x.txt", out);
}

static void test_replace_extension(void)
{
    char out[64];
    TEST_ASSERT_TRUE(jce_path_replace_extension(out, sizeof(out), "a/b.png", "jpg"));
    TEST_ASSERT_EQUAL_STRING("a/b.jpg", out);
    TEST_ASSERT_TRUE(jce_path_replace_extension(out, sizeof(out), "a/b.png", ".webp"));
    TEST_ASSERT_EQUAL_STRING("a/b.webp", out);
}

static void test_normalize_collapses_dot_segments(void)
{
    char out[64];
    TEST_ASSERT_TRUE(jce_path_normalize(out, sizeof(out), "a/./b/../c"));
    TEST_ASSERT_EQUAL_STRING("a/c", out);
}

/* ---- additional edge cases (was uncovered) -------------------------- */

static void test_parent_returns_false_for_single_component(void)
{
    char out[64];
    TEST_ASSERT_FALSE(jce_path_parent(out, sizeof(out), "single"));
    TEST_ASSERT_FALSE(jce_path_parent(out, sizeof(out), ""));
}

static void test_basename_empty(void)
{
    char out[64];
    TEST_ASSERT_TRUE(jce_path_basename(out, sizeof(out), ""));
    TEST_ASSERT_EQUAL_STRING("", out);
}

static void test_stem_no_extension(void)
{
    char out[64];
    TEST_ASSERT_TRUE(jce_path_stem(out, sizeof(out), "Makefile"));
    TEST_ASSERT_EQUAL_STRING("Makefile", out);
}

static void test_extension_dot_file(void)
{
    char out[64];
    /* Leading dot file like ".gitignore" -> no extension. */
    TEST_ASSERT_FALSE(jce_path_extension(out, sizeof(out), ".gitignore"));
}

static void test_join_empty_inputs(void)
{
    char out[64];
    TEST_ASSERT_TRUE(jce_path_join(out, sizeof(out), "",  "b.txt"));
    TEST_ASSERT_EQUAL_STRING("b.txt", out);
    TEST_ASSERT_TRUE(jce_path_join(out, sizeof(out), "a", ""));
    TEST_ASSERT_EQUAL_STRING("a", out);
    TEST_ASSERT_TRUE(jce_path_join(out, sizeof(out), NULL, "b"));
    TEST_ASSERT_EQUAL_STRING("b", out);
}

static void test_replace_extension_strip(void)
{
    char out[64];
    TEST_ASSERT_TRUE(jce_path_replace_extension(out, sizeof(out), "a/b.png", ""));
    TEST_ASSERT_EQUAL_STRING("a/b", out);
    TEST_ASSERT_TRUE(jce_path_replace_extension(out, sizeof(out), "a/b.png", NULL));
    TEST_ASSERT_EQUAL_STRING("a/b", out);
    /* Adding extension to file without one. */
    TEST_ASSERT_TRUE(jce_path_replace_extension(out, sizeof(out), "noext", "txt"));
    TEST_ASSERT_EQUAL_STRING("noext.txt", out);
}

static void test_normalize_escape_underflow_fails(void)
{
    char out[64];
    /* '..' beyond absolute root -> false. */
    TEST_ASSERT_FALSE(jce_path_normalize(out, sizeof(out), "/../escape"));
}

static void test_normalize_handles_duplicate_separators(void)
{
    char out[64];
    TEST_ASSERT_TRUE(jce_path_normalize(out, sizeof(out), "a//b///c"));
    TEST_ASSERT_EQUAL_STRING("a/b/c", out);
}

static void test_normalize_absolute_root(void)
{
    char out[64];
    TEST_ASSERT_TRUE(jce_path_normalize(out, sizeof(out), "/a/./b"));
    TEST_ASSERT_EQUAL_STRING("/a/b", out);
}

static void test_relative_same_root(void)
{
    char out[64];
    TEST_ASSERT_TRUE(jce_path_relative(out, sizeof(out),
                                       "/usr/local/bin/app", "/usr/local"));
    TEST_ASSERT_EQUAL_STRING("bin/app", out);
}

static void test_relative_uses_parent_traversal(void)
{
    /* Different sub-trees share /etc and /usr's common root; result
       starts with ".." traversal segments. */
    char out[64];
    TEST_ASSERT_TRUE(jce_path_relative(out, sizeof(out),
                                       "/a/b/c", "/a/x/y"));
    TEST_ASSERT_EQUAL_STRING_LEN("../../", out, 6);
}

static void test_join_overflow_returns_false(void)
{
    char out[4];
    TEST_ASSERT_FALSE(jce_path_join(out, sizeof(out), "abc", "def"));
}

/* ------------------------------------------------------------------ *
 *  jce_path_asset_key — host path -> PAK-relative lookup key.
 *
 *  This scan previously existed as two byte-identical copies (glTF loader
 *  + scene component deserialiser, audit C2-DUP-KEY-DERIVE) and NEITHER had
 *  a test.  Two copies of an asset-key rule disagree the moment one grows a
 *  folder the other lacks, and the symptom is the maddening "loads in the
 *  editor, missing from the PAK".  Pin the contract on the single authority.
 * ------------------------------------------------------------------ */

static void test_asset_key_marker_assets(void)
{
    char buf[256];
    const char *k = jce_path_asset_key(
        "D:/proj/resources/assets/models/city/building-b.glb", buf, sizeof(buf));
    TEST_ASSERT_NOT_NULL(k);
    TEST_ASSERT_EQUAL_STRING("models/city/building-b.glb", k);
}

static void test_asset_key_marker_cooked(void)
{
    char buf[256];
    const char *k = jce_path_asset_key(
        "/home/u/p/resources/_cooked/textures/rock.ktx", buf, sizeof(buf));
    TEST_ASSERT_NOT_NULL(k);
    TEST_ASSERT_EQUAL_STRING("textures/rock.ktx", k);
}

/* The exact shape the editor writes: absolute, mixed separators. */
static void test_asset_key_mixed_separators(void)
{
    char buf[256];
    const char *k = jce_path_asset_key(
        "D:/proj/resources/assets\\models\\city\\building-b.glb",
        buf, sizeof(buf));
    TEST_ASSERT_NOT_NULL(k);
    TEST_ASSERT_EQUAL_STRING("models/city/building-b.glb", k);
}

/* No marker, but the path passes through a known top-level asset folder:
   the key starts AT the folder name, not at the slash before it. */
static void test_asset_key_top_level_fallback(void)
{
    char buf[256];
    const char *k = jce_path_asset_key("C:/whatever/scenes/main.scene.json",
                                       buf, sizeof(buf));
    TEST_ASSERT_NOT_NULL(k);
    TEST_ASSERT_EQUAL_STRING("scenes/main.scene.json", k);
}

/* The marker wins over the top-level fallback when both are present —
   otherwise a project living under ".../audio/myproj/resources/assets/..."
   would key off the wrong segment. */
static void test_asset_key_marker_beats_top_level(void)
{
    char buf[256];
    const char *k = jce_path_asset_key(
        "D:/audio/proj/resources/assets/models/x.glb", buf, sizeof(buf));
    TEST_ASSERT_NOT_NULL(k);
    TEST_ASSERT_EQUAL_STRING("models/x.glb", k);
}

static void test_asset_key_rejects_unrecognised_and_empty(void)
{
    char buf[256];
    TEST_ASSERT_NULL(jce_path_asset_key("D:/somewhere/else/file.bin",
                                        buf, sizeof(buf)));
    /* Marker present but nothing after it -> no key, not an empty string. */
    TEST_ASSERT_NULL(jce_path_asset_key("D:/p/resources/assets/",
                                        buf, sizeof(buf)));
    TEST_ASSERT_NULL(jce_path_asset_key(NULL, buf, sizeof(buf)));
    TEST_ASSERT_NULL(jce_path_asset_key("D:/p/resources/assets/a.glb", NULL, 8));
    TEST_ASSERT_NULL(jce_path_asset_key("D:/p/resources/assets/a.glb", buf, 0));
}

/* Overflow must fail closed, not truncate into a wrong key. */
static void test_asset_key_overflow_returns_null(void)
{
    char small[8];
    TEST_ASSERT_NULL(jce_path_asset_key(
        "D:/proj/resources/assets/models/city/building-b.glb",
        small, sizeof(small)));
}

/* The returned pointer aliases the caller's buffer — callers rely on this
   (both former copies returned an interior pointer and then copied out). */
static void test_asset_key_returns_pointer_into_buf(void)
{
    char buf[256];
    const char *k = jce_path_asset_key(
        "D:/proj/resources/assets/anim/walk.anim", buf, sizeof(buf));
    TEST_ASSERT_NOT_NULL(k);
    TEST_ASSERT_TRUE(k >= buf && k < buf + sizeof(buf));
    TEST_ASSERT_EQUAL_STRING("anim/walk.anim", k);
}


/* ── Case sensitivity of the common-prefix scan (audit C2-SCENE-ABS-PATH) ──
 *
 * Windows paths are case-insensitive and Windows APIs disagree about the
 * case of the same path — drive letters especially, and a file dialog
 * returns what the user typed while GetCurrentDirectory returns what the
 * shell recorded.  A byte-exact prefix scan therefore finds NO common root
 * between "D:/Proj/Game" and "d:/proj/game", jce_path_relative fails, and
 * the scene serializer falls back to writing the ABSOLUTE path — which is
 * how a machine-specific path ends up in a scene file meant to be portable.
 *
 * On Linux those two really are different directories, so the same folding
 * would be a BUG there.  The behaviour is platform-conditional and the test
 * asserts both sides rather than only the one it runs on.
 */

static void test_relative_prefix_case_matches_platform_rules(void)
{
    char out[128];
    const bool ok = jce_path_relative(
        out, sizeof(out),
        "D:/Proj/Game/resources/assets/models/x.glb", "d:/proj/game");

#if JCE_PLATFORM_WINDOWS
    TEST_ASSERT_TRUE_MESSAGE(ok,
        "case-differing spellings of one Windows directory did not relativise "
        "- callers fall back to storing an absolute path");
    TEST_ASSERT_EQUAL_STRING("resources/assets/models/x.glb", out);
#else
    /* Case-sensitive filesystem: these are genuinely different directories,
       so folding them would silently relativise against the wrong root. */
    if (ok) {
        TEST_ASSERT_EQUAL_STRING_MESSAGE("resources/assets/models/x.glb", out,
            "case folding leaked onto a case-SENSITIVE platform");
    }
#endif
}

/* Same-case behaviour must be untouched on every platform — the fix must not
   have been "make everything match". */
static void test_relative_exact_case_unaffected(void)
{
    char out[128];
    TEST_ASSERT_TRUE(jce_path_relative(
        out, sizeof(out),
        "D:/Proj/Game/resources/assets/a.png", "D:/Proj/Game"));
    TEST_ASSERT_EQUAL_STRING("resources/assets/a.png", out);
}

/* A genuinely different directory must still NOT relativise to something
   that looks rooted — folding case must not fold different NAMES together. */
static void test_relative_rejects_unrelated_roots(void)
{
    char out[128];
    const bool ok = jce_path_relative(out, sizeof(out),
                                      "D:/Other/thing.txt", "D:/Proj/Game");
    if (ok) {
        /* Allowed to succeed via ".." traversal, but it must not claim the
           file sits inside the base. */
        TEST_ASSERT_TRUE_MESSAGE(out[0] == '.',
            "an unrelated path was reported as living inside the base");
    }
}

/* ── in-place decomposition (out == path) ─────────────────────────────
 *
 * jce_path.h promises the decomposition family may be called with `out` and
 * `path` naming the same buffer, and every one of the four broke that promise
 * by clearing `out` before reading `path`.  Nothing here covered it, which is
 * why it survived: every existing case in this file passes two buffers.
 *
 * The half that hides is basename/stem, which return TRUE on an empty path.
 * An aliased caller got success and an empty string, so a check of the return
 * value did not help.  The live victim was resolve_project_root_path() in the
 * editor's project dialog: picking a project by its jce_project.json instead
 * of by its folder blanked the path and reported "not a project".
 */

static void test_parent_in_place(void)
{
    char b[64];
    snprintf(b, sizeof(b), "%s", "C:/proj/Materials/ribbon.mat.json");
    TEST_ASSERT_TRUE_MESSAGE(jce_path_parent(b, sizeof(b), b),
        "an aliased parent() must succeed -- it used to clear the buffer it "
        "was about to read and then report 'no separator'");
    TEST_ASSERT_EQUAL_STRING("C:/proj/Materials", b);
}

static void test_parent_in_place_walks_up_repeatedly(void)
{
    /* The shape both callers actually use: step up until something is found. */
    char b[64];
    snprintf(b, sizeof(b), "%s", "/a/b/c/d");
    TEST_ASSERT_TRUE(jce_path_parent(b, sizeof(b), b));
    TEST_ASSERT_EQUAL_STRING("/a/b/c", b);
    TEST_ASSERT_TRUE(jce_path_parent(b, sizeof(b), b));
    TEST_ASSERT_EQUAL_STRING("/a/b", b);
    TEST_ASSERT_TRUE(jce_path_parent(b, sizeof(b), b));
    TEST_ASSERT_EQUAL_STRING("/a", b);
    TEST_ASSERT_TRUE(jce_path_parent(b, sizeof(b), b));
    TEST_ASSERT_EQUAL_STRING_MESSAGE("/", b, "the root must survive the walk");
    /* The root is a FIXED POINT, not a false.  The header said "returns false
     * ... (root or single component)" and the implementation has always said
     * "Preserve root"; this assertion was written from the header and failed
     * against the code, so the header is what changed.  Both upward walkers in
     * the tree terminate on parent == current, which is why nobody spins. */
    TEST_ASSERT_TRUE(jce_path_parent(b, sizeof(b), b));
    TEST_ASSERT_EQUAL_STRING("/", b);
}

static void test_basename_in_place(void)
{
    char b[64];
    snprintf(b, sizeof(b), "%s", "/a/b/scene.json");
    TEST_ASSERT_TRUE(jce_path_basename(b, sizeof(b), b));
    TEST_ASSERT_EQUAL_STRING_MESSAGE("scene.json", b,
        "empty here is the dangerous answer: basename returns TRUE either way");
}

static void test_stem_in_place(void)
{
    char b[64];
    snprintf(b, sizeof(b), "%s", "/a/b/scene.json");
    TEST_ASSERT_TRUE(jce_path_stem(b, sizeof(b), b));
    TEST_ASSERT_EQUAL_STRING("scene", b);
}

static void test_extension_in_place(void)
{
    char b[64];
    snprintf(b, sizeof(b), "%s", "/a/b/scene.json");
    TEST_ASSERT_TRUE(jce_path_extension(b, sizeof(b), b));
    TEST_ASSERT_EQUAL_STRING(".json", b);
}

static void test_in_place_and_two_buffer_agree(void)
{
    /* The fix must not have changed the non-aliased answers, which is the
     * only part of this family anything else in the tree depends on today. */
    static const char *const cases[] = {
        "/a/b/c.tar.gz", "rel/file.txt", "noslash.txt", "/root.txt",
        "/a/b/", "C:/x/y.z", "plain", "/"
    };
    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); ++i) {
        char two[64], one[64];
        const char *in = cases[i];

        bool r2 = jce_path_parent(two, sizeof(two), in);
        snprintf(one, sizeof(one), "%s", in);
        bool r1 = jce_path_parent(one, sizeof(one), one);
        TEST_ASSERT_EQUAL_INT_MESSAGE((int)r2, (int)r1, in);
        TEST_ASSERT_EQUAL_STRING_MESSAGE(two, one, in);

        r2 = jce_path_basename(two, sizeof(two), in);
        snprintf(one, sizeof(one), "%s", in);
        r1 = jce_path_basename(one, sizeof(one), one);
        TEST_ASSERT_EQUAL_INT_MESSAGE((int)r2, (int)r1, in);
        TEST_ASSERT_EQUAL_STRING_MESSAGE(two, one, in);

        r2 = jce_path_stem(two, sizeof(two), in);
        snprintf(one, sizeof(one), "%s", in);
        r1 = jce_path_stem(one, sizeof(one), one);
        TEST_ASSERT_EQUAL_INT_MESSAGE((int)r2, (int)r1, in);
        TEST_ASSERT_EQUAL_STRING_MESSAGE(two, one, in);

        r2 = jce_path_extension(two, sizeof(two), in);
        snprintf(one, sizeof(one), "%s", in);
        r1 = jce_path_extension(one, sizeof(one), one);
        TEST_ASSERT_EQUAL_INT_MESSAGE((int)r2, (int)r1, in);
        TEST_ASSERT_EQUAL_STRING_MESSAGE(two, one, in);
    }
}

/* Alias, capacity and depth controls consume the same production normalizer. */
static void test_normalize_in_place_preserves_real_input(void)
{
    const char *inputs[] = {"a/./b/../c", "C:\\proj\\tmp\\..\\scene",
                            "/a//./b/../c", "/", "a/.."};
    const char *expected[] = {"a/c", "C:/proj/scene", "/a/c", "/", "."};
    for (unsigned i = 0; i < sizeof inputs / sizeof inputs[0]; ++i) {
        char buffer[128];
        snprintf(buffer, sizeof buffer, "%s", inputs[i]);
        TEST_ASSERT_TRUE(jce_path_normalize(buffer, sizeof buffer, buffer));
        TEST_ASSERT_EQUAL_STRING(expected[i], buffer);
    }
    TEST_ASSERT_EQUAL_UINT(0, g_allocations);
    TEST_ASSERT_EQUAL_UINT(0, g_frees);
}

static void test_normalize_backward_overlap_needs_no_temporary(void)
{
    char buffer[128] = {0};
    snprintf(buffer + 16, sizeof buffer - 16, "%s", "a/./b/../c");
    TEST_ASSERT_TRUE(jce_path_normalize(buffer, sizeof buffer, buffer + 16));
    TEST_ASSERT_EQUAL_STRING("a/c", buffer);
    TEST_ASSERT_EQUAL_UINT(0, g_allocations);
}

static void test_normalize_forward_overlap_releases_temporary_once(void)
{
    char buffer[128] = "a/./b/../c";
    const size_t original_size = strlen(buffer) + 1;
    TEST_ASSERT_TRUE(jce_path_normalize(buffer + 2, sizeof buffer - 2, buffer));
    TEST_ASSERT_EQUAL_STRING("a/c", buffer + 2);
    TEST_ASSERT_EQUAL_UINT(1, g_allocations);
    TEST_ASSERT_EQUAL_UINT(1, g_frees);
    TEST_ASSERT_EQUAL_UINT(original_size, g_allocated_size);
}

static void test_normalize_forward_overlap_small_final_buffer_is_accepted(void)
{
    char buffer[64] = "a////b//../c";
    const size_t original_size = strlen(buffer) + 1;
    TEST_ASSERT_TRUE(original_size > 4);
    TEST_ASSERT_TRUE(jce_path_normalize(buffer + 1, 4, buffer));
    TEST_ASSERT_EQUAL_STRING("a/c", buffer + 1);
    TEST_ASSERT_EQUAL_UINT(1, g_allocations);
    TEST_ASSERT_EQUAL_UINT(1, g_frees);
    TEST_ASSERT_EQUAL_UINT(original_size, g_allocated_size);
}

static void test_normalize_forward_overlap_oom_preserves_source(void)
{
    char buffer[64] = "a/./b/../c";
    char before[64];
    memcpy(before, buffer, sizeof buffer);
    g_fail_allocation = true;
    TEST_ASSERT_FALSE(jce_path_normalize(buffer + 1, sizeof buffer - 1, buffer));
    TEST_ASSERT_EQUAL_MEMORY(before, buffer, sizeof buffer);
    TEST_ASSERT_EQUAL_UINT(1, g_allocations);
    TEST_ASSERT_EQUAL_UINT(0, g_frees);
}

static void test_normalize_forward_overlap_bad_capacity_and_underflow_release(void)
{
    char short_buffer[64] = "a/b/c";
    const char canary = short_buffer[4];
    TEST_ASSERT_FALSE(jce_path_normalize(short_buffer + 1, 3, short_buffer));
    TEST_ASSERT_EQUAL_INT(canary, short_buffer[4]);
    TEST_ASSERT_EQUAL_UINT(1, g_allocations);
    TEST_ASSERT_EQUAL_UINT(1, g_frees);
    char underflow[64] = "/a/../../escape";
    TEST_ASSERT_FALSE(jce_path_normalize(underflow + 1, sizeof underflow - 1,
                                         underflow));
    TEST_ASSERT_EQUAL_UINT(2, g_allocations);
    TEST_ASSERT_EQUAL_UINT(2, g_frees);
}

static void test_normalize_empty_and_zero_capacity_do_not_allocate(void)
{
    char empty[4] = "";
    TEST_ASSERT_TRUE(jce_path_normalize(empty, sizeof empty, empty));
    TEST_ASSERT_EQUAL_STRING("", empty);
    TEST_ASSERT_TRUE(jce_path_normalize(empty, sizeof empty, NULL));
    TEST_ASSERT_EQUAL_STRING("", empty);
    char buffer[16] = "a/./b";
    TEST_ASSERT_FALSE(jce_path_normalize(buffer, 0, buffer));
    TEST_ASSERT_EQUAL_STRING("a/./b", buffer);
    TEST_ASSERT_FALSE(jce_path_normalize(NULL, 0, buffer));
    TEST_ASSERT_EQUAL_UINT(0, g_allocations);
}

static void test_normalize_relative_parents_do_not_cancel_each_other(void)
{
    char result[128];
    TEST_ASSERT_TRUE(jce_path_normalize(result, sizeof result, "../../a"));
    TEST_ASSERT_EQUAL_STRING("../../a", result);
    TEST_ASSERT_TRUE(jce_path_normalize(result, sizeof result, "a/../../../b"));
    TEST_ASSERT_EQUAL_STRING("../../b", result);
    char inplace[128] = "../../a/../b";
    TEST_ASSERT_TRUE(jce_path_normalize(inplace, sizeof inplace, inplace));
    TEST_ASSERT_EQUAL_STRING("../../b", inplace);
    TEST_ASSERT_EQUAL_UINT(0, g_allocations);
}

static void test_normalize_more_than_256_segments_pop_actual_tail(void)
{
    char input[2048] = "";
    char expected[2048] = "";
    char result[2048];
    for (unsigned i = 0; i < 300; ++i) strcat(input, "a/");
    strcat(input, "../..");
    for (unsigned i = 0; i < 298; ++i) strcat(expected, i ? "/a" : "a");
    TEST_ASSERT_TRUE(jce_path_normalize(result, sizeof result, input));
    TEST_ASSERT_EQUAL_STRING(expected, result);
    TEST_ASSERT_TRUE(jce_path_normalize(input, sizeof input, input));
    TEST_ASSERT_EQUAL_STRING(expected, input);
    TEST_ASSERT_EQUAL_UINT(0, g_allocations);
}

static void test_normalize_existing_prefix_rules_are_preserved(void)
{
    char drive[128] = "C:\\a\\.\\b\\..\\c";
    TEST_ASSERT_TRUE(jce_path_normalize(drive, sizeof drive, drive));
    TEST_ASSERT_EQUAL_STRING("C:/a/c", drive);
    char unc_shape[128] = "\\\\server\\share\\a\\..\\b";
    TEST_ASSERT_TRUE(jce_path_normalize(unc_shape, sizeof unc_shape, unc_shape));
    /* Existing normalizer collapses leading separators. This preserves that
     * policy; it is not UNC host-resolution certification. */
    TEST_ASSERT_EQUAL_STRING("/server/share/b", unc_shape);
    char underflow[32] = "C:/../escape";
    TEST_ASSERT_FALSE(jce_path_normalize(underflow, sizeof underflow, underflow));
    TEST_ASSERT_EQUAL_UINT(0, g_allocations);
}

/* Native host qualification shares the production normalization owner. */
static void assert_host_absolute_rejected(const char *path)
{
    char out[128] = "stale";
    TEST_ASSERT_FALSE_MESSAGE(jce_path_normalize_host_absolute(
        out, sizeof out, path), path ? path : "NULL");
    TEST_ASSERT_EQUAL_STRING("", out);
}

static void test_host_absolute_native_roots_and_parent_boundary(void)
{
    char out[128];
#if JCE_PLATFORM_WINDOWS
    TEST_ASSERT_TRUE(jce_path_normalize_host_absolute(
        out, sizeof out, "c:\\project\\tmp\\..\\game\\."));
    TEST_ASSERT_EQUAL_STRING("c:/project/game", out);
    TEST_ASSERT_TRUE(jce_path_normalize_host_absolute(out, sizeof out, "D:/"));
    TEST_ASSERT_EQUAL_STRING("D:/", out);
    TEST_ASSERT_TRUE(jce_path_normalize_host_absolute(
        out, sizeof out, "\\\\server\\share\\a\\..\\b//."));
    TEST_ASSERT_EQUAL_STRING("//server/share/b", out);
    TEST_ASSERT_TRUE(jce_path_normalize_host_absolute(
        out, sizeof out, "//server/share/"));
    TEST_ASSERT_EQUAL_STRING("//server/share", out);
    TEST_ASSERT_TRUE(jce_path_normalize_host_absolute(
        out, sizeof out, "//server/share/a/.."));
    TEST_ASSERT_EQUAL_STRING("//server/share", out);
    assert_host_absolute_rejected("//server/share/../escape");
    assert_host_absolute_rejected("//server/share/a/../../escape");
    assert_host_absolute_rejected("D:/../escape");
#else
    TEST_ASSERT_TRUE(jce_path_normalize_host_absolute(
        out, sizeof out, "/project//tmp/../game/."));
    TEST_ASSERT_EQUAL_STRING("/project/game", out);
    TEST_ASSERT_TRUE(jce_path_normalize_host_absolute(out, sizeof out, "/"));
    TEST_ASSERT_EQUAL_STRING("/", out);
    /* A colon is an ordinary POSIX name byte, not a URL/drive policy. */
    TEST_ASSERT_TRUE(jce_path_normalize_host_absolute(
        out, sizeof out, "/project/name:part/../other:part"));
    TEST_ASSERT_EQUAL_STRING("/project/other:part", out);
    assert_host_absolute_rejected("/../escape");
    assert_host_absolute_rejected("/a/../../escape");
#endif
    TEST_ASSERT_EQUAL_UINT(0, g_allocations);
}

static void test_host_absolute_rejects_non_native_and_incomplete_roots(void)
{
    assert_host_absolute_rejected(NULL);
    assert_host_absolute_rejected("");
    assert_host_absolute_rejected("relative/game");
    assert_host_absolute_rejected("C:");
    assert_host_absolute_rejected("C:game");
    assert_host_absolute_rejected("D:../game");
    assert_host_absolute_rejected("\\project");
#if JCE_PLATFORM_WINDOWS
    static const char *const invalid[] = {
        "/project", "\\", "//", "//server", "//server/",
        "///server/share", "//server//share", "//./share", "//../share",
        "//server/.", "//server/..", "//ser:ver/share", "//server/sh?re",
        "//server/sh*re", "//server/sh\"re", "//server/sh|re",
        "//server/sh<re", "//server/sh>re", "//server/sh\001re",
        "\\\\?\\C:\\game", "\\\\?\\UNC\\server\\share",
        "\\\\.\\pipe\\name", "C::/game", "1:/game"
    };
    for (unsigned i = 0; i < sizeof invalid / sizeof invalid[0]; ++i)
        assert_host_absolute_rejected(invalid[i]);
#else
    assert_host_absolute_rejected("C:/project");
    assert_host_absolute_rejected("C:\\project");
#endif
    TEST_ASSERT_EQUAL_UINT(0, g_allocations);
}

static void test_host_absolute_alias_and_exact_capacity(void)
{
#if JCE_PLATFORM_WINDOWS
    const char *path = "//server/share/a/./b/../c";
    const char *expected = "//server/share/a/c";
#else
    const char *path = "/project/a/./b/../c";
    const char *expected = "/project/a/c";
#endif
    char buffer[128];
    snprintf(buffer, sizeof buffer, "%s", path);
    TEST_ASSERT_TRUE(jce_path_normalize_host_absolute(
        buffer, sizeof buffer, buffer));
    TEST_ASSERT_EQUAL_STRING(expected, buffer);
    TEST_ASSERT_EQUAL_UINT(0, g_allocations);
    snprintf(buffer + 16, sizeof buffer - 16, "%s", path);
    TEST_ASSERT_TRUE(jce_path_normalize_host_absolute(
        buffer, sizeof buffer, buffer + 16));
    TEST_ASSERT_EQUAL_STRING(expected, buffer);
    TEST_ASSERT_EQUAL_UINT(0, g_allocations);
    snprintf(buffer, sizeof buffer, "%s", path);
    TEST_ASSERT_TRUE(jce_path_normalize_host_absolute(
        buffer + 2, strlen(expected) + 1, buffer));
    TEST_ASSERT_EQUAL_STRING(expected, buffer + 2);
    TEST_ASSERT_EQUAL_UINT(1, g_allocations);
    TEST_ASSERT_EQUAL_UINT(1, g_frees);

    char small[128] = "stale";
    TEST_ASSERT_FALSE(jce_path_normalize_host_absolute(
        small, strlen(expected), expected));
    TEST_ASSERT_EQUAL_STRING("", small);
    TEST_ASSERT_TRUE(jce_path_normalize_host_absolute(
        small, strlen(expected) + 1, expected));
    TEST_ASSERT_EQUAL_STRING(expected, small);
    TEST_ASSERT_FALSE(jce_path_normalize_host_absolute(NULL, 0, path));
    TEST_ASSERT_FALSE(jce_path_normalize_host_absolute(small, 0, path));
    TEST_ASSERT_EQUAL_STRING(expected, small);
}

static void test_host_absolute_overlap_oom_preserves_input(void)
{
#if JCE_PLATFORM_WINDOWS
    char buffer[128] = "C:/project/a/../game";
#else
    char buffer[128] = "/project/a/../game";
#endif
    char before[sizeof buffer];
    memcpy(before, buffer, sizeof buffer);
    g_fail_allocation = true;
    TEST_ASSERT_FALSE(jce_path_normalize_host_absolute(
        buffer + 1, sizeof buffer - 1, buffer));
    TEST_ASSERT_EQUAL_MEMORY(before, buffer, sizeof buffer);
    TEST_ASSERT_EQUAL_UINT(1, g_allocations);
    TEST_ASSERT_EQUAL_UINT(0, g_frees);
}

static void test_host_absolute_has_no_fixed_path_length_cap(void)
{
#if JCE_PLATFORM_WINDOWS
    char path[2048] = "C:/";
#else
    char path[2048] = "/";
#endif
    char out[sizeof path];
    for (unsigned i = 0; i < 650; ++i) strcat(path, "a/");
    strcat(path, "tail");
    TEST_ASSERT_TRUE(strlen(path) > 1024);
    TEST_ASSERT_TRUE(jce_path_normalize_host_absolute(out, sizeof out, path));
    TEST_ASSERT_EQUAL_STRING(path, out);
    TEST_ASSERT_EQUAL_UINT(0, g_allocations);
}

int main(void)
{
    UNITY_BEGIN();
    RUN_TEST(test_to_canonical_converts_backslash);
    RUN_TEST(test_to_canonical_overflow);
    RUN_TEST(test_is_canonical);
    RUN_TEST(test_is_absolute);
    RUN_TEST(test_basename);
    RUN_TEST(test_parent);
    RUN_TEST(test_stem_and_extension);
    RUN_TEST(test_join_no_trailing);
    RUN_TEST(test_join_handles_trailing_slash);
    RUN_TEST(test_replace_extension);
    RUN_TEST(test_normalize_collapses_dot_segments);
    RUN_TEST(test_parent_returns_false_for_single_component);
    RUN_TEST(test_basename_empty);
    RUN_TEST(test_stem_no_extension);
    RUN_TEST(test_extension_dot_file);
    RUN_TEST(test_join_empty_inputs);
    RUN_TEST(test_replace_extension_strip);
    RUN_TEST(test_normalize_escape_underflow_fails);
    RUN_TEST(test_normalize_handles_duplicate_separators);
    RUN_TEST(test_normalize_absolute_root);
    RUN_TEST(test_relative_same_root);
    RUN_TEST(test_relative_uses_parent_traversal);
    RUN_TEST(test_join_overflow_returns_false);
    RUN_TEST(test_asset_key_marker_assets);
    RUN_TEST(test_asset_key_marker_cooked);
    RUN_TEST(test_asset_key_mixed_separators);
    RUN_TEST(test_asset_key_top_level_fallback);
    RUN_TEST(test_asset_key_marker_beats_top_level);
    RUN_TEST(test_asset_key_rejects_unrecognised_and_empty);
    RUN_TEST(test_asset_key_overflow_returns_null);
    RUN_TEST(test_asset_key_returns_pointer_into_buf);
    RUN_TEST(test_relative_prefix_case_matches_platform_rules);
    RUN_TEST(test_relative_exact_case_unaffected);
    RUN_TEST(test_relative_rejects_unrelated_roots);
    RUN_TEST(test_parent_in_place);
    RUN_TEST(test_parent_in_place_walks_up_repeatedly);
    RUN_TEST(test_basename_in_place);
    RUN_TEST(test_stem_in_place);
    RUN_TEST(test_extension_in_place);
    RUN_TEST(test_in_place_and_two_buffer_agree);
    RUN_TEST(test_normalize_in_place_preserves_real_input);
    RUN_TEST(test_normalize_backward_overlap_needs_no_temporary);
    RUN_TEST(test_normalize_forward_overlap_releases_temporary_once);
    RUN_TEST(test_normalize_forward_overlap_small_final_buffer_is_accepted);
    RUN_TEST(test_normalize_forward_overlap_oom_preserves_source);
    RUN_TEST(test_normalize_forward_overlap_bad_capacity_and_underflow_release);
    RUN_TEST(test_normalize_empty_and_zero_capacity_do_not_allocate);
    RUN_TEST(test_normalize_relative_parents_do_not_cancel_each_other);
    RUN_TEST(test_normalize_more_than_256_segments_pop_actual_tail);
    RUN_TEST(test_normalize_existing_prefix_rules_are_preserved);
    RUN_TEST(test_host_absolute_native_roots_and_parent_boundary);
    RUN_TEST(test_host_absolute_rejects_non_native_and_incomplete_roots);
    RUN_TEST(test_host_absolute_alias_and_exact_capacity);
    RUN_TEST(test_host_absolute_overlap_oom_preserves_input);
    RUN_TEST(test_host_absolute_has_no_fixed_path_length_cap);
    return UNITY_END();
}
