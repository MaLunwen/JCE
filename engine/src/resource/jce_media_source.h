#ifndef JCE_MEDIA_SOURCE_H
#define JCE_MEDIA_SOURCE_H

#include <jce/os/core/jce_str.h>
#include <string.h>

/* These source formats have special cook policies. Accept either a path or
 * the bare extension supplied by the CLI cooker's type dispatcher. */
typedef enum {
    JCE_MEDIA_OTHER, JCE_MEDIA_HEIF, JCE_MEDIA_MIDI
} JceMediaSource;

static inline JceMediaSource jce_media_source(const char *path)
{
    if (!path) return JCE_MEDIA_OTHER;
    const char *dot = strrchr(path, '.');
    const char *ext = dot ? dot + 1 : path;
    if (!jce_strcasecmp(ext, "heic") || !jce_strcasecmp(ext, "heif"))
        return JCE_MEDIA_HEIF;
    if (!jce_strcasecmp(ext, "mid") || !jce_strcasecmp(ext, "midi"))
        return JCE_MEDIA_MIDI;
    return JCE_MEDIA_OTHER;
}

#endif
