#include "packconfig.h"
#include <set>
#include <functional>
#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstring>
#include <cstdlib>
#include <regex>
#include <sstream>

namespace ShaderPack
{
    // ==== expression evaluator =================================================================================
    namespace
    {
        struct Parser
        {
            const std::string& s;
            const ExprContext& ctx;
            size_t i = 0;
            std::string err;
            int smoothCounter = 1000;

            void Skip() { while (i < s.size() && (s[i] == ' ' || s[i] == '\t')) ++i; }
            bool Eat(const char* t)
            {
                Skip();
                size_t n = strlen(t);
                if (s.compare(i, n, t) == 0)
                {
                    // don't split "<=" into "<" or "&&" into "&"
                    if (n == 1 && i + 1 < s.size() && ((t[0] == '<' || t[0] == '>' || t[0] == '=' || t[0] == '!') && s[i + 1] == '=')) return false;
                    i += n;
                    return true;
                }
                return false;
            }
            static bool Truthy(double v) { return v != 0.0; }

            double Ternary() { return Or(); }
            double Or()
            {
                double v = And();
                while (Eat("||")) { double r = And(); v = (Truthy(v) || Truthy(r)) ? 1 : 0; }
                return v;
            }
            double And()
            {
                double v = Cmp();
                while (Eat("&&")) { double r = Cmp(); v = (Truthy(v) && Truthy(r)) ? 1 : 0; }
                return v;
            }
            double Cmp()
            {
                double v = Add();
                for (;;)
                {
                    if (Eat("==")) v = v == Add();
                    else if (Eat("!=")) v = v != Add();
                    else if (Eat("<=")) v = v <= Add();
                    else if (Eat(">=")) v = v >= Add();
                    else if (Eat("<")) v = v < Add();
                    else if (Eat(">")) v = v > Add();
                    else return v;
                }
            }
            double Add()
            {
                double v = Mul();
                for (;;)
                {
                    if (Eat("+")) v += Mul();
                    else if (Eat("-")) v -= Mul();
                    else return v;
                }
            }
            double Mul()
            {
                double v = Unary();
                for (;;)
                {
                    if (Eat("*")) v *= Unary();
                    else if (Eat("/")) { double d = Unary(); v = d != 0 ? v / d : 0; }
                    else if (Eat("%")) { double d = Unary(); v = d != 0 ? std::fmod(v, d) : 0; }
                    else return v;
                }
            }
            double Unary()
            {
                if (Eat("!")) return Truthy(Unary()) ? 0 : 1;
                if (Eat("-")) return -Unary();
                if (Eat("+")) return Unary();
                return Primary();
            }
            double Primary()
            {
                Skip();
                if (i >= s.size()) { err = "unexpected end"; return 0; }
                if (Eat("("))
                {
                    double v = Ternary();
                    if (!Eat(")")) err = "missing )";
                    return v;
                }
                char c = s[i];
                if ((c >= '0' && c <= '9') || c == '.')
                {
                    const char* start = s.c_str() + i;
                    char* end = nullptr;
                    double v = std::strtod(start, &end);
                    i += end - start;
                    while (i < s.size() && (s[i] == 'f' || s[i] == 'F' || s[i] == 'u' || s[i] == 'U' || s[i] == 'L')) ++i;
                    return v;
                }
                if (std::isalpha((unsigned char)c) || c == '_')
                {
                    size_t start = i;
                    while (i < s.size() && (std::isalnum((unsigned char)s[i]) || s[i] == '_' || s[i] == '.')) ++i;
                    std::string name = s.substr(start, i - start);
                    Skip();
                    if (i < s.size() && s[i] == '(') { ++i; return Call(name, start); }
                    if (name == "true") return 1;
                    if (name == "false") return 0;
                    if (name == "pi" || name == "PI") return 3.14159265358979;
                    double v = 0;
                    if (ctx.lookup) ctx.lookup(name, v);
                    return v;
                }
                err = std::string("unexpected '") + c + "'";
                ++i;
                return 0;
            }
            double Call(const std::string& fn, size_t pos)
            {
                std::vector<double> a;
                Skip();
                if (!Eat(")"))
                {
                    for (;;)
                    {
                        a.push_back(Ternary());
                        if (Eat(",")) continue;
                        if (!Eat(")")) err = "missing ) after " + fn;
                        break;
                    }
                }
                auto arg = [&](size_t k, double d = 0) { return k < a.size() ? a[k] : d; };
                if (fn == "if")
                {
                    for (size_t k = 0; k + 1 < a.size(); k += 2)
                        if (Truthy(a[k])) return a[k + 1];
                    return a.size() % 2 ? a.back() : 0;
                }
                if (fn == "smooth")
                {
                    // smooth([id,] value, [up, [down]]): with 4 args the first is the id.
                    int id;
                    double v, up, down;
                    if (a.size() >= 4) id = (int)a[0], v = a[1], up = a[2], down = a[3];
                    else id = smoothCounter++ + (int)pos * 7919, v = arg(0), up = arg(1, 1), down = arg(2, up);
                    return ctx.smooth ? ctx.smooth(id, v, up, down) : v;
                }
                if (fn == "in")
                {
                    for (size_t k = 1; k < a.size(); ++k) if (a[0] == a[k]) return 1;
                    return 0;
                }
                if (fn == "between") return arg(0) >= arg(1) && arg(0) <= arg(2);
                if (fn == "equals") return std::fabs(arg(0) - arg(1)) <= arg(2);
                if (fn == "abs") return std::fabs(arg(0));
                if (fn == "sqrt") return std::sqrt(std::max(0.0, arg(0)));
                if (fn == "min") { double m = arg(0); for (double x : a) m = std::min(m, x); return m; }
                if (fn == "max") { double m = arg(0); for (double x : a) m = std::max(m, x); return m; }
                if (fn == "clamp") return std::min(std::max(arg(0), arg(1)), arg(2));
                if (fn == "pow") return std::pow(arg(0), arg(1));
                if (fn == "exp") return std::exp(arg(0));
                if (fn == "log") return arg(0) > 0 ? std::log(arg(0)) : 0;
                if (fn == "sin") return std::sin(arg(0));
                if (fn == "cos") return std::cos(arg(0));
                if (fn == "tan") return std::tan(arg(0));
                if (fn == "asin") return std::asin(arg(0));
                if (fn == "acos") return std::acos(arg(0));
                if (fn == "atan") return a.size() > 1 ? std::atan2(arg(0), arg(1)) : std::atan(arg(0));
                if (fn == "floor") return std::floor(arg(0));
                if (fn == "ceil") return std::ceil(arg(0));
                if (fn == "frac") return arg(0) - std::floor(arg(0));
                if (fn == "fmod") return arg(1) != 0 ? std::fmod(arg(0), arg(1)) : 0;
                if (fn == "signum") return arg(0) > 0 ? 1 : arg(0) < 0 ? -1 : 0;
                if (fn == "step") return arg(1) >= arg(0) ? 1 : 0;
                if (fn == "hypot") return std::hypot(arg(0), arg(1));
                if (fn == "torad") return arg(0) * 3.14159265358979 / 180.0;
                if (fn == "todeg") return arg(0) * 180.0 / 3.14159265358979;
                if (fn == "random") return (double)std::rand() / RAND_MAX;
                if (fn == "defined") return 0; // handled before evaluation in #if
                err = "unknown function " + fn;
                return 0;
            }
        };
    }

