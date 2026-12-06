#include "panel_renderer.hpp"
#include "shell_icons.hpp"

#include <windowsx.h>
#include <algorithm>
#include <cmath>
#include <emmintrin.h>
#include <string>

using Microsoft::WRL::ComPtr;

namespace palette {
namespace {

D2D1_COLOR_F Color(COLORREF color, float opacity = 1.0f) {
    return D2D1::ColorF(GetRValue(color) / 255.f, GetGValue(color) / 255.f, GetBValue(color) / 255.f, opacity);
}

std::uint32_t MixPixel(std::uint32_t from, std::uint32_t to, unsigned weight) {
    constexpr unsigned pairs = 0x00ff00ff;
    const unsigned old = 256 - weight;
    const auto rb = (((from & pairs) * old + (to & pairs) * weight) >> 8) & pairs;
    const auto ga = ((((from >> 8) & pairs) * old + ((to >> 8) & pairs) * weight) >> 8) & pairs;
    return rb | (ga << 8);
}

BITMAPINFO PixelFormat(int width, int height) {
    BITMAPINFO info{};
    info.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    info.bmiHeader.biWidth = width;
    info.bmiHeader.biHeight = -height;
    info.bmiHeader.biPlanes = 1;
    info.bmiHeader.biBitCount = 32;
    info.bmiHeader.biCompression = BI_RGB;
    return info;
}

} // namespace

FrameBitmap::~FrameBitmap() {
    if (original_) SelectObject(dc_, original_);
    if (bitmap_) DeleteObject(bitmap_);
    if (dc_) DeleteDC(dc_);
}

bool FrameBitmap::resize(int width, int height) {
    if (width <= 0 || height <= 0) return false;
    if (pixels_ && width == size_.cx && height == size_.cy) return true;
    if (!dc_) dc_ = CreateCompatibleDC(nullptr);
    if (!dc_) return false;
    const auto info = PixelFormat(width, height);
    void* storage = nullptr;
    const auto next = CreateDIBSection(dc_, &info, DIB_RGB_COLORS, &storage, nullptr, 0);
    if (!next) return false;
    const auto old = SelectObject(dc_, next);
    if (!old || old == HGDI_ERROR) { DeleteObject(next); return false; }
    if (bitmap_) DeleteObject(bitmap_);
    else original_ = old;
    bitmap_ = next;
    pixels_ = static_cast<std::uint32_t*>(storage);
    size_ = {width, height};
    return true;
}

void FrameBitmap::draw_edit_caret(HWND edit, const RECT& bounds, UINT dpi, COLORREF color, bool composing) {
    // A Korean IME can use a character-wide native caret over the current syllable.
    // The native edit already rendered that syllable during WM_PRINTCLIENT.
    if (composing || GetFocus() != edit) return;
    DWORD first = 0, last = 0;
    SendMessageW(edit, EM_GETSEL, reinterpret_cast<WPARAM>(&first), reinterpret_cast<LPARAM>(&last));
    GUITHREADINFO info{sizeof(info)};
    if (first != last || !GetGUIThreadInfo(GetCurrentThreadId(), &info) || info.hwndCaret != edit) return;

    UINT preferred_width = 1;
    SystemParametersInfoW(SPI_GETCARETWIDTH, 0, &preferred_width, 0);
    const LONG max_width = std::max(1, MulDiv(static_cast<int>(preferred_width), static_cast<int>(dpi), 96));
    RECT caret = info.rcCaret;
    caret.right = caret.left + std::clamp(caret.right - caret.left, 1L, max_width);
    OffsetRect(&caret, bounds.left, bounds.top);
    const RECT frame{0, 0, size_.cx, size_.cy};
    if (!IntersectRect(&caret, &caret, &bounds) || !IntersectRect(&caret, &caret, &frame)) return;
    const auto ink = 0xff000000u | (std::uint32_t(GetRValue(color)) << 16) |
        (std::uint32_t(GetGValue(color)) << 8) | GetBValue(color);
    for (LONG y = caret.top; y < caret.bottom; ++y) {
        std::fill_n(pixels_ + y * size_.cx + caret.left, caret.right - caret.left, ink);
    }
}

bool FrameBitmap::copy_from(const FrameBitmap& source) {
    if (!source.pixels_ || !resize(source.size_.cx, source.size_.cy)) return false;
    GdiFlush();
    std::copy_n(source.pixels_, static_cast<size_t>(size_.cx) * size_.cy, pixels_);
    return true;
}

void FrameBitmap::blend_from(const FrameBitmap& previous, float progress, const RECT& live_edit, std::uint32_t background,
    std::span<const RECT> live_labels) {
    if (!previous.pixels_ || progress >= 1.f) return;
    const unsigned next = static_cast<unsigned>(std::clamp(progress, 0.f, 1.f) * 256.f);
    for (LONG y = 0; y < size_.cy; ++y) {
        auto* current = pixels_ + y * size_.cx;
        const auto* start = y < previous.size_.cy ? previous.pixels_ + y * previous.size_.cx : nullptr;
        for (LONG x = 0; x < size_.cx; ++x) {
            if (y >= live_edit.top && y < live_edit.bottom && x >= live_edit.left && x < live_edit.right) continue;
            if (std::ranges::any_of(live_labels, [x,y](const RECT& r) {
                return x >= r.left && x < r.right && y >= r.top && y < r.bottom;
            })) continue;
            const auto a = start && x < previous.size_.cx ? start[x] : background;
            const auto b = current[x];
            if (a == b) continue;
            current[x] = MixPixel(a, b, next);
        }
    }
}

// Successive binomial filters at spacings 1, 2, 4 ... approximate a Gaussian.
// Interpolating the last pass gives a continuous radius, including subpixel blur.
void FrameBitmap::soften(RECT area, float sigma_pixels, std::optional<std::uint32_t> edge_color) {
    const RECT canvas{0, 0, size_.cx, size_.cy};
    if (sigma_pixels < .15f || !IntersectRect(&area, &area, &canvas)) return;
    const int w = area.right - area.left, h = area.bottom - area.top;
    blur_scratch_.resize(static_cast<size_t>(w) * h);
    auto* image = pixels_ + area.top * size_.cx + area.left;
    const int stride = size_.cx;
    float variance = sigma_pixels * sigma_pixels;
    for (int step = 1; variance > .01f; step *= 2) {
        const float pass = .5f * step * step;
        const int weight = std::clamp(static_cast<int>(std::lround(256 * variance / pass)), 0, 256);
        const auto mix = _mm_set1_epi16(static_cast<short>(weight));
        const auto zero = _mm_setzero_si128();
        auto filter = [&](__m128i a, __m128i b, __m128i c) {
            const auto filtered = _mm_avg_epu8(_mm_avg_epu8(a, c), b);
            if (weight == 256) return filtered;
            auto lerp = [&](__m128i orig, __m128i blurred) {
                return _mm_add_epi16(orig, _mm_srai_epi16(_mm_mullo_epi16(_mm_sub_epi16(blurred, orig), mix), 8));
            };
            return _mm_packus_epi16(lerp(_mm_unpacklo_epi8(b,zero), _mm_unpacklo_epi8(filtered,zero)),
                lerp(_mm_unpackhi_epi8(b,zero), _mm_unpackhi_epi8(filtered,zero)));
        };
        auto single = [&](uint32_t a, uint32_t b, uint32_t c) {
            return static_cast<uint32_t>(_mm_cvtsi128_si32(filter(_mm_cvtsi32_si128(a), _mm_cvtsi32_si128(b),
                _mm_cvtsi32_si128(c))));
        };
        auto four = [&](const uint32_t* a, const uint32_t* b, const uint32_t* c, uint32_t* out) {
            const auto read = [](const uint32_t* p) { return _mm_loadu_si128(reinterpret_cast<const __m128i*>(p)); };
            _mm_storeu_si128(reinterpret_cast<__m128i*>(out), filter(read(a), read(b), read(c)));
        };
        for (int y = 0; y < h; ++y) {
            auto* src = image + y * stride;
            auto* dst = blur_scratch_.data() + y * w;
            int x = 0;
            for (; x < std::min(step,w); ++x) dst[x] = single(src[0], src[x], src[std::min(w-1,x+step)]);
            for (; x+3+step < w; x+=4) four(src+x-step, src+x, src+x+step, dst+x);
            for (; x < w; ++x) dst[x] = single(src[x-step], src[x], src[std::min(w-1,x+step)]);
        }
        for (int y = 0; y < h; ++y) {
            const auto* a = blur_scratch_.data() + std::max(0,y-step) * w;
            const auto* b = blur_scratch_.data() + y * w;
            const auto* c = blur_scratch_.data() + std::min(h-1,y+step) * w;
            auto* dst = image + y * stride;
            int x = 0;
            for (; x+3 < w; x+=4) four(a+x, b+x, c+x, dst+x);
            for (; x < w; ++x) dst[x] = single(a[x], b[x], c[x]);
        }
        variance -= pass;
    }
    if (edge_color) {
        // A rolling glyph passes through the edge of its line. Feather the
        // aperture so a partially clipped stroke cannot leave a rectangular seam.
        const float horizontal = std::min(w * .22f, sigma_pixels * 1.35f);
        const float vertical = std::min(h * .23f, sigma_pixels * 2.5f);
        for (int y = 0; y < h; ++y) {
            const float fy = (std::min(y, h-1-y) + .5f) / vertical;
            for (int x = 0; x < w; ++x) {
                const float t = std::min(fy, (std::min(x, w-1-x) + .5f) / horizontal);
                if (t >= 1.f) continue;
                auto& pixel = image[y * stride + x];
                pixel = MixPixel(*edge_color, pixel, static_cast<unsigned>(256 * t * t * (3.f - 2.f*t)));
            }
        }
    }
}

bool PanelRenderer::initialize() {
    if (FAILED(D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, drawing_.GetAddressOf())) ||
        FAILED(DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory),
            reinterpret_cast<IUnknown**>(writing_.GetAddressOf()))) ||
        FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&imaging_)))) {
        return false;
    }
    ComPtr<IDWriteRenderingParams> defaults;
    if (SUCCEEDED(writing_->CreateRenderingParams(&defaults))) {
        // Rasterize the glyph outlines on this transparent software target. Its classic
        // grayscale glyph masks visibly quantize the diagonals of small path labels.
        writing_->CreateCustomRenderingParams(defaults->GetGamma(), defaults->GetEnhancedContrast(), 0.f,
            DWRITE_PIXEL_GEOMETRY_FLAT, DWRITE_RENDERING_MODE_OUTLINE, &text_params_);
    }
    struct Font { const wchar_t* family; float size; DWRITE_FONT_WEIGHT weight; };
    constexpr Font fonts[] = {
        {L"Segoe UI", 24, DWRITE_FONT_WEIGHT_NORMAL}, {L"Segoe UI", 16, DWRITE_FONT_WEIGHT_SEMI_BOLD},
        {L"Segoe UI", 13.5f, DWRITE_FONT_WEIGHT_NORMAL}, {L"Segoe UI", 13, DWRITE_FONT_WEIGHT_NORMAL},
        {L"Segoe UI", 24, DWRITE_FONT_WEIGHT_MEDIUM}, {L"Segoe Fluent Icons", 23, DWRITE_FONT_WEIGHT_NORMAL},
        {L"Segoe Fluent Icons", 16, DWRITE_FONT_WEIGHT_NORMAL}
    };
    static_assert(std::size(fonts) == static_cast<size_t>(TextStyle::Count));
    wchar_t locale[LOCALE_NAME_MAX_LENGTH] = L"ko-KR";
    GetUserDefaultLocaleName(locale, LOCALE_NAME_MAX_LENGTH);
    for (size_t i = 0; i < formats_.size(); ++i) {
        const auto& font = fonts[i];
        auto& format = formats_[i];
        if (FAILED(writing_->CreateTextFormat(font.family, nullptr, font.weight, DWRITE_FONT_STYLE_NORMAL,
            DWRITE_FONT_STRETCH_NORMAL, font.size, locale, &format))) return false;
        format->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
        format->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
        ComPtr<IDWriteInlineObject> ellipsis;
        if (SUCCEEDED(writing_->CreateEllipsisTrimmingSign(format.Get(), &ellipsis))) {
            const bool path = i == static_cast<size_t>(TextStyle::Path);
            const DWRITE_TRIMMING trimming{DWRITE_TRIMMING_GRANULARITY_CHARACTER, path ? UINT32(L'\\') : 0u, path ? 1u : 0u};
            format->SetTrimming(&trimming, ellipsis.Get());
        }
    }
    return true;
}

