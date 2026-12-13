/* Private address overrides retain the legacy texture quality/color policy. */
#ifndef JCE_TEXTURE_SAMPLER_MODE_H
#define JCE_TEXTURE_SAMPLER_MODE_H

#include <jce/renderer/jce_texture_types.h>

#define JCE_TEXTURE_ADDRESS_REPEAT 0u
#define JCE_TEXTURE_ADDRESS_MIRROR 1u
#define JCE_TEXTURE_ADDRESS_CLAMP  2u
#define JCE_TEXTURE_ADDRESS_TAG    0x10000
#define JCE_TEXTURE_ADDRESS_U_SHIFT 17
#define JCE_TEXTURE_ADDRESS_V_SHIFT 19
#define JCE_TEXTURE_ADDRESS_BITS (JCE_TEXTURE_ADDRESS_TAG | (3 << 17) | (3 << 19))

static inline int jce_texture_sampler_policy(int mode)
{
    return (mode & JCE_TEXTURE_ADDRESS_TAG) ? mode & ~JCE_TEXTURE_ADDRESS_BITS : mode;
}

static inline int jce_texture_sampler_address_mode(int policy, unsigned u, unsigned v)
{
    /* REPEAT/REPEAT is byte-for-byte the original glTF WRAP policy. */
    if (u == JCE_TEXTURE_ADDRESS_REPEAT && v == JCE_TEXTURE_ADDRESS_REPEAT)
        return policy;
    return policy | JCE_TEXTURE_ADDRESS_TAG |
        (int)(u << JCE_TEXTURE_ADDRESS_U_SHIFT) |
        (int)(v << JCE_TEXTURE_ADDRESS_V_SHIFT);
}

static inline unsigned jce_texture_sampler_address_u(int mode)
{
    return ((unsigned)mode >> JCE_TEXTURE_ADDRESS_U_SHIFT) & 3u;
}

static inline unsigned jce_texture_sampler_address_v(int mode)
{
    return ((unsigned)mode >> JCE_TEXTURE_ADDRESS_V_SHIFT) & 3u;
}

#endif
