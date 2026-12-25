#include "packcompile.h"
#include "packconfig.h"
#include <windows.h>
#include <d3dcompiler.h>
#include <algorithm>
#include <mutex>
#include <regex>
#include <set>
#include <sstream>

#include "glslang/Public/ShaderLang.h"
#include "glslang/Public/ResourceLimits.h"
#include "SPIRV/GlslangToSpv.h"
#include "spirv_hlsl.hpp"

namespace ShaderPack
{
    namespace
    {
        std::once_flag g_init;
        bool g_initialized = false;

        void EnsureInit()
        {
            std::call_once(g_init, [] { glslang::InitializeProcess(); g_initialized = true; });
        }

        // ---- text helpers ----------------------------------------------------------------------------------

        bool IsIdent(char c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_'; }

        // Replaces whole-word occurrences of `from` (not preceded/followed by identifier characters).
        void ReplaceWord(std::string& s, const std::string& from, const std::string& to)
        {
            size_t pos = 0;
            while ((pos = s.find(from, pos)) != std::string::npos)
            {
                bool startOk = pos == 0 || !IsIdent(s[pos - 1]);
                size_t end = pos + from.size();
                bool endOk = end >= s.size() || !IsIdent(s[end]);
                if (startOk && endOk)
                {
                    s.replace(pos, from.size(), to);
                    pos += to.size();
                }
                else pos = end;
            }
        }

        bool ExpandIncludes(const Source& src, const std::string& path, std::string& out, std::string& error, int depth,
                            const std::map<std::string, std::string>& overrides)
        {
            if (depth > 48) { error = "include depth exceeded at " + path; return false; }
            std::string text;
            if (!src.Read(path, text)) { error = "missing file " + path; return false; }
            ApplyOptionOverrides(text, overrides);
            std::istringstream in(text);
            std::string line;
            int lineNo = 0;
            while (std::getline(in, line))
            {
                ++lineNo;
                if (!line.empty() && line.back() == '\r') line.pop_back();
                size_t i = line.find_first_not_of(" \t");
                if (i != std::string::npos && line.compare(i, 8, "#include") == 0)
                {
                    size_t q1 = line.find('"', i), q2 = q1 == std::string::npos ? q1 : line.find('"', q1 + 1);
                    if (q1 == std::string::npos || q2 == std::string::npos) { error = path + ": bad #include"; return false; }
                    std::string target = ResolvePath(path, line.substr(q1 + 1, q2 - q1 - 1));
                    if (!ExpandIncludes(src, target, out, error, depth + 1, overrides)) return false;
                    continue;
                }
                out += line;
                out += '\n';
            }
            return true;
        }

        std::vector<int> ParseTargets(const std::string& kind, const std::string& list)
        {
            std::vector<int> r;
            if (kind == "DRAWBUFFERS")
            {
                for (char c : list)
                    if (c >= '0' && c <= '9') r.push_back(c - '0');
                    else if (c >= 'A' && c <= 'F') r.push_back(10 + c - 'A');
            }
            else
            {
                int cur = -1;
                for (char c : list)
                {
                    if (c >= '0' && c <= '9') cur = (cur < 0 ? 0 : cur * 10) + (c - '0');
                    else if (c == ',' && cur >= 0) r.push_back(cur), cur = -1;
                }
                if (cur >= 0) r.push_back(cur);
            }
            return r;
        }

        // Mapped legacy built-ins (compatibility profile) -> names we declare and feed ourselves.
        struct BuiltinMap { const char* gl; const char* iris; };
        const BuiltinMap kCommonMap[] = {
            {"gl_ModelViewMatrixInverse", "iris_ModelViewMatrixInverse"},
            {"gl_ModelViewProjectionMatrix", "iris_ModelViewProjectionMatrix"},
            {"gl_ProjectionMatrixInverse", "iris_ProjectionMatrixInverse"},
            {"gl_ModelViewMatrix", "iris_ModelViewMatrix"},
            {"gl_ProjectionMatrix", "iris_ProjectionMatrix"},
            {"gl_NormalMatrix", "iris_NormalMatrix"},
            {"gl_TextureMatrix", "iris_TextureMatrix"},
            {"gl_Fog", "iris_Fog"},
        };
        const BuiltinMap kVertexMap[] = {
            {"gl_Vertex", "iris_Vertex"},
            {"gl_MultiTexCoord0", "iris_MultiTexCoord0"},
            {"gl_MultiTexCoord1", "iris_MultiTexCoord1"},
            {"gl_MultiTexCoord2", "iris_MultiTexCoord2"},
            {"gl_Color", "iris_Color"},
            {"gl_Normal", "iris_Normal"},
            {"gl_FrontColor", "iris_FrontColor"},
        };

        const char* kCommonPrelude = R"(
#define texture2D texture
#define texture3D texture
#define texture2DLod textureLod
#define texture3DLod textureLod
#define texture2DGrad textureGrad
#define texture2DGradARB textureGrad
#define texture2DProj textureProj
#define texture2DProjLod textureProjLod
#define textureCube texture
#define textureCubeLod textureLod
#define shadow2D(s, c) vec4(texture(s, c))
#define shadow2DLod(s, c, l) vec4(textureLod(s, c, l))
uniform mat4 iris_ModelViewMatrix;
uniform mat4 iris_ModelViewMatrixInverse;
uniform mat4 iris_ProjectionMatrix;
uniform mat4 iris_ProjectionMatrixInverse;
uniform mat4 iris_ModelViewProjectionMatrix;
uniform mat3 iris_NormalMatrix;
uniform mat4 iris_TextureMatrix[2];
struct iris_FogParams { vec4 color; float density; float start; float end; float scale; };
uniform iris_FogParams iris_Fog;
)";

