// Form widgets for modules' own settings pages (form.h).
#include "ui.h"
#include "form.h"

namespace Theme
{
    using namespace Ui;

    namespace
    {
        constexpr float kFieldH = 32.f, kFieldPad = 10.f;

        int FieldFilter(ImGuiInputTextCallbackData* data)
        {
            const ImWchar c = data->EventChar;
            if (data->UserData) return (c >= '0' && c <= '9') || c == '-' || c == '.' ? 0 : 1;
            return c < 32 || c == '|' ? 1 : 0; // '|' separates the fields in the modules' own files
        }
    }

    void BeginCard(float width) { BeginGroup(width); }
    void EndCard(bool scrollTo)
    {
        EndGroup();
        if (scrollTo) ImGui::ScrollToItem(ImGuiScrollFlags_KeepVisibleEdgeY);
    }
    float CardInner(float width) { return width - 28.f; }

    bool TextField(const char* id, const char* label, const char* hint, char* buf, size_t size, float width, bool digits, bool wrong, bool focus)
    {
        ImDrawList* dl = ImGui::GetWindowDrawList();
        const ImVec2 p = ImGui::GetCursorScreenPos(), q = {p.x + width, p.y + kFieldH};
        const float mid = p.y + kFieldH * 0.5f, labelW = label ? TextSize(s_fontMono, 11.f, label).x + 8.f : 0.f;
        ImGui::PushID(id);
        const bool active = ImGui::GetActiveID() == ImGui::GetID("##field");
        dl->AddRectFilled(p, q, Fade(kPanel), 8.f);
        dl->AddRect(p, q, Fade(wrong ? kDanger : active ? A1(0.8f) : kLine2), 8.f);
        if (label) dl->AddText(s_fontMono, 11.f, {p.x + kFieldPad, std::round(mid - TextSize(s_fontMono, 11.f, label).y * 0.5f)}, Fade(kT3), label);
        ImGui::PushStyleColor(ImGuiCol_FrameBg, IM_COL32(0, 0, 0, 0));
        ImGui::PushStyleColor(ImGuiCol_TextSelectedBg, A1(0.35f));
        ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, {0, 4});
        ImGui::SetCursorScreenPos({p.x + kFieldPad + labelW, std::round(mid - ImGui::GetFrameHeight() * 0.5f)});
        ImGui::SetNextItemWidth(width - kFieldPad * 2.f - labelW);
        if (focus) ImGui::SetKeyboardFocusHere();
        const bool enter = ImGui::InputTextWithHint("##field", hint, buf, size,
                                                    ImGuiInputTextFlags_EnterReturnsTrue | ImGuiInputTextFlags_AutoSelectAll | ImGuiInputTextFlags_CallbackCharFilter,
                                                    FieldFilter, digits ? buf : nullptr);
        ImGui::PopStyleVar();
        ImGui::PopStyleColor(2);
        ImGui::PopID();
        ImGui::SetCursorScreenPos(p);
        ImGui::Dummy({width, kFieldH});
        return enter;
    }

    void KeyField(const char* id, const char* title, int& key, float& hover, float width)
    {
        KeyRow(id, title, nullptr, key, hover, width, KeyConflictText(&key, key));
    }
    const char* KeyText(int key)
    {
        static char name[48];
        KeyName(key, name, sizeof name);
        return name;
    }

    int Choice(const char* id, const std::vector<const char*>& items, int selected, float width) { return Segmented(id, items, selected, width, 26.f); }

    int Buttons(const char* id, const char* primary, const char* secondary, float width)
    {
        const ImVec2 p = ImGui::GetCursorScreenPos();
        const float w = std::floor((width - 8.f) * 0.5f);
        int result = 0;
        ImGui::PushID(id);
        if (PillButton("##secondary", secondary, p, w, false)) result = 2;
        if (PillButton("##primary", primary, {p.x + width - w, p.y}, w, true)) result = 1;
        ImGui::PopID();
        ImGui::SetCursorScreenPos(p);
        ImGui::Dummy({width, 28.f});
        return result;
    }
}
