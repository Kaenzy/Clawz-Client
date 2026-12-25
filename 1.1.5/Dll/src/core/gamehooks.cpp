// Blocks the game's own input handlers while the menu is open.
//
// Minecraft (C++/CX) subscribes to CoreWindow events with delegates that wrap
// __abi_PointerToMemberWeakRefCapture functors. Each functor class has a 2-slot vtable:
// [0] destructor, [1] operator()(this, sender, args) which forwards to the member function
// (MainPage::OnPointer*, HIDController::OnKey*/OnCharacter*/OnPointer*). We find those classes
// through their RTTI names, hook operator(), and skip the call for input events.
#include "gamehooks.h"
#include "menu.h"
#include "state.h"
#include "corewindow.h"
#include "clicks.h"
#include "MinHook.h"
#include <windows.ui.core.h>
#include <windows.ui.input.h>
#include <windows.devices.input.h>
#undef GetCurrentTime // winbase.h macro collides with a XAML method name
#include <windows.ui.xaml.media.h>
#include <windows.ui.xaml.controls.h>
#include <wrl/wrappers/corewrappers.h>
#include <wrl/client.h>
#include <atomic>
#include <cstring>
#include <vector>

using Microsoft::WRL::ComPtr;
namespace Core = ABI::Windows::UI::Core;
namespace UIInput = ABI::Windows::UI::Input;

namespace
{
    using FunctorCall = void(__fastcall*)(void* self, IInspectable* sender, IInspectable* args);

    struct Target
    {
        const char* owner; // class whose member the functor calls
        const char* args;  // event args type in the mangled name
    };
    const Target kTargets[] = {
        {"VMainPage@MCPE_Host@@", "VPointerEventArgs@"},
        {"VHIDController@@", "VPointerEventArgs@"},
        {"VHIDController@@", "VKeyEventArgs@"},
        {"VHIDController@@", "VCharacterReceivedEventArgs@"},
        {"VHIDController@@", "VMouseEventArgs@"}, // MouseDevice.MouseMoved: relative look in-world
        {"VHIDController@@", "VTextChangedEventArgs@"}, // chat's hidden XAML TextBox
    };

    constexpr int kMaxHooks = 6;
    void* s_targets[kMaxHooks];
    FunctorCall s_originals[kMaxHooks];
    int s_hookCount = 0;

    bool IsRelease(IInspectable* args)
    {
        ComPtr<Core::IKeyEventArgs> key;
        if (SUCCEEDED(args->QueryInterface(IID_PPV_ARGS(&key))))
        {
            Core::CorePhysicalKeyStatus status = {};
            key->get_KeyStatus(&status);
            return status.IsKeyReleased;
        }
        ComPtr<Core::IPointerEventArgs> pointer;
        if (SUCCEEDED(args->QueryInterface(IID_PPV_ARGS(&pointer))))
        {
            ComPtr<UIInput::IPointerPoint> point;
            ComPtr<UIInput::IPointerPointProperties> props;
            UIInput::PointerUpdateKind kind = UIInput::PointerUpdateKind_Other;
            if (SUCCEEDED(pointer->get_CurrentPoint(&point)) && point && SUCCEEDED(point->get_Properties(&props)) && props)
                props->get_PointerUpdateKind(&kind);
            return kind == UIInput::PointerUpdateKind_LeftButtonReleased || kind == UIInput::PointerUpdateKind_RightButtonReleased ||
                   kind == UIInput::PointerUpdateKind_MiddleButtonReleased || kind == UIInput::PointerUpdateKind_XButton1Released ||
                   kind == UIInput::PointerUpdateKind_XButton2Released;
        }
        return false;
    }

    bool IsInputEvent(IInspectable* args)
    {
        ComPtr<IUnknown> unk;
        return SUCCEEDED(args->QueryInterface(__uuidof(Core::IPointerEventArgs), &unk)) ||
               SUCCEEDED(args->QueryInterface(__uuidof(Core::IKeyEventArgs), &unk)) ||
               SUCCEEDED(args->QueryInterface(__uuidof(Core::ICharacterReceivedEventArgs), &unk)) ||
               SUCCEEDED(args->QueryInterface(__uuidof(ABI::Windows::Devices::Input::IMouseEventArgs), &unk)) || // in-world look
               SUCCEEDED(args->QueryInterface(__uuidof(ABI::Windows::UI::Xaml::Controls::ITextChangedEventArgs), &unk));
    }

