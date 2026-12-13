/*
 * jce_ui.h  Game UI system (retained-mode document/element API).
 *
 * Provides an in-game UI layer separate from ImGui (which is editor-only).
 * Supports styled documents loaded from markup (HTML/CSS-like via RmlUi
 * concepts), input routing, and data binding.
 *
 * NOT a direct wrapper around RmlUi — it's an engine-level API that
 * can switch backends without changing game code.
 *
 * Thread safety: NOT thread-safe.  Call from the main thread only.
 *
 * Layer: UI (Layer 3 — optional subsystem, priority 170).
 */

#ifndef JCE_UI_H
#define JCE_UI_H


#include <jce/os/core/jce_allocator.h>
#include <jce/os/core/jce_defs.h>

#include <stdbool.h>
#include <stdint.h>

JCE_EXTERN_C_BEGIN

/* Forward declarations. */
typedef struct JceRenderer JceRenderer;
typedef struct JceInput    JceInput;
typedef struct JcePakArchive  JcePakArchive;
typedef struct JceFileSystem JceFileSystem;

/* ================================================================== */
/* Context lifecycle                                                   */
/* ================================================================== */

typedef struct JceUIContext JceUIContext;

typedef struct {
    uint32_t     width;             /* viewport width */
    uint32_t     height;            /* viewport height */
    JceRenderer *renderer;          /* engine renderer (for bgfx draws) */
    JcePakArchive  *pak;               /* asset archive (for RML/RCSS/fonts) */
} JceUIContextDesc;

JCE_API JceUIContext *jce_ui_create(const JceUIContextDesc *desc, jce_allocator_t alloc);
JCE_API void          jce_ui_destroy(JceUIContext *ctx);

/* Explicit per-context content source. Neither this entry nor its reads changes
 * the process active filesystem. The legacy descriptor and create ABI stay fixed.
 * VFS_COMPAT keeps ordinary explicit-FS loose-file lookup semantics. PAK_ONLY
 * reads only this FS's PAK mounts, including dependencies; no host/global PhysFS
 * fallback. An invalid policy or NULL fs refuses creation.
 *
 * fs and every mounted archive are borrowed until destroy returns. Its mount
 * membership/order must stay unchanged during that lifetime. Source and
 * policy cannot be rebound: destroy before unmount/switch. Calls remain on the
 * UI owner thread. Explicit documents/styles/images/custom fonts share this
 * source; the existing platform default-font role remains an independent policy.
 * Content addresses are normalized root-relative paths (1023-byte maximum).
 * Reads cap documents/styles at 4 MiB, encoded images at 16 MiB and custom font
 * bytes at 64 MiB. New image decoding limits dimensions/pixels before output
 * allocation; its 64 MiB base RGBA limit is not a total peak-memory guarantee. */
typedef enum JceUIContentPolicy {
    JCE_UI_CONTENT_VFS_COMPAT = 0,
    JCE_UI_CONTENT_PAK_ONLY = 1
} JceUIContentPolicy;
JCE_API JceUIContext *jce_ui_create_with_fs(const JceUIContextDesc *desc,
    const JceFileSystem *fs, uint32_t content_policy, jce_allocator_t alloc);

/* Immutable, copied absolute host asset root for source-project document UI.
 * Relative document/style/image/custom-font URLs use the same canonical path,
 * byte and decode limits as explicit FS content. No PAK, active-FS, global VFS
 * or working-directory fallback occurs. Root must name an existing directory
 * and normalize within 1023 bytes; Windows requires a drive or complete UNC.
 * Combined root/content paths must also fit 1023 bytes. Recreate after a root
 * change. This lexical boundary does not prevent symlink/reparse-point escape.
 * Default OS font roles and the descriptor's renderer/shader PAK stay separate. */
JCE_API JceUIContext *jce_ui_create_with_host_root(const JceUIContextDesc *desc,
    const char *absolute_asset_root, jce_allocator_t alloc);


/* ================================================================== */
/* Font loading                                                        */
/* ================================================================== */

/* Load a TTF/OTF font face from the context content source (legacy PAK or explicit FS).
   The family name is derived from the filename (e.g. "fonts/Caveat.ttf" → "Caveat").
   Must be called after jce_ui_create and before loading documents that use the font. */
