// Skin Stealer: wear another player's skin with its 3D model (game/skinwear.h), or save it as %LOCALAPPDATA%\Clawz\Skins\<name>.png
// (one folder for all versions; a 3D skin's model goes beside it as .geo.json). The skins come from the server's player list,
// like the Tab List's heads: also players far away.
#include "common.h"
#include "form.h"
#include "icons.h"
#include "paths.h"
#include "skinmodel.h"
#include "skinwear.h"
#include "world.h"
#include <map>

namespace Ui { void NotifyInfo(const char* title, const char* sub, unsigned icon, float seconds); }

namespace
{
    using namespace ModuleUtil;

    constexpr unsigned kWearIcon = 0xE77B, kSaveIcon = 0xE896, kDoneIcon = 0xE73E, kFolderIcon = 0xE838;
    constexpr int kTile = 32; // px of a face in the list

    std::string Lower(std::string s)
    {
        std::transform(s.begin(), s.end(), s.begin(), [](char c) { return static_cast<char>(tolower(static_cast<unsigned char>(c))); });
        return s;
    }

    // Standard player boxes: the picture alone is the whole skin. Others (Character Creator, 3D skins) have their own model.
    bool Plain(const Game::SkinImage& s)
    {
        const std::string g = Lower(s.geometry);
        return (!s.custom || g.rfind("geometry.humanoid", 0) == 0) && (s.textureWidth == s.textureHeight || s.textureWidth == s.textureHeight * 2);
    }
    const char* Kind(const Game::SkinImage& s)
    {
        if (!Plain(s)) return "3D skin";
        return Lower(s.geometry + s.id).find("slim") != std::string::npos ? "Slim" : "Wide";
    }

    // Names carry colors, ranks and a second line on servers.
    std::string PlainName(const std::string& listed)
    {
        std::string s = CleanText(listed.c_str(), listed.size());
        if (const size_t nl = s.find('\n'); nl != std::string::npos) s.resize(nl);
        return StripCodes(s);
    }

    std::wstring Folder()
    {
        std::wstring d = Paths::DirW(); // Clawz\<version>, with a backslash at the end
        d.resize(d.find_last_of(L'\\', d.size() - 2) + 1);
        d += L"Skins\\";
        CreateDirectoryW(d.c_str(), nullptr);
        return d;
    }
    std::string FileBytes(const std::wstring& path)
    {
        std::string out;
        FILE* f = nullptr;
        if (_wfopen_s(&f, path.c_str(), L"rb") || !f) return out;
        char part[4096];
        while (const size_t n = fread(part, 1, sizeof part, f)) out.append(part, n);
        fclose(f);
        return out;
    }

    // <name>.png; another skin of the same player becomes "<name> (2).png". false = it couldn't be written.
    bool SaveSkin(const Game::SkinImage& s, const std::string& player, uintptr_t impl)
    {
        std::wstring name(player.size(), 0);
        name.resize(MultiByteToWideChar(CP_UTF8, 0, player.data(), static_cast<int>(player.size()), name.data(), static_cast<int>(name.size())));
        for (wchar_t& c : name)
            if (c < 32 || wcschr(L"<>:\"/\\|?*.", c)) c = L'_';
        if (name.size() > 64) name.resize(64);
        name = name.substr(0, name.find_last_not_of(L' ') + 1);
        if (name.empty()) name = L"skin";
        static const wchar_t* const kReserved[] = {L"con", L"prn", L"aux", L"nul"}; // Windows' device names
        for (const wchar_t* r : kReserved)
            if (!_wcsicmp(name.c_str(), r)) name += L"_";

        // The texture itself, without the parts ReadSkin adds below and beside it.
        std::string rgba(size_t(s.textureWidth) * s.textureHeight * 4, 0);
        for (unsigned y = 0; y < s.textureHeight; ++y)
            memcpy(&rgba[size_t(y) * s.textureWidth * 4], &s.rgba[size_t(y) * s.width * 4], size_t(s.textureWidth) * 4);
        const std::wstring folder = Folder(), temp = folder + L"~saving.tmp";
        if (!Icons::SavePng(temp, reinterpret_cast<const uint8_t*>(rgba.data()), s.textureWidth, s.textureHeight)) return false;
        const std::string bytes = FileBytes(temp);
        for (int n = 1; n < 1000 && !bytes.empty(); ++n)
        {
            const std::wstring path = folder + name + (n > 1 ? L" (" + std::to_wstring(n) + L")" : L"") + L".png";
            if (MoveFileExW(temp.c_str(), path.c_str(), 0))
            {
                if (!Plain(s)) Game::DumpSkin(impl, path.substr(0, path.size() - 4) + L".geo.json");
                return true;
            }
            if (FileBytes(path) != bytes) continue;
            DeleteFileW(temp.c_str()); // has it already
            return true;
        }
        DeleteFileW(temp.c_str());
        return false;
    }

