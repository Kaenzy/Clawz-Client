// World-space drawing (see world.h).
#include "world.h"
#include "game.h"
#include "menu.h"
#include "modules.h"
#include "common.h"
#include "sigs.h"
#include "ecs.h"
#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstring>
#include <mutex>
#include <string>
#include <unordered_map>
#include <windows.h>

namespace
{
    using namespace Off;
    constexpr uintptr_t kTessOffset = 0x1CC;                                     // Tessellator: vertex translation (3 floats)
    enum Primitive { kQuad = 1, kLineList = 4 };

    // Tessellator / mesh functions (signatures in Install).
    using BeginFn = void(__fastcall*)(void* tess, int, int primitive, int count, bool);
    #if CLAWZ_COLOR_FLOATS
    using ColorFn = void(__fastcall*)(void* tess, float r, float g, float b, float a);
#else
    using ColorFn = void(__fastcall*)(void* tess, const float* rgba);
#endif
    using VertexFn = void(__fastcall*)(void* tess, float x, float y, float z);
    using RenderMeshFn = void(__fastcall*)(void* screen, void* tess, void* material, char* zero58);
    BeginFn s_begin;
    ColorFn s_color;
    VertexFn s_vertex;
    RenderMeshFn s_renderMesh;
    void SetColor(void* tess, const float* c)
    {
#if CLAWZ_COLOR_FLOATS
        s_color(tess, c[0], c[1], c[2], c[3]);
#else
        s_color(tess, c);
#endif
    }

    // Materials = mce::MaterialPtr members of the LevelRendererPlayer (the ones the block selection uses).
    // RenderMaterialGroup lookups by name return different objects that draw nothing in the world pass.
    std::atomic<bool> s_scanMaterials = false;

    // Materials by name: mce::RenderMaterialGroup::common (object) vtable[1](group, MaterialPtr* out,
    // const HashedString&). HashedString = 64-bit FNV-1 (multiply, then xor) + std::string (newer: a variant, kind 0 = string) + cache ptr.
    uint8_t* s_materialGroup;
    struct MaterialPtr { void* ptr = nullptr; void* ctrl = nullptr; }; // shared_ptr<RenderMaterialInfo>, kept forever
    struct HashedString
    {
        uint64_t hash = 0xCBF29CE484222325ull;
        std::string text;
#if CLAWZ_STRING_VARIANT
        uint64_t kind = 0;
#endif
        void* lastCompare = nullptr;
        explicit HashedString(const char* s) : text(s)
        {
            for (const char* p = s; *p; ++p) hash = (hash * 0x100000001B3ull) ^ uint8_t(*p);
        }
    };
    static_assert(sizeof(HashedString) == (CLAWZ_STRING_VARIANT ? 0x38 : 0x30));

    using CreateFn = void(__fastcall*)(void* group, MaterialPtr* out, const HashedString* name);
    void CallCreate(uintptr_t fn, MaterialPtr& out, const HashedString& hs)
    {
        __try
        {
            reinterpret_cast<CreateFn>(fn)(s_materialGroup, &out, &hs);
        }
        __except (EXCEPTION_EXECUTE_HANDLER)
        {
            out = {};
        }
    }

    // Looked up once per name; the MaterialPtrs are never released (the game keeps them alive anyway).
    MaterialPtr* NamedMaterial(const std::string& name)
    {
        static std::mutex mutex;
        static std::unordered_map<std::string, MaterialPtr*> cache;
        std::lock_guard lock(mutex);
        if (auto it = cache.find(name); it != cache.end()) return it->second;
        uintptr_t vt = 0, fn = 0;
        if (!s_materialGroup || !Game::Read(reinterpret_cast<uintptr_t>(s_materialGroup), vt) || !Game::Read(vt + 8, fn) || !fn) return nullptr;
        auto* m = new MaterialPtr{};
        const HashedString hs(name.c_str());
        CallCreate(fn, *m, hs);
        Log("world: material %s -> %p", name.c_str(), m->ptr);
        if (!m->ptr) delete m, m = nullptr;
        return cache[name] = m;
    }
    std::mutex s_fillNameMutex;
    std::string s_fillName; // research: clawz.page fillname:<material>

