// Nametags: own tags for players (Level +0x30), drawn on the world layer. Name = account name
// (Player +0x1258) or the server's name tag (vtable +0x178: ranks, levels, extra lines, § colors).
// Vanilla player tags hidden by skipping the game's entity name tag renderer for players.
#include "common.h"
#include "doll.h"
#include <string>

namespace
{
    using namespace ModuleUtil;

    // Server tags: drop formatting codes ("§a", optional) and private-use code points (server icon
    // glyphs, U+E000..U+F8FF, no glyph in our font); trim each line.
    std::string CleanTag(const char* in, bool keepCodes)
    {
        std::string out;
        for (const unsigned char* c = reinterpret_cast<const unsigned char*>(in); *c;)
        {
            if (c[0] == 0xC2 && c[1] == 0xA7) // §
            {
                if (keepCodes && c[2]) out.append(reinterpret_cast<const char*>(c), 3);
                c += c[2] ? 3 : 2;
                continue;
            }
            if ((c[0] == 0xEE || (c[0] == 0xEF && c[1] < 0xA4)) && c[1] && c[2]) { c += 3; continue; }
            out += static_cast<char>(*c++);
        }
        // Trim spaces around lines, collapse doubled spaces left by removed icons.
        std::string trimmed;
        for (const char ch : out)
        {
            if (ch == ' ' && (trimmed.empty() || trimmed.back() == ' ' || trimmed.back() == '\n')) continue;
            if (ch == '\n' && !trimmed.empty() && trimmed.back() == ' ') trimmed.pop_back();
            trimmed += ch;
        }
        while (!trimmed.empty() && (trimmed.back() == ' ' || trimmed.back() == '\n')) trimmed.pop_back();
        return trimmed;
    }

    // Health the server writes into the tag ("8❤" / "8 ♥"): the game itself only gets 20 for others.
    bool TagHealth(const std::string& plain, float& hp)
    {
        for (const char* heart : {"\xE2\x9D\xA4", "\xE2\x99\xA5"})
            for (size_t at = plain.find(heart); at != std::string::npos; at = plain.find(heart, at + 1))
            {
                size_t end = at;
                while (end > 0 && plain[end - 1] == ' ') --end;
                size_t start = end;
                while (start > 0 && (isdigit(static_cast<unsigned char>(plain[start - 1])) || plain[start - 1] == '.')) --start;
                if (start == end) continue;
                hp = static_cast<float>(atof(plain.substr(start, end - start).c_str()));
                return true;
            }
        return false;
    }

    // ------------------------------------------------------------ Nametags
    class Nametags : public Module
    {
    public:
        Nametags() : Module("Nametags", "Clean nametags with health and distance", Category::World)
        {
            settings.push_back(Setting::MakeChoice("Name", 0, {"Username", "Server tag"}));
            settings.push_back(Setting::MakeToggle("Health", true));
            settings.push_back(Setting::MakeToggle("Distance", false));
            settings.push_back(Setting::MakeToggle("Hide vanilla nametags", true));
            settings.push_back(Setting::MakeToggle("Show your own", false));
            settings.push_back(Setting::MakeToggle("Real players only", true).Desc("Skips server NPCs (no account name, or not in the player list)"));
            settings.push_back(Setting::MakeSlider("Scale", 1.f, 0.6f, 1.8f, "%.1fx"));
            settings.push_back(Setting::MakeSlider("Background", 0.8f, 0.f, 1.f, "%.2f"));
        }
        enum { kName, kHealth, kDistance, kHideVanilla, kOwn, kRealOnly, kScale, kBackground };

        bool HideVanilla() const { return enabled && settings[kHideVanilla].on; }

        // On the game's world layer (under its HUD and screens); the overlay only if that hook is missing.
        void OnWorldOverlay(ImDrawList* dl) override { DrawAll(dl); }
        void OnOverlay(ImDrawList* dl) override
        {
            if (!Modules::WorldOverlayActive()) DrawAll(dl);
        }

