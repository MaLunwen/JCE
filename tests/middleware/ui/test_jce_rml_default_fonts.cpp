/* Exact bridge once + real RmlUi font/layout/atlas and bgfx Noop.
 * Resolver ports return only original licensed fixture bytes, not system font
 * copies. CJK role admission below does not certify CJK glyph coverage. */
#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include <doctest.h>
#ifndef JCE_RML_OWNER_SOURCE
#define JCE_RML_OWNER_SOURCE "middleware/ui/jce_ui_rmlui.cpp"
#endif
#include JCE_RML_OWNER_SOURCE
#include <jce/resource/jce_archive_writer.h>
#include <jce/middleware/ui/jce_ui.h>
#include <jce/os/core/jce_path.h>
#include <jce/os/core/jce_trace.h>
#include <jce/renderer/jce_renderer.h>
#include <cstdio>
#include <cmath>

static char test_font_path[1024];
static int latin_mode, cjk_mode, symbols_mode, latin_calls, cjk_calls, symbols_calls;
extern "C" bool jce_test_rml_host_default_font(JceHostFontRole role, char *out, size_t cap)
{
    const int mode = role == JCE_HOST_FONT_UI_LATIN ? (++latin_calls, latin_mode)
        : role == JCE_HOST_FONT_UI_CJK ? (++cjk_calls, cjk_mode)
        : role == JCE_HOST_FONT_UI_SYMBOLS ? (++symbols_calls, symbols_mode) : 0;
    if (!out || !cap) return false;
    out[0] = '\0';
    if (!mode || std::strlen(test_font_path) + 1 > cap) return false;
    std::memcpy(out, test_font_path, std::strlen(test_font_path) + 1);
    return true;
}

/* Rml clears contexts before NotifyShutdown, while core_data still exists.
 * Its GetNumContexts must not be queried after core_data.Shutdown. A real
 * borrowed plugin observes context destruction and the zero count in that
 * valid owner interval. NotifyShutdown unregisters the plugin automatically. */
struct RmlReleaseWitness final : Rml::Plugin {
    unsigned context_destroy_calls = 0, shutdown_calls = 0;
    int contexts_at_shutdown = -1;
    int GetEventClasses() override { return EVT_BASIC; }
    void OnContextDestroy(Rml::Context *) override { ++context_destroy_calls; }
    void OnShutdown() override
    {
        ++shutdown_calls;
        contexts_at_shutdown = Rml::GetNumContexts();
        std::fprintf(stderr, "[rml-font-fixture] phase=shutdown-witness contexts=%d context_destroy_calls=%u shutdown_calls=%u\n",
                     contexts_at_shutdown, context_destroy_calls, shutdown_calls);
        std::fflush(stderr);
    }
};