    // Logs the mce::MaterialPtr members (shared_ptr whose object starts with its own weak self pointer;
    // name = HashedString string at +0x18) of an object.
    void ScanMaterials(const char* what, uintptr_t obj, uintptr_t size)
    {
        for (uintptr_t off = 0; obj && off < size; off += 8)
        {
            uintptr_t m[2] = {}, info[2] = {};
            if (!Game::Read(obj + off, m) || !m[0] || m[1] != m[0] - 0x10 || !Game::Read(m[0], info) || info[0] != m[0]) continue;
            char name[64] = {};
            uintptr_t len = 0, cap = 0, str = m[0] + 0x18;
            Game::Read(str + 0x10, len), Game::Read(str + 0x18, cap);
            if (cap >= 16) Game::Read(str, str);
            if (len < sizeof name) for (size_t i = 0; i < len; ++i) Game::Read(str + i, name[i]);
            Log("matscan: %s +0x%llx '%s'", what, static_cast<unsigned long long>(off), name);
        }
    }

    // Geometry queued by OnWorld() this frame, relative to the origin.
    struct Vtx { float x, y, z; ImU32 color; };
    std::vector<Vtx> s_lines, s_quads, s_xrayQuads;
    World::Vec3 s_drawOrigin{};

    // Camera snapshot for Project() (render thread writes, Present thread reads).
    std::mutex s_camMutex;
    float s_view[16], s_proj[16];
    World::Vec3 s_origin{};
    std::atomic<unsigned> s_cameraFrame = 0;
    std::atomic<bool> s_haveCamera = false;
    std::atomic<ULONGLONG> s_lastFrame = 0;
    std::atomic<float> s_alpha = 1.f;

    // Actor list (client tick thread writes).
    std::mutex s_actorMutex;
    std::vector<uintptr_t> s_actors;
    std::atomic<uintptr_t> s_level = 0;
    // std::vector<Actor*> returned by the game: its buffer comes from the game's allocator, so it's freed
    // with the game's sized operator delete (MSVC: blocks >= 4 KB are over-aligned, real pointer at -8).
    struct GameVector { uintptr_t* first = nullptr; uintptr_t* last = nullptr; uintptr_t* end = nullptr; } s_gameList;
    using DeleteFn = void(__fastcall*)(void* ptr, size_t size);
    DeleteFn s_gameDelete;

    void FreeGameVector(GameVector& v)
    {
        if (v.first && s_gameDelete)
        {
            size_t size = size_t(reinterpret_cast<uint8_t*>(v.end) - reinterpret_cast<uint8_t*>(v.first));
            void* ptr = v.first;
            if (size >= 0x1000) ptr = reinterpret_cast<void**>(v.first)[-1], size += 0x27;
            s_gameDelete(ptr, size);
        }
        v = {};
    }

    void Rgba(ImU32 c, float out[4])
    {
        out[0] = (c & 0xFF) / 255.f;
        out[1] = ((c >> 8) & 0xFF) / 255.f;
        out[2] = ((c >> 16) & 0xFF) / 255.f;
        out[3] = ((c >> 24) & 0xFF) / 255.f;
    }

    void Flush(void* screen, std::vector<Vtx>& verts, int primitive, void* material)
    {
        if (verts.empty()) return;
        uintptr_t tess = 0, shaderColor = 0;
        if (!Game::Read(reinterpret_cast<uintptr_t>(screen) + kScreenTessellator, tess) || !tess) return verts.clear();
        Game::Read(reinterpret_cast<uintptr_t>(screen) + kScreenShaderColor, shaderColor);
        __try
        {
            if (shaderColor)
            {
                const float white[4] = {1.f, 1.f, 1.f, 1.f};
                memcpy(reinterpret_cast<void*>(shaderColor), white, sizeof white);
                *reinterpret_cast<uint8_t*>(shaderColor + 0x10) = 1; // dirty: re-upload (else the last color stays)
            }
            // Translation the tessellator adds to every vertex (vanilla world-line drawers set it to minus the
            // camera position and pass absolute coordinates; begin() keeps it). Ours are relative already.
            float* offset = reinterpret_cast<float*>(tess + kTessOffset);
            float savedOffset[3];
            memcpy(savedOffset, offset, sizeof savedOffset);
            offset[0] = offset[1] = offset[2] = 0.f;
            s_begin(reinterpret_cast<void*>(tess), 0, primitive, int(verts.size()), false);
            ImU32 last = 0;
            bool first = true;
            for (const Vtx& v : verts)
            {
                if (first || v.color != last)
                {
                    float c[4];
                    Rgba(v.color, c);
                    SetColor(reinterpret_cast<void*>(tess), c);
                    last = v.color, first = false;
                }
                s_vertex(reinterpret_cast<void*>(tess), v.x, v.y, v.z);
            }
            char zero[0x58] = {};
            s_renderMesh(screen, reinterpret_cast<void*>(tess), material, zero);
            memcpy(offset, savedOffset, sizeof savedOffset);
        }
        __except (EXCEPTION_EXECUTE_HANDLER)
        {
            static bool logged = false;
            if (!logged) logged = true, Log("world: drawing failed");
        }
        verts.clear();
    }

