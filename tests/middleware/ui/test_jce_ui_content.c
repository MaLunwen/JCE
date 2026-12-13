/* Actual content owner + real archive/VFS. Provider failure and owner OOM are
 * counted ports. No Rml layout, font parser, texture upload or GPU is exercised. */
#include "unity.h"
#include <jce/middleware/ui/jce_ui.h>
#include <jce/os/core/jce_filesystem.h>
#include <jce/os/core/jce_alloc.h>
#include <jce/resource/jce_archive_writer.h>
#include <jce/resource/jce_archive.h>
#include <jce/resource/jce_pak_loader.h>
#include <string.h>
#include <stdio.h>
#include <stddef.h>
#include "jce_ui_content.h"
static bool oom;
static unsigned closes, decodes;
static bool short_host_read;
static unsigned host_reads, host_frees;
static uint64_t host_limit, host_returned, host_total;
static void *host_buffer;
static char host_files[16][1400];
static unsigned host_file_count;
static const JceFsPakProvider *previous_provider;
static void *content_alloc(size_t n) { return oom ? NULL : jce_malloc(n); }
static void content_close(JceFile *file) { ++closes; jce_fs_close(file); }
/* Forward real native reads, then report a controlled incomplete read. This
 * port does not replace the capped reader or invent its allocation behavior. */
