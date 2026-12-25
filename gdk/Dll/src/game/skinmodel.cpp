#include "skinmodel.h"
#include "game.h"
#include "menu.h"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <map>

namespace
{
    // SerializedSkinImpl fields and Json::Value, from Windows_Client_26.51.pdb (tools/verify.py).
    constexpr uintptr_t kId = 0x0, kResourcePatch = Off::kSkinPatch, kGeometryName = Off::kSkinGeometryName, kImageWidth = Off::kSkinWidth,
                        kImageHeight = Off::kSkinHeight, kImageData = Off::kSkinData, kGeometry = Off::kSkinGeometry, kGeometryMutable = Off::kSkinGeometryMutable;

    // ---------------------------------------------------------------- JSON
    struct Json
    {
        enum Type { Null, Number, String, Bool, Array, Object } type = Null;
        double number = 0.0;
        std::string text;
        std::vector<Json> items;
        std::vector<std::pair<std::string, Json>> members;

        const Json* Get(const char* key) const
        {
            for (const auto& [k, v] : members)
                if (k == key) return &v;
            return nullptr;
        }
        float Num(const char* key, float fallback) const
        {
            const Json* v = Get(key);
            return v && v->type == Number ? static_cast<float>(v->number) : fallback;
        }
        bool True(const char* key) const
        {
            const Json* v = Get(key);
            return v && v->type == Bool && v->number != 0.0;
        }
        // [x, y, z] (or a single number for all three)
        bool Vec(const char* key, float* out, int n) const
        {
            const Json* v = Get(key);
            if (!v) return false;
            if (v->type == Number)
            {
                for (int i = 0; i < n; ++i) out[i] = static_cast<float>(v->number);
                return true;
            }
            if (v->type != Array || static_cast<int>(v->items.size()) < n) return false;
            for (int i = 0; i < n; ++i) out[i] = static_cast<float>(v->items[i].number);
            return true;
        }
    };

    std::string CString(uintptr_t p)
    {
        char s[256];
        size_t n = 0;
        while (p && n < sizeof s - 1 && Game::Read(p + n, s[n]) && s[n]) ++n;
        return std::string(s, n);
    }

    // The game's Json::Value {value 8 bytes, type i8 +8}: 1 int, 2 uint, 3 real, 4 string (char**), 5 bool,
    // 6 array (std::vector<Value*>*), 7 object (std::map<char*, Value>*).
    bool ReadJson(uintptr_t value, Json& out, int depth, int& budget)
    {
        uintptr_t v = 0;
        int8_t type = 0;
        if (--budget < 0 || depth > 24 || !Game::Read(value, v) || !Game::Read(value + 8, type)) return false;
        switch (type)
        {
        case 0: return true;
        case 1: out.type = Json::Number, out.number = static_cast<int32_t>(v); return true;
        case 2: out.type = Json::Number, out.number = static_cast<uint32_t>(v); return true;
        case 3: out.type = Json::Number, memcpy(&out.number, &v, 8); return std::isfinite(out.number);
        case 4:
        {
            uintptr_t s = 0;
            out.type = Json::String;
            if (v && Game::Read(v, s)) out.text = CString(s);
            return true;
        }
        case 5: out.type = Json::Bool, out.number = (v & 0xFF) != 0; return true;
        case 6:
        {
            uintptr_t range[2]{};
            out.type = Json::Array;
            if (!v || !Game::Read(reinterpret_cast<const void*>(v), range, sizeof range) || range[1] < range[0] || range[1] - range[0] > 8 * 200000) return false;
            const size_t n = (range[1] - range[0]) / 8;
            out.items.resize(n);
            for (size_t i = 0; i < n; ++i)
            {
                uintptr_t item = 0;
                if (!Game::Read(range[0] + i * 8, item) || !item || !ReadJson(item, out.items[i], depth + 1, budget)) return false;
            }
            return true;
        }
        case 7:
        {
            uintptr_t head = 0, node = 0;
            out.type = Json::Object;
            if (!v || !Game::Read(v, head) || !head || !Game::Read(head + 8, node)) return false;
            // std::map node: left +0, parent +8, right +0x10, is nil +0x19, key +0x20, value +0x28
            std::vector<uintptr_t> stack;
            for (;;)
            {
                uint8_t nil = 1;
                while (node && Game::Read(node + 0x19, nil) && !nil)
                {
                    stack.push_back(node);
                    if (stack.size() > 128 || !Game::Read(node, node)) return false;
                }
                if (stack.empty()) return true;
                node = stack.back(), stack.pop_back();
                uintptr_t key = 0;
                if (!Game::Read(node + 0x20, key)) return false;
                auto& member = out.members.emplace_back(CString(key), Json());
                if (!ReadJson(node + 0x28, member.second, depth + 1, budget) || !Game::Read(node + 0x10, node)) return false;
            }
        }
        }
        return false;
    }

