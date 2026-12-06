#pragma once

#include <d2d1.h>
#include <dwrite.h>
#include <wincodec.h>
#include <wrl/client.h>

#include <array>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string_view>
#include <vector>
#include <span>

namespace palette {

struct ShellIcon;

enum class TextStyle { Input, Title, Path, Detail, Answer, Icon, SmallIcon, Count };

class FrameBitmap {
public:
    FrameBitmap() = default;
    ~FrameBitmap();
    FrameBitmap(const FrameBitmap&) = delete;
    FrameBitmap& operator=(const FrameBitmap&) = delete;
    bool resize(int width, int height);
    void draw_edit_caret(HWND edit, const RECT& bounds, UINT dpi, COLORREF color, bool composing);
    HDC dc() const { return dc_; }
    SIZE size() const { return size_; }
    std::uint32_t* pixels() const { return pixels_; }
    bool copy_from(const FrameBitmap& source);
    void blend_from(const FrameBitmap& previous, float progress, const RECT& live_edit, std::uint32_t background,
        std::span<const RECT> live_labels = {});
    void soften(RECT area, float sigma_pixels, std::optional<std::uint32_t> edge_color = std::nullopt);
private:
    HDC dc_ = nullptr;
    HBITMAP bitmap_ = nullptr;
    HGDIOBJ original_ = nullptr;
    std::uint32_t* pixels_ = nullptr;
    SIZE size_{};
    std::vector<std::uint32_t> blur_scratch_;
};

class PanelRenderer {
public:
    bool initialize();
    bool begin(const RECT& bounds, UINT dpi, COLORREF background, BYTE opacity);
    bool present(HDC destination, const RECT& bounds);
    void fill(const RECT& rect, COLORREF color, float opacity = 1.0f);
    void rounded(const RECT& rect, float radius_dip, COLORREF color, float opacity = 1.0f,
        std::optional<COLORREF> outline = std::nullopt);
    void text(const RECT& rect, TextStyle style, COLORREF color, std::wstring_view value, bool centered = false);
    void text_run(const RECT& clip, TextStyle style, COLORREF color, std::wstring_view value,
        float x_dip, float y_dip, float opacity);
    std::vector<float> text_offsets(TextStyle style, std::wstring_view value);
    bool icon(const RECT& rect, const std::shared_ptr<const ShellIcon>& image);
    int text_width(TextStyle style, std::wstring_view value, UINT dpi);

private:
    bool ensure_surface(int width, int height);
    D2D1_RECT_F logical(const RECT& rect) const;
    void discard_surface();

    Microsoft::WRL::ComPtr<ID2D1Factory> drawing_;
    Microsoft::WRL::ComPtr<IDWriteFactory> writing_;
    Microsoft::WRL::ComPtr<IDWriteRenderingParams> text_params_;
    Microsoft::WRL::ComPtr<IWICImagingFactory> imaging_;
    std::array<Microsoft::WRL::ComPtr<IDWriteTextFormat>, static_cast<size_t>(TextStyle::Count)> formats_;
    Microsoft::WRL::ComPtr<IWICBitmap> bitmap_;
    Microsoft::WRL::ComPtr<ID2D1RenderTarget> target_;
    Microsoft::WRL::ComPtr<ID2D1SolidColorBrush> brush_;
    struct IconBitmap {
        std::shared_ptr<const ShellIcon> image;
        Microsoft::WRL::ComPtr<ID2D1Bitmap> bitmap;
    };
    std::array<IconBitmap, 16> icons_{};
    size_t next_icon_ = 0;
    int width_ = 0;
    int height_ = 0;
    float dip_per_pixel_ = 1.0f;
};

// Keep Windows' edit layout, selection and IME drawing when the control sits on glass.
std::optional<int> NativeEditTextWidth(HWND edit);
void RevealFittingEditText(HWND edit);
void PaintNativeEdit(HDC target, const RECT& bounds, COLORREF tint, BYTE opacity,
    const std::function<void(HDC, COLORREF)>& print);
void ClipRoundedFrame(FrameBitmap& frame, SIZE size, int radius);

} // namespace palette
