#pragma once
// What happens in a game on The Hive, read from the server's own messages: which mode this is, who won, kills and
// deaths, and when to queue again. No game or menu code in here: tools\hivetest.cpp plays whole matches through it.
//
// The mode comes from the server itself: "/connection" answers "You are connected to server name SKY-DUOS123", and
// "SKY-DUOS" is exactly what "/q" takes. Message texts: two public clients that agree with each other (Flarial's
// HiveUtils / HiveModeCatcher, OnixClient_Scripts' HiveAutoQueue / KillDing / hivewinstreak), facts only.
// TODO-VERIFY on the live server: the client logs the server's announcements ("hive:" lines) to compare.
#include <algorithm>
#include <cctype>
#include <map>
#include <string>
#include <string_view>

namespace Hive
{
    inline bool Has(std::string_view text, std::string_view part) { return text.find(part) != std::string_view::npos; }
    inline bool Starts(std::string_view text, std::string_view part) { return text.substr(0, part.size()) == part; }

    // Without the color codes (the section sign, two bytes in UTF-8, and the character after it).
    inline std::string Plain(std::string_view s)
    {
        std::string out;
        for (size_t i = 0; i < s.size(); ++i)
        {
            if (i + 1 < s.size() && s[i] == '\xC2' && s[i + 1] == '\xA7') i += 2;
            else out += s[i];
        }
        return out;
    }

    // The name inside the game's player name: The Hive writes colors, a rank and a second line into it.
    inline std::string AccountName(std::string_view shown)
    {
        std::string name = Plain(shown.substr(0, shown.find('\n')));
        if (const size_t rank = name.find(" ["); rank != std::string::npos) name.resize(rank);
        while (!name.empty() && name.back() == ' ') name.pop_back();
        return name;
    }

    // An announcement of the server starts with a bold arrow; a player's line starts with their name.
    inline constexpr std::string_view kArrow = "\xC2\xBB ";
    inline bool Announcement(std::string_view plain) { return Starts(plain, kArrow); }

    inline bool HubCode(std::string_view code) { return Starts(code, "HUB") || Starts(code, "ARCADE") || Starts(code, "REPLAY"); }

    // Modes with one life and nobody left behind: dying means your game is over.
    inline bool OneLifeAlone(std::string_view code)
    {
        for (std::string_view m : {"SKY", "SKY-CLASSIC", "SKY-KITS", "SG", "MURDER", "DROP", "PARTY"})
            if (code == m) return true;
        return false;
    }

    // "SKY-DUOS" -> "SkyWars Duos"; a code we don't know stays as it is.
    inline std::string ModeName(const std::string& code)
    {
        static const std::pair<std::string_view, const char*> kGames[] = {
            {"SKY", "SkyWars"}, {"BED", "BedWars"}, {"BUILDX", "Just Build Extended"}, {"BUILD", "Just Build"}, {"MURDER", "Murder Mystery"},
            {"HIDE", "Hide and Seek"}, {"CTF", "Capture the Flag"}, {"DR", "DeathRun"}, {"BRIDGE", "The Bridge"}, {"PARTY", "Block Party"},
            {"SG", "Survival Games"}, {"GRAV", "Gravity"}, {"GROUND", "Ground Wars"}, {"DROP", "Block Drop"}, {"WARS", "Treasure Wars"}, {"HUB", "Hub"}};
        const size_t dash = code.find('-');
        const std::string_view game = std::string_view(code).substr(0, dash);
        for (const auto& [id, name] : kGames)
            if (game == id)
            {
                std::string out = name;
                bool first = true;
                for (size_t i = dash; i != std::string::npos && i < code.size(); ++i)
                    if (code[i] == '-') out += ' ', first = true;
                    else out += static_cast<char>(first ? code[i] : tolower(static_cast<unsigned char>(code[i]))), first = false;
                return out;
            }
        return code;
    }

    struct Counts
    {
        int kills = 0, finals = 0, deaths = 0, wins = 0, games = 0;
        void Add(const Counts& c) { kills += c.kills, finals += c.finals, deaths += c.deaths, wins += c.wins, games += c.games; }
    };

    class Session
    {
    public:
        struct Options
        {
            bool autoRequeue = false;
            bool whenOut = true;  // your whole team is out
            bool whenDead = true; // you died / finished in a mode you play alone
            float delay = 2.f;
        } options;
        std::string self; // your name as the server writes it

        std::map<std::string, Counts> session, total; // by mode code
        int streak = 0, bestStreak = 0;

        const std::string& Mode() const { return m_mode; }         // where you are, "" = not known yet
        const std::string& LastGame() const { return m_lastGame; } // the last real game mode (not a hub)
        double RequeueAt() const { return m_requeueAt; }           // < 0 = none planned
        bool Asking() const { return m_askedAt >= 0.0; }

