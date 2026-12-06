#pragma once

#include "search.hpp"
#include <windows.h>
#include <memory>
#include <span>

namespace palette {

struct ShellIcon {
    UINT width = 0, height = 0;
    std::vector<std::uint32_t> pixels;
};

// Only the visible page goes to the Shell. Both the UI and the search worker
// stay independent of icon handlers, including handlers for remote shortcuts.
class ShellIcons {
public:
    ShellIcons(HWND window, UINT ready_message, UINT change_message = 0);
    ~ShellIcons();
    ShellIcons(const ShellIcons&) = delete;
    ShellIcons& operator=(const ShellIcons&) = delete;
    void show(std::span<const Hit> page, int pixels);
    bool changed(WPARAM notification, LPARAM process);
    std::shared_ptr<const ShellIcon> find(const std::wstring& path) const;
private:
    struct State;
    std::shared_ptr<State> state_;
    ULONG notification_cookie_ = 0;
};

} // namespace palette
