/* ── Persistent cull broad-phase: per-entity space-handle map ─────────────
 * The cull grid is kept across frames (insert once, update only moved, remove
 * despawned).  This open-addressed table maps a STABLE entity id to its space
 * handle + the AABB it was last bucketed with, so the per-frame maintenance is
 * proportional to entities that actually moved/appeared/vanished — a static
 * city pays ~0/frame.  Mirrors the wcache hashing. */
static uint32_t sr_cull_map_hash(uint32_t e) { return e * 2654435761u; }

static struct SrCullSpaceEntry *sr_cull_map_find(JceSceneRenderer *sr,
                                                 uint32_t entity)
{
    if (!sr->cull_map || sr->cull_map_cap == 0 || entity == 0) return NULL;
    uint32_t mask = sr->cull_map_cap - 1;
    uint32_t h = sr_cull_map_hash(entity) & mask;
    for (uint32_t i = 0; i < sr->cull_map_cap; i++) {
        uint32_t s = (h + i) & mask;
        struct SrCullSpaceEntry *en = &sr->cull_map[s];
        if (!en->used) return NULL;                  /* open slot ends probe */
        if (en->entity == entity) return en;
    }
    return NULL;
}

static bool sr_cull_map_grow(JceSceneRenderer *sr, uint32_t need)
{
    uint32_t new_cap = sr->cull_map_cap ? sr->cull_map_cap : 1024;
    while (need > new_cap / 2u) {
        if (new_cap > UINT32_MAX / 2u) return false;
        new_cap *= 2u;
    }
    struct SrCullSpaceEntry *ns = (struct SrCullSpaceEntry *)
        JCE_CALLOC(new_cap, sizeof(struct SrCullSpaceEntry));
    if (!ns) return false;
    if (sr->cull_map) {
        uint32_t nmask = new_cap - 1;
        for (uint32_t i = 0; i < sr->cull_map_cap; i++) {
            struct SrCullSpaceEntry *o = &sr->cull_map[i];
            if (!o->used) continue;
            uint32_t h = sr_cull_map_hash(o->entity) & nmask;
            while (ns[h].used) h = (h + 1) & nmask;
            ns[h] = *o;
        }
        JCE_FREE(sr->cull_map);
    }
    sr->cull_map = ns;
    sr->cull_map_cap = new_cap;
    return true;
}

static struct SrCullSpaceEntry *sr_cull_map_insert_slot(JceSceneRenderer *sr,
                                                        uint32_t entity)
{
    if (sr->cull_map_count >= sr->cull_map_cap / 2u) {
        if (!sr_cull_map_grow(sr, sr->cull_map_count + 1)) return NULL;
    }
    uint32_t mask = sr->cull_map_cap - 1;
    uint32_t h = sr_cull_map_hash(entity) & mask;
    while (sr->cull_map[h].used && sr->cull_map[h].entity != entity)
        h = (h + 1) & mask;
    struct SrCullSpaceEntry *en = &sr->cull_map[h];
    if (!en->used) { en->used = true; en->entity = entity; sr->cull_map_count++; }
    return en;
}

/* Drop EVERY persistent handle + the map (used when the grid must be rebuilt
 * because its world bounds/resolution changed).  The grid itself is reset by
 * the caller; here we just forget the handle bookkeeping so everything is
 * reinserted fresh. */
static void sr_cull_map_clear(JceSceneRenderer *sr)
{
    if (sr->cull_map)
        memset(sr->cull_map, 0,
               sr->cull_map_cap * sizeof(struct SrCullSpaceEntry));
    sr->cull_map_count = 0;
}

/* Visit each linear-probe cluster from its start, even if it wraps through
 * slot zero. After the first deletion, reinsert each survivor into the
 * earliest hole on its own probe path. Its current slot is still occupied,
 * so the destination cannot be ahead of the cursor. No scratch table and
 * no repeated shifting of a whole chain when many entities leave together. */
