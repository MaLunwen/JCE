/*
 * jce_postfx.c  Post-processing effect pipeline implementation.
 *
 * Manages a chain of full-screen passes.  Each pass is a simple
 * full-screen triangle rendered with a specific fragment shader
 * and the previous pass's output as input texture.
 */

#include "jce_shader_deferred.h"
#include "jce_postfx_grade_internal.h"
#include "jce_renderer_shader_profile_internal.h"
#include "jce_renderer_bgfx_callback.h"   /* half decode + host frame index */
#include "os/core/jce_memory.h"      /* JCE_CALLOC / JCE_FREE */
#include "renderer/jce_view_bands.h"
#include <jce/os/core/jce_log.h>
#include <jce/os/core/jce_profiler.h>
#include <jce/os/core/jce_timer.h>
#include <jce/renderer/jce_postfx.h>
#include <jce/renderer/jce_render_pipeline.h>  /* hdr_color: LDR on low tiers */
#include <jce/renderer/jce_shaders.h>
#include <jce/renderer/jce_texture.h>   /* jce_texture_colour_space */
#include <jce/renderer/jce_views.h>

#include <bgfx/c99/bgfx.h>
#include <stdio.h>
#include <stdlib.h>     /* auto exposure: getenv / atoi for the readback cadence */
#include <string.h>

#define LOG_TAG "postfx"

/* Max intermediate FBOs for ping-pong rendering. */
#define POSTFX_MAX_FBOS  4

/* AUTO-EXPOSURE METERING CONSTANTS.
 *
 * 64x64 through the 13-tap dual-filter downsample is 53k stratified samples
 * of the frame -- not four thousand point samples, because the tap offsets are
 * given the DESTINATION texel size, which spreads them across the whole source
 * footprint instead of clustering them in two source texels.  That difference
 * is what makes this an average rather than a lottery.
 *
 * Two staging slots: one readback stays in flight while the next is kicked. */
#define AE_DIM  64u
#define AE_RING 2

/* ── Pipeline struct ───────────────────────────────────────────────── */

struct JcePostFXPipeline {
    jce_allocator_t alloc;
    uint32_t        width;
    uint32_t        height;
    bool            enabled[JCE_POSTFX_COUNT];
    JcePostFXParams params;
    bool            shaders_loaded;
    bool            limited_composite_sampling;
    bool            composite_limit_reported;
    uint16_t        view_base;  /* First bgfx view ID used by jce_postfx_apply(). */

    /* Intermediate framebuffers for ping-pong rendering. */
    bgfx_texture_handle_t    fbo_tex[POSTFX_MAX_FBOS];
    bgfx_frame_buffer_handle_t fbo[POSTFX_MAX_FBOS];
    bool                     fbos_valid;
    /* Published only for complete pairs, from the allocation arguments. */
    uint16_t                 fbo_width[POSTFX_MAX_FBOS];
    uint16_t                 fbo_height[POSTFX_MAX_FBOS];
    uint32_t                 fbo_format[POSTFX_MAX_FBOS];

    /* Shader programs.
     * NOTE: prog_tonemap was removed — fs_composite.sc now handles all
     * tonemapping; the standalone fs_tonemap program is no longer submitted. */
    bgfx_program_handle_t prog_bloom_extract;
    bgfx_program_handle_t prog_bloom_blur;
    bgfx_program_handle_t prog_bloom_combine;
    bgfx_program_handle_t prog_fxaa;
    bgfx_program_handle_t prog_vignette;
    bgfx_program_handle_t prog_chromatic;
    bgfx_program_handle_t prog_grayscale;
    bgfx_program_handle_t prog_composite;  /* uber: combine+tonemap+chromatic+vignette+grayscale */
    bgfx_program_handle_t prog_present;    /* pass-through: output -> backbuffer (runtime path) */
    bgfx_program_handle_t prog_rcas;       /* contrast-adaptive sharpen resolve for dynres upscale */
    bgfx_program_handle_t prog_tsr;        /* temporal super-resolution upscale (dynres) */
    bgfx_program_handle_t prog_motion_vec; /* TAA: depth -> NDC motion delta (RG) */
    bgfx_program_handle_t prog_taa;        /* TAA: resolve current + history -> output */

    /* Uniforms. */
    bgfx_uniform_handle_t u_texColor;
    bgfx_uniform_handle_t u_rcasParams;    /* xy=1/output size, z=sharpness 0..1 */
    bgfx_uniform_handle_t u_tsrTexel;      /* xy=1/render, zw=1/output */
    bgfx_uniform_handle_t u_tsrJitter;     /* xy=jitter render-UV, z=feedback, w=flip */
    bgfx_uniform_handle_t u_texBloom;
    bgfx_uniform_handle_t u_tonemapParams;
    bgfx_uniform_handle_t u_bloomParams;
    bgfx_uniform_handle_t u_blurDir;
    bgfx_uniform_handle_t u_fxaaParams;
    bgfx_uniform_handle_t u_texelSize;
    bgfx_uniform_handle_t u_vignetteParams;
    bgfx_uniform_handle_t u_chromaticParams;
    bgfx_uniform_handle_t u_compositeFlags;   /* x=bloom y=tonemap z=chromatic w=vignette */
    bgfx_uniform_handle_t u_compositeFlags2;  /* x=grayscale y=motionBlur */
    bgfx_uniform_handle_t u_motionBlurParams; /* x=strength y=maxUvLen */
    bgfx_uniform_handle_t u_texDepthComposite; /* depth of field, stage 4 */
    bgfx_uniform_handle_t u_dofParams;         /* four sorted depth edges  */
    bgfx_uniform_handle_t u_texDepth;         /* scene depth sampler (stage 1, custom pass) */
    bgfx_uniform_handle_t u_postfxTime;       /* (elapsed_s, has_depth, 0, 0) — custom pass */
    bgfx_uniform_handle_t u_postfxParams;     /* generic vec4[JCE_POSTFX_CUSTOM_PARAMS] */

    /* TAA uniforms + samplers. */
    bgfx_uniform_handle_t u_taaParams;        /* (feedback, luma_clamp, motion_clamp, 0) */
    bgfx_uniform_handle_t u_taaInvViewProj;   /* inverse UN-jittered scene view*proj (s_texDepth recon) */
    bgfx_uniform_handle_t u_taaPrevViewProj;  /* previous frame UN-jittered view*proj */
    bgfx_uniform_handle_t u_texHistory;       /* TAA history sampler (stage 1, resolve) */
    bgfx_uniform_handle_t u_texMotion;        /* TAA motion sampler  (stage 2, resolve) */

    /* Custom (client) pass — data-driven; the engine is style-agnostic. */
    const JcePakArchive  *shader_pak;         /* retained from load_shaders for lazy custom load */
    bgfx_program_handle_t prog_custom;        /* lazily (re)loaded when custom_name changes */
    char  custom_name[64];                    /* requested custom fs base name ("" = none) */
    char  custom_loaded[64];                  /* name currently compiled into prog_custom */
    char  custom_asset_root[1024];             /* editor/project authored shader overlay */
    bool  custom_needs_depth;
    int   custom_param_count;
    float custom_params[JCE_POSTFX_CUSTOM_PARAMS * 4];

    /* Full-screen quad vertex buffer. */
    bgfx_vertex_buffer_handle_t quad_vb;
    bgfx_index_buffer_handle_t  quad_ib;
    bgfx_vertex_layout_t        quad_layout;

    /* Output texture and framebuffer from the last apply. */
    bgfx_texture_handle_t      output_tex;
    bgfx_frame_buffer_handle_t output_fb;
    int                        output_ping;   /* index into fbo[] */

    /* ── TAA state (opt-in; nothing allocated until first enabled apply) ──
     * The history buffer is PERSISTENT across frames (it must survive the
     * ping-pong chain) and full-res HDR (RGBA16F) to match the scene colour.
     * The motion buffer is regenerated every TAA frame.  Both are sized to
     * the apply target and reallocated on resize (history_valid resets then,
     * so the first post-resize resolve treats history as empty → ~current). */
    bool                       taa_enabled;       /* requested by the renderer */
    bool                       taa_log_reported;  /* status belongs to this pipeline */
    bool                       taa_log_submitted; /* last CPU resolve submission */
    float                      taa_params[4];     /* feedback, luma_clamp, motion_clamp, 0 */
    bool                       taa_have_matrices; /* matrices pushed this frame */
    float                      taa_inv_view_proj[16];
    float                      taa_prev_view_proj[16];
    bgfx_texture_handle_t      taa_history_tex;
    bgfx_frame_buffer_handle_t taa_history_fb;
    bgfx_texture_handle_t      taa_motion_tex;
    bgfx_frame_buffer_handle_t taa_motion_fb;
    bool                       taa_fbos_valid;    /* history allocated; motion is independent */
    bool                       history_valid;     /* a resolve has written history */
    /* EXTERNAL per-object motion-vector texture supplied by the renderer for the
     * frame about to be resolved (the scene renderer's velocity G-buffer).  When
     * valid the TAA pass SKIPS its internal camera-only motion-vec pass and binds
     * THIS texture as s_texMotion instead — so animated/skinned geometry stops
     * ghosting.  Reset to invalid every apply() (one-shot per frame). */
    bgfx_texture_handle_t      taa_ext_motion_tex;

    /* TSR (temporal super-resolution) output-res history — ping-pong so the
     * resolve reads last frame's reconstruction and writes this frame's. Sized
     * to the OUTPUT (native) resolution, distinct from the render-res chain. */
    bgfx_texture_handle_t      tsr_hist_tex[2];
    bgfx_frame_buffer_handle_t tsr_hist_fb[2];
    uint32_t                   tsr_ow, tsr_oh;   /* current output-buffer size */
    int                        tsr_ping;         /* index of the CURRENT buffer */
    bool                       tsr_valid;        /* buffers allocated */
    bool                       tsr_have_history; /* the OTHER buffer holds a frame */
    /* Render-res camera motion buffer for the TSR history reprojection. */
    bgfx_texture_handle_t      tsr_motion_tex;
    bgfx_frame_buffer_handle_t tsr_motion_fb;
    uint32_t                   tsr_mw, tsr_mh;

    /* Selectable tonemap + 3D-LUT grade + soft bloom (Stage 1a.5). */
    int                    tonemap_op;     /* JcePostFXTonemap; 0=ACES default */
    JcePostFXGrade         grade;          /* Borrowed LUT and owned composite resources. */
    float                  bloom_knee;     /* 0 = hard cutoff (legacy) */
    int                    bloom_quality;  /* 0 = single-mip; >0 = pyramid mips */
    bgfx_program_handle_t  prog_bloom_down;
    bgfx_program_handle_t  prog_bloom_up;
    /* Bloom mip pyramid (HIGH/ULTRA). Up to 6 half-res-chain mips. */
    #define POSTFX_BLOOM_MAX_MIPS 6
    bgfx_texture_handle_t      bloom_mip_tex[POSTFX_BLOOM_MAX_MIPS];
    bgfx_frame_buffer_handle_t bloom_mip_fb[POSTFX_BLOOM_MAX_MIPS];
    int                        bloom_mip_count;   /* allocated */
    uint32_t                   bloom_mip_w[POSTFX_BLOOM_MAX_MIPS];
    uint32_t                   bloom_mip_h[POSTFX_BLOOM_MAX_MIPS];
    bool                       bloom_mips_valid;

    /* AUTO EXPOSURE (eye adaptation).
     * The LAW is jce_auto_exposure.c and is asserted headlessly there.  What
     * lives here is the MEASUREMENT: one downsample of the chain input into a
     * small RGBA16F target, blitted into a READ_BACK staging copy that the CPU
     * harvests a few frames later.
     *
     * NOT jce_render_readback: that queue is created FROM a JceRenderer and
     * this module is handed an allocator and a size, never a renderer.  The
     * blit + bgfx_read_texture pair below is the same one jce_impostor.c,
     * jce_gi_probes.c and the headless capture already use, inside this layer.
     *
     * A RING plus a CADENCE, both for reasons that were measured, not
     * guessed: bgfx_read_texture maps the staging texture immediately on
     * D3D11 (jce_gi_probes.c records ~10 ms under load), so metering every
     * frame would cost more than everything else in the chain put together,
     * and one slot would stall on its own previous read. */
    bool                       ae_enabled;
    JceAutoExposureDesc        ae_desc;
    float                      ae_ev;            /* adapted, in EV */
    float                      ae_measured;      /* last completed log-average */
    bool                       ae_have_ev;       /* a measurement has landed */
    uint64_t                   ae_last_ns;       /* for dt; 0 = no previous */
    uint32_t                   ae_apply_ix;      /* cadence counter */
    bgfx_texture_handle_t      ae_small_tex;
    bgfx_frame_buffer_handle_t ae_small_fb;
    bgfx_texture_handle_t      ae_staging[AE_RING];
    uint16_t                  *ae_pixels[AE_RING];   /* RGBA16F halves */
    uint32_t                   ae_ready[AE_RING];    /* frame the read lands */
    bool                       ae_inflight[AE_RING]; /* 0 is a real frame id */
    bool                       ae_targets_valid;
    int                        ae_support;       /* -1 unknown, 1 yes, 0 no */

    /* MOTION BLUR.  No target and no view of its own: it is a different way of
     * sampling s_texColor inside the composite, so it costs one sampler and
     * one branch.  What it does need is a motion source, and `mb_active`
     * records whether it actually got one on the last apply -- "enabled" and
     * "doing something" are different questions and this engine has shipped
     * the gap between them more than once. */
    bool                       mb_enabled;
    float                      mb_intensity;
    float                      mb_max_uv;
    bool                       mb_active;

    /* Depth of field.  dof_depths is the FOUR stored-depth edges the shader
     * takes, sorted low..high: [0],[1] the in-focus band, [2],[3] where the
     * blur reaches full.  Computed here from metres because only this side
     * knows the projection -- see the header. */
    bool                       dof_enabled;
    bool                       dof_valid;      /* a projection was supplied */
    bool                       dof_active;     /* ...and depth was bound */
    float                      dof_max_coc;
    float                      dof_depths[4];
};

static void reset_output_state(JcePostFXPipeline *pipeline)
{
    if (!pipeline) return;

    pipeline->output_tex = (bgfx_texture_handle_t){ UINT16_MAX };
    pipeline->output_fb = (bgfx_frame_buffer_handle_t){ UINT16_MAX };
    pipeline->output_ping = -1;
    pipeline->mb_active = false;
    pipeline->dof_active = false;
}

/* ── Default parameters ────────────────────────────────────────────── */

JcePostFXParams jce_postfx_default_params(void)
{
    JcePostFXParams p;
    memset(&p, 0, sizeof(p));
    p.exposure             = 1.0f;
    p.gamma                = 2.2f;
    p.bloom_threshold      = 1.0f;
    p.bloom_intensity      = 0.5f;
    p.fxaa_span_max        = 8.0f;
    p.fxaa_reduce_min      = 1.0f / 128.0f;
    p.fxaa_reduce_mul      = 1.0f / 8.0f;
    p.vignette_intensity   = 0.3f;
    p.vignette_smoothness  = 2.0f;
    p.chromatic_strength   = 0.005f;
    return p;
}

/* ── Full-screen quad vertex data ───────────────────────────────────── */

typedef struct {
    float x, y, z;
    float u, v;
} PostfxVertex;

static const PostfxVertex s_quad_verts[4] = {
    { -1.0f,  1.0f, 0.0f,   0.0f, 0.0f },
    {  1.0f,  1.0f, 0.0f,   1.0f, 0.0f },
    { -1.0f, -1.0f, 0.0f,   0.0f, 1.0f },
    {  1.0f, -1.0f, 0.0f,   1.0f, 1.0f },
};

static const uint16_t s_quad_indices[6] = { 0, 2, 1, 1, 2, 3 };

/* ── FBO helpers ───────────────────────────────────────────────────── */

/* Color format for every post-FX intermediate target (ping-pong chain, bloom
 * pyramid, TAA history/motion).  RGBA16F keeps the HDR range through the
 * chain, but not every backend can render to it (ES2/WebGL1-class devices,
 * some ANGLE configs lack the FRAMEBUFFER cap bit) — creating the FBO anyway
 * makes bgfx fail the frame-buffer, and the whole post chain silently goes
 * black on just those backends.  Fall back to RGBA8 like the editor's
 * offscreen bridge does (jce_offscreen_target.c). Bloom becomes LDR-clamped
 * (extraction over threshold 1.0 mostly no-ops); TAA remains disabled. */
