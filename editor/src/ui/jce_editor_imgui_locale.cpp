#include "jce_editor_imgui_locale.h"

#include "jce_editor_short_label.h"
#include "core/jce_editor_i18n.h"

#include <jce/tools/jce_imgui_internal.h>
#include <cstring>

namespace {

struct Message {
    ImGuiLocKey slot;
    const char *key;
    const char *suffix;
};

/* ImGui uses the invisible suffixes to persist menu IDs across locales.
 * The version entry belongs to the toolkit and is supplied by ImGui. */
constexpr Message messages[] = {
    {ImGuiLocKey_TableSizeOne,          "imgui.tableSizeOne",        "###SizeOne"},
    {ImGuiLocKey_TableSizeAllFit,       "imgui.tableSizeAllFit",     "###SizeAll"},
    {ImGuiLocKey_TableSizeAllDefault,   "imgui.tableSizeAllDefault", "###SizeAll"},
    {ImGuiLocKey_TableResetOrder,       "imgui.tableResetOrder",     "###ResetOrder"},
    {ImGuiLocKey_WindowingMainMenuBar,  "imgui.windowingMainMenuBar", nullptr},
    {ImGuiLocKey_WindowingPopup,        "imgui.windowingPopup",       nullptr},
    {ImGuiLocKey_WindowingUntitled,     "imgui.windowingUntitled",    nullptr},
    {ImGuiLocKey_OpenLink_s,            "imgui.openLink",             nullptr},
    {ImGuiLocKey_CopyLink,              "imgui.copyLink",            "###CopyLink"},
    {ImGuiLocKey_DockingHideTabBar,     "imgui.dockingHideTabBar",   "###HideTabBar"},
    {ImGuiLocKey_DockingHoldShiftToDock, "imgui.dockingHoldShiftToDock", nullptr},
    {ImGuiLocKey_DockingDragToUndockOrMoveNode, "imgui.dockingDragGroup", nullptr},
};

struct LocaleMessages {
    const char *defaults[IM_ARRAYSIZE(messages)];
    ImGuiTextBuffer strings[IM_ARRAYSIZE(messages)];
};

void destroy_messages(ImGuiContext *, ImGuiContextHook *hook)
{
    IM_DELETE(static_cast<LocaleMessages *>(hook->UserData));
}

LocaleMessages *context_messages(ImGuiContext *context)
{
    for (const ImGuiContextHook &hook : context->Hooks)
        if (hook.Callback == destroy_messages)
            return static_cast<LocaleMessages *>(hook.UserData);

    auto *owned = IM_NEW(LocaleMessages)();
    for (int i = 0; i < IM_ARRAYSIZE(messages); ++i)
        owned->defaults[i] = ImGui::LocalizeGetMsg(messages[i].slot);
    ImGuiContextHook hook;
    hook.Type = ImGuiContextHookType_Shutdown;
    hook.Callback = destroy_messages;
    hook.UserData = owned;
    ImGui::AddContextHook(context, &hook);
    return owned;
}

/* TextLinkOpenURL passes just one URL to this printf-format tooltip.
 * A locally edited catalog can be loaded without passing the source audit. */
bool valid_link_format(const char *text)
{
    unsigned strings = 0;
    for (const char *p = text; (p = std::strchr(p, '%')) != nullptr; ++p) {
        ++p;
        if (*p == 's') ++strings;
        else if (*p != '%') return false;
    }
    return strings == 1;
}

} // namespace

void ed_apply_imgui_locale()
{
    ImGuiContext *context = ImGui::GetCurrentContext();
    if (!context) return;
    LocaleMessages *owned = context_messages(context);
    ImGuiLocEntry entries[IM_ARRAYSIZE(messages)];
    for (int i = 0; i < IM_ARRAYSIZE(messages); ++i) {
        const Message &msg = messages[i];
        const char *label = jce_editor_i18n_or(msg.key, "");
        entries[i] = {msg.slot, owned->defaults[i]};
        if (!*label || (msg.slot == ImGuiLocKey_OpenLink_s && !valid_link_format(label)))
            continue;
        ImGuiTextBuffer &buffer = owned->strings[i];
        buffer.Buf.resize(0);
        char shaped[256];
        const bool window = msg.slot == ImGuiLocKey_WindowingMainMenuBar ||
                            msg.slot == ImGuiLocKey_WindowingPopup ||
                            msg.slot == ImGuiLocKey_WindowingUntitled;
        if (window) buffer.append("(");
        buffer.append(ed_arabic_short_label(label, shaped, sizeof(shaped)));
        if (window) buffer.append(")");
        if (msg.suffix) buffer.append(msg.suffix);
        entries[i].Text = buffer.c_str();
    }
    ImGui::LocalizeRegisterEntries(entries, IM_ARRAYSIZE(entries));
}
