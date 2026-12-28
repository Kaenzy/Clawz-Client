// Public menu API (menu.h / theme.h): fonts and style, config, key binding, the per-frame Draw.
// The pieces live in ui/*.cpp (namespace Ui, shared declarations in ui.h).
#include "ui.h"
#include "corewindow.h"
#include "sky.h"
#include "profiler.h"
#include "packs.h"
#include "config.h"

#include "chunkcapture.h"
#include "packruntime.h"
#include "game.h"
#include "camera.h"
#include "blockids.h"
void ChunkAudit(const char* label);     // modules/world/chunkfix.cpp
void TimeChangerPin(float ticks, float step); // modules/world/timechanger.cpp
void ShadersDebugBiome();
void ShadersDebugShadowCull(bool on);
void ShadersDebugHeld(const char* spec);
void ShadersDebugSelectPack(const char* name);
void ShadersDebugOption(const char* text);
void ShadersDebugScreen(const char* name);
void ShadersDebugInstall();
void ChatDebugMessage(const char* text); // modules/hud/chat.cpp
void TabListDebugShow(bool on);         // modules/hud/tablist.cpp
void DebugSetPerspective(int v);        // modules/player/firstpersonbody.cpp

using namespace Ui;

namespace Theme
{
    ImFont* Regular() { return s_fontRegular; }
    ImFont* Semi() { return s_fontSemi; }
    ImFont* Title() { return s_fontTitle; }
    ImFont* Icon() { return s_fontIcon; }
    ImU32 Accent(float alpha) { return A1(alpha); }
    ImU32 Accent2(float alpha) { return A2(alpha); }
    void Notify(const char* title, bool on) { Ui::Notify(title, on); }
    void CatHead(ImDrawList* dl, ImVec2 center, float size, ImU32 head, ImU32 eyes) { Ui::CatHead(dl, center, size, head, eyes); }

    ImVec2 HudPill(ImDrawList* dl, ImVec2 pos, const char* label, const char* value) { return HudPill(dl, pos, label, value, HudPillStyle{}); }

    ImVec2 HudPill(ImDrawList* dl, ImVec2 pos, const char* label, const char* value, const HudPillStyle& st)
    {
        // Text scales with the pill height (30 px = 12 px label, 16 px value).
        const float h = std::round(st.height), k = h / 30.f, pad = std::round(st.padding);
        const float labelSize = std::round(12.f * k), valueSize = std::round(16.f * k);
        const bool showLabel = st.showLabel && label && *label;
        const ImVec2 ls = showLabel ? TextSize(s_fontSemi, labelSize, label) : ImVec2{}, vs = TextSize(s_fontSemi, valueSize, value);
        const float gap = showLabel ? std::round(10.f * k) : 0.f;
        const ImVec2 p = pos, q = {pos.x + pad + ls.x + gap + vs.x + pad, pos.y + h};
        if (!dl) return {q.x - p.x, h};
        const float r = std::clamp(st.radius, 0.f, h * 0.5f);
        if ((st.background >> IM_COL32_A_SHIFT) & 0xFF) dl->AddRectFilled(p, q, st.background, r);
        if (st.border && ((st.borderColor >> IM_COL32_A_SHIFT) & 0xFF)) dl->AddRect(p, q, st.borderColor, r);
        const ImVec2 lp = {std::round(p.x + pad), std::round(p.y + (h - ls.y) * 0.5f + k)};
        const ImVec2 vp = {std::round(p.x + pad + ls.x + gap), std::round(p.y + (h - vs.y) * 0.5f)};
        const ImU32 labelColor = st.labelColor ? st.labelColor : A1();
        if (st.shadow)
        {
            const ImU32 sh = IM_COL32(0, 0, 0, 150);
            if (showLabel) dl->AddText(s_fontSemi, labelSize, {lp.x + 1.f, lp.y + 1.f}, sh, label);
            dl->AddText(s_fontSemi, valueSize, {vp.x + 1.f, vp.y + 1.f}, sh, value);
        }
        if (showLabel) dl->AddText(s_fontSemi, labelSize, lp, labelColor, label);
        dl->AddText(s_fontSemi, valueSize, vp, st.valueColor, value);
        return {q.x - p.x, h};
    }

    void Section(const char* text) { SectionLabel(text); }

    bool Button(const char* id, const char* label, unsigned icon, float width)
    {
        return WideButton(id, label, icon, width, A1(), A2(), false);
    }

    // List rows are cards: title 13 semibold, description 12 dim, 16 px inside.
    namespace
    {
        constexpr float kListH = 46.f, kListPad = 12.f;
        void ListText(const Row& r, float x, const char* title, const char* desc, float right)
        {
            Row shifted = r;
            shifted.p.x = x;
            const float titleH = TextSize(s_fontSemi, 12.5f, "Ag").y, descH = TextSize(s_fontRegular, 11.5f, "Ag").y;
            if (!desc || !*desc)
            {
                TextEllipsis(r.dl, s_fontSemi, 12.5f, {x, std::round(r.mid - titleH * 0.5f)}, Fade(kT1), title, right - x);
                return;
            }
            const float top = std::round(r.mid - (titleH + 2.f + descH) * 0.5f);
            TextEllipsis(r.dl, s_fontSemi, 12.5f, {x, top}, Fade(kT1), title, right - x);
            TextEllipsis(r.dl, s_fontRegular, 11.5f, {x, top + titleH + 2.f}, Fade(kT3), desc, right - x);
        }
    }

