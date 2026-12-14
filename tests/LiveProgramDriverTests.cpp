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
        auto seed=makePlugin(path,48000,0,{});check(seed->sendMidiCC({2,7,127}),"Seed CC refused");
        std::thread prepare([&]{std::array<float,2> out{};seed->render(out.data(),1);seed->stopProcessing();});prepare.join();
        auto d=demoDocument();d.patterns[0].notes.clear();d.patterns[0].midiControls.clear();d.automation.clear();d.masterGain=1;d.mixer.assign(2,MixerStrip{});
        d.channels[0].kind=kind?"vst3":"clap";d.channels[0].asset=pathToUtf8(path);d.channels[0].pluginState=capturePluginState(*seed);d.channels[0].mixer=0;
        AudioEngine engine;engine.prepare(d,path.parent_path(),48000,offline,isolated?std::filesystem::path(argv[1]):std::filesystem::path{});engine.setAuditionOnly(true);
        std::array<double,128> keys{};keys[69]=431;keys[72]=567;engine.configureMidiInput(0,keys,MidiPerformance{},0);
        AudioEngine baseline;baseline.prepare(d,path.parent_path(),48000,offline,isolated?std::filesystem::path(argv[1]):std::filesystem::path{});baseline.setAuditionOnly(true);baseline.configureMidiInput(0,keys,MidiPerformance{},0);
        const auto prepared=preparePluginProgramPreset(path,48000,0,d.channels[0].pluginState,{2,kind?7u:127u},isolated?std::filesystem::path(argv[1]):std::filesystem::path{});
        auto preset=isolated?makeRemotePlugin(argv[1],path,48000,0,prepared.state):makePlugin(path,48000,0,prepared.state);preset->setOfflineRender(offline);
        check(engine.supportsLiveProgramInput(0),"Default driver did not attach Program session");
        MidiInputDispatch driver;driver.setSink([](void *p,const MidiStampedMessage &m)noexcept{return static_cast<AudioEngine*>(p)->enqueueMidiInput(m);},&engine,17);
        check(driver.deliver({packet(146,69,127),0,ns(0)}) && driver.deliver({packet(194,kind?7:127),0,ns(256)}) && driver.deliver({packet(146,72,127),0,ns(256)}) && driver.deliver({packet(130,72),0,ns(266)}),"Driver enqueue failed");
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
        std::vector<float> oracle(frames.load()*2);check(baseline.previewNote(99,0,431,1,true,2),"Reference original key failed");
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
                if(newAt>=0 && newAt<74)expected+=.06*(newAt<10?1:(74-newAt)/64.)*std::sin(2*std::numbers::pi*567*newAt/48000.);}
            for(unsigned c=0;c<2;++c){if(!kind)check(std::abs(oracle[frame*2+c]-expected*Note::velocityPlaybackGain)<4e-6,"Independent CLAP oracle disagrees with waveform formula");const double error=std::abs(captured[frame*2+c]-oracle[frame*2+c]);maximum=std::max(maximum,error);if(error>4e-6){std::cerr<<"kind="<<kind<<" isolated="<<isolated<<" frame="<<frame<<" ready="<<ready<<" latency="<<latency<<" actual="<<captured[frame*2+c]<<" expected="<<oracle[frame*2+c]<<'\n';throw std::runtime_error("Default Program driver audio mismatch");}}
        }
        check(engine.liveProgramInputStatus()->delayFrames==0,"Default driver did not catch up between phrases");
        unsigned copies=0;while(driver.pop())++copies;check(copies==4,"Program input lost raw recording copies");
        auto saved=d;engine.captureStates(saved);check(saved==d,"Live Program mutated editable project state");
        std::cout<<"LIVE_PROGRAM_DRIVER kind="<<kind<<" isolated="<<isolated<<" offline="<<offline<<" ready="<<ready<<" frames="<<frames<<" maxError="<<maximum<<" rawCopies=4 hotNewDelete=0\n";
    }return 0;
}catch(const std::exception &e){std::cerr<<e.what()<<'\n';return 1;}}
