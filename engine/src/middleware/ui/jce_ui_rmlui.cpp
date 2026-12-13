/*
 * jce_ui_rmlui.cpp  RmlUi backend implementation for the JCE UI system.
 *
 * Implements the extern "C" bridge declared in jce_ui_backend.h by
 * delegating to RmlUi's Core API.
 *
 * Provides:
 *   - bgfx RenderInterface (transient buffer geometry on JCE_VIEW_UI)
 *   - PAK FileInterface (load RML/RCSS from archive)
 *   - Font loading via Rml::LoadFontFace
 *   - Input forwarding from JceInput → Rml::Context
 */

#include <jce/os/core/jce_log.h>
#include <jce/os/core/jce_filesystem.h>
#include <jce/os/platform/jce_host_font.h>
#include "jce_rml_font_bytes.h"
#include <jce/resource/jce_pak_loader.h>
#include <jce/os/platform/jce_input.h>
#include <jce/renderer/jce_texture.h>
#include <jce/renderer/jce_views.h>

#include "jce_ui_backend.h"
#include "jce_ui_content.h"
#include "os/core/jce_memory.h"
#include "renderer/jce_renderer_internal.h"

#include <bgfx/c99/bgfx.h>
#include <RmlUi/Core.h>

extern "C" {
#include <jce/os/core/jce_alloc.h>
#include "os/core/jce_trace_scope_internal.h"
}

#include <cstring>
#include <new>
#include <string>
#include <unordered_map>
#include <vector>

#define LOG_TAG "ui.rml"

namespace {
template <typename T, typename... Args>
T *jce_cxx_new(Args &&...args)
{
    void *raw = jce_malloc(sizeof(T));
    if (!raw) return nullptr;
    return new (raw) T(static_cast<Args &&>(args)...);
}

template <typename T>
void jce_cxx_delete(T *ptr)
{
    if (!ptr) return;
    ptr->~T();
    jce_free(ptr);
}
} /* namespace */

/* ================================================================== */
/* Vertex layout matching engine's PosColorTexVertex                   */
/* ================================================================== */

struct RmlBgfxVertex {
    float    x, y, z;
    uint32_t abgr;
    float    u, v;
};

/* Heap-allocated storage backing a compiled-geometry handle. RmlUi 6.x moved
   geometry to the compiled model (CompileGeometry/RenderGeometry/ReleaseGeometry),
   so we keep a private COPY of the vertices/indices and rebuild bgfx transient
   buffers from it each time RenderGeometry is called. */
struct JceRmlCompiledGeometry {
    std::vector<Rml::Vertex> vertices;
    std::vector<int>         indices;
};

/* RmlUi 6.x switched vertex colours to premultiplied alpha
   (Rml::ColourbPremultiplied). The RGBA byte layout is unchanged. */
static inline uint32_t rml_colour_to_abgr(const Rml::ColourbPremultiplied &c)
{
    return ((uint32_t)c.alpha << 24) | ((uint32_t)c.blue << 16)
         | ((uint32_t)c.green << 8)  |  (uint32_t)c.red;
}

/* ================================================================== */
/* System interface                                                    */
/* ================================================================== */

class JceRmlSystemInterface : public Rml::SystemInterface {
public:
    double GetElapsedTime() override { return elapsed_time_; }

    bool LogMessage(Rml::Log::Type type, const Rml::String &message) override
    {
        switch (type) {
        case Rml::Log::LT_ERROR:
        case Rml::Log::LT_ASSERT:
            LOG_ERROR(LOG_TAG, "%s", message.c_str());
            break;
        case Rml::Log::LT_WARNING:
            LOG_WARN(LOG_TAG, "%s", message.c_str());
            break;
        case Rml::Log::LT_INFO:
            LOG_INFO(LOG_TAG, "%s", message.c_str());
            break;
        default:
            LOG_TRACE(LOG_TAG, "%s", message.c_str());
            break;
        }
        return true;
    }

    void AccumulateTime(double dt) { elapsed_time_ += dt; }

private:
    double elapsed_time_ = 0.0;
};

/* ================================================================== */
/* File interface (PAK archive)                                        */
/* ================================================================== */

class JceRmlFileInterface : public Rml::FileInterface {
public:
    JceRmlFileInterface(JcePakArchive *pak, const JceUIContentSource *content)
        : pak_(pak), content_(content) {}
    ~JceRmlFileInterface() override
    {
        for (auto *file : files_) { JCE_FREE(file->data); jce_cxx_delete(file); }
    }

    Rml::FileHandle Open(const Rml::String &path) override
    {
        if (jce_ui_content_bound(content_)) {
            if (files_.size() >= 128u) return 0;
            void *data = nullptr; uint64_t bytes = 0;
            const size_t dot = path.find_last_of('.');
            const std::string extension = dot == std::string::npos ? "" : path.substr(dot);
            const uint64_t limit = extension == ".ttf" || extension == ".otf" || extension == ".ttc"
                ? JCE_UI_CONTENT_FONT_BYTES : JCE_UI_CONTENT_DOCUMENT_BYTES;
            const auto result = jce_ui_content_read(content_, path.c_str(), limit, &data, &bytes);
            if (result != JCE_FS_PAK_READ_OK) {
                LOG_WARN(LOG_TAG, "content file refused result=%d policy=%u path=%s",
                         (int)result, content_->policy, path.c_str());
                return 0;
            }
            auto *file = jce_cxx_new<FileState>();
            if (!file) { jce_fs_buffer_free(data); return 0; }
            file->data = (uint8_t *)data; file->size = (size_t)bytes;
            try { files_.push_back(file); }
            catch (const std::bad_alloc &) { jce_fs_buffer_free(data); jce_cxx_delete(file); return 0; }
            return reinterpret_cast<Rml::FileHandle>(file);
        }
        if (!pak_) return 0;

        const JcePakAsset *asset = jce_pak_find(pak_, path.c_str());
        if (!asset) {
            LOG_WARN(LOG_TAG, "file not found in PAK: %s", path.c_str());
            return 0;
        }

        auto *f = jce_cxx_new<FileState>();
        if (!f) return 0;

        f->size = (size_t)asset->original_size;
        f->data = (uint8_t *)JCE_MALLOC(f->size);
        if (!f->data) {
            jce_cxx_delete(f);
            return 0;
        }

        size_t decompressed = jce_pak_decompress(asset, f->data, f->size);
        if (decompressed == 0) {
            LOG_ERROR(LOG_TAG, "jce_pak_decompress failed: %s", path.c_str());
            JCE_FREE(f->data);
            jce_cxx_delete(f);
            return 0;
        }

        f->pos = 0;
        try { files_.push_back(f); }
        catch (const std::bad_alloc &) { JCE_FREE(f->data); jce_cxx_delete(f); return 0; }
        return reinterpret_cast<Rml::FileHandle>(f);
    }

