// First Person Body: your own body (and armor) stays rendered in first person.
// - LevelRendererPlayer's entity collection @0x1405BBC57: `cmp [option+0x98], 0` (perspective option,
//   0 = first person) / `jne` past a block that sets r15 = "skip the camera entity". Patched to an
//   unconditional jmp, the local player is collected like in third person (from the user's Cheat
//   Engine table).
// - The head would then sit around the camera (you'd look out from inside it), so while the player
//   entity render dispatcher draws the local player in first person, head parts are
//   skipped in ModelPart::render (0x140446360, part in rcx). Players use per-skin geometry models,
//   so parts are recognised by shape: ModelPart pivot +0x00 (head, hat, helmet and body pivot at
//   0,0,0), cube vector +0x38 (0xB8 per cube, min corner +0x18): a head box reaches up to y = -8
//   (hat / armor inflate it a little), the body starts at y = 0.
#include "common.h"
#include "chunkcapture.h"
#include <intrin.h>
#include <unordered_map>

namespace
{
    using namespace ModuleUtil;

    class FirstPersonBody : public PatchModule
    {
    public:
        FirstPersonBody()
            : PatchModule("First Person Body", "See your own body and armor when you look down", Category::Player,
                          "83 B9 98 00 00 00 00 75 2E 49 8B 85 40 14 00 00", 7, {0x75}, {0xEB})
        {
            settings.push_back(Setting::MakeSlider("Body offset", 35.f, 0.f, 80.f, "%.0f cm")
                                   .Desc("How far behind the camera your body is drawn, so it doesn't fill the view when you look down"));
            settings.push_back(Setting::MakeToggle("Show arms", true).Desc("The body's own arms and held item"));
            settings.push_back(Setting::MakeToggle("First-person hand", false).Desc("The normal floating hand and item on top of the view"));
        }
        float Offset() const { return settings[0].value / 100.f; }
        bool Arms() const { return settings[1].on; }
        bool Hand() const { return settings[2].on; }

        // The first-person hand passes (0x140356670 / 0x140356120) draw arm + item through
        // `call [rax+0x330]`: nopped while the vanilla hand is hidden.
        uint8_t* handCalls[2] = {};
        bool handHidden = false;
        void SetHandHidden(bool hide)
        {
            if (hide == handHidden) return;
            handHidden = hide;
            static const std::vector<uint8_t> call{0xFF, 0x90, 0x30, 0x03, 0x00, 0x00}, nops(6, 0x90);
            for (uint8_t* c : handCalls)
                if (c) Modules::WriteBytes(c, hide ? nops : call);
        }
        ~FirstPersonBody() override;
        void OnEnable() override { PatchModule::OnEnable(); SetHandHidden(!Hand()); }
        void OnDisable() override { PatchModule::OnDisable(); SetHandHidden(false); }
        void OnFrame() override { SetHandHidden(!Hand()); }
    };
    FirstPersonBody* s_module;

    // Render thread only (both hooks run inside the world pass).
    bool s_inSelf = false;
    enum class Part : uint8_t { Other, Head, Arm };
    std::unordered_map<uintptr_t, Part> s_parts; // part -> kind (parts live as long as their model)

    // Head / hat / helmet: pivot 0,0,0 with a cube reaching up to y = -8. Arms (and sleeves, armor
    // arms): pivot +-5, 2.
    Part Kind(uintptr_t part)
    {
        if (auto it = s_parts.find(part); it != s_parts.end()) return it->second;
        float pivot[3] = {};
        uintptr_t begin = 0, end = 0;
        Part kind = Part::Other;
        if (Game::Read(reinterpret_cast<const void*>(part), pivot, sizeof pivot))
        {
            if (std::fabs(std::fabs(pivot[0]) - 5.f) < 0.01f && std::fabs(pivot[1] - 2.f) < 0.01f) kind = Part::Arm;
            else if (std::fabs(pivot[0]) < 0.01f && std::fabs(pivot[1]) < 0.01f && Game::Read(part + 0x38, begin) && Game::Read(part + 0x40, end) &&
                     end > begin && (end - begin) % 0xB8 == 0)
                for (uintptr_t c = begin; c < end && kind == Part::Other; c += 0xB8)
                {
                    float mn[3] = {};
                    if (Game::Read(reinterpret_cast<const void*>(c + 0x18), mn, sizeof mn) && mn[1] < -6.f) kind = Part::Head;
                }
        }
        if (s_parts.size() > 4096) s_parts.clear(); // models come and go (skin changes)
        s_parts[part] = kind;
        return kind;
    }