static void sr_cull_grid_retire(JceSceneRenderer *sr, uint32_t gen)
{
    struct SrCullSpaceEntry *table = sr->cull_map;
    const uint32_t mask = sr->cull_map_cap - 1u;
    uint32_t empty = 0;
    while (table[empty].used) ++empty; /* at most half full */
    bool gap = false;
    for (uint32_t i = (empty + 1u) & mask; i != empty; i = (i + 1u) & mask) {
        struct SrCullSpaceEntry *entry = &table[i];
        if (!entry->used) {
            gap = false;
        } else if (entry->seen_gen != gen) {
            jce_space_remove(sr->cull_space, entry->handle);
            entry->used = false;
            --sr->cull_map_count;
            ++sr->stat_cull_removed;
            gap = true;
        } else if (gap) {
            uint32_t dest = sr_cull_map_hash(entry->entity) & mask;
            while (dest != i && table[dest].used) dest = (dest + 1u) & mask;
            if (dest != i) {
                table[dest] = *entry;
                entry->used = false;
            }
        }
    }
}

static void sr_cull_grid_sync(JceSceneRenderer *sr, const EntityList *list,
                              const JceAABB *aabbs, bool *visible)
{
    /* New cull generation: entities seen this call are stamped with it; any map
     * entry NOT stamped is despawned (or off-list) and removed below. */
    const uint32_t gen = ++sr->cull_gen;
    uint32_t seen = 0;

    for (int i = 0; i < list->count; i++) {
        if (visible[i]) continue;     /* transform-less; already kept, not gridded */
        uint32_t e = (uint32_t)list->entities[i];
        struct SrCullSpaceEntry *en = sr_cull_map_find(sr, e);
        if (!en) {
            en = sr_cull_map_insert_slot(sr, e);
            if (!en) { /* OOM: fall back to keeping it visible (never wrongly cull) */
                visible[i] = true;
                continue;
            }
            en->handle = jce_space_insert(sr->cull_space, aabbs[i], (uint32_t)i);
            en->last_min = aabbs[i].min;
            en->last_max = aabbs[i].max;
            sr->stat_cull_inserted++;
            ++seen; /* a new slot can already contain gen, including zero */
        } else {
            if (en->seen_gen != gen) ++seen;
            /* Re-bucket only when the AABB actually changed (moved/animated);
             * the cell-range guard inside jce_space_update makes a sub-cell move
             * free too, but skipping the call entirely keeps static entities at
             * literally zero work. */
            const jce_vec3 nmn = aabbs[i].min, nmx = aabbs[i].max;
            if (nmn.x != en->last_min.x || nmn.y != en->last_min.y ||
                nmn.z != en->last_min.z || nmx.x != en->last_max.x ||
                nmx.y != en->last_max.y || nmx.z != en->last_max.z) {
                jce_space_update(sr->cull_space, en->handle, aabbs[i]);
                en->last_min = nmn;
                en->last_max = nmx;
                sr->stat_cull_updated++;
            }
            /* Remap the stable handle to THIS frame's render-list index for the
             * query (cheap; no cell touch). */
            jce_space_set_user_id(sr->cull_space, en->handle, (uint32_t)i);
        }
        en->seen_gen = gen;
    }

    /* Moving objects alone never require scanning the table. */
    if (seen < sr->cull_map_count) sr_cull_grid_retire(sr, gen);
}

static bool sr_cull_hits_reserve(JceSceneRenderer *sr, uint32_t count)
{
    if (count <= sr->cull_hit_cap) return true;
    uint32_t cap = sr->cull_hit_cap ? sr->cull_hit_cap : 256u;
    while (cap < count) {
        if (cap > UINT32_MAX / 2u) return false;
        cap *= 2u;
    }
    if (cap > SIZE_MAX / sizeof(uint32_t)) return false;
    uint32_t *hits = (uint32_t *)JCE_REALLOC(sr->cull_hit_buf, cap * sizeof(uint32_t));
    if (!hits) return false;
    sr->cull_hit_buf = hits;
    sr->cull_hit_cap = cap;
    return true;
}
