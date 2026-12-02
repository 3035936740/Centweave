// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "engine/PlaybackCompiler.h"
#include "engine/Sf2PreparedRestore.h"
#include "engine/Sf2RestorePreparation.h"
#include "core/Paths.h"
#include "engine/MidiPlayback.h"
#include "instruments/sf2/Sf2Velocity.h"
#include "Sf2ExpressionTestAccess.h"
#include "../tools/RealtimeAllocationTrace.h"
#include <algorithm>
#include <chrono>
#include <cmath>
#include <future>
#include <iostream>
#include <stdexcept>
#include <thread>
#include <string_view>
using namespace cw;
namespace {
void check(bool b,const char *s){if(!b)throw std::runtime_error(s);}
std::vector<float> render(AudioEngine &e,unsigned frames){std::vector<float> data(frames*2);unsigned offset=0;while(offset<frames){const auto n=std::min(113u,frames-offset);probe::Allocations trace;probe::enter(&trace);e.process(data.data()+offset*2,n);probe::leave();check(!trace.allocations && !trace.deallocations,"Automatic SF2 callback allocated/deleted host objects");offset+=n;}return data;}
void equal(const auto &a,const auto &b){double error=0,energy=0;check(a.size()==b.size(),"PCM length mismatch");for(std::size_t i=0;i<a.size();++i){error=std::max(error,std::abs(double(a[i])-b[i]));energy+=double(b[i])*b[i];}if(error>1e-6)std::cerr<<"Automatic SF2 PCM error="<<error<<'\n';check(error<=1e-6 && energy>1e-12,"Automatic SF2 differs from independent continuous audio");}
Document song(const std::filesystem::path &file,bool crop,unsigned gate=0){
    Document d;d.bpm=120;d.masterGain=1;d.channels[0].kind="sf2";d.channels[0].asset=pathToUtf8(file);
    auto ch=d.channels[0];ch.id=newId();d.channels.push_back(ch);
    d.patterns[0].notes={{newId(),Beat(0),Beat(12),{PitchBinding::AbsoluteHz,431},.6,d.channels[0].id},{newId(),Beat(0),Beat(12),{PitchBinding::AbsoluteHz,439},.3,d.channels[0].id},{newId(),Beat(0),Beat(12),{PitchBinding::AbsoluteHz,777},.2,d.channels[1].id}};
    d.patterns[0].notes[0].pitchCurve={{Beat(0),0},{Beat(1,4),32}};d.clips[0].length=Beat(16);if(crop)d.clips[0].sourceOffset=Beat(1,4);
    for(unsigned ch=0;ch<2;++ch)d.patterns[0].midiControls.push_back({newId(),Beat(0),d.channels[ch].id,0,7,100,false});
    if(gate){for(unsigned i=0;i<2;++i)d.patterns[0].notes[i].duration=Beat(1,3);d.patterns[0].midiControls.push_back({newId(),Beat(1,8),d.channels[0].id,0,gate==1?64u:66u,127,false});}
    d.patterns[0].midiControls.push_back({newId(),Beat(1,2),d.channels[0].id,0,120,0,false});return d;
}
}

static int replacementSuite(char **argv,bool pedalCases=false,bool sameBinCases=false,bool retiredCases=false){
    unsigned cases=0,retiredPhysical=0,reusedPhysical=0,audibleRetired=0,audibleReused=0;std::uint64_t values=0;double maximum=0,retiredDelta=0;
    for(unsigned font=1;font<3;++font)for(unsigned rate:{44100u,48000u})for(bool crop:{false,true})for(bool controls:{false,true})for(unsigned pedal=pedalCases?1u:0u;pedal<=((pedalCases || sameBinCases)?2u:0u);++pedal)for(unsigned kind=sameBinCases?4u:0u;kind<(sameBinCases?5u:4u);++kind){
        const auto file=std::filesystem::absolute(pathFromUtf8(argv[font]));auto before=song(file,crop),after=before;
        std::erase_if(before.patterns[0].midiControls,[](const auto &e){return e.controller==120;});if(!controls)before.patterns[0].midiControls.clear();after=before;
        if(pedal){
            before.patterns[0].midiControls.push_back({newId(),Beat(1,16),before.channels[0].id,0,pedal==1?64u:66u,127,false});
            before.patterns[0].midiControls.push_back({newId(),Beat(3),before.channels[0].id,0,pedal==1?64u:66u,0,false});
            if(kind<2 || kind==4)before.patterns[0].notes[0].duration=Beat(5,4);
            after=before;
        }
        if(retiredCases){
            // Keep an independent channel audible after the edited Clip ends.
            Pattern independent;independent.id=newId();independent.name="independent";
            for(const auto &note:before.patterns[0].notes)if(note.channelId==before.channels[1].id)independent.notes.push_back(note);
            for(const auto &event:before.patterns[0].midiControls)if(event.channelId==before.channels[1].id)independent.midiControls.push_back(event);
            std::erase_if(before.patterns[0].notes,[&](const auto &note){return note.channelId==before.channels[1].id;});
            std::erase_if(before.patterns[0].midiControls,[&](const auto &event){return event.channelId==before.channels[1].id;});
            if(before.patterns[0].midiControls.empty())before.patterns[0].midiControls.push_back({newId(),Beat(0),before.channels[0].id,0,7,100,false});
            before.clips[0].length=Beat(3,2);
            Clip independentClip;independentClip.id=newId();independentClip.patternId=independent.id;independentClip.length=Beat(16);independentClip.row=1;
            before.patterns.push_back(std::move(independent));before.clips.push_back(independentClip);
            if(controls){
                Pattern reuse;reuse.id=newId();reuse.name="controller-reuse";
                auto note=before.patterns[0].notes[0];note.id=newId();note.pitch.value=887;note.pitchCurve.clear();note.velocity=.13;reuse.notes.push_back(note);
                reuse.midiControls={{newId(),Beat(0),before.channels[0].id,0,7,37,false},{newId(),Beat(0),before.channels[0].id,0,10,107,false},{newId(),Beat(1,2),before.channels[0].id,0,7,70,false},{newId(),Beat(1,2),before.channels[0].id,0,10,20,false}};
                Clip recycled;recycled.id=newId();recycled.patternId=reuse.id;recycled.start=Beat(1537,1024);recycled.length=Beat(16);recycled.row=2;
                before.patterns.push_back(std::move(reuse));before.clips.push_back(recycled);
            }
            after=before;
        }
        if(kind==4)after.patterns[0].notes[0].velocity=.599;
        if(kind==0)after.patterns[0].notes[0].velocity=.29;
        if(kind==1)after.patterns[0].notes[0].start=Beat(1,8);
        if(kind==2)after.patterns[0].notes[0].duration=Beat(5,4);
        if(kind==3){before.patterns[0].notes[0].duration=Beat(5,4);after.patterns[0].notes[0].duration=Beat(12);}
        auto engine=std::make_unique<AudioEngine>(),oldReference=std::make_unique<AudioEngine>(),newReference=std::make_unique<AudioEngine>();
        engine->prepare(before,file.parent_path(),rate,true);oldReference->prepare(before,file.parent_path(),rate,true);newReference->prepare(after,file.parent_path(),rate,true);
        auto *receiver=engine->instrument(0),*unrelated=engine->instrument(1);const auto generation=engine->playbackGeneration();
        auto advance=[&](unsigned count){render(*engine,count);render(*oldReference,count);render(*newReference,count);};
        advance(rate*3/4+(retiredCases?128:0));
        std::uint64_t retiredId=0;
        if(retiredCases){
            const auto plan=compilePlayback(before,rate);
            for(const auto &event:plan.events)if(event.on && !event.pitch && !event.expression && event.channel==0 && std::abs(event.velocity-.6)<1e-12 && event.midi.context==midiClipContext(before.clips[0].id,0)){retiredId=event.id;break;}
            check(retiredId!=0,"Retired Clip runtime voice not found");
            const auto state=Sf2ExpressionTestAccess::binding(*engine->instrument(0),retiredId);
            if(state.layers){check(state.released && !state.bound && state.volume==100,"Retired Clip voice bound to a reused row or lost private CC7");++retiredPhysical;if(controls){check(state.reused,"Following Clip did not reuse the retired controller row");++reusedPhysical;}}
        }
        for(unsigned direction=0;direction<2;++direction){
            const auto &from=direction?after:before,&to=direction?before:after;
            PlaybackCompiler compiler;compiler.submit(std::make_shared<const Document>(from),std::make_shared<const Document>(to),engine->playbackCompileContext());
            std::unique_ptr<PlaybackCompiler::Result> ready;const auto limit=std::chrono::steady_clock::now()+std::chrono::seconds(15);
            while(!(ready=compiler.take())){check(std::chrono::steady_clock::now()<limit,"Replacement compiler deadline expired");advance(64);std::this_thread::sleep_for(std::chrono::milliseconds(1));}
            if(!ready->error.empty())std::cerr<<"Replacement preparation: font="<<font<<" rate="<<rate<<" crop="<<crop<<" kind="<<kind<<" direction="<<direction<<" error="<<ready->error<<'\n';
            if(!ready->update || (!(pedalCases || sameBinCases) && (!ready->update->sf2Restore || !ready->update->adoptionTime))){std::cerr<<"Missing replacement: font="<<font<<" rate="<<rate<<" crop="<<crop<<" kind="<<kind<<" direction="<<direction;if(ready->update)std::cerr<<" controlMask="<<ready->update->midiControlMask<<" gates="<<ready->update->hasMidiGateEdits<<" safe="<<ready->update->safeUntil;std::cerr<<'\n';}
            check(!ready->retryMidi && ready->error.empty() && ready->update && (pedalCases || sameBinCases || (ready->update->sf2Restore && ready->update->adoptionTime)),"Same-ID SF2 replacement was not prepared");
            if(sameBinCases)check(!ready->update->sf2Restore && !ready->update->adoptionTime,"Same-bin velocity edit unnecessarily rebuilt/delayed SF2 playback");
            auto packet=ready->update->sf2Restore;const auto frame=ready->update->adoptionTime?ready->update->adoptionTime->frame:engine->position();
            check(engine->queueCompiledPlayback(ready->update,ready->generation)==PlaybackQueueResult::Queued,"Same-ID replacement publication rejected");
            advance(unsigned(frame-engine->position()));
            if(retiredCases){const auto state=Sf2ExpressionTestAccess::binding(*(direction?oldReference:newReference)->instrument(0),retiredId);if(state.layers){check(state.released && !state.bound && state.volume==100,"Target tail lost its retired context/private CC7");++retiredPhysical;if(controls){check(state.reused,"Target tail lost controller-row reuse proof");++reusedPhysical;}}}
            const auto actual=render(*engine,2048),oldAudio=render(*oldReference,2048),newAudio=render(*newReference,2048);
            const auto &prior=direction?newAudio:oldAudio,&next=direction?oldAudio:newAudio;
            double error=0,energy=0,delta=0;
            for(std::size_t i=0;i<actual.size();++i){
                const double blend=packet?std::min(1.,double(i/2+1)/64):1.;
                const double expected=double(prior[i])*(1-blend)+double(next[i])*blend;
                check(std::isfinite(actual[i]),"Same-ID replacement generated nonfinite audio");
                error=std::max(error,std::abs(double(actual[i])-expected));energy+=expected*expected;delta=std::max(delta,std::abs(double(prior[i])-next[i]));++values;
            }
            if(error>1e-6 || (packet && packet->state()!=Sf2PreparedRestore::State::Complete))std::cerr<<"Replacement result: font="<<font<<" rate="<<rate<<" crop="<<crop<<" kind="<<kind<<" direction="<<direction<<" pedal="<<pedal<<" packet="<<(packet?int(packet->state()):-1)<<" reason="<<(packet?int(packet->error()):-1)<<" error="<<error<<'\n';
            check(error<=1e-6 && energy>1e-12 && (!packet || packet->state()==Sf2PreparedRestore::State::Complete),"Same-ID replacement PCM/fade differs from independent old/new playback");
            engine->mainThreadTick();check(!engine->takePlanRejection() && !engine->playbackUpdatePending(),"Replacement retirement failed");
            check(engine->instrument(0)==receiver && engine->instrument(1)==unrelated && engine->playbackGeneration()==generation,"Same-ID replacement restarted receiver, unrelated channel or transport");
            if(retiredCases){
                retiredDelta=std::max(retiredDelta,delta);if(delta>1e-5){++audibleRetired;if(controls)++audibleReused;}
                // Future controls for the new Clip must not reach retired DSP.
                const auto more=render(*engine,4096),oldMore=render(*oldReference,4096),newMore=render(*newReference,4096);
                const auto &wanted=direction?oldMore:newMore;
                for(std::size_t i=0;i<more.size();++i){check(std::isfinite(more[i]),"Retired tail became nonfinite after later Clip controls");error=std::max(error,std::abs(double(more[i])-wanted[i]));++values;}
                const auto binding=Sf2ExpressionTestAccess::binding(*engine->instrument(0),retiredId);
                if(binding.layers)check(binding.released && !binding.bound && binding.volume==100,"Later Clip controls rebound or changed the retired tail");
                check(error<=1e-6,"Later Clip controls corrupted retired-tail audio");
            }
            if(pedal && engine->position()<rate*7/4){
                const auto count=unsigned(rate*7/4-engine->position());
                const auto tail=render(*engine,count),oldTail=render(*oldReference,count),newTail=render(*newReference,count);
                const auto &wanted=direction?oldTail:newTail;
                for(std::size_t i=0;i<tail.size();++i){check(std::isfinite(tail[i]),"Pedal release generated nonfinite audio");error=std::max(error,std::abs(double(tail[i])-wanted[i]));++values;}
                if(error>1e-6)std::cerr<<"Pedal release mismatch: font="<<font<<" rate="<<rate<<" crop="<<crop<<" controls="<<controls<<" pedal="<<pedal<<" kind="<<kind<<" direction="<<direction<<" error="<<error<<'\n';
                check(error<=1e-6,"Pedal release after live edit differs from uninterrupted target");
            }
            maximum=std::max(maximum,error);++cases;
        }
    }
    if(retiredCases){std::cout<<"Physical retired tail observations="<<retiredPhysical<<"; reused controller row observations="<<reusedPhysical<<"; audible changes="<<audibleRetired<<"/"<<audibleReused<<"; max old/new delta="<<retiredDelta<<'\n';check(retiredPhysical>0 && reusedPhysical>0 && audibleRetired>0 && audibleReused>0,"Retired/reused scenario lacked physical and audible tail evidence");}
    std::cout<<(retiredCases?"PASS retired-context SF2 edits: ":sameBinCases?"PASS equivalent-velocity SF2 edits: ":pedalCases?"PASS pedal-held SF2 replacement: ":"PASS same-ID SF2 replacement: ")<<cases<<" forward/undo PCM cases; "<<values<<" sample values; max error="<<maximum<<"; two fonts/rates, cropped/full clips; unchanged receivers; zero host C++ callback new/delete"<<(sameBinCases?"; direct updates without donor/adoption delay":pedalCases?"; sustain/sostenuto gates and prepared stem fades":"; velocity/onset/release/revive and prepared stem fades")<<"\n";return 0;
}