struct RmlFixture {
    JceRenderer *renderer = nullptr;
    JceRmlBackend *backend = nullptr;
    JceUIContext *ui = nullptr;
    JcePakArchive *pak = nullptr;
    JceArchiveWriter *writer = nullptr;
    void *font = nullptr, *blob = nullptr, *scratch = nullptr;
    uint64_t font_size = 0;
    char root[1024] = {};
    uint16_t baseline_textures = 0;
    bool trace_started = false;
    RmlReleaseWitness release_witness;
    void mark(const char *phase, unsigned value = 0) const
    {
        std::fprintf(stderr, "[rml-font-fixture] phase=%s value=%u root=%s\n", phase, value, root);
        std::fflush(stderr);
    }
    ~RmlFixture()
    {
        mark("cleanup:begin");
        if (ui) {
            jce_ui_destroy(ui);
            ui = nullptr;
        }
        if (backend) {
            mark("rml-destroy:begin");
            jce_rml_destroy(backend);
            backend = nullptr;
            mark("rml-destroy:end");
        }
        if (writer) jce_archive_writer_destroy(writer);
        if (pak) jce_pak_close(pak);
        jce_fs_buffer_free(font); jce_free(blob); jce_fs_buffer_free(scratch);
        if (renderer) {
            /* REQUIRE can unwind before close_and_check. Deliver pending Noop
             * resource commands before the actual renderer shutdown/join. */
            mark("cleanup-noop-delivery:begin");
            for (int i = 0; i < 6; ++i) frame();
            mark("cleanup-noop-delivery:end");
            mark("renderer-destroy:begin");
            jce_renderer_destroy(renderer);
            renderer = nullptr;
            mark("renderer-destroy:end");
        }
        if (trace_started) jce_trace_set_enabled(false);
        if (root[0]) {
            char normalized[1024] = {}, base[1024] = {};
            const bool safe = jce_path_normalize(normalized, sizeof normalized, root)
                && jce_path_normalize(base, sizeof base, JCE_RML_TEST_OUTPUT_BASE);
            const size_t n = std::strlen(base);
            if (safe && n && std::strncmp(normalized, base, n) == 0
                && normalized[n] == '/' && std::strncmp(normalized+n+1, "case", 4) == 0
                && !std::strchr(normalized+n+1, '/'))
                (void)jce_fs_host_remove_recursive(normalized);
        }
    }
    /* Headless JCE end_frame intentionally returns without rendering. This
     * backend integration fixture explicitly delivers its real Noop resource
     * commands; it does not clone a production loop or prove GPU completion. */
    void frame() { (void)bgfx_frame(false); }
    uint16_t textures()
    {
        mark("texture-sync:begin");
        for (int i = 0; i < 6; ++i) frame();
        JceGpuStats stats = {};
        REQUIRE(jce_renderer_get_gpu_stats(&stats));
        mark("texture-sync:end", (unsigned)stats.num_textures);
        return stats.num_textures;
    }
    void add(const char *name, const void *bytes, size_t size)
    { REQUIRE(jce_archive_writer_add(writer, name, bytes, size)); }
    void prepare(bool valid_stock, int latin, int cjk, int symbols = 0,
                 bool stock_cjk = false)
    {
        mark("prepare:begin");
        latin_mode = latin; cjk_mode = cjk; symbols_mode = symbols;
        latin_calls = cjk_calls = symbols_calls = 0;
        font = jce_fs_host_read_all(JCE_RML_TEST_STOCK_FONT, &font_size);
        REQUIRE(font); REQUIRE(font_size == 12676u);
        char desired[1024];
        REQUIRE(jce_path_is_absolute(JCE_RML_TEST_OUTPUT_BASE));
        REQUIRE(jce_fs_host_create_directory(JCE_RML_TEST_OUTPUT_BASE));
        REQUIRE(jce_path_join(desired, sizeof desired, JCE_RML_TEST_OUTPUT_BASE, "case"));
        REQUIRE(jce_fs_host_make_unique_path(desired, root, sizeof root));
        REQUIRE(jce_fs_host_create_directory(root));
        REQUIRE(jce_path_join(test_font_path, sizeof test_font_path, root, "source.ttf"));
        if (latin == 3) REQUIRE(jce_fs_host_write_all(test_font_path, "invalid font", 12));
        else if (latin != 2) REQUIRE(jce_fs_host_write_all(test_font_path, font, font_size));
        JceArchiveWriterConfig config = {}; config.emit_debug_paths = true;
        writer = jce_archive_writer_create(&config); REQUIRE(writer);
        if (valid_stock) add("fonts/Aileron-Regular.ttf", font, (size_t)font_size);
        else add("fonts/Aileron-Regular.ttf", "invalid font", 12);
        if (stock_cjk) add("fonts/JCE-CJK-Fallback.ttf", font, (size_t)font_size);
        add("fonts/ProjectFace.ttf", font, (size_t)font_size);
        add("fonts/BadFace.ttf", "invalid font", 12);
        add("fonts/JCE.ttf", "not an automatic default", 24);
        const char *documents[] = {"engine_debug_hud.rml", "engine_console_overlay.rml", "engine_settings.rml"};
        for (const char *leaf : documents) {
            char file[1024]; REQUIRE(jce_path_join(file, sizeof file, JCE_RML_TEST_STOCK_UI, leaf));
            uint64_t size = 0; scratch = jce_fs_host_read_all(file, &size); REQUIRE(scratch);
            REQUIRE(std::strstr(static_cast<const char *>(scratch), "font-family: \"JCE-UI\""));
            add(leaf, scratch, (size_t)size); jce_fs_buffer_free(scratch); scratch = nullptr;
        }
        size_t size = 0; REQUIRE(jce_archive_writer_finish(writer, &blob, &size));
        jce_archive_writer_destroy(writer); writer = nullptr;
        pak = jce_pak_open_owned(blob, size); REQUIRE(pak); blob = nullptr;
        mark("renderer-create:begin");
        renderer = jce_renderer_create_headless(); REQUIRE(renderer);
        mark("renderer-create:end");
        baseline_textures = textures();
        jce_trace_set_enabled(false); jce_trace_reset(); jce_trace_set_enabled(true); trace_started = true;
        mark("rml-create:begin");
        backend = jce_rml_create(640, 480, renderer, pak); REQUIRE(backend);
        Rml::RegisterPlugin(&release_witness);
        mark("rml-create:end");
    }
    bool has_face(const char *family)
    {
        auto *fonts = Rml::GetFontEngineInterface(); REQUIRE(fonts);
        /* Direct FontEngineInterface callers obey Rml's lowercase-family
         * contract; CSS normally performs this normalization before lookup. */
        const Rml::String normalized = Rml::StringUtilities::ToLower(family);
        return fonts->GetFontFaceHandle(normalized, Rml::Style::FontStyle::Normal,
            Rml::Style::FontWeight::Normal, 22) != 0;
    }
    void inspect_box(const char *role, Rml::Element *node)
    {
        if (!node) return;
        const auto dims = node->GetBox().GetSize(Rml::BoxArea::Border);
        std::fprintf(stderr, "[rml-font-fixture] phase=box-inspect role=%s tag=%s id=%s offset=%.3fx%.3f border=%.3fx%.3f boxes=%d children=%d\n",
            role, node->GetTagName().c_str(), node->GetId().c_str(),
            (double)node->GetOffsetWidth(), (double)node->GetOffsetHeight(),
            (double)dims.x, (double)dims.y, node->GetNumBoxes(), node->GetNumChildren());
        const char *properties[] = {"display", "position", "width", "height", "font-size", "white-space"};
        for (const char *name : properties) {
            const Rml::Property *property = node->GetProperty(name);
            const Rml::String value = property ? property->ToString() : "<none>";
            std::fprintf(stderr, "[rml-font-fixture] phase=property-inspect role=%s property=%s value=%s\n",
                role, name, value.c_str());
        }
        const int count = node->GetNumBoxes();
        for (int i = 0; i < count && i < 3; ++i) {
            Rml::Vector2f offset;
            const auto size = node->GetBox(i, offset).GetSize(Rml::BoxArea::Border);
            std::fprintf(stderr, "[rml-font-fixture] phase=fragment-inspect role=%s index=%d border=%.3fx%.3f offset=%.3f,%.3f\n",
                role, i, (double)size.x, (double)size.y, (double)offset.x, (double)offset.y);
        }
        std::fflush(stderr);
    }
    void show_text(const char *family)
    {
        mark("layout:begin");
        const Rml::String sample_text = "Wide WABC 0123";
        /* Rml documents have authored CSS, not browser body defaults. The
         * document must span its context; an auto-sized document containing
         * only an absolute child has no in-flow intrinsic width. This sizes
         * the viewport, never the font witness's measured content. */
        std::string markup = "<rml><head><style>body{width:100%;height:100%;font-family:\"" + std::string(family)
            + "\";font-size:22px;color:#ffffff;}#sample{display:inline-block;position:absolute;left:0px;top:0px;}"
            "</style></head><body><span id=\"sample\">" + sample_text + "</span></body></rml>";
        const uint32_t doc = jce_rml_doc_load(backend, "font-witness", markup.data(), (uint32_t)markup.size());
        REQUIRE(doc != UINT32_MAX); jce_rml_doc_show(backend, doc);
        jce_rml_update(backend, 0.0f); jce_rml_update(backend, 0.0f);
        const uint32_t element = jce_rml_find_element(backend, doc, "sample"); REQUIRE(element != UINT32_MAX);
        float x = 0, y = 0, w = 0, h = 0;
        REQUIRE(jce_rml_elem_get_bounds(backend, element, &x, &y, &w, &h));
        const auto context_dimensions = backend->context->GetDimensions();
        std::fprintf(stderr, "[rml-font-fixture] phase=context-inspect width=%d height=%d\n",
                     context_dimensions.x, context_dimensions.y);
        Rml::Element *diagnostic_sample = backend->elements[element];
        inspect_box("document", backend->documents[doc]);
        CHECK(backend->documents[doc]->GetOffsetWidth() == (float)context_dimensions.x);
        CHECK(backend->documents[doc]->GetOffsetHeight() == (float)context_dimensions.y);
        inspect_box("parent", diagnostic_sample->GetParentNode());
        inspect_box("sample", diagnostic_sample);
        if (diagnostic_sample->GetNumChildren() > 0)
            inspect_box("text-child", diagnostic_sample->GetChild(0));
        CHECK(w > 1.0f); CHECK(h > 1.0f);
        /* A single intrinsic inline-block has a measurable public border box;
         * a fragmented inline span need not. No authored fixed width hides a
         * missing face: compare layout to the real same-face font owner. */
        REQUIRE(element < backend->elements.size());
        Rml::Element *sample = backend->elements[element]; REQUIRE(sample);
        const Rml::FontFaceHandle face = sample->GetFontFaceHandle(); REQUIRE(face != 0);
        auto *fonts = Rml::GetFontEngineInterface(); REQUIRE(fonts);
        const auto &computed = sample->GetComputedValues();
        const Rml::TextShapingContext shaping{computed.language(), computed.direction(),
            computed.font_kerning(), computed.letter_spacing()};
        const int measured = fonts->GetStringWidth(face, Rml::StringView(sample_text), shaping);
        REQUIRE(measured > 1);
        /* Font metrics are integer pixels; layout coordinates can round. */
        CHECK(std::abs(w - (float)measured) <= 1.0f);
        std::fprintf(stderr, "[rml-font-fixture] phase=intrinsic-measure layout_width=%.3f font_width=%d height=%.3f\n",
                     (double)w, measured, (double)h);
        std::fflush(stderr);
        mark("layout:end");
        mark("atlas-render:begin");
        jce_rml_render(backend); frame();
        mark("atlas-render:end");
        JceTraceCursor cursor; jce_trace_cursor_init(&cursor);
        JceTraceEvent events[512]; const uint32_t n = jce_trace_read(&cursor, events, 512);
        bool geometry = false, atlas = false;
        for (uint32_t i = 0; i < n; ++i) {
            if (events[i].type != JCE_TRACE_EVENT_COUNTER || !events[i].value_u64) continue;
            geometry |= std::strcmp(events[i].name, "ui.rml.geometry.compile") == 0;
            atlas |= std::strcmp(events[i].name, "ui.rml.texture.generated") == 0;
        }
        CHECK(geometry); CHECK(atlas); CHECK(cursor.lost_events == 0);
        CHECK(textures() > baseline_textures);
    }
    void close_and_check()
    {
        const unsigned before_shutdown = release_witness.shutdown_calls;
        const unsigned before_context_destroy = release_witness.context_destroy_calls;
        mark("rml-destroy:begin");
        if (ui) {
            jce_ui_destroy(ui); ui = nullptr;
        } else {
            jce_rml_destroy(backend); backend = nullptr;
        }
        mark("rml-destroy:end");
        CHECK(release_witness.shutdown_calls == before_shutdown + 1);
        CHECK(release_witness.context_destroy_calls == before_context_destroy + 1);
        CHECK(release_witness.contexts_at_shutdown == 0);
        CHECK_FALSE(s_rml_backend_owned);
        CHECK(Rml::GetSystemInterface() == nullptr);
        CHECK(Rml::GetRenderInterface() == nullptr);
        CHECK(Rml::GetFileInterface() == nullptr);
        CHECK(Rml::GetFontEngineInterface() == nullptr);
        CHECK(textures() == baseline_textures);
        JceTraceStats stats; jce_trace_get_stats(&stats);
        CHECK(stats.active_work_items == 0); CHECK(jce_trace_task_current_id() == 0);
        mark("close-check:end");
    }
};
TEST_CASE("Rml default roles retain actual source bytes through font layout and Noop atlas")
{
    RmlFixture f; f.prepare(true, 1, 1, 1);
    CHECK(latin_calls == 1); CHECK(cjk_calls == 1); CHECK(symbols_calls == 1);
    REQUIRE(f.backend->default_font_loaded); CHECK(f.backend->default_cjk_loaded);
    CHECK(f.backend->font_data_buffers.count == 3);
    CHECK(f.has_face("JCE-UI")); CHECK(f.has_face("JCE-UI-CJK")); CHECK_FALSE(f.has_face("JCE"));
    CHECK(f.has_face("JCE-UI-Symbols"));
    REQUIRE(jce_fs_host_remove_file(test_font_path)); /* bytes already independently retained */
    f.show_text("JCE-UI"); f.show_text("JCE-UI-Symbols"); f.close_and_check();
}
TEST_CASE("Rml missing host roles consume licensed stock and all three default documents")
{
    RmlFixture f; f.prepare(true, 0, 0);
    CHECK(symbols_calls == 1); CHECK_FALSE(f.has_face("JCE-UI-Symbols"));
    REQUIRE(f.backend->default_font_loaded); CHECK_FALSE(f.backend->default_cjk_loaded);
    CHECK(f.backend->font_data_buffers.count == 1); CHECK(f.has_face("JCE-UI"));
    const char *documents[] = {"engine_debug_hud.rml", "engine_console_overlay.rml", "engine_settings.rml"};
    for (const char *path : documents) CHECK(jce_rml_doc_load_file(f.backend, path) != UINT32_MAX);
    f.show_text("JCE-UI"); f.close_and_check();
}
TEST_CASE("Rml rejected host face falls back without retaining rejected bytes")
{
    RmlFixture f; f.prepare(true, 3, 0);
    REQUIRE(f.backend->default_font_loaded);
    CHECK(f.backend->font_data_buffers.count == 1); CHECK(f.backend->font_data_buffers.bytes == f.font_size);
    f.show_text("JCE-UI"); f.close_and_check();
}
TEST_CASE("Rml missing CJK and symbols use one licensed stock fallback buffer")
{
    RmlFixture f; f.prepare(true, 0, 0, 0, true);
    CHECK(latin_calls == 1); CHECK(cjk_calls == 1); CHECK(symbols_calls == 1);
    REQUIRE(f.backend->default_font_loaded); REQUIRE(f.backend->default_cjk_loaded);
    CHECK(f.backend->font_data_buffers.count == 2);
    CHECK(f.has_face("JCE-UI-CJK"));
    f.show_text("JCE-UI-CJK"); f.close_and_check();
}
TEST_CASE("Rml explicit project face survives missing defaults and rejected project retry")
{
    RmlFixture f; f.prepare(false, 2, 0);
    CHECK_FALSE(f.backend->default_font_loaded); CHECK(f.backend->font_data_buffers.count == 0);
    CHECK_FALSE(jce_rml_load_font(f.backend, "fonts/BadFace.ttf"));
    CHECK(f.backend->font_data_buffers.count == 0);
    REQUIRE(jce_rml_load_font(f.backend, "fonts/ProjectFace.ttf"));
    CHECK(f.has_face("ProjectFace")); CHECK_FALSE(f.has_face("JCE-UI"));
    CHECK(f.backend->font_data_buffers.count == 1);
    f.show_text("ProjectFace"); f.close_and_check();
}
TEST_CASE("Rml duplicate owner rejection leaves first context alive and permits clean retry")
{
    RmlFixture f; f.prepare(true, 0, 0);
    CHECK(jce_rml_create(640, 480, f.renderer, f.pak) == nullptr);
    CHECK(Rml::GetNumContexts() == 1); f.show_text("JCE-UI"); f.close_and_check();
    jce_trace_set_enabled(false); jce_trace_reset(); jce_trace_set_enabled(true);
    f.backend = jce_rml_create(640, 480, f.renderer, f.pak); REQUIRE(f.backend);
    Rml::RegisterPlugin(&f.release_witness); /* prior Shutdown unregistered it */
    REQUIRE(f.backend->default_font_loaded); f.show_text("JCE-UI"); f.close_and_check();
}

