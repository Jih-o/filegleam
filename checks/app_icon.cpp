#include <windows.h>
#include <objbase.h>
#include <shellapi.h>
#include "resource.h"

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <span>
#include <vector>

namespace {

struct Icon {
    HICON value = nullptr;
    ~Icon() { if (value) DestroyIcon(value); }
};

std::span<const BYTE> Resource(HMODULE module, WORD type, WORD id) {
    const auto info = FindResourceW(module, MAKEINTRESOURCEW(id), MAKEINTRESOURCEW(type));
    if (!info) return {};
    const auto data = LoadResource(module, info);
    const auto* bytes = static_cast<const BYTE*>(LockResource(data));
    if (!bytes) return {};
    return {bytes, SizeofResource(module, info)};
}

template<class T> T Read(const BYTE* p) {
    T value;
    std::memcpy(&value, p, sizeof(T));
    return value;
}

int Width(HICON icon) {
    ICONINFO info{};
    if (!icon || !GetIconInfo(icon, &info)) return 0;
    BITMAP bm{};
    if (info.hbmColor) {
        GetObjectW(info.hbmColor, sizeof(bm), &bm);
        DeleteObject(info.hbmColor);
    }
    if (info.hbmMask) DeleteObject(info.hbmMask);
    return bm.bmWidth == bm.bmHeight ? bm.bmWidth : 0;
}

std::uint64_t Pixels(HICON icon, int n, std::vector<DWORD>* capture = nullptr) {
    if (!icon || !n) return 0;
    BITMAPINFO format{};
    format.bmiHeader = {sizeof(BITMAPINFOHEADER), n, -n, 1, 32, BI_RGB};
    HDC dc = CreateCompatibleDC(nullptr);
    void* bits = nullptr;
    HBITMAP bmp = dc ? CreateDIBSection(dc, &format, DIB_RGB_COLORS, &bits, nullptr, 0) : nullptr;
    std::uint64_t hash = 0;
    if (bmp) {
        const auto previous = SelectObject(dc, bmp);
        auto* pixels = static_cast<DWORD*>(bits);
        std::fill_n(pixels, n*n, 0xffa8b5c1u);
        if (DrawIconEx(dc, 0, 0, icon, n, n, 0, nullptr, DI_NORMAL)) {
            GdiFlush();
            if ((pixels[0] & 0xffffffu) == 0xa8b5c1u && (pixels[n*n/2+n/2] & 0xffffffu) != 0xa8b5c1u) {
                hash = 14695981039346656037ull;
                for (int i = 0; i < n*n; ++i) hash = (hash ^ (pixels[i] & 0xffffffu)) * 1099511628211ull;
                if (capture) capture->assign(pixels, pixels+n*n);
            }
        }
        SelectObject(dc, previous);
        DeleteObject(bmp);
    }
    if (dc) DeleteDC(dc);
    return hash;
}

bool Check(HMODULE module, const wchar_t* exe, const wchar_t* ico, bool live) {
    std::ifstream file{std::filesystem::path(ico), std::ios::binary};
    const std::vector<BYTE> data(std::istreambuf_iterator<char>(file), {});
    const auto group = Resource(module, 14, IDI_PALETTE);
    constexpr std::array sizes{16,20,24,32,40,48,64,96,128,256};
    if (data.size() < 6 + sizes.size()*16 || group.size() < 6 + sizes.size()*14 ||
        std::memcmp(data.data(), group.data(), 6) || Read<WORD>(group.data()+4) != sizes.size()) return false;

    for (size_t i = 0; i < sizes.size(); ++i) {
        const int n = sizes[i];
        const BYTE* source = data.data()+6+16*i;
        const BYTE* entry = group.data()+6+14*i;
        const DWORD length = Read<DWORD>(source+8), offset = Read<DWORD>(source+12);
        const auto encoded = Resource(module, 3, Read<WORD>(entry+12));
        if (std::memcmp(source, entry, 12) || (entry[0] ? entry[0] : 256) != n ||
            (entry[1] ? entry[1] : 256) != n || Read<WORD>(entry+6) != 32 || offset > data.size() ||
            length > data.size()-offset || encoded.size() != length ||
            std::memcmp(encoded.data(),data.data()+offset,length)) {
            std::fprintf(stderr,"wrong resource at %d px\n", n);
            return false;
        }
        Icon expected{CreateIconFromResourceEx(const_cast<BYTE*>(encoded.data()), length, TRUE, 0x30000, n, n, 0)}, extracted;
        const auto hash = Pixels(expected.value,n);
        if (PrivateExtractIconsW(exe,0,n,n,&extracted.value,nullptr,1,0) != 1 ||
            Width(extracted.value) != n || !hash || Pixels(extracted.value,n) != hash) {
            std::fprintf(stderr,"Windows extraction failed at %d px\n", n);
            return false;
        }
    }
    const int traySize = GetSystemMetrics(SM_CXSMICON);
    const auto largeIcon = LoadIconW(module, MAKEINTRESOURCEW(IDI_PALETTE));
    const auto trayIcon = static_cast<HICON>(LoadImageW(module, MAKEINTRESOURCEW(IDI_PALETTE),
        IMAGE_ICON, traySize, GetSystemMetrics(SM_CYSMICON), LR_SHARED));
    std::vector<DWORD> trayPixels, shellPixels;
    const auto expectedTray = Pixels(trayIcon,traySize,&trayPixels);
    SHFILEINFOW info{};
    if (!SHGetFileInfoW(exe,0,&info,sizeof(info),SHGFI_ICON|SHGFI_SMALLICON)) return false;
    Icon shell{info.hIcon};
    const auto fromShell = Pixels(shell.value,traySize,&shellPixels);
    // The system image list can round premultiplied channels again. Check every channel and pixel.
    const bool sameArt = std::ranges::equal(trayPixels,shellPixels,[](DWORD a, DWORD b) {
        for (int shift : {0,8,16})
            if (std::abs(int((a >> shift) & 255u)-int((b >> shift) & 255u)) > 2) return false;
        return true;
    });
    if (!expectedTray || !fromShell || Width(trayIcon) != traySize || !sameArt || !largeIcon) {
        std::fprintf(stderr,"Shell or tray mismatch expected=%d tray=%d shell=%d tray_hash=%llx shell_hash=%llx\n",
            traySize,Width(trayIcon),Width(shell.value),expectedTray,fromShell);
        return false;
    }
    std::printf("ten_frames=pass transparent_corners=pass windows_extract=pass explorer=pass tray_resource=%dpx\n",traySize);
    if (live) {
        const HWND window = FindWindowW(L"FilePalette.MainWindow",nullptr);
        DWORD pid = 0;
        GetWindowThreadProcessId(window,&pid);
        const auto handle = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION,FALSE,pid);
        if (!handle) return false;
        std::wstring path(32768,L'\0');
        DWORD length = static_cast<DWORD>(path.size());
        const BOOL read = QueryFullProcessImageNameW(handle,0,path.data(),&length);
        CloseHandle(handle);
        if (!read || _wcsicmp(path.c_str(),exe)) return false;
        const auto actual = reinterpret_cast<HICON>(GetClassLongPtrW(window,GCLP_HICON));
        const int n = Width(largeIcon);
        if (!n || Width(actual) != n || Pixels(actual,n) != Pixels(largeIcon,n)) return false;
        NOTIFYICONIDENTIFIER id{sizeof(id)};
        id.hWnd = window;
        id.uID = 1;
        RECT rect{};
        const HRESULT hr = Shell_NotifyIconGetRect(&id,&rect);
        std::printf("running_icon=pass pid=%lu notification_icon_rect=%s\n",pid,SUCCEEDED(hr)?"available":"unavailable");
    }
    return true;
}

} // namespace

int wmain(int argc, wchar_t** argv) {
    if (argc != 3 && !(argc == 4 && std::wstring_view(argv[3]) == L"--live")) return 2;
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    if (FAILED(CoInitializeEx(nullptr,COINIT_APARTMENTTHREADED))) return 1;
    const auto module = LoadLibraryExW(argv[1],nullptr,LOAD_LIBRARY_AS_DATAFILE|LOAD_LIBRARY_AS_IMAGE_RESOURCE);
    const bool result = module && Check(module,argv[1],argv[2],argc==4);
    if (module) FreeLibrary(module);
    CoUninitialize();
    return result ? 0 : 1;
}