    private:
        void DrawAll(ImDrawList* dl)
        {
            const uintptr_t local = Game::LocalPlayer();
            if (!local || !World::Ready()) return;
            uintptr_t players[64];
            const int n = Game::Players(players, 64);
            const bool own = settings[kOwn].on && Perspective() != 0;
            bool sawLocal = false;
            // Farthest first, so nearer tags are drawn on top.
            struct Tag { uintptr_t p; float dist; Vec3 at; };
            Tag tags[64];
            int count = 0;
            for (int i = 0; i < n; ++i)
            {
                if (players[i] == local && (sawLocal = true, !own)) continue;
                if (players[i] != local && settings[kRealOnly].on && !Game::RealPlayer(players[i])) continue;
                Vec3 eye;
                if (!World::EntityPos(players[i], eye)) continue;
                const Vec3 at = eye + Vec3{0.f, 0.62f, 0.f};
                tags[count++] = {players[i], World::Distance(at), at};
            }
            // The local player isn't always in the level's player list: add it ourselves.
            if (own && !sawLocal && count < 64)
                if (Vec3 eye; World::EntityPos(local, eye))
                {
                    const Vec3 at = eye + Vec3{0.f, 0.62f, 0.f};
                    tags[count++] = {local, World::Distance(at), at};
                }
            std::sort(tags, tags + count, [](const Tag& a, const Tag& b) { return a.dist > b.dist; });
            for (int i = 0; i < count; ++i) Draw(dl, tags[i].p, tags[i].at, tags[i].dist);
        }

        void Draw(ImDrawList* dl, uintptr_t player, const Vec3& at, float dist)
        {
            ImVec2 s;
            if (!World::Project(at, s)) return;
            char raw[256] = "", user[64] = "";
            Game::EntityName(player, raw, sizeof raw);
            const std::string plain = CleanTag(raw, false);
            std::string text;
            if (settings[kName].choice == 1) text = CleanTag(raw, true);
            if (text.empty() && Game::PlayerUsername(player, user, sizeof user)) text = CleanTag(user, false);
            if (text.empty()) text = plain.substr(0, plain.find('\n'));
            if (text.empty()) return;

            float cur = 0.f, max = 0.f;
            bool health = false;
            if (settings[kHealth].on)
            {
                const bool attribute = Game::Health(player, cur, max);
                float tagHp = 0.f;
                if (TagHealth(plain, tagHp))
                {
                    // Server-tag mode already shows it; otherwise show the server's number.
                    health = settings[kName].choice != 1;
                    cur = tagHp;
                    if (!attribute || max < tagHp) max = std::max(20.f, tagHp);
                }
                else health = attribute;
            }
            DrawTag(dl, s, text, health, cur, max, dist);
        }