static bgfx_texture_format_t postfx_color_format(void)
{
    /* A renderer/context may be replaced during this process. Query its current
     * capability rather than retaining the previous device's answer. */
    const bgfx_caps_t *caps = bgfx_get_caps();
    if (!caps || (caps->formats[BGFX_TEXTURE_FORMAT_RGBA16F]
                  & BGFX_CAPS_FORMAT_TEXTURE_FRAMEBUFFER) == 0)
        return BGFX_TEXTURE_FORMAT_RGBA8;

    /* The pipeline's hdr_color flag is false on the LOW and MEDIUM tiers --
     * PBR, bloom, SSAO, SSR and TAA are all off there, so nothing consumes
     * values above 1.0 and the extra precision buys nothing.  It was never
     * consulted here, so a low-end machine that merely *could* do RGBA16F
     * still paid 8 bytes per pixel for every full-resolution target: at 1080p
     * that is 8.3 MB each, across the composite, bloom and TAA buffers.
     * Asked live rather than cached because the pipeline can be re-applied
     * (tier default, then the project's .rp.json) after the first probe. */
    if (!jce_render_pipeline_is_feature_enabled("hdr_color"))
        return BGFX_TEXTURE_FORMAT_RGBA8;
    return BGFX_TEXTURE_FORMAT_RGBA16F;
}

/* Each completed FBO retains its attachment reference. Create without an
 * ownership transfer and retire the caller texture reference on both success
 * and failure, so validation and handle exhaustion share one rollback path. */
/* Bloom works at HALF resolution, as it does in every standard engine
 * (Unity's bloom starts at half-res, Unreal downsamples, Godot uses mips).
 * Bloom is a low-frequency effect: a full-resolution blur buffer buys no
 * detail it can represent, and at 1600x1000 the two bloom buffers cost
 * 12.8 MB of the LOW tier's 44 MB budget.  Halving each axis quarters that.
 * The blur step uses THIS buffer's texel size, so the screen-space blur
 * radius is preserved rather than halved. */
static uint32_t postfx_bloom_w(const JcePostFXPipeline *p)
{ uint32_t v = p->width  / 2u; return v ? v : 1u; }
static uint32_t postfx_bloom_h(const JcePostFXPipeline *p)
{ uint32_t v = p->height / 2u; return v ? v : 1u; }

/* FBO 2 (bloom accumulation) and FBO 3 (legacy blur scratch) are the bloom
 * buffers; 0 and 1 are the full-resolution composite ping-pong pair. */
static bool postfx_fbo_is_bloom(int i) { return i == 2 || i == 3; }

static void alloc_one_fbo(JcePostFXPipeline *p, int i)
{
    const uint16_t fw = (uint16_t)(postfx_fbo_is_bloom(i) ? postfx_bloom_w(p) : p->width);
    const uint16_t fh = (uint16_t)(postfx_fbo_is_bloom(i) ? postfx_bloom_h(p) : p->height);
    const bgfx_texture_format_t format = postfx_color_format();
    p->fbo_width[i] = p->fbo_height[i] = 0;
    p->fbo_format[i] = JCE_POSTFX_OUTPUT_FORMAT_UNKNOWN;
    if (!fw || !fh) return;
    bgfx_texture_handle_t texture = bgfx_create_texture_2d(
        fw, fh, false, 1, format,
        BGFX_TEXTURE_RT | BGFX_SAMPLER_U_CLAMP | BGFX_SAMPLER_V_CLAMP, NULL, 0);
    if (texture.idx == UINT16_MAX) return;
    bgfx_attachment_t at;
    memset(&at, 0, sizeof(at));
    bgfx_attachment_init(&at, texture, BGFX_ACCESS_WRITE, 0, 1, 0, BGFX_RESOLVE_NONE);
    bgfx_frame_buffer_handle_t framebuffer =
        bgfx_create_frame_buffer_from_attachment(1, &at, false);
    bgfx_destroy_texture(texture); /* FBO keeps its own ref only on success. */
    if (framebuffer.idx == UINT16_MAX) return;
    p->fbo_tex[i] = texture;
    p->fbo[i] = framebuffer;
    p->fbo_width[i] = fw;
    p->fbo_height[i] = fh;
    p->fbo_format[i] = format == BGFX_TEXTURE_FORMAT_RGBA16F
        ? JCE_POSTFX_OUTPUT_FORMAT_RGBA16F : JCE_POSTFX_OUTPUT_FORMAT_RGBA8;
}

static void create_fbos(JcePostFXPipeline *p)
{
    if (p->fbos_valid) return;
    /* Standard "allocate only what the enabled chain needs": create just the
     * first composite target (FBO 0) up front.  The second ping-pong target
     * (FBO 1) is allocated lazily by ensure_composite_fbo() only when the chain
     * has a 2nd full-screen pass (FXAA / custom); the bloom buffers (2/3)
     * lazily by ensure_bloom_fbos().  So a single-pass chain (tonemap-only — the
     * LOW-tier case) uses ONE full-res RGBA16F target instead of four
     * (~48MB saved at 1080p). */
    alloc_one_fbo(p, 0);
    p->fbos_valid = p->fbo[0].idx != UINT16_MAX;
}

/* Lazily allocate a composite ping-pong target (FBO 0 or 1); no-op if present. */
static void ensure_composite_fbo(JcePostFXPipeline *p, int i)
{
    if (p->fbo[i].idx != UINT16_MAX) return;
    alloc_one_fbo(p, i);
}

/* Lazily allocate the bloom-input/accumulation buffer (FBO 2); no-op once
 * present.  FBO 3 (the legacy single-mip horizontal-blur scratch) is allocated
 * separately by ensure_bloom_blur_h_fbo() ONLY on the legacy bloom path — the
 * HIGH/ULTRA dual-filter pyramid never touches it, so it stays unallocated
 * there (saves a full-res RGBA16F, ~16.6 MB @1080p).  Freed together with the
 * composite pair in destroy_fbos(). */
static void ensure_bloom_fbos(JcePostFXPipeline *p)
{
    if (p->fbo[2].idx != UINT16_MAX) return;
    alloc_one_fbo(p, 2);
}

/* Lazily allocate FBO 3 (legacy bloom horizontal-blur scratch); no-op once
 * present.  Returns true when fbo[3] is valid for use this frame. */
static bool ensure_bloom_blur_h_fbo(JcePostFXPipeline *p)
{
    if (p->fbo[3].idx == UINT16_MAX) alloc_one_fbo(p, 3);
    return p->fbo[3].idx != UINT16_MAX;
}

static void destroy_fbos(JcePostFXPipeline *p)
{
    for (int i = 0; i < POSTFX_MAX_FBOS; i++) {
        const bgfx_frame_buffer_handle_t framebuffer = p->fbo[i];
        p->fbo[i].idx = p->fbo_tex[i].idx = UINT16_MAX;
        p->fbo_width[i] = p->fbo_height[i] = 0;
        p->fbo_format[i] = JCE_POSTFX_OUTPUT_FORMAT_UNKNOWN;
        if (framebuffer.idx != UINT16_MAX)
            bgfx_destroy_frame_buffer(framebuffer);
    }
    p->fbos_valid = false;
}

/* ── Bloom mip pyramid FBO helpers ──────────────────────────────────── */

static void destroy_bloom_mips(JcePostFXPipeline *p)
{
    if (!p->bloom_mips_valid) return;
    for (int i = 0; i < POSTFX_BLOOM_MAX_MIPS; i++) {
        if (p->bloom_mip_fb[i].idx != UINT16_MAX)
            bgfx_destroy_frame_buffer(p->bloom_mip_fb[i]);  /* destroyTextures=true */
        p->bloom_mip_fb[i].idx  = UINT16_MAX;
        p->bloom_mip_tex[i].idx = UINT16_MAX;  /* owned by the FB */
    }
    p->bloom_mip_count = 0;
    p->bloom_mips_valid = false;
}

/* Lazily allocate (or reallocate if count changed) the bloom mip pyramid
 * FBOs.  Each mip is half the resolution of the previous level, so mip 0
 * is width/2 x height/2, mip 1 is width/4 x height/4, etc.
 * Uses RGBA16F to keep the full HDR range through the pyramid.
 * destroyTextures=true so the texture is freed with the frame buffer. */
static void ensure_bloom_mips(JcePostFXPipeline *p, int mip_count)
{
    if (mip_count < 0) mip_count = 0;
    if (mip_count > POSTFX_BLOOM_MAX_MIPS) mip_count = POSTFX_BLOOM_MAX_MIPS;

    /* If already allocated with the same count and valid, nothing to do. */
    if (p->bloom_mips_valid && p->bloom_mip_count == mip_count) return;

    /* Free existing pyramid (resize or count change). */
    destroy_bloom_mips(p);
    if (mip_count == 0) return;

    for (int i = 0; i < mip_count; i++) {
        uint32_t w = p->width  >> (i + 1);
        uint32_t h = p->height >> (i + 1);
        if (w < 1) w = 1;
        if (h < 1) h = 1;
        p->bloom_mip_w[i] = w;
        p->bloom_mip_h[i] = h;

        p->bloom_mip_tex[i] = bgfx_create_texture_2d(
            (uint16_t)w, (uint16_t)h, false, 1,
            postfx_color_format(),
            BGFX_TEXTURE_RT | BGFX_SAMPLER_U_CLAMP | BGFX_SAMPLER_V_CLAMP, NULL, 0);

        bgfx_attachment_t at;
        memset(&at, 0, sizeof(at));
        bgfx_attachment_init(&at, p->bloom_mip_tex[i], BGFX_ACCESS_WRITE,
                             0, 1, 0, BGFX_RESOLVE_NONE);
        p->bloom_mip_fb[i] = bgfx_create_frame_buffer_from_attachment(1, &at, true);
    }
    p->bloom_mip_count  = mip_count;
    p->bloom_mips_valid = true;
}

/* ── TAA persistent FBO helpers ─────────────────────────────────────── */

/* Keep the texture's caller reference on every path. Pinned bgfx transfers
 * destroyTextures=true after handle allocation (even if that fails), but a
 * validation failure returns before that transfer. Explicit ownership avoids
 * guessing which failure occurred. The FBO retains only its attachment ref. */
static bool create_taa_target(const JcePostFXPipeline *p,
                              bgfx_texture_handle_t *texture_out,
                              bgfx_frame_buffer_handle_t *framebuffer_out)
{
    bgfx_texture_handle_t texture = bgfx_create_texture_2d(
        (uint16_t)p->width, (uint16_t)p->height, false, 1,
        postfx_color_format(),
        BGFX_TEXTURE_RT | BGFX_SAMPLER_U_CLAMP | BGFX_SAMPLER_V_CLAMP, NULL, 0);
    if (texture.idx == UINT16_MAX) return false;
    bgfx_attachment_t at;
    memset(&at, 0, sizeof(at));
    bgfx_attachment_init(&at, texture, BGFX_ACCESS_WRITE,
                         0, 1, 0, BGFX_RESOLVE_NONE);
    bgfx_frame_buffer_handle_t framebuffer =
        bgfx_create_frame_buffer_from_attachment(1, &at, false);
    if (framebuffer.idx == UINT16_MAX) {
        bgfx_destroy_texture(texture);
        return false;
    }
    *texture_out = texture;
    *framebuffer_out = framebuffer;
    return true;
}

static void destroy_taa_target(bgfx_texture_handle_t *texture,
                               bgfx_frame_buffer_handle_t *framebuffer)
{
    const bgfx_texture_handle_t owned_texture = *texture;
    const bgfx_frame_buffer_handle_t owned_framebuffer = *framebuffer;
    texture->idx = framebuffer->idx = UINT16_MAX;
    if (owned_framebuffer.idx != UINT16_MAX)
        bgfx_destroy_frame_buffer(owned_framebuffer);
    if (owned_texture.idx != UINT16_MAX)
        bgfx_destroy_texture(owned_texture);
}

/* Allocate the persistent TAA history (RGBA16F, HDR like the scene colour)
 * and motion (RGBA16F; RG would suffice but RGBA16F matches the existing
 * FBO format helper and is universally RT-able) framebuffers at the current
 * pipeline size.  History is the previous resolve; the resolve reprojects
 * into it, so it must NOT participate in the ping-pong chain. */
static void create_taa_fbos(JcePostFXPipeline *p)
{
    if (p->taa_fbos_valid) return;

    if (!create_taa_target(p, &p->taa_history_tex, &p->taa_history_fb)) return;

    /* NOTE: the camera-only motion buffer (taa_motion_tex/fb) is NOT allocated
     * here — it is DEAD whenever the renderer supplies an external per-object
     * velocity G-buffer (jce_postfx_set_taa_motion_tex), which the editor and
     * runtime always do when TAA is on.  It is allocated lazily by
     * ensure_taa_motion_fbo() only when the camera-only fallback actually runs,
     * saving a full-res RGBA16F (~16.6 MB @1080p) in the common path. */
    p->taa_fbos_valid = true;
    p->history_valid  = false;  /* fresh buffers → no usable history yet */
}

/* Lazily allocate the camera-only motion buffer (full-res RGBA16F) the first
 * time the no-external-velocity TAA fallback needs it.  Returns true when
 * taa_motion_fb is valid for use this frame. */
static bool ensure_taa_motion_fbo(JcePostFXPipeline *p)
{
    if (p->taa_motion_fb.idx != UINT16_MAX) return true;
    return create_taa_target(p, &p->taa_motion_tex, &p->taa_motion_fb);
}

static void destroy_taa_fbos(JcePostFXPipeline *p)
{
    /* Motion blur can allocate motion without ever allocating TAA history. */
    destroy_taa_target(&p->taa_history_tex, &p->taa_history_fb);
    destroy_taa_target(&p->taa_motion_tex, &p->taa_motion_fb);
    p->taa_fbos_valid = false;
    p->history_valid  = false;
}

static void release_postfx_program(bgfx_program_handle_t *program)
{
    jce_shader_program_destroy((JceShaderHandle){ program->idx });
    program->idx = UINT16_MAX;
}

static void release_stock_programs(JcePostFXPipeline *pipeline)
{
    bgfx_program_handle_t *programs[] = {
        &pipeline->prog_bloom_extract,
        &pipeline->prog_bloom_blur,
        &pipeline->prog_bloom_combine,
        &pipeline->prog_fxaa,
        &pipeline->prog_vignette,
        &pipeline->prog_chromatic,
        &pipeline->prog_grayscale,
        &pipeline->prog_composite,
        &pipeline->prog_present,
        &pipeline->prog_rcas,
        &pipeline->prog_tsr,
        &pipeline->prog_motion_vec,
        &pipeline->prog_taa,
        &pipeline->prog_bloom_down,
        &pipeline->prog_bloom_up,
    };
    for (size_t i = 0; i < sizeof programs / sizeof programs[0]; ++i)
        release_postfx_program(programs[i]);
}

/* Keep ownership handles intact; only submission uses the concrete program. */
static bool postfx_program_ready(bgfx_program_handle_t program)
{
    return jce_shader_deferred_resolve(program.idx) != UINT16_MAX;
}

static bool submit_postfx(uint16_t view_id, bgfx_program_handle_t program)
{
    program.idx = jce_shader_deferred_resolve(program.idx);
    if (program.idx == UINT16_MAX) {
        bgfx_discard(BGFX_DISCARD_ALL);
        return false;
    }
    bgfx_submit(view_id, program, 0, BGFX_DISCARD_ALL);
    return true;
}

/* ── Full-screen quad draw ─────────────────────────────────────────── */

static bool draw_fullscreen(JcePostFXPipeline *p, uint16_t view_id,
                            bgfx_program_handle_t prog)
{
    if (p->quad_vb.idx == UINT16_MAX || p->quad_ib.idx == UINT16_MAX) {
        bgfx_discard(BGFX_DISCARD_ALL);
        return false;
    }
    bgfx_set_vertex_buffer(0, p->quad_vb, 0, 4);
    bgfx_set_index_buffer(p->quad_ib, 0, 6);
    bgfx_set_state(BGFX_STATE_WRITE_RGB | BGFX_STATE_WRITE_A, 0);
    return submit_postfx(view_id, prog);
}

/* AUTO EXPOSURE: targets, metering, adaptation. */

static void ae_destroy_targets(JcePostFXPipeline *p)
{
    if (p->ae_small_fb.idx != UINT16_MAX) {
        bgfx_destroy_frame_buffer(p->ae_small_fb);
        p->ae_small_fb.idx = UINT16_MAX;
    }
    if (p->ae_small_tex.idx != UINT16_MAX) {
        bgfx_destroy_texture(p->ae_small_tex);
        p->ae_small_tex.idx = UINT16_MAX;
    }
    for (int i = 0; i < AE_RING; ++i) {
        if (p->ae_staging[i].idx != UINT16_MAX) {
            bgfx_destroy_texture(p->ae_staging[i]);
            p->ae_staging[i].idx = UINT16_MAX;
        }
        if (p->ae_pixels[i]) { JCE_FREE(p->ae_pixels[i]); p->ae_pixels[i] = NULL; }
        p->ae_inflight[i] = false;
        p->ae_ready[i]    = 0u;
    }
    p->ae_targets_valid = false;
}

