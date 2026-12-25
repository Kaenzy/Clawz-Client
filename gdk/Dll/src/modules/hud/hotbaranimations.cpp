// Hotbar Animations: the vanilla selection frame slides between slots instead of jumping.
// Every "gui_hotbar_grid_item" in hud_screen starts with a "hotbar_slot_selected_image" (the frame, 24x24 at
// slot -2, -1), shown by the HUD's "#slot_selected" binding (HudScreenController binding switch, FNV-1a
// 0xEAA1534A: visible = collection index == selected slot). Moving whichever image was visible left one
// frame at the new slot on every change (a newly shown image is laid out and drawn inside the render
// call), so while enabled that compare is patched to "index == 0": slot 0's frame is always the visible
// one and is moved to the animated position just before the HUD renders (UiTree before-render listener).
// Switching to a slot on the left can make the game lay the HUD out inside that render call, putting the image
// back at slot 0 for a frame (measured with clawz.page hotbartrace), after our write and before its draw. So the
// draw itself is corrected too: MinecraftUIRenderContext::drawImage of that image at its slot 0 spot.
// The hud has several hotbar layouts (with / without the XP bar, creative ...), only the one in use has a sized image.
#include "common.h"
#include "sigs.h"
#include "uitree.h"

namespace
{
    using namespace ModuleUtil;

    void InstallDrawHook();
    int s_corrected = 0;

    class HotbarAnimations : public PatchModule
    {
    public:
        HotbarAnimations()
            : PatchModule("Hotbar Animations", "The selection frame slides smoothly between slots", Category::Hud,
                          Sigs::HotbarSelected.pattern, 0,
                          {Sigs::kHotbarSelectedCompare, Sigs::kHotbarSelectedCompare + 6},  // cmp ebx, [rbp+...] (the selected slot)
                          {0x83, 0xFB, 0x00, 0x90, 0x90, 0x90})  // cmp ebx, 0
        {
            settings.push_back(Setting::MakeSlider("Speed", 18.f, 4.f, 40.f, "%.0f"));
        }

        void Frame(uintptr_t root)
        {
            if (!enabled) return void(m_x = -1.f);
            // Layouts of 9 slots each, in tree order; the one in use is the one whose frame image has a size.
            std::vector<uintptr_t> items, images;
            std::vector<float> xs;
            UiTree::FindAll(root, "gui_hotbar_grid_item", items);
            for (size_t g = 0; g + 9 <= items.size(); g += 9)
            {
                std::vector<uintptr_t> groupImages;
                std::vector<float> groupXs;
                bool shown = false;
                for (size_t k = g; k < g + 9; ++k)
                {
                    float pos[2]{}, size[2]{};
                    std::vector<uintptr_t> kids;
                    if (!Game::Read(reinterpret_cast<const void*>(items[k] + 0x10), pos, sizeof pos)) break;
                    if (!UiTree::Children(items[k], kids) || kids.empty() || UiTree::Name(kids[0]) != "hotbar_slot_selected_image") break;
                    if (Game::Read(reinterpret_cast<const void*>(kids[0] + 0x48), size, sizeof size) && size[0] > 0.f) shown = true;
                    groupImages.push_back(kids[0]);
                    groupXs.push_back(pos[0]);
                }
                if (shown && groupImages.size() == 9) images.swap(groupImages), xs.swap(groupXs);
            }
            const int selected = Game::SelectedSlot();
            float rel = 0.f; // the frame's offset in its slot (-2)
            if (images.empty() || selected < 0 || !Game::Read(images[0] + 0x40, rel))
            {
                // Nothing to animate: give the frame back to the game instead of leaving it on slot 0.
                m_x = -1.f;
                if (++m_misses == 30 && !m_vanilla)
                {
                    PatchModule::OnDisable();
                    m_vanilla = true;
                    Log("hotbar: no layout in use (%d items), vanilla frame", static_cast<int>(items.size()));
                }
                return;
            }
            m_misses = 0;
            if (m_vanilla)
            {
                PatchModule::OnEnable();
                m_vanilla = false;
            }
            if (images[0] != m_image) m_x = -1.f; // another layout: no sliding across
            const float target = xs[selected] + rel;
            const double now = Seconds();
            const float dt = static_cast<float>(std::clamp(now - m_last, 0.0, 0.1));
            m_last = now;
            if (m_x < 0.f || dt >= 0.1f) m_x = target; // first frame / HUD was hidden
            m_x += (target - m_x) * (1.f - std::exp(-settings[0].value * dt));
            if (std::fabs(target - m_x) < 0.01f) m_x = target;
            UiTree::SetX(images[0], m_x);
            m_image = images[0], m_home = xs[0] + rel;
            Game::Read(m_image + 0x14, m_y);
            Game::Read(reinterpret_cast<const void*>(m_image + 0x48), m_size, sizeof m_size);
            InstallDrawHook();
        }