    void Close(Rml::FileHandle file) override
    {
        auto *f = reinterpret_cast<FileState *>(file);
        for (auto it = files_.begin(); it != files_.end(); ++it) {
            if (*it != f) continue;
            JCE_FREE(f->data);
            jce_cxx_delete(f);
            files_.erase(it);
            return;
        }
    }

    size_t Read(void *buffer, size_t size, Rml::FileHandle file) override
    {
        auto *f = reinterpret_cast<FileState *>(file);
        if (!f) return 0;

        size_t remaining = f->size - f->pos;
        size_t to_read = size < remaining ? size : remaining;
        memcpy(buffer, f->data + f->pos, to_read);
        f->pos += to_read;
        return to_read;
    }

    bool Seek(Rml::FileHandle file, long offset, int origin) override
    {
        auto *f = reinterpret_cast<FileState *>(file);
        if (!f) return false;

        long new_pos = 0;
        switch (origin) {
        case SEEK_SET: new_pos = offset; break;
        case SEEK_CUR: new_pos = (long)f->pos + offset; break;
        case SEEK_END: new_pos = (long)f->size + offset; break;
        default:       return false;
        }

        if (new_pos < 0 || (size_t)new_pos > f->size) return false;
        f->pos = (size_t)new_pos;
        return true;
    }

    size_t Tell(Rml::FileHandle file) override
    {
        auto *f = reinterpret_cast<FileState *>(file);
        return f ? f->pos : 0;
    }

    size_t Length(Rml::FileHandle file) override
    {
        auto *f = reinterpret_cast<FileState *>(file);
        return f ? f->size : 0;
    }

private:
    JcePakArchive *pak_;
    const JceUIContentSource *content_;

    struct FileState {
        uint8_t *data = nullptr;
        size_t   size = 0;
        size_t   pos  = 0;
    };
    std::vector<FileState *> files_;
};

/* ================================================================== */
/* Render interface (bgfx)                                             */
/* ================================================================== */

class JceRmlRenderInterface : public Rml::RenderInterface {
public:
    explicit JceRmlRenderInterface(JceRenderer *renderer)
        : renderer_(renderer) {}

    ~JceRmlRenderInterface() override
    {
        for (auto tex : generated_textures_)
            jce_texture_destroy(tex);
    }

    /* ── Compiled geometry (RmlUi 6.x) ─────────────────────────────── */

    Rml::CompiledGeometryHandle CompileGeometry(
        Rml::Span<const Rml::Vertex> vertices,
        Rml::Span<const int> indices) override
    {
        auto *geo = jce_cxx_new<JceRmlCompiledGeometry>();
        if (!geo) return 0;
        /* Store a COPY: the spans are only valid for the duration of the call. */
        try {
            geo->vertices.assign(vertices.data(), vertices.data() + vertices.size());
            geo->indices.assign(indices.data(), indices.data() + indices.size());
        } catch (const std::bad_alloc &) {
            jce_cxx_delete(geo);
            return 0;
        }
        jce_trace_counter(JCE_TRACE_CATEGORY_RENDER, "ui.rml.geometry.compile", (int64_t)vertices.size());
        return reinterpret_cast<Rml::CompiledGeometryHandle>(geo);
    }

    void RenderGeometry(Rml::CompiledGeometryHandle geometry,
                        Rml::Vector2f translation,
                        Rml::TextureHandle texture) override
    {
        auto *geo = reinterpret_cast<JceRmlCompiledGeometry *>(geometry);
        if (!renderer_ || !geo) return;

        const int num_vertices = (int)geo->vertices.size();
        const int num_indices  = (int)geo->indices.size();
        if (num_vertices <= 0 || num_indices <= 0) return;

        const Rml::Vertex *vertices = geo->vertices.data();
        const int         *indices  = geo->indices.data();

        const bool textured = (texture != 0);
        JceTexture tex_handle = {UINT16_MAX};
        if (textured && !decode_texture_handle(texture, tex_handle)) return;
        const bgfx_vertex_layout_t *layout = textured
            ? jce_renderer_get_layout_textured(renderer_)
            : jce_renderer_get_layout(renderer_);
        bgfx_program_handle_t prog = textured
            ? jce_renderer_get_program_textured(renderer_)
            : jce_renderer_get_program(renderer_);

        if (!layout || prog.idx == UINT16_MAX) {
            LOG_WARN(LOG_TAG, "RenderGeometry: no layout/prog (tex=%d)", (int)textured);
            return;
        }

        bgfx_transient_vertex_buffer_t tvb;
        bgfx_transient_index_buffer_t  tib;

        if (!bgfx_alloc_transient_buffers(&tvb, layout,
                (uint32_t)num_vertices, &tib,
                (uint32_t)num_indices, false))
            return;

        /* Copy vertices, converting Rml layout → engine layout. */
        if (textured) {
            auto *dst = reinterpret_cast<RmlBgfxVertex *>(tvb.data);
            for (int i = 0; i < num_vertices; i++) {
                dst[i].x    = vertices[i].position.x + translation.x;
                dst[i].y    = vertices[i].position.y + translation.y;
                dst[i].z    = 0.0f;
                dst[i].abgr = rml_colour_to_abgr(vertices[i].colour);
                dst[i].u    = vertices[i].tex_coord.x;
                dst[i].v    = vertices[i].tex_coord.y;
            }
        } else {
            /* Color-only vertex: {float x,y,z; uint32_t abgr} */
            struct PosColor { float x, y, z; uint32_t abgr; };
            auto *dst = reinterpret_cast<PosColor *>(tvb.data);
            for (int i = 0; i < num_vertices; i++) {
                dst[i].x    = vertices[i].position.x + translation.x;
                dst[i].y    = vertices[i].position.y + translation.y;
                dst[i].z    = 0.0f;
                dst[i].abgr = rml_colour_to_abgr(vertices[i].colour);
            }
        }

        /* Copy indices (RmlUi uses int, bgfx uses uint16_t). */
        auto *idx = reinterpret_cast<uint16_t *>(tib.data);
        for (int i = 0; i < num_indices; i++)
            idx[i] = (uint16_t)indices[i];

        bgfx_set_transient_vertex_buffer(0, &tvb, 0, (uint32_t)num_vertices);
        bgfx_set_transient_index_buffer(&tib, 0, (uint32_t)num_indices);

        if (textured) {
            bgfx_texture_handle_t bgfx_tex = { tex_handle.idx };
            JceUniformHandle uh = jce_renderer_get_tex_uniform(renderer_);
            bgfx_uniform_handle_t sampler = { uh.idx };
            bgfx_set_texture(0, sampler, bgfx_tex, UINT32_MAX);
        }

        /* RmlUi 6.x vertex colours are premultiplied alpha, so blend with
           (ONE, INV_SRC_ALPHA) instead of straight alpha. Fully transparent
           font-atlas texels then contribute nothing rather than solid white. */
        uint64_t state = BGFX_STATE_WRITE_RGB | BGFX_STATE_WRITE_A
                       | BGFX_STATE_BLEND_FUNC(BGFX_STATE_BLEND_ONE,
                                               BGFX_STATE_BLEND_INV_SRC_ALPHA);

        if (scissor_enabled_)
            bgfx_set_scissor(scissor_x_, scissor_y_,
                             scissor_w_, scissor_h_);

        bgfx_set_state(state, 0);
        bgfx_submit(view_id_, prog, 0, BGFX_DISCARD_ALL);
    }

