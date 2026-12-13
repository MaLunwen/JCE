/* Private shadow depth-pair allocation seam. No backend types cross it. */
#ifndef JCE_SR_SHADOW_TARGETS_H
#define JCE_SR_SHADOW_TARGETS_H

#include <stdbool.h>
#include <stdint.h>

typedef struct {
    uint16_t (*create_texture)(uint16_t size, uint16_t format, void *user);
    uint16_t (*create_frame_buffer)(uint16_t texture, void *user);
    void (*destroy_texture)(uint16_t texture, void *user);
    void (*destroy_frame_buffer)(uint16_t frame_buffer, void *user);
    void *user;
} JceSrDepthTargetProvider;

typedef enum {
    SR_SHADOW_TARGET_NOT_NEEDED = 0,
    SR_SHADOW_TARGET_READY,
    SR_SHADOW_TARGET_FAILED
} SrShadowTargetAdmission;

/* A cold, unused dynamic atlas owns no handles. A not-needed decision leaves
 * an already resident pair untouched for later views/frames. */
SrShadowTargetAdmission sr_shadow_dynamic_target_admit(bool dual_requested,
    bool percascade_active, uint32_t dynamic_count,
    uint16_t *texture, uint16_t *frame_buffer, uint16_t size, uint16_t format,
    const JceSrDepthTargetProvider *provider);

/* The adaptive range is deliberately bounded to the medium cube atlas.
 * 800k scene pixels is half the integrated renderer's 1.6 Mpx fill budget. */
static inline uint16_t sr_local_atlas_quality_size(uint16_t base_size,
    uint32_t max_texture_size, uint32_t width, uint32_t height)
{
    return (base_size == 1024u && max_texture_size >= 2048u && width && height &&
            (uint64_t)width * height <= 800000u) ? 2048u : base_size;
}

bool sr_shadow_depth_target_ensure(uint16_t *texture, uint16_t *frame_buffer,
    uint16_t size, uint16_t format, const JceSrDepthTargetProvider *provider);
void sr_shadow_depth_target_destroy(uint16_t *texture, uint16_t *frame_buffer,
    const JceSrDepthTargetProvider *provider);

#endif
