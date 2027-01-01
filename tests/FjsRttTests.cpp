// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "core/Fjs.h"
#include "core/PitchLinkSnap.h"
#include "core/RttConstraints.h"
#include "core/RankMapping.h"
#include "core/IntervalMapping.h"
#include "core/NoteDuplicate.h"
#include "core/PianoNoteTools.h"
#include "core/Paths.h"
#include "project/ProjectIO.h"
#include "project/Export.h"
#include "engine/AudioEngine.h"
#include "engine/IntervalMonitor.h"
#include "instruments/sampler/SampleAsset.h"
#include "ui/RttEditor.h"
#include <chrono>
#include <fstream>
#include <iostream>
#include <nlohmann/json.hpp>

namespace {
using namespace cw;
void check(bool ok,const std::string &what) {
    if(!ok)throw std::runtime_error(what);
}
void nearValue(double a,double b,const char *label) {
    check(std::isfinite(a) && std::abs(a-b)<1.e-8,std::string(label)+": "+std::to_string(a)+" vs "+std::to_string(b));
}
void reject(auto fn,std::string_view error={}) {
    try {fn();}catch(const std::exception &e) {
        check(std::string_view(e.what()).find(error)!=error.npos,e.what());
        return;
    }
    throw std::runtime_error("Unexpected success: "+std::string(error));
}
PrimeMonzo ratio(std::string_view s) {return tuningMonzo(parseTuningRatio(s).value()).value();}
std::string label(const Pattern &p,const std::string &id) {
    FjsIndex graph(p);
    const auto *v=graph.find(id);
    return v && v->spelling?fjsText(*v->spelling):"-";
}
void standard() {
    {
        LinkSnapSettings settings;
        settings.primeEnabled=true;settings.prime="3";
        check(linkCorrectionPrimes(buildLinkSnap(settings)).empty(),"3-limit permits only the FJS base");
        settings.prime="7";
        check(linkCorrectionPrimes(buildLinkSnap(settings))==std::vector<int>{5,7},"7-limit FJS primes");
        settings.primeEnabled=false;settings.oddEnabled=true;settings.odd="9";
        check(linkCorrectionPrimes(buildLinkSnap(settings))==std::vector<int>{5,7},"9-odd-limit FJS primes");
        settings.subgroupEnabled=true;settings.subgroup="2.3.7.11";
        check(linkCorrectionPrimes(buildLinkSnap(settings))==std::vector<int>{5,7,11},"Combined active limits");
        settings.oddEnabled=false;
        check(linkCorrectionPrimes(buildLinkSnap(settings))==std::vector<int>{7,11},"Subgroup must exclude 5");
        settings.ratios=false;settings.custom="13/8, 386.314c";
        check(linkCorrectionPrimes(buildLinkSnap(settings))==std::vector<int>{7,11,13},"Explicit ratios only, never infer primes from cents");
        settings.recentEnabled=true;
        std::vector<LinkCandidate> recent(2);
        recent[0].interval.factors={{5,4},{17,5}};
        recent[1].interval.factors={{5*8209,1}};
        check(linkCorrectionPrimes(buildLinkSnap(settings),recent)==std::vector<int>{7,11,13,17},
              "Cancelled and unsupported factors must not add FJS modifiers");
        settings.off=true;
        check(linkCorrectionPrimes(buildLinkSnap(settings)).empty(),"Free pitch leaked a dormant prime list");
    }
    check(fjsComma(5)==ratio("80/81") && fjsComma(7)==ratio("63/64") && fjsComma(31)==ratio("248/243"),"Standard commas");
    {
        const auto g5=fjsIdentity({4,0,4,"5"});
        const auto e5=fjsIdentity({2,0,4,"5"});
        const auto edge=fjsInterval({},g5);
        check(fjsExpression(edge)=="3/2*80/81" && fjsExpression(fjsInterval(g5,{}))=="2/3*81/80",
              "FJS expression must follow link direction");
        check(fjsExpression(fjsInterval({},fjsIdentity({4,0,4,"","5"})))=="3/2*81/80",
              "Lower modifier must invert the comma");
        check(fjsExpression(fjsInterval({},fjsIdentity({4,0,4,"25","7"})))=="3/2*80/81*80/81*64/63",
              "Compound modifier decomposition");
        check(nominalLabel({.interval=fjsInterval(g5,e5)},false,true)=="27/32" &&
              nominalLabel({.interval=edge},false,false)=="40/27","Shared modifiers must cancel on each edge");
        check(fjsExpression(edge,true)=="↑ 3/2 × ↓ 81/80","Arrow labels lost a factor direction");
        check(fjsExpression({{{40,27}},1.25}).empty() && fjsExpression({{},386.314}).empty() &&
              fjsExpression({{{8209,8192}}}).empty(),"Do not infer a spelling for cents or unsupported primes");
    }
    check(fjsText(fjsSpelling(ratio("77/60")))=="Fb^77_5 [4]","negative fifth chain");
    check(fjsText(fjsSpelling(ratio("25/16")))=="G#^25 [4]","repeated pure major thirds");
    check(fjsText(fjsSpelling(ratio("135/64")))=="C#^5 [5]","A plus a third across C");
    check(fjsIdentity({2,0,4,"13"})==ratio("85293/65536"),"E13 is still E");
    check(fjsIdentity({3,0,4,"77","7"})==ratio("11/8"),"cancel repeated modifier");
    check(fjsIdentity({2,0,4,"5*13","7"})==fjsIdentity({2,0,4,"65","7"}),"compound modifiers");
    for(const char *bad:{"0","-5","10","3","1.2","5*","5,,7","99999999999999999999999"})
        reject([&]{fjsIdentity({0,0,4,bad,bad});});
    check(fjsInterval(ratio("3/2"),ratio("5/4")).factors.front()==TuningRatio{5,6},"directed ratio from G");
    check(fjsInterval(ratio("11/8"),ratio("5/4")).factors.front()==TuningRatio{10,11},"prime 11 needed");
    check(fjsInterval(fjsIdentity({3,0,4,"11"}),fjsIdentity({4,0,4,"11"})).factors.front()==TuningRatio{9,8},"cancel 11");
    for(int p:tuningPrimes())if(p>3) {
        auto comma=fjsComma(p);
        check(fjsIdentity(fjsSpelling(comma))==comma,"prime spelling");
    }
    for(int a=-5;a<=5;++a)for(int n=0;n<7;++n)for(int o=-1;o<=9;++o) {
        FjsName name{n,a,o,"65","7"};
        check(fjsSpelling(fjsIdentity(name))==name,"spelling round trip "+fjsText(name));
    }
    for(int edo:{12,17,31}) {
        auto m=edoMapping(edo);
        const auto sharp=mapInterval(m,fjsIdentity({3,1})),flat=mapInterval(m,fjsIdentity({4,-1}));
        check(sharp.coordinates[0]==(edo==12?6:edo==17?9:15) && flat.coordinates[0]==(edo==12?6:edo==17?8:16),"F# / Gb");
    }
}
double get(const IntervalMapping &m,std::string_view input) {return rtt::value(m,rtt::interval(m.basis,input));}
RttLock pureLock(const IntervalMapping &m,const std::string &s) {
    return {s,RttLockKind::Pure,rtt::just(m.basis,rtt::interval(m.basis,s)),{}};
}
IntervalMapping meantone(double fifth=700.) {
    auto m=rtt::pure();
    auto c=*m.constraints;
    c.locks.push_back(pureLock(m,"2/1"));
    c.commas={"81/80"};
    return rtt::solve(m,c,rtt::Adjustment{"3/2",fifth});
}
void subgroupConstraints() {
    const auto b=RationalBasis::parse("2.3.5^2.7.13/11");
    const auto retained=[](const IntervalMapping &source) {
        auto copy=rtt::adopt(source);
        validateMapping(copy);
        check(copy.subgroup==source.subgroup && copy.basis==source.basis,"RTT lost ordered basis");
        for(const auto &col:RationalBasis::parse(basisText(source))->columns)
            nearValue(mapInterval(copy,col).cents,mapInterval(source,col).cents,"RTT changed a basis tuning");
        return copy;
    };
    const auto patent=retained(subgroupEdo(17,*b));
    check(rtt::inspect(patent).rank==1 && rtt::inspect(patent).free==0,"Val constraints");
    nearValue(mapInterval(patent,ratio("25/24")).cents,1200./17,"25/24 must stay one step");
    reject([&]{rtt::coordinates(patent,"5/4");},"outside");
    check(rtt::coordinates(patent,"[-4 0 2]")==rtt::Row{-4,0,1,0,0},"Prime Monzo vs subgroup");
    retained(subgroupEdo(17,*b,"17",{},{0,0,1,0,1}));
    retained(subgroupEdo(17,*RationalBasis::parse("13/11.2.7.25.3"),{},{4,17,48,79,27}));
    const rankScale::Recipe recipe{2,1,1200.,700.,{{1200.,TuningRatio{2,1}},{700.,TuningRatio{3,2}}}};
    retained(rankScale::temperament(recipe,rankScale::Identities(2),b->primes,
        {{1,1,4,3,0},{0,1,1,0,0}},b->text));
    auto m=rtt::pureSubgroup(b->text);
    auto c=*m.constraints;
    c.watches={"25/24","[-4 0 2]"};
    c.locks={{"2/1",RttLockKind::Pure,1200.,{}},{"13/11",RttLockKind::Entered,286.125,"286.125"}};
    c.commas={"25/24"};
    m=rtt::solve(m,c,rtt::Adjustment{"3/2",698.246813579});
    nearValue(mapInterval(m,ratio("25/16")).cents,698.246813579,"Composite comma constraint");
    nearValue(mapInterval(m,ratio("13/11")).cents,286.125,"Fractional lock");
    reject([&]{rtt::rebase(m,"2.3.25.7");});
    auto next=rtt::rebase(m,"13/11.25.3.2.7");
    for(const auto &col:b->columns)nearValue(mapInterval(next,col).cents,mapInterval(m,col).cents,"reordered tuning");
    auto sub=rtt::pureSubgroup("2.3.11.13/11");
    nearValue(mapInterval(sub,ratio("13/8")).cents,1200.*std::log2(13./8),"Shared prime");
    sub=rtt::pureSubgroup("6.3.5");
    auto rules=*sub.constraints;rules.commas={"2/1"};
    reject([&]{rtt::solve(sub,rules);},"octave");
    auto nonOct=rtt::pureSubgroup("3.5.7");
    reject([&]{rtt::coordinates(nonOct,"2/1");});
    check(rtt::inspect(nonOct).free==3,"No implicit octave");
    PatternPitchGrid grid{.edo=12};
    MarkerMapping setting{.use=MappingUse::Labels,.scheme="nonOct"};
    nonOct.id="nonOct";
    reconcileSpellings(setting,grid);
    NominalCandidates candidates(grid,440.,nonOct,setting);
    const auto test=candidates.identify(0.,1200.*std::log2(5./3));
    check(!test.choices.empty() && test.choices.front().ratio==TuningRatio{5,3} &&
          candidates.identify(0.,1200.).choices.empty(),"Invented octave copies");
    auto fourth=rtt::pureSubgroup("4.3.5");
    setting.scheme=fourth.id="fourth";
    NominalCandidates limited(grid,440.,fourth,setting);
    check(!limited.identify(0.,2400.).choices.empty() && limited.identify(0.,1200.).choices.empty(),
          "4/1 was mistaken for an octave generator");
    Document d;
    auto copied=patent;copied.id="copied";
    next.id="sub";d.intervalMappings={next,nonOct,copied};
    auto data=projectData(d,false);
    check(data.at("formatVersion")==104 && parseProjectData(data)==d,"Rational constraints project round trip");
    data["intervalMappings"][0]["constraints"]["commas"][0]["coordinates"][0]=42;
    reject([&]{parseProjectData(data);});
}
void solveCases() {
    subgroupConstraints();
    auto m=rtt::pure();
    auto status=rtt::inspect(m);
    check(status.rank==3 && status.free==3,"initial freedom");
    auto c=*m.constraints;
    c.locks.push_back(pureLock(m,"2/1"));
    m=rtt::solve(m,c);status=rtt::inspect(m);
    check(status.rank==3 && status.free==2,"octave lock");
    c.commas={"[−4 4 −1]"};
    m=rtt::solve(m,c,rtt::Adjustment{"5/4",get(m,"5/4")});
    status=rtt::inspect(m);
    check(status.rank==2 && status.free==1,"temper syntonic comma");
    check(m.matrix==rtt::Matrix{{1,1,0},{0,1,4}},"meantone basis");
    nearValue(get(m,"3/2"),300.*std::log2(5.),"quarter-comma");
    m=rtt::solve(m,c,rtt::Adjustment{"3/2",rtt::parseCents("701c")});
    nearValue(get(m,"5/4"),404.,"drag fifth");
    m=rtt::solve(m,c,rtt::Adjustment{"5/4",400.});
    nearValue(get(m,"3/2"),700.,"drag third");
    check(!mapInterval(m,ratio("531441/524288")).zero(),"coincidence does not lower rank");
    nearValue(get(m,"531441/524288"),0.,"audible closure");
    c.locks.push_back(pureLock(m,"5/4"));
    m=rtt::solve(m,c);status=rtt::inspect(m);
    check(status.rank==2 && status.free==0,"third lock");
    nearValue(get(m,"3/2"),300.*std::log2(5.),"forced fifth");
    c.locks.push_back(pureLock(m,"3/2"));
    reject([&]{rtt::solve(m,c);},"21.506");
    c.locks.resize(1);
    c.commas.insert(c.commas.end(),{"80/81","6561/6400"});
    m=rtt::solve(m,c);
    check(rtt::inspect(m).redundantCommas==std::vector<bool>{false,true,true},"dependent equations");
    c.commas.erase(c.commas.begin());m=rtt::solve(m,c);
    check(rtt::inspect(m).rank==2,"remove one duplicate");
    c.commas.clear();
    auto unlocked=rtt::solve(m,c);
    nearValue(get(unlocked,"3/2"),get(m,"3/2"),"untemper preserves fifth");
    check(rtt::inspect(unlocked).free==2,"untemper");
    c.commas={"7/4"};reject([&]{rtt::solve(m,c);},"Missing prime 7");
    c.commas={"2/1"};reject([&]{rtt::solve(m,c);},"octave");
    c.commas={"81/80","531441/524288"};
    auto twelve=rtt::solve(m,c);
    check(twelve.matrix==rtt::Matrix{{12,19,28}} && rtt::inspect(twelve).free==0,"saturated rank one");
    validateMapping(twelve);
    c.commas.resize(1);
    c.locks.push_back({"81/80",RttLockKind::Entered,1.,"1c"});
    reject([&]{rtt::solve(m,c);},"nonzero");
    c.locks.resize(1);
    auto seven=rtt::pure({2,3,5,7});
    auto adjusted=rtt::solve(seven,c,rtt::Adjustment{"3/2",rtt::parseCents("18\\31")});
    nearValue(get(adjusted,"7/4"),get(seven,"7/4"),"independent seventh");
    nearValue(get(adjusted,"5/4"),12000./31.,"31-EDO tuning");
    check(rtt::inspect(adjusted).rank==3 && rtt::inspect(adjusted).free==2,"seven-limit");
    c.locks.clear();
    auto free=rtt::solve(adjusted,c,rtt::Adjustment{"3/2",get(adjusted,"3/2")+1.});
    nearValue(get(free,"2/1"),1201.6,"free octave projection");
    nearValue(get(free,"5/4")-get(adjusted,"5/4"),.8,"free third projection");
    auto imported=rtt::adopt(edoMapping(31,{2,3,5}));
    check(rtt::inspect(imported).rank==1,"real Val import retains kernel");
    nearValue(get(imported,"5/4"),12000./31.,"val transfer");
    auto old=meantone();old.constraints.reset();
    auto cloned=rtt::adopt(old);
    check(mapInterval(cloned,ratio("81/80")).zero(),"copy old kernel");
    nearValue(get(cloned,"3/2"),700.,"copy tuning");
}

void linked() {
    Document d;
    auto &p=d.patterns[0];
    for(const char *id:{"origin","pure","pyth","exact","cents","frozen"})
        p.notes.push_back(Note{.id=id,.start=Beat(int(p.notes.size())),.pitch={PitchBinding::AbsoluteHz,256.,{}}});
    p.fjs.enabled=true;
    p.fjs.primes={7,11};
    auto &mapping=d.intervalMappings.emplace_back(meantone());mapping.id="test";
    auto &marker=d.markers.emplace_back();marker.id="scale-1";marker.type="scale";marker.scaleId="tuning";
    marker.scaleGrid=PatternPitchGrid{.edo=12};
    MarkerMapping settings{.use=MappingUse::Links,.scheme=mapping.id};
    reconcileSpellings(settings,*marker.scaleGrid);marker.mapping.set(settings);
    setFjsOrigin(p,"origin",{0,0,4,"77","77"});
    setNominalLink(d,p,"origin","pure",*parseLinkInput("5/4"),{});
    setNominalLink(d,p,"origin","pyth",*parseLinkInput("81/64"),{});
    setPitchLink(p,"origin","exact",*parseLinkInput("5/4"),440.);
    setPitchLink(p,"origin","cents",{{},400.},440.);
    setNominalLink(d,p,"origin","frozen",*parseLinkInput("5/4"),
        {.binding=NominalBinding::Fixed,.scheme="frozen",.mappedCents=400.});
    check(label(p,"pure")=="E^5 [4]" && label(p,"pyth")=="E [4]" && label(p,"frozen")=="E^5 [4]" &&
        label(p,"cents")=="-" && label(p,"exact")=="E^5 [4]","same frequency different identities");
    nearValue(p.notes[1].pitch.hz(440.),p.notes[2].pitch.hz(440.),"merged frequencies");
    const auto expanded=[&](int i){return nominalLabel(p.notes[i].pitchLinks.front(),false,true);};
    check(expanded(1)=="~81/64*80/81" && expanded(2)=="~81/64" && expanded(5)=="~81/64*80/81 *",
          "Preserve distinct nominal spellings, approximation and fixed binding");
    auto edits=p;
    applyPianoNoteTool(edits,d,p.notes[1].channelId,{"pure","pyth"},PianoNoteTool::Glue,{});
    check(edits.notes==p.notes,"glue cannot discard a spelling at the same frequency");
    applyPianoNoteTool(edits,d,p.notes[1].channelId,{"pure","pyth"},PianoNoteTool::Chop,{});
    check(edits.notes.size()>p.notes.size(),"chop did not split notes");
    for(const auto &n:edits.notes)if(n.start.value()>=1. && n.start.value()<3.)
        check(label(edits,n.id)==(n.start.value()<2.?"E^5 [4]":"E [4]"),"chop merged spellings");
    auto saved=projectData(d,false);
    check(saved.at("formatVersion")==103 && parseProjectData(saved)==d,"FJS/RTT project round trip");
    auto legacy=saved;
    legacy["patterns"][0]["fjs"].erase("expandExpressions");
    check(!p.fjs.expandExpressions && parseProjectData(legacy)==d,"Expansion must default off in older projects");
    auto compact=d;
    compact.patterns[0].fjs.expandExpressions=true;
    check(fjsMetadataOnly(d,compact) && parseProjectData(projectData(compact,false))==compact,
          "The display flag must round-trip without touching notes");
    auto malformed=saved;malformed["formatVersion"]=102;
    reject([&]{parseProjectData(malformed);});
    malformed=saved;malformed["intervalMappings"][0]["matrix"][0][0]=5;
    reject([&]{parseProjectData(malformed);});
    malformed=saved;malformed["intervalMappings"][0]["constraints"]["commas"][0]["coordinates"][2]=0;
    reject([&]{parseProjectData(malformed);});
    malformed=saved;malformed["patterns"][0]["fjs"]["origins"]["origin"]["upper"]="10";
    reject([&]{parseProjectData(malformed);});
    auto next=d;
    next.intervalMappings[0]=meantone(1200.*18./31.);next.intervalMappings[0].id="test";
    NominalImpact impact;
    check(checkNominalChanges(next,d,impact),"31 tuning review");
    auto &q=next.patterns[0];
    nearValue(hzToCents(q.notes[1].pitch.hz(440.),256.),12000./31.,"changed nominal pitch");
    nearValue(q.notes[3].pitch.hz(440.),320.,"exact link");
    nearValue(q.notes[5].pitch.hz(440.),p.notes[5].pitch.hz(440.),"frozen link");
    next.intervalMappings[0]=edoMapping(34);next.intervalMappings[0].id="test";
    next.markers[0].scaleGrid->edo=34;
    reconcileSpellings(settings,*next.markers[0].scaleGrid);next.markers[0].mapping.set(settings);
    check(checkNominalChanges(next,d,impact),"34 tuning review");
    nearValue(hzToCents(q.notes[2].pitch.hz(440.),q.notes[1].pitch.hz(440.)),1200./34.,"distinct after retune");
    check(label(q,"pure")=="E^5 [4]" && label(q,"pyth")=="E [4]","retained spellings");
    History history;history.commit(d,next);
    auto restored=next;
    check(history.undo(restored) && restored==d && history.redo(restored) && restored==next,"undo identity");
    auto flat=fixedIntervalCopy(d);
    check(!hasFjs(flat.patterns[0]),"compatibility copy kept FJS");
    check(projectData(flat,false).at("formatVersion")<=100,"compatibility version");
    check(impact.pitches.size()==2,"wrong review pitch count");
    auto pitches=p.notes;
    setFjsOrigin(p,"pure",{2,0,4,"5"});
    check(label(p,"origin")=="C [4]","reroot preserving spelling");
    for(std::size_t i=0;i<p.notes.size();++i)check(p.notes[i].pitch==pitches[i].pitch,"relabel changed frequency");
}
void mergedAndAmbiguous() {
    Document d;
    auto &p=d.patterns[0];
    for(const auto id:{"root","third","fifth","next"})
        p.notes.push_back(Note{.id=id,.start=Beat(int(p.notes.size())),.pitch={PitchBinding::AbsoluteHz,256.,{}}});
    p.notes[1].pitch.value=324.;
    setPitchLink(p,"root","fifth",{{{3,2}}},440.);
    setPitchLink(p,"third","next",{{{3,2}}},440.);
    const auto hidden=d;
    setFjsOrigin(p,"root",{});
    setFjsOrigin(p,"third",{2,0,4});
    check(fjsMetadataOnly(hidden,d),"origins were treated as audio");
    auto prior=d;prior.referenceHz=441.;
    check(!fjsMetadataOnly(hidden,prior),"reference change hidden by name change");
    auto keep=p;
    setPitchLink(keep,"root","third",{{{5,4}}},440.,{true,false},{},true);
    validatePitchLinks(keep,440.);validateFjs(keep);
    nearValue(keep.notes[0].pitch.hz(440.),259.2,"target anchored ratio");
    nearValue(keep.notes[1].pitch.hz(440.),324.,"kept E");
    nearValue(keep.notes[2].pitch.hz(440.),388.8,"source branch moved");
    nearValue(keep.notes[3].pitch.hz(440.),486.,"destination branch stayed");
    check(label(keep,"root")=="C_5 [4]" && label(keep,"third")=="E [4]" &&
        keep.notes[1].pitchLinks[0].source=="root" && keep.notes[1].pitchLinks[0].endpoints.sourceTail,
        "keep target changed arrow, spelling or direction");
    auto other=p;
    setPitchLink(other,"root","third",{{{5,4}}},440.);
    validatePitchLinks(other,440.);validateFjs(other);
    nearValue(other.notes[0].pitch.hz(440.),256.,"source anchored");
    nearValue(other.notes[3].pitch.hz(440.),480.,"target branch moved");
    check(label(other,"third")=="E^5 [4]","source identity lost");
    const auto unchanged=other;
    reject([&]{setPitchLink(other,"fifth","third",{{{27,32}}},440.);});
    check(other==unchanged,"rejected cycle partially changed names");
    // Two paths to one note. A tempered comma is real identity information,
    // including when the two routes sound exactly the same today.
    for(auto &n:p.notes){n.pitchLinks.clear();n.pitchLinkAnchor=false;n.fjsOrigin={};n.pitch.value=256.;}
    auto &mapping=d.intervalMappings.emplace_back(meantone());mapping.id="test";
    auto &marker=d.markers.emplace_back();marker.id="scale-1";marker.type="scale";marker.scaleId="tuning";
    marker.scaleGrid=PatternPitchGrid{.edo=12};
    MarkerMapping settings{.use=MappingUse::Links,.scheme=mapping.id};
    reconcileSpellings(settings,*marker.scaleGrid);marker.mapping.set(settings);
    setFjsOrigin(p,"root",{});
    setNominalLink(d,p,"root","third",*parseLinkInput("5/4"),{});
    setNominalLink(d,p,"root","fifth",*parseLinkInput("9/8"),{});
    setNominalLink(d,p,"fifth","third",*parseLinkInput("9/8"),{});
    setPitchLink(p,"third","next",{{{3,2}}},440.);
    const FjsIndex aliases(p);
    check(aliases.find("third")->ambiguous() && aliases.find("next")->ambiguous() &&
          aliases.find("third")->other==FjsName{2,0,4} && !aliases.find("root")->ambiguous(),"two valid routes collapsed");
    const auto loop=d;
    setNominalLink(d,p,"fifth","third",*parseLinkInput("9/8"),{.primary=true});
    const FjsIndex chosen(p);
    check(!chosen.find("third")->ambiguous() && !chosen.find("next")->ambiguous() &&
          chosen.find("third")->spelling==FjsName{2,0,4} && chosen.find("third")->other==FjsName{2,0,4,"5"},"primary spelling propagation");
    auto bad=loop;
    bad.intervalMappings.front()=edoMapping(34);bad.intervalMappings.front().id="test";
    bad.markers.front().scaleGrid->edo=34;
    reconcileSpellings(settings,*bad.markers.front().scaleGrid);bad.markers.front().mapping.set(settings);
    NominalImpact review;
    check(!checkNominalChanges(bad,loop,review) && review.conflicts,"retuning accepted an open cycle");
    // Same name, different sound. An exact fifth and a mapped fifth are
    // 1.955 cents apart here, even though both have the same monzo.
    auto mixed=d;
    auto &q=mixed.patterns.front();
    for(auto &n:q.notes){n.pitchLinks.clear();n.pitchLinkAnchor=false;n.pitch.value=256.;}
    setPitchLink(q,"root","fifth",{{{3,2}}},440.);
    setNominalLink(mixed,q,"fifth","third",*parseLinkInput("5/6"),{});
    nearValue(q.notes[1].pitch.value,384.*std::exp2(-.25),"mixed actual");
    reject([&]{setNominalLink(mixed,q,"root","third",*parseLinkInput("5/4"),{});});
    check(label(q,"third")=="E^5 [4]","mixed name");
    setNominalLink(mixed,q,"root","next",{{{5,4}},-3.},{});
    check(label(q,"next")=="E^5 [4]","nominal residual lost spelling");
    nearValue(hzToCents(q.notes[3].pitch.value,256.),397.,"correction applied twice");
}
void interaction() {
    RttEditor editor(meantone());
    const auto old=editor.draft;
    editor.startDrag("3/2");
    for(int i=0;i<250;++i)editor.drag(700.+std::sin(i));
    editor.drag(701.);
    nearValue(editor.current("5/4"),404.,"drag did not follow");
    editor.endDrag(true);
    check(editor.draft==old && editor.undo.empty(),"cancelled drag leaked");
    editor.startDrag("5/4");editor.drag(396.);editor.drag(404.);editor.endDrag(false);
    check(editor.undo.size()==1 && editor.original==old,"one drag, one undo, original retained");
    editor.recall(false);check(editor.draft==old,"local undo");
    editor.recall(true);nearValue(editor.current("3/2"),701.,"local redo");
    auto c=*editor.draft.constraints;c.commas.clear();
    auto released=rtt::solve(editor.draft,c);
    nearValue(get(released,"5/4"),404.,"untemper changed sound");
    check(rtt::inspect(released).rank==3,"untemper did not restore rank");
    auto sub=rtt::pure({2,3,7,11});
    check(rtt::interval(sub.basis,"[-2 0 0 1]")==rtt::interval(sub.basis,"7/4"),"subgroup Monzo reindexed");
    reject([&]{rtt::interval(sub.basis,"5/4");},"5");
    auto settings=*sub.constraints;
    settings.locks.push_back({"3/2",RttLockKind::Entered,1200.*18/31.,"18\\31"});
    auto locked=rtt::solve(sub,settings);
    nearValue(get(locked,"3/2"),1200.*18/31.,"exact EDO target");
    settings.commas={"81/80"};
    reject([&]{rtt::solve(locked,settings);},"5");
    check(locked.constraints->locks[0].expression=="18\\31","invalid edit overwrote the last valid input");
}
// Reopen before changing the fifth: neither the editor's spelling cache nor
// in-memory solver state may be needed to separate a saved unison.
void retuneOnDisk(const std::filesystem::path &output) {
    Document d;
    d.bpm=84.;
    d.clips.front().length=Beat(5);
    auto &p=d.patterns.front();
    p.name="FJS + RTT";
    p.fjs.enabled=true;
    for(auto id:{"root","exact-third","mapped-third","sharp","flat"})
        p.notes.push_back(Note{.id=id,.start=Beat(int(p.notes.size())),.duration=Beat(3,4),
            .pitch={PitchBinding::AbsoluteHz,256.,{}},.velocity=.55});
    auto &m=d.intervalMappings.emplace_back(meantone());
    m.id="meantone";
    auto &marker=d.markers.emplace_back();
    marker.id="scale";marker.type="scale";marker.label="RTT";marker.scaleId="tuning";
    marker.scaleGrid=PatternPitchGrid{.edo=12};
    MarkerMapping settings{.use=MappingUse::Links,.scheme=m.id};
    reconcileSpellings(settings,*marker.scaleGrid);marker.mapping.set(settings);
    setFjsOrigin(p,"root",{});
    setPitchLink(p,"root","exact-third",{{{5,4}}},d.referenceHz);
    setNominalLink(d,p,"root","mapped-third",{{{5,4}}},{});
    setNominalLink(d,p,"root","sharp",fjsInterval({},fjsIdentity({3,1})),{});
    setNominalLink(d,p,"root","flat",fjsInterval({},fjsIdentity({4,-1})),{});
    const auto first=output/"FJS-01-700c.cwv",second=output/"FJS-02-18-of-31.cwv";
    saveProject(d,first);
    const auto saved=loadProject(first);
    const auto &prior=saved.patterns.front().notes;
    check(saved==d && prior[3].pitch==prior[4].pitch,"unison save changed the base pitch");
    auto draft=saved;
    auto &map=draft.intervalMappings.front();
    map=rtt::solve(map,*map.constraints,rtt::Adjustment{"3/2",rtt::parseCents("18\\31")});
    NominalImpact review;
    check(checkNominalChanges(draft,saved,review) && review.pitches.size()==3,"retuning a saved unison");
    saveProject(draft,second);
    const auto reopened=loadProject(second);
    const auto &after=reopened.patterns[0];
    check(reopened==draft && after.notes[1].pitch==prior[1].pitch &&
          label(after,"sharp")=="F# [4]" && label(after,"flat")=="Gb [4]","spelling or pure third lost on reload");
    constexpr int steps[]{10,15,16};
    for(std::size_t i=0;i<3;++i)
        nearValue(after.notes[i+2].pitch.hz(d.referenceHz),256.*std::exp2(steps[i]/31.),"retune after load");
}
void compareOutput(const std::filesystem::path &sine,const std::filesystem::path &output) {
    std::filesystem::create_directories(output);
    retuneOnDisk(output);
    Document d;
    d.channels.front().asset=pathToUtf8(sine);
    d.clips.front().length=Beat(4);
    auto &p=d.patterns.front();
    const double root=256.037125;
    for(auto id:{"source","third","sharp","flat"})
        p.notes.push_back(Note{.id=id,.start=Beat(int(p.notes.size())),.pitch={PitchBinding::AbsoluteHz,root,{}}});
    p.notes[1].pitchCurve={{Beat(0),0.},{Beat(1,2),-13.137},{Beat(1),0.}};
    auto &mapping=d.intervalMappings.emplace_back(meantone(1200.*18/31.));mapping.id="test";
    auto &marker=d.markers.emplace_back();marker.id="grid";marker.type="scale";marker.scaleId="tuning";
    marker.scaleGrid=PatternPitchGrid{.edo=12};
    MarkerMapping settings{.use=MappingUse::Links,.scheme=mapping.id};
    reconcileSpellings(settings,*marker.scaleGrid);marker.mapping.set(settings);
    setPitchLink(p,"source","third",{{{5,4}}},d.referenceHz);
    setNominalLink(d,p,"source","sharp",fjsInterval({},fjsIdentity({3,1})),{});
    setNominalLink(d,p,"source","flat",fjsInterval({},fjsIdentity({4,-1})),{});
    const auto plain=d;
    p.fjs.enabled=true;
    setFjsOrigin(p,"source",{});
    const auto path=output/"fjs-rtt.cwv";
    saveProject(d,path);
    const auto opened=loadProject(path);
    check(opened==d && fjsMetadataOnly(plain,opened),"disk round trip changed a pitch");
    const auto original=compilePlayback(plain,48000.),playback=compilePlayback(opened,48000.);
    check(original.events.size()==playback.events.size(),"FJS changed playback events");
    std::size_t index=0;
    const double expected[]{root,root*1.25,root*std::exp2(15./31.),root*std::exp2(16./31.)};
    for(std::size_t i=0;i<playback.events.size();++i) {
        const auto &e=playback.events[i];
        check(e.hz==original.events[i].hz,"FJS changed a frequency or a pitch curve");
        if(e.on && !e.pitch && !e.expression) {
            check(index<4,"extra playback event");
            nearValue(e.hz,expected[index++],"playback rounded a microtone");
        }
    }
    check(index==4,"missing playback event");
    const auto render=[&](const Document &score) {
        const auto stem=newId();
        const auto wav=output/(stem+".wav"),midi=output/(stem+".mid");
        exportWav(score,sine,wav,48000.,nullptr,0.);
        exportMidi(score,midi);
        auto audio=SampleAsset::load(wav);
        check(audio.frames()>=96000 && std::ranges::any_of(audio.stereo,[](float x){return std::abs(x)>.001f;}),"empty WAV");
        std::ifstream stream(midi,std::ios::binary);
        std::string bytes(std::istreambuf_iterator<char>(stream),{});
        check(bytes.starts_with("MThd"),"missing MIDI header");
        stream.close();
        std::filesystem::remove(wav);std::filesystem::remove(midi);
        return std::pair{std::move(audio.stereo),std::move(bytes)};
    };
    const auto baseline=render(plain),named=render(opened);
    check(baseline.first==named.first,"naming changed PCM samples");
    check(baseline.second==named.second,"naming changed MIDI bytes");
    std::cout<<named.first.size()/2<<" identical stereo frames, "<<named.second.size()<<" identical MIDI bytes.\n";
}
void largePattern(std::size_t count) {
    const auto start=std::chrono::steady_clock::now();
    Pattern p;
    p.fjs.enabled=true;
    p.notes.reserve(count);
    for(std::size_t i=0;i<count;++i) {
        auto &n=p.notes.emplace_back();
        n.id=std::to_string(i);
        if(!i)n.fjsOrigin.name=std::make_shared<const FjsName>();
        else {
            // Long reversible chain plus a second path to every eighth
            // member. Same frequency is deliberately not an ID.
            n.pitchLinks.push_back({std::to_string(i-1),{{i%2?TuningRatio{5,4}:TuningRatio{4,5}}}});
            if(i%8==0)n.pitchLinks.push_back({"0",{{{1,1}}}});
        }
    }
    const auto built=std::chrono::steady_clock::now();
    auto snapshot=fjsSnapshot(p);
    const auto captured=std::chrono::steady_clock::now();
    p.notes.front().fjsOrigin={}; // The worker must not observe a later edit.
    const FjsIndex names{std::span<const FjsNode>(snapshot)};
    const auto indexed=std::chrono::steady_clock::now();
    for(std::size_t i=0;i<count;++i) {
        const auto *x=names.find(p.notes[i].id);
        check(x && x->spelling && !x->ambiguous() && x->spelling->letter==(i%2?2:0),"large spelling graph");
    }
    const auto elapsed=[](auto t){return std::chrono::duration<double,std::milli>(t).count();};
    std::cout<<count<<" notes: create "<<elapsed(built-start)<<" ms, snapshot "<<elapsed(captured-built)
             <<" ms, index "<<elapsed(indexed-captured)
             <<" ms, lookup "<<elapsed(std::chrono::steady_clock::now()-indexed)<<" ms.\n";
}
void monitor() {
    IntervalMonitor audition;
    std::array<float,256> block{};
    block.fill(.125f);
    const auto dry=block;
    audition.mix(block.data(),128,48000);
    check(block==dry,"idle monitor altered playback");
    audition.play(256.,320.);
    audition.play(256.,384.);
    double energy=0.;
    for(int j=0;j<100;++j) {
        block.fill(0.f);audition.mix(block.data(),128,48000);
        for(int i=0;i<128;++i) {
            const auto sample=block[2*i];
            check(std::abs(sample)<=.125001f && block[2*i+1]==sample,"audition level or stereo");
            const auto at=(j*128+i)*2.*std::numbers::pi/48000.;
            if(j>=5)nearValue(sample,.0625*(std::sin(256.*at)+std::sin(384.*at)),"stale monitor frequency");
            energy+=sample*sample;
        }
    }
    check(energy>1.,"audition did not sound");
    audition.release();
    for(int j=0;j<9;++j) {block=dry;audition.mix(block.data(),128,48000);}
    check(block==dry,"monitor release changed transport");
    audition.play(256.,320.);
    audition.mix(block.data(),128,48000);
    audition.release();
    audition.resetForStart();
    block=dry;
    audition.mix(block.data(),128,48000);
    check(block==dry,"stale audition after a rapid stop and restart");
    // Measure the envelope on the callback clock, including a new audition
    // just before the old deadline and an unaligned final buffer.
    for(const unsigned rate:{44100u,48000u,96000u}) {
        audition.play(220.,330.);
        unsigned last=0;
        const unsigned restart=(rate*3/128)*128;
        for(unsigned n=0;n<restart+rate*5;n+=128) {
            if(n==restart)audition.play(220.,275.);
            block.fill(0.f);
            audition.mix(block.data(),128,rate);
            for(unsigned i=0;i<128;++i)if(std::abs(block[2*i])>1.e-6f)last=n+i;
            if(n>rate/10 && n<restart+4*rate)
                check(last>=n,"interval preview cut off or failed to restart");
        }
        check(last>restart+4*rate && last<restart+4*rate+rate/40,"preview release missing or too late");
    }
}
void fragments() {
    Pattern p;
    for(auto id:{"a","b","c","d"})p.notes.push_back(Note{.id=id,.start=Beat(int(p.notes.size()))});
    setPitchLink(p,"a","b",{{{5,4}}},440.);
    setPitchLink(p,"b","c",{{{4,5}}},440.);
    setPitchLink(p,"c","d",{{{3,2}}},440.);
    setFjsOrigin(p,"a",{});
    auto before=p;
    movePitchLinkedNote(p,before,"c",Beat{},std::exp2(-20./1200.),440.);
    reconcilePitchLinks(p,before,440.);
    check(FjsIndex(p).find("d")->origin=="a" && label(p,"c")=="C [4]" && !p.notes[2].fjsOrigin,
          "Residual broke a written spelling path");
    // Older files may explicitly name both ends of an offset ratio.
    p.notes[2].fjsOrigin.name=std::make_shared<const FjsName>(FjsName{1,0,4});
    validateFjs(p);
    check(label(p,"c")=="D [4]" && FjsIndex(p).find("b")->origin=="a","Independent legacy origins merged");
    p=before;
    auto duplicates=duplicateNotes(p,{"b","c","d"},"piano");
    check(duplicates.size()==3 && label(p,duplicates.at(0))=="E^5 [4]" && label(p,duplicates.at(2))=="G [4]","partial duplicate");
    p=before;
    p.notes.erase(p.notes.begin()+1);
    reconcilePitchLinks(p,before,440.);
    check(label(p,"c")=="C [4]" && label(p,"d")=="G [4]","bridge exact unison");
    validateFjs(p);
    p=before;
    removePitchLink(p,"b","c");
    reconcilePitchLinks(p,before,440.);
    check(label(p,"c")=="C [4]" && label(p,"d")=="G [4]","split");
    p=before;
    p.notes.erase(p.notes.begin());
    reconcilePitchLinks(p,before,440.);
    check(label(p,"b")=="E^5 [4]" && label(p,"d")=="G [4]","origin loss while FJS disabled");
    std::ranges::reverse(p.notes);
    selectPitchLinkAnchors(p);
    check(label(p,"d")=="G [4]","reorder");
}
}
int main(int argc,char **argv) {
    try {
        standard();solveCases();linked();fragments();mergedAndAmbiguous();interaction();monitor();
        if(argc==3)compareOutput(argv[1],argv[2]);
        largePattern(10000);
        if(argc==2 && std::string_view(argv[1])=="--large")largePattern(100000);
    }
    catch(const std::exception &e){std::cerr<<e.what()<<'\n';return 1;}
    std::cout<<"Standard FJS, exact and nominal identities, RTT constraints and project data passed.\n";
}
