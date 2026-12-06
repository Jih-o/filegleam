#include "shell_actions.hpp"

#include "search.hpp"
#include "shell_icons.hpp"

#include <shellapi.h>
#include <shldisp.h>
#include <shlobj.h>
#include <shlobj_core.h>
#include <shlguid.h>
#include <wrl/client.h>

#include <algorithm>
#include <cstring>

namespace palette {
namespace {

bool Elevated() {
    HANDLE token;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token)) {
        return true;
    }
    TOKEN_ELEVATION elevation{};
    DWORD size;
    const BOOL success = GetTokenInformation(token, TokenElevation, &elevation, sizeof(elevation), &size);
    CloseHandle(token);
    return !success || elevation.TokenIsElevated != 0;
}

bool OpenViaDesktopExplorer(const std::wstring& path) {
    using Microsoft::WRL::ComPtr;
    ComPtr<IShellWindows> windows;
    if (FAILED(CoCreateInstance(CLSID_ShellWindows, nullptr, CLSCTX_LOCAL_SERVER, IID_PPV_ARGS(&windows)))) {
        return false;
    }
    VARIANT empty{};
    ComPtr<IDispatch> desktop;
    long desktop_hwnd;
    if (windows->FindWindowSW(&empty, &empty, SWC_DESKTOP, &desktop_hwnd, SWFO_NEEDDISPATCH, &desktop) != S_OK) {
        return false;
    }
    ComPtr<IServiceProvider> services;
    ComPtr<IShellBrowser> browser;
    ComPtr<IShellView> view;
    ComPtr<IShellFolderViewDual> folder;
    ComPtr<IDispatch> application;
    ComPtr<IShellDispatch2> shell;
    if (FAILED(desktop.As(&services)) || FAILED(services->QueryService(SID_STopLevelBrowser, IID_PPV_ARGS(&browser))) ||
        FAILED(browser->QueryActiveShellView(&view)) || FAILED(view->GetItemObject(SVGIO_BACKGROUND, IID_PPV_ARGS(&folder))) ||
        FAILED(folder->get_Application(&application)) || FAILED(application.As(&shell))) {
        return false;
    }
    BSTR filename = SysAllocString(path.c_str());
    if (!filename) {
        return false;
    }
    const auto result = shell->ShellExecute(filename, empty, empty, empty, empty);
    SysFreeString(filename);
    return SUCCEEDED(result);
}

void SetDragImage(IDataObject* data, const ShellIcon& icon) {
    Microsoft::WRL::ComPtr<IDragSourceHelper2> helper;
    if (FAILED(CoCreateInstance(CLSID_DragDropHelper, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&helper)))) return;
    BITMAPINFO info{};
    info.bmiHeader = {sizeof(BITMAPINFOHEADER), static_cast<LONG>(icon.width), -static_cast<LONG>(icon.height),
        1, 32, BI_RGB};
    void* bits = nullptr;
    SHDRAGIMAGE image{};
    image.hbmpDragImage = CreateDIBSection(nullptr, &info, DIB_RGB_COLORS, &bits, nullptr, 0);
    if (!image.hbmpDragImage) return;
    // The Shell premultiplies the drag bitmap itself. The list caches premultiplied BGRA.
    std::transform(icon.pixels.begin(), icon.pixels.end(), static_cast<std::uint32_t*>(bits), [](std::uint32_t p) {
        const unsigned a = p >> 24;
        if (a == 0 || a == 255) return p;
        const auto channel = [p,a](int shift) { return (((p >> shift) & 255) * 255 + a / 2) / a; };
        return (a << 24) | (channel(16) << 16) | (channel(8) << 8) | channel(0);
    });
    image.sizeDragImage = {static_cast<LONG>(icon.width), static_cast<LONG>(icon.height)};
    image.ptOffset = {image.sizeDragImage.cx / 4, image.sizeDragImage.cy / 4};
    image.crColorKey = CLR_NONE;
    helper->SetFlags(DSH_ALLOWDROPDESCRIPTIONTEXT);
    if (FAILED(helper->InitializeFromBitmap(&image, data))) DeleteObject(image.hbmpDragImage);
}

} // namespace

