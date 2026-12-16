// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "core/AdaptiveJI.h"
#include "core/NoteSlides.h"
#include "core/NoteSlice.h"
#include "core/Paths.h"
#include "instruments/sampler/SampleAsset.h"
#include "core/NotePaste.h"
#include "core/NoteDuplicate.h"
#include "core/PatternClone.h"
#include "project/ProjectIO.h"
#include "engine/PlaybackCurves.h"
#include <nlohmann/json.hpp>
#include <iostream>
#include <iomanip>
#include <chrono>

using namespace cw;
namespace {
void require(bool ok,std::string_view failure) {
    if(!ok)throw std::runtime_error(std::string(failure));
}
void close(double a,double b,std::string_view label) {
    if(std::abs(a-b)>1.e-7 || !std::isfinite(a))
        throw std::runtime_error(std::string(label)+" "+std::to_string(a)+" != "+std::to_string(b));
}
Note tone(std::string id,int key,Beat at={},Beat length=Beat(1)) {
    return {.id=std::move(id),.start=at,.duration=length,.pitch=Pitch::relative((key-69)*100.)};
}
AdaptiveContext selectAll(const Pattern &p) {
    AdaptiveContext ctx;
    for(const auto &n:p.notes)ctx.selected.push_back(n.id);
    return ctx;
}
LinkSnapSettings space(std::string custom="9/8,5/4,4/3,3/2,9/5") {
    LinkSnapSettings s;
    s.adaptiveMode=true;
    s.only=true;
    s.custom=std::move(custom);
    return s;
}
const AdaptiveRow &row(const AdaptiveResult &r,std::string_view id,Beat beat={}) {
    for(const auto &entry:r.rows)if(entry.id==id && entry.beat==beat)return entry;
    throw std::runtime_error("Missing row "+std::string(id)+": "+r.error);
}
AdaptiveResult solve(const Pattern &p,const LinkSnapSettings &rules,const AdaptiveContext &ctx) {
    auto r=analyzeAdaptive(p,ctx,buildLinkSnap(rules));
    require(r.applicable(),"Analysis failed: "+r.error);
    return r;
}
// https://en.xen.wiki/w/Adaptive_just_intonation
Pattern progression() {
    Pattern p;
    p.notes={tone("A",69),tone("C#",73),tone("E",76),
             tone("D",74,1),tone("F#",78,1),tone("A5",81,1),
             tone("E5",76,2),tone("G#",80,2),tone("B",83,2),tone("D6",86,2),tone("return",69,3)};
    return p;
}
void adaptiveExample() {
    auto p=progression();
    auto s=space();
    s.adaptive.anchor=AdaptiveAnchor::Bass;
    auto ctx=selectAll(p);
    const auto r=solve(p,s,ctx);
    close(row(r,"A").targetHz,440.,"A");
    close(row(r,"C#").targetHz,550.,"C#");
    close(row(r,"E").targetHz,660.,"E");
    close(row(r,"D",1).targetHz,440.*4/3,"D");
    close(row(r,"F#",1).targetHz,440.*5/3,"F#");
    close(row(r,"A5",1).targetHz,880.,"A5");
    close(row(r,"E5",2).targetHz,660.,"E5");
    close(row(r,"G#",2).targetHz,825.,"G#");
    close(row(r,"B",2).targetHz,990.,"B");
    const auto &d=row(r,"D6",2);
    close(d.targetHz,1188.,"D6");
    require(d.relation.comma==parseLinkInput("81/80"),"D6 and D5 drift");
    close(pitchLinkCents(d.relation.comma),21.5062895967,"D syntonic comma");
    close(row(r,"return",3).targetHz,440.,"returned A");
    require(row(r,"return",3).relation.accumulated.factors.empty(),"D comma mislabeled as global drift");
    std::reverse(p.notes.begin(),p.notes.end());
    require(solve(p,s,ctx).layers==r.layers,"Container order changed the solution");
    applyAdaptive(p,r,440.);
    const auto again=solve(p,s,ctx);
    require(again.layers==r.layers,"Reanalysis accumulated tuning");
    std::cout<<"A-D-E7-A: D5 586.666667, D6 1188, D ratio 81/80, returned A4 440 Hz\n";
}
void fluidExample() {
    // 10/9 explicitly enables the complement 2 / (9/5). Hold D until
    // E7 is established, then release it before transitioning from E to A.
    Pattern p;
    p.notes={tone("A",69),tone("E",76),tone("D",74,1,2),
             tone("E5",76,2,2),tone("G#",80,2,2),tone("B",83,2,2),tone("a",69,4)};
    auto s=space("4/3,3/2,5/4,10/9,9/5");
    auto ctx=selectAll(p);
    auto r=solve(p,s,ctx);
    const auto &d=row(r,"D",2);
    close(d.targetHz,440.*4/3,"held D");
    require(d.relation.common && d.relation.anchor,"Common tone not used");
    const auto &e=row(r,"E5",2);
    close(e.targetHz,440.*4/3*10/9,"Fluid E");
    close(e.targetHz*9/5,d.targetHz*2,"Fluid dominant seventh");
    close(row(r,"G#",2).targetHz,e.targetHz*5/4,"Fluid G#");
    close(row(r,"B",2).targetHz,e.targetHz*3/2,"Fluid B");
    require(e.relation.comma==parseLinkInput("80/81"),"Opposite-direction drift");
    close(row(r,"a",4).targetHz,440.*80/81,"Fluid A");
    require(row(r,"a",4).relation.accumulated==parseLinkInput("80/81"),"Accumulated drift lost");
    require(row(r,"a",4).relation.comma.factors.empty(),"One comma counted twice on a transfer");
    std::cout<<"Fluid D held, E5 651.851852, A4 434.567901 Hz\n";
}
void triads() {
    Pattern p;
    p.notes={tone("C",60),tone("E",64),tone("G",67)};
    auto ctx=selectAll(p);
    auto s=space("5/4,81/64,6/5,3/2");
    const auto r=solve(p,s,ctx);
    require(row(r,"E").relation.interval==parseLinkInput("5/4") &&
            row(r,"G").relation.interval==parseLinkInput("3/2"),"Joint triad not 4:5:6");
    s.adaptive.anchor=AdaptiveAnchor::Manual;
    ctx.manual="G";
    const auto fixed=solve(p,s,ctx);
    require(row(fixed,"G").relation.anchor && row(fixed,"G").offset==0.,"Manual reference not pinned");
    close(row(fixed,"C").targetHz*1.5,row(fixed,"G").targetHz,"Manual inversion");
    s.adaptive.anchor=AdaptiveAnchor::Common;
    setPitchLink(p,"C","E",*parseLinkInput("81/64"),440.);
    setPitchLink(p,"E","G",*parseLinkInput("6/5"),440.);
    const auto before=p;
    s.adaptive.comma=AdaptiveComma::Offer;
    const auto conflict=solve(p,s,ctx);
    const auto &g=row(conflict,"G");
    require(g.relation.unresolved && g.offer && g.offer->correction==parseLinkInput("81/80") &&
            g.offer->residual==parseLinkInput("1/1"),"Manual path conflict not detected");
    applyAdaptive(p,conflict,440.);
    for(std::size_t i=0;i<p.notes.size();++i)require(p.notes[i].pitch==before.notes[i].pitch &&
        p.notes[i].pitchLinks==before.notes[i].pitchLinks && !adaptiveOffset(p.notes[i],0.),"Manual link changed");
    ctx.accepted.insert(g.decision);
    require(row(solve(p,s,ctx),"G").relation.compensated,"User choice not applied");
    std::cout<<"4:5:6, manual anchor and exact 81/80 conflict passed\n";
}
void sustained() {
    Pattern p;
    p.notes={tone("C",60),tone("E",64,0,2),tone("D",62,1)};
    auto &n=p.notes[1];
    n.pitchCurve={{{},10.,true},{1,15.,false}};
    const auto expression=n.pitchCurve;
    auto s=space("9/8,5/4");
    s.adaptive.anchor=AdaptiveAnchor::Bass;
    auto ctx=selectAll(p);
    const auto stable=solve(p,s,ctx);
    const auto from=1200.*std::log2(5./4.)-400.,to=1200.*std::log2(81./64.)-400.;
    close(row(stable,"E",1).offset,from,"Hold");
    s.adaptive.sustain=AdaptiveSustain::Instant;
    const auto instant=solve(p,s,ctx);
    close(row(instant,"E",1).offset,to,"Instant");
    auto stepped=p;
    applyAdaptive(stepped,instant,440.);
    close(adaptiveOffset(stepped.notes[1],.99999),from,"Premature retune");
    close(adaptiveOffset(stepped.notes[1],1.),to,"Missed exact transition");
    s.adaptive.sustain=AdaptiveSustain::Smooth;
    const auto smooth=solve(p,s,ctx);
    require(row(smooth,"E",1).transition,"Missing transition flag");
    auto adjusted=p;
    applyAdaptive(adjusted,smooth,440.);
    const auto &voice=adjusted.notes[1];
    require(voice.pitchCurve==expression,"Authored pitch changed");
    close(adaptiveOffset(voice,1.06),(from+to)*.5,"Smooth midpoint");
    close(soundingPitchOffset(voice,1.13,{}),to+15,"Expression overlay");
    const auto [head,tail]=splitRollNote(voice,1.06,440.);
    close(adaptiveOffset(head,1.06),adaptiveOffset(tail,0.),"Broken split");
    close(adaptiveOffset(tail,.10),to,"Split tail");
    std::uint64_t work=0;
    const auto full=compilePitchHistory(voice,ctx.tempo,440.,48000.,0,0,48000,0,work,{});
    const auto seek=compilePitchHistory(voice,ctx.tempo,440.,48000.,0,25440,48000,1.06,work,{});
    close(seek.at(25440,48000).hz,voice.pitch.hz(440.)*std::exp2((15.+(from+to)*.5)/1200.),"Seek tuning");
    close(full.at(30000,48000).hz,seek.at(30000,48000).hz,"Playback after seek");
    auto locked=ctx;locked.locked.insert("E");
    const auto held=solve(p,s,locked);
    close(row(held,"E",1).offset,0.,"Locked pitch moved");
    p.notes[1].duration=1;
    p.midiControls={{"pedal",0,"piano",0,64,127},{"release",2,"piano",0,64,0}};
    const auto pedal=solve(p,s,ctx);
    close(row(pedal,"E",1).offset,from,"Pedal tail must keep sounding without a new bend");
    p.midiControls[0].consumed=true;
    const auto released=solve(p,s,ctx);
    require(std::ranges::none_of(released.rows,[](const AdaptiveRow &r){return r.id=="E" && r.beat==Beat{1};}),
            "Consumed CC incorrectly prolonged the reference");
    std::cout<<"Hold, instant, smooth, expression, seek, split, locked note and pedal passed\n";
}

void projectAudio(const std::filesystem::path &out,const std::filesystem::path &sine) {
    std::filesystem::create_directories(out);
    Document d;
    d.channels.front().asset=pathToUtf8(sine);
    auto &p=d.patterns.front();
    p.notes={tone("A",69),tone("third",73,1)};
    const auto original=d;
    auto s=space("5/4");
    auto ctx=selectAll(p);
    ctx.locked.insert("A");
    ctx.ignored.insert({"A","third"});
    const auto r=solve(p,s,ctx);
    require(d==original,"Preview mutated playback");
    applyAdaptive(p,r,440.);
    auto tuned=d;
    const auto file=out/"adaptive.cwv";
    saveProject(d,file);
    const auto loaded=loadProject(file);
    require(loaded==tuned,"Adaptive data changed on disk");
    auto json=projectData(loaded,false);
    require(json["formatVersion"]==94 && projectData(original,false)["formatVersion"]<94 &&
            json.at("patterns")[0].at("adaptiveSettings").size()==1,"Version/recipe interning");
    require(readLinkRecipe(*p.notes[1].adaptive->recipe)==s && p.notes[0].adaptive->locked &&
            p.notes[0].adaptive->ignored==std::vector<std::string>{"third"},"Lost analysis inputs");
    auto edited=json;
    edited["patterns"][0]["notes"].erase(0);
    auto repaired=parseEditedProjectData(edited,d);
    require(repaired.patterns[0].notes[0].adaptive->relations[0].source.empty(),"Stale adaptive reference");
    for(int bad=0;bad<5;++bad) {
        auto broken=json;
        auto &layer=broken["patterns"][0]["notes"][1]["adaptiveJI"];
        if(bad==0)broken["formatVersion"]=93;
        if(bad==1)layer["relations"][0]["source"]="missing";
        if(bad==2)layer["relations"][0]["ratio"][0]="4/0";
        if(bad==3)layer["offsets"][0]["cents"]=1.e9;
        if(bad==4)layer["recipe"]=900u;
        bool rejected=false;
        try{parseProjectData(broken);}catch(const std::exception &){rejected=true;}
        require(rejected,"Invalid adaptive project accepted");
    }
    auto copied=p;
    auto ids=pasteNotes(copied,p.notes,"piano",Beat(3));
    require(copied.notes.back().adaptive->relations.front().source==ids.front(),"Copied source ID");
    ids=duplicateNotes(copied,{"A","third"},"piano");
    require(copied.notes.back().adaptive->relations.front().source==ids.front(),"Repeated source ID");
    renewPatternIds(copied);
    validateAdaptive(copied,440.);
    require(copied.notes.back().adaptive->relations.front().source==copied.notes[copied.notes.size()-2].id,"Clone source ID");
    changeAdaptive(p,ctx.selected,AdaptiveAction::Disable,440.);
    close(adaptiveOffset(p.notes[1],0.),0.,"Disable");
    changeAdaptive(p,ctx.selected,AdaptiveAction::Enable,440.);
    require(d==tuned,"Re-enable changed tuning");
    changeAdaptive(p,ctx.selected,AdaptiveAction::Clear,440.);
    require(d==original,"Clear changed base");
    History history;
    history.commit(original,tuned);
    require(history.undo(tuned) && tuned==original && history.redo(tuned) && tuned==loaded,"Undo/redo");
    for(int cycle=0;cycle<2;++cycle) {
        const auto plan=compilePlayback(loaded,48000.);
        std::vector<double> all;
        for(const auto &e:plan.events)if(e.on && !e.pitch)all.push_back(e.hz);
        require(all.size()==2,"Missing onset");
        close(all[0],440.,"Compiled A");
        close(all[1],550.,"Compiled C#");
    }
    const auto render=[&](const Document &doc) {
        const auto path=out/("aji-"+newId()+".wav");
        exportWav(doc,sine,path,48000.,nullptr,0.);
        auto audio=SampleAsset::load(path);
        std::filesystem::remove(path);
        return audio;
    };
    const auto audio=render(loaded);
    const auto frequency=[](std::span<const float> samples) {
        require(samples.size()>=2*48000,"Truncated test render");
        double first=0.,last=0.;
        int count=0;
        for(auto i=34001;i<47000;++i) {
            const auto a=samples[2*(i-1)],b=samples[2*i];
            if(a>=0 || b<0)continue;
            last=double(i-1)-double(a)/(double(b)-a);
            if(!count)first=last;
            ++count;
        }
        require(count>30,"Silent adaptive render");
        return 48000.*(count-1)/(last-first);
    };
    const auto playback=[&](const Document &doc) {
        auto engine=std::make_unique<AudioEngine>();
        engine->prepare(doc,sine,48000.);
        std::vector<float> samples(2*48000);
        // Deliberately do not align the device block to the second onset.
        for(unsigned i=0;i<48000;i+=127)
            engine->process(samples.data()+2*i,std::min(127u,48000u-i));
        require(!engine->takePluginProcessingError(),"Adaptive playback failed");
        return frequency(samples);
    };
    const auto live=playback(loaded),offline=frequency(audio.stereo);
    const auto dry=playback(original);
    std::cout<<std::setprecision(10)<<"Calibrated SF2 target 550 Hz, engine "<<live
             <<" Hz, WAV "<<offline<<" Hz, dry "<<dry<<" Hz\n";
    require(std::abs(hzToCents(offline,550.))<.1 && std::abs(hzToCents(live,550.))<.1 &&
            std::abs(hzToCents(offline,live))<.02 && std::abs(hzToCents(dry,440.*std::exp2(4./12.)))<.1,
            "Adaptive live or offline waveform out of tune");
    // User example: Gb4 -> A4 at 25/21, fixed into the base or kept as an
    // independent tuning layer. Measure the sample output of both forms.
    auto pair=original;
    auto &part=pair.patterns.front();
    part.notes={tone("Gb",66),tone("A",69,1)};
    part.notes[1].pitch={PitchBinding::AbsoluteHz,440.,Ratio{"1","1"}};
    const auto raw=pair;
    LinkSnapSettings ratioSpace;
    ratioSpace.adaptiveMode=true;
    ratioSpace.ratios=false;
    ratioSpace.primeEnabled=true;
    ratioSpace.prime="7";
    auto trial=solve(part,ratioSpace,selectAll(part));
    require(trial.rows.at(1).relation.sources==LinkPrime &&
            trial.rows.at(1).relation.interval==parseLinkInput("25/21"),"7-limit did not select 25/21");
    const double sourceHz=part.notes[0].pitch.hz(440.),expected=sourceHz*25./21.;
    close(trial.rows.at(1).sourceHz,sourceHz,"Actual source");
    close(trial.rows.at(1).offset,1.84652039515734,"A4 initial offset");
    auto regular=pair;
    applyAdaptive(regular.patterns.front(),trial,440.);
    stageAdaptiveBase(part,trial,1,AdaptiveBaseAction::WriteRatio,440.);
    require(pair==raw && trial.rows[1].offset==0. && trial.layers.at("A")->offsets.front().cents==0.,
            "Preview leaked to the score or retained a duplicate tuning");
    close(trial.baseEdits.at("A").value,expected,"Full precision, not displayed cents");
    applyAdaptive(part,trial,440.);
    reconcileAdaptive(part,raw.patterns.front(),440.);
    const auto &written=part.notes[1];
    require(written.adaptive && written.adaptive->originalPitch==raw.patterns.front().notes[1].pitch &&
            written.adaptive->relations.front().interval==parseLinkInput("25/21") &&
            written.pitchLinks.empty() && !written.pitch.exactRatio && !adaptiveOffset(written,0.),
            "Exact relationship or original pitch lost on write");
    close(written.pitch.hz(440.)/sourceHz,25./21.,"Base frequency ratio");
    const auto writtenPath=out/"write-ratio.cwv";
    saveProject(pair,writtenPath);
    auto reopened=loadProject(writtenPath);
    const auto v95=projectData(pair,false);
    require(reopened==pair && v95.at("formatVersion")==95,"Lost written base on reload");
    for(int error=0;error<3;++error) {
        auto invalid=v95;
        auto &old=invalid["patterns"][0]["notes"][1]["adaptiveJI"]["originalPitch"];
        if(error==0)invalid["formatVersion"]=94;
        if(error==1)old["value"]=-1.;
        if(error==2)old["ratio"]["d"]="0";
        bool failed=false;
        try{parseProjectData(invalid);}catch(const std::exception &){failed=true;}
        require(failed,"Invalid restorable pitch accepted");
    }
    auto &after=reopened.patterns.front();
    // After reopening, the original reference need not be selected again.
    AdaptiveContext single;
    single.selected={"A"};
    auto reset=solve(after,ratioSpace,single);
    stageAdaptiveBase(after,reset,0,AdaptiveBaseAction::Restore,440.);
    require(reopened==pair,"Restore mutated preview source");
    applyAdaptive(after,reset,440.);
    require(after.notes[1]==raw.patterns.front().notes[1] && after.notes[0]==part.notes[0],
            "Restore failed to recover just the target");
    History writeHistory;
    writeHistory.commit(raw,pair);
    writeHistory.commit(pair,reopened);
    auto action=reopened;
    require(writeHistory.undo(action) && action==pair && writeHistory.undo(action) && action==raw &&
            writeHistory.redo(action) && action==pair && writeHistory.redo(action) && action==reopened,
            "Ratio write or restore was not one undo step");
    const auto liveBase=playback(pair),liveLayer=playback(regular),liveReset=playback(reopened);
    const auto wavBase=frequency(render(pair).stereo),wavLayer=frequency(render(regular).stereo);
    const auto wavReset=frequency(render(reopened).stereo);
    std::cout<<"25/21: base "<<written.pitch.hz(440.)<<" Hz, offset "<<adaptiveOffset(written,0.)
             <<" cents, playback "<<liveBase<<", layer "<<liveLayer<<", WAV "<<wavBase
             <<", layer WAV "<<wavLayer<<". Restored playback "<<liveReset<<", WAV "<<wavReset<<" Hz\n";
    require(std::abs(hzToCents(liveBase,expected))<.1 && std::abs(hzToCents(wavBase,liveBase))<.02 &&
            std::abs(hzToCents(liveBase,liveLayer))<.02 && std::abs(hzToCents(wavBase,wavLayer))<.02 &&
            std::abs(hzToCents(liveReset,440.))<.1 &&
            std::abs(hzToCents(liveReset,wavReset))<.02,"Written ratio or restored waveform incorrect");
    std::cout<<"Project round-trip, undo, copy/paste, duplicate, clone, delete and malformed data passed\n";
}
void corrections() {
    // A -> D -> E -> D': 4/3, 9/8, 9/5. Replacing only the last leg
    // with 16/9 returns to the first D. Both are explicitly authorized.
    Pattern p;
    p.notes={tone("a",69),tone("d",74,1),tone("e",76,2),tone("d2",86,3)};
    auto ctx=selectAll(p);
    auto s=space("4/3,9/8,9/5,16/9");
    s.adaptive.anchor=AdaptiveAnchor::Bass;
    s.adaptive.pitchWeight=0.;
    s.adaptive.heightWeight=8.;
    auto last=[&] {return row(solve(p,s,ctx),"d2",3);};
    const auto raw=last();
    require(!raw.offer && raw.relation.comma==parseLinkInput("81/80"),"Preserve generated a correction");
    s.adaptive.comma=AdaptiveComma::Offer;
    const auto offer=last();
    require(offer.offer && !offer.blocked && !offer.relation.compensated &&
            offer.offer->correction==parseLinkInput("80/81") && offer.offer->result==parseLinkInput("16/9") &&
            offer.offer->residual==parseLinkInput("1/1"),"Missing exact drift offer");
    close(offer.targetHz,1188.,"Offer retuned before confirmation");
    ctx.accepted.insert(offer.decision);
    auto check=[&] {
        const auto v=last();
        require(v.relation.compensated && v.relation.interval.factors==std::vector<TuningRatio>{{9,5},{80,81}} &&
                v.relation.accumulated.factors.empty(),"Compensation not retained as a product");
        close(v.targetHz,440.*8/3,"Wrong corrected return");
    };
    check();
    ctx.accepted.clear();
    s.adaptive.comma=AdaptiveComma::Auto;
    check();
    s.adaptive.comma=AdaptiveComma::Limit;
    s.adaptive.maxDrift=22.;close(last().targetHz,1188.,"Compensated below drift limit");
    s.adaptive.maxDrift=21.;check();
    s.custom="4/3,9/8,9/5";
    auto blocked=last();
    require(blocked.blocked && blocked.relation.unresolved && blocked.offer &&
            !blocked.relation.compensated,"Auto correction exceeded the allowed space");
    close(blocked.targetHz,1188.,"Out-of-space automatic correction");
    s.maxComma="20";
    const auto limited=last();
    require(limited.blocked && limited.relation.unresolved && !limited.offer,
            "Exceeded maximum must be reported");
    s.maxComma="0";s.adaptive.comma=AdaptiveComma::Preserve;
    p.notes.back().pitch=Pitch::relative(1700.1);
    const auto free=last();
    require(free.uncertain && free.relation.comma.factors.empty() && free.relation.accumulated.factors.empty(),
            "Free pitch close to a grid degree was mistaken for an intended return");
    p.notes.back()=tone("d2",86,3);
    p.notes.back().start=Beat(20);
    auto afterRest=row(solve(p,s,ctx),"d2",20);
    require(afterRest.source.empty() && afterRest.offset==0 && afterRest.relation.comma.factors.empty(),
            "An expired anchor was refreshed by the next onset");
    s.adaptive.memoryBeats=18.;
    afterRest=row(solve(p,s,ctx),"d2",20);
    close(afterRest.targetHz,1188.,"Memory boundary rejected");
    std::cout<<"Preserve, offer, accepted, automatic, limited, blocked and unrelated-pitch cases passed\n";
}
void spaces() {
    Pattern p;
    p.notes={tone("a",69),tone("e",76)};
    auto ctx=selectAll(p);
    const auto from=[&](LinkSnapSettings s,unsigned source,TuningRatio r) {
        const auto v=row(solve(p,s,ctx),"e");
        require((v.relation.sources&source) && !v.relation.unresolved &&
                v.relation.interval==PitchLinkInterval{{r}},"Rule "+std::to_string(source)+" failed for "+linkInput({{r}})+", got "+
                linkInput(v.relation.interval)+" ("+v.reason+")");
    };
    LinkSnapSettings s;
    s.ratios=false;s.primeEnabled=true;
    for(auto cap:{"3","5","7"}) {
        s.prime=cap;
        from(s,LinkPrime,{3,2});
    }
    p.notes[1]=tone("e",79);
    from(s,LinkPrime,{16,9}); // nearer to the 1000-cent input at the default weight
    p.notes[1].pitch={PitchBinding::AbsoluteHz,770.,{}};
    from(s,LinkPrime,{7,4});
    s.primeEnabled=false;s.subgroupEnabled=true;s.subgroup="2.3.7";
    from(s,LinkSubgroup,{7,4});
    s.subgroupEnabled=false;s.oddEnabled=true;s.odd="9";
    p.notes[1]=tone("e",71);
    from(s,LinkOdd,{9,8});
    s.oddEnabled=false;s.powersEnabled=true;s.generators={{"5/4","1","2","1"}};
    p.notes[1]=tone("e",73);
    from(s,LinkPowers,{5,4});
    s.powersEnabled=false;s.cents=true;
    const auto noRatios=analyzeAdaptive(p,ctx,buildLinkSnap(s));
    require(!noRatios.applicable() && noRatios.layers.empty() && !noRatios.error.empty(),"Cent grid fabricated exact JI");
    s.cents=false;s.recentEnabled=true;
    const auto ratio=*parseLinkInput("5/4");
    const LinkCandidate recent[]={{pitchLinkCents(ratio),ratio,LinkRecent}};
    require(row(analyzeAdaptive(p,ctx,buildLinkSnap(s),recent),"e").relation.sources==LinkRecent,
            "Explicit recent interval not used");
    s.recentEnabled=false;s.markers=true;
    PatternPitchGrid grid;
    grid.scale.rootCents=0.;grid.scale.mode="just";grid.scale.intervals={"5/4","3/1"};
    ctx.markers.push_back(Marker{.id="tritave",.type="scale",.scaleGrid=grid,.scaleSnap=true});
    from(s,LinkScaleMarker,{5,4});
    p.notes[1].pitch={PitchBinding::AbsoluteHz,1650.,{}};
    from(s,LinkScaleMarker,{15,4});
    for(auto shape:{ScaleStructure::Aperiodic,ScaleStructure::Finite}) {
        auto &set=ctx.markers.front().scaleGrid->scale;
        set.structure=shape;set.pitchIds={1,2,3};
        require(row(solve(p,s,ctx),"e").relation.unresolved,"An unbounded period was invented");
        p.notes[1].pitch={PitchBinding::AbsoluteHz,1320.,{}};
        from(s,LinkScaleMarker,{3,1});
        p.notes[1].pitch={PitchBinding::AbsoluteHz,1650.,{}};
    }
    ctx.markers.front().scaleGrid=grid;
    p.notes[1]=tone("e",73);
    p.notes.push_back(tone("a2",69,1));p.notes.push_back(tone("e2",73,1));
    ctx.selected.insert(ctx.selected.end(),{"a2","e2"});
    grid.scale.intervals={"81/64","2/1"};
    ctx.markers.push_back(Marker{.id="fifths",.type="scale",.at=1,.scaleGrid=grid,.scaleSnap=true});
    const auto change=solve(p,s,ctx);
    const auto &e2=row(change,"e2",1);
    require(row(change,"e").relation.interval==parseLinkInput("5/4") &&
            e2.relation.interval==parseLinkInput("81/64") && e2.marker=="fifths" &&
            e2.relation.comma.factors.empty(),"Tuning marker change was mistaken for a comma");
    std::cout<<"Prime, odd, subgroup, generators, recent, tritave, finite sets and marker changes passed\n";
}
void contextEdges(const std::filesystem::path &out) {
    Pattern p;
    p.notes={tone("b",60),tone("a",60),tone("silent",52),tone("muted",48)};
    p.notes[2].velocity=0.;p.notes[3].muted=true;
    auto s=space("1/1,3/2,5/4");
    auto ctx=selectAll(p);
    auto r=solve(p,s,ctx);
    require(r.rows.size()==2 && row(r,"a").relation.anchor && !row(r,"b").relation.anchor,
            "Stable ID tie-break or muted-note exclusion");
    ctx.selected={"b"};
    const auto single=solve(p,s,ctx);
    require(single.rows.size()==1 && single.rows[0].offset==0,"Single note changed");
    ctx.selected.clear();
    require(!analyzeAdaptive(p,ctx,buildLinkSnap(s)).applicable(),"Empty selection retuned pattern");

    p.notes={tone("bass",64),tone("upper",67),tone("top",72),tone("ext",76),tone("wide",79)};
    ctx=selectAll(p);s=space("6/5,8/5,2/1,12/5");
    r=solve(p,s,ctx);
    require(!r.unresolved && r.rows.size()==5 && row(r,"bass").relation.anchor,"Inverted five-voice chord");
    close(row(r,"wide").targetHz,row(r,"bass").targetHz*12/5,"Compound interval folded");
    ctx.ignored.emplace("upper","bass");
    require(row(solve(p,s,ctx),"upper").relation.unresolved,"Ignored relationship still used");
    ctx.budget=1;
    const auto exhausted=analyzeAdaptive(p,ctx,buildLinkSnap(s));
    require(!exhausted.applicable() && exhausted.rows.empty() && exhausted.layers.empty() &&
            exhausted.error=="Adaptive search budget exhausted.","Partial solution after budget exhaustion");
    std::stop_source cancel;
    cancel.request_stop();
    const auto stopped=analyzeAdaptive(p,ctx,buildLinkSnap(s),{},cancel.get_token());
    require(stopped.cancelled && !stopped.applicable() && stopped.rows.empty(),"Cancellation ignored");
    p.notes={tone("C",60,0,2),tone("E",64,0,2),tone("G",67,1)};
    s=space("5/4,3/2,6/5");
    ctx=selectAll(p);
    ctx.locked.insert("E");
    r=solve(p,s,ctx);
    require(row(r,"E",1).relation.anchor && row(r,"C",1).relation.common &&
            row(r,"E",1).offset==0 && row(r,"C",1).offset==0,"Multiple common tones or lock moved");
    ctx.locked.clear();
    r=solve(p,s,ctx);
    p.notes.pop_back();
    const auto unchanged=p;
    bool refused=false;
    try {applyAdaptive(p,r,440.);}catch(const std::invalid_argument &){refused=true;}
    require(refused && p==unchanged,"Partial transaction applied after deleting a note");
    p.notes={tone("C",60),tone("E",64)};
    ctx=selectAll(p);r=solve(p,s,ctx);applyAdaptive(p,r,440.);
    const auto original=p;
    p.notes[1].start=2;
    reconcileAdaptive(p,original,440.);
    require(p.notes[1].adaptive->relations[0].source.empty(),"Moved note kept stale explanation");
    p=original;
    p.notes[0].pitch=Pitch::relative(-800.);
    p.notes[1].pitch=Pitch::relative(-400.);
    reconcileAdaptive(p,original,440.);
    require(p.notes[1].adaptive->relations[0].source=="C","Together-transposed relationship lost");
    p=original;
    const auto eHz=row(r,"E").targetHz;
    convertAdaptive(p,row(r,"E"),440.);
    require(!p.notes[1].adaptive && p.notes[1].pitchLinks.size()==1 &&
            p.notes[1].pitchLinks[0].interval==parseLinkInput("5/4"),"Conversion missed exact manual link");
    close(p.notes[1].pitch.hz(440.),eHz,"Conversion changed sounding pitch");
    p.notes[1].start=12;
    p.notes.push_back(tone("other",68,12));
    s.adaptive.resetDisconnected=true;
    s.adaptive.memoryBeats=0;
    r=solve(p,s,selectAll(p));
    require(row(r,"E",12).relation.sources==LinkExistingPath && row(r,"other",12).relation.anchor &&
            row(r,"other",12).source.empty(),"Silence separated a manual component or joined a separate group");
    ctx=selectAll(p);ctx.selected.erase(ctx.selected.begin());
    s.adaptive.resetDisconnected=false;
    close(row(solve(p,s,ctx),"E",12).offset,0.,"External manual source moved");
    setPitchLink(p,"C","E",{{},399.125},440.);
    auto mixed=solve(p,s,selectAll(p));
    const auto &measured=row(mixed,"E",12);
    require(measured.uncertain && measured.relation.interval.factors.empty() &&
            measured.relation.comma.factors.empty(),"Manual cents presented as exact JI");
    s.adaptive.comma=AdaptiveComma::Limit;
    s.adaptive.maxDrift=1.25;
    s.adaptive.anchors=false;s.adaptive.links=false;s.adaptive.offsets=false;
    s.adaptive.stability=7.;s.adaptive.pulse=false;s.adaptive.sustain=AdaptiveSustain::Smooth;
    const auto preset=out/"adaptive-links.json";
    saveLinkSnap(preset,s);
    require(loadLinkSnap(preset).settings==s,"Adaptive choices lost on preset import");
    s.adaptive.maxShift=std::numeric_limits<double>::infinity();
    refused=false;
    try{buildLinkSnap(s);}catch(const std::invalid_argument &){refused=true;}
    require(refused,"Non-finite search parameter");
    std::cout<<"Selection, rest, lock, ignored, conversion, settings, atomic refusal and budget passed\n";
}
void playbackEdges() {
    Document doc;
    auto &p=doc.patterns.front();
    p.notes={tone("A",69),tone("C#",73,1)};
    auto s=space("5/4");
    const auto ctx=selectAll(p);
    applyAdaptive(p,solve(p,s,ctx),440.);
    auto &clip=doc.clips.front();
    clip.loopLength=2;clip.repeat=true;clip.length=6;
    const auto full=compilePlayback(doc,48000.);
    int count=0;
    for(const auto &e:full.events)if(e.on && !e.pitch) {
        close(e.hz,count%2?550.:440.,"Loop changed pitch");
        ++count;
    }
    require(count==6,"Loop did not replay the notes");
    clip.repeat=false;clip.length=Beat(1,2);clip.sourceOffset=Beat(5,4);
    const auto cropped=compilePlayback(doc,48000.);
    require(std::ranges::any_of(cropped.events,[](const auto &e){return e.on && !e.pitch && std::abs(e.hz-550.)<1.e-7;}),
            "Cropped clip lost tuning");
    auto n=tone("A",69);
    auto change=std::make_shared<AdaptiveTuning>();
    const Beat step{1,13};
    change->offsets={{{},0.,true},{step,23.,true}};
    n.adaptive.data=change;
    n.pitchCurve={{{},0.,true},{step,-6.,true}};
    std::uint64_t work=0;
    constexpr int sample=1846; // (24000 / 13) rounds down to this sample.
    const auto plan=compilePitchHistory(n,ctx.tempo,440.,48000.,0,0,24000,0,work,{});
    close(plan.at(sample-1,48000.).hz,440.,"Transition too early");
    close(plan.at(sample,48000.).hz,440.*std::exp2(17./1200.),"Transition absent");
    const auto seek=compilePitchHistory(n,ctx.tempo,440.,48000.,0,sample,24000,sample/24000.,work,{});
    close(seek.at(sample,48000.).hz,plan.at(sample,48000.).hz,"Seek overwrote rounded pitch step");
    close(seek.at(23000,48000.).hz,plan.at(23000,48000.).hz,"Rounded step lost after seek");
    std::cout<<"Repeated clips, cropped source and sample-aligned expressions passed\n";
}
void pedalAndEndpointTests() {
    Pattern p;
    p.notes={tone("early",60),tone("late",64,Beat(3,4),Beat(1,4)),tone("next",67,1,2)};
    auto ctx=selectAll(p);
    auto rules=space("5/4,3/2,6/5");
    p.midiControls={{"latch",{1,2},"piano",0,66,127},{"again",{7,8},"piano",0,66,127},
                    {"up",2,"piano",0,66,0}};
    const auto has=[&](const AdaptiveResult &r,std::string_view id,Beat beat) {
        return std::ranges::any_of(r.rows,[&](const auto &v){return v.id==id && v.beat==beat;});
    };
    auto result=solve(p,rules,ctx);
    require(has(result,"early",1) && !has(result,"late",1) && !has(result,"early",2),
            "Sostenuto captured a key that was not down");
    p.midiControls.push_back({"sustain",Beat(3,2),"piano",0,64,127});
    p.midiControls.push_back({"reset",Beat(5,2),"piano",0,121,0});
    p.notes.push_back(tone("probe",69,2));
    ctx=selectAll(p);
    result=solve(p,rules,ctx);
    require(has(result,"early",2) && !has(result,"early",Beat(5,2)),
            "Sustain did not take over the latched voice or controller reset was lost");
    p.midiControls.push_back({"kill",Beat(5,4),"piano",0,120,0});
    result=solve(p,rules,ctx);
    require(!has(result,"early",2) && !has(result,"next",2),"All Sound Off kept notes in the context");
    p.midiControls.clear();
    ctx.tempoOrigin=4.;
    ctx.pedals={{.id="damper",.channelId="piano",.parameter="pedal:sustain",
                 .points={{"up",4,0.},{"down",5,1.},{"release",6,0.}}}};
    result=solve(p,rules,ctx);
    require(has(result,"early",1) && has(result,"late",1) && !has(result,"early",2),
            "Arrangement pedal context was not mapped to local beats");
    ctx.pedals.front().enabled=false;
    require(!has(solve(p,rules,ctx),"early",1),"Disabled pedal held a note");
    p.midiCaptureId="take";
    p.midiControls={{"latch",0,"piano",0,66,127},{"up",2,"piano",0,66,0}};
    p.midiControls[0].order=5;
    auto &n=p.notes.front();n.midiOrder=3;n.midiCaptureId="take";
    require(has(solve(p,rules,ctx),"early",1),"Capture order at Note On lost");
    n.midiOrder=7;
    require(!has(solve(p,rules,ctx),"early",1),"Later onset was captured by earlier CC66");

    p={};p.notes={tone("from",60,0,2),tone("to",67,2)};
    setPitchLink(p,"from","to",*parseLinkInput("3/2"),440.,{true,false});
    auto setCurve=[](Note &n,double atStart,double atEnd) {
        auto data=std::make_shared<AdaptiveTuning>();
        data->offsets={{{},atStart,true},{1,atEnd,true}};
        n.adaptive.data=std::move(data);
    };
    setCurve(p.notes[0],-4.,8.);setCurve(p.notes[1],8.,8.);
    ctx=selectAll(p);ctx.selected={"to"};
    result=solve(p,rules,ctx);
    close(row(result,"to",2).offset,8.,"External tail was checked at the attack");
    auto before=p;
    applyAdaptive(p,result,440.);
    require(p.notes.front()==before.notes.front(),"Applying moved an external endpoint");
    before=p;
    for(int change=0;change<4;++change) {
        p=before;
        auto &moved=p.notes.back();
        if(change==0)moved.start=4;
        if(change==1)moved.duration=4;
        if(change==2)moved.muted=true;
        if(change==3)moved.pitch=Pitch::relative(377.);
        bool rejected=false;
        const auto snapshot=p;
        try{applyAdaptive(p,result,440.);}catch(const std::invalid_argument &){rejected=true;}
        require(rejected && p==snapshot,"Stale selection applied after note edit");
    }
    std::cout<<"Sostenuto, sustain hand-off, release order, automation, CC120/121, tail and stale edit passed\n";
}
void longReturns() {
    // 9/8 * 9/5 advances by one octave and one syntonic comma. Count it
    // once per turn, not once more on each intervening inherited E.
    Pattern p;
    p.notes={tone("D",62),tone("E",64,1),tone("D1",74,2),tone("E1",76,3),
             tone("D2",86,4),tone("E2",88,5),tone("D3",98,6)};
    auto s=space("9/8,9/5");
    s.adaptive.anchor=AdaptiveAnchor::Bass;
    s.adaptive.maxShift=100.;
    const auto r=solve(p,s,selectAll(p));
    require(row(r,"D1",2).relation.comma==parseLinkInput("81/80") &&
            row(r,"D2",4).relation.comma==parseLinkInput("81/80") &&
            row(r,"D3",6).relation.comma==parseLinkInput("81/80") &&
            row(r,"D3",6).relation.accumulated==parseLinkInput("531441/512000") &&
            row(r,"E1",3).relation.comma.factors.empty() &&
            row(r,"E2",5).relation.comma.factors.empty(),"Inherited drift was lost or counted twice");
    // A different second leg gives a marvel comma. Retracing the path
    // must undo both increments, including their signs, without rounding.
    p.notes={tone("a",57),tone("b",59,1),tone("a1",69,2),tone("c#",73,3),tone("a2",81,4),
             tone("backC",73,5),tone("backA1",69,6),tone("backB",59,7),tone("backA",57,8)};
    s.custom="9/8,9/5,5/4,45/28";
    const auto mixed=solve(p,s,selectAll(p));
    require(row(mixed,"a2",4).relation.comma==parseLinkInput("225/224") &&
            row(mixed,"a2",4).relation.accumulated==parseLinkInput("3645/3584") &&
            row(mixed,"backA1",6).relation.accumulated==parseLinkInput("81/80") &&
            row(mixed,"backA",8).relation.accumulated.factors.empty(),"Mixed comma pump or cancellation");
    // A locked 12-EDO major third cannot be called pure merely because both
    // notes are still sounding at the next onset.
    p.notes={tone("C",60,0,2),tone("E",64,0,2),tone("G",67,1)};
    s=space("5/4,3/2,6/5");
    auto context=selectAll(p);
    context.locked.insert("E");
    const auto held=solve(p,s,context);
    require(row(held,"C",1).relation.unresolved && row(held,"C",1).offset==0. &&
            row(held,"E",1).offset==0.,"Incompatible held pitches silently presented as solved");
    s.adaptive.sustain=AdaptiveSustain::Instant;
    const auto instant=solve(p,s,context);
    require(!row(instant,"C",1).relation.unresolved && row(instant,"E",1).offset==0.,
            "Unlocked voice could not move around a locked common tone");
    close(row(instant,"C",1).targetHz*5/4,row(instant,"E",1).targetHz,"Held voice was not retuned");
    s.adaptive.sustain=AdaptiveSustain::Smooth;
    const auto smooth=solve(p,s,context);
    require(row(smooth,"C",1).transition && row(smooth,"E",1).offset==0.,"Missing smooth common-tone change");
}
void slidePlayback() {
    Pattern p;
    p.notes={tone("lead",69),tone("target",73,Beat(2))};
    auto &a=p.notes[0],&b=p.notes[1];
    a.slide=NoteSlide{"target",AutomationShape::Linear};
    a.glideBeats=.5;
    a.glideCents=20;
    a.pitchCurve={{{},10.,true}};
    b.pitchCurve={{{},-5.,true}};
    const auto clean=p;
    auto ctx=selectAll(p);
    applyAdaptive(p,solve(p,space("5/4"),ctx),440.);
    const auto third=1200.*std::log2(1.25);
    require(p.notes[0].slide==clean.notes[0].slide && p.notes[1].pitchCurve==clean.notes[1].pitchCurve,
            "Analysis overwrote an authored slide");
    auto projected=p;
    bakeNoteSlides(projected,440.);
    require(projected.notes.size()==2 && projected.notes.back().velocity==0 &&
            projected.notes.front().duration==Beat(3),"Slide chain not merged");
    const auto &voice=projected.notes.front();
    const auto cents=[&](double t){return soundingPitchOffset(voice,t,{});};
    close(cents(.25),20.,"Glide/bend changed before the slide");
    close(cents(1.),30.,"Slide onset");
    close(cents(1.5),(30.+third-5.)*.5,"Double-counted tuning on slide");
    close(cents(2.5),third-5.,"Slide destination");
    auto stepped=p;
    stepped.notes[0].pitchCurve.push_back({Beat(1,4),-5.,true});
    bakeNoteSlides(stepped,440.);
    const auto &held=stepped.notes.front();
    close(soundingPitchOffset(held,.125,{}),15.,"Step flattened preceding glide");
    close(soundingPitchOffset(held,.25,{}),5.,"Authored bend jump shifted");
    close(soundingPitchOffset(held,.375,{}),10.,"Step flattened following glide");
    close(soundingPitchOffset(held,1.5,{}),(15.+third-5.)*.5,"Slide across held bend");
    changeAdaptive(p,ctx.selected,AdaptiveAction::Disable,440.);
    bakeNoteSlides(p,440.);
    close(soundingPitchOffset(p.notes.front(),2.5,{}),395.,"Disable damaged authored bend");
    std::cout<<"Linear slide, glide, pitch curve and independent tuning layer passed\n";
}
void basePitchEdits() {
    Pattern p;
    p.notes={tone("root",69),tone("b",73,1),tone("c",77,2)};
    p.notes[1].pitchCurve={{{},-3.,false},{Beat(1),17.,true}};
    p.notes[1].glideCents=28.;
    const auto original=p;
    auto s=space("5/4");
    s.adaptive.anchor=AdaptiveAnchor::Bass;
    const auto ctx=selectAll(p);
    auto result=solve(p,s,ctx);
    close(result.rows.at(2).sourceHz,550.,"Unrounded adjusted source");
    const auto write=AdaptiveBaseAction::WriteRatio;
    const auto restore=AdaptiveBaseAction::Restore;
    stageAdaptiveBase(p,result,2,write,440.);
    stageAdaptiveBase(p,result,1,write,440.);
    applyAdaptive(p,result,440.);
    reconcileAdaptive(p,original,440.);
    require(p.notes[1].pitch.binding==PitchBinding::RelativeToReference &&
            p.notes[1].glideCents==28. && p.notes[1].pitchCurve==original.notes[1].pitchCurve &&
            p.notes[2].adaptive->relations.at(0).source=="b","Base write overwrote binding, expression or source");
    close(p.notes[2].pitch.hz(440.),687.5,"Chained ratio");
    close(p.notes[2].pitch.hz(432.),675.,"Reference changed after write");
    close(soundingPitchOffset(p.notes[1],.5,{}),21.,"Bend plus glide after write");
    const auto tuned=p;
    auto fresh=solve(p,s,ctx);
    stageAdaptiveBase(p,fresh,1,restore,440.);
    applyAdaptive(p,fresh,440.);
    require(p.notes[1]==original.notes[1] && p.notes[2].pitch==tuned.notes[2].pitch &&
            p.notes[2].adaptive->relations.front().unresolved &&
            p.notes[2].adaptive->relations.front().source.empty(),
            "Restore retuned a child or left a misleading automatic edge");
    changeAdaptive(p,ctx.selected,AdaptiveAction::Clear,440.);
    require(p==original,"Clear lost a written base");
    const auto refused=[&](const Pattern &pattern,AdaptiveResult r) {
        const auto before=r.layers;
        try {stageAdaptiveBase(pattern,r,1,write,440.);}
        catch(const std::invalid_argument &) {
            require(r.baseEdits.empty() && r.layers==before,"Partial base write on refusal");
            return;
        }
        throw std::runtime_error("Unsafe single-note pitch rewrite accepted");
    };
    auto locked=ctx;
    locked.locked.insert("b");
    refused(p,solve(p,s,locked));
    auto edited=p;
    auto prior=solve(p,s,ctx);
    edited.notes[1].pitch=Pitch::relative(373.);
    refused(edited,prior);
    auto manual=p;
    setPitchLink(manual,"root","b",*parseLinkInput("5/4"),440.);
    refused(manual,solve(manual,s,ctx));
    auto changed=std::make_shared<AdaptiveTuning>(*prior.layers.at("b").data);
    changed->offsets.push_back({Beat(1,2),23.,false});
    prior.layers.at("b").data=std::move(changed);
    refused(p,prior);
    std::cout<<"Static ratio writes preserve relative binding, chains and bends. Unsafe edits refused.\n";
}
}
int main(int argc,char **argv) try {
    adaptiveExample();
    fluidExample();
    triads();
    sustained();
    require(argc==3,"Missing test paths");
    projectAudio(argv[1],argv[2]);
    corrections();
    spaces();
    contextEdges(argv[1]);
    playbackEdges();
    pedalAndEndpointTests();
    longReturns();
    slidePlayback();
    basePitchEdits();
    return 0;
} catch(const std::exception &e) {
    std::cerr<<e.what()<<"\n";
    return 1;
}
