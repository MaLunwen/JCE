/* The real dispatcher, target hit-test and exclusive host-copy owner. Only the
 * platform event fields and editor document operations use counted UI ports. */
#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include "jce_drop_test_assert.h"
#include "jce_test_owned_directory.h"
#include <cstring>
#include "jce_test_imgui_context.h"
#include "core/jce_editor_external_files.h"
#include "core/jce_editor_external_session.h"
#include "core/jce_editor_project.h"
#include "core/jce_assetdb.h"
#include "dialogs/jce_editor_dialogs.h"
#include <jce/os/platform/jce_window.h>
#include "core/jce_editor_toast.h"
#include "panels/jce_panel_assets_internal.h"
#include "panels/jce_scene_external_drop.h"
#if JCE_PLATFORM_LINUX || JCE_PLATFORM_APPLE
#include <sys/stat.h>
#include <unistd.h>
#endif

AssetBrowserState s_assets;
jce_editor_files::Session &jce_editor_files::session() {
    static Session fixture_session;
    return fixture_session;
}
namespace {
struct Ports {
    bool busy = false, loading = false, auto_confirm = true, open_ok = true;
    int gates = 0, refreshed = 0, shown = 0, errors = 0, warnings = 0;
    JcePlayState play = JCE_PLAY_STOPPED;
    JceProject project{};
    const char *data = nullptr;
    std::vector<std::string> actions;
} ports;
void called(const char *action, const char *path) { ports.actions.emplace_back(std::string(action) + path); }
struct Fixture {
    JceTestOwnedDirectory tmp{"external_docs"};
    std::string root = tmp.root, assets = tmp.path("assets");
    Fixture() {
        jce_editor_external_clear();
        ports = {};
        s_assets = {};
        REQUIRE(jce_fs_host_create_directory(assets.c_str()));
        ports.project.project_root = root.data();
        s_assets.project_root = s_assets.current_path = assets;
    }
    ~Fixture() { jce_editor_external_clear(); }
    std::string file(const std::string &name, const char *data = "value") {
        std::string path = tmp.path(name.c_str());
        REQUIRE(jce_fs_host_write_all(path.c_str(), data, std::strlen(data)));
        return path;
    }
    void event(JceEventType type, const char *data = nullptr, unsigned id = 41) {
        JceEvent event{};
        event.type = type;
        event.drop.window_id = id;
        event.drop.x = 70;
        event.drop.y = 70;
        ports.data = data;
        CHECK(jce_editor_external_event(event, nullptr) == (id == 41 || id == 0));
        ports.data = nullptr;
    }
    void batch(const std::vector<std::string> &files, unsigned window = 41) {
        event(JCE_EVENT_DROP_BEGIN, nullptr, window);
        event(JCE_EVENT_DROP_POSITION, nullptr, window);
        for (const auto &file : files) event(JCE_EVENT_DROP_FILE, file.c_str(), window);
        event(JCE_EVENT_DROP_COMPLETE, nullptr, window);
    }
};
void frame(JceTestImGuiContext &gui, bool covering = false) {
    gui.begin();
    ImGui::SetNextWindowPos({50,50}); ImGui::SetNextWindowSize({360,300});
    ImGui::Begin("Files###assets", nullptr, ImGuiWindowFlags_NoSavedSettings);
    ImGui::BeginChild("grid");
    ImGui::TextUnformatted("Asset contents"); ImGui::EndChild(); ImGui::End();
    if (covering) {
        ImGui::SetNextWindowPos({85,85}); ImGui::SetNextWindowSize({200,180});
        ImGui::Begin("Foreground", nullptr, ImGuiWindowFlags_NoSavedSettings);
        ImGui::SetWindowFocus(); ImGui::End();
    }
    gui.end(); ImGui::Render();
}
std::string bytes(const std::string &path) {
    uint64_t size = 0;
    auto *data = static_cast<char *>(jce_fs_host_read_all(path.c_str(), &size));
    REQUIRE(data != nullptr);
    std::string result(data, static_cast<size_t>(size));
    jce_fs_buffer_free(data);
    return result;
}
}
uint32_t JCE_CALL jce_window_get_id(const JceWindow *) { return 41; }
bool jce_window_point_to_pixels(const JceWindow *, float x, float y, float *px, float *py)
{ *px = x*2; *py = y*2; return true; }
const char *JCE_CALL jce_event_drop_data(const JceEvent *) { return ports.data; }
const JceProject *jce_editor_project_get() { return &ports.project; }
bool set_asset_browser_simulated_root(const std::string &path) { called("folder ",path.c_str()); return true; }
bool *jce_editor_panel_visible_ptr(JceEditorPanel) { static bool visible; return &visible; }
void jce_editor_panel_request_focus(const char *) {}
void jce_assetdb_rescan() { ++ports.refreshed; }
void request_asset_resource_refresh() { ++ports.refreshed; }
bool jce_editor_external_ui_busy() { return ports.busy; }
void jce_editor_external_gate() { ++ports.gates; if (ports.auto_confirm) jce_editor_external_confirm(); }
void jce_editor_external_show_content() { ++ports.shown; }
void jce_editor_layout_request_focus_scene_view() {}
bool jce_state_is_scene_loading() { return ports.loading; }
JceScene *jce_state_get_scene() { return reinterpret_cast<JceScene *>(&ports); }
const char *jce_state_get_current_scene_path() { return ""; }
bool jce_scene_view_supports_drop(const char *p) { return std::string(p).ends_with(".glb"); }
bool jce_scene_view_apply_drop(const char *p, ImVec2 origin, ImVec2 size, ImVec2 point, bool replace) {
    CHECK(origin.x == 40); CHECK(origin.y == 80); CHECK(size.x == 360); CHECK(size.y == 265);
    CHECK(point.x == 140); CHECK(point.y == 140); CHECK_FALSE(replace);
    called("place ",p);
    return true;
}
JcePlayState jce_state_get_play_state() { return ports.play; }
bool jce_editor_project_context_resolve(const char *p, char *out, size_t cap) {
    return jce_fs_host_exists_dir(p) ? jce_path_normalize(out,cap,p) : jce_path_parent(out,cap,p);
}
bool jce_editor_open_project_root(const char *p) { called("project ",p); return ports.open_ok; }
bool jce_state_load_scene_file_async(const char *p) { called("scene ",p); return ports.open_ok; }
bool jce_state_load_scene_from_catalog(const char *p, const char *id) { CHECK(id == nullptr); called("catalog ",p); return ports.open_ok; }
bool jce_state_load_scene_from_jbundle(const char *p) { called("bundle ",p); return ports.open_ok; }
bool jce_file_viewer_preview_external(const char *p) { called("preview ",p); return ports.open_ok; }
const char *jce_editor_i18n_or(const char *, const char *fallback) { return fallback; }
void jce_editor_console_log(const char *, ...) {}
void jce_editor_console_log_level(JceConsoleLevel, const char *, ...) {}
void jce_toast_error(const char *, ...) { ++ports.errors; }
void jce_toast_success(const char *, ...) {}
void jce_toast_warn(const char *, ...) { ++ports.warnings; }

