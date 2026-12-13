/*
 * jce_fv_image.cpp  Image sub-viewer with zoom, pan, and checkered background.
 *
 * Reference: Java ImageViewerWindow.
 *
 * Controls:
 *   - Mouse wheel: zoom in/out
 *   - Middle-click drag: pan image
 *   - Toolbar: zoom, Fit, 1:1 and 90-degree left/right rotation
 */

#include "jce_fv_common.h"
#include "ui/jce_theme_palette.h"
#include "core/jce_editor_config.h"

/* ══════════════════════════════════════════════════════════════════════
 *  RENDER
 * ══════════════════════════════════════════════════════════════════════ */

void fv_render_image(FvTab *tab)
{
    int rotate = 0;
    const bool has_image = jce_texture_valid(tab->gpu_tex) && tab->img_w > 0 && tab->img_h > 0;
    /* ── Toolbar ─────────────────────────────────────────────────── */
    {
        /* Open in the user's configured external image editor
           (Preferences > External Tools); empty falls back to revealing the
           file in the OS file manager. */
        if (ImGui::Button(jce_editor_i18n("viewer.openExternal"))) {
            JceEditorConfig cfg;
            jce_editor_config_load(&cfg);
            if (!jce_host_open_in_editor(cfg.external_image_editor, tab->path))
                jce_host_reveal_path(tab->path);
        }
        ImGui::SameLine();
        ImGui::TextColored(JCE_COLOR_TEXT_SECONDARY,
            "%s  |  %d x %d  |  %.1f KB",
            tab->display_name, tab->img_w, tab->img_h,
            (double)tab->file_size / 1024.0);

        /* Zoom controls */
        ImGui::SameLine();
        ImGui::SetNextItemWidth(100);
        float zoom_pct = tab->zoom * 100.0f;
        if (ImGui::SliderFloat("##zoom", &zoom_pct, 10.0f, 1000.0f, "%.0f%%")) {
            tab->zoom = zoom_pct / 100.0f;
            if (tab->zoom < 0.1f) tab->zoom = 0.1f;
            if (tab->zoom > 10.0f) tab->zoom = 10.0f;
        }
        ImGui::SameLine();
        if (ImGui::SmallButton(jce_editor_i18n("viewer.fitToWindow"))) {
            tab->zoom = 0.0f;  /* Fit against the actual canvas after the toolbar. */
        }
        ImGui::SameLine();
        if (ImGui::SmallButton("1:1")) {
            FvZoomable zp{};
            zp.zoom  = &tab->zoom;
            zp.pan_x = &tab->pan_x;
            zp.pan_y = &tab->pan_y;
            fv_zoomable_one_to_one(&zp);
        }
    }

    ImGui::BeginDisabled(!has_image);
    if (ImGui::SmallButton(jce_editor_i18n("viewer.rotateLeft"))) rotate = -1;
    ImGui::SameLine();
    if (ImGui::SmallButton(jce_editor_i18n("viewer.rotateRight"))) rotate = 1;
    ImGui::EndDisabled();
    ImGui::SameLine();
    ImGui::BeginDisabled(!jce_file_viewer_cursor_available(tab->path));
    if (ImGui::SmallButton(jce_editor_i18n(jce_file_viewer_cursor_enabled(tab->path)
            ? "viewer.cursorStop" : "viewer.cursorPreview")))
        if (!jce_file_viewer_cursor_toggle(tab->path))
            ImGui::OpenPopup("##cursorPreviewFailed");
    ImGui::EndDisabled();
    if (ImGui::BeginPopup("##cursorPreviewFailed")) {
        ImGui::TextWrapped("%s", jce_editor_i18n("viewer.cursorFailed"));
        ImGui::EndPopup();
    }
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
        ImGui::SetTooltip("%s", jce_editor_i18n("viewer.cursorHint"));
    ImGui::Separator();

    /* ── Image Display (shared zoomable canvas) ──────────────────── */
    if (has_image) {
        FvZoomable zp{};
        zp.tex         = tab->gpu_tex;
        zp.content_w   = tab->img_w;
        zp.content_h   = tab->img_h;
        zp.zoom        = &tab->zoom;
        zp.pan_x       = &tab->pan_x;
        zp.pan_y       = &tab->pan_y;
        zp.allow_double_click_toggle = true;
        zp.matte_color = jce_theme::canvas_bg();
        zp.quarter_turns = tab->image_quarter_turns;
        if (rotate) {
            fv_zoomable_rotate(&zp, rotate, ImGui::GetContentRegionAvail());
            tab->image_quarter_turns = zp.quarter_turns;
        }
        fv_render_zoomable(&zp);
        jce_file_viewer_cursor_visit(tab->path, ImGui::IsItemHovered());
    } else {
        /* Fallback: texture not loaded */
        ImGui::Spacing();
        ImGui::TextColored(JCE_COLOR_TEXT_SECONDARY, "%s",
            jce_editor_i18n("viewer.imageLoadFailed"));
        if (tab->img_w == 0 && fv_is_heif_ext(tab->ext))
            ImGui::TextWrapped("%s", jce_editor_i18n("viewer.heifDecodeHint"));

        ImGui::Spacing();
        ImGui::TextColored(JCE_COLOR_ACCENT, "%s", jce_editor_i18n("viewer.textureInfo"));
        ImGui::Separator();
        ImGui::Columns(2, "##imginfo", false);
        ImGui::SetColumnWidth(0, 120);
        ImGui::TextColored(JCE_COLOR_TEXT_SECONDARY, "%s:", jce_editor_i18n("viewer.fileSize"));
        ImGui::NextColumn();
        if (tab->file_size >= 1024 * 1024)
            ImGui::Text("%.2f MB", (double)tab->file_size / (1024.0 * 1024.0));
        else
            ImGui::Text("%.1f KB", (double)tab->file_size / 1024.0);
        ImGui::NextColumn();
        ImGui::TextColored(JCE_COLOR_TEXT_SECONDARY, "%s:", jce_editor_i18n("viewer.path"));
        ImGui::NextColumn(); ImGui::TextWrapped("%s", tab->path); ImGui::NextColumn();
        ImGui::Columns(1);
    }
}
