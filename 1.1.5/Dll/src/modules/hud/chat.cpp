// Custom Chat: the game's chat drawn as a Clawz HUD element (move / resize it in the HUD editor), with
// the server's § colors (ranks, prefixes), word wrap, fade, timestamps and a scrollable history while
// the chat screen is open.
// - Messages: GuiData::addMessage 0x1401CD9D0 builds a GuiMessage (0x68 bytes: message +0, username
//   +0x20, full text "<name> msg" +0x40) and pushes it into GuiData +0x130 with 0x1401CF3D0 (its only
//   caller); that push_back is hooked (blocked players never reach it).
// - Vanilla HUD chat: HudScreenController 0x14024B220 (controller, const std::string& text) adds one
//   chat_grid_item to "chat_item_factory" (new message / HUD created); skipped while hidden.
// - Chat screen: ChatScreenController 0x1401FA100 (controller, text) adds a line to "messages_factory"
//   (history on open + new messages); skipped too, so only its text box shows and ours is the history.
//   Open = a ChatScreenController exists (ctor 0x1401F87B0, dtor 0x1401F8950).
#include "common.h"
#include <deque>
#include <mutex>

namespace
{
    using namespace ModuleUtil;

    struct Message
    {
        std::string text;  // § codes kept, server icon glyphs (private use) dropped
        std::string stamp; // "12:34"
        double time;       // Seconds() when it arrived (the last copy)
        int count = 1;     // the same text this many times in a row
    };
    std::mutex s_lock;
    std::deque<Message> s_messages; // oldest first
    std::atomic<void*> s_chatScreen = nullptr; // the open ChatScreenController
    std::atomic<bool> s_forceOpen = false;     // clawz.page "chat:!open" (screenshots of the open view)

    bool ReadString(uintptr_t at, std::string& out)
    {
        uint64_t size = 0, cap = 0;
        if (!Game::Read(at + 0x10, size) || !Game::Read(at + 0x18, cap) || size > 0x10000 || cap < size) return false;
        uintptr_t data = at;
        if (cap > 0xF && !Game::Read(at, data)) return false;
        out.resize(size);
        __try
        {
            memcpy(out.data(), reinterpret_cast<const void*>(data), size);
        }
        __except (EXCEPTION_EXECUTE_HANDLER)
        {
            return false;
        }
        return true;
    }

    class CustomChat : public Module
    {
    public:
        CustomChat() : Module("Custom Chat", "Cleaner chat with ranks and colors; move and resize it in the HUD editor", Category::Hud)
        {
            hud = true;
            settings.push_back(Setting::MakeChoice("Open chat", 0, {"Clawz", "Vanilla"})
                                   .Descs({"When you press T: Clawz's full-width history (scroll with the wheel)", "When you press T: the game's own message list"}));
            // While playing (size: drag its corner in the HUD editor).
            settings.push_back(Setting::MakeSlider("Lines", 10.f, 3.f, 20.f, "%.0f").In("WHILE PLAYING", "Lines"));
            settings.push_back(Setting::MakeSlider("Width", 420.f, 220.f, 800.f, "%.0f px").In("WHILE PLAYING", "Width"));
            settings.push_back(Setting::MakeSlider("Fade after", 10.f, 3.f, 60.f, "%.0f s").In("WHILE PLAYING", "Fade after"));
            settings.push_back(Setting::MakeSlider("Background opacity", 45.f, 0.f, 100.f, "%.0f%%").In("WHILE PLAYING", "Background"));
            // Chat open (Clawz).
            settings.push_back(Setting::MakeSlider("Open size", 100.f, 50.f, 150.f, "%.0f%%").In("CHAT OPEN", "Text size"));
            settings.push_back(Setting::MakeSlider("Open background", 50.f, 0.f, 100.f, "%.0f%%").In("CHAT OPEN", "Background"));
            settings.push_back(Setting::MakeToggle("Timestamps", false));
            settings.push_back(Setting::MakeToggle("Text shadow", true));
            settings.push_back(Setting::MakeToggle("Stack repeated messages", true).Desc("The same message again shows once with x2, x3..."));
            settings.push_back(Setting::MakeToggle("Keep history", true).Descs({"Cleared when you leave a server or world", "Kept when you switch servers or worlds"}));
            settings.push_back(Setting::MakeSlider("History limit", 300.f, 50.f, 1000.f, "%.0f messages").In("HISTORY", "Messages kept"));
            settings.push_back(Setting::MakeToggle("Hide vanilla chat", true).Desc("Off: the vanilla chat shows too while playing"));
        }
        enum { kOpenStyle, kLines, kWidth, kFade, kBackground, kOpenSize, kOpenBackground, kStamps, kShadow, kStack, kKeep, kLimit, kHideVanilla };
        static constexpr float kHudText = 14.f; // while playing, at HUD editor size 100%

