// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include "core/FrameworkNotation.h"
#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>
#include <limits>
#include <stdexcept>

namespace cw {
inline std::optional<std::uint32_t> appearanceColor(std::string_view value) {
    if (value.size() != 7 || value.front() != '#') return {};
    std::uint32_t rgb = 0;
    const auto [end, error] = std::from_chars(value.data()+1, value.data()+value.size(), rgb, 16);
    if (error != std::errc{} || end != value.data()+value.size()) return {};
    return rgb;
}

inline bool hasScaleAppearance(const ScaleAppearance &a) {
    return a.frameworkBackground || a.frameworkDegrees || a.frameworkNotes || !a.degrees.empty() ||
        !a.backgroundEnabled || !a.degreesEnabled || !a.noteColorsEnabled;
}

class AppearancePitchGrid {
    bool mapped_;
    double root_;
    std::vector<double> positions_;
    std::vector<int> keys_;
    std::vector<std::pair<double,int>> lookup_;
    static double wrap(double value,double period) {
        return value-std::floor(value/period)*period;
    }
public:
    AppearancePitchGrid(const PatternPitchGrid &grid, double reference)
        : mapped_(bool(grid.scale.keyboardMapping)), root_(grid.scale.rootCents/1200.+std::log2(reference)) {
        if (mapped_) {
            for (const auto &[key, hz] : mappedKeyFrequencies(grid.scale)) {
                keys_.push_back(key);
                positions_.push_back(1200.*std::log2(hz/440.));
            }
        } else if (grid.scale.mode == "edo") {
            for (int i=0; i<=grid.edo; ++i) positions_.push_back(1200.*i/grid.edo);
        } else positions_=scaleCents(grid.scale);
        for (int i=0; i<size(); ++i)
            lookup_.emplace_back(mapped_?positions_[i]:wrap(positions_[i],positions_.back()),id(i));
        std::ranges::sort(lookup_);
        lookup_.erase(std::unique(lookup_.begin(),lookup_.end(),[](const auto &a,const auto &b){
            return a.first==b.first;
        }),lookup_.end());
    }
    bool mapped() const {return mapped_;}
    const auto &positions() const {return positions_;}
    const auto &keys() const {return keys_;}
    int size() const {return int(positions_.size())-int(!mapped_);}
    int id(int index) const {return mapped_?keys_[index]:index;}
    bool contains(int id) const {
        return mapped_ ? std::ranges::find(keys_,id)!=keys_.end() : id>=0 && id<size();
    }
    double hz(int index) const {
        return mapped_ ? 440.*std::exp2(positions_[index]/1200.) : std::exp2(root_+positions_[index]/1200.);
    }
    struct Match {int id; double offset;};
    std::optional<Match> match(double hz) const {
        if (lookup_.empty() || !std::isfinite(hz) || !(hz>0)) return {};
        const double period=mapped_?0.:positions_.back();
        const double offset=mapped_?1200.*std::log2(hz/440.):wrap(1200.*(std::log2(hz)-root_),period);
        const auto upper=std::lower_bound(lookup_.begin(),lookup_.end(),offset,
                                         [](const auto &entry,double value){return entry.first<value;});
        const auto lower=upper==lookup_.begin()?std::prev(lookup_.end()):std::prev(upper);
        const auto high=upper==lookup_.end()?lookup_.begin():upper;
        const double lowOffset=offset-lower->first+(upper==lookup_.begin()?period:0.);
        const double highOffset=offset-high->first-(upper==lookup_.end()?period:0.);
        if (mapped_ && upper==lookup_.begin()) return Match{high->second,highOffset};
        if (mapped_ && upper==lookup_.end()) return Match{lower->second,lowOffset};
        return lowOffset<=-highOffset+1e-8?Match{lower->second,lowOffset}:Match{high->second,highOffset};
    }
};

inline bool sameAppearanceLayout(const AppearancePitchGrid &a,const AppearancePitchGrid &b) {
    return a.mapped()==b.mapped() && a.keys()==b.keys() &&
        std::ranges::equal(a.positions(),b.positions(),[](double x,double y){return std::abs(x-y)<.001;});
}

inline std::optional<PatternPitchGrid> frameworkAppearanceGrid(const PatternPitchGrid &grid) {
    if (grid.scale.keyboardMapping) return {};
    if (grid.scale.mode=="edo") {
        if (grid.edo>=5 && grid.edo<=72) return grid;
        return {};
    }
    static const std::array<PatternPitchGrid,2> just{{{chromaticColorJustScale(),31},{chromaticJustFifths(),53}}};
    const AppearancePitchGrid layout(grid,440.);
    PatternPitchGrid equal;
    equal.edo=layout.size();
    if (equal.edo>=5 && equal.edo<=72 && sameAppearanceLayout(layout,AppearancePitchGrid(equal,440.))) {
        equal.scale.rootCents=grid.scale.rootCents;
        return equal;
    }
    for (auto candidate : just) {
        if (!sameAppearanceLayout(layout,AppearancePitchGrid(candidate,440.)))continue;
        candidate.scale.rootCents=grid.scale.rootCents;
        return candidate;
    }
    return {};
}

inline void validateScaleAppearance(const ScaleAppearance &appearance, const PatternPitchGrid &grid) {
    if (!hasScaleAppearance(appearance)) return;
    if ((appearance.frameworkBackground || appearance.frameworkDegrees || appearance.frameworkNotes) &&
        !frameworkAppearanceGrid(grid))
        throw std::invalid_argument("The notation preset is unavailable for this tuning.");
    const AppearancePitchGrid layout(grid,440.);
    for (const auto &[id, style] : appearance.degrees)
        if (!layout.contains(id) || style.degreeName.size()>128 || style.noteName.size()>128 ||
            (!style.background.empty() && !appearanceColor(style.background)) ||
            (!style.noteColor.empty() && !appearanceColor(style.noteColor)))
            throw std::invalid_argument("Invalid scale appearance. Use #RRGGBB for colors.");
}
}
