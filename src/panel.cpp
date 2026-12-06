#include "glass_window.hpp"
#include "hotkey.hpp"
#include "numeric_motion.hpp"
#include "panel_motion.hpp"
#include "panel_renderer.hpp"
#include "resource.h"
#include "search_worker.hpp"
#include "shell_actions.hpp"
#include "shell_icons.hpp"
#include "window_shadow.hpp"

#include <commctrl.h>
#include <dwmapi.h>
#include <objbase.h>
#include <roapi.h>
#include <shellapi.h>
#include <windowsx.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <memory>
#include <utility>

namespace palette {
namespace {

// Keep these identifiers so older shortcuts and binaries still share the same instance.
constexpr wchar_t WindowClass[] = L"FilePalette.MainWindow";
constexpr wchar_t InstanceMutex[] = L"Local\\FilePalette.SingleInstance";
constexpr wchar_t WindowTitle[] = L"FileGleam";
constexpr wchar_t SearchCue[] = L"검색";
constexpr UINT SearchReady = WM_APP + 1;
constexpr UINT TogglePanel = WM_APP + 2;
constexpr UINT TrayEvent = WM_APP + 3;
constexpr UINT ShowPanel = WM_APP + 4;
constexpr UINT RatesReady = WM_APP + 5;
constexpr UINT RenderFrame = WM_APP + 6;
constexpr UINT IconsReady = WM_APP + 7;
constexpr UINT ShellIconsChanged = WM_APP + 8;
constexpr UINT_PTR DebounceTimer = 1;
constexpr UINT_PTR RefreshTimer = 2;
constexpr UINT_PTR CopyFeedbackTimer = 3;
constexpr UINT_PTR CaretTimer = 4;
constexpr UINT_PTR MotionTimer = 5;
constexpr int AlternateHotkeyId = 1;
constexpr int SearchEditId = 100;
constexpr int ResultsListId = 101;
constexpr int QuickCopyId = 102;
constexpr int QuickValueId = 103;
constexpr int QuickDetailId = 104;
constexpr int TrayIconId = 1;
constexpr int MaxRows = 7;
constexpr int PanelWidth = 640;
constexpr int HeaderHeight = 60;
constexpr int FooterHeight = 28;
constexpr int RowHeight = 50;
constexpr int EmptyHeight = 61;
constexpr int DetailHeight = 38;
constexpr int AnswerRowHeight = 56;
constexpr wchar_t CopyLabel[] = L"결과 복사";

enum MenuAction { MenuShow = 200, MenuWinSpace, MenuQuit, MenuOpen, MenuReveal, MenuCopy };

struct Options {
    bool hidden = false;
    bool local = false;
    bool win_space = true;
    std::wstring root;
};

struct LayoutColors {
    COLORREF background = RGB(247, 247, 249);
    COLORREF line = RGB(197, 197, 203);
    COLORREF text = RGB(29, 29, 31);
    COLORREF secondary = RGB(70, 70, 78);
    COLORREF selected = RGB(217, 217, 223);
    COLORREF accent = RGB(0, 92, 193);
    COLORREF chip = RGB(231, 231, 236);
    COLORREF file = RGB(92, 104, 124);
    COLORREF folder = RGB(38, 119, 191);
    bool dark = false;
    bool high_contrast = false;
};

bool PersonalizationEnabled(const wchar_t* setting, bool fallback) {
    DWORD value = 0;
    DWORD size = sizeof(value);
    const auto result = RegGetValueW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize",
        setting, RRF_RT_REG_DWORD, nullptr, &value, &size);
    return result == ERROR_SUCCESS ? value != 0 : fallback;
}

LayoutColors GetColors(bool light_theme) {
    LayoutColors colors;
    if (!light_theme) {
        colors.background = RGB(38, 38, 42);
        colors.line = RGB(83, 83, 89);
        colors.text = RGB(247, 247, 249);
        colors.secondary = RGB(205, 205, 212);
        colors.selected = RGB(71, 71, 78);
        colors.accent = RGB(119, 180, 255);
        colors.chip = RGB(65, 65, 71);
        colors.file = RGB(191, 199, 214);
        colors.folder = RGB(124, 196, 255);
        colors.dark = true;
    }
    HIGHCONTRASTW contrast{sizeof(contrast)};
    if (SystemParametersInfoW(SPI_GETHIGHCONTRAST, sizeof(contrast), &contrast, 0) &&
        (contrast.dwFlags & HCF_HIGHCONTRASTON)) {
        colors.background = GetSysColor(COLOR_WINDOW);
        colors.text = GetSysColor(COLOR_WINDOWTEXT);
        colors.secondary = colors.text;
        colors.line = colors.text;
        colors.selected = GetSysColor(COLOR_HIGHLIGHT);
        colors.accent = colors.text;
        colors.chip = GetSysColor(COLOR_BTNFACE);
        colors.file = colors.text;
        colors.folder = colors.text;
        colors.high_contrast = true;
    }
    return colors;
}

std::wstring Number(std::uint64_t value) {
    auto text = std::to_wstring(value);
    for (auto position = static_cast<int>(text.size()) - 3; position > 0; position -= 3) {
        text.insert(static_cast<std::size_t>(position), 1, L',');
    }
    return text;
}

bool Ctrl() { return (GetKeyState(VK_CONTROL) & 0x8000) != 0; }
bool Shift() { return (GetKeyState(VK_SHIFT) & 0x8000) != 0; }

HICON LoadAppIcon(HINSTANCE instance, int width, int height) {
    if (const auto icon = LoadImageW(instance, MAKEINTRESOURCEW(IDI_PALETTE), IMAGE_ICON, width, height, LR_SHARED)) {
        return static_cast<HICON>(icon);
    }
    return static_cast<HICON>(LoadImageW(nullptr, IDI_APPLICATION, IMAGE_ICON, width, height, LR_SHARED));
}

class Panel {
public:
    explicit Panel(Options options) : options_(std::move(options)) {}

