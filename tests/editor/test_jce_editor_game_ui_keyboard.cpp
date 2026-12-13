/* Actual Game View keyboard publication + complete overlay input owner.
 * Real ImGui docking/focus; typed ECS/UI/input ports. No native window/GPU. */
#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include <doctest.h>
#include "jce_test_imgui_context.h"
#include <jce/tools/jce_imgui_internal.h>
#include <cstdarg>
#include <string>
#include <vector>
#include JCE_GAME_UI_DIAG_OWNER
#ifdef NDEBUG
#undef NDEBUG
#endif
#include "rml_scene_legacy_cases.h"
#include JCE_GAME_UI_VIEWPORT_OWNER

static struct { JceEditorGameInputViewport viewport{}; } bridge;
struct JceRuntime {}; // Typed borrowed owner; the worker does not instantiate a VM.
static const JceInput *replayed_snapshot = nullptr;
static bool jce_input_snapshot_was_replayed(const JceInput *input)
{ return input && input == replayed_snapshot; }
static struct {
    JceRmlSceneOverlay rml_overlay{};
    JceRuntime *play_runtime = nullptr;
    bool document_blocked = false, mouse_captured = false;
} g;
static auto *jce_editor_game_input_bridge_shared() { return &bridge; }
static bool jce_editor_game_render_set_mouse_capture(bool capture)
{ g.mouse_captured = capture; return capture; }
#define JCE_KEY_J 13
static constexpr int JCE_LOG_LEVEL_INFO = 2;
static std::vector<std::string> diagnostic_rows;
static void jce_log_write(int,const char *,const char *,int,const char *format,...)
{
    char row[2048]; va_list args; va_start(args,format);
    vsnprintf(row,sizeof row,format,args); va_end(args);
    diagnostic_rows.emplace_back(row);
}
#include JCE_GAME_UI_PREPARE_OWNER
#include JCE_GAMEPLAY_MASK_OWNER

