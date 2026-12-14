// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include <algorithm>
#include <cmath>
#include <span>

namespace cw {
// Non-owning view of the stereo snapshot on the UI thread. Periods are measured
// in fractional samples: rounding a cycle to whole frames creates false drift.
class OscilloscopeTrace {
    std::span<const float> stereo_;
    int channel_;
    double start_ = 0, period_ = 0;

    double at(int frame) const noexcept {
        const auto pair = stereo_.subspan(2 * std::size_t(frame), 2);
        const double value = channel_ == 0 ? (double(pair[0]) + pair[1]) * .5 : pair[channel_ - 1];
        return std::isfinite(value) ? value : 0;
    }
    double interpolate(double frame) const noexcept {
        const auto i = int(frame);
        return std::lerp(at(i), at(i + 1), frame - i);
    }

  public:
    double peak = 0;
    double errorPercent = 0;
    bool ready() const noexcept { return period_ > 0; }
    double sample(double phase) const noexcept {
        return ready() ? interpolate(start_ + std::clamp(phase, 0., 2.) * period_) : 0.;
    }

    OscilloscopeTrace(std::span<const float> stereo, double rate, double hz, int channel)
        : stereo_(stereo), channel_(channel) {
        if (!(rate > 0 && hz > 0) || channel < 0 || channel > 2) return;
        const int frames = int(stereo.size() / 2);
        const double period = rate / hz;
        if (!(period >= 2 && 2 * period <= frames - 2)) return;
        period_ = period;
        start_ = frames - 2 - 2 * period;
        // Trigger on the steepest rising zero crossing in the preceding cycle.
        // Only the origin moves. Both cycles use exactly the requested time base.
        const int first = std::max(1, int(start_ - period) + 1);
        double slope = 0;
        for (int i = int(start_); i >= first; --i) {
            const double a = at(i - 1), b = at(i);
            if (a <= 0 && b > 0 && b - a > slope) {
                slope = b - a;
                start_ = i - 1 - a / slope;
            }
        }
        double energy = 0, difference = 0;
        for (int i = 0; i < period; ++i) {
            const double a = interpolate(start_ + i), b = interpolate(start_ + i + period);
            peak = std::max({peak, std::abs(a), std::abs(b)});
            energy += (a * a + b * b) * .5;
            difference += (a - b) * (a - b);
        }
        if (energy > 0) errorPercent = 100 * std::sqrt(difference / energy);
    }
};
} // namespace cw
