// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "plugins/PluginProgramVoices.h"
#include "plugins/PluginProgramAdmissionQueue.h"
#include "plugins/DeferredProgramInput.h"
#include "plugins/PluginProgramPreset.h"
#include "plugins/PluginHost.h"
#include "plugins/RemoteInstrument.h"
#include "../tools/RealtimeAllocationTrace.h"
#include <cmath>
#include <exception>
#include <iostream>
#include <limits>
#include <numbers>
#include <thread>
using namespace cw;
static void check(bool value,const char *message){if(!value)throw std::runtime_error(message);}
static void acceptQueued(PluginProgramAdmissionQueue &queue,PluginProgramVoices &group,std::uint64_t key,std::optional<std::uint64_t> retired){
    std::optional<PluginProgramAdmissionQueue::Completion> result;cw::probe::Allocations allocations;
    {cw::probe::enter(&allocations);struct Leave {~Leave(){cw::probe::leave();}} leave;result=queue.processOne(group);}
    check(result && result->outcome==PluginProgramAdmissionQueue::Outcome::Accepted && result->receiverKey==key && result->retiredKey==retired && result->address==MidiControlAddress{9,2},"Queued SDK receiver result/identity mismatch");
    check(!allocations.allocations && !allocations.deallocations,"Queued SDK receiver allocated/freed during adoption");
    check(queue.acknowledge(result->token),"Queued SDK routing acknowledgement failed");
}
struct Flat final:IInstrument {
    double amplitude;unsigned held=0,release=0,calls=0;int last=0;bool broken=false,brokenMain=false,alternatePort=false;std::uint32_t latency=0;std::optional<std::uint32_t> tail=5;
    unsigned *destroyed;std::array<float,512> lastOutput{};
    unsigned queuedRestartFrames=0,restartReads=0;
    std::optional<unsigned> restartPrefix;
    bool processingSuspendedForRestart() const noexcept override{return restartPrefix.has_value();}
    unsigned restartRenderPrefix() const noexcept override{return restartPrefix.value_or(0);}
    Flat(double a,unsigned &d):amplitude(a),destroyed(&d){}
    ~Flat(){++*destroyed;}
    std::optional<std::uint32_t> tailFrames()const override{return tail;}
    std::uint32_t latencyFrames()const override{return latency;}
    std::vector<PluginOutputBus> outputBusInfo()const override{return {{alternatePort?99u:1u,"Main",2,true,true},{2,"Aux",2,false,true}};}
    std::size_t outputBusCount()const override{return 2;}
    bool noteOn(std::uint64_t,double,double)override{++held;return true;}
    void noteOff(std::uint64_t)override{--held;release=tail.value_or(100000);}
    void releaseAllNotes(std::uint64_t)override{held=0;release=5;}
    void silence()override{held=release=0;}
    void render(float *out,int frames)override{++calls;last=frames;for(int f=0;f<frames;++f){const float a=held || release?float(amplitude):0;lastOutput[2*f]=lastOutput[2*f+1]=a;out[2*f]=out[2*f+1]=0;if(!held && release)--release;}}
    bool copyOutputBus(std::size_t bus,float *out,int frames)const override{if((broken && bus==1) || (brokenMain && bus==0) || bus>1 || frames!=last)return false;for(int n=0;n<frames*2;++n)out[n]=(bus?-1:1)*lastOutput[n];return true;}
    unsigned takeRestartAudio(float *out,unsigned frames) noexcept override{
        ++restartReads;
        const auto count=std::min(frames,queuedRestartFrames);
        queuedRestartFrames-=count;last=int(count);
        std::fill_n(lastOutput.data(),count*2,float(amplitude));
        std::fill_n(out,count*2,0.f);
        return count;
    }
    std::size_t logicalVoices()const override{return held;}
};
int main(int argc,char **argv){try{
    check(argc==5,"Application, two latency CLAP fixtures and VST3 fixture required");
    for(const auto frames:{1,2,7}){
        for(const auto invalid:{std::numeric_limits<float>::infinity(),std::numeric_limits<float>::quiet_NaN()}){
            unsigned destroyed=0;
            std::vector<PluginProgramVoices::Receiver> sources;
            sources.push_back({1,std::make_unique<Flat>(invalid,destroyed),64});
            PluginProgramVoices group(std::move(sources));
            std::array<float,14> out;
            out.fill(1.f);
            check(group.activate(1) && group.noteOn(1,1,440,1) && !group.render(out.data(),frames,0) &&
                  !group.copyOutputBus(0,out.data(),frames) &&
                  std::all_of(out.begin(),out.begin()+2*frames,[](float sample){return sample==0.f;}),
                  "Non-finite output before the audible start was not rejected");
        }
        unsigned destroyed=0;
        const auto amplitude=std::numeric_limits<float>::max()*.75f;
        std::vector<PluginProgramVoices::Receiver> sources;
        sources.push_back({1,std::make_unique<Flat>(amplitude,destroyed)});
        sources.push_back({2,std::make_unique<Flat>(amplitude,destroyed)});
        PluginProgramVoices group(std::move(sources));
        std::array<float,14> out;
        out.fill(1.f);
        check(group.activate(1) && group.activate(2) && group.noteOn(1,1,440,1) &&
              group.noteOn(2,2,440,1) && !group.render(out.data(),frames) &&
              !group.copyOutputBus(0,out.data(),frames) &&
              std::all_of(out.begin(),out.begin()+2*frames,[](float sample){return sample==0.f;}),
              "Receiver mix overflow was not rejected");
    }
    {
        unsigned destroyed=0;
        auto receiver=std::make_unique<Flat>(.25,destroyed);
        auto *source=receiver.get();
        std::vector<PluginProgramVoices::Receiver> sources;
        sources.push_back({1,std::move(receiver)});
        PluginProgramVoices group(std::move(sources),2);
        std::array<float,8> sum{},main{},aux{};
        check(group.activate(1) && group.noteOn(1,1,440,1) && group.render(sum.data(),4),"Restart drain setup failed");
        source->queuedRestartFrames=1;
        probe::Allocations trace;
        probe::enter(&trace);const auto contiguous=group.drainRestartAudio(sum.data(),4,4);probe::leave();
        check(contiguous==3,"Restart prefix omitted queued PDC audio or included the first gap");
        check(group.copyOutputBus(0,main.data(),4) && group.copyOutputBus(1,aux.data(),4),"Restart drain bus copy failed");
        for(unsigned i=0;i<8;++i){
            const float expected=i<6?.25f:0.f;
            check(main[i]==expected && aux[i]==-expected && sum[i]==0,"Queued restart audio lost bus identity or compensation");
        }
        source->queuedRestartFrames=4;
        const auto late=group.drainRestartAudio(sum.data(),4,8);
        check(late==0 && group.copyOutputBus(0,main.data(),4) && source->restartReads==1 &&
              std::all_of(main.begin(),main.end(),[](float value){return value==0;}),
              "Restart drain accepted a late reply after its contiguous prefix ended");
        check(!trace.allocations && !trace.deallocations,"Restart drain allocated on the processing owner");
    }
    {
        unsigned destroyed=0;
        auto receiver=std::make_unique<Flat>(.25,destroyed);
        auto *source=receiver.get();
        std::vector<PluginProgramVoices::Receiver> sources;
        sources.push_back({1,std::move(receiver)});
        PluginProgramVoices group(std::move(sources),2);
        std::array<float,8> sum{},main{},aux{};
        check(group.activate(1) && group.noteOn(1,1,440,1) && group.render(sum.data(),4),"Restart prefix setup failed");
        source->restartPrefix=1;
        source->queuedRestartFrames=4;
        check(group.render(sum.data(),4,4) && group.restartRenderPrefix()==3 &&
              group.copyOutputBus(0,main.data(),4) && group.copyOutputBus(1,aux.data(),4),
              "Triggering render did not publish its compensated restart prefix");
        for(unsigned i=0;i<8;++i){
            const float expected=i<6?.25f:0.f;
            check(main[i]==expected && aux[i]==-expected && sum[i]==0,
                  "Triggering render lost valid audio or accepted data after the first gap");
        }
        check(group.drainRestartAudio(sum.data(),4,8)==0 && source->restartReads==0 &&
              group.copyOutputBus(0,main.data(),4) &&
              std::all_of(main.begin(),main.end(),[](float value){return value==0;}),
              "Restart drain reopened a gap reported by the triggering render");
    }
    {
        unsigned destroyed=0;
        auto early=std::make_unique<Flat>(.25,destroyed);
        auto late=std::make_unique<Flat>(.5,destroyed);
        auto *second=late.get();
        std::vector<PluginProgramVoices::Receiver> sources;
        sources.push_back({1,std::move(early)});
        sources.push_back({2,std::move(late)});
        PluginProgramVoices group(std::move(sources),2);
        std::array<float,8> sum{},main{},aux{};
        check(group.activate(1) && group.activate(2) &&
              group.noteOn(1,1,440,1) && group.noteOn(2,2,440,1) &&
              group.render(sum.data(),4),"Multiple-receiver restart drain setup failed");
        second->queuedRestartFrames=8;
        check(group.drainRestartAudio(sum.data(),4,4)==2 &&
              group.copyOutputBus(0,main.data(),4) && group.copyOutputBus(1,aux.data(),4),
              "Multiple receivers reported the wrong shared restart prefix");
        for(unsigned i=0;i<8;++i){
            const float expected=i<4?.75f:0.f;
            check(main[i]==expected && aux[i]==-expected && sum[i]==0,
                  "A second receiver leaked audio past the first restart gap");
        }
        check(group.drainRestartAudio(sum.data(),4,8)==0 && second->restartReads==1 &&
              group.copyOutputBus(0,main.data(),4) &&
              std::all_of(main.begin(),main.end(),[](float value){return value==0;}),
              "A later receiver reopened a completed restart drain");
    }
    {
        unsigned destroyed=0;
        auto stopped=std::make_unique<Flat>(.25,destroyed);
        auto healthy=std::make_unique<Flat>(.5,destroyed);
        auto *first=stopped.get(),*second=healthy.get();
        std::vector<PluginProgramVoices::Receiver> sources;
        sources.push_back({1,std::move(stopped)});
        sources.push_back({2,std::move(healthy)});
        auto group=std::make_unique<PluginProgramVoices>(std::move(sources),2);
        std::array<float,8> sum{},main{},aux{};
        check(group->activate(1) && group->activate(2) &&
              group->noteOn(1,1,440,1) && group->noteOn(2,2,440,1) &&
              group->render(sum.data(),4),"Continuous restart fixture failed to start");
        first->restartPrefix=0;
        first->queuedRestartFrames=1;
        for(unsigned block=1;block<=4;++block){
            check(group->hasContinuousRestartReceiver(),"Healthy receiver was lost during restart");
            probe::Allocations trace;
            probe::enter(&trace);const auto rendered=group->render(sum.data(),4,block*4,true,true);probe::leave();
            check(rendered && group->restartRenderPrefix()==4 && !trace.allocations && !trace.deallocations &&
                  group->copyOutputBus(0,main.data(),4) && group->copyOutputBus(1,aux.data(),4),
                  "Healthy restart continuation lost a block, bus or real-time bound");
            for(unsigned sample=0;sample<8;++sample){
                const float expected=block==1 && sample<6?.75f:.5f;
                check(main[sample]==expected && aux[sample]==-expected && sum[sample]==0,
                      "Healthy restart continuation lost audio after the old queue ended");
            }
            first->queuedRestartFrames=4; // A late reply must not reopen the suspended receiver.
        }
        check(first->calls==1 && first->restartReads==1 && second->calls==5 && second->restartReads==0,
              "Waiting restarted the suspended processor or drained the healthy processor");
        check(group->drainRestartAudio(sum.data(),4,20)==0 && !group->hasContinuousRestartReceiver(),
              "Strict handoff reused the partial mix or allowed an old receiver to resume");
        std::cout<<"RESTART_HEALTHY_RECEIVER waitingBlocks=4 hotNewDelete=0\n";
    }
    for(const bool triggerDuringRender:{false,true}){
        unsigned destroyed=0;
        auto stalled=std::make_unique<Flat>(.25,destroyed);
        auto queued=std::make_unique<Flat>(.5,destroyed);
        auto *first=stalled.get(),*second=queued.get();
        std::vector<PluginProgramVoices::Receiver> sources;
        sources.push_back({1,std::move(stalled)});
        sources.push_back({2,std::move(queued)});
        auto ownedGroup=std::make_unique<PluginProgramVoices>(std::move(sources),2);
        auto &group=*ownedGroup;
        std::array<float,8> sum{},main{},aux{};
        check(group.activate(1) && group.activate(2) &&
              group.noteOn(1,1,440,1) && group.noteOn(2,2,440,1) &&
              group.render(sum.data(),4),"Independent restart drain setup failed");
        second->queuedRestartFrames=12;
        const unsigned completeFrames=triggerDuringRender?3u:2u;
        if(triggerDuringRender){
            first->restartPrefix=1;
            check(group.render(sum.data(),4,4,true) && group.restartRenderPrefix()==4,
                  "Restart notification truncated a healthy receiver in its triggering block");
        }else check(group.drainRestartAudio(sum.data(),4,4,true)==4,
                   "Waiting for a replacement discarded valid audio from another receiver");
        const auto checkBuses=[&](unsigned complete){
            check(group.copyOutputBus(0,main.data(),4) && group.copyOutputBus(1,aux.data(),4),
                  "Waiting restart drain lost a routed bus");
            for(unsigned n=0;n<8;++n){
                const float expected=n<2*complete?.75f:.5f;
                check(main[n]==expected && aux[n]==-expected && sum[n]==0,
                      "Waiting restart drain changed a valid receiver's sample or route");
            }
        };
        checkBuses(completeFrames);
        const auto oldReads=first->restartReads;
        first->queuedRestartFrames=4;
        probe::Allocations trace;
        probe::enter(&trace);const auto waiting=group.drainRestartAudio(sum.data(),4,8,true);probe::leave();
        check(waiting==4 && first->restartReads==oldReads && !trace.allocations && !trace.deallocations,
              "Waiting restart drain read a late reply or allocated in audio processing");
        checkBuses(0);
        check(group.drainRestartAudio(sum.data(),4,12)==0 && group.copyOutputBus(0,main.data(),4) &&
              std::all_of(main.begin(),main.end(),[](float value){return value==0;}),
              "The replacement handoff accepted a partial old mix");
    }
    {
        unsigned destroyed=0;
        auto early=std::make_unique<Flat>(.25,destroyed);
        auto late=std::make_unique<Flat>(.5,destroyed);
        auto *first=early.get(),*second=late.get();
        std::vector<PluginProgramVoices::Receiver> sources;
        sources.push_back({1,std::move(early)});
        sources.push_back({2,std::move(late)});
        PluginProgramVoices group(std::move(sources),2);
        std::array<float,8> sum{},main{},aux{};
        check(group.activate(1) && group.activate(2) &&
              group.noteOn(1,1,440,1) && group.noteOn(2,2,440,1) &&
              group.render(sum.data(),4),"Shared render prefix setup failed");
        first->restartPrefix=1;
        check(group.render(sum.data(),4,4) && group.restartRenderPrefix()==3 &&
              group.copyOutputBus(0,main.data(),4) && group.copyOutputBus(1,aux.data(),4),
              "Triggering render did not publish its shared restart prefix");
        for(unsigned i=0;i<8;++i){
            const float expected=i<6?.75f:0.f;
            check(main[i]==expected && aux[i]==-expected && sum[i]==0,
                  "A second receiver leaked audio past the triggering restart gap");
        }
        check(group.render(sum.data(),4,8) && group.restartRenderPrefix()==0 &&
              group.copyOutputBus(0,main.data(),4) && group.copyOutputBus(1,aux.data(),4) &&
              first->calls==2 && second->calls==2 &&
              std::all_of(main.begin(),main.end(),[](float sample){return sample==0.f;}) &&
              std::all_of(aux.begin(),aux.end(),[](float sample){return sample==0.f;}),
              "A later render restarted an exhausted receiver group");
    }
    for(const bool drain:{false,true}){
        unsigned destroyed=0;
        auto receiver=std::make_unique<Flat>(.25,destroyed);
        auto *source=receiver.get();
        std::vector<PluginProgramVoices::Receiver> sources;
        sources.push_back({1,std::move(receiver)});
        PluginProgramVoices group(std::move(sources),6);
        std::array<float,8> sum{},main{},aux{};
        check(group.activate(1) && group.noteOn(1,1,440,1) &&
              group.render(sum.data(),4,0) && group.render(sum.data(),4,4),
              "Cross-block compensation fixture could not prime the delay");
        source->restartPrefix=1;
        check(group.render(sum.data(),4,8) && group.restartRenderPrefix()==4,
              "Restart omitted compensation in the triggering block");
        source->queuedRestartFrames=8;
        if(drain)check(group.drainRestartAudio(sum.data(),4,12)==3,"Drain restarted compensation after the first gap");
        else check(group.render(sum.data(),4,12) && group.restartRenderPrefix()==3,
                   "Render restarted compensation after the first gap");
        check(source->calls==3 && source->restartReads==0 &&
              group.copyOutputBus(0,main.data(),4) && group.copyOutputBus(1,aux.data(),4),
              "Suspended receiver was called again or lost its buses");
        for(unsigned i=0;i<8;++i){
            const float expected=i<6?.25f:0.f;
            check(main[i]==expected && aux[i]==-expected && sum[i]==0,
                  "Cross-block compensation changed or replayed stereo PCM");
        }
    }
    for(const bool drain:{false,true}){
        unsigned destroyed=0;
        auto established=std::make_unique<Flat>(.25,destroyed);
        auto future=std::make_unique<Flat>(.5,destroyed);
        auto *oldSource=established.get(),*futureSource=future.get();
        std::vector<PluginProgramVoices::Receiver> sources;
        sources.push_back({1,std::move(established)});
        sources.push_back({2,std::move(future),8});
        PluginProgramVoices group(std::move(sources),2);
        std::array<float,8> sum{},main{},aux{};
        check(group.activate(1) && group.activate(2) &&
              group.noteOn(1,1,440,1) && group.noteOn(2,2,440,1) &&
              group.render(sum.data(),4,0),"Future receiver restart setup failed");
        oldSource->queuedRestartFrames=8;
        futureSource->restartPrefix=0;
        probe::Allocations trace;
        const auto renderRestart=[&](unsigned at){
            probe::enter(&trace);
            struct Leave {~Leave(){probe::leave();}} leave;
            if(drain)return group.drainRestartAudio(sum.data(),4,at);
            check(group.render(sum.data(),4,at),"Future receiver triggering render failed");
            return group.restartRenderPrefix();
        };
        const auto expect=[&](unsigned valid){
            check(group.copyOutputBus(0,main.data(),4) && group.copyOutputBus(1,aux.data(),4),
                  "Future restart group lost an output bus");
            for(unsigned i=0;i<8;++i){
                const auto sample=i<2*valid?.25f:0.f;
                check(main[i]==sample && aux[i]==-sample && sum[i]==0,
                      "Known receiver silence removed available bus samples");
            }
        };
        check(renderRestart(4)==4,"An inaudible receiver shortened the preceding audio");
        expect(4);
        check(renderRestart(8)==2,"The restart gap did not start at the future receiver onset");
        expect(2);
        check(renderRestart(12)==0,"A later reply filled an exhausted restart gap");
        expect(0);
        check(!trace.allocations && !trace.deallocations,"Restart with a future receiver allocated");
        std::cout<<"RESTART_FUTURE_RECEIVER drain="<<drain<<" preservedFrames=6 hotNewDelete=0\n";
    }
    for(std::uint64_t start:{0ull,8192ull}){
        unsigned destroyed=0;auto seed=std::make_unique<Flat>(0,destroyed);seed->latency=32;
        std::vector<PluginProgramVoices::Receiver> sources;sources.push_back({1,std::move(seed)});PluginProgramVoices group(std::move(sources));
        auto incoming=std::make_unique<Flat>(.1,destroyed);incoming->latency=32;incoming->held=1;
        auto envelope=group.prepareReceiver({2,std::move(incoming)},true);probe::Allocations trace;std::exception_ptr failure;
        std::thread audio([&]{try{probe::enter(&trace);struct Leave{~Leave(){probe::leave();}}leave;
            check(group.adoptReceiver(*envelope) && group.activate(2),"Prepared audio mask receiver was refused");
            std::array<float,32> sum{},main{},aux{};for(unsigned at=0;at<64;at+=16){
                check(group.render(sum.data(),16,start+at) && group.copyOutputBus(0,main.data(),16) && group.copyOutputBus(1,aux.data(),16),"Prepared audio mask render failed");
                for(unsigned i=0;i<32;++i){const float expected=at<32?0.f:.1f;check(std::abs(main[i]-expected)<1e-7f && std::abs(aux[i]+expected)<1e-7f && sum[i]==0,"Preparation audio leaked on a bus, used request time, or consumed the mask twice");}
            }group.stopProcessing();
        }catch(...){failure=std::current_exception();}});audio.join();if(failure)std::rethrow_exception(failure);
        check(!trace.allocations && !trace.deallocations,"Preparation audio mask allocated or destroyed objects during audio");
        std::cout<<"PREPARATION_MASK start="<<start<<" frames=32 buses=2 hotNewDelete=0\n";
    }
    for(bool isolated:{false,true})for(bool dynamic:{false,true})for(bool fixedBudget:{false,true}){
        if(fixedBudget && !dynamic)continue;
        std::vector<PluginProgramVoices::Receiver> receivers;
        for(unsigned i=0;i<2;++i){
            const auto path=argv[dynamic && !fixedBudget?3-i:2+i];
            auto seed=makePlugin(path,48000,0,{});const MidiCCMessage volume{2,7,127};
            check(seed->sendMidiCC(volume),"Voice fixture volume rejected");
            std::thread setup([&]{std::array<float,2> discarded{};seed->render(discarded.data(),1);seed->stopProcessing();});setup.join();
            const auto preset=preparePluginProgramPreset(path,48000,0,capturePluginState(*seed),{2,i?127u:0u});
            auto receiver=isolated?makeRemotePlugin(argv[1],path,48000,0,preset.state):makePlugin(path,48000,0,preset.state);
            receiver->setOfflineRender(true);receivers.push_back({i?22u:11u,std::move(receiver)});
        }
        std::optional<PluginProgramVoices::Receiver> incoming;
        if(dynamic){incoming=std::move(receivers.back());receivers.pop_back();}
        const auto trackLatency=std::uint32_t(isolated?576:64);
        if(fixedBudget)check(receivers.front().instrument->latencyFrames()<trackLatency &&
                             incoming->instrument->latencyFrames()==trackLatency,"Fixed budget did not exercise a latency increase");
        auto group=std::make_unique<PluginProgramVoices>(std::move(receivers),
            fixedBudget?std::optional{trackLatency}:std::nullopt);const auto latency=group->latencyFrames();
        auto admission=dynamic?group->prepareReceiver(std::move(*incoming)):nullptr;
        std::unique_ptr<PluginProgramVoices::PreparedReceiver> recycle;
        if(dynamic){auto source=isolated?makeRemotePlugin(argv[1],argv[3],48000,0,{}):makePlugin(argv[3],48000,0,{});source->setOfflineRender(true);recycle=group->prepareReceiver({33,std::move(source)});}
        PluginProgramAdmissionQueue queue;
        if(dynamic)check(queue.submit(admission,{9,2},127) && queue.submit(recycle,{9,2},0) && !admission && !recycle,"CLAP receiver submission failed");
        std::unique_ptr<DeferredProgramInput> deferred;
        const DeferredProgramInput::Ticket inputTicket{1,1};
        const double nextHz=440*std::exp2(32./1200);
        if(dynamic){deferred=std::make_unique<DeferredProgramInput>();check(deferred->begin(inputTicket,{9,2},0) && deferred->append({DeferredProgramInput::Kind::NoteOn,0,2,nextHz,1}) && deferred->append({DeferredProgramInput::Kind::NoteOn,10,3,500,1}) && deferred->append({DeferredProgramInput::Kind::NoteOff,20,3}),"Deferred CLAP preparation input rejected");}
        check(latency==(isolated?576:64),"Preset receiver latency budget incorrect");
        std::exception_ptr error;
        std::thread audio([&]{try{
            check(group->activate(11) && !group->activate(999),"Receiver activation invalid");
            check(group->noteOn(11,1,440,1,{9,2}),"Original preset voice failed");
            unsigned at=0,chunk=0;std::array<float,512> output{};const std::array<unsigned,5> sizes{1,7,63,128,251};
            auto inputSink=[&](const DeferredProgramInput::Event &event,std::uint64_t)noexcept{
                try{using Kind=DeferredProgramInput::Kind;switch(event.kind){case Kind::NoteOn:return group->noteOn(22,event.id,event.hz,event.value,{9,2});case Kind::NoteOff:return group->noteOff(event.id);case Kind::Pitch:return group->setPitch(event.id,event.hz);default:return false;}}catch(...){return false;}
            };
            cw::probe::Allocations inputAllocations;
            auto dispatchInput=[&]{if(!dynamic)return 0u;unsigned count=0;{cw::probe::enter(&inputAllocations);struct Leave {~Leave(){cw::probe::leave();}} leave;count=deferred->dispatchDue(at,inputSink);}check(deferred->phase()!=DeferredProgramInput::Phase::Failed,"Deferred CLAP input dispatch failed");return count;};
            auto renderUntil=[&](unsigned end){while(at<end){dispatchInput();unsigned count=std::min(sizes[chunk++%sizes.size()],end-at);if(dynamic)if(auto next=deferred->nextFrame();next && *next>at)count=unsigned(std::min<std::uint64_t>(count,*next-at));check(group->render(output.data(),int(count)),"Program voice receiver render failed");
                for(unsigned f=0;f<count;++f){const int t=int(at+f)-int(latency);double expected=0;
                    if(t>=0 && t<264){const double envelope=t<200?1:(264-t)/64.;expected+=.02*envelope*std::sin(2*std::numbers::pi*440*t/48000.);}
                    if(t>=100 && t<1088){const int n=t-100;const double integral=nextHz*std::min(n,150)+442.*std::max(n-150,0);const double envelope=t<1024?1:(1088-t)/64.;expected+=.06*envelope*std::sin(2*std::numbers::pi*integral/48000.);}
                    if(dynamic && t>=110 && t<184){const double envelope=t<120?1:(184-t)/64.;expected+=.06*envelope*std::sin(2*std::numbers::pi*500*(t-110)/48000.);}
                    if(std::abs(output[2*f]-expected)>2e-6 || output[2*f]!=output[2*f+1]){std::cerr<<"isolated="<<isolated<<" sample="<<at+f<<" actual="<<output[2*f]<<" expected="<<expected<<'\n';throw std::runtime_error("Old/new preset, pitch continuity, PDC or release-tail mismatch");}
                }at+=count;}};
            renderUntil(100);
            if(dynamic){
                acceptQueued(queue,*group,22,{});
            }
            check(group->retire(11) && group->activate(22),"Preset transition failed");
            check(!group->noteOn(22,1,440,1,{9,2}),"Old note identity accepted by the new receiver");
            if(dynamic)check(deferred->ready(inputTicket,at),"Queued CLAP preset did not release deferred input");else check(group->noteOn(22,2,nextHz,1,{9,2}),"New preset allocation failed");
            check(!group->noteOn(11,3,440,1,{9,2}),"Retired receiver accepted new notes");
            renderUntil(200);check(group->noteOff(1) && !group->noteOff(1),"Old Note Off routing failed");
            if(dynamic)check(deferred->append({DeferredProgramInput::Kind::Pitch,150,2,442}),"Continuing deferred phrase lost its pitch event");
            renderUntil(250);if(!dynamic)check(group->setPitch(2,442),"New voice pitch change failed");check(!group->setPitch(1,442),"Pitch routing affected old/released voice");
            if(dynamic){renderUntil(924);check(deferred->append({DeferredProgramInput::Kind::NoteOff,924,2}),"Deferred held-key release rejected");}
            renderUntil(1024);check(group->finished(11) && group->heldVoices()==1,"Old tail lifecycle incorrect");
            if(dynamic)acceptQueued(queue,*group,33,11);
            if(dynamic)check(dispatchInput()==1 && !deferred->held(),"Deferred release was lost");else check(group->noteOff(2),"New preset release failed");check(group->retire(22),"New preset retirement failed");
            renderUntil(1088+latency);check(group->finished(22) && !group->heldVoices(),"New preset tail did not finish");
            check(!group->takeProcessingError(),"Valid program receiver processing error");group->stopProcessing();
            check(!inputAllocations.allocations && !inputAllocations.deallocations,"Deferred SDK input allocated/freed on processing path");
        }catch(...){error=std::current_exception();}});audio.join();if(error)std::rethrow_exception(error);
        if(dynamic){auto first=queue.take(),second=queue.take();check(first && second && !queue.take() && !first->envelope->takeRetired(),"CLAP acknowledgement order or ownership lost");recycle=std::move(second->envelope);check(!queue.outstanding(),"CLAP completed request still outstanding");}
        auto old=dynamic?recycle->takeRetired():group->extractFinished(11);check(bool(old) && !group->extractFinished(11),"Quiescent receiver reclaim failed");
        check(!group->activate(11),"Reclaimed receiver reactivated");
        if(dynamic)std::cout<<"LIVE_CLAP_ADMISSION isolated="<<isolated<<" fixedBudget="<<fixedBudget<<" frames="<<1088+latency<<" recycledSDK=1 deferredShortNote=1 hotInputNewDelete=0 hotAdoptNewDelete=0\n";
    }
    for(bool isolated:{false,true}){
        auto seed=makePlugin(argv[4],48000,0,{});const MidiCCMessage volume{2,7,127};check(seed->sendMidiCC(volume),"Live VST3 seed rejected volume");
        std::thread setup([&]{std::array<float,2> out{};seed->render(out.data(),1);seed->stopProcessing();});setup.join();const auto origin=capturePluginState(*seed);
        const auto worker=isolated?std::filesystem::path(argv[1]):std::filesystem::path{};
        auto oldPreset=preparePluginProgramPreset(argv[4],48000,0,origin,{2,0},worker);
        auto newPreset=preparePluginProgramPreset(argv[4],48000,0,origin,{2,7},worker);
        auto create=[&](const std::string &state){auto source=isolated?makeRemotePlugin(argv[1],argv[4],48000,0,state):makePlugin(argv[4],48000,0,state);source->setOfflineRender(true);return source;};
        auto oldRef=create(oldPreset.state),newRef=create(newPreset.state);
        const auto tail=oldRef->tailFrames();const auto latency=oldRef->latencyFrames();
        std::vector<PluginProgramVoices::Receiver> initial;initial.push_back({1,create(oldPreset.state)});auto groupStorage=std::make_unique<PluginProgramVoices>(std::move(initial));auto &group=*groupStorage;
        auto candidate=group.prepareReceiver({2,create(newPreset.state)}),replacement=group.prepareReceiver({3,create(oldPreset.state)});std::exception_ptr error;
        PluginProgramAdmissionQueue queue;check(queue.submit(candidate,{9,2},7) && queue.submit(replacement,{9,2},0),"VST3 receiver submission failed");
        auto deferred=std::make_unique<DeferredProgramInput>();const DeferredProgramInput::Ticket inputTicket{2,1};
        check(deferred->begin(inputTicket,{9,2},0) && deferred->append({DeferredProgramInput::Kind::NoteOn,0,2,567,1}) && deferred->append({DeferredProgramInput::Kind::NoteOn,10,3,500,1}) && deferred->append({DeferredProgramInput::Kind::NoteOff,20,3}),"Deferred VST3 preparation input rejected");
        std::thread audio([&]{try{
            check(group.activate(1) && group.noteOn(1,1,431,1,{9,2}) && oldRef->noteOnWithMidi(1,431,1,{9,2}),"Live VST3 initial note failed");
            std::array<float,512> out{},oldAudio{},newAudio{},bus{},oldBus{},newBus{};unsigned at=0;
            cw::probe::Allocations inputAllocations;
            auto inputSink=[&](const DeferredProgramInput::Event &event,std::uint64_t)noexcept{try{if(event.kind==DeferredProgramInput::Kind::NoteOn)return group.noteOn(2,event.id,event.hz,event.value,{9,2});if(event.kind==DeferredProgramInput::Kind::NoteOff)return group.noteOff(event.id);return false;}catch(...){return false;}};
            while(at<1400){
                if(at==100){acceptQueued(queue,group,2,{});check(group.retire(1) && group.activate(2) && deferred->ready(inputTicket,at) && newRef->noteOnWithMidi(2,567,1,{9,2}),"Live VST3 new preset failed");}
                if(at==110)check(newRef->noteOnWithMidi(3,500,1,{9,2}),"VST3 deferred short-note reference failed");
                if(at==120)newRef->noteOff(3);
                if(at==200){check(group.noteOff(1),"Live VST3 old Note Off lost");oldRef->noteOff(1);}
                if(at==350){const bool supported=newRef->supportsLivePitch();check(group.setPitch(2,442)==supported,"Live VST3 admission changed pitch capability");if(supported)newRef->setPitch(2,442);}
                if(at==1000)acceptQueued(queue,group,3,1);
                {cw::probe::enter(&inputAllocations);struct Leave {~Leave(){cw::probe::leave();}} leave;deferred->dispatchDue(at,inputSink);}
                check(deferred->phase()!=DeferredProgramInput::Phase::Failed,"Deferred VST3 input dispatch failed");
                unsigned count=std::min(127u,1400-at);for(unsigned boundary:{100u,110u,120u,200u,350u,1000u})if(boundary>at)count=std::min(count,boundary-at);
                check(group.render(out.data(),count),"Live VST3 audio failed");oldRef->render(oldAudio.data(),count);newAudio.fill(0);if(at>=100)newRef->render(newAudio.data(),count);
                const auto oldEnd=tail && *tail!=UINT32_MAX?std::uint64_t(200)+*tail+latency:UINT64_MAX;
                for(unsigned i=0;i<count*2;++i){const float expected=(at+i/2<oldEnd?oldAudio[i]:0)+newAudio[i];check(std::abs(out[i]-expected)<1e-6,"Live VST3 admitted preset changed held voice, tail or latency");}
                for(std::size_t b=0;b<group.outputBusInfo().size();++b){check(group.copyOutputBus(b,bus.data(),count) && oldRef->copyOutputBus(b,oldBus.data(),count),"Live VST3 old bus unavailable");newBus.fill(0);if(at>=100)check(newRef->copyOutputBus(b,newBus.data(),count),"Live VST3 new bus unavailable");for(unsigned i=0;i<count*2;++i)check(std::abs(bus[i]-((at+i/2<oldEnd?oldBus[i]:0)+newBus[i]))<1e-6,"Live VST3 per-bus routing changed during admission");}
                at+=count;
            }
            check(!inputAllocations.allocations && !inputAllocations.deallocations,"Deferred VST3 input allocated/freed on processing path");
            check(!oldRef->takeProcessingError() && !newRef->takeProcessingError() && !group.takeProcessingError(),"Live VST3 receiver reported processing failure");group.stopProcessing();oldRef->stopProcessing();newRef->stopProcessing();
        }catch(...){error=std::current_exception();group.stopProcessing();oldRef->stopProcessing();newRef->stopProcessing();}});audio.join();if(error)std::rethrow_exception(error);auto first=queue.take(),second=queue.take();check(first && second && !queue.take() && !first->envelope->takeRetired(),"VST3 acknowledgement order or ownership lost");auto retired=second->envelope->takeRetired();check(bool(retired),"Recycled VST3 SDK object was not returned to its owner");retired.reset();
        std::cout<<"LIVE_VST3_ADMISSION isolated="<<isolated<<" frames=1400 mainAndAux=verified recycledSDK=1 deferredShortNote=1 hotInputNewDelete=0 hotAdoptNewDelete=0\n";
    }
    {
        unsigned destroyed=0;auto a=std::make_unique<Flat>(1,destroyed),b=std::make_unique<Flat>(2,destroyed);auto *first=a.get(),*second=b.get();
        std::vector<PluginProgramVoices::Receiver> sources;sources.push_back({0,std::move(a)});sources.push_back({1,std::move(b)});
        auto groupStorage=std::make_unique<PluginProgramVoices>(std::move(sources));auto &group=*groupStorage;check(group.activate(0) && group.activate(1),"Zero receiver key rejected");
        check(group.noteOn(0,9,440,1) && group.noteOn(1,10,440,1),"Mock receiver voices failed");
        std::array<float,512> out{},main{},aux{};check(group.render(out.data(),4) && group.copyOutputBus(0,main.data(),4) && group.copyOutputBus(1,aux.data(),4),"Multiple preset buses failed");
        for(unsigned n=0;n<8;++n)check(out[n]==0 && main[n]==3 && aux[n]==-3,"Preset bus mixture mismatch");
        check(!group.copyOutputBus(1,aux.data(),3) && !group.copyOutputBus(2,aux.data(),4),"Stale/invalid bus copy accepted");
        check(group.retire(0) && group.retain(0,true) && group.noteOff(9),"Pedal retention setup failed");
        check(group.render(out.data(),100) && !group.finished(0),"Retained old receiver was reclaimed early");
        check(group.retain(0,false) && group.render(out.data(),7) && group.finished(0) && !destroyed,"Tail render destroyed its receiver");
        bool blocked=false;try{group.extractFinished(0);}catch(const std::exception &){blocked=true;}check(blocked,"Processing receiver reclaimed without stop");
        second->broken=true;check(!group.render(out.data(),4) && group.takeProcessingError() && !group.takeProcessingError(),"Bad secondary bus not reported");
        for(unsigned n=0;n<8;++n)check(out[n]==0,"Failed receiver leaked partially mixed audio");
        const auto calls=second->calls;second->broken=false;
        check(!group.render(out.data(),4) && second->calls==calls && !group.activate(1) && !group.noteOn(1,55,440,1),"Failed receiver group resumed diverged DSP state");
        check(!group.copyOutputBus(0,aux.data(),4),"Failed render published stale buses");
        group.silence();group.stopProcessing();check(!first->held && !second->held,"Panic did not reach all receivers");
        bool wrongOwner=false;std::thread wrong([&]{try{group.extractFinished(0);}catch(const std::exception &){wrongOwner=true;}});wrong.join();check(wrongOwner,"Wrong thread reclaimed SDK receiver");
        auto reclaimed=group.extractFinished(0);check(bool(reclaimed) && !destroyed,"Receiver destroyed before owner took it");reclaimed.reset();check(destroyed==1,"Owner receiver destruction missing");
    }
    {
        unsigned destroyed=0;auto source=std::make_unique<Flat>(1,destroyed);source->brokenMain=true;
        std::vector<PluginProgramVoices::Receiver> receivers;receivers.push_back({1,std::move(source)});auto groupStorage=std::make_unique<PluginProgramVoices>(std::move(receivers));auto &group=*groupStorage;
        check(group.activate(1) && group.noteOn(1,1,440,1),"Missing main bus setup failed");std::array<float,16> out{},bus{};out.fill(1);
        check(!group.render(out.data(),8) && group.takeProcessingError() && !group.copyOutputBus(0,bus.data(),8),"Missing main bus fell back to aggregate audio");
        for(float value:out)check(value==0,"Missing main bus leaked partially mixed audio");group.silence();group.stopProcessing();
    }
    for(bool infinite:{false,true}){
        unsigned destroyed=0;auto source=std::make_unique<Flat>(1,destroyed);source->tail=std::nullopt;
        if(infinite)source->tail=UINT32_MAX;
        std::vector<PluginProgramVoices::Receiver> sources;sources.push_back({1,std::move(source)});auto groupStorage=std::make_unique<PluginProgramVoices>(std::move(sources));auto &group=*groupStorage;
        check(group.activate(1) && group.noteOn(1,1,440,1) && group.retire(1) && group.noteOff(1),"Unknown tail setup failed");
        std::array<float,512> out{};for(unsigned n=0;n<100;++n)check(group.render(out.data(),256),"Unknown tail render failed");
        check(!group.finished(1) && !destroyed,"Unknown tail was guessed/truncated");group.silence();group.stopProcessing();check(bool(group.extractFinished(1)),"Explicit Stop could not reclaim unknown tail");
    }
    {
        unsigned destroyed=0;auto source=std::make_unique<Flat>(1,destroyed);auto *raw=source.get();
        std::vector<PluginProgramVoices::Receiver> sources;sources.push_back({1,std::move(source)});auto groupStorage=std::make_unique<PluginProgramVoices>(std::move(sources));auto &group=*groupStorage;check(group.activate(1),"Capacity receiver failed");
        cw::probe::Allocations allocations;
        {cw::probe::enter(&allocations);struct Leave {~Leave(){cw::probe::leave();}} leave;
        for(unsigned n=1;n<=PluginProgramVoices::maxVoices;++n)check(group.noteOn(1,n,440,1),"Valid voice capacity rejected");
        check(!group.noteOn(1,99999,440,1) && raw->held==PluginProgramVoices::maxVoices,"Capacity rejection changed native voices");
        for(unsigned n=1;n<=PluginProgramVoices::maxVoices;++n)check(group.noteOff(n),"Full capacity Note Off lost");
        std::array<float,32> out{};check(group.retire(1) && group.render(out.data(),8) && group.finished(1),"Full capacity receiver did not retire");group.stopProcessing();
        }
        check(!allocations.allocations && !allocations.deallocations,"Program voice kernel allocated/freed during bounded audio operations");
        std::cout<<"PROGRAM_VOICE_KERNEL fullCapacity="<<PluginProgramVoices::maxVoices<<" hotNewDelete=0\n";
    }
    {
        bool rejected=false;try{PluginProgramVoices empty({});}catch(const std::exception &){rejected=true;}check(rejected,"Empty receiver group accepted");
        std::vector<PluginProgramVoices::Receiver> missing;missing.push_back({1,{}});rejected=false;
        try{PluginProgramVoices invalid(std::move(missing));}catch(const std::exception &){rejected=true;}check(rejected,"Null receiver accepted");
        unsigned destroyed=0;std::vector<PluginProgramVoices::Receiver> duplicate;duplicate.push_back({7,std::make_unique<Flat>(1,destroyed)});duplicate.push_back({7,std::make_unique<Flat>(2,destroyed)});rejected=false;
        try{PluginProgramVoices invalid(std::move(duplicate));}catch(const std::exception &){rejected=true;}check(rejected && destroyed==2,"Duplicate identities accepted or leaked receivers");
    }
    {
        unsigned destroyed=0;std::vector<PluginProgramVoices::Receiver> initial;
        initial.push_back({1,std::make_unique<Flat>(1,destroyed)});auto groupStorage=std::make_unique<PluginProgramVoices>(std::move(initial));auto &group=*groupStorage;
        check(group.activate(1) && group.noteOn(1,1,431,1),"Admission baseline note failed");
        auto candidate=group.prepareReceiver({65,std::make_unique<Flat>(2,destroyed)});
        bool rejected=false;try{candidate->takeRetired();}catch(const std::exception &){rejected=true;}check(rejected,"Unacknowledged candidate reclaimed");
        std::vector<PluginProgramVoices::Receiver> otherInitial;otherInitial.push_back({100,std::make_unique<Flat>(3,destroyed)});auto otherStorage=std::make_unique<PluginProgramVoices>(std::move(otherInitial));auto &other=*otherStorage;
        check(!other.adoptReceiver(*candidate),"Candidate accepted by a different receiver group");
        for(unsigned key=2;key<=64;++key){auto next=group.prepareReceiver({key,std::make_unique<Flat>(1,destroyed)});check(group.adoptReceiver(*next) && !next->takeRetired(),"Valid reserved receiver capacity rejected");}
        auto duplicate=group.prepareReceiver({1,std::make_unique<Flat>(9,destroyed)});
        const auto before=destroyed;bool fullAccepted=false,reused=false;cw::probe::Allocations allocations;std::array<float,16> output{},main{};
        {cw::probe::enter(&allocations);struct Leave {~Leave(){cw::probe::leave();}} leave;
            check(!group.adoptReceiver(*duplicate),"Duplicate active receiver replaced a held note");
            fullAccepted=group.adoptReceiver(*candidate);
            check(group.render(output.data(),8) && group.copyOutputBus(0,main.data(),8),"Capacity refusal broke running audio");
            for(float value:main)check(value==1,"Capacity refusal changed an existing voice");
            check(group.retire(2),"Inactive epoch could not retire");reused=group.adoptReceiver(*candidate);
            check(group.activate(65) && group.noteOn(65,2,445,1),"Reused slot did not accept new note");
            check(group.render(output.data(),8) && group.copyOutputBus(0,main.data(),8),"Reused epoch render failed");
            for(float value:main)check(value==3,"Slot reuse changed the held original voice");
        }
        check(!fullAccepted && reused && destroyed==before && !allocations.allocations && !allocations.deallocations,"Receiver refusal/reuse allocated, freed or stole a live slot");
        bool wrongOwner=false;std::thread wrong([&]{try{candidate->takeRetired();}catch(const std::exception &){wrongOwner=true;}});wrong.join();check(wrongOwner,"Retired receiver reclaimed on wrong control owner");
        auto retired=candidate->takeRetired();check(bool(retired) && destroyed==before,"Retired SDK object destroyed before acknowledgement");retired.reset();check(destroyed==before+1,"Control-owner receiver reclamation missing");
        auto late=std::make_unique<Flat>(1,destroyed);late->latency=1;PluginProgramVoices::Receiver lateRequest{200,std::move(late)};rejected=false;
        try{group.prepareReceiver(std::move(lateRequest));}catch(const std::exception &){rejected=true;}check(rejected && lateRequest.instrument,"Latency refusal consumed the candidate SDK object");
        auto badPort=std::make_unique<Flat>(1,destroyed);badPort->alternatePort=true;PluginProgramVoices::Receiver portRequest{201,std::move(badPort)};rejected=false;
        try{group.prepareReceiver(std::move(portRequest));}catch(const std::exception &){rejected=true;}check(rejected && portRequest.instrument,"Output-identity refusal consumed the candidate");
        PluginProgramVoices::Receiver wrongRequest{202,std::make_unique<Flat>(1,destroyed)};wrongOwner=false;
        std::thread wrongPrepare([&]{try{group.prepareReceiver(std::move(wrongRequest));}catch(const std::exception &){wrongOwner=true;}});wrongPrepare.join();check(wrongOwner && wrongRequest.instrument,"Wrong-owner preparation consumed an SDK object");
        check(group.heldVoices()==2 && !group.takeProcessingError(),"Invalid preparation poisoned existing voices");group.silence();group.stopProcessing();
        std::cout<<"LIVE_RECEIVER_ADMISSION capacity=64 reuse=1 hotNewDelete=0 ownerReclaim=1\n";
    }
    {
        unsigned destroyed=0;std::vector<PluginProgramVoices::Receiver> initial;initial.push_back({1,std::make_unique<Flat>(1,destroyed)});auto groupStorage=std::make_unique<PluginProgramVoices>(std::move(initial));auto &group=*groupStorage;
        std::atomic<bool> ready=false,done=false,failed=false;std::exception_ptr error;std::atomic<unsigned> renders=0;
        std::thread audio([&]{try{check(group.activate(1) && group.noteOn(1,1,431,1),"Concurrent preparation baseline failed");ready.store(true,std::memory_order_release);std::array<float,64> out{},main{};
            while(!done.load(std::memory_order_acquire)){check(group.render(out.data(),32) && group.copyOutputBus(0,main.data(),32),"Concurrent preparation disrupted render");for(float value:main)check(value==1,"Preparing a cold receiver changed active audio");renders.fetch_add(1,std::memory_order_relaxed);}group.stopProcessing();
        }catch(...){error=std::current_exception();failed=true;ready=true;}});
        while(!ready.load(std::memory_order_acquire))std::this_thread::yield();
        if(!failed.load())for(unsigned i=0;i<100;++i){auto candidate=group.prepareReceiver({i+2,std::make_unique<Flat>(2,destroyed)});check(bool(candidate),"Concurrent cold preparation failed");}
        done.store(true,std::memory_order_release);audio.join();if(error)std::rethrow_exception(error);check(renders.load()>0,"Concurrent preparation test did not render");
        std::cout<<"LIVE_RECEIVER_PREPARATION coldCandidates=100 activeRenders="<<renders.load()<<'\n';
    }
    {
        using Queue=PluginProgramAdmissionQueue;unsigned destroyed=0;std::vector<PluginProgramVoices::Receiver> initial,foreign;
        initial.push_back({1,std::make_unique<Flat>(1,destroyed)});foreign.push_back({100,std::make_unique<Flat>(2,destroyed)});
        auto groupStorage=std::make_unique<PluginProgramVoices>(std::move(initial));auto &group=*groupStorage;auto otherStorage=std::make_unique<PluginProgramVoices>(std::move(foreign));auto &other=*otherStorage;Queue queue;
        check(group.activate(1) && group.noteOn(1,1,431,1),"Admission queue baseline failed");
        std::array<Queue::Token,Queue::capacity> tokens{};
        for(unsigned i=0;i<Queue::capacity;++i){auto candidate=group.prepareReceiver({i+2,std::make_unique<Flat>(2,destroyed)});auto token=queue.submit(candidate,{9,2},i);check(token && !candidate,"Queue did not take submitted ownership");tokens[i]=*token;}
        auto extra=group.prepareReceiver({99,std::make_unique<Flat>(2,destroyed)});check(!queue.submit(extra,{9,2},0) && extra && !queue.take(),"Queue overflow/unconsumed request lost ownership");
        check(queue.processOne(group)->outcome==Queue::Outcome::Accepted && !queue.cancel(tokens[0]),"Committed request was cancelled retroactively");
        check(!queue.take() && !queue.processOne(group) && !queue.acknowledge({999,1}),"Unacknowledged routing allowed reclamation, another swap or a wrong acknowledgement");
        check(queue.acknowledge(tokens[0]),"Accepted routing acknowledgement failed");
        check(queue.cancel(tokens[1]) && queue.processOne(group)->outcome==Queue::Outcome::Cancelled && queue.acknowledge(tokens[1]),"Queued cancellation failed");
        check(queue.processOne(other)->outcome==Queue::Outcome::Refused && queue.acknowledge(tokens[2]),"Wrong-group request was admitted");const auto generation=queue.invalidate();
        const auto before=destroyed;cw::probe::Allocations allocations;
        {cw::probe::enter(&allocations);struct Leave {~Leave(){cw::probe::leave();}} leave;for(unsigned i=3;i<Queue::capacity;++i){auto result=queue.processOne(group);check(result && result->outcome==Queue::Outcome::Stale && queue.acknowledge(result->token),"Stale generation reached the audio group");}check(!queue.processOne(group),"Processed request was delivered twice");}
        check(!allocations.allocations && !allocations.deallocations && destroyed==before && !queue.submit(extra,{9,2},0),"Pending acknowledgements released capacity or destroyed SDK objects on audio");
        std::unique_ptr<PluginProgramVoices::PreparedReceiver> retry;
        for(unsigned i=0;i<Queue::capacity;++i){auto result=queue.take();check(result && result->completion.token==tokens[i] && result->completion.receiverKey==i+2 && result->completion.program==i && result->envelope,"Result order or identity was lost");if(i==0)check(result->completion.outcome==Queue::Outcome::Accepted && !result->envelope->takeRetired(),"Invalidation rewrote an already accepted result");if(i==2)retry=std::move(result->envelope);}
        check(!queue.take() && !queue.outstanding(),"Queue did not drain all acknowledgements");auto retryToken=queue.submit(retry,{9,2},2);check(retryToken && retryToken->generation==generation && queue.processOne(group)->outcome==Queue::Outcome::Accepted && queue.acknowledge(*retryToken),"Rejected candidate could not be retried without reloading");auto retried=queue.take();check(retried && retried->completion.token==*retryToken,"Retry acknowledgement missing");
        bool rejected=false;std::thread wrong([&]{try{queue.submit(extra,{9,2},0);}catch(const std::exception &){rejected=true;}});wrong.join();check(rejected && extra,"Wrong queue owner consumed an SDK envelope");
        std::array<float,16> out{},main{};check(group.render(out.data(),8) && group.copyOutputBus(0,main.data(),8),"Queue rejection disrupted running voices");for(float value:main)check(value==1,"Cancelled/stale/refused request changed the sounding preset");group.silence();group.stopProcessing();
        std::cout<<"PROGRAM_ADMISSION_QUEUE capacity=8 FIFO=1 cancel=1 stale=1 refusalRetry=1 retainedOwnership=1\n";
    }
    {
        using Queue=PluginProgramAdmissionQueue;constexpr unsigned total=512;unsigned destroyed=0;std::vector<PluginProgramVoices::Receiver> initial;
        initial.push_back({1,std::make_unique<Flat>(1,destroyed)});auto groupStorage=std::make_unique<PluginProgramVoices>(std::move(initial));auto &group=*groupStorage;Queue queue;
        std::atomic<bool> ready=false,done=false,failed=false;std::exception_ptr error;cw::probe::Allocations allocations;unsigned accepted=0;
        std::jthread audio([&](std::stop_token stop){try{check(group.activate(1) && group.noteOn(1,1,431,1),"Concurrent queue baseline failed");ready.store(true,std::memory_order_release);std::array<float,32> out{},main{};
            {cw::probe::enter(&allocations);struct Leave {~Leave(){cw::probe::leave();}} leave;
            while(!done.load(std::memory_order_acquire) && !stop.stop_requested()){
                if(auto result=queue.processOne(group)){check(result->outcome==Queue::Outcome::Accepted && result->receiverKey==accepted+2,"Concurrent queue reordered or rejected a valid request");++accepted;check(group.retire(result->receiverKey),"New inactive receiver could not retire");check(queue.acknowledge(result->token),"Concurrent routing acknowledgement failed");}
                check(group.render(out.data(),16) && group.copyOutputBus(0,main.data(),16),"Concurrent queue stopped active rendering");for(float value:main)check(value==1,"Concurrent queue changed the held original voice");
            }}group.stopProcessing();
        }catch(...){error=std::current_exception();failed.store(true,std::memory_order_release);ready=true;}});
        while(!ready.load(std::memory_order_acquire))std::this_thread::yield();unsigned submitted=0,collected=0;std::unique_ptr<PluginProgramVoices::PreparedReceiver> pending;
        while(collected<total && !failed.load(std::memory_order_acquire)){
            if(submitted<total){if(!pending)pending=group.prepareReceiver({submitted+2,std::make_unique<Flat>(2,destroyed)});if(queue.submit(pending,{9,2},submitted%128))++submitted;}
            if(auto result=queue.take()){check(result->completion.token.id==collected+1 && result->completion.outcome==Queue::Outcome::Accepted,"Concurrent acknowledgement order lost");auto retired=result->envelope->takeRetired();retired.reset();++collected;}else std::this_thread::yield();
        }
        done.store(true,std::memory_order_release);audio.join();if(error)std::rethrow_exception(error);
        check(submitted==total && collected==total && accepted==total && !queue.outstanding() && !allocations.allocations && !allocations.deallocations,"Concurrent queue lost work, leaked ownership or allocated/freed on audio");
        std::cout<<"PROGRAM_ADMISSION_QUEUE_CONCURRENT submitted=512 accepted=512 acknowledged=512 hotNewDelete=0\n";
    }
    {
        using Queue=PluginProgramAdmissionQueue;unsigned destroyed=0;auto previous=std::make_unique<Flat>(1,destroyed);auto *route=previous.get();
        std::vector<PluginProgramVoices::Receiver> initial;initial.push_back({1,std::move(previous)});initial.push_back({2,std::make_unique<Flat>(2,destroyed)});
        auto group=std::make_unique<PluginProgramVoices>(std::move(initial));check(group->activate(1) && group->noteOn(1,1,431,1) && group->retire(1) && group->noteOff(1),"Routing-ack old receiver setup failed");
        std::array<float,16> output{};check(group->render(output.data(),8) && group->finished(1) && group->activate(2) && group->noteOn(2,2,445,1),"Routing-ack receiver did not finish");group->stopProcessing();
        Queue queue;auto candidate=group->prepareReceiver({3,std::make_unique<Flat>(3,destroyed)});check(bool(queue.submit(candidate,{9,2},0)),"Routing-ack submission failed");
        std::atomic<Flat *> routingPointer{route};std::atomic<bool> dispatched=false,controlChecked=false,failed=false;std::exception_ptr failure;cw::probe::Allocations allocations;
        std::jthread audio([&](std::stop_token stop){try{
            std::optional<Queue::Completion> result;
            {cw::probe::enter(&allocations);struct Leave {~Leave(){cw::probe::leave();}} leave;result=queue.processOne(*group);}
            check(result && result->retiredKey==1,"Routing-ack did not replace the finished receiver");dispatched.store(true,std::memory_order_release);
            while(!controlChecked.load(std::memory_order_acquire) && !stop.stop_requested())std::this_thread::yield();
            if(stop.stop_requested())return;
            check(routingPointer.load()->amplitude==1,"Old routing pointer was reclaimed before removal");
            routingPointer.store(nullptr,std::memory_order_release);
            {cw::probe::enter(&allocations);struct Leave {~Leave(){cw::probe::leave();}} leave;check(queue.acknowledge(result->token),"Routing-ack commit failed");}
            std::array<float,16> out{},main{};check(group->render(out.data(),8) && group->copyOutputBus(0,main.data(),8),"Routing-ack interrupted another receiver");for(float value:main)check(value==2,"Routing cleanup changed another held source");group->stopProcessing();
        }catch(...){failure=std::current_exception();failed=true;dispatched=true;}});
        while(!dispatched.load(std::memory_order_acquire))std::this_thread::yield();
        auto early=queue.take();check(!early && !destroyed,"Control owner reclaimed before processing-side routing cleanup");
        queue.invalidate();controlChecked.store(true,std::memory_order_release);
        std::optional<Queue::Result> result;while(!result && !failed.load(std::memory_order_acquire)){result=queue.take();if(!result)std::this_thread::yield();}
        if(result){check(!routingPointer.load(std::memory_order_acquire) && result->completion.outcome==Queue::Outcome::Accepted,"Invalidation rewrote committed result or bypassed routing acknowledgement");auto retired=result->envelope->takeRetired();check(bool(retired),"Acknowledged receiver was not returned");retired.reset();}
        audio.join();if(failure)std::rethrow_exception(failure);check(destroyed==1 && !queue.outstanding() && !allocations.allocations && !allocations.deallocations,"Routing-ack lifetime/processing allocation invariant failed");
        std::cout<<"PROGRAM_ADMISSION_ROUTING_ACK oldPointerClearedBeforeReclaim=1 otherHeldSourcePreserved=1 hotNewDelete=0\n";
    }
    std::cout<<"PASS preset receiver audio: native/isolated old voices, same-key microtones, independent pitch, unequal latencies, release tails, multiple buses, retention, errors and control-owner reclaim\n";return 0;
}catch(const std::exception &e){std::cerr<<e.what()<<'\n';return 1;}}
