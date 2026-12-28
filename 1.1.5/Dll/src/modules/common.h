#pragma once
// Shared helpers for the module files (modules/<category>/*.cpp): hooking, time, easing, colors,
// perspective, text and 4x4 matrices. Module files start with `using namespace ModuleUtil;`.
#include "modules.h"
#include "game.h"
#include "menu.h"
#include "state.h"
#include "theme.h"
#include "world.h"
#include "MinHook.h"
#include "imgui_internal.h"
#include <windows.h>
#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <string>
#include <unordered_map>
#include <vector>

namespace ModuleUtil
{
    using World::Vec3;
    using World::Rainbow;
    constexpr float kPi = 3.14159265f;
    constexpr float kEyeHeight = 1.62f; // Entity +0x88 is eye level: feet = pos - 1.62

    // MinHook create + enable, logged. `name` = what the target is (for the log).
    inline bool Hook(void* target, void* detour, void** original, const char* name)
    {
        if (!target) { Log("hooks: %s not found", name); return false; }
        if (MH_CreateHook(target, detour, original) != MH_OK || MH_EnableHook(target) != MH_OK)
        {
            Log("hooks: hooking %s failed", name);
            return false;
        }
        Log("hooks: hooked %s at %p", name, target);
        return true;
    }

    // Seconds since start. Not ImGui::GetTime(): game hooks can run before our ImGui context exists
    // (right after a hot reload), and that crashed the game.
    inline double Seconds()
    {
        static const double freq = [] { LARGE_INTEGER f; QueryPerformanceFrequency(&f); return double(f.QuadPart); }();
        static const LONGLONG start = [] { LARGE_INTEGER c; QueryPerformanceCounter(&c); return c.QuadPart; }();
        LARGE_INTEGER c;
        QueryPerformanceCounter(&c);
        return double(c.QuadPart - start) / freq;
    }
    inline float Now() { return static_cast<float>(Seconds()); }

    // UI-thread only (uses ImGui's frame time): move v toward target by speed per second.
    inline float Approach(float v, float target, float speed)
    {
        float step = ImGui::GetIO().DeltaTime * speed;
        return v < target ? std::min(v + step, target) : std::max(v - step, target);
    }
    inline float EaseOutCubic(float t) { return 1.f - std::pow(1.f - t, 3.f); }
    inline float Ease(float t) { return 1.f - std::pow(1.f - std::clamp(t, 0.f, 1.f), 3.f); }

    // Smoothness 1 (light) .. 10 (heavy) -> how fast pending camera movement is delivered (per second).
    inline float SmoothingRate(float smoothness) { return 40.f / std::clamp(smoothness, 1.f, 10.f); }

    // Float option layout: min +0x90, max +0x94, value +0x98.
    struct FloatOption
    {
        uint8_t* p;
        float& Min() { return *reinterpret_cast<float*>(p + 0x90); }
        float& Max() { return *reinterpret_cast<float*>(p + 0x94); }
        float& Value() { return *reinterpret_cast<float*>(p + 0x98); }
    };

    inline ImU32 WithAlpha(ImU32 c, float a)
    {
        const int alpha = static_cast<int>(((c >> IM_COL32_A_SHIFT) & 0xFF) * std::clamp(a, 0.f, 1.f));
        return (c & ~IM_COL32_A_MASK) | (static_cast<ImU32>(alpha) << IM_COL32_A_SHIFT);
    }
    inline ImU32 Lerp(ImU32 a, ImU32 b, float t)
    {
        ImVec4 x = ImGui::ColorConvertU32ToFloat4(a), y = ImGui::ColorConvertU32ToFloat4(b);
        return ImGui::ColorConvertFloat4ToU32({x.x + (y.x - x.x) * t, x.y + (y.y - x.y) * t, x.z + (y.z - x.z) * t, x.w + (y.w - x.w) * t});
    }
    // `top` drawn over `under`, as one color. Two rounded shapes on top of each other show the lower one along the
    // corners (both edges are half see-through there): mix the colors and draw one shape.
    inline ImU32 Over(ImU32 under, ImU32 top)
    {
        const ImVec4 u = ImGui::ColorConvertU32ToFloat4(under), t = ImGui::ColorConvertU32ToFloat4(top);
        const float rest = u.w * (1.f - t.w), a = t.w + rest;
        if (a <= 0.f) return 0;
        return ImGui::ColorConvertFloat4ToU32({(t.x * t.w + u.x * rest) / a, (t.y * t.w + u.y * rest) / a, (t.z * t.w + u.z * rest) / a, a});
    }