void PanelRenderer::discard_surface() {
    icons_ = {};
    next_icon_ = 0;
    brush_.Reset();
    target_.Reset();
    bitmap_.Reset();
    width_ = height_ = 0;
}

bool PanelRenderer::ensure_surface(int width, int height) {
    if (target_ && width <= width_ && height <= height_) return true;
    const int new_width = std::max(width, width_), new_height = std::max(height, height_);
    discard_surface();
    const auto properties = D2D1::RenderTargetProperties(D2D1_RENDER_TARGET_TYPE_SOFTWARE,
        D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED));
    if (FAILED(imaging_->CreateBitmap(new_width, new_height, GUID_WICPixelFormat32bppPBGRA, WICBitmapCacheOnLoad, &bitmap_)) ||
        FAILED(drawing_->CreateWicBitmapRenderTarget(bitmap_.Get(), properties, &target_)) ||
        FAILED(target_->CreateSolidColorBrush(D2D1::ColorF(D2D1::ColorF::Black), &brush_))) {
        discard_surface();
        return false;
    }
    width_ = new_width;
    height_ = new_height;
    target_->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE);
    target_->SetTextRenderingParams(text_params_.Get());
    return true;
}

D2D1_RECT_F PanelRenderer::logical(const RECT& rect) const {
    return D2D1::RectF(rect.left * dip_per_pixel_, rect.top * dip_per_pixel_, rect.right * dip_per_pixel_,
        rect.bottom * dip_per_pixel_);
}

