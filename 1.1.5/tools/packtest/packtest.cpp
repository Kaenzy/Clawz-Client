// Offline check of the shader pack loader (Dll\src\shaderpack): translates every program of a pack's world
// folder GLSL -> SPIR-V -> HLSL -> DXBC and reports which ones fail.
// usage: packtest <pack folder or .zip> [world0] [program filter] [-dump <dir>]
//        packtest <pack> -gpu <out.bmp> [worldTime]   (renders a synthetic frame through PackRuntime)
#include "packsource.h"
#include "packcompile.h"
#include "packconfig.h"
#include <windows.h>
#include <cstdio>
#include <fstream>
#include <exception>

int GpuTest(const std::wstring& pack, const std::wstring& out, int worldTime, int passes, int view);

int wmain(int argc, wchar_t** argv)
{
    setvbuf(stdout, nullptr, _IONBF, 0); // crashes keep what was printed
    std::set_terminate([] {
        try { if (auto e = std::current_exception()) std::rethrow_exception(e); }
        catch (const std::exception& e) { printf("uncaught exception: %s\n", e.what()); }
        catch (...) { printf("uncaught exception\n"); }
        std::_Exit(3);
    });
    if (argc < 2) { printf("usage: packtest <pack> [world] [filter] [-dump dir]\n"); return 2; }
    std::wstring packPath = argv[1];
    std::string world = "world0", filter;
    std::wstring dump;
    for (int i = 2; i < argc; ++i)
    {
        std::wstring a = argv[i];
        if (a == L"-dump" && i + 1 < argc) { dump = argv[++i]; continue; }
        if (a == L"-gpu" && i + 1 < argc) return GpuTest(packPath, argv[i + 1], i + 2 < argc ? _wtoi(argv[i + 2]) : 6000, i + 3 < argc ? _wtoi(argv[i + 3]) : -1, i + 4 < argc ? _wtoi(argv[i + 4]) : -1);
        std::string s(a.begin(), a.end());
        if (s.rfind("world", 0) == 0) world = s; else filter = s;
    }

    std::map<std::string, std::string> overrides; // PACK_OPTIONS="A=1;B=false"
    if (const char* po = getenv("PACK_OPTIONS"))
    {
        std::string all(po);
        for (size_t a = 0; a < all.size();)
        {
            size_t b = all.find(';', a);
            if (b == std::string::npos) b = all.size();
            const std::string kv = all.substr(a, b - a);
            if (size_t eq = kv.find('='); eq != std::string::npos) overrides[kv.substr(0, eq)] = kv.substr(eq + 1);
            a = b + 1;
        }
    }
    ShaderPack::Source src;
    bool ok = packPath.size() > 4 && _wcsicmp(packPath.c_str() + packPath.size() - 4, L".zip") == 0 ? src.OpenZip(packPath) : src.OpenFolder(packPath);
    if (!ok) { printf("open failed: %s\n", src.Error().c_str()); return 1; }

    {
        ShaderPack::Config cfg;
        std::string err;
        DWORD t0 = GetTickCount();
        if (!ShaderPack::LoadConfig(src, world, overrides, cfg, err)) { printf("config failed: %s\n", err.c_str()); return 1; }
        for (const auto& im : cfg.images) printf("  image %s (%s) %s %dx%dx%d clear %d\n", im.name.c_str(), im.sampler.c_str(), im.internalFormat.c_str(), im.size[0], im.size[1], im.size[2], im.clear);
        printf("config: %zu options, %zu properties, %zu custom uniforms, %zu profiles (%lu ms)\n", cfg.options.size(),
               cfg.props.size(), cfg.customUniforms.size(), cfg.profiles.size(), GetTickCount() - t0);
        for (const auto& [i, b] : cfg.colortex)
            printf("  colortex%-2d %-16s clear=%d mip=%d scale=%.2fx%.2f\n", i, b.format.c_str(), b.clear, b.mipmap, b.scaleX, b.scaleY);
        for (const char* p : {"composite3", "composite7", "shadow", "shadowcomp"})
            printf("  %s enabled=%d\n", p, cfg.ProgramEnabled(world, p));
        printf("  scale.composite4=%.2f  shadowMapResolution=%s  texture.noise=%s\n", cfg.ProgramScale("composite4"),
               cfg.constants.count("shadowMapResolution") ? cfg.constants.at("shadowMapResolution").c_str() : "?", cfg.Prop("texture.noise").c_str());
        ShaderPack::ExprContext ctx;
        ctx.lookup = [](const std::string& n, double& v) { v = n == "frameCounter" ? 13 : n == "eyeBrightness.y" ? 120 : n == "rainStrength" ? 0.5 : 0; return true; };
        ctx.smooth = [](int, double x, double, double) { return x; };
        for (const auto& u : cfg.customUniforms)
        {
            double v = 0;
            std::string e;
            bool ok = ShaderPack::EvalExpr(u.expr, ctx, v, &e);
            if (!ok || u.name.rfind("framemod", 0) == 0 || u.name == "eyeBrightnessM" || u.name == "rainFactor")
                printf("  %s %s.%s = %g %s\n", u.isVariable ? "var" : "uni", u.type.c_str(), u.name.c_str(), v, ok ? "" : ("ERR " + e).c_str());
        }
        if (auto it = cfg.options.find("SHADOW_QUALITY"); it != cfg.options.end()) // Complementary
            printf("  option SHADOW_QUALITY = %s (%zu values), profile HIGH = %.60s...\n", it->second.value.c_str(), it->second.values.size(), cfg.profiles["HIGH"].c_str());
    }

    const char* names[] = {"deferred1", "composite", "composite1", "composite2", "composite3", "composite4", "composite5",
                           "composite6", "composite7", "final", "gbuffers_basic", "gbuffers_terrain", "gbuffers_water",
                           "gbuffers_entities", "gbuffers_hand", "gbuffers_skybasic", "gbuffers_skytextured",
                           "gbuffers_textured", "gbuffers_clouds", "gbuffers_weather", "gbuffers_block",
                           "gbuffers_beaconbeam", "gbuffers_spidereyes", "gbuffers_armor_glint", "gbuffers_damagedblock",
                           "gbuffers_lightning", "gbuffers_entities_glowing", "gbuffers_entities_translucent",
                           "gbuffers_block_translucent", "gbuffers_line", "shadow"};
    int total = 0, passed = 0;
    for (const char* n : names)
    {
        if (!filter.empty() && filter != n) continue;
        for (int st = 0; st < 2; ++st)
        {
            std::string path = world + "/" + n + (st == 0 ? ".vsh" : ".fsh");
            if (!src.Exists(path)) path = std::string(n) + (st == 0 ? ".vsh" : ".fsh"); // no world folder: pack root (like the runtime)
            if (!src.Exists(path)) continue;
            ++total;
            ShaderPack::Program p;
            DWORD t0 = GetTickCount();
            const bool geo = getenv("PACK_GEOMETRY") && (std::string(n).rfind("gbuffers_", 0) == 0 || std::string(n) == "shadow");
            bool tr = ShaderPack::Translate(src, path, st == 0 ? ShaderPack::Stage::Vertex : ShaderPack::Stage::Fragment, {}, p, overrides, geo);
            const DWORD tTr = GetTickCount() - t0;
            std::string blob, err;
            bool cc = tr && ShaderPack::CompileHlsl(p, blob, err);
            DWORD ms = GetTickCount() - t0;
            if (getenv("PACK_TIMES")) printf("time %-40s translate %5lu ms, fxc %5lu ms\n", path.c_str(), tTr, ms - tTr);
            if (!dump.empty() && tr)
            {
                std::string file(n);
                std::ofstream(dump + L"\\" + std::wstring(file.begin(), file.end()) + (st == 0 ? L".vs.hlsl" : L".ps.hlsl")) << p.hlsl;
            }
            if (cc)
            {
                ++passed;
                std::string db;
                for (int b : p.drawBuffers) db += std::to_string(b) + " ";
                printf("OK   %-40s %5lu ms  cb=%u B, %zu tex, %zu img, targets [%s]\n", path.c_str(), ms, p.uniformBufferSize, p.textures.size(), p.images.size(), db.c_str());
            }
            else
            {
                std::string e = tr ? err : p.error;
                std::string only; // HLSL warnings hide the actual error
                for (size_t a = 0; a < e.size();)
                {
                    size_t b = e.find('\n', a);
                    if (b == std::string::npos) b = e.size();
                    std::string l = e.substr(a, b - a);
                    if (l.find("warning") == std::string::npos) only += l + "\n";
                    a = b + 1;
                }
                e = only;
                if (e.size() > 1500) e.resize(1500);
                printf("FAIL %-40s %s\n", path.c_str(), e.c_str());
            }
        }
    }
    // Compute programs (Iris: shadowcomp, shadowcomp_a.., composite/deferred .csh are not handled yet).
    for (const char* n : {"shadowcomp"})
    {
        if (!filter.empty() && filter != n) continue;
        std::string path = world + "/" + n + ".csh";
        if (!src.Exists(path)) path = std::string(n) + ".csh";
        if (!src.Exists(path)) continue;
        ++total;
        ShaderPack::Program p;
        bool tr = ShaderPack::Translate(src, path, ShaderPack::Stage::Compute, {}, p, overrides, 0);
        std::string blob, err;
        bool cc = tr && ShaderPack::CompileHlsl(p, blob, err);
        if (!dump.empty() && tr) std::ofstream(dump + L"\\" + std::wstring(n, n + strlen(n)) + L".cs.hlsl") << p.hlsl;
        if (cc) { ++passed; printf("OK   %-40s cb=%u B, %zu tex, %zu images\n", path.c_str(), p.uniformBufferSize, p.textures.size(), p.images.size()); }
        else printf("FAIL %-40s %s\n", path.c_str(), (tr ? err : p.error).substr(0, 1500).c_str());
    }
    printf("\n%d / %d programs compiled\n", passed, total);
    ShaderPack::Shutdown();
    return passed == total ? 0 : 1;
}
