// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include "core/Model.h"
#include "core/FrameworkNotation.h"
#include "core/TuningRatio.h"
#include <algorithm>
#include <array>
#include <charconv>
#include <iomanip>
#include <locale>
#include <sstream>
namespace cw {
enum class HistoricalTuningGroup { None, Well, Meantone, Pythagorean, Renaissance, Baroque };
struct TuningPreset {
    std::string family, name, description;
    TuningScale scale;
    HistoricalTuningGroup historicalGroup = HistoricalTuningGroup::None;
    bool midiInference = false; // Preserve the established automatic MIDI candidates.
};

struct RatioPresetLimit {
    TuningScale base;
    int original, selected;
};
inline std::optional<int> scaleRatioLimit(const std::vector<std::string> &intervals) {
    if (intervals.empty() || intervals.size()>maxTuningDegrees) return {};
    int largest=2;
    for (std::size_t i=0;i<intervals.size();++i) {
        const auto ratio=i+1==intervals.size()?parseTuningPeriod(intervals[i]):parseTuningRatio(intervals[i]);
        if (!ratio) return {};
        largest=std::max(largest,tuningRatioLimit(*ratio));
        if (largest>maxRatioPresetPrime) return {};
    }
    return largest;
}

inline TuningScale ratioPresetAtLimit(const RatioPresetLimit &preset,int limit) {
    auto scale=preset.base;
    const auto period=parseTuningPeriod(scale.intervals.back()).value();
    if (!isTuningPrime(limit) || limit>maxRatioPresetPrime || limit<tuningRatioLimit(period))
        throw std::invalid_argument("Enter a prime number from 2 to 8191.");
    if (limit==preset.original) return scale;
    scale.originalRatioIntervals=scale.intervals;
    scale.selectedPrimeLimit=limit;
    std::vector<TuningRatio> ratios;
    for (std::size_t i=0;i+1<scale.intervals.size();++i) {
        const auto ratio=parseTuningRatio(scale.intervals[i]).value();
        if (tuningRatioLimit(ratio)<=limit) ratios.push_back(ratio);
    }
    for (int prime : tuningPrimes()) {
        if (prime>limit) break;
        if (prime<=preset.original) continue;
        std::uint64_t octave=1;
        while (octave*2<=std::uint64_t(prime)) octave*=2;
        for (auto ratio : {TuningRatio{std::uint64_t(prime),octave},TuningRatio{2*octave,std::uint64_t(prime)}})
            if (ratio.value()<period.value()) ratios.push_back(ratio);
    }
    std::ranges::stable_sort(ratios,{},&TuningRatio::value);
    ratios.erase(std::unique(ratios.begin(),ratios.end()),ratios.end());
    if (ratios.size()>=maxTuningDegrees) throw std::invalid_argument("Scale must contain 1 to 8192 intervals");
    scale.intervals.clear();
    for (const auto &[n,d] : ratios) scale.intervals.push_back(std::to_string(n)+"/"+std::to_string(d));
    scale.intervals.push_back(scale.originalRatioIntervals.back());
    return scale;
}

inline std::optional<RatioPresetLimit> editableRatioLimit(const TuningScale &scale) {
    if ((scale.mode!="just" && scale.mode!="scala") || !scale.periodic() || scale.keyboardMapping || scale.intervals.empty()) return {};
    auto base=scale;
    if (scale.selectedPrimeLimit) {
        base.intervals=std::move(base.originalRatioIntervals);
        base.originalRatioIntervals.clear();
        base.selectedPrimeLimit=0;
    } else if (scale.name.ends_with("-limit)")) {
        // Older releases identified adjustments of the three factory scales by suffix.
        static const std::array factory{justScale(),chromaticColorJustScale(),chromaticJustFifths()};
        for (const auto &original : factory) {
            if (!scale.name.starts_with(original.name+" (")) continue;
            auto suffix=std::string_view(scale.name).substr(original.name.size()+2);
            if (suffix.size()<=7) continue;
            suffix.remove_suffix(7);
            int selected=0;
            const auto [end,err]=std::from_chars(suffix.data(),suffix.data()+suffix.size(),selected);
            if (err!=std::errc{} || end!=suffix.data()+suffix.size() || selected>maxRatioPresetPrime || !isTuningPrime(selected)) continue;
            RatioPresetLimit legacy{original,*scaleRatioLimit(original.intervals),selected};
            if (ratioPresetAtLimit(legacy,selected).intervals==scale.intervals) return legacy;
        }
    }
    const auto original=scaleRatioLimit(base.intervals);
    if (!original) return {};
    return RatioPresetLimit{std::move(base),*original,scale.selectedPrimeLimit ? scale.selectedPrimeLimit : *original};
}

inline bool sameScaleForm(const TuningScale &scale, const TuningScale &form) {
    return scale.mode == form.mode && scale.name == form.name && scale.intervals == form.intervals;
}

inline const std::vector<TuningPreset> &tuningPresets() {
    static const auto presets=[] {
        std::vector<TuningPreset> result;
        auto colorJi = chromaticColorJustScale();
        auto fifthsJi = chromaticJustFifths();
        auto ascendingFifths = ascendingPythagoreanScale();
        result.push_back({"Just intonation", ascendingFifths.name,
            "Twelve ascending 3/2 fifths, with the last pitch one Pythagorean comma above the starting pitch class.",std::move(ascendingFifths)});
        const auto addRatios=[&](std::string name,const char *source,std::vector<std::string> intervals) {
            result.push_back({"Just intonation",name,source,{"just",name,std::move(intervals)}});
        };
        addRatios("Wagogo pentatonic (manual example)","Alt-tuner, section 5.1.",
            {"9/8","5/4","3/2","7/4","2/1"});
        addRatios("17-tone JI (table 5.10.3)","JI ratios from the JI row of table 5.10.3.",
            {"28/27","12/11","8/7","7/6","11/9","9/7","4/3","11/8","16/11","3/2","14/9","13/8",
             "12/7","7/4","11/6","27/14","2/1"});
        addRatios("19-tone JI (figure 5.4.6)","Alt-tuner, figure 5.4.6.",
            {"28/27","16/15","9/8","7/6","6/5","5/4","21/16","4/3","7/5","64/45","3/2",
             "14/9","8/5","5/3","7/4","9/5","15/8","63/32","2/1"});
        addRatios("22-tone JI (figure 5.5.8)","Alt-tuner, figure 5.5.8.",
            {"28/27","16/15","10/9","9/8","7/6","6/5","5/4","9/7","4/3","27/20","7/5","40/27",
             "3/2","14/9","8/5","5/3","12/7","7/4","9/5","15/8","27/14","2/1"});
        auto centered41=justFifths41();
        result.push_back({"Just intonation",centered41.name,"Centered pure-fifth chain derived from section 5.11.",std::move(centered41)});
        result.push_back({"Just intonation", colorJi.name, "Exact color ratios from the 31-tone framework in Alt-Tuner.", std::move(colorJi)});
        result.push_back({"Just intonation", fifthsJi.name, "An octave of 53 pitches from an extended chain of pure fifths.", std::move(fifthsJi)});
        auto add=[&](std::string family,std::string name,std::vector<double> cents,std::string description,
                     HistoricalTuningGroup group=HistoricalTuningGroup::None,bool midiInference=false) {
            TuningScale scale;scale.mode="scala";scale.name=name;
            for(auto c:cents) { std::ostringstream text;text.imbue(std::locale::classic());text<<std::fixed<<std::setprecision(15)<<c;scale.intervals.push_back(text.str()); }
            result.push_back({family,name,description,std::move(scale),group,midiInference});
        };
        std::vector<double> equal;for(int i=1;i<=12;++i) equal.push_back(i*100.);
        add("Historical temperaments","12-EDO",equal,"Twelve equal divisions of the octave.");
        TuningScale py;py.mode="scala";py.name="Pythagorean (Eb-G# fifth chain)";
        py.intervals={"2187/2048","9/8","32/27","81/64","4/3","729/512","3/2","6561/4096","27/16","16/9","243/128","2/1"};
        using Group=HistoricalTuningGroup;
        result.push_back({"Historical temperaments",py.name,"Pure fifth chain Eb to G#; enharmonic pitches differ.",py,Group::Pythagorean,true});
        const double fifth=1200*std::log2(1.5),syntonic=1200*std::log2(81./80),pyth=12*fifth-8400;
        const auto chromatic=[&](const std::array<double,12> &notes,const char *name,const char *description,Group group,bool midiInference) {
            std::vector<double> cents(notes.begin()+1,notes.end());
            cents.push_back(1200.);
            add("Historical temperaments",name,std::move(cents),description,group,midiInference);
        };
        const auto meantone=[&](int divisor,const char *name,const char *description,Group group,bool midiInference=false){
            std::array<double,12> notes{};
            for(int k=-3;k<=8;++k) {
                auto c=std::fmod(k*(fifth-syntonic/divisor),1200.);
                if(c<0)c+=1200.;
                notes[(k*7%12+12)%12]=c;
            }
            chromatic(notes,name,description,group,midiInference);
        };
        meantone(4,"Quarter-comma meantone (Eb-G#)","Eleven fifths narrowed by 1/4 syntonic comma; wolf G#-Eb.",Group::Meantone,true);
        meantone(5,"Fifth-comma meantone (Eb-G#)","Eleven fifths narrowed by 1/5 syntonic comma. The wolf is G#-Eb.",Group::Meantone);
        meantone(6,"Sixth-comma meantone (Eb-G#)","Eleven fifths narrowed by 1/6 syntonic comma. The wolf is G#-Eb.",Group::Meantone);
        meantone(3,"Salinas (third-comma meantone, Eb-G#)","Salinas's 1577 meantone with pure minor thirds on the regular fifth chain.",Group::Renaissance);

        // Fifths ordered from C, then G, D, A, E, B, F#, C#, G#, Eb, Bb and F.
        const auto circulating=[&](const char *name,const char *description,Group group,
                                    std::array<double,12> adjustments,bool midiInference=false) {
            std::array<double,12> notes{};
            double c=0.;
            for(int k=1;k<12;++k) {
                c+=fifth-adjustments[k-1];
                notes[k*7%12]=std::fmod(c,1200.);
            }
            chromatic(notes,name,description,group,midiInference);
        };
        // Xen Wiki: Well temperament, Kirnberger III and Vallotti. Young's
        // original uses the same six narrow fifths starting at C instead of F.
        const double quarter=pyth/4.,sixth=pyth/6.,quarterSyntonic=syntonic/4.;
        circulating("Werckmeister III","C-G, G-D, D-A, B-F# narrowed by 1/4 Pythagorean comma.",
                    Group::Well,{quarter,quarter,quarter,0,0,quarter},true);
        circulating("Kirnberger III","C-G-D-A-E narrows by 1/4 syntonic comma per fifth. F#-Db narrows by a schisma.",
                    Group::Well,{quarterSyntonic,quarterSyntonic,quarterSyntonic,quarterSyntonic,0,0,pyth-syntonic});
        circulating("Vallotti (modern circulating)","F-C-G-D-A-E-B fifths narrowed by 1/6 Pythagorean comma.",
                    Group::Well,{sixth,sixth,sixth,sixth,sixth,0,0,0,0,0,0,sixth},true);
        circulating("Young II","C-G-D-A-E-B-F# narrows by 1/6 Pythagorean comma per fifth. The other six fifths are pure.",
                    Group::Well,{sixth,sixth,sixth,sixth,sixth,sixth});
        const double third=pyth/3.,fifthComma=pyth/5.;
        circulating("Werckmeister IV","Five fifths narrow and two widen by 1/3 Pythagorean comma.",
                    Group::Baroque,{third,0,third,0,third,0,third,0,-third,-third,third});
        circulating("Kellner (Bach-inspired, 1975)","Kellner's modern reconstruction narrows C-G-D-A-E and B-F# by 1/5 Pythagorean comma per fifth.",
                    Group::Baroque,{fifthComma,fifthComma,fifthComma,fifthComma,0,fifthComma});
        const std::string fragment="24-EDO notation approximation; fragment repeated at the octave for editing, not a complete maqam.";
        add("Arabic Jins","Jins Rast (24-EDO)",{200,350,500,700,1200},fragment);
        add("Arabic Jins","Jins Bayati (24-EDO)",{150,300,500,1200},fragment);
        add("Arabic Jins","Jins Hijaz (24-EDO)",{100,400,500,1200},fragment);
        add("Arabic Jins","Jins Saba (24-EDO)",{150,300,400,1200},fragment);
        add("Arabic Jins","Jins Sikah (24-EDO)",{150,350,1200},fragment);
        add("Arabic Jins","Jins Nahawand (24-EDO)",{200,300,500,700,1200},fragment);
        add("Arabic Jins","Jins Ajam (24-EDO)",{200,400,500,700,1200},fragment);
        add("Arabic Jins","Jins Kurd (24-EDO)",{100,300,500,1200},fragment);
        add("Arabic Jins","Jins Nikriz (24-EDO)",{200,300,600,700,1200},fragment);
        const std::string maqam="24-EDO notation-based pitch grid.";
        add("Arabic Maqam","Maqam Rast (24-EDO)",{200,350,500,700,900,1050,1200},maqam);
        add("Arabic Maqam","Maqam Bayati (24-EDO)",{150,300,500,700,800,1000,1200},maqam);
        add("Arabic Maqam","Maqam Hijaz (24-EDO)",{100,400,500,700,800,1000,1200},maqam);
        add("Arabic Maqam","Maqam Nahawand (natural-minor form)",{200,300,500,700,800,1000,1200},maqam);
        add("Arabic Maqam","Maqam Ajam (24-EDO)",{200,400,500,700,900,1100,1200},maqam);
        add("Arabic Maqam","Maqam Kurd (24-EDO)",{100,300,500,700,800,1000,1200},maqam);
        add("Arabic Maqam","Maqam Nikriz (24-EDO)",{200,300,600,700,900,1000,1200},maqam);
        const std::string thaat="12-EDO pitch-class skeleton relative to Sa; not a raga or a universal shruti tuning.";
        add("Indian Thaat","Bilawal (12-EDO)",{200,400,500,700,900,1100,1200},thaat);
        add("Indian Thaat","Kalyan (12-EDO)",{200,400,600,700,900,1100,1200},thaat);
        add("Indian Thaat","Khamaj (12-EDO)",{200,400,500,700,900,1000,1200},thaat);
        add("Indian Thaat","Bhairav (12-EDO)",{100,400,500,700,800,1100,1200},thaat);
        add("Indian Thaat","Kafi (12-EDO)",{200,300,500,700,900,1000,1200},thaat);
        add("Indian Thaat","Asavari (12-EDO)",{200,300,500,700,800,1000,1200},thaat);
        add("Indian Thaat","Bhairavi (12-EDO)",{100,300,500,700,800,1000,1200},thaat);
        add("Indian Thaat","Poorvi (12-EDO)",{100,400,600,700,800,1100,1200},thaat);
        add("Indian Thaat","Marwa (12-EDO)",{100,400,600,700,900,1100,1200},thaat);
        add("Indian Thaat","Todi (12-EDO)",{100,300,600,700,800,1100,1200},thaat);
        auto turkish=[&](const char *name,std::vector<double> steps) {for(auto &x:steps)x*=1200./53;add("Turkish Makam",name,steps,"53 equal-koma editing approximation; not the complete Arel-Ezgi-Uzdilek tuning or seyir.");};
        turkish("Cargah (53-koma)",{9,18,22,31,40,49,53});
        turkish("Rast (53-koma)",{9,17,22,31,40,48,53});
        turkish("Huseyni (53-koma)",{8,13,22,31,39,44,53});
        turkish("Ussak (53-koma)",{8,13,22,31,35,44,53});
        turkish("Hicaz (53-koma)",{4,17,22,31,35,44,53});
        turkish("Nihavend (53-koma)",{9,13,22,31,35,44,53});
        for(auto &p:result) scaleCents(p.scale);
        return result;
    }();
    return presets;
}

struct MaqamForms {
    std::string baseName, baseLabel, alternateLabel;
    TuningScale alternate;
};

inline const std::array<MaqamForms, 4> &maqamForms() {
    static const std::array forms{
        MaqamForms{"Maqam Rast (24-EDO)", "Upper Rast on degree 5", "Nahawand on degree 5",
                   {"scala", "Maqam Rast (Nahawand on 5)", {"200.0", "350.0", "500.0", "700.0", "900.0", "1000.0", "1200.0"}}},
        MaqamForms{"Maqam Bayati (24-EDO)", "Nahawand on degree 4", "Rast on degree 4",
                   {"scala", "Maqam Bayati (Rast on 4)", {"150.0", "300.0", "500.0", "700.0", "850.0", "1000.0", "1200.0"}}},
        MaqamForms{"Maqam Hijaz (24-EDO)", "Nahawand on degree 4", "Rast on degree 4",
                   {"scala", "Maqam Hijaz (Rast on 4)", {"100.0", "400.0", "500.0", "700.0", "850.0", "1000.0", "1200.0"}}},
        MaqamForms{"Maqam Nahawand (natural-minor form)", "Kurd on degree 5", "Hijaz on degree 5",
                   {"scala", "Maqam Nahawand (Hijaz on 5)", {"200.0", "300.0", "500.0", "700.0", "800.0", "1100.0", "1200.0"}}},
    };
    return forms;
}

inline int presetChromaticEdo(const TuningScale &scale) {
    if (scale.mode != "scala" || !scale.periodic() || scale.keyboardMapping) return 0;
    const auto &presets = tuningPresets();
    const auto preset = std::ranges::find_if(presets, [&](const TuningPreset &candidate) {
        return sameScaleForm(scale, candidate.scale);
    });
    if (preset != presets.end()) {
        if (preset->family == "Arabic Jins" || preset->family == "Arabic Maqam") return 24;
        if (preset->family == "Indian Thaat") return 12;
        if (preset->family == "Turkish Makam") return 53;
        return 0;
    }
    return std::ranges::any_of(maqamForms(), [&](const MaqamForms &forms) {
        return sameScaleForm(scale, forms.alternate);
    }) ? 24 : 0;
}
} // namespace cw