    // Shared color modes: Rainbow, Accent (menu theme gradient), Custom (two colors).
    // `t` runs once around (0..1) along the shape.
    inline ImU32 ModeColor(int mode, float t, ImU32 c1, ImU32 c2, float alpha, float speed = 0.25f)
    {
        switch (mode)
        {
        case 0: return World::Rainbow(t + Now() * speed, alpha);
        case 1: return WithAlpha(Lerp(Theme::Accent(), Theme::Accent2(), 0.5f + 0.5f * std::sin(t * 2.f * kPi)), alpha);
        default: return WithAlpha(Lerp(c1, c2, 0.5f + 0.5f * std::sin(t * 2.f * kPi)), alpha);
        }
    }

    // Third-person view (option 2 != 0): the own player model is visible.
    inline int Perspective()
    {
        uint8_t* opt = Game::FindOption(Game::kOptionPerspective);
        int v = 0;
        return opt && Game::Read(reinterpret_cast<uintptr_t>(opt) + 0x98, v) ? v : 0;
    }
    inline void SetPerspective(int v)
    {
        if (uint8_t* opt = Game::FindOption(Game::kOptionPerspective)) *reinterpret_cast<int*>(opt + 0x98) = v;
    }

    inline bool InWorldInput() { return !State::open && !State::gameCursorVisible; }

    // Draw text so its visible glyphs (not the font's line box, which includes room for accents and
    // descenders) are centred on `center`.
    inline void DrawCentered(ImDrawList* dl, ImFont* font, float size, ImVec2 center, ImU32 col, const char* text)
    {
        ImFontBaked* baked = font->GetFontBaked(size);
        float x = 0.f, minX = FLT_MAX, minY = FLT_MAX, maxX = -FLT_MAX, maxY = -FLT_MAX;
        for (const char* c = text; *c; ++c)
        {
            const ImFontGlyph* g = baked ? baked->FindGlyph(static_cast<ImWchar>(static_cast<unsigned char>(*c))) : nullptr;
            if (!g) continue;
            if (g->Visible)
            {
                minX = std::min(minX, x + g->X0);
                maxX = std::max(maxX, x + g->X1);
                minY = std::min(minY, g->Y0);
                maxY = std::max(maxY, g->Y1);
            }
            x += g->AdvanceX;
        }
        if (minX > maxX) return;
        dl->AddText(font, size, {std::round(center.x - (minX + maxX) * 0.5f), std::round(center.y - (minY + maxY) * 0.5f)}, col, text);
    }

    // Minecraft § color codes (0 black is shown dark grey: black text on dark HUD backgrounds is unreadable).
    inline ImU32 CodeColor(char code)
    {
        static const ImU32 kColors[16] = {
            IM_COL32(85, 85, 85, 255),   IM_COL32(60, 60, 220, 255),  IM_COL32(0, 170, 0, 255),    IM_COL32(0, 170, 170, 255),
            IM_COL32(200, 40, 40, 255),  IM_COL32(170, 0, 170, 255),  IM_COL32(255, 170, 0, 255),  IM_COL32(170, 170, 170, 255),
            IM_COL32(85, 85, 85, 255),   IM_COL32(85, 85, 255, 255),  IM_COL32(85, 255, 85, 255),  IM_COL32(85, 255, 255, 255),
            IM_COL32(255, 85, 85, 255),  IM_COL32(255, 85, 255, 255), IM_COL32(255, 255, 85, 255), IM_COL32(255, 255, 255, 255)};
        if (code >= '0' && code <= '9') return kColors[code - '0'];
        if (code >= 'a' && code <= 'f') return kColors[code - 'a' + 10];
        return 0;
    }

    // One line with § color codes: returns its width; drawn at `pos` when dl is set (with a 1 px drop
    // shadow of that alpha when shadow > 0). §l switches to `bold` when given (a color code or §r ends it).
    inline float RichText(ImDrawList* dl, ImFont* font, float size, ImVec2 pos, const char* b, const char* e, ImU32 base, float shadow = 0.f,
                          ImFont* bold = nullptr)
    {
        ImFont* const regular = font;
        float x = pos.x;
        ImU32 col = base;
        const char* run = b;
        auto flush = [&](const char* to) {
            if (to <= run) return;
            if (dl)
            {
                if (shadow > 0.f) dl->AddText(font, size, {x + 1.f, pos.y + 1.f}, IM_COL32(0, 0, 0, int(shadow * ((col >> IM_COL32_A_SHIFT) & 0xFF))), run, to);
                dl->AddText(font, size, {x, pos.y}, col, run, to);
            }
            x += font->CalcTextSizeA(size, FLT_MAX, 0.f, run, to).x;
        };
        for (const char* c = b; c < e;)
        {
            if (c + 2 < e && static_cast<unsigned char>(c[0]) == 0xC2 && static_cast<unsigned char>(c[1]) == 0xA7)
            {
                flush(c);
                const char code = static_cast<char>(tolower(static_cast<unsigned char>(c[2])));
                if (code == 'r') col = base, font = regular;
                else if (code == 'l' && bold) font = bold;
                else if (const ImU32 cc = CodeColor(code)) col = (cc & ~IM_COL32_A_MASK) | (base & IM_COL32_A_MASK), font = regular;
                c += 3;
                run = c;
                continue;
            }
            ++c;
        }
        flush(e);
        return x - pos.x;
    }