    using PartRenderFn = void(__fastcall*)(uintptr_t part, void* a, float scale, void* c);
    PartRenderFn oPartRender;
    void __fastcall hkPartRender(uintptr_t part, void* a, float scale, void* c)
    {
        if (s_inSelf)
        {
            const Part kind = Kind(part);
            if (kind == Part::Head || (kind == Part::Arm && !s_module->Arms())) return;
        }
        oPartRender(part, a, scale, c);
    }

    // ItemInHandRenderer item draw (renderer, entity, ItemInstance*, ...) @0x14059F300: the body's
    // held item (called from the humanoid renderer 0x14056A570). The first-person hand draws its own.
    using ItemFn = void(__fastcall*)(uintptr_t, uintptr_t, void*, char, uint32_t, char, char);
    ItemFn oItem;
    bool s_inShadowSelf = false; // the shadow-only whole-body draw (hkDispatch)
    void __fastcall hkItem(uintptr_t r, uintptr_t entity, void* item, char a, uint32_t b, char c, char d)
    {
        if (s_inSelf && !s_module->Arms()) return;
        // Own body in first person: the renderer still holds the last item after the hand was emptied
        // (its shadow showed an item that isn't held). The selected slot decides.
        char held[64];
        if ((s_inSelf || s_inShadowSelf) && !Game::HeldItem(held, sizeof held)) return;
        oItem(r, entity, item, a, b, c, d);
    }

    // EntityRenderDispatcher::render (dispatcher, entity, camera-relative pos, yaw, partial) @0x14055D640:
    // calls the entity renderer's vtable +0x28 (model), +0x48 and +0x40, so armor and attachments
    // drawn by any of them are covered.
    using DispatchFn = void*(__fastcall*)(uintptr_t dispatcher, uintptr_t entity, void* pos, float yaw, float partial);
    DispatchFn oDispatch;
    // Return address of the world's per-entity call (0x14055D7B0 -> here): the inventory / paperdoll
    // previews render the local player through the same function and must keep their head.
    void* s_worldCall = nullptr;
    // Shader pack shadow body (ChunkCapture::g_playerShadow, Present thread at frame start): the local player is
    // collected in first person also while the module is off, and drawn a second time, whole and where it really
    // is, into the shadow map only.
    bool s_shadowBody = false;
    void PlayerShadow(bool wanted)
    {
        s_shadowBody = wanted;
        if (!s_module || !s_module->address) return;
        const bool patch = wanted || s_module->enabled;
        const uint8_t want = patch ? s_module->patched[0] : s_module->original[0];
        if (*s_module->address != want) Modules::WriteBytes(s_module->address, {want});
    }

    FirstPersonBody::~FirstPersonBody()
    {
        // Unload (modules go before the capture): the shadow body's patch must not stay behind (a patched byte
        // at load reads as "module on").
        ChunkCapture::g_playerShadow = nullptr;
        s_shadowBody = false;
        if (address && !enabled && *address != original[0]) Modules::WriteBytes(address, original);
        if (s_module == this) s_module = nullptr;
    }