    void Write(const Json& j, std::string& out)
    {
        char s[48];
        switch (j.type)
        {
        case Json::Null: out += "null"; break;
        case Json::Number: snprintf(s, sizeof s, "%.9g", j.number), out += s; break;
        case Json::Bool: out += j.number != 0.0 ? "true" : "false"; break;
        case Json::String: out += '"' + j.text + '"'; break;
        case Json::Array:
            out += '[';
            for (size_t i = 0; i < j.items.size(); ++i) out += i ? "," : "", Write(j.items[i], out);
            out += ']';
            break;
        case Json::Object:
            out += '{';
            for (size_t i = 0; i < j.members.size(); ++i) out += (i ? ",\"" : "\"") + j.members[i].first + "\":", Write(j.members[i].second, out);
            out += '}';
            break;
        }
    }

    // ---------------------------------------------------------------- geometry
    std::string Lower(std::string s)
    {
        for (char& c : s) c = static_cast<char>(tolower(static_cast<unsigned char>(c)));
        return s;
    }

    // Right-handed rotations of `p` about `pivot`: x, then y, then z. File convention -> model space: the file
    // faces -z (z is negated here), which turns its angles into (x, -y, -z).
    void Rotate(float* p, const float* pivot, const float* file)
    {
        constexpr float kRad = 3.14159265f / 180.f;
        float x = p[0] - pivot[0], y = p[1] - pivot[1], z = p[2] - pivot[2];
        const float a = file[0] * kRad, b = -file[1] * kRad, c = -file[2] * kRad;
        float t = y * std::cos(a) - z * std::sin(a);
        z = y * std::sin(a) + z * std::cos(a), y = t;
        t = x * std::cos(b) + z * std::sin(b);
        z = -x * std::sin(b) + z * std::cos(b), x = t;
        t = x * std::cos(c) - y * std::sin(c);
        y = x * std::sin(c) + y * std::cos(c), x = t;
        p[0] = x + pivot[0], p[1] = y + pivot[1], p[2] = z + pivot[2];
    }

    struct Builder
    {
        SkinModel m;
        float tw = 64.f, th = 64.f;
        float faceSize = 0.f, hatSize = 0.f;

