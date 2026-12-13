/* Colour gather only. The caller explicitly warrants that these pieces may
 * exchange order. Never move an ECS entry or change the per-entity cache key. */
#ifndef JCE_SR_OPAQUE_TILES_H
#define JCE_SR_OPAQUE_TILES_H

#include <math.h>
#include <string.h>

enum { SR_TILE_WINDOW = 64 };

typedef struct {
    int first, end;
    int indices[SR_TILE_WINDOW];
    float depth[SR_TILE_WINDOW];
} SrTileRun;

/* Looking ahead must not start a streaming fade or touch its lifetime. */
static bool sr_tile_settled(const JceSceneRenderer *sr, uint32_t entity)
{
    if (sr->fade_time <= 0.0f) return true;
    if (!sr->fade_state_cap || !entity) return false;
    const uint32_t i = sr_fade_slot(sr, entity);
    return sr->fade_state[i].entity == entity && sr->fade_state[i].done;
}

static bool sr_tile_depth(JceSceneRenderer *sr, JceScene *scene, JceEntity entity,
                          int i, const jce_mat4 *view, float *depth, uint32_t *program)
{
    const SrEntityCull *ec = &sr->ecull[i];
    if (ec->render_kind != SR_RK_MODEL || !ec->world_valid || ec->lod_culled ||
        ec->lod_level || !(ec->lod_fade >= 1.0f)) return false;
    const JceMeshRenderer *mr = jce_scene_get_mesh_renderer_const(scene, entity);
    if (!mr || !mr->visible || mr->alpha_mode || mr->stencil_func || mr->toon ||
        mr->has_albedo_runtime || mr->render_priority ||
        !mr->material_path || !mr->mesh_path ||
        strcmp(mr->material_path, sr->tile_material) ||
        strncmp(mr->mesh_path, sr->tile_root, sr->tile_root_len) ||
        !jce_scene_component_enabled(scene, entity, JCE_COMP_FLAG_MESH_RENDERER) ||
        jce_scene_mesh_renderer_shadow_only(scene, entity) ||
        !sr_tile_settled(sr, (uint32_t)entity)) return false;

    /* Deserialization may prelink the authored material. Keep resolved
     * handles separate from path-only bindings and from other programs. */
    if (mr->has_custom_program && mr->custom_program_idx == UINT16_MAX) return false;
    *program = mr->has_custom_program ? mr->custom_program_idx : UINT32_MAX;
    const JceModel *model = jce_scene_renderer_get_model(sr, mr->mesh_path);
    if (!model || jce_model_has_blended_primitives(model) || jce_model_depth_masked(model))
        return false;
    const jce_mat4 *world = &sr->ecull_world[i];
    const jce_vec4 pivot = jce_v4(world->col[3].x, world->col[3].y, world->col[3].z, 1.0f);
    const jce_vec4 eye = jce_m4_mul_v4(view, pivot);
    *depth = -eye.z;
    return isfinite(*depth);
}

/* Stable bounded insertion sort on a run of consecutive eligible tiles.
 * Any other entity terminates the run. The cap bounds worst-case work and
 * avoids a frame allocation even on exceptionally large maps. */
static int sr_tile_index(SrTileRun *run, JceSceneRenderer *sr, JceScene *scene,
                         const EntityList *list, int at, const jce_mat4 *view)
{
    if (at < run->end) return run->indices[at - run->first];
    run->first = run->end = at;
    uint32_t program = UINT32_MAX;
    while (run->end < list->count && run->end - at < SR_TILE_WINDOW) {
        int i = run->end;
        float depth;
        uint32_t current;
        if (!sr_tile_depth(sr, scene, list->entities[i], i, view, &depth, &current)) break;
        if (i != at && program != current) break;
        program = current;
        int dst = i - at;
        while (dst && run->depth[dst - 1] > depth) {
            run->indices[dst] = run->indices[dst - 1];
            run->depth[dst] = run->depth[dst - 1];
            --dst;
        }
        run->indices[dst] = i;
        run->depth[dst] = depth;
        ++run->end;
    }
    return run->end > at ? run->indices[0] : at;
}
#endif