/* Can this backend do the metering at all?  Answered ONCE and cached, because
 * the honest answer on a GLES2/WebGL1-class target is no and a per-frame caps
 * query for a fixed answer is just cost.  A backend that cannot do it leaves
 * auto exposure OFF and says so -- rather than metering nothing and holding
 * the exposure at whatever the first frame happened to be, which is the
 * failure mode that reads on screen as "the feature does nothing". */
static bool ae_supported(JcePostFXPipeline *p)
{
    if (p->ae_support >= 0) return p->ae_support == 1;
    const bgfx_caps_t *caps = bgfx_get_caps();
    const bool ok = caps &&
        (caps->supported & BGFX_CAPS_TEXTURE_BLIT) != 0 &&
        (caps->supported & BGFX_CAPS_TEXTURE_READ_BACK) != 0 &&
        (caps->formats[BGFX_TEXTURE_FORMAT_RGBA16F] &
         BGFX_CAPS_FORMAT_TEXTURE_FRAMEBUFFER) != 0;
    p->ae_support = ok ? 1 : 0;
    if (!ok)
        LOG_WARN(LOG_TAG, "auto exposure unavailable on this backend "
                 "(needs texture blit + read-back + an RGBA16F render target); "
                 "exposure stays at the authored value");
    return ok;
}

static bool ae_ensure_targets(JcePostFXPipeline *p)
{
    if (p->ae_targets_valid) return true;
    if (!ae_supported(p))    return false;

    bgfx_texture_handle_t att = bgfx_create_texture_2d(
        (uint16_t)AE_DIM, (uint16_t)AE_DIM, false, 1,
        BGFX_TEXTURE_FORMAT_RGBA16F,
        BGFX_TEXTURE_RT | BGFX_SAMPLER_U_CLAMP | BGFX_SAMPLER_V_CLAMP, NULL, 0);
    if (att.idx == UINT16_MAX) return false;
    p->ae_small_tex = att;
    /* Keep the pipeline texture owner even when framebuffer admission fails. */
    p->ae_small_fb  = bgfx_create_frame_buffer_from_handles(1, &att, false);
    if (p->ae_small_fb.idx == UINT16_MAX) {
        bgfx_destroy_texture(att);
        p->ae_small_tex.idx = UINT16_MAX;
        return false;
    }

    for (int i = 0; i < AE_RING; ++i) {
        /* BLIT_DST | READ_BACK is the pair bgfx requires.  With only one of
         * them the blit succeeds and the read returns nothing, in silence. */
        p->ae_staging[i] = bgfx_create_texture_2d(
            (uint16_t)AE_DIM, (uint16_t)AE_DIM, false, 1,
            BGFX_TEXTURE_FORMAT_RGBA16F,
            BGFX_TEXTURE_BLIT_DST | BGFX_TEXTURE_READ_BACK, NULL, 0);
        p->ae_pixels[i] = (uint16_t *)JCE_CALLOC(1, AE_DIM * AE_DIM * 4u *
                                                 sizeof(uint16_t));
        if (p->ae_staging[i].idx == UINT16_MAX || !p->ae_pixels[i]) {
            ae_destroy_targets(p);
            return false;
        }
    }
    p->ae_targets_valid = true;
    return true;
}

/* Harvest whatever readback bgfx has promised is complete.  The result lands
 * in ae_measured. */
static void ae_harvest(JcePostFXPipeline *p)
{
    const uint32_t now = jce_rcb_host_frame_index();
    for (int i = 0; i < AE_RING; ++i) {
        if (!p->ae_inflight[i] || now < p->ae_ready[i]) continue;
        const float measured = jce_auto_exposure_log_average_rgba16f(
                                   p->ae_pixels[i], AE_DIM * AE_DIM);
        p->ae_inflight[i] = false;
        /* A frame that has not drawn yet meters as the floor.  Steering on it
         * pins the exposure at max_ev and every level opens blown out; see
         * jce_auto_exposure_measurement_is_usable(). */
        if (!jce_auto_exposure_measurement_is_usable(measured)) continue;
        p->ae_measured = measured;
        if (!p->ae_have_ev) {
            /* The FIRST measurement SNAPS.  Fading in from an arbitrary
             * starting EV would open every level on a one-second exposure
             * ramp nobody asked for. */
            p->ae_ev      = jce_auto_exposure_target_ev(p->ae_measured,
                                                        &p->ae_desc);
            p->ae_have_ev = true;
            /* Say what it decided, once per lock.  An exposure that is being
             * driven and one that is stuck look identical on screen, and this
             * line is the difference between reading a screenshot and
             * measuring one. */
            LOG_INFO(LOG_TAG, "auto exposure locked: scene L=%.5f -> EV %+.2f "
                     "(x%.3f), clamp [%.1f, %.1f]",
                     (double)p->ae_measured, (double)p->ae_ev,
                     (double)jce_auto_exposure_multiplier(p->ae_ev),
                     (double)p->ae_desc.min_ev, (double)p->ae_desc.max_ev);
        }
    }
}

/* One metering pass + one readback kick, on the pipeline's own view band. */
static void ae_meter(JcePostFXPipeline *p, uint16_t view_id,
                     uint16_t blit_view, bgfx_texture_handle_t src)
{
    /* The cadence.  15 Hz by default at 60 fps -- an order of magnitude faster
     * than an adaptation whose time constant is a second, and a quarter of the
     * D3D11 map cost.  JCE_AE_READBACK overrides it, matching JCE_GI_READBACK
     * next door so there is one spelling for "how often do we pay the sync". */
    static int s_cadence = -1;
    if (s_cadence < 0) {
        const char *v = getenv("JCE_AE_READBACK");
        s_cadence = (v && v[0]) ? atoi(v) : 4;
        if (s_cadence < 1) s_cadence = 1;
    }
    const bool kick = (p->ae_apply_ix % (uint32_t)s_cadence) == 0u;
    p->ae_apply_ix++;
    if (!kick) return;

    int slot = -1;
    for (int i = 0; i < AE_RING; ++i)
        if (!p->ae_inflight[i]) { slot = i; break; }
    if (slot < 0) return;            /* both in flight: skip, never stall */

    bgfx_set_view_rect(view_id, 0, 0, (uint16_t)AE_DIM, (uint16_t)AE_DIM);
    bgfx_set_view_frame_buffer(view_id, p->ae_small_fb);
    bgfx_set_view_clear(view_id, BGFX_CLEAR_COLOR, 0x00000000, 1.0f, 0);
    bgfx_set_view_name(view_id, "PostFX/AutoExposureMeter", INT32_MAX);
    bgfx_set_texture(0, p->u_texColor, src, UINT32_MAX);

    /* DESTINATION texel size, deliberately.  The shader's taps are in
     * u_texelSize units, so handing it 1/src would cluster all 13 of them
     * inside two source texels and turn a 53k-sample average into 4k point
     * samples that alias on anything thin and bright. */
    const float ts[4] = { 1.0f / (float)AE_DIM, 1.0f / (float)AE_DIM,
                          (float)AE_DIM, (float)AE_DIM };
    bgfx_set_uniform(p->u_texelSize, ts, 1);
    /* w = 0: the plain weighted box.  NOT the Karis path -- Karis is a
     * firefly-suppressing weighted average, which is exactly what you want
     * for bloom and exactly what you must not use for a measurement, because
     * it is biased by construction. */
    const float bp[4] = { 0.0f, 0.0f, 0.0f, 0.0f };
    bgfx_set_uniform(p->u_bloomParams, bp, 1);
    draw_fullscreen(p, view_id, p->prog_bloom_down);

    /* A DIFFERENT VIEW, and one that sorts AFTER the draw above.
     *
     * bgfx runs a view's blit queue BEFORE that view's draw calls, so blitting
     * on view_id copies the metering target as it stood at the start of the
     * view -- which, because the view clears, is a buffer of zeros.  It then
     * reads back perfectly, produces a log-average pinned at the luminance
     * floor, and drives the exposure to its +8 EV clamp: a 256x multiplier on
     * every pixel, from a measurement of nothing.  That is what happened here
     * on the first GPU run, and the screenshot comparison called it a 94.9%
     * change -- a signal that looked like the feature working.
     *
     * jce_impostor.c ("a blit view that sorts AFTER every cell view") and
     * jce_gi_probes.c both take a separate blit view for exactly this. */
    bgfx_blit(blit_view, p->ae_staging[slot], 0, 0, 0, 0,
              p->ae_small_tex, 0, 0, 0, 0,
              (uint16_t)AE_DIM, (uint16_t)AE_DIM, 1);
    p->ae_ready[slot]    = bgfx_read_texture(p->ae_staging[slot],
                                             p->ae_pixels[slot], 0, 0);
    p->ae_inflight[slot] = true;
}

/* Advance the adapted EV toward whatever the last measurement asked for.
 *
 * dt comes from the engine clock rather than a caller-supplied value ON
 * PURPOSE: a jce_postfx_set_delta_time() would be a further wiring point a
 * consumer can forget, and forgetting it would freeze the adaptation without
 * erroring -- the exact shape of defect this whole feature is answering. */
static void ae_advance(JcePostFXPipeline *p)
{
    const uint64_t now = jce_time_ticks_ns();
    float dt = 0.0f;
    if (p->ae_last_ns != 0u && now > p->ae_last_ns)
        dt = (float)((double)(now - p->ae_last_ns) * 1.0e-9);
    p->ae_last_ns = now;
    /* A long stall (a load, a paused editor, a breakpoint) must not be spent
     * as travel; one second already converges across the whole clamp. */
    if (dt > 1.0f) dt = 1.0f;
    if (!p->ae_have_ev) return;

    const float target = jce_auto_exposure_target_ev(p->ae_measured, &p->ae_desc);
    p->ae_ev = jce_auto_exposure_step(p->ae_ev, target, dt, &p->ae_desc);
}

/* Everything above, in the order the frame needs it. */
static void ae_update(JcePostFXPipeline *p, uint16_t view_id,
                      uint16_t blit_view, bgfx_texture_handle_t src)
{
    if (!p->ae_enabled) return;
    if (!postfx_program_ready(p->prog_bloom_down)) return;  /* metering shader absent */
    if (!ae_ensure_targets(p)) return;
    ae_harvest(p);
    ae_advance(p);
    ae_meter(p, view_id, blit_view, src);
}

/* The exposure the tonemap is handed this frame. */
static float ae_effective_exposure(const JcePostFXPipeline *p)
{
    if (!p->ae_enabled || !p->ae_have_ev) return p->params.exposure;
    /* params.exposure becomes the artist's MULTIPLIER on the adapted value,
     * rather than a number that is silently thrown away. */
    return p->params.exposure * jce_auto_exposure_multiplier(p->ae_ev);
}

/* ── Create / Destroy ──────────────────────────────────────────────── */

JcePostFXPipeline *jce_postfx_create(jce_allocator_t alloc,
                                     uint32_t width, uint32_t height)
{
    JcePostFXPipeline *p = (JcePostFXPipeline *)alloc.alloc(
        sizeof(JcePostFXPipeline), alloc.ctx);
    if (!p) return NULL;

    memset(p, 0, sizeof(*p));
    p->alloc  = alloc;
    p->width  = width;
    p->height = height;
    p->params = jce_postfx_default_params();
    p->shaders_loaded = false;
    p->fbos_valid = false;

    /* Initialize handles to invalid. */
    p->quad_vb.idx = UINT16_MAX;
    p->quad_ib.idx = UINT16_MAX;
    for (int i = 0; i < POSTFX_MAX_FBOS; i++) {
        p->fbo[i].idx     = UINT16_MAX;
        p->fbo_tex[i].idx = UINT16_MAX;
    }
    p->prog_bloom_extract.idx = UINT16_MAX;
    p->prog_bloom_blur.idx    = UINT16_MAX;
    p->prog_bloom_combine.idx = UINT16_MAX;
    p->prog_fxaa.idx          = UINT16_MAX;
    p->prog_vignette.idx      = UINT16_MAX;
    p->prog_chromatic.idx     = UINT16_MAX;
    p->prog_grayscale.idx     = UINT16_MAX;
    p->prog_composite.idx     = UINT16_MAX;
    p->prog_present.idx        = UINT16_MAX;
    p->prog_rcas.idx          = UINT16_MAX;
    p->prog_tsr.idx           = UINT16_MAX;
    p->tsr_hist_tex[0].idx    = UINT16_MAX;
    p->tsr_hist_tex[1].idx    = UINT16_MAX;
    p->tsr_hist_fb[0].idx     = UINT16_MAX;
    p->tsr_hist_fb[1].idx     = UINT16_MAX;
    p->tsr_ow = p->tsr_oh = 0;
    p->tsr_ping = 0;
    p->tsr_valid = false;
    p->tsr_have_history = false;
    p->tsr_motion_tex.idx = UINT16_MAX;
    p->tsr_motion_fb.idx  = UINT16_MAX;
    p->tsr_mw = p->tsr_mh = 0;
    p->prog_motion_vec.idx    = UINT16_MAX;
    p->prog_taa.idx           = UINT16_MAX;
    p->prog_custom.idx        = UINT16_MAX;
    p->shader_pak             = NULL;

    /* TAA: nothing allocated until the renderer first enables it. */
    p->taa_enabled       = false;
    p->taa_have_matrices = false;
    p->taa_fbos_valid    = false;
    p->history_valid     = false;
    p->taa_history_tex.idx = UINT16_MAX;
    p->taa_history_fb.idx  = UINT16_MAX;
    p->taa_motion_tex.idx  = UINT16_MAX;
    p->taa_motion_fb.idx   = UINT16_MAX;
    p->taa_ext_motion_tex.idx = UINT16_MAX;
    p->taa_params[0] = 0.9f;   /* feedback   -- see r.taa.* cvars; the */
    p->taa_params[1] = 1.0f;   /* luma_clamp    per-frame jce_postfx_set_taa */
    p->taa_params[2] = 1.0f;   /* motion_clamp  call is what actually owns    */
    p->taa_params[3] = 0.0f;
    p->custom_name[0]         = '\0';
    p->custom_loaded[0]       = '\0';
    p->custom_asset_root[0]   = '\0';
    p->custom_needs_depth     = false;
    p->custom_param_count     = 0;
    reset_output_state(p);
    p->view_base = JCE_VIEW_POST_BASE;

    /* Stage-1a.5: tonemap-op / 3D-LUT / soft bloom init. */
    p->tonemap_op    = 0;
    p->grade = jce_postfx_grade_empty();
    p->bloom_knee    = 0.0f;
    p->bloom_quality = 0;
    p->prog_bloom_down.idx = UINT16_MAX;
    p->prog_bloom_up.idx   = UINT16_MAX;

    /* Auto exposure.  memset already gave every field its OFF value; these
     * are the ones where zero is a LIVE handle rather than an absent one, and
     * ae_support, where 0 would mean "already asked, the answer was no". */
    p->ae_small_tex.idx = UINT16_MAX;
    p->ae_small_fb.idx  = UINT16_MAX;
    for (int i = 0; i < AE_RING; i++)
        p->ae_staging[i].idx = UINT16_MAX;
    p->ae_desc    = jce_auto_exposure_desc_default();
    p->ae_support = -1;
    /* memset gave mb_enabled false; these two are the values a caller that
     * enables it without stating them would want, and 0 is wrong for both. */
    p->mb_intensity = 1.0f;
    p->mb_max_uv    = 0.05f;
    for (int i = 0; i < POSTFX_BLOOM_MAX_MIPS; i++) {
        p->bloom_mip_tex[i].idx = UINT16_MAX;
        p->bloom_mip_fb[i].idx  = UINT16_MAX;
    }
    p->bloom_mip_count = 0;
    p->bloom_mips_valid = false;

    /* Create full-screen quad geometry. */
    bgfx_vertex_layout_begin(&p->quad_layout, bgfx_get_renderer_type());
    bgfx_vertex_layout_add(&p->quad_layout, BGFX_ATTRIB_POSITION, 3,
                           BGFX_ATTRIB_TYPE_FLOAT, false, false);
    bgfx_vertex_layout_add(&p->quad_layout, BGFX_ATTRIB_TEXCOORD0, 2,
                           BGFX_ATTRIB_TYPE_FLOAT, false, false);
    bgfx_vertex_layout_end(&p->quad_layout);

    const bgfx_memory_t *vb_mem = bgfx_copy(s_quad_verts, sizeof(s_quad_verts));
    p->quad_vb = bgfx_create_vertex_buffer(vb_mem, &p->quad_layout, BGFX_BUFFER_NONE);

    const bgfx_memory_t *ib_mem = bgfx_copy(s_quad_indices, sizeof(s_quad_indices));
    p->quad_ib = bgfx_create_index_buffer(ib_mem, BGFX_BUFFER_NONE);

    /* Create uniforms. */
    p->u_texColor       = bgfx_create_uniform("s_texColor",       BGFX_UNIFORM_TYPE_SAMPLER, 1);
    p->u_rcasParams     = bgfx_create_uniform("u_rcasParams",     BGFX_UNIFORM_TYPE_VEC4, 1);
    p->u_tsrTexel       = bgfx_create_uniform("u_tsrTexel",       BGFX_UNIFORM_TYPE_VEC4, 1);
    p->u_tsrJitter      = bgfx_create_uniform("u_tsrJitter",      BGFX_UNIFORM_TYPE_VEC4, 1);
    p->u_texBloom       = bgfx_create_uniform("s_texBloom",       BGFX_UNIFORM_TYPE_SAMPLER, 1);
    p->u_tonemapParams  = bgfx_create_uniform("u_tonemapParams",  BGFX_UNIFORM_TYPE_VEC4, 1);
    p->u_bloomParams    = bgfx_create_uniform("u_bloomParams",    BGFX_UNIFORM_TYPE_VEC4, 1);
    p->u_blurDir        = bgfx_create_uniform("u_blurDir",        BGFX_UNIFORM_TYPE_VEC4, 1);
    p->u_fxaaParams     = bgfx_create_uniform("u_fxaaParams",     BGFX_UNIFORM_TYPE_VEC4, 1);
    p->u_texelSize      = bgfx_create_uniform("u_texelSize",      BGFX_UNIFORM_TYPE_VEC4, 1);
    p->u_vignetteParams = bgfx_create_uniform("u_vignetteParams", BGFX_UNIFORM_TYPE_VEC4, 1);
    p->u_chromaticParams= bgfx_create_uniform("u_chromaticParams",BGFX_UNIFORM_TYPE_VEC4, 1);
    p->u_compositeFlags = bgfx_create_uniform("u_compositeFlags", BGFX_UNIFORM_TYPE_VEC4, 1);
    p->u_compositeFlags2= bgfx_create_uniform("u_compositeFlags2",BGFX_UNIFORM_TYPE_VEC4, 1);
    p->u_motionBlurParams=bgfx_create_uniform("u_motionBlurParams",BGFX_UNIFORM_TYPE_VEC4, 1);
    p->u_texDepthComposite=bgfx_create_uniform("s_texDepth",       BGFX_UNIFORM_TYPE_SAMPLER, 1);
    p->u_dofParams      = bgfx_create_uniform("u_dofParams",       BGFX_UNIFORM_TYPE_VEC4, 1);
    p->u_texDepth       = bgfx_create_uniform("s_texDepth",       BGFX_UNIFORM_TYPE_SAMPLER, 1);
    p->u_postfxTime     = bgfx_create_uniform("u_postfxTime",     BGFX_UNIFORM_TYPE_VEC4, 1);
    p->u_postfxParams   = bgfx_create_uniform("u_postfxParams",   BGFX_UNIFORM_TYPE_VEC4,
                                              JCE_POSTFX_CUSTOM_PARAMS);

    /* TAA uniforms/samplers (created unconditionally — cheap; the passes
     * that consume them only run when TAA is enabled). The sampler names
     * match fs_taa.sc (s_texColor/s_texHistory/s_texMotion) and
     * fs_motion_vec.sc (s_texDepth + u_jceInvViewProj/u_jcePrevViewProj). */
    p->u_taaParams       = bgfx_create_uniform("u_taaParams",        BGFX_UNIFORM_TYPE_VEC4, 1);
    p->u_taaInvViewProj  = bgfx_create_uniform("u_jceInvViewProj",   BGFX_UNIFORM_TYPE_MAT4, 1);
    p->u_taaPrevViewProj = bgfx_create_uniform("u_jcePrevViewProj",  BGFX_UNIFORM_TYPE_MAT4, 1);
    p->u_texHistory      = bgfx_create_uniform("s_texHistory",       BGFX_UNIFORM_TYPE_SAMPLER, 1);
    p->u_texMotion       = bgfx_create_uniform("s_texMotion",        BGFX_UNIFORM_TYPE_SAMPLER, 1);

    const JceRendererApiInfo api = jce_renderer_get_api_info();
    const bgfx_renderer_type_t backend = bgfx_get_renderer_type();
    const bool compatibility = jce_renderer_shader_profile_compatibility(&api, backend);
    p->limited_composite_sampling = compatibility && backend == BGFX_RENDERER_TYPE_OPENGL;
    const bgfx_caps_t *grade_caps = bgfx_get_caps();
    jce_postfx_grade_acquire(&p->grade, compatibility,
        grade_caps && (grade_caps->supported & BGFX_CAPS_TEXTURE_3D) != 0);

    /* Say that 1x1 is a placeholder.  Both render paths call
     * jce_postfx_resize() before the first frame, but the bare "created
     * (1x1)" reads like a pipeline stuck at one pixel. */
    LOG_SUCCESS(LOG_TAG, "post-fx pipeline created (%ux%u%s)", width, height,
                (width <= 1 && height <= 1) ? " placeholder, resized on the "
                                              "first frame" : "");
    return p;
}

