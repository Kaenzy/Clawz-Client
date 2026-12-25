// World depth on D3D12. The game copies its main depth buffer (DEPTH_WRITE -> copy source) every frame into a
// second R24G8 texture it samples from (read states -> copy dest -> read states). That texture is found through
// the resource barriers on the game's command lists and wrapped for D3D11, read-only. Also the world pass (below).
#include <d3d11on12.h>
#include "depth12.h"
#include "menu.h"
#include "MinHook.h"
#include <atomic>
#include <string>
#include <mutex>
#include <vector>
#include <algorithm>
#include <cmath>
#include <unordered_map>

namespace
{
    using BarrierFn = void(STDMETHODCALLTYPE*)(ID3D12GraphicsCommandList*, UINT, const D3D12_RESOURCE_BARRIER*);
    BarrierFn oBarrier;

    constexpr D3D12_RESOURCE_STATES kRead = D3D12_RESOURCE_STATE_DEPTH_READ | D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;

    std::atomic<int> s_probe = 0; // frames left to log
    std::mutex s_mutex;
    std::vector<ID3D12Resource*> s_seen; // probe only, never dereferenced after logging
    ID3D12Resource* s_copy = nullptr;    // holds a reference

    ID3D12Resource* s_wrappedFrom = nullptr;
    ID3D11Resource* s_wrapped = nullptr;
    ID3D11ShaderResourceView* s_srv = nullptr;
    bool s_acquired = false;

    void Note(ID3D12Resource* r, D3D12_RESOURCE_STATES before, D3D12_RESOURCE_STATES after)
    {
        std::lock_guard lock(s_mutex);
        for (ID3D12Resource* s : s_seen)
            if (s == r) return;
        s_seen.push_back(r);
        const D3D12_RESOURCE_DESC d = r->GetDesc();
        Log("depth12: resource %p %llux%u format %d samples %u flags %X states %X -> %X", r, d.Width, d.Height, d.Format, d.SampleDesc.Count, d.Flags, before, after);
    }

    // clawz.page uiprobe: the order of render targets and draws, merged per target.
    std::atomic<int> s_ui = 0; // log lines left
    thread_local int t_draws = 0;
    thread_local unsigned long long t_rtv = 0, t_dsv = 0;

    // The swap chain target's depth view: the one bound together with a view of a back buffer. Views are only numbers
    // (slots of 8 bytes in one heap), and a slot is given to another target once its owner is gone: after a resize the old
    // number can belong to a target in the middle of the world. So it is found again for every set of back buffers, through
    // the views the game creates for them. Views made before the client was loaded weren't seen; until the next resize that
    // depth view is told by being bound with as many different targets as there are back buffers.
    std::atomic<unsigned long long> s_uiDsv = 0;
    constexpr int kSeenDsvs = 64, kMaxBacks = 8;
    struct SeenDsv { std::atomic<unsigned long long> dsv = 0, rtv[kMaxBacks] = {}; };
    SeenDsv s_seenDsvs[kSeenDsvs];
    std::mutex s_viewMutex;
    std::unordered_map<unsigned long long, ID3D12Resource*> s_views; // render target view -> its resource (never dereferenced)
    std::atomic<unsigned long long> s_backViews[32];
    std::atomic<int> s_refind = 0; // counts how often the depth view was found or lost: lists recorded before don't count

    void UiFlush()
    {
        if (t_draws && s_ui > 0) s_ui--, Log("uiprobe: thread %lu rtv %llX dsv %llX: %d draws", GetCurrentThreadId(), t_rtv, t_dsv, t_draws);
        t_draws = 0;
    }

