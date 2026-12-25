// Skybox renderer (see sky.h). Images become one equirectangular texture (2:1, up to 4096 wide,
// mipmapped); cubemaps (six files, or a 4:3 cross) are converted on the loading thread.
#include "sky.h"
#include "config.h"
#include <d3dcompiler.h>
#include <wincodec.h>
#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstring>
#include <mutex>
#include <thread>

void Log(const char* fmt, ...);

namespace
{
    ID3D11Device* s_device;
    ID3D11DeviceContext* s_context;

    template <class T>
    void SafeRelease(T*& p)
    {
        if (p) p->Release();
        p = nullptr;
    }

    // ---- Images ------------------------------------------------------------------------------
    constexpr int kSectors = 32; // horizon colors around the sky, for the fog

    struct Image
    {
        std::vector<uint8_t> rgba;
        int w = 0, h = 0;
        ImVec4 horizon[kSectors];
    };

    std::wstring Widen(const std::string& s)
    {
        std::wstring w(MultiByteToWideChar(CP_UTF8, 0, s.c_str(), -1, nullptr, 0), L'\0');
        MultiByteToWideChar(CP_UTF8, 0, s.c_str(), -1, w.data(), static_cast<int>(w.size()));
        if (!w.empty() && w.back() == 0) w.pop_back();
        return w;
    }

    // maxW > 0: images wider than that are scaled down while decoding (a 16K panorama never needs
    // its full-size pixels in memory).
    bool DecodeWic(IWICImagingFactory* wic, IWICBitmapDecoder* decoder, Image& out, int maxW = 0)
    {
        IWICBitmapFrameDecode* frame = nullptr;
        IWICBitmapScaler* scaler = nullptr;
        IWICFormatConverter* conv = nullptr;
        UINT w = 0, h = 0;
        IWICBitmapSource* src = nullptr;
        bool ok = decoder && SUCCEEDED(decoder->GetFrame(0, &frame)) && SUCCEEDED(frame->GetSize(&w, &h)) && w > 0 && h > 0 &&
                  w <= 32768 && h <= 32768;
        src = frame;
        if (ok && maxW > 0 && w > static_cast<UINT>(maxW))
        {
            const UINT sw = static_cast<UINT>(maxW), sh = std::max<UINT>(1, static_cast<UINT>(uint64_t(h) * sw / w));
            ok = SUCCEEDED(wic->CreateBitmapScaler(&scaler)) && SUCCEEDED(scaler->Initialize(frame, sw, sh, WICBitmapInterpolationModeFant));
            src = scaler;
        }
        ok = ok && SUCCEEDED(wic->CreateFormatConverter(&conv)) &&
             SUCCEEDED(conv->Initialize(src, GUID_WICPixelFormat32bppRGBA, WICBitmapDitherTypeNone, nullptr, 0, WICBitmapPaletteTypeCustom)) &&
             SUCCEEDED(conv->GetSize(&w, &h)) && w > 0 && h > 0 && w <= 16384 && h <= 16384;
        if (ok)
        {
            out.rgba.resize(static_cast<size_t>(w) * h * 4);
            ok = SUCCEEDED(conv->CopyPixels(nullptr, w * 4, static_cast<UINT>(out.rgba.size()), out.rgba.data()));
            out.w = static_cast<int>(w), out.h = static_cast<int>(h);
        }
        SafeRelease(conv);
        SafeRelease(scaler);
        SafeRelease(frame);
        return ok;
    }

    bool LoadFile(IWICImagingFactory* wic, const std::wstring& path, Image& out, int maxW = 16384)
    {
        IWICBitmapDecoder* decoder = nullptr;
        const bool ok = SUCCEEDED(wic->CreateDecoderFromFilename(path.c_str(), nullptr, GENERIC_READ, WICDecodeMetadataCacheOnDemand, &decoder)) &&
                        DecodeWic(wic, decoder, out, maxW);
        SafeRelease(decoder);
        return ok;
    }