void jce_postfx_destroy(JcePostFXPipeline *pipeline)
{
    if (!pipeline) return;

    destroy_fbos(pipeline);
    destroy_taa_fbos(pipeline);
    destroy_bloom_mips(pipeline);
    ae_destroy_targets(pipeline);

    if (pipeline->quad_vb.idx != UINT16_MAX)
        bgfx_destroy_vertex_buffer(pipeline->quad_vb);
    if (pipeline->quad_ib.idx != UINT16_MAX)
        bgfx_destroy_index_buffer(pipeline->quad_ib);

    /* Destroy uniforms. */
    bgfx_destroy_uniform(pipeline->u_texColor);
    bgfx_destroy_uniform(pipeline->u_rcasParams);
    bgfx_destroy_uniform(pipeline->u_tsrTexel);
    bgfx_destroy_uniform(pipeline->u_tsrJitter);
    bgfx_destroy_uniform(pipeline->u_texBloom);
    bgfx_destroy_uniform(pipeline->u_tonemapParams);
    bgfx_destroy_uniform(pipeline->u_bloomParams);
    bgfx_destroy_uniform(pipeline->u_blurDir);
    bgfx_destroy_uniform(pipeline->u_fxaaParams);
    bgfx_destroy_uniform(pipeline->u_texelSize);
    bgfx_destroy_uniform(pipeline->u_vignetteParams);
    bgfx_destroy_uniform(pipeline->u_chromaticParams);
    bgfx_destroy_uniform(pipeline->u_compositeFlags);
    bgfx_destroy_uniform(pipeline->u_compositeFlags2);
    bgfx_destroy_uniform(pipeline->u_motionBlurParams);
    bgfx_destroy_uniform(pipeline->u_texDepthComposite);
    bgfx_destroy_uniform(pipeline->u_dofParams);
    bgfx_destroy_uniform(pipeline->u_texDepth);
    bgfx_destroy_uniform(pipeline->u_postfxTime);
    bgfx_destroy_uniform(pipeline->u_postfxParams);
    bgfx_destroy_uniform(pipeline->u_taaParams);
    bgfx_destroy_uniform(pipeline->u_taaInvViewProj);
    bgfx_destroy_uniform(pipeline->u_taaPrevViewProj);
    bgfx_destroy_uniform(pipeline->u_texHistory);
    bgfx_destroy_uniform(pipeline->u_texMotion);
    jce_postfx_grade_release(&pipeline->grade);

    release_stock_programs(pipeline);
    release_postfx_program(&pipeline->prog_custom);
    for (int i = 0; i < 2; ++i) {
        if (pipeline->tsr_hist_fb[i].idx  != UINT16_MAX) bgfx_destroy_frame_buffer(pipeline->tsr_hist_fb[i]);
        if (pipeline->tsr_hist_tex[i].idx != UINT16_MAX) bgfx_destroy_texture(pipeline->tsr_hist_tex[i]);
    }
    if (pipeline->tsr_motion_fb.idx  != UINT16_MAX) bgfx_destroy_frame_buffer(pipeline->tsr_motion_fb);
    if (pipeline->tsr_motion_tex.idx != UINT16_MAX) bgfx_destroy_texture(pipeline->tsr_motion_tex);

    jce_allocator_t a = pipeline->alloc;
    a.free(pipeline, a.ctx);
}

/* ── Resize ────────────────────────────────────────────────────────── */

void jce_postfx_resize(JcePostFXPipeline *pipeline,
                       uint32_t width, uint32_t height)
{
    if (!pipeline) return;
    if (pipeline->width == width && pipeline->height == height) return;

    pipeline->width  = width;
    pipeline->height = height;

    /* Recreate FBOs at new resolution. */
    destroy_fbos(pipeline);
    /* TAA history/motion are also size-locked — free them so the next enabled
     * apply lazily reallocates at the new size; history_valid resets so the
     * first post-resize resolve treats the (empty) history as invalid. */
    destroy_taa_fbos(pipeline);
    /* Bloom mip pyramid is size-locked — free so it reallocates at the new size. */
    destroy_bloom_mips(pipeline);
    reset_output_state(pipeline);

    LOG_DEBUG(LOG_TAG, "post-fx resized to %ux%u", width, height);
}

/* ── Effect chain ──────────────────────────────────────────────────── */

void jce_postfx_enable(JcePostFXPipeline *pipeline, JcePostFXType type,
                       bool enabled)
{
    if (!pipeline || type >= JCE_POSTFX_COUNT) return;
    pipeline->enabled[type] = enabled;
}

bool jce_postfx_is_enabled(const JcePostFXPipeline *pipeline, JcePostFXType type)
{
    if (!pipeline || type >= JCE_POSTFX_COUNT) return false;
    return pipeline->enabled[type];
}

void jce_postfx_set_params(JcePostFXPipeline *pipeline,
                           const JcePostFXParams *params)
{
    if (!pipeline || !params) return;
    pipeline->params = *params;
}

void jce_postfx_get_params(const JcePostFXPipeline *pipeline,
                           JcePostFXParams *out)
{
    if (!pipeline || !out) return;
    *out = pipeline->params;
}

/* ── Stage-1a.5: tonemap-op / 3D-LUT / soft-knee bloom setters/getters ── */

void jce_postfx_set_motion_blur(JcePostFXPipeline *p, bool enabled,
                                float intensity)
{
    if (!p) return;
    p->mb_enabled   = enabled;
    /* Clamped rather than trusted: this reaches a shader loop, and a negative
     * intensity would smear FORWARD along the motion, which looks like the
     * image is being dragged by something that has not happened yet. */
    p->mb_intensity = (intensity > 0.0f) ? intensity : 0.0f;
    if (p->mb_intensity > 4.0f) p->mb_intensity = 4.0f;
    if (!enabled || p->limited_composite_sampling) p->mb_active = false;
}

/* One view-space distance -> the depth value the buffer would hold for it. */
static float pfx_project_depth(const jce_mat4 *proj, float dist)
{
    /* View space looks down -Z, so a distance in front of the camera is -z. */
    jce_vec4 v = { 0.0f, 0.0f, -dist, 1.0f };
    jce_vec4 c = jce_m4_mul_v4(proj, v);
    if (c.w == 0.0f) return 0.0f;
    float d = c.z / c.w;
    /* GL's clip range is [-1,1] and the depth buffer stores [0,1]; D3D, Vulkan
     * and Metal clip to [0,1] already.  bgfx reports which at runtime, so this
     * is asked rather than assumed -- the shader then needs no branch at all. */
    if (bgfx_get_caps()->homogeneousDepth) d = d * 0.5f + 0.5f;
    return d;
}

void jce_postfx_set_depth_of_field(JcePostFXPipeline *p, bool enabled,
                                   float focus_distance, float focus_range,
                                   float max_coc, const float *proj16)
{
    if (!p) return;
    p->dof_enabled = enabled;
    /* 0 = the engine default, not "no blur": a scene authored before this
     * field existed loads 0, and a depth-of-field switched on with a radius of
     * zero would be on and invisible -- the exact shape of every unwired
     * feature this engine has had. */
    p->dof_max_coc = (max_coc > 0.0f) ? max_coc : 0.012f;
    if (p->dof_max_coc > 0.25f) p->dof_max_coc = 0.25f;
    p->dof_valid = false;
    if (!enabled || p->limited_composite_sampling) {
        p->dof_active = false;
        return;
    }
    if (!proj16) return;

    if (!(focus_distance > 0.0f)) focus_distance = 1.0f;
    if (!(focus_range > 0.0f))    focus_range    = 0.001f;

    jce_mat4 proj;
    memcpy(proj.raw, proj16, sizeof proj.raw);

    /* The band, and where the blur reaches full: twice the range out on each
     * side.  The near edge is clamped off zero because a focus distance
     * inside the near plane projects to nonsense, and a distance of zero is
     * what an unset scene field holds. */
    const float near_edge = (focus_distance - focus_range > 0.01f)
                          ? focus_distance - focus_range : 0.01f;
    const float near_full = (focus_distance - focus_range * 2.0f > 0.01f)
                          ? focus_distance - focus_range * 2.0f : 0.005f;
    float d[4] = {
        pfx_project_depth(&proj, near_edge),
        pfx_project_depth(&proj, focus_distance + focus_range),
        pfx_project_depth(&proj, near_full),
        pfx_project_depth(&proj, focus_distance + focus_range * 2.0f),
    };

    /* SORT into the shader's contract: [0],[1] the band, [2],[3] outside it.
     * Which projected value is numerically smaller depends on the depth
     * convention -- reverse-Z swaps them -- and sorting here is what lets the
     * shader ask only "is this outside the band", with no per-backend branch
     * to get mirrored. */
    if (d[0] > d[1]) { float t = d[0]; d[0] = d[1]; d[1] = t; }
    if (d[2] > d[3]) { float t = d[2]; d[2] = d[3]; d[3] = t; }
    if (d[2] > d[0]) d[2] = d[0];
    if (d[3] < d[1]) d[3] = d[1];
    memcpy(p->dof_depths, d, sizeof d);
    p->dof_valid = true;
}

bool jce_postfx_get_depth_of_field(const JcePostFXPipeline *p)
{
    return p && p->dof_enabled;
}

bool jce_postfx_get_depth_of_field_active(const JcePostFXPipeline *p)
{
    return p && p->dof_active;
}

bool jce_postfx_get_motion_blur(const JcePostFXPipeline *p)
{
    return p && p->mb_enabled;
}

bool jce_postfx_get_motion_blur_active(const JcePostFXPipeline *p)
{
    return p && p->mb_active;
}

void jce_postfx_set_auto_exposure(JcePostFXPipeline *p, bool enabled,
                                  const JceAutoExposureDesc *desc)
{
    if (!p) return;
    p->ae_desc = desc ? *desc : jce_auto_exposure_desc_default();
    if (p->ae_enabled == enabled) return;
    p->ae_enabled = enabled;
    if (!enabled) {
        /* Release the metering targets AND forget the adapted state.  Not
         * only tidiness: leaving ae_have_ev set means a later re-enable opens
         * on a stale exposure measured in a different scene, which looks like
         * a one-second flash the moment the feature is switched back on. */
        ae_destroy_targets(p);
        p->ae_have_ev  = false;
        p->ae_ev       = 0.0f;
        p->ae_measured = 0.0f;
        p->ae_last_ns  = 0u;
    }
}

bool jce_postfx_get_auto_exposure(const JcePostFXPipeline *p)
{
    return p && p->ae_enabled;
}

void jce_postfx_get_auto_exposure_desc(const JcePostFXPipeline *p,
                                       JceAutoExposureDesc *out)
{
    if (!p || !out) return;
    *out = p->ae_desc;
}

float jce_postfx_get_effective_exposure(const JcePostFXPipeline *p)
{
    return p ? ae_effective_exposure(p) : 1.0f;
}

float jce_postfx_get_measured_luminance(const JcePostFXPipeline *p)
{
    return p ? p->ae_measured : 0.0f;
}

float jce_postfx_get_exposure_ev(const JcePostFXPipeline *p)
{
    return (p && p->ae_have_ev) ? p->ae_ev : 0.0f;
}

void jce_postfx_set_tonemap_op(JcePostFXPipeline *p, int op) {
    if (!p) return; if (op < 0) op = 0; if (op > 2) op = 0; p->tonemap_op = op;
}
int jce_postfx_get_tonemap_op(const JcePostFXPipeline *p) { return p ? p->tonemap_op : 0; }

