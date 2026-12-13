#ifndef JCE_SHADOW_SAMPLER_SH
#define JCE_SHADOW_SAMPLER_SH

// In GLSL ES the sampler precision determines the precision of a depth fetch.
// Keep the depth through the comparison, including sampler function parameters.
#if BGFX_SHADER_LANGUAGE_GLSL >= 130
#define JCE_SHADOW_SAMPLER2D(name, stage) uniform highp sampler2D name
#define JCE_SHADOW_SAMPLER_TYPE highp sampler2D
#else
#define JCE_SHADOW_SAMPLER2D(name, stage) SAMPLER2D(name, stage)
#define JCE_SHADOW_SAMPLER_TYPE sampler2D
#endif

#endif
