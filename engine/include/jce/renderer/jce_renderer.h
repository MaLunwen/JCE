/*
 * jce_renderer.h  Renderer initialization and per-frame management.
 */

#ifndef JCE_RENDERER_H
#define JCE_RENDERER_H


#include <jce/os/core/jce_defs.h>

#include <stdarg.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <jce/renderer/jce_renderer_caps.h>   /* JceRendererBackend */

JCE_EXTERN_C_BEGIN

/* Forward declarations. */
typedef struct JceWindow JceWindow;
typedef struct JceRenderer JceRenderer;
typedef struct JceCamera JceCamera;
typedef struct JceShaderSet JceShaderSet;
typedef struct JcePakArchive JcePakArchive;

/* -- Renderer configuration ---------------------------------------- */

typedef struct JceRendererConfig {
    int      backend;       /* JceRendererBackend value (0 = auto) */
    bool     vsync;
    bool     debug_text;
    uint32_t clear_color;   /* RGBA, e.g. 0x000000FF */
} JceRendererConfig;

/* -- Lifecycle ------------------------------------------------------ */

/* Create the renderer: initializes the GPU backend, sets up vertex
   layouts and view 0 clear state.
   Returns NULL on failure. */
JCE_API JceRenderer *jce_renderer_create(JceWindow *win,  const JceRendererConfig *cfg);

/* Attach pre-loaded shaders. Must be called after create
   and before the first frame. */
JCE_API void jce_renderer_set_shaders(JceRenderer *r, const JceShaderSet *shaders);

/* Hot-reload all standard shader programs from <dev_dir>/shaders on
   disk (with PAK fallback per-shader), destroy the previous bgfx
   programs, and swap in the new set.  Safe to call mid-application;
   bgfx defers handle destruction to end-of-frame.  Returns true if
   at least the color program reloaded successfully. */
JCE_API bool jce_renderer_reload_shaders_fs(JceRenderer        *r,
                                            const char         *dev_dir,
                                            const JcePakArchive *pak);

/* Create a safe fallback renderer using SDL_Renderer. */
JCE_API JceRenderer *jce_renderer_create_fallback(JceWindow *win);

/* Create a headless NullRHI renderer (bgfx NOOP, no window) for the
 * dedicated-server / headless boot.  Never touches a GPU or a display;
 * render entry points are no-ops.  Used by jce_engine_create() in headless
 * mode. */
JCE_API JceRenderer *jce_renderer_create_headless(void);

/* Check if the renderer is running in fallback mode. */
JCE_API bool         jce_renderer_is_fallback(const JceRenderer *r);

/* Check if the renderer is a headless NullRHI (bgfx NOOP, no window). */
JCE_API bool         jce_renderer_is_headless(const JceRenderer *r);

/* Check if the EGL swap-buffers call has hung (Android only). */
JCE_API bool         jce_renderer_is_egl_hung(void);

/* Render the fallback error screen. */
JCE_API void         jce_renderer_render_fallback_frame(const JceRenderer *r);

/* Destroy the renderer: destroys shaders and shuts down the GPU backend. */
JCE_API void         jce_renderer_destroy(JceRenderer *r);

/* -- Per-frame ------------------------------------------------------ */

/* Begin a frame: sets view 0 orthographic projection (2D mode). */
JCE_API void         jce_renderer_begin_frame(const JceRenderer *r, JceWindow *win);

/* Begin a frame with a 3D camera on the given view ID.
   Pass NULL camera for 2D ortho fallback on view 0. */
JCE_API void JCE_CALL jce_renderer_begin_frame_3d(const JceRenderer *r, JceWindow *win,
                                                  const JceCamera *cam, uint16_t view_id);

/* End a frame: submits all queued draw calls to the GPU. */
JCE_API void         jce_renderer_end_frame(const JceRenderer *r);

/* Submit a single "splash" frame that just clears view 0 to the given
   RGBA8 colour and presents. Intended to be called once at app-init
   entry, BEFORE heavy synchronous initialisation, so the OS window
   shows a themed background instead of the white "not responding"
   surface while subsystems warm up. Safe to call after the renderer
   has been created and the window is attached. */
