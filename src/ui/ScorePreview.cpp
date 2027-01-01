// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "project/MidiTuning.h"
#include "ui/ScorePreview.h"
#include "ui/ScorePiano.h"
#include "ui/TonnetzMapping.h"
#include <map>
#include "ui/TonnetzInspect.h"
#include "ui/NoteColors.h"
#include "ui/PitchSymbols.h"
#include "analysis/ChordDictionary.h"

#include "core/NotePitchCurve.h"
#include "core/PatternEdit.h"
#include "core/Paths.h"
#include "core/MarkerScales.h"
#include "gui/Font.h"
#include "project/MidiImport.h"
#include "ui/ThemePack.h"
#include "ui/ScoreMp4.h"
#include "ui/RollMarkerTimeline.h"
#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>
#include <cstdio>
#include <fstream>
#include <iterator>
#include <unordered_map>

namespace cw {
namespace {
enum PresetLine { SolidLine = 0, GradientLine = 1, OutlineLine = 2, BrushLine = 3, DottedLine = 5,
                  DoubleRailLine = 6, CapsuleLine = 7, TaperedLine = 8, WaveRibbonLine = 11,
                  CenterStripeLine = 12, PulseTrainLine = 14 };
enum PresetMarker { DiamondMarker = 0, HeartMarker = 1, CircleMarker = 3, TriangleMarker = 5,
                    StarMarker = 6, CrescentMarker = 10, DropletMarker = 14, ShieldMarker = 16 };
enum PresetHit { RingHit = 0, GlowHit = 1, DoubleWaveHit = 3, StarburstHit = 4,
                 SquarePulseHit = 5, OrbitHit = 9, PetalsHit = 10, CometHit = 11 };
struct ScorePreviewPreset {
    const char *name;
    std::array<gui::Rgba, 8> colors;
    const char *background;
    int line = SolidLine, marker = scorePreviewNoMarker, hit = scorePreviewNoHitEffect, grade = 0;
    bool bloom = false;
    double noteWidth = ScorePreviewSettings::defaultNoteWidth;
};
constexpr std::array<ScorePreviewPreset, 16> presets{{
    {"Default", {0xff70dcce, 0xff8faaff, 0xffffaa76, 0xffcf9eff, 0xffa7d879, 0xfff790a9, 0xff6ec6e9, 0xffefd075},
     "#000000"},
    {"Neon Pulse", {0xff00dfec, 0xff8764ff, 0xffff578e, 0xff55e982, 0xffffae21, 0xfff45df2, 0xff649eff, 0xffffeb5e},
     "#100D25", GradientLine, DiamondMarker, GlowHit, 0, true, 100.},
    {"Mystic Violet", {0xffd7a4ff, 0xff8876ff, 0xfffa91e5, 0xffa28af6, 0xffbdc5ff, 0xffcf6bfa, 0xff916dcd, 0xffe9ccff},
     "#1F1632", SolidLine, DiamondMarker, scorePreviewNoHitEffect, 2, true, 100.},
    {"Lo-Fi Tape", {0xfffbd88d, 0xffed896b, 0xffb2c99d, 0xffdeabc1, 0xffe9c08f, 0xff9db8c3, 0xffb9a3ca, 0xffe9af9b},
     "#291F20", GradientLine, DiamondMarker, scorePreviewNoHitEffect, 1, false, 100.},
    {"Aurora Flow", {0xff5be8af, 0xff76ecf1, 0xffa0e682, 0xff8f9fff, 0xff64bdf5, 0xffd3a4ff, 0xffd3f595, 0xff75c2c8},
     "#0D2226", SolidLine, DiamondMarker, RingHit, 0, true, 100.},
    {"Minimal Mono", {0xfff4f7fb, 0xffaebdce, 0xffdae3ed, 0xff8f9db0, 0xffbccbe3, 0xffedf1f8, 0xff9fb2c2, 0xffc2cfdf},
     "#12161D", SolidLine, scorePreviewNoMarker, scorePreviewNoHitEffect, 0, false, 24.},
    {"Solar Flare", {0xffff623d, 0xffffaa26, 0xffffe47c, 0xffff497c, 0xffbb83ff, 0xffed7044, 0xffffbe90, 0xfff73daf},
     "#200910", TaperedLine, StarMarker, StarburstHit, 0, true, 170.},
    {"Deep Ocean", {0xff24dfce, 0xff589eff, 0xff1ab9ec, 0xff79ebaa, 0xffb0baff, 0xff2fc6ac, 0xff9eeef9, 0xff6f87dc},
     "#041521", WaveRibbonLine, DropletMarker, DoubleWaveHit, 0, false, 160.},
    {"Cherry Blossom", {0xffff92b5, 0xffe985dd, 0xffffd0b0, 0xffd6b1fa, 0xff8bd3af, 0xfff06d92, 0xffffe0eb, 0xffb2c2ed},
     "#271326", CapsuleLine, HeartMarker, PetalsHit, 0, false, 160.},
    {"Verdigris", {0xff55d7b5, 0xffffa271, 0xffacd17a, 0xffe7c39a, 0xff4cb9c6, 0xffb48d65, 0xff89dab2, 0xffdf795d},
     "#14221E", DoubleRailLine, ShieldMarker, scorePreviewNoHitEffect, 0, false, 215.},
    {"Arctic Glass", {0xffc5f4ff, 0xff5ac6ff, 0xffa6b8ff, 0xff90e4db, 0xfff7e9ba, 0xff8d9de5, 0xffd9f6e8, 0xff7ebcdf},
     "#0B172B", OutlineLine, DiamondMarker, GlowHit, 0, true, 200.},
    {"Tangerine Pop", {0xffff842f, 0xff26dcc6, 0xffffd647, 0xffff5896, 0xff72abff, 0xffa4e364, 0xffbf84ff, 0xffffae85},
     "#241A13", PulseTrainLine, CircleMarker, scorePreviewConfetti, 0, false, 225.},
    {"Moonlit Ink", {0xffabb2ec, 0xffd6e2ff, 0xff9979da, 0xff7ab6c5, 0xffe5c5e3, 0xff7888bc, 0xffc5adfb, 0xff9faec6},
     "#070A19", DottedLine, CrescentMarker, OrbitHit, 0, true, 190.},
    {"Desert Dusk", {0xffe8a16b, 0xffbc7468, 0xfff2ce86, 0xffbc8ea8, 0xff8ab0a3, 0xffe18262, 0xffd7b78f, 0xff8e89ac},
     "#231916", BrushLine, scorePreviewNoMarker, scorePreviewNoHitEffect, 0, false, 220.},
    {"Arcade CRT", {0xff8bff35, 0xff19edff, 0xffff45d2, 0xffffeb32, 0xff568bff, 0xffff6638, 0xffbc75ff, 0xff46ff95},
     "#0A1106", CenterStripeLine, TriangleMarker, SquarePulseHit, 0, true, 180.},
    {"Pastel Clouds", {0xffb3e2ff, 0xffffb9d9, 0xffc0ebbc, 0xffffe5a5, 0xffceb8ff, 0xffffc8a4, 0xffabefe5, 0xffead4ff},
     "#293445", GradientLine, CircleMarker, CometHit, 0, false, 150.}
}};
constexpr auto presetNames = [] {
    std::array<const char *, presets.size()> names{};
    for (std::size_t i = 0; i < presets.size(); ++i) names[i] = presets[i].name;
    return names;
}();
constexpr double fadeIn = .45, fadeOut = .65;
gui::Rgba previewColor(std::string_view text, gui::Rgba fallback) {
    if (text.starts_with('#')) text.remove_prefix(1);
    if (text.size() != 6) return fallback;
    std::uint32_t rgb = 0;
    const auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), rgb, 16);
    return error == std::errc{} && end == text.data() + text.size() ? rgb | 0xff000000u : fallback;
}

void checkScoreExport(const std::atomic<bool> &cancel) {
    if (cancel.load(std::memory_order_relaxed)) throw std::runtime_error("Export cancelled");
}

struct ScoreChord {
    std::string symbol = "N.C.", notes;
    // std::string tuning;
    std::vector<std::string_view> alternatives;
};

struct ChordTextRun {
    std::string_view text;
    bool centGroup = false;

    int fontSize(int size) const { return centGroup ? (size+1)/2 : size; }
};

std::vector<ChordTextRun> chordTextRuns(std::string_view text, bool bareOffsets = false) {
    std::vector<ChordTextRun> runs;
    std::size_t start = 0;
    const char marker = bareOffsets ? ' ' : '(';
    for (auto pos = text.find(marker); pos != text.npos; pos = text.find(marker,pos+1)) {
        const auto group = pos + (bareOffsets ? 1 : 0);
        const auto rest = text.substr(group);
        std::size_t length = 0;
        if (!bareOffsets) length = chordCentGroupLength(rest);
        else if (rest.starts_with('+') || rest.starts_with('-') || rest.starts_with("−")) {
            const auto number = rest.starts_with("−") ? std::string_view("−").size() : 1;
            const auto end = rest.find_first_not_of("0123456789.",number);
            if (end > number && end < rest.size() && rest[end]=='c' &&
                (end+1==rest.size() || rest[end+1]==',')) length = end+1;
        }
        if (!length) continue;
        if (group > start) runs.push_back({text.substr(start,group-start)});
        runs.push_back({text.substr(group,length),true});
        start = group+length;
    }
    if (start < text.size()) runs.push_back({text.substr(start)});
    return runs;
}

float chordTextWidth(gui::Font &font, std::span<const ChordTextRun> runs, int size) {
    float width = 0;
    for (const auto &run : runs) width += font.measure(run.text,run.fontSize(size));
    return width;
}

void drawChordText(gui::DrawList &draw, gui::Font &font, gui::Rect area, std::vector<ChordTextRun> runs,
                   gui::Rgba color, int size, gui::Align align, float weight = 0) {
    std::string shortened;
    float width = chordTextWidth(font,runs,size);
    if (width > area.w) {
        constexpr std::string_view ellipsis = "…";
        const float ellipsisWidth = font.measure(ellipsis,size);
        float available = area.w;
        for (std::size_t i = 0; i < runs.size(); ++i) {
            const auto &run = runs[i];
            const float runWidth = font.measure(run.text,run.fontSize(size));
            if (runWidth + ellipsisWidth <= available) {
                available -= runWidth;
                continue;
            }
            shortened = run.centGroup ? std::string(ellipsis) : font.ellipsize(run.text,size,available);
            if (shortened == run.text) shortened = ellipsis;
            runs.resize(i+1);
            runs.back() = {shortened};
            break;
        }
        width = chordTextWidth(font,runs,size);
    }
    float x = area.x;
    if (align == gui::Align::Center) x = std::floor(area.cx()-width*.5f);
    else if (align == gui::Align::Right) x = std::floor(area.right()-width);
    const float baseline = std::floor(area.cy()) + float(font.centerBaseline(size));
    draw.pushClip(area.grow(1));
    for (const auto &run : runs) {
        const int runSize = run.fontSize(size);
        const float y = baseline - float(font.ascent(runSize));
        draw.text(font,x,y,run.text,color,runSize);
        if (weight) draw.text(font,x+weight,y,run.text,color,runSize);
        x += font.measure(run.text,runSize);
    }
    draw.popClip();
}

template<class Visit>
void visitChordNotes(const ScorePreviewScene &scene, const ScorePreviewLayers &layers,
                     const ScorePreviewSettings &look, double seconds, Visit visit, bool useChordTracks=true) {
    if (seconds < 0) return;
    const auto first = std::ranges::upper_bound(scene.maxEnds, seconds);
    for (std::size_t i = std::size_t(first - scene.maxEnds.begin()); i < scene.notes.size(); ++i) {
        const auto &note = scene.notes[i];
        if (note.start > seconds) break;
        if (note.end <= seconds || !layers.groups[note.group].color) continue;
        const auto [patternIndex, channelIndex] = scene.groupSources[note.group];
        const auto &channel = scene.score->channels[channelIndex];
        if (channel.muted || (!look.soloInstruments.empty() && !look.soloInstruments.contains(channel.id))) continue;
        if ((!useChordTracks || look.chordTracks.empty()) && isPercussion(channel)) continue;
        if (useChordTracks && !look.chordTracks.empty()) {
            const auto group = look.chordTracks.find(scene.score->patterns[patternIndex].id);
            if (group == look.chordTracks.end() || !group->second.contains(channel.id)) continue;
        }
        visit(note);
    }
}

// Stable across preview rebuilds and export, including Patterns without a placed clip.
std::uint64_t chordOccurrence(std::string_view placement, std::string_view channel, std::string_view note, unsigned repeat) {
    std::uint64_t hash = 14695981039346656037ull;
    for (auto part : {placement,channel,note}) {
        for (unsigned char c : part) hash = (hash ^ c) * 1099511628211ull;
        hash = (hash ^ 255u) * 1099511628211ull;
    }
    return (hash ^ repeat) * 1099511628211ull;
}

gui::Rgba notePaint(const ScorePreviewScene::NoteBar &note,const ScorePreviewLayers::Style &style,
                    const ScorePreviewSettings &look) {
    // A manual piano roll mark wins over the group swatch.
    const auto color=look.colors == 4 && note.source ? rollNoteColor(note.source->noteColor, style.color)
        : (style.useNoteColor && note.rgb ? note.rgb | 0xff000000u : style.color);
    return look.grade ? gui::mix(color,scorePreviewGrades[look.grade].second,
                                 look.grade==3?.72f:look.grade<4?.22f:.45f) : color;
}
std::size_t previewTuningAt(const ScorePreviewScene &scene,const ScorePreviewScene::NoteBar &bar,double beat) {
    const auto &lane=scene.tuningLanes[bar.tuningLane];
    const double at=bar.source->start.value()+(beat-bar.originBeat);
    const auto next=std::upper_bound(lane.changes.begin(),lane.changes.end(),at,
        [](double pos,const auto &change){return pos<change.first;});
    return next==lane.changes.begin()?lane.initial:std::prev(next)->second;
}

std::vector<ChordVoice> soundingChordVoices(const ScorePreviewScene &scene, const ScorePreviewLayers &layers,
                                          const ScorePreviewSettings &look, double seconds,
                                          std::vector<const ScorePreviewScene::NoteBar *> *bars=nullptr) {
    const double beat = scene.tempo.beatAt(std::max(0.,seconds));
    const auto &score = *scene.score;
    const auto *reference = referenceAutomation(score);
    const double referenceCents = reference ?
        hzToCents(automationValueAtBeat(*reference,beat,score.referenceHz),score.referenceHz) : 0.;
    std::vector<ChordVoice> voices;
    visitChordNotes(scene,layers,look,seconds,[&](const auto &bar) {
        const auto &note = *bar.source;
        const double elapsed = std::max(0.,beat-bar.originBeat);
        const double base = hzToCents(note.pitch.hz(score.referenceHz),score.referenceHz);
        const double cents = base + referenceCents + soundingPitchOffset(note,elapsed,scene.bendLanes[bar.bendLane]);
        const auto index=previewTuningAt(scene,bar,bar.originBeat+elapsed);
        voices.push_back({cents,base,&scene.microTunings[index],bar.occurrence,referenceCents});
        if(bars)bars->push_back(&bar);
    },!bars);
    return voices;
}