    void* __fastcall hkDispatch(uintptr_t dispatcher, uintptr_t entity, void* pos, float yaw, float partial)
    {
        const bool self = entity && pos && entity == Game::LocalPlayer() && Perspective() == 0 && _ReturnAddress() == s_worldCall;
        if (!self) return oDispatch(dispatcher, entity, pos, yaw, partial);
        const bool visible = s_module && s_module->enabled;
        void* r = nullptr;
        if (visible)
        {
            // Drawn a little behind the camera along the view's yaw (forward = -sin, +cos); not in the shadow.
            float camYaw = 0.f, moved[3];
            Game::Read(entity + 0xBC, camYaw);
            memcpy(moved, pos, sizeof moved);
            const float a = camYaw * kPi / 180.f, d = s_module->Offset();
            moved[0] += std::sin(a) * d;
            moved[2] -= std::cos(a) * d;
            s_inSelf = true;
            ChunkCapture::SetEntityPass(s_shadowBody ? ChunkCapture::kEntityCameraOnly : ChunkCapture::kEntityBoth);
            r = oDispatch(dispatcher, entity, moved, yaw, partial);
            s_inSelf = false;
        }
        if (s_shadowBody || !visible)
        {
            // Whole body at the real position, shadow map only (also swallows the draw when collected by a stale patch).
            ChunkCapture::SetEntityPass(ChunkCapture::kEntityShadowOnly);
            s_inShadowSelf = true;
            void* r2 = oDispatch(dispatcher, entity, pos, yaw, partial);
            s_inShadowSelf = false;
            if (!visible) r = r2;
        }
        ChunkCapture::SetEntityPass(ChunkCapture::kEntityBoth);
        return r;
    }
}

Module* CreateFirstPersonBody()
{
    s_module = new FirstPersonBody();
    uint8_t* dispatch = Modules::FindPattern("48 89 5C 24 08 48 89 6C 24 10 48 89 74 24 18 57 48 83 EC 60 8B 82 4C 01 00 00");
    // ModelPart::render: its prologue up to the never-render (+0x80) / visible (+0x35) checks.
    uint8_t* partRender = Modules::FindPattern("48 8B C4 57 48 81 EC D0 00 00 00 48 C7 44 24 30 FE FF FF FF 48 89 58 08 48 89 68 10 48 89 70 18 "
                                               "0F 29 70 E8 0F 29 78 D8 44 0F 29 48 C8 0F 28 F2 48 8B F2 48 8B F9 80 B9 80 00 00 00 00 0F 85");
    if (!s_module->available || !dispatch || !partRender ||
        !Hook(dispatch, &hkDispatch, reinterpret_cast<void**>(&oDispatch), "EntityRenderDispatcher::render") ||
        !Hook(partRender, &hkPartRender, reinterpret_cast<void**>(&oPartRender), "ModelPart::render"))
        s_module->available = false;
    if (uint8_t* c = Modules::FindPattern("F3 0F 11 4C 24 34 F3 0F 11 54 24 38 E8 BB FD FF FF")) s_worldCall = c + 17;
    if (s_module->available) ChunkCapture::g_playerShadow = &PlayerShadow;
    else s_module->available = false;
    if (uint8_t* c = Modules::FindPattern("49 8B 06 0F 28 DE 41 B0 01 49 8B D7 49 8B CE FF 90 30 03 00 00")) s_module->handCalls[0] = c + 15;
    if (uint8_t* c = Modules::FindPattern("48 8B 06 0F 28 DE 45 33 C0 49 8B D6 48 8B CE FF 90 30 03 00 00")) s_module->handCalls[1] = c + 15;
    if (uint8_t* item = Modules::FindPattern("48 8B C4 55 56 57 41 54 41 55 41 56 41 57 48 8D A8 F8 FE FF FF 48 81 EC D0 01 00 00 48 C7 45 A0 FE FF FF FF"))
        Hook(item, &hkItem, reinterpret_cast<void**>(&oItem), "ItemInHandRenderer item");
    return s_module;
}

void DebugSetPerspective(int v) { ModuleUtil::SetPerspective(v); } // clawz.page "persp:<n>"
