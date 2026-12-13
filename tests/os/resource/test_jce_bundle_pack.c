/* test_jce_bundle_pack.c
 *
 * Unit tests for the in-process scene bundle packer.
 */

#if defined(_MSC_VER) && !defined(_CRT_SECURE_NO_WARNINGS)
#define _CRT_SECURE_NO_WARNINGS 1
#endif

#include "unity.h"

#include <jce/os/core/jce_filesystem.h>
#include <jce/os/core/jce_alloc.h>
#include <jce/os/core/jce_timer.h>
#include <jce/renderer/jce_texture.h>
#include <jce/resource/jce_archive.h>
#include <jce/resource/jce_bundle_loader.h>
#include <jce/resource/jce_bundle_pack.h>
#include <jce/resource/jce_pak_loader.h>
#include "resource/jce_asset_cooker.h"
#include "resource/jce_asset_reader.h"

#include <cjson/cJSON.h>
#include <xxhash.h>

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if defined(_WIN32)
#include <process.h>
#define TEST_PROCESS_ID() ((unsigned long)_getpid())
#else
#include <unistd.h>
#define TEST_PROCESS_ID() ((unsigned long)getpid())
#endif

static char g_root[1024];
static int  g_error_count;
static int  g_warning_count;
static int  g_reused_count;
static char g_last_error[512];

void setUp(void)
{
    static int counter;
    char base[1024];

    (void)jce_fs_host_get_current_dir(base, sizeof(base));
    /* The same fixture is linked into ordinary old-owner controls. CTest may
     * run those processes together; function-address bits are not a process
     * identity and can collide across identically laid-out executable images. */
    snprintf(g_root, sizeof(g_root),
             "%s/_ut_bundle_pack_%lu_%d", base,
             TEST_PROCESS_ID(), ++counter);
    (void)jce_fs_host_remove_recursive(g_root);
    TEST_ASSERT_TRUE(jce_fs_host_create_directory(g_root));
    g_error_count = 0;
    g_warning_count = 0;
    g_reused_count = 0;
    g_last_error[0] = '\0';
}

void tearDown(void)
{
    (void)jce_fs_host_remove_recursive(g_root);
    /* Never leak a process-wide decryption key into the next test. */
    jce_archive_set_process_key(NULL);
}

static void join_path(char *out, size_t cap, const char *leaf)
{
    snprintf(out, cap, "%s/%s", g_root, leaf);
}

static void log_sink(JceBundlePackLogLevel level, const char *msg, void *user)
{
    (void)user;
    if (msg && strncmp(msg, "reused ", 7) == 0) ++g_reused_count;
    if (level == JCE_BUNDLE_PACK_LOG_ERROR) {
        ++g_error_count;
        snprintf(g_last_error, sizeof(g_last_error), "%s", msg ? msg : "");
    }
    if (level == JCE_BUNDLE_PACK_LOG_WARNING)
        ++g_warning_count;
}

static void init_single_file_opts(JceBundlePackOptions *opts,
                                  const char *scene_path,
                                  const char *out_dir,
                                  const char *const *scene_files)
{
    memset(opts, 0, sizeof(*opts));
    opts->scenes_dir       = g_root;
    opts->resource_root    = g_root;
    opts->out_dir          = out_dir;
    opts->scene_files      = scene_files;
    opts->scene_file_count = 1;
    opts->single_file_mode = true;
    opts->zstd_level       = 1;
    (void)scene_path;
}

static const cJSON *find_asset_record(const cJSON *assets, const char *key,
                                      const char *address)
{
    const cJSON *asset = NULL;
    cJSON_ArrayForEach(asset, assets) {
        const cJSON *value = cJSON_GetObjectItemCaseSensitive(asset, key);
        if (cJSON_IsString(value) && value->valuestring &&
            strcmp(value->valuestring, address) == 0)
            return asset;
    }
    return NULL;
}

static const cJSON *find_dependency_record(const cJSON *dependencies,
                                           const char *address)
{
    return find_asset_record(dependencies, "address", address);
}

/* ── Always Included Shaders reach the bundle ─────────────────────────
 *
 * Unity's setting exists because a shader named only from a SCRIPT is
 * reachable from no material and gets stripped.  The same is true here of a
 * graph-compiled .bin blob or any asset a script names by string: no scene,
 * material or descriptor points at it, so the packer's closure never sees it
 * and the shipped game asks for a file that was never packed.
 *
 * The failure mode is the reason for the ERROR case below: nothing else
 * points at these assets, so nothing else would ever have caught a typo --
 * it would surface at runtime, on a player's machine, as a missing shader.
 */
static void test_always_included_reaches_the_bundle(void)
{
    char scene_path[1024], out_dir[1024], extra_path[1024], graph_path[1024];
    const char *scene_files[1];
    const char *scene_json = "{ \"entities\": [] }";
    const char *extra_blob = "not a real shader, but a real file";

    join_path(scene_path, sizeof(scene_path), "ai_empty.scene");
    join_path(out_dir,    sizeof(out_dir),    "out_ai");
    join_path(extra_path, sizeof(extra_path), "unreferenced_shader.bin");
    join_path(graph_path, sizeof(graph_path), "out_ai/bundle_graph.json");

    TEST_ASSERT_TRUE(jce_fs_host_create_directory(out_dir));
    TEST_ASSERT_TRUE(jce_fs_host_write_all(scene_path, scene_json,
                                           (uint64_t)strlen(scene_json)));
    TEST_ASSERT_TRUE(jce_fs_host_write_all(extra_path, extra_blob,
                                           (uint64_t)strlen(extra_blob)));
    scene_files[0] = scene_path;

    /* WITHOUT the list: the scene references nothing, so the blob does not
     * travel.  This half is the control -- without it, a bundle that happened
     * to sweep the directory would pass the assertion below for free. */
    {
        JceBundlePackOptions opts;
        init_single_file_opts(&opts, scene_path, out_dir, scene_files);
        g_error_count = 0;
        TEST_ASSERT_EQUAL_INT(0, jce_bundle_pack_run(&opts, log_sink, NULL));
        TEST_ASSERT_EQUAL_INT(0, g_error_count);

        uint64_t sz = 0;
        void *data = jce_fs_host_read_all(graph_path, &sz);
        TEST_ASSERT_NOT_NULL(data);
        TEST_ASSERT_NULL(strstr((const char *)data, "unreferenced_shader.bin"));
        jce_fs_buffer_free(data);
    }

    /* WITH the list: it travels. */
    {
        const char *always[1] = { "unreferenced_shader.bin" };
        JceBundlePackOptions opts;
        init_single_file_opts(&opts, scene_path, out_dir, scene_files);
        opts.always_included       = always;
        opts.always_included_count = 1;
        g_error_count = 0;
        TEST_ASSERT_EQUAL_INT(0, jce_bundle_pack_run(&opts, log_sink, NULL));
        TEST_ASSERT_EQUAL_INT(0, g_error_count);

        uint64_t sz = 0;
        void *data = jce_fs_host_read_all(graph_path, &sz);
        TEST_ASSERT_NOT_NULL(data);
        TEST_ASSERT_NOT_NULL(strstr((const char *)data,
                                    "unreferenced_shader.bin"));
        jce_fs_buffer_free(data);
    }

    /* A NAME THAT RESOLVES TO NOTHING FAILS THE RUN.  A warning would be the
     * wrong answer here specifically: the list is the only thing that names
     * these assets, so a silent skip is a build that is missing exactly what
     * somebody thought they had declared. */
    {
        const char *always[1] = { "typo_no_such_shader.bin" };
        JceBundlePackOptions opts;
        init_single_file_opts(&opts, scene_path, out_dir, scene_files);
        opts.always_included       = always;
        opts.always_included_count = 1;
        g_error_count = 0;
        TEST_ASSERT_NOT_EQUAL_INT(0, jce_bundle_pack_run(&opts, log_sink, NULL));
        TEST_ASSERT_TRUE(g_error_count > 0);
    }
}

static void test_single_file_scene_only_succeeds(void)
{
    char scene_path[1024];
    char out_dir[1024];
    char bundle_path[1024];
    char graph_path[1024];
    const char *scene_files[1];
    const char *scene_json = "{ \"entities\": [] }";

    join_path(scene_path, sizeof(scene_path), "empty.scene");
    join_path(out_dir, sizeof(out_dir), "out");
    join_path(bundle_path, sizeof(bundle_path), "out/empty.jbundle");
    join_path(graph_path, sizeof(graph_path), "out/bundle_graph.json");

    TEST_ASSERT_TRUE(jce_fs_host_create_directory(out_dir));
    TEST_ASSERT_TRUE(jce_fs_host_write_all(scene_path, scene_json,
                                          (uint64_t)strlen(scene_json)));

    scene_files[0] = scene_path;

    JceBundlePackOptions opts;
    init_single_file_opts(&opts, scene_path, out_dir, scene_files);

    TEST_ASSERT_EQUAL_INT(0, jce_bundle_pack_run(&opts, log_sink, NULL));
    TEST_ASSERT_EQUAL_INT(0, g_error_count);
    TEST_ASSERT_TRUE(jce_fs_host_exists_file(bundle_path));
    TEST_ASSERT_TRUE(jce_fs_host_exists_file(graph_path));

    JceFileSystem *fs = jce_fs_create();
    TEST_ASSERT_NOT_NULL(fs);
    JceBundleFile *bf = jce_bundle_file_open(fs, bundle_path, NULL);
    TEST_ASSERT_NOT_NULL(bf);
    TEST_ASSERT_EQUAL_STRING("empty.scene", jce_bundle_file_scene_path(bf));
    jce_bundle_file_close(bf);
    jce_fs_destroy(fs);

    char sidecar_path[1024];
    join_path(sidecar_path, sizeof(sidecar_path), "out/empty.jbundle.json");
    uint64_t bundle_size = 0;
    void *bundle_data = jce_fs_host_read_all(bundle_path, &bundle_size);
    TEST_ASSERT_NOT_NULL(bundle_data);
    uint64_t actual_hash = XXH3_64bits(bundle_data, (size_t)bundle_size);
    jce_fs_buffer_free(bundle_data);

    uint64_t sidecar_size = 0;
    void *sidecar_data = jce_fs_host_read_all(sidecar_path, &sidecar_size);
    TEST_ASSERT_NOT_NULL(sidecar_data);
    cJSON *sidecar = cJSON_ParseWithLength(
        (const char *)sidecar_data, (size_t)sidecar_size);
    TEST_ASSERT_NOT_NULL(sidecar);

    const cJSON *hash = cJSON_GetObjectItemCaseSensitive(
        sidecar, "content_hash");
    const cJSON *build_hash = cJSON_GetObjectItemCaseSensitive(
        sidecar, "build_hash");
    const cJSON *contract = cJSON_GetObjectItemCaseSensitive(
        sidecar, "contract");
    const cJSON *minor = contract ? cJSON_GetObjectItemCaseSensitive(
        contract, "minor") : NULL;
    TEST_ASSERT_TRUE(cJSON_IsString(hash));
    TEST_ASSERT_TRUE(cJSON_IsString(build_hash));
    TEST_ASSERT_TRUE(cJSON_IsNumber(minor));
    TEST_ASSERT_TRUE(minor->valueint >= 1);

    char actual_hex[17];
    snprintf(actual_hex, sizeof(actual_hex), "%016llx",
             (unsigned long long)actual_hash);
    TEST_ASSERT_EQUAL_STRING(actual_hex, hash->valuestring);

    const cJSON *assets = cJSON_GetObjectItemCaseSensitive(sidecar, "assets");
    const cJSON *asset = cJSON_GetArrayItem(assets, 0);
    TEST_ASSERT_TRUE(cJSON_IsString(
        cJSON_GetObjectItemCaseSensitive(asset, "asset_id")));
    TEST_ASSERT_TRUE(cJSON_IsString(
        cJSON_GetObjectItemCaseSensitive(asset, "content_id")));
    TEST_ASSERT_TRUE(cJSON_IsString(
        cJSON_GetObjectItemCaseSensitive(asset, "type")));
    TEST_ASSERT_TRUE(cJSON_IsString(
        cJSON_GetObjectItemCaseSensitive(asset, "representation")));

    cJSON_Delete(sidecar);
    jce_fs_buffer_free(sidecar_data);

    uint64_t graph_size = 0;
    void *graph_data = jce_fs_host_read_all(graph_path, &graph_size);
    TEST_ASSERT_NOT_NULL(graph_data);
    cJSON *graph = cJSON_ParseWithLength(
        (const char *)graph_data, (size_t)graph_size);
    TEST_ASSERT_NOT_NULL(graph);
    const cJSON *graph_contract = cJSON_GetObjectItemCaseSensitive(
        graph, "contract");
    TEST_ASSERT_EQUAL_STRING("jce.bundle.graph",
        cJSON_GetObjectItemCaseSensitive(graph_contract, "name")->valuestring);
    const cJSON *graph_assets = cJSON_GetObjectItemCaseSensitive(
        graph, "assets");
    TEST_ASSERT_EQUAL_INT(1, cJSON_GetArraySize(graph_assets));
    const cJSON *graph_asset = cJSON_GetArrayItem(graph_assets, 0);
    TEST_ASSERT_EQUAL_STRING("empty.scene",
        cJSON_GetObjectItemCaseSensitive(graph_asset, "address")->valuestring);
    TEST_ASSERT_TRUE(cJSON_IsString(
        cJSON_GetObjectItemCaseSensitive(graph_asset, "content_id")));
    cJSON_Delete(graph);
    jce_fs_buffer_free(graph_data);
}