/* Text-free markup makes one accepted image resource distinguishable from
 * generated font-atlas textures in actual Noop resource statistics. */
static const char host_markup[] =
    "<rml><head><link type=\"text/rcss\" href=\"hud.rcss\"/></head>"
    "<body><div id=\"styled\"></div><img id=\"map\" src=\"../images/map.png\"/></body></rml>";
static const uint8_t host_png[] = {137,80,78,71,13,10,26,10,0,0,0,13,73,72,68,82,
    0,0,0,2,0,0,0,2,8,6,0,0,0,114,182,13,36,0,0,0,18,73,68,65,84,120,156,
    99,248,207,192,240,31,12,129,52,24,0,0,73,200,9,247,249,171,182,13,
    0,0,0,0,73,69,78,68,174,66,96,130};
static void host_write(const char *root, const char *key, const void *data, size_t size)
{
    char path[1024];
    REQUIRE(jce_path_join(path, sizeof path, root, key));
    REQUIRE(jce_fs_host_write_all(path, data, size));
}
static void prepare_host_assets(RmlFixture &f, const char *leaf, unsigned width,
                               char out[1024])
{
    REQUIRE(jce_path_join(out, 1024, f.root, leaf));
    REQUIRE(jce_fs_host_create_directory(out));
    char path[1024];
    for (const char *directory : {"ui", "images"}) {
        REQUIRE(jce_path_join(path, sizeof path, out, directory));
        REQUIRE(jce_fs_host_create_directory(path));
    }
    char css[256];
    const int size = std::snprintf(css, sizeof css,
        "body{display:block;width:100%%;height:100%%;}#styled{display:block;width:%upx;height:19px;}img{display:block;}", width);
    REQUIRE(size > 0); REQUIRE((size_t)size < sizeof css);
    host_write(out, "ui/hud.rcss", css, (size_t)size);
    host_write(out, "ui/hud.rml", host_markup, sizeof host_markup - 1);
    host_write(out, "images/map.png", host_png, sizeof host_png);
}
/* The accepted external sheet must supply the actual authored properties;
 * a nonzero box alone could otherwise hide a missing resource route. Rml does
 * not install browser div defaults, so empty sized blocks author their display. */
