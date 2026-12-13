/*
 * JCE internal project-generated cache ownership check.
 *
 * Deletion admission must check more than a string-prefix: on Windows
 * the project loader emits backslashes, whereas the project build target
 * appends "/build/<platform>-<arch>".  This header is editor-private;
 * no engine ABI or project-specific path is introduced.
 *
 * All probes fail closed. A CMake-generated build directory needs its
 * own CMakeCache.txt naming the project and must physically reside in the
 * project's ordinary build directory. Symlink/reparse-like traversal is
 * refused before a recursive deletion is ever requested.
 */
#ifndef JCE_PROJECT_BUILD_CACHE_GUARD_H
#define JCE_PROJECT_BUILD_CACHE_GUARD_H

#include <jce/os/core/jce_defs.h>
#include <algorithm>
#include <filesystem>
#include <fstream>
#include <string>
#include <string_view>
#include <system_error>

namespace jce_project_build_cache_guard {
namespace fs = std::filesystem;

// Project/config paths are JCE UTF-8, including non-ASCII user directories.
// char8_t selects the filesystem's UTF-8 path constructor on Windows.
inline fs::path utf8_path(std::string_view value)
{
    return fs::path(std::u8string(
        reinterpret_cast<const char8_t *>(value.data()), value.size()));
}

inline std::string slash_normalized(std::string value)
{
    std::replace(value.begin(), value.end(), '\\', '/');
#if JCE_PLATFORM_WINDOWS
    // Only ASCII folding: never modify a user's non-ASCII directory names.
    for (char &c : value)
        if (c >= 'A' && c <= 'Z') c = char(c - 'A' + 'a');
#endif
    while (value.size() > 1u && value.back() == '/') value.pop_back();
    return value;
}

inline bool has_parent_or_dot_segment(std::string_view path)
{
    size_t cursor = 0;
    while (cursor < path.size()) {
        const size_t end = path.find('/', cursor);
        const size_t length = (end == std::string_view::npos)
                                ? path.size() - cursor : end - cursor;
        const std::string_view part = path.substr(cursor, length);
        if (part == "." || part == "..") return true;
        if (end == std::string_view::npos) break;
        cursor = end + 1;
    }
    return false;
}

// Pure lexical part; also unit-testable with Windows paths on Unix hosts.
inline bool lexical_member(const std::string &project,
                           const std::string &build_dir)
{
    const std::string owner = slash_normalized(project);
    const std::string child = slash_normalized(build_dir);
    if (owner.empty() || child.empty() || has_parent_or_dot_segment(owner) ||
        has_parent_or_dot_segment(child))
        return false;
    const std::string prefix = owner + "/build/";
    if (child.compare(0, prefix.size(), prefix) != 0)
        return false;
    const std::string leaf = child.substr(prefix.size());
    if (leaf.empty() || leaf.front() == '-' || leaf.find('-') == std::string::npos)
        return false;
    for (const unsigned char c : leaf) {
        if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
              (c >= '0' && c <= '9') || c == '_' || c == '-'))
            return false;
    }
    return true;
}

inline bool cmake_cache_identifies_project(const fs::path &cache,
                                           const fs::path &project)
{
    std::error_code ec;
    if (!fs::is_regular_file(cache, ec) || ec) return false;
    const auto bytes = fs::file_size(cache, ec);
    if (ec || bytes == 0u || bytes > 4u * 1024u * 1024u) return false;
    std::ifstream source(cache, std::ios::binary);
    if (!source) return false;
    static constexpr std::string_view kMarker = "CMAKE_HOME_DIRECTORY:INTERNAL=";
    size_t hits = 0;
    std::string line;
    while (std::getline(source, line)) {
        if (line.compare(0, kMarker.size(), kMarker) != 0) continue;
        if (!line.empty() && line.back() == '\r') line.pop_back();
        const fs::path candidate = utf8_path(line.substr(kMarker.size()));
        if (!candidate.is_absolute()) return false;
        ec.clear();
        if (!fs::equivalent(candidate, project, ec) || ec) return false;
        ++hits;
    }
    return hits == 1u;
}

inline bool owns(const std::string &project, const std::string &build_dir)
{
    if (!lexical_member(project, build_dir)) return false;
    const fs::path root = utf8_path(project);
    const fs::path target = utf8_path(build_dir);
    if (!root.is_absolute() || !target.is_absolute()) return false;
    std::error_code ec;
    const fs::path real_root = fs::canonical(root, ec);
    if (ec) return false;
    const fs::path build_root = root / "build";
    ec.clear();
    if (fs::is_symlink(fs::symlink_status(build_root, ec)) || ec) return false;
    ec.clear();
    if (fs::is_symlink(fs::symlink_status(target, ec)) || ec) return false;
    ec.clear();
    const fs::path real_target = fs::canonical(target, ec);
    if (ec || real_target.parent_path() != real_root / "build") return false;
    ec.clear();
    if (!fs::is_directory(target / "CMakeFiles", ec) || ec) return false;
    if (!cmake_cache_identifies_project(target / "CMakeCache.txt", root))
        return false;

    // Never pass linked or special file entries to a recursive remove API.
    // The iterator does not follow directory links; the symlink-status check
    // rejects them, and unexpected entry classes are refused as well.
    size_t count = 0;
    fs::recursive_directory_iterator it(target, fs::directory_options::none, ec);
    if (ec) return false;
    const fs::recursive_directory_iterator end{};
    while (it != end) {
        if (++count > 100000u) return false;
        ec.clear();
        const auto status = it->symlink_status(ec);
        if (ec || fs::is_symlink(status) ||
            (!fs::is_regular_file(status) && !fs::is_directory(status)))
            return false;
        it.increment(ec);
        if (ec) return false;
    }
    return true;
}

}  // namespace jce_project_build_cache_guard

#endif  // JCE_PROJECT_BUILD_CACHE_GUARD_H