static void test_single_file_absolute_asset_is_virtualised(void)
{
    char scene_path[1024];
    char out_dir[1024];
    char asset_path[1024];
    char sidecar_path[1024];
    char scene_json[3072];
    const char *scene_files[1];

    join_path(scene_path, sizeof(scene_path), "external.scene");
    join_path(out_dir, sizeof(out_dir), "out");
    join_path(asset_path, sizeof(asset_path), "outside_asset.bin");
    join_path(sidecar_path, sizeof(sidecar_path),
              "out/external.jbundle.json");
    for (char *p = asset_path; *p; ++p) {
        if (*p == '\\')
            *p = '/';
    }

    TEST_ASSERT_TRUE(jce_fs_host_create_directory(out_dir));
    TEST_ASSERT_TRUE(jce_fs_host_write_all(asset_path, "asset", 5));
    snprintf(scene_json, sizeof(scene_json),
             "{ \"entities\": [ { \"meshPath\": \"%s\" } ] }", asset_path);
    TEST_ASSERT_TRUE(jce_fs_host_write_all(scene_path, scene_json,
                                          (uint64_t)strlen(scene_json)));

    scene_files[0] = scene_path;

    JceBundlePackOptions opts;
    init_single_file_opts(&opts, scene_path, out_dir, scene_files);

    TEST_ASSERT_EQUAL_INT(0, jce_bundle_pack_run(&opts, log_sink, NULL));
    TEST_ASSERT_EQUAL_INT(0, g_error_count);
    TEST_ASSERT_TRUE(jce_fs_host_exists_file(sidecar_path));

    uint64_t n = 0;
    void *buf = jce_fs_host_read_all(sidecar_path, &n);
    TEST_ASSERT_NOT_NULL(buf);
    TEST_ASSERT_TRUE(n > 0);
    TEST_ASSERT_NOT_NULL(strstr((const char *)buf, "_external/"));
    TEST_ASSERT_NULL(strstr((const char *)buf, asset_path));
    jce_fs_buffer_free(buf);
}

static void test_single_file_obj_missing_mtl_warns_but_succeeds(void)
{
    char scene_path[1024];
    char out_dir[1024];
    char obj_path[1024];
    char bundle_path[1024];
    char scene_json[3072];
    const char *scene_files[1];
    const char *obj_text =
        "# test obj\n"
        "mtllib missing_material.mtl\n"
        "o tri\n"
        "v 0 0 0\n"
        "v 1 0 0\n"
        "v 0 1 0\n"
        "f 1 2 3\n";

    join_path(scene_path, sizeof(scene_path), "obj_missing_mtl.scene");
    join_path(out_dir, sizeof(out_dir), "out");
    join_path(obj_path, sizeof(obj_path), "standalone.obj");
    join_path(bundle_path, sizeof(bundle_path),
              "out/obj_missing_mtl.jbundle");
    for (char *p = obj_path; *p; ++p) {
        if (*p == '\\')
            *p = '/';
    }

    TEST_ASSERT_TRUE(jce_fs_host_create_directory(out_dir));
    TEST_ASSERT_TRUE(jce_fs_host_write_all(obj_path, obj_text,
                                          (uint64_t)strlen(obj_text)));
    snprintf(scene_json, sizeof(scene_json),
             "{ \"entities\": [ { \"meshPath\": \"%s\" } ] }", obj_path);
    TEST_ASSERT_TRUE(jce_fs_host_write_all(scene_path, scene_json,
                                          (uint64_t)strlen(scene_json)));

    scene_files[0] = scene_path;

    JceBundlePackOptions opts;
    init_single_file_opts(&opts, scene_path, out_dir, scene_files);

    TEST_ASSERT_EQUAL_INT(0, jce_bundle_pack_run(&opts, log_sink, NULL));
    TEST_ASSERT_EQUAL_INT(0, g_error_count);
    TEST_ASSERT_TRUE(g_warning_count > 0);
    TEST_ASSERT_TRUE(jce_fs_host_exists_file(bundle_path));
}

static void test_single_file_missing_asset_fails_without_half_bundle(void)
{
    char scene_path[1024];
    char out_dir[1024];
    char bundle_path[1024];
    char sidecar_path[1024];
    const char *scene_files[1];
    const char *scene_json =
        "{"
        "  \"entities\": ["
        "    { \"mesh\": { \"meshPath\": \"models/missing.obj\" } }"
        "  ]"
        "}";

    join_path(scene_path, sizeof(scene_path), "showcase.scene");
    join_path(out_dir, sizeof(out_dir), "out");
    join_path(bundle_path, sizeof(bundle_path), "out/showcase.jbundle");
    join_path(sidecar_path, sizeof(sidecar_path), "out/showcase.jbundle.json");

    TEST_ASSERT_TRUE(jce_fs_host_create_directory(out_dir));
    TEST_ASSERT_TRUE(jce_fs_host_write_all(scene_path, scene_json,
                                          (uint64_t)strlen(scene_json)));

    scene_files[0] = scene_path;

    JceBundlePackOptions opts;
    init_single_file_opts(&opts, scene_path, out_dir, scene_files);

    TEST_ASSERT_NOT_EQUAL(0, jce_bundle_pack_run(&opts, log_sink, NULL));
    TEST_ASSERT_TRUE(g_error_count > 0);
    TEST_ASSERT_FALSE(jce_fs_host_exists_file(bundle_path));
    TEST_ASSERT_FALSE(jce_fs_host_exists_file(sidecar_path));
}

/* ── Encrypted bundle: pack → mount with the process key → read ───────── */

static void test_single_file_encrypted_pack_mount_read(void)
{
    static const uint8_t key[32] = {
        0xA0,0xA1,0xA2,0xA3,0xA4,0xA5,0xA6,0xA7,
        0xA8,0xA9,0xAA,0xAB,0xAC,0xAD,0xAE,0xAF,
        0xB0,0xB1,0xB2,0xB3,0xB4,0xB5,0xB6,0xB7,
        0xB8,0xB9,0xBA,0xBB,0xBC,0xBD,0xBE,0xBF,
    };

    char scene_path[1024];
    char out_dir[1024];
    char bundle_path[1024];
    const char *scene_files[1];
    const char *scene_json = "{ \"entities\": [] }";

    join_path(scene_path, sizeof(scene_path), "locked.scene");
    join_path(out_dir, sizeof(out_dir), "out");
    join_path(bundle_path, sizeof(bundle_path), "out/locked.jbundle");

    TEST_ASSERT_TRUE(jce_fs_host_create_directory(out_dir));
    TEST_ASSERT_TRUE(jce_fs_host_write_all(scene_path, scene_json,
                                          (uint64_t)strlen(scene_json)));

    scene_files[0] = scene_path;

    JceBundlePackOptions opts;
    init_single_file_opts(&opts, scene_path, out_dir, scene_files);
    opts.encrypt        = true;
    opts.encryption_key = key;

    TEST_ASSERT_EQUAL_INT(0, jce_bundle_pack_run(&opts, log_sink, NULL));
    TEST_ASSERT_EQUAL_INT(0, g_error_count);
    TEST_ASSERT_TRUE(jce_fs_host_exists_file(bundle_path));

    /* Secure bundles expose neither paths nor payloads without the key. */
    {
        JceArchive *archive = jce_archive_open_file(bundle_path);
        TEST_ASSERT_NOT_NULL(archive);
        TEST_ASSERT_TRUE(jce_archive_is_secure(archive));
        TEST_ASSERT_TRUE(jce_archive_is_authenticated(archive));
        TEST_ASSERT_EQUAL_INT(JCE_ARCHIVE_AUTH_UNAVAILABLE,
                              jce_archive_auth_status(archive));
        for (uint32_t i = 0; i < jce_archive_count(archive); ++i)
            TEST_ASSERT_NULL(jce_archive_debug_path(archive, i));
        TEST_ASSERT_NULL(jce_archive_find(archive, "locked.scene"));
        jce_archive_close(archive);

        JcePakArchive *pak = jce_pak_open_file(bundle_path);
        TEST_ASSERT_NOT_NULL(pak);
        const JcePakAsset *a = jce_pak_find(pak, "locked.scene");
        TEST_ASSERT_NULL(a);
        jce_pak_close(pak);
    }

    /* With the process key installed (the runtime boot path), the bundle
     * opens and the scene reads back as authored. */
    jce_archive_set_process_key(key);
    {
        JceArchive *archive = jce_archive_open_file(bundle_path);
        TEST_ASSERT_NOT_NULL(archive);
        TEST_ASSERT_EQUAL_INT(JCE_ARCHIVE_AUTH_VALID,
                              jce_archive_auth_status(archive));
        TEST_ASSERT_NOT_NULL(jce_archive_find(archive, "locked.scene"));
        jce_archive_close(archive);

        JceFileSystem *fs = jce_fs_create();
        TEST_ASSERT_NOT_NULL(fs);
        JceBundleFile *bf = jce_bundle_file_open(fs, bundle_path, NULL);
        TEST_ASSERT_NOT_NULL(bf);
        TEST_ASSERT_EQUAL_STRING("locked.scene",
                                 jce_bundle_file_scene_path(bf));
        jce_bundle_file_close(bf);
        jce_fs_destroy(fs);

        JcePakArchive *pak = jce_pak_open_file(bundle_path);
        TEST_ASSERT_NOT_NULL(pak);
        const JcePakAsset *a = jce_pak_find(pak, "locked.scene");
        TEST_ASSERT_NOT_NULL(a);
        TEST_ASSERT_EQUAL_UINT64((uint64_t)strlen(scene_json),
                                 a->original_size);
        char tmp[256];
        TEST_ASSERT_EQUAL_size_t(strlen(scene_json),
            jce_pak_decompress(a, tmp, sizeof(tmp)));
        TEST_ASSERT_EQUAL_MEMORY(scene_json, tmp, strlen(scene_json));
        jce_pak_close(pak);
    }
    jce_archive_set_process_key(NULL);
}

