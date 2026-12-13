#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include <doctest.h>
#include "core/jce_editor_document_launch.h"
#include "core/jce_editor_external_files.h"
#include "core/jce_editor_peer.h"
#include <jce/application/jce_args.h>
#include <jce/os/core/jce_filesystem.h>
#include <jce/os/core/jce_path.h>

namespace {
std::vector<std::string> opened, forwarded;
int batch_calls = 0;
bool acknowledge = true;

void start(std::vector<std::string> args, bool gui = true)
{
    opened.clear();
    forwarded.clear();
    batch_calls = 0;
    std::vector<char *> argv;
    for (auto &arg : args)
        argv.push_back(arg.data());
    jce_editor_document_launch_begin(gui);
    jce_args_stash(static_cast<int>(argv.size()), argv.data());
}
}

bool jce_editor_external_open_batch(const std::vector<std::string> &paths)
{
    ++batch_calls;
    opened = paths;
    return true;
}
bool jce_editor_peer_send(const std::vector<std::string> &paths)
{
    forwarded = paths;
    return acknowledge;
}

TEST_CASE("cold and duplicate launches preserve exactly one argument batch")
{
    const char *relative = "assets/\xe8\x8c\xb6 image.png";
    const char *absolute = "/external/file with space.scene";
    start({"editor", "--shader-dir", "compiled", "--", relative, absolute});
    char cwd[512], joined[512];
    REQUIRE(jce_fs_host_get_current_dir(cwd, sizeof(cwd)));
    REQUIRE(jce_path_join(joined, sizeof(joined), cwd[0] ? cwd : "/", relative));
    const std::vector<std::string> expected = {joined, absolute};
    CHECK(jce_editor_document_launch_requested());
    acknowledge = false;
    CHECK_FALSE(jce_editor_external_launch_forward(nullptr));
    acknowledge = true;
    CHECK(jce_editor_external_launch_forward(nullptr));
    CHECK(forwarded == expected);
    jce_editor_document_launch_open();
    CHECK(opened == expected);
    CHECK(batch_calls == 1);
    CHECK(jce_editor_document_launch_requested());
    CHECK_FALSE(jce_editor_external_launch_forward(nullptr));
}

TEST_CASE("disabled launch and malformed or oversize batches expose no partial files")
{
    std::vector<std::string> too_many(jce_editor_external_max_paths + 2, "/a");
    auto check_refusal = [] {
        CHECK_FALSE(jce_editor_document_launch_requested());
        CHECK_FALSE(jce_editor_external_launch_forward(nullptr));
        jce_editor_document_launch_open();
        CHECK(batch_calls == 0);
        CHECK(forwarded.empty());
    };
    start({"editor", "--dev", "assets"});
    check_refusal();
    start({"editor", "/a"}, false);
    check_refusal();
    start({"editor", "/good", "/" + std::string(jce_editor_external_path_capacity, 'a')});
    check_refusal();
    start(too_many);
    check_refusal();
}
