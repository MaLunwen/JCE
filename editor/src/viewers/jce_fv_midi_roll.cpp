#include "jce_fv_midi_roll.h"
#include "core/jce_editor_i18n.h"
#include <jce/tools/jce_imgui.hpp>
#include <algorithm>
#include <cmath>
#include <cstdio>

namespace {
struct Key {
    float left, right;
    float lane_left, lane_right;
    bool black;
};

struct Keyboard {
    int low, high;
    Key keys[128];
};

bool black_key(int key)
{
    constexpr unsigned mask = (1u << 1) | (1u << 3) | (1u << 6) | (1u << 8) | (1u << 10);
    return (mask & (1u << (key % 12))) != 0;
}

Keyboard keyboard(const JceMidiRollInfo &info, float left, float width)
{
    // Frame whole octaves around authored pitches, with three octaves for a solo part.
    Keyboard kb{};
    kb.low = info.min_key / 12 * 12;
    kb.high = std::min(127, (info.max_key / 12 + 1) * 12 - 1);
    while (kb.high - kb.low < 35) {
        if (kb.low > 0) kb.low -= 12;
        if (kb.high < 127 && kb.high - kb.low < 35) kb.high = std::min(127, kb.high + 12);
    }
    int count = 0;
    for (int i = kb.low; i <= kb.high; ++i)
        if (!black_key(i)) ++count;
    const float step = width / static_cast<float>(count);
    int white = 0;
    for (int i = kb.low; i <= kb.high; ++i) {
        const float x = left + static_cast<float>(white) * step;
        const bool black = black_key(i);
        kb.keys[i] = black ? Key{x - step * 0.31f, x + step * 0.31f, 0, 0, true}
                           : Key{x, x + step, 0, 0, false};
        if (!black) ++white;
    }
    // Physical black keys overlap neighboring white keys. Descending semitone
    // lanes meet halfway between key centers so adjacent chord notes stay distinct.
    kb.keys[kb.low].lane_left = left;
    for (int i = kb.low + 1; i <= kb.high; ++i) {
        Key &previous = kb.keys[i-1];
        Key &next = kb.keys[i];
        previous.lane_right = next.lane_left =
            0.25f * (previous.left + previous.right + next.left + next.right);
    }
    kb.keys[kb.high].lane_right = left + width;
    return kb;
}

ImU32 note_color(const JceMidiRollNote &n)
{
    // Keep percussion distinct and each channel/track pair stable between frames.
    if (n.channel == 9) return IM_COL32(245, 184, 88, 255);
    const float hue = std::fmod(0.54f + n.channel * 0.618034f + (n.track % 11) * 0.071f, 1.0f);
    return ImColor::HSV(hue, 0.54f + n.velocity * (0.18f / 127.0f),
                        0.76f + n.velocity * (0.22f / 127.0f));
}

void draw_keys(ImDrawList *dl, const Keyboard &kb, const ImU32 active[128], float y, float h)
{
    for (int pass = 0; pass < 2; ++pass) {
        for (int i = kb.low; i <= kb.high; ++i) {
            const Key &k = kb.keys[i];
            if (k.black != (pass != 0)) continue;
            const float bottom = y + (k.black ? h * 0.62f : h);
            const float gap = std::min(1.0f, (k.right - k.left) * 0.12f);
            ImU32 fill = k.black ? IM_COL32(38, 43, 53, 255) : IM_COL32(216, 222, 225, 255);
            dl->AddRectFilled(ImVec2(k.left, y), ImVec2(k.right - gap, bottom), active[i] ? active[i] : fill);
            if (i % 12 == 0) {
                char name[16];
                std::snprintf(name, sizeof(name), "C%d", i / 12 - 1);
                const ImVec2 size = ImGui::CalcTextSize(name);
                if (size.x + 2.0f <= k.right - k.left)
                    dl->AddText(ImVec2(k.left + 1, bottom - size.y), IM_COL32(35, 42, 50, 255), name);
            }
        }
    }
}
} // namespace