/* ── Completeness: nested descriptors + convention sidecars + i18n ────── */

static void write_text(const char *leaf, const char *text)
{
    char p[1024];
    join_path(p, sizeof(p), leaf);
    TEST_ASSERT_TRUE(jce_fs_host_write_all(p, text, (uint64_t)strlen(text)));
}

static void make_dir(const char *leaf)
{
    char p[1024];
    join_path(p, sizeof(p), leaf);
    TEST_ASSERT_TRUE(jce_fs_host_create_directory(p));
}

static void test_single_file_nested_descriptors_and_sidecars(void)
{
    char scene_path[1024];
    char out_dir[1024];
    char sidecar_path[1024];
    const char *scene_files[1];

    make_dir("mats");
    make_dir("fx");
    make_dir("maps");
    make_dir("models");
    make_dir("anim");
    make_dir("tex");
    make_dir("i18n");
    make_dir("out");

    /* Scene: material + particles + tilemap + skeletal animator (+SM). */
    write_text("demo.scene.json",
        "{ \"entities\": [ { \"components\": ["
        "  { \"type\": \"MeshRenderer\", \"materialPath\": \"mats/m.mat.json\" },"
        "  { \"type\": \"ParticleEmitter\", \"assetPath\": \"fx/p.particles.json\" },"
        "  { \"type\": \"Terrain\","
        "    \"layerNormalPath0\": \"tex/terrain_n.png\","
        "    \"layerMaskPath0\": \"tex/terrain_mask.png\" },"
        "  { \"type\": \"Tilemap\", \"properties\": {"
        "      \"tilemapPath\": \"maps/t.tilemap.json\" } },"
        "  { \"type\": \"SkeletalAnimator\","
        "    \"skeletonPath\": \"models/hero.glb\","
        "    \"stateMachine\": \"anim/loco.anim_sm.json\" }"
        "] } ] }");

    /* Material: one descriptor-relative ref, one root-relative ref. */
    write_text("mats/m.mat.json",
        "{ \"properties\": {"
        "   \"albedoMap\": \"../tex/a.png\","
        "   \"normalMap\": \"tex/n.png\""
        "} }");
    write_text("tex/a.png", "PNGa");
    write_text("tex/n.png", "PNGn");
    write_text("tex/terrain_n.png", "PNGtn");
    write_text("tex/terrain_mask.png", "PNGtm");

    /* Particle descriptor: contextual \"texture\" key. */
    write_text("fx/p.particles.json",
        "{ \"emitRate\": 24, \"lifetimeMin\": 0.5,"
        "  \"texture\": \"tex/spark.png\" }");
    write_text("tex/spark.png", "PNGs");

    /* Tilemap → tileset → atlas image chain. */
    write_text("maps/t.tilemap.json",
        "{ \"w\": 2, \"h\": 1, \"cells\": [1, 0],"
        "  \"sprites\": \"maps/ts.sprites.json\" }");
    write_text("maps/ts.sprites.json",
        "{ \"source\": \"tex/tiles.png\", \"sourceW\": 32, \"sourceH\": 32,"
        "  \"rects\": [ { \"x\": 0, \"y\": 0, \"w\": 16, \"h\": 16 } ] }");
    write_text("tex/tiles.png", "PNGt");

    /* Skeleton + convention sidecars + anim state machine. */
    write_text("models/hero.glb", "GLB0");
    write_text("models/hero.glb.anim.json",
        "{ \"Run\": [ { \"time\": 0.25, \"name\": \"footstep\" } ] }");
    write_text("models/hero.glb.jcol", "JCOL");
    write_text("anim/loco.anim_sm.json",
        "{ \"params\": [ { \"name\": \"Speed\", \"type\": \"float\" } ],"
        "  \"states\": [ { \"name\": \"Idle\", \"clip\": \"Idle\" } ] }");

    /* Scene navmesh sidecar (same basename) + game L10n tables. */
    write_text("demo.navmesh.bin", "NAVM");
    write_text("i18n/en.json",    "{ \"hello\": \"Hello\" }");
    write_text("i18n/zh_cn.json", "{ \"hello\": \"\\u4f60\\u597d\" }");

    join_path(scene_path, sizeof(scene_path), "demo.scene.json");
    join_path(out_dir, sizeof(out_dir), "out");
    join_path(sidecar_path, sizeof(sidecar_path), "out/demo.jbundle.json");
    scene_files[0] = scene_path;

    JceBundlePackOptions opts;
    init_single_file_opts(&opts, scene_path, out_dir, scene_files);

    TEST_ASSERT_EQUAL_INT(0, jce_bundle_pack_run(&opts, log_sink, NULL));
    TEST_ASSERT_EQUAL_INT(0, g_error_count);
    TEST_ASSERT_TRUE(jce_fs_host_exists_file(sidecar_path));

    uint64_t n = 0;
    void *buf = jce_fs_host_read_all(sidecar_path, &n);
    TEST_ASSERT_NOT_NULL(buf);
    const char *m = (const char *)buf;

    /* Direct component refs. */
    TEST_ASSERT_NOT_NULL(strstr(m, "mats/m.mat.json"));
    TEST_ASSERT_NOT_NULL(strstr(m, "fx/p.particles.json"));
    TEST_ASSERT_NOT_NULL(strstr(m, "maps/t.tilemap.json"));
    TEST_ASSERT_NOT_NULL(strstr(m, "models/hero.glb"));
    TEST_ASSERT_NOT_NULL(strstr(m, "anim/loco.anim_sm.json"));
    /* Manifests expose only the canonical address used by runtime lookup. */
    TEST_ASSERT_NOT_NULL(strstr(m, "tex/a.png"));
    TEST_ASSERT_NOT_NULL(strstr(m, "tex/n.png"));
    TEST_ASSERT_NOT_NULL(strstr(m, "tex/terrain_n.png"));
    TEST_ASSERT_NOT_NULL(strstr(m, "tex/terrain_mask.png"));
    /* Nested: particles texture, tileset chain. */
    TEST_ASSERT_NOT_NULL(strstr(m, "tex/spark.png"));
    TEST_ASSERT_NOT_NULL(strstr(m, "maps/ts.sprites.json"));
    TEST_ASSERT_NOT_NULL(strstr(m, "tex/tiles.png"));
    /* Convention sidecars. */
    TEST_ASSERT_NOT_NULL(strstr(m, "models/hero.glb.anim.json"));
    TEST_ASSERT_NOT_NULL(strstr(m, "models/hero.glb.jcol"));
    TEST_ASSERT_NOT_NULL(strstr(m, "demo.navmesh.bin"));
    /* Localization tables. */
    TEST_ASSERT_NOT_NULL(strstr(m, "i18n/en.json"));
    TEST_ASSERT_NOT_NULL(strstr(m, "i18n/zh_cn.json"));

    jce_fs_buffer_free(buf);
}