    bool ToggleRow(const char* id, const char* title, const char* desc, bool value, float width)
    {
        static std::map<ImGuiID, RowAnim> anim;
        RowAnim& a = anim[ImGui::GetID(id)];
        return SwitchRow(id, title, desc, value, a.sw, a.hover, width) && FlipAllowed(&a);
    }

    int ValueRow(const char* id, const char* title, const std::vector<const char*>& labels, int index, float width)
    {
        const int n = static_cast<int>(labels.size());
        if (n < 2) return index;
        size_t chars = 0;
        for (const char* l : labels) chars += strlen(l);
        if (n <= 4 && chars <= 30)
        {
            const int hit = ChoiceLine(id, title, nullptr, labels, index, width);
            return hit >= 0 ? hit : index;
        }
        static std::map<ImGuiID, Setting> rows;
        Setting& s = rows[ImGui::GetID(id)];
        index = std::clamp(index, 0, n - 1);
        std::string shown; // the value's label as the slider's (argument-free) format
        for (const char* c = labels[index]; *c; ++c) shown += *c, shown += *c == '%' ? "%" : "";
        s.name = id, s.label = title, s.type = Setting::Type::Slider, s.format = shown.c_str();
        s.min = 0.f, s.max = static_cast<float>(n - 1), s.value = static_cast<float>(index);
        SliderRow(s, width);
        s.format = "%.0f"; // `shown` dies here
        return std::clamp(static_cast<int>(std::lround(s.value)), 0, n - 1);
    }

    int ListRow(const char* id, const char* title, const char* desc, ImU32 dot, float& hover, float width, bool deletable, bool editable)
    {
        Row r = BeginRow(id, width, hover, kListH, true, true);
        // Delete button on the right (faint until the row is hovered).
        const float bs = deletable ? 30.f : 0.f;
        ImVec2 bp = {r.q.x - 12.f - bs, r.mid - bs * 0.5f}, bq = {bp.x + bs, bp.y + bs};
        const bool overDelete = deletable && ImGui::IsMouseHoveringRect(bp, bq) && r.hovered;
        if (overDelete) r.dl->AddRectFilled(bp, bq, Fade(WithAlpha(kDanger, 0.16f)), 8.f);
        if (deletable)
            IconText(r.dl, {bp.x + bs * 0.5f, bp.y + bs * 0.5f}, 0xE74D /* trash */, 13.f,
                     Fade(overDelete ? kDanger : WithAlpha(kT3, 0.45f + 0.55f * hover)));
        // Edit button left of it.
        const float ex = bp.x - (editable ? 28.f : 0.f);
        const bool overEdit = editable && r.hovered && !overDelete && ImGui::IsMouseHoveringRect({ex, r.mid - 15.f}, {ex + 28.f, r.mid + 15.f});
        if (overEdit) r.dl->AddRectFilled({ex, r.mid - 15.f}, {ex + 28.f, r.mid + 15.f}, Fade(kS4), 8.f);
        if (editable) IconText(r.dl, {ex + 14.f, r.mid}, 0xE70F /* pencil */, 13.f, Fade(overEdit ? kT1 : WithAlpha(kT3, 0.45f + 0.55f * hover)));
        // Colored dot, then the text block.
        const float dotX = r.p.x + kListPad + 5.f;
        r.dl->AddCircleFilled({dotX, r.mid}, 9.f, Fade(WithAlpha(dot, 0.16f)), 24);
        r.dl->AddCircleFilled({dotX, r.mid}, 4.5f, Fade(dot), 20);
        ListText(r, dotX + 18.f, title, desc, (editable ? ex : deletable ? bp.x : r.q.x - kListPad) - 10.f);
        if (!r.clicked) return 0;
        return overDelete ? 2 : overEdit ? 3 : 1;
    }