        // The open-chat sliders only for Clawz's open chat.
        bool SettingVisible(int index) const override
        {
            return (index != kOpenSize && index != kOpenBackground) || settings[kOpenStyle].choice == 0;
        }

        bool HideVanilla() const { return enabled && settings[kHideVanilla].on; }
        // The chat screen keeps its own message list (Open chat = Vanilla).
        bool VanillaOpen() const { return enabled && settings[kOpenStyle].choice == 1; }
        size_t Limit() const { return static_cast<size_t>(settings[kLimit].value); }

        bool DefaultPosition(ImVec2 display, ImVec2& pos) override
        {
            // Bottom left, above the hotbar and the chat screen's text box.
            const float h = hudSize.y > 0.f ? hudSize.y : BoxHeight();
            pos = {8.f, std::max(display.y - 112.f - h, 0.f)};
            return true;
        }

        void OnFrame() override
        {
            if (!m_seeded) m_seeded = Seed();
            // Keep history off: cleared when you leave the world / server (or join another).
            const uintptr_t player = Game::LocalPlayer();
            if (player != m_player)
            {
                if (m_player && !settings[kKeep].on)
                {
                    std::lock_guard<std::mutex> lock(s_lock);
                    s_messages.clear();
                }
                m_player = player;
            }
            if (!ChatOpen() || State::open) Modules::hudCover = {}; // set again by OnOverlay while open
            const bool open = ChatOpen() && !VanillaOpen();
            State::chatScroll = open;
            const int wheel = State::chatWheel.exchange(0);
            if (!open) m_scroll = 0;
            else if (wheel) m_scroll = std::max(0, m_scroll + wheel / WHEEL_DELTA * 3); // up = older
        }
        void OnDisable() override
        {
            Modules::hudCover = {};
            State::chatScroll = false;
            m_scroll = 0;
        }

        // Playing: the HUD element (newest lines, fading out).
        ImVec2 OnHud(ImDrawList* dl, ImVec2 pos, bool preview) override
        {
            const float width = settings[kWidth].value, size = kHudText;
            const float boxH = BoxHeight();
            if (ChatOpen() && !preview) return {width, boxH}; // the full-size history (OnOverlay) or the vanilla list instead
            int skip = 0;
            const std::vector<Row> rows = Rows(static_cast<int>(settings[kLines].value), width - Pad(size) * 2.f, size, false, preview, skip);
            if (!rows.empty()) DrawRows(dl, pos.x, pos.x + width, pos.y + boxH, size, rows, false);
            else if (preview) dl->AddRect(pos, {pos.x + width, pos.y + boxH}, Theme::kHudBorder, 6.f);
            return {width, boxH};
        }

