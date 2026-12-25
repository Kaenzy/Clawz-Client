// Mouse click history for Keystrokes / CPS (clicks come from the version's input hooks).
#include "clicks.h"
#include "state.h"
#include <windows.h>
#include <deque>
#include <mutex>
#include <set>

namespace
{
    std::mutex s_clickMutex;
    std::deque<ULONGLONG> s_clicks[2];
    unsigned s_total[2];
    std::set<const void*> s_wantMouse;
}

namespace Input
{
    void RecordClick(int button)
    {
        std::lock_guard lock(s_clickMutex);
        s_clicks[button].push_back(GetTickCount64());
        ++s_total[button];
        while (s_clicks[button].size() > 64) s_clicks[button].pop_front();
    }

    int Cps(int button)
    {
        std::lock_guard lock(s_clickMutex);
        ULONGLONG now = GetTickCount64();
        auto& q = s_clicks[button];
        while (!q.empty() && now - q.front() > 1000) q.pop_front();
        return static_cast<int>(q.size());
    }

    unsigned Clicks(int button)
    {
        std::lock_guard lock(s_clickMutex);
        return s_total[button];
    }

    void WantMouse(const void* who, bool on)
    {
        if (on) s_wantMouse.insert(who);
        else s_wantMouse.erase(who);
        State::trackMouse = !s_wantMouse.empty();
    }
}
