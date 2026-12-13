/*
 * jce_editor_state.h  Central editor state management.
 *
 * Ported from EditorState.java — single source of truth for selection,
 * edit/gizmo modes, play state, and entity operations.
 *
 * This is a C header with C linkage so the engine can query editor state.
 */

#ifndef JCE_EDITOR_STATE_H
#define JCE_EDITOR_STATE_H

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#include <jce/middleware/scene/jce_scene.h>
#include <jce/application/jce_runtime.h>
#include <jce/runtime/jce_game_module.h>
#include <jce/resource/jce_streaming.h>   /* JceStreamPreviewMode */

/* ── Edit Mode ─────────────────────────────────────────────────────── */

typedef enum {
    JCE_EDIT_MODE_SELECT = 0,
    JCE_EDIT_MODE_MOVE,
    JCE_EDIT_MODE_ROTATE,
    JCE_EDIT_MODE_SCALE,
} JceEditMode;

/* ── Gizmo Mode ────────────────────────────────────────────────────── */

typedef enum {
    JCE_GIZMO_TRANSLATE = 0,
    JCE_GIZMO_ROTATE,
    JCE_GIZMO_SCALE,
} JceGizmoMode;

/* ── Gizmo Space ───────────────────────────────────────────────────── */

typedef enum {
    JCE_GIZMO_LOCAL = 0,
    JCE_GIZMO_WORLD,
} JceGizmoSpace;

/* ── Gizmo Pivot ───────────────────────────────────────────────────── */

typedef enum {
    JCE_GIZMO_PIVOT  = 0,  /* gizmo at the active object's transform origin */
    JCE_GIZMO_CENTER,      /* gizmo at the geometric center of the selection */
} JceGizmoPivot;

/* ── Scene View Mode ───────────────────────────────────────────────── */

typedef enum {
    JCE_VIEW_SHADED = 0,
    JCE_VIEW_WIREFRAME,
    JCE_VIEW_TEXTURED,
    JCE_VIEW_WIREFRAME_TEXTURED,
    /* Debug channel views (values mirror JceSceneViewModeKind, passed through
     * to cfg->view_mode → fs_pbr's debug-channel branch). */
    JCE_VIEW_NORMALS,
    JCE_VIEW_ROUGHNESS,
    JCE_VIEW_METALLIC,
    JCE_VIEW_AO,
    /* Appended to match JceSceneViewModeKind 8/9/10 -- the two enums are
     * bridged by a plain cast, so their ORDER is the contract. */
    JCE_VIEW_SCENE_DEPTH,
    JCE_VIEW_SHADOW_CASCADES,
    JCE_VIEW_SHADOW_MASK,
} JceSceneViewMode;

/* ── Play State ────────────────────────────────────────────────────── */

typedef enum {
    JCE_PLAY_STOPPED = 0,
    JCE_PLAY_PLAYING,
    JCE_PLAY_PAUSED,
} JcePlayState;

/* ── Entity Tag Color (macOS Finder style) ─────────────────────────── */

typedef enum {
    JCE_TAG_NONE = 0,
    JCE_TAG_RED,
    JCE_TAG_ORANGE,
    JCE_TAG_YELLOW,
    JCE_TAG_GREEN,
    JCE_TAG_BLUE,
    JCE_TAG_PURPLE,
    JCE_TAG_GRAY,
    JCE_TAG_COLOR_COUNT,
} JceTagColor;

/* ── Max Limits ────────────────────────────────────────────────────── */

#define JCE_MAX_SELECTED       512
#define JCE_MAX_ENTITY_NAME    64
#define JCE_MAX_TAG_STRING     64
#define JCE_MAX_PREFAB_PATH    260

/* ── Max Children ──────────────────────────────────────────────────── */

#define JCE_MAX_CHILDREN       64

/* ── Editor State API ──────────────────────────────────────────────── */

/* Initialize editor state.  When `with_demo_scene` is true, populates the
 * default 13-entity demo scene; pass false at startup when a last scene
 * will be restored immediately, to skip building (and instantly
 * destroying) the throwaway demo — saves that work off the
 * time-to-first-frame path. */
void  jce_editor_state_init(bool with_demo_scene);
void  jce_editor_state_shutdown(void);