    int IconRow(const char* id, ImTextureID icon, const char* title, const char* desc, const unsigned* buttons, int count, bool active,
                float& hover, float width)
    {
        Row r = BeginRow(id, width, hover, kListH, true, true);
        if (active) r.dl->AddRect(r.p, r.q, Fade(A1(0.6f)), 12.f);

        // Buttons on the right, faint until the row is hovered; code point 0 = an empty slot.
        const float bs = 26.f, gap = 2.f;
        int result = r.clicked ? 0 : -1;
        float x = r.q.x - 12.f - bs;
        for (int i = count - 1; i >= 0; --i, x -= bs + gap)
        {
            if (!buttons[i]) continue;
            const ImVec2 bp = {x, r.mid - bs * 0.5f}, bq = {bp.x + bs, bp.y + bs};
            const bool over = r.hovered && ImGui::IsMouseHoveringRect(bp, bq);
            if (over)
            {
                r.dl->AddRectFilled(bp, bq, Fade(kS4), 8.f);
                if (r.clicked) result = i + 1;
            }
            IconText(r.dl, {bp.x + bs * 0.5f, bp.y + bs * 0.5f}, buttons[i], 13.f, Fade(over ? kT1 : WithAlpha(kT3, 0.5f + 0.5f * hover)));
        }
        const float textRight = x + bs - 10.f;

        // Icon tile (or the title's first letter when there is no image).
        const float s = 30.f;
        const ImVec2 ip = {r.p.x + 9.f, r.mid - s * 0.5f}, iq = {ip.x + s, ip.y + s};
        if (icon)
            r.dl->AddImageRounded(icon, ip, iq, {0, 0}, {1, 1}, Fade(IM_COL32_WHITE), 9.f);
        else
        {
            r.dl->AddRectFilled(ip, iq, Fade(active ? A1(0.13f) : kS4), 10.f);
            const char letter[2] = {title && *title ? static_cast<char>(toupper(static_cast<unsigned char>(title[0]))) : '?', 0};
            const ImVec2 ls = TextSize(s_fontSemi, 15.f, letter);
            r.dl->AddText(s_fontSemi, 15.f, {std::round(ip.x + (s - ls.x) * 0.5f), std::round(ip.y + (s - ls.y) * 0.5f)}, Fade(active ? A1() : kT2), letter);
        }
        ListText(r, iq.x + 12.f, title, desc, textRight);
        return result;
    }

    int ActionCard(const char* id, const char* title, const char* desc, const char* primary, const char* secondary, float width)
    {
        static float hover = 0.f;
        Row r = BeginRow(id, width, hover, kListH + 6.f, false, false);
        const ImVec2 after = ImGui::GetCursorScreenPos();
        r.dl->AddRectFilled(r.p, r.q, Fade(A1(0.08f)), 14.f);
        r.dl->AddRect(r.p, r.q, Fade(A1(0.45f)), 14.f);
        // primary / secondary may be null = no button (e.g. while a download runs).
        const float pw = primary ? std::max(TextSize(s_fontSemi, 13.f, primary).x + 28.f, 72.f) : 0.f;
        const float sw = secondary ? std::max(TextSize(s_fontSemi, 13.f, secondary).x + 24.f, 64.f) : 0.f;
        const float y = std::round(r.mid - 14.f), px = r.q.x - (primary ? 10.f : 2.f) - pw, sx = px - 6.f - sw;
        int result = 0;
        ImGui::PushID(id);
        if (primary && PillButton("##primary", primary, {px, y}, pw, true)) result = 1;
        if (secondary && PillButton("##secondary", secondary, {sx, y}, sw, false)) result = 2;
        ImGui::PopID();
        ImGui::SetCursorScreenPos(after);
        ListText(r, r.p.x + kListPad, title, desc, (secondary ? sx : px) - 12.f);
        return result;
    }
}

namespace Menu
{
    void WriteConfig(std::string& out)
    {
        char line[200];
        snprintf(line, sizeof line, "accent=%d\nmenuKey=%d\nparticles=%d\nnotifications=%d\nblur=%d\npreviewBg=%d\nlayout=%d\nmenuSize=%d\n", s_accentIdx,
                 State::menuKey.load(), s_showParticles, s_showToasts, s_backdropBlur, s_previewBg, s_settingsLayout, s_menuSize);
        out += line;
        for (auto& [name, v] : s_previewOption) out += "preview:" + name + "=" + std::to_string(v) + "\n";
    }

    void ReadConfig(const char* key, const char* value)
    {
        const int v = atoi(value);
        if (!strcmp(key, "accent")) s_accentIdx = std::clamp(v, 0, IM_ARRAYSIZE(kAccents) - 1);
        else if (!strcmp(key, "menuKey") && v > 0 && v < 256) State::menuKey = v;
        else if (!strcmp(key, "particles")) s_showParticles = v != 0;
        else if (!strcmp(key, "notifications")) s_showToasts = v != 0;
        else if (!strcmp(key, "blur")) s_backdropBlur = v != 0;
        else if (!strcmp(key, "previewBg")) s_previewBg = std::clamp(v, 0, 3);
        else if (!strcmp(key, "layout")) s_settingsLayout = std::clamp(v, 0, 1);
        else if (!strcmp(key, "menuSize")) s_menuSize = std::clamp(v, 0, 2);
        else if (!strcmp(key, "previewZoom")) s_previewOption["Custom Crosshair"] = v; // older configs
        else if (!strncmp(key, "preview:", 8)) s_previewOption[key + 8] = v;
    }


    void OnBind(int vk)
    {
        if (vk == VK_ESCAPE) { s_bindTarget = nullptr; return; } // cancel
        if (s_bindTarget)
        {
            *s_bindTarget = (vk == VK_BACK || vk == VK_DELETE) ? 0 : vk; // Backspace/Delete clear the bind
            WarnKeyConflict(s_bindTarget, *s_bindTarget);
            s_bindTarget = nullptr;
            return;
        }
        if (vk != VK_BACK && vk != VK_DELETE) State::menuKey = vk, WarnKeyConflict(nullptr, vk); // the menu key can't be cleared
    }