    // The world pass: effects on the finished world before the game draws its UI on it. The swap chain target's depth
    // view is only bound for that last part of the frame. Frames are recorded on worker threads, overlapping each
    // other, so recording can't tell which back buffer a list targets or where it ends up in the frame. Submission
    // can: one thread submits the lists in order, right before that frame's Present. Lists drawing with that depth
    // view are counted while recording: the first is usually a single fullscreen draw, the UI follows in the next one. In the
    // real game that next one paints the world once more before the UI, so a pass on the back buffer between the two is
    // lost (logged: 0 of 231 blurred pixels on the screen). So the pass works on the image the world is painted from: a
    // target of the back buffer's size that the game hands over for reading (barrier) before the UI's draws. The submit is
    // split there, before the list with the barrier when that comes ahead of the list's draws, else behind it: a prebuilt
    // list copies the image out, the pass runs on the copy (D3D11On12), a second prebuilt list copies it back. One copy per
    // image and frame in flight. Which target it is, is tried out: the last one handed over first, then the ones before it,
    // then the back buffer; Check tells whether what the pass drew is on the screen. When nothing works, WorldPassFails()
    // and the caller blurs the finished frame.
    struct WorldCopy
    {
        ID3D12Resource* image = nullptr; // a back buffer (the swap chain keeps it alive until ClearBackBuffers) or a target (referenced)
        UINT frame = 0;
        D3D12_RESOURCE_STATES state = D3D12_RESOURCE_STATE_RENDER_TARGET; // where the submit is split
        ID3D12Resource* copy = nullptr; // COPY_DEST between frames
        ID3D12CommandAllocator* allocator[2] = {};
        ID3D12GraphicsCommandList* list[2] = {}; // out, back in: closed, submitted again each frame (the queue runs them in order)
        ID3D11Texture2D* wrapped = nullptr;
    };
    WorldCopy s_worlds[16];
    ID3D12Resource* s_backs[kMaxBacks] = {};
    D3D12_RESOURCE_DESC s_backDesc = {};
    std::atomic<int> s_backCount = 0;
    bool IsBack(const ID3D12Resource* resource)
    {
        for (int i = 0; i < s_backCount; i++)
            if (s_backs[i] == resource) return true;
        return false;
    }
    std::atomic<bool> s_want = false;
    int s_warmup = 0; // frames until every list of a frame has been counted (recording started before s_want)
    ID3D11On12Device* s_on12 = nullptr;
    ID3D11Device* s_device = nullptr;
    ID3D11DeviceContext* s_context = nullptr;
    Depth12::NeededFn s_needed = nullptr;
    Depth12::WorldPassFn s_pass = nullptr;
    int s_tried = -1, s_try = 0, s_misses = 0, s_noPlace = 0; // which image: 0 = the last one handed over, 1 the one before...
    std::atomic<bool> s_fails = false;
    int s_withPass = 0, s_idle = 0, s_noUi = 0, s_skipped = 0, s_unseen = 0;

    struct UiList
    {
        std::atomic<ID3D12GraphicsCommandList*> list = nullptr;
        std::atomic<int> draws = 0;
        std::atomic<bool> presents = false; // it also hands the back buffer over for presenting
    };
    UiList s_uiLists[128];
    std::atomic<int> s_batchLog = 0;

    void TagUiList(ID3D12GraphicsCommandList* list)
    {
        if (!s_want) return;
        for (UiList& slot : s_uiLists)
        {
            ID3D12GraphicsCommandList* none = nullptr;
            if (slot.list == list || slot.list.compare_exchange_strong(none, list))
            {
                slot.draws++;
                return;
            }
        }
    }
    void TagPresent(ID3D12GraphicsCommandList* list, ID3D12Resource* resource)
    {
        if (!IsBack(resource)) return;
        for (UiList& slot : s_uiLists)
            if (slot.list == list) slot.presents = true;
    }
    // Images of the back buffer's size a list hands over: for reading, or a back buffer to be presented.
    // A ring: D3D11On12's lists are noted here as well but never come by in Execute.
    struct Handover
    {
        ID3D12GraphicsCommandList* list = nullptr;
        ID3D12Resource* image = nullptr;
        D3D12_RESOURCE_STATES after = {};
        DXGI_FORMAT format = {};
        bool drawn = false; // the list had drawn something before
        bool afterUi = false; // ... of the UI
        UINT index = 0; // in the submit
    };
    constexpr unsigned kHandovers = 256;
    Handover s_handovers[kHandovers];
    unsigned s_nextHandover = 0;
    std::mutex s_handoverMutex;
    thread_local ID3D12GraphicsCommandList* t_list = nullptr; // the list this thread draws into, since its Reset
    void TagHandover(ID3D12GraphicsCommandList* list, ID3D12Resource* image, D3D12_RESOURCE_STATES after)
    {
        const D3D12_RESOURCE_DESC d = image->GetDesc();
        if (d.Dimension != D3D12_RESOURCE_DIMENSION_TEXTURE2D || d.Width != s_backDesc.Width || d.Height != s_backDesc.Height || d.SampleDesc.Count != 1 || IsBack(image)) return;
        if (d.Format != s_backDesc.Format && d.Format != DXGI_FORMAT_R8G8B8A8_TYPELESS && d.Format != DXGI_FORMAT_R8G8B8A8_UNORM_SRGB && d.Format != DXGI_FORMAT_R11G11B10_FLOAT) return;
        bool afterUi = false;
        for (UiList& slot : s_uiLists)
            if (slot.list == list) afterUi = slot.draws > 0;
        std::lock_guard lock(s_handoverMutex);
        s_handovers[s_nextHandover++ % kHandovers] = {list, image, after, d.Format, t_list == list, afterUi};
    }
    // What a submitted list handed over, in order, added to `out`; forgets the list.
    void TakeHandovers(ID3D12CommandList* list, UINT index, std::vector<Handover>* out)
    {
        std::lock_guard lock(s_handoverMutex);
        for (unsigned i = 0; i < kHandovers; i++)
        {
            Handover& h = s_handovers[(s_nextHandover + i) % kHandovers]; // oldest first
            if (h.list != static_cast<void*>(list)) continue;
            h.index = index;
            if (out) out->push_back(h);
            h = {};
        }
    }
    void ForgetLists()
    {
        for (UiList& slot : s_uiLists) slot.draws = 0, slot.presents = false, slot.list = nullptr;
        std::lock_guard lock(s_handoverMutex);
        for (Handover& h : s_handovers) h = {};
    }