static int recordingLoopGuardSuite(char **argv){
    unsigned cases=0,coexisting=0,ordinaryPrepared=0,recordingPrepared=0,recordingRefused=0;
    for(unsigned font=1;font<3;++font)for(unsigned rate:{44100u,48000u})for(bool crop:{false,true})for(bool recording:{false,true}){
        const auto file=std::filesystem::absolute(pathFromUtf8(argv[font]));auto before=song(file,crop),after=before;
        std::erase_if(before.patterns[0].midiControls,[](const auto &e){return e.controller==120;});before.loopRange=true;before.loopStart=Beat(0);before.loopEnd=Beat(1,2);after=before;after.patterns[0].notes[0].velocity=.29;
        auto engine=std::make_unique<AudioEngine>(),reference=std::make_unique<AudioEngine>();
        for(auto *source:{engine.get(),reference.get()}){source->prepare(before,file.parent_path(),rate,true);source->setLoop(true);source->setMidiLoopRecording(recording);render(*source,rate/4+1);}
        const auto cursor=engine->playbackCursorSnapshot();check(cursor && cursor->accepting && cursor->transportIteration!=0 && cursor->replayOrigin==Sf2ReplayOrigin::Loop,"Loop guard fixture did not enter its second iteration");
        auto *instrument=engine->instrument(0);std::array<PlaybackVoiceRef,128> voices{};const auto count=instrument->playbackVoices(voices);bool old=false,current=false;
        for(std::size_t i=0;i<count;++i){old|=voices[i].playback.iteration<cursor->transportIteration;current|=voices[i].playback.iteration==cursor->transportIteration;}
        check(current,"Loop guard has no current-iteration voice");if(recording && old)++coexisting;if(!recording)check(!old,"Ordinary loop unexpectedly retained old-iteration voices");
        auto context=engine->playbackCompileContext();auto update=compilePlaybackChange(before,after,context);check(update && update->midiControlMask,"Loop velocity edit did not reach reconstruction classification");
        const bool prepared=prepareAutomaticSf2Restore(*update,before,after,context);
        if(recording){
            check((cursor->replayMask&1)==0 && (cursor->noteReplayMask&1)!=0 && prepared && update->sf2Restore && update->sf2Restore->currentOnlyMask()==1,"Note-only recording-loop replay permission missing");++recordingPrepared;
            auto lost=*cursor;lost.noteReplayMask=0;check(!update->sf2Restore->replayAvailable(lost),"Note-only packet ignored lost replay permission");
            const auto saved=update->sf2CurrentIterationMask;update->sf2CurrentIterationMask=0;check(!update->sf2Restore->compatible(*update),"Current-only packet accepted a plan without permission");update->sf2CurrentIterationMask=saved;
            auto mixed=after;mixed.patterns[0].midiControls[0].value=60;auto unsafe=compilePlaybackChange(before,mixed,context);
            auto unavailable=context;auto clock=std::make_shared<PlaybackCursorMailbox>();clock->publish(lost);unavailable.renderCursor=clock;
            check(unsafe && !prepareAutomaticSf2Restore(*unsafe,before,mixed,unavailable) && !unsafe->sf2Restore && !unsafe->adoptionTime,"Recording-loop CC edit accepted an unknown current-iteration history");++recordingRefused;
        }
        else{check((cursor->replayMask&1)!=0 && prepared && update->sf2Restore && update->adoptionTime,"Ordinary-loop positive replay preparation failed");++ordinaryPrepared;}
        // Neither preparing nor refusing publishes or changes the receiver.
        equal(render(*engine,256),render(*reference,256));check(engine->instrument(0)==instrument && engine->playbackGeneration()==context.generation && !engine->playbackUpdatePending(),"Loop preflight mutated or queued the playing receiver");++cases;
    }
    check(coexisting>0 && ordinaryPrepared==8 && recordingPrepared==8 && recordingRefused==8,"Loop guard lacked coexisting old/current voices or positive/negative controls");
    std::cout<<"PASS real recording-loop guard: "<<cases<<" cases; physical old/current coexistence="<<coexisting<<"; ordinary-loop preparations="<<ordinaryPrepared<<"; current-only recording preparations="<<recordingPrepared<<"; incomplete CC recording-loop replays refused="<<recordingRefused<<"; unchanged PCM/source/generation and zero host C++ callback new/delete\n";return 0;
}


