// UI control tree access (see uitree.h).
#include "uitree.h"
#include "uidraw.h"
#include "common.h"
#include "sigs.h"
#include <algorithm>
#include <mutex>
#include <set>
#include <atomic>
#include <cmath>
#include <windows.h>

namespace
{
    std::mutex s_lock;
    std::vector<UiTree::Listener> s_listeners, s_before;
    std::string s_logRequest; // clawz.page "uitree:<screen>"

    // A game screen other than these overlays covers the HUD.
    std::atomic<ULONGLONG> s_screenAt = 0;
    std::atomic<bool> s_screenOpen = false;
    // The screens built on common.inventory_screen_common; the touch layouts have "_pocket" behind the name.
    constexpr std::string_view kContainers[] = {
        "inventory_screen", "crafting_screen", "small_chest_screen", "large_chest_screen", "ender_chest_screen", "shulker_box_screen",
        "barrel_screen", "furnace_screen", "blast_furnace_screen", "smoker_screen", "brewing_stand_screen", "anvil_screen",
        "enchanting_screen", "beacon_screen", "cartography_screen", "grindstone_screen", "horse_screen", "loom_screen", "hopper_screen",
        "dispenser_screen", "dropper_screen", "crafter_screen", "smithing_table_screen", "smithing_table_2_screen", "stonecutter_screen",
        "trade_screen", "trade_2_screen", "virtual_container_screen"};

    std::atomic<bool> s_pauseOpen = false, s_containerOpen = false, s_chatOpen = false;
    std::atomic<ULONGLONG> s_chatAt = 0;
    bool s_screenInPass = false, s_pauseInPass = false, s_otherInPass = false, s_chatInPass = false;
    int s_cleanPasses = 0;
    void NoteScreen(const std::string& name)
    {
        static const std::set<std::string> kOverlays = {"chat_screen", "toast_screen", "debug_screen"};
        if (!kOverlays.count(name) && name.find("hud") == std::string::npos)
        {
            s_screenAt = GetTickCount64();
            if (!UiTree::IsContainer(name)) s_containerOpen = false, s_otherInPass = true; // one over an inventory counts
            else if (!s_screenOpen) s_containerOpen = true;
            s_screenOpen = s_screenInPass = true;
            if (name == "pause_screen") s_pauseOpen = s_pauseInPass = true;
            s_cleanPasses = 0;
        }
        else if (name == "toast_screen") // the last screen of each pass: counts frames at any frame rate
        {
            if (!s_screenInPass && ++s_cleanPasses >= 2) s_screenOpen = false;
            if (!s_pauseInPass) s_pauseOpen = false;
            if (s_screenInPass) s_containerOpen = !s_otherInPass;
            if (!s_chatInPass) s_chatOpen = false;
            s_screenInPass = s_pauseInPass = s_otherInPass = s_chatInPass = false;
        }
        else if (name == "chat_screen") s_chatAt = GetTickCount64(), s_chatOpen = s_chatInPass = true;
        static std::set<std::string> seen;
        std::lock_guard<std::mutex> lock(s_lock);
        if (seen.insert(name).second) Log("uitree: screen '%s'", name.c_str());
    }

    // ---- Stretched HUD. GuiData (ClientInstance +0x650): picture in px +0x40/+0x44, in UI units +0x50/+0x54. While a HUD
    // screen renders, the UI is `s_stretch` times narrower than the picture: ScreenView +0x18 (its layout), GuiData +0x50
    // (crosshair, vignette, camera overlay and clipping take the screen's width from it). The world matrix widens it again.
    std::atomic<float> s_hudAspect = 0.f, s_stretch = 1.f;
    std::set<uintptr_t> s_stretched; // views laid out for another width, render thread
    std::atomic<int> s_stretchedCount = 0;
    bool s_inHud = false; // a stretched HUD screen is rendering
    void HookScissor(void* ctx);
    using ResizedFn = void(__fastcall*)(void* view);
    ResizedFn s_resized;