        // Chat screen open: the history over the vanilla message area, full width from under the Back /
        // Hide buttons down to the text box, edge to edge (chat_screen.json messages_scrolling_panel: 2 px in,
        // 100% - 20 px high; ours starts at the screen edge). Plain screen pixels, so drawn here and not in OnHud
        // (which the HUD editor size scales), with its own text size.
        void OnOverlay(ImDrawList* dl) override
        {
            if (!ChatOpen() || State::open) return;
            const ImVec2 display = ImGui::GetIO().DisplaySize;
            const float ui = UiScale(display);
            const float x0 = 0.f, x1 = display.x, bottom = display.y - 20.f * ui, top = 26.f * ui;
            Modules::hudCoverOwner = this;
            if (VanillaOpen()) // the game's list: keep the HUD out of its whole area
            {
                Modules::hudCover = {x0, top, x1, bottom};
                return;
            }
            // 100% = about the vanilla chat's size: its lines are 10 UI units apart, ours 11 (LineHeight =
            // size x 1.3) so the thinner font reads as well as the game's blocky one.
            const float size = std::round(8.5f * ui * settings[kOpenSize].value / 100.f);
            const int fit = std::max(1, static_cast<int>((bottom - top - Pad(size) * 2.f) / LineHeight(size)));
            int skip = m_scroll;
            const std::vector<Row> rows = Rows(fit, x1 - x0 - Pad(size) * 2.f, size, true, false, skip);
            if (skip > 0) m_scroll = std::max(0, m_scroll - skip); // scrolled past the oldest line
            if (!rows.empty()) DrawRows(dl, x0, x1, bottom, size, rows, true);
            // HUD elements under the history are hidden from the next frame on (they'd show through).
            const float drawnTop = rows.empty() ? bottom : std::max(bottom - rows.size() * LineHeight(size) - Pad(size) * 2.f, 0.f);
            Modules::hudCover = {x0, drawnTop, x1, bottom};
        }

        // Only the editor's sample when there are no messages yet.
        static std::deque<Message> Sample(double now)
        {
            const char* lines[] = {"\xC2\xA7" "e[VIP] \xC2\xA7" "fSteve\xC2\xA7" "7: hello!", "\xC2\xA7" "c[Admin] \xC2\xA7" "fAlex\xC2\xA7" "7: welcome to the server",
                                   "\xC2\xA7" "aYou joined the game"};
            std::deque<Message> out;
            for (const char* l : lines) out.push_back({l, "12:00", now});
            return out;
        }

    private:
        struct Row { std::string text; float alpha; };

        static float LineHeight(float size) { return std::round(size * 1.3f); }
        static float Pad(float size) { return std::round(size * 0.43f); }
        float BoxHeight() const
        {
            const float size = kHudText;
            return settings[kLines].value * LineHeight(size) + Pad(size) * 2.f;
        }
        static bool ChatOpen() { return s_chatScreen.load() != nullptr || s_forceOpen; }

        // Screen pixels per UI unit: 1 / the game's invGuiScale global (HudCursorRenderer multiplies the
        // screen size by it: 0x140187F50 mulss xmm0,[rip+0x178B264] = 0x1419131BC).
        static float UiScale(ImVec2 display)
        {
            static float* inv = [] {
                auto* base = reinterpret_cast<uint8_t*>(GetModuleHandleW(nullptr));
                const uint8_t* p = base + 0x187F50;
                return p[0] == 0xF3 && p[1] == 0x0F && p[2] == 0x59 && p[3] == 0x05
                           ? reinterpret_cast<float*>(base + 0x187F58 + *reinterpret_cast<const int32_t*>(p + 4))
                           : nullptr;
            }();
            float v = 0.f;
            if (inv && Game::Read(reinterpret_cast<uintptr_t>(inv), v) && v > 0.01f && v < 2.f)
                return 1.f / v;
            return std::max(1.f, display.y / 250.f);
        }

        // The newest `want` lines (bottom first) wrapped to `width`, after skipping `skip` lines (what is
        // left of skip comes back when the history ran out).
        std::vector<Row> Rows(int want, float width, float size, bool open, bool preview, int& skip)
        {
            std::vector<Row> rows;
            const double now = Seconds();
            const float fadeAfter = settings[kFade].value;
            std::lock_guard<std::mutex> lock(s_lock);
            std::deque<Message> sample;
            const std::deque<Message>* list = &s_messages;
            if (preview && s_messages.empty()) list = &(sample = Sample(now));
            for (auto it = list->rbegin(); it != list->rend() && static_cast<int>(rows.size()) < want; ++it)
            {
                const float age = static_cast<float>(now - it->time);
                const float alpha = open || preview ? 1.f : 1.f - std::clamp((age - fadeAfter) / 0.6f, 0.f, 1.f);
                if (alpha <= 0.f) break; // older ones faded too
                std::string text = settings[kStamps].on && !it->stamp.empty() ? "\xC2\xA7" "7" + it->stamp + "\xC2\xA7r " + it->text : it->text;
                const bool stack = settings[kStack].on;
                if (stack && it->count > 1) text += "\xC2\xA7r \xC2\xA7" "7x" + std::to_string(it->count);
                std::vector<std::string> lines;
                Wrap(size, width, text, lines);
                for (int copy = 0; copy < (stack ? 1 : it->count); ++copy)
                    for (auto l = lines.rbegin(); l != lines.rend() && static_cast<int>(rows.size()) < want; ++l)
                    {
                        if (skip > 0) { --skip; continue; }
                        rows.push_back({*l, alpha});
                    }
            }
            return rows;
        }

