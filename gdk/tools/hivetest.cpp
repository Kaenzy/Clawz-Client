// Plays matches on The Hive through modules\hive\hivesession.h, message by message, and checks what it does: the mode
// it queues, when it queues, what it counts, what it hides. No game, no server. Run: tools\hivetest.bat
#include "hivesession.h"
#include <cstdio>
#include <vector>

using namespace Hive;
static int s_bad;
static void Check(bool ok, const char* what)
{
    s_bad += !ok;
    printf("%s %s\n", ok ? "ok   " : "WRONG", what);
}

// "&c" = a color code
static std::string C(const char* s)
{
    std::string out;
    for (; *s; ++s) *s == '&' ? out += "\xC2\xA7" : *s == '>' ? out += "\xC2\xBB" : out += *s;
    return out;
}

struct Game
{
    Session s;
    double now = 100.0;
    std::vector<std::string> sent;
    Game(bool automatic = true) { s.self = "Steve", s.options.autoRequeue = automatic; }
    void Wait(double seconds)
    {
        for (const double end = now + seconds; now < end; now += 0.05)
            if (const std::string c = s.Tick(now); !c.empty()) sent.push_back(c);
    }
    bool Chat(const char* text) { return s.Chat(C(text), now); }
    void Join(const char* server) // arrive, get asked, answer
    {
        s.Moved(now);
        Wait(2.0);
        Chat("&b&l> &r&7You are connected to proxy EU12");
        Chat((std::string("&b&l> &r&7You are connected to server name &b") + server).c_str());
        sent.clear();
        Wait(4.0);
    }
    bool Sent(const char* what) const { return sent.size() == 1 && sent[0] == what; }
};

