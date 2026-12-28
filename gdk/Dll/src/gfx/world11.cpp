// The game's D3D11 frame, recorded in the game (1.26.71, 8 samples): the HUD into an image of its own (65 draws); the world into
// another one with its own depth (about 3800 draws), that depth cleared, the hand; then a third image is bound, the world is
// drawn on it (read as a texture), the HUD's image over that; resolved to the back buffer. So the pass runs before the
// first draw that reads the world's image. When the world is drawn into the image the HUD is put on, it runs before the draw that reads the HUD's;
// in first person before the crosshair, which is drawn on the world between the hand and the HUD (recorded in 1.26.51, 2 samples).
#include "world11.h"
#include "blur.h"
#include "state.h"
#include "menu.h"
#include "MinHook.h"
#include <algorithm>
#include <iterator>
#include <utility>

namespace
{
    struct Image { ID3D11Texture2D* tex; int draws; ID3D11Texture2D* depth; bool cleared; };
    struct DepthImage { ID3D11Texture2D* tex; int draws; }; // since its last clear
    constexpr int kMax = 24;
    Image s_images[kMax];
    DepthImage s_depths[kMax];
    int s_imageCount = 0, s_depthCount = 0;
    Image* s_target = nullptr; // bound now
    DepthImage* s_targetDepth = nullptr;

    ID3D11Device* s_device = nullptr;
    ID3D11DeviceContext* s_context = nullptr;
    World11::PassFn s_pass = nullptr;
    bool s_want = false, s_busy = false, s_done = false;
    ID3D11Texture2D* s_world = nullptr; // compared only: looking at the sky the world has hardly more draws than the HUD
    int s_reads = 0, s_nth = 0, s_early = 0, s_drawsAtPass = 0; // the read of the world the pass runs at, when it is drawn to again after the first
    int s_missed = 0, s_passes = 0, s_without = 0;
    bool s_fails = false, s_told = false;
    bool s_hand = false; // the world's depth was cleared for the hand: only a few draws are left on the world's image

    template <class T>
    void Drop(T*& p)
    {
        if (p) p->Release();
        p = nullptr;
    }

    // A copy of a depth image that shaders can read.
    struct Copy
    {
        ID3D11Texture2D* tex = nullptr;
        ID3D11ShaderResourceView* srv = nullptr;
        ID3D11Texture2D* of = nullptr; // compared only
        int draws = 0;                 // 0 = not made this frame
        void Clear() { Drop(srv), Drop(tex), draws = 0; }
        bool Make(ID3D11Texture2D* depth, int count)
        {
            D3D11_TEXTURE2D_DESC d, have = {};
            depth->GetDesc(&d);
            DXGI_FORMAT view;
            switch (d.Format)
            {
            case DXGI_FORMAT_R24G8_TYPELESS: case DXGI_FORMAT_D24_UNORM_S8_UINT: d.Format = DXGI_FORMAT_R24G8_TYPELESS, view = DXGI_FORMAT_R24_UNORM_X8_TYPELESS; break;
            case DXGI_FORMAT_R32_TYPELESS: case DXGI_FORMAT_D32_FLOAT: d.Format = DXGI_FORMAT_R32_TYPELESS, view = DXGI_FORMAT_R32_FLOAT; break;
            case DXGI_FORMAT_R32G8X24_TYPELESS: case DXGI_FORMAT_D32_FLOAT_S8X24_UINT: d.Format = DXGI_FORMAT_R32G8X24_TYPELESS, view = DXGI_FORMAT_R32_FLOAT_X8X24_TYPELESS; break;
            default: return false;
            }
            if (d.ArraySize != 1 || d.MipLevels != 1) return false;
            if (tex) tex->GetDesc(&have);
            if (!tex || have.Width != d.Width || have.Height != d.Height || have.Format != d.Format || have.SampleDesc.Count != d.SampleDesc.Count || have.SampleDesc.Quality != d.SampleDesc.Quality)
            {
                Clear();
                d.Usage = D3D11_USAGE_DEFAULT, d.CPUAccessFlags = d.MiscFlags = 0;
                d.BindFlags = D3D11_BIND_SHADER_RESOURCE | (d.SampleDesc.Count > 1 ? D3D11_BIND_DEPTH_STENCIL : 0);
                D3D11_SHADER_RESOURCE_VIEW_DESC sd = {};
                sd.Format = view;
                sd.ViewDimension = d.SampleDesc.Count > 1 ? D3D11_SRV_DIMENSION_TEXTURE2DMS : D3D11_SRV_DIMENSION_TEXTURE2D;
                if (d.SampleDesc.Count == 1) sd.Texture2D.MipLevels = 1;
                HRESULT hr = s_device->CreateTexture2D(&d, nullptr, &tex);
                if (SUCCEEDED(hr)) hr = s_device->CreateShaderResourceView(tex, &sd, &srv);
                Log("world11: depth copy %ux%u format %d, %u samples (%08lX)", d.Width, d.Height, d.Format, d.SampleDesc.Count, hr);
                if (FAILED(hr)) return Clear(), false;
            }
            s_context->CopyResource(tex, depth);
            of = depth, draws = count;
            return true;
        }
    };
    Copy s_saved, s_live; // before the clear that comes with the hand; as it is at the pass

