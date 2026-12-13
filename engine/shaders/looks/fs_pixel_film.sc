/*
 * Pixel-art film grade and block-grid resampling, after the generic post chain.
 * Source color is ACES-tonemapped and gamma encoded. Inverting that curve
 * cannot recover clipped HDR highlights or undo an earlier composite pass.
 *
 * u_postfxParams[0] = (minimum block px, levels, saturation, vignette)
 * u_postfxParams[1] = (shadow lift RGB, output grain amplitude)
 * u_postfxParams[2] = (source gamma, exposure multiplier, Bayer offset XY)
 * u_postfxParams[3] = (subpixel offset XY, grain time seconds, lock grain)
 *
 * A zero vector for [0] or [1] selects the original Cinderwatch settings.
 * A negative source gamma explicitly selects linear input without inversion.
 */

$input v_texcoord0
#include <bgfx_shader.sh>

SAMPLER2D(s_texColor, 0);
uniform vec4 u_texelSize;
uniform vec4 u_postfxTime;
uniform vec4 u_postfxParams[8];

float bayer2(vec2 pixel)
{
    pixel = floor(pixel);
    return fract(pixel.x * 0.5 + pixel.y * pixel.y * 0.75);
}

float bayer8(vec2 pixel)
{
    return bayer2(pixel * 0.25) * 0.0625 + bayer2(pixel * 0.5) * 0.25 + bayer2(pixel);
}

float grainHash(vec2 pixel)
{
    vec3 h = fract(pixel.xyx * 0.1031);
    h += dot(h, h.yzx + 33.33);
    return fract((h.x + h.y) * h.z);
}

vec3 acesCurve(vec3 hdr)
{
    return clamp(hdr * (2.51 * hdr + 0.03) / (hdr * (2.43 * hdr + 0.59) + 0.14), 0.0, 1.0);
}

vec3 inverseAces(vec3 mapped)
{
    vec3 a = 2.51 - 2.43 * mapped;
    vec3 b = 0.03 - 0.59 * mapped;
    return (sqrt(b * b + 0.56 * a * mapped) - b) / (2.0 * a);
}

vec3 gradeTile(vec2 index, vec2 grid, vec4 style, vec3 lift, vec4 grade)
{
    index = clamp(index, vec2_splat(0.0), grid - 1.0);
    vec2 uv = (index + 0.5) / grid;
    vec2 sampleUv = uv;
#if !BGFX_SHADER_LANGUAGE_GLSL
    /* GL textures and the reference grid both use a bottom-left origin. */
    sampleUv.y = 1.0 - sampleUv.y;
#endif
#if BGFX_SHADER_LANGUAGE_SPIRV || BGFX_SHADER_LANGUAGE_WGSL
    // Keep divergent boundary filtering valid without invoking implicit derivatives.
    vec3 source = texture2DLod(s_texColor, sampleUv, 0.0).rgb;
#else
    vec3 source = texture2D(s_texColor, sampleUv).rgb;
#endif
    vec3 hdr = source;
    if (grade.x >= 0.0)
    {
        float gamma = grade.x > 0.0 ? grade.x : 2.2;
        hdr = inverseAces(pow(clamp(source, 0.0, 1.0), vec3_splat(gamma)));
    }

    float exposure = grade.y > 0.0 ? grade.y : 1.0;
    float radius = length((uv - 0.5) * vec2(1.0, 0.92)) * 1.25;
    float vignette = 1.0 - smoothstep(0.3, 0.9, radius);
    hdr = max(hdr * exposure * mix(1.0 - style.w, 1.0, vignette), 0.0);
    vec3 color = acesCurve(hdr);
    float luma = dot(color, vec3(0.2126, 0.7152, 0.0722));
    color = mix(vec3_splat(luma), color, style.z);
    color += lift * (1.0 - smoothstep(0.0, 0.3, luma)) * mix(0.55, 1.0, vignette);
    color = pow(max(color, 0.0), vec3_splat(1.0 / 2.2));
    color = floor(color * style.y + bayer8(index + grade.zw)) / style.y;

    /* The original grade target is RGBA8 before upsampling. */
    return floor(clamp(color, 0.0, 1.0) * 255.0 + 0.5) / 255.0;
}

void main()
{
    vec4 style = u_postfxParams[0];
    if (dot(abs(style), vec4_splat(1.0)) == 0.0)
        style = vec4(0.0, 28.0, 0.92, 0.55);
    style.y = style.y >= 1.0 ? style.y : 28.0;
    style.w = clamp(style.w, 0.0, 1.0);
    vec4 accents = u_postfxParams[1];
    if (dot(abs(accents), vec4_splat(1.0)) == 0.0)
        accents = vec4(0.010, 0.016, 0.030, 0.035);
    vec4 grade = u_postfxParams[2];
    vec4 animation = u_postfxParams[3];
    vec2 resolution = max(u_texelSize.zw, vec2_splat(1.0));
    float texel = max(style.x >= 1.0 ? style.x : 2.0,
        max(sqrt(resolution.x * resolution.y / 690000.0), min(resolution.x, resolution.y) / 620.0));
    float height = max(floor(resolution.y / texel + 0.5), min(resolution.y, 240.0));
    float width = max(floor(resolution.x * height / resolution.y + 0.5), 8.0);
    if (width > 1500.0)
    {
        height = floor(height * 1500.0 / width + 0.5);
        width = 1500.0;
    }

    vec2 grid = max(vec2(width, height), vec2_splat(1.0));
    vec2 uv = v_texcoord0;
#if !BGFX_SHADER_LANGUAGE_GLSL
    uv.y = 1.0 - uv.y;
#endif
    vec2 scale = max(resolution / grid, vec2_splat(1.0));
    vec2 tile = uv * grid + animation.xy;
    vec2 index = floor(tile);
    vec2 centerOffset = tile - index - 0.5;
    vec2 flatRegion = 0.5 - 0.5 / scale;
    vec2 offset = (centerOffset - clamp(centerOffset, -flatRegion, flatRegion)) * scale;
    vec2 blend = abs(offset);

    /* Match the reference's linear interpolation only near a tile edge.
     * A fragment in the block interior needs a single source sample. */
    vec3 color = gradeTile(index, grid, style, accents.rgb, grade);
    if (blend.x > 0.0001)
        color = mix(color, gradeTile(index + vec2(sign(offset.x), 0.0), grid, style, accents.rgb, grade), blend.x);
    if (blend.y > 0.0001)
    {
        vec2 row = index + vec2(0.0, sign(offset.y));
        vec3 neighbor = gradeTile(row, grid, style, accents.rgb, grade);
        if (blend.x > 0.0001)
            neighbor = mix(neighbor, gradeTile(row + vec2(sign(offset.x), 0.0), grid, style, accents.rgb, grade), blend.x);
        color = mix(color, neighbor, blend.y);
    }

    float seconds = animation.w > 0.5 ? animation.z : u_postfxTime.x;
    float seed = mod(seconds * 60.0, 1000.0) * 7.13;
    float filmGrain = grainHash(floor(uv * resolution) + 0.5 + seed) - 0.5;
    color += filmGrain * accents.w * (0.35 + 0.65 * (1.0 - dot(color, vec3_splat(0.333))));
    gl_FragColor = vec4(clamp(color, 0.0, 1.0), 1.0);
}