namespace {
constexpr const char *game_name = "Game View keyboard fixture";
constexpr const char *inspector_name = "Inspector keyboard fixture";
enum class Focus { Game, Inspector, Child };
struct Fixture {
    JceTestImGuiContext gui;
    JceScene scene{};
    JceInput input{};
    JceInputActions actions{};
    JceRuntime runtime{};
    bool docked = false;
    unsigned frame_count = 0;
    ImVec2 body{100, 150}, toolbar{100, 40};
    bool last_hovered = false, last_pointer_valid = false;
    bool last_game_focus = false, last_child_focus = false;
    ImGuiWindow *game_dock_root = nullptr, *inspector_dock_root = nullptr;
    Fixture()
    {
        ImGui::GetIO().ConfigFlags |= ImGuiConfigFlags_DockingEnable;
        g = {}; bridge = {}; reset_ports(); replayed_snapshot = nullptr;
        g.play_runtime = &runtime;
        snprintf(scene.tags[1],64,"modal");
        snprintf(scene.tags[4],64,"commands");
        REQUIRE(open_overlay(&g.rml_overlay,
            "modal|panel|modal\ncommand|increase|commands\nkey|13|commands\nmodal-key|41|commands\n"));
        frame(Focus::Game, body); frame(Focus::Game, body); frame(Focus::Game, body);
    }
    ~Fixture() { jce_rml_scene_overlay_close(&g.rml_overlay); }
    void frame(Focus focus, ImVec2 pointer, bool app_focused = true, bool visible = true)
    {
        auto &io = ImGui::GetIO();
        io.AddMousePosEvent(pointer.x, pointer.y); io.AddFocusEvent(app_focused);
        gui.begin();
        const ImGuiID dock_id = 0x65af19u;
        if (!docked) {
            ImGui::DockBuilderRemoveNode(dock_id);
            ImGui::DockBuilderAddNode(dock_id, ImGuiDockNodeFlags_DockSpace);
            ImGui::DockBuilderSetNodeSize(dock_id, io.DisplaySize);
            ImGuiID right = dock_id;
            const ImGuiID left = ImGui::DockBuilderSplitNode(dock_id, ImGuiDir_Left, .65f, nullptr, &right);
            ImGui::DockBuilderDockWindow(game_name, left);
            ImGui::DockBuilderDockWindow(inspector_name, right);
            ImGui::DockBuilderFinish(dock_id); docked = true;
        }
        ImGui::DockSpaceOverViewport(dock_id);
        ImGui::SetWindowFocus(focus == Focus::Inspector ? inspector_name : game_name);
        const ImGuiWindowFlags flags = ImGuiWindowFlags_NoFocusOnAppearing;
        ImGui::Begin(game_name, nullptr, flags);
        game_dock_root = ImGui::GetCurrentWindow()->RootWindowDockTree;
        ImGui::Button("Notebook toolbar");
        const ImVec2 a = ImGui::GetItemRectMin(), b = ImGui::GetItemRectMax();
        toolbar = ImVec2((a.x+b.x)*.5f, (a.y+b.y)*.5f);
        ImGui::BeginChild("Keyboard child", ImVec2(180,30));
        ImGui::TextUnformatted("Game child");
        if (focus == Focus::Child) ImGui::SetWindowFocus();
        ImGui::EndChild();
        ImGui::Image((ImTextureID)1, ImVec2(300,240));
        const ImVec2 lo = ImGui::GetItemRectMin(), hi = ImGui::GetItemRectMax();
        body = ImVec2((lo.x+hi.x)*.5f,(lo.y+hi.y)*.5f);
        const bool hovered = ImGui::IsItemHovered();
        const bool s_user_wants_capture = false;
        JceEditorGameInputViewport input_viewport{};
        input_viewport.visible = visible; input_viewport.hovered = hovered;
        input_viewport.owner = JCE_EDITOR_GAME_INPUT_RUNTIME;
        const ImGuiIO &pointer_io = ImGui::GetIO();
#include JCE_GAME_UI_FOCUS_OWNER
        last_hovered = hovered; last_pointer_valid = input_viewport.pointer_valid;
        last_game_focus = ImGui::IsWindowFocused();
        last_child_focus = ImGui::IsWindowFocused(ImGuiFocusedFlags_ChildWindows);
        bridge.viewport = input_viewport;
        jce_editor_game_render_prepare_document_input(&scene,&input,&actions);
        ImGui::End();
        ImGui::Begin(inspector_name,nullptr,flags);
        inspector_dock_root = ImGui::GetCurrentWindow()->RootWindowDockTree;
        ImGui::TextUnformatted("Independent editor panel"); ImGui::End();
        gui.end(); ImGui::Render();
        if (++frame_count >= 3) {
            REQUIRE(game_dock_root != nullptr);
            REQUIRE(game_dock_root == inspector_dock_root);
        }
    }
    void open_notebook()
    {
        input.keys[13] = true; frame(Focus::Game,body);
        REQUIRE(std::strcmp(scene.text[4].text,"key:13") == 0);
        scene.text[4].text[0] = 0; scene.toggle[1].is_on = true;
        input.keys[13] = false; frame(Focus::Game,body);
    }
};
}
TEST_CASE_FIXTURE(Fixture,"modal Escape retains Game View keyboard focus over its toolbar")
{
    open_notebook(); input.keys[41] = true; frame(Focus::Game,toolbar);
    CHECK(last_game_focus); CHECK_FALSE(last_hovered); CHECK_FALSE(last_pointer_valid);
    CHECK(std::strcmp(scene.text[4].text,"key:41") == 0);
    CHECK(g.document_blocked); // Gameplay remains quarantined until the consumer closes it.
}
TEST_CASE_FIXTURE(Fixture,"focused Game View child owns modal keys without a dock-root expansion")
{
    open_notebook(); input.keys[41] = true; frame(Focus::Child,toolbar);
    CHECK_FALSE(last_game_focus); CHECK(last_child_focus); CHECK_FALSE(last_hovered);
    CHECK(std::strcmp(scene.text[4].text,"key:41") == 0);
}
TEST_CASE_FIXTURE(Fixture,"sibling Inspector focus rejects keys even while the Game image is hovered")
{
    open_notebook(); input.keys[41] = true; frame(Focus::Inspector,body);
    CHECK(last_hovered); CHECK(last_pointer_valid); // Existing pointer policy is unchanged.
    CHECK_FALSE(last_child_focus); CHECK(scene.text[4].text[0] == 0);
}
TEST_CASE_FIXTURE(Fixture,"application focus loss refuses modal keys without a persistent override")
{
    open_notebook(); input.keys[41] = true; frame(Focus::Game,toolbar,false);
    CHECK(scene.text[4].text[0] == 0);
    input.keys[41] = false; frame(Focus::Game,toolbar,true);
    input.keys[41] = true; frame(Focus::Game,toolbar,true);
    CHECK(std::strcmp(scene.text[4].text,"key:41") == 0);
}
TEST_CASE_FIXTURE(Fixture,"a hidden viewport cannot consume modal keys")
{
    open_notebook(); input.keys[41] = true; frame(Focus::Game,body,true,false);
    CHECK(scene.text[4].text[0] == 0);
}
TEST_CASE_FIXTURE(Fixture,"replayed keyboard snapshot reaches visible live Play document without host focus")
{
    replayed_snapshot = &input;
    input.keys[13] = true; frame(Focus::Game,toolbar,false);
    CHECK_FALSE(bridge.viewport.keyboard_focused);
    CHECK_FALSE(bridge.viewport.pointer_valid);
    REQUIRE(std::strcmp(scene.text[4].text,"key:13") == 0);
    scene.text[4].text[0] = 0; scene.toggle[1].is_on = true;
    input.keys[13] = false; frame(Focus::Game,toolbar,false);
    g.mouse_captured = true;
    input.keys[41] = true; frame(Focus::Game,toolbar,false);
    CHECK(std::strcmp(scene.text[4].text,"key:41") == 0);
    CHECK(g.document_blocked); CHECK_FALSE(g.mouse_captured);
    CHECK_FALSE(bridge.viewport.keyboard_focused);
}
TEST_CASE_FIXTURE(Fixture,"a document hotkey sharing mapped attack is masked on its first mailbox frame")
{
    replayed_snapshot=&input;input.keys[13]=true;
    frame(Focus::Game,toolbar,false);
    REQUIRE(std::strcmp(scene.text[4].text,"key:13")==0);
    CHECK(g.document_blocked); // Mailbox intent owns this same frame before a modal appears.
    CHECK(jce_editor_gameplay_masked(g.document_blocked,false,true));
    scene.text[4].text[0]=0;scene.toggle[1].is_on=true;
    input.keys[13]=false;input.keys[26]=true;frame(Focus::Game,toolbar,false);
    scene.toggle[1].is_on=false;frame(Focus::Game,toolbar,false);
    CHECK(g.document_blocked); // Held movement keeps the release fence.
    input.keys[26]=false;frame(Focus::Game,toolbar,false);CHECK(g.document_blocked);
    frame(Focus::Game,toolbar,false);CHECK_FALSE(g.document_blocked);
}
TEST_CASE_FIXTURE(Fixture,"replay keyboard admission requires visible viewport and live Play owner")
{
    replayed_snapshot = &input; input.keys[13] = true;
    frame(Focus::Game,body,false,false);
    CHECK(scene.text[4].text[0] == 0);
    g.play_runtime = nullptr;
    frame(Focus::Game,body,false,true);
    CHECK(scene.text[4].text[0] == 0);
    g.play_runtime = &runtime;
    frame(Focus::Game,body,false,true);
    CHECK(std::strcmp(scene.text[4].text,"key:13") == 0);
}
TEST_CASE_FIXTURE(Fixture,"only the current replay snapshot bypasses physical keyboard focus")
{
    JceInput other{};
    replayed_snapshot = &other; input.keys[13] = true;
    frame(Focus::Inspector,body);
    CHECK_FALSE(bridge.viewport.keyboard_focused);
    CHECK(scene.text[4].text[0] == 0);
    replayed_snapshot = &input;
    frame(Focus::Game,toolbar,false);
    REQUIRE(std::strcmp(scene.text[4].text,"key:13") == 0);
    scene.text[4].text[0] = 0; scene.toggle[1].is_on = true;
    input.keys[13] = false; frame(Focus::Game,toolbar,false);
    replayed_snapshot = nullptr; // Actual input owner clears this at EOF/live update.
    input.keys[41] = true; frame(Focus::Game,toolbar,false);
    CHECK(scene.text[4].text[0] == 0);
    CHECK_FALSE(bridge.viewport.keyboard_focused);
    jce_editor_game_render_prepare_document_input(&scene,nullptr,&actions);
    CHECK(scene.text[4].text[0] == 0);
}
TEST_CASE_FIXTURE(Fixture,"existing document button callback keeps first-event mailbox semantics")
{
    open_notebook(); frame(Focus::Game,toolbar);
    JceUIElementHandle button{3};
    jce_rml_scene_overlay_click(button,"click",&g.rml_overlay);
    CHECK(std::strcmp(scene.text[4].text,"increase") == 0);
    input.keys[41] = true; frame(Focus::Game,toolbar);
    CHECK(std::strcmp(scene.text[4].text,"increase") == 0);
}


