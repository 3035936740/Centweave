// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "analysis/MicrotonalChords.h"
#include "project/ProjectIO.h"
#include <nlohmann/json.hpp>
#include <algorithm>
#include <cmath>
#include <iostream>
#include <stdexcept>

using namespace cw;

static void check(bool condition, const char *message) {
    if (!condition) throw std::runtime_error(message);
}

static MicroChordResult analyze(const ChordTuning &tuning, std::initializer_list<double> midiKeys,
                                bool flats = false, double tolerance = .1) {
    std::vector<ChordVoice> voices;
    for (double key : midiKeys) {
        const double cents = (key-69.)*100.;
        voices.push_back({cents,cents,&tuning,voices.size()});
    }
    return recognizeMicroChord(std::move(voices),flats,tolerance,0);
}

int main() try {
    const auto legacy=parseNativeChord("C[0,1,4,7]");
    check(legacy && formatNativeChord(*legacy)=="C[I₀, I₁, I₄, I₇]" &&
          parseNativeChord(formatNativeChord(*legacy))==legacy,"Legacy indices failed to canonicalize");
    // Use the on-disk schema. Full snapshots include fields unsupported by v80.
    auto oldProject=projectData(demoDocument(),false);
    oldProject["formatVersion"]=80;
    oldProject["chordAnnotations"]["42"]={{"identity",""},{"rootVoice",std::uint64_t(0)},{"label","C[0,1,4,7]"}};
    const auto restored=parseProjectData(std::move(oldProject));
    const auto &annotation=restored.chordAnnotations.front().second;
    check(annotation.native==legacy && annotation.label=="C[I₀, I₁, I₄, I₇]" &&
          parseProjectData(projectData(restored,false)).chordAnnotations==restored.chordAnnotations,
          "A legacy label-only chord failed to survive reopen and resave");
    const auto negative=parseNativeChord("F#[-12,0,0,24]");
    check(negative && formatNativeChord(*negative)=="F#[I₋₁₂, I₀, I₀, I₂₄]","Signed or duplicate degree changed");
    const auto precise=parseNativeChord("C+1.253c[I₁−35.087c, I₄] + 33.555c");
    check(precise && formatNativeChord(*precise,true)=="C(+1.253c)[I₁(−35.087c), I₄] + 33.555c" &&
          parseNativeChord(formatNativeChord(*precise,true))==precise,"Manual cent precision or global offset lost");
    const auto inflectedDegrees=parseNativeChord("Bb(+28.57c)[I₀(−0.01c), I₁, I₆(+0.01c)]");
    check(inflectedDegrees && !inflectedDegrees->continuous && inflectedDegrees->voices[0].cents==-.01 &&
          formatNativeChord(*inflectedDegrees)=="Bb(+28.57c)[I₀(−0.01c), I₁, I₆(+0.01c)]",
          "Signed cent groups must stay attached to their scale degrees");
    const auto continuous=parseNativeChord("C[0.00c, 347.41c]");
    check(continuous && continuous->continuous && formatNativeChord(*continuous)=="C[I₀(0.00c), I₁(347.41c)]" &&
          parseNativeChord(formatNativeChord(*continuous))==continuous &&
          !parseNativeChord("C[I₀(0.00c), I₂(347.41c)]"),
          "Measured intervals lost their indices or were interpreted as scale degrees");
    auto measuredProject=projectData(demoDocument(),false);
    measuredProject["formatVersion"]=80;
    measuredProject["chordAnnotations"]["42"]={{"identity",""},{"rootVoice",std::uint64_t(0)},{"label","C[0.00c, 347.41c]"},
        {"native",{{"root","C"},{"rootCents",0.},{"globalCents",0.},{"continuous",true},{"voices",{{0,0.},{0,347.41}}}}}};
    const auto measuredRestored=parseProjectData(std::move(measuredProject));
    const auto measuredData=projectData(measuredRestored,false);
    check(measuredData.at("formatVersion")==82 && measuredRestored.chordAnnotations.front().second.native==continuous &&
          measuredRestored.chordAnnotations.front().second.label=="C[I₀(0.00c), I₁(347.41c)]" &&
          parseProjectData(measuredData).chordAnnotations==measuredRestored.chordAnnotations,
          "Legacy measured chord annotation did not migrate and round-trip");
    const ChordTuning edo12({},12,440.);
    const auto mu=analyze(edo12,{43,46,55,70,72,74,77},true);
    check(mu.symbol=="Bb · Mu/G" && mu.candidates.front().id=="mu","Mu/add9 lost its independent G bass");
    const ChordTuning edo7({},7,440.);
    check(edo12.label=="Equal Temperament (12-EDO)" && edo7.label=="Equal Temperament (7-EDO)",
          "Equal temperament must retain its actual division count");
    const auto neutral7=analyze(edo7,{60,60.+24./7,60.+48./7});
    check(neutral7.symbol=="Cn" && neutral7.candidates.front().evidence.front()=="7-EDO [I₀, I₂, I₄]",
          "7-EDO neutral triad lost its identity or actual tuning degrees");
    check(analyze(edo7,{60.+24./7,60.+60./7,72},true).symbol=="An(−42.86c)/Eb(+42.86c)",
          "A neutral inversion must group root and bass offsets independently");
    const ChordTuning edo17({},17,440.);
    const auto suspended=analyze(edo17,{52.2353515625,57.176513671875,62.11767578125});
    check(suspended.symbol=="Asus4(+17.65c)/E(+23.54c)" && suspended.candidates.size()==2 &&
          suspended.candidates[1].symbol=="Dsus2(+11.77c)/E(+23.54c)",
          "The primary reading must stand alone while retaining the alternate symbol and its cents");
    const ChordTuning free({"measured","Measured pitches",{}},0,440.);
    // Original pitch bends in Genes Jitterbug (4.20–4.35 s). Both octave
    // doublings differ by 1.03 cents, and the sounding sixth is tempered.
    const auto jitterbug = {52.10009765625,55.91015625,59.130126953125,64.08984375,67.89990234375,72.869873046875};
    for (double tol : {0.,defaultChordToleranceCents}) {
        const auto reading = analyze(free,jitterbug,true,tol);
        check(reading.symbol=="≈ E6(+8.98c)" && reading.candidates.empty() && reading.structure &&
              reading.structure->id=="major_sixth" && reading.structure->maxError>6.35 && reading.structure->maxError<6.36 &&
              reading.structure->residuals.size()==jitterbug.size() && reading.native.find("I₅")!=std::string::npos &&
              reading.notes.find("Ab −8.98c")!=std::string::npos && reading.tuning==free.label,
              "Tempered E6 lost its name, measured voicing or strict tolerance");
    }
    const auto within = analyze(free,jitterbug,true,20.);
    check(within.symbol=="E6(+8.98c)" && !within.structure && within.candidates.front().id=="major_sixth",
          "A confirmed reading was replaced by a structural estimate");
    const auto unclassified = analyze(free,{60.,60.47,64.11,67.02},false,0.);
    check(!unclassified.structure && unclassified.symbol.find("I₀")!=std::string::npos,
          "An additional microtonal voice disappeared into an approximate major triad");
    const auto caravan = analyze(free,{48.0791,60.0791,67.08936,72.0791,72.40356,75.94263,84.0791},false,0.);
    check(!caravan.structure && caravan.symbol.find("I₀")!=std::string::npos,
          "Two inflections of C in Caravan became a separate bass under a speculative upper chord");
    const auto doubledPedal = analyze(free,{31.12475586,43.13475586,61.96459961,65.10668945,68.98486328},false,0.);
    check(doubledPedal.symbol=="≈ Dm(−3.54c)/G(+12.48c)" && doubledPedal.structure &&
          !doubledPedal.structure->residuals[0] && !doubledPedal.structure->residuals[1],
          "A one-cent octave inflection split the independent bass under D minor");
    const auto seventeenth = analyze(edo17,{52.2353515625,57.176513671875,62.11767578125},false,0.);
    check(seventeenth.structure && seventeenth.structure->id=="sus4" && seventeenth.candidates.empty() &&
          seventeenth.tuning==edo17.label,"A MIDI-quantized 17-EDO degree lost its spelling or claimed an exact match");
    const auto measured=analyze(free,{48.880126953125,55.91015625,60.869873046875,64.08984375,67.89990234375,74.039794921875},true);
    check(measured.symbol=="Db(−11.99c)[I₀(0.00c), I₁(115.97c), I₂(320.97c), I₃(701.98c), I₄(703.00c), I₅(1198.97c)]" &&
          measured.native=="Db(−11.99c)[I₀(0.00c), I₁(703.00c), I₂(1198.97c), I₃(1520.97c), I₄(1901.98c), I₅(2515.97c)]",
          "Unresolved tuning lost measured interval indices in the title or registered voicing");
    const auto dyad=analyze(free,{60,60.+12.*std::log2(11./9.)});
    check(dyad.symbol=="C · Neutral third (11/9)" && !dyad.intervalReading.empty(),
          "The two sounding pitches did not retain their ratio");
    check(analyze(free,{60,60.+12.*std::log2(11./9.)},false,0.).symbol==dyad.symbol &&
          analyze(edo12,{60,64.0001,67},false,0.).candidates.empty(),
          "Zero tolerance must accept exact ratios and reject a 0.01-cent inflection");
    check(analyze(edo12,{60,64.0525,67},false,5.24).candidates.empty() &&
          analyze(edo12,{60,64.0525,67},false,5.25).symbol=="C",
          "A 5.25-cent error must use the inclusive fractional tolerance");
    const ChordTuning edo24({},24,440.);
    const auto arto = {60.,62.5,67.,70.3325};
    check(analyze(edo24,arto,false,33.24).symbol!="C · Arto" &&
          analyze(edo24,arto,false,33.25).symbol=="C · Arto",
          "An EDO realization must honor the selected tolerance above 30 cents");
    const auto addedNinth = {60.,64.0001,67.0088,73.5089};
    for (const auto *grid : {&edo12,&free}) {
        const auto loose = analyze(*grid,addedNinth,false,100.);
        check(loose.symbol=="Cadd9" && loose.candidates.size()==1 && loose.candidates.front().id=="mu",
              "A single low ninth over C-E-G must favor Cadd9 without a speculative alternate root");
    }
    check(analyze(edo12,{60.,63.,66.,69.18},false,100.).symbol=="Cdim7" &&
          analyze(edo12,{60.,63.,66.,69.85},false,100.).symbol=="Cm7b5",
          "The nearer of a diminished and half-diminished seventh must win");
    const auto basic = analyze(edo12,{72,76,79},false,100.);
    const auto doubled = analyze(edo12,{72,76,79,84},false,100.);
    check(basic.symbol=="C" && doubled.symbol==basic.symbol && doubled.candidates.size()==basic.candidates.size() &&
          doubled.candidates.front().score==basic.candidates.front().score &&
          analyze(edo12,{76,79,84},false,100.).symbol=="C/E",
          "Octave doubling must preserve the chord and its fit; its actual bass controls the inversion");
    const auto scattered = analyze(edo12,{60.,60.6,67.65},false,100.);
    check(scattered.candidates.empty() && scattered.symbol.find("I₀")!=std::string::npos,
          "Wide tolerance must not fold two distinct pitches into a root to invent a power chord");
    const double narrowSecond = 60. + 12.*std::log2(16./15.) - 1.;
    check(analyze(free,{60,narrowSecond},false,100.).intervalReading.empty(),
          "Two pitches almost in unison must not be promoted to a minor second by a wide tolerance");
    const auto inversion = analyze(edo12,{27,27,39,51,51,55,55,55,60,60,62,72,79});
    check(inversion.symbol=="Cm(add9)/D#", "Doubled first-inversion minor add9 lost its root or bass");
    check(inversion.native=="D#[I₀, I₀, I₁₂, I₂₄, I₂₄, I₂₈, I₂₈, I₂₈, I₃₃, I₃₃, I₃₅, I₄₅, I₅₂]", "Inspector lost the original voicing");
    const auto &errors = inversion.candidates.front().residuals;
    check(errors.size()==13 && std::ranges::all_of(errors,[](auto e){return e && std::abs(*e)<.001;}),
          "A doubled chord member was discarded or marked as a separate bass");
    check(analyze(edo12,{51,55,60,62}).symbol==inversion.symbol, "Removing octave doublings changed the reading");
    check(analyze(edo12,{51,55,60,62},true).symbol=="Cm(add9)/Eb", "Flat spelling lost the inversion bass");
    check(analyze(edo12,{50.75,54.75,59.75,61.75}).symbol=="Cm(add9)/D# −25.00c",
          "A common chromatic shift must stay after the complete chord");
    const auto altered = analyze(edo12,{51,55,60,62,67.15});
    check(std::ranges::none_of(altered.candidates,[](const auto &c){return c.id=="minor_add_ninth";}),
          "An inflected upper fifth was silently merged with its in-tune doubling");

    const auto pedal = analyze(edo12,{36,48,54,57,61,66,73});
    check(pedal.symbol=="F#m/C", "A doubled independent bass obscured the upper minor triad");
    const auto &pedalErrors = pedal.candidates.front().residuals;
    check(pedalErrors.size()==7 && !pedalErrors[0] && !pedalErrors[1] &&
          std::ranges::all_of(pedalErrors.begin()+2,pedalErrors.end(),[](auto e){return e && std::abs(*e)<.001;}),
          "Independent bass residuals did not follow the actual voicing");
    const auto full = analyze(edo12,{48,50,55,58,67});
    check(!full.candidates.empty() && full.candidates.front().id=="nu", "A partial slash reading displaced a full Nu chord");
    const ChordTuning edo20({},20,440.);
    for (double tol : {2.5,20.,50.,100.}) {
        const auto upper = analyze(free,{31.12475586,61.96459961,65.10668945,65.10668945,68.98486328},false,tol);
        check(upper.symbol=="Dm(−3.54c)/G(+12.48c)" && !upper.candidates.front().residuals[0],
              "A String of Pearls lost the independently sounding G beneath its D minor triad");
        const auto alteredSeventh = analyze(edo12,{52.,60.,71.,80.},false,tol);
        check(alteredSeventh.symbol=="Cmaj7(#5)/E" && alteredSeventh.candidates.size()==1,
              "A grid-aligned augmented fifth was reassigned in a major seventh chord");
        const auto sonata = analyze(edo12,{46,49,52,55,56},false,tol);
        for (const auto &c : sonata.candidates)
            check(c.id!="dominant_sharp_eleventh" && c.symbol!="E7(#9)/A#" && c.symbol!="G#maj9/A#" &&
                  c.symbol!="C#7(#11)/A#" && c.maxError < 50., "A wide tolerance respelled Beethoven's aligned pitches");
        const auto diatonic = analyze(edo20,{45.60009766,60.,78.60009766},false,tol);
        check(std::ranges::none_of(diatonic.candidates,[](const auto &c) {
            return c.id=="orwell" || c.id=="harmonic_diminished";
        }), "A ratio template moved a locked 20-EDO degree to its neighbor");
    }
    const auto sixNine = analyze(free,{24.08423,36.08521,48.08740,51.96411,55.07910,56.97754,62.04541},false,100.);
    check(sixNine.candidates.size()==1 && sixNine.candidates.front().id=="major_sixth_ninth" &&
          sixNine.candidates.front().maxError<8., "A weak harmonic ninth displaced the sounding major six-nine chord");
    const auto twoReadings = analyze(free,{43.00317,55.00317,67.00317,69.03247,74.00732,77.15137},false,20.);
    check(!twoReadings.candidates.empty() && twoReadings.candidates.front().id=="nu" && std::ranges::any_of(twoReadings.candidates,[](const auto &c) {
        return c.id=="minor" && !c.residuals.front() && c.maxError<1.3;
    }), "A credible full Nu reading hid an independently supported Dm/G");
    const auto sparse = analyze(free,{60.92871,79.91699,82.05103},false,100.);
    check(std::ranges::none_of(sparse.candidates,[](const auto &c){return c.id=="dominant_no_third";}),
          "A fifth alone supported moving the remaining voice by more than 80 cents");
    const auto minorNinth = analyze(free,{50.0098,53.1511,64.0452,69.0352},false,100.);
    check(!minorNinth.candidates.empty() && minorNinth.candidates.front().id=="minor_add_ninth" &&
          minorNinth.candidates.front().maxError<3., "Measured minor add-nine was read as a bent down-second chord");
    const auto upperNinth = analyze(free,{49.-.0613,56.+.0393,66.-.1465,70.+.0686,72.-.0354,75.+.0723},false,100.);
    check(!upperNinth.candidates.empty() && upperNinth.candidates.front().id=="harmonic_ninth" &&
          !upperNinth.candidates.front().residuals.front(), "An unsupported bass turned the same upper ninth into an undecimal hexad");
    const auto mixed = analyze(edo12,{52.,60.002,71.09,80.},false,100.);
    check(std::ranges::none_of(mixed.candidates,[](const auto &c) {
        return c.id=="major_seventh" || c.id=="major_sixth";
    }), "A bent voice released a different voice from its sounding grid degree");

    const auto ambiguous = analyze(edo12,{45,47,50,53});
    check(ambiguous.symbol=="Bm7b5/A" && analyze(edo12,{59,53,45,50,47,53,65}).symbol==ambiguous.symbol,
          "Repeated upper chord members changed an equally good reading");
    check(analyze(edo12,{45,48,53,62}).symbol=="F6/A", "An existing conventional reading was reordered");
    check(analyze(edo12,{42,48,50,55,57}).symbol=="D7sus4/F#", "A conventional slash chord lost an exact tie");
    const auto cluster = analyze(edo12,{60,60,72,73,85,86});
    check(cluster.symbol=="C[I₀, I₁, I₂]" && cluster.native=="C[I₀, I₀, I₁₂, I₁₃, I₂₅, I₂₆]", "Fallback did not separate shape and register");
    const auto detuned = analyze(edo12,{60,60.15,61,62,72,72.15});
    const auto inflection = detuned.symbol.find("+15.00c");
    check(inflection!=std::string::npos && inflection==detuned.symbol.rfind("+15.00c"),
          "Identical octave inflections must merge, while different inflections must survive");

    check(analyze(edo24,{60,63.5,67,75.5}).symbol=="Cn", "A doubled quarter-tone chord lost its neutral third");
    check(analyze(edo24,{60,66,66.5,72,78.5}).symbol=="C[I₀, I₁₂, I₁₃]", "24-EDO degrees folded at twelve steps");
    const ChordTuning tritave({"scala","Tritave",{"100.0","1200.0","3/1"},-900.},3,440.);
    check(analyze(tritave,{60,60,72}).symbol=="C[I₀, I₂]", "A non-octave tuning lost an independent register");
    const auto rastWithBentTop = [&](double detune, double tolerance) {
        std::vector<ChordVoice> chord;
        for (int partial : {10,12,15,18,22,27,33}) {
            double pitch = -900.+1200.*std::log2(partial/10.);
            if (partial==33) pitch += detune;
            chord.push_back({pitch,pitch,&tritave,chord.size()});
        }
        const auto readings = recognizeMicroChord(std::move(chord),false,tolerance,0);
        return std::ranges::any_of(readings.candidates,[](const auto &c){return c.id=="rast_minor";});
    };
    check(!rastWithBentTop(100.,99.99) && rastWithBentTop(100.,100.) && !rastWithBentTop(100.5,101.),
          "A supported seven-note chord must honor the inclusive 100-cent cap on its inflected tone");

    const ChordTuning just(justScale(),12,440.);
    std::vector<ChordVoice> voices;
    for (int degree : {3,7,12,14,19}) {
        const double cents = just.at(degree);
        voices.push_back({cents,cents,&just,voices.size()});
    }
    const auto ji = recognizeMicroChord(std::move(voices),false,.1,0);
    check(ji.symbol.starts_with("Cm(add9)/D#") && ji.candidates.front().maxError<.001,
          "The added ninth was not resolved at the root in the active just tuning");

    // Imported pitch-bend values from Bach's Nun ruhen alle Wälder, at 23.33 s.
    auto ratios = justScale();
    ratios.rootCents = -1199.9918729380527;
    ratios.intervals[9] = "16/9";
    const ChordTuning bach(ratios,12,440.);
    const auto bachNotes = {51.-400./4096.,57.,66.-641./4096.,71.+160./4096.};
    const auto dominant = analyze(bach,bachNotes,true,defaultChordToleranceCents);
    check(dominant.symbol=="B7(+3.91c)/Eb(−9.77c)" && dominant.candidates.front().id=="dominant_seventh" &&
          dominant.candidates.front().maxError<.03 && analyze(bach,bachNotes,true,0.).candidates.empty(),
          "The bent MIDI inversion must match its active just scale within tolerance");
    ratios.intervals[1] = "149.0";
    check(!ChordTuning(ratios,12,440.).chromatic,
          "Two degrees in the same chromatic slot must not enable semitone-role spellings");
    return 0;
} catch (const std::exception &error) {
    std::cerr << error.what() << '\n';
    return 1;
}