void jce_postfx_set_lut(JcePostFXPipeline *p, JceTexture lut, int n, float s) {
    if (!p) return;
    const bgfx_texture_handle_t borrowed = {lut.idx};
    jce_postfx_grade_set(&p->grade, borrowed, n, s);
}
void jce_postfx_get_lut(const JcePostFXPipeline *p, JceTexture *ol, int *on, float *os) {
    if (ol) ol->idx = p ? p->grade.borrowed.idx : UINT16_MAX;
    if (on) *on = p ? p->grade.size : 0;
    if (os) *os = p ? p->grade.strength : 0.0f;
}
void  jce_postfx_set_bloom_knee(JcePostFXPipeline *p, float k) {
    if (!p) return; if (k < 0.0f) k = 0.0f; if (k > 1.0f) k = 1.0f; p->bloom_knee = k;
}
float jce_postfx_get_bloom_knee(const JcePostFXPipeline *p) { return p ? p->bloom_knee : 0.0f; }
void jce_postfx_set_bloom_quality(JcePostFXPipeline *p, int m) {
    if (!p) return; if (m < 0) m = 0; if (m > POSTFX_BLOOM_MAX_MIPS) m = POSTFX_BLOOM_MAX_MIPS;
    p->bloom_quality = m;
}
int jce_postfx_get_bloom_quality(const JcePostFXPipeline *p) { return p ? p->bloom_quality : 0; }

/* ── TAA configuration ─────────────────────────────────────────────── */

bool jce_postfx_taa_supported(void)
{
    return postfx_color_format() == BGFX_TEXTURE_FORMAT_RGBA16F;
}

void jce_postfx_set_taa(JcePostFXPipeline *pipeline, bool enabled,
                        float feedback, float luma_clamp, float motion_clamp)
{
    if (!pipeline) return;
    /* TAA needs the RGBA16F targets: the motion buffer stores SIGNED NDC
     * deltas, which the RGBA8 fallback (see postfx_color_format) would clamp
     * to [0,1] and smear the resolve.  On such backends TAA stays off. */
    if (enabled && !jce_postfx_taa_supported()) {
        LOG_WARN(LOG_TAG, "TAA requires RGBA16F target support and hdr_color "
                          "enabled; keeping TAA off");
        enabled = false;
    }
    pipeline->taa_enabled    = enabled;
    pipeline->taa_params[0]  = feedback;
    pipeline->taa_params[1]  = luma_clamp;
    pipeline->taa_params[2]  = motion_clamp;
    pipeline->taa_params[3]  = 0.0f;
}

void jce_postfx_set_taa_matrices(JcePostFXPipeline *pipeline,
                                 const jce_mat4 *scene_inv_view_proj,
                                 const jce_mat4 *prev_view_proj)
{
    if (!pipeline) return;
    if (!scene_inv_view_proj || !prev_view_proj) {
        pipeline->taa_have_matrices = false;
        return;
    }
    memcpy(pipeline->taa_inv_view_proj,  JCE_M4_PTR(*scene_inv_view_proj),
           sizeof(pipeline->taa_inv_view_proj));
    memcpy(pipeline->taa_prev_view_proj, JCE_M4_PTR(*prev_view_proj),
           sizeof(pipeline->taa_prev_view_proj));
    pipeline->taa_have_matrices = true;
}

void jce_postfx_set_taa_motion_tex(JcePostFXPipeline *pipeline,
                                   JceTextureHandle tex)
{
    if (!pipeline) return;
    pipeline->taa_ext_motion_tex.idx = tex.idx;
}

/* ── Custom (client) pass ──────────────────────────────────────────── */

void jce_postfx_set_custom_asset_root(JcePostFXPipeline *pipeline, const char *root)
{
    if (!pipeline) return;
    const char *next = root ? root : "";
    const size_t bytes = strlen(next);
    if (bytes >= sizeof(pipeline->custom_asset_root)) {
        LOG_WARN(LOG_TAG, "custom shader asset root too long; preserving current root");
        return;
    }
    if (strcmp(pipeline->custom_asset_root, next) == 0) return;
    memcpy(pipeline->custom_asset_root, next, bytes + 1);
    /* Project changes must not keep the previous project's GPU program. */
    release_postfx_program(&pipeline->prog_custom);
    pipeline->custom_loaded[0] = '\0';
}

void jce_postfx_set_custom_shader(JcePostFXPipeline *pipeline,
                                  const char *fs_name, bool needs_depth)
{
    if (!pipeline) return;
    pipeline->custom_needs_depth = needs_depth;
    size_t i = 0;
    if (fs_name) {
        for (; fs_name[i] && i + 1 < sizeof(pipeline->custom_name); i++)
            pipeline->custom_name[i] = fs_name[i];
    }
    pipeline->custom_name[i] = '\0';
}

void jce_postfx_set_custom_params(JcePostFXPipeline *pipeline,
                                  const float *vec4s, int count)
{
    if (!pipeline) return;
    if (count < 0) count = 0;
    if (count > JCE_POSTFX_CUSTOM_PARAMS) count = JCE_POSTFX_CUSTOM_PARAMS;
    pipeline->custom_param_count = count;
    if (vec4s && count > 0)
        memcpy(pipeline->custom_params, vec4s,
               (size_t)count * 4u * sizeof(float));
}

void jce_postfx_get_custom_shader(const JcePostFXPipeline *pipeline,
                                  char *out_name, int out_size,
                                  bool *out_needs_depth)
{
    if (out_needs_depth)
        *out_needs_depth = pipeline ? pipeline->custom_needs_depth : false;
    if (out_name && out_size > 0) {
        int i = 0;
        if (pipeline) {
            for (; pipeline->custom_name[i] && i + 1 < out_size; i++)
                out_name[i] = pipeline->custom_name[i];
        }
        out_name[i] = '\0';
    }
}

int jce_postfx_get_custom_params(const JcePostFXPipeline *pipeline,
                                 float *out_vec4s, int max_count)
{
    if (!pipeline) return 0;
    int count = pipeline->custom_param_count;
    if (max_count < count) count = max_count;
    if (out_vec4s && count > 0)
        memcpy(out_vec4s, pipeline->custom_params,
               (size_t)count * 4u * sizeof(float));
    return count;
}

/* ── Load shaders ──────────────────────────────────────────────────── */

/* Helper: load a postfx program (vs_postfx + fs_<effect>) and log on failure. */
static bgfx_program_handle_t load_postfx_prog(const JcePakArchive *pak,
                                              const char *fs_name)
{
    bgfx_program_handle_t invalid;
    invalid.idx = UINT16_MAX;
    JceShaderHandle h = { jce_shader_program_prepare(pak, "postfx", fs_name) };
    if (h.idx == UINT16_MAX) {
        LOG_WARN(LOG_TAG, "post-fx shader '%s' not found in PAK", fs_name);
        return invalid;
    }
    bgfx_program_handle_t prog;
    prog.idx = h.idx;
    return prog;
}

bool jce_postfx_load_shaders(JcePostFXPipeline *pipeline,
                             const JcePakArchive *pak)
{
    if (!pipeline) return false;
    if (!pak) {
        LOG_ERROR(LOG_TAG, "cannot load post-fx shaders: NULL PAK");
        return false;
    }

    /* Reload releases linked programs and unused owned source bytes alike. */
    release_stock_programs(pipeline);

    /* Retain the PAK so the custom pass can lazily resolve a client-named
     * shader at apply() time. The shader PAK lives for the app's lifetime. */
    pipeline->shader_pak = pak;

    pipeline->prog_bloom_extract = load_postfx_prog(pak, "bloom_extract");
    pipeline->prog_bloom_blur    = load_postfx_prog(pak, "bloom_blur");
    pipeline->prog_bloom_combine = load_postfx_prog(pak, "bloom_combine");
    pipeline->prog_fxaa          = load_postfx_prog(pak, "fxaa");
    pipeline->prog_vignette      = load_postfx_prog(pak, "vignette");
    pipeline->prog_chromatic     = load_postfx_prog(pak, "chromatic");
    pipeline->prog_grayscale     = load_postfx_prog(pak, "grayscale");
    pipeline->prog_composite     = load_postfx_prog(pak, "composite");
    pipeline->prog_present       = load_postfx_prog(pak, "present");
    /* RCAS sharpen resolve (optional: absence -> plain bilinear present). */
    pipeline->prog_rcas          = load_postfx_prog(pak, "rcas");
    /* TSR temporal upscale (optional: absence -> RCAS/bilinear present). */
    pipeline->prog_tsr           = load_postfx_prog(pak, "tsr");
    /* TAA pair (optional; absence just means r.taa is a no-op on this build). */
    pipeline->prog_motion_vec    = load_postfx_prog(pak, "motion_vec");
    pipeline->prog_taa           = load_postfx_prog(pak, "taa");

    /* Stage-1a.5 bloom pyramid (optional: absence -> single-mip legacy path). */
    pipeline->prog_bloom_down = load_postfx_prog(pak, "bloom_down");
    pipeline->prog_bloom_up   = load_postfx_prog(pak, "bloom_up");

    /* Count how many loaded successfully. */
    int loaded = 0;
    if (pipeline->prog_bloom_extract.idx != UINT16_MAX) loaded++;
    if (pipeline->prog_bloom_blur.idx    != UINT16_MAX) loaded++;
    if (pipeline->prog_bloom_combine.idx != UINT16_MAX) loaded++;
    if (pipeline->prog_fxaa.idx          != UINT16_MAX) loaded++;
    if (pipeline->prog_vignette.idx      != UINT16_MAX) loaded++;
    if (pipeline->prog_chromatic.idx     != UINT16_MAX) loaded++;
    if (pipeline->prog_grayscale.idx     != UINT16_MAX) loaded++;
    if (pipeline->prog_composite.idx     != UINT16_MAX) loaded++;

    pipeline->shaders_loaded = (loaded > 0);
    LOG_INFO(LOG_TAG, "post-fx shader programs registered: %d/8", loaded);
    return pipeline->shaders_loaded;
}

/* ── View base ─────────────────────────────────────────────────────── */

void jce_postfx_set_view_base(JcePostFXPipeline *pipeline, uint16_t base)
{
    if (pipeline && pipeline->view_base != base) {
        pipeline->view_base = base;
        pipeline->taa_log_reported = false;
    }
}

/* ── Apply ─────────────────────────────────────────────────────────── */

/* History is eligible for one following apply only. Skips and failed copies
 * leave it invalid rather than reprojecting an older, unrelated frame. */
static bool postfx_take_taa_history(JcePostFXPipeline *pipeline)
{
    const bool available = pipeline->history_valid && pipeline->taa_fbos_valid;
    pipeline->history_valid = false;
    return available;
}

typedef struct PostFXFrameInputs {
    bool have_matrices;
    bgfx_texture_handle_t ext_motion;
} PostFXFrameInputs;

static PostFXFrameInputs postfx_take_frame_inputs(JcePostFXPipeline *pipeline)
{
    const PostFXFrameInputs inputs = {
        pipeline->taa_have_matrices, pipeline->taa_ext_motion_tex
    };
    pipeline->taa_have_matrices = false;
    pipeline->taa_ext_motion_tex.idx = UINT16_MAX;
    return inputs;
}

static void postfx_bind_taa_params(JcePostFXPipeline *pipeline,
                                    bool history_available, bool motion_available)
{
    float params[4];
    memcpy(params, pipeline->taa_params, sizeof params);
    if (!history_available || !motion_available) params[0] = 0.0f;
    bgfx_set_uniform(pipeline->u_taaParams, params, 1);
}

/* Report CPU resolve submissions on change for each pipeline independently.
 * A request alone does not prove submission; submission does not prove GPU
 * completion or presentation. view_base identifies concurrent host viewports.
 * JCE_LOG_TAA=1 retains the opt-in WARN marker in DIST consumers, where INFO
 * logging is compiled out. */
static void postfx_log_taa_state(JcePostFXPipeline *pipeline, bool submitted)
{
    static int loud = -1;
    if (loud < 0) {
        const char *v = getenv("JCE_LOG_TAA");
        loud = (v && v[0] && v[0] != '0') ? 1 : 0;
    }
    if (pipeline->taa_log_reported && pipeline->taa_log_submitted == submitted)
        return;
    pipeline->taa_log_reported = true;
    pipeline->taa_log_submitted = submitted;
    if (loud)
        LOG_WARN(LOG_TAG, "taa resolve: %s view_base=%u",
                 submitted ? "on" : "off", (unsigned)pipeline->view_base);
    else
        LOG_INFO(LOG_TAG, "taa resolve: %s view_base=%u",
                 submitted ? "on" : "off", (unsigned)pipeline->view_base);
}

static bool postfx_composite_multisampling(JcePostFXPipeline *p)
{
    if (!p->limited_composite_sampling)
        return true;
    if (!p->composite_limit_reported && (p->mb_enabled || p->dof_enabled)) {
        LOG_WARN(LOG_TAG, "GL 2.1 stock Composite cannot run motion blur or depth of field. "
                          "Authored settings are retained.");
        p->composite_limit_reported = true;
    }
    return false;
}

