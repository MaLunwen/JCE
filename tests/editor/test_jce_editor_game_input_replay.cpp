#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include <doctest.h>
#include "core/jce_editor_game_input_bridge.h"
#include <jce/os/platform/jce_input_record.h>
#include <jce/os/core/jce_filesystem.h>
#include <jce/middleware/scene/jce_scene.h>
#include <cmath>
#include <cstring>
#include <string>
#include <vector>
#include "jce_test_imgui_context.h"
#include <jce/tools/jce_imgui_internal.h>
#include <jce/renderer/jce_camera.h>
#include JCE_GAMEPLAY_HEADER_OWNER
#include JCE_GAMEPLAY_BIND_TYPES_OWNER
static std::vector<EditAction> s_actions;
static void ensure_init() {} // Binding-table lifetime/IO port; lookup below is actual owner code.
#include JCE_GAMEPLAY_SCANCODE_OWNER
#include JCE_GAMEPLAY_BIND_QUERY_OWNER

enum { JCE_PLAY_STOPPED=0, JCE_PLAY_PLAYING=1, JCE_PLAY_PAUSED=2 };
static struct { int play_state=JCE_PLAY_PLAYING; JceScene *scene=nullptr; } s;
static struct {
    struct { JceRuntime *runtime=nullptr; } runtime_stats;
    bool stop_pending=false;
    JceEditorGameplayReplayState replay_input;
} s_play_host;
static JceInput *gameplay_input=nullptr;
static JceCamera *gameplay_camera=nullptr;
static bool gameplay_document_blocked=false, gameplay_free_pointer=true;
extern "C" JceInput *jce_editor_engine_input(void) { return gameplay_input; }
static JceCamera *jce_editor_game_render_get_camera() { return gameplay_camera; }
static bool gameplay_player_position(const JceRuntime *,jce_vec3 *position) { *position=jce_v3(0,0,0); return true; }
#define jce_runtime_get_player_position gameplay_player_position
#include JCE_GAMEPLAY_PREPARE_OWNER
#undef jce_runtime_get_player_position
static bool jce_editor_game_render_prepare_document_input(JceScene *,const JceInput *,const JceInputActions *)
{ return gameplay_document_blocked; }
static bool jce_editor_game_render_document_owns_free_pointer() { return gameplay_free_pointer; }
static const JceInputActions *gameplay_actions_map=nullptr;
static const JceInputActions *jce_editor_engine_actions() { return gameplay_actions_map; }
static void gameplay_step(void *,float dt) {
#include JCE_GAMEPLAY_STEP_OWNER
}
static void gameplay_paused_step(float dt) {
#include JCE_GAMEPLAY_PAUSED_OWNER
}