    class HudStretchScope
    {
    public:
        HudStretchScope(uintptr_t view, uintptr_t ctx, const std::string& name)
        {
            if (!s_resized || (name != "hud_screen" && name != "hud_crosshair_screen")) return;
            const float aspect = s_hudAspect;
            if (aspect <= 0.f && s_stretched.empty())
            {
                s_stretch = 1.f;
                return;
            }
            uintptr_t gui = 0;
            float px[2]{};
            if (!Game::ClientInstance() || !Game::Read(Game::ClientInstance() + Off::kGuiData, gui) || !gui || !Game::Read(reinterpret_cast<const void*>(gui + 0x40), px, sizeof px) ||
                !Game::Read(gui + 0x50, m_width) || !(px[0] >= 64.f && px[1] >= 64.f && m_width >= 32.f)) return;
            float width = m_width;
            if (aspect > 0.f) width = std::round(m_width / std::clamp(px[0] / px[1] / aspect, 0.4f, 2.5f));
            uint8_t* changed = nullptr;
            float* m = width != m_width ? UiDraw::StackTop(ctx, UiDraw::kWorldStack, changed, [](uintptr_t at, uintptr_t& v) { return Game::Read(at, v); }) : nullptr;
            // Expected: x is only scaled (identity in the game), so that wider = from the screen's left edge.
            if (width != m_width && (!m || !(m[0] > 0.01f && m[0] < 100.f) || std::fabs(m[4]) > 0.01f || std::fabs(m[12]) > 0.5f))
            {
                static bool logged = false;
                if (!logged) logged = true, Log("hud stretch: unexpected world matrix %.5f %.3f (width %.1f), off", m ? m[0] : 0.f, m ? m[12] : 0.f, m_width);
                m = nullptr, width = m_width;
            }
            if (m)
            {
                HookScissor(reinterpret_cast<void*>(ctx));
                s_inHud = true;
                m_gui = gui, m_matrix = m, m_changed = changed;
                memcpy(m_saved, m, sizeof m_saved);
                UiDraw::Widen(m, m_width / width);
                *changed = 1;
                Game::Write(gui + 0x50, width);
            }
            const float stretch = m_width / width;
            if (stretch != s_stretch) Log("hud stretch: %s laid out for %.0f of %.0f units (x%.3f)", name.c_str(), width, m_width, stretch);
            s_stretch = stretch;
            float now = 0.f;
            if (Game::Read(view + 0x18, now) && now != width && (m || s_stretched.count(view)))
            {
                Game::Write(view + 0x18, width);
                s_resized(reinterpret_cast<void*>(view));
            }
            if (m) s_stretched.insert(view);
            else s_stretched.erase(view);
            if (s_stretched.size() > 8) s_stretched.clear(), s_stretched.insert(view); // views of worlds left long ago
            s_stretchedCount = static_cast<int>(s_stretched.size());
        }
        ~HudStretchScope()
        {
            s_inHud = false;
            if (!m_matrix) return;
            Game::Write(m_gui + 0x50, m_width);
            memcpy(m_matrix, m_saved, sizeof m_saved);
            *m_changed = 1;
        }
        HudStretchScope(const HudStretchScope&) = delete;
        HudStretchScope& operator=(const HudStretchScope&) = delete;

    private:
        uintptr_t m_gui = 0;
        float m_width = 0.f, m_saved[16];
        float* m_matrix = nullptr;
        uint8_t* m_changed = nullptr;
    };

    // The game's own shared_ptr, held weakly: it stays valid to ask for after the HUD is gone.
    std::mutex s_modelLock;
    std::weak_ptr<void> s_hudModel;
    uintptr_t s_hudModelRaw[2]{};
    void NoteHudModel(uintptr_t view)
    {
        uintptr_t controller = 0, raw[2]{};
        if (!Game::Read(view + Off::kViewController, controller) || !controller || !Game::Read(reinterpret_cast<const void*>(controller + Off::kControllerModel), raw, sizeof raw) || !raw[0] || !raw[1]) return;
        std::lock_guard lock(s_modelLock);
        if (raw[0] == s_hudModelRaw[0] && raw[1] == s_hudModelRaw[1] && !s_hudModel.expired()) return;
        s_hudModelRaw[0] = raw[0], s_hudModelRaw[1] = raw[1];
        s_hudModel = *reinterpret_cast<const std::shared_ptr<void>*>(controller + Off::kControllerModel);
    }