/* Selection */
void        jce_state_select_entity(uint32_t id, bool add_to_selection);
void        jce_state_deselect_entity(uint32_t id);
void        jce_state_clear_selection(void);
bool        jce_state_is_selected(uint32_t id);
uint32_t    jce_state_get_focused(void);
/* Set the focused entity *without* mutating the selection array order.
 * Caller must ensure id is currently in the selection (or 0 to clear). */
void        jce_state_set_focused(uint32_t id);
const uint32_t *jce_state_get_selection(int *out_count);

/* Entity management — ECS is the single source of truth. */
int               jce_state_get_entity_count(void);
uint32_t          jce_state_get_entity_id_by_index(int index);
bool              jce_state_entity_exists(uint32_t id);
bool              jce_state_entity_alive(uint32_t id);          /* crash-safe liveness (list test) */
uint32_t          jce_state_find_by_name(const char *name);    /* name -> LIVE editor id, 0 if none */
void              jce_state_prune_dead(void);                   /* drop runtime-destroyed entities from the mirror list */
/* Install spawn/despawn hooks so world-streamed chunk entities are mirrored
 * into g_entity_order (Hierarchy panel + selection).  Editor preview + Play
 * call this on their streamer after creating it. */
struct JceWorldStreamer;
void              jce_state_attach_streamer_hierarchy(struct JceWorldStreamer *ws);
/* The editor-hierarchy mirror logic behind the streamer spawn/despawn callbacks,
 * exposed so editor Play can install a combined callback that mirrors into the
 * hierarchy AND wires the same ids into the live Play runtime gameplay (the
 * attach helper above installs ONLY the mirror).  Spawn appends ids to
 * g_entity_order; despawn removes them + clears selection. */
void              jce_state_streamer_mirror_spawn(const uint64_t *ids, uint32_t count);
void              jce_state_streamer_mirror_despawn(const uint64_t *ids, uint32_t count);
/* Maintain the chunk->entities group map as chunks (un)load (called from the
 * streamer chunk-state callback): loaded==true claims the just-staged spawn
 * ids for this chunk; loaded==false forgets the chunk's group. */
void              jce_state_streamer_chunk_state(uint32_t chunk_id, bool loaded);

/* ── Streaming preview (Full-World / Filter) — session-local SSOT ──────
 * Shared by the World Streaming panel and the Hierarchy panel.  The preview
 * MODE selects which chunks the live preview streamer keeps resident:
 *   RADIUS — distance ring around the orbit target (default; current).
 *   ALL    — every authored chunk (Full-World preview; nothing pops out).
 *   FILTER — only chunks in the filter set (debug a subset).
 * jce_state_streaming_apply_preview() pushes mode+filter into the live
 * streamer; the setters call it for you.  All session-local (not serialized). */
JceStreamPreviewMode jce_state_streaming_get_preview_mode(void);
void                 jce_state_streaming_set_preview_mode(JceStreamPreviewMode mode);
bool                 jce_state_streaming_filter_contains(uint32_t chunk_id);
void                 jce_state_streaming_filter_set(uint32_t chunk_id, bool on);
void                 jce_state_streaming_filter_clear(void);
void                 jce_state_streaming_filter_set_all(const uint32_t *ids, uint32_t count);
uint32_t             jce_state_streaming_filter_count(void);
void                 jce_state_streaming_apply_preview(void);
/* Chunk-group queries for the hierarchy chunk view. */
uint32_t             jce_state_streaming_group_chunk_ids(uint32_t *out, uint32_t max);
uint32_t             jce_state_streaming_group_count(void);
const uint32_t      *jce_state_streaming_chunk_entities(uint32_t chunk_id,
                                                        uint32_t *out_count);
/* Install the HLOD far-skyline coordination: map each streaming chunk to its
 * always-resident HLOD_<gx>_<gz> proxy (baked by tools/worldgen/gen_hlod.py)
 * and hide the proxy while the chunk is resident / show it when it unloads.
 * No-op when no proxies were baked.  Call after creating the streamer
 * (preview + Play). */