static void test_single_file_explicit_dependencies_and_project_roots(void)
{
    char scene_path[1024];
    char out_dir[1024];
    char manifest_path[1024];
    char graph_path[1024];
    const char *scene_files[1];

    make_dir("scripts");
    make_dir("audio");
    make_dir("config");
    make_dir("out");
    write_text("deps.scene",
        "{ \"entities\": [ { \"scriptPath\": \"scripts/director.lua\" } ] }");
    write_text("scripts/director.lua", "return {}\n");
    write_text("audio/thunder.mp3", "MP3");
    write_text("config/runtime.json", "{ \"quality\": \"test\" }");
    write_text("scripts/director.lua.deps.json",
        "{"
        " \"contract\": { \"name\": \"jce.bundle.dependencies\","
        "   \"major\": 1, \"minor\": 0 },"
        " \"assets\": [\"audio/thunder.mp3\"],"
        " \"optional_assets\": [\"audio/not-installed.ogg\"],"
        " \"labels\": [\"runtime\"]"
        "}");
    write_text("bundle_roots.json",
        "{"
        " \"contract\": { \"name\": \"jce.bundle.dependencies\","
        "   \"major\": 1, \"minor\": 0 },"
        " \"assets\": ["
        "   { \"path\": \"config/runtime.json\","
        "     \"bundle\": \"force-shared\" }"
        " ]"
        "}");

    join_path(scene_path, sizeof(scene_path), "deps.scene");
    join_path(out_dir, sizeof(out_dir), "out");
    join_path(manifest_path, sizeof(manifest_path), "out/deps.jbundle.json");
    join_path(graph_path, sizeof(graph_path), "out/bundle_graph.json");
    scene_files[0] = scene_path;

    JceBundlePackOptions opts;
    init_single_file_opts(&opts, scene_path, out_dir, scene_files);

    TEST_ASSERT_EQUAL_INT(0, jce_bundle_pack_run(&opts, log_sink, NULL));
    TEST_ASSERT_EQUAL_INT(0, g_error_count);
    TEST_ASSERT_TRUE(g_warning_count > 0);

    uint64_t n = 0;
    void *buf = jce_fs_host_read_all(manifest_path, &n);
    TEST_ASSERT_NOT_NULL(buf);
    TEST_ASSERT_NOT_NULL(strstr((const char *)buf, "audio/thunder.mp3"));
    TEST_ASSERT_NOT_NULL(strstr((const char *)buf, "config/runtime.json"));
    TEST_ASSERT_NULL(strstr((const char *)buf, ".deps.json"));
    TEST_ASSERT_NULL(strstr((const char *)buf, "audio/not-installed.ogg"));

    cJSON *manifest = cJSON_ParseWithLength((const char *)buf, (size_t)n);
    TEST_ASSERT_NOT_NULL(manifest);
    const cJSON *assets = cJSON_GetObjectItemCaseSensitive(manifest, "assets");
    const cJSON *scene = find_asset_record(assets, "path", "deps.scene");
    const cJSON *script = find_asset_record(
        assets, "path", "scripts/director.lua");
    TEST_ASSERT_NOT_NULL(scene);
    TEST_ASSERT_NOT_NULL(script);

    const cJSON *scene_deps = cJSON_GetObjectItemCaseSensitive(
        scene, "dependencies");
    const cJSON *script_dep = find_dependency_record(
        scene_deps, "scripts/director.lua");
    const cJSON *root_dep = find_dependency_record(
        scene_deps, "config/runtime.json");
    TEST_ASSERT_NOT_NULL(script_dep);
    TEST_ASSERT_NOT_NULL(root_dep);
    TEST_ASSERT_EQUAL_STRING("scene",
        cJSON_GetObjectItemCaseSensitive(script_dep, "origin")->valuestring);
    TEST_ASSERT_EQUAL_STRING("project_root",
        cJSON_GetObjectItemCaseSensitive(root_dep, "origin")->valuestring);

    const cJSON *script_deps = cJSON_GetObjectItemCaseSensitive(
        script, "dependencies");
    const cJSON *audio_dep = find_dependency_record(
        script_deps, "audio/thunder.mp3");
    TEST_ASSERT_NOT_NULL(audio_dep);
    TEST_ASSERT_EQUAL_STRING("dependency_document",
        cJSON_GetObjectItemCaseSensitive(audio_dep, "origin")->valuestring);
    cJSON_Delete(manifest);
    jce_fs_buffer_free(buf);

    uint64_t graph_size = 0;
    void *graph_buf = jce_fs_host_read_all(graph_path, &graph_size);
    TEST_ASSERT_NOT_NULL(graph_buf);
    cJSON *graph = cJSON_ParseWithLength(
        (const char *)graph_buf, (size_t)graph_size);
    TEST_ASSERT_NOT_NULL(graph);
    const cJSON *graph_assets = cJSON_GetObjectItemCaseSensitive(
        graph, "assets");
    const cJSON *graph_script = find_asset_record(
        graph_assets, "address", "scripts/director.lua");
    TEST_ASSERT_NOT_NULL(graph_script);
    TEST_ASSERT_NOT_NULL(find_dependency_record(
        cJSON_GetObjectItemCaseSensitive(graph_script, "dependencies"),
        "audio/thunder.mp3"));
    cJSON_Delete(graph);
    jce_fs_buffer_free(graph_buf);
}

static void test_single_file_malformed_dependency_document_fails(void)
{
    char scene_path[1024];
    char out_dir[1024];
    char bundle_path[1024];
    const char *scene_files[1];

    make_dir("scripts");
    make_dir("out");
    write_text("invalid_deps.scene",
        "{ \"entities\": [ { \"scriptPath\": \"scripts/bad.lua\" } ] }");
    write_text("scripts/bad.lua", "return {}\n");
    write_text("scripts/bad.lua.deps.json",
        "{ \"contract\": { \"name\": \"jce.bundle\","
        "  \"major\": 1, \"minor\": 0 }, \"assets\": [] }");

    join_path(scene_path, sizeof(scene_path), "invalid_deps.scene");
    join_path(out_dir, sizeof(out_dir), "out");
    join_path(bundle_path, sizeof(bundle_path), "out/invalid_deps.jbundle");
    scene_files[0] = scene_path;

    JceBundlePackOptions opts;
    init_single_file_opts(&opts, scene_path, out_dir, scene_files);

    TEST_ASSERT_NOT_EQUAL(0, jce_bundle_pack_run(&opts, log_sink, NULL));
    TEST_ASSERT_TRUE(g_error_count > 0);
    TEST_ASSERT_FALSE(jce_fs_host_exists_file(bundle_path));
}

static void test_single_file_missing_explicit_dependency_fails(void)
{
    char scene_path[1024];
    char out_dir[1024];
    char bundle_path[1024];
    const char *scene_files[1];

    make_dir("scripts");
    make_dir("out");
    write_text("missing_deps.scene",
        "{ \"entities\": [ { \"scriptPath\": \"scripts/missing.lua\" } ] }");
    write_text("scripts/missing.lua", "return {}\n");
    write_text("scripts/missing.lua.deps.json",
        "{"
        " \"contract\": { \"name\": \"jce.bundle.dependencies\","
        "   \"major\": 1, \"minor\": 0 },"
        " \"assets\": [\"audio/required-but-missing.ogg\"]"
        "}");

    join_path(scene_path, sizeof(scene_path), "missing_deps.scene");
    join_path(out_dir, sizeof(out_dir), "out");
    join_path(bundle_path, sizeof(bundle_path), "out/missing_deps.jbundle");
    scene_files[0] = scene_path;

    JceBundlePackOptions opts;
    init_single_file_opts(&opts, scene_path, out_dir, scene_files);

    TEST_ASSERT_NOT_EQUAL(0, jce_bundle_pack_run(&opts, log_sink, NULL));
    TEST_ASSERT_TRUE(g_error_count > 0);
    TEST_ASSERT_FALSE(jce_fs_host_exists_file(bundle_path));
    TEST_ASSERT_NOT_NULL(strstr(g_last_error,
        "missing_deps.scene --scene--> scripts/missing.lua"
        " --dependency_document--> audio/required-but-missing.ogg"));
}

static void test_single_file_rejects_canonical_address_collision(void)
{
    char scene_path[1024];
    char out_dir[1024];
    char bundle_path[1024];
    const char *scene_files[1];

    make_dir("tex");
    make_dir("out");
    write_text("tex/a.png", "PNG");
    write_text("collision.scene",
        "{ \"entities\": ["
        " { \"texturePath\": \"tex/a.png\" },"
        " { \"texturePath\": \"tex/../tex/a.png\" }"
        "] }");

    join_path(scene_path, sizeof(scene_path), "collision.scene");
    join_path(out_dir, sizeof(out_dir), "out");
    join_path(bundle_path, sizeof(bundle_path), "out/collision.jbundle");
    scene_files[0] = scene_path;

    JceBundlePackOptions opts;
    init_single_file_opts(&opts, scene_path, out_dir, scene_files);

    TEST_ASSERT_NOT_EQUAL(0, jce_bundle_pack_run(&opts, log_sink, NULL));
    TEST_ASSERT_NOT_NULL(strstr(g_last_error, "canonical address collision"));
    TEST_ASSERT_FALSE(jce_fs_host_exists_file(bundle_path));
}

/* 1x1 opaque red PNG, RGBA8, all chunk CRCs valid.  Small enough to inline,
 * real enough that the texture cooker actually decodes and re-encodes it. */
static const uint8_t k_red_png[] = {
    0x89, 0x50, 0x4e, 0x47, 0x0d, 0x0a, 0x1a, 0x0a,
    0x00, 0x00, 0x00, 0x0d, 0x49, 0x48, 0x44, 0x52,
    0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x01,
    0x08, 0x06, 0x00, 0x00, 0x00, 0x1f, 0x15, 0xc4,
    0x89, 0x00, 0x00, 0x00, 0x0d, 0x49, 0x44, 0x41,
    0x54, 0x08, 0xd7, 0x63, 0xf8, 0xcf, 0xc0, 0xf0,
    0x1f, 0x00, 0x05, 0x00, 0x01, 0xff, 0x72, 0x9c,
    0x52, 0x67, 0x00, 0x00, 0x00, 0x00, 0x49, 0x45,
    0x4e, 0x44, 0xae, 0x42, 0x60, 0x82
};

/* A BC request for a 1x1 fallback/UI texture must retain usable RGBA.
 * Both archive and memory/VFS consumers then accept the SAME cooked bytes. */
static void test_small_bc_texture_keeps_pixels_and_memory_decode(void)
{
    JceCookOptions opts = JCE_COOK_DEFAULT;
    opts.texture_format = JCEASSET_TEXFMT_BC7;
    opts.compression_level = 0;
    JceCookResult result = jce_cook_texture(k_red_png, sizeof k_red_png, &opts);
    TEST_ASSERT_TRUE_MESSAGE(result.success, result.error);
    JceAssetView view;
    TEST_ASSERT_TRUE(jce_asset_open(&view, result.data, result.size));
    const JceAssetChunkEntry *chunk = jce_asset_find_chunk(&view, JCEASSET_CHUNK_TEX_INFO);
    TEST_ASSERT_NOT_NULL(chunk);
    JceAssetTexInfo info;
    TEST_ASSERT_TRUE(jce_asset_chunk_data(&view, chunk, &info, sizeof info) >= sizeof info);
    TEST_ASSERT_EQUAL_UINT32(JCEASSET_TEXFMT_RGBA8, info.format);
    TEST_ASSERT_EQUAL_UINT32(1, info.width);
    TEST_ASSERT_EQUAL_UINT32(1, info.height);
    JceTextureCpu *cpu = jce_texture_decode_cpu_mem(result.data, result.size, JCE_TEX_CLAMP);
    TEST_ASSERT_NOT_NULL(cpu);
    jce_texture_cpu_free(cpu);
    uint8_t *pixels = NULL; uint32_t w=0,h=0;
    TEST_ASSERT_TRUE(jce_texture_decode_cooked_rgba8(result.data, result.size, &pixels, &w, &h));
    TEST_ASSERT_EQUAL_UINT8(255, pixels[0]);
    TEST_ASSERT_EQUAL_UINT8(0, pixels[1]);
    TEST_ASSERT_EQUAL_UINT8(255, pixels[3]);
    jce_free(pixels);
    jce_cook_result_free(&result);
}

static void write_bytes(const char *leaf, const void *data, size_t n)
{
    char p[1024];
    join_path(p, sizeof(p), leaf);
    TEST_ASSERT_TRUE(jce_fs_host_write_all(p, data, (uint64_t)n));
}

/* Cover the PARALLEL cook phase (>= 2 cookable assets), which nothing else in
 * this file reaches — every other test packs without cook_assets, and the
 * JCE_PACK_COOK harness below is env-gated and skipped in CI.
 *
 * That phase runs on a pool the packer creates for itself.  It used to borrow
 * jce_thread_pool_shared(), which was wrong twice over: the editor calls
 * jce_bundle_pack_run on its own build thread, and an unregistered thread's
 * enkiTS submissions land in thread slot 0 — the frame loop's single-producer
 * pipe.  So this test's real job is to keep the parallel path exercised at all,
 * on every run, rather than only when someone sets an environment variable. */
