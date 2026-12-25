#include "profiler.h"
#ifdef CLAWZ_DEV // dev builds only, see profiler.h
#include <windows.h>
#include <tlhelp32.h>
#include <dxgi.h>
#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <map>
#include <string>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <vector>
#include "MinHook.h"
#include "chunkcapture.h"
#include "packs.h"
#include "game.h"
#include "state.h"
#include "performance.h"

void Log(const char* fmt, ...);

namespace
{
    ID3D11Device* s_device = nullptr;
    ID3D11DeviceContext* s_context = nullptr;
    LARGE_INTEGER s_freq{};
    DWORD s_presentThread = 0;

    // ---- D3D11 call counters (relaxed atomics: CreateBuffer can come from any thread) ----
    struct Counters
    {
        std::atomic<uint32_t> draws{0}, prims{0}, vbSets{0}, cbSets{0}, maps{0}, updates{0}, deferredDraws{0}, cmdLists{0};
        std::atomic<uint64_t> mapBytes{0}, updateBytes{0};
        std::atomic<uint32_t> createVB{0}, createIB{0}, createCB{0}, createOther{0}, createOffThread{0}, createTex{0};
        std::atomic<uint64_t> createBytes{0}, createVBBytes{0};
        std::atomic<uint64_t> createTicks{0}; // QPC ticks inside CreateBuffer on the render thread
    } s_c;
    constexpr auto R = std::memory_order_relaxed;

    template <class T> T Take(std::atomic<T>& a) { return a.exchange(0, R); }

    bool IsImmediate(ID3D11DeviceContext* ctx) { return ctx == s_context; }

    using DrawIndexedFn = void(STDMETHODCALLTYPE*)(ID3D11DeviceContext*, UINT, UINT, INT);
    using DrawFn = void(STDMETHODCALLTYPE*)(ID3D11DeviceContext*, UINT, UINT);
    using DrawIndexedInstancedFn = void(STDMETHODCALLTYPE*)(ID3D11DeviceContext*, UINT, UINT, UINT, INT, UINT);
    using DrawInstancedFn = void(STDMETHODCALLTYPE*)(ID3D11DeviceContext*, UINT, UINT, UINT, UINT);
    using MapFn = HRESULT(STDMETHODCALLTYPE*)(ID3D11DeviceContext*, ID3D11Resource*, UINT, D3D11_MAP, UINT, D3D11_MAPPED_SUBRESOURCE*);
    using SetVBFn = void(STDMETHODCALLTYPE*)(ID3D11DeviceContext*, UINT, UINT, ID3D11Buffer* const*, const UINT*, const UINT*);
    using SetCBFn = void(STDMETHODCALLTYPE*)(ID3D11DeviceContext*, UINT, UINT, ID3D11Buffer* const*);
    using UpdateFn = void(STDMETHODCALLTYPE*)(ID3D11DeviceContext*, ID3D11Resource*, UINT, const D3D11_BOX*, const void*, UINT, UINT);
    using ExecFn = void(STDMETHODCALLTYPE*)(ID3D11DeviceContext*, ID3D11CommandList*, BOOL);
    using CreateBufferFn = HRESULT(STDMETHODCALLTYPE*)(ID3D11Device*, const D3D11_BUFFER_DESC*, const D3D11_SUBRESOURCE_DATA*, ID3D11Buffer**);
    using CreateTex2DFn = HRESULT(STDMETHODCALLTYPE*)(ID3D11Device*, const D3D11_TEXTURE2D_DESC*, const D3D11_SUBRESOURCE_DATA*, ID3D11Texture2D**);

    DrawFn oDraw;
    DrawIndexedInstancedFn oDrawIndexedInstanced;
    DrawInstancedFn oDrawInstanced;
    MapFn oMap;
    SetVBFn oSetVB;
    SetCBFn oVSSetCB, oPSSetCB;
    UpdateFn oUpdate;
    ExecFn oExec;
    CreateBufferFn oCreateBuffer;
    CreateTex2DFn oCreateTex2D;

    void CountDraw(ID3D11DeviceContext* ctx, uint64_t prims)
    {
        if (!IsImmediate(ctx)) { s_c.deferredDraws.fetch_add(1, R); return; }
        s_c.draws.fetch_add(1, R);
        s_c.prims.fetch_add(static_cast<uint32_t>(std::min<uint64_t>(prims, 0xFFFFFFFFull)), R);
    }
    void STDMETHODCALLTYPE hkDraw(ID3D11DeviceContext* c, UINT count, UINT start)
    {
        CountDraw(c, count / 3);
        ChunkCapture::ProbeSequence(c, "Draw", count);
        oDraw(c, count, start);
    }
    void STDMETHODCALLTYPE hkDrawIndexedInstanced(ID3D11DeviceContext* c, UINT count, UINT inst, UINT start, INT base, UINT startInst)
    {
        CountDraw(c, uint64_t(count / 3) * inst);
        oDrawIndexedInstanced(c, count, inst, start, base, startInst);
    }
    void STDMETHODCALLTYPE hkDrawInstanced(ID3D11DeviceContext* c, UINT count, UINT inst, UINT start, UINT startInst)
    {
        CountDraw(c, uint64_t(count / 3) * inst);
        oDrawInstanced(c, count, inst, start, startInst);
    }
    UINT BufferBytes(ID3D11Resource* r)
    {
        if (!r) return 0;
        D3D11_RESOURCE_DIMENSION dim;
        r->GetType(&dim);
        if (dim != D3D11_RESOURCE_DIMENSION_BUFFER) return 0;
        D3D11_BUFFER_DESC d;
        static_cast<ID3D11Buffer*>(r)->GetDesc(&d);
        return d.ByteWidth;
    }
    HRESULT STDMETHODCALLTYPE hkMap(ID3D11DeviceContext* c, ID3D11Resource* r, UINT sub, D3D11_MAP type, UINT flags, D3D11_MAPPED_SUBRESOURCE* out)
    {
        if (IsImmediate(c) && type != D3D11_MAP_READ)
        {
            s_c.maps.fetch_add(1, R);
            s_c.mapBytes.fetch_add(BufferBytes(r), R);
        }
        return oMap(c, r, sub, type, flags, out);
    }
    void STDMETHODCALLTYPE hkSetVB(ID3D11DeviceContext* c, UINT slot, UINT n, ID3D11Buffer* const* b, const UINT* stride, const UINT* off)
    {
        if (IsImmediate(c)) s_c.vbSets.fetch_add(1, R);
        oSetVB(c, slot, n, b, stride, off);
    }
    void STDMETHODCALLTYPE hkVSSetCB(ID3D11DeviceContext* c, UINT slot, UINT n, ID3D11Buffer* const* b)
    {
        if (IsImmediate(c)) s_c.cbSets.fetch_add(1, R);
        oVSSetCB(c, slot, n, b);
    }
    void STDMETHODCALLTYPE hkPSSetCB(ID3D11DeviceContext* c, UINT slot, UINT n, ID3D11Buffer* const* b)
    {
        if (IsImmediate(c)) s_c.cbSets.fetch_add(1, R);
        oPSSetCB(c, slot, n, b);
    }
    void STDMETHODCALLTYPE hkUpdate(ID3D11DeviceContext* c, ID3D11Resource* r, UINT sub, const D3D11_BOX* box, const void* data, UINT row, UINT depth)
    {
        if (IsImmediate(c))
        {
            s_c.updates.fetch_add(1, R);
            s_c.updateBytes.fetch_add(box ? uint64_t(box->right - box->left) * std::max(1u, box->bottom - box->top) : BufferBytes(r), R);
        }
        oUpdate(c, r, sub, box, data, row, depth);
    }
    void STDMETHODCALLTYPE hkExec(ID3D11DeviceContext* c, ID3D11CommandList* list, BOOL restore)
    {
        s_c.cmdLists.fetch_add(1, R);
        oExec(c, list, restore);
    }
    HRESULT STDMETHODCALLTYPE hkCreateBuffer(ID3D11Device* d, const D3D11_BUFFER_DESC* desc, const D3D11_SUBRESOURCE_DATA* init, ID3D11Buffer** out)
    {
        if (desc)
        {
            if (desc->BindFlags & D3D11_BIND_VERTEX_BUFFER) s_c.createVB.fetch_add(1, R), s_c.createVBBytes.fetch_add(desc->ByteWidth, R);
            else if (desc->BindFlags & D3D11_BIND_INDEX_BUFFER) s_c.createIB.fetch_add(1, R);
            else if (desc->BindFlags & D3D11_BIND_CONSTANT_BUFFER) s_c.createCB.fetch_add(1, R);
            else s_c.createOther.fetch_add(1, R);
            s_c.createBytes.fetch_add(desc->ByteWidth, R);
            if (GetCurrentThreadId() != s_presentThread) s_c.createOffThread.fetch_add(1, R);
            else
            {
                LARGE_INTEGER a, b;
                QueryPerformanceCounter(&a);
                const HRESULT hr = oCreateBuffer(d, desc, init, out);
                QueryPerformanceCounter(&b);
                s_c.createTicks.fetch_add(b.QuadPart - a.QuadPart, R);
                return hr;
            }
        }
        return oCreateBuffer(d, desc, init, out);
    }
    HRESULT STDMETHODCALLTYPE hkCreateTex2D(ID3D11Device* d, const D3D11_TEXTURE2D_DESC* desc, const D3D11_SUBRESOURCE_DATA* init, ID3D11Texture2D** out)
    {
        s_c.createTex.fetch_add(1, R);
        return oCreateTex2D(d, desc, init, out);
    }

