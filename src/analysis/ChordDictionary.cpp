// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "analysis/ChordDictionary.h"
#include "analysis/ChordNotation.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <initializer_list>

namespace cw {
namespace {
using Tones = std::initializer_list<int>;

ChordRealization realization(ChordBasis basis, int edo, Tones tones) {
    ChordRealization result{basis, edo, tones, {}, {}};
    for (const auto value : tones) {
        if (!result.description.empty()) result.description += basis == ChordBasis::Ratio ? ":" : ", ";
        if (basis == ChordBasis::Ratio) {
            result.cents.push_back(1200. * std::log2(double(value) / *tones.begin()));
        } else if (basis == ChordBasis::EdoSteps) {
            result.cents.push_back(1200. * value / edo);
        }
        if (basis==ChordBasis::EdoSteps) result.description+=formatChordDegree(value);
        else result.description += value < 0 ? std::to_string(-value) + "/4" : std::to_string(value);
    }
    if (basis == ChordBasis::EdoSteps) result.description = std::to_string(edo) + "-EDO [" + result.description + "]";
    return result;
}

std::vector<ChordIdentity> makeDictionary() {
    std::vector<ChordIdentity> entries;
    const auto add = [&](std::string_view id, std::string_view name, const char *suffix,
                         Tones partials = {}, Tones steps31 = {}, Tones roles = {}) {
        auto &shapes = entries.emplace_back(ChordIdentity{id, name, suffix, {}}).realizations;
        if (partials.size()) shapes.push_back(realization(ChordBasis::Ratio, 0, partials));
        if (steps31.size()) shapes.push_back(realization(ChordBasis::EdoSteps, 31, steps31));
        if (roles.size()) shapes.push_back(realization(ChordBasis::SpelledDegrees, 0, roles));
    };
    const auto standard = [&](std::string_view id, std::string_view name, const char *suffix,
                              Tones roles, Tones partials = {}, Tones steps31 = {}, const char *traditional = nullptr) {
        add(id,name,suffix,partials,steps31,roles);
        entries.back().traditionalSuffix = traditional ? traditional : suffix;
    };
    const auto extra = [&](std::string_view id, int edo, Tones tones) {
        auto &chord = *std::ranges::find(entries, id, &ChordIdentity::id);
        chord.realizations.push_back(realization(edo ? ChordBasis::EdoSteps : ChordBasis::Ratio, edo, tones));
    };

    // Xen Wiki, List of 31edo chords. Utonal rows use ascending frequencies relative to the written root.
    standard("power", "Power Chord", "5", {0,7}, {2,3}, {0,18});
    standard("major", "Major", "", {0,4,7}, {4,5,6}, {0,10,18});
    standard("minor", "Minor", "m", {0,3,7}, {10,12,15}, {0,8,18});
    add("inframinor", "Inframinor", "vm", {6,7,9});
    add("subminor", "Subminor", "smin", {6,7,9}, {0,7,18});
    add("neutral", "Neutral", "n", {18,22,27}, {0,9,18});
    extra("neutral", 0, {22,27,33});
    add("supermajor", "Supermajor", "smaj", {14,18,21}, {0,11,18});
    add("ultramajor", "Ultramajor", "^", {14,18,21});
    extra("ultramajor", 0, {10,13,15});
    standard("diminished", "Diminished", "dim", {0,3,6}, {25,30,36}, {0,8,16});
    standard("augmented", "Augmented", "aug", {0,4,8}, {16,20,25}, {0,10,20});
    standard("sus2", "Suspended Second", "sus2", {0,2,7}, {8,9,12}, {0,5,18});
    standard("sus4", "Suspended Fourth", "sus4", {0,5,7}, {6,8,9}, {0,13,18});
    add("harmonic_diminished", "Harmonic Diminished", nullptr, {5,6,7}, {0,8,15});
    add("subminor_diminished", "Subminor Diminished", nullptr, {30,35,42}, {0,7,15});
    add("wolf_major", "Septimal Wolf Major", nullptr, {21,27,32}, {0,11,19});
    add("wolf_minor", "Septimal Wolf Minor", nullptr, {21,25,32}, {0,8,19});
    add("subfifth_minor", "Subfifth Minor", nullptr, {15,18,22}, {0,8,17});
    add("subfifth_neutral", "Subfifth Neutral", nullptr, {45,55,66}, {0,9,17});
    add("dr_major", "DRmaj", nullptr, {24,30,35}, {0,10,17});
    add("dr_mindim", "DRmindim", nullptr, {24,28,35}, {0,7,17});
    add("orwell", "Orwell", nullptr, {24,28,33}, {0,7,14});
    add("squares", "Squares", nullptr, {11,14,18}, {0,11,22});

    standard("major_seventh", "Major Seventh", "maj7", {0,4,7,11}, {8,10,12,15}, {0,10,18,28});
    add("augmented_major_seventh", "Augmented Major Seventh", "maj7(#5)", {16,20,25,30}, {}, {0,4,8,11});
    standard("dominant_seventh", "Dominant Seventh", "7", {0,4,7,10});
    standard("minor_seventh", "Minor Seventh", "m7", {0,3,7,10}, {10,12,15,18}, {0,8,18,26});
    standard("minor_major_seventh", "Minor-major Seventh", "m(maj7)", {0,3,7,11}, {40,48,60,75});
    add("harmonic_seventh", "Harmonic Seventh", "h7", {4,5,6,7}, {0,10,18,25}, {0,4,7,-7});
    add("neutral_seventh", "Neutral Seventh", "n7", {18,22,27,33}, {0,9,18,27});
    add("neutral_harmonic_seventh", "Neutral Harmonic Seventh", "nh7", {36,44,54,63}, {0,9,18,25});
    extra("neutral_harmonic_seventh", 0, {44,54,66,77});
    add("inframinor_seventh", "Inframinor Seventh", "smin7");
    add("subminor_seventh", "Subminor Seventh", "smin7", {12,14,18,21}, {0,7,18,25});
    add("supermajor_seventh", "Supermajor Seventh", "smaj7", {14,18,21,27}, {0,11,18,29});
    standard("diminished_seventh", "Diminished Seventh", "dim7", {0,3,6,9});
    standard("half_diminished", "Half-diminished Seventh", "m7b5", {0,3,6,10}, {45,54,64,80});
    add("augmented_seventh", "Augmented Seventh", "aug(7)", {}, {}, {0,4,8,10});
    standard("major_sixth", "Major Sixth", "6", {0,4,7,9}, {12,15,18,20});
    standard("minor_sixth", "Minor Sixth", "m6", {0,3,7,9}, {30,36,45,50});
    add("minor_augmented_sixth", "Minor Augmented Sixth", "m+6");
    add("minor_seven_flat_six", "Minor Seven Flat Six", "m7(b6)");
    add("supermajor_seven_sharp_five", "Supermajor Seventh Sharp Five", "smaj7(#5)");

    standard("mu", "Mu", nullptr, {0,2,4,7}, {8,9,10,12}, {0,5,10,18}, "add9");
    add("nu", "Nu", nullptr, {30,36,40,45}, {0,8,13,18}, {0,3,5,7});
    add("subminor_tetrad", "Subminor Tetrad", nullptr, {6,7,8,9}, {0,7,13,18});
    add("supermajor_tetrad", "Supermajor Tetrad", nullptr, {56,63,72,84}, {0,5,11,18});
    add("super_second", "Super Second Tetrad", nullptr, {14,16,18,21}, {0,6,11,18});
    add("sub_fourth", "Sub Fourth Tetrad", nullptr, {48,56,63,72}, {0,7,12,18});
    add("sus24", "Sus 2/4", "sus(2/4)", {18,20,24,27}, {0,5,13,18}, {0,2,5,7});
    add("add_up_fourth", "Add-up-fourth", nullptr, {8,10,11,12}, {0,10,14,18});
    add("minor_add_down_second", "Minor Add-down-second", nullptr, {110,120,132,165}, {0,4,8,18});
    add("split", "Split Chord", nullptr, {20,24,25,30}, {0,8,10,18}, {0,3,4,7});
    add("septimal_split", "Septimal Split Chord", nullptr, {28,33,36,42}, {0,7,11,18});
    add("yellow_blue_split", "Yellow/Blue Split Chord", nullptr, {12,14,15,18}, {0,7,10,18});
    add("green_red_split", "Green/Red Split Chord", nullptr, {70,84,90,105}, {0,8,11,18});
    add("wolf_split", "Wolf Split Chord", nullptr, {21,25,27,32}, {0,8,11,19});
    add("squares_split", "Squares Split Chord", nullptr, {22,27,28,36}, {0,9,11,22});
    add("dr_split", "DR Split Chord", nullptr, {24,28,30,35}, {0,7,10,17});
    add("harmonic_shell", "Harmonic Shell", nullptr, {4,5,7}, {0,10,25});
    add("harmonic_ninth_shell", "Harmonic Ninth Shell", nullptr, {4,5,7,9}, {0,10,25,36});
    add("harmonic_eleventh_shell", "Harmonic Add11 Shell", nullptr, {4,5,7,11}, {0,10,25,45});
    add("sharp_ninth_shell", "Harmonic #9 Shell", nullptr, {12,15,21,28}, {0,10,25,38});
    add("down_ninth_shell", "Harmonic Down-9 Shell", nullptr, {12,15,21,25}, {0,10,25,33});
    add("neutral_ninth_shell", "Harmonic Neutral-9 Shell", nullptr, {16,20,28,35}, {0,10,25,35});
    add("mothwellsmic_shell", "Mothwellsmic Dominant #9 Shell", nullptr, {132,168,231,308}, {0,11,25,38});
    add("harmonic_ninth", "Harmonic Ninth", "h9", {4,5,6,7,9}, {0,10,18,25,36}, {0,4,7,-7,14});
    add("undecimal_hexad", "Undecimal Hexad", nullptr, {4,5,6,7,9,11}, {0,10,18,25,36,45});
    add("novemdecimal_hexad", "Novemdecimal Hexad", nullptr, {4,5,7,13,17,19}, {0,10,25,53,65,70});
    add("graham_hexad", "Graham Hexad", nullptr, {12,15,18,21,28,33}, {0,10,18,25,38,45});
    add("zhea_erose", "Zhea Erose Chord", nullptr, {8,10,12,15,22,33}, {0,10,18,28,45,63});
    add("rast_minor", "Rast Minor Parent Chord", nullptr, {10,12,15,18,22,27,33}, {0,8,18,26,35,44,53});
    add("mothra_six", "Mothra[6] Parent Chord", nullptr, {84,98,128,147,192,224}, {0,7,19,25,37,44});
    add("subharmonic_seventh", "Subharmonic Seventh", "s7", {60,70,84,105}, {0,7,15,25});
    add("subharmonic_sixth", "Subharmonic Sixth", "s6", {70,84,105,120}, {0,8,18,24});
    add("subharmonic_ninth", "Subharmonic Ninth", "s9", {140,180,210,252,315}, {0,11,18,26,36});

    // Compound degrees retain their spelling in the active tuning. Traditional detection folds them into a mask.
    standard("dominant_flat_fifth", "Dominant Seventh Flat Five", "7b5", {0,4,6,10});
    standard("dominant_sus4", "Suspended Dominant Seventh", "7sus4", {0,5,7,10});
    standard("dominant_no_third", "Dominant Seventh without Third", "7(no3)", {0,7,10}, {18,27,32});
    standard("minor_add_ninth", "Minor Add Nine", "m(add9)", {0,3,7,14}, {40,48,60,90});
    add("major_sixth_ninth", "Major Six Nine", "6/9", {24,27,30,36,40});
    standard("dominant_ninth", "Dominant Ninth", "9", {0,4,7,10,14});
    standard("minor_ninth", "Minor Ninth", "m9", {0,3,7,10,14});
    standard("major_ninth", "Major Ninth", "maj9", {0,4,7,11,14});
    standard("dominant_sharp_ninth", "Dominant Seventh Sharp Nine", "7(#9)", {0,4,7,10,15});
    standard("dominant_flat_ninth", "Dominant Seventh Flat Nine", "7(b9)", {0,4,7,10,13});
    standard("dominant_sharp_eleventh", "Dominant Seventh Sharp Eleven", "7(#11)", {0,4,7,10,18});
    standard("dominant_ninth_sharp_eleventh", "Dominant Ninth Sharp Eleven", "9(#11)", {0,4,7,10,14,18});
    standard("dominant_eleventh", "Dominant Eleventh", "11", {0,4,7,10,14,17});
    standard("minor_eleventh", "Minor Eleventh", "m11", {0,3,7,10,14,17});
    standard("major_eleventh", "Major Eleventh", "maj11", {0,4,7,11,14,17});
    standard("dominant_thirteenth", "Dominant Thirteenth", "13", {0,4,7,10,14,17,21});
    standard("minor_thirteenth", "Minor Thirteenth", "m13", {0,3,7,10,14,17,21});
    standard("major_thirteenth", "Major Thirteenth", "maj13", {0,4,7,11,14,17,21});

    // Equiheptatonic stacked thirds (Robert Walker, 7 Equal Trio).
    extra("neutral",7,{0,2,4}); extra("neutral_seventh",7,{0,2,4,6});

    // William Lynch / 24-EDO. A written E lowered by a quarter tone is still measurable in a 12-EDO project.
    extra("inframinor",24,{0,5,14}); extra("minor",24,{0,6,14}); extra("neutral",24,{0,7,14});
    extra("major",24,{0,8,14}); extra("ultramajor",24,{0,9,14});
    extra("inframinor_seventh",24,{0,5,14,19}); extra("minor_seventh",24,{0,6,14,20});
    extra("neutral_seventh",24,{0,7,14,21}); extra("major_seventh",24,{0,8,14,22});
    extra("dominant_seventh",24,{0,8,14,20}); extra("harmonic_seventh",24,{0,8,14,19});
    extra("neutral_harmonic_seventh",24,{0,7,14,19}); extra("harmonic_ninth",24,{0,8,14,19,28});
    add("arto", "Arto", nullptr); extra("arto",24,{0,5,14,20});
    add("tendo", "Tendo", nullptr); extra("tendo",24,{0,9,14,19});
    add("neutral_super_eleventh", "Neutral Super Eleventh", "neut^11"); extra("neutral_super_eleventh",24,{0,7,14,21,35});
    add("arto_tendo_thirteenth", "Arto Sub Seventh Tendo Thirteenth", "artsub7^13");
    extra("arto_tendo_thirteenth",24,{0,5,14,19,43});
    add("minor_arto_ninth_super_eleventh", "Minor Seventh Flat Five Arto Ninth Super Eleventh", "m7b5^9^11");
    extra("minor_arto_ninth_super_eleventh",24,{0,6,12,20,25,35});

    // 19edo chord names.
    extra("major",19,{0,6,11}); extra("minor",19,{0,5,11}); extra("supermajor",19,{0,7,11});
    extra("subminor",19,{0,4,11}); extra("sus4",19,{0,8,11}); extra("sus2",19,{0,3,11});
    extra("diminished",19,{0,5,10}); extra("harmonic_diminished",19,{0,5,9}); extra("augmented",19,{0,6,12});
    extra("major_seventh",19,{0,6,11,17}); extra("dominant_seventh",19,{0,6,11,16});
    extra("harmonic_seventh",19,{0,6,11,15}); extra("major_sixth",19,{0,6,11,14});
    extra("minor_seventh",19,{0,5,11,16}); extra("minor_major_seventh",19,{0,5,11,17});
    extra("minor_augmented_sixth",19,{0,5,11,15}); extra("minor_sixth",19,{0,5,11,14});
    extra("minor_seven_flat_six",19,{0,5,13,16}); extra("supermajor_seventh",19,{0,7,11,18});
    extra("subminor_seventh",19,{0,4,11,15}); extra("diminished_seventh",19,{0,5,10,15});
    extra("half_diminished",19,{0,5,10,16}); extra("augmented_seventh",19,{0,6,12,16});
    extra("supermajor_seven_sharp_five",19,{0,6,12,18});

    // 22edo chord names lists both Ups and Downs and descriptive readings of the same steps.
    const auto namedSteps = [&](std::string_view id, std::string_view name, const char *suffix, int edo, Tones steps) {
        add(id, name, suffix);
        extra(id, edo, steps);
    };
    extra("major",22,{0,7,13}); extra("minor",22,{0,6,13}); extra("supermajor",22,{0,8,13});
    extra("subminor",22,{0,5,13}); extra("major_seventh",22,{0,7,13,20}); extra("minor_seventh",22,{0,6,13,19});
    extra("supermajor_seventh",22,{0,8,13,21}); extra("subminor_seventh",22,{0,5,13,18});
    extra("harmonic_seventh",22,{0,7,13,18}); extra("harmonic_ninth",22,{0,7,13,18,26});
    namedSteps("downmajor_seventh","Downmajor Seventh","vM7",22,{0,7,13,20});
    namedSteps("upminor_seventh","Upminor Seventh","^m7",22,{0,6,13,19});
    namedSteps("magical_seventh","Magical Seventh","Mag7",22,{0,6,12,18});
    namedSteps("major_super_seventh","Major Super Seventh","MS7",22,{0,7,13,21});
    namedSteps("minor_sub_seventh","Minor Sub Seventh","ms7",22,{0,6,13,18});
    namedSteps("super_minor_seventh","Super Minor Seventh","Sm7",22,{0,8,13,19});
    namedSteps("sub_major_seventh","Sub Major Seventh","sM7",22,{0,5,13,20});
    namedSteps("super_sub_seventh","Super Sub Seventh","Ss7",22,{0,8,13,18});
    namedSteps("tiny_seventh","Tiny Seventh","t7",22,{0,5,10,15});
    namedSteps("giant_sixth","Giant Sixth","G6",22,{0,8,16,21});
    namedSteps("harmonic_minor_sixth","Harmonic Minor Sixth","Hm6",22,{0,6,13,17});

    // In the 41-EDO fifth chain P5=24, m3=10, M3=14, P4=17.
    extra("subminor",41,{0,9,24}); extra("minor",41,{0,10,24});
    namedSteps("upminor","Upminor","^m",41,{0,11,24});
    extra("neutral",41,{0,12,24});
    namedSteps("downmajor","Downmajor","v",41,{0,13,24});
    extra("major",41,{0,14,24}); extra("supermajor",41,{0,15,24});
    namedSteps("down_fourth","Down Fourth","v4",41,{0,16,24});
    extra("sus4",41,{0,17,24});
    namedSteps("up_fourth","Up Fourth","^4",41,{0,18,24});
    namedSteps("mid_fourth","Mid Fourth","~4",41,{0,19,24});
    add("lynch_neutral", "Lynch Neutral", nullptr, {12,18,22,33}, {0,18,27,45});
    add("joan", "Joan", nullptr, {8,11,15}, {0,14,28});
    // Xen Wiki, 20edo, chord names in ups and downs notation. Some spellings coincide.
    extra("minor",20,{0,4,12}); extra("sus2",20,{0,4,12}); extra("upminor",20,{0,5,12});
    extra("neutral",20,{0,6,12}); extra("downmajor",20,{0,7,12});
    extra("major",20,{0,8,12}); extra("sus4",20,{0,8,12});
    extra("minor_seventh",20,{0,4,12,16}); extra("minor_sixth",20,{0,4,12,16});
    extra("dominant_seventh",20,{0,8,12,16}); extra("major_sixth",20,{0,8,12,16});
    extra("downmajor_seventh",20,{0,7,12,19}); extra("upminor_seventh",20,{0,5,12,17});

    // Scoped source spellings. In particular the 31-EDO Color table prints h7 for both sizes.
    const auto aliases = [&](std::string_view id, int edo, std::string_view profile,
                             std::initializer_list<std::string_view> spellings) {
        auto &entry = *std::ranges::find(entries,id,&ChordIdentity::id);
        for (auto spelling : spellings) entry.aliases.push_back({edo,profile,spelling});
    };
    aliases("half_diminished",0,"",{"m7(b5)","ø7"});
    aliases("mu",0,"",{"add9"});
    aliases("neutral",20,"Ups and Downs",{"~"}); aliases("downmajor",20,"Ups and Downs",{"v"});
    aliases("neutral",24,"Lynch",{"~","neu"}); aliases("neutral",31,"Ups and Downs",{"~","neu"});
    aliases("neutral_seventh",24,"Lynch",{"n7","neu7"}); aliases("harmonic_seventh",24,"Lynch",{"h7"});
    aliases("inframinor",24,"Lynch",{"vm"}); aliases("ultramajor",24,"Lynch",{"^"});
    aliases("arto",24,"Lynch",{"min7(↓3)"}); aliases("tendo",24,"Lynch",{"h7(↑3)"});
    aliases("harmonic_seventh",19,"19-EDO",{"h7","(s7)","(bb7)"});
    aliases("harmonic_seventh",22,"Ups and Downs",{"v,7"}); aliases("harmonic_seventh",22,"Color",{"h7"});
    aliases("harmonic_ninth",22,"Color",{"h9"});
    aliases("harmonic_seventh",31,"Ups and Downs",{",v7"}); aliases("harmonic_seventh",31,"Color",{"h7"});
    aliases("harmonic_ninth",31,"Ups and Downs",{"9(v7)"}); aliases("harmonic_ninth",31,"Color",{"h7"});
    aliases("subharmonic_seventh",31,"Color",{"s7"}); aliases("subharmonic_sixth",31,"Color",{"s6"});
    aliases("subharmonic_ninth",31,"Color",{"s9"});
    aliases("supermajor",19,"19-EDO",{"smaj","saj","S","(#3)"});
    aliases("subminor",19,"19-EDO",{"smin","sin","s","min(b3)"});
    aliases("harmonic_diminished",19,"19-EDO",{"m(bb5)","min(bb5)","d+"});
    aliases("augmented",19,"19-EDO",{"aug","+","J"}); aliases("augmented_seventh",19,"19-EDO",{"aug(7)","J(7)","+(7)"});
    aliases("major_seventh",19,"19-EDO",{"maj7","M7"}); aliases("minor_major_seventh",19,"19-EDO",{"mmaj7","mM7"});
    aliases("supermajor_seventh",19,"19-EDO",{"smaj7","saj7"}); aliases("subminor_seventh",19,"19-EDO",{"smin7","sin7"});
    aliases("mu",31,"31-EDO",{"(add2)"}); aliases("nu",31,"31-EDO",{"m(add4)"});
    aliases("split",31,"31-EDO",{"Mm3"}); aliases("harmonic_shell",31,"31-EDO",{"h7(no5)"});
    aliases("subminor",31,"Ups and Downs",{"vm"}); aliases("supermajor",31,"Ups and Downs",{"^"});
    aliases("subminor",41,"Ups and Downs",{"vm"}); aliases("supermajor",41,"Ups and Downs",{"^"});
    aliases("neutral",41,"Ups and Downs",{"~"}); aliases("sus4",41,"Ups and Downs",{"4"});
    return entries;
}
} // namespace

std::span<const ChordIdentity> microtonalChordDictionary() {
    static const auto entries = makeDictionary();
    return entries;
}
const char *traditionalChordSuffix(unsigned pitchClassMask) {
    static const auto suffixes = [] {
        std::array<const char *,4096> table{};
        for (const auto &chord : microtonalChordDictionary()) {
            if (!chord.traditionalSuffix) continue;
            const auto shape = std::ranges::find(chord.realizations,ChordBasis::SpelledDegrees,&ChordRealization::basis);
            unsigned mask = 0;
            for (int role : shape->tones) mask |= 1u << (role % 12);
            table[mask] = chord.traditionalSuffix;
        }
        return table;
    }();
    return suffixes.at(pitchClassMask);
}
}