JCE_API void         jce_renderer_present_splash(const JceRenderer *r,
                                                  JceWindow *win,
                                                  uint32_t rgba_color);

/* -- Events --------------------------------------------------------- */

/* Handle window resize: resets the GPU swap chain. */
JCE_API void         jce_renderer_resize(const JceRenderer *r, uint32_t w, uint32_t h);

/* Re-bind the native window handle and reset the GPU backend.
   Required after Android background/foreground cycle (ANativeWindow is recreated). */
JCE_API void         jce_renderer_rebind_platform(JceRenderer *r, JceWindow *win);

/* -- Debug text ----------------------------------------------------- */

JCE_API void JCE_CALL jce_renderer_dbg_text(uint16_t x, uint16_t y,
                                            uint8_t attr, const char *fmt, ...);

/* va_list variant for FFI bindings that cannot call variadic functions. */
JCE_API void JCE_CALL jce_renderer_dbg_text_v(uint16_t x, uint16_t y,
                                              uint8_t attr, const char *fmt, va_list ap);

/* -- Queries (for debug HUD) --------------------------------------- */

JCE_API const char  *jce_renderer_get_backend_name(const JceRenderer *r);

/* Canonical JceRendererBackend enum for the live bgfx renderer.
 * Mirrors bgfx::getRendererType() at call time.  Returns
 * JCE_BACKEND_AUTO if bgfx is not yet initialised. */
JCE_API JceRendererBackend jce_renderer_get_backend(const JceRenderer *r);
JCE_API const char  *jce_renderer_get_gpu_name(const JceRenderer *r);
JCE_API bool         jce_renderer_get_vsync(const JceRenderer *r);
JCE_API void         jce_renderer_set_vsync(JceRenderer *r, bool enabled);
JCE_API void JCE_CALL jce_renderer_set_vsync_for_size(JceRenderer *r, bool enabled,
                                                      uint32_t width, uint32_t height);
/* Set MSAA level (0/1=off, else snapped to 2/4/8/16) — toggles the swapchain
 * reset flags + resets the GPU, so a shipped game can apply the authored
 * Project Settings > Graphics MSAA at runtime (from render_settings.json). */
JCE_API void         jce_renderer_set_msaa(JceRenderer *r, int samples);

/* -- Backbuffer screenshot ----------------------------------------- */

/* Request an asynchronous capture of the current frame's backbuffer to `path`.
 * The shot is taken at the next frame and written off the main flow; output
 * format is chosen by the file extension (.png default, .bmp).  Returns false
 * if a capture is already pending or `path` is invalid.  Prefer the
 * application-layer jce_screenshot_save() wrapper. */
JCE_API bool jce_renderer_request_screenshot(const char *path);

/* Like jce_renderer_request_screenshot, but captures a specific offscreen
 * framebuffer (by bgfx handle index) to `path` instead of the backbuffer.
 * On a D3D flip-model swap chain the BACKBUFFER cannot be copied after Present
 * (the shot returns all-black even when the window is focused); capturing an
 * offscreen FBO — e.g. the editor scene-view "bridge" — is reliable.
 * fbo_idx == UINT16_MAX falls back to the backbuffer path. */
JCE_API bool jce_renderer_request_screenshot_fbo(uint16_t fbo_idx, const char *path);

/* Requests require an active windowed renderer with screenshot capability;
 * headless/fallback and destroyed renderers reject without GPU submission.
 * Main-thread file-capture requests share one bounded slot, including texture
 * readback. Pending covers GPU delivery, encoding and actual file writing.
 * Poll is non-consuming: -1 idle, 0 pending, 1 successfully wrote, 2 failed.
 * Terminal results remain until the next accepted request. Shutdown fails an
 * unfinished request; successful or failed completed results remain readable.
 * Read the result before a different file consumer submits; this API does not
 * provide per-consumer tickets. Success is the encoder/file API result, not
 * durable storage, GPU idle or presentation. Output paths are limited to 511 bytes. */
JCE_API bool jce_renderer_screenshot_pending(void);
JCE_API int jce_renderer_screenshot_poll(void);