static void *content_host_read_capped(const char *path, uint64_t limit,
    uint64_t *read, uint64_t *total)
{
    ++host_reads;
    host_limit = limit;
    void *data = jce_fs_host_read_capped(path, limit, read, total);
    host_returned = read ? *read : 0;
    host_total = total ? *total : 0;
    host_buffer = data;
    if (short_host_read && data && read && *read) --*read;
    return data;
}
static void content_buffer_free(void *data)
{
    if (data && data == host_buffer) {
        ++host_frees;
        host_buffer = NULL;
    }
    jce_fs_buffer_free(data);
}
#define jce_fs_host_read_capped content_host_read_capped
#define jce_fs_buffer_free content_buffer_free
#define jce_malloc content_alloc
#define jce_fs_close content_close
#ifndef JCE_UI_CONTENT_OWNER
#define JCE_UI_CONTENT_OWNER "jce_ui_content.c"
#endif
#include JCE_UI_CONTENT_OWNER
#undef jce_malloc
#undef jce_fs_close
#undef jce_fs_host_read_capped
#undef jce_fs_buffer_free
static const void *JCE_CALL find_asset(const JcePakArchive *pak,const char *key)
{ return jce_pak_find(pak,key); }
static uint64_t JCE_CALL asset_size(const void *asset)
{ return ((const JcePakAsset *)asset)->original_size; }
static size_t JCE_CALL decode_asset(const void *asset,void *bytes,size_t cap)
{ ++decodes; return jce_pak_decompress((const JcePakAsset *)asset,bytes,cap); }
static const JceFsPakProvider provider={find_asset,asset_size,decode_asset};
typedef struct Pak { void *blob; JcePakArchive *archive; size_t bytes; } Pak;
static Pak make_pak(const char *key,const void *bytes,size_t size)
{
    Pak p={0};size_t n=0;JceArchiveWriter *w=jce_archive_writer_create(NULL);
    TEST_ASSERT_NOT_NULL(w);
    TEST_ASSERT_TRUE(jce_archive_writer_add(w,key,bytes,size));
    TEST_ASSERT_TRUE(jce_archive_writer_finish(w,&p.blob,&n));jce_archive_writer_destroy(w);
    p.bytes=n;p.archive=jce_pak_open(p.blob,n);TEST_ASSERT_NOT_NULL(p.archive);return p;
}
static void release_pak(Pak p) { jce_pak_close(p.archive);jce_free(p.blob); }
static void assert_read(const JceUIContentSource *source,const char *key,const char *expected)
{
    void *data=NULL;uint64_t n=0;
    const JceFsPakReadResult result=jce_ui_content_read(source,key,64,&data,&n);
    const bool same=data && n==strlen(expected) && !memcmp(data,expected,(size_t)n);
    content_buffer_free(data);TEST_ASSERT_EQUAL_INT(JCE_FS_PAK_READ_OK,result);TEST_ASSERT_TRUE(same);
}
void setUp(void)
{
    previous_provider = jce_fs_get_pak_provider();
    jce_fs_set_pak_provider(&provider);
    oom = short_host_read = false;
    closes = decodes = host_reads = host_frees = host_file_count = 0;
    host_limit = host_returned = host_total = 0;
    host_buffer = NULL;
}
void tearDown(void)
{
    jce_fs_set_pak_provider(previous_provider);
    for (unsigned i = 0; i < host_file_count; ++i)
        jce_fs_host_remove_file(host_files[i]);
}
static void host_root(const char *leaf, char out[1400])
{
    const char *base = JCE_UI_CONTENT_TEST_ROOT;
    TEST_ASSERT_NOT_NULL(strstr(base, "/build/"));
    TEST_ASSERT_TRUE(jce_fs_host_create_directory(base));
    int n = snprintf(out, 1400, "%s/%s", base, leaf);
    TEST_ASSERT_TRUE(n > 0 && n < 1400);
    TEST_ASSERT_TRUE(jce_fs_host_create_directory(out));
    char path[1600];
    n = snprintf(path, sizeof path, "%s/ui", out);
    TEST_ASSERT_TRUE(n > 0 && (size_t)n < sizeof path);
    TEST_ASSERT_TRUE(jce_fs_host_create_directory(path));
    n = snprintf(path, sizeof path, "%s/images", out);
    TEST_ASSERT_TRUE(n > 0 && (size_t)n < sizeof path);
    TEST_ASSERT_TRUE(jce_fs_host_create_directory(path));
}
static void host_write(const char *root, const char *key,
    const void *bytes, size_t size)
{
    TEST_ASSERT_TRUE(host_file_count < sizeof host_files / sizeof host_files[0]);
    char *path = host_files[host_file_count++];
    int n = snprintf(path, sizeof host_files[0], "%s/%s", root, key);
    TEST_ASSERT_TRUE(n > 0 && (size_t)n < sizeof host_files[0]);
    TEST_ASSERT_TRUE(jce_fs_host_write_all(path, bytes, size));
}
static void assert_absent(const JceUIContentSource *source, const char *key)
{
    void *data = (void *)1;
    uint64_t size = 9;
    JceFsPakReadResult result = jce_ui_content_read(source, key, 64, &data, &size);
    content_buffer_free(data);
    TEST_ASSERT_EQUAL_INT(JCE_FS_PAK_READ_ABSENT, result);
    TEST_ASSERT_NULL(data);
    TEST_ASSERT_EQUAL_UINT64(0, size);
}