namespace {
constexpr const char *record_path = "editor_pointer_replay.jirc";
constexpr const char *script_path = "editor_pointer_replay.lua";
struct Owners {
    JceInput *input = jce_input_create();
    JceScene *scene = nullptr;
    JceRuntime *runtime = nullptr;
    JceInputRecorder *reader = nullptr;
    ~Owners() {
        jce_input_record_close(reader);
        jce_runtime_destroy(runtime);
        jce_scene_destroy(scene);
        jce_input_destroy(input);
        jce_fs_host_remove_recursive(record_path);
        jce_fs_host_remove_recursive(script_path);
    }
};
JceEditorGameInputViewport viewport() {
    JceEditorGameInputViewport v{};
    v.x=100; v.y=50; v.width=640; v.height=360;
    v.render_width=1280; v.render_height=1080;
    v.visible=true; v.owner=JCE_EDITOR_GAME_INPUT_RUNTIME;
    return v; /* replay must not rewrite physical focus/hover */
}
void record_frames(JceInput *input) {
    auto *writer=jce_input_record_open(record_path); REQUIRE(writer);
    for (int i=0;i<3;++i) {
        JceInputFrame f{}; jce_input_capture(input,&f);
        f.mouse_x=420; f.mouse_y=230;
        f.mouse_dx=i==1?3.0f:0.0f; f.mouse_dy=i==1?-2.0f:0.0f;
        f.mouse_wheel=i==1?1.0f:0.0f;
        f.mouse_buttons=i<2?JCE_MOUSE_BUTTON_MASK(1):0;
        REQUIRE(jce_input_apply(input,&f));
        REQUIRE_FALSE(jce_input_snapshot_was_replayed(input));
        REQUIRE(jce_input_record_tick(writer,input));
    }
    jce_input_record_close(writer);
}
void pointer(void *ud,float dx,float dy,float wheel,uint32_t buttons) {
    jce_runtime_set_pointer_input(static_cast<Owners *>(ud)->runtime,dx,dy,wheel,buttons);
}
void position(void *ud,float x,float y,float w,float h) {
    jce_runtime_set_pointer_position(static_cast<Owners *>(ud)->runtime,x,y,w,h);
}
void touches(void *ud,const JceRuntimeTouch *t,int n) {
    jce_runtime_set_touch_input(static_cast<Owners *>(ud)->runtime,t,n);
}
void actions(void *,const JceInputActions *) {}
void step(void *ud,float dt) {jce_runtime_step(static_cast<Owners *>(ud)->runtime,dt);}
const JceEditorGameInputCommitOps ops={pointer,touches,actions,step,position};
JceEntity make_runtime(Owners &o,bool gameplay=false) {
    const char *script=gameplay ? "local M={}\nfunction M:on_update(dt)\n"
        "local x,z,brake=jce.get_move() local dx,dy=jce.get_pointer_delta()\n"
        "jce.set_position(self.entity,(jce.is_key_down(26) and 1 or 0)+dx+(jce.attack_pressed() and 100 or 0),x,z+(jce.is_action_down('move_forward') and 10 or 0))\n"
        "end\nreturn M\n" : "local M={}\nfunction M:on_update(dt)\n"
        "local dx,dy=jce.get_pointer_delta()\n"
        "jce.set_position(self.entity,dx,dy,jce.is_pointer_down(1) and 1 or 0)\n"
        "end\nreturn M\n";
    REQUIRE(jce_fs_host_write_all(script_path,script,std::strlen(script)));
    o.scene=jce_scene_create(); REQUIRE(o.scene);
    JceEntity e=jce_scene_create_entity(o.scene,"pointer probe");
    JceTransform t{}; t.position={-99,-99,-99}; t.rotation.w=1; t.scale={1,1,1};
    jce_scene_set_transform(o.scene,e,&t);
    JceScriptComponent sc{}; std::strncpy(sc.script_path,script_path,sizeof(sc.script_path)-1);
    jce_scene_set_script(o.scene,e,&sc);
    jce_scene_set_component_enabled(o.scene,e,JCE_COMP_FLAG_SCRIPT,true);
    JceRuntimeDesc desc{}; desc.scene=o.scene; desc.enable_physics=false;
    o.runtime=jce_runtime_create(&desc); REQUIRE(o.runtime); return e;
}

struct GameplayOwners : Owners {
    JceTestImGuiContext gui;
    JceInputActions *map=jce_actions_create();
    JceEntity probe=0;
    GameplayOwners(bool edges=false) {
        REQUIRE(input);REQUIRE(map);jce_actions_bind_fps_defaults(map);
        JceCameraDesc desc{};desc.position=jce_v3(0,0,5);desc.target=jce_v3(0,0,0);
        desc.up=jce_v3(0,1,0);desc.fov_deg=60;desc.near_plane=.1f;desc.far_plane=100;
        gameplay_camera=jce_camera_create(&desc);REQUIRE(gameplay_camera);
        s_actions.clear();probe=make_runtime(*this,true);
        gameplay_input=input;gameplay_actions_map=map;s.scene=scene;s.play_state=JCE_PLAY_PLAYING;
        s_play_host={};s_play_host.runtime_stats.runtime=runtime;
        gameplay_document_blocked=false;gameplay_free_pointer=true;
        auto v=viewport();jce_editor_game_input_bridge_publish(jce_editor_game_input_bridge_shared(),&v);
        auto *writer=jce_input_record_open(record_path);REQUIRE(writer);
        for(int frame=0;frame<3;++frame) {
            JceInputFrame sample{};jce_input_capture(input,&sample);
            sample.keys_bits[0]=frame==0 ? (UINT64_C(1)<<26) : frame==1 ? (UINT64_C(1)<<7) : 0;
            if (edges && frame==0) sample.keys_bits[0] |= (UINT64_C(1)<<44)|(UINT64_C(1)<<13);
            sample.mouse_x=420;sample.mouse_y=230;sample.mouse_dx=frame==0 ? 3.0f : 0;
            REQUIRE(jce_input_apply(input,&sample));REQUIRE(jce_input_record_tick(writer,input));
        }
        jce_input_record_close(writer);reader=jce_input_replay_open(record_path);REQUIRE(reader);
    }
    ~GameplayOwners() {
        s_play_host={};s.scene=nullptr;gameplay_input=nullptr;gameplay_actions_map=nullptr;
        jce_editor_game_input_bridge_reset(jce_editor_game_input_bridge_shared());
        jce_camera_destroy(gameplay_camera);gameplay_camera=nullptr;jce_actions_destroy(map);s_actions.clear();
    }
    void next() { REQUIRE(jce_input_replay_tick(reader,input));jce_actions_update(map,input);jce_editor_play_input_begin_frame(); }
};
static void gameplay_set_actions(void *ud,const JceInputActions *map) {
    jce_runtime_set_actions(static_cast<Owners *>(ud)->runtime,map);
}
static const JceEditorGameInputCommitOps gameplay_ops={pointer,touches,gameplay_set_actions,gameplay_step,position};
}