void              jce_state_attach_streamer_hlod(struct JceWorldStreamer *ws);
/* Re-show all proxies and clear the map; call when the streamer is torn down. */
void              jce_state_detach_streamer_hlod(void);
uint32_t          jce_state_create_entity(const char *name, uint32_t parent_id);
void              jce_state_delete_entity(uint32_t id);
/* In-editor Performance Benchmark (Profiler "Benchmark" tab): spawn/clear a
 * standard stress workload (kind: 0 Draw Call / 1 Instancing / 2 Triangle /
 * 3 Entity Count / 4 Physics) using the bulk-spawn machinery. */
void              jce_state_benchmark_spawn(int kind, int count);
void              jce_state_benchmark_clear(void);
uint32_t          jce_state_benchmark_spawned(void);
int               jce_state_benchmark_kind(void);
/* Isolated-scene mode: hide/restore everything that is not the active benchmark
 * (mesh renderers + terrain) so the live stats measure only the workload. */
void              jce_state_benchmark_isolate(int on);
int               jce_state_benchmark_is_isolated(void);
void              jce_state_rename_entity(uint32_t id, const char *name);
void              jce_state_set_entity_enabled(uint32_t id, bool enabled);
void              jce_state_set_entity_tag(uint32_t id, const char *tag);
void              jce_state_set_entity_tag_color(uint32_t id, JceTagColor color);
void              jce_state_set_entity_layer(uint32_t id, int layer);
void              jce_state_reparent_entity(uint32_t id, uint32_t new_parent);
void              jce_state_reorder_sibling(uint32_t entity_id, uint32_t ref_id,
                                            bool insert_after);
uint32_t          jce_state_duplicate_entity(uint32_t id);

/* Entity property queries — read from ECS EditorMeta + scene hierarchy. */
const char       *jce_state_entity_name(uint32_t id);
bool              jce_state_entity_enabled(uint32_t id);
uint32_t          jce_state_entity_parent(uint32_t id);
int               jce_state_entity_child_count(uint32_t id);
int               jce_state_entity_children(uint32_t id, uint32_t *out, int max);
JceTagColor       jce_state_entity_tag_color(uint32_t id);
const char       *jce_state_entity_tag(uint32_t id);
bool              jce_state_entity_is_prefab(uint32_t id);
const char       *jce_state_entity_prefab_path(uint32_t id);
JceEntity         jce_state_to_ecs_entity(uint32_t id);
uint32_t          jce_state_from_ecs_entity(JceEntity e);

/* Component management.  The dense comp_id variants (component registry,
   jce_component_registry.h) are the canonical path; the flag variants are
   thin legacy wrappers for call sites that still hold JCE_COMP_FLAG_*. */
void              jce_state_add_component_id(uint32_t entity_id, int comp_id);
void              jce_state_remove_component_id(uint32_t entity_id, int comp_id);
void              jce_state_add_component(uint32_t entity_id, uint64_t comp_flag);
void              jce_state_remove_component(uint32_t entity_id, uint64_t comp_flag);
const char       *jce_comp_flag_display_name(uint64_t comp_flag);
/* Return the i18n key (e.g. "comp.transform") for a component flag, or
   NULL when the flag has no translation key registered. The Inspector
   uses this for cross-locale search so users can find components by
   typing in any language present in the loaded locale tables. */
const char       *jce_comp_flag_i18n_key(uint64_t comp_flag);

/* Read-only editor presentation-order revision; advances on add/remove/reorder/rebuild. */
uint64_t          jce_state_entity_order_generation(void);

/* Root entity enumeration. */
int               jce_state_get_root_count(void);
uint32_t          jce_state_get_root_id(int index);
/* O(n) single-pass: collect all root ids (parent==INVALID) into out (up to
 * max), in g_entity_order order.  Use this instead of the get_root_count +
 * per-index get_root_id loop, which is O(n^2) and catastrophic at full-load
 * (thousands of roots x an O(n) scan each). */
int               jce_state_get_roots(uint32_t *out, int max);

/* Edit mode */
void          jce_state_set_edit_mode(JceEditMode mode);
JceEditMode   jce_state_get_edit_mode(void);

