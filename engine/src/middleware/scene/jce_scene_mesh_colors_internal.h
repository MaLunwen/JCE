/* Private shortcut for existing, plain MeshRenderer colour updates.
 * Other component writes still run the registered serializer and parser. */
#ifndef JCE_SCENE_MESH_COLORS_INTERNAL_H
#define JCE_SCENE_MESH_COLORS_INTERNAL_H

#include "jce_scene_internal.h"
#include <jce/os/core/jce_json.h>
#include <jce/os/core/jce_path.h>
#include <float.h>
#include <math.h>
#include <string.h>

/* Never skip path resolution, material loading or normalization of fields
 * omitted by ser_mesh_renderer. Runtime handles are not part of its JSON. */
static inline bool scene_mesh_plain_colors(const JceMeshRenderer *m)
{
    if (!m || !m->mesh_path || jce_path_is_absolute(m->mesh_path) ||
        !m->material_path || m->material_path[0] || m->model.idx || m->shader.idx ||
        m->has_custom_program || m->custom_program_idx || m->has_albedo_runtime ||
        m->albedo_runtime_idx || m->albedo_runtime_w || m->albedo_runtime_h ||
        m->albedo_runtime_mips || m->blend_mode < JCE_BLEND_NONE ||
        m->blend_mode > JCE_BLEND_PREMULTIPLIED_ALPHA) return false;
    if (!m->stencil_func && (m->stencil_ref || m->stencil_read_mask != 255 ||
        m->stencil_fail_op || m->stencil_zfail_op || m->stencil_pass_op)) return false;

    /* Disabled blocks must already contain the parser defaults, including
     * the sign of zero. Authored lobes may also change the override mask. */
    const float unused[] = {
        m->clearcoat, m->clearcoat_roughness, m->sheen_roughness,
        m->sheen_color[0], m->sheen_color[1], m->sheen_color[2],
        m->anisotropy, m->anisotropy_rotation, m->translucency, m->translucency_thickness
    };
    const float zeros[sizeof unused / sizeof *unused] = {0};
    if (memcmp(unused, zeros, sizeof unused) || m->translucency_color[0] != 1.0f ||
        m->translucency_color[1] != 1.0f || m->translucency_color[2] != 1.0f) return false;
    if (!m->toon) {
        const float outline[] = {
            m->rim_power, m->rim_intensity, m->rim_color[0], m->rim_color[1], m->rim_color[2],
            m->outline_width, m->outline_color[0], m->outline_color[1], m->outline_color[2]
        };
        if (m->toon_bands || memcmp(outline, zeros, sizeof outline)) return false;
    }
    return true;
}

static inline bool scene_mesh_decode_colors(const JceJson *patch, JceMeshColorFields *out)
{
    static const char *const keys[] = {
        "baseColorR", "baseColorG", "baseColorB", "baseColorA",
        "emissiveR", "emissiveG", "emissiveB"
    };
    unsigned seen = 0;
    for (const JceJson *item = jce_json_first_child(patch); item;
         item = jce_json_next_sibling(item)) {
        const char *key = jce_json_member_key(item);
        if (!key || !jce_json_is_number(item)) return false;
        unsigned i = 0;
        while (i < 7 && strcmp(key, keys[i])) ++i;
        double number = jce_json_number_value(item, 0.0);
        if (i == 7 || (seen & (1u << i)) || !isfinite(number) ||
            number > (double)FLT_MAX || number < -(double)FLT_MAX) return false;
        out->values[i] = (float)number;
        seen |= 1u << i;
    }
    out->mask = seen;
    return seen != 0;
}

/* A NULL tree probes the last successful decode before allocating JSON.
 * Only the input fields are reusable. Copy them before any observer can
 * reenter, then merge onto the current entity, including on equal writes. */
static inline bool scene_mesh_try_color_patch(JceScene *scene, JceEntity entity,
                                              const JceJson *patch, const char *json)
{
    JceMeshColorMemo *memo = jce_scene_internal_mesh_color_memo(scene);
    JceMeshColorFields fields = {0};
    if (patch) {
        if (!scene_mesh_decode_colors(patch, &fields)) return false;
    } else {
        if (!memo->fields.mask || strcmp(memo->text, json) != 0) return false;
        fields = memo->fields;
    }
    const JceMeshRenderer *live = jce_scene_get_mesh_renderer_const(scene, entity);
    if (!scene_mesh_plain_colors(live)) return false;
    if (patch) {
        size_t n = 0;
        while (n < sizeof memo->text && json[n]) ++n;
        if (n < sizeof memo->text) {
            memcpy(memo->text, json, n + 1);
            memo->fields = fields;
        }
    }
    const unsigned seen = fields.mask;
    const float *value = fields.values;
    JceMeshRenderer next = *live;
    for (unsigned i = 0; i < 7; ++i) {
        if (!(seen & (1u << i))) continue;
        if (i < 4) next.base_color[i] = value[i];
        else next.emissive[i - 4] = value[i];
    }
    /* Even equal patches must publish the usual Flecs OnSet and cache
     * invalidation. Capture the tag first, as the setter can run observers. */
    bool shadow_only = jce_scene_mesh_renderer_shadow_only(scene, entity);
    /* No alpha or geometry changes are admitted to the metadata fast path. */
    jce_scene_internal_store_mesh(scene, entity, &next, !(seen & (1u << 3)));
    jce_scene_set_mesh_renderer_shadow_only(scene, entity, shadow_only);
    return true;
}

#endif
