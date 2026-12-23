// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "plugins/PluginHost.h"
#include "plugins/RemoteInstrument.h"
#include "plugins/PluginWorker.h"
#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <iostream>
#include <thread>
using namespace cw;
void check(bool value,const char *message){if(!value)throw std::runtime_error(message);}
void near(float actual,double expected){check(std::abs(double(actual)-expected)<1e-7,"CC output/channel/offset mismatch");}
int main(int argc,char **argv){try{
    check(argc==4 || (argc==5 && std::string_view(argv[4])=="--hidden"),"Usage: test app clap vst3 [--hidden]");
    if(argc==5){
        for(unsigned kind=0;kind<2;++kind)for(bool isolated:{false,true}){
            const auto create=[&](const std::string &state){
                return isolated?makeRemotePlugin(argv[1],argv[2+kind],48000,0,state):makePlugin(argv[2+kind],48000,0,state);
            };
            auto instrument=create({});
            const auto parameters=instrument->parameters();
            check(!parameters.empty() && parameters.front().hidden,"SDK hidden parameter flag was lost");
            check(std::count_if(parameters.begin(),parameters.end(),[](const auto &p){return p.hidden;})==1,
                  "Visibility metadata changed other parameters");
            const auto snapshot=capturePluginState(*instrument);
            auto restored=create(snapshot);
            const auto after=restored->parameters();
            check(after.size()==parameters.size() && after.front().hidden &&
                  capturePluginState(*restored)==snapshot,"Hidden parameter state/visibility did not roundtrip");
        }
        std::cout<<"PASS hidden SDK parameters: CLAP/VST3 local/isolated metadata and complete state roundtrip\n";
        return 0;
    }
    for(unsigned c=0;c<16;++c)for(unsigned cc=0;cc<128;++cc)for(unsigned v:{0u,64u,127u}){
        MidiCCMessage message{c,cc,v},decoded{99,99,99};check(MidiCCMessage::unpack(message.packed(),decoded) && decoded.channel==c && decoded.controller==cc && decoded.value==v,"CC wire roundtrip failed");
    }
    for(auto bits:{0x1000000ull,0x100000ull,0x80ull,0x8000ull}){MidiCCMessage out{2,7,64};check(!MidiCCMessage::unpack(bits,out) && out.channel==2 && out.controller==7 && out.value==64,"Invalid CC mutated decode result");}
    const std::filesystem::path app=argv[1];
    for(int kind=0;kind<2;++kind){const std::filesystem::path path=argv[2+kind];const unsigned delay=kind?64:0;
        auto local=makePlugin(path,48000,0,{});const auto caps=local->midiCCCapabilities();
        for(unsigned c=0;c<16;++c){check(caps.supports(c,7),"Receiver omitted channel-specific volume");check(caps.supports(c,1)==!bool(kind),"Receiver advertised an unmapped VST3 controller or rejected CLAP MIDI");}
        check(!caps.supports(16,7) && !caps.supports(0,128),"Invalid CC capability accepted");
        check(!local->sendMidiCC({16,7,64}) && !local->sendMidiCC({2,7,128}),"Invalid SDK CC accepted");
        check(local->sendMidiCC({2,7,64}) && local->sendMidiCC({11,7,32}),"Local CC dispatch failed");
        std::array<float,512> audio{};local->render(audio.data(),256);check(!local->takeProcessingError(),"Local plugin CC process failed");
        const auto value=64./127*.1+32./127*.2;
        for(unsigned f=0;f<256;++f){near(audio[f*2],f<delay?0:value);near(audio[f*2+1],audio[f*2]);}
        const auto state=capturePluginState(*local);auto restored=makePlugin(path,48000,0,state);restored->render(audio.data(),256);
        for(unsigned f=delay;f<256;++f)near(audio[f*2],value);
        check(restored->midiCCCapabilities()==caps,"Restoring plugin state lost CC mappings");
        auto remote=makeRemotePlugin(app,path,48000,0);check(remote->midiCCCapabilities()==caps,"Isolated CC capability mismatch");remote->setOfflineRender(true);
        check(!remote->sendMidiCC({11,128,10}) && remote->sendMidiCC({2,7,64}) && remote->sendMidiCC({11,7,32}),"Remote CC enqueue failed");
        for(unsigned block=0;block<4;++block){remote->render(audio.data(),256);check(!remote->takeProcessingError(),"Remote CC processing failed");for(unsigned f=0;f<256;++f)near(audio[f*2],block*256+f<512+delay?0:value);}
        const auto remoteState=capturePluginState(*remote);auto fromRemote=makePlugin(path,48000,0,remoteState);fromRemote->render(audio.data(),256);for(unsigned f=delay;f<256;++f)near(audio[f*2],value);
        // A bad later byte or insufficient room must not enqueue the good prefix.
        for(bool isolated:{false,true}){
#ifdef _WIN32
            // Expose enough inert parameters to saturate the current SDK
            // queue limit without changing any MIDI gain/control parameter.
            struct QueueCapacityFixture {
                bool enabled;
                ~QueueCapacityFixture(){if(enabled)_putenv_s("CENTWEAVE_TEST_VST3_CC_CAPACITY","");}
            } capacityFixture{kind && !isolated};
            if(capacityFixture.enabled)check(_putenv_s("CENTWEAVE_TEST_VST3_CC_CAPACITY","1")==0,
                                            "Could not enable VST3 capacity fixture");
#endif
            auto instrument=isolated?makeRemotePlugin(app,path,48000,0):makePlugin(path,48000,0,{});instrument->setOfflineRender(true);
            check(instrument->sendMidiCCBatch({}),"Empty CC batch rejected");
            const std::array<MidiCCMessage,2> bad{{{2,7,127},{11,128,64}}};
            check(!instrument->sendMidiCCBatch(bad),"Invalid CC batch accepted");
            std::vector<MidiCCMessage> oversized(maxMidiCCBatch+1,{2,7,127});
            check(!instrument->sendMidiCCBatch(oversized),"Oversized CC batch accepted");
            for(unsigned block=0;block<4;++block){instrument->render(audio.data(),256);check(!instrument->takeProcessingError(),"Rejected CC batch poisoned the plugin");}
            for(unsigned f=128;f<256;++f)near(audio[f*2],0);
            const std::array<MidiCCMessage,2> pair{{{2,7,127},{11,7,127}}};
            if(!kind || isolated){
                std::vector<MidiCCMessage> fill(maxMidiCCBatch-1,{2,7,64});
                check(instrument->sendMidiCCBatch(fill),"CC batch below queue limit rejected");
                check(!instrument->sendMidiCCBatch(pair),"CC queue capacity batch not rejected atomically");
                check(instrument->sendMidiCC({11,7,32}),"Rejected CC batch consumed remaining capacity");
                for(unsigned block=0;block<4;++block){instrument->render(audio.data(),256);check(!instrument->takeProcessingError(),"Full CC queue caused processing failure");}
                for(unsigned f=128;f<256;++f)near(audio[f*2],value);
            }else{
                for(unsigned i=0;i<511;++i)check(instrument->setAutomationParameter(3016+i,.3),"VST3 parameter capacity fixture setup failed");
                check(!instrument->sendMidiCCBatch(pair),"VST3 batch partially consumed parameter slots");
                check(instrument->sendMidiCC({11,7,32}),"VST3 batch rejection changed queue capacity");
                instrument->render(audio.data(),256);check(!instrument->takeProcessingError(),"VST3 capacity handling failed");
                for(unsigned f=delay;f<256;++f)near(audio[f*2],32./127*.2);
            }
            // The queue remains usable after rejection; repeat at the exact bound.
            std::vector<MidiCCMessage> full(maxMidiCCBatch,{2,7,16});
            check(instrument->sendMidiCCBatch(full),"Exact CC batch bound rejected");
            for(unsigned block=0;block<4;++block){instrument->render(audio.data(),256);check(!instrument->takeProcessingError(),"Exact CC batch process failed");}
            for(unsigned f=128;f<256;++f)near(audio[f*2],16./127*.1+32./127*.2);
        }
        // Same key on two source channels, with channel-specific CC gain.
        for(bool isolated:{false,true}){
            auto instrument=isolated?makeRemotePlugin(app,path,48000,0):makePlugin(path,48000,0,{});
            instrument->setOfflineRender(true);
            check(instrument->sendMidiCC({2,7,127}) && instrument->sendMidiCC({11,7,64}),"Channel binding CC rejected");
            check(!instrument->noteOnMidiChannel(1,440,1,16),"Invalid note channel accepted");
            check(instrument->noteOnMidiChannel(1,440,1,2) && instrument->noteOnMidiChannel(2,440,1,11),"Same-key source channels rejected");
            check(!instrument->noteOnMidiChannel(1,440,1,11),"Duplicate note ID accepted");
            auto settle=[&](double expected){for(unsigned b=0;b<4;++b){instrument->render(audio.data(),256);check(!instrument->takeProcessingError(),"Channel-bound note processing failed");}for(unsigned f=128;f<256;++f)near(audio[f*2],expected);};
            const double base=.1+64./127*.2;
            settle(base+.01+64./127*.02);
            if(!kind){instrument->setPitch(2,442);check(instrument->setPressure(2,.5) && instrument->setBrightness(2,.3),"Channel expression rejected");settle(base+.01+64./127*.02);}
            instrument->noteOff(1);settle(base+64./127*.02);
            check(instrument->sendMidiCC({11,7,0}),"Channel CC mute rejected");settle(.1);
            instrument->noteOff(2);settle(.1);
        }
        // Raw packets exercise offsets without depending on GUI callback timing.
        PluginWorkerAudioClient client(app,path);check(client.midiCCCapabilities()==caps,"Worker CC capability missing");auto wire=std::make_unique<worker::Wire>();wire->rate=48000;wire->frames=256;wire->eventCount=2;
        // Each worker CC event carries the remaining size of its batch.
        wire->events[0]={MidiCCMessage{2,7,64}.packed(),9,73,0,0,1};
        wire->events[1]={MidiCCMessage{11,7,32}.packed(),9,128,0,0,1};
        check(client.submit(*wire),"CC offset packet submit failed");std::uint32_t voices=0;
        for(;;){const auto result=client.wait(audio.data(),voices,10);if(result==PluginWorkerAudioClient::Result::Ready)break;check(result!=PluginWorkerAudioClient::Result::Failed,"Worker CC offset packet failed");}
        for(unsigned f=0;f<256;++f){const auto source=int(f)-int(delay);const double expected=(source>=73?64./127*.1:0)+(source>=128?32./127*.2:0);near(audio[2*f],expected);}
        wire->eventCount=2;wire->events[0]={1,10,31,440,1,2};wire->events[1]={2,10,97,440,1,11};
        check(client.submit(*wire),"Channel note offset submit failed");
        for(;;){const auto result=client.wait(audio.data(),voices,10);if(result==PluginWorkerAudioClient::Result::Ready)break;check(result!=PluginWorkerAudioClient::Result::Failed,"Channel note packet failed");}
        check(voices==2,"Worker lost channel-bound voices");
        for(unsigned f=0;f<256;++f){const int source=int(f)-int(delay);near(audio[2*f],value+(source>=31?64./127*.01:0)+(source>=97?32./127*.02:0));}
        wire->events[0]={1,2,17,0,0};wire->events[1]={2,2,123,0,0};check(client.submit(*wire),"Channel note off offset submit failed");
        for(;;){const auto result=client.wait(audio.data(),voices,10);if(result==PluginWorkerAudioClient::Result::Ready)break;check(result!=PluginWorkerAudioClient::Result::Failed,"Channel note off packet failed");}
        check(voices==0,"Worker left channel-bound notes held");
        for(unsigned f=0;f<256;++f){const int source=int(f)-int(delay);near(audio[2*f],value+(source<17?64./127*.01:0)+(source<123?32./127*.02:0));}
        // Grouping adjacent CCs must not reorder a Note On or lose the original
        // index used to acknowledge a following GUI parameter (event type 8).
        wire->eventCount=0;
        auto push=[&](worker::NoteEvent event){wire->events[wire->eventCount++]=event;};
        push({MidiCCMessage{2,7,32}.packed(),9,0,0,0,2});push({MidiCCMessage{11,7,16}.packed(),9,0,0,0,1});
        push({3,10,0,440,1,11});
        if(kind)push({1002,8,0,.5,0,17});
        push({MidiCCMessage{11,7,64}.packed(),9,0,0,0,1});push({3,2,64,0,0});
        check(client.submit(*wire),"Mixed CC/note/GUI batch submit failed");
        for(;;){const auto result=client.wait(audio.data(),voices,10);if(result==PluginWorkerAudioClient::Result::Ready)break;check(result!=PluginWorkerAudioClient::Result::Failed,"Mixed CC/note/GUI packet failed");}
        const double mixed=(kind?.5:32./127)*.1+64./127*.2;
        for(unsigned f=0;f<256;++f){const int source=int(f)-int(delay);near(audio[2*f],source<0?value:mixed+(source<64?64./127*.02:0));}
        if(kind){const auto parameters=client.parameterSnapshot();const auto found=std::find_if(parameters.begin(),parameters.end(),[](const auto &p){return p.id==1002;});check(found!=parameters.end() && found->value==.5,"CC grouping lost the following GUI parameter acknowledgement");}
        if(kind){
            client.refreshMidiParameterMap();const auto map=client.midiParameterMap();check(map && (*map)[2][7].id==1002 && (*map)[2][7].value==.5,"Worker mapped metadata did not refresh exact parameters");
            wire->eventCount=3;wire->events[0]={1002,11,17,1./3,0};wire->events[1]={1002,8,64,.25,0,18};wire->events[2]={1011,11,133,2./3,0};
            check(client.submit(*wire),"Normalized mapped offset packet rejected");
            for(;;){const auto result=client.wait(audio.data(),voices,10);if(result==PluginWorkerAudioClient::Result::Ready)break;check(result!=PluginWorkerAudioClient::Result::Failed,"Normalized mapped packet failed");}
            for(unsigned f=0;f<256;++f){const int source=int(f)-int(delay);const double gain2=source<17?.5:source<64?1./3:.25;const double gain11=source<133?64./127:2./3;near(audio[2*f],gain2*.1+gain11*.2);}
            const auto values=client.parameterSnapshot();const auto found=std::find_if(values.begin(),values.end(),[](const auto &p){return p.id==1002;});check(found!=values.end() && found->value==.25,"Normalized mapped events lost adjacent GUI acknowledgement");
        }else check(!client.midiParameterMap(),"CLAP claimed unsupported mapped parameter state");
        PluginWorkerAudioClient invalidNormalized(app,path);wire->eventCount=2;wire->events[0]={1002,11,0,1./3,0};wire->events[1]={UINT32_MAX,11,73,.2,0};check(invalidNormalized.submit(*wire),"Invalid normalized test submit failed");
        bool normalizedRejected=false;for(;;){const auto result=invalidNormalized.wait(audio.data(),voices,10);if(result==PluginWorkerAudioClient::Result::Failed){normalizedRejected=true;break;}if(result==PluginWorkerAudioClient::Result::Ready)break;}check(normalizedRejected,"Worker accepted unsupported or invalid normalized mapping");
        // Validation precedes execution of every event; malformed later bytes
        // must not be interpreted as a note, automation or a truncated CC.
        wire->eventCount=1;wire->events[0]={0x1000000,9,0,0,0,1};check(client.submit(*wire),"Malformed test packet submit failed");
        bool rejected=false;for(;;){const auto result=client.wait(audio.data(),voices,10);if(result==PluginWorkerAudioClient::Result::Failed){rejected=true;break;}if(result==PluginWorkerAudioClient::Result::Ready)break;}
        check(rejected,"Worker accepted invalid CC bytes");
        // Source 16 is the dedicated fixed-pitch path on the wire. Verify
        // its full note lifetime, then reject the first unassigned source.
        static_assert(worker::fixedPitchSource==16);
        PluginWorkerAudioClient invalidChannel(app,path);
        const auto fixedPacket=[&](worker::NoteEvent event,unsigned expected){
            wire->eventCount=1;wire->events[0]=event;
            check(invalidChannel.submit(*wire),"Fixed-pitch packet submit failed");
            for(;;){
                const auto result=invalidChannel.wait(audio.data(),voices,10);
                if(result==PluginWorkerAudioClient::Result::Ready)break;
                check(result!=PluginWorkerAudioClient::Result::Failed,"Worker rejected fixed-pitch source");
            }
            check(voices==expected,"Worker lost or stuck a fixed-pitch note");
        };
        fixedPacket({3,10,0,440,1,worker::fixedPitchSource},1);
        fixedPacket({3,2,0,0,0},0);
        wire->eventCount=1;wire->events[0]={4,10,0,440,1,worker::fixedPitchSource+1};
        check(invalidChannel.submit(*wire),"Invalid channel test submit failed");
        rejected=false;for(;;){const auto result=invalidChannel.wait(audio.data(),voices,10);if(result==PluginWorkerAudioClient::Result::Failed){rejected=true;break;}if(result==PluginWorkerAudioClient::Result::Ready)break;}
        check(rejected,"Worker accepted invalid note channel");
        std::cout<<"PASS "<<(kind?"VST3 MIDI Mapping":"CLAP native+MIDI port")<<": channel 2/11 actual output, state/native/isolated, offset 73/128 and malformed bytes\n";
    }
    return 0;
}catch(const std::exception &e){std::cerr<<e.what()<<'\n';return 1;}}
