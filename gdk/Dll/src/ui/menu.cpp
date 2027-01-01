// Public menu API (menu.h / theme.h): fonts and style, config, key binding, the per-frame Draw.
// The pieces live in ui/*.cpp (namespace Ui, shared declarations in ui.h).
#include "graphicsapi.h"
#include <thread>
#include "doll.h"
#include "skinmodel.h"
#include "paths.h"
#include "ui.h"
#include "hudvisibility.h"
#include "servertext.h"
#include "skinwear.h"
#include "gameinput.h"
#include "world.h"
#include "platform.h"
#include "movement.h"
#include "camera.h"
#include "options.h"
#include "config.h"
#include "game.h"
#include "uitree.h"
#include "../modules/render/pauselimit.h"


void ResearchVtableCount(const char* args); // game/research.cpp
void ResearchProbe();
void ResearchRotLog();
void ResearchOptions();

using namespace Ui;

void TabListDebugShow(bool on); // modules/hud/tablist.cpp
void WeatherDebugParticle(int type); // modules/world/weatherchanger.cpp
void DebugReloadPacks(); // modules/render/resourcepacks.cpp
void HotbarDebugTrace(); // modules/hud/hotbaranimations.cpp
void SwingDebugHold(); // modules/player/hand.cpp
#include "depth12.h"
#include "world11.h"
#include "blur.h"
#include "gamekeys.h"
#include "camera.h"