static int recordingNoteUpdateSuite(char **argv,bool undo=false,bool linear=false,bool shortLoop=false,bool mixedPitch=false,unsigned expressionMode=0,bool reverseExpression=false,unsigned controlMode=0,bool sameChannelPitch=false,bool futureControls=false,bool boundaryExpression=false,bool boundaryCc=false){
    const bool controls=controlMode!=0;
    const bool programs=controlMode==2;
    unsigned cases=0,oldPhysical=0,preservedOld=0,seams=0;std::uint64_t values=0;double maximum=0;
    auto sumEqual=[&](const std::vector<float> &actual,const std::vector<float> &tail,const std::vector<float> &old,const std::vector<float> &next,unsigned phase){
        double error=0,energy=0;
        for(std::size_t i=0;i<actual.size();++i){const double blend=phase==1?std::min(1.,double(i/2+1)/64):phase==2?1.:0.;const double expected=tail[i]+(phase==2?next[i]:old[i]*(1-blend)+next[i]*blend);check(std::isfinite(actual[i]),"Recording-loop update became nonfinite");error=std::max(error,std::abs(double(actual[i])-expected));energy+=expected*expected;++values;}
        if(error>1e-6)std::cerr<<"Recording-loop independent-stem phase="<<phase<<" error="<<error<<'\n';check(error<=1e-6 && energy>1e-12,"Recording-loop audio differs from unchanged old tails plus target current iteration");maximum=std::max(maximum,error);
    };
    for(unsigned font=1;font<(programs?2u:3u);++font)for(unsigned rate:{44100u,48000u})for(bool crop:{false,true})for(unsigned kind=0;kind<2;++kind){
        const auto file=std::filesystem::absolute(pathFromUtf8(argv[font]));auto before=song(file,crop),after=before;
        std::erase_if(before.patterns[0].midiControls,[](const auto &e){return e.controller==120;});before.loopRange=true;before.loopStart=Beat(0);before.loopEnd=programs?Beat(1,8):shortLoop?Beat(1,4):Beat(1);after=before;
        if(kind==0){if(!undo)after.patterns[0].notes[0].velocity=.29;}else after.patterns[0].notes[0].start=Beat(1,128);
        if(expressionMode){
            before.patterns[0].notes[0].pressureCurve={{Beat(0),.2},{Beat(1,128),.35}};before.patterns[0].notes[0].brightnessCurve={{Beat(0),.3},{Beat(1,128),.4}};
            after.patterns[0].notes[0].pressureCurve={{Beat(0),.8},{Beat(1,128),.65}};after.patterns[0].notes[0].brightnessCurve={{Beat(0),.9},{Beat(1,128),.7}};
            if(expressionMode==2 && kind==0)after.patterns[0].notes[0].velocity=.599;
            if(expressionMode>=3){after.patterns[0].notes[0].velocity=before.patterns[0].notes[0].velocity;after.patterns[0].notes[0].start=before.patterns[0].notes[0].start;
                if(expressionMode==3){after.patterns[0].notes[0].brightnessCurve=before.patterns[0].notes[0].brightnessCurve;if(kind)after.patterns[0].notes[0].pressureCurve.clear();}
                else {after.patterns[0].notes[0].pressureCurve=before.patterns[0].notes[0].pressureCurve;if(kind)after.patterns[0].notes[0].brightnessCurve.clear();}
            }
        }
        if(expressionMode>=5){before.patterns[0].notes[0].pressureCurve={{Beat(0),.2,true}};before.patterns[0].notes[0].brightnessCurve={{Beat(0),.3,true}};
            auto &curve=expressionMode==5?before.patterns[0].notes[0].pressureCurve:before.patterns[0].notes[0].brightnessCurve;curve.push_back({Beat(3,4),.4,true});after=before;
            auto &target=expressionMode==5?after.patterns[0].notes[0].pressureCurve:after.patterns[0].notes[0].brightnessCurve;if(kind)target.push_back({Beat(7,8),.8,true});else target.back().value=.8;}
        if(controls){
            if(kind && !programs){
                before.patterns[0].notes[0].duration=Beat(13,48);
                before.patterns[0].midiControls.push_back({newId(),Beat(1,16),before.channels[0].id,0,64,127,false});
            }
            after=before;
            for(auto &event:after.patterns[0].midiControls){
                if(event.controller==7)event.value=kind?53:71;
                if(event.controller==64)event.value=0;
            }
            if(programs){
                for(const auto &channel:after.channels){
                    if(kind)after.patterns[0].midiControls.push_back({newId(),Beat(0),channel.id,0,32,2,false});
                    MidiControlEvent program;
                    program.id=newId();
                    program.channelId=channel.id;
                    program.kind=MidiControlKind::ProgramChange;
                    program.controller=kind?3:1;
                    after.patterns[0].midiControls.push_back(program);
                }
                after.patterns[0].notes.front().pitchCurve={{Beat(0),0},{Beat(1,128),-41,true}};
            }
        }
        const auto controlChannel=kind;
        std::uint64_t controlFrame=UINT64_MAX;
        if(futureControls){
            const auto at=kind==0 || boundaryExpression?Beat::fromDouble(before.clips[0].sourceOffset.value()+.2):Beat(7,8);
            const MidiControlEvent original{newId(),at,before.channels[controlChannel].id,0,7,97,false};
            auto revised=original;revised.value=43;
            before.patterns[0].midiControls.push_back(original);
            after.patterns[0].midiControls.push_back(revised);
            for(const auto &event:compilePlayback(after,rate).midiEvents)
                if(event.channel==controlChannel && event.kind==0 && event.controller==7 && event.value==43)
                    controlFrame=event.frame;
            check(controlFrame!=UINT64_MAX,"Missing future volume edge");
        }
        unsigned expressionFrame=0;
        std::uint64_t expressionId=0;
        if(boundaryExpression){
            const auto loopFrames=unsigned(std::llround(TempoMap(before).secondsAt(before.loopEnd.value())*rate));
            const auto phase=linear?0u:(64-loopFrames%64)%64;
            expressionFrame=unsigned(controlFrame-64-(controlFrame-64-phase)%64);
            const auto addEdge=[&](Document &doc,double threshold){
                auto &note=doc.patterns[0].notes[0];
                auto &curve=kind==0?note.pressureCurve:note.brightnessCurve;
                const auto age=Beat::fromDouble(doc.clips[0].sourceOffset.value()+2.*expressionFrame/rate-note.start.value());
                curve={{Beat{},.05,true},{age,threshold,true}};
                const auto events=compilePlayback(doc,rate).events;
                const auto edge=std::ranges::find_if(events,[&](const auto &event){
                    return event.channel==0 && event.frame==expressionFrame && event.expression==kind+1 &&
                           event.expressionValue==threshold;
                });
                check(edge!=events.end(),"Missing authored expression at the native adoption frame");
                expressionId=edge->id;
            };
            addEdge(before,.94);
            addEdge(after,.58);
            if(boundaryCc){
                const auto at=Beat::fromDouble(before.clips[0].sourceOffset.value()+2.*expressionFrame/rate);
                // Exercise the shared CC lane and then the per-note modulation
                // at one native boundary, with a later changed CC7 still queued.
                for(const auto &[number,value]:std::array<std::pair<unsigned,unsigned>,6>{{{7,71},{1,93},{10,105},{21,86},{11,82},{1,101}}}){
                    const MidiControlEvent cc{newId(),at,before.channels[0].id,0,number,value,false};
                    before.patterns[0].midiControls.push_back(cc);
                    after.patterns[0].midiControls.push_back(cc);
                }
                for(auto *doc:{&before,&after})
                    std::stable_sort(doc->patterns[0].midiControls.begin(),doc->patterns[0].midiControls.end(),
                        [](const auto &a,const auto &b){return a.at.value()<b.at.value();});
            }
        }
        auto referenceAfter=after;std::uint64_t pitchId=0;
        const auto pitchChannel=sameChannelPitch?0u:1u;
        if(mixedPitch){
            auto &note=after.patterns[0].notes[sameChannelPitch?1:2];
            const auto originalHz=note.pitch.value;
            note.pitch.value=889;
            for(const auto &event:compilePlayback(before,rate).events)
                if(event.channel==pitchChannel && event.hz==originalHz && event.on && !event.pitch && !event.expression){pitchId=event.id;break;}
            check(pitchId!=0,"Mixed channel pitch ID missing");
        }
        auto engine=std::make_unique<AudioEngine>(),tail=std::make_unique<AudioEngine>(),oldCurrent=std::make_unique<AudioEngine>(),newCurrent=std::make_unique<AudioEngine>();
        engine->prepare(before,file.parent_path(),rate,true);tail->prepare(before,file.parent_path(),rate,true);oldCurrent->prepare(before,file.parent_path(),rate,true);newCurrent->prepare(referenceAfter,file.parent_path(),rate,true);
        engine->setLoop(!linear);engine->setMidiLoopRecording(!linear);tail->setLoop(false);oldCurrent->setLoop(false);newCurrent->setLoop(false);
        if(!linear){const auto loopFrames=unsigned(std::llround(TempoMap(before).secondsAt(before.loopEnd.value())*rate));render(*engine,loopFrames);render(*tail,loopFrames);}
        for(std::size_t channel=0;channel<before.channels.size();++channel){
            const auto cache=dynamic_cast<Sf2Instrument *>(engine->instrument(channel))->cachedNativeFrames();check(cache && *cache<64,"Loop stem phase unavailable");
            const auto phase=(64-*cache)%64;
            for(auto *current:{oldCurrent.get(),newCurrent.get()})if(phase){std::array<float,128> silence{};current->instrument(channel)->render(silence.data(),int(phase));for(unsigned n=0;n<2*phase;++n)check(silence[n]==0,"Current-iteration reference prephase was not silent");}
            tail->instrument(channel)->releaseAllNotes((std::uint64_t(1)<<62)-1);tail->instrument(channel)->clearMidiControls(true);
        }
        tail->beginPostroll();
        const auto warm=render(*engine,64),warmTail=render(*tail,64),warmOld=render(*oldCurrent,64),warmNew=render(*newCurrent,64);sumEqual(warm,warmTail,warmOld,warmNew,false);
        const auto cursor=*engine->playbackCursorSnapshot();check(linear ? cursor.transportIteration==0 && cursor.replayMask : cursor.transportIteration!=0 && !cursor.replayMask && cursor.noteReplayMask,"Recording-loop current-only clock not published");
        std::array<PlaybackVoiceRef,128> registry{};const auto count=engine->instrument(0)->playbackVoices(registry);std::vector<PlaybackVoiceRef> older;
        for(std::size_t i=0;i<count;++i)if(registry[i].playback.iteration<cursor.transportIteration){older.push_back(registry[i]);++oldPhysical;}
        auto *receiver=engine->instrument(0);const auto generation=engine->playbackGeneration();
        auto advance=[&](unsigned count){render(*engine,count);render(*tail,count);render(*oldCurrent,count);render(*newCurrent,count);};
        advance(programs?64:512); // The edited events are now in the current-iteration past.
        if(undo){
            const auto plan=compilePlayback(before,rate);std::uint64_t id=0;
            for(const auto &event:plan.events)if(event.on && !event.pitch && !event.expression && event.channel==0 && std::abs(event.velocity-.6)<1e-12){id=event.id;break;}
            check(id!=0,"Deleted runtime note not found");
            auto missing=before;missing.patterns[0].notes.erase(missing.patterns[0].notes.begin());
            auto context=engine->playbackCompileContext();auto deletion=compilePlaybackChange(before,missing,context);
            check(deletion && engine->queueCompiledPlayback(deletion,context.generation)==PlaybackQueueResult::Queued,"Playing-note deletion not queued");
            oldCurrent->instrument(0)->noteOff(id);
            const auto deleted=render(*engine,64),deletedTail=render(*tail,64),deletedOld=render(*oldCurrent,64),deletedNew=render(*newCurrent,64);sumEqual(deleted,deletedTail,deletedOld,deletedNew,0);
            engine->mainThreadTick();check(!engine->takePlanRejection(),"Playing-note deletion rejected");before=std::move(missing);
        }
        PlaybackCompiler compiler;compiler.submit(std::make_shared<const Document>(before),std::make_shared<const Document>(after),engine->playbackCompileContext());
        std::unique_ptr<PlaybackCompiler::Result> ready;const auto limit=std::chrono::steady_clock::now()+std::chrono::seconds(15);
        while(!(ready=compiler.take())){check(std::chrono::steady_clock::now()<limit,"Recording-loop note compiler timeout");advance(64);std::this_thread::sleep_for(std::chrono::milliseconds(1));}
        if(expressionMode>=5){
            check(ready->error.empty() && !ready->retryMidi && ready->update && !ready->update->sf2Restore && !ready->update->adoptionTime,"Future loop expression unexpectedly needed donor");
            check(engine->queueCompiledPlayback(ready->update,ready->generation)==PlaybackQueueResult::Queued,"Future loop expression not queued");
            const auto checkOld=[&]{for(const auto &voice:older){const auto expected=Sf2ExpressionTestAccess::binding(*tail->instrument(0),voice.id,voice.instance);if(expected.layers){const auto actual=Sf2ExpressionTestAccess::binding(*receiver,voice.id,voice.instance);check(actual.layers && !actual.bound && actual.volume==expected.volume && Sf2ExpressionTestAccess::read(*receiver,voice.id,voice.instance)==Sf2ExpressionTestAccess::read(*tail->instrument(0),voice.id,voice.instance),"Future-only expression changed previous-loop private state");++preservedOld;}}};
            std::uint64_t targetId=0,instance=0;for(const auto &event:compilePlayback(before,rate).events)if(event.channel==0 && event.on && !event.pitch && !event.expression && event.velocity==.6){targetId=event.id;break;}
            for(const auto &voice:registry)if(voice.id==targetId && voice.playback.iteration==cursor.transportIteration){instance=voice.instance;break;}check(targetId && instance,"Future-loop current instance missing");
            const auto end=std::uint64_t(rate*.47);while(engine->position()<end){const auto n=unsigned(std::min<std::uint64_t>(256,end-engine->position()));const auto actual=render(*engine,n),oldTail=render(*tail,n),old=render(*oldCurrent,n),next=render(*newCurrent,n);sumEqual(actual,oldTail,old,next,2);checkOld();}
            Sf2NoteRecipe current;check(dynamic_cast<Sf2Instrument *>(receiver)->captureNoteRecipe(targetId,instance,current),"Future-loop edit replaced current voice instance");
            const auto state=Sf2ExpressionTestAccess::read(*receiver,targetId,instance),target=Sf2ExpressionTestAccess::read(*newCurrent->instrument(0),targetId),original=Sf2ExpressionTestAccess::read(*oldCurrent->instrument(0),targetId);check(state==target && state!=original,"Future-loop new expression did not reach current voice at authored time");
            engine->mainThreadTick();check(!engine->takePlanRejection() && !engine->playbackUpdatePending() && engine->instrument(0)==receiver && engine->playbackGeneration()==generation,"Future-loop expression rejected or restarted source");++cases;continue;
        }
        if(!ready->error.empty())std::cerr<<"Recording note preparation: "<<ready->error<<'\n';
        if(!ready->update || !ready->update->sf2Restore)std::cerr<<"Missing recording packet: font="<<font<<" rate="<<rate<<" crop="<<crop<<" kind="<<kind<<" retry="<<ready->retryMidi<<'\n';
        check(ready->error.empty() && !ready->retryMidi && ready->update && ready->update->sf2Restore && ready->update->sf2Restore->currentOnlyMask()==(linear?0u:controls?3u:1u),"Recording-loop restore not prepared for the edited channels");
        if(mixedPitch)check(ready->update->hasMidiPitchRetarget,"Mixed channel pitch batch missing");
        auto packet=ready->update->sf2Restore;const auto frame=ready->update->adoptionTime->frame;
        if(boundaryExpression)check(frame==expressionFrame,"Prepared transaction missed the authored expression boundary");
        if(futureControls){
            check(ready->update->safeUntil==controlFrame && frame<controlFrame &&
                  controlFrame-frame>=64 && (kind!=0 || controlFrame-frame<128),
                "The future controller did not bound the full SF2 fade");
            ready->update->safeUntil=frame+63;
            check(engine->queueCompiledPlayback(ready->update,ready->generation)==PlaybackQueueResult::Unsafe &&
                  ready->update && packet->state()==Sf2PreparedRestore::State::Prepared &&
                  !engine->playbackUpdatePending(),"A restore may not extend its fade into the first changed MIDI sample");
            ready->update->safeUntil=controlFrame;
        }
        if(mixedPitch){
            auto found=std::find_if(ready->update->deltas.begin(),ready->update->deltas.end(),[&](const auto &d){return d.midiPitchOnly && d.id==pitchId;});
            check(found!=ready->update->deltas.end() && found->after.on.channel==pitchChannel,"Independent pitch delta absent");
            found->after.on.channel=1-pitchChannel;
            check(engine->queueCompiledPlayback(ready->update,ready->generation)==PlaybackQueueResult::Unsafe &&
                  ready->update && packet->state()==Sf2PreparedRestore::State::Prepared && !engine->playbackUpdatePending(),
                  "Malformed pitch route was not rejected before publication");
            found->after.on.channel=pitchChannel;
        }
        check(engine->queueCompiledPlayback(ready->update,ready->generation)==PlaybackQueueResult::Queued,"Recording-loop note-only packet not queued");
        advance(unsigned(frame-engine->position()));
        Sf2NoteRecipe pitchBefore;
        if(mixedPitch){
            auto *pitchSource=static_cast<Sf2Instrument *>(engine->instrument(pitchChannel));
            const auto voices=std::span(registry).first(pitchSource->playbackVoices(registry));
            const auto active=std::ranges::find_if(voices,[&](const auto &voice){
                return voice.id==pitchId && voice.playback.iteration==cursor.transportIteration && !voice.releasing;
            });
            check(active!=voices.end() && pitchSource->captureNoteRecipe(pitchId,active->instance,pitchBefore),
                "The note to retarget was not active at adoption");
            oldCurrent->instrument(pitchChannel)->setPitch(pitchId,889);
            newCurrent->instrument(pitchChannel)->setPitch(pitchId,889);
        }
        const auto actual=render(*engine,64),tailAudio=render(*tail,64),oldAudio=render(*oldCurrent,64),nextAudio=render(*newCurrent,64);
        if(futureControls)check(packet->state()==Sf2PreparedRestore::State::Complete, "Future CC voice transaction was not adopted");
        sumEqual(actual,tailAudio,oldAudio,nextAudio,1);
        if(boundaryExpression){
            const auto voices=std::span(registry).first(receiver->playbackVoices(registry));
            const auto active=std::ranges::find_if(voices,[&](const auto &voice){
                return voice.id==expressionId && voice.playback.iteration==cursor.transportIteration && !voice.releasing;
            });
            check(active!=voices.end(),"The current expression voice was not adopted");
            const auto [pressure,brightness]=Sf2ExpressionTestAccess::read(*receiver,expressionId,active->instance);
            check((kind==0?pressure:brightness)==std::lround(.58*127),
                  "The edited expression did not reach the adopted native voice");
            if(boundaryCc)
                check(Sf2ExpressionTestAccess::binding(*receiver,expressionId,active->instance).volume==71,
                      "The shared CC7 did not reach the adopted native voice at its boundary");
        }
        if(mixedPitch){
            Sf2NoteRecipe pitchAfter;
            check(dynamic_cast<Sf2Instrument *>(engine->instrument(pitchChannel))->captureNoteRecipe(pitchId,pitchBefore.instance,pitchAfter) &&
                  pitchBefore.hz!=889 && pitchAfter.hz==889 && pitchAfter.key==pitchBefore.key,
                  "Pitch edit restarted or failed to retarget the sounding SF2 voice");
        }
        if(programs){
            const auto count=receiver->playbackVoices(registry);
            unsigned verified=0;
            for(std::size_t i=0;i<count;++i)if(registry[i].playback.iteration==cursor.transportIteration){
                Sf2NoteRecipe recipe;
                check(dynamic_cast<Sf2Instrument *>(receiver)->captureNoteRecipe(registry[i].id,registry[i].instance,recipe) &&
                    recipe.bank==(kind?2:0) && recipe.preset==(kind?3:1),"Current-loop SF2 onset selected the wrong bank or program");
                ++verified;
            }
            check(verified==2,"Program update lost active notes from the edited track");
        }
        if(expressionMode){std::uint64_t id=0;for(const auto &event:compilePlayback(after,rate).events)if(event.channel==0 && event.on && !event.pitch && !event.expression && event.velocity!=.3){id=event.id;break;}
            check(id!=0,"Expression-history target ID absent");const auto actualState=Sf2ExpressionTestAccess::read(*receiver,id),targetState=Sf2ExpressionTestAccess::read(*newCurrent->instrument(0),id),oldState=Sf2ExpressionTestAccess::read(*oldCurrent->instrument(0),id);
            check(actualState==targetState && actualState!=oldState,"Expression-history replacement did not restore distinct native pressure/brightness");}
        for(const auto &voice:older){const auto reference=Sf2ExpressionTestAccess::binding(*tail->instrument(0),voice.id,voice.instance);if(reference.layers){const auto actual=Sf2ExpressionTestAccess::binding(*receiver,voice.id,voice.instance);check(actual.layers && actual.volume==reference.volume && !actual.bound,"Current-loop replacement lost/rebound a still-audible previous-loop tail");if(expressionMode)check(Sf2ExpressionTestAccess::read(*receiver,voice.id,voice.instance)==Sf2ExpressionTestAccess::read(*tail->instrument(0),voice.id,voice.instance),"Expression replacement changed older-loop pressure/brightness");++preservedOld;}}
        check(!futureControls || engine->position()<=controlFrame,"SF2 fade extended past the future CC");
        const auto remaining=futureControls?unsigned(std::min<std::uint64_t>(1984,controlFrame-engine->position())):programs?512u:1984u;
        if(remaining){
            const auto more=render(*engine,remaining),moreTail=render(*tail,remaining),moreOld=render(*oldCurrent,remaining),moreNext=render(*newCurrent,remaining);
            sumEqual(more,moreTail,moreOld,moreNext,2);
        }
        check(packet->state()==Sf2PreparedRestore::State::Complete,"Recording-loop current-only transaction not committed");engine->mainThreadTick();check(!engine->takePlanRejection() && !engine->playbackUpdatePending() && engine->instrument(0)==receiver && engine->playbackGeneration()==generation,"Recording-loop edit rejected/restarted receiver");

        if(futureControls){
            auto *source=engine->instrument(controlChannel);
            const auto voiceVolume=[&]{
                const auto voices=std::span(registry).first(source->playbackVoices(registry));
                const auto voice=std::ranges::find_if(voices,[&](const auto &entry){
                    return entry.playback.iteration==cursor.transportIteration && !entry.releasing;
                });
                check(voice!=voices.end(),"Future-CC fixture lost its live voice");
                return Sf2ExpressionTestAccess::binding(*source,voice->id,voice->instance).volume;
            };
            check(engine->position()<=controlFrame && voiceVolume()==(boundaryCc && controlChannel==0?71:100),
                "Future CC was applied during SF2 voice adoption");
            while(engine->position()<controlFrame+1024){
                const auto n=unsigned(std::min<std::uint64_t>(113,controlFrame+1024-engine->position()));
                const auto got=render(*engine,n),tails=render(*tail,n),expected=render(*newCurrent,n);
                render(*oldCurrent,n);
                sumEqual(got,tails,{},expected,2);
            }
            check(voiceVolume()==43 && engine->instrument(controlChannel)==source &&
                  engine->playbackGeneration()==generation && !engine->takePlanRejection(),
                  "Edited future CC did not reach the original SF2 receiver");
        }
        if(controls){
            // Finish the edited pass, then release its reference independently
            // of both the original pass and the newly starting receiver.
            const auto loopFrames=std::uint64_t(std::llround(TempoMap(after).secondsAt(after.loopEnd.value())*rate));
            check(engine->position()<loopFrames,"Control handoff fixture missed the next seam");
            advance(unsigned(loopFrames-engine->position()));
            auto nextPass=std::make_unique<AudioEngine>();
            nextPass->prepare(after,file.parent_path(),rate,true);
            for(std::size_t channel=0;channel<after.channels.size();++channel){
                auto *prior=dynamic_cast<Sf2Instrument *>(newCurrent->instrument(channel));
                const auto phase=(64-*prior->cachedNativeFrames())%64;
                if(phase){
                    std::array<float,128> silence{};
                    nextPass->instrument(channel)->render(silence.data(),int(phase));
                }
                prior->releaseAllNotes((std::uint64_t(1)<<62)-1);
                prior->clearMidiControls(true);
            }
            newCurrent->beginPostroll();
            const auto actual=render(*engine,1024);
            auto tails=render(*tail,1024);
            const auto previousPass=render(*newCurrent,1024),next=render(*nextPass,1024);
            for(std::size_t i=0;i<tails.size();++i)tails[i]+=previousPass[i];
            sumEqual(actual,tails,{},next,2);
            const auto nextClock=engine->playbackCursorSnapshot();
            check(nextClock && nextClock->transportIteration>cursor.transportIteration &&
                engine->instrument(0)==receiver && engine->playbackGeneration()==generation &&
                !engine->takePlanRejection(),"Updated playback did not survive the next recording seam");
            ++seams;
        }
        if(reverseExpression){
            compiler.submit(std::make_shared<const Document>(after),std::make_shared<const Document>(before),engine->playbackCompileContext());ready.reset();const auto undoLimit=std::chrono::steady_clock::now()+std::chrono::seconds(15);
            while(!(ready=compiler.take())){check(std::chrono::steady_clock::now()<undoLimit,"Expression undo compiler timeout");advance(64);std::this_thread::sleep_for(std::chrono::milliseconds(1));}
            check(ready->error.empty() && !ready->retryMidi && ready->update && ready->update->sf2Restore && ready->update->adoptionTime,"Expression undo restore not prepared");
            auto undoPacket=ready->update->sf2Restore;const auto undoFrame=ready->update->adoptionTime->frame;
            check(engine->queueCompiledPlayback(ready->update,ready->generation)==PlaybackQueueResult::Queued,"Expression undo restore not queued");advance(unsigned(undoFrame-engine->position()));
            const auto undoAudio=render(*engine,64),undoTail=render(*tail,64),undoOld=render(*oldCurrent,64),undoNext=render(*newCurrent,64);sumEqual(undoAudio,undoTail,undoNext,undoOld,1);
            const auto restored=render(*engine,1024),restoredTail=render(*tail,1024),restoredOld=render(*oldCurrent,1024),restoredNew=render(*newCurrent,1024);sumEqual(restored,restoredTail,restoredNew,restoredOld,2);
            check(undoPacket->state()==Sf2PreparedRestore::State::Complete,"Expression undo transaction not committed");engine->mainThreadTick();
            check(!engine->takePlanRejection() && !engine->playbackUpdatePending() && engine->instrument(0)==receiver && engine->playbackGeneration()==generation,"Expression undo rejected/restarted source");
            for(const auto &event:compilePlayback(before,rate).events)if(event.channel==0 && event.on && !event.pitch && !event.expression && event.velocity==.6){check(Sf2ExpressionTestAccess::read(*receiver,event.id)==Sf2ExpressionTestAccess::read(*oldCurrent->instrument(0),event.id),"Expression undo restored wrong native pressure/brightness");break;}
        }

        ++cases;
    }
    check(linear || (oldPhysical && preservedOld),"Recording-loop note test never preserved a real previous-loop physical tail");
    std::cout<<(programs?"PASS bank/program and pitch updates: linear=":controls?"PASS CC7 and sustain updates: linear=":"PASS note updates: linear=")<<linear<<" undo="<<undo<<"; "<<cases<<" cases; samples="<<values<<"; max independent-stem error="<<maximum<<"; previous-loop physical observations="<<oldPhysical<<"; preserved old physical tails="<<preservedOld<<"; following seams="<<seams<<(programs?"; two rates, crop, changed bank/program, CC7 and pitch history, preserved old iteration":controls?"; two fonts/rates, crop, changed CC7 and sustain history, preserved old iteration":"; two fonts/rates, crop, velocity/onset edits, unchanged old iteration and CC history")<<", exact adoption and host C++ callback new/delete=0\n";return 0;
}

