#pragma once

#include "panel_renderer.hpp"

namespace palette {

struct ShadowMargins { int side, top, bottom; };
ShadowMargins GetShadowMargins(UINT dpi);
bool RenderWindowShadow(FrameBitmap& bitmap, SIZE body, int radius, UINT dpi, bool dark);

class WindowShadow {
public:
    ~WindowShadow();
    void present(HWND owner, const RECT& body, int radius, UINT dpi, BYTE opacity, bool dark);
    void move_to(POINT body_origin);
    void hide();
    void reset();
private:
    bool create(HWND owner);
    HWND window_ = nullptr;
    FrameBitmap bitmap_;
    SIZE body_{};
    ShadowMargins margins_{};
    POINT origin_{};
    UINT dpi_ = 0;
    int radius_ = 0;
    BYTE opacity_ = 0;
    bool dark_ = false;
};

} // namespace palette
