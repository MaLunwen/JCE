#ifndef JCE_SHADER_FRAME_PARAMS_INTERNAL_H
#define JCE_SHADER_FRAME_PARAMS_INTERNAL_H

#include <bgfx/c99/bgfx.h>

/* The program owns the uniform ref through its shader stages. */
bgfx_uniform_handle_t jce_shader_custom_frame_uniform(uint16_t program,
    uint16_t *count);

#endif
