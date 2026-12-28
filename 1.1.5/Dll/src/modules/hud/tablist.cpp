// Tab List: Java-style player list while a key is held (Tab), from the server's player list
// (Game::PlayerList, Level +0x380): every listed player with their skin's face, also players out of
// render distance (the list entry carries the skin pixels).
#include "common.h"
#include "icons.h"
#include <map>

namespace ServerStatus
{
    int Ping();         // modules/hud/ping.cpp
    std::string Name(); // saved server name, "" when not saved
}

namespace
{
    using namespace ModuleUtil;

    std::atomic<bool> s_forceShow = false; // clawz.page "tablist:1" (screenshots without holding Tab)

    class TabList : public Module
    {
    public:
        enum { kStyle, kHeads, kHat, kNames, kSort, kHeader, kFooter, kSelf, kRows, kOpacity };
        TabList() : Module("Tab List", "Everyone on the server with their skin heads while you hold Tab", Category::Hud)
        {
            hud = true;
            holdKey = true;
            key = VK_TAB;
            keyHint = "Hold to show the list";
            settings.push_back(Setting::MakeChoice("Style", 0, {"Java", "Clawz"})
                                   .Descs({"Square cells on a dark backdrop, like Java Edition", "Rounded card in the Clawz look"}));
            settings.push_back(Setting::MakeToggle("Show heads", true).Desc("Each player's face from their skin"));
            settings.push_back(Setting::MakeToggle("Hat layer", true).Under(kHeads).Desc("The skin's outer head layer (hats, hair)"));
            settings.push_back(Setting::MakeChoice("Names", 0, {"Server colors", "Plain"})
                                   .Descs({"Ranks and colors as the server sends them", "White names without colors"}));
            settings.push_back(Setting::MakeChoice("Sort", 0, {"Alphabetical", "Server order"}));
            settings.push_back(Setting::MakeToggle("Header", true).Desc("Server name above the list"));
            settings.push_back(Setting::MakeToggle("Footer", true).Desc("Players online and your ping below the list"));
            settings.push_back(Setting::MakeToggle("Highlight yourself", true));
            settings.push_back(Setting::MakeSlider("Rows per column", 20.f, 8.f, 40.f, "%.0f").In("SIZE", "Rows per column"));
            settings.push_back(Setting::MakeSlider("Background opacity", 50.f, 0.f, 100.f, "%.0f%%").In("SIZE", "Background"));
        }

        bool DefaultPosition(ImVec2 display, ImVec2& pos) override
        {
            // Top centre, like Java's.
            const float w = hudSize.x > 0.f ? hudSize.x : 300.f;
            pos = {std::round((display.x - w) * 0.5f), 12.f};
            return true;
        }

        void OnDisable() override
        {
            for (auto& [id, h] : heads) Icons::Forget(h.key.c_str());
            heads.clear();
            shownT = 0.f;
        }

