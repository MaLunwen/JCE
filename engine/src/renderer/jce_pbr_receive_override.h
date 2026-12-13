/* Private render-thread scope: keep imported materials immutable while a
 * MeshRenderer disables receiving shadows for every primitive in one draw. */
#ifndef JCE_PBR_RECEIVE_OVERRIDE_H
#define JCE_PBR_RECEIVE_OVERRIDE_H

#include <stdbool.h>

/* Owned/reset beside the existing material UV and cull scopes. */
extern bool jce_pbr_force_receive_shadows_off;

static inline bool jce_pbr_set_receive_shadows_override(bool disabled)
{
    const bool previous = jce_pbr_force_receive_shadows_off;
    jce_pbr_force_receive_shadows_off = disabled;
    return previous;
}

static inline bool jce_pbr_receive_shadows_off(bool material_disabled)
{
    return material_disabled || jce_pbr_force_receive_shadows_off;
}

#endif