    struct HookDef { int slot; bool device; void* detour; void** original; const char* name; void* target = nullptr; bool ok = false; };
    HookDef s_hooks[] = {
        {13, false, reinterpret_cast<void*>(&hkDraw), reinterpret_cast<void**>(&oDraw), "Draw"},
        {14, false, reinterpret_cast<void*>(&hkMap), reinterpret_cast<void**>(&oMap), "Map"},
        {7, false, reinterpret_cast<void*>(&hkVSSetCB), reinterpret_cast<void**>(&oVSSetCB), "VSSetConstantBuffers"},
        {16, false, reinterpret_cast<void*>(&hkPSSetCB), reinterpret_cast<void**>(&oPSSetCB), "PSSetConstantBuffers"},
        {18, false, reinterpret_cast<void*>(&hkSetVB), reinterpret_cast<void**>(&oSetVB), "IASetVertexBuffers"},
        {20, false, reinterpret_cast<void*>(&hkDrawIndexedInstanced), reinterpret_cast<void**>(&oDrawIndexedInstanced), "DrawIndexedInstanced"},
        {21, false, reinterpret_cast<void*>(&hkDrawInstanced), reinterpret_cast<void**>(&oDrawInstanced), "DrawInstanced"},
        {48, false, reinterpret_cast<void*>(&hkUpdate), reinterpret_cast<void**>(&oUpdate), "UpdateSubresource"},
        {58, false, reinterpret_cast<void*>(&hkExec), reinterpret_cast<void**>(&oExec), "ExecuteCommandList"},
        {3, true, reinterpret_cast<void*>(&hkCreateBuffer), reinterpret_cast<void**>(&oCreateBuffer), "CreateBuffer"},
        {5, true, reinterpret_cast<void*>(&hkCreateTex2D), reinterpret_cast<void**>(&oCreateTex2D), "CreateTexture2D"},
    };
    // DrawIndexed itself is hooked by ChunkCapture (shader pack shadow pass, also in release builds).
    void CountDrawIndexed(ID3D11DeviceContext* c, UINT count) { CountDraw(c, count / 3); }
    void EnableHooks(bool on)
    {
        ChunkCapture::g_countDrawIndexed = on ? &CountDrawIndexed : nullptr;
        for (HookDef& h : s_hooks)
            if (h.ok) on ? MH_EnableHook(h.target) : MH_DisableHook(h.target);
    }

    // ---- GPU timestamps: a ring of query sets, read back a few frames later without stalling ----
    constexpr int kMarks = 5; // frame start, world end, stage work end, overlay start, present
    constexpr int kRing = 8;
    struct QuerySet
    {
        ID3D11Query* disjoint = nullptr;
        ID3D11Query* ts[kMarks] = {};
        unsigned issued = 0;   // bit per mark
        int frame = -1;        // record index, -1 = free
        bool open = false;
    };
    QuerySet s_ring[kRing];
    int s_ringHead = 0;
    QuerySet* s_cur = nullptr;
    bool s_gpuOk = false;

    // ---- per-frame records ----
    struct Frame
    {
        float frameMs = 0, cpuWorldMs = 0, cpuStageMs = 0, cpuUiMs = 0, cpuOverlayMs = 0, presentMs = 0;
        float gpuWorld = -1, gpuStage = -1, gpuUi = -1, gpuOverlay = -1, gpuTotal = -1;
        uint32_t draws = 0, drawsWorld = 0, primsK = 0, vbSets = 0, vbSetsWorld = 0, cbSets = 0, maps = 0, updates = 0, deferred = 0;
        uint32_t createVB = 0, createIB = 0, createCB = 0, createOther = 0, createOff = 0, createTex = 0;
        float mapKB = 0, updateKB = 0, createKB = 0, createVBKB = 0, createMs = 0;
        double t = 0; // seconds since start
    };
    std::vector<Frame> s_frames;
    Frame s_pending;
    bool s_recording = false, s_haveFrame = false;
    double s_duration = 0;
    LONGLONG s_t0 = 0, s_tFrame = 0, s_tWorld = 0, s_tStage = 0, s_tOverlay = 0, s_tPresent = 0;
    uint32_t s_drawsAtWorld = 0, s_vbAtWorld = 0;
    std::string s_label;
    enum class Mode { Idle, Turn, Fly, Rebuild } s_mode = Mode::Idle;
    bool s_rebuildPending = false;

    double Ms(LONGLONG a, LONGLONG b) { return a && b ? double(b - a) * 1000.0 / double(s_freq.QuadPart) : 0.0; }
    LONGLONG Now() { LARGE_INTEGER t; QueryPerformanceCounter(&t); return t.QuadPart; }

