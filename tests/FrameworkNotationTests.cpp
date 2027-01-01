// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "core/Subgroup.h"
#include "core/FrameworkNotation.h"
#include "analysis/MicrotonalChords.h"
#include "core/ScaleBuilder.h"
#include "core/WorkshopPresets.h"
#include "core/KeyboardRows.h"
#include "core/JustScaleGenerator.h"
#include "core/TuningRatio.h"
#include "core/TuningMonzo.h"
#include "core/CustomMarkerScale.h"
#include "core/TuningPresets.h"
#include "core/ScaleAppearance.h"
#include "project/ProjectIO.h"
#include <array>
#include <iomanip>
#include <iostream>
#include <sstream>

namespace {
void require(bool passed, const char *message) {
    if (!passed) throw std::runtime_error(message);
}
void checkScalaRecognition() {
    using namespace cw;
    const Document doc;
    const auto rounded=[](int n,int precision,bool triple=false) {
        std::ostringstream file;
        // A misleading name must not influence the classifier.
        file<<"custom scale\n"<<n<<'\n'<<std::fixed<<std::setprecision(precision);
        const double period=triple?1200.*std::log2(3.):1200.;
        for(int i=1;i<n;++i)file<<period*i/n<<'\n';
        file<<(triple?"3/1":"2/1")<<'\n';
        return parseScala(file.str());
    };
    for(int n=5;n<=72;++n)for(int digits:{2,6}) {
        const auto scale=rounded(n,digits);
        const auto grid=importedScaleGrid(scale,12);
        const auto appearance=frameworkAppearanceGrid(grid);
        KeyboardRows rows(doc,grid,{},{},PitchNotation::Automatic,false);
        require(grid.edo==n && rows.automaticKeyboardEdo()==n && appearance && appearance->edo==n &&
                tuningDisplayName(scale,12)==std::to_string(n)+" EDO","Rounded EDO disagrees across views");
        require(grid.scale==scale && parseScala(serializeScala(grid.scale,n))==scale,
                "Recognizing a Scala keyboard rewrote its source intervals");
        Marker marker{.type="scale",.scaleId="tuning",.scaleGrid=grid,.disabledDegrees={1,n-1}};
        KeyboardRows masked(doc,grid,{},{},PitchNotation::Automatic,false);
        masked.setMarkerMask(doc,&marker);
        require(masked.count()==n-2 && masked.compatibleReferenceEdo()==n && masked.automaticKeyboardEdo()==n,
                "Disabled degrees changed the keyboard reference");
        for(int i=-n;i<=n;++i) {
            const auto &original=rows.row(i);
            if(original.degree==1 || original.degree==n-1)continue;
            const auto &visible=masked.row(masked.visibleIndex(i));
            require(visible.degree==original.degree && visible.period==original.period &&
                    visible.frequency==original.frequency && visible.face==original.face && visible.name==original.name,
                    "Filtering changed a surviving key's identity");
        }
        marker.disabledDegrees.clear();
        masked.setMarkerMask(doc,&marker);
        require(masked.count()==n && masked.row(1).degree==1,"Re-enabled degree was still hidden");
    }
    const auto tritave=rounded(13,2,true);
    KeyboardRows lambda(doc,importedScaleGrid(tritave,12),{},{},PitchNotation::Automatic,false);
    require(lambda.resolved()==PitchNotation::Lambda && !lambda.automaticKeyboardEdo() &&
            tuningDisplayName(tritave,12)=="13 EDT","Tritave mistaken for octave");
    auto unequal=rounded(17,6);
    unequal.name="17 equal divisions of 2/1";
    unequal.intervals[0]="70.588255";
    const auto custom=importedScaleGrid(unequal,31);
    require(custom.edo==31 && tuningDisplayName(unequal,31)==unequal.name && !frameworkAppearanceGrid(custom) &&
            !KeyboardRows(doc,custom,{},{},PitchNotation::Automatic,false).automaticKeyboardEdo(),
            "Intentional fine tuning was overridden by the name or a coarse tolerance");
    auto mapped=rounded(17,6);
    mapped.keyboardMapping=KeyboardMapping{};
    require(tuningDisplayName(mapped,12)==mapped.name && importedScaleGrid(mapped,12).scale==mapped &&
            !frameworkAppearanceGrid({mapped,12}),"Keyboard mapping was lost during recognition");
}
void checkScalePeriods() {
    using namespace cw;
    const auto close=[](double a,double b) {return std::abs(a-b)<1e-8;};
    const auto rejects=[](auto fn) {
        try {fn();} catch (const std::exception &) {return true;}
        return false;
    };
    for (auto input:{"","1/1","1/2","0/1","3/0","-3/1","1.5/1","1/2/3","0","-1","NaN",
                     "Infinity","inf cents","1e999","1e8 cents","18446744073709551616/1","0.9 c","12 cents!"})
        require(rejects([&]{parseScalePeriod(input);}),"Invalid or unrepresentable period accepted");
    require(parseScalePeriod("120001 cents").cents==120001. &&
            parseScalePeriod(" 22 / 18 ").token=="22/18","Period size or exact fraction was lost");
    Document doc;
    const auto legacy=projectData(doc,true);
    require(!legacy.at("tuning").contains("period") && usesDefaultPitchSnapTuning(parseProjectData(legacy)),
            "Missing period should select the old octave grid");
    const double tonic=standardHz(60);
    const auto integerScala=parseScala("Tritave\n1\n3\n");
    require(scalePeriod(integerScala).token=="3/1" && parseScalePeriod("3").cents==3.,
            "An integer Scala equave was mistaken for cents");
    for (int edo:{12,19,24}) {
        doc.edo=edo;
        doc.tuning=withScalePeriod(TuningScale{},"2/1");
        require(doc.tuning==TuningScale{} && close(TuningSnapGrid(doc).rowFrequency(edo),2*tonic),
                "Default EDO octave changed");
    }
    doc.edo=7;
    const auto before=doc;
    const double period=1200.*std::log2(11./9.);
    for (auto input:{"3/1","11/9","7/3","5/4","347.408 cents","350"}) {
        doc.tuning=withScalePeriod(doc.tuning,input);
        const auto p=parseScalePeriod(input);
        const auto exported=parseScala(serializeScala(doc));
        require(exported.intervals.back()==p.token && close(scaleCents(exported).back(),p.cents) &&
                close(scaleCents(exported)[1],p.cents/7.),"Scala export lost a period or step");
        require(close(TuningSnapGrid(doc).rowFrequency(-7),tonic/std::exp2(p.cents/1200.)),
                "Negative period indexing failed");
    }
    const auto syntonic=tuningMonzo({81,80});
    const auto third=tuningMonzo({5,4});
    const auto ditone=tuningMonzo({81,64});
    const std::array basis{2,3,5};
    const auto coords=monzoCoordinates(syntonic.value(),basis);
    require(coords==std::vector<int>{-4,4,-1} && monzoRatio(*syntonic)==TuningRatio{81,80} &&
            combineMonzos(*ditone,*third,true)==syntonic && combineMonzos(*syntonic,*third)==ditone &&
            monzoRatio(*combineMonzos({},*syntonic,true))==TuningRatio{80,81},
            "Rational composition, division or inversion changed the monzo");
    require(mapMonzo(*coords,std::array{12,19,28})==0 && mapMonzo(*coords,std::array{53,84,123})==1 &&
            !mapMonzo(*coords,std::array{12,19}) && !monzoCoordinates(*syntonic,std::array{2,3,7}) &&
            !monzoRatio({{2,64}}) && !tuningMonzo({0,1}),
            "A val mapped the wrong comma or silently ignored an unsupported prime");
    for (int index:{1,6,7,8,10,11,13,14}) {
        const auto &method=scaleBuilderSpecs()[index];
        std::vector<std::string> input;
        for(const auto &field:method.fields)
            input.emplace_back(field.label=="Period" || field.label=="Equave"?"3/1":field.initial);
        const auto grid=buildScale(index,input);
        require(close(scalePeriod(grid.scale).cents,1200.*std::log2(3.)),
                "A periodic generator reverted to an octave");
    }
    const auto repeated=buildScale(1,std::array<std::string,5>{"3/2","4","2","5/4","2"});
    require(close(scalePeriod(repeated.scale).cents,2400.*std::log2(5./4.)),
            "The repetition count was mistaken for the size of a period");
    const auto built=buildScale(0,std::array<std::string,3>{"7","11/9",""});
    doc.tuning=built.scale;
    require(built.edo==7 && doc.tuning.equalPeriod=="11/9" && close(minimumTuningStepCents(doc.tuning,7),period/7.),
            "Builder did not retain equal divisions of 11/9");
    const auto degrees=scaleCents(doc.tuning,doc.edo);
    require(degrees.size()==8 && close(degrees[1],period/7.) && close(degrees.back(),period),
            "Boundary counted as an internal degree");
    const auto seventh=tonic*11./9.;
    const auto grid=tuningGrid(doc,tonic*.999,seventh*1.001);
    require(std::ranges::any_of(grid,[&](double hz){return close(hz,seventh);}) &&
            close(tuningSnap(seventh*1.001,doc),seventh),"Roll and snapping disagree at the period seam");
    KeyboardRows rows(doc,built,{},KeyboardLayout{},PitchNotation::Automatic,false);
    require(rows.resolved()==PitchNotation::Degree && rows.row(7).period==1 && rows.row(7).degree==0 &&
            close(rows.row(7).frequency,seventh) && rows.row(7).name=="0@1" && !frameworkAppearanceGrid(built),
            "Degree fallback changed the non-octave grid or its actual pitch");
    for(const auto &[count,token]:{std::pair{12,"3/1"},std::pair{17,"11/9"},std::pair{73,"2/1"}}) {
        const PatternPitchGrid grid{withScalePeriod(TuningScale{},token),count};
        for(auto mode:{PitchNotation::Automatic,PitchNotation::TwelveTone}) {
            KeyboardRows keys(doc,grid,{},KeyboardLayout{},mode,false);
            KeyboardRows reference(doc,grid,{},KeyboardLayout{},PitchNotation::Reference,false);
            require(keys.resolved()==PitchNotation::Degree && !keys.warning() &&
                    keys.row(-1).name==std::to_string(count-1)+"@-1" && keys.row(count).name=="0@1" &&
                    keys.label(keys.row(1).frequency)=="1@0" && keys.row(1).frequency==reference.row(1).frequency &&
                    reference.row(1).name==describePitch(keys.row(1).frequency,doc.referenceHz,false).name,
                    "Unknown equal divisions need degree labels without changing explicit reference notation");
        }
    }
    // Explicit periods must not inherit the tolerance used for rounded Scala degrees.
    for(auto token:{"1199.9995 cents","1200.0005 cents"}) {
        const auto scale=withScalePeriod(TuningScale{},token);
        for(int n=5;n<=72;++n) {
            const PatternPitchGrid pitch{scale,n};
            KeyboardRows imported(doc,{parseScala(serializeScala(scale,n)),n},{},{},PitchNotation::Automatic,false);
            require(imported.resolved()==PitchNotation::Degree && !imported.compatibleReferenceEdo(),
                    "Scala round trip lost the explicit period near 1200 cents");
            for(auto mode:{PitchNotation::Automatic,PitchNotation::TwelveTone,PitchNotation::Kud,
                           PitchNotation::Frequency,PitchNotation::Degree,PitchNotation::Reference}) {
                KeyboardRows keys(doc,pitch,{},KeyboardLayout{},mode,false,60,nullptr,{},n);
                const bool explicitLabel=mode==PitchNotation::Reference || mode==PitchNotation::Frequency;
                require(!keys.automaticKeyboardEdo() && !keys.compatibleReferenceEdo() && !keys.activeReferenceEdo() &&
                        keys.resolved()==(explicitLabel?mode:PitchNotation::Degree) &&
                        bool(keys.warning())==(mode==PitchNotation::Kud) && keys.row(1).face==KeyFace::White &&
                        (explicitLabel || keys.row(-1).name==std::to_string(n-1)+"@-1") &&
                        close(hzToCents(keys.row(n).frequency,keys.row(0).frequency),scalePeriod(scale).cents),
                        "A custom period close to an octave acquired EDO notation or changed frequency");
            }
        }
    }
    const PatternPitchGrid rounded{{"scala","rounded",{"240.0001","479.9999","720.0","960.0","2/1"}},5};
    require(KeyboardRows(doc,rounded,{},{},PitchNotation::Automatic,false).automaticKeyboardEdo()==5,
            "Rounding an interior Scala degree should not disable an octave keyboard");
    const auto &catalog=workshopPresets();
    const auto pelog=std::ranges::find(catalog,"Pelog",&WorkshopPreset::title);
    require(pelog!=catalog.end(),"Missing Pelog preset");
    PatternPitchGrid pelogGrid{pelog->scale,7};
    pelogGrid.scale.rootCents=-900.;
    KeyboardRows automatic(doc,pelogGrid,{},KeyboardLayout{},PitchNotation::Automatic,true);
    KeyboardRows pelogDegrees(doc,pelogGrid,{},KeyboardLayout{},PitchNotation::Degree,true);
    require(automatic.row(0).name=="C4" && automatic.row(1).name=="Db4 +20.00 cent" &&
            automatic.row(2).name=="Eb4 -30.00 cent" && automatic.row(7).name=="C5 +15.00 cent" &&
            automatic.label(automatic.row(14).frequency)=="C6 +30.00 cent" &&
            pelogDegrees.row(1).name=="1@0" && automatic.row(1).frequency==pelogDegrees.row(1).frequency,
            "Pelog lost its actual period, reference names or explicit degree notation");
    const double freePitch=automatic.row(1).frequency*std::exp2(4.5/1200.);
    require(automatic.label(freePitch)=="Db4 +24.50 cent","Reference pitch offsets must not be appended twice");
    ScaleAppearance names;
    names.degrees[0].noteName="Root{oct}";
    KeyboardRows named(doc,built,names,KeyboardLayout{},PitchNotation::Automatic,false);
    require(named.row(0).name=="Root4" && named.row(7).name=="Root4" && named.row(28).name=="Root5" &&
            named.label(seventh)=="Root4",
            "Physical octave labels changed with the period counter");
    const ChordTuning analysis(doc.tuning,7,doc.referenceHz);
    require(!analysis.edo && close(analysis.at(7),doc.tuning.rootCents+period) &&
            analysis.nearest(doc.tuning.rootCents+period)->degree==7,"Analysis used octave steps");
    const PatternPitchGrid tritave{withScalePeriod(TuningScale{},"3/1"),13};
    KeyboardRows lambda(doc,tritave,{},KeyboardLayout{},PitchNotation::Automatic,false);
    require(lambda.resolved()==PitchNotation::Lambda && close(lambda.row(13).frequency,tonic*3.),
            "Equal tritave did not select Lambda notation");
    auto fixed=parseScala("Fixed\n3\n9/8\n5/4\n2/1\n");
    for (auto input:{"11/9","5/4"})
        require(rejects([&]{withScalePeriod(fixed,input);}),"Outside or duplicate boundary accepted");
    require(fixed.intervals.back()=="2/1" && withScalePeriod(fixed,"3/1").intervals==
            std::vector<std::string>{"9/8","5/4","3/1"},"Fixed intervals were folded or stretched");
    const auto custom=customMarkerScaleGrid({"Custom","1/1 3/2 2/1 5/2",0,0.,4,0,"3/1"});
    require(custom.scale.intervals==std::vector<std::string>{"3/2","2/1","5/2","3/1"},
            "An internal physical octave was dropped from the custom tritave");
    fixed.keyboardMapping=parseKeyboardMapping("2\n60\n64\n60\n60\n440\n1\n0\n1\n");
    fixed=withScalePeriod(fixed,"3/1");
    require(fixed.keyboardMapping->formalOctave==1 && close(mappedKeyHz(fixed,62).value(),440.*9./8.),
            "KBM formal octave must count scale steps");
    auto midi=doc;
    importKeyboardMapping(midi,"2\n60\n64\n60\n60\n440\n7\n0\n1\n");
    require(midi.tuning.intervals.back()=="11/9" && close(mappedKeyHz(midi.tuning,62).value(),440.*11./9.) &&
            close(tuningSnap(440.*11./9.,midi),440.*11./9.),"KBM replaced a custom period");
    doc.patterns.front().pitchGrid=tritave;
    doc.markers.push_back(Marker{.id=newId(),.type="scale",.scaleId="tuning",.scaleGrid=built});
    const auto saved=projectData(doc,false);
    require(saved.at("formatVersion")==93 && projectData(before,false).at("formatVersion")<93,
            "Only projects with custom equal periods should require format 93");
    const auto reopened=parseProjectData(saved);
    require(reopened.tuning==doc.tuning && reopened.patterns.front().pitchGrid==tritave &&
            reopened.markers.front().scaleGrid==built && close(tuningSnap(tonic*3.,reopened,
                patternTuningGrid(reopened,reopened.patterns.front())),tonic*3.),"Project period round trip failed");
    auto decorated=doc;
    ScaleAppearance style;
    style.degrees[2]={"II","Custom{oct}","#102030","#708090"};
    decorated.appearance.set(style);
    decorated.scaleBuildSource=ScaleBuildSource{"Equal temperament","",{"7","11/9",""},false};
    style.degrees[2].noteName="Pattern";
    decorated.patterns.front().appearance.set(style);
    decorated.patterns.front().scaleBuildSource=ScaleBuildSource{"Equal temperament","",{"13","3/1",""},false};
    decorated.markers.front().appearance.degrees[0].noteName="Marker";
    const auto roundTrip=parseProjectData(projectData(decorated,false));
    require(roundTrip==decorated && roundTrip.appearance.get().degrees.at(2).noteName=="Custom{oct}" &&
            roundTrip.patterns.front().appearance.get().degrees.at(2).noteName=="Pattern" &&
            roundTrip.markers.front().appearance.degrees.at(0).noteName=="Marker" && !hasScaleAppearance(doc.appearance.get()),
            "Project, pattern and marker styles or sources leaked across snapshots");
    const auto &pattern=roundTrip.patterns.front();
    KeyboardRows styled(roundTrip,*pattern.pitchGrid,pattern.appearance.get(),KeyboardLayout{},PitchNotation::Automatic,false);
    require(styled.row(2).name.starts_with("Pattern") && styled.row(2).background==0x102030,
            "The saved pattern appearance did not reach the keyboard");
    auto invalid=saved;
    invalid["tuning"]["period"]="1/2";
    require(rejects([&]{parseProjectData(invalid);}),"Invalid saved period loaded");
    History history;
    history.commit(before,doc);
    require(history.undo(doc) && doc==before && history.redo(doc) && doc.tuning==built.scale &&
            doc.patterns.front().pitchGrid==tritave,"Period history did not round-trip");
}
void checkRankScales() {
    using namespace cw;
    const auto close=[](double a,double b) {return std::abs(a-b)<1e-8;};
    using Inputs=std::vector<std::string>;
    const auto build=[](const Inputs &v){return buildScale(1,v);};
    const auto rejects=[&](const Inputs &v) {
        try {build(v);} catch(const std::invalid_argument &){return true;}
        return false;
    };
    require(scaleBuilderSpecs()[1].name=="Rank-N" &&
            build({"3/2","5","1","2/1","1"}).scale.intervals==
                Inputs{"9/8","81/64","4/3","3/2","27/16","243/128","2/1"},
            "The default two-generator chain changed");
    const Inputs rank3{"3/2","1","0","2/1","1","5/4","1","0"};
    const auto grid=build(rank3);
    require(grid.scale.intervals==Inputs{"5/4","3/2","15/8","2/1"} &&
            scaleBuildAnalysis(1,rank3,grid).size()==3,"Rank-3 is missing the mixed generator or analysis");
    require(build({"3/2","1","0","2/1","1","5/4","0","1"}).scale.intervals==
            Inputs{"6/5","3/2","8/5","2/1"},"Downward generator changed another axis");
    require(build({"5/4","1","0","3/1","1","7/4","1","0","11/8","1","0"}).scale.intervals==
            Inputs{"385/384","5/4","11/8","55/32","7/4","35/16","77/32","3/1"},
            "Rank-4 fixed the period or the first generator to an octave or fifth");
    require(build({"3/2","2","0","2/1","2","5/4","2","0"}).scale.intervals==
            Inputs{"5/4","3/2","15/8","2/1","5/2","3/1","15/4","4/1"},
            "Rank-N repeated the wrong generator range");
    const auto folded=scaleCents(build({"700c","1","0","2/1","1","5\\12","1","0"}).scale);
    require(folded.size()==4 && close(folded[1],500.) && close(folded[2],700.) && close(folded[3],1200.),
            "Equivalent combinations did not merge at the period");
    require(rejects({"3/2","2","0","2/1","2","5/4","1","0"}) &&
            rejects({"3/2","1","0","2/1","1","5/4","2"}) &&
            rejects({"3/2","91","0","2/1","1","5/4","90","0"}),
            "Uneven repeats, partial rows or an oversized generator box were accepted");
    Inputs large=rank3;
    for(int row=2;row<32;++row)large.insert(large.end(),{"7/4","0","0"});
    Document saved;
    saved.tuning=build(large).scale;
    saved.scaleBuildSource=ScaleBuildSource{"Rank-N","",large,false};
    const auto loaded=parseProjectData(projectData(saved,false));
    require(loaded.scaleBuildSource==saved.scaleBuildSource && build(loaded.scaleBuildSource->inputs).scale==saved.tuning &&
            saved.tuning.name=="Rank-33" && saved.tuning.intervals==grid.scale.intervals,
            "Rank-N source lost rows after reopening");
    const Inputs rank5{"3/2","5","1","2/1","1","5/4","1","0","7/4","1","0","11/8","1","0"};
    Marker marker{.id=newId(),.type="scale",.label="Rank-N · C3 +12.5¢",.scaleId="tuning",.scaleGrid=build(rank5)};
    require(marker.scaleGrid->scale.name=="Rank-5" && marker.scaleGrid->scale.intervals.size()==56,
            "The four generator rows and period did not produce Rank-5");
    marker.scaleBuildSource=ScaleBuildSource{"Rank-N","",rank5,false};
    marker.scaleGrid->scale.name="Rank-N";
    marker.scaleRootOctave=3;
    marker.scaleRootOffsetCents=12.5;
    marker.scaleGrid->scale.rootCents=-2087.5;
    saved.markers.push_back(marker);
    const auto migrated=parseProjectData(projectData(saved,false)).markers.back();
    require(migrated.label=="Rank-5 · C3 +12.5¢" && migrated.scaleGrid->scale.name=="Rank-5" &&
            migrated.scaleBuildSource==marker.scaleBuildSource,"Old Rank-N marker lost its rank, root or offset");
    large.insert(large.end(),{"11/8","1","0"});
    require(rejects(large),"Excess generator rows were accepted");
}

void checkAdvancedScales() {
    using namespace cw;
    const auto defaults=[](std::size_t i) {
        std::vector<std::string> inputs;
        for (auto f:scaleBuilderSpecs()[i].fields) inputs.emplace_back(f.initial);
        return inputs;
    };
    const auto rejected=[](auto action) {
        try {action();} catch (const std::exception &) {return true;}
        return false;
    };
    for (std::size_t i=0;i<scaleBuilderSpecs().size();++i) {
        const auto v=defaults(i);
        const auto grid=buildScale(i,v);
        require(!scaleBuildAnalysis(i,v,grid).empty(),"A builder has no method-specific analysis");
    }
    const auto series=buildScale(2,defaults(2)),sub=buildScale(3,defaults(3));
    require(series.scale.structure==ScaleStructure::Aperiodic && series.scale.pitchIds.front()==8 &&
            series.scale.pitchIds.back()==16 && sub.scale.pitchIds.front()==16 && sub.scale.pitchIds.back()==8,
            "Harmonic endpoints lost their partial identities");
    const auto oldSeries=buildScale(2,std::array<std::string,3>{"8","16","1"});
    require(oldSeries.scale.periodic() && scalePeriod(oldSeries.scale).token=="2/1" &&
            oldSeries.scale.intervals==series.scale.intervals,"Legacy series changed");
    Document doc;
    doc.tuning=series.scale;
    const double root=doc.referenceHz*std::exp2(series.scale.rootCents/1200.);
    const auto hz=tuningGrid(doc,root*.25,root*8.);
    require(hz.size()==9 && std::abs(hz.back()-root*2.)<1e-7 && tuningSnap(root*3.,doc)==hz.back() &&
            tuningSnap(root*.5,doc)==hz.front(),"Harmonic series wrapped or dropped the last pitch");
    const AppearancePitchGrid grid(series,doc.referenceHz);
    require(grid.size()==9 && grid.match(root)->id==8 && grid.match(root*2.)->id==16 &&
            !grid.match(root*4.) && !grid.match(root*.5),"Endpoint styles wrap at a fictitious period");
    const FrameworkNotation notation(series.scale,0,doc.referenceHz,false);
    require(frameworkAppearanceGrid(series) && notation.label(hz.back()).rgb &&
            notation.label(hz.back()).name!=notation.label(root).name &&
            !notation.label(root*4.).rgb && !notation.label(root*.5).rgb,
            "Color notation must stop at non-repeating pitches");
    const TuningSnapGrid snap(doc);
    const auto bounds=snap.rowBounds(hz[7]);
    require(std::abs(bounds.second-std::sqrt(hz[7]*hz[8]))<1e-7 &&
            std::abs(bounds.first-std::sqrt(hz[6]*hz[7]))<1e-7,"Rows do not meet at actual pitch midpoints");
    ScaleAppearance styles;
    styles.degrees[16]={"","Last{oct}","#102030","#112233"};
    doc.appearance.set(styles);
    KeyboardRows rows(doc,series,styles,KeyboardLayout{},PitchNotation::Automatic,false);
    require(rows.count()==9 && rows.row(8).name=="Last5" && rows.row(8).background==0x102030 &&
            !rows.row(0).periodBoundary && !rows.row(0).background,"Independent final pitch reference or color lost");
    const auto path=std::filesystem::temp_directory_path()/(newId()+"-appearance.json");
    saveScaleAppearancePreset(path,series,styles);
    require(loadScaleAppearancePreset(path,series)==styles && rejected([&]{loadScaleAppearancePreset(path,oldSeries);}),
            "Non-repeating appearance preset identity lost");
    std::filesystem::remove(path);
    doc.patterns.front().pitchGrid=sub;
    doc.patterns.front().appearance.set(styles);
    doc.markers.push_back(Marker{.id=newId(),.type="scale",.scaleId="tuning",.scaleGrid=series});
    doc.markers.front().appearance=styles;
    require(parseProjectData(projectData(doc,false))==doc,"Non-repeating project, pattern or marker lost metadata");
    require(rejected([&]{scalePeriod(series.scale);}) && rejected([&]{serializeScala(doc);}) &&
            rejected([&]{withScalePeriod(series.scale,"3/1");}),"Non-repeating input was treated as periodic");
    auto bad=series.scale;
    bad.pitchIds[1]=bad.pitchIds[0];
    require(rejected([&]{scaleCents(bad);}),"Duplicate pitch IDs accepted");
    const auto chord=buildScale(4,defaults(4));
    auto extended=defaults(4);extended[0]="4:5:6:7:8";
    const auto larger=buildScale(4,extended);
    require(chord.scale.structure==ScaleStructure::Finite &&
            chord.scale.pitchIds.back()==larger.scale.pitchIds.back(),"Inserting a chord tone changed an existing ID");
    auto jiInput=defaults(16);jiInput[ji::Mode]="Harmonic Series";jiInput[ji::Size]="8";
    require(buildScale(16,jiInput).scale.pitchIds==series.scale.pitchIds,"JI partial identity diverged");
    auto mos=defaults(7);
    const auto initial=buildScale(7,mos);
    const auto boundsFor=[&] {
        const auto result=scaleBuildAnalysis(7,mos,buildScale(7,mos));
        for (const auto &[key,value]:result) if (key=="Farey bounds") return value;
        return std::string{};
    };
    require(boundsFor().starts_with("1/2 < g < 3/5"),"Incorrect Farey parents for 5L 2s");
    mos[6]="1";
    require(buildScale(7,mos).scale.intervals!=initial.scale.intervals,"Rotation did not rotate the MOS");
    mos[6]="0";mos[7]="descending";
    require(boundsFor().starts_with("2/5 < g < 1/2"),"Descending MOS did not reflect its Farey parents");
    auto shell=defaults(12);shell[5]="1";
    const auto exact=buildScale(12,shell);
    require(!exact.scale.periodic() && exact.scale.partialIds && exact.scale.pitchIds.front()==32 &&
            exact.scale.pitchIds.back()>32,"Exact shell should retain its partial IDs");
    require(buildScale(7,mos).scale.intervals!=initial.scale.intervals,"MOS direction did not affect the generator chain");
    for (const auto &preset:regular::presets()) {
        const auto v=regular::defaultInputs(preset);
        const auto analysis=scaleBuildAnalysis(15,v,buildScale(15,v),"3/2");
        int basis=0;
        for (const auto &[key,result]:analysis) {
            if (key=="Comma basis") {
                ++basis;
                require(result.ends_with(preset.rank==3?"(0, 0, 0)":"(0, 0)"),"A tempered comma is outside the kernel");
            }
        }
        require(basis==(preset.primeLimit==7 && preset.rank==2?2:1) &&
                analysis.back().second==(preset.rank==3?"(0, 1, 0)":"(0, 1)"),"Incorrect mapping rank or fifth");
    }
}
void checkKeyboardRows() {
    using namespace cw;
    Document doc;
    KeyboardLayout layout;
    // The natural keyboard's staff names are independent of the patent val.
    {
        KeyboardLayout custom;
        custom.arrowBases=FifthRange{0,0,7};
        custom.bothNames=true;
        require(fifthBaseName(0)=="C" && fifthBaseName(6)=="F♯" && fifthBaseName(7)=="C♯" &&
                fifthBaseName(-5)=="D♭","Fifths coordinates must count from C");
        const PatternPitchGrid pitch{TuningScale{},17};
        KeyboardRows shifted(doc,pitch,{},custom,PitchNotation::Kud,false,60);
        require(shifted.row(1).name=="C^4 / D♭4" && shifted.row(2).name=="C♯4 / Dv4",
                "17 EDO C to C sharp bases or parallel spelling failed");
        require(parseKeyboardLayoutData(keyboardLayoutData(custom))==custom,
                "Fifths range must round-trip with the keyboard layout");
        custom.bothNames=false;
        custom.arrowBases=FifthRange{-1,0,7};
        KeyboardRows lower(doc,pitch,{},custom,PitchNotation::Kud,false,60);
        require(lower.row(2).name=="Dv4" && lower.row(2).frequency==shifted.row(2).frequency,
                "Shifting the plain-note range failed to respell C sharp as down D");
        custom.arrowBases=FifthRange{0,5,5};
        KeyboardRows flat(doc,pitch,{},custom,PitchNotation::Kud,true,60);
        require(flat.row(1).name=="D♭4" && flat.row(2).name=="Dv4","Flat-side fifth range ignored");
        for(int n=5;n<=72;++n) {
            const PatternPitchGrid grid{TuningScale{},n};
            KeyboardRows standard(doc,grid,{},layout,PitchNotation::Kud,true,60);
            KeyboardRows limited(doc,grid,{},custom,PitchNotation::Kud,true,60);
            require(bool(limited.fifthChain())==(n>=8),"Wrong lower limit on custom fifth chains");
            for(int i=-n;i<=n;++i) {
                const auto &a=standard.row(i),&b=limited.row(i);
                require(a.frequency==b.frequency && a.face==b.face,"Changing names moved a key");
                if(n<8) {
                    require(a.name==b.name && a.aliases==b.aliases,"Custom range changed a small EDO");
                    continue;
                }
                const auto &s=b.spelling;
                const int base=int(std::string_view("FCGDAEB").find(s.nominal))-1+s.alteration*7;
                const int count=std::abs(limited.sharpSteps())==1?n:std::min(11,n);
                require(base>=6-count && base<=5 && (base*((limited.sharpSteps()+4*n)/7)+s.arrows-i)%n==0,
                        "A restricted arrow label is outside the chain or identifies the wrong EDO step");
            }
        }
    }
    const auto checkStaff=[&](int edo,std::string_view sharps,std::string_view flats,int blackCount) {
        for(bool preferFlats:{false,true}) {
            auto paired=layout;
            paired.bothNames=true;
            const PatternPitchGrid grid{TuningScale{},edo};
            KeyboardRows rows(doc,grid,{},layout,PitchNotation::Automatic,preferFlats);
            KeyboardRows both(doc,grid,{},paired,PitchNotation::TwelveTone,preferFlats);
            std::string names;
            int black=0;
            for(int i=0;i<edo;++i) {
                const auto &key=rows.row(i);
                const auto &other=both.row(i);
                if(i)names+=' ';
                names+=key.name;
                const bool accidental=key.name.find("♯")!=key.name.npos || key.name.find("♭")!=key.name.npos;
                black+=accidental;
                require(key.face==(accidental?KeyFace::Black:KeyFace::White) && other.face==key.face &&
                        key.width==layout.layers[int(key.face)].width && !key.spelling.arrows,
                        "Staff keyboard faces must follow the written naturals");
                require(other.aliases.size()==(accidental?2u:1u) && other.aliases.front()==key.name &&
                        other.name==(accidental?key.name+" / "+other.aliases.back():key.name),
                        "Staff keyboard primary and alternate spellings disagree");
                const auto expected=standardHz(60)*std::exp2(double(i)/edo);
                require(std::abs(hzToCents(key.frequency,expected))<1e-6 && rows.at(expected).index==i &&
                        rows.label(expected)==key.name && rows.label(expected*std::exp2(3./1200.))==key.name+" +3.00 cent",
                        "A staff spelling changed the original EDO pitch or cent offset");
            }
            require(names==(preferFlats?flats:sharps) && black==blackCount &&
                    rows.row(-edo).name=="C3" && rows.row(edo).name=="C5",
                    "Staff keyboard sequence differs from its reference");
            ScaleAppearance manual;
            manual.wart=edo==13?"13b":std::to_string(edo);
            KeyboardRows explicitVal(doc,grid,manual,layout,PitchNotation::Automatic,preferFlats);
            KeyboardRows kud(doc,grid,{},layout,PitchNotation::Kud,preferFlats);
            for(int i=0;i<edo;++i)require(explicitVal.row(i).name==kud.row(i).name,
                                         "A conventional layout overrode an explicit fifth mapping");
        }
    };
    checkStaff(6,"C4 D4 E4 F♯4 G♯4 A♯4","C4 D4 E4 G♭4 A♭4 B♭4",3);
    checkStaff(10,"C4 C♯4 D4 E4 E♯4 F4 G4 A4 A♯4 B4","C4 D♭4 D4 E4 F♭4 F4 G4 A4 B♭4 B4",3);
    checkStaff(11,"C4 C♯4 D4 D♯4 E4 F4 F♯4 G4 A4 A♯4 B4","C4 D♭4 D4 E♭4 E4 F4 G♭4 G4 A4 B♭4 B4",4);
    checkStaff(13,"C4 C♯4 D4 D♯4 E4 E♯4 F4 F♯4 G4 A4 A♯4 B4 B♯4",
                  "C4 D♭4 D4 E♭4 E4 F♭4 F4 G♭4 G4 A4 B♭4 B4 C♭5",6);
    {
        KeyboardRows flat(doc,{TuningScale{},13},{},layout,PitchNotation::Automatic,true);
        require(flat.row(-1).name=="C♭4" && flat.row(-1).spelling.period==4 &&
                flat.row(-1).aliases.back()=="B♯3","Archaeotonic enharmonics must straddle the octave");
        KeyboardRows subset(doc,{TuningScale{},8},{},layout,PitchNotation::Automatic,false);
        KeyboardRows quarter(doc,{TuningScale{},24},{},layout,PitchNotation::Automatic,false);
        for(int i=-8;i<=8;++i) {
            const auto &key=subset.row(i);
            const auto &source=quarter.row(i*3);
            require(key.name==source.name && key.aliases==source.aliases &&
                    std::abs(hzToCents(key.frequency,source.frequency))<1e-6,"8 EDO must follow every third 24-EDO spelling");
        }
    }
    for(int n:{9,16,18,23}) {
        const PatternPitchGrid grid{TuningScale{},n};
        const int sharp=n==18?2:1;
        KeyboardRows melodic(doc,grid,{},layout,PitchNotation::Automatic,false);
        KeyboardRows flat(doc,grid,{},layout,PitchNotation::Automatic,true);
        KeyboardRows harmonic(doc,grid,{},layout,PitchNotation::Kud,false);
        require(melodic.sharpSteps()==sharp && harmonic.sharpSteps()==-sharp,
                "Antidiatonic melodic and harmonic sharp directions");
        const int e=n==9?2:n==23?6:4;
        require(melodic.row(e+sharp).name=="E♯4" && flat.row(n-sharp).name=="C♭5",
                "Melodic sharps must raise and flats must lower");
        if(n==18)require(melodic.row(e+1).name=="E^4" && flat.row(n-1).name=="Cv5","18 EDO arrow steps");
        if(n==23)require(melodic.row(e+2).name=="Ex4" && flat.row(e+2).name=="F♭♭4","23 EDO double accidentals");
        for(int i=-n;i<=n;++i)require(melodic.row(i).frequency==harmonic.row(i).frequency &&
            melodic.row(i).face==flat.row(i).face && melodic.row(i).face==harmonic.row(i).face,
            "Changing antidiatonic spelling must leave pitches and key faces intact");
    }
    {
        TuningScale shifted;
        shifted.rootCents=-800.;
        KeyboardRows whole(doc,{shifted,6},{},layout,PitchNotation::Automatic,false);
        require(whole.row(-1).name=="B3" && whole.row(0).name=="C♯4" && whole.row(2).name=="F4" &&
                whole.row(5).name=="B4" && whole.row(6).name=="C♯5","Wrong whole-tone transposition");
        shifted.rootCents=-700.;
        KeyboardRows mosh(doc,{shifted,10},{},layout,PitchNotation::Automatic,false);
        KeyboardRows smitonic(doc,{shifted,11},{},layout,PitchNotation::Automatic,false);
        require(mosh.row(0).name=="D4" && mosh.row(2).name=="E♯4" && mosh.row(8).name=="C5" &&
                smitonic.row(0).name=="D4" && smitonic.row(6).name=="A4" && smitonic.row(9).name=="C5",
                "D-rooted mosh and Smitonic spellings must cross C at the correct step");
    }
    for(int n:{6,10,11,12,13,14,17,19,22,24,31,53,72,118}) {
        PatternPitchGrid grid{TuningScale{},n};
        KeyboardRows rows(doc,grid,{},layout,PitchNotation::Automatic,false);
        require(rows.count()==n && rows.resolved()==(n<=72?PitchNotation::Kud:PitchNotation::Degree),
                "EDO notation capability");
        for(int i=-n;i<=2*n;++i) {
            const auto &r=rows.row(i);
            require(rows.at(r.frequency).index==i && r.lower<r.frequency && r.frequency<r.upper &&
                    std::abs(hzToCents(rows.row(i+1).lower,r.upper))<1e-7,"EDO row seam");
        }
        if(n==13)require(rows.sharpSteps()==1 && KeyboardRows(doc,grid,{},layout,PitchNotation::Kud,false).sharpSteps()==-3,
                         "Archaeotonic and explicit 13b sharpness");
        if(n==14)require(rows.sharpSteps()==0,"14edo collapsed sharp");
        if(n==19)require(rows.sharpSteps()==1,"19edo sharpness");
        if(n==17) {
            const auto has=[](const auto &r,std::string_view name){return std::ranges::find(r.aliases,name)!=r.aliases.end();};
            require(has(rows.row(1),"D♭4") && has(rows.row(2),"C♯4"),"17edo Db/C# order");
            KeyboardRows gRoot(doc,grid,{},layout,PitchNotation::Kud,true,67);
            int black=0;
            for(int i=0;i<n;++i) {
                const auto &row=rows.row(i);
                require(row.faceColor==gRoot.row(i-10).faceColor,"17-EDO key shading must follow the natural notes");
                if(row.face!=KeyFace::Black)continue;
                const auto shade=black++%2==0?0u:0x3d3d3du;
                require(row.faceColor==shade && row.width==layout.layers[int(KeyFace::Black)].width,
                        "17-EDO natural black keys need two clearly distinct shades on aligned keys");
            }
            require(black==10,"17-EDO natural keyboard must contain ten black keys");
        }
        if(n==24)require(rows.row(1).spelling.arrows!=0,"24edo arrows");
    }
    {
        constexpr std::array natural19{0,3,6,8,11,14,17};
        constexpr std::array natural31{0,5,10,13,18,23,28};
        constexpr std::array black31{2,3,7,8,15,16,20,21,25,26};
        const auto contains=[](const auto &values,const auto &value) {
            return std::ranges::find(values,value)!=values.end();
        };
        for(bool flats:{false,true}) {
            KeyboardRows seventeen(doc,{TuningScale{},17},{},layout,PitchNotation::Kud,flats);
            require(seventeen.sharpSteps()==2 && seventeen.row(1).name==(flats?"D♭4":"C^4") &&
                    seventeen.row(2).name==(flats?"Dv4":"C♯4") &&
                    contains(seventeen.row(1).aliases,"C^4") && contains(seventeen.row(2).aliases,"Dv4"),
                    "17-EDO must retain both spelling preferences with D flat below C sharp");
            KeyboardRows nineteen(doc,{TuningScale{},19},{},layout,PitchNotation::Kud,flats);
            require(nineteen.row(9).name=="F♯4" && nineteen.row(10).name=="G♭4" &&
                    nineteen.row(7).name==(flats?"F♭4":"E♯4") &&
                    nineteen.row(18).name==(flats?"C♭5":"B♯4"),
                    "19-EDO should prefer accidentals and respect spelling choices at shared steps");
            auto parallel=layout;
            parallel.bothNames=true;
            KeyboardRows paired(doc,{TuningScale{},19},{},parallel,PitchNotation::Automatic,flats);
            require(paired.row(9).name=="F♯4 / F^4" && paired.row(10).name=="G♭4 / Gv4" &&
                    paired.row(7).name==(flats?"F♭4 / E♯4":"E♯4 / F♭4"),
                    "19-EDO parallel labels should keep arrows second and preserve shared accidentals");
            KeyboardRows raisedRoot(doc,{TuningScale{},19},{},parallel,PitchNotation::Kud,flats,61);
            require(raisedRoot.row(0).name==(flats?"D♭4 / Dv4":"C♯4 / C^4"),
                    "19-EDO aliases must not shift the tonic between C sharp and D flat");
            for(int i=0;i<19;++i) {
                const auto face=contains(natural19,i)?KeyFace::White:KeyFace::Black;
                require(nineteen.row(i).spelling.arrows==0 && paired.row(i).frequency==nineteen.row(i).frequency,
                        "19-EDO primary spelling mixed in arrows or changed pitch");
                require(nineteen.row(i).face==face,"19-EDO natural keyboard must have seven white and twelve black keys");
                if(face==KeyFace::Black) {
                    const auto shade=contains(natural19,i-1)?0u:0x3d3d3du;
                    require(nineteen.row(i).faceColor==shade && nineteen.row(i-19).faceColor==shade &&
                            nineteen.row(i).width==layout.layers[int(KeyFace::Black)].width,
                            "19-EDO natural black keys must have distinct shades and aligned ends");
                }
            }
            require(contains(nineteen.row(1).aliases,"C♯4") &&
                    contains(nineteen.row(2).aliases,"D♭4") &&
                    contains(nineteen.row(7).aliases,"E♯4") &&
                    contains(nineteen.row(7).aliases,"F♭4"),
                    "19-EDO natural keyboard must split C sharp/D flat and share E sharp/F flat");
            KeyboardRows thirtyOne(doc,{TuningScale{},31},{},layout,PitchNotation::Kud,flats);
            KeyboardRows degreeNames(doc,{TuningScale{},31},{},layout,PitchNotation::Degree,flats);
            for(int i=0;i<31;++i) {
                const auto face=contains(natural31,i)?KeyFace::White:
                    contains(black31,i)?KeyFace::Black:KeyFace::Grey;
                const auto &row=thirtyOne.row(i);
                require(row.face==face && row.face==thirtyOne.row(i-31).face &&
                        row.face==degreeNames.row(i).face && row.width==layout.layers[int(face)].width,
                        "31-EDO natural keyboard must keep three distinct layers across periods and spelling modes");
                require(row.greyShoulder.has_value()==(face==KeyFace::Black) &&
                        (!row.greyShoulder || row.greyShoulder->width==layout.layers[int(KeyFace::Grey)].width),
                        "31-EDO natural black keys must reach the end of the grey layer");
            }
            KeyboardRows gRoot(doc,{TuningScale{},31},{},layout,PitchNotation::Kud,flats,67);
            for(int i=0;i<31;++i)
                require(gRoot.row(i).face==thirtyOne.row(i+18).face,"31-EDO key layers must rotate with the tonic");
        }
    }
    for(int edo=1;edo<=4;++edo) {
        KeyboardRows keys(doc,{TuningScale{},edo},{},layout,PitchNotation::Automatic,false);
        require(keys.automaticKeyboardEdo()==edo && keys.resolved()==PitchNotation::Degree,
                "Small EDOs must keep their keyboard with degree labels");
        require(keys.row(0).face==KeyFace::White,"The tonic must be a natural in small EDOs");
        if(edo==4)require(keys.row(1).face==KeyFace::Black && keys.row(2).face==KeyFace::White &&
                          keys.row(3).face==KeyFace::Black,"4-EDO keys did not follow the accidental mapping");
    }
    auto groupedLayout=layout;
    groupedLayout.pattern=KeyPattern::Groups;
    struct GroupCase {int edo,white,black;const char *wart="";};
    constexpr GroupCase cases[]{
        {5,0,1}, {7,1,0}, {12,1,1}, {17,1,2}, {19,2,1}, {24,2,2},
        {29,2,3}, {31,3,2}, {36,3,3}, {41,3,4}, {43,4,3}, {48,4,4},
        {51,3,6}, {56,3,7}, {56,8,0,"56b"}, {58,4,6}, {72,6,6}
    };
    for(auto [edo,white,black,wart]:cases) {
        ScaleAppearance appearance;
        appearance.wart=wart;
        KeyboardRows keys(doc,{TuningScale{},edo},appearance,groupedLayout,PitchNotation::Degree,false);
        require(!keys.layoutWarning(),"Val in the diatonic range rejected");
        std::vector<int> counts(white+black),shades(white+black);
        for(int i=0;i<edo;++i) {
            const auto &row=keys.row(i);
            require(row.layer>=0 && row.layer<white+black,"Missing key group");
            require(keys.row(i-edo).layer==row.layer,"Key group changed across an octave");
            ++counts[row.layer];
            shades[row.layer]=row.groupShade;
            if(row.layer<white)
                require(row.face==KeyFace::White && row.width==1.f,"Seven-key group lost its full-width white keys");
            else require(row.face==KeyFace::Black && row.width<1.f,"Five-key group lost its black keys");
        }
        for(int i=0;i<white+black;++i)
            require(counts[i]==(i<white?7:5),"Wrong number of pitches per Val-derived group");
        if(white)require(shades.front()==255,"White groups must start at pure white");
        if(black)require(shades[white]==0,"Black groups must start at pure black");
        if(edo==12)require(keys.row(0).layer==0 && keys.row(1).layer==1 && keys.row(5).layer==0,"12-EDO key pattern");
        if(edo==17)require(shades==std::vector{255,0,61},"17-EDO group contrast");
        if(edo==19)require(shades==std::vector{255,242,0},"19-EDO group contrast");
        if(edo==31)require(counts==std::vector{7,7,7,5,5},"31-EDO key groups must be 7+7+7+5+5");
        if(edo==24)require(shades==std::vector{255,219,0,61} && keys.row(2).width>keys.row(3).width,
                           "24-EDO grouped keyboard must keep distinct black key widths and shades");
        if(edo==36) {
            require(shades==std::vector{255,242,229,0,13,26},"36-EDO group contrast");
            require(keys.row(-1).layer==2 && keys.row(0).layer==0 && keys.row(1).layer==1,
                    "36-EDO keyboard must center its groups on 12-EDO pitches");
        }
    }
    {
        KeyboardRows keys(doc,{TuningScale{},24},{},layout,PitchNotation::Automatic,false);
        KeyboardRows gRoot(doc,{TuningScale{},24},{},layout,PitchNotation::Automatic,false,67);
        std::array<int,4> counts{};
        for(int i=0;i<24;++i) {
            const auto &row=keys.row(i);
            require(row.layer>=0 && row.layer<int(counts.size()),"24-EDO natural keyboard is missing a group");
            constexpr std::array shades{255,219,0,61};
            require(row.groupShade==shades[row.layer],"24-EDO natural keyboard groups need distinct shades");
            ++counts[row.layer];
            require(gRoot.row(i).layer==keys.row(i+14).layer,"24-EDO natural keyboard groups must rotate with the tonic");
            require(row.layer<2?(row.face==KeyFace::White && row.width==1.f):
                                (row.face==KeyFace::Black && row.width==layout.layers[int(KeyFace::Black)].width),
                    "24-EDO natural keyboard must align both white groups and both black groups");
        }
        require(counts==std::array{7,7,5,5},"24-EDO natural keyboard must use the 7+7+5+5 layout");
    }
    {
        KeyboardRows keys(doc,{TuningScale{},29},{},layout,PitchNotation::Automatic,false);
        std::array<int,5> counts{};
        constexpr std::array shades{255,219,0,41,82};
        for(int i=0;i<29;++i) {
            const auto &row=keys.row(i);
            require(row.layer>=0 && row.layer<int(counts.size()),"29-EDO natural keyboard is missing a group");
            ++counts[row.layer];
            const auto face=row.layer<2?KeyFace::White:KeyFace::Black;
            require(row.face==face && row.width==layout.layers[int(face)].width &&
                    row.groupShade==shades[row.layer],"29-EDO natural keyboard needs aligned keys and distinct shades");
        }
        require(counts==std::array{7,7,5,5,5},"29-EDO natural keyboard must use the 7+7+5+5+5 layout");
    }
    for(int edo:{36,41}) {
        KeyboardRows keys(doc,{TuningScale{},edo},{},layout,PitchNotation::Automatic,false);
        KeyboardRows gRoot(doc,{TuningScale{},edo},{},layout,PitchNotation::Automatic,true,67);
        const auto shades=edo==36?std::vector{255,229,204,0,26,51}:std::vector{255,229,204,0,33,66,99};
        std::vector<int> counts(shades.size());
        for(int i=0;i<edo;++i) {
            const auto &row=keys.row(i);
            require(row.layer>=0 && row.layer<int(counts.size()),"Natural keyboard is missing a stacked group");
            ++counts[row.layer];
            const auto face=row.layer<3?KeyFace::White:KeyFace::Black;
            require(row.face==face && row.width==layout.layers[int(face)].width &&
                    row.groupShade==shades[row.layer],"Stacked keyboard needs aligned keys and distinct shades");
            require(row.greyShoulder.has_value()==(face==KeyFace::Black) &&
                    (!row.greyShoulder || row.greyShoulder->width==layout.layers[int(KeyFace::Grey)].width),
                    "Stacked black keys must share the same grey shoulder");
            require(gRoot.row(i).layer==keys.row(i+(edo==36?21:24)).layer,"Stacked groups must follow the tonic");
        }
        require(counts==(edo==36?std::vector{7,7,7,5,5,5}:std::vector{7,7,7,5,5,5,5}),
                "Wrong pitch count in stacked natural keyboard groups");
    }
    for(auto [edo,white,black]:{std::array{43,4,3},std::array{48,4,4},std::array{72,6,6}}) {
        KeyboardRows keys(doc,{TuningScale{},edo},{},layout,PitchNotation::Automatic,false);
        std::vector<int> counts(white+black),shades(white+black);
        for(int i=0;i<edo;++i) {
            const auto &row=keys.row(i);
            require(row.layer>=0 && row.layer<white+black,"Missing general stacked key group");
            ++counts[row.layer];
            shades[row.layer]=row.groupShade;
            const auto face=row.layer<white?KeyFace::White:KeyFace::Black;
            require(row.face==face && row.width==layout.layers[int(face)].width &&
                    row.greyShoulder.has_value()==(face==KeyFace::Black),"Stacked keys lost aligned faces or grey shoulders");
        }
        for(int i=0;i<white+black;++i)require(counts[i]==(i<white?7:5),"Wrong general stacked key group size");
        for(int i=1;i<white;++i)require(shades[i-1]>shades[i],"White shades must stay distinct");
        for(int i=white+1;i<white+black;++i)require(shades[i-1]<shades[i],"Black shades must stay distinct");
    }
    KeyboardRows noGroups(doc,{TuningScale{},13},{},groupedLayout,PitchNotation::Automatic,false);
    require(noGroups.layoutWarning() && noGroups.row(0).layer==-1,"Out-of-range fifth must use natural keys");
    KeyboardRows aboveLimit(doc,{TuningScale{},73},{},groupedLayout,PitchNotation::Degree,false);
    require(aboveLimit.layoutWarning() && aboveLimit.row(0).layer==-1,"Grouping must stop at 72 EDO");
    {
        auto layered=layout;
        layered.pattern=KeyPattern::Layered;
        layered.layers[0].width=.2f;
        layered.layers[1].width=1.f;
        layered.layers[2].width=1.f;
        KeyboardRows keys(doc,{TuningScale{},72},{},layered,PitchNotation::Kud,true);
        for(int step=6;step<9;++step) {
            const auto &a=keys.row(step),&b=keys.row(step+1);
            require(a.width<b.width && a.faceColor && b.faceColor && *a.faceColor<*b.faceColor,
                    "72-EDO dark keys should keep distinct, near-black shades and graded widths");
        }
        require(keys.row(12).face==KeyFace::White && keys.row(12).width>keys.row(9).width,
                "Natural keys should keep their full white-key silhouette");
        KeyboardRows thirtySix(doc,{TuningScale{},36},{},layered,PitchNotation::Kud,false);
        require(thirtySix.row(0).faceColor==0xffffffu && thirtySix.row(1).faceColor==0xe5e5e5u &&
                thirtySix.row(-1).faceColor==0xccccccu && thirtySix.row(3).faceColor==0u &&
                thirtySix.row(4).faceColor==0x1a1a1au && thirtySix.row(2).faceColor==0x333333u,
                "36-EDO layered contrast must use ten-percent shade steps");
        require(keys.row(0).faceColor==0xffffffu && keys.row(-2).faceColor==0xccccccu &&
                keys.row(3).faceColor==0xbfbfbfu && keys.row(6).faceColor==0u && keys.row(9).faceColor==0x404040u,
                "72-EDO layered contrast must use five-percent shade steps");
        KeyboardRows nineteen(doc,{TuningScale{},19},{},layered,PitchNotation::Kud,true);
        for(int step:{0,1,3,4}) {
            const auto &row=nineteen.row(step);
            require(row.face==KeyFace::White && row.width==1.f,"19-EDO layered white rows must fill the keyboard");
        }
        require(nineteen.row(1).faceColor==0xf2f2f2u && nineteen.row(2).face!=KeyFace::White &&
                nineteen.row(2).width<1.f,"19-EDO layered keyboard lost its white shade or short black key");
        KeyboardRows sharp19(doc,{TuningScale{},19},{},layered,PitchNotation::Kud,false);
        require(sharp19.row(2).face==KeyFace::Black && nineteen.row(2).face==KeyFace::Grey &&
                sharp19.row(2).width>nineteen.row(2).width && sharp19.row(2).name==nineteen.row(2).name,
                "19-EDO spelling must preserve the original key layers and widths");
    }
    const auto jiPreset=std::ranges::find(tuningPresets(),"19-tone JI (figure 5.4.6)",&TuningPreset::name);
    require(jiPreset!=tuningPresets().end(),"Missing 19-tone JI preset");
    const PatternPitchGrid ji19{jiPreset->scale,19};
    KeyboardRows jiNative(doc,ji19,{},groupedLayout,PitchNotation::Automatic,false);
    KeyboardRows projected(doc,ji19,{},groupedLayout,PitchNotation::Kud,false,{},nullptr,nullptr,19);
    KeyboardRows reference(doc,{TuningScale{},19},{},groupedLayout,PitchNotation::Kud,false);
    require(projected.activeReferenceEdo()==19 && projected.resolved()==PitchNotation::Kud,
            "19-tone JI did not adopt the 19-EDO keyboard");
    for(int step=-19;step<38;++step) {
        const auto &row=projected.row(step);
        const auto &original=jiNative.row(step);
        require(row.name==reference.row(step).name && row.layer==reference.row(step).layer,
                "19-EDO reference used nearest pitches instead of matching degrees");
        require(row.frequency==original.frequency && row.lower==original.lower && row.upper==original.upper &&
                row.spelling.frequency==row.frequency && projected.at(row.frequency).index==step,
                "Keyboard projection changed the JI pitch grid");
    }
    require(projected.row(1).frequency!=reference.row(1).frequency,"Reference fixture must contain unequal pitches");
    KeyboardRows projectedColor(doc,ji19,{},groupedLayout,PitchNotation::Color,false,{},nullptr,nullptr,19);
    KeyboardRows nativeColor(doc,ji19,{},groupedLayout,PitchNotation::Color,false);
    require(projectedColor.row(2).name==nativeColor.row(2).name &&
            projectedColor.row(2).layer==reference.row(2).layer,"Reference keyboard lost JI Color Notation");
    for(int n:{9,13,18}) {
        TuningScale scale{"scala","EDT",{}};
        for(int i=1;i<n;++i)scale.intervals.push_back(std::to_string(1200.*std::log2(3.)*i/n));
        scale.intervals.push_back("3/1");
        PatternPitchGrid tuning{scale,n};
        KeyboardRows rows(doc,tuning,{},layout,PitchNotation::Automatic,false);
        require(rows.resolved()==PitchNotation::Lambda && rows.row(0).name=="C@0" && rows.row(n).name=="C@1" &&
                rows.row(-n).name=="C@-1" && std::abs(rows.row(n).frequency/rows.row(0).frequency-3.)<1e-10,
                "Lambda tritave recognition, frequency or signed period");
        std::string natural;
        for(int i=0;i<n;++i)if(rows.row(i).spelling.natural)natural+=rows.row(i).spelling.nominal;
        require(natural=="CDEFGHJAB" && rows.sharpSteps()==int(n==13),"Lambda natural degrees");
        for(int i=0;i<n;++i)
            require(rows.row(i).face==KeyFace::White && rows.row(i).width==1.f,
                    "Tritave accidentals must not split the natural keyboard into black and white keys");
        if(n==13)require(rows.row(1).name=="C♯@0" && rows.row(2).name=="D@0","13-EDT sharp and natural");
        if(n==18)require(rows.row(1).name=="^C@0" && rows.row(2).name=="D@0","18-EDT arrows");
        auto pairedLayout=layout;
        pairedLayout.bothNames=true;
        KeyboardRows paired(doc,tuning,{},pairedLayout,PitchNotation::Lambda,true);
        require(paired.row(1).name==(n==9?"D@0":n==13?"D♭@0 / C♯@0":"vD@0 / ^C@0"),
                "Lambda aliases must use tritave accidentals and the selected preference");
        KeyboardRows explicitKud(doc,tuning,{},layout,PitchNotation::Kud,false);
        require(explicitKud.warning() && explicitKud.resolved()==PitchNotation::Degree,"Explicit KUD fallback");
        tuning.scale.intervals[0]="13.37";
        KeyboardRows irregular(doc,tuning,{},layout,PitchNotation::Lambda,false);
        require(irregular.warning() && irregular.resolved()==PitchNotation::Degree,"Unequal Scala tritave misidentified");
    }
    PatternPitchGrid just{chromaticColorJustScale(),31};
    ScaleAppearance patent;
    patent.wart="13";
    KeyboardRows wide(doc,{TuningScale{},13},patent,layout,PitchNotation::Kud,false);
    require(wide.sharpSteps()==4,"Explicit patent fifth for 13edo");
    KeyboardRows five(doc,{TuningScale{},5},{},layout,PitchNotation::Kud,true);
    require(five.row(0).aliases.size()>1 && five.row(0).spelling.natural,"Coincident natural spellings");
    TuningScale mappedScale{"scala","Mapped",{"30.0","2/1"}};
    mappedScale.keyboardMapping=KeyboardMapping{.size=2,.firstKey=60,.lastKey=61,.middleKey=60,.referenceKey=60,
        .referenceHz=standardHz(60),.formalOctave=2,.degrees={0,1}};
    KeyboardRows mapped(doc,{mappedScale,12},{},layout,PitchNotation::Automatic,false);
    require(mapped.count()==2 && mapped.resolved()==PitchNotation::Reference && mapped.at(1.).index==0 &&
            mapped.at(10000.).index==1 && std::abs(hzToCents(mapped.row(1).frequency,mapped.row(0).frequency)-30.)<1e-7,
            "Finite mapped key bounds or Hz");
    ScaleAppearance authored;
    authored.degrees[1].noteName="Named";
    PatternPitchGrid named{TuningScale{"scala","Diatonic",{"200.0","400.0","500.0","700.0","900.0","1100.0","2/1"}},12};
    KeyboardRows parent(doc,PatternPitchGrid{},authored,layout,PitchNotation::Automatic,false,{},&named);
    require(parent.row(2).name=="Named4" && parent.row(1).name!="Named4" &&
            parent.row(2).markedDegree && !parent.row(1).markedDegree,"Appearance used a chromatic index for a diatonic degree");
    class TestBackend final : public RowNotationEngine {
    public:
        void spell(PitchRowDescriptor &r,bool) const override {
            r.spelling.name="test"+std::to_string(r.degree);r.spelling.natural=true;r.spelling.frequency=r.frequency;
        }
    };
    KeyboardRows injected(doc,PatternPitchGrid{}, {},layout,PitchNotation::Kud,false,{},nullptr,std::make_unique<TestBackend>());
    require(injected.row(1).name=="test1" && injected.row(1).face==KeyFace::White,"Custom C++ notation provider");
    const auto original=just;
    KeyboardRows ratio(doc,just,{},layout,PitchNotation::Color,false);
    require(!ratio.warning() && ratio.row(0).name=="wC4" && ratio.row(0).spelling.rgb.has_value(),"Ratio color notation");
    const double off=ratio.row(0).frequency*std::exp2(3.25/1200.);
    require(ratio.label(off).ends_with("+3.25 cent") && just==original,"Off-grid pitch labeling");
    layout.pattern=KeyPattern::Custom;layout.tuning=true;
    layout.keys[0]={KeyFace::Grey,.64f,"Do{oct}","#123456",true,false};
    KeyboardRows custom(doc,PatternPitchGrid{}, {},layout,PitchNotation::Kud,false);
    const auto &key=custom.row(0);
    require(key.name=="Do4" && key.face==KeyFace::Grey && key.width==.64f && key.background==0x123456 &&
            key.groupBoundary && key.periodBoundary,"Custom keyboard style or pitch identity");
    KeyboardRows mismatch(doc,just,{},layout,PitchNotation::Automatic,false);
    require(mismatch.layoutWarning() && !mismatch.warning(),"Mismatched custom key count");
    const auto path=std::filesystem::temp_directory_path()/(newId()+"-keyboard.json");
    writeKeyboardLayout(path,layout);
    require(readKeyboardLayout(path)==layout,"Keyboard layout preset round trip");
    std::filesystem::remove(path);
}
void checkJustGenerator() {
    using namespace cw;
    std::vector<std::string> input;
    for(const auto &field:ji::fields)input.emplace_back(field.initial);
    const auto defaults=input;
    const auto build=[&]{return buildScale(scaleBuilderSpecs().size()-1,input,432.).scale;};
    const auto rejected=[&] {
        try { (void)build(); } catch(const std::invalid_argument &) {return true;}
        return false;
    };
    for(auto mode:jiModes) {
        input=defaults;
        input[ji::Mode]=mode;
        const auto scale=build();
        require(scale.mode=="just" && scale.intervals.size()==(mode=="Free JI"?7:13),
                "JI generator default scale size");
        double previous=1.;
        for(const auto &s:scale.intervals) {
            const auto r=parseTuningRatio(s);
            require(r && r->value()>previous && std::gcd(r->numerator,r->denominator)==1,"JI ratio order");
            previous=r->value();
            if(mode=="Prime Limit JI")require(tuningRatioLimit(*r)<=5,"Automatic 5-limit failed");
            if(mode=="Custom Subgroup JI")for(auto n:{r->numerator,r->denominator}) {
                for(unsigned p:{2u,3u,7u})while(n%p==0)n/=p;
                require(n==1,"Generator escaped the chosen subgroup");
            }
        }
    }
    input=defaults;
    input[ji::Mode]="Custom Subgroup JI";
    const auto legacy=build();
    input.resize(ji::ValBasis);
    require(build()==legacy,"Old JI recipe changed");
    input=defaults;input[ji::Mode]="Custom Subgroup JI";
    input[ji::Subgroup]="2.3.5^2.7.13/11";
    const auto b=RationalBasis::parse(input[ji::Subgroup]);
    for(const auto &r:build().intervals)
        require(b->coordinates(*tuningMonzo(*parseTuningRatio(r))).has_value(),"JI basis split");
    input[ji::Mode]="Detempering";input[ji::Size]="17";input[ji::Bound]="256";
    input[ji::ValBasis]="2.3.25.7.13/11";input[ji::Required]="25/24 13/11";
    input[ji::Deviation]="120";input[ji::Val]="<17 27 79 48 4]";
    const auto explicitScale=build();
    require(explicitScale.intervals.at(0)=="25/24" && explicitScale.intervals.at(3)=="13/11","Detempering subgroup");
    input[ji::Val]="17";
    require(build()==explicitScale,"Wart and explicit Val disagree");
    input[ji::Val]="17ef";
    require(rejected(),"Wart letters split 13/11");
    input=defaults;
    input[ji::Mode]="Free JI";
    input[ji::Frequency]="256";
    input[ji::Period]="3/1";
    input[ji::Ratios]="3/2, 1/1 10/8 5/4 3/1";
    auto free=build();
    require(free.intervals==std::vector<std::string>{"5/4","3/2","3/1"} &&
            std::abs(432.*std::exp2(free.rootCents/1200.)-256.)<1e-9,"Free tritave or explicit Hz failed");
    input[ji::Limit]="3";
    require(rejected(),"Free JI ignored an explicit prime limit");
    input=defaults;
    input[ji::Mode]="Detempering";
    input[ji::Size]="3";input[ji::Val]="<3 5 7]";input[ji::Deviation]="200";input[ji::Required]="5/4 3/2";
    const std::vector<std::string> triad{"5/4","3/2","2/1"};
    require(build().intervals==triad,"Explicit val did not reproduce the required preimages");
    input[ji::Val]="<3 5 8]";
    require(rejected(),"Detempering admitted two required intervals mapped to the same degree");
    input[ji::Mode]="NEJI";
    require(build().intervals==triad,"NEJI unexpectedly constrained its grid by a val");
    input[ji::Required]="";input[ji::Denominator]="12";
    require(build().intervals==std::vector<std::string>{"5/4","19/12","2/1"},"Scale Workshop harmonic rounding");
    input[ji::Period]="7/5";
    require(rejected(),"Harmonic denominator accepted an incompatible period");
    input=defaults;input[ji::Mode]="Ringer Scale";input[ji::Size]="5";
    require(build().intervals==std::vector<std::string>{"9/8","5/4","3/2","7/4","2/1"},
            "Five-tone ringer lost its low odd harmonics");
    input=defaults;input[ji::Mode]="Detempering";input[ji::Val]="13b";input[ji::Required]="";
    input[ji::Deviation]="120";input[ji::Limit]="5";
    const auto scale=build();
    const auto mapInteger=[](std::uint64_t n) {
        int result=0;
        for(auto [prime,steps]:{std::pair{2,13},std::pair{3,20},std::pair{5,30}})
            while(n%prime==0){n/=prime;result+=steps;}
        require(n==1,"Unexpected prime in 13b test");
        return result;
    };
    for(int k=1;k<=13;++k) {
        const auto r=*parseTuningRatio(scale.intervals[k-1]);
        require(mapInteger(r.numerator)-mapInteger(r.denominator)==k,"13b selected a wrong preimage");
    }
    input=defaults;input[ji::Mode]="Detempering";input[ji::Period]="3/1";
    input[ji::Size]="2";input[ji::Val]="<1 2]";input[ji::Required]="3/2";input[ji::Deviation]="300";
    require(build().intervals==std::vector<std::string>{"3/2","3/1"},"Non-octave val or period reduction failed");
    input=defaults;input[ji::Mode]="NEJI";input[ji::Size]="7";input[ji::Bound]="64";
    input[ji::Required]="";input[ji::Complexity]="0";input[ji::Deviation]="60";input[ji::PairWeight]="25";
    const auto objective=[](const TuningScale &scale) {
        std::vector<TuningRatio> notes{{1,1}};
        double score=0.;
        for(std::size_t i=0;i+1<scale.intervals.size();++i){
            const auto r=*parseTuningRatio(scale.intervals[i]);
            const double error=std::abs(1200.*std::log2(r.value())-1200.*(i+1)/7);
            require(error<=60.,"Optimized JI exceeded the grid tolerance");
            score+=error;
            for(const auto &previous:notes){
                auto n=r.numerator*previous.denominator, d=r.denominator*previous.numerator;
                const auto g=std::gcd(n,d);
                score+=25.*std::log2(double((n/g)*(d/g)));
            }
            notes.push_back(r);
        }
        return score;
    };
    const double initial=objective(build());
    input[ji::Mode]="Optimized JI";
    require(objective(build())<initial,"Pairwise weights failed to improve the seven-degree fixture");
}
}

