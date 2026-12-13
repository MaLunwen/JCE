#ifndef JCE_DEPTH_PRIMING_H
#define JCE_DEPTH_PRIMING_H

#include <jce/os/core/jce_defs.h>
#include <jce/renderer/jce_gfx_types.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Optional hint for a concrete, owned pair of programs on the renderer API
 * thread. All uses of color must have invariant vertex positions and follow
 * the stock PBR alpha and LOD uniforms. No custom discard, coverage, depth
 * output, storage writes or vertex side effects are allowed. depth supplies
 * only its binding-free stock shadow fragment stage. Keep both references
 * alive until disabling the hint with JCE_INVALID_SHADER as depth.
 * Returns 1 when registered. Unsupported backends return 0. Eligibility is
 * checked per draw and registration does not guarantee a second pass. */
JCE_API int jce_shader_hint_opaque_depth(JceShaderHandle color, JceShaderHandle depth);

#ifdef __cplusplus
}
#endif
#endif