    // ---- thread CPU sampling ----
    struct ThreadInfo { ULONGLONG cpu = 0; uintptr_t start = 0; std::wstring name; };
    using NtQIT = LONG(NTAPI*)(HANDLE, ULONG, PVOID, ULONG, PULONG);
    using GetDescFn = HRESULT(WINAPI*)(HANDLE, PWSTR*);

    std::map<DWORD, ThreadInfo> SampleThreads()
    {
        static NtQIT ntq = reinterpret_cast<NtQIT>(GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "NtQueryInformationThread"));
        static GetDescFn getDesc = reinterpret_cast<GetDescFn>(GetProcAddress(GetModuleHandleW(L"kernelbase.dll"), "GetThreadDescription"));
        std::map<DWORD, ThreadInfo> out;
        HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
        if (snap == INVALID_HANDLE_VALUE) return out;
        THREADENTRY32 te{sizeof te};
        const DWORD pid = GetCurrentProcessId();
        for (BOOL ok = Thread32First(snap, &te); ok; ok = Thread32Next(snap, &te))
        {
            if (te.th32OwnerProcessID != pid) continue;
            HANDLE h = OpenThread(THREAD_QUERY_INFORMATION, FALSE, te.th32ThreadID);
            if (!h) h = OpenThread(THREAD_QUERY_LIMITED_INFORMATION, FALSE, te.th32ThreadID);
            if (!h) continue;
            ThreadInfo info;
            FILETIME c, e, k, u;
            if (GetThreadTimes(h, &c, &e, &k, &u))
                info.cpu = (ULONGLONG(k.dwHighDateTime) << 32 | k.dwLowDateTime) + (ULONGLONG(u.dwHighDateTime) << 32 | u.dwLowDateTime);
            if (ntq) ntq(h, 9 /* ThreadQuerySetWin32StartAddress */, &info.start, sizeof info.start, nullptr);
            PWSTR desc = nullptr;
            if (getDesc && SUCCEEDED(getDesc(h, &desc)) && desc)
            {
                info.name = desc;
                LocalFree(desc);
            }
            CloseHandle(h);
            out[te.th32ThreadID] = std::move(info);
        }
        CloseHandle(snap);
        return out;
    }
    std::map<DWORD, ThreadInfo> s_threadsStart;
    LONGLONG s_threadsT0 = 0;

    // ---- sampling profiler on the render thread: ~1 kHz, call stacks tagged with the frame in progress ----
    constexpr int kSampleDepth = 48;
    struct Sample { uint32_t frame; uint32_t depth; DWORD64 fn[kSampleDepth]; };
    std::vector<Sample> s_samples; // preallocated: nothing is allocated while the render thread is suspended
    std::atomic<size_t> s_sampleCount{0};
    std::atomic<uint32_t> s_frameIndex{0};
    std::atomic<bool> s_sampling{false};
    std::thread s_sampler;

    // Function start for a code address (from its unwind data), so samples group per function; split
    // (chained) parts are followed to the primary entry. 0 = no unwind data (leaf / unknown code).
    DWORD64 FunctionOf(DWORD64 pc, PRUNTIME_FUNCTION* entry, DWORD64* imageBase)
    {
        *entry = RtlLookupFunctionEntry(pc, imageBase, nullptr);
        if (!*entry) return 0;
        PRUNTIME_FUNCTION f = *entry;
        for (int guard = 0; guard < 8; ++guard)
        {
            if (f->UnwindData & 1) { f = reinterpret_cast<PRUNTIME_FUNCTION>(*imageBase + (f->UnwindData & ~1u)); continue; }
            const BYTE* info = reinterpret_cast<const BYTE*>(*imageBase + f->UnwindData);
            if (!((info[0] >> 3) & 4)) break; // UNW_FLAG_CHAININFO
            const BYTE codes = info[2];
            f = reinterpret_cast<PRUNTIME_FUNCTION>(const_cast<BYTE*>(info) + 4 + ((codes + 1) & ~1) * 2);
        }
        return *imageBase + f->BeginAddress;
    }

    void SamplerLoop(DWORD tid)
    {
        HANDLE t = OpenThread(THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT | THREAD_QUERY_INFORMATION, FALSE, tid);
        if (!t) { Log("perf: sampler could not open the render thread (%lu)", GetLastError()); return; }
        HANDLE timer = CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS);
        SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_TIME_CRITICAL);
        while (s_sampling.load())
        {
            LARGE_INTEGER due;
            due.QuadPart = -10000; // 1 ms
            if (timer && SetWaitableTimer(timer, &due, 0, nullptr, nullptr, FALSE)) WaitForSingleObject(timer, 10);
            else Sleep(1);
            const size_t i = s_sampleCount.load();
            if (i >= s_samples.size()) break;
            Sample& smp = s_samples[i];
            if (SuspendThread(t) == DWORD(-1)) break;
            CONTEXT ctx{};
            ctx.ContextFlags = CONTEXT_FULL;
            smp.frame = s_frameIndex.load();
            smp.depth = 0;
            if (GetThreadContext(t, &ctx))
            {
                while (smp.depth < kSampleDepth && ctx.Rip)
                {
                    PRUNTIME_FUNCTION fn;
                    DWORD64 base = 0;
                    const DWORD64 start = FunctionOf(ctx.Rip, &fn, &base);
                    smp.fn[smp.depth++] = start ? start : ctx.Rip;
                    if (fn)
                    {
                        void* handler = nullptr;
                        DWORD64 frame = 0;
                        RtlVirtualUnwind(UNW_FLAG_NHANDLER, base, ctx.Rip, fn, &ctx, &handler, &frame, nullptr);
                    }
                    else
                    {
                        if (!ctx.Rsp || IsBadReadPtr(reinterpret_cast<void*>(ctx.Rsp), 8)) break;
                        ctx.Rip = *reinterpret_cast<DWORD64*>(ctx.Rsp);
                        ctx.Rsp += 8;
                    }
                }
            }
            ResumeThread(t);
            if (smp.depth) s_sampleCount.store(i + 1);
        }
        if (timer) CloseHandle(timer);
        CloseHandle(t);
    }

    void StartSampler()
    {
        s_samples.assign(static_cast<size_t>(s_duration * 1100) + 512, Sample{});
        s_sampleCount = 0;
        s_frameIndex = 0;
        s_sampling = true;
        s_sampler = std::thread(SamplerLoop, s_presentThread);
    }
    void StopSampler()
    {
        s_sampling = false;
        if (s_sampler.joinable()) s_sampler.join();
    }

    std::string Where(uintptr_t addr)
    {
        char buf[160];
        HMODULE mod = nullptr;
        if (addr && GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                                       reinterpret_cast<LPCWSTR>(addr), &mod))
        {
            if (mod == GetModuleHandleW(nullptr))
            {
                sprintf_s(buf, "game 0x%llx", 0x140000000ull + (addr - reinterpret_cast<uintptr_t>(mod)));
                return buf;
            }
            wchar_t path[MAX_PATH];
            GetModuleFileNameW(mod, path, MAX_PATH);
            const wchar_t* base = wcsrchr(path, L'\\');
            sprintf_s(buf, "%ls+0x%llx", base ? base + 1 : path, static_cast<unsigned long long>(addr - reinterpret_cast<uintptr_t>(mod)));
            return buf;
        }
        sprintf_s(buf, "0x%llx", static_cast<unsigned long long>(addr));
        return buf;
    }

    // ---- report ----
    double Pct(std::vector<float> v, double p)
    {
        if (v.empty()) return 0;
        std::sort(v.begin(), v.end());
        const size_t i = std::min(v.size() - 1, static_cast<size_t>(std::ceil(p * v.size())) - (p > 0 ? 1 : 0));
        return v[i];
    }
    template <class F> std::vector<float> Column(F get, bool skipNegative = false)
    {
        std::vector<float> v;
        v.reserve(s_frames.size());
        for (const Frame& f : s_frames)
        {
            const float x = get(f);
            if (!skipNegative || x >= 0) v.push_back(x);
        }
        return v;
    }
    double Avg(const std::vector<float>& v)
    {
        double s = 0;
        for (float x : v) s += x;
        return v.empty() ? 0 : s / v.size();
    }

    void ReportThreads(double wallSec)
    {
        std::map<DWORD, ThreadInfo> end = SampleThreads();
        struct Row { DWORD tid; double pct; const ThreadInfo* info; };
        std::vector<Row> rows;
        double total = 0;
        for (const auto& [tid, info] : end)
        {
            auto it = s_threadsStart.find(tid);
            const ULONGLONG before = it != s_threadsStart.end() ? it->second.cpu : 0;
            const double pct = (info.cpu - before) / 1e7 / wallSec * 100.0;
            total += pct;
            rows.push_back({tid, pct, &info});
        }
        std::sort(rows.begin(), rows.end(), [](const Row& a, const Row& b) { return a.pct > b.pct; });
        const DWORD cpus = std::max<DWORD>(1, GetActiveProcessorCount(ALL_PROCESSOR_GROUPS));
        Log("perf: threads: %zu, process CPU %.0f%% of one core (%lu logical = %.0f%% of the machine)", rows.size(), total, cpus, total / cpus);
        // Grouped by start address: thread pools show up as N threads sharing one entry point.
        std::map<uintptr_t, std::pair<int, double>> groups;
        for (const Row& r : rows) { auto& g = groups[r.info->start]; ++g.first; g.second += r.pct; }
        std::vector<std::pair<uintptr_t, std::pair<int, double>>> sorted(groups.begin(), groups.end());
        std::sort(sorted.begin(), sorted.end(), [](auto& a, auto& b) { return a.second.second > b.second.second; });
        for (size_t i = 0; i < sorted.size() && i < 10; ++i)
            if (sorted[i].second.second >= 0.5)
                Log("perf:   group %-34s x%-2d total %5.1f%%", Where(sorted[i].first).c_str(), sorted[i].second.first, sorted[i].second.second);
        for (size_t i = 0; i < rows.size() && i < 14; ++i)
        {
            if (rows[i].pct < 1.0) break;
            Log("perf:   thread %6lu %5.1f%%  %-34s %ls%s", rows[i].tid, rows[i].pct, Where(rows[i].info->start).c_str(),
                rows[i].info->name.c_str(), rows[i].tid == s_presentThread ? "  [present/render thread]" : "");
        }
    }

    void WriteCsv()
    {
        wchar_t path[MAX_PATH];
        GetTempPathW(MAX_PATH, path);
        wchar_t file[64];
        swprintf_s(file, L"clawz-perf-%hs.csv", s_label.c_str());
        wcscat_s(path, file);
        FILE* f = nullptr;
        if (_wfopen_s(&f, path, L"w") || !f) return;
        fprintf(f, "t,frameMs,cpuWorldMs,cpuStageMs,cpuUiMs,cpuOverlayMs,presentMs,gpuWorld,gpuStage,gpuUi,gpuOverlay,gpuTotal,"
                   "draws,drawsWorld,primsK,vbSets,vbSetsWorld,cbSets,maps,mapKB,updates,updateKB,createVB,createVBKB,createIB,createCB,createOther,createKB,createOff,createTex,deferred\n");
        for (const Frame& r : s_frames)
            fprintf(f, "%.4f,%.3f,%.3f,%.3f,%.3f,%.3f,%.3f,%.3f,%.3f,%.3f,%.3f,%.3f,%u,%u,%u,%u,%u,%u,%u,%.1f,%u,%.1f,%u,%.1f,%u,%u,%u,%.1f,%u,%u,%u\n",
                    r.t, r.frameMs, r.cpuWorldMs, r.cpuStageMs, r.cpuUiMs, r.cpuOverlayMs, r.presentMs, r.gpuWorld, r.gpuStage, r.gpuUi,
                    r.gpuOverlay, r.gpuTotal, r.draws, r.drawsWorld, r.primsK, r.vbSets, r.vbSetsWorld, r.cbSets, r.maps, r.mapKB, r.updates,
                    r.updateKB, r.createVB, r.createVBKB, r.createIB, r.createCB, r.createOther, r.createKB, r.createOff, r.createTex, r.deferred);
        fclose(f);
    }

    std::string Name(DWORD64 a)
    {
        static const DWORD64 exe = reinterpret_cast<DWORD64>(GetModuleHandleW(nullptr));
        char buf[128];
        HMODULE mod = nullptr;
        if (GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                               reinterpret_cast<LPCWSTR>(a), &mod) && mod)
        {
            if (reinterpret_cast<DWORD64>(mod) == exe) { sprintf_s(buf, "0x%llx", a - exe + 0x140000000ull); return buf; }
            char path[MAX_PATH] = "";
            GetModuleFileNameA(mod, path, MAX_PATH);
            const char* n = strrchr(path, '\\');
            sprintf_s(buf, "%s+0x%llx", n ? n + 1 : path, a - reinterpret_cast<DWORD64>(mod));
            return buf;
        }
        sprintf_s(buf, "0x%llx", a);
        return buf;
    }

    // Where the render thread's time goes: per function, ms per frame (inclusive) in spike frames vs
    // normal frames, sorted by the difference; self time per module (waits show as ntdll / win32u).
    void ReportSamples(double spikeMs)
    {
        const size_t n = s_sampleCount.load();
        if (n < 50 || s_frames.empty()) { Log("perf: sampler: %zu samples (too few)", n); return; }
        const double msPerSample = s_frames.back().t * 1000.0 / n;
        int spikeFrames = 0, normalFrames = 0;
        for (const Frame& f : s_frames) (f.frameMs > spikeMs ? spikeFrames : normalFrames)++;
        std::unordered_map<DWORD64, std::pair<int, int>> incl; // samples in spike / normal frames
        std::unordered_map<std::string, std::pair<int, int>> self;
        std::unordered_set<DWORD64> seen;
        for (size_t i = 0; i < n; ++i)
        {
            const Sample& smp = s_samples[i];
            if (smp.frame >= s_frames.size()) continue;
            const bool spike = s_frames[smp.frame].frameMs > spikeMs;
            seen.clear();
            for (uint32_t d = 0; d < smp.depth; ++d)
                if (seen.insert(smp.fn[d]).second) (spike ? incl[smp.fn[d]].first : incl[smp.fn[d]].second)++;
            std::string mod = Name(smp.fn[0]);
            mod = mod.rfind("0x", 0) == 0 ? "game" : mod.substr(0, mod.find('+'));
            (spike ? self[mod].first : self[mod].second)++;
        }
        Log("perf: sampler: %zu render-thread samples (%.2f ms each), %d spike / %d normal frames", n, msPerSample, spikeFrames, normalFrames);
        auto perFrame = [&](int count, int frames) { return frames ? count * msPerSample / frames : 0.0; };
        std::vector<std::pair<std::string, std::pair<int, int>>> mods(self.begin(), self.end());
        std::sort(mods.begin(), mods.end(), [](auto& a, auto& b) { return a.second.first + a.second.second > b.second.first + b.second.second; });
        for (size_t i = 0; i < mods.size() && i < 8; ++i)
            Log("perf:   self %-22s spike %6.2f ms/frame | normal %6.2f ms/frame", mods[i].first.c_str(),
                perFrame(mods[i].second.first, spikeFrames), perFrame(mods[i].second.second, normalFrames));
        std::vector<std::pair<DWORD64, std::pair<int, int>>> fns(incl.begin(), incl.end());
        auto score = [&](const std::pair<int, int>& c) { return perFrame(c.first, spikeFrames) - perFrame(c.second, normalFrames); };
        std::sort(fns.begin(), fns.end(), [&](auto& a, auto& b) { return score(a.second) > score(b.second); });
        if (spikeFrames)
        {
            Log("perf:   functions costing more in spike frames (inclusive ms/frame):");
            for (size_t i = 0; i < fns.size() && i < 28; ++i)
                Log("perf:     %-34s spike %6.2f | normal %6.2f", Name(fns[i].first).c_str(), perFrame(fns[i].second.first, spikeFrames),
                    perFrame(fns[i].second.second, normalFrames));
        }
        // The single worst frame on its own (rare hitches vanish in the averages).
        uint32_t worst = 0;
        for (uint32_t i = 1; i < s_frames.size(); ++i)
            if (s_frames[i].frameMs > s_frames[worst].frameMs) worst = i;
        std::unordered_map<DWORD64, int> inWorst;
        int worstSamples = 0;
        for (size_t i = 0; i < n; ++i)
        {
            const Sample& smp = s_samples[i];
            if (smp.frame != worst) continue;
            ++worstSamples;
            seen.clear();
            for (uint32_t d = 0; d < smp.depth; ++d)
                if (seen.insert(smp.fn[d]).second) ++inWorst[smp.fn[d]];
        }
        if (worstSamples)
        {
            std::vector<std::pair<DWORD64, int>> w(inWorst.begin(), inWorst.end());
            std::sort(w.begin(), w.end(), [](auto& a, auto& b) { return a.second > b.second; });
            Log("perf:   worst frame (t=%.2fs, %.1f ms, %d samples), deepest functions present in most samples:", s_frames[worst].t,
                s_frames[worst].frameMs, worstSamples);
            int shown = 0;
            for (const auto& [fn, c] : w)
            {
                if (c * 2 < worstSamples || shown >= 40) break; // in at least half of its samples
                Log("perf:     %-34s %d/%d", Name(fn).c_str(), c, worstSamples);
                ++shown;
            }
        }
        std::sort(fns.begin(), fns.end(), [&](auto& a, auto& b) { return a.second.second > b.second.second; });
        Log("perf:   heaviest functions in normal frames (inclusive ms/frame):");
        for (size_t i = 0; i < fns.size() && i < 24; ++i)
            Log("perf:     %-34s normal %6.2f | spike %6.2f", Name(fns[i].first).c_str(), perFrame(fns[i].second.second, normalFrames),
                perFrame(fns[i].second.first, spikeFrames));
    }

    void Report()
    {
        const double wall = s_frames.empty() ? 0 : s_frames.back().t;
        if (s_frames.size() < 10 || wall <= 0) { Log("perf: %s: too few frames (%zu)", s_label.c_str(), s_frames.size()); return; }
        auto ft = Column([](const Frame& f) { return f.frameMs; });
        const double p50 = Pct(ft, 0.5), p99 = Pct(ft, 0.99), mx = Pct(ft, 1.0);
        Log("perf: ==== %s: %zu frames in %.1f s ====", s_label.c_str(), s_frames.size(), wall);
        Log("perf: fps avg %.1f | frame ms avg %.2f p50 %.2f p90 %.2f p99 %.2f p99.9 %.2f max %.2f | 1%% low %.0f fps",
            s_frames.size() / wall, Avg(ft), p50, Pct(ft, 0.9), p99, Pct(ft, 0.999), mx, 1000.0 / p99);
        auto cw = Column([](const Frame& f) { return f.cpuWorldMs; });
        auto cs = Column([](const Frame& f) { return f.cpuStageMs; });
        auto cu = Column([](const Frame& f) { return f.cpuUiMs; });
        auto co = Column([](const Frame& f) { return f.cpuOverlayMs; });
        auto pr = Column([](const Frame& f) { return f.presentMs; });
        Log("perf: CPU ms (render thread)  game+world avg %.2f p99 %.2f | our stage %.2f | game UI %.2f | our overlay %.2f | in Present avg %.2f p99 %.2f",
            Avg(cw), Pct(cw, 0.99), Avg(cs), Avg(cu), Avg(co), Avg(pr), Pct(pr, 0.99));
        auto gw = Column([](const Frame& f) { return f.gpuWorld; }, true);
        auto gt = Column([](const Frame& f) { return f.gpuTotal; }, true);
        auto gs = Column([](const Frame& f) { return f.gpuStage; }, true);
        auto gu = Column([](const Frame& f) { return f.gpuUi; }, true);
        auto go = Column([](const Frame& f) { return f.gpuOverlay; }, true);
        if (!gt.empty())
            Log("perf: GPU ms  total avg %.2f p99 %.2f | world avg %.2f p99 %.2f | our stage (post/blur) %.2f | game UI %.2f | our overlay %.2f  (%zu frames timed)",
                Avg(gt), Pct(gt, 0.99), Avg(gw), Pct(gw, 0.99), Avg(gs), Avg(gu), Avg(go), gt.size());
        else
            Log("perf: GPU timing unavailable");
        auto dr = Column([](const Frame& f) { return float(f.draws); });
        auto dw = Column([](const Frame& f) { return float(f.drawsWorld); });
        auto pk = Column([](const Frame& f) { return float(f.primsK); });
        auto vb = Column([](const Frame& f) { return float(f.vbSetsWorld); });
        auto cb = Column([](const Frame& f) { return float(f.cbSets); });
        auto mp = Column([](const Frame& f) { return float(f.maps); });
        auto mk = Column([](const Frame& f) { return f.mapKB; });
        auto up = Column([](const Frame& f) { return float(f.updates); });
        auto uk = Column([](const Frame& f) { return f.updateKB; });
        Log("perf: per frame  draws avg %.0f max %.0f (world %.0f) | triangles %.0fk | VB binds (world) %.0f | CB binds %.0f | Map %.0f (%.0f KB) | UpdateSubresource %.0f (%.0f KB)",
            Avg(dr), Pct(dr, 1.0), Avg(dw), Avg(pk), Avg(vb), Avg(cb), Avg(mp), Avg(mk), Avg(up), Avg(uk));
        double vbN = 0, vbKB = 0, ibN = 0, cbN = 0, otherN = 0, offN = 0, texN = 0, deferred = 0;
        for (const Frame& f : s_frames)
            vbN += f.createVB, vbKB += f.createVBKB, ibN += f.createIB, cbN += f.createCB, otherN += f.createOther, offN += f.createOff,
            texN += f.createTex, deferred += f.deferred;
        Log("perf: created  VB %.0f (%.1f MB) | IB %.0f | CB %.0f | other %.0f | off the render thread %.0f | textures %.0f | deferred-context draws %.0f",
            vbN, vbKB / 1024.0, ibN, cbN, otherN, offN, texN, deferred);
        // Chunk arrival curve: when 25/50/90/100 % of the vertex-buffer bytes were created.
        if (vbKB > 0)
        {
            double acc = 0;
            double at[4] = {-1, -1, -1, -1};
            const double marks[4] = {0.25, 0.5, 0.9, 1.0};
            for (const Frame& f : s_frames)
            {
                acc += f.createVBKB;
                for (int i = 0; i < 4; ++i)
                    if (at[i] < 0 && acc >= vbKB * marks[i] - 1e-6) at[i] = f.t;
            }
            Log("perf: vertex buffers created by  25%% %.2f s | 50%% %.2f s | 90%% %.2f s | 100%% %.2f s", at[0], at[1], at[2], at[3]);
        }
        // Spikes: what was different in the slow frames.
        // Slow frame = clearly missed the usual cadence (at 144 Hz: > ~10 ms, a dropped vsync).
        const double spike = std::max(p50 * 1.45, p50 + 3.0);
        Frame inS{}, inN{};
        int nS = 0, nN = 0;
        for (const Frame& f : s_frames)
        {
            Frame& a = f.frameMs > spike ? inS : inN;
            (f.frameMs > spike ? nS : nN)++;
            a.frameMs += f.frameMs, a.cpuWorldMs += f.cpuWorldMs, a.presentMs += f.presentMs, a.draws += f.draws;
            a.createVB += f.createVB, a.createVBKB += f.createVBKB, a.updateKB += f.updateKB, a.mapKB += f.mapKB, a.createTex += f.createTex;
            a.createMs += f.createMs;
            if (f.gpuTotal >= 0) a.gpuTotal += f.gpuTotal;
        }
        auto line = [](const char* what, const Frame& a, int n) {
            if (!n) return;
            Log("perf:   %-7s %5d frames: frame %.2f ms, CPU game+world %.2f, in Present %.2f, GPU %.2f, draws %.0f, VB created %.2f (%.1f KB, %.2f ms), update %.1f KB, map %.1f KB, textures %.2f",
                what, n, a.frameMs / n, a.cpuWorldMs / n, a.presentMs / n, a.gpuTotal / n, double(a.draws) / n, double(a.createVB) / n,
                a.createVBKB / n, a.createMs / n, a.updateKB / n, a.mapKB / n, double(a.createTex) / n);
        };
        Log("perf: spikes (> %.1f ms): %d", spike, nS);
        line("spikes", inS, nS);
        line("normal", inN, nN);
        std::vector<const Frame*> worst;
        for (const Frame& f : s_frames) worst.push_back(&f);
        std::partial_sort(worst.begin(), worst.begin() + std::min<size_t>(6, worst.size()), worst.end(),
                          [](const Frame* a, const Frame* b) { return a->frameMs > b->frameMs; });
        for (size_t i = 0; i < 6 && i < worst.size(); ++i)
        {
            const Frame& f = *worst[i];
            Log("perf:   worst t=%.2fs %.1f ms: CPU world %.1f stage %.1f ui %.1f overlay %.1f present %.1f | GPU %.1f | draws %u, VB created %u (%.0f KB), update %.0f KB, textures %u",
                f.t, f.frameMs, f.cpuWorldMs, f.cpuStageMs, f.cpuUiMs, f.cpuOverlayMs, f.presentMs, f.gpuTotal, f.draws, f.createVB, f.createVBKB,
                f.updateKB, f.createTex);
        }
        {
            PerfStats::ChunkSending& c = PerfStats::Chunks();
            const double ms = 1000.0 / double(s_freq.QuadPart);
            if (c.ticks.load())
                Log("perf: server chunk sending: %u passes (%u sent something), %u chunks sent (max %u in one tick, %.3f ms each), %u not ready, %u deferred | pass avg %.2f ms max %.2f ms | cap %u radius %u, queue max %u",
                    c.ticks.load(), c.ticksWithSends.load(), c.sent.load(), c.maxSentPerTick.load(),
                    c.sent.load() ? c.sendTicks.load() * ms / c.sent.load() : 0.0, c.notReady.load(), c.deferred.load(),
                    c.passTicks.load() * ms / c.ticks.load(), c.maxPassTicks.load() * ms, c.cap.load(), c.radius.load(), c.maxQueue.load());
            else
                Log("perf: server chunk sending: none (joined server, or not in a world)");
            PerfStats::TaskQueue& t = PerfStats::Tasks();
            const uint32_t allowed = t.calls.load() - t.skipped.load();
            if (t.calls.load())
                Log("perf: main-thread tasks: %u frames, %u skipped by the game, %u limited to %u fps | ran %.2f ms/frame avg, max %.2f ms | budget avg game %.2f ms, ours %.2f ms",
                    t.calls.load(), t.skipped.load(), t.limited.load(), t.targetFps.load(), t.runTicks.load() * ms / t.calls.load(),
                    t.maxRunTicks.load() * ms, allowed ? t.gameBudgetUs.load() / 1000.0 / allowed : 0.0, allowed ? t.ourBudgetUs.load() / 1000.0 / allowed : 0.0);
        }
        ReportThreads((Now() - s_threadsT0) / double(s_freq.QuadPart));
        ReportSamples(spike);
        WriteCsv();
    }

    void Stop()
    {
        s_recording = false;
        StopSampler();
        State::benchYawRate = 0.f;
        State::benchForward = false;
        EnableHooks(false);
        // Drain GPU queries still in flight (a few ms wait at most, debug only).
        for (int spin = 0; spin < 200; ++spin)
        {
            bool pending = false;
            for (QuerySet& q : s_ring)
                if (q.frame >= 0)
                {
                    D3D11_QUERY_DATA_TIMESTAMP_DISJOINT dj;
                    if (s_context->GetData(q.disjoint, &dj, sizeof dj, 0) != S_OK) { pending = true; continue; }
                    UINT64 t[kMarks] = {};
                    bool all = !dj.Disjoint;
                    for (int m = 0; m < kMarks && all; ++m)
                        if ((q.issued >> m & 1) && s_context->GetData(q.ts[m], &t[m], sizeof t[m], 0) != S_OK) all = false;
                    if (all && q.frame < static_cast<int>(s_frames.size()))
                    {
                        Frame& f = s_frames[q.frame];
                        const double k = 1000.0 / double(dj.Frequency);
                        auto seg = [&](int a, int b) { return (q.issued >> a & 1) && (q.issued >> b & 1) ? float((t[b] - t[a]) * k) : -1.f; };
                        f.gpuWorld = seg(0, 1), f.gpuStage = seg(1, 2), f.gpuUi = seg(2, 3), f.gpuOverlay = seg(3, 4), f.gpuTotal = seg(0, 4);
                    }
                    q.frame = -1;
                }
            if (!pending) break;
            Sleep(1);
        }
        s_cur = nullptr;
        Report();
    }

    void ReadGpu()
    {
        for (QuerySet& q : s_ring)
        {
            if (q.frame < 0 || q.open) continue;
            D3D11_QUERY_DATA_TIMESTAMP_DISJOINT dj;
            if (s_context->GetData(q.disjoint, &dj, sizeof dj, D3D11_ASYNC_GETDATA_DONOTFLUSH) != S_OK) continue;
            UINT64 t[kMarks] = {};
            bool all = !dj.Disjoint;
            for (int m = 0; m < kMarks && all; ++m)
                if ((q.issued >> m & 1) && s_context->GetData(q.ts[m], &t[m], sizeof t[m], D3D11_ASYNC_GETDATA_DONOTFLUSH) != S_OK) all = false;
            if (!all && !dj.Disjoint) continue; // not ready yet
            if (all && q.frame < static_cast<int>(s_frames.size()))
            {
                Frame& f = s_frames[q.frame];
                const double k = 1000.0 / double(dj.Frequency);
                auto seg = [&](int a, int b) { return (q.issued >> a & 1) && (q.issued >> b & 1) ? float((t[b] - t[a]) * k) : -1.f; };
                f.gpuWorld = seg(0, 1), f.gpuStage = seg(1, 2), f.gpuUi = seg(2, 3), f.gpuOverlay = seg(3, 4), f.gpuTotal = seg(0, 4);
            }
            q.frame = -1;
        }
    }

    void GpuMark(int mark)
    {
        if (!s_cur || GetCurrentThreadId() != s_presentThread) return;
        s_context->End(s_cur->ts[mark]);
        s_cur->issued |= 1u << mark;
    }

    // Camera pitch (degrees, 0 = horizon): current and previous-tick value, so nothing interpolates.
    void SetPitch(float pitch)
    {
        if (const uintptr_t p = Game::LocalPlayer())
        {
            float* rot = reinterpret_cast<float*>(p + 0xB8);
            rot[0] = rot[2] = pitch;
        }
    }

    void SetYaw(float yaw)
    {
        if (const uintptr_t p = Game::LocalPlayer())
        {
            float* rot = reinterpret_cast<float*>(p + 0xB8);
            rot[1] = rot[3] = yaw;
        }
    }

    void Begin(const char* label, double seconds, Mode mode)
    {
        if (s_recording || !s_context) return;
        s_label = label;
        s_duration = std::clamp(seconds, 1.0, 120.0);
        s_mode = mode;
        s_frames.clear();
        s_frames.reserve(static_cast<size_t>(s_duration * 400) + 64);
        for (QuerySet& q : s_ring) q.frame = -1, q.open = false, q.issued = 0;
        s_cur = nullptr;
        // zero counters
        Take(s_c.draws), Take(s_c.prims), Take(s_c.vbSets), Take(s_c.cbSets), Take(s_c.maps), Take(s_c.updates), Take(s_c.deferredDraws), Take(s_c.cmdLists);
        Take(s_c.mapBytes), Take(s_c.updateBytes), Take(s_c.createVB), Take(s_c.createIB), Take(s_c.createCB), Take(s_c.createOther);
        Take(s_c.createOffThread), Take(s_c.createTex), Take(s_c.createBytes), Take(s_c.createVBBytes);
        s_haveFrame = false;
        s_t0 = 0;
        s_threadsStart = SampleThreads();
        s_threadsT0 = Now();
        EnableHooks(true);
        StartSampler();
        PerfStats::Reset();
        s_recording = true;
        if (mode == Mode::Turn || mode == Mode::Fly) SetPitch(0.f); // look at the horizon: the whole render distance
        if (mode == Mode::Turn) State::benchYawRate = static_cast<float>(360.0 / s_duration);
        if (mode == Mode::Fly) State::benchForward = true;
        s_rebuildPending = mode == Mode::Rebuild;
        Log("perf: recording '%s' for %.0f s", label, s_duration);
    }
}

