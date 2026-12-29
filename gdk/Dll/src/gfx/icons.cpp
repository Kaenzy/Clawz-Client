#include "icons.h"
#include "menu.h"
#include <windows.h>
#include <wincodec.h>
#include <algorithm>
#include <cstdio>
#include <string>
#include <unordered_map>
#include <vector>

namespace
{
    ID3D11Device* s_device;
    ID3D11DeviceContext* s_context;
    ID3D11SamplerState* s_point;
    IWICImagingFactory* s_wic;
    std::unordered_map<std::string, ID3D11ShaderResourceView*> s_cache; // nullptr = not available
    std::wstring s_folder;

    // <exe dir>\data\resource_packs\ (trailing backslash)
    const std::wstring& Packs()
    {
        if (!s_folder.empty()) return s_folder;
        wchar_t exe[MAX_PATH];
        GetModuleFileNameW(nullptr, exe, MAX_PATH);
        std::wstring dir = exe;
        dir.resize(dir.find_last_of(L'\\') + 1);
        s_folder = dir + L"data\\resource_packs\\";
        return s_folder;
    }

    bool ReadFile(const std::wstring& path, std::vector<uint8_t>& out)
    {
        FILE* f = nullptr;
        if (_wfopen_s(&f, path.c_str(), L"rb") || !f) return false;
        fseek(f, 0, SEEK_END);
        const long size = ftell(f);
        fseek(f, 0, SEEK_SET);
        out.resize(size > 0 ? size : 0);
        const bool ok = size > 0 && fread(out.data(), 1, out.size(), f) == out.size();
        fclose(f);
        return ok;
    }

    // 1.26 packs most vanilla textures into <pack>\__brarchive\<folder>.brarchive: header (magic u64,
    // count u32, version u32), count entries of 256 bytes (name length u8 + name, data offset u32 +0xF8,
    // size u32 +0xFC), then the files' bytes (plain PNG / TGA) from 16 + count * 256.
    struct Archive
    {
        std::wstring path;
        size_t base = 0;
        std::unordered_map<std::string, std::pair<uint32_t, uint32_t>> files; // name -> offset, size
    };
    std::unordered_map<std::wstring, Archive> s_archives;

    const Archive& OpenArchive(const std::wstring& path)
    {
        auto it = s_archives.find(path);
        if (it != s_archives.end()) return it->second;
        Archive& a = s_archives[path];
        a.path = path;
        FILE* f = nullptr;
        if (_wfopen_s(&f, path.c_str(), L"rb") || !f) return a;
        uint8_t hdr[16];
        uint32_t count = 0;
        if (fread(hdr, 1, 16, f) == 16 && (memcpy(&count, hdr + 8, 4), count < 100000))
        {
            std::vector<uint8_t> entries(size_t(count) * 256);
            if (fread(entries.data(), 1, entries.size(), f) == entries.size())
            {
                a.base = 16 + entries.size();
                for (uint32_t i = 0; i < count; ++i)
                {
                    const uint8_t* e = &entries[size_t(i) * 256];
                    uint32_t off = 0, size = 0;
                    memcpy(&off, e + 0xF8, 4), memcpy(&size, e + 0xFC, 4);
                    a.files[std::string(reinterpret_cast<const char*>(e + 1), (std::min)(int(e[0]), 247))] = {off, size};
                }
            }
        }
        fclose(f);
        return a;
    }