    HMODULE ThisModule()
    {
        HMODULE m = nullptr;
        GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                           reinterpret_cast<LPCWSTR>(&ThisModule), &m);
        return m;
    }

    bool LoadResource(IWICImagingFactory* wic, const char* name, Image& out)
    {
        const HMODULE mod = ThisModule();
        HRSRC res = FindResourceA(mod, name, MAKEINTRESOURCEA(10)); // RT_RCDATA
        HGLOBAL data = res ? ::LoadResource(mod, res) : nullptr;
        const void* bytes = data ? LockResource(data) : nullptr;
        const DWORD size = res ? SizeofResource(mod, res) : 0;
        if (!bytes || !size) return false;
        IWICStream* stream = nullptr;
        IWICBitmapDecoder* decoder = nullptr;
        const bool ok = SUCCEEDED(wic->CreateStream(&stream)) &&
                        SUCCEEDED(stream->InitializeFromMemory(static_cast<BYTE*>(const_cast<void*>(bytes)), size)) &&
                        SUCCEEDED(wic->CreateDecoderFromStream(stream, nullptr, WICDecodeMetadataCacheOnDemand, &decoder)) &&
                        DecodeWic(wic, decoder, out);
        SafeRelease(decoder);
        SafeRelease(stream);
        return ok;
    }

    // Halve (box filter) until at most maxW wide.
    void Shrink(Image& img, int maxW)
    {
        while (img.w > maxW && img.w >= 2 && img.h >= 2)
        {
            const int w = img.w / 2, h = img.h / 2;
            std::vector<uint8_t> out(static_cast<size_t>(w) * h * 4);
            for (int y = 0; y < h; ++y)
                for (int x = 0; x < w; ++x)
                    for (int c = 0; c < 4; ++c)
                    {
                        auto at = [&](int xx, int yy) { return img.rgba[(static_cast<size_t>(yy) * img.w + xx) * 4 + c]; };
                        out[(static_cast<size_t>(y) * w + x) * 4 + c] =
                            static_cast<uint8_t>((at(2 * x, 2 * y) + at(2 * x + 1, 2 * y) + at(2 * x, 2 * y + 1) + at(2 * x + 1, 2 * y + 1) + 2) / 4);
                    }
            img.rgba.swap(out);
            img.w = w, img.h = h;
        }
    }

    // Cube faces: 0 front (-Z), 1 right (+X), 2 back (+Z), 3 left (-X), 4 top (+Y), 5 bottom (-Y),
    // each seen from inside, upright (top/bottom: their lower/upper edge touches the front face).
    bool CubeToEquirect(const Image* faces, Image& out)
    {
        const int n = faces[0].w;
        for (int i = 0; i < 6; ++i)
            if (faces[i].w != n || faces[i].h != n || n <= 0) return false;
        out.w = std::clamp(n * 4, 1024, 4096), out.h = out.w / 2;
        out.rgba.resize(static_cast<size_t>(out.w) * out.h * 4);
        const float pi = 3.14159265f;
        for (int y = 0; y < out.h; ++y)
        {
            const float theta = (y + 0.5f) / out.h * pi; // 0 = straight up
            const float dy = std::cos(theta), r = std::sin(theta);
            for (int x = 0; x < out.w; ++x)
            {
                // Same mapping as the shader: u = atan2(x, -z) / 2pi + 0.5.
                const float phi = ((x + 0.5f) / out.w - 0.5f) * 2.f * pi;
                const float dx = std::sin(phi) * r, dz = -std::cos(phi) * r;
                const float ax = std::fabs(dx), ay = std::fabs(dy), az = std::fabs(dz);
                int f;
                float s, t;
                if (az >= ax && az >= ay) f = dz < 0 ? 0 : 2, s = (dz < 0 ? dx : -dx) / az, t = -dy / az;
                else if (ax >= ay) f = dx > 0 ? 1 : 3, s = (dx > 0 ? dz : -dz) / ax, t = -dy / ax;
                else if (dy > 0) f = 4, s = dx / ay, t = dz / ay;
                else f = 5, s = dx / ay, t = -dz / ay;
                const Image& face = faces[f];
                const float fx = std::clamp((s * 0.5f + 0.5f) * n - 0.5f, 0.f, n - 1.f), fy = std::clamp((t * 0.5f + 0.5f) * n - 0.5f, 0.f, n - 1.f);
                const int x0 = static_cast<int>(fx), y0 = static_cast<int>(fy), x1 = std::min(x0 + 1, n - 1), y1 = std::min(y0 + 1, n - 1);
                const float wx = fx - x0, wy = fy - y0;
                uint8_t* o = &out.rgba[(static_cast<size_t>(y) * out.w + x) * 4];
                for (int c = 0; c < 4; ++c)
                {
                    auto at = [&](int xx, int yy) { return static_cast<float>(face.rgba[(static_cast<size_t>(yy) * n + xx) * 4 + c]); };
                    const float v = (at(x0, y0) * (1 - wx) + at(x1, y0) * wx) * (1 - wy) + (at(x0, y1) * (1 - wx) + at(x1, y1) * wx) * wy;
                    o[c] = static_cast<uint8_t>(std::clamp(v + 0.5f, 0.f, 255.f));
                }
            }
        }
        return true;
    }

    Image Crop(const Image& src, int x0, int y0, int n)
    {
        Image out;
        out.w = out.h = n;
        out.rgba.resize(static_cast<size_t>(n) * n * 4);
        for (int y = 0; y < n; ++y) memcpy(&out.rgba[static_cast<size_t>(y) * n * 4], &src.rgba[((static_cast<size_t>(y0) + y) * src.w + x0) * 4], n * 4);
        return out;
    }

    // Six face files in a folder, by common names.
    bool LoadFaces(IWICImagingFactory* wic, const std::wstring& dir, Image& out)
    {
        static const wchar_t* kNames[6][5] = {
            {L"front", L"panorama_0", L"cubemap_0", L"ft", L"north"}, {L"right", L"panorama_1", L"cubemap_1", L"rt", L"east"},
            {L"back", L"panorama_2", L"cubemap_2", L"bk", L"south"},  {L"left", L"panorama_3", L"cubemap_3", L"lf", L"west"},
            {L"top", L"panorama_4", L"cubemap_4", L"up", L"sky"},     {L"bottom", L"panorama_5", L"cubemap_5", L"dn", L"down"}};
        static const wchar_t* kExt[] = {L".png", L".jpg", L".jpeg", L".bmp"};
        Image faces[6];
        for (int f = 0; f < 6; ++f)
        {
            bool found = false, bedrock = false;
            for (const wchar_t* name : kNames[f])
                for (const wchar_t* ext : kExt)
                    if (!found)
                    {
                        const std::wstring path = dir + L"\\" + name + ext;
                        if (GetFileAttributesW(path.c_str()) != INVALID_FILE_ATTRIBUTES) found = LoadFile(wic, path, faces[f]);
                        bedrock = found && !wcsncmp(name, L"cubemap_", 8);
                    }
            if (!found) return false;
            // Bedrock packs' cubemap_4 / cubemap_5 (top / bottom) are stored upside down relative to the
            // sides (found by matching their edges against the side faces' edges).
            if (bedrock && f >= 4)
                for (int y = 0; y < faces[f].h / 2; ++y)
                    std::swap_ranges(faces[f].rgba.begin() + static_cast<size_t>(y) * faces[f].w * 4,
                                     faces[f].rgba.begin() + static_cast<size_t>(y + 1) * faces[f].w * 4,
                                     faces[f].rgba.begin() + static_cast<size_t>(faces[f].h - 1 - y) * faces[f].w * 4);
            Shrink(faces[f], 1024);
        }
        return CubeToEquirect(faces, out);
    }

    void ComputeHorizon(Image& img)
    {
        const int y0 = static_cast<int>(img.h * 0.44f), y1 = std::max(static_cast<int>(img.h * 0.5f), y0 + 1);
        for (int s = 0; s < kSectors; ++s)
        {
            const int x0 = s * img.w / kSectors, x1 = (s + 1) * img.w / kSectors;
            double sum[3] = {};
            int count = 0;
            for (int y = y0; y < y1; y += 2)
                for (int x = x0; x < x1; x += 2, ++count)
                    for (int c = 0; c < 3; ++c) sum[c] += img.rgba[(static_cast<size_t>(y) * img.w + x) * 4 + c];
            const double k = count ? 1.0 / (255.0 * count) : 0.0;
            img.horizon[s] = {static_cast<float>(sum[0] * k), static_cast<float>(sum[1] * k), static_cast<float>(sum[2] * k), 1.f};
        }
    }

    bool LoadSource(const std::string& key, Image& out)
    {
        IWICImagingFactory* wic = nullptr;
        if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&wic)))) return false;
        bool ok = false;
        if (!key.compare(0, 8, "builtin:")) ok = LoadResource(wic, key.c_str() + 8, out);
        else
        {
            const std::wstring path = Widen(key);
            const DWORD attr = GetFileAttributesW(path.c_str());
            if (attr != INVALID_FILE_ATTRIBUTES && (attr & FILE_ATTRIBUTE_DIRECTORY)) ok = LoadFaces(wic, path, out);
            else if (attr != INVALID_FILE_ATTRIBUTES && LoadFile(wic, path, out))
            {
                ok = true;
                // 4:3 = horizontal cross (row 1: left, front, right, back; top/bottom above/below front).
                if (std::abs(out.w * 3 - out.h * 4) <= 4 && out.w >= 64)
                {
                    const int n = out.w / 4;
                    Image faces[6] = {Crop(out, n, n, n),     Crop(out, 2 * n, n, n), Crop(out, 3 * n, n, n),
                                      Crop(out, 0, n, n),     Crop(out, n, 0, n),     Crop(out, n, 2 * n, n)};
                    for (Image& f : faces) Shrink(f, 1024);
                    ok = CubeToEquirect(faces, out);
                }
            }
        }
        wic->Release();
        if (!ok) return false;
        Shrink(out, 4096);
        ComputeHorizon(out);
        return true;
    }

    // Two slots (day image, night image), each loaded on a worker thread and uploaded on the
    // render thread.
    struct Slot
    {
        std::string want, have;
        ID3D11ShaderResourceView* srv = nullptr;
        ImVec4 horizon[kSectors] = {};
    };
    Slot s_slots[3]; // day, night, marketplace preview
    // The wanted night picture is loaded (not an old one, not still loading).
    bool NightReady() { return s_slots[1].srv && !s_slots[1].want.empty() && s_slots[1].want == s_slots[1].have; }
    bool s_useMarket = false; // Preview(): draw slot 2 as the day image
    std::mutex s_mutex;
    std::thread s_worker;
    std::atomic<bool> s_busy = false;
    int s_pendingSlot = -1;
    std::string s_pendingKey, s_error;
    Image s_pending;
    bool s_pendingOk = false;

    ID3D11ShaderResourceView* Upload(const Image& img)
    {
        D3D11_TEXTURE2D_DESC d{};
        d.Width = static_cast<UINT>(img.w), d.Height = static_cast<UINT>(img.h);
        d.MipLevels = 0, d.ArraySize = 1, d.Format = DXGI_FORMAT_R8G8B8A8_UNORM, d.SampleDesc.Count = 1;
        d.Usage = D3D11_USAGE_DEFAULT, d.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET;
        d.MiscFlags = D3D11_RESOURCE_MISC_GENERATE_MIPS;
        ID3D11Texture2D* tex = nullptr;
        ID3D11ShaderResourceView* srv = nullptr;
        if (FAILED(s_device->CreateTexture2D(&d, nullptr, &tex))) return nullptr;
        s_context->UpdateSubresource(tex, 0, nullptr, img.rgba.data(), static_cast<UINT>(img.w * 4), 0);
        if (SUCCEEDED(s_device->CreateShaderResourceView(tex, nullptr, &srv))) s_context->GenerateMips(srv);
        tex->Release();
        return srv;
    }

    // Render thread: take a finished load, start the next one.
    void PumpLoads()
    {
        if (!s_device) return;
        if (!s_busy && s_worker.joinable()) s_worker.join();
        {
            std::lock_guard lock(s_mutex);
            if (s_pendingSlot >= 0)
            {
                Slot& slot = s_slots[s_pendingSlot];
                if (s_pendingOk && slot.want == s_pendingKey)
                {
                    SafeRelease(slot.srv);
                    slot.srv = Upload(s_pending);
                    memcpy(slot.horizon, s_pending.horizon, sizeof slot.horizon);
                }
                slot.have = s_pendingKey; // also on failure: don't retry every frame
                if (!s_pendingOk) s_error = s_pendingKey;
                s_pending = {};
                s_pendingSlot = -1;
            }
        }
        if (s_busy || s_worker.joinable()) return;
        for (int i = 0; i < 3; ++i)
        {
            Slot& slot = s_slots[i];
            if (slot.want == slot.have) continue;
            if (slot.want.empty())
            {
                SafeRelease(slot.srv);
                slot.have.clear();
                continue;
            }
            s_busy = true;
            const std::string key = slot.want;
            s_worker = std::thread([i, key] {
                const HRESULT co = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
                Image img;
                const bool ok = LoadSource(key, img);
                Log("sky: %s %s (%dx%d)", ok ? "loaded" : "failed to load", key.c_str(), img.w, img.h);
                {
                    std::lock_guard lock(s_mutex);
                    s_pending = std::move(img);
                    s_pendingOk = ok;
                    s_pendingKey = key;
                    s_pendingSlot = i;
                }
                if (SUCCEEDED(co)) CoUninitialize();
                s_busy = false;
            });
            return;
        }
    }

    // ---- Rendering -------------------------------------------------------------------------
    const char* kShader = R"(
        cbuffer Sky : register(b0)
        {
            float4 right, up, back;  // camera axes in world space
            float4 proj;             // 1/P00, 1/P11, viewport x, y
            float4 view;             // viewport w, h, time, rotation
            float4 look;             // style, brightness, saturation, night
            float4 opts;             // night mode, stars, has night image, depth (far plane)
            float4 colA, colB, colC, colD, colE, colF;
            float4 extra;            // blocky: cloud cover, cloud speed
        };
        Texture2D dayTex : register(t0);
        Texture2D nightTex : register(t1);
        TextureCube fieldTex : register(t2); // cached heavy layer (nebula / aurora), see BakeField
        SamplerState smp : register(s0);

        float4 vs(uint id : SV_VertexID) : SV_Position
        {
            float2 p = float2((id << 1) & 2, id & 2);
            return float4(p * float2(2, -2) + float2(-1, 1), opts.w, 1);
        }

        float hash13(float3 p) { p = frac(p * 0.1031); p += dot(p, p.zyx + 31.32); return frac((p.x + p.y) * p.z); }
        float3 hash33(float3 p)
        {
            p = frac(p * float3(0.1031, 0.1030, 0.0973));
            p += dot(p, p.yxz + 33.33);
            return frac((p.xxy + p.yxx) * p.zyx);
        }
        float noise3(float3 p)
        {
            float3 i = floor(p), f = frac(p);
            f = f * f * (3 - 2 * f);
            return lerp(lerp(lerp(hash13(i), hash13(i + float3(1, 0, 0)), f.x), lerp(hash13(i + float3(0, 1, 0)), hash13(i + float3(1, 1, 0)), f.x), f.y),
                        lerp(lerp(hash13(i + float3(0, 0, 1)), hash13(i + float3(1, 0, 1)), f.x), lerp(hash13(i + float3(0, 1, 1)), hash13(i + float3(1, 1, 1)), f.x), f.y), f.z);
        }
        float fbm(float3 p)
        {
            float v = 0, a = 0.5;
            for (int i = 0; i < 5; ++i) { v += a * noise3(p); p = p * 2.03 + 17.1; a *= 0.5; }
            return v;
        }
        float3 hsv(float h, float s, float v) { return v * lerp(1, saturate(abs(frac(h + float3(1, 2.0 / 3, 1.0 / 3)) * 6 - 3) - 1), s); }

        // One layer of stars: a point in some cells of a grid around the sphere.
        float3 starLayer(float3 d, float density, float chance, float time)
        {
            float3 p = d * density, c = floor(p), f = frac(p);
            float h = hash13(c);
            if (h < 1 - chance) return 0;
            float3 o = hash33(c) * 0.5 + 0.25;
            float px = length(fwidth(p)) * 0.9;            // one pixel, in cell units
            float r = max(0.06, px);
            float s = saturate(1 - length(f - o) / r);
            s *= s * (0.55 + 0.45 * sin(time * (0.8 + h * 2.5) + h * 60)); // twinkle
            float3 tint = lerp(float3(0.75, 0.85, 1), float3(1, 0.88, 0.7), frac(h * 13.7));
            return tint * s * (0.4 + 0.6 * frac(h * 7.3));
        }
        float3 stars(float3 d, float amount, float time)
        {
            if (amount <= 0 || d.y < -0.07) return 0; // faded out below the horizon anyway
            float3 s = starLayer(d, 90, 0.05 + 0.10 * amount, time) * 1.3 + starLayer(d, 220, 0.04 + 0.12 * amount, time) * 0.7;
            return s * saturate(d.y * 6 + 0.4);
        }
        // Heavy layers: rendered into the field cubemap a few times a second, not per frame.
        float3 spaceField(float3 d, float time)
        {
            float3 base = lerp(float3(0.035, 0.045, 0.10), float3(0.004, 0.006, 0.018), saturate(d.y * 1.4));
            base = lerp(base, float3(0.01, 0.012, 0.025), saturate(-d.y * 3));
            float n = fbm(d * 2.2 + float3(0, time * 0.004, 0));
            float m = fbm(d * 4.1 + 9.3);
            float3 neb = colC.rgb * smoothstep(0.48, 0.85, n) * 0.55 + colD.rgb * smoothstep(0.52, 0.9, m) * 0.35;
            return base + neb * saturate(d.y * 3 + 0.6);
        }
        float3 auroraField(float3 d, float time)
        {
            float3 col = spaceField(d, time) * 0.8;
            if (d.y <= 0.02) return col;
            float3 acc = 0;
            for (int i = 0; i < 18; ++i)
            {
                float fi = i, height = 1.0 + fi * 0.05;
                float2 p = d.xz * (height / (d.y + 0.08));
                float w = noise3(float3(p * float2(0.35, 0.9) + float2(time * 0.03, 0), time * 0.05 + fi * 0.02));
                float band = pow(saturate(1 - abs(w - 0.5) * 3.2), 5);
                float3 c = lerp(colE.rgb, colF.rgb, fi / 17);
                acc += c * band * exp2(-fi * 0.13);
            }
            acc *= 0.11 * smoothstep(0.02, 0.25, d.y);
            return col + 1 - exp(-acc * 1.6); // soft shoulder: bright bands don't clip to white
        }
        // Per frame: the cached layer plus full-resolution stars.
        float3 field(float3 d) { return fieldTex.SampleLevel(smp, d, 0).rgb; }
        float3 space(float3 d, float time) { return field(d) + stars(d, opts.y, time); }
        float3 aurora(float3 d, float time) { return field(d) + stars(d, opts.y, time) * 0.8; }

        // Field bake: one cube face per draw, camera = the face (right/up/back), no rotation (the cube
        // is stored in the already rotated frame). look.x = 1 space, 2 aurora.
        float4 psField(float4 pos : SV_Position) : SV_Target
        {
            float2 ndc = float2((pos.x - proj.z) / view.x * 2 - 1, 1 - (pos.y - proj.w) / view.y * 2);
            float3 d = normalize(ndc.x * right.xyz + ndc.y * up.xyz - back.xyz);
            return float4(look.x > 1.5 ? auroraField(d, view.z) : spaceField(d, view.z), 1);
        }
        float3 rainbow(float3 d, float u, float time)
        {
            float3 c = hsv(u + time * 0.02, 0.5, 0.95) * lerp(0.55, 1, saturate(d.y * 1.3 + 0.3));
            return c + stars(d, opts.y * 0.5, time) * 0.4;
        }
        float3 gradient(float3 d)
        {
            float t = d.y;
            float3 c = t > 0 ? lerp(colB.rgb, colA.rgb, smoothstep(0, 0.7, t)) : lerp(colB.rgb, colB.rgb * 0.35, smoothstep(0, -0.5, t));
            return c;
        }

        // Blocky: Minecraft-like sky gradient with flat square clouds on a plane above the camera.
        float cloudCell(float2 cell) { return noise3(float3(cell * 0.14, 3.7)) * 0.75 + hash13(float3(cell, 1.3)) * 0.25; }
        float3 blocky(float3 d, float time)
        {
            float3 top = float3(0.47, 0.65, 1.0), hor = float3(0.76, 0.86, 1.0);
            float3 col = d.y >= 0 ? lerp(hor, top, sqrt(saturate(d.y))) : lerp(hor, float3(0.33, 0.42, 0.66), saturate(-d.y * 3));
            if (d.y > 0.015 && extra.x > 0)
            {
                float2 p = d.xz / d.y * 5 + float2(time * 0.04 * extra.y, 0);
                // Four taps a quarter pixel apart: crisp squares without stair-step shimmer.
                float2 w = fwidth(p) * 0.25;
                float cover = 1 - extra.x;
                float m = (step(cover, cloudCell(floor(p + float2(-w.x, -w.y)))) + step(cover, cloudCell(floor(p + float2(w.x, -w.y)))) +
                           step(cover, cloudCell(floor(p + float2(-w.x, w.y)))) + step(cover, cloudCell(floor(p + float2(w.x, w.y))))) * 0.25;
                float fade = saturate((d.y - 0.015) * 7);
                col = lerp(col, float3(0.97, 0.97, 1.0), m * fade * 0.92);
            }
            return col;
        }

        float4 ps(float4 pos : SV_Position) : SV_Target
        {
            float2 ndc = float2((pos.x - proj.z) / view.x * 2 - 1, 1 - (pos.y - proj.w) / view.y * 2);
            float3 c = float3(ndc.x * proj.x, ndc.y * proj.y, -1);
            float3 d = normalize(c.x * right.xyz + c.y * up.xyz + c.z * back.xyz);
            float rs = sin(view.w), rc = cos(view.w);
            d = float3(d.x * rc - d.z * rs, d.y, d.x * rs + d.z * rc);
            float time = view.z;
            float u = atan2(d.x, -d.z) / 6.2831853 + 0.5, v = acos(clamp(d.y, -1, 1)) / 3.1415927;
            // Mip selection without the seam where u wraps.
            float2 uv = float2(u, v), dx = ddx(uv), dy = ddy(uv);
            dx.x -= round(dx.x), dy.x -= round(dy.x);

            int style = (int)look.x;
            float night = look.w;
            int mode = (int)opts.x;
            float3 col;
            // Fully at night with the night image: the day image isn't needed.
            if (style == 0) col = (mode == 1 && opts.z > 0 && night >= 0.999) ? 0 : dayTex.SampleGrad(smp, uv, dx, dy).rgb;
            else if (style == 1) col = gradient(d);
            else if (style == 2) col = space(d, time);
            else if (style == 3) col = aurora(d, time);
            else if (style == 5) col = blocky(d, time);
            else col = rainbow(d, u, time);

            if ((style == 0 || style == 1 || style == 4 || style == 5) && night > 0.001) // daytime: no night work at all
            {
                if (mode == 0) col *= lerp(1, 0.16, night);
                else if (mode == 1 && opts.z > 0) col = lerp(col, nightTex.SampleGrad(smp, uv, dx, dy).rgb, night);
                else if (mode == 2) col = lerp(col, space(d, time), night);
                if (mode == 0) col += stars(d, opts.y, time) * night * 0.8;
            }
            float lum = dot(col, float3(0.299, 0.587, 0.114));
            col = max(lerp(lum.xxx, col, look.z), 0) * look.y;
            return float4(col, 1);
        }
    )";

    ID3D11VertexShader* s_vs;
    ID3D11PixelShader* s_ps;
    ID3D11PixelShader* s_psField;
    ID3D11Buffer* s_cb;
    ID3D11SamplerState* s_sampler;
    ID3D11RasterizerState* s_raster;
    ID3D11DepthStencilState* s_noDepth;
    ID3D11DepthStencilState* s_farDepth[2]; // test against the scene at the far plane: standard (<=), reversed (>=)
    ID3D11BlendState* s_opaque;
    bool s_failed = false;

    struct Constants
    {
        float right[4], up[4], back[4], proj[4], view[4], look[4], opts[4], cols[6][4], extra[4];
    };

    bool CreatePipeline()
    {
        ID3DBlob *vsb = nullptr, *psb = nullptr, *fieldb = nullptr, *err = nullptr;
        const UINT flags = D3DCOMPILE_OPTIMIZATION_LEVEL3;
        if (FAILED(D3DCompile(kShader, strlen(kShader), "sky", nullptr, nullptr, "vs", "vs_4_0", flags, 0, &vsb, &err)) ||
            FAILED(D3DCompile(kShader, strlen(kShader), "sky", nullptr, nullptr, "ps", "ps_4_0", flags, 0, &psb, &err)) ||
            FAILED(D3DCompile(kShader, strlen(kShader), "sky", nullptr, nullptr, "psField", "ps_4_0", flags, 0, &fieldb, &err)))
        {
            Log("sky: shader compile failed: %s", err ? static_cast<const char*>(err->GetBufferPointer()) : "?");
            SafeRelease(err), SafeRelease(vsb), SafeRelease(psb), SafeRelease(fieldb);
            return false;
        }
        s_device->CreateVertexShader(vsb->GetBufferPointer(), vsb->GetBufferSize(), nullptr, &s_vs);
        s_device->CreatePixelShader(psb->GetBufferPointer(), psb->GetBufferSize(), nullptr, &s_ps);
        s_device->CreatePixelShader(fieldb->GetBufferPointer(), fieldb->GetBufferSize(), nullptr, &s_psField);
        SafeRelease(vsb), SafeRelease(psb), SafeRelease(fieldb);

        D3D11_BUFFER_DESC bd{sizeof(Constants), D3D11_USAGE_DYNAMIC, D3D11_BIND_CONSTANT_BUFFER, D3D11_CPU_ACCESS_WRITE};
        s_device->CreateBuffer(&bd, nullptr, &s_cb);
        D3D11_SAMPLER_DESC sd{};
        sd.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR; // the sky has no grazing angles: anisotropic only costs
        sd.AddressU = D3D11_TEXTURE_ADDRESS_WRAP, sd.AddressV = sd.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
        sd.MaxLOD = D3D11_FLOAT32_MAX;
        s_device->CreateSamplerState(&sd, &s_sampler);
        D3D11_RASTERIZER_DESC rd{};
        rd.FillMode = D3D11_FILL_SOLID, rd.CullMode = D3D11_CULL_NONE, rd.DepthClipEnable = FALSE;
        s_device->CreateRasterizerState(&rd, &s_raster);
        D3D11_DEPTH_STENCIL_DESC dd{};
        dd.DepthEnable = FALSE, dd.DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ZERO;
        s_device->CreateDepthStencilState(&dd, &s_noDepth);
        dd.DepthEnable = TRUE;
        dd.DepthFunc = D3D11_COMPARISON_LESS_EQUAL;
        s_device->CreateDepthStencilState(&dd, &s_farDepth[0]);
        dd.DepthFunc = D3D11_COMPARISON_GREATER_EQUAL;
        s_device->CreateDepthStencilState(&dd, &s_farDepth[1]);
        D3D11_BLEND_DESC bl{};
        bl.RenderTarget[0].RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
        s_device->CreateBlendState(&bl, &s_opaque);
        return s_vs && s_ps && s_psField && s_cb && s_sampler && s_raster && s_noDepth && s_farDepth[0] && s_farDepth[1] && s_opaque;
    }

    struct StateBackup
    {
        ID3D11RasterizerState* raster = nullptr;
        ID3D11BlendState* blend = nullptr;
        FLOAT blendFactor[4];
        UINT sampleMask = 0;
        ID3D11DepthStencilState* depth = nullptr;
        UINT stencilRef = 0;
        ID3D11VertexShader* vs = nullptr;
        ID3D11PixelShader* ps = nullptr;
        ID3D11GeometryShader* gs = nullptr;
        ID3D11HullShader* hs = nullptr;
        ID3D11DomainShader* ds = nullptr;
        ID3D11Buffer *vsCb = nullptr, *psCb = nullptr;
        ID3D11ShaderResourceView* srv[3] = {};
        ID3D11SamplerState* sampler = nullptr;
        ID3D11InputLayout* layout = nullptr;
        D3D11_PRIMITIVE_TOPOLOGY topology = D3D11_PRIMITIVE_TOPOLOGY_UNDEFINED;

        void Save(ID3D11DeviceContext* c)
        {
            c->RSGetState(&raster);
            c->OMGetBlendState(&blend, blendFactor, &sampleMask);
            c->OMGetDepthStencilState(&depth, &stencilRef);
            c->VSGetShader(&vs, nullptr, nullptr);
            c->PSGetShader(&ps, nullptr, nullptr);
            c->GSGetShader(&gs, nullptr, nullptr);
            c->HSGetShader(&hs, nullptr, nullptr);
            c->DSGetShader(&ds, nullptr, nullptr);
            c->VSGetConstantBuffers(0, 1, &vsCb);
            c->PSGetConstantBuffers(0, 1, &psCb);
            c->PSGetShaderResources(0, 3, srv);
            c->PSGetSamplers(0, 1, &sampler);
            c->IAGetInputLayout(&layout);
            c->IAGetPrimitiveTopology(&topology);
        }
        void Restore(ID3D11DeviceContext* c)
        {
            c->RSSetState(raster);
            c->OMSetBlendState(blend, blendFactor, sampleMask);
            c->OMSetDepthStencilState(depth, stencilRef);
            c->VSSetShader(vs, nullptr, 0);
            c->PSSetShader(ps, nullptr, 0);
            c->GSSetShader(gs, nullptr, 0);
            c->HSSetShader(hs, nullptr, 0);
            c->DSSetShader(ds, nullptr, 0);
            c->VSSetConstantBuffers(0, 1, &vsCb);
            c->PSSetConstantBuffers(0, 1, &psCb);
            c->PSSetShaderResources(0, 3, srv);
            c->PSSetSamplers(0, 1, &sampler);
            c->IASetInputLayout(layout);
            c->IASetPrimitiveTopology(topology);
            SafeRelease(raster), SafeRelease(blend), SafeRelease(depth), SafeRelease(vs), SafeRelease(ps), SafeRelease(gs);
            SafeRelease(hs), SafeRelease(ds), SafeRelease(vsCb), SafeRelease(psCb), SafeRelease(srv[0]), SafeRelease(srv[1]), SafeRelease(srv[2]);
            SafeRelease(sampler), SafeRelease(layout);
        }
    };

    bool Ready(const Sky::Params& p)
    {
        PumpLoads();
        if (s_failed) return false;
        if (!s_vs && !(s_failed = !CreatePipeline()) && !s_vs) return false;
        if (s_failed) return false;
        return p.style != Sky::kImage || s_slots[s_useMarket ? 2 : 0].srv;
    }

    // Camera basis (world-space right/up/back) + inverse projection scale, then one fullscreen draw
    // into the bound target using the bound viewport.
    // depthMode: -1 = no depth test (preview), 0 = standard depth (far = 1), 1 = reversed (far = 0).
    ID3D11ShaderResourceView* FieldSrv();
    // bake = draw the field layer (psField) into the bound cube face instead of the sky.
    void Render(const Sky::Params& p, const float* r, const float* u, const float* b, float invPx, float invPy, int depthMode,
                bool bake = false)
    {
        D3D11_VIEWPORT vp{};
        UINT vpCount = 1;
        s_context->RSGetViewports(&vpCount, &vp);
        if (!vpCount || vp.Width <= 0.f) return;

        Constants c{};
        memcpy(c.right, r, 12), memcpy(c.up, u, 12), memcpy(c.back, b, 12);
        c.proj[0] = invPx, c.proj[1] = invPy, c.proj[2] = vp.TopLeftX, c.proj[3] = vp.TopLeftY;
        c.view[0] = vp.Width, c.view[1] = vp.Height, c.view[2] = p.time, c.view[3] = p.rotation;
        c.look[0] = static_cast<float>(p.style), c.look[1] = p.brightness, c.look[2] = p.saturation, c.look[3] = p.night;
        const bool hasNight = NightReady();
        // Night picture still loading (or unreadable): darken instead of showing the day picture.
        const int nightMode = p.nightMode == Sky::kNightImage && !hasNight ? Sky::kNightDarken : p.nightMode;
        c.opts[0] = static_cast<float>(nightMode), c.opts[1] = p.stars, c.opts[2] = hasNight ? 1.f : 0.f;
        c.opts[3] = depthMode == 0 ? 1.f : 0.f;
        for (int i = 0; i < 6; ++i) memcpy(c.cols[i], &p.colors[i], 16);
        c.extra[0] = p.clouds, c.extra[1] = p.cloudSpeed;

        StateBackup saved;
        saved.Save(s_context);
        D3D11_MAPPED_SUBRESOURCE map;
        if (SUCCEEDED(s_context->Map(s_cb, 0, D3D11_MAP_WRITE_DISCARD, 0, &map)))
        {
            memcpy(map.pData, &c, sizeof c);
            s_context->Unmap(s_cb, 0);
        }
        ID3D11ShaderResourceView* srvs[3] = {s_slots[s_useMarket ? 2 : 0].srv, s_slots[1].srv, bake ? nullptr : FieldSrv()};
        s_context->IASetInputLayout(nullptr);
        s_context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        s_context->VSSetShader(s_vs, nullptr, 0);
        s_context->PSSetShader(bake ? s_psField : s_ps, nullptr, 0);
        s_context->GSSetShader(nullptr, nullptr, 0);
        s_context->HSSetShader(nullptr, nullptr, 0);
        s_context->DSSetShader(nullptr, nullptr, 0);
        s_context->VSSetConstantBuffers(0, 1, &s_cb);
        s_context->PSSetConstantBuffers(0, 1, &s_cb);
        s_context->PSSetShaderResources(0, 3, srvs);
        s_context->PSSetSamplers(0, 1, &s_sampler);
        s_context->RSSetState(s_raster);
        const float factor[4] = {};
        s_context->OMSetBlendState(s_opaque, factor, 0xFFFFFFFF);
        s_context->OMSetDepthStencilState(depthMode < 0 ? s_noDepth : s_farDepth[depthMode], 0);
        s_context->Draw(3, 0);
        saved.Restore(s_context);
    }

    // ---- Field cache: the expensive, slowly changing layer (nebula, aurora) lives in a small cubemap
    // that is re-rendered a few faces at a time (aurora ~12 full refreshes per second, nebula ~2), so a
    // frame only samples it. Stars stay per pixel at full resolution.
    struct FieldCache
    {
        static constexpr int kSize = 384;
        ID3D11Texture2D* tex = nullptr;
        ID3D11RenderTargetView* rtv[6] = {};
        ID3D11ShaderResourceView* srv = nullptr;
        int kind = 0;          // what the faces hold: 0 nothing, 1 space, 2 aurora
        float key[17] = {};    // kind + colors it was baked with (a change re-bakes everything)
        float lastTime = 0.f, debt = 0.f;
        int nextFace = 0;

        bool Create()
        {
            if (tex) return true;
            D3D11_TEXTURE2D_DESC d{};
            d.Width = d.Height = kSize, d.MipLevels = 1, d.ArraySize = 6, d.Format = DXGI_FORMAT_R11G11B10_FLOAT; // no banding in dark skies
            d.SampleDesc.Count = 1, d.Usage = D3D11_USAGE_DEFAULT, d.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
            d.MiscFlags = D3D11_RESOURCE_MISC_TEXTURECUBE;
            if (FAILED(s_device->CreateTexture2D(&d, nullptr, &tex))) return false;
            for (int f = 0; f < 6; ++f)
            {
                D3D11_RENDER_TARGET_VIEW_DESC rd{};
                rd.Format = d.Format, rd.ViewDimension = D3D11_RTV_DIMENSION_TEXTURE2DARRAY;
                rd.Texture2DArray.FirstArraySlice = f, rd.Texture2DArray.ArraySize = 1;
                s_device->CreateRenderTargetView(tex, &rd, &rtv[f]);
            }
            s_device->CreateShaderResourceView(tex, nullptr, &srv);
            return srv != nullptr;
        }
        void Release()
        {
            for (auto& v : rtv) SafeRelease(v);
            SafeRelease(srv), SafeRelease(tex);
            kind = 0;
        }
    } s_field;

    ID3D11ShaderResourceView* FieldSrv() { return s_field.kind ? s_field.srv : nullptr; }

    int FieldKind(const Sky::Params& p)
    {
        if (p.style == Sky::kSpace) return 1;
        if (p.style == Sky::kAurora) return 2;
        if (p.nightMode == Sky::kNightSpace && p.night > 0.001f) return 1;
        return 0;
    }

    void BakeFace(const Sky::Params& p, int kind, int face)
    {
        // D3D cube faces +X -X +Y -Y +Z -Z: the camera looking out of each.
        static const float kFwd[6][3] = {{1, 0, 0}, {-1, 0, 0}, {0, 1, 0}, {0, -1, 0}, {0, 0, 1}, {0, 0, -1}};
        static const float kUp[6][3] = {{0, 1, 0}, {0, 1, 0}, {0, 0, -1}, {0, 0, 1}, {0, 1, 0}, {0, 1, 0}};
        static const float kRight[6][3] = {{0, 0, -1}, {0, 0, 1}, {1, 0, 0}, {1, 0, 0}, {1, 0, 0}, {-1, 0, 0}};
        const float back[3] = {-kFwd[face][0], -kFwd[face][1], -kFwd[face][2]};
        Sky::Params bp = p;
        bp.style = kind; // psField: 1 space, 2 aurora
        s_context->OMSetRenderTargets(1, &s_field.rtv[face], nullptr);
        const D3D11_VIEWPORT vp{0, 0, float(FieldCache::kSize), float(FieldCache::kSize), 0, 1};
        s_context->RSSetViewports(1, &vp);
        Render(bp, kRight[face], kUp[face], back, 1.f, 1.f, -1, true);
    }

    // Before a sky draw: bring the field cache up to date for these params.
    void UpdateField(const Sky::Params& p)
    {
        const int kind = FieldKind(p);
        if (!kind || !s_field.Create()) return;
        float key[17] = {static_cast<float>(kind)};
        memcpy(key + 1, &p.colors[2], sizeof(float) * 16);
        int faces = 0;
        if (s_field.kind != kind || memcmp(key, s_field.key, sizeof key))
        {
            memcpy(s_field.key, key, sizeof key);
            s_field.kind = kind;
            faces = 6; // new look: all faces now
            s_field.debt = 0.f;
        }
        else
        {
            const float rate = kind == 2 ? 72.f : 12.f; // faces per second
            s_field.debt = std::min(s_field.debt + std::max(p.time - s_field.lastTime, 0.f) * rate, 6.f);
            faces = static_cast<int>(s_field.debt);
            s_field.debt -= faces;
        }
        s_field.lastTime = p.time;
        if (!faces) return;
        ID3D11RenderTargetView* oldRtv = nullptr;
        ID3D11DepthStencilView* oldDsv = nullptr;
        s_context->OMGetRenderTargets(1, &oldRtv, &oldDsv);
        D3D11_VIEWPORT oldVp[D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE];
        UINT oldVpCount = D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE;
        s_context->RSGetViewports(&oldVpCount, oldVp);
        for (int i = 0; i < faces; ++i)
        {
            BakeFace(p, kind, s_field.nextFace);
            s_field.nextFace = (s_field.nextFace + 1) % 6;
        }
        s_context->OMSetRenderTargets(1, &oldRtv, oldDsv);
        s_context->RSSetViewports(oldVpCount, oldVp);
        SafeRelease(oldRtv), SafeRelease(oldDsv);
    }

    // GPU time of the in-world sky pass (timestamp queries, read back a few frames later), logged once
    // a minute while the sky is drawn (Benchmark() for comparable numbers).
    struct GpuTimer
    {
        static constexpr int kFrames = 4;
        ID3D11Query *disjoint[kFrames] = {}, *begin[kFrames] = {}, *end[kFrames] = {};
        bool pending[kFrames] = {};
        int frame = 0;
        double totalMs = 0;
        int samples = 0;
        ULONGLONG lastLog = 0;

        void Begin()
        {
            if (!disjoint[frame])
            {
                D3D11_QUERY_DESC d{D3D11_QUERY_TIMESTAMP_DISJOINT};
                s_device->CreateQuery(&d, &disjoint[frame]);
                d.Query = D3D11_QUERY_TIMESTAMP;
                s_device->CreateQuery(&d, &begin[frame]);
                s_device->CreateQuery(&d, &end[frame]);
            }
            if (!disjoint[frame] || !begin[frame] || !end[frame] || pending[frame]) return;
            s_context->Begin(disjoint[frame]);
            s_context->End(begin[frame]);
        }
        void End(int style)
        {
            if (disjoint[frame] && !pending[frame])
            {
                s_context->End(end[frame]);
                s_context->End(disjoint[frame]);
                pending[frame] = true;
            }
            frame = (frame + 1) % kFrames;
            // Oldest query set: done by now (non-blocking read).
            if (pending[frame])
            {
                D3D11_QUERY_DATA_TIMESTAMP_DISJOINT dj{};
                UINT64 t0 = 0, t1 = 0;
                if (s_context->GetData(disjoint[frame], &dj, sizeof dj, D3D11_ASYNC_GETDATA_DONOTFLUSH) == S_OK &&
                    s_context->GetData(begin[frame], &t0, sizeof t0, D3D11_ASYNC_GETDATA_DONOTFLUSH) == S_OK &&
                    s_context->GetData(end[frame], &t1, sizeof t1, D3D11_ASYNC_GETDATA_DONOTFLUSH) == S_OK)
                {
                    pending[frame] = false;
                    if (!dj.Disjoint && dj.Frequency) totalMs += double(t1 - t0) * 1000.0 / double(dj.Frequency), ++samples;
                }
            }
            if (GetTickCount64() - lastLog > 60000 && samples)
            {
                Log("sky: gpu %.3f ms/frame (style %d, %d samples)", totalMs / samples, style, samples);
                lastLog = GetTickCount64(), totalMs = 0, samples = 0;
            }
        }
        void Release()
        {
            for (int i = 0; i < kFrames; ++i) SafeRelease(disjoint[i]), SafeRelease(begin[i]), SafeRelease(end[i]), pending[i] = false;
        }
    } s_timer;

    // Preview targets (the dock and the marketplace window can both show one in the same frame).
    struct PreviewTarget
    {
        ID3D11Texture2D* tex = nullptr;
        ID3D11RenderTargetView* rtv = nullptr;
        ID3D11ShaderResourceView* srv = nullptr;
        int w = 0, h = 0;
        void Release() { SafeRelease(srv), SafeRelease(rtv), SafeRelease(tex), w = h = 0; }
    } s_targets[2];

    ImVec4 Lerp(const ImVec4& a, const ImVec4& b, float t) { return {a.x + (b.x - a.x) * t, a.y + (b.y - a.y) * t, a.z + (b.z - a.z) * t, 1.f}; }
}