    bool EvalExpr(const std::string& text, const ExprContext& ctx, double& out, std::string* error)
    {
        Parser p{text, ctx};
        out = p.Ternary();
        p.Skip();
        if (p.err.empty() && p.i < text.size()) p.err = "trailing text";
        if (error) *error = p.err;
        return p.err.empty();
    }

    // ==== helpers ===============================================================================================
    namespace
    {
        std::string Trim(const std::string& s)
        {
            size_t a = s.find_first_not_of(" \t\r\n"), b = s.find_last_not_of(" \t\r\n");
            return a == std::string::npos ? std::string() : s.substr(a, b - a + 1);
        }

        // Preprocessor-style #if evaluation over a macro table.
        struct Macros
        {
            std::map<std::string, std::string> defs;

            bool Eval(std::string expr) const
            {
                static const std::regex re(R"(\bdefined\s*(\(\s*(\w+)\s*\)|(\w+)))");
                std::string r;
                size_t last = 0;
                for (auto it = std::sregex_iterator(expr.begin(), expr.end(), re); it != std::sregex_iterator(); ++it)
                {
                    r.append(expr, last, it->position() - last);
                    std::string name = (*it)[2].matched ? (*it)[2].str() : (*it)[3].str();
                    r += defs.count(name) ? " 1 " : " 0 ";
                    last = it->position() + it->length();
                }
                r.append(expr, last, std::string::npos);
                ExprContext ctx;
                int depth = 0;
                ctx.lookup = [&](const std::string& n, double& v) {
                    auto it = defs.find(n);
                    if (it == defs.end() || depth > 16) return false;
                    ++depth;
                    double inner = 0;
                    EvalExpr(it->second.empty() ? "1" : it->second, ctx, inner);
                    --depth;
                    v = inner;
                    return true;
                };
                double v = 0;
                EvalExpr(r, ctx, v);
                return v != 0;
            }
        };