        // Geometry programs: chunk-local positions + per-draw chunk origin/scale (instance data).
        const char* kGeometryVertexPrelude = R"(
layout(location = 0) in vec4 iris_VertexRaw;
layout(location = 1) in vec4 iris_MultiTexCoord0;
layout(location = 2) in vec4 iris_MultiTexCoord1;
layout(location = 3) in vec4 iris_ColorRaw;
layout(location = 4) in vec4 iris_NormalRaw;
layout(location = 11) in vec4 iris_Chunk;
layout(location = 10) in vec4 iris_MidRaw;
layout(location = 9) in vec4 iris_TangentRaw;
// at_midBlock (Iris): from the vertex to its block's centre, in 1/64 blocks. A point just inside the quad (towards
// its texture centre along the tangent frame) and just behind it lies in the block the quad belongs to.
vec4 iris_MidBlockF()
{
    vec3 l = iris_VertexRaw.xyz * iris_Chunk.w;
    vec3 n = iris_NormalRaw.xyz, t = iris_TangentRaw.xyz, b = cross(n, t) * iris_TangentRaw.w;
    vec2 d = sign(iris_MidRaw.xy - iris_MultiTexCoord0.xy);
    vec3 c = floor(l + (t * d.x + b * d.y - n) * 0.01) + 0.5;
    return vec4((c - l) * 64.0, 0.0);
}
// Water quads (by texture: the atlas area the translucent layer's water uses). Bedrock draws distant water in
// the opaque layer; those quads belong to gbuffers_water, not gbuffers_terrain.
uniform sampler2D iris_waterMask;
uniform vec3 iris_waterTint;
uniform float iris_waterLayer; // -1 keep all, 0 drop water quads, 1 only water quads
float iris_isWater = 0.0;
// block.properties ids by texture (atlas cells of each block's faces, from the game's block graphics; 0 = none).
uniform sampler2D iris_blockIds;
float iris_blockId = 0.0;
#define iris_Vertex vec4(iris_VertexRaw.xyz * iris_Chunk.w + iris_Chunk.xyz, 1.0)
// Faces the camera (positions are camera-relative). Bedrock's winding gives a double-sided quad (vines, drawn
// without culling) one fixed side; seen from the other it pointed into the wall behind, so the pack's normal-offset
// shadow lookup landed inside the wall: dark diagonal shadow stripes. Java's vine normal faces out of the wall, the
// side you see. Culled faces already face the camera, so they are unchanged.
#define iris_Normal (dot(iris_NormalRaw.xyz, iris_Vertex.xyz) > 0.0 ? -iris_NormalRaw.xyz : iris_NormalRaw.xyz)
// Bedrock bakes Java-style face shading into the vertex colour (top 1, bottom 0.5, z 0.8, x 0.6; TODO-VERIFY);
// the pack shades faces itself, so it is divided back out. Only block faces: cross plants (diagonal normals) get
// no face shade in the tessellator (like Java's crossed squares), dividing them made grass 43% too bright.
float iris_FaceShade(vec3 n) { vec3 q = n * n; return max(q.x, max(q.y, q.z)) < 0.95 ? 1.0 : q.x * 0.6 + q.z * 0.8 + q.y * (n.y > 0.0 ? 1.0 : 0.5); }
// Bedrock's solid-block vertex colour = tint x face shade x AO with alpha = face shade x AO (measured: grey side
// faces have rgb == alpha). Iris with separateAo (Complementary) gives tint in rgb and AO alone in alpha; packs square
// that AO, so passing Bedrock's as is applied AO and face shade twice (dark sides, hard steps between blocks).
vec4 iris_ColorF()
{
    vec4 c = iris_ColorRaw;
    float shade = max(iris_FaceShade(iris_NormalRaw.xyz), 0.5);
    // Water: Java's water texture is grey and gl_Color carries the whole biome water colour (ocean 0x3F76E4, swamp
    // 0x617B64); packs use gl_Color alone as the water colour (Complementary WATER_STYLE 3: 0.375 * glColor, no
    // texture). Bedrock's texture is blue (atlas mean 113,130,253) and its vertex colour only the tint on top
    // (swamp 0.77,0.70,0.35): passed as is, swamp water came out clear orange. Tint x texture mean = Java's colour.
    // Camera passes only (iris_waterTint = 1 in the shadow pass: there the pack multiplies the texture in itself,
    // and the blue applied twice halved the light under water: near-black sea floor and hand).
#ifdef IRIS_SEPARATE_AO
    if (iris_isWater > 0.5) return vec4(min(c.rgb / shade, vec3(1.0)) * iris_waterTint, c.a);
#else
    if (iris_isWater > 0.5) return vec4(min(c.rgb / shade, vec3(1.0)) * iris_waterTint, 1.0);
#endif
#ifdef IRIS_SEPARATE_AO
    if (c.a < 0.02) return vec4(min(c.rgb / shade, vec3(1.0)), c.a);
    return vec4(min(c.rgb / c.a, vec3(1.0)), clamp(c.a / shade, 0.0, 1.0));
#else
    // Without separateAo=true (shaders.properties) Iris multiplies the AO into rgb and alpha is 1: packs like
    // Sildur's multiply their texture by gl_Color including alpha and rely on the alpha test (leaves vanished).
    return vec4(min(c.rgb / shade, vec3(1.0)), 1.0);
#endif
}
#define iris_Color iris_ColorF()
vec4 iris_MultiTexCoord2 = vec4(0.0, 0.0, 0.0, 1.0);
vec4 ftransform() { return iris_ModelViewProjectionMatrix * iris_Vertex; }
)";

