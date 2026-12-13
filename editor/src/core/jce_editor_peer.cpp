// Second launches deliver one batch to the same user's running editor.
// Each owner publishes a fresh nonce. A request for a previous session
// cannot be replayed, and the sender requires an explicit queue receipt.
#include "jce_editor_peer.h"
#include "jce_editor_config.h"
#include "jce_editor_external_files.h"
#include <jce/os/core/jce_filesystem.h>
#include <jce/os/core/jce_path.h>
#include <jce/os/core/jce_thread.h>
#include <jce/os/platform/jce_entropy.h>
#include <jce/os/platform/jce_single_instance.h>
#include <jce/os/core/jce_timer.h>
#include <string_view>

namespace {

constexpr size_t max_files = jce_editor_external_max_paths;
constexpr size_t max_bytes = 128 * 1024;
constexpr size_t nonce_length = 32;
struct PeerSession {
    std::string inbox;
    std::string id;
    uint64_t next_poll = 0;
};
PeerSession peer;

std::string inbox_path()
{
    char dir[1024] = {};
    uint32_t scope;
    if (!jce_single_instance_session_id(&scope)) return {};
    const auto leaf = "desktop-open-" + std::to_string(scope);
    if (!jce_editor_dotjce_path(leaf.c_str(), dir, sizeof dir) ||
        !jce_path_is_absolute(dir)) return {};
    return dir;
}

std::string nonce()
{
    unsigned char bytes[16];
    if (!jce_host_random_bytes(bytes, sizeof bytes)) return {};
    const char digits[] = "0123456789abcdef";
    std::string hex;
    for (unsigned char b : bytes) {
        hex += digits[b >> 4];
        hex += digits[b & 15];
    }
    return hex;
}

bool is_nonce(std::string_view s)
{
    return s.size() == nonce_length &&
        s.find_first_not_of("0123456789abcdef") == std::string_view::npos;
}

std::string read_bounded(const std::string& file, size_t cap)
{
    uint64_t size = 0, total = 0;
    void *bytes = jce_fs_host_read_capped(file.c_str(), cap, &size, &total);
    std::string value;
    if (bytes && size == total && size <= cap)
        value.assign(static_cast<const char *>(bytes), static_cast<size_t>(size));
    jce_fs_buffer_free(bytes);
    return value;
}

std::string read_session(const std::string& directory)
{
    const auto file = directory + "/owner";
    if (!jce_fs_host_exists_file(file.c_str())) return {};
    auto id = read_bounded(file, nonce_length);
    return is_nonce(id) ? id : std::string{};
}

bool request_name(std::string_view s)
{
    return s.size() > 65 && s[32] == '-' && is_nonce(s.substr(0,32)) &&
        is_nonce(s.substr(33,32));
}

bool discard_retired(const char *name, bool directory, void *)
{
    const std::string_view leaf(name);
    if (!directory && request_name(leaf)) {
        const auto suffix = leaf.substr(65);
        if (suffix == ".req" || suffix == ".run" || suffix == ".ack" ||
            suffix == ".cancel" || suffix == ".req.tmp" || suffix == ".ack.tmp")
            jce_fs_host_remove_file((peer.inbox + "/" + name).c_str());
    }
    return true;
}

bool list_requests(const char *name, bool directory, void *user)
{
    auto& pending = *static_cast<std::vector<std::string> *>(user);
    const std::string_view leaf(name);
    if (!directory && request_name(leaf) && leaf.substr(65) == ".req" &&
        leaf.substr(0,32) == peer.id)
        pending.emplace_back(peer.inbox + "/" + std::string(leaf.substr(0,65)));
    return pending.size() < 8;
}

bool enqueue(const std::string& data)
{
    std::vector<std::string> paths;
    for (size_t i = 0; i < data.size();) {
        const auto end = data.find('\0', i);
        if (end == std::string::npos || end == i || paths.size() == max_files) return false;
        paths.emplace_back(data.substr(i, end-i));
        if (!jce_path_is_absolute(paths.back().c_str())) return false;
        i = end + 1;
    }
    return !paths.empty() && jce_editor_external_open_batch(paths);
}
}

void jce_editor_peer_start()
{
    if (!peer.id.empty() || !jce_single_instance_is_locked()) return;
    const auto dir = inbox_path();
    const auto id = nonce();
    if (dir.empty() || id.empty()) return;
    char parent[1024];
    if (!jce_path_parent(parent,sizeof(parent),dir.c_str()) || !jce_fs_host_create_directory(parent)) return;
    if (!jce_single_instance_prepare_inbox(dir.c_str())) return;
    peer.inbox = dir;
    jce_fs_host_remove_file((dir + "/owner").c_str());
    jce_fs_host_list_dir(dir.c_str(), discard_retired, nullptr);
    if (jce_fs_host_write_all_atomic((dir + "/owner").c_str(), id.data(), id.size())) {
        peer.id = id;
        peer.next_poll = jce_time_ticks_ms();
    }
}

void jce_editor_peer_poll()
{
    if (peer.id.empty() || jce_time_ticks_ms() < peer.next_poll) return;
    peer.next_poll = jce_time_ticks_ms() + 200;
    std::vector<std::string> pending;
    jce_fs_host_list_dir(peer.inbox.c_str(), list_requests, &pending);
    for (const auto& key : pending) {
        const auto work = key + ".run";
        // Claim competes with sender cancellation using one atomic rename.
        if (!jce_fs_host_rename((key + ".req").c_str(), work.c_str())) continue;
        const auto data = read_bounded(work, max_bytes);
        const char reply = enqueue(data) ? '1' : '0';
        jce_fs_host_write_all_atomic((key + ".ack").c_str(), &reply, 1);
        jce_fs_host_remove_file(work.c_str());
    }
}

void jce_editor_peer_stop()
{
    if (!peer.id.empty() && read_session(peer.inbox) == peer.id)
        jce_fs_host_remove_file((peer.inbox + "/owner").c_str());
    peer.id.clear();
    peer.inbox.clear();
}

bool jce_editor_peer_send(const std::vector<std::string>& paths)
{
    if (paths.empty() || paths.size() > max_files) return false;
    std::string data;
    for (const auto& p : paths) {
        if (!jce_path_is_absolute(p.c_str()) || p.find('\0') != std::string::npos ||
            p.size() >= max_bytes - data.size()) return false;
        data.append(p).push_back('\0');
    }
    const auto directory = inbox_path();
    const auto id = nonce();
    if (directory.empty() || id.empty()) return false;
    const auto limit = jce_time_ticks_ms() + 15000;
    while (jce_time_ticks_ms() < limit) {
        auto host = read_session(directory);
        if (host.empty()) {
            jce_thread_sleep_ms(60);
            continue;
        }
        if (!jce_single_instance_prepare_inbox(directory.c_str())) return false;
        const auto key = directory + "/" + host + "-" + id;
        const auto request = key + ".req", ack = key + ".ack";
        if (!jce_fs_host_write_all_atomic(request.c_str(), data.data(), data.size())) return false;
        do {
            if (jce_fs_host_exists_file(ack.c_str())) {
                const bool accepted = read_bounded(ack, 1) == "1";
                jce_fs_host_remove_file(ack.c_str());
                return accepted;
            }
            if (read_session(directory) != host) break;
            jce_thread_sleep_ms(40);
        } while (jce_time_ticks_ms() < limit);
        // If the primary already claimed this request, never replay it.
        const auto withdrawn = key + ".cancel";
        if (!jce_fs_host_rename(request.c_str(), withdrawn.c_str())) return false;
        jce_fs_host_remove_file(withdrawn.c_str());
    }
    return false;
}
