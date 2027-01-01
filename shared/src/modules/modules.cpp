#include "modules.h"
#include "config.h"
#include "menu.h"
#include "theme.h"
#include "ui.h"
#include "state.h"
#include "imgui.h"
#include <windows.h>
#include <algorithm>
#include <cstring>
#include <string>

// ---------------------------------------------------------------- settings
Setting Setting::MakeToggle(const char* name, bool on)
{
    Setting s{name, Type::Toggle};
    s.on = on;
    s.anim = on ? 1.f : 0.f;
    return s;
}
Setting Setting::MakeSlider(const char* name, float value, float min, float max, const char* format)
{
    Setting s{name, Type::Slider};
    s.value = value;
    s.min = min;
    s.max = max;
    s.format = format;
    return s;
}
Setting Setting::MakeChoice(const char* name, int choice, std::initializer_list<const char*> choices)
{
    Setting s{name, Type::Choice};
    s.choice = choice;
    s.choices = choices;
    return s;
}
Setting Setting::MakeColor(const char* name, uint32_t color, bool alpha)
{
    Setting s{name, Type::Color};
    s.color = color;
    s.alpha = alpha;
    return s;
}
Setting Setting::MakeKey(const char* name, int key)
{
    Setting s{name, Type::Key};
    s.key = key;
    return s;
}

// ---------------------------------------------------------------- patch modules
PatchModule::PatchModule(const char* name, const char* description, Category category, const char* signature, int offset,
                         std::vector<uint8_t> original, std::vector<uint8_t> patched)
    : Module(name, description, category), signature(signature), offset(offset), original(std::move(original)),
      patched(std::move(patched))
{
    uint8_t* hit = Modules::FindPattern(signature);
    available = hit != nullptr;
    if (!hit) return;
    address = hit + offset;
    // Pick up a patch left behind by the external patcher.
    enabled = memcmp(address, this->patched.data(), this->patched.size()) == 0;
    switchAnim = enabled ? 1.f : 0.f;
}
void PatchModule::OnEnable() { Modules::WriteBytes(address, patched); }
void PatchModule::OnDisable() { Modules::WriteBytes(address, original); }

// ---------------------------------------------------------------- registry
namespace
{
    std::vector<Module*> s_modules;
}

namespace Modules
{
    void WriteBytes(uint8_t* at, const std::vector<uint8_t>& bytes)
    {
        DWORD old;
        VirtualProtect(at, bytes.size(), PAGE_EXECUTE_READWRITE, &old);
        memcpy(at, bytes.data(), bytes.size());
        VirtualProtect(at, bytes.size(), old, &old);
        FlushInstructionCache(GetCurrentProcess(), at, bytes.size());
    }

    void Init()
    {
        s_modules = CreateAllModules();
        for (Module* m : s_modules)
        {
#ifdef CLAWZ_HOST
            m->available = !dynamic_cast<PatchModule*>(m); // none of the game's functions exist there
#endif
            Log("module %s: %s", m->name, m->available ? "ready" : "NOT FOUND");
            m->defaults = m->settings; // before the config overrides them
            m->defaultKey = m->key;
        }
        Config::Load();
    }

    void DisableAll()
    {
        for (Module* m : s_modules)
            if (m->enabled) SetEnabled(*m, false);
    }

    void Shutdown()
    {
        DisableAll(); // a key may have switched one on again
        for (Module* m : s_modules) delete m;
        s_modules.clear();
        EngineShutdown();
    }

    std::vector<Module*>& All() { return s_modules; }

    void SetEnabled(Module& m, bool on)
    {
        if (m.internal) return;
        if (!on) m.enableWhenFound = false;
        if (on && !m.available) { m.enableWhenFound = true; return; }
        if (m.enabled == on) return;
        m.enabled = on;
        if (on) m.OnEnable();
        else m.OnDisable();
    }

    void OnKey(int vk)
    {
        // Keybinds only act in-world: not while typing in chat, in inventories or on pause screens.
        if (State::gameCursorVisible) return;
        for (Module* m : All())
            if (m->enabled) m->OnKey(vk);
        for (Module* m : s_modules)
            if (m->key == vk && m->available && !m->holdKey) // hold keys are read by the module itself
            {
                SetEnabled(*m, !m->enabled);
                Theme::Notify(m->name, m->enabled);
            }
    }

    void Frame()
    {
        static ULONGLONG s_nextRecheck = 0;
        const ULONGLONG now = GetTickCount64();
        const bool recheck = now >= s_nextRecheck;
        if (recheck) s_nextRecheck = now + 1000;
        for (Module* m : s_modules)
        {
            if (recheck && !m->available && m->Recheck())
            {
                m->available = true;
                Log("module %s: ready (found late)", m->name);
                if (m->enableWhenFound) m->enableWhenFound = false, SetEnabled(*m, true);
            }
            if (m->enabled) m->OnFrame();
        }
        EngineFrame();
    }

