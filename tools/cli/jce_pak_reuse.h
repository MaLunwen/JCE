#ifndef JCE_PAK_REUSE_H
#define JCE_PAK_REUSE_H
#include <jce/resource/jce_archive.h>
#include <jce/os/platform/jce_mmap.h>

typedef struct {
    char *receipt;
    unsigned char proof[80];
    JceMmap *mapping;
    JceArchive *previous;
} JcePakReuse;

/* Build-directory metadata for a verified plain PAK. Any miss means a full cook. */
void jce_pak_reuse_open(JcePakReuse *state, const char *tool, const char *pak, int level);
void jce_pak_reuse_publish(JcePakReuse *state, const void *bytes, size_t size);
void jce_pak_reuse_unmap(JcePakReuse *state);
#endif