    void Init()
    {
        ImGuiIO& io = ImGui::GetIO();
        io.IniFilename = nullptr;
        io.LogFilename = nullptr;

        // Geist (embedded, ui fonts) with Segoe UI merged behind it for anything Geist lacks (other
        // scripts; Segoe UI Symbol for the hearts and stars servers put in name tags).
        auto resource = [](const char* name, int& size) -> void* {
            HMODULE self = nullptr;
            GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                               reinterpret_cast<LPCSTR>(&Menu::Init), &self);
            HRSRC res = FindResourceA(self, name, MAKEINTRESOURCEA(10)); // RT_RCDATA
            HGLOBAL data = res ? LoadResource(self, res) : nullptr;
            size = res ? static_cast<int>(SizeofResource(self, res)) : 0;
            return data ? LockResource(data) : nullptr;
        };
        auto merge = [&](const char* file) {
            char path[MAX_PATH];
            snprintf(path, sizeof path, "C:\\Windows\\Fonts\\%s", file);
            if (GetFileAttributesA(path) == INVALID_FILE_ATTRIBUTES) return;
            ImFontConfig cfg;
            cfg.MergeMode = true;
            cfg.OversampleH = 2;
            io.Fonts->AddFontFromFileTTF(path, 17.f, &cfg);
        };
        auto font = [&](const char* res, const char* fallback, bool fallbacks) -> ImFont* {
            int size = 0;
            ImFont* f = nullptr;
            if (void* data = resource(res, size); data && size)
            {
                ImFontConfig cfg;
                cfg.FontDataOwnedByAtlas = false; // the DLL's resource memory
                cfg.OversampleH = 2;
                f = io.Fonts->AddFontFromMemoryTTF(data, size, 17.f, &cfg);
            }
            if (!f && fallback)
            {
                char path[MAX_PATH];
                snprintf(path, sizeof path, "C:\\Windows\\Fonts\\%s", fallback);
                if (GetFileAttributesA(path) == INVALID_FILE_ATTRIBUTES) return nullptr;
                ImFontConfig cfg;
                cfg.OversampleH = 2;
                f = io.Fonts->AddFontFromFileTTF(path, 17.f, &cfg);
            }
            if (f && fallbacks)
            {
                merge("segoeui.ttf");
                merge("seguisym.ttf");
            }
            return f;
        };
        s_fontRegular = font("FONT_REGULAR", "segoeui.ttf", true);
        s_fontMedium = font("FONT_MEDIUM", "segoeui.ttf", true);
        s_fontSemi = font("FONT_SEMI", "seguisb.ttf", true);
        s_fontTitle = s_fontSemi;
        s_fontMono = font("FONT_MONO", "consola.ttf", false);
        {
            char path[MAX_PATH] = "C:\\Windows\\Fonts\\SegoeIcons.ttf";
            if (GetFileAttributesA(path) == INVALID_FILE_ATTRIBUTES) snprintf(path, sizeof path, "C:\\Windows\\Fonts\\segmdl2.ttf");
            ImFontConfig cfg;
            cfg.OversampleH = 2;
            if (GetFileAttributesA(path) != INVALID_FILE_ATTRIBUTES) s_fontIcon = io.Fonts->AddFontFromFileTTF(path, 17.f, &cfg);
        }
        if (!s_fontRegular) s_fontRegular = io.Fonts->AddFontDefault();
        if (!s_fontMedium) s_fontMedium = s_fontRegular;
        if (!s_fontSemi) s_fontSemi = s_fontRegular;
        if (!s_fontTitle) s_fontTitle = s_fontSemi;
        if (!s_fontMono) s_fontMono = s_fontRegular;
        if (!s_fontIcon) s_fontIcon = s_fontRegular;
        s_fontIconBig = s_fontIcon;
        Log("fonts: regular=%p medium=%p semi=%p mono=%p icon=%p", s_fontRegular, s_fontMedium, s_fontSemi, s_fontMono, s_fontIcon);

        ImGuiStyle& st = ImGui::GetStyle();
        st.WindowRounding = 18.f;
        st.ChildRounding = 0.f;
        st.FrameRounding = 8.f;
        st.ScrollbarRounding = 8.f;
        st.GrabRounding = 8.f;
        st.WindowBorderSize = 0.f;
        st.ChildBorderSize = 0.f;
        st.FrameBorderSize = 0.f;
        st.WindowPadding = {0, 0};
        st.ItemSpacing = {14, 14};
        st.ScrollbarSize = 5.f;

        ImVec4* c = st.Colors;
        c[ImGuiCol_Text] = ImGui::ColorConvertU32ToFloat4(kText);
        c[ImGuiCol_TextDisabled] = ImGui::ColorConvertU32ToFloat4(kTextDim);
        c[ImGuiCol_WindowBg] = {0, 0, 0, 0};
        c[ImGuiCol_ChildBg] = {0, 0, 0, 0};
        c[ImGuiCol_ScrollbarBg] = {0, 0, 0, 0};
        c[ImGuiCol_ScrollbarGrab] = {1, 1, 1, 0.10f};
        c[ImGuiCol_ScrollbarGrabHovered] = {1, 1, 1, 0.18f};
        c[ImGuiCol_ScrollbarGrabActive] = {1, 1, 1, 0.25f};
    }

