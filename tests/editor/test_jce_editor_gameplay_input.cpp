/* Actual shared numeric input owner; typed binding source, no window/GPU. */
#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include <doctest.h>
#include "core/jce_editor_gameplay_input.h"

TEST_CASE("camera-relative mapping retains analog magnitude and shared keyboard directions")
{
    JceEditorGameplayButtons buttons{};buttons.forward=1;buttons.right=1;
    auto sample=jce_editor_gameplay_sample(buttons,jce_v3(0,1,-1),jce_v3(1,0,0),nullptr);
    CHECK(sample.walk_x==doctest::Approx(.70710678f));CHECK(sample.walk_z==doctest::Approx(-.70710678f));
    buttons.forward=.25f;buttons.right=0;
    sample=jce_editor_gameplay_sample(buttons,jce_v3(0,0,-1),jce_v3(1,0,0),nullptr);
    CHECK(sample.walk_z==doctest::Approx(-.25f));
}
TEST_CASE("one host frame consumes jump and attack edges only after its actual step or mask")
{
    JceEditorGameplayReplayState state{};
    JceRuntimeInput edge{};edge.jump_pressed=true;edge.attack_pressed=true;edge.jump_held=true;
    state.begin_frame();
    CHECK(state.prepare(edge).jump_pressed);CHECK(state.prepare(edge).attack_pressed);
    state.consume_edges();
    auto repeated=state.prepare(edge);CHECK_FALSE(repeated.jump_pressed);CHECK_FALSE(repeated.attack_pressed);CHECK(repeated.jump_held);
    state.begin_frame();edge.jump_pressed=false;edge.attack_pressed=false;
    CHECK_FALSE(state.prepare(edge).jump_pressed);
    state.cancel();CHECK_FALSE(state.active);CHECK_FALSE(state.sample_valid);
}
TEST_CASE("replay requires current origin visible viewport and live runtime independent of physical focus")
{
    CHECK(jce_editor_gameplay_replay_admitted(true,true,true));
    CHECK_FALSE(jce_editor_gameplay_replay_admitted(false,true,true));
    CHECK_FALSE(jce_editor_gameplay_replay_admitted(true,false,true));
    CHECK_FALSE(jce_editor_gameplay_replay_admitted(true,true,false));
    CHECK(jce_editor_gameplay_masked(false,true,false));
    CHECK_FALSE(jce_editor_gameplay_masked(false,true,true));
    CHECK(jce_editor_gameplay_masked(true,true,true));
}
