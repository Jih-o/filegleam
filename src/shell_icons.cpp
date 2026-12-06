#include "shell_icons.hpp"

#include <commctrl.h>
#include <commoncontrols.h>
#include <shellapi.h>
#include <shlobj.h>
#include <wincodec.h>
#include <wrl/client.h>
#include <algorithm>
#include <condition_variable>
#include <deque>
#include <mutex>
#include <thread>
#include <unordered_map>

using Microsoft::WRL::ComPtr;

namespace palette {
namespace {

struct Request { std::wstring path; bool directory; };

std::shared_ptr<ShellIcon> ReadIcon(IWICImagingFactory* imaging, const Request& item, int list_size) {
    if (!imaging) return {};
    SHFILEINFOW info{};
    // The high byte is the Shell's overlay slot, including the shortcut arrow.
    const UINT flags = SHGFI_SYSICONINDEX | SHGFI_ICON | SHGFI_OVERLAYINDEX | SHGFI_ADDOVERLAYS;
    PIDLIST_ABSOLUTE pidl = nullptr;
    if (item.path.size() >= MAX_PATH) SHParseDisplayName(item.path.c_str(), nullptr, &pidl, 0, nullptr);
    const auto found = pidl ? SHGetFileInfoW(reinterpret_cast<LPCWSTR>(pidl), 0, &info, sizeof(info), flags | SHGFI_PIDL) :
        SHGetFileInfoW(item.path.c_str(), 0, &info, sizeof(info), flags);
    CoTaskMemFree(pidl);
    if (!found) {
        const DWORD attributes = item.directory ? FILE_ATTRIBUTE_DIRECTORY : FILE_ATTRIBUTE_NORMAL;
        if (!SHGetFileInfoW(item.path.c_str(), attributes, &info, sizeof(info),
                SHGFI_USEFILEATTRIBUTES | SHGFI_SYSICONINDEX | SHGFI_ICON)) return {};
    }
    HICON icon = info.hIcon;
    ComPtr<IImageList> list;
    if (list_size != SHIL_LARGE && SUCCEEDED(SHGetImageList(list_size, IID_PPV_ARGS(&list)))) {
        HICON sized = nullptr;
        const unsigned index = static_cast<unsigned>(info.iIcon);
        if (SUCCEEDED(list->GetIcon(index & 0x00ffffff, ILD_TRANSPARENT | INDEXTOOVERLAYMASK(index >> 24), &sized)) && sized) {
            if (icon) DestroyIcon(icon);
            icon = sized;
        }
    }
    if (!icon) return {};
    ComPtr<IWICBitmap> bitmap;
    const auto created = imaging->CreateBitmapFromHICON(icon, &bitmap);
    DestroyIcon(icon);
    ComPtr<IWICFormatConverter> converter;
    if (FAILED(created) || FAILED(imaging->CreateFormatConverter(&converter)) ||
        FAILED(converter->Initialize(bitmap.Get(), GUID_WICPixelFormat32bppPBGRA, WICBitmapDitherTypeNone,
            nullptr, 0, WICBitmapPaletteTypeCustom))) return {};
    auto result = std::make_shared<ShellIcon>();
    if (FAILED(converter->GetSize(&result->width, &result->height)) || !result->width || !result->height ||
        result->width > 512 || result->height > 512) return {};
    result->pixels.resize(static_cast<size_t>(result->width) * result->height);
    if (FAILED(converter->CopyPixels(nullptr, result->width * 4, static_cast<UINT>(result->pixels.size() * 4),
            reinterpret_cast<BYTE*>(result->pixels.data())))) return {};
    return result;
}

} // namespace

struct ShellIcons::State {
    HWND window;
    UINT message;
    std::mutex mutex;
    std::condition_variable changed;
    std::deque<Request> pending;
    std::vector<std::wstring> visible;
    std::unordered_map<std::wstring, std::shared_ptr<ShellIcon>> cache;
    std::deque<std::wstring> insertion_order;
    std::wstring loading;
    int list_size = SHIL_LARGE, loading_size = -1;
    unsigned revision = 0;

    State(HWND target, UINT ready) : window(target), message(ready) {}

    bool invalidate(const std::wstring& path) {
        const auto same_path = [&](const std::wstring& other) {
            return CompareStringOrdinal(other.c_str(), -1, path.c_str(), -1, TRUE) == CSTR_EQUAL;
        };
        auto found = std::ranges::find_if(insertion_order, same_path);
        if (found != insertion_order.end()) {
            cache.erase(*found);
            insertion_order.erase(found);
        }
        if (same_path(loading)) {
            ++revision;
            loading_size = -1;
        }
        return std::ranges::any_of(visible, same_path);
    }

