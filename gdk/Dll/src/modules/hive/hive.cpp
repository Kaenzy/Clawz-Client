// Hive Utils (requeue key, auto requeue) and Hive Stats, for The Hive only. What the messages mean: hivesession.h;
// where they come from and how "/q" is sent: game/servertext.*. Nothing is sent unless one of the two modules is on.
#include "hivesession.h"
#include "hudstyle.h"
#include "paths.h"
#include "servertext.h"
#include <fstream>
#include <mutex>

namespace ServerStatus // modules/hud/ping.cpp
{
    bool AddressContains(const char* part);
    bool Online();
}

namespace
{
    using namespace ModuleUtil;

    std::mutex s_mutex; // the session: messages come on the game's network thread, frames on the render thread
    Hive::Session s_session;
    bool s_available = false;
    std::atomic<bool> s_onHive = false;
    std::atomic<double> s_driven = -10.0; // last frame with one of the modules on
    std::atomic<int> s_logged = 0;
    bool s_statsChanged = false;

    std::wstring StatsPath() { return Paths::DirW() + L"hive-stats.txt"; }
    void LoadStats()
    {
        std::ifstream file(StatsPath());
        std::string mode;
        for (Hive::Counts c; file >> mode >> c.kills >> c.finals >> c.deaths >> c.wins >> c.games;) s_session.total[mode] = c;
    }
    void SaveStats()
    {
        std::ofstream file(StatsPath(), std::ios::trunc);
        for (const auto& [mode, c] : s_session.total) file << mode << ' ' << c.kills << ' ' << c.finals << ' ' << c.deaths << ' ' << c.wins << ' ' << c.games << '\n';
    }

    // The server's own announcements go to clawz.log, to check the texts in hivesession.h; players' chat never does.
    void LogMessage(const char* what, const std::string& raw)
    {
        const std::string plain = Hive::Plain(raw);
        if (plain.empty() || (!strcmp(what, "chat") && !Hive::Announcement(plain) && !Hive::Has(raw, "\xC2\xA7" "ckilled"))) return;
        if (++s_logged > 600) return;
        std::string line;
        for (size_t i = 0; i < raw.size() && line.size() < 300; ++i)
            if (i + 1 < raw.size() && raw[i] == '\xC2' && raw[i + 1] == '\xA7') line += '&', ++i;
            else line += raw[i] == '\n' ? ' ' : raw[i];
        Log("hive: %s %s", what, line.c_str());
    }

    bool OnServerText(ServerText::Kind kind, const std::string& text)
    {
        const double now = Seconds();
        if (!s_onHive || now - s_driven > 1.0) return false;
        std::lock_guard lock(s_mutex);
        bool hide = false;
        const std::string before = s_session.Mode();
        switch (kind)
        {
        case ServerText::Kind::Chat:
            LogMessage("chat", text);
            hide = s_session.Chat(text, now);
            s_statsChanged = true;
            break;
        case ServerText::Kind::Title:
            LogMessage("title", text);
            s_session.Title(text, now);
            s_statsChanged = true;
            break;
        case ServerText::Kind::Moved:
            Log("hive: moved");
            s_session.Moved(now);
            break;
        }
        if (s_session.Mode() != before && !s_session.Mode().empty()) Log("hive: mode %s", s_session.Mode().c_str());
        return hide;
    }

    // Once per frame while one of the modules is on.
    void Drive()
    {
        static int frame = -1;
        if (frame == ImGui::GetFrameCount()) return;
        frame = ImGui::GetFrameCount();
        const double now = Seconds();
        const bool resumed = now - s_driven > 1.0;
        s_driven = now;

        static double checked = -10.0, offline = 0.0;
        if (resumed || now - checked > 0.5)
        {
            checked = now;
            // A game server you're sent to may be known by its IP only: once on The Hive, you stay on it until the
            // connection is gone for a while.
            const bool here = ServerStatus::AddressContains("hive");
            if (here || (s_onHive && ServerStatus::Online())) offline = now;
            const bool on = here || (s_onHive && now - offline < 10.0);
            char name[128] = {};
            if (const uintptr_t me = on ? Game::LocalPlayer() : 0) Game::PlayerUsername(me, name, sizeof name);
            std::lock_guard lock(s_mutex);
            if (name[0]) s_session.self = Hive::AccountName(name);
            if (on != s_onHive) Log("hive: %s", on ? "on The Hive" : "left The Hive");
            if (on && (!s_onHive || resumed)) s_session.Moved(now);
            if (!on && s_onHive) s_session.Left();
            s_onHive = on;
            static double saved = 0.0;
            if (s_statsChanged && now - saved > 5.0) saved = now, s_statsChanged = false, SaveStats();
        }
        if (!s_onHive || !Game::LocalPlayer()) return;
        std::string command;
        {
            std::lock_guard lock(s_mutex);
            command = s_session.Tick(now);
        }
        if (!command.empty()) ServerText::Command(command);
    }

