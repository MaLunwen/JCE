/* Render-thread model geometry publication and retained CPU state. */
#include "jce_sr_internal.h"
#include "jce_scene_internal.h"

static const char *sr_mesh_renderer_model_path_for(JceScene *scene, JceEntity e,
                                            const JceMeshRenderer *mr)
{
    if (!mr || !mr->visible || !mr->mesh_path[0]) return NULL;
    if (!jce_scene_component_enabled(scene, e, JCE_COMP_FLAG_MESH_RENDERER)) return NULL;
    return sr_is_gltf_model_path(mr->mesh_path) ? mr->mesh_path : NULL;
}

const char *sr_mesh_renderer_model_path(JceScene *scene, JceEntity e)
{
    return sr_mesh_renderer_model_path_for(scene, e,
                                            jce_scene_get_mesh_renderer(scene, e));
}

static const char *sr_skeleton_bounds_path(JceScene *scene, JceEntity e)
{
    const JceSkeletalAnimatorComponent *sa = jce_scene_get_skeletal_animator(scene, e);
    return sa && sa->skeleton_path[0] ? sa->skeleton_path : NULL;
}

const char *sr_model_bounds_path(JceScene *scene, JceEntity e)
{
    const char *path = sr_skeleton_bounds_path(scene, e);
    return path ? path : sr_mesh_renderer_model_path(scene, e);
}

bool sr_shadow_caster_aabb(JceSceneRenderer *sr, JceScene *scene,
                           JceEntity e, const jce_mat4 *world,
                           jce_vec3 *out_mn, jce_vec3 *out_mx)
{
    /* The ecull miss already checked Transform and composed its world matrix. */
    if (!world) {
        sr_model_bounds_track(sr, e, NULL);
        return false;
    }

    const JceMeshRenderer *mr = NULL;
    const char *path = sr_skeleton_bounds_path(scene, e);
    if (!path) {
        mr = jce_scene_get_mesh_renderer(scene, e);
        path = sr_mesh_renderer_model_path_for(scene, e, mr);
    }
    sr_model_bounds_track(sr, e, path);

    float mn[3], mx[3];
    if (path) {
        SrModelCache *mc = sr_get_model(sr, path, (uint32_t)e);
        if (!mc || !mc->model || !jce_model_get_aabb(mc->model, mn, mx)) return false;
    } else {
        JceMesh *mesh = mr ? sr_resolve_mesh(sr, mr) : NULL;
        if (!mesh) return false;
        jce_mesh_get_aabb(mesh, mn, mx);
    }
    sr_transform_aabb(world, jce_v3(mn[0], mn[1], mn[2]),
                       jce_v3(mx[0], mx[1], mx[2]), out_mn, out_mx);
    return true;
}

static bool model_subscriber_alive(void *user, uint64_t entity)
{
    return jce_scene_entity_alive(user, entity);
}

void sr_model_bounds_retire_geometry(JceSceneRenderer *sr)
{
    sr->model_bounds_geometry_dirty = false;
    sr->cull_frame_valid = false;
    sr->shadow_space_valid = false;
    sr->shadow_cache_cascades = 0;
    for (int i = 0; i < JCE_CSM_MAX_CASCADES; ++i)
        sr->shadow_cache_valid[i] = false;
    for (size_t i = 0; i < sizeof sr->pre_cache / sizeof sr->pre_cache[0]; ++i)
        sr->pre_cache[i].valid = false;
    sr->depth_history.valid = false;
    sr->occlusion_history.valid = false;
    sr->depth_history_reused = false;
}

void sr_model_bounds_drop_tables(JceSceneRenderer *sr)
{
    sr_bounds_cache_reset(sr);
    sr->model_bounds_focus_collect_valid = false;
    ++sr->model_bounds_focus_revision;
    sr->ecull_frz_valid = false;
    sr->ecull_metadata_valid = false;
    sr->eidx_list_gen = 0;
}

void sr_model_bounds_reset(JceSceneRenderer *sr)
{
    if (sr->model_bounds_enabled) {
        SrModelDeps *deps = &sr->model_bounds_deps;
        if (deps->epoch == UINT64_MAX)
            deps->fallback = true;
        else
            sr_model_deps_reset(deps, deps->epoch + 1);
    }
    sr->model_bounds_roster = 0;
    sr_model_bounds_drop_tables(sr);
    sr_model_bounds_retire_geometry(sr);
}

void sr_model_bounds_enter(JceSceneRenderer *sr, JceScene *scene)
{
    const uint64_t instance = jce_scene_internal_instance_id(scene);
    if (sr->model_bounds_scene != instance) {
        sr_model_bounds_reset(sr);
        sr->model_bounds_scene = instance;
        sr->resource_prepared_valid = false;
    }
    if (!sr->model_bounds_enabled) return;
    const uint64_t roster = jce_scene_get_roster_epoch(scene);
    if (sr->model_bounds_roster != roster) {
        SrModelDeps *deps = &sr->model_bounds_deps;
        sr_model_deps_prune(deps, deps->epoch, model_subscriber_alive, scene);
        sr->model_bounds_roster = roster;
    }
}

void sr_model_bounds_note(JceSceneRenderer *sr, const char *path, JceModel *ready)
{
    /* Publication invalidates retained geometry in both modes. The default
     * mode batches a conservative refresh at the next existing drain boundary;
     * dependency tracking and selective row repair remain opt-in. */
    sr->model_bounds_geometry_dirty = true;
    sr_local_shadow_resource_published(sr);
    if (!sr->model_bounds_enabled) return;
    SrModelDeps *deps = &sr->model_bounds_deps;
    if (sr->model_bounds_revision == UINT64_MAX) {
        deps->fallback = true;
        return;
    }
    SrModelDepEvent event = {0};
    event.revision = ++sr->model_bounds_revision;
    event.ready = ready != NULL;
    event.has_aabb = ready && jce_model_get_aabb(ready, event.min, event.max);
    sr_model_deps_publish(deps, deps->epoch, path, &event);
}

void sr_model_bounds_track(JceSceneRenderer *sr, JceEntity entity, const char *path)
{
    if (!sr->model_bounds_enabled) return;
    SrModelDeps *deps = &sr->model_bounds_deps;
    if (path)
        sr_model_deps_bind(deps, deps->epoch, entity, path);
    else if (deps->row_count)
        sr_model_deps_remove(deps, deps->epoch, entity);
}
