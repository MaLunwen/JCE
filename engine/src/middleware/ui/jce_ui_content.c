#include "jce_ui_content.h"
#include <jce/middleware/ui/jce_ui.h>
#include <jce/os/core/jce_alloc.h>
#include <jce/os/core/jce_path.h>
#include <string.h>
#include <stddef.h>
#include <stdint.h>

bool jce_ui_content_init(JceUIContentSource *source,
    const JceFileSystem *fs, uint32_t policy)
{
    if (!source) return false;
    memset(source, 0, sizeof *source);
    if (!fs || (policy != JCE_UI_CONTENT_VFS_COMPAT &&
                policy != JCE_UI_CONTENT_PAK_ONLY)) return false;
    source->fs = fs;
    source->policy = policy;
    return true;
}
/* The OS/path owner admits native absolute roots. This source owns its copy,
 * while the existing host reader owns bounded allocation and release. */
bool jce_ui_content_init_host_root(JceUIContentSource *source, const char *root)
{
    size_t length = 0;
    if (!source) return false;
    memset(source, 0, sizeof *source);
    if (!root) return false;
    for (; length < sizeof source->host_root && root[length]; ++length) {
        const unsigned char c = (unsigned char)root[length];
        if (c < 32u || c == 127u) return false;
    }
    if (!length || length == sizeof source->host_root ||
        !jce_path_normalize_host_absolute(source->host_root,
            sizeof source->host_root, root) ||
        !jce_fs_host_exists_dir(source->host_root)) {
        memset(source, 0, sizeof *source);
        return false;
    }
    return true;
}
bool jce_ui_content_path(const char *path, char out[JCE_UI_CONTENT_PATH_CAP])
{
    if (!path || !out) return false;
    out[0] = '\0';
    size_t length = 0;
    for (; length < JCE_UI_CONTENT_PATH_CAP && path[length]; ++length) {
        const unsigned char c = (unsigned char)path[length];
        if (c < 32u || c == 127u || c == ':') return false;
    }
    if (!length || length == JCE_UI_CONTENT_PATH_CAP || jce_path_is_absolute(path)) return false;
    if (!jce_path_normalize(out, JCE_UI_CONTENT_PATH_CAP, path)) return false;
    return out[0] && out[0] != '/' && !(out[0] == '.' &&
        (!out[1] || (out[1] == '.' && (!out[2] || out[2] == '/'))));
}
JceFsPakReadResult jce_ui_content_read(const JceUIContentSource *source,
    const char *path, uint64_t limit, void **data, uint64_t *size)
{
    if (data) *data = NULL;
    if (size) *size = 0;
    char key[JCE_UI_CONTENT_PATH_CAP];
    if (!jce_ui_content_bound(source) || !data || !limit ||
        !jce_ui_content_path(path, key)) return JCE_FS_PAK_READ_FAILED;
    if (source->host_root[0]) {
        char host[JCE_UI_CONTENT_PATH_CAP];
        uint64_t read = 0, total = 0;
        if (!jce_path_join(host, sizeof host, source->host_root, key))
            return JCE_FS_PAK_READ_FAILED;
        void *buffer = jce_fs_host_read_capped(host, limit, &read, &total);
        if (total > limit || total > SIZE_MAX - 1u) {
            jce_fs_buffer_free(buffer);
            return JCE_FS_PAK_READ_OVER_LIMIT;
        }
        if (!buffer) return jce_fs_host_exists_file(host)
            ? JCE_FS_PAK_READ_FAILED : JCE_FS_PAK_READ_ABSENT;
        if (read != total || read > limit) {
            jce_fs_buffer_free(buffer);
            return JCE_FS_PAK_READ_FAILED;
        }
        *data = buffer;
        if (size) *size = read;
        return JCE_FS_PAK_READ_OK;
    }
    if (source->policy == JCE_UI_CONTENT_PAK_ONLY)
        return jce_fs_read_pak_bounded(source->fs, key, limit, data, size);
    if (source->policy != JCE_UI_CONTENT_VFS_COMPAT) return JCE_FS_PAK_READ_FAILED;
    JceFile *file = jce_fs_open(source->fs, key);
    if (!file) return JCE_FS_PAK_READ_ABSENT;
    const uint64_t bytes = jce_fs_size(file);
    if (bytes > limit || bytes > SIZE_MAX - 1u) {
        jce_fs_close(file);
        return JCE_FS_PAK_READ_OVER_LIMIT;
    }
    unsigned char *buffer = (unsigned char *)jce_malloc((size_t)bytes + 1u);
    if (!buffer) { jce_fs_close(file); return JCE_FS_PAK_READ_FAILED; }
    const uint64_t read = jce_fs_read(file, buffer, bytes);
    jce_fs_close(file);
    if (read != bytes) { jce_free(buffer); return JCE_FS_PAK_READ_FAILED; }
    buffer[bytes] = 0;
    *data = buffer;
    if (size) *size = bytes;
    return JCE_FS_PAK_READ_OK;
}