/* Maximized layout keeps the old dock submitted but runs content only in the
 * independent overlay. Play focuses it once, never once per frame. */
struct MaximizedFixture : Fixture {
    static constexpr int JCE_PANEL_GAME_VIEW = 4; // Typed layout panel-ID dependency port.
    int frame_maximized = JCE_PANEL_GAME_VIEW;
    bool s_focus_game_view = false;
    void max_frame(bool focus_once, bool app_focused = true, bool request_during_content = false,
                   bool inspector_focus = false)
    {
        auto &io = ImGui::GetIO();
        io.AddMousePosEvent(15,15); io.AddFocusEvent(app_focused);
        gui.begin();
        ImGui::DockSpaceOverViewport(0x65af19u);
#include JCE_GAME_UI_DOCK_REQUEST_OWNER
        ImGui::Begin(game_name,nullptr,ImGuiWindowFlags_NoFocusOnAppearing);
        ImGui::End();
        ImGui::Begin(inspector_name,nullptr,ImGuiWindowFlags_NoFocusOnAppearing);
        ImGui::End();
        if (inspector_focus) ImGui::SetWindowFocus(inspector_name);
        const ImGuiViewport *mv = ImGui::GetMainViewport();
        ImGui::SetNextWindowPos(mv->WorkPos);
        ImGui::SetNextWindowSize(mv->WorkSize);
        ImGui::SetNextWindowViewport(mv->ID);
#include JCE_GAME_UI_MAX_FLAGS_OWNER
#include JCE_GAME_UI_MAX_REQUEST_OWNER
        ImGui::Begin("###viewport_maximized",nullptr,mflags);
        ImGui::Button("Maximized notebook toolbar");
        if (request_during_content) s_focus_game_view = true; // Play requests layout after the covered dock Begin.
        if (focus_once) ImGui::SetWindowFocus();
        ImGui::Image((ImTextureID)1,ImVec2(300,240));
        const bool hovered = ImGui::IsItemHovered();
        const bool s_user_wants_capture = false;
        JceEditorGameInputViewport input_viewport{};
        input_viewport.visible = true; input_viewport.hovered = hovered;
        input_viewport.owner = JCE_EDITOR_GAME_INPUT_RUNTIME;
        const ImGuiIO &pointer_io = ImGui::GetIO();
#include JCE_GAME_UI_FOCUS_OWNER
        bridge.viewport = input_viewport;
        last_hovered = hovered; last_pointer_valid = input_viewport.pointer_valid;
        last_game_focus = ImGui::IsWindowFocused();
        last_child_focus = ImGui::IsWindowFocused(ImGuiFocusedFlags_ChildWindows);
        jce_editor_game_render_prepare_document_input(&scene,&input,&actions);
        ImGui::End(); gui.end(); ImGui::Render();
    }
};
TEST_CASE_FIXTURE(MaximizedFixture,"maximized NoNavFocus overlay retains one-shot Play focus for modal Escape")
{
    max_frame(true); max_frame(false);
    input.keys[13] = true; max_frame(false);
    REQUIRE(std::strcmp(scene.text[4].text,"key:13") == 0);
    scene.text[4].text[0] = 0; scene.toggle[1].is_on = true;
    input.keys[13] = false; max_frame(false);
    input.keys[41] = true; max_frame(false);
    CHECK(last_game_focus); CHECK_FALSE(last_hovered); CHECK_FALSE(last_pointer_valid);
    CHECK(std::strcmp(scene.text[4].text,"key:41") == 0);
}
TEST_CASE_FIXTURE(MaximizedFixture,"maximized overlay does not invent focus after host focus loss")
{
    max_frame(true); max_frame(false,false);
    scene.toggle[1].is_on = true;
    input.keys[41] = true; max_frame(false,false);
    CHECK(scene.text[4].text[0] == 0);
}