ScoreChord pitchCollectionAt(const ScorePreviewScene &scene, const ScorePreviewLayers &layers,
                             const ScorePreviewSettings &look, double seconds) {
    auto voices = soundingChordVoices(scene,layers,look,seconds);
    std::ranges::stable_sort(voices,{},&ChordVoice::cents);

    struct Collection {
        const ChordTuning *tuning;
        std::vector<std::string> pitches;
    };
    std::vector<Collection> collections;
    for (const auto &voice : voices) {
        const auto &tuning = *voice.tuning;
        const double pitch = voice.cents - voice.globalCents;
        std::string label;
        if (look.pitchCollectionFormat == CollectionNoteCents) {
            const double semitones = voice.cents / 100.;
            const int nearest = int(std::floor(semitones + .5 - 1e-10));
            label = pitchClassName(69 + nearest,look.flatPitchNames);
            const double offset = voice.cents - 100. * nearest;
            if (std::abs(offset) >= .005) {
                char suffix[24];
                std::snprintf(suffix,sizeof(suffix),"%+.2fc",offset);
                label += suffix;
            }
        } else if (look.pitchCollectionFormat == CollectionScaleDegree) {
            const auto point = tuning.nearest(pitch);
            if (point && ((tuning.scale.periodic() && !tuning.scale.keyboardMapping) || std::abs(pitch-point->cents) < .02)) {
                label = formatChordDegree(point->degree);
                const double offset = pitch - point->cents;
                if (std::abs(offset) >= .005) label += '(' + chordCents(offset,true) + ')';
            }
        }
        if (label.empty()) {
            char frequency[48];
            std::snprintf(frequency,sizeof(frequency),"%.2f Hz",scene.score->referenceHz * std::exp2(voice.cents/1200.));
            label = frequency;
        }

        auto group = std::ranges::find(collections,voice.tuning,&Collection::tuning);
        if (group == collections.end()) {
            collections.push_back({voice.tuning,{std::move(label)}});
        } else if (std::ranges::find(group->pitches,label) == group->pitches.end()) {
            group->pitches.push_back(std::move(label));
        }
    }

    ScoreChord display{"", ""};
    for (const auto &collection : collections) {
        if (!display.symbol.empty()) display.symbol += "  |  ";
        if (collections.size() > 1) {
            const int edo = collection.tuning->edo;
            display.symbol += (edo ? std::to_string(edo) + "-EDO" : collection.tuning->label) + ": ";
        }
        for (std::size_t i = 0; i < collection.pitches.size(); ++i) {
            if (i) display.symbol += ", ";
            display.symbol += collection.pitches[i];
        }
    }
    // if (collections.size() == 1) display.tuning = collections.front().tuning->label;
    return display;
}

ScoreChord microScoreChordAt(const ScorePreviewScene &scene, const ScorePreviewLayers &layers,
        const ScorePreviewSettings &look, double seconds, ScoreChordCache &cache, const ChordAnnotations &annotations) {
    auto voices = soundingChordVoices(scene,layers,look,seconds);
    if (voices != cache.voices || cache.tolerance != look.chordTolerance || cache.flats != look.flatPitchNames ||
        cache.namingEdo != look.chordNamingEdo) {
        cache.voices = voices;
        cache.flats = look.flatPitchNames;
        cache.tolerance = look.chordTolerance;
        cache.namingEdo = look.chordNamingEdo;
        cache.result = recognizeMicroChord(std::move(voices),cache.flats,cache.tolerance,cache.namingEdo);
    }
    const auto &result = cache.result;
    ScoreChord display{result.symbol,result.notes /*,result.tuning*/};
    if (const auto found = chordAnnotationPosition(annotations,result.signature);
        found != annotations.end() && found->first == result.signature) {
        const auto &chosen = found->second;
        const auto *candidate = result.reading(chosen,cache.voices);
        display.symbol = chosen.native ? formatNativeChord(*chosen.native,true) :
                         candidate ? candidate->symbol : chosen.label;
    } else {
        for (const auto &candidate : result.candidates) {
            if (candidate.symbol != display.symbol &&
                std::ranges::find(display.alternatives,candidate.symbol) == display.alternatives.end())
                display.alternatives.emplace_back(candidate.symbol);
        }
    }
    // if (display.tuning.empty()) display.tuning = scene.chordTunings[scene.defaultChordTuning];
    return display;
}

ScoreChord scoreChordAt(const ScorePreviewScene &scene, const ScorePreviewLayers &layers,
                        const ScorePreviewSettings &look, double seconds) {
    ScoreChord result;
    if (seconds < 0) return result;
    std::vector<double> pitches;
    // std::vector<std::size_t> tunings;
    bool supported = true;
    visitChordNotes(scene,layers,look,seconds,[&](const auto &note) {
        pitches.push_back(note.midi);
        supported &= note.chordTemperament;
        // if (std::ranges::find(tunings, note.chordTuning) == tunings.end()) tunings.push_back(note.chordTuning);
    });
    // if (tunings.empty() && !scene.chordTunings.empty()) tunings.push_back(scene.defaultChordTuning);
    // for (const auto id : tunings) {
    //     if (!result.tuning.empty()) result.tuning += " / ";
    //     result.tuning += scene.chordTunings[id];
    // }
    if (pitches.empty()) return result;
    std::ranges::sort(pitches);
    const int bassKey = int(std::floor(pitches.front() + .5 - 1e-10));
    const double offset = pitches.front() - bassKey;
    const auto pitchClass = [](int key) { return (key % 12 + 12) % 12; };
    const int bass = pitchClass(bassKey);
    std::vector<int> roots;
    unsigned mask = 0;
    bool nearTempered = true;
    bool detunedIntervals = false;
    for (double midi : pitches) {
        const auto interval = int(std::lround(midi - pitches.front()));
        const double deviation = std::abs(midi - pitches.front() - interval);
        nearTempered &= deviation <= .35;
        detunedIntervals |= deviation >= .05;
        const int pc = pitchClass(bassKey + interval);
        if (mask & (1u << pc)) continue;
        mask |= 1u << pc;
        roots.push_back(pc);
        if (!result.notes.empty()) result.notes += ", ";
        result.notes += pitchClassName(pc, look.flatPitchNames);
        const double cents = (midi - (bassKey + interval)) * 100.;
        if (std::abs(cents) >= .01) {
            char text[24];
            std::snprintf(text, sizeof(text), " %+.2fc", cents);
            result.notes += text;
        }
    }
    if (!nearTempered || !supported) {
        if (roots.size() >= 3 && detunedIntervals) result.symbol = "M.C.";
        return result;
    }
    // As in VIDI STUDIO, match the pitch-class set first, then allow a separate bass.
    for (bool omitBass : {false, true}) {
        if (omitBass && roots.size() < 4) break;
        const unsigned notes = omitBass ? mask & ~(1u << bass) : mask;
        for (int root : roots) {
            if (omitBass && root == bass) continue;
            const unsigned relative = ((notes >> root) | (notes << (12 - root))) & 4095u;
            const char *suffix = traditionalChordSuffix(relative);
            if (!suffix) continue;
            result.symbol = pitchClassName(root, look.flatPitchNames);
            result.symbol += suffix;
            if (bass != root) { result.symbol += '/'; result.symbol += pitchClassName(bass, look.flatPitchNames); }
            if (std::abs(offset) >= .0001) {
                char text[24];
                std::snprintf(text, sizeof(text), " %+.2fc", offset * 100.);
                result.symbol += text;
            }
            return result;
        }
    }
    if (roots.size() >= 3 && detunedIntervals) result.symbol = "M.C.";
    return result;
}

bool supportsScoreChordTemperament(const TuningScale &scale, int edo) {
    if (!scale.periodic() || scale.keyboardMapping) return false;
    if (scale.mode == "edo") return edo == 12 && scale.equalPeriod.empty();
    if (scale.mode == "just") return scale.intervals == markerJustTemperament().scale.intervals;
    const auto *preset = findHistoricalTemperament(scale.name);
    return preset && sameScaleForm(scale, preset->scale);
}

}

std::span<const char *const> scorePreviewPresetNames() { return presetNames; }

std::array<gui::Rgba, 8> scorePreviewPalette(const ScorePreviewSettings &look) {
    if (look.palette < int(presets.size())) return presets[std::max(0, look.palette)].colors;
    auto colors = presets.front().colors;
    for (std::size_t i = 0; i < colors.size(); ++i) colors[i] = previewColor(look.customColors[i], colors[i]);
    return colors;
}

gui::Rgba scorePreviewInstrumentColor(std::size_t index, const ScorePreviewSettings &look, std::string_view overrideColor) {
    const auto &defaults = presets.front().colors;
    const auto slot = index % defaults.size();
    const auto palette = look.palette < int(presets.size()) ? presets[std::max(0, look.palette)].colors[slot] :
        previewColor(look.customColors[slot], defaults[slot]);
    return previewColor(overrideColor, look.colors == 3 ? previewColor(look.accent, defaults[0]) : palette);
}

namespace {
void applyPreviewOrder(std::vector<std::size_t> &indices, const auto &entries, const std::vector<std::string> &order) {
    if (order.empty()) return;
    std::unordered_map<std::string_view, std::size_t> ranks;
    for (std::size_t i = 0; i < order.size(); ++i) ranks.emplace(order[i], i);
    std::ranges::stable_sort(indices, {}, [&](std::size_t i) {
        const auto it = ranks.find(entries[i].id);
        return it == ranks.end() ? order.size() : it->second;
    });
}
}

std::vector<std::size_t> scorePreviewPatternOrder(const ScorePreviewScene &scene, const ScorePreviewSettings &look) {
    std::vector<std::size_t> indices;
    for (std::size_t i = 0; i < scene.score->patterns.size(); ++i)
        if (!scene.score->patterns[i].arrangementOnly) indices.push_back(i);
    applyPreviewOrder(indices, scene.score->patterns, look.patternOrder);
    return indices;
}

std::vector<std::size_t> scorePreviewInstrumentOrder(const ScorePreviewScene &scene, const ScorePreviewSettings &look,
                                                      std::size_t pattern) {
    auto indices = scene.patternInstruments[pattern];
    if (const auto it = look.instrumentOrder.find(scene.score->patterns[pattern].id); it != look.instrumentOrder.end())
        applyPreviewOrder(indices, scene.score->channels, it->second);
    return indices;
}

std::string scorePreviewInstrumentName(const ScorePreviewScene &scene, std::size_t pattern, std::size_t channel) {
    const auto &name = scene.score->channels[channel].name;
    const auto &numbers = scene.instrumentNumbers[pattern];
    const auto number = numbers.find(channel);
    return number == numbers.end() ? name : std::to_string(number->second) + ". " + name;
}

void applyScorePreviewPreset(ScorePreviewSettings &look) {
    const int i = std::clamp(look.preset, 0, int(presets.size()) - 1);
    const auto &preset = presets[i];
    look.background = preset.background;
    char accent[8];
    std::snprintf(accent, sizeof(accent), "#%06X", unsigned(preset.colors.front() & 0xffffff));
    look.accent = accent;
    look.colors = 0;
    look.line = preset.line;
    look.marker = preset.marker;
    look.ripple = preset.hit;
    look.rounded = false;
    look.bloom = preset.bloom;
    look.bloomColor = 0;
    look.grade = preset.grade;
    look.noteWidth = preset.noteWidth;
}

std::shared_ptr<const gui::Texture> readScorePreviewBackdrop(const std::filesystem::path &path) {
    if (std::filesystem::file_size(path) > 16 * 1024 * 1024)
        throw std::runtime_error("Choose a PNG image under 16 MB and up to 2048 × 2048.");
    std::ifstream file(path, std::ios::binary);
    const std::string png{std::istreambuf_iterator<char>(file), {}};
    std::size_t pixels = 2048 * 2048;
    try {
        return readPackTexture(png, pixels);
    } catch (const std::exception &) {
        throw std::runtime_error("Choose a PNG image under 16 MB and up to 2048 × 2048.");
    }
}

Document readScorePreviewMidi(const std::filesystem::path &file,bool foldInitialBend) {
    const auto midi = readMidiFile(file);
    Document result;
    result.channels.clear();
    result.patterns.clear();
    result.clips.clear();
    std::map<unsigned,std::string> channels;
    std::array<bool,16> enabled;
    enabled.fill(true);
    const auto lanes=midi_import::lanes(midi,0,enabled,false,true);
    for(std::size_t index=0;index<lanes.size();){
        const auto i=lanes[index].track;
        const auto &track=midi.tracks[i];
        Pattern part;
        part.id = newId();
        part.name = track.name.empty() ? "MIDI " + std::to_string(i + 1) : track.name;
        std::uint64_t order=0;
        ImportedMidi::Tick end=0;
        while(index<lanes.size() && lanes[index].track==i){
            const auto &lane=lanes[index++];
            auto &id=channels[lane.port*16+lane.channel];
            if(id.empty()){
                Channel channel;
                id=channel.id=newId();
                channel.name="MIDI "+std::to_string(lane.channel+1);
                channel.asset=midi_import::usesDancePiano(midi,lane) ? midi_import::dancePianoAsset :
                    "resources/soundfonts/MuseScore_General.sf2";
                channel.bank=lane.channel==9?128:0;
                result.channels.push_back(std::move(channel));
            }
            midi_import::appendLane(part,lane,midi.division,id,lane.channel,order,foldInitialBend);
            for(const auto *note:lane.notes)end=std::max(end,note->end);
            for(const auto *control:lane.controls)end=std::max(end,control->at+1);
        }
        midi_import::sortEvents(part);
        result.clips.push_back(Clip{.id = newId(), .patternId = part.id, .length = Beat(std::int64_t(end),midi.division),
                                   .row = std::min(Clip::maxRow, int(result.clips.size()))});
        result.patterns.push_back(std::move(part));
    }
    if (result.patterns.empty() || std::ranges::none_of(result.patterns, [](const auto &part) { return !part.notes.empty(); }))
        throw std::runtime_error("The MIDI file contains no notes.");
    const auto tuning=inferMidiTuning(result,result.patterns,midi);
    for (auto &part : result.patterns) part.midiTuning=tuning;
    for(const auto &[tick,meter]:midi.meters){
        Marker marker;
        marker.id=newId();
        marker.type="meter";
        marker.at=Beat(std::int64_t(tick),midi.division);
        marker.numerator=meter.numerator;
        marker.denominator=meter.denominator;
        result.markers.push_back(std::move(marker));
    }
    if (midi.tempo.contains(0)) result.bpm = midi.tempo.at(0);
    double previous = result.bpm;
    for (const auto &[tick, bpm] : midi.tempo) {
        if (!tick || bpm == previous) continue;
        if (result.tempo.empty()) result.tempo.push_back({newId(), Beat{}, result.bpm, false});
        result.tempo.push_back({newId(), Beat(std::int64_t(tick),midi.division), bpm, false});
        previous = bpm;
    }
    validate(result);
    return result;
}

