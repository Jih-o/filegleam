#pragma once

#include <windows.h>

#include <atomic>
#include <thread>

namespace palette {

class WinSpaceChord {
public:
    enum class Result { Pass, Capture, Suppress };

    Result key(DWORD virtual_key, bool down, bool allowed) noexcept {
        if (virtual_key == VK_LWIN) {
            left_win_ = down;
        } else if (virtual_key == VK_RWIN) {
            right_win_ = down;
        } else if (virtual_key == VK_SPACE) {
            if (consume_space_) {
                consume_space_ = down;
                return Result::Suppress;
            }
            if (down && allowed && (left_win_ || right_win_)) {
                consume_space_ = true;
                return Result::Capture;
            }
        }
        return Result::Pass;
    }

private:
    bool left_win_ = false;
    bool right_win_ = false;
    bool consume_space_ = false;
};

class WinSpaceHotkey {
public:
    WinSpaceHotkey(HWND window, UINT message, bool enabled);
    ~WinSpaceHotkey();
    WinSpaceHotkey(const WinSpaceHotkey&) = delete;
    WinSpaceHotkey& operator=(const WinSpaceHotkey&) = delete;

    bool available() const { return available_; }
    bool enabled() const { return enabled_; }
    void enable(bool value) { enabled_ = value; }

private:
    void run();
    static LRESULT CALLBACK HookProc(int code, WPARAM wparam, LPARAM lparam);
    LRESULT process(int code, WPARAM wparam, LPARAM lparam);

    HWND window_;
    UINT message_;
    std::atomic_bool enabled_;
    bool available_ = false;
    HANDLE ready_ = nullptr;
    DWORD thread_id_ = 0;
    WinSpaceChord chord_;
    std::thread thread_;
};

} // namespace palette
