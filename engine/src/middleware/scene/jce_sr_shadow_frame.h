/* Shared frame-shadow decision; no texture or PCF work for split-only users. */
#ifndef JCE_SR_SHADOW_FRAME_H
#define JCE_SR_SHADOW_FRAME_H
#include "jce_sr_internal.h"
typedef struct SrFrameShadowSelection {
    bool active;
    const JceCsmData *csm;
} SrFrameShadowSelection;
SrFrameShadowSelection sr_frame_shadow_selection(const JceSceneRenderer *sr);
/* A shader may evaluate slot / pitch as slot * reciprocal(pitch).
 * Keep slot 7 strictly inside row 2 even after reciprocal rounding.
 * The resulting column displacement stays below 0.025 texels at 4096. */
#define SR_LOCAL_STAGGERED_RECEIVER_PITCH (3.5f - 0.00001f)
bool sr_local_shadow_tile_rect(uint32_t slot, uint16_t atlas_size, uint32_t tiles,
    bool staggered, uint16_t *x, uint16_t *y, uint16_t *size);
float sr_point_cube_face_fov(uint16_t face_size, float border_texels);
void sr_bind_frame_shadow_splits(JceSceneRenderer *sr);
#endif