std::shared_ptr<const ScorePreviewScene> makeScorePreview(Document score,
                                                          const std::unordered_set<std::string> &excluded,
                                                          const ScorePreviewSettings &settings,
                                                          std::shared_ptr<const ScorePreviewSoundtrack> soundtrack) {
    auto scene = std::make_shared<ScorePreviewScene>();
    const auto microTuning = [&](const TuningScale &scale, int edo) {
        const auto found = std::ranges::find_if(scene->microTunings,[&](const auto &t) {
            return t.divisions == edo && t.scale == scale;
        });
        if (found != scene->microTunings.end()) return std::size_t(found-scene->microTunings.begin());
        scene->microTunings.emplace_back(scale,edo,score.referenceHz);
        scene->tonnetzDivisions.push_back(tonnetzDivisions(scene->microTunings.back()));
        return scene->microTunings.size()-1;
    };
    microTuning(score.tuning,score.edo);
    /* Tuning caption registry.
    scene->chordTunings.push_back(chordTuningName(score.tuning, score.edo));
    const auto tuningIndex = [&](std::string name) {
        const auto found = std::ranges::find(scene->chordTunings, name);
        if (found != scene->chordTunings.end()) return std::size_t(found - scene->chordTunings.begin());
        scene->chordTunings.push_back(std::move(name));
        return scene->chordTunings.size() - 1;
    };
    */
    scene->soundtrack = std::move(soundtrack);
    score.loopRange = false;
    std::unordered_map<std::string_view, std::size_t> patternIndices;
    for (std::size_t i = 0; i < score.patterns.size(); ++i) patternIndices.emplace(score.patterns[i].id, i);
    std::unordered_map<std::string_view, std::size_t> instrumentIndices;
    for (std::size_t i = 0; i < score.channels.size(); ++i) instrumentIndices.emplace(score.channels[i].id, i);
    std::unordered_set<std::string> placedPatterns;
    std::unordered_set<std::string_view> unscopedPatterns;
    scene->patternInstruments.resize(score.patterns.size());
    scene->instrumentNumbers.resize(score.patterns.size());
    scene->instrumentGroups.resize(score.patterns.size());
    for (const auto &clip : score.clips) {
        placedPatterns.insert(clip.patternId);
        if (clip.channelId.empty()) unscopedPatterns.insert(clip.patternId);
        else if (const auto i = instrumentIndices.find(clip.channelId); i != instrumentIndices.end())
            scene->patternInstruments[patternIndices.at(clip.patternId)].push_back(i->second);
    }
    for (std::size_t i = 0; i < score.patterns.size(); ++i) {
        const auto &part = score.patterns[i];
        auto &instruments = scene->patternInstruments[i];
        if (!placedPatterns.contains(part.id) || unscopedPatterns.contains(part.id)) {
            std::unordered_set<std::size_t> used;
            for (const auto &note : part.notes) used.insert(instrumentIndices.at(note.channelId));
            for (const auto &control : part.midiControls) used.insert(instrumentIndices.at(control.channelId));
            instruments.insert(instruments.end(), used.begin(), used.end());
        }
        std::ranges::sort(instruments);
        instruments.erase(std::unique(instruments.begin(), instruments.end()), instruments.end());
    }
    // Use source order so dragging preview layers does not renumber their labels.
    struct NameCount {std::size_t rows = 0, singleUse = 0, next = 0;};
    std::unordered_map<std::string_view, NameCount> names;
    std::vector<std::size_t> channelUses(score.channels.size());
    for (std::size_t i = 0; i < score.patterns.size(); ++i) {
        if (score.patterns[i].arrangementOnly) continue;
        for (const auto channel : scene->patternInstruments[i]) {
            ++channelUses[channel];
            ++names[score.channels[channel].name].rows;
        }
    }
    for (std::size_t channel = 0; channel < score.channels.size(); ++channel)
        if (channelUses[channel] == 1) ++names.at(score.channels[channel].name).singleUse;
    for (std::size_t i = 0; i < score.patterns.size(); ++i) {
        if (score.patterns[i].arrangementOnly) continue;
        for (const auto channel : scene->patternInstruments[i]) {
            auto &name = names.at(score.channels[channel].name);
            // A lone single-use instrument can retain its base name next to repeated rows.
            if (name.rows > 1 && (channelUses[channel] > 1 || name.singleUse != 1))
                scene->instrumentNumbers[i].emplace(channel, ++name.next);
        }
    }
    std::erase_if(score.clips, [&](const Clip &clip) {
        const auto found = patternIndices.find(clip.patternId);
        return found == patternIndices.end() || excluded.contains(clip.patternId) ||
            (!excluded.empty() && (clip.audioSource || score.patterns[found->second].arrangementOnly));
    });
    double endBeat = 0;
    for (const auto &clip : score.clips)
        endBeat = std::max(endBeat, clip.start.value() + clip.length.value());
    for (const auto &part : score.patterns) {
        if (part.arrangementOnly || excluded.contains(part.id) || placedPatterns.contains(part.id) || !patternHasEvents(part))
            continue;
        const double length = patternPlaybackLength(score, part);
        if (endBeat + length > 1000000.) throw std::runtime_error("Music visualization exceeds the project timeline.");
        score.clips.push_back(Clip{.id = newId(), .patternId = part.id, .start = Beat::fromDouble(endBeat),
            .length = Beat::fromDouble(length), .row = score.arrangementSoloRows.empty()?0:*score.arrangementSoloRows.begin()});
        endBeat += length;
    }
    validate(score);
    scene->tempo = TempoMap(score);
    const auto &tempo = scene->tempo;
    using BendLanes = std::unordered_map<std::string_view,std::array<std::size_t,16>>;
    std::vector<std::optional<BendLanes>> bends(patternIndices.size());
    int low = std::numeric_limits<int>::max(), high = std::numeric_limits<int>::min();
    for (const auto &clip : score.clips) {
        const auto index = patternIndices.at(clip.patternId);
        const auto &part = score.patterns[index];
        if (clip.muted || !arrangementRowAudible(score, clip.row) || clip.audioSource || part.arrangementOnly) continue;
        if (!bends[index]) {
            auto &lanes = bends[index].emplace();
            for (const auto &bend : part.masterPitch) {
                auto &id = lanes[bend.channelId][bend.midiChannel];
                if (!id) {id = scene->bendLanes.size(); scene->bendLanes.emplace_back();}
                scene->bendLanes[id].push_back(&bend);
            }
        }
        std::unordered_map<std::string_view, std::vector<Marker>> chordMarkers;
        std::unordered_map<std::string_view,std::size_t> microLanes;
        const auto *grid=patternTuningGrid(score,part);
        const auto defaultMicro = grid ? microTuning(grid->scale,grid->edo) :
            usesMidiTuning(score,part) ? microTuning(TuningScale{"measured","Measured pitches (unresolved tuning)",{}},0) : 0;
        // const auto defaultTuning = tuningIndex(scene->microTunings[defaultMicro].label);
        const bool defaultChordTemperament = part.pitchGrid ?
            supportsScoreChordTemperament(part.pitchGrid->scale, part.pitchGrid->edo) :
            supportsScoreChordTemperament(score.tuning, score.edo);
        for (const auto &instance : clipNotes(clip, part)) {
            const auto &note = *instance.note;
            const auto receiver = clip.channelId.empty() ? std::string_view(note.channelId) : std::string_view(clip.channelId);
            if (note.muted || note.velocity <= 0 || !clip.includesChannel(note.channelId)) continue;
            if (scene->notes.size() >= 1000000) throw std::runtime_error("Music visualization exceeds one million note instances.");
            const auto channelBends = bends[index]->find(note.channelId);
            const auto bendLane = channelBends == bends[index]->end() ? 0 : channelBends->second[note.midiChannel];
            const double cents = soundingPitchOffset(note,instance.elapsed,scene->bendLanes[bendLane]);
            const double hz = note.pitch.hz(score.referenceHz) * std::exp2(cents / 1200.);
            const double midi = 69 + 12 * std::log2(hz / score.referenceHz);
            const auto key = int(std::lround(midi));
            low = std::min(low, key);
            high = std::max(high, key);
            const auto [group, added] = scene->instrumentGroups[index].try_emplace(
                instrumentIndices.at(receiver), scene->groupNotes.size());
            if (added) {
                scene->groupNotes.emplace_back();
                scene->groupSources.push_back({index, group->first});
            }
            bool chordTemperament = defaultChordTemperament;
            // auto chordTuning = defaultTuning;
            auto [markers, newChannel] = chordMarkers.try_emplace(receiver);
            if (newChannel) {
                markers->second = rollPitchSnapMarkers(score, part, receiver, clip.id, clip.start.value());
                microLanes.emplace(receiver,scene->tuningLanes.size());
                auto &lane = scene->tuningLanes.emplace_back(ScorePreviewScene::TuningLane{defaultMicro,{}});
                for (const auto &mark : markers->second) {
                    if (mark.type != "scale") continue;
                    std::size_t id = defaultMicro;
                    if (mark.scaleGrid && mark.scaleId == "tuning") id = microTuning(mark.scaleGrid->scale,mark.scaleGrid->edo);
                    else if (const auto grid = markerChromaticGrid(mark)) id = microTuning(grid->scale,grid->edo);
                    else if (mark.scaleGrid) id = microTuning(mark.scaleGrid->scale,mark.scaleGrid->edo);
                    lane.changes.emplace_back(mark.at.value(),id);
                }
            }
            if (const auto *marker = rollPitchSnapMarkerAt(markers->second, note.start.value() + instance.elapsed)) {
                if (const auto grid = markerChromaticGrid(*marker)) {
                    chordTemperament = supportsScoreChordTemperament(grid->scale, grid->edo);
                    // chordTuning = tuningIndex(chordTuningName(grid->scale, grid->edo));
                } else if (marker->scaleGrid) {
                    chordTemperament = false;
                    // chordTuning = tuningIndex(chordTuningName(marker->scaleGrid->scale, marker->scaleGrid->edo));
                }
            }
            scene->notes.push_back({tempo.secondsAt(clip.start.value() + instance.start),
                tempo.secondsAt(clip.start.value() + instance.end), midi,
                note.noteColor ? presets.front().colors[(note.noteColor - 1) % presets.front().colors.size()] : part.clipColor.value_or(0),
                group->second, chordTemperament, /*chordTuning,*/ &note, clip.start.value()+instance.start-instance.elapsed,
                bendLane, microLanes.at(receiver),
                chordOccurrence(placedPatterns.contains(part.id) ? clip.id : part.id,receiver,note.id,instance.repeatIndex)});
        }
    }
    std::ranges::stable_sort(scene->notes, {}, &ScorePreviewScene::NoteBar::start);
    // if (!scene->notes.empty()) scene->defaultChordTuning=scene->notes.front().chordTuning;
    scene->maxEnds.reserve(scene->notes.size());
    double maxEnd = 0;
    for (std::size_t i = 0; i < scene->notes.size(); ++i) {
        const auto &note = scene->notes[i];
        maxEnd = std::max(maxEnd, note.end);
        scene->maxEnds.push_back(maxEnd);
        auto &group = scene->groupNotes[note.group];
        group.push_back({i, group.empty() ? note.end : std::max(group.back().maxEnd, note.end)});
    }
    if (!scene->notes.empty()) {
        scene->lowKey = low - 3;
        scene->highKey = std::max(scene->lowKey + 12, high + 3);
    }
    scene->duration = tempo.secondsAt(endBeat);
    if (!settings.soloInstruments.empty())
        for (auto &channel : score.channels) channel.solo = settings.soloInstruments.contains(channel.id);
    for (auto &channel : score.channels)
        if (settings.mutedInstruments.contains(channel.id)) channel.muted = true;
    scene->score = std::make_shared<const Document>(std::move(score));
    return scene;
}

ScorePreviewLayers prepareScorePreviewLayers(const ScorePreviewScene &scene, const ScorePreviewSettings &look) {
    ScorePreviewLayers layers;
    layers.groups.resize(scene.groupNotes.size());
    for (const auto pattern : scorePreviewPatternOrder(scene, look)) {
        const auto styles = look.instruments.find(scene.score->patterns[pattern].id);
        for (const auto channel : scorePreviewInstrumentOrder(scene, look, pattern)) {
            const auto group = scene.instrumentGroups[pattern].find(channel);
            if (group == scene.instrumentGroups[pattern].end()) continue;
            gui::Rgba customColor = 0;
            if (styles != look.instruments.end()) {
                const auto style = styles->second.find(scene.score->channels[channel].id);
                if (style != styles->second.end()) {
                    if (!style->second.visible) continue;
                    customColor = previewColor(style->second.color, 0);
                }
            }
            auto &paint = layers.groups[group->second];
            paint.color = customColor ? customColor : scorePreviewInstrumentColor(look.colors == 1 ? pattern : channel, look);
            paint.useNoteColor = look.colors == 2 && !customColor;
            layers.frontToBack.push_back(group->second);
        }
    }
    if (layers.frontToBack.size() > 1) {
        const auto distance = [](std::size_t rank) { return -std::expm1(-.25f * float(rank)); };
        layers.farthestDistance = distance(layers.frontToBack.size() - 1);
        for (std::size_t rank = 1; rank < layers.frontToBack.size(); ++rank)
            layers.groups[layers.frontToBack[rank]].distance = distance(rank);
    }
    return layers;
}

// The inverse projection maps each output pixel back to the flat piano roll.
// Normalizing both axes separately keeps the same field of view for portrait
// and landscape videos. Both curves are monotone out to the four corners.
gui::Vec2 scoreLensSource(gui::Vec2 p,gui::Rect box,const ScorePreviewSettings &look) {
    if(!look.fisheye || look.lensStrength<=0 || box.empty())return p;
    const float x=(p.x-box.cx())*2/box.w,y=(p.y-box.cy())*2/box.h;
    const float k=1.65f*float(look.lensStrength);
    const float r2=x*x+y*y;
    const float scale=look.distortion==0?std::sqrt((1+k)/(1+k*r2)):std::sqrt((1+k*r2)/(1+2*k));
    return {box.cx()+(p.x-box.cx())*scale,box.cy()+(p.y-box.cy())*scale};
}

struct ScorePreviewLens {
    gui::DrawList scene;
    gui::Surface flat;
    std::vector<gui::Rgba> warped;
    // One quadrant in 24.8 fixed point. Reflecting the taps, rather than
    // rounded pixels, keeps even and odd canvas sizes exactly symmetric.
    struct Sample {int x,y;};
    std::vector<Sample> samples;
    double strength=-1;
    int mode=-1;
    static gui::Rgba blend(gui::Rgba a,gui::Rgba b,unsigned f) {
        constexpr unsigned pair=0x00ff00ffu;
        const auto rb=(((a&pair)*(256-f)+(b&pair)*f+0x00800080u)>>8)&pair;
        const auto g=(((a&0xff00u)*(256-f)+(b&0xff00u)*f+0x8000u)>>8)&0xff00u;
        return 0xff000000u|rb|g;
    }
    void composite(gui::DrawList &out,gui::Rect frame,const ScorePreviewSettings &look){
        const int w=std::max(1,int(std::round(frame.w))),h=std::max(1,int(std::round(frame.h)));
        if(flat.width!=w || flat.height!=h){
            flat.resize(w,h);
            warped.resize(flat.pixels.size());
            samples.clear();
        }
        gui::Renderer(flat).render(scene);
        if(w<2 || h<2){out.image(frame,flat.pixels.data(),w,h);return;}
        const int cols=(w+1)/2,rows=(h+1)/2;
        const gui::Rect box{0,0,float(w),float(h)};
        const auto sample=[&](int x,int y){
            const auto p=scoreLensSource({x+.5f,y+.5f},box,look);
            return Sample{std::clamp(int((p.x-.5f)*256+.5f),0,(w-1)*256-1),
                          std::clamp(int((p.y-.5f)*256+.5f),0,(h-1)*256-1)};
        };
        if(!look.accelerateFisheye)samples.clear();
        else if(samples.empty() || mode!=look.distortion || strength!=look.lensStrength){
            samples.resize(std::size_t(cols)*rows);
            for(int y=0;y<rows;++y)for(int x=0;x<cols;++x)samples[y*cols+x]=sample(x,y);
            strength=look.lensStrength;
            mode=look.distortion;
        }
        for(int y=0;y<rows;++y)for(int x=0;x<cols;++x){
            const auto s=samples.empty()?sample(x,y):samples[y*cols+x];
            const int u=s.x>>8,v=s.y>>8;
            const auto paint=[&](int dst,int src,int dx,int dy){
                const auto *p=flat.pixels.data()+src;
                if(p[0]==p[dx] && p[0]==p[dy] && p[0]==p[dy+dx])warped[dst]=p[0];
                else warped[dst]=blend(blend(p[0],p[dx],s.x&255),blend(p[dy],p[dy+dx],s.x&255),s.y&255);
            };
            paint(y*w+x,v*w+u,1,w);
            paint(y*w+w-1-x,v*w+w-1-u,-1,w);
            paint((h-1-y)*w+x,(h-1-v)*w+u,1,-w);
            paint((h-y)*w-1-x,(h-v)*w-1-u,-1,-w);
        }
        out.image(frame,warped.data(),w,h);
    }
};

static void drawScoreParticles(gui::DrawList &dl,gui::Rect box,const ScorePreviewSettings &look,double seconds) {
    using namespace gui;
    // A deterministic depth and phase per particle keep pause, seek and MP4
    // export in sync, including during lead-in and rests between phrases.
    const auto random=[](unsigned seed){
        seed=(seed^(seed>>16))*0x7feb352du;
        seed=(seed^(seed>>15))*0x846ca68bu;
        return float((seed^(seed>>16))&0xffffffu)/16777216.f;
    };
    const float unit=std::min(box.w/960.f,box.h/540.f);
    const bool across=look.particleDirection==1;
    const auto color=previewColor(look.particleColor,0xffffffffu);
    for(int i=0;i<look.particleAmount;++i){
        const auto seed=unsigned(i)*7+1;
        const float z=random(seed),phase=6.2831853f*random(seed+1);
        const double elapsed=seconds*look.particleSpeed;
        const double travel=random(seed+2)+elapsed*(.018+.046*z)*(look.particleMode==2?3.:1.);
        const float progress=float(travel-std::floor(travel));
        const float wobble=float(std::sin(phase+elapsed*(.55+.4*z)));
        const float lane=random(seed+3)+.012f*wobble;
        const float t=progress*1.14f-.07f;
        const Vec2 p{box.x+box.w*(across?1-t:lane),box.y+box.h*(across?lane:t)};
        const float pulse=.5f+.5f*float(std::sin(phase+seconds*(1.4+random(seed+4)*2)));
        const float r=std::max(.36f,unit*float(look.particleSize)*(.32f+.65f*z));
        const float opacity=float(look.particleOpacity)*(.35f+.65f*z);
        if(look.particleMode==1){
            const float flash=pulse*pulse*pulse;
            const auto light=withAlpha(color,opacity*(.2f+.8f*flash));
            const float reach=r*(1+3.3f*flash);
            dl.circle(p,reach,withAlpha(color,opacity*flash*.12f));
            dl.line({p.x-reach,p.y},{p.x+reach,p.y},light,std::max(.55f,r*.63f));
            dl.line({p.x,p.y-reach},{p.x,p.y+reach},light,std::max(.55f,r*.63f));
            dl.circle(p,r,light);
        }else if(look.particleMode==2){
            const float length=r*(9+15*random(seed+5));
            const auto tail=[&](float f){return Vec2{p.x+(across?length*f:0),p.y-(across?0:length*f)};};
            for(int j=0;j<8;++j){
                const float fade=1-j/8.f;
                dl.line(tail(j/8.f),tail((j+1)/8.f),withAlpha(color,opacity*fade*fade),std::max(.5f,1.6f*r*fade),LineCap::Flat);
            }
            dl.circle(p,r*2,withAlpha(color,.16f*opacity));
            dl.circle(p,r,withAlpha(color,opacity));
        }else dl.circle(p,r,withAlpha(color,opacity*(.58f+.42f*pulse)));
    }
}

