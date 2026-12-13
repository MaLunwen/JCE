#include "jce_pak_reuse.h"
#include "os/core/jce_sha256_internal.h"
#include "resource/jce_archive_format.h"
#include <jce/os/core/jce_filesystem.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <zstd.h>

void jce_pak_reuse_open(JcePakReuse *state, const char *tool, const char *pak, int level) {
    const char *opt = getenv("JCE_PAK_INCREMENTAL");
    /* Debug's fast compression often costs less than verifying an entire earlier pack. */
    if (level < 19 || !opt || strcmp(opt, "1") != 0 || !jce_fs_host_exists_file(tool)) return;
    JceMmap *program = jce_mmap_open(tool);
    if (!program) return;

    /* Exact host executable and compression policy identify the producing recipe. */
    memcpy(state->proof, "JCEPKR01", 8);
    jarc_wr32(state->proof + 8, (uint32_t)level);
    jarc_wr32(state->proof + 12, ZSTD_versionNumber());
    jce_sha256_internal(jce_mmap_data(program), jce_mmap_size(program), state->proof + 16);
    jce_mmap_close(program);

    static const char suffix[] = ".jce-reuse";
    size_t prefix = strlen(pak);
    if (prefix > SIZE_MAX - sizeof(suffix)) return;
    state->receipt = malloc(prefix + sizeof(suffix));
    if (!state->receipt) return;
    memcpy(state->receipt, pak, prefix);
    memcpy(state->receipt + prefix, suffix, sizeof(suffix));
    if (!jce_fs_host_exists_file(state->receipt) || !jce_fs_host_exists_file(pak)) return;

    uint64_t len = 0, total = 0;
    void *saved = jce_fs_host_read_capped(state->receipt, sizeof(state->proof), &len, &total);
    if (saved && total == sizeof(state->proof) && len == total &&
        memcmp(saved, state->proof, 48) == 0) {
        state->mapping = jce_mmap_open(pak);
        if (state->mapping) {
            const void *bytes = jce_mmap_data(state->mapping);
            size_t size = jce_mmap_size(state->mapping);
            unsigned char hash[32];
            jce_sha256_internal(bytes, size, hash);
            if (memcmp(hash, (const unsigned char *)saved + 48, sizeof(hash)) == 0)
                state->previous = jce_archive_open(bytes, size);
        }
    }
    jce_fs_buffer_free(saved);
}

void jce_pak_reuse_publish(JcePakReuse *state, const void *bytes, size_t size) {
    if (!state->receipt) return;
    jce_sha256_internal(bytes, size, state->proof + 48);
    if (!jce_fs_host_write_all_atomic(state->receipt, state->proof, sizeof(state->proof)))
        fprintf(stderr, "[jce_pak] could not save incremental pack receipt\n");
}

void jce_pak_reuse_unmap(JcePakReuse *state) {
    if (state->previous) jce_archive_close(state->previous);
    if (state->mapping) jce_mmap_close(state->mapping);
    state->previous = NULL;
    state->mapping = NULL;
}
