// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include "core/Model.h"
#include "core/FrameworkNotation.h"
#include <algorithm>
#include <array>
#include <iomanip>
#include <locale>
#include <sstream>
namespace cw {
struct TuningPreset { std::string family, name, description; TuningScale scale; };

inline bool sameScaleForm(const TuningScale &scale, const TuningScale &form) {
    return scale.mode == form.mode && scale.name == form.name && scale.intervals == form.intervals;
}

inline const std::vector<TuningPreset> &tuningPresets() {
    static const auto presets=[] {
        std::vector<TuningPreset> result;
        auto colorJi = chromaticColorJustScale();
        auto fifthsJi = chromaticJustFifths();
        result.push_back({"Just intonation", colorJi.name, "Exact color ratios from the 31-tone framework in Alt-Tuner.", std::move(colorJi)});
        result.push_back({"Just intonation", fifthsJi.name, "An octave of 53 pitches from an extended chain of pure fifths.", std::move(fifthsJi)});
        auto add=[&](std::string family,std::string name,std::vector<double> cents,std::string description) {
            TuningScale scale;scale.mode="scala";scale.name=name;
            for(auto c:cents) { std::ostringstream text;text.imbue(std::locale::classic());text<<std::fixed<<std::setprecision(15)<<c;scale.intervals.push_back(text.str()); }
            result.push_back({family,name,description,std::move(scale)});
        };
        std::vector<double> equal;for(int i=1;i<=12;++i) equal.push_back(i*100.);
        add("Historical temperaments","12-EDO",equal,"Twelve equal divisions of the octave.");
        TuningScale py;py.mode="scala";py.name="Pythagorean (Eb-G# fifth chain)";
        py.intervals={"2187/2048","9/8","32/27","81/64","4/3","729/512","3/2","6561/4096","27/16","16/9","243/128","2/1"};
        result.push_back({"Historical temperaments",py.name,"Pure fifth chain Eb to G#; enharmonic pitches differ.",py});
        const double fifth=1200*std::log2(1.5),syntonic=1200*std::log2(81./80),pyth=12*fifth-8400;
        std::array<double,12> quarter{};
        for(int k=-3;k<=8;++k) {auto c=std::fmod(k*(fifth-syntonic/4),1200.);if(c<0)c+=1200;quarter[(k*7%12+12)%12]=c;}
        std::vector<double> values(quarter.begin()+1,quarter.end());values.push_back(1200);
        add("Historical temperaments","Quarter-comma meantone (Eb-G#)",values,"Eleven fifths narrowed by 1/4 syntonic comma; wolf G#-Eb.");
        for(int type=0;type<2;++type) {
            std::array<double,12> notes{};double c=0;
            for(int k=1;k<12;++k) {int previous=k-1;bool tempered=type==0?(previous==0||previous==1||previous==2||previous==5):(previous<5||previous==11);c+=fifth-(tempered?pyth/(type==0?4:6):0);notes[k*7%12]=std::fmod(c,1200.);}
            values.assign(notes.begin()+1,notes.end());values.push_back(1200);
            add("Historical temperaments",type==0?"Werckmeister III":"Vallotti (modern circulating)",values,type==0?"C-G, G-D, D-A, B-F# narrowed by 1/4 Pythagorean comma.":"F-C-G-D-A-E-B fifths narrowed by 1/6 Pythagorean comma.");
        }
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
    if (scale.mode != "scala" || scale.keyboardMapping) return 0;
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
