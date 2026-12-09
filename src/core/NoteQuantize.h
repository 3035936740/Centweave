// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include "core/Model.h"
#include <algorithm>
#include <limits>
#include <map>
#include <unordered_set>
namespace cw {
struct QuantizeSettings {
    int division = 16;
    double strength = 1, swing = 0;
    bool starts = true, lengths = false;
    int numerator = 1;
    bool ends = false, moveControllers = false;
    int catchTicks = 0, safeTicks = 0, roughTicks = 0;
    std::array<double,4> groove{};
};
inline double quantizeGridBeat(const QuantizeSettings &settings, std::int64_t index) {
    const auto offset=settings.groove[std::size_t(index%4)]+(index%2?settings.swing:0.);
    return (double(index)+(index?std::clamp(offset,-.49,.49):0.))*4.*settings.numerator/settings.division;
}
inline std::size_t quantizeNotes(Pattern &pattern, const std::unordered_set<std::string> &selected,
                                 const std::string &channel, const QuantizeSettings &settings) {
    if (settings.numerator < 1 || settings.numerator > 1024 ||
        settings.division < 1 || settings.division > 1024 || !std::isfinite(settings.strength) ||
        settings.strength < 0 || settings.strength > 1 || !std::isfinite(settings.swing) ||
        settings.swing < 0 || settings.swing > .49)
        throw std::invalid_argument("Invalid quantize settings");
    if (selected.empty() || channel.empty() || settings.strength == 0 ||
        (!settings.starts && !settings.lengths && !settings.ends))
        return 0;
    auto candidate = pattern;
    std::size_t changed = 0;
    const auto stepNumerator=4*settings.numerator;
    const double step = double(stepNumerator) / settings.division;
    std::map<std::pair<unsigned,double>,Beat> movedStarts;
    for (auto &note : candidate.notes) {
        if (note.channelId != channel || !selected.contains(note.id))
            continue;
        const auto before = note;
        if (!std::isfinite(note.start.value()) || note.start.value() < 0 ||
            note.start.value() > 1000000 || !std::isfinite(note.duration.value()) ||
            note.duration.value() <= 0 || note.duration.value() > 1000000)
            throw std::invalid_argument("Invalid note timing for quantize");
        const auto quantizePosition=[&](Beat position){
            const auto base = std::int64_t(std::floor(position.value() / step));
            double nearest = 0, distance = std::numeric_limits<double>::max();
            std::int64_t index = 0;
            for (auto k = std::max<std::int64_t>(0, base - 1); k <= base + 2; ++k) {
                const auto target = quantizeGridBeat(settings,k);
                const auto delta = std::abs(target - position.value());
                if (delta <= distance) {
                    distance = delta;
                    nearest = target;
                    index = k;
                }
            }
            if((settings.catchTicks>0 && distance>settings.catchTicks/480.) ||
               (settings.safeTicks>0 && distance<=settings.safeTicks/480.))return position;
            if(distance<1e-9 && !settings.roughTicks)return position;
            const bool straight=settings.swing==0 && std::ranges::all_of(settings.groove,[](double value){return value==0.;});
            if(settings.roughTicks>0){
                std::uint64_t hash=14695981039346656037ull;
                for(unsigned char c:note.id)hash=(hash^c)*1099511628211ull;
                nearest+=(double(hash%2001)/1000.-1.)*settings.roughTicks/480.;
            }
            return settings.strength==1 && straight && !settings.roughTicks?
                Beat{index*stepNumerator,settings.division}:
                Beat::fromDouble(std::max(0.,position.value()+(nearest-position.value())*settings.strength));
        };
        if(settings.starts){
            note.start=quantizePosition(note.start);
            if(settings.moveControllers && note.start!=before.start)
                movedStarts.emplace(std::pair{note.midiChannel,before.start.value()},note.start);
        }
        if(settings.ends){
            const auto end=quantizePosition(Beat::fromDouble(before.start.value()+before.duration.value()));
            note.duration=Beat::fromDouble(std::max(1e-6,end.value()-note.start.value()));
        }else if (settings.lengths) {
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
    for(auto &event:candidate.midiControls){
        if(event.kind!=MidiControlKind::Controller || event.channelId!=channel || event.consumed)continue;
        const auto shifted=movedStarts.find({event.midiChannel,event.at.value()});
        if(shifted!=movedStarts.end())event.at=shifted->second;
    }
    if (changed)
        pattern = std::move(candidate);
    return changed;
}
} // namespace cw
