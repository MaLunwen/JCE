/*
 * jce_scene_renderer.c  Engine scene renderer implementation.
 *
 * Adapted from editor's scene render code, factored to render a JceScene
 * directly with no editor-state coupling.
 *
 * ARCHITECTURE NOTE (Wave 8c Phase 3):
 * This implementation file includes middleware headers (scene, animation, LOD)
 * to access component data and iterate the ECS. However, the PUBLIC API in
 * jce_scene_renderer.h uses only opaque types (JceScene*, JceEntity) and
 * does NOT expose flecs or ECS implementation details. This satisfies
 * The-Forge layering: the renderer's public interface depends only on
 * renderer + resource layers; middleware dependency is an implementation detail.
 */

#include "jce_sr_nodraw.h"
#include "jce_sr_model_diagnostics.h"
#include "jce_terrain_cache.h"
#include "jce_sr_internal.h"
#include "jce_sr_shadow_targets.h"
#include "jce_sr_tod_key.h"
#include "jce_sr_model_table.h"
#include "jce_sr_colour_output.h"
#include "jce_scene_video_internal.h"
#include "jce_scene_internal.h"
#include "jce_scene_fog_look_internal.h"
#include "jce_sr_portal.h"
#include "jce_sr_depth_prepass.h"
#include <SDL3/SDL.h>   /* SDL_IOStream for the JCE_DBG_ENV_LOG probe */   /* JceSceneRenderer struct + Sr* types (split foundation) */
#include <jce/os/core/jce_timer.h>
#include <jce/os/core/jce_perf_phase.h>
#include "os/core/jce_trace_scope_internal.h"
#include "middleware/animation/jce_morph_gpu.h"
#include "renderer/jce_renderer_caps_internal.h"
#include "renderer/jce_renderer_lifecycle_internal.h"
#include "renderer/jce_render_encoder.h"
#include "renderer/jce_render_pipeline_internal.h"
#include "renderer/jce_gltf_loader.h"

/* ── Entity collection ────────────────────────────────────────────── */

/* EntityList is defined in jce_sr_internal.h so the split jce_sr_*.c modules
 * share one definition. */

/* Forward decl: the persistent (cross-frame) focus-cull world-AABB cache lookup,
 * defined later in this TU.  collect_entity_cb consults it so a world-spanning
 * entity (e.g. the big ground terrain at the origin) is kept when its cached
 * WORLD-AABB overlaps the focus region, not merely when its centre is within
 * cull_radius — see SrCollectCtx below.  Unlike the static wcache this cache
 * covers EVERY collected entity (incl. rigidbody-bearing static terrain). */
static void sr_update_cloud_shadow(JceSceneRenderer *sr, const JceScene *scene,
                                   const JceCamera *camera, const JceSceneRenderingSettings *rs,
                                   const float sun[3]);

/* Texture uploads run before every bgfx view. One main render owns the map
 * for the device frame so earlier draws cannot see new bytes with old bounds.
 * A reduced render submitted before the owner binds neutral transmittance. */
static void sr_update_cloud_shadow_frame(JceSceneRenderer *sr, const JceScene *scene,
                                         const JceCamera *camera,
                                         const JceSceneRenderingSettings *rs,
                                         jce_vec3 to_sun, bool reduced, bool sky_drawn)
{
    sr->cloud_shadow_view_valid = false;
    const bool cloud_sky = sky_drawn && rs &&
        (rs->sky_mode == JCE_SCENE_SKY_PHYSICAL || rs->sky_mode == JCE_SCENE_SKY_STYLIZED);
    const uint32_t frame = jce_renderer_get_frame_index(sr->renderer);
    if (sr->cloud_shadow_scene && sr->cloud_shadow_frame == frame) {
        sr->cloud_shadow_view_valid = sr->cloud_shadow_scene == scene && sr->cloud_shadow_valid &&
            (!cloud_sky || sr_cloud_atlas_shadow_compatible(sr));
        return;
    }
    if (reduced) return;

    const bool scene_changed = sr->cloud_shadow_scene != scene;
    sr->cloud_shadow_scene = scene;
    sr->cloud_shadow_frame = frame;
    const float sun[3] = { to_sun.x, to_sun.y, to_sun.z };
    const float sun_len2 = sun[0] * sun[0] + sun[1] * sun[1] + sun[2] * sun[2];
    /* Match the minimum solar elevation in jce_cloud_shadow_bake_rows. */
    const bool solar_active = isfinite(sun_len2) && sun_len2 > 1e-12f &&
                              sun[1] / sqrtf(sun_len2) >= 0.05f;
    const int st = (!rs) ? 0
        : (!isfinite(rs->cloud_coverage) || !(rs->cloud_coverage > 0.0f)) ? 1
        : (!solar_active) ? 2 : 3;
    if (st != sr->cloud_shadow_report) {
        sr->cloud_shadow_report = st;
        if (st == 3)
            LOG_INFO(LOG_TAG, "cloud shadow: baking (coverage=%.2f)",
                     (double)rs->cloud_coverage);
        else
            LOG_INFO(LOG_TAG, "cloud shadow: OFF (%s)",
                     st == 0 ? "no scene rendering settings"
                   : st == 1 ? "no cloud coverage"
                             : "no sun above the bake threshold");
    }
    if (scene_changed || st != 3) {
        sr->cloud_shadow_valid = false;
        sr->cloud_bake_row = sr->cloud_shadow_res;
        sr->cloud_shadow_sun.held = false;
    }
    if (st != 3) return;

    sr_update_cloud_shadow(sr, scene, camera, rs, sun);
    /* During shape edits the old sky atlas can stay resident. Do not combine
     * it with a shadow baked for the newer shape. */
    sr->cloud_shadow_view_valid = sr->cloud_shadow_valid &&
        (!cloud_sky || sr_cloud_atlas_shadow_compatible(sr));
}

/* Grow the per-frame entity list to hold at least `need` elements.  Initial
 * capacity is SR_MAX_ENTITIES (allocated lazily on first reserve), then 2× on
 * demand — so a scene with <= SR_MAX_ENTITIES entities reallocs at most once
 * (the first frame) and never again, matching the old fixed-array performance.
 * Grow-BEFORE-write: callers reserve before writing list->entities[count], so no
 * captured pointer is invalidated by the realloc.  Returns false (leaving the
 * old buffer + cap intact) only on allocation failure. */
bool sr_entity_list_reserve(EntityList *list, int need)
{
    if (need <= list->cap) return true;
    int new_cap = list->cap > 0 ? list->cap : SR_MAX_ENTITIES;
    while (new_cap < need) {
        /* Guard against int overflow on absurd entity counts (INT_MAX/2
         * without pulling in <limits.h>; matches SR_SM_STATE_SEED style). */
        if (new_cap > 1073741823) { new_cap = need; break; }
        new_cap *= 2;
    }
    JceEntity *grown = (JceEntity *)JCE_REALLOC(list->entities,
                                                (size_t)new_cap * sizeof(JceEntity));
    if (!grown) return false;   /* keep old buffer/cap; caller drops overflow */
    list->entities = grown;
    list->cap      = new_cap;
    return true;
}

/* User-data for collect_entity_cb. Carries the focus-bounded ("draw distance")
 * cull state in addition to the output list. When `enabled` is false (the
 * default — see jce_scene_render_config_default / memset'd configs), the
 * collect is byte-identical to the original "collect all" behaviour. */
typedef struct {
    EntityList       *list;
    JceScene         *scene;
    JceSceneRenderer *sr;     /* for the persistent focus-cull AABB lookup */
    float       fx, fz;   /* focus point (XZ); y is intentionally ignored */
    float       r2;       /* (radius + margin) squared; horizontal cull */
    bool        enabled;
    int         prior_count;
    bool        same_layout;
    bool        complete;
} SrCollectCtx;

static void collect_entity_cb(JceScene *s, JceEntity e, void *ud)
{
    (void)s;
    SrCollectCtx *ctx = (SrCollectCtx *)ud;
    EntityList   *list = ctx->list;
    /* Large-world capacity: GROW the list instead of silently dropping at the
     * cap (the legacy `>= SR_MAX_ENTITIES return` capped a 53k-entity world at
     * 32k, so ~20k entities never rendered).  Grow BEFORE writing the new
     * element below.  On allocation failure, drop gracefully with a one-time
     * warning (preserve the old behaviour of not crashing). */
    if (list->count + 1 > list->cap) {
        if (!sr_entity_list_reserve(list, list->count + 1)) {
            ctx->same_layout = false;
            ctx->complete = false;
            static bool warned = false;
            if (!warned) {
                warned = true;
                LOG_WARN(LOG_TAG, "entity list grow failed at %d entities; "
                                  "dropping the remainder this frame", list->count);
            }
            return;
        }
    }

    if (ctx->enabled && jce_scene_has_transform(ctx->scene, e)) {
        /* Focus-bounded ("draw distance") cull.  The CORRECT test is whether the
         * entity's WORLD-AABB overlaps the focus disc — NOT whether its transform
         * ORIGIN is within the radius.  A world-spanning entity (e.g. the single
         * large ground/terrain mesh authored at the origin) has its origin at
         * (0,0,0); once the focus moves >cull_radius from the origin the legacy
         * origin test culled it, so ALL ground vanished off-centre.  Its world
         * AABB, however, still covers the focus, so the overlap test keeps it
         * while small streamed props far from focus (whose AABB does not overlap)
         * are still culled.
         *
         * The world AABB is read from the PERSISTENT cross-frame static cache
         * (sr_wcache), which already tracks each static entity's world bounds and
         * survives across frames.  An entity is collected at least once via the
         * origin fallback below, the ecull build then stores its AABB, and every
         * subsequent frame this overlap test sees it — so a world-spanning entity
         * stays resident.  No model loads happen here (cache read only).
         *
         * NOTE the AABB is read from the PERSISTENT focus-cull cache
         * (sr_focus_aabb), populated at the END of the ecull build for EVERY
         * collected entity (static OR dynamic — a rigidbody-bearing static terrain
         * must survive too, which is exactly the off-centre ground case).  A/B +
         * safety hatch: JCE_DISABLE_FOCUS_AABB=1 reverts to the pure origin test. */
        static int s_focus_aabb_disabled = -1;
        if (s_focus_aabb_disabled < 0) {
            const char *dv = getenv("JCE_DISABLE_FOCUS_AABB");
            s_focus_aabb_disabled = (dv && dv[0] && dv[0] != '0') ? 1 : 0;
        }
        bool kept = false;
        if (ctx->sr && !s_focus_aabb_disabled) {
            struct SrFocusAabbEntry *fa =
                sr_focus_aabb_find(ctx->sr, e);
            if (fa) {
                /* Closest point on the AABB (XZ) to the focus, squared distance:
                 * inside the box on an axis contributes 0 to that axis. */
                float cx = ctx->fx, cz = ctx->fz;
                float qx = cx < fa->wmin.x ? fa->wmin.x
                         : (cx > fa->wmax.x ? fa->wmax.x : cx);
                float qz = cz < fa->wmin.z ? fa->wmin.z
                         : (cz > fa->wmax.z ? fa->wmax.z : cz);
                float dx = qx - cx, dz = qz - cz;
                if (dx * dx + dz * dz > ctx->r2)
                    return; /* AABB does not reach the focus disc — cull */
                kept = true;  /* overlaps → keep regardless of origin distance */
            }
        }
        if (!kept) {
            /* No cached AABB yet (first sight of this entity, or a non-static
             * entity that never enters the cache): fall back to the cheap
             * origin distance test.  Y differences must NOT cull (a high survey
             * camera looking at the ground keeps the ground area).  This collects
             * the entity once; the ecull build then caches its AABB for the
             * overlap test on subsequent frames. */
            JceTransform *t = jce_scene_get_transform(ctx->scene, e);
            if (t) {
                float dx = t->position.x - ctx->fx;
                float dz = t->position.z - ctx->fz;
                if (dx * dx + dz * dz > ctx->r2)
                    return; /* outside draw distance — skip */
            }
        }
    }

    /* Compare before overwriting this slot. Every camera move still applies
     * the exact focus test above; only an identical ordered result can retain
     * the layout generation consumed by ecull and the shadow grids. */
    if (ctx->same_layout &&
        (list->count >= ctx->prior_count || list->entities[list->count] != e))
        ctx->same_layout = false;
    list->entities[list->count++] = e;
}

/* The focus-disc membership test collect_entity_cb applies, extracted so the
 * collect cache's incremental check (L2) can re-evaluate JUST the dirty
 * entities against the SAME semantics (stale focus-AABB table first, live
 * origin fallback) instead of re-walking the scene. */
static bool sr_collect_in_focus(JceSceneRenderer *sr, JceScene *scene,
                                JceEntity e, float fx, float fz, float r2)
{
    if (!jce_scene_has_transform(scene, e)) return true;   /* cb keeps these */
    static int s_focus_aabb_disabled = -1;
    if (s_focus_aabb_disabled < 0) {
        const char *dv = getenv("JCE_DISABLE_FOCUS_AABB");
        s_focus_aabb_disabled = (dv && dv[0] && dv[0] != '0') ? 1 : 0;
    }
    if (sr && !s_focus_aabb_disabled) {
        struct SrFocusAabbEntry *fa = sr_focus_aabb_find(sr, e);
        if (fa) {
            float qx = fx < fa->wmin.x ? fa->wmin.x
                     : (fx > fa->wmax.x ? fa->wmax.x : fx);
            float qz = fz < fa->wmin.z ? fa->wmin.z
                     : (fz > fa->wmax.z ? fa->wmax.z : fz);
            float dx = qx - fx, dz = qz - fz;
            return dx * dx + dz * dz <= r2;
        }
    }
    JceTransform *t = jce_scene_get_transform(scene, e);
    if (t) {
        float dx = t->position.x - fx;
        float dz = t->position.z - fz;
        return dx * dx + dz * dz <= r2;
    }
    return true;
}

/* ── Forward declarations for Phase 3 helpers ─────────────────────── */
/* The material-registry helpers (sr_reset_material_cache / sr_compute_material_key
 * / sr_register_material / sr_bind_material_cb), sr_inline_bind_pbr_global and
 * sr_extract_frustum_planes are now declared in jce_sr_internal.h (cross-module
 * helpers consumed by jce_sr_draw.c). */

void sr_rq_collect(JceSceneRenderer *sr, JceRenderQueue *q)
{
    if (!sr || !q) return;
    JceRenderQueueStats s;
    jce_rq_last_stats(q, &s);
    sr->stat_rq.commands_in     += s.commands_in;
    sr->stat_rq.submits_out     += s.submits_out;
    sr->stat_rq.batches_merged  += s.batches_merged;
    sr->stat_rq.instances_total += s.instances_total;
    sr->stat_rq_active           = true;
}

void sr_rq_flush_queue_and_collect(JceSceneRenderer *sr, JceRenderQueue *q)
{
    if (!sr || !q) return;
    jce_rq_flush(q, sr->renderer);
    sr_rq_collect(sr, q);
}

void sr_rq_flush_and_collect(JceSceneRenderer *sr)
{
    if (!sr) return;
    sr_rq_flush_queue_and_collect(sr, sr->render_queue);
}

bool entity_enabled(JceScene *scene, JceEntity e)
{
    /* Single get (NULL when absent) instead of has+get — this runs per
     * entity per frame across several hot loops. */
    JceEditorMeta *m = jce_scene_get_editor_meta(scene, e);
    return !(m && !m->enabled);
}

/* ── Texture cache (resolved paths) ───────────────────────────────── */

/* Async decode job. The render thread uploads `result` and frees the job. */
struct SrTexJob {
    const JcePakArchive *pak;
    char                 path[256];
    int                  sampler;   /* address mode | JCE_TEX_SRGB */
    JceTextureCpu       *result;   /* worker → main */
    bool                 prepare_observed; /* render-owner only */
};

static JceAsyncRunResult sr_tex_worker(JceAsyncContext *ctx, void *arg)
{
    struct SrTexJob *j = (struct SrTexJob *)arg;
    if (jce_async_context_cancel_requested(ctx))
        return JCE_ASYNC_RUN_CANCELLED;

    j->result = jce_texture_decode_cpu(j->pak, j->path, j->sampler);
    if (!j->result) {
        jce_async_context_fail(ctx, -1, "texture CPU decode failed");
        return JCE_ASYNC_RUN_FAILED;
    }
    if (jce_async_context_cancel_requested(ctx)) {
        jce_texture_cpu_free(j->result);
        j->result = NULL;
        return JCE_ASYNC_RUN_CANCELLED;
    }
    return JCE_ASYNC_RUN_SUCCESS;
}

static void sr_async_task_cancel_and_release(JceAsyncTask **task)
{
    if (!task || !*task) return;
    (void)jce_async_task_discard(*task);
    *task = NULL;
}

static void sr_tex_job_destroy(struct SrTexJob *job)
{
    if (!job) return;
    if (job->result) jce_texture_cpu_free(job->result);
    JCE_FREE(job);
}

/* RENDER thread, per-frame: upload any finished async texture decodes. */
static void sr_tex_poll(JceSceneRenderer *sr)
{
    if (!sr || sr->tex_inflight == 0) return;
    for (int i = 0; i < sr->tex_cache_count; i++) {
        if (!sr->tex_cache[i].pending) continue;
        struct SrTexJob *j = sr->tex_cache[i].job;
        JceAsyncTask *task = sr->tex_cache[i].task;
        if (!j || !task || !jce_async_task_is_terminal(task)) continue;

        JceTexture tex = { UINT16_MAX };
        if (jce_async_task_state(task) == JCE_ASYNC_STATE_SUCCEEDED &&
            j->result) {
            /* GPU object creation remains render-thread confined. */
            tex = jce_texture_upload_cpu(j->result);
            j->result = NULL;
        }
        /* Explicitly textured models enter the depth pass only after every
         * authored map is resident. A frozen light may already have skipped it. */
        if (jce_texture_valid(tex)) sr_local_shadow_resource_published(sr);
        sr->tex_cache[i].tex     = tex;
        sr->tex_cache[i].failed  = !jce_texture_valid(tex);
        sr->tex_cache[i].pending = false;
        sr->tex_cache[i].job     = NULL;
        sr->tex_cache[i].task    = NULL;
        jce_async_task_release(task);
        sr_tex_job_destroy(j);
        if (sr->tex_inflight > 0) sr->tex_inflight--;
    }
}

/* sr_resolve_texture / sr_resolve_texture2 are declared in jce_sr_internal.h
 * (cross-module core helpers). */

JceTexture sr_resolve_texture(JceSceneRenderer *sr, const char *path)
{
    return sr_resolve_texture2_cs(sr, path, NULL, false);
}

/* sRGB-ENCODED COLOUR.  Use this one only where the consuming shader treats
 * the sampled value as LINEAR -- s_albedo, s_emissive and the terrain layer
 * albedos are the whole set.  Everything else (sprites, particles, UI, masks,
 * cookies) still samples the encoded value and must keep the plain resolver;
 * that is why the plain one, not this one, is the default. */
JceTexture sr_resolve_texture_srgb(JceSceneRenderer *sr, const char *path)
{
    return sr_resolve_texture2_cs(sr, path, NULL, true);
}

JceTexture sr_resolve_texture2(JceSceneRenderer *sr,
                                       const char *material_path,
                                       const char *mesh_path)
{
    if (sr && sr->has_cbs && sr->cbs.load_texture)
        return sr_resolve_texture2_cs(sr, material_path, mesh_path, false);
    return sr_resolve_material_albedo(sr, material_path, false);
}

JceTexture sr_resolve_texture2_srgb(JceSceneRenderer *sr,
                                    const char *material_path,
                                    const char *mesh_path)
{
    if (sr && sr->has_cbs && sr->cbs.load_texture)
        return sr_resolve_texture2_cs(sr, material_path, mesh_path, true);
    return sr_resolve_material_albedo(sr, material_path, true);
}

JceTexture sr_resolve_texture2_cs(JceSceneRenderer *sr,
                                       const char *material_path,
                                       const char *mesh_path,
                                       bool srgb)
{
    JceTexture invalid = { UINT16_MAX };
    bool have_mat  = material_path && material_path[0] != '\0';
    bool have_mesh = mesh_path     && mesh_path[0]     != '\0';
    if (!sr || (!have_mat && !have_mesh)) return invalid;

    bool have_cb = sr->has_cbs && sr->cbs.load_texture;

    /* Editor mode: the callback (asset cache) already maintains its own
     * deduplicated cache AND can recreate texture handles on async reloads.
     * Caching the handle locally would pin a stale (destroyed) bgfx handle
     * and cause the texture to render BLACK after any invalidation. So we
     * always re-query through the callback in editor mode. */
    if (have_cb) {
        /* An embedder that predates the colour-space split has only the plain
         * callback.  Falling back to it is the honest choice -- the texture
         * arrives linear-sampled and the albedo reads over-bright, which is
         * loud -- but say so once, naming the fix, rather than let somebody
         * hunt a lighting bug. */
        if (srgb) {
            if (sr->cbs.load_texture_srgb)
                return sr->cbs.load_texture_srgb(have_mat ? material_path : NULL,
                                                 have_mesh ? mesh_path : NULL,
                                                 sr->cbs.userdata);
            static bool warned = false;
            if (!warned) {
                warned = true;
                LOG_WARN(LOG_TAG,
                         "callbacks provide load_texture but not "
                         "load_texture_srgb; albedo and emissive will sample "
                         "encoded and render over-bright");
            }
        }
        return sr->cbs.load_texture(have_mat ? material_path : NULL,
                                    have_mesh ? mesh_path : NULL,
                                    sr->cbs.userdata);
    }

    /* Runtime mode: PAK-only loader is stable; cache for performance.
     * Runtime never uses mesh_path fallback (PAK has no MTL parser). */
    const char *path = have_mat ? material_path : mesh_path;
    /* O(1) open-addressing lookup by path hash (mirrors sr_get_model). The
     * cache never deletes, so break-on-empty linear probing is correct and the
     * first empty slot on the chain is exactly the insert point on a miss. */
    /* The colour space is IN THE KEY: two entries for one path is the point,
     * not a leak -- see the field's comment.  Folded into the hash as well as
     * compared below, so the two variants do not collide on every probe. */
    uint32_t ph = jce_fnv1a32_str(path);
    if (srgb) ph = (ph * 16777619u) ^ 0x53524742u;   /* 'SRGB' */
    const uint32_t tmask = SR_TEX_HASH_SIZE - 1u;
    int free_probe_slot  = -1;
    for (uint32_t probe = 0; probe < SR_TEX_HASH_SIZE; probe++) {
        uint32_t slot = (ph + probe) & tmask;
        int32_t enc = sr->tex_hash[slot];
        if (enc == 0) { free_probe_slot = (int)slot; break; }  /* empty → miss */
        int idx = enc - 1;
        if (idx >= 0 && idx < sr->tex_cache_count &&
            sr->tex_cache[idx].path_hash == ph &&
            sr->tex_cache[idx].srgb == srgb &&
            strncmp(sr->tex_cache[idx].path, path,
                    sizeof(sr->tex_cache[idx].path)) == 0)
        {
            /* Pending: tex is still invalid → caller falls back to white
             * until sr_tex_poll() uploads the finished decode. */
            return sr->tex_cache[idx].failed ? invalid : sr->tex_cache[idx].tex;
        }
    }

    /* Cache miss.  Decode off the render thread (PAK decompress + image
     * decode), upload later in sr_tex_poll().  Bounded concurrency keeps
     * a scene full of first-seen textures from spawning a thread storm —
     * over the cap we leave the path uncached so it retries next frame. */
    if (!sr->pak ||
        sr->tex_cache_count >= SR_TEX_CACHE_MAX ||
        sr->tex_inflight >= SR_TEX_MAX_INFLIGHT ||
        free_probe_slot < 0)
        return invalid;

    struct SrTexJob *j = (struct SrTexJob *)JCE_MALLOC(sizeof(*j));
    if (!j) return invalid;
    memset(j, 0, sizeof(*j));
    j->pak     = sr->pak;
    /* WRAP: this cache serves scene MATERIAL textures (mesh albedo, terrain
     * layers).  Clamp was inherited from an era when everything here had UVs
     * inside [0,1]; terrain multiplies its UV by the layer tile scale, and a
     * clamped sampler turns every tile past the first into a stretched copy of
     * the edge texel.  Meshes whose UVs stay in range are unaffected -- they
     * never sample outside the image, where the two modes differ. */
    j->sampler = JCE_TEX_WRAP | (srgb ? JCE_TEX_SRGB : 0);
    snprintf(j->path, sizeof(j->path), "%s", path);

    JceAsyncTaskDesc desc;
    jce_async_task_desc_init(&desc);
    desc.work       = sr_tex_worker;
    desc.user_data  = j;
    desc.debug_name = "scene.texture.decode";
    desc.priority   = JCE_ASYNC_PRIORITY_HIGH;
    JceAsyncTask *task = jce_async_submit(jce_async_default_executor(), &desc);
    if (!task) {
        sr_tex_job_destroy(j);
        return invalid;
    }

    int idx = sr->tex_cache_count++;
    snprintf(sr->tex_cache[idx].path, sizeof(sr->tex_cache[idx].path),
             "%s", path);
    sr->tex_cache[idx].path_hash = ph;
    sr->tex_cache[idx].srgb    = srgb;
    if (free_probe_slot >= 0) sr->tex_hash[free_probe_slot] = idx + 1; /* index it */
    sr->tex_cache[idx].tex     = invalid;
    sr->tex_cache[idx].used    = true;
    sr->tex_cache[idx].failed  = false;
    sr->tex_cache[idx].pending = true;
    sr->tex_cache[idx].job     = j;
    sr->tex_cache[idx].task    = task;
    sr->tex_inflight++;
    return invalid;   /* white this frame; pops in when the decode lands */
}

static char sr_ascii_lower(char c)
{
    return (c >= 'A' && c <= 'Z') ? (char)(c - 'A' + 'a') : c;
}

static bool sr_ends_with_ci(const char *s, const char *suffix)
{
    if (!s || !suffix) return false;
    size_t slen = strlen(s);
    size_t tlen = strlen(suffix);
    if (tlen > slen) return false;
    s += slen - tlen;
    for (size_t i = 0; i < tlen; i++) {
        if (sr_ascii_lower(s[i]) != sr_ascii_lower(suffix[i]))
            return false;
    }
    return true;
}

bool sr_is_gltf_model_path(const char *path)
{
    return sr_ends_with_ci(path, ".gltf") || sr_ends_with_ci(path, ".glb");
}

struct SrGeneratedModelSource {
    struct SrGeneratedModelSource *next;
    uint32_t size;
    char path[sizeof(((SrModelCache *)0)->path)];
    unsigned char bytes[];
};

static bool sr_generated_model_namespace(const char *path)
{
    return strncmp(path, "generated/", sizeof("generated/") - 1u) == 0;
}

static bool sr_generated_model_path_valid(const char *path)
{
    if (!path || !sr_generated_model_namespace(path)) return false;
    const size_t length = strlen(path);
    if (length >= sizeof(((struct SrGeneratedModelSource *)0)->path) ||
        length <= sizeof("generated/.glb") - 1u ||
        !sr_ends_with_ci(path, ".glb"))
        return false;

    const char *segment = path + sizeof("generated/") - 1u;
    if (*segment == '.') return false;
    for (const char *p = segment; *p; ++p) {
        if (*p == '/') {
            if (p == segment || p[1] == '.') return false;
            segment = p + 1;
        } else if (!((*p >= 'a' && *p <= 'z') || (*p >= 'A' && *p <= 'Z') ||
                     (*p >= '0' && *p <= '9') || *p == '.' || *p == '_' || *p == '-')) {
            return false;
        }
    }
    return true;
}

static struct SrGeneratedModelSource **sr_generated_model_link(
    JceSceneRenderer *sr, const char *path)
{
    struct SrGeneratedModelSource **link = &sr->generated_models;
    while (*link && strcmp((*link)->path, path) != 0)
        link = &(*link)->next;
    return link;
}

/* Async glTF decode job. The render thread uploads the CPU intermediate. */
struct SrModelJob {
    const JcePakArchive *pak;
    const struct SrGeneratedModelSource *generated;
    char                 path[256];
    JceModelCpu         *cpu;      /* worker → main */
    bool                 prepare_observed; /* render-owner only */
};

static JceAsyncRunResult sr_model_worker(JceAsyncContext *ctx, void *arg)
{
    struct SrModelJob *j = (struct SrModelJob *)arg;
    if (jce_async_context_cancel_requested(ctx))
        return JCE_ASYNC_RUN_CANCELLED;

    j->cpu = j->generated
        ? jce_gltf_decode_static_glb_cpu(j->generated->bytes, j->generated->size, j->path)
        : jce_model_decode_gltf_cpu(j->pak, j->path);
    if (!j->cpu) {
        jce_async_context_fail(ctx, -1, "model CPU decode failed");
        return JCE_ASYNC_RUN_FAILED;
    }
    if (jce_async_context_cancel_requested(ctx)) {
        jce_model_gltf_cpu_free(j->cpu);
        j->cpu = NULL;
        return JCE_ASYNC_RUN_CANCELLED;
    }
    return JCE_ASYNC_RUN_SUCCESS;
}

static void sr_model_job_destroy(struct SrModelJob *job)
{
    if (!job) return;
    if (job->cpu) jce_model_gltf_cpu_free(job->cpu);
    JCE_FREE(job);
}

#include "jce_sr_model_loading_log.h"

/* RENDER thread: upload a bounded number of finished async model decodes per
 * bgfx frame.  CPU decode remains parallel, but a model can fan out into many
 * vertex/index/wireframe resources.  Submitting several completed models in
 * one frame creates a large burst of backend staging allocations; Intel D3D12
 * drivers can reject that burst even though the payload is small. */
static void sr_model_poll(JceSceneRenderer *sr)
{
    if (!sr) return;
    sr_model_loading_configure(sr);
    sr_model_loading_report(sr, false);
    if (sr->model_inflight == 0) return;

    uint32_t frame = jce_renderer_get_frame_index(sr->renderer);
    const bool candidate = sr->model_loading_stats.candidate;
    if (candidate) {
        if (!sr->model_upload_frame_valid || sr->model_upload_frame != frame) {
            memset(&sr->model_upload_budget, 0, sizeof(sr->model_upload_budget));
            sr->model_upload_frame = frame;
            sr->model_upload_frame_valid = true;
        }
        if (!sr_model_upload_budget_allows(&sr->model_upload_budget)) return;
    } else if (sr->model_upload_frame_valid && sr->model_upload_frame == frame)
        return;

    uint32_t uploaded = 0;
    for (uint32_t i = 0; i < sr->model_cache_capacity; i++) {
        SrModelCache *e = sr->model_cache[i];
        if (!e || !e->pending) continue;
        struct SrModelJob *j = e->job;
        JceAsyncTask *task = e->task;
        if (!j || !task || !jce_async_task_is_terminal(task)) continue;

        const uint64_t begin = candidate ? jce_time_ticks_ns() : 0;
        JceModel *model = NULL;
        JceSrModelFailure failure = SR_MODEL_FAILURE_DECODE;
        if (jce_async_task_state(task) == JCE_ASYNC_STATE_SUCCEEDED &&
            j->cpu) {
            failure = SR_MODEL_FAILURE_UPLOAD;
            sr_model_loading_add(&sr->model_loading_stats, &sr->model_loading_stats.upload_calls, 1);
            model = jce_model_upload_gltf_cpu(j->cpu);  /* consumes cpu */
            j->cpu = NULL;
        }
        e->model   = model;
        e->failed  = (model == NULL);
        e->failure_reason = model ? 0u : (uint32_t)failure;
        e->pending = false;
        e->job     = NULL;
        e->task    = NULL;
        e->vram_bytes = model ? jce_model_gpu_bytes(model) : 0;
        if (model) sr_model_bounds_note(sr, e->path, model);
        /* A pending slot was already touched the frame it was requested; keep
         * it alive long enough for the requesting entity to re-resolve it. */
        e->last_used_frame = sr->model_frame;
        jce_async_task_release(task);
        sr_model_job_destroy(j);
        if (sr->model_inflight > 0) sr->model_inflight--;
        if (!model)
            sr_model_cache_failure_hash(sr, e->path_hash, e->request_entity, failure);
        else
            LOG_DEBUG(LOG_TAG, "model cache loaded owner=%p entity=%u path_hash=%08x "
                "generation=%llu async=1", (void *)sr, (unsigned)e->request_entity,
                (unsigned)e->path_hash, (unsigned long long)sr->model_cache_generation);

        sr_model_loading_add(&sr->model_loading_stats, &sr->model_loading_stats.handoffs, 1);
        if (model) {
            sr_model_loading_add(&sr->model_loading_stats, &sr->model_loading_stats.upload_successes, 1);
            sr_model_loading_add(&sr->model_loading_stats, &sr->model_loading_stats.upload_bytes, e->vram_bytes);
        }
        if (candidate) {
            sr_model_upload_budget_charge(&sr->model_upload_budget, e->vram_bytes,
                begin, jce_time_ticks_ns());
            if (!sr_model_upload_budget_allows(&sr->model_upload_budget)) break;
            continue;
        }
        uploaded++;
        if (uploaded >= SR_MODEL_UPLOADS_PER_FRAME) {
            sr->model_upload_frame = frame;
            sr->model_upload_frame_valid = true;
            break;
        }
    }
}

static uint32_t sr_path_hash(const char *s)
{
    return jce_fnv1a32_str(s);   /* shared FNV-1a (jce_hash.h) */
}

SrModelCache *sr_get_model(JceSceneRenderer *sr, const char *path,
                           uint32_t entity_id)
{
    if (!sr || !path || path[0] == '\0') return NULL;
    sr_model_loading_configure(sr);

    /*
     * Consecutive entities are commonly grouped by model. Avoid hashing the
     * same path for every instance while still validating the hint: model
     * eviction can relocate open-addressing slots between frames.
     */
    if (sr->model_lookup_hint && sr->model_lookup_hint->used &&
        strcmp(sr->model_lookup_hint->path, path) == 0) {
        SrModelCache *hint = sr->model_lookup_hint;
        hint->last_used_frame = sr->model_frame;
        /* ASKED ONCE, and asked HERE rather than at load: a model arrives by
         * two different routes (the editor's asset-cache callback and the
         * runtime's async upload) and probing at the point of USE covers both
         * without either route having to remember. batch_probed is what keeps
         * it to once. */
        if (hint->model && !hint->batch_probed)
            sr_probe_batch_members(sr, hint, path);
        if (hint->failed)
            sr_model_cache_failure_hash(sr, hint->path_hash, entity_id,
                (JceSrModelFailure)(hint->failure_reason ? hint->failure_reason : SR_MODEL_FAILURE_LOAD));
        return hint->failed ? NULL : hint;
    }

    /* O(1) open-addressing lookup keyed by path hash.  This runs tens of
     * thousands of times per frame at full-load (color + 4 shadow cascades x
     * every entity) — a linear strcmp scan here was the full-load CPU wall.
     * Eviction repairs the chain with backward-shift deletion; explicit reset
     * clears the whole table. Break-on-empty remains valid without tombstones,
     * and the first empty slot is the insertion point. */
    uint32_t h = sr_path_hash(path);
    int free_slot = -1;
    for (uint32_t probe = 0; probe < sr->model_cache_capacity; probe++) {
        int i = (int)((h + probe) % sr->model_cache_capacity);
        SrModelCache *e = sr->model_cache[i];
        if (!e) { free_slot = i; break; }   /* empty -> candidate insertion */
        if (e->path_hash == h && strcmp(e->path, path) == 0) {
            /* Touch: this path is referenced THIS frame (per-frame refcount for
             * the VRAM-ceiling eviction).  Done for pending + failed too so a
             * slot is never reaped out from under an entity still asking for it
             * (a failed slot caches the negative; keeping it touched preserves
             * the existing "don't retry" semantics until a real scene switch). */
            e->last_used_frame = sr->model_frame;
            /* Pending: model is still NULL → callers skip until sr_model_poll
             * uploads it.  Failed: never retry. */
            sr->model_lookup_hint = e;
            if (e->model && !e->batch_probed)
                sr_probe_batch_members(sr, e, path);
            if (e->failed)
                sr_model_cache_failure_hash(sr, h, entity_id,
                    (JceSrModelFailure)(e->failure_reason ? e->failure_reason : SR_MODEL_FAILURE_LOAD));
            return e->failed ? NULL : e;
        }
    }
    struct SrGeneratedModelSource *generated = NULL;
    if (sr_generated_model_namespace(path)) {
        generated = *sr_generated_model_link(sr, path);
        if (!generated) return NULL;
    }

    /* Rehash on new-key admission only. Loaded entries remain heap-stable even
     * if this changes every bucket address; older draw code may retain the
     * SrModelCache* returned by a prior call until this pass ends. */
    const uint32_t previous_capacity = sr->model_cache_capacity;
    if (!sr_model_table_prepare_new_key(sr)) {
        const JceSrModelFailure reason =
            sr->model_cache_capacity >= SR_MODEL_CACHE_MAX &&
            sr->model_cache_used >= SR_MODEL_CACHE_MAX
            ? SR_MODEL_FAILURE_ENTRY_BUDGET : SR_MODEL_FAILURE_ENTRY_ALLOCATION;
        sr_model_cache_failure_hash(sr, h, entity_id, reason);
        return NULL;
    }
    if (sr->model_cache_capacity != previous_capacity) {
        LOG_INFO(LOG_TAG, "model cache table grew %u -> %u buckets (used=%u, max=%u)",
            (unsigned)previous_capacity, (unsigned)sr->model_cache_capacity,
            (unsigned)sr->model_cache_used, (unsigned)SR_MODEL_CACHE_MAX);
    }
    /* Table may have doubled since the first lookup: recompute insertion slot
     * against the new hash mask rather than reuse an old bucket index. */
    free_slot = -1;
    for (uint32_t probe = 0; probe < sr->model_cache_capacity; ++probe) {
        const uint32_t i = (h + probe) % sr->model_cache_capacity;
        if (!sr->model_cache[i]) { free_slot = (int)i; break; }
    }
    if (free_slot < 0) {
        sr_model_cache_failure_hash(sr, h, entity_id, SR_MODEL_FAILURE_ENTRY_BUDGET);
        return NULL;
    }

    if (strlen(path) >= sizeof(((SrModelCache *)0)->path)) {
        sr_model_cache_failure_hash(sr, h, entity_id, SR_MODEL_FAILURE_PATH_LENGTH);
        return NULL;
    }

    /* Callback mode admits stored assets. Generated GLBs always use the
     * bounded decode/upload path below. */
    if (!generated && sr->has_cbs && sr->cbs.load_model) {
        SrModelCache *e = (SrModelCache *)JCE_CALLOC(1, sizeof(*e));
        if (!e) {
            sr_model_cache_failure_hash(sr, h, entity_id, SR_MODEL_FAILURE_ENTRY_ALLOCATION);
            return NULL;
        }
        JceModel *model = sr->cbs.load_model(path, sr->cbs.userdata);
        sr->model_cache[free_slot] = e;
        ++sr->model_cache_used;
        snprintf(e->path, sizeof(e->path), "%s", path);
        e->path_hash = h;
        e->model  = model;
        e->used   = true;
        e->failed = (model == NULL);
        e->failure_reason = model ? 0u : SR_MODEL_FAILURE_LOAD;
        e->request_entity = entity_id;
        e->last_used_frame = sr->model_frame;
        sr->model_lookup_hint = e;
        /* Ownership transfers here and reset/teardown frees the model. The
         * current VRAM budget path tracks only built-in async uploads, so
         * callback-mode charges remain zero and automatic eviction is off. */
        e->vram_bytes = 0;
        if (model) sr_model_bounds_note(sr, e->path, model);
        else
            sr_model_cache_failure_hash(sr, h, entity_id, SR_MODEL_FAILURE_LOAD);
        return model ? e : NULL;
    }

    /* Runtime mode: decode off the render thread (parse + vertex extraction +
     * image decode), upload later in sr_model_poll().  Bounded concurrency;
     * over the cap we leave the path uncached so it retries next frame. */
    if (!generated && !sr->pak) {
        sr_model_cache_failure_hash(sr, h, entity_id, SR_MODEL_FAILURE_NO_ARCHIVE);
        return NULL;
    }
    sr_model_loading_add(&sr->model_loading_stats, &sr->model_loading_stats.attempts, 1);
    if (sr->model_inflight >= SR_MODEL_MAX_INFLIGHT) {
        sr_model_loading_add(&sr->model_loading_stats, &sr->model_loading_stats.deferred, 1);
        return NULL;
    }
    LOG_DEBUG(LOG_TAG, "model cache request owner=%p entity=%u path_hash=%08x "
        "generation=%llu async=1", (void *)sr, (unsigned)entity_id,
        (unsigned)h, (unsigned long long)sr->model_cache_generation);

    SrModelCache *fresh_entry = (SrModelCache *)JCE_CALLOC(1, sizeof(SrModelCache));
    if (!fresh_entry) {
        sr_model_cache_failure_hash(sr, h, entity_id, SR_MODEL_FAILURE_ENTRY_ALLOCATION);
        return NULL;
    }
    struct SrModelJob *j = (struct SrModelJob *)JCE_MALLOC(sizeof(*j));
    if (!j) {
        JCE_FREE(fresh_entry);
        sr_model_cache_failure_hash(sr, h, entity_id, SR_MODEL_FAILURE_JOB_ALLOCATION);
        return NULL;
    }
    memset(j, 0, sizeof(*j));
    j->pak = sr->pak;
    j->generated = generated;
    snprintf(j->path, sizeof(j->path), "%s", path);

    JceAsyncTaskDesc desc;
    jce_async_task_desc_init(&desc);
    desc.work       = sr_model_worker;
    desc.user_data  = j;
    desc.debug_name = "scene.model.decode";
    desc.priority   = JCE_ASYNC_PRIORITY_NORMAL;
    JceAsyncTask *task = jce_async_submit(jce_async_default_executor(), &desc);
    if (!task) {
        sr_model_job_destroy(j);
        JCE_FREE(fresh_entry);
        sr_model_cache_failure_hash(sr, h, entity_id, SR_MODEL_FAILURE_TASK_ADMISSION);
        return NULL;
    }

    SrModelCache *e = fresh_entry;
    sr->model_cache[free_slot] = e;
    ++sr->model_cache_used;
    snprintf(e->path, sizeof(e->path), "%s", path);
    e->path_hash = h;
    e->request_entity = entity_id;
    e->failure_reason = 0u;
    e->model   = NULL;
    e->used    = true;
    e->failed  = false;
    e->pending = true;
    e->job     = j;
    e->task    = task;
    e->vram_bytes      = 0;
    e->last_used_frame = sr->model_frame;   /* requested this frame */
    sr->model_lookup_hint = e;
    sr->model_inflight++;
    sr_model_loading_add(&sr->model_loading_stats, &sr->model_loading_stats.admitted, 1);
    return NULL;   /* pending; entity skipped until the decode lands */
}



/* ── Mesh resolution ──────────────────────────────────────────────── */

JceMesh *sr_resolve_mesh(JceSceneRenderer *sr, const JceMeshRenderer *mr)
{
    if (!mr) return NULL;
    JceMesh *mesh = NULL;
    if (mr->mesh_path[0] != '\0') {
        if (sr_is_gltf_model_path(mr->mesh_path))
            return NULL;
        if (sr->has_cbs && sr->cbs.load_mesh)
            mesh = sr->cbs.load_mesh(mr->mesh_path, sr->cbs.userdata);
        else
            mesh = jce_mesh_load(sr->pak, mr->mesh_path);
    }
    if (mesh) return mesh;

    switch (mr->mesh_shape) {
    default:
    case 0: return sr->cube_mesh;
    case 1: return sr->sphere_mesh;
    case 2: return sr->plane_mesh;
    case 3: return sr->capsule_mesh;
    case 4: return sr->cylinder_mesh;
    }
}

/* cull_idx: when >= 0 and sr->ecull[cull_idx].world_valid, reuse the world
 * matrix cached during the per-frame ecull build (#8) instead of re-walking the
 * parent chain.  Pass -1 from sites with no per-frame entity index (identical
 * result, just no cache). */
bool sr_build_entity_model(JceSceneRenderer *sr, JceScene *scene,
                                  JceEntity e, int cull_idx, jce_mat4 *out_model,
                                  JceMesh **out_mesh, JceMeshRenderer **out_mr)
{
    if (out_mr) *out_mr = NULL;
    if (!scene || e == JCE_ENTITY_INVALID) return false;

    /* Compose the full world matrix up the parent chain (roots → local), or
     * reuse the per-frame cached one (#8 — byte-identical, same source).
     * world_valid is defined as "entity has a transform" (jce_sr_internal.h),
     * so the cached path skips the has_transform probe entirely. */
    if (cull_idx >= 0 && sr->ecull && sr->ecull[cull_idx].world_valid) {
        *out_model = sr->ecull_world[cull_idx];
    } else {
        if (!jce_scene_has_transform(scene, e)) return false;
        *out_model = jce_scene_get_world_matrix(scene, e);
    }

    if (out_mesh) {
        *out_mesh = NULL;
        /* Single get (NULL when absent) instead of has+get. */
        JceMeshRenderer *mr = jce_scene_get_mesh_renderer(scene, e);
        if (mr && mr->visible &&
            jce_scene_component_enabled(scene, e, JCE_COMP_FLAG_MESH_RENDERER)) {
            *out_mesh = sr_resolve_mesh(sr, mr);
            if (out_mr) *out_mr = mr;
        }
        /* Terrain entities are NOT merged into a single mesh any more — they
         * are drawn chunk-by-chunk (sr_draw_terrain_chunks) with per-chunk
         * frustum culling + distance LOD.  Here we only ensure the cache slot
         * is loaded; *out_mesh stays NULL so the caller routes to the terrain
         * branch instead of the generic mesh path. */
        if (!*out_mesh && jce_scene_has_terrain(scene, e)) {
            JceTerrainComponent *tc = jce_scene_get_terrain(scene, e);
            if (tc && tc->visible && tc->terrain_path[0])
                (void)sr_terrain_find_or_load_slot(sr, scene, tc->terrain_path);
        }
    }
    return true;
}

/* ── Terrain per-chunk draw (P1-terrain-lod) ──────────────────────────
 *
 * Replaces the old "merge every chunk into one ~16M-vert mesh" draw.  For each
 * terrain entity we walk its chunk grid and, per chunk:
 *   1. transform the chunk's local AABB by the entity world matrix,
 *   2. frustum-cull it against the camera (skip if fully outside),
 *   3. pick a LOD from the camera→chunk-centre distance,
 *   4. build/cache the chunk mesh (with skirts) at that LOD,
 *   5. re-bind transform + terrain textures/params and submit one draw.
 * Step 5 is repeated per chunk because jce_mesh_submit_terrain discards all
 * bound state (BGFX_DISCARD_ALL) after each submit. */

/* AABB-vs-frustum: returns true if the box is at least partially inside. */
bool sr_aabb_in_frustum(const jce_vec4 planes[6],
                        jce_vec3 mn, jce_vec3 mx)
{
    return jce_aabb_in_frustum(planes, mn, mx);   /* shared jce_frustum.h */
}

bool sr_aabb_in_frustum_fast(const jce_vec4 planes[6], const float absn[6][3],
                             jce_vec3 mn, jce_vec3 mx)
{
    return jce_aabb_in_frustum_fast(planes, absn, mn, mx);
}

/* World-space AABB of a local box transformed by `m`. */
void sr_transform_aabb(const jce_mat4 *m, jce_vec3 lmn, jce_vec3 lmx,
                       jce_vec3 *out_mn, jce_vec3 *out_mx)
{
    jce_transform_aabb(m, lmn, lmx, out_mn, out_mx);   /* shared jce_frustum.h */
}


/* ── Light direction helpers ──────────────────────────────────────── */

static jce_vec3 sr_light_shine_direction(const jce_vec3 *comp_dir)
{
    jce_vec3 fallback = jce_v3(0.0f, -1.0f, 0.0f);
    if (!comp_dir) return fallback;
    float len2 = comp_dir->x * comp_dir->x +
                 comp_dir->y * comp_dir->y +
                 comp_dir->z * comp_dir->z;
    if (len2 < 1e-8f) return fallback;
    return jce_v3_scale(*comp_dir, 1.0f / sqrtf(len2));
}

jce_vec3 sr_light_world_shine_direction(const jce_vec3 *comp_dir,
                                               const JceTransform *xf)
{
    jce_vec3 dir = sr_light_shine_direction(comp_dir);
    if (xf) {
        jce_quat q = jce_q_normalize(xf->rotation);
        dir = jce_q_rotate(q, dir);
    }
    return sr_light_shine_direction(&dir);
}

typedef struct SrPrimaryDirCtx {
    JceScene *scene;
    bool      shadow_only;
    uint32_t  dir_seen;
    bool      found;
    float     best_intensity;
    jce_vec3 *out_to_light;
    jce_vec3 *out_color;
    float    *out_intensity;
} SrPrimaryDirCtx;

static void sr_primary_dir_cb(JceScene *scene, JceEntity e, void *user)
{
    SrPrimaryDirCtx *c = (SrPrimaryDirCtx *)user;
    if (!entity_enabled(scene, e)) return;
    if (!jce_scene_component_enabled(scene, e, JCE_COMP_FLAG_DIR_LIGHT)) return;
    JceDirectionalLight *dl = jce_scene_get_dir_light(scene, e);
    if (!dl) return;
    if (c->shadow_only && !dl->casts_shadow) return;

    /* Pick the BRIGHTEST directional light as the primary — deterministic and
     * independent of flecs table order.  The toon foliage/grass ramp and the
     * CSM sun key off this single light, so a dim fill/rim light must never win
     * over the key light just because it iterated first.  (The old "first in
     * table order, capped at MAX_DIR_LIGHTS" pick silently flipped the primary
     * to a fill light once extra entities reshuffled the table → foliage went
     * black.) */
    if (!isfinite(dl->intensity) || dl->intensity <= 0.0f) return;
    float inten = dl->intensity;
    if (c->found && inten <= c->best_intensity) return;
    c->best_intensity = inten;

    JceTransform *xf = jce_scene_get_transform(scene, e);
    jce_vec3 shine = sr_light_world_shine_direction(&dl->direction, xf);
    if (c->out_to_light) *c->out_to_light = jce_v3_scale(shine, -1.0f);
    if (c->out_color) *c->out_color = dl->color;
    if (c->out_intensity) *c->out_intensity = inten;
    c->found = true;
}

bool sr_resolve_primary_dir_light(JceSceneRenderer *sr,
                                         JceScene *scene,
                                         EntityList *list,
                                         bool shadow_only,
                                         jce_vec3 *out_to_light,
                                         jce_vec3 *out_color,
                                         float *out_intensity)
{
    if (sr && sr->tod_active) {
        /* Time-of-day is an authored scene driver, not a fallback preview:
         * when enabled, its sun is the primary directional light for both
         * PBR and CSM shadows. */
        if (out_to_light) *out_to_light = sr_tod_key_direction(&sr->tod_state);
        if (out_color) *out_color = sr->tod_state.sun_color;
        if (out_intensity) *out_intensity = 1.0f;
        return true;
    }

    /* Component-filtered walk (flecs each, O(#dir-lights)) instead of probing
     * the full collected entity list — the old O(N) scan cost ~10ms/frame at
     * 150k entities for a component 0-2 entities hold, and this resolver runs
     * once per pass (color head, prepass, shadow).  Iteration order is flecs
     * table order rather than EntityList order; the "primary" pick can only
     * differ in multi-dir-light scenes (same as the pre-existing unspecified
     * ordering between tables).  JCE_SR_LEGACY_SCAN=1 restores the old full
     * list scan for same-build A/B parity checks. */
    static int s_legacy_scan = -1;
    if (s_legacy_scan < 0) {
        const char *lv = getenv("JCE_SR_LEGACY_SCAN");
        s_legacy_scan = (lv && lv[0] && lv[0] != '0') ? 1 : 0;
    }
    if (s_legacy_scan) {
        uint32_t dir_seen = 0;
        if (scene && list) {
            for (int i = 0; i < list->count; i++) {
                JceEntity e = list->entities[i];
                if (!entity_enabled(scene, e)) continue;
                if (!jce_scene_has_dir_light(scene, e)) continue;
                if (!jce_scene_component_enabled(scene, e, JCE_COMP_FLAG_DIR_LIGHT)) continue;
                JceDirectionalLight *dl = jce_scene_get_dir_light(scene, e);
                if (!dl || !isfinite(dl->intensity) || dl->intensity <= 0.0f) continue;
                if (dir_seen++ >= JCE_MAX_DIR_LIGHTS) continue;
                if (shadow_only && !dl->casts_shadow) continue;
                JceTransform *xf = jce_scene_get_transform(scene, e);
                jce_vec3 shine = sr_light_world_shine_direction(&dl->direction, xf);
                if (out_to_light) *out_to_light = jce_v3_scale(shine, -1.0f);
                if (out_color) *out_color = dl->color;
                if (out_intensity) *out_intensity = dl->intensity;
                return true;
            }
        }
        return false;
    }

    if (scene && list && jce_scene_count_dir_lights(scene) > 0) {
        SrPrimaryDirCtx c;
        c.scene = scene; c.shadow_only = shadow_only;
        c.dir_seen = 0; c.found = false; c.best_intensity = 0.0f;
        c.out_to_light = out_to_light; c.out_color = out_color;
        c.out_intensity = out_intensity;
        jce_scene_each_dir_light(scene, sr_primary_dir_cb, &c);
        if (c.found) return true;
    }

    return false;
}



/* ── Public API ───────────────────────────────────────────────────── */

/* Resets the per-frame registry. Call at the top of each sr_render. The hash
 * index is invalidated in O(1) by bumping the generation stamp (entries whose
 * mat_hash_stamp != mat_hash_gen read as empty) — no per-frame memset. */
void sr_reset_material_cache(JceSceneRenderer *sr)
{
    sr->mat_count = 0;
    sr->bind_memo_key = 0;
    sr->bind_memo_idx = 0;
    sr->mat_hash_gen++;
    if (sr->mat_hash_gen == 0) {
        /* Wrapped (4 billion frames): clear stamps so stale gen-0 entries can't
         * masquerade as live. */
        memset(sr->mat_hash_stamp, 0, sizeof(sr->mat_hash_stamp));
        sr->mat_hash_gen = 1;
    }
}

/* O(1) hash lookup: returns the mat_cache index for `key` this frame, or -1.
 * Open addressing, linear probe; a slot is live only if stamped this frame. */
static int32_t sr_mat_hash_find(const JceSceneRenderer *sr, uint32_t key)
{
    uint32_t mask = SR_MAT_HASH_SIZE - 1u;
    uint32_t h = key & mask;
    for (uint32_t probe = 0; probe < SR_MAT_HASH_SIZE; probe++) {
        uint32_t slot = (h + probe) & mask;
        if (sr->mat_hash_stamp[slot] != sr->mat_hash_gen) return -1; /* empty */
        int32_t idx = sr->mat_hash_idx[slot];
        if (idx >= 0 && (uint32_t)idx < sr->mat_count &&
            sr->mat_cache[idx].key == key)
            return idx;
    }
    return -1;
}

/* Insert (key -> idx) into the hash index for this frame. */
static void sr_mat_hash_insert(JceSceneRenderer *sr, uint32_t key, int32_t idx)
{
    uint32_t mask = SR_MAT_HASH_SIZE - 1u;
    uint32_t h = key & mask;
    for (uint32_t probe = 0; probe < SR_MAT_HASH_SIZE; probe++) {
        uint32_t slot = (h + probe) & mask;
        if (sr->mat_hash_stamp[slot] != sr->mat_hash_gen) {
            sr->mat_hash_stamp[slot] = sr->mat_hash_gen;
            sr->mat_hash_idx[slot]   = idx;
            return;
        }
    }
    /* Table full (cannot happen: SIZE > 4x cap) — drop silently; the linear
     * fallback in the callers still finds it. */
}

/* Look up an existing entry by key, or append a new one. Returns the
 * resolved key (== input on success). On overflow returns 0 and emits
 * a one-shot warning per renderer; caller treats key=0 as "skip queue,
 * submit directly" (Phase 3 fallback). */
/* THE KEYWORD BITS OF A REGISTERED MATERIAL, by its key.
 *
 * The instanced primitive batch knows a material KEY, not a material -- it is
 * keyed by one by construction -- and the keyword axis needs the material.
 * The registry already holds it, so this reads it back rather than having the
 * batch carry a second copy that could disagree with the one the bind uses.
 * 0 for an unknown key, which is what a draw with no registered material got
 * before any of this existed. */
uint32_t sr_material_shader_keys(const JceSceneRenderer *sr, uint32_t key)
{
    if (!sr) return 0u;
    const int32_t idx = sr_mat_hash_find(sr, key);
    if (idx < 0) return 0u;
    return jce_pbr_material_shader_keys(&sr->mat_cache[idx].pbr);
}

uint32_t sr_register_material(JceSceneRenderer *sr,
                                     uint32_t key,
                                     const JcePbrMaterial *pbr,
                                     bool is_terrain,
                                     int terrain_slot,
                                     float terrain_tile_scale,
                                     bool terrain_splat_enabled,
                                     const bgfx_texture_handle_t *terrain_layer_tex,
                                     uint32_t receiver_layer)
{
    if (sr_mat_hash_find(sr, key) >= 0) return key;  /* O(1) dedup */
    if (sr->mat_count >= SR_MAT_CACHE_MAX) {
        static bool warned = false;
        if (!warned) {
            LOG_WARN(LOG_TAG, "material cache overflow (>%d unique materials/frame); "
                              "instancing disabled for excess", SR_MAT_CACHE_MAX);
            warned = true;
        }
        return 0u;
    }
    int32_t new_idx = (int32_t)sr->mat_count;
    SrMaterialEntry *e = &sr->mat_cache[sr->mat_count++];
    e->key                   = key;
    e->pbr                   = *pbr;
    e->is_terrain            = is_terrain;
    e->terrain_slot          = terrain_slot;
    e->terrain_tile_scale    = terrain_tile_scale;
    e->terrain_splat_enabled = terrain_splat_enabled;
    e->receiver_layer        = receiver_layer & 31u;
    if (terrain_layer_tex) {
        for (int li = 0; li < 4; li++) e->terrain_layer_tex[li] = terrain_layer_tex[li];
    } else {
        for (int li = 0; li < 4; li++) e->terrain_layer_tex[li] = sr->white_tex;
    }
    sr_mat_hash_insert(sr, key, new_idx);
    return key;
}

/* Upload the per-frame aerial-fog uniforms. ALWAYS-SET (even when inactive,
 * params.x == 0) because bgfx zero-clears uniforms between draws, so a draw
 * that never set them would read stale/garbage; and it MUST be called from
 * BOTH bind paths (sr_bind_material_cb queue path + sr_inline_bind_pbr_global
 * non-queue path) or only the first sorted draw would receive fog (the known
 * light-replay gotcha). Mirrors the u_iblParams always-set discipline. */
/* What the weather is doing to surfaces, this frame.
 *
 * ALWAYS-SET, for the reason the fog uniforms directly below are: bgfx records
 * only the uniform updates issued since the last state-discarding submit, so a
 * draw that never set this would replay whatever the previously sorted draw
 * left behind -- and the historic symptom of exactly that was a scene where
 * only the first submitted entity sampled real lights.
 *
 * Zero wetness leaves every shader's inputs untouched bit for bit, so a dry
 * scene is byte-identical to one built before any of this existed. */
static void sr_apply_weather_surface_uniforms(JceSceneRenderer *sr)
{
    if (!BGFX_HANDLE_IS_VALID(sr->u_weather_surface)) return;
    const float w[4] = {
        sr->env ? sr->env->global_wetness : 0.0f,
        sr->env ? sr->env->snow_amount    : 0.0f,
        0.0f, 0.0f
    };
    jce_enc_set_uniform(sr->u_weather_surface, w, 1);
}

void sr_apply_fog_uniforms(JceSceneRenderer *sr)
{
    if (BGFX_HANDLE_IS_VALID(sr->u_fog_params))
        jce_enc_set_uniform(sr->u_fog_params,    sr->fog_frame.params,    1);
    /* fog_apply.sh gates on u_fogParams.x < 0.5 (mode NONE) => fog skipped
     * bit-exact, so u_fogColor / u_fogColorSun are never read when fog is off.
     * Skip those two uploads in the (common) no-fog case; the params vec4 (the
     * gate) still uploads. Byte-identical. */
    if (sr->fog_frame.params[0] >= 0.5f) {
        if (BGFX_HANDLE_IS_VALID(sr->u_fog_color))
            jce_enc_set_uniform(sr->u_fog_color,     sr->fog_frame.color,     1);
        if (BGFX_HANDLE_IS_VALID(sr->u_fog_color_sun))
            jce_enc_set_uniform(sr->u_fog_color_sun, sr->fog_frame.color_sun, 1);
        /* Inside the same gate as the other two: fog_apply.sh reads this only
         * on the path where mode != NONE. Uploading it unconditionally would
         * be harmless but would break the byte-identity claim the gate above
         * is written to preserve. */
        if (BGFX_HANDLE_IS_VALID(sr->u_fog_height))
            jce_enc_set_uniform(sr->u_fog_height,    sr->fog_frame.height,    1);
    }
}

/* Render-queue binder callback. Invoked once per SUBMIT during
 * jce_rq_flush (bind-per-submit — see the rationale in jce_rq_flush).
 * Re-binds all textures / uniforms that jce_mesh_submit_pbr USED to bind
 * inline before it was decomposed. Frame-level state (shadow VP, IBL
 * handles) lives on `sr` directly. */
/* Bind the baked cloud-shadow map.
 *
 * NOT called from sr_bind_frame_shadow_state, however much it belongs there:
 * fs_pbr_body.sh occupies all sixteen sampler stages and uses 3 for s_aoMap,
 * so binding this for everyone overwrites every mesh's ambient-occlusion map
 * with a top-down transmittance read by mesh UV. Every path whose shader
 * declares s_cloudShadow at stage 3 must call this ITSELF, after any material
 * bind (jce_pbr_material also binds stage 3).
 *
 * The five that must: sr_draw_terrain_chunks, sr_draw_foliage (x2),
 * sr_draw_grass, sr_draw_water, sr_draw_foliage_cluster. This comment
 * previously claimed the shared bind did it, and the foliage cluster path
 * shipped without a bind on the strength of that claim.
 *
 * ONE function because there are two terrain bind paths and only one of them
 * had this. The queue path (sr_bind_material_overrides) bound it; the inline
 * path (sr_inline_bind_pbr_global_overrides) did not -- and the inline path is
 * the one sr_draw_terrain_chunks uses, which is to say the one that actually
 * draws the ground. The shader takes an early-out on a zero extent and returns
 * full sun, so the whole feature was off with no error anywhere: the map was
 * baked every frame, uploaded every frame, and never bound.
 *
 * Measured before the fix, cloud coverage 0.82 against 0.0: the sky moved
 * 2.5174 grey levels and the ground 0.0020, against a capture noise floor of
 * 0.0008. Clouds were drawn and cast nothing.
 *
 * White texture plus a zero extent is the deliberate "no bake" state -- the
 * shader's early-out -- rather than an unbound sampler. */
void sr_bind_cloud_shadow(JceSceneRenderer *sr)
{
    float tcloud[4] = { 0.0f, 0.0f, 0.0f, 0.0f };
    bgfx_texture_handle_t cloud_h = sr->white_tex;
    if (sr->cloud_shadow_view_valid && BGFX_HANDLE_IS_VALID(sr->cloud_shadow_tex)) {
        cloud_h    = sr->cloud_shadow_tex;
        tcloud[0]  = sr->cloud_shadow_extent;
        tcloud[1]  = sr->cloud_shadow_center[0];
        tcloud[2]  = sr->cloud_shadow_center[1];
        tcloud[3]  = 1.0f;
    }
    jce_enc_set_texture(3, sr->s_cloud_shadow, cloud_h, UINT32_MAX);
    jce_enc_set_uniform(sr->u_cloud_shadow, tcloud, 1);
}

void sr_bind_material_overrides(uint32_t material_key, void *user,
                                JceTexture albedo_override,
                                JceTexture emissive_override)
{
    JceSceneRenderer *sr = (JceSceneRenderer *)user;
    if (!sr || material_key == 0u) return;

    /* Thread-local memo (per-worker; a stale value is revalidated below) so
     * parallel submit (JCE_PARALLEL_SUBMIT) doesn't race a shared hint. */
#if defined(_MSC_VER)
    static __declspec(thread) uint32_t tl_memo_key = 0, tl_memo_idx = 0;
#else
    static __thread uint32_t tl_memo_key = 0, tl_memo_idx = 0;
#endif
    SrMaterialEntry *e = NULL;
    if (tl_memo_key == material_key &&
        tl_memo_idx < sr->mat_count &&
        sr->mat_cache[tl_memo_idx].key == material_key) {
        e = &sr->mat_cache[tl_memo_idx];
    } else {
        int32_t idx = sr_mat_hash_find(sr, material_key);  /* O(1) */
        if (idx >= 0) {
            e = &sr->mat_cache[idx];
            tl_memo_key = material_key;
            tl_memo_idx = (uint32_t)idx;
        }
    }
    if (!e) return;

    bgfx_texture_handle_t splat_h = (bgfx_texture_handle_t)BGFX_INVALID_HANDLE;
    bgfx_texture_handle_t l0 = (bgfx_texture_handle_t)BGFX_INVALID_HANDLE;
    bgfx_texture_handle_t l1 = (bgfx_texture_handle_t)BGFX_INVALID_HANDLE;
    bgfx_texture_handle_t l2 = (bgfx_texture_handle_t)BGFX_INVALID_HANDLE;
    bgfx_texture_handle_t l3 = (bgfx_texture_handle_t)BGFX_INVALID_HANDLE;
    if (e->is_terrain && e->terrain_slot >= 0 && e->terrain_slot < 16) {
        int ts = e->terrain_slot;
        splat_h = sr->terrain_cache[ts].splat_tex;
        if (!BGFX_HANDLE_IS_VALID(splat_h)) splat_h = sr->white_tex;
        l0 = e->terrain_layer_tex[0];
        l1 = e->terrain_layer_tex[1];
        l2 = e->terrain_layer_tex[2];
        l3 = e->terrain_layer_tex[3];
        if (!BGFX_HANDLE_IS_VALID(l0)) l0 = sr->white_tex;
        if (!BGFX_HANDLE_IS_VALID(l1)) l1 = sr->white_tex;
        if (!BGFX_HANDLE_IS_VALID(l2)) l2 = sr->white_tex;
        if (!BGFX_HANDLE_IS_VALID(l3)) l3 = sr->white_tex;
        if (!jce_texture_valid(albedo_override))
            albedo_override = (JceTexture){ l0.idx };
        if (!jce_texture_valid(emissive_override))
            emissive_override = (JceTexture){ l3.idx };
    }

    /* Bind draw-specific sampler replacements in the material operation so
     * bgfx records each uniform exactly once for this submit. */
    jce_pbr_material_bind_texture_overrides(
        &e->pbr, sr->renderer, sr->frame_view_id,
        albedo_override, emissive_override);

    /* Lighting uniforms (u_dirLights / u_pointLights / u_spotLights /
     * u_lightCounts / u_ambientColor / u_cameraPos). Each bgfx draw item
     * records only the uniform updates issued since the last
     * state-discarding submit and replays them in view-SORTED draw order,
     * so every submit must carry the full light state in its own update
     * range — otherwise a draw inherits whatever the previously sorted
     * draw set (the historic symptom: only the first submitted entity
     * sampled real lights and everything after rendered unlit). The env
     * packs once per frame; this call mostly replays cached bytes. */
    if (sr->light_env)
        jce_light_env_apply_for_layer(sr->light_env, sr->renderer,
                                      e->receiver_layer);

    sr_bind_frame_shadow_state(sr);

    /* IBL. */
    float ibl_params[4];
    sr_pack_colour_output(jce_texture_colour_space(),
        sr->postfx_tonemap_active, ibl_params);
    bool ibl_bound = false;
    /* NOT gated on skybox_active any more: ibl_data is now also produced
     * from the analytic sky, which has no skybox component behind it. The
     * pointer being non-NULL is the real precondition and always was. */
    if (sr->ibl_data && sr->ibl_enabled) {
        JceTexture irr = jce_ibl_get_irradiance(sr->ibl_data);
        JceTexture pf  = jce_ibl_get_prefilter(sr->ibl_data);
        bgfx_texture_handle_t hi = { irr.idx };
        bgfx_texture_handle_t hp = { pf.idx };
        if (BGFX_HANDLE_IS_VALID(hi) && BGFX_HANDLE_IS_VALID(hp)
            && BGFX_HANDLE_IS_VALID(sr->brdf_lut)) {
            jce_enc_set_texture(6, sr->u_ibl_irradiance, hi, UINT32_MAX);
            jce_enc_set_texture(7, sr->u_ibl_prefilter,  hp, UINT32_MAX);
            jce_enc_set_texture(8, sr->u_ibl_brdf_lut, sr->brdf_lut, UINT32_MAX);
            ibl_params[0] = 1.0f;
            /* y = max prefilter mip LEVEL = (mip count - 1); shader scales
             * perceptual roughness [0,1] by this. Use the ACTUAL count, not
             * a hardcoded 5.0 (the prefilter caps mips at 8 / by face size). */
            uint32_t mips = jce_ibl_get_prefilter_mips(sr->ibl_data);
            if (mips > 1) ibl_params[1] = (float)(mips - 1);
            ibl_bound = true;
        }
    }
    if (!ibl_bound && BGFX_HANDLE_IS_VALID(sr->dummy_cube)) {
        /* IBL inactive: park the CUBE samplers on a real 1x1 black cubemap.
         * Left unbound they dangle at texture unit 0 alongside s_albedo (2D)
         * and WebGL2 rejects the whole draw ("Two textures of different types
         * use the same sampler location") — the web black-model bug.  Black
         * contributes nothing; the shader also gates on ibl_params.x = 0. */
        jce_enc_set_texture(6, sr->u_ibl_irradiance, sr->dummy_cube, UINT32_MAX);
        jce_enc_set_texture(7, sr->u_ibl_prefilter,  sr->dummy_cube, UINT32_MAX);
        if (BGFX_HANDLE_IS_VALID(sr->brdf_lut))
            jce_enc_set_texture(8, sr->u_ibl_brdf_lut, sr->brdf_lut, UINT32_MAX);
        else
            jce_enc_set_texture(8, sr->u_ibl_brdf_lut, sr->white_tex, UINT32_MAX);
    }
    /* Baked GI override: reflection-probe cubemap (stages 6/7) + SH9 ambient.
     * Must run after the sky-IBL bind so a local probe wins, and before
     * u_iblParams upload since it can force IBL on. */
    sr_bind_baked_gi(sr, ibl_params);
    jce_enc_set_uniform(sr->u_ibl_params, ibl_params, 1);
    /* Aerial-perspective fog (always-set; see sr_apply_fog_uniforms). */
    sr_apply_fog_uniforms(sr);
    sr_apply_weather_surface_uniforms(sr);

    /* Terrain texture overrides + params (replaces stages 0/4 + adds 13/14/15). */
    if (e->is_terrain && e->terrain_slot >= 0 && e->terrain_slot < 16) {
        jce_enc_set_texture(13, sr->s_terrain_splat,  splat_h, UINT32_MAX);
        jce_enc_set_texture(14, sr->s_terrain_layer1, l1,      UINT32_MAX);
        jce_enc_set_texture(15, sr->s_terrain_layer2, l2,      UINT32_MAX);

        /* Cloud shadow on stage 3 -- see fs_terrain.sc.  The plan makes ground
         * cloud shadow mandatory (section 5.5: clouds you can see in the sky
         * while the ground light never changes read as a painted backdrop),
         * and terrain is where it is most visible.
         *
         * ALWAYS bound, valid or not.  Stage 3 previously held a declared but
         * unbound s_aoMap on this path, and an unbound sampler is undefined the
         * moment anything reads it -- which is how the earlier attempt turned
         * the ground black.  When there is no bake, white_tex plus a zero
         * extent means the shader takes its early-out and returns full sun. */
        float tparams[4] = {
            e->terrain_tile_scale > 0.0f ? e->terrain_tile_scale : 10.0f,
            e->terrain_splat_enabled ? 1.0f : 0.0f,
            0.0f, 0.0f
        };
        jce_enc_set_uniform(sr->u_terrain_params, tparams, 1);
        /* Monolithic splat UV (identity remap); the chunked tiled path
         * (sr_draw_terrain_chunks) overrides this per-tile. */
        float tile_uv[4] = { 0.0f, 0.0f, 1.0f, 1.0f };
        jce_enc_set_uniform(sr->u_terrain_tile_uv, tile_uv, 1);
    }

    /* Forward+ per-submit cluster bind: stage 14 = s_cluster + the 3 cluster
     * uniforms, ONLY when the clustered path is active this frame AND this is
     * a PBR (non-terrain) draw using the fs_pbr_fwdplus variant.  Terrain uses
     * its own shader and binds stage 14 to a layer texture above, so it is
     * excluded.  No-op when inactive -> default program's s_iesLut(14) bind
     * (from the cookie/IES path) is left untouched. */
    if (sr->fp_active_frame && !e->is_terrain)
        jce_forwardplus_bind(sr->fp_storage.module);
}

void sr_bind_material_cb(uint32_t material_key, void *user)
{
    sr_bind_material_overrides(material_key, user,
                               JCE_TEXTURE_INVALID, JCE_TEXTURE_INVALID);
}

/* Suppress unused-static warnings until Phase 3 wires these in. */
/* Inline binding helper extracted from the legacy mesh main loop. Used
 * by the non-queue path (terrain, queue overflow, queue-disabled). */
void sr_inline_bind_pbr_global_overrides(
    JceSceneRenderer *sr, const JcePbrMaterial *pbr, uint16_t view_id,
    JceScene *scene, EntityList *list, JceTexture albedo_override,
    JceTexture emissive_override, uint32_t receiver_layer)
{
    (void)scene;
    (void)list;

    jce_pbr_material_bind_texture_overrides(
        pbr, sr->renderer, view_id, albedo_override, emissive_override);
    /* Re-apply lights per-entity — see sr_bind_material_cb for rationale.
     * Per-entity is also what makes rendering layers work here: this path has
     * one submit per object, so the layer is simply the one passed in. */
    if (sr->light_env)
        jce_light_env_apply_for_layer(sr->light_env, sr->renderer,
                                      receiver_layer);
    sr_bind_frame_shadow_state(sr);
    float ibl_params[4];
    sr_pack_colour_output(jce_texture_colour_space(),
        sr->postfx_tonemap_active, ibl_params);
    bool ibl_bound = false;
    /* NOT gated on skybox_active any more: ibl_data is now also produced
     * from the analytic sky, which has no skybox component behind it. The
     * pointer being non-NULL is the real precondition and always was. */
    if (sr->ibl_data && sr->ibl_enabled) {
        JceTexture irr = jce_ibl_get_irradiance(sr->ibl_data);
        JceTexture pf  = jce_ibl_get_prefilter(sr->ibl_data);
        bgfx_texture_handle_t hi = { irr.idx };
        bgfx_texture_handle_t hp = { pf.idx };
        if (BGFX_HANDLE_IS_VALID(hi) && BGFX_HANDLE_IS_VALID(hp)
            && BGFX_HANDLE_IS_VALID(sr->brdf_lut)) {
            jce_enc_set_texture(6, sr->u_ibl_irradiance, hi, UINT32_MAX);
            jce_enc_set_texture(7, sr->u_ibl_prefilter,  hp, UINT32_MAX);
            jce_enc_set_texture(8, sr->u_ibl_brdf_lut, sr->brdf_lut, UINT32_MAX);
            ibl_params[0] = 1.0f;
            /* y = max prefilter mip LEVEL = (mip count - 1); see binder cb. */
            uint32_t mips = jce_ibl_get_prefilter_mips(sr->ibl_data);
            if (mips > 1) ibl_params[1] = (float)(mips - 1);
            ibl_bound = true;
        }
    }
    if (!ibl_bound && BGFX_HANDLE_IS_VALID(sr->dummy_cube)) {
        /* Park the CUBE samplers — see sr_bind_material_cb for rationale
         * (WebGL2 rejects draws with dangling CUBE samplers on unit 0). */
        jce_enc_set_texture(6, sr->u_ibl_irradiance, sr->dummy_cube, UINT32_MAX);
        jce_enc_set_texture(7, sr->u_ibl_prefilter,  sr->dummy_cube, UINT32_MAX);
        if (BGFX_HANDLE_IS_VALID(sr->brdf_lut))
            jce_enc_set_texture(8, sr->u_ibl_brdf_lut, sr->brdf_lut, UINT32_MAX);
        else
            jce_enc_set_texture(8, sr->u_ibl_brdf_lut, sr->white_tex, UINT32_MAX);
    }
    /* Baked GI override (see sr_bind_material_cb). */
    sr_bind_baked_gi(sr, ibl_params);
    jce_enc_set_uniform(sr->u_ibl_params, ibl_params, 1);
    /* Aerial-perspective fog (always-set; see sr_apply_fog_uniforms). */
    sr_apply_fog_uniforms(sr);
    sr_apply_weather_surface_uniforms(sr);
}

void sr_inline_bind_pbr_global(JceSceneRenderer *sr,
                               const JcePbrMaterial *pbr,
                               uint16_t view_id,
                               JceScene *scene, EntityList *list,
                               uint32_t receiver_layer)
{
    sr_inline_bind_pbr_global_overrides(
        sr, pbr, view_id, scene, list,
        JCE_TEXTURE_INVALID, JCE_TEXTURE_INVALID, receiver_layer);
}

JceSceneRenderConfig jce_scene_render_config_default(void)
{
    JceSceneRenderConfig c;
    memset(&c, 0, sizeof(c));
    /* #1 — default frustum culling ON.  The two-pass parallel culler
     * (sr_compute_visible) is already proven in the editor scene viewport, but
     * the shipped runtime / jce_default_main path never set this, so the played
     * game submitted every collected entity to the color + shadow + prepass
     * passes with no view-frustum reject.  The editor opts in separately, so
     * this is a no-op there and a fix for the shipped game. */
    c.frustum_culling  = true;
    c.draw_skybox      = true;
    c.draw_shadows     = true;
    c.draw_opaque      = true;
    c.draw_sprites     = true;
    c.draw_transparent = true;
    c.apply_postfx     = true;
    c.postfx           = jce_postfx_default_params();
    c.shadow_map_size  = 0;
    c.csm_cascades     = 0;
    c.shadow_distance  = 0.0f;
    c.csm_split_lambda = -1.0f;
    c.fog_enabled            = false;
    c.fog                    = jce_volumetric_fog_default_params();
    c.scene_depth_tex_handle   = UINT16_MAX;
    c.ssr_color_tex_handle   = UINT16_MAX;   /* SSR off unless caller sets it */
    c.gi_color_tex_handle    = UINT16_MAX;   /* dynamic GI needs the lit RT  */
    /* Backbuffer by default.  MUST be UINT16_MAX (BGFX_INVALID_HANDLE), not the
     * memset'd 0 — fbo idx 0 is a REAL framebuffer, so leaving it zero would
     * bind the occlusion proxy view to whatever fb owns slot 0.  Offscreen
     * callers (editor bridge / runtime postfx) overwrite this with their FBO. */
    c.scene_frame_buffer     = UINT16_MAX;
    return c;
}

JceSceneRenderer *jce_scene_renderer_create(JceRenderer *renderer,
                                            const JcePakArchive *pak,
                                            const JceSceneRendererCallbacks *cbs)
{
    if (!renderer) return NULL;

    JceSceneRenderer *sr = (JceSceneRenderer *)JCE_CALLOC(1, sizeof(JceSceneRenderer));
    if (!sr) return NULL;

    /* A lazy velocity program is owned by this scene renderer, never a
     * process-global cache surviving scene or backend recreation. */
    sr->prog_gbuffer_vel_inst.idx = UINT16_MAX;

    sr->renderer = renderer;
    sr->pak = pak;
    sr->nodraw_registry_count = jce_component_count();
    const char *model_bounds = getenv("JCE_MODEL_BOUNDS_REPAIR");
    sr->model_bounds_enabled = model_bounds && model_bounds[0] == '1';

    if (cbs) { sr->cbs = *cbs; sr->has_cbs = true; }

    /* Per-frame per-entity cull cache (SrEntityCull).  Heap-allocated here
     * (32768 entries ≈ 1 MB — too big for the stack) and rebuilt each frame; the
     * shadow/prepass cull sites read it instead of recomputing the world AABB.
     * GROWN on demand in the render path (large-world capacity) so it always has
     * >= list.count entries.  The initial capacity is deliberately SMALL (1024
     * entries, ~106KB): the old eager SR_MAX_ENTITIES (32768) sizing committed
     * ~3.4MB per renderer for scenes that typically hold a few hundred
     * entities (512MB charter).  A bigger scene pays one amortized doubling
     * realloc+memset on its first frame — the same grow path large worlds
     * already exercise past 32768. */
    sr->ecull = (SrEntityCull *)JCE_CALLOC(1024, sizeof(SrEntityCull));
    if (!sr->ecull) { JCE_FREE(sr); return NULL; }
    sr->ecull_world = (jce_mat4 *)JCE_CALLOC(1024, sizeof(jce_mat4));
    if (!sr->ecull_world) { JCE_FREE(sr->ecull); JCE_FREE(sr); return NULL; }
    sr->ecull_light_byte = (uint8_t *)JCE_CALLOC(1024, 1);
    sr->ecull_fast_byte  = (uint8_t *)JCE_CALLOC(1024, 1);
    if (!sr->ecull_light_byte || !sr->ecull_fast_byte) {
        JCE_FREE(sr->ecull_light_byte);
        JCE_FREE(sr->ecull_fast_byte);
        JCE_FREE(sr->ecull_world); JCE_FREE(sr->ecull); JCE_FREE(sr);
        return NULL;
    }
    sr->ecull_cap = 1024;

    /* Invalidate handles. */
    sr->cpu_particle_count_tex.idx = UINT16_MAX;
    sr->cpu_particle_drawn_tex.idx = UINT16_MAX;
    sr->prog_particle_sprite.idx = UINT16_MAX;
    sr->particle_quad_vb.idx = UINT16_MAX;
    sr->particle_quad_ib.idx = UINT16_MAX;
    sr->u_particle_misc.idx = UINT16_MAX;
    sr->u_particle_soft.idx = UINT16_MAX;
    sr->s_particle_scene_depth.idx = UINT16_MAX;
    sr->white_tex.idx       = UINT16_MAX;
    sr->checker_tex.idx     = UINT16_MAX;
    /* bgfx handle idx==0 is a VALID handle (someone else's texture): the
     * CALLOC left dummy_cube.idx==0, and the unconditional destroy at
     * teardown (BGFX_HANDLE_IS_VALID only checks != UINT16_MAX) would free
     * foreign cube-texture 0 if any early-return skipped its creation.
     * Sentinel-init for parity with white_tex/checker_tex above. */
    sr->dummy_cube.idx      = UINT16_MAX;
    sr->prog_sky.idx        = UINT16_MAX;
    sr->prog_sky_physical_compat.idx = UINT16_MAX;
    sr->u_sky_colors.idx    = UINT16_MAX;
    sr->u_sky_params.idx    = UINT16_MAX;
    sr->u_sky_stylise.idx   = UINT16_MAX;
    sr->u_sky_tint_shadow.idx = UINT16_MAX;
    sr->u_sky_tint_mid.idx    = UINT16_MAX;
    sr->u_sky_tint_high.idx   = UINT16_MAX;
    sr->u_sky_equirect.idx  = UINT16_MAX;
    sr->u_sky_cloud_resolved.idx = UINT16_MAX;
    sr->u_sky_transmittance.idx   = UINT16_MAX;
    sr->u_sky_multiscatter.idx    = UINT16_MAX;
    sr->u_sky_clouds.idx          = UINT16_MAX;
    sr->u_cloud_params.idx        = UINT16_MAX;
    sr->u_cloud_atlas.idx         = UINT16_MAX;
    sr->u_cloud_quality.idx       = UINT16_MAX;
    sr->u_cloud_period.idx        = UINT16_MAX;
    sr->cloud_atlas_tex.idx       = UINT16_MAX;
    sr->cloud_detail_tex.idx      = UINT16_MAX;
    sr->u_cloud_detail.idx        = UINT16_MAX;
    sr->u_cloud_shape.idx         = UINT16_MAX;
    /* Cloud shadow is lazy-owned. Handle 0 can belong to bgfx's debug-font
     * texture before this renderer has ever uploaded a cloud mask. */
    sr->cloud_shadow_tex.idx      = UINT16_MAX;
    sr->cloud_report_state        = -1;  /* never reported => first frame speaks */
    sr->cloud_shadow_report       = -1;
    /* The environment starts valid, not zeroed: a zeroed JceEnvironmentState
     * has a zero-length wind direction and a zero day length, and the first
     * reader to normalise or divide by those gets a NaN. */
    sr->env_local = jce_environment_default();
    sr->env       = &sr->env_local;
    sr->sky_transmittance_tex.idx = UINT16_MAX;
    sr->sky_multiscatter_tex.idx  = UINT16_MAX;
    sr->u_sky_perez.idx     = UINT16_MAX;
    sr->u_sky_zenith.idx    = UINT16_MAX;
    sr->u_sky_sun_dir.idx   = UINT16_MAX;
    sr->u_sky_moon_dir_phase.idx = UINT16_MAX;
    sr->u_sky_celestial.idx = UINT16_MAX;
    sr->u_sky_night_style.idx = UINT16_MAX;
    sr->u_sky_dome_mid.idx     = UINT16_MAX;
    sr->u_sky_dome_glow.idx    = UINT16_MAX;
    sr->u_sky_dome_sun.idx     = UINT16_MAX;
    sr->u_sky_dome_sun_col.idx = UINT16_MAX;
    sr->u_sky_dome_ray.idx     = UINT16_MAX;
    sr->u_light_dir.idx     = UINT16_MAX;
    sr->u_light_color.idx   = UINT16_MAX;
    sr->shadow_tex.idx      = UINT16_MAX;
    sr->shadow_fbo.idx      = UINT16_MAX;
    sr->dyn_csm_atlas_tex.idx = UINT16_MAX;
    sr->dyn_csm_atlas_fbo.idx = UINT16_MAX;
    sr->u_csm_dyn_params.idx  = UINT16_MAX;
    sr->u_shadowMap.idx     = UINT16_MAX;
    sr->u_shadowVP.idx      = UINT16_MAX;
    sr->local_atlas_tex.idx       = UINT16_MAX;
    sr->local_atlas_fbo.idx       = UINT16_MAX;
    sr->u_local_shadow_map.idx    = UINT16_MAX;
    sr->u_local_shadow_vp.idx     = UINT16_MAX;
    sr->u_local_shadow_params.idx = UINT16_MAX;
    sr->u_local_shadow_bias.idx   = UINT16_MAX;
    sr->u_spot_shadow_slot.idx    = UINT16_MAX;
    sr->u_point_shadow_slot.idx   = UINT16_MAX;
    sr->u_point_cube_vp.idx       = UINT16_MAX;
    sr->u_point_cube_base_slot.idx = UINT16_MAX;
    sr->u_point_cube_receiver.idx = UINT16_MAX;
    sr->u_csm_vp.idx        = UINT16_MAX;
    sr->u_csm_splits.idx    = UINT16_MAX;
    sr->u_csm_params.idx    = UINT16_MAX;
    sr->u_csm_bias_scales.idx = UINT16_MAX;
    sr->u_csm_penumbra.idx    = UINT16_MAX;
    sr->u_shadow_quality.idx  = UINT16_MAX;
    sr->brdf_lut.idx        = UINT16_MAX;
    sr->u_ibl_irradiance.idx = UINT16_MAX;
    sr->u_ibl_prefilter.idx  = UINT16_MAX;
    sr->u_ibl_brdf_lut.idx   = UINT16_MAX;
    sr->u_ibl_params.idx     = sr->u_gi_probe_box.idx = UINT16_MAX;
    sr->u_sh9.idx            = UINT16_MAX;
    sr->u_gi_params.idx      = UINT16_MAX;
    sr->u_look_wrap.idx      = UINT16_MAX;
    sr->u_look_rim.idx       = UINT16_MAX;
    sr->u_look_hemi_ground.idx = UINT16_MAX;
    sr->u_fog_params.idx     = UINT16_MAX;
    sr->u_fog_color.idx      = UINT16_MAX;
    sr->u_fog_color_sun.idx  = UINT16_MAX;
    sr->u_fog_height.idx     = UINT16_MAX;
    sr->gi_probe_spec.idx    = UINT16_MAX;
    sr->gi_probe_irr.idx     = UINT16_MAX;
    sr->tilemap_shared_ib.idx = UINT16_MAX;
    sr->tilemap_s_tex.idx     = UINT16_MAX;
    /* SSAO depth RT + result handle: invalidate (JCE_CALLOC zeros to idx 0 =
     * a VALID handle). u_ssao_params is created explicitly below. */
    sr->ssao_depth_tex.idx    = UINT16_MAX;
    sr_init_prepass_targets(sr);
    sr->ssao_ao_idx           = UINT16_MAX;
    sr->ssr_result_idx        = UINT16_MAX;
    sr->ssao_normal_tex.idx   = UINT16_MAX;
    sr->ssao_albedo_tex.idx   = UINT16_MAX;
    sr->prog_gbuffer.idx      = UINT16_MAX;
    sr->prog_gbuffer_skinned.idx = UINT16_MAX;
    /* TAA motion-vector G-buffer: invalidate handles (lazy-created). */
    sr->ssao_velocity_tex.idx        = UINT16_MAX;
    sr->prog_gbuffer_vel.idx         = UINT16_MAX;
    sr->prog_gbuffer_vel_skinned.idx = UINT16_MAX;
    sr->u_prevModel.idx              = UINT16_MAX;
    sr->u_prevViewProj.idx           = UINT16_MAX;
    sr->u_curViewProj.idx            = UINT16_MAX;
    sr->u_prevBones.idx              = UINT16_MAX;
    /* Water program + uniforms are created lazily on first water submit;
     * invalidate here because JCE_CALLOC zeros to idx 0 (a VALID bgfx
     * handle), which would make BGFX_HANDLE_IS_VALID falsely true. */
    sr->prog_water.idx           = UINT16_MAX;
    sr->prog_water_physical.idx  = UINT16_MAX;
    sr->u_water_wave_a.idx        = UINT16_MAX;
    sr->u_water_wave_b.idx        = UINT16_MAX;
    sr->u_water_params.idx        = UINT16_MAX;
    sr->u_water_time.idx          = UINT16_MAX;
    sr->u_water_color_shallow.idx = UINT16_MAX;
    sr->u_water_color_deep.idx    = UINT16_MAX;
    sr->u_water_shading.idx       = UINT16_MAX;
    sr->u_water_mode.idx          = UINT16_MAX;
    sr->s_water_disp2.idx = UINT16_MAX;
    sr->s_water_ripple.idx    = UINT16_MAX;
    sr->u_water_ripple.idx    = UINT16_MAX;
    sr->u_water_nearshore.idx = UINT16_MAX;
    sr->water_ripple_tex.idx  = UINT16_MAX;
    sr->s_water_disp.idx          = UINT16_MAX;
    sr->s_water_gradient.idx      = UINT16_MAX;
    sr->u_water_normal_detail.idx  = UINT16_MAX;
    sr->u_water_foam.idx           = UINT16_MAX;
    sr->u_water_crest.idx          = UINT16_MAX;
    sr->s_water_data.idx          = UINT16_MAX;
    sr->s_water_depth.idx         = UINT16_MAX;
    sr->u_water_absorb.idx        = UINT16_MAX;
    sr->u_water_absorb_tint.idx   = UINT16_MAX;
    sr->u_water_depth_params.idx  = UINT16_MAX;
    sr->u_water_caustics.idx      = UINT16_MAX;
    sr->u_water_caustic_secondary.idx = UINT16_MAX;
    sr->u_water_caustic_detail.idx = UINT16_MAX;
    sr->u_water_caustic_fine.idx = UINT16_MAX;
    sr->u_water_caustic_fine_detail.idx = UINT16_MAX;
    sr->s_water_caustic_disp.idx  = UINT16_MAX;
    sr->u_water_shore.idx         = UINT16_MAX;
    /* Planar uniforms need INVALID too: calloc's valid handle 0 aliases another owner. */
    sr->s_water_planar.idx        = UINT16_MAX;
    sr->u_water_planar.idx        = UINT16_MAX;
    sr->u_water_planar_vp.idx     = UINT16_MAX;
    /* Invalidate both cascade textures; fft2_tex is acquired only when authored. */
    for (int i = 0; i < SR_WATER_SLOT_MAX; i++) {
        sr->water_cache[i].fft_tex.idx  = UINT16_MAX;
        sr->water_cache[i].fft2_tex.idx = UINT16_MAX;
        sr->water_cache[i].caustic_fft_tex.idx = UINT16_MAX;
    }
    /* Grass program + uniforms are created lazily on first grass submit;
     * invalidate here because JCE_CALLOC zeros to idx 0 (a VALID bgfx
     * handle), which would make BGFX_HANDLE_IS_VALID falsely true.
     * grass_cache[16] is zero-initialised by JCE_CALLOC (struct is trivial). */
    sr->grass_blade        = NULL;
    sr->prog_grass.idx     = UINT16_MAX;
    sr->grass_prog_tried   = false;
    sr->prog_grass_shadow.idx = UINT16_MAX;
    sr->grass_shadow_prog_tried = false;
    sr->grass_time         = 0.0f;
    sr->u_grass_time.idx   = UINT16_MAX;
    sr->u_grass_wind.idx   = UINT16_MAX;
    sr->u_grass_color.idx  = UINT16_MAX;
    sr->u_grass_fade.idx   = UINT16_MAX;
    sr->u_grass_camera.idx = UINT16_MAX;
    sr->grass_enabled      = false;  /* set via jce_scene_renderer_set_grass_enabled */
    /* Foliage clusters (same lazy pattern; CALLOC zeros are a VALID idx 0). */
    sr->fcluster_quad         = NULL;
    sr->fcluster_shadow_sphere = NULL;
    sr->prog_fcluster.idx     = UINT16_MAX;
    sr->prog_fcluster_shadow.idx = UINT16_MAX;
    sr->fcluster_prog_tried   = false;
    sr->u_foliage_time.idx    = UINT16_MAX;
    sr->u_foliage_colors.idx  = UINT16_MAX;
    sr->u_foliage_light.idx   = UINT16_MAX;
    sr->s_foliage_alpha.idx   = UINT16_MAX;
    sr->u_foliage_hashed_alpha.idx = UINT16_MAX;
    /* Streaming LOD cross-fade (Direction B): the per-draw u_lodFade uniform is
     * created lazily at the start of the first color pass; invalidate the handle
     * here because JCE_CALLOC zeros to idx 0 (a VALID bgfx handle).  fade_state
     * (ptr/caps/count) and fade_time are correctly zero-initialised by CALLOC. */
    sr->u_lod_fade.idx     = UINT16_MAX;
    for (uint32_t i = 0; i < JCE_CSM_MAX_CASCADES; i++) {
        sr->csm_tex[i].idx = UINT16_MAX;
        sr->csm_fbo[i].idx = UINT16_MAX;
        sr->u_csm_samplers[i].idx = UINT16_MAX;
    }

    const bgfx_caps_t *caps = bgfx_get_caps();
    sr->homogeneous_depth = caps ? caps->homogeneousDepth : false;

    /* Pick best depth format. */
    bgfx_texture_format_t depth_fmt = BGFX_TEXTURE_FORMAT_D16;
    if (caps) {
        uint16_t d32f = caps->formats[BGFX_TEXTURE_FORMAT_D32F];
        uint16_t d24  = caps->formats[BGFX_TEXTURE_FORMAT_D24S8];
        if ((d32f & BGFX_CAPS_FORMAT_TEXTURE_2D)
            && (d32f & BGFX_CAPS_FORMAT_TEXTURE_FRAMEBUFFER))
            depth_fmt = BGFX_TEXTURE_FORMAT_D32F;
        else if ((d24 & BGFX_CAPS_FORMAT_TEXTURE_2D)
                 && (d24 & BGFX_CAPS_FORMAT_TEXTURE_FRAMEBUFFER))
            depth_fmt = BGFX_TEXTURE_FORMAT_D24S8;
    }
    sr->shadow_depth_fmt = depth_fmt;

    /* GPU-tier-driven shadow defaults. */
    {
        JceRenderRecommendation rec = jce_renderer_get_recommendation();
        uint32_t sz = rec.shadow_map_size;
        if (sz < 512)  sz = 512;   /* honor the LOW-tier 512 recommendation
                                      (was floored to 1024 → 4x shadow VRAM on
                                      the 512MB / no-GPU baseline) */
        if (sz > 4096) sz = 4096;
        sr->shadow_map_size = (uint16_t)sz;

        /* Cascade-blend MODE comes from jce_shadow_blend.h, which owns the one
         * rule that is not obvious: dither is only valid where something
         * resolves it temporally, and this engine drops TAA to FXAA without a
         * discrete GPU.  The predicate is read from the render pipeline -- the
         * place that decides TAA -- rather than re-derived from the tier, so a
         * user who forces TAA off also stops getting dither.
         *
         * LOW previously took a 0.18 band, i.e. a second full PCF inside the
         * band on the weakest hardware in the matrix.  It now takes the hard
         * switch the design specifies. */
        {
            const bool temporal = jce_render_pipeline_is_feature_enabled("taa");
            sr->csm_blend_mode  = jce_cascade_blend_mode(rec.tier, temporal);
            sr->csm_blend_ratio = jce_cascade_blend_band(sr->csm_blend_mode,
                                                         rec.tier);
        }

        switch (rec.tier) {
        case JCE_GPU_TIER_HIGH:
            sr->csm_normal_bias   = 0.015f;
            sr->csm_filter_radius = 1.6f;
            break;
        case JCE_GPU_TIER_MEDIUM:
            sr->csm_normal_bias   = 0.012f;
            sr->csm_filter_radius = 1.4f;
            break;
        case JCE_GPU_TIER_LOW:
        default:
            sr->csm_normal_bias   = 0.010f;
            sr->csm_filter_radius = 1.2f;
            break;
        }
    }

    LOG_INFO(LOG_TAG, "[init] sky shader + uniforms");
    /* Sky vertex layout & shader. */
    bgfx_vertex_layout_begin(&sr->sky_layout, bgfx_get_renderer_type());
    bgfx_vertex_layout_add(&sr->sky_layout, BGFX_ATTRIB_POSITION, 3,
                           BGFX_ATTRIB_TYPE_FLOAT, false, false);
    bgfx_vertex_layout_end(&sr->sky_layout);
    sr_sky_load_programs(sr, pak);

    sr->u_sky_colors   = bgfx_create_uniform("u_sky_colors",
                                             BGFX_UNIFORM_TYPE_VEC4, 3);
    sr->u_sky_params   = bgfx_create_uniform("u_sky_params",
                                             BGFX_UNIFORM_TYPE_VEC4, 1);
    sr->u_sky_equirect = bgfx_create_uniform("s_equirect",
                                             BGFX_UNIFORM_TYPE_SAMPLER, 1);
    sr->u_sky_perez    = bgfx_create_uniform("u_sky_perez",
                                             BGFX_UNIFORM_TYPE_VEC4, 4);
    sr->u_sky_zenith   = bgfx_create_uniform("u_sky_zenith",
                                             BGFX_UNIFORM_TYPE_VEC4, 1);
    sr->u_sky_sun_dir  = bgfx_create_uniform("u_sky_sun_dir",
                                             BGFX_UNIFORM_TYPE_VEC4, 1);
    sr->u_sky_moon_dir_phase = bgfx_create_uniform("u_sky_moon_dir_phase", BGFX_UNIFORM_TYPE_VEC4, 1);
    sr->u_sky_celestial = bgfx_create_uniform("u_sky_celestial", BGFX_UNIFORM_TYPE_VEC4, 1);
    sr->u_sky_night_style = bgfx_create_uniform("u_sky_night_style", BGFX_UNIFORM_TYPE_VEC4, 1);
    sr->u_sky_dome_mid     = bgfx_create_uniform("u_sky_dome_mid",     BGFX_UNIFORM_TYPE_VEC4, 1);
    sr->u_sky_dome_glow    = bgfx_create_uniform("u_sky_dome_glow",    BGFX_UNIFORM_TYPE_VEC4, 1);
    sr->u_sky_dome_sun     = bgfx_create_uniform("u_sky_dome_sun",     BGFX_UNIFORM_TYPE_VEC4, 1);
    sr->u_sky_dome_sun_col = bgfx_create_uniform("u_sky_dome_sun_col", BGFX_UNIFORM_TYPE_VEC4, 1);
    sr->u_sky_dome_ray     = bgfx_create_uniform("u_sky_dome_ray",     BGFX_UNIFORM_TYPE_VEC4, 1);
    sr->u_light_dir   = bgfx_create_uniform("u_lightDir",
                                            BGFX_UNIFORM_TYPE_VEC4, 1);
    sr->u_light_color = bgfx_create_uniform("u_lightColor",
                                            BGFX_UNIFORM_TYPE_VEC4, 1);

    LOG_INFO(LOG_TAG, "[init] procedural meshes");
    /* Procedural meshes. */
    sr->cube_mesh     = jce_mesh_create_cube(1.0f);
    sr->plane_mesh    = jce_mesh_create_plane(1.0f, 1.0f, 0);
    sr->sphere_mesh   = jce_mesh_create_sphere(0.5f);
    sr->capsule_mesh  = jce_mesh_create_capsule(0.25f, 1.0f);
    sr->cylinder_mesh = jce_mesh_create_cylinder(0.5f, 1.0f);

    LOG_INFO(LOG_TAG, "[init] fallback textures");
    /* 1×1 white fallback texture. */
    {
        uint32_t white = 0xFFFFFFFFu;
        const bgfx_memory_t *mem = bgfx_copy(&white, 4);
        sr->white_tex = bgfx_create_texture_2d(1, 1, false, 1,
                                               BGFX_TEXTURE_FORMAT_RGBA8, 0, mem, 0);
    }

    /* 1×1 black CUBEMAP placeholder for the IBL samplers (stages 6/7).  When
     * IBL is inactive nothing bound those stages, leaving the samplerCUBE
     * uniforms at their default unit 0 — the same unit as s_albedo (2D).
     * Desktop GL/D3D tolerate the type clash; WebGL2 rejects EVERY such draw
     * with "Two textures of different types use the same sampler location"
     * (the web black-model bug).  Always binding a real cube keeps the types
     * disjoint; black = zero IBL contribution, matching ibl_params.x = 0. */
    {
        uint32_t faces[6] = { 0, 0, 0, 0, 0, 0 };
        const bgfx_memory_t *mem = bgfx_copy(faces, sizeof(faces));
        sr->dummy_cube = bgfx_create_texture_cube(1, false, 1,
                                                  BGFX_TEXTURE_FORMAT_RGBA8, 0, mem, 0);
    }

    /* 8×8 magenta/yellow "missing texture" checkerboard (TEXTURED-mode
     * fallback when an entity has no albedo). ABGR pixel layout. */
    {
        const uint32_t MAG = 0xFFFF00FFu; /* alpha=FF, r=FF, g=00, b=FF → magenta */
        const uint32_t YEL = 0xFF00FFFFu; /* alpha=FF, r=FF, g=FF, b=00 → yellow */
        uint32_t pix[8 * 8];
        for (int y = 0; y < 8; y++)
            for (int x = 0; x < 8; x++)
                pix[y * 8 + x] = (((x ^ y) >> 1) & 1) ? MAG : YEL;
        const bgfx_memory_t *mem = bgfx_copy(pix, sizeof(pix));
        sr->checker_tex = bgfx_create_texture_2d(8, 8, false, 1,
                                                 BGFX_TEXTURE_FORMAT_RGBA8, 0, mem, 0);
    }

    LOG_INFO(LOG_TAG, "[init] shadow map (depth_fmt=%d)", (int)depth_fmt);
    /* Shadow map (legacy single-cascade).  The TARGET is not created here:
     * it is only ever rendered into by frames that decline cascades, which a
     * directional-light scene running CSM never does, so allocating it up
     * front burned a full shadow_map_size^2 depth surface that nothing
     * touched.  sr_ensure_shadow_map() creates it on first use.  The uniforms
     * are unconditional -- the shader declares them either way. */
    {
        sr->u_shadowMap = bgfx_create_uniform("s_shadowMap",
                                              BGFX_UNIFORM_TYPE_SAMPLER, 1);
        sr->u_shadowVP  = bgfx_create_uniform("u_shadowVP",
                                              BGFX_UNIFORM_TYPE_MAT4, 1);
        /* shadow_valid gates the entire pass, not this one target. Uniforms
         * establish availability; the frame owner creates resolved targets
         * before drawing into them. */
        sr->shadow_valid = BGFX_HANDLE_IS_VALID(sr->u_shadowMap);
    }

    LOG_INFO(LOG_TAG, "[init] CSM cascades");
    /* CSM cascades. */
    {
        const char *names[JCE_CSM_MAX_CASCADES] = {
            "s_csmShadow0", "s_csmShadow1", "s_csmShadow2", "s_csmShadow3"
        };
        /* Tier-scale the default cascade count: each cascade is a full-scene
           depth pass, so old / integrated GPUs render fewer. A per-scene or
           per-config override (jce_scene_renderer_render, below) still wins. */
        switch (jce_renderer_get_tier()) {
        case JCE_GPU_TIER_LOW:    sr->csm_cascade_count = 1; break;
        case JCE_GPU_TIER_MEDIUM: sr->csm_cascade_count = 2; break;
        default:                  sr->csm_cascade_count = JCE_CSM_MAX_CASCADES; break;
        }
        /* Depth targets are allocated on the first resolved render. Samplers
         * remain available for every cascade without eager depth surfaces. */
        for (uint32_t i = 0; i < JCE_CSM_MAX_CASCADES; ++i)
            sr->u_csm_samplers[i] = bgfx_create_uniform(names[i],
                BGFX_UNIFORM_TYPE_SAMPLER, 1);
        sr->u_csm_vp = bgfx_create_uniform("u_csmVP",
            BGFX_UNIFORM_TYPE_MAT4, JCE_CSM_MAX_CASCADES);
        sr->u_csm_splits      = bgfx_create_uniform("u_csmSplits",
            BGFX_UNIFORM_TYPE_VEC4, 1);
        sr->u_csm_params      = bgfx_create_uniform("u_csmParams",
            BGFX_UNIFORM_TYPE_VEC4, 1);
        sr->u_csm_bias_scales = bgfx_create_uniform("u_csmBiasScales",
            BGFX_UNIFORM_TYPE_VEC4, 1);
        sr->u_csm_penumbra    = bgfx_create_uniform("u_csmPenumbra",
            BGFX_UNIFORM_TYPE_VEC4, 1);
        /* Dual shadow-map dynamic-atlas params: {tiles=2, 1/atlas_size,
         * enabled, 0}.  Uploaded in sr_bind_frame_shadow_state; the shader
         * min()s the dynamic tile into sample_csm_shadow when enabled>0.5. */
        sr->u_csm_dyn_params  = bgfx_create_uniform("u_csmDynParams",
            BGFX_UNIFORM_TYPE_VEC4, 1);
        LOG_INFO(LOG_TAG, "[init] csm_valid=%d", (int)sr->csm_valid);
    }

    /* Local (spot/point) shadow atlas uniforms — P1. The atlas texture +
       FBO are admitted on the first actual local-shadow tile and track the
       resolved shadow size; the uniforms live for the renderer's lifetime. */
    sr->u_local_shadow_map = bgfx_create_uniform("s_localShadowMap",
        BGFX_UNIFORM_TYPE_SAMPLER, 1);
    sr->u_local_shadow_vp = bgfx_create_uniform("u_localShadowVP",
        BGFX_UNIFORM_TYPE_MAT4, JCE_MAX_LOCAL_SHADOWS);
    sr->u_local_shadow_params = bgfx_create_uniform("u_localShadowParams",
        BGFX_UNIFORM_TYPE_VEC4, 1);
    sr->u_local_shadow_bias = bgfx_create_uniform("u_localShadowBias",
        BGFX_UNIFORM_TYPE_VEC4, 1);   /* 4 lanes = per-slot bias for JCE_MAX_LOCAL_SHADOWS=4 */
    sr->u_spot_shadow_slot = bgfx_create_uniform("u_spotShadowSlot",
        BGFX_UNIFORM_TYPE_VEC4, 1);
    sr->u_point_shadow_slot = bgfx_create_uniform("u_pointShadowSlot",
        BGFX_UNIFORM_TYPE_VEC4, 4);   /* 16 point lanes */
    /* #7 omnidirectional point shadows (opt-in): 6 cube-face VPs per budgeted
       point light + per-point face-0 atlas slot table. */
    sr->u_point_cube_vp = bgfx_create_uniform("u_pointCubeVP",
        BGFX_UNIFORM_TYPE_MAT4, JCE_POINT_SHADOW_MAX * JCE_POINT_CUBE_FACES);
    sr->u_point_cube_receiver = bgfx_create_uniform("u_pointCubeReceiver", BGFX_UNIFORM_TYPE_VEC4, 1);
    sr->u_point_cube_base_slot = bgfx_create_uniform("u_pointCubeBaseSlot",
        BGFX_UNIFORM_TYPE_VEC4, 4);   /* 16 point lanes -> face-0 slot (-1=none) */
    /* Shadow filter tier — unconditional (gates local shadows even when
       the CSM resource block above was skipped). Default tier matches the
       full-quality shaders until the first frame caches the pipeline knob. */
    sr->u_shadow_quality = bgfx_create_uniform("u_shadowQuality",
        BGFX_UNIFORM_TYPE_VEC4, 1);
    sr->shadow_filter_tier = 2.0f;

    LOG_INFO(LOG_TAG, "[init] light env");
    /* Multi-light env. */
    sr->light_env = jce_light_env_create();

    /* Forward+ CPU storage is admitted before the first enabled color-view
     * light collection. The default fixed-light path owns no cluster payload. */

    /* r.forwardplus console cvar — OPT-IN clustered lighting (default OFF).
     * Read each frame so the console toggles it live.  Registering a cvar
     * that already exists returns the existing handle (idempotent across
     * multiple scene renderers / engine restarts within a process). */
    jce_cvar_register_bool("r.particles.debug_stats", false, JCE_CVAR_FLAG_NONE,
        "Expose current GPU emitter alive-count textures for diagnostics. Default off.");
    jce_cvar_register_int("r.particles.cpu_upload_mb", 128, JCE_CVAR_FLAG_NONE,
        "Lazy CPU particle dynamic arena budget per renderer frame (MiB, 0..256). Not physical peak VRAM.");
    sr->cv_forwardplus = jce_cvar_register_bool(
        "r.forwardplus", false, JCE_CVAR_FLAG_NONE,
        "Forward+ clustered lighting (opt-in; lifts the 16-point-light cap, "
        "drops per-spot IES). Default off = brute-force path.");

    /* JCE_FORWARDPLUS: any non-empty, non-"0" value, the same rule as
     * JCE_GPU_SCENE.  It tested only that the variable EXISTS, so =0 turned
     * clustered lighting ON -- the opposite of the toggle it mirrors. */
    const char *fp_env = sr->cv_forwardplus ? getenv("JCE_FORWARDPLUS") : NULL;
    if (fp_env && fp_env[0] && fp_env[0] != '0') {
        jce_cvar_set_bool(sr->cv_forwardplus, true);
        LOG_INFO(LOG_TAG, "[init] JCE_FORWARDPLUS set -> r.forwardplus ON");
    }

    /* r.point_shadows console cvar — OPT-IN omnidirectional point-light cube
     * shadows (#7). Default OFF = legacy single-downward point tile. Read each
     * frame so the console toggles it live. */
    sr->cv_point_shadows = jce_cvar_register_bool(
        "r.point_shadows", false, JCE_CVAR_FLAG_NONE,
        "Omnidirectional point-light shadows (opt-in; atlas-packed 6-face cube, "
        "budget 2 nearest casters). Default off = single-downward approximation.");

    /* r.taa console cvar — temporal anti-aliasing, ON by default.  Read each
     * frame by the caller's TAA begin/end driver.  r.taa 0 falls back to the
     * FXAA path (byte-identical to the pre-TAA chain).  Idempotent across
     * renderers.  Per-object + per-bone motion vectors (skinned palette) + a
     * per-viewport previous camera give ghost-free reprojection.
     *
     * The velocity pre-pass that feeds TAA is now frustum-culled (see
     * sr_try_submit_model_velocity / prepass_cull_planes), so its per-frame
     * uniform writes stay bounded — this fixes the bgfx Vulkan uniform
     * scratch-buffer overflow that used to crash large scenes (hundreds+ of
     * entities) when TAA was on.  Verified crash-free under ASAN at 1500
     * entities. */
    /* Capability presets and authored settings already resolve TAA policy in
     * the applied render pipeline. Do not replace an explicit boot setting
     * with an independent hardware default when this renderer registers it. */
    JceRenderPipelineDesc taa_pipeline;
    jce_render_pipeline_get(&taa_pipeline);
    const bool taa_default = taa_pipeline.enable_taa;
    sr->cv_taa = jce_cvar_register_bool(
        "r.taa", taa_default, JCE_CVAR_FLAG_NONE,
        "Temporal anti-aliasing (default on at MEDIUM tier and above; the LOW "
        "512MB baseline defaults to FXAA — its RT family costs ~100MB. "
        "r.taa 0 -> FXAA).  Per-object + per-bone motion vectors (skinned "
        "palette) + a per-viewport previous camera give ghost-free "
        "reprojection.  The velocity pre-pass is frustum-culled so it scales "
        "to large scenes.");
    memset(&sr->taa_state, 0, sizeof(sr->taa_state));

    /* r.gpu_driven console cvar — GPU-driven color-pass instancing (roadmap
     * #18, Phase 0+1).  Default OFF: the existing CPU instancing path runs
     * byte-identical.  When ON (this cvar OR the per-frame config field) AND
     * the GPU exposes compute AND the cull program loaded, the color-pass
     * instance batch is routed through a persistent GPUScene buffer + a compute
     * frustum cull.  Idempotent across renderers. */
    sr->cv_gpu_driven = jce_cvar_register_bool(
        "r.gpu_driven", false, JCE_CVAR_FLAG_NONE,
        "GPU-driven color-pass instancing (persistent GPUScene buffer + compute "
        "frustum cull, roadmap #18).  Default off = CPU instancing path "
        "(byte-identical). On enables adaptive GPU culling for sufficiently "
        "large opaque batches; shadow/prepass stay on the CPU.");
    {
        JceSrGpuPolicy policy = jce_sr_gpu_policy_default();
        sr->cv_gpu_min_records = jce_cvar_register_int(
            "r.gpu_driven.min_records", (int)policy.min_records,
            JCE_CVAR_FLAG_NONE,
            "Minimum unique instance records before GPU Scene dispatch.");
        sr->cv_gpu_min_group = jce_cvar_register_int(
            "r.gpu_driven.min_group", (int)policy.min_group_records,
            JCE_CVAR_FLAG_NONE,
            "Minimum instances in one model/LOD group for GPU culling.");
        sr->cv_gpu_min_per_draw = jce_cvar_register_int(
            "r.gpu_driven.min_per_draw", (int)policy.min_records_per_draw,
            JCE_CVAR_FLAG_NONE,
            "Minimum average unique records per indirect primitive draw.");
        sr->cv_gpu_force = jce_cvar_register_bool(
            "r.gpu_driven.force", false, JCE_CVAR_FLAG_NONE,
            "Bypass adaptive workload thresholds for profiling diagnostics.");
        sr->cv_gpu_indirect = jce_cvar_register_bool(
            "r.gpu_driven.indirect", true, JCE_CVAR_FLAG_NONE,
            "Use compacted indirect model draws when supported; off keeps "
            "compute culling with fixed-count submission.");
    }
    /* JCE_GPU_SCENE=1 env toggle: flips the r.gpu_driven cvar on at startup so the
     * GPU-driven (compute cull + stream-compaction + indirect) color path can be
     * exercised headlessly without a console.  Mirrors the JCE_DISABLE_* toggles.
     * Any non-empty, non-"0" value enables it. */
    if (sr->cv_gpu_driven) {
        const char *gpu_env = getenv("JCE_GPU_SCENE");
        if (gpu_env && gpu_env[0] && gpu_env[0] != '0') {
            jce_cvar_set_bool(sr->cv_gpu_driven, true);
            if (sr->cv_gpu_force && strcmp(gpu_env, "force") == 0)
                jce_cvar_set_bool(sr->cv_gpu_force, true);
            LOG_INFO(LOG_TAG, "[init] JCE_GPU_SCENE set -> r.gpu_driven ON "
                              "(adaptive color-pass cull/compaction/indirect)");
        } else if ((!gpu_env || !gpu_env[0]) &&
                   jce_render_pipeline_perf_enabled(JCE_RP_PERF_GPU_SCENE,
                                                    false)) {
            /* Settings S3: the pipeline asset can opt the boot value in; the
             * r.gpu_driven cvar stays the live authority afterwards. */
            jce_cvar_set_bool(sr->cv_gpu_driven, true);
            LOG_INFO(LOG_TAG, "[init] settings perf.gpu_scene -> r.gpu_driven ON");
        }
    }
    if (sr->cv_gpu_force) {
        const char *force_env = getenv("JCE_GPU_SCENE_FORCE");
        if (force_env && force_env[0] && force_env[0] != '0')
            jce_cvar_set_bool(sr->cv_gpu_force, true);
    }

    /* r.upscaler — the dynamic-resolution upscaler the editor Scene View uses
     * (0=Off/bilinear, 1=RCAS spatial sharpen, 2=TSR temporal super-resolution).
     * Default RCAS. Read LIVE each frame so the Render Pipeline panel dropdown
     * A/Bs instantly on the same scene. JCE_RCAS=0 -> Off, JCE_TSR=1 -> TSR force
     * the boot value for headless QA (mirrors the JCE_GPU_SCENE idiom above). */
    sr->cv_upscaler = jce_cvar_register_int(
        "r.upscaler", 1, JCE_CVAR_FLAG_NONE,
        "Dynamic-resolution upscaler (editor Scene View): 0=Off (bilinear), "
        "1=RCAS spatial sharpen (default), 2=TSR temporal super-resolution. "
        "Only active while dynamic resolution is downscaling (GPU-bound / "
        "JCE_DYNRES_SCALE).");
    if (sr->cv_upscaler) {
        const char *rcas_env = getenv("JCE_RCAS");
        const char *tsr_env  = getenv("JCE_TSR");
        if (tsr_env && tsr_env[0] && tsr_env[0] != '0')
            jce_cvar_set_int(sr->cv_upscaler, 2);
        else if (rcas_env && rcas_env[0] == '0')
            jce_cvar_set_int(sr->cv_upscaler, 0);
    }
    /* One GPUScene per colour pass + per CSM cascade (own cull buffers; see
     * jce_sr_internal.h).  Reported once — see jce_gpu_scene_create(). */
    sr->gpu_scene = jce_gpu_scene_create(sr->pak, jce_allocator_default());
    sr->gpu_driven_frame = false;
    for (uint32_t _c = 0; _c < JCE_CSM_MAX_CASCADES; _c++)
        sr->gpu_shadow_scene[_c] =
            jce_gpu_scene_create(sr->pak, jce_allocator_default());
    LOG_SUCCESS(LOG_TAG, "GPU-driven scene: %d instances, cull %s, %s%s",
                1 + JCE_CSM_MAX_CASCADES,
                jce_gpu_scene_is_supported(sr->gpu_scene) ? "ready" : "off",
                jce_gpu_scene_is_indirect(sr->gpu_scene) ? "indirect" : "1:1",
                jce_gpu_scene_hiz_kind(sr->gpu_scene));

    LOG_INFO(LOG_TAG, "[init] IBL uniforms + BRDF LUT");
    /* IBL uniforms + BRDF LUT. */
    sr->u_ibl_irradiance = bgfx_create_uniform("s_irradiance",
        BGFX_UNIFORM_TYPE_SAMPLER, 1);
    sr->u_ibl_prefilter  = bgfx_create_uniform("s_prefilter",
        BGFX_UNIFORM_TYPE_SAMPLER, 1);
    sr->u_ibl_brdf_lut   = bgfx_create_uniform("s_brdfLUT",
        BGFX_UNIFORM_TYPE_SAMPLER, 1);
    sr->u_ibl_params     = bgfx_create_uniform("u_iblParams",
        BGFX_UNIFORM_TYPE_VEC4, 1);  sr->u_gi_probe_box   = bgfx_create_uniform("u_giProbeBox", BGFX_UNIFORM_TYPE_VEC4, 2);

    /* Baked GI: SH9 ambient (9 vec4 RGB coeffs) + GI params. */
    sr->u_sh9       = bgfx_create_uniform("u_sh9", BGFX_UNIFORM_TYPE_VEC4, 9);
    sr->u_gi_params = bgfx_create_uniform("u_giParams", BGFX_UNIFORM_TYPE_VEC4, 1);
    sr->u_ssao_params = bgfx_create_uniform("u_ssaoParams", BGFX_UNIFORM_TYPE_VEC4, 1);
    sr->u_gbuffer_mat = bgfx_create_uniform("u_gbufferMat", BGFX_UNIFORM_TYPE_VEC4, 1);
    sr->u_gbuffer_albedo = bgfx_create_uniform("u_gbufferAlbedo",
                                               BGFX_UNIFORM_TYPE_VEC4, 1);

    /* Look Profile uniforms (plan 02). Created up front so the funnel
     * (sr_bind_baked_gi) always has valid handles; neutral snapshot when off. */
    sr->u_look_wrap        = bgfx_create_uniform("u_lookWrap",       BGFX_UNIFORM_TYPE_VEC4, 1);
    sr->u_look_rim         = bgfx_create_uniform("u_lookRim",        BGFX_UNIFORM_TYPE_VEC4, 1);
    sr->u_look_hemi_ground = bgfx_create_uniform("u_lookHemiGround", BGFX_UNIFORM_TYPE_VEC4, 1);

    /* Toon character uniforms (stylized-slice §5.6). Created up front so the
     * pre-submit cb always has valid handles; zero-set when the gate is off. */
    sr->u_toon_params    = bgfx_create_uniform("u_toonParams",    BGFX_UNIFORM_TYPE_VEC4, 1);
    sr->u_toon_rim_color = bgfx_create_uniform("u_toonRimColor",  BGFX_UNIFORM_TYPE_VEC4, 1);
    sr->u_outline_params = bgfx_create_uniform("u_outlineParams", BGFX_UNIFORM_TYPE_VEC4, 1);
    sr->u_outline_color  = bgfx_create_uniform("u_outlineColor",  BGFX_UNIFORM_TYPE_VEC4, 1);

    /* Per-fragment aerial-perspective fog uniforms (fog_apply.sh). */
    sr->u_fog_params    = bgfx_create_uniform("u_fogParams",   BGFX_UNIFORM_TYPE_VEC4, 1);
    sr->u_fog_color     = bgfx_create_uniform("u_fogColor",    BGFX_UNIFORM_TYPE_VEC4, 1);
    sr->u_fog_color_sun = bgfx_create_uniform("u_fogColorSun", BGFX_UNIFORM_TYPE_VEC4, 1);
    sr->u_fog_height    = bgfx_create_uniform("u_fogHeight",   BGFX_UNIFORM_TYPE_VEC4, 1);

    /* TAA motion-vector pass uniforms (mat4s): prev/cur un-jittered view*proj +
     * the static prev-frame world matrix and the previous skinned bone palette.
     * Created up front so submit-time always has valid handles even when TAA
     * is off (then they're simply never set). */
    sr->u_prevModel    = bgfx_create_uniform("u_prevModel",    BGFX_UNIFORM_TYPE_MAT4, 1);
    sr->u_prevViewProj = bgfx_create_uniform("u_prevViewProj", BGFX_UNIFORM_TYPE_MAT4, 1);
    sr->u_curViewProj  = bgfx_create_uniform("u_curViewProj",  BGFX_UNIFORM_TYPE_MAT4, 1);
    sr->u_prevBones    = bgfx_create_uniform("u_prevBones",    BGFX_UNIFORM_TYPE_MAT4, JCE_MAX_BONES);

    /* GPU crowd instancing (JCE_CROWD_INSTANCE): bone-palette texture handles.
     * Created lazily on first pack; the sampler + params uniforms are made up
     * front so bind-time always has valid handles.  Requires vertex-shader
     * texture sampling (BGFX_CAPS_VERTEX_TEXTURE) — else the feature stays off
     * and the per-character skinned path runs (charter degrade). */
    sr->bone_tex        = (bgfx_texture_handle_t)BGFX_INVALID_HANDLE;
    sr->bone_pack_buf   = NULL;
    sr->prog_pbr_skinned_inst         = (bgfx_program_handle_t)BGFX_INVALID_HANDLE;
    sr->prog_shadow_skinned_inst      = (bgfx_program_handle_t)BGFX_INVALID_HANDLE;
    sr->prog_gbuffer_vel_skinned_inst = (bgfx_program_handle_t)BGFX_INVALID_HANDLE;
    sr->bone_prev_tex                 = (bgfx_texture_handle_t)BGFX_INVALID_HANDLE;
    sr->s_prevBonesTex  = bgfx_create_uniform("s_prevBones",     BGFX_UNIFORM_TYPE_SAMPLER, 1);
    sr->s_bones         = bgfx_create_uniform("s_bones",         BGFX_UNIFORM_TYPE_SAMPLER, 1);
    sr->u_boneTexParams = bgfx_create_uniform("u_boneTexParams", BGFX_UNIFORM_TYPE_VEC4,    1);
    {
        /* The feature needs to SAMPLE an RGBA32F texture in the VERTEX shader
         * (the bone palette).  The comment here used to say a clear
         * BGFX_CAPS_FORMAT_TEXTURE_VERTEX meant "low tier"; it does not.
         * bgfx's OpenGL backend never sets that bit for ANY format, so this
         * read left crowd instancing permanently off on OpenGL and the
         * per-character skinned path running, on hardware that supports it
         * outright. */
        sr->crowd_inst_supported =
            jce_gpu_vertex_fetch_usable(JCE_GPU_VFETCH_FMT_RGBA32F);
    }

    /* Terrain shader bindings (lazy: created here so submit-time has
     * valid handles even when no terrain is bound). */
    sr->u_terrain_params = bgfx_create_uniform("u_terrainParams",
        BGFX_UNIFORM_TYPE_VEC4, 1);
    sr->u_terrain_tile_uv = bgfx_create_uniform("u_terrainTileUV",
        BGFX_UNIFORM_TYPE_VEC4, 1);
    sr->u_weather_surface = bgfx_create_uniform("u_weatherSurface",
                                                BGFX_UNIFORM_TYPE_VEC4, 1);
    sr->s_terrain_ao    = bgfx_create_uniform("s_terrainAO",
                                             BGFX_UNIFORM_TYPE_SAMPLER, 1);
    sr->s_cloud_shadow  = bgfx_create_uniform("s_cloudShadow",
                                               BGFX_UNIFORM_TYPE_SAMPLER, 1);
    sr->u_cloud_shadow  = bgfx_create_uniform("u_cloudShadow",
                                               BGFX_UNIFORM_TYPE_VEC4, 1);
    sr->s_terrain_splat  = bgfx_create_uniform("s_splatMap",
        BGFX_UNIFORM_TYPE_SAMPLER, 1);
    sr->s_terrain_layer1 = bgfx_create_uniform("s_layer1",
        BGFX_UNIFORM_TYPE_SAMPLER, 1);
    sr->s_terrain_layer2 = bgfx_create_uniform("s_layer2",
        BGFX_UNIFORM_TYPE_SAMPLER, 1);
    sr->s_terrain_layer0 = bgfx_create_uniform("s_albedo",
        BGFX_UNIFORM_TYPE_SAMPLER, 1);
    sr->s_terrain_layer3 = bgfx_create_uniform("s_emissive",
        BGFX_UNIFORM_TYPE_SAMPLER, 1);
    for (int ti = 0; ti < 16; ti++)
        sr->terrain_cache[ti].splat_tex.idx = UINT16_MAX;

    LOG_INFO(LOG_TAG, "[init] BRDF LUT");
    {
        JceTexture brdf = jce_ibl_create_brdf_lut(256);
        sr->brdf_lut.idx = brdf.idx;
        LOG_INFO(LOG_TAG, "[init] BRDF LUT done: idx=%u", (unsigned)brdf.idx);
    }
    sr->skybox = NULL;
    sr->ibl_data = NULL;
    sr->skybox_active = false;
    sr->ibl_enabled   = true;   /* default ON (scene settings override per frame) */
    sr->skybox_hdr_path[0] = '\0';

    LOG_INFO(LOG_TAG, "[init] sprite batch + postfx");
    /* Sprite batch. */
    sr->sprite_batch = jce_sprite_batch_create(256);

    /* PostFX pipeline. */
    sr->postfx_pipeline = jce_postfx_create(jce_allocator_default(), 1, 1);
    if (sr->postfx_pipeline) {
        if (!jce_postfx_load_shaders(sr->postfx_pipeline, pak))
            LOG_WARN(LOG_TAG, "postfx shaders failed to load");
    }

    LOG_INFO(LOG_TAG, "[init] render queue");
    LOG_INFO(LOG_TAG, "scene renderer created");
    /* Phase 2: per-frame material registry for queue-based instancing.
     * Queue itself is created lazily on first use to keep the create
     * path lean; render path wires the binder in Phase 3. */
    sr->render_queue = jce_rq_create(4096);
    /* Transparent queue: smaller (transparency is the minority) and never
     * auto-instances so its back-to-front order is preserved exactly. */
    sr->transparent_queue = jce_rq_create(1024);
    if (sr->transparent_queue)
        jce_rq_set_no_batch(sr->transparent_queue, true);
    sr->mat_count = 0;
    sr->frame_view_id = 0;
    sr->frame_shadow_vp_valid = false; sr->frame_shadow_active = false;
    return sr;
}

/* Public accessors so editors/tools can read the live animation state
 * without keeping a second cache of their own. */
struct JceAnimPlayer *jce_scene_renderer_get_anim_player(
    JceSceneRenderer *sr, const char *skeleton_path)
{
    if (!sr || !skeleton_path || !skeleton_path[0]) return NULL;
    /* Players are per-entity now; return the first live instance using this
       path's model (enough for the editor's single progress-bar/timeline view). */
    JceModel *model = NULL;
    for (uint32_t i = 0; i < sr->model_cache_capacity; i++) {
        SrModelCache *e = sr->model_cache[i];
        if (e && strcmp(e->path, skeleton_path) == 0) { model = e->model; break; }
    }
    if (!model) return NULL;
    for (uint32_t i = 0; i < sr->anim_storage.count; i++) {
        SrAnimInstance *a = sr->anim_storage.records[i].value;
        if (a->used && a->model == model && a->player)
            return (struct JceAnimPlayer *)a->player;
    }
    return NULL;
}

struct JceAnimSmBinding *jce_scene_renderer_get_anim_sm(
    JceSceneRenderer *sr, uint32_t entity)
{
    if (!sr) return NULL;
    for (uint32_t i = 0; i < sr->anim_storage.count; i++) {
        SrAnimInstance *a = sr->anim_storage.records[i].value;
        if (a->used && (uint32_t)a->entity == entity)
            return a->sm_binding;
    }
    return NULL;
}

/* Find the cache slot index for `path` (or -1).  Mirrors sr_get_model's probe
 * (break-on-empty) without inserting — used to dedup shared models when summing
 * a roster's residency. */
static int sr_model_cache_slot_of(const JceSceneRenderer *sr, const char *path)
{
    if (!sr || !path || !path[0]) return -1;
    uint32_t h = sr_path_hash(path);
    for (uint32_t probe = 0; probe < sr->model_cache_capacity; probe++) {
        int i = (int)((h + probe) % sr->model_cache_capacity);
        const SrModelCache *e = sr->model_cache[i];
        if (!e) break;
        if (e->path_hash == h && strcmp(e->path, path) == 0) return i;
    }
    return -1;
}

struct JceModel *jce_scene_renderer_get_model(
    JceSceneRenderer *sr, const char *skeleton_path)
{
    int slot = sr_model_cache_slot_of(sr, skeleton_path);
    return slot >= 0 ? sr->model_cache[slot]->model : NULL;
}

void jce_scene_renderer_destroy(JceSceneRenderer *sr)
{
    if (!sr) return;
    sr_model_loading_report(sr, true);
    if (!sr_model_cache_diagnostics_flush(sr, SR_MODEL_DIAGNOSTICS_DESTROY))
        LOG_WARN(LOG_TAG, "model cache diagnostics unpublished owner=%p trace_unavailable=1",
            (void *)sr);
    /* The GPU blendshape module's program, uniforms and per-model device
     * buffers.  HERE and not in jce_renderer_destroy, because it lives in
     * middleware and the renderer may not include middleware -- the layer
     * rule, not a preference.  Before the instance teardown below, which is
     * where the per-instance output buffers go. */
    jce_morph_gpu_shutdown();
    sr_portal_free(sr); sr_probe_set_destroy(sr->lp_set); sr->lp_set = NULL;  /* portal occluders + baked probe set */
    /* Players and file clips retire before their borrowed model skeletons. */
    sr_anim_instances_destroy(sr);

    /* Vegetation resources share the cache eviction/reset owner. */
    for (int i = 0; i < (int)(sizeof sr->foliage_cache / sizeof sr->foliage_cache[0]); i++)
        sr_foliage_slot_free(sr, i);

    /* Meshlet capacity is independent of the vegetation slot count. */
    for (int i = 0; i < (int)(sizeof sr->meshlet_cache / sizeof sr->meshlet_cache[0]); i++) {
        if (!sr->meshlet_cache[i].used) continue;
        bgfx_destroy_indirect_buffer(sr->meshlet_cache[i].indirect);
        for (int mc = 0; mc < JCE_CSM_MAX_CASCADES; ++mc)
            if (sr->meshlet_cache[i].shadow_indirect[mc].idx != UINT16_MAX)
                bgfx_destroy_indirect_buffer(sr->meshlet_cache[i].shadow_indirect[mc]);
        sr->meshlet_cache[i].used = false;
    }

    /* Per-frame per-entity cull cache. */
    JCE_FREE(sr->ecull);        sr->ecull = NULL;
    JCE_FREE(sr->ecull_world);  sr->ecull_world = NULL; sr->ecull_cap = 0;
    JCE_FREE(sr->ecull_light_byte); sr->ecull_light_byte = NULL;
    JCE_FREE(sr->ecull_fast_byte);  sr->ecull_fast_byte = NULL;
    JCE_FREE(sr->sh_res_mesh);  sr->sh_res_mesh = NULL;
    JCE_FREE(sr->sh_res_state); sr->sh_res_state = NULL; sr->sh_res_cap = 0;
    JCE_FREE(sr->shadow_dyn);   sr->shadow_dyn = NULL;
    sr->shadow_dyn_count = sr->shadow_dyn_cap = 0;
    JCE_FREE(sr->pg_idx);       sr->pg_idx = NULL;
    JCE_FREE(sr->pg_cmds);      sr->pg_cmds = NULL; sr->pg_cap = 0;

    /* Per-frame frustum-visibility scratch (large-world heap buffer). */
    JCE_FREE(sr->visible_buf);  sr->visible_buf = NULL; sr->visible_buf_cap = 0;
    JCE_FREE(sr->prim_sort_scratch);
    sr->prim_sort_scratch = NULL; sr->prim_sort_scratch_cap = 0;

    sr_model_deps_destroy(&sr->model_bounds_deps);

    /* Cross-frame persistent static world cache. */
    JCE_FREE(sr->wcache);       sr->wcache = NULL;
    sr->wcache_cap = 0; sr->wcache_count = 0;

    /* Persistent focus-cull world-AABB cache. */
    JCE_FREE(sr->focus_aabb);   sr->focus_aabb = NULL;
    sr->focus_aabb_cap = 0; sr->focus_aabb_count = 0;

    /* Per-entity LOD hysteresis state (P1 #6). */
    JCE_FREE(sr->lod_state);    sr->lod_state = NULL;
    sr->lod_state_cap = 0; sr->lod_state_count = 0;

    /* LODGroup membership cache (indices into the ecull list). */
    JCE_FREE(sr->lod_members);  sr->lod_members = NULL;
    sr->lod_member_cap = 0; sr->lod_member_count = 0;
    sr->lod_member_list_gen = 0; sr->lod_member_epoch = 0;


    /* Per-entity streaming cross-fade state (Direction B). */
    JCE_FREE(sr->fade_state);   sr->fade_state = NULL;
    sr->fade_state_cap = 0; sr->fade_state_count = 0;

    /* Color-pass GPU-instancing batch buffers. */
    JCE_FREE(sr->inst_batch);   sr->inst_batch = NULL;   sr->inst_batch_cap = 0;
    JCE_FREE(sr->sh_batch);     sr->sh_batch = NULL;     sr->sh_batch_cap = 0;
    JCE_FREE(sr->inst_gather);  sr->inst_gather = NULL;  sr->inst_gather_cap = 0;
    JCE_FREE(sr->inst_tint_gather); sr->inst_tint_gather = NULL; sr->inst_tint_gather_cap = 0;
    JCE_FREE(sr->prim_inst);    sr->prim_inst = NULL;    sr->prim_inst_cap = 0;
    JCE_FREE(sr->prim_order);   sr->prim_order = NULL;   sr->prim_order_cap = 0;
    if (sr->tex_arrays) {
        for (uint32_t i = 0; i < sr->tex_arrays_count; i++)
            if (sr->tex_arrays[i].used && BGFX_HANDLE_IS_VALID(sr->tex_arrays[i].array_tex))
                bgfx_destroy_texture(sr->tex_arrays[i].array_tex);
    }
    JCE_FREE(sr->tex_inst);     sr->tex_inst = NULL;     sr->tex_inst_cap = 0;
    JCE_FREE(sr->tex_order);    sr->tex_order = NULL;    sr->tex_order_cap = 0;
    JCE_FREE(sr->tex_arrays);   sr->tex_arrays = NULL;   sr->tex_arrays_cap = 0;
    sr->tex_arrays_count = 0;

    /* Octahedral impostor per-atlas card accumulators (P2 #10).  The atlas
     * textures themselves are owned by the texture cache / editor callback. */
    for (int i = 0; i < SR_IMPOSTOR_CACHE_MAX; i++) {
        if (sr->impostor_batch[i].insts) {
            JCE_FREE(sr->impostor_batch[i].insts);
            sr->impostor_batch[i].insts = NULL;
            sr->impostor_batch[i].cap = 0;
        }
    }
    sr->impostor_batch_count = 0;
    sr->impostor_cache_count = 0;

    /* GPU-driven rendering (roadmap #18): destroy the GPUScene helper (owns its
     * compute program + persistent GPU buffers) + the per-flush record scratch. */
    if (sr->gpu_scene) { jce_gpu_scene_destroy(sr->gpu_scene); sr->gpu_scene = NULL; }
    for (uint32_t _c = 0; _c < JCE_CSM_MAX_CASCADES; _c++) {
        if (sr->gpu_shadow_scene[_c]) {
            jce_gpu_scene_destroy(sr->gpu_shadow_scene[_c]);
            sr->gpu_shadow_scene[_c] = NULL;
        }
    }
    JCE_FREE(sr->gpu_rec);      sr->gpu_rec = NULL;      sr->gpu_rec_cap = 0;
    JCE_FREE(sr->gpu_index_counts);
    sr->gpu_index_counts = NULL;
    sr->gpu_index_counts_cap = 0;
    JCE_FREE(sr->gpu_draw);     sr->gpu_draw = NULL;     sr->gpu_draw_cap = 0;
    JCE_FREE(sr->gpu_sh_draw);  sr->gpu_sh_draw = NULL;  sr->gpu_sh_draw_cap = 0;

    /* 2D sprite-animator instances (own their sheet + player). */
    for (int i = 0; i < SR_SPRITE_ANIM_MAX; i++) {
        SrSpriteAnim *s = &sr->sprite_anim[i];
        if (s->player) { jce_sprite_player_destroy(s->player); s->player = NULL; }
        if (s->sheet)  { jce_sprite_sheet_destroy(s->sheet);   s->sheet  = NULL; }
        s->used = false;
    }

    /* Model cache. Cancel structured decodes before releasing their jobs. */
    for (uint32_t i = 0; i < sr->model_cache_capacity; i++) {
        SrModelCache *e = sr->model_cache[i];
        if (!e) continue;
        if (e->pending) {
            sr_async_task_cancel_and_release(&e->task);
            sr_model_job_destroy(e->job);
            e->job = NULL;
            e->pending = false;
        }
        if (e->model)  jce_model_destroy(e->model);
        if (e->batch_members) { JCE_FREE(e->batch_members);
                                e->batch_members = NULL;
                                e->batch_member_count = 0;
                                e->batch_probed = false; }
        JCE_FREE(e);
        sr->model_cache[i] = NULL;
    }
    JCE_FREE(sr->model_cache);
    sr->model_cache = NULL;
    sr->model_cache_capacity = sr->model_cache_used = 0;
    sr->model_lookup_hint = NULL;
    while (sr->generated_models) {
        struct SrGeneratedModelSource *source = sr->generated_models;
        sr->generated_models = source->next;
        JCE_FREE(source);
    }
    sr->generated_model_count = 0;
    sr->model_inflight = 0;

    /* This cache owns runtime uploads; callback-provided textures bypass it
     * and remain borrowed. Cancel pending CPU jobs before releasing uploads. */
    for (int i = 0; i < sr->tex_cache_count; i++) {
        if (sr->tex_cache[i].pending) {
            struct SrTexJob *j = sr->tex_cache[i].job;
            sr_async_task_cancel_and_release(&sr->tex_cache[i].task);
            sr_tex_job_destroy(j);
        }
        if (sr->tex_cache[i].used && jce_texture_valid(sr->tex_cache[i].tex))
            jce_texture_destroy(sr->tex_cache[i].tex);
        sr->tex_cache[i].tex = (JceTexture){ UINT16_MAX };
        sr->tex_cache[i].used = false;
        sr->tex_cache[i].job = NULL;
        sr->tex_cache[i].task = NULL;
        sr->tex_cache[i].pending = false;
    }
    sr->tex_cache_count = 0;
    memset(sr->tex_hash, 0, sizeof(sr->tex_hash));
    sr->tex_inflight = 0;

    /* Shader Graph custom-program cache: lookup-only.  The programs are
     * owned by the process-wide cache in jce_pbr_material.c (freed by
     * jce_pbr_material_shutdown during renderer teardown), so we only drop
     * our references here — no destroy, to avoid a double-free. */
    sr->prog_cache_count = 0;

    if (sr->cube_mesh)     jce_mesh_destroy(sr->cube_mesh);
    if (sr->plane_mesh)    jce_mesh_destroy(sr->plane_mesh);
    if (sr->sphere_mesh)   jce_mesh_destroy(sr->sphere_mesh);
    if (sr->capsule_mesh)  jce_mesh_destroy(sr->capsule_mesh);
    if (sr->cylinder_mesh) jce_mesh_destroy(sr->cylinder_mesh);

    /* Terrain cache. */
    for (int i = 0; i < 16; i++) {
        if (!sr->terrain_cache[i].used) continue;
        /* The JceTerrain is borrowed from the scene's terrain cache. */
        sr_terrain_slot_free(sr, i);
    }
    sr_terrain_material_cache_destroy(sr);
    /* Tilemap cache (chunk VBs + CPU assets) + shared IB/sampler. */
    for (int i = 0; i < SR_TILEMAP_SLOT_MAX; i++)
        sr_tilemap_free_slot(sr, i);
    if (BGFX_HANDLE_IS_VALID(sr->tilemap_shared_ib))
        bgfx_destroy_index_buffer(sr->tilemap_shared_ib);
    if (BGFX_HANDLE_IS_VALID(sr->tilemap_s_tex))
        bgfx_destroy_uniform(sr->tilemap_s_tex);

    sr_water_destroy(sr);

    sr_toon_hair_destroy(sr);
    sr_cloud_temporal_destroy(sr);

    /* Grass Field cache + program + uniforms. */
    for (int i = 0; i < 16; ++i) sr_grass_slot_free(sr, i);
    if (sr->grass_blade) jce_mesh_destroy(sr->grass_blade);
    if (BGFX_HANDLE_IS_VALID(sr->prog_grass))
        jce_shader_program_destroy((JceShaderHandle){sr->prog_grass.idx});
    if (BGFX_HANDLE_IS_VALID(sr->prog_grass_shadow))
        jce_shader_program_destroy((JceShaderHandle){sr->prog_grass_shadow.idx});
    if (BGFX_HANDLE_IS_VALID(sr->u_grass_time))    bgfx_destroy_uniform(sr->u_grass_time);
    if (BGFX_HANDLE_IS_VALID(sr->u_grass_wind))    bgfx_destroy_uniform(sr->u_grass_wind);
    if (BGFX_HANDLE_IS_VALID(sr->u_grass_color))   bgfx_destroy_uniform(sr->u_grass_color);
    if (BGFX_HANDLE_IS_VALID(sr->u_grass_fade))    bgfx_destroy_uniform(sr->u_grass_fade);
    if (BGFX_HANDLE_IS_VALID(sr->u_grass_camera)) bgfx_destroy_uniform(sr->u_grass_camera);

    /* Foliage clusters (lazy-created; mirror grass teardown). */
    if (sr->fcluster_quad) jce_mesh_destroy(sr->fcluster_quad);
    if (sr->fcluster_shadow_sphere) jce_mesh_destroy(sr->fcluster_shadow_sphere);
    if (BGFX_HANDLE_IS_VALID(sr->prog_fcluster))    bgfx_destroy_program(sr->prog_fcluster);
    if (BGFX_HANDLE_IS_VALID(sr->prog_fcluster_shadow)) bgfx_destroy_program(sr->prog_fcluster_shadow);
    if (BGFX_HANDLE_IS_VALID(sr->u_foliage_time))   bgfx_destroy_uniform(sr->u_foliage_time);
    if (BGFX_HANDLE_IS_VALID(sr->u_foliage_colors)) bgfx_destroy_uniform(sr->u_foliage_colors);
    if (BGFX_HANDLE_IS_VALID(sr->u_foliage_light))  bgfx_destroy_uniform(sr->u_foliage_light);
    if (BGFX_HANDLE_IS_VALID(sr->s_foliage_alpha))  bgfx_destroy_uniform(sr->s_foliage_alpha);
    if (BGFX_HANDLE_IS_VALID(sr->u_foliage_hashed_alpha)) bgfx_destroy_uniform(sr->u_foliage_hashed_alpha);
    for (int i = 0; i < (int)(sizeof sr->fcluster_cache /
                              sizeof sr->fcluster_cache[0]); i++) {
        jce_mesh_destroy(sr->fcluster_cache[i].expanded_mesh);
        JCE_FREE(sr->fcluster_cache[i].inst);
    }

    /* Streaming LOD cross-fade uniform (Direction B; created lazily). */
    if (BGFX_HANDLE_IS_VALID(sr->u_lod_fade))      bgfx_destroy_uniform(sr->u_lod_fade);

    if (BGFX_HANDLE_IS_VALID(sr->u_terrain_params)) bgfx_destroy_uniform(sr->u_terrain_params);
    if (BGFX_HANDLE_IS_VALID(sr->u_terrain_tile_uv)) bgfx_destroy_uniform(sr->u_terrain_tile_uv);
    if (BGFX_HANDLE_IS_VALID(sr->u_weather_surface)) bgfx_destroy_uniform(sr->u_weather_surface);
    if (BGFX_HANDLE_IS_VALID(sr->s_terrain_ao))    bgfx_destroy_uniform(sr->s_terrain_ao);
    if (BGFX_HANDLE_IS_VALID(sr->s_cloud_shadow))  bgfx_destroy_uniform(sr->s_cloud_shadow);
    if (BGFX_HANDLE_IS_VALID(sr->u_cloud_shadow))  bgfx_destroy_uniform(sr->u_cloud_shadow);
    if (BGFX_HANDLE_IS_VALID(sr->s_terrain_splat))  bgfx_destroy_uniform(sr->s_terrain_splat);
    if (BGFX_HANDLE_IS_VALID(sr->s_terrain_layer1)) bgfx_destroy_uniform(sr->s_terrain_layer1);
    if (BGFX_HANDLE_IS_VALID(sr->s_terrain_layer2)) bgfx_destroy_uniform(sr->s_terrain_layer2);
    if (BGFX_HANDLE_IS_VALID(sr->s_terrain_layer0)) bgfx_destroy_uniform(sr->s_terrain_layer0);
    if (BGFX_HANDLE_IS_VALID(sr->s_terrain_layer3)) bgfx_destroy_uniform(sr->s_terrain_layer3);
    if (BGFX_HANDLE_IS_VALID(sr->white_tex))      bgfx_destroy_texture(sr->white_tex);
    if (BGFX_HANDLE_IS_VALID(sr->checker_tex))    bgfx_destroy_texture(sr->checker_tex);
    if (BGFX_HANDLE_IS_VALID(sr->dummy_cube))     bgfx_destroy_texture(sr->dummy_cube);
    sr_cloud_atlas_shutdown(sr);
    if (BGFX_HANDLE_IS_VALID(sr->prog_sky))       bgfx_destroy_program(sr->prog_sky);
    if (BGFX_HANDLE_IS_VALID(sr->prog_sky_physical_compat))
        bgfx_destroy_program(sr->prog_sky_physical_compat);
    if (BGFX_HANDLE_IS_VALID(sr->u_sky_colors))   bgfx_destroy_uniform(sr->u_sky_colors);
    if (BGFX_HANDLE_IS_VALID(sr->u_sky_params))   bgfx_destroy_uniform(sr->u_sky_params);
    if (BGFX_HANDLE_IS_VALID(sr->u_sky_stylise))
        bgfx_destroy_uniform(sr->u_sky_stylise);
    if (BGFX_HANDLE_IS_VALID(sr->u_sky_tint_shadow))
        bgfx_destroy_uniform(sr->u_sky_tint_shadow);
    if (BGFX_HANDLE_IS_VALID(sr->u_sky_tint_mid))
        bgfx_destroy_uniform(sr->u_sky_tint_mid);
    if (BGFX_HANDLE_IS_VALID(sr->u_sky_tint_high))
        bgfx_destroy_uniform(sr->u_sky_tint_high);
    if (BGFX_HANDLE_IS_VALID(sr->u_sky_equirect)) bgfx_destroy_uniform(sr->u_sky_equirect);
    if (BGFX_HANDLE_IS_VALID(sr->u_sky_cloud_resolved))
        bgfx_destroy_uniform(sr->u_sky_cloud_resolved);
    if (BGFX_HANDLE_IS_VALID(sr->u_sky_transmittance))
        bgfx_destroy_uniform(sr->u_sky_transmittance);
    if (BGFX_HANDLE_IS_VALID(sr->sky_transmittance_tex))
        bgfx_destroy_texture(sr->sky_transmittance_tex);
    if (BGFX_HANDLE_IS_VALID(sr->u_sky_multiscatter))
        bgfx_destroy_uniform(sr->u_sky_multiscatter);
    if (BGFX_HANDLE_IS_VALID(sr->sky_multiscatter_tex))
        bgfx_destroy_texture(sr->sky_multiscatter_tex);
    if (BGFX_HANDLE_IS_VALID(sr->u_sky_clouds))   bgfx_destroy_uniform(sr->u_sky_clouds);
    if (BGFX_HANDLE_IS_VALID(sr->u_cloud_params)) bgfx_destroy_uniform(sr->u_cloud_params);
    if (BGFX_HANDLE_IS_VALID(sr->u_cloud_atlas))  bgfx_destroy_uniform(sr->u_cloud_atlas);
    if (BGFX_HANDLE_IS_VALID(sr->u_cloud_quality))
        bgfx_destroy_uniform(sr->u_cloud_quality);
    if (BGFX_HANDLE_IS_VALID(sr->u_cloud_period))
        bgfx_destroy_uniform(sr->u_cloud_period);
    if (BGFX_HANDLE_IS_VALID(sr->cloud_atlas_tex))
        bgfx_destroy_texture(sr->cloud_atlas_tex);
    if (BGFX_HANDLE_IS_VALID(sr->cloud_detail_tex)) bgfx_destroy_texture(sr->cloud_detail_tex);
    if (BGFX_HANDLE_IS_VALID(sr->u_cloud_detail)) bgfx_destroy_uniform(sr->u_cloud_detail);
    if (BGFX_HANDLE_IS_VALID(sr->u_cloud_shape)) bgfx_destroy_uniform(sr->u_cloud_shape);
    if (BGFX_HANDLE_IS_VALID(sr->u_sky_perez))    bgfx_destroy_uniform(sr->u_sky_perez);
    if (BGFX_HANDLE_IS_VALID(sr->u_sky_zenith))   bgfx_destroy_uniform(sr->u_sky_zenith);
    if (BGFX_HANDLE_IS_VALID(sr->u_sky_sun_dir))  bgfx_destroy_uniform(sr->u_sky_sun_dir);
    if (BGFX_HANDLE_IS_VALID(sr->u_sky_moon_dir_phase)) bgfx_destroy_uniform(sr->u_sky_moon_dir_phase);
    if (BGFX_HANDLE_IS_VALID(sr->u_sky_celestial)) bgfx_destroy_uniform(sr->u_sky_celestial);
    if (BGFX_HANDLE_IS_VALID(sr->u_sky_night_style)) bgfx_destroy_uniform(sr->u_sky_night_style);
    if (BGFX_HANDLE_IS_VALID(sr->u_sky_dome_mid))     bgfx_destroy_uniform(sr->u_sky_dome_mid);
    if (BGFX_HANDLE_IS_VALID(sr->u_sky_dome_glow))    bgfx_destroy_uniform(sr->u_sky_dome_glow);
    if (BGFX_HANDLE_IS_VALID(sr->u_sky_dome_sun))     bgfx_destroy_uniform(sr->u_sky_dome_sun);
    if (BGFX_HANDLE_IS_VALID(sr->u_sky_dome_sun_col)) bgfx_destroy_uniform(sr->u_sky_dome_sun_col);
    if (BGFX_HANDLE_IS_VALID(sr->u_sky_dome_ray))     bgfx_destroy_uniform(sr->u_sky_dome_ray);
    if (BGFX_HANDLE_IS_VALID(sr->u_light_dir))    bgfx_destroy_uniform(sr->u_light_dir);
    if (BGFX_HANDLE_IS_VALID(sr->u_light_color))  bgfx_destroy_uniform(sr->u_light_color);

    sr_destroy_shadow_targets(sr);
    if (BGFX_HANDLE_IS_VALID(sr->u_shadowMap)) bgfx_destroy_uniform(sr->u_shadowMap);
    if (BGFX_HANDLE_IS_VALID(sr->u_shadowVP))  bgfx_destroy_uniform(sr->u_shadowVP);
    if (BGFX_HANDLE_IS_VALID(sr->u_local_shadow_map))    bgfx_destroy_uniform(sr->u_local_shadow_map);
    if (BGFX_HANDLE_IS_VALID(sr->u_local_shadow_vp))     bgfx_destroy_uniform(sr->u_local_shadow_vp);
    if (BGFX_HANDLE_IS_VALID(sr->u_local_shadow_params)) bgfx_destroy_uniform(sr->u_local_shadow_params);
    if (BGFX_HANDLE_IS_VALID(sr->u_local_shadow_bias))   bgfx_destroy_uniform(sr->u_local_shadow_bias);
    if (BGFX_HANDLE_IS_VALID(sr->u_spot_shadow_slot))    bgfx_destroy_uniform(sr->u_spot_shadow_slot);
    if (BGFX_HANDLE_IS_VALID(sr->u_point_shadow_slot))   bgfx_destroy_uniform(sr->u_point_shadow_slot);
    if (BGFX_HANDLE_IS_VALID(sr->u_point_cube_vp))       bgfx_destroy_uniform(sr->u_point_cube_vp);
    if (BGFX_HANDLE_IS_VALID(sr->u_point_cube_receiver)) bgfx_destroy_uniform(sr->u_point_cube_receiver);
    if (BGFX_HANDLE_IS_VALID(sr->u_point_cube_base_slot)) bgfx_destroy_uniform(sr->u_point_cube_base_slot);

    for (uint32_t i = 0; i < JCE_CSM_MAX_CASCADES; i++) {
        if (BGFX_HANDLE_IS_VALID(sr->u_csm_samplers[i]))
            bgfx_destroy_uniform(sr->u_csm_samplers[i]);
    }
    if (BGFX_HANDLE_IS_VALID(sr->u_csm_vp))         bgfx_destroy_uniform(sr->u_csm_vp);
    if (BGFX_HANDLE_IS_VALID(sr->u_csm_splits))     bgfx_destroy_uniform(sr->u_csm_splits);
    if (BGFX_HANDLE_IS_VALID(sr->u_csm_params))     bgfx_destroy_uniform(sr->u_csm_params);
    if (BGFX_HANDLE_IS_VALID(sr->u_csm_dyn_params)) bgfx_destroy_uniform(sr->u_csm_dyn_params);
    if (BGFX_HANDLE_IS_VALID(sr->u_csm_bias_scales))bgfx_destroy_uniform(sr->u_csm_bias_scales);
    if (BGFX_HANDLE_IS_VALID(sr->u_csm_penumbra))   bgfx_destroy_uniform(sr->u_csm_penumbra);
    if (BGFX_HANDLE_IS_VALID(sr->u_shadow_quality)) bgfx_destroy_uniform(sr->u_shadow_quality);

    if (sr->light_env) jce_light_env_destroy(sr->light_env);
    sr_forwardplus_storage_destroy(&sr->fp_storage, NULL);
    /* Join any in-flight async IBL bake before tearing down (the worker uses a
     * private pixel copy, so the skybox below is safe to destroy regardless). */
    sr_async_task_cancel_and_release(&sr->ibl_task);
    if (sr->ibl_job) {
        JCE_FREE(sr->ibl_job->pixels);
        if (sr->ibl_job->result) jce_ibl_cpu_free(sr->ibl_job->result);
        JCE_FREE(sr->ibl_job);
        sr->ibl_job = NULL;
    }
    if (sr->ibl_data)  jce_ibl_destroy(sr->ibl_data);
    if (sr->skybox)    jce_skybox_destroy(sr->skybox);
    if (sr->vfog)      jce_volumetric_fog_destroy(sr->vfog);
    if (sr->underwater) jce_underwater_destroy(sr->underwater);
    if (BGFX_HANDLE_IS_VALID(sr->cloud_shadow_tex))
        bgfx_destroy_texture(sr->cloud_shadow_tex);
    JCE_FREE(sr->cloud_shadow_map);
    JCE_FREE(sr->cloud_shadow_back);
    JCE_FREE(sr->cloud_shadow_bytes);
    if (sr->ssao)      jce_ssao_destroy(sr->ssao);
    if (sr->ssr)       jce_ssr_destroy(sr->ssr);
    sr_ssgi_release(sr);
    if (sr->planar)    jce_planar_reflection_destroy(sr->planar);
    if (BGFX_HANDLE_IS_VALID(sr->prog_gbuffer)) bgfx_destroy_program(sr->prog_gbuffer);
    if (BGFX_HANDLE_IS_VALID(sr->prog_gbuffer_skinned)) bgfx_destroy_program(sr->prog_gbuffer_skinned);
    if (BGFX_HANDLE_IS_VALID(sr->prog_gbuffer_vel)) bgfx_destroy_program(sr->prog_gbuffer_vel);
    if (BGFX_HANDLE_IS_VALID(sr->prog_gbuffer_vel_skinned)) bgfx_destroy_program(sr->prog_gbuffer_vel_skinned);
    sr_velocity_inst_release(sr);
    if (BGFX_HANDLE_IS_VALID(sr->u_ssao_params))
        bgfx_destroy_uniform(sr->u_ssao_params);
    if (BGFX_HANDLE_IS_VALID(sr->u_gbuffer_mat))
        bgfx_destroy_uniform(sr->u_gbuffer_mat);
    if (BGFX_HANDLE_IS_VALID(sr->u_gbuffer_albedo))
        bgfx_destroy_uniform(sr->u_gbuffer_albedo);
    if (BGFX_HANDLE_IS_VALID(sr->u_prevModel))    bgfx_destroy_uniform(sr->u_prevModel);
    if (BGFX_HANDLE_IS_VALID(sr->u_prevViewProj)) bgfx_destroy_uniform(sr->u_prevViewProj);
    if (BGFX_HANDLE_IS_VALID(sr->u_curViewProj))  bgfx_destroy_uniform(sr->u_curViewProj);
    if (BGFX_HANDLE_IS_VALID(sr->u_prevBones))    bgfx_destroy_uniform(sr->u_prevBones);
    /* GPU crowd instancing resources. */
    if (BGFX_HANDLE_IS_VALID(sr->bone_tex))       bgfx_destroy_texture(sr->bone_tex);
    if (BGFX_HANDLE_IS_VALID(sr->s_bones))        bgfx_destroy_uniform(sr->s_bones);
    if (BGFX_HANDLE_IS_VALID(sr->u_boneTexParams)) bgfx_destroy_uniform(sr->u_boneTexParams);
    if (BGFX_HANDLE_IS_VALID(sr->prog_pbr_skinned_inst))
        jce_shader_program_destroy((JceShaderHandle){sr->prog_pbr_skinned_inst.idx});
    if (BGFX_HANDLE_IS_VALID(sr->prog_shadow_skinned_inst)) bgfx_destroy_program(sr->prog_shadow_skinned_inst);
    if (BGFX_HANDLE_IS_VALID(sr->prog_gbuffer_vel_skinned_inst)) bgfx_destroy_program(sr->prog_gbuffer_vel_skinned_inst);
    if (BGFX_HANDLE_IS_VALID(sr->bone_prev_tex))  bgfx_destroy_texture(sr->bone_prev_tex);
    if (BGFX_HANDLE_IS_VALID(sr->s_prevBonesTex)) bgfx_destroy_uniform(sr->s_prevBonesTex);
    JCE_FREE(sr->bone_pack_buf); sr->bone_pack_buf = NULL;
    for (int _ci = 0; _ci < SR_CROWD_MAX_GROUPS; _ci++) {
        JCE_FREE(sr->crowd_groups[_ci].bases);    sr->crowd_groups[_ci].bases    = NULL;
        JCE_FREE(sr->crowd_groups[_ci].worlds);   sr->crowd_groups[_ci].worlds   = NULL;
        JCE_FREE(sr->bp_groups[_ci].worlds);      sr->bp_groups[_ci].worlds      = NULL;
        JCE_FREE(sr->bp_sh_groups[_ci].worlds);   sr->bp_sh_groups[_ci].worlds   = NULL;
        JCE_FREE(sr->crowd_sh_groups[_ci].bases); sr->crowd_sh_groups[_ci].bases = NULL;
        JCE_FREE(sr->crowd_sh_groups[_ci].worlds); sr->crowd_sh_groups[_ci].worlds = NULL;
        JCE_FREE(sr->crowd_vel_groups[_ci].bases);  sr->crowd_vel_groups[_ci].bases  = NULL;
        JCE_FREE(sr->crowd_vel_groups[_ci].worlds); sr->crowd_vel_groups[_ci].worlds = NULL;
    }
    sr_release_prepass_targets(sr, SR_PREPASS_TARGET_DESTROY);

    /* Weather / decals (P2-weather-decals-tod). */
    if (sr->weather)         jce_weather_destroy(sr->weather);
    if (sr->decals)          jce_decals_destroy(sr->decals);
    if (sr->decals_authored) jce_decals_destroy(sr->decals_authored);

    if (BGFX_HANDLE_IS_VALID(sr->cpu_particle_count_tex))
        bgfx_destroy_texture(sr->cpu_particle_count_tex);
    if (BGFX_HANDLE_IS_VALID(sr->cpu_particle_drawn_tex))
        bgfx_destroy_texture(sr->cpu_particle_drawn_tex);
    /* CPU sprite resources belong to this renderer, including partial init. */
    if (BGFX_HANDLE_IS_VALID(sr->prog_particle_sprite))
        jce_shader_program_destroy((JceShaderHandle){sr->prog_particle_sprite.idx});
    if (BGFX_HANDLE_IS_VALID(sr->particle_quad_vb))
        bgfx_destroy_vertex_buffer(sr->particle_quad_vb);
    if (BGFX_HANDLE_IS_VALID(sr->particle_quad_ib))
        bgfx_destroy_index_buffer(sr->particle_quad_ib);
    if (BGFX_HANDLE_IS_VALID(sr->u_particle_misc))
        bgfx_destroy_uniform(sr->u_particle_misc);
    if (BGFX_HANDLE_IS_VALID(sr->u_particle_soft))
        bgfx_destroy_uniform(sr->u_particle_soft);
    if (BGFX_HANDLE_IS_VALID(sr->s_particle_scene_depth))
        bgfx_destroy_uniform(sr->s_particle_scene_depth);
    /* GPU particle pools (one per GPU-flagged emitter). */
    for (int i = 0; i < SR_GPU_PARTICLE_MAX; i++) {
        if (sr->gpu_particles[i].sys)
            jce_gpu_particles_destroy(sr->gpu_particles[i].sys);
        sr->gpu_particles[i].sys  = NULL;
        sr->gpu_particles[i].used = false;
    }

    if (BGFX_HANDLE_IS_VALID(sr->brdf_lut))         bgfx_destroy_texture(sr->brdf_lut);
    if (BGFX_HANDLE_IS_VALID(sr->u_ibl_irradiance)) bgfx_destroy_uniform(sr->u_ibl_irradiance);
    if (BGFX_HANDLE_IS_VALID(sr->u_ibl_prefilter))  bgfx_destroy_uniform(sr->u_ibl_prefilter);
    if (BGFX_HANDLE_IS_VALID(sr->u_ibl_brdf_lut))   bgfx_destroy_uniform(sr->u_ibl_brdf_lut);
    if (BGFX_HANDLE_IS_VALID(sr->u_ibl_params))     bgfx_destroy_uniform(sr->u_ibl_params);
    if (BGFX_HANDLE_IS_VALID(sr->u_gi_probe_box))   bgfx_destroy_uniform(sr->u_gi_probe_box);
    if (sr->gi_dyn) { jce_gi_probes_destroy(sr->gi_dyn); sr->gi_dyn = NULL; }
    if (BGFX_HANDLE_IS_VALID(sr->u_sh9))            bgfx_destroy_uniform(sr->u_sh9);
    if (BGFX_HANDLE_IS_VALID(sr->u_gi_params))      bgfx_destroy_uniform(sr->u_gi_params);
    if (BGFX_HANDLE_IS_VALID(sr->u_look_wrap))        bgfx_destroy_uniform(sr->u_look_wrap);
    if (BGFX_HANDLE_IS_VALID(sr->u_look_rim))         bgfx_destroy_uniform(sr->u_look_rim);
    if (BGFX_HANDLE_IS_VALID(sr->u_look_hemi_ground)) bgfx_destroy_uniform(sr->u_look_hemi_ground);
    if (BGFX_HANDLE_IS_VALID(sr->u_fog_params))    bgfx_destroy_uniform(sr->u_fog_params);
    if (BGFX_HANDLE_IS_VALID(sr->u_fog_color))     bgfx_destroy_uniform(sr->u_fog_color);
    if (BGFX_HANDLE_IS_VALID(sr->u_fog_color_sun)) bgfx_destroy_uniform(sr->u_fog_color_sun);
    if (BGFX_HANDLE_IS_VALID(sr->u_fog_height))    bgfx_destroy_uniform(sr->u_fog_height);

    /* Release baked reflection-probe cubemaps loaded this session. */
    for (int i = 0; i < sr->rprobe_cache_count; i++) {
        if (BGFX_HANDLE_IS_VALID(sr->rprobe_cache[i].spec))
            bgfx_destroy_texture(sr->rprobe_cache[i].spec);
        if (BGFX_HANDLE_IS_VALID(sr->rprobe_cache[i].irr))
            bgfx_destroy_texture(sr->rprobe_cache[i].irr);
    }

    if (sr->sprite_batch)    jce_sprite_batch_destroy(sr->sprite_batch);
    /* Destroy the held 3D LUT texture before tearing down the pipeline. */
    if (sr->postfx_pipeline) {
        JceTexture lut; int ln; float ls;
        jce_postfx_get_lut(sr->postfx_pipeline, &lut, &ln, &ls);
        if (jce_texture_valid(lut))
            jce_texture_destroy(lut);
    }
    if (sr->postfx_pipeline) jce_postfx_destroy(sr->postfx_pipeline);

    if (sr->cull_space) jce_space_destroy(sr->cull_space);
    if (sr->cull_aabbs) JCE_FREE(sr->cull_aabbs);
    if (sr->cull_prep)  JCE_FREE(sr->cull_prep);
    if (sr->ecull_miss)        JCE_FREE(sr->ecull_miss);
    if (sr->ecull_miss_counts) JCE_FREE(sr->ecull_miss_counts);
    if (sr->ecull_key_parts)   JCE_FREE(sr->ecull_key_parts);
    if (sr->eidx)              JCE_FREE(sr->eidx);
    if (sr->cull_map)     JCE_FREE(sr->cull_map);
    if (sr->cull_hit_buf) JCE_FREE(sr->cull_hit_buf);
    if (sr->shadow_space) jce_space_destroy(sr->shadow_space);
    if (sr->shadow_noaabb) JCE_FREE(sr->shadow_noaabb);
    if (sr->shadow_query)  JCE_FREE(sr->shadow_query);
    sr_depth_prepass_queue_release(sr);
    if (sr->render_queue) jce_rq_destroy(sr->render_queue);
    if (sr->transparent_queue) jce_rq_destroy(sr->transparent_queue);
    JCE_FREE(sr->transparent_glb_draws);
    if (sr->prev_xform) JCE_FREE(sr->prev_xform);

    sr_fullscreen_effect_destroy_all(sr);

    JCE_FREE(sr);
}

/* ── Parallel ecull build (slice 5) ─────────────────────────────────────
 * Chunk size doubles as the per-chunk miss-segment stride, so it must stay a
 * compile-time constant shared by the dispatch and the merge. */
#define SR_ECULL_PAR_CHUNK 4096u

/* Nonzero frame perturbation for the full-mode dynamic-caster key. */
static uint64_t sr_ecull_mix64(uint64_t x)
{
    x ^= x >> 30; x *= 0xbf58476d1ce4e5b9ull;
    x ^= x >> 27; x *= 0x94d049bb133111ebull;
    x ^= x >> 31; return x;
}

/* wcache-hit fast path: copy the cached entry into ecull[eci].  Fix#1
 * (rank-1): reuse the cached render-kind classification instead of re-running
 * ~16 ECS has_* probes.  render_kind / kc_has_light are epoch-safe
 * (component-presence-derived); only kc_enabled (an EditorMeta value) can flip
 * without an epoch bump, so re-check it cheaply and reclassify just on the
 * rare toggle. */
static void sr_ecull_copy_hit(JceSceneRenderer *sr, JceScene *scene,
                              JceEntity e, int eci, SrWorldCacheEntry *hit)
{
    sr->ecull_world[eci]        = hit->world;
    sr->ecull[eci].world_valid  = hit->world_valid;
    sr->ecull[eci].wmin         = hit->wmin;
    sr->ecull[eci].wmax         = hit->wmax;
    sr->ecull[eci].has_aabb     = hit->has_aabb;
    sr->ecull[eci].casts_shadow = hit->casts_shadow;
    sr->ecull[eci].is_dyn_caster = false;   /* wcache hits are static-only */
    sr->ecull[eci].transform_dynamic = false;
    if (sr->kindcache_on) {
        /* Slice 2 (DOTS floor): while the scene-wide enable_gen is unchanged
         * no EditorMeta.enabled flag anywhere has flipped (the editor's single
         * enable entry bumps it), so trust the cached kc_enabled and skip the
         * per-entity EditorMeta probe.  It is the most expensive op left on the
         * steady-state hit path because it runs per entity, NOT because it is
         * an "above-HI flecs hashmap lookup" as this used to say: JceEditorMeta
         * is registration #28 and sits well below FLECS_HI_COMPONENT_ID, so the
         * lookup is the inline component_map array path.
         * A flip bumps the gen => that frame re-checks every hit entity
         * (exactly today's behaviour) and re-latches. */
        bool now_en = sr->ecull_trust_enable
                          ? hit->kc_enabled
                          : entity_enabled(scene, e);
        if (now_en == hit->kc_enabled) {
            sr->ecull[eci].render_kind  = hit->render_kind;
            sr->ecull[eci].kc_enabled   = hit->kc_enabled;
            sr->ecull[eci].kc_has_light = hit->kc_has_light;
            sr->ecull[eci].parallel_eligible = hit->parallel_eligible;
        } else {
            sr_classify_entity(scene, e, &sr->ecull[eci]);
            hit->render_kind  = sr->ecull[eci].render_kind;
            hit->parallel_eligible = sr->ecull[eci].parallel_eligible;
            hit->kc_enabled   = sr->ecull[eci].kc_enabled;
            hit->kc_has_light = sr->ecull[eci].kc_has_light;
        }
    }
    sr->ecull[eci].layer = jce_scene_get_entity_layer(scene, e);
    sr->ecull_light_byte[eci] = sr->ecull[eci].kc_has_light ? 1u : 0u;
    sr->ecull_fast_byte[eci]  = SR_RK_IS_FAST(sr->ecull[eci].render_kind) ? 1u : 0u;
}

/* ── L2 incremental repair: entity→list-index map ──────────────────────
 * Rebuilt lazily when a repair first needs it for the current collect list
 * generation; open addressing keyed on the 32-bit entity id. */
static bool sr_eidx_build(JceSceneRenderer *sr, const EntityList *list)
{
    uint32_t need = (uint32_t)list->count * 2u;
    uint32_t cap = sr->eidx_cap ? sr->eidx_cap : 1024u;
    while (cap < need) cap *= 2u;
    if (cap != sr->eidx_cap || !sr->eidx) {
        struct SrEntityIdxSlot *ns = (struct SrEntityIdxSlot *)JCE_REALLOC(
            sr->eidx, (size_t)cap * sizeof(*ns));
        if (!ns) return false;
        sr->eidx = ns; sr->eidx_cap = cap;
    }
    memset(sr->eidx, 0, (size_t)sr->eidx_cap * sizeof(*sr->eidx));
    const uint32_t mask = sr->eidx_cap - 1u;
    for (int i = 0; i < list->count; i++) {
        uint32_t e = (uint32_t)list->entities[i];
        if (e == 0) continue;
        uint32_t h = sr_bounds_cache_hash(e) & mask;
        while (sr->eidx[h].e && sr->eidx[h].e != e) h = (h + 1u) & mask;
        sr->eidx[h].e = e; sr->eidx[h].eci = (uint32_t)i;
    }
    return true;
}

static int sr_eidx_find(const JceSceneRenderer *sr, uint32_t e)
{
    if (!sr->eidx || sr->eidx_cap == 0 || e == 0) return -1;
    const uint32_t mask = sr->eidx_cap - 1u;
    uint32_t h = sr_bounds_cache_hash(e) & mask;
    while (sr->eidx[h].e) {
        if (sr->eidx[h].e == e) return (int)sr->eidx[h].eci;
        h = (h + 1u) & mask;
    }
    return -1;
}

typedef struct SrEcullBuildCtx {
    JceSceneRenderer *sr;
    JceScene         *scene;
    const EntityList *list;
    uint64_t          struct_epoch;
} SrEcullBuildCtx;

/* parallel_for chunk worker: wcache hits are handled in place (pure reads +
 * disjoint ecull[eci] writes); misses land in the chunk's segment of
 * sr->ecull_miss for the serial replay.  Each chunk owns its own slots of
 * ecull_key_parts / ecull_miss_counts (begin/CHUNK is unique per chunk). */
static void sr_ecull_hit_range(uint32_t begin, uint32_t end, void *user)
{
    SrEcullBuildCtx *c = (SrEcullBuildCtx *)user;
    JceSceneRenderer *sr = c->sr;
    JceScene *scene = c->scene;
    /* Exact because jce_thread_pool_parallel_for pins begin to a multiple of
     * the chunk size — this slot is written (not accumulated) once per chunk. */
    const uint32_t chunk_id = begin / SR_ECULL_PAR_CHUNK;
    uint32_t *miss_seg = sr->ecull_miss + (size_t)chunk_id * SR_ECULL_PAR_CHUNK;
    uint32_t  miss_n   = 0;   /* wcache misses fill the segment front… */
    uint32_t  fmiss_n  = 0;   /* …focus-insert requests fill it from the back */
    uint64_t  key_part = 0;
    for (uint32_t eci = begin; eci < end; eci++) {
        JceEntity e = c->list->entities[eci];
        const uint64_t e_gen = jce_scene_entity_xform_gen(scene, e);
        SrWorldCacheEntry *hit = sr->ecull_metadata_trusted
            ? sr_wcache_find(sr, e, c->struct_epoch, e_gen) : NULL;
        if (!hit) { miss_seg[miss_n++] = eci; continue; }
        sr_ecull_copy_hit(sr, scene, e, (int)eci, hit);
        if (sr->ecull[eci].casts_shadow)
            key_part = sr_shadow_fold_caster(key_part, (uint64_t)e, e_gen);
        hit->touched = true;           /* keep alive through the prune */
        /* Focus-AABB refresh (slice 6): overwrite-only in workers; an entity
         * whose focus entry was pruned while streamed out is queued at the
         * segment's back for a serial (insert-capable) store after the join. */
        if (sr->ecull[eci].has_aabb &&
            !sr_focus_aabb_touch_update(sr, e, sr->ecull[eci].wmin,
                                        sr->ecull[eci].wmax))
            miss_seg[SR_ECULL_PAR_CHUNK - 1u - fmiss_n++] = eci;
    }
    sr->ecull_key_parts[chunk_id]   = key_part;
    sr->ecull_miss_counts[chunk_id] = miss_n | (fmiss_n << 16);
}

/* Repair only an unchanged collected layout/metadata cohort. Static caster
 * edits require the normal full fold; a noncaster cannot perturb caster keys. */
static bool sr_ecull_repair_dirty(JceSceneRenderer *sr, JceScene *scene,
                                  const EntityList *list, uint64_t struct_epoch,
                                  bool wcache_on, uint64_t list_gen,
                                  uint64_t frz_xform)
{
    static int s_incr_on = -1;
    if (s_incr_on < 0) {
        const char *iv = getenv("JCE_ECULL_INCR");
        s_incr_on = (iv && iv[0] == '0') ? 0 : 1;
    }
    JceEntity ring[1024];
    bool ovf = true;
    const bool base_matches = jce_scene_internal_dirty_base_matches(
        scene, sr->ecull_frz_xform);
    const uint32_t rn = jce_scene_take_dirty_entities(
        scene, ring, (uint32_t)(sizeof ring / sizeof ring[0]), &ovf);
    if (!s_incr_on || !base_matches || ovf || rn == 0) return false;
    if (sr->eidx_list_gen != list_gen) {
        const bool built = sr_eidx_build(sr, list);
        sr->eidx_list_gen = built ? list_gen : 0;
        if (!built) return false;
    }
    bool caster_dirty = false;
    sr->shadow_has_dynamic_caster = sr->ecull_frz_dyn;
    sr->cull_movers_count = 0;
    for (uint32_t k = 0; k < rn; k++) {
        const int eci = sr_eidx_find(sr, (uint32_t)ring[k]);
        /* Focus membership changes already invalidate the collected layout. */
        if (eci < 0) continue;
        const SrEntityCull *old = &sr->ecull[eci];
        const bool old_caster = old->casts_shadow;
        if (old_caster && !old->is_dyn_caster) return false;
        sr_ecull_build_miss(sr, scene, list, eci, struct_epoch, wcache_on);
        const SrEntityCull *now = &sr->ecull[eci];
        if (now->casts_shadow && !now->is_dyn_caster) return false;
        caster_dirty |= old_caster || now->casts_shadow;
        if (sr->cull_movers_count >= 0 &&
            sr->cull_movers_count <
                (int32_t)(sizeof sr->cull_movers / sizeof sr->cull_movers[0]))
            sr->cull_movers[sr->cull_movers_count++] = (uint32_t)eci;
        else
            sr->cull_movers_count = -1;
    }
    /* In-place dynamic casters still invalidate full-mode maps. Only proven
     * noncaster repairs keep the prior full key. Static changes never reach
     * this restoration: their normal rebuild recomputes both exact keys. */
    sr->shadow_caster_key = caster_dirty
        ? sr->ecull_frz_caster_key ^ sr_ecull_mix64(frz_xform)
        : sr->ecull_frz_caster_key;
    sr->shadow_static_caster_key = sr->ecull_frz_static_caster_key;
    sr->ecull_frz_dyn = sr->shadow_has_dynamic_caster;
    sr->ecull_frz_xform = frz_xform;
    sr->frame_list_gen = list_gen;
    return true;
}

/* ── Does any water body in this scene need the camera depth pre-pass? ──
 *
 * fs_water.sc puts absorption, caustics and shoreline foam inside ONE branch
 * gated on the extinction coefficients, and those are derived from the water
 * column's thickness, which is `scene depth - surface depth`.  No pre-pass
 * depth, no thickness, no block: all three go quiet at once.
 *
 * The pre-pass used to be requested only by SSAO, SSR and TAA velocity, none
 * of which water has anything to do with.  jce_render_pipeline_preset_low()
 * turns all three off, so on the LOW tier -- the 512MB / iGPU baseline the
 * charter exists to protect -- every water body silently lost its authored
 * clarity, caustics and shore foam and rendered as the flat view-angle
 * gradient, with nothing logged and nothing in the inspector to say why.  This
 * is the same failure the cloud-shadow bake had (see the comment inside the
 * want_ssao block below): a term became a dependent of an unrelated feature
 * flag because it happened to be a CONSUMER of the same buffer.  A consumer
 * does not get to decide whether the buffer exists -- it asks for it.
 *
 * The predicate is `clarity > 0` and nothing else, deliberately: in the shader
 * caustics and shore foam are NESTED inside the absorption branch, so a body
 * with shore_foam_m > 0 and clarity == 0 draws no foam whether or not the
 * pre-pass ran, and adding it here would buy a full-scene depth pass for a
 * guaranteed-invisible result.  (That nesting is its own undocumented
 * dependency; it is not this change.)
 *
 * O(#water bodies), not O(#entities): jce_scene_each_water is the water query,
 * so a scene with no water pays a query with no matches.
 *
 * Falsified if a scene whose only water has clarity == 0 is observed running
 * the pre-pass, or if one with clarity > 0 on LOW is observed skipping it. */
struct SrWaterDepthScan {
    int  water_comp_id;
    bool needed;
};

static void sr_water_needs_depth_cb(JceScene *s, JceEntity e, void *user)
{
    struct SrWaterDepthScan *ctx = (struct SrWaterDepthScan *)user;
    if (ctx->needed) return;                      /* one is enough */
    if (!jce_scene_has_water(s, e)) return;
    if (ctx->water_comp_id >= 0 &&
        !jce_scene_comp_enabled(s, e, ctx->water_comp_id)) return;
    const JceWaterComponent *wc = jce_scene_get_water(s, e);
    if (!wc || !wc->visible) return;
    if (wc->clarity > 0.0f) ctx->needed = true;
}

static bool sr_water_needs_depth(JceScene *scene)
{
    if (!scene) return false;
    static int s_water_cid = -2;                  /* -2 = not yet resolved */
    if (s_water_cid == -2) s_water_cid = jce_component_find("Water");
    struct SrWaterDepthScan ctx;
    ctx.water_comp_id = s_water_cid;
    ctx.needed        = false;
    jce_scene_each_water(scene, sr_water_needs_depth_cb, &ctx);
    return ctx.needed;
}


typedef struct {
    JceSceneRenderer *sr;
    JceScene *scene;
    const EntityList *frozen;
    uint64_t structure;
} SrModelBoundsRepair;

static bool sr_model_bounds_repair_one(void *user, uint64_t entity, const char *path,
                                       const SrModelDepEvent *event)
{
    SrModelBoundsRepair *ctx = user;
    JceSceneRenderer *sr = ctx->sr;
    if (!jce_scene_entity_alive(ctx->scene, entity) ||
        !jce_scene_has_transform(ctx->scene, entity))
        return true;
    const char *current = sr_model_bounds_path(ctx->scene, entity);
    if (!current || strcmp(current, path) != 0) return true;

    const uint64_t transform = jce_scene_entity_xform_gen(ctx->scene, entity);
    SrWorldCacheEntry *cached = sr_wcache_find(sr, entity, ctx->structure, transform);
    jce_vec3 min = jce_v3(0, 0, 0), max = min;
    if (event->has_aabb) {
        const jce_mat4 world = cached && cached->world_valid
            ? cached->world : jce_scene_get_world_matrix(ctx->scene, entity);
        sr_transform_aabb(&world, jce_v3(event->min[0], event->min[1], event->min[2]),
                         jce_v3(event->max[0], event->max[1], event->max[2]), &min, &max);
        struct SrFocusAabbEntry *prior = sr_focus_aabb_find(sr, entity);
        if (!prior || memcmp(&prior->wmin, &min, sizeof min) ||
            memcmp(&prior->wmax, &max, sizeof max)) {
            sr_focus_aabb_store(sr, entity, min, max);
            if (!sr_focus_aabb_find(sr, entity)) return false;
            ++sr->model_bounds_focus_revision;
        }
    } else if (sr_focus_aabb_remove(sr, entity)) {
        ++sr->model_bounds_focus_revision;
    }
    if (cached) {
        cached->has_aabb = event->has_aabb;
        cached->wmin = min;
        cached->wmax = max;
    }
    if (ctx->frozen) {
        const int slot = sr_eidx_find(sr, (uint32_t)entity);
        if (slot >= 0) {
            if (slot >= ctx->frozen->count || ctx->frozen->entities[slot] != entity) {
                sr->ecull_frz_valid = false;
                return true;
            }
            SrEntityCull *row = &sr->ecull[slot];
            row->has_aabb = event->has_aabb;
            row->wmin = min;
            row->wmax = max;
        }
    } else {
        sr->ecull_frz_valid = false;
    }
    return true;
}

static void sr_model_bounds_drain(JceSceneRenderer *sr, JceScene *scene,
                                  const EntityList *list, uint64_t list_gen)
{
    if (!sr->model_bounds_geometry_dirty) return;
    if (!sr->model_bounds_enabled) {
        /* A successful load or eviction can change bounds without changing
         * entity transforms. Coalesce publications until this boundary; never
         * clear tables while a synchronous model callback is using them. */
        sr_model_bounds_drop_tables(sr);
        sr_model_bounds_retire_geometry(sr);
        return;
    }
    const uint64_t structure = jce_scene_get_structural_epoch(scene);
    const EntityList *frozen = NULL;
    if (sr->model_bounds_deps.queue_head && sr->ecull_frz_valid &&
        list && list_gen && (uint32_t)list->count <= sr->ecull_cap &&
        sr->ecull_frz_scene == scene && sr->ecull_frz_list_gen == list_gen &&
        sr->ecull_frz_struct == structure &&
        sr->ecull_frz_xform == jce_scene_get_xform_counter(scene)) {
        if (sr->eidx_list_gen != list_gen && sr_eidx_build(sr, list))
            sr->eidx_list_gen = list_gen;
        if (sr->eidx_list_gen == list_gen) frozen = list;
    }
    SrModelBoundsRepair repair = {sr, scene, frozen, structure};
    SrModelDeps *deps = &sr->model_bounds_deps;
    if (sr_model_deps_drain(deps, deps->epoch, sr_model_bounds_repair_one, &repair)
        == SR_MODEL_DEP_FALLBACK)
        sr_model_bounds_drop_tables(sr);
    sr_model_bounds_retire_geometry(sr);
}

/* Observe each newly terminal job once, including arrivals in the same round.
 * Only this render-owner thread accesses prepare_observed. Workers do not. */
static bool sr_resources_observe_completed(JceSceneRenderer *sr)
{
    bool changed = false;
    if (sr->tex_inflight) for (int i = 0; i < sr->tex_cache_count; ++i) {
        struct SrTexJob *job = sr->tex_cache[i].job;
        JceAsyncTask *task = sr->tex_cache[i].task;
        if (sr->tex_cache[i].pending && job && task && !job->prepare_observed &&
            jce_async_task_is_terminal(task)) { job->prepare_observed = true; changed = true; }
    }
    if (sr->model_inflight) for (uint32_t i = 0; i < sr->model_cache_capacity; ++i) {
        SrModelCache *entry = sr->model_cache[i];
        if (entry && entry->pending && entry->job && entry->task && !entry->job->prepare_observed &&
            jce_async_task_is_terminal(entry->task)) { entry->job->prepare_observed = true; changed = true; }
    }
    return changed;
}

bool jce_scene_renderer_prepare_resources(JceSceneRenderer *sr, JceScene *scene)
{
    JceTraceScope scope = jce_trace_scope_begin("scene.resources.prepare");
    JceSubmittedPayloadStats facts = {0};
    const bool admitted = sr && scene &&
        jce_renderer_frame_admission_current_internal(sr->renderer) &&
        jce_renderer_get_submitted_payload_stats(sr->renderer, &facts) &&
        facts.valid && facts.context_generation != 0;
    if (!admitted) {
        if (sr) sr->resource_prepared_valid = false;
        if (scope.id) {
            jce_trace_counter_scoped_internal(JCE_TRACE_CATEGORY_RENDER,
                "scene.resources.owner", (int64_t)(uintptr_t)sr, scope.id, scope.parent);
            jce_trace_counter_scoped_internal(JCE_TRACE_CATEGORY_RENDER,
                "scene.resources.admitted", 0, scope.id, scope.parent);
        }
        jce_trace_scope_end(scope, JCE_TRACE_TASK_FAILED);
        return false;
    }
    sr_model_bounds_enter(sr, scene);
    sr_model_cache_diagnostics_bind(sr, scene, facts.context_generation, facts.frame_index);
    if (sr->resource_prepared_context != facts.context_generation)
        sr->model_upload_frame_valid = false;
    const bool arrived = sr_resources_observe_completed(sr);
    const bool video_pending = jce_scene_video_prepare_pending(scene);
    const bool reuse = sr->resource_prepared_valid && !arrived && !video_pending &&
        sr->resource_prepared_scene == scene &&
        sr->resource_prepared_context == facts.context_generation &&
        sr->resource_prepared_frame == facts.frame_index &&
        sr->resource_prepared_model_generation == sr->model_cache_generation;
    if (!reuse) {
        const bool runtime_policy = !(sr->has_cbs && sr->cbs.load_model);
        if (runtime_policy) jce_texture_set_streaming_uploads(true);
        jce_scene_video_prepare_render(scene);
        sr_tex_poll(sr);
        sr_model_poll(sr);
        if (runtime_policy) jce_texture_set_streaming_uploads(false);
        sr->resource_prepared_scene = scene;
        sr->resource_prepared_context = facts.context_generation;
        sr->resource_prepared_frame = facts.frame_index;
        sr->resource_prepared_model_generation = sr->model_cache_generation;
        sr->resource_prepared_valid = true;
    }
    if (scope.id) {
#define RESOURCE_COUNTER(name, value) jce_trace_counter_scoped_internal( \
        JCE_TRACE_CATEGORY_RENDER, "scene.resources." name, (int64_t)(value), scope.id, scope.parent)
        RESOURCE_COUNTER("owner", (uintptr_t)sr);
        RESOURCE_COUNTER("admitted", 1);
        RESOURCE_COUNTER("context.hi", facts.context_generation >> 32);
        RESOURCE_COUNTER("context.lo", facts.context_generation & UINT32_MAX);
        RESOURCE_COUNTER("backend_cpu_frame", facts.frame_index);
        RESOURCE_COUNTER("reused", reuse);
        RESOURCE_COUNTER("decode_arrived", arrived);
        RESOURCE_COUNTER("video_pending", video_pending);
#undef RESOURCE_COUNTER
    }
    jce_trace_scope_end(scope, JCE_TRACE_TASK_SUCCEEDED);
    return true;
}

uint16_t jce_scene_renderer_render_linear(JceSceneRenderer *sr, JceScene *scene,
                                          const JceCamera *camera,
                                          uint16_t view_id_base, float dt_sec,
                                          const JceSceneRenderConfig *config)
{
    if (!sr)
        return jce_scene_renderer_render(sr, scene, camera, view_id_base, dt_sec, config);
    const bool previous_force = sr->force_linear_output;
    const bool previous_tonemap = sr->postfx_tonemap_active;
    sr->force_linear_output = true;
    const uint16_t view = jce_scene_renderer_render(
        sr, scene, camera, view_id_base, dt_sec, config);
    sr->force_linear_output = previous_force;
    sr->postfx_tonemap_active = previous_tonemap;
    return view;
}

uint16_t jce_scene_renderer_render(JceSceneRenderer *sr, JceScene *scene,
                                   const JceCamera *camera,
                                   uint16_t view_id_base, float dt_sec,
                                   const JceSceneRenderConfig *config)
{
    if (!sr) return view_id_base;
    sr->cpu_particle_count_valid = false;
    sr->cpu_particle_render_scene = scene;
    if (!scene) return view_id_base;
    uint64_t _t0_sr = jce_time_perf_counter();
    /* Retain the per-render model reference clock before resource resolution. */
    sr->model_frame++;
    if (!jce_scene_renderer_prepare_resources(sr, scene)) return view_id_base;
    sr_nodraw_refresh_registry(scene, &sr->nodraw_registry_count, jce_component_count());
    JCE_PROFILE_ZONE_N("SceneRenderer::Render");
    /* Viewport for this frame.  Same fallback the SSAO/shadow paths use, so a
     * config that omits it behaves as before. */
    sr->last_vp_w = (config && config->viewport_width)
                        ? config->viewport_width : 1920u;
    sr->last_vp_h = (config && config->viewport_height)
                        ? config->viewport_height : 1080u;
    /* One source for every pass this frame; see the field's comment. */
    sr->frame_culling_mask = config ? config->camera_culling_mask : 0u;

    uint64_t _t0_head = _t0_sr;   /* sr_head: function top -> collect */

    /* VRAM ceiling: free models whose owning chunks have all unloaded.  Run
     * here — after the async upload poll, BEFORE this frame's cull/draw passes
     * resolve any model — so no in-flight draw on THIS frame's view list can
     * reference a handle we destroy (bgfx also defers the real buffer/texture
     * release safely across frames). The existing callback-mode policy skips
     * eviction; cache-owned callback models still retire on reset/teardown.
     * Zero budget also disables eviction. */
    if (sr->model_evict_budget != 0 && !(sr->has_cbs && sr->cbs.load_model))
        jce_scene_renderer_evict_models(sr, sr->model_evict_budget);

    /* Start a fresh world-matrix cache generation for this render. The
       multiple sub-passes below (shadow producers + color + terrain) each
       read jce_scene_get_world_matrix; memoizing per render means a parent
       shared by K drawables is composed once instead of K times. Bumping
       here (not only in jce_scene_update) keeps edit-mode renders — which
       never call jce_scene_update — reading transforms as edited this frame
       rather than a stale cached pose. */
    jce_scene_begin_render_world_cache(scene);

    /* Label views for GPU profilers (RenderDoc / bgfx debug overlay).
     * bgfx accepts repeat sets; names persist for the lifetime of the
     * view ID, so this is effectively cheap. */
    bgfx_set_view_name(view_id_base,                           "Scene/Color",        INT32_MAX);
    bgfx_set_view_name((uint16_t)(view_id_base + JCE_VIEW_GPU_PARTICLE_OFFSET),
                                                               "Scene/ParticleCS",   INT32_MAX);
    bgfx_set_view_name((uint16_t)(view_id_base + 10),          "Scene/ShadowSimple", INT32_MAX);
    for (uint16_t c = 0; c < JCE_CSM_MAX_CASCADES; ++c) {
        char nm[32];
        snprintf(nm, sizeof(nm), "Scene/ShadowCSM%u", (unsigned)c);
        bgfx_set_view_name((uint16_t)(view_id_base + 11 + c), nm, INT32_MAX);
    }

    JceSceneRenderConfig defcfg = jce_scene_render_config_default();
    const JceSceneRenderConfig *cfg = config ? config : &defcfg;
    const JceSceneRenderingSettings *scene_rendering =
        jce_scene_get_rendering_settings(scene);

    /* ── GPU-driven rendering gate (roadmap #18) ──────────────────────────
     * Latch the effective gpu_driven for THIS frame from the config field OR
     * the r.gpu_driven cvar, AND the GPUScene helper actually supporting it
     * (compute + cull program).  Read once here so the divergence in
     * sr_inst_flush and the view-order builder agree.  When false, the GPU
     * module is never touched and the CPU instancing path is byte-identical. */
    {
        bool want = cfg->gpu_driven;
        if (sr->cv_gpu_driven && jce_cvar_get_bool(sr->cv_gpu_driven)) want = true;
        bool supported = want && jce_gpu_scene_is_supported(sr->gpu_scene);
        /* Per-bgfx-frame guard (mirrors the GPU-particle path): the editor
         * renders >1 viewport per bgfx frame on a SHARED renderer/gpu_scene.
         * All bgfx_update_dynamic_* land in m_cmdPre (applied before any view),
         * so a 2nd render would clobber the 1st's GPUScene buffers — and on an
         * ensure_capacity growth, destroy buffers the 1st's already-queued draws
         * still reference (use-after-destroy -> render-thread AV). So only the
         * FIRST render of each bgfx frame takes the GPU path; later viewports
         * fall back to the byte-identical CPU instancing path. The single-
         * viewport runtime is unaffected (always "first"). */
        uint32_t gpu_fi = jce_renderer_get_frame_index(sr->renderer);
        bool gpu_first = !(sr->gpu_scene_frame_valid && sr->gpu_scene_frame == gpu_fi);
        sr->gpu_driven_frame = supported && gpu_first;
        if (supported && !gpu_first) {
            /* Say so once.  In the editor the scene viewport is usually NOT the
             * first render of the bgfx frame, so it silently takes the CPU
             * fallback while every stat still reports gpu_driven=1 and
             * supported=1.  Anyone A/B-ing JCE_GPU_SCENE from the editor
             * measures the fallback against itself and concludes "no effect" --
             * which is exactly what happened before this line existed.  The
             * single-viewport runtime is always first and unaffected. */
            static bool warned = false;
            if (!warned) {
                warned = true;
                LOG_WARN(LOG_TAG,
                    "GPU-driven scene is enabled and supported but this "
                    "viewport is not the first render of the bgfx frame, so it "
                    "takes the CPU fallback. Another viewport claimed the GPU "
                    "path this frame. Measurements taken here are of the "
                    "fallback, not of GPU-driven culling.");
            }
        }
        if (sr->gpu_driven_frame) {
            sr->gpu_scene_frame = gpu_fi;
            sr->gpu_scene_frame_valid = true;
        }
        sr->gpu_cull_view  = (uint16_t)(view_id_base + JCE_VIEW_GPU_PARTICLE_OFFSET);
        sr->gpu_reset_view = (uint16_t)(view_id_base + JCE_VIEW_GPU_CULL_RESET_OFFSET);

        /* 千万 S2: foliage GPU-cull gate — DEFAULT-ON for HIGH tier (below) with
         * an indirect-capable GPUScene + the same first-render-per-bgfx-frame
         * guard as the model path (per-scatter cull buffers would be clobbered by
         * a 2nd viewport). Independent of r.gpu_driven: foliage cull targets the
         * scatter path (where 千万 lives), not the model GPU scene.
         *
         * Default-on rationale (measured 2026-07-03, 200k-instance scatter D3D11):
         * the compute frustum cull rasterises only the visible subset — GPU 2.3→
         * 0.8ms full-vista (-65%), 1.7→0.9ms near-view (-47%), Color raster view
         * -85..89%, +43% FPS when GPU-bound. Pixel-parity: cull-on vs cull-off is
         * within the TAA run-to-run noise floor (conservative frustum test — an
         * instance whose AABB is fully outside the frustum cannot contribute a
         * pixel; shadows are unaffected — foliage still casts from off-screen).
         * This aligns JCE with the standard engines that ship GPU-driven culling
         * on by default (UE5 GPU Scene, Unity6 GPU Resident Drawer).
         *
         * Layering (settings framework): env JCE_FOLIAGE_GPU_CULL wins, then the
         * .rp.json perf[] tri-state, then this true builtin default. LOW/MEDIUM
         * tiers and compute-incapable GPUs fall through the tier/support gate
         * below to the CPU-instanced path (charter: graceful degradation). Set
         * JCE_FOLIAGE_GPU_CULL=0 to force it off for A/B. */
        static int s_fcull = -2;
        if (s_fcull == -2) { const char *v = getenv("JCE_FOLIAGE_GPU_CULL");
                             s_fcull = (!v || !v[0]) ? -1 : (v[0] != '0'); }
        const bool fcull_enabled = (s_fcull >= 0) ? (s_fcull != 0)
            : jce_render_pipeline_perf_enabled(JCE_RP_PERF_FOLIAGE_GPU_CULL,
                                               true);
        /* ENABLED = would this run cull, given the request + HW?  Stable across
         * viewports (no gpu_first) so sr_draw_foliage can create the COMPUTE_READ
         * persistent VB consistently; the per-frame DISPATCH additionally needs
         * the first-render-per-bgfx-frame guard (a 2nd viewport must not re-run
         * the cull into the same per-scatter buffers). */
        sr->foliage_cull_enabled =
            fcull_enabled &&
            jce_gpu_scene_foliage_supported(sr->gpu_scene) &&
            jce_renderer_get_tier() >= JCE_GPU_TIER_HIGH;
        sr->foliage_gpu_cull_frame = sr->foliage_cull_enabled && gpu_first;
    }

    sr->frame_shadow_active = false; sr->frame_shadow_vp_valid = false;
    sr->shadow_use_csm = false; sr->last_csm_valid = false;

    /* Keep custom render drivers' request state current as well. Projection
     * drivers call this BEFORE jitter, rather than waiting for this draw. */
    (void)jce_scene_renderer_taa_requested(sr);

    /* Settings S1: change-driven render-pipeline knob resurrection.  These
     * RP fields historically had no consumer (the panel edited + serialized
     * them but nothing read them).  Watch them per frame; the first RUNTIME
     * change latches the knob "live" (shadow/cascades below) or forwards it
     * to its real mechanism (MSAA reset, r.taa cvar). Ordinary boot values
     * keep the scene and hardware defaults. Explicit forces engage immediately. */
    {
        JceRenderPipelineDesc rp;
        jce_render_pipeline_get(&rp);
        if (sr->rp_seen) {
            if (rp.shadow_resolution != sr->rp_last_shadow_res)
                sr->rp_shadow_live = true;
            if (rp.shadow_filter_quality != sr->rp_last_shadow_filter)
                sr->rp_shadow_filter_live = true;
            if (rp.csm_cascade_count != sr->rp_last_cascades)
                sr->rp_cascades_live = true;
            if (rp.msaa_samples != sr->rp_last_msaa)
                jce_renderer_set_msaa(sr->renderer, (int)rp.msaa_samples);

        }
        sr->rp_last_shadow_res = rp.shadow_resolution;
        sr->rp_last_shadow_filter = rp.shadow_filter_quality;
        sr->rp_last_cascades   = rp.csm_cascade_count;
        sr->rp_last_msaa       = rp.msaa_samples;
        sr->rp_seen            = true;
    }

    const uint8_t forced_shadow_knobs = jce_render_pipeline_forced_shadow_knobs();
    const bool shadow_resolution_override = sr->rp_shadow_live ||
        (forced_shadow_knobs & JCE_RP_FORCED_SHADOW_RESOLUTION);
    const bool shadow_filter_override = sr->rp_shadow_filter_live ||
        (forced_shadow_knobs & JCE_RP_FORCED_SHADOW_FILTER);
    const bool cascade_override = sr->rp_cascades_live ||
        (forced_shadow_knobs & JCE_RP_FORCED_SHADOW_CASCADES);

    /* Resolve the count before target creation. A per-view or scene override
     * can need more cascades than the global pipeline currently requests. */
    if (cfg->csm_cascades != 0) {
        sr->csm_cascade_count =
            cfg->csm_cascades < JCE_CSM_MAX_CASCADES
            ? cfg->csm_cascades : JCE_CSM_MAX_CASCADES;
    } else if (cascade_override && sr->rp_last_cascades > 0) {
        sr->csm_cascade_count =
            sr->rp_last_cascades < JCE_CSM_MAX_CASCADES
            ? sr->rp_last_cascades : JCE_CSM_MAX_CASCADES;
    } else if (scene_rendering && scene_rendering->cascade_count > 0) {
        uint8_t cascades = (uint8_t)scene_rendering->cascade_count;
        sr->csm_cascade_count =
            cascades < JCE_CSM_MAX_CASCADES ? cascades : JCE_CSM_MAX_CASCADES;
    }

    /* Resolve dimensions only. Directional/local passes admit GPU targets
     * after their real feature/light/caster requirements are known. */
    if (cfg->shadow_map_size != 0) {
        /* Explicit code-level override (runtime desc / tooling): honored as-is. */
        sr_ensure_shadow_map_size(sr, cfg->shadow_map_size);
    } else if (shadow_resolution_override && sr->rp_last_shadow_res >= 256) {
        /* User-engaged render-pipeline resolution (panel / set_knob): an
         * explicit user choice — honored over scene-authored data. */
        sr_ensure_shadow_map_size(sr, sr->rp_last_shadow_res);
    } else if (scene_rendering && scene_rendering->shadow_resolution > 0) {
        /* Scene-authored resolution, CLAMPED to the machine's tier
         * recommendation: scene data defaults to 2048 (jce_scene.c), which
         * silently stomped the LOW-tier 512 recommendation — 6 square depth
         * targets at 2048 cost ~100MB where the 512MB/no-dGPU charter baseline
         * budgets ~6MB.  A scene can still author DOWN below the tier cap
         * (author intent), and strong machines keep their full resolution
         * (HIGH recommends 2048+).  The 512MB machine is exactly the one that
         * cannot afford to honor a 2048 request from scene data. */
        uint32_t want = (uint32_t)scene_rendering->shadow_resolution;
        JceRenderRecommendation rec = jce_renderer_get_recommendation();
        /* AUTHOR INTENT WINS on capable hardware: a discrete GPU at HIGH+
         * tier honors the scene-authored resolution up to the engine max —
         * the tier value is the DEFAULT for unauthored scenes, not a ceiling
         * for authored ones (a 4096 authoring was silently halved here,
         * turning fine canopy shadows blocky).  The cap remains for LOW /
         * integrated tiers where the 512MB charter genuinely cannot afford
         * it. */
        uint32_t cap = (rec.tier >= JCE_GPU_TIER_HIGH && rec.has_discrete_gpu)
                           ? 4096u
                           : (rec.shadow_map_size < 512u ? 512u
                                                         : rec.shadow_map_size);
        if (want > cap) want = cap;
        sr_ensure_shadow_map_size(sr, (uint16_t)want);
    } else {
        /* Unauthored renders retain the tier default. Resolved counts remain
         * policy until a real shadow pass requests the targets. */
        sr_ensure_shadow_map_size(sr, sr->shadow_map_size);
    }

    /* A REDUCED PASS DOES NOT REORDER VIEWS, and this is the difference
     * between a planar reflection and a black viewport.
     *
     * bgfx_set_view_order(first, count, order) overwrites the CONTIGUOUS
     * window [first, first+count) -- the comment in
     * jce_scene_renderer_view_order.c records what that cost the last time it
     * was got wrong.  A reduced pass is given a base ABOVE every scene base
     * (238, so its result sorts after the colour pass that samples it), and
     * this renderer's span reaches base+116, which from there is past the 255
     * views bgfx has.  The window then wraps over the ids the MAIN render
     * just claimed and the viewport composites nothing.
     *
     * Measured: the capture harness's blank-frame guard caught it, and
     * ablating this one call is what isolated it.  A reduced pass draws into
     * one view and needs no ordering at all. */
    sr->water_caustic_view = UINT16_MAX;
    const bool want_water_optics = sr_water_optics_prepare(sr, scene, camera, view_id_base, cfg);
    const float screen_shaft_strength = jce_scene_fog_look_screen_shafts(scene);
    const bool shaft_viewport = view_id_base == JCE_VIEW_EDITOR_SCENE ||
        view_id_base == JCE_VIEW_EDITOR_GAME || view_id_base == JCE_VIEW_RUNTIME_GAME;
    const bool want_screen_shafts = screen_shaft_strength > 0.0f && camera && shaft_viewport &&
        !cfg->reduced_pass && cfg->composites_volumetric_fog && cfg->fog_enabled &&
        cfg->scene_depth_tex_handle != UINT16_MAX && cfg->fog_rt_width > 0 &&
        cfg->fog_rt_height > 0 && jce_render_pipeline_is_feature_enabled("volumetric_fog");
    const bool want_toon_hair = sr_toon_hair_prepare(sr, camera, view_id_base, cfg);
    const bool want_cloud_temporal = sr_cloud_temporal_wanted(sr, scene_rendering,
        camera, view_id_base, cfg);
    bool view_order_ready = false;
    if (!cfg->reduced_pass) {
        sr->water_caustic_primary_reservation = (unsigned)cfg->viewport_id < SR_WATER_CAUSTIC_VIEWPORTS
            ? sr_water_caustic_atlas_primary_reservation(scene) : 0u;
        view_order_ready = sr_apply_view_order(sr, view_id_base, cfg,
                            sr->gpu_driven_frame || sr->foliage_gpu_cull_frame,
                            sr->underwater_possible,
                            sr->water_caustic_primary_reservation != 0u, want_water_optics,
                            want_screen_shafts, want_toon_hair, want_cloud_temporal);
    }

    /* Forward the editor's selected view mode to the PBR shader.
     *   SHADED              → 0 (lit + textured)
     *   WIREFRAME            → 1 (mesh color draws submit explicit lines)
     *   TEXTURED             → 2 (unlit albedo only — raw base color)
     *   WIREFRAME_TEXTURED   → 3 (unlit albedo + host wireframe overlay)
     * Previously this was hard-coded to 0, which made TEXTURED look
     * identical to SHADED. */
    int sm = (int)cfg->view_mode;
    if (sm < 0) sm = 0;
    /* Bound against the sentinel, never a named view: see JCE_SCENE_VIEW_COUNT. */
    if (sm >= (int)JCE_SCENE_VIEW_COUNT) sm = 0;
    jce_pbr_material_set_view_mode(sm);

    /* Time-of-day driver (P2-weather-decals-tod): advance the day clock and
     * push the lighting snapshot into sr->tod_state BEFORE anything consumes
     * it.  Moved ahead of the PostFX param packing below because exposure is
     * now resolved against the snapshot -- reading it after the pack would
     * apply the PREVIOUS frame's exposure, a one-frame lag of exactly the kind
     * that has bitten this renderer before.  It only needs scene_rendering and
     * dt, so it is safe this early, and the original invariant ("before the
     * sky + lighting passes") is strengthened rather than weakened.
     * No-op (and releases any override) when disabled. */
    if (scene_rendering)
        sr_drive_time_of_day(sr, scene, scene_rendering);

    /* Scene rendering settings own PostFX defaults; render config remains
     * the fallback for callers that render scenes without authored settings. */
    JcePostFXParams active_postfx = cfg->postfx;
    if (scene_rendering) {
        /* A running day/night cycle scales the authored exposure.  The
         * snapshot's exposure was computed every frame and read by nothing,
         * so a full cycle kept its daytime exposure at midnight. */
        active_postfx.exposure = jce_time_of_day_resolve_exposure(
            sr->tod_active ? &sr->tod_state : NULL,
            scene_rendering->exposure);
        active_postfx.gamma =
            scene_rendering->gamma;
        active_postfx.bloom_threshold =
            scene_rendering->bloom_threshold;
        active_postfx.bloom_intensity =
            scene_rendering->bloom_intensity;
        active_postfx.fxaa_span_max =
            scene_rendering->fxaa_span_max;
        active_postfx.vignette_intensity =
            scene_rendering->vignette_intensity;
        active_postfx.vignette_smoothness =
            scene_rendering->vignette_smoothness;
        active_postfx.chromatic_strength =
            scene_rendering->chromatic_strength;

        /* Look Profile -> postfx hand-off.  tonemap_op / bloom_knee /
         * lut_path / lut_strength are pushed as pipeline SETTERS below, not
         * as JcePostFXParams fields; scene_rendering stays the authority. */

        if (sr->postfx_pipeline) {
            /* NOTE(WebGL2): this stomp briefly force-disabled postfx on GLES
             * (web black-screen).  Root cause was dangling non-2D samplers
             * (IBL cubes / composite's 3D LUT) that WebGL2 rejects draws
             * over — all parked on placeholders now, so the authored postfx
             * chain runs identically on web and desktop.
             * JCE_NO_POSTFX: perf-bisect kill switch, paired with the
             * default_main bridge skip so the direct LDR path gets correct
             * in-shader gamma (postfx_tonemap_active stays false). */
            static int s_no_postfx = -1;
            if (s_no_postfx < 0)
                s_no_postfx = (getenv("JCE_NO_POSTFX") != NULL) ? 1 : 0;
            for (int i = 0; i < JCE_POSTFX_COUNT &&
                 i < JCE_SCENE_RENDERING_POSTFX_COUNT; i++) {
                jce_postfx_enable(sr->postfx_pipeline,
                                  (JcePostFXType)i,
                                  !s_no_postfx && scene_rendering->postfx_enabled[i]);
            }
            /* Data-driven custom post pass (engine stays style-agnostic). */
            jce_postfx_set_custom_shader(sr->postfx_pipeline,
                                         scene_rendering->custom_post_shader,
                                         scene_rendering->custom_post_needs_depth);
            jce_postfx_set_custom_params(sr->postfx_pipeline,
                                         scene_rendering->custom_post_params,
                                         scene_rendering->custom_post_param_count);

            /* Stage-1a.5 postfx finish: push tonemap-op, bloom-knee, bloom
             * quality (quality-gated), and resolve the 3D LUT on path change. */
            jce_postfx_set_tonemap_op(sr->postfx_pipeline, scene_rendering->tonemap_op);
            jce_postfx_set_bloom_knee(sr->postfx_pipeline, scene_rendering->bloom_knee);
            /* Auto exposure: the authored gate and the authored law tuning,
             * every frame, from the same single source as everything above. */
            jce_postfx_set_auto_exposure(sr->postfx_pipeline,
                                         scene_rendering->auto_exposure,
                                         &scene_rendering->auto_exposure_desc);
            /* Motion blur: the gate is the render-pipeline flag three editor
             * UIs have been writing all along; length via the one accessor
             * that resolves "0 = engine default". */
            jce_postfx_set_motion_blur(sr->postfx_pipeline,
                jce_render_pipeline_is_feature_enabled("motion_blur"),
                jce_render_pipeline_motion_blur_intensity());
            /* Depth of field: the scene's rack focus, projected HERE because
             * only this side knows the camera.  Aspect does not enter a
             * perspective matrix's z/w, so the exact value below cannot change
             * the depth edges -- it is passed because jce_camera_proj takes
             * one, not because the answer depends on it. */
            {
                const float _asp = (cfg->fog_rt_height > 0)
                    ? (float)cfg->fog_rt_width / (float)cfg->fog_rt_height : 1.0f;
                const jce_mat4 _pj = camera
                    ? jce_camera_proj(camera, _asp, sr->homogeneous_depth)
                    : jce_m4_identity();
                jce_postfx_set_depth_of_field(sr->postfx_pipeline,
                    scene_rendering->dof_enabled,
                    scene_rendering->dof_focus_distance,
                    scene_rendering->dof_focus_range,
                    scene_rendering->dof_max_coc,
                    camera ? _pj.raw[0] : NULL);
            }
            {
                JceRenderPipelineDesc _rp; jce_render_pipeline_get(&_rp);
                /* HIGH/ULTRA → 5-mip pyramid; LOW/MID → 0 (legacy single-mip). */
                int mips = (_rp.post_quality >= 2 /* JCE_RP_QUALITY_HIGH */) ? 5 : 0;
                jce_postfx_set_bloom_quality(sr->postfx_pipeline, mips);
            }
            /* Resolve LUT path on change only (avoid per-frame GPU texture loads). */
            if (strncmp(sr->last_lut_path, scene_rendering->lut_path,
                        sizeof(sr->last_lut_path)) != 0) {
                /* Destroy the old LUT texture before replacing it. */
                if (sr->postfx_pipeline) {
                    JceTexture old_lut; int old_n; float old_s;
                    jce_postfx_get_lut(sr->postfx_pipeline, &old_lut, &old_n, &old_s);
                    if (jce_texture_valid(old_lut))
                        jce_texture_destroy(old_lut);
                }
                snprintf(sr->last_lut_path, sizeof(sr->last_lut_path), "%s",
                         scene_rendering->lut_path);
                JceTexture lut = JCE_TEXTURE_INVALID; int ln = 0;
                if (scene_rendering->lut_path[0]) {
                    /* Editor path: cbs.resolve_path converts the project-relative LUT
                     * path to an absolute host path that jce_texture_load_lut_3d_host
                     * can read directly.  This is needed because sr->pak in the editor
                     * is the engine/editor assets PAK (shaders etc.), NOT the project's
                     * cooked PAK — so jce_texture_load_lut_3d(sr->pak, ...) would fail
                     * to find any project asset, silently returning INVALID.
                     * Runtime (standalone exe): sr->pak IS the cooked project PAK,
                     * so the pak-based loader works correctly there. */
                    if (lut.idx == UINT16_MAX && sr->has_cbs && sr->cbs.resolve_path) {
                        char host_path[512];
                        if (sr->cbs.resolve_path(scene_rendering->lut_path,
                                                  host_path, (int)sizeof(host_path),
                                                  sr->cbs.userdata)) {
                            lut = jce_texture_load_lut_3d_host(host_path);
                        }
                    }
                    /* Runtime fallback: load from the cooked project PAK (standalone exe,
                     * or editor with a cooked PAK — sr->pak is the project pak there). */
                    if (lut.idx == UINT16_MAX && sr->pak)
                        lut = jce_texture_load_lut_3d(sr->pak, scene_rendering->lut_path);
                    /* Derive N from the 3D texture: loader builds N×N×N, so depth==N==h. */
                    if (lut.idx != UINT16_MAX) {
                        uint32_t w = 0, h = 0;
                        jce_texture_get_size(lut, &w, &h);
                        ln = (int)h;  /* h == N for our square-slice cubic LUT */
                    }
                }
                jce_postfx_set_lut(sr->postfx_pipeline, lut, ln,
                                   scene_rendering->lut_strength);
            } else {
                /* Path unchanged but strength can be edited live — keep it current. */
                JceTexture cur; int cn; float cs;
                jce_postfx_get_lut(sr->postfx_pipeline, &cur, &cn, &cs);
                jce_postfx_set_lut(sr->postfx_pipeline, cur, cn, scene_rendering->lut_strength);
            }
        }
    }

    /* Blend active Volume components into postfx params before pushing. */
    if (camera) {
        jce_vec3 cp = jce_camera_get_position(camera);
        jce_volume_system_tick(scene, cp, &active_postfx);
    }

    /* Push postfx params. */
    if (sr->postfx_pipeline)
        jce_postfx_set_params(sr->postfx_pipeline, &active_postfx);

    sr->postfx_tonemap_active =
        sr->force_linear_output ||
        (cfg->apply_postfx && sr->postfx_pipeline &&
         jce_postfx_is_enabled(sr->postfx_pipeline, JCE_POSTFX_TONEMAP));

    /* Shadow filter tier + toon gate — read the render-pipeline quality knob
       once per frame; sr_bind_frame_shadow_state uploads it with every material
       bind. (jce_render_pipeline_get is a struct copy, not a lookup.) */
    {
        JceRenderPipelineDesc rp_desc;
        jce_render_pipeline_get(&rp_desc);
        sr->shadow_filter_tier = (float)rp_desc.shadow_filter_quality;
        sr->sun_soft_deg_frame = 0.0f;

        /* The SCENE says what kind of shadow edge it wants; the pipeline says
         * how many taps that edge may cost.  Two axes, composed here, once per
         * frame -- and this is the composition that did not exist: the scene's
         * mode round-tripped through JSON and the editor combo while nothing
         * in the renderer ever read it.
         *
         *   OFF   one hard tap, whatever the pipeline can afford
         *   PCF   the pipeline's tier, fixed radius (the historical behaviour,
         *         and what every scene saved before this loads to)
         *   PCSS  the pipeline's tier plus a penumbra sized by the sun
         *
         * No scene settings at all (a scene constructed in code, or the
         * bootstrap before one is loaded) leaves both at the pipeline's
         * values, which is byte-identical to the behaviour before this. */
        if (scene_rendering) {
            const int soft = scene_rendering->soft_shadow_mode;
            if (soft == JCE_SCENE_SOFT_SHADOW_OFF) {
                sr->shadow_filter_tier = 0.0f;
            } else if (soft == JCE_SCENE_SOFT_SHADOW_PCSS) {
                sr->sun_soft_deg_frame = jce_render_pipeline_sun_soft_size();
            }
        } else {
            sr->sun_soft_deg_frame = jce_render_pipeline_sun_soft_size();
        }
        /* Toon gate (CANON sr_toon_allowed): quality>=HIGH AND the pbr_toon
         * program loaded.  LOW/MID or an old pak => standard skinned PBR. */
        JceShaderHandle toon_prog = jce_renderer_get_program_pbr_skinned_toon(sr->renderer);
        sr->toon_allowed_frame =
            (rp_desc.post_quality >= JCE_RP_QUALITY_HIGH) &&
            (toon_prog.idx != UINT16_MAX);
    }

    /* Capture the authored sky mode + turbidity for the sky pass.  Default
     * (no settings) → gradient, so the legacy sky path is byte-identical. */
    if (scene_rendering) {
        sr->sky_mode      = scene_rendering->sky_mode;
        sr->cloud_coverage  = scene_rendering->cloud_coverage;
        sr->cloud_density   = jce_cloud_extinction_per_km(scene_rendering->cloud_density);
        sr->cloud_bottom_km = scene_rendering->cloud_bottom_km;
        sr->cloud_top_km    = scene_rendering->cloud_top_km;
        sr->sky_turbidity = scene_rendering->sky_turbidity;

        /* Desktop GL 2.1 keeps the authored dome. Its reduced sky shader
         * omits volumetric atmosphere, so physical mode uses analytic sky. */
        if ((sr->sky_legacy_gl21 && sr->sky_mode == JCE_SCENE_SKY_PHYSICAL) ||
            (!sr->sky_legacy_gl21 && sr->sky_mode == JCE_SCENE_SKY_STYLIZED &&
             !jce_render_pipeline_is_feature_enabled("stylized_sky"))) {
            sr->sky_mode = JCE_SCENE_SKY_PREETHAM;
        }

        /* Pack dome mirrors for upload (used only by the mode-3 branch,
         * but always uploaded with safe values — see sr_draw_sky_gradient). */
        sr->ibl_enabled     = scene_rendering->ibl_enabled;
        sr->dome_zenith[0]  = scene_rendering->sky_dome_zenith[0];
        sr->dome_zenith[1]  = scene_rendering->sky_dome_zenith[1];
        sr->dome_zenith[2]  = scene_rendering->sky_dome_zenith[2];
        sr->dome_mid[0]     = scene_rendering->sky_dome_mid[0];
        sr->dome_mid[1]     = scene_rendering->sky_dome_mid[1];
        sr->dome_mid[2]     = scene_rendering->sky_dome_mid[2];
        sr->dome_mid[3]     = scene_rendering->sky_dome_mid_pos;
        sr->dome_horizon[0] = scene_rendering->sky_dome_horizon[0];
        sr->dome_horizon[1] = scene_rendering->sky_dome_horizon[1];
        sr->dome_horizon[2] = scene_rendering->sky_dome_horizon[2];
        sr->dome_ground[0]  = scene_rendering->sky_dome_ground[0];
        sr->dome_ground[1]  = scene_rendering->sky_dome_ground[1];
        sr->dome_ground[2]  = scene_rendering->sky_dome_ground[2];
        sr->dome_glow[0]    = scene_rendering->sky_dome_glow[0];
        sr->dome_glow[1]    = scene_rendering->sky_dome_glow[1];
        sr->dome_glow[2]    = scene_rendering->sky_dome_glow[2];
        sr->dome_glow[3]    = scene_rendering->sky_dome_glow_falloff;
        sr->dome_sun[0]     = scene_rendering->sky_dome_sun_size;
        sr->dome_sun[1]     = scene_rendering->sky_dome_sun_softness;
        sr->dome_sun[2]     = scene_rendering->sky_dome_halo_power;
        sr->dome_sun[3]     = scene_rendering->sky_dome_halo_strength;
        sr->dome_ray[0]     = scene_rendering->sky_dome_ray_count;
        sr->dome_ray[1]     = scene_rendering->sky_dome_ray_length;
        sr->dome_ray[2]     = scene_rendering->sky_dome_ray_sharpness;
        sr->dome_ray[3]     = scene_rendering->sky_dome_ray_strength;
        sr->dome_anchor     = scene_rendering->sky_dome_anchor_radius;
        /* GI L1 master: env JCE_GI overrides the scene setting (0 = force
         * off, >0 = force on at that intensity; unset = author's value). */
        {
            static float s_gi_env = -2.0f;
            if (s_gi_env < -1.5f) {
                const char *v = getenv("JCE_GI");
                s_gi_env = (v && v[0]) ? (float)atof(v) : -1.0f;
            }
            sr->gi_dyn_intensity = (s_gi_env >= 0.0f)
                ? s_gi_env : scene_rendering->gi_dynamic;
        }
        sr->dome_sun_col[0] = scene_rendering->sky_dome_sun_color[0];
        sr->dome_sun_col[1] = scene_rendering->sky_dome_sun_color[1];
        sr->dome_sun_col[2] = scene_rendering->sky_dome_sun_color[2];
        sr->dome_sun_dir[0] = scene_rendering->sky_dome_sun_dir[0];
        sr->dome_sun_dir[1] = scene_rendering->sky_dome_sun_dir[1];
        sr->dome_sun_dir[2] = scene_rendering->sky_dome_sun_dir[2];
    } else {
        sr->sky_mode      = JCE_SCENE_SKY_GRADIENT;
        sr->cloud_coverage = 0.0f;   /* no settings => no clouds */
        sr->sky_turbidity = 2.5f;
    }

    /* Capture per-fragment aerial-fog state for this frame. Source = the
     * scene's EXISTING fog_* settings (CANON aerial = fog_*). Default (no
     * settings, or fog_mode NONE) => params.x = 0 => shader no-op (byte-
     * identical baseline). Uploaded in both bind paths via sr_apply_fog_uniforms. */
    {
        memset(&sr->fog_frame, 0, sizeof(sr->fog_frame));
        /* ONE extinction per pixel.
         *
         * The analytic aerial fog below and the volumetric march later in this
         * function derive from the same authored density, and both multiply
         * the surface. Together they give exp(-2*sigma*d) where the scene asked
         * for exp(-sigma*d). Measured on the shipping scene: the volumetric
         * pass ran on all 539 captured frames while fog_mode was EXP2, so the
         * doubling was not a corner case -- it was every frame of every fogged
         * scene.
         *
         * The volumetric solver is the better model of the two (it marches, it
         * has a phase function, it takes shadows), so it wins when it is going
         * to be seen. "Going to be seen" needs both halves: the pass must run
         * -- the same predicate the pass itself uses, evaluated here rather
         * than remembered -- AND the caller must composite it, which only the
         * caller knows. */
        const bool volumetric_owns_the_pixel =
            config && config->composites_volumetric_fog &&
            config->fog_enabled &&
            jce_render_pipeline_is_feature_enabled("volumetric_fog") &&
            config->scene_depth_tex_handle != UINT16_MAX &&
            config->fog_rt_width > 0 && config->fog_rt_height > 0 &&
            sr->pak;
        if (scene_rendering && scene_rendering->fog_mode != JCE_SCENE_FOG_NONE
            && !volumetric_owns_the_pixel) {
            /* A running day/night cycle owns the fog TINT and THICKNESS; the
             * scene keeps ownership of whether fog exists at all and of its
             * start/end distances.  Before this the snapshot's fog_color and
             * fog_density were computed every frame and read by nothing, so a
             * full day/night cycle kept its daytime fog at midnight.  The
             * resolver is a pure function so the policy is unit-tested without
             * a renderer, and an inactive cycle is a bit-identical
             * pass-through. */
            float fog_rgb[3];
            float fog_density = scene_rendering->fog_density;
            jce_time_of_day_resolve_fog(sr->tod_active ? &sr->tod_state : NULL,
                                        scene_rendering->fog_color,
                                        scene_rendering->fog_density,
                                        fog_rgb, &fog_density);

            sr->fog_frame.params[0] = (float)scene_rendering->fog_mode;
            sr->fog_frame.params[1] = fog_density;
            sr->fog_frame.params[2] = scene_rendering->fog_start;
            sr->fog_frame.params[3] = scene_rendering->fog_end;
            /* horizon color + strength (strength reuses ambient_intensity-style
             * authored weight; default to 1.0 so authored fog_color reads fully). */
            sr->fog_frame.color[0] = fog_rgb[0];
            sr->fog_frame.color[1] = fog_rgb[1];
            sr->fog_frame.color[2] = fog_rgb[2];
            sr->fog_frame.color[3] = 1.0f;
            /* warm sun-side tint: nudge the horizon color toward warm; v1 reuses
             * the authored horizon color shifted, keeping the data carrier to the
             * existing fog_* fields (no new fields per CANON). height_falloff
             * drives the Wronski height integral (0 => classic distance fog). */
            sr->fog_frame.color_sun[0] = fog_rgb[0] * 1.15f;
            sr->fog_frame.color_sun[1] = fog_rgb[1] * 1.05f;
            sr->fog_frame.color_sun[2] = fog_rgb[2] * 0.85f;
            sr->fog_frame.color_sun[3] = scene_rendering->fog_height_falloff;
            /* The datum the falloff above is measured from. Until this existed,
             * the aerial path applied the author's falloff about a datum the
             * author did not choose, while the volumetric path applied the same
             * falloff about the one they did -- so the two fog systems in this
             * engine disagreed about where the ground was. */
            sr->fog_frame.height[0] = scene_rendering->fog_height_origin;
        }
        /* else: zeroed => params.x == 0 => apply_aerial_fog early-returns. */
    }

    /* Collect entities.  STATIC (not stack): the list is large and must not live
     * on the stack; rendering is single-threaded/sequential (scene + game
     * viewports render one after another, never concurrently), so a function-
     * static is safe and reused across frames.  `entities` is now a HEAP buffer
     * (EntityList.entities), allocated lazily on the first collect and grown on
     * demand to the scene's entity count (large-world capacity) — no fixed cap.
     * It is a process-lifetime, grow-only buffer (the same lifetime the old BSS
     * fixed array had); reused every frame, count reset below. */
    static EntityList list;
    /* Slice 3 (DOTS floor): cached collect.  On the collect-ALL path (focus
     * cull off — the default) the list is a pure function of the entity roster
     * and the flecs table order, so while (scene, roster_epoch,
     * structural_epoch) are unchanged last frame's list is reused verbatim and
     * the whole each_entity walk is skipped.  The cache state lives with the
     * function-static list (NOT on sr) because the list is shared by every
     * renderer instance — whoever renders next compares against what the list
     * actually holds.  roster_epoch covers create/destroy (flecs swap-remove
     * reorders rows); structural_epoch covers component add/remove + reparent
     * (archetype moves also reorder the walk).  Focus-bounded collects (world
     * streaming) depend on the camera and stay live.  JCE_COLLECT_CACHE=0
     * restores the unconditional walk. */
    static const void *s_col_scene  = NULL;
    static const JceSceneRenderer *s_col_owner = NULL;
    static uint64_t s_col_scene_id, s_col_focus_revision;
    static uint64_t    s_col_roster = 0, s_col_struct = 0, s_col_xform = 0;
    static bool        s_col_all    = false;
    static bool        s_col_valid  = false;
    static float       s_col_fx = 0.0f, s_col_fz = 0.0f, s_col_r2 = 0.0f;
    /* Monotonic list layout counter — the frozen-frame ecull key (slice 4)
     * uses it to prove "the list this ecull[] was built against is the very
     * array still in place" without hashing 150k ids. */
    static uint64_t    s_col_list_gen = 0;
    /* Focus-bounded collect ("draw distance"): when enabled with a positive
     * radius, only entities within (radius + ~70m margin) HORIZONTAL of the
     * focus point are collected, so every downstream pass becomes O(near).
     * Default (cfg memset/zero) → enabled=false → collect all (no regression). */
    SrCollectCtx collect_ctx = {
        .list    = &list,
        .scene   = scene,
        .sr      = sr,
        .fx      = cfg->cull_focus_x,
        .fz      = cfg->cull_focus_z,
        .r2      = 0.0f,
        .enabled = false,
        .prior_count = 0,
        .same_layout = false,
        .complete = true,
    };
    const bool prior_list = s_col_valid && s_col_scene == scene &&
        s_col_scene_id == sr->model_bounds_scene && s_col_owner == sr;
    sr_model_bounds_drain(sr, scene, prior_list ? &list : NULL, s_col_list_gen);
    /* After a cold entry or bounds retirement, collect all once so ecull can
     * rebuild the AABBs. An origin-only fallback could otherwise omit a large
     * surface whose origin is distant but whose bounds reach the focus. */
    if (cfg->cull_focus_enabled && cfg->cull_radius > 0.0f &&
        sr->model_bounds_focus_collect_valid && !sr->model_bounds_deps.fallback) {
        float eff = cfg->cull_radius + 70.0f; /* footprint margin */
        collect_ctx.r2      = eff * eff;
        collect_ctx.enabled = true;
    }
    {
        uint64_t _t0_collect = jce_time_perf_counter();
        jce_perf_phase_add("sr_head", jce_time_perf_to_ms(_t0_head, _t0_collect));
        static int s_col_cache_on = -1;
        if (s_col_cache_on < 0) {
            const char *cv = getenv("JCE_COLLECT_CACHE");
            s_col_cache_on = (cv && cv[0] == '0') ? 0 : 1;
        }
        const uint64_t roster_now = jce_scene_get_roster_epoch(scene);
        const uint64_t struct_now = jce_scene_get_structural_epoch(scene);
        const uint64_t xform_now  = jce_scene_get_xform_counter(scene);
        /* collect-ALL depends only on roster+table order; a focus-bounded
         * collect additionally depends on the focus disc (bit-exact float
         * compare — a still camera repeats them) and on the world AABBs it
         * tested (xform_counter covers every mover incl. physics write-back). */
        bool cache_hit = s_col_cache_on && s_col_valid &&
                         s_col_scene  == (const void *)scene &&
                         s_col_scene_id == sr->model_bounds_scene &&
                         s_col_owner == sr && sr->model_bounds_focus_collect_valid &&
                         s_col_focus_revision == sr->model_bounds_focus_revision &&
                         s_col_roster == roster_now &&
                         s_col_struct == struct_now &&
                         roster_now != 0 &&
                         s_col_all == !collect_ctx.enabled;
        if (cache_hit && collect_ctx.enabled) {
            cache_hit = s_col_owner == sr && sr->model_bounds_focus_collect_valid &&
                        s_col_focus_revision == sr->model_bounds_focus_revision &&
                        s_col_fx == collect_ctx.fx &&
                        s_col_fz == collect_ctx.fz &&
                        s_col_r2 == collect_ctx.r2;
            /* L2: movers bump xform_counter every frame, but the focus test
             * reads the STALE focus-AABB table (updated by the ecull build,
             * not by the move) — so a mover only changes the collect result
             * when its membership actually flips.  Re-evaluate JUST the dirty
             * entities with the cb's own test; all stable => keep the list
             * (and accept the new counter).  Ring overflow (physics/unknown
             * set) or any flip => full re-collect. */
            if (cache_hit && s_col_xform != xform_now) {
                JceEntity ring[1024];
                bool ovf = true;
                uint32_t rn = 0;
                if (jce_scene_internal_dirty_base_matches(scene, s_col_xform))
                    rn = jce_scene_peek_dirty_entities(
                        scene, ring, (uint32_t)(sizeof ring / sizeof ring[0]), &ovf);
                bool stable = !ovf && rn > 0;
                if (stable && sr->eidx_list_gen != s_col_list_gen) {
                    stable = sr_eidx_build(sr, &list);
                    sr->eidx_list_gen = stable ? s_col_list_gen : 0;
                }
                for (uint32_t k = 0; stable && k < rn; k++) {
                    bool in_now = sr_collect_in_focus(sr, scene, ring[k],
                                                      collect_ctx.fx,
                                                      collect_ctx.fz,
                                                      collect_ctx.r2);
                    bool in_list = sr_eidx_find(sr, (uint32_t)ring[k]) >= 0;
                    if (in_now != in_list) stable = false;
                }
                cache_hit = stable;
                if (cache_hit) s_col_xform = xform_now;
            }
        }
        if (!cache_hit) {
            /* A focus change requires a real recollect, but not necessarily a
             * new positional layout. Keep the generation only when every old
             * ID is matched in order, with the same count and cache owner.
             * Transform, enable and component generations remain independent
             * ecull invalidations below; they are not accepted here. */
            collect_ctx.prior_count = list.count;
            collect_ctx.same_layout = s_col_cache_on && prior_list &&
                s_col_list_gen != 0 && roster_now != 0 &&
                s_col_roster == roster_now && s_col_struct == struct_now &&
                s_col_all == !collect_ctx.enabled &&
                sr->model_bounds_focus_collect_valid &&
                s_col_focus_revision == sr->model_bounds_focus_revision &&
                (!collect_ctx.enabled || s_col_r2 == collect_ctx.r2);
            list.count = 0;
            jce_scene_each_entity(scene, collect_entity_cb, &collect_ctx);
            const bool same_layout = collect_ctx.same_layout &&
                collect_ctx.complete && list.count == collect_ctx.prior_count;
            /* JCE_COLLECT_DBG=1: log WHY the cache missed (diagnosis aid). */
            static int s_col_dbg = -1;
            if (s_col_dbg < 0) {
                const char *dv = getenv("JCE_COLLECT_DBG");
                s_col_dbg = (dv && dv[0] == '1') ? 1 : 0;
            }
            if (s_col_dbg) {
                static uint32_t s_dbg_n = 0;
                if ((s_dbg_n++ % 120u) == 0u)
                    LOG_INFO(LOG_TAG,
                             "collect-cache MISS: on=%d focus=%d all=%d scene=%d "
                             "roster %llu->%llu struct %llu->%llu xform %llu->%llu "
                             "focus(%.1f,%.1f,r2 %.0f)->(%.1f,%.1f,r2 %.0f) "
                             "layout_same=%d complete=%d count=%d->%d",
                             s_col_cache_on, (int)collect_ctx.enabled,
                             (int)s_col_all,
                             (int)(s_col_scene == (const void *)scene),
                             (unsigned long long)s_col_roster,
                             (unsigned long long)roster_now,
                             (unsigned long long)s_col_struct,
                             (unsigned long long)struct_now,
                             (unsigned long long)s_col_xform,
                             (unsigned long long)xform_now,
                             (double)s_col_fx, (double)s_col_fz, (double)s_col_r2,
                             (double)collect_ctx.fx, (double)collect_ctx.fz,
                             (double)collect_ctx.r2,
                             (int)same_layout, (int)collect_ctx.complete,
                             collect_ctx.prior_count, list.count);
            }
            s_col_all    = !collect_ctx.enabled;
            s_col_scene  = (const void *)scene;
            s_col_owner = sr;
            s_col_scene_id = sr->model_bounds_scene;
            s_col_focus_revision = sr->model_bounds_focus_revision;
            sr->model_bounds_focus_collect_valid = collect_ctx.complete;
            s_col_roster = roster_now;
            s_col_struct = struct_now;
            s_col_xform  = xform_now;
            s_col_fx = collect_ctx.fx; s_col_fz = collect_ctx.fz;
            s_col_r2 = collect_ctx.r2;
            /* A refused grow must retry even with a stationary camera. A
             * partial list cannot become a permanently cached collection. */
            s_col_valid  = collect_ctx.complete;
            if (!same_layout) s_col_list_gen++;
        }
        jce_perf_phase_add("collect", jce_time_perf_to_ms(_t0_collect, jce_time_perf_counter()));
    }
    uint64_t _t0_animsel = jce_time_perf_counter();   /* sr_animsel: collect -> ecull */

    /* Reset before shadows: every shadow and colour queue flush contributes. */
    memset(&sr->stat_rq, 0, sizeof(sr->stat_rq));
    sr->stat_rq_active = false;

    /* Skybox scan + IBL refresh. */
    /* Shadow-pass terrain counters, reset HERE and not in sr_draw_entities:
     * the shadow pass runs first, so resetting them with the colour-pass
     * counters zeroed them after they had been written and the probe read 0/0
     * every frame. The instrument was broken, not the thing it measured. */
    sr->stat_terrain_shadow_calls  = 0;
    sr->stat_shadow_ladder         = 0;
    sr->stat_terrain_shadow_drawn  = 0;
    sr->stat_terrain_shadow_culled = 0;

    /* One aspect for every cull this frame. */
    {
        const uint32_t aw = cfg->viewport_width, ah = cfg->viewport_height;
        sr->frame_aspect = (aw > 0u && ah > 0u)
                         ? ((float)aw / (float)ah) : (16.0f / 9.0f);
    }

    /* Point at THE scene's environment before anything advances or reads it.
     * Falls back to the renderer-local instance only when there is no scene,
     * so a viewport with nothing in it still has a coherent sky rather than a
     * null dereference. */
    {
        JceEnvironmentState *scene_env = scene ? jce_scene_environment(scene) : NULL;
        sr->env = scene_env ? scene_env : &sr->env_local;
    }

    /* Weather, wind, humidity and the clock -- before the sky bodies below
     * and before every consumer, so nothing reads last frame's state. */
    if (scene_rendering)
        sr_advance_environment_state(sr, scene_rendering, dt_sec);

    /* ── The sky bodies, into THE environment state ──────────────────
     *
     * U2/U3 of the capability matrix. Until now nothing wrote
     * sun_direction_ws or moon_direction_ws, so jce_environment_is_daytime()
     * -- which is nothing but `sun_direction_ws.y > 0` -- answered from the
     * struct's DEFAULT for the whole life of the program. Every consumer of
     * jce_environment_key_direction / _key_illuminance was therefore reading a
     * light that never moved, which is worse than reading nothing: the
     * accessors exist precisely so that "everything that picks a key light
     * uses one predicate", and a frozen predicate makes them agree on the
     * wrong answer instead of disagreeing on the right one.
     *
     * The resolver selects the body that lights geometry. Under time-of-day
     * that body may be the moon, so solar state must retain the actual sun
     * from the snapshot. Authored lights still use the resolver direction.
     *
     * The moon is the antipode of the sun. That is the standard cheap model
     * and it is what jce_environment_default() already encodes -- its sun is
     * (0, 0.9, 0.436) and its moon exactly (0, -0.9, -0.436) -- so deriving it
     * keeps the running state consistent with the documented rest position
     * instead of introducing a third convention. A real lunar ephemeris is a
     * separate feature; writing a WRONG moon would be worse than this one,
     * because the shadow it casts would be defensibly placed and still
     * incorrect.
     *
     * Illuminance follows the same rule as the direction: it is only asserted
     * where there is something to assert it from.
     *
     * Placed after the entity list is collected and before the shadow and
     * fog passes read it. Both non-time-of-day paths of the resolver are
     * guarded on that list, so an earlier call returns false and silently
     * leaves the state at jce_environment_default() -- which is what the
     * first version of this writer did, and the state looked plausible the
     * whole time because the default sun is a perfectly reasonable sun. */
    jce_vec3 cloud_sun = {0};
    jce_vec3 shaft_sun_radiance = {0};
    {
        jce_vec3 to_light, color;
        float    inten = 1.0f;
        if (sr_resolve_primary_dir_light(sr, scene, &list, false, &to_light,
                                         want_screen_shafts ? &color : NULL, &inten)) {
            cloud_sun = to_light;
            if (want_screen_shafts) shaft_sun_radiance = jce_v3_scale(color, inten);
            /* The key can be the moon. Preserve solar identity for sky and
             * daytime predicates; cloud shadowing consumes the selected key. */
            const jce_vec3 solar = sr->tod_active ? sr->tod_state.sun_direction : to_light;
            sr->env->sun_direction_ws  = solar;
            sr->env->moon_direction_ws = jce_v3(-solar.x, -solar.y, -solar.z);
            /* ILLUMINANCE IS DELIBERATELY NOT WRITTEN.
             *
             * The first version here set it to 100000 * inten, and on this
             * scene that produced 460000 lux -- 4.6x clear midday sun --
             * because the resolver's `intensity` is the renderer's own
             * unitless light scalar and 4.6 is simply what the scene author
             * typed. Multiplying a documented photometric constant by it
             * treats two different quantities as the same one because they
             * are both called "intensity", which is exactly the substitution
             * this project has been bitten by before.
             *
             * There is no authored reference anywhere that says what renderer
             * intensity 1.0 is in lux, so the honest state is the module's
             * documented default -- 100000 by day, 0.25 for a full moon --
             * left standing until a real photometric input exists. An absent
             * value that readers can see is absent beats a plausible one they
             * cannot tell is invented. */
            (void)inten;
        }
        /* sanitize() is what guarantees the unit-length and range invariants
         * every reader depends on; the direction above came from a resolver
         * that normalises, but the illuminance did not. */
        jce_environment_sanitize(sr->env);

        /* JCE_DBG_ENV_LOG=<path> -- the whole state, once per frame.
         *
         * A writer is exactly the kind of change that can land, compile, pass
         * every test and do nothing, because its only effect is a field
         * somebody else has not read yet. That already happened here once:
         * the state landed before its writers and rain fell vertically for
         * days without a single failing test. So the writer ships with the
         * instrument that can see it, and the remaining wiring tasks in the
         * capability matrix have something to check themselves against. */
        {
            static SDL_IOStream *s_env_log;
            static int           s_env_tried;
            if (!s_env_tried) {
                const char *e = getenv("JCE_DBG_ENV_LOG");
                s_env_tried = 1;
                if (e && e[0] && e[0] != '0') s_env_log = SDL_IOFromFile(e, "wb");
            }
            if (s_env_log) {
                static uint32_t s_ef;
                /* 320 truncated the line the moment the sky-IBL columns were
                 * added, and snprintf dropped the trailing newline with it --
                 * every frame ran together into one line and the last field
                 * read as garbage. */
                char line[512];
                int n = snprintf(line, sizeof line,
                    "ENV f=%u day=%.4f sun=(%.4f,%.4f,%.4f) moon=(%.4f,%.4f,%.4f) "
                    "daytime=%d keyY=%.4f lux=%.2f wind=(%.3f,%.3f,%.3f)|%.2f gust=%.2f "
                    "hum=%.3f wet=%.3f snow=%.3f tC=%.1f precip=%.3f cloud=%.3f "
                    "cs_valid=%d cs_extent=%.0f sun_held=%d ssao_on=%d ssao_tex=%u want=%d tgt=%d obj=%d pak=%d "
                    "skyibl=%u/%.1fms/work%.1fms aspect=%.4f terr=%u/%u shadow=%u/%u calls=%u ladder=%u dpf=%d wneed=%d\n",
                    s_ef++, (double)sr->env->day_fraction,
                    (double)sr->env->sun_direction_ws.x, (double)sr->env->sun_direction_ws.y,
                    (double)sr->env->sun_direction_ws.z,
                    (double)sr->env->moon_direction_ws.x, (double)sr->env->moon_direction_ws.y,
                    (double)sr->env->moon_direction_ws.z,
                    jce_environment_is_daytime(sr->env) ? 1 : 0,
                    (double)jce_environment_key_direction(sr->env).y,
                    (double)jce_environment_key_illuminance(sr->env),
                    (double)sr->env->wind_direction_ws.x, (double)sr->env->wind_direction_ws.y,
                    (double)sr->env->wind_direction_ws.z, (double)sr->env->wind_speed_mps,
                    (double)sr->env->wind_gust, (double)sr->env->humidity,
                    (double)sr->env->global_wetness,
                    (double)sr->env->snow_amount,
                    (double)sr->env->temperature_c,
                    (double)sr->env->precipitation_rate,
                    (double)sr->env->cloud_coverage,
                    sr->cloud_shadow_valid ? 1 : 0,
                    (double)sr->cloud_shadow_extent,
                    sr->shadow_sun_hold.held ? 1 : 0,
                    sr->ssao_active_frame ? 1 : 0,
                    (unsigned)sr->ssao_ao_idx,
                    (scene_rendering && scene_rendering->ssao_enabled
                     && jce_render_pipeline_is_feature_enabled("ssao")) ? 1 : 0,
                    sr->ssao_valid ? 1 : 0,
                    sr->ssao ? 1 : 0,
                    sr->pak ? 1 : 0,
                    (unsigned)sr->sky_ibl_bakes,
                    (double)sr->sky_ibl_bake_ms,
                    (double)sr->sky_ibl_work_ms,
                    (double)sr->frame_aspect,
                    (unsigned)sr->stat_terrain_chunks_culled,
                    (unsigned)sr->stat_terrain_chunks_total,
                    (unsigned)sr->stat_terrain_shadow_culled,
                    (unsigned)(sr->stat_terrain_shadow_culled
                             + sr->stat_terrain_shadow_drawn),
                    (unsigned)sr->stat_terrain_shadow_calls,
                    (unsigned)sr->stat_shadow_ladder,
                    sr->depth_prepass_frame ? 1 : 0,
                    scene ? (sr_water_needs_depth(scene) ? 1 : 0) : -1);
                if (n > 0) SDL_WriteIO(s_env_log, line, (size_t)n);
                SDL_FlushIO(s_env_log);
            }
        }
    }

    sr_scan_skybox(sr, scene, &list);
    /* After the skybox scan, which is what decides whether a real HDR one
     * owns the IBL, and after the ToD drive that moves the sun. */
    sr_refresh_sky_ibl(sr, scene_rendering);

    const bool want_ssr = !cfg->reduced_pass && scene_rendering && scene_rendering->ssr_enabled &&
                     jce_render_pipeline_is_feature_enabled("ssr") &&
                     cfg->ssr_color_tex_handle != UINT16_MAX;
    /* SSGI reads the same lit colour handle SSR does, for the same reason:
     * it is this frame's shaded output, which is the only place the bounce
     * radiance exists. */
    const bool want_ssgi = !cfg->reduced_pass && scene_rendering && scene_rendering->ssgi_enabled &&
                     jce_render_pipeline_is_feature_enabled("ssgi") &&
                     cfg->ssr_color_tex_handle != UINT16_MAX;
    /* TAA per-object motion: the caller requested a velocity buffer this
     * frame (jce_scene_renderer_set_taa_velocity_enabled).  Extend the
     * pre-pass gate so the depth/G-buffer pass runs (producing velocity)
     * even when SSAO/SSR are both off. */
    const bool want_velocity = !cfg->reduced_pass && sr->taa_want_velocity;
    /* A planar probe picked before this render (the mirror runs first --
     * see jce_scene_renderer_render_planar_reflection) needs the depth AND
     * the normal G-buffer, for the same reason SSR does: its composite
     * reconstructs world position and reads the surface normal to decide
     * which pixels lie on the mirror. */
    const bool want_planar = !cfg->reduced_pass && sr->planar_probe_valid;
    const bool admit_cloud_temporal = view_order_ready && want_cloud_temporal;
    /* Borrow the same target the depth pass will fill before the cloud view.
     * Its handles must be known now while recording the sky draw. */
    const bgfx_texture_handle_t cloud_depth = sr_cloud_temporal_prepare_depth(sr,
        view_id_base, cfg, want_velocity, want_ssr || want_ssgi || want_planar, admit_cloud_temporal);

    /* Sky pass into the main view.
     * Mirrors 0.5.7 gating: in plain WIREFRAME mode skip sky entirely;
     * in WIREFRAME_TEXTURED skip sky unless an HDR skybox is active. */
    const bool sky_drawn = sr_draw_sky_pass(sr, scene, camera, view_id_base, cfg,
        scene_rendering ? scene_rendering->sky_mode : -1, admit_cloud_temporal, cloud_depth);

    /* Editor overlay hook: invoked between sky and entities. Used by
     * the editor to draw the world grid behind scene geometry, matching
     * 0.5.7 ordering. Runtime games leave on_after_sky == NULL. */
    if (cfg->on_after_sky)
        cfg->on_after_sky(view_id_base, sky_drawn, cfg->on_after_sky_ud);

    /* Skinned animation: advance every skeletal pose ONCE here, before the
       shadow pass records draws, caching each world-bone palette so the
       shadow and color passes share the identical pose (no double-advance). */
    sr_update_skinned_anims(sr, scene, &list, dt_sec, camera);

    /* Bone attachments: put every attached entity where its bone now is.
     * HERE and not in the runtime -- the palette this reads was written on
     * the line above, and a runtime pass would read last frame's, so a sword
     * would trail the hand holding it exactly while it is being swung. */
    sr_update_bone_attachments(sr, scene, &list);

    /* GPU crowd instancing (JCE_CROWD_INSTANCE, opt-in): pack every resident
     * skinned palette into the shared per-frame bone texture right after the
     * once-per-frame pose eval, so the color/prepass/shadow batchers can draw a
     * whole same-mesh crowd in one instanced submit.  Env-gated + cap-gated
     * (needs vertex-shader texture sampling) => byte-identical when off. */
    {
        static int s_crowd_inst = -1;
        if (s_crowd_inst < 0) {
            /* Default ON (JCE_CROWD_INSTANCE=0 disables): verified across the
             * crowd chain + byte-identical on scenes without eligible skinned
             * entities, and per-char crowds break on their own past ~1300
             * casters (bgfx matrix-cache exhaustion) — instancing is the path
             * that keeps rendering. */
            const char *e = getenv("JCE_CROWD_INSTANCE");
            s_crowd_inst = !(e && e[0] == '0');
        }
        if (s_crowd_inst && sr->crowd_inst_supported)
            sr_pack_bone_palettes(sr);
    }

    /* 2D sprite animation: advance every SpriteAnimator frame time ONCE here;
       the entity draw loop consumes the cached player's current frame. */
    sr_update_sprite_anims(sr, scene, &list, dt_sec);

    /* Distance/importance light selection (Unity-style): choose the most
       important point/spot lights for this view BEFORE the shadow producer and
       the light gather, so both consume the SAME selected set (index-aligned). */
    sr_select_lights(sr, scene, &list, camera);

    uint64_t _t0_ecull = jce_time_perf_counter();
    jce_perf_phase_add("sr_animsel", jce_time_perf_to_ms(_t0_animsel, _t0_ecull));
    /* Build the per-frame per-entity cull cache ONCE here (after the collect,
     * before the shadow pass).  Every shadow caster loop + the depth/velocity
     * prepass cull would otherwise recompute the SAME world AABB + model resolve
     * (sr_shadow_caster_aabb) ~6×/frame; caching it once and reading sr->ecull[i]
     * at each cull site removes that redundancy (the measured full-load hot path).
     * Indexed identically to list.entities[i].
     *
     * Large-world capacity: GROW ecull to hold >= list.count entries (the entity
     * list itself is now unbounded).  Every downstream sr->ecull[i] access is
     * inside a loop bounded by list.count, so growing here keeps them all in
     * range.  Grown buffer is zeroed (fresh tail) and kept across frames; a scene
     * with <= SR_MAX_ENTITIES entities never grows (initial cap already covers
     * it).  On allocation failure, clamp the build/draw to ecull_cap so we still
     * render the first ecull_cap entities rather than crash. */
    if ((uint32_t)list.count > sr->ecull_cap && sr->ecull) {
        uint32_t new_cap = sr->ecull_cap ? sr->ecull_cap : SR_MAX_ENTITIES;
        while (new_cap < (uint32_t)list.count) {
            if (new_cap > 0x7FFFFFFFu / 2u) { new_cap = (uint32_t)list.count; break; }
            new_cap *= 2u;
        }
        SrEntityCull *grown = (SrEntityCull *)JCE_REALLOC(
            sr->ecull, (size_t)new_cap * sizeof(SrEntityCull));
        jce_mat4 *grown_w = grown
            ? (jce_mat4 *)JCE_REALLOC(sr->ecull_world,
                                      (size_t)new_cap * sizeof(jce_mat4))
            : NULL;
        uint8_t *grown_lb = grown_w
            ? (uint8_t *)JCE_REALLOC(sr->ecull_light_byte, (size_t)new_cap)
            : NULL;
        uint8_t *grown_fb = grown_lb
            ? (uint8_t *)JCE_REALLOC(sr->ecull_fast_byte, (size_t)new_cap)
            : NULL;
        if (grown_lb) {
            memset(grown_lb + sr->ecull_cap, 0,
                   (size_t)(new_cap - sr->ecull_cap));
            sr->ecull_light_byte = grown_lb;
        }
        if (grown_fb) {
            memset(grown_fb + sr->ecull_cap, 0,
                   (size_t)(new_cap - sr->ecull_cap));
            sr->ecull_fast_byte = grown_fb;
        }
        if (grown && grown_w && grown_lb) {
            /* Zero the freshly-grown tails (REALLOC leaves them uninitialised). */
            memset(grown + sr->ecull_cap, 0,
                   (size_t)(new_cap - sr->ecull_cap) * sizeof(SrEntityCull));
            memset(grown_w + sr->ecull_cap, 0,
                   (size_t)(new_cap - sr->ecull_cap) * sizeof(jce_mat4));
            sr->ecull       = grown;
            sr->ecull_world = grown_w;
            sr->ecull_cap   = new_cap;
        } else {
            /* Partial success: keep whichever grew (capacities stay governed
             * by ecull_cap, which we leave unchanged — all arrays remain
             * valid at the OLD capacity). */
            if (grown)   sr->ecull       = grown;
            if (grown_w) sr->ecull_world = grown_w;
            static bool ecull_warned = false;
            if (!ecull_warned) {
                ecull_warned = true;
                LOG_WARN(LOG_TAG, "ecull grow failed at %d entities; "
                                  "clamping render to %u", list.count, sr->ecull_cap);
            }
            /* Clamp the collected list to what ecull can index — every ecull[i]
             * site loops to list.count, so capping the count keeps them safe. */
            if ((uint32_t)list.count > sr->ecull_cap)
                list.count = (int)sr->ecull_cap;
        }
    }

    /* Cross-frame persistent static world cache (M1 #2): reuse a STATIC
     * entity's composed world matrix + world AABB across frames while the scene
     * structural epoch is unchanged.  Disabled (always recompute, old behaviour)
     * by JCE_DISABLE_WCACHE for A/B + as a global safety hatch. */
    static int s_wcache_disabled = -1;
    if (s_wcache_disabled < 0) {
        const char *dv = getenv("JCE_DISABLE_WCACHE");
        s_wcache_disabled = (dv && dv[0] && dv[0] != '0') ? 1 : 0;
    }
    const uint64_t struct_epoch = jce_scene_get_structural_epoch(scene);
    const bool wcache_on = !s_wcache_disabled;
    /* Fix #1 cross-pass render-kind cache gate (JCE_DISABLE_KINDCACHE for A/B). */
    static int s_kindcache_disabled = -1;
    if (s_kindcache_disabled < 0) {
        const char *kcv = getenv("JCE_DISABLE_KINDCACHE");
        s_kindcache_disabled = (kcv && kcv[0] && kcv[0] != '0') ? 1 : 0;
    }
    sr->kindcache_on = !s_kindcache_disabled;
    /* Animation or a synchronous resolver may publish after collection. */
    sr_model_bounds_drain(sr, scene, &list, s_col_list_gen);
    sr_ecull_metadata_begin(sr, scene, s_col_list_gen, struct_epoch);
    /* CSM shadow-cache caster-state key: FNV-1a accumulated over every shadow
     * caster's (entity, xform_gen) so any static-caster move/add/remove flips
     * it; any DYNAMIC caster (physics/character/skeletal — mutated without an
     * xform_gen bump) sets shadow_has_dynamic_caster to force per-frame
     * re-render. Consumed by sr_draw_shadow_pass to skip unchanged cascades. */
    /* Slice 4 (DOTS floor): frozen-frame ecull.  If the frame key — the
     * collect list_gen (same array, same order), xform_counter (no world
     * matrix changed anywhere incl. physics write-back), enable_gen,
     * structural_epoch, and the scene — matches the state this sr last built
     * ecull[] against, the array is provably identical to what a rebuild
     * would produce: skip the whole build, replay the memoized caster
     * key/dynamic flag, and pause the focus/wcache touched bookkeeping with
     * the prunes.  The camera-dependent LOD/fade loop below still runs.
     * JCE_ECULL_FREEZE=0 disables. */
    bool ecull_frozen = false;
    {
        static int s_frz_on = -1;
        if (s_frz_on < 0) {
            const char *fv = getenv("JCE_ECULL_FREEZE");
            s_frz_on = (fv && fv[0] == '0') ? 0 : 1;
        }
        const uint64_t frz_xform  = jce_scene_get_xform_counter(scene);
        /* Fold the component-data generation into the enable key. The cull
         * table memoizes fields, not just existence -- casts_shadow lives in
         * it -- so toggling Cast Shadows on a live entity has to invalidate
         * the freeze or the old value is served forever. Same for anything a
         * future slot caches off a component field. */
        const uint64_t frz_enable = jce_scene_get_enable_gen(scene) * 1000003u
                                  + jce_scene_get_cull_data_gen(scene);
        ecull_frozen = s_frz_on && sr->ecull_frz_valid &&
                       sr->ecull_frz_list_gen == s_col_list_gen &&
                       sr->ecull_frz_xform    == frz_xform &&
                       sr->ecull_frz_enable   == frz_enable &&
                       sr->ecull_frz_struct   == struct_epoch &&
                       sr->ecull_frz_scene    == (const void *)scene;

        /* L2 (DOTS floor): incremental repair.  When ONLY xform moved — the
         * list, enable state, structure and scene all match — the dirty ring
         * names exactly which entities changed (the physics write-back and
         * any ring overflow force *out_overflow).  Rebuild just those slots
         * via the serial miss path (thread-unfriendly caches are fine — the
         * set is tiny) and perturb the caster key so the shadow cache
         * re-renders while movers are live.  Ring drained every non-frozen
         * frame so stale entries never leak into a later repair.
         * JCE_ECULL_INCR=0 disables (movers then rebuild the whole frame). */
        if (!ecull_frozen && s_frz_on && sr->ecull_frz_valid &&
            sr->ecull_frz_list_gen == s_col_list_gen &&
            sr->ecull_frz_enable   == frz_enable &&
            sr->ecull_frz_struct   == struct_epoch &&
            sr->ecull_frz_scene    == (const void *)scene &&
            sr->ecull_frz_xform    != frz_xform) {
            if (sr_ecull_repair_dirty(sr, scene, &list, struct_epoch,
                                       wcache_on, s_col_list_gen, frz_xform))
                goto ecull_build_done;
            /* fall through: full rebuild (ring already drained) */
        } else if (!ecull_frozen) {
            /* Full-rebuild frame for any other reason: drain the ring so
             * stale entries cannot poison a later incremental repair. */
            jce_scene_take_dirty_entities(scene, NULL, 0, NULL);
        }
        sr->ecull_frz_list_gen = s_col_list_gen;
        sr->ecull_frz_xform    = frz_xform;
        sr->ecull_frz_enable   = frz_enable;
        sr->ecull_frz_struct   = struct_epoch;
        sr->ecull_frz_scene    = (const void *)scene;
    }
    if (ecull_frozen) {
        sr->shadow_caster_key         = sr->ecull_frz_caster_key;
        sr->shadow_static_caster_key  = sr->ecull_frz_static_caster_key;
        sr->shadow_has_dynamic_caster = sr->ecull_frz_dyn;
        sr->frame_list_gen = s_col_list_gen;
        goto ecull_build_done;
    }
    /* Component/enable edits can change geometry or participation without
     * changing a transform generation. Share that exact rebuild cohort. */
    const uint64_t caster_seed = sr_shadow_fold_part(1469598103934665603ull,
        sr_ecull_mix64(sr->ecull_frz_enable));
    sr->shadow_caster_key = caster_seed;
    sr->shadow_static_caster_key = caster_seed;
    sr->shadow_has_dynamic_caster = false;
    sr_ecull_reset_dynamic_list(sr);
    sr->cull_movers_count = -1;              /* full rebuild: movers unknown */
    sr->frame_list_gen = s_col_list_gen;
    {
        /* Slice 2 (DOTS floor): latch whether any EditorMeta.enabled flag has
         * flipped since the last build (scene-wide enable_gen).  Unchanged =>
         * the hit path trusts cached kc_enabled and skips the per-entity
         * EditorMeta probe; a flip re-checks every hit entity this build and
         * re-latches.  Multi-viewport safe: the second build in the same frame
         * sees the same gen and trusts values the first build just re-checked. */
        static int s_enable_gen_on = -1;
        if (s_enable_gen_on < 0) {
            const char *ev = getenv("JCE_ENABLE_GEN");
            s_enable_gen_on = (ev && ev[0] == '0') ? 0 : 1;
        }
        const uint64_t en_gen = jce_scene_get_enable_gen(scene);
        sr->ecull_trust_enable = s_enable_gen_on && sr->kindcache_on &&
                                 en_gen != 0 &&
                                 en_gen == sr->ecull_last_enable_gen &&
                                 (const void *)scene == sr->ecull_last_enable_scene;
        sr->ecull_last_enable_gen   = en_gen;
        sr->ecull_last_enable_scene = (const void *)scene;
    }
    {
        /* Slice 5 (per-entity floor): fan the wcache-hit fast path out across
         * the job system.  Hits are pure reads (wcache linear probe, xform-gen
         * lookup, EditorMeta enabled check) + disjoint ecull[eci] writes, so
         * chunks never contend; misses (model/mesh resolve caches — NOT
         * thread-safe) are recorded per chunk and replayed serially after the
         * join.  Steady-state static scenes are ~100% hits => near-linear
         * speedup; first frame / structural edits fall back to the serial
         * replay exactly like the old loop.  The shadow-caster key is a
         * commutative XOR of mixed per-caster hashes (order-independent so
         * chunk parts merge deterministically); the key only feeds the
         * frame-over-frame change test, so the formula change just forces one
         * shadow re-render on the first frame after this commit.
         * JCE_DISABLE_ECULL_PAR=1 restores the serial walk. */
        static int s_ecull_par_disabled = -1;
        if (s_ecull_par_disabled < 0) {
            const char *pv = getenv("JCE_DISABLE_ECULL_PAR");
            s_ecull_par_disabled = (pv && pv[0] && pv[0] != '0') ? 1 : 0;
        }
        JceThreadPool *ecull_pool =
            s_ecull_par_disabled ? NULL : jce_thread_pool_shared();
        bool ecull_par = wcache_on && ecull_pool &&
                         jce_thread_pool_worker_count(ecull_pool) > 1 &&
                         list.count >= (int)SR_ECULL_PAR_CHUNK;
        uint32_t n_chunks = 0;
        if (ecull_par) {
            n_chunks = ((uint32_t)list.count + SR_ECULL_PAR_CHUNK - 1u) /
                       SR_ECULL_PAR_CHUNK;
            /* The buffer must span WHOLE chunk-strided segments (the focus-
             * insert queue fills each segment from its back). */
            const uint32_t need_slots = n_chunks * SR_ECULL_PAR_CHUNK;
            if (sr->ecull_par_cap < need_slots) {
                uint32_t nc = sr->ecull_par_cap ? sr->ecull_par_cap : 8192u;
                while (nc < need_slots) nc *= 2u;
                uint32_t *nm = (uint32_t *)JCE_REALLOC(
                    sr->ecull_miss, (size_t)nc * sizeof(uint32_t));
                if (nm) { sr->ecull_miss = nm; sr->ecull_par_cap = nc; }
            }
            if (sr->ecull_par_chunk_cap < n_chunks) {
                uint32_t cc = sr->ecull_par_chunk_cap ? sr->ecull_par_chunk_cap
                                                      : 64u;
                while (cc < n_chunks) cc *= 2u;
                uint32_t *ncnt = (uint32_t *)JCE_REALLOC(
                    sr->ecull_miss_counts, (size_t)cc * sizeof(uint32_t));
                uint64_t *nkp = (uint64_t *)JCE_REALLOC(
                    sr->ecull_key_parts, (size_t)cc * sizeof(uint64_t));
                if (ncnt) sr->ecull_miss_counts = ncnt;
                if (nkp)  sr->ecull_key_parts   = nkp;
                if (ncnt && nkp) sr->ecull_par_chunk_cap = cc;
            }
            if (sr->ecull_par_cap < need_slots ||
                sr->ecull_par_chunk_cap < n_chunks)
                ecull_par = false;   /* OOM => serial fallback */
        }

        if (ecull_par) {
            SrEcullBuildCtx bctx;
            bctx.sr = sr; bctx.scene = scene; bctx.list = &list;
            bctx.struct_epoch = struct_epoch;
            uint64_t _t0_ehit = jce_time_perf_counter();
            jce_thread_pool_parallel_for_named(
                ecull_pool, "scene.entity-cull", (uint32_t)list.count,
                SR_ECULL_PAR_CHUNK, sr_ecull_hit_range, &bctx);
            uint64_t _t0_emiss = jce_time_perf_counter();
            jce_perf_phase_add("ecull_hit",
                               jce_time_perf_to_ms(_t0_ehit, _t0_emiss));
            /* Merge per-chunk key parts, then replay misses serially: wcache
             * misses (segment front) rebuild + store; focus-insert requests
             * (segment back, packed in the count's high half) re-insert a
             * pruned focus entry from the already-built ecull[eci]. */
            for (uint32_t ci = 0; ci < n_chunks; ci++) {
                sr->shadow_caster_key =
                    sr_shadow_fold_part(sr->shadow_caster_key,
                                        sr->ecull_key_parts[ci]);
                /* Every hit is static; the same additive partial folds both. */
                sr->shadow_static_caster_key =
                    sr_shadow_fold_part(sr->shadow_static_caster_key,
                                        sr->ecull_key_parts[ci]);
                const uint32_t  packed = sr->ecull_miss_counts[ci];
                const uint32_t  mn_c   = packed & 0xFFFFu;
                const uint32_t  fn_c   = packed >> 16;
                const uint32_t *seg  = sr->ecull_miss + ci * SR_ECULL_PAR_CHUNK;
                for (uint32_t k = 0; k < mn_c; k++)
                    sr_ecull_build_miss(sr, scene, &list, (int)seg[k],
                                        struct_epoch, wcache_on);
                for (uint32_t k = 0; k < fn_c; k++) {
                    const uint32_t eci = seg[SR_ECULL_PAR_CHUNK - 1u - k];
                    sr_focus_aabb_store(sr, list.entities[eci],
                                        sr->ecull[eci].wmin,
                                        sr->ecull[eci].wmax);
                }
            }
            jce_perf_phase_add("ecull_miss",
                               jce_time_perf_to_ms(_t0_emiss, jce_time_perf_counter()));
        } else {
            for (int eci = 0; eci < list.count; eci++) {
                JceEntity e = list.entities[eci];
                /* Per-entity transform gen (dynamic-opt): a hit must match BOTH
                 * the global epoch AND this, so a moving entity invalidates only
                 * itself.  Returns 0 instantly when no entity has ever moved. */
                const uint64_t e_gen = jce_scene_entity_xform_gen(scene, e);
                if (wcache_on && sr->ecull_metadata_trusted) {
                    SrWorldCacheEntry *hit =
                        sr_wcache_find(sr, e, struct_epoch, e_gen);
                    if (hit) {
                        sr_ecull_copy_hit(sr, scene, e, eci, hit);
                        if (sr->ecull[eci].casts_shadow) {
                            sr->shadow_caster_key =
                                sr_shadow_fold_caster(sr->shadow_caster_key,
                                                      (uint64_t)e, e_gen);
                            sr->shadow_static_caster_key =
                                sr_shadow_fold_caster(sr->shadow_static_caster_key,
                                                      (uint64_t)e, e_gen);
                        }
                        hit->touched = true;   /* keep alive through the prune */
                        if (sr->ecull[eci].has_aabb)
                            sr_focus_aabb_store(sr, e,
                                                sr->ecull[eci].wmin,
                                                sr->ecull[eci].wmax);
                        continue;
                    }
                }
                sr_ecull_build_miss(sr, scene, &list, eci, struct_epoch,
                                    wcache_on);
            }
        }
    }

    /* Focus-AABB persistence (EVERY collected entity's world AABB, static OR
     * dynamic — what keeps a world-spanning entity resident when the focus
     * moves off-centre) is FUSED into the build above (slice 6): the serial
     * paths full-store (insert-capable), the parallel hit path overwrite-only
     * refreshes.  Entities whose AABB couldn't be resolved (has_aabb==false)
     * are intentionally NOT stored: with no bounds the collect can only fall
     * back to the origin distance test for them. */
    uint64_t _t0_eprune = jce_time_perf_counter();
    sr_focus_aabb_maybe_prune(sr);
    if (wcache_on) {
        /* Amortized prune: full sweep when the structural epoch changed (mass
         * invalidation) or the table crossed 75% load; otherwise leave stale
         * entries for the epoch-gated find to skip (avoids cross-viewport
         * ping-pong — see sr_wcache_maybe_prune). */
        bool epoch_changed = (sr->wcache_epoch != struct_epoch);
        bool full = sr->wcache_cap &&
                    (sr->wcache_count * 4u >= sr->wcache_cap * 3u);
        if (epoch_changed || full)
            sr_wcache_maybe_prune(sr, struct_epoch, true);
        sr->wcache_epoch = struct_epoch;
    }
    jce_perf_phase_add("ecull_prune",
                       jce_time_perf_to_ms(_t0_eprune, jce_time_perf_counter()));

    /* Memoize the freshly built caster key for the frozen-frame replay. */
    sr->ecull_frz_caster_key = sr->shadow_caster_key;
    sr->ecull_frz_static_caster_key = sr->shadow_static_caster_key;
    sr->ecull_frz_dyn        = sr->shadow_has_dynamic_caster;
    sr->ecull_frz_valid      = true;

ecull_build_done:;
    sr_ecull_metadata_commit(sr);

    /* In-asset auto-LOD (P1 #6): compute each entity's LOD level ONCE here —
     * AFTER ecull[*].world is populated (used for the camera distance), BEFORE
     * both the shadow and color passes — so they bind the SAME level and the
     * cast silhouette matches the rendered LOD.  Always runs (camera-dependent;
     * a wcache world hit does not memo the LOD).  No LODGroup => level 0 =>
     * byte-identical to the pre-LOD path. */
    uint64_t _t0_eclod = jce_time_perf_counter();
    /* Slice 5b (DOTS floor): with ZERO LODGroup components in the scene
     * (ecs_count_id, O(1)) and the streaming fade clock stopped, this loop
     * only ever writes the same three constants per entity and no-ops the
     * fade touch — so write the constants once per list generation and skip
     * the 150k walk entirely.  Any LODGroup add or fade activation drops
     * straight back to the per-frame loop (camera-dependent LOD must run
     * every frame when members exist).  JCE_LOD_DENSE=0 disables. */
    static int s_lod_dense_on = -1;
    if (s_lod_dense_on < 0) {
        const char *lv = getenv("JCE_LOD_DENSE");
        s_lod_dense_on = (lv && lv[0] == '0') ? 0 : 1;
    }
    /* The `sr->fade_time <= 0.0f` term is gone on purpose.
     *
     * It made this fast path surrender in exactly the scene it was written
     * for: fade_time only advances while streaming is running, so a large
     * streamed world — the dense case — always took the slow branch. Measured
     * on street_demo with 200k entities: ec_lod 10.06 ms/frame, 38% of
     * scene_render, for a scene with no LODGroup at all. The same workload in
     * a non-streaming scene took the fast path and ec_lod fell off the
     * profile entirely (33.2 ms/frame -> 16.4 ms).
     *
     * The term existed because the slow loop also touched every resident
     * entity's streaming-fade row to stop the prune reclaiming it. Finished
     * rows are now prune-immune (sr_fade_state_prune), so nothing has to walk
     * the scene to keep them, and newly visible entities still get stamped
     * where they always were — in the color pass, at O(visible). */
    if (s_lod_dense_on && jce_scene_count_lod_groups(scene) == 0) {
        if (sr->lod_consts_list_gen != s_col_list_gen) {
            for (int eci = 0; eci < list.count; eci++) {
                sr->ecull[eci].lod_level  = 0;
                sr->ecull[eci].lod_culled = false;
                sr->ecull[eci].lod_fade   = 1.0f;
            }
            sr->lod_consts_list_gen = s_col_list_gen;
        }
    } else if (s_lod_dense_on) {
        /* A scene with LODGroups used to force the FULL per-entity walk, so
         * one LODGroup anywhere made all 200k entities pay a
         * jce_scene_has_lod_group() ECS lookup every frame — 10.16 ms on
         * street_demo, for a set where almost nothing has a LODGroup at all.
         * Standard engines keep LOD-relevant primitives in their own list
         * rather than asking every object each frame.
         *
         * Same result, O(LODGroup members) per frame: write the constants for
         * everyone once per list generation (as the no-LODGroup path already
         * did), then re-query membership only when the entity list or the
         * scene's structural epoch changes — the same two events that can add
         * or remove a LODGroup — and touch only the members after that. */
        /* Keyed on the structural epoch AND the live LODGroup count. The
         * epoch's contract covers component add/remove, but it is bumped by
         * callers invoking jce_scene_invalidate_world_cache — a path this
         * cache's correctness should not depend on. ecs_count_id is O(1) and
         * changes on any add or remove, so it closes that gap for free. */
        const uint64_t epoch =
            jce_scene_get_structural_epoch(scene)
            ^ ((uint64_t)jce_scene_count_lod_groups(scene) << 40);
        if (sr->lod_consts_list_gen != s_col_list_gen) {
            for (int eci = 0; eci < list.count; eci++) {
                sr->ecull[eci].lod_level  = 0;
                sr->ecull[eci].lod_culled = false;
                sr->ecull[eci].lod_fade   = 1.0f;
            }
            sr->lod_consts_list_gen = s_col_list_gen;
        }
        if (sr->lod_member_list_gen != s_col_list_gen ||
            sr->lod_member_epoch != epoch) {
            uint32_t n = 0u;
            if (sr->lod_member_cap < (uint32_t)list.count) {
                uint32_t cap = list.count > 0 ? (uint32_t)list.count : 1u;
                int32_t *m = (int32_t *)JCE_REALLOC(sr->lod_members,
                                                    (size_t)cap * sizeof(int32_t));
                if (m) { sr->lod_members = m; sr->lod_member_cap = cap; }
            }
            if (sr->lod_members) {
                for (int eci = 0; eci < list.count &&
                                  n < sr->lod_member_cap; eci++) {
                    if (jce_scene_has_lod_group(scene, list.entities[eci]))
                        sr->lod_members[n++] = eci;
                }
            }
            sr->lod_member_count    = n;
            sr->lod_member_list_gen = s_col_list_gen;
            sr->lod_member_epoch    = epoch;
        }
        for (uint32_t mi = 0; mi < sr->lod_member_count; mi++) {
            const int eci = (int)sr->lod_members[mi];
            if (eci >= 0 && eci < list.count)
                sr_compute_entity_lod(sr, scene, camera, list.entities[eci], eci);
        }
    } else {
        sr->lod_consts_list_gen = 0;   /* constants no longer authoritative */
        for (int eci = 0; eci < list.count; eci++) {
            sr_compute_entity_lod(sr, scene, camera, list.entities[eci], eci);
            /* Touch the streaming fade-in entry for EVERY resident entity here
             * (not only those that survive frustum/occlusion culling to the
             * draw call), so a momentarily-culled entity keeps its first-seen
             * stamp instead of being pruned and re-dithering when it
             * reappears.  No-op while fade_time==0 (non-streaming / still
             * scene → byte-identical). */
            sr_fade_factor_for_entity(sr, (uint32_t)list.entities[eci]);
            /* Fix #1 (rank-1): render-kind classify moved UP into the ecull
             * build loop (miss → classify+cache; hit → reuse cached). */
        }
    }
    sr_lod_state_prune(sr);
    /* JCE_DBG_LOD_STATS=1: histogram of the levels this pass actually chose.
     * Screenshots cannot verify a LOD change here — the capture is not
     * deterministic frame to frame (two runs of the SAME build differ), so a
     * pixel compare answers a different question than "did the selection
     * change". This compares the selection itself. */
    {
        static int s_lod_stats = -1;
        if (s_lod_stats < 0) {
            const char *lv = getenv("JCE_DBG_LOD_STATS");
            s_lod_stats = (lv && lv[0] && lv[0] != '0') ? 1 : 0;
        }
        if (s_lod_stats) {
            static uint32_t s_frames;
            if ((++s_frames % 120u) == 0u) {
                uint32_t lv[8] = {0}, culled = 0u;
                uint32_t rk[5] = {0};   /* OTHER/PRIM_MESH/DISABLED/MODEL/NO_DRAW */
                for (int eci = 0; eci < list.count; eci++) {
                    const uint8_t l = sr->ecull[eci].lod_level;
                    lv[l < 8u ? l : 7u]++;
                    if (sr->ecull[eci].lod_culled) culled++;
                    if (sr->ecull[eci].render_kind < 5) rk[sr->ecull[eci].render_kind]++;
                }
                LOG_INFO(LOG_TAG,
                    "lod-stats: entities=%d members=%u | L0=%u L1=%u L2=%u "
                    "L3=%u L4+=%u | culled=%u | kind: other=%u prim=%u "
                    "disabled=%u model=%u no_draw=%u | kindcache=%d",
                    list.count, sr->lod_member_count,
                    lv[0], lv[1], lv[2], lv[3],
                    lv[4] + lv[5] + lv[6] + lv[7], culled,
                    rk[0], rk[1], rk[2], rk[3], rk[4], (int)sr->kindcache_on);
                LOG_INFO(LOG_TAG,
                    "cull-stats: visible=%u culled=%u of %u | ecull %u B/entity = %.1f MB/frame | gpu_driven=%d supported=%d first_of_bgfx_frame=%d",
                    sr->stat_visible_entities, sr->stat_culled_entities,
                    sr->stat_total_entities, (unsigned)sizeof(SrEntityCull),
                    (double)sizeof(SrEntityCull) * (double)list.count
                        / 1048576.0,
                    (int)sr->gpu_driven_frame,
                    (int)jce_gpu_scene_is_supported(sr->gpu_scene),
                    (int)!(sr->gpu_scene_frame_valid &&
                           sr->gpu_scene_frame ==
                           jce_renderer_get_frame_index(sr->renderer)));
            }
        }
    }
    jce_perf_phase_add("ec_lod", jce_time_perf_to_ms(_t0_eclod, jce_time_perf_counter()));
    jce_perf_phase_add("ecull", jce_time_perf_to_ms(_t0_ecull, jce_time_perf_counter()));

    /* Grass colour/depth read the same scene clock before either submits.
     * Rendering a second viewport must not advance a private wind clock. */
    sr->grass_time = sr->env && isfinite(sr->env->world_time_seconds)
        ? (float)sr->env->world_time_seconds : 0.0f;

    /* Shadow passes (do them BEFORE entity pass so PBR can sample). */
    sr->trace_sh_batch_instances = 0u;
    sr->trace_sh_batch_flushes = 0u;
    sr->trace_sh_sort_bypasses = 0u;
    {
        uint64_t _t0_shadow = jce_time_perf_counter();
        if (cfg->draw_shadows) {
            const uint64_t snow_key = sr_terrain_snow_shadow_key(sr, scene, &list);
            if (snow_key != sr->shadow_terrain_snow_key) {
                sr->shadow_terrain_snow_key = snow_key;
                for (uint32_t c = 0; c < JCE_CSM_MAX_CASCADES; ++c)
                    sr->shadow_cache_valid[c] = false;
            }
            if (snow_key != 0) {
                sr->shadow_caster_key = sr_shadow_fold_part(sr->shadow_caster_key, snow_key);
                sr->shadow_static_caster_key = sr_shadow_fold_part(sr->shadow_static_caster_key, snow_key);
            }
            const uint64_t foliage_key = sr_prepare_scatter_shadows(sr, scene, &list);
            sr->shadow_caster_key = sr_shadow_fold_part(sr->shadow_caster_key, foliage_key);
            sr->shadow_static_caster_key =
                sr_shadow_fold_part(sr->shadow_static_caster_key, foliage_key);
            uint64_t grass_key = 0u;
            const bool grass_complete = sr_prepare_grass_shadows(
                sr, scene, &list, camera, &grass_key);
            sr->shadow_caster_key = sr_shadow_fold_part(sr->shadow_caster_key, grass_key);
            sr->shadow_static_caster_key =
                sr_shadow_fold_part(sr->shadow_static_caster_key, grass_key);
            const uint64_t cluster_key = sr_prepare_foliage_cluster_shadows(sr, scene, &list);
            sr->shadow_caster_key = sr_shadow_fold_part(sr->shadow_caster_key, cluster_key);
            sr->shadow_static_caster_key =
                sr_shadow_fold_part(sr->shadow_static_caster_key, cluster_key);
            if (!grass_complete) {
                for (uint32_t c = 0u; c < JCE_CSM_MAX_CASCADES; ++c)
                    sr->shadow_cache_valid[c] = false;
            }
            /* Determine viewport from camera bounds — if absent, assume 16:9. */
            uint32_t vp_w = cfg->viewport_width ? cfg->viewport_width : 1920, vp_h = cfg->viewport_height ? cfg->viewport_height : 1080;
            float shadow_distance = cfg->shadow_distance;
            float split_lambda = cfg->csm_split_lambda;
            if (shadow_distance <= 0.0f && scene_rendering)
                shadow_distance = scene_rendering->shadow_distance;
            if (split_lambda < 0.0f)
                split_lambda = scene_rendering ? scene_rendering->split_lambda : 0.7f;
            sr_draw_shadow_pass(sr, scene, camera, &list, view_id_base,
                                vp_w, vp_h, shadow_distance, split_lambda);
            /* P1 — local (spot) shadow atlas producer, after the directional/CSM
               pass and before the entity/color pass that samples it. */
            uint16_t local_quality_size = sr->shadow_map_size;
            /* Preserve renderer/scene/editor choices and the full quality tier.
             * The integrated hard-filter tier can use the finer cube layout
             * when the actual scene is small enough to budget local shadows. */
            if (local_quality_size == 1024u && cfg->shadow_map_size == 0 &&
                !shadow_resolution_override && !shadow_filter_override &&
                sr->shadow_filter_tier < 0.5f &&
                jce_renderer_get_tier() >= JCE_GPU_TIER_MEDIUM &&
                (!scene_rendering || (scene_rendering->shadow_resolution > sr->shadow_map_size &&
                    scene_rendering->soft_shadow_mode == JCE_SCENE_SOFT_SHADOW_PCF))) {
                const bgfx_caps_t *caps = bgfx_get_caps();
                const bgfx_stats_t *stats = bgfx_get_stats();
                /* Allow for the new target while the old target is still live. */
                if (caps && (sr->local_atlas_size == 2048u || !stats ||
                    stats->gpuMemoryMax <= 0 || stats->gpuMemoryUsed < 0 ||
                    stats->gpuMemoryMax - stats->gpuMemoryUsed >= 16 * 1024 * 1024))
                    local_quality_size = sr_local_atlas_quality_size(local_quality_size,
                        caps->limits.maxTextureSize, cfg->viewport_width, cfg->viewport_height);
            }
            sr_draw_local_shadow_pass(sr, scene, &list, view_id_base, local_quality_size);
        } else {
            sr->shadow_use_csm = false; sr->last_csm_valid = false;
            sr->frame_local_active = false;
        }
        jce_perf_phase_add("shadow_gather", jce_time_perf_to_ms(_t0_shadow, jce_time_perf_counter()));
    }

    {
        const int profile_cloud_shadow = jce_perf_phase_enabled();
        const uint64_t cloud_shadow_start = profile_cloud_shadow
            ? jce_time_perf_counter() : 0u;
        sr_update_cloud_shadow_frame(sr, scene, camera, scene_rendering, cloud_sun,
                                    cfg->reduced_pass, sky_drawn);
        if (profile_cloud_shadow)
            jce_perf_phase_add("sr_cloud_shadow",
                jce_time_perf_to_ms(cloud_shadow_start, jce_time_perf_counter()));
    }

    /* SSAO: camera depth pre-pass + screen-space AO (gated on the scene's
     * authored ssao_enabled + the pipeline feature flag; OFF => byte-identical).
     * Runs after shadows, before the entity/color pass that samples it.  The
     * result is bound into the PBR AO sampler stage in the material build, and
     * u_ssaoParams (set before sr_draw_entities) switches the shader to
     * screen-UV AO sampling. */
    sr->ssao_active_frame = false;
    sr->ssr_active_frame  = false;
    /* SSGI belongs in this list for the same reason the other three do, and it
     * was the one missing from it.  It was only ever cleared in the release
     * block below, which needs `!want_ssgi` -- so a frame that WANTED SSGI and
     * failed to get it (jce_ssgi_create returned NULL: no shader in the pak, no
     * RT) left the flag at last frame's `true`, and the composite then added a
     * render target nothing had written this frame. */
    sr->ssgi_active_frame = false;
    sr->velocity_valid_frame = false;
    sr->depth_prepass_frame  = false;
    sr->depth_history_reused = false;
    {
        /* A reduced pass renders colour and nothing else -- see
         * JceSceneRenderConfig::reduced_pass for why this is about shared
         * STATE and view arithmetic, not about looks. */
        const bool reduced = cfg->reduced_pass;
        bool want_ssao = !reduced && scene_rendering && scene_rendering->ssao_enabled &&
                         jce_render_pipeline_is_feature_enabled("ssao");
        /* JCE_FORCE_SSAO: force the depth pre-pass on even when the scene's
         * render-settings are bypassed (e.g. JCE_DBG_VISTA) — needed to A/B the
         * Hi-Z occlusion cull headless, which reads the SSAO depth prepass. */
        {
            static int s_force_ssao = -1;
            if (s_force_ssao < 0) { const char *v = getenv("JCE_FORCE_SSAO");
                                    s_force_ssao = (v && v[0] && v[0] != '0') ? 1 : 0; }
            /* ...but never in a reduced pass: JCE_FORCE_SSAO exists to A/B the
             * MAIN view headless, and honouring it here would put the second
             * render's depth into the target the main one reads. */
            if (s_force_ssao && !reduced) want_ssao = true;
        }
        /* Water is the fourth requester of this pass, on equal footing with
         * the other three -- see sr_water_needs_depth above for why it has to
         * be, and why the predicate is clarity alone. */
        /* The desktop GL 2.1 stock water program has no depth sampler. */
        const bool want_water_depth = !reduced && !sr->sky_legacy_gl21 &&
                                      sr_water_needs_depth(scene);
        /* SSAO (base+2/+3) and SSR (base+18 ray-march, base+19 composite) now
         * use disjoint view slots, so they coexist in the same frame.  Both
         * share the base+1 depth/normal G-buffer pre-pass.  For the scene view
         * the editor relocates postfx above base+19 so base+18/+19 stay free;
         * the game view already has them free between its UI (base+17) and
         * postfx (base+20). */

        if ((BGFX_HANDLE_IS_VALID(cloud_depth) ||
             sr_wants_depth_prepass(want_ssao, want_ssr, want_velocity,
                                   want_water_depth, want_ssgi, want_planar))
            && camera && sr->pak) {
            uint32_t sw = cfg->viewport_width  ? cfg->viewport_width  : 1920;
            uint32_t sh = cfg->viewport_height ? cfg->viewport_height : 1080;
            float    aspect = (sw && sh) ? ((float)sw / (float)sh) : (16.0f / 9.0f);
            if (!BGFX_HANDLE_IS_VALID(cloud_depth))
                sr_ensure_ssao_target(sr, view_id_base, sw, sh, want_velocity, want_ssr || want_ssgi || want_planar);
            if (sr->ssao_valid) {
                /* TAA velocity: this render's un-jittered view*proj for the
                 * velocity shaders, plus THIS VIEWPORT's previous-frame view*proj
                 * (prev) for the reprojection.  Computed from the CLEAN camera
                 * (no jitter), matching the prepass's jce_camera_view/proj.
                 * prev is read from this viewport's own slot (so the other
                 * viewport's camera can't clobber it -> correct per-view motion,
                 * order-independent), THEN the slot is rolled to this frame's VP
                 * for next frame. */
                /* The probe's own copy, unconditional -- see the field. */
                if (want_planar) {
                    sr->last_viewport_aspect = aspect;
                    jce_mat4 pvw = jce_camera_view(camera);
                    jce_mat4 ppj = jce_camera_proj(camera, aspect,
                                                   sr->homogeneous_depth);
                    jce_mat4 pvp = jce_m4_multiply(&ppj, &pvw);
                    sr->planar_probe_inv_vp = jce_m4_inverse(&pvp);
                    sr->planar_probe_inv_vp_valid = true;
                }
                if (want_velocity) {
                    int vp_slot = cfg->viewport_id;
                    if (vp_slot < 0 || vp_slot >= JCE_SR_VIEWPORT_SLOTS) vp_slot = 0;
                    jce_mat4 cvw = jce_camera_view(camera);
                    jce_mat4 cpj = jce_camera_proj(camera, aspect, sr->homogeneous_depth);
                    jce_mat4 cvp = jce_m4_multiply(&cpj, &cvw);
                    memcpy(sr->cur_view_proj, cvp.raw[0], sizeof(float) * 16);
                    /* prev = this slot's last frame VP (first frame: prev=cur). */
                    memcpy(sr->frame_prev_vp,
                           sr->prev_view_proj_valid[vp_slot]
                               ? sr->prev_view_proj_cache[vp_slot]
                               : cvp.raw[0],
                           sizeof(float) * 16);
                    /* Roll this slot for next frame. */
                    memcpy(sr->prev_view_proj_cache[vp_slot], cvp.raw[0],
                           sizeof(float) * 16);
                    sr->prev_view_proj_valid[vp_slot] = true;
                }
                /* Shared camera depth pre-pass (base+1). The view remap runs
                 * this geometry-only producer before base+0, so water and soft
                 * particles can read this camera's depth in the color pass.
                 * SSR/SSGI still run after color and read its current lit RT.
                 * SSAO retains base+2/+3 and the color pass's prior AO input. */
                uint64_t _t0_prepass = jce_time_perf_counter();
                /* want_normals, not want_ssr: SSGI reads the normal target
                 * too, and passing only SSR's answer is what made SSGI gather
                 * a constant normal at every pixel. */
                sr_draw_depth_prepass(sr, scene, camera, &list, view_id_base, sw, sh,
                                      want_ssr || want_ssgi || want_planar);
                jce_perf_phase_add("prepass", jce_time_perf_to_ms(_t0_prepass, jce_time_perf_counter()));
                if (want_velocity) {
                    /* Bind the velocity buffer into the shared scene postfx so
                     * its TAA resolve reprojects with per-object motion (the
                     * scene view path uses sr->postfx_pipeline directly; the
                     * game view path binds it onto its own pipeline via
                     * jce_scene_renderer_get_velocity_texture()). */
                    if (sr->postfx_pipeline && sr->velocity_valid_frame) {
                        JceTextureHandle vt = { sr->ssao_velocity_tex.idx };
                        jce_postfx_set_taa_motion_tex(sr->postfx_pipeline, vt);
                    }
                }

                /* Cleared every frame BEFORE the pass can set it.  Left
                 * sticky, a frame that turns SSAO off would keep the flag true
                 * and the PBR pass would keep sampling green from a target that
                 * is no longer being written -- a stale contact shadow frozen
                 * onto a moving scene. */
                sr->contact_shadow_frame = false;

                if (want_ssao) {
                    if (!sr->ssao) {
                        JceSsaoDesc sd; memset(&sd, 0, sizeof sd);
                        sd.pak = sr->pak; sd.width = (int)sw; sd.height = (int)sh;
                        sr->ssao = jce_ssao_create(&sd);
                    } else {
                        jce_ssao_resize(sr->ssao, (int)sw, (int)sh);
                    }
                    if (sr->ssao) {
                        JceSsaoParams sp = jce_ssao_default_params();
                        if (scene_rendering->ssao_radius    > 0.0f) sp.radius    = scene_rendering->ssao_radius;
                        if (scene_rendering->ssao_intensity > 0.0f) sp.intensity = scene_rendering->ssao_intensity;
                        sp.near_plane = jce_camera_get_near(camera);
                        sp.far_plane  = jce_camera_get_far(camera);
                        sp.cloud_tex  = UINT16_MAX;

                        /* ── Cloud shadows ─────────────────────────────────
                         * Baked on the CPU (jce_cloud_shadow.h) and delivered
                         * in this target's BLUE channel.  Re-baked only when
                         * the sun or the map centre have moved enough to
                         * change it -- the bake is ~500k density taps, and it
                         * is the archetypal low-frequency term that must not
                         * be recomputed per frame. */
                        /* Cloud shadows ride this target's BLUE channel.
                         * The BAKE is not here: it runs once per frame beside
                         * the shadow pass (sr_update_cloud_shadow_frame).
                         *
                         * It used to run right here, four blocks deep inside
                         * `if (want_ssao)`, which quietly made an atmospheric
                         * term a dependent of an ambient-occlusion setting.
                         * With SSAO off the map was never baked at all -- and
                         * the terrain shader, which samples that texture
                         * directly and has nothing whatever to do with SSAO,
                         * was reading a map that did not exist. This pass is a
                         * CONSUMER of the map, on equal footing with terrain;
                         * it does not get to decide whether the map exists. */
                        if (sr->cloud_shadow_view_valid) {
                            sp.cloud_tex       = sr->cloud_shadow_tex.idx;
                            sp.cloud_extent    = sr->cloud_shadow_extent;
                            sp.cloud_center[0] = sr->cloud_shadow_center[0];
                            sp.cloud_center[1] = sr->cloud_shadow_center[1];
                            sp.cloud_strength  = 1.0f;
                        }

                        /* ── Contact shadows ride in this pass's green channel.
                         * Every input is derived, and each one fails toward
                         * "no march" rather than toward a wrong one: a march
                         * with a stale sun or an unknown ray length produces
                         * confident-looking shadows in the wrong places, which
                         * is worse than none at all. */
                        {
                            const JceGpuTier tier = jce_renderer_get_tier();
                            const float ray = jce_contact_shadow_ray_length(
                                sr->last_csm_valid ? sr->last_csm.radius[0] : 0.0f,
                                sr->shadow_map_size);
                            /* The march needs the SUN in view space.  The sun
                             * used here is the QUANTISED one the shadow maps
                             * were actually rendered for -- marching toward the
                             * true sun while the cascades hold a held one puts
                             * the contact shadow at a different angle from the
                             * shadow it is supposed to reattach. */
                            const bool have_sun = sr->shadow_sun_hold.held;
                            if (have_sun && ray > 0.0f && sr->frame_shadow_active) {
                                const jce_mat4 v = jce_camera_view(camera);
                                /* Not negated: shadow_sun_hold.dir already
                                 * points AT the sun, and both
                                 * jce_ssao.h:67 and ssao/fs_ssao.sc:32 spell
                                 * out that cs_sun_view is "direction TOWARD
                                 * the sun". Negated, the march walked away
                                 * from the light and any contact shadow it
                                 * found was on the lit side. Third consumer of
                                 * this vector to carry the same inversion --
                                 * see the volumetric fog sun above and the
                                 * cloud shadow bake -- each with a comment
                                 * correctly saying "toward the sun" directly
                                 * over a negation. */
                                const float L[3] = { sr->shadow_sun_hold.dir[0],
                                                     sr->shadow_sun_hold.dir[1],
                                                     sr->shadow_sun_hold.dir[2] };
                                /* Rotation only: a direction has no translation.
                                 * Using the full transform would slide the march
                                 * with the camera position. */
                                /* jce_mat4 is raw[column][row]; element (r,c)
                                 * is raw[c][r], so a row-times-vector product
                                 * strides across the FIRST index. */
                                sp.cs_sun_view[0] = v.raw[0][0]*L[0] + v.raw[1][0]*L[1] + v.raw[2][0]*L[2];
                                sp.cs_sun_view[1] = v.raw[0][1]*L[0] + v.raw[1][1]*L[1] + v.raw[2][1]*L[2];
                                sp.cs_sun_view[2] = v.raw[0][2]*L[0] + v.raw[1][2]*L[1] + v.raw[2][2]*L[2];

                                const float fov  = jce_camera_get_fov(camera);
                                const float half = tanf(0.5f * fov * 3.14159265f / 180.0f);
                                const float aspect = (sh > 0u) ? ((float)sw / (float)sh) : 1.0f;
                                sp.cs_proj_scale[0] = half * aspect;
                                sp.cs_proj_scale[1] = half;

                                sp.cs_ray_length = ray;
                                sp.cs_steps  = (float)jce_contact_shadow_steps(tier);
                                sp.cs_jitter = jce_contact_shadow_jitter(
                                    jce_render_pipeline_is_feature_enabled("taa"))
                                    ? 1.0f : 0.0f;
                            }
                            /* The PBR pass may only read green when the march
                             * actually ran with a non-zero step count. */
                            sr->contact_shadow_frame =
                                (sp.cs_steps > 0.0f) && (sp.cs_ray_length > 0.0f);
                        }

                        jce_ssao_set_params(sr->ssao, &sp);
                        {
                            const jce_mat4 svm = camera ? jce_camera_view(camera)
                                                        : jce_m4_identity();
                            const float sasp = (sh > 0u)
                                ? ((float)sw / (float)sh) : 1.0f;
                            const jce_mat4 spm = camera
                                ? jce_camera_proj(camera, sasp,
                                                  sr->homogeneous_depth)
                                : jce_m4_identity();
                            jce_ssao_render(
                                sr->ssao, sr->ssao_depth_tex.idx, &svm, &spm,
                                (uint16_t)(view_id_base +
                                           JCE_VIEW_SR_SSAO_OFFSET),
                                (uint16_t)(view_id_base +
                                           JCE_VIEW_SR_SSAO_OFFSET + 1u));
                        }
                        sr->ssao_ao_idx = jce_ssao_get_result_texture(sr->ssao);
                        sr->ssao_active_frame = (sr->ssao_ao_idx != UINT16_MAX);
                    }
                }

                if (want_ssr) {
                    if (!sr->ssr) {
                        JceSsrDesc rd; memset(&rd, 0, sizeof rd);
                        rd.pak = sr->pak; rd.width = (int)sw; rd.height = (int)sh;
                        sr->ssr = jce_ssr_create(&rd);
                    } else {
                        jce_ssr_resize(sr->ssr, (int)sw, (int)sh);
                    }
                    if (sr->ssr) {
                        JceSsrParams rp = jce_ssr_default_params();
                        if (scene_rendering->ssr_intensity    > 0.0f) rp.intensity    = scene_rendering->ssr_intensity;
                        if (scene_rendering->ssr_max_distance > 0.0f) rp.max_distance = scene_rendering->ssr_max_distance;
                        rp.near_plane = jce_camera_get_near(camera);
                        rp.far_plane  = jce_camera_get_far(camera);
                        jce_ssr_set_params(sr->ssr, &rp);
                        jce_mat4 vmat = jce_camera_view(camera);
                        jce_mat4 pmat = jce_camera_proj(camera, aspect, sr->homogeneous_depth);
                        /* SSR ray-march at base+2 (renders after color base+0 =>
                         * reads this frame's lit color).  Normal is reconstructed
                         * from depth in fs_ssr, so the depth tex is passed as the
                         * normal input too. */
                        jce_ssr_render(sr->ssr, cfg->ssr_color_tex_handle,
                                       sr->ssao_depth_tex.idx, sr->ssao_normal_tex.idx,
                                       &vmat, &pmat, (uint16_t)(view_id_base + 18));
                        sr->ssr_result_idx = jce_ssr_get_result_texture(sr->ssr);
                        sr->ssr_active_frame = (sr->ssr_result_idx != UINT16_MAX);
                    }
                }

                if (want_ssgi) {
                    if (!sr->ssgi) {
                        JceSsgiDesc gd; memset(&gd, 0, sizeof gd);
                        gd.pak = sr->pak; gd.width = (int)sw; gd.height = (int)sh;
                        sr->ssgi = jce_ssgi_create(&gd);
                    } else {
                        jce_ssgi_resize(sr->ssgi, (int)sw, (int)sh);
                    }
                    if (sr->ssgi) {
                        JceSsgiParams gp = jce_ssgi_default_params();
                        if (scene_rendering->ssgi_intensity > 0.0f)
                            gp.intensity = scene_rendering->ssgi_intensity;
                        if (scene_rendering->ssgi_radius > 0.0f)
                            gp.radius = scene_rendering->ssgi_radius;
                        gp.near_plane = jce_camera_get_near(camera);
                        gp.far_plane  = jce_camera_get_far(camera);
                        jce_ssgi_set_params(sr->ssgi, &gp);
                        jce_mat4 gv = jce_camera_view(camera);
                        jce_mat4 gpj = jce_camera_proj(camera, aspect,
                                                       sr->homogeneous_depth);
                        /* base+JCE_VIEW_SR_SSGI_OFFSET (26), with the composite
                         * at 27.  Both have to sit BELOW the postfx base at
                         * base+30: the composite writes into the scene colour
                         * the postfx chain then reads, and bgfx runs views in
                         * ascending id order, so a higher id would add the
                         * bounce to an already-tonemapped image.  See
                         * jce_views.h for why 26/27 and not the 60s. */
                        JceTextureHandle gi_col = { cfg->ssr_color_tex_handle };
                        JceTextureHandle gi_dep = { sr->ssao_depth_tex.idx };
                        JceTextureHandle gi_nrm = { sr->ssao_normal_tex.idx };
                        /* Attachment 1 of the same pre-pass; JCE_SSGI_NO_ALBEDO
                         * is the ablation.  See jce_ssgi.h for both. */
                        JceTextureHandle gi_alb = { sr_ssgi_albedo_handle(sr) };
                        jce_ssgi_render_albedo(sr->ssgi, gi_col, gi_dep, gi_nrm,
                                        gi_alb, &gv, &gpj,
                                        (uint16_t)(view_id_base +
                                                   JCE_VIEW_SR_SSGI_OFFSET));
                        sr->ssgi_result_idx =
                            jce_ssgi_get_result_texture(sr->ssgi).idx;
                        sr->ssgi_active_frame =
                            (sr->ssgi_result_idx != UINT16_MAX);
                    }
                }
            }
        }

        /* Release the render targets of an effect that is no longer wanted.
         * They were only ever freed in jce_scene_renderer_destroy, so an
         * effect enabled at ANY point held its buffers for the process
         * lifetime.  Startup alone triggers this: the GPU-tier defaults are
         * applied first (ssao=1 ssr=1) and the project's .rp.json overrides
         * them a moment later, so a project that ships with SSAO and SSR off
         * still paid for both.
         *
         * Hysteresis rather than an immediate free: a toggle that flickers
         * (a debug key, a camera-dependent gate) must not thrash the GPU
         * allocator, and re-creating costs a frame of latency. */
        enum { SR_FX_RELEASE_FRAMES = 120 };
        /* SSGI shares the renderer across ordinary and reduced views. Its
         * private owner counts complete observed CPU frames, not draw calls. */
        sr_ssgi_retire_unused(sr, reduced, want_ssgi);
        if (sr->ssao && !want_ssao) {
            if (++sr->ssao_idle_frames >= SR_FX_RELEASE_FRAMES) {
                jce_ssao_destroy(sr->ssao);
                sr->ssao = NULL;
                sr->ssao_idle_frames = 0;
            }
        } else {
            sr->ssao_idle_frames = 0;
        }
        if (sr->ssr && !want_ssr) {
            if (++sr->ssr_idle_frames >= SR_FX_RELEASE_FRAMES) {
                jce_ssr_destroy(sr->ssr);
                sr->ssr = NULL;
                sr->ssr_idle_frames = 0;
                sr->ssr_result_idx = UINT16_MAX;
                sr->ssr_active_frame = false;
            }
        } else {
            sr->ssr_idle_frames = 0;
        }
    }

    /* SSAO uniform for the PBR pass: x = enabled, yz = 1/screen (screen UV),
     * w = contact-shadow march ran this frame.
     * Set once before the entity pass (bgfx retains uniform values across
     * submits); 0 when inactive => shader uses the material-AO path.
     *
     * w is a SEPARATE flag from x on purpose.  The pass can run with the march
     * disabled (LOW tier, or no valid sun), and in that case the green channel
     * holds whatever the AO write put there -- reading it would multiply every
     * lit surface by the ambient occlusion a second time, which darkens the
     * scene plausibly enough that nobody would call it a bug. */
    {
        float ssaoP[4] = {
            sr->ssao_active_frame ? 1.0f : 0.0f,
            (sr->ssao_active_frame && sr->ssao_w) ? 1.0f / (float)sr->ssao_w : 0.0f,
            (sr->ssao_active_frame && sr->ssao_h) ? 1.0f / (float)sr->ssao_h : 0.0f,
            (sr->ssao_active_frame && sr->contact_shadow_frame) ? 1.0f : 0.0f
        };
        jce_enc_set_uniform(sr->u_ssao_params, ssaoP, 1);
    }

    /* ── Look Profile snapshot (plan 02) ───────────────────────────────
     * Gate: stylized_look (explicit requested LOW → neutral unless QA-forced;
     * the postfx cost budget is independent). Pack once; the funnel
     * (sr_bind_baked_gi) uploads it per lit submit. Neutral packing
     * (wrap=0, rim_intensity=0, hemi_enabled=0) is an algebraic no-op so the
     * baseline frame is byte-identical (verified by render_parity).
     * NOTE: neutral path sets rim_power=4.0 (non-zero) but that is
     * irrelevant because rim_intensity=0 gates the product to zero. */
    {
        bool gate = jce_render_pipeline_is_feature_enabled("stylized_look");
        const JceSceneRenderingSettings *lr = scene_rendering;
        if (gate && lr) {
            sr->look_gpu.wrap[0] = lr->wrap_factor;
            sr->look_gpu.wrap[1] = lr->rim_power;
            sr->look_gpu.wrap[2] = lr->rim_intensity;
            sr->look_gpu.wrap[3] = lr->toon_character ? 1.0f : 0.0f;
            sr->look_gpu.rim[0]  = lr->rim_color[0];
            sr->look_gpu.rim[1]  = lr->rim_color[1];
            sr->look_gpu.rim[2]  = lr->rim_color[2];
            sr->look_gpu.hemi[0] = lr->ambient_ground_color[0];
            sr->look_gpu.hemi[1] = lr->ambient_ground_color[1];
            sr->look_gpu.hemi[2] = lr->ambient_ground_color[2];
            sr->look_gpu.hemi[3] = lr->ambient_hemisphere ? 1.0f : 0.0f;
            sr->look_gpu_active  = true;
        } else {
            /* Neutral identity packing (no-op in shader). */
            sr->look_gpu.wrap[0] = 0.0f; sr->look_gpu.wrap[1] = 4.0f;
            sr->look_gpu.wrap[2] = 0.0f; sr->look_gpu.wrap[3] = 0.0f;
            sr->look_gpu.rim[0]  = 1.0f; sr->look_gpu.rim[1]  = 1.0f;
            sr->look_gpu.rim[2]  = 1.0f;
            sr->look_gpu.hemi[0] = 0.0f; sr->look_gpu.hemi[1] = 0.0f;
            sr->look_gpu.hemi[2] = 0.0f; sr->look_gpu.hemi[3] = 0.0f;
            sr->look_gpu_active  = false;
        }
        const JceSceneRenderLook *look = jce_scene_internal_get_render_look(scene);
        sr->look_gpu.rim[3] = look ? look->punctual_inverse_square_softening : 0.0f;
    }

    /* Sky stylisation, copied from the scene once per frame: the sky draw runs
     * without scene access, and reaching for a global there is how a renderer
     * ends up grading with another scene's palette. */
    {
        sr->sky_stylise = jce_sky_stylise_identity();
        if (scene_rendering) {
            sr->sky_stylise.bands = (scene_rendering->sky_stylise_bands > 0)
                ? (uint32_t)scene_rendering->sky_stylise_bands : 0u;
            sr->sky_stylise.rim_strength = scene_rendering->sky_stylise_rim;
            /* A scene predating this layer has 0 here, and 0 saturation is
             * greyscale.  1 is the identity, so an absent value must become 1
             * and not be trusted as authored. */
            sr->sky_stylise.saturation =
                (scene_rendering->sky_stylise_saturation > 0.0f)
                ? scene_rendering->sky_stylise_saturation : 1.0f;
            for (int i = 0; i < 3; ++i) {
                /* Same reasoning: a zero tint is BLACK, so treat it as unset. */
                const float sh = scene_rendering->sky_tint_shadow[i];
                const float md = scene_rendering->sky_tint_mid[i];
                const float hi = scene_rendering->sky_tint_high[i];
                sr->sky_stylise.shadow_tint[i]    = (sh > 0.0f) ? sh : 1.0f;
                sr->sky_stylise.mid_tint[i]       = (md > 0.0f) ? md : 1.0f;
                sr->sky_stylise.highlight_tint[i] = (hi > 0.0f) ? hi : 1.0f;
            }
        }
    }

    /* Water sets this during entity draws; clear first so surfacing removes absorption. */
    sr->underwater_frame = false;

    uint16_t transparent_view = sr_water_optics_begin(sr, camera, view_id_base, cfg);
    transparent_view = sr_cloud_temporal_transparency(sr, scene, camera,
        view_id_base, cfg, transparent_view);

    /* Entity rendering. */
    {
        uint64_t _t0_draw = jce_time_perf_counter();
        sr_draw_entities(sr, scene, camera, &list, view_id_base, transparent_view, dt_sec, cfg);
        jce_perf_phase_add("draw_submit", jce_time_perf_to_ms(_t0_draw, jce_time_perf_counter()));
    }
    uint64_t _t0_tail = jce_time_perf_counter();   /* sr_tail: entity pass -> function end */

    /* Cloth/soft-body grids (after entities so lighting uniforms are live). */
    sr_draw_cloth(sr, scene, view_id_base);

    /* Underwater follows surfaces/fog in base+17. Shadow uses base+10..14,
     * fog base+15/16, SSR base+18; using base+14 would overwrite cascade 3. */
    if (sr->underwater_frame && sr->pak
        && cfg->scene_depth_tex_handle != UINT16_MAX
        && cfg->viewport_width > 0 && cfg->viewport_height > 0)
    {
        if (!sr->underwater) {
            const uint32_t frame = jce_renderer_get_frame_index(sr->renderer);
            if (!sr->underwater_retry_pending ||
                sr->underwater_retry_context != sr->resource_prepared_context ||
                (uint32_t)(frame - sr->underwater_retry_frame) >= 60u) {
                sr->underwater = jce_underwater_create(sr->pak);
                sr->underwater_retry_frame = frame;
                sr->underwater_retry_context = sr->resource_prepared_context;
                sr->underwater_retry_pending = sr->underwater == NULL;
            }
        }
        if (sr->underwater) {
            JceUnderwaterParams up;
            memset(&up, 0, sizeof up);
            up.sigma[0] = sr->underwater_sigma[0];
            up.sigma[1] = sr->underwater_sigma[1];
            up.sigma[2] = sr->underwater_sigma[2];
            up.tint[0]  = sr->underwater_tint[0];
            up.tint[1]  = sr->underwater_tint[1];
            up.tint[2]  = sr->underwater_tint[2];
            up.near_plane = camera ? jce_camera_get_near(camera) : 0.1f;
            up.far_plane  = camera ? jce_camera_get_far(camera)  : 1000.0f;
            /* Saturation distance: past this the medium has absorbed
             * everything and marching further only loses precision. */
            up.max_path   = 200.0f;
            jce_underwater_render(sr->underwater, sr->renderer,
                                  cfg->scene_depth_tex_handle,
                                  cfg->scene_frame_buffer,
                                  (uint16_t)cfg->viewport_width,
                                  (uint16_t)cfg->viewport_height,
                                  &up, (uint16_t)(view_id_base + 17));
        }
    }

    /* Particle emitters: draw alive particles from the scene-owned
     * JceParticleSystem (simulated each runtime step by
     * jce_scene_particles_update) as depth-tested debug billboards. */
    sr_draw_particles(sr, scene, camera, transparent_view);

    /* GPU-flagged emitters: compute simulate/emit on base+9 (ordered before
     * the color view) + one instanced billboard draw per pool, at the same
     * transparency position as the CPU particle pass above. */
    sr_drive_gpu_particles(sr, scene, camera, view_id_base, transparent_view, dt_sec);

    /* Decals (P2-weather-decals-tod): depth-tested projected quads from
     * authored JceDecalComponent projectors + runtime-stamped decals.  Drawn
     * after opaque geometry so they composite over the surfaces they hug. */
    sr_drive_decals(sr, scene, transparent_view, dt_sec);

    /* Weather overlay (P2-weather-decals-tod): screen-space rain/snow driven
     * by the scene's weather settings.  Drawn last (after the scene + decals)
     * so the precipitation layers over everything in the color view. */
    if (scene_rendering && !jce_scene_weather_uses_emitters(scene))
        sr_drive_weather(sr, scene_rendering, transparent_view, dt_sec);

    /* PostFX pass — engine-level postfx is currently a no-op since we
       don't own an output FBO here. The caller drives final composition.
       We expose tonemap state through the IBL params binding so PBR
       output remains consistent. */

    /* ── Volumetric fog (Stage 1 wiring) ──────────────────────────────
     * Renders fog into a private RT.  Composite into the caller's color
     * RT is a deferred Stage 2 (composite shader pending).  The result
     * texture handle is exposed via jce_scene_renderer_get_fog_result_texture()
     * so callers can consume it once the composite pass is in place. */
    sr->vfog_last_rendered = false;
    if (cfg->fog_enabled
        && jce_render_pipeline_is_feature_enabled("volumetric_fog")
        && cfg->scene_depth_tex_handle != UINT16_MAX
        && cfg->fog_rt_width > 0 && cfg->fog_rt_height > 0
        && sr->pak)
    {
        if (!sr->vfog) {
            JceVolumetricFogDesc d = { sr->pak, cfg->fog_rt_width, cfg->fog_rt_height };
            sr->vfog   = jce_volumetric_fog_create(&d);
            sr->vfog_w = cfg->fog_rt_width;
            sr->vfog_h = cfg->fog_rt_height;
        } else if (sr->vfog_w != cfg->fog_rt_width
                || sr->vfog_h != cfg->fog_rt_height) {
            jce_volumetric_fog_resize(sr->vfog, cfg->fog_rt_width, cfg->fog_rt_height);
            sr->vfog_w = cfg->fog_rt_width;
            sr->vfog_h = cfg->fog_rt_height;
        }
        if (sr->vfog) {
            JceVolumetricFogParams p = cfg->fog;
            p.near_plane = camera ? jce_camera_get_near(camera) : 0.1f;
            p.far_plane  = camera ? jce_camera_get_far(camera)  : 200.0f;

            /* Capability-matrix U1: the weather reaches the fog.
             *
             * p.density is a base extinction in 1/m, which is exactly what
             * jce_environment_fog_extinction returns, so the two are the same
             * quantity and can be compared -- this is not a scalar being
             * reused because the units happened to fit.
             *
             * MAX, not sum and not replace. Weather may only ADD fog: an
             * authored fogbank is a deliberate artistic object and a clear sky
             * must not dissolve it, while rain must be able to thicken air the
             * author left clear. Replacing would let a scene with humid
             * weather silently lose its authored value; summing would make an
             * authored fogbank double in the rain, which is not what either
             * number means on its own. */
            {
                const float authored = p.density;
                const float derived = jce_environment_fog_extinction(sr->env);
                if (derived > p.density) p.density = derived;

                /* Same JCE_DBG_ENV_LOG switch as the state dump, because the
                 * question "did the weather reach the fog" is not answerable
                 * from either number alone: a max() whose authored side always
                 * wins is wired and inert, and looks identical to not being
                 * wired at all. */
                {
                    static SDL_IOStream *s_fog_log;
                    static int           s_fog_tried;
                    if (!s_fog_tried) {
                        const char *e = getenv("JCE_DBG_ENV_LOG");
                        s_fog_tried = 1;
                        if (e && e[0] && e[0] != '0') {
                            char path[512];
                            snprintf(path, sizeof path, "%s.fog", e);
                            s_fog_log = SDL_IOFromFile(path, "wb");
                        }
                    }
                    if (s_fog_log) {
                        static uint32_t s_ff;
                        char line[224];
                        int n = snprintf(line, sizeof line,
                            "VFOG f=%u authored=%.6f derived=%.6f used=%.6f "
                            "visibility_m=%.0f source=%s\n",
                            s_ff++, (double)authored, (double)derived,
                            (double)p.density,
                            (double)(p.density > 0.0f ? 3.912f / p.density : 0.0f),
                            derived > authored ? "weather" : "authored");
                        if (n > 0) SDL_WriteIO(s_fog_log, line, (size_t)n);
                        SDL_FlushIO(s_fog_log);
                    }
                }
            }
            jce_volumetric_fog_set_params(sr->vfog, &p);
            jce_scene_fog_look_bind(scene, sr->vfog);

            const jce_mat4 vmat = camera ? jce_camera_view(camera) : jce_m4_identity();
            const float aspect  = (float)cfg->fog_rt_width / (float)cfg->fog_rt_height;
            const jce_mat4 pmat = camera
                ? jce_camera_proj(camera, aspect, sr->homogeneous_depth)
                : jce_m4_identity();

            /* ── Hand the fog the sun and the cascades ──────────────────
             * This is the only place that has them.  Without it the march is
             * shadow-blind and adds the same in-scattering everywhere, so a
             * scene lit through a window or a canopy just fogs up uniformly --
             * the light shafts that are the whole reason to raymarch fog never
             * appear, and the result reads as haze rather than as a bug.
             *
             * The sun handed over is the QUANTISED one the cascade textures
             * were actually rendered for.  Marching toward the true sun while
             * the cascades hold a held one puts the shafts at a slightly
             * different angle from the shadows they pass through. */
            JceVolumetricFogSun fsun;
            memset(&fsun, 0, sizeof fsun);
            if (sr->frame_shadow_active && sr->shadow_use_csm
                && sr->last_csm_valid && sr->shadow_sun_hold.held)
            {
                const JceCsmData *fc = &sr->last_csm;
                uint32_t n = fc->cascade_count;
                if (n > JCE_CSM_MAX_CASCADES) n = JCE_CSM_MAX_CASCADES;
                if (n > 4u) n = 4u;

                uint32_t bound = 0u;
                for (uint32_t ci = 0; ci < n; ci++) {
                    if (!BGFX_HANDLE_IS_VALID(sr->csm_tex[ci])) break;
                    /* Sample each cascade with the matrix its TEXTURE was
                     * rendered with, exactly as the PBR bind does.  Using this
                     * frame's matrix against a cached depth buffer samples the
                     * wrong texels rather than showing a stale shadow. */
                    fsun.cascade_vp[ci] = sr->shadow_cache_valid[ci]
                                        ? sr->shadow_cache_vp[ci] : fc->vp[ci];
                    fsun.cascade_tex[ci] = sr->csm_tex[ci].idx;
                    fsun.splits[ci]      = fc->splits[ci + 1];
                    bound++;
                }

                if (bound > 0u) {
                    fsun.enabled       = true;
                    fsun.cascade_count = bound;
                    fsun.inv_map_size  = (sr->shadow_map_size > 0)
                                       ? 1.0f / (float)sr->shadow_map_size : 0.0f;
                    /* The SAME blend the surface path uses -- not a copy of the
                     * number, the number itself, from the one accessor both
                     * read. Two subsystems softening the same boundary by
                     * different amounts is how the fog came to band in front of
                     * walls that did not. */
                    fsun.cascade_blend = sr_effective_csm_blend(sr);
                    /* Direction TOWARD the sun -- which is what
                     * shadow_sun_hold.dir already holds, so it is passed
                     * through, not negated.
                     *
                     * It was negated, under this same comment. The convention
                     * is fixed by a consumer whose output is known correct:
                     * jce_csm.c places the shadow camera at
                     * `center + ld * (radius + near_extend)` and looks back at
                     * the centre, so ld points AT the light; the same vector
                     * reaches here through sr_resolve_primary_dir_light (which
                     * returns -shine) and jce_shadow_sun_update (which stores
                     * it unnegated). jce_volumetric_fog.h:76 states the field
                     * is "direction TOWARD the sun", and fs_volfog.sc feeds it
                     * to a Henyey-Greenstein phase as
                     * dot(ray_dir, u_volfog_sun.xyz) -- with g > 0 that peaks
                     * where the two agree. Negated, the god rays peaked when
                     * you looked AWAY from the sun. */
                    fsun.sun_dir[0] = sr->shadow_sun_hold.dir[0];
                    fsun.sun_dir[1] = sr->shadow_sun_hold.dir[1];
                    fsun.sun_dir[2] = sr->shadow_sun_hold.dir[2];
                    /* Forward-scattering by default: air scatters forward, and
                     * an isotropic medium produces no shaft at all. */
                    fsun.anisotropy = 0.6f;

                    /* Colour from the SAME resolver the PBR pass and the CSM
                     * build use, not a second copy: a fog lit by a different
                     * sun than the surfaces it sits between is the kind of
                     * mismatch that reads as an art problem. */
                    jce_vec3 fs_dir, fs_col;
                    float    fs_int = 1.0f;
                    if (sr_resolve_primary_dir_light(sr, scene, &list, false,
                                                     &fs_dir, &fs_col, &fs_int)) {
                        fsun.sun_color[0] = fs_col.x * fs_int;
                        fsun.sun_color[1] = fs_col.y * fs_int;
                        fsun.sun_color[2] = fs_col.z * fs_int;
                    } else {
                        /* Shadows are active, so a light exists; if the resolver
                         * disagrees, do not invent one -- unlit fog is honest,
                         * a guessed white sun is a shaft in the wrong colour. */
                        fsun.enabled = false;
                    }
                }
            }

            JceVolumetricFogCloudShadow fcloud = {0};
            const JceVolumetricFogCloudShadow *world_cloud = NULL;
            if ((fsun.enabled || want_screen_shafts) && sr->cloud_shadow_view_valid &&
                BGFX_HANDLE_IS_VALID(sr->cloud_shadow_tex) && cloud_sun.y >= 0.05f) {
                const jce_vec3 baked_dir = jce_v3_normalize(jce_v3(
                    sr->cloud_shadow_slope_xz[0], 1.0f, sr->cloud_shadow_slope_xz[1]));
                const float cos_max_delta = 0.99862953f; /* cos(3 degrees) */
                if (jce_v3_dot(cloud_sun, baked_dir) >= cos_max_delta) {
                    fcloud.texture = sr->cloud_shadow_tex.idx;
                    fcloud.extent_m = sr->cloud_shadow_extent;
                    fcloud.center_xz[0] = sr->cloud_shadow_center[0];
                    fcloud.center_xz[1] = sr->cloud_shadow_center[1];
                    fcloud.base_y_m = sr->cloud_shadow_bottom_m;
                    fcloud.sun_slope_xz[0] = sr->cloud_shadow_slope_xz[0];
                    fcloud.sun_slope_xz[1] = sr->cloud_shadow_slope_xz[1];
                    const jce_vec3 csm_dir = jce_v3(fsun.sun_dir[0], fsun.sun_dir[1],
                                                  fsun.sun_dir[2]);
                    if (fsun.enabled && jce_v3_dot(cloud_sun, csm_dir) >= cos_max_delta) {
                        world_cloud = &fcloud;
                        fsun.sun_dir[0] = cloud_sun.x;
                        fsun.sun_dir[1] = cloud_sun.y;
                        fsun.sun_dir[2] = cloud_sun.z;
                    }
                }
            }

            jce_volumetric_fog_render_with_cloud(sr->vfog,
                cfg->scene_depth_tex_handle, &vmat, &pmat, &fsun, world_cloud,
                (uint16_t)(view_id_base + 15));
            if (want_screen_shafts && view_order_ready) {
                const jce_mat4 shaft_proj = jce_camera_proj(camera, sr->frame_aspect,
                                                            sr->homogeneous_depth);
                jce_volumetric_fog_render_screen_shafts(sr->vfog, sr->pak,
                    cfg->scene_depth_tex_handle, &vmat, &shaft_proj,
                    cloud_sun, shaft_sun_radiance, screen_shaft_strength, &fcloud,
                    (uint16_t)(view_id_base + JCE_VIEW_SR_SCREEN_SHAFTS_OFFSET));
            }
            sr->vfog_last_rendered = true;
        }
    }

    jce_perf_phase_add("sr_tail", jce_time_perf_to_ms(_t0_tail, jce_time_perf_counter()));
    jce_perf_phase_add("scene_render", jce_time_perf_to_ms(_t0_sr, jce_time_perf_counter()));
    JCE_PROFILE_ZONE_END;
    return view_id_base;
}

const JceCsmData *jce_scene_renderer_get_csm(const JceSceneRenderer *sr)
{
    if (!sr || !sr->last_csm_valid) return NULL;
    return &sr->last_csm;
}

JcePostFXPipeline *jce_scene_renderer_get_postfx(JceSceneRenderer *sr)
{
    return sr ? sr->postfx_pipeline : NULL;
}

/* ── TAA driver (caller-cooperative; see header contract) ─────────────── */

bool jce_scene_renderer_taa_requested(JceSceneRenderer *sr)
{
    if (!sr || !sr->cv_taa) return false;
    JceRenderPipelineDesc rp;
    jce_render_pipeline_get(&rp);
    if (!sr->rp_taa_seen || rp.enable_taa != sr->rp_last_taa) {
        jce_cvar_set_bool(sr->cv_taa, rp.enable_taa);
        sr->rp_last_taa = rp.enable_taa;
        sr->rp_taa_seen = true;
    }
    return jce_cvar_get_bool(sr->cv_taa);
}

bool jce_scene_renderer_taa_begin_frame(JceSceneRenderer *sr,
                                        uint32_t target_w, uint32_t target_h,
                                        const jce_mat4 *clean_view,
                                        const jce_mat4 *clean_proj,
                                        jce_mat4 *out_jittered_proj)
{
    /* Default behaviour (OFF / bad args): hand back the clean proj unchanged
       so the caller's colour pass is byte-identical to today. */
    if (out_jittered_proj && clean_proj)
        *out_jittered_proj = *clean_proj;

    if (!sr || !clean_view || !clean_proj || !out_jittered_proj)
        return false;

    if (!sr->postfx_pipeline) return false;

    /* Motion-vec / reproject matrices come from the CLEAN (un-jittered)
       camera so reprojection is jitter-free:
         inv_view_proj = inverse(clean_proj * clean_view)
         prev_view_proj = prev_proj * prev_view (when a previous frame exists;
                          otherwise reuse this frame's so the on-screen test in
                          fs_taa rejects the empty history → output ≈ current).
       PUSHED ABOVE THE TAA GATE: they are camera state, and TAA is only one
       of the things that wants them -- post-fx motion blur wants the same
       pair.  Below the gate, motion blur silently required TAA. */
    jce_mat4 view_proj   = jce_m4_multiply(clean_proj, clean_view);
    jce_mat4 inv_vp      = jce_m4_inverse(&view_proj);
    jce_mat4 prev_vp;
    if (sr->taa_state.prev_valid)
        prev_vp = jce_m4_multiply(&sr->taa_state.prev_proj,
                                  &sr->taa_state.prev_view);
    else
        prev_vp = view_proj;
    jce_postfx_set_taa_matrices(sr->postfx_pipeline, &inv_vp, &prev_vp);

    if (!jce_scene_renderer_taa_requested(sr) ||
        !jce_postfx_taa_supported() || target_w == 0 || target_h == 0)
        return false;

    /* Advance the Halton jitter sequence for this frame. */
    jce_taa_advance(&sr->taa_state, target_w, target_h);

    /* Jitter ONLY the colour pass projection (a copy of the clean proj). */
    jce_mat4 jittered = *clean_proj;
    jce_taa_apply_jitter(&jittered, sr->taa_state.current_jitter);
    *out_jittered_proj = jittered;
    /* TAA tuning, as cvars rather than literals.
     *
     * This call runs EVERY FRAME and used to pass three hard-coded numbers, so
     * the values decided at pipeline creation were overwritten before anything
     * could read them -- which is why an earlier attempt to expose these in
     * jce_postfx.c measured as three identical results.
     *
     * motionClamp is the one that matters for shimmer. fs_taa.sc scales
     * feedback by mix(1.0, 0.7, speed * motionClamp), so under fast camera
     * motion feedback falls from 0.9 to 0.63 and the current, aliased frame
     * dominates. That is deliberate -- it stops fast motion smearing -- and it
     * is also exactly why thin geometry shimmers when the camera turns. 0
     * keeps full feedback through motion (steadiest, most ghosting); 1 is the
     * shipped behaviour. It could not be measured on any content until it was
     * reachable. */
    {
        static JceCvar *cv_fb = NULL, *cv_luma = NULL, *cv_motion = NULL;
        if (!cv_fb) {
            cv_fb = jce_cvar_register_float("r.taa.feedback", 0.9f,
                JCE_CVAR_FLAG_NONE,
                "TAA history feedback (0..1). Higher is steadier and blurrier.");
            cv_luma = jce_cvar_register_float("r.taa.lumaClamp", 1.0f,
                JCE_CVAR_FLAG_NONE,
                "Neighbourhood variance clamp width. Lower rejects more "
                "history and reduces ghosting.");
            cv_motion = jce_cvar_register_float("r.taa.motionClamp", 1.0f,
                JCE_CVAR_FLAG_NONE,
                "How hard motion cuts TAA feedback. 0 keeps full feedback "
                "while moving; 1 is the shipped default.");
        }
        jce_postfx_set_taa(sr->postfx_pipeline, true,
                           cv_fb     ? jce_cvar_get_float(cv_fb)     : 0.9f,
                           cv_luma   ? jce_cvar_get_float(cv_luma)   : 1.0f,
                           cv_motion ? jce_cvar_get_float(cv_motion) : 1.0f);
    }
    return true;
}

void jce_scene_renderer_set_taa_velocity_enabled(JceSceneRenderer *sr, bool enabled)
{
    if (sr) sr->taa_want_velocity = enabled;
}

void jce_scene_renderer_begin_velocity_frame(JceSceneRenderer *sr)
{
    /* Call EXACTLY ONCE per displayed frame, before any viewport renders.  The
     * editor draws the Scene + Game viewports through this one shared renderer
     * each frame; bumping the generation here lets the skinned-anim pass and the
     * prev-view-proj roll run only on the FIRST viewport of the frame, so the
     * previous-frame palette/camera used for TAA motion vectors stays last
     * frame's instead of being clobbered (zeroed) by the 2nd viewport. */
    if (sr) { sr->vel_frame_gen++; sr->velocity_frame_driven = true; }
}

uint16_t jce_scene_renderer_get_velocity_texture(const JceSceneRenderer *sr)
{
    if (!sr || !sr->velocity_valid_frame) return UINT16_MAX;
    return sr->ssao_velocity_tex.idx;
}

void jce_scene_renderer_taa_end_frame(JceSceneRenderer *sr,
                                      const jce_mat4 *clean_view,
                                      const jce_mat4 *clean_proj)
{
    if (!sr) return;

    if (clean_view && clean_proj) {
        /* Stash UN-JITTERED matrices for next frame's reproject.  UNCONDITIONAL:
         * gated on TAA, "previous" meant "whenever TAA was last on", so a
         * motion-blur frame with TAA off smeared against an arbitrary past. */
        jce_taa_record_camera(&sr->taa_state, clean_view, clean_proj);
    }
    /* ALWAYS disable TAA on the shared pipeline after the scene pass so it
       never leaks into the editor's pick / preview / thumbnail postfx
       invocations (mirrors the forwardplus flag-reset discipline). */
    if (sr->postfx_pipeline)
        jce_postfx_set_taa(sr->postfx_pipeline, false, 0.9f, 1.0f, 1.0f);
    /* Reset the per-frame velocity request so a later render() (game view /
       pick / preview) does not produce velocity unless it asks again. */
    sr->taa_want_velocity = false;
}

uint16_t jce_scene_renderer_get_fog_result_texture(const JceSceneRenderer *sr)
{
    if (!sr || !sr->vfog || !sr->vfog_last_rendered) return UINT16_MAX;
    return jce_volumetric_fog_get_result_texture(sr->vfog);
}

/* Re-bake the cloud-shadow map when it has meaningfully changed.
 *
 * Two triggers, and both are deadbands rather than equality tests: the sun
 * moves continuously and the camera moves continuously, so an exact compare
 * would rebake every frame and a bake is ~500k density taps.
 *
 * Cloud shadows reuse the angular deadband helper with their own solar
 * direction. The directional shadow atlas may select another light. */
typedef struct SrCloudBakeCtx {
    const JceCloudShadowDesc *desc;
    float                    *out;
    uint32_t                  row_base;
} SrCloudBakeCtx;

/* One chunk of map rows. Rows are independent -- each texel marches its own
 * ray through the slab and writes only its own element -- so there is nothing
 * to synchronise and no partial row to stitch.
 *
 * The range the pool hands out is relative to the slice, not to the map, which
 * is what row_base converts. */
static void sr_cloud_bake_range(uint32_t begin, uint32_t end, void *arg)
{
    const SrCloudBakeCtx *c = (const SrCloudBakeCtx *)arg;
    (void)jce_cloud_shadow_bake_rows(c->desc, c->out,
                                     c->row_base + begin, c->row_base + end);
}

/* Say what the bake was asked for and what it answered.
 *
 * Three independent conditions gate this bake and every one of them fails
 * silently, which is how a correctly wired consumer ends up sampling a texture
 * that was never produced and showing no difference at all. The whole feature
 * ran for the first time only after a probe like this one was pointed at it. */
static void sr_dbg_cloud(JceSceneRenderer *sr, const JceCloudShadowDesc *d,
                         bool ok, float offx, float offz)
{
    static SDL_IOStream *s_cs;
    static int s_tried;
    if (!s_tried) {
        const char *e = getenv("JCE_DBG_ENV_LOG");
        s_tried = 1;
        if (e && e[0] && e[0] != '0') {
            char path[512];
            snprintf(path, sizeof path, "%s.cloud", e);
            s_cs = SDL_IOFromFile(path, "wb");
        }
    }
    if (!s_cs) return;
    char line[256];
    int n = snprintf(line, sizeof line,
        "CLOUD ok=%d sun=(%.4f,%.4f,%.4f) bias=%.3f rawdens=%.4f bottom=%.0f top=%.0f "
        "ext=%.4f extent=%.0f res=%u off=(%.1f,%.1f) prev_pass=%.3fms\n",
        ok ? 1 : 0, (double)d->sun_dir[0], (double)d->sun_dir[1],
        (double)d->sun_dir[2],
        (double)(d->noise ? d->noise->weather_coverage_bias : 0.0f),
        (double)sr->dbg_raw_cloud_density,
        (double)d->layer_bottom_m,
        (double)d->layer_top_m, (double)d->extinction,
        (double)d->world_extent_m, d->resolution,
        (double)offx, (double)offz, (double)sr->cloud_bake_ms);
    if (n > 0) SDL_WriteIO(s_cs, line, (size_t)n);
    SDL_FlushIO(s_cs);
}

static void sr_update_cloud_shadow(JceSceneRenderer *sr, const JceScene *scene,
                                   const JceCamera *camera, const JceSceneRenderingSettings *rs,
                                   const float sun[3])
{
    const uint32_t res = 128u;   /* low frequency; 128 is already generous */

    /* Rows baked per frame while a pass is in flight: one per thread that can
     * take one, so a slice keeps the pool busy and pays the launch once.
     *
     * The whole map measured 325 ms serial, in a Release build, on the main
     * thread, in ONE frame -- twenty frames of a sixty-hertz budget landing in
     * one of them. Spreading it is what makes the feature shippable, and the
     * slice size is a trade between the frame's peak and how well the slice
     * fills the pool. Measured here, per frame while baking:
     *
     *     whole map, serial, one frame          325.00 ms
     *     whole map, row-parallel, one frame     42.60 ms
     *     8-row slices, 16 frames                 4.26 ms
     *     4-row slices, 32 frames                 4.47 ms
     *
     *     32-row slices,  4 frames                15.20 ms
     *
     * Eight is not a compromise between those, it is the minimum of the curve,
     * and the two ends fail for opposite reasons. Four leaves the pool idle
     * and pays the launch twice as often -- the pass total nearly doubled to
     * cover it. Thirty-two fills the pool beautifully and is the worst result
     * here by a factor of three, because filling the pool is the WRONG
     * objective: this is not throughput work, it is work that must not be
     * noticed, and the number to minimise is what ONE frame pays.
     *
     * Sizing the slice from jce_thread_pool_worker_count looks obviously right
     * and was measured to be the 15.20 ms row: on a 32-core machine it asks
     * for 32 rows. A fixed 8 under-uses a large pool on purpose.
     *
     * A row count and not a time budget: a time budget bakes a different
     * number of rows on a different machine, so the same scene would produce
     * a different map depending on how busy the machine was -- and a
     * measurement that cannot be repeated on another machine is not a
     * measurement. (An earlier revision of this comment justified it by
     * "the capture tests compare byte for byte". There are no such tests:
     * `test_jce_screenshot_schedule` tests schedule PARSING, and nothing in
     * tests/ compares a rendered image at all. The reason above is the real
     * one.) */
    JceThreadPool *pool = jce_thread_pool_shared();
    const uint32_t rows_per_frame = 8u;

    /* Extent follows the shadow far distance: a map smaller than the visible
     * ground shows a hard edge where it stops, and one much larger wastes its
     * resolution on terrain nobody can see.
     *
     * It said that and then hard-coded 8000 m. At 128 texels that is 62.5 m
     * PER TEXEL, and hidden_cove is 400 m across -- the entire island spanned
     * 6.4 texels, so the cloud shadow over everything visible was very nearly
     * one constant. Measured: turning cloud coverage from 0.82 to 0 moved the
     * sky by 2.5174 grey levels and the GROUND by 0.0020, against a
     * capture-to-capture noise floor of 0.0008. Clouds were drawn and cast
     * nothing, and no amount of tuning the noise field could have fixed it,
     * because the defect was the sampling rate.
     *
     * Twice the shadow far distance: far enough that the map's edge is behind
     * whatever the cascades still shadow, near enough that the texels land on
     * ground somebody is looking at. The floor stops a scene with a tiny
     * authored shadow distance from getting a postage stamp with a visible
     * rim; the cap keeps the old behaviour for genuinely huge worlds. */
    float extent = sr->shadow_far_valid ? sr->shadow_far_cached * 2.0f : 8000.0f;
    if (extent < 500.0f)  extent = 500.0f;
    if (extent > 8000.0f) extent = 8000.0f;

    if (sr->cloud_shadow_res != res) {
        JCE_FREE(sr->cloud_shadow_map);
        JCE_FREE(sr->cloud_shadow_back);
        JCE_FREE(sr->cloud_shadow_bytes);
        sr->cloud_shadow_map   = (float *)JCE_MALLOC((size_t)res * res * sizeof(float));
        sr->cloud_shadow_back  = (float *)JCE_MALLOC((size_t)res * res * sizeof(float));
        sr->cloud_shadow_bytes = (uint8_t *)JCE_MALLOC((size_t)res * res);
        if (BGFX_HANDLE_IS_VALID(sr->cloud_shadow_tex)) {
            bgfx_destroy_texture(sr->cloud_shadow_tex);
            sr->cloud_shadow_tex.idx = UINT16_MAX;
        }
        sr->cloud_shadow_res   = res;
        sr->cloud_shadow_valid = false;
        sr->cloud_bake_row     = res;      /* idle */
        if (!sr->cloud_shadow_map || !sr->cloud_shadow_back
            || !sr->cloud_shadow_bytes) {
            sr->cloud_shadow_res = 0u;
            return;
        }
    }

    const jce_vec3 eye = camera ? jce_camera_get_position(camera)
                               : (jce_vec3){ 0.0f, 0.0f, 0.0f };
    /* Snap the centre to a coarse grid.  Following the camera exactly would
     * re-bake on every step; snapping means it re-bakes once per grid cell,
     * and the map is wide enough that a stale centre is never visible. */
    const float snap = extent * 0.125f;
    const float cx = floorf(eye.x / snap + 0.5f) * snap;
    const float cz = floorf(eye.z / snap + 0.5f) * snap;

    /* Where the wind has carried the field, wrapped into the CPU field's own
     * period. The period is read from the defaults rather than written as 4096
     * so that changing the field cannot silently put a seam here -- and it is
     * NOT the sky's 20 km period, which is why each consumer wraps its own. */
    JceCloudNoiseParams np;
    sr_cloud_noise_for_scene(scene, rs->cloud_coverage, &np);
    const float bottom_m = (rs->cloud_bottom_km > 0.0f ? rs->cloud_bottom_km : 1.5f) * 1000.0f;
    const float top_m = (rs->cloud_top_km > 0.0f ? rs->cloud_top_km : 4.0f) * 1000.0f;
    /* Same scene default (1/km) as the sky, converted to inverse metres. */
    const float extinction = jce_cloud_extinction_per_km(rs->cloud_density) * 0.001f;
    sr->dbg_raw_cloud_density = rs->cloud_density;

    /* An edited profile makes a completed map stale immediately. Discard
     * only incompatible back-buffer rows, so a stable profile can finish. */
    if (sr->cloud_shadow_valid &&
        (sr->cloud_shadow_noise.weather_coverage_bias != np.weather_coverage_bias ||
         !sr_cloud_shape_equal(&sr->cloud_shadow_noise, &np) ||
         sr->cloud_shadow_bottom_m != bottom_m ||
         sr->cloud_shadow_top_m != top_m ||
         sr->cloud_shadow_extinction != extinction)) {
        sr->cloud_shadow_valid = false;
    }
    const JceCloudShadowDesc *pending = &sr->cloud_bake_desc;
    if (sr->cloud_bake_row < res &&
        (sr->cloud_bake_noise.weather_coverage_bias != np.weather_coverage_bias ||
         !sr_cloud_shape_equal(&sr->cloud_bake_noise, &np) ||
         pending->layer_bottom_m != bottom_m ||
         pending->layer_top_m != top_m ||
         pending->extinction != extinction)) {
        sr->cloud_bake_row = res;
    }
    if (!isfinite(extent) || !isfinite(bottom_m) || !isfinite(top_m) ||
        !isfinite(extinction) || !(top_m > bottom_m)) {
        return;
    }

    const float offx = (float)fmod(sr->cloud_wind_offset[0], (double)np.period_x);
    const float offz = (float)fmod(sr->cloud_wind_offset[1], (double)np.period_z);
    if (!isfinite(cx) || !isfinite(cz) || !isfinite(offx) || !isfinite(offz)) return;

    /* Start a pass, if one is warranted and none is running.
     *
     * The decision is made ONLY when idle. jce_shadow_sun_update re-anchors its
     * hold the moment it reports movement, so asking it every frame during a
     * pass would consume the very movement the next pass exists to answer. */
    if (sr->cloud_bake_row >= res) {
        float held[3];
        const bool sun_moved = jce_shadow_sun_update(&sr->cloud_shadow_sun,
                                                     sun,
                                                     /* 1 degree at 8 m per
                                                      * texel; finer cannot
                                                      * change the map. */
                                                     0.01745329f, held);

        /* Re-bake once the wind has carried the field a whole texel. Finer
         * than that cannot change a single value in the map. */
        const float texel_m = extent / (float)res;
        const float dwx = fabsf(offx - sr->cloud_shadow_wind[0]);
        const float dwz = fabsf(offz - sr->cloud_shadow_wind[1]);
        const bool wind_moved =
            dwx >= texel_m || dwz >= texel_m ||
            /* fmod wrapped: the jump is a whole period, which the field cannot
             * tell from no jump at all, so re-bake and re-anchor rather than
             * reading the wrap as an enormous move. */
            dwx > 0.5f * np.period_x || dwz > 0.5f * np.period_z;

        const bool moved = sun_moved
                        || !sr->cloud_shadow_valid
                        || wind_moved
                        || extent != sr->cloud_shadow_extent
                        || cx != sr->cloud_shadow_center[0]
                        || cz != sr->cloud_shadow_center[1];
        if (!moved) return;

        JceCloudShadowDesc *d = &sr->cloud_bake_desc;
        memset(d, 0, sizeof *d);
        sr->cloud_bake_noise = np;
        d->noise          = &sr->cloud_bake_noise;
        d->sun_dir[0]     = held[0];
        d->sun_dir[1]     = held[1];
        d->sun_dir[2]     = held[2];
        d->layer_bottom_m = bottom_m;
        d->layer_top_m    = top_m;
        /* Authored extinction is per kilometre; the bake integrates metres. */
        d->extinction     = extinction;
        d->world_extent_m = extent;
        /* The kernel's ray starts at the cloud base. Shift its window
         * to the intersection with rays originating on the published Y=0
         * plane, and remove wind displacement in the density field. */
        const float bottom_t = bottom_m / held[1];
        d->center_x       = cx - offx + held[0] * bottom_t;
        d->center_z       = cz - offz + held[2] * bottom_t;
        d->resolution     = res;

        /* An empty row range runs every validation the real bake runs and then
         * returns, so this asks "is this descriptor usable" without baking a
         * texel -- once, here, rather than letting every worker discover the
         * answer separately and leave the map half written. */
        const bool ok = jce_cloud_shadow_bake_rows(d, sr->cloud_shadow_back,
                                                   0u, 0u);
        sr_dbg_cloud(sr, d, ok, offx, offz);
        if (!ok) {
            sr->cloud_shadow_sun.held = false;
            return;
        }

        sr->cloud_bake_row       = 0u;
        sr->cloud_bake_center[0] = cx;
        sr->cloud_bake_center[1] = cz;
        sr->cloud_bake_wind[0]   = offx;
        sr->cloud_bake_wind[1]   = offz;
        sr->cloud_bake_extent    = extent;
        sr->cloud_bake_ms        = 0.0f;
    }

    /* Advance the pass in flight.
     *
     * Rows land in the BACK buffer. The front map stays exactly as it was and
     * stays bound, so a pass in flight is invisible: nothing ever samples a
     * half-baked map. */
    {
        const uint64_t t0 = jce_time_perf_counter();
        uint32_t n = res - sr->cloud_bake_row;
        if (n > rows_per_frame) n = rows_per_frame;

        SrCloudBakeCtx ctx = { &sr->cloud_bake_desc, sr->cloud_shadow_back,
                               sr->cloud_bake_row };
        /* chunk 1: with only a handful of rows in the slice, a larger chunk
         * hands the whole slice to one or two workers and the slice costs what
         * it costs serially. jce_thread_pool_parallel_for runs chunks on the
         * calling thread too, so an absent or busy pool degrades to serial
         * rather than deadlocking or dropping rows. */
        if (pool && n > 1u)
            jce_thread_pool_parallel_for_named(pool, "CloudShadowBake",
                                               n, 1u, sr_cloud_bake_range, &ctx);
        else
            sr_cloud_bake_range(0u, n, &ctx);

        sr->cloud_bake_row += n;
        sr->cloud_bake_ms  += (float)jce_time_perf_to_ms(t0, jce_time_perf_counter());
        if (sr->cloud_bake_row < res) return;      /* more rows next frame */
    }

    for (uint32_t i = 0; i < res * res; ++i) {
        float v = sr->cloud_shadow_back[i] * 255.0f + 0.5f;
        if (v < 0.0f)   v = 0.0f;
        if (v > 255.0f) v = 255.0f;
        sr->cloud_shadow_bytes[i] = (uint8_t)v;
    }

    if (!BGFX_HANDLE_IS_VALID(sr->cloud_shadow_tex)) {
        sr->cloud_shadow_tex = bgfx_create_texture_2d(
            (uint16_t)res, (uint16_t)res, false, 1,
            BGFX_TEXTURE_FORMAT_R8,
            BGFX_SAMPLER_U_CLAMP | BGFX_SAMPLER_V_CLAMP, NULL, 0);
    }
    if (!BGFX_HANDLE_IS_VALID(sr->cloud_shadow_tex)) return;

    const bgfx_memory_t *upload = bgfx_copy(sr->cloud_shadow_bytes, res * res);
    if (!upload) {
        sr->cloud_shadow_sun.held = false;
        return;
    }
    bgfx_update_texture_2d(sr->cloud_shadow_tex, 0, 0, 0, 0,
                           (uint16_t)res, (uint16_t)res, upload, UINT16_MAX);

    float *swap = sr->cloud_shadow_map;
    sr->cloud_shadow_map = sr->cloud_shadow_back;
    sr->cloud_shadow_back = swap;

    /* The map is published for the window the PASS was started for, not for
     * wherever the camera and the wind have got to since. Publishing the
     * current values would label the map with a window it was not baked over,
     * and every sample would read the field a pass out of place. */
    sr->cloud_shadow_center[0] = sr->cloud_bake_center[0];
    sr->cloud_shadow_center[1] = sr->cloud_bake_center[1];
    sr->cloud_shadow_wind[0]   = sr->cloud_bake_wind[0];
    sr->cloud_shadow_wind[1]   = sr->cloud_bake_wind[1];
    sr->cloud_shadow_extent     = sr->cloud_bake_extent;
    const float *baked_sun = sr->cloud_bake_desc.sun_dir;
    sr->cloud_shadow_slope_xz[0] = baked_sun[0] / baked_sun[1];
    sr->cloud_shadow_slope_xz[1] = baked_sun[2] / baked_sun[1];
    sr->cloud_shadow_noise      = sr->cloud_bake_noise;
    sr->cloud_shadow_bottom_m   = sr->cloud_bake_desc.layer_bottom_m;
    sr->cloud_shadow_top_m      = sr->cloud_bake_desc.layer_top_m;
    sr->cloud_shadow_extinction = sr->cloud_bake_desc.extinction;
    sr->cloud_shadow_valid      = true;
}


void jce_scene_renderer_composite_fog(JceSceneRenderer *sr, uint16_t view_id,
                                      uint16_t dst_fb_idx)
{
    if (!sr || !sr->vfog || !sr->vfog_last_rendered) return;
    jce_volumetric_fog_composite(sr->vfog, view_id, dst_fb_idx);
}

void jce_scene_renderer_composite_ssr(JceSceneRenderer *sr, uint16_t view_id,
                                      uint16_t dst_fb_idx)
{
    if (!sr || !sr->ssr || !sr->ssr_active_frame) return;
    jce_ssr_composite(sr->ssr, view_id, dst_fb_idx);
}


void jce_scene_renderer_composite_ssgi(JceSceneRenderer *sr, uint16_t view_id,
                                       JceFrameBufferHandle dst)
{
    if (!sr || !sr->ssgi || !sr->ssgi_active_frame) return;
    jce_ssgi_composite(sr->ssgi, view_id, dst);
}

bool jce_scene_renderer_is_skybox_active(const JceSceneRenderer *sr)
{
    return sr ? sr->skybox_active : false;
}

void jce_scene_renderer_get_cull_stats(const JceSceneRenderer *sr,
                                        JceSceneCullStats *out)
{
    if (!out) return;
    memset(out, 0, sizeof(*out));
    if (!sr) return;
    out->total   = sr->stat_total_entities;
    out->visible = sr->stat_visible_entities;
    out->culled  = sr->stat_culled_entities;
    out->enabled = sr->stat_culling_enabled;
    out->inserted = sr->stat_cull_inserted;
    out->updated  = sr->stat_cull_updated;
    out->removed  = sr->stat_cull_removed;
    out->disabled_skipped = sr->stat_disabled_skipped;
    if (sr->cull_space) {
        jce_space_resolution(sr->cull_space, out->grid_res);
        out->grid_cells    = jce_space_cell_count(sr->cull_space);
        out->grid_occupied = jce_space_occupied_cell_count(sr->cull_space);
        out->grid_objects  = jce_space_object_count(sr->cull_space);
    }
}

void jce_scene_renderer_set_global_lod(JceSceneRenderer *sr,
                                        const JceLodGroup *group)
{
    if (!sr) return;
    if (sr->global_lod != group && sr->lod_state) {
        /* Reset the per-entity LOD hysteresis memory so a new global LOD group
         * re-classifies cleanly (P1 #6 open-addressed table). */
        memset(sr->lod_state, 0,
               (size_t)sr->lod_state_cap * sizeof(*sr->lod_state));
        sr->lod_state_count = 0;
    }
    sr->global_lod = group;
}

void jce_scene_renderer_set_anim_sm_active(JceSceneRenderer *sr, bool active)
{
    if (sr) sr->anim_sm_active = active;
}

void jce_scene_renderer_set_anim_event_fn(JceSceneRenderer *sr,
                                          JceSceneRendererAnimEventFn fn,
                                          void *user)
{
    if (!sr) return;
    sr->anim_event_fn   = fn;
    sr->anim_event_user = user;
}

void jce_scene_renderer_set_anim_state_fn(JceSceneRenderer *sr,
                                          JceSceneRendererAnimStateFn fn,
                                          void *user)
{
    if (!sr) return;
    sr->anim_state_fn   = fn;
    sr->anim_state_user = user;
}

void jce_scene_renderer_set_ground_query_fn(JceSceneRenderer *sr,
                                            JceSceneRendererGroundQueryFn fn,
                                            void *user)
{
    if (!sr) return;
    sr->ground_query_fn   = fn;
    sr->ground_query_user = user;
}

JceMesh *jce_scene_renderer_get_builtin_mesh(JceSceneRenderer *sr, int shape)
{
    if (!sr) return NULL;
    switch (shape) {
    case 0: return sr->cube_mesh;
    case 1: return sr->sphere_mesh;
    case 2: return sr->plane_mesh;
    case 3: return sr->capsule_mesh;
    case 4: return sr->cylinder_mesh;
    default: return NULL;
    }
}

void jce_scene_renderer_invalidate_terrain(JceSceneRenderer *sr,
                                            const char *path)
{
    if (!sr) return;
    for (int i = 0; i < 16; i++) {
        if (!sr->terrain_cache[i].used) continue;
        if (path && *path &&
            strncmp(sr->terrain_cache[i].path, path,
                    sizeof sr->terrain_cache[i].path) != 0)
            continue;
        sr_terrain_slot_free(sr, i);
    }
}

void jce_scene_renderer_invalidate_tilemap(JceSceneRenderer *sr,
                                            const char *path)
{
    if (!sr) return;
    for (int i = 0; i < SR_TILEMAP_SLOT_MAX; i++) {
        if (!sr->tilemap_cache[i].used) continue;
        if (path && *path &&
            strncmp(sr->tilemap_cache[i].path, path,
                    sizeof sr->tilemap_cache[i].path) != 0)
            continue;
        sr_tilemap_free_slot(sr, i);
    }
}

/* ── VRAM ceiling: model-cache eviction (large-world-opt) ─────────────────── */

uint64_t jce_scene_renderer_model_vram_bytes(const JceSceneRenderer *sr)
{
    if (!sr) return 0;
    uint64_t total = 0;
    for (uint32_t i = 0; i < sr->model_cache_capacity; i++) {
        const SrModelCache *e = sr->model_cache[i];
        if (e && e->model) total += e->vram_bytes;
    }
    return total;
}

uint64_t jce_scene_renderer_model_path_vram_bytes(const JceSceneRenderer *sr,
                                                  const char *path)
{
    int slot = sr_model_cache_slot_of(sr, path);
    if (slot < 0) return 0;
    const SrModelCache *entry = sr->model_cache[slot];
    return entry->model ? entry->vram_bytes : 0;
}

uint32_t jce_scene_renderer_model_evicted_count(const JceSceneRenderer *sr)
{
    return sr ? sr->model_evicted_count : 0;
}

uint32_t jce_scene_renderer_model_cache_count(const JceSceneRenderer *sr)
{
    if (!sr) return 0;
    uint32_t n = 0;
    for (uint32_t i = 0; i < sr->model_cache_capacity; i++)
        if ((sr->model_cache[i] != NULL) && sr->model_cache[i]->model) n++;
    return n;
}

uint64_t jce_scene_renderer_entities_vram_bytes(JceSceneRenderer *sr,
                                                JceScene *scene,
                                                const uint64_t *entity_ids,
                                                uint32_t count)
{
    if (!sr || !scene || !entity_ids || count == 0) return 0;
    /* Callback mode has no tracked slot GPU charges in the current policy. */
    if (sr->has_cbs && sr->cbs.load_model) return 0;

    /* Dedup by current table slot; the compile-time hard maximum bounds this
     * stack bitset at 1024 bytes even for the largest dynamic table. */
    unsigned char counted[(SR_MODEL_CACHE_MAX + 7) / 8];
    memset(counted, 0, sizeof(counted));

    uint64_t total = 0;
    for (uint32_t k = 0; k < count; k++) {
        JceEntity e = (JceEntity)entity_ids[k];

        /* Resolve the entity's model path: static MeshRenderer glTF first, then
         * a skeletal animator's skeleton model. */
        const char *path = sr_mesh_renderer_model_path(scene, e);
        if ((!path || !path[0]) && jce_scene_has_skeletal_animator(scene, e)) {
            JceSkeletalAnimatorComponent *sa =
                jce_scene_get_skeletal_animator(scene, e);
            if (sa && sa->skeleton_path[0]) path = sa->skeleton_path;
        }
        if (!path || !path[0]) continue;

        int slot = sr_model_cache_slot_of(sr, path);
        if (slot < 0) continue;                       /* not resident / pending */
        if (counted[slot >> 3] & (1u << (slot & 7))) continue;  /* already added */
        counted[slot >> 3] |= (unsigned char)(1u << (slot & 7));

        const SrModelCache *mc = sr->model_cache[slot];
        if (mc->model) total += mc->vram_bytes;
    }
    return total;
}

void jce_scene_renderer_set_model_vram_budget(JceSceneRenderer *sr,
                                              uint64_t budget_bytes)
{
    if (!sr) return;
    sr->model_evict_budget = budget_bytes;
}

/* Is any LIVE skeletal-animation instance still bound to this model?  Such an
 * instance holds the JceModel* (and retarget skeletons) across frames, so the
 * model must NOT be freed while one references it — even if the slot itself went
 * untouched (defence in depth: in practice an animating entity re-resolves the
 * model every frame so the slot would be touched, but a paused/off-screen one
 * might not). */
static bool sr_model_referenced_by_anim(const JceSceneRenderer *sr,
                                        const JceModel *model)
{
    const JceSkeleton *skeleton = jce_model_get_skeleton((JceModel *)model);
    for (uint32_t i = 0; i < sr->anim_storage.count; i++) {
        const SrAnimInstance *a = sr->anim_storage.records[i].value;
        if (!a->used) continue;
        if (a->model == model) return true;
        /* Only actual src/dst skeletons participate in the retarget borrow. */
        if (skeleton && (a->retarget_dst_skel == skeleton || a->retarget_src_skel == skeleton))
            return true;
    }
    return false;
}

/* Free one model-cache slot's GPU resources and clear the slot, then repair the
 * open-addressing probe chain with a backward-shift delete so no later key in
 * the same cluster becomes unreachable (the cache relies on break-on-empty;
 * leaving a hole would orphan colliding keys). The caller must establish
 * that there are no live users before unlinking. Returns freed GPU bytes. */
static uint64_t sr_model_cache_remove_slot(JceSceneRenderer *sr, int slot)
{
    SrModelCache *e = sr_model_table_unlink(sr, (uint32_t)slot);
    if (!e) return 0;
    const uint64_t freed = e->vram_bytes;
    if (e->pending) {
        sr_async_task_cancel_and_release(&e->task);
        sr_model_job_destroy(e->job);
        --sr->model_inflight;
    }
    if (e->model) {
        sr_model_bounds_note(sr, e->path, NULL);
        jce_model_destroy(e->model);
    }
    JCE_FREE(e->batch_members);
    JCE_FREE(e);
    return freed;
}

bool jce_scene_renderer_register_generated_glb(
    JceSceneRenderer *sr, const char *path, const void *bytes, uint32_t size)
{
    if (!sr || !bytes || size < 12u || memcmp(bytes, "glTF", 4u) != 0 ||
        !sr_generated_model_path_valid(path) ||
        sr->generated_model_count >= SR_MODEL_CACHE_MAX ||
        (size_t)size > SIZE_MAX - sizeof(struct SrGeneratedModelSource))
        return false;

    struct SrGeneratedModelSource **link = sr_generated_model_link(sr, path);
    if (*link || sr_model_cache_slot_of(sr, path) >= 0) return false;
    struct SrGeneratedModelSource *source = JCE_MALLOC(sizeof(*source) + (size_t)size);
    if (!source) return false;
    source->next = NULL;
    source->size = size;
    memcpy(source->path, path, strlen(path) + 1u);
    memcpy(source->bytes, bytes, size);
    *link = source;
    ++sr->generated_model_count;
    return true;
}

JceGeneratedModelStatus jce_scene_renderer_request_generated_glb(
    JceSceneRenderer *sr, const char *path)
{
    if (!sr || !sr_generated_model_path_valid(path) ||
        !*sr_generated_model_link(sr, path))
        return JCE_GENERATED_MODEL_MISSING;

    (void)sr_get_model(sr, path, 0);
    const int slot = sr_model_cache_slot_of(sr, path);
    if (slot < 0) return sr->model_inflight >= SR_MODEL_MAX_INFLIGHT
        ? JCE_GENERATED_MODEL_PENDING : JCE_GENERATED_MODEL_FAILED;
    const SrModelCache *entry = sr->model_cache[slot];
    if (entry->model) return JCE_GENERATED_MODEL_READY;
    return entry->pending ? JCE_GENERATED_MODEL_PENDING : JCE_GENERATED_MODEL_FAILED;
}

bool jce_scene_renderer_release_generated_glb(
    JceSceneRenderer *sr, const char *path)
{
    if (!sr || !sr_generated_model_path_valid(path)) return false;

    struct SrGeneratedModelSource **link = sr_generated_model_link(sr, path);
    struct SrGeneratedModelSource *source = *link;
    if (!source) return false;
    const int slot = sr_model_cache_slot_of(sr, path);
    if (slot >= 0) {
        const JceModel *model = sr->model_cache[slot]->model;
        if (model && sr_model_referenced_by_anim(sr, model)) return false;
        (void)sr_model_cache_remove_slot(sr, slot);
    }
    *link = source->next;
    JCE_FREE(source);
    --sr->generated_model_count;
    return true;
}

bool jce_scene_renderer_release_cached_model(JceSceneRenderer *sr, const char *path)
{
    if (!sr || (sr->has_cbs && sr->cbs.load_model) || sr_generated_model_path_valid(path))
        return false;

    const int slot = sr_model_cache_slot_of(sr, path);
    if (slot < 0) return false;
    const JceModel *model = sr->model_cache[slot]->model;
    if (model && sr_model_referenced_by_anim(sr, model)) return false;
    (void)sr_model_cache_remove_slot(sr, slot);
    return true;
}

uint32_t jce_scene_renderer_evict_models(JceSceneRenderer *sr,
                                         uint64_t budget_bytes)
{
    if (!sr) return 0;
    /* The current eviction budget covers built-in async slots only. Callback
     * results are still cache-owned, but their VRAM charges remain untracked. */
    if (sr->has_cbs && sr->cbs.load_model) return 0;
    if (budget_bytes == 0) return 0;

    uint32_t freed_count = 0;
    uint64_t resident = jce_scene_renderer_model_vram_bytes(sr);

    /* Free least-recently-used eligible model, recompute, repeat.  Backward
     * shift moves only bucket pointers; SrModelCache object addresses are stable. */
    while (resident > budget_bytes) {
        int      victim = -1;
        uint64_t oldest = UINT64_MAX;

        for (uint32_t i = 0; i < sr->model_cache_capacity; i++) {
            SrModelCache *e = sr->model_cache[i];
            if (!e || !e->model) continue;   /* empty / pending / failed */
            if (e->pending) continue;
            if (e->vram_bytes == 0) continue;      /* nothing to reclaim */
            /* Must have gone unreferenced for the whole grace window. */
            uint64_t age = sr->model_frame - e->last_used_frame;
            if (age < SR_MODEL_EVICT_GRACE) continue;
            /* Never free a model a live animation instance still points at. */
            if (sr_model_referenced_by_anim(sr, e->model)) continue;
            if (e->last_used_frame < oldest) {
                oldest = e->last_used_frame;
                victim = i;
            }
        }
        if (victim < 0) break;   /* nothing eligible — bounded best-effort */

        uint64_t freed = sr_model_cache_remove_slot(sr, victim);
        sr->model_evicted_count++;
        freed_count++;
        resident = (freed >= resident) ? 0 : (resident - freed);
        LOG_DEBUG(LOG_TAG,
                  "VRAM evict: freed model (%llu bytes), resident now %llu / budget %llu",
                  (unsigned long long)freed, (unsigned long long)resident,
                  (unsigned long long)budget_bytes);
    }
    return freed_count;
}

void jce_scene_renderer_invalidate_model_cache(JceSceneRenderer *sr)
{
    if (!sr) return;
    sr_model_loading_report(sr, true);
    if (sr->model_bounds_enabled) {
        sr_anim_instances_destroy(sr);
    }
    sr_model_bounds_reset(sr);
    /* One owner for task cancellation, GPU objects, heap slots and the hash
     * table. Invalidations discard failed paths too, so a repaired GLB can
     * load on the next request. No saved authoring data is modified. */
    for (uint32_t i = 0; i < sr->model_cache_capacity; ++i) {
        SrModelCache *e = sr->model_cache[i];
        if (!e) continue;
        if (e->pending) {
            sr_async_task_cancel_and_release(&e->task);
            sr_model_job_destroy(e->job);
            e->job = NULL;
        }
        if (e->model) jce_model_destroy(e->model);
        JCE_FREE(e->batch_members);
        JCE_FREE(e);
        sr->model_cache[i] = NULL;
    }
    JCE_FREE(sr->model_cache);
    sr->model_cache = NULL;
    sr->model_cache_capacity = 0;
    sr->model_cache_used = 0;
    sr->model_lookup_hint = NULL;
    sr->model_inflight = 0;
    sr_model_cache_diagnostics_reset(sr);
    memset(&sr->model_loading_stats, 0, sizeof(sr->model_loading_stats));
    memset(&sr->model_upload_budget, 0, sizeof(sr->model_upload_budget));
}

void jce_scene_renderer_get_lod_stats(const JceSceneRenderer *sr,
                                       JceSceneLodStats *out)
{
    if (!out) return;
    memset(out, 0, sizeof(*out));
    if (!sr) return;
    for (int i = 0; i < JCE_LOD_MAX_LEVELS; i++)
        out->picks[i] = sr->stat_lod_picks[i];
    out->culled      = sr->stat_lod_culled;
    out->enabled     = sr->stat_lod_enabled;
    out->level_count = sr->global_lod ? sr->global_lod->count : 0;
}

void jce_scene_renderer_get_rq_stats(const JceSceneRenderer *sr,
                                      JceSceneRqStats *out)
{
    if (!out) return;
    memset(out, 0, sizeof(*out));
    if (!sr) return;
    out->commands_in     = sr->stat_rq.commands_in;
    out->submits_out     = sr->stat_rq.submits_out;
    out->batches_merged  = sr->stat_rq.batches_merged;
    out->instances_total = sr->stat_rq.instances_total;
    out->enabled         = sr->stat_rq_active;
}

void jce_scene_renderer_get_gpu_driven_stats(
    const JceSceneRenderer *sr, JceSceneGpuDrivenStats *out)
{
    if (!out)
        return;
    if (!sr) {
        memset(out, 0, sizeof(*out));
        return;
    }
    *out = sr->stat_gpu_driven;
}

void jce_scene_renderer_get_occlusion_stats(const JceSceneRenderer *sr,
                                             JceSceneOcclusionStats *out)
{
    if (!out) return;
    memset(out, 0, sizeof(*out));
    if (!sr) return;
    out->total     = sr->stat_occlusion.total_entities;
    out->visible   = sr->stat_occlusion.visible;
    out->occluded  = sr->stat_occlusion.occluded;
    out->warm_up   = sr->stat_occlusion.warm_up;
    out->no_result = sr->stat_occlusion.no_result;
    out->enabled   = sr->stat_occlusion_enabled;
}

void jce_scene_renderer_set_time_of_day(JceSceneRenderer        *sr,
                                         const JceTimeOfDayState *state)
{
    if (!sr) return;
    if (state) {
        sr->tod_state  = *state;
        sr->tod_active = true;
    } else {
        sr->tod_active = false;
    }
}

const JceTimeOfDayState *jce_scene_renderer_get_time_of_day(
    const JceSceneRenderer *sr)
{
    if (!sr || !sr->tod_active) return NULL;
    return &sr->tod_state;
}

void jce_scene_renderer_set_ambient_override(JceSceneRenderer *sr,
                                              const float       color_rgb[3],
                                              float             intensity)
{
    if (!sr) return;
    if (color_rgb) {
        sr->ambient_override_color     = jce_v3(color_rgb[0], color_rgb[1], color_rgb[2]);
        sr->ambient_override_intensity = intensity;
        sr->ambient_override_active    = true;
    } else {
        sr->ambient_override_active    = false;
    }
}

bool jce_scene_renderer_spawn_decal(JceSceneRenderer    *sr,
                                    const JceDecalSpawn *spawn)
{
    if (!sr || !spawn || !sr->pak) return false;
    if (!sr->decals) {
        JceDecalPoolDesc d = { 1024u, sr->pak };
        sr->decals = jce_decals_create(&d);
        if (!sr->decals) return false;   /* shader missing — fail soft */
    }
    return jce_decals_spawn(sr->decals, spawn);
}

/* ── Grass rendering project gate (Stage 1b.6) ─────────────────────── */
/* Mirror of JceRenderSettings.grass_enabled; default false (off at create).
 * The actual draw gate also requires JCE_CAP_INSTANCING + GPU tier >= HIGH
 * (checked each frame in sr_draw_entities).  This setter is the project
 * enable — call it once after loading render_settings.json. */
bool jce_scene_fog_params_from_scene(const JceScene *scene,
                                     JceVolumetricFogParams *out)
{
    if (!out) return false;
    *out = jce_volumetric_fog_default_params();
    if (!scene) return false;

    const JceSceneRenderingSettings *r = jce_scene_get_rendering_settings(scene);
    if (!r) return false;
    if (!r->fog_enabled || r->fog_mode == JCE_SCENE_FOG_NONE) return false;

    out->color_r        = r->fog_color[0];
    out->color_g        = r->fog_color[1];
    out->color_b        = r->fog_color[2];
    out->density        = r->fog_density;
    out->height_falloff = r->fog_height_falloff;
    out->height_origin  = r->fog_height_origin;
    return true;
}

void jce_scene_renderer_set_grass_enabled(JceSceneRenderer *sr, bool on)
{
    if (sr) sr->grass_enabled = on;
}