    class HiveUtils : public StyledHud
    {
    public:
        enum { kKey, kCancel, kAuto, kWhenOut, kWhenDead, kDelay, kShow };
        HiveUtils() : StyledHud("Hive Utils", "Plays the same mode again on The Hive, with a key or by itself", Category::Misc)
        {
            hud = true;
            available = s_available;
            settings.push_back(Setting::MakeKey("Requeue key", 0));
            settings.push_back(Setting::MakeKey("Cancel key", 0));
            settings.push_back(Setting::MakeToggle("Auto requeue", false).Desc("Queues the same mode again when the game is over: duos stay duos"));
            settings.push_back(Setting::MakeToggle("When your team is out", true).Under(kAuto).Descs({"Waits for \"Game OVER!\"", "Never while a teammate is still alive"}));
            settings.push_back(Setting::MakeToggle("When you die in solo modes", true).Under(kAuto).Desc("Turn off to watch the end, or when a friend plays in the same game"));
            settings.push_back(Setting::MakeSlider("Wait before queueing", 2.f, 0.5f, 10.f, "%.1f s").Under(kAuto));
            settings.push_back(Setting::MakeToggle("Show what is queued", true).Desc("A small note with the mode and the time left"));
            AddStyle();
        }
        void OnDisable() override
        {
            std::lock_guard lock(s_mutex);
            s_session.options.autoRequeue = false;
            s_session.Cancel();
        }
        bool DefaultPosition(ImVec2 display, ImVec2& pos) override
        {
            pos = {std::round((display.x - (hudSize.x > 0.f ? hudSize.x : 200.f)) * 0.5f), std::round(display.y * 0.16f)};
            return true;
        }

        void OnFrame() override
        {
            {
                std::lock_guard lock(s_mutex);
                s_session.options = {S(kAuto).on, S(kWhenOut).on, S(kWhenDead).on, S(kDelay).value};
            }
            Drive();
            const double now = Seconds();
            const bool requeue = Pressed(0), cancel = Pressed(1);
            if (s_onHive && (requeue || cancel))
            {
                std::lock_guard lock(s_mutex);
                if (cancel && s_session.RequeueAt() >= 0.0) s_session.Cancel(), Note("STOPPED", "not queueing", now);
                if (requeue && !s_session.Requeue(now)) Note("REQUEUE", "play a game first", now);
            }
            std::lock_guard lock(s_mutex);
            const double at = s_session.RequeueAt();
            if (at >= 0.0)
            {
                char v[96];
                if (at - now > 0.05) snprintf(v, sizeof v, "%s in %.0f s", Hive::ModeName(s_session.LastGame()).c_str(), std::ceil(at - now));
                else snprintf(v, sizeof v, "%s", Hive::ModeName(s_session.LastGame()).c_str());
                Note(at - now > 0.05 ? "NEXT" : "QUEUEING", v, now);
            }
            else if (m_label == "NEXT") Note("QUEUEING", Hive::ModeName(s_session.LastGame()), now); // it went out
        }

        ImVec2 OnHud(ImDrawList* dl, ImVec2 pos, bool preview) override
        {
            if (preview && Seconds() - m_noteAt > 2.5) return Pill(dl, pos, "NEXT", "SkyWars Duos in 2 s");
            if (!S(kShow).on || !s_onHive || Seconds() - m_noteAt > 2.5) return {0, 0};
            return Pill(dl, pos, m_label.c_str(), m_value.c_str());
        }

    private:
        void Note(const char* label, const std::string& value, double now) { m_label = label, m_value = value, m_noteAt = now; }
        bool Pressed(int i)
        {
            const int k = settings[i].key;
            const bool down = k && State::keyDown[k] && InWorldInput(), pressed = down && !m_down[i];
            m_down[i] = down;
            return pressed;
        }
        bool m_down[2] = {};
        std::string m_label, m_value;
        double m_noteAt = -100.0;
    };