        // A box in file coordinates. `uv` = box layout origin, or `faces` = {"north": {uv, uv_size}, ...}.
        void Cube(int bone, const float* origin, const float* size, const float* uv, const Json* faces, float inflate, bool mirror, const float* pivot,
                  const float* rotation, const float* bind)
        {
            const float x0 = origin[0] - inflate, x1 = origin[0] + size[0] + inflate, y0 = origin[1] - inflate, y1 = origin[1] + size[1] + inflate;
            const float z1 = -origin[2] + inflate, z0 = -(origin[2] + size[2]) - inflate; // z1 = front
            const bool flat = x1 - x0 < 0.01f || y1 - y0 < 0.01f || z1 - z0 < 0.01f;
            const float w = std::floor(size[0]), h = std::floor(size[1]), d = std::floor(size[2]);
            const float u = uv ? uv[0] : 0.f, v = uv ? uv[1] : 0.f;
            struct Side { const char* name; float p[4][3]; float u0, v0, u1, v1; };
            Side sides[6] = {
                {"north", {{x0, y1, z1}, {x1, y1, z1}, {x1, y0, z1}, {x0, y0, z1}}, u + d, v + d, u + d + w, v + d + h},
                {"south", {{x1, y1, z0}, {x0, y1, z0}, {x0, y0, z0}, {x1, y0, z0}}, u + d + w + d, v + d, u + d + w + d + w, v + d + h},
                {"east", {{x0, y1, z0}, {x0, y1, z1}, {x0, y0, z1}, {x0, y0, z0}}, u, v + d, u + d, v + d + h},
                {"west", {{x1, y1, z1}, {x1, y1, z0}, {x1, y0, z0}, {x1, y0, z1}}, u + d + w, v + d, u + d + w + d, v + d + h},
                {"up", {{x0, y1, z0}, {x1, y1, z0}, {x1, y1, z1}, {x0, y1, z1}}, u + d, v, u + d + w, v + d},
                {"down", {{x0, y0, z1}, {x1, y0, z1}, {x1, y0, z0}, {x0, y0, z0}}, u + d + w, v, u + d + w + w, v + d},
            };
            if (!faces && mirror)
            {
                std::swap(sides[2].u0, sides[3].u0), std::swap(sides[2].u1, sides[3].u1);
                for (Side& s : sides) std::swap(s.u0, s.u1);
            }
            for (int i = 0; i < 6; ++i)
            {
                Side& s = sides[i];
                if (faces)
                {
                    const Json* f = faces->Get(s.name);
                    float at[2]{}, extent[2] = {i == 2 || i == 3 ? size[2] : size[0], i < 4 ? size[1] : size[2]};
                    if (!f || !f->Vec("uv", at, 2)) continue; // no such side
                    f->Vec("uv_size", extent, 2);
                    s.u0 = at[0], s.u1 = at[0] + extent[0], s.v0 = at[1], s.v1 = at[1] + extent[1];
                    if (i == 5) std::swap(s.v0, s.v1); // "down" starts at the back
                }
                if (s.u0 == s.u1 || s.v0 == s.v1) continue;
                SkinModel::Quad q{};
                q.bone = bone, q.oneSided = flat;
                memcpy(q.p, s.p, sizeof q.p);
                const float c[4][2] = {{s.u0, s.v0}, {s.u1, s.v0}, {s.u1, s.v1}, {s.u0, s.v1}};
                for (int k = 0; k < 4; ++k)
                {
                    if (rotation) Rotate(q.p[k], pivot, rotation);
                    if (bind) Rotate(q.p[k], m.bones[bone].pivot, bind);
                    q.uv[k][0] = c[k][0] / tw, q.uv[k][1] = c[k][1] / th;
                }
                m.quads.push_back(q);
                // Tab List face: the front of the biggest box of the head, and of the layer over it.
                const float area = size[0] * size[1];
                const std::string& name = m.bones[bone].name;
                const float rect[4] = {std::min(s.u0, s.u1) / tw, std::min(s.v0, s.v1) / th, std::max(s.u0, s.u1) / tw, std::max(s.v0, s.v1) / th};
                if (i == 0 && name == "head" && inflate < 0.2f && area > faceSize) faceSize = area, memcpy(m.face, rect, sizeof rect);
                if (i == 0 && (name == "hat" || (name == "head" && inflate >= 0.2f)) && area > hatSize) hatSize = area, memcpy(m.hat, rect, sizeof rect);
            }
        }

        // "poly_mesh": free polygons. positions / normals / uvs are indexed by polys ([position, normal, uv] per
        // corner) or used in order ("tri_list" / "quad_list"). TODO-VERIFY: v counted from the bottom.
        void Mesh(int bone, const Json& mesh)
        {
            const Json *pos = mesh.Get("positions"), *uvs = mesh.Get("uvs"), *polys = mesh.Get("polys");
            if (!pos || !uvs || !polys) return;
            const bool normalized = mesh.True("normalized_uvs");
            auto corner = [&](SkinModel::Quad& q, int k, size_t ip, size_t iu) {
                if (ip >= pos->items.size() || iu >= uvs->items.size() || pos->items[ip].items.size() < 3 || uvs->items[iu].items.size() < 2) return false;
                const auto &p = pos->items[ip].items, &t = uvs->items[iu].items;
                q.p[k][0] = float(p[0].number), q.p[k][1] = float(p[1].number), q.p[k][2] = -float(p[2].number);
                const float u = float(t[0].number) / (normalized ? 1.f : tw), v = float(t[1].number) / (normalized ? 1.f : th);
                q.uv[k][0] = u, q.uv[k][1] = 1.f - v;
                return true;
            };
            auto add = [&](SkinModel::Quad& q, bool ok, size_t n) {
                if (n == 3) memcpy(q.p[3], q.p[2], sizeof q.p[3]), memcpy(q.uv[3], q.uv[2], sizeof q.uv[3]);
                q.bone = bone;
                if (ok) m.quads.push_back(q);
            };
            if (polys->type == Json::String)
            {
                const size_t n = polys->text == "quad_list" ? 4 : 3;
                for (size_t i = 0; i + n <= pos->items.size(); i += n)
                {
                    SkinModel::Quad q{};
                    bool ok = true;
                    for (size_t k = 0; k < n; ++k) ok = ok && corner(q, int(k), i + k, i + k);
                    add(q, ok, n);
                }
                return;
            }
            for (const Json& poly : polys->items)
            {
                const size_t n = std::min<size_t>(poly.items.size(), 4);
                if (n < 3) continue;
                SkinModel::Quad q{};
                bool ok = true;
                for (size_t k = 0; k < n && ok; ++k)
                    ok = poly.items[k].items.size() >= 3 && corner(q, int(k), size_t(poly.items[k].items[0].number), size_t(poly.items[k].items[2].number));
                add(q, ok, n);
            }
        }
    };

