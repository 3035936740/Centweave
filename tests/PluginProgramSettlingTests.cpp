// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "plugins/Vst3ProgramCompatibility.h"
#include "plugins/PluginProgramPreset.h"
#include "plugins/PluginHost.h"
#include "plugins/RemoteInstrument.h"
#include <chrono>
#include <iostream>
#include <thread>
using namespace cw;
static void check(bool value,const char *message){if(!value)throw std::runtime_error(message);}
int main(int argc,char **argv){try{
    constexpr std::array<std::uint8_t,16> bytes{1,0xef,0xcd,0xab,0x82,0x91,0xeb,0xfa,0x44,0x47,0x53,0x42,0x44,0x65,0x78,0x64};
    char cid[16];for(unsigned i=0;i<16;++i)cid[i]=char(bytes[i]);
#ifdef _WIN32
    check(vst3ProgramRestoreSettleMs(cid,"Dexed","Digital Suburban","1.0.1")==2100,"Verified plugin profile not recognized");
#else
    check(vst3ProgramRestoreSettleMs(cid,"Dexed","Digital Suburban","1.0.1")==0,"Unverified platform received a compatibility delay");
#endif
    check(!vst3ProgramRestoreSettleMs(cid,"Dexed","Other vendor","1.0.1"),"Unrelated vendor delayed");
    check(!vst3ProgramRestoreSettleMs(cid,"Other synth","Digital Suburban","1.0.1"),"Unrelated product delayed");
    check(!vst3ProgramRestoreSettleMs(cid,"Dexed","Digital Suburban","1.0.2"),"Unverified version delayed");
    for(unsigned i=0;i<16;++i){cid[i]^=1;check(!vst3ProgramRestoreSettleMs(cid,"Dexed","Digital Suburban","1.0.1"),"Different class identity delayed");cid[i]^=1;}
    MidiProgramCapabilities caps;caps.counts[0]=32;caps.restoreSettleMs=5000;check(caps.valid() && caps.supports(0,31),"Bounded hint changed Program mapping");caps.restoreSettleMs=5001;check(!caps.valid(),"Out-of-range worker settling hint accepted");
    if(argc==1){std::cout<<"PASS Program settling policy: exact identity/version, unrelated plugins and bounded wire metadata\n";return 0;}
    check(argc==3,"Optional external validation requires application and verified Dexed VST3");
    const auto path=std::filesystem::absolute(argv[2]);
    using Job=PluginPresetPreparationJob;using Clock=std::chrono::steady_clock;
    for(bool isolated:{false,true}){
        const auto worker=isolated?std::filesystem::absolute(argv[1]):std::filesystem::path{};
        auto source=isolated?makeRemotePlugin(worker,path,48000,0):makePlugin(path,48000,0,{});
        check(source->midiProgramCapabilities().restoreSettleMs==0,"Fresh plugin was delayed without a native restore");
        const auto origin=capturePluginState(*source);const PluginPresetControl program=MidiProgramMessage{0,31};
        for(unsigned action=0;action<3;++action){
            const auto begin=Clock::now(),deadline=begin+std::chrono::seconds(15);
            Job job(path,48000,0,origin,{&program,1},17,worker,512,{},Job::UnavailablePolicy::Fail,Job::ReceiverMode::PreserveControls);
            bool sawWait=false,requested=false;
            for(;;){
                job.pump();const auto state=job.status();
                check(state.phase!=Job::Phase::Failed,"Settling preparation failed");
                if(state.settlingMs){sawWait=true;check(state.completed==0 && state.settlingMs<=2100,"Program delivered during its settling window");
                    if(action && !requested){if(action==1)job.cancel();else check(!job.takeReceiver(18),"Stale generation returned a pending receiver");requested=true;}}
                if(state.phase==Job::Phase::Ready){
                    check(!action && sawWait,"Waiting job ignored cancellation or did not defer");
                    auto ready=job.takeReceiver(17);check(ready && ready->preset.programs.restoreSettleMs==2100,"Settling hint lost at native/isolated handoff");
                    check(Clock::now()-begin>=std::chrono::milliseconds(2100),"Program delivered before the restored-state deadline");break;
                }
                if(state.phase==Job::Phase::Cancelled){check(action && requested && sawWait && !job.takeReceiver(17),"Cancellation lost ownership protection");check(Clock::now()-begin<std::chrono::seconds(1),"Cancellation slept through the settling window");break;}
                check(Clock::now()<deadline,"Settling lifecycle test timed out");std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }
            std::cout<<"PROGRAM_SETTLING isolated="<<isolated<<" action="<<action<<" passed=1\n";
        }
    }
    std::cout<<"PASS external Program settling: fresh/restore distinction, deferred delivery, cancellation and stale generation in native/isolated paths\n";return 0;
}catch(const std::exception &error){std::cerr<<error.what()<<'\n';return 1;}}