    void ReleaseGeometry(Rml::CompiledGeometryHandle geometry) override
    {
        auto *geo = reinterpret_cast<JceRmlCompiledGeometry *>(geometry);
        jce_cxx_delete(geo);
    }

    /* ── Scissor ──────────────────────────────────────────────────── */

    void EnableScissorRegion(bool enable) override
    {
        scissor_enabled_ = enable;
    }

    void SetScissorRegion(Rml::Rectanglei region) override
    {
        const int x      = region.Left();
        const int y      = region.Top();
        const int width  = region.Width();
        const int height = region.Height();
        scissor_x_ = (uint16_t)(x > 0 ? x : 0);
        scissor_y_ = (uint16_t)(y > 0 ? y : 0);
        scissor_w_ = (uint16_t)(width  > 0 ? width  : 0);
        scissor_h_ = (uint16_t)(height > 0 ? height : 0);
    }

    /* ── Textures ─────────────────────────────────────────────────── */

    Rml::TextureHandle LoadTexture(Rml::Vector2i &texture_dimensions,
                                   const Rml::String &source) override
    {
        /* RmlUI calls this for <img src="..."> in documents.
           We load from PAK via the engine's texture loader.
           RmlUi 6.x returns the handle (0 on failure) rather than an out-param. */
        JceTexture tex = {UINT16_MAX};
        if (jce_ui_content_bound(content_)) {
            void *data = nullptr; uint64_t bytes = 0;
            const auto result = jce_ui_content_read(content_, source.c_str(),
                JCE_UI_CONTENT_IMAGE_BYTES, &data, &bytes);
            if (result != JCE_FS_PAK_READ_OK) {
                LOG_WARN(LOG_TAG, "content image refused result=%d policy=%u path=%s",
                         (int)result, content_->policy, source.c_str());
                return 0;
            }
            JceTextureCpu *cpu = jce_texture_decode_cpu_mem_bounded(data, (size_t)bytes,
                JCE_TEX_CLAMP, JCE_UI_CONTENT_IMAGE_DIMENSION, JCE_UI_CONTENT_IMAGE_PIXELS);
            jce_fs_buffer_free(data);
            tex = jce_texture_upload_cpu(cpu);
        } else {
            if (!pak_) return 0;
            tex = jce_texture_load(pak_, source.c_str());
        }
        if (!jce_texture_valid(tex)) {
            LOG_WARN(LOG_TAG, "LoadTexture failed: %s", source.c_str());
            return 0;
        }

        uint32_t w = 0, h = 0;
        jce_texture_get_size(tex, &w, &h);
        texture_dimensions = Rml::Vector2i((int)w, (int)h);

        try { generated_textures_.push_back(tex); }
        catch (const std::bad_alloc &) { jce_texture_destroy(tex); return 0; }
        return encode_texture_handle(tex);
    }

    Rml::TextureHandle GenerateTexture(Rml::Span<const Rml::byte> source,
                                       Rml::Vector2i source_dimensions) override
    {
          /* RmlUi generated textures are premultiplied RGBA. bgfx uses linear
              filtering by default when the point-sampler flags are omitted,
              which keeps UI text from looking blocky at non-integer scale.
              RmlUi 6.x passes the pixels as a Span and returns the handle. */
        if (!source.data() || source.empty()
            || source_dimensions.x <= 0 || source_dimensions.y <= 0)
            return 0;

        const uint32_t width = (uint32_t)source_dimensions.x;
        const uint32_t height = (uint32_t)source_dimensions.y;
        LOG_INFO(LOG_TAG, "GenerateTexture %ux%u", width, height);
        const bgfx_memory_t *mem = bgfx_alloc(width * height * 4);
        if (!mem) { LOG_ERROR(LOG_TAG, "bgfx_alloc failed for %ux%u", width, height); return 0; }
        memcpy(mem->data, source.data(), width * height * 4);

        bgfx_texture_handle_t handle = bgfx_create_texture_2d(
            (uint16_t)width, (uint16_t)height,
            false, 1,
            BGFX_TEXTURE_FORMAT_RGBA8,
            BGFX_TEXTURE_NONE
                | BGFX_SAMPLER_U_CLAMP
                | BGFX_SAMPLER_V_CLAMP,
            mem, 0);

        if (handle.idx == UINT16_MAX)
            return 0;

        JceTexture tex;
        tex.idx = handle.idx;
        if (!jce_texture_valid(tex)) return 0;

        try { generated_textures_.push_back(tex); }
        catch (const std::bad_alloc &) { jce_texture_destroy(tex); return 0; }
        jce_trace_counter(JCE_TRACE_CATEGORY_RENDER, "ui.rml.texture.generated", (int64_t)width * height);
        return encode_texture_handle(tex);
    }

    void ReleaseTexture(Rml::TextureHandle texture) override
    {
        JceTexture tex = {UINT16_MAX};
        if (!decode_texture_handle(texture, tex)) return;
        for (auto it = generated_textures_.begin();
             it != generated_textures_.end(); ++it) {
            if (it->idx == tex.idx) {
                jce_texture_destroy(*it);
                generated_textures_.erase(it);
                return;
            }
        }
    }

    void SetPak(JcePakArchive *pak) { pak_ = pak; }
    void SetContent(const JceUIContentSource *content) { content_ = content; }
    void SetView(uint16_t view_id) { view_id_ = view_id; }

private:
    /* Rml reserves zero for no texture; bgfx index zero is a valid resource.
     * Internal ownership keeps the real index. Only the Rml boundary is encoded. */
    static Rml::TextureHandle encode_texture_handle(JceTexture tex)
    {
        return static_cast<Rml::TextureHandle>(tex.idx) + 1u;
    }
    static bool decode_texture_handle(Rml::TextureHandle texture, JceTexture &tex)
    {
        if (!texture || texture > static_cast<Rml::TextureHandle>(UINT16_MAX)) return false;
        tex.idx = static_cast<uint16_t>(texture - 1u);
        return true;
    }