    void run() {
        const auto initialized = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
        ComPtr<IWICImagingFactory> imaging;
        if (SUCCEEDED(initialized) &&
            FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&imaging)))) {
            imaging.Reset();
        }
        std::unique_lock lock(mutex);
        while (window) {
            changed.wait(lock, [&] { return !window || !pending.empty(); });
            if (!window) break;
            Request item = std::move(pending.front());
            pending.pop_front();
            loading = item.path;
            const int size = loading_size = list_size;
            const auto version = revision;
            lock.unlock();
            auto icon = ReadIcon(imaging.Get(), item, size);
            lock.lock();
            loading.clear();
            if (!window || version != revision) continue;
            if (insertion_order.size() >= 192) {
                auto victim = std::ranges::find_if(insertion_order, [&](const auto& path) {
                    return std::ranges::find(visible, path) == visible.end();
                });
                if (victim == insertion_order.end()) victim = insertion_order.begin();
                cache.erase(*victim);
                insertion_order.erase(victim);
            }
            insertion_order.push_back(item.path);
            cache.emplace(item.path, std::move(icon));
            if (std::ranges::find(visible, item.path) != visible.end()) PostMessageW(window, message, 0, 0);
        }
        lock.unlock();
        imaging.Reset();
        if (SUCCEEDED(initialized)) CoUninitialize();
    }
};

ShellIcons::ShellIcons(HWND window, UINT ready_message, UINT change_message) : state_(std::make_shared<State>(window, ready_message)) {
    if (change_message) {
        const SHChangeNotifyEntry desktop{nullptr, TRUE};
        notification_cookie_ = SHChangeNotifyRegister(window, SHCNRF_ShellLevel | SHCNRF_NewDelivery,
            SHCNE_ASSOCCHANGED | SHCNE_UPDATEITEM | SHCNE_UPDATEDIR | SHCNE_ATTRIBUTES | SHCNE_RENAMEITEM | SHCNE_RENAMEFOLDER,
            change_message, 1, &desktop);
    }
    std::thread([state = state_] { state->run(); }).detach();
}

ShellIcons::~ShellIcons() {
    if (notification_cookie_) SHChangeNotifyDeregister(notification_cookie_);
    std::lock_guard lock(state_->mutex);
    state_->window = nullptr;
    state_->changed.notify_one();
}

void ShellIcons::show(std::span<const Hit> page, int pixels) {
    const int size = pixels > 32 ? SHIL_EXTRALARGE : SHIL_LARGE;
    auto& s = *state_;
    std::lock_guard lock(s.mutex);
    if (s.list_size == size && std::ranges::equal(page, s.visible, {}, &Hit::path)) return;
    if (s.list_size != size) {
        ++s.revision;
        s.loading_size = -1;
        s.list_size = size;
        s.cache.clear();
        s.insertion_order.clear();
    }
    s.pending.clear();
    s.visible.clear();
    for (const auto& hit : page) {
        s.visible.push_back(hit.path);
        if (!s.cache.contains(hit.path) && (s.loading != hit.path || s.loading_size != size))
            s.pending.push_back({hit.path, hit.directory});
    }
    s.changed.notify_one();
}

bool ShellIcons::changed(WPARAM notification, LPARAM process) {
    PIDLIST_ABSOLUTE* items = nullptr;
    LONG events = 0;
    const auto handle = SHChangeNotification_Lock(reinterpret_cast<HANDLE>(notification),
        static_cast<DWORD>(process), &items, &events);
    if (!handle) return false;
    const bool all = (events & SHCNE_ASSOCCHANGED) != 0;
    std::vector<std::wstring> paths;
    if (items && !all) {
        const int count = events & (SHCNE_RENAMEITEM | SHCNE_RENAMEFOLDER) ? 2 : 1;
        std::wstring path(32768, L'\0');
        for (int i = 0; i < count; ++i)
            if (items[i] && SHGetPathFromIDListEx(items[i], path.data(), static_cast<DWORD>(path.size()), GPFIDL_DEFAULT))
                paths.emplace_back(path.c_str());
    }
    SHChangeNotification_Unlock(handle);
    auto& s = *state_;
    std::lock_guard lock(s.mutex);
    bool redraw = false;
    if (all) {
        ++s.revision;
        s.loading_size = -1;
        s.cache.clear();
        s.insertion_order.clear();
        redraw = true;
    } else {
        for (const auto& path : paths) redraw |= s.invalidate(path);
    }
    if (redraw) {
        s.visible.clear();
        s.pending.clear();
    }
    return redraw;
}

std::shared_ptr<const ShellIcon> ShellIcons::find(const std::wstring& path) const {
    std::lock_guard lock(state_->mutex);
    const auto it = state_->cache.find(path);
    return it == state_->cache.end() ? nullptr : it->second;
}

} // namespace palette
