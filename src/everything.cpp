#include "everything.hpp"

#include <algorithm>
#include <chrono>
#include <cstring>
#include <span>
#include <utility>

namespace palette {
namespace {

// These message values and layouts follow ipc/everything_ipc.h in the voidtools SDK.
// See THIRD_PARTY_NOTICES.md for the SDK source and license notice.
constexpr wchar_t ServerClass[] = L"EVERYTHING_TASKBAR_NOTIFICATION";
constexpr wchar_t ReplyClass[] = L"FileGleam.EverythingReply";
constexpr DWORD IsDatabaseLoaded = 401;
constexpr ULONG_PTR QueryUnicode = 18;
constexpr DWORD FullPathAndName = 4;
constexpr DWORD SortByName = 1;
constexpr DWORD FolderOrRoot = 3;
constexpr UINT DeliveryTimeout = 300;
constexpr auto ReplyTimeout = std::chrono::milliseconds(500);

struct RequestHeader {
    DWORD reply_window;
    DWORD reply_id;
    DWORD search_flags;
    DWORD offset;
    DWORD max_results;
    DWORD request_flags;
    DWORD sort;
};

struct ReplyHeader {
    DWORD total;
    DWORD count;
    DWORD offset;
    DWORD request_flags;
    DWORD sort;
};

struct ReplyItem {
    DWORD flags;
    DWORD offset;
};

static_assert(sizeof(RequestHeader) == 28 && sizeof(ReplyHeader) == 20 && sizeof(ReplyItem) == 8);

template <typename T>
bool Read(std::span<const std::byte> data, std::size_t offset, T& output) {
    if (offset > data.size() || sizeof(T) > data.size() - offset) {
        return false;
    }
    std::memcpy(&output, data.data() + offset, sizeof(T));
    return true;
}

HWND FindEverything() {
    if (const HWND window = FindWindowW(ServerClass, nullptr)) {
        return window;
    }
    HWND instance = nullptr;
    EnumWindows([](HWND window, LPARAM output) -> BOOL {
        wchar_t name[256];
        const auto count = GetClassNameW(window, name, ARRAYSIZE(name));
        if (count > 0 && std::wstring_view(name, count).starts_with(L"EVERYTHING_TASKBAR_NOTIFICATION_(")) {
            *reinterpret_cast<HWND*>(output) = window;
            return FALSE;
        }
        return TRUE;
    }, reinterpret_cast<LPARAM>(&instance));
    return instance;
}

} // namespace

EverythingIndex::EverythingIndex() {
    WNDCLASSW window_class{};
    window_class.lpfnWndProc = WindowProc;
    window_class.hInstance = GetModuleHandleW(nullptr);
    window_class.lpszClassName = ReplyClass;
    RegisterClassW(&window_class);
    reply_window_ = CreateWindowExW(0, ReplyClass, nullptr, 0, 0, 0, 0, 0,
        HWND_MESSAGE, nullptr, window_class.hInstance, this);
}

EverythingIndex::~EverythingIndex() {
    if (reply_window_) {
        DestroyWindow(reply_window_);
    }
}

EverythingIndex::Status EverythingIndex::status() {
    server_ = FindEverything();
    DWORD_PTR loaded = 0;
    if (!reply_window_ || !server_ || !SendMessageTimeoutW(server_, WM_USER, IsDatabaseLoaded, 0,
            SMTO_ABORTIFHUNG | SMTO_ERRORONEXIT, DeliveryTimeout, &loaded)) {
        return Status::Offline;
    }
    return loaded ? Status::Ready : Status::Loading;
}

std::optional<Matches> EverythingIndex::search(const Query& query, Cancellation cancel) {
    if (!query.location.empty()) {
        const auto& path = query.location;
        const bool contents_only = path.ends_with(L'\\');
        const auto folder = contents_only ? path : path + L'\\';
        const auto parent = std::wstring(ParentPath(path));
        const auto prefix = std::wstring(L"path:\"") + parent + (parent.ends_with(L'\\') ? L"\" " : L"\\\" ");
        const auto folded = Fold(path);
        const auto below = Fold(folder);
        const auto exact = [&](const Hit& hit) { return Fold(hit.path) == folded; };
        const auto direct = [&](const Hit& hit) {
            const auto item = Fold(hit.path);
            return item.starts_with(below) && item.find(L'\\', below.size()) == item.npos;
        };
        const auto limit = static_cast<DWORD>(ResultLimit);
        auto page = send(contents_only ? L"path:\"" + folder + L"\"" :
            prefix + L"path:startwith:\"" + path + L"\"", limit, cancel);
        if (!page || cancel.requested()) return std::nullopt;
        std::optional<Hit> selected;
        if (!contents_only) {
            const auto found = std::ranges::find_if(page->items, exact);
            if (found != page->items.end()) selected = *found;
            if (!selected && page->total > page->items.size()) {
                auto only = send(prefix + L"wfn:path:\"" + path + L"\"", 1, cancel);
                if (!only || cancel.requested()) return std::nullopt;
                if (!only->items.empty()) selected = std::move(only->items.front());
            }
            if (selected && !selected->directory) return Matches{{std::move(*selected)}, 1};
        }
        if (contents_only || selected) {
            Matches result;
            if (selected) result.items.push_back(std::move(*selected));
            if (page->total > page->items.size() && !contents_only) {
                // The prefix may also match sibling folders. Count only this subtree.
                page = send(L"path:\"" + folder + L"\"", limit, cancel);
                if (!page || cancel.requested()) return std::nullopt;
            }
            if (page->total > page->items.size()) {
                auto children = send(L"parent:\"" + folder + L"\"", limit, cancel);
                if (!children || cancel.requested()) return std::nullopt;
                result.total = result.items.size() + page->total;
                for (auto& hit : children->items) {
                    if (result.items.size() == ResultLimit) break;
                    result.items.push_back(std::move(hit));
                }
                std::erase_if(page->items, direct);
            } else {
                std::erase_if(page->items, [&](const Hit& hit) {
                    const auto item = Fold(hit.path);
                    return item.size() <= below.size() || !item.starts_with(below);
                });
                result.total = result.items.size() + page->items.size();
                std::stable_partition(page->items.begin(), page->items.end(), direct);
            }
            for (auto& hit : page->items) {
                if (result.items.size() == ResultLimit) break;
                result.items.push_back(std::move(hit));
            }
            return result;
        }
        if (page->total > page->items.size()) {
            const auto leaf = path.substr(path.rfind(L'\\') + 1);
            page = send(L"parent:\"" + parent + L"\" startwith:\"" + leaf + L"\"", limit, cancel);
            if (!page || cancel.requested()) return std::nullopt;
        } else {
            const auto parent_key = Fold(parent);
            std::erase_if(page->items, [&](const Hit& hit) { return Fold(ParentPath(hit.path)) != parent_key; });
            page->total = page->items.size();
        }
        if (page->total || query.terms.empty()) return page;
    }
    if (query.terms.empty()) {
        return Matches{};
    }
    auto matches = send(query.everything_text(), static_cast<DWORD>(ResultLimit), cancel);
    if (!matches || cancel.requested()) {
        return std::nullopt;
    }
    // Everything's default sort is alphabetical. For broad searches fetch prefix matches too.
    if (matches->total > ResultLimit && query.terms.size() == 1 &&
        query.terms.front().field == Field::Name && query.terms.front().text.size() >= 2) {
        auto prefixes = send(query.everything_text(true), 24, cancel);
        if (prefixes) {
            for (auto& hit : prefixes->items) {
                if (std::none_of(matches->items.begin(), matches->items.end(),
                        [&](const Hit& existing) { return existing.path == hit.path; })) {
                    matches->items.push_back(std::move(hit));
                }
            }
        }
    }
    SortHits(matches->items, query);
    if (matches->items.size() > ResultLimit) {
        matches->items.resize(ResultLimit);
    }
    return matches;
}

std::optional<Matches> EverythingIndex::send(std::wstring_view expression, DWORD limit, Cancellation cancel) {
    if (!server_ || !reply_window_ || cancel.requested()) {
        return std::nullopt;
    }
    ++reply_id_;
    limit_ = limit;
    const RequestHeader header{HandleToULong(reply_window_), reply_id_, 0, 0, limit, FullPathAndName, SortByName};
    std::vector<std::byte> packet(sizeof(header) + (expression.size() + 1) * sizeof(wchar_t));
    std::memcpy(packet.data(), &header, sizeof(header));
    std::memcpy(packet.data() + sizeof(header), expression.data(), expression.size() * sizeof(wchar_t));

    COPYDATASTRUCT data{QueryUnicode, static_cast<DWORD>(packet.size()), packet.data()};
    DWORD_PTR accepted = 0;
    reply_.reset();
    pending_ = true;
    if (SendMessageTimeoutW(server_, WM_COPYDATA, reinterpret_cast<WPARAM>(reply_window_),
            reinterpret_cast<LPARAM>(&data), SMTO_ABORTIFHUNG | SMTO_ERRORONEXIT, DeliveryTimeout, &accepted) && accepted) {
        const auto deadline = std::chrono::steady_clock::now() + ReplyTimeout;
        while (!reply_ && !cancel.requested() && std::chrono::steady_clock::now() < deadline) {
            MsgWaitForMultipleObjectsEx(0, nullptr, 10, QS_ALLINPUT, MWMO_INPUTAVAILABLE);
            MSG message;
            while (PeekMessageW(&message, reply_window_, 0, 0, PM_REMOVE)) {
                DispatchMessageW(&message);
            }
        }
    }
    pending_ = false;
    return std::exchange(reply_, std::nullopt);
}

LRESULT CALLBACK EverythingIndex::WindowProc(HWND window, UINT message, WPARAM wparam, LPARAM lparam) {
    if (message == WM_NCCREATE) {
        const auto* create = reinterpret_cast<const CREATESTRUCTW*>(lparam);
        SetWindowLongPtrW(window, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(create->lpCreateParams));
    } else if (message == WM_COPYDATA && lparam) {
        auto* self = reinterpret_cast<EverythingIndex*>(GetWindowLongPtrW(window, GWLP_USERDATA));
        if (self) {
            try {
                return self->receive(*reinterpret_cast<const COPYDATASTRUCT*>(lparam));
            } catch (...) {
                return FALSE;
            }
        }
    }
    return DefWindowProcW(window, message, wparam, lparam);
}

LRESULT EverythingIndex::receive(const COPYDATASTRUCT& data) {
    constexpr DWORD MaxPacketSize = 8 * 1024 * 1024;
    if (!pending_ || data.dwData != reply_id_ || !data.lpData || data.cbData > MaxPacketSize) {
        return FALSE;
    }
    const std::span bytes(static_cast<const std::byte*>(data.lpData), data.cbData);
    ReplyHeader header;
    if (!Read(bytes, 0, header) || header.request_flags != FullPathAndName || header.count > limit_ ||
            header.count > header.total || header.offset != 0) {
        return FALSE;
    }
    const auto data_start = sizeof(header) + static_cast<std::size_t>(header.count) * sizeof(ReplyItem);
    Matches matches;
    matches.total = header.total;
    matches.items.reserve(header.count);
    for (DWORD i = 0; i < header.count; ++i) {
        ReplyItem item;
        DWORD length;
        if (!Read(bytes, sizeof(header) + i * sizeof(item), item) || item.offset < data_start ||
            !Read(bytes, item.offset, length) || length > 32767) {
            return FALSE;
        }
        const auto start = static_cast<std::size_t>(item.offset) + sizeof(length);
        const auto end = start + length * sizeof(wchar_t);
        wchar_t terminator;
        if (!Read(bytes, end, terminator) || terminator != L'\0') {
            return FALSE;
        }
        std::wstring path(length, L'\0');
        std::memcpy(path.data(), bytes.data() + start, end - start);
        if ((item.flags & 2) && path.size() == 2 && path[1] == L':') {
            path += L'\\';
        }
        if (!IsAbsolutePath(path) || path.find(L'\0') != std::wstring::npos) {
            continue;
        }
        const auto separator = path.find_last_of(L'\\');
        std::wstring name = separator + 1 < path.size() ? path.substr(separator + 1) : path;
        matches.items.push_back({std::move(name), std::move(path), (item.flags & FolderOrRoot) != 0});
    }
    reply_ = std::move(matches);
    return TRUE;
}

} // namespace palette
