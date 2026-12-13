/* Included only by jce_scene.c, which owns the private Flecs IDs. */
/* Read-only ecs_get_id variant for CONCURRENT worker-thread reads under
 * multi-threaded readonly mode. jce_scene_get_mesh_renderer uses ecs_get_mut
 * (write-intent → trips the exclusive-access assert, disallowed in readonly
 * mode); this is a verified pure read (flecs.c:9147) safe from many threads. */
const JceMeshRenderer *jce_scene_get_mesh_renderer_const(const JceScene *s, JceEntity e)
{
    if (!s) return NULL;
    ecs_entity_t re = jce_scene_resolve_entity((JceScene *)s, e);
    if (!re) return NULL;   /* resolve already proved liveness */
    return (const JceMeshRenderer *)ecs_get_id(s->world, re, ecs_id(JceMeshRenderer));
}

/* The common root mesh archetype can prove the absence of lights,
 * special draws and moving ancestors in one short type scan. Reject
 * every unfamiliar ID, including ChildOf, IsA and component modifiers.
 * No table pointers or entity generations survive this call. */
const JceMeshRenderer *jce_scene_internal_plain_root_mesh(const JceScene *s, JceEntity e)
{
    const ecs_entity_t id = jce_scene_resolve_entity(s, e);
    if (!id) return NULL;
    const ecs_type_t *type = ecs_get_type(s->world, id);
    if (!type) return NULL;
    bool mesh = false;
    for (int32_t i = 0; i < type->count; ++i) {
        const ecs_id_t component = type->array[i];
        if (component == ecs_id(JceMeshRenderer)) mesh = true;
        else if (component != ecs_id(JceTransform) &&
                 component != ecs_id(JceCompAuthoredOrder) &&
                 component != ecs_id(JceCompAuthoredName) &&
                 component != ecs_id(JceTagActive) &&
                 component != ecs_id(JceEditorMeta) &&
                 component != ecs_id(JceCompEnableState) &&
                 component != ecs_id(JceCompScriptDriven) &&
                 component != ecs_pair(ecs_id(EcsIdentifier), EcsName)) return NULL;
    }
    return mesh ? (const JceMeshRenderer *)ecs_get_id(s->world, id, ecs_id(JceMeshRenderer)) : NULL;
}

/* Only the world-cache metadata proof can ignore RGB and light parameters. Freeze, depth and
 * shadow keys still see every write, as do observers and material caches. */
JceMeshColorMemo *jce_scene_internal_mesh_color_memo(JceScene *s)
{
    return &s->mesh_color_memo;
}

uint64_t jce_scene_internal_metadata_gen(const JceScene *s)
{
    return s ? s->cull_data_gen - s->cull_metadata_exempt : 0;
}

void jce_scene_internal_store_mesh(JceScene *s, JceEntity e,
                                   const JceMeshRenderer *value, bool rgb_only)
{
    if (!s || !value) return;
    const ecs_entity_t re = jce_scene_resolve_entity(s, e);
    if (!re) return;
    /* Deferred commands may supersede a different mesh. Inherited values
     * can become owned on set. Both require ordinary invalidation. */
    const bool reuse = rgb_only && !ecs_is_deferred(s->world) &&
                       ecs_owns(s->world, re, JceMeshRenderer);
    JceMeshRenderer next = *value;
    jce_scene_normalise_mesh_renderer(s, &next);
    JCE_SCENE_COMPONENT_SET(s, re, JceMeshRenderer, &next);
    jce_scene_invalidate_entity_material(s, e);
    /* Count exactly this store, never absorb writes made by OnSet. */
    ++s->cull_data_gen;
    if (reuse) ++s->cull_metadata_exempt;
}

void jce_scene_set_mesh_renderer(JceScene *s, JceEntity e, const JceMeshRenderer *value)
{
    jce_scene_internal_store_mesh(s, e, value, false);
}