    JceRenderer *renderer_ = nullptr;
    uint16_t view_id_ = JCE_VIEW_UI;
    JcePakArchive  *pak_      = nullptr;
    const JceUIContentSource *content_ = nullptr;

    bool     scissor_enabled_ = false;
    uint16_t scissor_x_ = 0, scissor_y_ = 0;
    uint16_t scissor_w_ = 0, scissor_h_ = 0;

    std::vector<JceTexture> generated_textures_;
};

/* ================================================================== */
/* Event listener adapter                                              */
/* ================================================================== */

class JceRmlEventAdapter : public Rml::EventListener {
public:
    JceRmlEventAdapter(uint32_t elem_idx, jce_rml_event_fn fn, void *ud)
        : elem_idx_(elem_idx), fn_(fn), ud_(ud) {}

    void ProcessEvent(Rml::Event &event) override
    {
        if (fn_) {
            fn_(elem_idx_, event.GetType().c_str(), ud_);
        }
    }

private:
    uint32_t         elem_idx_;
    jce_rml_event_fn fn_;
    void            *ud_;
};

/* ================================================================== */
/* Backend struct                                                      */
/* ================================================================== */

struct JceRmlBackend {
    JceRmlSystemInterface  *sys_interface    = nullptr;
    JceRmlRenderInterface  *render_interface = nullptr;
    JceRmlFileInterface    *file_interface   = nullptr;
    Rml::Context           *context          = nullptr;

    JceRenderer            *renderer         = nullptr;
    JcePakArchive             *pak              = nullptr;
    JceUIContentSource        content          = {};

    std::vector<Rml::ElementDocument *> documents;
    std::vector<Rml::Element *>         elements;

    /* Keeps event adapters alive for the lifetime of the backend. */
    std::vector<JceRmlEventAdapter *>   event_adapters;

    /* Font data buffers — must remain alive while RmlUI uses the fonts.
       RmlUI::LoadFontFace(data,...) does NOT copy the data. */
    JceRmlFontBytes                    font_data_buffers = {};
    bool default_font_loaded = false;
    bool default_cjk_loaded = false;

    /* Temporary storage so elem_get_text can return a stable c_str(). */
    std::string                         temp_text;

    uint32_t width  = 0;
    bool pointer_down = false;
    uint32_t height = 0;
};

static bool rml_preload_default_fonts(JceRmlBackend *b);
static bool s_rml_backend_owned = false;

/* ================================================================== */
/* Lifecycle                                                           */
/* ================================================================== */

/* Reference height for dp scaling.  At 1080px the dp ratio is 1.0;
   smaller windows shrink, larger windows grow.  Clamped to [0.6, 4.0]. */
static float compute_dp_ratio(uint32_t h)
{
    float r = (float)h / 1080.0f;
    if (r < 0.6f)  r = 0.6f;
    if (r > 4.0f)  r = 4.0f;
    return r;
}

static JceRmlBackend *rml_create_context(uint32_t width, uint32_t height,
    JceRenderer *renderer, JcePakArchive *pak, const JceFileSystem *fs, uint32_t policy, const char *host_root)
{
    /* The bridge owns one fixed-name global Rml context. Reject a second
     * owner before replacing borrowed global interfaces/font resources. */
    if (s_rml_backend_owned) {
        LOG_ERROR(LOG_TAG, "backend phase=create_rejected reason=active_owner");
        return nullptr;
    }
    auto *b = jce_cxx_new<JceRmlBackend>();
    if (!b) {
        LOG_ERROR(LOG_TAG, "failed to allocate JceRmlBackend");
        return nullptr;
    }

    b->width    = width;
    b->height   = height;
    b->renderer = renderer;
    b->pak      = pak;
    if ((fs && !jce_ui_content_init(&b->content, fs, policy)) ||
        (host_root && !jce_ui_content_init_host_root(&b->content, host_root))) {
        LOG_WARN(LOG_TAG, "content source refused kind=%s",
                 host_root ? "host_root" : "filesystem");
        jce_cxx_delete(b); return nullptr;
    }

    b->sys_interface    = jce_cxx_new<JceRmlSystemInterface>();
    b->render_interface = jce_cxx_new<JceRmlRenderInterface>(renderer);
    b->file_interface   = jce_cxx_new<JceRmlFileInterface>(pak, &b->content);
    if (!b->sys_interface || !b->render_interface || !b->file_interface) {
        LOG_ERROR(LOG_TAG, "failed to allocate RmlUi interfaces");
        jce_cxx_delete(b->file_interface);
        jce_cxx_delete(b->render_interface);
        jce_cxx_delete(b->sys_interface);
        jce_cxx_delete(b);
        return nullptr;
    }
    b->render_interface->SetPak(pak);
    b->render_interface->SetContent(&b->content);

    Rml::SetSystemInterface(b->sys_interface);
    Rml::SetRenderInterface(b->render_interface);
    Rml::SetFileInterface(b->file_interface);

    if (!Rml::Initialise()) {
        LOG_ERROR(LOG_TAG, "Rml::Initialise() failed");
        Rml::SetSystemInterface(nullptr);
        Rml::SetRenderInterface(nullptr);
        Rml::SetFileInterface(nullptr);
        jce_cxx_delete(b->file_interface);
        jce_cxx_delete(b->render_interface);
        jce_cxx_delete(b->sys_interface);
        jce_cxx_delete(b);
        return nullptr;
    }

    b->context = Rml::CreateContext("jce_ui",
                                   Rml::Vector2i((int)width, (int)height));
    if (!b->context) {
        LOG_ERROR(LOG_TAG, "Rml::CreateContext() failed");
        Rml::Shutdown();
        Rml::SetSystemInterface(nullptr);
        Rml::SetRenderInterface(nullptr);
        Rml::SetFileInterface(nullptr);
        jce_cxx_delete(b->file_interface);
        jce_cxx_delete(b->render_interface);
        jce_cxx_delete(b->sys_interface);
        jce_cxx_delete(b);
        return nullptr;
    }

    s_rml_backend_owned = true;
    float dp = compute_dp_ratio(height);
    b->context->SetDensityIndependentPixelRatio(dp);
    b->default_font_loaded = rml_preload_default_fonts(b);

    LOG_SUCCESS(LOG_TAG, "RmlUi backend created (%ux%u, dp=%.2f)",
                width, height, dp);
    return b;
}

JceRmlBackend *jce_rml_create(uint32_t width, uint32_t height,
    JceRenderer *renderer, JcePakArchive *pak)
{
    return rml_create_context(width, height, renderer, pak, nullptr, 0, nullptr);
}
JceRmlBackend *jce_rml_create_with_fs(uint32_t width, uint32_t height,
    JceRenderer *renderer, JcePakArchive *pak, const JceFileSystem *fs, uint32_t policy)
{
    if (!fs) return nullptr;
    return rml_create_context(width, height, renderer, pak, fs, policy, nullptr);
}

