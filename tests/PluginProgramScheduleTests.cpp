// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "engine/PluginProgramSchedule.h"
#include "engine/ProgramClipReplayPlan.h"
#include "engine/MidiPlayback.h"
#include "engine/PlaybackNoteDispatch.h"
#include "engine/PluginProgramDispatch.h"
#include "../tools/RealtimeAllocationTrace.h"
#include <iostream>
#include <map>
#include <set>
using namespace cw;
static void check(bool ok,const char *message){if(!ok)throw std::runtime_error(message);}
static Document source(){
    auto d=demoDocument();d.channels.resize(1);d.patterns.resize(1);d.clips.resize(1);d.loopRange=false;
    auto &c=d.channels[0];c.kind="clap";c.asset="not-loaded.clap";c.pluginState.clear();c.preset=7;
    auto &p=d.patterns[0];p.notes.clear();p.midiControls.clear();p.midiCaptureId="program-capture";
    auto &clip=d.clips[0];clip.start=Beat{};clip.length=Beat(4);clip.sourceOffset=Beat{};clip.repeat=false;clip.channelId.clear();
    for(unsigned n=0;n<3;++n){Note note;note.id="note-"+std::to_string(n);note.start=Beat(1);note.duration=Beat(2);note.channelId=c.id;note.midiChannel=2;note.velocity=.3+.2*n;note.pitch.value=431+n*.25;note.midiOrder=n*2+1;note.midiOrderAt=note.start;note.midiCaptureId=p.midiCaptureId;p.notes.push_back(note);}
    for(unsigned n=0;n<2;++n){MidiControlEvent event;event.id="program-"+std::to_string(n);event.at=Beat(1);event.channelId=c.id;event.midiChannel=2;event.kind=MidiControlKind::ProgramChange;event.controller=0;event.order=n*2+2;event.orderAt=event.at;p.midiControls.push_back(event);}
    return d;
}
static const RenderPlan::PluginProgramReceiver &binding(const RenderPlan &plan,std::uint64_t key){
    const auto it=std::find_if(plan.pluginProgramReceivers.begin(),plan.pluginProgramReceivers.end(),[&](const auto &r){return r.key==key;});check(it!=plan.pluginProgramReceivers.end(),"Receiver key has no catalog entry");return *it;
}
static std::string eventId(const RenderPlan &plan,std::uint64_t key){const auto &r=binding(plan,key);return r.event==SIZE_MAX?"base":plan.pluginProgramHistories[r.history].events[r.event].id;}
static std::map<int,std::uint64_t> notes(const RenderPlan &plan){std::map<int,std::uint64_t> found;for(const auto &e:plan.events)if(e.on && !e.pitch && !e.expression){check(!e.midiProgram,"Plugin class index was used as an SF2/MIDI preset");found[int(std::llround(e.velocity*10))]=e.pluginProgramReceiver;}return found;}
struct DispatchReceiver final:IInstrument {
    double control=1;std::array<double,64> onsetControls{};unsigned onsetCount=0;
    bool prepared=true,accept=true;unsigned ordinary=0,selected=0,restored=0,modeAtOnsetCount=0;std::uint64_t current=0,last=0,lastId=0;double hz=0,velocity=0;MidiControlAddress address{};NotePlaybackHistory history{};
    bool usesPreparedProgramReceivers()const override{return prepared;}
    bool supportsMidiProgramChange()const override{return true;}
    bool beginMidiControls(MidiControlAddress)override{return true;}
    std::vector<std::uint8_t> midiControlState(MidiControlAddress)const override{return {1};}
    bool selectMidiProgramReceiver(MidiControlAddress,std::uint64_t key,unsigned)override{++selected;current=key;control=.25;return accept;}
    bool restoreMidiProgramReceiverState(MidiControlAddress,std::span<const std::uint8_t>,std::uint64_t key)override{++restored;current=key;return accept;}
    bool startMidiNoteInProgramReceiver(std::uint64_t key,std::uint64_t id,double frequency,double gain,const NotePlaybackHistory &h,MidiControlAddress a,bool)override{last=key;lastId=id;hz=frequency;velocity=gain;address=a;history=h;if(onsetCount<onsetControls.size())onsetControls[onsetCount++]=control;return accept;}
    bool controlChange(MidiControlAddress,unsigned cc,unsigned value)override{
        if((cc==123 || cc==124) && value==0){modeAtOnsetCount=onsetCount;return accept;}
        if(cc!=7)return false;control=value/127.;return accept;
    }
    bool noteOn(std::uint64_t,double,double)override{++ordinary;return true;}
    bool programChange(MidiControlAddress,unsigned)override{++ordinary;return true;}
    bool restoreMidiControlState(MidiControlAddress,std::span<const std::uint8_t>)override{++ordinary;return true;}
    void noteOff(std::uint64_t)override{}
    void releaseAllNotes(std::uint64_t)override{}
    void silence()override{}
    void render(float *out,int n)override{std::fill_n(out,n*2,0);}
    std::size_t logicalVoices()const override{return 0;}
};
int main(){try{
    {
        auto doc=source();auto &p=doc.patterns[0];p.midiControls.resize(1);p.midiControls[0].order=4;
        auto before=p.midiControls[0];before.id="before";before.kind=MidiControlKind::Controller;before.controller=7;before.value=47;before.order=2;
        auto after=before;after.id="after";after.value=91;after.order=6;
        p.midiControls={before,p.midiControls[0],after};
        auto compiled=compilePlayback(doc,48000);check(!compiled.pluginDispatch.empty(),"Unified plugin dispatch missing");
        DispatchReceiver receiver;std::array<IInstrument *,1> sources{&receiver};std::size_t cursor=0;
        cw::probe::Allocations allocations;
        {cw::probe::enter(&allocations);struct Leave {~Leave(){cw::probe::leave();}} leave;
        while(cursor<compiled.pluginDispatch.size())check(dispatchPreparedProgramFrame(sources,compiled,compiled.pluginDispatch[cursor].frame,48000,cursor),"Unified captured dispatch failed");}
        check(!allocations.allocations && !allocations.deallocations,"Unified dispatch allocated or freed on audio path");
        check(receiver.onsetCount==3 && receiver.onsetControls[0]==1 && receiver.onsetControls[1]==47./127 && receiver.onsetControls[2]==.25 && receiver.control==91./127,"Same-frame Note On/CC/Program capture order was flattened");
        std::size_t missed=0;check(!dispatchPreparedProgramFrame(sources,compiled,24001,48000,missed) && !missed,"Skipped event frame silently chased");
        p.notes[0].midiOrder=0;p.notes[0].midiOrderAt=Beat{};p.notes[0].midiCaptureId.clear();const auto fallback=compilePlayback(doc,48000);
        for(const auto &r:fallback.pluginDispatch)if(r.frame==24000)check(!r.captureOrdered,"Partial capture was advertised as ordered");
    }
    {
        auto doc=source();auto &pattern=doc.patterns[0];
        pattern.notes.resize(2);pattern.midiControls.resize(1);
        auto &later=pattern.notes[1];later.start=Beat(100001,100000);later.midiOrder=0;later.midiOrderAt=Beat{};later.midiCaptureId.clear();
        auto &program=pattern.midiControls[0];program.at=Beat(2);program.orderAt=program.at;program.order=4;
        auto mode=program;mode.id="omni-off";mode.kind=MidiControlKind::Controller;mode.controller=124;mode.at=Beat(1);mode.orderAt=mode.at;mode.order=2;
        auto volume=mode;volume.id="edited-volume";volume.controller=7;volume.value=91;volume.at=later.start;volume.order=0;volume.orderAt=Beat{};
        pattern.midiControls={mode,volume,program};
        const auto compiled=compilePlayback(doc,48000);
        DispatchReceiver receiver;std::array<IInstrument *,1> sources{&receiver};std::size_t cursor=0;
        while(cursor<compiled.pluginDispatch.size() && compiled.pluginDispatch[cursor].frame<=24000)
            check(dispatchPreparedProgramFrame(sources,compiled,compiled.pluginDispatch[cursor].frame,48000,cursor),"Collapsed-frame plugin dispatch failed");
        check(receiver.onsetCount==2 && receiver.modeAtOnsetCount==1 && receiver.onsetControls[0]==1 && receiver.onsetControls[1]==91./127,
            "A later edited beat in the same frame changed the captured Note On/Omni Off order");
    }
    {
        auto doc=source();auto &pattern=doc.patterns[0];
        doc.clips[0].sourceOffset=Beat(1);
        pattern.notes.resize(2);
        auto &chased=pattern.notes[0];chased.start=Beat{};chased.midiOrderAt=chased.start;
        pattern.notes[1].midiOrder=4;
        auto mode=pattern.midiControls[0];mode.kind=MidiControlKind::Controller;mode.controller=123;
        auto volume=mode;volume.id="trim-volume";volume.controller=7;volume.value=91;volume.order=3;
        auto program=pattern.midiControls[1];program.at=Beat(2);program.orderAt=program.at;program.order=5;
        pattern.midiControls={mode,volume,program};
        const auto compiled=compilePlayback(doc,48000);
        DispatchReceiver receiver;std::array<IInstrument *,1> sources{&receiver};std::size_t cursor=0;
        check(dispatchPreparedProgramFrame(sources,compiled,0,48000,cursor),"Trim boundary dispatch failed");
        check(receiver.onsetCount==2 && receiver.modeAtOnsetCount==1 && receiver.onsetControls[0]==1 && receiver.onsetControls[1]==91./127,
              "Trim chase was not reconstructed before the boundary mode and fresh onset");
    }
    auto d=source();const auto original=d;auto plan=compilePlayback(d,48000);
    check(d==original,"Compiling plugin program bindings mutated the project");
    check(plan.pluginProgramReceivers.size()==3 && plan.pluginProgramHistories.size()==1,"Program instances or shared history missing");
    check(plan.pluginProgramHistories[0].events==d.patterns[0].midiControls && plan.pluginProgramHistories[0].captureId==d.patterns[0].midiCaptureId,"Program history/provenance was lost");
    const auto bound=notes(plan);check(bound.size()==3,"Onset binding count wrong");
    check(eventId(plan,bound.at(3))=="base" && eventId(plan,bound.at(5))=="program-0" && eventId(plan,bound.at(7))=="program-1","Same-frame captured Note On/Program order was flattened");
    check(bound.at(5)!=bound.at(7),"Repeated equal program numbers reused an epoch identity");
    check(binding(plan,bound.at(3)).selectedAt==0 && binding(plan,bound.at(3)).retireAt==24000,"Initial source lifetime incorrect");
    check(binding(plan,bound.at(5)).selectedAt==24000 && binding(plan,bound.at(5)).retireAt==24000 && binding(plan,bound.at(5)).notes==1,"Same-frame preset epoch lost its captured note lifetime");
    check(binding(plan,bound.at(7)).retireAt==96000,"Current preset was retired before its Clip ended");
    unsigned messages=0;for(const auto &e:plan.midiEvents)if(e.messageKind==MidiControlKind::ProgramChange){check(eventId(plan,e.pluginProgramReceiver)=="program-"+std::to_string(messages),"Program dispatch binding differs from its source event");++messages;}check(messages==2,"Program messages missing");
    {
        DispatchReceiver receiver;
        for(const auto &e:plan.midiEvents)if(e.kind!=2)check(dispatchMidiPlayback(receiver,plan,e),"Prepared program/context dispatch failed");
        check(receiver.selected==2 && receiver.restored==1 && receiver.current==bound.at(7) && !receiver.ordinary,"Prepared events used ordinary MIDI fallback");
        for(const auto &e:plan.events)if(e.on && !e.pitch && !e.expression){check(restorePlaybackNote(receiver,e,e.frame,48000,0) && receiver.last==e.pluginProgramReceiver && receiver.lastId==e.id && receiver.hz==e.hz && receiver.velocity==e.velocity && receiver.address==e.midi,"Real note dispatcher changed onset receiver, source channel or continuous pitch");}
        receiver.accept=false;for(const auto &e:plan.events)if(e.on && !e.pitch && !e.expression){check(!restorePlaybackNote(receiver,e,e.frame,48000,0),"Rejected prepared note silently fell back to ordinary noteOn");break;}
        receiver.prepared=false;receiver.ordinary=0;for(const auto &e:plan.midiEvents)if(e.kind!=2)check(dispatchMidiPlayback(receiver,plan,e),"Legacy dispatch path changed");check(receiver.ordinary==3,"Unprepared instruments were forced onto compiled receivers");
        for(const auto &e:plan.events)if(e.on && !e.pitch && !e.expression){check(restorePlaybackNote(receiver,e,e.frame,48000,0) && receiver.ordinary==4,"Unprepared native note path changed");break;}
    }
    const auto chased=chaseMidiPlayback(plan,48000,true);check(chased.notes.size()==3,"Seek chase lost held notes");
    for(const auto &e:chased.notes)check(bound.at(int(std::llround(e.velocity*10)))==e.pluginProgramReceiver,"Seek chase replaced original Note On preset with current preset");
    {DispatchReceiver receiver;for(const auto &e:chased.notes)check(restorePlaybackNote(receiver,e,48000,48000,0) && receiver.last==e.pluginProgramReceiver && std::abs(receiver.history.seconds-.5)<1e-12 && receiver.hz==e.hz,"Receiver chase dropped note age, continuous pitch or original preset");}
    auto again=compilePlayback(d,48000);check(notes(again)==bound,"Receiver identities changed on recompile");
    {
        auto moved=d;Channel other;other.id="unrelated-channel";moved.channels.insert(moved.channels.begin(),other);const auto p=compilePlayback(moved,48000);
        check(notes(p)==bound,"Reordering tracks changed stable receiver IDs");for(const auto &r:p.pluginProgramReceivers)check(r.channel==1,"Reordered receiver target channel incorrect");
    }
    {
        auto trim=d;trim.clips[0].sourceOffset=Beat(2);trim.clips[0].length=Beat(1);auto p=compilePlayback(trim,48000);check(notes(p)==bound,"Clip trim rebound held notes to the latest preset");
        check(p.pluginProgramReceivers.size()==3,"Historical preset receivers missing from trimmed clip");
        for(const auto &e:p.events)if(e.on && !e.pitch && !e.expression)check(e.frame==0 && e.elapsedSeconds>0,"Trimmed note history not restored");
        for(const auto &e:p.midiEvents)if(e.kind==1)check(eventId(p,e.pluginProgramReceiver)=="program-1","Clip prefix selected the plugin class index or old program");
    }
    {
        auto repeated=d;repeated.clips[0].repeat=true;repeated.clips[0].loopLength=Beat(4);repeated.clips[0].length=Beat(8);auto p=compilePlayback(repeated,48000);
        check(p.pluginProgramHistories.size()==1 && p.pluginProgramReceivers.size()==6,"Repeats duplicated source history or shared receivers");
        std::set<std::uint64_t> contexts,keys;for(const auto &r:p.pluginProgramReceivers){contexts.insert(r.address.context);keys.insert(r.key);}check(contexts.size()==2 && keys.size()==6,"Repeated clip receiver identities alias");
    }
    {
        auto duplicate=d;auto clip=d.clips[0];clip.id="overlapping-copy";duplicate.clips.push_back(clip);const auto p=compilePlayback(duplicate,48000);
        check(p.pluginProgramHistories.size()==1 && p.pluginProgramReceivers.size()==6,"Overlapping clips share live receivers or copy source histories");
    }
    {
        auto fractional=d;auto &clip=fractional.clips[0];auto &pattern=fractional.patterns[0];
        clip.sourceOffset=Beat(1,10);clip.length=Beat(1,2);clip.loopLength=Beat(1,5);clip.repeat=true;
        pattern.notes.clear();
        auto &first=pattern.midiControls[0];first.at=Beat(1,5);first.orderAt=first.at;
        auto &last=pattern.midiControls[1];last.at=Beat(3,10);last.orderAt=last.at;
        const auto p=compilePlayback(fractional,48000);
        check(p.pluginProgramReceivers.size()==5,"Fractional end points allocated extra Program receivers");
        unsigned selected=0;
        for(const auto &r:p.pluginProgramReceivers)if(r.event!=SIZE_MAX){
            check(eventId(p,r.key)==first.id && r.selectedAt!=UINT64_MAX,
                  "Program at an exclusive endpoint was prepared but never selected");
            check(r.address.context!=midiClipContext(clip.id,2),"Partial-cycle end allocated a Program receiver");
            ++selected;
        }
        check(selected==2,"In-range Programs lost one of the full repeat receivers");
    }
    {
        auto fractional=d;auto &clip=fractional.clips[0];auto &pattern=fractional.patterns[0];
        clip.sourceOffset=Beat(1,12);clip.length=Beat(1,12);
        pattern.notes.clear();
        auto &first=pattern.midiControls[0];first.at=Beat(1,8);first.orderAt=first.at;
        auto &last=pattern.midiControls[1];last.at=Beat(1,6);last.orderAt=last.at;
        const auto publicPlan=compilePlayback(fractional,48000);
        const auto replay=compileProgramClipReplayPlan(fractional,publicPlan,48000);
        for(const auto *plan:{&publicPlan,replay.plan.get()}){
            check(plan->pluginProgramReceivers.size()==2,"Fractional pre-roll created a receiver for the excluded endpoint");
            unsigned switches=0;
            for(const auto &event:plan->midiEvents)if(event.kind==0 && event.messageKind==MidiControlKind::ProgramChange){
                check(eventId(*plan,event.pluginProgramReceiver)==first.id,"Fractional pre-roll scheduled the endpoint Program Change");
                ++switches;
            }
            check(switches==1,"Fractional pre-roll lost the valid Program Change");
        }
    }
    {
        auto edited=d;edited.patterns[0].notes[1].midiOrderAt=Beat{};auto p=compilePlayback(edited,48000);check(eventId(p,notes(p).at(5))=="program-1","Stale note capture anchor overrode the edited beat position");
    }
    {
        auto curve=d;curve.patterns[0].notes[1].pitchCurve={{Beat{},0},{Beat(1),32}};curve.patterns[0].notes[2].pressureCurve={{Beat{},.2},{Beat(1),.8}};
        auto p=compilePlayback(curve,48000);const auto n=notes(p);unsigned pitch=0,expression=0;
        for(const auto &e:p.events){if(e.pitch){check(e.pluginProgramReceiver==n.at(5),"Pitch event lost source preset");++pitch;}if(e.expression){check(e.pluginProgramReceiver==n.at(7),"Expression event lost source preset");++expression;}}
        check(pitch && expression,"Curve binding test had no events");
    }
    {
        auto bank=d;auto &p=bank.patterns[0];MidiControlEvent e;e.id="bank-msb";e.at=Beat{};e.channelId=d.channels[0].id;e.midiChannel=2;e.controller=0;e.value=3;p.midiControls.insert(p.midiControls.begin(),e);
        auto compiled=compilePlayback(bank,48000);check(compiled.pluginProgramHistories[0].events==p.midiControls,"Bank history was reduced to program number only");
    }
    {
        auto reordered=d;for(unsigned n=0;n<2;++n){auto &e=reordered.patterns[0].midiControls[n];e.at=Beat(10+n);e.orderAt=e.at;}
        const auto p=compilePlayback(reordered,48000);const auto earlier=notes(p);
        check(earlier.size()==3 && std::all_of(earlier.begin(),earlier.end(),[&](const auto &entry){return entry.second==bound.at(3);}) && p.pluginProgramReceivers.size()==1,"Future out-of-window Programs changed earlier captured notes");
        check(binding(p,bound.at(3)).selectedAt==0 && binding(p,bound.at(3)).retireAt==96000,"Future-only Programs retired the audible initial receiver");
        auto toPrepare=p;std::vector<std::unique_ptr<IInstrument>> legacy;auto receiver=std::make_unique<DispatchReceiver>();receiver->prepared=false;legacy.push_back(std::move(receiver));
        std::string rejection;try{prepareMidiPlayback(toPrepare,legacy);}catch(const std::exception &e){rejection=e.what();}check(rejection=="Plugin program playback is not prepared; original events are retained.","Historical preset note silently used an ordinary source or failed for an unrelated reason");
        reordered.patterns[0].notes.resize(1);auto baseline=compilePlayback(reordered,48000);DispatchReceiver preparedBaseline;std::array<IInstrument *,1> preparedSources{&preparedBaseline};prepareMidiPlayback(baseline,legacy,preparedSources);
        check(baseline.pluginProgramReceivers.size()==1,"Ordinary baseline notes were blocked by out-of-window future Programs");
        for(const auto &e:baseline.midiEvents)check(dispatchMidiPlayback(preparedBaseline,baseline,e),"Prepared future-only baseline context failed");
        for(const auto &e:baseline.events)if(e.on && !e.pitch && !e.expression)check(restorePlaybackNote(preparedBaseline,e,e.frame,48000,0),"Prepared future-only baseline note was blocked");
        check(!preparedBaseline.selected && !preparedBaseline.ordinary && preparedBaseline.onsetCount==1,"Future-only Program changed the initial preset or used a fresh-source fallback");
    }
    {
        auto sf2=d;sf2.channels[0].kind="sf2";sf2.channels[0].asset="not-loaded.sf2";auto p=compilePlayback(sf2,48000);check(p.pluginProgramReceivers.empty() && p.pluginProgramHistories.empty(),"SF2 was redirected into plugin receiver scheduling");
        for(const auto &e:p.events)if(e.on && !e.pitch && !e.expression){check(!e.pluginProgramReceiver && e.midiProgram.has_value(),"Native SF2 onset tuning/program path changed");}
    }
    {
        auto vst=d;vst.channels[0].kind="vst3";vst.channels[0].asset="not-loaded.vst3";const auto p=compilePlayback(vst,48000);check(notes(p)==bound && p.pluginProgramReceivers==plan.pluginProgramReceivers,"VST3 and CLAP compiled source identities disagree");
    }
    {
        auto channels=d;MidiControlEvent e;e.id="second-midi-channel";e.at=Beat(1);e.channelId=d.channels[0].id;e.midiChannel=11;e.kind=MidiControlKind::ProgramChange;e.controller=5;e.order=6;e.orderAt=e.at;channels.patterns[0].midiControls.push_back(e);
        auto note=channels.patterns[0].notes.back();note.id="second-channel-note";note.midiChannel=11;note.velocity=.9;note.midiOrder=7;channels.patterns[0].notes.push_back(note);
        const auto p=compilePlayback(channels,48000);check(p.pluginProgramHistories.size()==2 && p.pluginProgramReceivers.size()==5,"Source MIDI channels share history/receiver state");check(binding(p,notes(p).at(9)).address.channel==11,"Note was assigned another MIDI channel's preset");
    }
    {
        auto overridden=d;auto second=overridden.channels[0];second.id="second-instrument";overridden.channels.push_back(second);
        auto event=overridden.patterns[0].midiControls.back();event.id="other-instrument-program";event.channelId=second.id;event.controller=5;event.order=6;overridden.patterns[0].midiControls.push_back(event);
        auto note=overridden.patterns[0].notes.back();note.id="other-instrument-note";note.channelId=second.id;note.velocity=.9;note.midiOrder=7;overridden.patterns[0].notes.push_back(note);
        auto clip=overridden.clips[0];clip.id="all-to-first-instrument";clip.channelId=overridden.channels[0].id;clip.start=Beat(4);overridden.clips.push_back(clip);
        const auto p=compilePlayback(overridden,48000);check(p.pluginProgramHistories.size()==3 && p.pluginProgramReceivers.size()==9,"Override and ordinary Clip histories were incorrectly cached together");
        unsigned routed=0;for(const auto &e:p.events)if(e.on && !e.pitch && !e.expression && e.velocity>.89){check(eventId(p,e.pluginProgramReceiver)=="other-instrument-program","Override lost another lane's Program event");check(e.channel==(e.frame<96000?1u:0u),"Clip instrument override did not retarget receiver binding");++routed;}check(routed==2,"Override source test did not exercise both Clips");
    }
    {
        auto plain=d;plain.patterns[0].midiControls.clear();auto p=compilePlayback(plain,48000);check(p.pluginProgramReceivers.empty(),"Plain plugin notes created unused preset receivers");
    }
    {
        auto mixed=d;auto plain=d.patterns[0];plain.id="ordinary-pattern";plain.midiControls.clear();
        for(auto &n:plain.notes){n.id+="-ordinary";n.midiChannel=7;n.midiOrder=0;n.midiOrderAt=Beat{};n.midiCaptureId.clear();}
        auto clip=mixed.clips[0];clip.id="ordinary-repeat";clip.patternId=plain.id;clip.repeat=true;clip.loopLength=Beat(4);clip.length=Beat(8);
        mixed.patterns.push_back(plain);mixed.clips.push_back(clip);
        auto overridden=clip;overridden.id="ordinary-override";overridden.channelId=mixed.channels[0].id;overridden.start=Beat(8);mixed.clips.push_back(overridden);
        const auto p=compilePlayback(mixed,48000);unsigned ordinary=0;
        for(const auto &e:p.events)if(e.on && !e.pitch && !e.expression && e.midi.channel==7){
            check(e.pluginProgramReceiver && e.midi.context!=UINT64_MAX,"Ordinary lane has no independent scope");
            const auto &r=binding(p,e.pluginProgramReceiver);check(r.event==SIZE_MAX && r.address==e.midi,"Ordinary note inherited another Clip's Program");
            check(p.pluginProgramHistories[r.history].events.empty(),"Ordinary source inherited another Pattern's control history");++ordinary;
        }
        check(ordinary==12,"Ordinary repeat/override note coverage changed");
        check(p.pluginProgramReceivers.size()==7,"Ordinary repeat contexts were omitted or aliased");
    }
    {
        auto mixed=d;auto note=mixed.patterns[0].notes.front();note.id="ordinary-midi-channel";note.midiChannel=9;note.midiCaptureId.clear();note.midiOrder=0;note.midiOrderAt=Beat{};
        mixed.patterns[0].notes.push_back(note);
        auto p=compilePlayback(mixed,48000);unsigned found=0;
        for(const auto &e:p.events)if(e.on && !e.pitch && !e.expression && e.midi.channel==9){
            const auto &r=binding(p,e.pluginProgramReceiver);check(r.event==SIZE_MAX && p.pluginProgramHistories[r.history].events.empty(),"Ordinary MIDI channel inherited sibling channel history");++found;
        }
        check(found==1,"Ordinary MIDI channel was dropped");
        auto cc=mixed.patterns[0].midiControls.front();cc.id="ordinary-channel-cc";cc.midiChannel=9;cc.kind=MidiControlKind::Controller;cc.controller=7;cc.value=63;cc.order=0;cc.orderAt=Beat{};
        mixed.patterns[0].midiControls.push_back(cc);p=compilePlayback(mixed,48000);
        for(const auto &e:p.events)if(e.on && !e.pitch && !e.expression && e.midi.channel==9){
            const auto &h=p.pluginProgramHistories[binding(p,e.pluginProgramReceiver).history];check(h.events.size()==1 && h.events[0].id==cc.id,"CC-only lane lost its own history");
        }
        mixed.clips[0].muted=true;p=compilePlayback(mixed,48000);check(p.pluginProgramReceivers.empty(),"Muted Program Clip forced unused receivers");
    }
    {
        auto trimmed=d;trimmed.clips[0].sourceOffset=Beat(2);trimmed.clips[0].length=Beat(1);const auto original=trimmed;
        const auto publicPlan=compilePlayback(trimmed,48000);const auto replay=compileProgramClipReplayPlan(trimmed,publicPlan,48000);
        check(trimmed==original,"Private plugin replay rewrote the project");
        check(replay.prefixFrames==48000 && replay.plan->sourceTransportBeatOffset==2,"Replay origin lost sample/beat alignment");
        check(replay.plan->loopStart==publicPlan.loopStart+48000 && replay.plan->loopEnd==publicPlan.loopEnd+48000,"Replay loop bounds lost the project offset");
        unsigned onsets=0;for(const auto &e:replay.plan->events)if(e.on && !e.pitch && !e.expression){check(e.elapsedSeconds==0 && e.sampleOffsetSeconds==0 && e.frame==24000,"Trimmed voice was retriggered at the visible boundary");++onsets;}
        check(onsets==3,"Replay dropped historical onsets");
        for(const auto &r:replay.plan->pluginProgramReceivers)check(r.audibleAt==48000,"Replay can leak sound before the Clip boundary");
        trimmed.clips[0].repeat=true;trimmed.clips[0].loopLength=Beat(1);trimmed.clips[0].length=Beat(2);
        const auto repeated=compileProgramClipReplayPlan(trimmed,compilePlayback(trimmed,48000),48000);
        std::set<std::uint64_t> contexts,starts;for(const auto &r:repeated.plan->pluginProgramReceivers){contexts.insert(r.address.context);starts.insert(r.audibleAt);}
        check(contexts.size()==2 && starts==std::set<std::uint64_t>{48000,72000},"Repeated trimmed prefixes shared a receiver or audible start");
        trimmed.clips[0].repeat=false;trimmed.clips[0].start=Beat(4);trimmed.clips[0].length=Beat(1);
        const auto later=compileProgramClipReplayPlan(trimmed,compilePlayback(trimmed,48000),48000);
        check(later.prefixFrames==0,"Late trimmed Clip introduced an unnecessary global prefix");for(const auto &r:later.plan->pluginProgramReceivers)check(r.audibleAt==96000,"Late trimmed Clip audible gate uses source time");
        auto history=original;Note released;released.id=history.clips[0].id+":source-replay:0";released.channelId=history.channels[0].id;released.midiChannel=2;released.start=Beat{};released.duration=Beat(1,2);released.pitch.value=431;history.patterns[0].notes.push_back(released);
        const auto hidden=compileProgramClipReplayPlan(history,compilePlayback(history,48000),48000);unsigned early=0;
        for(const auto &e:hidden.plan->events)if(e.on && !e.pitch && !e.expression && e.frame==0)++early;check(early==1,"Replay omitted released historical notes and their DSP tails");
        history.tempo={{"ramp-start",Beat{},90,true},{"ramp-end",Beat(2),150,false}};
        const auto musical=compilePlayback(history,48000);const auto ramp=compileProgramClipReplayPlan(history,musical,48000);
        for(double beat:{0.,.25,1.,2.,3.}){
            check(std::abs(ramp.plan->tempo.bpmAt(beat+ramp.plan->sourceTransportBeatOffset)-musical.tempo.bpmAt(beat))<1e-7,"Replay changed the tempo ramp");
            const auto seconds=musical.tempo.secondsAt(beat)+double(ramp.prefixFrames)/48000;
            check(std::abs(ramp.plan->tempo.beatAt(seconds)-ramp.plan->sourceTransportBeatOffset-beat)<1e-7,"Replay origin changed musical time mapping");
        }
        std::atomic<std::uint64_t> revision=2;bool cancelled=false;try{compileProgramClipReplayPlan(history,musical,48000,{&revision,1});}catch(const PlaybackCompileCancelled &){cancelled=true;}check(cancelled,"Private replay compilation ignored cancellation");
        const auto plain=compileProgramClipReplayPlan(d,plan,48000);check(!plain.prefixFrames && !plain.plan->sourceTransportBeatOffset && plain.plan->events==plan.events,"Untrimmed source plan changed");
    }
    {
        auto plain=d;plain.patterns[0].midiControls.clear();plain.clips[0].sourceOffset=Beat(2);plain.clips[0].length=Beat(1);const auto original=plain;
        const auto publicPlan=compilePlayback(plain,48000);check(publicPlan.pluginProgramReceivers.size()==1 && publicPlan.pluginProgramReceivers[0].event==SIZE_MAX,"Trimmed ordinary plugin has no baseline receiver");
        for(const auto &h:publicPlan.pluginProgramHistories)check(h.events.empty(),"Plain replay injected a Program event");
        auto unsafe=publicPlan;std::vector<std::unique_ptr<IInstrument>> legacy;auto unprepared=std::make_unique<DispatchReceiver>();unprepared->prepared=false;legacy.push_back(std::move(unprepared));bool refused=false;
        try{prepareMidiPlayback(unsafe,legacy);}catch(const std::exception &e){refused=std::string(e.what())=="Plugin program playback is not prepared; original events are retained.";}check(refused,"Ordinary baseline silently fell back to an unprepared fresh onset");
        auto tailOnly=plain;tailOnly.patterns[0].notes.resize(1);tailOnly.patterns[0].notes[0].duration=Beat(1,4);auto tailPlan=compilePlayback(tailOnly,48000);
        check(tailPlan.events.empty() && tailPlan.pluginProgramReceivers.size()==1 && !tailPlan.pluginProgramReceivers[0].notes,"Tail-only history test unexpectedly has visible notes");
        bool tailRefused=false;try{prepareMidiPlayback(tailPlan,legacy);}catch(const std::exception &e){tailRefused=std::string(e.what())=="Plugin program playback is not prepared; original events are retained.";}check(tailRefused,"Invisible released history bypassed the prepared source guard");
        const auto replay=compileProgramClipReplayPlan(plain,publicPlan,48000);check(replay.plan->pluginProgramReceivers.size()==1 && replay.plan->pluginProgramReceivers[0].event==SIZE_MAX,"Expanded plain source lost its forced baseline receiver");
        check(plain==original,"Ordinary history replay mutated the project");
        for(const auto &e:replay.plan->events)if(e.on && !e.pitch && !e.expression)check(e.pluginProgramReceiver && e.elapsedSeconds==0 && e.frame==24000,"Ordinary trimmed note was retriggered at the visible start");
        auto repeated=plain;repeated.clips[0].repeat=true;repeated.clips[0].loopLength=Beat(1);repeated.clips[0].length=Beat(2);
        const auto repeats=compileProgramClipReplayPlan(repeated,compilePlayback(repeated,48000),48000);check(repeats.plan->pluginProgramReceivers.size()==2,"Repeated ordinary Clip histories shared a baseline instance");
        auto muted=plain;muted.clips[0].muted=true;check(compilePlayback(muted,48000).pluginProgramReceivers.empty(),"Muted trimmed ordinary Clip created receivers");
        auto overridden=plain;auto sf2=plain.channels[0];sf2.id="original-sf2";sf2.kind="sf2";overridden.channels.push_back(sf2);for(auto &n:overridden.patterns[0].notes)n.channelId=sf2.id;overridden.clips[0].channelId=overridden.channels[0].id;
        auto target=compilePlayback(overridden,48000);check(target.pluginProgramReceivers.size()==1 && target.pluginProgramReceivers[0].channel==0,"Trim override did not select the actual plugin target");
        overridden.clips[0].channelId.clear();check(compilePlayback(overridden,48000).pluginProgramReceivers.empty(),"SF2 trim was forced through plugin history");
        bool rejected=false;try{compilePluginReplay(overridden,48000,{sf2.id});}catch(const std::exception &){rejected=true;}check(rejected,"Forced replay accepted an SF2 channel");
    }
    std::cout<<"PASS compiled plugin program bindings: capture order, repeated programs, source presets, clip trim/repeat/overlap, chase, curves, banks and SF2 isolation\n";return 0;
}catch(const std::exception &e){std::cerr<<e.what()<<'\n';return 1;}}
