// Runs real functions of a game version's exe offline, on made-up objects, to prove that the client calls them
// with the right arguments and reads the right fields. The image is mapped at the exe's own
// base, so its code runs unchanged; only the few imports used here are filled in.
//   gdk\tools\enginetest.bat <version> <image.bin>      (what it needs to know: <version>\facts\enginetest.h)
#include "ecs.h"
#include <csetjmp>
#include "enginetest.h"
#include "offsets.h"
#include "uidraw.h"
#include "handstretch.h"
#include "autoplace.h"
#include <windows.h>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <random>
#include <string>
#include <vector>

namespace Game
{
    bool Read(const void* src, void* dst, size_t size) { return src && (memcpy(dst, src, size), true); }
}

namespace
{
    constexpr uintptr_t kBase = 0x140000000;
    constexpr float kPi = 3.14159265358979f;
    int s_failed = 0;
    void Check(bool ok, const char* what)
    {
        s_failed += !ok;
        printf("%s %s\n", ok ? "ok    " : "FAILED", what);
    }

    // Components as in the game, registered under the game's hashes.
    struct OrbitComponent : IEntityComponent
    {
        static constexpr uint32_t type_hash = 0x2F0FC33F;
        float stiffness[3], polarMin, polarMax, yawMin, yawMax, radius;
        bool invertX, invertY;
        float current[3], ideal[3], velocity[3], constraint; // spherical: radius, azimuth, polar
    };
    static_assert(sizeof(OrbitComponent) == 0x4C);
    struct DirectLookComponent : IEntityComponent
    {
        static constexpr uint32_t type_hash = 0xCEB578F1;
        float yaw, pitch, yawDelta, pitchMin, pitchMax;
    };
    static_assert(sizeof(DirectLookComponent) == 0x14);
    struct ControlSchemeComponent : IEntityComponent
    {
        static constexpr uint32_t type_hash = 0x02C74480;
        uint8_t scheme;
    };

    struct EntityContext
    {
        void* registry;
        entt::basic_registry<EntityId>* entt;
        EntityId entity;
    };

    // The game's draw function up to where it hands the mesh over: the world matrix it takes from the UI's stacks.
    jmp_buf s_drawn;
    float s_drawnWith[16];
    void __fastcall SubmitMesh(void*, void*, void*, const float* world)
    {
        memcpy(s_drawnWith, world, sizeof s_drawnWith);
        reinterpret_cast<_JUMP_BUFFER*>(&s_drawn)->Frame = 0; // no unwinding: the image has no unwind tables here
        longjmp(s_drawn, 1);
    }
    uint8_t MeshValid() { return 1; }
    void* FrameBuilder() { return s_drawnWith; }
    void Multiply(const float* m, float* v)
    {
        float r[4];
        for (int i = 0; i < 4; ++i) r[i] = m[i] * v[0] + m[4 + i] * v[1] + m[8 + i] * v[2] + m[12 + i] * v[3];
        memcpy(v, r, sizeof r);
    }
    // Where a point drawn at UI position (px, py) lands on the screen (-1..1).
    bool DrawnAt(uint8_t* block, const float* view, const float* projection, float px, float py, float& x, float& y, float pz = 0.f)
    {
        alignas(16) static uint8_t mesh[0x400], context[0x200], description[0x200], none[4][0x100], material[0x100];
        *reinterpret_cast<void**>(context + 8) = block;
        memset(material, 1, sizeof material);
        static void* materialPtr = material;
        memset(s_drawnWith, 0, sizeof s_drawnWith);
        using RenderMeshFn = void(__fastcall*)(void*, void*, void*, void*, void*, void*, void*, void*, void*);
        if (!setjmp(s_drawn))
        {
            reinterpret_cast<RenderMeshFn>(kBase + kRenderMesh)(mesh, context, &materialPtr, description, none[0], none[1], none[2], none[3], none[3]);
            return false; // came back without drawing
        }
        float v[4] = {px, py, pz, 1.f};
        Multiply(s_drawnWith, v), Multiply(view, v), Multiply(projection, v);
        x = v[0] / v[3], y = v[1] / v[3];
        return true;
    }