/* Gizmo */
void          jce_state_set_gizmo_mode(JceGizmoMode mode);
JceGizmoMode  jce_state_get_gizmo_mode(void);
void          jce_state_set_gizmo_space(JceGizmoSpace space);
JceGizmoSpace jce_state_get_gizmo_space(void);
void          jce_state_set_gizmo_pivot(JceGizmoPivot pivot);
JceGizmoPivot jce_state_get_gizmo_pivot(void);
void          jce_state_set_pivot_edit_mode(bool enabled);
bool          jce_state_get_pivot_edit_mode(void);

/* Gizmo Ctrl-snap increments (translate units / rotate degrees / scale
 * ratio).  Read by the gizmo snap path; edited via the Scene View "Snap"
 * popup.  Setters persist to ~/.jce/editor-preferences.json. */
float jce_state_get_gizmo_snap_translate(void);
float jce_state_get_gizmo_snap_rotate(void);
float jce_state_get_gizmo_snap_scale(void);
void  jce_state_set_gizmo_snap_translate(float v);
void  jce_state_set_gizmo_snap_rotate(float v);
void  jce_state_set_gizmo_snap_scale(float v);
/* Persistent snap toggle: when true, gizmo drags snap without holding Ctrl. */
bool  jce_state_get_gizmo_snap_enabled(void);
void  jce_state_set_gizmo_snap_enabled(bool v);

/* Scene view */
void              jce_state_set_view_mode(JceSceneViewMode mode);
JceSceneViewMode  jce_state_get_view_mode(void);
bool              jce_state_get_show_grid(void);
void              jce_state_set_show_grid(bool show);
/* Apply the opened project's per-project view mode / grid over the global
 * fallback.  Call after the project store follows a new project root. */
void              jce_state_apply_project_view_settings(void);
bool              jce_state_get_show_physics_debug(void);
void              jce_state_set_show_physics_debug(bool show);
bool              jce_state_get_show_joint_gizmos(void);
void              jce_state_set_show_joint_gizmos(bool show);
bool              jce_state_get_show_cloth_gizmos(void);
void              jce_state_set_show_cloth_gizmos(bool show);
/* World-streaming preview (session-local, default off): when on AND the
 * scene's streaming settings are enabled, the editor runs a live preview
 * streamer that spawns/destroys chunk entities in the hierarchy as the
 * editor camera moves.  See jce_editor_scene_render_streaming_rebuild(). */
bool              jce_state_get_streaming_preview(void);
void              jce_state_set_streaming_preview(bool on);

/* Show Flags (UE-style overlay toggles).  Bitmask, see JceShowFlag below.
 * Existing show_grid / show_physics_debug remain authoritative; the bitmask
 * is the new generic API (consumed by editor overlay code as it's wired up). */
typedef enum {
    JCE_SHOW_FLAG_GIZMOS         = 1u <<  0,
    JCE_SHOW_FLAG_LIGHT_ICONS    = 1u <<  1,
    JCE_SHOW_FLAG_CAMERA_ICONS   = 1u <<  2,
    JCE_SHOW_FLAG_COLLIDERS      = 1u <<  3,
    JCE_SHOW_FLAG_SKYBOX         = 1u <<  4,
    JCE_SHOW_FLAG_BOUNDING_BOXES = 1u <<  5,
    JCE_SHOW_FLAG_WORLD_AXIS     = 1u <<  6,
    JCE_SHOW_FLAG_STATS_OVERLAY  = 1u <<  7,
    JCE_SHOW_FLAG_NAVMESH        = 1u <<  8,
    JCE_SHOW_FLAG_STREAMING      = 1u <<  9,
    JCE_SHOW_FLAG_UI             = 1u << 10,  /* ECS-UI Canvas overlay in Scene View */
    JCE_SHOW_FLAG_PARTICLE_ICONS = 1u << 11,  /* particle-emitter source gizmo icons */
} JceShowFlag;

uint32_t          jce_state_get_show_flags(void);
void              jce_state_set_show_flags(uint32_t flags);
bool              jce_state_show_flag(JceShowFlag f);
void              jce_state_set_show_flag(JceShowFlag f, bool on);
bool              jce_state_get_2d_mode(void);
void              jce_state_set_2d_mode(bool is_2d);
bool              jce_state_get_live_preview(void);
void              jce_state_set_live_preview(bool on);

