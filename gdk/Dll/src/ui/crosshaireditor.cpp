// Custom Crosshair -> "Edit crosshair": the pixel editor over the panel. Canvas on the left, everything else beside it.
#include "ui.h"
#include "crosshairpixels.h"

namespace Ui
{
    namespace
    {
        enum { kDraw, kErase, kFill };
        float s_editorT = 0.f;
        int s_tool = kDraw, s_mirror = 0; // 0 off, 1 left and right, 2 all four sides
        Setting s_brush = Setting::MakeColor("Drawing color", IM_COL32(255, 255, 255, 255), true).Label("Color");
        std::vector<CrosshairPixels> s_undo;
        int s_lastX = -1, s_lastY = -1; // the stroke's last pixel
        ImVec4 s_canvas{};              // x, y, pixel size, pixels per side (tests)

        void Remember()
        {
            if (!s_undo.empty() && s_undo.back() == OwnCrosshair::Pixels()) return;
            if (s_undo.size() >= 100) s_undo.erase(s_undo.begin());
            s_undo.push_back(OwnCrosshair::Pixels());
        }

        // The pixel and its mirror images.
        template <class F>
        void Mirrored(int x, int y, F&& put)
        {
            const int n = OwnCrosshair::Pixels().size - 1;
            put(x, y);
            if (s_mirror) put(n - x, y);
            if (s_mirror == 2) put(x, n - y), put(n - x, n - y);
        }

        void Stroke(int x0, int y0, int x1, int y1, ImU32 color) // every pixel between two mouse positions
        {
            const int steps = std::max({std::abs(x1 - x0), std::abs(y1 - y0), 1});
            for (int i = 0; i <= steps; ++i)
                Mirrored(x0 + int(std::lround(float(x1 - x0) * i / steps)), y0 + int(std::lround(float(y1 - y0) * i / steps)),
                         [&](int x, int y) { OwnCrosshair::Pixels().Set(x, y, color); });
        }

        void Canvas(ImVec2 at, float side)
        {
            CrosshairPixels& pic = OwnCrosshair::Pixels();
            ImDrawList* dl = ImGui::GetWindowDrawList();
            const int n = pic.size;
            const float cell = std::floor(side / n), w = cell * n;
            const ImVec2 p = {std::round(at.x + (side - w) * 0.5f), std::round(at.y + (side - w) * 0.5f)}, q = {p.x + w, p.y + w};
            s_canvas = {p.x, p.y, cell, float(n)};

            ImGui::SetCursorScreenPos(p);
            ImGui::InvisibleButton("##canvas", {w, w}, ImGuiButtonFlags_MouseButtonLeft | ImGuiButtonFlags_MouseButtonRight);
            const ImVec2 mouse = ImGui::GetIO().MousePos;
            const int x = int(std::floor((mouse.x - p.x) / cell)), y = int(std::floor((mouse.y - p.y) / cell));
            if (ImGui::IsItemActive())
            {
                const bool begins = ImGui::IsItemActivated(), erase = s_tool == kErase || ImGui::IsMouseDown(ImGuiMouseButton_Right);
                const ImU32 color = erase ? 0 : s_brush.color;
                if (begins) Remember(), s_lastX = x, s_lastY = y;
                if (s_tool != kFill || erase) Stroke(s_lastX, s_lastY, x, y, color);
                else if (begins) Mirrored(x, y, [&](int fx, int fy) { pic.Fill(fx, fy, color); });
                s_lastX = x, s_lastY = y;
                OwnCrosshair::Changed();
            }

            dl->AddRectFilled(p, q, Fade(kBg0));
            const float mid = float(n / 2) * cell; // the middle row and column: where the crosshair points
            dl->AddRectFilled({p.x + mid, p.y}, {p.x + mid + cell, q.y}, Fade(A1(0.09f)));
            dl->AddRectFilled({p.x, p.y + mid}, {q.x, p.y + mid + cell}, Fade(A1(0.09f)));
            pic.Rects([](int, int, int, int) { return true; }, [&](int x0, int y0, int x1, int y1, ImU32 c) {
                dl->AddRectFilled({p.x + x0 * cell, p.y + y0 * cell}, {p.x + x1 * cell, p.y + y1 * cell}, Fade(c));
            });
            for (int i = 1; i < n; ++i)
            {
                dl->AddRectFilled({p.x + i * cell, p.y}, {p.x + i * cell + 1.f, q.y}, Fade(kLine));
                dl->AddRectFilled({p.x, p.y + i * cell}, {q.x, p.y + i * cell + 1.f}, Fade(kLine));
            }
            dl->AddRect({p.x - 1.f, p.y - 1.f}, {q.x + 1.f, q.y + 1.f}, Fade(kLine2));
            if (ImGui::IsItemHovered() && pic.Inside(x, y))
                Mirrored(x, y, [&](int hx, int hy) {
                    const ImVec2 a = {p.x + hx * cell, p.y + hy * cell}, b = {a.x + cell + 1.f, a.y + cell + 1.f};
                    dl->AddRect(a, b, Fade(IM_COL32(0, 0, 0, 160)), 0.f, 0, 3.f);
                    dl->AddRect(a, b, Fade(s_tool == kErase ? kDanger : IM_COL32_WHITE));
                });
        }
    }