static void test_legacy_descriptor_layout_and_path_admission(void)
{
    TEST_ASSERT_EQUAL_size_t(8+2*sizeof(void *),sizeof(JceUIContextDesc));
    TEST_ASSERT_EQUAL_size_t(8,offsetof(JceUIContextDesc,renderer));
    char key[JCE_UI_CONTENT_PATH_CAP];
    TEST_ASSERT_TRUE(jce_ui_content_path("ui/../images/./map.png",key));
    TEST_ASSERT_EQUAL_STRING("images/map.png",key);
    const char *bad[]={"../escape","ui/../../escape","/absolute","C:/host.png","file://host","","ui/\nfont"};
    for(size_t i=0;i<sizeof bad/sizeof bad[0];++i)TEST_ASSERT_FALSE(jce_ui_content_path(bad[i],key));
    char long_path[1025];memset(long_path,'a',sizeof long_path);long_path[1024]=0;
    TEST_ASSERT_FALSE(jce_ui_content_path(long_path,key));
    JceUIContentSource source={0};TEST_ASSERT_FALSE(jce_ui_content_init(&source,NULL,1));
}
static void test_fixed_source_and_multi_pak_priority(void)
{
    Pak low=make_pak("ui/hud.rml","old",3),high=make_pak("ui/hud.rml","new",3);
    JceFileSystem *fs=jce_fs_create();TEST_ASSERT_NOT_NULL(fs);
    TEST_ASSERT_TRUE(jce_fs_mount_pak_named(fs,"low",low.archive));
    TEST_ASSERT_TRUE(jce_fs_mount_pak_named(fs,"high",high.archive));
    JceUIContentSource source={0};TEST_ASSERT_TRUE(jce_ui_content_init(&source,fs,JCE_UI_CONTENT_PAK_ONLY));
    assert_read(&source,"ui/./hud.rml","new");
    TEST_ASSERT_EQUAL_UINT(1,decodes);TEST_ASSERT_EQUAL_UINT32(2,jce_fs_mounted_pak_count(fs));
    jce_fs_destroy(fs);release_pak(high);release_pak(low);
}
static void test_source_a_to_b_does_not_keep_old_bytes(void)
{
    Pak a=make_pak("ui/map.png","A",1),b=make_pak("ui/map.png","B",1);
    JceFileSystem *fa=jce_fs_create(),*fb=jce_fs_create();
    TEST_ASSERT_TRUE(jce_fs_mount_pak(fa,a.archive));TEST_ASSERT_TRUE(jce_fs_mount_pak(fb,b.archive));
    JceUIContentSource sa={0},sb={0};
    TEST_ASSERT_TRUE(jce_ui_content_init(&sa,fa,1));TEST_ASSERT_TRUE(jce_ui_content_init(&sb,fb,1));
    assert_read(&sa,"ui/map.png","A");assert_read(&sb,"ui/map.png","B");
    jce_fs_destroy(fa);jce_fs_destroy(fb);release_pak(a);release_pak(b);
}
static void test_size_and_actual_compressed_failure_do_not_fall_back(void)
{
    char bytes[2048];memset(bytes,'x',sizeof bytes);
    Pak low=make_pak("ui/map.png","old",3),high=make_pak("ui/map.png",bytes,sizeof bytes);
    JceFileSystem *fs=jce_fs_create();TEST_ASSERT_TRUE(jce_fs_mount_pak_named(fs,"low",low.archive));
    TEST_ASSERT_TRUE(jce_fs_mount_pak_named(fs,"high",high.archive));
    JceUIContentSource source={0};TEST_ASSERT_TRUE(jce_ui_content_init(&source,fs,1));
    void *data=(void *)1;uint64_t n=7;
    TEST_ASSERT_EQUAL_INT(JCE_FS_PAK_READ_OVER_LIMIT,jce_ui_content_read(&source,"ui/map.png",4,&data,&n));
    TEST_ASSERT_NULL(data);TEST_ASSERT_EQUAL_UINT64(0,n);TEST_ASSERT_EQUAL_UINT(0,decodes);
    const JcePakAsset *asset=jce_pak_find(high.archive,"ui/map.png");TEST_ASSERT_NOT_NULL(asset);
    TEST_ASSERT_TRUE(asset->compressed_size<asset->original_size);
    /* Compressed Pak assets intentionally have no mapped compressed_data.
     * Corrupt the owned archive payload using the public archive entry view. */
    JceArchive *view=jce_archive_open(high.blob,high.bytes);TEST_ASSERT_NOT_NULL(view);
    const JceArchiveEntry *entry=jce_archive_find(view,"ui/map.png");TEST_ASSERT_NOT_NULL(entry);
    const uint64_t offset=entry->data_offset;TEST_ASSERT_TRUE(offset<high.bytes);
    jce_archive_close(view);((uint8_t *)high.blob)[offset]^=255u;
    TEST_ASSERT_EQUAL_INT(JCE_FS_PAK_READ_FAILED,jce_ui_content_read(&source,"ui/map.png",2048,&data,&n));
    TEST_ASSERT_NULL(data);TEST_ASSERT_EQUAL_UINT64(0,n);TEST_ASSERT_EQUAL_UINT(1,decodes);
    jce_fs_destroy(fs);release_pak(high);release_pak(low);
}
static void test_isolated_miss_rejects_global_host_poison_and_compat_oom_closes(void)
{
    const char *dir=JCE_UI_CONTENT_TEST_ROOT;char path[1400];
    TEST_ASSERT_NOT_NULL(strstr(dir,"/build/"));
    TEST_ASSERT_TRUE(jce_fs_host_create_directory(dir));
    snprintf(path,sizeof path,"%s/ui",dir);
    TEST_ASSERT_TRUE(jce_fs_host_create_directory(path));
    snprintf(path,sizeof path,"%s/ui/hud.rcss",dir);
    TEST_ASSERT_TRUE(jce_fs_host_write_all(path,"host-poison",11));
    JceFileSystem *host=jce_fs_create(),*fs=jce_fs_create();
    TEST_ASSERT_TRUE(jce_fs_mount_dir(host,NULL,dir));
    JceUIContentSource strict={0},compat={0};
    TEST_ASSERT_TRUE(jce_ui_content_init(&strict,fs,1));TEST_ASSERT_TRUE(jce_ui_content_init(&compat,fs,0));
    void *data=(void *)1;uint64_t n=5;
    TEST_ASSERT_EQUAL_INT(JCE_FS_PAK_READ_ABSENT,jce_ui_content_read(&strict,"ui/hud.rcss",64,&data,&n));
    TEST_ASSERT_NULL(data);TEST_ASSERT_EQUAL_UINT64(0,n);
    assert_read(&compat,"ui/hud.rcss","host-poison");
    oom=true;closes=0;
    TEST_ASSERT_EQUAL_INT(JCE_FS_PAK_READ_FAILED,jce_ui_content_read(&compat,"ui/hud.rcss",64,&data,&n));
    TEST_ASSERT_NULL(data);TEST_ASSERT_EQUAL_UINT64(0,n);TEST_ASSERT_EQUAL_UINT(1,closes);
    oom=false;jce_fs_destroy(fs);jce_fs_destroy(host);
    TEST_ASSERT_TRUE(jce_fs_host_remove_file(path));
}
static void test_host_root_copies_input_and_reinitializes_without_old_bytes(void)
{
    char a[1400], b[1400], supplied[1600];
    host_root("root-a", a);
    host_root("root-b", b);
    host_write(a, "ui/hud.rcss", "root-A", 6);
    host_write(b, "ui/hud.rcss", "root-B", 6);
    int n = snprintf(supplied, sizeof supplied, "%s/images/../.", a);
    TEST_ASSERT_TRUE(n > 0 && (size_t)n < sizeof supplied);
    JceUIContentSource source = {0}, other = {0};
    TEST_ASSERT_TRUE(jce_ui_content_init_host_root(&source, supplied));
    TEST_ASSERT_TRUE(jce_ui_content_bound(&source));
    /* Reuse the caller's storage for another valid root after binding. */
    memcpy(supplied, b, strlen(b) + 1);
    TEST_ASSERT_TRUE(jce_ui_content_init_host_root(&other, supplied));
    assert_read(&source, "ui/../ui/./hud.rcss", "root-A");
    assert_read(&other, "ui/hud.rcss", "root-B");
    TEST_ASSERT_TRUE(jce_ui_content_init_host_root(&source, b));
    assert_read(&source, "ui/hud.rcss", "root-B");
    assert_read(&other, "ui/hud.rcss", "root-B");
}
static void test_host_root_refusal_clears_previous_binding(void)
{
    char root[1400];
    host_root("refused-root", root);
    host_write(root, "ui/hud.rcss", "old", 3);
    TEST_ASSERT_FALSE(jce_ui_content_init_host_root(NULL, root));
    TEST_ASSERT_FALSE(jce_ui_content_bound(NULL));
    const char *bad[] = {NULL, "", ".", "relative/root", "../root",
        "C:relative", "file://host/root", "root/\ncontrol"};
    JceUIContentSource source = {0};
    for (size_t i = 0; i < sizeof bad / sizeof bad[0]; ++i) {
        TEST_ASSERT_TRUE(jce_ui_content_init_host_root(&source, root));
        TEST_ASSERT_FALSE(jce_ui_content_init_host_root(&source, bad[i]));
        TEST_ASSERT_FALSE(jce_ui_content_bound(&source));
        void *data = (void *)1;
        uint64_t size = 8;
        TEST_ASSERT_EQUAL_INT(JCE_FS_PAK_READ_FAILED,
            jce_ui_content_read(&source, "ui/hud.rcss", 64, &data, &size));
        TEST_ASSERT_NULL(data);
        TEST_ASSERT_EQUAL_UINT64(0, size);
    }
    char overlong[JCE_UI_CONTENT_PATH_CAP + 1];
    memset(overlong, 'a', sizeof overlong - 1);
    overlong[sizeof overlong - 1] = 0;
    TEST_ASSERT_FALSE(jce_ui_content_init_host_root(&source, overlong));
    TEST_ASSERT_FALSE(jce_ui_content_bound(&source));
}
static void test_host_root_never_mixes_global_loose_or_previous_pak_sources(void)
{
    char selected[1400], poison[1400];
    host_root("selected", selected);
    host_root("global-poison", poison);
    host_write(selected, "ui/hud.rcss", "selected", 8);
    host_write(poison, "ui/hud.rcss", "global", 6);
    host_write(poison, "ui/loose-only.rcss", "loose", 5);
    Pak pak = make_pak("ui/pak-only.rcss", "pak", 3);
    JceFileSystem *fs = jce_fs_create(), *global = jce_fs_create();
    TEST_ASSERT_NOT_NULL(fs);
    TEST_ASSERT_NOT_NULL(global);
    TEST_ASSERT_TRUE(jce_fs_mount_pak(fs, pak.archive));
    TEST_ASSERT_TRUE(jce_fs_mount_dir(global, NULL, poison));
    JceUIContentSource source = {0}, compat = {0};
    TEST_ASSERT_TRUE(jce_ui_content_init(&source, fs, JCE_UI_CONTENT_PAK_ONLY));
    assert_read(&source, "ui/pak-only.rcss", "pak");
    TEST_ASSERT_TRUE(jce_ui_content_init_host_root(&source, selected));
    assert_read(&source, "ui/hud.rcss", "selected");
    assert_absent(&source, "ui/loose-only.rcss");
    assert_absent(&source, "ui/pak-only.rcss");
    assert_absent(&source, "ui/missing.rcss");
    TEST_ASSERT_TRUE(jce_ui_content_init(&compat, fs, JCE_UI_CONTENT_VFS_COMPAT));
    assert_read(&compat, "ui/loose-only.rcss", "loose");
    TEST_ASSERT_TRUE(jce_ui_content_init(&source, fs, JCE_UI_CONTENT_PAK_ONLY));
    assert_read(&source, "ui/pak-only.rcss", "pak");
    TEST_ASSERT_EQUAL_UINT(2, decodes);
    jce_fs_destroy(global);
    jce_fs_destroy(fs);
    release_pak(pak);
}
static void test_host_root_png_bytes_are_complete_and_capped(void)
{
    /* Same authored 2x2 PNG used by the actual image-decoder fixture. This
     * content-owner test compares encoded bytes; it does not decode an image. */
    static const uint8_t png[] = {137,80,78,71,13,10,26,10,0,0,0,13,73,72,68,82,
        0,0,0,2,0,0,0,2,8,6,0,0,0,114,182,13,36,0,0,0,18,73,68,65,84,120,156,
        99,248,207,192,240,31,12,129,52,24,0,0,73,200,9,247,249,171,182,13,
        0,0,0,0,73,69,78,68,174,66,96,130};
    char root[1400];
    host_root("png-bytes", root);
    host_write(root, "images/map.png", png, sizeof png);
    JceUIContentSource source = {0};
    TEST_ASSERT_TRUE(jce_ui_content_init_host_root(&source, root));
    void *data = NULL;
    uint64_t size = 0;
    JceFsPakReadResult result = jce_ui_content_read(&source,
        "ui/../images/./map.png", sizeof png, &data, &size);
    bool same = data && size == sizeof png && !memcmp(data, png, sizeof png);
    content_buffer_free(data);
    TEST_ASSERT_EQUAL_INT(JCE_FS_PAK_READ_OK, result);
    TEST_ASSERT_TRUE(same);
    TEST_ASSERT_EQUAL_UINT64(sizeof png, host_limit);
    TEST_ASSERT_EQUAL_UINT64(sizeof png, host_returned);
    TEST_ASSERT_EQUAL_UINT64(sizeof png, host_total);
    TEST_ASSERT_EQUAL_UINT(1, host_frees);
    data = (void *)1;
    size = 9;
    host_frees = 0;
    result = jce_ui_content_read(&source, "images/map.png", 4, &data, &size);
    content_buffer_free(data);
    TEST_ASSERT_EQUAL_INT(JCE_FS_PAK_READ_OVER_LIMIT, result);
    TEST_ASSERT_NULL(data);
    TEST_ASSERT_EQUAL_UINT64(0, size);
    TEST_ASSERT_EQUAL_UINT64(4, host_limit);
    TEST_ASSERT_EQUAL_UINT64(4, host_returned);
    TEST_ASSERT_EQUAL_UINT64(sizeof png, host_total);
    TEST_ASSERT_EQUAL_UINT(1, host_frees);
    short_host_read = true;
    host_frees = 0;
    data = (void *)1;
    size = 9;
    result = jce_ui_content_read(&source, "images/map.png", sizeof png, &data, &size);
    content_buffer_free(data);
    TEST_ASSERT_EQUAL_INT(JCE_FS_PAK_READ_FAILED, result);
    TEST_ASSERT_NULL(data);
    TEST_ASSERT_EQUAL_UINT64(0, size);
    TEST_ASSERT_EQUAL_UINT(1, host_frees);
    short_host_read = false;
    const char *bad[] = {"../images/map.png", "ui/../../images/map.png",
        "/images/map.png", "C:/images/map.png", "file://map.png"};
    unsigned reads = host_reads;
    for (size_t i = 0; i < sizeof bad / sizeof bad[0]; ++i) {
        data = (void *)1;
        size = 9;
        TEST_ASSERT_EQUAL_INT(JCE_FS_PAK_READ_FAILED,
            jce_ui_content_read(&source, bad[i], sizeof png, &data, &size));
        TEST_ASSERT_NULL(data);
        TEST_ASSERT_EQUAL_UINT64(0, size);
    }
    TEST_ASSERT_EQUAL_UINT(reads, host_reads);
}
int main(void)
{
    setvbuf(stdout,NULL,_IONBF,0);
    UNITY_BEGIN();RUN_TEST(test_legacy_descriptor_layout_and_path_admission);
    RUN_TEST(test_fixed_source_and_multi_pak_priority);RUN_TEST(test_source_a_to_b_does_not_keep_old_bytes);
    RUN_TEST(test_size_and_actual_compressed_failure_do_not_fall_back);
    RUN_TEST(test_isolated_miss_rejects_global_host_poison_and_compat_oom_closes);
    RUN_TEST(test_host_root_copies_input_and_reinitializes_without_old_bytes);
    RUN_TEST(test_host_root_refusal_clears_previous_binding);
    RUN_TEST(test_host_root_never_mixes_global_loose_or_previous_pak_sources);
    RUN_TEST(test_host_root_png_bytes_are_complete_and_capped);
    return UNITY_END();
}