    // A file of a resource pack: loose, else from its folder's archive.
    bool ReadPackFile(const std::wstring& path, std::vector<uint8_t>& out)
    {
        if (ReadFile(path, out)) return true;
        // <...>\resource_packs\<pack>\<dir>\<name> -> <...>\resource_packs\<pack>\__brarchive\<dir>.brarchive, entry <name>
        const size_t rp = path.find(L"\\resource_packs\\");
        if (rp == std::wstring::npos) return false;
        const size_t packEnd = path.find(L'\\', rp + 16);
        const size_t slash = path.find_last_of(L'\\');
        if (packEnd == std::wstring::npos || slash <= packEnd) return false;
        const std::wstring archive = path.substr(0, packEnd) + L"\\__brarchive" + path.substr(packEnd, slash - packEnd) + L".brarchive";
        const Archive& a = OpenArchive(archive);
        const std::wstring wname = path.substr(slash + 1);
        const auto it = a.files.find(std::string(wname.begin(), wname.end()));
        if (it == a.files.end() || !it->second.second) return false;
        FILE* f = nullptr;
        if (_wfopen_s(&f, a.path.c_str(), L"rb") || !f) return false;
        out.resize(it->second.second);
        const bool ok = !_fseeki64(f, int64_t(a.base) + it->second.first, SEEK_SET) && fread(out.data(), 1, out.size(), f) == out.size();
        fclose(f);
        return ok;
    }

    bool Wic()
    {
        if (s_wic) return true;
        CoInitializeEx(nullptr, COINIT_MULTITHREADED); // harmless if the thread already has COM
        return SUCCEEDED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&s_wic)));
    }

    // fit = 0: only images up to 256 px; otherwise larger images are scaled down to fit that size.
    bool LoadPng(const std::wstring& path, std::vector<uint8_t>& rgba, UINT& w, UINT& h, UINT fit = 0)
    {
        std::vector<uint8_t> bytes;
        if (!ReadPackFile(path, bytes)) return false;
        if (!Wic()) return false;
        IWICStream* stream = nullptr;
        IWICBitmapDecoder* decoder = nullptr;
        IWICBitmapFrameDecode* frame = nullptr;
        IWICBitmapScaler* scaler = nullptr;
        IWICFormatConverter* conv = nullptr;
        bool ok = SUCCEEDED(s_wic->CreateStream(&stream)) && SUCCEEDED(stream->InitializeFromMemory(bytes.data(), static_cast<DWORD>(bytes.size()))) &&
                  SUCCEEDED(s_wic->CreateDecoderFromStream(stream, nullptr, WICDecodeMetadataCacheOnDemand, &decoder)) &&
                  SUCCEEDED(decoder->GetFrame(0, &frame)) && SUCCEEDED(frame->GetSize(&w, &h)) && w && h;
        IWICBitmapSource* source = frame;
        if (ok && fit && (w > fit || h > fit))
        {
            const UINT nw = (std::max)(1u, w >= h ? fit : w * fit / h), nh = (std::max)(1u, h >= w ? fit : h * fit / w);
            ok = SUCCEEDED(s_wic->CreateBitmapScaler(&scaler)) && SUCCEEDED(scaler->Initialize(frame, nw, nh, WICBitmapInterpolationModeFant));
            source = scaler;
        }
        ok = ok && SUCCEEDED(s_wic->CreateFormatConverter(&conv)) &&
             SUCCEEDED(conv->Initialize(source, GUID_WICPixelFormat32bppRGBA, WICBitmapDitherTypeNone, nullptr, 0, WICBitmapPaletteTypeCustom)) &&
             SUCCEEDED(conv->GetSize(&w, &h)) && w && h && w <= (std::max)(fit, 256u) && h <= (std::max)(fit, 256u);
        if (ok)
        {
            rgba.resize(size_t(w) * h * 4);
            ok = SUCCEEDED(conv->CopyPixels(nullptr, w * 4, static_cast<UINT>(rgba.size()), rgba.data()));
        }
        if (conv) conv->Release();
        if (scaler) scaler->Release();
        if (frame) frame->Release();
        if (decoder) decoder->Release();
        if (stream) stream->Release();
        return ok;
    }

    // Uncompressed 24/32-bit TGA (the leather armor icons).
    bool LoadTga(const std::wstring& path, std::vector<uint8_t>& rgba, UINT& w, UINT& h)
    {
        std::vector<uint8_t> file;
        if (!ReadPackFile(path, file) || file.size() < 18) return false;
        const uint8_t* hdr = file.data();
        if (hdr[2] != 2 || (hdr[16] != 32 && hdr[16] != 24)) return false;
        w = hdr[12] | hdr[13] << 8;
        h = hdr[14] | hdr[15] << 8;
        const int bpp = hdr[16] / 8;
        const bool topDown = (hdr[17] & 0x20) != 0;
        const size_t start = 18 + hdr[0];
        if (!w || !h || w > 256 || h > 256 || file.size() < start + size_t(w) * h * bpp) return false;
        const uint8_t* raw = hdr + start;
        rgba.resize(size_t(w) * h * 4);
        for (UINT y = 0; y < h; ++y)
            for (UINT x = 0; x < w; ++x)
            {
                const uint8_t* s = &raw[(size_t(topDown ? y : h - 1 - y) * w + x) * bpp];
                uint8_t* d = &rgba[(size_t(y) * w + x) * 4];
                d[0] = s[2], d[1] = s[1], d[2] = s[0], d[3] = bpp == 4 ? s[3] : 255; // BGR(A) -> RGBA
            }
        return true;
    }

    ID3D11ShaderResourceView* Upload(const std::vector<uint8_t>& rgba, UINT w, UINT h)
    {
        D3D11_TEXTURE2D_DESC td = {};
        td.Width = w;
        td.Height = h;
        td.MipLevels = td.ArraySize = 1;
        td.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        td.SampleDesc.Count = 1;
        td.Usage = D3D11_USAGE_IMMUTABLE;
        td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        D3D11_SUBRESOURCE_DATA data = {rgba.data(), w * 4, 0};
        ID3D11Texture2D* tex = nullptr;
        ID3D11ShaderResourceView* srv = nullptr;
        if (SUCCEEDED(s_device->CreateTexture2D(&td, &data, &tex))) s_device->CreateShaderResourceView(tex, nullptr, &srv);
        if (tex) tex->Release();
        return srv;
    }

    ImTextureID Id(ID3D11ShaderResourceView* srv) { return static_cast<ImTextureID>(reinterpret_cast<intptr_t>(srv)); }

    // Cached by key; nullptr cached too (missing files are looked up once).
    ImTextureID Load(const char* key, const std::wstring& pathNoExt, UINT fit = 0)
    {
        auto it = s_cache.find(key);
        if (it != s_cache.end()) return Id(it->second);
        std::vector<uint8_t> rgba;
        UINT w = 0, h = 0;
        ID3D11ShaderResourceView* srv = nullptr;
        if (LoadPng(pathNoExt + L".png", rgba, w, h, fit) || LoadTga(pathNoExt + L".tga", rgba, w, h)) srv = Upload(rgba, w, h);
        if (!srv) Log("icons: no texture for \"%s\"", key);
        s_cache[key] = srv;
        return Id(srv);
    }

    void SetPointSampler(const ImDrawList*, const ImDrawCmd*)
    {
        if (s_context && s_point) s_context->PSSetSamplers(0, 1, &s_point);
    }
}