namespace Profiler
{
    void Install(ID3D11Device* device, ID3D11DeviceContext* context)
    {
        s_device = device;
        s_context = context;
        QueryPerformanceFrequency(&s_freq);
        s_presentThread = GetCurrentThreadId();
        void** ctxVt = *reinterpret_cast<void***>(context);
        void** devVt = *reinterpret_cast<void***>(device);
        int ok = 0;
        for (HookDef& h : s_hooks)
        {
            h.target = (h.device ? devVt : ctxVt)[h.slot];
            h.ok = MH_CreateHook(h.target, h.detour, h.original) == MH_OK;
            ok += h.ok;
        }
        D3D11_QUERY_DESC qd{D3D11_QUERY_TIMESTAMP_DISJOINT, 0};
        s_gpuOk = true;
        for (QuerySet& q : s_ring)
        {
            qd.Query = D3D11_QUERY_TIMESTAMP_DISJOINT;
            s_gpuOk &= SUCCEEDED(device->CreateQuery(&qd, &q.disjoint));
            qd.Query = D3D11_QUERY_TIMESTAMP;
            for (ID3D11Query*& t : q.ts) s_gpuOk &= SUCCEEDED(device->CreateQuery(&qd, &t));
        }
        // Which GPU the game runs on (a laptop/desktop with an iGPU can put it on the slow one).
        IDXGIDevice* dxgi = nullptr;
        IDXGIAdapter* adapter = nullptr;
        if (SUCCEEDED(device->QueryInterface(IID_PPV_ARGS(&dxgi))) && SUCCEEDED(dxgi->GetAdapter(&adapter)))
        {
            DXGI_ADAPTER_DESC d{};
            adapter->GetDesc(&d);
            Log("perf: game GPU = %ls (%llu MB VRAM), feature level 0x%x", d.Description,
                static_cast<unsigned long long>(d.DedicatedVideoMemory >> 20), device->GetFeatureLevel());
        }
        if (adapter) adapter->Release();
        if (dxgi) dxgi->Release();
        Log("perf: profiler ready (%d/%zu call hooks, GPU timestamps %s)", ok, std::size(s_hooks), s_gpuOk ? "ok" : "unavailable");
    }

