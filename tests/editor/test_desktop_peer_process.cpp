// Separate processes exercise the actual singleton, files, nonce, acknowledgement
// and cleanup. Only profile selection and the editor's final queue are test ports.
#include "jce_editor_peer.h"
#include "jce_editor_external_files.h"
#include "jce_editor_config.h"
#include <jce/os/core/jce_filesystem.h>
#include <jce/os/core/jce_path.h>
#include <jce/os/core/jce_timer.h>
#include <jce/os/core/jce_thread.h>
#include <jce/os/platform/jce_single_instance.h>
#include <cstdio>
#include <cstring>

static std::string profile, receipt;
bool jce_editor_dotjce_path(const char *name, char *out, size_t cap)
{
    return jce_path_join(out, cap, profile.c_str(), name);
}
bool jce_editor_external_open_batch(const std::vector<std::string>& paths)
{
    if (paths.size() != 2 || paths[1] != profile + "/asset-\xc3\xa9.txt") return false;
    const auto line = paths[0] + "\n";
    return jce_fs_host_append(receipt.c_str(), line.data(), line.size());
}
int main(int argc, char **argv)
{
    if (argc != 5) return 2;
    profile = argv[2];
    char group[96];
    if (!jce_single_instance_profile_identity(profile.c_str(), group, sizeof(group))) return 8;
    if (std::strcmp(argv[1], "identity") == 0) {
        std::puts(group);
        return 0;
    }
    receipt = profile + "/received";
    if (std::strcmp(argv[1], "receive") == 0) {
        if (!jce_single_instance_lock(group)) return 3;
        jce_editor_peer_start();
        const auto stop = profile + "/stop";
        const auto deadline = jce_time_ticks_ms() + 15000;
        while (jce_time_ticks_ms() < deadline && !jce_fs_host_exists_file(stop.c_str())) {
            jce_editor_peer_poll();
            jce_thread_sleep_ms(20);
        }
        jce_editor_peer_stop();
        jce_single_instance_unlock();
        return jce_fs_host_exists_file(stop.c_str()) ? 0 : 4;
    }
    if (jce_single_instance_lock(group)) return 5;
    if (std::strcmp(argv[1], "reject") == 0)
        return jce_editor_peer_send({profile + "/wrong"}) ? 6 : 0;
    return jce_editor_peer_send({profile + "/" + argv[4], profile + "/asset-\xc3\xa9.txt"}) ? 0 : 7;
}
