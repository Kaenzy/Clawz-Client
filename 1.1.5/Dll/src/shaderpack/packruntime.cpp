#include <DirectXPackedVector.h>
#include "packruntime.h"
#include "packcompile.h"
#include "packconfig.h"
#include "chunkcapture.h"
#include "chunkmesh.h"
#include "blockids.h"
#include "game.h"
#include <windows.h>
#include <d3dcompiler.h>
#include <wincodec.h>
#include <algorithm>
#include <array>
#include <set>
#include <atomic>
#include <condition_variable>
#include <cmath>
#include <fstream>
#include <memory>
#include <mutex>
#include <optional>
#include <sstream>
#include <thread>
#include <unordered_map>
#include <vector>

void Log(const char* fmt, ...);

namespace PackRuntime
{
    namespace
    {
        using namespace ShaderPack;

        template <class T> void SafeRelease(T*& p) { if (p) p->Release(), p = nullptr; }

        // ---- compiled pack (worker thread output) ------------------------------------------------------------
        struct PassSource
        {
            std::string name;       // "composite5"
            float scale = 1.f;
            bool sky = false;       // gbuffers_skybasic: drawn in place over the sky pixels (stencil), render stage SKY
            Program vs, ps;
            std::string vsBlob, psBlob;
        };
        struct Compiled
        {
            Config cfg;
            std::string world;
            std::vector<PassSource> passes;
            bool usesRainData = false;           // a pass reads colortex12 = Complementary's improved rain data
            std::shared_ptr<PassSource> shadow;  // shadow program (geometry), null = none / failed
            std::shared_ptr<PassSource> terrain; // gbuffers_terrain (solid + cutout chunks), null = keep the game's terrain
            std::shared_ptr<PassSource> water;   // gbuffers_water (translucent chunks)
            std::shared_ptr<PassSource> entities; // gbuffers_entities (the game's entity model parts), null = the game's
            std::shared_ptr<PassSource> shadowEntities; // the shadow program fed with entity parts (mobs cast shadows)
            std::shared_ptr<PassSource> block;    // gbuffers_block, fed with the end portal's chunk draws (blockEntityId 5025)
            std::shared_ptr<PassSource> hand;     // gbuffers_hand (first person hand + held item), null = the game's
            Program comp;            // shadowcomp.csh (Iris: runs after the shadow pass; Complementary's light flood fill)
            std::string compBlob;
            bool hasComp = false;
            std::map<std::string, std::string> images; // custom texture key ("noise", "deferred.colortex3") -> file bytes
        };

        std::vector<PassSource*> AllPasses(Compiled& set)
        {
            std::vector<PassSource*> all;
            for (PassSource& p : set.passes) all.push_back(&p);
            for (const auto& p : {set.shadow, set.terrain, set.water, set.entities, set.shadowEntities, set.block, set.hand})
                if (p) all.push_back(p.get());
            return all;
        }

        std::mutex s_mutex;
        std::shared_ptr<Compiled> s_ready;     // handed to the render thread
        std::atomic<bool> s_shown = false;     // the pack's image replaces the game's, now or from the next frame on
        std::atomic<Status> s_status = Status::Off;
        std::string s_text;                    // guarded by s_mutex
        std::thread s_worker;
        std::atomic<bool> s_cancel = false;
        // Only the latest request matters. A running FXC call cannot be interrupted, so never
        // join it on the render thread when changing settings or turning the module off.
        struct CompileRequest
        {
            std::wstring path, cache;
            std::string profile, world;
            std::map<std::string, std::string> overrides;
        };
        std::condition_variable s_wake;
        std::optional<CompileRequest> s_pending;
        bool s_stopping = false;
        std::wstring s_jobCache; // worker-owned, constant until all of this job's FXC threads join
        std::wstring s_packPath, s_cacheDir;
        std::string s_profile;
        std::map<std::string, std::string> s_overrides;
        std::wstring s_zipPath;
        WIN32_FILE_ATTRIBUTE_DATA s_zipInfo{};
        bool s_resetHistory = false;
        std::string s_loadedWorld;             // world folder the current compile is for
        std::atomic<int> s_wantDimension = 0;
        int s_eyeIn = 0;                       // this frame's isEyeInWater (render thread)

        void SetText(const std::string& t)
        {
            std::lock_guard<std::mutex> lock(s_mutex);
            if (!s_cancel) s_text = t;
        }
        void SetStatusText(const std::string& t) { SetText(t); }

        uint64_t Fnv(const std::string& s, uint64_t h = 1469598103934665603ull)
        {
            for (unsigned char c : s) h = (h ^ c) * 1099511628211ull;
            return h;
        }

        // A killed process or a full disk can leave a nonempty but truncated cache entry.
        bool ReadBlob(const std::wstring& p, std::string& out)
        {
            std::ifstream f(p, std::ios::binary | std::ios::ate);
            if (!f) return false;
            const std::streamoff bytes = f.tellg();
            if (bytes < 32 || bytes > 64 * 1024 * 1024) return false;
            f.seekg(0);
            out.resize((size_t)bytes);
            if (!f.read(out.data(), bytes) || memcmp(out.data(), "DXBC", 4)) return false;
            uint32_t length;
            memcpy(&length, out.data() + 24, sizeof length);
            return length == bytes;
        }

        // D3DCompile with a disk cache keyed by the translated HLSL.
        void Relink(const Program& vs, Program& ps)
        {
            if (LinkVaryings(vs, ps)) Log("shaderpack: %s varyings linked by name", ps.path.c_str());
        }

        // Translate once, collecting only cache misses for parallel FXC. A failed job falls back to
        // synchronous compilation so the normal per-program failure and fallback rules still apply.
        struct FxcJob { Program prog; uint64_t key; };
        std::mutex s_memMutex;
        std::map<uint64_t, std::string> s_memBlobs; // key -> DXBC (current compile only)

        uint64_t BlobKey(const Program& p)
        {
            return Fnv(p.hlsl + (p.stage == Stage::Vertex ? "|vs5" : p.stage == Stage::Fragment ? "|ps5" : "|cs5") + "|v1");
        }
        std::wstring BlobFile(uint64_t key)
        {
            wchar_t name[64];
            swprintf_s(name, L"%016llx.dxbc", (unsigned long long)key);
            return s_jobCache.empty() ? L"" : s_jobCache + L"\\" + name;
        }
        void StoreBlob(uint64_t key, const std::string& blob)
        {
            const std::wstring file = BlobFile(key);
            if (!file.empty())
            {
                CreateDirectoryW(s_jobCache.c_str(), nullptr);
                const std::wstring tmp = file + L"." + std::to_wstring(GetCurrentProcessId()) + L".tmp";
                std::ofstream f(tmp, std::ios::binary);
                f.write(blob.data(), (std::streamsize)blob.size());
                f.close();
                if (!f || !MoveFileExW(tmp.c_str(), file.c_str(), MOVEFILE_REPLACE_EXISTING)) DeleteFileW(tmp.c_str());
            }
            std::lock_guard<std::mutex> lock(s_memMutex);
            s_memBlobs[key] = blob;
        }

        bool CompileCached(const Program& p, std::string& blob, std::string& error, std::vector<FxcJob>* jobs)
        {
            const uint64_t key = BlobKey(p);
            {
                std::lock_guard<std::mutex> lock(s_memMutex);
                if (auto it = s_memBlobs.find(key); it != s_memBlobs.end()) { blob = it->second; return true; }
            }
            const std::wstring file = BlobFile(key);
            if (!file.empty() && ReadBlob(file, blob)) return true;
            if (jobs)
            {
                // Collecting: queue it and carry on as if it compiled (a program FXC rejects is compiled again,
                // alone, by the real pass, which then takes the pack's fallback like before).
                bool queued = false;
                for (const FxcJob& j : *jobs) queued |= j.key == key;
                if (!queued) jobs->push_back({p, key});
                blob.clear();
                return true;
            }
            if (!CompileHlsl(p, blob, error)) return false;
            StoreBlob(key, blob);
            return true;
        }

        // Compiles the queued programs on `threads` threads, biggest first (one large program finishes last
        // otherwise). Stops early when the compile is cancelled.
        void CompileJobs(std::vector<FxcJob>& jobs, unsigned threads, bool quiet);

        std::string WorldFolder(int dim) { return dim == 1 ? "world-1" : dim == 2 ? "world1" : "world0"; }

        // One world folder's program set; quiet = background prefetch (no status / text changes). Null = failed / cancelled.
        std::shared_ptr<Compiled> CompileWorld(const std::wstring& packPath, const std::string& profile, std::map<std::string, std::string> overrides,
                                               const std::string& world, bool quiet, std::vector<FxcJob>* jobs)
        {
            auto SetText = [&](const std::string& t) { if (!quiet) SetStatusText(t); };
            auto out = std::make_shared<Compiled>();
            out->world = world;
            Source src;
            const bool zip = packPath.size() > 4 && _wcsicmp(packPath.c_str() + packPath.size() - 4, L".zip") == 0;
            if (!(zip ? src.OpenZip(packPath) : src.OpenFolder(packPath)))
            {
                SetText("Could not open the pack: " + src.Error());
                return nullptr;
            }
            std::string err;
            if (!LoadProfile(src, world, profile, overrides, out->cfg, err))
            {
                SetText("Pack settings: " + err);
                return nullptr;
            }

            // Program list: deferred, deferred1..99, composite, composite1..99, final; world folder first.
            std::vector<std::string> names;
            for (const char* base : {"deferred", "composite"})
                for (int i = 0; i < 100; ++i) names.push_back(std::string(base) + (i ? std::to_string(i) : ""));
            names.push_back("final");
            // The pack's sky program (per pixel from the view direction) replaces the game's sky, like under Iris.
            names.insert(names.begin(), "gbuffers_skybasic");
            std::vector<std::string> present;
            for (const std::string& n : names)
            {
                if (src.Exists(world + "/" + n + ".fsh") || src.Exists(n + ".fsh"))
                    if (out->cfg.ProgramEnabled(world, n)) present.push_back(n);
            }

            int done = 0;
            for (const std::string& n : present)
            {
                if (s_cancel) return nullptr;
                SetText("Compiling shaders (" + std::to_string(done + 1) + "/" + std::to_string(present.size()) + ") " + n);
                PassSource ps;
                ps.name = n;
                ps.scale = out->cfg.ProgramScale(n);
                ps.sky = n == "gbuffers_skybasic";
                const std::string dir = src.Exists(world + "/" + n + ".fsh") ? world + "/" : "";
                const std::string vsPath = src.Exists(dir + n + ".vsh") ? dir + n + ".vsh" : "";
                if (vsPath.empty()) { SetText("Missing " + dir + n + ".vsh"); return nullptr; }
                if (!Translate(src, vsPath, Stage::Vertex, {}, ps.vs, overrides) || !CompileCached(ps.vs, ps.vsBlob, err, jobs))
                {
                    SetText(vsPath + ": " + (ps.vs.error.empty() ? err : ps.vs.error).substr(0, 300));
                    Log("shaderpack: %s failed: %s", vsPath.c_str(), (ps.vs.error.empty() ? err : ps.vs.error).c_str());
                    return nullptr;
                }
                if (!Translate(src, dir + n + ".fsh", Stage::Fragment, {}, ps.ps, overrides) || (Relink(ps.vs, ps.ps), !CompileCached(ps.ps, ps.psBlob, err, jobs)))
                {
                    SetText(dir + n + ".fsh: " + (ps.ps.error.empty() ? err : ps.ps.error).substr(0, 300));
                    Log("shaderpack: %s.fsh failed: %s", (dir + n).c_str(), (ps.ps.error.empty() ? err : ps.ps.error).c_str());
                    return nullptr;
                }
                out->passes.push_back(std::move(ps));
                ++done;
            }

            for (const PassSource& ps : out->passes)
                out->usesRainData |= ps.ps.hlsl.find("colortex12") != std::string::npos;

            // Geometry programs fed with the game's chunk draws (a failure only loses that part).
            auto geometry = [&](const char* name, int mode = 1) -> std::shared_ptr<PassSource> {
                const std::string dir = src.Exists(world + "/" + name + ".vsh") ? world + "/" : "";
                if (s_cancel || !src.Exists(dir + name + ".vsh") || !src.Exists(dir + name + ".fsh") || !out->cfg.ProgramEnabled(world, name))
                    return nullptr;
                SetText(std::string("Compiling shaders: ") + name);
                auto g = std::make_shared<PassSource>();
                g->name = name;
                std::string gerr;
                // The pack's water id for water quads (mc_Entity), baked in (as the uniform iris_waterId,
                // Complementary's nether portal lost its effect in gbuffers_water; cause not pinned down).
                auto wit = out->cfg.blockIds.find("water");
                std::vector<Define> defs = {{"IRIS_WATER_ID", std::to_string(wit != out->cfg.blockIds.end() ? wit->second : 32000) + ".0"}};
                if (out->cfg.Prop("separateAo") == "true") defs.push_back({"IRIS_SEPARATE_AO", "1"});
                if (Translate(src, dir + name + ".vsh", Stage::Vertex, defs, g->vs, overrides, mode) && CompileCached(g->vs, g->vsBlob, gerr, jobs) &&
                    Translate(src, dir + name + ".fsh", Stage::Fragment, defs, g->ps, overrides, mode) && (Relink(g->vs, g->ps), CompileCached(g->ps, g->psBlob, gerr, jobs)))
                    return g;
                Log("shaderpack: %s failed: %s", name, (g->vs.error + " " + g->ps.error + " " + gerr).substr(0, 800).c_str());
                return nullptr;
            };
            // A missing program falls back like in OptiFine / Iris (terrain -> textured_lit -> textured -> basic ...);
            // the result keeps the role's name (the vertex layout is picked by it). Sildur's has no gbuffers_terrain.
            auto role = [&](const char* name, std::initializer_list<const char*> fallbacks, int mode = 1) -> std::shared_ptr<PassSource> {
                std::shared_ptr<PassSource> g = geometry(name, mode);
                for (const char* f : fallbacks)
                {
                    if (g || s_cancel) break;
                    if ((g = geometry(f, mode))) Log("shaderpack: %s falls back to %s", name, f), g->name = name;
                }
                return g;
            };
            out->shadow = geometry("shadow");
            if (out->shadow && !out->cfg.images.empty() && out->cfg.ProgramEnabled(world, "shadowcomp"))
            {
                const std::string dir = src.Exists(world + "/shadowcomp.csh") ? world + "/" : "";
                std::string cerr;
                if (src.Exists(dir + "shadowcomp.csh"))
                {
                    SetText("Compiling shaders: shadowcomp");
                    out->hasComp = Translate(src, dir + "shadowcomp.csh", Stage::Compute, {}, out->comp, overrides) && CompileCached(out->comp, out->compBlob, cerr, jobs);
                    if (!out->hasComp) Log("shaderpack: shadowcomp failed: %s", (out->comp.error + " " + cerr).substr(0, 800).c_str());
                }
            }
            out->terrain = role("gbuffers_terrain", {"gbuffers_textured_lit", "gbuffers_textured", "gbuffers_basic"});
            if (out->terrain) out->water = role("gbuffers_water", {"gbuffers_terrain", "gbuffers_textured_lit", "gbuffers_textured"});
            if (out->terrain) out->entities = role("gbuffers_entities", {"gbuffers_textured_lit", "gbuffers_textured"}, 2);
            if (out->terrain) out->hand = role("gbuffers_hand", {"gbuffers_textured_lit", "gbuffers_textured"}, 2);
            if (out->terrain) out->block = role("gbuffers_block", {"gbuffers_terrain", "gbuffers_textured_lit", "gbuffers_textured"}); // block entities in the chunk mesh (end portal)
            if (out->shadow && out->entities)
            {
                out->shadowEntities = geometry("shadow", 2);
                if (out->shadowEntities) out->shadowEntities->name = "shadow_entities"; // BuildGeo picks the entity layout by name
            }

            // Custom textures (texture.noise, texture.<stage>.<sampler>); "minecraft:" resources are not available.
            for (const auto& [key, value] : out->cfg.props)
            {
                if (key.rfind("texture.", 0) != 0 || value.empty() || value.find(':') != std::string::npos) continue;
                std::string data;
                std::string path = ResolvePath("", value[0] == '/' ? value : "/" + value);
                if (src.Read(path, data)) out->images[key.substr(8)] = std::move(data);
            }

            return s_cancel ? nullptr : out;
        }

        std::map<std::string, std::shared_ptr<Compiled>> s_byWorld; // compiled sets of this pack + settings (guarded by s_mutex)

        void CompileJobs(std::vector<FxcJob>& jobs, unsigned threads, bool quiet)
        {
            if (jobs.empty()) return;
            std::sort(jobs.begin(), jobs.end(), [](const FxcJob& a, const FxcJob& b) { return a.prog.hlsl.size() > b.prog.hlsl.size(); });
            threads = std::max(1u, std::min<unsigned>(threads, (unsigned)jobs.size()));
            std::atomic<size_t> next = 0, done = 0;
            const ULONGLONG t0 = GetTickCount64();
            auto run = [&] {
                SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL); // the game (and everything else) comes first
                for (size_t i; !s_cancel && (i = next++) < jobs.size();)
                {
                    std::string blob, error;
                    if (CompileHlsl(jobs[i].prog, blob, error)) StoreBlob(jobs[i].key, blob);
                    ++done;
                }
            };
            std::vector<std::thread> pool;
            for (unsigned t = 1; t < threads; ++t) pool.emplace_back(run);
            if (quiet) run();
            else
            {
                // This thread also reports progress while it helps.
                std::thread helper(run);
                while (done < jobs.size() && !s_cancel)
                {
                    SetStatusText("Compiling shaders: " + std::to_string(done.load()) + " / " + std::to_string(jobs.size()));
                    Sleep(100);
                }
                helper.join();
            }
            for (std::thread& t : pool) t.join();
            Log("shaderpack: %zu programs compiled on %u threads in %.1f s", jobs.size(), threads, (GetTickCount64() - t0) / 1000.0);
        }

        unsigned CompileThreads(bool background)
        {
            const unsigned cores = std::max(1u, std::thread::hardware_concurrency());
            // Leave the game a core (two in the background, while it is being played).
            return background ? std::max(1u, cores / 2) : std::max(1u, cores - 1);
        }

        std::shared_ptr<Compiled> BuildWorld(const std::wstring& path, const std::string& profile,
                                             const std::map<std::string, std::string>& overrides, const std::string& world, bool quiet)
        {
            std::vector<FxcJob> jobs;
            auto out = CompileWorld(path, profile, overrides, world, quiet, &jobs);
            if (!out || jobs.empty()) return out;
            CompileJobs(jobs, CompileThreads(quiet), quiet);
            if (s_cancel) return nullptr;

            // All FXC workers are joined. Programs moved while the pass list grew, so resolve by key.
            auto fill = [](const Program& prog, std::string& blob) {
                if (!blob.empty()) return true;
                auto it = s_memBlobs.find(BlobKey(prog));
                if (it == s_memBlobs.end()) return false;
                blob = it->second;
                return true;
            };
            bool ok = !out->hasComp || fill(out->comp, out->compBlob);
            for (PassSource* pass : AllPasses(*out)) ok = ok && fill(pass->vs, pass->vsBlob) && fill(pass->ps, pass->psBlob);
            return ok ? out : CompileWorld(path, profile, overrides, world, quiet, nullptr);
        }

        void CompileWorker(const CompileRequest& job)
        {
            const auto& [packPath, cache, profile, world, overrides] = job;
            s_jobCache = cache;
            auto out = BuildWorld(packPath, profile, overrides, world, false);
            {
                std::lock_guard<std::mutex> lock(s_mutex);
                if (s_cancel) return;
                if (!out) { s_status = Status::Failed; return; }
                s_ready = out;
                s_byWorld[world] = out;
                s_text = "Ready (" + std::to_string(out->passes.size()) + " passes)";
                s_status = Status::Ready;
            }
            {
                const size_t slash = packPath.find_last_of(L"\\/");
                Log("shaderpack: %ls %s ready, %zu passes", packPath.c_str() + (slash == std::wstring::npos ? 0 : slash + 1), world.c_str(), out->passes.size());
            }
            for (const char* other : {"world0", "world-1", "world1"})
            {
                if (s_cancel) return;
                {
                    std::lock_guard<std::mutex> lock(s_mutex);
                    if (s_byWorld.count(other)) continue;
                }
                auto pre = BuildWorld(packPath, profile, overrides, other, true);
                if (!pre || s_cancel) continue;
                std::lock_guard<std::mutex> lock(s_mutex);
                if (s_cancel) return;
                s_byWorld[other] = pre;
                Log("shaderpack: %s precompiled", other);
            }
        }

        void CompileLoop()
        {
            SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
            for (;;)
            {
                CompileRequest job;
                {
                    std::unique_lock lock(s_mutex);
                    s_wake.wait(lock, [] { return s_stopping || s_pending.has_value(); });
                    if (s_stopping) return;
                    job = std::move(*s_pending);
                    s_pending.reset();
                    s_cancel = false;
                }
                CompileWorker(job);
                s_memBlobs.clear(); // FXC threads have all joined
            }
        }

        void StartCompile(const std::string& world, bool newPack = false)
        {
            std::lock_guard lock(s_mutex);
            if (world != s_loadedWorld) s_ready.reset(); // else the last set keeps drawing until the new one is done
            s_loadedWorld = world;
            if (newPack) s_byWorld.clear();
            if (auto it = s_byWorld.find(world); it != s_byWorld.end())
            {
                s_ready = it->second;
                s_text = "Ready (" + std::to_string(it->second->passes.size()) + " passes)";
                s_status = Status::Ready;
                Log("shaderpack: %s from the compiled sets", world.c_str());
                return;
            }
            s_cancel = true;
            s_status = Status::Compiling;
            s_text = "Loading pack";
            s_pending = CompileRequest{s_packPath, s_cacheDir, s_profile, world, s_overrides};
            if (!s_worker.joinable()) s_worker = std::thread(CompileLoop);
            s_wake.notify_one();
        }

        // ---- GPU state -----------------------------------------------------------------------------------------
        struct Target
        {
            ID3D11Texture2D* tex[2] = {};
            ID3D11ShaderResourceView* srv[2] = {};
            ID3D11RenderTargetView* rtv[2] = {};
            int read = 0; // index passes read from; they write the other one
            UINT w = 0, h = 0;
            bool mip = false;
            BufferSettings settings;
            void Release()
            {
                for (int i = 0; i < 2; ++i) SafeRelease(rtv[i]), SafeRelease(srv[i]), SafeRelease(tex[i]);
            }
        };

        struct GpuPass
        {
            const PassSource* src = nullptr;
            ID3D11VertexShader* vs = nullptr;
            ID3D11PixelShader* ps = nullptr;
            ID3D11InputLayout* layout = nullptr;
            ID3D11Buffer* cbVs = nullptr;
            ID3D11Buffer* cbPs = nullptr;
            std::vector<uint8_t> vsData, psData;
            void Release() { SafeRelease(vs), SafeRelease(ps), SafeRelease(layout), SafeRelease(cbVs), SafeRelease(cbPs); }
        };

        // Shader objects by the checksum in their bytecode. The driver compiles one in the background from its creation on
        // and a draw that needs it earlier waits: with a whole set created in the frame that first used it, the game stood
        // still for 0.3-0.5 s whenever the pack, an option or the dimension changed. So they are made ahead (Prepare) and
        // kept for a change back. Measured (RTX 4060 Ti): 375 ms without a head start, 148 with 0.2 s, 22 with 0.5 s.
        struct ShaderObject
        {
            ID3D11DeviceChild* object = nullptr; // null = refused
            uint64_t lastUsed = 0;
        };
        std::map<std::array<uint64_t, 2>, ShaderObject> s_shaders;
        ULONGLONG s_shaderMade = 0; // when the newest was created

        std::array<uint64_t, 2> ShaderKey(const std::string& dxbc)
        {
            std::array<uint64_t, 2> key{};
            if (dxbc.size() >= 20) memcpy(key.data(), dxbc.data() + 4, sizeof key);
            return key;
        }

        // A new reference, null = the device refuses this bytecode.
        ID3D11DeviceChild* GetShader(ID3D11Device* dev, Stage stage, const std::string& dxbc)
        {
            auto [it, isNew] = s_shaders.try_emplace(ShaderKey(dxbc));
            ID3D11DeviceChild*& object = it->second.object;
            it->second.lastUsed = ChunkCapture::Frame();
            if (isNew)
            {
                if (stage == Stage::Vertex) dev->CreateVertexShader(dxbc.data(), dxbc.size(), nullptr, reinterpret_cast<ID3D11VertexShader**>(&object));
                else if (stage == Stage::Fragment) dev->CreatePixelShader(dxbc.data(), dxbc.size(), nullptr, reinterpret_cast<ID3D11PixelShader**>(&object));
                else dev->CreateComputeShader(dxbc.data(), dxbc.size(), nullptr, reinterpret_cast<ID3D11ComputeShader**>(&object));
                s_shaderMade = GetTickCount64();
            }
            if (object) object->AddRef();
            return object;
        }

        std::shared_ptr<Compiled> s_active; // render thread copy
        std::vector<GpuPass> s_passes;
        std::map<int, Target> s_targets;
        std::map<std::string, std::pair<ID3D11Texture2D*, ID3D11ShaderResourceView*>> s_images;
        // Iris custom images (shaders.properties image.*): written with imageStore, read through their sampler.
        struct ImageGpu
        {
            ID3D11Resource *tex = nullptr, *copy = nullptr; // copy: what a compute program reads while it writes tex
            ID3D11ShaderResourceView *srv = nullptr, *copySrv = nullptr;
            ID3D11UnorderedAccessView* uav = nullptr;
            bool clear = false, isUint = false;
            std::string sampler;
            bool EnsureCopy(ID3D11Device* dev)
            {
                if (copySrv) return true;
                D3D11_RESOURCE_DIMENSION dim;
                tex->GetType(&dim);
                if (dim == D3D11_RESOURCE_DIMENSION_TEXTURE3D)
                {
                    D3D11_TEXTURE3D_DESC td;
                    static_cast<ID3D11Texture3D*>(tex)->GetDesc(&td);
                    td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
                    ID3D11Texture3D* t = nullptr;
                    if (FAILED(dev->CreateTexture3D(&td, nullptr, &t))) return false;
                    copy = t;
                }
                else
                {
                    D3D11_TEXTURE2D_DESC td;
                    static_cast<ID3D11Texture2D*>(tex)->GetDesc(&td);
                    td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
                    ID3D11Texture2D* t = nullptr;
                    if (FAILED(dev->CreateTexture2D(&td, nullptr, &t))) return false;
                    copy = t;
                }
                if (SUCCEEDED(dev->CreateShaderResourceView(copy, nullptr, &copySrv))) return true;
                SafeRelease(copy);
                return false;
            }
            void Release()
            {
                if (uav) uav->Release(), uav = nullptr;
                if (srv) srv->Release(), srv = nullptr;
                if (copySrv) copySrv->Release(), copySrv = nullptr;
                if (tex) tex->Release(), tex = nullptr;
                if (copy) copy->Release(), copy = nullptr;
            }
        };
        std::map<std::string, ImageGpu> s_custom; // by image name
        bool s_customBuilt = false;
        ID3D11ComputeShader* s_compCs = nullptr;
        ID3D11Buffer* s_compCb = nullptr;
        std::vector<uint8_t> s_compData;
        bool s_compFailed = false;

        // GPU time per stage of the pack's frame (dev: clawz.page packperf:<frames>). Timestamp queries in a ring
        // of 4 frames, read 3 frames later without stalling.
        struct GpuTimer
        {
            static const int kFrames = 4, kMarks = 48;
            ID3D11Query* disjoint[kFrames] = {};
            ID3D11Query* stamps[kFrames][kMarks] = {};
            std::string names[kFrames][kMarks];
            int count[kFrames] = {};
            bool pending[kFrames] = {};
            int frame = 0;
            int framesLeft = 0, framesDone = 0;
            std::map<std::string, std::pair<double, int>> sums; // name -> ms total, order of first appearance
            std::vector<std::string> order;
            double totalMs = 0, seconds = 0;
            int elapsedFrames = 0;
            uint64_t visible = 0, skipped = 0;
            bool failed = false;
            void Release()
            {
                for (int f = 0; f < kFrames; ++f)
                {
                    if (disjoint[f]) disjoint[f]->Release(), disjoint[f] = nullptr;
                    for (int m = 0; m < kMarks; ++m) if (stamps[f][m]) stamps[f][m]->Release(), stamps[f][m] = nullptr;
                    pending[f] = false;
                }
                framesLeft = framesDone = elapsedFrames = 0;
                visible = skipped = 0;
                sums.clear(), order.clear(), totalMs = seconds = 0;
            }
        } s_timer;
        bool s_timing = false; // this frame records marks
        std::string s_perfSummary;
        double s_lastGpuMs = 0;

        void TimerMark(ID3D11DeviceContext* ctx, const char* name)
        {
            if (!s_timing) return;
            GpuTimer& t = s_timer;
            const int f = t.frame;
            if (t.count[f] >= GpuTimer::kMarks || !t.stamps[f][t.count[f]]) return;
            ctx->End(t.stamps[f][t.count[f]]);
            t.names[f][t.count[f]++] = name;
        }
        void TimerBegin(ID3D11Device* dev, ID3D11DeviceContext* ctx, float frameTime)
        {
            GpuTimer& t = s_timer;
            s_timing = false;
            if (t.framesLeft <= 0) return;
            if (t.failed || ++t.elapsedFrames > t.framesLeft * 4 + 60)
            {
                s_perfSummary = "GPU timing unavailable";
                t.Release();
                return;
            }
            t.seconds += frameTime;
            // Collect finished frames.
            for (int f = 0; f < GpuTimer::kFrames; ++f)
            {
                if (!t.pending[f]) continue;
                D3D11_QUERY_DATA_TIMESTAMP_DISJOINT dj;
                if (ctx->GetData(t.disjoint[f], &dj, sizeof dj, D3D11_ASYNC_GETDATA_DONOTFLUSH) != S_OK) continue;
                t.pending[f] = false;
                if (dj.Disjoint || !dj.Frequency) continue;
                UINT64 ts[GpuTimer::kMarks];
                bool ok = true;
                for (int m = 0; m < t.count[f] && ok; ++m) ok = ctx->GetData(t.stamps[f][m], &ts[m], sizeof(UINT64), D3D11_ASYNC_GETDATA_DONOTFLUSH) == S_OK;
                if (!ok || t.count[f] < 2) continue;
                for (int m = 1; m < t.count[f]; ++m)
                {
                    const double ms = double(ts[m] - ts[m - 1]) * 1000.0 / double(dj.Frequency);
                    auto& e = t.sums[t.names[f][m]];
                    if (!e.second && std::find(t.order.begin(), t.order.end(), t.names[f][m]) == t.order.end()) t.order.push_back(t.names[f][m]);
                    e.first += ms, ++e.second;
                }
                t.totalMs += double(ts[t.count[f] - 1] - ts[0]) * 1000.0 / double(dj.Frequency);
                if (++t.framesDone == t.framesLeft || t.framesLeft == 0)
                {
                    const int n = std::max(1, t.framesDone);
                    Log("packperf: %d frames, pack total %.2f ms/frame (GPU)", n, t.totalMs / n);
                    const double fps = t.seconds > 0 ? t.elapsedFrames / t.seconds : 0;
                    Log("packperf: %.1f FPS, %.0f visible draws, %.0f opaque water replays skipped per frame",
                        fps, double(t.visible) / (t.elapsedFrames - 1), double(t.skipped) / (t.elapsedFrames - 1));
                    const char* slowest = "";
                    double peak = 0;
                    for (const std::string& name : t.order)
                    {
                        const auto& e = t.sums[name];
                        Log("packperf:   %-24s %6.2f ms", name.c_str(), e.first / n);
                        if (e.first > peak) peak = e.first, slowest = name.c_str();
                    }
                    char summary[256];
                    snprintf(summary, sizeof summary, "%.0f FPS, %.2f ms GPU. Slowest pass was %s at %.2f ms.",
                             fps, t.totalMs / n, slowest, peak / n);
                    s_perfSummary = summary;
                    s_lastGpuMs = t.totalMs / n;
                    t.Release();
                    return;
                }
            }
            t.frame = (t.frame + 1) % GpuTimer::kFrames;
            const int f = t.frame;
            if (t.pending[f]) return; // still in flight: skip timing this frame
            if (!t.disjoint[f])
            {
                D3D11_QUERY_DESC qd{D3D11_QUERY_TIMESTAMP_DISJOINT, 0};
                if (FAILED(dev->CreateQuery(&qd, &t.disjoint[f]))) { t.failed = true; return; }
                qd.Query = D3D11_QUERY_TIMESTAMP;
                for (int m = 0; m < GpuTimer::kMarks; ++m)
                    if (FAILED(dev->CreateQuery(&qd, &t.stamps[f][m]))) { t.failed = true; return; }
            }
            t.count[f] = 0;
            ctx->Begin(t.disjoint[f]);
            s_timing = true;
            TimerMark(ctx, "start");
        }
        void TimerEnd(ID3D11DeviceContext* ctx)
        {
            if (!s_timing) return;
            TimerMark(ctx, "export");
            ctx->End(s_timer.disjoint[s_timer.frame]);
            s_timer.pending[s_timer.frame] = true;
            s_timing = false;
        }
        bool s_voxelizing = false; // this frame's shadow pass writes the custom images
        int s_debugImg = 0; // 8 = voxelize every frame; dev: 1 no read copies, 2 no shadowcomp, 4 no image writes in the shadow pass

        // A pack program fed with the game's chunk draws: slot 0 = the chunk vertices (stride 20), slot 1 = our
        // per-draw instance data (chunk origin/scale, block id, zeros), slot 2 = ChunkMesh extras (normal,
        // tangent, mid texcoord).
        struct GeoProgram
        {
            enum Kind { kChunk, kEntity, kZero, kZeroInt, kE0, kE1, kE2, kE3, kELight, kEChange, kOne };
            const PassSource* src = nullptr;
            ID3D11VertexShader* vs = nullptr;
            ID3D11PixelShader* ps = nullptr;
            ID3D11InputLayout* layout = nullptr;
            ID3D11Buffer *cbVs = nullptr, *cbPs = nullptr, *instances = nullptr;
            std::vector<uint8_t> vsData, psData;
            std::vector<Kind> kinds; // one float4 per kind, in instance-buffer order
            UINT instanceCap = 0;
            UINT entityStride = 16; // entity programs: the vertex format they were built for (16 or 20)
            bool extras = false, built = false, failed = false;
            uint64_t filledFrame = ~0ull;
            void Release()
            {
                SafeRelease(vs), SafeRelease(ps), SafeRelease(layout), SafeRelease(cbVs), SafeRelease(cbPs), SafeRelease(instances);
                kinds.clear(), instanceCap = 0, extras = built = failed = false, filledFrame = ~0ull, src = nullptr;
            }
        };

        // Shadow map: shadowtex0 = everything, shadowtex1 = opaque only (Iris), shadowcolor0/1 = colour outputs.
        struct ShadowGpu
        {
            GeoProgram prog, entities, entities20;
            ID3D11Texture2D* depthTex[2] = {};
            ID3D11DepthStencilView* dsv = nullptr;
            ID3D11ShaderResourceView* depthSrv[2] = {};
            ID3D11Texture2D* colorTex[2] = {};
            ID3D11RenderTargetView* rtv[2] = {};
            ID3D11ShaderResourceView* colorSrv[2] = {};
            UINT res = 0;
            bool built = false, failed = false, drawn = false;
            void Release()
            {
                for (int i = 0; i < 2; ++i)
                    SafeRelease(depthSrv[i]), SafeRelease(depthTex[i]), SafeRelease(rtv[i]), SafeRelease(colorSrv[i]), SafeRelease(colorTex[i]);
                SafeRelease(dsv);
                prog.Release(), entities.Release(), entities20.Release();
                res = 0;
                built = failed = drawn = false;
            }
        } s_shadow;

        // Terrain (gbuffers_terrain over the game image): own depth, backups of the targets it writes (pixels it
        // doesn't own are put back), the atlas with alpha forced to 1 for the solid layer.
        struct TerrainGpu
        {
            GeoProgram prog, water, entities, entities20, hand, hand20, block;
            bool entitiesDrawn = false; // the pack drew the game's entities this frame (restore keeps them)
            bool handDrawn = false;     // the pack drew the first person hand this frame
            ID3D11Texture2D* preEntityTex = nullptr;       // the terrain depth before the entities (copy)
            ID3D11ShaderResourceView* preEntitySrv = nullptr;
            ID3D11Texture2D* depthTex = nullptr;
            ID3D11DepthStencilView* dsv = nullptr;
            ID3D11ShaderResourceView* depthSrv = nullptr;
            ID3D11DepthStencilView* waterDsv = nullptr;
            ID3D11ShaderResourceView* waterDepth = nullptr;
            bool mergedWater = false;
            std::map<int, std::pair<ID3D11Texture2D*, ID3D11ShaderResourceView*>> backups;
            bool drawn = false;
            void ReleaseTargets()
            {
                SafeRelease(waterDsv), SafeRelease(waterDepth), mergedWater = false;
                SafeRelease(depthSrv), SafeRelease(dsv), SafeRelease(depthTex), SafeRelease(preEntitySrv), SafeRelease(preEntityTex);
                for (auto& [k, v] : backups) SafeRelease(v.second), SafeRelease(v.first);
                backups.clear();
            }
            void Release()
            {
                ReleaseTargets(), prog.Release(), water.Release(), entities.Release(), entities20.Release(), hand.Release(), hand20.Release(), block.Release();
                drawn = entitiesDrawn = handDrawn = false;
            }
        } s_terrain;
        // depthtex1: the game's depth before its translucent chunks (GL orientation, hand squeezed like depthtex0).
        ID3D11Texture2D* s_depth1Tex = nullptr;
        // The game's depth after its terrain (before entities), GL orientation / pack depth; merge scratch targets.
        ID3D11Texture2D *s_terrainGameTex = nullptr, *s_mergeTex[2] = {};
        ID3D11ShaderResourceView *s_terrainGameSrv = nullptr, *s_mergeSrv[2] = {};
        ID3D11RenderTargetView *s_terrainGameRtv = nullptr, *s_mergeRtv[2] = {};
        bool s_terrainGameValid = false;
        ID3D11PixelShader *s_mergePs = nullptr, *s_mergeWaterPs = nullptr;
        ID3D11ShaderResourceView* s_depth1Srv = nullptr;
        ID3D11RenderTargetView* s_depth1Rtv = nullptr;
        bool s_depth1Valid = false;
        ID3D11PixelShader *s_depthFixPs = nullptr, *s_waterSkyPs = nullptr;
        ID3D11PixelShader* s_forwardImportPs[2] = {};
        ID3D11PixelShader* s_rainDataPs = nullptr;
        ID3D11BlendState* s_rainBlend = nullptr;      // coverage accumulation for the weather layer
        ID3D11Texture2D* s_rainTex = nullptr;          // the game's rain / snow on their own (premultiplied)
        ID3D11RenderTargetView* s_rainRtv = nullptr;
        ID3D11ShaderResourceView* s_rainSrv = nullptr;
        ID3D11Texture2D* s_partTex = nullptr;          // the game's blended particles on their own (premultiplied)
        ID3D11RenderTargetView* s_partRtv = nullptr;
        ID3D11ShaderResourceView* s_partSrv = nullptr;
        ID3D11PixelShader* s_particlePs = nullptr;
        ID3D11BlendState* s_partBlend = nullptr;       // premultiplied over
        ID3D11BlendState* s_layerBlend = nullptr;      // alpha blend that leaves premultiplied coverage in the layer
        std::map<ID3D11ShaderResourceView*, bool> s_weatherTex; // texture -> is the rain / snow texture
        ID3D11Texture2D* s_forwardDepth = nullptr; // the game's raw depth (D32, GL orientation) for the forward pass
        ID3D11DepthStencilView* s_forwardDsv = nullptr;
        bool s_forwardDepthValid = false;
        ID3D11BlendState* s_waterBlend = nullptr;
        // Water detection: Bedrock draws distant water as opaque blocks in the solid layer. The atlas area the
        // translucent layer's water quads use (rasterised in UV space) marks water quads anywhere; s_farWater =
        // screen pixels where the game shows such opaque water.
        struct MaskTarget
        {
            ID3D11Texture2D* tex = nullptr;
            ID3D11RenderTargetView* rtv = nullptr;
            ID3D11ShaderResourceView* srv = nullptr;
            UINT w = 0, h = 0;
            void Release() { SafeRelease(srv), SafeRelease(rtv), SafeRelease(tex), w = h = 0; }
        } s_waterUv, s_farWater;
        ID3D11ShaderResourceView* s_waterUvAtlas = nullptr; // retain identity until the next atlas
        UINT64 s_waterAtlasGeneration = 0;
        std::vector<UINT> s_materials; // parallel to the camera list, never the shadow list
        bool s_hasFarWater = true;
        bool s_replayLayer[2] = {};
        // block.properties ids per atlas cell (4x4 texels, R32_FLOAT, 0 = none) from the game's block graphics.
        ID3D11Texture2D* s_blockIdTex = nullptr;
        ID3D11ShaderResourceView* s_blockIdSrv = nullptr;
        ID3D11ShaderResourceView* s_blockIdAtlas = nullptr;
        ULONGLONG s_blockIdRetry = 0;
        bool s_debugNoBlockIds = false;
        bool s_debugNoEntities = false;
        bool s_logForward = false;
        bool s_debugRawParticles = false; // dev A/B: particles straight into the scene like before
        ID3D11VertexShader *s_maskUvVs = nullptr, *s_farVs = nullptr;
        ID3D11PixelShader *s_maskOnePs = nullptr, *s_farPs = nullptr, *s_patchPs = nullptr;
        ID3D11InputLayout *s_farLayout = nullptr, *s_maskUvLayout = nullptr; // layouts bind registers per signature
        ID3D11Buffer *s_farCb = nullptr, *s_farInstances = nullptr;
        UINT s_farInstanceCap = 0;
        bool s_farWaterValid = false;
        ID3D11DepthStencilState *s_geoDepthLe = nullptr, *s_depthFixState = nullptr, *s_depthAlways = nullptr;
        std::map<ID3D11ShaderResourceView*, std::pair<ID3D11Texture2D*, ID3D11ShaderResourceView*>> s_opaqueAtlas; // key referenced
        ID3D11RasterizerState* s_geoRaster = nullptr;
        // Camera-view chunk draws cull like the game did for that draw (ChunkCapture::Draw::cull): 0 none, 1 back, 2 front.
        // Double-sided faces (vines) are two coplanar quads facing apart; drawn both, they fought pixel by pixel with
        // opposite normals (one lit, one in the wall's shadow): dark diagonal stripes. The shadow pass keeps no culling.
        ID3D11RasterizerState* s_cullRaster[3] = {};
        int s_cullDebug = 1; // dev (clawz.page packcull:<n>): 0 = never cull, 1 = game's, 2 = inverted
        ID3D11DepthStencilState* s_geoDepth = nullptr;
        ID3D11PixelShader *s_opaquePs = nullptr, *s_restorePs = nullptr, *s_restoreMaterialPs = nullptr;
        uint64_t s_geoFrame = 0;
        ID3D11Texture2D *s_depthTex = nullptr, *s_finalTex = nullptr, *s_sceneTex = nullptr, *s_white = nullptr, *s_shadowDummy = nullptr;
        ID3D11ShaderResourceView *s_depthSrv = nullptr, *s_finalSrv = nullptr, *s_sceneSrv = nullptr, *s_whiteSrv = nullptr, *s_shadowSrv = nullptr;
        ID3D11RenderTargetView *s_depthRtv = nullptr, *s_finalRtv = nullptr;
        ID3D11VertexShader* s_blitVs = nullptr;
        ID3D11PixelShader* s_bakeFinalPs = nullptr;
        uint32_t s_bakeChangeOffset = ~0u;
        std::vector<float> s_bakeEntity; // EntityConstants for the bake (CHANGE_COLOR written per entry)

        // Entity albedo bakes: the game's own entity material (vertex + pixel shader, its textures, the dye colour)
        // run over a quad covering the texture with light 1, no fog and no overlay: exactly the colour the game
        // gives each texel (dye masks, texture layers, alpha test), alpha 1 = drawn / 0 = discarded. On Bedrock's
        // plain entity material texture alpha means nothing and on the dye materials it is the dye mask, so the
        // pack can't use the raw texture (sheep faces vanished under its alpha test). Cached per material +
        // textures + dye; an entry holds its texture referenced (no pointer reuse) and expires unused.
        struct BakeKey
        {
            void *vs, *ps, *t0, *t1, *t2;
            float change[4];
            bool operator<(const BakeKey& o) const { return memcmp(this, &o, sizeof *this) < 0; }
        };
        struct BakeEntry
        {
            ID3D11Texture2D* tex = nullptr;
            ID3D11ShaderResourceView* srv = nullptr;
            ID3D11ShaderResourceView* hold = nullptr; // t0, referenced
            uint64_t used = 0;
        };
        std::map<BakeKey, BakeEntry> s_bakes;
        struct BakeGpu
        {
            static constexpr UINT kMax = 512; // larger textures are used as they are
            ID3D11Texture2D *color = nullptr, *depth = nullptr;
            ID3D11RenderTargetView* rtv = nullptr;
            ID3D11ShaderResourceView *colorSrv = nullptr, *depthSrv = nullptr;
            ID3D11DepthStencilView* dsv = nullptr;
            ID3D11Buffer *quad = nullptr, *quad20 = nullptr, *cb[4] = {};
            bool ready = false, failed = false;
            void Release()
            {
                SafeRelease(color), SafeRelease(depth), SafeRelease(rtv), SafeRelease(colorSrv), SafeRelease(depthSrv), SafeRelease(dsv), SafeRelease(quad), SafeRelease(quad20);
                for (ID3D11Buffer*& b : cb) SafeRelease(b);
                ready = failed = false;
            }
        } s_bake;
        void TrimBakes(bool all);
        ID3D11PixelShader *s_importPs[2] = {}, *s_normalPs[2] = {}, *s_exportPs = nullptr, *s_probePs = nullptr;
        std::vector<std::pair<int, int>> s_probePoints;
        std::vector<std::array<float, 4>> s_probeValues;
        ID3D11Buffer *s_quad = nullptr, *s_helperCb = nullptr;
        float s_depthScale = 0.f; // game depth -> pack projection depth (0 = same projection)
        ID3D11SamplerState *s_linearClamp = nullptr, *s_pointClamp = nullptr, *s_pointNoMip = nullptr, *s_linearWrap = nullptr, *s_compare = nullptr,
                           *s_pointWrap = nullptr, *s_pointMipLinear = nullptr;
        ID3D11RasterizerState* s_raster = nullptr;
        ID3D11DepthStencilState* s_noDepth = nullptr;
        // Sky mask: stencil 1 where the game drew no geometry (depth 1), then the sky program draws only there.
        ID3D11Texture2D* s_stencilTex = nullptr;
        ID3D11DepthStencilView* s_stencilDsv = nullptr;
        ID3D11DepthStencilState *s_stencilWrite = nullptr, *s_stencilTest = nullptr;
        ID3D11PixelShader* s_skyMaskPs = nullptr;
        ID3D11BlendState* s_coverageBlend = nullptr;
        UINT s_w = 0, s_h = 0;
        bool s_gpuFailed = false;
        uint32_t s_frameCounter = 0;
        double s_clock = 0.0;
        float s_prevView[16], s_prevProj[16];
        double s_prevPos[3];
        bool s_havePrev = false;
        std::unordered_map<int, double> s_smooth;
        float s_wetness = 0.f;
        int s_debugPasses = -1, s_debugView = -1;
#ifdef CLAWZ_DEV
        int s_debugReplay = 0;
        bool s_logReplay = false;
#endif
        bool s_debugNoMerge = false;
        int s_probeLog = 0; // log the next readback, then stop probing
        bool s_debugNoShadow = false, s_debugNoTerrain = false, s_debugNoWater = false;
        bool s_opaqueSolid = false; // dev A/B: solid layer with the alpha-1 atlas (off: Bedrock's solid textures have real alpha)

        // Helper shaders: import (game image + depth -> GL-oriented targets), normals from depth, export (flip back).
        const char* kHelper = R"(
cbuffer P : register(b0) { float4 size; float4x4 projInv; float4x4 viewInvRot; float4 depthConv; };
// The game's depth (no far plane: d = 1 - near / z) in the pack's projection (far plane F: d * F / (F - near)).
float ToPack(float d) { return depthConv.x > 0 ? min(d * depthConv.x, 1.0) : d; }
Texture2D<float4> scene : register(t0);
#ifdef MS
Texture2DMS<float> depthIn : register(t1);
Texture2DMS<float> handIn : register(t4);
Texture2DMS<float4> sceneMs : register(t5);
#define LOADD(t, p) t.Load(p, 0)
#else
Texture2D<float> depthIn : register(t1);
Texture2D<float> handIn : register(t4);
#define LOADD(t, p) t.Load(int3(p, 0))
#endif
Texture2D<float> depthGl : register(t2);
struct V { float4 pos : SV_Position; float2 uv : TEXCOORD0; };
V vsMain(uint id : SV_VertexID)
{
    V o;
    float2 p = float2((id << 1) & 2, id & 2);
    o.uv = p;
    o.pos = float4(p * float2(2, -2) + float2(-1, 1), 0, 1);
    return o;
}
// The game's raw depth in GL orientation for replaying its own draws (forward pass); the hand is in front of
// everything (depth 0), so rain never covers it.
float RawDepth(V i)
{
    int2 px = int2(i.pos.xy);
    int2 src = int2(px.x, (int)size.y - 1 - px.y);
    if (size.z > 0 && LOADD(handIn, src) < 1) return 0;
    return LOADD(depthIn, src);
}
// The game's rain / snow drawn on their own (premultiplied coverage) -> the pack's improved rain data in
// colortex12 like its gbuffers_weather writes it: r distance / 100 (in front of the scene), g rain (not snow),
// b block light, a opacity (x rainTexOpacity 0.25 / snowTexOpacity 0.75). composite1 lights and fogs it.
float4 psRainData(V i) : SV_Target
{
    float4 c = scene.Load(int3(i.pos.xy, 0)); // t0 = the weather layer
    if (c.a < 0.004) discard;
    float3 col = c.rgb / c.a;
    bool rain = col.b - col.r > 0.12; // the pack tests r + g < 1.5 on the raw texture; the game's output is lit, so by tint
    return float4(0.01, rain ? 1 : 0, 0, saturate(c.a * (rain ? 0.25 : 0.75)));
}
// The game's blended particles drawn on their own (premultiplied coverage) -> colortex0. Rain splashes / water drops get what Complementary's
// gbuffers_textured does to its "Water Particle" (cube root x 0.7, dithered away to 40%): pale, thin drops
// instead of solid blue squares. TODO-VERIFY against Java: the pack's own particle lighting is not run.
float4 psParticles(V i) : SV_Target
{
    float4 c = scene.Load(int3(i.pos.xy, 0));
    if (c.a < 0.004) discard;
    float3 col = c.rgb / c.a;
    // The pack also wants g < 0.425 and b > 0.75 on the raw texture; the game's output is already lit, so by tint only.
    float top = max(col.b, 0.001);
    if (col.b > 0.9 * (col.r + col.g) && col.g >= col.r)
    {
        col /= top; // undo the game's light, the scene's light is put back below
        float dither = frac(52.9829189 * frac(dot(floor(i.pos.xy), float2(0.06711056, 0.00583715))));
        if (dither > 0.4) discard;
        col = pow(max(col, 0.0), 1.0 / 3.0) * 0.7 * top;
    }
    return float4(col * c.a, c.a);
}
struct ImportOut { float depth : SV_Target0; float4 color : SV_Target1; };
ImportOut psImport(V i)
{
    // Our targets are GL-oriented: row 0 = bottom of the picture = game row (h - 1).
    int2 px = int2(i.pos.xy);
    int2 src = int2(px.x, (int)size.y - 1 - px.y);
    ImportOut o;
    o.depth = ToPack(LOADD(depthIn, src));
    // First-person hand (own depth buffer, own projection): Iris squeezes hand depth by MC_HAND_DEPTH
    // around the middle of the range, where packs look for it (Complementary: z < 0.56 = hand / entity).
    if (size.z > 0)
    {
        float hand = LOADD(handIn, src);
        if (hand < 1) o.depth = 0.5 + (hand * 2 - 1) * 0.125 * 0.5;
    }
    float3 c = scene.Load(int3(src, 0)).rgb;
    o.color = float4(c, 1); // gbuffers output is gamma-encoded until the composite passes (like the game image)
#ifdef MS
    // Edge pixels (size.w = multisampled colour bound): colour from the geometry samples only, nearest depth,
    // alpha = geometry coverage; the pack's sky is blended into the rest (the game's own sky never shows).
    if (size.w > 0)
    {
        uint w, h, n;
        sceneMs.GetDimensions(w, h, n);
        float3 sum = 0;
        float count = 0, nearest = 1;
        for (uint s = 0; s < n; ++s)
        {
            float d = ToPack(depthIn.Load(src, s));
            if (size.z > 0)
            {
                float hd = handIn.Load(src, s);
                if (hd < 1) d = 0.5 + (hd * 2 - 1) * 0.125 * 0.5;
            }
            if (d >= 1) continue;
            sum += sceneMs.Load(src, s).rgb;
            count += 1;
            nearest = min(nearest, d);
        }
        o.depth = nearest;
        o.color = count > 0 ? float4(sum / count, count / n) : float4(c, 0);
    }
#endif
    return o;
}
// Combine the weather depth pass with scene import. Keep sample zero for
// Bedrock's forward materials, even when pack edges use nearest MSAA depth.
ImportOut psForwardImport(V i, out float raw : SV_Depth)
{
    raw = RawDepth(i);
    return psImport(i);
}
Texture2D<float> entityIn : register(t11);
// depthtex1 from the pre-translucent copy (t1; nearest sample like depthtex0's edges), hand squeezed (t4).
float PreDepth(V i)
{
    int2 px = int2(i.pos.xy);
    int2 src = int2(px.x, (int)size.y - 1 - px.y);
    float d = ToPack(LOADD(depthIn, src));
#ifdef MS
    uint w, h, n;
    depthIn.GetDimensions(w, h, n);
    for (uint s = 1; s < n; ++s) d = min(d, ToPack(depthIn.Load(src, s)));
#endif
    if (size.z > 0)
    {
        float hand = LOADD(handIn, src);
#ifdef MS
        // Match psImport at partially covered arm edges, including coverage outside sample 0.
        if (size.w > 0)
            for (uint hSample = 1; hSample < n; ++hSample) hand = min(hand, handIn.Load(src, hSample));
#endif
        if (hand < 1) d = 0.5 + (hand * 2 - 1) * 0.125 * 0.5;
    }
    return d;
}
float3 ViewPos(int2 px)
{
    float d = depthGl.Load(int3(px, 0));
    float4 ndc = float4((px + 0.5) / size.xy * 2 - 1, d * 2 - 1, 1);
    float4 v = mul(projInv, ndc);
    return v.xyz / v.w;
}
struct NormalOut { float4 viewNormal : SV_Target0; float4 playerNormal : SV_Target1; float4 material : SV_Target2;
    float preDepth : SV_Target3; float entityDepth : SV_Target4; };
NormalOut psNormals(V i)
{
    int2 px = int2(i.pos.xy);
    float3 c = ViewPos(px);
    float3 l = ViewPos(px - int2(1, 0)), r = ViewPos(px + int2(1, 0));
    float3 b = ViewPos(px - int2(0, 1)), t = ViewPos(px + int2(0, 1));
    float3 dx = abs(r.z - c.z) < abs(c.z - l.z) ? r - c : c - l;
    float3 dy = abs(t.z - c.z) < abs(c.z - b.z) ? t - c : c - b;
    float3 n = normalize(cross(dx, dy));
    if (dot(n, c) > 0) n = -n;
    NormalOut o;
    o.viewNormal = float4(n, 0);
    o.playerNormal = float4(mul((float3x3)viewInvRot, n), 0);
    // colortex6 = (smoothness, material mask, sky light factor). With the pack's own terrain on top, whatever
    // keeps the imported value is an entity, the hand or a particle: Complementary's entity mask 254 = no SSAO,
    // no TAA history (moving mobs smeared otherwise). Sky pixels stay 0 (the pack's clouds need TAA).
    o.material = float4(0, depthConv.y > 0 && depthGl.Load(int3(px, 0)) < 1 ? 254.0 / 255.0 : 0, 1, 1);
    o.preDepth = depthConv.z > 0 ? PreDepth(i) : 1;
    o.entityDepth = depthConv.w > 0 ? ToPack(entityIn.Load(int3(px.x, (int)size.y - 1 - px.y, 0))) : 1;
    return o;
}
Texture2D<float4> finalImage : register(t3);
Texture2D<float4> coverage : register(t6); // colortex0 after the import (alpha = geometry coverage)
void psSkyMask(V i)
{
    int3 p = int3(int2(i.pos.xy), 0);
    // Sky = wherever depthtex1 is sky, like Iris. (Blending by colortex0's alpha as coverage did nothing: packs often
    // declare colortex0 without alpha (Complementary: R11F_G11F_B10F, alpha reads 1), so the game's colour stayed on
    // sky pixels: dark rims along distant silhouettes, a blue line at the sea horizon.)
    if (depthGl.Load(p) < 1) discard;
}
float4 psExport(V i) : SV_Target
{
    int2 px = int2(i.pos.xy);
    return float4(finalImage.Load(int3(px.x, (int)size.y - 1 - px.y, 0)).rgb, 1);
}
// Atlas mip with alpha forced to 1 (Bedrock's solid-layer texture alpha is a tint mask, not coverage).
Texture2D<float4> atlasMip : register(t0);
float4 psOpaque(V i) : SV_Target { return float4(atlasMip.Load(int3(int2(i.pos.xy), 0)).rgb, 1); }
// Terrain merge: put a target's pixel back unless the pack's terrain there is the surface the game shows
// (same view depth; hand pixels and everything else keep the game's).
Texture2D<float> geoDepth : register(t0);
Texture2D<float> gameDepth : register(t1);
Texture2D<float4> backup : register(t3);
Texture2D<float> farWater : register(t7);
Texture2D<float4> preColor : register(t8);
Texture2D<float> terrainGame : register(t9); // depth of the game's non-terrain draws (entities, hand; may be unbound)
Texture2D<float> packEntities : register(t10); // the pack's terrain depth before its entities (bound when it drew them)
Texture2D<float4> image0 : register(t11); // the game's image (colortex0 before the pack's terrain), for every buffer

float ViewZ(float d, float2 uv)
{
    float4 v = mul(projInv, float4(uv * 2 - 1, d * 2 - 1, 1));
    return -v.z / v.w;
}
// An entity is what the game shows at this pixel: its own depth (pixel centre) at the game's (nearest sample) depth.
bool EntityShown(float e, float g, float2 uv)
{
    if (e >= 1) return false;
    float ze = ViewZ(e, uv), zg = ViewZ(g, uv);
    return ze - zg < 0.05 + 0.01 * zg;
}
// The game's own pixels that stay (opaque particles: rain splashes, water drops, bubbles) get what Complementary's
// gbuffers_textured does to its "Water Particle": cube root x 0.7, dithered away to 40%, so they are pale thin
// drops instead of solid blue squares. The pack tests the raw texture (also g < 0.425, b > 0.75); the game's
// pixel is already lit, hence by tint only. TODO-VERIFY against Java (the pack's particle lighting is not run).
// The image decides for every buffer (normals and material values can look like such a colour too), and only the
// image is tinted.
float4 WaterParticle(float4 value, int3 p, bool image)
{
    float3 col = image0.Load(p).rgb;
    if (!(col.b > 0.9 * (col.r + col.g) && col.g >= col.r && col.b > 0.15)) return value;
    float dither = frac(52.9829189 * frac(dot(p.xy, float2(0.06711056, 0.00583715))));
    if (dither > 0.4) discard;
    return image ? float4(pow(max(col / col.b, 0.0), 1.0 / 3.0) * 0.7 * col.b, value.a) : value;
}
// MATERIAL = the colortex6 variant.
float4 psRestore(V i) : SV_Target
{
#ifdef MATERIAL
    const bool material = true;
#else
    const bool material = false;
#endif
    int3 p = int3(int2(i.pos.xy), 0);
    float g = gameDepth.Load(p);
    // The game shows its hand here and the pack drew its own (gbuffers_hand, squeezed depth below 0.5625): the pack's.
    if (g < 0.5625 && geoDepth.Load(p) < 0.5625) discard;
    uint tw, th, cw, ch;
    terrainGame.GetDimensions(tw, th);
    coverage.GetDimensions(cw, ch); // bound for colortex0 only
    if (tw > 0)
    {
        // Exact: the game drew something over its own terrain here (entity, hand) or it's terrain (ours, also
        // where our cutout/edges leave a hole: the sky fills it like in Java).
        float2 uv = (p.xy + 0.5) / size.xy;
        if (g >= 0.5625 && !EntityShown(terrainGame.Load(p), g, uv))
        {
            // Nothing of the pack's here and no entity, yet the game drew something (its water over the sky at
            // the horizon, its unmoved plants where the pack's waving ones moved away): the sky shows through,
            // like in Java. colortex0 only: coverage 0, the sky pass fills it.
            // The game's water over nothing opaque (the open sea at the horizon): the pack's terrain behind it there
            // (sea floor past the game's own) is dropped too, its water goes over the sky.
            uint dw, dh;
            depthGl.GetDimensions(dw, dh); // bound with the pack's water only
            const bool waterOverSky = dw > 0 && g >= 1 && depthGl.Load(p) < 1;
            if ((cw == 0 && !material) || (geoDepth.Load(p) < 1 && !waterOverSky)) discard;
            // colortex6: the sky's values too. The import marks everything the game drew as an entity (no TAA). Along
            // silhouettes the pack's jittered edge misses the pixel in some frames, so with that mark left in place
            // the outline flipped between terrain and sky at full contrast.
            if (material) return float4(0, 0, 1, 1);
            return float4(backup.Load(p).rgb, 0);
        }
        float o = geoDepth.Load(p);
        if (g >= 0.5625 && o < 1 && ViewZ(o, uv) < ViewZ(g, uv) - 0.02) discard; // our terrain in front of it
        // The pack drew an entity here itself (its entity pass made the depth nearer): keep it, unless the game
        // shows its first-person hand there (squeezed depth; the pack's depth buffer has no hand). Exact, so moving
        // mobs' edges don't flip between the pack's and the game's pixels from frame to frame.
        uint ew, eh;
        packEntities.GetDimensions(ew, eh);
        if (ew > 0 && g >= 0.5625 && o < packEntities.Load(p)) discard;
    }
    else if (g >= 0.5625) // not the hand (squeezed hand depth sits below)
    {
        float2 uv = (p.xy + 0.5) / size.xy;
        float zg = ViewZ(g, uv);
        float tol = 0.08 + 0.01 * zg;
        float o = geoDepth.Load(p);
        if (o < 1)
        {
            if (farWater.Load(p) > 0.5) discard; // distant opaque water: ours (the pack's water goes on top)
            float zo = ViewZ(o, uv);
            // The game shows this surface or something behind it: ours.
            if (g >= 1 || zg > zo - tol) discard;
            // Edge pixels: the game's depth is its nearest sample, which may be a neighbouring surface of ours.
            [unroll] for (int y = -1; y <= 1; ++y)
            [unroll] for (int x = -1; x <= 1; ++x)
            {
                float n = geoDepth.Load(p + int3(x, y, 0));
                if (n < 1 && abs(ViewZ(n, uv) - zg) < tol) discard;
            }
        }
    }
    float4 r = backup.Load(p);
    // Under the game's water (the pack draws its own later): the colour from before the game's water.
    uint pw, ph;
    preColor.GetDimensions(pw, ph);
    if (pw > 0 && depthGl.Load(p) < g - 1e-7) r.rgb = preColor.Load(int3(p.x, (int)ph - 1 - p.y, 0)).rgb;
    else if (g >= 0.5625) r = WaterParticle(r, p, cw > 0);
    return r;
}
// Bedrock's distant opaque water replaces its floor. Recover that floor
// directly in the depth merge, keeping the standalone path if no merge runs.
cbuffer FarProjection : register(b1) { float4x4 unusedMvp; float4 farInfo; };
bool PatchFloor(int3 p, float t, float s, float m, inout float g1)
{
    if (t >= 1 && s < 1)
    {
        // Include silhouettes whose MSAA sample hit water but whose centre missed.
        [unroll] for (int k = -1; k <= 1; k += 2)
            m = max(m, max(farWater.Load(p + int3(0, k, 0)), farWater.Load(p + int3(k, 0, 0))));
        // No visible sea floor beyond loaded terrain. Use the same 12-block
        // depth as the separate pass to avoid a dark band at the horizon.
        float z = farInfo.y / (s * 2 - 1 + farInfo.x);
        t = (farInfo.y / (z + 12) - farInfo.x + 1) * 0.5;
    }
    if (m < 0.5) return false;
    g1 = t;
    return true;
}
float psPatch(V i) : SV_Target
{
    int3 p = int3(int2(i.pos.xy), 0);
    float d = 1;
    if (!PatchFloor(p, geoDepth.Load(p), depthGl.Load(p), farWater.Load(p), d)) discard;
    return d;
}
// After the restore (terrain-only depth known): depthtex0/1 = the pack's terrain except where the game shows an
// entity / hand (or something translucent in front, depthtex0), so depth matches the colour the pack drew.
// t0 pack terrain, t1 depth1 (no translucents), t2 depth0, t7 distant water, t9 terrain-only.
struct MergeOut { float d0 : SV_Target0; float d1 : SV_Target1; };
MergeOut psMerge(V i)
{
    int3 p = int3(int2(i.pos.xy), 0);
    float o = geoDepth.Load(p), g1 = gameDepth.Load(p), g0 = depthGl.Load(p);
    float mask = farWater.Load(p);
    uint mw, mh;
    farWater.GetDimensions(mw, mh);
    if (mw) PatchFloor(p, o, g0, mask, g1);
    if (g1 >= 1 && g0 < 1) o = 1; // the game's water over nothing opaque: no pack terrain behind it either (see psRestore)
    bool entity = g1 < 0.5625 || EntityShown(terrainGame.Load(p), g1, (p.xy + 0.5) / size.xy);
    MergeOut r;
    r.d1 = entity && !(g1 < 0.5625 && o < 0.5625) ? g1 : o; // the pack's own hand: its depth
    if (mask > 0.5) r.d1 = g1;
    // With the pack's water (t3 bound as the flag): depthtex0 = depthtex1 like in Iris's deferred passes (no translucents
    // yet); RenderWater replaces it with the pack's depth including its water. The game's own depth0 there made the
    // deferred passes light empty gbuffer pixels along distant silhouettes (dark rims against the sky).
    uint fw, fh;
    backup.GetDimensions(fw, fh);
    r.d0 = fw > 0 ? r.d1 : g0 < g1 - 1e-7 || mask > 0.5 ? g0 : r.d1;
    return r;
}

// Both depths are identical before translucents. Seed the water DSV directly
// while retaining a read-only depthtex1 for refraction and deferred lighting.
float psMergeWater(V i, out float depth : SV_Depth) : SV_Target
{
    depth = psMerge(i).d1;
    return depth;
}

// Writes the game's depth (no translucents) into the terrain depth where the game shows something nearer
// than the pack's terrain (entities, hand): the water pass then stays behind them (depth test LESS).
// Water with nothing opaque behind it (t0 depth with water, t2 without): sky there (coverage 0), the pack's
// water fades into it.
float4 psWaterSky(V i) : SV_Target
{
    int3 p = int3(int2(i.pos.xy), 0);
    if (!(depthGl.Load(p) >= 1 && geoDepth.Load(p) < 1)) discard;
    return 0;
}
float psDepthFix(V i) : SV_Depth { return depthGl.Load(int3(int2(i.pos.xy), 0)); }
float4 psProbe(V i) : SV_Target { return finalImage.Load(int3(size.zw, 0)); } // debug readback, GL pixel coords
// Entity albedo bake (BakeEntity): colour from the game's entity pixel shader, alpha 1 where it drew (its depth
// was written) and 0 where it discarded.
Texture2D<float4> bakeColor : register(t14);
Texture2D<float> bakeDepth : register(t15);
float4 psBakeFinal(V i) : SV_Target
{
    int3 p = int3(i.pos.xy, 0);
    return float4(bakeColor.Load(p).rgb, bakeDepth.Load(p) < 1 ? 1 : 0);
}
)";

        // ---- small math (column-major, m[col * 4 + row]) --------------------------------------------------------
        void Identity(float* m) { for (int i = 0; i < 16; ++i) m[i] = (i % 5 == 0) ? 1.f : 0.f; }
        void Mul(const float* a, const float* b, float* out)
        {
            float r[16];
            for (int c = 0; c < 4; ++c)
                for (int rr = 0; rr < 4; ++rr)
                {
                    float s = 0;
                    for (int k = 0; k < 4; ++k) s += a[k * 4 + rr] * b[c * 4 + k];
                    r[c * 4 + rr] = s;
                }
            memcpy(out, r, sizeof r);
        }
        bool Inverse(const float* m, float* out)
        {
            float inv[16];
            inv[0] = m[5] * m[10] * m[15] - m[5] * m[11] * m[14] - m[9] * m[6] * m[15] + m[9] * m[7] * m[14] + m[13] * m[6] * m[11] - m[13] * m[7] * m[10];
            inv[4] = -m[4] * m[10] * m[15] + m[4] * m[11] * m[14] + m[8] * m[6] * m[15] - m[8] * m[7] * m[14] - m[12] * m[6] * m[11] + m[12] * m[7] * m[10];
            inv[8] = m[4] * m[9] * m[15] - m[4] * m[11] * m[13] - m[8] * m[5] * m[15] + m[8] * m[7] * m[13] + m[12] * m[5] * m[11] - m[12] * m[7] * m[9];
            inv[12] = -m[4] * m[9] * m[14] + m[4] * m[10] * m[13] + m[8] * m[5] * m[14] - m[8] * m[6] * m[13] - m[12] * m[5] * m[10] + m[12] * m[6] * m[9];
            inv[1] = -m[1] * m[10] * m[15] + m[1] * m[11] * m[14] + m[9] * m[2] * m[15] - m[9] * m[3] * m[14] - m[13] * m[2] * m[11] + m[13] * m[3] * m[10];
            inv[5] = m[0] * m[10] * m[15] - m[0] * m[11] * m[14] - m[8] * m[2] * m[15] + m[8] * m[3] * m[14] + m[12] * m[2] * m[11] - m[12] * m[3] * m[10];
            inv[9] = -m[0] * m[9] * m[15] + m[0] * m[11] * m[13] + m[8] * m[1] * m[15] - m[8] * m[3] * m[13] - m[12] * m[1] * m[11] + m[12] * m[3] * m[9];
            inv[13] = m[0] * m[9] * m[14] - m[0] * m[10] * m[13] - m[8] * m[1] * m[14] + m[8] * m[2] * m[13] + m[12] * m[1] * m[10] - m[12] * m[2] * m[9];
            inv[2] = m[1] * m[6] * m[15] - m[1] * m[7] * m[14] - m[5] * m[2] * m[15] + m[5] * m[3] * m[14] + m[13] * m[2] * m[7] - m[13] * m[3] * m[6];
            inv[6] = -m[0] * m[6] * m[15] + m[0] * m[7] * m[14] + m[4] * m[2] * m[15] - m[4] * m[3] * m[14] - m[12] * m[2] * m[7] + m[12] * m[3] * m[6];
            inv[10] = m[0] * m[5] * m[15] - m[0] * m[7] * m[13] - m[4] * m[1] * m[15] + m[4] * m[3] * m[13] + m[12] * m[1] * m[7] - m[12] * m[3] * m[5];
            inv[14] = -m[0] * m[5] * m[14] + m[0] * m[6] * m[13] + m[4] * m[1] * m[14] - m[4] * m[2] * m[13] - m[12] * m[1] * m[6] + m[12] * m[2] * m[5];
            inv[3] = -m[1] * m[6] * m[11] + m[1] * m[7] * m[10] + m[5] * m[2] * m[11] - m[5] * m[3] * m[10] - m[9] * m[2] * m[7] + m[9] * m[3] * m[6];
            inv[7] = m[0] * m[6] * m[11] - m[0] * m[7] * m[10] - m[4] * m[2] * m[11] + m[4] * m[3] * m[10] + m[8] * m[2] * m[7] - m[8] * m[3] * m[6];
            inv[11] = -m[0] * m[5] * m[11] + m[0] * m[7] * m[9] + m[4] * m[1] * m[11] - m[4] * m[3] * m[9] - m[8] * m[1] * m[7] + m[8] * m[3] * m[5];
            inv[15] = m[0] * m[5] * m[10] - m[0] * m[6] * m[9] - m[4] * m[1] * m[10] + m[4] * m[2] * m[9] + m[8] * m[1] * m[6] - m[8] * m[2] * m[5];
            float det = m[0] * inv[0] + m[1] * inv[4] + m[2] * inv[8] + m[3] * inv[12];
            if (std::fabs(det) < 1e-12f) return false;
            for (int i = 0; i < 16; ++i) out[i] = inv[i] / det;
            return true;
        }
        void Transform(const float* m, const float* v, float* out) // xyzw
        {
            for (int r = 0; r < 4; ++r) out[r] = m[r] * v[0] + m[4 + r] * v[1] + m[8 + r] * v[2] + m[12 + r] * v[3];
        }

        // ---- uniforms -----------------------------------------------------------------------------------------
        // The pack's block.properties id for water (mc_Entity of water quads); 32000 = Iris / Complementary's when
        // the pack lists none.
        float WaterId();
        float s_heldRenderedId = 0.f; // currentRenderedItemId for the hand pass
        struct Value { float v[32] = {}; int n = 1; };
        std::unordered_map<std::string, Value> s_values;

        void SetF(const std::string& name, std::initializer_list<float> vals)
        {
            Value& v = s_values[name];
            v.n = 0;
            for (float f : vals) v.v[v.n++] = f;
        }
        void SetM(const std::string& name, const float* m, int n = 16)
        {
            Value& v = s_values[name];
            memcpy(v.v, m, n * sizeof(float));
            v.n = n;
        }

        // Packs one uniform into a std140 cbuffer image.
        void WriteMember(std::vector<uint8_t>& data, const UniformMember& m, const Value& val)
        {
            auto put = [&](uint32_t off, float f) {
                if (off + 4 > data.size()) return;
                if (m.base == 'f') memcpy(&data[off], &f, 4);
                else
                {
                    int32_t i = (int32_t)std::lround(f);
                    if (m.base == 'b') i = f != 0.f;
                    memcpy(&data[off], &i, 4);
                }
            };
            if (m.columns > 1) // matrix: source is column-major 4x4 (or 3x3 packed as 9)
            {
                const int srcRows = val.n == 9 ? 3 : 4;
                const int elements = m.arraySize ? (int)m.arraySize : 1;
                for (int e = 0; e < elements; ++e)
                    for (uint32_t c = 0; c < m.columns; ++c)
                        for (uint32_t r = 0; r < m.vecsize; ++r)
                            put(m.offset + e * m.arrayStride + c * m.matrixStride + r * 4,
                                val.n >= (e + 1) * 16 ? val.v[e * 16 + c * srcRows + r] : e == 0 ? val.v[c * srcRows + r] : (c == r ? 1.f : 0.f));
                return;
            }
            for (uint32_t i = 0; i < m.vecsize && (int)i < std::max(val.n, 1); ++i) put(m.offset + i * 4, val.v[i]);
        }

        // Stable ids for BIOME_* / CAT_* names (the values only need to be distinct and match the biome uniforms).
        int BiomeId(const std::string& name) { return 1000 + (int)(Fnv(name) % 1000000); }

        bool Lookup(const std::string& name, double& out)
        {
            size_t dot = name.find('.');
            const std::string base = dot == std::string::npos ? name : name.substr(0, dot);
            auto it = s_values.find(base);
            if (it == s_values.end())
            {
                // Iris constants for the biome uniforms: BIOME_<name> / CAT_<name> ids, PPT_* precipitation.
                if (base == "PPT_NONE" || base == "PPT_RAIN" || base == "PPT_SNOW")
                    return out = base == "PPT_NONE" ? 0 : base == "PPT_RAIN" ? 1 : 2, true;
                if (base.rfind("BIOME_", 0) == 0 || base.rfind("CAT_", 0) == 0)
                    return out = BiomeId(base), true;
                return false;
            }
            int idx = 0;
            if (dot != std::string::npos)
            {
                char c = name[dot + 1];
                idx = c == 'x' || c == 'r' || c == 's' ? 0 : c == 'y' || c == 'g' || c == 't' ? 1 : c == 'z' || c == 'b' || c == 'p' ? 2 : 3;
            }
            out = it->second.v[std::min(idx, 15)];
            return true;
        }

        // Full-screen pass matrices (Iris: modelview identity, projection ortho(0,1,0,1,-1,1)).
        void SetFullscreenMatrices()
        {
            float ortho[16] = {2, 0, 0, 0, 0, 2, 0, 0, 0, 0, -1, 0, -1, -1, 0, 1};
            float ident[16];
            Identity(ident);
            SetM("iris_ModelViewMatrix", ident), SetM("iris_ModelViewMatrixInverse", ident);
            SetM("iris_ProjectionMatrix", ortho), SetM("iris_ModelViewProjectionMatrix", ortho);
            float orthoInv[16];
            Inverse(ortho, orthoInv);
            SetM("iris_ProjectionMatrixInverse", orthoInv);
            SetM("iris_TextureMatrix", ident);
            float n3[9] = {1, 0, 0, 0, 1, 0, 0, 0, 1};
            SetM("iris_NormalMatrix", n3, 9);
            SetM("modelViewMatrix", ident), SetM("projectionMatrix", ortho), SetM("textureMatrix", ident);
            SetM("normalMatrix", n3, 9);
            SetF("iris_alphaTestRef", {0.f});
        }

        // Shadow pass matrices: the light's view (positions relative to the camera) and its ortho projection.
        // Texture matrix 1 turns the game's lightmap (unorm, 240/256 = full) into Java's (light*16 + 8) / 256.
        void SetShadowMatrices()
        {
            float* smv = s_values["shadowModelView"].v;
            float* sp = s_values["shadowProjection"].v;
            float mvp[16], smvInv[16], spInv[16];
            Mul(sp, smv, mvp);
            Inverse(smv, smvInv), Inverse(sp, spInv);
            SetM("iris_ModelViewMatrix", smv), SetM("iris_ModelViewMatrixInverse", smvInv);
            SetM("iris_ProjectionMatrix", sp), SetM("iris_ProjectionMatrixInverse", spInv);
            SetM("iris_ModelViewProjectionMatrix", mvp);
            SetM("modelViewMatrix", smv), SetM("projectionMatrix", sp);
            float tm[32];
            Identity(tm), Identity(tm + 16);
            tm[16 + 12] = tm[16 + 13] = 1.f / 32.f;
            SetM("iris_TextureMatrix", tm, 32);
            SetM("textureMatrix", tm);
            float n3[9] = {smv[0], smv[1], smv[2], smv[4], smv[5], smv[6], smv[8], smv[9], smv[10]};
            SetM("iris_NormalMatrix", n3, 9), SetM("normalMatrix", n3, 9);
            SetF("iris_alphaTestRef", {0.1f});
        }

        // A pack constant as compiled (active #if branch: the shadow program, then the passes), else the
        // config's first textual match.
        float PackConst(const Config& cfg, const char* name, float def)
        {
            if (s_active)
            {
                if (s_active->shadow)
                    for (const Program* p : {&s_active->shadow->vs, &s_active->shadow->ps})
                        if (auto it = p->constants.find(name); it != p->constants.end()) return (float)std::atof(it->second.c_str());
                for (const PassSource& p : s_active->passes)
                    if (auto it = p.ps.constants.find(name); it != p.ps.constants.end()) return (float)std::atof(it->second.c_str());
            }
            return cfg.ConstFloat(name, def);
        }

        void ComputeUniforms(const Frame& f, const Config& cfg)
        {
            const float dt = std::clamp(f.frameTime, 0.0001f, 0.25f);
            s_clock += dt;
            ++s_frameCounter;

            // Camera: rotation-only modelview, camera at the origin (Iris convention), GL projection rebuilt from
            // the game's D3D one (same depth values: GL window depth == D3D 0..1 depth for the same near/far).
            float mv[16];
            Identity(mv);
            for (int c = 0; c < 3; ++c)
                for (int r = 0; r < 3; ++r) mv[c * 4 + r] = f.view[c * 4 + r];
            const float* p = f.proj;
            float a = -p[10], b = p[14];
            if (std::fabs(p[11] - 1.f) < 1e-3f) a = p[10], b = p[14];
            float n = a != 0.f ? -b / a : 0.05f;
            if (!(n > 0.f && n < 10.f)) n = 0.05f;
            // The game's world projection has no far plane (depth = 1 - near / distance). Packs need one (they
            // unproject depth 1 for the sky), so they get Java's: 4 x the render distance; the game's depths are
            // converted into it when imported (ToPack: a plain scale) so everything stays consistent. `far` (what
            // packs fade and fog by) is the render distance.
            const bool infinite = std::fabs(a - 1.f) < 1e-4f;
            {
                static float logged = -1.f;
                if (logged != f.renderDistance) Log("shaderpack: projection near %.4f %s, render distance %.1f", n, infinite ? "infinite" : "finite", logged = f.renderDistance);
            }
            float zFar = !infinite ? a * n / (a - 1.f) : f.renderDistance > 0.f ? f.renderDistance : 256.f;
            if (!(zFar > n + 1.f)) zFar = 256.f;
            const float planeFar = infinite ? std::max(zFar * 4.f, 512.f) : zFar;
            s_depthScale = infinite ? planeFar / (planeFar - n) : 0.f;
            float proj[16] = {};
            proj[0] = p[0], proj[5] = p[5], proj[8] = p[8], proj[9] = p[9];
            proj[11] = -1.f;
            proj[10] = -(planeFar + n) / (planeFar - n), proj[14] = -2.f * planeFar * n / (planeFar - n);
            float mvInv[16], projInv[16];
            Inverse(mv, mvInv);
            Inverse(proj, projInv);
            if (!s_havePrev)
            {
                memcpy(s_prevView, mv, sizeof mv), memcpy(s_prevProj, proj, sizeof proj);
                memcpy(s_prevPos, f.viewPos, sizeof s_prevPos);
                s_havePrev = true;
            }
            SetM("gbufferModelView", mv), SetM("gbufferModelViewInverse", mvInv);
            SetM("gbufferProjection", proj), SetM("gbufferProjectionInverse", projInv);
            SetM("gbufferPreviousModelView", s_prevView), SetM("gbufferPreviousProjection", s_prevProj);
            SetF("cameraPosition", {(float)f.viewPos[0], (float)f.viewPos[1], (float)f.viewPos[2]});
            SetF("previousCameraPosition", {(float)s_prevPos[0], (float)s_prevPos[1], (float)s_prevPos[2]});
            for (int i = 0; i < 3; ++i)
            {
                double fl = std::floor(f.viewPos[i]);
                s_values["cameraPositionInt"].v[i] = (float)fl;
                s_values["cameraPositionFract"].v[i] = (float)(f.viewPos[i] - fl);
                s_values["previousCameraPositionInt"].v[i] = (float)std::floor(s_prevPos[i]);
                s_values["previousCameraPositionFract"].v[i] = (float)(s_prevPos[i] - std::floor(s_prevPos[i]));
            }
            s_values["cameraPositionInt"].n = s_values["cameraPositionFract"].n = 3;
            s_values["previousCameraPositionInt"].n = s_values["previousCameraPositionFract"].n = 3;
            SetF("eyeAltitude", {(float)f.viewPos[1]});
            SetF("near", {n}), SetF("far", {zFar});
            {
                // Iris' fog uniforms with Java's terrain fog range: start = distance - clamp(distance / 10, 4, 64), end =
                // distance (blocks); in water -8 .. 96, in lava 0.25 .. 1. Sildur's fogs everything when they are missing (0).
                const float rd = zFar, start = f.eyeIn == 1 ? -8.f : f.eyeIn == 2 ? 0.25f : rd - std::clamp(rd / 10.f, 4.f, 64.f);
                const float end = f.eyeIn == 1 ? 96.f : f.eyeIn == 2 ? 1.f : rd;
                SetF("fogStart", {start}), SetF("fogEnd", {end}), SetF("fogDensity", {1.f});
                SetF("fogMode", {9729.f}), SetF("fogShape", {0.f}); // GL_LINEAR, sphere
            }
            SetF("viewWidth", {(float)s_w}), SetF("viewHeight", {(float)s_h}), SetF("aspectRatio", {(float)s_w / std::max(1u, s_h)});

            // Time and celestial bodies (Java's celestial angle; sunPathRotation tilts the path).
            const int time = std::max(0, f.worldTime);
            const int dayTime = time % 24000;
            const float t = (dayTime + std::clamp(f.worldTimePartial, 0.f, 1.f)) / 24000.f - 0.25f;
            float fr = t - std::floor(t);
            const float celestial = fr + ((1.f - (std::cos(fr * 3.14159265f) + 1.f) / 2.f) - fr) / 3.f;
            const float sunAngle = celestial < 0.75f ? celestial + 0.25f : celestial - 0.75f;
            const float ang = celestial * 6.2831853f, tilt = PackConst(cfg, "sunPathRotation", 0.f) * 3.14159265f / 180.f;
            const float sunWorld[4] = {-100.f * std::sin(ang), 100.f * std::cos(ang) * std::cos(tilt), -100.f * std::cos(ang) * std::sin(tilt), 0.f};
            const float moonWorld[4] = {-sunWorld[0], -sunWorld[1], -sunWorld[2], 0.f};
            const float upWorld[4] = {0.f, 100.f, 0.f, 0.f};
            float sun[4], moon[4], up[4];
            Transform(mv, sunWorld, sun), Transform(mv, moonWorld, moon), Transform(mv, upWorld, up);
            SetF("sunPosition", {sun[0], sun[1], sun[2]}), SetF("moonPosition", {moon[0], moon[1], moon[2]});
            SetF("upPosition", {up[0], up[1], up[2]});
            const bool day = sunAngle < 0.5f;
            SetF("shadowLightPosition", {day ? sun[0] : moon[0], day ? sun[1] : moon[1], day ? sun[2] : moon[2]});
            SetF("sunAngle", {sunAngle}), SetF("shadowAngle", {std::fmod(sunAngle, 0.5f)});

            // Shadow camera, built like Iris (TODO-VERIFY against Iris ShadowMatrices): translate(0,0,-100),
            // rotateX(90), rotateZ(-shadowAngle*360), rotateX(sunPathRotation), then snapped to the shadow
            // interval grid; ortho(+-shadowDistance, near 0.05, far 256). Stage 1 has no shadow map (the shadow
            // textures read "fully lit"), but packs still project positions with these.
            {
                auto rotX = [](float a, float* m) { Identity(m); m[5] = std::cos(a), m[6] = std::sin(a), m[9] = -std::sin(a), m[10] = std::cos(a); };
                auto rotZ = [](float a, float* m) { Identity(m); m[0] = std::cos(a), m[1] = std::sin(a), m[4] = -std::sin(a), m[5] = std::cos(a); };
                auto trans = [](float x, float y, float z, float* m) { Identity(m); m[12] = x, m[13] = y, m[14] = z; };
                // Iris: shadowAngle is in sunAngle terms (0 = sunrise); the rotation uses the celestial angle
                // (0 = noon), so noon looks straight down.
                const float deg = 3.14159265f / 180.f, shadowAngle = std::fmod(sunAngle, 0.5f);
                const float skyAngle = shadowAngle < 0.25f ? shadowAngle + 0.75f : shadowAngle - 0.25f;
                float smv[16], tmp[16];
                trans(0, 0, -100, smv);
                rotX(90 * deg, tmp), Mul(smv, tmp, smv);
                rotZ(skyAngle * -360 * deg, tmp), Mul(smv, tmp, smv);
                rotX(PackConst(cfg, "sunPathRotation", 0.f) * deg, tmp), Mul(smv, tmp, smv);
                const float interval = std::max(0.f, PackConst(cfg, "shadowIntervalSize", 2.f));
                if (interval > 0)
                {
                    float off[3];
                    for (int i = 0; i < 3; ++i)
                    {
                        off[i] = (float)std::fmod(f.viewPos[i], (double)interval);
                        if (off[i] > interval / 2) off[i] -= interval;
                        else if (off[i] < -interval / 2) off[i] += interval;
                    }
                    trans(off[0], off[1], off[2], tmp), Mul(smv, tmp, smv);
                }
                const float half = PackConst(cfg, "shadowDistance", 160.f), sn = 0.05f, sf = 256.f;
                float sp[16] = {};
                sp[0] = sp[5] = 1.f / half, sp[10] = 2.f / (sn - sf), sp[14] = -(sf + sn) / (sf - sn), sp[15] = 1;
                float smvInv[16], spInv[16];
                Inverse(smv, smvInv), Inverse(sp, spInv);
                SetM("shadowModelView", smv), SetM("shadowModelViewInverse", smvInv);
                SetM("shadowProjection", sp), SetM("shadowProjectionInverse", spInv);
            }
            SetF("worldTime", {(float)dayTime}), SetF("worldDay", {(float)(time / 24000)}), SetF("moonPhase", {(float)((time / 24000) % 8)});
            SetF("frameTimeCounter", {(float)std::fmod(s_clock, 3600.0)}), SetF("frameTime", {dt});
            SetF("frameCounter", {(float)(s_frameCounter % 720720)});

            // Weather and environment.
            s_wetness += (f.rain - s_wetness) * (1.f - std::exp(-dt / 30.f));
#ifdef CLAWZ_PACKTEST
            if (const char* wet = getenv("PACK_WETNESS")) s_wetness = std::clamp(float(atof(wet)), 0.f, 1.f);
#endif
            SetF("rainStrength", {f.rain}), SetF("wetness", {s_wetness}), SetF("thunderStrength", {f.thunder});
            {
                static float loggedRain = -1.f;
                if (std::fabs(f.rain - loggedRain) > 0.25f || (f.rain != loggedRain && (f.rain == 0.f || f.rain == 1.f)))
                    Log("shaderpack: rain %.2f thunder %.2f wetness %.2f", loggedRain = f.rain, f.thunder, s_wetness);
            }
            SetF("isEyeInWater", {(float)f.eyeIn}), s_eyeIn = f.eyeIn;
            {
                // Iris: heldItemId = the item's item.properties id (the empty hand is "air"), heldBlockLightValue = the
                // held block's light emission; currentRenderedItemId is the item drawn right now (the hand pass sets
                // it; block items without an item id use their block.properties id).
                const auto& items = s_active->cfg.itemIds;
                auto itemId = [&](const char* name) -> int {
                    auto it = items.find(*name ? name : "air");
                    return it != items.end() ? it->second : 0;
                };
                const int held = itemId(f.heldItem);
                int rendered = held;
                if (!rendered && f.heldBlock[0])
                    if (auto it = s_active->cfg.blockIds.find(f.heldBlock); it != s_active->cfg.blockIds.end()) rendered = it->second;
                s_heldRenderedId = (float)rendered;
                SetF("heldItemId", {(float)held}), SetF("heldBlockLightValue", {f.heldLight});
                SetF("heldItemId2", {(float)itemId("")}), SetF("heldBlockLightValue2", {0.f});
                SetF("currentRenderedItemId", {0.f});
            }
            {
                // Iris: eyeBrightness = light levels at the eye x 16, eyeBrightnessSmooth eases toward it with
                // a half-life of eyeBrightnessHalfLife deciseconds (default 10 = 1 s), up and down alike.
                static float s_smooth[2];
                static bool s_started = false;
                const float target[2] = {std::clamp(f.eyeLight[0], 0.f, 15.f) * 16.f, std::clamp(f.eyeLight[1], 0.f, 15.f) * 16.f};
                const float k = s_started ? 1.f - std::exp2(-std::clamp(f.frameTime, 0.f, 1.f)) : 1.f;
                for (int i = 0; i < 2; ++i) s_smooth[i] += (target[i] - s_smooth[i]) * k;
                s_started = true;
                SetF("eyeBrightness", {std::floor(target[0]), std::floor(target[1])});
                SetF("eyeBrightnessSmooth", {s_smooth[0], s_smooth[1]});
            }
            // Water colour for the camera passes: tint x Bedrock water texture mean = Java's gl_Color, for packs that
            // colour water from gl_Color alone (Complementary family, known by its WATERCOLOR_MODE option). Packs that
            // multiply the texture in (BSL) keep the raw tint: with both, BSL's swamp water went deep blue.
            // Sildur's: gl_Color alone unless its "watertex" option (vanilla water texture) is on.
            const auto wtex = s_active ? s_active->cfg.options.find("watertex") : decltype(s_active->cfg.options.end()){};
            const bool colorOnly = s_active && (s_active->cfg.options.count("WATERCOLOR_MODE") || (wtex != s_active->cfg.options.end() && wtex->second.value != "true"));
            if (colorOnly) SetF("iris_waterTint", {0.443f, 0.510f, 0.992f});
            else SetF("iris_waterTint", {1.f, 1.f, 1.f});
            s_values["_waterTintCamera"] = s_values["iris_waterTint"];
            SetF("skyColor", {f.skyColor[0], f.skyColor[1], f.skyColor[2]}), SetF("fogColor", {f.fogColor[0], f.fogColor[1], f.fogColor[2]});
            SetF("screenBrightness", {1.f}), SetF("nightVision", {0.f}), SetF("blindness", {0.f}), SetF("darknessFactor", {0.f});
            SetF("centerDepthSmooth", {1.f}), SetF("playerMood", {0.f}), SetF("currentPlayerHealth", {1.f}), SetF("maxPlayerHealth", {20.f});
            SetF("atlasSize", {1024.f, 1024.f});
            // Biome: the game's (Shaders module), else a guess by dimension.
            const std::string biome = "BIOME_" + (!f.biome.empty() ? f.biome : f.dimension == 1 ? "NETHER_WASTES" : f.dimension == 2 ? "THE_END" : "PLAINS");
            const std::string category = "CAT_" + (!f.category.empty() ? f.category : f.dimension == 1 ? "NETHER" : f.dimension == 2 ? "THE_END" : "PLAINS");
            const int precipitation = f.precipitation >= 0 ? f.precipitation : f.dimension == 0 ? 1 : 0;
            SetF("biome", {(float)BiomeId(biome)}), SetF("biome_category", {(float)BiomeId(category)});
            SetF("biome_precipitation", {(float)precipitation});
            SetF("temperature", {f.temperature}), SetF("rainfall", {f.rainfall});
            SetF("renderDistance", {zFar / 16.f}), SetF("bedrockLevel", {0.f}), SetF("heightLimit", {256.f});
            SetF("cloudHeight", {192.f}); // Java's cloud altitude: the packs' own clouds are tuned for it
            SetF("eyePosition", {(float)f.viewPos[0], (float)f.viewPos[1], (float)f.viewPos[2]}), SetF("relativeEyePosition", {0.f, 0.f, 0.f});
            SetF("playerLookVector", {-mvInv[8], -mvInv[9], -mvInv[10]}); // view -Z in world space
            SetF("velocity", {0.f}), SetF("isElytraFlying", {0.f}), SetF("renderStage", {0.f});

            SetFullscreenMatrices();

            // Custom uniforms / variables in file order.
            ExprContext ctx;
            ctx.lookup = Lookup;
            ctx.smooth = [dt](int id, double x, double up, double down) {
                auto it = s_smooth.find(id);
                if (it == s_smooth.end()) return s_smooth[id] = x;
                double tau = x > it->second ? up : down;
                if (tau <= 0) return it->second = x;
                it->second += (x - it->second) * (1.0 - std::exp(-dt / tau));
                return it->second;
            };
            for (const CustomUniform& u : cfg.customUniforms)
            {
                Value& v = s_values[u.name];
                if (u.type == "float" || u.type == "int" || u.type == "bool")
                {
                    double r = 0;
                    EvalExpr(u.expr, ctx, r);
                    v.v[0] = (float)r;
                    v.n = 1;
                }
                else // vecN(a, b, c)
                {
                    size_t open = u.expr.find('('), close = u.expr.rfind(')');
                    v.n = 0;
                    if (open == std::string::npos || close == std::string::npos) continue;
                    std::string inner = u.expr.substr(open + 1, close - open - 1);
                    int depth = 0;
                    size_t start = 0;
                    for (size_t i = 0; i <= inner.size(); ++i)
                    {
                        if (i < inner.size() && inner[i] == '(') ++depth;
                        else if (i < inner.size() && inner[i] == ')') --depth;
                        else if (i == inner.size() || (inner[i] == ',' && depth == 0))
                        {
                            double r = 0;
                            EvalExpr(inner.substr(start, i - start), ctx, r);
                            if (v.n < 4) v.v[v.n++] = (float)r;
                            start = i + 1;
                        }
                    }
                }
            }

            memcpy(s_prevView, mv, sizeof mv), memcpy(s_prevProj, proj, sizeof proj);
            memcpy(s_prevPos, f.viewPos, sizeof s_prevPos);
            // The inverse projection / rotation for the normal rebuild pass (row-major for HLSL mul(M, v)).
            SetM("_helperProjInv", projInv);
            SetM("_helperViewInv", mvInv);
        }

        // ---- GPU setup ----------------------------------------------------------------------------------------
        DXGI_FORMAT GlFormat(const std::string& f)
        {
            static const std::map<std::string, DXGI_FORMAT> m = {
                {"R8", DXGI_FORMAT_R8_UNORM}, {"RG8", DXGI_FORMAT_R8G8_UNORM}, {"RGB8", DXGI_FORMAT_R8G8B8A8_UNORM},
                {"RGBA8", DXGI_FORMAT_R8G8B8A8_UNORM}, {"R8_SNORM", DXGI_FORMAT_R8_SNORM}, {"RG8_SNORM", DXGI_FORMAT_R8G8_SNORM},
                {"RGB8_SNORM", DXGI_FORMAT_R8G8B8A8_SNORM}, {"RGBA8_SNORM", DXGI_FORMAT_R8G8B8A8_SNORM},
                {"R16", DXGI_FORMAT_R16_UNORM}, {"RG16", DXGI_FORMAT_R16G16_UNORM}, {"RGB16", DXGI_FORMAT_R16G16B16A16_UNORM},
                {"RGBA16", DXGI_FORMAT_R16G16B16A16_UNORM}, {"R16_SNORM", DXGI_FORMAT_R16_SNORM}, {"RGBA16_SNORM", DXGI_FORMAT_R16G16B16A16_SNORM},
                {"R16F", DXGI_FORMAT_R16_FLOAT}, {"RG16F", DXGI_FORMAT_R16G16_FLOAT}, {"RGB16F", DXGI_FORMAT_R16G16B16A16_FLOAT},
                {"RGBA16F", DXGI_FORMAT_R16G16B16A16_FLOAT}, {"R32F", DXGI_FORMAT_R32_FLOAT}, {"RG32F", DXGI_FORMAT_R32G32_FLOAT},
                {"RGB32F", DXGI_FORMAT_R32G32B32A32_FLOAT}, {"RGBA32F", DXGI_FORMAT_R32G32B32A32_FLOAT},
                {"R11F_G11F_B10F", DXGI_FORMAT_R11G11B10_FLOAT}, {"RGB10_A2", DXGI_FORMAT_R10G10B10A2_UNORM},
                {"RGB9_E5", DXGI_FORMAT_R16G16B16A16_FLOAT}, {"R32I", DXGI_FORMAT_R32_SINT}, {"R32UI", DXGI_FORMAT_R32_UINT},
            };
            auto it = m.find(f);
            return it == m.end() ? DXGI_FORMAT_R8G8B8A8_UNORM : it->second;
        }

        bool MakeTex(ID3D11Device* dev, UINT w, UINT h, DXGI_FORMAT fmt, bool rt, bool mip, ID3D11Texture2D** tex, ID3D11ShaderResourceView** srv,
                     ID3D11RenderTargetView** rtv, const void* init = nullptr, UINT pitch = 0)
        {
            D3D11_TEXTURE2D_DESC d{};
            d.Width = w, d.Height = h, d.MipLevels = mip ? 0 : 1, d.ArraySize = 1, d.Format = fmt, d.SampleDesc.Count = 1;
            d.Usage = D3D11_USAGE_DEFAULT, d.BindFlags = D3D11_BIND_SHADER_RESOURCE | (rt || mip ? D3D11_BIND_RENDER_TARGET : 0);
            d.MiscFlags = mip ? D3D11_RESOURCE_MISC_GENERATE_MIPS : 0;
            D3D11_SUBRESOURCE_DATA sd{init, pitch, 0};
            if (FAILED(dev->CreateTexture2D(&d, init && !mip ? &sd : nullptr, tex))) return false;
            if (init && mip)
            {
                ID3D11DeviceContext* ctx = nullptr;
                dev->GetImmediateContext(&ctx);
                ctx->UpdateSubresource(*tex, 0, nullptr, init, pitch, 0);
                ctx->Release();
            }
            if ((srv && FAILED(dev->CreateShaderResourceView(*tex, nullptr, srv))) ||
                (rtv && FAILED(dev->CreateRenderTargetView(*tex, nullptr, rtv))))
            {
                if (srv) SafeRelease(*srv);
                SafeRelease(*tex);
                return false;
            }
            return true;
        }

        bool DecodeImage(const std::string& bytes, std::vector<uint8_t>& rgba, UINT& w, UINT& h)
        {
            IWICImagingFactory* f = nullptr;
            if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&f)))) return false;
            bool ok = false;
            IWICStream* st = nullptr;
            IWICBitmapDecoder* dec = nullptr;
            IWICBitmapFrameDecode* fr = nullptr;
            IWICFormatConverter* conv = nullptr;
            if (SUCCEEDED(f->CreateStream(&st)) && SUCCEEDED(st->InitializeFromMemory((BYTE*)bytes.data(), (DWORD)bytes.size())) &&
                SUCCEEDED(f->CreateDecoderFromStream(st, nullptr, WICDecodeMetadataCacheOnLoad, &dec)) && SUCCEEDED(dec->GetFrame(0, &fr)) &&
                SUCCEEDED(f->CreateFormatConverter(&conv)) &&
                SUCCEEDED(conv->Initialize(fr, GUID_WICPixelFormat32bppRGBA, WICBitmapDitherTypeNone, nullptr, 0, WICBitmapPaletteTypeCustom)) &&
                SUCCEEDED(conv->GetSize(&w, &h)))
            {
                rgba.resize((size_t)w * h * 4);
                ok = SUCCEEDED(conv->CopyPixels(nullptr, w * 4, (UINT)rgba.size(), rgba.data()));
            }
            SafeRelease(conv), SafeRelease(fr), SafeRelease(dec), SafeRelease(st), SafeRelease(f);
            return ok;
        }

        void ReleaseTargets()
        {
            s_havePrev = false; // temporal history targets are being discarded
            for (auto& [i, t] : s_targets) t.Release();
            s_targets.clear();
            SafeRelease(s_depthRtv), SafeRelease(s_depthSrv), SafeRelease(s_depthTex);
            SafeRelease(s_forwardDsv), SafeRelease(s_forwardDepth);
            SafeRelease(s_rainRtv), SafeRelease(s_rainSrv), SafeRelease(s_rainTex);
            SafeRelease(s_partRtv), SafeRelease(s_partSrv), SafeRelease(s_partTex);
            SafeRelease(s_finalRtv), SafeRelease(s_finalSrv), SafeRelease(s_finalTex);
            SafeRelease(s_sceneSrv), SafeRelease(s_sceneTex);
            SafeRelease(s_stencilDsv), SafeRelease(s_stencilTex);
            s_terrain.ReleaseTargets();
            s_farWater.Release();
            SafeRelease(s_depth1Rtv), SafeRelease(s_depth1Srv), SafeRelease(s_depth1Tex);
            s_depth1Valid = false;
            SafeRelease(s_terrainGameRtv), SafeRelease(s_terrainGameSrv), SafeRelease(s_terrainGameTex);
            for (int k = 0; k < 2; ++k) SafeRelease(s_mergeRtv[k]), SafeRelease(s_mergeSrv[k]), SafeRelease(s_mergeTex[k]);
            s_terrainGameValid = false;
            s_w = s_h = 0;
        }

        void ReleasePasses()
        {
            for (GpuPass& p : s_passes) p.Release();
            s_passes.clear();
            s_shadow.Release();
            s_terrain.Release();
            TrimBakes(true);
            s_bake.Release();
            for (auto& [k, v] : s_opaqueAtlas) SafeRelease(v.second), SafeRelease(v.first), k->Release();
            s_opaqueAtlas.clear();
            for (auto& [k, v] : s_images) SafeRelease(v.second), SafeRelease(v.first);
            s_images.clear();
            for (auto& [k, v] : s_custom) v.Release();
            s_timer.Release(), s_timing = false;
            s_lastGpuMs = 0;
            s_perfSummary.clear();
            s_custom.clear();
            s_customBuilt = false, s_compFailed = false;
            SafeRelease(s_compCs), SafeRelease(s_compCb);
            ReleaseTargets();
            s_active.reset();
        }

        // Creates the shaders of a set that don't exist yet, about 1 ms worth per frame. True once the driver had time for them.
        bool Prepare(ID3D11Device* dev, Compiled& set)
        {
            LARGE_INTEGER frequency, start, now;
            QueryPerformanceFrequency(&frequency), QueryPerformanceCounter(&start);
            bool all = true;
            auto make = [&](const Program& p, const std::string& dxbc) {
                if (auto it = s_shaders.find(ShaderKey(dxbc)); it != s_shaders.end()) return void(it->second.lastUsed = ChunkCapture::Frame());
                QueryPerformanceCounter(&now);
                if (!all || (now.QuadPart - start.QuadPart) * 1000 > frequency.QuadPart) return void(all = false);
                if (ID3D11DeviceChild* s = GetShader(dev, p.stage, dxbc)) s->Release();
            };
            for (const PassSource* p : AllPasses(set)) make(p->vs, p->vsBlob), make(p->ps, p->psBlob);
            if (set.hasComp) make(set.comp, set.compBlob);
            while (s_shaders.size() > 160)
            {
                auto oldest = std::min_element(s_shaders.begin(), s_shaders.end(), [](const auto& a, const auto& b) { return a.second.lastUsed < b.second.lastUsed; });
                SafeRelease(oldest->second.object);
                s_shaders.erase(oldest);
            }
            return all && GetTickCount64() - s_shaderMade >= 1000;
        }

        bool CreateCommon(ID3D11Device* dev)
        {
            if (s_blitVs) return true;
            auto compile = [&](const char* entry, const char* target, bool ms, ID3DBlob** out, const char* define = "MS") {
                SafeRelease(*out); // the previous helper shader has consumed this bytecode
                D3D_SHADER_MACRO defs[] = {{define, "1"}, {nullptr, nullptr}};
                ID3DBlob* err = nullptr;
                HRESULT hr = D3DCompile(kHelper, strlen(kHelper), "packhelper", ms ? defs : nullptr, nullptr, entry, target, D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, out, &err);
                if (err) { Log("shaderpack: helper %s: %s", entry, (const char*)err->GetBufferPointer()); err->Release(); }
                return SUCCEEDED(hr);
            };
            ID3DBlob* b = nullptr;
            bool ok = compile("vsMain", "vs_5_0", false, &b) && SUCCEEDED(dev->CreateVertexShader(b->GetBufferPointer(), b->GetBufferSize(), nullptr, &s_blitVs));
            SafeRelease(b);
            for (int ms = 0; ms < 2 && ok; ++ms)
            {
                ok = compile("psImport", "ps_5_0", ms == 1, &b) && SUCCEEDED(dev->CreatePixelShader(b->GetBufferPointer(), b->GetBufferSize(), nullptr, &s_importPs[ms]));
                SafeRelease(b);
            }
            SafeRelease(b);
            ok = ok && compile("psExport", "ps_5_0", false, &b) && SUCCEEDED(dev->CreatePixelShader(b->GetBufferPointer(), b->GetBufferSize(), nullptr, &s_exportPs));
            SafeRelease(b);
            ok = ok && compile("psSkyMask", "ps_5_0", false, &b) && SUCCEEDED(dev->CreatePixelShader(b->GetBufferPointer(), b->GetBufferSize(), nullptr, &s_skyMaskPs));
            SafeRelease(b);
            ok = ok && compile("psProbe", "ps_5_0", false, &b) && SUCCEEDED(dev->CreatePixelShader(b->GetBufferPointer(), b->GetBufferSize(), nullptr, &s_probePs));
            ok = ok && compile("psOpaque", "ps_5_0", false, &b) && SUCCEEDED(dev->CreatePixelShader(b->GetBufferPointer(), b->GetBufferSize(), nullptr, &s_opaquePs));
            ok = ok && compile("psRestore", "ps_5_0", false, &b) && SUCCEEDED(dev->CreatePixelShader(b->GetBufferPointer(), b->GetBufferSize(), nullptr, &s_restorePs));
            ok = ok && compile("psRestore", "ps_5_0", true, &b, "MATERIAL") && SUCCEEDED(dev->CreatePixelShader(b->GetBufferPointer(), b->GetBufferSize(), nullptr, &s_restoreMaterialPs));
            ok = ok && compile("psPatch", "ps_5_0", false, &b) && SUCCEEDED(dev->CreatePixelShader(b->GetBufferPointer(), b->GetBufferSize(), nullptr, &s_patchPs));
            ok = ok && compile("psMerge", "ps_5_0", false, &b) && SUCCEEDED(dev->CreatePixelShader(b->GetBufferPointer(), b->GetBufferSize(), nullptr, &s_mergePs));
            ok = ok && compile("psMergeWater", "ps_5_0", false, &b) && SUCCEEDED(dev->CreatePixelShader(b->GetBufferPointer(), b->GetBufferSize(), nullptr, &s_mergeWaterPs));
            ok = ok && compile("psDepthFix", "ps_5_0", false, &b) && SUCCEEDED(dev->CreatePixelShader(b->GetBufferPointer(), b->GetBufferSize(), nullptr, &s_depthFixPs));
            ok = ok && compile("psWaterSky", "ps_5_0", false, &b) && SUCCEEDED(dev->CreatePixelShader(b->GetBufferPointer(), b->GetBufferSize(), nullptr, &s_waterSkyPs));
            ok = ok && compile("psRainData", "ps_5_0", false, &b) && SUCCEEDED(dev->CreatePixelShader(b->GetBufferPointer(), b->GetBufferSize(), nullptr, &s_rainDataPs));
            ok = ok && compile("psParticles", "ps_5_0", false, &b) && SUCCEEDED(dev->CreatePixelShader(b->GetBufferPointer(), b->GetBufferSize(), nullptr, &s_particlePs));
            ok = ok && compile("psBakeFinal", "ps_5_0", false, &b) && SUCCEEDED(dev->CreatePixelShader(b->GetBufferPointer(), b->GetBufferSize(), nullptr, &s_bakeFinalPs));
            for (int ms = 0; ok && ms < 2; ++ms)
                ok = compile("psNormals", "ps_5_0", ms == 1, &b) && SUCCEEDED(dev->CreatePixelShader(b->GetBufferPointer(), b->GetBufferSize(), nullptr, &s_normalPs[ms]));
            SafeRelease(b);
            for (int ms = 0; ms < 2 && ok; ++ms)
            {
                ok = compile("psForwardImport", "ps_5_0", ms == 1, &b) && SUCCEEDED(dev->CreatePixelShader(b->GetBufferPointer(), b->GetBufferSize(), nullptr, &s_forwardImportPs[ms]));
                SafeRelease(b);
            }
            if (!ok) return false;
            {
                D3D11_RASTERIZER_DESC rd{};
                rd.FillMode = D3D11_FILL_SOLID, rd.CullMode = D3D11_CULL_NONE, rd.DepthClipEnable = TRUE;
                D3D11_DEPTH_STENCIL_DESC dd{};
                dd.DepthEnable = TRUE, dd.DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ALL, dd.DepthFunc = D3D11_COMPARISON_LESS;
                if (FAILED(dev->CreateRasterizerState(&rd, &s_geoRaster)) || FAILED(dev->CreateDepthStencilState(&dd, &s_geoDepth))) return false;
                for (int k = 0; k < 3; ++k)
                {
                    D3D11_RASTERIZER_DESC cr = rd;
                    cr.CullMode = k == 0 ? D3D11_CULL_NONE : k == 1 ? D3D11_CULL_BACK : D3D11_CULL_FRONT;
                    if (FAILED(dev->CreateRasterizerState(&cr, &s_cullRaster[k]))) return false;
                }
                dd.DepthFunc = D3D11_COMPARISON_LESS_EQUAL;
                if (FAILED(dev->CreateDepthStencilState(&dd, &s_geoDepthLe))) return false;
                dd.DepthFunc = D3D11_COMPARISON_LESS;
                if (FAILED(dev->CreateDepthStencilState(&dd, &s_depthFixState))) return false;
                dd.DepthFunc = D3D11_COMPARISON_ALWAYS;
                if (FAILED(dev->CreateDepthStencilState(&dd, &s_depthAlways))) return false;
                // Iris default for translucent programs: alpha blending (colour), alpha accumulates.
                D3D11_BLEND_DESC bd{};
                auto& rt = bd.RenderTarget[0];
                rt.BlendEnable = TRUE, rt.SrcBlend = D3D11_BLEND_SRC_ALPHA, rt.DestBlend = D3D11_BLEND_INV_SRC_ALPHA, rt.BlendOp = D3D11_BLEND_OP_ADD;
                rt.SrcBlendAlpha = D3D11_BLEND_ONE, rt.DestBlendAlpha = D3D11_BLEND_INV_SRC_ALPHA, rt.BlendOpAlpha = D3D11_BLEND_OP_ADD;
                rt.RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
                if (FAILED(dev->CreateBlendState(&bd, &s_waterBlend))) return false;
            }

            // Full-screen quad for pack vertex shaders: 11 float4 attribute slots (locations 0..10).
            struct Vtx { float a[11][4]; };
            Vtx v[4] = {};
            const float corners[4][2] = {{0, 0}, {1, 0}, {0, 1}, {1, 1}};
            for (int i = 0; i < 4; ++i)
            {
                float x = corners[i][0], y = corners[i][1];
                float* s0 = v[i].a[0];
                s0[0] = x, s0[1] = y, s0[2] = 0, s0[3] = 1;               // iris_Vertex
                v[i].a[1][0] = x, v[i].a[1][1] = y, v[i].a[1][3] = 1;     // iris_MultiTexCoord0
                v[i].a[2][0] = 240, v[i].a[2][1] = 240, v[i].a[2][3] = 1; // lightmap
                for (int k = 0; k < 4; ++k) v[i].a[3][k] = 1;              // color
                v[i].a[4][2] = 1;                                          // normal
                v[i].a[5][0] = x, v[i].a[5][1] = y;                        // vaPosition
                for (int k = 0; k < 4; ++k) v[i].a[6][k] = 1;              // vaColor
                v[i].a[7][0] = x, v[i].a[7][1] = y;                        // vaUV0
                v[i].a[10][2] = 1;                                         // vaNormal
            }
            D3D11_BUFFER_DESC bd{sizeof v, D3D11_USAGE_IMMUTABLE, D3D11_BIND_VERTEX_BUFFER, 0, 0, 0};
            D3D11_SUBRESOURCE_DATA sd{v, 0, 0};
            if (FAILED(dev->CreateBuffer(&bd, &sd, &s_quad))) return false;
            D3D11_BUFFER_DESC cb{256, D3D11_USAGE_DYNAMIC, D3D11_BIND_CONSTANT_BUFFER, D3D11_CPU_ACCESS_WRITE, 0, 0};
            if (FAILED(dev->CreateBuffer(&cb, nullptr, &s_helperCb))) return false;

            D3D11_SAMPLER_DESC sm{};
            sm.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
            sm.AddressU = sm.AddressV = sm.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
            sm.MaxLOD = D3D11_FLOAT32_MAX;
            sm.ComparisonFunc = D3D11_COMPARISON_NEVER;
            dev->CreateSamplerState(&sm, &s_linearClamp);
            sm.Filter = D3D11_FILTER_MIN_MAG_MIP_POINT;
            dev->CreateSamplerState(&sm, &s_pointClamp);
            sm.Filter = D3D11_FILTER_MIN_MAG_POINT_MIP_LINEAR; // Java's terrain: GL_NEAREST_MIPMAP_LINEAR
            dev->CreateSamplerState(&sm, &s_pointMipLinear);
            sm.Filter = D3D11_FILTER_MIN_MAG_MIP_POINT;
            sm.MaxLOD = 0;
            dev->CreateSamplerState(&sm, &s_pointNoMip);
            sm.MaxLOD = D3D11_FLOAT32_MAX;
            sm.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
            sm.AddressU = sm.AddressV = sm.AddressW = D3D11_TEXTURE_ADDRESS_WRAP;
            dev->CreateSamplerState(&sm, &s_linearWrap);
            // The end portal's starfield (gbuffers_block): Java's entity textures have no mipmaps, and the effect's
            // steep per-layer coordinates picked tiny mips here, averaging the sparse specks to black.
            sm.Filter = D3D11_FILTER_MIN_MAG_MIP_POINT;
            sm.MaxLOD = 0;
            dev->CreateSamplerState(&sm, &s_pointWrap);
            sm.MaxLOD = D3D11_FLOAT32_MAX;
            sm.Filter = D3D11_FILTER_COMPARISON_MIN_MAG_LINEAR_MIP_POINT;
            sm.AddressU = sm.AddressV = sm.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
            sm.ComparisonFunc = D3D11_COMPARISON_LESS_EQUAL;
            dev->CreateSamplerState(&sm, &s_compare);

            D3D11_RASTERIZER_DESC rd{};
            rd.FillMode = D3D11_FILL_SOLID, rd.CullMode = D3D11_CULL_NONE, rd.DepthClipEnable = TRUE;
            dev->CreateRasterizerState(&rd, &s_raster);
            D3D11_DEPTH_STENCIL_DESC dd{};
            dev->CreateDepthStencilState(&dd, &s_noDepth);
            D3D11_DEPTH_STENCIL_DESC sten{};
            sten.StencilEnable = TRUE, sten.StencilReadMask = sten.StencilWriteMask = 0xFF;
            sten.FrontFace = {D3D11_STENCIL_OP_KEEP, D3D11_STENCIL_OP_KEEP, D3D11_STENCIL_OP_REPLACE, D3D11_COMPARISON_ALWAYS};
            sten.BackFace = sten.FrontFace;
            dev->CreateDepthStencilState(&sten, &s_stencilWrite);
            sten.FrontFace = {D3D11_STENCIL_OP_KEEP, D3D11_STENCIL_OP_KEEP, D3D11_STENCIL_OP_KEEP, D3D11_COMPARISON_EQUAL};
            sten.BackFace = sten.FrontFace;
            dev->CreateDepthStencilState(&sten, &s_stencilTest);
            D3D11_BLEND_DESC bl{};
            bl.RenderTarget[0] = {TRUE, D3D11_BLEND_INV_DEST_ALPHA, D3D11_BLEND_DEST_ALPHA, D3D11_BLEND_OP_ADD,
                                  D3D11_BLEND_ONE, D3D11_BLEND_ZERO, D3D11_BLEND_OP_ADD, D3D11_COLOR_WRITE_ENABLE_ALL};
            dev->CreateBlendState(&bl, &s_coverageBlend);

            const uint32_t white = 0xFFFFFFFF;
            const float one = 1.f;
            return MakeTex(dev, 1, 1, DXGI_FORMAT_R8G8B8A8_UNORM, false, false, &s_white, &s_whiteSrv, nullptr, &white, 4) &&
                   MakeTex(dev, 1, 1, DXGI_FORMAT_R32_FLOAT, false, false, &s_shadowDummy, &s_shadowSrv, nullptr, &one, 4) && s_linearClamp &&
                   s_pointClamp && s_linearWrap && s_compare && s_raster && s_noDepth;
        }

        int ColortexOf(const std::string& name)
        {
            static const std::map<std::string, int> legacy = {{"gcolor", 0}, {"gdepth", 1}, {"gnormal", 2}, {"composite", 3},
                                                              {"gaux1", 4}, {"gaux2", 5}, {"gaux3", 6}, {"gaux4", 7}};
            if (name.rfind("colortex", 0) == 0) return std::atoi(name.c_str() + 8);
            auto it = legacy.find(name);
            return it == legacy.end() ? -1 : it->second;
        }

        bool EnsureTarget(ID3D11Device* dev, int index)
        {
            if (s_targets.count(index)) return true;
            Target t;
            auto it = s_active->cfg.colortex.find(index);
            if (it != s_active->cfg.colortex.end()) t.settings = it->second;
            if (index == 1 && it == s_active->cfg.colortex.end()) t.settings.clearColor[0] = t.settings.clearColor[1] = t.settings.clearColor[2] = t.settings.clearColor[3] = 1.f;
            t.mip = t.settings.mipmap;
            t.w = std::max(1u, (UINT)(s_w * t.settings.scaleX)), t.h = std::max(1u, (UINT)(s_h * t.settings.scaleY));
            const DXGI_FORMAT fmt = GlFormat(t.settings.format);
            // Only deferred/composite outputs and water feedback need two images.
            auto writes = [index](const PassSource& pass) {
                const auto& db = pass.ps.drawBuffers;
                return std::find(db.begin(), db.end(), index) != db.end();
            };
            bool pingPong = false;
            for (const PassSource& pass : s_active->passes)
                if (!pass.sky && pass.name != "final" && writes(pass)) pingPong = true;
            if (s_active->water && writes(*s_active->water))
                for (const auto& binding : s_active->water->ps.textures)
                    if (ColortexOf(binding.name) == index) pingPong = true;
            const int copies = pingPong ? 2 : 1;
            for (int i = 0; i < copies; ++i)
                if (!MakeTex(dev, t.w, t.h, fmt, true, t.mip, &t.tex[i], &t.srv[i], &t.rtv[i]))
                {
                    Log("shaderpack: colortex%d (%s) could not be created", index, t.settings.format.c_str());
                    t.Release();
                    return false;
                }
            ID3D11DeviceContext* ctx = nullptr;
            dev->GetImmediateContext(&ctx);
            for (int i = 0; i < copies; ++i) ctx->ClearRenderTargetView(t.rtv[i], t.settings.clearColor);
            ctx->Release();
            s_targets[index] = t;
            return true;
        }

        bool BuildPasses(ID3D11Device* dev)
        {
            for (const PassSource& src : s_active->passes)
            {
                GpuPass g;
                g.src = &src;
                g.vs = static_cast<ID3D11VertexShader*>(GetShader(dev, Stage::Vertex, src.vsBlob));
                g.ps = static_cast<ID3D11PixelShader*>(GetShader(dev, Stage::Fragment, src.psBlob));
                if (!g.vs || !g.ps)
                {
                    Log("shaderpack: %s: shader creation failed", src.name.c_str());
                    g.Release();
                    return false;
                }
                std::vector<D3D11_INPUT_ELEMENT_DESC> el;
                for (const VertexInput& in : src.vs.inputs)
                {
                    if (in.location > 10) continue;
                    const bool intPair = in.name == "vaUV1" || in.name == "vaUV2";
                    el.push_back({"TEXCOORD", in.location, intPair ? DXGI_FORMAT_R32G32_SINT : DXGI_FORMAT_R32G32B32A32_FLOAT, 0, in.location * 16,
                                  D3D11_INPUT_PER_VERTEX_DATA, 0});
                }
                if (!el.empty() && FAILED(dev->CreateInputLayout(el.data(), (UINT)el.size(), src.vsBlob.data(), src.vsBlob.size(), &g.layout)))
                {
                    Log("shaderpack: %s: input layout failed", src.name.c_str());
                    g.Release();
                    return false;
                }
                auto makeCb = [&](uint32_t size, ID3D11Buffer** buf, std::vector<uint8_t>& data) {
                    if (!size) return true;
                    size = (size + 15) & ~15u;
                    data.assign(size, 0);
                    D3D11_BUFFER_DESC cb{size, D3D11_USAGE_DYNAMIC, D3D11_BIND_CONSTANT_BUFFER, D3D11_CPU_ACCESS_WRITE, 0, 0};
                    return SUCCEEDED(dev->CreateBuffer(&cb, nullptr, buf));
                };
                if (!makeCb(src.vs.uniformBufferSize, &g.cbVs, g.vsData) || !makeCb(src.ps.uniformBufferSize, &g.cbPs, g.psData))
                {
                    g.Release();
                    return false;
                }
                for (int db : src.ps.drawBuffers) if (!EnsureTarget(dev, db)) { g.Release(); return false; }
                for (const TextureBinding& t : src.ps.textures)
                    if (int c = ColortexOf(t.name); c >= 0 && !EnsureTarget(dev, c)) { g.Release(); return false; }
                s_passes.push_back(std::move(g));
            }
            for (int c : {0, 1, 4, 6}) if (!EnsureTarget(dev, c)) return false; // import targets
            for (const auto& [key, bytes] : s_active->images)
            {
                std::vector<uint8_t> rgba;
                UINT w = 0, h = 0;
                ID3D11Texture2D* tex = nullptr;
                ID3D11ShaderResourceView* srv = nullptr;
                if (DecodeImage(bytes, rgba, w, h) && MakeTex(dev, w, h, DXGI_FORMAT_R8G8B8A8_UNORM, false, false, &tex, &srv, nullptr, rgba.data(), w * 4))
                    s_images[key] = {tex, srv};
                else Log("shaderpack: texture.%s could not be loaded", key.c_str());
            }
            return true;
        }

        bool EnsureSize(ID3D11Device* dev, UINT w, UINT h)
        {
            if (s_w == w && s_h == h && s_finalTex) return true;
            ReleaseTargets();
            s_w = w, s_h = h;
            if (!MakeTex(dev, w, h, DXGI_FORMAT_R32_FLOAT, true, false, &s_depthTex, &s_depthSrv, &s_depthRtv) ||
                !MakeTex(dev, w, h, DXGI_FORMAT_R16G16B16A16_FLOAT, true, false, &s_finalTex, &s_finalSrv, &s_finalRtv))
                return false;
            {
                D3D11_TEXTURE2D_DESC d{w, h, 1, 1, DXGI_FORMAT_D24_UNORM_S8_UINT, {1, 0}, D3D11_USAGE_DEFAULT, D3D11_BIND_DEPTH_STENCIL, 0, 0};
                if (FAILED(dev->CreateTexture2D(&d, nullptr, &s_stencilTex)) || FAILED(dev->CreateDepthStencilView(s_stencilTex, nullptr, &s_stencilDsv)))
                    return false;
            }
            for (GpuPass& p : s_passes)
            {
                for (int db : p.src->ps.drawBuffers) if (!EnsureTarget(dev, db)) return false;
                for (const TextureBinding& t : p.src->ps.textures)
                    if (int c = ColortexOf(t.name); c >= 0 && !EnsureTarget(dev, c)) return false;
            }
            for (int c : {0, 1, 4, 6}) if (!EnsureTarget(dev, c)) return false;
            return true;
        }

        void Upload(ID3D11DeviceContext* ctx, ID3D11Buffer* buf, std::vector<uint8_t>& data, const Program& prog)
        {
            if (!buf) return;
            std::fill(data.begin(), data.end(), 0);
            for (const UniformMember& m : prog.uniforms)
            {
                auto it = s_values.find(m.name);
                if (it != s_values.end()) WriteMember(data, m, it->second);
#ifdef CLAWZ_DEV
                if (it != s_values.end())
                    for (int i = 0; i < it->second.n; ++i)
                        if (!std::isfinite(it->second.v[i]))
                        {
                            static std::set<std::string> logged;
                            if (logged.insert(m.name).second) Log("shaderpack: uniform %s is not finite (element %d)", m.name.c_str(), i);
                            break;
                        }
#endif
            }
            D3D11_MAPPED_SUBRESOURCE map;
            if (SUCCEEDED(ctx->Map(buf, 0, D3D11_MAP_WRITE_DISCARD, 0, &map)))
            {
                memcpy(map.pData, data.data(), data.size());
                ctx->Unmap(buf, 0);
            }
        }

        struct StateBackup
        {
            ID3D11RenderTargetView* rtv[8] = {};
            ID3D11DepthStencilView* dsv = nullptr;
            D3D11_VIEWPORT vp[16];
            UINT vpCount = 16;
            ID3D11RasterizerState* rs = nullptr;
            ID3D11BlendState* bs = nullptr;
            float bf[4];
            UINT mask = 0;
            ID3D11DepthStencilState* ds = nullptr;
            UINT stencil = 0;
            ID3D11InputLayout* il = nullptr;
            D3D11_PRIMITIVE_TOPOLOGY topo;
            ID3D11VertexShader* vs = nullptr;
            ID3D11PixelShader* ps = nullptr;
            // Every slot the pack's passes bind: the game caches its bindings, so a slot left changed is used by
            // its next draw (the entity bake's identity WorldConstants in slot 2 drew a mob flat across the screen).
            ID3D11GeometryShader* gs = nullptr;
            ID3D11Buffer* vb[3] = {};
            UINT stride[3] = {}, offset[3] = {};
            ID3D11Buffer* ib = nullptr;
            DXGI_FORMAT ibFormat = DXGI_FORMAT_UNKNOWN;
            UINT ibOffset = 0;
            ID3D11Buffer *vcb[8] = {}, *pcb[8] = {};
            ID3D11ShaderResourceView *srv[32] = {}, *vsrv[32] = {};
            ID3D11SamplerState *smp[16] = {}, *vsmp[16] = {};
            void Save(ID3D11DeviceContext* c)
            {
                c->OMGetRenderTargets(8, rtv, &dsv);
                c->RSGetViewports(&vpCount, vp);
                c->RSGetState(&rs);
                c->OMGetBlendState(&bs, bf, &mask);
                c->OMGetDepthStencilState(&ds, &stencil);
                c->IAGetInputLayout(&il);
                c->IAGetPrimitiveTopology(&topo);
                c->VSGetShader(&vs, nullptr, nullptr);
                c->PSGetShader(&ps, nullptr, nullptr);
                c->GSGetShader(&gs, nullptr, nullptr);
                c->IAGetVertexBuffers(0, 3, vb, stride, offset);
                c->IAGetIndexBuffer(&ib, &ibFormat, &ibOffset);
                c->VSGetConstantBuffers(0, 8, vcb);
                c->PSGetConstantBuffers(0, 8, pcb);
                c->PSGetShaderResources(0, 32, srv);
                c->PSGetSamplers(0, 16, smp);
                c->VSGetShaderResources(0, 32, vsrv);
                c->VSGetSamplers(0, 16, vsmp);
            }
            void Restore(ID3D11DeviceContext* c)
            {
                c->OMSetRenderTargets(8, rtv, dsv);
                c->RSSetViewports(vpCount, vp);
                c->RSSetState(rs);
                c->OMSetBlendState(bs, bf, mask);
                c->OMSetDepthStencilState(ds, stencil);
                c->IASetInputLayout(il);
                c->IASetPrimitiveTopology(topo);
                c->VSSetShader(vs, nullptr, 0);
                c->PSSetShader(ps, nullptr, 0);
                c->GSSetShader(gs, nullptr, 0);
                c->IASetVertexBuffers(0, 3, vb, stride, offset);
                c->IASetIndexBuffer(ib, ibFormat, ibOffset);
                c->VSSetConstantBuffers(0, 8, vcb);
                c->PSSetConstantBuffers(0, 8, pcb);
                c->PSSetShaderResources(0, 32, srv);
                c->PSSetSamplers(0, 16, smp);
                c->VSSetShaderResources(0, 32, vsrv);
                c->VSSetSamplers(0, 16, vsmp);
                for (auto* p : rtv) if (p) p->Release();
                SafeRelease(dsv), SafeRelease(rs), SafeRelease(bs), SafeRelease(ds), SafeRelease(il), SafeRelease(vs), SafeRelease(ps), SafeRelease(gs), SafeRelease(ib);
                for (auto*& p : vb) SafeRelease(p);
                for (auto*& p : vcb) SafeRelease(p);
                for (auto*& p : pcb) SafeRelease(p);
                for (auto* p : srv) if (p) p->Release();
                for (auto* p : smp) if (p) p->Release();
                for (auto* p : vsrv) if (p) p->Release();
                for (auto* p : vsmp) if (p) p->Release();
            }
        };

        void Viewport(ID3D11DeviceContext* ctx, UINT w, UINT h)
        {
            D3D11_VIEWPORT vp{0, 0, (float)w, (float)h, 0, 1};
            ctx->RSSetViewports(1, &vp);
        }

        void UnbindSrvs(ID3D11DeviceContext* ctx)
        {
            ID3D11ShaderResourceView* none[32] = {};
            ctx->PSSetShaderResources(0, 32, none);
            ctx->VSSetShaderResources(0, 32, none);
        }

        // Dev (clawz.page `nanscan`): counts non-finite texels in every float pack target after a stage and logs
        // where they are (GL pixel coords, row 0 = bottom). CPU readback through a staging copy, so no pipeline
        // state is touched and it can be called between any two draws.
        int s_nanScan = 0;
        void NanScan(ID3D11Device* dev, ID3D11DeviceContext* ctx, const char* stage)
        {
#ifdef CLAWZ_DEV
            if (s_nanScan <= 0) return;
            for (auto& [index, t] : s_targets)
            {
                ID3D11Texture2D* src = t.tex[t.read];
                if (!src) continue;
                D3D11_TEXTURE2D_DESC d;
                src->GetDesc(&d);
                const DXGI_FORMAT f = d.Format;
                if (f != DXGI_FORMAT_R11G11B10_FLOAT && f != DXGI_FORMAT_R16G16B16A16_FLOAT && f != DXGI_FORMAT_R32G32B32A32_FLOAT &&
                    f != DXGI_FORMAT_R16G16_FLOAT && f != DXGI_FORMAT_R16_FLOAT && f != DXGI_FORMAT_R32_FLOAT)
                    continue;
                D3D11_TEXTURE2D_DESC sd = d;
                sd.MipLevels = 1, sd.Usage = D3D11_USAGE_STAGING, sd.BindFlags = 0, sd.MiscFlags = 0, sd.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
                ID3D11Texture2D* st = nullptr;
                if (FAILED(dev->CreateTexture2D(&sd, nullptr, &st))) continue;
                ctx->CopySubresourceRegion(st, 0, 0, 0, 0, src, 0, nullptr);
                D3D11_MAPPED_SUBRESOURCE map;
                if (SUCCEEDED(ctx->Map(st, 0, D3D11_MAP_READ, 0, &map)))
                {
                    int count = 0, x0 = INT_MAX, y0 = INT_MAX, x1 = -1, y1 = -1, fx = -1, fy = -1;
                    for (UINT y = 0; y < d.Height; ++y)
                    {
                        const uint8_t* row = (const uint8_t*)map.pData + (size_t)y * map.RowPitch;
                        for (UINT x = 0; x < d.Width; ++x)
                        {
                            bool bad = false;
                            if (f == DXGI_FORMAT_R11G11B10_FLOAT)
                            {
                                const uint32_t v = ((const uint32_t*)row)[x];
                                bad = (v & 0x7C0) == 0x7C0 || ((v >> 11) & 0x7C0) == 0x7C0 || ((v >> 22) & 0x3E0) == 0x3E0;
                            }
                            else if (f == DXGI_FORMAT_R32G32B32A32_FLOAT || f == DXGI_FORMAT_R32_FLOAT)
                            {
                                const int n = f == DXGI_FORMAT_R32_FLOAT ? 1 : 4;
                                for (int k = 0; k < n; ++k) bad = bad || (((const uint32_t*)row)[x * n + k] & 0x7F800000) == 0x7F800000;
                            }
                            else
                            {
                                const int n = f == DXGI_FORMAT_R16_FLOAT ? 1 : f == DXGI_FORMAT_R16G16_FLOAT ? 2 : 4;
                                for (int k = 0; k < n; ++k) bad = bad || (((const uint16_t*)row)[x * n + k] & 0x7C00) == 0x7C00;
                            }
                            if (!bad) continue;
                            if (!count) fx = (int)x, fy = (int)y;
                            ++count;
                            x0 = std::min(x0, (int)x), x1 = std::max(x1, (int)x), y0 = std::min(y0, (int)y), y1 = std::max(y1, (int)y);
                        }
                    }
                    ctx->Unmap(st, 0);
                    if (count)
                        Log("nanscan: %-22s colortex%d  %d texels, box x %d..%d y %d..%d (of %ux%u), first %d,%d", stage, index, count, x0, x1, y0, y1,
                            d.Width, d.Height, fx, fy);
                }
                st->Release();
            }
#else
            (void)dev, (void)ctx, (void)stage;
#endif
        }

        bool s_shadowUsesWater = false; // some program samples "watershadow"

        // Texture for a pack sampler in the given stage ("deferred", "composite", "final").
        bool WaterReady();
        ID3D11ShaderResourceView* Resolve(const TextureBinding& t, const std::string& stage, ID3D11SamplerState** sampler)
        {
            *sampler = s_linearClamp;
            auto image = s_images.find(stage + "." + t.name);
            if (image != s_images.end()) { *sampler = s_linearWrap; return image->second.second; }
            for (auto& [name, im] : s_custom)
                if (im.sampler == t.name) { *sampler = im.isUint ? s_pointClamp : s_linearClamp; return im.srv; }
            if (int c = ColortexOf(t.name); c >= 0)
            {
                auto it = s_targets.find(c);
                return it == s_targets.end() ? s_whiteSrv : it->second.srv[it->second.read];
            }
            if (t.name == "depthtex0" || t.name == "depthtex1" || t.name == "depthtex2" || t.name == "gdepthtex")
            {
                *sampler = s_pointClamp;
                // depthtex1/2 = without translucents (the game's depth before its water was drawn). Before the pack's
                // water (deferred passes, sky) depthtex0 has no translucents either, like in Iris.
                const bool noWater = t.name == "depthtex1" || t.name == "depthtex2" || (stage != "composite" && stage != "final");
                if (noWater && (WaterReady() || (t.name != "depthtex0" && t.name != "gdepthtex" && s_depth1Valid))) return s_depth1Srv;
                return s_terrain.mergedWater ? s_terrain.waterDepth : s_depthSrv;
            }
            if (t.name == "iris_waterMask")
            {
                *sampler = s_pointClamp;
                return s_waterUv.srv; // null = no water known yet (reads 0)
            }
            if (t.name == "iris_blockIds")
            {
                *sampler = s_pointClamp;
                return s_debugNoBlockIds ? nullptr : s_blockIdSrv; // null = no ids (reads 0)
            }
            if (t.name == "noisetex")
            {
                auto it = s_images.find("noise");
                *sampler = s_linearWrap;
                return it == s_images.end() ? s_whiteSrv : it->second.second;
            }
            if (t.name.rfind("shadowtex", 0) == 0 || t.name == "shadow" || t.name == "watershadow")
            {
                *sampler = t.shadowCompare ? s_compare : s_pointClamp;
                if (!s_shadow.drawn) return s_shadowSrv; // no shadow map this frame: fully lit
                // Iris: "shadow" is shadowtex1 when the pack also uses "watershadow", else shadowtex0.
                const bool opaqueOnly = t.name == "shadowtex1" || (t.name == "shadow" && s_shadowUsesWater);
                return s_shadow.depthSrv[opaqueOnly ? 1 : 0];
            }
            if (t.name == "shadowcolor" || t.name == "shadowcolor0" || t.name == "shadowcolor1")
            {
                *sampler = s_pointClamp;
                return s_shadow.drawn ? s_shadow.colorSrv[t.name == "shadowcolor1" ? 1 : 0] : s_whiteSrv;
            }
            return s_whiteSrv; // unknown samplers
        }

        // Shader objects + input layout for a geometry program (inputs matched by name).
        bool BuildGeo(ID3D11Device* dev, GeoProgram& g, const PassSource& src)
        {
            g.built = true;
            g.src = &src;
            g.vs = static_cast<ID3D11VertexShader*>(GetShader(dev, Stage::Vertex, src.vsBlob));
            g.ps = static_cast<ID3D11PixelShader*>(GetShader(dev, Stage::Fragment, src.psBlob));
            if (!g.vs || !g.ps) return Log("shaderpack: %s shader creation failed", src.name.c_str()), false;
            std::vector<D3D11_INPUT_ELEMENT_DESC> el;
            UINT instanceOffset = 0;
            auto instance = [&](UINT loc, GeoProgram::Kind k, DXGI_FORMAT f = DXGI_FORMAT_R32G32B32A32_FLOAT) {
                el.push_back({"TEXCOORD", loc, f, 1, instanceOffset, D3D11_INPUT_PER_INSTANCE_DATA, 1});
                g.kinds.push_back(k);
                instanceOffset += 16;
            };
            const bool entity = src.name == "gbuffers_entities" || src.name == "shadow_entities" || src.name == "gbuffers_hand";
            for (const VertexInput& in : src.vs.inputs)
            {
                const std::string& n = in.name;
                auto vertex = [&](UINT slot, DXGI_FORMAT f, UINT off) {
                    el.push_back({"TEXCOORD", in.location, f, slot, off, D3D11_INPUT_PER_VERTEX_DATA, 0});
                    if (slot == 2) g.extras = true;
                };
                if (entity) // kEntityVertexPrelude: half4 position, snorm8x4 normal, (stride 20: rgba8 colour,) unorm16x2 uv
                {
                    if (n == "iris_VertexRaw") vertex(0, DXGI_FORMAT_R16G16B16A16_FLOAT, 0);
                    else if (n == "iris_NormalRaw") vertex(0, DXGI_FORMAT_R8G8B8A8_SNORM, 8);
                    else if (n == "iris_MultiTexCoord0") vertex(0, DXGI_FORMAT_R16G16_UNORM, g.entityStride == 20 ? 16 : 12);
                    else if (n == "iris_E0") instance(in.location, GeoProgram::kE0);
                    else if (n == "iris_E1") instance(in.location, GeoProgram::kE1);
                    else if (n == "iris_E2") instance(in.location, GeoProgram::kE2);
                    else if (n == "iris_E3") instance(in.location, GeoProgram::kE3);
                    else if (n == "iris_ELight") instance(in.location, GeoProgram::kELight);
                    else if (n == "iris_EChange") instance(in.location, GeoProgram::kEChange);
                    else if (n == "iris_EColor")
                    {
                        if (g.entityStride == 20) vertex(0, DXGI_FORMAT_R8G8B8A8_UNORM, 12);
                        else instance(in.location, GeoProgram::kOne);
                    }
                    else if (n == "vaUV1" || n == "vaUV2") instance(in.location, GeoProgram::kZeroInt, DXGI_FORMAT_R32G32B32A32_SINT);
                    else instance(in.location, GeoProgram::kZero);
                    continue;
                }
                if (n == "iris_VertexRaw" || n == "iris_vaPositionRaw") vertex(0, DXGI_FORMAT_R16G16B16A16_FLOAT, 0);
                else if (n == "iris_MultiTexCoord0" || n == "vaUV0") vertex(0, DXGI_FORMAT_R16G16_UNORM, 16);
                else if (n == "iris_MultiTexCoord1") vertex(0, DXGI_FORMAT_R16G16_UNORM, 8);
                else if (n == "iris_ColorRaw" || n == "iris_Color" || n == "vaColor") vertex(0, DXGI_FORMAT_R8G8B8A8_UNORM, 12);
                else if (n == "iris_NormalRaw" || n == "iris_Normal" || n == "vaNormal") vertex(2, DXGI_FORMAT_R8G8B8A8_SNORM, 0);
                else if (n == "at_tangent" || n == "iris_TangentRaw") vertex(2, DXGI_FORMAT_R8G8B8A8_SNORM, 4);
                else if (n == "mc_midTexCoord") vertex(2, DXGI_FORMAT_R16G16_UNORM, 8);
                else if (n == "iris_Chunk") instance(in.location, GeoProgram::kChunk);
                else if (n == "mc_Entity" || n == "iris_EntityIn") instance(in.location, GeoProgram::kEntity);
                else if (n == "iris_MidRaw") vertex(2, DXGI_FORMAT_R16G16_UNORM, 8);
                else if (n == "vaUV1" || n == "vaUV2") instance(in.location, GeoProgram::kZeroInt, DXGI_FORMAT_R32G32B32A32_SINT);
                else instance(in.location, GeoProgram::kZero); // at_midBlock, ...
            }
            if (FAILED(dev->CreateInputLayout(el.data(), (UINT)el.size(), src.vsBlob.data(), src.vsBlob.size(), &g.layout)))
            {
                std::string list;
                for (const VertexInput& in : src.vs.inputs) list += in.name + "@" + std::to_string(in.location) + " ";
                return Log("shaderpack: %s input layout failed (%s)", src.name.c_str(), list.c_str()), false;
            }
            auto makeCb = [&](uint32_t size, ID3D11Buffer** buf, std::vector<uint8_t>& data) {
                if (!size) return true;
                size = (size + 15) & ~15u;
                data.assign(size, 0);
                D3D11_BUFFER_DESC cb{size, D3D11_USAGE_DYNAMIC, D3D11_BIND_CONSTANT_BUFFER, D3D11_CPU_ACCESS_WRITE, 0, 0};
                return SUCCEEDED(dev->CreateBuffer(&cb, nullptr, buf));
            };
            return makeCb(src.vs.uniformBufferSize, &g.cbVs, g.vsData) && makeCb(src.ps.uniformBufferSize, &g.cbPs, g.psData);
        }

        // The atlas with alpha = 1 in every mip (cached per atlas view; the key is referenced).
        ID3D11ShaderResourceView* OpaqueAtlas(ID3D11Device* dev, ID3D11DeviceContext* ctx, ID3D11ShaderResourceView* atlas)
        {
            if (!atlas) return nullptr;
            if (auto it = s_opaqueAtlas.find(atlas); it != s_opaqueAtlas.end()) return it->second.second ? it->second.second : atlas;
            ID3D11Resource* res = nullptr;
            atlas->GetResource(&res);
            ID3D11Texture2D* src = nullptr;
            if (res) res->QueryInterface(IID_PPV_ARGS(&src)), res->Release();
            ID3D11Texture2D* tex = nullptr;
            ID3D11ShaderResourceView* srv = nullptr;
            if (src)
            {
                D3D11_TEXTURE2D_DESC d;
                src->GetDesc(&d);
                D3D11_SHADER_RESOURCE_VIEW_DESC sv;
                atlas->GetDesc(&sv);
                D3D11_TEXTURE2D_DESC od{d.Width, d.Height, d.MipLevels, 1, sv.Format, {1, 0}, D3D11_USAGE_DEFAULT,
                                        D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET, 0, 0};
                bool ok = d.ArraySize == 1 && d.SampleDesc.Count == 1 && sv.ViewDimension == D3D11_SRV_DIMENSION_TEXTURE2D &&
                          SUCCEEDED(dev->CreateTexture2D(&od, nullptr, &tex)) && SUCCEEDED(dev->CreateShaderResourceView(tex, nullptr, &srv));
                ctx->IASetInputLayout(nullptr);
                ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
                ctx->VSSetShader(s_blitVs, nullptr, 0);
                ctx->PSSetShader(s_opaquePs, nullptr, 0);
                ctx->OMSetBlendState(nullptr, nullptr, 0xFFFFFFFF);
                ctx->OMSetDepthStencilState(s_noDepth, 0);
                ctx->RSSetState(s_raster);
                for (UINT m = 0; ok && m < d.MipLevels; ++m)
                {
                    D3D11_SHADER_RESOURCE_VIEW_DESC mv = sv;
                    mv.Texture2D.MostDetailedMip = sv.Texture2D.MostDetailedMip + m, mv.Texture2D.MipLevels = 1;
                    D3D11_RENDER_TARGET_VIEW_DESC rv{};
                    rv.Format = sv.Format, rv.ViewDimension = D3D11_RTV_DIMENSION_TEXTURE2D, rv.Texture2D.MipSlice = m;
                    ID3D11ShaderResourceView* in = nullptr;
                    ID3D11RenderTargetView* out = nullptr;
                    ok = SUCCEEDED(dev->CreateShaderResourceView(src, &mv, &in)) && SUCCEEDED(dev->CreateRenderTargetView(tex, &rv, &out));
                    if (ok)
                    {
                        ctx->OMSetRenderTargets(1, &out, nullptr);
                        Viewport(ctx, std::max(1u, d.Width >> m), std::max(1u, d.Height >> m));
                        ctx->PSSetShaderResources(0, 1, &in);
                        ctx->Draw(3, 0);
                        ID3D11ShaderResourceView* none = nullptr;
                        ctx->PSSetShaderResources(0, 1, &none);
                    }
                    SafeRelease(in), SafeRelease(out);
                }
                ID3D11RenderTargetView* none = nullptr;
                ctx->OMSetRenderTargets(1, &none, nullptr);
                if (!ok) SafeRelease(srv), SafeRelease(tex);
                Log("shaderpack: opaque atlas %ux%u, %u mips, format %d%s", d.Width, d.Height, d.MipLevels, (int)sv.Format, ok ? "" : " (failed, using the original)");
                src->Release();
            }
            atlas->AddRef();
            s_opaqueAtlas[atlas] = {tex, srv};
            return srv ? srv : atlas;
        }

        // Matrices for a geometry program: the given view/projection (positions are camera-relative), lightmap
        // texture matrix (the game's unorm lightmap is Java's / 256: only the 1/32 offset is added).
        void SetGeoMatrices(const char* view, const char* proj)
        {
            const float* mv = s_values[view].v;
            const float* p = s_values[proj].v;
            float mvp[16], mvInv[16], pInv[16];
            Mul(p, mv, mvp);
            Inverse(mv, mvInv), Inverse(p, pInv);
            SetM("iris_ModelViewMatrix", mv), SetM("iris_ModelViewMatrixInverse", mvInv);
            SetM("iris_ProjectionMatrix", p), SetM("iris_ProjectionMatrixInverse", pInv);
            SetM("iris_ModelViewProjectionMatrix", mvp);
            SetM("modelViewMatrix", mv), SetM("projectionMatrix", p);
            SetM("modelViewMatrixInverse", mvInv), SetM("projectionMatrixInverse", pInv);
            float tm[32];
            Identity(tm), Identity(tm + 16);
            tm[16 + 12] = tm[16 + 13] = 1.f / 32.f;
            SetM("iris_TextureMatrix", tm, 32);
            SetM("textureMatrix", tm);
            float n3[9] = {mv[0], mv[1], mv[2], mv[4], mv[5], mv[6], mv[8], mv[9], mv[10]};
            SetM("iris_NormalMatrix", n3, 9), SetM("normalMatrix", n3, 9);
        }

        // Binds a geometry program and its non-atlas textures (before the render targets are set, so a
        // texture that is also a target gets unbound by D3D rather than the target). Returns the atlas slot.
        int BindGeo(ID3D11DeviceContext* ctx, GeoProgram& g, const char* stage, const std::set<std::string>& skip)
        {
            const PassSource& src = *g.src;
            ctx->IASetInputLayout(g.layout);
            ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
            ctx->VSSetShader(g.vs, nullptr, 0);
            ctx->PSSetShader(g.ps, nullptr, 0);
            ctx->VSSetConstantBuffers(0, 1, &g.cbVs);
            ctx->PSSetConstantBuffers(0, 1, &g.cbPs);
            int atlasSlot = -1;
            const bool shadowPass = !strcmp(stage, "shadow");
            for (int st = 0; st < 2; ++st)
            {
                ID3D11ShaderResourceView* srvs[32] = {};
                ID3D11SamplerState* smps[16] = {};
                for (const TextureBinding& t : (st ? src.ps : src.vs).textures)
                {
                    if (t.slot >= 32) continue;
                    if (t.name == "tex" || t.name == "gtexture" || t.name == "texture")
                    {
                        if (st) atlasSlot = (int)t.slot;
                        // Shadow pass: full-size atlas texels only. Java draws plants as cutout without mipmaps; from
                        // the light, small mips averaged the blades' gaps away (grass shadows were solid blobs).
                        if (t.slot < 16) smps[t.slot] = shadowPass ? s_pointNoMip : s_pointClamp;
                        continue;
                    }
                    if (skip.count(t.name)) continue;
                    ID3D11SamplerState* sm = nullptr;
                    srvs[t.slot] = Resolve(t, stage, &sm);
                    if (t.slot < 16) smps[t.slot] = sm;
                }
                if (st) ctx->PSSetShaderResources(0, 32, srvs), ctx->PSSetSamplers(0, 16, smps);
                else ctx->VSSetShaderResources(0, 32, srvs), ctx->VSSetSamplers(0, 16, smps);
            }
            return atlasSlot;
        }

        // Fills the per-draw instance data once per frame.
        bool FillInstances(ID3D11Device* dev, ID3D11DeviceContext* ctx, GeoProgram& g, const std::vector<ChunkCapture::Draw>& draws)
        {
            if (g.filledFrame == s_geoFrame) return true;
            const UINT k = (UINT)g.kinds.size(), stride = std::max(1u, k) * 16;
            if (!g.instances || g.instanceCap < draws.size())
            {
                SafeRelease(g.instances);
                g.instanceCap = (UINT)draws.size() + 512;
                D3D11_BUFFER_DESC bd{g.instanceCap * stride, D3D11_USAGE_DYNAMIC, D3D11_BIND_VERTEX_BUFFER, D3D11_CPU_ACCESS_WRITE, 0, 0};
                if (FAILED(dev->CreateBuffer(&bd, nullptr, &g.instances))) return g.instanceCap = 0, false;
            }
            D3D11_MAPPED_SUBRESOURCE map;
            if (FAILED(ctx->Map(g.instances, 0, D3D11_MAP_WRITE_DISCARD, 0, &map))) return false;
            for (size_t i = 0; i < draws.size(); ++i)
            {
                float* out = reinterpret_cast<float*>(static_cast<uint8_t*>(map.pData) + i * stride);
                for (UINT j = 0; j < k; ++j, out += 4)
                    switch (g.kinds[j])
                    {
                    case GeoProgram::kChunk: memcpy(out, draws[i].origin, 16); break;
                    // Block ids aren't in Bedrock's vertices: the water material = the pack's water id, else none.
                    case GeoProgram::kEntity: out[0] = draws[i].water ? WaterId() : 0.f, out[1] = out[2] = 0, out[3] = 1; break;
                    default: memset(out, 0, 16); break;
                    }
            }
            ctx->Unmap(g.instances, 0);
            g.filledFrame = s_geoFrame;
            return true;
        }

        // Draws the captured chunks of one layer (0 solid, 1 cutout, 2 translucent) with a bound geometry program.
        // A series of chunks can share the same quad index buffer. Keep the
        // binding local to one uninterrupted draw loop, never across passes.
        struct ChunkIndices
        {
            const ChunkCapture::Draw* last = nullptr;
            void Bind(ID3D11DeviceContext* ctx, const ChunkCapture::Draw& d)
            {
                if (last && last->ib == d.ib && last->ibFormat == d.ibFormat && last->ibOffset == d.ibOffset) return;
                ctx->IASetIndexBuffer(d.ib, d.ibFormat, d.ibOffset);
                last = &d;
            }
        };

        void DrawChunks(ID3D11Device* dev, ID3D11DeviceContext* ctx, GeoProgram& g, const std::vector<ChunkCapture::Draw>& draws, int layer,
                        int atlasSlot, bool gameCull = false, bool waterReplay = false)
        {
            const UINT stride = std::max(1u, (UINT)g.kinds.size()) * 16;
            ID3D11ShaderResourceView* bound = nullptr;
            int boundCull = -1;
            ChunkIndices indices;
            // The terrain wrapper clips these vertices in the VS. Keep the
            // full mesh for water, the far mask, and shadow voxelization.
            const bool skipWater = &g == &s_terrain.prog && s_active->water && s_waterUv.srv &&
                std::any_of(g.src->vs.textures.begin(), g.src->vs.textures.end(),
                            [](const TextureBinding& b) { return b.name == "iris_waterMask" && b.slot < 16; });
            for (size_t i = 0; i < draws.size(); ++i)
            {
                const ChunkCapture::Draw& d = draws[i];
                if ((d.portal ? 3 : d.translucent ? 2 : d.cutout ? 1 : 0) != layer) continue;
                if (waterReplay && !s_materials[i]) continue;
                if (skipWater && (s_materials[i] & ChunkMesh::OnlyWater)) continue;
                ID3D11Buffer* extras = g.extras ? ChunkMesh::Extras(dev, ctx, d.vb) : nullptr;
                if (g.extras && !extras) continue;
                if (atlasSlot >= 0)
                {
                    ID3D11ShaderResourceView* atlas = layer == 0 && s_opaqueSolid ? OpaqueAtlas(dev, ctx, d.atlas) : d.atlas;
                    if (atlas != bound) ctx->PSSetShaderResources((UINT)atlasSlot, 1, &atlas), bound = atlas;
                }
                if (gameCull)
                {
                    // The pack renders upside down vs the game (GL orientation), which reverses the winding: the game's
                    // cull front (clockwise front faces) is our cull back (checked in game: the other way is inside out).
                    int k = d.cull & 3;
                    if (!(d.cull & 4) && k) k = 3 - k;
                    if (s_cullDebug == 0) k = 0;
                    else if (s_cullDebug == 2 && k) k = 3 - k;
                    // Java draws the water surface from below too (the fluid renderer adds the reversed top face);
                    // Bedrock culls it, so from under water the pack never saw its surface.
                    if (s_eyeIn == 1 && d.water) k = 0;
                    if (k != boundCull) ctx->RSSetState(s_cullRaster[k]), boundCull = k;
                }
                ID3D11Buffer* vbs[3] = {d.vb, g.instances, extras};
                UINT strides[3] = {20, stride, ChunkMesh::kStride}, offsets[3] = {d.vbOffset, 0, d.vbOffset / 20 * ChunkMesh::kStride};
                ctx->IASetVertexBuffers(0, 3, vbs, strides, offsets);
                indices.Bind(ctx, d);
                ctx->DrawIndexedInstanced(d.count, 1, d.start, d.base, (UINT)i);
            }
        }

        void UnbindGeo(ID3D11DeviceContext* ctx)
        {
            ID3D11RenderTargetView* none[8] = {};
            ctx->OMSetRenderTargets(8, none, nullptr);
            ID3D11Buffer* nullVb[3] = {};
            UINT zero[3] = {};
            ctx->IASetVertexBuffers(0, 3, nullVb, zero, zero);
            ctx->IASetIndexBuffer(nullptr, DXGI_FORMAT_R16_UINT, 0);
            UnbindSrvs(ctx);
        }

        // Shadow map targets at the pack's resolution.
        bool BuildShadow(ID3D11Device* dev)
        {
            ShadowGpu& s = s_shadow;
            s.built = true;
            if (!BuildGeo(dev, s.prog, *s_active->shadow)) return false;
            int res = 1024;
            for (const Program* p : {&s_active->shadow->vs, &s_active->shadow->ps})
                if (auto it = p->constants.find("shadowMapResolution"); it != p->constants.end()) res = std::atoi(it->second.c_str());
            res = std::clamp(res, 256, 4096);
            for (int i = 0; i < 2; ++i)
            {
                D3D11_TEXTURE2D_DESC td{(UINT)res, (UINT)res, 1, 1, DXGI_FORMAT_R32_TYPELESS, {1, 0}, D3D11_USAGE_DEFAULT,
                                        D3D11_BIND_SHADER_RESOURCE | (i == 0 ? D3D11_BIND_DEPTH_STENCIL : 0u), 0, 0};
                D3D11_SHADER_RESOURCE_VIEW_DESC sv{};
                sv.Format = DXGI_FORMAT_R32_FLOAT, sv.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D, sv.Texture2D.MipLevels = 1;
                if (FAILED(dev->CreateTexture2D(&td, nullptr, &s.depthTex[i])) || FAILED(dev->CreateShaderResourceView(s.depthTex[i], &sv, &s.depthSrv[i])))
                    return false;
                if (!MakeTex(dev, res, res, DXGI_FORMAT_R8G8B8A8_UNORM, true, false, &s.colorTex[i], &s.colorSrv[i], &s.rtv[i])) return false;
            }
            D3D11_DEPTH_STENCIL_VIEW_DESC dv{};
            dv.Format = DXGI_FORMAT_D32_FLOAT, dv.ViewDimension = D3D11_DSV_DIMENSION_TEXTURE2D;
            if (FAILED(dev->CreateDepthStencilView(s.depthTex[0], &dv, &s.dsv))) return false;
            s.res = (UINT)res;
            s_shadowUsesWater = false;
            for (const PassSource& p : s_active->passes)
                for (const Program* prog : {&p.vs, &p.ps})
                    for (const TextureBinding& t : prog->textures) s_shadowUsesWater |= t.name == "watershadow";
            Log("shaderpack: shadow map %dx%d", res, res);
            return true;
        }

        // The frame's chunks from the light: solid, cutout (shadowtex1 copied after these), translucent.
        void BakeEntities(ID3D11Device* dev, ID3D11DeviceContext* ctx, const std::vector<ChunkCapture::EntityDraw>& draws);
        bool FillEntityInstances(ID3D11Device* dev, ID3D11DeviceContext* ctx, GeoProgram& g, const std::vector<ChunkCapture::EntityDraw>& draws);
        enum PartsMode { kPartsShadow, kPartsCamera, kPartsHand };
        void DrawEntityParts(ID3D11DeviceContext* ctx, GeoProgram& g, const PassSource& src, const std::vector<ChunkCapture::EntityDraw>& draws,
                             int texSlot, PartsMode mode);
        bool HasPass(const std::vector<ChunkCapture::EntityDraw>& draws, UINT stride, bool hand)
        {
            for (const ChunkCapture::EntityDraw& d : draws)
                if (d.stride == stride && (d.pass == ChunkCapture::kEntityHand) == hand) return true;
            return false;
        }

        const std::set<std::string> kShadowSkip = {"shadowtex0", "shadowtex1", "shadow", "watershadow", "shadowcolor", "shadowcolor0", "shadowcolor1"};

        // An entity program for one vertex format, built on first use (null = failed / unusable).
        GeoProgram* EntityProgram(ID3D11Device* dev, ID3D11DeviceContext* ctx, GeoProgram& g, UINT stride, const PassSource& src,
                                  const std::vector<ChunkCapture::EntityDraw>& draws)
        {
            if (g.failed) return nullptr;
            if (!g.built)
            {
                g.entityStride = stride;
                if (!BuildGeo(dev, g, src)) { g.Release(); g.failed = true; return nullptr; }
            }
            return FillEntityInstances(dev, ctx, g, draws) ? &g : nullptr;
        }

        // Entity parts into the shadow map (targets, matrices and states of RenderShadow stay bound). True = drawn
        // (the chunk program must be bound again).
        bool ShadowEntities(ID3D11Device* dev, ID3D11DeviceContext* ctx)
        {
            ShadowGpu& s = s_shadow;
            const std::vector<ChunkCapture::EntityDraw>& draws = ChunkCapture::EntityDraws();
            if (!s_active->shadowEntities || s_debugNoEntities || draws.empty()) return false;
            const PassSource& src = *s_active->shadowEntities;
            SetF("renderStage", {11.f});
            SetF("iris_alphaTestRef", {0.1f});
            bool drawn = false;
            for (UINT stride : {16u, 20u})
            {
                GeoProgram* g = HasPass(draws, stride, false) ? EntityProgram(dev, ctx, stride == 16 ? s.entities : s.entities20, stride, src, draws) : nullptr;
                if (!g) continue;
                const int texSlot = BindGeo(ctx, *g, "shadow", kShadowSkip);
                Upload(ctx, g->cbVs, g->vsData, src.vs);
                Upload(ctx, g->cbPs, g->psData, src.ps);
                DrawEntityParts(ctx, *g, src, draws, texSlot, kPartsShadow);
                drawn = true;
            }
            return drawn;
        }

        // The game deliberately captures chunks behind the camera for shadows. Only the shadow
        // pass needs them. Use the same camera-relative planes for both lists, once per frame.
        struct ChunkFrustum
        {
            float planes[5][4] = {}; // GL side and near planes. No far cutoff.
            bool valid = false;

            void Set(const float* projection, const float* view)
            {
                valid = false;
                float m[16];
                Mul(projection, view, m);
                for (int i = 0; i < 5; ++i)
                {
                    float* p = planes[i];
                    for (int c = 0; c < 4; ++c) p[c] = m[c * 4 + 3] + (i % 2 ? -1.f : 1.f) * m[c * 4 + i / 2];
                    const float len = std::sqrt(p[0] * p[0] + p[1] * p[1] + p[2] * p[2]);
                    if (!(len > 1e-6f) || !std::isfinite(len) || !std::isfinite(p[3])) return;
                    for (int c = 0; c < 4; ++c) p[c] /= len;
                }
                valid = true;
            }

            const std::vector<ChunkCapture::Draw>& Filter(const std::vector<ChunkCapture::Draw>& all,
                                                        std::vector<ChunkCapture::Draw>& kept, const float* sweep = nullptr) const
            {
                kept.clear();
                if (!valid || all.empty()) return all;
                float limit[5];
                for (int i = 0; i < 5; ++i)
                {
                    const float* p = planes[i];
                    // Bound a 16^3 subchunk plus two blocks for displaced foliage and water.
                    // For a caster, sweep that sphere along the light direction.
                    limit[i] = -15.86f - p[3];
                    if (sweep) limit[i] -= std::max(0.f, p[0]*sweep[0] + p[1]*sweep[1] + p[2]*sweep[2]);
                }
                kept.reserve(all.size());
                for (const auto& d : all)
                {
                    const float x = d.origin[0] + 8.f, y = d.origin[1] + 8.f, z = d.origin[2] + 8.f;
                    bool in = true;
                    for (int i = 0; i < 5; ++i)
                    {
                        const float* p = planes[i];
                        if (p[0]*x + p[1]*y + p[2]*z < limit[i]) { in = false; break; }
                    }
                    if (in) kept.push_back(d); // preserve draw order, including translucents
                }
                return kept;
            }
        } s_frustum;
        std::vector<ChunkCapture::Draw> s_casters, s_visible;
        const std::vector<ChunkCapture::Draw>& ShadowCasters(const std::vector<ChunkCapture::Draw>& all, float reach)
        {
            auto si = s_values.find("shadowModelViewInverse");
            if (si == s_values.end()) return all;
            const float* inv = si->second.v;
            const float sweep = std::max(256.f, reach * 2.f);
            const float v[3] = {-inv[8] * sweep, -inv[9] * sweep, -inv[10] * sweep};
            const auto& casters = s_frustum.Filter(all, s_casters, v);
#ifdef CLAWZ_DEV
            static ULONGLONG s_logged = 0;
            if (GetTickCount64() - s_logged > 10000)
                s_logged = GetTickCount64(), Log("shaderpack: shadow casters %zu of %zu nearby, camera %zu of %zu captured",
                                                casters.size(), all.size(), s_visible.size(), ChunkCapture::Draws().size());
#endif
            return casters;
        }

        float WaterId()
        {
            if (!s_active) return 32000.f;
            auto it = s_active->cfg.blockIds.find("water");
            return it != s_active->cfg.blockIds.end() ? (float)it->second : 32000.f;
        }

        float s_shadowReach = 0.f;
        uint64_t s_shadowReachFrame = 0;
        // Custom images: created once per loaded pack.
        void EnsureImages(ID3D11Device* dev, ID3D11DeviceContext* ctx)
        {
            if (s_customBuilt) return;
            s_customBuilt = true;
            for (const CustomImage& ci : s_active->cfg.images)
            {
                DXGI_FORMAT fmt = DXGI_FORMAT_UNKNOWN;
                const std::string& f = ci.internalFormat;
                if (f == "r32ui") fmt = DXGI_FORMAT_R32_UINT;
                else if (f == "r16ui") fmt = DXGI_FORMAT_R16_UINT;
                else if (f == "r8ui") fmt = DXGI_FORMAT_R8_UINT;
                else if (f == "rgba16f") fmt = DXGI_FORMAT_R16G16B16A16_FLOAT;
                else if (f == "rgba8") fmt = DXGI_FORMAT_R8G8B8A8_UNORM;
                else if (f == "r32f") fmt = DXGI_FORMAT_R32_FLOAT;
                else if (f == "rgba32f") fmt = DXGI_FORMAT_R32G32B32A32_FLOAT;
                if (fmt == DXGI_FORMAT_UNKNOWN) { Log("shaderpack: image %s: format %s not supported", ci.name.c_str(), f.c_str()); continue; }
                ImageGpu g;
                g.clear = ci.clear, g.sampler = ci.sampler, g.isUint = f.find("ui") != std::string::npos;
                const UINT w = (UINT)ci.size[0], h = (UINT)std::max(ci.size[1], 1), d = (UINT)ci.size[2];
                // Ping-pong images already have an independent read side. Allocate
                // scratch storage only on a real simultaneous read/write conflict.
                if (d > 0)
                {
                    D3D11_TEXTURE3D_DESC td{w, h, d, 1, fmt, D3D11_USAGE_DEFAULT, D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS};
                    ID3D11Texture3D* tex = nullptr;
                    dev->CreateTexture3D(&td, nullptr, &tex);
                    g.tex = tex;
                }
                else
                {
                    D3D11_TEXTURE2D_DESC td{w, h, 1, 1, fmt, {1, 0}, D3D11_USAGE_DEFAULT, D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS};
                    ID3D11Texture2D* tex = nullptr;
                    dev->CreateTexture2D(&td, nullptr, &tex);
                    g.tex = tex;
                }
                bool ok = g.tex && SUCCEEDED(dev->CreateShaderResourceView(g.tex, nullptr, &g.srv));
                ok = ok && SUCCEEDED(dev->CreateUnorderedAccessView(g.tex, nullptr, &g.uav));
                if (!ok) { Log("shaderpack: image %s (%ux%ux%u %s) could not be created", ci.name.c_str(), w, h, d, f.c_str()); g.Release(); continue; }
                const UINT zu[4] = {};
                const FLOAT zf[4] = {};
                if (g.isUint) ctx->ClearUnorderedAccessViewUint(g.uav, zu); else ctx->ClearUnorderedAccessViewFloat(g.uav, zf);
                s_custom[ci.name] = g;
                Log("shaderpack: image %s -> %s, %ux%ux%u %s", ci.name.c_str(), ci.sampler.c_str(), w, h, d, f.c_str());
            }
        }

        // Render targets plus the images a geometry program writes (vertex and pixel stage share the slots).
        void SetTargetsWithImages(ID3D11DeviceContext* ctx, UINT count, ID3D11RenderTargetView** rts, ID3D11DepthStencilView* dsv, const PassSource& src)
        {
            ID3D11UnorderedAccessView* uavs[16] = {};
            UINT n = 0;
            for (const Program* p : {&src.vs, &src.ps})
                for (const ImageBinding& ib : p->images)
                {
                    auto it = s_custom.find(ib.name);
                    const UINT i = ib.slot - kImageSlotBase;
                    if (it == s_custom.end() || i >= 16) continue;
                    uavs[i] = it->second.uav, n = std::max(n, i + 1);
                }
            if (!n || !s_voxelizing) ctx->OMSetRenderTargets(count, rts, dsv);
            else ctx->OMSetRenderTargetsAndUnorderedAccessViews(count, rts, dsv, kImageSlotBase, n, uavs, nullptr);
        }

        // shadowcomp: the pack's compute program after the shadow pass.
        void RunShadowComp(ID3D11Device* dev, ID3D11DeviceContext* ctx)
        {
            if (!s_active->hasComp || s_compFailed || s_custom.empty() || (s_debugImg & 2)) return;
            const Program& p = s_active->comp;
            if (!s_compCs)
            {
                s_compFailed = true;
                s_compCs = static_cast<ID3D11ComputeShader*>(GetShader(dev, Stage::Compute, s_active->compBlob));
                if (!s_compCs) return;
                const UINT size = std::max<UINT>((p.uniformBufferSize + 15) & ~15u, 16);
                D3D11_BUFFER_DESC bd{size, D3D11_USAGE_DYNAMIC, D3D11_BIND_CONSTANT_BUFFER, D3D11_CPU_ACCESS_WRITE, 0, 0};
                if (FAILED(dev->CreateBuffer(&bd, nullptr, &s_compCb))) return;
                s_compData.assign(size, 0);
                s_compFailed = false;
            }
            int groups[3] = {1, 1, 1};
            if (auto it = p.constants.find("workGroups"); it != p.constants.end())
                sscanf_s(it->second.c_str(), " ivec3 ( %d , %d , %d", &groups[0], &groups[1], &groups[2]);
            Upload(ctx, s_compCb, s_compData, p);
            ID3D11ShaderResourceView* srvs[32] = {};
            ID3D11SamplerState* smps[16] = {};
            for (const TextureBinding& t : p.textures)
                if (t.slot < 32)
                {
                    ID3D11SamplerState* sm = nullptr;
                    srvs[t.slot] = Resolve(t, "composite", &sm);
                    if (t.slot < 16) smps[t.slot] = sm;
                }
            ID3D11UnorderedAccessView* uavs[16] = {};
            UINT n = 0;
            // Ping-pong pairs "X" / "X_copy" (Complementary's flood fill: even frameCounter writes X_copy and reads
            // X through its sampler, odd frames the other way round): bind only the image written this frame and
            // the other one's texture, no copy (copying two 67 MB volumes cost 1.4 ms per frame).
            auto pairOf = [&](const std::string& name) -> std::string {
                const std::string other = name.size() > 5 && name.compare(name.size() - 5, 5, "_copy") == 0 ? name.substr(0, name.size() - 5) : name + "_copy";
                bool both = false;
                for (const ImageBinding& o : p.images) both |= o.name == other;
                return both && s_custom.count(other) ? other : std::string();
            };
            const bool even = ((int)s_values["frameCounter"].v[0] & 1) == 0; // the value this frame's uniforms carry
            for (const ImageBinding& ib : p.images)
            {
                auto it = s_custom.find(ib.name);
                const UINT i = ib.slot - kImageSlotBase;
                if (it == s_custom.end() || i >= 16) continue;
                if (!pairOf(ib.name).empty() && !(s_debugImg & 16))
                {
                    const bool isCopy = ib.name.size() > 5 && ib.name.compare(ib.name.size() - 5, 5, "_copy") == 0;
                    if (isCopy == even) uavs[i] = it->second.uav, n = std::max(n, i + 1); // written this frame
                    else
                        for (const TextureBinding& t : p.textures) // read this frame: its own texture, no UAV
                            if (t.name == it->second.sampler && t.slot < 32) srvs[t.slot] = it->second.srv;
                    for (const TextureBinding& t : p.textures) // the written image's sampler isn't read this frame
                        if (isCopy == even && t.name == it->second.sampler && t.slot < 32) srvs[t.slot] = nullptr;
                    continue;
                }
                uavs[i] = it->second.uav, n = std::max(n, i + 1);
                // The program may read this image through its sampler while writing it (GL allows that when the
                // texels differ; D3D unbinds the texture): it reads last frame's copy.
                for (const TextureBinding& t : p.textures)
                    if (t.name == it->second.sampler && t.slot < 32 && !(s_debugImg & 1))
                    {
                        if (!it->second.EnsureCopy(dev))
                        {
                            Log("shaderpack: unable to allocate compute scratch image %s", ib.name.c_str());
                            s_compFailed = true;
                            return;
                        }
                        ctx->CopyResource(it->second.copy, it->second.tex);
                        srvs[t.slot] = it->second.copySrv;
                    }
            }
            ctx->CSSetShader(s_compCs, nullptr, 0);
            ctx->CSSetConstantBuffers(0, 1, &s_compCb);
            ctx->CSSetShaderResources(0, 32, srvs);
            ctx->CSSetSamplers(0, 16, smps);
            if (n) ctx->CSSetUnorderedAccessViews(kImageSlotBase, n, uavs, nullptr);
            ctx->Dispatch((UINT)groups[0], (UINT)groups[1], (UINT)groups[2]);
            ID3D11ShaderResourceView* noSrv[32] = {};
            ID3D11UnorderedAccessView* noUav[16] = {};
            ctx->CSSetShaderResources(0, 32, noSrv);
            if (n) ctx->CSSetUnorderedAccessViews(kImageSlotBase, n, noUav, nullptr);
            ctx->CSSetShader(nullptr, nullptr, 0);
        }

        // Dev: what the custom images hold (voxel ids and where the first light voxels are, flood fill maximum).
        bool s_imgStat = false;
        uint32_t s_imgStatId = 0; // 0 = any light id
        void ImageStats(ID3D11Device* dev, ID3D11DeviceContext* ctx)
        {
            for (auto& [name, im] : s_custom)
            {
                ID3D11Texture3D* t3 = nullptr;
                if (FAILED(im.tex->QueryInterface(__uuidof(ID3D11Texture3D), (void**)&t3))) continue;
                D3D11_TEXTURE3D_DESC td;
                t3->GetDesc(&td);
                t3->Release();
                td.Usage = D3D11_USAGE_STAGING, td.BindFlags = 0, td.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
                ID3D11Texture3D* st = nullptr;
                if (FAILED(dev->CreateTexture3D(&td, nullptr, &st))) continue;
                ctx->CopyResource(st, im.tex);
                D3D11_MAPPED_SUBRESOURCE m;
                if (SUCCEEDED(ctx->Map(st, 0, D3D11_MAP_READ, 0, &m)))
                {
                    size_t nonzero = 0, shown = 0;
                    std::map<uint32_t, size_t> ids;
                    float maxv = 0;
                    for (UINT z = 0; z < td.Depth; ++z)
                        for (UINT y = 0; y < td.Height; ++y)
                        {
                            const uint8_t* row = (const uint8_t*)m.pData + z * m.DepthPitch + y * m.RowPitch;
                            for (UINT x = 0; x < td.Width; ++x)
                                if (td.Format == DXGI_FORMAT_R32_UINT)
                                {
                                    const uint32_t v = ((const uint32_t*)row)[x];
                                    if (!v) continue;
                                    ++nonzero, ++ids[v];
                                    if ((s_imgStatId ? v == s_imgStatId : v > 1 && v < 100) && shown < 6)
                                        ++shown, Log("imgstat: %s id %u at voxel %u %u %u (camera-relative %d %d %d)", name.c_str(), v, x, y, z,
                                                     (int)x - (int)td.Width / 2, (int)y - (int)td.Height / 2, (int)z - (int)td.Depth / 2);
                                }
                                else if (td.Format == DXGI_FORMAT_R16G16B16A16_FLOAT)
                                {
                                    const uint16_t* h = (const uint16_t*)row + x * 4;
                                    bool any = false;
                                    for (int k = 0; k < 3; ++k)
                                    {
                                        const float f = DirectX::PackedVector::XMConvertHalfToFloat(h[k]);
                                        if (f > 0) any = true;
                                        if (f > maxv) maxv = f;
                                    }
                                    nonzero += any;
                                }
                        }
                    std::string list;
                    for (auto& [id, n] : ids) if (list.size() < 300) list += " " + std::to_string(id) + "x" + std::to_string(n);
                    Log("imgstat: %s %ux%ux%u nonzero %zu max %.3f ids:%s", name.c_str(), td.Width, td.Height, td.Depth, nonzero, maxv, list.c_str());
                    ctx->Unmap(st, 0);
                }
                st->Release();
            }
        }

        bool RenderShadow(ID3D11Device* dev, ID3D11DeviceContext* ctx)
        {
            ShadowGpu& s = s_shadow;
            s.drawn = false;
            if (!s_active->shadow || s.failed || s_debugNoShadow) return false;
            if (!s.built && !BuildShadow(dev)) { s.Release(); s.failed = true; return false; }
            if (s_active->shadowEntities && !s_debugNoEntities && !ChunkCapture::EntityDraws().empty())
                BakeEntities(dev, ctx, ChunkCapture::EntityDraws()); // before the shadow pass binds its state
            // Everything that can cast a shadow into view, not just the chunks on screen.
            const float reach = PackConst(s_active->cfg, "shadowDistance", 160.f);
            s_shadowReach = reach, s_shadowReachFrame = ChunkCapture::Frame();
            const std::vector<ChunkCapture::Draw>& draws = ShadowCasters(ChunkCapture::Nearby(reach), reach);
            if (draws.empty() || !FillInstances(dev, ctx, s.prog, draws)) return false;
            const PassSource& src = *s_active->shadow;
            const bool newImages = !s_customBuilt;
            EnsureImages(dev, ctx);
            // Writing images from the shadow pass costs a lot (4 ms at 9M triangles, measured): the voxel maps are
            // refreshed when the camera enters another block (they are camera-relative) and every few frames; in
            // between the last ones stay (Iris re-voxelizes every frame; block changes show up a few frames late).
            static float lastCam[3] = {1e9f, 0, 0};
            static uint64_t lastVoxel = 0;
            bool voxelize = !s_custom.empty() && !(s_debugImg & 4);
            if (voxelize)
            {
                float cam[3] = {};
                if (auto it = s_values.find("cameraPositionInt"); it != s_values.end())
                    for (int k = 0; k < 3 && k < it->second.n; ++k) cam[k] = it->second.v[k];
                const bool moved = cam[0] != lastCam[0] || cam[1] != lastCam[1] || cam[2] != lastCam[2];
                voxelize = newImages || moved || s_geoFrame - lastVoxel >= 8 || (s_debugImg & 8);
                if (voxelize) memcpy(lastCam, cam, sizeof(cam)), lastVoxel = s_geoFrame;
            }
            s_voxelizing = voxelize;
            for (auto& [name, im] : s_custom)
                if (im.clear && voxelize)
                {
                    const UINT zu[4] = {};
                    const FLOAT zf[4] = {};
                    if (im.isUint) ctx->ClearUnorderedAccessViewUint(im.uav, zu); else ctx->ClearUnorderedAccessViewFloat(im.uav, zf);
                }

            const float white[4] = {1, 1, 1, 1};
            for (int i = 0; i < 2; ++i) ctx->ClearRenderTargetView(s.rtv[i], white);
            ctx->ClearDepthStencilView(s.dsv, D3D11_CLEAR_DEPTH, 1.f, 0);
            SetGeoMatrices("shadowModelView", "shadowProjection");
            int atlasSlot = BindGeo(ctx, s.prog, "shadow", kShadowSkip);
            ID3D11RenderTargetView* rts[8] = {};
            UINT count = 0;
            for (size_t i = 0; i < src.ps.drawBuffers.size() && i < 8; ++i)
                if (src.ps.drawBuffers[i] < 2) rts[i] = s.rtv[src.ps.drawBuffers[i]], count = (UINT)i + 1;
            SetTargetsWithImages(ctx, count, rts, s.dsv, src);
            ctx->RSSetState(s_geoRaster);
            ctx->OMSetBlendState(nullptr, nullptr, 0xFFFFFFFF);
            ctx->OMSetDepthStencilState(s_geoDepth, 0);
            Viewport(ctx, s.res, s.res);
            for (int layer = 0; layer < 3; ++layer)
            {
                static const float kStage[3] = {8.f, 10.f, 17.f}; // MC_RENDER_STAGE_TERRAIN_SOLID / _CUTOUT / _TRANSLUCENT
                SetF("renderStage", {kStage[layer]});
                SetF("iris_alphaTestRef", {layer == 0 ? -1.f : layer == 1 ? 0.5f : 0.1f}); // cutout: as the camera pass
                SetF("iris_waterLayer", {-1.f}); // the shadow pass keeps every quad
                SetF("iris_waterTint", {1.f, 1.f, 1.f});
                Upload(ctx, s.prog.cbVs, s.prog.vsData, src.vs);
                Upload(ctx, s.prog.cbPs, s.prog.psData, src.ps);
                DrawChunks(dev, ctx, s.prog, draws, layer, atlasSlot);
                if (layer == 1 && ShadowEntities(dev, ctx))
                    atlasSlot = BindGeo(ctx, s.prog, "shadow", kShadowSkip); // back to the chunk program
                if (layer == 1)
                {
                    ID3D11RenderTargetView* none[8] = {};
                    ctx->OMSetRenderTargets(8, none, nullptr);
                    ctx->CopyResource(s.depthTex[1], s.depthTex[0]);
                    SetTargetsWithImages(ctx, count, rts, s.dsv, src);
                }
            }
            UnbindGeo(ctx);
            if (!s_custom.empty())
            {
                ID3D11RenderTargetView* none[8] = {};
                ctx->OMSetRenderTargets(8, none, nullptr); // releases the image UAVs
                TimerMark(ctx, "shadow");
                RunShadowComp(dev, ctx);
                TimerMark(ctx, "shadowcomp (light flood fill)");
                if (s_imgStat) s_imgStat = false, ImageStats(dev, ctx);
            }
            SetFullscreenMatrices();
            SetF("renderStage", {0.f});
            s.drawn = true;
            return true;
        }

        const char* kWaterHlsl = R"(
cbuffer W : register(b0) { float4x4 mvp; float4 info; };
Texture2D<float> waterMask : register(t0);
Texture2D<float> gameDepth : register(t1);
struct I { float4 pos : POSITION; float2 uv : TEXCOORD0; float2 mid : TEXCOORD1; float4 chunk : TEXCOORD2; };
// One point per water vertex at its quad's texture centre (all four vertices of a quad share it).
float4 vsUv(float2 mid : TEXCOORD1) : SV_Position { return float4(mid.x * 2 - 1, 1 - mid.y * 2, 0, 1); }
float4 psOne() : SV_Target { return 1; }
float4 vsFar(I i) : SV_Position
{
    uint w, h;
    waterMask.GetDimensions(w, h);
    // Texture centres often sit exactly on a cell edge: the 2x2 cells around it.
    int2 cell = int2(floor(i.mid * float2(w, h) - 0.5)), lim = int2(w, h) - 1;
    float m = max(max(waterMask.Load(int3(clamp(cell, 0, lim), 0)), waterMask.Load(int3(clamp(cell + int2(1, 0), 0, lim), 0))),
                  max(waterMask.Load(int3(clamp(cell + int2(0, 1), 0, lim), 0)), waterMask.Load(int3(clamp(cell + 1, 0, lim), 0))));
    float4 c = mul(mvp, float4(i.pos.xyz * i.chunk.w + i.chunk.xyz, 1));
    c.y = -c.y;              // GL-oriented targets, like the pack programs
    c.z = (c.z + c.w) * 0.5; // GL clip depth -> D3D
    return m > 0.5 ? c : float4(2, 2, 2, 1);
}
// Distance from GL window depth with the projection's own terms (info.x = m22, info.y = m32; works without a far plane).
float Lin(float d) { return info.y / (d * 2 - 1 + info.x); }
float4 psFar(float4 pos : SV_Position) : SV_Target
{
    float g = gameDepth.Load(int3(int2(pos.xy), 0));
    float a = Lin(pos.z), b = Lin(g);
    // Hidden = the quad lies behind what the game shows. Nearer than the game's depth is fine: these are quads the game
    // drew this frame, and towards the horizon its depth (MSAA sample 0, the water drawn slightly lower than these
    // vertices) reads 4-20 blocks farther at grazing angles (measured).
    float slope = abs(ddx(a)) + abs(ddy(a));
    if (g >= 1 || a - b > 0.1 + 0.004 * b + slope) discard; // the game shows this water quad here
    return 1;
}
)";

        bool BuildWaterShaders(ID3D11Device* dev)
        {
            if (s_farVs) return true;
            auto compile = [&](const char* entry, const char* target, ID3DBlob** out) {
                ID3DBlob* err = nullptr;
                const HRESULT hr = D3DCompile(kWaterHlsl, strlen(kWaterHlsl), "packwater", nullptr, nullptr, entry, target,
                                              D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, out, &err);
                if (FAILED(hr)) Log("shaderpack: water helper %s failed: %s", entry, err ? (const char*)err->GetBufferPointer() : "?");
                SafeRelease(err);
                return SUCCEEDED(hr);
            };
            ID3DBlob *uv = nullptr, *farBlob = nullptr, *b = nullptr;
            bool ok = compile("vsUv", "vs_5_0", &uv) && SUCCEEDED(dev->CreateVertexShader(uv->GetBufferPointer(), uv->GetBufferSize(), nullptr, &s_maskUvVs));
            ok = ok && compile("vsFar", "vs_5_0", &farBlob) && SUCCEEDED(dev->CreateVertexShader(farBlob->GetBufferPointer(), farBlob->GetBufferSize(), nullptr, &s_farVs));
            ok = ok && compile("psOne", "ps_5_0", &b) && SUCCEEDED(dev->CreatePixelShader(b->GetBufferPointer(), b->GetBufferSize(), nullptr, &s_maskOnePs));
            SafeRelease(b);
            ok = ok && compile("psFar", "ps_5_0", &b) && SUCCEEDED(dev->CreatePixelShader(b->GetBufferPointer(), b->GetBufferSize(), nullptr, &s_farPs));
            SafeRelease(b);
            if (ok)
            {
                const D3D11_INPUT_ELEMENT_DESC el[] = {
                    {"POSITION", 0, DXGI_FORMAT_R16G16B16A16_FLOAT, 0, 0, D3D11_INPUT_PER_VERTEX_DATA, 0},
                    {"TEXCOORD", 0, DXGI_FORMAT_R16G16_UNORM, 0, 16, D3D11_INPUT_PER_VERTEX_DATA, 0},
                    {"TEXCOORD", 1, DXGI_FORMAT_R16G16_UNORM, 2, 8, D3D11_INPUT_PER_VERTEX_DATA, 0},
                    {"TEXCOORD", 2, DXGI_FORMAT_R32G32B32A32_FLOAT, 1, 0, D3D11_INPUT_PER_INSTANCE_DATA, 1},
                };
                ok = SUCCEEDED(dev->CreateInputLayout(el, 4, farBlob->GetBufferPointer(), farBlob->GetBufferSize(), &s_farLayout));
                ok = ok && SUCCEEDED(dev->CreateInputLayout(el + 2, 1, uv->GetBufferPointer(), uv->GetBufferSize(), &s_maskUvLayout));
                D3D11_BUFFER_DESC bd{80, D3D11_USAGE_DYNAMIC, D3D11_BIND_CONSTANT_BUFFER, D3D11_CPU_ACCESS_WRITE, 0, 0};
                ok = ok && SUCCEEDED(dev->CreateBuffer(&bd, nullptr, &s_farCb));
            }
            SafeRelease(uv), SafeRelease(farBlob);
            if (!ok)
            {
                SafeRelease(s_maskUvVs), SafeRelease(s_farVs), SafeRelease(s_maskOnePs), SafeRelease(s_farPs);
                SafeRelease(s_farLayout), SafeRelease(s_maskUvLayout), SafeRelease(s_farCb);
            }
            return ok;
        }

        bool MakeMask(ID3D11Device* dev, MaskTarget& m, UINT w, UINT h)
        {
            if (m.tex && m.w == w && m.h == h) return true;
            m.Release();
            if (!MakeTex(dev, w, h, DXGI_FORMAT_R8_UNORM, true, false, &m.tex, &m.srv, &m.rtv)) return m.Release(), false;
            m.w = w, m.h = h;
            return true;
        }

        // Marks the texture centres of the game's water quads in atlas UV space (one cell per 4x4 texels, kept
        // across frames, cleared when the atlas changes): any quad whose texture centre lands in a marked cell is
        // water. Points from the per-quad centres, not triangles: no dependence on the shared index buffer.
        void UpdateWaterUv(ID3D11Device* dev, ID3D11DeviceContext* ctx)
        {
            const std::vector<ChunkCapture::Draw>& draws = ChunkCapture::Draws();
            ID3D11ShaderResourceView* atlas = nullptr;
            for (const ChunkCapture::Draw& d : draws)
                if (d.water && d.atlas) { atlas = d.atlas; break; }
            if (!atlas || !BuildWaterShaders(dev)) return;
            ID3D11Resource* r = nullptr;
            atlas->GetResource(&r);
            D3D11_TEXTURE2D_DESC ad{};
            if (r) static_cast<ID3D11Texture2D*>(r)->GetDesc(&ad), r->Release();
            if (!ad.Width || !MakeMask(dev, s_waterUv, std::max(1u, ad.Width / 4), std::max(1u, ad.Height / 4))) return;
            if (atlas != s_waterUvAtlas)
            {
                const float zero[4] = {};
                ctx->ClearRenderTargetView(s_waterUv.rtv, zero);
                SafeRelease(s_waterUvAtlas);
                s_waterUvAtlas = atlas, atlas->AddRef();
                ++s_waterAtlasGeneration;
                ChunkMesh::InvalidateMaterials();
            }
            bool drawing = false;
            for (const ChunkCapture::Draw& d : draws)
            {
                if (!d.water || d.atlas != atlas || d.count % 6) continue;
                ID3D11Buffer* extras = ChunkMesh::Extras(dev, ctx, d.vb);
                if (!extras || !ChunkMesh::NewWaterRange(d, s_waterAtlasGeneration)) continue;
                if (!drawing)
                {
                    drawing = true;
                    ctx->OMSetRenderTargets(1, &s_waterUv.rtv, nullptr);
                    ctx->IASetInputLayout(s_maskUvLayout);
                    ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_POINTLIST);
                    ctx->VSSetShader(s_maskUvVs, nullptr, 0);
                    ctx->PSSetShader(s_maskOnePs, nullptr, 0);
                    ctx->RSSetState(s_geoRaster);
                    ctx->OMSetBlendState(nullptr, nullptr, 0xFFFFFFFF);
                    ctx->OMSetDepthStencilState(s_noDepth, 0);
                    Viewport(ctx, s_waterUv.w, s_waterUv.h);
                }
                ChunkMesh::InvalidateMaterials();
                ID3D11Buffer* vbs[3] = {d.vb, nullptr, extras};
                UINT strides[3] = {20, 16, ChunkMesh::kStride}, offsets[3] = {d.vbOffset, 0, d.vbOffset / 20 * ChunkMesh::kStride};
                ctx->IASetVertexBuffers(0, 3, vbs, strides, offsets);
                // Quads are 4 consecutive vertices (indices 1 2 0 0 2 3 per quad).
                ctx->Draw(d.count / 6 * 4, (UINT)((int)d.base + (int)(d.start / 6 * 4)));
            }
            if (!drawing) return;
            ID3D11RenderTargetView* none = nullptr;
            ctx->OMSetRenderTargets(1, &none, nullptr);
            ID3D11Buffer* nullVb[3] = {};
            UINT zero[3] = {};
            ctx->IASetVertexBuffers(0, 3, nullVb, zero, zero);
            ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        }

        // iris_blockIds: every block face's atlas rectangle filled with its block.properties id (cells whose centre
        // lies inside). Rebuilt when the atlas changes (resource pack switch rebuilds atlas + UVs).
        void UpdateBlockIds(ID3D11Device* dev)
        {
            if (s_active->cfg.blockIds.empty()) return;
            ID3D11ShaderResourceView* atlas = nullptr;
            for (const ChunkCapture::Draw& d : ChunkCapture::Draws())
                if (d.atlas) { atlas = d.atlas; break; }
            if (!atlas || (atlas == s_blockIdAtlas && s_blockIdSrv)) return;
            if (GetTickCount64() < s_blockIdRetry) return;
            ID3D11Resource* r = nullptr;
            atlas->GetResource(&r);
            D3D11_TEXTURE2D_DESC ad{};
            if (r) static_cast<ID3D11Texture2D*>(r)->GetDesc(&ad), r->Release();
            if (!ad.Width || !ad.Height) return;
            int named = 0;
            const std::vector<BlockIds::Rect> rects = BlockIds::AtlasRects(s_active->cfg.blockIds, &named);
            if (rects.empty())
            {
                s_blockIdRetry = GetTickCount64() + 2000; // block graphics not loaded yet
                return;
            }
            // Blocks Java draws in its translucent layer (gbuffers_water under Iris) but Bedrock 1.1.5 in the opaque one
            // (ice, slime): stored negated, so the terrain pass leaves them to the water pass (iris_waterLayer).
            std::set<int> javaTranslucent;
            for (const char* name : {"ice", "frosted_ice", "slime", "portal", "stained_glass", "stained_glass_pane"})
            {
                auto it = s_active->cfg.blockIds.find(name);
                if (it != s_active->cfg.blockIds.end()) javaTranslucent.insert(it->second);
            }
            const UINT w = std::max(1u, ad.Width / 4), h = std::max(1u, ad.Height / 4);
            std::vector<float> cells((size_t)w * h, 0.f);
            for (const BlockIds::Rect& rc : rects)
            {
                const float id = javaTranslucent.count(rc.id) ? -(float)rc.id : (float)rc.id;
                const int x0 = std::max(0, (int)std::ceil(rc.u0 * w - 0.5f)), x1 = std::min((int)w - 1, (int)std::floor(rc.u1 * w - 0.5f));
                const int y0 = std::max(0, (int)std::ceil(rc.v0 * h - 0.5f)), y1 = std::min((int)h - 1, (int)std::floor(rc.v1 * h - 0.5f));
                for (int y = y0; y <= y1; ++y)
                    for (int x = x0; x <= x1; ++x) cells[(size_t)y * w + x] = id;
            }
            SafeRelease(s_blockIdSrv), SafeRelease(s_blockIdTex);
            D3D11_TEXTURE2D_DESC td{};
            td.Width = w, td.Height = h, td.MipLevels = 1, td.ArraySize = 1, td.Format = DXGI_FORMAT_R32_FLOAT;
            td.SampleDesc.Count = 1, td.Usage = D3D11_USAGE_IMMUTABLE, td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
            D3D11_SUBRESOURCE_DATA init{cells.data(), w * 4, 0};
            if (FAILED(dev->CreateTexture2D(&td, &init, &s_blockIdTex)) || FAILED(dev->CreateShaderResourceView(s_blockIdTex, nullptr, &s_blockIdSrv)))
                return SafeRelease(s_blockIdTex), void(s_blockIdRetry = GetTickCount64() + 2000);
            SafeRelease(s_blockIdAtlas);
            atlas->AddRef(), s_blockIdAtlas = atlas; // a freed one's address can come back as another atlas
            ChunkMesh::InvalidateMaterials();
            Log("shaderpack: block ids: %d blocks named, %zu face rectangles, atlas %ux%u", named, rects.size(), ad.Width, ad.Height);
        }

        // Screen pixels where the game shows a water quad of its opaque layer (s_farWater, GL orientation).
        void FarWater(ID3D11Device* dev, ID3D11DeviceContext* ctx, const std::vector<ChunkCapture::Draw>& draws)
        {
            s_farWaterValid = false;
            static int frames = 0;
            if (frames++ == 60)
                Log("shaderpack: far water: ready %d mask %d shaders %d", WaterReady(), s_waterUv.srv != nullptr, s_farVs != nullptr);
            if (!s_hasFarWater || !WaterReady() || !s_waterUv.srv || !s_farVs || !MakeMask(dev, s_farWater, s_w, s_h)) return;
            if (!s_farInstances || s_farInstanceCap < draws.size())
            {
                SafeRelease(s_farInstances);
                s_farInstanceCap = (UINT)draws.size() + 512;
                D3D11_BUFFER_DESC bd{s_farInstanceCap * 16, D3D11_USAGE_DYNAMIC, D3D11_BIND_VERTEX_BUFFER, D3D11_CPU_ACCESS_WRITE, 0, 0};
                if (FAILED(dev->CreateBuffer(&bd, nullptr, &s_farInstances))) return void(s_farInstanceCap = 0);
            }
            D3D11_MAPPED_SUBRESOURCE map;
            if (FAILED(ctx->Map(s_farInstances, 0, D3D11_MAP_WRITE_DISCARD, 0, &map))) return;
            for (size_t i = 0; i < draws.size(); ++i) memcpy(static_cast<float*>(map.pData) + i * 4, draws[i].origin, 16);
            ctx->Unmap(s_farInstances, 0);
            if (SUCCEEDED(ctx->Map(s_farCb, 0, D3D11_MAP_WRITE_DISCARD, 0, &map)))
            {
                float* f = static_cast<float*>(map.pData);
                Mul(s_values["gbufferProjection"].v, s_values["gbufferModelView"].v, f);
                f[16] = s_values["gbufferProjection"].v[10], f[17] = s_values["gbufferProjection"].v[14], f[18] = f[19] = 0;
                ctx->Unmap(s_farCb, 0);
            }
            const float zero[4] = {};
            ctx->ClearRenderTargetView(s_farWater.rtv, zero);
            ctx->OMSetRenderTargets(1, &s_farWater.rtv, nullptr);
            ctx->IASetInputLayout(s_farLayout);
            ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
            ctx->VSSetShader(s_farVs, nullptr, 0);
            ctx->PSSetShader(s_farPs, nullptr, 0);
            ctx->VSSetConstantBuffers(0, 1, &s_farCb);
            ctx->PSSetConstantBuffers(0, 1, &s_farCb);
            ID3D11ShaderResourceView* vsIn[1] = {s_waterUv.srv};
            ctx->VSSetShaderResources(0, 1, vsIn);
            ID3D11ShaderResourceView* psIn[2] = {nullptr, s_depth1Srv};
            ctx->PSSetShaderResources(0, 2, psIn);
            ctx->RSSetState(s_geoRaster);
            ctx->OMSetBlendState(nullptr, nullptr, 0xFFFFFFFF);
            ctx->OMSetDepthStencilState(s_noDepth, 0);
            Viewport(ctx, s_w, s_h);
            ChunkIndices indices;
            for (size_t i = 0; i < draws.size(); ++i)
            {
                const ChunkCapture::Draw& d = draws[i];
                if (!d.distant || !(s_materials[i] & ChunkMesh::Water)) continue;
                ID3D11Buffer* extras = ChunkMesh::Extras(dev, ctx, d.vb);
                if (!extras) continue;
                ID3D11Buffer* vbs[3] = {d.vb, s_farInstances, extras};
                UINT strides[3] = {20, 16, ChunkMesh::kStride}, offsets[3] = {d.vbOffset, 0, d.vbOffset / 20 * ChunkMesh::kStride};
                ctx->IASetVertexBuffers(0, 3, vbs, strides, offsets);
                indices.Bind(ctx, d);
                ctx->DrawIndexedInstanced(d.count, 1, d.start, d.base, (UINT)i);
            }
            ID3D11ShaderResourceView* nullSrv[2] = {};
            ctx->VSSetShaderResources(0, 1, nullSrv);
            ctx->PSSetShaderResources(0, 2, nullSrv);
            UnbindGeo(ctx);
            s_farWaterValid = true;
        }

        bool s_dumpWaterMask = false;
        // dev (clawz.page "atlasdump:<block name>"): the in-game atlas texels (mip 0) down the middle column of each
        // face rectangle of that block, as RGBA.
        std::string s_dumpAtlasBlock;
        void DumpAtlas(ID3D11Device* dev, ID3D11DeviceContext* ctx)
        {
            const std::string name = s_dumpAtlasBlock;
            s_dumpAtlasBlock.clear();
            ID3D11ShaderResourceView* atlas = nullptr;
            for (const ChunkCapture::Draw& d : ChunkCapture::Draws())
                if (d.atlas && !d.translucent) { atlas = d.atlas; break; }
            if (!atlas) return Log("atlasdump: no atlas");
            ID3D11Resource* r = nullptr;
            atlas->GetResource(&r);
            D3D11_TEXTURE2D_DESC d{};
            static_cast<ID3D11Texture2D*>(r)->GetDesc(&d);
            Log("atlasdump: atlas %ux%u format %d mips %u", d.Width, d.Height, (int)d.Format, d.MipLevels);
            D3D11_TEXTURE2D_DESC sd = d;
            sd.MipLevels = 1, sd.ArraySize = 1, sd.Usage = D3D11_USAGE_STAGING, sd.BindFlags = 0, sd.CPUAccessFlags = D3D11_CPU_ACCESS_READ, sd.MiscFlags = 0;
            ID3D11Texture2D* st = nullptr;
            if (FAILED(dev->CreateTexture2D(&sd, nullptr, &st))) return r->Release(), Log("atlasdump: staging failed");
            ctx->CopySubresourceRegion(st, 0, 0, 0, 0, r, 0, nullptr);
            r->Release();
            D3D11_MAPPED_SUBRESOURCE m;
            if (d.Format == DXGI_FORMAT_R8G8B8A8_UNORM || d.Format == DXGI_FORMAT_B8G8R8A8_UNORM)
                if (SUCCEEDED(ctx->Map(st, 0, D3D11_MAP_READ, 0, &m)))
                {
                    int shown = 0;
                    std::set<std::pair<float, float>> seen;
                    for (const BlockIds::Rect& rc : BlockIds::AtlasRects({{name, 1}}))
                    {
                        if (!seen.insert({rc.u0, rc.v0}).second) continue;
                        if (shown++ >= 6) break;
                        const UINT x = (UINT)((rc.u0 + rc.u1) * 0.5f * d.Width);
                        std::string line;
                        for (UINT y = (UINT)(rc.v0 * d.Height); y < (UINT)(rc.v1 * d.Height) && y < d.Height; y += 2)
                        {
                            const uint8_t* px = static_cast<const uint8_t*>(m.pData) + y * m.RowPitch + x * 4;
                            char t[40];
                            snprintf(t, sizeof t, " %u/%u/%u/%u", px[0], px[1], px[2], px[3]);
                            line += t;
                        }
                        Log("atlasdump: %s rect %.4f,%.4f-%.4f,%.4f:%s", name.c_str(), rc.u0, rc.v0, rc.u1, rc.v1, line.c_str());
                    }
                    ctx->Unmap(st, 0);
                }
            st->Release();
        }

        // dev (clawz.page "quadstats:<block>[,<block>...]"): the game's baked vertex data of the captured chunk quads
        // whose texture belongs to those blocks, averaged per face direction (colour rgba, lightmap block/sky).
        std::string s_quadStats;
        float HalfToFloat(uint16_t h)
        {
            const uint32_t s = (h & 0x8000u) << 16, e = (h >> 10) & 0x1F, m = h & 0x3FF;
            uint32_t f = e == 0 ? s : e == 31 ? s | 0x7F800000 | (m << 13) : s | ((e + 112) << 23) | (m << 13);
            float out;
            memcpy(&out, &f, 4);
            return e == 0 ? (s ? -1.f : 1.f) * m / 16777216.f : out;
        }
        void QuadStats(ID3D11Device* dev, ID3D11DeviceContext* ctx)
        {
            std::string list = s_quadStats;
            s_quadStats.clear();
            std::stringstream ss(list);
            std::string name;
            while (std::getline(ss, name, ','))
            {
                const std::vector<BlockIds::Rect> rects = BlockIds::AtlasRects({{name, 1}});
                double sum[6][7] = {};
                int quads = 0, draws = 0;
                int byLayer[4] = {}; // solid, cutout, translucent, water material
                for (const ChunkCapture::Draw& dr : ChunkCapture::Draws())
                {
                    if (dr.count % 6 || draws >= 4000) continue;
                    const int layer = dr.water ? 3 : dr.translucent ? 2 : dr.cutout ? 1 : 0;
                    ++draws;
                    const UINT first = (UINT)((int)dr.base + (int)(dr.start / 6 * 4)) + dr.vbOffset / 20, verts = dr.count / 6 * 4;
                    D3D11_BUFFER_DESC bd{verts * 20, D3D11_USAGE_STAGING, 0, D3D11_CPU_ACCESS_READ, 0, 0};
                    ID3D11Buffer* sb = nullptr;
                    if (FAILED(dev->CreateBuffer(&bd, nullptr, &sb))) continue;
                    D3D11_BOX box{first * 20, 0, 0, first * 20 + verts * 20, 1, 1};
                    ctx->CopySubresourceRegion(sb, 0, 0, 0, 0, dr.vb, 0, &box);
                    D3D11_MAPPED_SUBRESOURCE m;
                    if (SUCCEEDED(ctx->Map(sb, 0, D3D11_MAP_READ, 0, &m)))
                    {
                        const uint8_t* v = static_cast<const uint8_t*>(m.pData);
                        for (UINT q = 0; q < verts / 4; ++q)
                        {
                            const uint8_t* qv = v + q * 80;
                            float u = 0, w = 0, p[4][3];
                            for (int k = 0; k < 4; ++k)
                            {
                                const uint16_t* h = reinterpret_cast<const uint16_t*>(qv + k * 20);
                                for (int c = 0; c < 3; ++c) p[k][c] = HalfToFloat(h[c]);
                                const uint16_t* t = reinterpret_cast<const uint16_t*>(qv + k * 20 + 16);
                                u += t[0] / 65535.f * 0.25f, w += t[1] / 65535.f * 0.25f;
                            }
                            bool hit = false;
                            for (const BlockIds::Rect& r : rects) hit = hit || (u > r.u0 && u < r.u1 && w > r.v0 && w < r.v1);
                            if (!hit) continue;
                            ++byLayer[layer];
                            float e1[3], e2[3], n[3];
                            for (int c = 0; c < 3; ++c) e1[c] = p[1][c] - p[0][c], e2[c] = p[2][c] - p[0][c];
                            n[0] = e1[1] * e2[2] - e1[2] * e2[1], n[1] = e1[2] * e2[0] - e1[0] * e2[2], n[2] = e1[0] * e2[1] - e1[1] * e2[0];
                            int axis = std::fabs(n[0]) > std::fabs(n[1]) ? (std::fabs(n[0]) > std::fabs(n[2]) ? 0 : 2) : (std::fabs(n[1]) > std::fabs(n[2]) ? 1 : 2);
                            const int dir = axis * 2 + (n[axis] > 0 ? 0 : 1);
                            for (int k = 0; k < 4; ++k)
                            {
                                const uint8_t* c = qv + k * 20 + 12;
                                const uint16_t* lm = reinterpret_cast<const uint16_t*>(qv + k * 20 + 8);
                                for (int c4 = 0; c4 < 4; ++c4) sum[dir][c4] += c[c4] / 255.0;
                                sum[dir][4] += lm[0] / 65535.0, sum[dir][5] += lm[1] / 65535.0, sum[dir][6] += 1;
                            }
                            ++quads;
                        }
                        ctx->Unmap(sb, 0);
                    }
                    sb->Release();
                }
                static const char* kDir[6] = {"+x", "-x", "+y", "-y", "+z", "-z"};
                Log("quadstats: %s: %d quads in %d draws (winding sign arbitrary); layers solid %d cutout %d translucent %d water %d", name.c_str(),
                    quads, draws, byLayer[0], byLayer[1], byLayer[2], byLayer[3]);
                for (int d = 0; d < 6; ++d)
                    if (sum[d][6] > 0)
                        Log("quadstats:   %s colour %.3f %.3f %.3f %.3f lightmap %.3f %.3f (%d verts)", kDir[d], sum[d][0] / sum[d][6], sum[d][1] / sum[d][6],
                            sum[d][2] / sum[d][6], sum[d][3] / sum[d][6], sum[d][4] / sum[d][6], sum[d][5] / sum[d][6], (int)sum[d][6]);
            }
        }

        void DumpWaterMask(ID3D11Device* dev, ID3D11DeviceContext* ctx)
        {
            s_dumpWaterMask = false;
            if (!s_waterUv.tex) return Log("watermask: none");
            D3D11_TEXTURE2D_DESC d;
            s_waterUv.tex->GetDesc(&d);
            d.Usage = D3D11_USAGE_STAGING, d.BindFlags = 0, d.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
            ID3D11Texture2D* st = nullptr;
            if (FAILED(dev->CreateTexture2D(&d, nullptr, &st))) return;
            ctx->CopyResource(st, s_waterUv.tex);
            D3D11_MAPPED_SUBRESOURCE m;
            if (SUCCEEDED(ctx->Map(st, 0, D3D11_MAP_READ, 0, &m)))
            {
                std::string cells;
                int n = 0;
                for (UINT y = 0; y < d.Height; ++y)
                    for (UINT x = 0; x < d.Width; ++x)
                        if (static_cast<const uint8_t*>(m.pData)[y * m.RowPitch + x] && n++ < 40) cells += " " + std::to_string(x) + "," + std::to_string(y);
                ctx->Unmap(st, 0);
                Log("watermask: %ux%u, %d cells:%s", d.Width, d.Height, n, cells.c_str());
            }
            st->Release();
            // One water quad: raw UVs and the stored centre.
            for (const ChunkCapture::Draw& dr : ChunkCapture::Draws())
            {
                if (!dr.water) continue;
                ID3D11Buffer* extras = ChunkMesh::Extras(dev, ctx, dr.vb);
                const UINT first = (UINT)((int)dr.base + (int)(dr.start / 6 * 4)) + dr.vbOffset / 20;
                auto grab = [&](ID3D11Buffer* b, UINT offset, UINT size, std::vector<uint8_t>& out) {
                    D3D11_BUFFER_DESC bd{size, D3D11_USAGE_STAGING, 0, D3D11_CPU_ACCESS_READ, 0, 0};
                    ID3D11Buffer* sb = nullptr;
                    if (!b || FAILED(dev->CreateBuffer(&bd, nullptr, &sb))) return;
                    D3D11_BOX box{offset, 0, 0, offset + size, 1, 1};
                    ctx->CopySubresourceRegion(sb, 0, 0, 0, 0, b, 0, &box);
                    D3D11_MAPPED_SUBRESOURCE mm;
                    if (SUCCEEDED(ctx->Map(sb, 0, D3D11_MAP_READ, 0, &mm)))
                        out.assign(static_cast<uint8_t*>(mm.pData), static_cast<uint8_t*>(mm.pData) + size), ctx->Unmap(sb, 0);
                    sb->Release();
                };
                std::vector<uint8_t> v, e;
                grab(dr.vb, first * 20, 80, v);
                grab(extras, first * ChunkMesh::kStride, 4 * ChunkMesh::kStride, e);
                D3D11_BUFFER_DESC vd{};
                dr.vb->GetDesc(&vd);
                Log("watermask: draw vb %p %u B usage %d offset %u base %d start %u count %u first vertex %u", (void*)dr.vb, vd.ByteWidth, (int)vd.Usage,
                    dr.vbOffset, dr.base, dr.start, dr.count, first);
                for (int k = 0; k < 4 && v.size() == 80 && e.size() == 48; ++k)
                {
                    uint16_t u = 0, w = 0, mu = 0, mv = 0;
                    memcpy(&u, &v[k * 20 + 16], 2), memcpy(&w, &v[k * 20 + 18], 2), memcpy(&mu, &e[k * 12 + 8], 2), memcpy(&mv, &e[k * 12 + 10], 2);
                    Log("watermask:   v%d uv %.4f %.4f mid %.4f %.4f", k, u / 65535.f, w / 65535.f, mu / 65535.f, mv / 65535.f);
                }
                break;
            }
            // Distant opaque-layer quads with a bluish (water) tint: their texture cells.
            std::map<std::pair<int, int>, int> cellsFar;
            int scanned = 0;
            for (const ChunkCapture::Draw& dr : ChunkCapture::Draws())
            {
                if (dr.translucent || dr.cutout) continue;
                const float dist = std::sqrt(dr.origin[0] * dr.origin[0] + dr.origin[2] * dr.origin[2]);
                if (dist < 120.f || scanned >= 40) continue;
                ++scanned;
                const UINT first = (UINT)((int)dr.base + (int)(dr.start / 6 * 4)) + dr.vbOffset / 20, count = dr.count / 6 * 4;
                D3D11_BUFFER_DESC bd{count * 20, D3D11_USAGE_STAGING, 0, D3D11_CPU_ACCESS_READ, 0, 0};
                ID3D11Buffer* sb = nullptr;
                if (!count || FAILED(dev->CreateBuffer(&bd, nullptr, &sb))) continue;
                D3D11_BOX box{first * 20, 0, 0, first * 20 + count * 20, 1, 1};
                ctx->CopySubresourceRegion(sb, 0, 0, 0, 0, dr.vb, 0, &box);
                D3D11_MAPPED_SUBRESOURCE mm;
                if (SUCCEEDED(ctx->Map(sb, 0, D3D11_MAP_READ, 0, &mm)))
                {
                    const uint8_t* q = static_cast<const uint8_t*>(mm.pData);
                    for (UINT k = 0; k + 3 < count; k += 4)
                    {
                        const uint8_t* c = q + k * 20 + 12;
                        if (c[2] < c[0] + 30) continue; // not bluish
                        float mu = 0, mv = 0;
                        for (int j = 0; j < 4; ++j)
                        {
                            uint16_t u, w;
                            memcpy(&u, q + (k + j) * 20 + 16, 2), memcpy(&w, q + (k + j) * 20 + 18, 2);
                            mu += u / 65535.f / 4, mv += w / 65535.f / 4;
                        }
                        ++cellsFar[{(int)(mu * 256), (int)(mv * 256)}];
                    }
                    ctx->Unmap(sb, 0);
                }
                sb->Release();
            }
            std::string list;
            for (auto& [c, n] : cellsFar) list += " " + std::to_string(c.first) + "," + std::to_string(c.second) + "x" + std::to_string(n);
            Log("watermask: far opaque bluish quads in %d draws:%s", scanned, list.c_str());
        }

        bool WaterReady()
        {
            return s_active && s_active->water && !s_terrain.water.failed && s_depth1Valid && !s_debugNoWater;
        }

        // gbuffers_terrain over the imported game image: the pack shades the terrain the game drew (own depth);
        // pixels where its surface isn't the one the game shows (entities, hand, water for now) are put back.
        bool BakeInit(ID3D11Device* dev)
        {
            BakeGpu& b = s_bake;
            if (b.ready || b.failed) return b.ready;
            b.failed = true;
            const UINT n = BakeGpu::kMax;
            D3D11_TEXTURE2D_DESC td{n, n, 1, 1, DXGI_FORMAT_R8G8B8A8_UNORM, {1, 0}, D3D11_USAGE_DEFAULT, D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE, 0, 0};
            if (FAILED(dev->CreateTexture2D(&td, nullptr, &b.color)) || FAILED(dev->CreateRenderTargetView(b.color, nullptr, &b.rtv)) ||
                FAILED(dev->CreateShaderResourceView(b.color, nullptr, &b.colorSrv)))
                return false;
            td.Format = DXGI_FORMAT_R32_TYPELESS, td.BindFlags = D3D11_BIND_DEPTH_STENCIL | D3D11_BIND_SHADER_RESOURCE;
            D3D11_DEPTH_STENCIL_VIEW_DESC dd{DXGI_FORMAT_D32_FLOAT, D3D11_DSV_DIMENSION_TEXTURE2D};
            D3D11_SHADER_RESOURCE_VIEW_DESC sd{DXGI_FORMAT_R32_FLOAT, D3D11_SRV_DIMENSION_TEXTURE2D};
            sd.Texture2D.MipLevels = 1;
            if (FAILED(dev->CreateTexture2D(&td, nullptr, &b.depth)) || FAILED(dev->CreateDepthStencilView(b.depth, &dd, &b.dsv)) ||
                FAILED(dev->CreateShaderResourceView(b.depth, &sd, &b.depthSrv)))
                return false;
            // Quad in the entity vertex format (half4 position = clip space, snorm8 normal up, unorm16 uv).
            struct V { uint16_t x, y, z, w; int8_t n[4]; uint16_t u, v; };
            const uint16_t m1 = 0xBC00, p1 = 0x3C00, half = 0x3800;
            const V q[6] = {{m1, p1, half, p1, {0, 127, 0, 0}, 0, 0},           {p1, p1, half, p1, {0, 127, 0, 0}, 65535, 0},
                            {m1, m1, half, p1, {0, 127, 0, 0}, 0, 65535},       {m1, m1, half, p1, {0, 127, 0, 0}, 0, 65535},
                            {p1, p1, half, p1, {0, 127, 0, 0}, 65535, 0},       {p1, m1, half, p1, {0, 127, 0, 0}, 65535, 65535}};
            D3D11_BUFFER_DESC bd{sizeof q, D3D11_USAGE_IMMUTABLE, D3D11_BIND_VERTEX_BUFFER, 0, 0, 0};
            D3D11_SUBRESOURCE_DATA init{q};
            if (FAILED(dev->CreateBuffer(&bd, &init, &b.quad))) return false;
            // The same quad in the flat-item format (stride 20: white vertex colour before the uv).
            struct V20 { uint16_t x, y, z, w; int8_t n[4]; uint8_t c[4]; uint16_t u, v; };
            V20 q20[6];
            for (int i = 0; i < 6; ++i)
                q20[i] = {q[i].x, q[i].y, q[i].z, q[i].w, {0, 127, 0, 0}, {255, 255, 255, 255}, q[i].u, q[i].v};
            D3D11_BUFFER_DESC bd20{sizeof q20, D3D11_USAGE_IMMUTABLE, D3D11_BIND_VERTEX_BUFFER, 0, 0, 0};
            D3D11_SUBRESOURCE_DATA init20{q20};
            if (FAILED(dev->CreateBuffer(&bd20, &init20, &b.quad20))) return false;
            // Constants: [0] EntityConstants, [1] PerFrameConstants, [2] WorldConstants, [3] zeros (the game's slots).
            std::vector<float> data[4];
            for (auto& v : data) v.assign(64, 0.f);
            auto set = [&](int slot, const char* buffer, const char* name, std::initializer_list<float> vals) {
                const uint32_t off = Game::ShaderConstantOffset(buffer, name);
                if (off == ~0u || off / 4 + vals.size() > 64) return Log("shaderpack: entity bake: no %s.%s", buffer, name), false;
                std::copy(vals.begin(), vals.end(), data[slot].begin() + off / 4);
                return true;
            };
            const float id[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
            bool ok = set(0, "EntityConstants", "TILE_LIGHT_COLOR", {1, 1, 1, 1});
            set(0, "EntityConstants", "UV_ANIM", {0, 0, 1, 1});
            set(0, "EntityConstants", "GLINT_UV_SCALE", {1, 1, 1, 1});
            ok = ok && set(1, "PerFrameConstants", "FOG_CONTROL", {2, 3}) && set(1, "PerFrameConstants", "RENDER_DISTANCE", {1});
            for (const char* m : {"WORLDVIEWPROJ", "WORLD", "WORLDVIEW", "PROJ"})
                ok = ok && set(2, "WorldConstants", m, {id[0], id[1], id[2], id[3], id[4], id[5], id[6], id[7], id[8], id[9], id[10], id[11], id[12], id[13], id[14], id[15]});
            if (!ok) return false;
            s_bakeChangeOffset = Game::ShaderConstantOffset("EntityConstants", "CHANGE_COLOR");
            if (s_bakeChangeOffset == ~0u || s_bakeChangeOffset / 4 + 4 > 64) return false;
            for (int i = 0; i < 4; ++i)
            {
                D3D11_BUFFER_DESC cd{256, i == 0 ? D3D11_USAGE_DYNAMIC : D3D11_USAGE_IMMUTABLE, D3D11_BIND_CONSTANT_BUFFER,
                                     i == 0 ? (UINT)D3D11_CPU_ACCESS_WRITE : 0u, 0, 0};
                D3D11_SUBRESOURCE_DATA cinit{data[i].data()};
                if (FAILED(dev->CreateBuffer(&cd, &cinit, &b.cb[i]))) return false;
            }
            s_bakeEntity = data[0];
            b.failed = false;
            return b.ready = true;
        }

        // The part's albedo texture (see BakeKey); the raw texture when it can't be baked.
        ID3D11ShaderResourceView* BakeEntity(ID3D11Device* dev, ID3D11DeviceContext* ctx, const ChunkCapture::EntityDraw& d)
        {
            if (!d.vs || !d.ps || !d.layout || !BakeInit(dev)) return d.tex;
            BakeKey key{d.vs, d.ps, d.tex, d.tex1, d.tex2, {d.change[0], d.change[1], d.change[2], d.change[3]}};
            auto it = s_bakes.find(key);
            if (it != s_bakes.end())
            {
                it->second.used = s_geoFrame;
                return it->second.srv ? it->second.srv : d.tex;
            }
            BakeEntry& e = s_bakes[key];
            e.used = s_geoFrame;
            e.hold = d.tex, d.tex->AddRef();
            UINT w = 0, h = 0;
            {
                ID3D11Resource* r = nullptr;
                d.tex->GetResource(&r);
                ID3D11Texture2D* t2 = nullptr;
                if (r && SUCCEEDED(r->QueryInterface(&t2)))
                {
                    D3D11_TEXTURE2D_DESC td;
                    t2->GetDesc(&td);
                    w = td.Width, h = td.Height;
                    t2->Release();
                }
                SafeRelease(r);
            }
            if (!w || !h || w > BakeGpu::kMax || h > BakeGpu::kMax) return d.tex;
            D3D11_TEXTURE2D_DESC td{w, h, 1, 1, DXGI_FORMAT_R8G8B8A8_UNORM, {1, 0}, D3D11_USAGE_DEFAULT, D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE, 0, 0};
            ID3D11RenderTargetView* rtv = nullptr;
            if (FAILED(dev->CreateTexture2D(&td, nullptr, &e.tex)) || FAILED(dev->CreateShaderResourceView(e.tex, nullptr, &e.srv)) ||
                FAILED(dev->CreateRenderTargetView(e.tex, nullptr, &rtv)))
            {
                SafeRelease(e.srv), SafeRelease(e.tex);
                return d.tex;
            }
            BakeGpu& b = s_bake;
            // The dye colour.
            memcpy(s_bakeEntity.data() + s_bakeChangeOffset / 4, d.change, 16);
            D3D11_MAPPED_SUBRESOURCE map;
            if (SUCCEEDED(ctx->Map(b.cb[0], 0, D3D11_MAP_WRITE_DISCARD, 0, &map))) memcpy(map.pData, s_bakeEntity.data(), 256), ctx->Unmap(b.cb[0], 0);
            // The game's material over the quad.
            const float clear[4] = {};
            ctx->ClearRenderTargetView(b.rtv, clear);
            ctx->ClearDepthStencilView(b.dsv, D3D11_CLEAR_DEPTH, 1.f, 0);
            ID3D11ShaderResourceView* none[16] = {};
            ctx->PSSetShaderResources(0, 16, none);
            ctx->OMSetRenderTargets(1, &b.rtv, b.dsv);
            ctx->IASetInputLayout(d.layout);
            ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
            const UINT stride = d.stride, offset = 0;
            ctx->IASetVertexBuffers(0, 1, d.stride == 20 ? &b.quad20 : &b.quad, &stride, &offset);
            ctx->VSSetShader(d.vs, nullptr, 0);
            ctx->PSSetShader(d.ps, nullptr, 0);
            ctx->GSSetShader(nullptr, nullptr, 0);
            ctx->VSSetConstantBuffers(0, 4, b.cb);
            ctx->PSSetConstantBuffers(0, 4, b.cb);
            ID3D11ShaderResourceView* srv[3] = {d.tex, d.tex1, d.tex2};
            ctx->PSSetShaderResources(0, 3, srv);
            ID3D11SamplerState* smp[3];
            for (int i = 0; i < 3; ++i) smp[i] = d.samplers[i] ? d.samplers[i] : s_pointClamp;
            ctx->PSSetSamplers(0, 3, smp);
            ctx->OMSetBlendState(nullptr, nullptr, 0xFFFFFFFF);
            ctx->OMSetDepthStencilState(s_geoDepth, 0);
            ctx->RSSetState(s_cullRaster[0]);
            Viewport(ctx, w, h);
            ctx->Draw(6, 0);
            // Colour + coverage into the entry.
            ctx->OMSetRenderTargets(1, &rtv, nullptr);
            ctx->IASetInputLayout(nullptr);
            ctx->VSSetShader(s_blitVs, nullptr, 0);
            ctx->PSSetShader(s_bakeFinalPs, nullptr, 0);
            ctx->PSSetShaderResources(0, 3, none);
            ID3D11ShaderResourceView* in[2] = {b.colorSrv, b.depthSrv};
            ctx->PSSetShaderResources(14, 2, in);
            ctx->OMSetDepthStencilState(s_noDepth, 0);
            ctx->RSSetState(s_raster);
            ctx->Draw(3, 0);
            ctx->PSSetShaderResources(14, 2, none);
            ctx->OMSetRenderTargets(0, nullptr, nullptr);
            rtv->Release();
            return e.srv;
        }

        // Drops bakes unused for a while (textures change, dyes change, mobs leave).
        void TrimBakes(bool all)
        {
            for (auto it = s_bakes.begin(); it != s_bakes.end();)
                if (all || s_geoFrame - it->second.used > 600)
                {
                    SafeRelease(it->second.srv), SafeRelease(it->second.tex), SafeRelease(it->second.hold);
                    it = s_bakes.erase(it);
                }
                else
                    ++it;
        }

        // gbuffers_entities on the game's entity model parts, into the terrain pass's targets and depth (after the
        // terrain: hidden parts fail the depth test). Instance data per part: its matrix to camera-relative world
        // space = R^T x WORLDVIEW (R = the view rotation; the pack's gbufferModelView puts R back), the lightmap
        // from the game's brightness, no dye. TODO-VERIFY lightmap: TILE_LIGHT_COLOR mixes sky and block light
        // (taken as sky light here); dyed parts (CHANGE_COLOR) keep the texture's colour.
        // Per frame: every part's albedo (BakeEntity; binds the game's material, so before a pass sets its state).
        std::vector<ID3D11ShaderResourceView*> s_entityAlbedo;
        uint64_t s_entityAlbedoFrame = ~0ull;
        void BakeEntities(ID3D11Device* dev, ID3D11DeviceContext* ctx, const std::vector<ChunkCapture::EntityDraw>& draws)
        {
            if (s_entityAlbedoFrame == s_geoFrame) return;
            s_entityAlbedoFrame = s_geoFrame;
            s_entityAlbedo.resize(draws.size());
            for (size_t i = 0; i < draws.size(); ++i) s_entityAlbedo[i] = BakeEntity(dev, ctx, draws[i]);
            if ((s_geoFrame & 63) == 0) TrimBakes(false);
        }

        // Instance data of an entity program: each part's matrix to camera-relative world space = R^T x WORLDVIEW
        // (R = the view rotation; gbufferModelView puts it back), the lightmap from the game's brightness, no dye.
        // TODO-VERIFY lightmap: TILE_LIGHT_COLOR mixes sky and block light (taken as sky light here).
        bool FillEntityInstances(ID3D11Device* dev, ID3D11DeviceContext* ctx, GeoProgram& g, const std::vector<ChunkCapture::EntityDraw>& draws)
        {
            if (g.filledFrame == s_geoFrame) return true;
            const UINT k = (UINT)g.kinds.size(), stride = std::max(1u, k) * 16;
            if (!g.instances || g.instanceCap < draws.size())
            {
                SafeRelease(g.instances);
                g.instanceCap = (UINT)draws.size() + 256;
                D3D11_BUFFER_DESC bd{g.instanceCap * stride, D3D11_USAGE_DYNAMIC, D3D11_BIND_VERTEX_BUFFER, D3D11_CPU_ACCESS_WRITE, 0, 0};
                if (FAILED(dev->CreateBuffer(&bd, nullptr, &g.instances))) return g.instanceCap = 0, false;
            }
            const float* v = s_values["gbufferModelView"].v;
            float rt[16]; // R^T (rotation part of the view, transposed), column-major
            Identity(rt);
            for (int c = 0; c < 3; ++c)
                for (int r = 0; r < 3; ++r) rt[c * 4 + r] = v[r * 4 + c];
            D3D11_MAPPED_SUBRESOURCE map;
            if (FAILED(ctx->Map(g.instances, 0, D3D11_MAP_WRITE_DISCARD, 0, &map))) return false;
            for (size_t i = 0; i < draws.size(); ++i)
            {
                const ChunkCapture::EntityDraw& d = draws[i];
                float m[16];
                Mul(rt, d.worldView, m);
                const float sky = std::clamp(std::max({d.light[0], d.light[1], d.light[2]}), 0.f, 1.f) * (15.f / 16.f);
                float* out = reinterpret_cast<float*>(static_cast<uint8_t*>(map.pData) + i * stride);
                for (UINT j = 0; j < k; ++j, out += 4)
                    switch (g.kinds[j])
                    {
                    case GeoProgram::kE0: case GeoProgram::kE1: case GeoProgram::kE2: case GeoProgram::kE3:
                        memcpy(out, m + (g.kinds[j] - GeoProgram::kE0) * 4, 16);
                        break;
                    case GeoProgram::kELight:
                        // Nether / End have no sky light (packs ignore it there): the brightness is block light.
                        if (s_wantDimension != 0) out[0] = sky, out[1] = 0;
                        else out[0] = 0, out[1] = sky;
                        out[2] = 0, out[3] = 1;
                        break;
                    case GeoProgram::kOne: out[0] = out[1] = out[2] = out[3] = 1.f; break;
                    default: memset(out, 0, 16); break;
                    }
            }
            ctx->Unmap(g.instances, 0);
            g.filledFrame = s_geoFrame;
            return true;
        }

        // Draws the parts with a bound entity program (state, targets and uniforms set by the caller): the shadow
        // pass (world parts that cast shadows), the camera pass (world parts on screen) or the hand pass. The last
        // two use the game's face culling and the hurt / fire flash (entityColor) per part.
        void DrawEntityParts(ID3D11DeviceContext* ctx, GeoProgram& g, const PassSource& src, const std::vector<ChunkCapture::EntityDraw>& draws,
                             int texSlot, PartsMode mode)
        {
            const bool camera = mode != kPartsShadow;
            // g draws the parts of its vertex format (16 models, 20 flat items).
            const UINT stride = std::max(1u, (UINT)g.kinds.size()) * 16;
            if (texSlot >= 0 && texSlot < 16) ctx->PSSetSamplers(texSlot, 1, &s_pointClamp);
            float overlay[4] = {};
            int boundCull = -1;
            for (size_t i = 0; i < draws.size(); ++i)
            {
                const ChunkCapture::EntityDraw& d = draws[i];
                if (d.stride != g.entityStride || (d.pass == ChunkCapture::kEntityHand) != (mode == kPartsHand) ||
                    d.pass == (camera ? ChunkCapture::kEntityShadowOnly : ChunkCapture::kEntityCameraOnly))
                    continue;
                if (camera && memcmp(overlay, d.overlay, sizeof overlay))
                {
                    memcpy(overlay, d.overlay, sizeof overlay);
                    SetF("entityColor", {overlay[0], overlay[1], overlay[2], overlay[3]});
                    Upload(ctx, g.cbPs, g.psData, src.ps);
                }
                if (camera)
                {
                    int c = d.cull & 3; // as DrawChunks: the pack's GL orientation swaps the culled side
                    if (!(d.cull & 4) && c) c = 3 - c;
                    if (s_cullDebug == 0) c = 0;
                    if (c != boundCull) ctx->RSSetState(s_cullRaster[c]), boundCull = c;
                }
                ID3D11ShaderResourceView* tex = i < s_entityAlbedo.size() ? s_entityAlbedo[i] : d.tex;
                if (texSlot >= 0) ctx->PSSetShaderResources((UINT)texSlot, 1, &tex);
                ID3D11Buffer* vbs[2] = {d.vb, g.instances};
                UINT strides[2] = {d.stride, stride}, offsets[2] = {d.vbOffset, 0};
                ctx->IASetVertexBuffers(0, 2, vbs, strides, offsets);
                ctx->IASetIndexBuffer(d.ib, d.ibFormat, d.ibOffset);
                ctx->DrawIndexedInstanced(d.count, 1, d.start, d.base, (UINT)i);
            }
            if (camera)
            {
                SetF("entityColor", {0.f, 0.f, 0.f, 0.f});
                Upload(ctx, g.cbPs, g.psData, src.ps);
            }
        }

        // gbuffers_entities on the game's entity model parts, into the terrain pass's targets and depth (after the
        // terrain: hidden parts fail the depth test).
        bool RenderEntities(ID3D11Device* dev, ID3D11DeviceContext* ctx)
        {
            TerrainGpu& t = s_terrain;
            t.entitiesDrawn = false;
            const std::vector<ChunkCapture::EntityDraw>& draws = ChunkCapture::EntityDraws();
            if (!s_active->entities || s_debugNoEntities || draws.empty() || !t.dsv) return false;
            const PassSource& src = *s_active->entities;
            for (int db : src.ps.drawBuffers)
                if (!EnsureTarget(dev, db)) return false;
            GeoProgram* progs[2] = {HasPass(draws, 16, false) ? EntityProgram(dev, ctx, t.entities, 16, src, draws) : nullptr,
                                    HasPass(draws, 20, false) ? EntityProgram(dev, ctx, t.entities20, 20, src, draws) : nullptr};
            if (!progs[0] && !progs[1]) return false;
            BakeEntities(dev, ctx, draws);
            // Terrain-only depth: the restore pass knows exactly which pixels the entities took.
            if (!t.preEntityTex)
            {
                D3D11_TEXTURE2D_DESC td;
                t.depthTex->GetDesc(&td);
                td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
                D3D11_SHADER_RESOURCE_VIEW_DESC sv{};
                sv.Format = DXGI_FORMAT_R32_FLOAT, sv.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D, sv.Texture2D.MipLevels = 1;
                if (FAILED(dev->CreateTexture2D(&td, nullptr, &t.preEntityTex)) || FAILED(dev->CreateShaderResourceView(t.preEntityTex, &sv, &t.preEntitySrv)))
                {
                    SafeRelease(t.preEntityTex);
                    return false;
                }
            }
            ctx->CopyResource(t.preEntityTex, t.depthTex);

            SetGeoMatrices("gbufferModelView", "gbufferProjection");
            SetF("renderStage", {11.f}); // MC_RENDER_STAGE_ENTITIES
            SetF("iris_alphaTestRef", {0.1f});
            SetF("entityColor", {0.f, 0.f, 0.f, 0.f});
            // Textures before the targets (a pack texture that is also a target: D3D drops the texture, not the target).
            int texSlot = BindGeo(ctx, progs[0] ? *progs[0] : *progs[1], "gbuffers", {});
            ID3D11RenderTargetView* rts[8] = {};
            UINT count = 0;
            for (size_t i = 0; i < src.ps.drawBuffers.size() && i < 8; ++i)
                if (s_targets.count(src.ps.drawBuffers[i]))
                {
                    Target& tg = s_targets[src.ps.drawBuffers[i]];
                    rts[i] = tg.rtv[tg.read], count = (UINT)i + 1;
                }
            ctx->OMSetRenderTargets(count, rts, t.dsv);
            ctx->OMSetBlendState(nullptr, nullptr, 0xFFFFFFFF);
            ctx->OMSetDepthStencilState(s_geoDepth, 0);
            Viewport(ctx, s_w, s_h);
            for (int k = 0; k < 2; ++k)
            {
                GeoProgram* g = progs[k];
                if (!g) continue;
                if (k == 1 && progs[0]) texSlot = BindGeo(ctx, *g, "gbuffers", {}); // second format: its own layout
                Upload(ctx, g->cbVs, g->vsData, src.vs);
                Upload(ctx, g->cbPs, g->psData, src.ps);
                DrawEntityParts(ctx, *g, src, draws, texSlot, kPartsCamera);
            }
            UnbindGeo(ctx);
            t.entitiesDrawn = true;
            return true;
        }

        // gbuffers_hand on the first person hand and its item, into the terrain pass's targets and depth. Like Iris:
        // the hand's own projection with its depth squeezed by MC_HAND_DEPTH (0.125) around the middle of the range
        // (packs find the hand there: Complementary's hand shader adds 0.38 to gl_FragCoord.z), so it is in front of
        // the world. The game's projection is D3D-style (depth 0..1): rebuilt GL-style from its near / far.
        bool RenderHand(ID3D11Device* dev, ID3D11DeviceContext* ctx)
        {
            TerrainGpu& t = s_terrain;
            t.handDrawn = false;
            const std::vector<ChunkCapture::EntityDraw>& draws = ChunkCapture::EntityDraws();
            if (!s_active->hand || s_debugNoEntities || draws.empty() || !t.dsv) return false;
            const ChunkCapture::EntityDraw* first = nullptr;
            for (const ChunkCapture::EntityDraw& d : draws)
                if (d.pass == ChunkCapture::kEntityHand) { first = &d; break; }
            if (!first) return false;
            const float* hp = first->proj;
            const float a = -hp[10], b = -hp[14]; // D3D: a = f / (f - n), b = a * n
            if (!(a > 1.f) || !(b > 0.f)) return false;
            const float n = b / a, f = a * n / (a - 1.f);
            float proj[16] = {};
            proj[0] = hp[0], proj[5] = hp[5], proj[8] = hp[8], proj[9] = hp[9], proj[11] = -1.f;
            proj[10] = -(f + n) / (f - n) * 0.125f, proj[14] = -2.f * f * n / (f - n) * 0.125f;
            SetM("clawzHandProjection", proj);

            const PassSource& src = *s_active->hand;
            for (int db : src.ps.drawBuffers)
                if (!EnsureTarget(dev, db)) return false;
            GeoProgram* progs[2] = {HasPass(draws, 16, true) ? EntityProgram(dev, ctx, t.hand, 16, src, draws) : nullptr,
                                    HasPass(draws, 20, true) ? EntityProgram(dev, ctx, t.hand20, 20, src, draws) : nullptr};
            if (!progs[0] && !progs[1]) return false;
            BakeEntities(dev, ctx, draws);

            SetGeoMatrices("gbufferModelView", "clawzHandProjection");
            SetF("renderStage", {16.f}); // MC_RENDER_STAGE_HAND_SOLID
            SetF("currentRenderedItemId", {s_heldRenderedId});
            SetF("iris_alphaTestRef", {0.1f});
            SetF("entityColor", {0.f, 0.f, 0.f, 0.f});
            int texSlot = BindGeo(ctx, progs[0] ? *progs[0] : *progs[1], "gbuffers", {});
            ID3D11RenderTargetView* rts[8] = {};
            UINT count = 0;
            for (size_t i = 0; i < src.ps.drawBuffers.size() && i < 8; ++i)
                if (s_targets.count(src.ps.drawBuffers[i]))
                {
                    Target& tg = s_targets[src.ps.drawBuffers[i]];
                    rts[i] = tg.rtv[tg.read], count = (UINT)i + 1;
                }
            ctx->OMSetRenderTargets(count, rts, t.dsv);
            ctx->OMSetBlendState(nullptr, nullptr, 0xFFFFFFFF);
            ctx->OMSetDepthStencilState(s_geoDepth, 0);
            Viewport(ctx, s_w, s_h);
            for (int k = 0; k < 2; ++k)
            {
                GeoProgram* g = progs[k];
                if (!g) continue;
                if (k == 1 && progs[0]) texSlot = BindGeo(ctx, *g, "gbuffers", {});
                Upload(ctx, g->cbVs, g->vsData, src.vs);
                Upload(ctx, g->cbPs, g->psData, src.ps);
                DrawEntityParts(ctx, *g, src, draws, texSlot, kPartsHand);
            }
            UnbindGeo(ctx);
            SetGeoMatrices("gbufferModelView", "gbufferProjection");
            t.handDrawn = true;
            return true;
        }

        void RenderPortals(ID3D11Device* dev, ID3D11DeviceContext* ctx, const std::vector<ChunkCapture::Draw>& draws, const std::vector<int>& written);

        // Enchantment glint on the pack's entities and hand (Iris: gbuffers_armor_glint). Bedrock computes it inside
        // the part's own draw (GLINT materials: two scrolling, rotated layers of the glint texture x GLINT_COLOR x
        // the brightness, added as src * src + dest like Java's SRC_COLOR / ONE blend). Redrawn here over the pack's
        // colour with the pack's matrices, only where the part's albedo is opaque and its depth is (LESS_EQUAL).
        const char* kGlintHlsl = R"(
cbuffer G : register(b0) { float4x4 mvp; float4 color; float4 layer1; float4 layer2; float4 scale; };
Texture2D albedo : register(t0);
Texture2D glintTex : register(t1);
SamplerState pointClamp : register(s0);
SamplerState linearWrap : register(s1);
struct VO { float4 pos : SV_Position; float2 uv : TEXCOORD0; float4 layers : TEXCOORD1; };
float2 Layer(float2 uv, float4 l)
{
    float2 u = uv - 0.5;
    float2 r = float2(u.x * l.x + u.y * l.y, -u.x * l.y + u.y * l.x);
    r.x += l.z;
    return (r + 0.5) * scale.xy;
}
VO vsGlint(float4 pos : POSITION, float2 uv : TEXCOORD0)
{
    VO o;
    float4 p = mul(mvp, float4(pos.xyz, 1.0));
    p.y = -p.y;                           // the pack's targets are GL-oriented
    p.z = (p.z + p.w) * 0.5 - 2e-5 * p.w; // GL depth range, a hair in front of the part
    o.pos = p;
    o.uv = uv;
    o.layers = float4(Layer(uv, layer1), Layer(uv, layer2));
    return o;
}
float4 psGlint(VO i) : SV_Target
{
    if (albedo.Sample(pointClamp, i.uv).a < 0.1) discard;
    float4 g = (glintTex.Sample(linearWrap, frac(i.layers.xy)).rgbr + glintTex.Sample(linearWrap, frac(i.layers.zw)).rgbr) * color;
    return float4(g.rgb, 0.0);
}
)";
        ID3D11VertexShader* s_glintVs = nullptr;
        ID3D11PixelShader* s_glintPs = nullptr;
        ID3D11InputLayout* s_glintLayout[2] = {};
        ID3D11Buffer* s_glintCb = nullptr;
        ID3D11BlendState* s_glintBlend = nullptr;
        ID3D11DepthStencilState* s_glintDepth = nullptr;
        bool s_glintFailed = false;

        bool BuildGlint(ID3D11Device* dev)
        {
            if (s_glintVs) return true;
            if (s_glintFailed) return false;
            s_glintFailed = true;
            auto compile = [&](const char* entry, const char* target, ID3DBlob** out) {
                ID3DBlob* err = nullptr;
                const HRESULT hr = D3DCompile(kGlintHlsl, strlen(kGlintHlsl), "packglint", nullptr, nullptr, entry, target,
                                              D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, out, &err);
                if (FAILED(hr)) Log("shaderpack: glint %s failed: %s", entry, err ? (const char*)err->GetBufferPointer() : "?");
                SafeRelease(err);
                return SUCCEEDED(hr);
            };
            ID3DBlob *vs = nullptr, *ps = nullptr;
            bool ok = compile("vsGlint", "vs_5_0", &vs) && compile("psGlint", "ps_5_0", &ps) &&
                      SUCCEEDED(dev->CreateVertexShader(vs->GetBufferPointer(), vs->GetBufferSize(), nullptr, &s_glintVs)) &&
                      SUCCEEDED(dev->CreatePixelShader(ps->GetBufferPointer(), ps->GetBufferSize(), nullptr, &s_glintPs));
            for (int k = 0; k < 2 && ok; ++k) // stride 16 (uv at 12) / 20 (uv at 16)
            {
                const D3D11_INPUT_ELEMENT_DESC el[] = {
                    {"POSITION", 0, DXGI_FORMAT_R16G16B16A16_FLOAT, 0, 0, D3D11_INPUT_PER_VERTEX_DATA, 0},
                    {"TEXCOORD", 0, DXGI_FORMAT_R16G16_UNORM, 0, k ? 16u : 12u, D3D11_INPUT_PER_VERTEX_DATA, 0},
                };
                ok = SUCCEEDED(dev->CreateInputLayout(el, 2, vs->GetBufferPointer(), vs->GetBufferSize(), &s_glintLayout[k]));
            }
            SafeRelease(vs), SafeRelease(ps);
            D3D11_BUFFER_DESC bd{128, D3D11_USAGE_DYNAMIC, D3D11_BIND_CONSTANT_BUFFER, D3D11_CPU_ACCESS_WRITE, 0, 0};
            ok = ok && SUCCEEDED(dev->CreateBuffer(&bd, nullptr, &s_glintCb));
            D3D11_BLEND_DESC bl{};
            auto& rt = bl.RenderTarget[0];
            rt.BlendEnable = TRUE, rt.SrcBlend = D3D11_BLEND_SRC_COLOR, rt.DestBlend = D3D11_BLEND_ONE, rt.BlendOp = D3D11_BLEND_OP_ADD;
            rt.SrcBlendAlpha = D3D11_BLEND_ZERO, rt.DestBlendAlpha = D3D11_BLEND_ONE, rt.BlendOpAlpha = D3D11_BLEND_OP_ADD;
            rt.RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
            ok = ok && SUCCEEDED(dev->CreateBlendState(&bl, &s_glintBlend));
            D3D11_DEPTH_STENCIL_DESC dd{};
            dd.DepthEnable = TRUE, dd.DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ZERO, dd.DepthFunc = D3D11_COMPARISON_LESS_EQUAL;
            ok = ok && SUCCEEDED(dev->CreateDepthStencilState(&dd, &s_glintDepth));
            if (!ok)
            {
                SafeRelease(s_glintVs), SafeRelease(s_glintPs), SafeRelease(s_glintLayout[0]), SafeRelease(s_glintLayout[1]);
                SafeRelease(s_glintCb), SafeRelease(s_glintBlend), SafeRelease(s_glintDepth);
                return false;
            }
            s_glintFailed = false;
            return true;
        }

        void RenderGlint(ID3D11Device* dev, ID3D11DeviceContext* ctx)
        {
            TerrainGpu& t = s_terrain;
            const std::vector<ChunkCapture::EntityDraw>& draws = ChunkCapture::EntityDraws();
            if (!t.dsv || s_debugNoEntities || !s_targets.count(0)) return;
            if (std::none_of(draws.begin(), draws.end(), [](const ChunkCapture::EntityDraw& d) { return d.glint && d.pass != ChunkCapture::kEntityShadowOnly; }))
                return;
            if (!BuildGlint(dev)) return;
            const float* v = s_values["gbufferModelView"].v;
            float rt[16]; // R^T, as FillEntityInstances: parts go to camera-relative world space, the view puts R back
            Identity(rt);
            for (int c = 0; c < 3; ++c)
                for (int r = 0; r < 3; ++r) rt[c * 4 + r] = v[r * 4 + c];
            Target& tg = s_targets[0];
            ctx->OMSetRenderTargets(1, &tg.rtv[tg.read], t.dsv);
            ctx->OMSetBlendState(s_glintBlend, nullptr, 0xFFFFFFFF);
            ctx->OMSetDepthStencilState(s_glintDepth, 0);
            ctx->RSSetState(s_cullRaster[0]);
            Viewport(ctx, s_w, s_h);
            ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
            ctx->VSSetShader(s_glintVs, nullptr, 0);
            ctx->PSSetShader(s_glintPs, nullptr, 0);
            ctx->VSSetConstantBuffers(0, 1, &s_glintCb);
            ctx->PSSetConstantBuffers(0, 1, &s_glintCb);
            ID3D11SamplerState* samplers[2] = {s_pointClamp, s_linearWrap};
            ctx->PSSetSamplers(0, 2, samplers);
            for (size_t i = 0; i < draws.size(); ++i)
            {
                const ChunkCapture::EntityDraw& d = draws[i];
                if (!d.glint || d.pass == ChunkCapture::kEntityShadowOnly) continue;
                const bool hand = d.pass == ChunkCapture::kEntityHand;
                if (hand ? !t.handDrawn : !t.entitiesDrawn) continue;
                float m[16], mv[16], mvp[16];
                Mul(rt, d.worldView, m);
                Mul(v, m, mv);
                Mul(s_values[hand ? "clawzHandProjection" : "gbufferProjection"].v, mv, mvp);
                D3D11_MAPPED_SUBRESOURCE map;
                if (FAILED(ctx->Map(s_glintCb, 0, D3D11_MAP_WRITE_DISCARD, 0, &map))) continue;
                float* cb = static_cast<float*>(map.pData);
                memcpy(cb, mvp, 64);
                for (int k = 0; k < 4; ++k) cb[16 + k] = d.glintColor[k] * (k < 3 ? d.light[k] : 1.f);
                cb[20] = std::cos(d.glintUv[2]), cb[21] = std::sin(d.glintUv[2]), cb[22] = d.glintUv[0], cb[23] = 0;
                cb[24] = std::cos(d.glintUv[3]), cb[25] = std::sin(d.glintUv[3]), cb[26] = d.glintUv[1], cb[27] = 0;
                cb[28] = d.glintUv[4], cb[29] = d.glintUv[5], cb[30] = cb[31] = 0;
                ctx->Unmap(s_glintCb, 0);
                ID3D11ShaderResourceView* srv[2] = {i < s_entityAlbedo.size() && s_entityAlbedo[i] ? s_entityAlbedo[i] : d.tex, d.tex1};
                ctx->PSSetShaderResources(0, 2, srv);
                ctx->IASetInputLayout(s_glintLayout[d.stride == 20 ? 1 : 0]);
                ID3D11Buffer* vb = d.vb;
                UINT stride = d.stride, offset = d.vbOffset;
                ctx->IASetVertexBuffers(0, 1, &vb, &stride, &offset);
                ctx->IASetIndexBuffer(d.ib, d.ibFormat, d.ibOffset);
                ctx->DrawIndexed(d.count, d.start, d.base);
            }
            ID3D11ShaderResourceView* none[2] = {};
            ctx->PSSetShaderResources(0, 2, none);
            ctx->OMSetBlendState(nullptr, nullptr, 0xFFFFFFFF);
            static bool logged = false;
            if (!logged) logged = true, Log("shaderpack: enchantment glint drawn");
        }

        bool RenderTerrain(ID3D11Device* dev, ID3D11DeviceContext* ctx, const std::vector<ChunkCapture::Draw>& draws, bool nativeArm)
        {
            TerrainGpu& t = s_terrain;
            t.drawn = false;
            if (!s_active->terrain || t.prog.failed || s_debugNoTerrain) return false;
            if (!t.prog.built && !BuildGeo(dev, t.prog, *s_active->terrain)) { t.prog.Release(); t.prog.failed = true; return false; }
            if (ChunkCapture::Draws().empty() || (!draws.empty() && !FillInstances(dev, ctx, t.prog, draws))) return false;
            const PassSource& src = *s_active->terrain;
            if (!t.depthTex)
            {
                D3D11_TEXTURE2D_DESC td{s_w, s_h, 1, 1, DXGI_FORMAT_R32_TYPELESS, {1, 0}, D3D11_USAGE_DEFAULT,
                                        D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_DEPTH_STENCIL, 0, 0};
                D3D11_SHADER_RESOURCE_VIEW_DESC sv{};
                sv.Format = DXGI_FORMAT_R32_FLOAT, sv.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D, sv.Texture2D.MipLevels = 1;
                D3D11_DEPTH_STENCIL_VIEW_DESC dv{};
                dv.Format = DXGI_FORMAT_D32_FLOAT, dv.ViewDimension = D3D11_DSV_DIMENSION_TEXTURE2D;
                if (FAILED(dev->CreateTexture2D(&td, nullptr, &t.depthTex)) || FAILED(dev->CreateShaderResourceView(t.depthTex, &sv, &t.depthSrv)) ||
                    FAILED(dev->CreateDepthStencilView(t.depthTex, &dv, &t.dsv)))
                    return t.ReleaseTargets(), false;
            }
            // Back up what the program writes.
            std::vector<int> written;
            for (int db : src.ps.drawBuffers)
                if (s_targets.count(db)) written.push_back(db);
            for (int db : written)
            {
                Target& tg = s_targets[db];
                auto& b = t.backups[db];
                if (!b.first)
                {
                    D3D11_TEXTURE2D_DESC d;
                    tg.tex[tg.read]->GetDesc(&d);
                    d.BindFlags = D3D11_BIND_SHADER_RESOURCE, d.MiscFlags = 0;
                    if (FAILED(dev->CreateTexture2D(&d, nullptr, &b.first)) || FAILED(dev->CreateShaderResourceView(b.first, nullptr, &b.second)))
                        return false;
                }
                ctx->CopyResource(b.first, tg.tex[tg.read]);
            }

            ctx->ClearDepthStencilView(t.dsv, D3D11_CLEAR_DEPTH, 1.f, 0);
            SetGeoMatrices("gbufferModelView", "gbufferProjection");
            std::set<std::string> skip;
            const int atlasSlot = BindGeo(ctx, t.prog, "gbuffers", skip);
            ID3D11RenderTargetView* rts[8] = {};
            UINT count = 0;
            for (size_t i = 0; i < src.ps.drawBuffers.size() && i < 8; ++i)
                if (s_targets.count(src.ps.drawBuffers[i]))
                {
                    Target& tg = s_targets[src.ps.drawBuffers[i]];
                    rts[i] = tg.rtv[tg.read], count = (UINT)i + 1;
                }
            ctx->OMSetRenderTargets(count, rts, t.dsv);
            ctx->RSSetState(s_geoRaster);
            ctx->OMSetBlendState(nullptr, nullptr, 0xFFFFFFFF);
            ctx->OMSetDepthStencilState(s_geoDepth, 0);
            Viewport(ctx, s_w, s_h);
            for (int layer = 0; layer < 2; ++layer)
            {
                SetF("renderStage", {layer ? 10.f : 8.f});
                // Cutout: Bedrock's own threshold (0.5). Its flipbooks (fire) blend neighbouring frames into the atlas,
                // so frame edges hold half-transparent texels that 0.1 drew as solid squares.
                SetF("iris_alphaTestRef", {layer ? 0.5f : !s_opaqueSolid ? 0.1f : -1.f});
                SetF("iris_waterLayer", {0.f}); // distant (opaque-layer) water belongs to gbuffers_water
                Upload(ctx, t.prog.cbVs, t.prog.vsData, src.vs);
                Upload(ctx, t.prog.cbPs, t.prog.psData, src.ps);
                // Plants and leaves from the full-resolution atlas, like Java (its plant layer has no mipmaps): Bedrock's
                // mips blur their alpha, so distant flowers became fuzzy blobs (alpha test 0.1) or lone dots (0.5).
                if (atlasSlot >= 0 && atlasSlot < 16) ctx->PSSetSamplers(atlasSlot, 1, layer ? &s_pointNoMip : &s_pointMipLinear);
                DrawChunks(dev, ctx, t.prog, draws, layer, atlasSlot, true);
            }
            UnbindGeo(ctx);
            TimerMark(ctx, "terrain chunks");
            NanScan(dev, ctx, "terrain chunks");
#ifdef CLAWZ_DEV
            if (s_nanScan > 0) // the uniforms the terrain program just ran with
            {
                std::vector<std::string> names;
                for (auto& [name, v] : s_values) names.push_back(name);
                std::sort(names.begin(), names.end());
                for (const std::string& name : names)
                {
                    const Value& v = s_values[name];
                    std::string line;
                    char buf[32];
                    for (int i = 0; i < v.n; ++i) snprintf(buf, sizeof buf, " %.6g", v.v[i]), line += buf;
                    Log("nanscan: uniform %s =%s", name.c_str(), line.c_str());
                }
            }
#endif
            RenderPortals(dev, ctx, draws, written);
            NanScan(dev, ctx, "portals");
            RenderEntities(dev, ctx);
            NanScan(dev, ctx, "entities");
            // The empty hand can have skin and sleeve layers that the generic item replay
            // does not reproduce. Restore Bedrock's already composited arm and its depth.
            if (nativeArm) t.handDrawn = false;
            else RenderHand(dev, ctx);
            NanScan(dev, ctx, "hand");
            RenderGlint(dev, ctx);
            NanScan(dev, ctx, "glint");
            TimerMark(ctx, "entities + hand");
            FarWater(dev, ctx, draws);
            TimerMark(ctx, "far water mask");

            // Put back the pixels the pack's terrain doesn't own.
            ctx->IASetInputLayout(nullptr);
            ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
            ctx->VSSetShader(s_blitVs, nullptr, 0);
            ctx->PSSetConstantBuffers(0, 1, &s_helperCb);
            ctx->RSSetState(s_raster);
            ctx->OMSetDepthStencilState(s_noDepth, 0);
            ID3D11ShaderResourceView* image = t.backups.count(0) ? t.backups[0].second : nullptr;
            for (int db : written)
            {
                Target& tg = s_targets[db];
                ctx->PSSetShader(db == 6 ? s_restoreMaterialPs : s_restorePs, nullptr, 0);
                // With the pack's water, the terrain under the game's water is the pack's (its water is drawn over it later).
                const bool water = WaterReady();
                ID3D11ShaderResourceView* pre = water && db == 0 ? ChunkCapture::PreTranslucentColor() : nullptr;
                ID3D11ShaderResourceView* in[10] = {t.depthSrv, water ? s_depth1Srv : s_depthSrv, water ? s_depthSrv : nullptr,
                                                    t.backups[db].second, nullptr, nullptr, db == 0 ? t.backups[db].second : nullptr,
                                                    s_farWaterValid ? s_farWater.srv : nullptr, pre,
                                                    s_terrainGameValid ? s_terrainGameSrv : nullptr};
                ctx->PSSetShaderResources(0, 10, in);
                ID3D11ShaderResourceView* more[2] = {t.entitiesDrawn ? t.preEntitySrv : nullptr, image};
                ctx->PSSetShaderResources(10, 2, more);
                ctx->OMSetRenderTargets(1, &tg.rtv[tg.read], nullptr);
                ctx->Draw(3, 0);
                UnbindSrvs(ctx);
                ID3D11RenderTargetView* none = nullptr;
                ctx->OMSetRenderTargets(1, &none, nullptr);
            }
            t.drawn = true;
            NanScan(dev, ctx, "terrain restore");
            bool patchSeparately = s_farWaterValid;
            // Depth = what the pack drew (terrain) + the game's entities on top.
            if (s_terrainGameValid)
            {
                const bool packWater = WaterReady();
                if (packWater && !t.waterDsv)
                {
                    D3D11_TEXTURE2D_DESC td;
                    D3D11_SHADER_RESOURCE_VIEW_DESC sv;
                    D3D11_DEPTH_STENCIL_VIEW_DESC dv;
                    t.depthTex->GetDesc(&td), t.depthSrv->GetDesc(&sv), t.dsv->GetDesc(&dv);
                    ID3D11Texture2D* tex = nullptr;
                    if (SUCCEEDED(dev->CreateTexture2D(&td, nullptr, &tex)))
                    {
                        if (FAILED(dev->CreateShaderResourceView(tex, &sv, &t.waterDepth)) ||
                            FAILED(dev->CreateDepthStencilView(tex, &dv, &t.waterDsv))) SafeRelease(t.waterDepth);
                        tex->Release();
                    }
                }
                bool direct = packWater && t.waterDsv;
#ifdef CLAWZ_DEV
                if (s_debugReplay & 4) direct = false;
#endif
                bool ok = true;
                for (int k = direct ? 1 : 0; k < 2; ++k)
                    if (!s_mergeTex[k]) ok = ok && MakeTex(dev, s_w, s_h, DXGI_FORMAT_R32_FLOAT, true, false, &s_mergeTex[k], &s_mergeSrv[k], &s_mergeRtv[k]);
                if (ok)
                {
                    const bool d1 = s_depth1Valid;
                    if (direct)
                    {
                        ctx->OMSetRenderTargets(1, &s_mergeRtv[1], t.waterDsv);
                        ctx->OMSetDepthStencilState(s_depthAlways, 0);
                    }
                    else ctx->OMSetRenderTargets(2, s_mergeRtv, nullptr);
                    ID3D11ShaderResourceView* in[10] = {t.depthSrv, d1 ? s_depth1Srv : s_depthSrv, s_depthSrv, packWater ? t.depthSrv : nullptr, nullptr, nullptr, nullptr,
                                                        s_farWaterValid ? s_farWater.srv : nullptr, nullptr, s_terrainGameSrv};
                    ctx->PSSetShaderResources(0, 10, in);
                    patchSeparately = false;
                    if (s_farWaterValid) ctx->PSSetConstantBuffers(1, 1, &s_farCb);
                    ctx->PSSetConstantBuffers(0, 1, &s_helperCb);
                    ctx->PSSetShader(direct ? s_mergeWaterPs : s_mergePs, nullptr, 0);
                    ctx->Draw(3, 0);
                    if (direct) ctx->OMSetDepthStencilState(s_noDepth, 0);
                    UnbindSrvs(ctx);
                    ID3D11RenderTargetView* none[2] = {};
                    ctx->OMSetRenderTargets(2, none, nullptr);
                    t.mergedWater = direct;
                    if (!direct)
                    {
                        std::swap(s_depthTex, s_mergeTex[0]);
                        std::swap(s_depthSrv, s_mergeSrv[0]);
                        std::swap(s_depthRtv, s_mergeRtv[0]);
                    }
                    if (d1)
                    {
                        std::swap(s_depth1Tex, s_mergeTex[1]);
                        std::swap(s_depth1Srv, s_mergeSrv[1]);
                        std::swap(s_depth1Rtv, s_mergeRtv[1]);
                    }
                }
            }
            if (patchSeparately)
            {
                ctx->OMSetRenderTargets(1, &s_depth1Rtv, nullptr);
                ID3D11ShaderResourceView* in[8] = {t.depthSrv, nullptr, s_depthSrv, nullptr, nullptr, nullptr, nullptr, s_farWater.srv};
                ctx->PSSetShaderResources(0, 8, in);
                ctx->PSSetConstantBuffers(1, 1, &s_farCb);
                ctx->PSSetShader(s_patchPs, nullptr, 0);
                ctx->Draw(3, 0);
                UnbindSrvs(ctx);
                ctx->OMSetRenderTargets(0, nullptr, nullptr);
            }
            SetFullscreenMatrices();
            SetF("renderStage", {0.f});
            return true;
        }

        // gbuffers_water over the pack's terrain: the game's translucent chunks (water; glass and ice share the
        // layer and are treated as water for now), blended like Iris, behind whatever the game shows in front.
        // The end portal: a block entity under Java (gbuffers_block, blockEntityId 5025 = Complementary's
        // procedural starfield), part of the chunk mesh in Bedrock with its own material. Drawn opaque into the
        // terrain's targets and depth, like Iris draws block entities.
        void RenderPortals(ID3D11Device* dev, ID3D11DeviceContext* ctx, const std::vector<ChunkCapture::Draw>& draws, const std::vector<int>& written)
        {
            TerrainGpu& t = s_terrain;
            if (!s_active->block || t.block.failed) return;
            if (std::none_of(draws.begin(), draws.end(), [](const ChunkCapture::Draw& d) { return d.portal; })) return;
            const PassSource& src = *s_active->block;
            (void)written; // outputs beyond the terrain's (colortex3 material data) are only written on portal pixels
            if (!t.block.built && !BuildGeo(dev, t.block, src)) { t.block.Release(); t.block.failed = true; return; }
            if (!FillInstances(dev, ctx, t.block, draws)) return;
            SetGeoMatrices("gbufferModelView", "gbufferProjection");
            const int slot = BindGeo(ctx, t.block, "gbuffers", {});
            ID3D11RenderTargetView* rts[8] = {};
            UINT count = 0;
            for (size_t i = 0; i < src.ps.drawBuffers.size() && i < 8; ++i)
                if (s_targets.count(src.ps.drawBuffers[i]))
                {
                    Target& tg = s_targets[src.ps.drawBuffers[i]];
                    rts[i] = tg.rtv[tg.read], count = (UINT)i + 1;
                }
            ctx->OMSetRenderTargets(count, rts, t.dsv);
            ctx->RSSetState(s_geoRaster);
            ctx->OMSetBlendState(nullptr, nullptr, 0xFFFFFFFF);
            ctx->OMSetDepthStencilState(s_geoDepth, 0);
            SetF("renderStage", {12.f}); // MC_RENDER_STAGE_BLOCK_ENTITIES
            {
                // The pack's own id for end_portal (Complementary 5025, BSL 25200; Iris takes block entity ids from
                // block.properties too).
                auto it = s_active->cfg.blockIds.find("end_portal");
                SetF("blockEntityId", {it != s_active->cfg.blockIds.end() ? (float)it->second : 5025.f});
            }
            SetF("iris_alphaTestRef", {-1.f});
            Upload(ctx, t.block.cbVs, t.block.vsData, src.vs);
            Upload(ctx, t.block.cbPs, t.block.psData, src.ps);
            if (slot >= 0 && slot < 16) ctx->PSSetSamplers(slot, 1, &s_pointWrap);
            DrawChunks(dev, ctx, t.block, draws, 3, slot, false);
            SetF("blockEntityId", {0.f});
            UnbindGeo(ctx);
            static bool logged = false;
            if (!logged) logged = true, Log("shaderpack: end portal through gbuffers_block");
        }

        // Runs where Iris runs translucent gbuffers: after the deferred passes, before composite (the pack's water
        // reads deferred output, e.g. Complementary's cloud depth in gaux2).
        // The game's rain / snow and translucent particles over the pack's image after its translucents (Iris draws
        // weather there; the pack's composite passes then fog and grade them like everything else). Replayed with
        // the game's own shaders, blend and depth test, its constants copied at draw time (WorldConstants flipped
        // to the GL-oriented targets) and its raw depth.
        void RenderForward(ID3D11DeviceContext* ctx)
        {
            const std::vector<ChunkCapture::ForwardDraw>& draws = ChunkCapture::ForwardDraws();
            if (draws.empty() || !s_forwardDepthValid || !s_terrain.drawn || s_debugNoEntities) return;
            Target& c0 = s_targets[0];
            // Rain / snow (weather.png, 32x32, in t0) go to the pack's improved rain (colortex12) when it reads one.
            auto isWeather = [](ID3D11ShaderResourceView* srv) {
                if (!srv) return false;
                auto it = s_weatherTex.find(srv);
                if (it != s_weatherTex.end()) return it->second;
                bool w = false;
                ID3D11Resource* r = nullptr;
                srv->GetResource(&r);
                ID3D11Texture2D* t = nullptr;
                if (r && SUCCEEDED(r->QueryInterface(IID_PPV_ARGS(&t))))
                {
                    D3D11_TEXTURE2D_DESC td;
                    t->GetDesc(&td);
                    w = td.Width == 32 && td.Height == 32; // textures/environment/weather.png (rain + snow)
                    t->Release();
                }
                SafeRelease(r);
                s_weatherTex[srv] = w;
                return w;
            };
            const bool improvedRain = s_targets.count(12) && s_rainDataPs && s_active->usesRainData;
            bool anyWeather = false, anyParticles = false;
            {
                ID3D11Device* dev = nullptr;
                ctx->GetDevice(&dev);
                if (!s_partTex && dev)
                {
                    D3D11_TEXTURE2D_DESC td{s_w, s_h, 1, 1, DXGI_FORMAT_R8G8B8A8_UNORM, {1, 0}, D3D11_USAGE_DEFAULT,
                                            D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE, 0, 0};
                    if (FAILED(dev->CreateTexture2D(&td, nullptr, &s_partTex)) || FAILED(dev->CreateRenderTargetView(s_partTex, nullptr, &s_partRtv)) ||
                        FAILED(dev->CreateShaderResourceView(s_partTex, nullptr, &s_partSrv)))
                        SafeRelease(s_partRtv), SafeRelease(s_partSrv), SafeRelease(s_partTex);
                }
                if (!s_partBlend && dev)
                {
                    D3D11_BLEND_DESC bd{};
                    auto& rt = bd.RenderTarget[0];
                    rt.BlendEnable = TRUE, rt.RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_RED | D3D11_COLOR_WRITE_ENABLE_GREEN | D3D11_COLOR_WRITE_ENABLE_BLUE;
                    rt.SrcBlend = D3D11_BLEND_ONE, rt.DestBlend = D3D11_BLEND_INV_SRC_ALPHA, rt.BlendOp = D3D11_BLEND_OP_ADD;
                    rt.SrcBlendAlpha = D3D11_BLEND_ZERO, rt.DestBlendAlpha = D3D11_BLEND_ONE, rt.BlendOpAlpha = D3D11_BLEND_OP_ADD;
                    dev->CreateBlendState(&bd, &s_partBlend);
                }
                if (!s_layerBlend && dev)
                {
                    D3D11_BLEND_DESC bd{};
                    auto& rt = bd.RenderTarget[0];
                    rt.BlendEnable = TRUE, rt.RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
                    rt.SrcBlend = D3D11_BLEND_SRC_ALPHA, rt.DestBlend = D3D11_BLEND_INV_SRC_ALPHA, rt.BlendOp = D3D11_BLEND_OP_ADD;
                    rt.SrcBlendAlpha = D3D11_BLEND_ONE, rt.DestBlendAlpha = D3D11_BLEND_INV_SRC_ALPHA, rt.BlendOpAlpha = D3D11_BLEND_OP_ADD;
                    dev->CreateBlendState(&bd, &s_layerBlend);
                }
                SafeRelease(dev);
                if (s_partRtv)
                {
                    const float zero[4] = {};
                    ctx->ClearRenderTargetView(s_partRtv, zero);
                }
            }
            // Ordinary alpha blending only (additive and other blends keep going straight into the scene).
            auto isAlphaBlend = [](ID3D11BlendState* bs) {
                if (!bs) return false;
                D3D11_BLEND_DESC bd;
                bs->GetDesc(&bd);
                return bd.RenderTarget[0].SrcBlend == D3D11_BLEND_SRC_ALPHA && bd.RenderTarget[0].DestBlend == D3D11_BLEND_INV_SRC_ALPHA;
            };
            const bool hasWeather = improvedRain && std::any_of(draws.begin(), draws.end(),
                [&](const auto& d) { return isWeather(d.psSrv[0]); });
            if (hasWeather)
            {
                ID3D11Device* dev = nullptr;
                ctx->GetDevice(&dev);
                if (!s_rainTex && dev)
                {
                    D3D11_TEXTURE2D_DESC td{s_w, s_h, 1, 1, DXGI_FORMAT_R8G8B8A8_UNORM, {1, 0}, D3D11_USAGE_DEFAULT,
                                            D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE, 0, 0};
                    if (FAILED(dev->CreateTexture2D(&td, nullptr, &s_rainTex)) || FAILED(dev->CreateRenderTargetView(s_rainTex, nullptr, &s_rainRtv)) ||
                        FAILED(dev->CreateShaderResourceView(s_rainTex, nullptr, &s_rainSrv)))
                        SafeRelease(s_rainRtv), SafeRelease(s_rainSrv), SafeRelease(s_rainTex);
                }
                if (!s_rainBlend && dev)
                {
                    D3D11_BLEND_DESC bd{};
                    auto& rt = bd.RenderTarget[0];
                    rt.BlendEnable = TRUE, rt.RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
                    rt.SrcBlend = D3D11_BLEND_SRC_ALPHA, rt.DestBlend = D3D11_BLEND_INV_SRC_ALPHA, rt.BlendOp = D3D11_BLEND_OP_ADD;
                    rt.SrcBlendAlpha = D3D11_BLEND_ONE, rt.DestBlendAlpha = D3D11_BLEND_INV_SRC_ALPHA, rt.BlendOpAlpha = D3D11_BLEND_OP_ADD;
                    dev->CreateBlendState(&bd, &s_rainBlend);
                }
                SafeRelease(dev);
                if (s_rainRtv)
                {
                    const float zero[4] = {};
                    ctx->ClearRenderTargetView(s_rainRtv, zero);
                }
            }
            ctx->RSSetState(s_cullRaster[0]);
            Viewport(ctx, s_w, s_h);
            ctx->GSSetShader(nullptr, nullptr, 0);
            int boundRt = -1;
            for (const ChunkCapture::ForwardDraw& d : draws)
            {
                const bool weather = hasWeather && s_rainRtv && s_rainBlend && isWeather(d.psSrv[0]);
                const bool particle = !weather && s_partRtv && s_partBlend && s_layerBlend && s_particlePs && !s_debugRawParticles && isAlphaBlend(d.blend);
                const int rt = weather ? 1 : particle ? 2 : 0;
                if (rt != boundRt)
                {
                    ctx->OMSetRenderTargets(1, weather ? &s_rainRtv : particle ? &s_partRtv : &c0.rtv[c0.read], s_forwardDsv);
                    boundRt = rt;
                }
                anyWeather |= weather, anyParticles |= particle;
#ifdef CLAWZ_DEV
                if (s_logForward)
                {
                    D3D11_BLEND_DESC bd{};
                    if (d.blend) d.blend->GetDesc(&bd);
                    D3D11_TEXTURE2D_DESC td{};
                    ID3D11Resource* r = nullptr;
                    if (d.psSrv[0]) d.psSrv[0]->GetResource(&r);
                    ID3D11Texture2D* t = nullptr;
                    if (r && SUCCEEDED(r->QueryInterface(IID_PPV_ARGS(&t)))) t->GetDesc(&td), t->Release();
                    SafeRelease(r);
                    Log("forward: draw count %u blend %d src %d dst %d tex %ux%u stride %u -> %s", d.count, bd.RenderTarget[0].BlendEnable, bd.RenderTarget[0].SrcBlend,
                        bd.RenderTarget[0].DestBlend, td.Width, td.Height, d.stride, weather ? "weather" : particle ? "particles" : "scene");
                }
#endif
                ctx->IASetInputLayout(d.layout);
                ctx->IASetPrimitiveTopology(d.topology);
                ctx->IASetVertexBuffers(0, 1, &d.vb, &d.stride, &d.vbOffset);
                ctx->IASetIndexBuffer(d.ib, d.ibFormat, d.ibOffset);
                ctx->VSSetShader(d.vs, nullptr, 0);
                ctx->PSSetShader(d.ps, nullptr, 0);
                ctx->VSSetConstantBuffers(0, 4, d.vsCb), ctx->PSSetConstantBuffers(0, 4, d.psCb);
                ctx->VSSetShaderResources(0, 4, d.vsSrv), ctx->PSSetShaderResources(0, 4, d.psSrv);
                ctx->VSSetSamplers(0, 4, d.vsSmp), ctx->PSSetSamplers(0, 4, d.psSmp);
                ctx->OMSetBlendState(weather ? s_rainBlend : particle ? s_layerBlend : d.blend, d.blendFactor, d.sampleMask);
                ctx->OMSetDepthStencilState(d.depth, d.stencilRef);
                ctx->DrawIndexed(d.count, d.start, d.base);
            }
            if (s_logForward) Log("forward: %zu draws", draws.size()), s_logForward = false;
            ID3D11ShaderResourceView* none[4] = {};
            ctx->VSSetShaderResources(0, 4, none), ctx->PSSetShaderResources(0, 4, none);
            TimerMark(ctx, "forward geometry");
            if (anyParticles)
            {
                ctx->OMSetRenderTargets(1, &c0.rtv[c0.read], nullptr);
                const float factor[4] = {};
                ctx->OMSetBlendState(s_partBlend, factor, 0xFFFFFFFF);
                ctx->OMSetDepthStencilState(s_noDepth, 0);
                ctx->RSSetState(s_raster);
                ctx->IASetInputLayout(nullptr);
                ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
                ctx->VSSetShader(s_blitVs, nullptr, 0);
                ctx->PSSetShader(s_particlePs, nullptr, 0);
                ctx->PSSetShaderResources(0, 1, &s_partSrv);
                ctx->Draw(3, 0);
                ctx->PSSetShaderResources(0, 1, none);
            }
            TimerMark(ctx, "particle blend");
            if (anyWeather)
            {
                Target& t12 = s_targets[12];
                ctx->OMSetRenderTargets(1, &t12.rtv[t12.read], nullptr);
                ctx->OMSetBlendState(nullptr, nullptr, 0xFFFFFFFF);
                ctx->OMSetDepthStencilState(s_noDepth, 0);
                ctx->RSSetState(s_raster);
                ctx->IASetInputLayout(nullptr);
                ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
                ctx->VSSetShader(s_blitVs, nullptr, 0);
                ctx->PSSetShader(s_rainDataPs, nullptr, 0);
                ctx->PSSetShaderResources(0, 1, &s_rainSrv);
                ctx->Draw(3, 0);
                ctx->PSSetShaderResources(0, 1, none);
            }
            ID3D11RenderTargetView* noRt = nullptr;
            ctx->OMSetRenderTargets(1, &noRt, nullptr);
            ctx->RSSetState(s_raster);
            ctx->OMSetBlendState(nullptr, nullptr, 0xFFFFFFFF);
            ctx->OMSetDepthStencilState(s_noDepth, 0);
        }

        void RenderWater(ID3D11Device* dev, ID3D11DeviceContext* ctx, const std::vector<ChunkCapture::Draw>& draws)
        {
            TerrainGpu& t = s_terrain;
            if (!t.drawn || draws.empty()) return;
            static int frames = 0;
            if (frames++ == 60)
            {
                int translucent = 0, water = 0;
                for (const ChunkCapture::Draw& d : draws) translucent += d.translucent, water += d.water;
                Log("shaderpack: water pass: program %d failed %d depth1 %d draws %zu translucent %d (water %d)", !!s_active->water, t.water.failed,
                    s_depth1Valid, draws.size(), translucent, water);
            }
            if (!WaterReady()) return;
            // Even when every near-water draw is off screen, distant water and ice can be
            // in the visible solid layer. The pre-translucent depth still came from the full list.
            if (!t.water.built && !BuildGeo(dev, t.water, *s_active->water)) { t.water.Release(); t.water.failed = true; return; }
            if (!FillInstances(dev, ctx, t.water, draws)) return;
            const PassSource& src = *s_active->water;

            // Things the game shows in front of the terrain (entities, hand) go into the depth buffer first.
            // Full-screen triangle state of our own: this runs between pack passes (their quad strip + layout are bound).
            ctx->IASetInputLayout(nullptr);
            ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
            ctx->VSSetShader(s_blitVs, nullptr, 0);
            ctx->RSSetState(s_raster);
            ctx->OMSetBlendState(nullptr, nullptr, 0xFFFFFFFF);
            Viewport(ctx, s_w, s_h);
            if (!t.mergedWater)
            {
                ctx->OMSetRenderTargets(0, nullptr, t.dsv);
                // Merged depth1 = exactly the pack's terrain + entities: written as is (also 1 where the pack's terrain
                // was dropped). Otherwise the game's depth only where it is nearer.
                ctx->OMSetDepthStencilState(s_terrainGameValid ? s_depthAlways : s_depthFixState, 0);
                ctx->PSSetShader(s_depthFixPs, nullptr, 0);
                ID3D11ShaderResourceView* in[3] = {nullptr, nullptr, s_depth1Srv};
                ctx->PSSetShaderResources(0, 3, in);
                ctx->Draw(3, 0);
                UnbindSrvs(ctx);
            }

            SetGeoMatrices("gbufferModelView", "gbufferProjection");
            const int atlasSlot = BindGeo(ctx, t.water, "gbuffers", {});
            ID3D11RenderTargetView* rts[8] = {};
            UINT count = 0;
            for (size_t i = 0; i < src.ps.drawBuffers.size() && i < 8; ++i)
                if (s_targets.count(src.ps.drawBuffers[i]))
                {
                    Target& tg = s_targets[src.ps.drawBuffers[i]];
                    rts[i] = tg.rtv[tg.read], count = (UINT)i + 1;
                }
            ctx->OMSetRenderTargets(count, rts, t.mergedWater ? t.waterDsv : t.dsv);
            // A buffer the program both writes and samples (Sildur's water: colortex4 for reflections and fog):
            // Iris gives it the other copy to read; D3D would unbind the texture (reads 0, black reflections).
            for (const TextureBinding& tb : src.ps.textures)
            {
                const int c = ColortexOf(tb.name);
                if (c < 0 || tb.slot >= 32 || !s_targets.count(c)) continue;
                if (std::find(src.ps.drawBuffers.begin(), src.ps.drawBuffers.end(), c) == src.ps.drawBuffers.end()) continue;
                Target& tg = s_targets[c];
                if (!tg.tex[0] || !tg.tex[1]) continue;
                ctx->CopyResource(tg.tex[1 - tg.read], tg.tex[tg.read]);
                ctx->PSSetShaderResources(tb.slot, 1, &tg.srv[1 - tg.read]);
            }
            ctx->RSSetState(s_geoRaster);
            ctx->OMSetBlendState(s_debugRawParticles ? nullptr : s_waterBlend, nullptr, 0xFFFFFFFF); // dev packparticles:0 = water unblended
            ctx->OMSetDepthStencilState(s_geoDepthLe, 0);
            Viewport(ctx, s_w, s_h);
            SetF("renderStage", {17.f}); // MC_RENDER_STAGE_TERRAIN_TRANSLUCENT
            SetF("iris_alphaTestRef", {-1.f});
            // The translucent layer as it is, then the water quads Bedrock draws in the opaque layer far away.
            // (and the Java-translucent blocks Bedrock puts in its opaque layers, like ice).
            for (int pass = 0; pass < 3; ++pass)
            {
                if (pass && !s_replayLayer[pass - 1]) continue;
                SetF("iris_waterLayer", {pass ? 1.f : -1.f});
                Upload(ctx, t.water.cbVs, t.water.vsData, src.vs);
                Upload(ctx, t.water.cbPs, t.water.psData, src.ps);
                DrawChunks(dev, ctx, t.water, draws, pass == 0 ? 2 : pass - 1, atlasSlot, true, pass != 0);
                if (!pass) TimerMark(ctx, "water surface");
            }
            UnbindGeo(ctx);
            ID3D11RenderTargetView* none[8] = {};
            ctx->OMSetRenderTargets(8, none, nullptr);
            for (int db : src.ps.drawBuffers)
                if (s_targets.count(db) && s_targets[db].mip) ctx->GenerateMips(s_targets[db].srv[s_targets[db].read]);
            ctx->OMSetBlendState(nullptr, nullptr, 0xFFFFFFFF);
            ctx->OMSetDepthStencilState(s_noDepth, 0);
            ctx->IASetInputLayout(nullptr);
            ctx->VSSetShader(s_blitVs, nullptr, 0);
            ctx->RSSetState(s_raster);
            // depthtex0 for the composite passes = the pack's terrain + entities (merged depth1) + the pack's water.
            if (!t.mergedWater && s_terrainGameValid && s_depth1Valid) ctx->CopyResource(s_depthTex, t.depthTex);
            SetFullscreenMatrices();
            SetF("renderStage", {0.f});
        }
    }

    // ==== public ====================================================================================================
    void Load(const std::wstring& pack, const std::wstring& cacheDir, const std::string& profile,
              const std::map<std::string, std::string>& overrides)
    {
        if (pack == s_packPath && cacheDir == s_cacheDir && profile == s_profile && overrides == s_overrides && s_status != Status::Off) return;
        // The last compiled ZIP can be reused after a toggle. Folder packs
        // may have edits to any include, so always rebuild those.
        WIN32_FILE_ATTRIBUTE_DATA info{};
        const bool zip = pack.size() > 4 && _wcsicmp(pack.c_str() + pack.size() - 4, L".zip") == 0 &&
                         GetFileAttributesExW(pack.c_str(), GetFileExInfoStandard, &info);
        const bool resume = zip && s_status == Status::Off && s_zipPath == pack && cacheDir == s_cacheDir &&
                            profile == s_profile && overrides == s_overrides &&
                            info.nFileSizeHigh == s_zipInfo.nFileSizeHigh && info.nFileSizeLow == s_zipInfo.nFileSizeLow &&
                            CompareFileTime(&info.ftLastWriteTime, &s_zipInfo.ftLastWriteTime) == 0;
        s_zipPath = zip ? pack : L"";
        s_zipInfo = info;
        s_resetHistory = resume;
        s_packPath = pack;
        s_profile = profile;
        s_overrides = overrides;
        s_cacheDir = cacheDir;
        StartCompile(WorldFolder(s_wantDimension), !resume);
    }

    void Deactivate()
    {
        if (s_packPath.empty() && s_status == Status::Off) return;
        std::lock_guard<std::mutex> lock(s_mutex);
        s_cancel = true;
        s_pending.reset();
        s_ready.reset(), s_shown = false;
        if (s_status != Status::Ready || s_zipPath.empty()) s_byWorld.clear();
        s_status = Status::Off;
        s_text.clear();
        s_packPath.clear();
    }

    void Unload()
    {
        Deactivate();
        {
            std::lock_guard lock(s_mutex);
            s_byWorld.clear();
            s_zipPath.clear();
            s_stopping = true;
        }
        s_wake.notify_one();
        if (s_worker.joinable()) s_worker.join();
        s_stopping = false;
    }

    float ShadowReach()
    {
        return ChunkCapture::Frame() - s_shadowReachFrame < 4 ? s_shadowReach : 0.f;
    }

    bool Drawing() { return s_shown && s_status != Status::Off && s_status != Status::Failed; }

    Status GetStatus(std::string* text)
    {
        if (text)
        {
            std::lock_guard<std::mutex> lock(s_mutex);
            *text = s_text;
        }
        return s_status;
    }

    bool Apply(ID3D11Device* dev, ID3D11DeviceContext* ctx, IDXGISwapChain* swap, ID3D11ShaderResourceView* depthSrv,
               ID3D11ShaderResourceView* handSrv, const D3D11_TEXTURE2D_DESC& depthDesc, const Frame& frame,
               ID3D11ShaderResourceView* colorMsSrv)
    {
        if (s_packPath.empty()) return false;
        // Dimension change: the pack has per-world programs, compile the other set.
        s_wantDimension = frame.dimension;
        if (WorldFolder(frame.dimension) != s_loadedWorld)
        {
            ReleasePasses();
            StartCompile(WorldFolder(frame.dimension));
        }
        std::shared_ptr<Compiled> next;
        {
            std::lock_guard<std::mutex> lock(s_mutex);
            if (!s_ready || s_status == Status::Failed) return s_shown = false, false;
            if (s_ready != s_active || s_resetHistory) next = s_ready;
        }
        if (next)
        {
            // Until the new set can draw the old one does. Without one the game's own image stays, and the modules (fog,
            // clouds, view distance) get one frame's notice.
            const bool prepared = Prepare(dev, *next);
            if (!prepared && !(s_shown && s_active)) return s_shown = false, false;
            if (prepared && !s_shown.exchange(true)) return false;
            if (prepared)
            {
                s_resetHistory = false;
                ReleasePasses();
                s_active = next;
                s_gpuFailed = false;
                // The block id texture holds the previous pack's block.properties ids: rebuild it. Kept across a
                // pack switch, Complementary ran with BSL's ids (plain nether portal, leaves lit as solid blocks).
                SafeRelease(s_blockIdSrv), SafeRelease(s_blockIdTex);
                SafeRelease(s_blockIdAtlas), s_blockIdRetry = 0;
            }
        }
        if (!s_active || s_gpuFailed || !depthSrv) return false;
        auto gpuFailure = [](const char* message) {
            Log("shaderpack: %s", message);
            s_gpuFailed = true;
            std::lock_guard lock(s_mutex);
            s_text = message;
            s_status = Status::Failed;
            return false;
        };
        if (!CreateCommon(dev))
        {
            Release(); // do not reuse a partially initialized helper set on retry
            return gpuFailure("Shader helper setup failed");
        }

        ID3D11Texture2D* back = nullptr;
        if (FAILED(swap->GetBuffer(0, IID_PPV_ARGS(&back)))) return false;
        D3D11_TEXTURE2D_DESC bd;
        back->GetDesc(&bd);
        if (bd.SampleDesc.Count != 1 || depthDesc.Width != bd.Width || depthDesc.Height != bd.Height)
        {
            back->Release();
            return false;
        }
        if (!EnsureSize(dev, bd.Width, bd.Height) || (s_passes.empty() && !BuildPasses(dev)))
        {
            back->Release();
            return gpuFailure("Shader GPU setup failed");
        }
        if (!s_sceneTex)
        {
            D3D11_TEXTURE2D_DESC sd = bd;
            sd.BindFlags = D3D11_BIND_SHADER_RESOURCE, sd.Usage = D3D11_USAGE_DEFAULT, sd.CPUAccessFlags = 0, sd.MiscFlags = 0, sd.MipLevels = 1;
            if (FAILED(dev->CreateTexture2D(&sd, nullptr, &s_sceneTex)) || FAILED(dev->CreateShaderResourceView(s_sceneTex, nullptr, &s_sceneSrv)))
            {
                back->Release();
                return gpuFailure("Shader scene texture creation failed");
            }
        }
        ctx->CopyResource(s_sceneTex, back);

        ComputeUniforms(frame, s_active->cfg);
        s_frustum.Set(s_values["gbufferProjection"].v, s_values["gbufferModelView"].v);
#ifdef CLAWZ_DEV
        if (s_debugReplay & 1) s_frustum.valid = false;
#endif
        const auto& cameraDraws = s_frustum.Filter(ChunkCapture::Draws(), s_visible);

        StateBackup saved;
        saved.Save(ctx);
        TimerBegin(dev, ctx, frame.frameTime);
        s_terrain.mergedWater = false;
        ++s_geoFrame;
        if (s_active->shadow || s_active->terrain) ChunkCapture::SetWanted(true); // chunk draws of the next frame
        if (s_active->shadowEntities && !s_debugNoEntities && !s_debugNoShadow) ChunkCapture::SetWantPlayerShadow(true);
        if (s_active->terrain && !s_debugNoTerrain) ChunkCapture::SetWantForward(true);
        if (s_active->water) UpdateWaterUv(dev, ctx); // which quads are water, for every geometry pass
        UpdateBlockIds(dev);
        if (s_active->water)
        {
            ChunkMesh::Materials(dev, ctx, s_waterUv.srv, s_blockIdSrv, cameraDraws, s_materials);
#ifdef CLAWZ_DEV
            if (s_debugReplay & 2) std::fill(s_materials.begin(), s_materials.end(), ChunkMesh::Unknown);
            if (s_logReplay)
            {
                s_logReplay = false;
                Log("replay: mode %d, camera %.2f %.2f %.2f, %zu/%zu draws", s_debugReplay,
                    frame.viewPos[0], frame.viewPos[1], frame.viewPos[2], cameraDraws.size(), ChunkCapture::Draws().size());
                for (size_t i = 0; i < cameraDraws.size(); ++i)
                {
                    const auto& d = cameraDraws[i];
                    if (fabs(d.origin[0]) > 80 || fabs(d.origin[2]) > 80 || fabs(d.origin[1]) > 80) continue;
                    Log("replay: %.0f %.0f %.0f %c flags %u tris %u off %u base %d start %u", d.origin[0] + frame.viewPos[0],
                        d.origin[1] + frame.viewPos[1], d.origin[2] + frame.viewPos[2], d.water ? 'W' : d.translucent ? 'T' : d.cutout ? 'C' : 'S',
                        s_materials[i], d.count / 3, d.vbOffset, d.base, d.start);
                }
            }
#endif
            if (s_timer.framesLeft > 0)
            {
                s_timer.visible += cameraDraws.size();
                s_timer.skipped += std::count(s_materials.begin(), s_materials.end(), 0u);
            }
            s_hasFarWater = s_replayLayer[0] = s_replayLayer[1] = false;
            for (size_t i = 0; i < cameraDraws.size(); ++i)
            {
                const auto& d = cameraDraws[i];
                if (d.translucent || !s_materials[i]) continue;
                if (!d.portal) s_replayLayer[d.cutout ? 1 : 0] = true;
                if (d.distant && (s_materials[i] & ChunkMesh::Water)) s_hasFarWater = true;
            }
        }
        if (s_dumpWaterMask) DumpWaterMask(dev, ctx);
        if (!s_dumpAtlasBlock.empty()) DumpAtlas(dev, ctx);
        if (!s_quadStats.empty()) QuadStats(dev, ctx);
        TimerMark(ctx, "setup");
        RenderShadow(dev, ctx); // before the deferred passes read it
        TimerMark(ctx, "shadow");
        s_values["iris_waterTint"] = s_values["_waterTintCamera"]; // back to the camera passes' value
        ctx->RSSetState(s_raster);
        ctx->OMSetBlendState(nullptr, nullptr, 0xFFFFFFFF);
        ctx->OMSetDepthStencilState(s_noDepth, 0);
        ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        ctx->VSSetShader(s_blitVs, nullptr, 0);
        ctx->IASetInputLayout(nullptr);
        Viewport(ctx, s_w, s_h);

        // Frame start: clear the buffers the pack wants cleared.
        for (auto& [i, t] : s_targets)
            if (t.settings.clear)
                for (auto* view : t.rtv) if (view) ctx->ClearRenderTargetView(view, t.settings.clearColor);

        const bool hasSky = !s_passes.empty() && s_passes.front().src->sky;
        const bool coverageMode = hasSky && colorMsSrv && depthDesc.SampleDesc.Count > 1;
        // depthtex1: the game's depth before its water. Without a blended chunk in the frame nothing covers the rest, the
        // final depth is it (distant water still needs it: the game draws that with the solid ground).
        s_depth1Valid = false;
        ID3D11ShaderResourceView* preWater = ChunkCapture::PreTranslucentDepth();
        if (!preWater && !ChunkCapture::Draws().empty()) preWater = depthSrv;
        if (ID3D11ShaderResourceView* pre = preWater)
        {
            ID3D11Resource* r = nullptr;
            pre->GetResource(&r);
            D3D11_TEXTURE2D_DESC pd{};
            if (r) static_cast<ID3D11Texture2D*>(r)->GetDesc(&pd), r->Release();
            if (!s_depth1Tex) MakeTex(dev, s_w, s_h, DXGI_FORMAT_R32_FLOAT, true, false, &s_depth1Tex, &s_depth1Srv, &s_depth1Rtv);
            s_depth1Valid = s_depth1Rtv && pd.Width == s_w && pd.Height == s_h && pd.SampleDesc.Count == depthDesc.SampleDesc.Count;
        }
        // The depth of the game's non-terrain draws (entities, hand), same conversion, no hand squeeze.
        s_terrainGameValid = false;
        if (ID3D11ShaderResourceView* td = ChunkCapture::Draws().empty() ? nullptr : ChunkCapture::EntityDepth())
        {
            ID3D11Resource* r = nullptr;
            td->GetResource(&r);
            D3D11_TEXTURE2D_DESC pd{};
            if (r) static_cast<ID3D11Texture2D*>(r)->GetDesc(&pd), r->Release();
            if (!s_terrainGameTex) MakeTex(dev, s_w, s_h, DXGI_FORMAT_R32_FLOAT, true, false, &s_terrainGameTex, &s_terrainGameSrv, &s_terrainGameRtv);
            s_terrainGameValid = s_terrainGameRtv && pd.Width == s_w && pd.Height == s_h && pd.SampleDesc.Count == 1 && !s_debugNoMerge;
        }
        // Helper constants: size, inverse projection, inverse view rotation.
        {
            D3D11_MAPPED_SUBRESOURCE map;
            if (SUCCEEDED(ctx->Map(s_helperCb, 0, D3D11_MAP_WRITE_DISCARD, 0, &map)))
            {
                float* f = (float*)map.pData;
                f[0] = (float)s_w, f[1] = (float)s_h, f[2] = handSrv ? 1.f : 0.f, f[3] = coverageMode ? 1.f : 0.f;
                // HLSL cbuffer matrices are column-major by default: same memory layout as ours.
                memcpy(f + 4, s_values["_helperProjInv"].v, 64);
                memcpy(f + 20, s_values["_helperViewInv"].v, 64);
                f[36] = s_depthScale, f[38] = s_depth1Valid ? 1.f : 0.f, f[39] = s_terrainGameValid ? 1.f : 0.f;
                f[37] = s_active->terrain && !s_terrain.prog.failed && !s_debugNoTerrain && !ChunkCapture::Draws().empty() ? 1.f : 0.f;
                ctx->Unmap(s_helperCb, 0);
            }
            ctx->PSSetConstantBuffers(0, 1, &s_helperCb);
        }

        // Import: depth + scene colour into GL orientation.
        Target& c0 = s_targets[0];
        {
            ID3D11RenderTargetView* rt[2] = {s_depthRtv, c0.rtv[c0.read]};
            // Raw game depth for the forward pass (only when there is something to replay).
            s_forwardDepthValid = false;
            if (!ChunkCapture::ForwardDraws().empty())
            {
                if (!s_forwardDepth)
                {
                    D3D11_TEXTURE2D_DESC td{s_w, s_h, 1, 1, DXGI_FORMAT_D32_FLOAT, {1, 0}, D3D11_USAGE_DEFAULT, D3D11_BIND_DEPTH_STENCIL, 0, 0};
                    if (FAILED(dev->CreateTexture2D(&td, nullptr, &s_forwardDepth)) || FAILED(dev->CreateDepthStencilView(s_forwardDepth, nullptr, &s_forwardDsv)))
                        SafeRelease(s_forwardDepth);
                }
                s_forwardDepthValid = s_forwardDsv != nullptr;
            }
            const int ms = depthDesc.SampleDesc.Count > 1;
            ctx->OMSetRenderTargets(2, rt, s_forwardDepthValid ? s_forwardDsv : nullptr);
            if (s_forwardDepthValid) ctx->OMSetDepthStencilState(s_depthAlways, 0);
            ID3D11ShaderResourceView* in[6] = {s_sceneSrv, depthSrv, nullptr, nullptr, handSrv, coverageMode ? colorMsSrv : nullptr};
            ctx->PSSetShaderResources(0, 6, in);
            ctx->PSSetShader(s_forwardDepthValid ? s_forwardImportPs[ms] : s_importPs[ms], nullptr, 0);
            ctx->Draw(3, 0);
            if (s_forwardDepthValid) ctx->OMSetDepthStencilState(s_noDepth, 0);
            UnbindSrvs(ctx);
        }
        // Normals and material defaults for the pack's deferred passes.
        {
            Target& c4 = s_targets[4];
            Target& c1 = s_targets[1];
            Target& c6 = s_targets[6];
            // Convert both optional depth captures while computing normals. The
            // pre-water input keeps its original MSAA coverage and hand squeeze.
            ID3D11RenderTargetView* rt[5] = {c4.rtv[c4.read], c1.rtv[c1.read], c6.rtv[c6.read],
                                             s_depth1Valid ? s_depth1Rtv : nullptr, s_terrainGameValid ? s_terrainGameRtv : nullptr};
            ctx->OMSetRenderTargets(5, rt, nullptr);
            ID3D11ShaderResourceView* in[12] = {};
            in[1] = s_depth1Valid ? preWater : nullptr;
            in[2] = s_depthSrv;
            in[4] = handSrv;
            in[11] = s_terrainGameValid ? ChunkCapture::EntityDepth() : nullptr;
            ctx->PSSetShaderResources(0, 12, in);
            ctx->PSSetShader(s_normalPs[depthDesc.SampleDesc.Count > 1], nullptr, 0);
            ctx->Draw(3, 0);
            UnbindSrvs(ctx);
        }
        NanScan(dev, ctx, "import");
        TimerMark(ctx, "import");
        // The pack's own terrain shading over the game's terrain.
        const bool nativeArm = handSrv && !frame.heldItem[0] && !frame.heldBlock[0];
        const bool terrainDrawn = RenderTerrain(dev, ctx, cameraDraws, nativeArm);
        TimerMark(ctx, "terrain restore + depth");
        if (terrainDrawn)
        {
            ctx->IASetInputLayout(nullptr);
            ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
            ctx->VSSetShader(s_blitVs, nullptr, 0);
            ctx->RSSetState(s_raster);
            ctx->OMSetBlendState(nullptr, nullptr, 0xFFFFFFFF);
            ctx->OMSetDepthStencilState(s_noDepth, 0);
            ctx->PSSetConstantBuffers(0, 1, &s_helperCb);
            Viewport(ctx, s_w, s_h);
        }
        ChunkMesh::EndFrame();
        if (hasSky && WaterReady() && !s_terrain.mergedWater)
        {
            ctx->OMSetRenderTargets(1, &c0.rtv[c0.read], nullptr);
            ID3D11ShaderResourceView* in[3] = {s_depthSrv, nullptr, s_depth1Srv};
            ctx->PSSetShaderResources(0, 3, in);
            ctx->PSSetShader(s_waterSkyPs, nullptr, 0);
            ctx->Draw(3, 0);
            UnbindSrvs(ctx);
            ID3D11RenderTargetView* none = nullptr;
            ctx->OMSetRenderTargets(1, &none, nullptr);
        }
        // Sky mask for the sky program (sky pixels, plus partly covered edge pixels in coverage mode).
        if (hasSky)
        {
            ctx->ClearDepthStencilView(s_stencilDsv, D3D11_CLEAR_STENCIL, 1.f, 0);
            ctx->OMSetRenderTargets(0, nullptr, s_stencilDsv);
            ctx->OMSetDepthStencilState(s_stencilWrite, 1);
            // Sky behind the pack's water too (it fades into the sky at the render distance).
            ID3D11ShaderResourceView* in[7] = {nullptr, nullptr, WaterReady() ? s_depth1Srv : s_depthSrv, nullptr, nullptr, nullptr, c0.srv[c0.read]};
            ctx->PSSetShaderResources(0, 7, in);
            ctx->PSSetShader(s_skyMaskPs, nullptr, 0);
            ctx->Draw(3, 0);
            UnbindSrvs(ctx);
            ctx->OMSetDepthStencilState(s_noDepth, 0);
        }
        else if (c0.mip) ctx->GenerateMips(c0.srv[c0.read]);

        TimerMark(ctx, "sky mask");
        // Pack passes.
        UINT stride = 11 * 16, offset = 0;
        ctx->IASetVertexBuffers(0, 1, &s_quad, &stride, &offset);
        ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP);
        int passIndex = 0;
        bool waterDone = false;
        auto water = [&] {
            if (waterDone) return;
            waterDone = true;
            RenderWater(dev, ctx, cameraDraws);
            NanScan(dev, ctx, "water");
            TimerMark(ctx, "opaque water replay");
            RenderForward(ctx);
            NanScan(dev, ctx, "forward");
            TimerMark(ctx, "rain + snow blend");
            ctx->IASetVertexBuffers(0, 1, &s_quad, &stride, &offset);
            ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP);
            ctx->OMSetBlendState(nullptr, nullptr, 0xFFFFFFFF);
            ctx->OMSetDepthStencilState(s_noDepth, 0);
            Viewport(ctx, s_w, s_h);
        };
        for (GpuPass& p : s_passes)
        {
            if (s_debugPasses >= 0 && passIndex++ >= s_debugPasses) break;
            const PassSource& src = *p.src;
            const bool isFinal = src.name == "final";
            if (!src.sky && src.name.rfind("deferred", 0) != 0) water();
            const std::string stage = src.sky ? "gbuffers" : src.name.rfind("deferred", 0) == 0 ? "deferred" : isFinal ? "final" : "composite";
            SetF("renderStage", {src.sky ? 1.f : 0.f}); // MC_RENDER_STAGE_SKY
            Upload(ctx, p.cbVs, p.vsData, src.vs);
            Upload(ctx, p.cbPs, p.psData, src.ps);
            ctx->IASetInputLayout(p.layout);
            ctx->VSSetShader(p.vs, nullptr, 0);
            ctx->PSSetShader(p.ps, nullptr, 0);
            ctx->VSSetConstantBuffers(0, 1, &p.cbVs);
            ctx->PSSetConstantBuffers(0, 1, &p.cbPs);

            // Textures for both stages (vertex shaders read some too, e.g. a 1-pixel factor from colortex5).
            for (int st = 0; st < 2; ++st)
            {
                ID3D11ShaderResourceView* srvs[32] = {};
                ID3D11SamplerState* smps[16] = {};
                for (const TextureBinding& t : (st ? src.ps : src.vs).textures)
                    if (t.slot < 32)
                    {
                        ID3D11SamplerState* sm = nullptr;
                        srvs[t.slot] = Resolve(t, stage, &sm);
                        if (t.slot < 16) smps[t.slot] = sm;
                    }
                if (st) ctx->PSSetShaderResources(0, 32, srvs), ctx->PSSetSamplers(0, 16, smps);
                else ctx->VSSetShaderResources(0, 32, srvs), ctx->VSSetSamplers(0, 16, smps);
            }

            ID3D11RenderTargetView* rts[8] = {};
            UINT count = 0, w = s_w, h = s_h;
            if (isFinal) rts[0] = s_finalRtv, count = 1;
            else if (src.sky) // gbuffers programs draw into the main buffers in place (nothing is ping-ponged)
                for (size_t i = 0; i < src.ps.drawBuffers.size() && i < 8; ++i)
                {
                    Target& t = s_targets[src.ps.drawBuffers[i]];
                    rts[i] = t.rtv[t.read];
                    count = (UINT)i + 1;
                }
            else
                for (size_t i = 0; i < src.ps.drawBuffers.size() && i < 8; ++i)
                {
                    Target& t = s_targets[src.ps.drawBuffers[i]];
                    rts[i] = t.rtv[1 - t.read];
                    count = (UINT)i + 1;
                    w = std::min(w, t.w), h = std::min(h, t.h);
                }
            ctx->OMSetRenderTargets(count, rts, src.sky ? s_stencilDsv : nullptr);
            if (src.sky) ctx->OMSetDepthStencilState(s_stencilTest, 1);
            Viewport(ctx, std::max(1u, (UINT)(w * src.scale)), std::max(1u, (UINT)(h * src.scale)));
            ctx->Draw(4, 0);
            if (src.sky) ctx->OMSetDepthStencilState(s_noDepth, 0), ctx->OMSetBlendState(nullptr, nullptr, 0xFFFFFFFF);
            UnbindSrvs(ctx);
            ID3D11RenderTargetView* none[8] = {};
            ctx->OMSetRenderTargets(8, none, nullptr);
            if (src.sky)
                for (int db : src.ps.drawBuffers)
                    if (s_targets[db].mip) ctx->GenerateMips(s_targets[db].srv[s_targets[db].read]);
            if (!isFinal && !src.sky)
                for (size_t i = 0; i < src.ps.drawBuffers.size() && i < 8; ++i)
                {
                    Target& t = s_targets[src.ps.drawBuffers[i]];
                    t.read = 1 - t.read;
                    if (t.mip) ctx->GenerateMips(t.srv[t.read]);
                }
            NanScan(dev, ctx, src.name.c_str());
            TimerMark(ctx, src.name.c_str());
        }
        if (s_nanScan > 0 && !--s_nanScan) Log("nanscan: done");

        // Export: flip the final image back into the back buffer.
        ID3D11RenderTargetView* backRtv = nullptr;
        if (SUCCEEDED(dev->CreateRenderTargetView(back, nullptr, &backRtv)))
        {
            ctx->IASetInputLayout(nullptr);
            ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
            ctx->VSSetShader(s_blitVs, nullptr, 0);
            ctx->PSSetShader(s_exportPs, nullptr, 0);
            ctx->PSSetConstantBuffers(0, 1, &s_helperCb);
            ctx->OMSetRenderTargets(1, &backRtv, nullptr);
            Viewport(ctx, s_w, s_h);
            ID3D11ShaderResourceView* shown = s_finalSrv;
            if (s_debugView == -2) shown = s_terrain.mergedWater ? s_terrain.waterDepth : s_depthSrv;
            else if (s_debugView == -5 && s_depth1Valid) shown = s_depth1Srv;          // depthtex1
            else if (s_debugView == -6 && s_terrain.drawn) shown = s_terrain.depthSrv; // the pack terrain's depth
            else if (s_debugView == -7 && s_waterUv.srv) shown = s_waterUv.srv;        // water texture mask (atlas UV)
            else if (s_debugView == -8 && s_farWaterValid) shown = s_farWater.srv;     // distant opaque water on screen
            else if (s_debugView == -9 && s_terrainGameValid) shown = s_terrainGameSrv; // the game's terrain-only depth
            else if (s_debugView == -3 && s_shadow.drawn) shown = s_shadow.depthSrv[0];   // shadowtex0
            else if (s_debugView == -4 && s_shadow.drawn) shown = s_shadow.colorSrv[0];   // shadowcolor0
            else if (s_debugView >= 0 && s_targets.count(s_debugView)) shown = s_targets[s_debugView].srv[s_targets[s_debugView].read];
            ID3D11ShaderResourceView* in[4] = {nullptr, nullptr, nullptr, shown};
            ctx->PSSetShaderResources(0, 4, in);
            ctx->Draw(3, 0);
            UnbindSrvs(ctx);
            backRtv->Release();
            TimerEnd(ctx);

            // Debug readback of the shown image at the probe points (GL coordinates, row 0 = bottom).
            s_probeValues.clear();
            if (s_probeLog == 2) s_probePoints.clear(), s_probeLog = 0; // logged last frame
            else if (s_probeLog == 1) s_probeLog = 2;
            if (!s_probePoints.empty())
            {
                ID3D11Texture2D *px = nullptr, *st = nullptr;
                ID3D11RenderTargetView* pxRtv = nullptr;
                D3D11_TEXTURE2D_DESC pd{1, 1, 1, 1, DXGI_FORMAT_R32G32B32A32_FLOAT, {1, 0}, D3D11_USAGE_DEFAULT, D3D11_BIND_RENDER_TARGET, 0, 0};
                D3D11_TEXTURE2D_DESC sd2 = pd;
                sd2.Usage = D3D11_USAGE_STAGING, sd2.BindFlags = 0, sd2.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
                if (SUCCEEDED(dev->CreateTexture2D(&pd, nullptr, &px)) && SUCCEEDED(dev->CreateTexture2D(&sd2, nullptr, &st)) &&
                    SUCCEEDED(dev->CreateRenderTargetView(px, nullptr, &pxRtv)))
                {
                    ctx->PSSetShader(s_probePs, nullptr, 0);
                    Viewport(ctx, 1, 1);
                    for (auto [x, y] : s_probePoints)
                    {
                        D3D11_MAPPED_SUBRESOURCE map;
                        if (SUCCEEDED(ctx->Map(s_helperCb, 0, D3D11_MAP_WRITE_DISCARD, 0, &map)))
                        {
                            float* f = (float*)map.pData;
                            f[0] = (float)s_w, f[1] = (float)s_h, f[2] = (float)x, f[3] = (float)y;
                            memcpy(f + 4, s_values["_helperProjInv"].v, 64);
                            memcpy(f + 20, s_values["_helperViewInv"].v, 64);
                            ctx->Unmap(s_helperCb, 0);
                        }
                        ctx->OMSetRenderTargets(1, &pxRtv, nullptr);
                        ctx->PSSetShaderResources(0, 4, in);
                        ctx->Draw(3, 0);
                        UnbindSrvs(ctx);
                        ctx->CopyResource(st, px);
                        std::array<float, 4> v{};
                        if (SUCCEEDED(ctx->Map(st, 0, D3D11_MAP_READ, 0, &map)))
                        {
                            memcpy(v.data(), map.pData, 16);
                            ctx->Unmap(st, 0);
                        }
                        s_probeValues.push_back(v);
                        if (s_probeLog)
                            Log("shaderpack: probe view %d (%d,%d) = %.6f %.6f %.6f %.6f", s_debugView, s_probePoints[s_probeValues.size() - 1].first,
                                s_probePoints[s_probeValues.size() - 1].second, v[0], v[1], v[2], v[3]);
                    }
                }
                SafeRelease(pxRtv), SafeRelease(st), SafeRelease(px);
            }
        }
        else TimerEnd(ctx); // close any open timestamp query on export failure
        saved.Restore(ctx);
        back->Release();
        return true;
    }

    void Debug(int passes, int view) { s_debugPasses = passes, s_debugView = view; }
#ifdef CLAWZ_DEV
    void DebugReplay(int flags) { s_debugReplay = flags; s_logReplay = true; }
#endif
    void DebugNoMerge(bool off) { s_debugNoMerge = off; }
    void DebugNoBlockIds(bool off) { s_debugNoBlockIds = off; }
    void DebugCull(int mode) { s_cullDebug = mode; }
    void DebugNoEntities(bool off) { s_debugNoEntities = off; }
    void DebugDumpAtlas(const char* block) { s_dumpAtlasBlock = block; }
    void DebugQuadStats(const char* blocks) { s_quadStats = blocks; }
    void DebugNoShadow(bool off) { s_debugNoShadow = off; }
    void DebugNoTerrain(bool off) { s_debugNoTerrain = off; }
    void DebugNoWater(bool off) { s_debugNoWater = off; }
    void DebugRawParticles(bool raw) { s_debugRawParticles = raw, s_logForward = true; }
    void DebugNanScan() { s_nanScan = 1; }
    const std::string& PerfSummary() { return s_perfSummary; }
    double LastGpuMs() { return s_lastGpuMs; }
    bool Measuring() { return s_timer.framesLeft > 0; }
    void DebugPerf(int frames)
    {
        s_timer.Release();
        s_lastGpuMs = 0;
        s_timer.framesLeft = std::clamp(frames, 1, 10000), s_timer.failed = false;
        s_perfSummary.clear();
    }
    void DebugImages(int bits) { if (bits < 0) s_imgStat = true, s_imgStatId = bits == -1 ? 0 : (uint32_t)-bits; else s_debugImg = bits; }
    void DebugDumpWaterMask() { s_dumpWaterMask = true; }
    void DebugOpaqueSolid(bool on) { s_opaqueSolid = on; }
    void DebugProbe(const std::vector<std::pair<int, int>>& points) { s_probePoints = points; }
    void DebugProbeLog(const std::vector<std::pair<int, int>>& points) { s_probePoints = points, s_probeLog = 1; }
    std::vector<std::array<float, 4>> DebugProbeValues() { return s_probeValues; }

    std::string Describe()
    {
        std::string out;
        if (!s_active) return out;
        for (const PassSource& p : s_active->passes)
        {
            out += p.name + " ->";
            for (int d : p.ps.drawBuffers) out += " " + std::to_string(d);
            out += " | reads";
            for (const TextureBinding& t : p.ps.textures) out += " " + t.name + "@t" + std::to_string(t.slot);
            out += " | cb " + std::to_string(p.ps.uniformBufferSize) + "B:";
            for (const UniformMember& m : p.ps.uniforms)
            {
                auto it = s_values.find(m.name);
                out += " " + m.name + (it == s_values.end() ? "(?)" : "");
            }
            out += '\n';
        }
        out += "custom:";
        for (const CustomUniform& u : s_active->cfg.customUniforms)
        {
            const Value& v = s_values[u.name];
            out += " " + u.name + "=";
            for (int i = 0; i < v.n; ++i) out += (i ? "," : "") + std::to_string(v.v[i]).substr(0, 6);
        }
        out += '\n';
        return out;
    }

    void Release()
    {
        ReleasePasses();
        for (auto& [key, s] : s_shaders) SafeRelease(s.object);
        s_shaders.clear();
        SafeRelease(s_blitVs), SafeRelease(s_exportPs), SafeRelease(s_probePs);
        for (auto*& p : s_importPs) SafeRelease(p);
        SafeRelease(s_quad), SafeRelease(s_helperCb), SafeRelease(s_linearClamp), SafeRelease(s_pointNoMip), SafeRelease(s_pointClamp), SafeRelease(s_linearWrap), SafeRelease(s_compare), SafeRelease(s_pointWrap), SafeRelease(s_pointMipLinear);
        SafeRelease(s_stencilWrite), SafeRelease(s_stencilTest), SafeRelease(s_skyMaskPs), SafeRelease(s_coverageBlend);
        for (ID3D11RasterizerState*& r : s_cullRaster) SafeRelease(r);
        SafeRelease(s_geoRaster), SafeRelease(s_geoDepth), SafeRelease(s_opaquePs), SafeRelease(s_restorePs), SafeRelease(s_restoreMaterialPs), SafeRelease(s_mergePs), SafeRelease(s_mergeWaterPs);
        for (auto*& p : s_normalPs) SafeRelease(p);
        for (auto*& p : s_forwardImportPs) SafeRelease(p);
        SafeRelease(s_rainDataPs), SafeRelease(s_rainBlend);
        SafeRelease(s_particlePs), SafeRelease(s_partBlend), SafeRelease(s_layerBlend);
        SafeRelease(s_glintVs), SafeRelease(s_glintPs), SafeRelease(s_glintLayout[0]), SafeRelease(s_glintLayout[1]);
        SafeRelease(s_glintCb), SafeRelease(s_glintBlend), SafeRelease(s_glintDepth);
        s_glintFailed = false;
        s_weatherTex.clear();
        s_waterUv.Release(), s_farWater.Release();
        SafeRelease(s_waterUvAtlas);
        SafeRelease(s_blockIdSrv), SafeRelease(s_blockIdTex);
        SafeRelease(s_blockIdAtlas), s_blockIdRetry = 0;
        SafeRelease(s_maskUvVs), SafeRelease(s_farVs), SafeRelease(s_maskOnePs), SafeRelease(s_farPs), SafeRelease(s_patchPs);
        SafeRelease(s_farLayout), SafeRelease(s_maskUvLayout), SafeRelease(s_farCb), SafeRelease(s_farInstances);
        s_farInstanceCap = 0;
        SafeRelease(s_depthFixPs), SafeRelease(s_waterSkyPs), SafeRelease(s_bakeFinalPs), SafeRelease(s_waterBlend), SafeRelease(s_geoDepthLe), SafeRelease(s_depthFixState), SafeRelease(s_depthAlways);
        ChunkMesh::Release();
        SafeRelease(s_raster), SafeRelease(s_noDepth), SafeRelease(s_white), SafeRelease(s_whiteSrv), SafeRelease(s_shadowDummy), SafeRelease(s_shadowSrv);
        s_gpuFailed = false;
        s_havePrev = false;
    }
}