    void Release()
    {
        if (s_recording) { s_recording = false; StopSampler(); EnableHooks(false); }
        for (HookDef& h : s_hooks)
            if (h.ok) MH_RemoveHook(h.target), h.ok = false;
        for (QuerySet& q : s_ring)
        {
            if (q.disjoint) q.disjoint->Release(), q.disjoint = nullptr;
            for (ID3D11Query*& t : q.ts)
                if (t) t->Release(), t = nullptr;
        }
        s_context = nullptr;
        s_device = nullptr;
    }

    bool Recording() { return s_recording; }

    void Command(const char* args)
    {
        // perf:<sec>[:label] | perf:turn:<sec> | perf:fly:<sec> | perf:rebuild:<sec> | perf:pitch:<deg>
        if (!strncmp(args, "pitch:", 6)) { SetPitch(static_cast<float>(atof(args + 6))); return; }
        if (!strncmp(args, "yaw:", 4)) { SetYaw(static_cast<float>(atof(args + 4))); return; }
        if (!strncmp(args, "look:", 5)) // perf:look:<dyaw>,<dpitch> turns relative to the current view
        {
            float dy = 0, dp = 0;
            sscanf_s(args + 5, "%f,%f", &dy, &dp);
            if (const uintptr_t p = Game::LocalPlayer())
            {
                float* rot = reinterpret_cast<float*>(p + 0xB8);
                SetPitch(rot[0] + dp), SetYaw(rot[1] + dy);
                Log("perf: look pitch %.1f yaw %.1f", rot[0], rot[1]);
            }
            return;
        }
        Mode mode = Mode::Idle;
        const char* rest = args;
        if (!strncmp(args, "turn:", 5)) mode = Mode::Turn, rest = args + 5;
        else if (!strncmp(args, "fly:", 4)) mode = Mode::Fly, rest = args + 4;
        else if (!strncmp(args, "rebuild:", 8)) mode = Mode::Rebuild, rest = args + 8;
        const double seconds = atof(rest);
        const char* colon = strchr(rest, ':');
        char label[48];
        if (colon && colon[1]) strncpy_s(label, colon + 1, _TRUNCATE);
        else strcpy_s(label, mode == Mode::Turn ? "turn" : mode == Mode::Fly ? "fly" : mode == Mode::Rebuild ? "rebuild" : "idle");
        for (char* c = label; *c; ++c)
            if (!isalnum(static_cast<unsigned char>(*c)) && *c != '-' && *c != '_') *c = '_';
        if (s_recording) { Log("perf: already recording"); return; }
        Begin(label, seconds > 0 ? seconds : 10.0, mode);
    }