int main()
{
    Check(AccountName(C("&aMira2307&8 [&a+&8]")) == "Mira2307" && AccountName(C("&7Mert ak\n&dSCORE!")) == "Mert ak" && AccountName("Steve") == "Steve", "names with colors, rank and a second line");
    {
        Game g;
        g.s.Moved(g.now);
        g.Wait(2.0);
        Check(g.Sent("/connection"), "asks for the mode after a server change, once");
        Check(g.Chat("&b&l> &r&7You are connected to proxy EU12"), "the answer is hidden (other lines)");
        Check(g.Chat("&b&l> &r&7You are connected to server name SKY-DUOS123"), "the answer is hidden (server name)");
        Check(g.s.Mode() == "SKY-DUOS" && ModeName(g.s.Mode()) == "SkyWars Duos", "SKY-DUOS123 = SkyWars Duos");
        g.Wait(10.0);
        Check(!g.Chat("You are connected to server name SKY-DUOS123"), "typed by the player: shown");
    }
    {
        Game g;
        g.Join("SKY-DUOS7");
        g.Chat("&b&l> &r&rYou are on the &eYellow Team&7!");
        g.Chat("&r&cAlex &ckilled &eSteve");
        g.s.Title(C("&cYou died!"), g.now);
        g.Wait(20.0);
        Check(g.sent.empty(), "duos: you die, the friend is alive -> stays");
        g.Chat("&r&eFriend &ckilled &cAlex");
        g.Chat("&c&l> &r&cRed Team &7has been &cELIMINATED&7!");
        g.Wait(5.0);
        Check(g.sent.empty(), "duos: another team is out -> stays");
        g.Chat("&c&l> &r&eYellow Team &7has been &cELIMINATED&7!");
        g.Wait(1.5);
        Check(g.sent.empty(), "duos: own team out -> waits the delay");
        g.Wait(3.0);
        Check(g.Sent("/q SKY-DUOS"), "duos: own team out -> queues duos again");
        g.Chat("&c&l> &r&c&lGame OVER!");
        g.Wait(4.0);
        Check(g.sent.size() == 1, "not queued twice for one game");
        const Counts& c = g.s.session["SKY-DUOS"];
        Check(c.deaths == 1 && c.kills == 0 && c.games == 1 && c.wins == 0, "death counted once, the friend's kill isn't yours");
    }
    {
        Game g;
        g.Join("SKY-DUOS7");
        g.Chat("&b&l> &r&rYou are on the &aLime Team&7!");
        g.Chat("&r&aSteve &ckilled &cAlex");
        g.Chat("&r&e&lFINAL KILL! &r&aSteve &ckilled &cSam");
        g.Chat("&r&aBigSteve &ckilled &cSam");
        g.Chat("&r&aAlex &ckilled &cSteve2");
        g.Chat("&a&l> &r&aLime Team are the WINNERS!");
        g.Chat("&c&l> &r&c&lGame OVER!");
        g.Wait(4.0);
        Check(g.Sent("/q SKY-DUOS"), "win -> queues again, once");
        const Counts& c = g.s.session["SKY-DUOS"];
        Check(c.kills == 2 && c.finals == 1 && c.deaths == 0 && c.wins == 1 && c.games == 1, "kills, final kill, win; similar names aren't you");
        g.Join("SKY-DUOS9");
        Check(g.s.streak == 1, "win streak 1");
        g.Chat("&c&l> &r&aLime Team &7has been &cELIMINATED&7!");
        g.Wait(4.0);
        Check(g.sent.empty(), "last game's team color is forgotten");
        g.Chat("&c&l> &r&c&lGame OVER!");
        g.Join("HUB3");
        Check(g.s.streak == 0 && g.s.session["SKY-DUOS"].games == 2, "a lost game ends the streak");
        g.Chat("&c&l> &r&c&lGame OVER!");
        g.Wait(5.0);
        Check(g.sent.empty(), "never queues by itself in a hub");
        Check(g.s.Requeue(g.now), "the key works in a hub");
        g.Wait(1.0);
        Check(g.Sent("/q SKY-DUOS"), "the key in a hub: the last game mode");
    }
    {
        Game g(false);
        Check(!g.s.Requeue(g.now), "the key before any game: nothing to queue");
        g.Join("BED-SQUADS41");
        g.Chat("&c&l> &r&c&lGame OVER!");
        g.Wait(6.0);
        Check(g.sent.empty(), "auto requeue off: nothing is sent");
        g.s.Requeue(g.now), g.Wait(0.2);
        Check(g.Sent("/q BED-SQUADS"), "the key: BED-SQUADS");
        g.s.Requeue(g.now), g.s.Requeue(g.now), g.Wait(1.0), g.s.Requeue(g.now), g.Wait(1.0);
        Check(g.sent.size() == 1, "mashing the key doesn't spam the server");
    }
    {
        Game g(false);
        g.Join("SKY5");
        g.s.Moved(g.now); // into a duos game; the key right away
        g.s.Requeue(g.now);
        g.Wait(0.3);
        Check(g.Sent("/connection"), "the key right after a server change asks for the mode first");
        g.Chat("You are connected to server name SKY-DUOS8");
        g.Wait(2.0);
        Check(g.sent.size() == 2 && g.sent[1] == "/q SKY-DUOS", "and then queues that one, not the game before");
    }
    {
        Game g;
        g.Join("SKY5");
        g.s.Title(C("&cYou died!"), g.now);
        g.Wait(3.0);
        Check(g.Sent("/q SKY"), "solo: you die -> queues again");
        Game b;
        b.Join("BED12");
        b.s.Title(C("&cYou died!"), b.now);
        b.Wait(10.0);
        Check(b.sent.empty(), "BedWars: dying isn't the end");
        Game c;
        c.Join("SKY5");
        c.Chat("&c&l> &r&c&lGame OVER!");
        c.Wait(0.5), c.s.Cancel(), c.Wait(8.0);
        Check(c.sent.empty(), "cancel stops the planned one");
        Game p;
        p.Join("SKY5");
        p.Chat("&b&l> &r&rYou are on the &aLime Team&7!");
        p.Chat("&7Alex &8> &fGame OVER!");
        p.Chat("&7Alex &8> &fLime Team are the WINNERS!");
        p.Chat("&7Alex: Lime Team are the WINNERS! Game OVER!");
        p.Wait(8.0);
        Check(p.sent.empty(), "a player writing \"Game OVER!\" does nothing");
    }
    {
        Game g;
        g.Join("SKY-KITS-DUOS5");
        g.Chat("&c&l> &r&c&lGame OVER!");
        g.Wait(2.2);
        Check(g.Sent("/q SKY-KITS-DUOS"), "kits duos");
        Check(g.Chat("&c&l> &r&cYou're issuing commands too quickly, try again later."), "\"too quickly\" is hidden");
        g.Wait(5.0);
        Check(g.sent.size() == 2 && g.sent[1] == "/q SKY-KITS-DUOS", "and tried again later");
    }
    {
        Game g;
        g.s.Moved(g.now);
        g.Wait(60.0);
        Check(g.sent.size() == 3, "no answer: asks three times, then stops");
    }
    printf(s_bad ? "\n%d WRONG\n" : "\nALL OK\n", s_bad);
    return s_bad != 0;
}