    const char* kPlayerBones[] = {"head", "hat", "body", "jacket", "rightarm", "rightsleeve", "leftarm", "leftsleeve", "rightleg", "rightpants", "leftleg", "leftpants"};

    void AddClassic(Builder& b, bool slim, bool legacy, const std::map<std::string, const Json*>* replaced)
    {
        const float aw = slim ? 3.f : 4.f;
        // file coordinates (faces -z); second layer = the same box, 0.25 (hat 0.5) bigger
        struct Part { float origin[3], size[3], uv[2], pivot[3]; float inflate; bool mirror; };
        const Part parts[12] = {
            {{-4, 24, -4}, {8, 8, 8}, {0, 0}, {0, 24, 0}, 0.f, false},
            {{-4, 24, -4}, {8, 8, 8}, {32, 0}, {0, 24, 0}, 0.5f, false},
            {{-4, 12, -2}, {8, 12, 4}, {16, 16}, {0, 24, 0}, 0.f, false},
            {{-4, 12, -2}, {8, 12, 4}, {16, 32}, {0, 24, 0}, 0.25f, false},
            {{-4 - aw, 12, -2}, {aw, 12, 4}, {40, 16}, {-5, 22, 0}, 0.f, false},
            {{-4 - aw, 12, -2}, {aw, 12, 4}, {40, 32}, {-5, 22, 0}, 0.25f, false},
            {{4, 12, -2}, {aw, 12, 4}, {legacy ? 40.f : 32.f, legacy ? 16.f : 48.f}, {5, 22, 0}, 0.f, legacy},
            {{4, 12, -2}, {aw, 12, 4}, {48, 48}, {5, 22, 0}, 0.25f, false},
            {{-4, 0, -2}, {4, 12, 4}, {0, 16}, {-2, 12, 0}, 0.f, false},
            {{-4, 0, -2}, {4, 12, 4}, {0, 32}, {-2, 12, 0}, 0.25f, false},
            {{0, 0, -2}, {4, 12, 4}, {legacy ? 0.f : 16.f, legacy ? 16.f : 48.f}, {2, 12, 0}, 0.f, legacy},
            {{0, 0, -2}, {4, 12, 4}, {0, 48}, {2, 12, 0}, 0.25f, false},
        };
        const int first = static_cast<int>(b.m.bones.size());
        for (int i = 0; i < 12; ++i)
        {
            SkinModel::Bone bone;
            bone.name = kPlayerBones[i];
            memcpy(bone.pivot, parts[i].pivot, sizeof bone.pivot);
            if (i & 1) bone.parent = first + i - 1;
            b.m.bones.push_back(bone);
            const bool layer = (i & 1) != 0;
            if ((legacy && layer && i != 1) || (replaced && replaced->count(bone.name))) continue;
            b.Cube(first + i, parts[i].origin, parts[i].size, parts[i].uv, nullptr, parts[i].inflate, parts[i].mirror, nullptr, nullptr, nullptr);
        }
    }