FvMidiRollSeek fv_draw_midi_roll(FvMidiRollView &view, JceAudioFile *file,
                                  const JceMidiRollInfo &info, double now, double duration)
{
    if (!info.note_count || !info.sample_rate) {
        ImGui::TextDisabled("%s", jce_editor_i18n("viewer.midi.empty"));
        return {};
    }
    if (view.horizon <= 0.0) view.horizon = 5.0;
    const float font = ImGui::GetFontSize();
    const ImVec2 pos = ImGui::GetCursorScreenPos();
    const ImVec2 avail = ImGui::GetContentRegionAvail();
    const ImVec2 size(std::max(1.0f, avail.x), std::max(8.0f * font, avail.y));
    const float keyboard_h = font * 2.05f;
    const float strike = pos.y + size.y - keyboard_h;
    const float field_h = strike - pos.y;

    ImGui::InvisibleButton("##midi_roll", size);
    if (!ImGui::IsItemVisible() && !ImGui::IsItemActive()) return {};
    ImGui::SetItemKeyOwner(ImGuiKey_MouseWheelY);
    if (ImGui::IsItemHovered()) {
        const float wheel = ImGui::GetIO().MouseWheel;
        if (wheel != 0.0f) view.horizon = std::clamp(view.horizon * std::pow(0.8, wheel), 1.0, 30.0);
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayNormal | ImGuiHoveredFlags_Stationary))
            ImGui::SetTooltip("%s", jce_editor_i18n("viewer.midi.rollHint"));
    }
    if (ImGui::IsItemActivated()) {
        view.drag_time = now;
        view.drag_y = ImGui::GetMousePos().y;
    }
    FvMidiRollSeek seek{};
    if (ImGui::IsItemActive()) {
        seek.dragging = true;
        seek.seconds = std::clamp(view.drag_time + (view.drag_y - ImGui::GetMousePos().y)
                                  * view.horizon / field_h, 0.0, duration);
        now = seek.seconds;
    }

    const float right = pos.x + size.x;
    const Keyboard kb = keyboard(info, pos.x, size.x);
    ImDrawList *dl = ImGui::GetWindowDrawList();
    dl->PushClipRect(pos, ImVec2(right, pos.y + size.y), true);
    dl->AddRectFilled(pos, ImVec2(right, pos.y + size.y), IM_COL32(23, 27, 36, 255));
    for (int i = kb.low; i <= kb.high; ++i) {
        const Key &k = kb.keys[i];
        if (k.black) {
            dl->AddRectFilled(ImVec2(k.left, pos.y), ImVec2(k.right, strike), IM_COL32(27, 32, 42, 255));
        } else if (i % 12 == 0) {
            dl->AddLine(ImVec2(k.left, pos.y), ImVec2(k.left, strike), IM_COL32(66, 74, 85, 255));
        }
    }
    const double grid = view.horizon <= 3.0 ? 0.5 : (view.horizon <= 10.0 ? 1.0 : 5.0);
    for (double time = std::ceil(now / grid) * grid; time < now + view.horizon; time += grid) {
        const float y = strike - static_cast<float>((time - now) / view.horizon) * field_h;
        dl->AddLine(ImVec2(pos.x, y), ImVec2(right, y), IM_COL32(53, 60, 72, 255));
    }

    constexpr size_t capacity = 1024;
    static_assert(capacity * sizeof(JceMidiRollNote) <= 16u * 1024u);
    JceMidiRollNote notes[capacity];
    bool dense = false;
    const size_t count = jce_audio_file_midi_notes(file, now, now + view.horizon, notes, capacity, &dense);
    ImU32 active[128]{};
    const double frame = std::round(now * info.sample_rate);
    for (size_t i = 0; i < count; ++i) {
        const JceMidiRollNote &n = notes[i];
        const Key &key = kb.keys[n.key];
        const double scale = field_h / (view.horizon * info.sample_rate);
        const float y1 = std::clamp(strike - static_cast<float>((n.start_frame - frame) * scale), pos.y, strike);
        const float y0 = std::max(pos.y, std::min(y1 - 1.5f,
            strike - static_cast<float>((n.end_frame - frame) * scale)));
        const float gap = std::min(1.5f, (key.lane_right - key.lane_left) * 0.08f);
        const ImU32 color = note_color(n);
        dl->AddRectFilled(ImVec2(key.lane_left + gap, y0), ImVec2(key.lane_right - gap, y1), color);
        if (n.start_frame <= frame && frame < n.end_frame) active[n.key] = color;
    }
    if (dense) {
        // A wide window may fill the draw budget with future notes. Query the cursor separately.
        const size_t down = jce_audio_file_midi_notes(file, frame / info.sample_rate,
            (frame + 1.0) / info.sample_rate, notes, capacity, nullptr);
        for (size_t i = 0; i < down; ++i)
            if (notes[i].start_frame <= frame && frame < notes[i].end_frame)
                active[notes[i].key] = note_color(notes[i]);
    }
    draw_keys(dl, kb, active, strike, keyboard_h);
    dl->AddLine(ImVec2(pos.x, strike), ImVec2(right, strike), IM_COL32(255, 225, 162, 255), 2.0f);
    if (dense) {
        const char *notice = jce_editor_i18n("viewer.midi.dense");
        const ImVec2 text = ImGui::CalcTextSize(notice);
        dl->AddRectFilled(pos, ImVec2(pos.x + text.x + 8, pos.y + text.y + 6), IM_COL32(25, 30, 38, 238));
        dl->AddText(ImVec2(pos.x + 4, pos.y + 3), IM_COL32(244, 232, 206, 255), notice);
    }
    dl->PopClipRect();
    return seek;
}
