#include <jce/os/core/jce_hashmap.h>

/* ── Per-entity LOD hysteresis state (large-world-opt P1 #6) ────────────────
 * Open-addressed (linear-probe) table keyed by entity id, replacing the former
 * fixed int8_t[1024] mask that aliased ~50× at 53k entities.  Stored value is
 * (level + 1); 0 == no record.  Grown on demand (load factor <= 0.5); pruned to
 * the live touched set so a streaming world can't grow it without bound. */
static uint32_t sr_lod_state_hash(uint32_t e) { return e * 2654435761u; }

static uint32_t sr_lod_slot(const JceSceneRenderer *sr, uint32_t entity)
{
    const uint32_t mask = sr->lod_state_cap - 1;
    uint32_t h = sr_lod_state_hash(entity) & mask;
    while (sr->lod_state[h].entity && sr->lod_state[h].entity != entity)
        h = (h + 1) & mask;
    return h;
}

/* Return the stored value (level+1; 0 = no record) for `entity`, marking it
 * touched so the prune keeps it.  Never grows. */
static uint8_t sr_lod_state_get(JceSceneRenderer *sr, uint32_t entity)
{
    if (!sr->lod_state || sr->lod_state_cap == 0 || entity == 0) return 0;
    SrLodStateEntry *en = &sr->lod_state[sr_lod_slot(sr, entity)];
    if (!en->entity) return 0;
    en->touched = true;
    return en->value;
}

static bool sr_lod_state_grow(JceSceneRenderer *sr, uint32_t need)
{
    uint32_t new_cap = sr->lod_state_cap ? sr->lod_state_cap : 1024;
    if (need > (1u << 30)) return false;
    new_cap = jce_hashmap_cap_pow2(need * 2u, new_cap);
    SrLodStateEntry *ns =
        (SrLodStateEntry *)JCE_CALLOC(new_cap, sizeof(SrLodStateEntry));
    if (!ns) return false;
    if (sr->lod_state) {
        uint32_t nmask = new_cap - 1;
        for (uint32_t i = 0; i < sr->lod_state_cap; i++) {
            SrLodStateEntry *o = &sr->lod_state[i];
            if (o->entity == 0) continue;
            uint32_t h = sr_lod_state_hash(o->entity) & nmask;
            while (ns[h].entity != 0) h = (h + 1) & nmask;
            ns[h] = *o;
        }
        JCE_FREE(sr->lod_state);
    }
    sr->lod_state = ns;
    sr->lod_state_cap = new_cap;
    return true;
}

/* Insert/overwrite the stored value for `entity` (value = level+1). */
static void sr_lod_state_set(JceSceneRenderer *sr, uint32_t entity, uint8_t value)
{
    if (entity == 0) return;
    uint32_t h = sr->lod_state_cap ? sr_lod_slot(sr, entity) : 0;
    if (!sr->lod_state_cap ||
        (!sr->lod_state[h].entity && sr->lod_state_count >= sr->lod_state_cap / 2u)) {
        if (!sr_lod_state_grow(sr, sr->lod_state_count + 1)) return;
        h = sr_lod_slot(sr, entity);
    }
    SrLodStateEntry *en = &sr->lod_state[h];
    if (en->entity == 0) { en->entity = entity; sr->lod_state_count++; }
    en->value   = value;
    en->touched = true;
}

/* Drop entries not referenced since the last prune so the table tracks the
 * active streamed set.  Called once per render after the LOD compute pass. */
void sr_lod_state_prune(JceSceneRenderer *sr)
{
    if (!sr->lod_state_count) return;
    SrLodStateEntry *table = sr->lod_state;
    const uint32_t cap = sr->lod_state_cap, mask = cap - 1;
    /* Walk backwards from a gap. Deletion shifts only already processed
     * survivors, and retiring an entire cluster removes its tail first. */
    uint32_t gap = 0;
    while (gap < cap && table[gap].entity) ++gap;
    if (gap == cap) return;
    for (uint32_t i = (gap - 1) & mask; i != gap; i = (i - 1) & mask) {
        SrLodStateEntry *en = &table[i];
        if (!en->entity || en->touched) {
            if (en->entity) en->touched = false;
            continue;
        }
        uint32_t hole = i;
        for (uint32_t k = (i + 1) & mask; table[k].entity; k = (k + 1) & mask) {
            if (jce_hashmap_shift_back(sr_lod_state_hash(table[k].entity) & mask, hole, k, cap)) {
                table[hole] = table[k];
                hole = k;
            }
        }
        table[hole] = (SrLodStateEntry){0};
        --sr->lod_state_count;
    }
}

/* ── Per-entity streaming-fade state (Direction B; dithered detail fade-in) ─
 * Parallel open-addressed table mirroring lod_state above (same hash, growth
 * load factor <= 0.5, and live-set prune): records the renderer phase-clock time
 * (sr->fade_time) at which an entity was FIRST seen in the color pass so the
 * dithered cross-fade can ramp (now - first_seen) / JCE_SR_FADE_DURATION.
 * Entirely inert until the first draw records a first-seen time. */