JceRmlBackend *jce_rml_create_with_host_root(uint32_t width, uint32_t height,
    JceRenderer *renderer, JcePakArchive *pak, const char *absolute_asset_root)
{
    if (!absolute_asset_root) return nullptr;
    return rml_create_context(width, height, renderer, pak, nullptr, 0,
                              absolute_asset_root);
}

void jce_rml_destroy(JceRmlBackend *b)
{
    if (!b) return;

    /* CRITICAL: Rml::Shutdown() walks every document and dispatches
     * OnDetach() on each registered listener AND calls ReleaseTexture /
     * ReleaseGeometry through the render interface to free GPU resources.
     * The interfaces MUST remain set during Shutdown; clearing them first
     * causes a null-pointer virtual-call crash inside Rml::Shutdown().
     * Clear the global pointers AFTER Shutdown so they are not dangling
     * if the engine is ever restarted.
     * Also: keep JceRmlEventAdapter instances alive until AFTER Shutdown
     * returns so the dispatcher never dereferences freed memory. */
    Rml::Shutdown();

    Rml::SetSystemInterface(nullptr);
    Rml::SetRenderInterface(nullptr);
    Rml::SetFileInterface(nullptr);
    s_rml_backend_owned = false;

    for (auto *adapter : b->event_adapters)
        jce_cxx_delete(adapter);
    b->event_adapters.clear();

    /* Free font data buffers AFTER Rml::Shutdown (FreeType is done). */
    {
        JceTraceScope trace = jce_trace_scope_begin("ui.rml.font.release");
        jce_rml_font_bytes_clear(&b->font_data_buffers);
        jce_trace_scope_end(trace, JCE_TRACE_TASK_SUCCEEDED);
    }

    jce_cxx_delete(b->file_interface);
    jce_cxx_delete(b->render_interface);
    jce_cxx_delete(b->sys_interface);
    jce_cxx_delete(b);

    LOG_INFO(LOG_TAG, "RmlUi backend destroyed");
}

/* ================================================================== */
/* Documents                                                           */
/* ================================================================== */

static uint32_t rml_doc_load_memory(JceRmlBackend *b, const char *name,
    const char *markup, uint32_t len, const char *source_url)
{
    if (!b || !b->context || !markup) return UINT32_MAX;
    char canonical[JCE_UI_CONTENT_PATH_CAP];
    if (source_url && (!len || len > JCE_UI_CONTENT_DOCUMENT_BYTES ||
        !jce_ui_content_path(source_url, canonical))) return UINT32_MAX;
    Rml::ElementDocument *doc = nullptr;
    try {
        doc = source_url ?
            b->context->LoadDocumentFromMemory(std::string(markup, len), canonical) :
            b->context->LoadDocumentFromMemory(std::string(markup, len));
    } catch (const std::bad_alloc &) {
        return UINT32_MAX;
    }
    if (!doc) {
        LOG_ERROR(LOG_TAG, "LoadDocumentFromMemory failed for '%s'", name ? name : "<null>");
        return UINT32_MAX;
    }
    const uint32_t idx = (uint32_t)b->documents.size();
    try { b->documents.push_back(doc); }
    catch (const std::bad_alloc &) {
        b->context->UnloadDocument(doc);
        return UINT32_MAX;
    }
    LOG_INFO(LOG_TAG, "document '%s' loaded (idx=%u)", name ? name : "?", idx);
    return idx;
}
uint32_t jce_rml_doc_load(JceRmlBackend *b, const char *name,
    const char *markup, uint32_t len)
{
    return rml_doc_load_memory(b, name, markup, len, nullptr);
}
uint32_t jce_rml_doc_load_with_url(JceRmlBackend *b, const char *name,
    const char *markup, uint32_t len, const char *source_url)
{
    if (!source_url) return UINT32_MAX;
    return rml_doc_load_memory(b, name, markup, len, source_url);
}

uint32_t jce_rml_doc_load_file(JceRmlBackend *b, const char *path)
{
    if (!b || !b->context || !path) return UINT32_MAX;

    char canonical[JCE_UI_CONTENT_PATH_CAP];
    if (jce_ui_content_bound(&b->content)) {
        if (!jce_ui_content_path(path, canonical)) return UINT32_MAX;
        path = canonical;
    }
    Rml::ElementDocument *doc = b->context->LoadDocument(path);
    if (!doc) {
        LOG_ERROR(LOG_TAG, "LoadDocument failed for '%s'", path);
        return UINT32_MAX;
    }

    uint32_t idx = (uint32_t)b->documents.size();
    b->documents.push_back(doc);
    LOG_INFO(LOG_TAG, "document '%s' loaded (idx=%u)", path, idx);
    return idx;
}

void jce_rml_doc_show(JceRmlBackend *b, uint32_t doc_idx)
{
    if (!b || doc_idx >= (uint32_t)b->documents.size()) return;
    Rml::ElementDocument *doc = b->documents[doc_idx];
    if (doc) doc->Show();
}

void jce_rml_doc_hide(JceRmlBackend *b, uint32_t doc_idx)
{
    if (!b || doc_idx >= (uint32_t)b->documents.size()) return;
    Rml::ElementDocument *doc = b->documents[doc_idx];
    if (doc) doc->Hide();
}

void jce_rml_doc_close(JceRmlBackend *b, uint32_t doc_idx)
{
    if (!b || doc_idx >= (uint32_t)b->documents.size()) return;
    Rml::ElementDocument *doc = b->documents[doc_idx];
    if (doc) {
        doc->Close();
        b->documents[doc_idx] = nullptr;
    }
}

/* ================================================================== */
/* Elements                                                            */
/* ================================================================== */

uint32_t jce_rml_find_element(JceRmlBackend *b, uint32_t doc_idx,
                              const char *id)
{
    if (!b || !id || doc_idx >= (uint32_t)b->documents.size()) return UINT32_MAX;
    Rml::ElementDocument *doc = b->documents[doc_idx];
    if (!doc) return UINT32_MAX;

    Rml::Element *elem = doc->GetElementById(id);
    if (!elem) {
        /* Optional document controls may be absent; required owners validate. */
        LOG_DEBUG(LOG_TAG, "element '%s' not found in doc %u", id, doc_idx);
        return UINT32_MAX;
    }

    uint32_t idx = (uint32_t)b->elements.size();
    b->elements.push_back(elem);
    return idx;
}

