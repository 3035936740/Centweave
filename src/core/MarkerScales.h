// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include "core/TuningPresets.h"
#include <algorithm>
#include <array>
#include <initializer_list>
#include <string_view>

namespace cw {
enum class MarkerScaleFamily {
    Diatonic, MelodicMinor, HarmonicMinor, Neapolitan, OtherHarmonic, Extended
};
struct MarkerScale {
    std::string_view id;
    const char *name;
    const char *chineseName;
    std::uint16_t pitchClasses;
    MarkerScaleFamily family;
};

namespace marker_scale_detail {
constexpr std::uint16_t pitchClasses(std::initializer_list<unsigned> semitones) noexcept {
    std::uint16_t mask = 0;
    for (const auto semitone : semitones)
        mask |= static_cast<std::uint16_t>(1u << semitone);
    return mask;
}
} // namespace marker_scale_detail

inline const auto &markerScales() noexcept {
    using marker_scale_detail::pitchClasses;
    using Family=MarkerScaleFamily;
    // Pitch-class sets from Music Theory Toolbox (Bing / 3035936740),
    // MusicScale, BluesToolkit and CSTAnalyzer in src/jazz_compass.js.
    // https://github.com/3035936740/Music-Theory-Toolbox/blob/main/src/jazz_compass.js
    // Same-pitch spellings keep their separate IDs and names.
    static constexpr std::array scales{
        MarkerScale{"ionian", "Ionian (Major)", "伊奥尼亚（自然大调）", pitchClasses({0, 2, 4, 5, 7, 9, 11}), Family::Diatonic},
        MarkerScale{"aeolian", "Aeolian (Natural Minor)", "爱奥利亚（自然小调）", pitchClasses({0, 2, 3, 5, 7, 8, 10}), Family::Diatonic},
        MarkerScale{"dorian", "Dorian", "多利亚", pitchClasses({0, 2, 3, 5, 7, 9, 10}), Family::Diatonic},
        MarkerScale{"phrygian", "Phrygian", "弗里几亚", pitchClasses({0, 1, 3, 5, 7, 8, 10}), Family::Diatonic},
        MarkerScale{"lydian", "Lydian", "利底亚", pitchClasses({0, 2, 4, 6, 7, 9, 11}), Family::Diatonic},
        MarkerScale{"mixlydian", "Mixolydian", "混合利底亚", pitchClasses({0, 2, 4, 5, 7, 9, 10}), Family::Diatonic},
        MarkerScale{"locrian", "Locrian", "洛克里亚", pitchClasses({0, 1, 3, 5, 6, 8, 10}), Family::Diatonic},

        MarkerScale{"melodic_minor", "Melodic Minor (Jazz Minor)", "旋律小调（爵士小调）", pitchClasses({0, 2, 3, 5, 7, 9, 11}), Family::MelodicMinor},
        MarkerScale{"dorian_flat_2", "Dorian b2 (Phrygian natural 6)", "多利亚降二", pitchClasses({0, 1, 3, 5, 7, 9, 10}), Family::MelodicMinor},
        MarkerScale{"lydian_sharp_5", "Lydian Augmented", "利底亚升五", pitchClasses({0, 2, 4, 6, 8, 9, 11}), Family::MelodicMinor},
        MarkerScale{"lydian_dominant", "Lydian Dominant", "利底亚属音阶", pitchClasses({0, 2, 4, 6, 7, 9, 10}), Family::MelodicMinor},
        MarkerScale{"aeolian_dominant", "Mixolydian b6 (Aeolian Dominant)", "混合利底亚降六", pitchClasses({0, 2, 4, 5, 7, 8, 10}), Family::MelodicMinor},
        MarkerScale{"aeolian_flat_5", "Locrian natural 2 (Aeolian b5)", "洛克里亚还原二", pitchClasses({0, 2, 3, 5, 6, 8, 10}), Family::MelodicMinor},
        MarkerScale{"super_locrian", "Super Locrian", "超级洛克里亚", pitchClasses({0, 1, 3, 4, 6, 8, 10}), Family::MelodicMinor},
        MarkerScale{"altered_dominant", "Altered Dominant", "变化属音阶", pitchClasses({0, 1, 3, 4, 6, 8, 10}), Family::MelodicMinor},

        MarkerScale{"harmonic_minor", "Harmonic Minor", "和声小调", pitchClasses({0, 2, 3, 5, 7, 8, 11}), Family::HarmonicMinor},
        MarkerScale{"harmonic_major", "Harmonic Major", "和声大调", pitchClasses({0, 2, 4, 5, 7, 8, 11}), Family::OtherHarmonic},
        MarkerScale{"ionian_sharp_5", "Ionian Augmented", "伊奥尼亚升五", pitchClasses({0, 2, 4, 5, 8, 9, 11}), Family::HarmonicMinor},
        MarkerScale{"phrygian_dominant", "Phrygian Dominant", "弗里几亚属音阶", pitchClasses({0, 1, 4, 5, 7, 8, 10}), Family::HarmonicMinor},
        MarkerScale{"locrian_natural_6", "Locrian natural 6", "洛克里亚还原六", pitchClasses({0, 1, 3, 5, 6, 9, 10}), Family::HarmonicMinor},
        MarkerScale{"dorian_sharp_4", "Dorian #4", "多利亚升四", pitchClasses({0, 2, 3, 6, 7, 9, 10}), Family::HarmonicMinor},
        MarkerScale{"lydian_sharp_2", "Lydian #2", "利底亚升二", pitchClasses({0, 3, 4, 6, 7, 9, 11}), Family::HarmonicMinor},
        MarkerScale{"altered_super_locrian", "Altered Super Locrian", "变化超级洛克里亚", pitchClasses({0, 1, 3, 4, 6, 8, 9}), Family::HarmonicMinor},
        MarkerScale{"arabic", "Double Harmonic Major (Arabic)", "双和声大调（阿拉伯音阶）", pitchClasses({0, 1, 4, 5, 7, 8, 11}), Family::OtherHarmonic},
        MarkerScale{"hungarian_minor", "Hungarian Minor (Double Harmonic Minor)", "匈牙利小调（双和声小调）", pitchClasses({0, 2, 3, 6, 7, 8, 11}), Family::OtherHarmonic},
        MarkerScale{"neapolitan_major", "Neapolitan Major", "那不勒斯大调", pitchClasses({0, 1, 3, 5, 7, 9, 11}), Family::Neapolitan},
        MarkerScale{"neapolitan_minor", "Neapolitan Minor", "那不勒斯小调", pitchClasses({0, 1, 3, 5, 7, 8, 11}), Family::Neapolitan},

        MarkerScale{"wholetone", "Whole Tone", "全音音阶", pitchClasses({0, 2, 4, 6, 8, 10}), Family::Extended},
        MarkerScale{"dominant_diminished", "Dominant Diminished (Half–Whole)", "属减音阶（半全）", pitchClasses({0, 1, 3, 4, 6, 7, 9, 10}), Family::Extended},
        MarkerScale{"dominant_diminished_as_dim", "Dominant Diminished (Diminished-chord view)", "属减音阶（减和弦视角）", pitchClasses({0, 1, 3, 4, 6, 7, 9, 10}), Family::Extended},
        MarkerScale{"diminished", "Diminished (Whole–Half)", "减音阶（全半）", pitchClasses({0, 2, 3, 5, 6, 8, 9, 11}), Family::Extended},
        MarkerScale{"blues_major", "Major Blues", "大调布鲁斯音阶", pitchClasses({0, 2, 3, 4, 7, 9}), Family::Extended},
        MarkerScale{"blues_minor", "Minor Blues", "小调布鲁斯音阶", pitchClasses({0, 3, 5, 6, 7, 10}), Family::Extended},
        MarkerScale{"mixolydian_blues", "Mixolydian Blues", "混合利底亚布鲁斯音阶", pitchClasses({0, 2, 3, 4, 5, 7, 9, 10}), Family::Extended},
        MarkerScale{"pentatonic_major", "Major Pentatonic", "大调五声音阶", pitchClasses({0, 2, 4, 7, 9}), Family::Extended},
        MarkerScale{"pentatonic_minor", "Minor Pentatonic", "小调五声音阶", pitchClasses({0, 3, 5, 7, 10}), Family::Extended},
        MarkerScale{"bebop_dominant", "Bebop Dominant", "比波普属音阶", pitchClasses({0, 2, 4, 5, 7, 9, 10, 11}), Family::Extended},
        MarkerScale{"bebop_major", "Bebop Major", "比波普大调音阶", pitchClasses({0, 2, 4, 5, 7, 8, 9, 11}), Family::Extended},
    };
    return scales;
}

inline const MarkerScale *findMarkerScale(std::string_view id) noexcept {
    const auto &scales = markerScales();
    const auto scale = std::ranges::find(scales, id, &MarkerScale::id);
    return scale == scales.end() ? nullptr : &*scale;
}

inline const TuningPreset *findHistoricalTemperament(std::string_view name) {
    if (name.empty()) return nullptr;
    const auto &presets = tuningPresets();
    const auto found = std::ranges::find_if(presets, [name](const TuningPreset &preset) {
        return preset.family == "Historical temperaments" && preset.name == name;
    });
    return found == presets.end() ? nullptr : &*found;
}

inline const TuningPreset &markerJustTemperament() {
    static const TuningPreset preset{"", "Just intonation (5-limit)", "", justScale()};
    return preset;
}

inline const TuningPreset *findMarkerTemperament(std::string_view name) {
    if (name == markerJustTemperament().name) return &markerJustTemperament();
    return findHistoricalTemperament(name);
}

inline const char *markerScaleName(const MarkerScale &scale, bool chinese) noexcept {
    return chinese ? scale.chineseName : scale.name;
}

inline PatternPitchGrid markerScaleGrid(const MarkerScale &mode, int rootClass,
                                        double rootOffsetCents = 0, const TuningPreset *temperament = nullptr, int rootOctave = 4) {
    if (rootClass < 0 || rootClass > 11 || !std::isfinite(rootOffsetCents) ||
        std::abs(rootOffsetCents) > 100 || !(mode.pitchClasses & 1u) || mode.pitchClasses > 0xfff)
        throw std::invalid_argument("Invalid marker scale");
    TuningScale scale;
    scale.mode = "scala";
    scale.name = mode.name;
    scale.rootCents = (rootClass - 9) * 100. + (rootOctave-4)*1200. + rootOffsetCents;
    for (unsigned semitone = 1; semitone < 12; ++semitone)
        if (mode.pitchClasses & (1u << semitone))
            scale.intervals.push_back(temperament ? temperament->scale.intervals[semitone - 1]
                                                  : std::to_string(semitone * 100) + ".0");
    scale.intervals.push_back(temperament ? temperament->scale.intervals.back() : "1200.0");
    return {std::move(scale), 12};
}

inline PatternPitchGrid markerTemperamentGrid(const Marker &marker) {
    PatternPitchGrid grid;
    if (const auto *temperament = findMarkerTemperament(marker.scaleTemperament))
        grid.scale = temperament->scale;
    grid.scale.rootCents = marker.scaleGrid ? marker.scaleGrid->scale.rootCents :
        (marker.scaleRoot - 9) * 100. + (marker.scaleRootOctave-4)*1200. + marker.scaleRootOffsetCents;
    return grid;
}

inline bool isFullTemperamentMarker(const Marker &marker) {
    if (!marker.scaleGrid) return false;
    if (marker.scaleId == "scala") return true;
    if (marker.scaleId != "tuning" && marker.scaleId != "current") return false;
    const auto &scale = marker.scaleGrid->scale;
    if (scale.mode == "edo" || scale.mode == "just") return true;
    return scale.mode == "scala" && presetChromaticEdo(scale) == 0;
}

inline std::optional<PatternPitchGrid> markerChromaticGrid(const Marker &marker) {
    if (marker.type != "scale" || !marker.scaleGrid) return {};
    if (isFullTemperamentMarker(marker)) return marker.scaleGrid;
    if (findMarkerScale(marker.scaleId)) return markerTemperamentGrid(marker);
    if (marker.scaleId != "tuning" && marker.scaleId != "current") return {};

    const auto &scale = marker.scaleGrid->scale;
    if (const int edo = presetChromaticEdo(scale)) {
        PatternPitchGrid grid;
        grid.edo = edo;
        grid.scale.rootCents = scale.rootCents;
        return grid;
    }
    return {};
}

inline std::optional<PatternPitchGrid> markerPitchSnapGrid(const Marker &marker) {
    if (marker.type == "scale" && (marker.scaleSnap || marker.scaleFold)) return marker.scaleGrid;
    return markerChromaticGrid(marker);
}
} // namespace cw
