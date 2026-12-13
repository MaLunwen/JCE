#ifndef JCE_GLTF_COMPACT_TRIANGLES_INTERNAL_H
#define JCE_GLTF_COMPACT_TRIANGLES_INTERNAL_H

#include <jce/os/core/jce_hash.h>
#include <jce/os/core/jce_hashmap.h>
#include "os/core/jce_memory.h"
#include <string.h>

/* Exact interning of decoded triangle vertices. On failure or no savings,
 * leave both the vertex storage and count untouched. The caller owns the
 * returned index buffer, whose entries follow the original triangle order. */
static uint32_t *jce_gltf_compact_triangles(void *vertices, uint32_t *vertex_count,
                                           size_t stride)
{
    const uint32_t count = *vertex_count;
    if (!vertices || !stride || !count || count % 3u ||
        count > SIZE_MAX / stride || count > UINT32_MAX / 2u ||
        (uint64_t)count * sizeof(uint32_t) > SIZE_MAX)
        return NULL;

    const uint32_t capacity = jce_hashmap_cap_pow2(count * 2u, 1u);
    if ((uint64_t)capacity * sizeof(uint32_t) > SIZE_MAX) return NULL;

    uint32_t *slots = JCE_CALLOC(capacity, sizeof(*slots));
    uint32_t *indices = JCE_MALLOC((size_t)count * sizeof(*indices));
    uint8_t *bytes = vertices;
    uint32_t unique = 0;
    if (!slots || !indices) goto unchanged;

    for (uint32_t i = 0; i < count; ++i) {
        const uint8_t *vertex = bytes + (size_t)i * stride;
        const uint64_t key = jce_hash_det64_bytes(JCE_HASH_DET64_OFFSET, vertex, stride);
        uint32_t slot = (uint32_t)jce_hash_fmix64(key) & (capacity - 1u);
        uint32_t probe = 0;
        while (slots[slot] &&
               memcmp(vertex, bytes + (size_t)(slots[slot] - 1u) * stride, stride) != 0) {
            if (++probe == 64u) goto unchanged;
            slot = (slot + 1u) & (capacity - 1u);
        }
        if (slots[slot]) {
            indices[i] = indices[slots[slot] - 1u];
        } else {
            slots[slot] = i + 1u;
            indices[i] = unique++;
        }
    }
    if ((size_t)(count - unique) * stride <= (size_t)count * sizeof(*indices))
        goto unchanged;

    /* First occurrences were assigned increasing indices, so the write
     * cursor never moves past a source vertex that has yet to be copied. */
    uint32_t packed = 0;
    for (uint32_t i = 0; i < count; ++i) {
        if (indices[i] == packed) {
            if (packed != i)
                memmove(bytes + (size_t)packed * stride, bytes + (size_t)i * stride, stride);
            ++packed;
        }
    }
    *vertex_count = packed;
    JCE_FREE(slots);
    return indices;

unchanged:
    JCE_FREE(indices);
    JCE_FREE(slots);
    return NULL;
}

#endif