void jce_rml_elem_set_text(JceRmlBackend *b, uint32_t elem_idx,
                           const char *text)
{
    if (!b || !text || elem_idx >= (uint32_t)b->elements.size()) return;
    Rml::Element *elem = b->elements[elem_idx];
    if (!elem) return;
    /* SetInnerRML parses markup; the text API must escape it. The separate
     * elem_set_inner_rml API is the explicitly trusted markup path. */
    std::string safe;
    for (const char *p = text; *p; ++p) {
        if (*p == '&') safe += "&amp;";
        else if (*p == '<') safe += "&lt;";
        else if (*p == '>') safe += "&gt;";
        else if (*p == '\n') safe += "<br/>";
        else safe += *p;
    }
    elem->SetInnerRML(safe);
}

const char *jce_rml_elem_get_text(JceRmlBackend *b, uint32_t elem_idx)
{
    if (!b || elem_idx >= (uint32_t)b->elements.size()) return "";
    Rml::Element *elem = b->elements[elem_idx];
    if (!elem) return "";

    b->temp_text = elem->GetInnerRML();
    return b->temp_text.c_str();
}

void jce_rml_elem_set_property(JceRmlBackend *b, uint32_t elem_idx,
                               const char *prop, const char *val)
{
    if (!b || !prop || !val || elem_idx >= (uint32_t)b->elements.size()) return;
    Rml::Element *elem = b->elements[elem_idx];
    if (elem) elem->SetProperty(prop, val);
}

const char *jce_rml_elem_get_value(JceRmlBackend *b, uint32_t elem_idx)
{
    if (!b || elem_idx >= (uint32_t)b->elements.size()) return "";
    Rml::Element *elem = b->elements[elem_idx];
    Rml::ElementFormControl *control = dynamic_cast<Rml::ElementFormControl *>(elem);
    if (!control) return "";

    b->temp_text = control->GetValue();
    return b->temp_text.c_str();
}

void jce_rml_elem_set_value(JceRmlBackend *b, uint32_t elem_idx,
                            const char *value)
{
    if (!b || !value || elem_idx >= (uint32_t)b->elements.size()) return;
    Rml::Element *elem = b->elements[elem_idx];
    Rml::ElementFormControl *control = dynamic_cast<Rml::ElementFormControl *>(elem);
    if (control) control->SetValue(value);
}

const char *jce_rml_elem_get_attribute(JceRmlBackend *b, uint32_t elem_idx,
                                       const char *attr)
{
    if (!b || !attr || elem_idx >= (uint32_t)b->elements.size()) return "";
    Rml::Element *elem = b->elements[elem_idx];
    if (!elem) return "";

    Rml::Variant *var = elem->GetAttribute(attr);
    if (!var) return "";

    b->temp_text = var->Get<Rml::String>();
    return b->temp_text.c_str();
}

void jce_rml_elem_set_attribute(JceRmlBackend *b, uint32_t elem_idx,
                                const char *attr, const char *val)
{
    if (!b || !attr || !val || elem_idx >= (uint32_t)b->elements.size()) return;
    Rml::Element *elem = b->elements[elem_idx];
    if (elem) elem->SetAttribute(attr, Rml::String(val));
}

void jce_rml_elem_remove_attribute(JceRmlBackend *b, uint32_t elem_idx,
                                   const char *attr)
{
    if (!b || !attr || elem_idx >= (uint32_t)b->elements.size()) return;
    Rml::Element *elem = b->elements[elem_idx];
    if (elem) elem->RemoveAttribute(attr);
}

void jce_rml_elem_set_inner_rml(JceRmlBackend *b, uint32_t elem_idx,
                                const char *rml)
{
    if (!b || !rml || elem_idx >= (uint32_t)b->elements.size()) return;
    Rml::Element *elem = b->elements[elem_idx];
    if (elem) elem->SetInnerRML(rml);
}

bool jce_rml_elem_get_bounds(JceRmlBackend *b, uint32_t elem_idx,
                             float *x, float *y, float *w, float *h)
{
    if (!b || elem_idx >= (uint32_t)b->elements.size()) return false;
    Rml::Element *elem = b->elements[elem_idx];
    if (!elem || !x || !y || !w || !h) return false;

    *x = elem->GetAbsoluteLeft();
    *y = elem->GetAbsoluteTop();
    *w = elem->GetOffsetWidth();
    *h = elem->GetOffsetHeight();
    return true;
}

uint32_t jce_rml_doc_get_body(JceRmlBackend *b, uint32_t doc_idx)
{
    if (!b || doc_idx >= (uint32_t)b->documents.size()) return UINT32_MAX;
    Rml::ElementDocument *doc = b->documents[doc_idx];
    if (!doc) return UINT32_MAX;

    Rml::Element *body = nullptr;
    const int child_count = doc->GetNumChildren(true);
    for (int i = 0; i < child_count; ++i) {
        Rml::Element *child = doc->GetChild(i);
        if (child && child->GetTagName() == "body") {
            body = child;
            break;
        }
    }
    if (!body)
        body = doc;

    uint32_t idx = (uint32_t)b->elements.size();
    b->elements.push_back(body);
    return idx;
}

/* ================================================================== */
/* Events                                                              */
/* ================================================================== */

void jce_rml_elem_on(JceRmlBackend *b, uint32_t elem_idx,
                     const char *evt, jce_rml_event_fn fn, void *ud)
{
    if (!b || !evt || !fn || elem_idx >= (uint32_t)b->elements.size()) return;
    Rml::Element *elem = b->elements[elem_idx];
    if (!elem) return;

    auto *adapter = jce_cxx_new<JceRmlEventAdapter>(elem_idx, fn, ud);
    if (!adapter) {
        LOG_ERROR(LOG_TAG, "failed to allocate event adapter");
        return;
    }

    b->event_adapters.push_back(adapter);
    elem->AddEventListener(evt, adapter);
}

/* ================================================================== */
/* Font loading                                                        */
/* ================================================================== */

/* Internal aliases decouple CSS from physical filenames/family metadata. */
static const char *RML_DEFAULT_LATIN = "JCE-UI";
static const char *RML_DEFAULT_CJK = "JCE-UI-CJK";
static const char *RML_DEFAULT_SYMBOLS = "JCE-UI-Symbols";
static const uint64_t RML_FONT_MAX_BYTES = 64u * 1024u * 1024u;