bool OpenPath(HWND owner, const std::wstring& path) {
    if (!IsAbsolutePath(path)) {
        return false;
    }
    if (Elevated()) {
        return OpenViaDesktopExplorer(path);
    }
    const auto parent = std::wstring(ParentPath(path));
    SHELLEXECUTEINFOW shell{};
    shell.cbSize = sizeof(shell);
    shell.fMask = SEE_MASK_FLAG_NO_UI;
    shell.hwnd = owner;
    shell.lpFile = path.c_str();
    shell.lpDirectory = parent.empty() ? nullptr : parent.c_str();
    shell.nShow = SW_SHOWNORMAL;
    return ShellExecuteExW(&shell) != FALSE;
}

bool RevealPath(const std::wstring& path) {
    if (!IsAbsolutePath(path)) {
        return false;
    }
    PIDLIST_ABSOLUTE item = nullptr;
    if (FAILED(SHParseDisplayName(path.c_str(), nullptr, &item, 0, nullptr))) {
        return false;
    }
    const auto result = SHOpenFolderAndSelectItems(item, 0, nullptr, 0);
    CoTaskMemFree(item);
    return SUCCEEDED(result);
}

bool CopyText(HWND owner, const std::wstring& text) {
    const auto size = (text.size() + 1) * sizeof(wchar_t);
    HGLOBAL data = GlobalAlloc(GMEM_MOVEABLE, size);
    if (!data) {
        return false;
    }
    void* buffer = GlobalLock(data);
    if (!buffer) {
        GlobalFree(data);
        return false;
    }
    std::memcpy(buffer, text.c_str(), size);
    GlobalUnlock(data);

    bool copied = false;
    if (OpenClipboard(owner)) {
        copied = EmptyClipboard() && SetClipboardData(CF_UNICODETEXT, data);
        CloseClipboard();
    }
    if (!copied) {
        GlobalFree(data);
    }
    return copied;
}

HRESULT CreateFileCopyData(const std::wstring& path, IDataObject** result) {
    if (!result) return E_POINTER;
    *result = nullptr;
    if (!IsAbsolutePath(path)) return E_INVALIDARG;
    Microsoft::WRL::ComPtr<IShellItem> item;
    HRESULT hr = SHCreateItemFromParsingName(path.c_str(), nullptr, IID_PPV_ARGS(&item));
    if (FAILED(hr)) return hr;
    Microsoft::WRL::ComPtr<IDataObject> data;
    hr = item->BindToHandler(nullptr, BHID_DataObject, IID_PPV_ARGS(&data));
    if (FAILED(hr)) return hr;

    const auto format = static_cast<CLIPFORMAT>(RegisterClipboardFormatW(CFSTR_PREFERREDDROPEFFECT));
    FORMATETC effect{format, nullptr, DVASPECT_CONTENT, -1, TYMED_HGLOBAL};
    STGMEDIUM medium{};
    medium.tymed = TYMED_HGLOBAL;
    medium.hGlobal = GlobalAlloc(GMEM_MOVEABLE, sizeof(DWORD));
    if (!medium.hGlobal) return E_OUTOFMEMORY;
    auto* preferred = static_cast<DWORD*>(GlobalLock(medium.hGlobal));
    if (!preferred) { ReleaseStgMedium(&medium); return E_OUTOFMEMORY; }
    *preferred = DROPEFFECT_COPY;
    GlobalUnlock(medium.hGlobal);
    hr = data->SetData(&effect, &medium, TRUE);
    if (FAILED(hr)) ReleaseStgMedium(&medium);
    // The drop still allows only COPY if the handler rejects the preference.
    *result = data.Detach();
    return S_OK;
}

HRESULT DragFileCopy(HWND source, const std::wstring& path, const ShellIcon* icon) {
    Microsoft::WRL::ComPtr<IDataObject> data;
    const auto prepared = CreateFileCopyData(path, &data);
    if (FAILED(prepared)) return prepared;
    if (icon) SetDragImage(data.Get(), *icon);
    DWORD effect = DROPEFFECT_NONE;
    const auto result = SHDoDragDrop(source, data.Get(), nullptr, DROPEFFECT_COPY, &effect);
    return result == DRAGDROP_S_DROP && !(effect & DROPEFFECT_COPY) ? DRAGDROP_S_CANCEL : result;
}

} // namespace palette