    Vtx Rel(const World::Vec3& p, ImU32 c) { return {p.x - s_drawOrigin.x, p.y - s_drawOrigin.y, p.z - s_drawOrigin.z, c}; }

    float Lerp(float a, float b, float t) { return a + (b - a) * t; }

    // ---- block selection: LevelRendererPlayer::renderOutlineSelection (lrp, render context, Block*,
    // BlockSource*, const BlockPos*) draws the game's outline and runs exactly when it shows one. The box
    // is taken like vanilla does: BlockLegacy (Block +0x68) vtable[8] (legacy, block, region, pos, AABB& out)
    // -> AABB* (world space, min xyz, max xyz). Face: Level vtable 0x14F getHitResult -> HitResult (type
    // +0x18, 0 = block; face +0x1C).
    using OutlineFn = void(__fastcall*)(void* lrp, void* context, void* block, void* region, const int* pos);
    using ShapeFn = float*(__fastcall*)(void* legacy, void* block, void* region, const int* pos, float* out);
    using HitResultFn = uint8_t*(__fastcall*)(void* level);
    OutlineFn oOutline;
    constexpr uintptr_t kBlockLegacy = 0x68;
    constexpr int kShapeSlot = kBlockOutline, kGetHitResultSlot = kGetHitResult;
    std::mutex s_selMutex;
    World::Vec3 s_selMin{}, s_selMax{};
    int s_selFace = -1;
    double s_selSeen = -10.0;

    bool BlockShape(void* block, void* region, const int* pos, float* box)
    {
        __try
        {
            void* legacy = *reinterpret_cast<void**>(static_cast<uint8_t*>(block) + kBlockLegacy);
            if (!legacy) return false;
            const float* r = reinterpret_cast<ShapeFn>((*reinterpret_cast<void***>(legacy))[kShapeSlot])(legacy, block, region, pos, box);
            if (r && r != box) memcpy(box, r, 6 * sizeof(float));
            return true;
        }
        __except (EXCEPTION_EXECUTE_HANDLER)
        {
            return false;
        }
    }

    int HitFace(uintptr_t level)
    {
        if (!level) return -1;
        __try
        {
            const uint8_t* hit = reinterpret_cast<HitResultFn>((*reinterpret_cast<void***>(level))[kGetHitResultSlot])(reinterpret_cast<void*>(level));
            if (!hit || *reinterpret_cast<const int*>(hit + 0x18) != 0) return -1;
            const uint8_t face = hit[0x1C]; // mFacing is one byte
            return face < 6 ? face : -1;
        }
        __except (EXCEPTION_EXECUTE_HANDLER)
        {
            return -1;
        }
    }

    void __fastcall hkOutline(void* lrp, void* context, void* block, void* region, const int* pos)
    {
        if (block && region && pos)
        {
            float box[8] = {};
            World::Vec3 lo, hi;
            if (BlockShape(block, region, pos, box) && box[3] > box[0] && box[4] > box[1] && box[5] > box[2] && box[3] - box[0] <= 2.f &&
                box[4] - box[1] <= 2.f && box[5] - box[2] <= 2.f)
                lo = {box[0], box[1], box[2]}, hi = {box[3], box[4], box[5]};
            else // no usable shape: the block cell
                lo = {float(pos[0]), float(pos[1]), float(pos[2])}, hi = {pos[0] + 1.f, pos[1] + 1.f, pos[2] + 1.f};
            const int face = HitFace(World::Level());
            std::lock_guard lock(s_selMutex);
            s_selMin = lo, s_selMax = hi;
            if (face >= 0) s_selFace = face;
            s_selSeen = ModuleUtil::Seconds();
        }
        if (World::hideVanillaSelection) return;
        oOutline(lrp, context, block, region, pos);
    }
}