        // Runs #if/#ifdef/#else/#define over text lines; returns the active non-directive lines.
        std::vector<std::string> Preprocess(const std::string& text, Macros& m)
        {
            std::vector<std::string> out;
            struct Frame { bool parentActive, active, taken; };
            std::vector<Frame> stack;
            auto active = [&] { return stack.empty() || stack.back().active; };
            std::istringstream in(text);
            std::string line, pending;
            while (std::getline(in, line))
            {
                if (!line.empty() && line.back() == '\r') line.pop_back();
                if (!line.empty() && line.back() == '\\') { pending += line.substr(0, line.size() - 1); continue; }
                line = pending + line;
                pending.clear();
                std::string t = Trim(line);
                if (!t.empty() && t[0] == '#')
                {
                    std::string d = t.substr(1);
                    size_t sp = d.find_first_of(" \t(");
                    std::string kw = d.substr(0, sp), rest = sp == std::string::npos ? "" : Trim(d.substr(sp));
                    if (kw == "if" || kw == "ifdef" || kw == "ifndef")
                    {
                        bool parent = active();
                        bool cond = kw == "if" ? m.Eval(rest) : kw == "ifdef" ? m.defs.count(rest) != 0 : m.defs.count(rest) == 0;
                        stack.push_back({parent, parent && cond, parent && cond});
                    }
                    else if (kw == "elif" && !stack.empty())
                    {
                        Frame& f = stack.back();
                        bool cond = f.parentActive && !f.taken && m.Eval(rest);
                        f.active = cond;
                        f.taken = f.taken || cond;
                    }
                    else if (kw == "else" && !stack.empty())
                    {
                        Frame& f = stack.back();
                        f.active = f.parentActive && !f.taken;
                        f.taken = true;
                    }
                    else if (kw == "endif" && !stack.empty()) stack.pop_back();
                    else if (kw == "define" && active())
                    {
                        size_t s2 = rest.find_first_of(" \t");
                        m.defs[rest.substr(0, s2)] = s2 == std::string::npos ? "" : Trim(rest.substr(s2));
                    }
                    else if (kw == "undef" && active()) m.defs.erase(rest);
                    continue; // "# comment" lines in properties fall through here too
                }
                if (active()) out.push_back(line);
            }
            return out;
        }

        void CollectFiles(const Source& src, std::vector<std::string>& files) { files = src.List(); }

