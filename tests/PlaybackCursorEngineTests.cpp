// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "engine/AudioEngine.h"
#include "engine/Sf2HistoryReplay.h"
#include "instruments/sf2/Sf2Instrument.h"
#include "core/Paths.h"
#include "../tools/RealtimeAllocationTrace.h"
#include <future>
#include <iostream>
#include <stdexcept>
#include <vector>
using namespace cw;
void check(bool v,const char *s){if(!v)throw std::runtime_error(s);}
namespace cw {
struct PlaybackCursorEngineTestAccess {
    static void dispatchOneController(AudioEngine &engine){
        check(engine.midiEvent_+1<engine.plan_.midiEvents.size() &&
            engine.plan_.midiEvents[engine.midiEvent_].frame==engine.position_ &&
            engine.plan_.midiEvents[engine.midiEvent_+1].frame==engine.position_ &&
            engine.event_<engine.plan_.events.size() && engine.plan_.events[engine.event_].frame==engine.position_,
            "Split boundary fixture needs two controllers and a pending note");
        engine.dispatchMidiEvent(engine.plan_.midiEvents[engine.midiEvent_++]);
    }
};
}
Document song(const std::filesystem::path &file){
    Document d;d.channels[0].kind="sf2";d.channels[0].asset=pathToUtf8(file);
    auto raster=d.channels[0];raster.id=newId();raster.kind="raster";raster.asset.clear();d.channels.push_back(raster);
    d.patterns[0].notes={{newId(),Beat(0),Beat(4),{PitchBinding::AbsoluteHz,431},.8,d.channels[0].id}};
    d.clips[0].length=Beat(12);return d;
}
PlaybackCursorSnapshot snapshot(AudioEngine &engine){const auto s=engine.playbackCursorSnapshot();check(bool(s),"Engine clock not published");return *s;}
void process(AudioEngine &engine,unsigned frames){
    std::vector<float> audio(2*frames);probe::Allocations allocations;probe::enter(&allocations);engine.process(audio.data(),frames);probe::leave();
    check(!allocations.allocations && !allocations.deallocations,"Engine clock callback allocated/deleted host objects");
}
void mixedRevisionTail(const std::filesystem::path &file,bool splitControllers){
    constexpr unsigned loopFrames=2400;
    auto original=song(file);
    original.loopRange=true;
    original.loopStart=Beat(0);
    original.loopEnd=Beat(1,10);
    const auto channel=original.channels[0].id;
    original.patterns[0].midiControls={
        {newId(),Beat(0),channel,0,7,100,false},
        {newId(),Beat(733,24000),channel,0,7,91,false},
        {newId(),Beat(733,24000),channel,0,10,35,false},
        {newId(),Beat(1,25),channel,0,7,90,false},
        {newId(),Beat(3,50),channel,0,7,80,false}
    };
    original.patterns[0].notes.push_back({newId(),splitControllers?Beat(733,24000):Beat(2,25),Beat(1,4),
        {PitchBinding::AbsoluteHz,467},.8,channel});
    auto middle=original;
    middle.patterns[0].midiControls[3].value=68;
    auto final=middle;
    final.patterns[0].midiControls[4].value=77;
    auto engine=std::make_unique<AudioEngine>();
    engine->prepare(original,file.parent_path(),48000,true);
    engine->setLoop(true);
    engine->setMidiLoopRecording(true);
    process(*engine,128);
    process(*engine,loopFrames+32);
    const auto opening=snapshot(*engine);
    check(opening.transportIteration==loopFrames && opening.frame==160,"Mixed pass fixture missed the opening");
    const auto firstContext=engine->playbackCompileContext();
    auto firstUpdate=compilePlaybackChange(original,middle,firstContext);
    check(firstUpdate && firstUpdate->safeUntil>opening.frame && !firstUpdate->midiControlMask &&
        !firstUpdate->hasMidiPitchRetarget,"Future CC fixture modified the consumed prefix");
    check(engine->queueCompiledPlayback(firstUpdate,firstContext.generation)==PlaybackQueueResult::Queued,
        "Could not queue a future CC in the mixed pass");
    process(*engine,240);
    engine->mainThreadTick();
    const auto one=snapshot(*engine);
    check(one.frame==400 && one.planRevision==opening.planRevision+1 && !engine->takePlanRejection(),
        "Future CC did not adopt in the mixed pass");
    const auto secondContext=engine->playbackCompileContext();
    auto secondUpdate=compilePlaybackChange(middle,final,secondContext);
    check(secondUpdate && secondUpdate->safeUntil>one.frame && !secondUpdate->midiControlMask &&
        !secondUpdate->hasMidiPitchRetarget,"Second future CC modified the consumed prefix");
    check(engine->queueCompiledPlayback(secondUpdate,secondContext.generation)==PlaybackQueueResult::Queued,
        "Could not queue the second future CC in the mixed pass");
    process(*engine,333);
    engine->mainThreadTick();
    const auto two=snapshot(*engine);
    auto retuned=final;
    retuned.patterns[0].notes[0].pitch.value=503;
    const auto pitchContext=engine->playbackCompileContext();
    auto pitchUpdate=compilePlaybackChange(final,retuned,pitchContext);
    check(two.frame==733 && pitchUpdate && pitchUpdate->hasMidiPitchRetarget && !pitchUpdate->midiControlMask &&
        pitchUpdate->safeUntil>two.frame,"Pitch fixture did not select a realtime retarget");
    check(engine->queueCompiledPlayback(pitchUpdate,pitchContext.generation)==PlaybackQueueResult::Queued,
        "Could not queue the held note's pitch change");
    if(splitControllers)PlaybackCursorEngineTestAccess::dispatchOneController(*engine);
    process(*engine,loopFrames);
    engine->mainThreadTick();
    const auto after=snapshot(*engine);
    if(after.cachedFrames[0])process(*engine,after.cachedFrames[0]);
    const auto handoff=snapshot(*engine);
    const auto context=engine->playbackCompileContext();
    const auto history=context.renderCursor->completedSf2History(handoff.generation,opening.transportIteration);
    if(!history || history->count!=3)
        std::cerr<<"Mixed history count="<<(history?int(history->count):-1)
                 <<", opening epoch="<<opening.epoch<<", after first="<<one.epoch
                 <<", after second and seam="<<handoff.epoch<<", final revision="<<handoff.planRevision<<'\n';
    check(history && history->count==3 && history->opening.planRevision==opening.planRevision &&
        history->opening.loopEnd==loopFrames && history->changes[0].frame==160 &&
        history->changes[0].revision==one.planRevision && history->changes[1].frame==400 &&
        history->changes[1].revision==two.planRevision && history->changes[2].frame==733 &&
        history->changes[2].revision==handoff.planRevision &&
        history->changes[2].outgoing.midi==(splitControllers?1u:0u) &&
        history->changes[2].incoming.midi==(splitControllers?1u:0u) &&
        !history->changes[2].outgoing.notes && !history->changes[2].incoming.notes &&
        !engine->takePlanRejection(),
        "Completed loop lost one of the actual adoption frames");
    check(!context.renderCursor->completedSf2Loop(handoff.generation,opening.transportIteration),
        "A mixed pass escaped as a single revision");
    const auto activePlan=compilePlayback(retuned,48000);
    const auto *recorded=context.retiredSf2Plan(two.planRevision);
    check(recorded && recorded->pitchRetargets && recorded->pitchRetargets->size()==1 &&
        recorded->pitchRetargets->front().hz==503 && recorded->pitchRetargets->front().channel==0,
        "The held voice's exact retarget did not reach the archived plan");
    auto donor=Sf2HistoryReplay::prepareRetiredLoopTail(context,handoff,opening.transportIteration,0,handoff.frame,
        {},&activePlan,&retuned.channels);
    check(bool(donor),"Could not replay a mixed pass ending in the active revision");
    auto withoutPrefix=context;
    for(auto &plan:withoutPrefix.retiredSf2LoopPlans)
        if(plan.revision==opening.planRevision)plan={};
    check(!Sf2HistoryReplay::prepareRetiredLoopTail(withoutPrefix,handoff,opening.transportIteration,0,handoff.frame,
        {},&activePlan,&retuned.channels),"Mixed replay used the newest score in place of a missing prefix");
    auto *receiver=static_cast<Sf2Instrument *>(engine->instrument(0));
    std::array<PlaybackVoiceRef,128> voices{};
    const auto count=receiver->playbackVoices(voices);
    unsigned compared=0;
    double peak=0,error=0;
    bool retargetedTail=false;
    for(std::size_t index=0;index<count;++index){
        const auto &voice=voices[index];
        if(!voice.releasing || voice.playback.iteration!=opening.transportIteration)continue;
        Sf2NoteRecipe recipe;
        check(donor->instrument().captureNoteRecipe(voice.id,0,recipe) && recipe.noteOffSent,
            "Mixed replay lost a released voice");
        if(voice.id==recorded->pitchRetargets->front().id){
            check(recipe.hz==503,"The retargeted tail retained its onset frequency");
            retargetedTail=true;
        }
        std::array<float,128> actual{},rebuilt{};
        check(receiver->previewNoteQuantum(voice.id,actual,voice.instance) &&
            donor->instrument().previewNoteQuantum(voice.id,rebuilt,recipe.instance),
            "Could not compare native mixed-pass tails");
        for(std::size_t i=0;i<actual.size();++i){
            peak=std::max(peak,std::abs(double(actual[i])));
            error=std::max(error,std::abs(double(actual[i])-rebuilt[i]));
        }
        ++compared;
    }
    check(compared==2 && retargetedTail && peak>1e-5 && error<=1e-6,
        "Mixed-pass replay did not match the two physical release tails");
    std::cout<<"PASS mixed SF2 loop: "<<(splitControllers?"partially dispatched":"pending")
             <<" same-frame controls, "<<compared
             <<" released voices, maximum native PCM error="<<error<<'\n';
}
int main(int argc,char **argv){try{
    check(argc==2,"Expected SF2");const auto file=std::filesystem::absolute(pathFromUtf8(argv[1]));const auto before=song(file);
    auto engine=std::make_unique<AudioEngine>();check(!engine->playbackCursorSnapshot(),"Fresh engine fabricated a clock");engine->prepare(before,file.parent_path(),48000,true);
    auto stopped=snapshot(*engine);check(stopped.mode==PlaybackCursorMode::Stopped && !stopped.accepting && stopped.frame==0 && stopped.channels==2,"Prepared clock not stopped");
    check(stopped.cachedFrames[0]==PlaybackCursorSnapshot::unavailable && stopped.cachedFrames[1]==PlaybackCursorSnapshot::unavailable,"Stopped publication inspected inactive DSP");
    const auto context=engine->playbackCompileContext();check(context.renderCursor && context.renderCursor->read()->epoch==stopped.epoch,"Compile context lost shared clock");
    unsigned total=0;for(unsigned frames:{1u,7u,73u,256u}){
        process(*engine,frames);total+=frames;const auto s=snapshot(*engine);
        check(s.frame==total && s.frame==engine->position() && s.callbackFrames==frames && s.mode==PlaybackCursorMode::Playing && s.accepting,"Callback clock position/mode incoherent");
        check(s.generation==engine->playbackGeneration() && s.sampleRate==48000 && s.cachedFrames[0]==(64-total%64)%64 && s.cachedFrames[1]==255,"Actual native cache clock lost");
        check(s.replayFrame==0 && s.replayOrigin==Sf2ReplayOrigin::Linear && s.replayMask==1 && s.noteReplayMask==1,"Initial SF2 replay origin lost");
    }
    auto previous=snapshot(*engine);engine->seek(75);auto sought=snapshot(*engine);
    check(sought.epoch>previous.epoch && sought.frame==75 && !sought.accepting && sought.mode==PlaybackCursorMode::Stopped && sought.consumed,"Seek failed to retire epoch or consumed cursor");
    check(sought.replayFrame==75 && sought.replayOrigin==Sf2ReplayOrigin::Seek && sought.replayMask==1 && sought.noteReplayMask==1,"Seek SF2 replay origin lost");
    process(*engine,1);auto playing=snapshot(*engine);check(playing.epoch>sought.epoch && playing.frame==76 && playing.accepting,"Seek restart clock invalid");
    engine->setInputOnly(true);process(*engine,64);auto input=snapshot(*engine);check(input.frame==playing.frame && !input.accepting && input.mode==PlaybackCursorMode::InputOnly && input.epoch>playing.epoch,"Input-only clock advanced music or retained epoch");
    engine->setInputOnly(false);process(*engine,1);auto resumed=snapshot(*engine);check(resumed.epoch>input.epoch && resumed.accepting,"Input-only exit did not invalidate clock");
    check(!resumed.replayMask && !resumed.noteReplayMask,"Input-only time retained a fabricated continuous SF2 history");
    engine->setAuditionOnly(true);process(*engine,32);auto audition=snapshot(*engine);check(!audition.accepting && audition.mode==PlaybackCursorMode::Audition && audition.frame==resumed.frame,"Audition published a playable timeline");
    engine->setAuditionOnly(false);process(*engine,1);
    auto after=before;after.patterns[0].notes[0].pitch.value=449;const auto compile=engine->playbackCompileContext();auto update=compilePlaybackChange(before,after,compile);check(bool(update),"Clock edit plan not compiled");
    check(engine->queueCompiledPlayback(update,compile.generation)==PlaybackQueueResult::Queued,"Clock edit plan not queued");previous=snapshot(*engine);process(*engine,32);auto changed=snapshot(*engine);
    check(changed.epoch>previous.epoch && !changed.accepting && changed.generation==previous.generation,"Plan adoption did not invalidate render epoch");
    engine->mainThreadTick();process(*engine,1);check(snapshot(*engine).accepting,"Retired update did not release clock eligibility");
    auto raster=after;raster.channels[0].kind="raster";raster.channels[0].asset.clear();const auto sourceContext=engine->playbackCompileContext();auto source=compilePlaybackChange(after,raster,sourceContext);check(bool(source),"Clock source replacement not compiled");
    check(engine->queueCompiledPlayback(source,sourceContext.generation)==PlaybackQueueResult::Queued,"Clock source replacement not queued");process(*engine,64);auto transition=snapshot(*engine);
    check(transition.mode==PlaybackCursorMode::SourceTransition && !transition.accepting && transition.cachedFrames[0]==255 && !transition.noteReplayMask,"Clock describes old GUI-owned source during transition");
    process(*engine,256);check(snapshot(*engine).epoch>transition.epoch && snapshot(*engine).cachedFrames[0]==255,"Source fade completion did not retire clock");engine->mainThreadTick();
    engine->prepare(before,file.parent_path(),48000,true);engine->beginCountIn(1,1,64);process(*engine,73);auto counted=snapshot(*engine);
    check(counted.mode==PlaybackCursorMode::CountIn && !counted.accepting && counted.frame==0 && !counted.consumed,"Count-in clock exposed nonexistent note history");
    const auto remaining=unsigned(engine->countInRemaining());process(*engine,remaining+17);auto countedEnd=snapshot(*engine);
    check(countedEnd.mode==PlaybackCursorMode::Playing && countedEnd.frame==17 && countedEnd.callbackFrames==remaining+17 && countedEnd.epoch>counted.epoch,"Recursive count-in callback clock lost full callback size");
    previous=countedEnd;engine->beginPostroll();auto post=snapshot(*engine);check(post.mode==PlaybackCursorMode::Postroll && !post.accepting && post.epoch>previous.epoch,"Postroll did not retire clock");
    engine->stopProcessing();check(snapshot(*engine).mode==PlaybackCursorMode::Stopped && !snapshot(*engine).accepting,"Stop kept a usable clock");
    auto loop=before;loop.loopRange=true;loop.loopStart=Beat(0);loop.loopEnd=Beat(1,100);
    loop.patterns[0].midiControls={{newId(),Beat(0),loop.channels[0].id,0,7,100,false}};
    engine->prepare(loop,file.parent_path(),48000,true);engine->setLoop(true);process(*engine,128);previous=snapshot(*engine);process(*engine,128);auto wrapped=snapshot(*engine);
    check(wrapped.epoch>previous.epoch && wrapped.frame==16 && wrapped.transportIteration==240 && wrapped.loop && wrapped.loopEnd==240 && wrapped.cachedFrames[0]==48,"Loop wrap clock mixes old position/identity/cache");
    check(wrapped.replayFrame==0 && wrapped.replayOrigin==Sf2ReplayOrigin::Loop && wrapped.replayMask==1 && wrapped.noteReplayMask==1,"Loop SF2 replay origin lost");
    engine->setMidiLoopRecording(true);process(*engine,240);const auto recording=snapshot(*engine);
    check(recording.replayMask==0 && recording.noteReplayMask==1 && recording.transportIteration>wrapped.transportIteration,"Recording loop failed to separate full-history and current-note replay permissions");
    const auto retained=engine->playbackCompileContext().renderCursor;
    constexpr unsigned pass=240;
    const auto firstRecordingIteration=recording.transportIteration;
    check(!retained->completedSf2Loop(recording.generation,firstRecordingIteration),
        "Incomplete recording pass was published as history");
    process(*engine,pass);
    const auto completed=retained->completedSf2Loop(recording.generation,firstRecordingIteration);
    check(completed && completed->planRevision==recording.planRevision && completed->frame==0 &&
        completed->loopEnd==pass && completed->cachedFrames[0]==(recording.cachedFrames[0]+recording.frame)%64 &&
        completed->cachedFrames[1]==PlaybackCursorSnapshot::unavailable && completed->noteReplayMask==1,
        "Completed SF2 pass lost its start, end, revision or exact native phase");
    const auto previousRevision=snapshot(*engine);
    auto revision=loop;
    revision.patterns[0].notes[0].pitch.value=449;
    revision.patterns[0].midiControls.front().value=53;
    check(engine->queuePlaybackUpdate(loop,revision,true),"Recording history seam edit was not queued");
    process(*engine,pass);
    const auto adopted=snapshot(*engine);
    check(adopted.planRevision!=previousRevision.planRevision,"Audio adoption did not identify the new plan");
    const auto old=retained->completedSf2Loop(recording.generation,previousRevision.transportIteration);
    check(old && old->planRevision==previousRevision.planRevision,"Seam adoption rewrote outgoing plan revision");
    engine->mainThreadTick();
    const auto oldContext=engine->playbackCompileContext();
    const auto outgoingPlan=oldContext.retiredSf2LoopPlan(previousRevision.transportIteration);
    const auto noteHz=[](const RenderPlan &plan){
        for(const auto &event:plan.events)if(event.on && !event.pitch && !event.expression)return event.hz;
        return 0.;
    };
    const auto volume=[](const RenderPlan &plan){
        for(const auto &event:plan.midiEvents)if(event.kind==0 && event.controller==7)return event.value;
        return 0u;
    };
    check(outgoingPlan && outgoingPlan->loopEnd==pass && noteHz(*outgoingPlan)==431 &&
        volume(*outgoingPlan)==100 && !outgoingPlan->midiInitial.empty(),
        "Retired plan lost the actual score of the outgoing pass");
    process(*engine,pass);
    const auto incoming=retained->completedSf2Loop(recording.generation,adopted.transportIteration);
    check(incoming && incoming->planRevision==adopted.planRevision,"Incoming loop has wrong completed revision");
    const auto interrupted=snapshot(*engine);
    auto middle=revision;
    middle.patterns[0].notes[0].pitch.value=455;
    check(engine->queuePlaybackUpdate(revision,middle),"Mid-pass history fixture edit was not queued");
    process(*engine,pass);
    engine->mainThreadTick();
    const auto newerContext=engine->playbackCompileContext();
    const auto incomingPlan=newerContext.retiredSf2LoopPlan(adopted.transportIteration);
    check(incomingPlan && noteHz(*incomingPlan)==449 && volume(*incomingPlan)==53 &&
        noteHz(*outgoingPlan)==431 && volume(*outgoingPlan)==100,
        "New plan retirement overwrote an earlier worker snapshot");
    const auto phaseClock=snapshot(*engine);
    process(*engine,phaseClock.cachedFrames[0]?phaseClock.cachedFrames[0]:64);
    const auto handoff=snapshot(*engine);
    check(handoff.cachedFrames[0]==0,"Tail handoff fixture missed the native boundary");
    auto replayed=std::async(std::launch::async,[&,newerContext]{
        check(!Sf2HistoryReplay::prepareRetiredLoopTail(newerContext,handoff,
            adopted.transportIteration,0,handoff.frame+1),"Tail replay accepted a non-native boundary");
        return Sf2HistoryReplay::prepareRetiredLoopTail(newerContext,handoff,
            adopted.transportIteration,0,handoff.frame);
    });
    auto donor=replayed.get();
    check(bool(donor),"Worker could not render the archived pass through its release");
    const auto id=incomingPlan->events.front().id;
    auto *receiver=dynamic_cast<Sf2Instrument *>(engine->instrument(0));
    std::array<PlaybackVoiceRef,128> voices{};
    const auto count=receiver->playbackVoices(voices);
    std::uint64_t tailInstance=0;
    for(std::size_t index=0;index<count;++index)if(voices[index].id==id &&
        voices[index].playback.iteration==adopted.transportIteration && voices[index].releasing)
        tailInstance=voices[index].instance;
    Sf2NoteRecipe recipe;
    check(tailInstance && donor->instrument().captureNoteRecipe(id,0,recipe) &&
        recipe.noteOffSent && recipe.hz==449 && recipe.playback.iteration==adopted.transportIteration,
        "Worker and receiver did not retain the archived pass's released voice");
    std::array<float,128> expected{},rebuilt{};
    check(receiver->previewNoteQuantum(id,expected,tailInstance) &&
        donor->instrument().previewNoteQuantum(id,rebuilt,recipe.instance),"Could not compare exact historical tail");
    double error=0,peak=0;
    for(std::size_t index=0;index<expected.size();++index){
        error=std::max(error,std::abs(double(expected[index])-rebuilt[index]));
        peak=std::max(peak,std::abs(double(expected[index])));
    }
    check(error<=1e-6 && peak>1e-5,"Rebuilt historical tail differed from the actual native voice");
    const Sf2Instrument::RestoreRequest restore{&donor->instrument(),id,recipe.instance,
        std::int64_t(handoff.transportIteration-adopted.transportIteration),true,tailInstance};
    probe::Allocations tailAllocation;
    probe::enter(&tailAllocation);
    const auto applied=receiver->restoreNotesAtBoundary({&restore,1});
    probe::leave();
    check(applied && !tailAllocation.allocations && !tailAllocation.deallocations,
        "Rebuilt tail did not transfer cleanly into the live SF2");
    donor.reset();
    process(*engine,64);
    check(!newerContext.retiredSf2LoopPlan(interrupted.transportIteration),
        "Mixed-revision pass resolved to a retired plan");
    check(!retained->completedSf2Loop(recording.generation,interrupted.transportIteration),
        "Mixed-revision pass was marked as a single replayable plan");
    const auto pitchHistory=retained->completedSf2History(recording.generation,interrupted.transportIteration);
    check(pitchHistory && pitchHistory->count==1,"A held-pitch edit discarded the completed pass");
    for(unsigned i=0;i<18;++i)process(*engine,pass);
    check(!retained->completedSf2Loop(recording.generation,firstRecordingIteration),
        "Completed loop history did not evict an expired slot");
    const auto last=snapshot(*engine);
    check(bool(retained->completedSf2Loop(last.generation,last.transportIteration-pass)),
        "Newest completed recording loop was not retained");
    engine->seek(0);
    check(!retained->completedSf2Loop(last.generation,last.transportIteration-pass) &&
        !oldContext.retiredSf2LoopPlan(previousRevision.transportIteration) && noteHz(*outgoingPlan)==431,
        "Seek retained old history eligibility or invalidated a worker-owned plan");
    previous=snapshot(*engine);engine.reset();const auto closed=retained->read();
    check(closed && !closed->accepting && closed->mode==PlaybackCursorMode::Stopped && closed->epoch>previous.epoch,"Retained worker clock remained live after engine destruction");
    mixedRevisionTail(file,false);
    mixedRevisionTail(file,true);
    std::cout<<"PASS engine playback cursor: actual SF2 cache phase, compile-worker lifetime, seeks/restarts, input/audition/count-in/postroll, plan/source adoption, loop identity, stopped destruction and zero host C++ callback allocations\n";return 0;
}catch(const std::exception &e){std::cerr<<e.what()<<'\n';return 1;}}
