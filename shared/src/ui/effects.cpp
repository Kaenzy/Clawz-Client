// Menu backdrop (dim + particle network) and toast notifications.
#include "ui.h"

namespace Ui
{
    struct Particle { ImVec2 p, v; float r; };
    std::vector<Particle> s_particles;

    struct Toast
    {
        std::string title;
        bool on;
        float life = 0.f;
        std::string sub;       // empty = "Enabled" / "Disabled"
        unsigned icon = 0;     // 0 = check / power
        float duration = 2.6f; // seconds on screen
    };
    std::vector<Toast> s_toasts;

    void Notify(const char* title, bool on)
    {
        if (!s_showToasts) return;
        s_toasts.push_back({title, on});
        if (s_toasts.size() > 4) s_toasts.erase(s_toasts.begin());
    }

    // Informational toast (always shown, even with module toasts turned off).
    void NotifyInfo(const char* title, const char* sub, unsigned icon, float duration)
    {
        s_toasts.push_back({title, true, 0.f, sub, icon, duration});
        if (s_toasts.size() > 4) s_toasts.erase(s_toasts.begin());
    }

    void DrawBackdrop(float a)
    {
        ImGuiIO& io = ImGui::GetIO();
        ImDrawList* dl = ImGui::GetBackgroundDrawList();
        const float W = io.DisplaySize.x, H = io.DisplaySize.y;

        // Radial veil: lighter behind the panel, darker towards the edges (a vertex-colored grid).
        const int nx = 16, ny = 10;
        const ImVec2 uv = dl->_Data->TexUvWhitePixel;
        dl->PrimReserve(nx * ny * 6, (nx + 1) * (ny + 1));
        const ImDrawIdx base = static_cast<ImDrawIdx>(dl->_VtxCurrentIdx);
        for (int j = 0; j <= ny; ++j)
            for (int i = 0; i <= nx; ++i)
            {
                const float u = static_cast<float>(i) / nx, v = static_cast<float>(j) / ny;
                const float dx = (u - 0.5f) / 0.6f, dy = (v - 0.47f) / 0.5f;
                const float d = std::min(std::sqrt(dx * dx + dy * dy), 1.f);
                const float alpha = (0.40f + 0.34f * d * d) * a;
                dl->PrimWriteVtx({u * W, v * H}, uv, IM_COL32(7, 7, 11, static_cast<int>(alpha * 255.f)));
            }
        for (int j = 0; j < ny; ++j)
            for (int i = 0; i < nx; ++i)
            {
                const ImDrawIdx i0 = static_cast<ImDrawIdx>(base + j * (nx + 1) + i), i1 = static_cast<ImDrawIdx>(i0 + 1),
                                i2 = static_cast<ImDrawIdx>(i0 + nx + 1), i3 = static_cast<ImDrawIdx>(i2 + 1);
                dl->PrimWriteIdx(i0), dl->PrimWriteIdx(i1), dl->PrimWriteIdx(i3);
                dl->PrimWriteIdx(i0), dl->PrimWriteIdx(i3), dl->PrimWriteIdx(i2);
            }

        if (!s_showParticles) return;
        if (s_particles.empty())
        {
            for (int i = 0; i < 50; ++i)
            {
                float ang = (rand() % 6283) / 1000.f, spd = 8.f + rand() % 22;
                s_particles.push_back({{float(rand() % int(std::max(W, 1.f))), float(rand() % int(std::max(H, 1.f)))},
                                       {std::cos(ang) * spd, std::sin(ang) * spd},
                                       1.f + (rand() % 100) / 60.f});
            }
        }
        const float dt = io.DeltaTime;
        for (auto& p : s_particles)
        {
            p.p.x += p.v.x * dt;
            p.p.y += p.v.y * dt;
            if (p.p.x < -10) p.p.x = W + 10;
            if (p.p.x > W + 10) p.p.x = -10;
            if (p.p.y < -10) p.p.y = H + 10;
            if (p.p.y > H + 10) p.p.y = -10;
        }
        const float link = 130.f;
        for (size_t i = 0; i < s_particles.size(); ++i)
        {
            const ImVec2 pi = s_particles[i].p;
            for (size_t j = i + 1; j < s_particles.size(); ++j)
            {
                ImVec2 d = {s_particles[j].p.x - pi.x, s_particles[j].p.y - pi.y};
                float dist2 = d.x * d.x + d.y * d.y;
                if (dist2 > link * link) continue;
                float t = 1.f - std::sqrt(dist2) / link;
                dl->AddLine(pi, s_particles[j].p, IM_COL32(255, 255, 255, int(18 * t * a)), 1.f);
            }
            dl->AddCircleFilled(pi, s_particles[i].r, IM_COL32(255, 255, 255, int(50 * a)), 8);
        }
    }