    // The views' textures; the lists hold them until the frame ends.
    template <class V>
    ID3D11Texture2D* TextureOf(V* view)
    {
        ID3D11Resource* r = nullptr;
        ID3D11Texture2D* t = nullptr;
        if (view) view->GetResource(&r);
        if (r) r->QueryInterface(IID_PPV_ARGS(&t)), r->Release();
        return t;
    }
    template <class T>
    T* Entry(T* list, int& count, ID3D11Texture2D* tex) // takes over the reference
    {
        if (!tex) return nullptr;
        for (int i = 0; i < count; i++)
            if (list[i].tex == tex) return tex->Release(), &list[i];
        if (count == kMax) return tex->Release(), nullptr;
        list[count] = {tex};
        return &list[count++];
    }

    // The image the world is in: the one with by far the most draws; once found, it stays until another one has.
    Image* WorldImage()
    {
        Image *most = nullptr, *known = nullptr;
        int second = 0;
        for (int i = 0; i < s_imageCount; i++)
        {
            Image& m = s_images[i];
            if (m.tex == s_world && m.draws) known = &m;
            if (!m.depth) continue;
            if (!most || m.draws > most->draws) second = most ? most->draws : 0, most = &m;
            else second = std::max(second, m.draws);
        }
        if (most && most != known && most->draws > 200 && most->draws > second * 2)
        {
            if (s_world != most->tex) s_nth = s_early = 0;
            s_world = most->tex, known = most;
        }
        return known;
    }

    enum class Before { NextImage, Hud, Crosshair };
    void Run(Image* world, Before what)
    {
        D3D11_TEXTURE2D_DESC d;
        world->tex->GetDesc(&d);
        if (s_reads++ < s_nth) return;
        s_done = true, s_drawsAtPass = what == Before::NextImage ? world->draws : -1; // the HUD's draws come on top
        if (s_fails) s_fails = false, s_missed = 0, Log("world11: a place for the world pass again");
        if (!s_told)
        {
            s_told = true, Log("world11: world pass before %s, image %ux%u format %d, %u samples, %d draws", what == Before::NextImage ? "it is drawn on the next image" : what == Before::Hud ? "the HUD is put on it" : "the crosshair is drawn on it", d.Width, d.Height, d.Format, d.SampleDesc.Count, world->draws);
        }
        s_busy = true;
        s_passes += s_pass(world->tex);
        s_busy = false;
    }

    bool Tracking(ID3D11DeviceContext* c) { return s_want && !s_busy && c == s_context; }

    void Bound(UINT count, ID3D11RenderTargetView* const* targets, ID3D11DepthStencilView* depth)
    {
        s_target = Entry(s_images, s_imageCount, TextureOf(count && targets ? targets[0] : nullptr));
        s_targetDepth = Entry(s_depths, s_depthCount, TextureOf(depth));
        if (s_target && s_targetDepth) s_target->depth = s_targetDepth->tex;
    }

    // Due once the image is bound for reading, run at the draw that uses it: then the game's state is complete and is put back whole.
    Image* s_due = nullptr;
    bool s_onNext = false; // read into the next image; else the HUD's is about to be put on the world's own
    // The game's crosshair inverts what is behind it.
    bool Inverts()
    {
        ID3D11BlendState* state = nullptr;
        float factor[4];
        UINT mask;
        s_context->OMGetBlendState(&state, factor, &mask);
        if (!state) return false;
        D3D11_BLEND_DESC d;
        state->GetDesc(&d), state->Release();
        const D3D11_RENDER_TARGET_BLEND_DESC& b = d.RenderTarget[0];
        return b.BlendEnable && b.SrcBlend == D3D11_BLEND_INV_DEST_COLOR && b.DestBlend == D3D11_BLEND_INV_SRC_COLOR;
    }
    void Drew()
    {
        if (s_due) Run(std::exchange(s_due, nullptr), s_onNext ? Before::NextImage : Before::Hud);
        else if (s_hand && !s_done && s_target && s_target == WorldImage() && Inverts()) Run(s_target, Before::Crosshair);
        if (s_target) s_target->draws++;
        if (s_targetDepth) s_targetDepth->draws++;
    }