        int ColortexIndex(const std::string& name)
        {
            static const std::map<std::string, int> legacy = {{"gcolor", 0}, {"gdepth", 1}, {"gnormal", 2}, {"composite", 3},
                                                              {"gaux1", 4}, {"gaux2", 5}, {"gaux3", 6}, {"gaux4", 7}};
            if (name.rfind("colortex", 0) == 0) return std::atoi(name.c_str() + 8);
            auto it = legacy.find(name);
            return it == legacy.end() ? -1 : it->second;
        }
    }

    // ==== Config ================================================================================================
    bool Config::ProgramEnabled(const std::string& world, const std::string& program) const
    {
        auto it = props.find("program." + world + "/" + program + ".enabled");
        if (it == props.end()) it = props.find("program." + program + ".enabled");
        if (it == props.end()) return true;
        std::string v = Trim(it->second);
        if (v == "false") return false;
        if (v == "true") return true;
        // OptiFine / Iris: option names are values here, a toggle is true or false ("SHADOW && MULTICOLORED_BLOCKLIGHT",
        // Sildur's "Bloom || Godrays"); as empty #if macros they read as nothing and every such program was off.
        Macros m;
        for (const auto& [n, o] : options)
            m.defs[n] = !o.toggle ? o.value : o.enabled ? "1" : "0";
        return m.Eval(v);
    }

    float Config::ProgramScale(const std::string& program) const
    {
        auto it = props.find("scale." + program);
        if (it == props.end()) return 1.f;
        float v = (float)std::atof(it->second.c_str());
        return v > 0.f && v <= 1.f ? v : 1.f;
    }

    std::string Config::Prop(const std::string& key, const std::string& def) const
    {
        auto it = props.find(key);
        return it == props.end() ? def : it->second;
    }

    float Config::ConstFloat(const std::string& name, float def) const
    {
        auto it = constants.find(name);
        return it == constants.end() ? def : (float)std::atof(it->second.c_str());
    }

    void ApplyOptionOverrides(std::string& source, const std::map<std::string, std::string>& overrides)
    {
        if (overrides.empty()) return;
        static const std::regex defRe(R"(^([ \t]*)(//[ \t]*)?#define[ \t]+(\w+)([ \t]+([^ \t/\r\n]+))?(.*)$)");
        static const std::regex constRe(R"(^([ \t]*const[ \t]+\w+[ \t]+)(\w+)([ \t]*=[ \t]*)([^;]+)(;.*)$)");
        std::istringstream in(source);
        std::string line, out;
        while (std::getline(in, line))
        {
            // CRLF files: ECMAScript '.' does not match '\r', so no line would match.
            if (!line.empty() && line.back() == '\r') line.pop_back();
            std::smatch m;
            if (line.find("#define") != std::string::npos && std::regex_match(line, m, defRe))
            {
                auto it = overrides.find(m[3].str());
                if (it != overrides.end())
                {
                    if (!m[4].matched) // toggle
                        line = m[1].str() + (it->second == "false" ? "//" : "") + "#define " + m[3].str() + m[6].str();
                    else if (!m[2].matched)
                        line = m[1].str() + "#define " + m[3].str() + " " + it->second + m[6].str();
                }
            }
            else if (line.find("const") != std::string::npos && std::regex_match(line, m, constRe))
            {
                auto it = overrides.find(m[2].str());
                if (it != overrides.end()) line = m[1].str() + m[2].str() + m[3].str() + it->second + m[5].str();
            }
            out += line + "\n";
        }
        source.swap(out);
    }

    std::map<std::string, std::string> ResolveProfile(const Config& cfg, const std::string& name)
    {
        std::map<std::string, std::string> out;
        std::set<std::string> seen;
        // Breadth of references is small; later entries override earlier ones like OptiFine applies them in order.
        std::function<void(const std::string&)> apply = [&](const std::string& profile) {
            if (!seen.insert(profile).second) return;
            auto it = cfg.profiles.find(profile);
            if (it == cfg.profiles.end()) return;
            std::istringstream in(it->second);
            std::string tok;
            while (in >> tok)
            {
                if (tok.rfind("profile.", 0) == 0) apply(tok.substr(8));
                else if (tok.rfind("program.", 0) == 0) continue; // program toggles: not supported as overrides
                else if (size_t eq = tok.find('='); eq != std::string::npos) out[tok.substr(0, eq)] = tok.substr(eq + 1);
                else if (tok[0] == '!') out[tok.substr(1)] = "false";
                else out[tok] = "true";
            }
        };
        apply(name);
        return out;
    }