static bool sr_fade_state_grow(JceSceneRenderer *sr, uint32_t need)
{
    uint32_t new_cap = sr->fade_state_cap ? sr->fade_state_cap : 1024;
    if (need > (1u << 30)) return false;
    new_cap = jce_hashmap_cap_pow2(need * 2u, new_cap);
    SrFadeStateEntry *ns =
        (SrFadeStateEntry *)JCE_CALLOC(new_cap, sizeof(SrFadeStateEntry));
    if (!ns) return false;
    if (sr->fade_state) {
        uint32_t nmask = new_cap - 1;
        for (uint32_t i = 0; i < sr->fade_state_cap; i++) {
            SrFadeStateEntry *o = &sr->fade_state[i];
            if (o->entity == 0) continue;
            uint32_t h = sr_lod_state_hash(o->entity) & nmask;
            while (ns[h].entity != 0) h = (h + 1) & nmask;
            ns[h] = *o;
        }
        JCE_FREE(sr->fade_state);
    }
    sr->fade_state = ns;
    sr->fade_state_cap = new_cap;
    return true;
}

/* Pure lookup shared with the colour-order eligibility check. */
static uint32_t sr_fade_slot(const JceSceneRenderer *sr, uint32_t entity)
{
    uint32_t mask = sr->fade_state_cap - 1;
    uint32_t h = sr_lod_state_hash(entity) & mask;
    while (sr->fade_state[h].entity != 0 && sr->fade_state[h].entity != entity)
        h = (h + 1) & mask;
    return h;
}

/* Return this entity's normalized fade-in factor in [0,1] (1 = fully present),
 * recording the first-seen time on first call.  Marks the entry touched so the
 * prune keeps it.  Returns 1.0 (no fade) when the phase clock is not advancing
 * (still editor preview, fade_time == 0): nothing is streaming, so a static
 * scene renders byte-identically. */
float sr_fade_factor_for_entity(JceSceneRenderer *sr, uint32_t entity)
{
    if (entity == 0) return 1.0f;
    /* Clock not advancing (still editor) => never fade.  fade_time only grows
     * while dt_sec>0 (Play / streaming), so this is the static-scene fast exit. */
    if (sr->fade_time <= 0.0f) return 1.0f;

    uint32_t h = sr->fade_state_cap ? sr_fade_slot(sr, entity) : 0;
    if (!sr->fade_state_cap ||
        (!sr->fade_state[h].entity && sr->fade_state_count >= sr->fade_state_cap / 2u)) {
        if (!sr_fade_state_grow(sr, sr->fade_state_count + 1)) return 1.0f;
        h = sr_fade_slot(sr, entity);
    }
    SrFadeStateEntry *en = &sr->fade_state[h];
    if (en->entity == 0) {
        /* First sighting this session: stamp the start of the fade. */
        en->entity = entity;
        en->first_seen = sr->fade_time;
        sr->fade_state_count++;
    }
    en->touched = true;
    float age = sr->fade_time - en->first_seen;
    if (age <= 0.0f) return 0.0f;                 /* just appeared this frame */
    if (age >= JCE_SR_FADE_DURATION) {
        en->done = true;                          /* retire: prune-immune now */
        return 1.0f;
    }
    return age / JCE_SR_FADE_DURATION;
}

/* Only unfinished fades need a touch. Completed entries must survive until
 * scene reset, so that hidden entities never restart their fade or require a
 * full resident-entity walk to keep them alive. */
void sr_fade_state_prune(JceSceneRenderer *sr)
{
    if (!sr->fade_state_count) return;
    SrFadeStateEntry *table = sr->fade_state;
    const uint32_t cap = sr->fade_state_cap, mask = cap - 1;
    /* Walk backwards from a gap. Deletion shifts only already processed
     * survivors, and retiring an entire cluster removes its tail first. */
    uint32_t gap = 0;
    while (gap < cap && table[gap].entity) ++gap;
    if (gap == cap) return;
    for (uint32_t i = (gap - 1) & mask; i != gap; i = (i - 1) & mask) {
        SrFadeStateEntry *en = &table[i];
        if (!en->entity || en->touched || en->done) {
            if (en->entity) en->touched = false;
            continue;
        }
        uint32_t hole = i;
        for (uint32_t k = (i + 1) & mask; table[k].entity; k = (k + 1) & mask) {
            if (jce_hashmap_shift_back(sr_lod_state_hash(table[k].entity) & mask, hole, k, cap)) {
                table[hole] = table[k];
                hole = k;
            }
        }
        table[hole] = (SrFadeStateEntry){0};
        --sr->fade_state_count;
    }
}