    // Chat text: the game types into a hidden XAML TextBox and reads it on TextChanged. Keys still
    // reach that TextBox while our menu is open (the search box would type into chat), so its
    // TextChanged is blocked then, and the text from before is put back when the menu closes.
    namespace Xaml = ABI::Windows::UI::Xaml::Controls;
    ComPtr<Xaml::ITextBox> s_textBox; // UI thread only
    Microsoft::WRL::Wrappers::HString s_lastText;
    std::atomic<bool> s_textBlocked = false;

    bool IsTextChanged(IInspectable* args)
    {
        ComPtr<IUnknown> unk;
        return args && SUCCEEDED(args->QueryInterface(__uuidof(Xaml::ITextChangedEventArgs), &unk));
    }
    void RememberText(IInspectable* sender)
    {
        ComPtr<Xaml::ITextBox> box;
        if (!sender || FAILED(sender->QueryInterface(IID_PPV_ARGS(&box)))) return;
        HSTRING text = nullptr;
        if (FAILED(box->get_Text(&text))) return;
        s_lastText.Attach(text);
        s_textBox = box;
    }

    // Only input events are swallowed; the functors may be shared (identical code folding) with
    // unrelated events such as resize or visibility, which always pass.
    bool ShouldBlock(IInspectable* args)
    {
        return State::open && args && IsInputEvent(args) && !IsRelease(args);
    }

    // Diagnostics: the first input-like events seen while the menu is open, with the decision taken.
    std::atomic<int> s_diagLeft = 0;
    std::atomic<bool> s_diagArmed = true;
    void Diagnose(IInspectable* args, bool blocked)
    {
        if (s_diagArmed.exchange(false)) s_diagLeft = 25; // fresh budget each time the menu opens
        if (s_diagLeft <= 0) return;
        ComPtr<IUnknown> unk;
        if (!blocked && args && SUCCEEDED(args->QueryInterface(__uuidof(ABI::Windows::UI::Xaml::Media::IRenderingEventArgs), &unk)))
            return; // per-frame XAML rendering callbacks share the hooked functor; not input
        if (args && SUCCEEDED(args->QueryInterface(__uuidof(ABI::Windows::Devices::Input::IMouseEventArgs), &unk)))
            return; // mouse movement: frequent and uninteresting
        if (s_diagLeft-- <= 0) return;
        HSTRING name = nullptr;
        char buf[128] = "?";
        if (args && SUCCEEDED(args->GetRuntimeClassName(&name)) && name)
        {
            UINT32 len = 0;
            const wchar_t* w = WindowsGetStringRawBuffer(name, &len);
            WideCharToMultiByte(CP_UTF8, 0, w, len, buf, sizeof buf - 1, nullptr, nullptr);
            buf[std::min<UINT32>(len, sizeof buf - 1)] = 0;
            WindowsDeleteString(name);
        }
        Log("gamehooks: %s %s", blocked ? "blocked" : "passed ", buf);
    }

    // The game routes the mouse through its own (independent) input source, so CoreWindow raises no
    // pointer events for us; read the menu's mouse state from the events passing through here.
    void FeedPointer(IInspectable* args)
    {
        ComPtr<ABI::Windows::Devices::Input::IMouseEventArgs> mouse;
        if (SUCCEEDED(args->QueryInterface(IID_PPV_ARGS(&mouse))))
        {
            ABI::Windows::Devices::Input::MouseDelta delta = {};
            if (SUCCEEDED(mouse->get_MouseDelta(&delta))) Input::MouseDelta(delta.X, delta.Y);
            return;
        }
        ComPtr<Core::IPointerEventArgs> pointer;
        if (FAILED(args->QueryInterface(IID_PPV_ARGS(&pointer)))) return;
        ComPtr<UIInput::IPointerPoint> point;
        if (FAILED(pointer->get_CurrentPoint(&point)) || !point) return;
        ABI::Windows::Foundation::Point pos = {};
        point->get_Position(&pos);
        ComPtr<UIInput::IPointerPointProperties> props;
        boolean left = false, right = false, middle = false;
        INT32 wheel = 0;
        if (SUCCEEDED(point->get_Properties(&props)) && props)
        {
            props->get_IsLeftButtonPressed(&left);
            props->get_IsRightButtonPressed(&right);
            props->get_IsMiddleButtonPressed(&middle);
            props->get_MouseWheelDelta(&wheel);
        }
        static bool logged = false;
        if (!logged)
        {
            logged = true;
            Log("gamehooks: first pointer event (%.0f,%.0f dips, left=%d)", pos.X, pos.Y, left);
        }
        const float scale = CoreWindowInput::DipScale();
        UINT32 frame = 0;
        point->get_FrameId(&frame);
        Input::Pointer(pos.X * scale, pos.Y * scale, left != 0, right != 0, middle != 0, frame, 2);
        if (wheel) Input::Wheel(wheel / static_cast<float>(WHEEL_DELTA), frame);
    }