        // You arrived somewhere (dimension change, first seen on The Hive).
        void Moved(double now)
        {
            Finish();
            m_mode.clear();
            m_movedAt = now;
            m_requeueAt = -1.0;
            m_tries = 0;
            Ask(now + 1.5);
        }
        void Left() // no longer on The Hive
        {
            Finish();
            m_mode.clear(), m_server.clear(), m_team.clear();
            m_requeueAt = m_askAt = m_askedAt = -1.0;
            m_requeueWhenKnown = false;
        }

        // The key: the same mode again, right now. false = no game played yet. Straight after a server change the mode
        // is asked for first, so it never queues the game before last.
        bool Requeue(double now)
        {
            if (m_mode.empty() && (m_askAt >= 0.0 || m_askedAt >= 0.0))
            {
                m_requeueWhenKnown = true;
                m_askAt = m_askedAt < 0.0 ? now : m_askAt;
                return true;
            }
            if (m_lastGame.empty()) return false;
            m_requeueAt = now;
            return true;
        }
        void Cancel()
        {
            m_requeueAt = -1.0;
            m_requeueWhenKnown = false;
            m_cancelled = true; // for this game
        }

        // The command to send now, "" = none.
        std::string Tick(double now)
        {
            if (m_askedAt >= 0.0 && now - m_askedAt > 5.0) // no answer
            {
                m_askedAt = -1.0;
                if (++m_tries < 3) Ask(now);
                else if (m_requeueWhenKnown) m_requeueWhenKnown = false, m_requeueAt = m_lastGame.empty() ? -1.0 : now;
            }
            if (now - m_sentAt < 1.0) return {}; // the server refuses commands sent in a row
            if (m_requeueAt >= 0.0 && now >= m_requeueAt && now - m_queuedAt >= 3.0)
            {
                m_requeueAt = -1.0;
                m_sentAt = m_queuedAt = now;
                return "/q " + m_lastGame;
            }
            if (m_askAt >= 0.0 && now >= m_askAt)
            {
                m_askAt = -1.0;
                m_sentAt = m_askedAt = now;
                return "/connection";
            }
            return {};
        }

        // A chat line of the server; true = don't show it (the answer to our own question).
        bool Chat(const std::string& raw, double now)
        {
            const std::string text = Plain(raw);
            if (const size_t at = text.find("You are connected to "); at != std::string::npos && at <= 4)
            {
                const bool ours = m_askedAt >= 0.0 || now - m_answeredAt < 3.0; // the answer is several lines
                constexpr std::string_view kName = "server name ";
                if (const size_t n = text.find(kName); n != std::string::npos) Connected(text.substr(n + kName.size()), now, ours);
                return ours;
            }
            if (Has(text, "You're issuing commands too quickly") && now - m_sentAt < 2.0)
            {
                if (m_askedAt >= 0.0) m_askedAt = -1.0, Ask(now + 3.0);
                else if (now - m_queuedAt < 2.0 && m_retries++ < 2) m_requeueAt = now + 3.0;
                return true;
            }
            if (!self.empty() && Has(raw, "\xC2\xA7" "ckilled")) return Kill(text, now), false;
            if (!self.empty() && Has(raw, " joined. \xC2\xA7" "8") && Has(text, self + " joined.") && m_mode.empty() && m_askedAt < 0.0) return Ask(now + 0.5), false;

            if (const size_t at = text.find("You are on the "); at != std::string::npos && at <= 4)
            {
                if (const std::string team = Color(std::string_view(text).substr(at + 15)); !team.empty())
                {
                    const size_t name = raw.find(team); // with its color code: "&eYellow"
                    m_teamColored = name != std::string::npos && name >= 3 ? raw.substr(name - 3, 3 + team.size()) : team;
                    m_team = team, m_teamAt = now, m_over = m_won = m_out = m_cancelled = false;
                }
                return false;
            }
            if (!m_team.empty())
            {
                // The server writes the name in the team's color; players can't write color codes.
                const bool colored = Has(raw, m_teamColored);
                const std::string mine = colored ? m_team + " Team " : "\n";
                if (Ends(text, mine + "are the WINNERS!") || Ends(text, mine + "is the WINNER!")) return Won(now), false;
                if (Ends(text, mine + "has been ELIMINATED!") || (colored && Ends(text, m_team + " was ELIMINATED!"))) return Out(now), false;
            }
            if (!Announcement(text)) return false;
            const std::string_view said = std::string_view(text).substr(kArrow.size());
            if (Starts(said, "Game OVER!")) Over(now);
            else if (Starts(said, "You survived!")) Won(now);
            else if (Starts(said, "You died!"))
            {
                Died(now);
                if (OneLifeAlone(m_mode)) DeadAlone(now);
            }
            else if (Starts(said, "You finished all maps") || Starts(said, "You finished in ")) DeadAlone(now); // Gravity, DeathRun: your run is done
            return false;
        }

        void Title(const std::string& raw, double now)
        {
            const std::string text = Plain(raw);
            if (Starts(text, "You died!")) Died(now);
            if ((Starts(text, "You died!") || Starts(text, "You're spectating")) && OneLifeAlone(m_mode)) DeadAlone(now);
        }

