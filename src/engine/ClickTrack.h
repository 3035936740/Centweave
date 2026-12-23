// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include "core/Model.h"
#include <algorithm>
#include <cmath>
#include <limits>
#include <numbers>
#include <utility>
namespace cw {
class ClickPulse {
    static constexpr double duration = .020;
    double rate_ = 48000, hz_ = 1120, attackHz_ = 2700;
    unsigned age_ = 1000000;
    float level_ = 0;

  public:
    void prepare(double rate) {
        rate_ = rate;
        reset();
    }
    void reset() {
        age_ = 1000000;
        level_ = 0;
    }
    void trigger(bool accent, float gain = 1.f) {
        age_ = 0;
        hz_ = accent ? 1760 : 1120;
        attackHz_ = accent ? 3400 : 2700;
        level_ = (accent ? .12f : .075f) * gain;
    }
    bool active() const noexcept {return age_ < rate_ * duration;}
    float sample() noexcept {
        if (!active())
            return 0;
        const double t = age_++ / rate_;
        const double phase = 2 * std::numbers::pi * t;
        const double decay = 1 - t / duration;
        const double body = .85 * std::sin(hz_ * phase);
        // A short bright attack keeps the beat distinct when pitched notes overlap it.
        const double strike = t < .006 ? .24 * (1 - t / .006) * std::sin(attackHz_ * phase) : 0;
        return float(level_ * decay * decay * (body + strike));
    }
};
// Configured off the audio thread; playback only reads fixed storage.
class ClickTrack {
    struct Meter {
        double start;
        int numerator, denominator;
    };
    std::vector<Meter> meters_;
    TempoMap tempo_;
    double rate_ = 48000, nextBeat_ = 0;
    std::uint64_t nextFrame_ = 0, expectedFrame_ = std::numeric_limits<std::uint64_t>::max();
    bool accent_ = true;
    ClickPulse pulse_;
    void schedule(double beat) noexcept {
        auto it = std::upper_bound(meters_.begin(), meters_.end(), beat + 1e-10,
                                   [](double b, const Meter &m) { return b < m.start; });
        if (it != meters_.begin())
            --it;
        const double step = 4. / it->denominator;
        auto tick = std::ceil((beat - it->start) / step - 1e-9);
        nextBeat_ = it->start + tick * step;
        accent_ = std::fmod(tick, double(it->numerator)) == 0 ||
                  (it->denominator == 8 && it->numerator > 3 && it->numerator % 3 == 0 &&
                   std::fmod(tick, 3.) == 0);
        auto following = it + 1;
        if (following != meters_.end() && nextBeat_ >= following->start - 1e-10) {
            nextBeat_ = following->start;
            accent_ = true;
        }
        nextFrame_ = std::uint64_t(std::llround(tempo_.secondsAt(nextBeat_) * rate_));
    }

  public:
    void prepare(const Document &d, double rate) {
        if (!std::isfinite(rate) || rate <= 0)
            throw std::invalid_argument("Invalid click sample rate");
        rate_ = rate;
        tempo_ = TempoMap(d);
        meters_.clear();
        auto initial = meterAt(d, 0);
        meters_.push_back({0, initial.numerator, initial.denominator});
        for (const auto &m : d.markers)
            if (m.type == "meter" && m.arrangementGlobal() && m.at.value() > 0)
                meters_.push_back({m.at.value(), m.numerator, m.denominator});
        std::stable_sort(meters_.begin(), meters_.end(),
                         [](const auto &a, const auto &b) { return a.start < b.start; });
        pulse_.prepare(rate);
        seek(0);
    }
    void reset() noexcept {
        pulse_.reset();
        expectedFrame_ = std::numeric_limits<std::uint64_t>::max();
    }
    void seek(std::uint64_t frame) noexcept {
        reset();
        // Include a tick that rounded to this sample, even if its exact
        // time falls just before the cursor's integer sample position.
        const auto beat=tempo_.beatAt(std::max(0.,double(frame)-.5)/rate_);
        schedule(beat);
        if(nextFrame_<frame)schedule(nextBeat_+1e-7);
        expectedFrame_=frame;
    }
    void retime(ClickTrack &prepared) noexcept {
        // A shared-prefix update keeps any click already in flight. Only
        // the next scheduled beat needs to be projected onto the new map.
        std::swap(tempo_,prepared.tempo_);
        nextFrame_=std::uint64_t(std::llround(tempo_.secondsAt(nextBeat_)*rate_));
    }
    void continuePulse(const ClickTrack &previous,std::uint64_t oldFrame,std::uint64_t newFrame) noexcept {
        // The pulse ages in output samples. Keep the next musical tick too,
        // since the jump can round back onto the beat that just sounded.
        if(previous.expectedFrame_!=oldFrame || !previous.pulse_.active())return;
        pulse_=previous.pulse_;
        schedule(previous.nextBeat_);
        expectedFrame_=newFrame;
    }
    float sample(std::uint64_t frame) noexcept {
        if (frame != expectedFrame_) seek(frame);
        if (frame >= nextFrame_) {
            pulse_.trigger(accent_, 3.f);
            schedule(nextBeat_ + 1e-7);
        }
        expectedFrame_ = frame + 1;
        return pulse_.sample();
    }
};
class CountIn {
    std::uint64_t elapsed_ = 0, total_ = 0, nextFrame_ = 0;
    double step_ = 24000;
    unsigned tick_ = 0, numerator_ = 4, denominator_ = 4;
    ClickPulse pulse_;

  public:
    void prepare(double rate, int bars, double bpm, int numerator, int denominator) {
        if (bars == 0) {
            reset();
            return;
        }
        if (!std::isfinite(rate) || rate <= 0 || !std::isfinite(bpm) || bpm < Document::minBpm || bpm > Document::maxBpm ||
            bars < 0 || bars > 2 || numerator < 1 || numerator > Marker::maxMeterNumerator ||
            denominator < 1 || denominator > Marker::maxMeterDenominator)
            throw std::invalid_argument("Invalid count-in settings");
        step_ = rate * 60 / bpm * 4 / denominator;
        numerator_ = numerator;
        denominator_ = denominator;
        total_ = std::uint64_t(std::llround(step_ * bars * numerator));
        elapsed_ = nextFrame_ = tick_ = 0;
        pulse_.prepare(rate);
    }
    void reset() noexcept {
        elapsed_ = total_ = nextFrame_ = tick_ = 0;
        pulse_.reset();
    }
    std::uint64_t remaining() const noexcept {
        return total_ - elapsed_;
    }
    float sample() noexcept {
        if (!remaining())
            return 0;
        if (elapsed_ >= nextFrame_) {
            pulse_.trigger(tick_ % numerator_ == 0 || (denominator_ == 8 && numerator_ > 3 &&
                                                       numerator_ % 3 == 0 && tick_ % 3 == 0));
            nextFrame_ = std::uint64_t(std::llround(++tick_ * step_));
        }
        ++elapsed_;
        return pulse_.sample();
    }
};
} // namespace cw