    // Private-use code points (U+E000..U+F8FF: icons from the server's resource pack font) have no
    // glyph in our font; \r dropped, tabs as spaces. Fullwidth letters (U+FF01..U+FF5E, breadix ranks
    // like "ＭＶＰ") aren't in our fonts either: shown as the plain ASCII letter.
    inline std::string CleanText(const char* in, size_t len)
    {
        std::string out;
        out.reserve(len);
        const unsigned char* c = reinterpret_cast<const unsigned char*>(in);
        const unsigned char* end = c + len;
        while (c < end)
        {
            if (c + 2 < end && (c[0] == 0xEE || (c[0] == 0xEF && c[1] < 0xA4))) { c += 3; continue; }
            if (c + 2 < end && c[0] == 0xEF && (c[1] == 0xBC || c[1] == 0xBD)) // U+FF00..U+FF7F
            {
                const unsigned cp = 0xF000 | (c[1] & 0x3F) << 6 | (c[2] & 0x3F);
                if (cp >= 0xFF01 && cp <= 0xFF5E)
                {
                    out += static_cast<char>(cp - 0xFEE0);
                    c += 3;
                    continue;
                }
            }
            if (*c == '\r') { ++c; continue; }
            out += *c == '\t' ? ' ' : static_cast<char>(*c);
            ++c;
        }
        // Collapse the doubled spaces removed icons leave behind, trim.
        std::string trimmed;
        for (const char ch : out)
        {
            if (ch == ' ' && (trimmed.empty() || trimmed.back() == ' ' || trimmed.back() == '\n')) continue;
            trimmed += ch;
        }
        while (!trimmed.empty() && (trimmed.back() == ' ' || trimmed.back() == '\n')) trimmed.pop_back();
        return trimmed;
    }

    // Text without § codes (sorting, plain names).
    inline std::string StripCodes(const std::string& s)
    {
        std::string out;
        for (size_t i = 0; i < s.size(); ++i)
        {
            if (i + 2 < s.size() && static_cast<unsigned char>(s[i]) == 0xC2 && static_cast<unsigned char>(s[i + 1]) == 0xA7) { i += 2; continue; }
            out += s[i];
        }
        return out;
    }

    // ---- 4x4 matrices: column-major (glm layout), m[col * 4 + row]. out may alias a or b.
    // Per-vertex colored triangle / quad (screen space) for previews.
    inline void ColorTri(ImDrawList* dl, ImVec2 a, ImVec2 b, ImVec2 c, ImU32 ca, ImU32 cb, ImU32 cc)
    {
        const ImVec2 uv = dl->_Data->TexUvWhitePixel;
        dl->PrimReserve(3, 3);
        const ImDrawIdx i = static_cast<ImDrawIdx>(dl->_VtxCurrentIdx);
        dl->PrimWriteIdx(i), dl->PrimWriteIdx(static_cast<ImDrawIdx>(i + 1)), dl->PrimWriteIdx(static_cast<ImDrawIdx>(i + 2));
        dl->PrimWriteVtx(a, uv, ca), dl->PrimWriteVtx(b, uv, cb), dl->PrimWriteVtx(c, uv, cc);
    }
    inline void ColorQuad(ImDrawList* dl, ImVec2 a, ImVec2 b, ImVec2 c, ImVec2 d, ImU32 ca, ImU32 cb, ImU32 cc, ImU32 cd)
    {
        ColorTri(dl, a, b, c, ca, cb, cc);
        ColorTri(dl, a, c, d, ca, cc, cd);
    }