    // The geometry called `name` in either file format: {"minecraft:geometry": [{description, bones}]} or
    // {"geometry.name[:geometry.parent]": {texturewidth, bones}}. `parent` = the one it is based on.
    const Json* FindGeometry(const Json& root, const std::string& name, std::string& parent, bool any)
    {
        const std::string want = Lower(name);
        if (const Json* list = root.Get("minecraft:geometry"))
            for (const Json& g : list->items)
            {
                const Json* desc = g.Get("description");
                const Json* id = desc ? desc->Get("identifier") : nullptr;
                if (any || (id && Lower(id->text) == want)) return &g;
            }
        for (const auto& [key, value] : root.members)
        {
            const size_t colon = key.find(':');
            if (key.rfind("geometry.", 0) != 0 || value.type != Json::Object) continue;
            if (!any && Lower(key.substr(0, colon)) != want) continue;
            if (colon != std::string::npos) parent = key.substr(colon + 1);
            return &value;
        }
        return nullptr;
    }

    std::shared_ptr<const SkinModel> Build(const Json& root, const std::string& name, bool slim)
    {
        // The geometry and those it is based on: bones by name, the most derived one counts.
        std::string next = name, parent;
        std::vector<const Json*> chain;
        for (int i = 0; i < 6 && !next.empty(); ++i)
        {
            parent.clear();
            const Json* g = FindGeometry(root, next, parent, false);
            if (!g && chain.empty()) g = FindGeometry(root, next, parent, true); // a single one under another name
            if (!g) break;
            chain.push_back(g);
            next = parent;
        }
        if (chain.empty()) return nullptr;

        Builder b;
        const Json* desc = chain[0]->Get("description");
        b.tw = desc ? desc->Num("texture_width", 64.f) : chain[0]->Num("texturewidth", 64.f);
        b.th = desc ? desc->Num("texture_height", 64.f) : chain[0]->Num("textureheight", 64.f);
        if (b.tw < 1.f || b.th < 1.f) return nullptr;

        std::map<std::string, const Json*> bones;
        std::vector<std::string> order;
        for (const Json* g : chain)
            if (const Json* list = g->Get("bones"))
                for (const Json& bone : list->items)
                    if (const Json* n = bone.Get("name"); n && bones.emplace(Lower(n->text), &bone).second) order.push_back(Lower(n->text));
        if (bones.empty()) return nullptr;
        // Based on the game's own player model: the parts it doesn't replace.
        const std::string base = Lower(next);
        if (base.rfind("geometry.humanoid", 0) == 0) AddClassic(b, slim || base.find("slim") != std::string::npos, false, &bones);

        auto index = [&](const std::string& n) {
            for (size_t i = 0; i < b.m.bones.size(); ++i)
                if (b.m.bones[i].name == n) return static_cast<int>(i);
            return -1;
        };
        for (const std::string& n : order)
        {
            int i = index(n);
            if (i < 0) i = static_cast<int>(b.m.bones.size()), b.m.bones.emplace_back();
            SkinModel::Bone& bone = b.m.bones[i];
            bone.name = n;
            if (bones[n]->Vec("pivot", bone.pivot, 3)) bone.pivot[2] = -bone.pivot[2];
            bones[n]->Vec("rotation", bone.rotation, 3);
        }
        for (const std::string& n : order)
        {
            const Json& j = *bones[n];
            const int i = index(n);
            if (const Json* p = j.Get("parent")) b.m.bones[i].parent = index(Lower(p->text));
            if (b.m.bones[i].parent == i) b.m.bones[i].parent = -1;
            if (j.True("neverRender")) continue;
            const float boneInflate = j.Num("inflate", 0.f);
            const bool boneMirror = j.True("mirror");
            float bind[3];
            const bool hasBind = j.Vec("bind_pose_rotation", bind, 3);
            if (const Json* cubes = j.Get("cubes"))
                for (const Json& c : cubes->items)
                {
                    float origin[3]{}, size[3]{}, uv[2]{}, rotation[3]{}, pivot[3] = {b.m.bones[i].pivot[0], b.m.bones[i].pivot[1], b.m.bones[i].pivot[2]};
                    if (!c.Vec("origin", origin, 3) || !c.Vec("size", size, 3)) continue;
                    const Json* faces = c.Get("uv");
                    if (faces && faces->type == Json::Object) ;
                    else faces = nullptr, c.Vec("uv", uv, 2);
                    const bool turned = c.Vec("rotation", rotation, 3);
                    if (c.Vec("pivot", pivot, 3)) pivot[2] = -pivot[2];
                    b.Cube(i, origin, size, uv, faces, c.Num("inflate", boneInflate), c.Get("mirror") ? c.True("mirror") : boneMirror, pivot,
                           turned ? rotation : nullptr, hasBind ? bind : nullptr);
                }
            if (const Json* mesh = j.Get("poly_mesh")) b.Mesh(i, *mesh);
        }
        if (b.m.quads.empty()) return nullptr;
        return std::make_shared<SkinModel>(std::move(b.m));
    }

