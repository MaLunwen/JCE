#ifndef JCE_AFFINE_NORMAL_SH
#define JCE_AFFINE_NORMAL_SH

// Direction of the inverse-transpose, including reflections. Using mul on
// basis vectors keeps the columns consistent across shaderc matrix layouts.
vec3 jce_affine_normal(mat4 model, vec3 normal, out float handedness)
{
    vec3 x = mul(model, vec4(1.0, 0.0, 0.0, 0.0)).xyz;
    vec3 y = mul(model, vec4(0.0, 1.0, 0.0, 0.0)).xyz;
    vec3 z = mul(model, vec4(0.0, 0.0, 1.0, 0.0)).xyz;
    vec3 yz = cross(y, z);
    handedness = dot(x, yz) < 0.0 ? -1.0 : 1.0;
    vec3 n = yz * normal.x + cross(z, x) * normal.y + cross(x, y) * normal.z;
    if (dot(n, n) > 0.0)
        return normalize(n) * handedness;

    // A collapsed surface has no unique normal. Retain a finite direction.
    vec3 surviving = mul(model, vec4(normal, 0.0)).xyz;
    return dot(surviving, surviving) > 0.0 ? normalize(surviving) : vec3(0.0, 1.0, 0.0);
}

#endif
