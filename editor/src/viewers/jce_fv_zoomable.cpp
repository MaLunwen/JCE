/*
 * jce_fv_zoomable.cpp  Shared zoomable-image canvas helper.
 *
 * Used by image and video viewers to provide identical pan/zoom UX:
 *   - Mouse wheel : zoom centered on cursor
 *   - Left drag   : pan
 *   - Middle drag : pan (alternate)
 *   - Double LMB  : toggle Fit ↔ 1:1
 *   - Drawn inside an ImGui child window; uses an InvisibleButton to
 *     receive the input regardless of the texture itself being clickable.
 */

#include "jce_fv_common.h"

static const float ZOOM_MIN = 0.05f;
static const float ZOOM_MAX = 16.0f;

static float clamp_zoom(float z)
{
    if (z < ZOOM_MIN) return ZOOM_MIN;
    if (z > ZOOM_MAX) return ZOOM_MAX;
    return z;
}

static ImVec2 oriented_size(const FvZoomable *p)
{
    if (p->quarter_turns & 1) return ImVec2((float)p->content_h, (float)p->content_w);
    return ImVec2((float)p->content_w, (float)p->content_h);
}

static float fit_zoom(const FvZoomable *p, ImVec2 avail)
{
    ImVec2 size = oriented_size(p);
    return clamp_zoom(fminf(avail.x / size.x, avail.y / size.y));
}

void fv_zoomable_fit(const FvZoomable *p, ImVec2 avail)
{
    if (!p || !p->zoom || p->content_w <= 0 || p->content_h <= 0) return;
    *p->zoom = fit_zoom(p, avail);
    if (p->pan_x) *p->pan_x = 0.0f;
    if (p->pan_y) *p->pan_y = 0.0f;
}

void fv_zoomable_one_to_one(const FvZoomable *p)
{
    if (!p || !p->zoom) return;
    *p->zoom = 1.0f;
    if (p->pan_x) *p->pan_x = 0.0f;
    if (p->pan_y) *p->pan_y = 0.0f;
}

/* Keep a fitted image fitted, or rotate the panned view about the canvas
 * centre so the same source pixel remains under that point at manual zoom. */
void fv_zoomable_rotate(FvZoomable *p, int step, ImVec2 avail)
{
    if (!p || !p->zoom || !p->pan_x || !p->pan_y ||
        p->content_w <= 0 || p->content_h <= 0 || (step != -1 && step != 1)) return;
    bool fitted = *p->zoom <= 0.0f ||
        (*p->pan_x == 0.0f && *p->pan_y == 0.0f &&
         fabsf(*p->zoom - fit_zoom(p, avail)) < 0.00001f);
    p->quarter_turns = (p->quarter_turns + step + 4) % 4;
    if (fitted) {
        fv_zoomable_fit(p, avail);
    } else {
        float old_x = *p->pan_x;
        *p->pan_x = (float)-step * *p->pan_y;
        *p->pan_y = (float)step * old_x;
    }
}

void fv_render_zoomable(const FvZoomable *p)
{
    if (!p || !p->zoom || !p->pan_x || !p->pan_y) return;
    if (p->content_w <= 0 || p->content_h <= 0) return;

    ImVec2 avail = ImGui::GetContentRegionAvail();
    if (avail.x < 16.0f) avail.x = 16.0f;
    if (avail.y < 16.0f) avail.y = 16.0f;

    /* Auto-fit on first render (zoom unset). */
    if (*p->zoom <= 0.0f) {
        fv_zoomable_fit(p, avail);
    }

    float zoom = clamp_zoom(*p->zoom);
    *p->zoom = zoom;

    ImVec2 size = oriented_size(p);
    float disp_w = size.x * zoom;
    float disp_h = size.y * zoom;

    ImVec2 origin = ImGui::GetCursorScreenPos();
    ImDrawList *dl = ImGui::GetWindowDrawList();

    uint32_t matte = p->matte_color ? p->matte_color : IM_COL32(20, 20, 24, 255);
    dl->AddRectFilled(origin,
                      ImVec2(origin.x + avail.x, origin.y + avail.y),
                      matte);

    /* Center, then apply pan. */
    float cx = (avail.x - disp_w) * 0.5f + *p->pan_x;
    float cy = (avail.y - disp_h) * 0.5f + *p->pan_y;
    ImVec2 img_pos = ImVec2(origin.x + cx, origin.y + cy);

    if (jce_texture_valid(p->tex)) {
        dl->PushClipRect(origin,
                         ImVec2(origin.x + avail.x, origin.y + avail.y),
                         true);
        const ImVec2 uv[] = { ImVec2(0, 0), ImVec2(1, 0), ImVec2(1, 1), ImVec2(0, 1) };
        const int first = (4 - p->quarter_turns) & 3;
        dl->AddImageQuad((ImTextureID)(uintptr_t)((uint32_t)p->tex.idx + 1u),
                         img_pos, ImVec2(img_pos.x + disp_w, img_pos.y),
                         ImVec2(img_pos.x + disp_w, img_pos.y + disp_h),
                         ImVec2(img_pos.x, img_pos.y + disp_h),
                         uv[first], uv[(first + 1) & 3], uv[(first + 2) & 3], uv[(first + 3) & 3]);
        dl->PopClipRect();
    }

    /* Input layer — invisible button covers the whole canvas. */
    ImGui::InvisibleButton("##fv_zoomable", avail,
                           ImGuiButtonFlags_MouseButtonLeft
                           | ImGuiButtonFlags_MouseButtonMiddle
                           | ImGuiButtonFlags_MouseButtonRight);
    bool hovered = ImGui::IsItemHovered();
    bool active  = ImGui::IsItemActive();

    /* Wheel zoom centered on cursor. */
    if (hovered) {
        float wheel = ImGui::GetIO().MouseWheel;
        if (wheel != 0.0f) {
            float old_zoom = zoom;
            float factor = (wheel > 0.0f) ? 1.15f : (1.0f / 1.15f);
            for (int i = 1; i < (int)fabsf(wheel); ++i) factor *= factor;
            float new_zoom = clamp_zoom(old_zoom * factor);

            /* Keep the pixel under the cursor stationary. */
            ImVec2 mouse = ImGui::GetIO().MousePos;
            float mx = mouse.x - origin.x - avail.x * 0.5f;
            float my = mouse.y - origin.y - avail.y * 0.5f;
            float scale = new_zoom / old_zoom;
            *p->pan_x = (*p->pan_x) * scale + mx * (1.0f - scale);
            *p->pan_y = (*p->pan_y) * scale + my * (1.0f - scale);
            *p->zoom = new_zoom;
        }
    }

    /* Drag pan (left or middle). */
    if (active) {
        if (ImGui::IsMouseDragging(ImGuiMouseButton_Left, 0.0f)) {
            ImVec2 d = ImGui::GetIO().MouseDelta;
            *p->pan_x += d.x;
            *p->pan_y += d.y;
            ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeAll);
        } else if (ImGui::IsMouseDragging(ImGuiMouseButton_Middle, 0.0f)) {
            ImVec2 d = ImGui::GetIO().MouseDelta;
            *p->pan_x += d.x;
            *p->pan_y += d.y;
            ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeAll);
        }
    }

    /* Double-click toggles Fit ↔ 1:1. */
    if (p->allow_double_click_toggle && hovered
        && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left))
    {
        if (fabsf(zoom - 1.0f) < 0.001f) {
            /* Currently 1:1 → fit. */
            fv_zoomable_fit(p, avail);
        } else {
            fv_zoomable_one_to_one(p);
        }
    }
}