#ifdef CLAWZ_DEV
    // Debug aid (with clawz.shot in dllmain): %TEMP%\clawz.page holding a module name opens the menu on
    // that module's settings page ("close" closes the menu), so previews can be checked from outside.
    // Dev builds only (build.bat dev): release builds have no way to be driven from outside.

    // "click:<x>,<y>" clicks in the game's own screens (window pixels). It goes into the game's mouse queue, like the events
    // from its input thread do: the real cursor stays where it is.
    int s_clickFrames = 0;
    short s_clickX = 0, s_clickY = 0;
    void DebugClick()
    {
        if (!s_clickFrames) return;
        using FeedFn = void(__fastcall*)(void* mouse, char button, char down, short x, short y, short dx, short dy, bool force);
        static const auto feed = reinterpret_cast<FeedFn>(Modules::FindPattern("48 8B C4 48 89 58 08 48 89 68 10 48 89 70 18 66 44 89 48 20 57 48 83 EC 60 88 50 E0"));
        static uint8_t* const user = Modules::FindPattern("66 89 4C 24 28 66 89 44 24 20 48 8D 0D ?? ?? ?? ?? E8"); // lea rcx, the mouse
        if (!feed || !user) { s_clickFrames = 0; return Log("click: the game's mouse queue was not found"); }
        void* const mouse = user + 17 + *reinterpret_cast<const int32_t*>(user + 13);
        if (s_clickFrames == 12) feed(mouse, 0, 0, s_clickX, s_clickY, 0, 0, false); // over the button first
        if (s_clickFrames == 7) feed(mouse, 1, 1, s_clickX, s_clickY, 0, 0, false);
        if (s_clickFrames == 4) feed(mouse, 1, 0, s_clickX, s_clickY, 0, 0, false);
        --s_clickFrames;
    }

    void DebugOpenPage()
    {
        DebugClick();
        static ULONGLONG lastCheck = 0;
        if (GetTickCount64() - lastCheck < 250) return;
        lastCheck = GetTickCount64();
        char path[MAX_PATH];
        GetTempPathA(MAX_PATH, path);
        strcat_s(path, "clawz.page");
        FILE* f = nullptr;
        if (fopen_s(&f, path, "rb") != 0 || !f) return;
        char name[512] = {};
        fread(name, 1, sizeof name - 1, f);
        fclose(f);
        DeleteFileA(path);
        for (char* c = name; *c; ++c)
            if (*c == '\r' || *c == '\n') *c = 0;
        int option = -1; // "Name|2" also picks preview option 2
        if (char* bar = strchr(name, '|')) *bar = 0, option = atoi(bar + 1);
        if (!strcmp(name, "close"))
        {
            State::closeRequested = true;
            return;
        }
        if (int x = 0, y = 0; sscanf_s(name, "click:%d,%d", &x, &y) == 2)
        {
            s_clickX = static_cast<short>(x), s_clickY = static_cast<short>(y), s_clickFrames = 12;
            return;
        }
        if (!strcmp(name, "hudedit")) // opens the HUD editor ("hudsel:<Module>" selects an element, "hudscale:<Module>=<s>")
        {
            if (!State::open) State::open = true, CoreWindowInput::RequestMenuMode(true);
            s_hudEdit = true;
            return;
        }
        if (!strncmp(name, "hudsel:", 7) || !strncmp(name, "hudscale:", 9))
        {
            const bool sel = name[3] == 's' && name[4] == 'e';
            char* mod = name + (sel ? 7 : 9);
            char* eq = strchr(mod, '=');
            if (eq) *eq = 0;
            for (Module* m : Modules::All())
                if (!strcmp(m->name, mod))
                {
                    if (sel) s_hudSelected = m;
                    else if (eq) m->hudScale = std::clamp(static_cast<float>(atof(eq + 1)), 0.5f, 3.f);
                }
            return;
        }
        if (!strncmp(name, "layout:", 7)) { s_settingsLayout = std::clamp(atoi(name + 7), 0, 1); return; } // module settings: 0 side panel, 1 window
        if (!strncmp(name, "menusize:", 9)) { s_menuSize = std::clamp(atoi(name + 9), 0, 2); return; }   // 0 small, 1 default, 2 large
        if (!strncmp(name, "tab:", 4)) // "tab:<index>" opens a sidebar tab (categories, 5 Settings, 6 Pinned, 7 Configs)
        {
            s_tab = std::clamp(atoi(name + 4), 0, kConfigsTab);
            s_editing = nullptr;
            s_tabT = 0.f;
            if (!State::open) State::open = true, CoreWindowInput::RequestMenuMode(true);
            return;
        }
        if (!strncmp(name, "pin:", 4)) // "pin:<Module>" toggles a module's pin
        {
            for (Module* m : Modules::All())
                if (!strcmp(m->name, name + 4)) m->pinned = !m->pinned;
            return;
        }
        if (!strncmp(name, "search:", 7)) // "search:<text>" types into the module search
        {
            snprintf(s_search, sizeof s_search, "%s", name + 7);
            if (s_tab == kSettingsTab || s_tab == kConfigsTab) s_tab = 0;
            return;
        }
        if (!strncmp(name, "scroll:", 7)) // "scroll:<px>" scrolls the open page (999999 = to the end)
        {
            s_debugScroll = static_cast<float>(atof(name + 7));
            return;
        }
        // Saved configs: "cfgsave:<name>", "cfgload:<name>", "cfgundo".
        if (!strncmp(name, "cfgsave:", 8)) return void(Log("cfgsave -> %d", int(Config::SaveProfile(name + 8))));
        if (!strncmp(name, "cfgload:", 8)) return void(Log("cfgload -> %d", int(Config::LoadProfile(name + 8))));
        if (!strcmp(name, "cfgundo")) return Config::Undo();
        if (!strcmp(name, "cfgimport")) // from the clipboard, like the button; AC\Temp\clawz-import.txt when the
        {                               // clipboard can't be read (the game isn't the focused window)
            std::string imported, text;
            const char* clip = ImGui::GetClipboardText();
            if (clip) text = clip;
            else
            {
                char file[MAX_PATH];
                GetTempPathA(MAX_PATH, file);
                strcat_s(file, "clawz-import.txt");
                FILE* in = nullptr;
                if (!fopen_s(&in, file, "rb") && in)
                {
                    char buf[4096];
                    for (size_t n; (n = fread(buf, 1, sizeof buf, in)) > 0;) text.append(buf, n);
                    fclose(in);
                }
            }
            const bool ok = Config::Import(text, imported);
            return void(Log("cfgimport -> %d (%s), clipboard %s", int(ok), imported.c_str(), clip ? "read" : "unavailable"));
        }
        if (!strcmp(name, "keybinds")) // opens Settings -> All keybinds
        {
            s_tab = kSettingsTab, s_keybindsOpen = true;
            if (!State::open) State::open = true, CoreWindowInput::RequestMenuMode(true);
            return;
        }
        if (!strncmp(name, "persp:", 6)) return DebugSetPerspective(atoi(name + 6)); // "persp:0" first person, 1 back, 2 front
        if (!strncmp(name, "tablist:", 8)) return TabListDebugShow(name[8] == '1'); // "tablist:1" shows the Tab List as if Tab were held
        if (!strncmp(name, "chat:", 5)) return ChatDebugMessage(name + 5); // a local chat message (Custom Chat test)
        if (!strcmp(name, "stalltest")) return Sleep(7000); // blocks the Present thread: the watchdog should log stacks
        if (!strcmp(name, "skybench")) return Sky::Benchmark();
        if (!strncmp(name, "perf:", 5)) return Profiler::Command(name + 5); // render profiler, see gfx/profiler.h
        if (!strcmp(name, "rpprobe")) return Packs::Probe();
        if (!strcmp(name, "biome")) return ShadersDebugBiome();
        if (!strcmp(name, "chunkprobe")) return ChunkCapture::Probe();
        if (!strncmp(name, "chunkaudit", 10)) return ChunkAudit(name + 10);
        if (!strncmp(name, "time:", 5))
        {
            float ticks = -1.f, step = 0.f;
            sscanf_s(name + 5, "%f,%f", &ticks, &step);
            return TimeChangerPin(ticks, step);
        }
        // bench:<degrees per second>[,<1 = forward + sprint>[,<fps>]]: moves without the profiler, with fps by the same angle
        // every frame however long it takes; bench:0 stops
        if (!strncmp(name, "bench:", 6))
        {
            float rate = 0.f, fps = 0.f;
            int forward = 0;
            sscanf_s(name + 6, "%f,%d,%f", &rate, &forward, &fps);
            Camera::benchFrame = fps > 0.f ? 1.f / fps : 0.f;
            State::benchYawRate = rate, State::benchForward = forward != 0;
            return;
        }
        if (!strcmp(name, "entlist")) return ChunkCapture::LogEntities();
        if (!strncmp(name, "tpby:", 5)) // moves the local player: pos +0x88, previous +0xA0, AABB +0x160 / +0x16C
        {
            float d[3] = {};
            sscanf_s(name + 5, "%f,%f,%f", &d[0], &d[1], &d[2]);
            if (const uintptr_t p = Game::LocalPlayer())
                for (uintptr_t off : {0x88u, 0xA0u, 0x160u, 0x16Cu})
                {
                    float v[3];
                    if (Game::Read(p + off, v))
                    {
                        for (int i = 0; i < 3; ++i) v[i] += d[i];
                        Game::Write(p + off, v);
                    }
                }
            if (const uintptr_t p = Game::LocalPlayer())
            {
                float pos[3], rot[2];
                if (Game::Read(p + 0x88, pos) && Game::Read(p + 0xB8, rot))
                    {
                        uint8_t fl[3] = {};
                        if (const uintptr_t lrp = Packs::LevelRendererPlayer()) Game::Read(reinterpret_cast<const void*>(lrp + 0x670), fl, 3);
                        Log("tpby: eye %.2f %.2f %.2f pitch %.1f yaw %.1f, lr water flags %d %d %d", pos[0], pos[1], pos[2], rot[0], rot[1], fl[0], fl[1], fl[2]);
                    }
            }
            return;
        }
        if (!strncmp(name, "slot:", 5)) // selected hotbar slot (LocalPlayer +0x1450 -> +0x10)
        {
            const int slot = atoi(name + 5);
            uintptr_t inv = 0;
            if (slot >= 0 && slot < 9 && Game::LocalPlayer() && Game::Read(Game::LocalPlayer() + 0x1450, inv) && inv) Game::Write(inv + 0x10, slot);
            return;
        }
        if (!strncmp(name, "persp:", 6))
        {
            if (uint8_t* opt = Game::FindOption(Game::kOptionPerspective)) *reinterpret_cast<int*>(opt + 0x98) = atoi(name + 6);
            return;
        }
        if (!strncmp(name, "packperf:", 9)) return PackRuntime::DebugPerf(atoi(name + 9));
        if (!strncmp(name, "packreplay:", 11)) return PackRuntime::DebugReplay(atoi(name + 11));
        if (!strncmp(name, "packimg:", 8)) return PackRuntime::DebugImages(atoi(name + 8));
        if (!strncmp(name, "packopaque:", 11)) return PackRuntime::DebugOpaqueSolid(name[11] == '1');
        if (!strncmp(name, "packdbg:", 8)) // packdbg:<passes>:<view>
        {
            const char* c = strchr(name + 8, ':');
            return PackRuntime::Debug(atoi(name + 8), c ? atoi(c + 1) : -1);
        }
        if (!strncmp(name, "pxprobe:", 8)) // pxprobe:x,y;x,y (screen pixels, top-left origin)
        {
            std::vector<std::pair<int, int>> pts;
            for (const char* c = name + 8; *c;)
            {
                int x = 0, y = 0;
                if (sscanf(c, "%d,%d", &x, &y) == 2) pts.push_back({x, 999 - y});
                const char* n = strchr(c, ';');
                if (!n) break;
                c = n + 1;
            }
            return PackRuntime::DebugProbeLog(pts);
        }
        if (!strncmp(name, "packparticles:", 14)) return PackRuntime::DebugRawParticles(name[14] == '0');
        if (!strcmp(name, "nanscan")) return PackRuntime::DebugNanScan();
        if (!strcmp(name, "watermask")) return PackRuntime::DebugDumpWaterMask();
        if (!strncmp(name, "packwater:", 10)) return PackRuntime::DebugNoWater(name[10] == '0');
        if (!strncmp(name, "packmerge:", 10)) return PackRuntime::DebugNoMerge(name[10] == '0');
        if (!strncmp(name, "packids:", 8)) return PackRuntime::DebugNoBlockIds(name[8] == '0');
        if (!strncmp(name, "packcull:", 9)) return PackRuntime::DebugCull(name[9] - '0');
        if (!strncmp(name, "packents:", 9)) return PackRuntime::DebugNoEntities(name[9] == '0');
        if (!strncmp(name, "atlasdump:", 10)) return PackRuntime::DebugDumpAtlas(name + 10);
        if (!strncmp(name, "quadstats:", 10)) return PackRuntime::DebugQuadStats(name + 10);
        if (!strncmp(name, "bgdump:", 7)) return BlockIds::Dump(atoi(name + 7));
        if (!strncmp(name, "packterrain:", 12)) return PackRuntime::DebugNoTerrain(name[12] == '0');
        if (!strncmp(name, "slot:", 5)) // dev: select hotbar slot n (PlayerInventoryProxy +0x10; local test worlds)
        {
            uintptr_t proxy = 0;
            const int slot = atoi(name + 5);
            if (const uintptr_t p = Game::LocalPlayer(); p && slot >= 0 && slot < 9 && Game::Read(p + 0x1450, proxy) && proxy)
                *reinterpret_cast<int*>(proxy + 0x10) = slot, Log("slot: %d", slot);
            return;
        }
        if (!strncmp(name, "held:", 5)) return ShadersDebugHeld(name + 5); // held:torch=14, held: = off
        if (!strncmp(name, "packsel:", 8)) return ShadersDebugSelectPack(name + 8);
        if (!strncmp(name, "packopt:", 8)) return ShadersDebugOption(name + 8);
        if (!strncmp(name, "packscreen:", 11)) return ShadersDebugScreen(name + 11);
        if (!strncmp(name, "shadowcull:", 11)) return ShadersDebugShadowCull(name[11] != '0');
        if (!strncmp(name, "packshadow:", 11)) return PackRuntime::DebugNoShadow(name[11] == '0');
        if (!strncmp(name, "packview:", 9)) return PackRuntime::Debug(-1, atoi(name + 9)); // -1 normal, n = colortex n, -2 depth, -3 shadowtex0, -4 shadowcolor0
        if (!strcmp(name, "spinstall")) return ShadersDebugInstall();
        if (!strcmp(name, "rptex")) return Packs::TextureProbe();
        if (!strcmp(name, "rpreload")) return void(Packs::Reload());
        if (!strcmp(name, "rprebuild")) return void(Packs::RebuildWorld());
        if (!strcmp(name, "rppause")) return void(Packs::PauseBounceBegin());
        if (!strcmp(name, "rpresume")) return Packs::PauseBounceEnd();
        // "rpapply" re-applies the current global packs; "rpapply:<uuid prefix>,..." applies those packs
        // (top priority first; "rpapply:" alone = none).
        if (!strncmp(name, "rpapply", 7))
        {
            std::vector<const Packs::Info*> active;
            const std::vector<Packs::Info>& installed = Packs::Installed(true);
            if (name[7] != ':')
            {
                for (const Packs::Info& p : installed)
                    if (p.priority >= 0) active.push_back(&p);
            }
            else
            {
                for (char* id = strtok(name + 8, ","); id; id = strtok(nullptr, ","))
                    for (const Packs::Info& p : installed)
                        if (!strncmp(p.uuid.c_str(), id, strlen(id))) active.push_back(&p);
            }
            Log("packs: rpapply (%zu packs) -> %d", active.size(), int(Packs::Apply(active)));
            return;
        }
        if (!strncmp(name, "toggle:", 7)) // "toggle:Name" switches a module on/off
        {
            for (Module* m : Modules::All())
                if (!strcmp(m->name, name + 7)) Modules::SetEnabled(*m, !m->enabled);
            return;
        }
        if (!strncmp(name, "set:", 4)) // "set:Module/Setting=value" (choice index, toggle 0/1, slider value, key code; "Keybind" = the module's key, "Enabled" = the module itself)
        {
            char* slash = strchr(name, '/');
            char* eq = slash ? strchr(slash, '=') : nullptr;
            if (!eq) return;
            *slash = *eq = 0;
            for (Module* m : Modules::All())
                if (!strcmp(m->name, name + 4))
                {
                    if (!strcmp(slash + 1, "Keybind")) m->key = atoi(eq + 1);
                    if (!strcmp(slash + 1, "Enabled")) Modules::SetEnabled(*m, atoi(eq + 1) != 0);
                    for (Setting& s : m->settings)
                        if (!strcmp(s.name, slash + 1))
                            s.on = atoi(eq + 1) != 0, s.choice = atoi(eq + 1), s.value = static_cast<float>(atof(eq + 1)),
                            s.key = s.type == Setting::Type::Key ? atoi(eq + 1) : s.key;
                }
            return;
        }
        for (Module* m : Modules::All())
            if (!strcmp(m->name, name))
            {
                s_editing = m;
                s_moduleWindow = s_settingsLayout == 1;
                if (option >= 0) s_previewOption[m->name] = option;
                s_tab = static_cast<int>(m->category);
                if (!State::open) State::open = true, CoreWindowInput::RequestMenuMode(true);
            }
    }
