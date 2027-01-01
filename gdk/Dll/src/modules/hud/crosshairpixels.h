#pragma once
// The player's own crosshair: a small picture of colored pixels (Custom Crosshair, style "My own"). No game code or UI in here.
// Editor: ui\crosshaireditor.cpp.
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <utility>
#include <vector>

struct CrosshairPixels
{
    static constexpr int kMax = 31;
    static constexpr int kSizes[] = {15, 23, 31}; // odd: there is a pixel in the middle
    enum Shape { kCross, kDot, kCircle, kTShape };

    int size = 15;
    std::array<uint32_t, kMax * kMax> cells{}; // IM_COL32, row by row, `size` per row; 0 = empty

    bool operator==(const CrosshairPixels&) const = default;
    bool Inside(int x, int y) const { return x >= 0 && y >= 0 && x < size && y < size; }
    uint32_t At(int x, int y) const { return Inside(x, y) ? cells[y * size + x] : 0; }
    bool Empty() const { return std::ranges::all_of(cells, [](uint32_t c) { return !c; }); }
    void Clear() { cells.fill(0); }
    void Set(int x, int y, uint32_t color)
    {
        if (Inside(x, y)) cells[y * size + x] = color >> 24 ? color : 0; // fully transparent = empty
    }

    // Another canvas size, the picture stays in the middle.
    void Resize(int to)
    {
        CrosshairPixels out;
        out.size = to;
        const int move = (to - size) / 2;
        for (int y = 0; y < size; ++y)
            for (int x = 0; x < size; ++x) out.Set(x + move, y + move, At(x, y));
        *this = out;
    }
    // Would it cut something off?
    bool Fits(int to) const
    {
        const int cut = (size - to) / 2;
        for (int y = 0; y < size; ++y)
            for (int x = 0; x < size; ++x)
                if (At(x, y) && (x < cut || y < cut || x >= size - cut || y >= size - cut)) return false;
        return true;
    }

    // The picture as few rectangles: rect(x0, y0, x1, y1, color), the ends not included. together(x, y, x2, y2) = may the two be in one?
    template <class Together, class Rect>
    void Rects(Together&& together, Rect&& rect) const
    {
        std::array<bool, kMax * kMax> done{};
        for (int y = 0; y < size; ++y)
            for (int x = 0; x < size; ++x)
            {
                const uint32_t color = At(x, y);
                if (!color || done[y * size + x]) continue;
                const auto fits = [&](int nx, int ny) { return At(nx, ny) == color && !done[ny * size + nx] && together(x, y, nx, ny); };
                int x1 = x + 1, y1 = y + 1;
                while (fits(x1, y)) ++x1;
                const auto row = [&] {
                    for (int i = x; i < x1; ++i)
                        if (!fits(i, y1)) return false;
                    return true;
                };
                while (row()) ++y1;
                for (int j = y; j < y1; ++j)
                    for (int i = x; i < x1; ++i) done[j * size + i] = true;
                rect(x, y, x1, y1, color);
            }
    }

    void Fill(int x, int y, uint32_t color)
    {
        if (!Inside(x, y)) return;
        const uint32_t from = At(x, y);
        if (!(color >> 24)) color = 0;
        if (from == color) return;
        std::vector<std::pair<int, int>> open{{x, y}};
        while (!open.empty())
        {
            const auto [cx, cy] = open.back();
            open.pop_back();
            if (!Inside(cx, cy) || At(cx, cy) != from) continue;
            Set(cx, cy, color);
            for (const auto& [dx, dy] : {std::pair{1, 0}, {-1, 0}, {0, 1}, {0, -1}}) open.emplace_back(cx + dx, cy + dy);
        }
    }