bool PanelRenderer::begin(const RECT& bounds, UINT dpi, COLORREF background, BYTE opacity) {
    const int width = bounds.right - bounds.left, height = bounds.bottom - bounds.top;
    if (width <= 0 || height <= 0 || !ensure_surface(width, height)) return false;
    dip_per_pixel_ = 96.f / dpi;
    target_->SetDpi(static_cast<float>(dpi), static_cast<float>(dpi));
    target_->BeginDraw();
    target_->SetTransform(D2D1::Matrix3x2F::Identity());
    target_->PushAxisAlignedClip(D2D1::RectF(0, 0, width * dip_per_pixel_, height * dip_per_pixel_),
        D2D1_ANTIALIAS_MODE_ALIASED);
    target_->Clear(Color(background, opacity / 255.f));
    target_->SetTransform(D2D1::Matrix3x2F::Translation(-bounds.left * dip_per_pixel_, -bounds.top * dip_per_pixel_));
    target_->SetAntialiasMode(D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);
    return true;
}

bool PanelRenderer::present(HDC destination, const RECT& bounds) {
    target_->PopAxisAlignedClip();
    if (FAILED(target_->EndDraw())) {
        discard_surface();
        return false;
    }
    const WICRect area{0, 0, bounds.right - bounds.left, bounds.bottom - bounds.top};
    ComPtr<IWICBitmapLock> lock;
    UINT stride = 0, bytes = 0;
    BYTE* pixels = nullptr;
    if (FAILED(bitmap_->Lock(&area, WICBitmapLockRead, &lock)) || FAILED(lock->GetStride(&stride)) ||
        FAILED(lock->GetDataPointer(&bytes, &pixels))) return false;
    const auto format = PixelFormat(static_cast<int>(stride / sizeof(std::uint32_t)), area.Height);
    return SetDIBitsToDevice(destination, bounds.left, bounds.top, area.Width, area.Height, 0, 0, 0, area.Height,
        pixels, &format, DIB_RGB_COLORS) != 0;
}