    // Mouse buttons for the Keystrokes/CPS HUD while the menu is closed. The same click can pass
    // through both hooked handlers (CoreWindow and the independent input source), so presses are
    // de-duplicated by the pointer frame id.
    void TrackButtons(IInspectable* args)
    {
        ComPtr<Core::IPointerEventArgs> pointer;
        if (FAILED(args->QueryInterface(IID_PPV_ARGS(&pointer)))) return;
        ComPtr<UIInput::IPointerPoint> point;
        ComPtr<UIInput::IPointerPointProperties> props;
        if (FAILED(pointer->get_CurrentPoint(&point)) || !point || FAILED(point->get_Properties(&props)) || !props) return;
        boolean left = false, right = false;
        UIInput::PointerUpdateKind kind = UIInput::PointerUpdateKind_Other;
        UINT32 frame = 0;
        props->get_IsLeftButtonPressed(&left);
        props->get_IsRightButtonPressed(&right);
        props->get_PointerUpdateKind(&kind);
        point->get_FrameId(&frame);
        State::mouseDown[0] = left != 0;
        State::mouseDown[1] = right != 0;

        static std::atomic<UINT64> lastPress = 0;
        UINT64 id = (static_cast<UINT64>(frame) << 8) | kind;
        if (kind != UIInput::PointerUpdateKind_LeftButtonPressed && kind != UIInput::PointerUpdateKind_RightButtonPressed) return;
        if (lastPress.exchange(id) == id) return;
        Input::RecordClick(kind == UIInput::PointerUpdateKind_LeftButtonPressed ? 0 : 1);
    }

    // Mouse wheel event while Zoom wants the wheel: counted for it and kept from the game. The same
    // notch can arrive through more than one handler: counted once per pointer frame.
    bool TakeZoomWheel(IInspectable* args)
    {
        ComPtr<Core::IPointerEventArgs> pointer;
        if (!args || FAILED(args->QueryInterface(IID_PPV_ARGS(&pointer)))) return false;
        ComPtr<UIInput::IPointerPoint> point;
        ComPtr<UIInput::IPointerPointProperties> props;
        if (FAILED(pointer->get_CurrentPoint(&point)) || !point || FAILED(point->get_Properties(&props)) || !props) return false;
        INT32 wheel = 0;
        boolean horizontal = false;
        props->get_MouseWheelDelta(&wheel);
        props->get_IsHorizontalMouseWheel(&horizontal);
        if (!wheel || horizontal) return false;
        UINT32 frame = 0;
        point->get_FrameId(&frame);
        static std::atomic<UINT32> lastFrame = 0;
        if (lastFrame.exchange(frame) != frame) (State::zoomScroll ? State::zoomWheel : State::chatWheel) += wheel;
        return true;
    }

    template <int N>
    void __fastcall Detour(void* self, IInspectable* sender, IInspectable* args)
    {
        if (!State::open) // minimal work on the game's input path while the menu is closed
        {
            if ((State::zoomScroll || State::chatScroll) && TakeZoomWheel(args)) return;
            s_diagArmed = true;
            if (State::trackMouse && args) TrackButtons(args);
            if (IsTextChanged(args)) RememberText(sender);
            s_originals[N](self, sender, args);
            return;
        }
        if (IsTextChanged(args))
        {
            if (sender && !s_textBox) RememberText(sender), s_lastText.Release(); // first edit ever: chat was empty
            s_textBlocked = true;
            return;
        }
        if (args) FeedPointer(args);
        bool block = ShouldBlock(args);
        Diagnose(args, block);
        if (!block) s_originals[N](self, sender, args);
    }
    void* const kDetours[kMaxHooks] = {&Detour<0>, &Detour<1>, &Detour<2>, &Detour<3>, &Detour<4>, &Detour<5>};