    static void ScanConfig(const Source& src, Config& out)
    {
        out = Config{};
        std::vector<std::string> files;
        CollectFiles(src, files);

        // Options: first definition in any source file, like OptiFine's option scan.
        static const std::regex defRe(R"(^[ \t]*(//)?[ \t]*#define[ \t]+(\w+)(?:[ \t]+([^ \t/\r\n]+))?[ \t]*(?://[ \t]*\[(.*?)\])?)");
        static const std::regex constRe(R"(^[ \t]*const[ \t]+(?:int|float|bool)[ \t]+(\w+)[ \t]*=[ \t]*([^;]+);[ \t]*(?://[ \t]*\[(.*?)\])?)");
        static const std::regex fmtRe(R"(const\s+int\s+(\w+)Format\s*=\s*(\w+)\s*;)");
        static const std::regex clearRe(R"(const\s+bool\s+(\w+)Clear\s*=\s*(true|false)\s*;)");
        static const std::regex clearColorRe(R"(const\s+vec4\s+(\w+)ClearColor\s*=\s*vec4\s*\(([^)]*)\)\s*;)");
        static const std::regex mipRe(R"(const\s+bool\s+(\w+)MipmapEnabled\s*=\s*(true|false)\s*;)");
        for (const std::string& f : files)
        {
            // Any source a program can #include (Sildur's keeps its options in shaders.settings), not data files.
            const size_t dot = f.find_last_of('.'), slash = f.find_last_of('/');
            if (dot == std::string::npos || (slash != std::string::npos && dot < slash)) continue;
            std::string ext = f.substr(dot + 1);
            for (char& c : ext) c = (char)std::tolower((unsigned char)c);
            static const std::set<std::string> kData = {"png", "jpg", "jpeg", "tga", "bmp", "dat", "bin", "raw", "lang",
                                                        "properties", "json", "md", "txt", "mcmeta", "zip", "ogg", "wav"};
            if (kData.count(ext)) continue;
            std::string text;
            if (!src.Read(f, text)) continue;
            std::istringstream in(text);
            std::string line;
            while (std::getline(in, line))
            {
                std::smatch m;
                if (line.find("#define") != std::string::npos && std::regex_search(line, m, defRe))
                {
                    std::string name = m[2].str();
                    bool hasList = m[4].matched;
                    bool toggle = !m[3].matched;
                    if ((hasList || toggle) && !out.options.count(name) && name.find("_GLSL") == std::string::npos)
                    {
                        Option o;
                        o.name = name;
                        o.toggle = toggle;
                        o.enabled = !m[1].matched;
                        o.value = toggle ? "" : m[3].str();
                        if (hasList)
                        {
                            std::istringstream vs(m[4].str());
                            std::string v;
                            while (vs >> v) o.values.push_back(v);
                        }
                        if (!toggle && m[1].matched) continue; // commented-out value define: not an option
                        out.options[name] = o;
                        out.optionOrder.push_back(name);
                    }
                }
                else if (line.find("const") != std::string::npos && std::regex_search(line, m, constRe))
                {
                    std::string name = m[1].str();
                    if (!out.constants.count(name)) out.constants[name] = Trim(m[2].str());
                    if (m[3].matched && !out.options.count(name))
                    {
                        Option o;
                        o.name = name;
                        o.value = Trim(m[2].str());
                        std::istringstream vs(m[3].str());
                        std::string v;
                        while (vs >> v) o.values.push_back(v);
                        out.options[name] = o;
                        out.optionOrder.push_back(name);
                    }
                }
            }
            if (text.find("const") == std::string::npos) continue;
            // Render target settings (often inside /* */ blocks, which OptiFine reads anyway).
            for (auto it = std::sregex_iterator(text.begin(), text.end(), fmtRe); it != std::sregex_iterator(); ++it)
                if (int i = ColortexIndex((*it)[1].str()); i >= 0) out.colortex[i].format = (*it)[2].str();
            for (auto it = std::sregex_iterator(text.begin(), text.end(), clearRe); it != std::sregex_iterator(); ++it)
                if (int i = ColortexIndex((*it)[1].str()); i >= 0) out.colortex[i].clear = (*it)[2].str() == "true";
            for (auto it = std::sregex_iterator(text.begin(), text.end(), mipRe); it != std::sregex_iterator(); ++it)
                if (int i = ColortexIndex((*it)[1].str()); i >= 0) out.colortex[i].mipmap = (*it)[2].str() == "true";
            for (auto it = std::sregex_iterator(text.begin(), text.end(), clearColorRe); it != std::sregex_iterator(); ++it)
                if (int i = ColortexIndex((*it)[1].str()); i >= 0)
                {
                    BufferSettings& b = out.colortex[i];
                    std::istringstream vs((*it)[2].str());
                    std::string v;
                    int k = 0;
                    while (k < 4 && std::getline(vs, v, ',')) b.clearColor[k++] = (float)std::atof(v.c_str());
                    if (k == 1) b.clearColor[1] = b.clearColor[2] = b.clearColor[3] = b.clearColor[0];
                    b.clearColorSet = true;
                }
        }
    }

