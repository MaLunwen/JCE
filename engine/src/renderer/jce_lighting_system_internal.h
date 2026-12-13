#ifndef JCE_LIGHTING_SYSTEM_INTERNAL_H
#define JCE_LIGHTING_SYSTEM_INTERNAL_H

#include <jce/renderer/jce_lighting_system.h>

/* The overflow path uses the same two-vec4 ABI as ordinary point lights. */
static inline void jce_light_pack_point(float data[8], const JcePointLightDesc *light)
{
    data[0] = light->position.x;
    data[1] = light->position.y;
    data[2] = light->position.z;
    data[3] = light->radius;
    data[4] = light->color.x;
    data[5] = light->color.y;
    data[6] = light->color.z;
    data[7] = light->intensity;
}

/* UINT32_MAX for receiver_layer disables receiver-layer filtering. */
uint32_t jce_renderer_bind_fixed_point_light_overflow(const JceRenderer *renderer,
    uint32_t receiver_layer, uint32_t maximum);

/* Directional-only shading shares the ordinary packed/layer-filtered values.
 * The caller owns its camera, geometry and other pass uniforms. */
void jce_light_env_apply_directional_for_layer(const JceLightEnv *env,
    const JceRenderer *renderer, uint32_t layer_index);

/* Shared camera handle, with the actual current draw's position and w=0. */
void jce_lighting_system_bind_camera(jce_vec3 position);

/* Device-owned shared light bindings; environments only borrow them. */
void jce_lighting_system_shutdown(void);

#endif