TEST_CASE("diagnostic budget and edge window are finite and default-off is side-effect free")
{
    JceEditorGameUiDiagState state;
    CHECK_FALSE(jce_editor_game_ui_diag_event_take(state,false,100,41));
    CHECK_FALSE(jce_editor_game_ui_diag_sample_take(state,false,false,100));
    CHECK(state.rows == 0); CHECK(state.sequence == 0); CHECK(state.pending_until == -1);
    REQUIRE(jce_editor_game_ui_diag_event_take(state,true,100,41));
    CHECK(jce_editor_game_ui_diag_sample_take(state,true,false,100));
    CHECK_FALSE(jce_editor_game_ui_diag_sample_take(state,true,false,100));
    CHECK(jce_editor_game_ui_diag_sample_take(state,true,true,100));
    CHECK(jce_editor_game_ui_diag_sample_take(state,true,false,102));
    CHECK_FALSE(jce_editor_game_ui_diag_sample_take(state,true,false,103));
    for (int i=0;i<100;++i) jce_editor_game_ui_diag_event_take(state,true,104+i,41);
    CHECK(state.rows == 64);
    CHECK_FALSE(jce_editor_game_ui_diag_event_take(state,true,300,41));
    CHECK_FALSE(jce_editor_game_ui_diag_sample_take(state,true,true,300));
    state = {};
    REQUIRE(jce_editor_game_ui_diag_event_take(state,true,INT_MAX,41));
    CHECK(state.pending_until == INT_MAX);
    CHECK(jce_editor_game_ui_diag_sample_take(state,true,false,INT_MAX));
}
TEST_CASE_FIXTURE(Fixture,"diagnostic samples actual prepare refusal and preserves mailbox ownership")
{
    auto &diag = jce_editor_game_ui_diag_state(); diag = {}; diagnostic_rows.clear();
    open_notebook();
    const bool enabled = jce_editor_game_ui_diag_enabled();
    jce_editor_game_ui_diag_event_take(diag,enabled,ImGui::GetFrameCount(),41);
    input.keys[41] = true; frame(Focus::Inspector,body);
    CHECK(scene.text[4].text[0] == 0);
    if (enabled) {
        REQUIRE(diagnostic_rows.size() == 1);
        CHECK(diagnostic_rows[0].find("ui_input=0") != std::string::npos);
        CHECK(diagnostic_rows[0].find("raw_esc_down=1") != std::string::npos);
        CHECK(diagnostic_rows[0].find("binding=3") != std::string::npos);
        CHECK(diagnostic_rows[0].find("mailbox=1") != std::string::npos);
    } else {
        CHECK(diagnostic_rows.empty()); CHECK(diag.rows == 0);
    }
    input.keys[41] = false; frame(Focus::Game,body);
    diag = {}; diagnostic_rows.clear();
    jce_editor_game_ui_diag_event_take(diag,enabled,ImGui::GetFrameCount(),41);
    input.keys[41] = true; frame(Focus::Game,toolbar);
    CHECK(std::strcmp(scene.text[4].text,"key:41") == 0);
    if (enabled) {
        REQUIRE(diagnostic_rows.size() == 1);
        CHECK(diagnostic_rows[0].find("ui_input=1") != std::string::npos);
        CHECK(diagnostic_rows[0].find("held_before=0 held_after=1") != std::string::npos);
        CHECK(diagnostic_rows[0].find("after=key:41") != std::string::npos);
    }
}