JCE_API bool jce_ui_load_font(JceUIContext *ctx, const char *pak_path);

/* ================================================================== */
/* Documents                                                           */
/* ================================================================== */

typedef struct { uint32_t idx; } JceUIDocHandle;
#define JCE_UI_DOC_INVALID ((JceUIDocHandle){ UINT32_MAX })

static inline bool jce_ui_doc_valid(JceUIDocHandle h) { return h.idx != UINT32_MAX; }

/* Load a UI document from a markup string.
   The document is not shown until jce_ui_doc_show() is called. */
JCE_API JceUIDocHandle jce_ui_doc_load(JceUIContext *ctx, const char *name,
                               const char *markup, uint32_t markup_len);

/* Load the supplied markup with an explicit logical source URL, without
 * rereading another file. Relative styles/images resolve from that URL through
 * the context's selected content source. source_url must normalize to a bounded
 * root-relative content address (e.g. ui/hud.rml); no network/host URL support.
 * Markup must be nonempty and <=4 MiB. Failure leaves existing documents alive.
 * The legacy doc_load name remains a label and keeps its previous semantics. */
JCE_API JceUIDocHandle jce_ui_doc_load_with_url(JceUIContext *ctx, const char *name,
    const char *markup, uint32_t markup_len, const char *source_url);

/* Load a UI document by logical path through the selected PAK/FS content source. */
JCE_API JceUIDocHandle jce_ui_doc_load_file(JceUIContext *ctx, const char *path);

/* Show / hide / close a document. */
JCE_API void jce_ui_doc_show(JceUIContext *ctx, JceUIDocHandle doc);
JCE_API void jce_ui_doc_hide(JceUIContext *ctx, JceUIDocHandle doc);
JCE_API void jce_ui_doc_close(JceUIContext *ctx, JceUIDocHandle doc);

/* ================================================================== */
/* Elements                                                            */
/* ================================================================== */

typedef struct { uint32_t idx; } JceUIElementHandle;
#define JCE_UI_ELEM_INVALID ((JceUIElementHandle){ UINT32_MAX })

static inline bool jce_ui_elem_valid(JceUIElementHandle h) { return h.idx != UINT32_MAX; }

typedef struct JceUIRect {
   float x;
   float y;
   float w;
   float h;
} JceUIRect;

/* Find an element by ID within a document. */
JCE_API JceUIElementHandle jce_ui_find_element(JceUIContext *ctx, JceUIDocHandle doc,
                                      const char *element_id);

/* Set / get the inner text of an element. */
JCE_API void        jce_ui_elem_set_text(JceUIContext *ctx, JceUIElementHandle elem,
                                 const char *text);
JCE_API const char *jce_ui_elem_get_text(JceUIContext *ctx, JceUIElementHandle elem);

/* Set a CSS property on an element. */
JCE_API void jce_ui_elem_set_property(JceUIContext *ctx, JceUIElementHandle elem,
                              const char *property, const char *value);

/* Get / set the current value of a form control (select, range, text, etc.).
   Returns "" when the element is not a form control or has no value. */
JCE_API const char *jce_ui_elem_get_value(JceUIContext *ctx, JceUIElementHandle elem);
JCE_API void jce_ui_elem_set_value(JceUIContext *ctx, JceUIElementHandle elem,
                           const char *value);

/* Get an HTML attribute from an element (e.g. "value", "checked").
   Returns "" if the attribute doesn't exist. The returned pointer
   is valid until the next call to jce_ui_elem_get_attribute. */
JCE_API const char *jce_ui_elem_get_attribute(JceUIContext *ctx, JceUIElementHandle elem,
                                      const char *attribute);

/* Set an HTML attribute on an element. */
JCE_API void jce_ui_elem_set_attribute(JceUIContext *ctx, JceUIElementHandle elem,
                               const char *attribute, const char *value);

/* Remove an HTML attribute from an element. */
JCE_API void jce_ui_elem_remove_attribute(JceUIContext *ctx, JceUIElementHandle elem,
                                  const char *attribute);

