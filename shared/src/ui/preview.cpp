// Inspector preview: live module preview (Module::HasPreview / OnPreview) at the top of the inspector.
#include "ui.h"

namespace Ui
{
    namespace
    {
        float s_previewDrag = 0.f; // distance dragged since the press (a short one is a click)
        // dark (dot grid), light, sky, grass
        const ImU32 kPreviewBgs[] = {IM_COL32(13, 13, 19, 255), IM_COL32(214, 216, 222, 255), IM_COL32(121, 166, 255, 255),
                                     IM_COL32(95, 140, 62, 255)};

        void DotGrid(ImDrawList* dl, ImVec2 a, ImVec2 b, ImU32 col)
        {
            const float step = 14.f;
            for (float y = a.y + step * 0.5f; y < b.y; y += step)
                for (float x = a.x + step * 0.5f; x < b.x; x += step) dl->AddRectFilled({x - 0.5f, y - 0.5f}, {x + 0.5f, y + 0.5f}, col);
        }
    }

    void PreviewBlock(Module& m, float width, float kBoxH)
    {
        ImGuiIO& io = ImGui::GetIO();
        ImDrawList* dl = ImGui::GetWindowDrawList();
        std::vector<const char*> choices;
        int def = 0;
        const char* optionLabel = m.PreviewOption(choices, def);
        auto found = s_previewOption.find(m.name);
        int option = found != s_previewOption.end() ? found->second : def;
        if (!choices.empty()) option = std::clamp(option, 0, static_cast<int>(choices.size()) - 1);
        const bool background = m.PreviewBackground();
        const ImVec2 a = ImGui::GetCursorScreenPos(), b = {a.x + width, a.y + kBoxH};

        // Background swatches (top-right corner). Submitted before the preview area so they get the
        // hover/click (ImGui gives overlapping items to the first one submitted); drawn after it.
        constexpr int kBgCount = IM_ARRAYSIZE(kPreviewBgs);
        bool swatchOver[kBgCount] = {};
        auto swatchCenter = [&](int i) { return ImVec2{b.x - 14.f - (kBgCount - 1 - i) * 18.f, a.y + 14.f}; };
        for (int i = 0; background && i < kBgCount; ++i)
        {
            const ImVec2 c = swatchCenter(i);
            ImGui::SetCursorScreenPos({c.x - 8.f, c.y - 8.f});
            ImGui::PushID(i);
            if (ImGui::InvisibleButton("##bg", {16.f, 16.f})) s_previewBg = i;
            swatchOver[i] = ImGui::IsItemHovered();
            ImGui::PopID();
        }

        // Preview area (mouse: drag / click go to the module)
        ImGui::SetCursorScreenPos(a);
        ImGui::InvisibleButton("##previewarea", {width, kBoxH});
        PreviewInput in;
        in.hovered = ImGui::IsItemHovered();
        if (ImGui::IsItemActivated()) s_previewDrag = 0.f;
        if (ImGui::IsItemActive())
        {
            in.dragX = io.MouseDelta.x;
            s_previewDrag += std::fabs(io.MouseDelta.x) + std::fabs(io.MouseDelta.y);
        }
        in.clicked = ImGui::IsItemDeactivated() && s_previewDrag < 4.f && in.hovered;

        const ImU32 bg = background ? kPreviewBgs[s_previewBg] : kPreviewBgs[0];
        dl->AddRectFilled(a, b, Fade(bg), 12.f);
        if (!background || s_previewBg == 0) DotGrid(dl, a, b, Fade(IM_COL32(255, 255, 255, 18)));
        dl->PushClipRect({a.x + 1, a.y + 1}, {b.x - 1, b.y - 1}, true);
        const int vs = dl->VtxBuffer.Size;
        m.OnPreview(dl, a, b, option, in);
        FadeVerts(dl, vs, ImGui::GetStyle().Alpha);
        dl->PopClipRect();
        dl->AddRect(a, b, Fade(kLine), 12.f);

        // Corner labels: PREVIEW (bottom left), the module's hint (bottom right); light backgrounds get dark text.
        const bool light = background && s_previewBg != 0;
        const ImU32 labelCol = light ? IM_COL32(20, 20, 28, 150) : kT3;
        Caps(dl, {a.x + 10.f, b.y - 19.f}, Fade(labelCol), "PREVIEW", 9.5f);
        if (const char* hint = m.PreviewHint(option))
        {
            const ImVec2 hs = TextSize(s_fontRegular, 11.f, hint);
            dl->AddText(s_fontRegular, 11.f, {b.x - 10.f - hs.x, b.y - 20.f}, Fade(labelCol), hint);
        }

        for (int i = 0; background && i < kBgCount; ++i)
        {
            const ImVec2 c = swatchCenter(i);
            if (s_previewBg == i) dl->AddCircle(c, 7.5f, Fade(light ? IM_COL32(20, 20, 28, 200) : kT1), 24, 1.5f);
            else if (swatchOver[i]) dl->AddCircle(c, 7.5f, Fade(light ? IM_COL32(20, 20, 28, 90) : kLine2), 24, 1.5f);
            dl->AddCircleFilled(c, 5.f, Fade(kPreviewBgs[i]), 24);
            dl->AddCircle(c, 5.f, Fade(IM_COL32(255, 255, 255, 50)), 24, 1.f);
        }
        ImGui::SetCursorScreenPos(a);
        ImGui::Dummy({width, kBoxH});

        // The module's option (zoom, block, ...): a segmented control under the box.
        if (optionLabel)
        {
            const ImVec2 p = ImGui::GetCursorScreenPos();
            ImGui::SetCursorPosY(ImGui::GetCursorPosY() - ImGui::GetStyle().ItemSpacing.y + 8.f);
            const float lw = TextSize(s_fontMedium, 12.f, optionLabel).x + 12.f;
            float textW = 0.f;
            for (const char* c : choices) textW = std::max(textW, TextSize(s_fontMedium, 12.f, c).x);
            const bool beside = (width - lw - 6.f - 2.f * (choices.size() - 1)) / choices.size() >= textW + 14.f;
            const float y = ImGui::GetCursorScreenPos().y;
            if (beside)
            {
                const ImVec2 ls = TextSize(s_fontMedium, 12.f, optionLabel);
                dl->AddText(s_fontMedium, 12.f, {p.x, std::round(y + (28.f - ls.y) * 0.5f)}, Fade(kT2), optionLabel);
                ImGui::SetCursorScreenPos({p.x + lw, y});
            }
            const int hit = Segmented("##previewoption", choices, option, beside ? width - lw : width);
            if (hit >= 0) s_previewOption[m.name] = hit;
        }
    }
}