    // Textures bound to the pixel shader. Asked for every one, thousands a frame: views seen before in this frame are skipped.
    ID3D11ShaderResourceView* s_seen[256];
    void Reads(UINT count, ID3D11ShaderResourceView* const* views)
    {
        if (s_done || s_due || !views || !s_target) return;
        for (UINT i = 0; i < count; i++)
        {
            ID3D11ShaderResourceView* const view = views[i];
            if (!view) continue;
            ID3D11ShaderResourceView*& seen = s_seen[(reinterpret_cast<uintptr_t>(view) >> 4 ^ reinterpret_cast<uintptr_t>(view) >> 12) & 255];
            if (seen == view) continue;
            ID3D11Texture2D* const tex = TextureOf(view);
            Image* read = nullptr;
            for (int k = 0; k < s_imageCount && tex; k++)
                if (s_images[k].tex == tex) read = &s_images[k];
            if (tex) tex->Release(); // the list holds it
            if (!read) { seen = view; continue; }
            Image* const world = WorldImage();
            if (!world || read == s_target) continue;
            if (read == world) return void((s_due = world, s_onNext = true));
            // The HUD's: as big as the world's, emptied and drawn in this frame.
            D3D11_TEXTURE2D_DESC a, b;
            world->tex->GetDesc(&a), read->tex->GetDesc(&b);
            if (world == s_target && read->cleared && read->draws && a.Width == b.Width && a.Height == b.Height) return void((s_due = world, s_onNext = false));
        }
    }

    void Cleared(ID3D11DepthStencilView* view, UINT flags)
    {
        if (!(flags & D3D11_CLEAR_DEPTH)) return;
        DepthImage* const d = Entry(s_depths, s_depthCount, TextureOf(view));
        if (!d) return;
        // The world's depth, before the hand gets an empty one. Once the world is known only its own counts.
        if (!s_done && d->draws)
        {
            const Image* const world = WorldImage();
            const bool its = world && world->depth == d->tex;
            s_hand |= its;
            if (its && State::blurNeedsDepth && d->draws > s_saved.draws) s_saved.Make(d->tex, d->draws);
        }
        d->draws = 0;
    }

    void Resolved(ID3D11Resource* to, ID3D11Resource* from)
    {
        ID3D11Texture2D *a = nullptr, *b = nullptr;
        to->QueryInterface(IID_PPV_ARGS(&a)), from->QueryInterface(IID_PPV_ARGS(&b));
        const Image* source = nullptr;
        for (int i = 0; i < s_imageCount; i++)
            if (s_images[i].tex == b) source = &s_images[i];
        // A multisampled world: from here on the resolved image is the world's.
        if (source && !s_done && source == WorldImage())
        {
            const Image world = *source;
            if (Image* const made = Entry(s_images, s_imageCount, a)) made->draws = world.draws, made->depth = world.depth, s_world = made->tex;
            a = nullptr;
        }
        Drop(a), Drop(b);
    }

#define HOOK11(name, args, call, before)                    \
    using name##Fn = void(STDMETHODCALLTYPE*) args;         \
    name##Fn o##name = nullptr;                             \
    void STDMETHODCALLTYPE hk##name args                    \
    {                                                       \
        if (Tracking(c)) { before; }                        \
        o##name call;                                       \
    }
    HOOK11(SetTargets, (ID3D11DeviceContext* c, UINT n, ID3D11RenderTargetView* const* r, ID3D11DepthStencilView* d), (c, n, r, d), Bound(n, r, d))
    HOOK11(SetTargetsUav, (ID3D11DeviceContext* c, UINT n, ID3D11RenderTargetView* const* r, ID3D11DepthStencilView* d, UINT s, UINT m, ID3D11UnorderedAccessView* const* u, const UINT* k),
           (c, n, r, d, s, m, u, k), if (n != D3D11_KEEP_RENDER_TARGETS_AND_DEPTH_STENCIL) Bound(n, r, d))
    HOOK11(DrawIndexed, (ID3D11DeviceContext* c, UINT n, UINT s, INT b), (c, n, s, b), Drew())
    HOOK11(Draw, (ID3D11DeviceContext* c, UINT n, UINT s), (c, n, s), Drew())
    HOOK11(DrawIndexedInstanced, (ID3D11DeviceContext* c, UINT n, UINT m, UINT s, INT b, UINT i), (c, n, m, s, b, i), Drew())
    HOOK11(DrawInstanced, (ID3D11DeviceContext* c, UINT n, UINT m, UINT s, UINT i), (c, n, m, s, i), Drew())
    HOOK11(SetTextures, (ID3D11DeviceContext* c, UINT s, UINT n, ID3D11ShaderResourceView* const* v), (c, s, n, v), Reads(n, v))
    HOOK11(ClearDepth, (ID3D11DeviceContext* c, ID3D11DepthStencilView* v, UINT f, FLOAT d, UINT8 s), (c, v, f, d, s), if (v) Cleared(v, f))
    HOOK11(ClearTarget, (ID3D11DeviceContext* c, ID3D11RenderTargetView* v, const FLOAT* k), (c, v, k),
           if (Image* const m = Entry(s_images, s_imageCount, TextureOf(v))) m->cleared = true)
    HOOK11(Resolve, (ID3D11DeviceContext* c, ID3D11Resource* t, UINT a, ID3D11Resource* f, UINT b, DXGI_FORMAT k), (c, t, a, f, b, k), if (t && f) Resolved(t, f))
#undef HOOK11