/* Take the automated capture (JCE_CAPTURE_FRAME) instead of the renderer.
 * Return true if the shot was taken or submitted; false falls back to the
 * backbuffer path.  Called on the main thread, from inside the frame.
 *
 * WHY A HOOK RATHER THAN A FRAMEBUFFER INDEX.  The obvious design -- let the
 * host nominate an FBO -- cannot express the subject.  The editor's own
 * UI-free capture (jce_editor_viewport_screenshot_submit) reads a TEXTURE:
 * the postfx output when there is one, else the bridge's colour attachment,
 * and the Y-FLIP DEPENDS ON WHICH OF THE TWO IT IS.  A uint16_t would have
 * captured the bridge attachment, which with PostFX on is not the image on
 * screen -- non-blank, correctly sized, written to the right path, and not
 * the subject.  That version was written and reverted rather than shipped.
 *
 * WHAT IT IS FOR.  jce_renderer_request_screenshot() photographs the
 * BACKBUFFER, which in the editor carries the ImGui layer: a captured frame
 * has the profiler panel's FPS counter and timing graph in it.  Measured:
 * 53,089 of 3,911,680 pixels (1.3572%) differ between two runs of one input
 * digest, every one inside rows 1080..1526, with the rendered scene above
 * byte-identical.  That band is a clock, and it is why an editor-sourced run
 * directory cannot be byte-reproducible.
 *
 * A host with no such overlay does not need this; the default is NULL and
 * the backbuffer path is unchanged. */
typedef bool (JCE_CALL *JceAutoCaptureFn)(void *user, const char *path);

/* Install or clear (fn == NULL) the automated-capture hook.  Main thread. */
JCE_API void JCE_CALL jce_renderer_set_auto_capture_hook(JceAutoCaptureFn fn,
                                                         void *user);

/* True ONCE per GPU device loss, then false until the next one.
 *
 * The flag is set by bgfx's fatal callback on BGFX_FATAL_DEVICE_LOST -- which
 * bgfx delivers on its RENDER thread everywhere except macOS -- and this is
 * the read-and-clear side, for the MAIN thread.  jce_engine_iterate calls it
 * once per frame and turns it into JCE_LIFECYCLE_DEVICE_LOST.
 *
 * WHY IT IS A POLL AND NOT AN EMIT: the renderer may not include
 * <jce/application/jce_lifecycle.h> (check_layer_dependencies.py refuses the
 * upward include), and a lifecycle listener may not be run off the main
 * thread.  Same shape as the capture flags in the same translation unit.
 *
 * A host with its own loop may call this instead of registering a listener;
 * it is the same fact, one layer down.  Calling it also CONSUMES the flag, so
 * a host that polls it will stop the engine's own listeners from seeing that
 * device loss -- poll it or register for it, not both. */
JCE_API bool jce_renderer_take_device_lost(void);

/* -- Continuous backbuffer capture (video recording) -------------- */
/* bgfx invokes the sink on the render thread, once per frame, while capture is
 * enabled. `data` is the raw backbuffer (BGRA8, `pitch` bytes/row, `size`
 * bytes total); `yflip` is 1 when the backend delivers bottom-up rows. */
typedef void (*JceCaptureBeginFn)(void *ud, uint32_t width, uint32_t height,
                                  uint32_t pitch, int yflip);
typedef void (*JceCaptureFrameFn)(void *ud, const void *data, uint32_t size);
typedef void (*JceCaptureEndFn)(void *ud);

/* Register the capture sink (pass NULLs to clear). One global sink. */
JCE_API void jce_renderer_set_capture_sink(JceCaptureBeginFn begin,
                                           JceCaptureFrameFn frame,
                                           JceCaptureEndFn end, void *ud);

/* Enable/disable bgfx continuous backbuffer capture (BGFX_RESET_CAPTURE).
 * Triggers a device reset; the registered sink then receives every frame. */
JCE_API void jce_renderer_set_backbuffer_capture(JceRenderer *r, bool enable);

