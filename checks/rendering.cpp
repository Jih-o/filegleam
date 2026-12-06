#include "panel_renderer.hpp"
#include "panel_motion.hpp"
#include "numeric_motion.hpp"
#include "window_shadow.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <string>

namespace {

class Bitmap {
public:
    static constexpr int Width = 600, Height = 160;
    Bitmap() {
        BITMAPINFO format{};
        format.bmiHeader = {sizeof(BITMAPINFOHEADER), Width, -Height, 1, 32, BI_RGB};
        void* bits = nullptr;
        dc = CreateCompatibleDC(nullptr);
        handle_ = CreateDIBSection(dc, &format, DIB_RGB_COLORS, &bits, nullptr, 0);
        if (dc && handle_) {
            previous_ = SelectObject(dc, handle_);
            pixels = static_cast<std::uint32_t*>(bits);
        }
    }
    ~Bitmap() {
        if (previous_) SelectObject(dc, previous_);
        if (handle_) DeleteObject(handle_);
        if (dc) DeleteDC(dc);
    }
    HDC dc = nullptr;
    std::uint32_t* pixels = nullptr;
private:
    HBITMAP handle_ = nullptr;
    HGDIOBJ previous_ = nullptr;
};

bool CheckText(palette::PanelRenderer& renderer, Bitmap& bitmap, int dpi, BYTE alpha) {
    auto px = [dpi](int dip) { return MulDiv(dip, dpi, 96); };
    constexpr int left = 5, top = 7;
    const RECT rect{left, top, left + px(230), top + px(40)};
    std::fill_n(bitmap.pixels, Bitmap::Width * Bitmap::Height, 0x12345678u);
    if (!renderer.begin(rect, dpi, RGB(245, 245, 245), alpha)) { std::puts("begin failed"); return false; }
    renderer.text({left + px(5), top, rect.right - px(12), rect.bottom}, palette::TextStyle::Path,
        RGB(42, 42, 42), L"dsadmin.h 한글 경로");
    if (!renderer.present(bitmap.dc, rect)) { std::puts("present failed"); return false; }
    GdiFlush();
    const auto background = bitmap.pixels[(top + 1) * Bitmap::Width + rect.right - 1];
    if ((background >> 24) != alpha || bitmap.pixels[top * Bitmap::Width + left - 1] != 0x12345678u ||
        bitmap.pixels[rect.bottom * Bitmap::Width + left] != 0x12345678u) {
        std::printf("background=%08x left=%08x bottom=%08x\n", background, bitmap.pixels[top * Bitmap::Width + left - 1],
            bitmap.pixels[rect.bottom * Bitmap::Width + left]);
        return false;
    }
    std::array<bool, 256> levels{};
    int dark_pixels = 0;
    for (LONG y = rect.top; y < rect.bottom; ++y) {
        for (LONG x = rect.left; x < rect.right; ++x) {
            const auto pixel = bitmap.pixels[y * Bitmap::Width + x];
            const unsigned a = pixel >> 24, blue = pixel & 255;
            if (blue > a || a < alpha || blue != ((pixel >> 8) & 255) || blue != ((pixel >> 16) & 255)) {
                std::printf("unexpected pixel at %ld,%ld: %08x\n", x, y, pixel);
                return false;
            }
            if (pixel != background) {
                levels[blue] = true;
                if (blue < 90) ++dark_pixels;
            }
        }
    }
    const auto coverage_levels = std::count(levels.begin(), levels.end(), true);
    if (dark_pixels <= 16 || coverage_levels <= 16) {
        std::printf("text coverage: %d dark pixels, %td levels\n", dark_pixels, coverage_levels);
        for (size_t i = 0; i < levels.size(); ++i) if (levels[i]) std::printf("%zu ", i);
        std::putchar('\n');
        return false;
    }
    return true;
}

bool CheckEdit(Bitmap& bitmap) {
    const RECT area{0, 0, 8, 4};
    const COLORREF tint = RGB(200, 140, 80);
    const COLORREF ink = RGB(30, 65, 155);
    palette::PaintNativeEdit(bitmap.dc, area, tint, 153, [&](HDC dc, COLORREF background) {
        auto brush = static_cast<HBRUSH>(GetStockObject(DC_BRUSH));
        SetDCBrushColor(dc, background);
        FillRect(dc, &area, brush);
        SetDCBrushColor(dc, ink);
        const RECT solid{2, 1, 6, 3};
        FillRect(dc, &solid, brush);
    });
    GdiFlush();
    return bitmap.pixels[0] == 0x99785430u && bitmap.pixels[Bitmap::Width + 3] == 0xff1e419bu;
}

bool CheckCorners(int dpi, int radius_dip) {
    palette::FrameBitmap frame;
    const int radius = MulDiv(radius_dip, dpi, 96);
    const SIZE size{radius * 6, radius * 3};
    if (!frame.resize(size.cx, size.cy)) return false;
    std::fill_n(frame.pixels(), size.cx * size.cy, 0xffffffffu);
    palette::ClipRoundedFrame(frame, size, radius);
    int partial = 0;
    for (int y = 0; y < radius; ++y) {
        std::uint32_t previous = 0;
        for (int x = 0; x < radius; ++x) {
            const auto value = frame.pixels()[y * size.cx + x];
            if (value < previous || value != frame.pixels()[y * size.cx + size.cx - 1 - x] ||
                value != frame.pixels()[(size.cy - 1 - y) * size.cx + x]) return false;
            if (value && value != 0xffffffffu) ++partial;
            previous = value;
        }
    }
    return !frame.pixels()[0] && frame.pixels()[radius] == 0xffffffffu && partial >= radius / 2;
}

bool CheckShadow(int dpi, bool dark, int height) {
    const auto dip = [&](int value) { return MulDiv(value, dpi, 96); };
    const SIZE body{dip(640), dip(height)};
    const int radius = dip(height == 60 ? 28 : 23);
    const auto [side, top, bottom] = palette::GetShadowMargins(dpi);
    palette::FrameBitmap shadow, silhouette;
    if (!palette::RenderWindowShadow(shadow, body, radius, dpi, dark) || !silhouette.resize(body.cx, body.cy)) return false;
    std::fill_n(silhouette.pixels(), body.cx * body.cy, 0xffffffffu);
    palette::ClipRoundedFrame(silhouette, body, radius);
    const auto size = shadow.size();
    if (size.cx != body.cx + side * 2 || size.cy != body.cy + top + bottom) return false;
    const auto alpha = [&](int x, int y) { return shadow.pixels()[y * size.cx + x] >> 24; };
    for (int y = 0; y < size.cy; ++y) {
        for (int x = 0; x < size.cx; ++x) {
            const auto p = shadow.pixels()[y * size.cx + x];
            if ((p & 0xffffffu) || p != shadow.pixels()[y * size.cx + size.cx - 1 - x]) return false;
            if (x == 0 || y == 0 || x == size.cx - 1 || y == size.cy - 1) { if (p) return false; }
            const int bx = x - side, by = y - top;
            if (bx >= 0 && by >= 0 && bx < body.cx && by < body.cy &&
                silhouette.pixels()[by * body.cx + bx] == 0xffffffffu && p) return false;
        }
    }
    const int x = size.cx / 2, end = top + body.cy;
    const auto strongest = alpha(x, end);
    if (strongest < 34 || strongest > 79 || alpha(x, top - 1) >= strongest ||
        alpha(x, end + dip(28)) < 6 || alpha(x, end + dip(48)) < 1) return false;
    for (int y = end + 1; y < size.cy; ++y)
        if (alpha(x,y) > alpha(x,y-1) || alpha(x,y-1) - alpha(x,y) > 4) return false;
    return true;
}

bool CheckEditCaret(HWND edit) {
    constexpr int width = 160, height = 60;
    const RECT bounds{10, 4, 150, 50};
    palette::FrameBitmap frame;
    if (!frame.resize(width, height)) return false;
    SetFocus(edit);
    SendMessageW(edit, EM_SETSEL, 4, 4);
    // A native IME can report a caret as wide as the composing syllable.
    if (GetFocus() != edit || !CreateCaret(edit, nullptr, 21, 29) || !SetCaretPos(40, 2)) return false;
    const auto original = 0xff999999u;
    std::fill_n(frame.pixels(), width * height, original);
    auto untouched = [&] { return std::count(frame.pixels(), frame.pixels() + width * height, original) == width * height; };
    frame.draw_edit_caret(edit, bounds, 96, RGB(0, 0, 0), true);
    if (!untouched()) return false;

    UINT preferred = 1;
    SystemParametersInfoW(SPI_GETCARETWIDTH, 0, &preferred, 0);
    for (const int dpi : {96, 120, 144, 192}) {
        const int stroke = std::clamp(MulDiv(static_cast<int>(preferred), dpi, 96), 1, 21);
        frame.draw_edit_caret(edit, bounds, dpi, RGB(0, 0, 0), false);
        for (int y = 0; y < height; ++y) {
            for (int x = 0; x < width; ++x) {
                const bool in_stroke = x >= bounds.left + 40 && x < bounds.left + 40 + stroke &&
                    y >= bounds.top + 2 && y < bounds.top + 31;
                if (frame.pixels()[y * width + x] != (in_stroke ? 0xff000000u : original)) return false;
            }
        }
        std::fill_n(frame.pixels(), width * height, original);
    }
    SendMessageW(edit, EM_SETSEL, 0, 2);
    frame.draw_edit_caret(edit, bounds, 96, RGB(0, 0, 0), false);
    return untouched();
}

bool CheckEditViewport(HWND edit) {
    const std::wstring expression = L"24 + 233";
    const auto origin = [edit] { return static_cast<short>(LOWORD(SendMessageW(edit, EM_POSFROMCHAR, 0, 0))); };
    const auto matches_selection = [edit](DWORD expected_first, DWORD expected_last) {
        DWORD first = 0, last = 0;
        SendMessageW(edit, EM_GETSEL, reinterpret_cast<WPARAM>(&first), reinterpret_cast<LPARAM>(&last));
        return first == expected_first && last == expected_last;
    };
    SetFocus(edit);
    const auto long_text = expression + std::wstring(80, L'3');
    SetWindowTextW(edit, long_text.c_str());
    SendMessageW(edit, EM_SETSEL, long_text.size(), long_text.size());
    SendMessageW(edit, EM_SCROLLCARET, 0, 0);
    const auto scrolled = origin();
    palette::RevealFittingEditText(edit);
    if (scrolled >= 0 || origin() != scrolled) {
        std::printf("long input origin before/after: %d/%d\n", scrolled, origin());
        return false;
    }

    for (size_t i = expression.size(); i < long_text.size(); ++i) SendMessageW(edit, WM_CHAR, VK_BACK, 1);
    palette::RevealFittingEditText(edit);
    const auto end = static_cast<DWORD>(expression.size());
    if (origin() < 0 || !matches_selection(end, end)) {
        std::printf("short input origin=%d length=%d expected=%lu selection=%lld\n", origin(),
            GetWindowTextLengthW(edit), end, static_cast<long long>(SendMessageW(edit, EM_GETSEL, 0, 0)));
        return false;
    }
    SendMessageW(edit, EM_SETSEL, 1, 5);
    palette::RevealFittingEditText(edit);
    return matches_selection(1, 5);
}

bool CheckMotion() {
    palette::MotionValue reveal;
    reveal.to(1, 100, 300, palette::Easing::Bounce);
    if (reveal.at(100) != 0 || reveal.at(280) <= 1 || reveal.at(400) != 1) return false;
    reveal.to(0, 400, 150, palette::Easing::Close);
    const float halfway = reveal.at(475);
    reveal.to(1, 475, 300, palette::Easing::Bounce);
    if (halfway != .5f || reveal.at(475) != halfway || reveal.at(775) != 1) return false;
    reveal.to(0, 780, 0);
    if (reveal.active(780) || reveal.at(780) != 0) return false;

    palette::FrameBitmap old, next;
    if (!old.resize(2, 1) || !next.resize(3, 2)) return false;
    std::fill_n(old.pixels(), 2, 0x80402000u);
    std::fill_n(next.pixels(), 6, 0xff806040u);
    next.blend_from(old, .5f, {1, 0, 2, 1}, 0xff202020u);
    return next.pixels()[0] == 0xbf604020u && next.pixels()[1] == 0xff806040u &&
        next.pixels()[2] == 0xff504030u && next.pixels()[3] == 0xff504030u;
}

bool CheckFocus() {
    palette::FrameBitmap frame;
    constexpr int n = 45;
    if (!frame.resize(n, n)) return false;
    const RECT area{5, 5, n-5, n-5};
    auto px = [&](int x, int y) -> auto& { return frame.pixels()[y * n + x]; };
    auto impulse = [&](float sigma) {
        std::fill_n(frame.pixels(), n*n, 0x10080402u);
        px(22,22) = 0xfff0b080;
        frame.soften(area, sigma);
        return px(22,22) >> 24;
    };
    const auto sharp = impulse(0), narrow = impulse(.6f), wide = impulse(3.5f);
    return sharp > narrow && narrow > wide && (px(19,22) >> 24) > 16 &&
        px(19,22) == px(25,22) && px(2,22) == 0x10080402u && px(22,2) == 0x10080402u;
}

bool CheckNumber(palette::PanelRenderer& renderer, Bitmap& bitmap, int dpi) {
    palette::RollingNumber number;
    std::vector<palette::FocusRegion> focus;
    const RECT line{0, 0, 580, 64};
    auto draw = [&](std::wstring_view value, double time, bool animate = true) {
        focus.clear();
        if (!renderer.begin(line, dpi, RGB(232,232,232), 255)) return false;
        number.draw(renderer, line, palette::TextStyle::Answer, RGB(40,40,40), value, 0, dpi, time, animate, focus);
        return renderer.present(bitmap.dc, line);
    };
    if (!draw(L"1,902.81", 10) || !draw(L"1,902.81", 100) || focus.empty() ||
        !draw(L"1,902.81", 300) || !focus.empty()) return false;
    GdiFlush();
    const std::vector<uint32_t> settled(bitmap.pixels, bitmap.pixels + Bitmap::Width * line.bottom);
    if (!draw(L"1,902.82", 310) || !draw(L"1,902.82", 420) || focus.size() != 1) return false;
    const auto offsets = renderer.text_offsets(palette::TextStyle::Answer, L"1,902.82");
    if (offsets.size() != 9 || focus[0].rect.left != std::lround(offsets[7] * dpi / 96.f) ||
        focus[0].rect.right != std::lround(offsets[8] * dpi / 96.f) || focus[0].sigma <= 1.f) return false;
    GdiFlush();
    // Every pixel of the leading, unchanged places must remain still mid-roll.
    for (LONG y = 0; y < line.bottom; ++y) {
        const size_t row = y * Bitmap::Width;
        if (!std::equal(settled.begin() + row, settled.begin() + row + focus[0].rect.left - 1,
                bitmap.pixels + row)) return false;
    }
    // Retarget the hundredths in flight, roll across a carry, then snap to
    // the newest value if Windows turns animations off during a transition.
    if (!draw(L"1,902.83", 423) || !draw(L"2,000", 455) || !draw(L"2,000", 555) || focus.empty() ||
        !draw(L"-0.0501", 558, false) || number.active(558) || !focus.empty()) return false;
    return draw(L"1.02e+18", 600) && draw(L"1.02e+18", 920) && !number.active(920) && focus.empty();
}

int Check() {
    palette::PanelRenderer renderer;
    Bitmap bitmap;
    if (!bitmap.pixels || !renderer.initialize()) return 1;
    // Draw smaller rows after a larger one to exercise non-contiguous WIC strides.
    for (const int dpi : {192, 96, 120, 144}) {
        for (bool dark : {false, true}) for (int height : {60, 121, 424}) {
            if (!CheckShadow(dpi, dark, height)) {
                std::printf("outer shadow failed dpi=%d dark=%d height=%d\n", dpi, dark, height);
                return 1;
            }
        }
        if (!CheckNumber(renderer, bitmap, dpi)) { std::printf("numeric places failed at %d dpi\n", dpi); return 1; }
        if (!CheckCorners(dpi, 23) || !CheckCorners(dpi, 28)) {
            std::printf("corner coverage failed at %d dpi\n", dpi);
            return 1;
        }
        for (const BYTE alpha : {BYTE(153), BYTE(184), BYTE(255)}) {
            if (!CheckText(renderer, bitmap, dpi, alpha)) {
                std::printf("text failed at %d dpi, opacity %u\n", dpi, static_cast<unsigned>(alpha));
                return 1;
            }
        }
    }
    if (!CheckEdit(bitmap)) {
        std::puts("native edit alpha failed");
        return 1;
    }
    const HWND edit = CreateWindowExW(0, L"EDIT", L"오 진짜", WS_POPUP | ES_AUTOHSCROLL,
        0, 0, 140, 46, nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
    const bool viewport_ok = edit && CheckEditViewport(edit);
    const bool caret_ok = edit && CheckEditCaret(edit);
    if (edit) DestroyWindow(edit);
    if (!viewport_ok) { std::puts("Single-line edit viewport failed"); return 1; }
    if (!caret_ok) { std::puts("IME or insertion caret failed"); return 1; }
    if (!CheckMotion()) { std::puts("Motion reversal or input crossfade failed"); return 1; }
    if (!CheckFocus()) { std::puts("Region blur failed"); return 1; }
    std::puts("text_coverage=pass dpi=96,120,144,192 glass=pass opaque=pass native_edit_alpha=pass corner_coverage=pass ime_caret=pass edit_viewport=pass motion=pass shadow_light=pass shadow_dark=pass");
    return 0;
}

} // namespace

int main() {
    if (FAILED(CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED))) return 1;
    const int status = Check();
    CoUninitialize();
    return status;
}