namespace {
// In rests, consult the same channel-local marker lanes as sounding notes.
// Use the last onset (the first upcoming onset for lead-in) so seeking into a
// rest gives the same grid as continuous playback. Never use the last frame.
static int followTonnetz(const ScorePreviewScene &scene,const ScorePreviewLayers &layers,
                         const ScorePreviewSettings &look,double seconds,std::span<const ChordVoice> voices,
                         const ScorePreviewScene::NoteBar *&rest) {
    const int fixed=look.tonnetz.edo;
    if(fixed>=0 && (!voices.empty() || !fixed || look.tonnetz.effectiveValMode()!=TonnetzValMode::Marker ||
                    scene.score->intervalMappings.empty()))return fixed;
    if(scene.tonnetzDivisions.empty())return 0;
    int edo=-1;
    if(!voices.empty()){
        for(const auto &v:voices){
            if(!v.tuning)return 0;
            const int n=scene.tonnetzDivisions[v.tuning-scene.microTunings.data()];
            if(edo>=0 && edo!=n)return 0;
            edo=n;
        }
        return edo;
    }
    const double beat=scene.tempo.beatAt(std::max(0.,seconds));
    double chosen=0.;
    for(std::size_t g=0;g<scene.groupNotes.size();++g){
        const auto &group=scene.groupNotes[g];
        if(group.empty() || !layers.groups[g].color)continue;
        const auto &channel=scene.score->channels[scene.groupSources[g].channel];
        if(channel.muted || isPercussion(channel) ||
           (!look.soloInstruments.empty() && !look.soloInstruments.contains(channel.id)))continue;
        const auto next=std::upper_bound(group.begin(),group.end(),seconds,[&](double time,const auto &item){
            return time<scene.notes[item.index].start;
        });
        const auto &bar=scene.notes[(next==group.begin()?next:std::prev(next))->index];
        const int n=scene.tonnetzDivisions[previewTuningAt(scene,bar,beat)];
        const bool better=edo<0 || (chosen>seconds ? bar.start<chosen : bar.start<=seconds && bar.start>chosen);
        if(better){chosen=bar.start;edo=n;rest=&bar;}
        else if(chosen==bar.start && edo!=n)edo=0;
    }
    return fixed>0?fixed:edo<0?scene.tonnetzDivisions.front():edo;
}

struct TonnetzLayout {
    gui::Rect box;
    int size,columns,layers;
    float band,w,h,step;
    TonnetzLayout(gui::Rect area,const TonnetzGrid &mesh,double zoom):box(area) {
        size=std::max(10,int(15*std::min(box.w/960.f,box.h/540.f)));
        band=size*2.f;
        layers=mesh.layers;
        columns=std::clamp(int(std::lround(std::sqrt(layers*box.w/box.h))),1,layers);
        w=box.w/columns;
        h=std::max(1.f,box.h-(mesh.edo?0.f:2*band))/((mesh.layers+columns-1)/columns);
        const float fit=std::min(w/(2*mesh.radius+1.4f),h/(1.732051f*mesh.radius+1.4f));
        // Density is relative to the frame, not the physical monitor. Keep all
        // canonical representatives in frame at the initial zoom if possible.
        const float spacing=std::min(std::min(box.w,box.h)/24.f,fit);
        const float floor=std::max(5.f,std::sqrt(box.w*box.h/12500.f));
        step=std::max(floor,(mesh.edo?spacing:fit)*float(zoom));
    }
    gui::Rect pane(int layer) const {
        const int row=layer/columns;
        const float width=box.w/std::min(columns,layers-row*columns);
        return {box.x+width*(layer%columns),box.y+h*row,width,h};
    }
    gui::Vec2 point(gui::Vec2 c,int i,int j) const {
        return {c.x+step*(i+.5f*j),c.y-.8660254f*step*j};
    }
    gui::Vec2 point(TonnetzGrid::Point p) const {
        return point({box.cx(),box.cy()},p.i,p.j);
    }
    bool visible(TonnetzGrid::Point p) const {
        const auto xy=point(p);
        return box.shrink(.31f*step,band+.31f*step).contains(xy);
    }
    int pick(const TonnetzGrid &mesh,gui::Vec2 mouse,TonnetzGrid::Point &cell) const {
        if(mesh.edo){
            for(int layer=0;layer<mesh.layers;++layer){
                const auto area=pane(layer);
                if(!area.contains(mouse))continue;
                const int j=int(std::lround((area.cy()-mouse.y)/(.8660254f*step)));
                const int i=int(std::lround((mouse.x-area.cx())/step-j*.5f));
                const auto p=point({area.cx(),area.cy()},i,j);
                if(std::hypot(p.x-mouse.x,p.y-mouse.y)>step*.38f)return -1;
                cell={i,j};
                return mesh.degree(layer,i,j);
            }
        }else{
            cell.j=int(std::lround((box.cy()-mouse.y)/(.8660254f*step)));
            cell.i=int(std::lround((mouse.x-box.cx())/step-cell.j*.5f));
            const auto p=point(cell);
            if(visible(cell) && std::hypot(p.x-mouse.x,p.y-mouse.y)<=step*.31f)return 0;
        }
        return -1;
    }
};
struct TonnetzLight {
    gui::Rgba color=0;
    int count=0;
    double error=0,attack=0;
    bool candidate=false,unison=false;
};
// The three line families are independent of tuning. Draw entire strokes,
// then only visit visible vertices. No point or edge cache grows with time.
void drawPeriodicTonnetz(gui::DrawList &dl,gui::Font &font,const TonnetzGrid &mesh,
                         const TonnetzLayout &layout,const std::vector<TonnetzLight> &active,
                         gui::Rgba ink,gui::Rgba accent,float opacity,bool bloom) {
    using namespace gui;
    const float s=layout.step;
    const float weight=std::clamp(s*.032f,.6f,1.6f);
    const auto wire=withAlpha(ink,.19f*opacity);
    const auto idle=withAlpha(ink,.89f*opacity);
    const float dot=std::clamp(s*.047f,.5f,2.8f);
    for(int layer=0;layer<mesh.layers;++layer){
        const auto area=layout.pane(layer);
        const Vec2 c{area.cx(),area.cy()};
        dl.pushClip(area);
        const int rows=int(std::ceil(area.h/(1.7320508f*s)))+1;
        const int half=int(std::ceil(.5f*area.w/s))+1;
        const auto point=[&](int i,int j){return layout.point(c,i,j);};
        for(int j=-rows;j<=rows;++j){
            const int shift=j/2;
            dl.line(point(-half-shift,j),point(half-shift,j),wire,weight);
        }
        const int extent=half+(rows+1)/2;
        for(int i=-extent;i<=extent;++i){
            dl.line(point(i,-rows),point(i,rows),wire,weight);
            dl.line(point(i+rows,-rows),point(i-rows,rows),wire,weight);
        }
        const auto light=[&](int i,int j)->const TonnetzLight & {
            return active[mesh.degree(layer,i,j)];
        };
        // Trace intervals underneath their endpoints. A simultaneous triad
        // outlines a face only if the three vertices represent distinct classes.
        for(int j=-rows;j<=rows;++j)for(int x=-half;x<=half;++x){
            const int i=x-j/2;
            const auto &a=light(i,j);
            if(!a.count)continue;
            const auto p=point(i,j);
            for(int k=0;k<3;++k){
                const auto [u,v]=TonnetzGrid::directions[k];
                const auto &b=light(i+u,j+v);
                if(!b.count || &a==&b)continue;
                const auto q=point(i+u,j+v);
                if(k<2){
                    const auto [du,dv]=TonnetzGrid::directions[k+1];
                    const auto &other=light(i+du,j+dv);
                    if(other.count && &other!=&a && &other!=&b)
                        dl.triangle(p,q,point(i+du,j+dv),withAlpha(a.color,.18f*opacity));
                }
                dl.line(p,q,withAlpha(mix(a.color,b.color,.5f),.72f*opacity),weight*1.8f);
            }
        }
        for(int j=-rows;j<=rows;++j)for(int x=-half;x<=half;++x){
            const int i=x-j/2;
            const auto p=point(i,j);
            if(!area.grow(.5f*s).contains(p))continue;
            const auto &a=light(i,j);
            if(a.count){
                const float radius=s*(.133f+.035f*float(a.attack));
                if(bloom)dl.circle(p,radius*2.3f,withAlpha(a.color,.09f*opacity));
                dl.circle(p,radius*1.55f,withAlpha(a.color,.18f*opacity));
                dl.circle(p,radius,withAlpha(a.color,opacity));
                dl.circle(p,radius*.48f,withAlpha(mix(a.color,ink,.4f),opacity));
            }else dl.circle(p,dot,idle);
        }
        if(!layer){
            dl.ring(c,s*.255f,withAlpha(accent,.97f*opacity),weight*1.5f);
            dl.ring(c,s*.359f,withAlpha(accent,.58f*opacity),weight);
        }
        if(mesh.layers>1){
            dl.stroke(area,withAlpha(ink,.42f*opacity));
            // Keep the layer index clear of the common pitch-axis legend.
            const auto label=area.shrink(6,0).cutTop(layout.band+3).takeTop(layout.size*1.45f).takeLeft(3.f*layout.size);
            dl.fill(label,withAlpha(ink,.12f*opacity));
            dl.textIn(font,label,"L"+std::to_string(layer),withAlpha(ink,opacity),layout.size,Align::Center);
        }
        dl.popClip();
    }
}

}
static std::string spelledInterval(const PrimeMonzo &monzo) {
    if(auto r=monzoRatio(monzo))
        return std::to_string(r->numerator)+"/"+std::to_string(r->denominator);
    std::string label;
    for(const auto &[p,e]:monzo)label+=(label.empty()?"":" * ")+std::to_string(p)+"^"+std::to_string(e);
    return label;
}
std::optional<TonnetzHit> inspectTonnetz(const ScorePreviewScene &scene,const ScorePreviewLayers &layers,
                                         const ScorePreviewSettings &look,double seconds,gui::Rect box,gui::Vec2 mouse) {
    const auto origin=look.tonnetz.originCents();
    if(!origin || !layers.tonnetzGrid || seconds<0 || !scene.score)return {};
    const auto &mesh=*layers.tonnetzGrid;
    const TonnetzLayout layout(box,mesh,look.pitchZoom);
    TonnetzGrid::Point cell;
    const auto index=layout.pick(mesh,mouse,cell);
    if(index<0)return {};
    std::vector<const ScorePreviewScene::NoteBar *> bars;
    const auto voices=soundingChordVoices(scene,layers,look,seconds,&bars);
    std::optional<TonnetzHit> hit;
    for(std::size_t i=0;i<voices.size();++i){
        const auto &v=voices[i];
        const double pitch=v.cents-v.globalCents;
        const auto match=tonnetzPosition(mesh,layers.tonnetzSources.get(),v,*bars[i]->source,*origin,look.tonnetz.tolerance);
        const auto *spelled=layers.tonnetzSources?layers.tonnetzSources->spelling(v):nullptr;
        const bool candidate=look.tonnetz.spelling && spelled && spelled->state==SpelledPitch::Ambiguous &&
            (spellingCell(spelled->relative)==cell || spellingCell(spelled->alternative)==cell);
        if(!candidate && (!match.matched() || (mesh.edo?match.degree!=index:match.cell!=cell)))continue;
        const auto [pattern,channel]=scene.groupSources[bars[i]->group];
        if(!hit){
            auto label=mesh.edo?mesh.nodes[index].label:TonnetzGrid::ratioLabel(cell);
            label+="   ("+std::to_string(cell.i)+", "+std::to_string(cell.j)+")";
            if(mesh.layers>1)label+="   L"+std::to_string(mesh.nodes[index].layer);
            hit=TonnetzHit{std::move(label),pitch};
        }
        // Count octaves relative to the displayed class, not its screen copy.
        const double folded=mesh.edo?mesh.nodes[index].cents:TonnetzGrid::classCents(cell);
        const auto position=match.kind==TonnetzPosition::Spelling?v.baseCents:pitch;
        const auto cycle=std::llround((position-*origin-match.error-folded)/1200.);
        char values[192];
        const auto milli=[](double x){return std::abs(x)<.0005?0.:x;};
        std::snprintf(values,sizeof(values),"   %.3f s   %.6f Hz   %+.4fc   Δ %+.3fc   %s   %+.0f × 8ve",seconds,
                      scene.score->referenceHz*std::exp2(v.cents/1200.),pitch-*origin,milli(match.error),
                      mesh.edo?"EDO":match.kind==TonnetzPosition::Exact?"JI":
                      match.kind==TonnetzPosition::Spelling?"Spelling":"By pitch",double(cycle));
        hit->detail+="\n"+scene.score->patterns[pattern].name+" / "+scene.score->channels[channel].name;
        if(!candidate)hit->detail+=values;
        if(!spelled)continue;
        if(spelled->state==SpelledPitch::Ambiguous) {
            hit->detail+="   ?  "+spelledInterval(spelled->relative)+"  /  "+spelledInterval(spelled->alternative);
        } else if(spelled->state==SpelledPitch::Known) {
            std::snprintf(values,sizeof(values),"    %+.3fc    Δ JI %+.3fc    Δ play %+.3fc",
                          milli(v.baseCents-*origin),milli(spelled->deviation),milli(pitch-v.baseCents));
            const bool tempered=spelled->nominal && std::abs(spelled->deviation)>ratioEqualityCents;
            hit->detail+="\n    "+std::string(tempered?"~":"")+spelledInterval(spelled->relative);
            if(!spelled->scheme.empty())hit->detail+="   "+std::string(spelled->scheme);
            hit->detail+=values;
        }
    }
    return hit;
}