    bool LoadImage(const char* path)
    {
        FILE* f = nullptr;
        if (fopen_s(&f, path, "rb") || !f) return false;
        _fseeki64(f, 0, SEEK_END);
        const size_t size = size_t(_ftelli64(f));
        _fseeki64(f, 0, SEEK_SET);
        void* at = VirtualAlloc(reinterpret_cast<void*>(kBase), size, MEM_RESERVE | MEM_COMMIT, PAGE_EXECUTE_READWRITE);
        const bool ok = at == reinterpret_cast<void*>(kBase) && fread(at, 1, size, f) == size;
        fclose(f);
        return ok;
    }

    // C runtime imports: slot in the import table; its name entry sits TEST_IMPORT_NAMES before it (same order).
    bool Import(uint32_t slot)
    {
        const uint64_t name = *reinterpret_cast<uint64_t*>(kBase + slot - TEST_IMPORT_NAMES);
        const char* text = reinterpret_cast<const char*>(kBase + name + 2);
        void* fn = reinterpret_cast<void*>(GetProcAddress(LoadLibraryA("ucrtbase.dll"), text));
        *reinterpret_cast<void**>(kBase + slot) = fn;
        printf("       import %s %s\n", text, fn ? "" : "MISSING");
        return fn != nullptr;
    }

    float Wrap(float a) { return a - 360.f * std::floor((a + 180.f) / 360.f); }

    void* FakeLevelCall() { return nullptr; }

    // For _applyTurnDelta: a client without a camera event listener, and its active camera.
    void* FakeClientCall(void*, void* out) { return memset(out, 0, 0x18); }
    entt::basic_registry<EntityId>* s_cameras = nullptr;
    EntityId s_camera{};
    struct OptionalCamera
    {
        EntityContext context;
        bool valid;
    };
    OptionalCamera* FakeActiveCamera(OptionalCamera* out, void*) { return *out = {{nullptr, s_cameras, s_camera}, true}, out; }
    void Replace(uint32_t rva, void* with) // jmp [rip]; address
    {
        auto* at = reinterpret_cast<uint8_t*>(kBase + rva);
        const uint8_t jump[6] = {0xFF, 0x25};
        memcpy(at, jump, 6), memcpy(at + 6, &with, 8);
    }

    LONG CALLBACK Crashed(EXCEPTION_POINTERS* e) // where a game function failed (game addresses as RVA)
    {
        const uintptr_t at = uintptr_t(e->ExceptionRecord->ExceptionAddress);
        printf("CRASH %08lx at %s%llx, address %llx\n", e->ExceptionRecord->ExceptionCode, at >= kBase && at < kBase + 0x20000000 ? "game rva " : "",
               at >= kBase && at < kBase + 0x20000000 ? at - kBase : at, e->ExceptionRecord->NumberParameters > 1 ? e->ExceptionRecord->ExceptionInformation[1] : 0);
        ExitProcess(2);
    }
}

