#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include <doctest.h>

#include "viewers/jce_fv_common.h"

TEST_CASE("Quarter turns preserve the focus of a panned image and refit oriented bounds")
{
    float zoom = 0.0f, x = 0.0f, y = 0.0f;
    FvZoomable view{};
    view.content_w = 200;
    view.content_h = 100;
    view.zoom = &zoom;
    view.pan_x = &x;
    view.pan_y = &y;
    const ImVec2 canvas(120, 80);
    fv_zoomable_fit(&view, canvas);
    CHECK(zoom == doctest::Approx(0.6f));
    fv_zoomable_rotate(&view, 1, canvas);
    CHECK(view.quarter_turns == 1);
    CHECK(zoom == doctest::Approx(0.4f));
    fv_zoomable_one_to_one(&view);
    x = 13.0f;
    y = -7.0f;
    fv_zoomable_rotate(&view, -1, canvas);
    CHECK(view.quarter_turns == 0);
    CHECK(zoom == 1.0f);
    CHECK(x == -7.0f);
    CHECK(y == -13.0f);
    fv_zoomable_rotate(&view, 1, canvas);
    CHECK(x == 13.0f);
    CHECK(y == -7.0f);
}

TEST_CASE("Image quad maps all four texture corners at every orientation")
{
    ImGui::CreateContext();
    ImGuiIO &io = ImGui::GetIO();
    io.IniFilename = nullptr;
    io.DisplaySize = ImVec2(400, 300);
    unsigned char *atlas;
    int width, height;
    io.Fonts->GetTexDataAsRGBA32(&atlas, &width, &height);
    io.Fonts->SetTexID((ImTextureID)1);

    float zoom = 1.0f, x = 0.0f, y = 0.0f;
    FvZoomable view{};
    view.tex.idx = 21;
    view.content_w = 52;
    view.content_h = 28;
    view.zoom = &zoom;
    view.pan_x = &x;
    view.pan_y = &y;
    const int corners[][4] = {{0, 1, 2, 3}, {3, 0, 1, 2}, {2, 3, 0, 1}, {1, 2, 3, 0}};
    const ImVec2 uv[] = {{0,0}, {1,0}, {1,1}, {0,1}};

    for (int step = 0; step <= 4; ++step) {
        ImGui::NewFrame();
        ImGui::SetNextWindowPos(ImVec2(0, 0));
        ImGui::SetNextWindowSize(io.DisplaySize);
        ImGui::Begin("Rotation", nullptr, ImGuiWindowFlags_NoDecoration);
        fv_render_zoomable(&view);
        ImDrawList *dl = ImGui::GetWindowDrawList();
        int images = 0;
        for (const ImDrawCmd &cmd : dl->CmdBuffer) {
            if (cmd.GetTexID() != (ImTextureID)22) continue;
            ++images;
            REQUIRE(cmd.ElemCount == 6);
            const ImDrawVert *v = dl->VtxBuffer.Data + cmd.VtxOffset + dl->IdxBuffer[cmd.IdxOffset];
            CHECK(v[2].pos.x - v[0].pos.x == ((step & 1) ? 28 : 52));
            CHECK(v[2].pos.y - v[0].pos.y == ((step & 1) ? 52 : 28));
            for (int i = 0; i < 4; ++i) {
                CHECK(v[i].uv.x == uv[corners[step % 4][i]].x);
                CHECK(v[i].uv.y == uv[corners[step % 4][i]].y);
            }
        }
        CHECK(images == 1);
        fv_zoomable_rotate(&view, 1, ImVec2(400, 300));
        ImGui::End();
        ImGui::Render();
    }
    ImGui::DestroyContext();
}