/* -- One-shot offscreen-FBO RGBA readback (impostor bake) ----------- */
/* Request an async capture of a specific framebuffer's color attachment,
 * delivered as RAW RGBA8 (alpha preserved — unlike the screenshot path which
 * drops alpha to RGB24).  Pass the bgfx framebuffer handle index (e.g. from
 * jce_offscreen_target_get_frame_buffer or a bake FBO).  `sink` fires once on
 * the render thread at the next frame with the captured pixels (BGRA8 source is
 * converted to RGBA8 by the renderer; `yflip` reported so the caller can flip).
 * Used by the octahedral-impostor bake to read the rendered atlas back to CPU.
 * Returns false if a capture is already pending. One capture in flight. */
typedef void (*JceFboCaptureFn)(void *ud, const void *rgba, uint32_t width,
                                uint32_t height, int yflip);
JCE_API bool jce_renderer_request_fbo_capture(uint16_t fbo_idx,
                                              JceFboCaptureFn sink, void *ud);
JCE_API bool jce_renderer_fbo_capture_pending(void);

/* Legacy offscreen PNG capture for an RGBA16F source texture ONLY. It blits
 * into matching RGBA16F staging on `blit_view`, reads half-float pixels, then
 * converts tonemapped 0..1 values to RGBA8 PNG. The active GPU backend must
 * support BLIT/READBACK and that source format; Noop/fallback is unavailable.
 * Arbitrary typed formats use the existing jce_render_readback_submit API.
 * This GPU->CPU path needs no foreground presentation; an unfocused/hidden
 * real GPU window works, unlike the backbuffer screenshot path. Poll _poll()
 * each frame until != 0. One file capture in flight; false means busy/invalid.
 * `yflip`: 1 when the SOURCE's readback rows are bottom-up — same contract as
 * _submit_sink: pass 1 for the engine postfx RT, `bgfx caps originBottomLeft`
 * for plain FBO passes (top-down on D3D/VK/Metal, bottom-up only on GL). */
JCE_API bool jce_renderer_readback_capture_submit(uint16_t src_tex_idx, uint16_t blit_view,
                                                  uint16_t w, uint16_t h, const char *path,
                                                  int yflip);
/* -1 = idle, 0 = pending (call again next frame), 1 = wrote PNG, 2 = write failed.
 * This legacy poll consumes terminal 1/2 once; later polls return -1.
 * The screenshot_poll() latest-result query above is non-consuming. */
JCE_API int  jce_renderer_readback_capture_poll(void);

/* PNG encoding for path-mode captures runs on a writer thread, because doing
 * it inline cost ~100 ms per screenshot and tripped the fixed clock's spiral
 * guard. jce_renderer_readback_capture_poll() remains pending until actual
 * encoding and file writing finish.
 *   jce_renderer_readback_capture_flush() blocks until queued CPU writes finish.
 *                 Call
 *                 before a process exits or before reading the files back.
 *   jce_renderer_readback_capture_shutdown() cancels undelivered file requests,
 *                 drains already-owned pixel
 *                 callbacks and CPU writes, then join the writer. Renderer
 *                 teardown retains GPU-borrowed CPU storage until bgfx stops.
 *                 Use at renderer teardown, not as readback pause/restart.
 *                 A newly created windowed backend reopens file admission.
 * The flush function drains CPU jobs already queued; it does not wait for GPU
 * readbacks not yet delivered. */
/* Which GPU to ask for on a machine that has more than one.  Accepts "auto"
 * (driver default), "integrated"/"intel", "discrete"/"nvidia"/"amd", or a raw
 * PCI vendor ID like "0x10DE", optionally followed by a device ID as
 * "0x8086:0xA788". Set before renderer creation. When unset, JCE_GPU_ADAPTER
 * supplies the preference. The backend may fall back to another device;
 * the startup log reports whether the requested device was selected. */
JCE_API void jce_renderer_set_gpu_adapter_preference(const char *name);

/* Adapters the driver reported, filled after the renderer exists.  Returns
 * the number written (0 when the backend does not enumerate). */
typedef struct {
    uint16_t vendor_id;
    uint16_t device_id;
} JceGpuAdapter;
JCE_API uint32_t jce_renderer_get_gpu_adapters(JceGpuAdapter *out, uint32_t cap);