int main(int argc, char** argv)
{
    setvbuf(stdout, nullptr, _IONBF, 0);
    AddVectoredExceptionHandler(1, Crashed);
    if (argc < 2 || !LoadImage(argv[1])) return printf("cannot map the image\n"), 1;
    for (uint32_t slot : kTestImports)
        if (!Import(slot)) return 1;
    *reinterpret_cast<uint8_t*>(kBase + kTellLevel) = 0xC3; // tells the level about the turn: needs a real level

    // ---- Freelook: camera set direction and _updatePlayer
    using SetDirectionFn = void(__fastcall*)(EntityContext*, void*, void*, const float*);
    using UpdatePlayerFn = void(__fastcall*)(void*, void*, void*);
    const auto setDirection = reinterpret_cast<SetDirectionFn>(kBase + kSetDirection);
    const auto updatePlayer = reinterpret_cast<UpdatePlayerFn>(kBase + kUpdatePlayer);

    entt::basic_registry<EntityId> cameras, actors;
    EntityId camera{};
    for (int i = 0; i < 9; ++i) // several cameras, ours in the middle
    {
        const EntityId e = cameras.create();
        cameras.emplace<Game::CameraComponent>(e);
        if (i == 4) camera = e;
    }
    cameras.emplace<OrbitComponent>(camera).radius = 4.f;
    cameras.emplace<DirectLookComponent>(camera);
    auto& component = cameras.get<Game::CameraComponent>(camera);

    // The client's own lookup (camera.cpp LookWithActor): entity of a camera from its component's address.
    bool found = false;
    EntityId entity{};
    for (auto [e, c] : std::as_const(cameras).storage<Game::CameraComponent>()->each())
        if (&c == &component) entity = e, found = true;
    Check(found && entity == camera, "camera entity found by its component");

    alignas(16) uint8_t actor[0x2000] = {};
    const EntityId player = actors.create();
    actors.emplace<ControlSchemeComponent>(player);
    auto& head = actors.emplace<Game::ActorHeadRotationComponent>(player);
    auto& body = actors.emplace<Game::ActorRotationComponent>(player);
    float* rotation = &body.pitch;
    void* levelVtable[0x100];
    for (void*& f : levelVtable) f = reinterpret_cast<void*>(&FakeLevelCall);
    void* level = levelVtable;
    *reinterpret_cast<EntityContext*>(actor + 8) = {nullptr, &actors, player};
    *reinterpret_cast<float**>(actor + Off::kRotation) = rotation;
    *reinterpret_cast<void**>(actor + kActorLevel) = &level;

    std::mt19937 random(1);
    std::uniform_real_distribution<float> yaws(-180.f, 180.f), pitches(-88.f, 88.f);
    float worst = 0.f, worstLook = 0.f, worstOrbit = 0.f, worstHead = 0.f;
    for (int i = 0; i < 20000; ++i)
    {
        const float yaw = yaws(random), pitch = pitches(random), y = yaw * kPi / 180.f, p = pitch * kPi / 180.f;
        const float d[3] = {-std::sin(y) * std::cos(p), -std::sin(p), std::cos(y) * std::cos(p)};
        EntityContext ctx{nullptr, &cameras, entity};
        int mode = i & 1;
        setDirection(&ctx, &component, &mode, d);
        // Third person: the camera sits at (radius, azimuth, polar) around the player, behind it (mode 0) or in front (1).
        const float* s = cameras.get<OrbitComponent>(camera).ideal;
        const float o[3] = {std::cos(s[1]) * std::sin(s[2]), std::cos(s[2]), std::sin(s[1]) * std::sin(s[2])}, side = mode ? 1.f : -1.f;
        for (int k = 0; k < 3; ++k) worstOrbit = std::max(worstOrbit, std::fabs(o[k] - side * d[k]));
        mode = 0; // the camera now looks along d: the player must end up with exactly this rotation
        rotation[0] = rotation[1] = 0.f;
        updatePlayer(&component, &mode, actor);
        worst = std::max({worst, std::fabs(rotation[0] - pitch), std::fabs(Wrap(rotation[1] - yaw))});
        worstHead = std::max(worstHead, std::fabs(Wrap(head.yaw - yaw)));
        // First person: the angles the camera keeps itself, turned back into a direction.
        const auto& look = cameras.get<DirectLookComponent>(camera);
        if (i < 2) printf("       yaw %.1f pitch %.1f -> mYaw %.4f mPitch %.4f, orbit %.3f %.3f %.3f\n", yaw, pitch, look.yaw, look.pitch, s[0], s[1], s[2]);
        worstLook = std::max(worstLook, std::fabs(std::fabs(look.pitch) - std::fabs(p)));
    }
    printf("       worst error: player %.4f deg, head %.4f deg, orbit %.5f, look pitch %.5f rad\n", worst, worstHead, worstOrbit, worstLook);
    Check(worst < 0.05f && worstHead < 0.05f, "Freelook release: view back at the player's rotation (20000 directions)");
    Check(worstOrbit < 0.001f, "Freelook release in third person: orbit behind / in front of the player");
    Check(worstLook < 0.001f, "Freelook release in first person: the camera's own pitch");

    // ---- Freelook while held: LocalPlayer::_applyTurnDelta with the client's RotationHold
    using TurnFn = void(__fastcall*)(void*, const float*);
    const auto turn = reinterpret_cast<TurnFn>(kBase + kApplyTurnDelta);
    void* clientVtable[0x200];
    for (void*& f : clientVtable) f = reinterpret_cast<void*>(&FakeClientCall);
    void* client = clientVtable;
    *reinterpret_cast<void**>(actor + kPlayerClient) = &client;
    actors.emplace<Game::MoveInputComponent>(player);
    s_cameras = &cameras, s_camera = camera;
    Replace(kActiveCamera, reinterpret_cast<void*>(&FakeActiveCamera));
    Replace(kMeshValid, reinterpret_cast<void*>(&MeshValid));
    Replace(kFrameBuilder, reinterpret_cast<void*>(&FrameBuilder));
    Replace(kSubmitMesh, reinterpret_cast<void*>(&SubmitMesh));
    const float delta[2] = {3.f, 25.f};
    body = {{}, 10.f, 20.f, 10.f, 20.f}, head = {{}, 20.f, 20.f};
    turn(actor, delta);
    printf("       a 25 deg mouse turn without the hold: head 20 -> %.2f, body yaw %.2f\n", head.yaw, body.yaw);
    Check(std::fabs(head.yaw - 45.f) < 0.01f, "the game's turn function moves the head by itself (the bug)");
    body = {{}, 10.f, 20.f, 10.f, 20.f}, head = {{}, 20.f, 20.f};
    for (int i = 0; i < 1000; ++i)
    {
        const Game::RotationHold hold(reinterpret_cast<uintptr_t>(actor));
        turn(actor, delta);
    }
    Check(head.yaw == 20.f && head.previousYaw == 20.f && body.yaw == 20.f && body.pitch == 10.f && body.previousYaw == 20.f && body.previousPitch == 10.f,
          "Freelook held: head and body stay exactly still (1000 turns)");

    // ---- Time Changer: Dimension::getTimeOfDay(dimension, time, partial)
    using TimeFn = float(__fastcall*)(void*, int, float);
    auto* sines = reinterpret_cast<float*>(kBase + kSineTable); // the game fills its sine table at startup
    for (int i = 0; i < 65536; ++i) sines[i] = std::sin(i * 2.f * kPi / 65536.f);
    const auto timeOfDay = reinterpret_cast<TimeFn>(kBase + kTimeOfDay);
    const float noon = timeOfDay(actor, 6000, 0.f), midnight = timeOfDay(actor, 18000, 0.f);
    printf("       time of day: noon %.3f, midnight %.3f\n", noon, midnight);
    Check((noon < 0.01f || noon > 0.99f) && std::fabs(midnight - 0.5f) < 0.01f, "time of day: 6000 = noon, 18000 = midnight");

    // ---- Game Chat: MinecraftUIRenderContext::drawText as the hook calls it, and what the image calls leave in the queue
    {
        void** vt = reinterpret_cast<void**>(kBase + kUiVtable);
        Check(vt[UiDraw::kDrawText] == reinterpret_cast<void*>(kBase + kDrawTextFn) && vt[UiDraw::kDrawImage] == reinterpret_cast<void*>(kBase + kDrawImageFn) &&
                  vt[UiDraw::kDrawNineslice] == reinterpret_cast<void*>(kBase + kDrawNinesliceFn), "UI draw calls sit in their vtable slots");
        alignas(16) uint8_t ctx[0x200] = {}, queue[kTextSize * 2] = {};
        uint8_t* range[3] = {queue, queue, queue + sizeof queue};
        memcpy(ctx + 0x80, range, sizeof range);
        const float rect[4] = {10, 200, 30, 42}, color[4] = {0.1f, 0.2f, 0.3f, 1.f};
        struct { char text[16]; uint64_t size, capacity; } text = {"hello", 5, 15};
        struct { const char* text; uint64_t size; } view = {text.text, 5};
        const UiDraw::TextMeasure measure = {1.5f, 2.f, {1, 0}};
        const int caret = -1;
        int font = 0;
        reinterpret_cast<UiDraw::DrawTextFn>(vt[UiDraw::kDrawText])(ctx, &font, rect, kTextView ? static_cast<void*>(&view) : &text, color, 0.75f, 1, &measure, &caret);
        const float* q = reinterpret_cast<float*>(queue);
        Check(*reinterpret_cast<uint8_t**>(ctx + 0x88) == queue + kTextSize && *reinterpret_cast<int**>(queue) == &font && !memcmp(queue + 8, rect, 16) && (kTextView ? !memcmp(queue + 0x18, &view, sizeof view) : !strcmp(reinterpret_cast<char*>(queue + 0x18), "hello")) &&
                  !memcmp(queue + kTextColor, color, 12) && q[kTextAlpha / 4] == 0.75f && q[kTextMeasure / 4] == 1.5f && q[kTextMeasure / 4 + 1] == 2.f && queue[kTextShadow] == 1 && *reinterpret_cast<int*>(queue + kTextCaret) == -1 && *reinterpret_cast<int*>(queue + kTextAlign) == 1,
              "drawText queues rectangle, text, color, alpha, font size and line padding as given");
        // Stretched HUD: the projection stack, and what the game's own setup writes there at 480 x 252 units.
        {
            alignas(16) uint8_t screen[0x100] = {}, block[0x100] = {}, gui[0x100] = {};
            float matrices[2][16] = {};
            float* maps[2][1] = {{matrices[0]}, {matrices[1]}};
            uint8_t alive = 1;
            for (int i = 0; i < 2; ++i) // world and projection
            {
                uint8_t* s = block + 0x40 + i * 0x40;
                *reinterpret_cast<void**>(s + 8) = maps[i];
                *reinterpret_cast<uint64_t*>(s + 0x10) = 1, *reinterpret_cast<uint64_t*>(s + 0x20) = 1;
            }
            *reinterpret_cast<void**>(block + 8) = maps[0], *reinterpret_cast<uint64_t*>(block + 0x10) = 1, *reinterpret_cast<uint64_t*>(block + 0x20) = 1;
            reinterpret_cast<float*>(gui + 0x50)[0] = 480.f, reinterpret_cast<float*>(gui + 0x50)[1] = 252.f;
            *reinterpret_cast<void**>(screen + 0x18) = block, *reinterpret_cast<void**>(screen + kScreenAlive) = &alive, *reinterpret_cast<void**>(screen + kScreenGui) = gui;
            if (kIdentityMatrix)
                for (int i = 0; i < 16; ++i) reinterpret_cast<float*>(kBase + kIdentityMatrix)[i] = i % 5 ? 0.f : 1.f;
            reinterpret_cast<void(__fastcall*)(void*, void*)>(kBase + kSetupUiDrawing)(screen, nullptr);
            *reinterpret_cast<void**>(ctx + 0x10) = screen;
            uint8_t* changed = nullptr;
            const auto read = [](uintptr_t at, uintptr_t& v) { return Game::Read(reinterpret_cast<const void*>(at), &v, sizeof v); };
            const float* m = UiDraw::StackTop(reinterpret_cast<uintptr_t>(ctx), UiDraw::kProjectionStack, changed, read);
            Check(m == matrices[1] && changed == block + 0xB8 && *changed == 1 && std::fabs(m[0] * 240.f - 1.f) < 1e-5f && m[12] == -1.f && std::fabs(m[5] * 126.f + 1.f) < 1e-5f && !m[4] && !m[8],
                  "UI projection: top of its stack, x scale 2 / width, x offset -1");
            // Stretch HUD: laid out for 336 of 480 units. Where the game's own draw function puts the layout's corners.
            {
                float world[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1}, *worldMap[1] = {world};
                *reinterpret_cast<void**>(block + UiDraw::kWorldStack + 8) = worldMap;
                block[UiDraw::kWorldStack + 0x38] = 0;
                float* top = UiDraw::StackTop(reinterpret_cast<uintptr_t>(ctx), UiDraw::kWorldStack, changed, read);
                float x[4], y[4];
                const bool plain = DrawnAt(block, matrices[0], matrices[1], 480.f, 252.f, x[0], y[0]) && DrawnAt(block, matrices[0], matrices[1], 336.f, 252.f, x[1], y[1]);
                if (top) UiDraw::Widen(top, 480.f / 336.f);
                const bool wide = DrawnAt(block, matrices[0], matrices[1], 336.f, 252.f, x[2], y[2]) && DrawnAt(block, matrices[0], matrices[1], 0.f, 0.f, x[3], y[3]);
                printf("       HUD corner drawn at x %.3f; laid out narrower %.3f, stretched %.3f, left edge %.3f\n", x[0], x[1], x[2], x[3]);
                Check(top == world && changed == block + 0x78 && plain && wide && std::fabs(x[0] - 1.f) < 1e-4f && std::fabs(x[1] - 0.4f) < 1e-4f && std::fabs(x[2] - 1.f) < 1e-4f &&
                          std::fabs(x[3] + 1.f) < 1e-4f && y[2] == y[0] && std::fabs(y[0] + 1.f) < 1e-4f && std::fabs(y[3] - 1.f) < 1e-4f,
                      "Stretch HUD: the game draws the narrower layout from edge to edge");
            }
            // No Auto Offhand: the list without the left hand, everything else in order; a list without it stays the game's own.
            {
                struct Group { std::string name; bool flag; };
                const std::vector<Group> hotbar = {{"armor_items", true}, {"offhand_items", true}, {"a_group_with_a_longer_name", false}, {"inventory_items", true}}, chest = {{"container_items", false}};
                const auto* list = reinterpret_cast<const AutoPlace::List*>(&hotbar);
                const AutoPlace::WithoutLeftHand rest(list), same(reinterpret_cast<const AutoPlace::List*>(&chest));
                const auto* left = reinterpret_cast<const std::vector<Group>*>(rest.Get());
                Check(sizeof(Group) == sizeof(AutoPlace::Item) && rest.Changed() && left->size() == 3 && (*left)[0].name == "armor_items" && (*left)[0].flag &&
                          (*left)[1].name == hotbar[2].name && !(*left)[1].flag && (*left)[2].name == "inventory_items" && hotbar.size() == 4 && !same.Changed() &&
                          same.Get() == reinterpret_cast<const AutoPlace::List*>(&chest),
                      "No Auto Offhand: only the left hand is taken off the list");
            }
            // Stretch hand: the hand's world matrix as the game sets it up (its own inverse of the view, the hand on top of that),
            // seen from several directions: its own draw function must draw everything k times as wide while the grip stays in place, for either hand.
            {
                bool ok = true, seen = true;
                float worst = 0.f;
                const float projection[16] = {0.8f, 0, 0, 0, 0, 1.4f, 0, 0, 0, 0, -1.f, -1.f, 0, 0, -0.05f, 0}, k = 1.333f;
                for (int i = 0; i < 12; ++i)
                {
                    const float a = 0.55f * i, b = 0.4f * std::sin(1.7f * i), ca = std::cos(a), sa = std::sin(a), cb = std::cos(b), sb = std::sin(b);
                    float view[16] = {ca, sa * sb, sa * cb, 0, 0, cb, -sb, 0, -sa, ca * sb, ca * cb, 0, 0.3f, -0.2f, 0.1f, 1}, inverse[16] = {}, world[16];
                    reinterpret_cast<void*(__fastcall*)(float*, const float*)>(kBase + kInverseMatrix)(inverse, view);
                    const float hand[16] = {0.7f, 0.1f, 0, 0, -0.1f, 0.7f, 0.2f, 0, 0, -0.2f, 0.7f, 0, 0.56f, -0.52f, -0.72f, 1};
                    for (int c = 0; c < 4; ++c)
                    {
                        float v[4] = {hand[c * 4], hand[c * 4 + 1], hand[c * 4 + 2], hand[c * 4 + 3]};
                        Multiply(inverse, v), memcpy(world + c * 4, v, 16);
                    }
                    float* worldMap[1] = {world};
                    *reinterpret_cast<void**>(block + UiDraw::kWorldStack + 8) = worldMap;
                    using namespace HandStretch;
                    float x[2][4], y[2][4]; // plain / stretched; both grips, a point next to each
                    auto draw = [&](int n, int side) {
                        const float* g = side ? kOffGrip : kGrip;
                        ok &= DrawnAt(block, view, projection, g[0], g[1], x[n][side * 2], y[n][side * 2], g[2]);
                        ok &= DrawnAt(block, view, projection, g[0] + 0.2f, g[1] + 0.1f, x[n][side * 2 + 1], y[n][side * 2 + 1], g[2] - 0.1f);
                    };
                    draw(0, 0), draw(0, 1);
                    const float main = Slope(world, view, kGrip), off = Slope(world, view, kOffGrip);
                    float left[16], by[16], moved[16];
                    memcpy(left, world, sizeof left);
                    Widen(world, view, k, main), draw(1, 0);
                    Widen(left, view, k, off);
                    ok &= Between(world, left, by); // what hand.cpp puts in front of the left hand's own matrix
                    for (int c = 0; c < 4; ++c) memcpy(moved + c * 4, world + c * 4, 16), Multiply(by, moved + c * 4);
                    memcpy(world, moved, sizeof moved), draw(1, 1);
                    for (int j = 0; j < 4; j += 2)
                    {
                        const float wide = x[0][j + 1] - x[0][j];
                        seen &= std::fabs(wide) > 0.01f && std::fabs(x[0][j]) > 0.1f;
                        for (float e : {x[1][j] - x[0][j], x[1][j + 1] - x[1][j] - wide * k, y[1][j] - y[0][j], y[1][j + 1] - y[0][j + 1]}) worst = std::fmax(worst, std::fabs(e));
                    }
                }
                printf("       hand stretched in 12 directions, off by at most %.6f of the screen\n", worst);
                Check(ok && seen && worst < 1e-4f, "Stretch hand: both hands wider and in place, whichever way the player looks");
            }
            // Clipping follows GuiData's width; the scissor rectangle is x0 x1 y0 y1.
            *reinterpret_cast<void**>(ctx + 0x10) = screen;
            Check(vt[UiDraw::kScissor] == reinterpret_cast<void*>(kBase + kScissorFn), "enableScissorTest sits in its vtable slot");
            *reinterpret_cast<void**>(ctx + 0x10) = nullptr;
        }
        // drawNineslice: corners without edges and middle; every piece lands in the image queue.
        {
            alignas(16) uint8_t info[0x200] = {};
            UiDraw::Image images[16] = {};
            void* images3[3] = {images, images, images + 16};
            memcpy(ctx + UiDraw::kImageQueue, images3, sizeof images3);
            const float corner[8] = {3, 4, 5, 6, 0.25f, 0.5f, 0.125f, 0.0625f}; // position, size, uv, uv size
            memcpy(info, corner, sizeof corner);
            reinterpret_cast<float*>(info + 0x80)[0] = 2.f, reinterpret_cast<float*>(info + 0x80)[1] = 4.f; // uv scale
            const int texture = 0;
            reinterpret_cast<void(__fastcall*)(void*, const void*, const void*)>(vt[UiDraw::kDrawNineslice])(ctx, &texture, info);
            const auto count = *reinterpret_cast<UiDraw::Image**>(ctx + UiDraw::kImageQueue + 8) - images;
            const UiDraw::Image& i = images[0];
            Check(count == 4 && i.texture == &texture && !memcmp(i.pos, corner, 16) && i.uv[0] == 0.5f && i.uv[1] == 2.f && i.uvSize[0] == 0.25f && i.uvSize[1] == 0.25f,
                  "drawNineslice adds its pieces (position, size, uv, uv size) to the image queue");
        }
    }

    printf(s_failed ? "%d FAILED\n" : "ALL OK\n", s_failed);
    return s_failed != 0;
}