// The grid cache contains only geometry. All lighting, errors and counts are
// evaluated from this frame's pitches, including after seeking or offline render.
static void drawTonnetz(gui::DrawList &dl,gui::Font &font,gui::Rect box,const ScorePreviewScene &scene,
                        const ScorePreviewLayers &layers,const ScorePreviewSettings &look,double seconds,
                        gui::Rgba background,gui::Rgba accent,float opacity) {
    using namespace gui;
    const auto &view=look.tonnetz;
    const auto origin=view.originCents();
    if(!origin || !scene.score)return;
    std::vector<const ScorePreviewScene::NoteBar *> bars;
    const auto voices=soundingChordVoices(scene,layers,look,seconds,&bars);
    const ScorePreviewScene::NoteBar *rest=nullptr;
    const int edo=view.spelling?0:followTonnetz(scene,layers,look,seconds,voices,rest);
    auto contrast=[](Rgba c)->Rgba{return 3*red(c)+6*green(c)+blue(c)>1420?0xff121c29u:0xffedf4ffu;};
    const auto ink=contrast(background);
    auto tint=[opacity](Rgba c,float a=1.f){return withAlpha(c,a*opacity);};
    auto &sources=layers.tonnetzSources;
    // Keep authored spellings available to the inspector even when only the
    // geometry is overridden by an independent Val.
    if(!edo || !scene.score->intervalMappings.empty()){
        if(!sources || sources->score!=scene.score.get() || sources->view!=view) {
            std::vector<SpellingOccurrence> requests;
            if(view.spelling || !scene.score->intervalMappings.empty()) {
                requests.reserve(scene.notes.size());
                for(const auto &bar:scene.notes)
                    requests.push_back({scene.groupSources[bar.group].pattern,bar.source,bar.originBeat,bar.occurrence});
            }
            sources=std::make_shared<TonnetzSources>(*scene.score,view,requests);
        }
    }else sources.reset();
    if(!view.spelling && view.edo<0 && !edo){
        layers.tonnetzGrid.reset();
        dl.textIn(font,box,"Select EDO or 5-limit JI",tint(ink),std::max(10,int(box.h*.03f)),Align::Center);
        return;
    }
    auto axes=sources?sources->axes(edo,voices):TonnetzSources::independentAxes(view,edo);
    // In a rest, use the same lane and beat that supplied the EDO. Otherwise
    // a custom marker would briefly revert to patent between successive notes.
    if(rest && sources && edo && view.effectiveValMode()==TonnetzValMode::Marker){
        const auto &doc=*scene.score;
        const auto &pattern=doc.patterns[scene.groupSources[rest->group].pattern];
        const double beat=scene.tempo.beatAt(std::max(0.,seconds));
        const auto *rule=mappingLocation(doc,pattern.id,rest->source->channelId,
                              rest->source->start.value()+beat-rest->originBeat,beat).rule;
        axes=TonnetzSources::markerAxes(edo,rule && rule->mapping.get().active()?
                                           findMapping(doc,rule->mapping.get().scheme):nullptr);
    }
    if(!axes) {
        layers.tonnetzGrid.reset();
        dl.textIn(font,box,view.hasValInput()?"Val does not match "+std::to_string(edo)+" EDO":
                  "No common Val axes   ·   Select Patent Val or spelling",tint(ink),std::max(10,int(box.h*.03f)),Align::Center);
        return;
    }
    if(!layers.tonnetzGrid || layers.tonnetzGrid->edo!=edo ||
       layers.tonnetzGrid->a!=axes->i || layers.tonnetzGrid->b!=axes->j)
        layers.tonnetzGrid=std::make_shared<TonnetzGrid>(edo,*axes);
    const auto &mesh=*layers.tonnetzGrid;
    const TonnetzLayout layout(box,mesh,look.pitchZoom);
    std::vector<TonnetzLight> active(edo);
    using Cell=TonnetzGrid::Point;
    std::map<Cell,TonnetzLight> pure;
    if(!edo)for(const auto &v:mesh.nodes)if(layout.visible(v.p))pure.emplace(v.p,TonnetzLight{});
    int outside=0,ambiguous=0,higher=0,offscreen=0,byPitch=0,unaligned=0;
    std::map<double,Cell> sounding;
    for(std::size_t i=0;i<voices.size();++i){
        const auto &v=voices[i];
        const auto match=tonnetzPosition(mesh,layers.tonnetzSources.get(),v,*bars[i]->source,*origin,view.tolerance);
        if(!match.matched()){
            if(match.kind==TonnetzPosition::Ambiguous) {
                ++ambiguous;
                if(view.spelling)if(auto p=sources->spelling(v)) {
                    for(const auto *identity:{&p->relative,&p->alternative})
                        if(auto cell=spellingCell(*identity);cell && layout.visible(*cell))pure[*cell].candidate=true;
                }
            }
            else if(match.kind==TonnetzPosition::Unaligned)++unaligned;
            else if(match.kind==TonnetzPosition::HigherPrime)++higher;
            else ++outside;
            continue;
        }
        if(!edo){
            if(match.kind==TonnetzPosition::Pitch)++byPitch;
            if(!layout.visible(match.cell)){++offscreen;continue;}
            if(view.spelling) {
                const double pitch=v.cents-v.globalCents;
                const auto it=sounding.lower_bound(pitch-mappingPrecision);
                if(it!=sounding.end() && it->first<=pitch+mappingPrecision) {
                    if(it->second!=match.cell)pure[it->second].unison=pure[match.cell].unison=true;
                }else sounding.emplace_hint(it,pitch,match.cell);
            }
        }
        auto &light=edo?active[match.degree]:pure[match.cell];
        if(!light.count++)light.color=notePaint(*bars[i],layers.groups[bars[i]->group],look);
        if(std::abs(match.error)>std::abs(light.error))light.error=match.error;
        light.attack=std::max(light.attack,std::exp(-12.*(seconds-bars[i]->start)));
    }
    const int size=layout.size;
    const float band=layout.band,step=layout.step;
    if(edo){
        drawPeriodicTonnetz(dl,font,mesh,layout,active,ink,accent,opacity,look.bloom);
        const auto strip=withAlpha(background,.81f*opacity);
        dl.gradient(box.takeTop(band*1.6f),strip,withAlpha(background,0.f));
        dl.gradient(box.takeBottom(band*1.6f),withAlpha(background,0.f),strip);
    }else{
        const float r=step*.31f,stroke=std::max(.8f,step*.018f);
        // The numerical candidate set stays fixed. Proven ratios may add
        // cells anywhere in the visible plane, including beyond that set.
        for(const auto &[cell,light]:pure){
            const auto neighbor=[&](int k){
                const auto [di,dj]=TonnetzGrid::directions[k];
                return pure.find({cell.i+di,cell.j+dj});
            };
            const auto p=layout.point(cell);
            for(int k=0;k<3;++k){
                const auto a=neighbor(k);
                if(a==pure.end())continue;
                const auto q=layout.point(a->first);
                const bool lit=light.count && a->second.count;
                if(lit && k<2){
                    const auto b=neighbor(k+1);
                    if(b!=pure.end() && b->second.count)
                        dl.triangle(p,q,layout.point(b->first),tint(light.color,.24f));
                }
                dl.line(p,q,lit?tint(mix(light.color,a->second.color,.5f)):tint(ink,.23f),lit?stroke*2:stroke);
            }
        }
        for(const auto &[cell,light]:pure){
            const auto p=layout.point(cell);
            const auto ratio=TonnetzGrid::ratioLabel(cell);
            const bool root=!cell.i && !cell.j;
            const auto color=light.count?light.color:mix(background,ink,.08f);
            if(light.count && look.bloom)dl.circle(p,r*1.44f,tint(color,.16f));
            dl.circle(p,r,tint(color));
            if(root || !light.count)dl.ring(p,r,tint(root?accent:ink,root?1.f:.32f),stroke);
            if(root)dl.ring(p,r+stroke*2.6f,tint(accent),stroke*1.3f);
            if(light.candidate || light.unison) {
                const auto badge=Rect{p.x+r*.48f,p.y-r*1.42f,r,r};
                dl.circle({badge.cx(),badge.cy()},r*.48f,tint(light.unison?accent:ink,.92f));
                dl.textIn(font,badge,light.unison?"=":"?",tint(contrast(light.unison?accent:ink)),
                          std::max(8,int(r*.86f)),Align::Center);
            }
            const int px=std::min(size,int(r*2.8f/std::max(3,int(ratio.size()))));
            const auto text=tint(contrast(color),light.count?1.f:.83f);
            const auto slash=ratio.find('/');
            if(px<10 && slash!=std::string::npos && r>=11){
                const auto label=std::string_view(ratio);
                const int small=std::clamp(int(r*.66f),8,size);
                dl.textIn(font,{p.x-r,p.y-r*.93f,r*2,r*.86f},label.substr(0,slash),text,small,Align::Center);
                dl.hline(p.x-r*.57f,p.x+r*.57f,p.y,text);
                dl.textIn(font,{p.x-r,p.y+r*.07f,r*2,r*.86f},label.substr(slash+1),text,small,Align::Center);
            }else if(px>=8)dl.textIn(font,{p.x-r,p.y-r,r*2,r*2},ratio,text,px,Align::Center);
            if(light.count && step>=28){
                std::string tag;
                if(light.count>1)tag="×"+std::to_string(light.count);
                if(std::abs(light.error)>=.005){
                    char deviation[40];
                    std::snprintf(deviation,sizeof(deviation)," %+.2fc",light.error);
                    tag+=deviation;
                }
                if(!tag.empty())dl.textIn(font,{p.x-step*.5f,p.y+r+stroke,step,step*.26f},tag,tint(ink),
                                         std::min(size,int(step*.19f)),Align::Center);
            }
        }
    }
    auto signedAxis=[](int k){return (k>=0?"+":"")+std::to_string(k);};
    const auto valLabel=[&]()->std::string{
        if(!view.valBasis.empty() && view.valBasis.size()<=32)return " · "+view.valBasis;
        if(view.valMode==TonnetzValMode::Wart && view.valText.size()<=16)return " · "+view.valText;
        if(view.hasValInput())return " · Val";
        if(view.valMode==TonnetzValMode::Patent)return " · Patent";
        return *axes!=TonnetzGrid::patent(edo)?" · Marker":"";
    };
    const auto heading=edo?std::to_string(edo)+" EDO"+valLabel()+
                              "     → "+signedAxis(mesh.a)+"     ↗ "+signedAxis(mesh.b):
                        view.spelling?"Spelling     → 3/2     ↗ 5/4     = Unison":"5-limit JI     → 3/2     ↗ 5/4";
    auto legend=[&](Rect line,const std::string &text){
        if(edo){
            const float width=std::min(line.w,font.measure(text,size)+size*2);
            dl.fill(line.centered(width,1.55f*size),tint(background,.91f));
        }
        dl.textIn(font,line,text,tint(ink,.88f),size,Align::Center);
    };
    if(view.showAxes)legend(box.takeTop(band),heading);
    double reference=scene.score->referenceHz;
    if(auto lane=referenceAutomation(*scene.score))
        reference=automationValueAtBeat(*lane,scene.tempo.beatAt(std::max(0.,seconds)),reference);
    char status[150];
    if(!view.showStats) {
        std::snprintf(status,sizeof(status),"1/1   %.3f Hz",reference*std::exp2(*origin/1200.));
        legend(box.takeBottom(band),status);
        return;
    }
    std::snprintf(status,sizeof(status),"1/1   %.3f Hz     •     %d / %d",reference*std::exp2(*origin/1200.),
                  int(voices.size())-outside-ambiguous-higher-unaligned,int(voices.size()));
    std::string caption=status;
    if(edo)for(int k=0,shown=0;k<edo && shown<3;++k){
        const auto &lit=active[k];
        if(lit.count<2 && std::abs(lit.error)<.005)continue;
        ++shown;
        caption+="     "+mesh.nodes[k].label;
        if(lit.count>1)caption+=" ×"+std::to_string(lit.count);
        if(std::abs(lit.error)>=.005){
            char deviation[32];
            std::snprintf(deviation,sizeof(deviation)," %+.2fc",lit.error);
            caption+=deviation;
        }
    }
    if(byPitch)caption+="     By pitch  "+std::to_string(byPitch);
    if(higher)caption+="     Beyond 5-limit  "+std::to_string(higher);
    if(unaligned)caption+="     Unaligned  "+std::to_string(unaligned);
    if(outside)caption+=(view.spelling?"     Unspelled  ":"     Out of grid  ")+std::to_string(outside);
    if(offscreen)caption+="     Off screen  "+std::to_string(offscreen);
    if(ambiguous)caption+="     Ambiguous  "+std::to_string(ambiguous);
    legend(box.takeBottom(band),caption);
}