JCE_API void jce_renderer_readback_capture_flush(void);
JCE_API void jce_renderer_readback_capture_shutdown(void);

/* Recording variant of _submit: instead of writing a PNG, the poll converts the
 * read-back to BGRA8 and feeds it to the capture sink (video encoder).  Shares
 * the single in-flight slot with _submit; returns false if busy (skip the frame).
 * `yflip`: 1 when the source's readback rows are bottom-up.  This is a property
 * of how the source texture was rendered: pass 1 for the engine postfx RT,
 * `bgfx caps originBottomLeft` for plain FBO passes (the ImGui recording FBO). */
JCE_API bool jce_renderer_readback_capture_submit_sink(uint16_t src_tex_idx,
                                                       uint16_t blit_view,
                                                       uint16_t w, uint16_t h,
                                                       int yflip);

/* While true, video recording is fed by the ImGui renderer reading its offscreen
 * FBO back into the sink (whole editor window), not the backbuffer screen_shot
 * (which is black on D3D flip-model swap chains). */
JCE_API void jce_renderer_set_capture_imgui_mode(bool on);

/* -- Shader/uniform accessors (for 3D scene rendering) ------------- */

#include <jce/renderer/jce_gfx_types.h>
#include <jce/renderer/jce_shader_variants.h>
#include <jce/renderer/jce_texture_types.h>

/* Color (pos+color) shader program — flat-colored geometry (grid, debug). */
JCE_API JceShaderHandle  jce_renderer_get_program_color(const JceRenderer *r);

/* Mesh (pos+normal+uv) shader program. */
JCE_API JceShaderHandle  jce_renderer_get_program_mesh(const JceRenderer *r);

/* App inputs for authored custom PBR shaders on rigid models.
 * Declare uniform vec4 u_customMaterialParams[16] in the shader. The renderer
 * copies vec4_count contiguous vectors (four floats each); remaining vectors
 * are zero. Pass vec4_count=0 to clear. Invalid arguments leave the prior
 * values in place. Call on the renderer owner before draw encoding.
 * Stock programs do not receive this block. */
#define JCE_CUSTOM_MODEL_PARAM_VECS 16u
JCE_API bool jce_renderer_set_custom_model_params(
    JceRenderer *r, const float *values, uint32_t vec4_count);

#define JCE_CUSTOM_FRAME_PARAM_VECS 24u

/* App-owned frame values shared by custom rigid-model and scene fullscreen
 * programs declaring uniform vec4 u_customFrameParams[24]. Copy on the
 * renderer owner before encoding. A partial bank zeroes its tail. Count zero
 * clears it. Invalid calls preserve the bank. Unrelated programs do not bind
 * the bank, and shaders using it may read the same values in either stage. */
JCE_API bool jce_renderer_set_custom_frame_params(
    JceRenderer *r, const float *values, uint32_t vec4_count);

/* PBR shader programs. */
/* THE ONE PLACE A PBR DRAW'S PROGRAM IS DECIDED.
 *
 * `vv` is what the draw IS -- static, instanced, skinned, or one of the
 * instanced forms that carry extra per-instance data.  `keys` is what the
 * material and the frame ASK FOR, an OR of JCE_SHADER_KEY_* from
 * <jce/renderer/jce_shader_variants.h>.  Both that header and the table
 * behind this function are generated from contracts/shader-keywords.json, so
 * adding an axis is one entry there rather than a file per fragment family
 * plus a selection site per draw path.
 *
 * Asking for a keyword a pak does not carry is a DEGRADE, not an error: the
 * keywords are dropped from the highest bit down until a program that loaded
 * is found, and key 0 always exists.  An invalid return means even the base
 * program is missing, which is what it has always meant.
 *
 * The named getters below are this function with the frame's Forward+ state
 * folded in, once each.  Nothing else decides. */
JCE_API JceShaderHandle  jce_renderer_get_program_variant(
    const JceRenderer *r, JceShaderVertexVariant vv, uint32_t keys);

