// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "engine/AudioEngine.h"
#include "core/MidiInputDispatch.h"
#include "core/Paths.h"
#include "plugins/PluginHost.h"
#include "plugins/RemoteInstrument.h"
#include "../tools/RealtimeAllocationTrace.h"
#include <chrono>
#include <cmath>
#include <iostream>
#include <numbers>
using namespace cw;
static void check(bool okay,const char *why){if(!okay)throw std::runtime_error(why);}
static std::uint32_t packet(unsigned s,unsigned a,unsigned b=0){return s|(a<<8)|(b<<16);}
static constexpr std::uint64_t clockOrigin=100000000000ull;
static std::uint64_t ns(unsigned frame){return clockOrigin+std::uint64_t(std::llround(double(frame)*1e9/48000));}
int main(int argc,char **argv){try{
    check(argc==4,"Application, CLAP and VST3 required");
    for(unsigned kind=0;kind<2;++kind)for(bool isolated:{false,true})for(bool offline:{true,false}){
        const auto path=std::filesystem::absolute(argv[kind+2]);
        auto seed=makePlugin(path,48000,0,{});
        auto d=demoDocument();d.patterns[0].notes.clear();d.patterns[0].midiControls.clear();d.automation.clear();d.masterGain=1;d.mixer.assign(2,MixerStrip{});
        d.channels[0].kind=kind?"vst3":"clap";d.channels[0].asset=pathToUtf8(path);d.channels[0].pluginState=capturePluginState(*seed);d.channels[0].mixer=0;
        AudioEngine engine;engine.prepare(d,path.parent_path(),48000,offline,isolated?std::filesystem::path(argv[1]):std::filesystem::path{});engine.setAuditionOnly(true);
        std::array<double,128> keys{};keys[69]=431;keys[70]=449;keys[72]=567;engine.configureMidiInput(0,keys,MidiPerformance{},0);
        AudioEngine baseline;baseline.prepare(d,path.parent_path(),48000,offline,isolated?std::filesystem::path(argv[1]):std::filesystem::path{});baseline.setAuditionOnly(true);baseline.configureMidiInput(0,keys,MidiPerformance{},0);
        const std::array<PluginPresetControl,5> history{MidiCCMessage{2,7,127},MidiCCMessage{2,0,1},MidiCCMessage{2,32,2},MidiProgramMessage{2,kind?7u:127u},MidiCCMessage{2,32,3}};
        const auto prepared=preparePluginProgramHistory(path,48000,0,d.channels[0].pluginState,history,isolated?std::filesystem::path(argv[1]):std::filesystem::path{});
        auto preset=isolated?makeRemotePlugin(argv[1],path,48000,0,prepared.state):makePlugin(path,48000,0,prepared.state);preset->setOfflineRender(offline);
        check(engine.supportsLiveProgramInput(0) && engine.supportsLiveControllerInput(0,2,0) && engine.supportsLiveControllerInput(0,2,32),"Default driver did not expose Bank input");
        MidiInputDispatch driver;driver.setSink([](void *p,const MidiStampedMessage &m)noexcept{return static_cast<AudioEngine*>(p)->enqueueMidiInput(m);},&engine,17);
        const std::array<std::pair<unsigned,std::uint32_t>,10> input{{{0,packet(178,7,127)},{0,packet(146,69,127)},{64,packet(178,0,1)},{80,packet(178,32,2)},{100,packet(146,70,127)},{200,packet(130,70)},{256,packet(194,kind?7:127)},{256,packet(178,32,3)},{256,packet(146,72,127)},{266,packet(130,72)}}};
        for(const auto &[at,message]:input)check(driver.deliver({message,0,ns(at)}),"Bank driver enqueue failed");
        std::vector<float> captured(2000000);std::atomic<unsigned> frames=0,until=UINT_MAX;std::atomic<bool> failed=false;std::exception_ptr failure;probe::Allocations allocations;
        std::jthread audio([&](std::stop_token stop){try{
            unsigned at=0;while(!stop.stop_requested() && at<until.load()){
                check(at+64<=captured.size()/2,"Driver preparation did not finish");
                {probe::enter(&allocations);struct Leave{~Leave(){probe::leave();}}leave;engine.processInputAt(nullptr,0,captured.data()+at*2,64,ns(at));}
                check(!engine.takePluginProcessingError() && !engine.takeMidiInputFailure(),"Default driver reported Program/input failure");at+=64;frames=at;if(isolated && !offline)std::this_thread::sleep_for(std::chrono::milliseconds(2));else std::this_thread::yield();
            }engine.stopProcessing();
        }catch(...){failure=std::current_exception();failed=true;engine.stopProcessing();}});
        const auto deadline=std::chrono::steady_clock::now()+std::chrono::seconds(20);std::uint64_t ready=0;
        while(!failed.load()){
            engine.mainThreadTick();auto state=engine.liveProgramInputStatus();check(state && !state->failed,"Control preparation failed");
            if(state->active>=2 && !state->preparing){ready=256+state->preparationDelayFrames;until=unsigned(std::max<std::uint64_t>(ready+engine.latencyFrames()+512,frames.load()+128));break;}
            check(std::chrono::steady_clock::now()<deadline,"Default Program request timed out");std::this_thread::yield();
        }
        while(!failed.load() && frames.load()<until.load()){engine.mainThreadTick();check(std::chrono::steady_clock::now()<deadline,"Driver audio did not finish");std::this_thread::yield();}
        audio.request_stop();audio.join();if(failure)std::rethrow_exception(failure);engine.mainThreadTick();driver.setSink(nullptr,nullptr);
        check(ready>=256 && !allocations.allocations && !allocations.deallocations,"Driver allocated/freed or did not receive a ready preset");
        std::vector<float> oracle(frames.load()*2);check(baseline.previewControlChange(0,2,7,127) && baseline.previewNote(99,0,431,1,true,2),"Reference original key failed");
        check(baseline.previewNote(98,0,449,1,true,2,ns(100)) && baseline.previewNote(98,0,449,0,false,2,ns(200)),"Reference pending-bank key failed");
        std::exception_ptr referenceFailure;std::thread reference([&]{try{
            unsigned at=0;std::array<float,512> sound{};while(at<frames){
                if(at==ready)check(preset->noteOnWithMidi(100,567,1,{0,2}),"Reference preset key failed");if(at==ready+10)preset->noteOff(100);
                unsigned count=std::min(64u,frames.load()-at);if(at<ready)count=unsigned(std::min<std::uint64_t>(count,ready-at));else if(at<ready+10)count=unsigned(std::min<std::uint64_t>(count,ready+10-at));
                baseline.processInputAt(nullptr,0,oracle.data()+at*2,count,ns(at));
                if(at>=ready){preset->render(sound.data(),count);for(unsigned i=0;i<count*2;++i)oracle[at*2+i]+=sound[i]*Note::velocityPlaybackGain;}at+=count;if(isolated && !offline)std::this_thread::sleep_for(std::chrono::milliseconds(2));
            }baseline.stopProcessing();preset->stopProcessing();
        }catch(...){referenceFailure=std::current_exception();}});reference.join();if(referenceFailure)std::rethrow_exception(referenceFailure);
        double maximum=0;const auto latency=engine.latencyFrames();
        for(unsigned frame=0;frame<frames;++frame){const auto old=std::int64_t(frame)-latency,newAt=old-std::int64_t(ready);double expected=0;
            if(kind){expected=old<0?0:.11;if(newAt>=0)expected+=.103+(newAt<10?.01:0);}
            else{if(old>=0)expected=.02*std::sin(2*std::numbers::pi*431*old/48000.);
                if(old>=100 && old<264)expected+=.02*(old<200?1:(264-old)/64.)*std::sin(2*std::numbers::pi*449*(old-100)/48000.);
                if(newAt>=0 && newAt<74)expected+=.138*(newAt<10?1:(74-newAt)/64.)*std::sin(2*std::numbers::pi*567*newAt/48000.);}
            for(unsigned c=0;c<2;++c){if(!kind)check(std::abs(oracle[frame*2+c]-expected*Note::velocityPlaybackGain)<4e-6,"Independent CLAP oracle disagrees with waveform formula");const double error=std::abs(captured[frame*2+c]-oracle[frame*2+c]);maximum=std::max(maximum,error);if(error>4e-6){std::cerr<<"kind="<<kind<<" isolated="<<isolated<<" frame="<<frame<<" ready="<<ready<<" latency="<<latency<<" actual="<<captured[frame*2+c]<<" expected="<<oracle[frame*2+c]<<'\n';throw std::runtime_error("Bank input selected a wrong program/bank or changed held audio");}}
        }
        check(engine.liveProgramInputStatus()->delayFrames==0,"Default driver did not catch up between phrases");
        unsigned copies=0;while(driver.pop())++copies;check(copies==10,"Program input lost raw recording copies");
        auto saved=d;engine.captureStates(saved);check(saved==d,"Live Program mutated editable project state");
        std::cout<<"LIVE_PROGRAM_BANK kind="<<kind<<" isolated="<<isolated<<" offline="<<offline<<" ready="<<ready<<" frames="<<frames<<" maxError="<<maximum<<" rawCopies=10 hotNewDelete=0\n";
    }
    // A VST3 unit without a bank mapping must not silently receive Program in
    // the default bank. Keep the old source's held key alive on failure.
    {
        const auto path=std::filesystem::absolute(argv[3]);LivePluginProgramInput session({path,{},48000,0,{},512,0,true},makePlugin(path,48000,0,{}));session.prime(0);
        check(!session.supportsController(3,0) && session.controller(2,7,127,0) && session.noteOn(900,2,431,1,0),"Unsupported-bank setup failed");
        session.process(0);std::array<float,256> old{};check(session.render(old.data(),128),"Held source did not render before rejected Bank");for(unsigned i=128;i<old.size();++i)check(std::abs(old[i]-.11)<3e-7,"Held source calibration failed");
        check(session.controller(3,0,1,128) && session.program(3,0,129) && session.noteOn(901,3,567,1,129),"Unsupported bank request not retained");
        const auto deadline=std::chrono::steady_clock::now()+std::chrono::seconds(10);
        while(!session.status().failed){session.pump();session.process(129);check(std::chrono::steady_clock::now()<deadline,"Unsupported bank never reported failure");std::this_thread::yield();}
        session.process(129);session.pump();check(session.owns(900) && !session.owns(901) && session.selected(2),"Unsupported bank released an unrelated held key");
        check(session.render(old.data(),128),"Old source stopped after rejected bank");for(auto value:old)check(std::abs(value-.11)<3e-7,"Rejected bank changed the held source audio");
        check(session.noteOff(900,130),"Old key could not release after rejected bank");session.process(130);session.stopProcessing();
    }
    std::cout<<"PASS Bank input: CC7, pending CC0/32, Program capture boundary, post-Program pending Bank, old held sound, source preset, raw copies and unsupported mapping rejection\n";return 0;
}catch(const std::exception &e){std::cerr<<e.what()<<'\n';return 1;}}