TEST_CASE("OS document batches precede companion previews and preserve native order and data lifetime") {
    Fixture f;
    const auto scene = f.file("hello.SCENE.JSON");
    const auto file = f.file("hello \xE7\x8C\xAB.txt");
    const auto manifest = f.file("jce_project.json");
    REQUIRE(jce_editor_external_open_batch({file,manifest,file}));
    ports.busy = true; jce_editor_external_tick();
    CHECK(ports.actions.empty());
    ports.busy = false; ports.loading = true; jce_editor_external_tick();
    CHECK(ports.actions.empty());
    ports.loading = false; jce_editor_external_tick();
    CHECK(ports.actions == std::vector<std::string>{"project "+f.root,"preview "+file});
    CHECK(ports.gates == 1);
    CHECK_FALSE(jce_fs_host_exists_file((f.assets+"/hello \xE7\x8C\xAB.txt").c_str()));
    f.event(JCE_EVENT_DROP_BEGIN, nullptr, 0);
    auto borrowed = scene;
    f.event(JCE_EVENT_DROP_FILE, borrowed.c_str(), 0);
    borrowed.assign(borrowed.size(), 'X');
    f.event(JCE_EVENT_DROP_TEXT, "literal", 0);
    f.event(JCE_EVENT_DROP_COMPLETE, nullptr, 0);
    jce_editor_external_tick();
    CHECK(ports.actions.back() == "scene "+scene);
    f.batch({scene}, 9); jce_editor_external_tick();
    CHECK(ports.actions.size() == 3);
}
TEST_CASE("active and paused Play refuse replacement and cancellation drops companion files") {
    Fixture f;
    const auto scene = f.file("test.scene"), asset = f.file("preview.bin");
    const auto bundle = f.file("test.jbundle"), catalog = f.file("bundle_catalog.json");
    for (auto play : {JCE_PLAY_PLAYING, JCE_PLAY_PAUSED}) {
        ports.play = play; jce_editor_external_open(scene.c_str()); jce_editor_external_tick();
        CHECK(ports.gates == 0); CHECK(ports.actions.empty());
    }
    ports.play = JCE_PLAY_STOPPED;
    ports.auto_confirm = false;
    REQUIRE(jce_editor_external_open_batch({scene, asset})); jce_editor_external_tick();
    CHECK(ports.gates == 1); CHECK(ports.actions.empty());
    jce_editor_external_cancel(); jce_editor_external_confirm();
    CHECK(ports.actions.empty());
    REQUIRE(jce_editor_external_open_batch({scene, bundle})); jce_editor_external_tick();
    CHECK(ports.gates == 1);
    ports.auto_confirm = true; ports.open_ok = false;
    REQUIRE(jce_editor_external_open_batch({scene, asset})); jce_editor_external_tick();
    CHECK(ports.errors == 1); CHECK(ports.shown == 0);
    ports.open_ok = true;
    for (const auto &p : {bundle,catalog,f.assets}) { jce_editor_external_open(p.c_str()); jce_editor_external_tick(); }
    CHECK(ports.actions == std::vector<std::string>{"scene "+scene,"bundle "+bundle,"catalog "+catalog,"folder "+f.assets});
}
TEST_CASE("real ImGui hit-testing admits only a visible Asset Browser and exclusive copies preserve source and collision") {
    Fixture f;
    JceTestImGuiContext gui;
    for (int i=0;i<3;++i) frame(gui);
    REQUIRE(jce_editor_external_target(140,140).directory == f.assets);
    auto path = f.file("external.bin", "new bytes");
    auto old = f.file("assets/external.bin","old");
    f.batch({path, path}); jce_editor_external_tick();
    CHECK(bytes(path) == "new bytes"); CHECK(bytes(old) == "old");
    CHECK(bytes(f.assets+"/external (2).bin") == "new bytes");
    CHECK(ports.refreshed == 2);
    CHECK(ports.actions.empty());
    auto mat = f.file("old.stone.mat.json","material");
    f.file("assets/old.stone.mat.json","earlier material");
    f.batch({mat}); jce_editor_external_tick();
    CHECK(bytes(f.assets+"/old (2).stone.mat.json") == "material");
    f.batch({path}); s_assets.project_root_simulated = true; jce_editor_external_tick();
    CHECK_FALSE(jce_fs_host_exists_file((f.assets+"/external (3).bin").c_str()));
    s_assets.project_root_simulated = false;
    for (int i=0;i<3;++i) frame(gui,true);
    REQUIRE_FALSE(jce_editor_external_target(140,140).assets);
    f.batch({path}); jce_editor_external_tick();
    CHECK(ports.actions == std::vector<std::string>{"preview "+path});
}
TEST_CASE("windowless open never imports and invalid or over-budget requests cannot partly enter") {
    Fixture f;
    const auto file = f.file("unix.data");
    JceTestImGuiContext gui; for (int i=0;i<3;++i) frame(gui);
    f.batch({file},0); jce_editor_external_tick();
    CHECK(ports.actions == std::vector<std::string>{"preview "+file});
    REQUIRE_FALSE(jce_editor_external_open_batch({file,std::string(512,'z')}));
    REQUIRE_FALSE(jce_editor_external_open_batch({"//server/share/file"}));
    std::vector<std::string> many;
    for (unsigned i = 0; i <= jce_editor_external_max_paths; ++i) many.push_back(f.tmp.path(std::to_string(i).c_str()));
    REQUIRE_FALSE(jce_editor_external_open_batch(many));
    jce_editor_external_tick();
    CHECK(ports.warnings == 1); CHECK(ports.errors == 1);
    CHECK(ports.actions.size() == 1);
    jce_editor_external_open(f.tmp.path("missing").c_str()); jce_editor_external_tick();
    CHECK(ports.errors == 2);
}