    struct Image
    {
        uint8_t* base;
        size_t size;
    };

    Image MainImage()
    {
        auto base = reinterpret_cast<uint8_t*>(GetModuleHandleW(nullptr));
        auto nt = reinterpret_cast<IMAGE_NT_HEADERS*>(base + reinterpret_cast<IMAGE_DOS_HEADER*>(base)->e_lfanew);
        return {base, nt->OptionalHeader.SizeOfImage};
    }

    bool Readable(uint8_t* p)
    {
        MEMORY_BASIC_INFORMATION mbi;
        return VirtualQuery(p, &mbi, sizeof mbi) && mbi.State == MEM_COMMIT &&
               !(mbi.Protect & (PAGE_NOACCESS | PAGE_GUARD));
    }

    // Find the vtable of the class whose RTTI type name contains both strings.
    void** FindFunctorVTable(const Image& img, const char* owner, const char* args)
    {
        static const char kPrefix[] = ".?AU__abi_PointerToMemberWeakRefCapture";
        uint8_t* end = img.base + img.size;
        for (uint8_t* p = img.base; p + sizeof kPrefix < end; ++p)
        {
            if (*p != '.' || memcmp(p, kPrefix, sizeof kPrefix - 1) != 0) continue;
            const char* name = reinterpret_cast<const char*>(p);
            if (!strstr(name, owner) || !strstr(name, args)) continue;

            // TypeDescriptor = name - 16. Complete object locator: signature 1, ..., +12 type descriptor RVA, +20 self RVA.
            DWORD tdRva = static_cast<DWORD>(p - 16 - img.base);
            for (uint8_t* c = img.base; c + 24 < end; c += 4)
            {
                auto col = reinterpret_cast<DWORD*>(c);
                if (col[0] != 1 || col[3] != tdRva || col[5] != static_cast<DWORD>(c - img.base)) continue;
                // vtable[-1] holds the COL address.
                uint64_t colVa = reinterpret_cast<uint64_t>(c);
                for (uint8_t* v = img.base; v + 16 < end; v += 8)
                    if (*reinterpret_cast<uint64_t*>(v) == colVa) return reinterpret_cast<void**>(v + 8);
            }
        }
        return nullptr;
    }
}

namespace GameHooks
{
    void Install()
    {
        Image img = MainImage();
        // Only scan committed, readable memory of the image.
        if (!Readable(img.base)) return;

        for (const Target& t : kTargets)
        {
            void** vtable = FindFunctorVTable(img, t.owner, t.args);
            if (!vtable)
            {
                Log("gamehooks: %s %s functor not found", t.owner, t.args);
                continue;
            }
            void* call = vtable[1];
            bool known = false;
            for (int i = 0; i < s_hookCount; ++i) known |= s_targets[i] == call;
            if (known || s_hookCount == kMaxHooks) continue;

            int n = s_hookCount;
            if (MH_CreateHook(call, kDetours[n], reinterpret_cast<void**>(&s_originals[n])) == MH_OK &&
                MH_EnableHook(call) == MH_OK)
            {
                s_targets[n] = call;
                ++s_hookCount;
                Log("gamehooks: hooked %s %s handler at %p", t.owner, t.args, call);
            }
        }
    }

    void OnMenuMode(bool open)
    {
        if (open || !s_textBlocked.exchange(false) || !s_textBox) return;
        UINT32 len = 0;
        WindowsGetStringRawBuffer(s_lastText.Get(), &len);
        Microsoft::WRL::Wrappers::HString text;
        text.Set(s_lastText.Get()); // put_Text raises TextChanged, which updates s_lastText again
        s_textBox->put_Text(text.Get());
        s_textBox->put_SelectionStart(static_cast<INT32>(len));
        Log("gamehooks: chat text restored after menu typing (%u chars)", len);
    }
}