/* Scene loading */
bool              jce_state_new_default_scene(void);
/* Project creation selects its default scene without inheriting prior content. */
bool              jce_state_new_default_scene_for_project(bool is_2d);
bool              jce_state_load_scene_file(const char *scene_path);

/* Frame-sliced (non-blocking) scene-file open.  For large scenes (entity
 * count over an internal threshold) this parses the file, then creates the
 * entities in chunks across subsequent jce_state_scene_load_poll() calls so
 * the editor's frame loop stays alive and a "Loading…" overlay can show
 * progress.  Small scenes load synchronously (identical to
 * jce_state_load_scene_file) and report not-loading immediately.
 * Returns true if the open started (or completed synchronously), false on a
 * read/parse failure (in which case the previous scene is left intact). */
bool              jce_state_load_scene_file_async(const char *scene_path);
/* Drive a pending async scene load — call once per editor frame.  No-op when
 * nothing is loading.  Runs the post-load finalize (hierarchy mirror, camera,
 * recents, streaming autostart) only when the create pass is fully done. */
void              jce_state_scene_load_poll(void);
/* True while an async scene load is mid-flight (entities still being created).
 * Editor interaction should be gated (via a modal overlay) while true so
 * nothing operates on a half-built scene. */
bool              jce_state_is_scene_loading(void);
/* 0..1 progress of the in-flight async load (0 when none). */
float             jce_state_scene_load_progress(void);
/* Load a scene from a standalone .jbundle (single-file mode product).
 * Mounts the bundle internally, reads the scene JSON through the VFS,
 * and applies it as the current scene.  The bundle stays mounted (so
 * referenced assets can resolve) until the next bundle/scene load.
 * The current_scene_path is set to "bundle://<jbundle>" — saving is
 * disabled in this mode (the bundle is read-only). */
bool              jce_state_load_scene_from_jbundle(const char *jbundle_path);
/* Load a scene from a bundle_catalog.json + bundle id (or scene vpath).
 * If bundle_id_or_scene is NULL, the first bundle in the catalog is
 * picked.  Behaves like jce_state_load_scene_from_jbundle wrt mounting
 * and read-only semantics. */
bool              jce_state_load_scene_from_catalog(const char *catalog_path,
                                                    const char *bundle_id_or_scene);
/* Stop Play/pending Play, tear down scene streaming, then leave read-only Bundle
 * Preview and restore source-project content routing/RP. Idempotent; project
 * switches call before rebinding the outgoing root, even without a next scene.
 * False retains the Bundle/root when Play authoring restoration is pending.
 * New Scene and shutdown also use it; plain scene loaders retire internally. */
bool              jce_state_close_bundle_preview(void);
bool              jce_state_save_scene_file(const char *scene_path);
/* Flagged save: JCE_SAVE_AUTOSAVE skips the diagnostic synchronous
 * round-trip re-load and the auto-repack hook (hitch-quality for the
 * periodic timer save; manual saves keep full validation). */
enum { JCE_SAVE_AUTOSAVE = 1u << 0 };
bool              jce_state_save_scene_file_ex(const char *scene_path,
                                               uint32_t flags);
/* Per-frame pump for background scene-serial jobs (async post-save mesh
 * validation).  Call once per editor frame from the main loop. */
void              jce_state_scene_serial_poll(void);
const char       *jce_state_get_current_scene_path(void);
bool              jce_state_is_scene_modified(void);
void              jce_state_mark_scene_modified(void);
void              jce_state_clear_scene_modified(void);

/* Play mode */
void          jce_state_play(void);
void          jce_state_pause(void);
void          jce_state_stop(void);
/* Advance the simulation by exactly one frame while paused.  No-op if not
 * currently in JCE_PLAY_PAUSED.  Useful for frame-by-frame debugging. */
void          jce_state_step(float dt);
JcePlayState  jce_state_get_play_state(void);
void          jce_state_play_mode_tick(float dt);
/* Play owns module callbacks and borrowed services independently of viewport. */
void jce_editor_play_bind_services(const JceServices *services);
void jce_editor_play_host_tick(int paused_fps, int background_fps, int preview_fps);
float jce_editor_play_render_delta(void);
void jce_editor_play_draw_module(void);
const JceGameModule *jce_editor_play_get_module(void);
void jce_editor_play_set_module(const JceGameModule *module);