    class SkinStealer : public Module
    {
    public:
        SkinStealer() : Module("Skin Stealer", "Wear other players' skins, 3D ones too", Category::Misc)
        {
            settings.push_back(Setting::MakeKey("Copy skin key", 0).Desc("Wear the skin of the player you look at"));
        }

        void OnKey(int vk) override
        {
            if (vk != settings[0].key) return;
            uintptr_t players[256];
            const int n = World::Players(players, 256);
            const ImVec2 size = ImGui::GetIO().DisplaySize;
            uintptr_t best = 0;
            float nearest = size.y * 0.15f; // this far from the crosshair at most
            for (int i = 0; i < n; ++i)
            {
                World::Vec3 mn, mx;
                ImVec2 top, bottom;
                if (players[i] == Game::LocalPlayer() || !World::ActorBox(players[i], mn, mx)) continue;
                const float x = (mn.x + mx.x) * 0.5f, z = (mn.z + mx.z) * 0.5f;
                if (!World::Project({x, mx.y, z}, top) || !World::Project({x, mn.y, z}, bottom)) continue;
                const float y = std::clamp(size.y * 0.5f, std::min(top.y, bottom.y), std::max(top.y, bottom.y));
                const float away = std::hypot((top.x + bottom.x) * 0.5f - size.x * 0.5f, y - size.y * 0.5f);
                if (away < nearest) nearest = away, best = players[i];
            }
            char name[128] = "";
            const uintptr_t skin = Game::PlayerSkin(best);
            if (!skin) return Ui::NotifyInfo("No skin copied", "Look at a player", kWearIcon, 2.5f);
            Game::PlayerUsername(best, name, sizeof name);
            SkinWear::Wear(skin, PlainName(name));
        }

        void OnEnable() override { SkinWear::TakeResult(); }
        void OnDisable() override { SkinWear::Restore(); }

        void OnFrame() override
        {
            if (const int r = SkinWear::TakeResult(); r < 0)
                Ui::NotifyInfo("Couldn't change the skin", Game::LocalPlayer() ? "Try again in a moment" : "Join a server first", kWearIcon, 2.5f);
            else if (r) Ui::NotifyInfo("Skin changed", SkinWear::Worn() ? SkinWear::WornName().c_str() : "Your own skin", kWearIcon, 2.5f);
        }

        void OnSettingsPage(float width) override
        {
            const ULONGLONG now = GetTickCount64();
            if (now - m_polled >= 250) m_polled = now, Poll();
            if (SkinWear::Worn())
            {
                Theme::Section("WEARING");
                const std::string name = SkinWear::WornName();
                const int r = Theme::ActionCard("##worn", name.empty() ? "Player" : name.c_str(), "Copied skin", "Take off", "Save", width);
                if (r == 1) SkinWear::Restore();
                if (r == 2) SaveWorn(name);
            }
            Theme::Section("PLAYERS");
            if (Theme::Button("##skinfolder", "Open folder", kFolderIcon, width)) OpenFolder();
            if (m_players.empty()) return ImGui::TextDisabled("  Join a server to see its players.");
            if (Theme::Button("##saveall", "Save all", kSaveIcon, width)) SaveAll();
            if (m_players.size() > 8) Theme::TextField("find", nullptr, "Find a player", m_find, sizeof m_find, width);
            ImGui::Dummy({0, 4});
            const std::string find = Lower(m_find);
            for (Player* p : m_players)
            {
                if (p->kind.empty() || (m_players.size() > 8 && Lower(p->name).find(find) == std::string::npos)) continue;
                const unsigned buttons[] = {kWearIcon, p->saved == p->skin ? kDoneIcon : kSaveIcon};
                const int r = Theme::IconRow(p->id.c_str(), p->face, p->name.c_str(), p->kind.c_str(), buttons, 2, p->impl == SkinWear::WornSkin(), p->hover, width);
                if (r == 0 || r == 1)
                {
                    if (!enabled) Modules::SetEnabled(*this, true);
                    SkinWear::Wear(p->impl, p->name);
                }
                else if (r == 2)
                {
                    Game::SkinImage skin;
                    if (Read(*p, skin) && Save(skin, p->name, p->impl)) p->saved = p->skin;
                }
                ImGui::SetCursorPosY(ImGui::GetCursorPosY() - 6.f); // list rows sit 6 px apart
            }
        }

