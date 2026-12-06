#pragma once

#include "search.hpp"

#include <windows.h>

#include <optional>

namespace palette {

class EverythingIndex {
public:
    enum class Status { Offline, Loading, Ready };

    EverythingIndex();
    ~EverythingIndex();
    EverythingIndex(const EverythingIndex&) = delete;
    EverythingIndex& operator=(const EverythingIndex&) = delete;

    Status status();
    std::optional<Matches> search(const Query& query, Cancellation cancel = {});

private:
    std::optional<Matches> send(std::wstring_view expression, DWORD limit, Cancellation cancel);
    static LRESULT CALLBACK WindowProc(HWND, UINT, WPARAM, LPARAM);
    LRESULT receive(const COPYDATASTRUCT& data);

    HWND reply_window_ = nullptr;
    HWND server_ = nullptr;
    DWORD reply_id_ = 0x46504C00;
    DWORD limit_ = 0;
    bool pending_ = false;
    std::optional<Matches> reply_;
};

} // namespace palette