static int recordingHistoricalRestoreSuite(char **argv,bool programs=false){
    unsigned cases=0,replaced=0,velocityTails=0,multiplePasses=0,expressionPasses=0;
    double velocityTailError=0,velocityTailPeak=0;
    unsigned comparedTails=0;
    double programTailError=0,quietestProgramTail=1.;
    struct Expression {double cents,pressure,brightness;unsigned bank,preset;};
    constexpr std::array<Expression,4> expression{{
        {7,.21,.31,0,0},{21,.43,.52,0,1},{-13,.65,.73,2,3},{37,.84,.91,0,1}
    }};
    const auto assignExpression=[programs](Document &project,const Expression &values){
        auto &note=project.patterns[0].notes[0];
        note.pitchCurve={{Beat{},values.cents}};
        note.pressureCurve={{Beat{},values.pressure}};
        note.brightnessCurve={{Beat{},values.brightness}};
        if(programs){
            auto &controls=project.patterns[0].midiControls;
            if(controls.size()==2){
                controls.push_back({newId(),Beat{},note.channelId,0,32,0,false});
                controls.push_back({newId(),Beat{},note.channelId,0,0,0,false,MidiControlKind::ProgramChange});
            }
            controls[2].value=values.bank;
            controls[3].controller=values.preset;
        }
    };
    const auto file=std::filesystem::absolute(pathFromUtf8(argv[programs?1:2]));
    for(unsigned rate:{44100u,48000u})for(bool crop:{false,true})for(unsigned mode=programs?4u:0u;mode<(programs?6u:5u);++mode){
        const bool editInPass=mode!=0,timedVelocity=mode==2,combinedExpression=mode>=4,twoArchivedPasses=mode>=3;
        const bool twoPedals=mode==5;
        auto original=song(file,crop);
        std::erase_if(original.patterns[0].midiControls,[](const auto &event){return event.controller==120;});
        original.loopRange=true;
        original.loopStart=Beat(0);
        original.loopEnd=Beat(1,4);
        if(combinedExpression)assignExpression(original,expression[0]);
        if(twoPedals){
            const auto offset=original.clips[0].sourceOffset.value();
            const auto &track=original.channels[0].id;
            original.patterns[0].notes[0].duration=original.patterns[0].notes[1].duration=Beat::fromDouble(offset+1./8);
            original.patterns[0].midiControls.push_back({newId(),Beat::fromDouble(offset+1./32),track,0,64,127,false});
            original.patterns[0].midiControls.push_back({newId(),Beat::fromDouble(offset+1./16),track,0,66,127,false});
        }
        auto before=original;
        before.patterns[0].midiControls.front().value=70;
        if(timedVelocity)before.patterns[0].notes[0].velocity=.26;
        if(combinedExpression)assignExpression(before,expression[1]);
        auto after=before;
        after.patterns[0].midiControls.front().value=41;
        if(combinedExpression)assignExpression(after,expression[2]);
        auto engine=std::make_unique<AudioEngine>();
        engine->prepare(original,file.parent_path(),rate,true);
        engine->setLoop(true);
        engine->setMidiLoopRecording(true);
        std::unique_ptr<AudioEngine> reference;
        if(programs){
            reference=std::make_unique<AudioEngine>();
            reference->prepare(original,file.parent_path(),rate,true);
            reference->setLoop(true);
            reference->setMidiLoopRecording(true);
        }
        const auto advance=[&](unsigned frames){
            render(*engine,frames);
            if(reference)render(*reference,frames);
        };
        const auto originalPlan=compilePlayback(original,rate);
        const auto loopFrames=originalPlan.loopEnd;
        const auto onset=std::find_if(originalPlan.events.begin(),originalPlan.events.end(),[](const auto &event){
            return event.channel==0 && event.on && !event.pitch && !event.expression && event.velocity==.6;
        });
        check(onset!=originalPlan.events.end(),"Missing historical expression note");
        const auto verifyExpression=[&](IInstrument &receiver,const PlaybackVoiceRef &voice,unsigned version){
            if(!combinedExpression || voice.id!=onset->id)return false;
            const auto &values=expression[version];
            const auto native=Sf2ExpressionTestAccess::read(receiver,voice.id,voice.instance);
            Sf2NoteRecipe recipe;
            check(static_cast<Sf2Instrument &>(receiver).captureNoteRecipe(voice.id,voice.instance,recipe),
                  "Missing native SF2 expression voice recipe");
            if(programs)check(recipe.bank==values.bank && recipe.preset==values.preset,
                              "Restored SF2 voice used another loop pass's bank or program");
            if(native[0]!=unsigned(std::lround(values.pressure*127)) || native[1]!=unsigned(std::lround(values.brightness*127)) ||
               std::abs(recipe.hz-431*std::exp2(values.cents/1200))>=1e-8){
                std::cerr<<"Historical expression version="<<version<<" rate="<<rate<<" crop="<<crop
                         <<" pressure="<<native[0]<<" brightness="<<native[1]<<" hz="<<recipe.hz<<'\n';
                throw std::runtime_error("Restored SF2 pitch, pressure or brightness belongs to the wrong loop pass");
            }
            return true;
        };
        const auto startFrame=unsigned(loopFrames)*(twoArchivedPasses?2:1)+128;
        if(twoPedals){
            const auto heldFrame=unsigned(loopFrames)*3/4;
            advance(heldFrame);
            auto &source=static_cast<Sf2Instrument &>(*engine->instrument(0));
            std::array<PlaybackVoiceRef,128> voices{};
            const auto count=source.playbackVoices(voices);
            unsigned held=0;
            for(std::size_t i=0;i<count;++i){
                Sf2NoteRecipe recipe;
                if(source.captureNoteRecipe(voices[i].id,voices[i].instance,recipe) &&
                   recipe.releasing && recipe.sostenuto && !recipe.noteOffSent)++held;
            }
            check(held==2,"SF2 program-history fixture failed to hold both physically released keys");
            advance(startFrame-heldFrame);
        }else advance(startFrame);
        const auto oldIteration=engine->playbackCursorSnapshot()->transportIteration;
        const auto oldestIteration=twoArchivedPasses?oldIteration-loopFrames:oldIteration;
        std::uint64_t velocityAdoption=0;
        if(timedVelocity || combinedExpression){
            const auto context=engine->playbackCompileContext();
            auto velocity=compilePlaybackChange(original,before,context);
            check(velocity && prepareAutomaticSf2Restore(*velocity,original,before,context) && velocity->sf2Restore,
                "Could not prepare a timed edit for the middle SF2 pass");
            auto receipt=velocity->sf2Restore;
            velocityAdoption=velocity->adoptionTime->frame;
            check(engine->queueCompiledPlayback(velocity,context.generation)==PlaybackQueueResult::Queued,
                "Could not queue the timed SF2 edit");
            if(reference){
                const auto separate=reference->playbackCompileContext();
                auto edit=compilePlaybackChange(original,before,separate);
                check(edit && prepareAutomaticSf2Restore(*edit,original,before,separate) &&
                      edit->adoptionTime->frame==velocityAdoption &&
                      reference->queueCompiledPlayback(edit,separate.generation)==PlaybackQueueResult::Queued,
                      "Uninterrupted SF2 stem could not follow the middle pass's edit");
            }
            advance(unsigned(velocityAdoption-engine->position())+64);
            check(receipt->state()==Sf2PreparedRestore::State::Complete,
                "Realtime SF2 edit did not commit");
            advance(unsigned(loopFrames-engine->position())+128);
        }else{
            check(engine->queuePlaybackUpdate(original,before,!editInPass),"Historical fixture could not apply its first edit");
            render(*engine,unsigned(loopFrames));
        }
        engine->mainThreadTick();
        if(reference){
            reference->mainThreadTick();
            check(!reference->takePlanRejection(),"Uninterrupted program reference lost its middle-pass edit");
        }
        advance(64);
        if(timedVelocity || combinedExpression){
            const auto cache=engine->playbackCursorSnapshot()->cachedFrames[0];
            if(cache)advance(cache);
        }
        const auto cursor=*engine->playbackCursorSnapshot();
        const auto context=engine->playbackCompileContext();
        const auto compareArchivedTail=[&](IInstrument &receiver,const PlaybackVoiceRef &voice){
            if(!reference)return;
            auto &uninterrupted=static_cast<Sf2Instrument &>(*reference->instrument(0));
            std::array<PlaybackVoiceRef,128> originalVoices{};
            const auto count=uninterrupted.playbackVoices(originalVoices);
            const auto end=originalVoices.begin()+count;
            const auto from=std::find_if(originalVoices.begin(),end,[&](const auto &v){
                return v.id==voice.id && v.playback==voice.playback;
            });
            std::array<float,128> actual{},expected{};
            check(from!=end && uninterrupted.previewNoteQuantum(from->id,expected,from->instance) &&
                  static_cast<Sf2Instrument &>(receiver).previewNoteQuantum(voice.id,actual,voice.instance),
                  "Could not inspect corresponding audible program tail stems");
            double peak=0;
            for(std::size_t i=0;i<expected.size();++i){
                programTailError=std::max(programTailError,std::abs(double(expected[i])-actual[i]));
                peak=std::max(peak,std::abs(double(expected[i])));
            }
            quietestProgramTail=std::min(quietestProgramTail,peak);
            ++comparedTails;
        };
        const auto previous=context.renderCursor->completedSf2History(context.generation,oldIteration);
        check(previous && previous->count==(editInPass?1:0) &&
            context.retiredSf2Plan(previous->opening.planRevision),"Historical fixture is missing the older plan");
        const auto tails=context.renderCursor->sf2Tails(0,context.generation,cursor.transportIteration);
        check(std::any_of(tails.begin(),tails.end(),[&](const auto &tail){return tail.iteration==oldIteration;}),
            "Audio seam did not publish physical instances from the retired pass");
        if(twoArchivedPasses){
            check(context.renderCursor->completedSf2History(context.generation,oldestIteration).has_value() &&
                std::any_of(tails.begin(),tails.end(),[&](const auto &tail){return tail.iteration==oldestIteration;}),
                "Two-pass fixture did not retain physical history from its earliest archived pass");
        }
        if(timedVelocity){
            const auto *record=context.retiredSf2Plan(previous->opening.planRevision);
            check(previous->changes[0].frame==velocityAdoption && record->directEdits &&
                (record->directEdits->restoredMask&1) && !record->directEdits->restores.at(0).empty(),
                "Completed pass did not keep the actual velocity import request");
            const auto activePlan=compilePlayback(before,rate);
            auto donor=Sf2HistoryReplay::prepareRetiredLoopTail(context,cursor,oldIteration,0,cursor.frame,
                {},&activePlan,&before.channels);
            check(bool(donor),"Could not replay a historical pass with a timed velocity replacement");
            auto *receiver=static_cast<Sf2Instrument *>(engine->instrument(0));
            const auto replacedNote=std::find_if(activePlan.events.begin(),activePlan.events.end(),[](const auto &note){
                return note.channel==0 && note.on && !note.pitch && !note.expression && note.velocity==.26;
            });
            check(replacedNote!=activePlan.events.end(),"Test score is missing the edited note");
            const auto live=std::find_if(tails.begin(),tails.end(),[&](const auto &tail){
                return tail.iteration==oldIteration && tail.id==replacedNote->id;
            });
            Sf2NoteRecipe recipe;
            check(live!=tails.end() && donor->instrument().captureNoteRecipe(replacedNote->id,0,recipe) &&
                recipe.noteOffSent && recipe.velocity==sf2OnsetVelocity(.26),
                "Historical donor did not preserve the new onset velocity");
            std::array<float,128> expected{},actual{};
            check(receiver->previewNoteQuantum(live->id,expected,live->instance) &&
                donor->instrument().previewNoteQuantum(recipe.id,actual,recipe.instance),"Could not inspect the replaced voice tail");
            for(std::size_t i=0;i<actual.size();++i){
                velocityTailError=std::max(velocityTailError,std::abs(double(expected[i])-actual[i]));
                velocityTailPeak=std::max(velocityTailPeak,std::abs(double(expected[i])));
            }
            ++velocityTails;
        }
        auto worker=std::async(std::launch::async,[&]{
            auto update=compilePlaybackChange(before,after,context);
            check(update && prepareAutomaticSf2Restore(*update,before,after,context),"Historical worker did not prepare the live edit");
            return update;
        });
        auto update=worker.get();
        auto packet=update->sf2Restore;
        check(packet->historicalTailCount()!=0,"Normal compiler did not select a surviving archived tail");
        const auto frame=update->adoptionTime->frame;
        check(engine->queueCompiledPlayback(update,context.generation)==PlaybackQueueResult::Queued,
            "Automatic historical update was not queued");
        advance(unsigned(frame-engine->position()));
        advance(64);
        auto *receiver=engine->instrument(0);
        std::array<PlaybackVoiceRef,128> voices{};
        const auto count=receiver->playbackVoices(voices);
        unsigned updated=0;
        std::uint32_t replacedPasses=0,expressionVersions=0;
        const auto refreshed=context.renderCursor->sf2Tails(0,context.generation,cursor.transportIteration);
        for(std::size_t index=0;index<count;++index){
            const auto &voice=voices[index];
            const auto state=Sf2ExpressionTestAccess::binding(*receiver,voice.id,voice.instance);
            if(voice.playback.iteration==oldIteration || (twoArchivedPasses && voice.playback.iteration==oldestIteration)){
                const auto expected=voice.playback.iteration==oldIteration && editInPass?70:100;
                check(state.released && !state.bound && state.volume==expected,
                    "Restored historical tail lost the actual old pass's CC");
                const auto version=voice.playback.iteration==oldIteration?1u:0u;
                if(verifyExpression(*receiver,voice,version))expressionVersions|=1u<<version;
                if(std::none_of(tails.begin(),tails.end(),[&](const auto &tail){return tail.instance==voice.instance;})){
                    compareArchivedTail(*receiver,voice);
                    ++replaced;
                    replacedPasses|=voice.playback.iteration==oldIteration?1u:2u;
                    check(std::any_of(refreshed.begin(),refreshed.end(),[&](const auto &tail){
                        return tail.id==voice.id && tail.instance==voice.instance &&
                            tail.iteration==voice.playback.iteration && tail.scope==voice.playback.scope;
                    }),"Repeated edit would look for an obsolete physical SF2 tail");
                }
            }else if(voice.playback.iteration==cursor.transportIteration){
                check(state.bound && state.volume==41,"Current pass failed to receive its new CC");
                if(verifyExpression(*receiver,voice,2))expressionVersions|=4;
                ++updated;
            }
        }
        engine->mainThreadTick();
        check(updated==2 && packet->state()==Sf2PreparedRestore::State::Complete &&
            engine->playbackGeneration()==context.generation && !engine->takePlanRejection(),
            "Automatic historical transfer interrupted the current pass");
        if(twoArchivedPasses){
            check(replacedPasses==3,"One transaction did not restore both archived passes");
            auto again=after;
            again.patterns[0].midiControls.front().value=56;
            if(combinedExpression){
                check(expressionVersions==7,"First reconstruction missed one of the three expression versions");
                assignExpression(again,expression[3]);
                expressionVersions=0;
            }
            // The next callback publishes an eligible cursor after control-side reclaim.
            advance(64);
            const auto nextContext=engine->playbackCompileContext();
            auto repeated=compilePlaybackChange(after,again,nextContext);
            check(repeated && prepareAutomaticSf2Restore(*repeated,after,again,nextContext) &&
                repeated->sf2Restore->historicalTailCount()>0,
                "Second edit could not prepare donors using refreshed historical identities");
            auto repeatedPacket=repeated->sf2Restore;
            const auto repeatedFrame=repeated->adoptionTime->frame;
            check(engine->queueCompiledPlayback(repeated,nextContext.generation)==PlaybackQueueResult::Queued,
                "Second historical update was not queued");
            advance(unsigned(repeatedFrame-engine->position()));
            advance(64);
            const auto nextCount=receiver->playbackVoices(voices);
            std::uint32_t replacedAgain=0;
            unsigned currentAgain=0;
            for(std::size_t index=0;index<nextCount;++index){
                const auto &voice=voices[index];
                const auto binding=Sf2ExpressionTestAccess::binding(*receiver,voice.id,voice.instance);
                if(voice.playback.iteration==cursor.transportIteration){
                    check(binding.bound && binding.volume==56,"Second edit did not set the current pass's volume");
                    if(verifyExpression(*receiver,voice,3))expressionVersions|=4;
                    ++currentAgain;
                }else if(voice.playback.iteration==oldIteration || voice.playback.iteration==oldestIteration){
                    const auto newest=voice.playback.iteration==oldIteration;
                    check(binding.released && !binding.bound && binding.volume==(newest?70:100),
                        "Second edit changed a completed pass's volume");
                    if(verifyExpression(*receiver,voice,newest?1u:0u))expressionVersions|=newest?2u:1u;
                    if(std::none_of(refreshed.begin(),refreshed.end(),[&](const auto &tail){return tail.instance==voice.instance;})){
                        compareArchivedTail(*receiver,voice);
                        replacedAgain|=newest?1u:2u;
                    }
                }
            }
            engine->mainThreadTick();
            check(currentAgain==2 && replacedAgain==3 && repeatedPacket->state()==Sf2PreparedRestore::State::Complete &&
                engine->playbackGeneration()==nextContext.generation && !engine->takePlanRejection(),
                "Consecutive reconstruction failed to import both historical passes");
            ++multiplePasses;
            if(combinedExpression){
                check(expressionVersions==7,"Second reconstruction missed one of the three expression versions");
                ++expressionPasses;
            }
        }
        ++cases;
    }
    if(programs){
        std::cout<<"SF2 archived program tails: cases="<<cases<<" stems="<<comparedTails
                 <<" quietestPeak="<<quietestProgramTail<<" maxPcmError="<<programTailError<<std::endl;
        check(cases==8 && multiplePasses==8 && expressionPasses==8 && comparedTails==64 &&
              quietestProgramTail>1e-5 && programTailError<=1e-6,
              "Combined program/history recovery disagrees with uninterrupted historical tails");
        return 0;
    }
    check(replaced>=cases && multiplePasses==8 && expressionPasses==4 && velocityTails==4 && velocityTailPeak>1e-5 && velocityTailError<=1e-6,
        "Automatic history did not preserve a timed velocity replacement");
    std::cout<<"PASS automatic SF2 historical restoration: "<<cases
             <<" cases, replaced physical historical tails="<<replaced
             <<", two archived passes="<<multiplePasses
             <<", combined pitch/pressure/brightness across two handoffs="<<expressionPasses
             <<", timed velocity tail comparisons="<<velocityTails<<", maximum PCM error="<<velocityTailError
             <<", retained old CC and adopted current CC without callback allocation\n";
    return 0;
}