    void DrawToasts()
    {
        ImGuiIO& io = ImGui::GetIO();
        ImDrawList* dl = ImGui::GetForegroundDrawList();
        const float h = 58.f;
        float y = io.DisplaySize.y - 24.f;
        for (int i = int(s_toasts.size()) - 1; i >= 0; --i)
        {
            Toast& t = s_toasts[i];
            const char* sub = !t.sub.empty() ? t.sub.c_str() : t.on ? "Enabled" : "Disabled";
            // Wide enough for its text (280 minimum, so short toasts line up).
            const float textW = std::max(TextSize(s_fontSemi, 14.f, t.title.c_str()).x, TextSize(s_fontRegular, 12.f, sub).x);
            const float w = std::clamp(56.f + textW + 22.f, 280.f, io.DisplaySize.x * 0.5f);
            const float life = t.duration;
            t.life += io.DeltaTime;
            const float in = EaseOutBack(std::min(t.life / 0.4f, 1.f));
            const float out = t.life > life ? EaseInCubic(std::min((t.life - life) / 0.3f, 1.f)) : 0.f;
            const float vis = std::clamp(in * (1.f - out), 0.f, 1.2f);
            const float a = std::clamp(1.f - out, 0.f, 1.f);
            const float x = io.DisplaySize.x + 8 - (w + 32) * vis;
            const ImVec2 p = {x, y - h}, q = {x + w, y};
            auto A = [&](ImU32 c) { return WithAlpha(c, a); };

            OuterShadow(dl, p, q, 14.f, A(IM_COL32(0, 0, 0, 120)), 22.f, 8.f);
            dl->AddRectFilled(p, q, A(IM_COL32(19, 19, 26, 248)), 14.f);
            dl->AddRect(p, q, A(kLine2), 14.f);

            // Icon tile: accent (ink glyph) for "on" / info, grey for "off".
            const float s = 32.f;
            const ImVec2 tp = {p.x + 13.f, p.y + (h - s) * 0.5f}, tq = {tp.x + s, tp.y + s};
            dl->AddRectFilled(tp, tq, t.on ? A(A1()) : A(kS4), 10.f);
            const unsigned icon = t.icon ? t.icon : t.on ? kIconCheck : kIconPower;
            IconText(dl, {tp.x + s * 0.5f, tp.y + s * 0.5f}, icon, 14.f, t.on ? A(Ink()) : A(kT2));

            const float h1 = TextSize(s_fontSemi, 14.f, "Ag").y, h2 = TextSize(s_fontRegular, 12.f, "Ag").y;
            const float ty = std::round(p.y + (h - h1 - 2.f - h2) * 0.5f - 1.f);
            dl->AddText(s_fontSemi, 14.f, {tq.x + 12.f, ty}, A(kT1), t.title.c_str());
            dl->AddText(s_fontRegular, 12.f, {tq.x + 12.f, ty + h1 + 2.f}, t.on && t.sub.empty() ? A(A1()) : A(kT3), sub);

            // Time left: a thin line along the bottom edge, inset so it stays inside the rounded card.
            const float progress = 1.f - std::min(t.life / life, 1.f);
            const ImVec2 b0 = {p.x + 14.f, q.y - 3.f}, b1 = {q.x - 14.f, q.y - 1.5f};
            if (progress > 0.f) dl->AddRectFilled(b0, {b0.x + std::max((b1.x - b0.x) * progress, 2.f), b1.y}, t.on ? A(A1(0.7f)) : A(kT3), 1.f);

            y -= (h + 10) * std::min(vis, 1.f);
        }
        s_toasts.erase(std::remove_if(s_toasts.begin(), s_toasts.end(), [&](const Toast& t) { return t.life > t.duration + 0.3f; }),
                       s_toasts.end());
    }
}