TEST_CASE("legacy project markers and case-sensitive POSIX manifest names") {
    Fixture f;
    auto legacy = f.file("project.jce");
    jce_editor_external_open(legacy.c_str()); jce_editor_external_tick();
    jce_editor_external_open(f.root.c_str()); jce_editor_external_tick();
    CHECK(ports.actions == std::vector<std::string>{"project "+f.root,"project "+f.root});
#if JCE_PLATFORM_LINUX
    auto uppercase = f.file("JCE_PROJECT.JSON");
    jce_editor_external_open(uppercase.c_str()); jce_editor_external_tick();
    CHECK(ports.actions.back() == "preview "+uppercase);
#endif
}
#if JCE_PLATFORM_LINUX || JCE_PLATFORM_APPLE
TEST_CASE("special files and symlinked destination ancestors are refused before opening or copying") {
    Fixture f;
    JceTestImGuiContext gui;
    for (int i=0;i<3;++i) frame(gui);
    auto source = f.file("normal.bin");
    auto outside = f.tmp.path("outside");
    auto link = f.assets+"/link";
    REQUIRE(jce_fs_host_create_directory((outside+"/sub").c_str()));
    REQUIRE(symlink(outside.c_str(),link.c_str()) == 0);
    REQUIRE(jce_fs_host_entry_kind(link.c_str()) == JCE_FS_HOST_ENTRY_OTHER);
    s_assets.current_path = link+"/sub";
    f.batch({source}); jce_editor_external_tick();
    CHECK(ports.warnings == 1);
    CHECK_FALSE(jce_fs_host_exists_file((outside+"/sub/normal.bin").c_str()));
    auto fifo = f.tmp.path("pipe");
    REQUIRE(mkfifo(fifo.c_str(),0600) == 0);
    CHECK(jce_fs_host_entry_kind(fifo.c_str()) == JCE_FS_HOST_ENTRY_OTHER);
    jce_editor_external_open(fifo.c_str()); jce_editor_external_tick();
    CHECK(ports.errors == 1); CHECK(ports.actions.empty());
    // Recheck after a Save/Discard prompt; the file may have changed meanwhile.
    auto scene = f.file("deferred.scene");
    ports.auto_confirm = false;
    jce_editor_external_open(scene.c_str()); jce_editor_external_tick();
    REQUIRE(ports.gates == 1);
    REQUIRE(unlink(scene.c_str()) == 0); REQUIRE(mkfifo(scene.c_str(),0600) == 0);
    jce_editor_external_confirm();
    CHECK(ports.errors == 2); CHECK(ports.actions.empty());
    REQUIRE(unlink(scene.c_str()) == 0);
    REQUIRE(unlink(fifo.c_str()) == 0);
    REQUIRE(unlink(link.c_str()) == 0);
}
#endif


