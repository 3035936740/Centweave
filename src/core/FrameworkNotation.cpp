// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "core/FrameworkNotation.h"
#include "core/WartNotation.h"
#include "core/TuningRatio.h"
#include <algorithm>
#include <array>
#include <charconv>
#include <cstdio>
#include <numeric>
#include <ranges>
#include <tuple>

namespace cw {
namespace {
constexpr double pitchTolerance = .055; // Covers frequency entry rounded to hundredths of a Hz near middle C.
constexpr double midpointTolerance = 1e-8; // In cents, to absorb round-off at an exact midpoint.
constexpr std::string_view letters = "CDEFGAB";
constexpr int natural[] = {0, 2, 4, 5, 7, 9, 11};
constexpr int naturalFifths[] = {0, 2, 4, -1, 1, 3, 5};
// Table 5.11.1's representative ratios, one color per row. The unison
// is implicit in a Scala scale and the final 2/1 specifies its period.
constexpr std::array colorRatios{
    "33/32", "28/27", "16/15", "12/11", "10/9", "8/7", "7/6", "6/5", "11/9", "5/4",
    "9/7", "21/16", "4/3", "11/8", "7/5", "10/7", "16/11", "3/2", "32/21", "14/9",
    "8/5", "13/8", "5/3", "12/7", "7/4", "9/5", "11/6", "15/8", "27/14", "64/33", "2/1"
};
constexpr auto white = 0xf0eee9u, red = 0xee6d56u, blue = 0x6f94edu;
constexpr auto green = 0x7cce50u, gray = 0x9da4afu, yellow = 0xf1d549u;
// Display colors for the 31-tone preset, in ascending order from the tonic.
constexpr std::array colorScalePalette{
    white,
    red, blue, green, gray, yellow,
    red, blue, green, gray, yellow,
    red, blue, green, gray,
    blue, green, gray, yellow,
    red, blue, green, gray, yellow,
    red, blue, green, gray, yellow,
    red, blue
};
static_assert(colorScalePalette.size() == colorRatios.size());
int wrap(int value, int period) {
    const auto remainder = value % period;
    return remainder < 0 ? remainder + period : remainder;
}
int quotient(int value, int period) { return (value - wrap(value, period)) / period; }

void appendAccidentals(std::string &name, int value, std::string_view positive, std::string_view negative,
                       std::string_view doubled = {}) {
    if (value == 0) return;
    const auto symbol = value > 0 ? positive : negative;
    const auto count = std::abs(value);
    if (count == 2 && value > 0 && !doubled.empty()) name += doubled;
    else for (int i = 0; i < count; ++i) name += symbol;
}

std::string baseName(int letter,int alteration) {
    std::string name(1, letters[std::size_t(letter)]);
    // Avoid constructing unbounded accidental strings for distant custom bases.
    if(std::abs(alteration)>256)
        return name+(alteration>0?"(♯×":"(♭×")+std::to_string(std::abs(alteration))+")";
    appendAccidentals(name, alteration, "♯", "♭", "x");
    return name;
}
std::string spelledNote(int letter, int alteration, int micro, int octave) {
    auto name=baseName(letter,alteration);
    appendAccidentals(name, micro, "^", "v");
    name += std::to_string(octave);
    return name;
}

std::optional<std::uint32_t> colorRgb(std::string_view color) {
    // Hues from Figures 5.5.7 and 5.11.1, lightened for small text in the roll.
    if (color == "w") return white;
    if (color == "y") return yellow;
    if (color == "g") return green;
    if (color == "z") return blue;
    if (color == "r") return red;
    if (color == "1o" || color == "1u") return 0xb391e3;
    if (color == "3o") return 0x78d5a0;
    if (color == "3u") return 0x60b8ba;
    if (color == "zg") return 0x57cbd9;
    if (color == "ry") return 0xf19857;
    return {};
}

// Table 3.7.3 spells prime rungs by their octave-reduced size.
// Retain the existing P4 / M6 alternatives for 11/8 and 13/8 (Table 3.7.2).
struct RatioDegree {
    double cents=0;
    int diatonic=0, semitones=0;
    std::map<int,int> colors;
};

std::optional<RatioDegree> ratioDegree(std::string_view token) {
    auto ratio=parseTuningRatio(token);
    if (!ratio) return {};
    RatioDegree degree;
    degree.cents=1200.*(std::log2(double(ratio->numerator))-std::log2(double(ratio->denominator)));
    const auto add=[&](int prime,int exponent) {
        if (!exponent) return;
        const int octaves=int(std::log2(double(prime)));
        const double cents=(std::log2(double(prime))-octaves)*1200.;
        int key=int(std::lround(cents/100.));
        if (prime==11) key=5;
        if (prime==13) key=9;
        constexpr int lettersByKey[]{0,1,1,2,2,3,3,4,5,5,6,6,7};
        const int letter=key==6 && cents>=600. ? 4 : lettersByKey[key];
        degree.diatonic+=(octaves*7+letter)*exponent;
        degree.semitones+=(octaves*12+key)*exponent;
        if (prime>3) degree.colors[prime]=exponent;
    };
    auto [n,d]=*ratio;
    for (int prime : tuningPrimes()) {
        if (std::uint64_t(prime)*prime>std::max(n,d)) break;
        int e=0;
        while (n%prime==0) {++e;n/=prime;}
        while (d%prime==0) {--e;d/=prime;}
        add(prime,e);
    }
    if (n>maxRatioPresetPrime || d>maxRatioPresetPrime) return {};
    if (n>1) add(int(n),1);
    if (d>1) add(int(d),-1);
    return degree;
}

void addColors(std::map<int,int> &to,const std::map<int,int> &from,int repetitions) {
    for (auto [p,e] : from) if ((to[p]+=e*repetitions)==0) to.erase(p);
}

std::pair<std::string,std::uint32_t> ratioColor(const std::map<int,int> &factors) {
    std::string prefix;
    unsigned sums[3]{}, weight=0;
    for (auto [p,e] : std::views::reverse(factors)) {
        const auto count=unsigned(std::abs(e));
        const char sign=p==5?(e>0?'y':'g'):p==7?(e>0?'z':'r'):(e>0?'o':'u');
        std::string base;
        if (p>7) base=p==11?"1":p==13?"3":std::to_string(p);
        base+=sign;
        prefix+=base;
        if (count==2) prefix+=sign;
        if (count>2) prefix+=std::to_string(count);
        const auto rgb=colorRgb(base).value_or(gray);
        weight+=count;
        for (int i=0;i<3;++i) sums[i]+=((rgb>>(8*i))&255)*count;
    }
    if (!weight) return {"w",white};
    return {prefix,colorRgb(prefix).value_or((sums[2]/weight<<16)|(sums[1]/weight<<8)|(sums[0]/weight))};
}

constexpr int justFifthsCount = 53;
constexpr std::array justFifthsPalette{
    white, red, blue, 0x568f42u, 0x78d5a0u, yellow, 0xf19857u, 0x57cbd9u, green
};
constexpr std::array justFifthsBands{9, 9, 9, 4, 9, 9, 4};
constexpr auto justFifthsDegreeColors = [] {
    std::array<std::uint32_t, justFifthsCount> colors{};
    std::size_t degree = 0;
    for (const auto length : justFifthsBands)
        for (int i = 0; i < length; ++i) colors.at(degree++) = justFifthsPalette.at(i);
    return colors;
}();
static_assert(justFifthsDegreeColors.back() != 0);

int justFifthsStep(double cents) {
    return wrap(int(std::lround(cents * justFifthsCount / 1200.)), justFifthsCount);
}

int naturalStep(int letter, int edo, int fifth) {
    return naturalFifths[letter] * fifth - quotient(naturalFifths[letter] * 7, 12) * edo;
}

EdoSpelling fifthBase(int coordinate) {
    const int alteration=quotient(coordinate+1,7);
    const int letter=wrap(coordinate*4,7);
    return {letter,alteration};
}

// The ordinary keyboard keeps its conventional enharmonics. Only a
// user-defined window restricts which side of the chain is available.
std::vector<EdoSpelling> edoSpellings(int edo, int fifth, bool flats) {
    const int alteration = flats ? -1 : 1;
    const int sharpSteps = 7 * fifth - 4 * edo;
    struct Anchor { int step, letter, alteration; };
    std::array<Anchor, 7> naturals;
    for (int letter = 0; letter < 7; ++letter)
        naturals[letter] = {naturalStep(letter, edo, fifth), letter, 0};
    std::vector<EdoSpelling> result(edo);
    int remaining = edo;
    const auto insert = [&](const Anchor &base, int arrows) {
        const int absoluteStep = base.step + arrows;
        auto &slot = result[wrap(absoluteStep, edo)];
        if (slot.letter >= 0) return;
        slot = {base.letter, base.alteration, arrows, -quotient(absoluteStep, edo)};
        --remaining;
    };
    for (const auto &base : naturals) insert(base, 0);
    // Sharp-1 and flat-1 need no arrows. Use the fewest accidentals and
    // break ties by preference, including when a sharp lowers the pitch.
    // https://en.xen.wiki/w/Ups_and_downs_notation
    if (std::abs(sharpSteps) == 1) {
        for (int distance = 1; remaining; ++distance)
            for (int sign : {alteration, -alteration})
                for (const auto &base : naturals)
                    insert({base.step + sign * distance * sharpSteps, base.letter, sign * distance}, 0);
        return result;
    }

    std::vector<Anchor> preferred;
    const auto addAccidentals = [&](int sign) {
        const int offset = sign * sharpSteps;
        if (!offset) return;
        for (const auto &base : naturals) {
            // Do not jump over another natural to reach an accidental.
            const bool crossesNatural = std::ranges::any_of(naturals, [&](const Anchor &a) {
                const int distance = wrap(offset < 0 ? base.step - a.step : a.step - base.step, edo);
                return distance > 0 && distance < std::abs(offset);
            });
            if (crossesNatural) continue;
            const Anchor accidental{base.step + offset, base.letter, sign};
            insert(accidental, 0);
            if (sign == alteration) preferred.push_back(accidental);
        }
    };
    const auto addArrows = [&](const auto &anchors, int distance) {
        for (const auto &base : anchors) {
            insert(base, distance);
            insert(base, -distance);
        }
    };
    // Preserve the one-arrow alternative to a non-preferred accidental
    // (17-EDO C^ / Db), but prefer a plain Db to C#^ in 31-EDO.
    addAccidentals(alteration);
    addArrows(naturals, 1);
    addAccidentals(-alteration);
    addArrows(preferred, 1);
    for (int distance = 2; remaining; ++distance) {
        addArrows(naturals, distance);
        addArrows(preferred, distance);
    }
    return result;
}

std::vector<EdoSpelling> chainSpellings(int edo,int fifth,bool flats,FifthRange range) {
    // Plain notes form a chain of fifths. Seven fifths minus four octaves
    // is a signed accidental, whereas each arrow is always one EDO step.
    // https://en.xen.wiki/w/Ups_and_downs_notation
    const FifthChain chain{edo,fifth};
    const auto window=chain.resolve(range,flats);
    struct Anchor {int step,letter,alteration;};
    std::vector<Anchor> bases;
    for(int k=window.first();k<=window.last();++k) {
        const auto base=fifthBase(k);
        bases.push_back({naturalStep(base.letter,edo,fifth)+base.alteration*chain.sharpSteps(),
                         base.letter,base.alteration});
    }
    // When a cycle repeats early, keep the simplest representative. An
    // explicitly selected origin wins at its own degree (e.g. 25 EDO).
    const auto origin=fifthBase(window.origin);
    std::stable_sort(bases.begin(),bases.end(),[&](const Anchor &a,const Anchor &b) {
        const auto rank=[&](const Anchor &base) {
            const bool chosen=base.letter==origin.letter && base.alteration==origin.alteration;
            return std::tuple{!chosen,std::abs(base.alteration),base.letter};
        };
        return rank(a)<rank(b);
    });
    std::vector<EdoSpelling> result(edo);
    int remaining=edo;
    const auto insert=[&](const Anchor &base,int arrows) {
        const int step=base.step+arrows;
        auto &slot=result[wrap(step,edo)];
        if(slot.letter>=0)return;
        slot={base.letter,base.alteration,arrows,-quotient(step,edo)};
        --remaining;
    };
    // Fill exact notes first, then residual steps. This keeps x / bb on
    // extended chains and uses e.g. #v for one step below a sharp. A
    // one-step sharp or flat fills the entire octave in the first pass.
    for(int distance=0;remaining && distance<=edo/2;++distance)
        for(const auto &base:bases) {
            insert(base,distance);
            if(distance)insert(base,-distance);
        }
    return result;
}

EdoSpelling requestedSpelling(std::string_view name, int target, int edo, int fifth) {
    const auto letter = letters.find(name.front());
    if (letter == letters.npos || name.size() > 128) throw std::invalid_argument("Invalid note spelling");
    name.remove_prefix(1);
    int alteration = 0;
    while (!name.empty()) {
        if (name.starts_with("♯")) { ++alteration; name.remove_prefix(std::string_view("♯").size()); }
        else if (name.starts_with("♭")) { --alteration; name.remove_prefix(std::string_view("♭").size()); }
        else {
            switch (name.front()) {
            case '#': ++alteration; break;
            case 'b': --alteration; break;
            case 'x': alteration += 2; break;
            default: throw std::invalid_argument("Invalid note spelling");
            }
            name.remove_prefix(1);
        }
    }
    const int delta = target - naturalStep(int(letter), edo, fifth) - alteration * (7 * fifth - 4 * edo);
    const int octave = quotient(delta + edo / 2, edo);
    return {int(letter), alteration, delta - octave * edo, octave};
}

FrameworkPitchLabel labelWithOffset(std::string name, double cents, std::optional<std::uint32_t> rgb) {
    if (std::abs(cents) <= pitchTolerance) return {std::move(name), rgb};
    char suffix[32];
    std::snprintf(suffix, sizeof(suffix), " %+.2f cent", cents);
    name += suffix;
    return {std::move(name), {}};
}
} // namespace

FrameworkNotation::FrameworkNotation(const TuningScale &scale, int edo, double reference, bool flats,
                                     std::optional<int> tonicMidi, std::string_view wart)
    : reference_(reference), tonicLog2_(std::log2(reference) + scale.rootCents / 1200.),
      tonicMidi_(tonicMidi.value_or(int(std::lround(69. + scale.rootCents / 100.)))),
      tonicLetter_(int(letters.find(pitchClassName(tonicMidi_, flats)[0]))), edo_(edo), flats_(flats) {
    if (scale.keyboardMapping || (scale.mode=="edo" && !scale.equalPeriod.empty())) { edo_ = 0; return; }
    if (!scale.periodic()) edo_=0;
    if (edo_) {
        const auto val = edoNotationVal(edo, wart);
        if (!val) throw std::invalid_argument("Enter a wart for this EDO with the same octave mapping.");
        fifthSteps_ = val->fifth();
        if (edo >= 1 && edo <= 72) spellings_ = edoSpellings(edo, fifthSteps_, flats);
        return;
    }
    if (scale.intervals.empty()) return;
    if (scale.periodic()) {
        const auto &period = scale.intervals.back();
        const auto repeat=ratioDegree(parseTuningPeriod(period)==TuningRatio{2,1}?"2/1":period);
        if (!repeat || repeat->cents<1.) return;
        periodCents_=repeat->cents;
        periodDiatonic_=repeat->diatonic;
        periodSemitones_=repeat->semitones;
        periodColors_=repeat->colors;
    } else {
        if (!supportsRatioNotation(scale)) return;
        periodCents_=0.; // Absolute offsets, including the final ratio.
    }
    const bool usePresetPalette = scale.periodic() && std::ranges::equal(scale.intervals, colorRatios);
    static const auto justFifths = chromaticJustFifths();
    const bool useJustFifthsPalette = scale.periodic() && scale.intervals == justFifths.intervals;
    degrees_.push_back({0., 0, 0, "w", white});
    for (std::size_t i = 0; i + scale.periodic() < scale.intervals.size(); ++i) {
        auto degree = ratioDegree(scale.intervals[i]);
        if (!degree) continue;
        const int periods=scale.periodic()?int(std::floor(degree->cents/periodCents_)):0;
        addColors(degree->colors,periodColors_,-periods);
        auto [prefix,rgb]=ratioColor(degree->colors);
        if (usePresetPalette) rgb = colorScalePalette[i + 1];
        if (useJustFifthsPalette) rgb = justFifthsDegreeColors[justFifthsStep(degree->cents)];
        degrees_.push_back({degree->cents-periods*periodCents_, degree->diatonic-periods*periodDiatonic_,
                            degree->semitones-periods*periodSemitones_, std::move(prefix), rgb,std::move(degree->colors)});
    }
    std::stable_sort(degrees_.begin(), degrees_.end(), [](const auto &a, const auto &b) { return a.cents < b.cents; });
}

std::string fifthBaseName(int coordinate) {
    const auto base=fifthBase(coordinate);
    return baseName(base.letter,base.alteration);
}
int fifthCoordinate(int pitchClass,bool flats) {
    // The twelve selectable spellings run F..A# or B..Gb. Do not fold
    // the signed coordinate modulo 12 when applying an EDO's fifth.
    const int first=flats?-6:-1;
    return first+wrap(wrap(pitchClass,12)*7-first,12);
}
int fifthPitchClass(int coordinate) {
    return wrap(coordinate,12)*7%12;
}
FifthRange FifthRange::oriented(bool flats) const {
    if(!valid())throw std::invalid_argument("Invalid fifth-chain range");
    // The selector pairs F# and Gb, etc. Reversing its direction should
    // also reverse its span, without treating the pair as a single pitch.
    if(flats?origin>5:origin<-1)
        return {fifthCoordinate(fifthPitchClass(origin),flats),up,down};
    return *this;
}
int FifthChain::cycle() const {return edo/std::gcd(edo,fifth);}
int FifthChain::maxLength() const {
    // A null sharp reduces every accidental back to its natural letter.
    return sharpSteps()?edo:7;
}
FifthRange FifthChain::defaults(bool flats) const {
    if(edo<8 || !sharpSteps())return {0,1,5};
    const int count=singleStep()?edo:std::min(12,edo);
    return flats?FifthRange{0,count-6,5}:FifthRange{0,1,count-2};
}
FifthRange FifthChain::resolve(FifthRange requested,bool flats) const {
    requested=requested.oriented(flats);
    if(edo<8)return defaults(flats);
    int origin=requested.origin;
    if(!sharpSteps())origin=wrap(origin+1,7)-1;
    const int length=singleStep()?edo:std::min(requested.length(),maxLength());
    // Keep the pivot inside the window. Shrink or extend the outer end
    // first, never crossing F towards flats or B towards sharps.
    const int down=flats?length-1-std::min({requested.up,5-origin,length-1})
                        :std::min({requested.down,origin+1,length-1});
    if(!sharpSteps()) {
        const int naturalDown=std::clamp(down,std::max(0,length-1-(5-origin)),origin+1);
        return {origin,naturalDown,length-1-naturalDown};
    }
    return {origin,down,length-1-down};
}
void FrameworkNotation::setArrowBases(FifthRange range) {
    if(!range.valid() || spellings_.empty())throw std::invalid_argument("Invalid fifth-chain range");
    if(edo_>=8)spellings_=chainSpellings(edo_,fifthSteps_,flats_,range);
}

EdoSpelling FrameworkNotation::edoSpelling(int step, std::string_view preferredNote) const {
    if (spellings_.empty()) throw std::invalid_argument("No EDO notation for this grid");
    const int alteration = wrap(tonicMidi_, 12) - natural[tonicLetter_];
    const int tonic = naturalStep(tonicLetter_, edo_, fifthSteps_) + alteration * (7 * fifthSteps_ - 4 * edo_);
    const auto absolute = std::int64_t(step) + tonic;
    const int degree = wrap(int(absolute % edo_), edo_);
    const auto spelling = preferredNote.empty() ? spellings_[degree] :
        requestedSpelling(preferredNote, degree, edo_, fifthSteps_);
    const int octave = quotient(tonicMidi_, 12) - 1 + int((absolute - degree) / edo_) + spelling.octave;
    return {spelling.letter,spelling.alteration,spelling.micro,octave};
}
std::string FrameworkNotation::edoStepName(int step, std::string_view preferredNote) const {
    const auto s=edoSpelling(step,preferredNote);
    return spelledNote(s.letter,s.alteration,s.micro,s.octave);
}

FrameworkPitchLabel FrameworkNotation::label(double hz) const {
    if (!std::isfinite(hz) || hz <= 0) throw std::invalid_argument("Invalid pitch label frequency");
    const auto nearTonic = (std::log2(hz) - tonicLog2_) * 1200.;
    if (!spellings_.empty()) {
        const auto stepSize = 1200. / edo_;
        const int lowerStep = int(std::floor(nearTonic / stepSize));
        const int steps = lowerStep + (nearTonic - lowerStep * stepSize > .5 * stepSize + midpointTolerance);
        const auto s=edoSpelling(steps);
        const double offset=nearTonic-steps*stepSize;
        auto label=labelWithOffset(spelledNote(s.letter,s.alteration,s.micro,s.octave),offset,{});
        label.nominal=letters[s.letter];label.period=s.octave;label.alteration=s.alteration;
        label.arrows=s.micro;label.natural=!s.alteration && !s.micro;label.frequency=hz;label.offsetCents=offset;
        return label;
    } else if (!degrees_.empty()) {
        const bool repeating=periodCents_>0.;
        if (!repeating && degrees_.size()>1) {
            const auto last=degrees_.back().cents;
            if (nearTonic<-.5*degrees_[1].cents ||
                nearTonic>last+.5*(last-degrees_[degrees_.size()-2].cents))
                return {describePitch(hz, reference_, flats_).name, {}};
        }
        int repetition = repeating?int(std::floor(nearTonic / periodCents_)):0;
        const auto interval = repeating?std::clamp(nearTonic - repetition * periodCents_,0.,periodCents_)
                                       :std::max(0.,nearTonic);
        const auto upper = std::ranges::upper_bound(degrees_, interval, {}, &Degree::cents);
        const auto lower = std::prev(upper); // The unison is always present.
        const auto upperCents = upper == degrees_.end() ? periodCents_ : upper->cents;
        auto nearest = lower;
        auto offset = (repeating?interval:nearTonic) - lower->cents;
        if ((repeating || upper!=degrees_.end()) && upperCents - interval + midpointTolerance < offset) {
            offset = interval - upperCents;
            if (upper == degrees_.end()) {
                nearest = degrees_.begin();
                ++repetition;
            } else nearest = upper;
        }
        const int diatonic = quotient(tonicMidi_, 12) * 7 + tonicLetter_ + repetition * periodDiatonic_ + nearest->diatonic;
        const int letter = wrap(diatonic, 7), octave = quotient(diatonic, 7);
        const int semitones = tonicMidi_ + repetition * periodSemitones_ + nearest->semitones;
        const int alteration = semitones - (natural[letter] + octave * 12);
        auto prefix=nearest->color;
        auto color=nearest->rgb;
        if (repetition && !periodColors_.empty()) {
            auto factors=nearest->factors;
            addColors(factors,periodColors_,repetition);
            auto combined=ratioColor(factors);
            prefix=std::move(combined.first);color=combined.second;
        }
        auto label=labelWithOffset(prefix+spelledNote(letter,alteration,0,octave-1),offset,color);
        label.nominal=letters[letter];label.period=octave-1;label.alteration=alteration;
        label.natural=alteration==0 && prefix=="w";label.frequency=hz;label.offsetCents=offset;
        return label;
    }
    return {describePitch(hz, reference_, flats_).name, {}};
}

bool supportsRatioNotation(const TuningScale &scale) {
    if (scale.mode=="edo" || scale.keyboardMapping || scale.intervals.empty()) return false;
    auto end=scale.intervals.end();
    if (scale.periodic()) {
        const auto period=parseTuningPeriod(*--end);
        if (!period || 1200.*std::log2(period->value())<1. || tuningRatioLimit(*period)>maxRatioPresetPrime)
            return false;
    }
    return std::all_of(scale.intervals.begin(),end,[](const auto &interval) {
            const auto ratio=parseTuningRatio(interval);
            return ratio && tuningRatioLimit(*ratio)<=maxRatioPresetPrime;
        });
}

TuningScale chromaticColorJustScale() {
    return {"just", "31-tone color just intonation", {colorRatios.begin(), colorRatios.end()}, -900.};
}

static TuningScale pureFifthChain(std::string name,int first,int last) {
    TuningScale scale{"just", std::move(name), {}, -900.};
    std::vector<std::pair<double, std::string>> ratios;
    for (int steps = first; steps <= last; ++steps) {
        if (steps == 0) continue;
        std::uint64_t numerator = 1, denominator = 1;
        for (int i = 0; i < std::abs(steps); ++i) {
            numerator *= steps > 0 ? 3 : 2;
            denominator *= steps > 0 ? 2 : 3;
        }
        while (numerator < denominator) numerator *= 2;
        while (numerator >= denominator * 2) denominator *= 2;
        while (numerator % 2 == 0 && denominator % 2 == 0) { numerator /= 2; denominator /= 2; }
        ratios.emplace_back(double(numerator) / double(denominator),
                            std::to_string(numerator) + "/" + std::to_string(denominator));
    }
    std::ranges::sort(ratios, {}, &std::pair<double, std::string>::first);
    for (auto &entry : ratios) scale.intervals.push_back(std::move(entry.second));
    scale.intervals.push_back("2/1");
    return scale;
}
TuningScale chromaticJustFifths() {
    // Section 5.11: centered extended chain of pure fifths.
    return pureFifthChain("53-tone just fifths",-justFifthsCount/2,justFifthsCount/2);
}
TuningScale ascendingPythagoreanScale() {
    return pureFifthChain("Pythagorean (13-note ascending fifth chain)",0,12);
}
TuningScale justFifths41() {
    return pureFifthChain("41-tone just fifths (centered)",-20,20);
}
} // namespace cw