namespace Sky
{
    void Init(ID3D11Device* device, ID3D11DeviceContext* context)
    {
        s_device = device;
        s_context = context;
    }

    void Release()
    {
        if (s_worker.joinable()) s_worker.join();
        for (Slot& s : s_slots) SafeRelease(s.srv), s.have.clear();
        SafeRelease(s_vs), SafeRelease(s_ps), SafeRelease(s_cb), SafeRelease(s_sampler), SafeRelease(s_raster);
        SafeRelease(s_noDepth), SafeRelease(s_farDepth[0]), SafeRelease(s_farDepth[1]), SafeRelease(s_opaque);
        for (PreviewTarget& pt : s_targets) pt.Release();
        s_timer.Release();
        s_field.Release();
        SafeRelease(s_psField);
        s_device = nullptr;
    }

    void SetImages(const std::string& day, const std::string& night)
    {
        s_slots[0].want = day;
        s_slots[1].want = night;
    }
    void Reload()
    {
        for (Slot& s : s_slots) s.have = "";
    }
    bool Loading() { return s_busy || s_slots[0].want != s_slots[0].have || s_slots[1].want != s_slots[1].have; }

    void SetPreviewImage(const std::string& key) { s_slots[2].want = key; }
    bool PreviewImageReady() { return !s_slots[2].want.empty() && s_slots[2].want == s_slots[2].have && s_slots[2].srv; }

