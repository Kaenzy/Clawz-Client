// Hotbar Animations: slides the vanilla selection frame image (driven from HotBarDropRenderer::render).
#include "common.h"

namespace
{
    using namespace ModuleUtil;

    // ------------------------------------------------------------ Hotbar Animations
    // The vanilla selection frame is a per-slot image ("hotbar_slot_selected_image", first child of each
    // "gui_hotbar_grid_item") that the "#slot_selected" binding shows on the selected slot only. The
    // module keeps that and moves the visible image's absolute x (+0x70; vanilla = slot x - 2) toward
    // the selected slot every frame, so the game's own frame glides. Driven from HotBarDropRenderer::render
    // (vtable[4], once per slot "hotbar_renderer" control while the HUD draws: index = self vtable
    // +0x60, absolute UI position +0x70/+0x74, parent +0x80, children vector +0x90).
    class HotbarAnimations : public Module
    {
    public:
        HotbarAnimations() : Module("Hotbar Animations", "The selection frame slides smoothly between slots", Category::Hud)
        {
            settings.push_back(Setting::MakeSlider("Speed", 18.f, 4.f, 40.f, "%.0f"));
        }

        struct Slot
        {
            uintptr_t item = 0, image = 0; // grid item, its selected-frame image
            float x = 0.f;                 // slot control x (UI units)
        };
        Slot slots[9];
        float animX = -1.f;
        double last = 0.0;

        void OnDisable() override { Restore(); }
        void Restore() // vanilla positions back (the frame stays wherever we left it otherwise)
        {
            for (Slot& sl : slots)
                if (sl.image) Game::Write(sl.image + 0x70, sl.x - 2.f);
            animX = -1.f;
        }
    };
    HotbarAnimations* s_hotbar;

    using HotbarFn = void(__fastcall*)(void** self, uint8_t* ctx, uint8_t* control, void* a4, void* a5);
    HotbarFn oHotbar;

    // A control's name: std::string at +0x18.
    bool ControlNameIs(uintptr_t c, const char* name)
    {
        uint64_t size = 0, cap = 0;
        const size_t len = strlen(name);
        if (!Game::Read(c + 0x28, size) || !Game::Read(c + 0x30, cap) || size != len || cap < 15) return false;
        uintptr_t src = c + 0x18;
        if (cap > 15 && !Game::Read(src, src)) return false;
        char buf[64];
        return len < sizeof buf && Game::Read(reinterpret_cast<const void*>(src), buf, len) && !memcmp(buf, name, len);
    }

    void __fastcall hkHotbar(void** self, uint8_t* ctx, uint8_t* control, void* a4, void* a5)
    {
        oHotbar(self, ctx, control, a4, a5);
        if (!s_hotbar || !s_hotbar->enabled) return;
        using IndexFn = int(__fastcall*)(void**, uint8_t*);
        const int i = reinterpret_cast<IndexFn>((*reinterpret_cast<void***>(self))[0x60 / 8])(self, control);
        if (i < 0 || i > 8) return;
        auto& sl = s_hotbar->slots[i];
        const uintptr_t c = reinterpret_cast<uintptr_t>(control);
        uintptr_t item = 0;
        if (!Game::Read(c + 0x80, item) || !Game::Read(c + 0x70, sl.x)) return;
        if (item != sl.item) // (re)built HUD: find this slot's frame image
        {
            sl.item = item;
            sl.image = 0;
            uintptr_t first = 0, image = 0;
            if (Game::Read(item + 0x90, first) && Game::Read(first, image) && ControlNameIs(image, "hotbar_slot_selected_image"))
                sl.image = image;
        }

        int selected = -1;
        uintptr_t inv = 0;
        if (const uintptr_t p = Game::LocalPlayer(); p && Game::Read(p + 0x1450, inv) && inv) Game::Read(inv + 0x10, selected);
        if (selected < 0 || selected > 8 || !s_hotbar->slots[selected].image) return;
        const double now = Seconds();
        const float dt = static_cast<float>(std::clamp(now - s_hotbar->last, 0.0, 0.1));
        s_hotbar->last = now;
        const float target = s_hotbar->slots[selected].x;
        float& x = s_hotbar->animX;
        if (x < 0.f || dt >= 0.1f) x = target; // first frame / hotbar was hidden
        x += (target - x) * (1.f - std::exp(-s_hotbar->settings[0].value * dt));
        if (std::fabs(target - x) < 0.01f) x = target;
        // Drawn before this slot's renderer in its own item, so this lands next frame for slots
        // already drawn: the visible frame lags at most one frame.
        Game::Write(s_hotbar->slots[selected].image + 0x70, x - 2.f);
    }
}

Module* CreateHotbarAnimations()
{
    s_hotbar = new HotbarAnimations();
    if (void** hotbar = Game::FindVTable(".?AVHotBarDropRenderer@@"))
        s_hotbar->available = Hook(hotbar[4], &hkHotbar, reinterpret_cast<void**>(&oHotbar), "hotbar slot renderer");
    else s_hotbar->available = false;
    return s_hotbar;
}