        ImVec2 OnHud(ImDrawList* dl, ImVec2 pos, bool preview) override
        {
            // Only in the world: Tab in the chat completes a name or command, in other screens it moves the focus.
            const bool held = ((key && State::keyDown[key] && InWorldInput()) || s_forceShow) && Game::LocalPlayer();
            shownT = Approach(shownT, held ? 1.f : 0.f, held ? 12.f : 8.f);
            if (shownT <= 0.f && !preview) return {0, 0};
            const ULONGLONG now = GetTickCount64();
            if (now - lastPoll >= 250 && (held || shownT > 0.f)) lastPoll = now, Poll();
            const bool sample = preview && !held && shownT <= 0.f;
            const std::vector<Row>& list = sample ? Sample() : rows;
            if (list.empty()) return {0, 0};

            const bool java = S(kStyle).choice == 0, heads_ = S(kHeads).on;
            const float fontSize = 13.f, rowH = 18.f, head = 16.f, cellGap = 1.f, colGap = java ? 4.f : 10.f, pad = java ? 4.f : 10.f;
            ImFont* font = Theme::Regular();
            ImFont* bold = Theme::Semi();
            const int perColumn = std::max(1, static_cast<int>(S(kRows).value));
            const int n = std::min(static_cast<int>(list.size()), 160);
            const int columns = (n + perColumn - 1) / perColumn, rowsShown = std::min(n, (n + columns - 1) / columns);

            // Column width = the widest name in it.
            std::vector<float> colW(columns, 0.f);
            for (int i = 0; i < n; ++i)
            {
                const std::string& name = list[i].name;
                const float w = RichText(nullptr, font, fontSize, {}, name.data(), name.data() + name.size(), 0, 0.f, bold);
                float& cw = colW[i / rowsShown];
                cw = std::max(cw, (heads_ ? head + 4.f : 0.f) + w + 6.f);
            }
            float listW = 0.f;
            for (float w : colW) listW += std::max(w, 90.f);
            listW += (columns - 1) * colGap;

            const std::string header = sample ? "Example Server" : headerText;
            char footer[64];
            const int ping = sample ? 42 : ping_;
            const char* noun = n == 1 ? "player" : "players";
            if (ping >= 0) snprintf(footer, sizeof footer, "%d %s  \xC2\xB7  %d ms", n, noun, ping);
            else snprintf(footer, sizeof footer, "%d %s", n, noun);
            const bool showHeader = S(kHeader).on, showFooter = S(kFooter).on;
            const float headerSize = 14.f, headerH = showHeader ? headerSize + 8.f : 0.f, footerH = showFooter ? fontSize + 8.f : 0.f;
            const float headerW = showHeader ? bold->CalcTextSizeA(headerSize, FLT_MAX, 0, header.c_str()).x : 0.f;
            const float footerW = showFooter ? font->CalcTextSizeA(fontSize, FLT_MAX, 0, footer).x : 0.f;
            const float innerW = std::max({listW, headerW, footerW});
            const float listH = rowsShown * rowH + (rowsShown - 1) * cellGap;
            const ImVec2 size = {innerW + pad * 2.f, headerH + listH + footerH + pad * 2.f};
            // Not placed by the user: centred on this frame's size (DefaultPosition only knows last
            // frame's, which is 0 right after the list was hidden: it showed up left, then jumped).
            // DrawHud scales around its pos (the original pos.x) by hudScale (and Stretch HUD), hence the division.
            if (hudX < 0.f)
            {
                const float sx = hudScale * State::hudStretch;
                const float want = std::round((ImGui::GetIO().DisplaySize.x - size.x * sx) * 0.5f);
                pos.x += (want - pos.x) / sx;
                hudPos.x = want;
            }

            const int vtx = dl->VtxBuffer.Size;
            const float bgAlpha = S(kOpacity).value / 100.f;
            if (java) dl->AddRectFilled(pos, pos + size, IM_COL32(0, 0, 0, int(255 * bgAlpha)));
            else
            {
                dl->AddRectFilled(pos, pos + size, WithAlpha(Theme::kHudBg, std::min(bgAlpha * 1.6f, 1.f)), 10.f);
                dl->AddRect(pos, pos + size, Theme::kHudBorder, 10.f);
            }
            float y = pos.y + pad;
            if (showHeader)
            {
                const float x = std::round(pos.x + (size.x - headerW) * 0.5f);
                RichText(dl, bold, headerSize, {x, y}, header.data(), header.data() + header.size(), Theme::kText, java ? 0.6f : 0.f);
                y += headerH;
            }

            // Cells: column-major (fills a column top to bottom, then the next), like Java.
            const float listX = pos.x + std::round((size.x - listW) * 0.5f);
            Icons::PixelArt(dl);
            float cx = listX;
            for (int c = 0; c < columns; ++c)
            {
                const float cw = std::max(colW[c], 90.f);
                for (int r = 0; r < rowsShown; ++r)
                {
                    const int i = c * rowsShown + r;
                    if (i >= n) break;
                    const Row& row = list[i];
                    const ImVec2 p = {cx, y + r * (rowH + cellGap)}, q = {cx + cw, p.y + rowH};
                    const ImU32 cell = row.self && S(kSelf).on ? WithAlpha(Theme::Accent(), java ? 0.35f : 0.22f)
                                       : java                  ? IM_COL32(255, 255, 255, 32)
                                                               : IM_COL32(255, 255, 255, 10);
                    dl->AddRectFilled(p, q, cell, java ? 0.f : 4.f);
                    float tx = p.x + 3.f;
                    if (heads_)
                    {
                        const ImVec2 hp = {p.x + 1.f, p.y + 1.f}, hq = {hp.x + head, hp.y + head};
                        DrawFace(dl, row, hp, hq);
                        tx = hq.x + 4.f;
                    }
                    const float ty = std::round(p.y + (rowH - fontSize) * 0.5f - 1.f);
                    RichText(dl, font, fontSize, {tx, ty}, row.name.data(), row.name.data() + row.name.size(), Theme::kText, java ? 0.6f : 0.f, bold);
                }
                cx += cw + colGap;
            }
            Icons::Smooth(dl);
            y += listH;
            if (showFooter)
            {
                y += 8.f;
                dl->AddText(font, fontSize, {std::round(pos.x + (size.x - footerW) * 0.5f), y}, Theme::kTextDim, footer);
            }
            // Fade in / out.
            if (shownT < 1.f && !sample)
                for (int i = vtx; i < dl->VtxBuffer.Size; ++i)
                {
                    ImU32& col = dl->VtxBuffer[i].col;
                    col = WithAlpha(col, EaseOutCubic(shownT));
                }
            return size;
        }

    private:
        struct Row
        {
            std::string name, sortKey;
            uint64_t uuid[2];
            bool self = false, hasSkin = false;
        };
        struct Head
        {
            std::string key;  // Icons cache key
            uintptr_t skin;   // pixels pointer it was made from (a new skin = a new vector)
            int height;
            ULONGLONG seen;
        };