    class HiveStats : public StyledHud
    {
    public:
        enum { kCount, kModeOnly, kMode, kKills, kFinals, kDeaths, kRatio, kWins, kWinRate, kStreak, kGames, kLayout };
        HiveStats() : StyledHud("Hive Stats", "Your kills, deaths and wins on The Hive, counted while you play", Category::Hud)
        {
            hud = true;
            available = s_available;
            settings.push_back(Setting::MakeChoice("Count", 0, {"Session", "All"}).Descs({"Since the game was started", "Since you first used this module"}));
            settings.push_back(Setting::MakeToggle("Only the current mode", false).Descs({"All modes together", "Duos and solos count separately"}));
            settings.push_back(Setting::MakeToggle("Mode", true).In("SHOW"));
            settings.push_back(Setting::MakeToggle("Kills", true).In("SHOW"));
            settings.push_back(Setting::MakeToggle("Final kills", false).In("SHOW"));
            settings.push_back(Setting::MakeToggle("Deaths", true).In("SHOW"));
            settings.push_back(Setting::MakeToggle("K/D", true).In("SHOW"));
            settings.push_back(Setting::MakeToggle("Wins", true).In("SHOW"));
            settings.push_back(Setting::MakeToggle("Win rate", false).In("SHOW"));
            settings.push_back(Setting::MakeToggle("Win streak", true).In("SHOW").Desc("Wins in a row since the game was started"));
            settings.push_back(Setting::MakeToggle("Games", false).In("SHOW"));
            settings.push_back(Setting::MakeChoice("Layout", 0, {"Rows", "One line"}).In("LAYOUT"));
            AddStyle();
        }
        void OnFrame() override { Drive(); }
        ImVec2 OnHud(ImDrawList* dl, ImVec2 pos, bool preview) override
        {
            if (!s_onHive && !preview) return {0, 0};
            Hive::Counts c;
            int streak = 3;
            std::string mode = "SkyWars Duos";
            if (s_onHive)
            {
                std::lock_guard lock(s_mutex);
                const std::string& code = s_session.LastGame();
                for (const auto& [m, counts] : S(kCount).choice == 1 ? s_session.total : s_session.session)
                    if (!S(kModeOnly).on || m == code) c.Add(counts);
                streak = s_session.streak;
                mode = Hive::ModeName(s_session.Mode().empty() ? code : s_session.Mode());
            }
            else c = {14, 3, 5, 4, 9};
            char v[9][32];
            HudPart parts[9];
            int n = 0;
            auto add = [&](int setting, const char* label, const char* format, auto value) {
                if (!S(setting).on) return;
                snprintf(v[n], sizeof v[n], format, value);
                parts[n] = {label, v[n]}, ++n;
            };
            if (!mode.empty()) add(kMode, "MODE", "%s", mode.c_str());
            add(kKills, "KILLS", "%d", c.kills);
            add(kFinals, "FINALS", "%d", c.finals);
            add(kDeaths, "DEATHS", "%d", c.deaths);
            add(kRatio, "K/D", "%.2f", static_cast<double>(c.kills) / std::max(1, c.deaths));
            add(kWins, "WINS", "%d", c.wins);
            add(kWinRate, "WIN RATE", "%.0f%%", 100.0 * c.wins / std::max(1, c.games));
            add(kStreak, "STREAK", "%d", streak);
            add(kGames, "GAMES", "%d", c.games);
            return n ? Parts(dl, pos, parts, n, S(kLayout).choice == 0) : ImVec2{0, 0};
        }
        void OnSettingsPage(float width) override
        {
            if (Theme::Button("hive-reset", S(kCount).choice == 1 ? "Reset all counts" : "Reset this session", 0xE72C, width))
            {
                std::lock_guard lock(s_mutex);
                s_session.session.clear();
                s_session.streak = s_session.bestStreak = 0;
                if (S(kCount).choice == 1) s_session.total.clear(), SaveStats();
            }
            StyledHud::OnSettingsPage(width);
        }
    };
}

Module* CreateHiveUtils() // before Hive Stats (registry.cpp)
{
#ifdef CLAWZ_HOST
    s_available = true;
#else
    s_available = ServerText::Install(&OnServerText);
#endif
    LoadStats();
    return new HiveUtils();
}

Module* CreateHiveStats() { return new HiveStats(); }
