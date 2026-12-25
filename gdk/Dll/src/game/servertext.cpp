#include "servertext.h"
#include "game.h"
#include "sigs.h"
#include "common.h"
#include <mutex>

namespace
{
    ServerText::Listener s_listener = nullptr;

    // Packet = 0x30 bytes, then the payload.
    constexpr uintptr_t kPayload = 0x30;
    constexpr uintptr_t kTextBody = kPayload + 0x70, kTextBodyKind = kTextBody + 0x48; // std::variant: value, index byte

    using HandleFn = void(__fastcall*)(void* self, const void* from, uintptr_t packet);
    HandleFn oText = nullptr, oTitle = nullptr, oDimension = nullptr;

    // The variant's index: 0 message only, 1 author + message, 2 message + parameters (the handler reads it the same way).
    std::string Message(uintptr_t packet)
    {
        uint8_t kind = 0xFF;
        if (!Game::Read(packet + kTextBodyKind, kind) || kind > 2) return {};
        return Game::ReadString(packet + kTextBody + (kind == 1 ? 0x28 : 0x8));
    }

    void __fastcall hkText(void* self, const void* from, uintptr_t packet)
    {
        if (s_listener && s_listener(ServerText::Kind::Chat, Message(packet)))
        {
            Game::Write(packet + 0x11, uint8_t(1)); // mIsHandled, as the handler does
            return;
        }
        oText(self, from, packet);
    }
    void __fastcall hkTitle(void* self, const void* from, uintptr_t packet)
    {
        if (s_listener) s_listener(ServerText::Kind::Title, Game::ReadString(packet + kPayload + 0x8));
        oTitle(self, from, packet);
    }
    void __fastcall hkDimension(void* self, const void* from, uintptr_t packet)
    {
        oDimension(self, from, packet);
        if (s_listener) s_listener(ServerText::Kind::Moved, {});
    }

    // Bedrock::NonOwnerPointer<IClientInstance>: "is alive" flag, its reference count, the object. The game checks for a
    // null count everywhere, so a pointer without one needs no bookkeeping.
    struct NonOwnerPointer
    {
        const bool* alive;
        void* count;
        uintptr_t object;
    };
    using TypedFn = bool(__fastcall*)(const std::string& command, NonOwnerPointer* client);
    TypedFn s_typed = nullptr;

    std::mutex s_mutex;
    std::vector<std::string> s_queue;
    std::atomic<bool> s_any = false;

    int Send(const std::string* command, NonOwnerPointer* client) // 1 / 0 = the game's answer, -1 = it failed
    {
        __try
        {
            return s_typed(*command, client);
        }
        __except (EXCEPTION_EXECUTE_HANDLER)
        {
            return -1;
        }
    }
}

namespace ServerText
{
    bool Install(Listener listener)
    {
        using ModuleUtil::Hook;
        s_typed = reinterpret_cast<TypedFn>(Sigs::Resolve(Sigs::TypedCommand));
        const bool text = Hook(Sigs::Resolve(Sigs::HandleText), &hkText, reinterpret_cast<void**>(&oText), "handle(TextPacket)");
        Hook(Sigs::Resolve(Sigs::HandleTitle), &hkTitle, reinterpret_cast<void**>(&oTitle), "handle(SetTitlePacket)");
        Hook(Sigs::Resolve(Sigs::HandleChangeDimension), &hkDimension, reinterpret_cast<void**>(&oDimension), "handle(ChangeDimensionPacket)");
        s_listener = listener;
        return s_typed && text;
    }

    void Command(const std::string& command)
    {
        std::lock_guard lock(s_mutex);
        if (s_queue.size() < 4) s_queue.push_back(command);
        s_any = true;
    }

    void Tick()
    {
        if (!s_any) return;
        std::vector<std::string> queue;
        {
            std::lock_guard lock(s_mutex);
            queue.swap(s_queue);
            s_any = false;
        }
        static const bool alive = true;
        for (const std::string& command : queue)
        {
            const uintptr_t client = Game::ClientInstance();
            if (!client || !s_typed) return;
            NonOwnerPointer pointer{&alive, nullptr, client};
            const int sent = Send(&command, &pointer);
            Log("servertext: \"%s\" -> %d", command.c_str(), sent);
        }
    }
}
