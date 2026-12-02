// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "plugins/PluginHost.h"
#include "plugins/RemoteInstrument.h"
#include "plugins/PluginWorker.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <iostream>
using namespace cw;
static void check(bool value,const char *message){if(!value)throw std::runtime_error(message);}
static std::string programContext;
static void near(float actual,double expected){if(!(std::abs(double(actual)-expected)<2e-7)){std::cerr<<"Program context: "<<programContext<<" actual="<<actual<<" expected="<<expected<<"\n";throw std::runtime_error("Program Change audio/channel/offset mismatch");}}
int main(int argc,char **argv){try{
    check(argc==4,"app clap vst3 required");const std::filesystem::path app=argv[1];
    for(unsigned c=0;c<16;++c)for(unsigned p=0;p<128;++p){MidiProgramMessage decoded{99,99};check(MidiProgramMessage::unpack(MidiProgramMessage{c,p}.packed(),decoded) && decoded.channel==c && decoded.program==p,"Program wire roundtrip failed");}
    for(auto bits:{128ull,4096ull,65536ull,UINT64_MAX}){MidiProgramMessage decoded{2,7};check(!MidiProgramMessage::unpack(bits,decoded) && decoded.channel==2 && decoded.program==7,"Invalid program packet mutated output");}
    MidiProgramCapabilities invalid;invalid.counts[0]=129;check(!invalid.valid(),"Invalid capability count accepted");
    for(unsigned kind=0;kind<2;++kind){
        const std::filesystem::path path=argv[2+kind];const unsigned count=kind?8:128,delay=kind?64:0;const std::string format=kind?"VST3":"CLAP";programContext=format+" local start";
        auto local=makePlugin(path,48000,0,{});const auto caps=local->midiProgramCapabilities();
        check(caps.valid(),"Invalid local program capabilities");
        for(unsigned c=0;c<16;++c){check(caps.counts[c]==count && caps.supports(c,0) && caps.supports(c,count-1) && !caps.supports(c,count),"Program capability ignored unit/list cardinality");}
        check(!caps.supports(16,0),"Invalid channel advertised");
        // State-safe project playback stays disabled until opaque preset state and
        // prior-note sound restoration are implemented, independent of SDK delivery.
        check(!local->supportsMidiProgramChange(),"Raw transport falsely advertised project chase support");
        std::array<float,512> audio{};std::array<unsigned,16> current{};
        auto expected=[&]{double v=0;for(unsigned c=0;c<16;++c)v+=double(current[c])/(count-1)*.001*(c+1);return v;};
        for(unsigned c=0;c<16;++c)for(unsigned program=0;program<count;++program){
            programContext=format+" local channel="+std::to_string(c)+" program="+std::to_string(program);const MidiProgramMessage m{c,program};check(local->sendMidiProgramBatch({&m,1}),"Local program delivery failed");current[c]=program;
            local->render(audio.data(),256);check(!local->takeProcessingError(),"Local program processing failed");
            for(unsigned f=delay;f<256;++f){near(audio[f*2],expected());near(audio[f*2+1],expected());}
        }
        programContext=format+" local state restore";const auto saved=capturePluginState(*local);auto reopened=makePlugin(path,48000,0,saved);reopened->render(audio.data(),256);
        for(unsigned f=delay;f<256;++f)near(audio[f*2],expected());
        check(reopened->midiProgramCapabilities()==caps,"Restored program metadata changed");
        for(bool isolated:{false,true}){programContext=format+(isolated?" isolated ":" native ")+"initial";
            auto receiver=isolated?makeRemotePlugin(app,path,48000,0):makePlugin(path,48000,0,{});receiver->setOfflineRender(true);
            check(receiver->midiProgramCapabilities()==caps && receiver->sendMidiProgramBatch({}),"Remote program metadata or empty batch failed");
            const std::array<MidiProgramMessage,2> bad{{{2,1},{11,count}}};
            check(!receiver->sendMidiProgramBatch(bad),"Bad program batch accepted");
            std::vector<MidiProgramMessage> oversized(maxMidiCCBatch+1,{2,1});check(!receiver->sendMidiProgramBatch(oversized),"Oversized program batch accepted");
            const auto settleBase=programContext;auto settle=[&](double value){programContext=settleBase+" settle="+std::to_string(value);for(unsigned b=0;b<(isolated?4:1);++b){receiver->render(audio.data(),256);check(!receiver->takeProcessingError(),"Program receiver failed after rejected batch");}for(unsigned f=128;f<256;++f)near(audio[f*2],value);};
            settle(0);current={};
            for(unsigned c=0;c<16;++c)for(unsigned program:{0u,count/2,count-1}){
                const MidiProgramMessage m{c,program};check(receiver->sendMidiProgramBatch({&m,1}),"Program channel/edge delivery failed");current[c]=program;settle(expected());
            }
            const MidiProgramMessage zero{0,0};check(receiver->sendMidiProgramBatch({&zero,1}),"Zero-valued Program Change packet rejected");current[0]=0;settle(expected());
            programContext=settleBase+" state restore";const auto state=capturePluginState(*receiver);auto restored=makePlugin(path,48000,0,state);restored->render(audio.data(),256);for(unsigned f=delay;f<256;++f)near(audio[f*2],expected());
            // Exact queue bound and rejection cannot consume the final available slot.
            if(!kind || isolated){
                std::vector<MidiProgramMessage> fill(maxMidiCCBatch-1,{2,1});check(receiver->sendMidiProgramBatch(fill),"Program queue fill failed");
                const std::array<MidiProgramMessage,2> pair{{{2,0},{11,0}}};check(!receiver->sendMidiProgramBatch(pair),"Program queue overflow accepted");
                const MidiProgramMessage final{11,0};check(receiver->sendMidiProgramBatch({&final,1}),"Rejected batch consumed final slot");current[2]=1;current[11]=0;settle(expected());
            }else{
                // The fixture exposes 176 parameters. VST3 reserves enough
                // queues for all of them, including both Program parameters.
                for(unsigned i=0;i<144;++i)check(receiver->setAutomationParameter(2000+i,.3),"VST3 automation queue setup failed");
                const std::array<MidiProgramMessage,2> pair{{{2,0},{11,0}}};
                check(receiver->sendMidiProgramBatch(pair),"VST3 Program batch rejected beside queued automation");
                current[2]=current[11]=0;
                settle(expected());
            }
        }
        programContext=format+" raw worker offsets";PluginWorkerAudioClient client(app,path);check(client.midiProgramCapabilities()==caps,"Worker program capabilities missing");
        auto wire=std::make_unique<worker::Wire>();wire->rate=48000;wire->frames=256;wire->eventCount=2;
        wire->events[0]={MidiProgramMessage{2,count-1}.packed(),12,73,0,0};
        wire->events[1]={MidiProgramMessage{11,count/2}.packed(),12,128,0,0};
        check(client.submit(*wire),"Offset program packet submit failed");std::uint32_t voices=0;
        for(;;){const auto result=client.wait(audio.data(),voices,10);if(result==PluginWorkerAudioClient::Result::Ready)break;check(result!=PluginWorkerAudioClient::Result::Failed,"Offset program packet failed");}
        for(unsigned f=0;f<256;++f){const int source=int(f)-int(delay);const double value=(source>=73?.003:0)+(source>=128?double(count/2)/(count-1)*.012:0);near(audio[f*2],value);near(audio[f*2+1],value);}
        programContext=format+" worker state recovery";PluginWorkerAudioClient recoveryClient(app,path);bool rejected=false;
        try{recoveryClient.loadProjectState("invalid plugin state");}catch(const std::exception &){rejected=true;}
        check(rejected && recoveryClient.midiProgramCapabilities()==MidiProgramCapabilities{},"Rejected state load kept stale Program Change capabilities");
        recoveryClient.loadProjectState(saved);check(recoveryClient.midiProgramCapabilities()==caps,"Valid state retry did not refresh Program Change capabilities");
        auto recoveryWire=std::make_unique<worker::Wire>();recoveryWire->frames=256;recoveryWire->eventCount=0;check(recoveryClient.submit(*recoveryWire),"Program state recovery submit failed");
        for(;;){const auto result=recoveryClient.wait(audio.data(),voices,10);if(result==PluginWorkerAudioClient::Result::Ready)break;check(result!=PluginWorkerAudioClient::Result::Failed,"Program state recovery failed");}
        for(unsigned f=delay;f<256;++f)near(audio[f*2],.136);
        for(unsigned malformed=0;malformed<2;++malformed){
            PluginWorkerAudioClient badClient(app,path);auto badWire=std::make_unique<worker::Wire>();badWire->frames=256;badWire->eventCount=2;
            badWire->events[0]={MidiProgramMessage{2,1}.packed(),12,0,0,0};
            badWire->events[1]={malformed?128ull:MidiProgramMessage{11,1}.packed(),12,128,0,malformed?0.:1.};
            check(badClient.submit(*badWire),"Malformed program preflight packet not submitted");
            for(;;){const auto result=badClient.wait(audio.data(),voices,10);if(result==PluginWorkerAudioClient::Result::Failed)break;check(result!=PluginWorkerAudioClient::Result::Ready,"Malformed Program Change reached audio processing");}
            check(badClient.midiProgramCapabilities()==MidiProgramCapabilities{},"Failed worker retained stale program capabilities");
        }
        std::cout<<"PASS "<<(kind?"VST3":"CLAP")<<" program SDK transport: all channels/programs, atomic batches, actual audio, native/isolated, state and offsets\n";
    }
    return 0;
}catch(const std::exception &e){std::cerr<<e.what()<<'\n';return 1;}}
