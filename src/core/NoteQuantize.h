// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include "core/Model.h"
#include <algorithm>
#include <limits>
#include <unordered_set>
namespace cw {
struct QuantizeSettings {
    int division = 16;
    double strength = 1, swing = 0;
    bool starts = true, lengths = false;
    int numerator = 1;
};
inline std::size_t quantizeNotes(Pattern &pattern, const std::unordered_set<std::string> &selected,
                                 const std::string &channel, const QuantizeSettings &settings) {
    if (settings.numerator < 1 || settings.numerator > 1024 ||
        settings.division < 1 || settings.division > 1024 || !std::isfinite(settings.strength) ||
        settings.strength < 0 || settings.strength > 1 || !std::isfinite(settings.swing) ||
        settings.swing < 0 || settings.swing > .49)
        throw std::invalid_argument("Invalid quantize settings");
    if (selected.empty() || channel.empty() || settings.strength == 0 ||
        (!settings.starts && !settings.lengths))
        return 0;
    auto candidate = pattern;
    std::size_t changed = 0;
    const auto stepNumerator=4*settings.numerator;
    const double step = double(stepNumerator) / settings.division;
    for (auto &note : candidate.notes) {
        if (note.channelId != channel || !selected.contains(note.id))
            continue;
        const auto before = note;
        if (!std::isfinite(note.start.value()) || note.start.value() < 0 ||
            note.start.value() > 1000000 || !std::isfinite(note.duration.value()) ||
            note.duration.value() <= 0 || note.duration.value() > 1000000)
            throw std::invalid_argument("Invalid note timing for quantize");
        if (settings.starts) {
            const auto base = std::int64_t(std::floor(note.start.value() / step));
            double nearest = 0, distance = std::numeric_limits<double>::max();
            std::int64_t index = 0;
            for (auto k = std::max<std::int64_t>(0, base - 1); k <= base + 2; ++k) {
                const auto target = (double(k) + (k % 2 ? settings.swing : 0)) * step;
                const auto delta = std::abs(target - note.start.value());
                if (delta <= distance) {
                    distance = delta;
                    nearest = target;
                    index = k;
                }
            }
            const auto targetBeat = settings.swing == 0 ? Beat{index * stepNumerator, settings.division}
                                                        : Beat::fromDouble(nearest);
            if (!(note.start == targetBeat))
                note.start =
                    settings.strength == 1 && settings.swing == 0
                        ? targetBeat
                        : Beat::fromDouble(note.start.value() +
                                           (nearest - note.start.value()) * settings.strength);
        }
        if (settings.lengths) {
            const auto index =
                std::max<std::int64_t>(1, std::llround(note.duration.value() / step));
            const Beat targetBeat{index * stepNumerator, settings.division};
            if (!(note.duration == targetBeat))
                note.duration =
                    settings.strength == 1
                        ? targetBeat
                        : Beat::fromDouble(std::max(
                              1e-6, note.duration.value() + (index * step - note.duration.value()) *
                                                                settings.strength));
        }
        if (!(before == note))
            ++changed;
    }
    if (changed)
        pattern = std::move(candidate);
    return changed;
}
} // namespace cw
