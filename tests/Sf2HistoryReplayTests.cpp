// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "engine/Sf2HistoryReplay.h"
#include "engine/MidiGateTimeline.h"
#include "engine/Sf2RestorePreparation.h"
#include "core/Paths.h"
#include <algorithm>
#include <cmath>
#include <iostream>
#include <stdexcept>
#include <future>
using namespace cw;
namespace {
void check(bool value,const char *text){if(!value)throw std::runtime_error(text);}
const MidiControlAddress address{77,3};
RenderPlan score(){
    RenderPlan p;p.channels.resize(3);p.length=2048;
    p.midiInitial={{0,{{127,0}},{},0},{2,{{11,65},{7,100},{0,0,MidiControlKind::ProgramChange}},{},3}};
    p.midiEvents={{0,2,address,1,0,1},{128,2,address,0,7,90},{256,2,address,0,64,127},{320,2,address,0,121,0},{512,2,address,0,74,40},{640,2,address,2}};
    auto note=[&](unsigned frame,std::uint64_t id,double hz,bool on){PlaybackEvent e{frame,id,hz,.8,on,2};e.midi=address;e.playback={77,0,0,0,true};if(on)e.midiProgram=MidiProgramSelection{0,0};return e;};
    p.events.push_back(note(0,100,431,true));
    auto pressure=note(64,100,0,false);pressure.expression=1;pressure.expressionValue=.6;pressure.expressionFrame=64;p.events.push_back(pressure);
    auto pitch=note(192,100,449,false);pitch.pitch=true;p.events.push_back(pitch);
    auto brightness=note(224,100,0,false);brightness.expression=2;brightness.expressionValue=.8;brightness.expressionFrame=224;p.events.push_back(brightness);
    p.events.push_back(note(288,100,0,false));
    // Same-frame authored expression must win CC121, as in the main engine.
    pressure.frame=320;pressure.expressionFrame=320;pressure.expressionValue=.4;p.events.push_back(pressure);
    p.events.push_back(note(384,101,457,true));p.events.push_back(note(480,101,0,false));
    // Unrelated channels must be excluded before their controls are interpreted.
    auto ignored=note(0,999,777,true);ignored.channel=1;auto &events=p.events.edit();events.insert(events.begin(),ignored);
    return p;
}
std::vector<float> render(Sf2Instrument &s,unsigned frames){std::vector<float> pcm(frames*2);unsigned at=0;constexpr unsigned sizes[]{1,73,256,97};unsigned i=0;while(at<frames){const auto n=std::min(sizes[i++%4],frames-at);s.render(pcm.data()+at*2,n);at+=n;}check(!s.takeProcessingError(),"Replay/reference processing failed");return pcm;}
void equal(const std::vector<float> &a,const std::vector<float> &b){double peak=0;for(std::size_t i=0;i<a.size();++i)peak=std::max(peak,std::abs(double(a[i])-b[i]));if(peak>1e-6){std::cerr<<"Replay PCM peak "<<peak<<'\n';throw std::runtime_error("Replay differs from independent manual native controls");}}
// Independent reference: explicit musical actions, not iteration over the
// replay plan or use of the new shared dispatch helpers.
void reference(Sf2Instrument &s,unsigned target,bool inclusive){
    constexpr unsigned frames[]{0,64,128,192,224,256,288,320,384,480,512,640};unsigned pos=0;
    for(unsigned i=0;i<std::size(frames);++i){const auto at=frames[i];if(at>target || (at==target && !inclusive))break;if(at>pos)render(s,at-pos);pos=at;
        switch(i){
        case 0:check(s.beginMidiControls(address) && s.controlChange(address,11,65) && s.controlChange(address,7,100) && s.programChange(address,0) && s.noteOnWithMidi(100,431,.8,address),"Reference start failed");break;
        case 1:s.setPlaybackExpression(100,1,.6,64);break;
        case 2:check(s.controlChangeAt(address,7,90,128),"Reference CC7 failed");break;
        case 3:s.setPitch(100,449);break;
        case 4:s.setPlaybackExpression(100,2,.8,224);break;
        case 5:check(s.controlChangeAt(address,64,127,256),"Reference pedal failed");break;
        case 6:s.noteOff(100);break;
        case 7:check(s.controlChangeAt(address,121,0,320),"Reference reset failed");s.setPlaybackExpression(100,1,.4,320);break;
        case 8:check(s.noteOnWithMidi(101,457,.8,address),"Reference second note failed");break;
        case 9:s.noteOff(101);break;
        case 10:check(s.controlChangeAt(address,74,40,512),"Reference CC74 failed");break;
        case 11:s.endMidiControls(address);break;
        }
    }
    if(target>pos)render(s,target-pos);
}
template<class F>void fails(F &&f){bool failed=false;try{f();}catch(const std::exception &){failed=true;}check(failed,"Invalid replay request accepted");}
}
int main(int argc,char **argv){try{
    check(argc==3,"Expected calibrated and default piano SF2");unsigned cases=0;
    for(int font=1;font<3;++font)for(unsigned rate:{44100u,48000u,96000u})for(unsigned at:{0u,1u,63u,64u,65u,128u,289u,320u,512u,640u,641u})for(bool inclusive:{false,true}){
        const auto file=pathFromUtf8(argv[font]);Sf2HistoryReplay replay(score(),2,std::make_unique<Sf2Instrument>(file,rate),rate);Sf2Instrument ref(file,rate);
        // Exercise multiple forward requests and arbitrary chunk lengths.
        replay.advanceTo(at/2);replay.advanceTo(at,{},inclusive);reference(ref,at,inclusive);
        check(replay.position()==at,"Replay lost the requested sample position");const auto actual=render(replay.instrument(),2048),expected=render(ref,2048);if(at==128){double energy=0;for(auto sample:expected)energy+=double(sample)*sample;check(energy>1e-10,"Held-note reference unexpectedly silent");}equal(actual,expected);++cases;
    }
    // File export starts from a prepared synth. Live play and score preview
    // also seek to zero, sometimes after a different note was sounding.
    for(unsigned rate:{44100u,48000u,96000u,192000u})for(auto send:{Sf2ToneSettings::reverb,Sf2ToneSettings::chorus}){
        Sf2ToneSettings tone;
        tone.values[send]=75;
        const auto piano=pathFromUtf8(argv[2]);
        Sf2Instrument fresh(piano,rate,0,0,tone),restarted(piano,rate,0,0,tone);
        const auto play=[rate](Sf2Instrument &s){
            check(s.noteOn(1,326.72,.8),"Wet SF2 note failed");
            return render(s,rate/2+13);
        };
        fresh.silence();
        const auto expected=play(fresh);
        check(std::ranges::any_of(expected,[](float x){return std::abs(x)>1.e-4;}),"Wet SF2 was silent");
        restarted.silence();
        restarted.silence();
        equal(play(restarted),expected);
        restarted.silence();
        equal(play(restarted),expected);
    }
    const auto file=pathFromUtf8(argv[1]);auto p=score();
    {
        Document d;
        auto &channel=d.channels.front();
        channel.kind="sf2";channel.asset=pathToUtf8(file);
        d.clips.front().length=Beat(12);
        d.automation.push_back({newId(),"","referenceHz",true,false,{{newId(),Beat{},460},{newId(),Beat(12),432}}});
        for(int i=0;i<4;++i){
            Note note{newId(),Beat(i,2),Beat(8),Pitch::relative(i*123.4),.55,channel.id};
            note.midiChannel=i;
            d.patterns.front().notes.push_back(note);
        }
        auto engine=std::make_unique<AudioEngine>();
        engine->prepare(d,file.parent_path(),48000);
        engine->seek(72000);
        auto context=engine->playbackCompileContext();
        check(context.noteSnapshot && context.sf2Defaults.size()==1 && !context.sf2Defaults[0].empty(),
              "Missing immutable SF2 defaults");
        auto next=d;
        next.patterns.front().notes.back().velocity=.25;
        const auto fast=compilePlaybackChange(d,next,context);
        context.sf2Defaults.clear();
        const auto fresh=compilePlaybackChange(d,next,context);
        check(fast && fresh && fast->midiControlMask==1 && fast->controlTimelines.size()==4 &&
              fresh->controlTimelines.size()==4,"Missing live SF2 control timelines");
        for(const auto &line:fast->controlTimelines){
            const auto other=std::ranges::find(fresh->controlTimelines,line.address,&MidiControlTimeline::address);
            check(other!=fresh->controlTimelines.end() && !line.bytes.empty() && line.bytes==other->bytes &&
                  line.start==other->start && line.end==other->end,
                  "Cached SF2 preset differs from a fresh receiver");
        }
        std::vector<std::uint64_t> ids;
        for(const auto &event:fast->plan.events)if(event.on && !event.pitch && !event.expression)ids.push_back(event.id);
        auto plain=fast->plan;plain.events.edit();
        const auto pagedGates=compileMidiGateTimelines(fast->plan,ids),plainGates=compileMidiGateTimelines(plain,ids);
        check(ids.size()==4 && pagedGates.size()==4 && plainGates.size()==4,"Missing SF2 gates");
        for(const auto id:ids)
            check(std::ranges::equal(pagedGates.at(id),plainGates.at(id),[](const auto &a,const auto &b){
                return a.frame==b.frame && a.state==b.state;
            }),"Paged SF2 gate history differs from the complete timeline");

        // A note ending before the seek did not sound on the current pass.
        // Adopting it must leave the four already-held voices untouched.
        auto clean=std::make_unique<AudioEngine>();
        clean->prepare(d,file.parent_path(),48000);clean->seek(72000);
        std::array<float,512> a{},b{};
        engine->process(a.data(),256);clean->process(b.data(),256);
        check(a==b,"Seek control mismatch");
        auto early=d;
        early.patterns.front().notes.push_back({newId(),Beat(1),Beat(1),Pitch::relative(27.),.8,channel.id});
        const auto active=engine->playbackCompileContext();
        auto edit=compilePlaybackChange(d,early,active);
        check(edit && edit->midiControlMask==1 && !prepareAutomaticSf2Restore(*edit,d,early,active,{}) &&
              !edit->sf2Restore,"Pre-seek note prepared an unnecessary SF2 donor");
        check(engine->queueCompiledPlayback(edit,active.generation)==PlaybackQueueResult::Queued,"Pre-seek edit rejected");
        for(int i=0;i<8;++i){
            engine->process(a.data(),256);clean->process(b.data(),256);
            check(!engine->takePlanRejection() && a==b,"Pre-seek edit changed the sound of held notes");
        }
    }
    for(int font=1;font<3;++font)for(unsigned rate:{44100u,48000u,96000u}){
        const auto asset=pathFromUtf8(argv[font]);
        auto job=std::async(std::launch::async,[asset,rate]{auto worker=std::make_unique<Sf2HistoryReplay>(score(),2,std::make_unique<Sf2Instrument>(asset,rate),rate);worker->advanceTo(320,{},true);return worker;});
        Sf2Instrument expected(asset,rate);reference(expected,320,true);
        auto worker=job.get();equal(render(worker->instrument(),2048),render(expected,2048));++cases;
    }
    // Cancellation while a real worker is executing a very long replay. A
    // promise marks the completed prefix; no sleeps or unsynchronized cursor reads.
    std::atomic<std::uint64_t> runningRevision{1};std::promise<void> ready;auto prepared=ready.get_future();
    auto running=std::async(std::launch::async,[&]{PlaybackCancellation token{&runningRevision,1};Sf2HistoryReplay worker(p,2,std::make_unique<Sf2Instrument>(file,48000),48000,token);worker.advanceTo(64,token);ready.set_value();try{worker.advanceTo(std::uint64_t(1)<<40,token);}catch(const PlaybackCompileCancelled &){return worker.position();}throw std::runtime_error("Long worker replay did not cancel");});
    prepared.get();runningRevision=2;const auto stopped=running.get();check(stopped>=64 && stopped<(std::uint64_t(1)<<40),"Worker cancellation lost its completed prefix");
    std::atomic<std::uint64_t> revision{1};PlaybackCancellation cancel{&revision,1};
    Sf2HistoryReplay replay(p,2,std::make_unique<Sf2Instrument>(file,48000),48000,cancel);replay.advanceTo(64,cancel);
    revision=2;fails([&]{replay.advanceTo(1024,cancel);});check(replay.position()==64,"Cancelled replay advanced");
    fails([&]{replay.advanceTo(32);});check(replay.position()==64,"Backward replay changed position");
    Sf2Instrument ref(file,48000);reference(ref,64,false);equal(render(replay.instrument(),2048),render(ref,2048));
    fails([&]{Sf2HistoryReplay bad(p,3,std::make_unique<Sf2Instrument>(file,48000),48000);});
    fails([&]{Sf2HistoryReplay bad(p,2,std::make_unique<Sf2Instrument>(file,44100),48000);});
    auto active=std::make_unique<Sf2Instrument>(file,48000);check(active->noteOn(100,431,.8),"Active-source guard setup failed");fails([&]{Sf2HistoryReplay bad(p,2,std::move(active),48000);});
    auto trim=p;for(auto &e:trim.events.edit())if(e.channel==2 && e.on && !e.pitch && !e.expression){e.elapsedSeconds=.1;break;}
    fails([&]{Sf2HistoryReplay bad(trim,2,std::make_unique<Sf2Instrument>(file,48000),48000);});
    auto invalid=p;invalid.midiEvents[0].value=0;fails([&]{Sf2HistoryReplay bad(invalid,2,std::make_unique<Sf2Instrument>(file,48000),48000);});
    invalid=p;auto &unordered=invalid.events.edit();std::swap(unordered[1],unordered.back());fails([&]{Sf2HistoryReplay bad(invalid,2,std::make_unique<Sf2Instrument>(file,48000),48000);});
    std::cout<<"PASS SF2 history replay: "<<cases<<" independent PCM checkpoints, two fonts/three rates, exact boundaries, pitch/pressure/brightness, pedal/reset/program context, source filtering, incremental replay, worker ownership handoff and in-flight cancellation; cropped history explicitly rejected\n";return 0;
}catch(const std::exception &e){std::cerr<<e.what()<<'\n';return 1;}}