    inline void Mul4(const float* a, const float* b, float* out)
    {
        float r[16];
        for (int c = 0; c < 4; ++c)
            for (int row = 0; row < 4; ++row)
                r[c * 4 + row] = a[0 * 4 + row] * b[c * 4 + 0] + a[1 * 4 + row] * b[c * 4 + 1] + a[2 * 4 + row] * b[c * 4 + 2] +
                                 a[3 * 4 + row] * b[c * 4 + 3];
        memcpy(out, r, sizeof r);
    }
    inline void Translation4(float x, float y, float z, float* out)
    {
        const float r[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, x, y, z, 1};
        memcpy(out, r, sizeof r);
    }
    // glm::rotate(identity, radians(degrees), axis)
    inline void Rotation4(float degrees, float x, float y, float z, float* out)
    {
        const float len = std::sqrt(x * x + y * y + z * z);
        if (len < 1e-6f) return Translation4(0, 0, 0, out);
        x /= len, y /= len, z /= len;
        const float a = degrees * (kPi / 180.f), c = std::cos(a), s = std::sin(a), t = 1.f - c;
        const float r[16] = {t * x * x + c, t * x * y + s * z, t * x * z - s * y, 0, t * x * y - s * z, t * y * y + c, t * y * z + s * x, 0,
                             t * x * z + s * y, t * y * z - s * x, t * z * z + c, 0, 0, 0, 0, 1};
        memcpy(out, r, sizeof r);
    }

    // HUD pill modules (FPS, Ping, CPS, Server Info): shared look settings + live preview in the inspector.
    // Call AddStyle() after the module's own settings; draw only with Pill() (OnHud gets dl = nullptr to measure).
    class PillHud : public Module
    {
    public:
        using Module::Module;
        bool HasPreview() const override { return true; }
        void OnPreview(ImDrawList* dl, ImVec2 a, ImVec2 b, int, const PreviewInput&) override
        {
            const ImVec2 size = OnHud(nullptr, {0.f, 0.f}, true); // dl = nullptr: Pill only measures
            OnHud(dl, {std::round((a.x + b.x - size.x) * 0.5f), std::round((a.y + b.y - size.y) * 0.5f)}, true);
        }

    protected:
        enum { kBg, kBorder, kBorderColor, kRadius, kPadding, kHeight, kLabel, kLabelColor, kLabelCustom, kValueColor, kShadow, kStyleCount };
        int styleFirst = -1;
        void AddStyle()
        {
            styleFirst = static_cast<int>(settings.size());
            const int f = styleFirst;
            settings.push_back(Setting::MakeColor("Background", Theme::kHudBg, true).In("BACKGROUND"));
            settings.push_back(Setting::MakeToggle("Border", true).In("BACKGROUND"));
            settings.push_back(Setting::MakeColor("Border color", Theme::kHudBorder, true).In("BACKGROUND").Under(f + kBorder));
            settings.push_back(Setting::MakeSlider("Corner radius", 8.f, 0.f, 15.f, "%.0f").In("SHAPE", "Radius"));
            settings.push_back(Setting::MakeSlider("Padding", 12.f, 4.f, 24.f, "%.0f").In("SHAPE", "Padding"));
            settings.push_back(Setting::MakeSlider("Height", 30.f, 20.f, 44.f, "%.0f").In("SHAPE", "Height"));
            settings.push_back(Setting::MakeToggle("Show label", true).In("TEXT"));
            settings.push_back(Setting::MakeChoice("Label color", 0, {"Accent", "Custom"}).In("TEXT").Under(f + kLabel));
            settings.push_back(Setting::MakeColor("Custom label color", IM_COL32(255, 255, 255, 255)).In("TEXT").Under(f + kLabelColor, 1).Label("Color"));
            settings.push_back(Setting::MakeColor("Text color", Theme::kText).In("TEXT"));
            settings.push_back(Setting::MakeToggle("Text shadow", false).In("TEXT"));
        }
        const Setting& St(int i) const { return settings[styleFirst + i]; }
        Theme::HudPillStyle Style() const
        {
            Theme::HudPillStyle st;
            if (styleFirst < 0) return st;
            st.background = St(kBg).color;
            st.border = St(kBorder).on;
            st.borderColor = St(kBorderColor).color;
            st.radius = St(kRadius).value;
            st.padding = St(kPadding).value;
            st.height = St(kHeight).value;
            st.showLabel = St(kLabel).on;
            st.labelColor = St(kLabelColor).choice == 1 ? St(kLabelCustom).color : 0;
            st.valueColor = St(kValueColor).color;
            st.shadow = St(kShadow).on;
            return st;
        }
        // valueColor != 0 overrides the text color (e.g. colored by ping).
        ImVec2 Pill(ImDrawList* dl, ImVec2 pos, const char* label, const char* value, ImU32 valueColor = 0) const
        {
            Theme::HudPillStyle st = Style();
            if (valueColor) st.valueColor = valueColor;
            return Theme::HudPill(dl, pos, label, value, st);
        }
    };

    // Green / yellow / red for the "Color by ..." options.
    inline ImU32 RatingColor(int rating) // 0 good, 1 ok, 2 bad
    {
        return rating == 0 ? IM_COL32(110, 220, 130, 255) : rating == 1 ? IM_COL32(240, 200, 90, 255) : IM_COL32(240, 100, 100, 255);
    }
}