static void test_parallel_cook_of_multiple_textures(void)
{
    char scene_path[1024];
    char out_dir[1024];
    char bundle_path[1024];
    char manifest_path[1024];
    const char *scene_files[1];

    make_dir("scripts");
    make_dir("textures");
    make_dir("out");

    write_text("cook2.scene",
        "{ \"entities\": [ { \"scriptPath\": \"scripts/looks.lua\" } ] }");
    write_text("scripts/looks.lua", "return {}\n");
    write_bytes("textures/a.png", k_red_png, sizeof(k_red_png));
    write_bytes("textures/b.png", k_red_png, sizeof(k_red_png));
    write_text("scripts/looks.lua.deps.json",
        "{"
        " \"contract\": { \"name\": \"jce.bundle.dependencies\","
        "   \"major\": 1, \"minor\": 0 },"
        " \"assets\": [\"textures/a.png\", \"textures/b.png\"]"
        "}");

    join_path(scene_path, sizeof(scene_path), "cook2.scene");
    join_path(out_dir, sizeof(out_dir), "out");
    join_path(bundle_path, sizeof(bundle_path), "out/cook2.jbundle");
    join_path(manifest_path, sizeof(manifest_path), "out/cook2.jbundle.json");
    scene_files[0] = scene_path;

    JceBundlePackOptions opts;
    init_single_file_opts(&opts, scene_path, out_dir, scene_files);
    opts.cook_assets     = true;
    opts.target_platform = 0;      /* JCE_COOK_PLATFORM_WINDOWS */

    TEST_ASSERT_EQUAL_INT(0, jce_bundle_pack_run(&opts, log_sink, NULL));
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, g_error_count, g_last_error);
    TEST_ASSERT_TRUE(jce_fs_host_exists_file(bundle_path));

    /* Both textures survived the parallel phase — a cook job that silently
     * dropped its output would still leave a valid bundle behind. */
    uint64_t n = 0;
    void *buf = jce_fs_host_read_all(manifest_path, &n);
    TEST_ASSERT_NOT_NULL(buf);
    TEST_ASSERT_NOT_NULL(strstr((const char *)buf, "textures/a.png"));
    TEST_ASSERT_NOT_NULL(strstr((const char *)buf, "textures/b.png"));
    jce_fs_buffer_free(buf);
}

/* ── Manual harness: pack real scenes named via environment ───────────────
 * Set JCE_PACK_SCENES (';'-separated scene paths), JCE_PACK_ROOT (resource
 * root) and JCE_PACK_OUT (output dir) to run a real pack through the test
 * binary.  Ignored (skipped) when the variables are absent, so CI is
 * unaffected. */
static void test_pack_env_scenes(void)
{
    const char *scenes = getenv("JCE_PACK_SCENES");
    const char *root   = getenv("JCE_PACK_ROOT");
    const char *out    = getenv("JCE_PACK_OUT");
    if (!scenes || !root || !out) {
        TEST_IGNORE_MESSAGE("JCE_PACK_SCENES/JCE_PACK_ROOT/JCE_PACK_OUT unset");
        return;
    }

    static char buf[4096];
    snprintf(buf, sizeof(buf), "%s", scenes);
    const char *files[16];
    size_t nf = 0;
    char *tok = buf;
    while (tok && *tok && nf < 16) {
        char *semi = strchr(tok, ';');
        if (semi) *semi = '\0';
        if (*tok) files[nf++] = tok;
        tok = semi ? semi + 1 : NULL;
    }
    TEST_ASSERT_TRUE(nf > 0);

    JceBundlePackOptions opts;
    memset(&opts, 0, sizeof(opts));
    opts.scenes_dir       = root;
    opts.resource_root    = root;
    opts.out_dir          = out;
    opts.scene_files      = files;
    opts.scene_file_count = nf;
    opts.zstd_level       = 1;
    /* Opt in to the full cook pipeline (texture BC/ASTC + meshopt-GLB) so
     * this harness exercises the real build path; JCE_PACK_COOK gates it. */
    opts.cook_assets      = getenv("JCE_PACK_COOK") != NULL;
    opts.target_platform  = 0; /* JCE_COOK_PLATFORM_WINDOWS */

    const uint64_t t0 = jce_time_perf_counter();
    int rc = jce_bundle_pack_run(&opts, log_sink, NULL);
    const uint64_t t1 = jce_time_perf_counter();
    const double secs = jce_time_perf_to_seconds(t0, t1);
    printf("[env-pack] rc=%d errors=%d warnings=%d scenes=%zu cook=%d time=%.2fs\n",
           rc, g_error_count, g_warning_count, nf,
           (int)opts.cook_assets, secs);
}

/* A cooked .jceasset texture (block-compressed) must decode back to RGBA8
 * via the engine helper the editor uses to preview bundle/PAK textures.
 * Point JCE_COOKED_TEX at a .jceasset produced by `jce_cook ... --texfmt bc3
 * --mipmaps`. */
static void test_cooked_texture_decodes_to_rgba(void)
{
    const char *p = getenv("JCE_COOKED_TEX");
    if (!p) {
        TEST_IGNORE_MESSAGE("JCE_COOKED_TEX unset");
        return;
    }
    uint64_t n = 0;
    void *buf = jce_fs_host_read_all(p, &n);
    TEST_ASSERT_NOT_NULL(buf);

    uint8_t *rgba = NULL;
    uint32_t w = 0, h = 0;
    bool ok = jce_texture_decode_cooked_rgba8(buf, (size_t)n, &rgba, &w, &h);
    printf("[cooked-decode] ok=%d %ux%u\n", (int)ok, w, h);
    jce_fs_buffer_free(buf);

    TEST_ASSERT_TRUE(ok);
    TEST_ASSERT_TRUE(w > 0 && h > 0);
    TEST_ASSERT_NOT_NULL(rgba);
    /* Not all-zero (a decode that silently produced a blank buffer). */
    int nonzero = 0;
    for (uint32_t i = 0; i < w * h * 4u && !nonzero; ++i)
        if (rgba[i]) nonzero = 1;
    TEST_ASSERT_TRUE(nonzero);
    jce_free(rgba);
}

/* ── Every script language reaches the SHIPPED archive ────────────────── *
 *
 * The failure this exists for is invisible in the editor: it keeps running a
 * .py from loose files while the packaged build ships without it, or ships it
 * labelled "binary" so no tooling can tell it is code.  Both halves are
 * asserted, and the archive half matters most — a language can be
 * cookable-in-theory (manifest says "script") and still absent from the pak.
 */
static void test_every_script_language_reaches_the_packaged_bundle(void)
{
    /* `address` is `vpath` after jce_archive_normalize_path, which lowercases
     * — resource identity is case-insensitive.  The Java files are authored
     * with the capital their language requires, so this also proves the
     * extension match survives the case fold end to end. */
    static const struct {
        const char *vpath;
        const char *address;
        const char *body;
        const char *representation;
    } k_scripts[] = {
        { "scripts/bob.lua",      "scripts/bob.lua",
          "return {}\n",                  "lua.source"    },
        { "scripts/turret.py",    "scripts/turret.py",
          "def on_start(e):\n    pass\n", "python.source" },
        { "scripts/Turret.java",  "scripts/turret.java",
          "class Turret {}\n",            "java.source"   },
        { "scripts/Turret.class", "scripts/turret.class",
          "CAFEBABE-not-really\n",        "java.class"    },
    };
    const size_t k_count = sizeof(k_scripts) / sizeof(k_scripts[0]);

    char scene_path[1024];
    char out_dir[1024];
    char bundle_path[1024];
    char manifest_path[1024];
    const char *scene_files[1];

    make_dir("scripts");
    make_dir("out");
    write_text("langs.scene",
        "{ \"entities\": ["
        "  { \"scriptPath\": \"scripts/bob.lua\" },"
        "  { \"scriptPath\": \"scripts/turret.py\" },"
        "  { \"scriptPath\": \"scripts/Turret.java\" },"
        "  { \"scriptPath\": \"scripts/Turret.class\" }"
        "] }");
    for (size_t i = 0; i < k_count; ++i)
        write_text(k_scripts[i].vpath, k_scripts[i].body);

    join_path(scene_path, sizeof(scene_path), "langs.scene");
    join_path(out_dir, sizeof(out_dir), "out");
    join_path(bundle_path, sizeof(bundle_path), "out/langs.jbundle");
    join_path(manifest_path, sizeof(manifest_path), "out/langs.jbundle.json");
    scene_files[0] = scene_path;

    JceBundlePackOptions opts;
    init_single_file_opts(&opts, scene_path, out_dir, scene_files);

    TEST_ASSERT_EQUAL_INT(0, jce_bundle_pack_run(&opts, log_sink, NULL));
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, g_error_count, g_last_error);

    /* 1. The manifest calls each one a script, in its own language. */
    uint64_t n = 0;
    void *buf = jce_fs_host_read_all(manifest_path, &n);
    TEST_ASSERT_NOT_NULL(buf);
    cJSON *manifest = cJSON_ParseWithLength((const char *)buf, (size_t)n);
    TEST_ASSERT_NOT_NULL(manifest);
    const cJSON *assets = cJSON_GetObjectItemCaseSensitive(manifest, "assets");
    for (size_t i = 0; i < k_count; ++i) {
        const cJSON *rec = find_asset_record(assets, "path",
                                             k_scripts[i].address);
        TEST_ASSERT_NOT_NULL_MESSAGE(rec, k_scripts[i].address);
        TEST_ASSERT_EQUAL_STRING_MESSAGE("script",
            cJSON_GetObjectItemCaseSensitive(rec, "type")->valuestring,
            k_scripts[i].address);
        TEST_ASSERT_EQUAL_STRING_MESSAGE(k_scripts[i].representation,
            cJSON_GetObjectItemCaseSensitive(rec, "representation")->valuestring,
            k_scripts[i].address);
    }
    cJSON_Delete(manifest);
    jce_fs_buffer_free(buf);

    /* 2. And the BYTES are really in the archive a shipped game opens.  The
     *    manifest is a description; this is the thing that runs. */
    JcePakArchive *pak = jce_pak_open_file(bundle_path);
    TEST_ASSERT_NOT_NULL(pak);
    for (size_t i = 0; i < k_count; ++i) {
        const JcePakAsset *a = jce_pak_find(pak, k_scripts[i].address);
        TEST_ASSERT_NOT_NULL_MESSAGE(a, k_scripts[i].address);
        const size_t want = strlen(k_scripts[i].body);
        TEST_ASSERT_EQUAL_UINT64_MESSAGE((uint64_t)want, a->original_size,
                                         k_scripts[i].address);
        char tmp[256];
        TEST_ASSERT_EQUAL_size_t_MESSAGE(want,
            jce_pak_decompress(a, tmp, sizeof(tmp)), k_scripts[i].address);
        TEST_ASSERT_EQUAL_MEMORY_MESSAGE(k_scripts[i].body, tmp, want,
                                         k_scripts[i].address);
    }
    jce_pak_close(pak);
}