JCE_API JceShaderHandle  jce_renderer_get_program_pbr(const JceRenderer *r);
JCE_API JceShaderHandle  jce_renderer_get_program_pbr_inst(const JceRenderer *r);
/* Per-instance-tint instanced PBR (large-world-opt P1 #7): vs_pbr_inst_tint +
 * fs_pbr_tint, reading a 5th per-instance vec4 (i_data4 = baseColor tint).
 * INVALID when the variant didn't load → caller draws tinted entities solo. */
JCE_API JceShaderHandle  jce_renderer_get_program_pbr_inst_tint(const JceRenderer *r);
/* Texture-diverse instanced variant: vs_pbr_inst_tex_array + fs_pbr_inst_tex_array,
 * reading a 6th per-instance vec4 (i_data5.x = albedo 2D-array layer) with a
 * SAMPLER2DARRAY albedo. INVALID when the variant didn't load (older pak /
 * essl1) → caller keeps texture-diverse entities solo. */
JCE_API JceShaderHandle  jce_renderer_get_program_pbr_inst_tex_array(const JceRenderer *r);
/* LOD cross-fade instanced PBR (千万 ②): vs_pbr_inst_fade + fs_pbr_fade —
 * i_data3.w carries the band-transition coverage, the fragment screen-door
 * dithers.  Invalid when the pak predates the variant (fall back to
 * jce_renderer_get_program_pbr_inst = hard band switches). */
JCE_API JceShaderHandle  jce_renderer_get_program_pbr_inst_fade(const JceRenderer *r);
JCE_API JceShaderHandle  jce_renderer_get_program_pbr_skinned(const JceRenderer *r);
/* Forward+ clustered fragment variants (fs_pbr_fwdplus).  Return an INVALID
 * handle when the variant program failed to load (e.g. an older pak) so the
 * caller falls back to the non-variant program. */
JCE_API JceShaderHandle  jce_renderer_get_program_pbr_fwdplus(const JceRenderer *r);
JCE_API JceShaderHandle  jce_renderer_get_program_pbr_inst_fwdplus(const JceRenderer *r);
JCE_API JceShaderHandle  jce_renderer_get_program_pbr_skinned_fwdplus(const JceRenderer *r);
/* Toon (cel/rim) skinned program (stylized-slice §5.6).  INVALID when the
 * variant didn't load (older pak) → caller falls back to standard skinned PBR. */
JCE_API JceShaderHandle  jce_renderer_get_program_pbr_skinned_toon(const JceRenderer *r);
/* Inverted-hull skinned silhouette outline program.  INVALID => no outline. */
JCE_API JceShaderHandle  jce_renderer_get_program_outline_skinned(const JceRenderer *r);
/* When active, the pbr/pbr_inst/pbr_skinned getters above return the Forward+
 * fragment variant (if it loaded), so every existing PBR submit path picks it
 * up.  Set per-frame by the scene renderer from the r.forwardplus cvar.  The
 * caller MUST also bind the cluster texture per submit (jce_forwardplus_bind)
 * so the variant has its froxel data.  Default false => non-variant programs. */
JCE_API void jce_renderer_set_forwardplus_program_active(JceRenderer *r, bool active);
JCE_API bool jce_renderer_get_forwardplus_program_active(const JceRenderer *r);
JCE_API JceShaderHandle  jce_renderer_get_program_shadow(const JceRenderer *r);
JCE_API JceShaderHandle  jce_renderer_get_program_shadow_inst(const JceRenderer *r);
JCE_API JceShaderHandle  jce_renderer_get_program_shadow_skinned(const JceRenderer *r);
JCE_API JceShaderHandle  jce_renderer_get_program_terrain(const JceRenderer *r);

/* Create a linked graphics program from raw vertex + fragment shader
 * blobs (bgfx .bin format — output of shaderc).  Used by the editor's
 * shader graph "Compile & Bind" workflow to install graph-generated
 * fragment shaders at runtime.  Both blobs are copied internally; the
 * caller retains ownership of the input buffers.
 *
 * Returns JCE_INVALID_SHADER on failure.  Caller is responsible for
 * destroying the returned program via jce_renderer_destroy_program()
 * (which also destroys the two underlying shader objects). */
JCE_API JceShaderHandle  jce_renderer_create_program_from_blobs(
    const void *vs_blob, size_t vs_size,
    const void *fs_blob, size_t fs_size);

