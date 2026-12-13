/* Context-bound content reads; no active/global filesystem mutation. */
#ifndef JCE_UI_CONTENT_H
#define JCE_UI_CONTENT_H
#include <jce/os/core/jce_filesystem.h>
#include <stdint.h>
#include <stdbool.h>
JCE_EXTERN_C_BEGIN
#define JCE_UI_CONTENT_PATH_CAP 1024u
#define JCE_UI_CONTENT_DOCUMENT_BYTES (4u * 1024u * 1024u)
#define JCE_UI_CONTENT_IMAGE_BYTES (16u * 1024u * 1024u)
#define JCE_UI_CONTENT_FONT_BYTES (64u * 1024u * 1024u)
#define JCE_UI_CONTENT_IMAGE_DIMENSION 16384u
#define JCE_UI_CONTENT_IMAGE_PIXELS (16u * 1024u * 1024u)
typedef struct JceUIContentSource {
    const JceFileSystem *fs; /* borrowed; immutable for its UI context lifetime */
    uint32_t policy;
    char host_root[JCE_UI_CONTENT_PATH_CAP]; /* owned; immutable for a context */
} JceUIContentSource;
bool jce_ui_content_init(JceUIContentSource *source,
    const JceFileSystem *fs, uint32_t policy);
bool jce_ui_content_init_host_root(JceUIContentSource *source, const char *root);
static inline bool jce_ui_content_bound(const JceUIContentSource *source)
{
    return source && (source->fs || source->host_root[0]);
}
bool jce_ui_content_path(const char *path, char out[JCE_UI_CONTENT_PATH_CAP]);
/* Success owns *data, released with jce_fs_buffer_free. No cache survives a ctx.
 * Decode-failed/oversize first PAK matches never fall back to a lower-priority
 * source. Same-size stored payload CRC verification is not supplied by this
 * provider contract; product deep inspection remains a separate gate. */
JceFsPakReadResult jce_ui_content_read(const JceUIContentSource *source,
    const char *path, uint64_t limit, void **data, uint64_t *size);
JCE_EXTERN_C_END
#endif