/* Synthetic shader bytes test dependency transport, not shader/GPU execution. */
static bool test_shader_fallback(const char *path, char *out, size_t capacity, void *user)
{
    if (strcmp(path, "shaders/stock_dx11.bin") != 0) return false;
    const int written = snprintf(out, capacity, "%s", (const char *)user);
    return written >= 0 && (size_t)written < capacity;
}

static void test_shader_alternative_source_and_unknown_required(void)
{
    char scene[1024], out_dir[1024], material_dir[1024], material[1024], shader[1024], graph[1024];
    join_path(scene, sizeof(scene), "shader.scene.json");
    join_path(out_dir, sizeof(out_dir), "out_shader");
    join_path(material_dir, sizeof(material_dir), "materials");
    join_path(material, sizeof(material), "materials/custom.mat.json");
    join_path(shader, sizeof(shader), "provider_stock.bin");
    join_path(graph, sizeof(graph), "out_shader/bundle_graph.json");
    TEST_ASSERT_TRUE(jce_fs_host_create_directory(material_dir));
    const char *scene_json = "{\"entities\":[{\"materialPath\":\"materials/custom.mat.json\"}]}";
    const char *descriptor = "{\"customProgramFs\":\"shaders/stock.bin\"}";
    TEST_ASSERT_TRUE(jce_fs_host_write_all(scene, scene_json, (uint64_t)strlen(scene_json)));
    TEST_ASSERT_TRUE(jce_fs_host_write_all(material, descriptor, (uint64_t)strlen(descriptor)));
    TEST_ASSERT_TRUE(jce_fs_host_write_all(shader, "SYNTHETIC", 9));
    const char *scenes[1] = {scene};
    JceBundlePackOptions opts;
    init_single_file_opts(&opts, scene, out_dir, scenes);
    opts.resolve_fn = test_shader_fallback; opts.resolve_user = shader;
    /* A selected project policy must preserve the caller's shader resolver. */
    char policy[1024];
    join_path(policy, sizeof(policy), "Settings/RenderPipeline.rp.json");
    TEST_ASSERT_TRUE(jce_fs_host_write_all(policy, "{}", 2));
    opts.project_root = g_root;
    TEST_ASSERT_EQUAL_INT(0, jce_bundle_pack_run(&opts, log_sink, NULL));
    uint64_t size = 0; void *data = jce_fs_host_read_all(graph, &size);
    TEST_ASSERT_NOT_NULL(data);
    TEST_ASSERT_NOT_NULL(strstr((const char *)data, "shaders/stock_dx11.bin"));
    TEST_ASSERT_NULL(strstr((const char *)data, "shaders/stock_essl1.bin"));
    jce_fs_buffer_free(data);
    descriptor = "{\"customProgramFs\":\"shaders/unknown.bin\"}";
    TEST_ASSERT_TRUE(jce_fs_host_write_all(material, descriptor, (uint64_t)strlen(descriptor)));
    TEST_ASSERT_NOT_EQUAL_INT(0, jce_bundle_pack_run(&opts, log_sink, NULL));
    TEST_ASSERT_TRUE(g_error_count > 0);
}

static const char k_test_pipeline[] =
    "{\"$schema\":\"jce.rp.v1\",\"enable_volumetric_fog\":false,"
    "\"enable_ssao\":false,\"enable_ssr\":false,\"shadow_resolution\":2048,"
    "\"csm_cascade_count\":3,\"render_scale\":1.0}\n";
static const char k_test_pipeline_address[] = "settings/render_pipeline.rp.json";

static void assert_pipeline_bytes(const JcePakArchive *pak)
{
    const JcePakAsset *asset = jce_pak_find(pak, k_test_pipeline_address);
    TEST_ASSERT_NOT_NULL_MESSAGE(asset, "authored boot policy missing from actual archive");
    TEST_ASSERT_EQUAL_UINT64(strlen(k_test_pipeline), asset->original_size);
    char bytes[512];
    TEST_ASSERT_EQUAL_size_t(strlen(k_test_pipeline),
        jce_pak_decompress(asset, bytes, sizeof(bytes)));
    TEST_ASSERT_EQUAL_MEMORY(k_test_pipeline, bytes, strlen(k_test_pipeline));
}

static void test_project_pipeline_is_one_canonical_root_and_overlay_readable(void)
{
    char scene[1024], out[1024], source[1024], bundle[1024], graph[1024], ignored[1024];
    join_path(scene, sizeof(scene), "policy.scene");
    join_path(out, sizeof(out), "out_policy");
    join_path(source, sizeof(source), "Settings/RenderPipeline.rp.json");
    join_path(bundle, sizeof(bundle), "out_policy/policy.jbundle");
    join_path(graph, sizeof(graph), "out_policy/bundle_graph.json");
    join_path(ignored, sizeof(ignored), "Settings/unrelated-private.json");
    TEST_ASSERT_TRUE(jce_fs_host_write_all(scene, "{\"entities\":[]}", 15));
    const char *scenes[] = {scene};
    JceBundlePackOptions opts;
    init_single_file_opts(&opts, scene, out, scenes);
    opts.project_root = g_root;
    /* Missing policy leaves defaults available; no settings tree is invented. */
    TEST_ASSERT_EQUAL_INT(0, jce_bundle_pack_run(&opts, log_sink, NULL));
    JcePakArchive *base = jce_pak_open_file(bundle);
    TEST_ASSERT_NOT_NULL(base);
    TEST_ASSERT_NULL(jce_pak_find(base, k_test_pipeline_address));

    TEST_ASSERT_TRUE(jce_fs_host_write_all(source, k_test_pipeline, strlen(k_test_pipeline)));
    TEST_ASSERT_TRUE(jce_fs_host_write_all(ignored, "{}", 2));
    /* Distinct staged assets still take their policy from explicit project_root. */
    char resources[1024];
    join_path(resources, sizeof(resources), "staged_resources");
    TEST_ASSERT_TRUE(jce_fs_host_create_directory(resources));
    opts.resource_root = resources;
    join_path(out, sizeof(out), "out_authored");
    join_path(bundle, sizeof(bundle), "out_authored/policy.jbundle");
    join_path(graph, sizeof(graph), "out_authored/bundle_graph.json");
    /* An unrelated editor VFS contains the opposite policy. Explicit project
     * source must beat it at every probe/hash/cook read, not merely discovery. */
    char foreign_root[1024], foreign_policy[1024];
    join_path(foreign_root, sizeof(foreign_root), "foreign_project");
    join_path(foreign_policy, sizeof(foreign_policy),
              "foreign_project/settings/render_pipeline.rp.json");
    const char *foreign = "{\"enable_volumetric_fog\":true}";
    TEST_ASSERT_TRUE(jce_fs_host_write_all(foreign_policy, foreign, strlen(foreign)));
    JceFileSystem *fs = jce_fs_create();
    TEST_ASSERT_NOT_NULL(fs);
    TEST_ASSERT_TRUE(jce_fs_mount_dir(fs, "", foreign_root));
    JceFileSystem *previous = jce_fs_get_active();
    const JceFsActivePolicy previous_policy = jce_fs_get_active_policy();
    jce_fs_set_active_policy(fs, JCE_FS_ACTIVE_OVERLAY);
    const int result = jce_bundle_pack_run(&opts, log_sink, NULL);
    jce_fs_set_active_policy(previous, previous_policy);
    jce_fs_destroy(fs);
    TEST_ASSERT_EQUAL_INT(0, result);
    TEST_ASSERT_EQUAL_INT(0, g_error_count);
    JcePakArchive *authored = jce_pak_open_file(bundle);
    TEST_ASSERT_NOT_NULL(authored);
    assert_pipeline_bytes(authored);
    TEST_ASSERT_NULL(jce_pak_find(authored, "Settings/RenderPipeline.rp.json"));
    TEST_ASSERT_NULL(jce_pak_find(authored, "Settings/unrelated-private.json"));
    /* Same public fallback chain installed by stock runtime before load_pak. */
    jce_pak_overlay_push(base, authored);
    assert_pipeline_bytes(base);
    jce_pak_overlay_remove(base, authored);
    jce_pak_close(base);
    jce_pak_close(authored);

    uint64_t size = 0;
    void *data = jce_fs_host_read_all(graph, &size);
    TEST_ASSERT_NOT_NULL(data);
    cJSON *doc = cJSON_ParseWithLength((const char *)data, (size_t)size);
    TEST_ASSERT_NOT_NULL(doc);
    const cJSON *assets = cJSON_GetObjectItemCaseSensitive(doc, "assets");
    TEST_ASSERT_EQUAL_INT(2, cJSON_GetArraySize(assets));
    const cJSON *entry = find_asset_record(assets, "address", k_test_pipeline_address);
    TEST_ASSERT_NOT_NULL(entry);
    char hash[17];
    snprintf(hash, sizeof(hash), "%016llx",
        (unsigned long long)XXH3_64bits(k_test_pipeline, strlen(k_test_pipeline)));
    TEST_ASSERT_EQUAL_STRING(hash,
        cJSON_GetObjectItemCaseSensitive(entry, "content_id")->valuestring);
    TEST_ASSERT_NOT_NULL(strstr((const char *)data, "project_settings"));
    cJSON_Delete(doc);
    jce_fs_buffer_free(data);
}

static void test_canonical_pipeline_only_and_equal_source_deduplicate(void)
{
    char scene[1024], out[1024], source[1024], canonical[1024], bundle[1024];
    join_path(scene, sizeof(scene), "policy.scene");
    join_path(out, sizeof(out), "out_policy");
    join_path(source, sizeof(source), "Settings/RenderPipeline.rp.json");
    join_path(canonical, sizeof(canonical), k_test_pipeline_address);
    join_path(bundle, sizeof(bundle), "out_policy/policy.jbundle");
    TEST_ASSERT_TRUE(jce_fs_host_write_all(scene, "{\"entities\":[]}", 15));
    TEST_ASSERT_TRUE(jce_fs_host_write_all(canonical, k_test_pipeline, strlen(k_test_pipeline)));
    const char *scenes[] = {scene};
    JceBundlePackOptions opts;
    init_single_file_opts(&opts, scene, out, scenes);
    for (int authored = 0; authored < 2; ++authored) {
        if (authored) {
            opts.project_root = g_root;
            TEST_ASSERT_TRUE(jce_fs_host_write_all(source, k_test_pipeline, strlen(k_test_pipeline)));
        }
        TEST_ASSERT_EQUAL_INT(0, jce_bundle_pack_run(&opts, log_sink, NULL));
        JcePakArchive *pak = jce_pak_open_file(bundle);
        TEST_ASSERT_NOT_NULL(pak);
        assert_pipeline_bytes(pak);
        jce_pak_close(pak);
    }
    TEST_ASSERT_EQUAL_INT(0, g_error_count);
}