    // {"geometry": {"default": "geometry.name"}}
    std::string DefaultGeometry(const std::string& patch)
    {
        size_t p = patch.find("\"default\"");
        if (p == std::string::npos || (p = patch.find(':', p)) == std::string::npos || (p = patch.find('"', p)) == std::string::npos) return {};
        const size_t e = patch.find('"', p + 1);
        return e == std::string::npos ? std::string() : patch.substr(p + 1, e - p - 1);
    }

    bool Geometry(uintptr_t impl, Json& out)
    {
        for (uintptr_t at : {kGeometry, kGeometryMutable})
        {
            int budget = 400000;
            out = {};
            if (ReadJson(impl + at, out, 0, budget) && out.type == Json::Object && !out.members.empty()) return true;
        }
        return false;
    }
}

std::shared_ptr<const SkinModel> SkinModel::Classic(bool slim, bool legacy)
{
    static std::shared_ptr<const SkinModel> models[4];
    auto& model = models[slim + 2 * legacy];
    if (!model)
    {
        Builder b;
        if (legacy) b.th = 32.f;
        AddClassic(b, slim, legacy, nullptr);
        model = std::make_shared<SkinModel>(std::move(b.m));
    }
    return model;
}

namespace Game
{
    uintptr_t LocalSkin()
    {
        uintptr_t ref = 0, impl = 0;
        return LocalPlayer() && Read(LocalPlayer() + Off::kSkin, ref) && ref && Read(ref, impl) ? impl : 0;
    }

    std::string SkinKey(uintptr_t impl)
    {
        uintptr_t data = 0;
        if (!impl || !Read(impl + kImageData, data) || !data) return {};
        char tail[40];
        snprintf(tail, sizeof tail, "|%llx|%llx", static_cast<unsigned long long>(impl), static_cast<unsigned long long>(data));
        return ReadString(impl + kId) + tail;
    }

    bool ReadSkin(uintptr_t impl, SkinImage& out)
    {
        out = {};
        uintptr_t data = 0;
        uint32_t w = 0, h = 0;
        if (!impl || !Read(impl + kImageWidth, w) || !Read(impl + kImageHeight, h) || !Read(impl + kImageData, data) || !data) return false;
        if (w < 16 || h < 16 || w > 2048 || h > 2048) return false;
        out.id = ReadString(impl + kId);
        out.width = w, out.height = h;
        out.rgba.resize(size_t(w) * h * 4);
        for (size_t off = 0; off < out.rgba.size(); off += 4096)
            if (!Read(reinterpret_cast<const void*>(data + off), out.rgba.data() + off, std::min<size_t>(4096, out.rgba.size() - off))) return false;

        out.geometry = DefaultGeometry(ReadString(impl + kResourcePatch));
        if (out.geometry.empty()) out.geometry = ReadString(impl + kGeometryName);
        const std::string name = Lower(out.geometry);
        const bool slim = name.find("slim") != std::string::npos || (name.empty() && Lower(out.id).find("slim") != std::string::npos);
        Json json;
        if (Geometry(impl, json)) out.model = Build(json, out.geometry, slim);
        out.custom = out.model != nullptr;
        if (!out.model) out.model = SkinModel::Classic(slim, h * 2 == w);
        return true;
    }

    void DumpSkin(uintptr_t impl, const std::wstring& path)
    {
        Json json;
        std::string text;
        if (Geometry(impl, json)) Write(json, text);
        FILE* f = nullptr;
        if (_wfopen_s(&f, path.c_str(), L"wb") || !f) return;
        fwrite(text.data(), 1, text.size(), f);
        fclose(f);
    }
}