    using SetupAndRenderFn = void(__fastcall*)(void* view, void* ctx);
    SetupAndRenderFn oSetupAndRender;
    std::atomic<void*> s_ctx = nullptr;
    void __fastcall hkSetupAndRender(void* view, void* ctx)
    {
        s_ctx = ctx;
        {
            uintptr_t tree = 0, root = 0;
            std::string name;
            if (Game::Read(reinterpret_cast<uintptr_t>(view) + 0x50, tree) && tree && Game::Read(tree + 8, root) && root) name = UiTree::Name(root);
            const HudStretchScope stretch(reinterpret_cast<uintptr_t>(view), reinterpret_cast<uintptr_t>(ctx), name);
            std::vector<UiTree::Listener> before;
            {
                std::lock_guard<std::mutex> lock(s_lock);
                before = s_before;
            }
            if (root)
                for (UiTree::Listener l : before) l(root, name);
            oSetupAndRender(view, ctx);
        }
        uintptr_t tree = 0, root = 0;
        if (!Game::Read(reinterpret_cast<uintptr_t>(view) + 0x50, tree) || !tree || !Game::Read(tree + 8, root) || !root) return;
        std::vector<UiTree::Listener> listeners;
        std::string request;
        {
            std::lock_guard<std::mutex> lock(s_lock);
            listeners = s_listeners;
            request = s_logRequest;
        }
        const std::string name = UiTree::Name(root);
        NoteScreen(name);
        if (name == "hud_screen") NoteHudModel(reinterpret_cast<uintptr_t>(view));
        const size_t slash = request.find('/'); // "screen/control": only that control's subtree
        if (!request.empty() && name == request.substr(0, slash))
        {
            if (slash != std::string::npos) root = UiTree::Find(root, request.c_str() + slash + 1);
            {
                std::lock_guard<std::mutex> lock(s_lock);
                s_logRequest.clear();
            }
            if (root) UiTree::LogTree(root, 12);
        }
        for (UiTree::Listener l : listeners) l(root, name);
    }

    using namespace UiDraw;
    std::vector<UiTree::DrawFilter> s_filters; // render thread only
    DrawTextFn oDrawText;

    // Which control draws: text and images reach the context without it.
    uintptr_t s_drawing = 0;
    using ComponentRenderFn = void(__fastcall*)(uintptr_t component, void* ctx);
    ComponentRenderFn oTextRender, oSpriteRender;
    void __fastcall hkTextRender(uintptr_t component, void* ctx)
    {
        const uintptr_t outer = s_drawing;
        if (!Game::Read(component + 8, s_drawing)) s_drawing = 0;
        oTextRender(component, ctx);
        s_drawing = outer;
    }
    // Images are changed in the queue, right after their control added them: that covers every way an image is drawn.
    size_t ImageQueue(void* ctx, Image*& first)
    {
        uintptr_t range[2]{};
        if (!Game::Read(static_cast<uint8_t*>(ctx) + kImageQueue, range, sizeof range) || !range[0] || range[1] < range[0]) return 0;
        first = reinterpret_cast<Image*>(range[0]);
        return (range[1] - range[0]) / sizeof(Image);
    }
    void __fastcall hkSpriteRender(uintptr_t component, void* ctx)
    {
        Image* queue = nullptr;
        const size_t before = ImageQueue(ctx, queue);
        const uintptr_t outer = s_drawing;
        if (!Game::Read(component + 8, s_drawing)) s_drawing = 0;
        oSpriteRender(component, ctx);
        const size_t after = ImageQueue(ctx, queue); // may have moved
        if (after > before)
            for (const UiTree::DrawFilter& f : s_filters)
                if (f.image) f.image(queue + before, after - before);
        s_drawing = outer;
    }

