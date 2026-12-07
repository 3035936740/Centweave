// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "analysis/MicrotonalChords.h"
#include "analysis/ChordDictionary.h"
#include "core/MarkerScales.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <unordered_set>

namespace cw {
namespace {
double fold(double cents, double period) {
    return cents - std::floor(cents / period) * period;
}
bool octave(double period) { return std::abs(period - 1200.) < .01; }
std::string noteName(double cents, bool flats, double &residual) {
    const int key = int(std::floor(69. + cents / 100. + .5 - 1e-10));
    residual = cents - (key - 69) * 100.;
    return pitchClassName((key % 12 + 12) % 12, flats);
}
bool knownChromaticScale(const std::vector<double> &degrees) {
    if (degrees.size() != 12) return false;
    static const auto forms = [] {
        std::vector<std::vector<double>> forms{scaleCents(justScale())};
        for (const auto &preset : tuningPresets())
            if (preset.family == "Historical temperaments") forms.push_back(scaleCents(preset.scale));
        return forms;
    }();
    return std::ranges::any_of(forms, [&](const auto &form) {
        return std::equal(degrees.begin(), degrees.end(), form.begin(),
            [](double a, double b) {return std::abs(a-b) < .02;});
    });
}
} // namespace

std::string chordTuningName(const TuningScale &scale, int divisions) {
    if (scale.mode == "edo") return std::to_string(divisions) + "-EDO";
    const auto &just = markerJustTemperament();
    if (scale.mode == "just" && scale.intervals == just.scale.intervals) return just.name;
    return scale.name;
}

ChordTuning::ChordTuning(const TuningScale &source, int count, double referenceHz)
    : scale(source), divisions(count), origin(source.rootCents) {
    if (source.mode == "edo") {
        edo = count;
        chromatic = count == 12;
        return;
    }
    degrees_ = scaleCents(source);
    period = degrees_.back();
    degrees_.pop_back();
    const auto size = std::int64_t(degrees_.size());
    if (octave(period)) {
        bool uniform = true;
        for (std::int64_t i = 0; i < size; ++i)
            uniform &= std::abs(degrees_[i] - i * period / size) < .01;
        if (uniform) edo = int(size);
        chromatic = edo == 12 || knownChromaticScale(degrees_);
    }
    if (source.keyboardMapping) {
        const auto &map = *source.keyboardMapping;
        const auto reference = *keyboardDegree(map, map.referenceKey);
        origin += hzToCents(map.referenceHz, referenceHz) - at(reference);
        for (const auto &[key, hz] : mappedKeyFrequencies(source))
            ordered_.push_back({*keyboardDegree(map, key), hzToCents(hz, referenceHz)});
    } else {
        for (std::int64_t i = 0; i < size; ++i) {
            const auto repeat = std::int64_t(std::floor(degrees_[i] / period));
            ordered_.push_back({i - repeat * size, degrees_[i] - repeat * period});
        }
    }
    std::ranges::stable_sort(ordered_, {}, &ChordGridPoint::cents);
}
double ChordTuning::at(std::int64_t index) const {
    if (degrees_.empty()) return origin + index * period / divisions;
    const auto size = std::int64_t(degrees_.size());
    const auto degree = (index % size + size) % size;
    return origin + ((index - degree) / size) * period + degrees_[degree];
}
std::optional<ChordGridPoint> ChordTuning::nearest(double cents) const {
    if (degrees_.empty()) {
        const auto index = std::int64_t(std::llround((cents-origin) * divisions / period));
        return ChordGridPoint{index, at(index)};
    }
    if (ordered_.empty()) return {};
    const bool mapped = scale.keyboardMapping.has_value();
    const auto repeat = mapped ? 0 : std::int64_t(std::floor((cents-origin) / period));
    const double position = mapped ? cents : cents-origin-repeat*period;
    auto hi = std::ranges::lower_bound(ordered_, position, {}, &ChordGridPoint::cents);
    const auto size = std::int64_t(degrees_.size());
    auto point = [&](ChordGridPoint p, std::int64_t cycle) {
        if (!mapped) {
            p.degree += cycle * size;
            p.cents += origin + cycle * period;
        }
        return p;
    };
    auto lower = hi == ordered_.begin() ? (mapped ? *hi : point(ordered_.back(),repeat-1)) : point(*std::prev(hi),repeat);
    auto upper = hi == ordered_.end() ? (mapped ? ordered_.back() : point(ordered_.front(),repeat+1)) : point(*hi,repeat);
    return cents-lower.cents <= upper.cents-cents + 1e-8 ? lower : upper;
}

namespace {
std::optional<ChordGridPoint> voiceDegree(const ChordVoice &voice) {
    if (!voice.tuning) return {};
    const auto base = voice.tuning->nearest(voice.baseCents);
    if (base && std::abs(voice.baseCents-base->cents) < .02) return base;
    const auto near = voice.tuning->nearest(voice.cents);
    // A KBM only declares the keys it maps. An independent pitch still has a frequency.
    if (voice.tuning->scale.keyboardMapping && near && std::abs(near->cents-voice.cents) >= .02) return {};
    return near;
}
std::string rootName(const ChordVoice &voice, bool flats, double &offset) {
    const double pitch = voice.cents-voice.globalCents;
    if (voice.tuning && voice.tuning->chromatic && !voice.tuning->scale.keyboardMapping) {
        if (const auto point = voice.tuning->nearest(pitch)) {
            // The degree supplies the letter; its distance from that letter includes the temperament.
            const double spelling = voice.tuning->origin + point->degree * 100.;
            auto name = noteName(spelling, flats, offset);
            offset += pitch - spelling;
            return name;
        }
    }
    return noteName(pitch, flats, offset);
}
NativeChord nativeShape(std::span<const ChordVoice> voices, const ChordTuning *common, bool flats) {
    NativeChord chord;
    auto bass = voices.front();
    chord.globalCents = bass.globalCents;
    bass.cents -= chord.globalCents;
    auto root = voiceDegree(bass);
    chord.continuous = !common || !root;
    if (!chord.continuous) {
        ChordVoice anchor{root->cents,root->cents,common,0};
        chord.root = rootName(anchor, flats, chord.rootCents);
        for (auto voice : voices) {
            voice.cents -= chord.globalCents;
            const auto degree = voiceDegree(voice);
            if (!degree) {chord.continuous = true; break;}
            chord.voices.push_back({degree->degree-root->degree, voice.cents-degree->cents});
        }
    }
    if (chord.continuous) {
        chord.voices.clear();
        chord.root = noteName(bass.cents, flats, chord.rootCents);
        for (const auto &voice : voices) chord.voices.push_back({0, voice.cents-chord.globalCents-bass.cents});
    }
    return chord;
}

// Fifth-chain spelling for common chromatic roles in other octave EDOs.
// A registered step table for the identity in this EDO takes precedence.
std::optional<double> spelledTarget(const ChordTuning &grid, ChordGridPoint root, int role) {
    if (role < 0) return 1200.*std::log2(-role/4.);
    if (grid.chromatic) return grid.at(root.degree+role) - grid.at(root.degree);
    if (!grid.edo) return {};
    constexpr std::array<int,12> fifths{0,-5,2,-3,4,-1,6,1,-4,3,-2,5};
    const int fifth = int(std::lround(grid.edo * std::log2(1.5)));
    const int steps = (fifths[role%12] * fifth % grid.edo + grid.edo) % grid.edo;
    const double value = (role/12)*1200. + 1200.*steps/grid.edo;
    if (std::abs(value-100.*role) > 52.) return {};
    return value;
}

struct Match {
    double score = 0., worst = 0.;
    std::vector<double> residuals;
};
std::optional<Match> matchVoices(std::span<const ChordVoice> voices, double root,
        std::span<const double> targets, bool octaveEquivalent, double tolerance) {
    if (voices.size() < targets.size()) return {};
    std::uint32_t seen = 0;
    double sum = 0., worst = 0.;
    const auto errorAt = [&](double interval, double target) {
        return octaveEquivalent ? std::remainder(interval-target, 1200.) : interval-target;
    };
    std::array<double, 8> roleErrors{};
    Match match;
    for (const auto &voice : voices) {
        const double interval = voice.cents-root;
        double best = std::numeric_limits<double>::infinity();
        std::size_t role = 0;
        for (std::size_t i = 0; i < targets.size(); ++i) {
            const double residual = errorAt(interval,targets[i]);
            if (std::abs(residual) < std::abs(best)) {best = residual; role = i;}
        }
        if (std::abs(best) > tolerance) return {};
        seen |= 1u << role;
        roleErrors[role] = std::max(roleErrors[role],std::abs(best));
        worst = std::max(worst,std::abs(best));
        match.residuals.push_back(best);
    }
    if (seen != (1u << targets.size())-1) return {};
    // Weight each structural role once; doubling the root must not inflate a fit.
    for (double error : roleErrors) sum += error*error;
    match.score = std::sqrt(sum/targets.size());
    match.worst = worst;
    return match;
}

void matchRoot(MicroChordResult &result, std::span<const ChordVoice> voices, const ChordVoice &root,
               const ChordTuning *grid, bool octaveEquivalent, bool flats, double tolerance, int namingEdo) {
    const auto anchor = grid ? grid->nearest(root.cents-root.globalCents) : std::nullopt;
    const double bassDistance = root.cents - voices.front().cents;
    const bool inversion = std::abs(octaveEquivalent ? std::remainder(bassDistance,1200.) : bassDistance) > .1;
    for (const auto &chord : microtonalChordDictionary()) {
        std::optional<MicroChordCandidate> candidate;
        bool chromaticReading = false;
        const bool hasTable = grid && grid->edo && std::ranges::any_of(chord.realizations,
            [&](const auto &shape) {return shape.edo == grid->edo;});
        for (const auto &shape : chord.realizations) {
            if (shape.tones.size() > voices.size()) continue;
            if (shape.basis == ChordBasis::EdoSteps && (!grid || grid->edo != shape.edo)) continue;
            std::array<double,8> spelled{};
            std::span<const double> targets = shape.cents;
            if (shape.basis == ChordBasis::SpelledDegrees) {
                if (hasTable || !anchor || !grid || !octaveEquivalent) continue;
                bool resolved = true;
                for (std::size_t i=0; i<shape.tones.size(); ++i) {
                    const auto cents = spelledTarget(*grid,*anchor,shape.tones[i]);
                    if (!cents) {resolved = false; break;}
                    spelled[i] = *cents;
                }
                if (!resolved) continue;
                targets = std::span(spelled).first(shape.tones.size());
            }
            const double limit = shape.basis == ChordBasis::EdoSteps ?
                std::min(tolerance, .45*1200./shape.edo) : tolerance;
            auto match = matchVoices(voices,root.cents,targets,octaveEquivalent,limit);
            if (!match) continue;
            if (shape.basis == ChordBasis::SpelledDegrees && grid->chromatic &&
                std::ranges::all_of(shape.tones, [](int role) {return role >= 0;}))
                chromaticReading = true;
            double score = match->score + (inversion ? .3 : 0.);
            if (shape.basis == ChordBasis::Ratio && grid && grid->edo) score += hasTable ? .15 : .6;
            // The same 6:7:9 reading has different names in the Lynch and 31-EDO vocabularies.
            if ((namingEdo==24 && (chord.id=="subminor" || chord.id=="supermajor")) ||
                (namingEdo==31 && (chord.id=="inframinor" || chord.id=="ultramajor"))) score += 3.;
            std::string evidence = shape.description;
            if (shape.basis == ChordBasis::SpelledDegrees) evidence = grid->scale.name + " [" + evidence + "]";
            if (!candidate) {
                candidate = MicroChordCandidate{chord.id,chord.name,{},root.occurrence,root.cents,
                    score,match->worst,{},std::move(match->residuals)};
            } else if (score < candidate->score) {
                candidate->score = score;
                candidate->maxError = match->worst;
                candidate->residuals = std::move(match->residuals);
                candidate->evidence.insert(candidate->evidence.begin(),std::move(evidence));
                continue;
            }
            candidate->evidence.push_back(std::move(evidence));
        }
        if (!candidate) continue;
        candidate->chromaticReading = chromaticReading;
        const std::string quality = chord.suffix ? chord.suffix : " · " + std::string(chord.name);
        if (inversion && chromaticReading) {
            double rootOffset;
            candidate->symbol = rootName(root,flats,rootOffset) + quality;
        } else {
            candidate->symbol = chordRootLabel(root,flats,quality);
        }
        if (inversion) candidate->symbol += "/" + chordRootLabel(voices.front(),flats);
        result.candidates.push_back(std::move(*candidate));
    }
}
} // namespace

std::string chordRootLabel(const ChordVoice &voice, bool flats, std::string_view suffix) {
    double offset = 0;
    auto name = rootName(voice,flats,offset);
    name += suffix;
    if (std::abs(offset) >= .005) name += " " + chordCents(offset,true);
    return name;
}

const MicroChordCandidate *MicroChordResult::reading(const ChordAnnotation &saved, std::span<const ChordVoice> voices) const {
    if (saved.identity.empty()) return nullptr;
    for (const auto &candidate : candidates)
        if (candidate.id == saved.identity && candidate.rootVoice == saved.rootVoice) return &candidate;
    // A saved reading may refer to a different doubling of the same root.
    const auto root = std::ranges::find(voices,saved.rootVoice,&ChordVoice::occurrence);
    if (root == voices.end() || std::ranges::any_of(voices,[](const auto &v) {
        return v.tuning && !octave(v.tuning->period);
    })) return nullptr;
    for (const auto &candidate : candidates)
        if (candidate.id == saved.identity && std::abs(std::remainder(candidate.rootCents-root->cents,1200.)) < .01)
            return &candidate;
    return nullptr;
}

MicroChordResult recognizeMicroChord(std::vector<ChordVoice> voices, bool flats, double tolerance, int namingEdo) {
    MicroChordResult result;
    if (voices.empty()) return result;
    std::ranges::stable_sort(voices,{},&ChordVoice::cents);
    const auto *common = voices.front().tuning;
    bool octaveEquivalent = true;
    std::vector<const ChordTuning *> tunings;
    std::vector<std::uint64_t> occurrences;
    std::unordered_set<std::string> pitchLabels;
    for (const auto &voice : voices) {
        if (voice.tuning != common) common = nullptr;
        if (voice.tuning) {
            octaveEquivalent &= octave(voice.tuning->period);
            if (voice.tuning->scale.keyboardMapping) {
                auto local = voice;
                local.cents -= local.globalCents;
                result.missingMapping |= !voiceDegree(local).has_value();
            }
            if (std::ranges::find(tunings,voice.tuning) == tunings.end()) {
                tunings.push_back(voice.tuning);
                if (!result.tuning.empty()) result.tuning += " / ";
                result.tuning += chordTuningName(voice.tuning->scale,voice.tuning->divisions);
            }
        }
        occurrences.push_back(voice.occurrence);
        if (!result.intervalsAboveBass.empty()) result.intervalsAboveBass += ", ";
        result.intervalsAboveBass += chordCents(voice.cents-voices.front().cents);
        if (octaveEquivalent) {
            auto label = chordRootLabel(voice,flats);
            if (pitchLabels.insert(label).second) {
                if (!result.notes.empty()) result.notes += ", ";
                result.notes += label;
            }
        }
    }
    if (!octaveEquivalent) result.notes = result.intervalsAboveBass;
    std::ranges::sort(occurrences);
    std::uint64_t fingerprint = 14695981039346656037ull;
    for (auto id : occurrences) {
        for (int i=0; i<8; ++i) {fingerprint = (fingerprint ^ (id & 255u))*1099511628211ull; id >>= 8;}
    }
    result.signature = std::to_string(fingerprint);
    result.native = formatNativeChord(nativeShape(voices,common,flats));
    if (voices.size() < 2) return result;
    result.symbol = result.native;
    // More than seven disjoint tolerance bands cannot fit any dictionary entry.
    std::vector<std::pair<double,std::size_t>> roots;
    for (std::size_t i=0; i<voices.size(); ++i) {
        double position = voices[i].cents;
        if (octaveEquivalent) {
            position = fold(position-voices.front().cents,1200.);
            if (position > 1199.99) position = 0.;
        }
        roots.emplace_back(position,i);
    }
    std::ranges::sort(roots);
    if (octaveEquivalent && std::ranges::all_of(roots,[](const auto &root) {
        return root.first < .01;
    })) {result.symbol = "N.C."; return result;}
    if (!namingEdo && common) namingEdo = common->edo;
    tolerance = std::clamp(tolerance,.1,30.);
    double band = -std::numeric_limits<double>::infinity();
    unsigned bands = 0;
    for (const auto &[cents,index] : roots) {
        if (cents <= band) continue;
        band = cents + 2*tolerance;
        if (++bands > (octaveEquivalent ? 8u : 7u)) return result;
    }
    for (std::size_t next = 0; next < roots.size();) {
        auto [cents,index] = roots[next++];
        while (next < roots.size() && roots[next].first-cents < .01)
            index = std::min(index,roots[next++].second);
        matchRoot(result,voices,voices[index],result.missingMapping ? nullptr : common,octaveEquivalent,flats,tolerance,namingEdo);
    }
    // At equal fit, prefer the first sounding root above the bass. Octave arithmetic can add roundoff.
    std::ranges::stable_sort(result.candidates,{},[](const auto &candidate) {
        return std::pair{std::llround(candidate.score * 1.e6), candidate.rootCents};
    });
    if (!result.candidates.empty()) {
        const double cutoff = result.candidates.front().score + std::min(2., tolerance*.25);
        std::erase_if(result.candidates,[&](const auto &c) {return c.score > cutoff;});
        const auto &first = result.candidates.front();
        result.symbol = first.symbol;
        bool alternativeShown = false;
        for (const auto &other : std::span(result.candidates).subspan(1)) {
            // Alternate conventional roots of the same voicing remain selectable in the inspector.
            if (first.chromaticReading && other.chromaticReading && other.rootVoice != first.rootVoice) continue;
            if (alternativeShown) {result.symbol += " …"; break;}
            result.symbol += " | " + other.symbol;
            alternativeShown = true;
        }
    }
    return result;
}
}