    void DrawWorld()
    {
        for (Module* m : s_modules)
            if (m->enabled && m->available) m->OnWorld();
    }

    bool s_worldDrawn = false, s_worldActive = false;
    void DrawWorldOverlay(ImDrawList* dl)
    {
        s_worldDrawn = true;
        for (Module* m : s_modules)
            if (m->enabled && m->available) m->OnWorldOverlay(dl);
    }
    bool WorldOverlayActive() { return s_worldActive; }

    void DrawHud(bool preview)
    {
        s_worldActive = s_worldDrawn;
        s_worldDrawn = false;
        ImDrawList* dl = ImGui::GetBackgroundDrawList();
        const ImVec2 display = ImGui::GetIO().DisplaySize;
        float autoY = Theme::HudTop(); // elements never placed by the user stack under the watermark
        for (Module* m : s_modules)
        {
            const float alpha = preview ? 1.f : HudAlpha(*m);
            if (!m->enabled || alpha <= 0.f) continue;
            const int overlay = dl->VtxBuffer.Size;
            m->OnOverlay(dl);
            if (alpha < 1.f) Ui::FadeVerts(dl, overlay, alpha);
            if (!m->hud) continue;
            const bool placed = m->hudX >= 0.f;
            ImVec2 pos;
            bool stacked = false;
            if (placed)
            {
                // Right-anchored elements keep their right edge (size is from last frame).
                pos = {m->hudRight ? m->hudX * display.x - m->hudSize.x : m->hudX * display.x, m->hudY * display.y};
                pos.x = std::clamp(pos.x, 0.f, std::max(display.x - m->hudSize.x, 0.f)); // window may have shrunk
                pos.y = std::clamp(pos.y, 0.f, std::max(display.y - m->hudSize.y, 0.f));
            }
            else if (!m->DefaultPosition(display, pos))
            {
                // Below the elements the user placed in the way (sizes from last frame).
                const ImVec2 size = m->hudSize.y > 0.f ? m->hudSize : ImVec2(120.f, 30.f);
                for (bool moved = true; moved;)
                {
                    moved = false;
                    for (Module* o : s_modules)
                        if (o != m && o->enabled && o->hud && o->hudX >= 0.f && o->hudSize.y > 0.f && o->hudPos.x < 14.f + size.x &&
                            o->hudPos.x + o->hudSize.x > 14.f && o->hudPos.y < autoY + size.y && o->hudPos.y + o->hudSize.y > autoY)
                        {
                            autoY = o->hudPos.y + o->hudSize.y + 6.f;
                            moved = true;
                        }
                }
                pos = {14.f, autoY};
                stacked = true;
            }
            // Drawn at its normal size, then scaled around its top-left (HUD editor size); fonts are
            // rasterized at the scaled size so the text stays sharp.
            const float sc = m->hudScale, sx = sc * State::hudStretch; // wider with Aspect Ratio's "Stretch HUD"
            if (!preview && m != hudCoverOwner && hudCover.z > hudCover.x && pos.x < hudCover.z && pos.x + m->hudSize.x > hudCover.x &&
                pos.y < hudCover.w && pos.y + m->hudSize.y > hudCover.y)
            {
                m->hudPos = pos; // keeps its size from before for when it shows again
                continue;
            }
            const int vtx = dl->VtxBuffer.Size;
            if (sc != 1.f || sx != 1.f) Theme::FontDensity(std::max(sc, sx));
            m->hudPos = pos;
            const ImVec2 size = m->OnHud(dl, pos, preview);
            if (sc != 1.f || sx != 1.f)
            {
                Theme::FontDensity(1.f);
                for (int i = vtx; i < dl->VtxBuffer.Size; ++i)
                {
                    ImVec2& v = dl->VtxBuffer[i].pos;
                    v = {pos.x + (v.x - pos.x) * sx, pos.y + (v.y - pos.y) * sc};
                }
            }
            if (alpha < 1.f) Ui::FadeVerts(dl, vtx, alpha);
            m->hudSize = {size.x * sx, size.y * sc};
            if (stacked && m->hudSize.y > 0.f) autoY += m->hudSize.y + 6.f;
        }
    }

    const char* CategoryName(Category c)
    {
        static const char* names[] = {"HUD", "Render", "Movement", "Player", "World", "Misc"};
        // The menu also asks for its non-module tabs (Settings, Pinned, Configs) while the grid fades out.
        const int i = static_cast<int>(c);
        return i >= 0 && i < IM_ARRAYSIZE(names) ? names[i] : "";
    }
}