    ScissorFn oScissor;
    void __fastcall hkScissor(void* ctx, const float* area) // goes to pixels by the UI scale alone
    {
        const float k = s_stretch, a[4] = {area[0] * k, area[1] * k, area[2], area[3]};
        oScissor(ctx, s_inHud ? a : area);
    }
    void HookScissor(void* ctx)
    {
        static bool done = false;
        if (done) return;
        done = true;
        ModuleUtil::Hook((*static_cast<void***>(ctx))[kScissor], &hkScissor, reinterpret_cast<void**>(&oScissor), "MinecraftUIRenderContext::enableScissorTest");
    }

    void __fastcall hkDrawText(void* ctx, void* font, const float* rect, void* text, const float* color, float alpha, int align,
                               const TextMeasure* measure, const void* caret)
    {
        float r[4];
        TextMeasure m{};
        memcpy(r, rect, sizeof r);
        memcpy(&m, measure, 10);
        for (const UiTree::DrawFilter& f : s_filters)
            if (f.text) f.text(r, &m.size);
        oDrawText(ctx, font, r, text, color, alpha, align, &m, caret); // copies all of it into its queue
    }
    // Depth-first; `visit` returns false to skip a control's children.
    template <class F>
    void Walk(uintptr_t c, int depth, F&& visit)
    {
        if (!c || depth > 40 || !visit(c)) return;
        std::vector<uintptr_t> kids;
        UiTree::Children(c, kids);
        for (uintptr_t k : kids) Walk(k, depth + 1, visit);
    }

    void LogRec(uintptr_t c, int depth, int maxDepth)
    {
        if (!c || depth > maxDepth) return;
        float p[2]{}, s[2]{};
        Game::Read(reinterpret_cast<const void*>(c + 0x10), p, sizeof p);
        Game::Read(reinterpret_cast<const void*>(c + 0x48), s, sizeof s);
        Log("ui: %*s%s  (%.1f %.1f  %.1fx%.1f)", depth * 2, "", UiTree::Name(c).c_str(), p[0], p[1], s[0], s[1]);
        std::vector<uintptr_t> kids;
        UiTree::Children(c, kids);
        for (uintptr_t k : kids) LogRec(k, depth + 1, maxDepth);
    }
}

namespace UiTree
{
    bool Install()
    {
        static const bool ok = ModuleUtil::Hook(Sigs::Resolve(Sigs::ScreenViewRender), &hkSetupAndRender,
                                                reinterpret_cast<void**>(&oSetupAndRender), "ScreenView::setupAndRender");
        if (ok && !s_resized) s_resized = reinterpret_cast<ResizedFn>(Sigs::Resolve(Sigs::ScreenViewResized));
        return ok;
    }
    void Listen(Listener listener, bool beforeRender)
    {
        std::lock_guard<std::mutex> lock(s_lock);
        (beforeRender ? s_before : s_listeners).push_back(listener);
    }

    std::shared_ptr<void> HudModel()
    {
        std::lock_guard lock(s_modelLock);
        return s_hudModel.lock();
    }
    bool GameScreenOpen() { return s_screenOpen && GetTickCount64() - s_screenAt < 1000; }
    bool ContainerOpen() { return s_containerOpen && GameScreenOpen(); }
    bool ChatOpen() { return s_chatOpen && GetTickCount64() - s_chatAt < 1000; }
    bool IsContainer(std::string_view screen)
    {
        if (screen.ends_with("_pocket")) screen.remove_suffix(7);
        return std::ranges::find(kContainers, screen) != std::end(kContainers);
    }
    bool PauseScreenOpen() { return pretendPaused || (s_pauseOpen && GameScreenOpen()); }
    void AddDrawFilter(const DrawFilter& filter)
    {
        s_filters.push_back(filter);
        static bool done = false;
        void* ctx = s_ctx;
        if (done || !ctx) return;
        done = true;
        void** vt = *static_cast<void***>(ctx);
        ModuleUtil::Hook(vt[kDrawText], &hkDrawText, reinterpret_cast<void**>(&oDrawText), "MinecraftUIRenderContext::drawText");
        ModuleUtil::Hook(Sigs::Resolve(Sigs::TextComponentRender), &hkTextRender, reinterpret_cast<void**>(&oTextRender), "TextComponent::render");
        ModuleUtil::Hook(Sigs::Resolve(Sigs::SpriteComponentRender), &hkSpriteRender, reinterpret_cast<void**>(&oSpriteRender), "SpriteComponent::render");
    }
    uintptr_t Drawing() { return s_drawing; }
    uintptr_t Parent(uintptr_t c)
    {
        uintptr_t p = 0;
        return c && Game::Read(c + 0x88, p) ? p : 0;
    }