TEST_CASE("current JIRC supplies raw Lua keyboard and mapped controller sample before pointer/action commit") {
    GameplayOwners o;
    for(int frame=0;frame<3;++frame) {
        o.next();jce_editor_play_prepare_frame_input();
        jce_editor_game_input_bridge_sync_replay(jce_editor_game_input_bridge_shared(),o.input);
        REQUIRE(jce_editor_game_input_bridge_commit(jce_editor_game_input_bridge_shared(),nullptr,0,o.map,1.f/60,&gameplay_ops,&o));
        auto *transform=jce_scene_get_transform(o.scene,o.probe);REQUIRE(transform);
        CHECK(transform->position.x==doctest::Approx(frame==0 ? 7 : 0)); // Raw W plus admitted pointer delta6.
        CHECK(transform->position.y==doctest::Approx(frame==1 ? 1 : 0));
        CHECK(transform->position.z==doctest::Approx(frame==0 ? 9 : 0)); // -1 movement + action10.
        jce_input_update(o.input);
    }
}
TEST_CASE("postcommit modal mask wins over replay movement keyboard and freshly lent actions in both step routes") {
    GameplayOwners o;o.next();jce_editor_play_prepare_frame_input();gameplay_document_blocked=true;
    REQUIRE(jce_editor_game_input_bridge_commit(jce_editor_game_input_bridge_shared(),nullptr,0,o.map,1.f/60,&gameplay_ops,&o));
    auto *transform=jce_scene_get_transform(o.scene,o.probe);REQUIRE(transform);
    CHECK(transform->position.x==0);CHECK(transform->position.y==0);CHECK(transform->position.z==0);
    s.play_state=JCE_PLAY_PAUSED;jce_runtime_set_actions(o.runtime,o.map);gameplay_paused_step(1.f/60);
    CHECK(transform->position.x==0);CHECK(transform->position.y==0);CHECK(transform->position.z==0);
}
TEST_CASE("two prepares before a step keep one pending edge then repeated paused steps cannot requeue it") {
    GameplayOwners o(true);o.next();jce_editor_play_prepare_frame_input();jce_editor_play_prepare_frame_input();
    CHECK_FALSE(s_play_host.replay_input.edges_consumed);
    gameplay_step(nullptr,1.f/60);
    auto *transform=jce_scene_get_transform(o.scene,o.probe);REQUIRE(transform);
    CHECK(transform->position.x==101);CHECK(s_play_host.replay_input.edges_consumed);
    s.play_state=JCE_PLAY_PAUSED;gameplay_paused_step(1.f/60);
    CHECK(transform->position.x==1);
    gameplay_paused_step(1.f/60);CHECK(transform->position.x==1);
    gameplay_document_blocked=true;gameplay_paused_step(1.f/60);CHECK(transform->position.x==0);
}
TEST_CASE("replay borrow is retired on hidden viewport EOF stop and explicit step refusal") {
    GameplayOwners o;o.next();jce_editor_play_prepare_frame_input();REQUIRE(s_play_host.replay_input.active);
    auto *bridge=jce_editor_game_input_bridge_shared();bridge->viewport.visible=false;
    jce_editor_play_prepare_frame_input();CHECK_FALSE(s_play_host.replay_input.active);
    bridge->viewport.visible=true;jce_editor_play_prepare_frame_input();CHECK(s_play_host.replay_input.active);
    s_play_host.stop_pending=true;jce_editor_play_prepare_frame_input();CHECK_FALSE(s_play_host.replay_input.active);
    s_play_host.stop_pending=false;
    while(jce_input_replay_tick(o.reader,o.input))jce_input_update(o.input);
    jce_editor_play_prepare_frame_input();CHECK_FALSE(s_play_host.replay_input.active);
}
TEST_CASE("one Input Manager lookup supplies live rebinds and fallback to both physical and raw routes") {
    GameplayOwners o;
    EditBinding binding{};binding.type=JCE_BIND_KEY;binding.code=38;
    s_actions.push_back({"move_forward",{binding}});
    JceInputFrame frame{};jce_input_capture(o.input,&frame);frame.keys_bits[0]=UINT64_C(1)<<38;
    REQUIRE(jce_input_apply(o.input,&frame));
    CHECK(jce_editor_gameplay_keys(o.input,true).forward==1);
    CHECK(jce_editor_gameplay_keys(o.input,false).forward==0);
    int keys[4]{};REQUIRE(jce_editor_input_action_keys("move_forward",keys,4)==1);
    CHECK(keys[0]==jce_editor_scancode_to_imgui_key(38));
    frame.keys_bits[0]=UINT64_C(1)<<26;REQUIRE(jce_input_apply(o.input,&frame));
    CHECK(jce_editor_gameplay_keys(o.input,true).forward==0); // Owned bind suppresses W fallback.
    s_actions.clear();CHECK(jce_editor_gameplay_keys(o.input,true).forward==1);
}