int main() try {
    using namespace cw;
    checkScalaRecognition();
    checkScalePeriods();
    checkRankScales();
    checkAdvancedScales();
    checkJustGenerator();
    checkKeyboardRows();
    constexpr double reference = 440.;
    const auto tonic = standardHz(60);
    const auto hzAtCents = [&](double cents) { return tonic * std::exp2(cents / 1200.); };
    const auto equalHz = [&](int step, int edo) { return tonic * std::exp2(double(step) / edo); };
    require(customScaleNoteName("ab", "5") == "ab5" &&
            customScaleNoteName("a{oct}b", "5") == "a5b" &&
            customScaleNoteName(R"(a\{oct}b)", "5") == R"(a\{oct}b5)" &&
            customScaleNoteName(R"(a\\{oct}b)", "5") == R"(a\b5)" &&
            customScaleNoteName(R"(a\\\{oct}b)", "5") == R"(a\5b)" &&
            customScaleNoteName(R"(a\b{oct}:{oct})", "-1") == R"(a\b-1:-1)" &&
            customScaleNoteName("Dbv4", "5") == "Dbv4",
            "Custom scale names did not place or escape octave placeholders");
    const TuningScale equal;
    const auto chain = ascendingPythagoreanScale();
    require(chain.intervals.size() == 13 && chain.intervals.back() == "2/1" &&
            std::ranges::find(chain.intervals, "531441/524288") != chain.intervals.end(),
            "The open fifth chain must retain the B-sharp and the true octave");
    const auto chainCents = scaleCents(chain);
    require(chain.rootCents == -900. && std::abs(chainCents[1] - 23.46001038) < 1e-6,
            "The open fifth chain must start at C4 and retain the Pythagorean comma");
    require(customMarkerScaleGrid({"Custom", "C D G", 0, 0., 0}).scale.rootCents == -5700. &&
            customMarkerScaleGrid({"Custom", "A B E", 9, 11.57, 4}).scale.rootCents == 11.57,
            "A custom scale must use the chosen octave and offset");
    {
        const auto path=std::filesystem::temp_directory_path()/(newId()+"-mask.cws");
        CustomMarkerScale preset{"Five notes","C D E G A"};
        preset.disabledDegrees={1,4};
        saveCustomMarkerScale(path,preset);
        require(loadCustomMarkerScale(path).disabledDegrees==preset.disabledDegrees,
                "Disabled degrees must survive a custom scale round trip");
        preset.disabledDegrees.clear();
        saveCustomMarkerScale(path,preset);
        require(loadCustomMarkerScale(path).disabledDegrees.empty(),"Legacy custom scale retained disabled degrees");
        std::filesystem::remove(path);
    }
    for (const auto &[original, limit] : std::array{
             std::pair{justScale(), 5}, std::pair{chromaticColorJustScale(), 13},
             std::pair{chromaticJustFifths(), 3}, std::pair{chain,3}}) {
        const auto preset = editableRatioLimit(original);
        require(preset && preset->selected == limit && ratioPresetAtLimit(*preset, limit) == original,
                "The default prime limit changed the original preset");
        const auto lower = ratioPresetAtLimit(*preset, 2);
        require(lower.intervals == std::vector<std::string>{"2/1"} &&
                editableRatioLimit(lower)->selected == 2, "A reduced prime limit did not round-trip");
        const auto higher = ratioPresetAtLimit(*preset, 17);
        require(std::ranges::find(higher.intervals, "17/16") != higher.intervals.end() &&
                std::ranges::find(higher.intervals, "32/17") != higher.intervals.end() &&
                std::ranges::all_of(original.intervals, [&](const auto &interval) {
                    return std::ranges::find(higher.intervals, interval) != higher.intervals.end();
                }), "Increasing the prime limit must keep the preset and add the new ratios");
    }
    const auto customRatios=customMarkerScaleGrid({"My ratios","1/1, 10/8 17/16 3/2 19/16",0,0.,4});
    require(customRatios.scale.intervals==std::vector<std::string>{"17/16","19/16","5/4","3/2","2/1"} &&
            editableRatioLimit(customRatios.scale)->original==19,"Custom JI input lost exact reduced ratios");
    const FrameworkNotation customLabels(customRatios.scale,0,reference,true);
    require(customLabels.label(tonic*17/16).name=="17oD♭4" && customLabels.label(tonic*19/16).name=="19oE♭4" &&
            customLabels.label(tonic*5/4).name=="yE4","High-prime custom colors lost their prime or letter");
    Document limitsDocument;
    limitsDocument.tuning=ratioPresetAtLimit(*editableRatioLimit(customRatios.scale),5);
    const auto savedLimit=parseProjectData(projectData(limitsDocument,true)).tuning;
    const auto restored=editableRatioLimit(savedLimit);
    require(restored && restored->selected==5 && savedLimit.intervals==std::vector<std::string>{"5/4","3/2","2/1"} &&
            ratioPresetAtLimit(*restored,19)==customRatios.scale,"Reopening an edited limit lost the original notes");
    const auto customScala=parseScala("Tritave\n2\n5/4\n3/1\n");
    const FrameworkNotation tritave(customScala,0,reference,true);
    require(editableRatioLimit(customScala)->original==5 && supportsRatioNotation(customScala) &&
            tritave.label(tonic*3).name=="wG5" && tritave.label(tonic*3*5/4).name=="yB5",
            "Non-octave ratio notation lost the repeating interval");
    for (const auto &[name,count] : std::array{
        std::pair{"Wagogo pentatonic (manual example)",5},std::pair{"17-tone JI (table 5.10.3)",17},
        std::pair{"19-tone JI (figure 5.4.6)",19},std::pair{"22-tone JI (figure 5.5.8)",22},
        std::pair{"41-tone just fifths (centered)",41}}) {
        const auto &presets=tuningPresets();
        const auto it=std::ranges::find(presets,name,&TuningPreset::name);
        require(it!=presets.end() && int(it->scale.intervals.size())==count && supportsRatioNotation(it->scale),
                "Missing JI example or incomplete ratio set");
        const FrameworkNotation notation(it->scale,0,reference,true);
        const auto pitches=scaleCents(it->scale);
        require(std::ranges::is_sorted(pitches),"Unsorted JI example");
        for (double cents:pitches) {
            auto mark=notation.label(hzAtCents(cents));
            require(mark.rgb && mark.name.find("cent")==mark.name.npos,"An exact JI degree lost its color marking");
        }
    }
    Document rootedDocument;
    Marker rootMarker;
    rootMarker.id=newId();
    rootMarker.type="scale";
    rootMarker.scaleId="tuning";
    rootMarker.scaleRoot=9;
    rootMarker.scaleRootOffsetCents=11.57;
    rootMarker.scaleRootOctave=0;
    rootMarker.scaleGrid=PatternPitchGrid{chain,12};
    rootMarker.scaleGrid->scale.rootCents=-4800.+11.57;
    rootMarker.appearance.octaveLabels[5]="⑤";
    require(replacePitchOctaveLabel(rootMarker.appearance, "C5 +12.00 cent") == "C⑤ +12.00 cent" &&
            replacePitchOctaveLabel(rootMarker.appearance, "wC5") == "wC⑤" &&
            !replacePitchOctaveLabel(rootMarker.appearance, "C-5") &&
            !replacePitchOctaveLabel(rootMarker.appearance, "C4") &&
            customScaleNoteName("a{oct}b", scaleOctaveLabel(rootMarker.appearance, 5)) == "a⑤b",
            "A custom octave label must preserve spelling and cent offsets");
    rootedDocument.markers.push_back(rootMarker);
    const auto rootedData=projectData(rootedDocument,true);
    require(parseProjectData(rootedData).markers.front()==rootMarker,
            "A project round-trip lost its scale starting note, octave or offset");
    auto oldRootedData=rootedData;
    oldRootedData.at("markers").front().erase("scaleRootOctave");
    require(parseProjectData(oldRootedData).markers.front()==rootMarker,
            "An older project lost the octave implied by its saved scale grid");
    const FrameworkNotation flat22(equal, 22, reference, true), sharp22(equal, 22, reference, false);
    require(flat22.label(equalHz(2, 22)).name == "D♭^4", "22-EDO flat spelling differs from Figure 5.5.4");
    require(sharp22.label(equalHz(2, 22)).name == "C♯v4", "22-EDO sharp spelling differs from Figure 5.5.5");
    require(flat22.edoStepName(1,"C")=="C^4" && flat22.edoStepName(1,"B#")=="B♯v3" &&
            flat22.edoStepName(1,"Db")=="D♭4", "22-EDO enharmonic choices lost their pitch or octave");
    const auto octaveNames=[](const FrameworkNotation &notation) {
        std::string names;
        for (int step=0; step<=22; ++step) {
            if (step) names+=' ';
            names+=notation.edoStepName(step);
        }
        return names;
    };
    require(octaveNames(flat22)=="C4 D♭4 D♭^4 Dv4 D4 E♭4 E♭^4 Ev4 E4 F4 G♭4 G♭^4 Gv4 G4 A♭4 A♭^4 Av4 A4 B♭4 B♭^4 Bv4 B4 C5" &&
            octaveNames(sharp22)=="C4 C^4 C♯v4 C♯4 D4 D^4 D♯v4 D♯4 E4 F4 F^4 F♯v4 F♯4 G4 G^4 G♯v4 G♯4 A4 A^4 A♯v4 A♯4 B4 C5",
            "The generated 22-EDO names differ from Figures 5.5.4 and 5.5.5");
    const FrameworkNotation equal24(equal, 24, reference, true);
    require(equal24.label(equalHz(1, 24)).name == "C^4", "24-EDO missed an up accidental");
    const auto edoOffset = equal24.label(hzAtCents(53.));
    require(edoOffset.name == "C^4 +3.00 cent" && !edoOffset.rgb,
            "An off-grid pitch lost its nearby up accidental or gained a notation color");
    require(equal24.label(hzAtCents(75.)).name == "C^4 +25.00 cent" &&
            equal24.label(hzAtCents(75.1)).name == equal24.label(equalHz(2, 24)).name + " -24.90 cent" &&
            equal24.label(hzAtCents(-25.)).name == equal24.label(equalHz(-1, 24)).name + " +25.00 cent",
            "Equal-division notation did not measure from the nearest step and prefer the lower step at a midpoint");
    const auto checkVal = [](std::string_view wart, std::vector<int> steps) {
        const auto val = parseWart(wart);
        require(val && val->steps == steps, "The wart mapped a prime to the wrong step");
    };
    checkVal("13", {13,21});
    checkVal("13b", {13,20});
    checkVal("13bb", {13,22});
    checkVal("18", {18,29});
    checkVal("18b", {18,28});
    checkVal("17", {17,27});
    checkVal("22", {22,35});
    require(parseWart("13b")->sharpness()==-3 && parseWart("18b")->sharpness()==-2 &&
            parseWart("22")->sharpness()==3 && parseWart("22")->fifth()==13,
            "Sharpness must use seven fifths minus four octaves");
    checkVal("17c", {17,27,40});
    checkVal("17cc", {17,27,38});
    checkVal("17ccc", {17,27,41});
    checkVal("17ccbb", {17,28,38});
    checkVal("17d", {17,27,39,47});
    require(parseWart("17",3)->steps==std::vector<int>{17,27,39},"Requested prime basis was truncated");
    require(!parseWart("") && !parseWart("13b!") && !parseWart("b") && !parseWart("-13") &&
            !parseWart("9999999999999999") && !edoNotationVal(17,"13b") &&
            !edoNotationVal(13,"b13") && !edoNotationVal(17,"17a"), "Invalid EDO wart accepted");

    // Decode each generated label independently using the C-based natural notes' monzos.
    const auto readStep = [](std::string_view name, int octaveSteps, int fifth) {
        const auto letter = std::string_view("CDEFGAB").find(name.front());
        const auto base = std::array{0, 2*fifth-octaveSteps, 4*fifth-2*octaveSteps,
            octaveSteps-fifth, fifth, 3*fifth-octaveSteps, 5*fifth-2*octaveSteps};
        int result = base.at(letter);
        name.remove_prefix(1);
        const int sharp = 7*fifth-4*octaveSteps;
        while (!name.empty()) {
            if (name.starts_with("♭")) {result-=sharp;name.remove_prefix(std::string_view("♭").size());}
            else if (name.starts_with("♯")) {result+=sharp;name.remove_prefix(std::string_view("♯").size());}
            else if (name.front()=='b') {result-=sharp;name.remove_prefix(1);}
            else if (name.front()=='#') {result+=sharp;name.remove_prefix(1);}
            else if (name.front()=='x') {result+=2*sharp;name.remove_prefix(1);}
            else if (name.front()=='^') {++result;name.remove_prefix(1);}
            else if (name.front()=='v') {--result;name.remove_prefix(1);}
            else break;
        }
        require(!name.empty(), "Missing octave on EDO label");
        return result+(std::stoi(std::string(name))-4)*octaveSteps;
    };
    for (int edo=5; edo<=72; ++edo) {
        for (auto suffix : {"","b","bb","c"}) {
            const auto wart=std::to_string(edo)+suffix;
            const auto fifth=parseWart(wart)->fifth();
            for (bool flats : {false,true}) {
                const FrameworkNotation notation(equal,edo,reference,flats,60,wart);
                for (int step=-1; step<=edo; ++step) {
                    const auto mark=notation.label(equalHz(step,edo));
                    require(!mark.rgb && readStep(mark.name,edo,fifth)==step,
                            "An EDO label acquired a JI color or failed to map back to its step");
                }
            }
        }
    }
    // An alternate spelling may change the accidental, never the root of the grid.
    KeyboardLayout parallel;
    parallel.bothNames=true;
    const Document keyboardDocument;
    const auto oldLayout=keyboardLayoutData(parallel);
    require(!oldLayout.contains("fifthChain") && !parseKeyboardLayoutData(oldLayout).fifthChain,
            "Legacy keyboard layouts must default to melodic spelling");
    auto fifthLayout=parallel;
    fifthLayout.fifthChain=true;
    require(parseKeyboardLayoutData(keyboardLayoutData(fifthLayout))==fifthLayout,"Fifth spelling layout round trip");
    require(!oldLayout.contains("arrowBases") && !oldLayout.contains("preferFlats") &&
            !parseKeyboardLayoutData(oldLayout).preferFlats,"Legacy layouts must inherit automatic spelling");
    require(fifthCoordinate(6,false)==6 && fifthCoordinate(6,true)==-6 &&
            fifthBaseName(-6)=="G♭","F sharp and G flat must be on opposite sides of C");
    for(bool flats:{false,true}) {
        for(int pc=0;pc<12;++pc)
            require(fifthPitchClass(fifthCoordinate(pc,flats))==pc,"Pitch selector changed the starting letter");
        auto settings=fifthLayout;
        settings.preferFlats=flats;
        settings.arrowBases=FifthRange{};
        require(parseKeyboardLayoutData(keyboardLayoutData(settings))==settings,"Lost a local spelling preference");
        const auto spell=[&](int edo,int degree) {
            return KeyboardRows(keyboardDocument,{equal,edo},{},settings,PitchNotation::Kud,!flats,60)
                .row(degree).spelling.name;
        };
        require(spell(22,2)==(flats?"D♭^4":"C♯v4"),"22 EDO needs one arrow back from an accidental");
        require(spell(17,1)==(flats?"D♭4":"C^4") && spell(17,2)==(flats?"Dv4":"C♯4"),
                "17 EDO must distinguish an accidental from an arrow");
        require(spell(19,flats?9:10)==(flats?"G♭♭4":"Fx4"),"The last fifths need double accidentals");
        for(int n=8;n<=72;++n) {
            const int g=edoNotationVal(n,defaultKeyboardWart(n))->fifth();
            const FifthChain chain{n,g};
            const int sharp=7*g-4*n;
            const auto span=chain.defaults(flats);
            require(span.length()==(!sharp?7:std::abs(sharp)==1?n:std::min(12,n)) &&
                    span.first()<=-1 && span.last()>=5 && chain.resolve(FifthRange{},flats)==span,
                    "Incorrect default plain-note span");
            const PatternPitchGrid pitch{equal,n};
            KeyboardRows ordinary(keyboardDocument,pitch,{},fifthLayout,PitchNotation::Kud,flats,60);
            for(auto window:{FifthRange{},FifthRange{6,0,11},FifthRange{-6,11,0},FifthRange{0,0,0},FifthRange{2,60,61}}) {
                settings.arrowBases=window;
                const auto range=chain.resolve(window,flats);
                require(range.first()<=range.origin && range.origin<=range.last() &&
                        (flats?range.last()<=5:range.first()>=-1) && range.length()<=n,
                        "Chain crossed its accidental boundary or lost the pivot");
                KeyboardRows custom(keyboardDocument,pitch,{},settings,PitchNotation::Kud,!flats,60);
                for(int i=-1;i<=n;++i) {
                    const auto &row=custom.row(i);
                    const auto &s=row.spelling;
                    const int k=int(std::string_view("FCGDAEB").find(s.nominal))-1+s.alteration*7;
                    require(k>=range.first() && k<=range.last() && (flats?s.alteration<=0:s.alteration>=0),
                            "Directional keyboard introduced an accidental outside the selected window");
                    require(row.frequency==ordinary.row(i).frequency && row.face==ordinary.row(i).face,
                            "A spelling change moved the key or changed its face");
                    for(const auto &alias:row.aliases) {
                        require(std::abs(sharp)!=1 || alias.find_first_of("^v")==alias.npos,
                                "A one-step chain added an arrow to a dual spelling");
                        if(readStep(alias,n,g)!=i)
                            throw std::runtime_error("Custom chain changed pitch in "+std::to_string(n)+" EDO at "+row.name);
                    }
                }
            }
        }
    }
    for(int edo=5;edo<=72;++edo) {
        const KeyboardRows automatic(keyboardDocument,{equal,edo},{},parallel,PitchNotation::Automatic,false);
        require(automatic.automaticKeyboardEdo()==edo && automatic.resolved()==PitchNotation::Kud,
                "A supported octave division lost its automatic keyboard or spelling");
        const int fifth=parseWart(std::to_string(edo)+(edo==13 || edo==18?"b":""))->fifth();
        const int sharp=7*fifth-4*edo;
        for(bool flats:{false,true})for(int root=60;root<72;++root) {
            auto scale=equal;
            scale.rootCents=(root-69)*100.;
            KeyboardRows rows(keyboardDocument,{scale,edo},{},parallel,PitchNotation::Kud,flats,root);
            KeyboardRows selected(keyboardDocument,{scale,edo},{},fifthLayout,PitchNotation::Automatic,flats,root);
            const int offset=readStep(std::string(pitchClassName(root,flats))+"4",edo,fifth);
            for(int i=-1;i<=edo;++i) {
                const auto &row=rows.row(i);
                const auto &key=selected.row(i);
                require(row.name==key.name && row.aliases==key.aliases && row.frequency==key.frequency && row.face==key.face,
                        "Fifth-chain switch must follow the explicit spelling at every tonic");
                require(std::abs(sharp)!=1 || !row.spelling.arrows,"One-step accidentals should not need arrows");
                require(sharp || !row.spelling.alteration,"Zero-step accidentals must not appear");
                require(!row.aliases.empty() && row.aliases.front()==row.spelling.name,"Missing primary spelling");
                for(const auto &alias:row.aliases)if(readStep(alias,edo,fifth)!=offset+i)
                    throw std::runtime_error(std::to_string(edo)+" EDO "+pitchClassName(root,flats)+
                                             " step "+std::to_string(i)+" has a mismatched alias in "+row.name);
            }
        }
    }
    for(bool flats:{false,true}) {
        const auto paired=[&](int edo) {
            return KeyboardRows(keyboardDocument,{equal,edo},{},parallel,PitchNotation::Kud,flats);
        };
        auto sixteen=paired(16);
        require(sixteen.row(5).spelling.name=="E♭4" && sixteen.row(6).spelling.name=="F♯4" &&
                sixteen.row(-1).spelling.name=="C♯4","Flat-1 must lower a sharp and raise a flat");
        require(paired(23).row(8).name==(flats?"E♭♭4 / Fx4":"Fx4 / E♭♭4"),
                "23-EDO must keep both names at the E-F midpoint");
        auto twentySix=paired(26);
        require(twentySix.row(1).spelling.name=="C♯4" && twentySix.row(3).spelling.name=="D♭4" &&
                twentySix.row(2).name==(flats?"D♭♭4 / Cx4":"Cx4 / D♭♭4"),
                "26-EDO must prefer single accidentals and use both double accidentals at the midpoint");
        // At equidistant naturals keep the opposite multi-arrow name, including across C.
        for(int edo:{20,28,30,48,53,58,63,68,72}) {
            auto keys=paired(edo);
            const int half=edo==30 || edo==72?3:2;
            const auto up=std::string(half,'^'),down=std::string(half,'v');
            const auto last=edo==20 || edo==30?"A":"B";
            require(keys.row(edo-half).name=="C"+down+"5 / "+last+up+"4" &&
                    keys.row(-half).name=="C"+down+"4 / "+last+up+"3",
                    "Missing multi-arrow enharmonic across the octave");
            if(edo>=48)require(keys.row(edo-parseWart(std::to_string(edo))->fifth()-half).name==
                              "E"+up+"4 / F"+down+"4","Missing E/F midpoint");
            else {
                const std::string_view naturals=edo==28?"CDEFGAB":"CDEGA";
                for(int i=0;i+1<int(naturals.size());++i)
                    require(keys.row((2*i+1)*half).name==naturals[i]+up+"4 / "+naturals[i+1]+down+"4",
                            "Missing midpoint between adjacent natural keys");
            }
        }
        for(int edo:{55,62,69})
            require(paired(edo).row(2).name=="C^^4 / C♯vv4","Missing midpoint between a natural and a sharp");
        auto fiftyTwo=paired(52);
        require(fiftyTwo.sharpSteps()==2 && fiftyTwo.row(1).spelling.name=="C^4" &&
                fiftyTwo.row(2).spelling.name=="C♯4" && fiftyTwo.row(30).spelling.name=="G4",
                "52 EDO uses the 30-step fifth and a one-step arrow for the other cycle");
        auto twentyFour=paired(24);
        require(twentyFour.row(1).name=="C^4 / D♭v4" && twentyFour.row(3).name=="Dv4 / C♯^4" &&
                twentyFour.row(9).name=="E^4 / Fv4","24-EDO must retain equivalent one-arrow spellings");
        auto thirtyOne=paired(31);
        require(thirtyOne.row(1).name=="C^4 / C♯v4" && thirtyOne.row(2).spelling.name=="C♯4" &&
                thirtyOne.row(3).spelling.name=="D♭4" && thirtyOne.row(4).name=="Dv4 / D♭^4",
                "31-EDO should keep C sharp and D flat distinct between the arrow spellings");
    }
    const FrameworkNotation n17(equal,17,reference,true), n17c(equal,17,reference,true,60,"17c");
    for (int step=0; step<17; ++step)
        require(n17.label(equalHz(step,17)).name==n17c.label(equalHz(step,17)).name,
                "A prime-5 wart changed a 3-limit spelling");

    auto wartDocument=rootedDocument;
    auto &wartMarker=wartDocument.markers.front();
    wartMarker.scaleGrid=PatternPitchGrid{equal,13};
    wartMarker.scaleGrid->scale.rootCents=rootMarker.scaleGrid->scale.rootCents;
    wartMarker.appearance.frameworkDegrees=true;
    wartMarker.appearance.wart="13b";
    {
        auto keyed=wartDocument;
        auto &marker=keyed.markers.front();
        marker.keyboardMode=MarkerKeyboardMode::WhiteDegrees;
        require(parseProjectData(projectData(keyed,true)).markers==keyed.markers,
                "Numbered white keyboard marker was not saved");
        KeyboardLayout numbered{.tuning=true,.pattern=KeyPattern::WhiteDegrees};
        require(parseKeyboardLayoutData(keyboardLayoutData(numbered))==numbered,
                "Numbered white keyboard layout did not round trip");
        marker.keyboardMode=MarkerKeyboardMode::Custom;
        marker.keyboardLayout=fifthLayout;
        auto data=projectData(keyed,true);
        require(parseProjectData(data).markers==keyed.markers,"Fifth-chain marker keyboard was not saved");
        data.at("markers").front().at("keyboardLayout").erase("fifthChain");
        require(!parseProjectData(data).markers.front().keyboardLayout.value().fifthChain,
                "A legacy marker keyboard was not restored with melodic defaults");
    }
    require(parseProjectData(projectData(wartDocument,true)).markers==wartDocument.markers,
            "The marker's wart did not survive project restore");
    wartMarker.appearance.wart.clear();
    auto oldWartData=projectData(wartDocument,true);
    require(parseProjectData(oldWartData).markers==wartDocument.markers,
            "An explicit patent mapping changed on reopening a project");
    oldWartData.at("markers").front().at("scaleAppearance").erase("wart");
    require(parseProjectData(oldWartData).markers.front().appearance.wart=="13b",
            "An older narrow-fifth marker lost its spelling");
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
        require(pitch.rgb.has_value() && pitch.name.find("cent") == pitch.name.npos,
                "An exact note in the pure-fifth chain lost its marking");
    }
    constexpr std::string_view bands = "01234567801234567801234567801230123456780123456780123";
    constexpr std::array fifthsColors{
        0xf0eee9u, 0xee6d56u, 0x6f94edu, 0x568f42u, 0x78d5a0u, 0xf1d549u, 0xf19857u, 0x57cbd9u, 0x7cce50u
    };
    require(bands.size() + 1 == degrees.size(), "The 53-tone bands must cover every non-octave degree");
    for (std::size_t i = 0; i < degrees.size(); ++i) {
        const auto hz = hzAtCents(degrees[i]);
        const auto expected = fifthsColors[bands[i % bands.size()] - '0'];
        require(pythagorean.label(hz).rgb == expected && pythagorean.label(hz * .5).rgb == expected,
                "The 53-tone palette must restart at each band and across octaves");
    }
    const auto checkFifthsMark = [&](int span, std::string_view name) {
        const auto octaves = span * std::log2(1.5);
        const auto hz = tonic * std::exp2(octaves - std::floor(octaves));
        const auto mark = pythagorean.label(hz);
        require(mark.name == name, "A Chapter 5.11 rung has the wrong name on the 53-tone chain");
        const auto nearby = pythagorean.label(hz * std::exp2(1. / 1200.));
        require(nearby.name == std::string(name) + " +1.00 cent" && !nearby.rgb,
                "A detuned note did not retain its nearest 53-tone marking");
    };
    checkFifthsMark(-8, "wF♭4");
    checkFifthsMark(-14, "wC♭♭5");
    checkFifthsMark(23, "wD♯♯♯4");
    checkFifthsMark(20, "wF♯♯♯4");
    checkFifthsMark(-24, "wE♭♭♭♭5");
    checkFifthsMark(4, "wE4");
    const FrameworkNotation unsupported(equal, 96, reference, true);
    require(unsupported.label(equalHz(1, 96)).name.find("cent") != std::string::npos &&
            !unsupported.label(equalHz(1, 96)).rgb, "Unsupported equal division did not use cents");
    return 0;
} catch (const std::exception &error) {
    std::cerr << error.what() << '\n';
    return 1;
}