static void test_project_pipeline_conflict_refuses_before_publication(void)
{
    char scene[1024], out[1024], source[1024], canonical[1024], bundle[1024];
    join_path(scene, sizeof(scene), "policy.scene");
    join_path(out, sizeof(out), "out_policy");
    join_path(source, sizeof(source), "Settings/RenderPipeline.rp.json");
    join_path(canonical, sizeof(canonical), k_test_pipeline_address);
    join_path(bundle, sizeof(bundle), "out_policy/policy.jbundle");
    TEST_ASSERT_TRUE(jce_fs_host_write_all(scene, "{\"entities\":[]}", 15));
    TEST_ASSERT_TRUE(jce_fs_host_write_all(source, k_test_pipeline, strlen(k_test_pipeline)));
    TEST_ASSERT_TRUE(jce_fs_host_write_all(canonical, "{}", 2));
    const char *scenes[] = {scene};
    JceBundlePackOptions opts;
    init_single_file_opts(&opts, scene, out, scenes);
    opts.project_root = g_root;
    TEST_ASSERT_NOT_EQUAL_INT(0, jce_bundle_pack_run(&opts, log_sink, NULL));
    TEST_ASSERT_NOT_NULL(strstr(g_last_error, "conflicts with canonical resource"));
    TEST_ASSERT_FALSE(jce_fs_host_exists_file(bundle));
}

static void test_present_invalid_project_pipeline_never_falls_back(void)
{
    char scene[1024], out[1024], source[1024], canonical[1024], bundle[1024];
    join_path(scene, sizeof(scene), "policy.scene");
    join_path(out, sizeof(out), "out_policy");
    join_path(source, sizeof(source), "Settings/RenderPipeline.rp.json");
    join_path(canonical, sizeof(canonical), k_test_pipeline_address);
    join_path(bundle, sizeof(bundle), "out_policy/policy.jbundle");
    TEST_ASSERT_TRUE(jce_fs_host_write_all(scene, "{\"entities\":[]}", 15));
    TEST_ASSERT_TRUE(jce_fs_host_write_all(canonical, k_test_pipeline, strlen(k_test_pipeline)));
    const char *scenes[] = {scene};
    JceBundlePackOptions opts;
    init_single_file_opts(&opts, scene, out, scenes);
    opts.project_root = g_root;
    /* A directory at the declared path is present but not a readable regular file. */
    TEST_ASSERT_TRUE(jce_fs_host_create_directory(source));
    TEST_ASSERT_NOT_EQUAL_INT(0, jce_bundle_pack_run(&opts, log_sink, NULL));
    TEST_ASSERT_NOT_NULL(strstr(g_last_error, "not a readable regular file"));
    TEST_ASSERT_FALSE(jce_fs_host_exists_file(bundle));
    TEST_ASSERT_TRUE(jce_fs_host_remove_recursive(source));
    TEST_ASSERT_TRUE(jce_fs_host_write_all(source, "[]", 2));
    TEST_ASSERT_NOT_EQUAL_INT(0, jce_bundle_pack_run(&opts, log_sink, NULL));
    TEST_ASSERT_NOT_NULL(strstr(g_last_error, "must contain a JSON object"));
    TEST_ASSERT_FALSE(jce_fs_host_exists_file(bundle));
}

static void test_catalog_threshold_preserves_local_assets_and_shared_boot_policy(void)
{
    char scenes[2][1024], source[1024], asset[1024], out[1024], catalog_path[1280];
    join_path(scenes[0], sizeof(scenes[0]), "first.scene");
    join_path(scenes[1], sizeof(scenes[1]), "second.scene");
    join_path(source, sizeof(source), "Settings/RenderPipeline.rp.json");
    join_path(asset, sizeof(asset), "shared.bin");
    const char *scene = "{\"entities\":[{\"meshPath\":\"shared.bin\"}]}";
    const char *payload = "opaque dependency bytes; this test does not render a mesh";
    for (int i = 0; i < 2; ++i)
        TEST_ASSERT_TRUE(jce_fs_host_write_all(scenes[i], scene, strlen(scene)));
    TEST_ASSERT_TRUE(jce_fs_host_write_all(source, k_test_pipeline, strlen(k_test_pipeline)));
    TEST_ASSERT_TRUE(jce_fs_host_write_all(asset, payload, strlen(payload)));
    const char *selected[] = {scenes[0], scenes[1]};
    JceBundlePackOptions opts;
    init_single_file_opts(&opts, scenes[0], out, selected);
    opts.project_root = g_root;
    opts.scene_file_count = 2;
    opts.single_file_mode = false;
    /* Two references below threshold => two local copies; at threshold => one
     * shared copy. The global boot policy is shared in both catalog layouts. */
    for (int threshold = 3; threshold >= 2; --threshold) {
        snprintf(out, sizeof(out), "%s/out_threshold_%d", g_root, threshold);
        snprintf(catalog_path, sizeof(catalog_path), "%s/bundle_catalog.json", out);
        opts.shared_threshold = threshold;
        TEST_ASSERT_EQUAL_INT(0, jce_bundle_pack_run(&opts, log_sink, NULL));
        JceFileSystem *fs = jce_fs_create();
        TEST_ASSERT_NOT_NULL(fs);
        JceBundleCatalog *catalog = jce_bundle_catalog_open(fs, catalog_path);
        TEST_ASSERT_NOT_NULL(catalog);
        TEST_ASSERT_EQUAL_UINT32(3, jce_bundle_catalog_count(catalog));
        int scene_count = 0, policy_copies = 0, payload_copies = 0;
        for (uint32_t i = 0; i < jce_bundle_catalog_count(catalog); ++i) {
            const char *id = jce_bundle_catalog_id_at(catalog, i);
            const bool is_scene = strcmp(jce_bundle_catalog_kind(catalog, id), "scene") == 0;
            char bundle[1536];
            snprintf(bundle, sizeof(bundle), "%s/%s", out, jce_bundle_catalog_file(catalog, id));
            JcePakArchive *pak = jce_pak_open_file(bundle);
            TEST_ASSERT_NOT_NULL(pak);
            const JcePakAsset *raw = jce_pak_find(pak, "shared.bin");
            const bool expect_payload = threshold == 3 ? is_scene : !is_scene;
            TEST_ASSERT_EQUAL_INT_MESSAGE(expect_payload, raw != NULL,
                "shared threshold dropped or misplaced ordinary dependency");
            if (raw) {
                char bytes[128];
                TEST_ASSERT_EQUAL_size_t(strlen(payload), jce_pak_decompress(raw, bytes, sizeof(bytes)));
                TEST_ASSERT_EQUAL_MEMORY(payload, bytes, strlen(payload));
                ++payload_copies;
            }
            if (is_scene) {
                ++scene_count;
                TEST_ASSERT_NULL(jce_pak_find(pak, k_test_pipeline_address));
                TEST_ASSERT_EQUAL_UINT32(1, jce_bundle_catalog_dep_count(catalog, id));
                TEST_ASSERT_TRUE(jce_bundle_mount(catalog, id));
                uint64_t size = 0;
                void *bytes = jce_fs_read_all(fs, k_test_pipeline_address, &size);
                TEST_ASSERT_NOT_NULL(bytes);
                TEST_ASSERT_EQUAL_UINT64(strlen(k_test_pipeline), size);
                TEST_ASSERT_EQUAL_MEMORY(k_test_pipeline, bytes, (size_t)size);
                jce_fs_buffer_free(bytes);
                TEST_ASSERT_TRUE(jce_bundle_unmount(catalog, id));
            } else {
                assert_pipeline_bytes(pak);
                ++policy_copies;
            }
            jce_pak_close(pak);
        }
        TEST_ASSERT_EQUAL_INT(2, scene_count);
        TEST_ASSERT_EQUAL_INT(1, policy_copies);
        TEST_ASSERT_EQUAL_INT(threshold == 3 ? 2 : 1, payload_copies);
        jce_bundle_catalog_close(catalog);
        jce_fs_destroy(fs);
    }
    TEST_ASSERT_EQUAL_INT(0, g_error_count);
}


static void write_project_identity(const char *id)
{
    char path[1200], json[256];
    join_path(path, sizeof(path), "jce_project.json");
    if (id) snprintf(json, sizeof(json),
        "{\"project_id\":\"%s\",\"unrelated\":{\"retained\":true}}", id);
    else snprintf(json, sizeof(json), "{\"unrelated\":{\"retained\":true}}");
    TEST_ASSERT_TRUE(jce_fs_host_write_all(path, json, strlen(json)));
}

static void packed_identity_path(const char *out, char *path, size_t capacity)
{
    char catalog_path[1400];
    snprintf(catalog_path, sizeof(catalog_path), "%s/bundle_catalog.json", out);
    JceFileSystem *fs = jce_fs_create(); TEST_ASSERT_NOT_NULL(fs);
    JceBundleCatalog *catalog = jce_bundle_catalog_open(fs, catalog_path);
    TEST_ASSERT_NOT_NULL(catalog);
    const char *file = jce_bundle_catalog_file(catalog, "identity");
    TEST_ASSERT_NOT_NULL(file);
    snprintf(path, capacity, "%s/%s", out, file);
    jce_bundle_catalog_close(catalog); jce_fs_destroy(fs);
}

static void check_packed_identity(const char *out, const char *id)
{
    char path[1400], value[JCE_PROJECT_IDENTITY_CAPACITY];
    const JceProjectIdentityStatus expected = id ? JCE_PROJECT_IDENTITY_VALID
                                               : JCE_PROJECT_IDENTITY_ABSENT;
    packed_identity_path(out, path, sizeof(path));
    JceFileSystem *fs = jce_fs_create(); TEST_ASSERT_NOT_NULL(fs);
    JceBundleFile *file = jce_bundle_file_open(fs, path, NULL);
    TEST_ASSERT_NOT_NULL(file);
    memset(value, 'x', sizeof(value));
    TEST_ASSERT_EQUAL_INT(expected, jce_bundle_file_project_identity(
        file, value, sizeof(value)));
    TEST_ASSERT_EQUAL_STRING(id ? id : "", value);
    jce_bundle_file_close(file);
    size_t path_size = strlen(path);
    TEST_ASSERT_TRUE(path_size + 5u < sizeof(path));
    memcpy(path + path_size, ".json", 6);
    uint64_t size = 0; void *bytes = jce_fs_host_read_all(path, &size);
    TEST_ASSERT_NOT_NULL(bytes);
    TEST_ASSERT_EQUAL_INT(expected, jce_project_identity_parse_json(
        bytes, (size_t)size, value, sizeof(value)));
    TEST_ASSERT_EQUAL_STRING(id ? id : "", value);
    jce_fs_buffer_free(bytes);
    snprintf(path, sizeof(path), "%s/bundle_catalog.json", out);
    JceBundleCatalog *catalog = jce_bundle_catalog_open(fs, path);
    TEST_ASSERT_NOT_NULL(catalog);
    TEST_ASSERT_EQUAL_INT(JCE_PROJECT_IDENTITY_INVALID,
        jce_bundle_catalog_project_identity(catalog, "identity", value, sizeof(value)));
    TEST_ASSERT_EQUAL_STRING("", value);
    TEST_ASSERT_TRUE(jce_bundle_mount(catalog, "identity"));
    TEST_ASSERT_EQUAL_INT(expected, jce_bundle_catalog_project_identity(
        catalog, "identity", value, sizeof(value)));
    TEST_ASSERT_EQUAL_STRING(id ? id : "", value);
    TEST_ASSERT_EQUAL_INT(JCE_PROJECT_IDENTITY_INVALID,
        jce_bundle_catalog_project_identity(catalog, "missing", value, sizeof(value)));
    TEST_ASSERT_TRUE(jce_bundle_unmount(catalog, "identity"));
    TEST_ASSERT_EQUAL_INT(JCE_PROJECT_IDENTITY_INVALID,
        jce_bundle_catalog_project_identity(catalog, "identity", value, sizeof(value)));
    jce_bundle_catalog_close(catalog); jce_fs_destroy(fs);
}