namespace World
{
    void Install()
    {
        s_begin = reinterpret_cast<BeginFn>(Sigs::Resolve(Sigs::TessellatorBegin));
        s_color = reinterpret_cast<ColorFn>(Sigs::Resolve(Sigs::TessellatorColor));
        s_vertex = reinterpret_cast<VertexFn>(Sigs::Resolve(Sigs::TessellatorVertex));
        s_renderMesh = reinterpret_cast<RenderMeshFn>(Sigs::Resolve(Sigs::RenderMeshImmediately));
        // The game's operator delete(void*, size_t), from a std::vector reallocation.
        ModuleUtil::Hook(Sigs::Resolve(Sigs::RenderOutlineSelection), &hkOutline, reinterpret_cast<void**>(&oOutline),
                         "LevelRendererPlayer::renderOutlineSelection");
        s_materialGroup = Sigs::Resolve(Sigs::MaterialGroup);
        s_gameDelete = reinterpret_cast<DeleteFn>(Sigs::Resolve(Sigs::GameDelete));
    }

    bool Installed() { return s_begin && s_color && s_vertex && s_renderMesh; }

    void RenderLevel(void* levelRenderer, void* screen, float zoomX, float zoomY)
    {
        uintptr_t lrp = 0;
        Vec3 origin{};
        if (!levelRenderer || !Game::Read(reinterpret_cast<uintptr_t>(levelRenderer) + kLevelRendererPlayer, lrp) || !lrp ||
            !Game::Read(lrp + kRenderOrigin, origin))
            return;

        // Camera snapshot for Project().
        uintptr_t ci = Game::ClientInstance(), game = 0, renderer = 0, mc = 0, timer = 0;
        float view[16], proj[16], alpha = 1.f;
        if (ci && Game::Read(ci + kMinecraftGame, game) && game && Game::Read(game + kGameRenderer, renderer) && renderer &&
            Game::Read(renderer + kViewMatrix, view) && Game::Read(renderer + kProjMatrix, proj))
        {
            for (int i = 0; i < 4; ++i) proj[i * 4] *= zoomX, proj[i * 4 + 1] *= zoomY; // clip x and y
            std::lock_guard lock(s_camMutex);
            memcpy(s_view, view, sizeof view);
            memcpy(s_proj, proj, sizeof proj);
            s_origin = origin;
            s_cameraFrame++;
            s_haveCamera = true;
        }
        if (ci && Game::Read(ci + kMinecraft, mc) && mc && Game::Read(mc + kTimer, timer) && timer && Game::Read(timer + kTimerAlpha, alpha) &&
            alpha >= 0.f && alpha <= 1.f)
            s_alpha = alpha;
        s_lastFrame = GetTickCount64();

        if (!Installed()) return;
        s_drawOrigin = origin;
        Modules::DrawWorld();
        if (s_lines.empty() && s_quads.empty() && s_xrayQuads.empty()) return;
        if (s_scanMaterials.exchange(false))
            ScanMaterials("LevelRendererPlayer", lrp, 0x3000), ScanMaterials("LevelRenderer", reinterpret_cast<uintptr_t>(levelRenderer), 0x1000);
        std::string fillName;
        {
            std::lock_guard lock(s_fillNameMutex);
            fillName = s_fillName;
        }
        // Fills: blended + depth-tested ("selection_overlay*" ignore vertex colors, "selection_box" doesn't blend);
        // x-ray fills: blended, no depth test.
        MaterialPtr* fill = NamedMaterial(fillName.empty() ? "particles_blend" : fillName);
        MaterialPtr* xray = NamedMaterial("ui_fill_color");
        if (fill) Flush(screen, s_quads, kQuad, fill);
        if (xray) Flush(screen, s_xrayQuads, kQuad, xray);
        s_quads.clear(), s_xrayQuads.clear();
        Flush(screen, s_lines, kLineList, reinterpret_cast<void*>(lrp + kOutlineMaterial));
    }

