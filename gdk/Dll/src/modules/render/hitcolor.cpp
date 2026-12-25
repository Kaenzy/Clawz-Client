// Hit Color: recolors the damage tint of hurt entities. Two renderers:
// - World entities (batched renderer rva 0x5fe3770): `movaps xmm6,[rip+constant]` @ rva 0x5fef072 loads a
//   hardcoded {1,0,0,0.25} tint, later written to the OverlayColor uniform. The constant is shared with other
//   code, so that instruction's displacement is repointed at our own block (s_tint), within +-2 GB of it.
//   The block is never freed: the game may still be using it for the frame in flight during an unload.
// - Pause screen paperdoll: RenderController::getOverlayColor(self, Color* out, ctx); actor = *(ctx + 0x38),
//   Game::HurtTime > 0. For those the result is replaced.
#include "common.h"
#include "sigs.h"
#include "doll.h"

namespace
{
    using namespace ModuleUtil;

    constexpr uintptr_t kCtxActor = 0x38;

    float* s_tint;        // {r, g, b, a} near the game's code
    uint8_t* s_load;      // the movaps
    int32_t s_loadDisp;   // its original displacement

    void SetDisp(int32_t disp)
    {
        std::vector<uint8_t> bytes(4);
        memcpy(bytes.data(), &disp, 4);
        Modules::WriteBytes(s_load + 3, bytes);
    }

    uint8_t* s_death; // jle that skips the death half of "hurt or dying"
    void SetDeath(bool tinted) // off: always skipped
    {
        const uint8_t want = tinted ? 0x7E : 0xEB;
        if (s_death && *s_death != want) Modules::WriteBytes(s_death, {want});
    }

    class HitColor : public Module
    {
    public:
        void OnEnable() override
        {
            if (!s_load || !s_tint) return;
            WriteTint();
            SetDisp(static_cast<int32_t>(reinterpret_cast<uint8_t*>(s_tint) - (s_load + 7)));
            SetDeath(settings[2].on);
        }
        void OnDisable() override
        {
            if (s_load) SetDisp(s_loadDisp);
            SetDeath(true);
        }
        void OnFrame() override
        {
            WriteTint();
            SetDeath(settings[2].on);
        }
        void WriteTint() const
        {
            if (!s_tint) return;
            const uint32_t c = settings[0].color;
            s_tint[0] = (c & 0xFF) / 255.f;
            s_tint[1] = ((c >> 8) & 0xFF) / 255.f;
            s_tint[2] = ((c >> 16) & 0xFF) / 255.f;
            s_tint[3] = settings[1].value / 100.f;
        }

        HitColor() : Module("Hit Color", "Change the color and opacity of the damage tint on entities", Category::Render)
        {
            settings.push_back(Setting::MakeColor("Color", IM_COL32(255, 255, 255, 255)));
            settings.push_back(Setting::MakeSlider("Opacity", 45.f, 0.f, 100.f, "%.0f%%"));
            settings.push_back(Setting::MakeToggle("Include death animation", true).Desc("Off: a dying player or mob falls over without the tint"));
        }
        void Override(uintptr_t actor, float* color) const
        {
            if (Game::HurtTime(actor) <= 0) return;
            const uint32_t c = settings[0].color; // IM_COL32 layout: R in the low byte
            color[0] = (c & 0xFF) / 255.f;
            color[1] = ((c >> 8) & 0xFF) / 255.f;
            color[2] = ((c >> 16) & 0xFF) / 255.f;
            color[3] = settings[1].value / 100.f;
        }

        // ---- preview: a player that gets hit on a loop (or on click); drag turns it.
        bool HasPreview() const override { return true; }
        const char* PreviewOption(std::vector<const char*>& choices, int& def) override
        {
            choices = {"You", "Steve", "Alex"};
            def = 0;
            return "Model";
        }
        const char* PreviewHint(int option) override { return option == 0 && !m_ownSkin ? "Not in a world: Steve" : "Click to hit"; }

        void OnPreview(ImDrawList* dl, ImVec2 a, ImVec2 b, int option, const PreviewInput& in) override
        {
            const float dt = std::min(ImGui::GetIO().DeltaTime, 0.1f);
            m_time += dt;
            const Doll::Skin skin = Doll::PreviewSkin(option);
            m_ownSkin = skin.own;
            if (!skin.tex) return;

            // A hit every 1.2 s (a click hits now); the tint lasts 0.5 s, like the game's 10-tick hurt time.
            m_next -= dt;
            if (in.clicked || m_next <= 0.f) m_next = 1.2f, m_hurt = 0.5f;
            m_hurt = std::max(m_hurt - dt, 0.f);

            if (in.dragX != 0.f) m_yaw += in.dragX * 0.7f, m_dragged = m_time;
            const float sway = m_time - m_dragged > 3.f ? std::sin((m_time - m_dragged - 3.f) * 0.7f) * 30.f : 0.f;
            Doll::Pose pose;
            pose.yaw = m_yaw + sway;
            pose.swing = std::sin(m_time * 2.2f) * 4.f;
            pose.hop = std::sin(m_hurt / 0.5f * kPi) * 1.6f;

            // Same color the hook gives the game while hurt.
            const uint32_t c = settings[0].color;
            const int alpha = m_hurt > 0.f ? static_cast<int>(255.f * settings[1].value / 100.f) : 0;
            Doll::Draw(dl, a, b, skin, pose, (c & ~IM_COL32_A_MASK) | (ImU32(alpha) << IM_COL32_A_SHIFT));
        }

    private:
        float m_time = 0.f, m_next = 0.6f, m_hurt = 0.f, m_yaw = -25.f, m_dragged = -10.f;
        bool m_ownSkin = false;
    };
    HitColor* s_hitColor;

    using OverlayColorFn = float*(__fastcall*)(void* self, float* out, void* ctx);
    OverlayColorFn oOverlayColor;
    float* __fastcall hkOverlayColor(void* self, float* out, void* ctx)
    {
        float* color = oOverlayColor(self, out, ctx);
        uintptr_t actor = 0;
        if (s_hitColor && s_hitColor->enabled && color && ctx && Game::Read(reinterpret_cast<uintptr_t>(ctx) + kCtxActor, actor) && actor)
            s_hitColor->Override(actor, color);
        return color;
    }
}

Module* CreateHitColor()
{
    s_hitColor = new HitColor();
    Hook(Sigs::Resolve(Sigs::GetOverlayColor), &hkOverlayColor, reinterpret_cast<void**>(&oOverlayColor), "RenderController::getOverlayColor");
    s_load = Sigs::Resolve(Sigs::BatchedHurtTint);
    if (s_load)
    {
        memcpy(&s_loadDisp, s_load + 3, 4);
        s_tint = AllocNear(s_load);
    }
    if (uint8_t* at = Sigs::Resolve(Sigs::BatchedDeathTint)) s_death = at + Off::kDeathTintJump;
    Log("hitcolor: batched tint load %p, block %p", s_load, s_tint);
    s_hitColor->available = s_load && s_tint;
    return s_hitColor;
}
