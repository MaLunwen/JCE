/* Build-time reuse of the last verified plain archive. All returned bytes are borrowed. */
#ifndef JCE_ARCHIVE_REUSE_INTERNAL_H
#define JCE_ARCHIVE_REUSE_INTERNAL_H
#include <jce/resource/jce_archive.h>
#include <jce/resource/jce_archive_cook.h>
#include <jce/resource/jce_archive_writer.h>

bool jce_archive_matches_dictionary_internal(const JceArchive *ar, uint32_t tag,
                                              const void *bytes, size_t size);
bool jce_archive_matching_blob_internal(const JceArchive *ar, const JceCookInput *input,
                                         int dict_id, JceArchiveBlob *blob);
bool jce_archive_cook_reusing_internal(const JceCookInput *inputs, size_t count,
                                       const JceCookConfig *config, void **output,
                                       size_t *size, uint16_t *dicts,
                                       const JceArchive *previous, size_t *reused);
#endif