    void ForgetFrame()
    {
        for (int i = 0; i < s_imageCount; i++) s_images[i].tex->Release();
        for (int i = 0; i < s_depthCount; i++) s_depths[i].tex->Release();
        s_imageCount = s_depthCount = s_reads = 0;
        s_target = nullptr, s_targetDepth = nullptr;
        s_saved.draws = s_live.draws = 0;
        s_done = s_hand = false, s_due = nullptr;
        std::fill(std::begin(s_seen), std::end(s_seen), nullptr);
    }
}

namespace World11
{
    void Install(ID3D11Device* device, ID3D11DeviceContext* context, PassFn pass)
    {
        s_device = device, s_context = context, s_pass = pass;
        void** const vt = *reinterpret_cast<void***>(context); // slots: d3d11.h, ID3D11DeviceContextVtbl
        bool ok = true;
        const auto hook = [&](int slot, void* to, auto& original) {
            ok &= MH_CreateHook(vt[slot], to, reinterpret_cast<void**>(&original)) == MH_OK && MH_EnableHook(vt[slot]) == MH_OK;
        };
        hook(8, &hkSetTextures, oSetTextures);
        hook(12, &hkDrawIndexed, oDrawIndexed);
        hook(13, &hkDraw, oDraw);
        hook(20, &hkDrawIndexedInstanced, oDrawIndexedInstanced);
        hook(21, &hkDrawInstanced, oDrawInstanced);
        hook(33, &hkSetTargets, oSetTargets);
        hook(34, &hkSetTargetsUav, oSetTargetsUav);
        hook(50, &hkClearTarget, oClearTarget);
        hook(53, &hkClearDepth, oClearDepth);
        hook(57, &hkResolve, oResolve);
        Log("world11: calls of the context %s", ok ? "hooked" : "NOT all hooked");
    }

    void EndFrame(bool want)
    {
        if (!s_context) return;
        if (want && s_want)
        {
            // Drawn to again after the pass, several frames in a row: it was read before it was finished.
            const Image* const world = s_done ? WorldImage() : nullptr;
            if (world && s_drawsAtPass >= 0 && world->draws > s_drawsAtPass && s_nth < 4) { if (++s_early == 5) s_early = 0, s_nth++, Log("world11: the world isn't finished there, pass at read %d", s_nth + 1); }
            else s_early = 0;
            if (s_done) s_missed = 0;
            else if (s_without++, ++s_missed == 60)
            {
                if (s_nth) s_nth = s_missed = 0;
                else if (!s_fails) s_fails = true, Log("world11: no place between world and HUD, the finished frame is blurred instead");
            }
        }
        if (!want) s_missed = 0, s_fails = s_told = false;
        ForgetFrame();
        s_want = want;
    }

    void Forget() { ForgetFrame(); }
    bool Fails() { return s_fails || !s_context; }

    ID3D11ShaderResourceView* Depth(ID3D11ShaderResourceView*& hand)
    {
        hand = nullptr;
        const Image* const world = WorldImage();
        if (!world || !world->depth) return nullptr;
        int draws = 0;
        for (int i = 0; i < s_depthCount; i++)
            if (s_depths[i].tex == world->depth) draws = s_depths[i].draws;
        const bool saved = s_saved.draws > 0 && s_saved.of == world->depth;
        const bool live = draws > 0 && s_live.Make(world->depth, draws);
        if (saved) return hand = live ? s_live.srv : nullptr, s_saved.srv;
        return live ? s_live.srv : nullptr;
    }

    void Stats()
    {
        Log("blurstats: D3D11, %d frames with the pass, %d without a place%s", s_passes, s_without, s_fails ? ", the finished frame is blurred" : "");
        s_passes = s_without = 0;
    }

    void Release()
    {
        ForgetFrame();
        s_saved.Clear(), s_live.Clear();
        s_context = nullptr, s_want = false;
    }
}