        // Rows from `bottom` upwards on one panel from x0 to x1 (square edges when open: it fills the
        // vanilla message area like the game's own).
        void DrawRows(ImDrawList* dl, float x0, float x1, float bottom, float size, const std::vector<Row>& rows, bool open) const
        {
            const float lh = LineHeight(size), pad = Pad(size);
            float alpha = 0.f;
            for (const Row& r : rows) alpha = std::max(alpha, r.alpha);
            const float top = std::max(bottom - rows.size() * lh - pad * 2.f, 0.f);
            const float bg = settings[open ? kOpenBackground : kBackground].value / 100.f;
            if (bg > 0.f) dl->AddRectFilled({x0, top}, {x1, bottom}, WithAlpha(IM_COL32(0, 0, 0, 255), bg * alpha), open ? 0.f : 6.f);
            if (open && m_scroll > 0) // scrolled up: a small accent bar on the right edge
                dl->AddRectFilled({x1 - 4.f, top + pad}, {x1 - 2.f, bottom - pad}, WithAlpha(Theme::Accent(), 0.7f), 1.f);
            float y = bottom - pad - lh;
            for (const Row& r : rows)
            {
                if (y < 0.f) break;
                const ImU32 col = WithAlpha(IM_COL32(255, 255, 255, 255), r.alpha);
                RichText(dl, Theme::Regular(), size, {x0 + (open ? std::round(size * 0.25f) : pad), std::round(y + (lh - size) * 0.5f - 1.f)}, r.text.data(), r.text.data() + r.text.size(), col,
                         settings[kShadow].on ? 0.6f : 0.f, Theme::Semi());
                y -= lh;
            }
        }
        // Width of text with § codes (§l bold = the semibold font).
        static float Measure(float size, const char* b, const char* e) { return RichText(nullptr, Theme::Regular(), size, {}, b, e, 0, 0.f, Theme::Semi()); }

        // Word wrap keeping the color: a continued line starts with the color code in effect.
        static void Wrap(float size, float width, const std::string& text, std::vector<std::string>& out)
        {
            std::string color; // "§x" in effect
            size_t start = 0;
            while (start <= text.size())
            {
                size_t nl = text.find('\n', start);
                if (nl == std::string::npos) nl = text.size();
                const std::string para = text.substr(start, nl - start);
                std::string line = color;
                float lineW = 0.f;
                const float spaceW = Measure(size, " ", " " + 1);
                size_t i = 0;
                while (i < para.size())
                {
                    size_t j = para.find(' ', i);
                    if (j == std::string::npos) j = para.size();
                    std::string word = para.substr(i, j - i);
                    float w = Measure(size, word.data(), word.data() + word.size());
                    const float need = (lineW > 0.f ? spaceW : 0.f) + w;
                    if (lineW > 0.f && lineW + need > width)
                    {
                        out.push_back(line);
                        line = color, lineW = 0.f;
                    }
                    // A word wider than the line: break it by characters.
                    while (w > width && word.size() > 1)
                    {
                        size_t cut = 1;
                        while (cut < word.size())
                        {
                            size_t next = cut + 1;
                            while (next < word.size() && (static_cast<unsigned char>(word[next]) & 0xC0) == 0x80) ++next;
                            if (Measure(size, word.data(), word.data() + next) > width) break;
                            cut = next;
                        }
                        line += word.substr(0, cut);
                        Track(word.substr(0, cut), color);
                        out.push_back(line);
                        line = color;
                        word = word.substr(cut);
                        w = Measure(size, word.data(), word.data() + word.size());
                    }
                    if (lineW > 0.f) line += ' ', lineW += spaceW;
                    line += word;
                    lineW += w;
                    Track(word, color);
                    i = j + 1;
                }
                out.push_back(line);
                start = nl + 1;
            }
        }
        // Follows the § codes through `s`: the color in effect plus §l bold (a color code ends bold).
        static void Track(const std::string& s, std::string& color)
        {
            for (size_t i = 0; i + 2 < s.size() + 0; ++i)
                if (static_cast<unsigned char>(s[i]) == 0xC2 && static_cast<unsigned char>(s[i + 1]) == 0xA7)
                {
                    const char c = static_cast<char>(tolower(static_cast<unsigned char>(s[i + 2])));
                    if (c == 'r') color.clear();
                    else if (CodeColor(c)) color = s.substr(i, 3);
                    else if (c == 'l' && color.find("\xC2\xA7l") == std::string::npos) color += s.substr(i, 3);
                }
        }