void jce_postfx_apply(JcePostFXPipeline *pipeline,
                      JceTextureHandle scene_color,
                      JceTextureHandle scene_depth)
{
    if (!pipeline) return;
    const bool history_available = postfx_take_taa_history(pipeline);
    const PostFXFrameInputs inputs = postfx_take_frame_inputs(pipeline);

    /* Declare the chain's view range. It re-bases (jce_postfx_set_view_base)
     * and spans view_base..+20 -- exactly the span another subsystem assumed
     * was free and took: the dual-shadow atlas owned TAA_Resolve,
     * TAA_HistoryCopy and Composite, and the frame stopped reaching the
     * backbuffer with nothing in any log saying so. */
    jce_view_bands_claim("postfx", pipeline->view_base, 21u);

    reset_output_state(pipeline);

    if (!jce_gfx_texture_valid(scene_color)) {
        postfx_log_taa_state(pipeline, false);
        LOG_WARN(LOG_TAG, "post-fx skipped: invalid scene color texture");
        return;
    }

    /* TAA runs iff requested AND the resolve program is loaded.  Motion comes
       from EITHER the renderer's external velocity buffer (per-object motion;
       needs no depth or camera matrices here) OR the internal camera-only
       reprojection pass (which needs prog_motion_vec + matrices + depth).  With
       neither motion source available we silently skip TAA (the rest of the
       chain is unaffected). */
    const bool multisampling = postfx_composite_multisampling(pipeline);
    const bool mb_requested = multisampling && pipeline->mb_enabled;
    const bool have_ext_motion = (inputs.ext_motion.idx != UINT16_MAX);
    const bool have_cam_motion =
        (pipeline->taa_enabled || mb_requested) &&
        inputs.have_matrices && jce_gfx_texture_valid(scene_depth) &&
        postfx_program_ready(pipeline->prog_motion_vec);
    const bool taa_run =
        pipeline->taa_enabled &&
        (have_ext_motion || have_cam_motion) &&
        postfx_program_ready(pipeline->prog_taa);

    if (!taa_run) postfx_log_taa_state(pipeline, false);

    /* MOTION BLUR shares TAA's motion source and nothing else -- no history,
     * no target, no view.  It is decided here, beside TAA, because the two
     * answers come from the same two facts and splitting them is how they
     * drift apart.  mb_active is published so a caller can tell "enabled" from
     * "actually doing something": with no velocity buffer and no camera
     * matrices there is nothing to blur ALONG, and quietly rendering an
     * unblurred frame while the toggle says ON is the exact defect this
     * feature exists to close. */
    const bool mb_run = mb_requested &&
                        pipeline->mb_intensity > 0.0f &&
                        (have_ext_motion || have_cam_motion);
    bgfx_texture_handle_t mb_motion_tex = { UINT16_MAX };

    /* Count active effects. */
    int active = 0;
    for (int i = 0; i < JCE_POSTFX_COUNT; i++) {
        if (pipeline->enabled[i]) active++;
    }
    /* TAA alone (no other effect) still needs the chain to run so its resolve
       becomes the pipeline output. */
    if (active == 0 && !taa_run && !mb_run) {
        /* An empty chain still has a valid output: its borrowed input. Callers
         * must not redraw the scene to recover an absent output, which blends
         * transparent objects twice when the first view is rebound. */
        pipeline->output_tex.idx = scene_color.idx;
        return;
    }
    if (!pipeline->shaders_loaded) {
        postfx_log_taa_state(pipeline, false);
        return;
    }

    /* Ensure FBOs are created.  Composite ping-pong pair (0/1) always; the
       bloom buffers (2/3) only when bloom is enabled this frame — standard
       "allocate only what the enabled chain needs" (saves ~33MB at 1080p on
       the bloom-off LOW/MEDIUM-tier path). */
    if (!pipeline->fbos_valid)
        create_fbos(pipeline);
    if (!pipeline->fbos_valid) {
        postfx_log_taa_state(pipeline, false);
        return;
    }
    if (pipeline->enabled[JCE_POSTFX_BLOOM])
        ensure_bloom_fbos(pipeline);
    /* TAA history/motion are lazily allocated ONLY when TAA actually runs —
       a TAA-off frame never touches them, keeping the chain byte-identical. */
    if (taa_run) {
        create_taa_fbos(pipeline);
        if (!pipeline->taa_fbos_valid) {
            postfx_log_taa_state(pipeline, false);
            return;
        }
    }

    JCE_PROFILE_ZONE_N("PostFX::Apply");

    /* Texel size uniform (shared by several effects). */
    float texel_size[4] = {
        1.0f / (float)pipeline->width,
        1.0f / (float)pipeline->height,
        (float)pipeline->width,
        (float)pipeline->height
    };
    bgfx_set_uniform(pipeline->u_texelSize, texel_size, 1);

    /* AUTO EXPOSURE metering, on view_base+19.
     *
     * The chain's worst case ends at +18 and the present sits at +20, so +19
     * is free INSIDE the 21-view band this function already claims: no view
     * reservation moves, which matters because the last pass that assumed a
     * neighbouring span was free silently stopped producing pixels.
     *
     * It meters `scene_color` -- the chain INPUT, before tonemap.  After the
     * tonemap a bright scene and a dim one compress into nearly the same
     * numbers and the measurement stops being about the scene at all. */
    {
        bgfx_texture_handle_t meter_src = { scene_color.idx };
        /* Draw on +19, blit on +20.  Both are inside the 21-view band this
         * function already claims, so no view reservation moves -- and +20 is
         * the present view, whose own draw happens after its blit queue and
         * never touches the metering target. */
        ae_update(pipeline,
                  (uint16_t)(pipeline->view_base + 19),
                  (uint16_t)(pipeline->view_base + 20), meter_src);
    }

    /* MOTION SOURCE WITHOUT TAA.
     *
     * When TAA runs it has already produced (or been handed) a motion field
     * above and motion blur takes that one -- running the pass twice would be
     * the same picture at twice the cost.  When TAA is OFF, view_base+0 is
     * free (it is TAA's motion slot) and the camera-only reprojection runs
     * there, so motion blur does NOT require TAA to be on.  That
     * independence is the point: they are two consumers of one measurement,
     * not one feature. */
    if (mb_run && mb_motion_tex.idx == UINT16_MAX) {
        /* THE CAMERA-ONLY REPROJECTION, AND NOT THE PER-OBJECT VELOCITY
         * BUFFER, and that is a measurement rather than a preference.
         *
         * The renderer's velocity G-buffer is the better source in principle:
         * it moves with animated and skinned geometry, which this pass cannot.
         * But measured on 2026-09-06 with the camera spinning 1.5 deg/frame,
         * what it contains is |delta| ~ 6e-5 NDC -- 0.08 of a pixel -- i.e.
         * its "previous" view-proj is this frame's, so it expresses no camera
         * motion at all.  Blurring along it produced a frame at the capture
         * noise floor: 0.898%% of pixels, >16 at 0.01%%, against a floor of
         * 0.403%% / 0.00%%.  The same scene through this pass moves 78.7%% of
         * pixels with >16 at 10.05%%.
         *
         * Preferring a source that measures zero would have shipped the
         * feature as "on and doing nothing" -- the exact defect it was written
         * to close.  The velocity buffer's own gap is real and is TAA's
         * problem too (a reprojection that thinks nothing moved over-trusts
         * history exactly when the camera turns); it is recorded, not fixed
         * here, because fixing it needs its own before/after. */
        if (have_cam_motion && ensure_taa_motion_fbo(pipeline)) {
            const uint16_t v_mb = (uint16_t)(pipeline->view_base + 0);
            bgfx_set_uniform(pipeline->u_taaInvViewProj,  pipeline->taa_inv_view_proj,  1);
            bgfx_set_uniform(pipeline->u_taaPrevViewProj, pipeline->taa_prev_view_proj, 1);
            bgfx_texture_handle_t depth_tex = { scene_depth.idx };
            bgfx_set_view_rect(v_mb, 0, 0, (uint16_t)pipeline->width,
                               (uint16_t)pipeline->height);
            bgfx_set_view_frame_buffer(v_mb, pipeline->taa_motion_fb);
            bgfx_set_view_clear(v_mb, BGFX_CLEAR_COLOR, 0x00000000, 1.0f, 0);
            bgfx_set_view_name(v_mb, "PostFX/MotionBlur_Motion", INT32_MAX);
            bgfx_set_texture(0, pipeline->u_texDepth, depth_tex, UINT32_MAX);
            if (draw_fullscreen(pipeline, v_mb, pipeline->prog_motion_vec))
                mb_motion_tex = pipeline->taa_motion_tex;
        }
    }
    /* Allocation failed, or the source turned out to be a stand-in: say so
     * rather than reporting the feature as active with nothing behind it. */

    /* Track current input texture. Start with the scene color. */
    bgfx_texture_handle_t current_tex = { scene_color.idx };
    /* Reserve the first 3 view IDs of the post block for TAA (motion +
       resolve + history-copy) when it runs, so they order BEFORE the chain
       (bgfx renders views in ascending ID order). */
    uint16_t view_id = (uint16_t)(pipeline->view_base + (taa_run ? 3 : 0));
    int ping = 0; /* ping-pong FBO index (0 or 1) */
    int current_fb_index = -1;

/* Helper macro: set up view for a post-processing pass.
 *
 * Always issues a hardware clear before the fullscreen quad. The quad
 * does fully overwrite RGB+A across the view rect, but on the very
 * first frame after create_fbos() the underlying GPU texture contains
 * uninitialised VRAM (visible as rainbow noise) and any tile/region
 * the fullscreen pass doesn't perfectly touch (driver edge cases on
 * Vulkan/D3D12 after handle recycling) leaks through. The clear is a
 * fast tile-init on modern GPUs and removes the resize artifact. */
#define POSTFX_SETUP_VIEW(vid, fb)                                                                 \
    do {                                                                                           \
        bgfx_set_view_rect((vid), 0, 0, (uint16_t)pipeline->width, (uint16_t)pipeline->height);    \
        bgfx_set_view_frame_buffer((vid), (fb));                                                   \
        bgfx_set_view_clear((vid), BGFX_CLEAR_COLOR, 0x00000000, 1.0f, 0);                         \
    } while (0)

/* As POSTFX_SETUP_VIEW but with an explicit target size, for the bloom
 * buffers, which are half resolution. */
#define POSTFX_SETUP_VIEW_SIZE(vid, fb, w, h)                                                  \
    do {                                                                                       \
        bgfx_set_view_rect((vid), 0, 0, (uint16_t)(w), (uint16_t)(h));                         \
        bgfx_set_view_frame_buffer((vid), (fb));                                                \
        bgfx_set_view_clear((vid), BGFX_CLEAR_COLOR, 0x00000000, 1.0f, 0);                      \
    } while (0)

#define POSTFX_LABEL(vid, name) bgfx_set_view_name((vid), (name), INT32_MAX)

    /* ── 0. TAA (runs FIRST; resolves the jittered scene against history) ──
     * Three sub-passes on the reserved view_base+0..+2 block:
     *   (a) motion-vec : reconstruct world pos from depth, project through the
     *       previous camera, write NDC motion delta (RG) into the motion FBO.
     *   (b) resolve    : blend current colour with reprojected, neighbourhood-
     *       clamped history into a ping-pong target → becomes the chain input.
     *   (c) history-copy: copy the resolve into the persistent history FBO so
     *       next frame reprojects against it. */
    if (taa_run) {
        const uint16_t v_motion  = (uint16_t)(pipeline->view_base + 0);
        const uint16_t v_resolve = (uint16_t)(pipeline->view_base + 1);
        const uint16_t v_copy    = (uint16_t)(pipeline->view_base + 2);

        /* (a) motion-vec pass: depth → motion FBO.  STANDARD per-object motion:
         * when the renderer supplied an EXTERNAL velocity buffer (its geometry-
         * pass velocity G-buffer, written with the SAME encoding as
         * fs_motion_vec.sc), we SKIP this camera-only full-screen pass entirely
         * and bind that texture as s_texMotion in the resolve below — so moving
         * /animated/skinned geometry reprojects correctly instead of ghosting.
         * Without an external buffer we run the legacy camera-only pass so the
         * camera-reprojection fallback still works. */
        const bool use_ext_motion =
            (inputs.ext_motion.idx != UINT16_MAX);
        bool motion_ok = true;   /* false only on the OOM stand-in below */
        /* Camera-only fallback: lazily allocate taa_motion_fb here (the common
         * external-velocity path never touches it, so it stays unallocated and
         * saves a full-res RGBA16F). */
        bgfx_texture_handle_t motion_tex;
        if (use_ext_motion) {
            motion_tex = inputs.ext_motion;
        } else if (ensure_taa_motion_fbo(pipeline)) {
            motion_tex = pipeline->taa_motion_tex;
            /* We supply BOTH camera matrices as explicit uniforms (the postfx
             * fullscreen path can't use bgfx_set_view_transform without
             * corrupting vs_postfx's quad), so the view leaves u_modelViewProj
             * at identity like every other pass. */
            bgfx_set_uniform(pipeline->u_taaInvViewProj,  pipeline->taa_inv_view_proj,  1);
            bgfx_set_uniform(pipeline->u_taaPrevViewProj, pipeline->taa_prev_view_proj, 1);
            bgfx_texture_handle_t depth_tex = { scene_depth.idx };
            POSTFX_SETUP_VIEW(v_motion, pipeline->taa_motion_fb);
            bgfx_set_view_name(v_motion, "PostFX/TAA_Motion", INT32_MAX);
            bgfx_set_texture(0, pipeline->u_texDepth, depth_tex, UINT32_MAX);
            draw_fullscreen(pipeline, v_motion, pipeline->prog_motion_vec);
        } else {
            /* OOM: bind a valid handle so the resolve sampler is satisfied
             * (TAA degrades to ~no reprojection rather than crashing). */
            motion_tex = pipeline->taa_history_tex;
            /* ...but do NOT hand that to motion blur: it is the HISTORY
             * COLOUR standing in for a sampler, and read as a velocity field
             * it would smear every pixel along whatever the last frame
             * happened to look like. */
            motion_ok = false;
        }
        /* TAA's camera-only field is the same picture motion blur wants, so
         * reuse it rather than rendering it twice.  motion_ok is false only
         * when TAA fell back to the history texture as a sampler stand-in --
         * read as a velocity field that would smear every pixel along
         * whatever last frame looked like. */
        if (motion_ok && !use_ext_motion) mb_motion_tex = motion_tex;

        /* (b) resolve pass: current colour + history + motion → fbo[ping].
         * Without a copied previous frame or usable motion, feedback is zero.
         * The shader returns current colour before sampling undefined history.
         * A valid allocated sampler handle remains bound for backend validity. */
        postfx_bind_taa_params(pipeline, history_available, motion_ok);
        ensure_composite_fbo(pipeline, ping);
        if (pipeline->fbo[ping].idx == UINT16_MAX) {
            postfx_log_taa_state(pipeline, false);
            return;
        }
        POSTFX_SETUP_VIEW(v_resolve, pipeline->fbo[ping]);
        bgfx_set_view_name(v_resolve, "PostFX/TAA_Resolve", INT32_MAX);
        bgfx_set_texture(0, pipeline->u_texColor,   current_tex,             UINT32_MAX);
        bgfx_set_texture(1, pipeline->u_texHistory, pipeline->taa_history_tex, UINT32_MAX);
        bgfx_set_texture(2, pipeline->u_texMotion,  motion_tex,              UINT32_MAX);
        const bool resolve_submitted =
            draw_fullscreen(pipeline, v_resolve, pipeline->prog_taa);
        postfx_log_taa_state(pipeline, resolve_submitted);
        if (!resolve_submitted) return;

        bgfx_texture_handle_t resolved = pipeline->fbo_tex[ping];

        /* (c) copy resolve → history (pass-through fullscreen) for next frame. */
        if (postfx_program_ready(pipeline->prog_present)) {
            POSTFX_SETUP_VIEW(v_copy, pipeline->taa_history_fb);
            bgfx_set_view_name(v_copy, "PostFX/TAA_HistoryCopy", INT32_MAX);
            bgfx_set_texture(0, pipeline->u_texColor, resolved, UINT32_MAX);
            pipeline->history_valid =
                draw_fullscreen(pipeline, v_copy, pipeline->prog_present);
        }

        /* Resolved colour feeds the remaining chain; advance the ping-pong. */
        current_tex = resolved;
        current_fb_index = ping;
        ping = 1 - ping;
    }

    /* ── 1. Bloom ─────────────────────────────────────────────────── */
    if (pipeline->enabled[JCE_POSTFX_BLOOM] &&
        postfx_program_ready(pipeline->prog_bloom_extract))
    {
        /* Bloom extract pass → FBO 2.
         * z=knee (Stage-1a.5 soft-knee; 0 = hard cutoff byte-identical).
         * w=Karis-avg flag for bloom_down (mip0 uses weighted avg; here unused). */
        float bloom_params[4] = {
            pipeline->params.bloom_threshold,
            pipeline->params.bloom_intensity,
            pipeline->bloom_knee,   /* z = soft knee (0 = legacy hard cutoff) */
            0.0f                    /* w = mip0 Karis flag (only used by bloom_down) */
        };
        bgfx_set_uniform(pipeline->u_bloomParams, bloom_params, 1);

        POSTFX_SETUP_VIEW_SIZE(view_id, pipeline->fbo[2],
                               postfx_bloom_w(pipeline), postfx_bloom_h(pipeline));
        bgfx_set_view_name(view_id, "PostFX/BloomExtract", INT32_MAX);
        bgfx_set_texture(0, pipeline->u_texColor, current_tex, UINT32_MAX);
        draw_fullscreen(pipeline, view_id, pipeline->prog_bloom_extract);
        view_id++;

        /* ── HIGH/ULTRA: dual-filter pyramid (downsample + upsample) ─── */
        const bool use_pyramid =
            pipeline->bloom_quality > 0 &&
            postfx_program_ready(pipeline->prog_bloom_down) &&
            postfx_program_ready(pipeline->prog_bloom_up);

        if (use_pyramid) {
            ensure_bloom_mips(pipeline, pipeline->bloom_quality);

            if (pipeline->bloom_mips_valid) {
                int n = pipeline->bloom_mip_count;
                char view_label[64];

                /* Downsample chain: extract result → mip[0] → mip[1] → ... → mip[n-1]. */
                bgfx_texture_handle_t down_src = pipeline->fbo_tex[2]; /* extract result */
                for (int mi = 0; mi < n; mi++) {
                    /* mi == 0 samples fbo_tex[2], which alloc_one_fbo sizes
                     * at HALF resolution via postfx_bloom_w/h -- not
                     * pipeline->width/height.  Using the full-res size here
                     * halved the texel step and made the first downsample tap
                     * the wrong neighbourhood. */
                    uint32_t src_w = (mi == 0) ? postfx_bloom_w(pipeline)
                                               : pipeline->bloom_mip_w[mi - 1];
                    uint32_t src_h = (mi == 0) ? postfx_bloom_h(pipeline)
                                               : pipeline->bloom_mip_h[mi - 1];
                    float ts[4] = { 1.0f / (float)src_w, 1.0f / (float)src_h, 0.0f, 0.0f };
                    bgfx_set_uniform(pipeline->u_texelSize, ts, 1);

                    /* mip0 uses Karis luma-weighted average to kill fireflies. */
                    float bp[4] = { 0.0f, 0.0f, 0.0f, (mi == 0) ? 1.0f : 0.0f };
                    bgfx_set_uniform(pipeline->u_bloomParams, bp, 1);

                    bgfx_set_view_rect(view_id, 0, 0,
                        (uint16_t)pipeline->bloom_mip_w[mi],
                        (uint16_t)pipeline->bloom_mip_h[mi]);
                    bgfx_set_view_frame_buffer(view_id, pipeline->bloom_mip_fb[mi]);
                    bgfx_set_view_clear(view_id, BGFX_CLEAR_COLOR, 0x00000000, 1.0f, 0);
                    snprintf(view_label, sizeof(view_label), "PostFX/BloomDown%d", mi);
                    bgfx_set_view_name(view_id, view_label, INT32_MAX);
                    bgfx_set_texture(0, pipeline->u_texColor, down_src, UINT32_MAX);
                    bgfx_set_vertex_buffer(0, pipeline->quad_vb, 0, 4);
                    bgfx_set_index_buffer(pipeline->quad_ib, 0, 6);
                    bgfx_set_state(BGFX_STATE_WRITE_RGB | BGFX_STATE_WRITE_A, 0);
                    submit_postfx(view_id, pipeline->prog_bloom_down);
                    down_src = pipeline->bloom_mip_tex[mi];
                    view_id++;
                }

                /* Upsample chain: mip[n-1] → mip[n-2] → ... → mip[0] → fbo[2].
                 * Each step adds onto the higher-res target (BGFX_STATE_BLEND_ADD). */
                for (int mi = n - 1; mi >= 0; mi--) {
                    bgfx_texture_handle_t up_src = pipeline->bloom_mip_tex[mi];
                    bgfx_frame_buffer_handle_t up_dst;
                    uint32_t dst_w, dst_h;
                    if (mi == 0) {
                        /* Final upsample: write into fbo[2] (the composite's bloom input). */
                        /* fbo[2] is HALF resolution (postfx_bloom_w/h).
                         * Setting a full-res view rect on it stretched the
                         * final upsample over twice the target, smearing the
                         * bloom across the whole frame -- with a bright source
                         * that washes the entire image to white. */
                        up_dst = pipeline->fbo[2];
                        dst_w  = postfx_bloom_w(pipeline);
                        dst_h  = postfx_bloom_h(pipeline);
                    } else {
                        up_dst = pipeline->bloom_mip_fb[mi - 1];
                        dst_w  = pipeline->bloom_mip_w[mi - 1];
                        dst_h  = pipeline->bloom_mip_h[mi - 1];
                    }

                    float ts[4] = { 1.0f / (float)dst_w, 1.0f / (float)dst_h, 0.0f, 0.0f };
                    bgfx_set_uniform(pipeline->u_texelSize, ts, 1);

                    bgfx_set_view_rect(view_id, 0, 0, (uint16_t)dst_w, (uint16_t)dst_h);
                    bgfx_set_view_frame_buffer(view_id, up_dst);
                    bgfx_set_view_clear(view_id, BGFX_CLEAR_NONE, 0, 1.0f, 0);
                    snprintf(view_label, sizeof(view_label), "PostFX/BloomUp%d", mi);
                    bgfx_set_view_name(view_id, view_label, INT32_MAX);
                    bgfx_set_texture(0, pipeline->u_texColor, up_src, UINT32_MAX);
                    bgfx_set_vertex_buffer(0, pipeline->quad_vb, 0, 4);
                    bgfx_set_index_buffer(pipeline->quad_ib, 0, 6);
                    /* Additive blend: accumulate mip layers onto the higher-res target. */
                    bgfx_set_state(BGFX_STATE_WRITE_RGB | BGFX_STATE_WRITE_A |
                                   BGFX_STATE_BLEND_ADD, 0);
                    submit_postfx(view_id, pipeline->prog_bloom_up);
                    view_id++;
                }

                /* Restore texel_size for downstream passes. */
                bgfx_set_uniform(pipeline->u_texelSize, texel_size, 1);
            }
        } else {
            /* ── LOW/MID: legacy single-mip Gaussian blur (byte-identical) ── */
            if (postfx_program_ready(pipeline->prog_bloom_blur) &&
                ensure_bloom_blur_h_fbo(pipeline)) {
                /* Step by the BLOOM buffer's texel, not the full-res one:
                 * on a half-res target the full-res step would halve the
                 * screen-space blur radius and visibly tighten the glow. */
                const float bw = (float)postfx_bloom_w(pipeline);
                const float bh = (float)postfx_bloom_h(pipeline);
                float blur_h[4] = { 1.0f / bw, 0.0f, 0.0f, 0.0f };
                bgfx_set_uniform(pipeline->u_blurDir, blur_h, 1);
                POSTFX_SETUP_VIEW_SIZE(view_id, pipeline->fbo[3],
                                       (uint32_t)bw, (uint32_t)bh);
                bgfx_set_view_name(view_id, "PostFX/BloomBlurH", INT32_MAX);
                bgfx_set_texture(0, pipeline->u_texColor, pipeline->fbo_tex[2], UINT32_MAX);
                draw_fullscreen(pipeline, view_id, pipeline->prog_bloom_blur);
                view_id++;

                float blur_v[4] = { 0.0f, 1.0f / bh, 0.0f, 0.0f };
                bgfx_set_uniform(pipeline->u_blurDir, blur_v, 1);
                POSTFX_SETUP_VIEW_SIZE(view_id, pipeline->fbo[2],
                                       (uint32_t)bw, (uint32_t)bh);
                bgfx_set_view_name(view_id, "PostFX/BloomBlurV", INT32_MAX);
                bgfx_set_texture(0, pipeline->u_texColor, pipeline->fbo_tex[3], UINT32_MAX);
                draw_fullscreen(pipeline, view_id, pipeline->prog_bloom_blur);
                view_id++;
            }
        }

        /* Bloom is COMBINED in the uber composite pass below (fbo_tex[2]
           holds the blurred bloom; the composite reads it at stage 1). */
    }

    /* ── 2. Uber composite ────────────────────────────────────────────
     * Folds bloom-combine + tonemap + chromatic + vignette + grayscale into
     * ONE fullscreen pass (each gated by a flag). Runs whenever any of those
     * effects is on. FXAA (below) stays separate — it needs the LDR result. */
    {
        const bool c_bloom   = pipeline->enabled[JCE_POSTFX_BLOOM];
        const bool c_tonemap = pipeline->enabled[JCE_POSTFX_TONEMAP];
        const bool c_chroma  = pipeline->enabled[JCE_POSTFX_CHROMATIC];
        const bool c_vig     = pipeline->enabled[JCE_POSTFX_VIGNETTE];
        const bool c_gray    = pipeline->enabled[JCE_POSTFX_GRAYSCALE];
        /* Motion blur lives INSIDE this pass, so it has to be able to keep
         * the pass alive on its own -- otherwise it silently does nothing on
         * a chain with tonemap, bloom and the rest switched off. */
        const bool c_mblur   = mb_run &&
                               mb_motion_tex.idx != UINT16_MAX;
        /* Depth of field lives inside this pass too, so it also has to keep
         * the pass alive on its own -- and it needs a real depth texture, not
         * merely to be switched on.  pipeline->dof_active records which of
         * those two was missing, so jce_postfx_get_depth_of_field_active()
         * can answer "is it doing anything" rather than "is it on". */
        const bool c_dof     = multisampling && pipeline->dof_enabled &&
                               pipeline->dof_valid && scene_depth.idx != UINT16_MAX;
        const bool any_comp  = c_bloom || c_tonemap || c_chroma || c_vig ||
                               c_gray || c_mblur || c_dof;

        if (any_comp && postfx_program_ready(pipeline->prog_composite)) {
            float flags[4]   = { c_bloom ? 1.0f : 0.0f, c_tonemap ? 1.0f : 0.0f,
                                 c_chroma ? 1.0f : 0.0f, c_vig ? 1.0f : 0.0f };
            float flags2[4]  = { c_gray ? 1.0f : 0.0f, c_mblur ? 1.0f : 0.0f,
                                 c_dof ? 1.0f : 0.0f,
                                 c_dof ? pipeline->dof_max_coc : 0.0f };
            /* z = half a texel in UV: the length below which the blur must
             * be a no-op.  Resolution-relative, because a fixed constant is a
             * different fraction of a pixel on every display. */
            float mblur_p[4] = { pipeline->mb_intensity, pipeline->mb_max_uv,
                                 0.5f / (float)(pipeline->width ? pipeline->width : 1u),
                                 0.0f };
            float bloom_p[4] = { pipeline->params.bloom_threshold,
                                 pipeline->params.bloom_intensity,
                                 pipeline->bloom_knee, 0.0f };
            /* tonemap_p.z = selectable op id (0=ACES, 1=Neutral, 2=AgX).
             * The shader dispatches on this via step() comparisons (no ==). */
            /* The ADAPTED exposure when auto exposure is on, and exactly
             * pipeline->params.exposure when it is off -- so a project that
             * never enables it is byte-identical here. */
            /* GAMMA colour space encodes nothing on the way out, because
             * nothing decoded on the way in: the same one decision, read from
             * the same authority the hardware sRGB view is read from.  In
             * LINEAR this is the project's gamma exactly as before. */
            const float tonemap_gamma = jce_texture_colour_space()
                                      ? pipeline->params.gamma : 1.0f;
            float tonemap_p[4] = { ae_effective_exposure(pipeline),
                                   tonemap_gamma,
                                   (float)pipeline->tonemap_op, 0.0f };
            float chrom_p[4] = { pipeline->params.chromatic_strength, 0.0f, 0.0f, 0.0f };
            float vig_p[4]   = { pipeline->params.vignette_intensity,
                                 pipeline->params.vignette_smoothness, 0.0f, 0.0f };
            bgfx_set_uniform(pipeline->u_compositeFlags,  flags,  1);
            bgfx_set_uniform(pipeline->u_compositeFlags2, flags2, 1);
            bgfx_set_uniform(pipeline->u_motionBlurParams, mblur_p, 1);
            /* Stage 3 is bound UNCONDITIONALLY.  A sampler a shader declares
             * and nothing binds makes WebGL2 reject the whole draw -- the same
             * defect the 1x1 dummy LUT below exists for -- so when motion blur
             * is off the stage is parked on the pass's own input, which is
             * already resident and is never sampled. */
            bgfx_set_texture(3, pipeline->u_texMotion,
                             c_mblur ? mb_motion_tex : current_tex, UINT32_MAX);
            /* Stage 4, same rule and for the same reason: a declared sampler
             * that nothing binds makes WebGL2 reject the draw, so when depth
             * of field is off the stage is parked on the pass's own input. */
            {
                bgfx_texture_handle_t dth;
                dth.idx = c_dof ? scene_depth.idx : current_tex.idx;
                bgfx_set_texture(4, pipeline->u_texDepthComposite, dth, UINT32_MAX);
                float dof_p[4] = { pipeline->dof_depths[0], pipeline->dof_depths[1],
                                   pipeline->dof_depths[2], pipeline->dof_depths[3] };
                bgfx_set_uniform(pipeline->u_dofParams, dof_p, 1);
            }
            bgfx_set_uniform(pipeline->u_bloomParams,     bloom_p, 1);
            bgfx_set_uniform(pipeline->u_tonemapParams,   tonemap_p, 1);
            bgfx_set_uniform(pipeline->u_chromaticParams, chrom_p, 1);
            bgfx_set_uniform(pipeline->u_vignetteParams,  vig_p, 1);

            jce_postfx_grade_submit(&pipeline->grade, c_tonemap);

            ensure_composite_fbo(pipeline, ping);
            POSTFX_SETUP_VIEW(view_id, pipeline->fbo[ping]);
            bgfx_set_view_name(view_id, "PostFX/Composite", INT32_MAX);
            bgfx_set_texture(0, pipeline->u_texColor, current_tex, UINT32_MAX);
            /* stage 1 = blurred bloom (fbo_tex[2]) when bloom is on; otherwise
               bind a valid handle that the shader's flag-gate won't sample. */
            bgfx_set_texture(1, pipeline->u_texBloom,
                             c_bloom ? pipeline->fbo_tex[2] : current_tex, UINT32_MAX);
            const bool composite_submitted =
                draw_fullscreen(pipeline, view_id, pipeline->prog_composite);
            pipeline->mb_active = composite_submitted && c_mblur;
            pipeline->dof_active = composite_submitted && c_dof;
            current_tex = pipeline->fbo_tex[ping];
            current_fb_index = ping;
            ping = 1 - ping;
            view_id++;
        }
    }

    /* ── 3. FXAA (separate — edge AA on the composited LDR image) ────── */
    if (pipeline->enabled[JCE_POSTFX_FXAA] &&
        postfx_program_ready(pipeline->prog_fxaa))
    {
        float fxaa_p[4] = {
            pipeline->params.fxaa_span_max,
            pipeline->params.fxaa_reduce_min,
            pipeline->params.fxaa_reduce_mul,
            0.0f
        };
        bgfx_set_uniform(pipeline->u_fxaaParams, fxaa_p, 1);

        ensure_composite_fbo(pipeline, ping);
        POSTFX_SETUP_VIEW(view_id, pipeline->fbo[ping]);
        bgfx_set_view_name(view_id, "PostFX/FXAA", INT32_MAX);
        bgfx_set_texture(0, pipeline->u_texColor, current_tex, UINT32_MAX);
        draw_fullscreen(pipeline, view_id, pipeline->prog_fxaa);
        current_tex = pipeline->fbo_tex[ping];
        current_fb_index = ping;
        ping = 1 - ping;
        view_id++;
    }

    /* ── 4. Custom client pass (data-driven, runs last) ───────────────
     * The engine is style-agnostic: it lazily loads the client-named shader,
     * binds the generic contract (colour + optional depth + texel + time +
     * param array) and submits one full-screen pass. */
    if (pipeline->enabled[JCE_POSTFX_CUSTOM] && pipeline->custom_name[0] != '\0') {
        /* (Re)load lazily when the requested shader name changes. */
        if (strcmp(pipeline->custom_loaded, pipeline->custom_name) != 0) {
            if (pipeline->prog_custom.idx != UINT16_MAX) {
                release_postfx_program(&pipeline->prog_custom);
            }
            if (pipeline->shader_pak) {
                if (pipeline->custom_asset_root[0]) {
                    /* Editor source assets first, engine PAK as VS/fallback.
                     * No host fallback in isolated Bundle Preview mode. */
                    JceShaderHandle program = shader_load_program_overlay_named(
                        pipeline->custom_asset_root, pipeline->shader_pak,
                        "postfx", pipeline->custom_name);
                    pipeline->prog_custom.idx = program.idx;
                } else {
                    pipeline->prog_custom =
                        load_postfx_prog(pipeline->shader_pak, pipeline->custom_name);
                }
            }
            /* Remember the attempt (even on failure) so we don't retry every frame. */
            size_t ci = 0;
            for (; pipeline->custom_name[ci] &&
                   ci + 1 < sizeof(pipeline->custom_loaded); ci++)
                pipeline->custom_loaded[ci] = pipeline->custom_name[ci];
            pipeline->custom_loaded[ci] = '\0';
            LOG_INFO(LOG_TAG, "custom pass shader '%s' %s", pipeline->custom_name,
                     (postfx_program_ready(pipeline->prog_custom)) ? "loaded" : "NOT FOUND");
        }

        if (postfx_program_ready(pipeline->prog_custom)) {
            const bool has_depth =
                pipeline->custom_needs_depth && jce_gfx_texture_valid(scene_depth);

            float elapsed_s =
                (float)((double)(jce_time_ticks_ms() % 100000000ull) * 0.001);
            float tparams[4] = { elapsed_s, has_depth ? 1.0f : 0.0f, 0.0f, 0.0f };
            bgfx_set_uniform(pipeline->u_postfxTime, tparams, 1);
            bgfx_set_uniform(pipeline->u_postfxParams, pipeline->custom_params,
                             JCE_POSTFX_CUSTOM_PARAMS);

            ensure_composite_fbo(pipeline, ping);
            POSTFX_SETUP_VIEW(view_id, pipeline->fbo[ping]);
            bgfx_set_view_name(view_id, "PostFX/Custom", INT32_MAX);
            bgfx_set_texture(0, pipeline->u_texColor, current_tex, UINT32_MAX);
            /* Stage 1: real depth when requested+valid, else a harmless dummy
             * (the shader gates on u_postfxTime.y so it won't sample it). */
            bgfx_texture_handle_t depth_tex = {
                has_depth ? scene_depth.idx : current_tex.idx
            };
            bgfx_set_texture(1, pipeline->u_texDepth, depth_tex, UINT32_MAX);
            draw_fullscreen(pipeline, view_id, pipeline->prog_custom);
            current_tex = pipeline->fbo_tex[ping];
            current_fb_index = ping;
            ping = 1 - ping;
            view_id++;
        }
    }

    #undef POSTFX_SETUP_VIEW
    #undef POSTFX_LABEL

    /* Store the final output texture for the caller. */
    pipeline->output_tex = current_tex;
    if (current_fb_index >= 0) {
        pipeline->output_fb = pipeline->fbo[current_fb_index];
        pipeline->output_ping = current_fb_index;
    }

    LOG_TRACE(LOG_TAG, "post-fx apply: %d effects active, %d views used",
              active, view_id - JCE_VIEW_POST_BASE);
    JCE_PROFILE_ZONE_END;
}