    // Draws with the swap chain's depth view in a submitted list; forgets the list.
    int TakeUiDraws(ID3D12CommandList* list, bool& presents)
    {
        for (UiList& slot : s_uiLists)
            if (slot.list == static_cast<void*>(list))
            {
                const int draws = slot.draws.exchange(0);
                presents = slot.presents.exchange(false);
                slot.list = nullptr;
                return draws;
            }
        return 0;
    }

    void STDMETHODCALLTYPE hkBarrier(ID3D12GraphicsCommandList* list, UINT count, const D3D12_RESOURCE_BARRIER* barriers)
    {
        for (UINT i = 0; i < count; i++)
        {
            if (barriers[i].Type != D3D12_RESOURCE_BARRIER_TYPE_TRANSITION) continue;
            const auto& t = barriers[i].Transition;
            if (!t.pResource) continue;
            if (s_ui > 0 && ((t.StateBefore | t.StateAfter) & (D3D12_RESOURCE_STATE_RENDER_TARGET | D3D12_RESOURCE_STATE_COPY_DEST)) && t.pResource->GetDesc().Dimension == D3D12_RESOURCE_DIMENSION_TEXTURE2D)
            {
                UiFlush();
                const D3D12_RESOURCE_DESC d = t.pResource->GetDesc();
                s_ui--, Log("uiprobe: %p %llux%u format %d: %X -> %X", t.pResource, d.Width, d.Height, d.Format, t.StateBefore, t.StateAfter);
            }
            if (s_probe > 0 && ((t.StateBefore | t.StateAfter) & (D3D12_RESOURCE_STATE_DEPTH_WRITE | D3D12_RESOURCE_STATE_DEPTH_READ)))
                Note(t.pResource, t.StateBefore, t.StateAfter);
            if (s_want && t.StateAfter == D3D12_RESOURCE_STATE_PRESENT && t.StateBefore == D3D12_RESOURCE_STATE_RENDER_TARGET) TagPresent(list, t.pResource);
            if (s_want && t.StateBefore == D3D12_RESOURCE_STATE_RENDER_TARGET && (t.StateAfter & (D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_COPY_SOURCE)))
                TagHandover(list, t.pResource, t.StateAfter);
            if (t.StateBefore == kRead && t.StateAfter == D3D12_RESOURCE_STATE_COPY_DEST && t.pResource != s_copy)
            {
                const D3D12_RESOURCE_DESC d = t.pResource->GetDesc();
                if (d.Format != DXGI_FORMAT_R24G8_TYPELESS || d.SampleDesc.Count != 1) continue;
                std::lock_guard lock(s_mutex);
                t.pResource->AddRef();
                if (s_copy) s_copy->Release();
                s_copy = t.pResource;
            }
        }
        oBarrier(list, count, barriers);
    }