/* Destroy a program created via jce_renderer_create_program_from_blobs.
 * Safe to call with JCE_INVALID_SHADER.  bgfx defers actual destruction
 * to end-of-frame, so in-flight draws remain valid. */
JCE_API void jce_renderer_destroy_program(JceShaderHandle prog);

/* Texture sampler uniform (s_texColor). */
JCE_API JceUniformHandle jce_renderer_get_tex_uniform(const JceRenderer *r);

/* -- Transform / texture binding ------------------------------------- */

/* Set the model-to-world transform for the next draw call. */
JCE_API void jce_renderer_set_transform(const float *mtx);

/* Bind a texture to a sampler stage for the next draw. */
JCE_API void jce_renderer_bind_texture(const JceRenderer *r, uint8_t stage, JceTexture tex);

/* Debug text: single cell with attribute byte. */
JCE_API void jce_renderer_dbg_text_attr(uint16_t x, uint16_t y, uint8_t attr, const char *str);

/* -- Wireframe debug mode ------------------------------------------ */

/* Toggle wireframe rendering (F3+V debug feature). */
JCE_API void jce_renderer_set_wireframe(JceRenderer *r, bool enabled);
JCE_API bool jce_renderer_get_wireframe(const JceRenderer *r);

/* -- GPU capability queries --------------------------------------- */

/* Returns true if the GPU uses bottom-left framebuffer origin (OpenGL).
   Useful for UV flipping when displaying FBO textures in UI. */
JCE_API bool jce_renderer_origin_bottom_left(void);

/* -- GPU frame statistics ------------------------------------------ */

/* Maximum per-view timing rows reported by jce_renderer_get_gpu_stats. */
#define JCE_GPU_MAX_VIEW_STATS 64

/* One render view's timing, with names/durations already resolved so
   consumers (editor profiler, in-game overlays) never touch the GPU
   backend directly. */
typedef struct JceGpuViewStat {
    uint16_t view_id;
    char     name[64];
    double   gpu_ms;
    double   cpu_ms;
} JceGpuViewStat;

/* Backend-agnostic copy of the latest available backend statistics.
 * Timing results can be latched; resource, size and timing fields may have
 * different freshness. This is not an exact engine-frame snapshot or proof
 * of GPU completion. Timings are milliseconds; memory counters are bytes.
 * Consumers query this surface instead of accessing backend stats directly. */
typedef struct JceGpuStats {
    bool     valid;             /* Stats exist; not timer availability. */

    /* Timing conversions in milliseconds. A nonpositive backend timer
     * frequency converts to 0; a valid zero does not establish timer support
     * or absence of waiting. Raw frequencies and timing sample frame IDs
     * are not exposed.
     * cpu_frame_ms is the backend interval between frame-advance calls.
     * cpu_submit_ms measures render-thread CPU issuing graphics commands.
     * gpu_ms is latched backend GPU timing without an engine-frame join.
     * wait_submit_ms measures render-thread waiting for the next submit;
     * wait_render_ms measures API-thread waiting for the render backend.
     * These waits belong to different threads; do not add them as API-thread
     * subphases or treat them as exact subphases of the current engine frame. */
    double   cpu_frame_ms;
    double   cpu_submit_ms;
    double   gpu_ms;
    double   wait_submit_ms;
    double   wait_render_ms;

    /* Backend-reported submitted counts. */
    uint32_t num_draw;
    uint32_t num_compute;
    uint32_t num_blit;

    /* Backend-reported backbuffer size and latency counter. */
    uint16_t backbuffer_width;
    uint16_t backbuffer_height;
    /* Implementation-dependent raw counter; not milliseconds or a measure
     * of the current GPU queue depth. */
    uint32_t max_gpu_latency;

    /* Resource counts. */
    uint16_t num_textures;
    uint16_t num_frame_buffers;
    uint16_t num_programs;
    uint16_t num_shaders;

    /* Memory (bytes; <0 when the backend cannot report it). */
    int64_t  rt_memory_used;
    int64_t  texture_memory_used;
    /* Backend-reported usage; D3D11/NVAPI is adapter-wide. This is not a
     * portable process-owned allocation total or a standalone leak verdict. */
    int64_t  gpu_memory_used;
    int64_t  gpu_memory_max;

    /* Per-view timing. */
    uint16_t       num_views;
    JceGpuViewStat views[JCE_GPU_MAX_VIEW_STATS];
} JceGpuStats;