        // Entity programs (gbuffers_entities): the game's entity model parts, stride 16 (half4 position, snorm8x4
        // normal, unorm16x2 uv), placed per draw by instance data: the part's matrix to camera-relative world space
        // (iris_E0..3 = columns), the brightness as an Iris lightmap (iris_ELight.xy = block, sky; unorm like the
        // chunks') and the dye colour (iris_EChange: rgb, a = used). Normals go to world space with the model.
        const char* kEntityVertexPrelude = R"(
layout(location = 0) in vec4 iris_VertexRaw;
layout(location = 1) in vec4 iris_MultiTexCoord0;
layout(location = 4) in vec4 iris_NormalRaw;
layout(location = 2) in vec4 iris_E0;
layout(location = 3) in vec4 iris_E1;
layout(location = 6) in vec4 iris_E2;
layout(location = 7) in vec4 iris_E3;
layout(location = 8) in vec4 iris_ELight;
layout(location = 9) in vec4 iris_EChange;
layout(location = 11) in vec4 iris_EColor; // vertex colour (flat items: the texel colour; models: white)
#define iris_Vertex (mat4(iris_E0, iris_E1, iris_E2, iris_E3) * vec4(iris_VertexRaw.xyz, 1.0))
#define iris_Normal normalize(mat3(iris_E0.xyz, iris_E1.xyz, iris_E2.xyz) * iris_NormalRaw.xyz)
#define iris_MultiTexCoord1 vec4(iris_ELight.xy, 0.0, 1.0)
#define iris_Color ((iris_EChange.a > 0.5 ? vec4(iris_EChange.rgb, 1.0) : vec4(1.0)) * iris_EColor)
vec4 iris_MultiTexCoord2 = vec4(0.0, 0.0, 0.0, 1.0);
vec4 ftransform() { return iris_ModelViewProjectionMatrix * iris_Vertex; }
)";

        const char* kVertexPrelude = R"(
layout(location = 0) in vec4 iris_Vertex;
layout(location = 1) in vec4 iris_MultiTexCoord0;
layout(location = 2) in vec4 iris_MultiTexCoord1;
layout(location = 3) in vec4 iris_Color;
layout(location = 4) in vec3 iris_Normal;
vec4 iris_MultiTexCoord2 = vec4(0.0, 0.0, 0.0, 1.0);
vec4 ftransform() { return iris_ModelViewProjectionMatrix * iris_Vertex; }
)";

        // Loader-provided macros (what Iris defines for every pack). Feature flags we don't implement are left out.
        const char* kLoaderDefines = R"(
