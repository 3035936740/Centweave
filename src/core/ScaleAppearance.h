// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include "core/FrameworkNotation.h"
#include "core/EqualDivision.h"
#include "core/TuningRatio.h"
#include "core/WartNotation.h"
#include "core/Subgroup.h"
#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>
#include <limits>
#include <stdexcept>

namespace cw {
inline std::string customScaleNoteName(std::string_view name, std::string_view octave) {
    constexpr std::string_view placeholder = "{oct}";
    auto token = name.find(placeholder);
    if (token == std::string_view::npos) {
        if (name.empty() || (name.back() >= '0' && name.back() <= '9')) return std::string(name);
        std::string result(name);
        result += octave;
        return result;
    }

    std::string result;
    bool insertedOctave = false;
    std::size_t start = 0;
    while (token != std::string_view::npos) {
        auto prefix = token;
        while (prefix > start && name[prefix - 1] == '\\') --prefix;
        result.append(name.substr(start, prefix - start));
        const auto slashes = token - prefix;
        start = token + placeholder.size();
        if (slashes == 1) {
            result.append(name.substr(prefix, start - prefix));
        } else {
            result.append(slashes / 2, '\\');
            if (slashes == 0 || slashes % 2 == 1) {
                result += octave;
                insertedOctave = true;
            }
        }
        token = name.find(placeholder, start);
    }
    result.append(name.substr(start));
    if (!insertedOctave) result += octave;
    return result;
}

inline std::string scaleOctaveLabel(const ScaleAppearance &appearance, int octave) {
    const auto found = appearance.octaveLabels.find(octave);
    return found == appearance.octaveLabels.end() ? std::to_string(octave) : found->second;
}

inline std::optional<std::string> replacePitchOctaveLabel(const ScaleAppearance &appearance, std::string_view pitchName) {
    if (appearance.octaveLabels.empty()) return {};
    const auto suffix = std::min(pitchName.find(" +"), pitchName.find(" -"));
    const auto end = std::min(suffix, pitchName.size());
    auto start = end;
    while (start > 0 && pitchName[start - 1] >= '0' && pitchName[start - 1] <= '9') --start;
    if (start == end) return {};
    if (start > 0 && pitchName[start - 1] == '-') --start;
    int octave = 0;
    const auto [_, error] = std::from_chars(pitchName.data() + start, pitchName.data() + end, octave);
    if (error != std::errc{}) return {};
    const auto found = appearance.octaveLabels.find(octave);
    if (found == appearance.octaveLabels.end()) return {};
    std::string result(pitchName);
    result.replace(start, end - start, found->second);
    return result;
}

inline std::optional<std::uint32_t> appearanceColor(std::string_view value) {
    if (value.size() != 7 || value.front() != '#') return {};
    std::uint32_t rgb = 0;
    const auto [end, error] = std::from_chars(value.data()+1, value.data()+value.size(), rgb, 16);
    if (error != std::errc{} || end != value.data()+value.size()) return {};
    return rgb;
}

inline bool hasScaleAppearance(const ScaleAppearance &a) {
    return a.frameworkBackground || a.frameworkDegrees || a.frameworkNotes || !a.degrees.empty() ||
        !a.backgroundEnabled || !a.degreesEnabled || !a.noteColorsEnabled || !a.octaveLabels.empty() ||
        !a.wart.empty() || !a.wartBasis.empty() || !a.basisWarts.empty();
}

class AppearancePitchGrid {
    bool mapped_, bounded_;
    double root_;
    std::vector<double> positions_;
    std::vector<int> keys_;
    std::vector<std::pair<double,int>> lookup_;
    static double wrap(double value,double period) {
        return value-std::floor(value/period)*period;
    }
public:
    AppearancePitchGrid(const PatternPitchGrid &grid, double reference)
        : mapped_(grid.scale.keyboardMapping || !grid.scale.periodic()), bounded_(!grid.scale.periodic()), root_(grid.scale.rootCents/1200.+std::log2(reference)) {
        if (bounded_) {
            positions_=scaleCents(grid.scale);
            keys_=grid.scale.pitchIds;
            for (auto &c:positions_) c+=grid.scale.rootCents+1200.*std::log2(reference/440.);
        } else if (mapped_) {
            for (const auto &[key, hz] : mappedKeyFrequencies(grid.scale)) {
                keys_.push_back(key);
                positions_.push_back(1200.*std::log2(hz/440.));
            }
        } else positions_=scaleCents(grid.scale,grid.edo);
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
        if (bounded_ && lookup_.size()>1) {
            const auto &first=lookup_.front(), &last=lookup_.back();
            if (offset<first.first-(lookup_[1].first-first.first)/2. ||
                offset>last.first+(last.first-lookup_[lookup_.size()-2].first)/2.) return {};
        }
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
    if (!grid.scale.periodic()) {
        if (supportsRatioNotation(grid.scale)) return grid;
        return {};
    }
    if (grid.scale.mode=="edo") {
        if (grid.scale.equalPeriod.empty() && grid.edo>=5 && grid.edo<=72) return grid;
        return {};
    }
    static const std::array<PatternPitchGrid,2> just{{{chromaticColorJustScale(),31},{chromaticJustFifths(),53}}};
    if (supportsRatioNotation(grid.scale)) {
        for (const auto &candidate : just) {
            if (grid.scale.intervals.size()!=candidate.scale.intervals.size()) continue;
            if (std::ranges::equal(grid.scale.intervals,candidate.scale.intervals,[](const auto &x,const auto &y) {
                return parseTuningRatio(x)==parseTuningRatio(y);
            })) {
                auto result=candidate;
                result.scale.rootCents=grid.scale.rootCents;
                return result;
            }
        }
        return grid;
    }
    const AppearancePitchGrid layout(grid,440.);
    PatternPitchGrid equal;
    equal.edo=layout.size();
    if (equal.edo>=5 && equal.edo<=72 && divisionKind(grid.scale,layout.positions())==DivisionKind::Octave) {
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

// Framework notation uses only the octave and fifth. Convert the image of
// 3/2 to its equivalent b wart, never reinterpret column two as prime 3.
inline std::string keyboardWart(int edo,const ScaleAppearance &a) {
    if(trimBasis(a.wartBasis).empty()) {
        if(!a.basisWarts.empty())throw std::invalid_argument("Invalid subgroup Wart count.");
        return a.wart;
    }
    const auto b=RationalBasis::parse(a.wartBasis);
    const auto values=b->val(edo,a.wart,a.basisWarts);
    const auto octave=b->coordinates({{2,1}}),three=b->coordinates({{3,1}});
    if(!octave || mapMonzo(*octave,values)!=edo || !three)
        throw std::invalid_argument("Keyboard notation needs 2/1 and 3/2 in the subgroup.");
    const auto image=mapMonzo(*three,values);
    const double exact=edo*std::log2(3.);
    if(!image || std::abs(*image-exact)>64.)throw std::invalid_argument("The fifth is out of range.");
    const int nearest=int(std::round(exact)),offset=(int(*image)-nearest)*(exact>=nearest?1:-1);
    const auto result=std::to_string(edo)+std::string(offset>0?2*offset-1:-2*offset,'b');
    if(!edoNotationVal(edo,result))throw std::invalid_argument("The fifth is out of range.");
    return result;
}
inline void validateScaleAppearance(const ScaleAppearance &appearance, const PatternPitchGrid &grid) {
    if (!hasScaleAppearance(appearance)) return;
    if (!appearance.wart.empty() || !appearance.wartBasis.empty() || !appearance.basisWarts.empty()) {
        const auto naming=frameworkAppearanceGrid(grid);
        if (!naming || naming->scale.mode!="edo" || !edoNotationVal(naming->edo,keyboardWart(naming->edo,appearance)))
            throw std::invalid_argument("Enter a wart for this EDO with the same octave mapping.");
    }
    if ((appearance.frameworkBackground || appearance.frameworkDegrees || appearance.frameworkNotes) &&
        !frameworkAppearanceGrid(grid))
        throw std::invalid_argument("The notation preset is unavailable for this tuning.");
    const AppearancePitchGrid layout(grid,440.);
    for (const auto &[octave, label] : appearance.octaveLabels)
        if (octave < ScaleAppearance::firstOctave || octave > ScaleAppearance::lastOctave || label.empty() || label.size() > 64)
            throw std::invalid_argument("Octave labels must contain 1 to 64 UTF-8 bytes.");
    for (const auto &[id, style] : appearance.degrees)
        if (!layout.contains(id) || style.degreeName.size()>128 || style.noteName.size()>128 ||
            (!style.background.empty() && !appearanceColor(style.background)) ||
            (!style.noteColor.empty() && !appearanceColor(style.noteColor)))
            throw std::invalid_argument("Invalid scale appearance. Use #RRGGBB for colors.");
}
}