    // clawz.page uiprobe: what the game does between the back buffer becoming a render target and being presented.
    using OmFn = void(STDMETHODCALLTYPE*)(ID3D12GraphicsCommandList*, UINT, const D3D12_CPU_DESCRIPTOR_HANDLE*, BOOL, const D3D12_CPU_DESCRIPTOR_HANDLE*);
    using DrawFn = void(STDMETHODCALLTYPE*)(ID3D12GraphicsCommandList*, UINT, UINT, UINT, INT, UINT);
    using DrawInstFn = void(STDMETHODCALLTYPE*)(ID3D12GraphicsCommandList*, UINT, UINT, UINT, UINT);
    OmFn oOm;
    DrawFn oDrawIndexed;
    DrawInstFn oDraw;
    void FoundUiDsv(unsigned long long dsv, const char* how)
    {
        if (s_uiDsv.exchange(dsv) == dsv) return;
        s_refind++;
        Log("depth12: swap chain depth view %llX (%s)", dsv, how);
    }
    void ForgetUiDsv()
    {
        s_uiDsv = 0, s_refind++;
        for (SeenDsv& s : s_seenDsvs)
        {
            s.dsv = 0;
            for (auto& r : s.rtv) r = 0;
        }
    }
    void NoteTargets(unsigned long long rtv, unsigned long long dsv)
    {
        const int backs = s_backCount;
        if (!backs) return;
        for (auto& v : s_backViews)
            if (v == rtv) return FoundUiDsv(dsv, "by its back buffer");
        if (s_uiDsv) return;
        for (SeenDsv& s : s_seenDsvs)
        {
            unsigned long long none = 0;
            if (s.dsv != dsv && !s.dsv.compare_exchange_strong(none, dsv) && none != dsv) continue;
            for (int i = 0; i < backs; i++)
            {
                unsigned long long empty = 0;
                if (s.rtv[i] != rtv && !s.rtv[i].compare_exchange_strong(empty, rtv) && empty != rtv) continue;
                if (i == backs - 1 && backs > 1) FoundUiDsv(dsv, "by its number of targets");
                return;
            }
            return;
        }
    }
    void AddBackView(unsigned long long view)
    {
        for (auto& v : s_backViews)
        {
            unsigned long long none = 0;
            if (v == view || v.compare_exchange_strong(none, view)) return;
        }
    }
    using CreateRtvFn = void(STDMETHODCALLTYPE*)(ID3D12Device*, ID3D12Resource*, const D3D12_RENDER_TARGET_VIEW_DESC*, D3D12_CPU_DESCRIPTOR_HANDLE);
    CreateRtvFn oCreateRtv;
    void STDMETHODCALLTYPE hkCreateRtv(ID3D12Device* device, ID3D12Resource* resource, const D3D12_RENDER_TARGET_VIEW_DESC* desc, D3D12_CPU_DESCRIPTOR_HANDLE view)
    {
        {
            std::lock_guard lock(s_viewMutex);
            s_views[view.ptr] = resource;
            if (resource && IsBack(resource)) AddBackView(view.ptr);
            else
                for (auto& v : s_backViews)
                    if (v == view.ptr) v = 0;
        }
        oCreateRtv(device, resource, desc, view);
    }
    void STDMETHODCALLTYPE hkOm(ID3D12GraphicsCommandList* list, UINT n, const D3D12_CPU_DESCRIPTOR_HANDLE* rtv, BOOL single, const D3D12_CPU_DESCRIPTOR_HANDLE* dsv)
    {
        {
            const unsigned long long r = n && rtv ? rtv->ptr : 0, z = dsv ? dsv->ptr : 0;
            if (r != t_rtv || z != t_dsv) UiFlush(), t_rtv = r, t_dsv = z;
            if (r && z) NoteTargets(r, z);
        }
        oOm(list, n, rtv, single, dsv);
    }
    using ResetFn = HRESULT(STDMETHODCALLTYPE*)(ID3D12GraphicsCommandList*, ID3D12CommandAllocator*, ID3D12PipelineState*);
    ResetFn oReset;
    HRESULT STDMETHODCALLTYPE hkReset(ID3D12GraphicsCommandList* list, ID3D12CommandAllocator* allocator, ID3D12PipelineState* state)
    {
        if (t_list == list) t_list = nullptr;
        return oReset(list, allocator, state);
    }
    void STDMETHODCALLTYPE hkDrawIndexed(ID3D12GraphicsCommandList* list, UINT a, UINT b, UINT c, INT d, UINT e)
    {
        if (s_ui > 0) t_draws++;
        if (s_uiDsv && t_dsv == s_uiDsv) TagUiList(list);
        oDrawIndexed(list, a, b, c, d, e);
        t_list = list; // after the call: the debug layer's inner list comes by in it
    }
    void STDMETHODCALLTYPE hkDraw(ID3D12GraphicsCommandList* list, UINT a, UINT b, UINT c, UINT d)
    {
        if (s_ui > 0) t_draws++;
        if (s_uiDsv && t_dsv == s_uiDsv) TagUiList(list);
        oDraw(list, a, b, c, d);
        t_list = list; // after the call: the debug layer's inner list comes by in it
    }