static void recordingDirectPedalReplay(const std::filesystem::path &file){
    constexpr unsigned rate=48000,loopFrames=12000;
    auto before=song(file,false);
    before.loopRange=true;
    before.loopStart=Beat(0);
    before.loopEnd=Beat(1,2);
    auto &pattern=before.patterns[0];
    const auto channel=before.channels[0].id;
    pattern.notes[0].duration=Beat(1,4);
    std::erase_if(pattern.midiControls,[](const auto &event){return event.controller==120;});
    pattern.midiControls.push_back({newId(),Beat(0),channel,0,64,127,false});
    auto after=before;
    after.patterns[0].midiControls.back().value=0;
    auto engine=std::make_unique<AudioEngine>();
    engine->prepare(before,file.parent_path(),rate,true);
    engine->setLoop(true);
    engine->setMidiLoopRecording(true);
    render(*engine,2*loopFrames-1024);
    const auto edit=*engine->playbackCursorSnapshot();
    check(edit.transportIteration==loopFrames,"Pedal fixture missed the recorded pass");
    check(engine->queuePlaybackUpdate(before,after),"Could not queue the direct pedal edit");
    render(*engine,128);
    engine->mainThreadTick();
    render(*engine,1024);
    auto handoff=*engine->playbackCursorSnapshot();
    if(handoff.cachedFrames[0]){
        render(*engine,handoff.cachedFrames[0]);
        handoff=*engine->playbackCursorSnapshot();
    }
    const auto context=engine->playbackCompileContext();
    const auto archived=context.retiredSf2Plan(edit.planRevision);
    check(!engine->takePlanRejection() && archived && archived->directEdits,
        "Direct pedal edit was not captured");
    const auto gates=archived->directEdits->voices.at(0);
    const auto released=std::find_if(gates.begin(),gates.end(),[](const auto &gate){
        return gate.before.active && gate.before.released && !gate.after.active;
    });
    check(released!=gates.end(),"Pedal fixture did not release a sustained voice at adoption");
    const auto plan=compilePlayback(after,rate);
    auto donor=Sf2HistoryReplay::prepareRetiredLoopTail(context,handoff,edit.transportIteration,
        0,handoff.frame,{},&plan,&after.channels);
    check(bool(donor),"Could not reconstruct the direct pedal release");
    Sf2NoteRecipe recipe;
    check(donor->instrument().captureNoteRecipe(released->id,0,recipe) && recipe.noteOffSent,
        "The reconstructed pedal-held voice did not release");
    auto *receiver=static_cast<Sf2Instrument *>(engine->instrument(0));
    std::array<PlaybackVoiceRef,128> voices{};
    const auto count=receiver->playbackVoices(voices);
    const auto live=std::find_if(voices.begin(),voices.begin()+count,[&](const auto &voice){
        return voice.id==released->id && voice.playback.iteration==edit.transportIteration && voice.releasing;
    });
    check(live!=voices.begin()+count,"The live pedal release no longer has audible layers");
    std::array<float,128> expected{},actual{};
    check(receiver->previewNoteQuantum(live->id,expected,live->instance) &&
        donor->instrument().previewNoteQuantum(recipe.id,actual,recipe.instance),"Could not preview the pedal release");
    double peak=0,error=0;
    for(std::size_t index=0;index<expected.size();++index){
        peak=std::max(peak,std::abs(double(expected[index])));
        error=std::max(error,std::abs(double(expected[index])-actual[index]));
    }
    check(peak>1e-5 && error<=1e-6,"Reconstructed pedal release differed from the live voice");
    std::cout<<"PASS direct recording-loop sustain release; maximum native PCM error="<<error<<'\n';
}

