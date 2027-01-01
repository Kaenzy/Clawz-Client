#include "packethandler.h"
#include "game.h"
#include "offsets.h"

void Log(const char* fmt, ...); // shared/src/core/log.cpp

// The client's packet handler: ClientInstance -> Minecraft -> GameSession -> its NetEventCallback. Known by its vtable, which holds
// the function for this packet, so the two offsets in between needn't be known.
uintptr_t PacketHandler(void* handle)
{
    static uintptr_t s_session = 0, s_handler = 0; // offsets, once found
    const uintptr_t client = Game::ClientInstance();
    uintptr_t minecraft = 0;
    if (!client || !Game::Read(client + Off::kMinecraft, minecraft) || !minecraft) return 0;
    const auto check = [&](uintptr_t a, uintptr_t b) -> uintptr_t {
        uintptr_t session = 0, handler = 0, vtable = 0, first = 0;
        if (!Game::Read(minecraft + a, session) || session < 0x10000 || (session & 7) || !Game::Read(session + b, handler) || handler < 0x10000 ||
            (handler & 7) || !Game::Read(handler, vtable) || vtable < Game::Base() || (vtable & 7))
            return 0;
        for (int i = 0; i < 400 && Game::Read(vtable + i * 8, first) && first > Game::Base(); ++i)
            if (first == reinterpret_cast<uintptr_t>(handle)) return handler;
        return 0;
    };
    if (s_session) return check(s_session, s_handler);
    for (uintptr_t a = 0x80; a < 0x180; a += 8)
        for (uintptr_t b = 0x30; b < 0x80; b += 8)
            if (const uintptr_t h = check(a, b))
            {
                s_session = a, s_handler = b;
                Log("game: packet handler at Minecraft +0x%llx, +0x%llx", static_cast<unsigned long long>(a), static_cast<unsigned long long>(b));
                return h;
            }
    return 0;
}