struct RmlFontAdmission {
    const char *family;
    bool fallback;
};
static bool rml_admit_font_span(const void *bytes, size_t size, void *user)
{
    const auto *request = static_cast<const RmlFontAdmission *>(user);
    JceTraceScope trace = jce_trace_scope_begin("ui.rml.font.admit");
    const bool accepted = Rml::LoadFontFace(
        Rml::Span<const Rml::byte>(reinterpret_cast<const Rml::byte *>(bytes), size),
        request->family, Rml::Style::FontStyle::Normal,
        Rml::Style::FontWeight::Normal, request->fallback);
    jce_trace_scope_end(trace, accepted ? JCE_TRACE_TASK_SUCCEEDED : JCE_TRACE_TASK_FAILED);
    return accepted;
}
static bool rml_retain_font(JceRmlBackend *b, void *data, size_t size,
                            const char *family, bool fallback,
                            JceRmlFontReleaseFn release, const char *source)
{
    RmlFontAdmission request = {family, fallback};
    const JceRmlFontBytesResult result = jce_rml_font_bytes_admit(
        &b->font_data_buffers, data, size, release, rml_admit_font_span, &request);
    if (result != JCE_RML_FONT_BYTES_OK) {
        LOG_WARN(LOG_TAG, "font phase=%s source=%s family=%s",
            result == JCE_RML_FONT_BYTES_REGISTRY_OOM ? "retention_oom" : "face_rejected", source, family);
        return false;
    }
    jce_trace_counter(JCE_TRACE_CATEGORY_CORE, "ui.rml.font.retained", (int64_t)b->font_data_buffers.count);
    LOG_INFO(LOG_TAG, "font phase=ready source=%s family=%s fallback=%d bytes=%zu retained=%zu",
             source, family, (int)fallback, size, b->font_data_buffers.count);
    return true;
}
static bool rml_load_pak_face(JceRmlBackend *b, const char *path,
                             const char *family, bool fallback, const char *source)
{
    JceTraceScope trace = jce_trace_scope_begin("ui.rml.font.load");
    bool loaded = false;
    if (jce_ui_content_bound(&b->content) && std::strcmp(source, "explicit_project") == 0) {
        void *data = nullptr; uint64_t bytes = 0;
        const auto result = jce_ui_content_read(&b->content, path, RML_FONT_MAX_BYTES, &data, &bytes);
        if (result == JCE_FS_PAK_READ_OK && bytes) {
            loaded = rml_retain_font(b, data, (size_t)bytes, family, fallback,
                                    jce_fs_buffer_free, b->content.host_root[0]
                                        ? "explicit_project_host" : "explicit_project_fs");
        } else {
            if (data) jce_fs_buffer_free(data);
            LOG_WARN(LOG_TAG, "font phase=content_refused result=%d path=%s", (int)result, path);
        }
        jce_trace_scope_end(trace, loaded ? JCE_TRACE_TASK_SUCCEEDED : JCE_TRACE_TASK_FAILED);
        return loaded;
    }
    do {
        const JcePakAsset *asset = b->pak ? jce_pak_find(b->pak, path) : nullptr;
        if (!asset || !asset->original_size || asset->original_size > RML_FONT_MAX_BYTES
            || asset->original_size > SIZE_MAX) {
            LOG_WARN(LOG_TAG, "font phase=pak_source_unavailable source=%s family=%s", source, family);
            break;
        }
        const size_t size = (size_t)asset->original_size;
        void *data = JCE_MALLOC(size);
        if (!data) { LOG_WARN(LOG_TAG, "font phase=source_oom source=%s family=%s", source, family); break; }
        if (jce_pak_decompress_ex(b->pak, asset, data, size) != size
            || !jce_pak_verify(asset, data, size)) {
            JCE_FREE(data);
            LOG_WARN(LOG_TAG, "font phase=pak_verify_failed source=%s family=%s", source, family);
            break;
        }
        loaded = rml_retain_font(b, data, size, family, fallback, jce_free, source);
    } while (false);
    jce_trace_scope_end(trace, loaded ? JCE_TRACE_TASK_SUCCEEDED : JCE_TRACE_TASK_FAILED);
    return loaded;
}
static bool rml_load_system_face(JceRmlBackend *b, JceHostFontRole role,
                                const char *family, bool fallback, const char *source)
{
    JceTraceScope trace = jce_trace_scope_begin("ui.rml.font.system");
    bool loaded = false;
    char path[2048];
    if (jce_host_default_font(role, path, sizeof path)) {
        uint64_t read = 0, total = 0;
        void *data = jce_fs_host_read_capped(path, RML_FONT_MAX_BYTES + 1, &read, &total);
        if (!data || !read || total > RML_FONT_MAX_BYTES || read != total) {
            jce_fs_buffer_free(data);
            LOG_WARN(LOG_TAG, "font phase=host_read_failed source=%s family=%s", source, family);
        } else loaded = rml_retain_font(b, data, (size_t)read, family, fallback,
                                        jce_fs_buffer_free, source);
    }
    jce_trace_scope_end(trace, loaded ? JCE_TRACE_TASK_SUCCEEDED : JCE_TRACE_TASK_FAILED);
    return loaded;
}
static bool rml_preload_default_fonts(JceRmlBackend *b)
{
    /* Keep installed roles first. A single stock face covers missing glyphs
     * when either installed CJK or Symbols cannot be admitted. */
    const bool latin = rml_load_system_face(b, JCE_HOST_FONT_UI_LATIN,
        RML_DEFAULT_LATIN, false, "system_latin")
        || rml_load_pak_face(b, "fonts/Aileron-Regular.ttf",
                            RML_DEFAULT_LATIN, false, "licensed_stock_latin");
    b->default_cjk_loaded = rml_load_system_face(b, JCE_HOST_FONT_UI_CJK,
        RML_DEFAULT_CJK, true, "system_cjk");
    const bool symbols = rml_load_system_face(b, JCE_HOST_FONT_UI_SYMBOLS,
        RML_DEFAULT_SYMBOLS, true, "system_symbols");
    const bool stock_fallback = (!b->default_cjk_loaded || !symbols) &&
        rml_load_pak_face(b, "fonts/JCE-CJK-Fallback.ttf",
            b->default_cjk_loaded ? RML_DEFAULT_SYMBOLS : RML_DEFAULT_CJK,
            true, "licensed_stock_cjk_symbols");
    b->default_cjk_loaded = b->default_cjk_loaded || stock_fallback;
    if (!latin) LOG_ERROR(LOG_TAG, "font phase=default_latin_unavailable owner=rml family=JCE-UI");
    if (!b->default_cjk_loaded)
        LOG_WARN(LOG_TAG, "font phase=default_cjk_unavailable owner=rml fallback=cjk_omitted");
    if (!symbols && !stock_fallback)
        LOG_WARN(LOG_TAG, "font phase=default_symbols_unavailable owner=rml fallback=symbols_omitted");
    /* Custom project faces may still be explicitly loaded into a context on
     * a locked-down host without stock/default fonts. Do not replace them. */
    return latin;
}
bool jce_rml_load_font(JceRmlBackend *b, const char *pak_path)
{
    if (!b || !pak_path || (!b->pak && !jce_ui_content_bound(&b->content))) return false;
    /* Keep the explicit project-family contract: filename stem, Normal,
     * not an automatically selected global fallback. */
    std::string path(pak_path);
    const size_t slash = path.find_last_of("/\\");
    const size_t begin = slash == std::string::npos ? 0 : slash + 1;
    size_t end = path.find_last_of('.');
    if (end == std::string::npos || end < begin) end = path.size();
    const std::string family = path.substr(begin, end - begin);
    if (family.empty()) return false;
    return rml_load_pak_face(b, pak_path, family.c_str(), false, "explicit_project");
}

