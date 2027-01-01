// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "core/IntervalMapping.h"
#include "core/Fjs.h"
#include "core/ScaleAppearance.h"
#include "core/PatternClone.h"
#include "core/MarkerScales.h"
#include "core/ScaleBuilder.h"
#include "core/RankScale.h"
#include "core/RankMapping.h"
#include "core/ReferenceTemperaments.h"
#include "core/TuningPresets.h"
#include "ui/TonnetzMapping.h"
#include "project/ProjectIO.h"
#include <nlohmann/json.hpp>
#include <iostream>
#include <chrono>
#include <set>
#include <stdexcept>

namespace {
using namespace cw;
void check(bool ok,const std::string &msg){if(!ok)throw std::runtime_error(msg);}
void close(double got,double expected,const char *what) {
    if(std::abs(got-expected)>1.e-7 || !std::isfinite(got))
        throw std::runtime_error(std::string(what)+" got "+std::to_string(got)+" expected "+std::to_string(expected));
}
void reject(auto action,std::string_view why={}) {
    try {action();}catch(const std::exception &e) {
        if(!why.empty())check(std::string_view(e.what()).find(why)!=std::string::npos,e.what());
        return;
    }
    throw std::runtime_error("Invalid data accepted: "+std::string(why));
}
double cents(const Document &d,int i){return hzToCents(d.patterns.front().notes.at(i).pitch.hz(440),440);}
void setupMarker(Marker &marker,IntervalMapping &m,int n,std::string id="scheme") {
    marker.type="scale";marker.scaleId="tuning";
    marker.scaleGrid=PatternPitchGrid{.edo=n};
    marker.scaleGrid->scale.rootCents=0.;marker.scaleRoot=9;
    m=edoMapping(n);m.id=id;
    MarkerMapping s{.use=MappingUse::Links,.scheme=id};
    s.snap.gridOnly=true;s.snap.maxDeviationCents=15.;
    reconcileSpellings(s,*marker.scaleGrid);marker.mapping.set(s);
}
Document make(int n) {
    Document d;
    auto &notes=d.patterns.front().notes;
    for(auto id:{"a","b","c","d","e","f"})
        notes.push_back(Note{.id=id,.start=Beat(int(notes.size())),.pitch={PitchBinding::AbsoluteHz,440.,{}}});
    d.markers.push_back({.id="mark"});d.intervalMappings.emplace_back();
    setupMarker(d.markers[0],d.intervalMappings[0],n);
    return d;
}
void link(Document &d,std::string_view from,std::string_view to,std::string_view token,NominalLink binding={}) {
    setNominalLink(d,d.patterns[0],from,to,*parseLinkInput(token),binding);
}
void rationalSubgroups(const std::filesystem::path &dir) {
    const auto b=RationalBasis::parse(" 2 . 3 . 5^2 . 7 . 26/22 ");
    check(b->text=="2.3.25.7.13/11" && b->primes==std::vector<int>{2,3,5,7,11,13},"Basis normalization");
    check(RationalBasis::parse("2.3.5^3.7")->text=="2.3.125.7","Integer power");
    for(auto bad:{"","2..3","2.  .3","2.3.","2.3.0","2.-5","2.3.13/0","2.3.7/7","2.3.5^0","2.3.5^999999999",
                  "2.3.5.25","2.3.9.5","2.3.5.15","2.3.11.13.13/11","2.3.5^2.25","2.3.3","2.3.2^64"})
        reject([&]{RationalBasis::parse(bad);});
    for(auto text:{"1/1","3/2","25/16","25/24","625/512","13/11","11/13","39/22","169/121"}) {
        const auto r=*parseTuningRatio(text);
        const auto x=b->coordinates(*tuningMonzo(r));
        check(x && monzoRatio(b->expand(*x).value())==r,text);
    }
    for(auto text:{"5/4","6/5","125/64","13/8","11/8","169/11","143/128","17/16"})
        check(!b->coordinates(*tuningMonzo(*parseTuningRatio(text))),text);
    for(auto text:{"13/8","11/8","13/11"})
        check(RationalBasis::parse("2.3.11.13/11")->coordinates(*tuningMonzo(*parseTuningRatio(text))).has_value(),text);
    check(!RationalBasis::parse("2.9.5")->coordinates({{3,1}}) &&
          !RationalBasis::parse("2.3.35")->coordinates({{5,1}}),"Unsaturated lattice");
    const auto direct=*tuningMonzo({25,16});
    const auto x=b->coordinates(direct).value();
    check(x==std::vector<int>{-4,0,1,0,0} && fjsSpelling(*b->expand(x))==fjsSpelling(direct) &&
          fjsIdentity(fjsSpelling(direct))==direct,"FJS must use ordinary Monzos");
    check(b->val(17)==std::vector<int>{17,27,79,48,4} &&
          RationalBasis::parse("2.3.13/11")->val(12)==std::vector<int>{12,19,3},"Patent Val rounded prime factors");
    const auto interval=*tuningMonzo({25,24});
    auto step=[&](const IntervalMapping &m){return mapInterval(m,interval).coordinates.at(0);};
    check(step(edoMapping(17,{2,3,5}))==0 && step(edoMapping(17,{2,3,5},"17c"))==2 &&
          step(subgroupEdo(17,*RationalBasis::parse("2.3.25")))==1,"Three different images of 25/24");
    reject([&]{mapInterval(subgroupEdo(17,*b),*tuningMonzo({5,4}));},"outside");
    reject([&]{subgroupEdo(17,*b,"17ef");});
    const std::vector<int> warts{0,0,1,0,1};
    auto wart=subgroupEdo(17,*b,"17",{},warts);
    check(wart.val==std::vector<int>{17,27,78,48,5},"Second nearest Wart");
    const auto reordered=RationalBasis::parse("13/11.2.7.25.3");
    const auto w=reordered->rebind(*b,warts,std::vector<int>(5));
    const auto val=reordered->rebind(*b,wart.val,reordered->val(17));
    check(w==std::vector<int>{1,0,0,1,0} && val==subgroupEdo(17,*reordered,"17",{},w).val &&
          step(subgroupEdo(17,*reordered,{},val))==0,"Column reordering");
    const rankScale::Recipe recipe{2,1,1200.,700.,{{1200.,TuningRatio{2,1}},{700.,TuningRatio{3,2}}}};
    auto rank=rankScale::temperament(recipe,rankScale::Identities(2),b->primes,
                                     {{1,1,4,3,0},{0,1,1,0,0}},b->text);
    check(mapInterval(rank,interval).coordinates==std::vector<std::int64_t>{0,0},"Rank-N column indexing");
    const rankScale::Recipe third{3,1,1200.,700.,{{1200.,TuningRatio{2,1}},{700.,TuningRatio{3,2}},{775.,TuningRatio{25,16}}}};
    const auto derived=rankScale::independentMapping(third,rankScale::Identities(3),"25.3.2");
    check(derived.matrix==std::vector<std::vector<int>>{{4,1,1},{0,1,0},{1,0,0}} &&
          rankScale::mappedOctave(derived)==1200.,"Derive reordered rational Rank-N matrix");
    reject([&]{auto wrong=rank;wrong.matrix[1].push_back(1);validateMapping(wrong);});
    auto doc=make(17);
    auto &m=doc.intervalMappings.front();
    m=subgroupEdo(17,*b);m.id="scheme";
    auto settings=doc.markers.front().mapping.get();
    settings.snap.primeLimit=13;settings.snap.maxDeviationCents.reset();
    settings.snap.subgroupSubset=b->text;settings.snap.primeSubset=b->primes;
    doc.markers.front().mapping.set(settings);
    const auto snap=NominalCandidates(*doc.markers.front().scaleGrid,440.,m,settings);
    const auto hit=[&](int k,TuningRatio r) {
        return std::ranges::any_of(snap.identify(0.,1200.*k/17).choices,[&](const auto &c){return c.ratio==r;});
    };
    check(hit(1,{25,24}) && hit(4,{13,11}) && !hit(5,{5,4}),"Nominal candidate subgroup");
    link(doc,"a","b","25/24");
    setPitchLink(doc.patterns.front(),"a","c",*parseLinkInput("5/4"),440.);
    close(cents(doc,1),1200./17,"Subgroup nominal link");
    close(cents(doc,2),1200.*std::log2(1.25),"Exact link changed");
    rank.id="rank";wart.id="wart";
    doc.intervalMappings.push_back(rank);doc.intervalMappings.push_back(wart);
    doc.tonnetz.enabled=true;doc.tonnetz.edo=17;doc.tonnetz.valMode=TonnetzValMode::Wart;
    doc.tonnetz.valBasis=b->text;doc.tonnetz.valText="17";doc.tonnetz.basisWarts=warts;
    doc.markers[0].appearance.wart="17";doc.markers[0].appearance.wartBasis=b->text;
    doc.markers[0].appearance.basisWarts=warts;
    const auto data=projectData(doc,false);
    check(data.at("formatVersion")==104,"Missing subgroup version");
    saveProject(doc,dir/"subgroup-17.cwv");
    check(loadProject(dir/"subgroup-17.cwv")==doc,"Subgroup project round trip");
    auto corrupt=data;corrupt["intervalMappings"][0]["subgroup"]="2.3.5.25";
    reject([&]{parseProjectData(corrupt);});
    corrupt=data;corrupt["formatVersion"]=103;
    reject([&]{parseProjectData(corrupt);});
    std::cout<<"Ordered rational subgroups, JI, Wart, Val, FJS, Rank-N and project round trip passed\n";
}
void edoAndRoundTrip(const std::filesystem::path &dir) {
    Document legacy;
    const auto version=projectData(legacy,false).at("formatVersion").get<int>();
    check(version<100 && parseProjectData(projectData(legacy,false))==legacy,"A01 old version");
    legacy.tonnetz.enabled=true;
    check(projectData(legacy,false).at("formatVersion")==100 && parseProjectData(projectData(legacy,false))==legacy,"A01 CWV 100");
    auto oldNet=projectData(legacy,false);
    oldNet["tonnetz"].erase("showAxes");oldNet["tonnetz"].erase("showStats");
    check(parseProjectData(oldNet)==legacy,"Legacy Tonnetz legends default on");
    legacy.tonnetz.showStats=false;
    check(parseProjectData(projectData(legacy,false))==legacy,"Independent Tonnetz settings");
    for(auto mode:{TonnetzValMode::Marker,TonnetzValMode::Patent,TonnetzValMode::Wart,TonnetzValMode::Custom}) {
        auto copy=legacy;
        copy.tonnetz.valMode=mode;
        copy.tonnetz.edo=17;
        if(mode==TonnetzValMode::Wart)copy.tonnetz.valText="17c";
        if(mode==TonnetzValMode::Custom)copy.tonnetz.valText="17 27 40";
        check(parseProjectData(projectData(copy,false))==copy,"Val settings not preserved");
    }
    auto d=make(12);
    auto &p=d.patterns.front();
    link(d,"a","b","5/4");
    link(d,"a","c","81/64");
    setPitchLink(p,"a","d",*parseLinkInput("5/4"),440.);
    setPitchLink(p,"a","e",{{},400.},440.);
    link(d,"a","f","5/4",{.binding=NominalBinding::Fixed,.scheme="12 EDO",.mappedCents=400});
    d.tonnetz.spelling=true;
    close(cents(d,1),400,"A03 ~5/4");close(cents(d,2),400,"A03 ~81/64");
    auto saved=projectData(d,false);
    check(saved.at("formatVersion")==101 && saved["tonnetz"]["positionSource"]=="spelling","wrong format");
    auto &entry=saved["patterns"][0]["notes"][1]["pitchLinks"][0];
    check(!entry.contains("frozenCents") && entry["cents"]==0. && entry["binding"]=="targetOnset","double offset");
    auto filtered=d;
    auto setting=filtered.markers.front().mapping.get();
    setting.snap.primeSubset={2,3,7};
    filtered.markers.front().mapping.set(setting);
    check(parseProjectData(projectData(filtered,false))==filtered,"Lost prime subset or existing 5/4 link");
    saveProject(d,dir/"nominal-12.cwv");
    auto reopened=loadProject(dir/"nominal-12.cwv");
    check(d==reopened,"A03 storage changed the spelling");
    for(int n:{31,34}) {
        auto next=reopened;
        setupMarker(next.markers[0],next.intervalMappings[0],n);
        NominalImpact impact;
        check(checkNominalChanges(next,reopened,impact),"A02 failed to change EDO");
        check(impact.frozen==1 && impact.changes.size()==2,"incorrect impact");
        close(cents(next,1),1200.*(n==31?10:11)/n,"~5/4 changes");
        close(cents(next,2),1200.*(n==31?10:12)/n,"~81/64 changes");
        close(cents(next,3),1200.*std::log2(1.25),"A02 exact changed");
        close(cents(next,4),400,"A02 fixed cents changed");close(cents(next,5),400,"A02 frozen changed");
        History history;history.commit(reopened,next);
        const auto expected=next;
        check(history.undo(next) && next==reopened,"A03 undo");check(history.redo(next) && next==expected,"A12 redo");
        check(parseProjectData(projectData(next,false))==next,"dynamic round trip");
        auto legacyCopy=fixedIntervalCopy(next);
        check(projectData(legacyCopy,false).at("formatVersion")<=100,"compatibility copy");
        for(int i=0;i<6;++i)close(cents(legacyCopy,i),cents(next,i),"compatibility pitches");
    }
    auto changed=d;
    changed.patterns[0].notes[0].pitch.value=880.;
    refreshNominalLinks(changed,&d);
    close(cents(changed,5),1600.,"frozen interval still follows the source");
    saved["formatVersion"]=100;
    reject([&]{parseProjectData(saved);});
    saved["formatVersion"]=105; // First unsupported version after rational subgroups.
    reject([&]{parseProjectData(saved);});
    saved["formatVersion"]=101;
    saved["intervalMappings"][0]["val"][0]=15;
    reject([&]{parseProjectData(saved);});
    saved["intervalMappings"].clear();
    reject([&]{parseProjectData(saved);});
    auto forged=projectData(d,false);
    forged["patterns"][0]["notes"][1]["pitchLinks"][0]["factors"][0]["n"]=std::uint64_t(7);
    reject([&]{parseProjectData(forged);});
    std::cout<<"A01-A03 A12: CWV 100/101, freeze, undo, redo and version guards passed\n";
}
void cycles() {
    auto d=make(12);
    link(d,"a","b","9/8");link(d,"b","c","9/8");link(d,"a","c","5/4");
    reject([&]{link(d,"a","c","5/2");},"conflict");
    auto copy=d;
    setupMarker(copy.markers.front(),copy.intervalMappings.front(),31);
    NominalImpact impact;
    check(checkNominalChanges(copy,d,impact) && !impact.closures.empty() &&
          impact.closures[0].starts_with("81/80"),"A04 structural closure");
    setupMarker(copy.markers.front(),copy.intervalMappings.front(),34);
    const auto before=copy.patterns;
    check(!checkNominalChanges(copy,d,impact) && impact.conflicts==1 && copy.patterns==before &&
          impact.issues.front().find("35.294118")!=std::string::npos,"A04 conflict leaked or wrong residual");
    freezeNominalLinks(copy,d,true);
    refreshNominalLinks(copy,&d);
    close(cents(copy,2),400.,"freeze conflict");
    check(mapInterval(edoMapping(12),*tuningMonzo({49,48})).coordinates[0]==1,"A05 Val rounded incorrectly");
    check(mapInterval(edoMapping(12,{2,3,5,7},"12d"),*tuningMonzo({49,48})).coordinates[0]!=1,"wart lost");
    reject([]{edoMapping(12,{2,3,5},"",{12,19});});
    reject([]{edoMapping(12,{2,3,5},"",{13,19,28});});
    for(auto &preset:regular::presets()) {
        const auto rtt=regularMapping(preset.id);
        if(preset.id=="marvel")check(mapInterval(rtt,*tuningMonzo({225,224})).zero(),"Marvel mapping");
        else check(mapInterval(rtt,*tuningMonzo({81,80})).zero(),"meantone mapping");
        if(preset.id=="septimal-meantone")check(mapInterval(rtt,*tuningMonzo({126,125})).zero(),"septimal mapping");
        if(preset.primeLimit==5)reject([&]{mapInterval(rtt,*tuningMonzo({7,4}));},"prime 7");
    }
    std::cout<<"A04-A06: structural closure, directional comma, custom Val and RTT matrices passed\n";
}

void referenceMappings() {
    for(const auto &spec:referenceTemperaments()) {
        auto d=make(12);
        auto &m=d.intervalMappings.front();
        m=regularMapping(spec.id);m.id="scheme";
        const auto &first=spec.generators.front();
        for(std::size_t i=0;i<spec.generators.size();++i) {
            const auto r=*parseTuningRatio(spec.generators[i].ratio);
            auto unit=std::vector<std::int64_t>(m.generators.size());
            unit[i+1]=1;
            const auto actual=mapInterval(m,*tuningMonzo(r));
            check(actual.coordinates==unit,"wrong generator coordinate");
            close(actual.cents,spec.generators[i].cents,"preset generator");
        }
        for(const auto &comma:spec.commas)
            check(mapInterval(m,*tuningMonzo(comma)).zero(),std::string(spec.name)+" comma outside kernel");
        const auto &marker=d.markers.front();
        auto settings=marker.mapping.get();settings.snap.gridOnly=false;
        settings.snap.ratioSubset=parseRatioSubset("5/4  3/2  5/2,6/4");
        check(settings.snap.ratioSubset.size()==2,"octave subset reduction");
        d.markers.front().mapping.set(settings);
        link(d,"a","b",first.ratio);
        close(cents(d,1),first.cents,"generator");
        const auto outside=resolveNominal(d,d.patterns[0],d.patterns[0].notes[0],d.patterns[0].notes[1],
                                          *parseLinkInput(first.ratio),{});
        check(!outside.inGrid,"RTT claimed a missing note was in the scale");
        auto tuned=d;
        tuned.intervalMappings[0].generators[1]+=.456789;
        refreshNominalLinks(tuned,&d);
        close(cents(tuned,1),first.cents+.456789,"RTT did not follow a custom size");
        auto j=projectData(tuned,false);
        check(parseProjectData(j)==tuned,"RTT round trip");
        j["intervalMappings"][0]["matrix"][0][1]=7;
        reject([&]{parseProjectData(j);},"does not match");
    }
    reject([]{mapInterval(regularMapping("sensi"),*tuningMonzo({11,8}));},"prime 11");
    reject([]{parseRatioSubset("3/2 foo");});
    reject([]{parseRatioSubset("1/0");});
    auto d=make(12);
    auto &m=d.intervalMappings.front();m=regularMapping("marvel");m.id="scheme";
    check(m.generators==std::vector<double>{1200.,700.6222,383.8540},"7-limit CWE defaults");
    check(regularMapping("undecimal-marvel").generators==std::vector<double>{1200.,700.6048,383.4538},
          "11-limit CWE defaults");
    close(regularMapping("septimal-meantone").generators[1],696.6562,"septimal CWE default");
    close(regularMapping("quarter-comma").generators[1],300.*std::log2(5.),"quarter-comma definition");
    const auto &spec=*regular::findPreset("marvel");
    auto args=regular::defaultInputs(spec);
    args[regular::Fifth]="698.012345";args[regular::Third]="386.000012";
    const auto tuned=regularMapping(spec.id,args);
    close(tuned.generators[1],698.012345,"builder fifth ignored");
    close(tuned.generators[2],386.000012,"builder third ignored");
    link(d,"a","b","3/2");link(d,"a","c","5/4");link(d,"a","d","7/4");
    auto prior=d;d.intervalMappings[0].generators=tuned.generators;
    refreshNominalLinks(d,&prior);
    close(cents(d,1),698.012345,"manual fifth");
    close(cents(d,2),386.000012,"manual third");
    close(cents(d,3),2.*(698.012345+386.000012)-1200.,"projected seventh");
    check(parseProjectData(projectData(d,false))==d,"rank-three custom values lost");
    std::cout<<"RTT: presets, independent generator changes, kernel and CWV round trip passed\n";
}
void rankMatching() {
    auto d=make(12);
    auto &marker=d.markers.front();
    const auto specs=scaleBuilderSpecs();
    const auto index=std::ranges::find(specs,rankScale::name,&ScaleBuilderSpec::name)-specs.begin();
    const auto build=[&](std::vector<std::string> values) {
        marker.scaleGrid=buildScale(index,values);
        marker.scaleGrid->scale.rootCents=0.;
        marker.scaleBuildSource=ScaleBuildSource{.method=std::string(rankScale::name),.inputs=values};
        check(rankScale::verifiedRecipe(marker).has_value(),"rank recipe not recognized");
    };
    build({"697.5c","5","1","2/1","1"});
    const auto recipe=rankScale::verifiedRecipe(marker);
    check(recipe->supportsOctaveRtt(),"rank 2 octave recipe");
    close(recipe->firstGenerator,697.5,"custom generator");
    auto &m=d.intervalMappings.front();
    m=tableMapping(MappingKind::Subgroup,mappingPrimes(11));m.id="scheme";
    MarkerMapping s{.use=MappingUse::Links,.scheme=m.id,.automatic=true};
    s.snap.gridOnly=true;s.snap.primeLimit=11;s.snap.oddLimit=15;s.snap.recognitionCents=16.;
    reconcileSpellings(s,*marker.scaleGrid);
    const NominalCandidates table(*marker.scaleGrid,440.,m,s);
    auto candidate=table.nearest(0.,702.,10.);
    check(candidate.table && !candidate.choices.empty() && candidate.choices.front().ratio==TuningRatio{3,2} && !candidate.automatic(),
        "rank-2 generator was forced to JI or confirmed without consent");
    close(candidate.target,697.5,"rank-2 generator snapped outside scale");
    close(table.nearest(697.5,1090.,10.).delta,390.,"non-root interval");
    check(!table.nearest(0.,99.,10.).snapped,"infinite chain leaked into finite scale");
    marker.scaleBuildSource->method=rankScale::legacyName;
    check(rankScale::verifiedRecipe(marker).has_value(),"legacy rank-2 recipe");
    marker.scaleBuildSource->inputs[0]="700c";
    check(!rankScale::verifiedRecipe(marker),"used stale builder recipe");
    marker.scaleBuildSource->inputs[0]="697.5c";
    marker.scaleBuildSource->method=rankScale::name;
    m=regularMapping("quarter-comma");m.id="scheme";m.generators[1]=recipe->firstGenerator;
    s.followRankGenerator=true;s.automatic=false;s.snap.recognitionCents=2.5;
    marker.mapping.set(s);
    link(d,"a","b","5/4",{.gridBound=true});
    close(cents(d,1),390.,"rank-2 mapped third 4G-2P");
    check(parseProjectData(projectData(d,false))==d,"rank-2 binding lost in CWV");
    m.generators[1]=695.;
    reject([&]{validateIntervalMappings(d);},"Rank-2 generator changed");
    build({"695c","5","1","2/1","1"});
    reconcileSpellings(s,*marker.scaleGrid);marker.mapping.set(s);
    refreshNominalLinks(d);
    close(cents(d,1),380.,"rank-2 third after retune");
    build({"3/2","2","2","600c","2"});
    check(!rankScale::verifiedRecipe(marker)->supportsOctaveRtt(),"multiple periods treated as single octave");
    close(MappingGrid(*marker.scaleGrid,440.).period,1200.,"repeated half octave");
    build({"18\\31","5","1","2/1","1"});
    close(rankScale::verifiedRecipe(marker)->firstGenerator,21600./31.,"fractional generator");
    build({"5/4","2","1","3/1","1"});
    check(!rankScale::verifiedRecipe(marker)->supportsOctaveRtt(),"tritave mapped as octave");
    m=tableMapping(MappingKind::Subgroup,mappingPrimes(11));m.id="scheme";
    s.followRankGenerator=false;reconcileSpellings(s,*marker.scaleGrid);
    const auto &g=*marker.scaleGrid;
    const auto row=MappingGrid(g,440.).match(1200.*std::log2(1.25));
    check(bool(row),"missing rational degree");
    s.spellings={{row->degree,degreeToken(g,row->degree),{5,4}}};
    marker.mapping.set(s);
    const NominalCandidates tri(g,440.,m,s);
    const auto period=1200.*std::log2(3.);
    const auto up=tri.identify(row->cents,period);
    const auto down=tri.identify(period,row->cents);
    check(up.table && up.table->periods==1 && up.automatic() && up.choices[*up.automatic()].ratio==TuningRatio{12,5},
          "tritave crossing lost the period ratio");
    check(down.table && down.table->periods==-1 && down.automatic() && down.choices[*down.automatic()].ratio==TuningRatio{5,12},
          "descending tritave crossing");
    check(!periodMonzo(s,1900.,1),"invented rational for a decimal period");
    build({"3/2","1","0","2/1","1","5/4","1","0"});
    check(rankScale::verifiedRecipe(marker)->rank==3 && !rankScale::verifiedRecipe(marker)->supportsOctaveRtt(),
          "Rank-3 interpreted as Rank-2");
    std::cout<<"Rank-2: finite grid, directed JI, linked RTT, legacy recipe, multiple periods and tritave passed\n";
}
void rankNMatching() {
    auto d=make(12);
    auto &marker=d.markers.front();
    auto &m=d.intervalMappings.front();
    auto &notes=d.patterns.front().notes;
    const auto specs=scaleBuilderSpecs();
    const auto index=std::ranges::find(specs,rankScale::name,&ScaleBuilderSpec::name)-specs.begin();
    MarkerMapping s{.use=MappingUse::Links,.scheme="scheme",.automatic=true};
    s.snap.gridOnly=true;s.snap.primeLimit=11;s.snap.oddLimit=15;s.snap.recognitionCents=16.;
    auto build=[&](std::vector<std::string> v) {
        marker.scaleGrid=buildScale(index,v);
        marker.scaleGrid->scale.rootCents=0.;
        marker.scaleBuildSource=ScaleBuildSource{.method=std::string(rankScale::name),.inputs=std::move(v)};
        return rankScale::verifiedRecipe(marker).value();
    };
    auto recipe=build({"[-1 1 0⟩","5","1","2/1","1","-2,0,1","1","0","7/4","1","0","11/8","1","0"});
    const auto setup=[&] {
        m.id=s.scheme;
        reconcileSpellings(s,*marker.scaleGrid);marker.mapping.set(s);
        validateIntervalMappings(d);
        return NominalCandidates(*marker.scaleGrid,440.,m,s,{}, {},&recipe);
    };
    const auto hitRatio=[](const NominalSnapResult &hit,TuningRatio r){
        return hit.automatic() && hit.choices[*hit.automatic()].ratio==r &&
               (hit.choices[*hit.automatic()].sources&LinkGenerator);
    };
    const auto ji=[](TuningRatio r){return 1200.*std::log2(r.value());};
    check(recipe.rank==5 && recipe.axes[1].ratio==TuningRatio{3,2} && recipe.axes[2].ratio==TuningRatio{5,4},
          "Rank-5 ratio/Monzo inputs");
    m=rankScale::generatorMapping(recipe,rankScale::Identities(5),mappingPrimes(7),false);
    const auto five=setup();
    check(MappingGrid(*marker.scaleGrid,440.).rows.size()==56,"Rank-5 finite box");
    for(const auto ratio:{TuningRatio{81,64},TuningRatio{1155,1024}}) {
        auto hit=five.identify(0.,ji(ratio));
        check(hitRatio(hit,ratio) && hit.choices.size()==1 && hit.binding(0)->rankSteps.size()==5,
              "A ratio from the exact recipe was replaced by a simpler one");
        check(hitRatio(five.identify(ji(ratio),0.),{ratio.denominator,ratio.numerator}),"Rank-5 inverse");
    }
    const auto high=five.identify(0.,ji({1155,1024}));
    link(d,"a","b","1155/1024",{.table=high.binding(0),.gridBound=true});
    close(cents(d,1),ji({1155,1024}),"Rank-5 generator link");
    check(nominalLabel(notes[1].pitchLinks.front(),false)=="1155/1024","Exact generator labelled approximate");
    const auto encoded=projectData(d,false);
    check(encoded.at("formatVersion")==102,"Rank-5 version "+encoded.at("formatVersion").dump());
    const auto reopened=parseProjectData(encoded);
    check(reopened==d,"Rank-5 CWV round trip");
    auto downgraded=encoded;downgraded["formatVersion"]=101;
    reject([&]{parseProjectData(downgraded);});
    auto broken=d;
    broken.patterns.front().notes[1].pitchLinks.front().nominal->table->rankSteps[2]++;
    reject([&]{refreshNominalLinks(broken);});
    const auto inverse=rankScale::independentMapping(recipe,rankScale::Identities(5));
    check(inverse.matrix.size()==5 && inverse.basis==mappingPrimes(11),"Independent Rank-5 basis");
    close(mapInterval(inverse,*tuningMonzo({1155,1024})).cents,ji({1155,1024}),"Rank-5 independent RTT");
    notes[1].pitchLinks.clear();notes[1].pitch.value=440.;
    notes[0].pitchLinkAnchor=false;
    // An extreme absolute identity may overflow while a local difference
    // (computed first in Monzo space) still has a small exact answer.
    recipe=build({"3/2","41","0","2/1","1"});
    m=rankScale::generatorMapping(recipe,rankScale::Identities(2),{2,3,5,7},false);
    s.snap.recognitionCents=25.;
    const auto longChain=setup();
    const auto end=std::fmod(41.*ji({3,2}),1200.);
    check(longChain.identify(0.,end).choices.empty(),"Oversize generator product silently became 2/1");
    check(hitRatio(longChain.identify(end-ji({3,2}),end),{3,2}),"Large exponents failed to cancel");
    recipe=build({"700c","8183","0","2/1","1"});
    m=rankScale::generatorMapping(recipe,rankScale::Identities{std::nullopt,TuningRatio{3,2}},{2,3},false);
    const auto folded=setup().identify(0.,700.);
    check(folded.choices.size()==7 && std::ranges::any_of(folded.choices,[](const auto &c){
        return c.ratio==TuningRatio{3,2} && c.rankSteps==std::vector<int>{0,1};
    }),"Missing or duplicated spellings on a long folded chain");
    s.snap.recognitionCents=16.;
    recipe=build({"390c","1","0","2/1","1","5/4","1","0"});
    m=rankScale::generatorMapping(recipe,rankScale::Identities(3),{2,3,7},false);
    const auto restricted=setup();
    check(hitRatio(restricted.identify(0.,ji({5,4})),{5,4}),"Subgroup hid the authored ratio");
    check(restricted.identify(0.,390.).choices.empty(),"An authored 5/4 widened the 2.3.7 fallback subgroup");
    check(parseProjectData(projectData(d,false))==d,"Search subgroup changed on reload");
    reject([&]{auto bad=m;bad.rankSearchBasis={2,3,11};validateMapping(bad);},"search basis");
    recipe=build({"697.5c","1","0","2/1","1","5/4","1","0"});
    for(bool odd:{false,true}) {
        m=rankScale::generatorMapping(recipe,rankScale::Identities(3),mappingPrimes(11),odd);
        const auto mixed=setup();
        auto unknown=mixed.identify(0.,697.5);
        check(!unknown.automatic() && unknown.choices.at(0).ratio==TuningRatio{3,2} &&
              !unknown.choices.front().confirmed,"Unlabelled axis bypassed tolerance confirmation");
        check(hitRatio(mixed.identify(697.5,697.5+ji({5,4})),{5,4}),"Shared unknown axis did not cancel");
    }
    const auto spellRow=[&](double offset) {
        notes[3].pitch=Pitch::relative(offset);
        const TonnetzView options{.enabled=true,.note=9,.spelling=true};
        const SpellingOccurrence instance{0,&notes[3],notes[3].start.value(),1};
        const auto result=indexSpellings(d,options,{&instance,1}).at(1);
        notes[3].pitch={PitchBinding::AbsoluteHz,440.,{}};
        return result;
    };
    check(spellRow(697.5).state==SpelledPitch::Missing,"A tolerance guess became a Tonnetz identity");
    const auto ids=rankScale::parseIdentities(std::vector<std::string>{"","[-1 1 0⟩","5/4"});
    recipe=build({"697.5c","4","0","2/1","1","390c","1","0"});
    m=rankScale::generatorMapping(recipe,ids,mappingPrimes(11),false);s.automatic=false;
    const auto same=setup().identify(0.,390.);
    check(!same.automatic() && same.choices.size()==2,"Coincident generator routes were combined");
    check(spellRow(390.).state==SpelledPitch::Ambiguous,"Coincident Rank-N paths were collapsed on the Tonnetz");
    const auto tagged=spellRow(697.5);
    check(tagged.state==SpelledPitch::Known && tagged.relative==*tuningMonzo({3,2}),"Tonnetz ignored labelled generator");
    for(int i=0;i<2;++i) {
        const auto r=same.choices[i].ratio;
        check(r==TuningRatio{5,4} || r==TuningRatio{81,64},"Unexpected Rank-3 spelling");
        link(d,"a",r==TuningRatio{5,4}?"b":"c",std::to_string(r.numerator)+"/"+std::to_string(r.denominator),{.table=same.binding(i),.gridBound=true});
    }
    auto prior=parseProjectData(projectData(d,false));
    recipe=build({"695c","4","0","2/1","1","390c","1","0"});
    const auto separated=setup();
    const auto manual=tableTargets(separated.grid(),s,0.,*parseLinkInput("81/64"),separated.paths());
    check(manual.size()==1 && manual.front().rankSteps==std::vector<int>{-2,4,0},
          "Manual ratio chose the nearest JI row instead of the declared path");
    refreshNominalLinks(d,&prior);
    close(cents(d,1),390.,"G2 after split");
    close(cents(d,2),380.,"4 G1 - 2 P after split");
    check(nominalLabel(notes[1].pitchLinks.front(),false)=="~5/4" &&
          nominalLabel(notes[2].pitchLinks.front(),false)=="~81/64","Generator identity lost on retune");
    check(parseProjectData(projectData(d,false))==d,"Split routes not persisted");
    for(auto &n:notes){n.pitchLinks.clear();n.pitch.value=440.;}
    recipe=build({"700c","2","1","2/1","1","384c","2","1"});
    const auto marvel=regularMapping("marvel");
    auto preset=marvel;
    rankScale::followPreset(preset,recipe);
    check(preset.generators==std::vector<double>{1200.,700.,384.},"Rank-3 preset did not follow both axes");
    auto swapped=recipe;
    swapped.axes[1].ratio=TuningRatio{5,4};swapped.axes[2].ratio=TuningRatio{3,2};
    reject([&]{rankScale::followPreset(preset,swapped);},"order disagree");
    reject([&]{rankScale::validateRecipe(preset,swapped,true);},"order disagree");
    auto alternative=recipe;
    alternative.axes[1].ratio=TuningRatio{112,75}; // 3/2 divided by Marvel's 225/224.
    alternative.axes[2].ratio=TuningRatio{5,4};
    rankScale::followPreset(preset,alternative);
    check(rankScale::parseIdentities(std::vector<std::string>{"3/2*81/80"})[0]==TuningRatio{243,160},
          "Generator products must retain their reduced ratio");
    m=rankScale::temperament(recipe,ids,marvel.basis,marvel.matrix);
    s.snap.recognitionCents=2.5;s.followRankGenerator=true;
    const auto custom=setup();
    close(mapInterval(m,*tuningMonzo({225,224})).cents,0.,"Marvel kernel");
    const auto seventh=custom.identify(0.,968.);
    check(std::ranges::find(seventh.choices,TuningRatio{7,4},&NominalCandidate::ratio)!=seventh.choices.end(),
          "Rank-3 matrix lookup");
    link(d,"a","b","7/4",{.gridBound=true});
    close(cents(d,1),968.,"Rank-3 RTT seventh");
    prior=parseProjectData(projectData(d,false));
    recipe=build({"699c","2","1","2/1","1","387c","2","1"});
    m=rankScale::temperament(recipe,ids,marvel.basis,marvel.matrix);
    setup();refreshNominalLinks(d,&prior);
    close(cents(d,1),972.,"Rank-3 RTT after retuning both axes");
    check(parseProjectData(projectData(d,false))==d,"Rank-3 matrix round trip");
    reject([&]{auto bad=m;bad.matrix[2][2]=2;validateMapping(bad);},"unit vector");
    reject([&]{auto bad=m;bad.matrix.front().pop_back();validateMapping(bad);});
    reject([&]{auto bad=ids;bad[2]=bad[1];rankScale::independentMapping(recipe,bad);});
    reject([&]{rankScale::parseIdentities(std::vector<std::string>{"700c"});});
    notes[1].pitchLinks.clear();notes[1].pitch.value=440.;
    recipe=build({"2/1","1","0","3/1","1","5/4","1","0"});
    m=rankScale::independentMapping(recipe,rankScale::Identities(3));
    close(rankScale::mappedOctave(m),1200.,"RTT prime two is not always P");
    check(hitRatio(setup().identify(1200.,ji({3,1})),{3,2}),"Non-octave RTT");
    reject([&]{rankScale::followPreset(preset,recipe);});
    recipe=build({"5/4","2","0","3/1","2","7/4","2","0"});
    m=rankScale::generatorMapping(recipe,rankScale::Identities(3),mappingPrimes(11),false);
    s.followRankGenerator=false;
    check(hitRatio(setup().identify(ji({15,4}),ji({9,1})),{12,5}),"Repeated non-octave Rank-N period crossing");
    std::cout<<"Rank-N: exact Monzos, partial ratios, tolerance, split routes, custom RTT and CWV passed\n";
}
void exactNominalLabel() {
    auto d=make(12);
    auto &m=d.intervalMappings.front();
    m=regularMapping("quarter-comma");m.id="scheme";
    link(d,"a","b","5/4");link(d,"a","c","3/2");
    const auto label=[&](int i){return nominalLabel(d.patterns.front().notes[i].pitchLinks.at(0),false);};
    check(label(1)=="5/4" && label(2)=="~3/2","Quarter comma exact major third versus tempered fifth");
    const auto saved=parseProjectData(projectData(d,false));
    check(saved.patterns.front().notes[1].pitchLinks.at(0).nominal.has_value(),"Exact label removed active mapping");
    m.generators[1]+=0.00001;refreshNominalLinks(d,&saved);
    check(label(1)=="~5/4","Rounded zero conflated with exact equality");
    m.generators[1]=700.;refreshNominalLinks(d,&saved);
    close(cents(d,1),400.,"Nominal equal interval stopped following the mapping");
    check(label(1)=="~5/4","Nominal tag missing after retune");

    // Eight major thirds lie entirely on the finite Eb..G# fifth chain.
    // The four crossing its wolf must stay approximate even at a wide tolerance.
    const auto preset=std::ranges::find(tuningPresets(),"Quarter-comma meantone (Eb-G#)",&TuningPreset::name);
    check(preset!=tuningPresets().end(),"Historical meantone missing");
    PatternPitchGrid historical{preset->scale,12};
    historical.scale.rootCents=-900.+36.77;
    auto table=tableMapping(MappingKind::Subgroup,{2,3,5});table.id="historical";
    MarkerMapping s{.use=MappingUse::Links,.scheme=table.id,.automatic=true};
    s.snap.recognitionCents=50.;s.snap.ratioSubset={{5,4},{8,5}};
    reconcileSpellings(s,historical);
    const NominalCandidates names(historical,442.,table,s);
    for(int fifth=-3;fifth<=8;++fifth) {
        const int degree=(7*fifth+24)%12;
        const auto a=names.grid().position(degree,-1).value().cents;
        const auto b=names.grid().position((degree+4)%12,-1+(degree+4)/12).value().cents;
        const auto up=names.identify(a,b),down=names.identify(b,a);
        const bool pure=fifth+4<=8;
        check(up.choices.size()==1 && down.choices.size()==1 && up.choices[0].ratio==TuningRatio{5,4} &&
              down.choices[0].ratio==TuningRatio{4,5},"Historical major third aliases");
        check(up.choices[0].matchesJust()==pure && down.choices[0].matchesJust()==pure &&
              up.automatic().has_value()==pure && down.automatic().has_value()==pure,
              "Historical thirds must follow the actual chain, including its wolf");
    }
}
void manyRankLinks() {
    auto d=make(12);
    auto &marker=d.markers.front();
    auto &m=d.intervalMappings.front();
    const auto specs=scaleBuilderSpecs();
    const auto index=std::ranges::find(specs,rankScale::name,&ScaleBuilderSpec::name)-specs.begin();
    marker.scaleBuildSource=ScaleBuildSource{.method=std::string(rankScale::name),.inputs={"697.5c","5","1","2/1","1"}};
    marker.scaleGrid=buildScale(index,marker.scaleBuildSource->inputs);marker.scaleGrid->scale.rootCents=0.;
    m=tableMapping(MappingKind::Subgroup,mappingPrimes(11));m.id="scheme";
    MarkerMapping s{.use=MappingUse::Links,.scheme=m.id,.automatic=true};
    s.snap.gridOnly=true;s.snap.primeLimit=11;s.snap.oddLimit=15;s.snap.recognitionCents=16.;
    reconcileSpellings(s,*marker.scaleGrid);marker.mapping.set(s);
    auto &p=d.patterns.front();
    p.notes.resize(2);
    const auto hit=NominalCandidates(*marker.scaleGrid,440.,m,s).identify(0.,390.);
    link(d,"a","b","5/4",{.table=hit.table,.gridBound=true});
    const auto a=p.notes[0],b=p.notes[1];
    for(int i=1;i<1024;++i) {
        auto source=a,target=b;
        source.id+=std::to_string(i);target.id+=std::to_string(i);
        source.start=Beat(i*2);target.start=Beat(i*2+1);
        target.pitchLinks.front().source=source.id;
        p.notes.push_back(std::move(source));p.notes.push_back(std::move(target));
    }
    const auto before=d;
    NominalImpact impact;
    const auto start=std::chrono::steady_clock::now();
    refreshNominalLinks(d,&before,&impact);
    validateResolvedLinks(d);
    const auto ms=std::chrono::duration<double,std::milli>(std::chrono::steady_clock::now()-start).count();
    check(!impact.conflicts && impact.followed==1024 && d==before,"large Rank-2 grid changed notes");
    std::cout<<"1024 Rank-2 links: review and save validation "<<ms<<" ms\n";
    // A reverse edge creates a cycle even when the pitches close exactly.
    auto broken=d;
    reject([&]{setPitchLink(broken.patterns[0],"b","a",{{},-390.},440.);},"Freeze a table edge");
    check(broken==d,"failed table cycle partly committed");
    auto &notes=broken.patterns.front().notes;
    auto reverse=notes[1].pitchLinks.front();
    reverse.source=notes[1].id;reverse.interval={{},-390.};reverse.nominal.reset();
    notes[0].pitchLinks.push_back(reverse);
    reject([&]{refreshNominalLinks(broken);},"Freeze a table edge");
}
void inheritedGrid() {
    auto d=make(12);
    auto &p=d.patterns.front();
    auto inherited=d.markers.front();
    inherited.id="shifted";inherited.at=Beat(1);inherited.scaleGrid->scale.rootCents=7.;
    inherited.scaleRootOffsetCents=7.;inherited.mapping.set({.use=MappingUse::Inherit});
    auto s=d.markers.front().mapping.get();s.snap.preferredByStep[4]={5,4};d.markers.front().mapping.set(s);
    d.markers.push_back(inherited);
    MappingView view;
    const auto *first=view.at(d,p.id,"piano",0.,0.);
    const auto *second=view.at(d,p.id,"piano",1.,1.);
    check(first==&d.markers.front() && second && second->id=="shifted" &&
          second->mapping.get().scheme==s.scheme && second->mapping.get().snap.preferredByStep.empty() &&
          !first->mapping.get().snap.preferredByStep.empty(),"inherited grid carried a local choice");
    const auto candidates=NominalCandidates(intervalPitchGrid(*second),440.,d.intervalMappings[0],second->mapping.get());
    close(candidates.nearest(0.,400.).target,407.,"inherited grid ignored the local root");
    reject([&]{link(d,"a","b","5/4",{.gridBound=true});},"Outside the target");
    auto interval=*parseLinkInput("5/4");interval.cents=7.;
    setNominalLink(d,p,"a","b",interval,{.gridBound=true});
    close(cents(d,1),407.,"inherited grid commit");
    check(parseProjectData(projectData(d,false))==d,"inherited grid round trip");
    std::cout<<"Inheritance: shifted root retained during preview, commit and reload\n";
}
void matchingDefaults() {
    for(bool odd:{false,true}) {
        auto m=tableMapping(odd?MappingKind::OddLimit:MappingKind::Subgroup,mappingPrimes(odd?511:11));m.id="match";
        int total=0,covered=0,ambiguous=0;
        for(int n:{12,17,19,22,24,31,34,53}) {
            PatternPitchGrid g{.edo=n};g.scale.rootCents=0.;
            MarkerMapping s{.use=MappingUse::Links,.scheme="match"};
            s.snap.primeLimit=odd?511:11;s.snap.oddLimit=odd?11:15;
            s.snap.recognitionCents=suggestedMatchTolerance(g);
            check(s.snap.recognitionCents<600./n,"overlapping tolerance");
            reconcileSpellings(s,g);
            NominalCandidates pool(g,440.,m,s);
            const auto rows=pool.degrees();
            total+=int(rows.size());
            std::set<std::pair<std::uint64_t,std::uint64_t>> seen;
            for(auto &row:rows) {
                covered+=!row.choices.empty();ambiguous+=row.choices.size()>1;
                for(auto &candidate:row.choices) {
                    check(seen.emplace(candidate.ratio.numerator,candidate.ratio.denominator).second,
                          "one ratio suggested on several EDO rows");
                    close(candidate.mapped,row.target,"approximation changed the tuning grid");
                }
            }
            if(n==12) {
                check(!rows[3].choices.empty() && !rows[4].choices.empty() && !rows[7].choices.empty() &&
                      rows[3].choices.front().ratio==TuningRatio{6,5} && rows[4].choices.front().ratio==TuningRatio{5,4} &&
                      rows[7].choices.front().ratio==TuningRatio{3,2},"12 EDO suggested intervals");
                check(odd==rows[11].choices.empty(),"11 odd-limit should omit 15/8");
                check(!rows[4].automatic(),"tentative JI persisted without confirmation");
            }
        }
        check(total==212 && covered==(odd?146:162) && ambiguous==(odd?22:40),"matching defaults changed");
        std::cout<<(odd?"Odd 11":"Prime 11, odd 15")<<": "<<covered<<"/"<<total<<" rows, "<<ambiguous<<" ambiguous\n";
    }
    Marker named{.type="scale",.scaleId="ionian"};
    named.scaleGrid=markerScaleGrid(*findMarkerScale("ionian"),9,13.5);
    for(const auto flags:{0,1,2}) {
        named.scaleSnap=flags==1;named.scaleFold=flags==2;
        const auto pitch=intervalPitchGrid(named);
        const MappingGrid grid(pitch,440.);
        check(grid.rows.size()==(flags?7:12) && grid.contains(113.5)==!flags,"snap/fold grid mismatch");
        const auto normal=markerPitchSnapGrid(named);
        const TuningSnapGrid snap(Document{},&*normal);
        for(const auto &row:grid.rows) {
            const auto hz=440.*std::exp2(row.cents/1200.);
            close(snap.nearest(hz),hz,"ordinary snap disagrees with interval grid");
        }
    }
}
void snapping() {
    auto d=make(31);
    auto s=d.markers.front().mapping.get();
    const auto &m=d.intervalMappings.front();
    const auto &g=*d.markers.front().scaleGrid;
    const double h=1200./31;
    LinkCandidate rogue{551.,{{{11,8}}},LinkCustom};
    const auto table=[&]{return NominalCandidates(g,440.,m,s,std::span(&rogue,1),std::span(&rogue,1));};
    auto space=table();
    {
        auto filter=s;
        filter.snap.primeSubset=parseMappingNumbers("2.3.7.11");
        auto wide=edoMapping(31,{2,3,5,7,11});
        wide.id=m.id;
        const auto choices=NominalCandidates(g,440.,wide,filter).degrees();
        bool eleven=false;
        for(const auto &row:choices)for(const auto &c:row.choices) {
            check(c.ratio.numerator%5 && c.ratio.denominator%5,"Excluded 5 leaked");
            eleven|=c.ratio==TuningRatio{11,8};
        }
        check(eleven,"Subset failed to override 7-limit");
    }
    const auto rows=space.degrees();
    std::set<int> missing;
    for(int i=0;i<31;++i) {
        if(rows[i].choices.empty())missing.insert(i);
        for(const auto &v:rows[i].choices)check(tuningRatioLimit(v.ratio)<=7,"G07 prime leak");
    }
    check(missing==std::set<int>{1,4,9,14,17,22,27,30},"G01 expected 23/31");
    const auto unique=[](const auto &result,TuningRatio expected) {
        check(result.automatic() && result.choices[*result.automatic()].ratio==expected,
              "Unexpected spelling at "+std::to_string(result.delta));
    };
    unique(rows[18],{3,2});unique(rows[25],{7,4});
    unique(space.nearest(5*h,23*h),{3,2});unique(space.nearest(23*h,5*h),{2,3});
    unique(space.nearest(0,49*h),{3,1});
    check(std::ranges::any_of(rows[23].choices,[](auto r){return r.ratio==TuningRatio{5,3};}),"G04 root label");
    check(!rows[5].automatic() && rows[5].choices.size()==3,"G03 ambiguity");
    for(auto r:{TuningRatio{9,8},TuningRatio{10,9},TuningRatio{28,25}})
        check(std::ranges::find(rows[5].choices,r,&NominalCandidate::ratio)!=rows[5].choices.end(),"G03 missing candidate");
    check(space.nearest(0.,17*h).snapped && !space.nearest(0.,17*h).automatic(),"G02 missing row");
    s.snap.requireRatio=true;
    check(!table().nearest(0.,17*h,12.).snapped,"G02 distance");
    close(table().nearest(0.,17*h).target,16*h,"G02 tie lower");
    close(table().nearest(0.,17*h,0.,0.,18*h).target,18*h,"G02 previous tie");
    s.snap.requireRatio=false;s.snap.preferredByStep.emplace(5,TuningRatio{9,8});
    unique(table().nearest(0.,5*h),{9,8});
    d.markers[0].mapping.set(s);
    const auto saved=projectData(d,false);
    check(saved.at("formatVersion")==101,"G03 version");
    const auto loaded=parseProjectData(saved);
    if(loaded!=d) {
        std::cerr<<"markers "<<(loaded.markers==d.markers)<<" mappings "<<(loaded.intervalMappings==d.intervalMappings)
                 <<" notes "<<(loaded.patterns==d.patterns)<<" snap "<<(loaded.markers[0].mapping.get()==s)<<"\n";
        std::cerr<<nlohmann::json::diff(saved,projectData(loaded,false)).dump()<<"\n";
    }
    check(loaded==d,"G03 preference roundtrip");
    check(space.nearest(3.,18*h).choices.empty(),"G05 off grid strict");
    s.snap.recognitionCents=4.;
    const auto corrected=table().nearest(3.,18*h);
    check(!corrected.automatic() && corrected.choices.size()==1,"G05 explicit correction");
    close(corrected.choices[0].residual,-3.,"G05 residual");
    d.patterns.front().notes.front().pitch.value=440.*std::exp2(3./1200.);
    reject([&]{link(d,"a","b","3/2",{.gridBound=true});},"Outside");
    setNominalLink(d,d.patterns.front(),"a","b",{{{3,2}},-3.},{.gridBound=true});
    close(cents(d,0),3.,"G05 source moved");close(cents(d,1),18*h,"G05 off-grid target moved");
    s.snap.maxDeviationCents=0.;check(table().nearest(0,18*h).choices.empty(),"zero limit");
    s.snap.maxDeviationCents.reset();check(!table().nearest(0,18*h).choices.empty(),"disabled limit");
    std::cout<<"G01-G05 G07: 23/31 groups, 3 alternatives at step 5, hard limits and off-grid residual passed\n";
}
void tableTests() {
    auto d=make(12);
    auto &marker=d.markers.front();
    auto &g=*marker.scaleGrid;
    g.scale.mode="scala";g.scale.intervals={"200.0","388.0","702.0","2/1"};
    check(!mappingEdo(g),"Unequal Scala misclassified");
    auto m=tableMapping(MappingKind::Table,{2,3,5});m.id="scheme";d.intervalMappings[0]=m;
    MarkerMapping s{.use=MappingUse::Links,.scheme=m.id};
    reconcileSpellings(s,g);
    s.spellings={{1,"200.0",{9,8}},{2,"388.0",{5,4}}};
    marker.mapping.set(s);
    const auto rows=NominalCandidates(g,440.,m,s);
    const auto hit=rows.identify(200.,388.);
    check(hit.table && hit.automatic() && hit.choices[0].ratio==TuningRatio{10,9},"A07 wrong row ratio");
    close(hit.choices.front().mapped,188.,"A07 wrong source");
    close(rows.identify(0.,388.).choices.front().mapped,388.,"A07 root");
    link(d,"a","b","5/4",{.table=rows.identify(0.,388.).table});
    close(cents(d,1),388.,"A07 spelling moved the pitch");
    check(parseProjectData(projectData(d,false))==d,"A07 table roundtrip");
    const auto &target=d.patterns.front().notes[1];
    const std::array<SpellingOccurrence,1> instance{{{0,&target,1.,22}}};
    const ChordVoice v{388.,388.,nullptr,22};
    TonnetzView look{.enabled=true,.edo=0,.note=9};
    TonnetzSources actual(d,look,instance);
    auto live=tonnetzPosition(TonnetzGrid(0),&actual,v,target,0.,2.5);
    check(live.kind==TonnetzPosition::Pitch,"A07 actual view claimed exact");
    look.spelling=true;
    TonnetzSources written(d,look,instance);
    auto named=tonnetzPosition(TonnetzGrid(0),&written,v,target,0.,2.5);
    check(named.kind==TonnetzPosition::Spelling && named.cell==TonnetzGrid::Point{0,1},"A07 lost confirmation");
    close(named.error,388.-1200.*std::log2(1.25),"A07 tuning deviation");
    auto changed=g;
    changed.scale.intervals[1]="389.0";
    reconcileSpellings(s,changed);
    check(s.spellings[1].pending && !s.spellings[0].pending,"stale identity");
    auto other=tableMapping(MappingKind::Subgroup,{2,3,7});other.id="scheme";
    s.spellings.clear();s.snap.recognitionCents=12.;reconcileSpellings(s,g);
    auto candidates=NominalCandidates(g,440.,other,s).identify(0.,388.);
    check(!std::ranges::any_of(candidates.choices,[](auto c){return c.ratio==TuningRatio{5,4};}),"subgroup leak");
    other=tableMapping(MappingKind::OddLimit,mappingPrimes(13));other.id="scheme";
    s.snap.primeLimit=13;s.snap.oddLimit=15;
    candidates=NominalCandidates(g,440.,other,s).identify(0.,388.);
    check(std::ranges::any_of(candidates.choices,[](auto c){return c.ratio==TuningRatio{5,4};}),"odd limit match");
    check(!candidates.automatic(),"approximate table suggestion auto-confirmed");
    s.snap.ratioSubset=parseRatioSubset("3/2");
    const NominalCandidates subset(g,440.,other,s);
    check(subset.identify(0.,388.).choices.empty() && !subset.identify(0.,702.).choices.empty(),"ratio filter bypassed");
    check(!subset.identify(0.,1902.).choices.empty(),"octave class lost");
    s.snap.preferredByRow[rowPreference(*candidates.table)]={5,4};s.snap.ratioSubset.clear();
    check(NominalCandidates(g,440.,other,s).identify(0.,388.).automatic().has_value(),"explicit row preference ignored");
    auto kbm=g;
    kbm.scale.keyboardMapping=KeyboardMapping{.size=4,.firstKey=60,.lastKey=63,.middleKey=60,
        .referenceKey=60,.referenceHz=440.,.formalOctave=4,.degrees={0,1,{},3}};
    MappingGrid keys(kbm,440.);
    check(keys.contains(200.) && !keys.contains(388.) && !keys.contains(1200.),"KBM invented unreachable pitches");
    std::cout<<"A07: table, JI subgroup, odd limit, KBM and scale identity passed\n";
}
void spelling() {
    auto d=make(12);
    auto &p=d.patterns[0];
    link(d,"a","b","5/4");
    link(d,"a","c","81/64");
    link(d,"a","d","3/2");
    link(d,"d","e","5/4");
    p.notes[5].pitch=Pitch::relative(400.);
    TonnetzView view{.enabled=true,.note=9,.spelling=true};
    const auto makeSources=[&] {
        std::vector<SpellingOccurrence> instances;
        for(const auto &n:p.notes)instances.push_back({0,&n,n.start.value(),instances.size()+1});
        return TonnetzSources(d,view,instances);
    };
    const auto locate=[&](const TonnetzSources &sources,int i,double bend=0.) {
        const ChordVoice v{cents(d,i)+bend+17.,cents(d,i),nullptr,std::uint64_t(i+1),17.};
        return tonnetzPosition(TonnetzGrid(0),&sources,v,p.notes[i],*view.originCents(),100.);
    };
    using Point=TonnetzGrid::Point;
    using Pos=TonnetzPosition;
    auto initial=makeSources();
    const auto b=locate(initial,1,70.);
    check(b.kind==Pos::Spelling && b.cell==Point{0,1} && locate(initial,2).cell==Point{4,0},"A03 unison spellings merged");
    close(b.error,400.-1200.*std::log2(1.25),"A08 performance changed nominal tuning");
    check(locate(initial,4).cell==Point{1,1},"A08 lost source relation");
    check(locate(initial,5).kind==Pos::Outside,"A08 invented identity");
    view.offset="21.22";
    check(locate(makeSources(),1).kind==Pos::Unaligned,"A08 rounded unaligned origin");
    view.notation=1;view.octave=5;view.offset="5/4";
    const auto ratio=locate(makeSources(),1);
    view.notation=2;view.offset="-2, 0, 1";
    const auto monzo=locate(makeSources(),1);
    check(ratio.cell==Point{} && ratio.kind==Pos::Spelling && monzo.cell==ratio.cell && monzo.kind==ratio.kind,
          "A08 Monzo and ratio disagree");
    close(ratio.error,monzo.error,"A08 Monzo cents");
    view.offset="0";view.notation=0;view.octave=4;
    link(d,"a","b","21/16");
    check(locate(makeSources(),1).kind==Pos::HigherPrime,"A10 hidden prime 7");
    view.notation=1;view.offset="7/4";
    auto reduced=locate(makeSources(),1);
    check(reduced.kind==Pos::Spelling && reduced.cell==Point{1,0},"A10 cancelled prime was retained");
    auto paths=make(12);
    link(paths,"a","b","9/8");link(paths,"b","c","9/8");link(paths,"a","c","5/4");
    auto &notes=paths.patterns[0].notes;
    view.notation=0;view.offset="0";
    // Only the destination is audible in a trimmed clip.
    const std::array<SpellingOccurrence,1> tail{{{0,&notes[2],2.,37}}};
    auto multiple=indexSpellings(paths,view,tail).at(37);
    check(multiple.state==SpelledPitch::Ambiguous && multiple.relative!=multiple.alternative,"A04 ignored path ambiguity");
    link(paths,"a","c","5/4",{.primary=true});
    const std::array<SpellingOccurrence,1> chosen{{{0,&notes[2],2.,37}}};
    const auto one=indexSpellings(paths,view,chosen).at(37);
    check(one.state==SpelledPitch::Known && one.relative==*tuningMonzo({5,4}),"A04 primary link ignored");
    auto mixed=make(12);
    auto alt=edoMapping(12,{2,3,5,7},"",{12,18,28,34});alt.id="alt";
    mixed.intervalMappings.push_back(alt);
    auto later=mixed.markers.front();
    later.at=Beat(4);later.id="next";
    auto cfg=later.mapping.get();cfg.scheme=alt.id;
    later.mapping.set(cfg);mixed.markers.push_back(later);
    const auto *note=&mixed.patterns.front().notes[0];
    std::array<SpellingOccurrence,2> repeats{{{0,note,0.,42},{0,note,4.,85}}};
    TonnetzSources context(mixed,view,repeats);
    const ChordVoice v{0.,0.,nullptr,42},w{0.,0.,nullptr,85};
    const std::array voices{v,w};
    check(!context.axes(12,voices),"A10 different Vals combined");
    const auto pair=context.axes(12,std::span(voices).last(1));
    check(pair==Point{6,4} && TonnetzGrid(12,*pair).layers==2 && TonnetzGrid(12).layers==1,"A10 wrong custom layers");
    context.view.edo=12;
    check(context.axes(12,voices)==Point{7,4},"A10 manual reference");
    context.view.valMode=TonnetzValMode::Marker;
    check(!context.axes(12,voices) && context.axes(12,std::span(voices).last(1))==Point{6,4},
          "Manual EDO cannot follow marker Val");
    context.view.edo=-1;
    context.view.valMode=TonnetzValMode::Patent;
    check(context.axes(12,voices)==Point{7,4},"Patent Val did not override mixed markers");
    context.view.valMode=TonnetzValMode::Custom;
    context.view.valText="12 19 29";
    check(context.axes(12,voices)==Point{7,5},"Custom Val did not override mixed markers");
    auto &sparse=mixed.intervalMappings.back();
    sparse=edoMapping(12,{2,3,7},"",{12,19,28});sparse.id="alt";
    view.valMode=TonnetzValMode::Marker;
    const TonnetzSources distinct(mixed,view,repeats);
    check(distinct.axes(12,std::span(voices).last(1))==Point{7,4} && !distinct.axes(12,voices),
          "A10 merged 7/4 with 5/4 just because the Val used identical steps");
    sparse=subgroupEdo(12,*RationalBasis::parse("2.3.25"));sparse.id="alt";
    check(TonnetzSources(mixed,view,repeats).axes(12,std::span(voices).last(1))==Point{7,8},
          "A10 missing composite marker axis");
    std::cout<<"A03-A04 A08-A10: relative spelling, ambiguity, common anchor, multiple axes and prime cancellation passed\n";
}
void scope() {
    auto d=make(31);
    auto &p=d.patterns[0];
    p.notes[1].duration=Beat(3);
    link(d,"a","b","9/8");
    d.markers.push_back({.id="second",.type="scale",.at=Beat(2)});
    d.intervalMappings.emplace_back();
    setupMarker(d.markers[1],d.intervalMappings[1],34,"other");
    refreshNominalLinks(d);close(cents(d,1),5.*1200/31,"A09 sustained");
    const auto before=d;
    p.notes[1].start=Beat(2);refreshNominalLinks(d,&before);
    close(cents(d,1),6.*1200/34,"G06 boundary");
    link(d,"a","b","9/8",{.binding=NominalBinding::SourceOnset});
    close(cents(d,1),5.*1200/31,"source at onset");
    link(d,"a","b","9/8",{.binding=NominalBinding::Scheme,.scheme="other"});
    close(cents(d,1),6.*1200/34,"project scheme");
    auto shared=before;
    shared.clips[0].repeat=true;
    reject([&]{refreshNominalLinks(shared);},"Shared pattern conflict");
    auto split=shared;
    split.clips[0].length=Beat(12);
    splitNominalPlacements(split,p.id);
    check(split.patterns.size()==2 && split.clips.size()==2 && split.clips[0].length==Beat(4) &&
          split.clips[1].start==Beat(4) && split.clips[1].length==Beat(8) && split.clips[1].repeat,
          "A09 repetition split lost an unchanged run");
    refreshNominalLinks(split,&before);
    close(cents(split,1),5.*1200/31,"A09 first instance");
    close(hzToCents(split.patterns[1].notes[1].pitch.hz(440),440),6.*1200/34,"A09 second instance");
    check(parseProjectData(projectData(split,false))==split,"A09 split lost references");
    auto trimmed=shared;
    trimmed.clips.front().repeatPhase=Beat(1,2);
    trimmed.clips.front().length=Beat(15,2);
    auto beforeNotes=clipNotes(trimmed.clips.front(),trimmed.patterns[0]);
    splitNominalPlacements(trimmed,p.id);
    refreshNominalLinks(trimmed);
    check(trimmed.clips.size()==2 && trimmed.clips.front().repeatPhase==Beat(1,2) &&
          trimmed.clips.back().start==Beat(7,2) && trimmed.clips.back().repeatPhase==Beat{},"A09 split lost crop");
    std::size_t pos=0;
    for(std::size_t i=0;i<trimmed.clips.size();++i)for(auto n:clipNotes(trimmed.clips[i],trimmed.patterns[i])) {
        auto &old=beforeNotes.at(pos++);
        close(trimmed.clips[i].start.value()+n.start,old.start,"A09 moving attack");
        close(trimmed.clips[i].start.value()+n.end,old.end,"A09 moving release");
    }
    check(pos==beforeNotes.size(),"A09 split lost notes");
    auto local=before.markers[0];local.id="local";local.patternId=p.id;local.channelId="piano";
    shared.markers.push_back(local);refreshNominalLinks(shared);
    shared.markers.back().mapping.set({.use=MappingUse::Inherit});
    reject([&]{refreshNominalLinks(shared);},"Shared pattern conflict");
    shared.markers.back().mapping={};reject([&]{refreshNominalLinks(shared);},"No nominal");
    auto clone=d.patterns[0];renewPatternIds(clone);d.patterns.push_back(clone);
    check(parseProjectData(projectData(d,false))==d,"A12 duplicate lost reference");
    std::cout<<"A09 A12 G06: onset, repetition, scope, shared instance conflict and clone passed\n";
}
}
int main(int argc,char **argv) {
    try {
        if(argc!=2)throw std::runtime_error("Need output directory");
        std::filesystem::create_directories(argv[1]);
        rationalSubgroups(argv[1]);snapping();cycles();referenceMappings();matchingDefaults();rankMatching();rankNMatching();exactNominalLabel();inheritedGrid();manyRankLinks();edoAndRoundTrip(argv[1]);scope();tableTests();spelling();
        return 0;
    } catch(const std::exception &e){std::cerr<<e.what()<<"\n";return 1;}
}