    private:
        struct Player
        {
            std::string id, name, kind; // Icons cache key; kind: empty until its skin was read
            uintptr_t impl = 0, skin = 0, read = 0, saved = 0; // pixel buffers: now, the shown face's, the saved file's
            ImTextureID face = 0;
            float hover = 0.f;
            ULONGLONG seen = 0;
        };
        std::map<std::string, Player> m_known;
        std::vector<Player*> m_players; // by name
        ULONGLONG m_polled = 0;
        char m_find[32] = "";

        static bool Save(const Game::SkinImage& skin, const std::string& name, uintptr_t impl)
        {
            const bool ok = SaveSkin(skin, name, impl);
            Said(ok, name);
            return ok;
        }

        // Not from the player list: its player may have left.
        static void SaveWorn(const std::string& name)
        {
            const bool ok = SkinWear::ReadWorn([&](uintptr_t impl) {
                Game::SkinImage skin;
                return ReadImpl(impl, skin) && SaveSkin(skin, name, impl);
            });
            Said(ok, name);
        }
        static void Said(bool saved, const std::string& name)
        {
            Ui::NotifyInfo(saved ? "Skin saved" : "Couldn't save the skin", name.c_str(), saved ? kDoneIcon : kSaveIcon, 2.5f);
        }

        void SaveAll()
        {
            int saved = 0;
            for (Player* p : m_players)
            {
                Game::SkinImage skin;
                if (p->saved == p->skin || (Read(*p, skin) && SaveSkin(skin, p->name, p->impl))) p->saved = p->skin, ++saved;
            }
            char text[48];
            snprintf(text, sizeof text, "%d of %zu players", saved, m_players.size());
            Ui::NotifyInfo("Skins saved", text, kDoneIcon, 2.5f);
        }

        static void OpenFolder()
        {
            std::wstring command = L"explorer.exe \"" + Folder();
            command.back() = L'"'; // instead of the last backslash
            STARTUPINFOW start{sizeof start};
            PROCESS_INFORMATION process{};
            if (!CreateProcessW(nullptr, command.data(), nullptr, nullptr, FALSE, 0, nullptr, nullptr, &start, &process)) return;
            CloseHandle(process.hThread), CloseHandle(process.hProcess);
        }

