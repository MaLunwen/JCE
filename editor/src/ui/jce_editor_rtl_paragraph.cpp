#include "jce_editor_rtl_paragraph.h"
#include "../text/jce_editor_arabic_label.h"

#include <jce/tools/jce_imgui.hpp>
#include <cstring>

namespace {
struct Word {
    int offset;
    int length;
    float width;
    int spaces;
    bool starts_line;
};

} // namespace

bool ed_draw_arabic_paragraph(const char *logical)
{
    if (!logical || ((unsigned char)*logical != 0xD8 && (unsigned char)*logical != 0xD9))
        return false;
    const float width = ImGui::GetContentRegionAvail().x;
    if (width <= 0) return false;

    /* Ordinary Guide blocks fit on the stack. Validate the entire paragraph
     * before drawing, so an unsupported word cannot leave half a block. */
    Word words[192];
    char glyphs[4096];
    int count = 0, used = 0;
    const float space = ImGui::CalcTextSize(" ").x;
    int lines = 1, spaces = 0;
    float line_width = 0.0f;
    jce_editor_text::ArabicTokenState script;
    const char *p = logical;
    while (*p) {
        if (*p == ' ') { ++spaces; ++p; continue; }
        if (count == IM_ARRAYSIZE(words)) return false;
        const char *end = p;
        while (*end && *end != ' ' && *end != '\n') ++end;
        if (*end == '\n') return false;
        int n = script.shape(p, end, glyphs + used, sizeof(glyphs) - used);
        if (!n) return false;
        float advance = ImGui::CalcTextSize(glyphs + used, glyphs + used + n).x;
        if (advance > width) return false;
        bool wrap = count && line_width + spaces * space + advance > width;
        if (wrap) { ++lines; line_width = 0; spaces = 0; }
        words[count++] = {used, n, advance, spaces, wrap};
        line_width += spaces * space + advance;
        spaces = 0;
        used += n + 1;
        p = end;
    }
    if (!count) return false;

    const ImVec2 start = ImGui::GetCursorScreenPos();
    const float line_height = ImGui::GetTextLineHeight();
    ImGui::Dummy(ImVec2(width, lines * line_height));
    if (!ImGui::IsItemVisible()) return true;
    const ImU32 color = ImGui::GetColorU32(ImGuiCol_Text);
    float right = start.x + width;
    float y = start.y;
    ImDrawList *draw = ImGui::GetWindowDrawList();
    for (int i = 0; i < count; ++i) {
        const Word &word = words[i];
        if (word.starts_line) { right = start.x + width; y += line_height; }
        right -= word.spaces * space + word.width;
        const char *text = glyphs + word.offset;
        draw->AddText(ImVec2(right, y), color, text, text + word.length);
    }
    return true;
}