TEST_CASE("actual JIRC snapshot reaches the real Lua pointer host and release") {
    Owners o; REQUIRE(o.input); record_frames(o.input);
    JceEntity e=make_runtime(o); o.reader=jce_input_replay_open(record_path); REQUIRE(o.reader);
    JceEditorGameInputBridge bridge{}; auto v=viewport();
    jce_editor_game_input_bridge_publish(&bridge,&v);
    for (int frame=0;frame<3;++frame) {
        REQUIRE(jce_input_replay_tick(o.reader,o.input));
        CHECK(jce_input_mouse_button_pressed(o.input,1)==(frame==0));
        CHECK(jce_input_mouse_button_released(o.input,1)==(frame==2));
        jce_editor_game_input_bridge_sync_replay(&bridge,o.input);
        JceEditorGameInputSample sample{};
        REQUIRE(jce_editor_game_input_bridge_peek_virtual(&bridge,&v,&sample));
        CHECK(sample.replayed); CHECK(sample.synthetic);
        CHECK(sample.x==640); CHECK(sample.y==540);
        CHECK_FALSE(bridge.viewport.hovered); CHECK_FALSE(bridge.viewport.focused);
        REQUIRE(jce_editor_game_input_bridge_commit(&bridge,nullptr,0,nullptr,1.0f/60,&ops,&o));
        auto *t=jce_scene_get_transform(o.scene,e); REQUIRE(t);
        CHECK(t->position.x==doctest::Approx(frame==1?6:0));
        CHECK(t->position.y==doctest::Approx(frame==1?-6:0));
        CHECK(t->position.z==doctest::Approx(frame<2?1:0));
        /* A repeated commit must not reuse displacement, while held state stays. */
        REQUIRE(jce_editor_game_input_bridge_commit(&bridge,nullptr,0,nullptr,1.0f/60,&ops,&o));
        t=jce_scene_get_transform(o.scene,e); REQUIRE(t);
        CHECK(t->position.x==0); CHECK(t->position.y==0);
        CHECK(t->position.z==doctest::Approx(frame<2?1:0));
        jce_input_update(o.input);
    }
    CHECK_FALSE(jce_input_replay_tick(o.reader,o.input));
    jce_editor_game_input_bridge_sync_replay(&bridge,o.input);
    CHECK_FALSE(bridge.virtual_pointer.active);
    REQUIRE(jce_editor_game_input_bridge_commit(&bridge,nullptr,0,nullptr,1.0f/60,&ops,&o));
    auto *t=jce_scene_get_transform(o.scene,e); REQUIRE(t); CHECK(t->position.z==0);
    jce_runtime_step(o.runtime,1.0f/60);
    t=jce_scene_get_transform(o.scene,e); REQUIRE(t); CHECK(t->position.x==0); CHECK(t->position.z==0);
}

