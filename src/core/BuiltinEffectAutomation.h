// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once

#include "core/Model.h"
#include <charconv>
#include <cmath>

namespace cw {
enum class BuiltinEffectParameter : std::size_t {
    ReverbEnabled, WetMix, Room, Decay, PreDelay, LowCut, HighCut, Damping, Modulation, Reflections,
    LimiterEnabled, Ceiling, Lookahead, Release, Drive,
    CompressorEnabled, Threshold, Ratio, CompressorAttack, CompressorRelease,
    DelayEnabled, DelayTime, DelayFeedback, DelayMix, Count
};

struct BuiltinEffectControl {
    const char *key, *label, *unit, *format;
    double minimum, maximum, step;
    double MixerStrip::*number = nullptr;
    bool MixerStrip::*toggle = nullptr;
    double scale = 1.;

    double value(const MixerStrip &strip) const noexcept {
        return toggle ? double(strip.*toggle) : strip.*number * scale;
    }
    void set(MixerStrip &strip, double value) const noexcept {
        if(toggle)strip.*toggle = value >= .5;
        else strip.*number = value / scale;
    }
};

inline constexpr BuiltinEffectControl builtinEffectControls[] = {
    {"reverb-enabled", "Built-in reverb", "", "%.0f", 0, 1, 1, nullptr, &MixerStrip::reverbEnabled},
    {"wet", "Wet mix", "%", "%.1f", 0, 100, .1, &MixerStrip::reverbMix, nullptr, 100.},
    {"room", "Room size", "ms", "%.1f", 10, 200, 1, &MixerStrip::reverbRoomMs},
    {"decay", "Decay RT60", "s", "%.2f", .03, 60, .05, &MixerStrip::reverbRt60},
    {"pre-delay", "Pre-delay", "ms", "%.1f", 0, 500, 1, &MixerStrip::reverbPreDelayMs},
    {"low-cut", "Low cut", "Hz", "%.0f", 10, 500, 1, &MixerStrip::reverbLowCutHz},
    {"high-cut", "High cut", "Hz", "%.0f", 1000, 20000, 10, &MixerStrip::reverbHighCutHz},
    {"damping", "Damping", "", "%.2f", 1, 10, .1, &MixerStrip::reverbDamping},
    {"modulation", "Reverb detune", "", "%.2f", 0, 50, .5, &MixerStrip::reverbDetune},
    {"reflections", "Early reflections", "", "%.2f", 0, 2.5, .05, &MixerStrip::reverbEarly},
    {"limiter-enabled", "Lookahead limiter", "", "%.0f", 0, 1, 1, nullptr, &MixerStrip::limiterEnabled},
    {"ceiling", "Ceiling", "dBFS", "%.1f", -24, 0, .1, &MixerStrip::limiterCeilingDb},
    {"lookahead", "Lookahead", "ms", "%.2f", 1, 20, .1, &MixerStrip::limiterLookaheadMs},
    {"release", "Release", "ms", "%.0f", 1, 1000, 1, &MixerStrip::limiterReleaseMs},
    {"drive", "Input gain", "dB", "%.1f", -12, 24, .1, &MixerStrip::limiterDriveDb},
    {"compressor-enabled", "Compressor", "", "%.0f", 0, 1, 1, nullptr, &MixerStrip::compressorEnabled},
    {"compressor-threshold", "Threshold", "dB", "%.1f", -60, 0, .1, &MixerStrip::thresholdDb},
    {"compressor-ratio", "Ratio", ":1", "%.2f", 1, 20, .1, &MixerStrip::ratio},
    {"compressor-attack", "Attack", "ms", "%.1f", .1, 1000, .1, &MixerStrip::attackMs},
    {"compressor-release", "Release", "ms", "%.0f", 1, 5000, 1, &MixerStrip::releaseMs},
    {"delay-enabled", "Stereo delay", "", "%.0f", 0, 1, 1, nullptr, &MixerStrip::delayEnabled},
    {"delay-time", "Delay time", "ms", "%.1f", 1, 2000, 1, &MixerStrip::delayMs},
    {"delay-feedback", "Feedback", "%", "%.1f", 0, 95, .1, &MixerStrip::delayFeedback, nullptr, 100.},
    {"delay-wet", "Wet mix", "%", "%.1f", 0, 100, .1, &MixerStrip::delayMix, nullptr, 100.},
};
inline constexpr auto builtinEffectCount = std::size_t(BuiltinEffectParameter::Count);
static_assert(std::size(builtinEffectControls) == builtinEffectCount);
using BuiltinEffectValues = std::array<double, builtinEffectCount>;

inline constexpr const BuiltinEffectControl &builtinEffectControl(BuiltinEffectParameter parameter) noexcept {
    return builtinEffectControls[std::size_t(parameter)];
}
inline constexpr auto builtinEffectBit(BuiltinEffectParameter parameter) noexcept {
    return std::uint32_t{1} << std::size_t(parameter);
}
inline constexpr bool isReverbParameter(BuiltinEffectParameter parameter) noexcept {
    return parameter < BuiltinEffectParameter::LimiterEnabled;
}

inline constexpr const char *builtinEffectName(BuiltinEffectParameter parameter) noexcept {
    if(isReverbParameter(parameter))return "Built-in reverb";
    if(parameter < BuiltinEffectParameter::CompressorEnabled)return "Lookahead limiter";
    if(parameter < BuiltinEffectParameter::DelayEnabled)return "Compressor";
    return "Stereo delay";
}

struct BuiltinEffectTarget {
    std::size_t bus;
    BuiltinEffectParameter parameter;
    bool operator==(const BuiltinEffectTarget &) const = default;
};
inline std::optional<BuiltinEffectTarget> builtinEffectTarget(std::string_view key) {
    if(!key.starts_with("builtin-fx:"))return {};
    key.remove_prefix(11);
    const auto colon = key.find(':');
    if(colon == 0 || colon == std::string_view::npos || (colon > 1 && key.front() == '0'))return {};
    std::size_t bus = 0;
    const auto end = key.data() + colon;
    const auto parsed = std::from_chars(key.data(), end, bus);
    if(parsed.ec != std::errc{} || parsed.ptr != end || bus > 32)return {};
    key.remove_prefix(colon + 1);
    for(std::size_t i = 0; i < builtinEffectCount; ++i)
        if(key == builtinEffectControls[i].key)return BuiltinEffectTarget{bus, BuiltinEffectParameter(i)};
    return {};
}
inline std::string builtinEffectKey(BuiltinEffectTarget target) {
    return "builtin-fx:" + std::to_string(target.bus) + ":" + builtinEffectControl(target.parameter).key;
}

inline bool validBuiltinEffectValue(BuiltinEffectParameter parameter, double value) noexcept {
    const auto &control = builtinEffectControl(parameter);
    return std::isfinite(value) && value >= control.minimum && value <= control.maximum;
}

inline std::array<std::uint32_t, 33> builtinEffectPreparation(const Document &document) {
    using P = BuiltinEffectParameter;
    constexpr auto prepared = builtinEffectBit(P::ReverbEnabled) | builtinEffectBit(P::LimiterEnabled) | builtinEffectBit(P::Lookahead);
    std::array<std::uint32_t, 33> result{};
    for(const auto &lane : document.automation)
        if(const auto target = builtinEffectTarget(lane.parameter); target && !lane.points.empty())
            result[target->bus] |= builtinEffectBit(target->parameter) & prepared;
    return result;
}
} // namespace cw