JceTextureHandle jce_postfx_get_output(const JcePostFXPipeline *pipeline)
{
    JceTextureHandle h = { UINT16_MAX };
    if (pipeline)
        h.idx = pipeline->output_tex.idx;
    return h;
}

bool jce_postfx_get_output_target(const JcePostFXPipeline *pipeline,
                                  JcePostFXOutputTarget *target)
{
    if (!target || target->struct_size != sizeof(*target) ||
        target->version != JCE_POSTFX_OUTPUT_TARGET_VERSION) return false;
    memset(target, 0, sizeof(*target));
    target->struct_size = sizeof(*target);
    target->version = JCE_POSTFX_OUTPUT_TARGET_VERSION;
    target->texture.idx = target->framebuffer = UINT16_MAX;
    if (!pipeline || pipeline->output_tex.idx == UINT16_MAX) return false;
    const int slot = pipeline->output_ping;
    if (slot < 0) {
        if (pipeline->output_fb.idx != UINT16_MAX) return false;
        target->kind = JCE_POSTFX_OUTPUT_BORROWED;
        target->texture.idx = pipeline->output_tex.idx;
        return true;
    }
    if (slot >= POSTFX_MAX_FBOS ||
        pipeline->output_fb.idx == UINT16_MAX ||
        pipeline->output_tex.idx != pipeline->fbo_tex[slot].idx ||
        pipeline->output_fb.idx != pipeline->fbo[slot].idx ||
        !pipeline->fbo_width[slot] || !pipeline->fbo_height[slot] ||
        pipeline->fbo_format[slot] == JCE_POSTFX_OUTPUT_FORMAT_UNKNOWN)
        return false;
    target->kind = JCE_POSTFX_OUTPUT_OWNED;
    target->width = pipeline->fbo_width[slot];
    target->height = pipeline->fbo_height[slot];
    target->format = pipeline->fbo_format[slot];
    target->texture.idx = pipeline->output_tex.idx;
    target->framebuffer = pipeline->output_fb.idx;
    return true;
}

