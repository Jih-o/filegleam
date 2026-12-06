#pragma once

#include <windows.h>
#include <cstdint>
#include <memory>

namespace palette {

class GlassWindow {
public:
    GlassWindow();
    ~GlassWindow();
    bool attach(HWND window);
    bool has_blur() const;
    bool present(const std::uint32_t* pixels, SIZE canvas, float height, float radius, float scale, float opacity, bool blur);
private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace palette