        void DrawFace(ImDrawList* dl, const Row& row, ImVec2 a, ImVec2 b)
        {
            const Head* h = nullptr;
            if (row.hasSkin)
                if (auto it = heads.find(Key(row.uuid)); it != heads.end()) h = &it->second;
            ImTextureID tex = h ? textures[h->key] : 0;
            float th = h ? static_cast<float>(h->height) : 32.f;
            if (!tex)
            {
                // 1.1.5's vanilla steve.png is 64x64: assuming 64x32 put the face UVs on the shirt.
                tex = Icons::Texture("vanilla/textures/entity/steve");
                th = 64.f;
            }
            if (!tex)
            {
                dl->AddRectFilled(a, b, IM_COL32(120, 90, 70, 255));
                return;
            }
            dl->AddImage(tex, a, b, {8.f / 64.f, 8.f / th}, {16.f / 64.f, 16.f / th});
            if (S(kHat).on) dl->AddImage(tex, a, b, {40.f / 64.f, 8.f / th}, {48.f / 64.f, 16.f / th});
        }

        static std::string Key(const uint64_t uuid[2])
        {
            char s[48];
            snprintf(s, sizeof s, "tab:%016llx%016llx", static_cast<unsigned long long>(uuid[0]), static_cast<unsigned long long>(uuid[1]));
            return s;
        }

        // Reads the list and uploads new skins (render thread).
        void Poll()
        {
            static Game::ListedPlayer listed[512];
            const int n = Game::PlayerList(listed, 512);
            uint64_t me[2] = {};
            Game::PlayerUuid(Game::LocalPlayer(), me);
            const ULONGLONG now = GetTickCount64();
            const bool plain = S(kNames).choice == 1;
            rows.clear();
            for (int i = 0; i < n; ++i)
            {
                const Game::ListedPlayer& p = listed[i];
                Row r;
                std::string name = CleanText(p.name, strlen(p.name));
                if (const size_t nl = name.find('\n'); nl != std::string::npos) name.resize(nl); // first line only
                r.sortKey = StripCodes(name);
                if (r.sortKey.empty()) continue;
                r.name = plain ? r.sortKey : name;
                std::transform(r.sortKey.begin(), r.sortKey.end(), r.sortKey.begin(), [](char c) { return static_cast<char>(tolower(static_cast<unsigned char>(c))); });
                memcpy(r.uuid, p.uuid, sizeof r.uuid);
                r.self = p.uuid[0] == me[0] && p.uuid[1] == me[1];
                if (p.skin && S(kHeads).on)
                {
                    const std::string key = Key(p.uuid);
                    Head& h = heads[key];
                    if (h.key.empty() || h.skin != p.skin)
                    {
                        std::vector<uint8_t> px(p.skinSize);
                        if (Game::Read(reinterpret_cast<const void*>(p.skin), px.data(), px.size()))
                        {
                            h.key = key;
                            h.skin = p.skin;
                            h.height = static_cast<int>(p.skinSize / (64 * 4));
                            textures[key] = Icons::FromPixels(key.c_str(), px.data(), 64, h.height);
                        }
                    }
                    h.seen = now;
                    r.hasSkin = !h.key.empty();
                }
                rows.push_back(std::move(r));
            }
            if (S(kSort).choice == 0)
                std::stable_sort(rows.begin(), rows.end(), [](const Row& a, const Row& b) { return a.sortKey < b.sortKey; });
            // Players gone for a while: give their textures back.
            for (auto it = heads.begin(); it != heads.end();)
                if (now - it->second.seen > 15000)
                {
                    if (!it->second.key.empty()) Icons::Forget(it->second.key.c_str());
                    textures.erase(it->first);
                    it = heads.erase(it);
                }
                else ++it;
            if (!logged && n > 0)
            {
                logged = true;
                Log("tablist: %d listed players (first \"%s\", skin %zu bytes)", n, listed[0].name, listed[0].skinSize);
            }
            ping_ = ServerStatus::Ping();
            const std::string server = ServerStatus::Name();
            headerText = !server.empty() ? server : ping_ >= 0 ? "Players online" : "Players";
        }

        static const std::vector<Row>& Sample()
        {
            static std::vector<Row> rows = [] {
                std::vector<Row> v;
                for (const char* name : {"\xC2\xA7" "6[VIP] \xC2\xA7" "fAlex", "\xC2\xA7" "bEmma", "Liam", "\xC2\xA7" "aNoah", "Olivia",
                                         "\xC2\xA7" "c[MOD] \xC2\xA7" "fMason", "Ava", "Steve"})
                {
                    Row r;
                    r.name = name;
                    r.uuid[0] = r.uuid[1] = 0;
                    r.self = !strcmp(name, "Steve");
                    v.push_back(r);
                }
                return v;
            }();
            return rows;
        }

        std::vector<Row> rows;
        std::map<std::string, Head> heads;
        std::map<std::string, ImTextureID> textures;
        std::string headerText = "Players";
        int ping_ = -1;
        float shownT = 0.f;
        bool logged = false;
        ULONGLONG lastPoll = 0;
    };
}

Module* CreateTabList() { return new TabList(); }

void TabListDebugShow(bool on) { s_forceShow = on; }