void PanelRenderer::fill(const RECT& rect, COLORREF color, float opacity) {
    brush_->SetColor(Color(color, opacity));
    target_->FillRectangle(logical(rect), brush_.Get());
}

void PanelRenderer::rounded(const RECT& rect, float radius_dip, COLORREF color, float opacity,
    std::optional<COLORREF> outline) {
    auto box = logical(rect);
    const float inset = outline ? dip_per_pixel_ * 0.5f : 0.f;
    box.left += inset;
    box.top += inset;
    box.right -= inset;
    box.bottom -= inset;
    const auto shape = D2D1::RoundedRect(box, radius_dip, radius_dip);
    brush_->SetColor(Color(color, opacity));
    target_->FillRoundedRectangle(shape, brush_.Get());
    if (outline) {
        brush_->SetColor(Color(*outline));
        target_->DrawRoundedRectangle(shape, brush_.Get(), dip_per_pixel_);
    }
}

void PanelRenderer::text(const RECT& rect, TextStyle style, COLORREF color, std::wstring_view value, bool centered) {
    if (value.empty() || rect.right <= rect.left || rect.bottom <= rect.top) return;
    auto& format = formats_[static_cast<size_t>(style)];
    format->SetTextAlignment(centered ? DWRITE_TEXT_ALIGNMENT_CENTER : DWRITE_TEXT_ALIGNMENT_LEADING);
    brush_->SetColor(Color(color));
    target_->DrawText(value.data(), static_cast<UINT32>(value.size()), format.Get(), logical(rect), brush_.Get(),
        D2D1_DRAW_TEXT_OPTIONS_CLIP, DWRITE_MEASURING_MODE_NATURAL);
}

