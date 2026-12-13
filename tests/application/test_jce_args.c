#include <jce/application/jce_args.h>

#include "unity.h"
#include <string.h>

void setUp(void) {}
void tearDown(void) {}

static void test_startup_scene_accepts_split_option(void)
{
    char arg0[] = "game";
    char arg1[] = "--scene";
    char arg2[] = "scenes/black_hole_lab.scene.json";
    char *argv[] = {arg0, arg1, arg2};
    char out[128];

    jce_args_stash(3, argv);

    TEST_ASSERT_TRUE(jce_args_get_startup_scene(out, sizeof(out)));
    TEST_ASSERT_EQUAL_STRING("scenes/black_hole_lab.scene.json", out);
}

static void test_startup_scene_accepts_joined_option(void)
{
    char arg0[] = "game";
    char arg1[] = "--scene=scenes/black_hole_lab.scene.json";
    char *argv[] = {arg0, arg1};
    char out[128];

    jce_args_stash(2, argv);

    TEST_ASSERT_TRUE(jce_args_get_startup_scene(out, sizeof(out)));
    TEST_ASSERT_EQUAL_STRING("scenes/black_hole_lab.scene.json", out);
}

static void test_startup_scene_rejects_host_path_escape(void)
{
    char arg0[] = "game";
    char arg1[] = "--scene=../outside.scene.json";
    char *argv[] = {arg0, arg1};
    char out[128] = "unchanged";

    jce_args_stash(2, argv);

    TEST_ASSERT_FALSE(jce_args_get_startup_scene(out, sizeof(out)));
    TEST_ASSERT_EQUAL_STRING("unchanged", out);
}

static void test_shader_dev_dir_accepts_joined_option(void)
{
    char arg0[] = "game";
    char arg1[] = "--shader-dir=D:/build/project-shaders";
    char *argv[] = {arg0, arg1};
    char out[128];

    jce_args_stash(2, argv);

    TEST_ASSERT_TRUE(jce_args_get_shader_dev_dir(out, sizeof(out)));
    TEST_ASSERT_EQUAL_STRING("D:/build/project-shaders", out);
}


static const char *received[32];
static void record_file(const char *path, void *user)
{
    int *count = user;
    TEST_ASSERT_LESS_THAN_INT(32, *count);
    received[(*count)++] = path;
}

static void test_documents_keep_unicode_order_and_option_ownership(void)
{
    char *argv[] = {"editor", "--dev", "asset root", "--scene", "maps/test.scene",
        "--shader-dir", "compiled shaders", "--unknown", "images/\xe8\x8c\xb6 1.png",
        "--dev=other", "--", "--scene=literal", "-second.jbundle", ""};
    char out[128];
    int count = 0;
    jce_args_on_open_file(record_file, &count);
    jce_args_stash((int)(sizeof(argv) / sizeof(argv[0])), argv);
    TEST_ASSERT_EQUAL_INT(3, count);
    TEST_ASSERT_EQUAL_STRING(argv[8], received[0]);
    TEST_ASSERT_EQUAL_STRING("--scene=literal", received[1]);
    TEST_ASSERT_EQUAL_STRING("-second.jbundle", received[2]);
    TEST_ASSERT_TRUE(jce_args_get_dev_assets(out, sizeof(out)));
    TEST_ASSERT_EQUAL_STRING("asset root", out);
    TEST_ASSERT_TRUE(jce_args_get_startup_scene(out, sizeof(out)));
    TEST_ASSERT_EQUAL_STRING("maps/test.scene", out);
    TEST_ASSERT_TRUE(jce_args_get_shader_dev_dir(out, sizeof(out)));
    TEST_ASSERT_EQUAL_STRING("compiled shaders", out);

    char *literal[] = {"editor", "--", "--dev"};
    jce_args_stash(3, literal);
    TEST_ASSERT_FALSE(jce_args_has_dev());
    TEST_ASSERT_EQUAL_INT(3, count); /* One-shot callback. */
}

static void test_documents_are_not_truncated_to_the_runtime_option_snapshot(void)
{
    char long_path[1024];
    memset(long_path, 'a', sizeof(long_path) - 1);
    long_path[sizeof(long_path) - 1] = '\0';
    char *argv[25] = {"editor"};
    for (int i = 1; i < 24; ++i)
        argv[i] = "asset.png";
    argv[24] = long_path;
    int count = 0;
    jce_args_on_open_file(record_file, &count);
    jce_args_stash(25, argv);
    TEST_ASSERT_EQUAL_INT(24, count);
    TEST_ASSERT_EQUAL_STRING(long_path, received[23]);
}

int main(void)
{
    UNITY_BEGIN();
    RUN_TEST(test_startup_scene_accepts_split_option);
    RUN_TEST(test_startup_scene_accepts_joined_option);
    RUN_TEST(test_startup_scene_rejects_host_path_escape);
    RUN_TEST(test_shader_dev_dir_accepts_joined_option);
    RUN_TEST(test_documents_keep_unicode_order_and_option_ownership);
    RUN_TEST(test_documents_are_not_truncated_to_the_runtime_option_snapshot);
    return UNITY_END();
}