    void SetHudAspect(float aspect) { s_hudAspect = aspect; }
    float HudStretch() { return s_stretch; }
    void WaitHudRestored()
    {
        for (int i = 0; i < 30 && s_stretchedCount > 0; ++i) Sleep(10);
    }
    void* RenderContext() { return s_ctx; }
    std::string Name(uintptr_t c) { return Game::ReadString(c + 0x20); }
    bool Children(uintptr_t c, std::vector<uintptr_t>& out)
    {
        uintptr_t range[2]{};
        if (!Game::Read(reinterpret_cast<const void*>(c + 0x98), range, sizeof range) || range[1] < range[0] || range[1] - range[0] > 0x10 * 512)
            return false;
        for (uintptr_t p = range[0]; p < range[1]; p += 0x10)
            if (uintptr_t child = 0; Game::Read(p, child) && child) out.push_back(child);
        return true;
    }
    uintptr_t Find(uintptr_t c, const char* name)
    {
        uintptr_t found = 0;
        Walk(c, 0, [&](uintptr_t k) {
            if (!found && Name(k) == name) found = k;
            return !found;
        });
        return found;
    }
    void FindAll(uintptr_t c, const char* name, std::vector<uintptr_t>& out)
    {
        Walk(c, 0, [&](uintptr_t k) {
            if (Name(k) == name) out.push_back(k);
            return out.size() < 1000;
        });
    }
    void Collect(uintptr_t c, std::vector<uintptr_t>& out)
    {
        Walk(c, 0, [&](uintptr_t k) {
            out.push_back(k);
            return out.size() < 1000;
        });
    }
    void UpdatePositions(uintptr_t c)
    {
        Walk(c, 0, [](uintptr_t k) {
            float pos[2]{};
            Game::Read(reinterpret_cast<const void*>(k + 0x10), pos, sizeof pos);
            std::vector<uintptr_t> kids;
            Children(k, kids);
            for (uintptr_t child : kids)
            {
                float rel[2]{};
                if (!Game::Read(reinterpret_cast<const void*>(child + 0x40), rel, sizeof rel)) continue;
                const float abs[2] = {pos[0] + rel[0], pos[1] + rel[1]};
                Game::Write(reinterpret_cast<void*>(child + 0x10), abs, sizeof abs);
            }
            return true;
        });
    }
    bool SetX(uintptr_t c, float x)
    {
        float old = 0.f;
        if (!c || !Game::Read(c + 0x10, old)) return false;
        if (old != x)
        {
            Game::Write(c + 0x10, x);
            UpdatePositions(c);
        }
        return true;
    }
    bool MoveAway(uintptr_t root, const char* name, bool away)
    {
        const uintptr_t c = Find(root, name);
        float x = 0.f;
        if (!c || !Game::Read(c + 0x10, x)) return false;
        if (away == (x >= 20000.f)) return true;
        return SetX(c, x + (away ? 20000.f : -20000.f));
    }
    void LogTree(uintptr_t c, int maxDepth) { LogRec(c, 0, maxDepth); }
    void RequestLog(const char* screen)
    {
        std::lock_guard<std::mutex> lock(s_lock);
        s_logRequest = screen;
    }
}