    using ListFn = void(__fastcall*)(void* level, GameVector* out);
    bool CallList(uintptr_t fn, void* level)
    {
        __try
        {
            reinterpret_cast<ListFn>(fn)(level, &s_gameList);
            return true;
        }
        __except (EXCEPTION_EXECUTE_HANDLER)
        {
            return false;
        }
    }

    void LevelTicked(void* level)
    {
        s_level = reinterpret_cast<uintptr_t>(level);
        uintptr_t vt = 0, fn = 0;
        if (!level || !Game::Read(reinterpret_cast<uintptr_t>(level), vt) || !Game::Read(vt + 8 * kGetRuntimeActorList, fn) || !fn) return;
        static bool logged = false;
        if (!logged) logged = true, Log("world: getRuntimeActorList rva %llx", fn - Game::Base());
        if (!s_gameDelete) return;
        s_gameList = {}; // the game fills a new vector (it doesn't reuse one)
        if (!CallList(fn, level)) return;
        {
            std::lock_guard lock(s_actorMutex);
            s_actors.assign(s_gameList.first, s_gameList.last);
        }
        FreeGameVector(s_gameList);
    }

    void ResearchFillName(const char* name)
    {
        std::lock_guard lock(s_fillNameMutex);
        s_fillName = name;
    }

    void ResearchMaterials() { s_scanMaterials = true; }

    bool Selection(Vec3& min, Vec3& max, int& face)
    {
        std::lock_guard lock(s_selMutex);
        if (ModuleUtil::Seconds() - s_selSeen > 0.15) return false;
        min = s_selMin, max = s_selMax, face = s_selFace;
        return true;
    }

    unsigned CameraFrame() { return s_cameraFrame; }

    void SpawnParticle(uintptr_t level, int type, const Vec3& at)
    {
        uintptr_t holder = 0, particles = 0, vtable = 0, instance = 0;
        if (!level || !Game::Read(level + Off::kLevelParticles, holder) || !holder || !Game::Read(holder + 8, particles) || !particles ||
            !Game::Read(particles, vtable) || !Game::Read(vtable + Off::kParticleInstance, instance) || !instance)
            return;
        const Vec3 speed{};
        reinterpret_cast<void*(__fastcall*)(uintptr_t, int, const Vec3*, const Vec3*, int, const void*)>(instance)(particles, type, &at, &speed, 0, nullptr);
    }

    bool Camera(float view[16], float proj[16], Vec3& position, unsigned& frame)
    {
#ifdef CLAWZ_HOST
        static const auto host = reinterpret_cast<void (*)(float*, float*, float*, unsigned*)>(GetProcAddress(GetModuleHandleW(nullptr), "HostCamera"));
        host(view, proj, &position.x, &frame);
        memcpy(s_proj, proj, sizeof s_proj), s_haveCamera = true;
        return true;
#endif
        if (!Ready()) return false;
        std::lock_guard lock(s_camMutex);
        memcpy(view, s_view, sizeof s_view);
        memcpy(proj, s_proj, sizeof s_proj);
        position = s_origin, frame = s_cameraFrame;
        return true;
    }
    bool DepthProjection(float& a, float& b)
    {
        if (!s_haveCamera) return false;
        std::lock_guard lock(s_camMutex);
        a = (1.f - s_proj[10]) * 0.5f, b = s_proj[14] * 0.5f; // the matrix is made for z -1..1 (OpenGL), the image has 0..1: depth = a + b / distance
        return b != 0.f;
    }

    bool Ready() { return s_haveCamera && GetTickCount64() - s_lastFrame < 500; }
    Vec3 Origin()
    {
        std::lock_guard lock(s_camMutex);
        return s_origin;
    }
    float PartialTick() { return s_alpha; }

    void Line(const Vec3& a, const Vec3& b, ImU32 color)
    {
        s_lines.push_back(Rel(a, color));
        s_lines.push_back(Rel(b, color));
    }