    private:
        static bool Ends(std::string_view text, std::string_view part)
        {
            while (!text.empty() && (text.back() == ' ' || text.back() == '\n')) text.remove_suffix(1);
            return text.size() >= part.size() && text.substr(text.size() - part.size()) == part;
        }
        static std::string Color(std::string_view text)
        {
            for (std::string_view c : {"Dark Gray", "Yellow", "Lime", "Red", "Blue", "Gold", "Magenta", "Aqua", "Gray", "Purple", "Green", "Cyan", "Orange", "Pink", "White"})
                if (Starts(text, c)) return std::string(c);
            return {};
        }

        void Ask(double at)
        {
            m_askAt = at;
        }

        void Connected(const std::string& rest, double now, bool ours)
        {
            std::string name;
            for (char c : rest)
                if (isalnum(static_cast<unsigned char>(c)) || c == '-' || c == '_') name += static_cast<char>(toupper(static_cast<unsigned char>(c)));
                else break;
            std::string code = name;
            while (!code.empty() && !isalpha(static_cast<unsigned char>(code.back()))) code.pop_back(); // the server's number
            if (ours) m_askedAt = -1.0, m_answeredAt = now;
            if (code.empty() || code.size() > 24) return;
            if (name != m_server)
            {
                Finish();
                m_server = name;
                if (m_teamAt < m_movedAt) m_team.clear(); // the last game's
            }
            m_mode = code;
            if (!HubCode(code)) m_lastGame = code;
            if (m_requeueWhenKnown) m_requeueWhenKnown = false, m_requeueAt = m_lastGame.empty() ? -1.0 : now;
        }

        const std::string& Playing() const { return !m_mode.empty() && !HubCode(m_mode) ? m_mode : m_lastGame; }
        void Count(int Counts::*what)
        {
            const std::string key = Playing().empty() ? "?" : Playing();
            ++(session[key].*what), ++(total[key].*what);
        }

        // "Name killed Victim", "FINAL KILL! Name killed Victim"
        void Kill(const std::string& text, double now)
        {
            const size_t at = text.find(" killed ");
            if (at == std::string::npos) return;
            const std::string_view killer = std::string_view(text).substr(0, at), victim = std::string_view(text).substr(at + 8);
            const bool mine = Ends(killer, self) && (killer.size() == self.size() || killer[killer.size() - self.size() - 1] == ' ');
            if (mine)
            {
                Count(&Counts::kills);
                if (Has(text, "FINAL KILL")) Count(&Counts::finals);
            }
            else if (Starts(victim, self) && (victim.size() == self.size() || !(isalnum(static_cast<unsigned char>(victim[self.size()])) || victim[self.size()] == '_'))) Died(now);
        }
        void Died(double now) // the title, the chat line and the kill message are one death
        {
            if (now - m_diedAt > 4.0) Count(&Counts::deaths);
            m_diedAt = now;
        }

        void Played()
        {
            if (!m_played) m_played = true, Count(&Counts::games);
        }
        void Won(double now)
        {
            if (m_won) return;
            m_won = true;
            Played();
            Count(&Counts::wins);
            bestStreak = std::max(bestStreak, ++streak);
            Plan(now);
        }
        void Over(double now)
        {
            m_over = true;
            Played();
            Plan(now);
        }
        void Out(double now)
        {
            m_out = true;
            Played();
            if (options.whenOut) Plan(now);
        }
        void DeadAlone(double now)
        {
            m_out = true;
            Played();
            if (options.whenDead) Plan(now);
        }
        void Finish() // the round is behind us
        {
            if (m_played && !m_won) streak = 0;
            m_played = m_won = m_over = m_out = m_cancelled = false;
            m_retries = 0;
        }

        void Plan(double now) // queue again after the delay, once per game
        {
            if (!options.autoRequeue || m_cancelled || m_requeueAt >= 0.0 || now - m_queuedAt < 5.0) return;
            if (HubCode(m_mode)) return;
            if (m_mode.empty()) m_requeueWhenKnown = true, m_askAt = m_askedAt < 0.0 && m_askAt < 0.0 ? now : m_askAt, m_tries = 0;
            else m_requeueAt = now + options.delay;
        }

        std::string m_mode, m_server, m_lastGame, m_team, m_teamColored;
        double m_movedAt = -100.0, m_teamAt = -100.0, m_diedAt = -100.0;
        double m_askAt = -1.0, m_askedAt = -1.0, m_answeredAt = -100.0; // "/connection": when to send it, when it went out
        double m_requeueAt = -1.0, m_sentAt = -100.0, m_queuedAt = -100.0;
        int m_tries = 0, m_retries = 0;
        bool m_requeueWhenKnown = false, m_cancelled = false;
        bool m_played = false, m_won = false, m_over = false, m_out = false;
    };
}
