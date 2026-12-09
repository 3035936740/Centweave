// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
// Pitch data expanded from Scale Workshop src/presets.json at
// 3e92d4f1df388279a5859978f083e50f02ce4a6c using SonicWeave 0.14.1.
// Copyright (c) 2022-2024 Xenharmonic Developers. See LICENSES/Scale-Workshop-MIT.txt.
#include "core/WorkshopPresets.h"
#include <cmath>
#include <utility>

namespace cw {
const std::vector<WorkshopPreset> &workshopPresets() {
    static const auto catalog=[] {
        std::vector<WorkshopPreset> result;
        result.reserve(64);
        const auto add=[&](std::string_view group,std::string_view title,std::string_view description,
                           std::vector<std::string> intervals,int midi=69,double frequency=440.) {
            TuningScale scale{"scala", std::string(title), std::move(intervals),1200.*std::log2(frequency/440.)};
            result.push_back({group,title,description,std::move(scale),midi,frequency});
        };

        constexpr auto traditional="Traditional scales";
        add(traditional, "Pelog", "Normalized Pelog, Kunst, 1949. Average of 39 Javanese gamelans",
            {"120.0", "270.0", "540.0", "670.0", "785.0", "950.0", "1215.0"});
        add(traditional, "Slendro", "Average of 30 measured slendro gamelans, W. Surjodiningrat et al., 1993.",
            {"231.0", "474.0", "717.0", "955.0", "1208.0"});
        add(traditional, "Raga Bageshri", "Scale Workshop pitch model.",
            {"10/9", "32/27", "4/3", "3/2", "5/3", "16/9", "2/1"});
        add(traditional, "Raga Bhairavi", "Scale Workshop pitch model.",
            {"16/15", "9/8", "6/5", "27/20", "3/2", "8/5", "9/5", "2/1"});
        add(traditional, "Raga Kafi", "Scale Workshop pitch model.",
            {"9/8", "32/27", "4/3", "3/2", "5/3", "16/9", "2/1"});
        add(traditional, "Raga Todi", "Scale Workshop pitch model.",
            {"256/243", "32/27", "45/32", "3/2", "128/81", "15/8", "2/1"});
        add(traditional, "Raga Yaman", "Scale Workshop pitch model.",
            {"9/8", "5/4", "45/32", "3/2", "27/16", "15/8", "2/1"});
        add(traditional, "22 Shruti", "Scale Workshop pitch model.",
            {"256/243", "16/15", "10/9", "9/8", "32/27", "6/5", "5/4", "81/64", "4/3", "27/20", "45/32",
             "729/512", "3/2", "128/81", "8/5", "5/3", "27/16", "16/9", "9/5", "15/8", "243/128", "2/1"});
        add(traditional, "Hirajoshi", "Observed Japanese pentatonic koto scale. Helmholtz/Ellis p.519, nr.112",
            {"185.0", "337.0", "683.0", "790.0", "2/1"});
        add(traditional, "Hirajoshi just", "Japanese pentatonic koto scale, theoretical. Helmholtz/Ellis p.519, nr.110",
            {"9/8", "6/5", "3/2", "8/5", "2/1"});
        add(traditional, "Balafon 1", "Observed balafon tuning from Patna, Helmholtz/Ellis p. 518, nr.81",
            {"187.0", "356.0", "526.0", "672.0", "856.0", "985.0", "1222.0"});
        add(traditional, "Balafon 2", "Observed balafon tuning from West-Africa, Helmholtz/Ellis p. 518, nr.86",
            {"152.0", "287.0", "533.0", "724.0", "890.0", "1029.0", "2/1"});
        add(traditional, "Balafon 3", "Pitt-River's balafon tuning from West-Africa, Helmholtz/Ellis p. 518, nr.87",
            {"195.0", "289.0", "513.0", "686.0", "796.0", "1008.0", "1209.0"});
        add(traditional, "Balafon 4", "Mandinka balafon scale from Gambia",
            {"151.0", "345.0", "526.0", "660.0", "861.0", "1025.0", "1141.0"});
        add(traditional, "Balafon 5", "An observed balafon tuning from Singapore, Helmholtz/Ellis p. 518, nr.82",
            {"169.0", "350.0", "543.0", "709.0", "894.0", "1040.0", "1205.0"});
        add(traditional, "Balafon 6", "Observed balafon tuning from Burma, Helmholtz/Ellis p. 518, nr.84",
            {"114.0", "350.0", "550.0", "687.0", "838.0", "1032.0", "1196.0"});
        add(traditional, "Balafon 7", "Observed South Pacific pentatonic balafon tuning, Helmholtz/Ellis p. 518, nr.93",
            {"202.0", "370.0", "685.0", "903.0", "2/1"});
        add(traditional, "Equal pentatonic", "Equal pentatonic (5edo)",
            {"240.0", "480.0", "720.0", "960.0", "2/1"});
        add(traditional, "Equal heptatonic", "Equal heptatonic (7edo)",
            {"171.42857142857", "342.85714285714", "514.28571428571", "685.71428571429",
             "857.14285714286", "1028.57142857143", "2/1"});
        add(traditional, "Archytas Diatonic", {},
            {"28/27", "32/27", "4/3", "3/2", "14/9", "16/9", "2/1"});
        add(traditional, "Archytas Enharmonic", {},
            {"28/27", "16/15", "4/3", "3/2", "14/9", "8/5", "2/1"});
        add(traditional, "Didymus Chromatic", {},
            {"16/15", "10/9", "4/3", "3/2", "8/5", "5/3", "2/1"});
        add(traditional, "Ptolemy Diatonic Ditoniaion", {},
            {"256/243", "32/27", "4/3", "3/2", "128/81", "16/9", "2/1"});
        add(traditional, "Ptolemy Diatonic Hemiolion", {},
            {"12/11", "6/5", "4/3", "3/2", "18/11", "9/5", "2/1"});
        add(traditional, "Pythagorean", {},
            {"256/243", "9/8", "32/27", "81/64", "4/3", "1024/729", "3/2", "128/81", "27/16", "16/9",
             "4096/2187", "2/1"}, 67, 391.);
        add(traditional, "Werckmeister III (1691)", {},
            {"107.82", "203.91", "311.73", "401.955", "503.91",
             "605.865", "701.955", "809.775", "900.0", "1007.82",
             "1103.91", "2/1"}, 65, 349.);
        add(traditional, "Young (1799)", {},
            {"106.0", "198.0", "306.2", "400.1", "502.0", "604.0",
             "697.9", "806.1", "898.1", "1004.1", "1102.0",
             "2/1"}, 65, 349.);
        add(traditional, "12-tone equal temperament", {},
            {"100.0", "200.0", "300.0", "400.0", "500.0", "600.0", "700.0", "800.0", "900.0", "1000.0", "1100.0",
             "2/1"});

        constexpr auto justIntonation="Just intonation scales";
        add(justIntonation, "Harry Partch 43-tone", {},
            {"81/80", "33/32", "21/20", "16/15", "12/11", "11/10", "10/9", "9/8", "8/7", "7/6", "32/27", "6/5",
             "11/9", "5/4", "14/11", "9/7", "21/16", "4/3", "27/20", "11/8", "7/5", "10/7", "16/11", "40/27",
             "3/2", "32/21", "14/9", "11/7", "8/5", "18/11", "5/3", "27/16", "12/7", "7/4", "16/9", "9/5",
             "20/11", "11/6", "15/8", "40/21", "64/33", "160/81", "2/1"});
        add(justIntonation, "Wendy Carlos Super Just", {},
            {"17/16", "9/8", "6/5", "5/4", "4/3", "11/8", "3/2", "13/8", "5/3", "7/4", "15/8", "2/1"}, 60, 264.);
        add(justIntonation, "Kraig Grady Centaur (7-limit)", "Kraig Grady Centaur",
            {"21/20", "9/8", "7/6", "5/4", "4/3", "7/5", "3/2", "14/9", "5/3", "7/4", "15/8", "2/1"}, 60, 264.);
        add(justIntonation, "Kraig Grady Centaura Subharmonic (11-limit)", "Kraig Grady Centaura Subharmonic",
            {"15/14", "10/9", "40/33", "5/4", "4/3", "10/7", "3/2", "45/28", "5/3", "20/11", "15/8", "2/1"}, 60, 264.);
        add(justIntonation, "Kraig Grady Centaura Harmonic (11-limit)", "Kraig Grady Centaura Harmonic",
            {"33/32", "9/8", "7/6", "5/4", "4/3", "11/8", "3/2", "14/9", "5/3", "7/4", "15/8", "2/1"}, 60, 264.);

        constexpr auto equalTemperament="Equal temperament subsets";
        add(equalTemperament, "11edo machine[6]", {},
            {"218.18181818182", "436.36363636364", "545.45454545455", "763.63636363636",
             "981.81818181818", "2/1"});
        add(equalTemperament, "13edo glacial[7]", {},
            {"184.61538461538", "369.23076923077", "553.84615384615", "738.46153846154",
             "923.07692307692", "1107.69230769231", "2/1"});
        add(equalTemperament, "13edo oneirotonic (5L 3s)", {},
            {"184.61538461538", "369.23076923077", "461.53846153846", "646.15384615385",
             "830.76923076923", "923.07692307692", "1107.69230769231", "2/1"});
        add(equalTemperament, "15edo blackwood[10]", {},
            {"160.0", "240.0", "400.0", "480.0", "640.0", "720.0", "880.0", "960.0", "1120.0", "2/1"});
        add(equalTemperament, "16edo mavila[7]", {},
            {"150.0", "300.0", "525.0", "675.0", "825.0", "975.0", "2/1"});
        add(equalTemperament, "17edo superpyth[12]", {},
            {"141.17647058824", "211.76470588235", "352.94117647059", "423.52941176471",
             "564.70588235294", "635.29411764706", "705.88235294118", "847.05882352941",
             "917.64705882353", "1058.82352941176", "1129.41176470588", "2/1"}, 65, 349.);
        add(equalTemperament, "17edo Rast", "Scale Workshop 17-EDO model of Rast.",
            {"211.76470588235", "352.94117647059", "494.11764705882", "705.88235294118",
             "917.64705882353", "1058.82352941176", "2/1"});
        add(equalTemperament, "22edo porcupine[8]", {},
            {"163.63636363636", "327.27272727273", "490.90909090909", "654.54545454545",
             "818.18181818182", "981.81818181818", "1145.45454545455", "2/1"});
        add(equalTemperament, "22edo orwell[9]", {},
            {"109.09090909091", "272.72727272727", "381.81818181818", "545.45454545455",
             "654.54545454545", "818.18181818182", "927.27272727273", "1090.90909090909", "2/1"});
        add(equalTemperament, "22edo pajara[12]", {},
            {"109.09090909091", "218.18181818182", "327.27272727273", "436.36363636364",
             "545.45454545455", "600.0", "709.09090909091", "818.18181818182", "927.27272727273",
             "1036.36363636364", "1145.45454545455", "2/1"});
        add(equalTemperament, "26edo lemba[10]", {},
            {"138.46153846154", "230.76923076923", "369.23076923077", "461.53846153846", "600.0",
             "738.46153846154", "830.76923076923", "969.23076923077", "1061.53846153846", "2/1"});
        add(equalTemperament, "26edo flattone[12]", {},
            {"46.15384615385", "184.61538461538", "230.76923076923", "369.23076923077",
             "507.69230769231", "553.84615384615", "692.30769230769", "738.46153846154",
             "876.92307692308", "1015.38461538462", "1061.53846153846", "2/1"}, 60, 265.);
        add(equalTemperament, "31edo meantone[19]", {},
            {"77.41935483871", "116.12903225806", "193.54838709677", "232.25806451613",
             "309.67741935484", "387.09677419355", "425.8064516129", "503.22580645161",
             "580.64516129032", "619.35483870968", "696.77419354839", "774.1935483871",
             "812.90322580645", "890.32258064516", "929.03225806452", "1006.45161290323",
             "1083.87096774194", "1122.58064516129", "2/1"});
        add(equalTemperament, "46edo sensi[11]", {},
            {"130.4347826087", "260.86956521739", "391.30434782609", "443.47826086957",
             "573.91304347826", "704.34782608696", "834.78260869565", "886.95652173913",
             "1017.39130434783", "1147.82608695652", "2/1"});
        add(equalTemperament, "362edo barbados[9]", {},
            {"205.52486187845", "248.61878453039", "454.14364640884", "497.23756906077",
             "702.76243093923", "745.85635359116", "951.38121546961", "994.47513812155", "2/1"});

        constexpr auto nonOctave="Non-octave scales";
        add(nonOctave, "Bohlen-Pierce equal (13ed3)", {},
            {"146.3042308358", "292.6084616716", "438.9126925074", "585.2169233432",
             "731.521154179", "877.82538501479", "1024.12961585059", "1170.43384668639",
             "1316.73807752219", "1463.04230835799", "1609.34653919379", "1755.65077002959", "3/1"});
        add(nonOctave, "Bohlen-Pierce just", {},
            {"27/25", "25/21", "9/7", "7/5", "75/49", "5/3", "9/5", "49/25", "15/7", "7/3", "63/25", "25/9", "3/1"});
        add(nonOctave, "Wendy Carlos Alpha", {},
            {"78.0", "156.0", "234.0", "312.0", "390.0", "468.0", "546.0", "624.0", "702.0"});
        add(nonOctave, "Wendy Carlos Beta", {},
            {"63.8", "127.6", "191.4", "255.2", "319.0",
             "382.8", "446.6", "510.4", "574.2", "638.0",
             "701.8"});
        add(nonOctave, "Wendy Carlos Gamma", {},
            {"35.1", "70.2", "105.3", "140.4", "175.5", "210.6", "245.7",
             "280.8", "315.9", "351.0", "386.1", "421.2",
             "456.3", "491.4", "526.5", "561.6", "596.7",
             "631.8", "666.9", "702.0"});
        add(nonOctave, "65 cent Equal Temperament", {},
            {"65.0"});
        add(nonOctave, "88 cent Equal Temperament", {},
            {"88.0"});
        add(nonOctave, "Sevish stacked otonal fragments", {},
            {"9/8", "5/4", "4/3", "3/2", "27/16", "7/4", "2/1", "9/4", "81/32", "45/16", "3/1", "27/8"});

        constexpr auto generatorOffset="Generator offset scales";
        add(generatorOffset, "Blackdye GO", "Blackdye",
            {"44.44444444444", "222.22222222222", "311.11111111111", "488.88888888889",
             "533.33333333333", "711.11111111111", "800.0", "977.77777777778", "1022.22222222222",
             "2/1"});
        add(generatorOffset, "Diasem MV3 GO", "Diasem",
            {"77.41935483871", "270.96774193548", "309.67741935484", "503.22580645161",
             "580.64516129032", "774.1935483871", "812.90322580645", "1006.45161290323", "2/1"}, 71, 493.);
        add(generatorOffset, "Zarlino MV3 GO", "Zarlino",
            {"206.89655172414", "372.41379310345", "579.31034482759", "703.44827586207",
             "910.34482758621", "1075.86206896552", "2/1"}, 65, 355.);
        add(generatorOffset, "Superzarlino MV3 GO", "Superzarlino",
            {"105.88235294118", "141.17647058824", "211.76470588235", "317.64705882353",
             "388.23529411765", "423.52941176471", "529.41176470588", "600.0", "635.29411764706",
             "705.88235294118", "811.76470588235", "847.05882352941", "917.64705882353",
             "1023.52941176471", "1094.11764705882", "1129.41176470588", "2/1"});

        constexpr auto higherRank="Higher rank scales";
        add(higherRank, "Marveldene TE", "The Marveldene, a 2.3.5.7 classic. Septimal Aeolian minor oriented.",
            {"116.013", "200.915", "316.928", "383.829", "499.841",
             "584.744", "700.756", "816.769", "883.67",
             "1017.684", "1084.585", "1200.598"});
        add(higherRank, "Meantone CTE", "Meantone[12], TE optimized with a 2/1 constraint.",
            {"116.472", "196.972", "310.901", "391.401",
             "505.329", "619.258", "699.758", "813.686",
             "894.187", "1008.115", "1088.615", "1202.544"});
        add(higherRank, "Orgone POTE", "Orgone[7], a 2.7.11 classic. POTE optimized.",
            {"229.885", "323.372", "553.257", "646.743",
             "876.628", "970.115", "2/1"});

        constexpr auto miscellaneous="Miscellaneous scales";
        add(miscellaneous, "2ED(5::10)", "Interpolated harmonic segment 2ED(5::10)",
            {"157.82064350028", "6/5", "449.07673980242", "7/5", "698.09923936973", "8/5",
             "915.64128700055", "9/5", "1108.79814393297", "2/1"});

        return result;
    }();
    return catalog;
}
} // namespace cw
