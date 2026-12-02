// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "plugins/PluginProgramPreset.h"
#include "plugins/PluginHost.h"
#include "plugins/RemoteInstrument.h"
#include "../tools/RealtimeAllocationTrace.h"
#include <array>
#include <chrono>
#include <iostream>
#include <thread>
using namespace cw;
static void check(bool value,const char *message){if(!value)throw std::runtime_error(message);}
int main(int argc,char **argv){try{
    check(argc==3,"Application and silent-bank-list VST3 fixture required");
    const auto path=std::filesystem::absolute(argv[2]);
    unsigned cases=0;
    for(bool isolated:{false,true})for(bool preserve:{false,true})for(unsigned scene=0;scene<6;++scene){
        const auto worker=isolated?std::filesystem::absolute(argv[1]):std::filesystem::path{};
        std::vector<PluginPresetControl> history{MidiCCMessage{2,7,51},MidiCCMessage{2,0,1}};
        if(scene!=5)history.emplace_back(MidiProgramMessage{2,scene==2 || scene==4?4u:3u});
        if(scene==4)history.emplace_back(MidiProgramMessage{2,3});
        if(scene==1 || scene==3){history.emplace_back(MidiCCMessage{2,32,1});history.emplace_back(MidiProgramMessage{2,7});}
        if(scene==3){history.emplace_back(MidiCCMessage{2,0,0});history.emplace_back(MidiCCMessage{2,32,0});history.emplace_back(MidiProgramMessage{2,0});}
        PluginPresetPreparationJob job(path,48000,0,{},history,73,worker,512,{},scene==4?PluginPresetPreparationJob::UnavailablePolicy::Skip:PluginPresetPreparationJob::UnavailablePolicy::Fail,
            preserve?PluginPresetPreparationJob::ReceiverMode::PreserveControls:PluginPresetPreparationJob::ReceiverMode::ReloadPreset);
        const auto deadline=std::chrono::steady_clock::now()+std::chrono::seconds(20);
        std::optional<PreparedPluginPresetReceiver> receiver;
        for(;;){
            job.pump();const auto state=job.status();
            if(state.phase==PluginPresetPreparationJob::Phase::Failed){check(scene==2 && state.error.find("unavailable")!=std::string::npos,"Bank metadata preparation failed unexpectedly");break;}
            if(state.phase==PluginPresetPreparationJob::Phase::Ready){check(scene!=2,"Out-of-bank Program accepted with obsolete list");receiver=job.takeReceiver(73);break;}
            check(std::chrono::steady_clock::now()<deadline,"Bank metadata preparation timed out");std::this_thread::yield();
        }
        if(receiver){
            auto &source=*receiver->instrument;source.setOfflineRender(true);
            check(source.midiProgramCapabilities().counts[2]==(scene==0 || scene>=4?4u:8u),"Bank list did not follow MSB/LSB selection");
            if(scene==4)check(job.acceptedHistory()==std::vector<std::uint8_t>({1,1,0,1}),"Skip policy used the obsolete Bank list or lost the following valid Program");
            const double selectedBank=scene==0 || scene==4?128:scene==1?129:0;
            const double normalized=scene==3 || scene==5?0:1;
            const double expected=.1*51/127.+selectedBank*.0001+normalized*.003;
            probe::Allocations trace;std::exception_ptr failure;double maximum=0;
            std::thread audio([&]{try{
                std::array<float,512> data{};
                for(unsigned at=0;at<4096;at+=256){probe::enter(&trace);source.render(data.data(),256);probe::leave();if(at>=2048)for(float v:data)maximum=std::max(maximum,std::abs(double(v)-expected));}
                source.stopProcessing();
            }catch(...){probe::leave();failure=std::current_exception();}});audio.join();if(failure)std::rethrow_exception(failure);
            if(maximum>=4e-6)std::cerr<<"BANK_AUDIO isolated="<<isolated<<" preserve="<<preserve<<" scene="<<scene<<" expected="<<expected<<" error="<<maximum<<'\n';
            check(maximum<4e-6 && !source.takeProcessingError(),"Bank Program used obsolete normalization or wrong selected bank");
            check(!trace.allocations && !trace.deallocations,"Bank receiver render allocated/freed");
        }
        std::cout<<"BANK_METADATA isolated="<<isolated<<" preserve="<<preserve<<" scene="<<scene<<" expectedRejection="<<(scene==2)<<" passed=1\n";++cases;
    }
    check(cases==24,"Incomplete bank metadata matrix");
    std::cout<<"PASS silent Bank metadata: 24 native/isolated, preset/preserved cases; shrink, expansion, range rejection, skip policy, pending-only Bank, zero bank and independent audio\n";return 0;
}catch(const std::exception &error){std::cerr<<error.what()<<'\n';return 1;}}