    void Draw(Shape shape, uint32_t color)
    {
        Clear();
        const int m = size / 2, gap = 2, arm = 5;
        for (int y = 0; y < size; ++y)
            for (int x = 0; x < size; ++x)
            {
                const int dx = x - m, dy = y - m, far_ = std::max(std::abs(dx), std::abs(dy));
                const bool axis = (!dx || !dy) && far_ >= gap && far_ <= arm;
                const bool on = shape == kDot      ? far_ <= 1
                                : shape == kCircle ? std::fabs(std::sqrt(float(dx * dx + dy * dy)) - arm) < 0.5f
                                                   : axis && (shape == kCross || dy >= 0);
                if (on) Set(x, y, color);
            }
    }

    // One line for the config: "15;FFFFFFFF,FF0000FF;112.3a10.b": size, colors, then the pixels in order as counted letters
    // (a = first color, . = empty). A picture with more colors than letters gets the nearest one it has.
    static constexpr const char* kLetters = "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ";
    static constexpr size_t kColors = 52;
    std::string Encode() const
    {
        std::vector<uint32_t> colors;
        std::string pixels;
        char last = 0;
        int run = 0;
        const auto flush = [&] {
            if (run > 1) pixels += std::to_string(run);
            if (run) pixels += last;
            run = 0;
        };
        for (int i = 0; i < size * size; ++i)
        {
            char c = '.';
            if (const uint32_t color = cells[i])
            {
                size_t at = std::ranges::find(colors, color) - colors.begin();
                if (at == colors.size() && at < kColors) colors.push_back(color);
                else if (at == colors.size()) at = Nearest(colors, color);
                c = kLetters[at];
            }
            if (c != last) flush(), last = c;
            ++run;
        }
        flush();
        std::string out = std::to_string(size) + ";";
        for (size_t i = 0; i < colors.size(); ++i)
        {
            char hex[12];
            snprintf(hex, sizeof hex, "%s%08X", i ? "," : "", colors[i]);
            out += hex;
        }
        return out + ";" + pixels;
    }
    // False (and nothing changed) when the text is no such picture.
    bool Decode(const std::string& text)
    {
        const size_t first = text.find(';'), second = first == std::string::npos ? first : text.find(';', first + 1);
        if (second == std::string::npos) return false;
        CrosshairPixels out;
        out.size = atoi(text.c_str());
        if (std::ranges::find(kSizes, out.size) == std::end(kSizes)) return false;
        std::vector<uint32_t> colors;
        for (size_t at = first + 1; at < second; at += 9) colors.push_back(static_cast<uint32_t>(strtoul(text.substr(at, 8).c_str(), nullptr, 16)));
        int i = 0, run = 0;
        for (size_t at = second + 1; at < text.size(); ++at)
        {
            const char c = text[at];
            if (c >= '0' && c <= '9')
            {
                run = run * 10 + (c - '0');
                if (run > kMax * kMax) return false;
                continue;
            }
            const char* letter = c == '.' ? nullptr : strchr(kLetters, c);
            if (c != '.' && (!letter || static_cast<size_t>(letter - kLetters) >= colors.size())) return false;
            for (run = std::max(run, 1); run; --run, ++i)
            {
                if (i >= out.size * out.size) return false;
                out.cells[i] = letter ? colors[letter - kLetters] : 0;
            }
        }
        if (i != out.size * out.size) return false;
        *this = out;
        return true;
    }

private:
    static size_t Nearest(const std::vector<uint32_t>& colors, uint32_t color)
    {
        size_t best = 0;
        int least = INT32_MAX;
        for (size_t i = 0; i < colors.size(); ++i)
        {
            int d = 0;
            for (int s = 0; s < 32; s += 8)
            {
                const int e = int(colors[i] >> s & 0xFF) - int(color >> s & 0xFF);
                d += e * e;
            }
            if (d < least) least = d, best = i;
        }
        return best;
    }
};

// The module's side of the editor (crosshair.cpp).
class Module;
struct Setting;
namespace OwnCrosshair
{
    CrosshairPixels& Pixels();
    void Changed();        // the player drew something
    Module& Owner();       // Custom Crosshair
    bool Chosen();         // its style is "My own"
    Setting& PixelSize();
}
