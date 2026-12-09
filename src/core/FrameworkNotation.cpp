// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "core/FrameworkNotation.h"
#include <array>
#include <charconv>
#include <cstdio>
#include <tuple>

namespace cw {
namespace {
constexpr double pitchTolerance = .055; // Covers frequency entry rounded to hundredths of a Hz near middle C.
constexpr double midpointTolerance = 1e-8; // In cents, to absorb round-off at an exact midpoint.
constexpr std::string_view letters = "CDEFGAB";
constexpr int natural[] = {0, 2, 4, 5, 7, 9, 11};
constexpr int naturalFifths[] = {0, 2, 4, -1, 1, 3, 5};
constexpr std::array primes{2, 3, 5, 7, 11, 13};
constexpr std::array letterSteps{7, 11, 16, 20, 24, 26};
constexpr std::array semitoneSteps{12, 19, 28, 34, 41, 45};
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

std::string spelledNote(int letter, int alteration, int micro, int octave) {
    std::string name(1, letters[std::size_t(letter)]);
    appendAccidentals(name, alteration, "♯", "♭", "x");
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

struct RatioDegree {
    double cents = 0;
    int diatonic = 0, semitones = 0;
    std::string color;
};

std::optional<RatioDegree> ratioDegree(std::string_view token) {
    const auto parse = [](std::string_view part) {
        std::uint64_t value = 0;
        const auto [end, error] = std::from_chars(part.data(), part.data() + part.size(), value);
        return error == std::errc{} && end == part.data() + part.size() ? value : 0;
    };
    const auto slash = token.find('/');
    auto numerator = parse(token.substr(0, slash));
    auto denominator = slash == token.npos ? std::uint64_t{1} : parse(token.substr(slash + 1));
    if (!numerator || !denominator) return {};
    std::array<int, primes.size()> factors{};
    for (std::size_t i = 0; i < primes.size(); ++i) {
        const auto prime = std::uint64_t(primes[i]);
        for (; numerator % prime == 0; numerator /= prime) ++factors[i];
        for (; denominator % prime == 0; denominator /= prime) --factors[i];
    }
    if (numerator != 1 || denominator != 1) return {};
    RatioDegree degree;
    for (std::size_t i = 0; i < factors.size(); ++i) {
        degree.cents += 1200. * factors[i] * std::log2(double(primes[i]));
        degree.diatonic += factors[i] * letterSteps[i];
        degree.semitones += factors[i] * semitoneSteps[i];
    }
    constexpr std::array<std::string_view, 4> above{"y", "z", "1o", "3o"}, below{"g", "r", "1u", "3u"};
    for (int i = 3; i >= 0; --i) {
        const auto count = factors[std::size_t(i + 2)];
        if (std::abs(count) > 4) return {};
        for (int j = 0; j < std::abs(count); ++j) degree.color += (count > 0 ? above : below)[std::size_t(i)];
    }
    if (degree.color.empty()) degree.color = "w";
    return degree;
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

const auto &justFifthsColors() {
    // Section 5.11 maps a JI rung to the nearest 53-EDO step, then
    // uses that step's representative on the pure-fifth chain.
    static const auto colors = [] {
        std::array<std::string, justFifthsCount> result;
        for (const auto ratio : colorRatios) {
            if (const auto degree = ratioDegree(ratio))
                result[justFifthsStep(degree->cents)] = degree->color;
        }
        return result;
    }();
    return colors;
}

int fifth(int edo) {
    const int sizing = edo == 6 ? 12 : edo == 8 ? 16 : edo;
    // Chapter 5.14 gives 13 and 18 the alternate, narrower fifth.
    if (edo == 13) return 7;
    if (edo == 18) return 10;
    return int(std::lround(sizing * std::log2(1.5)));
}

struct Spelling { int letter = 0, alteration = 0, micro = 0, octave = 0; };
Spelling edoSpelling(int step, int edo, bool flats) {
    const auto generator = fifth(edo);
    const auto sizing = edo == 6 ? 12 : edo == 8 ? 16 : edo;
    const auto target = step * (sizing / edo);
    const auto sharp = 7 * generator - 4 * sizing;
    Spelling best;
    auto rank = std::tuple{100, 100, 100, 100};
    for (int letter = 0; letter < 7; ++letter) {
        for (int alteration = -3; alteration <= 3; ++alteration) {
            const int tone = naturalFifths[letter] * generator -
                quotient(naturalFifths[letter] * 7, 12) * sizing + alteration * sharp;
            const int octave = quotient(target - tone + sizing / 2, sizing);
            const int micro = target - tone - octave * sizing;
            const auto preference = alteration ? (flats ? alteration > 0 : alteration < 0)
                                               : (flats ? micro > 0 : micro < 0);
            const auto score = std::tuple{std::abs(alteration) + std::abs(micro),
                int(preference), std::abs(alteration), std::abs(micro)};
            if (score < rank) {
                best = {letter, alteration, micro, octave};
                rank = score;
            }
        }
    }
    return best;
}

const Spelling &edoName(int degree, int edo, bool flats) {
    if (edo == 22) {
        // The two enharmonic conventions in Figures 5.5.4 and 5.5.5.
        static constexpr Spelling flatNames[] = {
            {0,0,0}, {1,-1,0}, {1,-1,1}, {1,0,-1}, {1,0,0}, {2,-1,0}, {2,-1,1}, {2,0,-1}, {2,0,0},
            {3,0,0}, {4,-1,0}, {4,-1,1}, {4,0,-1}, {4,0,0}, {5,-1,0}, {5,-1,1}, {5,0,-1}, {5,0,0},
            {6,-1,0}, {6,-1,1}, {6,0,-1}, {6,0,0}
        };
        static constexpr Spelling sharpNames[] = {
            {0,0,0}, {0,0,1}, {0,1,-1}, {0,1,0}, {1,0,0}, {1,0,1}, {1,1,-1}, {1,1,0}, {2,0,0},
            {3,0,0}, {3,0,1}, {3,1,-1}, {3,1,0}, {4,0,0}, {4,0,1}, {4,1,-1}, {4,1,0}, {5,0,0},
            {5,0,1}, {5,1,-1}, {5,1,0}, {6,0,0}
        };
        return (flats ? flatNames : sharpNames)[degree];
    }
    using Table = std::array<std::array<std::array<Spelling, 72>, 2>, 73>;
    static const auto table = [] {
        Table result{};
        for (int sizing = 5; sizing <= 72; ++sizing)
            for (int preferFlats = 0; preferFlats < 2; ++preferFlats)
                for (int step = 0; step < sizing; ++step)
                    result[sizing][preferFlats][step] = edoSpelling(step, sizing, bool(preferFlats));
        return result;
    }();
    return table[edo][std::size_t(flats)][degree];
}

std::optional<std::uint32_t> referenceEdoColor(int step, int edo) {
    const auto fromProfile = [&](std::string_view profile) {
        const char symbol = profile[std::size_t(step)];
        switch (symbol) {
        case 'o': return colorRgb("1o");
        case 'u': return colorRgb("1u");
        case 'h': return colorRgb("3o");
        case 'd': return colorRgb("3u");
        case 'c': return colorRgb("zg");
        case 't': return colorRgb("ry");
        default: return colorRgb(profile.substr(std::size_t(step), 1));
        }
    };
    // Part V figures 5.4.4 and 5.5.8, and tables 5.10.1, 5.10.3–4,
    // 5.10.6–7 and 5.11.1. Choose one representative when a step has
    // several JI readings.
    switch (edo) {
    case 12: return fromProfile("wgwgywtwgyzy");
    case 17: return fromProfile("wzurzorwouwzhrzor");
    case 19: return fromProfile("wzgyrgyrwctwrgyzgyr");
    case 22: return fromProfile("wzgywzgyrwgcywzgyrzgyr");
    case 24: return fromProfile("woguyrgoyrwoyuwrghyzgoyu");
    case 26: return fromProfile("woguyrzgyrzwotuwrzhyrzgoyu");
    case 27: return fromProfile("wochyrzgoyrwoctuwzghyrzgdtu");
    case 31: return fromProfile("wozguyrzgoyrzwoctuwrzghyrzgoyru");
    default: break;
    }
    static const auto catalog = [] {
        std::vector<RatioDegree> result;
        for (const auto ratio : colorRatios)
            if (auto degree = ratioDegree(ratio)) result.push_back(std::move(*degree));
        for (const auto ratio : {"9/8", "27/16", "16/9"})
            if (auto degree = ratioDegree(ratio)) result.push_back(std::move(*degree));
        return result;
    }();
    const auto target = step * 1200. / edo;
    const RatioDegree *nearest = nullptr;
    auto distance = 600. / edo;
    for (const auto &degree : catalog) {
        const auto error = std::abs(std::remainder(degree.cents - target, 1200.));
        if (error < distance) { distance = error; nearest = &degree; }
    }
    return nearest ? colorRgb(nearest->color) : std::nullopt;
}

std::optional<std::uint32_t> edoColor(int step, int edo) {
    static const auto colors = [] {
        std::array<std::array<std::optional<std::uint32_t>, 72>, 73> result{};
        for (int division = 5; division <= 72; ++division)
            for (int i = 0; i < division; ++i) result[division][i] = referenceEdoColor(i, division);
        return result;
    }();
    return colors[edo][step];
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
                                     std::optional<int> tonicMidi)
    : reference_(reference), tonicLog2_(std::log2(reference) + scale.rootCents / 1200.),
      tonicMidi_(tonicMidi.value_or(int(std::lround(69. + scale.rootCents / 100.)))),
      tonicLetter_(int(letters.find(pitchClassName(tonicMidi_, flats)[0]))), edo_(edo), flats_(flats) {
    if (scale.keyboardMapping) { edo_ = 0; return; }
    if (edo_) return;
    if (scale.intervals.empty()) return;
    const auto &period = scale.intervals.back();
    if (const auto octave = ratioDegree(period)) {
        if (std::abs(octave->cents - 1200.) > pitchTolerance) return;
    } else {
        double cents = 0.;
        const auto [end, error] = std::from_chars(period.data(), period.data() + period.size(), cents);
        if (period.find('.') == period.npos || error != std::errc{} || end != period.data() + period.size() ||
            std::abs(cents - 1200.) > pitchTolerance) return;
    }
    const bool usePresetPalette = std::ranges::equal(scale.intervals, colorRatios);
    static const auto justFifths = chromaticJustFifths();
    const bool useJustFifthsPalette = scale.intervals == justFifths.intervals;
    degrees_.push_back({0., 0, 0, "w", white});
    for (std::size_t i = 0; i + 1 < scale.intervals.size(); ++i) {
        auto degree = ratioDegree(scale.intervals[i]);
        if (!degree) continue;
        const int octaves = int(std::floor((degree->cents + 1e-9) / 1200.));
        if (useJustFifthsPalette) {
            const auto &color = justFifthsColors()[justFifthsStep(degree->cents)];
            if (!color.empty()) degree->color = color;
        }
        auto rgb = colorRgb(degree->color);
        if (usePresetPalette) rgb = colorScalePalette[i + 1];
        if (useJustFifthsPalette) rgb = justFifthsDegreeColors[justFifthsStep(degree->cents)];
        degrees_.push_back({degree->cents - octaves * 1200., degree->diatonic - octaves * 7,
                            degree->semitones - octaves * 12, std::move(degree->color), rgb});
    }
    std::stable_sort(degrees_.begin(), degrees_.end(), [](const auto &a, const auto &b) { return a.cents < b.cents; });
}

FrameworkPitchLabel FrameworkNotation::label(double hz) const {
    if (!std::isfinite(hz) || hz <= 0) throw std::invalid_argument("Invalid pitch label frequency");
    const auto nearTonic = (std::log2(hz) - tonicLog2_) * 1200.;
    if (edo_ >= 5 && edo_ <= 72) {
        const auto stepSize = 1200. / edo_;
        const int lowerStep = int(std::floor(nearTonic / stepSize));
        const int steps = lowerStep + (nearTonic - lowerStep * stepSize > .5 * stepSize + midpointTolerance);
        const auto sizing = edo_ == 6 ? 12 : edo_ == 8 ? 16 : edo_;
        const auto generator = fifth(edo_);
        const auto sharp = 7 * generator - 4 * sizing;
        const int alteration = wrap(tonicMidi_, 12) - natural[tonicLetter_];
        const int tonic = naturalFifths[tonicLetter_] * generator -
            quotient(naturalFifths[tonicLetter_] * 7, 12) * sizing + alteration * sharp;
        const int target = steps + int(std::lround(double(tonic) * edo_ / sizing));
        const auto &spelling = edoName(wrap(target, edo_), edo_, flats_);
        const int octave = quotient(tonicMidi_, 12) - 1 + quotient(target, edo_) + spelling.octave;
        return labelWithOffset(spelledNote(spelling.letter, spelling.alteration, spelling.micro, octave),
                               nearTonic - steps * stepSize, edoColor(wrap(steps, edo_), edo_));
    } else if (!degrees_.empty()) {
        int repetition = int(std::floor(nearTonic / 1200.));
        const auto interval = nearTonic - repetition * 1200.;
        const auto upper = std::ranges::upper_bound(degrees_, interval, {}, &Degree::cents);
        const auto lower = std::prev(upper); // The unison is always present.
        const auto upperCents = upper == degrees_.end() ? 1200. : upper->cents;
        auto nearest = lower;
        auto offset = interval - lower->cents;
        if (upperCents - interval + midpointTolerance < offset) {
            offset = interval - upperCents;
            if (upper == degrees_.end()) {
                nearest = degrees_.begin();
                ++repetition;
            } else nearest = upper;
        }
        const int diatonic = quotient(tonicMidi_, 12) * 7 + tonicLetter_ + repetition * 7 + nearest->diatonic;
        const int letter = wrap(diatonic, 7), octave = quotient(diatonic, 7);
        const int semitones = tonicMidi_ + repetition * 12 + nearest->semitones;
        const int alteration = semitones - (natural[letter] + octave * 12);
        return labelWithOffset(nearest->color + spelledNote(letter, alteration, 0, octave - 1), offset, nearest->rgb);
    }
    return {describePitch(hz, reference_, flats_).name, {}};
}

TuningScale chromaticColorJustScale() {
    return {"just", "31-tone color just intonation", {colorRatios.begin(), colorRatios.end()}, -900.};
}

TuningScale chromaticJustFifths() {
    // Section 5.11: tune the centered extended-Pythagorean fifth chain justly.
    constexpr int count = justFifthsCount;
    TuningScale scale{"just", "53-tone just fifths", {}, -900.};
    std::vector<std::pair<double, std::string>> ratios;
    for (int steps = -count / 2; steps < (count + 1) / 2; ++steps) {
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
} // namespace cw
