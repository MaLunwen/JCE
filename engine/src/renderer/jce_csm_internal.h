#ifndef JCE_CSM_INTERNAL_H
#define JCE_CSM_INTERNAL_H

#include <jce/renderer/jce_camera.h>
#include <jce/renderer/jce_csm.h>

/* Effective lens inputs consumed by the cascade fit and its cache. */
typedef struct {
    JceCameraMode mode;
    union {
        struct { float fov_deg, aspect; } perspective;
        struct { float half_width, half_height; } ortho;
    } lens;
} JceCsmProjection;

static inline JceCsmProjection jce_csm_camera_projection(
    const JceCamera *camera, float aspect, bool homogeneous_depth)
{
    JceCsmProjection result;
    result.mode = camera ? jce_camera_get_mode(camera) : JCE_CAMERA_PERSPECTIVE;
    if (result.mode == JCE_CAMERA_ORTHO) {
        /* Reuse the color projection's resolved fixed size or aspect-fit size. */
        const jce_mat4 projection = jce_camera_proj(camera, aspect, homogeneous_depth);
        result.lens.ortho.half_width = 1.0f / projection.raw[0][0];
        result.lens.ortho.half_height = 1.0f / projection.raw[1][1];
    } else {
        result.lens.perspective.fov_deg = camera ? jce_camera_get_fov(camera) : 45.0f;
        result.lens.perspective.aspect = aspect;
    }
    return result;
}

static inline bool jce_csm_projection_equal(const JceCsmProjection *a,
                                            const JceCsmProjection *b)
{
    if (a->mode != b->mode) return false;
    if (a->mode == JCE_CAMERA_ORTHO) {
        return a->lens.ortho.half_width == b->lens.ortho.half_width &&
               a->lens.ortho.half_height == b->lens.ortho.half_height;
    }
    return a->lens.perspective.fov_deg == b->lens.perspective.fov_deg &&
           a->lens.perspective.aspect == b->lens.perspective.aspect;
}

void jce_csm_compute_projected(JceCsmData *out, uint32_t cascade_count,
                              float near_plane, float far_plane,
                              const JceCsmProjection *projection,
                              const jce_mat4 *camera_view, const jce_vec3 *light_dir,
                              bool homogeneous_depth, uint16_t shadow_map_size,
                              float split_lambda, const jce_vec3 *caster_aabb_min,
                              const jce_vec3 *caster_aabb_max);

#endif