static void test_authored_identity_travels_and_id_only_changes_bust_reuse(void)
{
    static const char a[] = "0123456789abcdef0123456789abcdef";
    static const char b[] = "1123456789abcdef0123456789abcdef";
    const char *ids[] = {a, a, b, NULL, NULL};
    const int reuse[] = {0, 1, 0, 0, 1};
    char scene[1200], out[1200], previous[1400] = "";
    char prior_build_hash[17] = "";
    join_path(scene, sizeof(scene), "identity.scene");
    static const char json[] = "{\"entities\":[]}";
    TEST_ASSERT_TRUE(jce_fs_host_write_all(scene, json, sizeof(json)-1));
    const char *files[] = {scene}; JceBundlePackOptions opts;
    init_single_file_opts(&opts, scene, out, files);
    opts.single_file_mode = false; opts.project_root = g_root;
    for (unsigned i = 0; i < 5; ++i) {
        snprintf(out, sizeof(out), "%s/out%u", g_root, i);
        write_project_identity(ids[i]); opts.prev_catalog = i ? previous : NULL;
        g_reused_count = 0;
        TEST_ASSERT_EQUAL_INT(0, jce_bundle_pack_run(&opts, log_sink, NULL));
        TEST_ASSERT_EQUAL_INT(reuse[i], g_reused_count);
        check_packed_identity(out, ids[i]);
        char sidecar[1400]; uint64_t metadata_size = 0;
        char artifact[1300]; packed_identity_path(out, artifact, sizeof(artifact));
        snprintf(sidecar, sizeof(sidecar), "%s.json", artifact);
        void *metadata = jce_fs_host_read_all(sidecar, &metadata_size);
        TEST_ASSERT_NOT_NULL(metadata);
        cJSON *root = cJSON_ParseWithLength(metadata, (size_t)metadata_size);
        TEST_ASSERT_NOT_NULL(root);
        const cJSON *hash = cJSON_GetObjectItemCaseSensitive(root, "build_hash");
        TEST_ASSERT_TRUE(cJSON_IsString(hash));
        if (i == 1 || i == 4) TEST_ASSERT_EQUAL_STRING(prior_build_hash, hash->valuestring);
        if (i == 2 || i == 3) TEST_ASSERT_NOT_EQUAL(0, strcmp(prior_build_hash, hash->valuestring));
        snprintf(prior_build_hash, sizeof(prior_build_hash), "%s", hash->valuestring);
        cJSON_Delete(root); jce_fs_buffer_free(metadata);
        snprintf(previous, sizeof(previous), "%s/bundle_catalog.json", out);
    }
    /* A matching catalog hash cannot attest a carrier replaced with B. */
    char source[1400], destination[1400]; uint64_t size = 0;
    char source_out[1200], destination_out[1200];
    snprintf(source_out, sizeof(source_out), "%s/out2", g_root);
    packed_identity_path(source_out, source, sizeof(source));
    void *bytes = jce_fs_host_read_all(source, &size); TEST_ASSERT_NOT_NULL(bytes);
    snprintf(destination_out, sizeof(destination_out), "%s/out1", g_root);
    packed_identity_path(destination_out, destination, sizeof(destination));
    TEST_ASSERT_TRUE(jce_fs_host_write_all(destination, bytes, size));
    jce_fs_buffer_free(bytes);
    write_project_identity(a);
    snprintf(previous, sizeof(previous), "%s/out1/bundle_catalog.json", g_root);
    snprintf(out, sizeof(out), "%s/out5", g_root); opts.prev_catalog = previous;
    g_reused_count = 0;
    TEST_ASSERT_EQUAL_INT(0, jce_bundle_pack_run(&opts, log_sink, NULL));
    TEST_ASSERT_EQUAL_INT(0, g_reused_count); check_packed_identity(out, a);
    /* The actual A carrier alone cannot attest stale sidecar metadata. */
    snprintf(source_out, sizeof(source_out), "%s/out0", g_root);
    packed_identity_path(source_out, source, sizeof(source));
    char sidecar[1500]; snprintf(sidecar, sizeof(sidecar), "%s.json", source);
    uint64_t metadata_size = 0;
    void *metadata = jce_fs_host_read_all(sidecar, &metadata_size);
    TEST_ASSERT_NOT_NULL(metadata);
    for (unsigned i = 0; i < 3; ++i) {
        cJSON *root = cJSON_ParseWithLength(metadata, (size_t)metadata_size);
        TEST_ASSERT_NOT_NULL(root); cJSON_DeleteItemFromObjectCaseSensitive(root, "project_id");
        if (i == 1) TEST_ASSERT_NOT_NULL(cJSON_AddStringToObject(root,"project_id",b));
        char *text = cJSON_PrintUnformatted(root); TEST_ASSERT_NOT_NULL(text);
        if (i == 2) TEST_ASSERT_TRUE(jce_fs_host_remove_file(sidecar));
        else TEST_ASSERT_TRUE(jce_fs_host_write_all(sidecar,text,strlen(text)));
        cJSON_free(text); cJSON_Delete(root);
        snprintf(previous,sizeof(previous),"%s/out0/bundle_catalog.json",g_root);
        snprintf(out,sizeof(out),"%s/out%u",g_root,i+6); opts.prev_catalog=previous;
        g_reused_count=0;
        TEST_ASSERT_EQUAL_INT(0,jce_bundle_pack_run(&opts,log_sink,NULL));
        TEST_ASSERT_EQUAL_INT(0,g_reused_count); check_packed_identity(out,a);
    }
    jce_fs_buffer_free(metadata);
}

static void test_invalid_explicit_project_identity_refuses_publication(void)
{
    char scene[1200], out[1200], manifest[1200], bundle[1400];
    join_path(scene, sizeof(scene), "identity.scene");
    join_path(out, sizeof(out), "out");
    join_path(manifest, sizeof(manifest), "jce_project.json");
    TEST_ASSERT_TRUE(jce_fs_host_write_all(scene, "{\"entities\":[]}", 15));
    const char *files[] = {scene}; JceBundlePackOptions opts;
    init_single_file_opts(&opts, scene, out, files); opts.project_root = g_root;
    const char *bad[] = {
        "{\"project_id\":\"bad\"}",
        "{\"project_id\":\"0123456789abcdef0123456789abcdef\",\"project_\\u0069d\":\"1123456789abcdef0123456789abcdef\"}",
        "{\"project_id\":\"0123456789abcdef0123456789abcdef\\u0000\"}",
        "{\"project_id\":\"0123456789abcdef0123456789abcdef\"}junk"
    };
    for (size_t i = 0; i < sizeof(bad)/sizeof(bad[0]); ++i) {
        TEST_ASSERT_TRUE(jce_fs_host_write_all(manifest, bad[i], strlen(bad[i])));
        TEST_ASSERT_NOT_EQUAL(0, jce_bundle_pack_run(&opts, log_sink, NULL));
        snprintf(bundle, sizeof(bundle), "%s/identity.jbundle", out);
        TEST_ASSERT_FALSE(jce_fs_host_exists_file(bundle));
    }
    size_t huge_size = JCE_PROJECT_IDENTITY_JSON_MAX_BYTES + 1u;
    char *huge = jce_malloc(huge_size); TEST_ASSERT_NOT_NULL(huge);
    memset(huge, ' ', huge_size); memcpy(huge, "{}", 2);
    TEST_ASSERT_TRUE(jce_fs_host_write_all(manifest, huge, huge_size)); jce_free(huge);
    TEST_ASSERT_NOT_EQUAL(0, jce_bundle_pack_run(&opts, log_sink, NULL));
    TEST_ASSERT_FALSE(jce_fs_host_exists_file(bundle));
}

int main(void)
{
    UNITY_BEGIN();
    RUN_TEST(test_authored_identity_travels_and_id_only_changes_bust_reuse);
    RUN_TEST(test_invalid_explicit_project_identity_refuses_publication);
    RUN_TEST(test_small_bc_texture_keeps_pixels_and_memory_decode);
    RUN_TEST(test_cooked_texture_decodes_to_rgba);
    RUN_TEST(test_single_file_scene_only_succeeds);
    RUN_TEST(test_single_file_absolute_asset_is_virtualised);
    RUN_TEST(test_single_file_obj_missing_mtl_warns_but_succeeds);
    RUN_TEST(test_single_file_missing_asset_fails_without_half_bundle);
    RUN_TEST(test_single_file_encrypted_pack_mount_read);
    RUN_TEST(test_single_file_nested_descriptors_and_sidecars);
    RUN_TEST(test_single_file_explicit_dependencies_and_project_roots);
    RUN_TEST(test_single_file_malformed_dependency_document_fails);
    RUN_TEST(test_single_file_missing_explicit_dependency_fails);
    RUN_TEST(test_single_file_rejects_canonical_address_collision);
    RUN_TEST(test_every_script_language_reaches_the_packaged_bundle);
    RUN_TEST(test_parallel_cook_of_multiple_textures);
    RUN_TEST(test_pack_env_scenes);
    RUN_TEST(test_always_included_reaches_the_bundle);
    RUN_TEST(test_shader_alternative_source_and_unknown_required);
    RUN_TEST(test_project_pipeline_is_one_canonical_root_and_overlay_readable);
    RUN_TEST(test_canonical_pipeline_only_and_equal_source_deduplicate);
    RUN_TEST(test_project_pipeline_conflict_refuses_before_publication);
    RUN_TEST(test_present_invalid_project_pipeline_never_falls_back);
    RUN_TEST(test_catalog_threshold_preserves_local_assets_and_shared_boot_policy);
    return UNITY_END();
}
