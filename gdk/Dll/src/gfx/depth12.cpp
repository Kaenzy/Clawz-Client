// World depth on D3D12. The game copies its main depth buffer (DEPTH_WRITE -> copy source) every frame into a
// second R24G8 texture it samples from (read states -> copy dest -> read states). That texture is found through
// the resource barriers on the game's command lists and wrapped for D3D11, read-only. With anti-aliasing it makes no
// such copy: then the depth is copied by us (DepthSlot, below). Also the world pass (below).
#include <d3d11on12.h>
#include "depth12.h"
#include "blur.h"
#include "menu.h"
#include "state.h"
#include "game.h"
#include "offsets.h"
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
    std::atomic<unsigned> s_presents = 100, s_copySeen = 0; // the frame the game last wrote that copy in

    ID3D12Resource* s_wrappedFrom = nullptr;
    ID3D11Resource* s_wrapped = nullptr;
    ID3D11ShaderResourceView* s_srv = nullptr;
    ID3D11Resource* s_acquired[2] = {}; // s_wrapped or DepthSlots'
    int s_acquiredCount = 0;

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
    // image and frame in flight. The game can also draw world and UI on one image, in several lists (logged on 1.26.51: 24
    // lists, about 1000 draws in lists 6 to 18, the image handed over in list 20, the back buffer drawn by list 21). Then the
    // split is between those lists: at the last one that starts by clearing the depth, else each one in turn; and only while
    // the image is being drawn to. Which image and place it is, is looked up without changing anything on the screen (Search).
    // With anti-aliasing (1.26.51, user's log) world and HUD go into a multisampled image that is resolved at the end, and the
    // HUD's own layer is put on it shortly before: that image is wrapped itself, resolved, blurred and drawn back.
    // The image at each place is compared with the finished frame, once in the middle (is it the world?) and once at the
    // hotbar (is the HUD in it already?). Check then watches that the blur stays on the screen. When there is no such place,
    // WorldPassFails() and the caller blurs the finished frame.
    struct WorldCopy
    {
        ID3D12Resource* image = nullptr; // a back buffer (the swap chain keeps it alive until ClearBackBuffers) or a target (referenced)
        UINT frame = 0;
        D3D12_RESOURCE_STATES state = D3D12_RESOURCE_STATE_RENDER_TARGET; // where the submit is split
        ID3D12Resource* copy = nullptr; // COPY_DEST between frames
        ID3D12CommandAllocator* allocator[2] = {};
        ID3D12GraphicsCommandList* list[2] = {}; // out, back in: closed, submitted again each frame (the queue runs them in order)
        ID3D11Texture2D* wrapped = nullptr; // of the copy; multisampled: of the image itself, without copy and lists
        ID3D11RenderTargetView* rtv = nullptr; // multisampled
        unsigned used = 0; // s_passes when it was used last
    };
    WorldCopy s_worlds[32];
    unsigned s_passes = 0;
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
    int s_misses = 0, s_noPlace = 0;
    std::atomic<bool> s_fails = false;
    // No place found: a menu fading out or a loading screen looks like that too. So the search goes on for a while before the finished
    // frame is blurred (HUD included), and starts again by itself later, each time after a longer pause.
    constexpr ULONGLONG kGiveUpAfter = 2000; // ms
    ULONGLONG s_failingSince = 0, s_retryAt = 0;
    int s_retries = 0;
    int s_withPass = 0, s_idle = 0, s_noUi = 0, s_skipped = 0, s_unseen = 0, s_lost = 0;

    struct UiList
    {
        std::atomic<ID3D12GraphicsCommandList*> list = nullptr;
        std::atomic<int> draws = 0;
        std::atomic<bool> clears = false; // it clears that depth view before its first draw
        std::atomic<bool> presents = false; // it also hands the back buffer over for presenting
    };
    UiList s_uiLists[128];
    std::atomic<int> s_batchLog = 0;

    void TagUiList(ID3D12GraphicsCommandList* list, bool clear = false)
    {
        if (!s_want) return;
        for (UiList& slot : s_uiLists)
        {
            ID3D12GraphicsCommandList* none = nullptr;
            if (slot.list == list || slot.list.compare_exchange_strong(none, list))
            {
                if (!clear) slot.draws++;
                else if (!slot.draws) slot.clears = true;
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
    // Images of the back buffer's size a list hands over for reading, or takes as a render target (back buffers too).
    // A ring: D3D11On12's lists are noted here as well but never come by in Execute.
    struct Handover
    {
        ID3D12GraphicsCommandList* list = nullptr;
        ID3D12Resource* image = nullptr;
        D3D12_RESOURCE_STATES after = {};
        DXGI_FORMAT format = {};
        bool drawn = false; // the list had drawn something before
        bool afterUi = false; // ... of the UI
        bool begins = false; // becomes a render target
        UINT index = 0; // in the submit
    };
    constexpr unsigned kHandovers = 256;
    Handover s_handovers[kHandovers];
    unsigned s_nextHandover = 0;
    std::mutex s_handoverMutex;
    thread_local ID3D12GraphicsCommandList* t_list = nullptr; // the list this thread draws into, since its Reset
    void TagHandover(ID3D12GraphicsCommandList* list, ID3D12Resource* image, D3D12_RESOURCE_STATES after, bool begins)
    {
        const D3D12_RESOURCE_DESC d = image->GetDesc();
        if (d.Dimension != D3D12_RESOURCE_DIMENSION_TEXTURE2D || d.Width != s_backDesc.Width || d.Height != s_backDesc.Height || (!begins && IsBack(image))) return;
        if (d.Format != s_backDesc.Format && d.Format != DXGI_FORMAT_R8G8B8A8_TYPELESS && d.Format != DXGI_FORMAT_R8G8B8A8_UNORM_SRGB && d.Format != DXGI_FORMAT_R11G11B10_FLOAT && d.Format != DXGI_FORMAT_R16G16B16A16_FLOAT && d.Format != DXGI_FORMAT_R10G10B10A2_UNORM) return;
        bool afterUi = false;
        for (UiList& slot : s_uiLists)
            if (slot.list == list) afterUi = slot.draws > 0;
        std::lock_guard lock(s_handoverMutex);
        s_handovers[s_nextHandover++ % kHandovers] = {list, image, after, d.Format, t_list == list, afterUi, begins};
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
        for (UiList& slot : s_uiLists) slot.draws = 0, slot.presents = slot.clears = false, slot.list = nullptr;
        std::lock_guard lock(s_handoverMutex);
        for (Handover& h : s_handovers) h = {};
    }

    // Draws with the swap chain's depth view in a submitted list; forgets the list.
    int TakeUiDraws(ID3D12CommandList* list, bool& presents, bool& clears)
    {
        for (UiList& slot : s_uiLists)
            if (slot.list == static_cast<void*>(list))
            {
                const int draws = slot.draws.exchange(0);
                presents = slot.presents.exchange(false), clears = slot.clears.exchange(false);
                slot.list = nullptr;
                return draws;
            }
        return 0;
    }

    // The world's own depth image (DepthUse, below).
    std::atomic<ID3D12Resource*> s_worldDepth = nullptr; // compared only
    std::atomic<unsigned> s_worldMoved = 0;              // when the game last took it out of DEPTH_WRITE
    thread_local bool t_copying = false; // RecordCopy: with the debug layer our own barriers come by hkBarrier again, under s_slotMutex
    bool Tracking();
    void Use(ID3D12GraphicsCommandList* list, unsigned long long dsv);
    void CountUse(ID3D12GraphicsCommandList* list);
    void SaveDepth(ID3D12GraphicsCommandList* list, ID3D12Resource* depth, const D3D12_RESOURCE_DESC& d, bool clears);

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
            if (t.StateBefore == D3D12_RESOURCE_STATE_DEPTH_WRITE && s_worldDepth && t.pResource == s_worldDepth && !t_copying && Tracking())
                s_worldMoved = s_presents.load(), SaveDepth(list, t.pResource, t.pResource->GetDesc(), false);
            if (s_want && t.StateAfter == D3D12_RESOURCE_STATE_PRESENT && t.StateBefore == D3D12_RESOURCE_STATE_RENDER_TARGET) TagPresent(list, t.pResource);
            if (s_want && t.StateBefore == D3D12_RESOURCE_STATE_RENDER_TARGET && (t.StateAfter & (D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_COPY_SOURCE | D3D12_RESOURCE_STATE_RESOLVE_SOURCE)))
                TagHandover(list, t.pResource, t.StateAfter, false);
            if (s_want && t.StateAfter == D3D12_RESOURCE_STATE_RENDER_TARGET) TagHandover(list, t.pResource, t.StateAfter, true);
            if (t.StateBefore == kRead && t.StateAfter == D3D12_RESOURCE_STATE_COPY_DEST && t.pResource == s_copy) s_copySeen = s_presents.load();
            else if (t.StateBefore == kRead && t.StateAfter == D3D12_RESOURCE_STATE_COPY_DEST)
            {
                const D3D12_RESOURCE_DESC d = t.pResource->GetDesc();
                if (d.Format != DXGI_FORMAT_R24G8_TYPELESS || d.SampleDesc.Count != 1) continue;
                std::lock_guard lock(s_mutex);
                t.pResource->AddRef();
                if (s_copy) s_copy->Release();
                s_copy = t.pResource, s_copySeen = s_presents.load();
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
            static thread_local bool inside = false; // like in hkClearDsv
            if (inside) return oOm(list, n, rtv, single, dsv);
            Use(list, z);
            inside = true;
            oOm(list, n, rtv, single, dsv);
            inside = false;
        }
    }
    // The world's depth from the image it is drawn with. Which one that is depends on the graphics settings: the swap chain's
    // (multisampled) one, or that of a target of its own which is painted on the swap chain's later. So the draws are counted
    // per depth image, and the one with by far the most before the world pass is the world's (WorldDepth). The game clears it several times a frame
    // (before the world, before the hand, before the UI), so what is in it is copied before every clear, in the game's own list:
    // there it is in DEPTH_WRITE for sure. At the world pass the copy with the most draws in it is the world's; or nothing was cleared
    // since, then the image itself is copied between the lists.
    // Only while the game makes no copy of its own: with one, the world has a depth image of its own.
    bool GameCopies() { return s_presents - s_copySeen <= 5; }
    struct DepthSlot
    {
        ID3D12Resource* tex = nullptr; // COPY_DEST, the wrapped one takes it and gives it back like that
        ID3D11Resource* wrapped = nullptr;
        ID3D11ShaderResourceView* srv = nullptr;
        D3D12_RESOURCE_DESC desc = {};
        ID3D12GraphicsCommandList* list = nullptr; // recorded, not submitted yet
        ID3D12Resource* depth = nullptr;           // the image it was taken from (compared only)
        int before = 0;                            // draws into it in the list before the copy
        bool clears = false;                       // the image is cleared right after
        unsigned order = 0;
    };
    constexpr int kDepthSlots = 8;
    DepthSlot s_slots[kDepthSlots], s_live;
    struct LiveList { ID3D12Resource *from = nullptr, *to = nullptr; ID3D12CommandAllocator* allocator = nullptr; ID3D12GraphicsCommandList* list = nullptr; };
    LiveList s_liveLists[kMaxBacks];
    unsigned s_slotOrder = 0;
    std::mutex s_slotMutex;
    DepthSlot *s_passDepth = nullptr, *s_passHand = nullptr; // for the running world pass; the hand is drawn after a clear of its own
    std::vector<std::pair<IUnknown*, unsigned>> s_later; // released once the GPU is done with them (s_slotMutex)
    void Later(IUnknown* p) { if (p) s_later.push_back({p, s_presents}); }
    void DropSlot(DepthSlot& s) { Later(s.srv), Later(s.wrapped), Later(s.tex), s = {}; }
    void DropLive(LiveList& l) { Later(l.list), Later(l.allocator), Later(l.to), Later(l.from), l = {}; }

    // The depth image behind a depth view, if it has the picture's shape. bgfx: slot 0 of the renderer's view heap is the swap
    // chain's, slot 1 + n frame buffer n's, whose textures are in the renderer's tables.
    ID3D12Resource* DepthOf(unsigned long long dsv, D3D12_RESOURCE_DESC& d)
    {
        ID3D12Resource* r = nullptr;
#ifdef CLAWZ_HOST
        static const auto host = reinterpret_cast<ID3D12Resource* (*)(unsigned long long)>(GetProcAddress(GetModuleHandleW(nullptr), "HostDepth"));
        r = host(dsv);
#else
        uintptr_t renderer = 0;
        ID3D12DescriptorHeap* heap = nullptr;
        if (!Game::Read(Game::Base() + Off::kRenderer, renderer) || !renderer || !Game::Read(renderer + Off::kRendererDsvHeap, heap) || !heap) return nullptr;
        static std::atomic<UINT> s_step = 0;
        if (!s_step)
        {
            ID3D12Device* device = nullptr;
            if (FAILED(heap->GetDevice(IID_PPV_ARGS(&device)))) return nullptr;
            s_step = device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_DSV);
            device->Release();
        }
        const unsigned long long start = heap->GetCPUDescriptorHandleForHeapStart().ptr, slot = (dsv - start) / s_step;
        if (dsv < start || slot > 128) return nullptr;
        if (!slot) Game::Read(renderer + Off::kRendererDepth, r);
        else
        {
            const uintptr_t frame = renderer + Off::kRendererFrames + (slot - 1) * 0x68;
            uint8_t count = 0;
            if (!Game::Read(frame + 0x33, count)) return nullptr;
            for (int i = 0; i < std::min<int>(count, 8) && !r; ++i)
            {
                uint16_t handle = 0xFFFF;
                if (!Game::Read(frame + 0x34 + i * 6, handle) || handle >= 0x1000) continue;
                struct { ID3D12Resource* image; uint64_t state; D3D12_RESOURCE_DESC desc; } texture;
                if (Game::Read(renderer + Off::kRendererTextures + handle * 0xB8, texture) && (texture.desc.Flags & D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL)) r = texture.image;
            }
        }
#endif
        if (!r) return nullptr;
        d = r->GetDesc();
        const float shape = static_cast<float>(d.Width) * s_backDesc.Height / (std::max<float>(static_cast<float>(d.Height) * s_backDesc.Width, 1.f));
        const bool ok = d.Dimension == D3D12_RESOURCE_DIMENSION_TEXTURE2D && d.DepthOrArraySize == 1 && d.MipLevels == 1 && std::fabs(shape - 1.f) < 0.02f && d.Width * 3 >= s_backDesc.Width &&
                        (d.Format == DXGI_FORMAT_R24G8_TYPELESS || d.Format == DXGI_FORMAT_D24_UNORM_S8_UINT);
        return ok ? r : nullptr;
    }
    // Draws into a depth image in a list that is being recorded or waits to be submitted.
    struct DepthUse
    {
        std::atomic<ID3D12GraphicsCommandList*> list = nullptr;
        unsigned long long dsv = 0;
        ID3D12Resource* depth = nullptr;
        std::atomic<int> draws = 0;
        unsigned born = 0, order = 0; // order: when it was last set as the target
        int cleared = -1;             // draws in it at its last clear in this list
    };
    unsigned s_useOrder = 0;
    DepthUse s_uses[256];
    std::mutex s_useMutex;
    thread_local DepthUse* t_use = nullptr;
    thread_local ID3D12GraphicsCommandList* t_useList = nullptr;
    bool Tracking() { return s_want && State::blurNeedsDepth && !GameCopies(); }
    DepthUse* FindUse(ID3D12GraphicsCommandList* list, unsigned long long dsv) // s_useMutex; made when there is none
    {
        DepthUse* open = nullptr;
        for (DepthUse& u : s_uses)
        {
            if (u.list == list && u.dsv == dsv) return &u;
            if (!open && (!u.list || s_presents - u.born > 30)) open = &u; // lists that were never submitted
        }
        D3D12_RESOURCE_DESC d;
        ID3D12Resource* depth = open ? DepthOf(dsv, d) : nullptr;
        if (!depth) return nullptr;
        open->dsv = dsv, open->depth = depth, open->draws = 0, open->cleared = -1, open->born = s_presents, open->order = 0, open->list = list;
        return open;
    }
    void Use(ID3D12GraphicsCommandList* list, unsigned long long dsv)
    {
        t_use = nullptr, t_useList = list;
        if (!dsv || !Tracking()) return;
        std::lock_guard lock(s_useMutex);
        if (DepthUse* u = FindUse(list, dsv)) u->order = ++s_useOrder, t_use = u;
    }
    void NoteClear(ID3D12GraphicsCommandList* list, unsigned long long dsv)
    {
        if (!Tracking()) return;
        std::lock_guard lock(s_useMutex);
        if (DepthUse* u = FindUse(list, dsv)) u->cleared = u->draws;
    }
    void CountUse(ID3D12GraphicsCommandList* list)
    {
        if (t_useList != list && Tracking()) // several lists recorded in turns: the one it had set last
        {
            std::lock_guard lock(s_useMutex);
            t_use = nullptr, t_useList = list;
            for (DepthUse& u : s_uses)
                if (u.list == list && (!t_use || u.order > t_use->order)) t_use = &u;
        }
        if (t_use && t_useList == list && t_use->list == list) t_use->draws++;
    }
    bool s_worldSure = false; // the known one (s_worldDepth) once had by far the most draws
    void ForgetUses()
    {
        std::lock_guard lock(s_useMutex);
        for (DepthUse& u : s_uses) u.list = nullptr;
        s_worldDepth = nullptr, s_worldSure = false;
    }
    struct Drawn { ID3D12Resource* depth; UINT index; int draws, cleared; };
    // Which depth image is the world's, from the draws before the pass. Thousands of draws leave no doubt. Looking straight down
    // or up few chunks are drawn, about as many as into the other image (seen: 96 and 95): then the one known before stays,
    // and when none was ever sure, it is the one that is cleared again with something in it (before the hand).
    ID3D12Resource* WorldDepth(const std::vector<Drawn>& drawn, UINT split, int& draws)
    {
        struct Image { ID3D12Resource* depth; int draws; bool again; };
        std::vector<Image> images;
        for (const Drawn& a : drawn) // in the order of the lists
        {
            if (a.index >= split) continue;
            auto i = std::find_if(images.begin(), images.end(), [&](const Image& x) { return x.depth == a.depth; });
            if (i == images.end()) i = images.insert(i, {a.depth, 0, false});
            i->again |= a.cleared >= 0 && i->draws + a.cleared > 0;
            i->draws += a.draws;
        }
        const Image *most = nullptr, *second = nullptr, *known = nullptr;
        for (const Image& i : images)
        {
            if (!i.draws) continue;
            if (i.depth == s_worldDepth) known = &i;
            if (!most || i.draws > most->draws) second = most, most = &i;
            else if (!second || i.draws > second->draws) second = &i;
        }
        const Image* world = most;
        if (!known) s_worldSure = false;
        if (most && most->draws >= 300 && (!second || most->draws >= 4 * second->draws)) s_worldSure = true;
        else if (s_worldSure) world = known;
        else
        {
            if (known) world = known;
            if (world && !world->again)
                for (const Image& i : images)
                    if (i.draws && i.again && (!world->again || i.draws > world->draws)) world = &i;
        }
        draws = world ? world->draws : 0;
        return world ? world->depth : nullptr;
    }
    void TakeUses(ID3D12CommandList* list, UINT index, std::vector<Drawn>* out)
    {
        std::lock_guard lock(s_useMutex);
        for (DepthUse& u : s_uses)
            if (u.list && u.list == static_cast<void*>(list))
            {
                if (out) out->push_back({u.depth, index, u.draws, u.cleared});
                u.list = nullptr;
            }
    }
    bool SameDepth(const D3D12_RESOURCE_DESC& a, const D3D12_RESOURCE_DESC& b) { return a.Width == b.Width && a.Height == b.Height && a.Format == b.Format && a.SampleDesc.Count == b.SampleDesc.Count; }
    // A texture like the depth image. The D3D11 side is made when it is read (Present thread).
    bool Fit(DepthSlot& s, ID3D12Resource* depth, const D3D12_RESOURCE_DESC& d)
    {
        if (s.tex && SameDepth(s.desc, d)) return true;
        DropSlot(s);
        ID3D12Device* device = nullptr;
        if (FAILED(depth->GetDevice(IID_PPV_ARGS(&device)))) return false;
        const D3D12_HEAP_PROPERTIES heap = {D3D12_HEAP_TYPE_DEFAULT};
        D3D12_RESOURCE_DESC want = d;
        want.Format = DXGI_FORMAT_R24G8_TYPELESS, want.Flags = D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL, want.Alignment = 0;
        const HRESULT hr = device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &want, D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&s.tex));
        device->Release();
        Log("depth12: depth copy %llux%u, %u samples (%08lX)", d.Width, d.Height, d.SampleDesc.Count, hr);
        s.desc = d;
        return SUCCEEDED(hr);
    }
    void RecordCopy(ID3D12GraphicsCommandList* list, ID3D12Resource* to, ID3D12Resource* depth)
    {
        D3D12_RESOURCE_BARRIER b = {};
        b.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        b.Transition = {depth, D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES, D3D12_RESOURCE_STATE_DEPTH_WRITE, D3D12_RESOURCE_STATE_COPY_SOURCE};
        t_copying = true;
        oBarrier(list, 1, &b);
        list->CopyResource(to, depth);
        std::swap(b.Transition.StateBefore, b.Transition.StateAfter);
        oBarrier(list, 1, &b);
        t_copying = false;
    }
    void SaveDepth(ID3D12GraphicsCommandList* list, ID3D12Resource* depth, const D3D12_RESOURCE_DESC& d, bool clears)
    {
        int before = 0;
        {
            std::lock_guard lock(s_useMutex);
            for (const DepthUse& u : s_uses)
                if (u.list == list && u.depth == depth) before += u.draws;
        }
        std::lock_guard lock(s_slotMutex);
        for (DepthSlot& s : s_slots)
        {
            if (s.list) continue;
            if (!Fit(s, depth, d)) return;
            s.list = list, s.order = ++s_slotOrder, s.before = before, s.depth = depth, s.clears = clears;
            RecordCopy(list, s.tex, depth);
            return;
        }
    }
    void BeforeClear(ID3D12GraphicsCommandList* list, unsigned long long dsv)
    {
        D3D12_RESOURCE_DESC d;
        if (!s_worldDepth || !Tracking()) return;
        if (ID3D12Resource* depth = DepthOf(dsv, d); depth && depth == s_worldDepth) SaveDepth(list, depth, d, true);
    }
    void ForgetDepth(ID3D12GraphicsCommandList* list) // null = all
    {
        std::lock_guard lock(s_slotMutex);
        for (DepthSlot& s : s_slots)
            if (!list || s.list == list) s.list = nullptr;
    }
    struct Cut { DepthSlot* slot; UINT index; int at; unsigned order; ID3D12Resource* depth; bool clears; }; // a copy in this frame's submit; at: draws before it in its list
    void TakeCuts(ID3D12CommandList* list, UINT index, std::vector<Cut>& out)
    {
        std::lock_guard lock(s_slotMutex);
        const size_t from = out.size();
        for (DepthSlot& s : s_slots)
            if (s.list && s.list == static_cast<void*>(list)) out.push_back({&s, index, s.before, s.order, s.depth, s.clears}), s.list = nullptr;
        std::sort(out.begin() + from, out.end(), [](const Cut& a, const Cut& b) { return a.order < b.order; });
    }
    // The image itself, copied by a list of ours for this frame in flight.
    ID3D12CommandList* LiveCopy(UINT frame, ID3D12Resource* depth)
    {
        const D3D12_RESOURCE_DESC d = depth->GetDesc();
        std::lock_guard lock(s_slotMutex);
        if (!Fit(s_live, depth, d)) return nullptr;
        LiveList& l = s_liveLists[frame];
        if (l.list && l.from == depth && l.to == s_live.tex) return l.list;
        DropLive(l);
        ID3D12Device* device = nullptr;
        if (FAILED(depth->GetDevice(IID_PPV_ARGS(&device)))) return nullptr;
        if (SUCCEEDED(device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&l.allocator))) &&
            SUCCEEDED(device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, l.allocator, nullptr, IID_PPV_ARGS(&l.list))))
        {
            RecordCopy(l.list, s_live.tex, depth);
            l.list->Close();
            l.from = depth, l.to = s_live.tex, depth->AddRef(), l.to->AddRef();
        }
        device->Release();
        return l.list;
    }

    using ClearFn = void(STDMETHODCALLTYPE*)(ID3D12GraphicsCommandList*, D3D12_CPU_DESCRIPTOR_HANDLE, D3D12_CLEAR_FLAGS, FLOAT, UINT8, UINT, const D3D12_RECT*);
    ClearFn oClearDsv;
    void STDMETHODCALLTYPE hkClearDsv(ID3D12GraphicsCommandList* list, D3D12_CPU_DESCRIPTOR_HANDLE dsv, D3D12_CLEAR_FLAGS flags, FLOAT depth, UINT8 stencil, UINT n, const D3D12_RECT* rects)
    {
        static thread_local bool inside = false; // the debug layer's inner list comes by in the call
        if ((flags & D3D12_CLEAR_FLAG_DEPTH) && !inside)
        {
            BeforeClear(list, dsv.ptr), NoteClear(list, dsv.ptr);
            if (s_uiDsv && dsv.ptr == s_uiDsv) TagUiList(list, true);
        }
        const bool outer = !inside;
        inside = true;
        oClearDsv(list, dsv, flags, depth, stencil, n, rects);
        if (outer) inside = false;
    }
    using ResetFn = HRESULT(STDMETHODCALLTYPE*)(ID3D12GraphicsCommandList*, ID3D12CommandAllocator*, ID3D12PipelineState*);
    ResetFn oReset;
    HRESULT STDMETHODCALLTYPE hkReset(ID3D12GraphicsCommandList* list, ID3D12CommandAllocator* allocator, ID3D12PipelineState* state)
    {
        if (t_list == list) t_list = nullptr;
        if (s_want) ForgetDepth(list), TakeUses(list, 0, nullptr);
        return oReset(list, allocator, state);
    }
    void STDMETHODCALLTYPE hkDrawIndexed(ID3D12GraphicsCommandList* list, UINT a, UINT b, UINT c, INT d, UINT e)
    {
        if (s_ui > 0) t_draws++;
        if (s_uiDsv && t_dsv == s_uiDsv) TagUiList(list);
        CountUse(list);
        oDrawIndexed(list, a, b, c, d, e);
        t_list = list; // after the call: the debug layer's inner list comes by in it
    }
    void STDMETHODCALLTYPE hkDraw(ID3D12GraphicsCommandList* list, UINT a, UINT b, UINT c, UINT d)
    {
        if (s_ui > 0) t_draws++;
        if (s_uiDsv && t_dsv == s_uiDsv) TagUiList(list);
        CountUse(list);
        oDraw(list, a, b, c, d);
        t_list = list; // after the call: the debug layer's inner list comes by in it
    }

    // Pixels to compare images by: five rows in the middle of the screen, two in the hotbar. Green only, roughly as bright as on
    // the screen (an image can be HDR, the game can still change the brightness: compared by correlation).
    struct Pixels
    {
        static constexpr UINT kWidth = 256, kWorld = 5, kRows = 7;
        static constexpr float kAt[kRows] = {0.25f, 0.33f, 0.41f, 0.59f, 0.67f, 0.95f, 0.965f};
        ID3D11Texture2D* tex = nullptr;
        DXGI_FORMAT format = {};
        float v[kRows][kWidth];
        void Take(ID3D11Texture2D* from)
        {
            D3D11_TEXTURE2D_DESC d = {};
            from->GetDesc(&d);
            if (d.Width < kWidth) return;
            const UINT w = d.Width, h = d.Height;
            d.Width = kWidth, d.Height = kRows, d.Usage = D3D11_USAGE_STAGING, d.BindFlags = d.MiscFlags = 0, d.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
            if (tex && format != d.Format) Release();
            format = d.Format;
            if (!tex && FAILED(s_device->CreateTexture2D(&d, nullptr, &tex))) return;
            for (UINT i = 0; i < kRows; i++)
            {
                const UINT y = static_cast<UINT>(h * kAt[i]), x = w / 2 - kWidth / 2;
                const D3D11_BOX box = {x, y, 0, x + kWidth, y + 1, 1};
                s_context->CopySubresourceRegion(tex, 0, 0, i, 0, from, 0, &box);
            }
        }
        bool Read()
        {
            D3D11_MAPPED_SUBRESOURCE m = {};
            if (!tex || FAILED(s_context->Map(tex, 0, D3D11_MAP_READ, 0, &m))) return false;
            for (UINT i = 0; i < kRows; i++)
                for (UINT x = 0; x < kWidth; x++)
                {
                    const uint8_t* row = static_cast<const uint8_t*>(m.pData) + i * m.RowPitch;
                    v[i][x] = format == DXGI_FORMAT_R16G16B16A16_FLOAT || format == DXGI_FORMAT_R16G16B16A16_TYPELESS
                        ? Half(reinterpret_cast<const uint16_t*>(row)[x * 4 + 1]) : Green(reinterpret_cast<const uint32_t*>(row)[x], format);
                }
            s_context->Unmap(tex, 0);
            return true;
        }
        // How far apart in brightness the world's rows are: a change of the colors alone leaves them alike.
        static float Apart(const Pixels& a, const Pixels& b)
        {
            float sum = 0.f;
            for (UINT i = 0; i < kWorld; i++)
                for (UINT x = 0; x < kWidth; x++) sum += std::fabs(a.v[i][x] - b.v[i][x]);
            return sum / (kWorld * kWidth);
        }
        static float Shown(float v) { return std::sqrt(v / (1.f + v)); }
        static float Half(uint16_t p) { return p & 0x8000 ? 0.f : Shown((p >> 10) ? std::ldexp(1.f + (p & 1023) / 1024.f, (p >> 10) - 15) : 0.f); }
        static float Green(uint32_t p, DXGI_FORMAT f)
        {
            if (f == DXGI_FORMAT_R10G10B10A2_UNORM || f == DXGI_FORMAT_R10G10B10A2_TYPELESS) return ((p >> 10) & 1023) / 1023.f;
            if (f != DXGI_FORMAT_R11G11B10_FLOAT) return ((p >> 8) & 255) / 255.f;
            const uint32_t g = (p >> 11) & 2047; // 5 bits exponent, 6 bits mantissa
            return Shown((g >> 6) ? std::ldexp(1.f + (g & 63) / 64.f, static_cast<int>(g >> 6) - 15) : 0.f);
        }
        static bool Flat(const float* a)
        {
            float lo = a[0], hi = a[0];
            for (UINT i = 1; i < kWidth; i++) lo = std::min(lo, a[i]), hi = std::max(hi, a[i]);
            return hi - lo < 0.02f;
        }
        // 1 = the same picture, 0 = nothing in common, -1 = both plain and equally bright: says nothing
        static float Alike(const float* a, const float* b)
        {
            float ma = 0.f, mb = 0.f, ab = 0.f, aa = 1e-6f, bb = 1e-6f;
            for (UINT i = 0; i < kWidth; i++) ma += a[i] / kWidth, mb += b[i] / kWidth;
            const bool fa = Flat(a), fb = Flat(b);
            if (fa && fb) return std::fabs(ma - mb) < 0.05f ? -1.f : 0.f;
            if (fa || fb) return 0.f;
            for (UINT i = 0; i < kWidth; i++) ab += (a[i] - ma) * (b[i] - mb), aa += (a[i] - ma) * (a[i] - ma), bb += (b[i] - mb) * (b[i] - mb);
            return std::max(ab / std::sqrt(aa * bb), 0.f);
        }
        // Over the rows of the middle: the median, so a name tag in one of them doesn't count. -1 = nothing to see in most.
        static float World(const Pixels& a, const Pixels& b)
        {
            float r[kWorld];
            int n = 0;
            for (UINT i = 0; i < kWorld; i++)
                if (const float x = Alike(a.v[i], b.v[i]); x >= 0.f) r[n++] = x;
            if (n < 2) return -1.f;
            std::sort(r, r + n);
            return r[n / 2];
        }
        static float Hud(const Pixels& a, const Pixels& b)
        {
            float worst = 1.f;
            for (UINT i = kWorld; i < kRows; i++)
                if (const float x = Alike(a.v[i], b.v[i]); x >= 0.f) worst = std::min(worst, x);
            return worst;
        }
        void Release()
        {
            if (tex) tex->Release(), tex = nullptr;
        }
    };

    // A place for the world pass, told in a way that holds from frame to frame.
    struct Place
    {
        enum class Image { Before, Later, Back } image = Image::Before; // handed over before the UI's draws, behind the first of them, the back buffer
        enum class At { Handover, Clear, First, Last } at = At::Handover; // where it is handed over; the last list that clears the depth; the n-th UI list from the start / the end
        int nth = 0, n = 0; // image: from the last one back; list
        bool operator==(const Place&) const = default;
    };
    // The search: one place per frame, only looked at.
    struct Search
    {
        struct Found { Place place; Pixels image, frame; UINT split = 0; int draws = 0; }; // draws: of the UI list it is in front of, 0 when that one clears the depth
        std::vector<Found> all;
        size_t next = 0;
        int wait = -1; // frames since the last one was taken
        bool started = false, taken = false; // taken: this frame's image is there, the finished frame isn't yet
        int rounds = 0, doubts = 0;
        bool agreed = false; // last = what the round before chose
        Place last;
        void Restart()
        {
            for (Found& f : all) f.image.Release(), f.frame.Release();
            all.clear(), next = 0, wait = -1, started = taken = false;
        }
    };
    Search s_search;
    Place s_place;
    bool s_have = false, s_hudInside = false; // a place was found; the HUD is in its image (or there is none)
    std::vector<Place> s_bad; // looked right, but the blur wasn't on the screen
    // When the place in front of the crosshair was left out because of s_bad (0 = it wasn't). The frame can have been built differently
    // when it didn't show, so it gets another chance after a while: 3 s, 12 s, 48 s, then no more until the frame changes.
    ULONGLONG s_leftOut = 0;
    int s_chances = 0;
    void ForgetPlace() { s_search.Restart(), s_search.agreed = false, s_search.rounds = s_search.doubts = 0, s_have = false, s_misses = s_noPlace = 0; }

    // Whether what the pass drew is what ends up on the screen: the image before the pass, after it, and the finished frame.
    struct Check
    {
        int step = 0, wait = 0; // 0 waits for a pass, 1 for its frame, 2.. until the GPU is done
        int told = -1;
        Pixels image[3];
        // 1 = visible, 0 = not, -1 = nothing to say
        int Frame(ID3D11Texture2D* frame)
        {
            if (step < 1) return -1;
            if (step == 1) image[2].Take(frame);
            if (++step < 8) return -1;
            step = wait = 0;
            for (Pixels& p : image)
                if (!p.Read()) return -1;
            const float changed = Pixels::World(image[0], image[1]), before = Pixels::World(image[2], image[0]), after = Pixels::World(image[2], image[1]);
            int plain = 0; // the world was there before the pass, and the screen is empty
            for (UINT i = 0; i < Pixels::kWorld; i++) plain += Pixels::Flat(image[2].v[i]) && !Pixels::Flat(image[0].v[i]);
            int now = -1;
            if (plain >= 4) now = 0;
            else if (changed < 0.97f && after > 0.8f && after > before + 0.02f) now = 1;
            // Lost only when the screen is the image before the pass: something in front of the world (a menu fading out) is like neither.
            else if (changed < 0.97f && after >= 0.f && before > 0.95f && before > after + 0.02f) now = 0;
            // Only the colors changed (Saturation): the screen is one of the two images, else (HDR, something in front) nothing to say.
            if (const float step = Pixels::Apart(image[0], image[1]); now < 0 && changed >= 0.97f && step > 0.003f)
            {
                if (Pixels::Apart(image[2], image[1]) < step * 0.25f) now = 1;
                else if (Pixels::Apart(image[2], image[0]) < step * 0.25f) now = 0;
            }
            if (now >= 0 && now != told) told = now, Log("depth12: the screen is %.3f like the image after the pass, %.3f like the one before, %d of 5 rows empty: %s", after, before, plain, now ? "visible" : "NOT visible");
            return now;
        }
        void Release()
        {
            for (Pixels& p : image) p.Release();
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
            MH_CreateHook(vt[47], &hkClearDsv, reinterpret_cast<void**>(&oClearDsv));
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

    ID3D11ShaderResourceView* Acquire(ID3D11On12Device* on12, ID3D11Device* device, UINT width, UINT height, ID3D11ShaderResourceView*& hand)
    {
        if (s_probe > 0) --s_probe;
        if (s_passDepth)
        {
            std::lock_guard lock(s_slotMutex);
            const auto view = [&](DepthSlot* s) -> ID3D11ShaderResourceView* {
                if (!s) return nullptr;
                if (!s->srv)
                {
                    const D3D11_RESOURCE_FLAGS flags = {D3D11_BIND_SHADER_RESOURCE};
                    HRESULT hr = on12->CreateWrappedResource(s->tex, &flags, D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_COPY_DEST, IID_PPV_ARGS(&s->wrapped));
                    D3D11_SHADER_RESOURCE_VIEW_DESC sd = {};
                    sd.Format = DXGI_FORMAT_R24_UNORM_X8_TYPELESS;
                    sd.ViewDimension = s->desc.SampleDesc.Count > 1 ? D3D11_SRV_DIMENSION_TEXTURE2DMS : D3D11_SRV_DIMENSION_TEXTURE2D;
                    if (s->desc.SampleDesc.Count == 1) sd.Texture2D.MipLevels = 1;
                    if (SUCCEEDED(hr)) hr = device->CreateShaderResourceView(s->wrapped, &sd, &s->srv);
                    Log("depth12: depth copy wrapped (%08lX)", hr);
                }
                if (!s->srv) return nullptr;
                on12->AcquireWrappedResources(&s->wrapped, 1);
                s_acquired[s_acquiredCount++] = s->wrapped;
                return s->srv;
            };
            if (ID3D11ShaderResourceView* world = view(s_passDepth)) return hand = view(s_passHand), world;
        }
        if (!GameCopies()) return nullptr; // an old one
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
        s_acquired[s_acquiredCount++] = s_wrapped;
        return s_srv;
    }

    void ReleaseFrame(ID3D11On12Device* on12)
    {
        if (s_acquiredCount) on12->ReleaseWrappedResources(s_acquired, s_acquiredCount);
        s_acquiredCount = 0;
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
    static void DropCopy(WorldCopy& w)
    {
        if (w.rtv) w.rtv->Release();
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
    void ClearBackBuffers()
    {
        for (WorldCopy& w : s_worlds) DropCopy(w);
        {
            std::lock_guard lock(s_slotMutex);
            for (DepthSlot& s : s_slots) DropSlot(s);
            DropSlot(s_live);
            for (LiveList& l : s_liveLists) DropLive(l);
            for (auto& [p, when] : s_later) p->Release();
            s_later.clear();
        }
        {
            std::lock_guard lock(s_viewMutex);
            s_backCount = 0;
            for (auto& v : s_backViews) v = 0;
        }
        ForgetUiDsv();
        ForgetLists();
        ForgetUses();
        s_check.Release();
        ForgetPlace();
        s_bad.clear(), s_chances = 0, s_fails = false, s_failingSince = 0, s_retries = 0;
    }
    void SetWorldPass(ID3D11On12Device* on12, ID3D11Device* device, ID3D11DeviceContext* context, NeededFn needed, WorldPassFn pass)
    {
        s_on12 = on12, s_device = device, s_context = context, s_needed = needed, s_pass = pass;
    }
    void WantWorld(bool want)
    {
        s_presents++;
        {
            std::lock_guard lock(s_slotMutex);
            std::erase_if(s_later, [](const auto& l) { return s_presents - l.second > 20 && (l.first->Release(), true); });
        }
        if (want && !s_want) s_warmup = 5;
        else if (s_warmup > 0) s_warmup--;
        static int found = 0;
        if (const int now = s_refind; now != found) found = now, s_warmup = 5, s_unseen = 0;
        // The swap chain's depth view isn't drawn with any more (window resized, renderer restarted): find it again.
        if (want && s_uiDsv && ++s_unseen > 120)
        {
            Log("depth12: no draws with the swap chain depth view, looking for it again");
            s_unseen = 0;
            ForgetUiDsv();
        }
        // Never seen for long: the caller blurs the finished frame instead.
        if (want && !s_fails && ++s_lost > 900) s_lost = 0, s_fails = true, Log("depth12: the UI's lists can't be found, the finished frame is blurred instead");
        const bool off = !want && s_want;
        s_want = want;
        if (off) ForgetLists(), ForgetDepth(nullptr), ForgetUses();
    }

    void BatchLog(int lines) { s_batchLog = lines; }
    void WorldStats()
    {
        Log("blurstats: %d frames with the pass before the UI, %d without a UI, %d camera still, %d skipped", s_withPass, s_noUi, s_idle, s_skipped);
        s_withPass = s_idle = s_noUi = s_skipped = 0;
    }

    static DXGI_FORMAT Typed(DXGI_FORMAT f) { return f == DXGI_FORMAT_R8G8B8A8_TYPELESS ? DXGI_FORMAT_R8G8B8A8_UNORM : f; }

    // The copy for an image and frame in flight, made when first needed. Null = none (failed, or too many images).
    static WorldCopy* CopyOf(ID3D12Resource* image, UINT frame, D3D12_RESOURCE_STATES state)
    {
        WorldCopy* found = nullptr;
        for (WorldCopy& w : s_worlds)
        {
            if (w.image == image && w.frame == frame && w.state == state) return w.used = s_passes, w.list[1] || w.rtv ? &w : nullptr;
            if (w.image && s_passes - w.used > 600) DropCopy(w); // from the search, or of a target that is gone
            if (!w.image && !found) found = &w;
        }
        ID3D12Device* device = nullptr;
        if (!found || FAILED(image->GetDevice(IID_PPV_ARGS(&device)))) return nullptr;
        WorldCopy& w = *found;
        w.image = image, w.frame = frame, w.state = state, w.used = s_passes;
        const bool back = IsBack(image);
        if (!back) image->AddRef();
        const D3D12_RESOURCE_DESC d = image->GetDesc();
        if (d.SampleDesc.Count > 1)
        {
            device->Release();
            if (state != D3D12_RESOURCE_STATE_RENDER_TARGET) return nullptr;
            D3D11_RESOURCE_FLAGS flags = {D3D11_BIND_RENDER_TARGET};
            HRESULT hr = s_on12->CreateWrappedResource(image, &flags, state, state, IID_PPV_ARGS(&w.wrapped));
            D3D11_RENDER_TARGET_VIEW_DESC view = {Typed(d.Format), D3D11_RTV_DIMENSION_TEXTURE2DMS};
            if (SUCCEEDED(hr)) hr = s_device->CreateRenderTargetView(w.wrapped, &view, &w.rtv);
            Log("depth12: world image %p, %llux%u format %d, %u samples (%08lX)", image, d.Width, d.Height, d.Format, d.SampleDesc.Count, hr);
            return w.rtv ? &w : nullptr;
        }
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

    static ID3D11Texture2D* s_resolved = nullptr;
    static ID3D11Texture2D* Resolved(ID3D11Texture2D* image)
    {
        D3D11_TEXTURE2D_DESC d = {}, have = {};
        image->GetDesc(&d);
        if (s_resolved) s_resolved->GetDesc(&have);
        d.Format = Typed(d.Format);
        if (!s_resolved || have.Width != d.Width || have.Height != d.Height || have.Format != d.Format)
        {
            if (s_resolved) s_resolved->Release(), s_resolved = nullptr;
            d.SampleDesc = {1, 0}, d.Usage = D3D11_USAGE_DEFAULT, d.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET, d.CPUAccessFlags = d.MiscFlags = 0;
            if (FAILED(s_device->CreateTexture2D(&d, nullptr, &s_resolved))) return nullptr;
        }
        s_context->ResolveSubresource(s_resolved, 0, image, 0, d.Format);
        return s_resolved;
    }
    // `look` = the search: takes pixels of the image and leaves it as it is.
    static void RunPass(WorldCopy& w, Pixels* look)
    {
        ID3D11Resource* resource = w.wrapped;
        s_on12->AcquireWrappedResources(&resource, 1);
        ID3D11Texture2D* image = w.wrapped;
        if (w.rtv) image = Resolved(w.wrapped);
        if (look && image) look->Take(image);
        else if (image)
        {
            const bool check = s_check.step == 0 && ++s_check.wait > 3;
            if (check) s_check.image[0].Take(image);
            s_pass(image);
            if (check) s_check.image[1].Take(image), s_check.step = 1;
            if (w.rtv) MotionBlur::Put(s_device, s_context, image, w.rtv);
        }
        ReleaseFrame(s_on12); // the depth, if the pass took it
        s_on12->ReleaseWrappedResources(&resource, 1);
        s_context->Flush(); // submits now: behind the lists before the split, ahead of the UI's
    }

    constexpr int kCrosshairDraws = 4; // the crosshair, the attack indicator below it
    // The search is through: the last place that has the world but not the HUD yet, else the last one with the world.
    static void Choose()
    {
        const Search::Found *best = nullptr, *withHud = nullptr;
        int unclear = 0;
        for (Search::Found& f : s_search.all)
        {
            if (!f.image.Read() || !f.frame.Read()) continue;
            const float world = Pixels::World(f.image, f.frame), hud = Pixels::Hud(f.image, f.frame);
            const bool bad = std::find(s_bad.begin(), s_bad.end(), f.place) != s_bad.end();
            if (s_search.rounds < 3 && !s_retries) Log("depth12: place image %d.%d at %d.%d, before list %u: world %.3f, hotbar %.3f%s", static_cast<int>(f.place.image), f.place.nth, static_cast<int>(f.place.at), f.place.n, f.split, world, hud, bad ? " (didn't show)" : "");
            if (world < 0.f) unclear++;
            if (world < 0.93f || bad) continue;
            const Search::Found*& to = hud < 0.97f ? best : withHud;
            if (!to || f.split > to->split) to = &f;
        }
        // In first person the game puts the crosshair on the world's image in a small list of its own, ahead of the hotbar's (it inverts what
        // is behind it, logged in 1.26.71): the pass goes in front of that one, or the crosshair is blurred too.
        // Not asked whether that one looks like the world: it was looked at in another frame, a menu can have gone away in between. If
        // the world is painted only behind it, Check finds that the blur doesn't show and it isn't taken again.
        s_leftOut = 0;
        for (const Search::Found* f = best; f;)
        {
            best = f, f = nullptr;
            for (const Search::Found& e : s_search.all) // the one right before it on the same image
                if (e.place.image == best->place.image && e.place.nth == best->place.nth && e.split < best->split && (!f || e.split > f->split)) f = &e;
            if (f && (f->draws < 1 || f->draws > kCrosshairDraws)) f = nullptr;
            else if (f && std::find(s_bad.begin(), s_bad.end(), f->place) != s_bad.end()) f = nullptr, s_leftOut = GetTickCount64();
        }
        // While a menu fades out, any image can look right by chance: two rounds in a row have to agree (or five couldn't).
        if (best && !(s_search.agreed && s_search.last == best->place) && ++s_search.doubts <= 5)
        {
            const Place place = best->place;
            s_search.Restart();
            s_search.agreed = true, s_search.last = place;
            return;
        }
        s_search.agreed = false, s_search.doubts = 0;
        s_hudInside = !best;
        if (!best) best = withHud;
        s_have = best != nullptr;
        if (best) s_place = best->place, Log("depth12: world pass before list %u, image %d.%d%s", best->split, static_cast<int>(best->place.image), best->place.nth, s_hudInside ? " (the HUD is in it, or hidden)" : "");
        const bool again = !s_have && unclear; // looking at plain sky: not a verdict
        s_search.Restart();
        const ULONGLONG now = GetTickCount64();
        if (s_have) s_failingSince = 0;
        else if (!again)
        {
            if (!s_failingSince) s_failingSince = now;
            if (++s_search.rounds >= 3 && (s_retries || now - s_failingSince >= kGiveUpAfter))
            {
                s_fails = true, s_failingSince = 0, s_retryAt = now + (5000ull << std::min(s_retries, 4));
                if (!s_retries++) Log("depth12: no place for the world pass, the finished frame is blurred instead");
            }
        }
        s_passes = std::max(s_passes, 1u);
    }

    void Execute(ID3D12CommandQueue* queue, UINT count, ID3D12CommandList* const* lists, UINT backIndex, ExecuteFn execute)
    {
        if (!s_want || !s_pass || backIndex >= static_cast<UINT>(s_backCount)) return Forget(count, lists), execute(queue, count, lists);
        // Lists with that depth view: the first can be a single fullscreen draw, the UI starts at the second.
        UINT cleared = 0; // the last list that starts by clearing the depth, behind the first of them
        static std::vector<UINT> ui; // all of them (Present thread only, like the next)
        static std::vector<int> uiDraws; // Found::draws
        static std::vector<Handover> handed;
        ui.clear(), uiDraws.clear(), handed.clear();
        int firstDraws = 0;
        bool firstPresents = false;
        const bool tell = s_batchLog > 0 || (!s_have && !s_search.started);
        std::string uiLists;
        static std::vector<Cut> cuts;
        static std::vector<Drawn> drawn;
        cuts.clear(), drawn.clear();
        for (UINT i = 0; i < count; i++)
        {
            TakeCuts(lists[i], i, cuts), TakeUses(lists[i], i, &drawn);
            bool presents = false, clears = false;
            const int draws = TakeUiDraws(lists[i], presents, clears);
            TakeHandovers(lists[i], i, &handed);
            if (clears && !ui.empty()) cleared = i;
            if ((draws || clears) && tell) { char t[32]; snprintf(t, sizeof t, " %u:%d%s%s", i, draws, presents ? "p" : "", clears ? "c" : ""); uiLists += t; }
            if (!draws) continue;
            if (ui.empty()) firstDraws = draws, firstPresents = presents;
            ui.push_back(i), uiDraws.push_back(clears ? 0 : draws);
        }
        if (ui.empty()) return execute(queue, count, lists); // not the frame's own submit
        s_unseen = s_lost = 0;
        if (s_batchLog > 0) s_batchLog--, Log("batch: back %u, %u lists, ui lists%s", backIndex, count, uiLists.c_str());
        if (s_warmup > 0) return execute(queue, count, lists);
        if (s_needed && !s_needed()) { s_idle++; return execute(queue, count, lists); }

        const UINT first = ui[0];
        const bool noUi = ui.size() == 1 && firstDraws == 1 && !firstPresents;
        const UINT last = ui.size() > 1 ? ui[1] : first;
        // The nth image of a kind and the lists between which it is drawn to: split in (from, until].
        struct Range { ID3D12Resource* image = nullptr; int from = -1; UINT until = 0; const Handover* over = nullptr; };
        auto imageOf = [&](Place::Image kind, int nth) {
            Range r;
            if (kind == Place::Image::Back) { if (!nth) r.image = s_backs[backIndex], r.until = count - 1; }
            else
            {
                ID3D12Resource* done[8] = {};
                int n = 0;
                for (size_t k = handed.size(); k-- > 0 && n < 8;)
                {
                    const Handover& h = handed[k];
                    if (h.begins || std::find(done, done + n, h.image) != done + n) continue;
                    const bool before = !(h.afterUi || h.index > last || (h.drawn && h.index == last && !noUi));
                    if (kind == Place::Image::Before ? !before : h.index <= first) continue;
                    done[n++] = h.image;
                    if (n - 1 == nth) { r.image = h.image, r.until = h.index, r.over = &h; break; }
                }
            }
            for (const Handover& h : handed)
                if (h.begins && h.image == r.image && h.index < r.until) r.from = static_cast<int>(h.index);
            return r;
        };
        // Where a place is in this frame: false = nowhere.
        auto find = [&](const Place& p, ID3D12Resource*& image, UINT& split, D3D12_RESOURCE_STATES& state) {
            const Range r = imageOf(p.image, p.nth);
            if (!r.image) return false;
            image = r.image, state = D3D12_RESOURCE_STATE_RENDER_TARGET;
            if (p.at == Place::At::Handover)
            {
                if (!r.over) return false;
                split = r.over->drawn ? r.over->index + 1 : r.over->index, state = r.over->drawn ? r.over->after : state;
                return true;
            }
            const int size = static_cast<int>(ui.size());
            if (p.at == Place::At::Clear) split = cleared;
            else if (const int k = p.at == Place::At::First ? p.n : size - p.n; k >= 0 && k < size) split = ui[k];
            else if (k == size && noUi) split = first + 1;
            else return false;
            return split && r.from >= 0 && static_cast<int>(split) > r.from && split <= r.until;
        };

        Search::Found* look = nullptr;
        Place place = s_place;
        if (!s_have)
        {
            if (!s_search.started)
            {
                s_search.started = true;
                std::string all;
                for (const Handover& h : handed)
                {
                    char t[64];
                    snprintf(t, sizeof t, " %u:%p/%d/%s%X%s%s", h.index, h.image, h.format, IsBack(h.image) ? "back " : "", h.begins ? 0xBE : h.after, h.drawn ? "d" : "", h.afterUi ? "u" : "");
                    all += t;
                }
                if (s_search.rounds < 3 && !s_retries) Log("depth12: %u lists, ui%s; handed over%s", count, uiLists.c_str(), all.c_str());
                auto add = [&](Place p) {
                    Search::Found f;
                    ID3D12Resource* image;
                    D3D12_RESOURCE_STATES state;
                    if (s_search.all.size() < 40 && find(p, image, f.split, state))
                    {
                        const size_t k = std::find(ui.begin(), ui.end(), f.split) - ui.begin();
                        f.place = p, f.draws = k < ui.size() && p.at != Place::At::Handover ? uiDraws[k] : 0, s_search.all.push_back(f);
                    }
                };
                for (int i = 0; i < 4; i++) add({Place::Image::Before, Place::At::Handover, i});
                for (int i = 0; i < 4; i++)
                {
                    const Place::Image kind = i < 3 ? Place::Image::Later : Place::Image::Back;
                    const int nth = i < 3 ? i : 0, size = static_cast<int>(ui.size());
                    if (cleared) add({kind, Place::At::Clear, nth});
                    // The world's lists change in number, so those near the end are counted from there.
                    for (int k = 1; k < size + (noUi ? 1 : 0); k++)
                        if (k >= size || ui[k] != cleared) add(k <= 2 || k < size / 2 ? Place{kind, Place::At::First, nth, k} : Place{kind, Place::At::Last, nth, size - k});
                }
            }
            if (s_search.next < s_search.all.size()) look = &s_search.all[s_search.next++], place = look->place;
            else if (s_search.wait < 0) s_search.wait = 0;
            if (!look) return execute(queue, count, lists);
        }
        ID3D12Resource* image = nullptr;
        UINT split = 0;
        D3D12_RESOURCE_STATES state = D3D12_RESOURCE_STATE_RENDER_TARGET;
        WorldCopy* copy = find(place, image, split, state) ? CopyOf(image, backIndex, state) : nullptr;
        if (!copy)
        {
            s_skipped++;
            if (!look && ++s_noPlace == 60) Log("depth12: that place is gone, looking again"), s_bad.clear(), s_chances = 0, ForgetPlace(); // the frame is built differently now
            return execute(queue, count, lists);
        }
        s_noPlace = 0, s_passes++;
        ID3D12CommandList* out = copy->list[0];
        ID3D12CommandList* in = copy->list[1];
        if (split) execute(queue, split, lists);
        if (!look && State::blurNeedsDepth && !GameCopies())
        {
            int all = 0;
            ID3D12Resource* depth = WorldDepth(drawn, split, all);
            const bool known = depth && depth == s_worldDepth; // else its copies start with the next frame
            if (!known) s_worldMoved = s_presents - 290; // another image: ten frames show whether the game moves it
            s_worldDepth = depth;
            int last = 0, most = 0;
            std::string t;
            for (const Cut& c : cuts)
            {
                if (!known || c.depth != depth || c.index >= split) continue;
                int at = c.at;
                for (const Drawn& a : drawn) at += a.depth == depth && a.index < c.index ? a.draws : 0;
                if (at - last >= most) most = at - last, s_passDepth = c.slot, s_passHand = nullptr;
                else if (at > last) s_passHand = c.slot;
                if (c.clears) last = at;
                t += " " + std::to_string(c.index) + ":" + std::to_string(at) + (c.clears ? "" : "m");
            }
            if (!most) s_passDepth = nullptr;
            const bool still = s_presents - s_worldMoved > 300; // it stays in DEPTH_WRITE between the lists
            const bool live = known && all > last && all - last >= most;
            if (known && all > last && still)
            {
                ID3D12CommandList* save = LiveCopy(backIndex, depth);
                if (save && live) s_passDepth = &s_live, s_passHand = nullptr;
                else if (save) s_passHand = &s_live;
                if (save) execute(queue, 1, &save);
            }
            static int told = 0, lines = 0; // it changes with every screen: a few times is enough
            if (const int kind = (live ? 1000 : static_cast<int>(cuts.size())) + (s_passHand ? 100 : 0) + (s_passDepth ? 10000 : 0); known && ((kind != told && lines < 12) || s_batchLog > 0))
            {
                told = kind, ++lines;
                const D3D12_RESOURCE_DESC d = depth->GetDesc();
                Log("depth12: depth image %p, %llux%u, %u samples: %s%s, copied at list:draws%s, pass at %u:%d", depth, d.Width, d.Height, d.SampleDesc.Count,
                    !s_passDepth ? "nothing usable" : live ? "as it is" : "from before a clear", s_passHand ? " + the hand's" : "", t.c_str(), split, all);
            }
        }
        if (out) execute(queue, 1, &out);
        RunPass(*copy, look ? &look->image : nullptr);
        s_passDepth = s_passHand = nullptr;
        if (in) execute(queue, 1, &in);
        if (split < count) execute(queue, count - split, lists + split);
        if (look) s_search.taken = true;
        else (noUi ? s_noUi : s_withPass)++;
    }

    void Forget(UINT count, ID3D12CommandList* const* lists)
    {
        if (!s_want) return;
        for (UINT i = 0; i < count; i++) TakeHandovers(lists[i], i, nullptr), ForgetDepth(static_cast<ID3D12GraphicsCommandList*>(lists[i])), TakeUses(lists[i], i, nullptr);
    }
    void CheckFrame(ID3D11Texture2D* frame)
    {
        if (!s_have)
        {
            if (s_search.taken) s_search.taken = false, s_search.all[s_search.next - 1].frame.Take(frame);
            if (s_search.wait >= 0 && ++s_search.wait > 5) Choose();
            return;
        }
        static int withHud = 0;
        if (!s_hudInside) withHud = 0;
        else if (++withHud > 900) { withHud = 0, ForgetPlace(); return; } // the HUD was hidden then?
        const int visible = s_check.Frame(frame);
        if (visible < 0) return;
        if (visible)
        {
            s_misses = s_retries = 0, s_check.wait = -20, s_bad.clear(); // again later: the frame can change
            if (s_leftOut && s_chances < 3 && GetTickCount64() - s_leftOut >= (3000ull << 2 * s_chances)) s_chances++, ForgetPlace(), s_check.told = -1;
            return;
        }
        if (++s_misses < 2) return;
        Log("depth12: the blur isn't on the screen, looking for another place");
        s_bad.push_back(s_place);
        ForgetPlace();
        s_check.told = -1;
    }
    bool WorldPassFails() // every frame with blur
    {
        if (s_fails && GetTickCount64() >= s_retryAt) s_fails = false, ForgetPlace(), s_check.told = -1; // s_bad stays: those didn't show
        return s_fails;
    }
    void RetryWorldPass()
    {
        s_failingSince = 0, s_retries = 0;
        if (s_fails.exchange(false)) s_bad.clear(), ForgetPlace(), s_check.told = -1;
    }

    void Shutdown()
    {
        s_want = false, s_pass = nullptr;
        ClearBackBuffers();
        if (s_resolved) s_resolved->Release(), s_resolved = nullptr;
        DropWrapped();
        std::lock_guard lock(s_mutex);
        if (s_copy) s_copy->Release(), s_copy = nullptr;
    }
}
