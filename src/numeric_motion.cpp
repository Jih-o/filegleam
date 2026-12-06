#include "numeric_motion.hpp"
#include "quick_actions.hpp"

#include <algorithm>
#include <cmath>

namespace palette {
namespace {
constexpr int Prefix = 1000, Suffix = 1001, Point = 1002, ExponentMark = 1003, ExponentSign = 1004;
constexpr int Separator = 2000, ExponentDigit = 3000;
bool Digit(wchar_t c) { return c >= L'0' && c <= L'9'; }
}

void RollingNumber::clear() {
    text_.clear();
    tracks_.clear();
    duration_ = 0;
}

RollingNumber::Pose RollingNumber::sample(const Track& track, double now) const {
    if (!active(now)) return track.to;
    const float t = std::clamp(static_cast<float>((now - start_) / duration_), 0.f, 1.f);
    const float p = t * t * (3.f - 2.f * t);
    return {std::lerp(track.from.x, track.to.x, p), std::lerp(track.from.y, track.to.y, p),
        std::lerp(track.from.opacity, track.to.opacity, p), std::lerp(track.from.blur, track.to.blur, p)};
}

void RollingNumber::retarget(PanelRenderer& renderer, TextStyle style, std::wstring_view text,
    size_t number_start, double now, bool animate) {
    const bool negative = number_start < text.size() && text[number_start] == L'-';
    const size_t first = std::min(number_start, text.size()) + (negative ? 1 : 0);
    auto tail = text.substr(first);
    const auto magnitude = ParseDecimal(tail);
    const auto offsets = renderer.text_offsets(style, text);
    const bool entering = text_.empty();
    text_ = text;
    number_start_ = number_start;
    if (!magnitude || offsets.empty()) {
        tracks_.clear();
        finish();
        return;
    }
    // Freeze every visible layer before changing targets. A quick reversal can
    // reuse the departing glyph itself instead of introducing a third copy.
    for (auto& track : tracks_) track.from = sample(track, now);
    std::erase_if(tracks_, [](const Track& t) { return t.from.opacity < .005f; });
    const double next_value = negative ? -*magnitude : *magnitude;
    const float direction = !entering && next_value < value_ ? -1.f : 1.f;
    value_ = next_value;
    width_ = offsets.back();
    const float travel = (style == TextStyle::Answer ? 18.f : 10.f) * direction;
    const float blur = style == TextStyle::Answer ? 4.2f : 2.4f;
    std::vector<Track> next;
    auto part = [&](int key, size_t begin, size_t end, bool digit) {
        if (begin >= end) return;
        const auto glyph = text.substr(begin, end-begin);
        Pose to{offsets[begin]};
        Pose from{to.x, digit ? travel : 0.f, 0.f, digit ? blur : 0.f};
        const auto old = std::ranges::find_if(tracks_, [&](const Track& t) { return t.place == key && t.glyph == glyph; });
        if (old != tracks_.end()) {
            from = old->from;
            tracks_.erase(old);
        } else {
            const auto previous = std::ranges::find(tracks_, key, &Track::place);
            if (previous != tracks_.end()) from.x = previous->from.x;
        }
        next.push_back({key, digit, std::wstring(glyph), offsets[end] - offsets[begin], from, to});
    };
    part(Prefix, 0, first, false);
    const size_t end = text.size() - tail.size();
    size_t integer_end = first;
    int place = 0;
    while (integer_end < end && (Digit(text[integer_end]) || text[integer_end] == L',')) {
        if (Digit(text[integer_end])) ++place;
        ++integer_end;
    }
    for (size_t i = first; i < integer_end; ++i) {
        if (Digit(text[i])) part(--place, i, i+1, true);
        else part(Separator + place, i, i+1, false);
    }
    size_t i = integer_end;
    if (i < end && text[i] == L'.') {
        part(Point, i, i+1, false);
        for (++i; i < end && Digit(text[i]); ++i) part(--place, i, i+1, true);
    }
    if (i < end) {
        part(ExponentMark, i, i+1, false);
        ++i;
        if (i < end && !Digit(text[i])) { part(ExponentSign, i, i+1, false); ++i; }
        for (; i < end; ++i) part(ExponentDigit + static_cast<int>(end-i), i, i+1, true);
    }
    part(Suffix, end, text.size(), false);
    for (auto& old : tracks_) {
        const auto incoming = std::ranges::find(next, old.place, &Track::place);
        old.to = {incoming == next.end() ? old.from.x : incoming->to.x, old.digit ? -travel : 0.f, 0.f,
            old.digit ? blur : 0.f};
    }
    tracks_.insert(tracks_.end(), std::make_move_iterator(next.begin()), std::make_move_iterator(next.end()));
    start_ = now;
    duration_ = animate ? 270 : 0;
}

void RollingNumber::draw(PanelRenderer& renderer, RECT bounds, TextStyle style, COLORREF color,
    std::wstring_view text, size_t number_start, UINT dpi, double now, bool animate,
    std::vector<FocusRegion>& focus) {
    if (text_ != text || number_start_ != number_start) retarget(renderer, style, text, number_start, now, animate);
    if (!animate) finish();
    const float scale = dpi / 96.f;
    if (!active(now) || width_ * scale > bounds.right - bounds.left) {
        renderer.text(bounds, style, color, text);
        return;
    }
    const size_t first = focus.size();
    for (const auto& track : tracks_) {
        const Pose pose = sample(track, now);
        renderer.text_run(bounds, style, color, track.glyph, pose.x, pose.y, pose.opacity);
        if (!track.digit || pose.opacity < .03f || pose.blur < .15f) continue;
        RECT column = bounds;
        column.left += std::lround(pose.x * scale);
        column.right = std::min(bounds.right, bounds.left + std::lround((pose.x + track.width) * scale));
        if (column.left < column.right) focus.push_back({column, pose.blur * scale * std::min(1.f, pose.opacity * 3.f)});
    }
    // Outgoing and incoming glyphs occupy the same column. Filter their composited
    // pixels once. Adjacent moving places may share the pass during a carry.
    auto begin = focus.begin() + first;
    std::sort(begin, focus.end(), [](const FocusRegion& a, const FocusRegion& b) { return a.rect.left < b.rect.left; });
    size_t count = first;
    for (size_t j = first; j < focus.size(); ++j) {
        const auto region = focus[j];
        if (count > first && region.rect.left <= focus[count-1].rect.right) {
            focus[count-1].rect.right = std::max(focus[count-1].rect.right, region.rect.right);
            focus[count-1].sigma = std::max(focus[count-1].sigma, region.sigma);
        } else focus[count++] = region;
    }
    focus.resize(count);
}

} // namespace palette