        // The tag itself, bottom-centred on `s` (also drawn by the preview). First line = name +
        // health + distance; further lines (server tags) centred below it.
        void DrawTag(ImDrawList* dl, ImVec2 s, const std::string& text, bool health, float cur, float max, float dist)
        {
            // Constant on-screen size up close, shrinking a little with distance.
            const float k = settings[kScale].value * std::clamp(1.25f - dist * 0.012f, 0.65f, 1.25f);
            const float size = 16.f * k, smallSize = 13.f * k, padX = 9.f * k, padY = 5.f * k, gap = 7.f * k, lineGap = 2.f * k;
            ImFont* font = Theme::Semi();

            const char* begin = text.c_str();
            const char* end = begin + text.size();
            const char* firstEnd = std::find(begin, end, '\n');
            const float nameW = RichText(nullptr, font, size, {}, begin, firstEnd, 0);
            const float lineH = font->CalcTextSizeA(size, FLT_MAX, 0.f, "Ag").y;

            char hp[16] = "", dst[16] = "";
            ImU32 hpColor = Theme::kText;
            if (health && max > 0.f)
            {
                snprintf(hp, sizeof hp, "%.0f", std::ceil(cur));
                const float t = std::clamp(cur / max, 0.f, 1.f);
                hpColor = t > 0.5f ? Lerp(IM_COL32(255, 210, 90, 255), IM_COL32(110, 225, 130, 255), (t - 0.5f) * 2.f)
                                   : Lerp(IM_COL32(240, 85, 85, 255), IM_COL32(255, 210, 90, 255), t * 2.f);
            }
            if (settings[kDistance].on) snprintf(dst, sizeof dst, "%.0fm", dist);
            const ImVec2 hs = hp[0] ? font->CalcTextSizeA(smallSize, FLT_MAX, 0.f, hp) : ImVec2{};
            const ImVec2 ds = dst[0] ? font->CalcTextSizeA(smallSize, FLT_MAX, 0.f, dst) : ImVec2{};
            const float firstW = nameW + (hp[0] ? gap + hs.x : 0.f) + (dst[0] ? gap + ds.x : 0.f);

            // Further lines of a server tag.
            struct Line { const char* b; const char* e; float w; };
            Line lines[6];
            int lineCount = 0;
            for (const char* l = firstEnd; l < end && lineCount < 6;)
            {
                ++l; // past '\n'
                const char* le = std::find(l, end, '\n');
                if (le > l) lines[lineCount++] = {l, le, RichText(nullptr, font, size, {}, l, le, 0)};
                l = le;
            }
            float contentW = firstW;
            for (int i = 0; i < lineCount; ++i) contentW = std::max(contentW, lines[i].w);

            const float w = padX * 2.f + contentW;
            const float h = padY * 2.f + lineH + lineCount * (lineH + lineGap);
            const ImVec2 a{std::round(s.x - w * 0.5f), std::round(s.y - h)}, b{a.x + w, a.y + h};
            const float bg = settings[kBackground].value;
            if (bg > 0.f)
            {
                dl->AddRectFilled(a, b, WithAlpha(Theme::kHudBg, bg / 0.85f), 7.f * k);
                dl->AddRect(a, b, WithAlpha(Theme::kHudBorder, bg), 7.f * k);
            }
            float x = std::round(s.x - firstW * 0.5f);
            RichText(dl, font, size, {x, a.y + padY}, begin, firstEnd, Theme::kText);
            x += nameW;
            // Digits centred on the name's capital letters (centring the line boxes sits them low).
            auto capMid = [&](float sz, ImWchar c) {
                const ImFontGlyph* g = font->GetFontBaked(sz)->FindGlyph(c);
                return g ? (g->Y0 + g->Y1) * 0.5f : sz * 0.5f;
            };
            const float smallY = std::round(a.y + padY + capMid(size, 'H') - capMid(smallSize, '0'));
            if (hp[0])
            {
                x += gap;
                dl->AddText(font, smallSize, {x, smallY}, hpColor, hp);
                x += hs.x;
            }
            if (dst[0])
            {
                x += gap;
                dl->AddText(font, smallSize, {x, smallY}, Theme::kTextDim, dst);
            }
            float y = a.y + padY + lineH + lineGap;
            for (int i = 0; i < lineCount; ++i, y += lineH + lineGap)
                RichText(dl, font, size, {std::round(s.x - lines[i].w * 0.5f), y}, lines[i].b, lines[i].e, Theme::kText);
        }

    public:
        // ---- preview: a player (your skin and name) that takes hits, at a near / mid / far distance.
        bool HasPreview() const override { return true; }
        const char* PreviewOption(std::vector<const char*>& choices, int& def) override
        {
            choices = {"Near", "Mid", "Far"};
            def = 0;
            return "Distance";
        }
        const char* PreviewHint(int) override { return "Click to hit"; }

