// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "analysis/MicrotonalChords.h"
#include "analysis/ChordDictionary.h"
#include "core/MarkerScales.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <tuple>
#include <unordered_set>

namespace cw {
namespace {
constexpr double centsRoundoff = 1.e-7;
constexpr double alignedPitchCents = .35;
constexpr double structureRatioCents = 10.;
double fold(double cents, double period) {
    return cents - std::floor(cents / period) * period;
}
bool octave(double period) { return std::abs(period - 1200.) < .01; }
std::string noteName(double cents, bool flats, double &residual) {
    const int key = int(std::floor(69. + cents / 100. + .5 - 1e-10));
    residual = cents - (key - 69) * 100.;
    return pitchClassName((key % 12 + 12) % 12, flats);
}
bool hasChromaticDegrees(std::span<const double> degrees) {
    if (degrees.size() != 12) return false;
    // Each degree must have its own unambiguous chromatic spelling.
    // The target intervals still come from the scale at the sounding root.
    for (std::size_t i = 0; i < degrees.size(); ++i)
        if (std::abs(degrees[i] - 100.*i) >= 50. - centsRoundoff) return false;
    return true;
}
} // namespace

std::string chordTuningName(const TuningScale &scale, int divisions) {
    const auto equalName=[](int count) {return "Equal Temperament ("+std::to_string(count)+"-EDO)";};
    if (scale.mode == "edo") return scale.equalPeriod.empty()?equalName(divisions):
        "Equal Temperament ("+std::to_string(divisions)+" divisions of "+scale.equalPeriod+")";
    if (scale.mode == "measured") return scale.name;
    if (!scale.periodic()) return scale.name;
    const auto degrees=scaleCents(scale);
    const auto count=degrees.size()-1;
    const double period=degrees.back();
    bool uniform=true;
    for (std::size_t i=1;i<count;++i) uniform &= std::abs(degrees[i]-period*i/count)<.01;
    if (uniform) {
        if (octave(period)) return equalName(int(count));
        return "Equal Temperament ("+std::to_string(count)+" divisions of "+scale.intervals.back()+")";
    }
    const auto &just = markerJustTemperament();
    if (scale.mode == "just" && scale.intervals == just.scale.intervals) return just.name;
    return scale.name;
}

ChordTuning::ChordTuning(const TuningScale &source, int count, double referenceHz)
    : scale(source), divisions(count), label(chordTuningName(source,count)), origin(source.rootCents) {
    if (source.mode=="measured") return;
    if (source.mode == "edo") {
        period = scalePeriod(source).cents;
        if (octave(period)) {
            edo = count;
            chromatic = count == 12;
        }
        return;
    }
    degrees_ = scaleCents(source);
    if (!source.periodic()) {
        period=0.;
        for (std::size_t i=0;i<degrees_.size();++i)
            ordered_.push_back({std::int64_t(i),origin+degrees_[i]});
        return;
    }
    period = degrees_.back();
    degrees_.pop_back();
    const auto size = std::int64_t(degrees_.size());
    if (octave(period)) {
        bool uniform = true;
        for (std::int64_t i = 0; i < size; ++i)
            uniform &= std::abs(degrees_[i] - i * period / size) < .01;
        if (uniform) edo = int(size);
        chromatic = hasChromaticDegrees(degrees_);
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
    if (!scale.periodic()) return origin+degrees_.at(std::size_t(index));
    if (degrees_.empty()) return origin + index * period / divisions;
    const auto size = std::int64_t(degrees_.size());
    const auto degree = (index % size + size) % size;
    return origin + ((index - degree) / size) * period + degrees_[degree];
}
std::optional<ChordGridPoint> ChordTuning::nearest(double cents) const {
    if (scale.mode=="measured") return {};
    if (degrees_.empty()) {
        const auto index = std::int64_t(std::llround((cents-origin) * divisions / period));
        return ChordGridPoint{index, at(index)};
    }
    if (ordered_.empty()) return {};
    const bool mapped = !scale.periodic() || scale.keyboardMapping.has_value();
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
    if ((!voice.tuning->scale.periodic() || voice.tuning->scale.keyboardMapping) && near && std::abs(near->cents-voice.cents) >= .02) return {};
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

// The automatic title describes distinct tones. The inspector and manual editor keep the full voicing.
std::string compactNative(NativeChord chord, const ChordTuning *grid, bool octaveEquivalent) {
    if (octaveEquivalent && chord.continuous) {
        for (auto &tone : chord.voices) {
            tone.cents = fold(tone.cents,1200.);
            if (std::llround(tone.cents * 100.) == 120000) tone.cents = 0.;
        }
    } else if (octaveEquivalent) {
        const auto steps = grid->scale.mode == "edo" ? grid->divisions : std::int64_t(grid->scale.intervals.size());
        for (auto &tone : chord.voices) tone.degree = (tone.degree % steps + steps) % steps;
    }
    const auto key = [](const NativeChordTone &tone) {
        return std::pair{tone.degree,std::llround(tone.cents * 100.)};
    };
    std::ranges::sort(chord.voices,{},key);
    const auto repeats = std::ranges::unique(chord.voices,{},key);
    chord.voices.erase(repeats.begin(),repeats.end());
    return formatNativeChord(chord);
}

// Fifth-chain spelling for common chromatic roles in other octave EDOs.
// A registered step table for the identity in this EDO takes precedence.
std::optional<double> spelledTarget(const ChordTuning &grid, ChordGridPoint root, int role) {
    if (role < 0) return 1200.*std::log2(-role/4.);
    if (grid.chromatic) return grid.at(root.degree+role) - grid.at(root.degree);
    if (!grid.edo) return {};
    constexpr std::array<int,12> fifths{0,-5,2,-3,4,-1,6,1,-4,3,-2,5};
    const int fifth = int(std::lround(grid.edo * std::log2(1.5)));
    // When both thirds land on the same degree, their distinction cannot justify a
    // major/minor quality. An explicitly registered EDO spelling still takes precedence.
    if ((role%12==3 || role%12==4) && 7*fifth%grid.edo==0) return {};
    // b5 and #11, or m3 and #9, can be different steps outside twelve equal divisions.
    const int chain = role == 6 ? -6 : role == 15 ? 9 : fifths[role%12];
    const int steps = (chain * fifth % grid.edo + grid.edo) % grid.edo;
    const double value = (role/12)*1200. + 1200.*steps/grid.edo;
    if (std::abs(value-100.*role) > 52.) return {};
    return value;
}

struct ChordTone {
    double position; // Cents above the bass, folded only in an octave-equivalent tuning.
    std::size_t voice;
};
struct ChordVoicing {
    std::vector<ChordTone> tones;
    std::vector<std::size_t> toneOfVoice;
    struct AlignedVoice {
        std::size_t tone;
        const ChordTuning *grid;
        double pitch;
        ChordGridPoint point;
    };
    std::vector<AlignedVoice> aligned;

    bool preservesDegrees(std::span<const double> residuals, std::size_t firstTone) const {
        for (const auto &v : aligned) {
            if (v.tone < firstTone) continue;
            const double error = residuals[v.tone-firstTone];
            if (std::abs(error) <= centsRoundoff) continue;
            // Compare the target in the actual voice's register, including for ratio templates.
            const auto target = v.grid->nearest(v.pitch-error);
            if (!target || std::abs(target->cents-v.point.cents) > centsRoundoff) return false;
        }
        return true;
    }
};
ChordVoicing groupVoices(std::span<const ChordVoice> voices, bool octaveEquivalent) {
    std::vector<ChordTone> sorted;
    sorted.reserve(voices.size());
    for (std::size_t i=0; i<voices.size(); ++i) {
        double position = voices[i].cents-voices.front().cents;
        if (octaveEquivalent) {
            position = fold(position,1200.);
            if (position > 1200.-centsRoundoff) position = 0.;
        }
        sorted.push_back({position,i});
    }
    std::ranges::sort(sorted,{},&ChordTone::position);
    ChordVoicing voicing;
    voicing.toneOfVoice.resize(voices.size());
    for (auto tone : sorted) {
        if (voicing.tones.empty() || tone.position-voicing.tones.back().position > centsRoundoff)
            voicing.tones.push_back(tone);
        else
            voicing.tones.back().voice = std::min(voicing.tones.back().voice,tone.voice);
        voicing.toneOfVoice[tone.voice] = voicing.tones.size()-1;
        const auto &v = voices[tone.voice];
        if (!v.tuning) continue;
        const double pitch = v.cents-v.globalCents;
        const auto point = v.tuning->nearest(pitch);
        // Allow for MIDI pitch-bend quantization. On very fine or irregular grids,
        // only lock an observation well inside the cell of its sounding degree.
        if (!point || std::abs(pitch-point->cents) > alignedPitchCents) continue;
        const auto inside = v.tuning->nearest(point->cents + 2.*(pitch-point->cents));
        if (inside && inside->degree == point->degree)
            voicing.aligned.push_back({voicing.tones.size()-1,v.tuning,pitch,*point});
    }
    return voicing;
}

// With no tuning grid, a second inflection close to the bass is ambiguous as
// a separate harmonic part. Keep near-unison/octave doublings with the bass
// and require the upper chord to stand clear of it before suggesting a slash.
std::optional<ChordVoicing> measuredBassVoicing(const ChordVoicing &original) {
    ChordVoicing result;
    result.tones.push_back(original.tones.front());
    std::vector<std::size_t> newIndex(original.tones.size());
    double low = 0., high = 0.;
    for (std::size_t i=1; i<original.tones.size(); ++i) {
        const double offset = std::remainder(original.tones[i].position,1200.);
        if (std::abs(offset) < 50.) {
            low=std::min(low,offset);
            high=std::max(high,offset);
            if (high-low > defaultChordToleranceCents+centsRoundoff) return std::nullopt;
        } else {
            newIndex[i]=result.tones.size();
            result.tones.push_back(original.tones[i]);
        }
    }
    for (auto index : original.toneOfVoice) result.toneOfVoice.push_back(newIndex[index]);
    return result;
}

struct Match {
    double score = 0., worst = 0.;
    std::vector<double> residuals;
};
bool fitsTightly(const MicroChordCandidate &candidate) {
    constexpr double limit = defaultChordToleranceCents + centsRoundoff;
    if (candidate.maxError > limit) return false;
    double low = 0., high = 0.;
    for (auto error : candidate.residuals) {
        if (!error) continue;
        low=std::min(low,*error);
        high=std::max(high,*error);
    }
    return high-low <= limit;
}
bool sameUpperTargets(const MicroChordCandidate &full, const MicroChordCandidate &upper, bool octaveEquivalent) {
    double rootDistance = upper.rootCents-full.rootCents;
    if (octaveEquivalent) rootDistance=std::remainder(rootDistance,1200.);
    if (std::abs(rootDistance) > centsRoundoff) return false;
    for (std::size_t i=0; i<upper.residuals.size(); ++i)
        if (upper.residuals[i] && std::abs(*upper.residuals[i]-*full.residuals[i]) > .01) return false;
    return true;
}
auto fitOrder(double score, double namingBias) {
    return std::pair{std::llround(score*100.),namingBias};
}
auto readingOrder(const MicroChordCandidate &candidate) {
    return std::tuple{fitOrder(candidate.score,candidate.namingBias),
                      candidate.spelling != MicroChordCandidate::Spelling::Traditional,candidate.rootCents};
}
struct RoleFit {
    double position = 0., residual = 0.;
    double low = std::numeric_limits<double>::infinity(), high = -std::numeric_limits<double>::infinity();
};

// Earth mover's distance in cents between two harmonic spectra. Give every chord
// role the same energy and the first six partials power proportional to 1 / h^2.
double spectrumDistance(std::span<const RoleFit> roles) {
    static const auto partials = [] {
        std::array<std::pair<double,int>,6> result;
        for (int h = 1; h <= 6; ++h) result[h-1] = {1200.*std::log2(double(h)),3600/(h*h)};
        return result;
    }();
    std::array<std::pair<double,int>, 8 * 6 * 2> events;
    std::size_t count = 0;
    int totalPower = 0;
    for (const auto &role : roles) {
        for (const auto &[offset,power] : partials) {
            const double actual = role.position+offset;
            events[count++] = {actual,power};
            events[count++] = {actual-role.residual,-power};
            totalPower += power;
        }
    }
    auto peaks = std::span(events).first(count);
    std::ranges::sort(peaks);
    double distance = 0., previous = peaks.front().first;
    int balance = 0;
    for (const auto &[pitch,power] : peaks) {
        distance += std::abs(balance)*(pitch-previous);
        balance += power;
        previous = pitch;
    }
    return distance/totalPower;
}

std::optional<Match> matchTones(std::span<const ChordTone> tones, double root,
        std::span<const double> targets, bool octaveEquivalent, double tolerance, double coreWindow, double doublingWindow) {
    std::uint32_t seen = 0;
    const auto errorAt = [&](double interval, double target) {
        return octaveEquivalent ? std::remainder(interval-target, 1200.) : interval-target;
    };
    std::array<RoleFit,8> fits;
    auto roles = std::span(fits).first(targets.size());
    Match match;
    for (const auto &tone : tones) {
        const double interval = tone.position-root;
        double best = std::numeric_limits<double>::infinity();
        std::size_t role = 0;
        for (std::size_t i = 0; i < targets.size(); ++i) {
            const double residual = errorAt(interval,targets[i]);
            if (std::abs(residual) < std::abs(best)) {best = residual; role = i;}
        }
        if (std::abs(best) > tolerance) return {};
        auto &fit = roles[role];
        if (!(seen & (1u << role)) || std::abs(best) > std::abs(fit.residual)) {
            fit.position = tone.position;
            fit.residual = best;
        }
        fit.low = std::min(fit.low,best);
        fit.high = std::max(fit.high,best);
        if (fit.high-fit.low > doublingWindow) return {}; // Distinct inflections cannot become a single doubled role.
        seen |= 1u << role;
        match.worst = std::max(match.worst,std::abs(best));
        match.residuals.push_back(best);
    }
    if (seen != (1u << targets.size())-1) return {};
    double low = 0., high = 0., squares = 0., pairSquares = 0.;
    double closeSupport = 0., outlyingError = 0.;
    std::size_t supported = 0;
    for (std::size_t i=0; i<roles.size(); ++i) {
        const auto &role = roles[i];
        low = std::min(low,role.low);
        high = std::max(high,role.high);
        const double errorSize = std::abs(role.residual);
        if (errorSize <= coreWindow) {
            ++supported;
            closeSupport += coreWindow-errorSize;
        } else outlyingError += errorSize;
        squares += role.residual*role.residual;
        for (std::size_t j=0; j<i; ++j) {
            const double error = role.residual-roles[j].residual;
            pairSquares += error*error;
        }
    }
    // Every inter-voice interval must fit too. At wide tolerances a majority
    // of the distinct roles must still establish the chord's identity.
    // A large inflection needs several close, distinct roles to support it.
    // Doublings and a lone fifth cannot justify moving a third pitch almost a semitone.
    if (high-low > tolerance || 2*supported <= roles.size() || outlyingError > closeSupport) return {};
    if (match.worst > centsRoundoff) {
        const double n = double(roles.size());
        const double roleMse = squares/n;
        const double intervalMse = pairSquares/(n*(n-1.)/2.);
        const double spectral = spectrumDistance(roles);
        // MIDI gives us the pitches. Its overtone envelope is modeled, so it
        // gets half the weight of either pitch-based measurement.
        match.score = std::sqrt((2.*roleMse + 2.*intervalMse + spectral*spectral)/5.);
    }
    return match;
}

void matchRoot(MicroChordResult &result, std::span<const ChordVoice> voices, const ChordVoicing &voicing,
               ChordTone rootTone, bool separateBass, const ChordTuning *grid, bool octaveEquivalent,
               bool flats, double tolerance, double coreWindow, int namingEdo, bool describeStructure) {
    const auto &root = voices[rootTone.voice];
    const auto tones = std::span(voicing.tones).subspan(separateBass ? 1 : 0);
    const auto anchor = grid ? grid->nearest(root.cents-root.globalCents) : std::nullopt;
    const bool onGrid = grid && voicing.aligned.size()==voices.size();
    const bool inversion = separateBass || std::abs(octaveEquivalent ?
        std::remainder(rootTone.position,1200.) : rootTone.position) > result.rootMergeCents;
    for (const auto &chord : microtonalChordDictionary()) {
        std::optional<MicroChordCandidate> candidate;
        std::vector<double> bestResiduals;
        bool chromaticReading = false;
        bool measuredSpellingWins = false;
        const bool hasTable = grid && grid->edo && std::ranges::any_of(chord.realizations,
            [&](const auto &shape) {return shape.edo == grid->edo;});
        for (const auto &shape : chord.realizations) {
            if (shape.tones.size() > tones.size() || (separateBass && shape.tones.size() < 3)) continue;
            if (shape.basis == ChordBasis::EdoSteps && (!grid || grid->edo != shape.edo)) continue;
            std::array<double,8> spelled{};
            std::span<const double> targets = shape.cents;
            // On an unresolved tuning, conventional roles can describe a spelling.
            // These targets are never used for a dictionary match or to infer a tuning.
            const bool measuredSpelling = describeStructure && grid && grid->scale.mode=="measured" &&
                shape.basis==ChordBasis::SpelledDegrees && shape.tones.size()>=3 && chord.traditionalSuffix &&
                std::ranges::all_of(shape.tones,[](int role){return role>=0;});
            if (shape.basis == ChordBasis::SpelledDegrees) {
                if (!measuredSpelling && (hasTable || !anchor || !grid || !octaveEquivalent)) continue;
                bool resolved = true;
                for (std::size_t i=0; i<shape.tones.size(); ++i) {
                    const auto cents = measuredSpelling ? std::optional{100.*shape.tones[i]} :
                                                          spelledTarget(*grid,*anchor,shape.tones[i]);
                    if (!cents) {resolved = false; break;}
                    spelled[i] = *cents;
                }
                if (!resolved) continue;
                targets = std::span(spelled).first(shape.tones.size());
            }
            if (separateBass && std::ranges::any_of(targets,[&](double target) {
                const double interval = voicing.tones.front().position-rootTone.position-target;
                return std::abs(octaveEquivalent ? std::remainder(interval,1200.) : interval) <= coreWindow;
            })) continue;
            const double limit = describeStructure && (!measuredSpelling || separateBass) ?
                std::min(tolerance,structureRatioCents+centsRoundoff) : tolerance;
            const double doublingWindow = describeStructure ? std::min(defaultChordToleranceCents+centsRoundoff,coreWindow) : coreWindow;
            auto match = matchTones(tones,rootTone.position,targets,octaveEquivalent,limit,coreWindow,doublingWindow);
            if (!match || ((separateBass || onGrid) && match->worst > coreWindow) ||
                !voicing.preservesDegrees(match->residuals,separateBass ? 1 : 0)) continue;
            if (shape.basis == ChordBasis::SpelledDegrees && (measuredSpelling || grid->chromatic) &&
                std::ranges::all_of(shape.tones, [](int role) {return role >= 0;}))
                chromaticReading = true;
            // Leaving the bass outside the template needs stronger evidence in
            // the upper voices. A near-exact triad pays only the minimum cost.
            const double bassCost = separateBass ? std::clamp(2.*match->worst,coreWindow/5.,coreWindow) : 0.;
            const double score = match->score + bassCost;
            double namingBias = inversion ? .3 : 0.;
            if (shape.basis == ChordBasis::Ratio && grid && grid->edo) namingBias += hasTable ? .15 : .6;
            // The same 6:7:9 reading has different names in the Lynch and 31-EDO vocabularies.
            if ((namingEdo==24 && (chord.id=="subminor" || chord.id=="supermajor")) ||
                (namingEdo==31 && (chord.id=="inframinor" || chord.id=="ultramajor"))) namingBias += 3.;
            std::string evidence = shape.description;
            if (shape.basis == ChordBasis::SpelledDegrees) {
                if (grid->edo && std::ranges::all_of(shape.tones,[](int role){return role>=0;})) {
                    evidence=std::to_string(grid->edo)+"-EDO [";
                    for (std::size_t i=0;i<targets.size();++i) {
                        if (i) evidence+=", ";
                        evidence+=formatChordDegree(std::llround(targets[i]*grid->edo/1200.));
                    }
                    evidence+="]";
                } else if (measuredSpelling) evidence="Chromatic roles ("+evidence+")";
                else evidence=grid->label+" (roles "+evidence+")";
            }
            if (!candidate) {
                candidate = MicroChordCandidate{chord.id,chord.name,{},root.occurrence,root.cents,
                    score,match->worst,{},{}};
                candidate->namingBias = namingBias;
                measuredSpellingWins = measuredSpelling;
                bestResiduals = std::move(match->residuals);
            } else if (fitOrder(score,namingBias) < fitOrder(candidate->score,candidate->namingBias)) {
                candidate->score = score;
                candidate->namingBias = namingBias;
                candidate->maxError = match->worst;
                measuredSpellingWins = measuredSpelling;
                bestResiduals = std::move(match->residuals);
                candidate->evidence.insert(candidate->evidence.begin(),std::move(evidence));
                continue;
            }
            candidate->evidence.push_back(std::move(evidence));
        }
        if (!candidate) continue;
        candidate->residuals.reserve(voices.size());
        for (auto tone : voicing.toneOfVoice) {
            if (separateBass && tone == 0) candidate->residuals.emplace_back(std::nullopt);
            else candidate->residuals.emplace_back(bestResiduals[tone - (separateBass ? 1 : 0)]);
        }
        if (chromaticReading) candidate->spelling = chord.traditionalSuffix ?
            MicroChordCandidate::Spelling::Traditional : MicroChordCandidate::Spelling::Chromatic;
        const char *suffix = (measuredSpellingWins || candidate->maxError > coreWindow) && chord.traditionalSuffix ?
            chord.traditionalSuffix : chord.suffix;
        const std::string quality = suffix ? suffix : " · " + std::string(chord.name);
        candidate->symbol=chordPitchLabel(root,flats,quality);
        if (inversion && chromaticReading && !separateBass) {
            double rootOffset,bassOffset;
            auto name=rootName(root,flats,rootOffset);
            const auto bassName=rootName(voices.front(),flats,bassOffset);
            if (std::round(rootOffset*100.) == std::round(bassOffset*100.)) {
                candidate->symbol=name+quality+"/"+bassName;
                if (std::abs(bassOffset)>=.005) candidate->symbol += " " + chordCents(bassOffset,true);
                result.candidates.push_back(std::move(*candidate));
                continue;
            }
        }
        if (inversion) candidate->symbol += "/" + chordPitchLabel(voices.front(),flats);
        result.candidates.push_back(std::move(*candidate));
    }
}
} // namespace

std::string chordRootLabel(const ChordVoice &voice, bool flats) {
    double offset = 0;
    auto name = rootName(voice,flats,offset);
    if (std::abs(offset) >= .005) name += " " + chordCents(offset,true);
    return name;
}

std::string chordPitchLabel(const ChordVoice &voice, bool flats, std::string_view suffix) {
    double offset = 0;
    auto name = rootName(voice,flats,offset);
    name += suffix;
    if (std::abs(offset) >= .005) name += '(' + chordCents(offset,true) + ')';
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
        if (candidate.id == saved.identity && std::abs(std::remainder(candidate.rootCents-root->cents,1200.)) <= rootMergeCents)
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
            if (!voice.tuning->scale.periodic() || voice.tuning->scale.keyboardMapping) {
                auto local = voice;
                local.cents -= local.globalCents;
                result.missingMapping |= !voiceDegree(local).has_value();
            }
            if (std::ranges::find(tunings,voice.tuning) == tunings.end()) {
                tunings.push_back(voice.tuning);
                if (!result.tuning.empty()) result.tuning += " / ";
                result.tuning += voice.tuning->label;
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
    auto native = nativeShape(voices,common,flats);
    result.native = formatNativeChord(native);
    if (voices.size() < 2) return result;
    const auto voicing = groupVoices(voices,octaveEquivalent);
    if (std::ranges::all_of(voicing.tones,[&](const auto &tone) {
        return std::abs(octaveEquivalent ? std::remainder(tone.position,1200.) : tone.position) < .01;
    })) return result;
    if (!namingEdo && common) namingEdo = common->edo;
    tolerance = std::isfinite(tolerance) ? std::clamp(tolerance,0.,maxChordToleranceCents) : defaultChordToleranceCents;
    tolerance += centsRoundoff; // Inclusive bounds, including exact intervals converted from Hz at zero.
    // A quarter semitone, or half a step on finer EDO grids, anchors a named reading.
    const double coreWindow = (common && common->edo ? std::min(25.,600./common->edo) : 25.) + centsRoundoff;
    result.rootMergeCents=std::min(2.,tolerance);
    if (common && common->edo) result.rootMergeCents=std::min(result.rootMergeCents,540./common->edo);
    double structureLimit = 0.;
    if (octaveEquivalent && common && !result.missingMapping) {
        if (common->scale.mode=="measured") structureLimit=coreWindow;
        else if (voicing.aligned.size()==voices.size())
            structureLimit=std::min(coreWindow,2.*alignedPitchCents+centsRoundoff);
    }
    std::string intervalTitle;
    std::optional<MicroChordCandidate> intervalStructure;
    const double strictIntervalLimit = std::min(tolerance,coreWindow);
    double intervalError = std::max(strictIntervalLimit,std::min(structureLimit,structureRatioCents+centsRoundoff));
    if (octaveEquivalent && voicing.tones.size()==2) {
        struct Interval {int n,d;const char *name;};
        constexpr Interval intervals[]{
            {16,15,"Minor second"},{10,9,"Minor whole tone"},{9,8,"Major whole tone"},
            {7,6,"Septimal minor third"},{6,5,"Minor third"},{11,9,"Neutral third"},{27,22,"Neutral third"},
            {5,4,"Major third"},{9,7,"Septimal major third"},{4,3,"Perfect fourth"},{3,2,"Perfect fifth"},
            {8,5,"Minor sixth"},{5,3,"Major sixth"},{7,4,"Harmonic seventh"},
            {16,9,"Minor seventh"},{9,5,"Minor seventh"},{15,8,"Major seventh"}};
        const Interval *closest = nullptr;
        double signedError = 0.;
        for (const auto &interval : intervals) {
            const auto &[n,d,name] = interval;
            const double residual=voicing.tones[1].position-1200.*std::log2(double(n)/d);
            if (std::abs(residual)>intervalError) continue;
            if (!voicing.preservesDegrees(std::array{0.,residual},0)) continue;
            intervalError=std::abs(residual);
            closest=&interval;
            signedError=residual;
        }
        if (closest) {
            const auto ratio=std::to_string(closest->n)+"/"+std::to_string(closest->d);
            auto title=chordPitchLabel(voices.front(),flats)+" · "+closest->name+" ("+ratio+")";
            if (intervalError <= strictIntervalLimit) {
                intervalTitle=std::move(title);
                result.intervalReading=ratio+" · "+closest->name+" ("+chordCents(signedError,true)+")";
            } else {
                intervalStructure=MicroChordCandidate{{},closest->name,std::move(title),voices.front().occurrence,
                    voices.front().cents,intervalError,intervalError,{ratio},{}};
                for (auto tone : voicing.toneOfVoice) intervalStructure->residuals.emplace_back(tone ? signedError : 0.);
            }
        }
    }
    const auto findReadings = [&](MicroChordResult &readings, const ChordVoicing &sounding, bool separateBass,
                                  double limit, bool describeStructure) {
        const auto tones = std::span(sounding.tones).subspan(separateBass ? 1 : 0);
        // Seven roles can occupy eight bands when one octave-equivalent role straddles the fold.
        double band = -std::numeric_limits<double>::infinity();
        unsigned bands = 0;
        for (const auto &tone : tones) {
            if (tone.position <= band) continue;
            band = tone.position + std::min(2*limit,coreWindow);
            if (++bands > (octaveEquivalent ? 8u : 7u)) return;
        }
        // Close inflections are still measured individually; try one root at the displayed cent precision.
        for (std::size_t next=0; next<tones.size();) {
            auto root = tones[next++];
            const double position = root.position;
            while (next < tones.size() && tones[next].position-position < .01) {
                if (tones[next].voice < root.voice) root = tones[next];
                ++next;
            }
            matchRoot(readings,voices,sounding,root,separateBass,result.missingMapping ? nullptr : common,
                      octaveEquivalent,flats,limit,coreWindow,namingEdo,describeStructure);
        }
    };
    findReadings(result,voicing,false,tolerance,false);
    const double alternateMargin = std::min(2., tolerance*.25);
    // A complete chord wins an exact tie. Only skip upper structures when even
    // a perfect one cannot reach the displayed readings.
    if (voicing.tones.size() >= 4 && std::ranges::none_of(result.candidates,[&](const auto &c) {
        return c.score + alternateMargin < coreWindow / 5. && fitsTightly(c);
    })) {
        const auto fullCount = result.candidates.size();
        findReadings(result,voicing,true,tolerance,false);
        const auto upper = std::span(result.candidates).subspan(fullCount);
        const auto endFull = result.candidates.begin()+fullCount;
        // If both templates predict the same upper notes, an out-of-core bass
        // alone cannot justify the more specific, full-chord name.
        const auto redundant = std::remove_if(result.candidates.begin(),endFull,[&](const auto &full) {
            if (std::abs(*full.residuals.front()) <= coreWindow) return false;
            return std::ranges::any_of(upper,[&](const auto &u) {
                return sameUpperTargets(full,u,octaveEquivalent);
            });
        });
        result.candidates.erase(redundant,endFull);
    }
    if (!intervalTitle.empty())
        std::erase_if(result.candidates,[&](const auto &c) {return c.maxError > intervalError+centsRoundoff;});
    if (result.candidates.empty()) {
        if (!intervalTitle.empty()) {
            result.symbol = std::move(intervalTitle);
            return result;
        }
        if (structureLimit>0. && (common->scale.mode=="measured" || tolerance<structureLimit)) {
            MicroChordResult descriptive;
            descriptive.rootMergeCents=common->edo ? std::min(defaultChordToleranceCents,540./common->edo) : defaultChordToleranceCents;
            findReadings(descriptive,voicing,false,structureLimit,true);
            if (voicing.tones.size()>=4) {
                if (common->scale.mode=="measured") {
                    const auto separated=measuredBassVoicing(voicing);
                    if (separated && separated->tones.size()>=4) findReadings(descriptive,*separated,true,structureLimit,true);
                } else findReadings(descriptive,voicing,true,structureLimit,true);
            }
            if (intervalStructure) {
                std::erase_if(descriptive.candidates,[&](const auto &c){return c.maxError>intervalError+centsRoundoff;});
            }
            const auto best=std::ranges::min_element(descriptive.candidates,{},readingOrder);
            if (best!=descriptive.candidates.end()) result.structure=std::move(*best);
            else result.structure=std::move(intervalStructure);
        }
        result.symbol = result.structure ? "≈ "+result.structure->symbol : compactNative(std::move(native),common,octaveEquivalent);
        return result;
    }
    // At equal fit use a conventional spelling first, then the lowest sounding representative of each root.
    std::ranges::stable_sort(result.candidates,{},readingOrder);
    const auto &best = result.candidates.front();
    const double cutoff = best.score + alternateMargin;
    const double preferredCutoff = cutoff + best.namingBias;
    // If the full reading needs the wider tolerance, keep independently supported
    // upper structures that already met the strict pitch and inter-voice limits.
    double upperCutoff = -1., upperPreferred = -1.;
    if (best.residuals.front() && !fitsTightly(best)) {
        const auto upper = std::ranges::find_if(result.candidates,[](const auto &c) {
            return !c.residuals.front() && fitsTightly(c);
        });
        if (upper != result.candidates.end()) {
            upperCutoff = upper->score + std::min(alternateMargin,defaultChordToleranceCents*.25);
            upperPreferred = upperCutoff + upper->namingBias;
        }
    }
    // An inflected extension may support the primary name. Give a second name
    // only when its own roles fit, and the primary doesn't explain the same
    // root and bass at least as well on every voice.
    auto alternatives = std::ranges::remove_if(std::span(result.candidates).subspan(1),[&](const auto &c) {
        if (!c.residuals.front() && c.score <= upperCutoff && c.score+c.namingBias <= upperPreferred && fitsTightly(c))
            return false;
        if (c.score > cutoff || c.score+c.namingBias > preferredCutoff || c.maxError > coreWindow) return true;
        double root = c.rootCents-best.rootCents;
        if (octaveEquivalent) root=std::remainder(root,1200.);
        if (std::abs(root) > centsRoundoff) return false;
        double largestLoss = 0.;
        for (std::size_t i=0; i<c.residuals.size(); ++i) {
            const auto a=c.residuals[i], b=best.residuals[i];
            if (a.has_value()!=b.has_value()) return false;
            if (!a) continue;
            const double loss=std::abs(*a)-std::abs(*b);
            if (loss < -.01) return false;
            largestLoss=std::max(largestLoss,loss);
        }
        return largestLoss > defaultChordToleranceCents;
    });
    result.candidates.resize(result.candidates.size()-alternatives.size());
    // Keep the actual residual of every doubling. Only consolidate equivalent readings
    // after each root has independently passed the role-by-role test.
    std::vector<MicroChordCandidate> distinct;
    for (auto &c : result.candidates) {
        const auto duplicate=std::ranges::find_if(distinct,[&](const auto &other) {
            double distance=c.rootCents-other.rootCents;
            if (octaveEquivalent) distance=std::remainder(distance,1200.);
            return c.id==other.id && std::abs(distance)<=result.rootMergeCents;
        });
        if (duplicate==distinct.end()) distinct.push_back(std::move(c));
        else if (c.rootVoice==voices.front().occurrence && std::llround(c.score*100.)==std::llround(duplicate->score*100.))
            *duplicate=std::move(c);
    }
    result.candidates=std::move(distinct);
    std::ranges::stable_sort(result.candidates,{},readingOrder);
    result.symbol = result.candidates.front().symbol;
    return result;
}
}
