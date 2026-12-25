// Shader pack program translation: OptiFine/Iris GLSL (any #version, compatibility built-ins) -> core GLSL ->
// SPIR-V (glslang) -> HLSL shader model 5 (SPIRV-Cross), with the reflection needed to bind it in D3D11.
// The pack's code is not edited: the rewrites are the generic ones a Java shader loader applies to every pack
// (legacy built-ins mapped to uniforms/attributes, gl_FragData to outputs, render target directives).
#pragma once
#include <map>
#include <string>
#include <vector>
#include "packsource.h"

namespace ShaderPack
{
    enum class Stage { Vertex, Fragment, Compute };

    struct Define { std::string name, value; };

    struct UniformMember
    {
        std::string name;   // as written in the pack (iris_* for mapped built-ins)
        uint32_t offset;    // byte offset in the cbuffer (std140 layout from SPIR-V)
        uint32_t size;      // bytes
        uint32_t arraySize; // 0 = not an array
        char base;          // 'f' float, 'i' int, 'u' uint, 'b' bool (4 bytes)
        uint32_t vecsize;   // components per column
        uint32_t columns;   // 1 = scalar/vector
        uint32_t matrixStride, arrayStride;
    };

    struct TextureBinding
    {
        std::string name;   // sampler name in the pack, e.g. "colortex0", "depthtex0", "noisetex"
        uint32_t slot;      // t# and s# register
        bool shadowCompare; // sampler2DShadow
    };

    struct VertexInput { std::string name; uint32_t location; };

    struct ImageBinding { std::string name; uint32_t slot; }; // image2D/3D uniform -> u# register (Iris custom images)
    const uint32_t kImageSlotBase = 4; // u registers start above the render targets (the output merger shares the slots)

    struct Program
    {
        std::string path;                     // "world0/composite5.fsh"
        Stage stage = Stage::Fragment;
        std::string hlsl;                     // translated source (entry point "main")
        std::vector<int> drawBuffers;         // fragment: output i -> colortex index (DRAWBUFFERS / RENDERTARGETS)
        std::vector<UniformMember> uniforms;  // members of cbuffer IrisUniforms : register(b0)
        uint32_t uniformBufferSize = 0;
        std::vector<TextureBinding> textures;
        std::vector<VertexInput> inputs;      // vertex stage attributes
        std::vector<std::pair<std::string, std::string>> uniformDefaults; // "uniform bool x = false;" initializers
        std::map<std::string, std::string> constants; // "const int shadowMapResolution = 2048;" after preprocessing (active branches only)
        std::string error;                    // empty = ok
        std::vector<ImageBinding> images;     // custom images written with imageStore
    };

    // Loads, preprocesses and translates one program file. Returns false (and fills error) on failure.
    // `overrides` = option name -> value, applied to the option #define / const lines of every file read.
    // `geometry` = a program fed with the game's world geometry (shadow pass): gl_Vertex is the chunk-local
    // position scaled and offset by a per-draw iris_Chunk input (origin relative to the camera, scale), and
    // the fragment stage gets Iris's alpha test (discard when output 0 alpha < uniform iris_alphaTestRef).
    // geometry 2 = entity model parts instead (per-draw matrix, light and dye colour as instance data).
    bool Translate(const Source& src, const std::string& path, Stage stage, const std::vector<Define>& defines, Program& out,
                   const std::map<std::string, std::string>& overrides = {}, int geometry = 0);

    // GLSL links varyings by name, D3D by register order: rewrites the fragment program's input struct to the vertex
    // program's output layout (same order and semantics, placeholders for outputs it doesn't read). Packs that
    // declare their varyings in a different order per stage (Sildur's) otherwise read each other's values.
    // Returns true when the fragment HLSL was changed. Call before compiling the fragment program.
    bool LinkVaryings(const Program& vs, Program& ps);

    // D3DCompile of the translated HLSL; blob receives the bytecode.
    bool CompileHlsl(const Program& p, std::string& blob, std::string& error);

    void Shutdown(); // glslang process teardown (on unload)
}
