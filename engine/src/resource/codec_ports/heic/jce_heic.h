/* Private adapter for HEVC-coded HEIF stills. Keep native types behind the
 * memory-to-pixels boundary shared by the cooker and the runtime. */
#ifndef JCE_HEIC_H
#define JCE_HEIC_H
#include <limits.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

/* 64 Mi pixels accommodates a 48 MP phone photograph. Validate before a
 * coded pixel decode or allocation. jce_texture_from_rgba uploads RGBA rows
 * with a uint16_t pitch; retain that limit after any display rotation. */
static inline size_t jce_heic_rgba_bytes(uint64_t w, uint64_t h)
{
    if (!w || !h || w > UINT16_MAX / 4u || h > UINT16_MAX / 4u || w * h > (64u * 1024u * 1024u))
        return 0;
    return (size_t)(w * h * 4u);
}

static inline uint32_t jce_heic_u32(const uint8_t *p)
{
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
           ((uint32_t)p[2] << 8) | (uint32_t)p[3];
}

static inline bool jce_heic_still_brand(const uint8_t *p)
{
    return memcmp(p, "heic", 4) == 0 || memcmp(p, "heix", 4) == 0 ||
           memcmp(p, "heim", 4) == 0 || memcmp(p, "heis", 4) == 0;
}

static inline bool jce_heic_has_brand(const void *data, size_t size)
{
    const uint8_t *p = (const uint8_t *)data;
    if (!p || size < 16 || memcmp(p + 4, "ftyp", 4) != 0)
        return false;
    uint64_t end = jce_heic_u32(p);
    size_t major = 8;
    if (end == 1) {
        if (size < 24)
            return false;
        end = ((uint64_t)jce_heic_u32(p + 8) << 32) | jce_heic_u32(p + 12);
        major = 16;
    } else if (end == 0) {
        end = size;
    }
    if (end < major + 8 || end > size || (end - major) % 4 != 0)
        return false;
    if (jce_heic_still_brand(p + major))
        return true;
    /* mif1 is shared by AVIF, uncompressed HEIF and HEIC. An explicit HEVC
     * compatible brand qualifies a mif1 file; never take over AVIF or movies. */
    if (memcmp(p + major, "mif1", 4) != 0)
        return false;
    bool hevc = false;
    for (size_t i = major + 8; i < (size_t)end; i += 4) {
        /* SDL_image recognizes AVIF via compatible brands in either order. */
        if (memcmp(p + i, "avif", 4) == 0 || memcmp(p + i, "avis", 4) == 0)
            return false;
        if (jce_heic_still_brand(p + i))
            hevc = true;
    }
    return hevc;
}

/* All output pointers are optional. Publish dimensions only on success. */
#if defined(JCE_ENABLE_PATENTED_CODECS) && JCE_ENABLE_PATENTED_CODECS
uint8_t *jce_heic_rgba8(const void *data, size_t size, int *out_w, int *out_h,
                        const char **reason);
#else
static inline uint8_t *jce_heic_rgba8(const void *data, size_t size, int *out_w,
                                      int *out_h, const char **reason)
{
    (void)data; (void)size; (void)out_w; (void)out_h;
    if (reason)
        *reason = "HEIC requires the optional JCE HEVC decoder; patented codecs are disabled";
    return NULL;
}
#endif
#endif
