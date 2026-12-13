/* Private shared Game View keyboard/controller sample; no window ownership. */
#ifndef JCE_EDITOR_GAMEPLAY_INPUT_H
#define JCE_EDITOR_GAMEPLAY_INPUT_H
#include <jce/application/jce_runtime.h>
#include <jce/os/core/jce_math.h>
#include <jce/os/platform/jce_keys.h>
#include <cmath>
#include "jce_editor_input_binding_query.h"

struct JceEditorGameplayButtons {
    float forward = 0, right = 0;
    bool jump_pressed = false, jump_held = false, sprint = false, attack = false;
};

inline JceEditorGameplayButtons jce_editor_gameplay_keys(
    const JceInput *raw_keyboard, bool admitted)
{
    JceEditorGameplayButtons out{};
    if (!admitted) return out;
    auto key = [raw_keyboard](const char *name, int fallback, bool pressed = false) {
        return jce_editor_input_action_key(name, fallback, pressed, raw_keyboard);
    };
    out.forward = (key("move_forward",JCE_KEY_W) ? 1.0f : 0.0f) -
                  (key("move_back",JCE_KEY_S) ? 1.0f : 0.0f);
    out.right = (key("move_right",JCE_KEY_D) ? 1.0f : 0.0f) -
                (key("move_left",JCE_KEY_A) ? 1.0f : 0.0f);
    out.jump_pressed = key("jump",JCE_KEY_SPACE,true);
    out.jump_held = key("jump",JCE_KEY_SPACE);
    out.sprint = key("sprint",JCE_KEY_LCTRL) ||
        jce_editor_input_key(JCE_KEY_RCTRL,false,raw_keyboard);
    out.attack = key("attack",JCE_KEY_J,raw_keyboard != nullptr);
    return out;
}

inline JceRuntimeInput jce_editor_gameplay_sample(const JceEditorGameplayButtons &keys,
    jce_vec3 forward, jce_vec3 right, const JceInput *keyboard)
{
    forward.y = right.y = 0;
    const float fl = std::sqrt(forward.x*forward.x + forward.z*forward.z);
    const float rl = std::sqrt(right.x*right.x + right.z*right.z);
    if (fl > .0001f) { forward.x /= fl; forward.z /= fl; }
    if (rl > .0001f) { right.x /= rl; right.z /= rl; }
    JceRuntimeInput out{};
    out.walk_x = forward.x*keys.forward + right.x*keys.right;
    out.walk_z = forward.z*keys.forward + right.z*keys.right;
    const float length = std::sqrt(out.walk_x*out.walk_x + out.walk_z*out.walk_z);
    if (length > 1) { out.walk_x /= length; out.walk_z /= length; }
    out.jump_pressed = keys.jump_pressed; out.jump_held = keys.jump_held;
    out.sprint = keys.sprint; out.attack_pressed = keys.attack;
    out.speed_mult = 1; out.keyboard = keyboard;
    return out;
}

inline bool jce_editor_gameplay_replay_admitted(bool current_replay, bool visible, bool live_runtime)
{ return current_replay && visible && live_runtime; }
inline bool jce_editor_gameplay_masked(bool document_blocked, bool free_pointer, bool replay_admitted)
{ return document_blocked || (free_pointer && !replay_admitted); }

struct JceEditorGameplayReplayState {
    JceRuntimeInput sample{};
    bool active = false, sample_valid = false, edges_consumed = false;
    /* Exactly once at the existing host-update boundary, including paused/zero dt. */
    void begin_frame() { sample = {}; sample_valid = false; edges_consumed = false; }
    JceRuntimeInput prepare(const JceRuntimeInput &current) {
        if (!sample_valid) { sample = current; sample_valid = true; }
        active = true;
        JceRuntimeInput result = sample;
        if (edges_consumed) { result.jump_pressed = false; result.attack_pressed = false; }
        return result;
    }
    void consume_edges() { edges_consumed = true; }
    void cancel() { sample = {}; active = sample_valid = false; edges_consumed = true; }
};
#endif