        // Once in a world: the messages from before Clawz loaded (hot reload, update) from the game's own
        // history, GuiData +0x130 vector<GuiMessage> (0x68 each, full text +0x40). Old, so they only show
        // in the open chat.
        bool Seed()
        {
            uintptr_t player = Game::LocalPlayer(), a = 0, b = 0, gui = 0, begin = 0, end = 0;
            if (!player || !Game::Read(player + 0x15F0, a) || !a || !Game::Read(a + 0x30, b) || !b || !Game::Read(b + 0x170, gui) || !gui ||
                !Game::Read(gui + 0x130, begin) || !Game::Read(gui + 0x138, end))
                return false;
            if (end < begin || (end - begin) % 0x68 || (end - begin) / 0x68 > 100) return true;
            std::deque<Message> old;
            for (uintptr_t m = begin; m < end; m += 0x68)
            {
                std::string raw;
                if (!ReadString(m + 0x40, raw)) continue;
                Message msg{CleanText(raw.data(), raw.size()), {}, 0.0}; // the game keeps no time: shown without a timestamp
                if (msg.text.empty()) continue;
                if (!old.empty() && old.back().text == msg.text) ++old.back().count;
                else old.push_back(std::move(msg));
            }
            std::lock_guard<std::mutex> lock(s_lock);
            if (!s_messages.empty()) return true; // something arrived meanwhile: keep it simple
            s_messages = std::move(old);
            Log("chat: %zu earlier messages from the game's history", s_messages.size());
            return true;
        }

        bool m_seeded = false;
        uintptr_t m_player = 0; // local player last frame (a change = left / joined a world)
        int m_scroll = 0; // lines scrolled up (chat open)
    };
    CustomChat* s_chat;

    // ------------------------------------------------------------ hooks

    using PushFn = void(__fastcall*)(void* vector, void* message);
    PushFn oPush;
    void __fastcall hkPush(void* vector, void* message)
    {
        oPush(vector, message);
        std::string raw;
        if (!ReadString(reinterpret_cast<uintptr_t>(message) + 0x40, raw)) return;
        Message m{CleanText(raw.data(), raw.size()), {}, Seconds()};
        if (m.text.empty()) return;
        SYSTEMTIME t;
        GetLocalTime(&t);
        char stamp[8];
        snprintf(stamp, sizeof stamp, "%02d:%02d", t.wHour, t.wMinute);
        m.stamp = stamp;
        std::lock_guard<std::mutex> lock(s_lock);
        if (!s_messages.empty() && s_messages.back().text == m.text) // again: one line with a counter
        {
            Message& last = s_messages.back();
            ++last.count, last.time = m.time, last.stamp = m.stamp;
            return;
        }
        s_messages.push_back(std::move(m));
        while (s_messages.size() > (s_chat ? s_chat->Limit() : 300)) s_messages.pop_front();
    }

    using AddLineFn = void(__fastcall*)(void* controller, void* text);
    AddLineFn oHudLine, oScreenLine;
    void __fastcall hkHudLine(void* controller, void* text)
    {
        if (s_chat && s_chat->HideVanilla()) return;
        oHudLine(controller, text);
    }
    void __fastcall hkScreenLine(void* controller, void* text)
    {
        if (s_chat && s_chat->enabled && !s_chat->VanillaOpen()) return;
        oScreenLine(controller, text);
    }