        // Render thread: the x to draw the frame at instead of `x`, or `x`.
        float DrawX(float x, float y, float w, float h) const
        {
            if (!enabled || !m_image || m_x < 0.f || std::fabs(x - m_home) > 0.01f || std::fabs(x - m_x) <= 0.01f) return x;
            if (std::fabs(y - m_y) > 0.01f || std::fabs(w - m_size[0]) > 0.01f || std::fabs(h - m_size[1]) > 0.01f) return x;
            ++s_corrected;
            return m_x;
        }

        // The frame image back at slot 0: the game only moves it again at its next layout.
        void OnDisable() override
        {
            PatchModule::OnDisable();
            m_vanilla = false, m_misses = 0;
            if (m_image) UiTree::SetX(m_image, m_home);
            m_image = 0, m_x = -1.f;
        }

        // clawz.page hotbartrace: after the HUD rendered, did the game's layout move the frame off our position?
        void Trace()
        {
            if (!m_image || Seconds() > traceUntil) return;
            float x = 0.f;
            Game::Read(m_image + 0x10, x);
            ++m_traceFrames;
            if (std::fabs(x - m_x) > 0.01f) Log("hotbar trace: frame %d, layout moved the frame to %.2f, ours %.2f (slot %d), draws corrected so far %d", m_traceFrames, x, m_x, Game::SelectedSlot(), s_corrected);
            else if (m_traceFrames % 120 == 0) Log("hotbar trace: frame %d ok, x %.2f", m_traceFrames, x);
        }
        double traceUntil = 0.0;

    private:
        float m_x = -1.f, m_home = 0.f, m_y = 0.f, m_size[2] = {};
        double m_last = 0.0;
        uintptr_t m_image = 0;
        int m_traceFrames = 0, m_misses = 0;
        bool m_vanilla = false;
    };
    HotbarAnimations* s_hotbar;

    void DrawFrameImage(UiDraw::Image* pieces, size_t count)
    {
        if (!s_hotbar) return;
        for (UiDraw::Image* i = pieces; i < pieces + count; ++i) i->pos[0] = s_hotbar->DrawX(i->pos[0], i->pos[1], i->size[0], i->size[1]);
    }
    void InstallDrawHook()
    {
        static bool done = false;
        if (done) return;
        done = true;
        UiTree::AddDrawFilter({&DrawFrameImage, nullptr});
    }

    void OnScreen(uintptr_t root, const std::string& name)
    {
        if (name == "hud_screen" && s_hotbar) s_hotbar->Frame(root);
    }
    void AfterScreen(uintptr_t, const std::string& name)
    {
        if (name == "hud_screen" && s_hotbar) s_hotbar->Trace();
    }
}

Module* CreateHotbarAnimations()
{
    s_hotbar = new HotbarAnimations();
    const bool ui = UiTree::Install(); // also tells the HUD when a game screen is open
    if (s_hotbar->available) s_hotbar->available = ui;
    UiTree::Listen(&OnScreen, true);
    UiTree::Listen(&AfterScreen, false);
    return s_hotbar;
}

void HotbarDebugTrace() { if (s_hotbar) s_hotbar->traceUntil = ModuleUtil::Seconds() + 20.0; }
