/* Optional fixed-path point records owned by the renderer instance. */
#include <math.h>

bool jce_renderer_set_fixed_point_light_overflow(JceRenderer *r,
    const JcePointLightDesc *lights, uint32_t count)
{
    if (!r || r->is_fallback || r->headless ||
        count > JCE_MAX_FIXED_POINT_LIGHT_OVERFLOW || (count && !lights))
        return false;
    if (count && !r->fixed_point_overflow.allocated) {
        const JceRendererApiInfo api = jce_renderer_get_api_info();
        if (jce_graphics_api_is_compatibility_gl_es(api.build_tier,
                                                   jce_renderer_get_backend(r)))
            return false;
    }

    float rows[JCE_MAX_FIXED_POINT_LIGHT_OVERFLOW][8];
    uint32_t masks[JCE_MAX_FIXED_POINT_LIGHT_OVERFLOW];
    uint32_t active = 0;
    bool has_masks = false;
    for (uint32_t i = 0; i < count; ++i) {
        const JcePointLightDesc *light = &lights[i];
        if (light->casts_shadow || !isfinite(light->position.x) ||
            !isfinite(light->position.y) || !isfinite(light->position.z) ||
            !isfinite(light->color.x) || !isfinite(light->color.y) ||
            !isfinite(light->color.z) || !isfinite(light->radius) ||
            light->radius <= 0.0f || !isfinite(light->intensity) ||
            light->intensity < 0.0f)
            return false;
        if (light->intensity == 0.0f)
            continue;

        jce_light_pack_point(rows[active], light);
        masks[active++] = light->layer_mask;
        has_masks = has_masks || light->layer_mask != 0u;
    }
    if (active && !r->fixed_point_overflow.allocated) {
        const bgfx_uniform_handle_t uniform = bgfx_create_uniform(
            "u_pointOverflowLights", BGFX_UNIFORM_TYPE_VEC4,
            JCE_MAX_FIXED_POINT_LIGHT_OVERFLOW * 2u);
        if (!BGFX_HANDLE_IS_VALID(uniform))
            return false;
        r->fixed_point_overflow.uniform = uniform;
        r->fixed_point_overflow.allocated = true;
    }

    memcpy(r->fixed_point_overflow.rows, rows, active * sizeof(rows[0]));
    memcpy(r->fixed_point_overflow.layer_masks, masks, active * sizeof(masks[0]));
    r->fixed_point_overflow.count = active;
    r->fixed_point_overflow.has_masks = has_masks;
    return true;
}

uint32_t jce_renderer_bind_fixed_point_light_overflow(const JceRenderer *r,
    uint32_t layer, uint32_t maximum)
{
    if (!r || !r->fixed_point_overflow.count || !maximum)
        return 0;
    const uint32_t count = r->fixed_point_overflow.count;
    if (!r->fixed_point_overflow.has_masks || layer == UINT32_MAX) {
        const uint32_t bound = count < maximum ? count : maximum;
        jce_enc_set_uniform(r->fixed_point_overflow.uniform,
                            r->fixed_point_overflow.rows, (uint16_t)(bound * 2u));
        return bound;
    }

    float rows[JCE_MAX_FIXED_POINT_LIGHT_OVERFLOW][8];
    const uint32_t bit = UINT32_C(1) << (layer & 31u);
    uint32_t bound = 0;
    for (uint32_t i = 0; i < count && bound < maximum; ++i) {
        const uint32_t mask = r->fixed_point_overflow.layer_masks[i];
        if (mask == 0u || (mask & bit))
            memcpy(rows[bound++], r->fixed_point_overflow.rows[i], sizeof(rows[0]));
    }
    if (bound)
        jce_enc_set_uniform(r->fixed_point_overflow.uniform, rows, (uint16_t)(bound * 2u));
    return bound;
}