    using CtorFn = void*(__fastcall*)(void*, void*, uintptr_t, uintptr_t);
    CtorFn oCtor;
    void* __fastcall hkCtor(void* self, void* a, uintptr_t b, uintptr_t c)
    {
        void* r = oCtor(self, a, b, c);
        s_chatScreen = self;
        State::gameTyping = true;
        return r;
    }
    using DtorFn = void(__fastcall*)(void*);
    DtorFn oDtor;
    void __fastcall hkDtor(void* self)
    {
        void* expected = self;
        if (s_chatScreen.compare_exchange_strong(expected, nullptr)) State::gameTyping = false;
        oDtor(self);
    }

    // Fixed addresses (1.1.5.0 only), checked against their first bytes.
    void* At(uintptr_t rva, std::initializer_list<uint8_t> head)
    {
        auto* p = reinterpret_cast<uint8_t*>(GetModuleHandleW(nullptr)) + rva;
        size_t i = 0;
        for (uint8_t b : head)
            if (p[i++] != b) return nullptr;
        return p;
    }
}

// clawz.page "chat:<text>": a local message through LocalPlayer::displayClientMessage 0x1404AF670
// (player, const std::string&: player +0x15F0 -> +0x30 -> GuiData +0x170, then GuiData's 0x1401CDD30),
// as if the server sent it (\n = new line, & = section sign).
void ChatDebugMessage(const char* text)
{
    const uintptr_t player = Game::LocalPlayer();
    // mov rax,[rcx+0x15F0]; mov rcx,[rax+0x30]; mov rcx,[rcx+0x170]; jmp
    void* fn = At(0x4AF670, {0x48, 0x8B, 0x81, 0xF0, 0x15, 0x00, 0x00, 0x48, 0x8B, 0x48, 0x30, 0x48, 0x8B, 0x89, 0x70, 0x01, 0x00, 0x00});
    if (!strcmp(text, "!open")) return void(s_forceOpen = !s_forceOpen);
    if (!fn || !player) return Log("chat: not in a world");
    std::string s;
    for (const char* c = text; *c; ++c)
        if (c[0] == '\\' && c[1] == 'n') s += '\n', ++c;
        else if (*c == '&') s += "\xC2\xA7";
        else s += *c;
    reinterpret_cast<void(__fastcall*)(uintptr_t, const std::string*)>(fn)(player, &s);
}

Module* CreateCustomChat()
{
    s_chat = new CustomChat();
    // push_back: mov rax,rsp; push rsi; push rdi; push r12; push r14; push r15; sub rsp,0x70
    void* push = At(0x1CF3D0, {0x48, 0x8B, 0xC4, 0x56, 0x57, 0x41, 0x54, 0x41, 0x56, 0x41, 0x57, 0x48, 0x83, 0xEC, 0x70});
    // Both line adders: push rbp; push rsi; push rdi; push r12..r15; lea rbp,[rsp-0x27]; sub rsp,0xF0
    const std::initializer_list<uint8_t> lineHead = {0x40, 0x55, 0x56, 0x57, 0x41, 0x54, 0x41, 0x55, 0x41, 0x56, 0x41, 0x57, 0x48, 0x8D, 0x6C, 0x24, 0xD9};
    void* hudLine = At(0x24B220, lineHead);
    void* screenLine = At(0x1FA100, lineHead);
    void* ctor = At(0x1F87B0, {});
    void* dtor = At(0x1F8950, {});
    void** vt = Game::FindVTable(".?AVChatScreenController@@");
    const bool vtOk = vt && vt[0] == reinterpret_cast<uint8_t*>(GetModuleHandleW(nullptr)) + 0x1F8910;
    s_chat->available = vtOk && Hook(push, &hkPush, reinterpret_cast<void**>(&oPush), "chat message push") &&
                        Hook(hudLine, &hkHudLine, reinterpret_cast<void**>(&oHudLine), "HUD chat line") &&
                        Hook(screenLine, &hkScreenLine, reinterpret_cast<void**>(&oScreenLine), "chat screen line") &&
                        Hook(ctor, &hkCtor, reinterpret_cast<void**>(&oCtor), "chat screen ctor") &&
                        Hook(dtor, &hkDtor, reinterpret_cast<void**>(&oDtor), "chat screen dtor");
    return s_chat;
}