    bool DecodeImage(const std::wstring& path, std::vector<uint8_t>& rgba, int& w, int& h, int maxW)
    {
        IWICImagingFactory* wic = nullptr;
        if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&wic)))) return false;
        Image img;
        const bool ok = LoadFile(wic, path, img, maxW);
        wic->Release();
        if (!ok) return false;
        Shrink(img, maxW);
        rgba = std::move(img.rgba), w = img.w, h = img.h;
        return true;
    }

    bool DecodeImageBytes(const std::string& bytes, std::vector<uint8_t>& rgba, int& w, int& h, int maxW)
    {
        IWICImagingFactory* wic = nullptr;
        if (bytes.empty() || FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&wic)))) return false;
        IWICStream* stream = nullptr;
        IWICBitmapDecoder* decoder = nullptr;
        Image img;
        const bool ok = SUCCEEDED(wic->CreateStream(&stream)) &&
                        SUCCEEDED(stream->InitializeFromMemory(reinterpret_cast<BYTE*>(const_cast<char*>(bytes.data())), static_cast<DWORD>(bytes.size()))) &&
                        SUCCEEDED(wic->CreateDecoderFromStream(stream, nullptr, WICDecodeMetadataCacheOnDemand, &decoder)) &&
                        DecodeWic(wic, decoder, img, maxW);
        SafeRelease(decoder);
        SafeRelease(stream);
        wic->Release();
        if (!ok) return false;
        Shrink(img, maxW);
        rgba = std::move(img.rgba), w = img.w, h = img.h;
        return true;
    }

    bool SaveJpeg(const std::wstring& path, const std::vector<uint8_t>& rgba, int w, int h)
    {
        IWICImagingFactory* wic = nullptr;
        if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&wic)))) return false;
        // JPEG has no alpha: pack to 24-bit BGR first.
        std::vector<uint8_t> bgr(static_cast<size_t>(w) * h * 3);
        for (size_t i = 0, n = static_cast<size_t>(w) * h; i < n; ++i)
            bgr[i * 3] = rgba[i * 4 + 2], bgr[i * 3 + 1] = rgba[i * 4 + 1], bgr[i * 3 + 2] = rgba[i * 4];
        IWICStream* stream = nullptr;
        IWICBitmapEncoder* encoder = nullptr;
        IWICBitmapFrameEncode* frame = nullptr;
        IPropertyBag2* props = nullptr;
        WICPixelFormatGUID format = GUID_WICPixelFormat24bppBGR;
        bool ok = SUCCEEDED(wic->CreateStream(&stream)) && SUCCEEDED(stream->InitializeFromFilename(path.c_str(), GENERIC_WRITE)) &&
                  SUCCEEDED(wic->CreateEncoder(GUID_ContainerFormatJpeg, nullptr, &encoder)) &&
                  SUCCEEDED(encoder->Initialize(stream, WICBitmapEncoderNoCache)) && SUCCEEDED(encoder->CreateNewFrame(&frame, &props));
        if (ok && props)
        {
            PROPBAG2 opt{};
            opt.pstrName = const_cast<LPOLESTR>(L"ImageQuality");
            VARIANT v{}; // = VariantInit (no oleaut32 needed)
            v.vt = VT_R4, v.fltVal = 0.92f;
            props->Write(1, &opt, &v);
        }
        ok = ok && SUCCEEDED(frame->Initialize(props)) && SUCCEEDED(frame->SetSize(w, h)) && SUCCEEDED(frame->SetPixelFormat(&format)) &&
             IsEqualGUID(format, GUID_WICPixelFormat24bppBGR) &&
             SUCCEEDED(frame->WritePixels(h, w * 3, static_cast<UINT>(bgr.size()), bgr.data())) && SUCCEEDED(frame->Commit()) &&
             SUCCEEDED(encoder->Commit());
        SafeRelease(props), SafeRelease(frame), SafeRelease(encoder), SafeRelease(stream);
        wic->Release();
        if (!ok) DeleteFileW(path.c_str());
        return ok;
    }
    const char* LoadError() { return s_error.c_str(); }

    ImVec4 HorizonColor(const Params& p, float yaw)
    {
        const float pi = 3.14159265f;
        float u = (yaw + p.rotation) / (2.f * pi) + 0.5f;
        u -= std::floor(u);
        auto sector = [&](const Slot& s) {
            const float f = u * kSectors - 0.5f;
            const int i0 = (static_cast<int>(std::floor(f)) % kSectors + kSectors) % kSectors, i1 = (i0 + 1) % kSectors;
            return Lerp(s.horizon[i0], s.horizon[i1], f - std::floor(f));
        };
        const ImVec4 space = {0.035f, 0.045f, 0.10f, 1.f};
        ImVec4 c;
        switch (p.style)
        {
        case kImage: c = sector(s_slots[0]); break;
        case kGradient: c = p.colors[1]; break;
        case kBlocky: c = {0.76f, 0.86f, 1.f, 1.f}; break;
        case kSpace:
        case kAurora: c = space; break;
        default:
        {
            float r, g, b;
            ImGui::ColorConvertHSVtoRGB(u + p.time * 0.02f - std::floor(u + p.time * 0.02f), 0.5f, 0.95f * 0.6f, r, g, b);
            c = {r, g, b, 1.f};
        }
        }
        if (p.style == kImage || p.style == kGradient || p.style == kRainbow || p.style == kBlocky)
        {
            if (p.nightMode == kNightDarken || (p.nightMode == kNightImage && !NightReady()))
                c = Lerp(c, {c.x * 0.16f, c.y * 0.16f, c.z * 0.16f, 1}, p.night);
            else if (p.nightMode == kNightImage) c = Lerp(c, sector(s_slots[1]), p.night);
            else if (p.nightMode == kNightSpace) c = Lerp(c, space, p.night);
        }
        const float lum = c.x * 0.299f + c.y * 0.587f + c.z * 0.114f;
        c = Lerp({lum, lum, lum, 1}, c, p.saturation);
        return {std::max(c.x * p.brightness, 0.f), std::max(c.y * p.brightness, 0.f), std::max(c.z * p.brightness, 0.f), 1.f};
    }

    bool Draw(const Params& p, const float* v, const float* proj)
    {
        if (!s_device || !Ready(p) || std::fabs(proj[0]) < 1e-6f || std::fabs(proj[5]) < 1e-6f) return false;
        // Rows of the view rotation = the camera's axes in world space.
        const float r[3] = {v[0], v[4], v[8]}, u[3] = {v[1], v[5], v[9]}, b[3] = {v[2], v[6], v[10]};
        // The game draws the sky after the opaque terrain: only fill pixels still at the cleared far
        // depth. Far-plane depth of the projection = -P[2][2] (about 1 standard, 0 reversed).
        static bool logged = false;
        if (!logged) logged = true, Log("sky: proj P22=%.4f P32=%.4f P23=%.4f", proj[10], proj[14], proj[11]);
        s_timer.Begin();
        UpdateField(p);
        Render(p, r, u, b, 1.f / proj[0], 1.f / proj[5], -proj[10] > 0.5f ? 0 : 1);
        s_timer.End(p.style);
        return true;
    }

    ImTextureID Preview(const Params& in, int w, int h, float yawDeg, float pitchDeg, int target)
    {
        PreviewTarget& pt = s_targets[std::clamp(target, 0, 1)];
        Params p = in;
        s_useMarket = !s_slots[2].want.empty(); // a marketplace sky being previewed replaces the day image
        if (s_useMarket) p.style = kImage;
        struct Reset { ~Reset() { s_useMarket = false; } } reset;
        if (!s_device || !Ready(p) || w <= 0 || h <= 0) return 0;
        if (w != pt.w || h != pt.h || !pt.rtv)
        {
            pt.Release();
            D3D11_TEXTURE2D_DESC d{};
            d.Width = static_cast<UINT>(w), d.Height = static_cast<UINT>(h), d.MipLevels = 1, d.ArraySize = 1;
            d.Format = DXGI_FORMAT_R8G8B8A8_UNORM, d.SampleDesc.Count = 1, d.Usage = D3D11_USAGE_DEFAULT;
            d.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
            if (FAILED(s_device->CreateTexture2D(&d, nullptr, &pt.tex)) || FAILED(s_device->CreateRenderTargetView(pt.tex, nullptr, &pt.rtv)) ||
                FAILED(s_device->CreateShaderResourceView(pt.tex, nullptr, &pt.srv)))
                return pt.Release(), ImTextureID{};
            pt.w = w, pt.h = h;
        }
        ID3D11RenderTargetView* oldRtv = nullptr;
        ID3D11DepthStencilView* oldDsv = nullptr;
        s_context->OMGetRenderTargets(1, &oldRtv, &oldDsv);
        D3D11_VIEWPORT oldVp[D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE];
        UINT oldVpCount = D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE;
        s_context->RSGetViewports(&oldVpCount, oldVp);

        s_context->OMSetRenderTargets(1, &pt.rtv, nullptr);
        const D3D11_VIEWPORT vp{0, 0, static_cast<float>(w), static_cast<float>(h), 0, 1};
        s_context->RSSetViewports(1, &vp);
        // Camera looking along yaw (0 = -Z) and pitch (up positive), 75 degree vertical FOV.
        const float y = yawDeg * 3.14159265f / 180.f, pitch = pitchDeg * 3.14159265f / 180.f;
        const float fwd[3] = {std::sin(y) * std::cos(pitch), std::sin(pitch), -std::cos(y) * std::cos(pitch)};
        const float right[3] = {std::cos(y), 0.f, std::sin(y)};
        const float up[3] = {right[1] * fwd[2] - right[2] * fwd[1], right[2] * fwd[0] - right[0] * fwd[2], right[0] * fwd[1] - right[1] * fwd[0]};
        const float back[3] = {-fwd[0], -fwd[1], -fwd[2]};
        const float t = std::tan(37.5f * 3.14159265f / 180.f);
        UpdateField(p);
        Render(p, right, up, back, t * w / h, t, -1);

        s_context->OMSetRenderTargets(1, &oldRtv, oldDsv);
        s_context->RSSetViewports(oldVpCount, oldVp);
        SafeRelease(oldRtv), SafeRelease(oldDsv);
        return static_cast<ImTextureID>(reinterpret_cast<intptr_t>(pt.srv));
    }

    void Benchmark()
    {
        if (!s_device) return;
        const int w = 1920, h = 1000;
        D3D11_TEXTURE2D_DESC d{};
        d.Width = w, d.Height = h, d.MipLevels = 1, d.ArraySize = 1, d.Format = DXGI_FORMAT_R8G8B8A8_UNORM, d.SampleDesc.Count = 1;
        d.Usage = D3D11_USAGE_DEFAULT, d.BindFlags = D3D11_BIND_RENDER_TARGET;
        ID3D11Texture2D* tex = nullptr;
        ID3D11RenderTargetView* rtv = nullptr;
        if (FAILED(s_device->CreateTexture2D(&d, nullptr, &tex)) || FAILED(s_device->CreateRenderTargetView(tex, nullptr, &rtv))) return SafeRelease(tex);
        ID3D11RenderTargetView* oldRtv = nullptr;
        ID3D11DepthStencilView* oldDsv = nullptr;
        s_context->OMGetRenderTargets(1, &oldRtv, &oldDsv);
        D3D11_VIEWPORT oldVp[D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE];
        UINT oldVpCount = D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE;
        s_context->RSGetViewports(&oldVpCount, oldVp);
        s_context->OMSetRenderTargets(1, &rtv, nullptr);
        const D3D11_VIEWPORT vp{0, 0, float(w), float(h), 0, 1};
        s_context->RSSetViewports(1, &vp);
        const float right[3] = {1, 0, 0}, up[3] = {0, 0.94f, 0.34f}, back[3] = {0, -0.34f, 0.94f}; // looking slightly up
        D3D11_QUERY_DESC qd{D3D11_QUERY_TIMESTAMP_DISJOINT};
        ID3D11Query *dj = nullptr, *t0 = nullptr, *t1 = nullptr;
        s_device->CreateQuery(&qd, &dj);
        qd.Query = D3D11_QUERY_TIMESTAMP;
        s_device->CreateQuery(&qd, &t0), s_device->CreateQuery(&qd, &t1);
        const char* names[] = {"image", "gradient", "space", "aurora", "rainbow", "image+night space"};
        for (int s = 0; s < 6 && dj && t0 && t1; ++s)
        {
            Params p;
            p.style = s == 5 ? kImage : s, p.night = s == 5 ? 0.5f : 0.f, p.nightMode = s == 5 ? kNightSpace : kNightDarken, p.time = 12.f;
            for (ImVec4& c : p.colors) c = {0.5f, 0.4f, 0.8f, 1};
            if (!Ready(p)) { Log("sky bench: %s not ready", names[s]); continue; }
            constexpr int kRuns = 20;
            s_field.kind = 0;
            UpdateField(p); // the full bake happens once per look change: not timed
            s_context->OMSetRenderTargets(1, &rtv, nullptr);
            s_context->RSSetViewports(1, &vp);
            s_context->Begin(dj);
            s_context->End(t0);
            for (int i = 0; i < kRuns; ++i) // as in game at 60 FPS: a few cube faces refresh per frame
            {
                p.time += 1.f / 60.f;
                UpdateField(p);
                Render(p, right, up, back, 1.4f * w / h, 1.4f, -1);
            }
            s_context->End(t1);
            s_context->End(dj);
            D3D11_QUERY_DATA_TIMESTAMP_DISJOINT data{};
            UINT64 a = 0, b = 0;
            while (s_context->GetData(dj, &data, sizeof data, 0) != S_OK) Sleep(1);
            while (s_context->GetData(t0, &a, sizeof a, 0) != S_OK) Sleep(1);
            while (s_context->GetData(t1, &b, sizeof b, 0) != S_OK) Sleep(1);
            Log("sky bench: %-18s %.3f ms per full-screen draw (%dx%d)%s", names[s], double(b - a) * 1000.0 / double(data.Frequency) / kRuns, w, h,
                data.Disjoint ? " (disjoint)" : "");
        }
        SafeRelease(dj), SafeRelease(t0), SafeRelease(t1);
        s_context->OMSetRenderTargets(1, &oldRtv, oldDsv);
        s_context->RSSetViewports(oldVpCount, oldVp);
        SafeRelease(oldRtv), SafeRelease(oldDsv), SafeRelease(rtv), SafeRelease(tex);
    }

    std::wstring Folder()
    {
        std::wstring dir = Config::Directory() + L"skyboxes";
        CreateDirectoryW(dir.c_str(), nullptr);
        return dir + L"\\";
    }

    std::vector<std::string> ListCustom()
    {
        std::vector<std::string> out;
        const std::wstring dir = Folder();
        WIN32_FIND_DATAW fd;
        HANDLE h = FindFirstFileW((dir + L"*").c_str(), &fd);
        if (h == INVALID_HANDLE_VALUE) return out;
        do
        {
            const std::wstring name = fd.cFileName;
            if (name == L"." || name == L".." || (fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT)) continue;
            bool ok = (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
            if (!ok)
            {
                const size_t dot = name.find_last_of(L'.');
                std::wstring ext = dot == std::wstring::npos ? L"" : name.substr(dot);
                for (wchar_t& c : ext) c = static_cast<wchar_t>(towlower(c));
                ok = ext == L".png" || ext == L".jpg" || ext == L".jpeg" || ext == L".bmp";
            }
            if (!ok) continue;
            std::string utf8(WideCharToMultiByte(CP_UTF8, 0, name.c_str(), -1, nullptr, 0, nullptr, nullptr), '\0');
            WideCharToMultiByte(CP_UTF8, 0, name.c_str(), -1, utf8.data(), static_cast<int>(utf8.size()), nullptr, nullptr);
            if (!utf8.empty() && utf8.back() == 0) utf8.pop_back();
            out.push_back(utf8);
        } while (FindNextFileW(h, &fd));
        FindClose(h);
        std::sort(out.begin(), out.end());
        return out;
    }
}