static int recordingDirectControlSuite(char **argv){
    unsigned cases=0,observed=0,compared=0;
    double peak=0,maximum=0;
    for(unsigned font=1;font<3;++font)for(unsigned rate:{44100u,48000u})for(bool crop:{false,true}){
        const auto file=std::filesystem::absolute(pathFromUtf8(argv[font]));
        auto before=song(file,crop);
        std::erase_if(before.patterns[0].midiControls,[](const auto &event){return event.controller==120;});
        before.loopRange=true;
        before.loopStart=Beat(0);
        before.loopEnd=Beat(1,2);
        auto after=before;
        after.patterns[0].midiControls.front().value=43;
        auto engine=std::make_unique<AudioEngine>();
        engine->prepare(before,file.parent_path(),rate,true);
        engine->setLoop(true);
        engine->setMidiLoopRecording(true);
        render(*engine,rate/4+128);
        auto *receiver=engine->instrument(0);
        const auto generation=engine->playbackGeneration();
        for(unsigned pass=1;pass<=2;++pass){
            const auto cursor=engine->playbackCursorSnapshot();
            check(cursor && cursor->transportIteration==pass*std::uint64_t(rate/4),
                "Did not reach the requested recording pass");
            const auto target=after.patterns[0].midiControls.front().value;
            std::array<PlaybackVoiceRef,128> voices{};
            const auto count=receiver->playbackVoices(voices);
            check(count>=3 && count<=voices.size(),"Direct edit fixture lacks overlapping voices");
            check(engine->queuePlaybackUpdate(before,after),"Direct recording-loop CC edit was rejected");
            const auto audio=render(*engine,256);
            check(std::any_of(audio.begin(),audio.end(),[](float sample){return std::abs(sample)>1e-5;}),
                "Direct recording-loop edit silenced the affected source");
            unsigned changed=0;
            for(std::size_t i=0;i<count;++i){
                const auto &voice=voices[i];
                const auto binding=Sf2ExpressionTestAccess::binding(*receiver,voice.id,voice.instance);
                if(!binding.layers)continue;
                if(voice.playback.iteration<cursor->transportIteration){
                    const unsigned expected=voice.playback.iteration==0?100:43;
                    check(binding.released && !binding.bound && binding.volume==expected,
                        "Direct CC edit overwrote a previous pass's released voice");
                    ++observed;
                }else{
                    check(binding.bound && binding.volume==int(target),"Direct CC did not reach the current pass");
                    ++changed;
                }
            }
            check(changed==2,"Direct CC edit did not preserve current note ownership");
            engine->mainThreadTick();
            check(engine->instrument(0)==receiver && engine->playbackGeneration()==generation &&
                !engine->takePlanRejection() && !engine->takePluginProcessingError(),"Direct CC edit restarted playback");
            if(pass==1){
                render(*engine,unsigned(cursor->loopEnd-engine->position())+128);
                auto handoff=*engine->playbackCursorSnapshot();
                if(handoff.cachedFrames[0]){
                    render(*engine,handoff.cachedFrames[0]);
                    handoff=*engine->playbackCursorSnapshot();
                }
                const auto context=engine->playbackCompileContext();
                const auto history=context.renderCursor->completedSf2History(generation,cursor->transportIteration);
                const auto *recorded=context.retiredSf2Plan(cursor->planRevision);
                if(!history || !recorded || !recorded->directEdits)
                    std::cerr<<"Direct history rate="<<rate<<", crop="<<crop<<", frame="<<cursor->frame
                             <<", has history="<<bool(history)<<", archived edit="<<bool(recorded && recorded->directEdits)<<'\n';
                check(history && history->count==1 && history->changes[0].frame==cursor->frame &&
                    recorded && recorded->directEdits && !recorded->directEdits->controls.at(0).empty(),
                    "Direct CC history did not retain the committed state at its actual sample");
                const auto plan=compilePlayback(after,rate);
                const auto donor=Sf2HistoryReplay::prepareRetiredLoopTail(context,handoff,cursor->transportIteration,
                    0,handoff.frame,{},&plan,&after.channels);
                check(bool(donor),"Could not replay the archived direct CC update");
                const auto tailCount=receiver->playbackVoices(voices);
                unsigned matched=0;
                auto *sf2=static_cast<Sf2Instrument *>(receiver);
                for(std::size_t index=0;index<tailCount;++index){
                    const auto &voice=voices[index];
                    if(!voice.releasing || voice.playback.iteration!=cursor->transportIteration)continue;
                    Sf2NoteRecipe recipe;
                    check(donor->instrument().captureNoteRecipe(voice.id,0,recipe) && recipe.noteOffSent,
                        "Direct CC replay lost a released voice");
                    const auto binding=Sf2ExpressionTestAccess::binding(donor->instrument(),recipe.id,recipe.instance);
                    check(binding.volume==43,"Direct CC replay used the prior controller snapshot");
                    std::array<float,128> live{},replayed{};
                    check(sf2->previewNoteQuantum(voice.id,live,voice.instance) &&
                        donor->instrument().previewNoteQuantum(voice.id,replayed,recipe.instance),
                        "Could not compare exact direct CC tail PCM");
                    for(std::size_t i=0;i<live.size();++i){
                        peak=std::max(peak,std::abs(double(live[i])));
                        maximum=std::max(maximum,std::abs(double(live[i])-replayed[i]));
                    }
                    ++matched;
                }
                check(matched==2,"Direct CC fixture lacks the expected physical release voices");
                compared+=matched;
                before=after;
                after.patterns[0].midiControls.front().value=77;
            }
        }
        ++cases;
    }
    check(observed!=0 && peak>1e-5 && maximum<=1e-6,
        "Replayed direct CC did not match the previously sounding physical tails");
    std::cout<<"PASS direct SF2 recording-loop CC updates: "<<cases
             <<" cases; preserved older physical tails="<<observed
             <<"; compared historical tails="<<compared<<", maximum native PCM error="<<maximum
             <<"; zero host C++ allocations in audio callbacks\n";
    recordingDirectPedalReplay(std::filesystem::absolute(pathFromUtf8(argv[2])));
    return 0;
}