        void OnPreview(ImDrawList* dl, ImVec2 a, ImVec2 b, int option, const PreviewInput& in) override
        {
            const float dt = std::min(ImGui::GetIO().DeltaTime, 0.1f);
            m_time += dt;
            // Health: a hit every 1.6 s (or on click) takes 2-5 hearts' worth; at 4 or less it heals back up.
            m_next -= dt;
            if (m_healing)
            {
                m_hp = std::min(m_hp + dt * 12.f, 20.f);
                if (m_hp >= 20.f) m_healing = false, m_next = 0.8f;
            }
            else if (in.clicked || m_next <= 0.f)
            {
                m_hp = std::max(m_hp - (2.f + static_cast<float>(rand() % 4)), 1.f);
                m_hurt = 0.5f;
                m_next = 1.6f;
                if (m_hp <= 4.f) m_healing = true;
            }
            m_hurt = std::max(m_hurt - dt, 0.f);

            static const float kDist[] = {3.f, 12.f, 30.f}, kHeight[] = {0.5f, 0.3f, 0.16f}; // metres, model height / box
            const int d = std::clamp(option, 0, 2);
            const float box = b.y - a.y, height = box * kHeight[d];
            const float cx = (a.x + b.x) * 0.5f, feet = b.y - box * 0.14f;
            const float side = height / 0.62f; // Doll::Draw: the model is 0.62 of the rect tall
            const ImVec2 ra = {cx - side * 0.5f, feet - height * 0.5f - side * 0.5f}, rb = {ra.x + side, ra.y + side};

            const Doll::Skin skin = Doll::PreviewSkin(0);
            if (!skin.tex) return;
            Doll::Pose pose;
            pose.yaw = -20.f + std::sin(m_time * 0.6f) * 25.f;
            pose.pitch = 8.f;
            pose.swing = std::sin(m_time * 2.2f) * 4.f;
            pose.hop = std::sin(m_hurt / 0.5f * kPi) * 1.6f;
            // Hurt flash: Hit Color's color while that module is on, else vanilla red.
            ImU32 hurt = 0;
            if (m_hurt > 0.f)
            {
                hurt = IM_COL32(255, 0, 0, 110);
                for (Module* m : Modules::All())
                    if (m->enabled && !strcmp(m->name, "Hit Color") && m->settings.size() >= 2)
                        hurt = (m->settings[0].color & ~IM_COL32_A_MASK) |
                               (ImU32(255.f * m->settings[1].value / 100.f) << IM_COL32_A_SHIFT);
            }
            const ImVec2 head = Doll::Draw(dl, ra, rb, skin.tex, skin.height, skin.slim, pose, hurt);

            // Your name as your in-world tag would show it.
            std::string name;
            if (skin.own)
                if (const uintptr_t p = Game::LocalPlayer())
                {
                    char raw[256] = "", user[64] = "";
                    if (settings[kName].choice == 1 && Game::EntityName(p, raw, sizeof raw)) name = CleanTag(raw, true);
                    if (name.empty() && Game::PlayerUsername(p, user, sizeof user)) name = user;
                }
            if (name.empty()) name = "Steve";
            DrawTag(dl, {cx, head.y - 6.f}, name, settings[kHealth].on, std::ceil(m_hp), 20.f, kDist[d]);
        }

    private:
        float m_time = 0.f, m_next = 1.f, m_hp = 20.f, m_hurt = 0.f;
        bool m_healing = false;
    };
    Nametags* s_nametags;
    void** s_playerVTables[2];

    // Entity name tag renderer @0x140561e70 (renderer, entity, const std::string& tag, partial):
    // draws the tag above any named mob (reads the tag inline, so hooking getNameTag misses it).
    // Skipped for players while Hide vanilla nametags is on.
    using RenderNameFn = void(__fastcall*)(void* self, void* entity, void* tag, float partial);
    RenderNameFn oRenderName;
    void __fastcall hkRenderName(void* self, void* entity, void* tag, float partial)
    {
        if (s_nametags && s_nametags->HideVanilla() && entity)
        {
            void** vtable = nullptr;
            if (Game::Read(reinterpret_cast<uintptr_t>(entity), vtable) && vtable &&
                (vtable == s_playerVTables[0] || vtable == s_playerVTables[1]))
                return;
        }
        oRenderName(self, entity, tag, partial);
    }
}

Module* CreateNametags()
{
    s_nametags = new Nametags();
    s_playerVTables[0] = Game::FindVTable(".?AVRemotePlayer@@");
    s_playerVTables[1] = Game::FindVTable(".?AVLocalPlayer@@");
    uint8_t* render = Modules::FindPattern(
        "48 8B C4 48 89 58 10 48 89 68 18 56 48 81 EC 80 00 00 00 49 83 78 10 00 49 8B E8 0F 29 78 D8 48 8B DA 0F 28 FB 48 8B F1");
    // Own tags work without the hook; only hiding the vanilla ones needs it.
    if (!Hook(render, &hkRenderName, reinterpret_cast<void**>(&oRenderName), "entity name tag renderer"))
        Log("nametags: vanilla tags can't be hidden");
    s_nametags->available = true;
    return s_nametags;
}