static void postfx_bind_present(JcePostFXPipeline *pipeline, uint16_t view_id,
    bgfx_texture_handle_t color, uint32_t width, uint32_t height)
{
    bgfx_frame_buffer_handle_t backbuffer = { UINT16_MAX };
    bgfx_set_view_rect(view_id, 0, 0, (uint16_t)width, (uint16_t)height);
    bgfx_set_view_frame_buffer(view_id, backbuffer);
    bgfx_set_view_clear(view_id, BGFX_CLEAR_NONE, 0, 1.0f, 0);
    bgfx_set_view_name(view_id, "PostFX/Present", INT32_MAX);
    bgfx_set_texture(0, pipeline->u_texColor, color, UINT32_MAX);
}

bool jce_postfx_present_texture(JcePostFXPipeline *pipeline, uint16_t view_id,
    JceTextureHandle color, uint32_t width, uint32_t height)
{
    if (!pipeline || !postfx_program_ready(pipeline->prog_present) ||
        !jce_gfx_texture_valid(color) || width == 0 || height == 0 ||
        width > UINT16_MAX || height > UINT16_MAX)
        return false;
    postfx_bind_present(pipeline, view_id, (bgfx_texture_handle_t){color.idx},
                        width, height);
    return draw_fullscreen(pipeline, view_id, pipeline->prog_present);
}

void jce_postfx_present(JcePostFXPipeline *pipeline,
                        uint32_t width, uint32_t height)
{
    uint16_t view_id;
    if (!pipeline || !postfx_program_ready(pipeline->prog_present))
        return;
    if (pipeline->output_tex.idx == UINT16_MAX)
        return;
    /* One view past the chain's worst case so submission order is preserved.
     * Worst case = TAA (3 views: motion/resolve/history-copy from view_base+0..2)
     * + bloom extract (1) + pyramid 2*N (up to 12 at quality=6)
     * + composite (1) + fxaa (1) + custom (1) = ends at view_base+18,
     * so +20 stays clear and below JCE_VIEW_EDITOR_OVERLAY (= 50 for scene base 3).
     * LOW/MID (bloom_quality=0): ends at view_base+8, still safely below +20. */
    view_id = (uint16_t)(pipeline->view_base + 20);
    postfx_bind_present(pipeline, view_id, pipeline->output_tex, width, height);

    /* When the chain rendered below the present target (dynamic resolution),
     * the plain present would bilinear-stretch and soften edges.  Resolve with
     * a contrast-adaptive sharpen (RCAS/FSR1/CAS parity) instead — same quad,
     * same view, no extra pass — sharpening harder the more we downscaled.
     * Falls back to the plain present when RCAS isn't in the PAK or when the
     * source is already at native resolution. */
    if (postfx_program_ready(pipeline->prog_rcas) &&
        width > 0 && height > 0 &&
        pipeline->width  < width &&
        pipeline->height < height) {
        float factor = (float)pipeline->width / (float)width;   /* <1 */
        float sharp  = (1.0f - factor) * 1.6f + 0.2f;
        if (sharp < 0.2f) sharp = 0.2f;
        if (sharp > 0.9f) sharp = 0.9f;
        float p[4] = { 1.0f / (float)width, 1.0f / (float)height, sharp, 0.0f };
        bgfx_set_uniform(pipeline->u_rcasParams, p, 1);
        draw_fullscreen(pipeline, view_id, pipeline->prog_rcas);
        return;
    }

    draw_fullscreen(pipeline, view_id, pipeline->prog_present);
}

uint16_t jce_postfx_get_output_framebuffer(const JcePostFXPipeline *pipeline)
{
    if (!pipeline) return UINT16_MAX;
    return pipeline->output_fb.idx;
}

bool jce_postfx_upscale_resolve(JcePostFXPipeline *pipeline,
                                uint16_t view_id,
                                uint16_t dst_fb_idx,
                                JceTextureHandle src,
                                uint32_t src_w, uint32_t src_h,
                                uint32_t out_w, uint32_t out_h,
                                bool flip_v)
{
    /* Only meaningful (and only reports success) when actually upscaling with a
     * loaded RCAS program — the caller falls back to its own bilinear display
     * otherwise, so we deliberately do NOT draw a plain copy here (that would
     * leave a mis-oriented/blank destination the caller might then show). */
    if (!pipeline || src.idx == UINT16_MAX || dst_fb_idx == UINT16_MAX ||
        !postfx_program_ready(pipeline->prog_rcas) ||
        src_w == 0 || src_h == 0 || out_w == 0 || out_h == 0 ||
        src_w >= out_w || src_h >= out_h)
        return false;

    bgfx_frame_buffer_handle_t dst = { dst_fb_idx };
    bgfx_set_view_rect(view_id, 0, 0, (uint16_t)out_w, (uint16_t)out_h);
    bgfx_set_view_frame_buffer(view_id, dst);
    bgfx_set_view_clear(view_id, BGFX_CLEAR_NONE, 0, 1.0f, 0);
    bgfx_set_view_name(view_id, "PostFX/Upscale", INT32_MAX);

    bgfx_texture_handle_t stex = { src.idx };
    bgfx_set_texture(0, pipeline->u_texColor, stex, UINT32_MAX);

    float factor = (float)src_w / (float)out_w;   /* <1 */
    float sharp  = (1.0f - factor) * 1.6f + 0.2f;
    if (sharp < 0.2f) sharp = 0.2f;
    if (sharp > 0.9f) sharp = 0.9f;
    float p[4] = { 1.0f / (float)out_w, 1.0f / (float)out_h, sharp,
                   flip_v ? 1.0f : 0.0f };
    bgfx_set_uniform(pipeline->u_rcasParams, p, 1);
    draw_fullscreen(pipeline, view_id, pipeline->prog_rcas);
    return true;
}

/* (Re)allocate the TSR output-res ping-pong history buffers on size change. */
static bool ensure_tsr_buffers(JcePostFXPipeline *p, uint32_t ow, uint32_t oh)
{
    if (p->tsr_valid && p->tsr_ow == ow && p->tsr_oh == oh) return true;
    for (int i = 0; i < 2; ++i) {
        if (p->tsr_hist_fb[i].idx  != UINT16_MAX) { bgfx_destroy_frame_buffer(p->tsr_hist_fb[i]); p->tsr_hist_fb[i].idx = UINT16_MAX; }
        if (p->tsr_hist_tex[i].idx != UINT16_MAX) { bgfx_destroy_texture(p->tsr_hist_tex[i]); p->tsr_hist_tex[i].idx = UINT16_MAX; }
    }
    for (int i = 0; i < 2; ++i) {
        p->tsr_hist_tex[i] = bgfx_create_texture_2d(
            (uint16_t)ow, (uint16_t)oh, false, 1, postfx_color_format(),
            BGFX_TEXTURE_RT | BGFX_SAMPLER_U_CLAMP | BGFX_SAMPLER_V_CLAMP, NULL, 0);
        if (p->tsr_hist_tex[i].idx == UINT16_MAX) { p->tsr_valid = false; return false; }
        bgfx_attachment_t at; memset(&at, 0, sizeof(at));
        bgfx_attachment_init(&at, p->tsr_hist_tex[i], BGFX_ACCESS_WRITE, 0, 1, 0, BGFX_RESOLVE_NONE);
        /* The pipeline owns TSR textures, even if framebuffer creation fails. */
        p->tsr_hist_fb[i] = bgfx_create_frame_buffer_from_attachment(1, &at, false);
        if (p->tsr_hist_fb[i].idx == UINT16_MAX) { p->tsr_valid = false; return false; }
    }
    p->tsr_ow = ow; p->tsr_oh = oh; p->tsr_ping = 0;
    p->tsr_valid = true; p->tsr_have_history = false;   /* fresh buffers: no usable history */
    return true;
}

/* (Re)allocate the render-res TSR camera-motion buffer on size change. */
static bool ensure_tsr_motion(JcePostFXPipeline *p, uint32_t rw, uint32_t rh)
{
    if (p->tsr_motion_fb.idx != UINT16_MAX && p->tsr_mw == rw && p->tsr_mh == rh)
        return true;
    if (p->tsr_motion_fb.idx  != UINT16_MAX) { bgfx_destroy_frame_buffer(p->tsr_motion_fb); p->tsr_motion_fb.idx = UINT16_MAX; }
    if (p->tsr_motion_tex.idx != UINT16_MAX) { bgfx_destroy_texture(p->tsr_motion_tex); p->tsr_motion_tex.idx = UINT16_MAX; }
    p->tsr_motion_tex = bgfx_create_texture_2d(
        (uint16_t)rw, (uint16_t)rh, false, 1, postfx_color_format(),
        BGFX_TEXTURE_RT | BGFX_SAMPLER_U_CLAMP | BGFX_SAMPLER_V_CLAMP, NULL, 0);
    if (p->tsr_motion_tex.idx == UINT16_MAX) return false;
    bgfx_attachment_t at; memset(&at, 0, sizeof(at));
    bgfx_attachment_init(&at, p->tsr_motion_tex, BGFX_ACCESS_WRITE, 0, 1, 0, BGFX_RESOLVE_NONE);
    /* Borrow the pipeline-owned motion texture. */
    p->tsr_motion_fb = bgfx_create_frame_buffer_from_attachment(1, &at, false);
    if (p->tsr_motion_fb.idx == UINT16_MAX) return false;
    p->tsr_mw = rw; p->tsr_mh = rh;
    return true;
}

uint16_t jce_postfx_tsr_resolve(JcePostFXPipeline *pipeline, uint16_t view_base,
                                JceTextureHandle color, JceTextureHandle depth,
                                const float *inv_view_proj,
                                const float *prev_view_proj,
                                JceTextureHandle ext_motion,
                                uint32_t render_w, uint32_t render_h,
                                uint32_t out_w, uint32_t out_h,
                                float jitter_u, float jitter_v,
                                float feedback, bool flip_v)
{
    if (!pipeline || !postfx_program_ready(pipeline->prog_tsr) ||
        color.idx == UINT16_MAX || render_w == 0 || render_h == 0 ||
        out_w == 0 || out_h == 0)
        return UINT16_MAX;
    if (!ensure_tsr_buffers(pipeline, out_w, out_h))
        return UINT16_MAX;

    /* Motion source. Preferred: an EXTERNAL per-object velocity buffer (the
     * scene renderer's gbuffer_vel prepass — camera AND moving/skinned geometry,
     * so animated objects stop ghosting). Fallback: generate camera-only motion
     * here (reconstruct world pos from depth, reproject through the previous VP).
     * When neither is available, CLEAR to 0.5 gray = zero motion so the resolve
     * reprojects to the same pixel (correct static view) instead of garbage. */
    bool has_ext      = ext_motion.idx != UINT16_MAX;
    bool motion_ready = has_ext || ensure_tsr_motion(pipeline, render_w, render_h);
    bool gen_motion   = !has_ext && motion_ready && depth.idx != UINT16_MAX &&
                        inv_view_proj && prev_view_proj &&
                        postfx_program_ready(pipeline->prog_motion_vec);
    if (gen_motion) {
        bgfx_set_uniform(pipeline->u_taaInvViewProj,  inv_view_proj,  1);
        bgfx_set_uniform(pipeline->u_taaPrevViewProj, prev_view_proj, 1);
        bgfx_set_view_rect(view_base, 0, 0, (uint16_t)render_w, (uint16_t)render_h);
        bgfx_set_view_frame_buffer(view_base, pipeline->tsr_motion_fb);
        bgfx_set_view_clear(view_base, BGFX_CLEAR_NONE, 0, 1.0f, 0);
        bgfx_set_view_name(view_base, "PostFX/TSR_Motion", INT32_MAX);
        bgfx_texture_handle_t dtex = { depth.idx };
        bgfx_set_texture(0, pipeline->u_texDepth, dtex, UINT32_MAX);
        draw_fullscreen(pipeline, view_base, pipeline->prog_motion_vec);
    } else if (!has_ext && motion_ready) {
        bgfx_set_view_rect(view_base, 0, 0, (uint16_t)render_w, (uint16_t)render_h);
        bgfx_set_view_frame_buffer(view_base, pipeline->tsr_motion_fb);
        bgfx_set_view_clear(view_base, BGFX_CLEAR_COLOR, 0x808080ffu, 1.0f, 0);
        bgfx_set_view_name(view_base, "PostFX/TSR_ZeroMotion", INT32_MAX);
        bgfx_touch(view_base);
    }

    const uint16_t v_resolve = (uint16_t)(view_base + 1);
    const int cur  = pipeline->tsr_ping;   /* write reconstruction here */
    const int prev = cur ^ 1;              /* read last frame's history here */
    /* No usable history on the first frame after (re)alloc -> pure current. */
    float fb = pipeline->tsr_have_history ? feedback : 0.0f;
    if (fb < 0.0f) fb = 0.0f;
    if (fb > 0.98f) fb = 0.98f;

    bgfx_set_view_rect(v_resolve, 0, 0, (uint16_t)out_w, (uint16_t)out_h);
    bgfx_set_view_frame_buffer(v_resolve, pipeline->tsr_hist_fb[cur]);
    bgfx_set_view_clear(v_resolve, BGFX_CLEAR_NONE, 0, 1.0f, 0);
    bgfx_set_view_name(v_resolve, "PostFX/TSR", INT32_MAX);

    bgfx_texture_handle_t ctex = { color.idx };
    /* External per-object velocity when supplied; else the internally generated
     * (or zero-cleared) camera motion; else the history handle (degenerate OOM). */
    bgfx_texture_handle_t mtex;
    if (has_ext)          mtex.idx = ext_motion.idx;
    else if (motion_ready) mtex = pipeline->tsr_motion_tex;
    else                   mtex = pipeline->tsr_hist_tex[prev];
    bgfx_set_texture(0, pipeline->u_texColor,   ctex, UINT32_MAX);
    bgfx_set_texture(1, pipeline->u_texHistory, pipeline->tsr_hist_tex[prev], UINT32_MAX);
    bgfx_set_texture(2, pipeline->u_texMotion,  mtex, UINT32_MAX);

    float texel[4] = { 1.0f / (float)render_w, 1.0f / (float)render_h,
                       1.0f / (float)out_w,    1.0f / (float)out_h };
    float jit[4]   = { jitter_u, jitter_v, fb, flip_v ? 1.0f : 0.0f };
    bgfx_set_uniform(pipeline->u_tsrTexel,  texel, 1);
    bgfx_set_uniform(pipeline->u_tsrJitter, jit,   1);
    draw_fullscreen(pipeline, v_resolve, pipeline->prog_tsr);

    pipeline->tsr_ping        = prev;   /* next frame writes the other buffer */
    pipeline->tsr_have_history = true;
    return pipeline->tsr_hist_tex[cur].idx;
}
