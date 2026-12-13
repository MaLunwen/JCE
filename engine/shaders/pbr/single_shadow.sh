/* Single directional shadow receivers for meshes and terrain.
 * Stage 5 contains a point-sampled depth map when cascades are inactive.
 * Fixed projections supply signed depth bias, world normal offset and radius.
 */
float single_directional_shadow(vec3 worldPos, vec3 geometricNormal,
                                vec3 facingNormal, vec3 toLight)
{
    bool fixedProjection = u_csmParams.w < 0.0;
    float texel = csm_inverse_map_size(u_csmParams.x);
    float normalOffset = u_csmParams.z;
    float bias = u_csmParams.y;
    vec3 receiver = worldPos + geometricNormal * normalOffset;
    if (!fixedProjection)
    {
        float cosine = max(dot(facingNormal, toLight), 0.0);
        float sine = sqrt(max(1.0 - cosine * cosine, 0.0));
        receiver = worldPos + facingNormal * normalOffset * max(sine, 0.15);
        bias = -min(texel * 1.5 * (1.0 + 4.0 * sine / max(cosine, 0.1)), 0.01);
    }
    vec4 clip = mul(u_shadowVP, vec4(receiver, 1.0));
    vec3 ndc = clip.xyz / clip.w;
    vec2 uv = ndc.xy * 0.5 + 0.5;
#if !BGFX_SHADER_LANGUAGE_GLSL
    uv.y = 1.0 - uv.y;
#endif
    float depth = toShadowDepth(ndc.z);
    if (uv.x < 0.0 || uv.x > 1.0 || uv.y < 0.0 || uv.y > 1.0 ||
        depth < 0.0 || depth > 1.0)
        return 1.0;
    float compareDepth = depth + bias;
    if (fixedProjection)
    {
        float tapRadius = texel * -u_csmParams.w;
#define JCE_FIXED_TAP(x,y) step(compareDepth, texture2D(s_shadowMap, uv + vec2(x,y) * tapRadius).r)
        float sum =
            JCE_FIXED_TAP(-1.0, -1.0) + JCE_FIXED_TAP(0.0, -1.0) + JCE_FIXED_TAP(1.0, -1.0) +
            JCE_FIXED_TAP(-0.5, -0.5) + JCE_FIXED_TAP(0.0, -0.5) + JCE_FIXED_TAP(0.5, -0.5) +
            JCE_FIXED_TAP(-1.0, 0.0) + JCE_FIXED_TAP(-0.5, 0.0) + JCE_FIXED_TAP(0.0, 0.0) +
            JCE_FIXED_TAP(0.5, 0.0) + JCE_FIXED_TAP(1.0, 0.0) +
            JCE_FIXED_TAP(-0.5, 0.5) + JCE_FIXED_TAP(0.0, 0.5) + JCE_FIXED_TAP(0.5, 0.5) +
            JCE_FIXED_TAP(-1.0, 1.0) + JCE_FIXED_TAP(0.0, 1.0) + JCE_FIXED_TAP(1.0, 1.0);
#undef JCE_FIXED_TAP
        return sum / 17.0;
    }
    if (u_shadowQuality.x < 0.5)
        return step(compareDepth, texture2D(s_shadowMap, uv).r);
    vec2 dt = vec2_splat(texel);
    return csm_dynamic_pcf(s_shadowMap, uv, compareDepth, 0.0, dt,
                           0.5 * dt, vec2_splat(1.0) - 0.5 * dt);
}