    // Whether what the pass drew is what ends up on the screen: a row of pixels in the middle before the pass, after it and in
    // the finished frame. The frame has to look more like the row after it (correlation: the game may still change brightness).
    struct Check
    {
        static constexpr UINT kPixels = 256;
        int step = 0, wait = 0; // 0 waits for a pass, 1 for its frame, 2.. until the GPU is done
        int told = -1;
        ID3D11Texture2D* row[3] = {};
        DXGI_FORMAT format[3] = {};
        void Take(int i, ID3D11Texture2D* from)
        {
            D3D11_TEXTURE2D_DESC d = {};
            from->GetDesc(&d);
            if (d.Width < kPixels) return;
            const D3D11_BOX box = {d.Width / 2 - kPixels / 2, d.Height * 2 / 5, 0, d.Width / 2 + kPixels / 2, d.Height * 2 / 5 + 1, 1};
            d.Width = kPixels, d.Height = 1, d.Usage = D3D11_USAGE_STAGING, d.BindFlags = d.MiscFlags = 0, d.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
            if (row[i] && format[i] != d.Format) row[i]->Release(), row[i] = nullptr;
            format[i] = d.Format;
            if (row[i] || SUCCEEDED(s_device->CreateTexture2D(&d, nullptr, &row[i]))) s_context->CopySubresourceRegion(row[i], 0, 0, 0, 0, from, 0, &box);
        }
        static float Green(uint32_t p, DXGI_FORMAT f)
        {
            if (f != DXGI_FORMAT_R11G11B10_FLOAT) return ((p >> 8) & 255) / 255.f;
            const uint32_t g = (p >> 11) & 2047; // 5 bits exponent, 6 bits mantissa
            const float v = (g >> 6) ? std::ldexp(1.f + (g & 63) / 64.f, static_cast<int>(g >> 6) - 15) : 0.f;
            return std::sqrt(v / (1.f + v)); // roughly as bright as on the screen
        }
        static float Alike(const float* a, const float* b)
        {
            float ma = 0.f, mb = 0.f, ab = 0.f, aa = 1e-6f, bb = 1e-6f;
            for (UINT i = 0; i < kPixels; i++) ma += a[i] / kPixels, mb += b[i] / kPixels;
            for (UINT i = 0; i < kPixels; i++) ab += (a[i] - ma) * (b[i] - mb), aa += (a[i] - ma) * (a[i] - ma), bb += (b[i] - mb) * (b[i] - mb);
            return ab / std::sqrt(aa * bb);
        }
        // 1 = visible, 0 = not, -1 = nothing to say yet
        int Frame(ID3D11Texture2D* frame)
        {
            if (step < 1) return -1;
            if (step == 1) Take(2, frame);
            if (++step < 8) return -1;
            step = wait = 0;
            float rows[3][kPixels];
            for (int i = 0; i < 3; i++)
            {
                D3D11_MAPPED_SUBRESOURCE m = {};
                if (!row[i] || FAILED(s_context->Map(row[i], 0, D3D11_MAP_READ, 0, &m))) return -1;
                for (UINT p = 0; p < kPixels; p++) rows[i][p] = Green(static_cast<const uint32_t*>(m.pData)[p], format[i]);
                s_context->Unmap(row[i], 0);
            }
            const float changed = Alike(rows[0], rows[1]), before = Alike(rows[2], rows[0]), after = Alike(rows[2], rows[1]);
            if (changed > 0.97f || std::max(before, after) < 0.8f || std::fabs(after - before) < 0.02f) return -1; // nothing much to see in this frame, or something in front
            if (const int now = after > before; now != told) told = now, Log("depth12: the screen is %.3f like the image after the pass, %.3f like the one before: %s", after, before, after > before ? "visible" : "NOT visible");
            return after > before;
        }
        void Release()
        {
            for (auto& r : row)
                if (r) r->Release(), r = nullptr;
            step = wait = 0, told = -1;
        }
    };
    Check s_check;

    void DropWrapped()
    {
        if (s_srv) s_srv->Release(), s_srv = nullptr;
        if (s_wrapped) s_wrapped->Release(), s_wrapped = nullptr;
        if (s_wrappedFrom) s_wrappedFrom->Release(), s_wrappedFrom = nullptr;
    }
}

