#include "packcover.h"
#include "blur.h"
#include "imgui.h"
#include <algorithm>
#include <atomic>
#include <cfloat>
#include <cmath>

namespace
{
    enum { Off, Wanted, Shown, Fading };
    std::atomic<int> s_state{Off};
    std::atomic<ULONGLONG> s_since{0};
    constexpr ULONGLONG kFade = 220, kLongest = 30000; // ms; never stays for good, whatever happens to the reload

    float Alpha()
    {
        const int state = s_state;
        if (state == Shown) return 1.f;
        if (state != Fading) return 0.f;
        return 1.f - std::min(1.f, static_cast<float>(GetTickCount64() - s_since) / kFade);
    }
}

namespace PackCover
{
    void Begin() { s_since = GetTickCount64(), s_state = Wanted; }
    bool Held() { return s_state != Wanted; }
    bool Active() { return s_state != Off; }
    void End()
    {
        if (s_state == Off || s_state == Fading) return;
        s_since = GetTickCount64();
        s_state = Fading;
    }

    void Render(ID3D11Device* dev, ID3D11DeviceContext* ctx, ID3D11Texture2D* image, ID3D11RenderTargetView* target)
    {
        if (s_state == Off) return;
        if (s_state == Wanted)
        {
            MotionBlur::Hold(dev, ctx, image);
            s_since = GetTickCount64();
            s_state = Shown;
        }
        if (s_state == Shown && GetTickCount64() - s_since > kLongest) End();
        const float alpha = Alpha();
        if (alpha > 0.f) MotionBlur::PutHeld(dev, ctx, image, target, alpha);
        else s_state = Off, MotionBlur::DropHeld();
    }

    void Label()
    {
        const float alpha = Alpha();
        if (alpha <= 0.f) return;
        const char* text = "Applying resource pack";
        ImFont* font = ImGui::GetFont();
        const float size = 17.f, height = 36.f;
        const ImVec2 screen = ImGui::GetIO().DisplaySize, ts = font->CalcTextSizeA(size, FLT_MAX, 0.f, text);
        const float width = ts.x + 32.f;
        const ImVec2 at{floorf((screen.x - width) * .5f), floorf(screen.y * .14f)};
        ImDrawList* dl = ImGui::GetForegroundDrawList();
        dl->AddRectFilled(at, {at.x + width, at.y + height}, IM_COL32(14, 14, 16, static_cast<int>(225 * alpha)), 10.f);
        dl->AddText(font, size, {at.x + 16.f, floorf(at.y + (height - ts.y) * .5f)}, IM_COL32(236, 236, 240, static_cast<int>(255 * alpha)), text);
    }
}