/* Copy available backend statistics into `out`. This call does not advance
 * a frame; successive reads can return the same latched timing values.
 * Returns true and sets out->valid when statistics exist; this does not
 * certify timer support, timer frequency or GPU completion. Returns false
 * when statistics are unavailable (a non-NULL out is zero-initialized).
 * See JceGpuStats for timing and freshness limits. */
JCE_API bool jce_renderer_get_gpu_stats(JceGpuStats *out);

/* Versioned, bounded observation of the latest backend GPU interval. This is
 * read on the renderer API-owner thread; it does not advance or wait for a
 * frame. Host/context identity is observed at read time, while gpu_source_frame
 * names bgfx's possibly older sample: these are not an exact frame join, fence,
 * completed resource-retirement or presentation observation. */
typedef enum JceGpuTimingUnavailableReason {
    JCE_GPU_TIMING_AVAILABLE = 0,
    JCE_GPU_TIMING_CONTEXT_UNAVAILABLE,
    JCE_GPU_TIMING_BACKEND_UNAVAILABLE,
    JCE_GPU_TIMING_FREQUENCY_UNAVAILABLE,
    JCE_GPU_TIMING_INTERVAL_UNAVAILABLE
} JceGpuTimingUnavailableReason;

typedef struct JceGpuTimingObservation {
    uint32_t struct_size;       /* Bytes written by this version. */
    uint32_t version;           /* Currently 1. */
    JceGpuTimingUnavailableReason unavailable_reason;
    bool context_available;
    bool backend_available;
    bool timer_available;
    uint32_t read_host_frame_index; /* CPU-side bgfx frame owner at read time. */
    uint32_t gpu_source_frame;  /* Raw bgfx timer sample identity; may repeat. */
    uint64_t context_generation; /* Existing renderer device lifetime. */
    int64_t timer_frequency;
    int64_t raw_begin;
    int64_t raw_end;
    double duration_ms;         /* Meaningful only when timer_available. */
} JceGpuTimingObservation;

/* Returns true when the version-1 observation was copied, including an
 * explicit unavailable reason. NULL or out_size < sizeof(*out) returns false
 * without any writes/backend query. Only sizeof(*out) bytes are written; extra
 * caller storage is untouched. Missing frequency and nonforward/negative ticks
 * stay unavailable, never a claimed zero-ms GPU cost. Existing JceGpuStats and
 * its getter retain their original layout and behavior. */
JCE_API bool jce_renderer_get_gpu_timing_observation(
    JceGpuTimingObservation *out, size_t out_size);

/* Cumulative payload admitted by first-party static mesh and texture APIs.
 * Texture updates count submitted commands (bgfx provides no success result).
 * Excludes transient/instance records, shaders and empty target allocations;
 * neither PCIe traffic, GPU completion nor resident-memory accounting.
 * Query and resource submission use the renderer API-owner thread only.
 * Context lifetime resets counters; saturated counters cannot yield deltas. */
typedef struct JceSubmittedPayloadStats {
    uint64_t static_vertex_bytes;
    uint64_t static_index_bytes;
    uint64_t texture_create_bytes;
    uint64_t texture_update_bytes;
    uint64_t context_generation;
    uint32_t frame_index;
    bool saturated;
    bool valid;
} JceSubmittedPayloadStats;
JCE_API bool jce_renderer_get_submitted_payload_stats(
    const JceRenderer *r, JceSubmittedPayloadStats *out);


/* Backend frame index returned by the most recent bgfx_frame(), used for
 * scheduling asynchronous readbacks. This is not the GPU timing query's
 * source frame identity and does not join JceGpuStats to an engine frame. */
JCE_API uint32_t jce_renderer_get_frame_index(const JceRenderer *r);

JCE_EXTERN_C_END

#endif /* JCE_RENDERER_H */