void drawScorePreview(gui::DrawList &output, gui::Font &font, gui::Rect screen, const ScorePreviewScene &scene, const ScorePreviewLayers &layers,
                      const ScorePreviewSettings &look, double seconds, gui::Font *titleFont,
                      gui::Vec2 viewPan, double midiOffset, gui::Font *chordFont, ScoreChordCache *chordCache,
                      const ChordAnnotations *annotations) {
    using namespace gui;
    if(screen.empty())return;
    auto &lens=layers.lens;
    auto box=screen;
    if(look.fisheye && look.lensStrength>0){
        if(!lens)lens=std::make_shared<ScorePreviewLens>();
        lens->scene.clear();
        box={0,0,std::max(1.f,std::round(screen.w)),std::max(1.f,std::round(screen.h))};
    }else lens.reset();
    auto &dl=lens?lens->scene:output;
    const double audioSeconds = seconds;
    const double presentationSeconds = std::max(0., audioSeconds + look.intro);
    const double contentSeconds = scene.contentSeconds(midiOffset);
    const double outro = look.outroFadeLength(contentSeconds);
    float midiOpacity = look.introFadeSeconds > 0 ?
        float(std::clamp(presentationSeconds / look.introFadeSeconds, 0., 1.)) : 1.f;
    if (outro > 0)
        midiOpacity = std::min(midiOpacity, float(std::clamp((contentSeconds - audioSeconds) / outro, 0., 1.)));
    // The visual lead-in can show upcoming notes, while no onset crosses the line before the music starts.
    seconds = audioSeconds < 0 ? std::min(audioSeconds, audioSeconds - midiOffset) : audioSeconds - midiOffset;
    const auto noteAlpha = [midiOpacity](Rgba color, float opacity = 1.f) {
        return withAlpha(color, opacity * midiOpacity);
    };
    const auto background = previewColor(look.background, 0xff000000);
    const auto accent = previewColor(look.accent, presets.front().colors[0]);
    constexpr Rgba ink = 0xffecf2ff;
    const bool track = look.style == 1;
    const bool rising = look.style == 2;
    const float unit = std::min(box.w / 960.f, box.h / 540.f);
    const float keys = look.showsKeyboard() ? (track ? box.w : box.h) * float(look.keyboardHeight / 100.) : 0.f;
    const auto plot = track ? box.cutLeft(keys) : rising ? box.cutTop(keys) : box.cutBottom(keys);
    const auto keyboard = track ? box.takeLeft(keys) : rising ? box.takeTop(keys) : box.takeBottom(keys);
    const float strikeFraction = track ? float(look.horizontalStrike / 100.) :
        keys > 0 ? (rising ? 0.f : 1.f) : float(look.verticalStrike / 100.);
    const float spanPixels = track ? plot.w : plot.h;
    const float pixelsPerSecond = spanPixels / float(look.spanSeconds);
    // With an upper or lower keyboard, "now" is fixed at the key edge.
    // An old scroll offset (including one from the track layout) cannot
    // move either the notes or the light strip away from that edge.
    const float timePan = track ? viewPan.x : keys > 0 ? 0.f : viewPan.y;
    const float strike = (track ? plot.x : plot.y) + spanPixels * (strikeFraction + timePan);
    const float direction = track || rising ? 1.f : -1.f;
    const double before = look.spanSeconds * (direction > 0 ? strikeFraction : 1 - strikeFraction);
    const double firstTime = seconds - before - direction * double(timePan) * look.spanSeconds;
    const double lastTime = firstTime + look.spanSeconds;
    const int low = track ? scene.lowKey : std::min(21, scene.lowKey);
    const int high = track ? scene.highKey : std::max(108, scene.highKey);
    const int pitches = high - low + 1;
    const float cell = (track ? plot.h : plot.w) * float(look.pitchZoom) / pitches;
    // The scene uses continuous MIDI pitches. Only keyboard geometry and
    // labels change here, never the note frequencies or soundtrack.
    auto grid=keyboard.empty()?PatternPitchGrid{}:look.previewGrid(*scene.score);
    const auto origin=look.previewOrigin();
    const auto tonic=origin?std::optional{origin->tonic()}:std::nullopt;
    if(!origin && look.keyboardLayout.pattern==KeyPattern::WhiteDegrees && grid.scale.rootCents==-900.)
        grid.scale.rootCents=(12-69)*100.;
    const double root=69.+grid.scale.rootCents/100.;
    const double step=12./grid.edo;
    const auto midiFor=[&](double key){return root+key*step;};
    const auto keyFor=[&](double midi){return int(std::floor((midi-root)/step+.5));};
    auto &rows=layers.keyboardRows;
    if(!keyboard.empty()) {
        const ScaleAppearance appearance;
        const auto notation=look.keyboardLayout.pattern==KeyPattern::WhiteDegrees?PitchNotation::Degree:look.keyboardNotation;
        if(!rows || !rows->matches(grid,appearance,look.keyboardLayout,scene.score->referenceHz,notation,look.flatPitchNames,tonic))
            rows=std::make_shared<KeyboardRows>(*scene.score,grid,appearance,look.keyboardLayout,notation,look.flatPitchNames,tonic);
    }
    const bool pianoView=!keyboard.empty();
    const bool pianoFx=pianoView && look.piano.enabled;
    const float pitchSpan=(track?plot.h:plot.w)*float(look.pitchZoom);
    piano::Keyboard lights(dl,look.piano,keyboard,track,rising,strike,unit,midiOpacity);
    piano::KeySpacing pianoSpacing;
    if(pianoView && grid.edo==12 && look.keyboardLayout.pattern==KeyPattern::Natural)
        pianoSpacing.prepare(*rows,keyFor(low),keyFor(high));
    // C and C# are half a white key apart. Keep a visible gap between
    // adjacent default-width bars after projecting to a physical keyboard.
    const float pitchWidth=pianoSpacing.physical()?pianoSpacing.whiteWidth(pitchSpan)*.5f:
                           cell*float(std::min(1.,step));
    const float thickness = std::max(.8f, pitchWidth * float(look.noteWidth / 100.) * .46f);
    const float shake = look.shake ? 2.5f * unit * std::sin(float(seconds * 13)) : 0.f;
    const double pan=shake+(track?double(viewPan.y)*plot.h:double(viewPan.x)*plot.w);
    const auto project = [&](double midi,double offset) {
        const double f=pianoSpacing.physical()?pianoSpacing.fraction((midi-root)/step):(midi-low+.5)/pitches;
        return float((track?plot.cy():plot.cx())+(track?-pitchSpan:pitchSpan)*(f-.5)+offset);
    };
    const auto pitch=[&](double midi){return project(midi,pan);};

    // The song fixes the initial scale, not the ends of the keyboard.
    // Invert just the viewport, with room for partially visible white keys.
    // Far beyond representable Hz keep only the repeating key geometry.
    const double octavePixels=pianoSpacing.physical()?pitchSpan*(pianoSpacing.fraction(12)-pianoSpacing.fraction(0)):12.*cell;
    const bool distant=pianoView && std::abs(pan)>512.*octavePixels;
    const double keyPan=distant?std::remainder(pan,octavePixels):pan;
    const auto keyPitch=[&](double k){return project(midiFor(k),keyPan);};
    const auto keyAt=[&](double fraction) {
        if(pianoSpacing.physical())return pianoSpacing.keyAtOrBelow(fraction);
        return keyFor(low-.5+fraction*pitches);
    };
    const double middle=.5+(track?keyPan:-keyPan)/pitchSpan;
    const double radiusKeys=.5/look.pitchZoom;
    const int stride=pianoSpacing.physical()?1:std::max(1,int(std::floor(.75/std::max(.00001,cell*step))));
    // Anchor subpixel batches to the tonic, so a pan never regroups keys.
    const auto batch=[&](int key){return stride==1?key:int(std::floor(double(key)/stride))*stride;};
    const int firstKey=pianoView?batch(keyAt(middle-radiusKeys)-2):keyFor(low-.5);
    const int lastKey=pianoView?keyAt(middle+radiusKeys)+2:keyFor(high+.5);
    const auto time = [&](double at, float scale = 1.f) {
        return strike + direction * float(at - seconds) * pixelsPerSecond * scale;
    };
    const auto point = [&](float at, float tone) { return track ? Vec2{at, tone} : Vec2{tone, at}; };
    const auto timeLine = [&](float at, Rgba color, float weight) {
        if (track) dl.vline(at, plot.y, plot.bottom(), color, weight);
        else dl.hline(plot.x, plot.right(), at, color, weight);
    };
    dl.pushClip(box);
    dl.gradient(box, background, darken(background, .38f));
    if (look.backdrop) {
        const auto &tex = look.backdrop;
        const float scale = std::max(box.w / tex->width, box.h / tex->height);
        const auto crop = box.centered(tex->width * scale, tex->height * scale);
        dl.texture(crop, tex);
        dl.fill(box, withAlpha(background, .25f));
    }
    if(look.particles)drawScoreParticles(dl,box,look,presentationSeconds);
    if(look.tonnetz.enabled){
        drawTonnetz(dl,font,box,scene,layers,look,seconds,background,accent,midiOpacity);
    }else{
    dl.pushClip(plot);
    for (int key = firstKey-firstKey%grid.edo; key <= lastKey; key+=grid.edo) {
        if(key<firstKey)continue;
        const float p = keyPitch(key);
        if (track) dl.hline(plot.x, plot.right(), p, withAlpha(ink, .08f));
        else dl.vline(p, plot.y, plot.bottom(), withAlpha(ink, .10f));
    }
    const double tick = look.spanSeconds < .5 ? .05 : look.spanSeconds <= 6 ? .5 :
                        look.spanSeconds <= 48 ? 1. : look.spanSeconds <= 96 ? 2. : 4.;
    for (double at = std::max(0., std::ceil(firstTime / tick) * tick); at < lastTime; at += tick)
        timeLine(time(at), withAlpha(ink, .055f), 1);
    if (look.playhead && !(pianoFx && look.piano.rail)) timeLine(strike, withAlpha(accent, keys > 0 && !track ? .85f : .40f), std::max(1.f, unit));

    constexpr double hitSeconds = .42;
    constexpr double markerAttack = .18, markerRelease = .22;
    const bool hasMarker = look.marker >= 0 && look.marker < int(scorePreviewMarkers.size()) &&
                           look.marker != scorePreviewNoMarker;
    const bool triggerEnabled = look.ripple != scorePreviewNoHitEffect;
    struct Hit { float center; Rgba color; std::size_t note; double age, duration; float drop, scale; bool active; };
    std::vector<Hit> hits;
    std::unordered_map<int,int> lit;
    const float depth = layers.frontToBack.size() > 1 ? float(look.depth / 100.) : 0.f;
    const double reach = 1. / (1. - .9 * depth);
    const double firstNoteTime = std::min(firstTime, seconds + (firstTime - seconds) * reach);
    const double hitTail = std::max(hasMarker?markerRelease:0.,pianoFx?lights.tail():0.);
    const double firstHitTime = std::min(firstNoteTime, seconds - hitTail);
    const double lastNoteTime = std::max(lastTime, seconds + (lastTime - seconds) * reach);
    const float pitchCenter = track ? plot.cy() + viewPan.y * plot.h : plot.cx() + viewPan.x * plot.w;
    const auto drawNote = [&](std::size_t i, const ScorePreviewLayers::Style &style, float timeScale, float pitchScale) {
        const auto &note = scene.notes[i];
        const auto color = notePaint(note,style,look);
        const double age = seconds - note.start;
        const double duration = note.end - note.start;
        const bool active = age >= 0 && age < duration;
        const bool past = age >= duration;
        float drop = 0.f;
        if (look.noteSink && age >= 0 && age < duration + .18) {
            const double press = -std::expm1(-std::min(age, duration) / .045);
            const double release = std::clamp((age - duration) / .18, 0., 1.);
            drop = float(press * (1. - release) * (1. - release)) * 9.f * unit * pitchScale;
        }
        float center = keyboard.empty() ? std::lerp(pitchCenter, pitch(note.midi), pitchScale) : pitch(note.midi);
        if(rising)drop=-drop;
        if (track) {
            // Keep the press animation inside a narrow EDO key.
            if(!keyboard.empty()){
                const auto key=keyFor(note.midi);
                drop=std::min(drop,std::max(0.f,pitch(midiFor(key-.5))-center)*.4f);
            }
            center+=drop;
        }
        if(pianoFx && age>=0)
            lights.strike(keyFor(note.midi),center,color,note.source?note.source->velocity:.75,age,duration,std::uint32_t(i));
        if (active || (age >= 0 && ((triggerEnabled && age < hitSeconds) ||
                                   (hasMarker && age < duration + markerRelease))))
            hits.push_back({center, color, i, age, duration, drop, pitchScale, active});
        if (note.end <= firstNoteTime) return;
        const float onset = time(std::max(firstNoteTime, note.start), timeScale);
        const float release = time(std::min(lastNoteTime, note.end), timeScale);
        const float start = std::min(onset, release) + (track ? 0.f : drop);
        const float length = std::max(1.f, std::abs(release - onset));
        const float grow = look.animation == 1 && !past ?
            1.f + .37f * float(std::exp(-5. * std::abs(seconds - note.start))) : 1.f;
        const float width = std::max(.65f, thickness * grow * pitchScale);
        const float radius = look.rounded ? std::min(width, length) * .5f : 0.f;
        const Rect bar = track ? Rect{start, center - width * .5f, length, width} :
            Rect{center - width * .5f, start, width, length};
        const bool dim = past && look.dimPlayedNotes;
        const auto faceColor = active && look.highlightPlayingNotes ? lighten(color, .47f) : color;
        const auto barColor = noteAlpha(faceColor, dim ? .45f : .90f);
        if(pianoFx && !dim && (look.piano.highlights || look.bloom)) {
            const auto tint=look.bloom && look.bloomColor ? scorePreviewBloomColors[look.bloomColor].second : color;
            lights.noteGlow(bar,radius,tint,active,look.bloom);
        } else if (look.bloom && !dim) {
            const auto glow = look.bloomColor ? scorePreviewBloomColors[look.bloomColor].second : color;
            dl.roundFill(bar.grow(std::max(1.f, 4 * unit)), look.rounded ? radius + 2 * unit : 0.f, noteAlpha(glow, .12f));
            dl.roundFill(bar.grow(std::max(.5f, 2 * unit)), look.rounded ? radius + unit : 0.f, noteAlpha(glow, .17f));
        }
        const auto at = [&](float x, float y) { return point(start + x, center + y * width); };
        const auto band = [&](float x, float y, float w, float h) {
            return track ? Rect{start + x, center + y * width, w, h * width} :
                           Rect{center + y * width, start + x, h * width, w};
        };
        const float lineWeight = std::max(.7f, width * .22f);
        const float amount = float(look.noteRelief * .01);
        const piano::NoteRelief relief(dl,barColor,amount,unit,track);
        const bool showStart = note.start >= firstNoteTime;
        const bool showEnd = note.end <= lastNoteTime;
        const auto finishBody = [&](Rect area,float r) {
            relief.face(area,r,0,direction>0?showStart:showEnd,direction>0?showEnd:showStart);
        };
        const auto block = [&](Rect area,float r=0.f) {
            dl.roundFill(area,r,barColor);
            relief.face(area,r);
        };
        const auto line = [&](Vec2 a,Vec2 b,float weight) {
            dl.line(a,b,barColor,weight);
            relief.line(a,b,weight);
        };
        const auto drawRepeated = [&](float spacing, auto draw) {
            const int count = std::clamp(int(std::ceil(length / spacing)), 1, 36);
            const float stride = length / float(count);
            for (int i = 0; i < count; ++i) draw(float(i) * stride, stride);
        };
        switch (look.line) {
        case 1: {
            const auto head = noteAlpha(lighten(faceColor, .30f), dim ? .45f : .90f);
            const auto tail = noteAlpha(darken(faceColor, .24f), dim ? .45f : .90f);
            if (!track) {
                dl.roundGradient(bar, radius, rising ? head : tail, rising ? tail : head);
                finishBody(bar,radius);
                break;
            }
            const int segments = std::clamp(int(std::ceil(length / std::max(2.f, 6.f * unit))), 1, 28);
            // Use a shared pixel boundary for adjoining slices. Drawing
            // fractional rectangles separately double-blends their edges
            // with the background, making a comb of travelling dark lines.
            float from = bar.x - 1.f;
            for (int part = 0; part < segments; ++part) {
                const float to = part + 1 == segments ? bar.right() + 1.f :
                    start + length * float(part + 1) / float(segments);
                const auto tint = mix(head, tail, (float(part) + .5f) / float(segments));
                dl.pushClip({from, bar.y - 1.f, to - from, bar.h + 2.f});
                dl.roundFill(bar, radius, tint);
                dl.popClip();
                from = to;
            }
            finishBody(bar,radius);
            break;
        }
        case 2: {
            const float weight=std::min(width,std::max(.8f,1.4f*unit));
            dl.roundStroke(bar,radius,barColor,weight);
            relief.face(bar,radius,weight);
            break;
        }
        case 3: {
            const float stride = std::max({2.f, 3.4f * unit, length / 72.f});
            const float anchor = std::min(time(note.start, timeScale), time(note.end, timeScale)) + (track ? 0.f : drop);
            auto segment = std::int64_t(std::floor((start - anchor) / stride));
            const auto edgeNoise = [&](std::int64_t part, std::uint32_t salt) {
                auto bits = std::uint32_t(part) * 0x9e3779b9u + std::uint32_t(i) * 0x85ebca6bu + salt;
                bits = (bits ^ (bits >> 16)) * 0x7feb352du;
                return .29f + .33f * float((bits >> 16) & 255u) / 255.f;
            };
            for (float from = start; from < start + length; ++segment) {
                const float to = std::min(start + length, std::max(from + .5f, anchor + float(segment + 1) * stride));
                const auto a = point(from, center - width * edgeNoise(segment, 11));
                const auto b = point(to, center - width * edgeNoise(segment + 1, 11));
                const auto c = point(to, center + width * edgeNoise(segment + 1, 71));
                const auto d = point(from, center + width * edgeNoise(segment, 71));
                dl.triangle(a, b, c, barColor);
                dl.triangle(a, c, d, barColor);
                relief.ribbon(a,b,c,d);
                from = to;
            }
            break;
        }
        case 4: // Dashed line
            drawRepeated(std::max(9 * unit, 3 * width), [&](float x, float stride) {
                block(band(x, -.35f, stride * .68f, .7f),radius * .6f);
            });
            break;
        case 5: // Dotted line
            drawRepeated(std::max(5 * unit, 1.65f * width), [&](float x, float stride) {
                const auto p=at(x+stride*.5f,0);
                const float r=std::min(stride*.4f,width*.36f);
                dl.circle(p,r,barColor);
                relief.dot(p,r);
            });
            break;
        case 6: // Double rail
            for(float y:{-.5f,.27f}) {
                const auto rail=band(0,y,length,.23f);
                dl.fill(rail,barColor);
                finishBody(rail,0.f);
            }
            break;
        case 7: // Capsule
            block(bar,std::min(width,length)*.5f);
            break;
        case 8: { // Tapered line, growing toward the note end
            const float front = track || rising ? 0.f : length;
            const float back = length - front;
            const auto a = at(front, 0), b = at(back, -.5f), c = at(back, .5f);
            dl.triangle(a, b, c, barColor);
            relief.ribbon(a,b,c,a);
            break;
        }
        case 9: // Chevrons
            drawRepeated(std::max(7 * unit, 2.2f * width), [&](float x, float stride) {
                const float a = x + stride * (track || rising ? .16f : .84f);
                const float b = x + stride * (track || rising ? .84f : .16f);
                line(at(a, -.42f), at(b, 0), lineWeight);
                line(at(b, 0), at(a, .42f), lineWeight);
            });
            break;
        case 10: { // Stair step
            const float step = length / 3;
            line(at(0, .35f), at(step, .35f), lineWeight);
            line(at(step, .35f), at(step, 0), lineWeight);
            line(at(step, 0), at(2 * step, 0), lineWeight);
            line(at(2 * step, 0), at(2 * step, -.35f), lineWeight);
            line(at(2 * step, -.35f), at(length, -.35f), lineWeight);
            break;
        }
        case 11: // Wave ribbon
            drawRepeated(std::max(12 * unit, 4 * width), [&](float x, float stride) {
                auto previous = at(x, 0);
                for (int i = 1; i <= 8; ++i) {
                    const float t = float(i) / 8;
                    const auto next = at(x + stride * t, .35f * std::sin(6.2831853f * t));
                    line(previous, next, std::max(.85f, width * .44f));
                    previous = next;
                }
            });
            break;
        case 12: // Center stripe
            dl.roundFill(bar, radius, noteAlpha(darken(faceColor, .32f), dim ? .45f : .90f));
            dl.fill(band(0, -.15f, length, .30f), noteAlpha(lighten(faceColor, .3f), dim ? .45f : .90f));
            finishBody(bar,radius);
            break;
        case 13: { // End caps
            const float cap = std::min(length * .35f, std::max(1.f, width * .28f));
            block(band(0, -.10f, length, .20f));
            block(band(0, -.5f, cap, 1));
            block(band(length - cap, -.5f, cap, 1));
            break;
        }
        case 14: // Pulse train
            block(band(0, -.10f, length, .20f));
            drawRepeated(std::max(8 * unit, 2.5f * width), [&](float x, float stride) {
                block(band(x + stride * .18f, -.48f, stride * .34f, .96f));
            });
            break;
        case 15: // Hatched line
            drawRepeated(std::max(4 * unit, 1.35f * width), [&](float x, float stride) {
                line(at(x + stride * .12f, .46f), at(x + stride * .76f, -.46f), lineWeight);
            });
            break;
        default:
            if(pianoFx && look.piano.highlights) {
                // Blend out the flat glint as the bevel takes its place.
                const auto head=noteAlpha(lighten(faceColor,.18f),dim?.45f:1.f);
                const auto edge=noteAlpha(lighten(faceColor,.8f),(dim?.10f:.36f)*(1.f-amount));
                if(radius>0) {
                    dl.roundGradient(bar,radius,rising || track?head:barColor,rising || track?barColor:head);
                    dl.roundStroke(bar,radius,edge,std::max(.7f,.8f*unit));
                } else {
                    dl.gradient(bar,rising || track?head:barColor,rising || track?barColor:head);
                    const float bevel=std::min(std::max(.6f,unit*.8f),width*.20f);
                    if(width>=5.f)dl.fill(track?bar.takeTop(bevel):bar.takeLeft(bevel),edge);
                    if(length>bevel*2)dl.fill(track?bar.takeLeft(bevel):rising?bar.takeTop(bevel):bar.takeBottom(bevel),edge);
                }
            } else dl.roundFill(bar, radius, barColor);
            finishBody(bar,radius);
            break;
        }
        if (!active) return;
        if(pianoView && !distant) {
            const int key=keyFor(note.midi);
            const auto [it,added]=lit.try_emplace(batch(key),key);
            if(!added)it->second=std::min(it->second,key);
        }
    };
    if (midiOpacity > 0 && depth > 0) {
        // Each group is already chronological. Paint from back to front without sorting notes per frame.
        for (auto layer = layers.frontToBack.rbegin(); layer != layers.frontToBack.rend(); ++layer) {
            const auto &style = layers.groups[*layer];
            const float distance = depth * style.distance / layers.farthestDistance;
            const float timeScale = 1.f - .90f * distance, pitchScale = 1.f - .56f * distance;
            // Include the glow, note sink and subpixel edges. Keep active notes for keyboard hits even when panned.
            const double margin = (14.f * unit + 3.f) / (pixelsPerSecond * timeScale);
            const double groupFirst = std::max(firstNoteTime, seconds + std::min(0., (firstTime - seconds) / timeScale) - margin);
            const double groupLast = std::min(lastNoteTime, seconds + std::max(0., (lastTime - seconds) / timeScale) + margin);
            const double groupFirstHit = std::min(groupFirst, seconds - hitTail);
            const auto &group = scene.groupNotes[*layer];
            auto it = std::ranges::upper_bound(group, groupFirstHit, {}, &ScorePreviewScene::GroupNote::maxEnd);
            for (; it != group.end(); ++it) {
                const auto &note = scene.notes[it->index];
                if (note.start >= groupLast) break;
                if (note.end > groupFirstHit) drawNote(it->index, style, timeScale, pitchScale);
            }
        }
    } else if (midiOpacity > 0) {
        // Flat notes and overlapping keys keep their original chronological paint order.
        const auto first = std::ranges::upper_bound(scene.maxEnds, firstHitTime);
        for (std::size_t i = std::size_t(first - scene.maxEnds.begin()); i < scene.notes.size(); ++i) {
            const auto &note = scene.notes[i];
            if (note.start >= lastNoteTime) break;
            const auto &style = layers.groups[note.group];
            if (note.end > firstHitTime && style.color) drawNote(i, style, 1.f, 1.f);
        }
    }
    if(pianoFx) {
        lights.particles(plot);
        // Vignetting belongs to the background, never the white key bed.
        lights.vignette(box);
    }
    dl.popClip();

    if (!keyboard.empty()) {
        const auto &style = look.keys;
        const auto keyRect = [&](float a,float b,float fraction) {return lights.face(a,b,fraction);};
        dl.pushClip(keyboard);
        dl.fill(keyboard,style.white);
        const auto grey=mix(style.white,style.black,pianoFx?.18f:.31f);
        // Unlabelled faces repeat. Avoid caching new row descriptors for
        // each octave crossed, and never construct an infinite frequency.
        const auto rowAt=[&](int index) -> const PitchRowDescriptor & {
            if(!look.showKeyNames || distant || std::abs(index)>900*grid.edo)
                index=(index%grid.edo+grid.edo)%grid.edo;
            return rows->row(index);
        };
        // White keys span the full front edge. Paint the short keys over
        // their neighbours only on a conventional twelve-tone piano.
        const int passes=pianoSpacing.physical()?2:1;
        for(int layer=0;layer<passes;++layer)for(int key=firstKey;key<=lastKey;key+=stride){
            float a,b;
            if(pianoSpacing.physical()) {
                const bool shortKey=rowAt(key).face==KeyFace::Black;
                if(shortKey!=(layer==1))continue;
                const float half=pianoSpacing.whiteWidth(pitchSpan)*(shortKey?.278f:.5f);
                const float x=keyPitch(key);
                a=x-half;b=x+half;
                if(half>=1.f) {
                    a=std::round(a);
                    b=shortKey?a+std::round(2*half):std::round(b);
                }
            } else {
                a=keyPitch(key-.5);b=keyPitch(key+stride-.5);
            }
            if(keyRect(a,b,1.f).intersect(keyboard).empty())continue;
            const auto hit=lit.find(key);
            const bool active=hit!=lit.end();
            const int index=active?hit->second:key;
            const auto &row=rowAt(index);
            if(row.background)dl.fill(keyRect(a,b,1.f),0xff000000u|*row.background);
            if(row.greyShoulder){
                const auto &s=*row.greyShoulder;
                lights.shoulder(keyRect(a,b,s.width),s.color?0xff000000u|*s.color:grey);
            }
            const auto face=keyRect(a,b,row.width);
            const bool black=row.face==KeyFace::Black;
            auto idle=black?style.black:row.face==KeyFace::Grey?grey:style.white;
            if(row.faceColor)idle=0xff000000u|*row.faceColor;
            Rgba layerColor=0;
            if(row.groupShade>=0 && !row.faceColor) {
                const auto shade=0xff000000u|std::uint32_t(row.groupShade)*0x010101u;
                if(pianoFx && row.face==KeyFace::White)layerColor=shade;
                else idle=shade;
            }
            const auto color=active?mix(idle,black?style.blackDown:style.whiteDown,midiOpacity):idle;
            const float keySize=std::abs(a-b);
            const auto pressure=distant?piano::Press{}:lights.press(index);
            auto keyColor=color;
            if(pianoFx && (keySize>=1.f || layerColor))
                keyColor=lights.key(face,look.piano.light>0?idle:color,black,pressure,layerColor,pianoSpacing.physical() && black);
            else dl.fill(face,color);
            if(pianoSpacing.physical()) {
                if(!black)lights.divide(std::max(a,b),keySize,0xff778295);
            } else if(keySize>=1.8f || row.periodBoundary) {
                const auto edge=row.periodBoundary || row.groupBoundary?style.edge:withAlpha(style.edge,.72f);
                lights.divide(std::max(a,b),keySize,edge);
            }
            if(look.showKeyNames && row.index==index && !distant && face.h>=11 && face.w>=8){
                auto textArea=face;
                if(pianoSpacing.physical() && !black) {
                    // The upper part of a white key is shared with its black neighbours.
                    const auto overlap=[&](int k){
                        const auto &nearby=rowAt(k);
                        return nearby.face==KeyFace::Black?nearby.width:0.f;
                    };
                    const auto covered=std::max(overlap(key-1),overlap(key+1))*(track?keyboard.w:keyboard.h);
                    textArea=track?face.cutRight(covered):rising?face.cutBottom(covered):face.cutTop(covered);
                    if(textArea.h<11 || textArea.w<8)continue;
                }
                int size=std::clamp(int(std::min(textArea.h-2,13.f*unit)),9,22);
                auto label=displayPitch(font,row,row.name);
                const float room=textArea.w-2.f;
                // Compact a narrow vertical key by omitting only a known
                // octave suffix. Never cut off an accidental or an arrow.
                if(!track && row.spelling.nominal && row.name==row.spelling.name &&
                   font.measure("C#4",size)>room) {
                    const auto octave=std::to_string(row.spelling.period);
                    if(label.size()>octave.size() && label.ends_with(octave))label.resize(label.size()-octave.size());
                }
                if(const float width=font.measure(label,size);width>room && size>9)
                    size=std::max(9,int(size*room/width));
                const auto textColor=299*red(keyColor)+587*green(keyColor)+114*blue(keyColor)>=128000?0xff171922u:0xfff7f7f7u;
                if(font.measure(label,size)<=room)
                    dl.textIn(font,textArea.shrink(1,0),label,textColor,size,Align::Center);
            }
        }
        if(pianoFx)lights.front();
        dl.popClip();
        if(pianoFx)lights.seam(look.playhead,accent);
    }

    dl.pushClip(box);
    for (const auto &hit : hits) {
        auto center = point(strike, hit.center);
        if (!track) center.y += hit.drop;
        const auto light = lighten(hit.color, .42f);
        const float rad = std::max(2.f, std::clamp(thickness * .62f * hit.scale, 3 * unit * hit.scale, 7 * unit * hit.scale));
        if (triggerEnabled && hit.age < hitSeconds) {
            const float f = float(hit.age / hitSeconds);
            const float tail = 1 - f, reach = rad * (1 + 4 * f), stroke = std::max(1.f, unit);
            const auto ink = noteAlpha(light, tail * .8f);
            const auto xy = [&](float x, float y) { return Vec2{center.x + x, center.y + y}; };
            const auto axes = [&](float time, float pitch) { return track ? xy(time, pitch) : xy(pitch, time); };
            constexpr float turn = 6.2831853f;
            const auto polar = [&](float angle, float distance) { return xy(std::cos(angle) * distance, std::sin(angle) * distance); };
            // Seed each onset so a particle keeps its trajectory when seeking or exporting.
            const auto random = [&](std::uint32_t piece, std::uint32_t stream) {
                auto bits = std::uint32_t(hit.note) * 0x9e3779b9u + piece * 0x85ebca6bu + stream;
                bits = (bits ^ (bits >> 16)) * 0x7feb352du;
                bits = (bits ^ (bits >> 15)) * 0x846ca68bu;
                return float((bits ^ (bits >> 16)) & 65535u) / 65536.f;
            };
            switch (look.ripple) {
            case 0: // Ring
                dl.ring(center, rad * (1 + f * 3), noteAlpha(light, tail * .62f), stroke);
                break;
            case 1: // Glow
                dl.circle(center, rad * (1 + f * 2), noteAlpha(light, tail * .32f));
                break;
            case 3: // Double wave
                dl.ring(center, reach, ink, stroke);
                dl.ring(center, reach * .58f, noteAlpha(light, tail * .42f), stroke);
                break;
            case 4: // Starburst
                for (int i = 0; i < 8; ++i) {
                    const float a = turn * (random(0, 21) + (float(i) + .72f * (random(i, 22) - .5f)) / 8);
                    dl.line(polar(a, reach * .52f), polar(a, reach * (i % 2 ? .83f : 1.16f)), ink, stroke);
                }
                break;
            case 5: // Square pulse
                dl.stroke({center.x - reach, center.y - reach, 2 * reach, 2 * reach}, ink, stroke);
                break;
            case 6: // Cross flash
                dl.line(xy(-reach, 0), xy(reach, 0), ink, stroke * 1.7f);
                dl.line(xy(0, -reach), xy(0, reach), ink, stroke * 1.7f);
                dl.circle(center, rad * (.4f + tail), noteAlpha(0xffffffff, tail * tail));
                break;
            case 7: { // Light beam
                const auto a = axes(-reach * .25f, 0), b = axes(reach * 2.7f, 0);
                dl.line(a, b, noteAlpha(light, tail * .24f), rad * 1.7f);
                dl.line(a, b, ink, stroke);
                break;
            }
            case scorePreviewConfetti:
                for (std::uint32_t piece = 0; piece < 10; ++piece) {
                    const float angle = turn * random(piece, 1);
                    const float spread = rad * (.9f + f * (3.f + 5.f * random(piece, 2)));
                    auto p = polar(angle, spread);
                    p.y += rad * 5.f * f * f;
                    const float flutter = 1.f + .10f * std::sin(turn * (2.5f * f + random(piece, 10)));
                    const float size = std::max(.8f, rad * (.24f + .30f * random(piece, 3))) * (.7f + .3f * tail) * flutter;
                    const float rotation = turn * (random(piece, 4) + f * (random(piece, 5) - .5f) * 2.f);
                    const float edge = size * (.18f + .42f * std::abs(std::cos(turn * (random(piece, 6) + f))));
                    const Vec2 u{size * std::cos(rotation), size * std::sin(rotation)};
                    const Vec2 v{-edge * std::sin(rotation), edge * std::cos(rotation)};
                    const auto a = Vec2{p.x - u.x - v.x, p.y - u.y - v.y};
                    const auto b = Vec2{p.x + u.x - v.x, p.y + u.y - v.y};
                    const auto c = Vec2{p.x + u.x + v.x, p.y + u.y + v.y};
                    const auto d = Vec2{p.x - u.x + v.x, p.y - u.y + v.y};
                    const auto varied = hsv(random(piece, 7), .65f, 1.f);
                    const auto tint = noteAlpha(piece < 7 ? mix(hit.color, varied, random(piece, 8) * .17f) : varied,
                                                tail * (.65f + .35f * random(piece, 9)));
                    dl.triangle(a, b, c, tint);
                    dl.triangle(a, c, d, tint);
                }
                break;
            case 9: { // Orbit
                const float phase = random(0, 31) + f;
                dl.arc(center, reach, turn * phase, turn * (phase + .68f), ink, stroke);
                for (int i = 0; i < 3; ++i)
                    dl.circle(polar(turn * (phase + (float(i) + .4f * random(i, 32)) / 3), reach),
                              std::max(stroke, rad * .32f), ink);
                break;
            }
            case 10: // Petals
                for (int i = 0; i < 5; ++i)
                    dl.circle(polar(turn * (random(0, 41) + (float(i) + .5f * random(i, 42)) / 5 + .12f * f),
                                    reach * .75f), reach * .32f,
                              noteAlpha(light, tail * .40f));
                break;
            case 11: // Comet
                for (int i = 0; i < 5; ++i) {
                    const float t = std::max(0.f, f - .10f * float(i));
                    dl.circle(axes(rad * 10 * t, -rad * 4 * t * t), std::max(.65f, rad * (.58f - .10f * float(i))),
                              noteAlpha(light, tail * (1 - .17f * float(i))));
                }
                break;
            case 12: // Scan brackets
                for (const float side : {-1.f, 1.f}) {
                    const float x = side * reach, y = reach * .54f, tip = side * reach * .68f;
                    dl.line(axes(x, -y), axes(x, y), ink, stroke);
                    dl.line(axes(x, -y), axes(tip, -y), ink, stroke);
                    dl.line(axes(x, y), axes(tip, y), ink, stroke);
                }
                break;
            case scorePreviewHitParticles:
                for (int ray = 0; ray < 6; ++ray) {
                    const float angle = turn * (random(0, 51) + (float(ray) + .82f * random(ray, 52)) / 6);
                    const float distance = rad * (1.f + f * (3.f + ray % 3));
                    const Vec2 p{center.x + std::cos(angle) * distance, center.y + std::sin(angle) * distance};
                    dl.circle(p, std::max(.7f, rad * .30f * (1 - f)), noteAlpha(light, 1 - f));
                }
                break;
            }
        }
    }
    // Keep sustained markers above all onset effects, including effects from other notes.
    for (const auto &hit : hits) {
        const bool showMarker = hasMarker && hit.age < hit.duration + markerRelease;
        if (!hit.active && !showMarker) continue;
        auto center = point(strike, hit.center);
        if (!track) center.y += hit.drop;
        const auto light = lighten(hit.color, .28f);
        const float rad = std::max(9.f, unit * 13.5f);
        if (showMarker) {
            const double attackDuration = std::min(markerAttack, hit.duration);
            const float t = attackDuration > 0 ? float(std::clamp(hit.age / attackDuration, 0., 1.)) : 1.f;
            const float remaining = 1 - t;
            const float release = std::clamp(float((hit.age - hit.duration) / markerRelease), 0.f, 1.f);
            const float scale = (.12f + .88f * (1 - remaining * remaining * remaining)) *
                                (1 - release * release);
            const float r = rad * hit.scale * scale;
            const auto color = noteAlpha(light);
            const auto at = [&](float x, float y) { return Vec2{center.x + x * r, center.y + y * r}; };
            const auto triangle = [&](Vec2 a, Vec2 b, Vec2 c) { dl.triangle(a, b, c, color); };
            const auto stroke = [&](Vec2 a, Vec2 b, float width) { dl.line(a, b, color, r * width); };
            const auto polygon = [&](std::initializer_list<Vec2> points) {
                for (auto p = points.begin() + 1; p + 1 != points.end(); ++p)
                    triangle(*points.begin(), *p, *(p + 1));
            };
            const auto dot = [&](float x, float y, float size) { dl.circle(at(x, y), size * r, color); };
            constexpr float pi = 3.14159265f;
            switch (look.marker) {
            case 0:
                triangle(at(-1,.06f), at(0,-1), at(1,.06f));
                triangle(at(-1,-.06f), at(0,1), at(1,-.06f));
                break;
            case 1:
                dot(-.43f, -.30f, .57f);
                dot(.43f, -.30f, .57f);
                triangle(at(-.93f, -.02f), at(.93f, -.02f), at(0, 1));
                break;
            case 3: dot(0, 0, .91f); break;
            case 4: dl.fill({center.x - .74f*r, center.y - .74f*r, 1.48f*r, 1.48f*r}, color); break;
            case 5: triangle(at(0,-1), at(.94f,.79f), at(-.94f,.79f)); break;
            case 6:
            case 9: {
                const int count = look.marker == 6 ? 10 : 6;
                const auto vertex = [&](int i) {
                    const float angle = 2*pi*float(i)/float(count) - pi/2;
                    const float size = count == 10 && i % 2 ? .44f : 1.f;
                    return at(size*std::cos(angle), size*std::sin(angle));
                };
                for (int i=0; i<count; ++i) triangle(center, vertex(i), vertex(i+1));
                break;
            }
            case 7:
                stroke(at(-.77f,0), at(.77f,0), .4f);
                stroke(at(0,-.77f), at(0,.77f), .4f);
                break;
            case 8:
                stroke(at(-.65f,-.65f), at(.65f,.65f), .4f);
                stroke(at(-.65f,.65f), at(.65f,-.65f), .4f);
                break;
            case 10: dl.arc(at(.11f,0), .72f*r, .26f*pi, 1.74f*pi, color, .43f*r); break;
            case 11:
                stroke(at(-.8f,0), at(.38f,0), .48f);
                triangle(at(.94f,0), at(.10f,-.68f), at(.10f,.68f));
                break;
            case 12:
                triangle(at(.26f,-1), at(-.78f,.17f), at(.65f,.17f));
                triangle(at(-.13f,1), at(.76f,-.19f), at(-.42f,-.19f));
                break;
            case 13:
                polygon({at(.79f,-.86f), at(.78f,.08f), at(.12f,.76f), at(-.55f,.74f),
                         at(-.77f,.19f), at(-.5f,-.38f)});
                break;
            case 14:
                dot(0,.27f,.65f);
                triangle(at(0,-.98f), at(.59f,.03f), at(-.59f,.03f));
                break;
            case 15:
                dot(-.36f,.63f,.38f);
                stroke(at(-.04f,.53f), at(-.04f,-.9f), .22f);
                stroke(at(-.04f,-.88f), at(.61f,-.46f), .24f);
                break;
            case 16:
                polygon({at(-.82f,-.79f), at(.82f,-.79f), at(.71f,.30f), at(0,.95f), at(-.71f,.30f)});
                break;
            case 17:
                triangle(at(-.75f,-.84f), at(.75f,-.84f), at(0,.12f));
                triangle(at(-.75f,.84f), at(.75f,.84f), at(0,-.12f));
                break;
            case 18:
                dl.ring(at(-.48f,0), .44f*r, color, .23f*r);
                dl.ring(at(.48f,0), .44f*r, color, .23f*r);
                break;
            }
        }
        if (!hit.active || look.pitchLabels == NoPitchLabels) continue;
        const auto &note = scene.notes[hit.note];
        const bool tunedKeys=!keyboard.empty() && layers.keyboardRows;
        const int key=tunedKeys?keyFor(note.midi):int(std::floor(note.midi+.5-1e-10));
        const double cents=(note.midi-(tunedKeys?midiFor(key):key))*100.;
        const bool microtone = std::abs(cents) >= .01;
        if (microtone || look.pitchLabels == AllPitchLabels) {
            std::string label;
            if(tunedKeys){
                const auto &row=layers.keyboardRows->row(key);
                label=displayPitch(font,row,row.name);
            }else{
                const int pc=(key%12+12)%12;
                label=std::string(pitchClassName(pc,look.flatPitchNames))+std::to_string((key-pc)/12-1);
            }
            if(microtone){
                char suffix[40];
                std::snprintf(suffix,sizeof(suffix)," %+.2f cent",cents);
                label+=suffix;
            }
            const int size = std::max(8, int(13 * unit));
            const float w = font.measure(label, size) + 8 * unit;
            const Rect area = track ? Rect{center.x + rad + 3 * unit, center.y - size * 1.6f, w, float(size + 4)} :
                Rect{center.x - w * .5f, center.y - size * 1.6f - rad, w, float(size + 4)};
            dl.fill(area,noteAlpha(background,.92f));
            dl.textIn(font, area, label, noteAlpha(light), size, Align::Center);
        }
    }
    dl.popClip();
    }
    dl.popClip();
    if(lens)lens->composite(output,screen,look);
    output.pushClip(screen);
    if (look.transition) {
        const float fade = float(std::min(presentationSeconds / fadeIn, (contentSeconds - audioSeconds) / fadeOut));
        output.fill(screen, withAlpha(background, 1 - std::clamp(fade, 0.f, 1.f)));
    }
    const auto overlay = (lens?screen:plot).shrink(std::max(7.f, 20 * unit));
    const auto bottomPosition = [](int position) { return position == 2 || position == 3 || position == 5; };
    const auto overlayAlign = [](int position) {
        if (position == 4 || position == 5) return Align::Center;
        return position == 1 || position == 3 || position == 7 ? Align::Right : Align::Left;
    };
    const auto overlayArea = [&](int position, float height) {
        if (position >= 6) return overlay.centered(overlay.w, height);
        return bottomPosition(position) ? overlay.takeBottom(height) : overlay.takeTop(height);
    };
    if (look.showTitle && !look.title.empty()) {
        float opacity = 1;
        const bool bottom = bottomPosition(look.titlePosition);
        const int size = std::clamp(int(look.titleSize * unit), 9, 165);
        const float inset = std::max(7.f, 20 * unit);
        const float height = float(size) * 1.28f;
        auto titleArea = overlayArea(look.titlePosition, height);
        if (look.titleAnimation != 0 && look.titleAnimationSeconds > 0)
            opacity = std::clamp(float(presentationSeconds / look.titleAnimationSeconds), 0.f, 1.f);
        if (look.titleAnimation == 2) {
            // Cubic ease-out moves quickly off the edge, then settles as opacity reaches 100%.
            const float distanceLeft = 1.f - opacity;
            titleArea.y += (bottom ? 1 : -1) * (height + inset) * distanceLeft * distanceLeft * distanceLeft;
        }
        const auto color = previewColor(look.titleColor, ink);
        auto &face = titleFont ? *titleFont : font;
        const auto align = overlayAlign(look.titlePosition);
        auto shadow = titleArea;
        shadow.y += std::max(1.f, unit);
        output.textIn(face, shadow, look.title, withAlpha(0xff000000, opacity * .85f), size, align);
        output.textIn(face, titleArea, look.title, withAlpha(color, opacity), size, align);
    }
    if (look.showChords && audioSeconds >= 0) {
        ScoreChordCache scratch;
        const bool pitchCollection = look.chordMode == PitchCollectionMode;
        const auto chord = pitchCollection ? pitchCollectionAt(scene,layers,look,seconds) :
            look.chordMode == MicrotonalChordMode ?
                microScoreChordAt(scene,layers,look,seconds,chordCache ? *chordCache : scratch,
                                  annotations ? *annotations : scene.score->chordAnnotations) :
                scoreChordAt(scene,layers,look,seconds);
        const int size = std::clamp(int(look.chordSize * unit), 9, 165);
        const int small = std::max(8, size * 3 / 5);
        const int alternateSize = std::max(8, size * 7 / 10);
        const float line = float(size) * 1.28f;
        const auto align = overlayAlign(look.chordPosition);
        const float subline = float(small) * 1.3f;
        const float alternateLine = chord.alternatives.empty() ? 0.f : float(alternateSize) * 1.22f;
        // const float infoHeight = pitchCollection ? (chord.tuning.empty() ? 0.f : subline) : subline * 2;
        const float infoHeight = pitchCollection ? 0.f : subline;
        auto area = overlayArea(look.chordPosition, line + alternateLine + infoHeight);
        if (look.showTitle && !look.title.empty() && look.titlePosition == look.chordPosition) {
            const float titleHeight = float(std::clamp(int(look.titleSize * unit), 9, 165)) * 1.28f;
            const float gap = 4 * unit;
            if (alternateLine > 0 && look.chordPosition >= 6) area.y = overlay.cy() + titleHeight * .5f + gap;
            else area.y += (bottomPosition(look.chordPosition) ? -1 : 1) * (titleHeight + gap);
        }
        auto &face = chordFont ? *chordFont : font;
        const auto color = previewColor(look.chordColor, ink);
        const auto symbolArea = area.takeTop(line);
        const auto fitSize = [&](std::span<const ChordTextRun> runs, int preferred, float width) {
            while (preferred > 8 && chordTextWidth(face,runs,preferred) > width) --preferred;
            return preferred;
        };
        int symbolSize = size;
        const bool traditional = look.chordMode == TraditionalChordMode;
        if (!traditional) {
            auto runs = chordTextRuns(chord.symbol);
            symbolSize = fitSize(runs,size,symbolArea.w);
            const float weight = std::max(1.f,std::round(float(symbolSize)/32.f));
            drawChordText(output,face,symbolArea,std::move(runs),color,symbolSize,align,weight);
        } else {
            const float weight = std::max(1.f,std::round(float(size)/32.f));
            drawChordText(output,face,symbolArea,chordTextRuns(chord.symbol,true),color,size,align,weight);
        }
        if (!chord.alternatives.empty()) {
            const auto alternativesArea = area.cutTop(line).takeTop(alternateLine);
            constexpr std::string_view separator = "  |  ";
            std::string alternatives;
            std::vector<std::size_t> ends;
            for (const auto candidate : chord.alternatives) {
                if (!alternatives.empty()) alternatives += separator;
                alternatives += candidate;
                ends.push_back(alternatives.size());
            }
            const auto alternateWidth = [&] { return chordTextWidth(face,chordTextRuns(alternatives),8); };
            if (alternateWidth() > alternativesArea.w) {
                // Keep complete names and pitch offsets on cramped previews.
                const auto count = ends.size();
                auto shown = count;
                do {
                    --shown;
                    alternatives.resize(shown ? ends[shown-1] : 0);
                    if (shown) alternatives += separator;
                    alternatives += "+" + std::to_string(count-shown);
                } while (shown && alternateWidth() > alternativesArea.w);
            }
            // Prefer a smaller size than the main label even when the main label had to shrink.
            const int preferred = std::max(8,std::min(alternateSize,symbolSize-1));
            auto runs = chordTextRuns(alternatives);
            const int fittedSize = fitSize(runs,preferred,alternativesArea.w);
            drawChordText(output,face,alternativesArea,std::move(runs),withAlpha(color,.78f),fittedSize,align);
        }
        const auto infoArea = area.cutTop(line + alternateLine);
        if (!pitchCollection)
            drawChordText(output,face,infoArea.takeTop(subline),chordTextRuns(chord.notes,true),
                          withAlpha(color,.85f),small,align);
        // if (!chord.tuning.empty())
        //     output.textIn(face, pitchCollection ? infoArea : infoArea.cutTop(subline),
        //               "Tuning: " + chord.tuning, withAlpha(color,.7f), small, align);
    }
    output.popClip();
}

