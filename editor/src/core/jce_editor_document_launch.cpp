#include "jce_editor_document_launch.h"
#include "jce_editor_external_files.h"
#include "jce_editor_peer.h"
#include <jce/application/jce_args.h>
#include <jce/os/core/jce_filesystem.h>
#include <jce/os/core/jce_log.h>
#include <jce/os/core/jce_path.h>

#include <cstring>
#include <string>
#include <vector>

namespace {
enum class LaunchStatus { idle, requested, invalid };

struct DocumentLaunch {
    std::vector<std::string> documents;
    LaunchStatus status = LaunchStatus::idle;
};

DocumentLaunch launch;

void collect(const char *path, void *user)
{
    auto &batch = *static_cast<DocumentLaunch *>(user);
    if (batch.status == LaunchStatus::invalid)
        return;
    batch.status = LaunchStatus::requested;
    char absolute[jce_editor_external_path_capacity];
    if (batch.documents.size() >= jce_editor_external_max_paths) {
        batch.status = LaunchStatus::invalid;
        LOG_ERROR("editor-launch", "document batch exceeds %u files", jce_editor_external_max_paths);
        return;
    }
    if (!jce_path_is_absolute(path)) {
        char cwd[jce_editor_external_path_capacity];
        if (!jce_fs_host_get_current_dir(cwd, sizeof(cwd)) ||
            !jce_path_join(absolute, sizeof(absolute), cwd[0] ? cwd : "/", path)) {
            batch.status = LaunchStatus::invalid;
            LOG_ERROR("editor-launch", "cannot resolve document in the launch directory: %s", path);
            return;
        }
        path = absolute;
    }
    if (std::strlen(path) >= jce_editor_external_path_capacity) {
        batch.status = LaunchStatus::invalid;
        LOG_ERROR("editor-launch", "document path exceeds the editor path capacity (%u bytes)",
                  jce_editor_external_path_capacity);
        return;
    }
    batch.documents.emplace_back(path);
}
}

void jce_editor_document_launch_begin(bool active)
{
    launch = {};
    jce_args_on_open_file(active ? collect : nullptr, active ? &launch : nullptr);
}

bool jce_editor_document_launch_requested()
{
    return launch.status == LaunchStatus::requested;
}

void jce_editor_document_launch_open()
{
    if (jce_editor_document_launch_requested() && !launch.documents.empty() &&
        !jce_editor_external_open_batch(launch.documents))
        LOG_ERROR("editor-launch", "could not queue the requested document batch");
    launch.documents.clear();
}

bool jce_editor_external_launch_forward(void *)
{
    return jce_editor_document_launch_requested() && !launch.documents.empty() &&
           jce_editor_peer_send(launch.documents);
}