static void check_host_style(RmlFixture &f, Rml::Element *node,
                             unsigned width, unsigned height)
{
    REQUIRE(node);
    f.inspect_box("host-authored-style", node);
    const Rml::Property *display = node->GetProperty("display");
    const Rml::Property *authored_width = node->GetProperty("width");
    const Rml::Property *authored_height = node->GetProperty("height");
    REQUIRE(display); REQUIRE(authored_width); REQUIRE(authored_height);
    CHECK(display->ToString() == "block");
    CHECK(authored_width->ToString() == std::to_string(width) + "px");
    CHECK(authored_height->ToString() == std::to_string(height) + "px");
}
static void check_backend_host_document(RmlFixture &f, unsigned styled_width)
{
    /* Natural image dimensions scale with dp-ratio; this fixture measures
     * authored source pixels at an explicit ratio, independent of viewport. */
    jce_rml_set_dp_ratio(f.backend, 1.0f);
    const uint16_t before = f.textures();
    const uint32_t doc = jce_rml_doc_load_file(f.backend, "ui/./hud.rml");
    REQUIRE(doc != UINT32_MAX);
    REQUIRE(doc < f.backend->documents.size());
    CHECK(f.backend->documents[doc]->GetSourceURL() == "ui/hud.rml");
    jce_rml_doc_show(f.backend, doc);
    for (int i = 0; i < 3; ++i) {
        jce_rml_update(f.backend, 0.0f);
        jce_rml_render(f.backend);
        f.frame();
    }
    const uint32_t styled = jce_rml_find_element(f.backend, doc, "styled");
    const uint32_t image = jce_rml_find_element(f.backend, doc, "map");
    REQUIRE(styled != UINT32_MAX); REQUIRE(image != UINT32_MAX);
    check_host_style(f, f.backend->elements[styled], styled_width, 19);
    float x = 0, y = 0, w = 0, h = 0;
    REQUIRE(jce_rml_elem_get_bounds(f.backend, styled, &x, &y, &w, &h));
    CHECK(w == (float)styled_width); CHECK(h == 19.0f);
    REQUIRE(jce_rml_elem_get_bounds(f.backend, image, &x, &y, &w, &h));
    CHECK(w == 2.0f); CHECK(h == 2.0f);
    /* Real CPU decode and Noop texture admission, never physical GPU pixels. */
    CHECK(f.textures() == before + 1);
}
struct UiFacadeAllocPort {
    jce_allocator_t base = jce_allocator_default();
    unsigned allocations = 0, releases = 0;
    bool fail = false;
    static void *allocate(size_t size, void *context)
    {
        auto &self = *static_cast<UiFacadeAllocPort *>(context);
        ++self.allocations;
        return self.fail ? nullptr : self.base.alloc(size, self.base.ctx);
    }
    static void *reallocate(void *data, size_t size, void *context)
    {
        auto &self = *static_cast<UiFacadeAllocPort *>(context);
        return self.fail ? nullptr : self.base.realloc(data, size, self.base.ctx);
    }
    static void release(void *data, void *context)
    {
        auto &self = *static_cast<UiFacadeAllocPort *>(context);
        ++self.releases;
        self.base.free(data, self.base.ctx);
    }
    jce_allocator_t allocator() { return {allocate, reallocate, release, this}; }
};
TEST_CASE("Rml bound host reads relative stylesheet and PNG and retires before another root")
{
    RmlFixture f; f.prepare(true, 1, 0); f.close_and_check();
    REQUIRE(jce_renderer_get_backend(f.renderer) == JCE_BACKEND_NOOP);
    char a[1024], b[1024], supplied[1024];
    prepare_host_assets(f, "assets-a", 37, a);
    prepare_host_assets(f, "assets-b", 61, b);
    const char escape_css[] = "#refused{width:99px;height:99px;}";
    host_write(f.root, "escape.rcss", escape_css, sizeof escape_css - 1);
    const char refused_markup[] =
        "<rml><head><style>body{display:block;width:100%;height:100%;}#refused{display:block;width:7px;height:9px;}</style>"
        "<link type=\"text/rcss\" href=\"../../escape.rcss\"/></head>"
        "<body><div id=\"refused\"></div></body></rml>";
    host_write(a, "ui/refused.rml", refused_markup, sizeof refused_markup - 1);
    host_write(b, "images/only-b.png", host_png, sizeof host_png);
    JceRmlBackend *refused_backend = jce_rml_create_with_host_root(640, 480,
        f.renderer, f.pak, "relative/root");
    const bool root_refused = refused_backend == nullptr;
    jce_rml_destroy(refused_backend);
    CHECK(root_refused);
    CHECK_FALSE(s_rml_backend_owned);
    std::memcpy(supplied, a, std::strlen(a) + 1);
    f.backend = jce_rml_create_with_host_root(640, 480, f.renderer, f.pak, supplied);
    REQUIRE(f.backend); Rml::RegisterPlugin(&f.release_witness);
    std::memcpy(supplied, b, std::strlen(b) + 1);
    check_backend_host_document(f, 37);
    const size_t retained = f.backend->font_data_buffers.count;
    /* The first file exists just outside assets-a; the second exists only in
     * the legacy PAK. Neither is a custom-font fallback for this bound root. */
    CHECK_FALSE(jce_rml_load_font(f.backend, "../source.ttf"));
    CHECK_FALSE(jce_rml_load_font(f.backend, "fonts/ProjectFace.ttf"));
    CHECK(f.backend->font_data_buffers.count == retained);
    CHECK(f.backend->file_interface->Open("../escape.rcss") == 0);
    const uint32_t refused_doc = jce_rml_doc_load_file(f.backend, "ui/refused.rml");
    REQUIRE(refused_doc != UINT32_MAX); jce_rml_doc_show(f.backend, refused_doc);
    jce_rml_update(f.backend, 0.0f); jce_rml_update(f.backend, 0.0f);
    const uint32_t refused = jce_rml_find_element(f.backend, refused_doc, "refused");
    REQUIRE(refused != UINT32_MAX);
    check_host_style(f, f.backend->elements[refused], 7, 9);
    float x = 0, y = 0, w = 0, h = 0;
    REQUIRE(jce_rml_elem_get_bounds(f.backend, refused, &x, &y, &w, &h));
    CHECK(w == 7.0f); CHECK(h == 9.0f);
    const uint16_t textures_before_missing = f.textures();
    Rml::Vector2i dimensions(-1, -1);
    const Rml::TextureHandle missing = f.backend->render_interface->LoadTexture(dimensions, "images/only-b.png");
    if (missing) f.backend->render_interface->ReleaseTexture(missing);
    CHECK(missing == 0); CHECK(dimensions == Rml::Vector2i(-1, -1));
    CHECK(f.textures() == textures_before_missing);
    f.close_and_check();
    f.backend = jce_rml_create_with_host_root(640, 480, f.renderer, f.pak, b);
    REQUIRE(f.backend); Rml::RegisterPlugin(&f.release_witness);
    check_backend_host_document(f, 61);
    f.close_and_check();
}
TEST_CASE("Public UI host-root facade refuses failed creation and recreates relative content")
{
    UiFacadeAllocPort allocator;
    RmlFixture f; f.prepare(true, 1, 0); f.close_and_check();
    REQUIRE(jce_renderer_get_backend(f.renderer) == JCE_BACKEND_NOOP);
    char a[1024], b[1024], supplied[1024];
    prepare_host_assets(f, "public-a", 43, a);
    prepare_host_assets(f, "public-b", 67, b);
    const JceUIContextDesc desc = {640, 480, f.renderer, f.pak};
    const jce_allocator_t observed = allocator.allocator();
    auto expect_refusal = [&](const char *root) {
        JceUIContext *refused = jce_ui_create_with_host_root(&desc, root, observed);
        const bool denied = refused == nullptr;
        jce_ui_destroy(refused);
        CHECK(denied);
    };
    expect_refusal(nullptr);
    CHECK(allocator.allocations == 0); CHECK(allocator.releases == 0);
    expect_refusal("relative/root");
    CHECK(allocator.allocations == 1); CHECK(allocator.releases == 1);
    CHECK_FALSE(s_rml_backend_owned);
    allocator.fail = true;
    expect_refusal(a);
    CHECK(allocator.allocations == 2); CHECK(allocator.releases == 1);
    CHECK_FALSE(s_rml_backend_owned);
    allocator.fail = false;
    for (unsigned cycle = 0; cycle < 2; ++cycle) {
        const char *selected = cycle ? b : a;
        const unsigned width = cycle ? 67 : 43;
        std::memcpy(supplied, selected, std::strlen(selected) + 1);
        f.ui = jce_ui_create_with_host_root(&desc, supplied, observed);
        REQUIRE(f.ui); Rml::RegisterPlugin(&f.release_witness);
        jce_ui_set_dpi_scale(f.ui, 1.0f);
        /* Mutate caller storage before Rml requests its relative resources. */
        std::memcpy(supplied, cycle ? a : b, std::strlen(cycle ? a : b) + 1);
        const uint16_t before = f.textures();
        const JceUIDocHandle doc = jce_ui_doc_load_with_url(f.ui, "host-facade", host_markup,
            (uint32_t)(sizeof host_markup - 1), "ui/./hud.rml");
        REQUIRE(jce_ui_doc_valid(doc));
        auto *context = Rml::GetContext("jce_ui"); REQUIRE(context);
        auto *document = context->GetDocument((int)doc.idx); REQUIRE(document);
        CHECK(document->GetSourceURL() == "ui/hud.rml");
        jce_ui_doc_show(f.ui, doc);
        for (int i = 0; i < 3; ++i) {
            jce_ui_update(f.ui, 0.0f); jce_ui_render(f.ui); f.frame();
        }
        const JceUIElementHandle styled = jce_ui_find_element(f.ui, doc, "styled");
        const JceUIElementHandle image = jce_ui_find_element(f.ui, doc, "map");
        REQUIRE(jce_ui_elem_valid(styled)); REQUIRE(jce_ui_elem_valid(image));
        check_host_style(f, document->GetElementById("styled"), width, 19);
        JceUIRect box = {};
        REQUIRE(jce_ui_elem_get_bounds(f.ui, styled, &box));
        CHECK(box.w == (float)width); CHECK(box.h == 19.0f);
        REQUIRE(jce_ui_elem_get_bounds(f.ui, image, &box));
        CHECK(box.w == 2.0f); CHECK(box.h == 2.0f);
        CHECK(f.textures() == before + 1);
        CHECK_FALSE(jce_ui_load_font(f.ui, "../source.ttf"));
        f.close_and_check();
        CHECK(allocator.releases == cycle + 2);
    }
    CHECK(allocator.allocations == 4); CHECK(allocator.releases == 3);
}