double ScorePreviewScene::audioExportEndBeat(const ScorePreviewSettings &look) const {
    if (soundtrack || !score) return -1.;
    // Only the MP4 muxer cuts the prefix, preserving pedal, delay and LFO
    // history. Keep one sample for independent intro / out-point rounding.
    const auto cutoff = std::max(0., exportRange(look).end - look.intro) + 1. / scoreMp4SampleRate;
    if (cutoff < duration) return tempo.beatAt(cutoff);

    // The ordinary audio export may run past the last visible clip because
    // of an automation point. Keep those points for interpolation, but stop
    // rendering when the video has consumed its full tail.
    const auto *reference = referenceAutomation(*score);
    for (const auto &lane : score->automation)
        if (&lane != reference && lane.enabled && !lane.outsideArrangement && !lane.points.empty() &&
            tempo.secondsAt(lane.points.back().at.value()) > cutoff)
            return tempo.beatAt(cutoff);
    return -1.;
}

void exportScorePreview(const ScorePreviewScene &scene, const ScorePreviewSettings &settings,
                        const std::filesystem::path &base, const std::filesystem::path &output,
                        const std::atomic<bool> &cancel, std::atomic<float> &progress,
                        ScorePreviewExportPlayback &playback, ExportOptions options, const ChordAnnotations *annotations) {
    namespace fs = std::filesystem;
    if (fs::exists(output)) throw std::runtime_error("Output exists; choose a new filename");
    const auto scratch = output.parent_path() / pathFromUtf8(".centweave-video-" + newId());
    if (!fs::create_directory(scratch)) throw std::runtime_error("Cannot create temporary video output.");
    const auto fullLength=scene.fullExportSeconds(settings);
    const auto range=scene.exportRange(settings);
    const double duration=range.length();
    const double length = scene.contentSeconds(settings.offset);
    playback.duration.store(duration, std::memory_order_relaxed);
    const auto audio = scratch / "audio.wav";
    const auto video = scratch / "video.mp4";
    struct Cleanup {
        fs::path audio, video, dir;
        ~Cleanup() { std::error_code ec; fs::remove(audio, ec); fs::remove(video, ec); fs::remove(dir, ec); }
    } cleanup{audio, video, scratch};
    if (!scene.soundtrack) {
        options.tailSeconds = scorePreviewAudioTail;
        options.sampleRate = scoreMp4SampleRate;
        // Keep the intermediate mix unclipped regardless of the last WAV export.
        options.wavEncoding = WavEncoding::Float32;
        options.audioChannels = 2;
        options.fromBeat = 0.;
        options.toBeat = scene.audioExportEndBeat(settings);
        exportProject(*scene.score, base, audio, &cancel, options);
    }
    checkScoreExport(cancel);
    progress = scorePreviewAudioProgressShare;

    gui::Surface surface;
    surface.resize(settings.width, settings.height);
    gui::Font font;
    font.load(base / "resources/fonts/CentweaveSansSC-Regular.ttf");
    gui::Font overlayFont;
    if (settings.titleFont > 0)
        overlayFont.load(base / (settings.titleFont == 1 ? "resources/fonts/CentweaveSansSC-Regular.ttf" :
                                                      "resources/fonts/CentweaveSansJP-Regular.ttf"));
    gui::Font chordFace;
    if (settings.showChords && settings.chordFont > 0)
        chordFace.load(base / (settings.chordFont == 1 ? "resources/fonts/CentweaveSansSC-Regular.ttf" :
                                                        "resources/fonts/CentweaveSansJP-Regular.ttf"));
    gui::DrawList list;
    gui::Renderer renderer(surface);
    const double outro = settings.outroFadeLength(length);
    const gui::Rect canvas{0, 0, float(settings.width), float(settings.height)};
    const auto layers = prepareScorePreviewLayers(scene, settings);
    ScoreChordCache chordCache;
    writeScoreMp4(video, scene.soundtrack ? scene.soundtrack->wave : audio, settings, length, range, cancel, progress, playback.position,
        [&](double presentationTime, bool lastFrame) -> std::span<const std::uint32_t> {
        list.clear();
        double audioSeconds = range.start + presentationTime - settings.intro;
        if (outro > 0 && lastFrame && range.end==fullLength) audioSeconds = std::max(length, audioSeconds);
        drawScorePreview(list, font, canvas, scene, layers, settings, audioSeconds,
            overlayFont.loaded() ? &overlayFont : nullptr, {}, settings.offset,
            chordFace.loaded() ? &chordFace : nullptr, &chordCache, annotations);
        renderer.render(list);
        return surface.pixels;
    });
    checkScoreExport(cancel);
    if (fs::exists(output)) throw std::runtime_error("Output exists; choose a new filename");
    fs::rename(video, output);
    progress = 1.f;
}
}