/* JCE_STRESS_MOVERS=N harness (DOTS-floor L2 soak): record stress-spawned
 * entities and wiggle the first N through the real set_transform path every
 * frame.  Both are inert when the env is unset. */
void          jce_state_stress_record_mover(uint32_t id);
void          jce_state_stress_move_tick(float dt);

/* Player-character input bridge (Game View panel → Play tick).
 * Push the desired walk DIRECTION (world-space horizontal, unit length)
 * and button state each frame the panel is captured + Play is active —
 * speeds come from the authored CharacterController component.  Ignored
 * if no scene entity has a CharacterController. */
/* `keyboard` is the raw input a Play script may query with jce.is_key_down,
 * or NULL when the game view does not hold keyboard capture.  It is a
 * parameter rather than something Play fetches for itself because the caller
 * is the side that knows about focus -- the same reason WASD is read behind
 * that flag and not from the global input. */
void jce_editor_play_set_player_input(float walk_x, float walk_z,
                                      bool jump_pressed, bool jump_held,
                                      bool sprint, bool attack,
                                      struct JceInput *keyboard);
void jce_editor_play_set_pointer_input(float dx, float dy, float wheel,
                                       unsigned int buttons);
void jce_editor_play_set_pointer_position(float x, float y, float width, float height);
/* Host layout publication; independent of mouse/focus, may consume one pending
 * Play request before any Game View draws. Requested extent resolves through
 * the same pipeline owner as the actual Canvas/FBO. */
void jce_editor_play_publish_viewport(uint32_t width, uint32_t height);
void jce_editor_play_set_touch_input(
    const JceRuntimeTouch *touches, int count);

/* Returns true and writes the player character's world position if a
 * character is alive; false otherwise. */
bool jce_editor_play_get_player_position(float *out_x, float *out_y, float *out_z);
bool jce_editor_play_get_player_forward(float *out_x, float *out_y, float *out_z);

/* Returns the live physics world during Play (or NULL if not running).
 * Editor-side debug-draw / contact-listener wiring uses this. */
struct JcePhysicsWorld;
struct JcePhysicsWorld *jce_editor_play_get_physics_world(void);
struct JcePhysics2D    *jce_editor_play_get_physics2d_world(void);

/* Returns the live play-session runtime during Play (or NULL when not
 * running).  Read-only panel wiring (e.g. the BT Visualizer polling
 * jce_runtime_bt_* accessors) uses this. */
struct JceRuntime;
struct JceRuntime *jce_editor_play_get_runtime(void);

/* Top 6: bind the live action map into the Play runtime each frame so
 * gameplay scripts can read authored actions by name (jce.is_action_down /
 * get_axis) in editor Play, exactly like a shipped game.  No-op when not in
 * Play.  jce_editor_main.cpp passes the ENGINE's map (JceServices.actions),
 * which jce_actions_update() feeds from real hardware every frame -- not
 * jce_editor_input_actions_live(), whose synthesized frame carries keyboard
 * state only. */
struct JceInputActions;
void jce_editor_play_set_actions(const struct JceInputActions *actions);

/* The engine's own action map (JceServices.actions), or NULL before the
 * engine has handed the editor its services.
 *
 * This is the ONLY action map in the editor that sees a physical gamepad:
 * jce_engine.c pumps SDL into JceInput and calls jce_actions_update() on this
 * map every frame, while the Input Manager panel's own map is synthesized
 * from ImGui keyboard state.  Panels that want pad input read it from here. */
const struct JceInputActions *jce_editor_engine_actions(void);

