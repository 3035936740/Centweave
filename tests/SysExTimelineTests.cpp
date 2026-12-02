// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "engine/SysExTimeline.h"
#include "core/MidiSysExProject.h"
#include "engine/SysExDispatch.h"
#include <iostream>
#include <limits>
using namespace cw;
namespace {
void check(bool v,const char *s){if(!v)throw std::runtime_error(s);}
template<class F>void rejects(F f){bool failed=false;try{f();}catch(const std::exception &){failed=true;}check(failed,"Invalid timeline accepted");}
struct Sink final:IInstrument {
    bool supported=true;unsigned attempts=0,accepted=0,capacity=64;
    bool midiSysExTransportSupported()const override{return supported;}
    bool sendMidiSysExBatch(std::span<const MidiSysExView> batch)override{++attempts;if(accepted+batch.size()>capacity)return false;accepted+=unsigned(batch.size());return true;}
    bool noteOn(std::uint64_t,double,double)override{return false;}
    void noteOff(std::uint64_t)override{}
    void releaseAllNotes(std::uint64_t)override{}
    void silence()override{}
    void render(float *,int)override{}
    std::size_t logicalVoices()const override{return 0;}
};
Document fixture(){
    auto d=demoDocument();d.bpm=120;d.tempo.clear();d.channels.resize(1);d.patterns.resize(1);d.clips.resize(1);
    auto &p=d.patterns[0];p.notes.clear();p.midiControls.clear();p.midiSysEx.clear();p.midiCaptureId="take";
    auto add=[&](std::string id,Beat at,unsigned value,std::uint64_t order){p.midiSysEx.push_back({id,at,d.channels[0].id,{0xf0,0x7d,std::uint8_t(value),0xf7},order,at});};
    add("prefix-a",Beat(0),1,1);add("prefix-b",Beat(1,2),2,2);
    add("same-b",Beat(1),4,4);add("same-a",Beat(1),3,3);add("later",Beat(3,2),5,5);
    add("end",Beat(3),6,6);
    auto &c=d.clips[0];c.start=Beat(4);c.sourceOffset=Beat(1);c.length=Beat(5);c.loopLength=Beat(2);c.repeat=true;
    return d;
}
}
int main(){try{
    auto d=fixture();const auto original=d;
    auto plan=compileSysExTimeline(d,48000);
    check(d==original,"Compilation changed the document");
    check(plan.contexts.size()==3 && plan.sources.size()==5 && plan.events.size()==9,"Repeated Clip expansion or exclusive source end is wrong");
    for(unsigned cycle=0;cycle<3;++cycle){
        const auto &c=plan.contexts[cycle];check(c.cycle==cycle && c.prefixCount==2 && c.source.size()==5,"Source history was collapsed or repeated incorrectly");
        check(plan.sources[c.source[0]].id=="prefix-a" && plan.sources[c.source[1]].id=="prefix-b","Opaque prefix order changed");
        check(plan.sources[c.source[2]].id=="same-a" && plan.sources[c.source[3]].id=="same-b","Valid shared capture order was ignored");
        check(plan.history(cycle,1).size()==2 && plan.history(cycle,1,true).size()==4,"Seek inclusion boundary is wrong");
        check(plan.history(cycle,1.5).size()==4 && plan.history(cycle,1.5,true).size()==5,"Seek history lost intermediate commands");
        check(plan.history(cycle,c.sourceEnd,true).size()==5,"End boundary included an excluded command");
    }
    check(plan.events.front().frame==96000 && plan.events.front().beat==4,"Scheduled time does not use project tempo");
    check(plan.sources[plan.events[0].source].id=="same-a" && plan.sources[plan.events[1].source].id=="same-b","Scheduled same-frame commands reversed");
    {
        Sink sink;std::array<IInstrument *,3> targets{&sink,&sink,&sink};std::size_t cursor=0;
        check(dispatchSysExFrame(plan,targets,95999,cursor) && cursor==0 && !sink.attempts,"Future command was delivered early");
        check(!dispatchSysExFrame(plan,targets,96001,cursor) && cursor==0,"Skipped frame was silently chased");
        sink.supported=false;check(!dispatchSysExFrame(plan,targets,96000,cursor) && !sink.attempts,"Unsupported receiver was called");sink.supported=true;
        check(!dispatchSysExEvent(plan,plan.events[0],1,sink) && !sink.attempts,"Command delivered to another Clip context");
        auto bad=plan.events[0];bad.source=plan.sources.size();check(!dispatchSysExEvent(plan,bad,0,sink) && !sink.attempts,"Invalid source index reached receiver");
        targets[0]=nullptr;check(!dispatchSysExFrame(plan,targets,96000,cursor) && cursor==0,"Null receiver consumed command");targets[0]=&sink;
        sink.capacity=1;check(!dispatchSysExFrame(plan,targets,96000,cursor) && cursor==1 && sink.accepted==1 && sink.attempts==2,"Partial rejection lost accepted cursor or consumed rejected event");
        sink.capacity=64;check(dispatchSysExFrame(plan,targets,96000,cursor) && cursor==2 && sink.accepted==2 && sink.attempts==3,"Retry duplicated already accepted opaque command");
        auto corrupt=plan;corrupt.sources[0].bytes.back()=0x90;check(!dispatchSysExEvent(corrupt,SysExTimeline::Event{0,0,0,0},0,sink) && sink.attempts==3,"Corrupt payload reached receiver");
        cursor=plan.events.size()+1;check(!dispatchSysExFrame(plan,targets,96000,cursor),"Invalid cursor accepted");
    }
    d.patterns[0].midiSysEx[0].bytes[2]=99;d.patterns.clear();
    check(plan.sources[plan.contexts[0].source[0]].bytes[2]==1,"Compiled payload borrows document memory");
    d=original;d.patterns[0].midiSysEx[2].order=0;d.patterns[0].midiSysEx[2].orderAt=Beat();
    auto mixed=compileSysExTimeline(d,48000);check(mixed.sources[mixed.contexts[0].source[2]].id=="same-b","Ambiguous anchors did not retain stable source order");
    d=original;d.clips[0].length=Beat(9,4);auto partial=compileSysExTimeline(d,48000);
    check(partial.contexts.size()==2 && partial.contexts[1].source.size()==4 && partial.events.size()==5,"Partial last repeat leaked a later command");
    {
        auto fractions=fixture();
        auto &clip=fractions.clips[0];clip.start=Beat{};clip.sourceOffset=Beat(1,10);
        clip.loopLength=Beat(1,5);clip.length=Beat(1,2);
        auto &events=fractions.patterns[0].midiSysEx;events.clear();
        const auto &channel=fractions.channels[0].id;
        events.push_back({"before-partial-end",Beat(199999,1000000),channel,{0xf0,0x7d,1,0xf7}});
        events.push_back({"at-partial-end",Beat(1,5),channel,{0xf0,0x7d,2,0xf7}});
        events.push_back({"before-full-end",Beat(299999,1000000),channel,{0xf0,0x7d,3,0xf7}});
        events.push_back({"at-full-end",Beat(3,10),channel,{0xf0,0x7d,4,0xf7}});
        const auto timeline=compileSysExTimeline(fractions,48000);
        check(timeline.contexts.size()==3 && timeline.sources.size()==3 && timeline.events.size()==7,
              "Exclusive fractional SysEx Clip end leaked a message");
        const auto &last=timeline.contexts.back();
        check(last.source.size()==1 && timeline.sources[last.source.front()].id=="before-partial-end",
              "Partial fractional SysEx repetition used the wrong end boundary");
        events.erase(events.begin());
        const auto sparse=compileSysExTimeline(fractions,48000,{},SysExTimelineLimits{2,4});
        check(sparse.contexts.size()==2 && sparse.events.size()==4 && sparse.contexts.back().cycle==1,
              "Empty partial repetition consumed SysEx context capacity");
        check(sparse.events.back().context==1 && sparse.sources.size()==2,
              "Skipping an empty repetition broke active context or source indices");
        clip.repeat=false;clip.length=Beat(1,5);
        const auto single=compileSysExTimeline(fractions,48000);
        check(single.events.size()==2 && single.sources.back().id=="before-full-end",
              "Single fractional SysEx Clip included its endpoint");
        events.erase(events.begin(),events.end()-1);
        check(!hasScheduledSysEx(fractions) && compileSysExTimeline(fractions,48000).contexts.empty(),
              "Scheduling probe accepted an excluded fractional endpoint");
        events.front().at=Beat(299999,1000000);
        check(hasScheduledSysEx(fractions) && compileSysExTimeline(fractions,48000).events.size()==1,
              "Scheduling probe lost a command just before the endpoint");
    }
    auto other=d.channels[0];other.id="destination";d.channels.push_back(other);d.clips[0].channelId=other.id;
    auto overridden=compileSysExTimeline(d,48000);check(overridden.contexts[0].channelId=="destination","Clip channel override ignored");
    d.channels[0].muted=true;check(!compileSysExTimeline(d,48000).events.empty(),"Muted original track suppressed destination override");
    d.channels[1].muted=true;check(compileSysExTimeline(d,48000).contexts.empty(),"Muted destination received SysEx");
    d=original;auto duplicate=d.clips[0];duplicate.id="overlap";d.clips.push_back(duplicate);
    auto overlapping=compileSysExTimeline(d,48000);check(overlapping.contexts.size()==6 && overlapping.sources.size()==5 && overlapping.events.size()==18,"Overlapping clips lost independent context or duplicated payload ownership");
    d=original;d.channels[0].solo=false;other.solo=true;d.channels.push_back(other);check(compileSysExTimeline(d,48000).events.empty(),"Solo scope ignored");
    d=original;d.clips[0].muted=true;check(compileSysExTimeline(d,48000).sources.empty(),"Muted Clip allocated payloads");
    d=original;d.bpm=90;d.tempo={{"tempo-a",Beat(0),90,true},{"tempo-b",Beat(8),150,false}};
    auto ramp=compileSysExTimeline(d,44100);const TempoMap tempo(d);
    for(const auto &e:ramp.events)check(e.frame==std::uint64_t(std::llround(tempo.secondsAt(e.beat)*44100)),"Tempo-ramp frame differs from beat integral");
    {
        auto fine=fixture();auto &p=fine.patterns[0];auto &c=fine.clips[0];p.midiSysEx.clear();
        c.start=Beat(0);c.sourceOffset=Beat(0);c.length=Beat(1);c.repeat=false;
        p.midiSysEx.push_back({"rounded-first",Beat(1,1000000),fine.channels[0].id,{0xf0,0x7d,1,0xf7},2,Beat(1,1000000)});
        p.midiSysEx.push_back({"rounded-second",Beat(2,1000000),fine.channels[0].id,{0xf0,0x7d,2,0xf7},1,Beat(2,1000000)});
        p.midiSysEx.push_back({"rounds-to-end",Beat(999999,1000000),fine.channels[0].id,{0xf0,0x7d,3,0xf7},3,Beat(999999,1000000)});
        for(double rate:{8000.,44100.,48000.,96000.,384000.}){
            auto rounded=compileSysExTimeline(fine,rate);
            check(rounded.events.size()==3 && rounded.events[0].source==0 && rounded.events[1].source==1,"Sample rounding replaced musical order with capture order");
            check(rounded.events.back().frame==std::uint64_t(rate/2)-1,"In-range command rounded outside its exclusive Clip end");
        }
        p.midiSysEx[0].bytes.assign(16384,1);p.midiSysEx[0].bytes.front()=0xf0;p.midiSysEx[0].bytes.back()=0xf7;
        auto longPlan=compileSysExTimeline(fine,48000);check(longPlan.sources[0].bytes.size()==16384,"Maximum-length command truncated in timeline");
        c.sourceOffset=Beat(1);auto prefixOnly=compileSysExTimeline(fine,48000);
        check(prefixOnly.contexts.size()==1 && prefixOnly.events.empty() && prefixOnly.contexts[0].prefixCount==3,"History-only Clip was mistaken for an empty source");
    }
    rejects([&]{compileSysExTimeline(d,0);});rejects([&]{compileSysExTimeline(d,std::numeric_limits<double>::quiet_NaN());});
    rejects([&]{compileSysExTimeline(d,48000,{},SysExTimelineLimits{2,100});});
    rejects([&]{compileSysExTimeline(d,48000,{},SysExTimelineLimits{10,4});});
    rejects([&]{compileSysExTimeline(d,48000,[]{throw std::runtime_error("cancel");});});
    unsigned cancellationChecks=0;rejects([&]{compileSysExTimeline(d,48000,[&]{if(++cancellationChecks==12)throw std::runtime_error("cancel in expansion");});});check(cancellationChecks==12,"Expansion did not poll cancellation");
    rejects([&]{plan.history(99,1);});rejects([&]{plan.history(0,0);});rejects([&]{plan.history(0,4);});rejects([&]{plan.history(0,std::numeric_limits<double>::infinity());});
    std::cout<<"PASS owned SysEx timeline, full opaque prefixes, repeats/partial windows, seek boundaries, capture order, routing, tempo integral, capacity and cancellation\n";
    return 0;
}catch(const std::exception &e){std::cerr<<e.what()<<'\n';return 1;}}
