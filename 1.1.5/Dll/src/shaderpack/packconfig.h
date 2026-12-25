// Shader pack configuration: options (#define lines with //[values]), shaders.properties (with its own
// #if blocks), render target settings from the programs (const colortexNFormat / Clear / MipmapEnabled ...)
// and custom uniform expressions (uniform.float.x = smooth(...)).
#pragma once
#include <functional>
#include <map>
#include <string>
#include <vector>
#include "packsource.h"

namespace ShaderPack
{
    // ---- expressions (OptiFine custom uniform syntax, also used for #if in properties) ------------------
    // Variables resolve through the callback (unknown = 0). Supports + - * / %, comparisons, && || !,
    // ?:-free functions: if, smooth, in, between, equals, abs, sqrt, min, max, clamp, pow, exp, log, sin, cos,
    // tan, floor, ceil, frac, signum, step, fmod, hypot, torad, todeg, random. "a.x" members go to the callback.
    struct ExprContext
    {
        std::function<bool(const std::string&, double&)> lookup;
        std::function<double(int id, double target, double up, double down)> smooth; // fades per call site
    };
    bool EvalExpr(const std::string& text, const ExprContext& ctx, double& out, std::string* error = nullptr);

    struct CustomUniform
    {
        std::string type;  // float, int, bool, vec2, vec3, vec4
        std::string name;
        std::string expr;  // vectors: "vec3(a, b, c)"
        bool isVariable;   // variable.* = helper, not sent to shaders
    };

    struct Option
    {
        std::string name;
        std::string value;       // "" for a boolean toggle
        bool toggle = false;     // #define NAME / //#define NAME
        bool enabled = true;     // toggles: not commented out
        std::vector<std::string> values; // //[a b c]
    };

    // shaders.properties "image.<name> = <sampler> <format> <internalFormat> <pixelType> <clear> <relative> <x> [y [z]]"
    struct CustomImage
    {
        std::string name, sampler, internalFormat;
        bool clear = false;
        int size[3] = {1, 0, 0}; // y = 0: 1D, z = 0: 2D
    };

    struct BufferSettings
    {
        std::string format = "RGBA8"; // GL internal format name
        bool clear = true;
        float clearColor[4] = {0, 0, 0, 0};
        bool clearColorSet = false;
        bool mipmap = false;
        float scaleX = 1.f, scaleY = 1.f; // size.buffer as fraction of the screen
    };

    struct Config
    {
        std::map<std::string, Option> options;         // by name
        std::vector<std::string> optionOrder;
        std::map<std::string, std::string> props;       // active shaders.properties key = value (after #if)
        std::vector<CustomUniform> customUniforms;      // in file order
        std::map<int, BufferSettings> colortex;         // index -> settings
        std::map<std::string, std::string> constants;   // other "const ... name = value;" pipeline constants
        std::map<std::string, std::string> profiles;    // profile.NAME -> "A=1 !B C ..."
        // block.properties (Iris mc_Entity ids), evaluated with a pre-1.13 MC_VERSION: Bedrock 1.1.5's block names
        // are Java 1.12's (tallgrass, leaves, double_plant, red_flower). Key = "name" (first id that lists it) and
        // every full token as written ("double_plant:half=upper").
        std::map<std::string, int> blockIds;
        std::vector<CustomImage> images;                // Iris custom images (active branches)
        std::map<std::string, int> itemIds; // item.properties (heldItemId, currentRenderedItemId), names without minecraft:

        bool ProgramEnabled(const std::string& world, const std::string& program) const;
        float ProgramScale(const std::string& program) const; // scale.<program>, default 1
        std::string Prop(const std::string& key, const std::string& def = "") const;
        float ConstFloat(const std::string& name, float def) const;
    };

    // Reads options from every program-reachable source file, then shaders.properties evaluated with them.
    // `overrides` = option name -> value ("true"/"false" for toggles), applied on top of the pack defaults.
    bool LoadConfig(const Source& src, const std::string& world, const std::map<std::string, std::string>& overrides, Config& out, std::string& error);

    // Resolve a profile into the explicit options using one source scan.
    bool LoadProfile(const Source& src, const std::string& world, const std::string& profile,
                     std::map<std::string, std::string>& overrides, Config& out, std::string& error);

    // Rewrites the option #define lines of a program source according to `overrides` (what OptiFine/Iris do
    // when the user changes a setting).
    void ApplyOptionOverrides(std::string& source, const std::map<std::string, std::string>& overrides);

    // Option values of an OptiFine profile ("A=1 !B C profile.OTHER"; toggles become "true"/"false").
    std::map<std::string, std::string> ResolveProfile(const Config& cfg, const std::string& name);
}