    bool create(HINSTANCE instance) {
        instance_ = instance;
        const auto icon = LoadAppIcon(instance, GetSystemMetrics(SM_CXICON), GetSystemMetrics(SM_CYICON));
        WNDCLASSW window_class{};
        window_class.style = CS_DBLCLKS;
        window_class.lpfnWndProc = WindowProc;
        window_class.hInstance = instance;
        window_class.hCursor = LoadCursorW(nullptr, IDC_ARROW);
        window_class.hIcon = icon;
        window_class.lpszClassName = WindowClass;
        if (!RegisterClassW(&window_class)) {
            return false;
        }

        window_ = CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_NOREDIRECTIONBITMAP, WindowClass, WindowTitle, WS_POPUP | WS_CLIPCHILDREN,
            CW_USEDEFAULT, CW_USEDEFAULT, PanelWidth, HeaderHeight, nullptr, nullptr, instance, this);
        if (!window_) {
            return false;
        }
        const DWM_WINDOW_CORNER_PREFERENCE corners = DWMWCP_DONOTROUND;
        DwmSetWindowAttribute(window_, DWMWA_WINDOW_CORNER_PREFERENCE, &corners, sizeof(corners));
        const COLORREF border = DWMWA_COLOR_NONE;
        DwmSetWindowAttribute(window_, DWMWA_BORDER_COLOR, &border, sizeof(border));
        composed_ = glass_.attach(window_);
        if (!composed_) use_layered_window();
        recolor();
        if (!options_.hidden || !tray_added_) {
            show();
        }
        return true;
    }

private:
    static LRESULT CALLBACK WindowProc(HWND window, UINT message, WPARAM wparam, LPARAM lparam) {
        if (message == WM_NCCREATE) {
            auto* self = static_cast<Panel*>(reinterpret_cast<CREATESTRUCTW*>(lparam)->lpCreateParams);
            self->window_ = window;
            SetWindowLongPtrW(window, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
        }
        if (auto* self = reinterpret_cast<Panel*>(GetWindowLongPtrW(window, GWLP_USERDATA))) {
            return self->dispatch(message, wparam, lparam);
        }
        return DefWindowProcW(window, message, wparam, lparam);
    }

    LRESULT dispatch(UINT message, WPARAM wparam, LPARAM lparam) {
        if (message == taskbar_created_ && message != 0) {
            add_tray_icon();
            return 0;
        }
        switch (message) {
        case WM_CREATE:
            return setup() ? 0 : -1;
        case WM_NCCALCSIZE:
            return 0;
        case WM_NCHITTEST: {
            POINT point{GET_X_LPARAM(lparam), GET_Y_LPARAM(lparam)};
            ScreenToClient(window_, &point);
            if (closing_) return HTTRANSPARENT;
            const LONG radius = displayed_radius_;
            const LONG dx = std::max({radius - point.x, 0L, point.x - (displayed_size_.cx - radius)});
            const LONG dy = std::max({radius - point.y, 0L, point.y - (displayed_size_.cy - radius)});
            if (dx * dx + dy * dy > radius * radius) return HTTRANSPARENT;
            if (point.y >= 0 && point.y < dip(HeaderHeight) && point.x < dip(50)) return HTCAPTION;
            return HTCLIENT;
        }
        case WM_LBUTTONDOWN:
            if (GET_Y_LPARAM(lparam) < dip(HeaderHeight)) SetFocus(edit_);
            return 0;
        case WM_MOUSEACTIVATE:
            if (closing_) return MA_NOACTIVATEANDEAT;
            break;
        case WM_ENTERSIZEMOVE:
            moving_ = true;
            return 0;
        case WM_EXITSIZEMOVE: {
            RECT rect{};
            GetWindowRect(window_, &rect);
            position_ = POINT{rect.left, rect.top};
            position_monitor_ = monitor_ = MonitorFromWindow(window_, MONITOR_DEFAULTTONEAREST);
            moving_ = false;
            layout();
            return 0;
        }
        case WM_WINDOWPOSCHANGED: {
            const auto* pos = reinterpret_cast<const WINDOWPOS*>(lparam);
            if (!(pos->flags & SWP_NOMOVE) && (moving_ || (pos->flags & SWP_NOSIZE)))
                shadow_.move_to({pos->x, pos->y});
            break;
        }
        case WM_SHOWWINDOW:
            if (!wparam) shadow_.hide();
            break;
        case WM_ERASEBKGND:
            return 1;
        case WM_PAINT:
            ValidateRect(window_, nullptr);
            if (!ticking_) request_frame();
            return 0;
        case RenderFrame:
            frame_pending_ = false;
            if (visible_) paint();
            return 0;
        case WM_SETTINGCHANGE:
        case WM_SYSCOLORCHANGE:
        case WM_THEMECHANGED:
        case WM_DWMCOMPOSITIONCHANGED:
            recolor();
            return 0;
        case WM_DPICHANGED:
            dpi_ = HIWORD(wparam);
            reload_fonts();
            layout();
            return 0;
        case WM_CTLCOLOREDIT: {
            const HDC dc = reinterpret_cast<HDC>(wparam);
            SetTextColor(dc, colors_.text);
            const COLORREF background = edit_background_.value_or(colors_.background);
            SetBkColor(dc, background);
            SetDCBrushColor(dc, background);
            return reinterpret_cast<LRESULT>(GetStockObject(DC_BRUSH));
        }
        case WM_CTLCOLORLISTBOX:
            return reinterpret_cast<LRESULT>(surface_brush_);
        case WM_DRAWITEM:
            if (wparam == ResultsListId || wparam == QuickCopyId) {
                if (!ticking_) request_frame();
                return TRUE;
            }
            break;
        case WM_ACTIVATE:
            if (LOWORD(wparam) == WA_INACTIVE && visible_ && !menu_open_ && !action_open_) {
                hide(true);
            }
            return 0;
        case WM_COMMAND:
            if (LOWORD(wparam) == SearchEditId && HIWORD(wparam) == EN_CHANGE) {
                changed();
            } else if (LOWORD(wparam) == QuickCopyId && HIWORD(wparam) == BN_CLICKED) {
                copy_answer();
            } else if (LOWORD(wparam) == ResultsListId) {
                if (HIWORD(wparam) == LBN_DBLCLK) {
                    act(MenuOpen);
                } else if (HIWORD(wparam) == LBN_SELCHANGE) {
                    selection_changed();
                }
            }
            return 0;
        case WM_CONTEXTMENU:
            if (reinterpret_cast<HWND>(wparam) == list_) {
                result_menu({GET_X_LPARAM(lparam), GET_Y_LPARAM(lparam)});
            }
            return 0;
        case WM_HOTKEY:
            if (wparam == AlternateHotkeyId) {
                toggle();
            }
            return 0;
        case TogglePanel:
            toggle();
            return 0;
        case ShowPanel:
            show();
            return 0;
        case SearchReady:
            receive_results();
            return 0;
        case IconsReady:
            request_frame();
            return 0;
        case ShellIconsChanged:
            if (icons_ && icons_->changed(wparam, lparam)) request_frame();
            return 0;
        case RatesReady:
            if (visible_ && !query_.empty()) submit();
            return 0;
        case WM_TIMER:
            if (wparam == DebounceTimer) {
                KillTimer(window_, DebounceTimer);
                submit();
            } else if (wparam == RefreshTimer && visible_) {
                submit();
            } else if (wparam == CopyFeedbackTimer) {
                reset_copy_label();
            } else if (wparam == CaretTimer) {
                caret_on_ = !caret_on_;
                request_frame();
            } else if (wparam == MotionTimer) {
                request_frame();
            }
            return 0;
        case TrayEvent:
            if (LOWORD(lparam) == WM_CONTEXTMENU) {
                tray_menu({GET_X_LPARAM(wparam), GET_Y_LPARAM(wparam)});
            } else if (LOWORD(lparam) == NIN_SELECT || LOWORD(lparam) == NIN_KEYSELECT ||
                       LOWORD(lparam) == WM_LBUTTONUP) {
                show();
            }
            return 0;
        case WM_CLOSE:
            if (tray_added_) {
                hide(true);
            } else {
                DestroyWindow(window_);
            }
            return 0;
        case WM_DESTROY:
            cleanup();
            PostQuitMessage(0);
            return 0;
        }
        return DefWindowProcW(window_, message, wparam, lparam);
    }

    bool setup() {
        if (!renderer_.initialize()) return false;
        dpi_ = GetDpiForWindow(window_);
        edit_ = CreateWindowExW(0, L"EDIT", L"", WS_CHILD | WS_VISIBLE | WS_TABSTOP | ES_AUTOHSCROLL,
            0, 0, 0, 0, window_, reinterpret_cast<HMENU>(static_cast<INT_PTR>(SearchEditId)), instance_, nullptr);
        list_ = CreateWindowExW(0, L"LISTBOX", nullptr, WS_CHILD | LBS_OWNERDRAWFIXED | LBS_HASSTRINGS |
            LBS_NOTIFY | LBS_NOINTEGRALHEIGHT, 0, 0, 0, 0, window_,
            reinterpret_cast<HMENU>(static_cast<INT_PTR>(ResultsListId)), instance_, nullptr);
        answer_value_ = CreateWindowExW(0, L"STATIC", L"", WS_CHILD | SS_LEFT | SS_NOPREFIX,
            0, 0, 0, 0, window_, reinterpret_cast<HMENU>(static_cast<INT_PTR>(QuickValueId)), instance_, nullptr);
        answer_detail_ = CreateWindowExW(0, L"STATIC", L"", WS_CHILD | SS_LEFT | SS_NOPREFIX,
            0, 0, 0, 0, window_, reinterpret_cast<HMENU>(static_cast<INT_PTR>(QuickDetailId)), instance_, nullptr);
        answer_copy_ = CreateWindowExW(0, L"BUTTON", CopyLabel, WS_CHILD | WS_TABSTOP | BS_OWNERDRAW,
            0, 0, 0, 0, window_, reinterpret_cast<HMENU>(static_cast<INT_PTR>(QuickCopyId)), instance_, nullptr);
        if (!edit_ || !list_ || !answer_value_ || !answer_detail_ || !answer_copy_) {
            return false;
        }
        SendMessageW(edit_, EM_SETLIMITTEXT, QueryLimit, 0);
        SendMessageW(edit_, EM_SETMARGINS, EC_LEFTMARGIN | EC_RIGHTMARGIN, 0);
        SendMessageW(edit_, EM_SETCUEBANNER, TRUE, reinterpret_cast<LPARAM>(SearchCue));
        SetWindowSubclass(edit_, EditProc, 1, reinterpret_cast<DWORD_PTR>(this));
        SetWindowSubclass(answer_value_, AnswerTextProc, QuickValueId, reinterpret_cast<DWORD_PTR>(this));
        SetWindowSubclass(answer_detail_, AnswerTextProc, QuickDetailId, reinterpret_cast<DWORD_PTR>(this));
        SetWindowSubclass(list_, ListProc, 1, reinterpret_cast<DWORD_PTR>(this));
        SetWindowSubclass(answer_copy_, CopyButtonProc, 1, reinterpret_cast<DWORD_PTR>(this));

        reload_fonts();
        taskbar_created_ = RegisterWindowMessageW(L"TaskbarCreated");
        add_tray_icon();
        alternate_available_ = RegisterHotKey(window_, AlternateHotkeyId, MOD_CONTROL | MOD_ALT | MOD_NOREPEAT, VK_SPACE) != FALSE;
        win_space_ = std::make_unique<WinSpaceHotkey>(window_, TogglePanel, options_.win_space);
        icons_ = std::make_unique<ShellIcons>(window_, IconsReady, ShellIconsChanged);
        search_ = std::make_unique<SearchWorker>(window_, SearchReady, RatesReady, options_.local, options_.root);
        search_->request({}, version_);
        return true;
    }

    void cleanup() {
        visible_ = false;
        shadow_.reset();
        cancel_result_press();
        icons_.reset();
        win_space_.reset();
        if (alternate_available_) {
            UnregisterHotKey(window_, AlternateHotkeyId);
        }
        if (tray_added_) {
            Shell_NotifyIconW(NIM_DELETE, &tray_);
        }
        search_.reset();
        if (edit_font_) DeleteObject(edit_font_);
        if (surface_brush_) DeleteObject(surface_brush_);
    }

    void add_tray_icon() {
        tray_ = {};
        tray_.cbSize = sizeof(tray_);
        tray_.hWnd = window_;
        tray_.uID = TrayIconId;
        tray_.uFlags = NIF_ICON | NIF_TIP | NIF_MESSAGE | NIF_SHOWTIP;
        tray_.uCallbackMessage = TrayEvent;
        tray_.hIcon = LoadAppIcon(instance_, GetSystemMetrics(SM_CXSMICON), GetSystemMetrics(SM_CYSMICON));
        wcscpy_s(tray_.szTip, WindowTitle);
        tray_added_ = Shell_NotifyIconW(NIM_ADD, &tray_) != FALSE;
        if (tray_added_) {
            tray_.uVersion = NOTIFYICON_VERSION_4;
            Shell_NotifyIconW(NIM_SETVERSION, &tray_);
        }
    }

    void tray_menu(POINT point) {
        HMENU menu = CreatePopupMenu();
        if (!menu) return;
        AppendMenuW(menu, MF_STRING, MenuShow, L"파일 검색 열기");
        const bool available = win_space_ && win_space_->available();
        AppendMenuW(menu, MF_STRING | (available ? MF_ENABLED : MF_GRAYED) |
            (available && win_space_->enabled() ? MF_CHECKED : MF_UNCHECKED), MenuWinSpace, L"Win + Space 사용");
        AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
        AppendMenuW(menu, MF_STRING, MenuQuit, L"종료");
        if (point.x == -1 && point.y == -1) GetCursorPos(&point);
        menu_open_ = true;
        SetForegroundWindow(window_);
        const UINT action = TrackPopupMenu(menu, TPM_RIGHTBUTTON | TPM_RETURNCMD, point.x, point.y, 0, window_, nullptr);
        menu_open_ = false;
        DestroyMenu(menu);
        PostMessageW(window_, WM_NULL, 0, 0);
        if (action == MenuShow) {
            show();
        } else if (action == MenuWinSpace && available) {
            win_space_->enable(!win_space_->enabled());
            InvalidateRect(window_, nullptr, FALSE);
        } else if (action == MenuQuit) {
            DestroyWindow(window_);
        }
    }

    void toggle() {
        if (visible_ && !closing_ && GetForegroundWindow() == window_) {
            hide(true);
        } else {
            show();
        }
    }

    void show() {
        if (dragging_file_) return;
        if (!visible_ || closing_) {
            const bool was_hidden = !visible_;
            const HWND focused = GetForegroundWindow();
            if (focused != window_) previous_window_ = focused;
            POINT cursor{};
            GetCursorPos(&cursor);
            monitor_ = focused && IsWindowVisible(focused) ? MonitorFromWindow(focused, MONITOR_DEFAULTTONEAREST) :
                MonitorFromPoint(cursor, MONITOR_DEFAULTTONEAREST);
            visible_ = true;
            closing_ = false;
            if (was_hidden) reveal_.snap(0);
            reveal_.to(1, MotionTime(), motion_enabled_ ? 300 : 0, Easing::Bounce);
            layout();
            paint();
            SetWindowPos(window_, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOSIZE | SWP_NOMOVE | SWP_SHOWWINDOW);
            SetTimer(window_, RefreshTimer, 900, nullptr);
            submit();
        }
        SetForegroundWindow(window_);
        SetFocus(edit_);
        reset_caret();
    }

    void hide(bool clear, bool restore_focus = true) {
        if (!visible_ || closing_ || dragging_file_) return;
        cancel_result_press();
        const bool restore = restore_focus && GetForegroundWindow() == window_;
        closing_ = true;
        clear_on_hide_ = clear;
        KillTimer(window_, DebounceTimer);
        KillTimer(window_, RefreshTimer);
        KillTimer(window_, CaretTimer);
        reveal_.to(0, MotionTime(), motion_enabled_ ? 150 : 0, Easing::Close);
        if (!motion_enabled_) finish_hide();
        else request_frame();
        if (restore && IsWindow(previous_window_) && IsWindowVisible(previous_window_)) {
            SetForegroundWindow(previous_window_);
        }
    }

    void finish_hide() {
        visible_ = closing_ = false;
        shadow_.hide();
        KillTimer(window_, MotionTimer);
        ticking_ = false;
        ShowWindow(window_, SW_HIDE);
        body_mix_.snap(1);
        result_focus_.snap(1);
        number_.clear();
        rate_number_.clear();
        count_number_.clear();
        if (icons_) icons_->show({}, dip(24));
        selection_y_.snap(-1);
        if (clear_on_hide_) SetWindowTextW(edit_, L"");
    }

    void transition_content() {
        if (!motion_enabled_ || !visible_ || closing_ || snapshot_pending_ || !IsWindowVisible(window_)) return;
        if (!previous_frame_.copy_from(frame_)) return;
        // Keep the live input and its caret out of the outgoing image.
        const auto size = previous_frame_.size();
        const RECT canvas{0, 0, size.cx, size.cy};
        RECT input{};
        if (IntersectRect(&input, &canvas, &last_edit_)) {
            const auto tint = previous_frame_.pixels()[0];
            for (LONG y = input.top; y < input.bottom; ++y)
                std::fill_n(previous_frame_.pixels() + y * size.cx + input.left, input.right - input.left, tint);
        }
        snapshot_pending_ = true;
        body_mix_.snap(0);
        body_mix_.to(1, MotionTime(), 160);
        request_frame();
    }

    int dip(int value) const { return MulDiv(value, dpi_, 96); }

    void layout() {
        MONITORINFO info{sizeof(info)};
        const auto monitor = monitor_ ? monitor_ : MonitorFromWindow(window_, MONITOR_DEFAULTTONEAREST);
        if (!GetMonitorInfoW(monitor, &info)) {
            return;
        }
        const auto& area = info.rcWork;
        const bool files = !query_.empty() && !answer_ && (!results_.items.empty() || !awaiting_);
        const auto room = static_cast<int>(area.bottom - area.top) - dip(HeaderHeight + FooterHeight + 40);
        const int rows = std::clamp(room / dip(RowHeight), 1, MaxRows);
        visible_rows_ = files ? std::min(static_cast<int>(results_.items.size()), rows) : 0;
        const int list_height = dip(RowHeight) * visible_rows_;
        width_ = std::min(dip(PanelWidth), static_cast<int>(area.right - area.left) - dip(24));
        const int answer_body = layout_header_and_answer();
        footer_top_ = dip(HeaderHeight) + (files ? (list_height ? list_height + dip(14) : dip(EmptyHeight)) : 0);
        const bool indexing = backend_ == Backend::Local && local_.ready_roots + local_.unavailable_roots < local_.total_roots;
        const bool backend_status = backend_ == Backend::Connecting || backend_ == Backend::Unavailable ||
            (backend_ == Backend::Local && (indexing || !local_.ready_roots));
        show_status_ = files && (!feedback_.empty() || backend_status || results_.total > results_.items.size());
        const int height = answer_ ? dip(HeaderHeight) + answer_body : footer_top_ + (show_status_ ? dip(FooterHeight) : 0);
        if (height != height_) transition_content();
        height_ = height;
        shape_radius_ = dip(height == dip(HeaderHeight) ? 28 : 23);
        const double now = MotionTime();
        const int duration = visible_ && IsWindowVisible(window_) && motion_enabled_ ? 235 : 0;
        panel_height_.to(static_cast<float>(height_), now, duration);
        corner_.to(static_cast<float>(shape_radius_), now, duration);
        canvas_height_ = std::max({canvas_height_, height_, static_cast<int>(std::ceil(panel_height_.at(now)))});
        const bool restored_position = position_ && position_monitor_ == monitor;
        const int x = restored_position ? std::clamp(static_cast<int>(position_->x), static_cast<int>(area.left),
            static_cast<int>(area.right) - width_) : area.left + (area.right - area.left - width_) / 2;
        const int preferred_y = restored_position ? position_->y : area.top + (area.bottom - area.top) * 27 / 100;
        anchor_ = {x, preferred_y};
        work_area_ = area;
        if (list_height) {
            MoveWindow(list_, dip(8), dip(HeaderHeight + 6), width_ - dip(16), list_height, TRUE);
            ShowWindow(list_, SW_SHOWNA);
        } else {
            ShowWindow(list_, SW_HIDE);
        }
        RedrawWindow(window_, nullptr, nullptr, RDW_INVALIDATE | RDW_ALLCHILDREN);
        request_frame();
    }

    std::wstring_view answer_prefix() const {
        return query_.ends_with(L'=') || query_.ends_with(L'＝') ? L"" : L"= ";
    }

    int layout_header_and_answer() {
        const int left = dip(54);
        const bool show_copy = answer_ && answer_->state == QuickState::Ready;
        const int right = width_ - dip(show_copy ? 93 : 22);
        const int edit_width = std::max(1, right - left);
        int value_left = dip(24);
        inline_answer_ = false;
        if (show_copy) {
            const auto input_width = NativeEditTextWidth(edit_);
            const auto value = std::wstring(answer_prefix()) + answer_->value;
            const int output_width = renderer_.text_width(TextStyle::Answer, value, dpi_);
            if (input_width && *input_width + output_width + dip(20) <= edit_width) {
                inline_answer_ = true;
                value_left = left + *input_width + dip(9);
            }
        }
        MoveWindow(edit_, left, (dip(HeaderHeight) - edit_height_) / 2, edit_width, edit_height_, TRUE);
        int body = 0;
        if (answer_) {
            const int value_top = inline_answer_ ? (dip(HeaderHeight) - edit_height_) / 2 : dip(HeaderHeight);
            const int value_right = inline_answer_ ? right : width_ - dip(24);
            const int value_height = inline_answer_ ? edit_height_ : dip(AnswerRowHeight);
            MoveWindow(answer_value_, value_left, value_top, std::max(1, value_right - value_left), value_height, TRUE);
            body = inline_answer_ ? 0 : value_height;
            MoveWindow(answer_detail_, dip(24), dip(HeaderHeight) + body, width_ - dip(48), dip(DetailHeight), TRUE);
            if (!answer_->detail.empty()) body += dip(DetailHeight);
            MoveWindow(answer_copy_, width_ - dip(77), dip(15), dip(62), dip(30), TRUE);
        }
        if (!show_copy && GetFocus() == answer_copy_) SetFocus(edit_);
        ShowWindow(answer_value_, answer_ ? SW_SHOWNA : SW_HIDE);
        ShowWindow(answer_detail_, answer_ && !answer_->detail.empty() ? SW_SHOWNA : SW_HIDE);
        ShowWindow(answer_copy_, show_copy ? SW_SHOWNA : SW_HIDE);
        EnableWindow(answer_copy_, show_copy && !awaiting_);
        return body;
    }

    void recolor() {
        colors_ = GetColors(PersonalizationEnabled(L"AppsUseLightTheme", true));
        if (colors_.high_contrast) shadow_.hide();
        BOOL enabled = TRUE;
        SystemParametersInfoW(SPI_GETCLIENTAREAANIMATION, 0, &enabled, 0);
        motion_enabled_ = enabled != FALSE;
        if (!motion_enabled_) {
            reveal_.snap(visible_ && !closing_ ? 1.f : 0.f);
            panel_height_.snap(static_cast<float>(height_));
            corner_.snap(static_cast<float>(shape_radius_));
            body_mix_.snap(1);
            result_focus_.snap(1);
            number_.finish();
            rate_number_.finish();
            count_number_.finish();
            selection_y_.snap(selection_y_.target());
        }
        const BOOL dark = colors_.dark;
        DwmSetWindowAttribute(window_, DWMWA_USE_IMMERSIVE_DARK_MODE, &dark, sizeof(dark));
        acrylic_ = composed_ && glass_.has_blur() && !colors_.high_contrast && PersonalizationEnabled(L"EnableTransparency", true);

        if (surface_brush_) DeleteObject(surface_brush_);
        surface_brush_ = CreateSolidBrush(colors_.background);
        RedrawWindow(window_, nullptr, nullptr, RDW_INVALIDATE | RDW_ALLCHILDREN);
        request_frame();
    }

    void reload_fonts() {
        const auto previous = edit_font_;
        edit_font_ = CreateFontW(-dip(24), 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
            OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, ANTIALIASED_QUALITY, DEFAULT_PITCH, L"Segoe UI");
        const HDC dc = GetDC(edit_);
        const auto old = SelectObject(dc, edit_font_);
        TEXTMETRICW metrics{};
        GetTextMetricsW(dc, &metrics);
        edit_height_ = std::max(dip(25), static_cast<int>(metrics.tmHeight));
        SelectObject(dc, old);
        ReleaseDC(edit_, dc);
        SendMessageW(edit_, WM_SETFONT, reinterpret_cast<WPARAM>(edit_font_), TRUE);
        SendMessageW(list_, LB_SETITEMHEIGHT, 0, dip(RowHeight));
        update_answer_controls();
        if (previous) DeleteObject(previous);
    }

    std::wstring status_text() const {
        if (!feedback_.empty()) return feedback_;
        if (backend_ == Backend::Connecting) return L"색인 연결 중";
        if (backend_ == Backend::Unavailable) return L"색인을 사용할 수 없습니다";
        if (backend_ == Backend::Everything) {
            if (query_.empty()) return L"Everything 연결됨";
            return Number(results_.total) + L"개 결과";
        }
        const auto source = local_.ntfs_roots ? L"NTFS 색인" : L"로컬 색인";
        if (local_.ready_roots + local_.unavailable_roots < local_.total_roots) {
            return std::wstring(source) + L" 중  ·  " + Number(local_.entries) + L"개";
        }
        if (!local_.ready_roots) return L"읽을 수 있는 드라이브가 없습니다";
        return std::wstring(source) + L"  ·  " + Number(query_.empty() ? local_.entries : results_.total) + L"개";
    }

    BYTE surface_opacity() const {
        if (!acrylic_) return 255;
        return colors_.dark ? 153 : 184;
    }

    void request_frame() {
        if (!visible_ || frame_pending_) return;
        frame_pending_ = PostMessageW(window_, RenderFrame, 0, 0) != FALSE;
    }

    void reset_caret() {
        caret_on_ = true;
        KillTimer(window_, CaretTimer);
        const UINT blink = GetCaretBlinkTime();
        if (!composing_ && visible_ && GetFocus() == edit_ && blink && blink != INFINITE)
            SetTimer(window_, CaretTimer, blink, nullptr);
        request_frame();
    }

    RECT control_rect(HWND control) const {
        RECT rect{};
        GetClientRect(control, &rect);
        MapWindowPoints(control, window_, reinterpret_cast<POINT*>(&rect), 2);
        return rect;
    }

    void use_layered_window() {
        const auto style = GetWindowLongPtrW(window_, GWL_EXSTYLE);
        SetWindowLongPtrW(window_, GWL_EXSTYLE, (style & ~WS_EX_NOREDIRECTIONBITMAP) | WS_EX_LAYERED);
        SetWindowPos(window_, nullptr, 0, 0, 0, 0, SWP_NOSIZE | SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE | SWP_FRAMECHANGED);
        composed_ = false;
        acrylic_ = false;
    }

    void draw_controls(double now) {
        if (!visible_rows_ || answer_) selection_y_.snap(-1);
        if (answer_) {
            auto value_rect = control_rect(answer_value_);
            const auto ink = inline_answer_ ? colors_.secondary : colors_.text;
            if (answer_->state == QuickState::Ready) {
                if (inline_answer_ && !answer_prefix().empty()) {
                    renderer_.text(value_rect, TextStyle::Answer, ink, answer_prefix());
                    value_rect.left += renderer_.text_width(TextStyle::Answer, answer_prefix(), dpi_);
                }
                draw_number(number_, value_rect, TextStyle::Answer, ink, answer_->value, 0, now);
            } else {
                number_.clear();
                renderer_.text(value_rect, TextStyle::Title, ink, answer_->value);
            }
            const auto rate = answer_->detail.find(L" = ");
            if (answer_->kind == QuickKind::Currency && answer_->state == QuickState::Ready && rate != std::wstring::npos)
                draw_number(rate_number_, control_rect(answer_detail_), TextStyle::Detail, colors_.secondary, answer_->detail, rate + 3, now);
            else {
                rate_number_.clear();
                renderer_.text(control_rect(answer_detail_), TextStyle::Detail, colors_.secondary, answer_->detail);
            }
            if (answer_->state == QuickState::Ready) {
                DRAWITEMSTRUCT button{};
                button.hwndItem = answer_copy_;
                button.rcItem = control_rect(answer_copy_);
                if (GetFocus() == answer_copy_) button.itemState |= ODS_FOCUS;
                if (!IsWindowEnabled(answer_copy_)) button.itemState |= ODS_DISABLED;
                if (SendMessageW(answer_copy_, BM_GETSTATE, 0, 0) & BST_PUSHED) button.itemState |= ODS_SELECTED;
                draw_copy_button(button);
            }
        } else if (visible_rows_) {
            const auto list = control_rect(list_);
            const int first = static_cast<int>(SendMessageW(list_, LB_GETTOPINDEX, 0, 0));
            if (icons_) {
                const std::span<const Hit> items(results_.items);
                const auto start = std::min(items.size(), static_cast<size_t>(std::max(0, first)));
                icons_->show(items.subspan(start, std::min(items.size() - start, static_cast<size_t>(visible_rows_))), dip(24));
            }
            const int selected = selected_index();
            if (selected >= first && selected < first + visible_rows_) {
                const float target = static_cast<float>((selected - first) * dip(RowHeight));
                if (selection_y_.target() < 0 || snapshot_pending_) selection_y_.snap(target);
                selection_y_.to(target, now, motion_enabled_ ? 115 : 0);
                const LONG y = list.top + std::lround(selection_y_.at(now));
                const auto color = colors_.high_contrast ? colors_.selected : colors_.dark ? RGB(255,255,255) : RGB(0,0,0);
                renderer_.rounded({list.left, y + dip(1), list.right, y + dip(RowHeight) - dip(1)}, 11.f, color,
                    colors_.high_contrast ? 1.f : colors_.dark ? .14f : .12f);
            } else selection_y_.snap(-1);
            for (int offset = 0; offset < visible_rows_; ++offset) {
                DRAWITEMSTRUCT row{};
                row.itemID = first + offset;
                if (first + offset == selected) row.itemState = ODS_SELECTED;
                row.rcItem = {list.left, list.top + offset * dip(RowHeight), list.right, list.top + (offset + 1) * dip(RowHeight)};
                draw_result(row);
            }
        }
    }

    void draw_number(RollingNumber& number, RECT bounds, TextStyle style, COLORREF color,
        std::wstring_view label, size_t start, double now) {
        number.draw(renderer_, bounds, style, color, label, start, dpi_, now, motion_enabled_, focus_regions_);
        if (number.active(now)) live_labels_.push_back(bounds);
    }

    void position_frame(float height, float scale, float radius, float reveal) {
        const SIZE size{std::max(1L, std::lround(width_ * scale)), std::max(1L, std::lround(height * scale))};
        const LONG x = std::clamp(anchor_.x + (width_ - size.cx) / 2, work_area_.left,
            std::max(work_area_.left, work_area_.right - size.cx));
        const LONG y = std::clamp(anchor_.y + std::lround((1 - scale) * dip(HeaderHeight) / 2 + (1 - reveal) * dip(7)),
            work_area_.top, std::max(work_area_.top, work_area_.bottom - size.cy));
        if (!laid_out_ || x != displayed_origin_.x || y != displayed_origin_.y ||
            size.cx != displayed_size_.cx || size.cy != displayed_size_.cy) {
            const UINT flags = SWP_NOACTIVATE | SWP_NOZORDER | (moving_ ? SWP_NOMOVE : 0) | (laid_out_ ? 0 : SWP_FRAMECHANGED);
            displayed_size_ = size;
            displayed_origin_ = {x, y};
            laid_out_ = true;
            SetWindowPos(window_, nullptr, x, y, size.cx, size.cy, flags);
        }
        displayed_radius_ = std::lround(radius * scale);
    }

    void present_shadow(BYTE opacity) {
        if (colors_.high_contrast) { shadow_.hide(); return; }
        RECT screen{};
        if (GetWindowRect(window_, &screen))
            shadow_.present(window_, screen, displayed_radius_, dpi_, opacity, colors_.dark);
    }

    void paint() {
        const double now = MotionTime();
        if (closing_ && !reveal_.active(now)) { finish_hide(); return; }
        const float reveal = reveal_.at(now);
        const float scale = .92f + .08f * reveal;
        const float opacity = std::clamp(reveal, 0.f, 1.f);
        const float height = panel_height_.at(now), radius = corner_.at(now);
        position_frame(height, scale, radius, reveal);
        if (!panel_height_.active(now) && !body_mix_.active(now)) canvas_height_ = height_;
        const RECT canvas{0, 0, width_, canvas_height_}, bounds{0, 0, width_, height_};
        if (!frame_.resize(width_, canvas_height_)) return;
        // Clip the paint, since resizing the edit control can scroll the expression.
        RECT edit = control_rect(edit_);
        if (inline_answer_) edit.right = control_rect(answer_value_).left;
        if (!composing_) RevealFittingEditText(edit_);
        const bool show_cue = !composing_ && !GetWindowTextLengthW(edit_);
        if (!renderer_.begin(canvas, dpi_, colors_.background, surface_opacity())) return;
        focus_regions_.clear();
        live_labels_.clear();
        if (!answer_) { number_.clear(); rate_number_.clear(); }
        if (answer_ || !show_status_) count_number_.clear();
        if (icons_ && (!visible_rows_ || answer_)) icons_->show({}, dip(24));
        draw_panel(bounds, now);
        draw_controls(now);
        if (show_cue) renderer_.text(edit, TextStyle::Input, colors_.secondary, SearchCue);
        if (!renderer_.present(frame_.dc(), canvas)) return;
        GdiFlush();
        if (visible_rows_ && !answer_ && result_focus_.active(now))
            frame_.soften(control_rect(list_), (1.f - result_focus_.at(now)) * 4.5f * dpi_ / 96.f);
        for (const auto& region : focus_regions_) frame_.soften(region.rect, region.sigma, frame_.pixels()[0]);
        if (body_mix_.active(now)) {
            frame_.blend_from(previous_frame_, body_mix_.at(now), edit, frame_.pixels()[0], live_labels_);
        }
        if (!show_cue) {
            PaintNativeEdit(frame_.dc(), edit, colors_.background, surface_opacity(), [&](HDC dc, COLORREF background) {
                const auto previous = std::exchange(edit_background_, background);
                SendMessageW(edit_, WM_PRINTCLIENT, reinterpret_cast<WPARAM>(dc), PRF_CLIENT);
                edit_background_ = previous;
            });
        }
        GdiFlush();
        if (caret_on_ && !closing_) frame_.draw_edit_caret(edit_, edit, dpi_, colors_.text, composing_);
        last_edit_ = edit;
        snapshot_pending_ = false;
        const bool moving = reveal_.active(now) || panel_height_.active(now) || corner_.active(now) ||
            body_mix_.active(now) || selection_y_.active(now) || result_focus_.active(now) ||
            number_.active(now) || rate_number_.active(now) || count_number_.active(now);
        if (moving && !ticking_) ticking_ = SetTimer(window_, MotionTimer, USER_TIMER_MINIMUM, nullptr) != 0;
        if (!moving && ticking_) { KillTimer(window_, MotionTimer); ticking_ = false; }
        const auto alpha = static_cast<BYTE>(std::lround(255 * opacity));
        if (composed_) {
            if (!glass_.present(frame_.pixels(), frame_.size(), height, radius, scale, opacity, acrylic_)) {
                use_layered_window();
                request_frame();
            } else present_shadow(alpha);
            return;
        }
        SIZE size = displayed_size_;
        if (!layered_frame_.resize(size.cx, size.cy)) return;
        const int source_height = std::max(1L, std::lround(height));
        SetStretchBltMode(layered_frame_.dc(), COLORONCOLOR);
        StretchBlt(layered_frame_.dc(), 0, 0, size.cx, size.cy, frame_.dc(), 0, 0, width_, source_height, SRCCOPY);
        GdiFlush();
        ClipRoundedFrame(layered_frame_, size, displayed_radius_);
        BLENDFUNCTION blend{AC_SRC_OVER, 0, alpha, AC_SRC_ALPHA};
        POINT origin{};
        if (UpdateLayeredWindow(window_, nullptr, nullptr, &size, layered_frame_.dc(), &origin, 0, &blend, ULW_ALPHA))
            present_shadow(alpha);
    }

    void draw_panel(const RECT& bounds, double now) {
        const RECT glyph{dip(17), 0, dip(44), dip(HeaderHeight)};
        if (answer_) {
            const bool calc = answer_->kind == QuickKind::Calculation;
            const auto fill = colors_.high_contrast ? GetSysColor(COLOR_HIGHLIGHT) :
                calc ? RGB(177, 82, 20) : RGB(40, 105, 181);
            const auto ink = colors_.high_contrast ? GetSysColor(COLOR_HIGHLIGHTTEXT) : RGB(255, 255, 255);
            renderer_.rounded({dip(18), dip(18), dip(43), dip(43)}, 6.f, fill);
            renderer_.text(glyph, TextStyle::SmallIcon, ink, calc ? L"\xE8EF" : L"\xE8AB", true);
        } else {
            renderer_.text(glyph, TextStyle::Icon, colors_.secondary, L"\xE721", true);
        }
        if (bounds.bottom > dip(HeaderHeight)) {
            const int divider = dip(HeaderHeight) - 1;
            renderer_.fill({dip(18), divider, width_ - dip(18), divider + 1}, colors_.line,
                colors_.high_contrast ? 1.f : .58f);
            if (!answer_) draw_file_state(bounds, now);
        }
    }

    void draw_file_state(const RECT& bounds, double now) {
        if (results_.items.empty()) {
            const bool building = backend_ == Backend::Connecting || (backend_ == Backend::Local && !local_.ready_roots &&
                local_.unavailable_roots < local_.total_roots);
            const auto text = awaiting_ || building ? L"검색 중…" : L"일치하는 파일이나 폴더가 없습니다";
            renderer_.text({dip(30), dip(HeaderHeight), width_ - dip(30), footer_top_}, TextStyle::Title, colors_.secondary, text);
        }
        if (list_ && visible_rows_ > 0 && static_cast<int>(results_.items.size()) > visible_rows_) {
            const int top = static_cast<int>(SendMessageW(list_, LB_GETTOPINDEX, 0, 0));
            const int count = static_cast<int>(results_.items.size());
            const int height = dip(RowHeight) * visible_rows_;
            const int thumb = std::max(dip(12), height * visible_rows_ / count);
            const int y = dip(HeaderHeight + 6) + (height - thumb) * top / (count - visible_rows_);
            renderer_.rounded({width_ - dip(7), y, width_ - dip(4), y + thumb}, 1.5f, colors_.secondary, .65f);
        }

        if (show_status_) {
            const RECT line{dip(24), footer_top_ - dip(3), width_ - dip(24), bounds.bottom - dip(3)};
            const auto status = status_text();
            const auto number = status.find_first_of(L"0123456789");
            if (number != std::wstring::npos)
                draw_number(count_number_, line, TextStyle::Detail, colors_.secondary, status, number, now);
            else {
                count_number_.clear();
                renderer_.text(line, TextStyle::Detail, colors_.secondary, status);
            }
        }
    }

    void draw_copy_button(const DRAWITEMSTRUCT& item) {
        const bool down = (item.itemState & ODS_SELECTED) != 0;
        const bool focused = (item.itemState & ODS_FOCUS) != 0;
        const bool disabled = (item.itemState & ODS_DISABLED) != 0;
        const auto fill = down ? colors_.selected : colors_.chip;
        const auto outline = focused || colors_.high_contrast ? std::optional(colors_.accent) : std::nullopt;
        renderer_.rounded(item.rcItem, 13.f, fill, colors_.high_contrast ? 1.f : .72f, outline);
        std::array<wchar_t, 32> label{};
        GetWindowTextW(item.hwndItem, label.data(), static_cast<int>(label.size()));
        const std::wstring_view caption = label.data();
        renderer_.text(item.rcItem, TextStyle::Detail, disabled ? colors_.secondary : colors_.text,
            caption == CopyLabel ? std::wstring_view(L"복사  ↵") : caption, true);
    }

    void draw_result(const DRAWITEMSTRUCT& row) {
        if (row.itemID >= results_.items.size()) return;
        const auto& item = results_.items[row.itemID];
        const auto rectangle = row.rcItem;
        const auto top = rectangle.top;
        const bool selected = (row.itemState & ODS_SELECTED) != 0;
        const bool contrast_selection = selected && colors_.high_contrast;
        const auto icon_color = contrast_selection ? GetSysColor(COLOR_HIGHLIGHTTEXT) : item.directory ? colors_.folder : colors_.file;
        const auto icon = icons_ ? icons_->find(item.path) : nullptr;
        const int icon_y = (top + rectangle.bottom - dip(24)) / 2;
        const RECT image{rectangle.left + dip(11), icon_y, rectangle.left + dip(11) + dip(24), icon_y + dip(24)};
        if (!icon || !renderer_.icon(image, icon))
            renderer_.text({rectangle.left + dip(9), top, rectangle.left + dip(38), rectangle.bottom}, TextStyle::Icon,
                icon_color, item.directory ? L"\xE8D5" : L"\xE8A5", true);
        const int left = rectangle.left + dip(46);
        const auto title_color = contrast_selection ? GetSysColor(COLOR_HIGHLIGHTTEXT) : colors_.text;
        const auto path_color = contrast_selection ? title_color : colors_.secondary;
        const int right = rectangle.right - dip(selected ? 41 : 14);
        renderer_.text({left, top + dip(3), right, top + dip(26)}, TextStyle::Title, title_color, item.name);
        const auto parent = ParentPath(item.path);
        renderer_.text({left, top + dip(25), right, top + dip(47)}, TextStyle::Path, path_color,
            parent.empty() ? std::wstring_view(item.path) : parent);
        if (selected) renderer_.text({right, top, rectangle.right - dip(9), rectangle.bottom}, TextStyle::Title,
            path_color, L"↵", true);
    }

    void changed() {
        cancel_result_press();
        query_.resize(static_cast<std::size_t>(GetWindowTextLengthW(edit_)) + 1);
        const auto count = GetWindowTextW(edit_, query_.data(), static_cast<int>(query_.size()));
        query_.resize(count);
        while (!query_.empty() && iswspace(query_.back())) query_.pop_back();
        query_.erase(0, query_.find_first_not_of(L" \t\r\n"));
        ++version_;
        feedback_.clear();
        reset_copy_label();
        awaiting_ = !query_.empty();
        if (query_.empty()) {
            answer_.reset();
            set_results({});
        }
        if (visible_) {
            SetTimer(window_, DebounceTimer, 24, nullptr);
        }
        layout();
    }

    void submit() {
        if (search_) search_->request(query_, version_);
    }

    void receive_results() {
        auto result = search_ ? search_->take_update() : std::nullopt;
        if (!result || result->version != version_ || closing_) return;
        const bool answer_changed = answer_ != result->answer;
        const bool same_numeric_view = answer_ && result->answer && answer_->state == QuickState::Ready &&
            result->answer->state == QuickState::Ready && answer_->kind == result->answer->kind;
        if ((answer_changed && !same_numeric_view) || results_.items != result->matches.items) transition_content();
        const bool resized = answer_changed || awaiting_ || (!result->answer && (backend_ != result->backend ||
            local_.ready_roots != result->local.ready_roots || local_.unavailable_roots != result->local.unavailable_roots ||
            results_.total != result->matches.total));
        const bool update_status = !result->answer && show_status_ && local_.entries != result->local.entries;
        if (!result->answer) {
            backend_ = result->backend;
            local_ = result->local;
        }
        if (answer_changed) {
            answer_ = std::move(result->answer);
            reset_copy_label();
            update_answer_controls();
        }
        awaiting_ = false;
        set_results(std::move(result->matches));
        if (resized) layout();
        if (update_status && !resized) InvalidateRect(window_, nullptr, FALSE);
    }

    void update_answer_controls() {
        if (!answer_) return;
        SetWindowTextW(answer_value_, answer_->value.c_str());
        SetWindowTextW(answer_detail_, answer_->detail.c_str());
    }

    void reset_copy_label() {
        KillTimer(window_, CopyFeedbackTimer);
        if (answer_copy_) set_copy_label(CopyLabel);
    }

    void set_copy_label(const wchar_t* label) {
        wchar_t current[24]{};
        GetWindowTextW(answer_copy_, current, static_cast<int>(std::size(current)));
        if (std::wstring_view(current) == label) return;
        transition_content();
        SetWindowTextW(answer_copy_, label);
        request_frame();
    }

    void copy_answer() {
        if (!answer_ || awaiting_ || answer_->state != QuickState::Ready) return;
        const bool copied = CopyText(window_, answer_->clipboard);
        set_copy_label(copied ? L"복사됨" : L"복사 실패");
        SetTimer(window_, CopyFeedbackTimer, 1600, nullptr);
        request_frame();
    }

    void set_results(Matches matches) {
        if (results_.items == matches.items) {
            results_.total = matches.total;
            return;
        }
        const auto position = selected_index();
        const int top = static_cast<int>(SendMessageW(list_, LB_GETTOPINDEX, 0, 0));
        const std::wstring path = position >= 0 ? results_.items[position].path : L"";
        const bool same_query = displayed_version_ == version_;
        const size_t old_start = std::min(results_.items.size(), static_cast<size_t>(std::max(0, top)));
        const size_t new_start = same_query ? std::min(old_start, matches.items.size()) : 0;
        const auto page = [](const std::vector<Hit>& items, size_t first) {
            return std::span<const Hit>(items).subspan(first, std::min(items.size() - first, static_cast<size_t>(MaxRows)));
        };
        if (!matches.items.empty() && !std::ranges::equal(page(results_.items, old_start), page(matches.items, new_start)) &&
            motion_enabled_ && visible_ && !closing_) {
            result_focus_.snap(0);
            result_focus_.to(1, MotionTime(), 265, Easing::Close);
        }
        displayed_version_ = version_;
        results_ = std::move(matches);
        SendMessageW(list_, WM_SETREDRAW, FALSE, 0);
        SendMessageW(list_, LB_RESETCONTENT, 0, 0);
        int index = 0;
        for (std::size_t i = 0; i < results_.items.size(); ++i) {
            const auto& item = results_.items[i];
            const auto label = item.name + L" — " + item.path;
            SendMessageW(list_, LB_ADDSTRING, 0, reinterpret_cast<LPARAM>(label.c_str()));
            if (same_query && item.path == path) index = static_cast<int>(i);
        }
        if (!results_.items.empty()) {
            SendMessageW(list_, LB_SETCURSEL, index, 0);
        }
        SendMessageW(list_, WM_SETREDRAW, TRUE, 0);
        layout();
        if (!results_.items.empty()) {
            const int last = std::max(0, static_cast<int>(results_.items.size()) - visible_rows_);
            const int first = same_query && index >= top && index < top + visible_rows_ ? top :
                std::max(0, index - visible_rows_ + 1);
            SendMessageW(list_, LB_SETTOPINDEX, std::clamp(first, 0, last), 0);
        }
        InvalidateRect(list_, nullptr, FALSE);
    }

    int selected_index() const {
        const int index = static_cast<int>(SendMessageW(list_, LB_GETCURSEL, 0, 0));
        return index >= 0 && index < static_cast<int>(results_.items.size()) ? index : -1;
    }

    void selection_changed() {
        if (!menu_open_) SetFocus(edit_);
        request_frame();
    }

    int result_at(LPARAM position) const {
        const auto hit = SendMessageW(list_, LB_ITEMFROMPOINT, 0, position);
        const int index = LOWORD(hit);
        RECT row{};
        const POINT point{GET_X_LPARAM(position), GET_Y_LPARAM(position)};
        if (HIWORD(hit) || index >= static_cast<int>(results_.items.size()) ||
            SendMessageW(list_, LB_GETITEMRECT, index, reinterpret_cast<LPARAM>(&row)) == LB_ERR || !PtInRect(&row, point))
            return -1;
        return index;
    }

    void cancel_result_press() {
        if (!pressed_result_) return;
        pressed_result_.reset();
        if (GetCapture() == list_) ReleaseCapture();
    }

    void press_result(LPARAM position, bool double_click) {
        cancel_result_press();
        const int index = result_at(position);
        if (index < 0 || awaiting_ || closing_ || dragging_file_ || answer_ || !visible_rows_) return;
        SendMessageW(list_, LB_SETCURSEL, index, 0);
        selection_changed();
        if (double_click) {
            act(MenuOpen);
            return;
        }
        POINT origin{GET_X_LPARAM(position), GET_Y_LPARAM(position)};
        ClientToScreen(list_, &origin);
        pressed_result_.emplace(ResultPress{origin, results_.items[index].path});
        SetCapture(list_);
        if (GetCapture() != list_) pressed_result_.reset();
    }

    void move_result_press(WPARAM buttons, LPARAM position) {
        if (!(buttons & MK_LBUTTON) || GetCapture() != list_) { cancel_result_press(); return; }
        POINT point{GET_X_LPARAM(position), GET_Y_LPARAM(position)};
        ClientToScreen(list_, &point);
        if (std::abs(point.x - pressed_result_->origin.x) < std::max(1, GetSystemMetricsForDpi(SM_CXDRAG, dpi_)) &&
            std::abs(point.y - pressed_result_->origin.y) < std::max(1, GetSystemMetricsForDpi(SM_CYDRAG, dpi_))) return;

        // Refreshes may reorder rows between mouse-down and leaving the drag threshold.
        const auto path = std::move(pressed_result_->path);
        const auto version = version_;
        const auto icon = icons_ ? icons_->find(path) : nullptr;
        dragging_file_ = true;
        cancel_result_press();
        const auto result = DragFileCopy(list_, path, icon.get());
        dragging_file_ = false;
        if (!IsWindow(window_) || !visible_ || version_ != version) return;
        if (result == DRAGDROP_S_DROP) hide(true, false);
        else if (FAILED(result)) {
            transition_content();
            feedback_ = L"이 항목을 드래그할 수 없습니다";
            layout();
        }
    }

    void select_next(int offset) {
        if (results_.items.empty()) return;
        const int next = std::clamp(selected_index() + offset, 0, static_cast<int>(results_.items.size()) - 1);
        SendMessageW(list_, LB_SETCURSEL, next, 0);
        const int top = static_cast<int>(SendMessageW(list_, LB_GETTOPINDEX, 0, 0));
        if (next < top || next >= top + visible_rows_) {
            SendMessageW(list_, LB_SETTOPINDEX, offset < 0 ? next : next - visible_rows_ + 1, 0);
        }
        selection_changed();
    }

    void act(UINT action) {
        const int index = selected_index();
        if (awaiting_ || dragging_file_ || index < 0) return;
        const auto path = results_.items[index].path;
        action_open_ = true;
        const bool success = action == MenuOpen ? OpenPath(window_, path) :
            action == MenuReveal ? RevealPath(path) : CopyText(window_, path);
        action_open_ = false;
        if (success && action != MenuCopy) {
            hide(true);
        } else {
            transition_content();
            feedback_ = success ? L"경로를 복사했습니다" :
                action == MenuCopy ? L"경로를 복사할 수 없습니다" : L"파일을 열 수 없습니다";
            layout();
        }
    }

    void result_menu(POINT point) {
        if (selected_index() < 0 || awaiting_) return;
        HMENU menu = CreatePopupMenu();
        if (!menu) return;
        if (point.x == -1 && point.y == -1) GetCursorPos(&point);
        AppendMenuW(menu, MF_STRING, MenuOpen, L"열기\tEnter");
        AppendMenuW(menu, MF_STRING, MenuReveal, L"파일 탐색기에서 보기\tCtrl+Enter");
        AppendMenuW(menu, MF_STRING, MenuCopy, L"경로 복사\tCtrl+Shift+C");
        menu_open_ = true;
        const UINT action = TrackPopupMenu(menu, TPM_RIGHTBUTTON | TPM_RETURNCMD, point.x, point.y, 0, window_, nullptr);
        menu_open_ = false;
        DestroyMenu(menu);
        if (action) act(action);
    }

    static LRESULT CALLBACK AnswerTextProc(HWND window, UINT message, WPARAM wparam, LPARAM lparam, UINT_PTR, DWORD_PTR state) {
        auto& self = *reinterpret_cast<Panel*>(state);
        if (message == WM_ERASEBKGND) return 1;
        if (message == WM_PAINT) {
            ValidateRect(window, nullptr);
            if (!self.ticking_) self.request_frame();
            return 0;
        }
        const auto result = DefSubclassProc(window, message, wparam, lparam);
        if (message == WM_SETTEXT || message == WM_ENABLE || message == WM_UPDATEUISTATE) self.request_frame();
        return result;
    }

    static LRESULT CALLBACK EditProc(HWND window, UINT message, WPARAM wparam, LPARAM lparam, UINT_PTR, DWORD_PTR state) {
        auto& self = *reinterpret_cast<Panel*>(state);
        if (message == WM_PRINTCLIENT) return DefSubclassProc(window, message, wparam, lparam);
        if (message == WM_ERASEBKGND) return 1;
        if (message == WM_PAINT) {
            ValidateRect(window, nullptr);
            if (!self.ticking_) self.request_frame();
            return 0;
        }
        if (message == WM_IME_STARTCOMPOSITION) {
            self.composing_ = true;
        } else if (message == WM_IME_ENDCOMPOSITION || message == WM_KILLFOCUS) {
            self.composing_ = false;
        } else if (message == WM_KEYDOWN && !self.composing_) {
            switch (wparam) {
            case VK_ESCAPE: self.hide(true); return 0;
            case VK_DOWN: self.select_next(1); return 0;
            case VK_UP: self.select_next(-1); return 0;
            case VK_NEXT: self.select_next(self.visible_rows_); return 0;
            case VK_PRIOR: self.select_next(-self.visible_rows_); return 0;
            case VK_RETURN:
                if (self.answer_) self.copy_answer();
                else self.act(Ctrl() ? MenuReveal : MenuOpen);
                return 0;
            case VK_TAB:
                if (IsWindowVisible(self.answer_copy_) && IsWindowEnabled(self.answer_copy_)) {
                    SetFocus(self.answer_copy_);
                    return 0;
                }
                break;
            case 'R': if (Ctrl()) { self.act(MenuReveal); return 0; } break;
            case 'C':
                if (Ctrl() && Shift()) {
                    if (self.answer_) self.copy_answer();
                    else self.act(MenuCopy);
                    return 0;
                }
                break;
            }
        } else if (message == WM_CHAR && !self.composing_ &&
            (wparam == VK_ESCAPE || wparam == VK_RETURN || wparam == 0x12 || (wparam == 3 && Shift()) ||
                (wparam == VK_TAB && self.answer_))) {
            return 0;
        }
        const auto result = DefSubclassProc(window, message, wparam, lparam);
        if (message == WM_CHAR || message == WM_KEYDOWN || message == WM_SETTEXT ||
            message == WM_SETFOCUS || message == WM_KILLFOCUS || message == WM_PASTE || message == WM_CUT ||
            message == WM_CLEAR || message == WM_UNDO || message == EM_SETSEL || message == EM_REPLACESEL ||
            message == WM_LBUTTONDOWN || message == WM_LBUTTONUP || message == WM_LBUTTONDBLCLK ||
            (message == WM_MOUSEMOVE && (wparam & MK_LBUTTON)) ||
            message == WM_IME_STARTCOMPOSITION || message == WM_IME_COMPOSITION || message == WM_IME_ENDCOMPOSITION) {
            self.reset_caret();
        }
        return result;
    }

    static LRESULT CALLBACK ListProc(HWND window, UINT message, WPARAM wparam, LPARAM lparam, UINT_PTR, DWORD_PTR state) {
        auto& self = *reinterpret_cast<Panel*>(state);
        switch (message) {
        case WM_LBUTTONDOWN:
        case WM_LBUTTONDBLCLK:
            self.press_result(lparam, message == WM_LBUTTONDBLCLK);
            return 0;
        case WM_MOUSEMOVE:
            if (self.pressed_result_) { self.move_result_press(wparam, lparam); return 0; }
            break;
        case WM_LBUTTONUP:
            if (self.pressed_result_) { self.cancel_result_press(); return 0; }
            break;
        case WM_CAPTURECHANGED:
            self.pressed_result_.reset();
            break;
        case WM_CANCELMODE:
        case WM_RBUTTONDOWN:
            self.cancel_result_press();
            break;
        }
        if (message == WM_MOUSEWHEEL || message == WM_MOUSEHWHEEL) {
            const int current = static_cast<int>(SendMessageW(window, LB_GETTOPINDEX, 0, 0));
            self.wheel_delta_ += GET_WHEEL_DELTA_WPARAM(wparam);
            const int notches = self.wheel_delta_ / WHEEL_DELTA;
            self.wheel_delta_ %= WHEEL_DELTA;
            const int last = std::max(0, static_cast<int>(self.results_.items.size()) - self.visible_rows_);
            SendMessageW(window, LB_SETTOPINDEX, std::clamp(current - notches * 3, 0, last), 0);
            self.request_frame();
            return 0;
        }
        if (message == WM_RBUTTONDOWN) {
            const auto item = SendMessageW(window, LB_ITEMFROMPOINT, 0, lparam);
            if (!HIWORD(item)) {
                SendMessageW(window, LB_SETCURSEL, LOWORD(item), 0);
            }
        }
        return DefSubclassProc(window, message, wparam, lparam);
    }

    static LRESULT CALLBACK CopyButtonProc(HWND window, UINT message, WPARAM wparam, LPARAM lparam, UINT_PTR, DWORD_PTR state) {
        auto& self = *reinterpret_cast<Panel*>(state);
        if (message == WM_KEYDOWN) {
            if (wparam == VK_RETURN) { self.copy_answer(); return 0; }
            if (wparam == VK_ESCAPE) { self.hide(true); return 0; }
            if (wparam == VK_TAB) { SetFocus(self.edit_); return 0; }
        } else if (message == WM_CHAR && (wparam == VK_RETURN || wparam == VK_ESCAPE || wparam == VK_TAB)) {
            return 0;
        }
        const auto result = DefSubclassProc(window, message, wparam, lparam);
        if (message == WM_SETFOCUS || message == WM_KILLFOCUS || message == BM_SETSTATE ||
            message == WM_LBUTTONDOWN || message == WM_LBUTTONUP || message == WM_ENABLE) self.request_frame();
        return result;
    }

    Options options_;
    HINSTANCE instance_ = nullptr;
    HWND window_ = nullptr;
    HWND previous_window_ = nullptr;
    HWND edit_ = nullptr;
    HWND list_ = nullptr;
    HWND answer_value_ = nullptr;
    HWND answer_detail_ = nullptr;
    HWND answer_copy_ = nullptr;
    HMONITOR monitor_ = nullptr;
    HMONITOR position_monitor_ = nullptr;
    std::optional<POINT> position_;
    HBRUSH surface_brush_ = nullptr;
    PanelRenderer renderer_;
    GlassWindow glass_;
    WindowShadow shadow_;
    FrameBitmap frame_;
    FrameBitmap previous_frame_, layered_frame_;
    MotionValue reveal_, panel_height_, corner_, body_mix_{1}, selection_y_{-1};
    MotionValue result_focus_{1};
    RollingNumber number_, rate_number_, count_number_;
    std::vector<FocusRegion> focus_regions_;
    std::vector<RECT> live_labels_;
    RECT work_area_{}, last_edit_{};
    POINT anchor_{}, displayed_origin_{};
    SIZE displayed_size_{};
    int displayed_radius_ = 0, canvas_height_ = 0;
    bool motion_enabled_ = true, ticking_ = false, closing_ = false, clear_on_hide_ = false, snapshot_pending_ = false;
    HFONT edit_font_ = nullptr;
    std::optional<COLORREF> edit_background_;
    int dpi_ = 96;
    int width_ = PanelWidth;
    int height_ = HeaderHeight;
    int shape_radius_ = 0;
    int edit_height_ = 30;
    int footer_top_ = HeaderHeight;
    int visible_rows_ = 0;
    int wheel_delta_ = 0;
    bool visible_ = false;
    bool menu_open_ = false;
    bool action_open_ = false;
    struct ResultPress { POINT origin; std::wstring path; };
    std::optional<ResultPress> pressed_result_;
    bool dragging_file_ = false;
    bool laid_out_ = false;
    bool inline_answer_ = false;
    bool show_status_ = false;
    bool moving_ = false;
    bool composing_ = false;
    bool awaiting_ = false;
    bool tray_added_ = false;
    bool alternate_available_ = false;
    bool acrylic_ = false;
    bool composed_ = false;
    bool frame_pending_ = false;
    bool caret_on_ = true;
    UINT taskbar_created_ = 0;
    NOTIFYICONDATAW tray_{};
    LayoutColors colors_;
    std::uint64_t version_ = 0;
    std::uint64_t displayed_version_ = 0;
    std::wstring query_;
    std::wstring feedback_;
    Backend backend_ = Backend::Connecting;
    LocalStatus local_;
    Matches results_;
    std::optional<QuickAnswer> answer_;
    std::unique_ptr<WinSpaceHotkey> win_space_;
    std::unique_ptr<SearchWorker> search_;
    std::unique_ptr<ShellIcons> icons_;
};

Options ReadOptions() {
    Options options;
    int count = 0;
    if (auto* args = CommandLineToArgvW(GetCommandLineW(), &count)) {
        for (int i = 1; i < count; ++i) {
            const std::wstring_view arg = args[i];
            if (arg == L"--hidden") {
                options.hidden = true;
            } else if (arg == L"--local") {
                options.local = true;
            } else if (arg == L"--alternate-hotkey") {
                options.win_space = false;
            } else if (arg == L"--root" && i + 1 < count) {
                std::wstring_view root = args[++i];
                if (IsAbsolutePath(root)) {
                    while (root.size() > 3 && root.back() == L'\\') root.remove_suffix(1);
                    options.root = root;
                    options.local = true;
                }
            }
        }
        LocalFree(args);
    }
    return options;
}

int RunPanel(HINSTANCE instance, Options options) {
    INITCOMMONCONTROLSEX controls{sizeof(controls), ICC_STANDARD_CLASSES};
    InitCommonControlsEx(&controls);
    Panel panel(std::move(options));
    if (!panel.create(instance)) {
        MessageBoxW(nullptr, L"파일 검색창을 시작할 수 없습니다.", WindowTitle, MB_ICONERROR);
        return 1;
    }
    MSG message{};
    int status;
    while ((status = GetMessageW(&message, nullptr, 0, 0)) > 0) {
        TranslateMessage(&message);
        DispatchMessageW(&message);
    }
    return status < 0 ? 1 : static_cast<int>(message.wParam);
}

} // namespace
} // namespace palette

