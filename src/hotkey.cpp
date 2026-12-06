#include "hotkey.hpp"

namespace palette {
namespace {

thread_local WinSpaceHotkey* hotkey = nullptr;
constexpr ULONG_PTR DummyTag = 0x46504C57;

bool Down(int key) {
    return (GetAsyncKeyState(key) & 0x8000) != 0;
}

void SuppressStartMenu() {
    // Windows has already received the Win key down. An otherwise unused key makes
    // this a chord so releasing Win does not also launch the Start menu.
    INPUT input[2]{};
    input[0].type = input[1].type = INPUT_KEYBOARD;
    input[0].ki.wVk = input[1].ki.wVk = 0xFF;
    input[0].ki.dwExtraInfo = input[1].ki.dwExtraInfo = DummyTag;
    input[1].ki.dwFlags = KEYEVENTF_KEYUP;
    SendInput(ARRAYSIZE(input), input, sizeof(INPUT));
}

} // namespace

WinSpaceHotkey::WinSpaceHotkey(HWND window, UINT message, bool enabled)
    : window_(window), message_(message), enabled_(enabled), ready_(CreateEventW(nullptr, TRUE, FALSE, nullptr)) {
    if (ready_) {
        thread_ = std::thread([this] { run(); });
        WaitForSingleObject(ready_, INFINITE);
    }
}

WinSpaceHotkey::~WinSpaceHotkey() {
    if (thread_.joinable()) {
        PostThreadMessageW(thread_id_, WM_QUIT, 0, 0);
        thread_.join();
    }
    if (ready_) {
        CloseHandle(ready_);
    }
}

void WinSpaceHotkey::run() {
    hotkey = this;
    thread_id_ = GetCurrentThreadId();
    MSG message;
    PeekMessageW(&message, nullptr, 0, 0, PM_NOREMOVE);
    chord_.key(VK_LWIN, Down(VK_LWIN), false);
    chord_.key(VK_RWIN, Down(VK_RWIN), false);
    const auto hook = SetWindowsHookExW(WH_KEYBOARD_LL, HookProc, GetModuleHandleW(nullptr), 0);
    available_ = hook != nullptr;
    SetEvent(ready_);
    if (hook) {
        while (GetMessageW(&message, nullptr, 0, 0) > 0) {
            DispatchMessageW(&message);
        }
        UnhookWindowsHookEx(hook);
    }
}

LRESULT CALLBACK WinSpaceHotkey::HookProc(int code, WPARAM wparam, LPARAM lparam) {
    return hotkey ? hotkey->process(code, wparam, lparam) : CallNextHookEx(nullptr, code, wparam, lparam);
}

LRESULT WinSpaceHotkey::process(int code, WPARAM wparam, LPARAM lparam) {
    if (code == HC_ACTION) {
        const auto& key = *reinterpret_cast<const KBDLLHOOKSTRUCT*>(lparam);
        const bool down = wparam == WM_KEYDOWN || wparam == WM_SYSKEYDOWN;
        const bool allowed = key.vkCode == VK_SPACE && down && enabled_ && !Down(VK_CONTROL) && !Down(VK_SHIFT) &&
            (key.flags & LLKHF_ALTDOWN) == 0;
        switch (chord_.key(key.vkCode, down, allowed)) {
        case WinSpaceChord::Result::Capture:
            SuppressStartMenu();
            PostMessageW(window_, message_, 0, 0);
            return 1;
        case WinSpaceChord::Result::Suppress:
            return 1;
        case WinSpaceChord::Result::Pass:
            break;
        }
    }
    return CallNextHookEx(nullptr, code, wparam, lparam);
}

} // namespace palette