    void MarkFrameStart()
    {
        if (!s_recording) return;
        if (GetCurrentThreadId() != s_presentThread) return;
        const LONGLONG now = Now();
        // Close the previous frame.
        if (s_haveFrame)
        {
            Frame& f = s_pending;
            f.frameMs = static_cast<float>(Ms(s_tFrame, now));
            f.cpuWorldMs = static_cast<float>(Ms(s_tFrame, s_tWorld));
            f.cpuStageMs = static_cast<float>(Ms(s_tWorld, s_tStage));
            f.cpuUiMs = static_cast<float>(Ms(s_tStage, s_tOverlay));
            f.cpuOverlayMs = static_cast<float>(Ms(s_tOverlay, s_tPresent));
            f.presentMs = static_cast<float>(Ms(s_tPresent, now));
            f.draws = Take(s_c.draws);
            f.drawsWorld = s_tWorld ? s_drawsAtWorld : 0;
            f.primsK = Take(s_c.prims) / 1000;
            f.vbSets = Take(s_c.vbSets);
            f.vbSetsWorld = s_tWorld ? s_vbAtWorld : 0;
            f.cbSets = Take(s_c.cbSets);
            f.maps = Take(s_c.maps);
            f.mapKB = Take(s_c.mapBytes) / 1024.f;
            f.updates = Take(s_c.updates);
            f.updateKB = Take(s_c.updateBytes) / 1024.f;
            f.createVB = Take(s_c.createVB);
            f.createVBKB = Take(s_c.createVBBytes) / 1024.f;
            f.createIB = Take(s_c.createIB);
            f.createCB = Take(s_c.createCB);
            f.createOther = Take(s_c.createOther);
            f.createKB = Take(s_c.createBytes) / 1024.f;
            f.createOff = Take(s_c.createOffThread);
            f.createTex = Take(s_c.createTex);
            f.createMs = static_cast<float>(Take(s_c.createTicks) * 1000.0 / double(s_freq.QuadPart));
            f.deferred = Take(s_c.deferredDraws);
            f.t = Ms(s_t0, now) / 1000.0;
            if (s_cur)
            {
                if (!(s_cur->issued >> 4 & 1)) s_context->End(s_cur->disjoint); // Present mark missed: still close the query
                s_cur->frame = static_cast<int>(s_frames.size()), s_cur->open = false;
            }
            s_frames.push_back(f);
            s_frameIndex.store(static_cast<uint32_t>(s_frames.size()));
        }
        else
        {
            s_t0 = now;
            // Counters from the partial first frame are dropped.
            Take(s_c.draws), Take(s_c.prims), Take(s_c.vbSets), Take(s_c.cbSets), Take(s_c.maps), Take(s_c.mapBytes), Take(s_c.updates), Take(s_c.updateBytes);
        }
        if (s_frames.size() && s_frames.back().t >= s_duration) { Stop(); return; }
        ReadGpu();
        s_pending = Frame{};
        s_haveFrame = true;
        s_tFrame = now;
        s_tWorld = s_tStage = s_tOverlay = s_tPresent = 0;
        s_drawsAtWorld = s_vbAtWorld = 0;
        // Next query set (skip the frame's GPU timing if it is still in flight).
        s_cur = nullptr;
        if (s_gpuOk)
        {
            QuerySet& q = s_ring[s_ringHead];
            if (q.frame < 0)
            {
                s_ringHead = (s_ringHead + 1) % kRing;
                q.issued = 0;
                q.open = true;
                s_cur = &q;
                s_context->Begin(q.disjoint);
                GpuMark(0);
            }
        }
        if (s_rebuildPending)
        {
            s_rebuildPending = false;
            const uintptr_t lrp = Packs::LevelRendererPlayer();
            if (lrp)
            {
                // LevelRendererPlayer vtable[4] / [5] = app suspend / resume: drop every chunk mesh, reset the grid.
                using Fn = void(__fastcall*)(uintptr_t);
                void** vt = *reinterpret_cast<void***>(lrp);
                reinterpret_cast<Fn>(vt[4])(lrp);
                reinterpret_cast<Fn>(vt[5])(lrp);
                Log("perf: chunk meshes dropped, rebuilding");
            }
            else Log("perf: not in a world, nothing to rebuild");
        }
    }

    void MarkWorldEnd()
    {
        if (!s_recording || !s_haveFrame || GetCurrentThreadId() != s_presentThread) return;
        s_tWorld = Now();
        s_drawsAtWorld = s_c.draws.load(R);
        s_vbAtWorld = s_c.vbSets.load(R);
        GpuMark(1);
    }
    void MarkStageWorkEnd()
    {
        if (!s_recording || !s_haveFrame || GetCurrentThreadId() != s_presentThread) return;
        s_tStage = Now();
        GpuMark(2);
    }
    void MarkOverlayStart()
    {
        if (!s_recording || !s_haveFrame || GetCurrentThreadId() != s_presentThread) return;
        s_tOverlay = Now();
        GpuMark(3);
    }
    void MarkPresent()
    {
        if (!s_recording || !s_haveFrame || GetCurrentThreadId() != s_presentThread) return;
        s_tPresent = Now();
        GpuMark(4);
        if (s_cur) s_context->End(s_cur->disjoint);
    }
}
#endif // CLAWZ_DEV
