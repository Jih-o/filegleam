#pragma once

#include <algorithm>
#include <chrono>

namespace palette {

inline double MotionTime() {
    using namespace std::chrono;
    return duration<double, std::milli>(steady_clock::now().time_since_epoch()).count();
}

enum class Easing { Glide, Bounce, Close };

class MotionValue {
public:
    explicit MotionValue(float value = 0) : from_(value), target_(value) {}
    float target() const { return target_; }
    bool active(double now) const { return now < start_ + duration_; }
    float at(double now) const {
        if (!active(now) || duration_ == 0) return target_;
        const float t = std::clamp(static_cast<float>((now - start_) / duration_), 0.f, 1.f);
        const float q = 1.f - t;
        float progress = 1.f - q * q * q;
        if (easing_ == Easing::Bounce) progress = 1.f + q * q * (1.8f - 2.8f * q);
        if (easing_ == Easing::Close) progress = t * t * (3.f - 2.f * t);
        return from_ + (target_ - from_) * progress;
    }
    void snap(float value) { from_ = target_ = value; start_ = duration_ = 0; }
    void to(float value, double now, double duration, Easing easing = Easing::Glide) {
        if (duration <= 0) { snap(value); return; }
        if (target_ == value) return;
        from_ = at(now);
        target_ = value;
        start_ = now;
        duration_ = duration;
        easing_ = easing;
    }
private:
    float from_, target_;
    double start_ = 0, duration_ = 0;
    Easing easing_ = Easing::Glide;
};

} // namespace palette