    static bool EvaluateConfig(const Source& src, const std::string& world, const std::map<std::string, std::string>& overrides, Config& out, std::string& error)
    {
        for (const auto& [name, value] : overrides)
        {
            auto it = out.options.find(name);
            if (it == out.options.end()) continue;
            if (it->second.toggle) it->second.enabled = value != "false";
            else it->second.value = value;
        }

        // shaders.properties, evaluated with the options + loader macros.
        std::string text;
        if (!src.Read("shaders.properties", text)) return true; // optional file
        Macros m;
        for (const auto& [n, o] : out.options)
            if (!o.toggle) m.defs[n] = o.value;
            else if (o.enabled) m.defs[n] = "";
        m.defs["MC_VERSION"] = "12100";
        m.defs["MC_GL_VERSION"] = "460";
        m.defs["MC_GLSL_VERSION"] = "460";
        m.defs["IS_IRIS"] = "";
        m.defs["IRIS_FEATURE_CUSTOM_IMAGES"] = "";
        m.defs["MC_OS_WINDOWS"] = "";
        m.defs[world == "world-1" ? "NETHER" : world == "world1" ? "END" : "OVERWORLD"] = "";
        for (const std::string& line : Preprocess(text, m))
        {
            size_t eq = line.find('=');
            if (eq == std::string::npos) continue;
            std::string key = Trim(line.substr(0, eq)), value = Trim(line.substr(eq + 1));
            if (key.empty() || key[0] == '#') continue;
            out.props[key] = value;
            if (key.rfind("uniform.", 0) == 0 || key.rfind("variable.", 0) == 0)
            {
                size_t d1 = key.find('.'), d2 = key.find('.', d1 + 1);
                if (d2 == std::string::npos) continue;
                out.customUniforms.push_back({key.substr(d1 + 1, d2 - d1 - 1), key.substr(d2 + 1), value, key[0] == 'v'});
            }
            else if (key.rfind("profile.", 0) == 0) out.profiles[key.substr(8)] = value;
            else if (key.rfind("image.", 0) == 0)
            {
                CustomImage im;
                im.name = key.substr(6);
                std::string format, type, clear, relative;
                std::istringstream vs(value);
                vs >> im.sampler >> format >> im.internalFormat >> type >> clear >> relative;
                im.clear = clear == "true";
                // Sizes may be option names (Complementary: "COLORED_LIGHTING 64 COLORED_LIGHTING").
                std::string tok;
                for (int i = 0; i < 3 && vs >> tok; ++i)
                {
                    auto d = m.defs.find(tok);
                    im.size[i] = std::atoi((d != m.defs.end() ? d->second : tok).c_str());
                }
                if (relative != "true" && im.size[0] > 0) out.images.push_back(im); // screen-relative images: not supported
            }
            else if (key.rfind("size.buffer.", 0) == 0)
            {
                int idx = ColortexIndex(key.substr(12));
                std::istringstream vs(value);
                float w = 1, h = 1;
                vs >> w >> h;
                if (idx >= 0 && w > 0 && w <= 1 && h > 0 && h <= 1) out.colortex[idx].scaleX = w, out.colortex[idx].scaleY = h;
            }
        }
        // block.properties: same macros, legacy names.
        std::string blocks;
        if (src.Read("block.properties", blocks))
        {
            m.defs["MC_VERSION"] = "11202";
            // A bare name may be listed with states under several ids ("grass:snowy=true" then "grass:snowy=false"):
            // the plain token wins, then default-looking states (=false, half=lower, level=0), then the first.
            std::map<std::string, int> rank;
            auto put = [&](const std::string& name, int id, int r) {
                auto it = rank.find(name);
                if (it != rank.end() && it->second <= r) return;
                rank[name] = r;
                out.blockIds[name] = id;
            };
            for (const std::string& line : Preprocess(blocks, m))
            {
                size_t eq = line.find('=');
                if (eq == std::string::npos) continue;
                const std::string key = Trim(line.substr(0, eq));
                if (key.rfind("block.", 0) != 0) continue;
                const int id = std::atoi(key.c_str() + 6);
                if (id <= 0) continue;
                std::istringstream names(line.substr(eq + 1));
                std::string token;
                while (names >> token)
                {
                    if (token.rfind("minecraft:", 0) == 0) token = token.substr(10);
                    const size_t colon = token.find(':');
                    put(token, id, 0);
                    if (colon == std::string::npos) continue;
                    const bool plainDefault = token.find("=false") != std::string::npos || token.find("half=lower") != std::string::npos ||
                                              token.find("=0") != std::string::npos;
                    put(token.substr(0, colon), id, plainDefault ? 1 : 2);
                }
            }
        }
        // item.properties: item.<id>=names (states don't apply to items; the first id listed for a name wins).
        std::string items;
        if (src.Read("item.properties", items))
        {
            for (const std::string& line : Preprocess(items, m))
            {
                size_t eq = line.find('=');
                if (eq == std::string::npos) continue;
                const std::string key = Trim(line.substr(0, eq));
                if (key.rfind("item.", 0) != 0) continue;
                const int id = std::atoi(key.c_str() + 5);
                if (id <= 0) continue;
                std::istringstream names(line.substr(eq + 1));
                std::string token;
                while (names >> token)
                {
                    if (token.rfind("minecraft:", 0) == 0) token = token.substr(10);
                    out.itemIds.emplace(token.substr(0, token.find(':')), id);
                }
            }
        }
        (void)error;
        return true;
    }

    bool LoadConfig(const Source& src, const std::string& world, const std::map<std::string, std::string>& overrides, Config& out, std::string& error)
    {
        ScanConfig(src, out);
        return EvaluateConfig(src, world, overrides, out, error);
    }

    bool LoadProfile(const Source& src, const std::string& world, const std::string& profile,
                     std::map<std::string, std::string>& overrides, Config& out, std::string& error)
    {
        ScanConfig(src, out);
        if (!profile.empty())
        {
            Config initial = out;
            if (!EvaluateConfig(src, world, overrides, initial, error)) return false;
            // Existing explicit options take precedence over profile values.
            overrides.merge(ResolveProfile(initial, profile));
        }
        return EvaluateConfig(src, world, overrides, out, error);
    }
}