TEST_CASE_FIXTURE(MaximizedFixture,"deferred Play request must focus the live maximized owner instead of its empty dock")
{
    max_frame(true,true,true); // Toolbar request and Play rising edge happen in max content.
    REQUIRE(s_focus_game_view);
    max_frame(false); // The next layout consumes that same pending request.
    CHECK_FALSE(s_focus_game_view);
    scene.toggle[1].is_on = true; // Runtime opened a map while pointer capture owned gameplay.
    input.keys[41] = true; max_frame(false);
    CHECK(last_game_focus); CHECK_FALSE(last_hovered); CHECK_FALSE(last_pointer_valid);
    CHECK(bridge.viewport.keyboard_focused);
    CHECK(std::strcmp(scene.text[4].text,"key:41") == 0);
}
TEST_CASE_FIXTURE(MaximizedFixture,"a consumed maximized Play request never steals focus back from Inspector")
{
    max_frame(true,true,true); max_frame(false);
    scene.toggle[1].is_on = true;
    input.keys[41] = true; max_frame(false,true,false,true);
    CHECK_FALSE(last_child_focus); CHECK_FALSE(bridge.viewport.keyboard_focused);
    CHECK(scene.text[4].text[0] == 0);
    input.keys[41] = false; max_frame(false);
    input.keys[41] = true; max_frame(false);
    CHECK_FALSE(last_child_focus); CHECK(scene.text[4].text[0] == 0);
}
