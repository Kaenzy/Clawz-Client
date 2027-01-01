// Fast Inventory's "No ping delay" without the game: every order the packets can come in.
#include <cstdio>
#include "openahead.h"

static bool s_bad = false;
static void Check(bool ok, const char* what)
{
    if (!ok) s_bad = true;
    printf("%s %s\n", ok ? "ok   " : "BAD  ", what);
}
using Do = OpenAhead::Do;
constexpr uint8_t kInv = OpenAhead::kInventory;

int main()
{
    uint8_t w;
    {
        OpenAhead a;
        a.Requested(1000);
        Check(a.Opened(kInv, 7, true, 1100) == Do::Drop, "server's open is dropped");
        w = 0;
        Check(a.Closed(w, 3000) == Do::Pass && w == 7, "close carries the server's number");
        a.ServerClosed(true);
        Check(!a.GiveUp(99999), "confirmed: nothing left to do");
        w = 3;
        Check(a.Closed(w, 4000) == Do::Pass && w == 3, "a chest closed later keeps its number");
        Check(a.Opened(kInv, 8, false, 5000) == Do::Pass, "an open nobody asked for passes");
    }
    {
        OpenAhead a;
        a.Requested(1000), w = 0;
        Check(a.Closed(w, 1050) == Do::Drop, "closed before the answer: kept back");
        Check(!a.GiveUp(1200), "not given up yet");
        Check(a.Opened(kInv, 9, false, 1300) == Do::DropAndClose && a.Window() == 9, "answer comes: dropped, close sent with its number");
        Check(!a.GiveUp(1400), "waits for the confirmation");
        a.ServerClosed(true);
        Check(!a.GiveUp(99999), "confirmed");
        a.Requested(2000);
        Check(a.Opened(kInv, 10, true, 2100) == Do::Drop, "and the next one works");
    }
    {
        OpenAhead a;
        a.Requested(1000), w = 0;
        a.Closed(w, 1050);
        Check(!a.GiveUp(6000) && a.GiveUp(6060) && !a.GiveUp(99999), "no answer at all: confirmed here after 5 s, once");
        Check(a.Opened(kInv, 9, false, 7000) == Do::Pass, "an answer after that opens the usual way");
    }
    {
        OpenAhead a;
        a.Requested(1000), w = 0;
        Check(a.Closed(w, 9000) == Do::Pass && w == 0, "no answer, closed late: the close goes out");
        Check(a.GiveUp(14001), "and is confirmed here if the server doesn't");
    }
    {
        OpenAhead a;
        a.Requested(1000), w = 0;
        a.ServerClosed(false);
        Check(a.Closed(w, 1200) == Do::Pass, "server says no: closed at once, nothing kept back");
    }
    {
        OpenAhead a;
        a.Requested(1000), w = 4;
        Check(a.Opened(0, 4, true, 1100) == Do::Pass, "server opens a chest instead: passes");
        Check(a.Closed(w, 1200) == Do::Pass && w == 4 && !a.GiveUp(99999), "and closes like any chest");
    }
    {
        OpenAhead a;
        a.Requested(1000);
        Check(a.Opened(kInv, 5, false, 1100) == Do::Pass, "early open didn't work: the server's one opens it");
    }
    printf("%s\n", s_bad ? "FAILED" : "ALL OK");
    return s_bad;
}