namespace Depth12
{
    void Install(ID3D12Device* device)
    {
        ID3D12CommandAllocator* allocator = nullptr;
        ID3D12GraphicsCommandList* list = nullptr;
        if (SUCCEEDED(device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&allocator))) &&
            SUCCEEDED(device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, allocator, nullptr, IID_PPV_ARGS(&list))))
        {
            void** vt = *reinterpret_cast<void***>(list);
            MH_CreateHook(vt[26], &hkBarrier, reinterpret_cast<void**>(&oBarrier));
            MH_CreateHook(vt[10], &hkReset, reinterpret_cast<void**>(&oReset));
            MH_CreateHook(vt[46], &hkOm, reinterpret_cast<void**>(&oOm));
            MH_CreateHook(vt[13], &hkDrawIndexed, reinterpret_cast<void**>(&oDrawIndexed));
            MH_CreateHook(vt[12], &hkDraw, reinterpret_cast<void**>(&oDraw));
        }
        if (list) list->Release();
        if (allocator) allocator->Release();
        MH_CreateHook((*reinterpret_cast<void***>(device))[20], &hkCreateRtv, reinterpret_cast<void**>(&oCreateRtv));
    }

    void Probe(int frames) { s_probe = frames; }
    void UiProbe(int frames) { s_ui = frames; }

    ID3D11ShaderResourceView* Acquire(ID3D11On12Device* on12, ID3D11Device* device, UINT width, UINT height)
    {
        if (s_probe > 0) --s_probe;
        ID3D12Resource* copy = nullptr;
        {
            std::lock_guard lock(s_mutex);
            if (s_copy) s_copy->AddRef(), copy = s_copy;
        }
        if (!copy) return nullptr;
        const D3D12_RESOURCE_DESC d = copy->GetDesc();
        if (d.Width != width || d.Height != height)
        {
            copy->Release();
            return nullptr;
        }
        if (copy != s_wrappedFrom)
        {
            DropWrapped();
            D3D11_RESOURCE_FLAGS flags = {D3D11_BIND_SHADER_RESOURCE};
            HRESULT hr = on12->CreateWrappedResource(copy, &flags, kRead, kRead, IID_PPV_ARGS(&s_wrapped));
            if (SUCCEEDED(hr))
            {
                D3D11_SHADER_RESOURCE_VIEW_DESC sd = {};
                sd.Format = DXGI_FORMAT_R24_UNORM_X8_TYPELESS;
                sd.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
                sd.Texture2D.MipLevels = 1;
                hr = device->CreateShaderResourceView(s_wrapped, &sd, &s_srv);
            }
            Log("depth12: wrapped %p (%08lX)", copy, hr);
            if (FAILED(hr))
            {
                DropWrapped();
                copy->Release();
                return nullptr;
            }
            s_wrappedFrom = copy;
            copy->AddRef();
        }
        copy->Release();
        on12->AcquireWrappedResources(&s_wrapped, 1);
        s_acquired = true;
        return s_srv;
    }

    void ReleaseFrame(ID3D11On12Device* on12)
    {
        if (!s_acquired) return;
        s_acquired = false;
        on12->ReleaseWrappedResources(&s_wrapped, 1);
    }

    void AddBackBuffer(ID3D12Resource* back)
    {
        const int index = s_backCount;
        if (index >= kMaxBacks) return;
        std::lock_guard lock(s_viewMutex);
        s_backs[index] = back, s_backDesc = back->GetDesc();
        for (const auto& [view, resource] : s_views)
            if (resource == back) AddBackView(view);
        s_backCount = index + 1;
    }
    void ClearBackBuffers()
    {
        for (WorldCopy& w : s_worlds)
        {
            if (w.wrapped) w.wrapped->Release();
            for (int k = 0; k < 2; k++)
            {
                if (w.list[k]) w.list[k]->Release();
                if (w.allocator[k]) w.allocator[k]->Release();
            }
            if (w.copy) w.copy->Release();
            if (w.image && !IsBack(w.image)) w.image->Release();
            w = {};
        }
        {
            std::lock_guard lock(s_viewMutex);
            s_backCount = 0;
            for (auto& v : s_backViews) v = 0;
        }
        ForgetUiDsv();
        ForgetLists();
        s_check.Release();
        s_try = s_misses = s_noPlace = 0, s_tried = -1, s_fails = false;
    }
    void SetWorldPass(ID3D11On12Device* on12, ID3D11Device* device, ID3D11DeviceContext* context, NeededFn needed, WorldPassFn pass)
    {
        s_on12 = on12, s_device = device, s_context = context, s_needed = needed, s_pass = pass;
    }
    void WantWorld(bool want)
    {
        if (want && !s_want) s_warmup = 5;
        else if (s_warmup > 0) s_warmup--;
        static int found = 0;
        if (const int now = s_refind; now != found) found = now, s_warmup = 5, s_unseen = 0;
        // The swap chain's depth view isn't drawn with any more (window resized, renderer restarted): find it again.
        if (want && s_uiDsv && ++s_unseen > 240)
        {
            Log("depth12: no draws with the swap chain depth view, looking for it again");
            s_unseen = 0;
            ForgetUiDsv();
        }
        const bool off = !want && s_want;
        s_want = want;
        if (off) ForgetLists();
    }

    void BatchLog(int lines) { s_batchLog = lines; }
    void WorldStats()
    {
        Log("blurstats: %d frames with the pass before the UI, %d without a UI, %d camera still, %d skipped", s_withPass, s_noUi, s_idle, s_skipped);
        s_withPass = s_idle = s_noUi = s_skipped = 0;
    }

    // The copy for an image and frame in flight, made when first needed. Null = none (failed, or too many images).
    static WorldCopy* CopyOf(ID3D12Resource* image, UINT frame, D3D12_RESOURCE_STATES state)
    {
        WorldCopy* found = nullptr;
        for (WorldCopy& w : s_worlds)
        {
            if (w.image == image && w.frame == frame && w.state == state) return w.list[1] ? &w : nullptr;
            if (!w.image && !found) found = &w;
        }
        ID3D12Device* device = nullptr;
        if (!found || FAILED(image->GetDevice(IID_PPV_ARGS(&device)))) return nullptr;
        WorldCopy& w = *found;
        w.image = image, w.frame = frame, w.state = state;
        const bool back = IsBack(image);
        if (!back) image->AddRef();
        const D3D12_RESOURCE_DESC d = image->GetDesc();
        D3D12_HEAP_PROPERTIES heap = {D3D12_HEAP_TYPE_DEFAULT};
        D3D12_RESOURCE_DESC desc = d;
        desc.Flags = D3D12_RESOURCE_FLAG_NONE;
        HRESULT hr = device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc, D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&w.copy));
        for (int k = 0; k < 2 && SUCCEEDED(hr); k++)
        {
            hr = device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&w.allocator[k]));
            if (SUCCEEDED(hr)) hr = device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, w.allocator[k], nullptr, IID_PPV_ARGS(&w.list[k]));
            if (FAILED(hr)) break;
            auto to = [&](ID3D12Resource* r, D3D12_RESOURCE_STATES before, D3D12_RESOURCE_STATES after) {
                D3D12_RESOURCE_BARRIER b = {};
                b.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
                b.Transition = {r, D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES, before, after};
                oBarrier(w.list[k], 1, &b);
            };
            const D3D12_RESOURCE_STATES used = k ? D3D12_RESOURCE_STATE_COPY_DEST : D3D12_RESOURCE_STATE_COPY_SOURCE;
            to(image, state, used);
            w.list[k]->CopyResource(k ? image : w.copy, k ? w.copy : image);
            to(image, used, state);
            if (k) to(w.copy, D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_COPY_DEST); // the pass leaves it as a copy source
            hr = w.list[k]->Close();
        }
        if (SUCCEEDED(hr))
        {
            D3D11_RESOURCE_FLAGS flags = {D3D11_BIND_SHADER_RESOURCE};
            hr = s_on12->CreateWrappedResource(w.copy, &flags, D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_COPY_SOURCE, IID_PPV_ARGS(&w.wrapped));
        }
        if (FAILED(hr) && w.list[1]) w.list[1]->Release(), w.list[1] = nullptr; // no pass for this image
        Log("depth12: world copy %u of %s %p, %llux%u format %d (%08lX)", frame, back ? "back buffer" : "the game's target", image, d.Width, d.Height, d.Format, hr);
        device->Release();
        return SUCCEEDED(hr) ? &w : nullptr;
    }

    static void RunPass(WorldCopy& w)
    {
        ID3D11Resource* resource = w.wrapped;
        s_on12->AcquireWrappedResources(&resource, 1);
        const bool check = s_check.step == 0 && ++s_check.wait > 20;
        if (check) s_check.Take(0, w.wrapped);
        s_pass(w.wrapped);
        if (check) s_check.Take(1, w.wrapped), s_check.step = 1;
        ReleaseFrame(s_on12); // the depth, if the pass took it
        s_on12->ReleaseWrappedResources(&resource, 1);
        s_context->Flush(); // submits now: behind the lists before the split, ahead of the UI's
    }

    void Execute(ID3D12CommandQueue* queue, UINT count, ID3D12CommandList* const* lists, UINT backIndex, ExecuteFn execute)
    {
        if (!s_want || !s_pass || backIndex >= static_cast<UINT>(s_backCount)) return Forget(count, lists), execute(queue, count, lists);
        // Lists with that depth view: the UI starts at the second. No second one = no UI this frame, or all in one list.
        UINT second = count, first = count, seen = 0;
        int firstDraws = 0;
        bool firstPresents = false;
        static std::vector<Handover> handed; // Present thread only
        handed.clear();
        std::string uiLists;
        for (UINT i = 0; i < count; i++)
        {
            bool presents = false;
            const int draws = TakeUiDraws(lists[i], presents);
            TakeHandovers(lists[i], i, &handed);
            if (!draws) continue;
            if (s_batchLog > 0 || s_tried != s_try) { char t[32]; snprintf(t, sizeof t, " %u:%d%s", i, draws, presents ? "p" : ""); uiLists += t; }
            if (!seen++) first = i, firstDraws = draws, firstPresents = presents;
            else if (second == count) second = i;
        }
        if (!seen) return execute(queue, count, lists); // not the frame's own submit
        s_unseen = 0;
        if (s_batchLog > 0) s_batchLog--, Log("batch: back %u, %u lists, ui lists%s", backIndex, count, uiLists.c_str());
        if (s_warmup > 0) return execute(queue, count, lists);
        if (s_needed && !s_needed()) { s_idle++; return execute(queue, count, lists); }

        // Where to split, and on which image: the s_try-th from the end of those handed over before the UI's draws.
        const bool noUi = second == count && firstDraws == 1 && !firstPresents;
        const UINT last = second < count ? second : first;
        ID3D12Resource* image = nullptr;
        UINT split = count;
        D3D12_RESOURCE_STATES state = D3D12_RESOURCE_STATE_RENDER_TARGET;
        int nth = 0;
        for (size_t k = handed.size(); k-- > 0 && !image;)
        {
            const Handover& h = handed[k];
            if (h.afterUi || h.index > last || (h.drawn && h.index == last && !noUi)) continue;
            if (nth++ != s_try) continue;
            image = h.image, split = h.drawn ? h.index + 1 : h.index, state = h.drawn ? h.after : D3D12_RESOURCE_STATE_RENDER_TARGET;
        }
        if (!image && nth == s_try && firstDraws == 1 && (second < count || noUi)) image = s_backs[backIndex], split = noUi ? first + 1 : second;
        if (s_tried != s_try)
        {
            s_tried = s_try;
            std::string all;
            for (const Handover& h : handed)
            {
                char t[64];
                snprintf(t, sizeof t, " %u:%p/%d/%X%s%s", h.index, h.image, h.format, h.after, h.drawn ? "d" : "", h.afterUi ? "u" : "");
                all += t;
            }
            Log("depth12: %u lists, ui%s; handed over%s", count, uiLists.c_str(), all.c_str());
            Log("depth12: world pass before list %u on %p (%s, try %d)", split, image, !image ? "none left" : IsBack(image) ? "the back buffer" : "a target of the game", s_try);
        }
        WorldCopy* copy = image ? CopyOf(image, backIndex, state) : nullptr;
        if (!copy)
        {
            s_skipped++;
            if (++s_noPlace == 60) s_fails = true, Log("depth12: no place for the world pass, the finished frame is blurred instead");
            return execute(queue, count, lists);
        }
        s_noPlace = 0;
        ID3D12CommandList* out = copy->list[0];
        ID3D12CommandList* in = copy->list[1];
        if (split) execute(queue, split, lists);
        execute(queue, 1, &out);
        RunPass(*copy);
        execute(queue, 1, &in);
        if (split < count) execute(queue, count - split, lists + split);
        (noUi ? s_noUi : s_withPass)++;
    }

    void Forget(UINT count, ID3D12CommandList* const* lists)
    {
        if (!s_want) return;
        for (UINT i = 0; i < count; i++) TakeHandovers(lists[i], i, nullptr);
    }
    void CheckFrame(ID3D11Texture2D* frame)
    {
        const int visible = s_check.Frame(frame);
        if (visible < 0) return;
        if (visible) { s_misses = 0, s_check.wait = -100; return; } // again later: the frame can change
        if (++s_misses < 2) return;
        s_misses = 0, s_try++, s_check.told = -1;
    }
    bool WorldPassFails() { return s_fails; }
    void RetryWorldPass()
    {
        if (s_fails.exchange(false)) s_try = s_misses = s_noPlace = 0, s_tried = s_check.told = -1;
    }

    void Shutdown()
    {
        s_want = false, s_pass = nullptr;
        ClearBackBuffers();
        DropWrapped();
        std::lock_guard lock(s_mutex);
        if (s_copy) s_copy->Release(), s_copy = nullptr;
    }
}