/* The engine's live input system (JceServices.input), or NULL before the
 * engine has handed the editor its services -- and on a boot that creates no
 * input at all, where jce_engine.c leaves e->input NULL (headless, dedicated
 * server).  Sibling of jce_editor_engine_actions() above and gated exactly the
 * same way.
 *
 * IT IS NOT GATED ON PLAY, and reading it as if it were is the mistake this
 * paragraph exists to stop.  Neither accessor is: `svc` is stamped in
 * editor_app_init(), so both answer from editor startup onward and keep
 * answering in EDIT mode.  jce_panel_game_view.cpp's
 * `play_active ? jce_editor_engine_actions() : nullptr` is a decision AT THAT
 * CALL SITE about whose input drives a running game -- not a property of the
 * accessor, and not one to copy here.  The Input Manager's device strip is
 * used while AUTHORING, and a Play gate on it would print "no devices
 * connected" at a pad that is plugged in -- which is the exact complaint Plan D
 * exists to answer.
 *
 * NOT const, unlike the actions accessor, and the asymmetry is deliberate:
 * every device QUERY takes a `const JceInput *` and would be happy with one,
 * but the strip's Test Rumble button drives an EFFECTOR
 * (jce_input_device_rumble), which takes a mutable handle.  A const return
 * plus a const_cast at the one call site that buzzes a motor would be a
 * signature that says "pure read" about a function whose whole purpose is a
 * side effect on hardware. */
struct JceInput;
struct JceInput *jce_editor_engine_input(void);

/* Live count of active contact pairs during Play (BEGIN++/END--).  0 when
 * not running.  Surfaced by the Physics Debugger. */
int jce_editor_play_get_active_contacts(void);

/* Undo/Redo history. Large editor assets may keep their own compact command
 * storage and join the global chronological history through this provider.
 * Sequence callbacks return 0 when that direction is empty. Provider storage
 * and user must remain valid until unregister. */
typedef uint64_t (*JceEditorHistoryPeekFn)(void *user);
typedef bool (*JceEditorHistoryApplyFn)(void *user);
typedef void (*JceEditorHistoryClearFn)(void *user);

typedef struct JceEditorHistoryProvider {
    void *user;
    JceEditorHistoryPeekFn peek_undo_sequence;
    JceEditorHistoryPeekFn peek_redo_sequence;
    JceEditorHistoryApplyFn undo;
    JceEditorHistoryApplyFn redo;
    JceEditorHistoryClearFn clear;
    JceEditorHistoryClearFn clear_redo;
} JceEditorHistoryProvider;

bool     jce_state_history_register_provider(
             const JceEditorHistoryProvider *provider);
void     jce_state_history_unregister_provider(void *user);
uint64_t jce_state_history_commit_external(void *user);
void     jce_state_history_clear(void);
/* Existing history-session identity: changes on scene admission/clear,
 * stays stable across Play snapshot restore and ordinary Undo/Redo. */
uint64_t jce_state_history_identity_epoch(void);

void  jce_state_undo(void);
void  jce_state_redo(void);
bool  jce_state_can_undo(void);
bool  jce_state_can_redo(void);

/* Batch edit scope for grouping multi-step operations into one undo entry. */
void  jce_state_begin_batch_edit(void);
void  jce_state_end_batch_edit(void);

/* Batch edit KNOWN to touch exactly one entity (the inspector's value edits).
 *
 * Same nesting and the same stack as jce_state_begin_batch_edit -- close it
 * with jce_state_end_batch_edit -- but the record it pushes holds that
 * entity's components instead of the whole scene.  The unscoped form
 * serialises everything twice per edit (once to push the record, once to
 * decide whether anything changed), which on a 50k-entity scene is ~1.4 s and
 * a 26 MB string comparison for one slider release, and its restore clears the
 * scene, dropping every entity handle and the selection with it.
 *
 * `entity_id` is the EDITOR id (jce_state_* space), not a JceEntity.  Zero
 * falls back to the unscoped form, so a caller that cannot name one entity
 * loses nothing.  Use it only when the edit genuinely cannot touch another
 * entity: a scoped record restores one entity and nothing else. */
void  jce_state_begin_entity_edit(uint32_t entity_id);

/* Transient edit scope: no undo snapshot, but marks scene dirty. */
void  jce_state_begin_transient_edit(void);
void  jce_state_end_transient_edit(void);

/* Explicit transaction scope for multi-step editor workflows. */
bool  jce_state_begin_transaction(const char *label);
void  jce_state_commit_transaction(void);
void  jce_state_cancel_transaction(void);
bool  jce_state_transaction_active(void);

