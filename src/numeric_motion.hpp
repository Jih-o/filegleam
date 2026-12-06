#pragma once

#include "panel_renderer.hpp"
#include <string>

namespace palette {

struct FocusRegion { RECT rect; float sigma; };

// A separate track per decimal place lets a new value interrupt a roll at
// its current position, even when the number of integer or fraction digits changes.
class RollingNumber {
public:
    void draw(PanelRenderer& renderer, RECT bounds, TextStyle style, COLORREF color,
        std::wstring_view text, size_t number_start, UINT dpi, double now, bool animate,
        std::vector<FocusRegion>& focus);
    void clear();
    void finish() { duration_ = 0; }
    bool active(double now) const { return now < start_ + duration_; }
private:
    struct Pose { float x = 0, y = 0, opacity = 1, blur = 0; };
    struct Track {
        int place;
        bool digit;
        std::wstring glyph;
        float width;
        Pose from, to;
    };
    Pose sample(const Track& track, double now) const;
    void retarget(PanelRenderer& renderer, TextStyle style, std::wstring_view text,
        size_t number_start, double now, bool animate);
    std::wstring text_;
    size_t number_start_ = 0;
    double value_ = 0, start_ = 0, duration_ = 0;
    float width_ = 0;
    std::vector<Track> tracks_;
};

} // namespace palette