    void CrosshairEditorDebug() // clawz.page "crosshairpixels"
    {
        Log("crosshair: canvas %.0f %.0f pixel %.0f, %s", s_canvas.x, s_canvas.y, s_canvas.z, OwnCrosshair::Pixels().Encode().c_str());
    }

    void CrosshairEditorWindow(ImVec2 panelPos, ImVec2 panelSize, float alpha)
    {
        if (s_editing != &OwnCrosshair::Owner() || !OwnCrosshair::Chosen()) s_crosshairOpen = false;
        if (!s_crosshairOpen && s_picker == &s_brush) s_picker = nullptr;
        ImRect area;
        if (!BeginOverlay("##clawzcrosshair", "Edit crosshair", "Draw it pixel by pixel. Right click erases.", s_crosshairOpen, s_editorT, panelPos, panelSize, alpha, area, {880.f, 600.f})) return;
        CrosshairPixels& pic = OwnCrosshair::Pixels();
        const float buttonH = 32.f, side = std::min(area.GetHeight() - buttonH - 10.f, area.GetWidth() - 320.f);
        Canvas(area.Min, side);
        {
            const float half = std::floor((side - 8.f) * 0.5f), y = area.Min.y + side + 10.f, sa = ImGui::GetStyle().Alpha;
            if (s_undo.empty()) ImGui::GetStyle().Alpha *= 0.45f;
            const bool undo = GhostButton("##undo", "Undo", {area.Min.x, y}, {half, buttonH}, 0xE7A7);
            ImGui::GetStyle().Alpha = sa;
            if (undo && !s_undo.empty()) pic = s_undo.back(), s_undo.pop_back(), OwnCrosshair::Changed();
            if (GhostButton("##clear", "Clear", {area.Min.x + half + 8.f, y}, {side - half - 8.f, buttonH}, 0xE74D)) Remember(), pic.Clear(), OwnCrosshair::Changed();
        }

        const float cw = BeginOverlayList({area.Min.x + side + 20.f, area.Min.y, area.Max.x, area.Max.y}), choices = 212.f;
        PreviewBlock(OwnCrosshair::Owner(), cw, 110.f);
        static const std::vector<const char*> tools = {"Draw", "Erase", "Fill"}, mirrors = {"Off", "Sides", "All"}, sizes = {"15", "23", "31"},
                                              shapes = {"Cross", "Dot", "Circle", "T"};
        if (const int hit = ChoiceInline("##tool", "Tool", tools, s_tool, 0.f, cw, choices); hit >= 0) s_tool = hit;
        ColorRow(s_brush, cw);
        if (const int hit = ChoiceInline("##mirror", "Mirror", mirrors, s_mirror, 0.f, cw, choices); hit >= 0) s_mirror = hit;
        const int now = int(std::ranges::find(CrosshairPixels::kSizes, pic.size) - CrosshairPixels::kSizes);
        if (const int hit = ChoiceInline("##canvassize", "Canvas", sizes, now, 0.f, cw, choices); hit >= 0 && hit != now)
        {
            Remember();
            if (!pic.Fits(CrosshairPixels::kSizes[hit])) NotifyInfo("Crosshair cut off", "Undo brings it back", 0xE7BA /* warning */, 3.f);
            pic.Resize(CrosshairPixels::kSizes[hit]);
            OwnCrosshair::Changed();
        }
        if (const int hit = ChoiceInline("##shape", "Start with", shapes, -1, 0.f, cw, choices); hit >= 0)
            Remember(), pic.Draw(static_cast<CrosshairPixels::Shape>(hit), s_brush.color), OwnCrosshair::Changed();
        SliderRow(OwnCrosshair::PixelSize(), cw);
        EndOverlayList();
        EndOverlay();
    }
}