    void BoxOutline(const Vec3& lo, const Vec3& hi, ImU32 c)
    {
        const Vec3 p[8] = {{lo.x, lo.y, lo.z}, {hi.x, lo.y, lo.z}, {hi.x, lo.y, hi.z}, {lo.x, lo.y, hi.z},
                           {lo.x, hi.y, lo.z}, {hi.x, hi.y, lo.z}, {hi.x, hi.y, hi.z}, {lo.x, hi.y, hi.z}};
        for (int i = 0; i < 4; ++i)
        {
            Line(p[i], p[(i + 1) % 4], c);         // bottom
            Line(p[4 + i], p[4 + (i + 1) % 4], c); // top
            Line(p[i], p[4 + i], c);               // sides
        }
    }

    void Quad(const Vec3& a, const Vec3& b, const Vec3& c, const Vec3& d, ImU32 ca, ImU32 cb, ImU32 cc, ImU32 cd, bool xray)
    {
        auto& q = xray ? s_xrayQuads : s_quads;
        q.push_back(Rel(a, ca)), q.push_back(Rel(b, cb)), q.push_back(Rel(c, cc)), q.push_back(Rel(d, cd));
    }
    void Quad(const Vec3& a, const Vec3& b, const Vec3& c, const Vec3& d, ImU32 color) { Quad(a, b, c, d, color, color, color, color); }
    void Triangle(const Vec3& a, const Vec3& b, const Vec3& c, ImU32 ca, ImU32 cb, ImU32 cc, bool xray) { Quad(a, b, c, c, ca, cb, cc, cc, xray); }
    void Triangle(const Vec3& a, const Vec3& b, const Vec3& c, ImU32 color) { Quad(a, b, c, c, color); }

    Vec3 CameraPos()
    {
        Vec3 eye;
        return ActorEye(Game::LocalPlayer(), eye) ? eye : Origin();
    }
    Vec3 ViewPos() { return Origin(); }
    uintptr_t Level() { return s_level; }
    ImU32 Rainbow(float t, float alpha, float saturation)
    {
        float r, g, b;
        ImGui::ColorConvertHSVtoRGB(t - std::floor(t), saturation, 1.f, r, g, b);
        return IM_COL32(int(r * 255), int(g * 255), int(b * 255), int(std::clamp(alpha, 0.f, 1.f) * 255));
    }

    void BoxFill(const Vec3& lo, const Vec3& hi, ImU32 c)
    {
        Quad({lo.x, lo.y, lo.z}, {hi.x, lo.y, lo.z}, {hi.x, lo.y, hi.z}, {lo.x, lo.y, hi.z}, c);
        Quad({lo.x, hi.y, lo.z}, {hi.x, hi.y, lo.z}, {hi.x, hi.y, hi.z}, {lo.x, hi.y, hi.z}, c);
        Quad({lo.x, lo.y, lo.z}, {hi.x, lo.y, lo.z}, {hi.x, hi.y, lo.z}, {lo.x, hi.y, lo.z}, c);
        Quad({lo.x, lo.y, hi.z}, {hi.x, lo.y, hi.z}, {hi.x, hi.y, hi.z}, {lo.x, hi.y, hi.z}, c);
        Quad({lo.x, lo.y, lo.z}, {lo.x, lo.y, hi.z}, {lo.x, hi.y, hi.z}, {lo.x, hi.y, lo.z}, c);
        Quad({hi.x, lo.y, lo.z}, {hi.x, lo.y, hi.z}, {hi.x, hi.y, hi.z}, {hi.x, hi.y, lo.z}, c);
    }

    // glm, column-major: clip = proj * view * (p - origin).
    bool Project(const Vec3& p, ImVec2& out)
    {
        if (!s_haveCamera) return false;
        float view[16], proj[16];
        Vec3 o;
        {
            std::lock_guard lock(s_camMutex);
            memcpy(view, s_view, sizeof view);
            memcpy(proj, s_proj, sizeof proj);
            o = s_origin;
        }
        const float v[4] = {p.x - o.x, p.y - o.y, p.z - o.z, 1.f};
        float e[4], c[4];
        for (int r = 0; r < 4; ++r) e[r] = view[r] * v[0] + view[4 + r] * v[1] + view[8 + r] * v[2] + view[12 + r] * v[3];
        for (int r = 0; r < 4; ++r) c[r] = proj[r] * e[0] + proj[4 + r] * e[1] + proj[8 + r] * e[2] + proj[12 + r] * e[3];
        if (c[3] < 0.01f) return false;
        const ImVec2 size = ImGui::GetIO().DisplaySize;
        out = {(c[0] / c[3] * 0.5f + 0.5f) * size.x, (0.5f - c[1] / c[3] * 0.5f) * size.y};
        return true;
    }