static int recordingCroppedPedalSuite(char **argv){
    unsigned cases=0,overlaps=0;
    for(unsigned font=1;font<3;++font)for(unsigned rate:{44100u,48000u})for(unsigned pedal:{64u,66u}){
        const auto file=std::filesystem::absolute(pathFromUtf8(argv[font]));
        auto document=song(file,false);
        document.channels.resize(1);
        auto &pattern=document.patterns.front();
        pattern.notes.resize(1);
        auto &note=pattern.notes.front();
        note.duration=Beat(1,4);
        note.pressureCurve={{Beat(1,16),.6,true}};
        note.brightnessCurve={{Beat(1,16),.8,true}};
        pattern.midiControls={{newId(),Beat(1,8),note.channelId,0,pedal,127,false},
                              {newId(),Beat(7,16),note.channelId,0,pedal,0,false}};
        auto &clip=document.clips.front();
        clip.start=Beat(1,8);
        clip.sourceOffset=Beat(1,4);
        clip.length=Beat(1,2);
        document.loopRange=true;
        document.loopStart=clip.start;
        document.loopEnd=Beat(1,4);
        const auto plan=compilePlayback(document,rate);
        const auto onset=std::find_if(plan.events.begin(),plan.events.end(),[](const auto &event){
            return event.on && !event.pitch && !event.expression;
        });
        check(onset!=plan.events.end() && onset->frame==plan.loopStart && onset->midiReleased &&
            onset->midiSostenuto==(pedal==66),"Cropped recording-loop fixture lacks a pedal-held onset");

        auto engine=std::make_unique<AudioEngine>();
        engine->prepare(document,file.parent_path(),rate,true);
        engine->setLoop(true);
        engine->setMidiLoopRecording(true);
        auto *instrument=dynamic_cast<Sf2Instrument *>(engine->instrument(0));
        render(*engine,unsigned(plan.loopStart)+128);
        for(unsigned pass=0;pass<3;++pass){
            const auto clock=engine->playbackCursorSnapshot();
            check(clock && clock->transportIteration==pass*(plan.loopEnd-plan.loopStart),
                "Cropped held note was not checked in the intended pass");
            std::array<PlaybackVoiceRef,128> voices{};
            const auto count=instrument->playbackVoices(voices);
            unsigned current=0,older=0;
            for(std::size_t i=0;i<count;++i){
                const auto &voice=voices[i];
                if(voice.id!=onset->id)continue;
                Sf2NoteRecipe recipe;
                check(instrument->captureNoteRecipe(voice.id,voice.instance,recipe),"Cropped held voice cannot be inspected");
                check(Sf2ExpressionTestAccess::read(*instrument,voice.id,voice.instance)==
                    std::array<unsigned,2>{76,102},"Cropped loop lost the held note's pressure or brightness");
                if(voice.playback.iteration==clock->transportIteration){
                    check(recipe.releasing && !recipe.noteOffSent && recipe.sostenuto==(pedal==66),
                        "Cropped current-loop key did not stay held by its pedal");
                    ++current;
                }else{
                    check(recipe.releasing && recipe.noteOffSent && !recipe.sostenuto,
                        "New cropped onset changed an older voice's release or pedal");
                    ++older;
                }
            }
            check(current==1,"Cropped loop acquired the wrong number of held voices");
            if(pass && older)++overlaps;
            const auto audio=render(*engine,512);
            check(std::any_of(audio.begin(),audio.end(),[](float v){return std::abs(v)>1e-5;}),
                "Cropped pedal-held voice did not produce audio");
            if(pass<2)render(*engine,unsigned(plan.loopEnd-engine->position())+128);
        }
        check(!engine->takePluginProcessingError(),"Cropped recording loop reported a processing error");
        ++cases;
    }
    check(overlaps!=0,"Cropped pedal fixture never checked overlapping physical instances");
    std::cout<<"PASS cropped pedal at nonzero recording-loop start: "<<cases
             <<" cases, three passes each, overlapping prior tails="<<overlaps
             <<", sustain and sostenuto gates, zero host C++ audio-callback allocations\n";
    return 0;
}

static int loopBoundaryRetrySuite(char **argv){
    unsigned cases=0;
    for(unsigned font=1;font<3;++font)for(unsigned rate:{44100u,48000u})for(bool crop:{false,true}){
        const auto file=std::filesystem::absolute(pathFromUtf8(argv[font]));auto before=song(file,crop);
        std::erase_if(before.patterns[0].midiControls,[](const auto &e){return e.controller==120;});before.loopRange=true;before.loopStart=Beat(0);before.loopEnd=Beat(1,4);
        auto after=before;after.patterns[0].notes[0].velocity=.29;
        auto engine=std::make_unique<AudioEngine>();engine->prepare(before,file.parent_path(),rate,true);engine->setLoop(true);engine->setMidiLoopRecording(true);
        const auto end=compilePlayback(before,rate).loopEnd;render(*engine,unsigned(end-64));
        auto *receiver=engine->instrument(0);const auto generation=engine->playbackGeneration();
        auto compile=[&]{PlaybackCompiler worker;worker.submit(std::make_shared<const Document>(before),std::make_shared<const Document>(after),engine->playbackCompileContext());std::unique_ptr<PlaybackCompiler::Result> result;const auto deadline=std::chrono::steady_clock::now()+std::chrono::seconds(15);while(!(result=worker.take())){check(std::chrono::steady_clock::now()<deadline,"Loop edge compiler timeout");std::this_thread::sleep_for(std::chrono::milliseconds(1));}return result;};
        auto late=compile();check(late->retryMidi && late->error.empty() && (!late->update || !late->update->sf2Restore),"Late-loop edit published an unprepared fallback instead of retrying");
        check(!engine->playbackUpdatePending() && engine->instrument(0)==receiver && engine->position()==end-64,"Late-loop preparation disturbed playback");
        render(*engine,128);const auto clock=*engine->playbackCursorSnapshot();check(clock.transportIteration!=0 && clock.noteReplayMask,"Loop retry lost current-iteration replay permission");
        auto ready=compile();check(ready->error.empty() && !ready->retryMidi && ready->update && ready->update->sf2Restore && ready->update->adoptionTime,"Next loop did not prepare pending edit");
        auto packet=ready->update->sf2Restore;const auto frame=ready->update->adoptionTime->frame;
        check(engine->queueCompiledPlayback(ready->update,ready->generation)==PlaybackQueueResult::Queued,"Next-loop edit not queued");render(*engine,unsigned(frame-engine->position()+128));engine->mainThreadTick();
        check(packet->state()==Sf2PreparedRestore::State::Complete && !engine->takePlanRejection() && !engine->playbackUpdatePending() && engine->instrument(0)==receiver && engine->playbackGeneration()==generation,"Loop retry rejected or restarted source");++cases;
    }
    std::cout<<"PASS loop-edge retry: "<<cases<<" cases; late preparation requests fresh clock, no unprepared fallback, next-iteration preparation and commit, stable source/generation, host C++ callback new/delete=0\n";return 0;
}

static int futureExpressionSuite(char **argv){
    unsigned cases=0;double maximum=0;std::uint64_t samples=0;
    for(unsigned font=1;font<3;++font)for(unsigned rate:{44100u,48000u})for(bool crop:{false,true})for(unsigned lane=0;lane<2;++lane)for(unsigned action=0;action<3;++action){
        const auto file=std::filesystem::absolute(pathFromUtf8(argv[font]));auto before=song(file,crop);std::erase_if(before.patterns[0].midiControls,[](const auto &e){return e.controller==120;});
        auto &oldCurve=lane?before.patterns[0].notes[0].brightnessCurve:before.patterns[0].notes[0].pressureCurve;oldCurve={{Beat(0),.2,true},{Beat(1),.4,true}};if(action==2)oldCurve.push_back({Beat(2),.4,true});
        auto after=before;auto &newCurve=lane?after.patterns[0].notes[0].brightnessCurve:after.patterns[0].notes[0].pressureCurve;
        if(action==0)newCurve.back().value=.8;else if(action==1)newCurve.push_back({Beat(2),.8,true});else newCurve.pop_back();
        auto engine=std::make_unique<AudioEngine>(),reference=std::make_unique<AudioEngine>();engine->prepare(before,file.parent_path(),rate,true);reference->prepare(after,file.parent_path(),rate,true);equal(render(*engine,512),render(*reference,512));
        const auto plan=compilePlayback(before,rate);std::uint64_t id=0;for(const auto &event:plan.events)if(event.channel==0 && event.on && !event.pitch && !event.expression && event.velocity==.6){id=event.id;break;}
        Sf2NoteRecipe original;auto *source=dynamic_cast<Sf2Instrument *>(engine->instrument(0));check(source && source->captureNoteRecipe(id,0,original),"Future-expression original voice missing");const auto generation=engine->playbackGeneration();
        PlaybackCompiler compiler;compiler.submit(std::make_shared<const Document>(before),std::make_shared<const Document>(after),engine->playbackCompileContext());std::unique_ptr<PlaybackCompiler::Result> ready;const auto deadline=std::chrono::steady_clock::now()+std::chrono::seconds(15);
        while(!(ready=compiler.take())){check(std::chrono::steady_clock::now()<deadline,"Future-expression compiler timeout");std::this_thread::sleep_for(std::chrono::milliseconds(1));}
        check(ready->error.empty() && !ready->retryMidi && ready->update && !ready->update->sf2Restore && !ready->update->adoptionTime,"Future-only expression unnecessarily rebuilt past DSP history");
        check(engine->queueCompiledPlayback(ready->update,ready->generation)==PlaybackQueueResult::Queued,"Future-only expression not queued");
        for(unsigned at=0;at<rate;++at){const unsigned count=std::min(256u,rate-at);auto actual=render(*engine,count),expected=render(*reference,count);equal(actual,expected);for(std::size_t i=0;i<actual.size();++i){maximum=std::max(maximum,std::abs(double(actual[i])-expected[i]));++samples;}at+=count-1;}
        engine->mainThreadTick();Sf2NoteRecipe current;check(!engine->takePlanRejection() && engine->instrument(0)==source && engine->playbackGeneration()==generation && source->captureNoteRecipe(id,original.instance,current) && current.instance==original.instance,"Future-expression edit restarted or lost voice");
        check(Sf2ExpressionTestAccess::read(*source,id)==Sf2ExpressionTestAccess::read(*reference->instrument(0),id),"Future-expression target native state mismatch");++cases;
    }
    std::cout<<"PASS future-only expression: "<<cases<<" cases; samples="<<samples<<"; max PCM error="<<maximum<<"; no donor/deadline, original voice retained, future modify/add/remove, pressure/brightness, native state and host C++ callback new/delete=0\n";return 0;
}