namespace Icons
{
    void Init(ID3D11Device* device, ID3D11DeviceContext* context)
    {
        s_device = device;
        s_context = context;
        D3D11_SAMPLER_DESC sd = {};
        sd.Filter = D3D11_FILTER_MIN_MAG_MIP_POINT;
        sd.AddressU = sd.AddressV = sd.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
        sd.MaxLOD = D3D11_FLOAT32_MAX;
        device->CreateSamplerState(&sd, &s_point);
    }

    void Release()
    {
        for (auto& [name, srv] : s_cache)
            if (srv) srv->Release();
        s_cache.clear();
        if (s_point) s_point->Release(), s_point = nullptr;
        if (s_wic) s_wic->Release(), s_wic = nullptr;
        s_archives.clear();
        s_device = nullptr;
        s_context = nullptr;
    }

    ImTextureID Item(const char* name)
    {
        if (!s_device || !name || !*name) return Id(nullptr);
        return Load(name, Packs() + L"vanilla\\textures\\items\\" + std::wstring(name, name + strlen(name)));
    }

    ImTextureID Texture(const char* path)
    {
        if (!s_device || !path || !*path) return Id(nullptr);
        std::wstring file(path, path + strlen(path));
        for (wchar_t& c : file)
            if (c == L'/') c = L'\\';
        return Load(path, Packs() + file);
    }