    float Distance(const Vec3& p)
    {
        const Vec3 d = p - Origin();
        return std::sqrt(d.x * d.x + d.y * d.y + d.z * d.z);
    }

    std::vector<uintptr_t> Actors()
    {
        std::lock_guard lock(s_actorMutex);
        return s_actors;
    }

    bool ActorEye(uintptr_t actor, Vec3& out)
    {
        uintptr_t sv = 0;
        float s[6];
        if (!actor || !Game::Read(actor + kStateVector, sv) || !sv || !Game::Read(sv, s)) return false;
        const float a = s_alpha;
        out = {Lerp(s[3], s[0], a), Lerp(s[4], s[1], a), Lerp(s[5], s[2], a)};
        return std::isfinite(out.x) && std::isfinite(out.y) && std::isfinite(out.z);
    }

    bool ActorBox(uintptr_t actor, Vec3& lo, Vec3& hi)
    {
        uintptr_t sv = 0, bb = 0;
        float s[3], box[6];
        Vec3 eye;
        if (!ActorEye(actor, eye) || !Game::Read(actor + kStateVector, sv) || !Game::Read(sv, s) || !Game::Read(actor + kAabbShape, bb) || !bb ||
            !Game::Read(bb, box))
            return false;
        const Vec3 shift = {eye.x - s[0], eye.y - s[1], eye.z - s[2]}; // current tick -> interpolated
        lo = {box[0] + shift.x, box[1] + shift.y, box[2] + shift.z};
        hi = {box[3] + shift.x, box[4] + shift.y, box[5] + shift.z};
        return hi.x >= lo.x && hi.y >= lo.y && hi.z >= lo.z && hi.x - lo.x < 64.f && hi.y - lo.y < 64.f;
    }

    bool IsPlayer(uintptr_t actor)
    {
        __try
        {
            const auto* t = Game::TryGet<Game::ActorTypeComponent>(actor);
            return t && t->type == Game::kActorPlayer;
        }
        __except (EXCEPTION_EXECUTE_HANDLER)
        {
            return false;
        }
    }

    bool Invisible(uintptr_t actor)
    {
        __try
        {
            const auto* f = Game::TryGet<Game::ActorDataFlagComponent>(actor);
            return f && f->Has(5);
        }
        __except (EXCEPTION_EXECUTE_HANDLER)
        {
            return false;
        }
    }

    bool Sneaking(uintptr_t actor)
    {
        __try
        {
            const auto* f = Game::TryGet<Game::ActorDataFlagComponent>(actor);
            return f && f->Has(1);
        }
        __except (EXCEPTION_EXECUTE_HANDLER)
        {
            return false;
        }
    }

    bool OnGround(uintptr_t actor)
    {
        __try
        {
            return Game::Has<Game::OnGroundFlagComponent>(actor);
        }
        __except (EXCEPTION_EXECUTE_HANDLER)
        {
            return false;
        }
    }

    bool ActorTickPos(uintptr_t actor, Vec3& now, Vec3& prev)
    {
        uintptr_t sv = 0;
        float s[6];
        if (!actor || !Game::Read(actor + kStateVector, sv) || !sv || !Game::Read(sv, s)) return false;
        now = {s[0], s[1], s[2]}, prev = {s[3], s[4], s[5]};
        return true;
    }

    int Players(uintptr_t* out, int max)
    {
        int n = 0;
        for (uintptr_t a : Actors())
            if (n < max && IsPlayer(a)) out[n++] = a;
        return n;
    }

    bool ActorRotation(uintptr_t actor, float& pitch, float& yaw)
    {
        uintptr_t rc = 0;
        float r[4];
        if (!actor || !Game::Read(actor + kRotation, rc) || !rc || !Game::Read(rc, r)) return false;
        const float a = s_alpha;
        pitch = Lerp(r[2], r[0], a);
        yaw = Lerp(r[3], r[1], a);
        return true;
    }
}