int main(int argc,char **argv){try{
    if(argc==4 && std::string_view(argv[3])=="--future-pressure-loop")return recordingNoteUpdateSuite(argv,false,false,false,false,5);
    if(argc==4 && std::string_view(argv[3])=="--future-brightness-loop")return recordingNoteUpdateSuite(argv,false,false,false,false,6);
    if(argc==4 && std::string_view(argv[3])=="--future-expression")return futureExpressionSuite(argv);
    if(argc==4 && std::string_view(argv[3])=="--pressure-history-undo")return recordingNoteUpdateSuite(argv,false,false,false,false,3,true);
    if(argc==4 && std::string_view(argv[3])=="--brightness-history-undo")return recordingNoteUpdateSuite(argv,false,false,false,false,4,true);
    if(argc==4 && std::string_view(argv[3])=="--pressure-short-loop")return recordingNoteUpdateSuite(argv,false,false,true,false,3);
    if(argc==4 && std::string_view(argv[3])=="--brightness-short-loop")return recordingNoteUpdateSuite(argv,false,false,true,false,4);
    if(argc==4 && std::string_view(argv[3])=="--pressure-only-restore")return recordingNoteUpdateSuite(argv,false,false,false,false,3);
    if(argc==4 && std::string_view(argv[3])=="--brightness-only-restore")return recordingNoteUpdateSuite(argv,false,false,false,false,4);
    if(argc==4 && std::string_view(argv[3])=="--pressure-only-linear")return recordingNoteUpdateSuite(argv,false,true,false,false,3);
    if(argc==4 && std::string_view(argv[3])=="--brightness-only-linear")return recordingNoteUpdateSuite(argv,false,true,false,false,4);
    if(argc==4 && std::string_view(argv[3])=="--expression-history-linear")return recordingNoteUpdateSuite(argv,false,true,false,false,1);
    if(argc==4 && std::string_view(argv[3])=="--expression-history-restore")return recordingNoteUpdateSuite(argv,false,false,false,false,1);
    if(argc==4 && std::string_view(argv[3])=="--same-bin-expression-restore")return recordingNoteUpdateSuite(argv,false,false,false,false,2);
    if(argc==4 && std::string_view(argv[3])=="--boundary-cc-expression-linear")return recordingNoteUpdateSuite(argv,false,true,false,true,0,false,0,true,true,true,true);
    if(argc==4 && std::string_view(argv[3])=="--boundary-cc-expression")return recordingNoteUpdateSuite(argv,false,false,false,true,0,false,0,true,true,true,true);
    if(argc==4 && std::string_view(argv[3])=="--boundary-expression-linear")return recordingNoteUpdateSuite(argv,false,true,false,true,0,false,0,true,true,true);
    if(argc==4 && std::string_view(argv[3])=="--boundary-expression")return recordingNoteUpdateSuite(argv,false,false,false,true,0,false,0,true,true,true);
    if(argc==4 && std::string_view(argv[3])=="--same-track-future-cc-linear")return recordingNoteUpdateSuite(argv,false,true,false,true,0,false,0,true,true);
    if(argc==4 && std::string_view(argv[3])=="--same-track-future-cc")return recordingNoteUpdateSuite(argv,false,false,false,true,0,false,0,true,true);
    if(argc==4 && std::string_view(argv[3])=="--same-track-pitch-restore-linear")return recordingNoteUpdateSuite(argv,false,true,false,true,0,false,0,true);
    if(argc==4 && std::string_view(argv[3])=="--same-track-pitch-restore")return recordingNoteUpdateSuite(argv,false,false,false,true,0,false,0,true);
    if(argc==4 && std::string_view(argv[3])=="--mixed-pitch-restore-linear")return recordingNoteUpdateSuite(argv,false,true,false,true);
    if(argc==4 && std::string_view(argv[3])=="--mixed-pitch-restore")return recordingNoteUpdateSuite(argv,false,false,false,true);
    if(argc==4 && std::string_view(argv[3])=="--loop-edge-retry")return loopBoundaryRetrySuite(argv);
    if(argc==4 && std::string_view(argv[3])=="--short-loop-note-update")return recordingNoteUpdateSuite(argv,false,false,true);
    if(argc==4 && std::string_view(argv[3])=="--linear-note-undo")return recordingNoteUpdateSuite(argv,true,true);
    if(argc==4 && std::string_view(argv[3])=="--recording-note-undo")return recordingNoteUpdateSuite(argv,true);
    if(argc==4 && std::string_view(argv[3])=="--recording-control-update")return recordingNoteUpdateSuite(argv,false,false,false,false,0,false,1);
    if(argc==4 && std::string_view(argv[3])=="--recording-historical-restore")return recordingHistoricalRestoreSuite(argv);
    if(argc==4 && std::string_view(argv[3])=="--recording-program-history")return recordingHistoricalRestoreSuite(argv,true);
    if(argc==4 && std::string_view(argv[3])=="--recording-direct-control")return recordingDirectControlSuite(argv);
    if(argc==4 && std::string_view(argv[3])=="--recording-cropped-pedal")return recordingCroppedPedalSuite(argv);
    if(argc==4 && std::string_view(argv[3])=="--recording-program-update")return recordingNoteUpdateSuite(argv,false,false,false,false,0,false,2);
    if(argc==4 && std::string_view(argv[3])=="--recording-note-update")return recordingNoteUpdateSuite(argv);
    if(argc==4 && std::string_view(argv[3])=="--recording-loop-guard")return recordingLoopGuardSuite(argv);
    if(argc==4 && std::string_view(argv[3])=="--voice-replacement")return replacementSuite(argv);
    if(argc==4 && std::string_view(argv[3])=="--pedal-replacement")return replacementSuite(argv,true);
    if(argc==4 && std::string_view(argv[3])=="--same-bin-velocity")return replacementSuite(argv,false,true);
    if(argc==4 && std::string_view(argv[3])=="--retired-context")return replacementSuite(argv,false,false,true);
    check(argc==3,"Expected calibrated/piano SF2");unsigned cases=0;
    for(unsigned font=1;font<3;++font)for(unsigned rate:{44100u,48000u,96000u})for(unsigned origin=0;origin<3;++origin)for(bool crop:{false,true})for(unsigned gate=0;gate<3;++gate){
        const auto file=std::filesystem::absolute(pathFromUtf8(argv[font]));auto before=song(file,crop,gate),after=before;
        std::erase_if(after.patterns[0].midiControls,[](const auto &e){return e.controller==120;});
        if(origin==2){before.loopRange=after.loopRange=true;before.loopStart=after.loopStart=Beat(1,4);before.loopEnd=after.loopEnd=Beat(4);}
        auto engine=std::make_unique<AudioEngine>(),reference=std::make_unique<AudioEngine>();engine->prepare(before,file.parent_path(),rate,true);reference->prepare(after,file.parent_path(),rate,true);
        if(origin==1){render(*engine,333);render(*reference,333);engine->seek(rate/16);reference->seek(rate/16);}
        if(origin==2){engine->setLoop(true);reference->setLoop(true);render(*engine,rate*2);render(*reference,rate*2);}
        render(*engine,rate*3/4);render(*reference,rate*3/4);
        const auto anchor=*engine->playbackCursorSnapshot();check(anchor.replayOrigin==Sf2ReplayOrigin(origin) && (anchor.replayMask&3)==3,"Actual SF2 replay origin was not published");
        PlaybackCompiler compiler;compiler.submit(std::make_shared<const Document>(before),std::make_shared<const Document>(after),engine->playbackCompileContext());
        std::unique_ptr<PlaybackCompiler::Result> ready;const auto limit=std::chrono::steady_clock::now()+std::chrono::seconds(15);
        while(!(ready=compiler.take())){check(std::chrono::steady_clock::now()<limit,"Automatic SF2 compiler timeout");render(*engine,64);render(*reference,64);std::this_thread::sleep_for(std::chrono::milliseconds(1));}
        if(!ready->error.empty())std::cerr<<ready->error<<'\n';
        check(!ready->retryMidi && ready->error.empty() && ready->update && ready->update->sf2Restore,"Background compiler did not prepare automatic SF2 restore");
        check(ready->compilerThread!=std::this_thread::get_id(),"Automatic SF2 donor prepared on GUI owner");
        auto packet=ready->update->sf2Restore;const auto frame=ready->update->adoptionTime->frame;
        check(frame>=engine->position(),"Automatic SF2 result missed deadline before publication");
        check(engine->queueCompiledPlayback(ready->update,ready->generation)==PlaybackQueueResult::Queued,"Automatic SF2 packet not queued");
        render(*engine,unsigned(frame-engine->position()));render(*reference,unsigned(frame-reference->position()));
        equal(render(*engine,2048),render(*reference,2048));
        if(packet->state()!=Sf2PreparedRestore::State::Complete)std::cerr<<"Automatic packet error="<<int(packet->error())<<" origin="<<origin<<" crop="<<crop<<" rate="<<rate<<'\n';
        check(packet->state()==Sf2PreparedRestore::State::Complete,"Automatic SF2 packet not committed");engine->mainThreadTick();check(!engine->takePlanRejection(),"Automatic SF2 update rejected");packet.reset();
        equal(render(*engine,2048),render(*reference,2048));++cases;
    }
    {
        const auto file=std::filesystem::absolute(pathFromUtf8(argv[1]));auto before=song(file,false),after=before;std::erase_if(after.patterns[0].midiControls,[](const auto &e){return e.controller==120;});
        auto engine=std::make_unique<AudioEngine>();engine->prepare(before,file.parent_path(),48000,true);render(*engine,36000);auto context=engine->playbackCompileContext();
        auto update=compilePlaybackChange(before,after,context);auto unavailable=std::make_shared<PlaybackCursorMailbox>();auto clock=*context.renderCursor->read();clock.replayMask=clock.noteReplayMask=0;unavailable->publish(clock);context.renderCursor=unavailable;
        check(!prepareAutomaticSf2Restore(*update,before,after,context) && !update->sf2Restore && !update->adoptionTime,"Unknown transport history produced a fabricated donor");++cases;
        context=engine->playbackCompileContext();std::atomic<std::uint64_t> revision=2;bool cancelled=false;try{prepareAutomaticSf2Restore(*update,before,after,context,{&revision,1});}catch(const PlaybackCompileCancelled &){cancelled=true;}
        check(cancelled && !update->sf2Restore,"Cancelled preparation published a packet");++cases;
        check(prepareAutomaticSf2Restore(*update,before,after,context) && update->sf2Restore,"Late-publication fixture did not prepare");auto packet=update->sf2Restore;render(*engine,unsigned(update->adoptionTime->frame-engine->position()+1));
        check(engine->queueCompiledPlayback(update,context.generation)==PlaybackQueueResult::Stale && update && packet->state()==Sf2PreparedRestore::State::Prepared,"Late automatic result transferred donor ownership");++cases;
        auto ordinary=before;ordinary.patterns[0].midiControls[0].value=90;context=engine->playbackCompileContext();auto control=compilePlaybackChange(before,ordinary,context);
        check(control && !prepareAutomaticSf2Restore(*control,before,ordinary,context) && !control->adoptionTime,"Ordinary surviving-voice CC edit unnecessarily delayed playback");++cases;
    }
    std::cout<<"PASS automatic SF2 restoration: "<<cases<<" continuous PCM/guard cases (108 PCM + 4 guards); real PlaybackCompiler worker, moving audio cursor, two fonts/three rates, start/seek/loop origins, cropped/uncropped clips, held/sustain/sostenuto gates, same-key microtones, pitch curve, independent surviving channel, exact adoption, unknown-history/cancel/late/ordinary-edit guards and zero host C++ callback allocations\n";return 0;
}catch(const std::exception &e){std::cerr<<e.what()<<'\n';return 1;}}