/* Replace the inner content of an element with the given RML markup. */
JCE_API void jce_ui_elem_set_inner_rml(JceUIContext *ctx, JceUIElementHandle elem,
                               const char *rml);

/* Query the final laid-out bounds of an element in UI pixel space. */
JCE_API bool jce_ui_elem_get_bounds(JceUIContext *ctx, JceUIElementHandle elem,
                            JceUIRect *out_rect);

/* Get a handle to the document's body (root) element. */
JCE_API JceUIElementHandle jce_ui_doc_get_body(JceUIContext *ctx, JceUIDocHandle doc);

/* ================================================================== */
/* Event callbacks                                                     */
/* ================================================================== */

typedef void (*jce_ui_event_fn)(JceUIElementHandle elem, const char *event_type,
                                void *userdata);

/**
 * Register an event listener on a UI element.
 *
 * LIFETIME CONTRACT (read carefully — violations cause use-after-free at
 * shutdown, observed historically as ACCESS_VIOLATION inside RmlUi's
 * Rml::EventDispatcher::DetachAllEvents):
 *
 *   - The callback `fn` and pointer `userdata` MUST remain valid until
 *     the owning UI context is destroyed via jce_ui_destroy(), or until
 *     the element itself is removed.
 *   - The UI backend does NOT copy `userdata` and does NOT take ownership
 *     of the pointed-to object.  Passing the address of a stack object
 *     or a soon-to-be-freed heap object will dangle.
 *   - There is currently no public unregister API.  Callers must keep
 *     listener-owned state alive at least until jce_ui_destroy() returns.
 *   - The backend keeps internal listener adapters alive across
 *     Rml::Shutdown(), so it is safe for `userdata` to outlive individual
 *     documents but it MUST outlive the JceUIContext.
 *
 * Returns false when the listener was NOT attached — invalid context or
 * element handle, NULL callback, or the wrapper allocation failed.  Worth
 * checking on batch wiring: panels attach a dozen listeners in a row, and a
 * single miss leaves exactly one control inert while everything around it
 * works, which reads as a UI/layout bug rather than a failed attach. */
JCE_API bool jce_ui_elem_on(JceUIContext *ctx, JceUIElementHandle elem,
                            const char *event_type, jce_ui_event_fn fn,
                            void *userdata);

/* ================================================================== */
/* Per-frame update & render                                           */
/* ================================================================== */

/* Route input events to the UI.  Call before jce_ui_update(). */
JCE_API void jce_ui_process_input(JceUIContext *ctx, const JceInput *input);

/* Route mouse/pointer input only. Use when keyboard navigation is handled
   explicitly by the game or panel logic. */
JCE_API void jce_ui_process_pointer_input(JceUIContext *ctx, const JceInput *input);

/* Viewport-local primary pointer for embedded Game Views; coordinates are in
 * the document's pixel coordinate system. Does not take a JceInput owner. */
JCE_API void jce_ui_process_pointer_state(JceUIContext *ctx, float x, float y,
                                          bool down, bool valid);

/* Update document layout and animations. */
JCE_API void jce_ui_update(JceUIContext *ctx, float dt);

/* Render all visible documents.  Call during the render phase. */
JCE_API void jce_ui_render(JceUIContext *ctx);
/* Render to an already-configured bgfx overlay view (top-left orthographic,
 * framebuffer and extent set by the host). For Editor Game View FBO parity. */
JCE_API void jce_ui_render_view(JceUIContext *ctx, uint16_t view_id);

/* Handle viewport resize. */
JCE_API void jce_ui_resize(JceUIContext *ctx, uint32_t width, uint32_t height);

/* Set the DPI scale factor for the UI system.
   All document sizes and coordinates will be multiplied by this value.
   Typically obtained from jce_window_get_dpi_scale().
   Default: 1.0.  Call before jce_ui_update() when the scale changes. */
JCE_API void jce_ui_set_dpi_scale(JceUIContext *ctx, float dpi_scale);

/* Get the current DPI scale factor. */
JCE_API float jce_ui_get_dpi_scale(const JceUIContext *ctx);

JCE_EXTERN_C_END

#endif /* JCE_UI_H */
