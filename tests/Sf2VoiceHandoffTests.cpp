// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "engine/Sf2VoiceHandoff.h"
#include "core/Paths.h"
#include "../tools/RealtimeAllocationTrace.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <future>
#include <iostream>
#include <stdexcept>
using namespace cw;
namespace {
const MidiControlAddress address{77,3},other{88,1};
constexpr unsigned actions[]{0,4097,4101,4103,4110,4111,4112,4113,4117,4151,4200,4210};
std::array<unsigned,6> scenario{};
void check(bool v,const char *text){if(!v)throw std::runtime_error(text);}
void discard(Sf2Instrument &s,unsigned n){std::array<float,512> a{};while(n){const auto k=std::min(n,256u);s.render(a.data(),int(k));n-=k;}}
RenderPlan score(unsigned mode,unsigned bias=0){
    RenderPlan p;p.channels.resize(1);p.length=300000+bias;
    p.midiInitial={{0,{{10,33},{11,95}},{},3}};p.midiEvents={{bias,0,address,1,0,0}};
    auto cc=[&](unsigned frame,unsigned controller,unsigned value){p.midiEvents.push_back({frame+bias,0,address,0,controller,value});};
    cc(4103,10,110);cc(4111,121,0);if(mode==2){cc(4113,64,127);cc(4151,64,0);}cc(4210,10,42);
    auto note=[&](unsigned frame,bool on){PlaybackEvent e{frame+bias,100,431,.8,on,0};e.midi=address;e.playback={77,0,0,0,true};return e;};
    p.events.push_back(note(mode>=3?4110:0,true));
    auto pitch=note(4097,false);pitch.pitch=true;pitch.hz=449;p.events.push_back(pitch);
    auto pressure=note(4101,false);pressure.expression=1;pressure.expressionValue=.65;pressure.expressionFrame=4101+bias;p.events.push_back(pressure);
    if(mode==1 || mode==2)p.events.push_back(note(4117,false));if(mode==4)p.events.push_back(note(4112,false));
    pitch.frame=4200+bias;pitch.hz=457;p.events.push_back(pitch);
    auto &events=p.events.edit();
    std::stable_sort(events.begin(),events.end(),[](const auto &a,const auto &b){return a.frame<b.frame;});return p;
}
// Independent explicit native controls, not the plan dispatcher or replay.
struct Oracle {
    Sf2Instrument &s;unsigned mode;bool target;unsigned position=0,next=0;
    Oracle(Sf2Instrument &source,unsigned m,bool withTarget,unsigned phase):s(source),mode(m),target(withTarget){if(phase)discard(s,phase);}
    void event(unsigned i){switch(i){
    case 0:check(s.beginMidiControls(address) && s.controlChange(address,10,33) && s.controlChange(address,11,95),"Oracle context failed");
        check(s.noteOnWithMidi(200,523,.7,other) && s.noteOnWithMidi(201,659,.4,other),"Oracle ambient failed");if(target && mode<3)on();break;
    case 1:s.setPitch(100,449);break;
    case 2:s.setPlaybackExpression(100,1,.65,4101);break;
    case 3:check(s.controlChangeAt(address,10,110,4103),"Oracle pan failed");break;
    case 4:if(target && mode>=3)on();break;
    case 5:check(s.controlChangeAt(address,121,0,4111),"Oracle reset failed");break;
    case 6:if(mode==4)s.noteOff(100);break;
    case 7:if(mode==2)check(s.controlChangeAt(address,64,127,4113),"Oracle pedal failed");break;
    case 8:if(mode==1 || mode==2)s.noteOff(100);break;
    case 9:if(mode==2)check(s.controlChangeAt(address,64,0,4151),"Oracle pedal release failed");break;
    case 10:s.setPitch(100,457);break;
    case 11:check(s.controlChangeAt(address,10,42,4210),"Oracle later pan failed");break;
    }}
    void on(){check(s.noteOnWithMidi(100,431,.8,address),"Oracle target failed");s.bindPlaybackVoice(100,{77,0,0,0,true});}
    void current(){while(next<std::size(actions) && actions[next]==position)event(next++);}
    void advance(unsigned frame,bool inclusive){
        while(next<std::size(actions) && (actions[next]<frame || (inclusive && actions[next]==frame))){
            const auto at=actions[next];if(at>position)discard(s,at-position);position=at;event(next++);
        }
        if(frame>position)discard(s,frame-position);position=frame;
    }
    unsigned nextAt(unsigned end) const {return next<std::size(actions)?std::min(end,actions[next]):end;}
};
std::unique_ptr<Sf2HistoryReplay> replay(const std::filesystem::path &file,unsigned rate,unsigned mode,unsigned bias=0){return std::make_unique<Sf2HistoryReplay>(score(mode,bias),0,std::make_unique<Sf2Instrument>(file,rate),rate);}
void compare(Sf2VoiceHandoff &handoff,Oracle &receiver,Oracle &reference,unsigned frames,std::uint64_t generation=9,bool success=true){
    std::array<float,512> actual{},expected{};double peak=0,energy=0;unsigned iteration=0;const auto end=receiver.position+frames;
    cw::probe::Allocations allocations;
    while(receiver.position<end){
        receiver.current();reference.current();constexpr unsigned lengths[]{1,17,73,256};
        const auto n=std::min({end-receiver.position,receiver.nextAt(end)-receiver.position,lengths[iteration++%4]});check(n,"Oracle did not consume current event");
        cw::probe::enter(&allocations);const auto ok=handoff.render(receiver.s,std::span<float>(actual.data(),2*n),generation,receiver.position);cw::probe::leave();
        check(ok==success,"Handoff renderer success/rejection changed");reference.s.render(expected.data(),int(n));
        for(unsigned i=0;i<2*n;++i){peak=std::max(peak,std::abs(double(actual[i])-expected[i]));energy+=double(expected[i])*expected[i];}
        receiver.position+=n;reference.position+=n;
    }
    check(!allocations.allocations && !allocations.deallocations,"Handoff rendering allocated/deleted host C++ objects");
    if(peak>1e-6){std::cerr<<"handoff peak="<<peak<<'\n';throw std::runtime_error("Cached suffix/native handoff differs from full original history");}
    check(energy>1e-9,"Handoff oracle silent");
    if(success)check(handoff.state()==Sf2VoiceHandoff::State::Complete,"Handoff did not finish");
    else check(handoff.state()==Sf2VoiceHandoff::State::Cancelled || handoff.state()==Sf2VoiceHandoff::State::Failed,"Rejected/cancelled handoff became active");
}
template<class F>void rejects(F &&f){bool failed=false;try{f();}catch(const std::exception &){failed=true;}check(failed,"Invalid handoff preparation accepted");}
}
int main(int argc,char **argv){try{
    check(argc==3,"Expected calibrated and default SF2");unsigned cases=0;
    for(int font=1;font<3;++font)for(unsigned rate:{44100u,48000u,96000u})for(unsigned phase:{0u,17u,63u})
    for(unsigned at:{4096u,4105u,4111u,4159u})for(unsigned mode=0;mode<3;++mode)for(bool inclusive:{false,true}){
        scenario={unsigned(font),rate,phase,at,mode,unsigned(inclusive)};
        const auto file=pathFromUtf8(argv[font]);Sf2Instrument receiver(file,rate),reference(file,rate);
        Oracle live(receiver,mode,false,phase),expected(reference,mode,true,phase);live.advance(at,inclusive);expected.advance(at,inclusive);
        const auto cached=receiver.cachedNativeFrames();check(bool(cached),"Native cache query failed");
        auto handoff=Sf2VoiceHandoff::prepare(replay(file,rate,mode),at,100,*cached,9,0,inclusive);
        cw::probe::Allocations allocations;cw::probe::enter(&allocations);const auto begun=handoff->begin(receiver,9,at);cw::probe::leave();
        check(begun,"Matching handoff begin rejected");check(!allocations.allocations && !allocations.deallocations,"Handoff begin allocated host C++ objects");
        compare(*handoff,live,expected,512);++cases;
    }
    const auto file=pathFromUtf8(argv[1]);
    for(unsigned phase:{0u,17u,63u})for(unsigned at:{0u,4115u,200000u}){
        scenario={1,48000,phase,at,at==4115?3u:at==200000?1u:0u,1};
        const unsigned mode=at==4115?3:at==200000?1:0;Sf2Instrument receiver(file,48000),reference(file,48000);
        Oracle live(receiver,mode,false,phase),expected(reference,mode,true,phase);live.advance(at,true);expected.advance(at,true);
        auto handoff=Sf2VoiceHandoff::prepare(replay(file,48000,mode,64),at+64,100,*receiver.cachedNativeFrames(),9,64);
        check(handoff->begin(receiver,9,at),"Initial/late-onset/tail-only handoff rejected");compare(*handoff,live,expected,512);
        if(at==200000){Sf2NoteRecipe absent;check(!receiver.captureNoteRecipe(100,0,absent),"Fully ended voice was restarted");}++cases;
    }
    for(unsigned phase:{0u,17u,63u}){
        Sf2Instrument receiver(file,48000),reference(file,48000);Oracle live(receiver,4,false,phase),expected(reference,4,true,phase);
        live.advance(4115,true);expected.advance(4115,true);
        auto handoff=Sf2VoiceHandoff::prepare(replay(file,48000,4,64),4179,100,*receiver.cachedNativeFrames(),9,64);
        check(handoff->begin(receiver,9,4115),"Within-quantum on/off handoff rejected");compare(*handoff,live,expected,512);
        const auto layers=receiver.physicalNoteLayers(100);check(!layers || !*layers,"Never-audible short key was resurrected");++cases;
    }
    for(int font=1;font<3;++font)for(unsigned rate:{44100u,48000u,96000u}){
        const auto asset=pathFromUtf8(argv[font]);Sf2Instrument receiver(asset,rate),reference(asset,rate);
        Oracle live(receiver,2,false,17),expected(reference,2,true,17);live.advance(4105,true);expected.advance(4105,true);
        const auto cache=*receiver.cachedNativeFrames();auto job=std::async(std::launch::async,[=]{return Sf2VoiceHandoff::prepare(replay(asset,rate,2),4105,100,cache,9,0,true,{},7);});
        auto handoff=job.get();check(handoff->begin(receiver,9,4105),"Transferred worker result rejected");compare(*handoff,live,expected,512);++cases;
        Sf2NoteRecipe adopted;check(receiver.captureNoteRecipe(100,0,adopted) && adopted.playback.scope==77 && adopted.playback.iteration==7 && adopted.playback.originFrame==0,"Transferred result lost transport iteration or project birth identity");
    }
    rejects([&]{Sf2VoiceHandoff::prepare(replay(file,48000,0),4105,999,55,9);});
    rejects([&]{Sf2VoiceHandoff::prepare(replay(file,48000,0),4105,100,64,9);});
    rejects([&]{Sf2VoiceHandoff::prepare(replay(file,48000,0),0,100,0,9,64);});
    auto used=replay(file,48000,0);used->advanceTo(64);rejects([&]{Sf2VoiceHandoff::prepare(std::move(used),4105,100,55,9);});
    auto phaseGuard=replay(file,48000,0);rejects([&]{phaseGuard->prepareNativePhase(64);});phaseGuard->prepareNativePhase(17);rejects([&]{phaseGuard->prepareNativePhase(0);});
    auto released=std::make_unique<Sf2Instrument>(file,48000);check(released->noteOn(100,431,.8),"Released-source setup failed");released->noteOff(100);
    rejects([&]{Sf2HistoryReplay invalid(score(0),0,std::move(released),48000);});
    auto ended=score(0);ended.midiEvents.push_back({4113,0,address,2});std::stable_sort(ended.midiEvents.begin(),ended.midiEvents.end(),[](const auto &a,const auto &b){return a.frame<b.frame;});
    rejects([&]{Sf2VoiceHandoff::prepare(std::make_unique<Sf2HistoryReplay>(ended,0,std::make_unique<Sf2Instrument>(file,48000),48000),4105,100,55,9);});
    std::atomic<std::uint64_t> revision{2};PlaybackCancellation cancelled{&revision,1};
    rejects([&]{Sf2VoiceHandoff::prepare(replay(file,48000,0),4105,100,55,9,0,true,cancelled);});
    for(unsigned mismatch=0;mismatch<4;++mismatch){
        Sf2Instrument receiver(file,48000);Oracle live(receiver,0,false,0);live.advance(4105,true);
        auto handoff=Sf2VoiceHandoff::prepare(replay(file,48000,0),4105,100,55,9);
        if(mismatch==0)check(!handoff->begin(receiver,10,4105) && handoff->error()==Sf2VoiceHandoff::Error::Generation,"Stale generation accepted");
        if(mismatch==1)check(!handoff->begin(receiver,9,4106) && handoff->error()==Sf2VoiceHandoff::Error::Frame,"Stale frame accepted");
        if(mismatch==2){check(receiver.controlChange(address,7,23),"Context mismatch setup failed");check(!handoff->begin(receiver,9,4105) && handoff->error()==Sf2VoiceHandoff::Error::Context,"Changed context accepted");}
        if(mismatch==3){handoff->cancel();check(!handoff->begin(receiver,9,4105) && handoff->state()==Sf2VoiceHandoff::State::Cancelled,"Cancelled payload accepted");}
        Sf2NoteRecipe absent;check(!receiver.captureNoteRecipe(100,0,absent),"Rejected handoff created a note");
    }
    for(unsigned mismatch=0;mismatch<4;++mismatch){
        const auto asset=pathFromUtf8(argv[mismatch==0?2:1]);const unsigned rate=mismatch==1?44100:48000;
        Sf2Instrument receiver(asset,rate),reference(asset,rate);Oracle live(receiver,0,false,0),expected(reference,0,false,0);
        live.advance(4105,true);expected.advance(4105,true);
        auto handoff=Sf2VoiceHandoff::prepare(replay(file,48000,0),4105,100,55,9);
        if(mismatch==2){check(receiver.noteOnWithMidi(100,431,.8,address) && reference.noteOnWithMidi(100,431,.8,address),"Existing-ID guard setup failed");}
        if(mismatch==3){discard(receiver,1);discard(reference,1);++live.position;++expected.position;}
        check(!handoff->begin(receiver,9,4105),"Asset/rate/existing-ID/cache mismatch accepted");
        const auto error=mismatch<2?Sf2VoiceHandoff::Error::Receiver:mismatch==2?Sf2VoiceHandoff::Error::ExistingId:Sf2VoiceHandoff::Error::Cache;
        check(handoff->error()==error,"Handoff mismatch reported wrong cause");compare(*handoff,live,expected,512,9,false);
    }
    for(bool cancelActive:{false,true}){
        Sf2Instrument receiver(file,48000),reference(file,48000),original(file,48000);
        Oracle live(receiver,0,false,0),expected(reference,0,false,0),full(original,0,true,0);
        live.advance(4105,true);expected.advance(4105,true);full.advance(4105,true);
        auto handoff=Sf2VoiceHandoff::prepare(replay(file,48000,0),4105,100,55,9);check(handoff->begin(receiver,9,4105),"Active cancellation setup failed");
        std::array<float,10> first{},oracle{};check(handoff->render(receiver,first,9,4105),"Active prefix failed");original.render(oracle.data(),5);discard(reference,5);
        for(std::size_t i=0;i<first.size();++i)check(std::abs(first[i]-oracle[i])<=1e-6,"Cancelled prefix was not correct before cancellation");
        live.position+=5;expected.position+=5;full.position+=5;
        cw::probe::Allocations allocations;cw::probe::enter(&allocations);if(cancelActive)handoff->cancel();cw::probe::leave();
        check(!allocations.allocations && !allocations.deallocations,"Cancellation destroyed worker data on audio owner");
        compare(*handoff,live,expected,512,cancelActive?9:10,false);
        if(!cancelActive)check(handoff->error()==Sf2VoiceHandoff::Error::Generation,"Active stale generation not rejected");
        Sf2NoteRecipe absent;check(!receiver.captureNoteRecipe(100,0,absent),"Cancelled/stale payload imported a voice");
    }
    std::cout<<"PASS SF2 voice handoff: "<<cases<<" independent PCM cases, two fonts/three rates, native phases 0/17/63, cursor boundary policies, within-quantum pitch/pressure/CC/reset/gate/pedal, biased clocks, late onset, completed tail, actual worker transfer and bounded host-allocation-free audio adoption/rendering\n";return 0;
}catch(const std::exception &e){std::cerr<<e.what()<<" scenario:";for(auto value:scenario)std::cerr<<' '<<value;std::cerr<<'\n';return 1;}}