/* ================================================================== */
/* Per-frame: input                                                    */
/* ================================================================== */

void jce_rml_process_pointer_input(JceRmlBackend *b, const JceInput *input)
{
    if (!b || !b->context || !input) return;

    /* Use the shared primary pointer without merging gameplay channels. */
    float mx = 0, my = 0;
    bool down = false;
    (void)jce_input_primary_pointer(input, (float)b->width, (float)b->height,
                                    &mx, &my, &down);
    try { b->context->ProcessMouseMove((int)mx, (int)my, 0); }
    catch (...) { LOG_ERROR(LOG_TAG, "ProcessMouseMove threw"); return; }

    /* Mouse buttons (left=0, right=1, middle=2). */
    for (int btn = 0; btn < 3; btn++) {
        if (btn == 0 ? down && !b->pointer_down :
                       jce_input_mouse_button_pressed(input, btn + 1)) {
            try { b->context->ProcessMouseButtonDown(btn, 0); }
            catch (...) { LOG_ERROR(LOG_TAG, "ProcessMouseButtonDown threw"); }
        }
        if (btn == 0 ? !down && b->pointer_down :
                       jce_input_mouse_button_released(input, btn + 1)) {
            try { b->context->ProcessMouseButtonUp(btn, 0); }
            catch (...) { LOG_ERROR(LOG_TAG, "ProcessMouseButtonUp threw"); }
        }
    }

    b->pointer_down = down;

    /* Mouse wheel. */
    float wheel = jce_input_mouse_wheel(input);
    if (wheel != 0.0f) {
        try { b->context->ProcessMouseWheel(-wheel, 0); }
        catch (...) { LOG_ERROR(LOG_TAG, "ProcessMouseWheel threw"); }
    }
}

void jce_rml_process_pointer_state(JceRmlBackend *b,
                                    float x, float y, bool down, bool valid)
{
    if (!b || !b->context) return;
    /* Invalid/off-panel pointers do not keep a stale hovered element, and
     * a release after leaving the panel must not click the old target. */
    if (!valid) {
        /* Move OUT before releasing: releasing at the last hovered element
         * can synthesize a click when the user actually released off panel. */
        try { b->context->ProcessMouseMove(-10000, -10000, 0); }
        catch (...) { LOG_ERROR(LOG_TAG, "viewport pointer leave threw"); }
        if (b->pointer_down) {
            try { b->context->ProcessMouseButtonUp(0, 0); }
            catch (...) { LOG_ERROR(LOG_TAG, "viewport pointer release threw"); }
        }
        b->pointer_down = false;
        return;
    }
    try {
        b->context->ProcessMouseMove((int)x, (int)y, 0);
        if (down && !b->pointer_down) b->context->ProcessMouseButtonDown(0, 0);
        if (!down && b->pointer_down) b->context->ProcessMouseButtonUp(0, 0);
        b->pointer_down = down;
    } catch (...) {
        LOG_ERROR(LOG_TAG, "viewport pointer dispatch threw");
    }
}

void jce_rml_process_input(JceRmlBackend *b, const JceInput *input)
{
    if (!b || !b->context || !input) return;

    jce_rml_process_pointer_input(b, input);

    /* Key presses for UI navigation. */
    struct KeyMap { JceKey jce; Rml::Input::KeyIdentifier rml; };
    static const KeyMap kmap[] = {
        { JCE_KEY_TAB,       Rml::Input::KI_TAB    },
        { JCE_KEY_RETURN,    Rml::Input::KI_RETURN  },
        { JCE_KEY_ESCAPE,    Rml::Input::KI_ESCAPE  },
        { JCE_KEY_BACKSPACE, Rml::Input::KI_BACK    },
        { JCE_KEY_DELETE,    Rml::Input::KI_DELETE   },
        { JCE_KEY_LEFT,      Rml::Input::KI_LEFT    },
        { JCE_KEY_RIGHT,     Rml::Input::KI_RIGHT   },
        { JCE_KEY_UP,        Rml::Input::KI_UP      },
        { JCE_KEY_DOWN,      Rml::Input::KI_DOWN    },
        { JCE_KEY_HOME,      Rml::Input::KI_HOME    },
        { JCE_KEY_END,       Rml::Input::KI_END     },
    };
    for (const auto &km : kmap) {
        if (jce_input_key_pressed(input, km.jce))
            b->context->ProcessKeyDown(km.rml, 0);
        if (jce_input_key_released(input, km.jce))
            b->context->ProcessKeyUp(km.rml, 0);
    }
}

/* ================================================================== */
/* Per-frame: update, render, resize                                   */
/* ================================================================== */

void jce_rml_update(JceRmlBackend *b, float dt)
{
    if (!b || !b->context) return;
    b->sys_interface->AccumulateTime((double)dt);
    try {
        b->context->Update();
    } catch (const std::exception &e) {
        LOG_ERROR(LOG_TAG, "Context::Update threw std::exception: %s", e.what());
        return;
    } catch (...) {
        LOG_ERROR(LOG_TAG, "Context::Update threw unknown exception");
        return;
    }
}

void jce_rml_render(JceRmlBackend *b)
{
    if (!b || !b->context) return;
    try {
        b->context->Render();
    } catch (const std::exception &e) {
        LOG_ERROR(LOG_TAG, "Context::Render threw std::exception: %s", e.what());
        return;
    } catch (...) {
        LOG_ERROR(LOG_TAG, "Context::Render threw unknown exception");
        return;
    }
}

void jce_rml_render_view(JceRmlBackend *b, uint16_t view_id)
{
    if (!b || !b->render_interface) return;
    b->render_interface->SetView(view_id);
    jce_rml_render(b);
    b->render_interface->SetView(JCE_VIEW_UI);
}

void jce_rml_resize(JceRmlBackend *b, uint32_t w, uint32_t h)
{
    if (!b || !b->context) return;
    b->width  = w;
    b->height = h;
    b->context->SetDimensions(Rml::Vector2i((int)w, (int)h));
    b->context->SetDensityIndependentPixelRatio(compute_dp_ratio(h));
}

void jce_rml_set_dp_ratio(JceRmlBackend *b, float dp_ratio)
{
    if (!b || !b->context || dp_ratio <= 0.0f) return;
    b->context->SetDensityIndependentPixelRatio(dp_ratio);
    LOG_DEBUG(LOG_TAG, "RmlUi dp-ratio set to %.2f", (double)dp_ratio);
}
