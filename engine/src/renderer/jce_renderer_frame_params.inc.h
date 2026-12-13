/* Copied values live on the renderer. Shader stages own the uniform handle. */
#include "jce_shader_frame_params_internal.h"

bool jce_renderer_set_custom_frame_params(JceRenderer *r, const float *values,
    uint32_t vec4_count)
{
    if (!r || r->is_fallback || r->headless ||
        vec4_count > JCE_CUSTOM_FRAME_PARAM_VECS || (vec4_count && !values))
        return false;
    if (!vec4_count && !r->custom_frame.written)
        return true;

    const size_t size = (size_t)vec4_count * 4u * sizeof(float);
    if (size) memcpy(r->custom_frame.values, values, size);
    memset((char *)r->custom_frame.values + size, 0,
        sizeof(r->custom_frame.values) - size);
    r->custom_frame.written = true;
    return true;
}

void jce_renderer_bind_custom_frame_params(const JceRenderer *r, uint16_t program)
{
    if (!r || !r->custom_frame.written)
        return;
    uint16_t count = 0;
    const bgfx_uniform_handle_t uniform = jce_shader_custom_frame_uniform(program, &count);
    if (BGFX_HANDLE_IS_VALID(uniform))
        jce_enc_set_uniform(uniform, r->custom_frame.values, count);
}
