/* Optional, statically linked consumer-owned native Project Play bridge.
 * The editor owns the scene/renderer/window; no new engine, runtime or DLL.
 * All callbacks run on the Editor main/render submission thread. */
#ifndef JCE_EDITOR_NATIVE_PREVIEW_H
#define JCE_EDITOR_NATIVE_PREVIEW_H
#include <stdbool.h>
#include <stdint.h>
#include <jce/application/jce_app_interface.h>
#include <jce/middleware/scene/jce_scene.h>
#include <jce/renderer/jce_camera.h>
#include <jce/renderer/jce_gfx_types.h>
#include <jce/renderer/jce_scene_renderer.h>
typedef struct JcePakArchive JcePakArchive;
#ifdef __cplusplus
extern "C" {
#endif
#define JCE_EDITOR_NATIVE_PREVIEW_VERSION 2u
#define JCE_EDITOR_NATIVE_PREVIEW_LEGACY_VERSION 1u

typedef struct JceEditorNativePointer {
    uint32_t width, height;
    float x, y;
    bool down, valid, pressed, released;
} JceEditorNativePointer;

typedef struct JceEditorNativeComposeFrame {
    JceTextureHandle color, depth;
    const JceCamera *camera;
    const JcePakArchive *pak;
    uint32_t render_width, render_height;
    uint32_t output_width, output_height;
    uint16_t first_view, view_count;
} JceEditorNativeComposeFrame;

typedef struct JceEditorNativePreviewHooks {
    uint32_t struct_size, version;
    bool (*linear_clear)(float out_rgba[4]);
    bool (*hdr_ready)(void);
    void (*hdr_draw)(uint16_t view_id, const JcePakArchive *pak);
    JceTextureHandle (*compose)(const JceEditorNativeComposeFrame *frame);
    void (*ui_draw)(uint16_t view_id,
                    uint32_t width, uint32_t height);
    /* v2 optional project-owned scene pixel budget. Receives FINAL output
     * size and publishes the 3D scene texture size, exactly like the
     * standalone application's project_postfx_extent callback. Unset means
     * legacy single-extent rendering. No project-specific policy here. */
    void (*scene_extent)(uint32_t output_width, uint32_t output_height,
                         uint32_t *scene_width, uint32_t *scene_height);
} JceEditorNativePreviewHooks;

bool jce_editor_native_preview_install(const JceEditorNativePreviewHooks *hooks);
void jce_editor_native_preview_uninstall(void);
JceSceneRenderer *jce_editor_native_preview_scene_renderer(void);
JceCamera *jce_editor_native_preview_camera(void);
bool jce_editor_native_preview_pointer(JceEditorNativePointer *out);
/* Editor-authoring source asset authority. The editor owns the current
 * JceProject and must not demand a Release PAK before playing. The functions
 * refuse isolated Bundle Preview, missing project roots and path traversal. */
bool jce_editor_native_preview_asset_root(char *out, size_t capacity);
bool jce_editor_native_preview_resolve_asset(const char *relative,
                                             char *out, size_t capacity);
/* A linked example module must not be started for a different user project. */
bool jce_editor_native_preview_matches_target(const char *target);
/* Optional project script/FX hook admitted before runtime_create/on_start.
 * target and optional project_id must have static lifetime. A project_id
 * opts the module into matching standalone Bundles, including relocated
 * packages. Duplicate targets and package identities are rejected.
 * The editor owns admission and guarantees one matching end for each admitted begin,
 * including failed Runtime creation. All callbacks run on the main thread.
 * No callbacks means the ordinary generic Play path is unchanged. */
bool jce_editor_native_preview_register_pre_runtime(const char *target,
    bool (*begin)(void), void (*end)(void));
bool jce_editor_native_preview_register_bundle_pre_runtime(const char *target,
    const char *project_id, bool (*begin)(void), void (*end)(void));
bool jce_editor_native_preview_pre_runtime_active(const char *target);
/* Borrowed from the isolated standalone Bundle selected for this Play.
 * Available from begin through module exit. Source Play returns NULL. */
JcePakArchive *jce_editor_native_preview_bundle_pak(void);
#ifdef __cplusplus
}
#endif
#endif
