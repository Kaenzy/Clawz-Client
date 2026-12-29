// Game options access (see options.h).
#include "options.h"
#include "game.h"
#include "offsets.h"
#include "sigs.h"
#include "menu.h"
#include <atomic>
#include <cstring>

namespace
{
    std::atomic<void*> s_options = nullptr;

    uintptr_t Lookup(void* options, int id)
    {
        using GetFn = void(__fastcall*)(void*, uintptr_t*, int);
        uintptr_t vt = 0, fn = 0, option = 0;
        if (!options || !Game::Read(reinterpret_cast<uintptr_t>(options), vt) || !Game::Read(vt + 8, fn) || !fn) return 0;
        __try
        {
            reinterpret_cast<GetFn>(fn)(options, &option, id);
        }
        __except (1)
        {
            return 0;
        }
        // Override chain: an option can be overridden by another (e.g. per input mode / platform).
        for (int i = 0; option && i < 8; ++i)
        {
            uintptr_t inner = 0, next = 0;
            if (!Game::Read(option + 8, inner) || !inner || !Game::Read(inner + 0x238, next) || !next) break;
            option = next;
        }
        return option;
    }
}

namespace
{
    using NotifyFn = void(__fastcall*)(uintptr_t, uintptr_t);
    NotifyFn NotifyFunction()
    {
        static const auto fn = reinterpret_cast<NotifyFn>(Sigs::Resolve(Sigs::OptionChanged));
        return fn;
    }
    using SaveFn = void(__fastcall*)(void*);
    SaveFn SaveFunction()
    {
        static const auto fn = reinterpret_cast<SaveFn>(Sigs::Resolve(Sigs::OptionsSave));
        return fn;
    }
}

namespace GameOptions
{
    bool Notify(int id)
    {
        void* v = Value(id);
        if (!v) return false;
        const uintptr_t option = reinterpret_cast<uintptr_t>(v) - 0x18;
        uintptr_t impl = 0;
        if (!Game::Read(option + 8, impl) || !impl) return false;
        // Option::notifyOptionValueChanged(impl, option): what the option's own setters call after a change.
        const NotifyFn notify = NotifyFunction();
        if (!notify) return false;
        __try
        {
            notify(impl, option);
        }
        __except (1)
        {
            return false;
        }
        return true;
    }

    // The end of the game's own setters (IntOption::set(value, save)): a std::function<void(bool)>, called with false, that
    // marks options.txt as changed. Not every option has one.
    static bool MarkChanged(int id)
    {
        void* v = Value(id);
        uintptr_t impl = 0, callback = 0, vt = 0, call = 0;
        if (!v || !Game::Read(reinterpret_cast<uintptr_t>(v) - 0x18 + 8, impl) || !impl || !Game::Read(impl + Off::kOptionSave, callback) || !callback) return false;
        if (!Game::Read(callback, vt) || !Game::Read(vt + 0x10, call) || !call) return false;
        __try
        {
            bool argument = false;
            reinterpret_cast<void(__fastcall*)(uintptr_t, bool*)>(call)(callback, &argument);
        }
        __except (1)
        {
            return false;
        }
        return true;
    }

    // The game would write the file at some later point, or never when it is closed before.
    static bool WriteFile()
    {
        const SaveFn save = SaveFunction();
        if (!save) return false;
        __try
        {
            save(s_options);
        }
        __except (1)
        {
            return false;
        }
        return true;
    }

    void SaveGivenBack()
    {
        bool changed = false;
        for (const int id : PlayerOptions::TakeGivenBack())
        {
            const bool marked = MarkChanged(id);
            changed |= marked;
            Log("options: %x is the player's own again, marked %d", id, int(marked));
        }
        if (changed) Log("options: save %s", WriteFile() ? "ok" : "FAILED");
    }

    void Capture(void* options) { s_options = options; }
    void* Object() { return s_options; }

    void* Value(int id)
    {
        if (id < 0) return nullptr;
        const uintptr_t option = Lookup(s_options, id);
        return option ? reinterpret_cast<void*>(option + 0x18) : nullptr;
    }
}

// clawz.page "options": every option id with the strings stored in it (its save name), to find ids.
void ResearchOptions()
{
    void* options = s_options;
    Log("options: object %p", options);
    for (int id = 0; options && id < 0x300; ++id)
    {
        uintptr_t vt = 0, fn = 0, option = 0;
        Game::Read(reinterpret_cast<uintptr_t>(options), vt);
        Game::Read(vt + 8, fn);
        using GetFn = void(__fastcall*)(void*, uintptr_t*, int);
        __try
        {
            reinterpret_cast<GetFn>(fn)(options, &option, id);
        }
        __except (1)
        {
            continue;
        }
        if (!option) continue;
        // std::string (MSVC): 16-byte buffer / pointer, size +0x10, capacity +0x18.
        char names[256] = {};
        for (uintptr_t off = 0x20; off < 0x200; off += 8)
        {
            uint64_t size = 0, cap = 0;
            if (!Game::Read(option + off + 0x10, size) || !Game::Read(option + off + 0x18, cap)) break;
            if (size < 3 || size > 60 || cap < size || cap > 4096) continue;
            char text[64] = {};
            uintptr_t ptr = cap >= 16 ? 0 : option + off;
            if (!ptr && !Game::Read(option + off, ptr)) continue;
            if (!Game::Read(reinterpret_cast<const void*>(ptr), text, static_cast<size_t>(size))) continue;
            bool ok = true;
            for (uint64_t i = 0; i < size; ++i)
                if (text[i] < 0x20 || text[i] > 0x7E) ok = false;
            if (ok && strlen(names) + size + 2 < sizeof names) strcat_s(names, text), strcat_s(names, " ");
        }
        float f = 0.f;
        int n = 0;
        Game::Read(option + 0x18, f);
        Game::Read(option + 0x18, n);
        Log("options: %03x %p value %.3f / %d  %s", id, reinterpret_cast<void*>(option), f, n, names);
    }
}
