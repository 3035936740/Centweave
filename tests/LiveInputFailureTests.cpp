// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "core/MidiInputDispatch.h"
#include "core/Paths.h"
#include "engine/AudioEngine.h"
#include "plugins/LivePluginProgramInput.h"
#include "plugins/PluginHost.h"
#include "plugins/RemoteInstrument.h"
#include "../tools/RealtimeAllocationTrace.h"
#include <array>
#include <algorithm>
#include <chrono>
#include <cmath>
#include "plugins/PluginInputContinuation.h"
#include <iostream>
#include <stdexcept>
#include <thread>
using namespace cw;
static void check(bool value,const char *message){if(!value)throw std::runtime_error(message);}
int main(int argc,char **argv){try{
    check(argc==5,"Application, crash, hung and Program rejection CLAP required");
    for(unsigned kind=0;kind<2;++kind)for(bool offline:{false,true}){
        if(kind && offline)continue; // An unresponsive DSP tests realtime deadlines, not an offline wait timeout.
        const auto plugin=argv[2+kind];
        auto source=makeRemotePlugin(argv[1],plugin,48000,0);source->setOfflineRender(offline);
        const auto origin=capturePluginState(*source);
        LivePluginProgramInput input({plugin,argv[1],48000,0,origin,512,0,offline},std::move(source));input.prime(0);
        check(input.accepting() && !input.failed() && !input.status().failed,"Prepared input starts failed");
        check(input.noteOn(71,2,431,1,0),"Prepared input rejected the held-key fixture");
        bool renderFailed=false,silent=false;std::uint64_t frame=0;probe::Allocations trace;
        std::thread audio([&]{
            std::array<float,512> out{};
            for(unsigned n=0;n<100 && !renderFailed;++n){
                out.fill(1);
                probe::enter(&trace);input.process(frame);renderFailed=!input.render(out.data(),256);probe::leave();frame+=256;
                if(renderFailed)silent=std::all_of(out.begin(),out.end(),[](float v){return v==0;});
                if(!offline)std::this_thread::sleep_for(std::chrono::milliseconds(6));
            }
            input.stopProcessing();
        });audio.join();
        check(renderFailed && silent,"Worker crash did not return failure and silence");
        check(input.failed() && !input.accepting() && input.status().failed,"Receiver DSP failure did not close the live MIDI session");
        check(!input.noteOn(72,2,431,1,frame) && !input.controller(2,7,100,frame) && !input.controller(2,0,0,frame) && !input.program(2,1,frame),"Faulted session accepted new MIDI events");
        check(input.noteOff(71,frame) && !input.owns(71),"Faulted session blocked release of an existing key");
        check(!input.status().reason.empty(),"Receiver failure omitted its reason");
        const auto failure=input.status().processingFailure;
        check(failure && failure->receiverKey>1 && failure->isolated,"Receiver failure omitted its source/isolated diagnostics");
        if(!offline)check(failure->isolated->failureLatched,"Realtime receiver lost its pipeline failure snapshot");
        else check(!failure->isolated->failureLatched && failure->isolated->failure==0,"Offline failure fabricated a realtime pipeline deadline");
        check(input.status().reason.starts_with("Isolated plugin"),"Underlying receiver failure reason was replaced by a generic message");
        if(kind)check(failure->isolated->failure==4 && failure->isolated->failureQueued>0,"Hung receiver did not preserve its deadline failure");
        std::array<float,512> repeated{};check(!input.render(repeated.data(),256),"Faulted receiver resumed rendering");
        const auto retained=input.status().processingFailure;
        check(retained && retained->receiverKey==failure->receiverKey && retained->reason==failure->reason && retained->isolated->failureClock==failure->isolated->failureClock,"Repeated failure replaced the original receiver snapshot");
        check(!trace.allocations && !trace.deallocations,"Failure propagation allocated or destroyed host objects on audio");
        std::cout<<"LIVE_FAILURE kind="<<kind<<" offline="<<offline<<" renderFailed=1 sessionFailed=1 ingressClosed=1 silence=1 hotNewDelete=0 receiver="<<failure->receiverKey<<" pipelineFailure="<<failure->isolated->failure<<" failureClock="<<failure->isolated->failureClock<<" failureDue="<<failure->isolated->failureDue<<" queued="<<failure->isolated->failureQueued<<" reason="<<input.status().reason<<'\n';
    }
    for(bool isolated:{false,true})for(unsigned pedal:{64u,66u}){
        const auto plugin=std::filesystem::absolute(argv[4]);
        const auto worker=isolated?std::filesystem::absolute(argv[1]):std::filesystem::path{};
        auto source=isolated?makeRemotePlugin(worker,plugin,48000,0):makePlugin(plugin,48000,0,{});
        source->setOfflineRender(true);
        LivePluginProgramInput input({plugin,worker,48000,0,{},512,0,true},std::move(source));
        input.prime(0);
        std::uint64_t frame=0;
        std::array<float,512> out{};
        const auto feed=[&](unsigned blocks){
            while(blocks--){input.process(frame);check(input.render(out.data(),256),"Healthy receiver stopped rendering");frame+=256;}
        };
        check(input.controller(2,7,127,frame) && input.noteOn(80,2,431,1,frame),"Old receiver setup failed");
        feed(1);
        check(input.controller(2,pedal,127,frame),"Pedal down rejected");
        feed(1);
        check(input.program(2,126,frame) && input.noteOn(81,2,567,1,frame),"Candidate setup failed");
        const auto deadline=std::chrono::steady_clock::now()+std::chrono::seconds(10);
        while(!input.failed()){
            input.pump();feed(1);
            check(std::chrono::steady_clock::now()<deadline,"Program candidate was not rejected");
        }
        feed(1);input.pump();
        check(input.owns(80) && !input.owns(81) && !input.accepting() && !input.status().processingFailure,
            "Candidate failure affected the healthy receiver or admitted new input");
        check(!input.noteOn(82,2,440,1,frame) && !input.controller(2,pedal,127,frame),
            "Faulted session accepted new performance");
        check(input.noteOff(80,frame),"Healthy old key could not release");
        feed(5);
        check(std::any_of(out.begin(),out.end(),[](float value){return std::abs(value)>.001f;}),
            "Old receiver did not sustain its released note");
        check(input.controller(2,pedal,0,frame),"Pedal-up was blocked after candidate failure");
        feed(6);
        check(std::all_of(out.begin(),out.end(),[](float value){return std::abs(value)<1e-7f;}),
            "Healthy old receiver stayed audible after pedal-up");
        const auto snapshot=input.captureContinuation();
        check(snapshot.failed && std::holds_alternative<MidiProgramMessage>(snapshot.controls.back()),
            "Recovery release rewrote the failed candidate journal");
        input.stopProcessing();
        std::cout<<"LIVE_PREPARATION_FAILURE isolated="<<isolated<<" pedal="<<pedal<<" oldReceiverReleased=1\n";
    }
    for(bool isolated:{false,true}){
        const auto plugin=std::filesystem::absolute(argv[4]);
        const auto worker=isolated?std::filesystem::absolute(argv[1]):std::filesystem::path{};
        auto make=[&]{auto source=isolated?makeRemotePlugin(worker,plugin,48000,0):makePlugin(plugin,48000,0,{});source->setOfflineRender(true);return source;};
        LivePluginProgramInput input({plugin,worker,48000,0,{},512,0,true},make());
        PluginInputContinuation initial;initial.deviceSession=42;input.prime(initial,0);
        std::uint64_t frame=0;
        std::array<float,512> out{};
        auto feed=[&](unsigned blocks){while(blocks--){input.process(frame);check(input.render(out.data(),256),"Over-budget candidate interrupted rendering");frame+=256;}};
        auto wait=[&]{const auto deadline=std::chrono::steady_clock::now()+std::chrono::seconds(10);
            do{input.pump();feed(1);check(input.accepting() && std::chrono::steady_clock::now()<deadline,"Recoverable Program did not settle");}while(input.status().preparing);};
        check(input.controller(2,7,127,frame,1) && input.program(2,125,frame,2) && input.noteOn(91,2,567,1,frame),"Latency rejection fixture setup failed");
        feed(4);wait();
        check(!input.status().reason.empty() && input.selected(2) && input.owns(91),"Rejected key lost its routing guard");
        probe::Allocations releaseAllocations;
        probe::enter(&releaseAllocations);
        const bool expression=input.expression(91,0,550,frame) && input.expression(91,1,.5,frame) && input.expression(91,2,.6,frame);
        const bool physical=input.physicalRelease(91,frame) && input.owns(91);
        const bool released=input.noteOff(91,frame) && !input.owns(91);
        probe::leave();
        check(expression && physical && released && !releaseAllocations.allocations && !releaseAllocations.deallocations,
              "Rejected key expression or release escaped its bounded routing guard");
        feed(5);
        check(std::all_of(out.begin(),out.end(),[](float sample){return sample==0;}),"Rejected key became audible");
        check(input.noteOn(91,2,431,1,frame),"Restored receiver rejected reuse of the released identity");
        feed(5);
        check(std::any_of(out.begin(),out.end(),[](float sample){return std::abs(sample)>.001f;}),"Restored receiver was silent");
        check(input.noteOff(91,frame) && input.program(2,7,frame,3) && input.program(2,125,frame,4),
              "Valid Program and its queued successor were rejected on ingress");
        check(input.captureContinuation().failed,"Unresolved Program became a reusable baseline");
        wait();feed(5);
        check(input.noteOn(93,2,431,1,frame),"Newest admitted receiver did not resume input");
        feed(5);
        const auto peak=std::abs(*std::max_element(out.begin(),out.end(),[](float a,float b){return std::abs(a)<std::abs(b);}));
        check(std::abs(peak-.02f*(1+14.f/127))<.0002f,"Rollback restored an older receiver instead of the newest admitted Program");
        const auto snapshot=input.captureContinuation();
        check(snapshot.controls.size()==2 && snapshot.rejectedDeviceControls.size()==2 &&
              snapshot.rejectedDeviceControls[0].inputOrder==2 && snapshot.rejectedDeviceControls[1].inputOrder==4 &&
              std::get<MidiProgramMessage>(snapshot.controls.back()).program==7,
              "Rejected Program was replayed or its raw receipt was lost");
        (void)planPluginInputContinuation(snapshot);
        input.stopProcessing();
        std::cout<<"LIVE_LATENCY_ROLLBACK isolated="<<isolated<<" laterProgram=1 receiptRetained=1\n";
    }
    for(bool isolated:{false,true}){
        const auto plugin=std::filesystem::absolute(argv[4]);
        const auto worker=isolated?std::filesystem::absolute(argv[1]):std::filesystem::path{};
        auto document=demoDocument();
        document.patterns[0].notes.clear();document.automation.clear();document.masterGain=1;
        document.channels[0].kind="clap";document.channels[0].asset=pathToUtf8(plugin);document.channels[0].mixer=0;
        auto engine=std::make_unique<AudioEngine>();auto reference=std::make_unique<AudioEngine>();
        MidiInputDispatch driver,referenceDriver;
        std::array<double,128> keys{};keys[69]=431;
        const auto setup=[&](AudioEngine &target,MidiInputDispatch &port){
            target.prepare(document,plugin.parent_path(),48000,true,worker);
            target.setAuditionOnly(true);
            PluginInputContinuation initial;initial.deviceSession=42;
            target.primePluginInputContinuation(0,initial);
            target.configureMidiInput(0,keys,MidiPerformance{},0);
            port.setSink([](void *context,const MidiStampedMessage &message) noexcept {
                return static_cast<AudioEngine *>(context)->enqueueMidiInput(message);
            },&target,1);
        };
        setup(*engine,driver);setup(*reference,referenceDriver);
        std::uint64_t frame=0;
        const auto stamp=[&]{return 100000000000ull+std::uint64_t(std::llround(double(frame)*1e9/48000));};
        const auto send=[&](unsigned status,unsigned data,unsigned value=0,bool both=true){
            const auto packet=status|(data<<8)|(value<<16);
            check(driver.deliver({packet,0,stamp()}),"Driver rejected test input");
            if(both)check(referenceDriver.deliver({packet,0,stamp()}),"Reference driver rejected test input");
        };
        float peak=0,maximumError=0;probe::Allocations trace;
        const auto feed=[&](unsigned blocks,bool pump){
            while(blocks--){
                std::array<float,512> actual{},expected{};
                if(pump){engine->mainThreadTick();reference->mainThreadTick();}
                probe::enter(&trace);
                engine->processInputAt(nullptr,0,actual.data(),256,stamp());
                probe::leave();
                reference->processInputAt(nullptr,0,expected.data(),256,stamp());
                check(!engine->takeMidiInputFailure() && !engine->takePluginProcessingError(),"Engine reported a fault during safe rollback");
                peak=0;
                for(unsigned i=0;i<actual.size();++i){
                    peak=std::max(peak,std::abs(actual[i]));
                    maximumError=std::max(maximumError,std::abs(actual[i]-expected[i]));
                }
                frame+=256;
            }
        };
        send(0xb2,7,127);send(0xb3,7,127);send(0x93,69,100);feed(5,true);
        check(peak>.005f,"Healthy same-key reference was not audible");
        send(0xc2,125,0,false);send(0x92,69,127,false);feed(4,false);
        const auto deadline=std::chrono::steady_clock::now()+std::chrono::seconds(10);
        for(;;){
            feed(1,true);const auto status=engine->liveProgramInputStatus();
            check(status && !status->failed && std::chrono::steady_clock::now()<deadline,"Driver Program never recovered");
            if(!status->reason.empty() && !status->preparing)break;
        }
        send(0xe2,0,72,false);send(0xa2,69,95,false);send(0x82,69,0,false);feed(5,true);
        check(peak>.005f,"Rejected same-key release silenced a healthy channel");
        send(0xe2,0,64);send(0x83,69);feed(5,true);
        check(peak==0,"Healthy key remained stuck after its own release");
        send(0x92,69,127);feed(5,true);check(peak>.01f,"Recovered source failed to play the next key");
        send(0x82,69);feed(5,true);
        check(peak==0 && maximumError<1e-7f && !trace.allocations && !trace.deallocations,
              "Driver rollback changed unrelated PCM, lost release, or allocated in the audio callback");
        unsigned raw=0,programs=0;while(const auto message=driver.pop()){
            ++raw;if((message->packed&0xffffu)==(0xc2u|(125u<<8)))++programs;
        }
        check(raw==12 && programs==1 && !driver.takeFailure(),"Driver recording queue lost rejected input");
        const auto continuation=engine->capturePluginInputContinuation(0);
        check(continuation.rejectedDeviceControls.size()==1 && continuation.rejectedDeviceControls[0].inputOrder==4,
              "Engine did not preserve the rejected raw Program receipt");
        driver.setSink(nullptr,nullptr);referenceDriver.setSink(nullptr,nullptr);
        engine->stopProcessing();reference->stopProcessing();
        std::cout<<"ENGINE_LATENCY_ROLLBACK isolated="<<isolated<<" maxError="<<maximumError<<" raw="<<raw<<" hotNewDelete=0\n";
    }
    std::cout<<"PASS live MIDI receiver failure propagation\n";return 0;
}catch(const std::exception &e){std::cerr<<e.what()<<'\n';return 1;}}
