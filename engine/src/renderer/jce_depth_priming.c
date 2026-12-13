#include <jce/renderer/jce_depth_priming.h>

#if defined(JCE_BROWSER_DEPTH_PRIMING)
#include <bgfx/c99/bgfx.h>
extern int jce_browser_prime_gl_program(uint16_t color, uint16_t depth);
extern int jce_browser_prime_program(uint16_t color, uint16_t depth);
#endif

int jce_shader_hint_opaque_depth(JceShaderHandle color, JceShaderHandle depth)
{
#if defined(JCE_BROWSER_DEPTH_PRIMING)
    const bgfx_renderer_type_t api = bgfx_get_renderer_type();
    if (api != BGFX_RENDERER_TYPE_WEBGPU && api != BGFX_RENDERER_TYPE_OPENGLES) return 0;
    const bgfx_caps_t *caps = bgfx_get_caps();
    if (!caps || color.idx >= caps->limits.maxPrograms || color.idx == depth.idx ||
        (depth.idx != UINT16_MAX && depth.idx >= caps->limits.maxPrograms)) return 0;
    if (api == BGFX_RENDERER_TYPE_OPENGLES)
        return jce_browser_prime_gl_program(color.idx, depth.idx);
    return jce_browser_prime_program(color.idx, depth.idx);
#else
    (void)color;
    (void)depth;
    return 0;
#endif
}