TEST_CASE("windowless document open and the window drag gesture retain separate in-flight selections") {
    Fixture f;
    auto first = f.file("first.bin"), second = f.file("second.bin");
    f.event(JCE_EVENT_DROP_BEGIN, nullptr, 41);
    f.event(JCE_EVENT_DROP_FILE, first.c_str(), 41);
    f.event(JCE_EVENT_DROP_BEGIN, nullptr, 0);
    f.event(JCE_EVENT_DROP_FILE, second.c_str(), 0);
    f.event(JCE_EVENT_DROP_COMPLETE, nullptr, 0);
    f.event(JCE_EVENT_DROP_COMPLETE, nullptr, 41);
    jce_editor_external_tick(); jce_editor_external_tick();
    CHECK(ports.actions == std::vector<std::string>{"preview "+second,"preview "+first});
}

TEST_CASE("presented Scene canvas uses delivered coordinates and refuses foreign, unsupported, Play and stale drops") {
    Fixture f;
    JceTestImGuiContext gui;
    auto scene_frame = [&] {
        gui.begin();
        ImGui::SetNextWindowPos({35,35}); ImGui::SetNextWindowSize({380,330});
        ImGui::Begin("Scene###scene_view",nullptr,ImGuiWindowFlags_NoSavedSettings);
        jce_editor_external_scene_canvas(40,80,360,265,true);
        ImGui::End(); gui.end(); ImGui::Render();
    };
    for (int i=0;i<3;++i) scene_frame();
    const auto mesh = f.file("assets/model.glb");
    const auto outside = f.file("model.glb");
    const auto text = f.file("assets/model.txt");
    REQUIRE(jce_editor_external_target(140,140).scene.frame >= 0);
    CHECK(jce_editor_external_target(140,65).scene.frame == -1);
    CHECK(jce_editor_external_target(365,125).scene.frame == -1);
    f.batch({mesh,outside,text}); jce_editor_external_tick();
    CHECK(ports.actions == std::vector<std::string>{"place "+mesh,"preview "+outside,"preview "+text});
    ports.play = JCE_PLAY_PLAYING;
    f.batch({mesh}); jce_editor_external_tick();
    CHECK(ports.actions.back() == "preview "+mesh);
    ports.play = JCE_PLAY_STOPPED;
    f.batch({mesh}); scene_frame(); scene_frame(); jce_editor_external_tick();
    CHECK(ports.actions.size() == 5);
    CHECK(ports.actions.back() == "preview "+mesh);
}
