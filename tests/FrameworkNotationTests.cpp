// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "core/FrameworkNotation.h"
#include <array>
#include <iostream>

namespace {
void require(bool passed, const char *message) {
    if (!passed) throw std::runtime_error(message);
}
}

int main() try {
    using namespace cw;
    constexpr double reference = 440.;
    const auto tonic = standardHz(60);
    const auto hzAtCents = [&](double cents) { return tonic * std::exp2(cents / 1200.); };
    const auto equalHz = [&](int step, int edo) { return tonic * std::exp2(double(step) / edo); };
    const TuningScale equal;
    const FrameworkNotation flat22(equal, 22, reference, true), sharp22(equal, 22, reference, false);
    require(flat22.label(equalHz(2, 22)).name == "D♭^4", "22-EDO flat spelling differs from Figure 5.5.4");
    require(sharp22.label(equalHz(2, 22)).name == "C♯v4", "22-EDO sharp spelling differs from Figure 5.5.5");
    const FrameworkNotation equal24(equal, 24, reference, true);
    require(equal24.label(equalHz(1, 24)).name == "C^4", "24-EDO missed an up accidental");
    const auto edoOffset = equal24.label(hzAtCents(53.));
    require(edoOffset.name == "C^4 +3.00 cent" && !edoOffset.rgb,
            "An off-grid pitch lost its nearby up accidental or gained a notation color");
    require(equal24.label(hzAtCents(75.)).name == "C^4 +25.00 cent" &&
            equal24.label(hzAtCents(75.1)).name == equal24.label(equalHz(2, 24)).name + " -24.90 cent" &&
            equal24.label(hzAtCents(-25.)).name == equal24.label(equalHz(-1, 24)).name + " +25.00 cent",
            "Equal-division notation did not measure from the nearest step and prefer the lower step at a midpoint");
    const auto chromatic = chromaticColorJustScale();
    const FrameworkNotation color(chromatic, 0, reference, true);
    const auto third = color.label(tonic * 1.25);
    require(chromatic.intervals.size() == 31 && third.name == "yE4" && third.rgb == 0xf1d549,
            "The 31-tone exact-ratio scale missed the yellow major third");
    require(color.label(tonic * 7. / 4.).name == "zB♭4", "The seventimal seventh lost its color spelling");
    const auto unison = color.label(tonic);
    require(unison.name == "wC4" && unison.rgb == 0xf0eee9 &&
            color.label(tonic * 4. / 3.).name == "wF4" && color.label(tonic * 1.5).name == "wG4" &&
            color.label(tonic * 2.).name == "wC5", "The white notes in Table 5.11.1 lost their w prefix");
    constexpr std::string_view palette = "WRBGNYRBGNYRBGNBGNYRBGNYRBGNYRBW";
    constexpr std::array rgbByColor{0xf0eee9u, 0xee6d56u, 0x6f94edu, 0x7cce50u, 0x9da4afu, 0xf1d549u};
    constexpr std::string_view colorKeys = "WRBGNY";
    auto transposedScale = chromatic;
    transposedScale.rootCents += 200.;
    const FrameworkNotation transposed(transposedScale, 0, reference, true);
    const auto chromaticDegrees = scaleCents(chromatic);
    require(chromaticDegrees.size() == palette.size(), "The 31-tone palette needs one color per scale degree plus the octave");
    const auto relative = color.label(hzAtCents(1200. - 9.33));
    require(relative.name == "wC5 -9.33 cent" && !relative.rgb,
            "A note just below the octave did not use the upcoming tonic as its color-notation reference");
    const auto middle = chromaticDegrees[1] * .5;
    const auto octaveMiddle = (chromaticDegrees[30] + 1200.) * .5;
    require(color.label(hzAtCents(middle)).name == "wC4 +26.64 cent" &&
            color.label(hzAtCents(middle + .1)).name == "1oC4 -26.54 cent" &&
            color.label(hzAtCents(octaveMiddle)).name == "1uC5 +26.64 cent" &&
            color.label(hzAtCents(octaveMiddle - 1200.)).name == "1uC4 +26.64 cent",
            "Color notation did not use the nearest ratio with lower-note ties across octaves");
    for (std::size_t i = 0; i < chromaticDegrees.size(); ++i) {
        const auto ratio = std::exp2(chromaticDegrees[i] / 1200.);
        const auto expected = rgbByColor[colorKeys.find(palette[i])];
        require(color.label(tonic * ratio).rgb == expected &&
                color.label(tonic * ratio / 2.).rgb == expected &&
                transposed.label(standardHz(62) * ratio).rgb == expected,
                "The 31-tone palette did not repeat from the tonic in pitch order");
    }
    const auto fifths = chromaticJustFifths();
    const FrameworkNotation pythagorean(fifths, 0, reference, true);
    require(fifths.intervals.size() == 53 && pythagorean.label(tonic * 1.5).name == "wG4",
            "The 53-tone pure-fifths scale did not preserve its exact fifth");
    const auto degrees = scaleCents(fifths);
    require(fifths.intervals.back() == "2/1" && std::ranges::is_sorted(degrees) &&
            std::adjacent_find(degrees.begin(), degrees.end()) == degrees.end(),
            "The pure-fifths preset contained unordered or duplicate pitches");
    for (int span = -26; span <= 26; ++span) {
        const auto octaves = span * std::log2(1.5);
        const auto fraction = octaves - std::floor(octaves);
        require(std::ranges::any_of(degrees, [fraction](double cents) { return std::abs(cents - fraction * 1200.) < 1e-7; }),
                "The 53-tone scale missed a position in the pure-fifth chain");
        const auto pitch = pythagorean.label(tonic * std::exp2(fraction));
        require(pitch.name.starts_with('w') && pitch.rgb == unison.rgb,
                "A pure fifth in the extended chain lost its white notation");
    }
    require(pythagorean.label(tonic * 8192. / 6561.).name == "wF♭4" &&
            pythagorean.label(tonic * 8388608. / 4782969.).name == "wC♭♭5",
            "The extended-Pythagorean spellings differ from the -8 or -14 generator spans in Chapter 5.11");
    const FrameworkNotation unsupported(equal, 96, reference, true);
    require(unsupported.label(equalHz(1, 96)).name.find("cent") != std::string::npos &&
            !unsupported.label(equalHz(1, 96)).rgb, "Unsupported equal division did not use cents");
    return 0;
} catch (const std::exception &error) {
    std::cerr << error.what() << '\n';
    return 1;
}
