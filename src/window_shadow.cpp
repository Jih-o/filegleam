#include "window_shadow.hpp"

#include <dwmapi.h>

#include <algorithm>
#include <array>
#include <cmath>

namespace palette {
namespace {

constexpr wchar_t ShadowClass[] = L"FileGleam.WindowShadow";
// All lengths are in DIPs. The broad penumbra sits lower than the contact shadow.
constexpr float AmbientSigma = 20.f, AmbientOffset = 12.f;
constexpr float ContactSigma = 5.f, ContactOffset = 2.5f;

float GaussianCoverage(float distance_in_sigmas) {
    // Gaussian integral across an edge. Four standard deviations are already invisible at 8-bit alpha.
    static const auto coverage = [] {
        std::array<float, 1025> values{};
        for (size_t i = 0; i < values.size(); ++i)
            values[i] = .5f * std::erfc((static_cast<float>(i) / 128.f - 4.f) * .70710678f);
        return values;
    }();
    const auto index = std::clamp(static_cast<int>(distance_in_sigmas * 128.f + 512.5f), 0, 1024);
    return coverage[index];
}

float RoundedDistance(float x, float y, float radius) {
    if (x <= 0 || y <= 0) return std::max(x, y) - radius;
    return std::sqrt(x*x + y*y) - radius;
}

LRESULT CALLBACK ShadowProc(HWND hwnd, UINT msg, WPARAM w, LPARAM l) {
    if (msg == WM_NCHITTEST) return HTTRANSPARENT;
    if (msg == WM_MOUSEACTIVATE) return MA_NOACTIVATE;
    return DefWindowProcW(hwnd, msg, w, l);
}

} // namespace

ShadowMargins GetShadowMargins(UINT dpi) {
    const float px = dpi / 96.f;
    const auto pad = [&](float length) { return static_cast<int>(std::ceil(length * px)) + 1; };
    constexpr float spread = 3.f * AmbientSigma;
    return {pad(spread), pad(spread - AmbientOffset), pad(spread + AmbientOffset)};
}

bool RenderWindowShadow(FrameBitmap& bitmap, SIZE body, int radius, UINT dpi, bool dark) {
    if (!dpi || body.cx < 1 || body.cy < 1) return false;
    const auto [side, top, bottom] = GetShadowMargins(dpi);
    const int width = body.cx + 2 * side, height = body.cy + top + bottom;
    if (!bitmap.resize(width, height)) return false;

    const float px = dpi / 96.f;
    const float r = std::clamp(static_cast<float>(radius), 0.f, .5f * std::min(body.cx, body.cy));
    const float half = body.cy * .5f;
    const float ambient = dark ? .28f : .18f, contact = dark ? .115f : .075f;
    const float inv_ambient = 1.f / (px * AmbientSigma), inv_contact = 1.f / (px * ContactSigma);
    const auto edge = std::min(width / 2, side + static_cast<int>(std::ceil(r + px * AmbientOffset)) + 1);
    const int flat_begin = top + static_cast<int>(std::ceil(r + px * AmbientOffset));
    const int flat_end = top + body.cy - static_cast<int>(std::ceil(r));
    for (int y = 0; y < height; ++y) {
        auto* row = bitmap.pixels() + static_cast<size_t>(y) * width;
        // Down the straight side the entire scanline is identical.
        if (y > flat_begin && y < flat_end) {
            std::copy_n(bitmap.pixels() + static_cast<size_t>(flat_begin) * width, width, row);
            continue;
        }
        const float cy = y + .5f - top - half;
        const float qy = std::abs(cy) - (half - r);
        const float ay = std::abs(cy - px * AmbientOffset) - (half - r);
        const float sy = std::abs(cy - px * ContactOffset) - (half - r);
        const auto pixel = [&](float qx) -> std::uint32_t {
            // An owned popup draws above the panel, so leave its interior transparent.
            const float outside = std::clamp(RoundedDistance(qx, qy, r) + .5f, 0.f, 1.f);
            if (outside == 0) return 0;
            const float a = ambient * GaussianCoverage(RoundedDistance(qx, ay, r) * inv_ambient);
            const float b = contact * GaussianCoverage(RoundedDistance(qx, sy, r) * inv_contact);
            return static_cast<std::uint32_t>(255.f * outside * (a + b - a*b) + .5f) << 24;
        };
        for (int x = 0; x < edge; ++x)
            row[x] = row[width - 1 - x] = pixel(r - (x + .5f - side));
        std::fill(row + edge, row + width - edge, pixel(r - body.cx * .5f));
    }
    return true;
}

WindowShadow::~WindowShadow() { reset(); }

bool WindowShadow::create(HWND owner) {
    const auto instance = reinterpret_cast<HINSTANCE>(GetWindowLongPtrW(owner, GWLP_HINSTANCE));
    WNDCLASSW wc{};
    wc.hInstance = instance;
    wc.lpfnWndProc = ShadowProc;
    wc.lpszClassName = ShadowClass;
    if (!RegisterClassW(&wc) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) return false;
    // WS_EX_TRANSPARENT on a layered window passes clicks across process boundaries as well.
    constexpr DWORD styles = WS_EX_LAYERED | WS_EX_TRANSPARENT | WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW;
    window_ = CreateWindowExW(styles, ShadowClass, L"", WS_POPUP, 0, 0, 1, 1, owner, nullptr, instance, nullptr);
    if (!window_) return false;
    const DWM_WINDOW_CORNER_PREFERENCE corners = DWMWCP_DONOTROUND;
    DwmSetWindowAttribute(window_, DWMWA_WINDOW_CORNER_PREFERENCE, &corners, sizeof(corners));
    const COLORREF border = DWMWA_COLOR_NONE;
    DwmSetWindowAttribute(window_, DWMWA_BORDER_COLOR, &border, sizeof(border));
    return true;
}

void WindowShadow::present(HWND owner, const RECT& body, int radius, UINT dpi, BYTE opacity, bool dark) {
    if (!opacity || !IsWindowVisible(owner)) { hide(); return; }
    if (!window_ && !create(owner)) return;
    const SIZE size{body.right - body.left, body.bottom - body.top};
    const bool changed = size.cx != body_.cx || size.cy != body_.cy || radius != radius_ || dpi != dpi_ || dark != dark_;
    const auto margins = GetShadowMargins(dpi);
    POINT origin{body.left - margins.side, body.top - margins.top};
    if (changed || opacity != opacity_) {
        if (changed && !RenderWindowShadow(bitmap_, size, radius, dpi, dark)) { hide(); return; }
        SIZE surface = bitmap_.size();
        POINT src{};
        BLENDFUNCTION blend{AC_SRC_OVER, 0, opacity, AC_SRC_ALPHA};
        if (!UpdateLayeredWindow(window_, nullptr, &origin, &surface, bitmap_.dc(), &src, 0, &blend, ULW_ALPHA)) {
            dpi_ = 0;
            hide();
            return;
        }
        body_ = size;
        margins_ = margins;
        radius_ = radius;
        dpi_ = dpi;
        dark_ = dark;
        opacity_ = opacity;
        origin_ = origin;
    } else {
        move_to({body.left, body.top});
    }
    if (!IsWindowVisible(window_)) ShowWindow(window_, SW_SHOWNOACTIVATE);
}

void WindowShadow::move_to(POINT body_origin) {
    if (!window_ || !dpi_) return;
    const POINT next{body_origin.x - margins_.side, body_origin.y - margins_.top};
    if (next.x == origin_.x && next.y == origin_.y) return;
    if (SetWindowPos(window_, nullptr, next.x, next.y, 0, 0, SWP_NOSIZE | SWP_NOACTIVATE | SWP_NOZORDER | SWP_NOOWNERZORDER))
        origin_ = next;
}

void WindowShadow::hide() {
    if (window_ && IsWindowVisible(window_)) ShowWindow(window_, SW_HIDE);
}

void WindowShadow::reset() {
    if (window_ && IsWindow(window_)) DestroyWindow(window_);
    window_ = nullptr;
    dpi_ = 0;
}

} // namespace palette
