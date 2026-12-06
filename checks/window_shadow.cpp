#include "window_shadow.hpp"

#include <dwmapi.h>
#include <algorithm>
#include <cstdio>
#include <future>
#include <thread>

namespace {

constexpr wchar_t FixtureClass[] = L"FileGleam.ShadowCheck";
LRESULT CALLBACK FixtureProc(HWND h, UINT msg, WPARAM w, LPARAM l) {
    if (msg == WM_NCCREATE)
        SetWindowLongPtrW(h, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(reinterpret_cast<CREATESTRUCTW*>(l)->lpCreateParams));
    if (msg == WM_PAINT) {
        PAINTSTRUCT ps{};
        const HDC dc = BeginPaint(h, &ps);
        SetDCBrushColor(dc, static_cast<COLORREF>(GetWindowLongPtrW(h,GWLP_USERDATA)));
        FillRect(dc,&ps.rcPaint,reinterpret_cast<HBRUSH>(GetStockObject(DC_BRUSH)));
        EndPaint(h,&ps);
        return 0;
    }
    if (msg == WM_MOUSEACTIVATE) return MA_NOACTIVATE;
    if (msg == WM_DESTROY) { PostQuitMessage(0); return 0; }
    return DefWindowProcW(h,msg,w,l);
}

HWND MakeFixture(const RECT& bounds, COLORREF color) {
    constexpr DWORD style = WS_EX_NOACTIVATE | WS_EX_TOPMOST | WS_EX_TOOLWINDOW;
    const auto h = CreateWindowExW(style,FixtureClass,L"",WS_POPUP,bounds.left,bounds.top,
        bounds.right-bounds.left,bounds.bottom-bounds.top,nullptr,nullptr,GetModuleHandleW(nullptr),
        reinterpret_cast<void*>(static_cast<ULONG_PTR>(color)));
    if (h) { ShowWindow(h,SW_SHOWNOACTIVATE); UpdateWindow(h); }
    return h;
}

// Sample only our own solid-color fixture. Never move the pointer, send a click or take focus.
bool CheckDesktop(RECT outer, bool dark) {
    using namespace palette;
    const BYTE background = dark ? 70 : 240;
    const COLORREF color = RGB(background,background,background);
    std::promise<HWND> started;
    std::jthread thread([&] {
        auto h = MakeFixture(outer,color);
        started.set_value(h);
        MSG m{};
        if (h) while (GetMessageW(&m,nullptr,0,0)>0) DispatchMessageW(&m);
    });
    const auto background_window = started.get_future().get();
    if (!background_window) return false;
    const auto previous = GetForegroundWindow();
    const RECT body{outer.left+38,outer.top+18,outer.right-38,outer.top+64};
    const auto owner = MakeFixture(body,color);
    WindowShadow shadow;
    const UINT dpi = owner ? GetDpiForWindow(owner) : 96;
    const int x = (body.left+body.right)/2, near_y = body.bottom+MulDiv(3,dpi,96), far_y = body.bottom+MulDiv(30,dpi,96);
    const auto sample = [&](int y) -> int {
        if (WindowFromPoint({x,y}) != background_window) return -1;
        HDC dc = GetDC(nullptr);
        const auto p = GetPixel(dc,x,y);
        ReleaseDC(nullptr,dc);
        return p==CLR_INVALID ? -1 : GetRValue(p);
    };
    DwmFlush();
    const int before = sample(near_y);
    if (owner) shadow.present(owner,body,MulDiv(15,dpi,96),dpi,255,dark);
    DwmFlush();
    const int near_value = sample(near_y), far_value = sample(far_y);
    const bool click_through = WindowFromPoint({x,near_y}) == background_window && WindowFromPoint({x,body.top+25}) == owner;
    const bool focus_unchanged = GetForegroundWindow() == previous;
    shadow.hide();
    DwmFlush();
    const int restored = sample(near_y);
    shadow.reset();
    if (owner) DestroyWindow(owner);
    PostMessageW(background_window,WM_CLOSE,0,0);
    thread.join();
    // Consume the main-thread quit message from the fixture before the second theme check.
    MSG m{}; PeekMessageW(&m,nullptr,WM_QUIT,WM_QUIT,PM_REMOVE);
    std::printf("theme=%s background=%d near=%d far=%d restored=%d hit_through=%d focus_unchanged=%d\n",
        dark?"dark":"light",before,near_value,far_value,restored,click_through,focus_unchanged);
    return before>=0 && near_value>=0 && near_value<far_value && far_value<before && restored==before && click_through && focus_unchanged;
}

} // namespace

int main() {
    SetThreadDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    WNDCLASSW wc{};
    wc.hInstance=GetModuleHandleW(nullptr); wc.lpfnWndProc=FixtureProc; wc.lpszClassName=FixtureClass;
    if (!RegisterClassW(&wc)) return 2;
    POINT cursor{}; GetCursorPos(&cursor);
    MONITORINFO mi{sizeof(mi)};
    if (!GetMonitorInfoW(MonitorFromPoint(cursor,MONITOR_DEFAULTTONEAREST),&mi)) return 2;
    const auto& area=mi.rcWork;
    // Choose the side furthest from the pointer.
    const LONG x=cursor.x>(area.left+area.right)/2 ? area.left+12 : area.right-242;
    const RECT outer{x,area.bottom-176,x+230,area.bottom-12};
    return CheckDesktop(outer,false) && CheckDesktop(outer,true) ? 0 : 1;
}