TEST_CASE("replay has current geometry and cannot mix live events or stale origin") {
    Owners o; REQUIRE(o.input); record_frames(o.input);
    o.reader=jce_input_replay_open(record_path); REQUIRE(o.reader);
    JceEditorGameInputBridge b{}; auto v=viewport(); v.focused=v.hovered=true;
    jce_editor_game_input_bridge_publish(&b,&v);
    JceEvent event{}; event.type=JCE_EVENT_MOUSE_MOTION;
    event.motion={430,240,90,80}; jce_editor_game_input_bridge_handle_event(&b,&event);
    REQUIRE(jce_input_replay_tick(o.reader,o.input));
    jce_editor_game_input_bridge_sync_replay(&b,o.input);
    auto s=jce_editor_game_input_bridge_consume(&b);
    CHECK(s.replayed); CHECK(s.dx==0); CHECK(s.dy==0); CHECK(s.buttons==1);
    v.render_width+=1; jce_editor_game_input_bridge_publish(&b,&v);
    CHECK_FALSE(b.virtual_pointer.active);
    v.visible=false; jce_editor_game_input_bridge_publish(&b,&v);
    jce_editor_game_input_bridge_sync_replay(&b,o.input);
    CHECK_FALSE(b.virtual_pointer.active);
    v=viewport(); jce_editor_game_input_bridge_publish(&b,&v);
    REQUIRE(jce_input_replay_tick(o.reader,o.input));
    jce_editor_game_input_bridge_sync_replay(&b,o.input);
    CHECK(b.virtual_pointer.replayed);
    JceInputFrame f{}; jce_input_capture(o.input,&f);
    REQUIRE(jce_input_apply(o.input,&f));
    jce_editor_game_input_bridge_sync_replay(&b,o.input);
    CHECK_FALSE(b.virtual_pointer.active);
    /* Explicit virtual fixtures remain independent when no replay is applied. */
    event.motion={420,230,1,2}; REQUIRE(jce_editor_game_input_bridge_handle_virtual_event(&b,&event));
    jce_editor_game_input_bridge_sync_replay(&b,o.input);
    s=jce_editor_game_input_bridge_consume(&b);
    CHECK(s.synthetic); CHECK_FALSE(s.replayed); CHECK(s.dx==2); CHECK(s.dy==6);
}
