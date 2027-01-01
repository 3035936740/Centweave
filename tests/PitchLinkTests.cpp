// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "core/NotePaste.h"
#include "core/NoteDuplicate.h"
#include "core/PatternClone.h"
#include "core/Paths.h"
#include "core/PitchLinkSnap.h"
#include "engine/AudioEngine.h"
#include "instruments/sampler/SampleAsset.h"
#include "project/ProjectIO.h"
#include <chrono>
#include <iostream>
#include <fstream>
#include <nlohmann/json.hpp>

using namespace cw;
namespace {
constexpr double reference=440.;
void require(bool value,const char *message) {
    if(!value)throw std::runtime_error(message);
}
Note note(std::string id,double frequency,Beat start={}) {
    return Note{.id=std::move(id),.start=start,.pitch={PitchBinding::AbsoluteHz,frequency,{}}};
}
void frequency(const Note &n,double expected) {
    require(std::abs(n.pitch.hz(reference)-expected)<1e-9,"Unexpected resolved frequency");
}
void link(Pattern &p,std::string_view source,std::string_view target,std::uint64_t n,std::uint64_t d) {
    setPitchLink(p,source,target,{{{n,d}},0.},reference);
}
void cents(Pattern &p,std::string_view source,std::string_view target,double amount) {
    setPitchLink(p,source,target,{{},amount},reference);
}
void snapOptions(const std::filesystem::path &output) {
    for(auto text:{"100","100c","100cent","100cents","+100¢"})
        require(parseLinkInput(text)==PitchLinkInterval{{},100.},"Cent unit parsing failed");
    require(parseLinkInput("3")==PitchLinkInterval{{},3.} &&
            parseLinkInput("23.46c")==PitchLinkInterval{{},23.46} &&
            parseLinkInput("-23.46")==PitchLinkInterval{{},-23.46},"Implicit cents or decimal parsing failed");
    for(auto text:{"-1, 1, 0","-1 1 0","[-1 1 0⟩","[-1 1>","[−1，+1，0]","  -1,1  0  "})
        require(parseMonzoRatio(text)==TuningRatio{3,2} && parseLinkInput(text)==parseLinkInput("3/2"),
                "Monzo failed to produce an exact fifth");
    require(parseMonzoRatio("1")==TuningRatio{2,1} && parseLinkInput("1")==PitchLinkInterval{{},1.} &&
            parseMonzoRatio("0,0,0")==TuningRatio{1,1} && parseMonzoRatio("1 -1 0")==TuningRatio{2,3} &&
            parseMonzoRatio("-2,0,0,1")==TuningRatio{7,4} && parseMonzoRatio("-4,4,-1")==TuningRatio{81,80} &&
            monzoInput({6,5})=="1, 1, -1" && monzoInput({3,2})=="-1, 1, 0" &&
            parseMonzoRatio(monzoInput({37,32}))==TuningRatio{37,32},
            "Monzo direction, prime positions or round trip failed");
    for(auto text:{"","  ","[]","-1,,1","-1, ,1",",1","-1,1,","[1 2","1 2>","-1.0,1","1,-",
                   "+-1,1","1-1","1/2,1","1,2c","1,1e3","64,0","62,2","-99999999999999,1"})
        require(!parseMonzoRatio(text),"Invalid or overflowing Monzo accepted");
    for(auto text:{"","0/1","-2/3","1/-1","0/0","1/0","1.5/2","NaN","inf","Infinity","1e999",
                   "1e9cent","1/2/3","18446744073709551616/1","--1","12Hz"})
        require(!parseLinkInput(text),"Unsafe interval accepted");
    for(auto text:{"3/2*81/80"," 3/2 × 81/80 ","3/2＊9/8*9/10","1.5*1.0125"})
        require(parseLinkInput(text)==parseLinkInput("243/160"),"Pitch-link product was not reduced exactly");
    require(parsePitchLinkRatio("3/2*81/80",true)==TuningRatio{160,243} &&
            parseLinkInput("2/3*3/2")==parseLinkInput("1/1") &&
            parseLinkInput("18446744073709551615/1*2/1*1/18446744073709551615")==parseLinkInput("2/1"),
            "Product direction, unison or late cancellation failed");
    for(auto text:{"*3/2","3/2*","3/2**81/80","3/2*0/1","3/2*1/0","3/2*1/2/3","3/2*10c",
                   "18446744073709551615/1*2/1"})
        require(!parsePitchLinkRatio(text,false),"Invalid or oversized product accepted");
    const auto down=parseLinkInput("4/5").value();
    require(directedLink(down,true)==down && directedLink(down,false)==parseLinkInput("5/4") &&
            directedLink({{},-12.},false).cents==12.,"Direction applied twice");
    const PitchLinkInterval product{{{5,4},{81,80}},-1.54};
    require(directedLink(directedLink(product,true),false)==product,"Complex interval lost its factors");
    require(parseLinkInput("9007199254740993/9007199254740992")->factors.front().numerator==9007199254740993ULL,
            "Large integer ratio went through floating point");
    auto past=[](double cents){return 440.*std::exp2(cents/1200.);};
    auto cache=buildLinkSnap({});
    for(auto text:{"81/80","64/63","225/224","126/125","128/125","9/4","27/8","19/11","3/1","2/1","1/2"}){
        auto exact=parseLinkInput(text).value();
        require(snapLink(cache,440.,pitchLinkedFrequency(440.,exact),nullptr,false).interval==exact,
                "Missing exact compound ratio or comma");
    }
    LinkSnapSettings s;
    s.only=true;
    s.custom="5/4，4/5, 100cent,19/11,23.46c,10/8";
    cache=buildLinkSnap(s);
    require(cache.choices.size()==5 && snapLink(cache,440,352,nullptr,false).interval==down &&
            snapLink(cache,440,past(25),nullptr,false).interval.cents==23.46,"Directed custom-only or deduplication failed");
    std::filesystem::create_directories(output);
    const auto file=output/"pitch-snap.json";
    saveLinkSnap(file,s);
    require(loadLinkSnap(file).settings==s,"Snap preset failed to round trip");
    {
        std::ofstream invalid(file);
        invalid<<R"({"centweaveLinkSnap":99,"settings":{}})";
    }
    try{loadLinkSnap(file);throw std::runtime_error("Invalid preset version accepted");}
    catch(const std::invalid_argument &){}
    require(cache.settings==s,"Rejected preset changed active settings");
    s.only=false;
    require(buildLinkSnap(s).choices.size()>5,"Custom append dropped defaults");
    s={};
    s.ratios=false;s.subgroupEnabled=true;s.subgroup="2.5";s.minExponent="-2";s.maxExponent="2";s.height="5";
    cache=buildLinkSnap(s);
    require(snapLink(cache,440,550,nullptr,false).interval==parseLinkInput("5/4"),"Missing subgroup member");
    for(auto &v:cache.choices) {
        const auto r=v.interval.factors.front();
        require(tenneyHeight(r)<=5 && r.numerator%3 && r.denominator%3 && r.numerator%8 && r.denominator%8,
                "Prime basis, Monzo or complexity bound ignored");
    }
    s.subgroupEnabled=false;s.primeEnabled=true;s.prime="53";s.height="100";s.maxExponent="50";
    try{buildLinkSnap(s);throw std::runtime_error("Unbounded generation accepted");}
    catch(const std::invalid_argument &){}
    s.primeEnabled=false;s.subgroupEnabled=true;s.subgroup="2.4";
    try{buildLinkSnap(s);throw std::runtime_error("Composite subgroup basis accepted");}
    catch(const std::invalid_argument &){}
    s={};
    s.ratios=false;s.cents=true;s.step="23.46c";s.distance="10";s.hysteresis="6";
    cache=buildLinkSnap(s);
    require(snapLink(cache,440,past(-48),nullptr,false).interval.cents==-46.92 &&
            !snapLink(cache,440,past(11),nullptr,false).snapped,"Relative cent grid or radius failed");
    s.step="0";
    try{buildLinkSnap(s);throw std::runtime_error("Zero snap step accepted");}
    catch(const std::invalid_argument &){}
    s.step="23.46c";
    s.distance="0";
    cache=buildLinkSnap(s);
    const PitchLinkInterval prior{{},0};
    require(snapLink(cache,440,past(13),nullptr,false,&prior).interval.cents==0 &&
            snapLink(cache,440,past(16),nullptr,false,&prior).interval.cents==23.46,"Switch hysteresis failed");
    require(!snapLink(cache,440,past(23),nullptr,true).snapped,"Alt bypass failed");
    s.off=true;
    auto free=snapLink(buildLinkSnap(s),440,past(23),nullptr,false);
    require(!free.snapped && std::abs(free.interval.cents-23.)<1e-8,"Off quantized the pitch");

    s={};s.ratios=false;s.markers=true;
    cache=buildLinkSnap(s);
    auto missing=snapLink(cache,440,550,nullptr,false);
    require(!missing.snapped && missing.missingMarker,"No marker was silently substituted");
    Document doc;
    doc.referenceHz=440.;
    PatternPitchGrid grid;
    grid.scale.rootCents=0.;
    grid.edo=24;
    LinkMarkerGrid edo(doc,grid);
    require(std::abs(snapLink(cache,440,past(54),&edo,false).interval.cents-50.)<1e-8,"24-EDO marker missed");
    grid.scale.mode="just";grid.scale.intervals={"5/4","3/1"};
    LinkMarkerGrid tritave(doc,grid);
    require(snapLink(cache,550,1321,&tritave,false).interval==parseLinkInput("12/5"),"Tritave lost exact ratio");
    // An off-grid leg can inherit exact provenance from the reference, never
    // from a merely close cent value or a mixed link containing pitch offsets.
    const auto offset=440.*81/64;
    const auto measured=edo.nearest(offset,880.);
    require(measured.interval.factors.empty(),"Off-grid pitch invented a marker ratio");
    PitchLinkPath back{*parseLinkInput("64/81")};
    require(edo.viaReference(offset,measured.interval,back)==parseLinkInput("128/81"),
            "Exact reference -> marker leg was lost");
    back.includesCents=true;
    require(edo.viaReference(offset,measured.interval,back)==measured.interval,
            "Measured path inferred by ear");
    back.includesCents=false;
    require(edo.viaReference(offset+.01,measured.interval,back)==measured.interval,
            "Stale marker target snapped to a different pitch");
    for(auto kind:{ScaleStructure::Aperiodic,ScaleStructure::Finite}){
        grid.scale.structure=kind;grid.scale.pitchIds={1,2,3};
        LinkMarkerGrid finite(doc,grid);
        require(snapLink(cache,440,4000,&finite,false).interval==parseLinkInput("3/1"),
                "Nonperiodic pitch set wrapped around");
    }
    s.ratios=true;s.cents=true;
    require(snapLink(buildLinkSnap(s),440,880,&edo,false).interval==parseLinkInput("2/1"),
            "Coincident marker, cents and ratio did not retain exact identity");
}
void generatedSpace(const std::filesystem::path &output) {
    const auto has=[](const auto &items,TuningRatio r,unsigned sources,unsigned folded=0) {
        return std::ranges::count_if(items,[&](const auto &c) {
            return c.interval.factors.size()==1 && c.interval.factors.front()==r && c.interval.cents==0 &&
                   (c.sources & sources)==sources && (c.foldedSources & folded)==folded;
        })==1;
    };
    const auto invalid=[](const LinkSnapSettings &s) {
        try{buildLinkSnap(s);throw std::runtime_error("Invalid generator settings accepted");}
        catch(const std::invalid_argument &){}
    };
    LinkSnapSettings s;
    s.ratios=false;
    s.primeEnabled=true;
    for(auto prime:{3,5,7,11,13,17,19,23}){
        s.prime=std::to_string(prime);
        const auto cache=buildLinkSnap(s);
        require(has(cache.choices,{std::uint64_t(prime),1},LinkPrime),"Missing prime");
        for(auto &item:cache.choices)
            require(tuningRatioLimit(item.interval.factors.front())<=prime,"Prime outside the limit");
    }
    s.prime="8191";s.height="14";s.denominator="1";
    require(has(buildLinkSnap(s).choices,{8191,1},LinkPrime),"High prime excluded by unnecessary search");
    s.height="12";s.denominator.clear();
    s.prime="9";invalid(s);
    s.prime="5";s.minExponent="-1";s.maxExponent="+2";
    require(buildLinkSnap(s).choices.size()==64,"Incomplete asymmetric 5-limit lattice");
    s.minExponent="-12";s.maxExponent="12";
    s.primeEnabled=false;s.oddEnabled=true;s.odd="5";s.reduction="octave";
    auto cache=buildLinkSnap(s);
    require(cache.choices.size()==7 && has(cache.choices,{6,5},LinkOdd),"Wrong 5-odd-limit diamond");
    s.odd="9";cache=buildLinkSnap(s);
    require(has(cache.choices,{9,8},LinkOdd) && has(cache.choices,{14,9},LinkOdd) &&
            !has(cache.choices,{16,15},LinkOdd) && !has(cache.choices,{11,9},LinkOdd),"Odd parts were not tested");
    s.odd="8";invalid(s);s.odd="9";
    s.oddEnabled=false;s.subgroupEnabled=true;s.subgroup="2.3.7";s.reduction="none";
    cache=buildLinkSnap(s);
    require(has(cache.choices,{7,6},LinkSubgroup) && !has(cache.choices,{5,4},LinkSubgroup),"Noncontinuous basis ignored");
    s.subgroup="2.3.5^2.7.26/22";
    cache=buildLinkSnap(s);
    require(cache.settings.subgroup=="2.3.25.7.13/11" && has(cache.choices,{25,24},LinkSubgroup) &&
            has(cache.choices,{13,11},LinkSubgroup) && !has(cache.choices,{5,4},LinkSubgroup) &&
            !has(cache.choices,{11,8},LinkSubgroup) && !has(cache.choices,{13,8},LinkSubgroup),
            "Rational subgroup split its columns or filtered the numerator separately");
    s.subgroup="2;3，5^2.7.26/22";
    saveLinkSnap(output/"subgroup.json",s);
    require(loadLinkSnap(output/"subgroup.json").settings==cache.settings,"Subgroup preset round trip");
    s.subgroup="2.3.5.25";invalid(s);
    require(has(cache.choices,{13,11},LinkSubgroup),"Invalid subgroup replaced the active snapshot");
    s.subgroup="2.3.7";
    s.subgroupEnabled=false;s.powersEnabled=true;s.height="32";
    cache=buildLinkSnap(s);
    require(cache.choices.size()==25 && has(cache.choices,{531441,4096},LinkPowers) &&
            has(cache.choices,{4096,531441},LinkPowers) && has(cache.choices,{1,1},LinkPowers),"Missing fifth powers");
    s.generators={{"3/2","-2","+2","2"},{"5/4","0","2","1"},{"7/6","-1","1","2"}};
    cache=buildLinkSnap(s);
    require(cache.choices.size()==18 && has(cache.choices,{105,32},LinkPowers) &&
            !has(cache.choices,{3,2},LinkPowers),"Independent axis ranges/strides lost");
    require(linkMonzoText({3,2})=="[-1 1>" && linkMonzoText({5,4})=="[-2 0 1>","Incorrect preview monzo");
    const auto file=output/"generators.json";
    saveLinkSnap(file,s);
    require(loadLinkSnap(file).settings==s,"Power axes changed on disk");
    s.generators.front().step="0";invalid(s);
    s.generators={{"3/2","-128","128","1"},{"5/4","-128","128","1"}};
    invalid(s);
    s.generators={{"3/2","-2","2","1"}};
    s.minExponent="-1";s.maxExponent="1";
    require(buildLinkSnap(s).choices.size()==3,"Monzo bounds did not filter power products");
    s.minExponent="-12";s.maxExponent="12";
    s.generators={{"3/2","100","100","1"},{"2/3","100","100","1"}};
    require(has(buildLinkSnap(s).choices,{1,1},LinkPowers),"Intermediate power overflow before cancellation");
    s.generators={{"3/2","-3","3","1"}};
    s.numerator="4";s.denominator="4";
    require(buildLinkSnap(s).choices.size()==3,"Numerator/denominator bounds ignored");
    s.numerator.clear();s.denominator.clear();s.height="4";
    require(buildLinkSnap(s).choices.size()==3,"Tenney height ignored");
    s.height="32";s.range="700c";
    require(buildLinkSnap(s).choices.size()==1,"Interval range ignored");
    s.range.clear();s.reduction="octave";
    cache=buildLinkSnap(s);
    require(has(cache.choices,{9,8},LinkPowers,LinkPowers) && !has(cache.choices,{9,4},LinkPowers),
            "Octave folding lost the exact power");
    s.keepOriginal=true;
    require(has(buildLinkSnap(s).choices,{9,4},LinkPowers),"Original compound ratio missing");
    s.keepOriginal=false;s.reduction="period";
    cache=buildLinkSnap(s);
    TuningScale scale;
    scale.equalPeriod="3/1";
    selectLinkPeriod(cache,scale);
    require(has(cache.choices,{9,4},LinkPowers) && has(cache.choices,{2,1},LinkPowers,LinkPowers) &&
            snapLink(cache,440.,990.,nullptr,false).interval==parseLinkInput("9/4"),"Current period treated as octave");
    scale.equalPeriod="700.0";
    selectLinkPeriod(cache,scale);
    require(std::ranges::any_of(cache.choices,[](auto &c){return c.interval.cents==-700 && c.cents<2.;}),
            "Cent period lost the exact source ratio and offset");
    scale.structure=ScaleStructure::Finite;
    selectLinkPeriod(cache,scale);
    require(cache.missingPeriod && cache.choices.empty(),"Invented a period for a finite grid");
    s.reduction="none";s.primeEnabled=s.oddEnabled=s.subgroupEnabled=s.ratios=true;
    s.custom="6/4, 3/2";s.cents=s.markers=true;s.step="50";
    cache=buildLinkSnap(s);
    constexpr unsigned all=LinkPrime|LinkOdd|LinkSubgroup|LinkPowers|LinkPreset|LinkCustom;
    require(has(cache.choices,{3,2},all),"Exact deduplication lost origins");
    Document doc;
    PatternPitchGrid grid;grid.scale.rootCents=0;
    LinkMarkerGrid marker(doc,grid);
    auto preview=linkPreview(cache,440.,&marker);
    require(has(preview,{2,1},LinkCentGrid|LinkScaleMarker|LinkPreset|LinkPrime),"Grid provenance missing in preview");
    require((snapLink(cache,440.,880.,&marker,false).sources & (LinkCentGrid|LinkScaleMarker|LinkPreset))==
            (LinkCentGrid|LinkScaleMarker|LinkPreset),"Grid provenance missing on drop");
    require(std::ranges::count_if(preview,[](const auto &v){return std::abs(v.cents-100.)<1e-8;})==1,
            "An EDO row and a coincident cent step should share one preview entry");
    LinkSnapSettings history;
    history.recentEnabled=true;
    history.ratios=false;
    const auto recentCache=buildLinkSnap(history);
    const std::array<LinkCandidate,1> recent{{{1200.*std::log2(7./5.),*parseLinkInput("7/5"),LinkRecent}}};
    require(has(linkPreview(recentCache,440.,nullptr,recent),{7,5},LinkRecent) &&
            snapLink(recentCache,440.,600.,nullptr,false,nullptr,recent).interval==parseLinkInput("7/5"),
            "Recent source preview and snap did not agree");
    s.only=true;s.custom="1/1, 9007199254740993/9007199254740992";
    require(buildLinkSnap(s).choices.size()==2,"Close but unequal rationals were merged");
    {
        std::ofstream legacy(file);
        legacy<<R"({"centweaveLinkSnap":1,"settings":{"prompt":true,"off":false,"ratios":true,"cents":false,)"
              <<R"("markers":false,"only":false,"generate":true,"custom":"","step":"50","distance":"0",)"
              <<R"("hysteresis":"0","prime":"5","subgroup":"2.5","exponent":"3","height":"12"}})";
    }
    auto migrated=loadLinkSnap(file);
    require(!migrated.settings.ratios && migrated.settings.subgroupEnabled && migrated.settings.minExponent=="-3" &&
            has(migrated.choices,{5,4},LinkSubgroup) && !has(migrated.choices,{3,2},LinkSubgroup),"v1 snap migration failed");
}
void commaCompensation(const std::filesystem::path &output) {
    const auto ratio=[](std::string_view text){return parseLinkInput(text).value();};
    LinkSnapSettings settings;
    settings.ratios=false;
    settings.markers=true;
    settings.custom="5/4";
    const auto off=buildLinkSnap(settings);
    const auto third=ratio("5/4"),ditone=ratio("81/64");
    const PitchLinkPath path{ditone};
    require(!settings.offerComma && !settings.highlightComma &&
            linkCompensations(off,third,&path,nullptr,nullptr).choices.empty(),"Comma offers must be opt-in");
    settings.offerComma=true;
    settings.highlightComma=true;
    const auto cache=buildLinkSnap(settings);
    const auto none=[&](const LinkSnapCache &s,const PitchLinkPath *p,bool bypass=false){
        return linkCompensations(s,third,p,nullptr,nullptr,bypass).choices.empty();
    };
    const PitchLinkPath equal{third};
    require(none(cache,nullptr) && none(cache,&path,true) && none(cache,&equal),
            "A missing goal, Alt, or a unison residual produced a correction");
    const auto before=linkPreview(off,440.,nullptr);
    const auto check=[&](const char *start,const char *goal,const char *delta) {
        const auto original=ratio(start),expected=ratio(goal);
        const PitchLinkPath constraint{expected};
        const auto result=linkCompensations(cache,original,&constraint,nullptr,nullptr);
        require(result.conflict && result.choices.size()==1,"Missing exact alternate path");
        const auto &choice=result.choices.front();
        require(choice.correction==ratio(delta) && choice.result==expected &&
                choice.residual==ratio("1/1") && !choice.measured &&
                choice.sources==LinkExistingPath && choice.outsideSpace &&
                choice.product.factors.size()==2 && choice.product.factors.front()==original.factors.front() &&
                reducedLink(choice.product)==expected,"Wrong correction or lost exact product");
        return choice.cents;
    };
    require(std::abs(check("5/4","81/64","81/80")-21.5062895967)<1e-8 &&
            std::abs(check("81/64","5/4","80/81")+21.5062895967)<1e-8,"Wrong comma direction");
    check("9/8","10/9","80/81");
    check("5/4","32/25","128/125");
    check("7/6","75/64","225/224");
    check("1/1","1025/1024","1025/1024");
    check("5/4","162/125","648/625");
    check("3/1","243/80","81/80");
    {
        LinkCompensationQuery q{ratio("3/4")};
        q.returnToken="2/1";q.returnCents=1200.;q.returnRadius=50.;
        PitchLinkPath back{ratio("65536/177147")};
        const auto result=q.calculate(nullptr,&back);
        require(!result.conflict && result.choices.size()==1 &&
                result.choices.front().correction==ratio("524288/531441") &&
                result.choices.front().result==ratio("131072/177147"),"Open fifth chain return");
        q.maximum=20;
        require(q.calculate(nullptr,&back).choices.empty(),"Open chain ignored maximum");
        q.maximum=0;q.returnToken="3/1";q.returnCents=1200.*std::log2(3.);
        require(q.calculate(nullptr,&back).choices.empty(),"Forced octave on tritave");
        back.interval=ratio("1/4");q.candidate=ratio("81/107");
        require(q.calculate(nullptr,&back).choices.at(0).result==ratio("3/4"),"Tritave return");
    }
    // A single small step is valid music. Do not carry it onto subsequent
    // notes as a drift unless the actual chain left the reference degree.
    {
        Pattern p;
        p.notes={Note{.id="ref"},Note{.id="step",.start=1}};
        setPitchLink(p,"ref","step",ratio("81/80"),440.);
        const PitchLinkSnapshot score(p);
        const PitchLinkPaths paths(score,1,440.);
        LinkCompensationQuery q{ratio("3/2")};
        q.returnToken="2/1";q.returnCents=1200.;q.returnRadius=50.;
        require(q.continuePath(paths,score,440.).choices.empty(),"Authored microstep was carried as drift");
        q.candidate=ratio("1/1");
        require(q.continuePath(paths,score,440.).choices.empty(),"No departure before alleged return");
        q.expected=ratio("80/81");
        require(q.continuePath(paths,score,440.).choices.size()==1,"Explicit goal overridden by return heuristic");
    }
    // Arriving back exactly and *then* writing an adjacent microstep
    // should not erase the distinction between the two degrees.
    {
        Pattern p;
        p.notes={Note{.id="ref"},Note{.id="away",.start=1},
                 Note{.id="here",.start=2},Note{.id="shade",.start=3}};
        setPitchLink(p,"ref","away",ratio("3/2"),440.);
        setPitchLink(p,"away","here",ratio("4/3"),440.);
        setPitchLink(p,"here","shade",ratio("81/80"),440.);
        const PitchLinkSnapshot score(p);
        LinkCompensationQuery q{ratio("81/80")};
        q.returnToken="2/1";q.returnCents=1200.;q.returnRadius=50.;
        require(q.continuePath(PitchLinkPaths(score,2,440.),score,440.).choices.empty(),
                "Intentional comma after an exact return was classified as drift");
        q.candidate=ratio("3/2");
        require(q.continuePath(PitchLinkPaths(score,3,440.),score,440.).choices.empty(),
                "Intentional comma after an exact return leaked to another degree");
        setPitchLink(p,"away","here",ratio("27/20"),440.);
        setPitchLink(p,"here","shade",ratio("1/1"),440.);
        const PitchLinkSnapshot replay(p);
        const auto offers=q.continuePath(PitchLinkPaths(replay,3,440.),replay,440.);
        require(offers.choices.size()==1 && offers.choices.front().correction==ratio("80/81"),
                "Reiterating a return lost its original path");
    }
    // A return left at 9/8 * 9/5 can be corrected on a later leg. Walking
    // a stored inverse edge must not cause the product to be corrected twice.
    {
        Pattern p;
        p.notes={Note{.id="origin"},Note{.id="high",.start=1},
                 Note{.id="return",.start=2},Note{.id="next",.start=3}};
        setPitchLink(p,"origin","high",ratio("9/8"),440.);
        setPitchLink(p,"high","return",ratio("9/5"),440.);
        LinkCompensationQuery q{ratio("5/4")};
        q.returnToken="2/1";q.returnCents=1200.;q.returnRadius=50.;
        const auto carry=[&] {
            const PitchLinkSnapshot score(p);
            return q.continuePath(PitchLinkPaths(score,3,440.),score,440.);
        };
        setPitchLink(p,"return","next",ratio("3/2"),440.);
        const auto offered=carry();
        require(offered.choices.size()==1 && offered.choices.front().sources==LinkEarlierReturn &&
                offered.choices.front().correction==ratio("80/81"),"Lost earlier return");
        setPitchLink(p,"return","next",PitchLinkInterval{{{3,2},{80,81}}},440.);
        require(carry().choices.empty(),"Repeated correction on forward path");
        p.notes[3].pitchLinks.clear();
        p.notes[2].pitchLinks.push_back({"next",PitchLinkInterval{{{2,3},{81,80}}}});
        require(carry().choices.empty(),"Repeated correction on reverse path");
    }
    // Fractions stay comparable far below a cent. Names never supply goals.
    check("11/10","10/9","100/99");
    // Xen Wiki /w/561/560 and /w/273/272. Equal ratios from different
    // harmonic paths must retain one identity, in both directions.
    check("20/17","33/28","561/560");
    check("33/28","20/17","560/561");
    check("16/13","21/17","273/272");
    check("17/14","39/32","273/272");
    require(commaName(ratio("560/561"))=="monardisma" && commaName(ratio("273/272"))=="tannisma" &&
            commaName(ratio("27300001/27200000")).empty(),"Nearby frequency inherited a name");
    const PitchLinkInterval mixture{{{81,80},{225,224}}};
    require(pitchLinkClosure({mixture},ratio("3645/3584")).consistent &&
            commaName(mixture)=="schismean comma","Mixed comma product not identified");
    const PitchLinkInterval neutral{{{128,125},{81,80},{125,128},{80,81}}};
    require(pitchLinkClosure({neutral},ratio("1/1")).consistent && commaName(neutral).empty(),
            "Cancelled factors reported as a new comma");
    check("81/80","531441/524288","32805/32768");
    check("1/1","2401/2400","2401/2400");
    check("1/1","4375/4374","4375/4374");
    check("1/1","4096/4095","4096/4095");
    // Comparing the two paths matters more than the rounded cent value:
    // 4096/4095 = (64/63) / (65/64), 256/253 = 2^8 / (11 * 23).
    check("65/64","64/63","4096/4095");
    check("1/1","389/385","389/385");
    const PitchLinkInterval twethuluma{{{256,11},{1,23}}};
    require(commaName(ratio("4095/4096"))=="minisma" &&
            commaName(twethuluma)=="twethuluma" && commaName(ratio("253/256"))=="twethuluma" &&
            std::abs(pitchLinkCents(twethuluma)-20.407710366828)<1.e-9 &&
            commaName(ratio("389/385"))=="Rebbe comma" &&
            std::abs(pitchLinkCents(ratio("389/385"))-17.894051284714)<1.e-9 &&
            commaName({{},17.8794}).empty(),"Misidentified a small comma by its rounded size");
    check("1/1","6115295232/6103515625","6115295232/6103515625");
    require(commaName(ratio("32768/32805"))=="schisma" && commaName(ratio("4375/4374"))=="ragisma" &&
            commaName(ratio("32769/32768")).empty() && commaName({{},1.9537}).empty(),"Comma name guessed by distance");
    {
        LinkCompensationQuery q{ratio("3/4")};
        q.returnToken="2/1";q.returnCents=1200.;q.returnRadius=50.;
        PitchLinkPath measured{ratio("65536/177147"),true};
        require(q.calculate(nullptr,&measured).choices.empty(),"Mixed chain identified from centroid");
        measured.includesCents=false;q.candidate={{},pitchLinkCents(q.candidate)};
        require(q.calculate(nullptr,&measured).choices.empty(),"Guessed a comma at a free pitch");
        q.candidate=ratio("3/4");q.returnToken="1200.001";q.returnCents=1200.001;
        require(q.calculate(nullptr,&measured).choices.empty(),"Inexact period identified as an exact return");
        // Fifty-three fifths / 31 octaves, expressed at the last bounded step.
        q.returnToken="2/1";q.returnCents=1200.;q.candidate=ratio("3/2");
        measured.interval.factors.assign(52,{2,3});
        measured.interval.factors.insert(measured.interval.factors.end(),30,{2,1});
        const auto mercator=q.calculate(nullptr,&measured).choices.at(0);
        require(mercator.name=="Mercator's comma" && std::abs(mercator.cents+3.61505)<.0001 &&
                mercator.residual==ratio("1/1"),"53-fifth chain lost its exact comma");
        PitchLinkInterval wide;
        wide.factors.insert(wide.factors.end(),485,{2,1});
        wide.factors.insert(wide.factors.end(),306,{1,3});
        const auto closure=pitchLinkClosure({wide},ratio("1/1"));
        require(!closure.consistent && !closure.measured && commaName(closure.residual)=="Qian's small comma",
                "Wide 3-limit product lost");
    }
    check("1/1","9007199254740993/9007199254740992","9007199254740993/9007199254740992");
    require(pitchLinkCents(ratio("9007199254740993/9007199254740992"))>0 &&
            pitchLinkCents(ratio("18446744073709551614/18446744073709551615"))<0,
            "A near-unison numerator lost its direction in floating point");
    // Additional numerical entries in Xen Wiki /w/Category:Small_commas.
    // A factor becomes a correction only in the presence of an actual goal.
    for(const char *text:{"128/127","1815/1792","189/187","1890/1859","2023/2000","28672/28561",
                          "294/289","33698267/33554432","4107/4096","4125/4096","6240321451/6220800000","9625/9477"}) {
        const auto factor=ratio(text);
        require(LinkCompensationQuery{factor}.calculate(nullptr).choices.empty(),"False positive without a goal");
        auto combined=third;
        combined.factors.push_back(factor.factors.front());
        const PitchLinkPath destination{combined};
        LinkCompensationQuery query{third};
        query.expected=combined;
        query.marker=combined;
        const auto merged=query.calculate(&destination);
        require(merged.choices.size()==1 &&
                merged.choices.front().sources==(LinkExistingPath|LinkExpectedRatio|LinkScaleMarker) &&
                merged.choices.front().correction==factor,"Small residual or corroborating evidence lost");
        query.maximum=std::abs(pitchLinkCents(factor))*.5;
        const auto limited=query.calculate(&destination);
        require(limited.conflict && limited.choices.empty(),"Limit bypassed a conflicting path");
    }
    // https://en.xen.wiki/w/Small_comma and /w/Unnoticeable_comma.
    // The size label is independent of the exact mathematical identity.
    require(std::string_view(commaSizeLabel(3.5,false))=="Unnoticeable comma" &&
            std::string_view(commaSizeLabel(-3.5001,false))=="Small comma" &&
            std::string_view(commaSizeLabel(30.,false))=="Small comma" &&
            std::string_view(commaSizeLabel(31.,false))=="Interval correction" &&
            commaName(ratio("98/99"))=="mothwellsma" && commaName(ratio("540/539"))=="swetisma",
            "Comma category confused with a named ratio");
    {
        // Neutrino: [1889 -2145 138 424>. The logs of the two sides of
        // this product can round to the same double even in a Kahan sum.
        PitchLinkInterval small;
        small.factors.insert(small.factors.end(),1889,{2,1});
        small.factors.insert(small.factors.end(),2145,{1,3});
        small.factors.insert(small.factors.end(),138,{5,1});
        small.factors.insert(small.factors.end(),424,{7,1});
        for(const int direction:{1,-1}) {
            if(direction<0)for(auto &f:small.factors)std::swap(f.numerator,f.denominator);
            const PitchLinkPath goal{small};
            LinkCompensationQuery query{ratio("1/1")};
            const auto entry=query.calculate(&goal).choices.at(0);
            constexpr auto expected=1.636118748444002e-10;
            require(commaCents(entry.cents).find("e-")!=std::string::npos &&
                    entry.name=="Neutrino" && !entry.measured &&
                    std::abs(entry.cents-direction*expected)<1.e-17 &&
                    entry.residual==ratio("1/1") && pitchLinkClosure(goal,entry.product).consistent,
                    "A sub-nanocent monzo lost direction, identity or closure");
            query.maximum=expected*.99;
            require(query.calculate(&goal).choices.empty(),"Tiny residual bypassed user limit");
        }
        // Names are metadata. An arbitrary unlisted residual is just as
        // usable as a named one and must survive both directions.
        for(std::uint64_t d=61;d<2400;d+=11) {
            const PitchLinkInterval factor{{{d+1,d}}};
            const PitchLinkPath goal{factor};
            const auto entry=LinkCompensationQuery{ratio("1/1")}.calculate(&goal).choices.at(0);
            const PitchLinkPath unison{ratio("1/1")};
            const auto back=LinkCompensationQuery{factor}.calculate(&unison).choices.at(0);
            require(entry.cents>0. && back.cents<0. &&
                    std::abs(entry.cents+back.cents)<1.e-10 &&
                    entry.correction==factor && back.correction==PitchLinkInterval{{{d,d+1}}} &&
                    entry.residual==ratio("1/1") && back.residual==ratio("1/1"),
                    "Exact non-dictionary residual lost");
        }
    }
    const auto merged=linkCompensations(cache,third,&path,&ditone,&ditone);
    require(merged.choices.size()==1 && merged.choices.front().sources==
            (LinkExistingPath|LinkScaleMarker|LinkExpectedRatio),"Deduplication discarded the detection basis");
    const auto other=ratio("32/25");
    const auto priority=linkCompensations(cache,third,&path,&other,&other);
    require(priority.choices.size()==1 && priority.choices.front().result==ditone,
            "A manual or marker target displaced a hard constraint");
    const auto alternatives=linkCompensations(cache,third,nullptr,&other,&ditone);
    require(!alternatives.conflict && alternatives.choices.size()==2,"Distinct explicit targets must remain optional");
    const auto after=linkPreview(cache,440.,nullptr);
    require(before.size()==after.size() && cache.settings.custom=="5/4" &&
            std::ranges::equal(before,after,{},&LinkCandidate::interval,&LinkCandidate::interval),
            "Transient compensation polluted the static space");
    settings.maxComma="21.50c";
    const auto limited=linkCompensations(buildLinkSnap(settings),third,&path,nullptr,nullptr);
    require(limited.conflict && limited.choices.empty(),"A distance limit must not hide or override a hard conflict");
    settings.maxComma="21.51";
    require(!none(buildLinkSnap(settings),&path),"A small valid comma was filtered out");
    const auto preset=output/"comma-options.json";
    saveLinkSnap(preset,settings);
    require(loadLinkSnap(preset).settings==settings,"Comma settings did not round trip");
    auto legacy=nlohmann::json::parse(std::ifstream(preset));
    for(auto key:{"offerComma","highlightComma","maxComma"})legacy["settings"].erase(key);
    std::ofstream(preset)<<legacy;
    require(loadLinkSnap(preset).settings==off.settings,"Existing v2 settings enabled compensation");
    for(const char *bad:{"-1","NaN","inf","1/1",""}) {
        settings.maxComma=bad;
        try {buildLinkSnap(settings);throw std::runtime_error("Invalid comma limit accepted");}
        catch(const std::invalid_argument &){}
    }

    Document d;
    auto &p=d.patterns.front();
    p.notes={note("a",256,Beat(2)),note("b",288,Beat(0)),note("c",324,Beat(100)),note("lo",144,Beat(0))};
    link(p,"a","b",9,8);link(p,"b","c",9,8);link(p,"lo","b",2,1);
    const auto original=d;
    const PitchLinkSnapshot snapshot(p);
    const PitchLinkPaths index(snapshot,0,reference);
    require(snapshot.matches(p) && index.reference==3 && index.fromReference==ratio("16/9") &&
            index.route(2)==std::vector<std::size_t>{0,1,2},"Wrong component reference, pitch tie or route across a gap");
    const PitchLinkPaths manual(p,0,reference,{},"c");
    const auto actual=index.to(2);
    require(actual && actual->interval==ditone && manual.reference==2 &&
            manual.to(2)->interval==actual->interval && manual.fromReference==ratio("64/81"),
            "Analysis reference changed the closure");
    const auto choice=linkCompensations(cache,third,&*actual,nullptr,nullptr).choices.at(0);
    require(d==original,"Preview mutated the document");
    setPitchLink(p,"a","c",choice.product,reference);
    require(!snapshot.matches(p) && PitchLinkPaths(snapshot,0,reference).route(2)==index.route(2),
            "A pending calculation shared writable link data with the edited document");
    validatePitchLinks(p,reference);
    const PitchLinkPaths editing(p,0,reference,2);
    require(editing.route(2)==std::vector<std::size_t>{0,1,2} && editing.to(2)->interval==ditone,
            "Editing counted the current edge as its own constraint");
    saveProject(d,output/"comma.cwv");
    require(loadProject(output/"comma.cwv")==d,"Saving a chosen route lost its factors");
    const auto applied=d;
    History history;
    history.commit(original,d);
    require(history.undo(d) && d==original && history.redo(d) && d==applied,"Undo/redo lost the optional route");
    auto disconnected=original.patterns.front();
    removePitchLink(disconnected,"b","c");
    const PitchLinkPaths split(disconnected,2,reference,{},"lo");
    require(split.reference==2 && !split.to(0) && !PitchLinkPaths(disconnected,0,reference,1).to(1),
            "A disconnected component retained a previous path or reference");

    Pattern mixed;
    mixed.notes={note("a",256),note("b",320),note("c",320)};
    link(mixed,"a","b",5,4);cents(mixed,"b","c",3.75);
    const auto measured=PitchLinkPaths(mixed,0,reference).to(2);
    const auto adjusted=linkCompensations(cache,third,&*measured,nullptr,nullptr).choices.at(0);
    require(adjusted.measured && std::abs(adjusted.cents-3.75)<1e-10 &&
            adjusted.correction.factors.empty() && adjusted.residual.factors.empty() && adjusted.residual.cents==0.,
            "A measured residual was presented as an exact comma");
    setPitchLink(mixed,"a","c",adjusted.product,reference);
    validatePitchLinks(mixed,reference);
    Pattern shortcut;
    shortcut.notes={note("root",128),note("a",256),note("b",256),note("c",256)};
    cents(shortcut,"root","a",1200.);
    cents(shortcut,"root","c",1200.);
    link(shortcut,"a","b",1,1);
    link(shortcut,"b","c",1,1);
    link(shortcut,"a","c",1,1);
    validatePitchLinks(shortcut,reference);
    shortcut.notes[3].pitchLinks.back().interval=ratio("9007199254740993/9007199254740992");
    try {
        validatePitchLinks(shortcut,reference);
        throw std::runtime_error("A measured shortcut obscured a conflicting exact cycle");
    } catch(const std::invalid_argument &) {}
    PatternPitchGrid grid;
    grid.scale.mode="just";grid.scale.intervals={"5/4","3/1"};
    grid.scale.rootCents=0.;
    const auto tritave=LinkMarkerGrid(d,grid).nearest(d.referenceHz,d.referenceHz*3.);
    const auto projected=linkCompensations(cache,ratio("80/27"),nullptr,&tritave.interval,nullptr);
    require(projected.choices.size()==1 && projected.choices[0].correction==ratio("81/80") &&
            projected.choices[0].result==ratio("3/1"),"A non-octave marker was octave reduced");
}
void longLinkPaths() {
    // Build the fixture directly. Replaying thousands of independent user edits
    // would measure document copies rather than the cost of a single drag.
    constexpr std::size_t count=16384;
    Pattern p;
    p.notes.reserve(count);
    for(std::size_t i=0;i<count;++i) {
        auto &item=p.notes.emplace_back(note("n"+std::to_string(i),i%2?288.:256.,Beat(i)));
        if(i)item.pitchLinks.push_back({p.notes[i-1].id,{{i%2?TuningRatio{9,8}:TuningRatio{8,9}}}});
        if(i>=2)item.pitchLinks.push_back({p.notes[i-2].id,{{{1,1}}}});
    }
    const auto start=std::chrono::steady_clock::now();
    const PitchLinkSnapshot snapshot(p);
    const auto captured=std::chrono::steady_clock::now();
    const PitchLinkPaths paths(snapshot,0,reference);
    const auto built=std::chrono::steady_clock::now();
    for(std::size_t i=0;i<count;++i) {
        const auto path=paths.to(i);
        require(path && path->interval.factors.front()==(i%2?TuningRatio{9,8}:TuningRatio{1,1}),
                "A branching chain lost a prefix");
    }
    const auto queried=std::chrono::steady_clock::now();
    std::cout<<"Pitch paths: "<<count<<" notes, "<<count*2-3<<" edges, snapshot "
             <<std::chrono::duration<double,std::milli>(captured-start).count()<<" ms, index "
             <<std::chrono::duration<double,std::milli>(built-captured).count()<<" ms, "<<count<<" queries "
             <<std::chrono::duration<double,std::milli>(queried-built).count()<<" ms\n";
    // A closing edit must also verify the existing cross-links, even if the
    // shortest tree reaches their ends along two separate long branches.
    p.notes.resize(4096);
    selectPitchLinkAnchors(p);
    const auto validation=std::chrono::steady_clock::now();
    validatePitchLinks(p,reference);
    std::cout<<"Validation: "<<p.notes.size()<<" notes, "
             <<std::chrono::duration<double,std::milli>(std::chrono::steady_clock::now()-validation).count()<<" ms\n";
    // The middle prefix grows beyond 64 bits, but the inverse half cancels exactly.
    p.notes.resize(2049);
    for(std::size_t i=1;i<p.notes.size();++i) {
        auto &item=p.notes[i];
        item.pitchLinks.resize(1);
        item.pitchLinks[0].interval={{{i<=1024?81u:80u,i<=1024?80u:81u}}};
    }
    const PitchLinkPaths large(p,0,reference);
    require(large.to(1024)->interval.factors.size()>1 &&
            large.to(2048)->interval==parseLinkInput("1/1"),"A long exact product overflowed or lost cancellation");
    const auto middle=large.to(1024);
    const auto wideOffers=linkCompensations(buildLinkSnap({.offerComma=true}),{{{3,2}}},&*middle,nullptr,nullptr);
    require(wideOffers.choices.size()==1 && !wideOffers.choices.front().measured &&
            wideOffers.choices.front().residual==parseLinkInput("1/1"),
            "A wide correction lost its exact closure");
    // Cross-links on the same chain also need exact validation beyond 64 bits.
    for(std::size_t i=1;i<p.notes.size();++i) {
        auto &item=p.notes[i];
        const auto ratio=item.pitchLinks.front().interval.factors.front();
        item.pitch.value=p.notes[i-1].pitch.value*ratio.value();
        if(i>=2)item.pitchLinks.push_back({p.notes[i-2].id,
            {{p.notes[i-1].pitchLinks.front().interval.factors.front(),ratio}}});
    }
    selectPitchLinkAnchors(p);
    const auto wide=std::chrono::steady_clock::now();
    validatePitchLinks(p,reference);
    std::cout<<"Wide validation: "<<p.notes.size()<<" notes, "
             <<std::chrono::duration<double,std::milli>(std::chrono::steady_clock::now()-wide).count()<<" ms\n";
    // A short measured path must not hide a longer exact path between the same notes.
    p.notes.resize(5);
    for(std::size_t i=2;i<p.notes.size();++i)p.notes[i].pitchLinks.resize(1);
    p.notes[4].pitchLinks.push_back({"n0",{{},4*pitchLinkCents({{{81,80}}})}});
    const auto exact=PitchLinkPaths(p,0,reference).to(4);
    require(exact && !exact->includesCents && exact->interval==parseLinkInput("43046721/40960000"),
            "Measured shortcut took priority over a hard ratio");

    // 10007 falls outside the generator's prime table. The fallback must
    // retain its exact factors across a long path in both directions.
    Pattern unusual;
    unusual.notes.push_back(note("0",220.));
    for(int i=1;i<=80;++i) {
        const auto factor=i<=40?TuningRatio{10007,10000}:TuningRatio{10000,10007};
        const auto hz=unusual.notes.back().pitch.value*factor.value();
        auto &n=unusual.notes.emplace_back(note(std::to_string(i),hz));
        n.pitchLinks.push_back({std::to_string(i-1),{{factor}}});
    }
    const PitchLinkPaths outOfTable(unusual,0,reference);
    require(outOfTable.to(40)->interval.factors.size()>1 &&
            outOfTable.to(80)->interval==parseLinkInput("1/1") &&
            PitchLinkPaths(unusual,80,reference).to(0)->interval==parseLinkInput("1/1"),
            "Out-of-table factors were lost or approximated");
}
void ratioSnapping() {
    require(parsePitchLinkRatio("2/3",false)==TuningRatio{2,3} &&
            parsePitchLinkRatio("2/3",true)==TuningRatio{3,2},
            "Sub-unison input did not multiply or divide as requested");
    require(parsePitchLinkRatio(" 0.500 ",false)==TuningRatio{1,2} &&
            parsePitchLinkRatio(".5",true)==TuningRatio{2,1},
            "Decimal ratios must remain exact");
    for(auto bad:{"0","0.0","1/0","-0.5","1.2/3","1..2"})
        require(!parsePitchLinkRatio(bad,false),"Invalid positive ratio was accepted");
    constexpr TuningRatio cases[]={{2,1},{3,2},{5,4},{7,4},{11,8},{13,8}};
    for(const auto ratio:cases) {
        const double distance=1200.*std::log2(ratio.value())+3.;
        require(nearestPitchLinkRatio(distance)==ratio,"A reference ratio did not capture a nearby pitch");
        require(nearestPitchLinkRatio(-distance)==TuningRatio{ratio.denominator,ratio.numerator},
                "Descending snap did not invert the ratio");
    }
    require(nearestPitchLinkRatio(30.)==TuningRatio{1,1},"A small gesture did not snap to unison");
    require(nearestPitchLinkRatio(1900.)==TuningRatio{3,1},"Ratio snapping lost an octave");
    constexpr TuningRatio highPrimeCases[]={{17,8},{32,17},{19,16},{32,19},{18,17},{17,12},{19,18},{19,12}};
    for(const auto ratio:highPrimeCases) {
        const double distance=1200.*std::log2(ratio.value())+.5;
        require(nearestPitchLinkRatio(distance)==ratio,"A 17- or 19-limit interval did not capture a nearby pitch");
        require(nearestPitchLinkRatio(-distance)==TuningRatio{ratio.denominator,ratio.numerator},
                "Descending high-prime snap did not invert the ratio");
    }
}
void intervalLabelModes() {
    const PitchLinkInterval down{{{3,4}},0.};
    const PitchLinkInterval productLabel{{{3,4},{524288,531441}}};
    require(pitchLinkLabel(productLabel,false)=="3/4 × 524288/531441" &&
            pitchLinkLabel(productLabel,true)=="↓ 4/3 × ↓ 531441/524288","Missing factor separator");
    require(pitchLinkLabel(down)=="↓ 4/3" && pitchLinkLabel(down,false)=="3/4",
            "Descending ratios must use the inverse when arrows are hidden");
    require(pitchLinkLabel({{{3,2}},0.},false)=="3/2","Ascending ratios must keep their value without arrows");
    require(pitchLinkLabel({{},-13.69},false)=="-13.69¢" && pitchLinkLabel({{},13.69},false)=="+13.69¢",
            "Signed cents are missing when arrows are hidden");
    require(pitchLinkLabel({{{3,4}},2.},false)=="3/4 +2¢","Mixed interval lost its multiplier or cent sign");
}
void ratiosAndCents() {
    Pattern p;
    p.notes={note("a",256),note("b",300),note("c",345),note("d",412),note("e",476),
             note("f",523),note("g",185),note("independent",256.5)};
    link(p,"a","b",3,2);frequency(p.notes[1],384.);
    link(p,"b","c",5,4);frequency(p.notes[2],480.);
    link(p,"b","d",2,3);frequency(p.notes[3],256.);
    cents(p,"a","e",1200);frequency(p.notes[4],512.);
    cents(p,"e","f",-1200);frequency(p.notes[5],256.);
    link(p,"a","g",8,11);frequency(p.notes[6],2048./11.);
    frequency(p.notes.back(),256.5);
    require(!isPitchLinked(p,"independent"),"A note sharing the pitch row joined the graph");
    validatePitchLinks(p,reference);
    const auto original=p;
    try {
        link(p,"a","g",1,0);
        throw std::runtime_error("Zero denominator accepted");
    } catch(const std::invalid_argument &) {}
    try {
        cents(p,"a","g",1e30);
        throw std::runtime_error("Frequency overflow accepted");
    } catch(const std::invalid_argument &) {}
    require(p==original,"Invalid input changed the graph");
}
void selectionTransposition() {
    Pattern p;
    p.notes={note("a",256),note("b",300,Beat(1)),note("c",300,Beat(2)),note("d",440,Beat(3))};
    p.notes.back().pitch=Pitch::relative(0.);
    link(p,"a","b",3,2);
    link(p,"b","c",5,4);
    const auto saved=p;
    constexpr std::string_view selection[]={"c","d"};
    require(transposePitchSelection(p,selection,{{{3,2}},0.},reference),"Mixed selection did not transpose");
    require(p.notes[0]==saved.notes[0] && p.notes[1]==saved.notes[1],"Unselected notes before a shifted branch moved");
    frequency(p.notes[2],720.);
    frequency(p.notes[3],660.);
    require(p.notes[2].pitchLinks.front().interval.factors==std::vector<TuningRatio>{{15,8}} &&
            p.notes[3].pitch.binding==PitchBinding::RelativeToReference,"Exact ratio or pitch binding was lost");
    validatePitchLinks(p,reference);
    transposePitchSelection(p,selection,{{{2,3}},0.},reference);
    require(p.notes[2]==saved.notes[2],"Descending transpose did not restore the authored interval");
    frequency(p.notes[3],440.);
    constexpr std::string_view anchor[]={"b"};
    transposePitchSelection(p,anchor,{{},1200.},reference);
    frequency(p.notes[0],256.);frequency(p.notes[1],768.);frequency(p.notes[2],480.);
    frequency(p.notes[3],440.);
    validatePitchLinks(p,reference);
    const auto beforeFailure=p;
    try {
        transposePitchSelection(p,selection,{{},1e10},reference);
        throw std::runtime_error("Out-of-range selection transpose was accepted");
    } catch(const std::invalid_argument &) {}
    require(p==beforeFailure,"Out-of-range selection transpose left partial edits");
}
void selectionMovement() {
    Pattern p;
    p.notes={note("a",256,Beat(1,3)),note("b",300,Beat(1)),note("c",440,Beat(7,3)),
             note("d",320,Beat(3))};
    link(p,"a","b",3,2);
    link(p,"b","c",5,4);
    const auto original=p;
    constexpr std::string_view some[]={"a","c","d"};
    require(movePitchLinkedSelection(p,original,some,Beat(1,2),1.5,reference),"Linked selection was ignored");
    require(p.notes[0].start==Beat(5,6) && p.notes[1].start==original.notes[1].start &&
            p.notes[1].pitch==original.notes[1].pitch &&
            p.notes[2].start==Beat(17,6) && p.notes[3].start==Beat(7,2),
            "Partially selected group did not move by one common time offset");
    frequency(p.notes[0],384.);frequency(p.notes[2],720.);frequency(p.notes[3],480.);
    validatePitchLinks(p,reference);
    movePitchLinkedSelection(p,original,some,Beat{},1.,reference);
    require(p==original,"Returning a linked drag to its origin left pitch or time changes");
    constexpr std::string_view all[]={"a","b","c","d"};
    movePitchLinkedSelection(p,original,all,Beat(-2),1.,reference);
    require(p.notes[0].start==Beat{} && p.notes[1].start==Beat(2,3) &&
            p.notes[2].start==Beat(2) && p.notes[3].start==Beat(8,3),
            "Select-all drag did not clamp the selection to a common boundary");
    for(std::size_t i=0;i<p.notes.size();++i)
        require(p.notes[i].pitch==original.notes[i].pitch && p.notes[i].pitchLinks==original.notes[i].pitchLinks,
                "Moving a selection horizontally retuned a note or changed its link");
}
void reconcilePitchEdits() {
    Pattern chain;
    chain.notes = {note("a", 256), note("b", 384), note("c", 480)};
    link(chain, "a", "b", 3, 2);
    link(chain, "b", "c", 5, 4);

    auto edited = chain;
    edited.notes[0].pitch.value = 512.;
    edited.notes[2].duration = Beat(3, 2);
    reconcilePitchLinks(edited, chain, reference);
    auto dragged = chain;
    require(movePitchLinkedNote(dragged, chain, "a", {}, 2., reference), "Branch drag failed");
    dragged.notes[2].duration = Beat(3, 2);
    require(edited == dragged, "A pitch edit did not follow the drag or lost a duration edit");

    auto multiple = chain;
    multiple.notes[0].pitch.value = 512.;
    multiple.notes[2].pitch.value = 960.;
    reconcilePitchLinks(multiple, chain, reference);
    frequency(multiple.notes[0], 512.);
    frequency(multiple.notes[1], 384.);
    frequency(multiple.notes[2], 960.);
    validatePitchLinks(multiple, reference);

    auto relinked = chain;
    relinked.notes[0].pitch.value = 288.;
    relinked.notes[1].pitchLinks.front().interval = {{{4, 3}}, 0.};
    const auto expected = relinked;
    reconcilePitchLinks(relinked, chain, reference);
    require(relinked == expected, "A simultaneous link edit lost its exact ratio");
    validatePitchLinks(relinked, reference);
}
void replaceLinkedAnchor() {
    Pattern before;
    before.notes = {note("a", 256), note("b", 384), note("c", 480),
                    note("d", 320), note("e", 640)};
    link(before, "a", "b", 3, 2);
    link(before, "b", "c", 5, 4);
    link(before, "d", "e", 2, 1);

    auto edited = before;
    edited.notes[1] = note("replacement", 384);
    reconcilePitchLinks(edited, before, reference);
    require(!isPitchLinked(edited, "replacement") && !isPitchLinked(edited, "b"),
            "A replacement note inherited the deleted anchor's links");
    require(edited.notes[2].pitchLinks == std::vector<PitchLink>{{"a", {{{15, 8}}, 0.}}},
            "Replacing the anchor lost the exact interval between surviving notes");
    require(edited.notes[3] == before.notes[3] && edited.notes[4] == before.notes[4],
            "Replacing an anchor affected an independent group");
    validatePitchLinks(edited, reference);
}
void deletionAndMovement() {
    Pattern p;
    p.notes={note("a",256,Beat(1,3)),note("b",310,Beat(1)),note("c",440,Beat(7,3))};
    link(p,"a","b",3,2);link(p,"b","c",5,4);
    require(p.notes[1].pitchLinkAnchor,"Middle note did not become anchor");
    const auto chain=p;
    require(movePitchLinkedNote(p,chain,"b",Beat(-2),1.,reference),"Anchor drag was ignored");
    require(p.notes[0].start==Beat(1,3) && p.notes[1].start==Beat{} && p.notes[2].start==Beat(7,3),
            "Dragging the middle note moved unselected neighbors");
    for(std::size_t i=0;i<p.notes.size();++i)
        require(p.notes[i].pitch==chain.notes[i].pitch && p.notes[i].duration==chain.notes[i].duration &&
                p.notes[i].velocity==chain.notes[i].velocity,"Anchor time drag changed note properties");
    require(movePitchLinkedNote(p,chain,"b",Beat{},1.5,reference),"Anchor transpose was ignored");
    frequency(p.notes[0],256.);frequency(p.notes[1],576.);frequency(p.notes[2],480.);
    validatePitchLinks(p,reference);
    p=chain;
    const std::string_view pair[]{"a","b"};
    movePitchLinkedSelection(p,chain,pair,Beat(1),std::exp2(200.62/1200.),reference);
    require(p.notes[2].start==chain.notes[2].start && p.notes[2].pitch==chain.notes[2].pitch &&
            p.notes[1].pitchLinks==chain.notes[1].pitchLinks,"Selecting the middle note pulled in a neighbor");
    validatePitchLinks(p,reference);
    p=chain;
    movePitchLinkedNote(p,chain,"b",Beat{},std::exp2(200.62/1200.),reference);
    const auto displaced=p;
    require(!restoreLinkedPitch(p,"a","b",reference) && p==displaced,"A source accepted pitch restore");
    require(restoreLinkedPitch(p,"b","a",reference),"Could not restore incoming 3/2");
    frequency(p.notes[1],384.);
    require(p.notes[1].pitchLinks==chain.notes[1].pitchLinks && p.notes[0]==chain.notes[0] &&
            p.notes[2]==chain.notes[2],"Restore changed another note or kept the cent offset");
    validatePitchLinks(p,reference);
    require(movePitchLinkedNote(p,chain,"c",Beat(1,2),1.01,reference),"Branch drag was ignored");
    require(p.notes[0]==chain.notes[0] && p.notes[1]==chain.notes[1] &&
            p.notes[2].start==Beat(17,6),"An ordinary note moved its anchor");
    frequency(p.notes[2],484.8);
    validatePitchLinks(p,reference);
    p=chain;
    p.notes.erase(p.notes.begin()+1);
    reconcilePitchLinks(p,chain,reference);
    require(p.notes[0].pitch==chain.notes[0].pitch && p.notes[1].pitch==chain.notes[2].pitch &&
            p.notes[1].start==chain.notes[2].start && p.notes[0].pitchLinkAnchor &&
            p.notes[1].pitchLinks==std::vector<PitchLink>{{"a",{{{15,8}},0.}}},
            "Deleting the anchor changed pitches or lost the exact 15/8 bridge");
    for(int i=0;i<32;++i) {
        const auto snapshot=p;
        movePitchLinkedNote(p,snapshot,"a",Beat(1,7),1.,reference);
        selectPitchLinkAnchors(p);
    }
    frequency(p.notes[0],256.);frequency(p.notes[1],480.);
    validatePitchLinks(p,reference);
    const auto beforeUnlink=p;
    removePitchLink(p,"a","c");
    require(!hasPitchLinks(p) && p.notes[0].pitch==beforeUnlink.notes[0].pitch &&
            p.notes[1].pitch==beforeUnlink.notes[1].pitch,"Unlinking changed pitch");
    p=chain;
    cents(p,"b","c",120.);
    const auto mixed=p;
    p.notes.erase(p.notes.begin()+1);
    reconcilePitchLinks(p,mixed,reference);
    require(p.notes.back().pitch==mixed.notes.back().pitch &&
            p.notes.back().pitchLinks.front().interval==PitchLinkInterval{{{3,2}},120.},
            "Mixed bridge was approximated");
    p=chain;
    cents(p,"a","b",120.);cents(p,"b","c",-20.);
    const auto centPath=p;
    p.notes.erase(p.notes.begin()+1);
    reconcilePitchLinks(p,centPath,reference);
    require(p.notes.back().pitch==centPath.notes.back().pitch &&
            p.notes.back().pitchLinks.front().interval==PitchLinkInterval{{},100.},"Signed cent bridge was lost");
    p=chain;
    removePitchLink(p,"b","c");
    link(p,"c","b",1,1);
    const auto fanIn=p;
    p.notes.erase(p.notes.begin()+1);
    reconcilePitchLinks(p,fanIn,reference);
    require(hasPitchLinks(p) && p.notes.back().pitch==fanIn.notes.back().pitch,
            "Deleting a target with multiple incoming edges disconnected its sources");
}
void closure() {
    Pattern p;
    p.notes={note("a",256),note("b",300),note("c",400),note("d",500),note("e",600)};
    link(p,"a","b",3,2);link(p,"b","c",3,2);link(p,"c","d",3,2);link(p,"d","e",3,2);
    const auto original=p;
    try {
        link(p,"a","e",5,1);
        throw std::runtime_error("Syntonic comma conflict was accepted");
    } catch(const std::invalid_argument &error) {
        require(std::string_view(error.what()).find("21.506")!=std::string_view::npos &&
                std::string_view(error.what()).find("81/80")!=std::string_view::npos,
                "Conflict did not report the cent difference");
    }
    require(p==original,"Rejected path changed the sequence");
    try {
        link(p,"a","e",8100000000000000001ULL,1600000000000000000ULL);
        throw std::runtime_error("Near-equal but unequal rational path was accepted");
    } catch(const std::invalid_argument &) {}
    link(p,"a","e",81,16);
    link(p,"e","a",16,81);
    validatePitchLinks(p,reference);
    cents(p,"a","e",pitchLinkCents({{{81,16}},0.}));
    validatePitchLinks(p,reference);
}
void copiedNoteReferences(const std::filesystem::path &output) {
    Document d;
    auto &p=d.patterns.front();
    p.notes={note("root",220),note("child",330,Beat(1)),note("leaf",440,Beat(2))};
    p.notes[1].diagramParent="root";
    p.notes[1].diagramRatio="3/2";
    p.notes[1].muted=true;
    p.notes[2].diagramParent="child";
    p.notes[2].diagramInterval=2;
    auto clone=p;
    renewPatternIds(clone);
    require(clone.notes[1].diagramParent==clone.notes[0].id && clone.notes[2].diagramParent==clone.notes[1].id,
            "Pattern clone retained original diagram parents");

    p.notes[0].slide=NoteSlide{"leaf"};
    const auto before=p;
    const auto ids=duplicateNotes(p,{"root","child","leaf"},"piano");
    require(ids.size()==3 && p.notes[3].slide && p.notes[3].slide->target==ids[2],
            "Repeated slide targets original note");
    require(p.notes[4].diagramParent==ids[0] && p.notes[4].diagramRatio=="3/2" && p.notes[4].muted &&
            p.notes[5].diagramParent==ids[1] && p.notes[5].diagramInterval==2,
            "Repeated nested diagram lost its internal links");
    require(std::equal(before.notes.begin(),before.notes.end(),p.notes.begin()),"Repeat changed original notes");
    duplicateNotes(p,{"root"},"piano");
    require(p.notes.back().slide && p.notes.back().slide->target.empty(),"Partial repeat kept an external slide");
    for(const auto id:{"child","leaf"}) {
        duplicateNotes(p,{id},"piano");
        const auto &copy=p.notes.back();
        require(copy.diagramParent.empty() && !copy.diagramInterval && copy.diagramRatio.empty(),
                "Partial repeat kept an external diagram edge");
    }
    d.patterns.push_back(std::move(clone));
    std::filesystem::create_directories(output);
    const auto path=output/"copied-notes.cwv";
    saveProject(d,path);
    require(loadProject(path)==d,"Project round trip changed copied notes");
}
void projectAndPlayback(const std::filesystem::path &output,const std::filesystem::path &sine) {
    Document d;
    d.edo=31;
    auto &p=d.patterns.front();
    p.notes={note("a",256),note("b",384,Beat(1)),note("c",480,Beat(2))};
    link(p,"a","b",3,2);link(p,"b","c",5,4);
    p.notes[1].pitchLinks.front().arrowColor=0x12ab34;
    p.notes[2].pitchLinks.front().arrowColor=0;
    const auto saved=d;
    p.notes.erase(p.notes.begin()+1);
    reconcilePitchLinks(p,saved.patterns.front(),reference);
    History history;
    history.commit(saved,d);
    const auto after=d;
    require(history.undo(d) && d==saved && history.redo(d) && d==after,"Undo/redo lost graph state");
    auto patched=projectData(saved,true);
    patched["patterns"][0]["notes"].erase(1);
    require(parseEditedProjectData(std::move(patched),saved)==after,"Deleting through the extension bridge lost links");
    auto copies=after.patterns.front();
    auto repeated=copies;
    const auto repeatedIds=duplicateNotes(repeated,{"a","c"},"piano");
    require(repeated.notes.back().pitchLinks.front().source==repeatedIds.front(),"Repeat retained an original endpoint");
    const auto ids=pasteNotes(copies,after.patterns.front().notes,"piano",Beat(4));
    require(copies.notes.back().pitchLinks.front().source==ids.front(),"Copy did not remap its internal edge");
    pasteNotes(copies,{after.patterns.front().notes.back()},"piano",Beat(6));
    require(copies.notes.back().pitchLinks.empty() && !copies.notes.back().pitchLinkAnchor &&
            copies.notes.back().pitch==after.patterns.front().notes.back().pitch,"Single-note paste retained a backlink");
    renewPatternIds(copies);
    validatePitchLinks(copies,reference);
    std::filesystem::create_directories(output);
    const auto path=output/"linked.cwv";
    saveProject(saved,path);
    const auto reopened=loadProject(path);
    require(reopened==saved,"Project round trip changed pitch links");
    auto complex=saved;
    setPitchLink(complex.patterns.front(),"a","b",parseLinkInput("3/2*81/80").value(),reference);
    saveProject(complex,output/"product-link.cwv");
    require(loadProject(output/"product-link.cwv")==complex,"Pitch-link product changed on disk");
    const PitchLinkInterval mixed{{{5,4},{6,5},{9007199254740993ULL,9007199254740992ULL}},-1.54};
    setPitchLink(complex.patterns.front(),"a","b",mixed,reference);
    saveProject(complex,output/"mixed-link.cwv");
    require(loadProject(output/"mixed-link.cwv")==complex,"Mixed link lost exact factors or signed cents on disk");
    const auto playback=compilePlayback(reopened,48000.);
    std::vector<double> frequencies;
    for(const auto &event:playback.events)if(event.on && !event.pitch)frequencies.push_back(event.hz);
    require(frequencies==std::vector<double>{256.,384.,480.},"Playback rounded the resolved pitches");
    auto audioScore=reopened;
    audioScore.channels.front().asset=pathToUtf8(sine);
    const auto wave=output/("linked-"+newId()+".wav");
    exportWav(audioScore,sine,wave,48000.,nullptr,0.);
    const auto audio=SampleAsset::load(wave);
    require(audio.sampleRate==48000 && audio.frames()>=72000,"Rendered pitch-link test is truncated");
    for(std::size_t noteIndex=0;noteIndex<frequencies.size();++noteIndex) {
        const auto onset=noteIndex*24000;
        double first=0.,last=0.;
        int crossings=0;
        for(auto i=onset+6001;i<onset+20000;++i) {
            const auto a=audio.stereo[2*(i-1)],b=audio.stereo[2*i];
            if(a>=0.f || b<0.f)continue;
            last=double(i-1)-double(a)/(double(b)-a);
            if(!crossings)first=last;
            ++crossings;
        }
        require(crossings>20,"Linked note was silent in the rendered audio");
        const auto hz=48000.*(crossings-1)/(last-first);
        std::cout<<frequencies[noteIndex]<<" Hz -> "<<hz<<" Hz\n";
        require(std::abs(hzToCents(hz,frequencies[noteIndex]))<.1,"Rendered audio changed a linked pitch");
    }
    std::filesystem::remove(wave);
    auto legacy=saved;
    legacy.patterns.front().notes={note("standalone",259.5)};
    saveProject(legacy,output/"unlinked.cwv");
    require(loadProject(output/"unlinked.cwv")==legacy,"Unlinked project no longer round trips");
}
}

int main(int argc,char **argv) {
    try {
        require(argc==3,"Expected test output directory and calibrated SoundFont");
        snapOptions(argv[1]);
        generatedSpace(argv[1]);
        commaCompensation(argv[1]);
        longLinkPaths();
        ratioSnapping();
        intervalLabelModes();
        ratiosAndCents();
        selectionTransposition();
        selectionMovement();
        reconcilePitchEdits();
        replaceLinkedAnchor();
        deletionAndMovement();
        closure();
        copiedNoteReferences(argv[1]);
        projectAndPlayback(argv[1],argv[2]);
        return 0;
    } catch(const std::exception &error) {
        std::cerr<<error.what()<<'\n';
        return 1;
    }
}