int WINAPI wWinMain(HINSTANCE instance, HINSTANCE, PWSTR, int) {
    const HANDLE singleton = CreateMutexW(nullptr, FALSE, palette::InstanceMutex);
    if (!singleton) return 1;
    const bool already_running = GetLastError() == ERROR_ALREADY_EXISTS;
    auto options = palette::ReadOptions();
    if (already_running) {
        if (options.hidden) {
            CloseHandle(singleton);
            return 0;
        }
        for (int attempts = 0; attempts < 30; ++attempts) {
            if (const auto window = FindWindowW(palette::WindowClass, nullptr)) {
                DWORD pid = 0;
                GetWindowThreadProcessId(window, &pid);
                if (pid) AllowSetForegroundWindow(pid);
                PostMessageW(window, palette::ShowPanel, 0, 0);
                break;
            }
            Sleep(30);
        }
        CloseHandle(singleton);
        return 0;
    }
    const HRESULT ole = OleInitialize(nullptr);
    const HRESULT com = RoInitialize(RO_INIT_SINGLETHREADED);
    const int status = palette::RunPanel(instance, std::move(options));
    if (SUCCEEDED(com)) RoUninitialize();
    if (SUCCEEDED(ole)) OleUninitialize();
    CloseHandle(singleton);
    return status;
}
