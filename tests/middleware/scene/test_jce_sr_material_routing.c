#include "unity.h"
#include "resource/jce_pak_mount_internal.h"
#include "middleware/scene/jce_sr_internal.h"
#include <jce/os/core/jce_filesystem.h>
#include <jce/resource/jce_archive_writer.h>
#include <jce/resource/jce_pak_loader.h>
#include <jce/renderer/jce_renderer.h>

static JceRenderer *device;
static JceSceneRenderer *owner;
static JceFileSystem *fs;
static JcePakArchive *pak;

void setUp(void) {}
void tearDown(void)
{
    if (owner) jce_scene_renderer_destroy(owner);
    if (device) jce_renderer_destroy(device);
    jce_fs_set_active(NULL);
    if (fs) jce_fs_destroy(fs);
    if (pak) jce_pak_close(pak);
    owner = NULL;
    device = NULL;
    fs = NULL;
    pak = NULL;
}

static void test_material_and_image_share_one_decode_per_colour_space(void)
{
    static const unsigned char pixel[] = {
        0,0,2,0,0,0,0,0,0,0,0,0,1,0,1,0,24,0,8,64,255
    };
    const char textured[] = "{\"albedoMap\":\"colour.tga\"}";
    const char bare[] = "{\"roughness\":0.4}";
    JceArchiveWriter *writer = jce_archive_writer_create(NULL);
    TEST_ASSERT_NOT_NULL(writer);
    TEST_ASSERT_TRUE(jce_archive_writer_add(writer, "m/colour.tga", pixel, sizeof(pixel)));
    TEST_ASSERT_TRUE(jce_archive_writer_add(writer, "m/paint.mat.json", textured, sizeof(textured)-1));
    TEST_ASSERT_TRUE(jce_archive_writer_add(writer, "m/bare.mat.json", bare, sizeof(bare)-1));
    void *bytes = NULL;
    size_t size = 0;
    TEST_ASSERT_TRUE(jce_archive_writer_finish(writer, &bytes, &size));
    jce_archive_writer_destroy(writer);
    pak = jce_pak_open_owned(bytes, size);
    TEST_ASSERT_NOT_NULL(pak);
    device = jce_renderer_create_headless();
    TEST_ASSERT_NOT_NULL(device);
    owner = jce_scene_renderer_create(device, NULL, NULL);
    TEST_ASSERT_NOT_NULL(owner);
    owner->pak = pak;
    jce_pak_register_filesystem_provider_internal();
    fs = jce_fs_create();
    TEST_ASSERT_TRUE(jce_fs_mount_pak(fs, pak));
    jce_fs_set_active(fs);

    sr_resolve_texture2_srgb(owner, "m/bare.mat.json", "m/model.glb");
    sr_resolve_texture2_srgb(owner, NULL, "m/model.glb");
    TEST_ASSERT_EQUAL_INT(0, owner->tex_cache_count);
    sr_resolve_texture2_srgb(owner, "m/paint.mat.json", NULL);
    sr_resolve_texture_srgb(owner, "m/colour.tga");
    TEST_ASSERT_EQUAL_INT(1, owner->tex_cache_count);
    TEST_ASSERT_EQUAL_STRING("m/colour.tga", owner->tex_cache[0].path);
    TEST_ASSERT_TRUE(owner->tex_cache[0].srgb);
    sr_resolve_material_albedo(owner, "m/paint.mat.json", false);
    TEST_ASSERT_EQUAL_INT(2, owner->tex_cache_count);
    TEST_ASSERT_FALSE(owner->tex_cache[1].srgb);
    for (int i = 0; i < 2; ++i) {
        JceAsyncTask *job = owner->tex_cache[i].task;
        TEST_ASSERT_EQUAL_INT(JCE_ASYNC_WAIT_COMPLETED, jce_async_task_wait_timeout(job, 5000));
        TEST_ASSERT_EQUAL_INT(JCE_ASYNC_STATE_SUCCEEDED, jce_async_task_state(job));
    }
    jce_scene_renderer_invalidate_custom_program(owner, NULL);
    sr_resolve_texture2_srgb(owner, "m/bare.mat.json", NULL);
    TEST_ASSERT_EQUAL_STRING("", owner->prog_cache[0].albedo);
    TEST_ASSERT_EQUAL_INT(2, owner->tex_cache_count);
}

int main(void)
{
    UNITY_BEGIN();
    RUN_TEST(test_material_and_image_share_one_decode_per_colour_space);
    return UNITY_END();
}