#define MC_VERSION 12100
#define MC_GL_VERSION 460
#define MC_GLSL_VERSION 460
#define MC_OS_WINDOWS
#define MC_RENDER_QUALITY 1.0
#define MC_SHADOW_QUALITY 1.0
#define MC_HAND_DEPTH 0.125
#define IS_IRIS
#define IRIS_VERSION 10800
#define IRIS_FEATURE_CUSTOM_IMAGES
#define MC_RENDER_STAGE_NONE 0
#define MC_RENDER_STAGE_SKY 1
#define MC_RENDER_STAGE_SUNSET 2
#define MC_RENDER_STAGE_CUSTOM_SKY 3
#define MC_RENDER_STAGE_SUN 4
#define MC_RENDER_STAGE_MOON 5
#define MC_RENDER_STAGE_STARS 6
#define MC_RENDER_STAGE_VOID 7
#define MC_RENDER_STAGE_TERRAIN_SOLID 8
#define MC_RENDER_STAGE_TERRAIN_CUTOUT_MIPPED 9
#define MC_RENDER_STAGE_TERRAIN_CUTOUT 10
#define MC_RENDER_STAGE_ENTITIES 11
#define MC_RENDER_STAGE_BLOCK_ENTITIES 12
#define MC_RENDER_STAGE_DESTROY 13
#define MC_RENDER_STAGE_OUTLINE 14
#define MC_RENDER_STAGE_DEBUG 15
#define MC_RENDER_STAGE_HAND_SOLID 16
#define MC_RENDER_STAGE_TERRAIN_TRANSLUCENT 17
#define MC_RENDER_STAGE_TRIPWIRE 18
#define MC_RENDER_STAGE_PARTICLES 19
#define MC_RENDER_STAGE_CLOUDS 20
#define MC_RENDER_STAGE_RAIN_SNOW 21
#define MC_RENDER_STAGE_WORLD_BORDER 22
#define MC_RENDER_STAGE_HAND_TRANSLUCENT 23
)";

        EShLanguage Lang(Stage s) { return s == Stage::Vertex ? EShLangVertex : s == Stage::Fragment ? EShLangFragment : EShLangCompute; }
    }

    bool Translate(const Source& src, const std::string& path, Stage stage, const std::vector<Define>& defines, Program& out,
                   const std::map<std::string, std::string>& overrides, int geometry)
    {
        EnsureInit();
        out = Program{};
        out.path = path;
        out.stage = stage;

        std::string body;
        if (!ExpandIncludes(src, path, body, out.error, 0, overrides)) return false;

        // #version and #extension lines move to the top (the prelude must follow them).
        std::string extensions;
        {
            std::istringstream in(body);
            std::string line, rest;
            while (std::getline(in, line))
            {
                size_t i = line.find_first_not_of(" \t");
                if (i != std::string::npos && line.compare(i, 8, "#version") == 0) { rest += "\n"; continue; }
                if (i != std::string::npos && line.compare(i, 10, "#extension") == 0)
                {
                    extensions += line.substr(i) + "\n";
                    rest += "\n";
                    continue;
                }
                rest += line + "\n";
            }
            body.swap(rest);
        }

        // GLSL 1.20 packs (BSL) name the albedo sampler "texture"; with texture2D -> texture() that name is taken by the
        // function. Iris renames it to gtexture: every "texture" that isn't a call becomes gtexture (the prelude's
        // texture2D macro then expands to texture(gtexture, ...)). Only when such a declaration exists.
        {
            static const std::regex decl(R"(\buniform\s+sampler2D\s+texture\s*;)");
            if (std::regex_search(body, decl))
            {
                static const std::regex use(R"(\btexture\b(?!\s*\())");
                body = std::regex_replace(body, use, "gtexture");
            }
        }

        // Render target directives live in comments; turn them into pragmas so preprocessing keeps only the active one.
        {
            static const std::regex re(R"(/\*\s*(DRAWBUFFERS|RENDERTARGETS)\s*:\s*([0-9A-Fa-f, ]+?)\s*\*/)");
            // Payload as letters ("0,5,12" -> "xa_f_bc") so the preprocessor never parses it as numbers ("08" = bad octal).
            std::string rewritten;
            size_t last = 0;
            int serial = 0;
            for (auto it = std::sregex_iterator(body.begin(), body.end(), re); it != std::sregex_iterator(); ++it)
            {
                rewritten.append(body, last, it->position() - last);
                std::string enc;
                for (char c : (*it)[2].str())
                {
                    if (c >= '0' && c <= '9') enc += char('a' + (c - '0'));
                    else if (c >= 'A' && c <= 'F') enc += char('k' + (c - 'A'));
                    else if (c >= 'a' && c <= 'f') enc += char('k' + (c - 'a'));
                    else if (!enc.empty() && enc.back() != '_') enc += '_'; // "__" is reserved in GLSL names
                }
                // A declaration survives preprocessing (glslang drops unknown pragmas); numbered so two never clash.
                rewritten += "\nconst int iris_tgt" + std::to_string(serial++) + "_" + (*it)[1].str() + "_x" + enc + " = 0;\n";
                last = it->position() + it->length();
            }
            rewritten.append(body, last, std::string::npos);
            body.swap(rewritten);
        }

        // Uniform initializers ("uniform bool heavyFog = false;") are not allowed in a uniform block: keep them as defaults.
        {
            static const std::regex re(R"(\buniform\s+(\w+)\s+(\w+)\s*=\s*([^;]+);)");
            std::string rewritten;
            auto begin = std::sregex_iterator(body.begin(), body.end(), re);
            size_t last = 0;
            for (auto it = begin; it != std::sregex_iterator(); ++it)
            {
                rewritten.append(body, last, it->position() - last);
                rewritten += "uniform " + (*it)[1].str() + " " + (*it)[2].str() + ";";
                out.uniformDefaults.emplace_back((*it)[2].str(), (*it)[3].str());
                last = it->position() + it->length();
            }
            rewritten.append(body, last, std::string::npos);
            body.swap(rewritten);
        }

        // Legacy built-ins and storage qualifiers.
        for (const auto& m : kCommonMap) ReplaceWord(body, m.gl, m.iris);
        if (stage == Stage::Vertex)
        {
            for (const auto& m : kVertexMap) ReplaceWord(body, m.gl, m.iris);
            ReplaceWord(body, "attribute", "in");
            ReplaceWord(body, "varying", "out");
        }
        else if (stage == Stage::Fragment)
        {
            ReplaceWord(body, "varying", "in");
            ReplaceWord(body, "gl_Color", "iris_FrontColor");
            ReplaceWord(body, "gl_FragColor", "iris_FragData0");
            static const std::regex re(R"(\bgl_FragData\s*\[\s*(\d+)\s*\])");
            body = std::regex_replace(body, re, "iris_FragData$1");
        }

        std::string defs;
        for (const Define& d : defines) defs += "#define " + d.name + (d.value.empty() ? "" : " " + d.value) + "\n";

        // Iris core-profile names (modern programs use these instead of gl_* built-ins): declared only when the
        // program uses one without declaring it.
        std::string core;
        {
            struct CoreName { const char* name; const char* decl; bool vertexOnly; };
            static const CoreName kCore[] = {
                {"modelViewMatrix", "uniform mat4 modelViewMatrix;", false},
                {"modelViewMatrixInverse", "uniform mat4 modelViewMatrixInverse;", false},
                {"projectionMatrix", "uniform mat4 projectionMatrix;", false},
                {"projectionMatrixInverse", "uniform mat4 projectionMatrixInverse;", false},
                {"normalMatrix", "uniform mat3 normalMatrix;", false},
                {"textureMatrix", "uniform mat4 textureMatrix;", false},
                {"vaPosition", geometry == 1 ? "layout(location = 5) in vec3 iris_vaPositionRaw;\n#define vaPosition (iris_vaPositionRaw * iris_Chunk.w + iris_Chunk.xyz)"
                                        : "layout(location = 5) in vec3 vaPosition;", true},
                {"vaColor", "layout(location = 6) in vec4 vaColor;", true},
                {"vaUV0", "layout(location = 7) in vec2 vaUV0;", true},
                {"vaUV1", "layout(location = 8) in ivec2 vaUV1;", true},
                {"vaUV2", "layout(location = 9) in ivec2 vaUV2;", true},
                {"vaNormal", "layout(location = 10) in vec3 vaNormal;", true},
            };
            for (const CoreName& c : kCore)
            {
                if (c.vertexOnly && stage != Stage::Vertex) continue;
                std::string probe = body;
                ReplaceWord(probe, c.name, "\x01");
                if (probe.find('\x01') == std::string::npos) continue; // not used
                std::regex declared(std::string(R"(\b(uniform|in|attribute)\s+\w+\s+)") + c.name + R"(\s*;)");
                if (std::regex_search(body, declared)) continue;
                core += std::string(c.decl) + "\n";
            }
        }

        std::string full = "#version 450 core\n" + extensions + kLoaderDefines + defs + kCommonPrelude +
                           (stage == Stage::Vertex ? (geometry == 2 ? kEntityVertexPrelude : geometry ? kGeometryVertexPrelude : kVertexPrelude) : "") + core + "#line 1\n" + body;

        // Pass 1: preprocess only (resolves #if branches; pragmas survive).
        const EShLanguage lang = Lang(stage);
        const EShMessages msgs = (EShMessages)(EShMsgSpvRules | EShMsgVulkanRules);
        std::string pre;
        {
            glslang::TShader sh(lang);
            const char* s = full.c_str();
            sh.setStrings(&s, 1);
            sh.setEnvInput(glslang::EShSourceGlsl, lang, glslang::EShClientVulkan, 100);
            sh.setEnvClient(glslang::EShClientVulkan, glslang::EShTargetVulkan_1_0);
            sh.setEnvTarget(glslang::EShTargetSpv, glslang::EShTargetSpv_1_0);
            sh.setEnvInputVulkanRulesRelaxed();
            glslang::TShader::ForbidIncluder inc;
            if (!sh.preprocess(GetDefaultResources(), 450, ECoreProfile, false, false, msgs, &pre, inc))
            {
                out.error = std::string("preprocess: ") + sh.getInfoLog();
                return false;
            }
        }

        // Active render target directive (the last one wins, like OptiFine) and used fragment outputs.
        {
            static const std::regex re(R"(\biris_tgt\d+_([A-Z]+)_x(\w*)\s*=\s*0\s*;)");
            for (auto it = std::sregex_iterator(pre.begin(), pre.end(), re); it != std::sregex_iterator(); ++it)
            {
                std::string dec;
                for (char c : (*it)[2].str())
                    dec += (c >= 'a' && c <= 'j') ? char('0' + (c - 'a')) : (c >= 'k' && c <= 'p') ? char('A' + (c - 'k')) : ',';
                out.drawBuffers = ParseTargets((*it)[1].str(), dec);
            }
        }
        // The pack's own vertex attributes (mc_Entity, mc_midTexCoord, at_tangent, ...) get explicit locations
        // after ours (0..11): automatic mapping put them on top of iris_Vertex / iris_MultiTexCoord0.
        if (stage == Stage::Vertex)
        {
            static const std::regex re(R"((^|\n)([ \t]*)in[ \t]+(\w+)[ \t]+(\w+)[ \t]*;)");
            std::string rewritten;
            size_t last = 0;
            int next = 12;
            for (auto it = std::sregex_iterator(pre.begin(), pre.end(), re); it != std::sregex_iterator(); ++it)
            {
                rewritten.append(pre, last, it->position() - last);
                const std::string type = (*it)[3].str(), name = (*it)[4].str();
                if (geometry == 1 && name == "mc_Entity")
                {
                    // Water quads from the opaque layer get the water id too.
                    const bool isInt = type[0] == 'i';
                    auto value = [&](const std::string& id) {
                        const std::string x = isInt ? "int(" + id + ")" : id;
                        const std::string m1 = isInt ? "-1" : "-1.0", z = isInt ? "0" : "0.0", one = isInt ? "1" : "1.0";
                        const std::string base = isInt ? type.substr(1) : type;
                        return base == "vec4" ? type + "(" + x + ", " + m1 + ", " + z + ", " + one + ")" : base == "vec3" ? type + "(" + x + ", " + m1 + ", " + z + ")"
                             : base == "vec2" ? type + "(" + x + ", " + m1 + ")" : type + "(" + x + ")";
                    };
                    rewritten += (*it)[1].str() + (*it)[2].str() + "layout(location = " + std::to_string(next++) + ") in " + type +
                                 " iris_EntityIn;\n#ifndef IRIS_WATER_ID\n#define IRIS_WATER_ID 32000.0\n#endif\n#define mc_Entity (iris_isWater > 0.5 ? " + value("IRIS_WATER_ID") + " : iris_blockId > 0.5 ? " +
                                 value("iris_blockId") + " : iris_EntityIn)";
                }
                else if (geometry == 1 && name == "at_midBlock" && (type == "vec4" || type == "vec3"))
                    rewritten += (*it)[1].str() + (*it)[2].str() + "#define at_midBlock " + (type == "vec3" ? "(iris_MidBlockF().xyz)" : "iris_MidBlockF()");
                else
                    rewritten += (*it)[1].str() + (*it)[2].str() + "layout(location = " + std::to_string(next++) + ") in " + type + " " + name + ";";
                last = it->position() + it->length();
            }
            rewritten.append(pre, last, std::string::npos);
            pre.swap(rewritten);
            if (geometry == 1)
            {
                static const std::regex mainRe(R"(\bvoid\s+main\s*\(\s*(void)?\s*\))");
                if (std::regex_search(pre, mainRe))
                {
                    pre = std::regex_replace(pre, mainRe, "void iris_main()", std::regex_constants::format_first_only);
                    pre += "\nvoid main() {\n    vec2 iris_h = 0.5 / vec2(textureSize(iris_waterMask, 0));\n    iris_isWater = max(max(textureLod(iris_waterMask, iris_MidRaw.xy - iris_h, 0.0).r, textureLod(iris_waterMask, iris_MidRaw.xy + vec2(iris_h.x, -iris_h.y), 0.0).r),\n        max(textureLod(iris_waterMask, iris_MidRaw.xy + vec2(-iris_h.x, iris_h.y), 0.0).r, textureLod(iris_waterMask, iris_MidRaw.xy + iris_h, 0.0).r));\n    float iris_idRaw = textureLod(iris_blockIds, iris_MidRaw.xy, 0.0).r;\n    iris_blockId = abs(iris_idRaw);\n    iris_main();\n"
                           "    if (iris_waterLayer >= 0.0 && (iris_isWater > 0.5 || iris_idRaw < -0.5) != (iris_waterLayer > 0.5)) gl_Position = vec4(2.0, 2.0, 2.0, 1.0);\n}\n";
                }
            }
        }

        // Literal constants of the active branches (shadowMapResolution etc. sit inside #if quality blocks).
        {
            static const std::regex re(R"(\bconst\s+(?:int|float|bool)\s+(\w+)\s*=\s*([-+.\w]+)\s*;)");
            for (auto it = std::sregex_iterator(pre.begin(), pre.end(), re); it != std::sregex_iterator(); ++it)
                out.constants[(*it)[1].str()] = (*it)[2].str();
            // Compute programs: "const ivec3 workGroups = ivec3(32, 16, 32);"
            static const std::regex wg(R"(\bconst\s+ivec3\s+workGroups\s*=\s*(ivec3\s*\([^;]*\))\s*;)");
            std::smatch m;
            if (std::regex_search(pre, m, wg)) out.constants["workGroups"] = m[1].str();
        }
        std::string outputs;
        if (stage == Stage::Fragment)
        {
            std::set<int> used;
            static const std::regex re(R"(\biris_FragData(\d+)\b)");
            for (auto it = std::sregex_iterator(pre.begin(), pre.end(), re); it != std::sregex_iterator(); ++it)
                used.insert(std::stoi((*it)[1].str()));
            for (int i : used) outputs += "layout(location = " + std::to_string(i) + ") out vec4 iris_FragData" + std::to_string(i) + ";\n";
            if (out.drawBuffers.empty())
                for (int i : used) out.drawBuffers.push_back(i);
            // Iris alpha test for geometry programs: the pack's main runs, then output 0 is tested.
            if (geometry && used.count(0))
            {
                static const std::regex mainRe(R"(\bvoid\s+main\s*\(\s*(void)?\s*\))");
                if (std::regex_search(pre, mainRe))
                {
                    pre = std::regex_replace(pre, mainRe, "void iris_main()", std::regex_constants::format_first_only);
                    pre += "\nuniform float iris_alphaTestRef;\nvoid main() { iris_main(); if (iris_FragData0.a < iris_alphaTestRef) discard; }\n";
                }
            }
        }
        if (stage == Stage::Vertex)
            outputs = "vec4 iris_FrontColor;\n"; // gl_FrontColor writes go nowhere unless the fragment stage reads them
        // Insert declarations after the #version / #extension lines of the preprocessed text.
        {
            size_t at = 0;
            for (;;)
            {
                size_t i = pre.find_first_not_of(" \t\r\n", at);
                if (i == std::string::npos || pre[i] != '#') break;
                size_t eol = pre.find('\n', i);
                if (pre.compare(i, 8, "#version") != 0 && pre.compare(i, 10, "#extension") != 0) break;
                at = eol == std::string::npos ? pre.size() : eol + 1;
            }
            pre.insert(at, outputs);
            // Drop the target markers before compiling.
            static const std::regex re(R"(const\s+int\s+iris_tgt\d+_\w+\s*=\s*0\s*;)");
            pre = std::regex_replace(pre, re, "");
        }

        // texture() on an integer sampler (GLSL: unfiltered; Complementary's puddle map): HLSL cannot Sample integer
        // textures, so the lookup becomes the texel fetch it is.
        {
            static const std::regex decl(R"(\buniform\s+[ui]sampler(2D|3D)\s+(\w+)\s*;)");
            std::vector<std::pair<std::string, int>> names;
            for (auto it = std::sregex_iterator(pre.begin(), pre.end(), decl); it != std::sregex_iterator(); ++it)
                names.push_back({(*it)[2].str(), (*it)[1].str() == "3D" ? 3 : 2});
            for (const auto& [name, dims] : names)
                for (const char* fn : {"texture2D", "texture3D", "texture"})
                {
                    const std::string head = std::string(fn) + "(" + name + ",";
                    for (size_t at = pre.find(head); at != std::string::npos; at = pre.find(head, at + 1))
                    {
                        if (at > 0 && (isalnum((unsigned char)pre[at - 1]) || pre[at - 1] == '_')) continue;
                        size_t a = at + head.size(), e = a;
                        for (int depth = 0; e < pre.size(); ++e)
                        {
                            if (pre[e] == '(') ++depth;
                            else if (pre[e] == ')' && depth-- == 0) break;
                            else if (pre[e] == ',' && depth == 0) { e = std::string::npos; break; } // lod bias form: left alone
                        }
                        if (e == std::string::npos || e >= pre.size()) continue;
                        const std::string v = dims == 3 ? "vec3" : "vec2", iv = dims == 3 ? "ivec3" : "ivec2";
                        const std::string rep = "texelFetch(" + name + ", " + iv + "(floor((" + pre.substr(a, e - a) + ") * " + v + "(textureSize(" + name + ", 0)))), 0)";
                        pre.replace(at, e + 1 - at, rep);
                    }
                }
        }

        // Pass 2: compile + link -> SPIR-V.
        std::vector<uint32_t> spirv;
        {
            glslang::TShader sh(lang);
            const char* s = pre.c_str();
            sh.setStrings(&s, 1);
            sh.setEnvInput(glslang::EShSourceGlsl, lang, glslang::EShClientVulkan, 100);
            sh.setEnvClient(glslang::EShClientVulkan, glslang::EShTargetVulkan_1_0);
            sh.setEnvTarget(glslang::EShTargetSpv, glslang::EShTargetSpv_1_0);
            sh.setEnvInputVulkanRulesRelaxed();
            sh.setAutoMapBindings(true);
            sh.setAutoMapLocations(true);
            sh.setGlobalUniformBlockName("IrisUniforms");
            sh.setGlobalUniformSet(0);
            sh.setGlobalUniformBinding(0);
            if (!sh.parse(GetDefaultResources(), 450, ECoreProfile, false, false, msgs))
            {
                out.error = std::string("compile: ") + sh.getInfoLog();
                return false;
            }
            glslang::TProgram prog;
            prog.addShader(&sh);
            if (!prog.link(msgs) || !prog.mapIO())
            {
                out.error = std::string("link: ") + prog.getInfoLog();
                return false;
            }
            glslang::SpvOptions opt;
            opt.disableOptimizer = true;
            glslang::GlslangToSpv(*prog.getIntermediate(lang), spirv, &opt);
        }

        // SPIR-V -> HLSL 5.0 with our register layout: b0 = uniforms, t#/s# = one per sampler.
        try
        {
            spirv_cross::CompilerHLSL hl(std::move(spirv));
            spirv_cross::ShaderResources res = hl.get_shader_resources();
            uint32_t slot = 0;
            for (const auto& r : res.sampled_images)
            {
                hl.set_decoration(r.id, spv::DecorationDescriptorSet, 0);
                hl.set_decoration(r.id, spv::DecorationBinding, slot);
                const auto& type = hl.get_type(r.type_id);
                out.textures.push_back({hl.get_name(r.id), slot, type.image.depth});
                ++slot;
            }
            for (const auto& r : res.storage_images)
            {
                // One u register per image name for every program and stage: the output merger's UAV slots are
                // shared by the vertex and pixel shader.
                static std::mutex mutex;
                static std::map<std::string, uint32_t> slots;
                uint32_t image;
                {
                    std::lock_guard<std::mutex> lock(mutex);
                    image = slots.try_emplace(hl.get_name(r.id), kImageSlotBase + (uint32_t)slots.size()).first->second;
                }
                hl.set_decoration(r.id, spv::DecorationDescriptorSet, 0);
                hl.set_decoration(r.id, spv::DecorationBinding, image);
                out.images.push_back({hl.get_name(r.id), image});
            }
            for (const auto& r : res.uniform_buffers)
            {
                hl.set_decoration(r.id, spv::DecorationDescriptorSet, 0);
                hl.set_decoration(r.id, spv::DecorationBinding, 0);
                const auto& type = hl.get_type(r.base_type_id);
                out.uniformBufferSize = (uint32_t)hl.get_declared_struct_size(type);
                for (uint32_t i = 0; i < (uint32_t)type.member_types.size(); ++i)
                {
                    const auto& mt = hl.get_type(type.member_types[i]);
                    UniformMember m;
                    m.name = hl.get_member_name(r.base_type_id, i);
                    m.offset = hl.type_struct_member_offset(type, i);
                    m.size = (uint32_t)hl.get_declared_struct_member_size(type, i);
                    m.arraySize = mt.array.empty() ? 0 : mt.array[0];
                    using BT = spirv_cross::SPIRType::BaseType;
                    m.base = mt.basetype == BT::Int ? 'i' : mt.basetype == BT::UInt ? 'u' : mt.basetype == BT::Boolean ? 'b' : 'f';
                    m.vecsize = mt.vecsize;
                    m.columns = mt.columns;
                    m.matrixStride = mt.columns > 1 ? hl.type_struct_member_matrix_stride(type, i) : 0;
                    m.arrayStride = mt.array.empty() ? 0 : hl.type_struct_member_array_stride(type, i);
                    out.uniforms.push_back(m);
                }
            }
            if (stage == Stage::Vertex)
                for (const auto& r : res.stage_inputs)
                    out.inputs.push_back({hl.get_name(r.id), hl.get_decoration(r.id, spv::DecorationLocation)});

            // GLSL names that are HLSL keywords (BSL's "vec3 new" in deferred): SPIRV-Cross doesn't rename all of them.
            {
                static const std::set<std::string> kHlslWords = {
                    "new", "this", "line", "point", "triangle", "lineadj", "triangleadj", "sample", "precise", "linear",
                    "centroid", "nointerpolation", "noperspective", "snorm", "unorm", "packoffset", "register", "matrix",
                    "vector", "compile", "pass", "technique", "texture", "sampler", "string", "groupshared", "export",
                    "dword", "half", "cbuffer", "tbuffer", "globallycoherent", "row_major", "column_major", "inline",
                    "stateblock", "interface", "auto", "catch", "char", "const_cast", "delete", "dynamic_cast", "enum",
                    "explicit", "friend", "goto", "long", "mutable", "operator", "private", "protected", "public",
                    "reinterpret_cast", "short", "signed", "sizeof", "static_cast", "throw", "try", "typename", "union",
                    "unsigned", "using", "virtual",
                    // intrinsics SPIRV-Cross emits calls to (a pack variable named "frac" next to fract()):
                    "frac", "lerp", "rsqrt", "fmod", "clip", "mul", "ddx", "ddy", "atan2", "asfloat", "asint", "asuint"};
                for (uint32_t id = 1; id < hl.get_current_id_bound(); ++id)
                {
                    const std::string& n = hl.get_name(id);
                    if (!n.empty() && kHlslWords.count(n)) hl.set_name(id, "iris_" + n);
                }
            }
            spirv_cross::CompilerGLSL::Options common = hl.get_common_options();
            if (stage == Stage::Vertex)
            {
                // Keep the GL convention in our targets (row 0 = bottom, depth 0..1 from -w..w).
                common.vertex.flip_vert_y = true;
                common.vertex.fixup_clipspace = true;
            }
            hl.set_common_options(common);
            spirv_cross::CompilerHLSL::Options ho;
            ho.shader_model = 50;
            hl.set_hlsl_options(ho);
            out.hlsl = hl.compile();
        }
        catch (const std::exception& e)
        {
            out.error = std::string("hlsl: ") + e.what();
            return false;
        }
        return true;
    }

    namespace
    {
        struct IoMember { std::string prefix, name, semantic; }; // prefix = qualifiers + type
        // Members of "struct <name> { ... };" in SPIRV-Cross's HLSL; begin/end = the member lines' range.
        bool IoStruct(const std::string& hlsl, const char* name, std::vector<IoMember>& out, size_t& begin, size_t& end)
        {
            const std::string head = std::string("struct ") + name + "\n{\n";
            const size_t at = hlsl.find(head);
            if (at == std::string::npos) return false;
            begin = at + head.size();
            end = hlsl.find("};", begin);
            if (end == std::string::npos) return false;
            static const std::regex re(R"(^\s*(.*?)(\w+(?:\[\d+\])*)\s*:\s*(\w+)\s*;\s*$)");
            std::istringstream in(hlsl.substr(begin, end - begin));
            std::string line;
            while (std::getline(in, line))
            {
                std::smatch m;
                if (!std::regex_match(line, m, re)) return false; // unknown shape: leave the program alone
                out.push_back({m[1].str(), m[2].str(), m[3].str()});
            }
            return true;
        }
        bool IsVarying(const IoMember& m) { return m.semantic.rfind("TEXCOORD", 0) == 0; }
        int Slots(const IoMember& m) // registers a member takes (matrix columns x array size)
        {
            int n = 1;
            static const std::regex mat(R"(\bfloat(\d)x\d\b)");
            std::smatch s;
            if (std::regex_search(m.prefix, s, mat)) n = s[1].str()[0] - '0';
            static const std::regex arr(R"(\[(\d+)\])");
            for (auto it = std::sregex_iterator(m.name.begin(), m.name.end(), arr); it != std::sregex_iterator(); ++it) n *= std::max(1, atoi((*it)[1].str().c_str()));
            return n;
        }
    }

    bool LinkVaryings(const Program& vs, Program& ps)
    {
        std::vector<IoMember> vout, pin;
        size_t vb = 0, ve = 0, pb = 0, pe = 0;
        if (!IoStruct(vs.hlsl, "SPIRV_Cross_Output", vout, vb, ve) || !IoStruct(ps.hlsl, "SPIRV_Cross_Input", pin, pb, pe)) return false;
        // Already the same layout (the common case): nothing to do, the cached bytecode stays valid.
        {
            std::vector<const IoMember*> a, b;
            for (const IoMember& m : vout) if (IsVarying(m)) a.push_back(&m);
            for (const IoMember& m : pin) if (IsVarying(m)) b.push_back(&m);
            bool same = a.size() == b.size();
            for (size_t i = 0; same && i < a.size(); ++i) same = a[i]->name == b[i]->name && a[i]->semantic == b[i]->semantic;
            if (same) return false;
        }
        std::string body;
        int next = 0, filler = 0;
        std::set<std::string> done;
        for (const IoMember& v : vout)
        {
            if (!IsVarying(v)) continue;
            next = std::max(next, atoi(v.semantic.c_str() + 8) + Slots(v));
            auto it = std::find_if(pin.begin(), pin.end(), [&](const IoMember& p) { return IsVarying(p) && p.name == v.name; });
            if (it != pin.end()) body += "    " + it->prefix + it->name + " : " + v.semantic + ";\n", done.insert(v.name);
            else
            {
                // Not read by the fragment program: a placeholder keeps the registers after it in place.
                std::string name = "iris_link" + std::to_string(filler++);
                if (size_t br = v.name.find('['); br != std::string::npos) name += v.name.substr(br);
                body += "    " + v.prefix + name + " : " + v.semantic + ";\n";
            }
        }
        for (const IoMember& p : pin) // read but never written by the vertex program (undefined in GLSL too)
            if (IsVarying(p) && !done.count(p.name))
            {
                body += "    " + p.prefix + p.name + " : TEXCOORD" + std::to_string(next) + ";\n";
                next += Slots(p);
            }
        for (const IoMember& p : pin)
            if (!IsVarying(p)) body += "    " + p.prefix + p.name + " : " + p.semantic + ";\n";
        ps.hlsl.replace(pb, pe - pb, body);
        return true;
    }

    namespace
    {
        bool Fxc(const std::string& hlsl, const Program& p, std::string& blob, std::string& error)
        {
            const char* target = p.stage == Stage::Vertex ? "vs_5_0" : p.stage == Stage::Fragment ? "ps_5_0" : "cs_5_0";
            ID3DBlob* code = nullptr;
            ID3DBlob* err = nullptr;
            HRESULT hr = D3DCompile(hlsl.data(), hlsl.size(), p.path.c_str(), nullptr, nullptr, "main", target,
                                    D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &code, &err);
            error.clear();
            if (err)
            {
                error.assign((const char*)err->GetBufferPointer(), err->GetBufferSize());
                err->Release();
            }
            if (FAILED(hr) || !code) return false;
            blob.assign((const char*)code->GetBufferPointer(), code->GetBufferSize());
            code->Release();
            return true;
        }

        // ".Sample(s, uv)" -> ".SampleLevel(s, uv, 0.0)", ".SampleCmp(" -> ".SampleCmpLevelZero(": no gradients, so FXC
        // can keep loops dynamic. Same result for textures without mip levels (all full-screen pass inputs).
        std::string WithoutGradients(const std::string& hlsl)
        {
            std::string out;
            out.reserve(hlsl.size() + 1024);
            size_t i = 0;
            while (i < hlsl.size())
            {
                if (hlsl.compare(i, 11, ".SampleCmp(") == 0)
                {
                    out += ".SampleCmpLevelZero(";
                    i += 11;
                    continue;
                }
                if (hlsl.compare(i, 8, ".Sample(") == 0)
                {
                    size_t j = i + 8;
                    int depth = 1;
                    while (j < hlsl.size() && depth > 0)
                    {
                        if (hlsl[j] == '(') ++depth;
                        else if (hlsl[j] == ')') --depth;
                        ++j;
                    }
                    if (depth != 0) { out.append(hlsl, i, std::string::npos); break; }
                    // j is past the closing parenthesis
                    out += ".SampleLevel(" + WithoutGradients(hlsl.substr(i + 8, j - 1 - (i + 8))) + ", 0.0)";
                    i = j;
                    continue;
                }
                out += hlsl[i++];
            }
            return out;
        }
    }

    bool CompileHlsl(const Program& p, std::string& blob, std::string& error)
    {
        if (Fxc(p.hlsl, p, blob, error)) return true;
        // X3511 = a loop with implicit-LOD sampling can't be unrolled.
        if (p.stage == Stage::Fragment && error.find("X3511") != std::string::npos)
            return Fxc(WithoutGradients(p.hlsl), p, blob, error);
        return false;
    }

    void Shutdown()
    {
        if (g_initialized) glslang::FinalizeProcess();
    }
}