        // The head's front with the hat over it, enlarged without blur.
        static ImTextureID Face(const std::string& key, const Game::SkinImage& s)
        {
            std::vector<uint8_t> out(kTile * kTile * 4);
            const auto at = [&](const float* uv, int x, int y) {
                const float u = uv[0] + (uv[2] - uv[0]) * (x + 0.5f) / kTile, v = uv[1] + (uv[3] - uv[1]) * (y + 0.5f) / kTile;
                const unsigned px = std::min(static_cast<unsigned>(std::max(u, 0.f) * s.width), s.width - 1);
                const unsigned py = std::min(static_cast<unsigned>(std::max(v, 0.f) * s.height), s.height - 1);
                return reinterpret_cast<const uint8_t*>(&s.rgba[(size_t(py) * s.width + px) * 4]);
            };
            const bool hat = s.model->hat[2] > s.model->hat[0];
            for (int y = 0; y < kTile; ++y)
                for (int x = 0; x < kTile; ++x)
                {
                    uint8_t* to = &out[(size_t(y) * kTile + x) * 4];
                    memcpy(to, at(s.model->face, x, y), 3), to[3] = 255;
                    if (const uint8_t* over = hat ? at(s.model->hat, x, y) : nullptr; over && over[3] > 127) memcpy(to, over, 3);
                }
            return Icons::FromPixels(key.c_str(), out.data(), kTile, kTile);
        }

#ifndef CLAWZ_HOST
        static std::vector<Game::ListedPlayer>& Listed()
        {
            static std::vector<Game::ListedPlayer> all(512);
            all.resize(512);
            all.resize(Game::PlayerList(all.data(), 512));
            return all;
        }
        static bool ReadImpl(uintptr_t impl, Game::SkinImage& out) { return Game::ReadSkin(impl, out); }
        static bool Read(const Player& p, Game::SkinImage& out)
        {
            // The entry may be gone since the last poll: only one that is still listed is read.
            for (const Game::ListedPlayer& l : Listed())
                if (l.skinImpl == p.impl && l.skinData == p.skin) return Game::ReadSkin(p.impl, out);
            return false;
        }
#else // the test host has no players: twelve made up ones
        static std::vector<Game::ListedPlayer> Listed()
        {
            std::vector<Game::ListedPlayer> all;
            for (uint64_t i = 1; i <= 12; ++i)
                all.push_back({{i, i}, i == 1 ? "\xC2\xA7" "6[VIP] \xC2\xA7" "fA/B:c\nline" : i == 2 ? "Con" : "Player " + std::to_string(i), i, 0, 0, i});
            return all;
        }
        static bool Read(const Player& p, Game::SkinImage& out) { return ReadImpl(p.impl, out); }
        static bool ReadImpl(uintptr_t impl, Game::SkinImage& out)
        {
            const unsigned i = static_cast<unsigned>(impl), h = i == 3 ? 32 : 64;
            out = {"id", i == 4 ? "geometry.persona_1" : i == 5 ? "geometry.humanoid.customSlim" : "geometry.humanoid.custom", {}, 64, h, 64, h};
            for (unsigned k = 0; k < 64 * h; ++k)
                for (const unsigned c : {k % 64 * 4, k / 64 * 4, i * 20, k % 7 ? 255u : 0u}) out.rgba += static_cast<char>(c);
            out.model = SkinModel::Classic(i == 5, h == 32), out.custom = i == 4;
            return true;
        }
#endif

        void Poll()
        {
            const ULONGLONG now = GetTickCount64();
            m_players.clear();
            int budget = 4; // the rest in the next polls: no hitch on big servers
            const std::vector<Game::ListedPlayer> listed = Listed();
            for (const Game::ListedPlayer& l : listed)
            {
                const std::string name = PlainName(l.name);
                if (name.empty() || !l.skinData) continue;
                char id[48];
                snprintf(id, sizeof id, "steal:%016llx%016llx", static_cast<unsigned long long>(l.uuid[0]), static_cast<unsigned long long>(l.uuid[1]));
                Player& p = m_known[id];
                if (p.seen == now) continue; // listed twice
                p.id = id, p.name = name, p.impl = l.skinImpl, p.skin = l.skinData, p.seen = now;
                if (Game::SkinImage skin; p.read != p.skin && budget > 0)
                {
                    --budget, p.read = p.skin;
                    if (Read(p, skin)) p.face = Face(p.id, skin), p.kind = Kind(skin);
                }
                m_players.push_back(&p);
            }
            std::sort(m_players.begin(), m_players.end(), [](const Player* a, const Player* b) { return _stricmp(a->name.c_str(), b->name.c_str()) < 0; });
            for (auto it = m_known.begin(); it != m_known.end();)
                if (it->second.seen != now) Icons::Forget(it->first.c_str()), it = m_known.erase(it);
                else ++it;
        }
    };
}

Module* CreateSkinStealer()
{
    Module* m = new SkinStealer();
    m->available = SkinWear::Install();
    return m;
}