/* Prefab lifecycle (minimum viable Phase 4 core). */
bool     jce_state_save_prefab(uint32_t entity_id, const char *prefab_path);
uint32_t jce_state_instantiate_prefab(const char *prefab_path, uint32_t parent_id);
bool     jce_state_revert_prefab(uint32_t entity_id);
/* Push this instance's edits back to its source .prefab.json (Phase 0.3). */
bool     jce_state_apply_prefab(uint32_t entity_id);
bool     jce_state_is_prefab_instance(uint32_t entity_id);
const char *jce_state_get_prefab_path(uint32_t entity_id);

/* Per-COMPONENT prefab override ops (Unity/Godot-style).  Apply pushes one
 * component (canonical engine name, e.g. "Transform") from the instance
 * back to its source .prefab.json and updates every sibling instance that
 * was not overriding that component; Revert copies the component from the
 * source back onto the instance (dropping the override).  Both are atomic
 * (one undo entry).  is_*_overridden answers the inspector indicator. */
bool     jce_state_apply_prefab_component(uint32_t entity_id,
                                          const char *comp_name);
bool     jce_state_revert_prefab_component(uint32_t entity_id,
                                           const char *comp_name);
bool     jce_state_is_prefab_component_overridden(uint32_t entity_id,
                                                  const char *comp_name);
/* Batch: fill names[][64] with all overridden component names; returns the
 * count or -1 when not an instance / source unavailable.  Cheaper than the
 * per-component query for the inspector's per-frame indicator set. */
int      jce_state_get_prefab_overrides(uint32_t entity_id,
                                        char names[][64], int max_names);

/* Per-FIELD detail for the inspector override badge tooltip: fill
 * fields[][64] with the serialized field KEYS of `comp_name` that diverge
 * from the source prefab (e.g. "posX","metallic").  Returns the count, 0
 * when the component is overridden as a WHOLE (no per-field localisation,
 * e.g. the unified "Light"), or -1 when not an instance / source missing.
 * Lighter than a full save — used only for the hovered component header. */
int      jce_state_get_prefab_field_overrides(uint32_t entity_id,
                                              const char *comp_name,
                                              char fields[][64], int max_fields);

/* Prefab Variant (P1 #10).  Saves a snapshot annotated with `$variantOf`
 * pointing at the parent prefab.  In v0.7.12 the loader treats the
 * snapshot as authoritative (no deep merge yet) — variant inheritance
 * gives a stable on-disk format and menu entry to build on. */
bool        jce_state_save_prefab_variant(uint32_t entity_id,
                                          const char *variant_path,
                                          const char *parent_prefab_path);
const char *jce_state_get_variant_parent(uint32_t entity_id);

/* Entity clipboard */
void     jce_state_copy_entity(uint32_t id);
uint32_t jce_state_paste_entity(uint32_t parent_id);
bool     jce_state_has_copied(void);

/* Multi-entity clipboard. count<=0 clears the clipboard.  Cut mode marks
 * the entries for deletion on the next paste; callers query
 * jce_state_clipboard_is_cut() to render ghosting/labels. */
void     jce_state_copy_entities(const uint32_t *ids, int count, bool cut);
int      jce_state_clipboard_count(void);
bool     jce_state_clipboard_is_cut(void);
const uint32_t *jce_state_clipboard_source_ids(int *out_count);
/* Pastes ALL clipboard entries under parent_id (0 = root). Returns number
 * of entities pasted; out_ids (if non-NULL, capacity max_out) receives the
 * new entity IDs in clipboard order.  If the clipboard is in cut mode the
 * source entities are deleted after a successful paste and the clipboard
 * is cleared. */
int      jce_state_paste_entities(uint32_t parent_id,
                                  uint32_t *out_ids, int max_out);

/* Paste As Instance: prefab-sourced clipboard entries become fresh LINKED
 * prefab instances; non-prefab entries paste as normal copies. Never consumes
 * a cut clipboard. */
int      jce_state_paste_entities_as_instance(uint32_t parent_id,
                                              uint32_t *out_ids, int max_out);

/* Engine scene backing store. */
void       jce_state_set_scene(JceScene *scene);
JceScene  *jce_state_get_scene(void);

#ifdef __cplusplus
}
#endif

#endif /* JCE_EDITOR_STATE_H */