int PanelRenderer::text_width(TextStyle style, std::wstring_view value, UINT dpi) {
    ComPtr<IDWriteTextLayout> layout;
    DWRITE_TEXT_METRICS metrics{};
    if (FAILED(writing_->CreateTextLayout(value.data(), static_cast<UINT32>(value.size()),
        formats_[static_cast<size_t>(style)].Get(), 100000.f, 100.f, &layout)) || FAILED(layout->GetMetrics(&metrics))) {
        return INT_MAX / 2;
    }
    return static_cast<int>(std::ceil(metrics.widthIncludingTrailingWhitespace * dpi / 96.f));
}

std::vector<float> PanelRenderer::text_offsets(TextStyle style, std::wstring_view value) {
    auto& format = formats_[static_cast<size_t>(style)];
    format->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_LEADING);
    ComPtr<IDWriteTextLayout> layout;
    if (FAILED(writing_->CreateTextLayout(value.data(), static_cast<UINT32>(value.size()),
            format.Get(), 100000.f, 100.f, &layout))) return {};
    std::vector<float> offsets(value.size() + 1);
    float y;
    DWRITE_HIT_TEST_METRICS hit{};
    for (UINT32 i = 0; i < offsets.size(); ++i) {
        if (FAILED(layout->HitTestTextPosition(i, FALSE, &offsets[i], &y, &hit))) return {};
    }
    return offsets;
}

void PanelRenderer::text_run(const RECT& clip, TextStyle style, COLORREF color, std::wstring_view value,
    float x_dip, float y_dip, float opacity) {
    if (value.empty() || opacity <= .002f) return;
    const auto box = logical(clip);
    auto& format = formats_[static_cast<size_t>(style)];
    format->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_LEADING);
    const auto line = D2D1::RectF(box.left + x_dip, box.top + y_dip, box.right + 4096.f, box.bottom + y_dip);
    brush_->SetColor(Color(color, opacity));
    target_->PushAxisAlignedClip(box, D2D1_ANTIALIAS_MODE_ALIASED);
    // Stationary places use exactly the same baseline snapping as the final full line.
    const auto options = y_dip == 0.f ? D2D1_DRAW_TEXT_OPTIONS_NONE : D2D1_DRAW_TEXT_OPTIONS_NO_SNAP;
    target_->DrawText(value.data(), static_cast<UINT32>(value.size()), format.Get(), line, brush_.Get(), options);
    target_->PopAxisAlignedClip();
}

bool PanelRenderer::icon(const RECT& rect, const std::shared_ptr<const ShellIcon>& image) {
    auto entry = std::ranges::find(icons_, image, &IconBitmap::image);
    if (entry == icons_.end()) {
        ComPtr<ID2D1Bitmap> bitmap;
        const auto format = D2D1::BitmapProperties(D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED));
        if (FAILED(target_->CreateBitmap(D2D1::SizeU(image->width, image->height), image->pixels.data(),
                image->width * 4, format, &bitmap))) return false;
        entry = icons_.begin() + next_icon_;
        *entry = {image, std::move(bitmap)};
        next_icon_ = (next_icon_ + 1) % icons_.size();
    }
    target_->DrawBitmap(entry->bitmap.Get(), logical(rect), 1.f, D2D1_BITMAP_INTERPOLATION_MODE_LINEAR);
    return true;
}

std::optional<int> NativeEditTextWidth(HWND edit) {
    std::wstring text(static_cast<size_t>(GetWindowTextLengthW(edit)) + 1, L'\0');
    const int count = GetWindowTextW(edit, text.data(), static_cast<int>(text.size()));
    const HDC dc = GetDC(edit);
    if (!dc) return std::nullopt;
    const auto font = reinterpret_cast<HFONT>(SendMessageW(edit, WM_GETFONT, 0, 0));
    const auto previous = font ? SelectObject(dc, font) : nullptr;
    SIZE extent{};
    const bool measured = GetTextExtentPoint32W(dc, text.data(), count, &extent) != FALSE;
    if (previous) SelectObject(dc, previous);
    ReleaseDC(edit, dc);
    if (!measured) return std::nullopt;
    return static_cast<int>(extent.cx);
}

