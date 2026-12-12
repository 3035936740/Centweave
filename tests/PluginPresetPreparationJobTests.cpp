// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "plugins/PluginProgramPreset.h"
#include "plugins/PluginHost.h"
#include "plugins/RemoteInstrument.h"
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <iostream>
#include <thread>
using namespace cw;
using Job=PluginPresetPreparationJob;
static void check(bool value,const char *message){if(!value)throw std::runtime_error(message);}
static Job::Status drive(Job &job){
    const auto deadline=std::chrono::steady_clock::now()+std::chrono::seconds(20);std::size_t previous=0;
    for(;;){job.pump();auto status=job.status();check(status.completed>=previous && status.completed<=status.total,"Preparation progress went backwards");previous=status.completed;if(status.phase!=Job::Phase::Running)return status;check(std::chrono::steady_clock::now()<deadline,"Preparation job did not terminate");std::this_thread::yield();}
}
static void process(IInstrument &source,std::array<float,512> &output){
    std::exception_ptr failure;std::thread thread([&]{try{source.render(output.data(),256);source.stopProcessing();}catch(...){failure=std::current_exception();}});thread.join();if(failure)std::rethrow_exception(failure);check(!source.takeProcessingError(),"Prepared SDK processing failed");
}
static void verifyCanonicalReplay(const std::filesystem::path &path,const std::filesystem::path &worker){
    // Program 1 switches the fixture from native notes to MIDI-MPE. The
    // controller journal must start again on a fresh private receiver.
    const std::array<PluginPresetControl,3> history{MidiProgramMessage{2,1},MidiCCMessage{2,7,47},MidiCCMessage{2,7,91}};
    for(bool cancel:{false,true}){
        std::stop_source external;
        Job job(path,48000,0,{},history,18,worker,512,external.get_token(),Job::UnavailablePolicy::Fail,
                Job::ReceiverMode::PreserveControls,true,2);
        const auto deadline=std::chrono::steady_clock::now()+std::chrono::seconds(15);
        while(!job.status().metadataRefreshes){
            check(job.status().phase==Job::Phase::Running && std::chrono::steady_clock::now()<deadline,
                  "Dynamic CLAP receiver did not refresh its first Program");
            job.pump();
            std::this_thread::yield();
        }
        check(job.status().phase==Job::Phase::Running && job.status().completed<=1,
              "Preparation advanced past the receiver replacement");
        if(cancel){
            std::jthread request([&]{external.request_stop();});
            job.pump();
            request.join();
            check(drive(job).phase==Job::Phase::Cancelled && !job.takeReceiver(18),
                  "External cancellation lost during canonical replay");
        }else{
            const auto status=drive(job);
            check(status.phase==Job::Phase::Ready && status.metadataRefreshes>=3 &&
                  job.acceptedHistory()==std::vector<std::uint8_t>({1,1,1}),
                  "Canonical replay missed a Program refresh or controller");
            auto result=job.takeReceiver(18);
            check(result && !result->instrument->midiNoteChannelMask() && result->instrument->supportsLivePitch(),
                  "Canonical replay lost the refreshed note mode");
        }
    }
}
int main(int argc,char **argv){try{
    check(argc==6 || argc==7,"Application, CLAP, VST3, opaque VST3, rescan VST3 and optional dynamic CLAP required");unsigned cases=0;
    for(unsigned kind=0;kind<3;++kind)for(bool isolated:{false,true}){
        const std::filesystem::path path=argv[kind+2],worker=isolated?std::filesystem::path(argv[1]):std::filesystem::path{};
        auto seed=makePlugin(path,48000,0,{});seed->setOfflineRender(true);const std::array<MidiCCMessage,2> controls{{{2,7,47},{11,7,81}}};
        check(seed->sendMidiCCBatch(controls),"Job seed CC rejected");std::array<float,512> discard{};process(*seed,discard);const auto origin=capturePluginState(*seed);
        auto createOld=[&]{auto source=isolated?makeRemotePlugin(argv[1],path,48000,0,origin):makePlugin(path,48000,0,origin);source->setOfflineRender(true);return source;};
        auto old=createOld(),reference=createOld();check(old->noteOnWithMidi(1,431,.8,{9,2}) && reference->noteOnWithMidi(1,431,.8,{9,2}),"Continuing old sound rejected");
        std::atomic<unsigned> oldBlocks=0;std::atomic<bool> failure=false;std::exception_ptr audioFailure;
        std::jthread audio([&](std::stop_token stop){try{std::array<float,512> a{},b{};while(!stop.stop_requested()){old->render(a.data(),256);reference->render(b.data(),256);check(!old->takeProcessingError() && !reference->takeProcessingError(),"Old sound failed while preparing new preset");for(unsigned i=0;i<a.size();++i)check(std::abs(a[i]-b[i])<3e-7,"Preparation changed ongoing old DSP");oldBlocks.fetch_add(1,std::memory_order_release);std::this_thread::yield();}old->stopProcessing();reference->stopProcessing();}catch(...){audioFailure=std::current_exception();failure=true;}});
        const auto deadline=std::chrono::steady_clock::now()+std::chrono::seconds(10);while(!oldBlocks.load(std::memory_order_acquire) && !failure.load()){check(std::chrono::steady_clock::now()<deadline,"Old source never rendered");std::this_thread::yield();}
        const auto before=oldBlocks.load();const unsigned program=kind?7:127;
        std::vector<PluginPresetControl> history{MidiCCMessage{2,7,17},MidiProgramMessage{2,program},MidiCCMessage{2,7,91}};
        Job job(path,48000,0,origin,history,41,worker);history.back()=MidiCCMessage{2,7,0}; // Job must own its request.
        bool wrongOwner=false;std::thread wrong([&]{try{job.pump();}catch(const std::logic_error &){wrongOwner=true;}});wrong.join();check(wrongOwner,"Wrong thread pumped SDK preparation");
        const auto status=drive(job);audio.request_stop();audio.join();if(audioFailure)std::rethrow_exception(audioFailure);
        check(status.phase==Job::Phase::Ready && status.completed==3 && status.generation==41 && oldBlocks.load()>before,"Job failed or blocked ongoing audio");
        auto result=job.takeReceiver(41);check(result && result->instrument && !result->preset.state.empty() && job.status().phase==Job::Phase::Consumed && !job.takeReceiver(41),"Ready SDK receiver ownership was lost or duplicated");
        result->instrument->setOfflineRender(true);const auto latency=result->instrument->latencyFrames();
        const double expected=.1*91/127.+.2*81/127.+.003+(kind==2?.42*.007:0);
        for(unsigned block=0;block*256<latency+256;++block){std::array<float,512> output{};process(*result->instrument,output);for(unsigned i=0;i<256;++i)check(std::abs(output[i*2]-(block*256+i<latency?0:expected))<3e-7 && output[i*2]==output[i*2+1],"Async history/opaque state changed in ready receiver");}
        check(capturePluginState(*seed)==origin,"Preparation mutated the editable origin");++cases;
    }
    for(bool isolated:{false,true}){
        const std::filesystem::path worker=isolated?std::filesystem::path(argv[1]):std::filesystem::path{};
        const std::array<PluginPresetControl,3> history{MidiProgramMessage{2,7},MidiCCMessage{2,7,91},MidiProgramMessage{2,2}};
        Job job(argv[5],48000,0,{},history,9,worker);const auto status=drive(job);
        if(status.phase!=Job::Phase::Ready || status.metadataRefreshes!=2)std::cerr<<"RESCAN isolated="<<isolated<<" phase="<<int(status.phase)<<" completed="<<status.completed<<" refreshes="<<status.metadataRefreshes<<" error="<<status.error<<'\n';
        check(status.phase==Job::Phase::Ready && status.metadataRefreshes==2,"Dynamic program metadata was not refreshed at both accepted Program boundaries");
        auto result=job.takeReceiver(9);check(result && result->preset.programs.counts[2]==4,"Refreshed program list was lost on receiver recreation");
        result->instrument->setOfflineRender(true);const auto latency=result->instrument->latencyFrames();
        for(unsigned block=0;block*256<latency+256;++block){std::array<float,512> output{};process(*result->instrument,output);for(unsigned i=0;i<256;++i)check(std::abs(output[2*i]-(block*256+i<latency?0:.1*91/127.+.002))<3e-7,"Next program used stale list normalization after refresh");}
        const std::array<PluginPresetControl,2> bad{MidiProgramMessage{2,7},MidiProgramMessage{2,7}};
        Job invalid(argv[5],48000,0,{},bad,10,worker);const auto refused=drive(invalid);check(refused.phase==Job::Phase::Failed && refused.error=="Plugin program unavailable on this MIDI channel" && !invalid.take(10),"Refreshed list accepted an out-of-range Program");
    }
    for(bool isolated:{false,true}){
        const std::filesystem::path worker=isolated?std::filesystem::path(argv[1]):std::filesystem::path{};
        std::vector<PluginPresetControl> many(4096,MidiCCMessage{2,7,81});
        {Job job(argv[2],48000,0,{},many,11,worker);std::thread cancel([&]{job.cancel();});cancel.join();check(drive(job).phase==Job::Phase::Cancelled && !job.take(11),"Running cancellation published a preset");}
        {Job job(argv[2],48000,0,{},many,12,worker);check(!job.take(13),"Stale running request returned a receiver");const auto status=drive(job);check(status.phase==Job::Phase::Cancelled && status.error=="Stale plugin preset preparation request","Stale running job lost its diagnostic");}
        const PluginPresetControl program=MidiProgramMessage{2,1};
        {Job job(argv[2],48000,0,{}, {&program,1},14,worker);check(drive(job).phase==Job::Phase::Ready,"Ready cancellation baseline failed");job.cancel();check(!job.takeReceiver(14) && job.status().phase==Job::Phase::Cancelled,"Cancellation after readiness leaked a receiver");}
        {Job job(argv[2],48000,0,{}, {&program,1},15,worker);check(drive(job).phase==Job::Phase::Ready && !job.takeReceiver(16) && job.status().phase==Job::Phase::Cancelled,"Stale ready request was transferred");}
        {
            std::stop_source external;
            Job empty(argv[2],48000,0,{}, {},17,worker,512,external.get_token());
            external.request_stop();
            check(drive(empty).phase==Job::Phase::Cancelled && !empty.takeReceiver(17),
                  "Empty history did not wake from its initial checkpoint");
        }
        if(argc==7)verifyCanonicalReplay(argv[6],worker);
    }
    std::stop_source stop;stop.request_stop();bool cancelled=false;try{Job missing("not-loaded.clap",48000,0,{}, {},1,{},512,stop.get_token());}catch(const PluginPresetPreparationCancelled &){cancelled=true;}check(cancelled,"Pre-cancelled request loaded an SDK first");
    std::cout<<"PASS preset preparation job: "<<cases<<" native/isolated CLAP/VST3/opaque receivers, old audio continuity, owned history, wrong owner, one-shot transfer, staged dynamic-list normalization and rejection, running/ready cancellation and stale generations\n";return 0;
}catch(const std::exception &error){std::cerr<<error.what()<<'\n';return 1;}}
