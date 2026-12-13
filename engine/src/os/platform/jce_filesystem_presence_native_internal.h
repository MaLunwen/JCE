/* Private host metadata adapter, compiled first in the Core FS owner so strict
 * C99 exposes lstat on POSIX. No file/device open or directory enumeration. */
#ifndef JCE_FILESYSTEM_PRESENCE_NATIVE_INTERNAL_H
#define JCE_FILESYSTEM_PRESENCE_NATIVE_INTERNAL_H
#if !defined(_WIN32) && !defined(_POSIX_C_SOURCE) && !defined(_XOPEN_SOURCE)
#define _POSIX_C_SOURCE 200809L
#endif
#include <jce/os/core/jce_filesystem.h>
#include <jce/os/core/jce_alloc.h>
#if JCE_PLATFORM_WINDOWS
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#elif JCE_PLATFORM_LINUX || JCE_PLATFORM_APPLE || JCE_PLATFORM_ANDROID || JCE_PLATFORM_WEB
#include <sys/stat.h>
#include <errno.h>
#endif

static inline JceFsHostEntryKind jce_fs_native_entry_internal(
    const char *path, bool follow_posix_link, bool *absent)
{
    *absent = false;
    if (!path || !path[0]) return JCE_FS_HOST_ENTRY_OTHER;
#if JCE_PLATFORM_WINDOWS
    (void)follow_posix_link;
    const int count = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, path, -1, NULL, 0);
    if (count <= 0 || (size_t)count > SIZE_MAX / sizeof(WCHAR)) return JCE_FS_HOST_ENTRY_OTHER;
    WCHAR *wide = jce_malloc((size_t)count * sizeof(*wide));
    if (!wide) return JCE_FS_HOST_ENTRY_OTHER;
    if (MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, path, -1, wide, count) != count) {
        jce_free(wide);
        return JCE_FS_HOST_ENTRY_OTHER;
    }
    WIN32_FILE_ATTRIBUTE_DATA info;
    const BOOL ok = GetFileAttributesExW(wide, GetFileExInfoStandard, &info);
    const DWORD error = ok ? ERROR_SUCCESS : GetLastError();
    jce_free(wide);
    if (!ok) {
        *absent = error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND;
        return JCE_FS_HOST_ENTRY_OTHER;
    }
    if (info.dwFileAttributes & (FILE_ATTRIBUTE_DEVICE | FILE_ATTRIBUTE_OFFLINE |
                                FILE_ATTRIBUTE_REPARSE_POINT)) return JCE_FS_HOST_ENTRY_OTHER;
    return info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY
        ? JCE_FS_HOST_ENTRY_DIRECTORY : JCE_FS_HOST_ENTRY_FILE;
#elif JCE_PLATFORM_LINUX || JCE_PLATFORM_APPLE || JCE_PLATFORM_ANDROID || JCE_PLATFORM_WEB
    struct stat info;
    if ((follow_posix_link ? stat(path, &info) : lstat(path, &info)) != 0) {
        *absent = errno == ENOENT;
        return JCE_FS_HOST_ENTRY_OTHER;
    }
    if (S_ISREG(info.st_mode)) return JCE_FS_HOST_ENTRY_FILE;
    if (S_ISDIR(info.st_mode)) return JCE_FS_HOST_ENTRY_DIRECTORY;
    return JCE_FS_HOST_ENTRY_OTHER;
#else
    (void)follow_posix_link;
    return JCE_FS_HOST_ENTRY_OTHER;
#endif
}

static inline JceFsPresence jce_fs_native_probe_read_internal(const char *path)
{
    bool absent;
    const JceFsHostEntryKind kind = jce_fs_native_entry_internal(path, true, &absent);
    if (absent) return JCE_FS_PRESENCE_ABSENT;
    return kind == JCE_FS_HOST_ENTRY_FILE ? JCE_FS_PRESENCE_PRESENT : JCE_FS_PRESENCE_UNKNOWN;
}
#endif