    ImTextureID PackImage(const char* path, std::vector<uint8_t>& rgba, unsigned& w, unsigned& h)
    {
        if (!s_device || !path || !*path) return Id(nullptr);
        std::wstring file(path, path + strlen(path));
        for (wchar_t& c : file)
            if (c == L'/') c = L'\\';
        UINT uw = 0, uh = 0;
        if (!LoadPng(Packs() + file + L".png", rgba, uw, uh, 512)) return Id(nullptr);
        w = uw, h = uh;
        auto it = s_cache.find(path);
        if (it != s_cache.end() && it->second) return Id(it->second);
        ID3D11ShaderResourceView* srv = Upload(rgba, uw, uh);
        s_cache[path] = srv;
        return Id(srv);
    }

    ImTextureID File(const char* key, const std::wstring& pathNoExt)
    {
        if (!s_device || !key || !*key) return Id(nullptr);
        return Load(key, pathNoExt, 128);
    }

    ImTextureID FromPixels(const char* key, const uint8_t* rgba, unsigned w, unsigned h)
    {
        if (!s_device) return Id(nullptr);
        auto it = s_cache.find(key);
        if (it != s_cache.end() && it->second) it->second->Release();
        ID3D11ShaderResourceView* srv = Upload(std::vector<uint8_t>(rgba, rgba + size_t(w) * h * 4), w, h);
        s_cache[key] = srv;
        return Id(srv);
    }

    bool SavePng(const std::wstring& path, const uint8_t* rgba, unsigned w, unsigned h)
    {
        if (!Wic()) return false;
        std::vector<uint8_t> bgra(rgba, rgba + size_t(w) * h * 4); // PNG files are written from BGRA
        for (size_t i = 0; i < bgra.size(); i += 4) std::swap(bgra[i], bgra[i + 2]);
        IWICStream* stream = nullptr;
        IWICBitmapEncoder* encoder = nullptr;
        IWICBitmapFrameEncode* frame = nullptr;
        WICPixelFormatGUID format = GUID_WICPixelFormat32bppBGRA;
        const bool ok = SUCCEEDED(s_wic->CreateStream(&stream)) && SUCCEEDED(stream->InitializeFromFilename(path.c_str(), GENERIC_WRITE)) &&
                        SUCCEEDED(s_wic->CreateEncoder(GUID_ContainerFormatPng, nullptr, &encoder)) &&
                        SUCCEEDED(encoder->Initialize(stream, WICBitmapEncoderNoCache)) && SUCCEEDED(encoder->CreateNewFrame(&frame, nullptr)) &&
                        SUCCEEDED(frame->Initialize(nullptr)) && SUCCEEDED(frame->SetSize(w, h)) && SUCCEEDED(frame->SetPixelFormat(&format)) &&
                        format == GUID_WICPixelFormat32bppBGRA && SUCCEEDED(frame->WritePixels(h, w * 4, static_cast<UINT>(bgra.size()), bgra.data())) &&
                        SUCCEEDED(frame->Commit()) && SUCCEEDED(encoder->Commit());
        if (frame) frame->Release();
        if (encoder) encoder->Release();
        if (stream) stream->Release();
        return ok;
    }

    void Forget(const char* key)
    {
        auto it = s_cache.find(key);
        if (it == s_cache.end()) return;
        if (it->second) it->second->Release();
        s_cache.erase(it);
    }

    void PixelArt(ImDrawList* dl) { dl->AddCallback(&SetPointSampler, nullptr); }
    void Smooth(ImDrawList* dl) { dl->AddCallback(ImDrawCallback_ResetRenderState, nullptr); }
}