void RevealFittingEditText(HWND edit) {
    const LRESULT origin = SendMessageW(edit, EM_POSFROMCHAR, 0, 0);
    if (origin == -1 || GET_X_LPARAM(origin) >= 0) return;
    RECT viewport{};
    SendMessageW(edit, EM_GETRECT, 0, reinterpret_cast<LPARAM>(&viewport));
    const auto width = NativeEditTextWidth(edit);
    if (!width || *width >= viewport.right - viewport.left) return;

    // A single-line EDIT can retain its previous scroll offset after deleting text.
    // Bring the first character back into view and restore the native insertion point.
    DWORD first = 0, last = 0;
    SendMessageW(edit, EM_GETSEL, reinterpret_cast<WPARAM>(&first), reinterpret_cast<LPARAM>(&last));
    if (first != last) return;
    SendMessageW(edit, EM_SETSEL, 0, 0);
    SendMessageW(edit, EM_SCROLLCARET, 0, 0);
    SendMessageW(edit, EM_SETSEL, first, first);
}

void PaintNativeEdit(HDC target, const RECT& bounds, COLORREF tint, BYTE opacity,
    const std::function<void(HDC, COLORREF)>& print) {
    const int width = bounds.right - bounds.left, height = bounds.bottom - bounds.top;
    if (width <= 0 || height <= 0) return;
    FrameBitmap black, white;
    if (!black.resize(width, height) || !white.resize(width, height)) {
        const int saved = SaveDC(target);
        if (!saved) return;
        SetViewportOrgEx(target, bounds.left, bounds.top, nullptr);
        IntersectClipRect(target, 0, 0, width, height);
        print(target, tint);
        RestoreDC(target, saved);
        return;
    }
    PatBlt(black.dc(), 0, 0, width, height, BLACKNESS);
    PatBlt(white.dc(), 0, 0, width, height, WHITENESS);
    print(black.dc(), RGB(0, 0, 0));
    print(white.dc(), RGB(255, 255, 255));
    GdiFlush();
    const int red = GetRValue(tint) * opacity / 255;
    const int green = GetGValue(tint) * opacity / 255;
    const int blue = GetBValue(tint) * opacity / 255;
    // The difference between the two backgrounds measures the uncovered fraction of each
    // pixel. The black pass already contains the premultiplied glyph or IME selection.
    for (size_t i = 0, count = static_cast<size_t>(width) * height; i < count; ++i) {
        const auto ink = black.pixels()[i], light = white.pixels()[i];
        const int transmission = std::clamp(
            ((int(GetRValue(light)) - GetRValue(ink)) + (int(GetGValue(light)) - GetGValue(ink)) +
                (int(GetBValue(light)) - GetBValue(ink)) + 1) / 3, 0, 255);
        const int alpha = 255 - (255 - opacity) * transmission / 255;
        const auto channel = [alpha, transmission](int value, int bg) {
            return static_cast<std::uint32_t>(std::min(alpha, value + bg * transmission / 255));
        };
        // A 32-bit top-down DIB stores bytes in blue, green, red, alpha order.
        black.pixels()[i] = (static_cast<std::uint32_t>(alpha) << 24) | (channel(GetBValue(ink), red) << 16) |
            (channel(GetGValue(ink), green) << 8) | channel(GetRValue(ink), blue);
    }
    BitBlt(target, bounds.left, bounds.top, width, height, black.dc(), 0, 0, SRCCOPY);
}

void ClipRoundedFrame(FrameBitmap& frame, SIZE size, int radius) {
    radius = std::min({radius, static_cast<int>(size.cx / 2), static_cast<int>(size.cy / 2)});
    auto* pixels = frame.pixels();
    for (int y = 0; y < radius; ++y) {
        for (int x = 0; x < radius; ++x) {
            const float dx = radius - x - .5f, dy = radius - y - .5f;
            const float coverage = radius + .5f - std::sqrt(dx * dx + dy * dy);
            if (coverage >= 1.f) continue;
            const auto mask = static_cast<unsigned>(std::max(coverage, 0.f) * 255.f + .5f);
            for (int row : {y, static_cast<int>(size.cy - 1 - y)}) {
                for (int col : {x, static_cast<int>(size.cx - 1 - x)}) {
                    auto& pixel = pixels[row * size.cx + col];
                    std::uint32_t out = 0;
                    for (int shift = 0; shift < 32; shift += 8) {
                        out |= ((((pixel >> shift) & 255u) * mask + 127) / 255) << shift;
                    }
                    pixel = out;
                }
            }
        }
    }
}

} // namespace palette