namespace Theme
{
    ImFont* Regular() { return s_fontRegular; }
    ImFont* Semi() { return s_fontSemi; }
    ImFont* Title() { return s_fontTitle; }
    ImFont* Icon() { return s_fontIcon; }
    ImFont* Mono() { return s_fontMono; }
    ImU32 Accent(float alpha) { return A1(alpha); }
    ImU32 Accent2(float alpha) { return A2(alpha); }
    void Notify(const char* title, bool on) { Ui::Notify(title, on); }
    void CatHead(ImDrawList* dl, ImVec2 center, float size, ImU32 head, ImU32 eyes) { Ui::CatHead(dl, center, size, head, eyes); }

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
        const float pw = std::max(TextSize(s_fontSemi, 13.f, primary).x + 28.f, 72.f);
        const float sw = secondary ? std::max(TextSize(s_fontSemi, 13.f, secondary).x + 24.f, 64.f) : 0.f;
        const float y = std::round(r.mid - 14.f), px = r.q.x - 10.f - pw, sx = px - 6.f - sw;
        int result = 0;
        ImGui::PushID(id);
        if (PillButton("##primary", primary, {px, y}, pw, true)) result = 1;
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
    void DebugOpenPage()
    {
        static ULONGLONG lastCheck = 0;
        if (GetTickCount64() - lastCheck < 250) return;
        lastCheck = GetTickCount64();
        char path[MAX_PATH];
        Paths::Temp(path);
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
        if (!strcmp(name, "hudedit")) // opens the HUD editor ("hudsel:<Module>" selects an element, "hudscale:<Module>=<s>")
        {
            if (!State::open) State::open = true, Platform::RequestMenuMode(true);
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
            if (!State::open) State::open = true, Platform::RequestMenuMode(true);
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
                Paths::Temp(file);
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
        if (!strncmp(name, "hudplace:", 9)) return void(HudVisibility::pretend = atoi(name + 9)); // as if there: 0 chat, 1 inventory, 2 other screens, 3 main menu, 4 playing, -1 = really
        if (!strncmp(name, "hudalpha:", 9)) // how visible a module's HUD element is
        {
            for (Module* m : Modules::All())
                if (!strcmp(m->name, name + 9)) Log("hudalpha: %.2f", HudVisibility::Alpha(*m));
            return;
        }
        if (!strncmp(name, "hudvis", 6)) // opens Settings -> HUD Visibility; "hudvis:<Module>" with it unfolded
        {
            s_tab = kSettingsTab, s_visibilityOpen = true, s_visibilityModule = nullptr;
            for (Module* m : Modules::All())
                if (name[6] == ':' && !strcmp(m->name, name + 7)) s_visibilityModule = m;
            if (!State::open) State::open = true, Platform::RequestMenuMode(true);
            return;
        }
        if (!strcmp(name, "crosshairpixels")) return CrosshairEditorDebug(); // logs the drawing and where the canvas is
        if (!strcmp(name, "crosshairedit")) return void(s_crosshairOpen = true); // with Custom Crosshair's page open and its style "My own"
        if (!strcmp(name, "keybinds")) // opens Settings -> All keybinds
        {
            s_tab = kSettingsTab, s_keybindsOpen = true;
            if (!State::open) State::open = true, Platform::RequestMenuMode(true);
            return;
        }
        if (!strcmp(name, "hotbartrace")) return HotbarDebugTrace();
        if (!strcmp(name, "swingtest")) return SwingDebugHold();
        if (!strcmp(name, "depthprobe")) return Depth12::Probe(300);
        if (!strcmp(name, "uiprobe")) return Depth12::UiProbe(1500);
        if (!strcmp(name, "batchlog")) return Depth12::BatchLog(40);
        if (!strcmp(name, "blurdepth")) return MotionBlur::DebugDepth();
        if (!strcmp(name, "blurstats")) return Depth12::WorldStats(), World11::Stats();
        if (!strcmp(name, "packreload")) return DebugReloadPacks(); // reads the saved list of resource packs again
        if (!strncmp(name, "pausetest:", 10)) return void((UiTree::pretendPaused = name[10] != '0', PauseLimit::pretendInput = name[10] == '2' ? GetTickCount64() : 0)); // as if the pause screen were open; 2 = with the player at it until now
        if (!strcmp(name, "fps")) return Log("fps: %.1f", State::fps.load());
        if (!strncmp(name, "turntest", 8)) return Camera::DebugTurnFor(4.0, name[8] == ':' ? float(atof(name + 9)) : 90.f); // "turntest:<degrees per second>"
        if (!strncmp(name, "particle:", 9)) return WeatherDebugParticle(int(strtol(name + 9, nullptr, 16))); // "particle:<hex type>": Weather Changer drops this one instead (0 = off)
        if (!strcmp(name, "skintest")) return SkinWear::WearDefault(); // own world only; "skintest:0" = the own skin again
        if (!strcmp(name, "skintest:view")) return SkinWear::TestView();
        if (!strcmp(name, "skintest:who")) return SkinWear::LogOwn();
        if (!strcmp(name, "skintest:login")) return SkinWear::DumpLogin();
        if (!strcmp(name, "skintest:0")) return SkinWear::Restore();
        if (!strncmp(name, "tablist:", 8)) return TabListDebugShow(name[8] == '1'); // "tablist:1" shows the Tab List as if Tab were held
        if (!strcmp(name, "items")) // inventory, held item and armor of the local player
        {
            Game::Stack st[36];
            const int n = Game::Inventory(st, 36);
            for (int i = 0; i < n; ++i) Log("items: %s x%d aux %d dmg %d/%d", st[i].name, st[i].count, st[i].aux, st[i].damage, st[i].maxDamage);
            char held[64] = "";
            Game::HeldItem(held, sizeof held);
            Game::ArmorPiece a[4];
            const bool armor = Game::PlayerArmor(a);
            return void(Log("items: %d stacks, held \"%s\", armor %d: %s | %s | %s | %s", n, held, int(armor), a[0].id, a[1].id, a[2].id, a[3].id));
        }
        if (!strcmp(name, "probe")) return ResearchProbe();
        if (!strncmp(name, "uitree:", 7)) return UiTree::RequestLog(name + 7); // e.g. uitree:hud_screen
        if (!strncmp(name, "patchd:", 7)) // research: "patchd:<hex rva>=<hex u32>" writes a dword into game code
        {
            unsigned long long rva = 0;
            unsigned v = 0;
            if (sscanf_s(name + 7, "%llx=%x", &rva, &v) == 2 && rva > 0x1000 && rva < 0xE000000)
            {
                auto* at = reinterpret_cast<uint8_t*>(GetModuleHandleW(nullptr)) + rva;
                Modules::WriteBytes(at, {uint8_t(v), uint8_t(v >> 8), uint8_t(v >> 16), uint8_t(v >> 24)});
                Log("patchd: rva %llX = %08X", rva, v);
            }
            return;
        }
        if (!strncmp(name, "pokef:", 6)) // research: "pokef:<hex address>=<float>"
        {
            unsigned long long at = 0;
            float v = 0.f;
            if (sscanf_s(name + 6, "%llx=%f", &at, &v) == 2) Game::Write(uintptr_t(at), v), Log("pokef: %llX = %.3f", at, v);
            return;
        }
        if (!strncmp(name, "dump:", 5)) // research: "dump:<hex address>:<hex length>" logs qwords + floats
        {
            unsigned long long at = 0, len = 0x100;
            sscanf_s(name + 5, "%llx:%llx", &at, &len);
            for (unsigned long long o = 0; o < std::min(len, 0x1000ull); o += 16)
            {
                uint64_t q[2]{};
                if (!Game::Read(reinterpret_cast<const void*>(at + o), q, sizeof q)) break;
                float f[4];
                memcpy(f, q, sizeof f);
                Log("dump: +%03llx  %016llX %016llX  %10.3f %10.3f %10.3f %10.3f", o, (unsigned long long)q[0], (unsigned long long)q[1], f[0], f[1], f[2], f[3]);
            }
            return;
        }
        if (!strcmp(name, "guiprobe")) // GuiData screen size / scale
        {
            uintptr_t gui = 0;
            float f[8]{};
            if (Game::ClientInstance() && Game::Read(Game::ClientInstance() + 0x650, gui) && gui) Game::Read(reinterpret_cast<const void*>(gui + 0x40), f, sizeof f);
            Log("guiprobe: +40.. %.3f %.3f %.3f %.3f %.3f %.3f %.3f %.3f", f[0], f[1], f[2], f[3], f[4], f[5], f[6], f[7]);
            return;
        }
        if (!strcmp(name, "eyeprobe")) // local player's eye vs AABB
        {
            World::Vec3 e, lo, hi;
            const uintptr_t p = Game::LocalPlayer();
            if (p && World::ActorEye(p, e) && World::ActorBox(p, lo, hi))
                Log("eyeprobe: eye %.3f box %.3f..%.3f (eye - min %.3f), cam %.3f", e.y, lo.y, hi.y, e.y - lo.y, World::CameraPos().y);
            return;
        }
        if (!strcmp(name, "hpdim")) // health + dimension of the local player
        {
            float hp = -1.f, maxHp = -1.f;
            const bool ok = Game::Health(Game::LocalPlayer(), hp, maxHp);
            return void(Log("hpdim: health %d %.1f/%.1f, dimension %d", int(ok), hp, maxHp, Game::Dimension(Game::LocalPlayer())));
        }
        if (!strcmp(name, "rotlog")) return ResearchRotLog();
        if (!strcmp(name, "options")) return ResearchOptions();
        if (!strncmp(name, "keydown:", 8) || !strncmp(name, "keyup:", 6)) // our key state only (the game doesn't see it)
        {
            const int vk = atoi(strchr(name, ':') + 1);
            if (vk > 0 && vk < 256) State::keyDown[vk] = name[3] == 'd';
            return;
        }
        if (!strncmp(name, "gamekeys:", 9)) return GameKeys::DebugLayout(name + 9);
        if (!strncmp(name, "turn:", 5))
        {
            float p = 0.f, y = 0.f;
            if (sscanf_s(name + 5, "%f,%f", &p, &y) == 2) Camera::DebugTurn(p, y);
            return;
        }
        // "press:<vk>" / "hold:<vk>" / "release:<vk>": key messages posted to the game window (testing
        // without stealing focus, which pauses the game).
        if (!strncmp(name, "press:", 6) || !strncmp(name, "hold:", 5) || !strncmp(name, "release:", 8))
        {
            const UINT vk = UINT(atoi(strchr(name, ':') + 1));
            const LPARAM scan = LPARAM(MapVirtualKeyW(vk, MAPVK_VK_TO_VSC)) << 16;
            if (name[0] != 'r') PostMessageW(Platform::Window(), WM_KEYDOWN, vk, 1 | scan | (vk < 256 && State::keyDown[vk] ? 1LL << 30 : 0)); // held already: a repeat, like Windows'
            if (name[0] != 'h') PostMessageW(Platform::Window(), WM_KEYUP, vk, 1 | scan | (3LL << 30));
            return;
        }
        if (!strncmp(name, "memfind:", 8)) // research: "memfind:<text>" logs heap copies of a string and who points at them
        {
            std::string pattern = name + 8;
            if (pattern.rfind("hex:", 0) == 0) // "memfind:hex:<bytes>"
            {
                std::string bytes;
                for (size_t i = 4; i + 1 < pattern.size(); i += 2) bytes += char(std::stoi(pattern.substr(i, 2), nullptr, 16));
                pattern = bytes;
            }
            std::thread([text = pattern] {
                std::vector<uintptr_t> hits;
                MEMORY_BASIC_INFORMATION mbi;
                auto scan = [&](auto&& visit) {
                    for (uintptr_t a = 0x10000; VirtualQuery(reinterpret_cast<void*>(a), &mbi, sizeof mbi); a = uintptr_t(mbi.BaseAddress) + mbi.RegionSize)
                        if (mbi.State == MEM_COMMIT && mbi.Type == MEM_PRIVATE && mbi.Protect == PAGE_READWRITE)
                            visit(static_cast<const uint8_t*>(mbi.BaseAddress), mbi.RegionSize);
                };
                scan([&](const uint8_t* p, size_t n) {
                    for (size_t i = 0; i + text.size() <= n && hits.size() < 64; ++i)
                        if (p[i] == uint8_t(text[0]) && !memcmp(p + i, text.data(), text.size())) hits.push_back(uintptr_t(p + i));
                });
                for (uintptr_t h : hits)
                {
                    uint64_t q[4] = {};
                    memcpy(q, reinterpret_cast<const void*>(h), sizeof q);
                    Log("memfind: hit %llX  %016llX %016llX %016llX", (unsigned long long)h, (unsigned long long)q[1], (unsigned long long)q[2], (unsigned long long)q[3]);
                }
                int refs = 0;
                scan([&](const uint8_t* p, size_t n) {
                    for (size_t i = 0; i + 8 <= n && refs < 40; i += 8)
                    {
                        const uintptr_t v = *reinterpret_cast<const uintptr_t*>(p + i);
                        for (uintptr_t h : hits)
                            if (v == h) Log("memfind: ref %llX -> %llX", (unsigned long long)uintptr_t(p + i), (unsigned long long)h), ++refs;
                    }
                });
                Log("memfind: done, %zu hits", hits.size());
            }).detach();
            return;
        }
        if (!strncmp(name, "char:", 5)) // "char:<code>": a WM_CHAR to the game window (8 = backspace in text boxes)
            return void(PostMessageW(Platform::Window(), WM_CHAR, WPARAM(atoi(name + 5)), 1));
        if (!strncmp(name, "optraw:", 7)) // "optraw:<hex id>": bytes 0..0x40 of the effective option
        {
            const int id = int(strtol(name + 7, nullptr, 16));
            uint8_t* v = static_cast<uint8_t*>(GameOptions::Value(id));
            uint8_t b[0x40] = {};
            if (!v || !Game::Read(v - 0x18, b, sizeof b)) return void(Log("optraw: %x unknown", id));
            char line[0x40 * 3 + 1] = {};
            for (int i = 0; i < 0x40; ++i) snprintf(line + i * 3, 4, "%02X ", b[i]);
            return void(Log("optraw: %x %s", id, line));
        }
        if (!strncmp(name, "optf:", 5) || !strncmp(name, "opti:", 5)) // "optf:<hex id>=<value>": writes a game option
        {
            const int id = int(strtol(name + 5, nullptr, 16));
            const char* eq = strchr(name, '=');
            void* v = GameOptions::Value(id);
            Log("page: '%s'", name);
            if (eq && v)
            {
                if (name[3] == 'f') *static_cast<float*>(v) = float(atof(eq + 1));
                else *static_cast<int*>(v) = atoi(eq + 1);
            }
            uintptr_t vt = 0;
            if (v) Game::Read(reinterpret_cast<uintptr_t>(v) - 0x18, vt);
            return void(Log("page: option %x at %p, vtable rva %llx", id, v, vt ? vt - Game::Base() : 0));
        }
        if (!strncmp(name, "optb:", 5)) // "optb:<hex id>=0|1": writes a bool option and notifies its listeners
        {
            const int id = int(strtol(name + 5, nullptr, 16));
            const char* eq = strchr(name, '=');
            bool* b = GameOptions::Bool(id);
            if (eq && b) *b = atoi(eq + 1) != 0, GameOptions::Notify(id);
            return void(Log("page: bool option %x = %d", id, b ? int(*b) : -1));
        }
        if (!strncmp(name, "optgame:", 8)) // "optgame:<hex id>=<int>": like the settings screen, on the game's own thread with its listeners
        {
            static std::atomic<int> s_id = 0, s_value = 0;
            static bool s_added = false;
            const char* eq = strchr(name, '=');
            if (!eq) return;
            s_value = atoi(eq + 1), s_id = int(strtol(name + 8, nullptr, 16));
            if (!s_added)
                s_added = true, Game::OnGameThread([] {
                    const int id = s_id.exchange(0);
                    int* v = id ? GameOptions::As<int>(id) : nullptr;
                    if (!v) return;
                    const int before = *v;
                    *v = s_value;
                    Log("page: option %x: %d -> %d, notified %d", id, before, *v, int(GameOptions::Notify(id)));
                });
            return;
        }
        if (!strncmp(name, "fillname:", 9)) return World::ResearchFillName(name + 9);
        if (!strcmp(name, "matscan")) return World::ResearchMaterials();
        if (!strncmp(name, "optnotify:", 10)) return void(Log("page: notify -> %d", int(GameOptions::Notify(int(strtol(name + 10, nullptr, 16))))));
        if (!strncmp(name, "type:", 5)) // characters posted to the game window (chat text)
        {
            for (const char* c = name + 5; *c; ++c) PostMessageW(Platform::Window(), WM_CHAR, WPARAM(uint8_t(*c)), 1);
            return;
        }
        if (!strncmp(name, "walk:", 5)) return void(Movement::debugWalk = name[5] == '1');
        if (!strncmp(name, "directx:", 8)) return GraphicsApi::SetNext(atoi(name + 8)); // the choice in Settings
        if (!strncmp(name, "say:", 4)) return ServerText::Say(name + 4);
        if (!strncmp(name, "menukey:", 8)) return void(State::menuKey = atoi(name + 8));
        if (!strcmp(name, "cursor")) return void(State::gameCursorVisible = true);
        if (!strncmp(name, "typing:", 7)) return void(State::gameTyping = name[7] == '1'); // test host: a screen with a text field
        if (!strcmp(name, "inworld")) // in the background the game never captures the mouse: what only works in the world (Zoom, crosshair) does until it asks again
            return void(State::gameCursorVisible = false);
#ifdef CLAWZ_HOST
        if (!strncmp(name, "grab:", 5)) return Platform::TestGrab(name[5] == '1');
#endif
        if (!strncmp(name, "nopause:", 8)) return Platform::SetNoPause(name[8] == '1');
        if (!strncmp(name, "vtcount:", 8)) return ResearchVtableCount(name + 8);
        if (!strncmp(name, "skin:", 5)) return void(Doll::debugSkin = atoi(name + 5)); // preview the skin of player n of the server's list, -1 = you
        if (!strcmp(name, "skindump")) return Game::DumpSkin(Game::LocalSkin(), Paths::DirW() + L"skin.json");
        if (!strcmp(name, "view")) return Log("view: %d, the game's own %d", Camera::View(), Camera::Perspective());
        if (!strncmp(name, "freelook:", 9)) // "freelook:1" = Freelook held in third person, "freelook:2" = in the current view (works without focus)
        {
            Camera::forcePerspective = name[9] == '1' ? 1 : -1;
            State::freelook = name[9] != '0';
            return;
        }
#ifdef CLAWZ_HOST
        if (!strcmp(name, "panelpos")) // tests: where the menu is shown, picture pixels
        {
            const ImGuiWindow* w = ImGui::FindWindowByName("##clawz");
            const float s = MenuScale(), cx = State::menuCenterX, cy = State::menuCenterY; // as last drawn
            if (w) Log("test: panel %.1f %.1f %.1f %.1f scale %.3f picture %.0f %.0f clip %.1f %.1f %.1f %.1f", cx - w->Size.x * s * 0.5f, cy - w->Size.y * s * 0.5f, w->Size.x * s, w->Size.y * s, s, ImGui::GetIO().DisplaySize.x, ImGui::GetIO().DisplaySize.y,
                       s_panelClip.x, s_panelClip.y, s_panelClip.z, s_panelClip.w);
            return;
        }
        if (!strcmp(name, "clicktest")) return GameInputHooks::TestClicks();
#endif
        if (!strcmp(name, "stalltest")) return Sleep(7000); // blocks the Present thread: the watchdog should log stacks
        if (!strncmp(name, "toggle:", 7)) // "toggle:Name" switches a module on/off
        {
            for (Module* m : Modules::All())
                if (!strcmp(m->name, name + 7)) Modules::SetEnabled(*m, !m->enabled);
            return;
        }
        if (!strncmp(name, "set:", 4)) // "set:Module/Setting=value" (choice index, toggle 0/1, slider value, key code; "Keybind" = the module's key)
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
                            s.key = s.type == Setting::Type::Key ? atoi(eq + 1) : s.key,
                            s.color = s.type == Setting::Type::Color ? static_cast<uint32_t>(strtoul(eq + 1, nullptr, 0)) : s.color;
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
                if (!State::open) State::open = true, Platform::RequestMenuMode(true);
            }
    }
#endif // CLAWZ_DEV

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
#ifdef CLAWZ_DEV
        DebugOpenPage();
#endif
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

        if (!s_hudEdit) Modules::DrawWorldOverlay(ImGui::GetBackgroundDrawList());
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