#else
    void DebugOpenPage() {}
#endif

    float BackdropBlur() { return s_backdropBlur && !s_hudEdit ? EaseOutCubic(s_openT) * (1.f - s_hudEditT) : 0.f; }

    void Draw()
    {
        ImGuiIO& io = ImGui::GetIO();
        s_time += io.DeltaTime;
        s_openT = Approach(s_openT, State::open ? 1.f : 0.f, State::open ? 3.0f : 5.0f);
        // In menus the game shows the system cursor; in-world it is hidden, so draw our own.
        io.MouseDrawCursor = State::open && (State::virtualCursor || (State::drawCursor && !State::systemCursorShown));

        // Module state can change while the menu is closed (keybinds), so animate here, not in the rows.
        for (Module* m : Modules::All()) m->switchAnim = Approach(m->switchAnim, m->enabled ? 1.f : 0.f, 6.f);
        Modules::Frame();

        Config::Tick();
        DebugOpenPage();
        if (!State::open) s_hudEdit = false; // closing the menu (Right Shift / Esc) also leaves the editor
        if (!State::open) s_moduleWindow = false;
        State::menuScale = s_hudEdit ? 1.f : MenuScale();
        s_hudEditT = Approach(s_hudEditT, s_hudEdit ? 1.f : 0.f, 6.f);

        // "/" (while not typing) focuses the module search instead of typing the character.
        if (State::open && !s_hudEdit && !State::textInput && !State::bindingKey)
            for (int i = 0; i < io.InputQueueCharacters.Size; ++i)
                if (io.InputQueueCharacters[i] == '/')
                {
                    io.InputQueueCharacters.erase(io.InputQueueCharacters.Data + i);
                    if (s_tab == kSettingsTab || s_tab == kConfigsTab) s_tab = s_editing ? static_cast<int>(s_editing->category) : 0, s_tabT = 0.f;
                    s_focusSearch = true;
                    break;
                }

        if (s_hudEditT > 0.f) DrawHudEditorBackdrop();
        Modules::DrawHud(s_hudEdit);
        if (s_hudEdit) DrawHudEditor();
        else if (s_openT > 0.f)
        {
            DrawBackdrop(EaseOutCubic(s_openT));
            DrawPanel();
        }
        DrawToasts();
        // Scaled menu: ImGui would draw its cursor at the unscaled mouse position; draw it where the
        // pointer really is.
        if (io.MouseDrawCursor && State::menuScale != 1.f && io.MousePos.x > -1e6f)
        {
            const float sc = State::menuScale, cx = State::menuCenterX, cy = State::menuCenterY;
            io.MouseDrawCursor = false;
            ImGui::RenderMouseCursor({cx + (io.MousePos.x - cx) * sc, cy + (io.MousePos.y - cy) * sc}, ImGui::GetStyle().MouseCursorScale,
                                     ImGui::GetMouseCursor(), IM_COL32_WHITE, IM_COL32_BLACK, IM_COL32(0, 0, 0, 48));
        }
        State::textInput = io.WantTextInput;
    }
}
