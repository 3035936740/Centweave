// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "plugins/PluginRenderPipeline.h"
#include "platform/windows/RealtimeScheduling.h"
#include <algorithm>
#include <array>
#include <cstring>
#include <stdexcept>
#include <thread>
#include <chrono>
#include <cmath>
#include <iostream>
namespace cw {
struct PluginRenderPipeline::Impl {
    static constexpr unsigned capacity=64;
    const unsigned latency,ringFrames;
    struct Job {worker::Wire wire;std::uint64_t due=0,enqueued=0;std::array<std::array<float,512>,17> output{};};
    PluginWorkerAudioClient &client;
    const std::thread::id owner=std::this_thread::get_id();
    std::array<Job,capacity> jobs{};Job partial{};
    std::array<std::vector<float>,17> ring;
    std::array<std::array<float,512>,16> last{};
    std::vector<unsigned char> ready;
    std::array<float,512> result{},bus{};
    std::uint64_t clock=0;unsigned lastFrames=0;
    // Device callback publishes jobs; dispatcher publishes completed audio. A slot
    // is not reusable until the callback has copied all buses into the delay ring.
    std::atomic<std::uint64_t> written{0},completed{0},consumed{0};
    std::atomic<bool> finishing{false},workerFailed{false};
    std::atomic<std::uint64_t> maxRoundTripNs{0},maxQueueNs{0},flightStamp{0};
    std::atomic<bool> failureLatched{false};
    std::uint64_t failureClock=0,failureDue=0,failureQueued=0,failureRoundTripNs=0;Failure latchedFailure=Failure::None;
    HANDLE wake=nullptr;std::thread dispatcher;Failure failure=Failure::None;
    explicit Impl(PluginWorkerAudioClient &c,unsigned delay):latency(delay),ringFrames(delay+512),client(c){
        if(delay<512 || delay>32768 || delay%256)throw std::invalid_argument("Invalid bridge latency");
        ready.assign(ringFrames,0);for(auto &page:ring)page.assign(ringFrames*2,0);
        partial.wire.frames=0;wake=CreateEventW(nullptr,FALSE,FALSE,nullptr);
        if(!wake)throw std::runtime_error("Bridge dispatcher event failed");
        try{dispatcher=std::thread([this]{dispatch();});}catch(...){CloseHandle(wake);throw;}
    }
    ~Impl(){finishing.store(true,std::memory_order_release);SetEvent(wake);dispatcher.join();CloseHandle(wake);}
    static std::uint64_t nowNs() noexcept {return std::uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch()).count());}
    void captureFailure(){
        if(failure==Failure::None || failureLatched.load(std::memory_order_relaxed))return;
        const auto read=consumed.load(std::memory_order_relaxed),write=written.load(std::memory_order_acquire);
        failureClock=clock;failureQueued=write-read;failureDue=read!=write?jobs[read%capacity].due:0;latchedFailure=failure;
        if(const auto stamp=flightStamp.load(std::memory_order_acquire))failureRoundTripNs=nowNs()-stamp;
        failureLatched.store(true,std::memory_order_release);
    }
    void dispatch() noexcept {
        RealtimeScheduling scheduling;std::uint64_t next=0;
        for(;;){
            if(finishing.load(std::memory_order_acquire))return;
            if(next==written.load(std::memory_order_acquire)){
                if(WaitForSingleObject(wake,INFINITE)!=WAIT_OBJECT_0){workerFailed.store(true,std::memory_order_release);return;}
                continue;
            }
            auto &job=jobs[next%capacity];
            const auto begin=nowNs();maxQueueNs.store(std::max(maxQueueNs.load(std::memory_order_relaxed),begin-job.enqueued),std::memory_order_relaxed);
            flightStamp.store(begin,std::memory_order_release);
            if(!client.submit(job.wire)){workerFailed.store(true,std::memory_order_release);return;}
            std::uint32_t voices=0;
            for(;;){
                if(finishing.load(std::memory_order_acquire))return;
                const auto status=client.wait(job.output[0].data(),voices,5);
                if(status==PluginWorkerAudioClient::Result::Failed){workerFailed.store(true,std::memory_order_release);return;}
                if(status==PluginWorkerAudioClient::Result::Ready)break;
            }
            maxRoundTripNs.store(std::max(maxRoundTripNs.load(std::memory_order_relaxed),nowNs()-begin),std::memory_order_relaxed);
            flightStamp.store(0,std::memory_order_release);
            for(std::size_t output=0;output<client.outputBusInfo().size();++output)
                if(!client.copyOutputBus(output,job.output[output+1].data(),job.wire.frames)){workerFailed.store(true,std::memory_order_release);return;}
            ++next;completed.store(next,std::memory_order_release);
        }
    }
    void flushPartial(){
        if(!partial.wire.frames)return;
        const auto write=written.load(std::memory_order_relaxed);
        if(write-consumed.load(std::memory_order_acquire)==capacity){failure=Failure::QueueOverflow;return;}
        auto &job=jobs[write%capacity];auto &w=job.wire;const auto &r=partial.wire;
        w.frames=r.frames;w.eventCount=r.eventCount;std::copy_n(r.events.begin(),w.eventCount,w.events.begin());std::copy_n(r.input.begin(),w.frames*2,w.input.begin());
        w.bpm=r.bpm;w.beat=r.beat;w.tempoIncrement=r.tempoIncrement;w.loopBegin=r.loopBegin;w.loopEnd=r.loopEnd;w.projectFrame=r.projectFrame;
        w.numerator=r.numerator;w.denominator=r.denominator;w.playing=r.playing;w.looping=r.looping;w.touchGuard=r.touchGuard;
        w.clockFrame=r.clockFrame;w.clockFrames=r.clockFrames;w.clockStamp=r.clockStamp;w.clockRate=r.clockRate;job.due=partial.due;job.enqueued=nowNs();
        partial.wire.frames=0;partial.wire.eventCount=0;written.store(write+1,std::memory_order_release);SetEvent(wake);
    }
    void assemble(const worker::Wire &r){
        unsigned cursor=0;
        while(cursor<r.frames && failure==Failure::None){
            auto &w=partial.wire;const double bpm=r.bpm+r.tempoIncrement*cursor;
            const double beat=r.beat+(r.bpm*cursor+.5*r.tempoIncrement*cursor*cursor)/(60*r.rate);
            const auto frame=r.projectFrame+cursor;
            const double expectedBeat=w.beat+(w.bpm*w.frames+.5*w.tempoIncrement*w.frames*w.frames)/(60*r.rate);
            const bool compatible=w.frames && std::abs(w.bpm+w.tempoIncrement*w.frames-bpm)<1e-9 && std::abs(expectedBeat-beat)<1e-8 && std::abs(w.tempoIncrement-r.tempoIncrement)<1e-12 && w.projectFrame+w.frames==frame && w.numerator==r.numerator && w.denominator==r.denominator && w.playing==r.playing && w.looping==r.looping && w.loopBegin==r.loopBegin && w.loopEnd==r.loopEnd && w.touchGuard==r.touchGuard;
            if(w.frames && !compatible){flushPartial();if(failure!=Failure::None)return;}
            if(!w.frames){w.bpm=bpm;w.beat=beat;w.tempoIncrement=r.tempoIncrement;w.projectFrame=frame;w.rate=r.rate;w.numerator=r.numerator;w.denominator=r.denominator;w.playing=r.playing;w.looping=r.looping;w.touchGuard=r.touchGuard;w.loopBegin=r.loopBegin;w.loopEnd=r.loopEnd;w.eventCount=0;partial.due=clock+cursor+latency;}
            w.clockFrame=r.clockFrame;w.clockFrames=r.clockFrames;w.clockStamp=r.clockStamp;w.clockRate=r.clockRate;
            unsigned take=std::min(256-w.frames,r.frames-cursor),events=0;
            for(unsigned i=0;i<r.eventCount;++i)if(r.events[i].offset>=cursor && r.events[i].offset<cursor+take)++events;
            if(w.eventCount+events>w.events.size()){flushPartial();continue;}
            std::copy_n(r.input.begin()+cursor*2,take*2,w.input.begin()+w.frames*2);
            for(unsigned i=0;i<r.eventCount;++i)if(r.events[i].offset>=cursor && r.events[i].offset<cursor+take){auto event=r.events[i];event.offset=event.offset-cursor+w.frames;w.events[w.eventCount++]=event;}
            w.frames+=take;cursor+=take;if(w.frames==256)flushPartial();
        }
    }
    void pump(){
        if(workerFailed.load(std::memory_order_acquire)){failure=Failure::WorkerFailure;return;}
        auto read=consumed.load(std::memory_order_relaxed);
        const auto end=completed.load(std::memory_order_acquire);
        while(read!=end){
                auto &job=jobs[read%capacity];if(clock>job.due){failure=Failure::DeadlineMiss;return;}
                for(unsigned frame=0;frame<job.wire.frames;++frame){auto slot=(job.due+frame)%ringFrames;ready[slot]=true;ring[0][slot*2]=job.output[0][frame*2];ring[0][slot*2+1]=job.output[0][frame*2+1];}
                for(std::size_t output=0;output<client.outputBusInfo().size();++output){
                    for(unsigned frame=0;frame<job.wire.frames;++frame){auto slot=(job.due+frame)%ringFrames;ring[output+1][slot*2]=job.output[output+1][frame*2];ring[output+1][slot*2+1]=job.output[output+1][frame*2+1];}
                }
                ++read;consumed.store(read,std::memory_order_release);
        }
    }
};
PluginRenderPipeline::PluginRenderPipeline(PluginWorkerAudioClient &client,std::uint32_t latency):impl_(std::make_unique<Impl>(client,latency)){}
PluginRenderPipeline::~PluginRenderPipeline()=default;
PluginRenderPipeline::Failure PluginRenderPipeline::failureReason() const{return impl_->failure;}
std::uint32_t PluginRenderPipeline::latencyFrames() const{return impl_->latency;}
std::uint64_t PluginRenderPipeline::completedJobs() const{return impl_->completed.load(std::memory_order_acquire);}
IsolatedDiagnostics PluginRenderPipeline::diagnostics() const {
    const auto &p=*impl_;IsolatedDiagnostics result;result.bridgeFrames=p.latency;
    const auto read=p.consumed.load(std::memory_order_acquire);result.completed=p.completed.load(std::memory_order_acquire);result.submitted=p.written.load(std::memory_order_acquire);result.pending=result.submitted-read;
    result.maxRoundTripNs=p.maxRoundTripNs.load(std::memory_order_relaxed);result.maxQueueNs=p.maxQueueNs.load(std::memory_order_relaxed);
    if(p.failureLatched.load(std::memory_order_acquire)){result.failureLatched=true;result.failureClock=p.failureClock;result.failureDue=p.failureDue;result.failureQueued=p.failureQueued;result.failureRoundTripNs=p.failureRoundTripNs;result.failure=static_cast<std::uint32_t>(p.latchedFailure);}
    return result;
}
std::uint32_t PluginRenderPipeline::latencyForDevice(std::uint32_t requested,std::uint32_t native,double nativeRate,double rate){
    if(!requested || !native || !std::isfinite(nativeRate) || !std::isfinite(rate) || nativeRate<8000 || nativeRate>384000 || rate<8000 || rate>384000)throw std::invalid_argument("Invalid bridge device timing");
    // Two device service periods plus one packet assembly quantum. Do not confuse
    // native-rate frames with engine-rate frames or silently cap an unsupported budget.
    const double period=std::max(double(requested),std::ceil(native*rate/nativeRate));
    const double frames=std::max(512.,std::ceil((2*period+256)/256)*256);
    if(frames>32768)throw std::invalid_argument("Bridge device timing exceeds supported budget");
    return static_cast<std::uint32_t>(frames);
}
bool PluginRenderPipeline::drainAndReset(std::uint32_t timeoutMs){
    auto &p=*impl_;
    struct Capture {Impl &p;~Capture(){p.captureFailure();}} capture{p};
    if(std::this_thread::get_id()!=p.owner)throw std::runtime_error("Pipeline drain requires owner thread");
    if(timeoutMs<10 || timeoutMs>60000)throw std::runtime_error("Invalid pipeline drain timeout");
    p.lastFrames=0;if(p.failure!=Failure::None)return false;
    const auto deadline=std::chrono::steady_clock::now()+std::chrono::milliseconds(timeoutMs);
    p.flushPartial();if(p.failure!=Failure::None)return false;
    while(p.completed.load(std::memory_order_acquire)!=p.written.load(std::memory_order_acquire)){
        if(p.workerFailed.load(std::memory_order_acquire)){p.failure=Failure::WorkerFailure;return false;}
        if(std::chrono::steady_clock::now()>=deadline){p.failure=Failure::DrainTimeout;return false;}
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    p.consumed.store(p.completed.load(std::memory_order_acquire),std::memory_order_release);
    try{p.client.stopRemoteProcessing();}catch(...){p.failure=Failure::WorkerFailure;throw;}
    p.clock=0;std::fill(p.ready.begin(),p.ready.end(),0);for(auto &page:p.ring)std::fill(page.begin(),page.end(),0);for(auto &page:p.last)page.fill(0);
    return true;
}
bool PluginRenderPipeline::process(const worker::Wire &request,float *stereo){
    auto &p=*impl_;p.lastFrames=0;
    struct Capture {Impl &p;~Capture(){p.captureFailure();}} capture{p};
    if(!stereo || request.frames<1 || request.frames>256 || request.eventCount>request.events.size()){p.failure=Failure::InvalidBlock;return false;}
    std::fill_n(stereo,request.frames*2,0.f);if(p.failure!=Failure::None)return false;
    if(!std::isfinite(request.rate) || request.rate<8000 || request.rate>384000 || request.projectFrame<0 || request.projectFrame>INT64_MAX-request.frames){p.failure=Failure::InvalidBlock;return false;}
    p.pump();if(p.failure!=Failure::None)return false;
    for(unsigned i=0;i<request.eventCount;++i)if(request.events[i].offset>=request.frames || (i && request.events[i].offset<request.events[i-1].offset)){p.failure=Failure::InvalidBlock;return false;}
    p.assemble(request);p.pump();if(p.failure!=Failure::None)return false;
    // Validate the entire output interval before publishing any of it.
    for(unsigned frame=0;frame<request.frames;++frame)if(p.clock+frame>=p.latency && !p.ready[(p.clock+frame)%p.ringFrames]){p.failure=Failure::DeadlineMiss;return false;}
    for(unsigned frame=0;frame<request.frames;++frame){auto slot=(p.clock+frame)%p.ringFrames;
        stereo[frame*2]=p.ring[0][slot*2];stereo[frame*2+1]=p.ring[0][slot*2+1];
        for(std::size_t output=0;output<p.client.outputBusInfo().size();++output){p.last[output][frame*2]=p.ring[output+1][slot*2];p.last[output][frame*2+1]=p.ring[output+1][slot*2+1];p.ring[output+1][slot*2]=p.ring[output+1][slot*2+1]=0;}
        p.ring[0][slot*2]=p.ring[0][slot*2+1]=0;p.ready[slot]=false;
    }
    p.clock+=request.frames;p.lastFrames=request.frames;return true;
}
bool PluginRenderPipeline::copyOutputBus(std::size_t bus,float *stereo,int frames) const{
    const auto &p=*impl_;if(!stereo || p.failure!=Failure::None || bus>=p.client.outputBusInfo().size() || frames<1 || unsigned(frames)>p.lastFrames)return false;
    std::copy_n(p.last[bus].begin(),frames*2,stereo);return true;
}
void probePluginRenderPipeline(const std::filesystem::path &exe,const std::filesystem::path &plugin,const std::filesystem::path &hangPlugin){
    auto check=[](bool value,const char *error){if(!value)throw std::runtime_error(error);};
    PluginWorkerAudioClient direct(exe,plugin),remote(exe,plugin);PluginRenderPipeline pipeline(remote);
    auto request=std::make_unique<worker::Wire>();request->tempoIncrement=0;request->looping=0;
    std::array<float,512> reference{},actual{},bus{};std::vector<float> expected,output;std::uint32_t voices=0;std::uint64_t frame=0;
    const unsigned sizes[]{17,111,64,256,32,193};
    for(unsigned block=0;block<60;++block){
        request->frames=sizes[block%6];request->projectFrame=frame;request->beat=frame*123./(60*48000);request->eventCount=block==0 || block==20?1:0;
        if(block==0)request->events[0]={7,1,3,440,.8};if(block==20)request->events[0]={7,2,5,0,0};
        check(direct.submit(*request),"Pipeline reference submit failed");const auto deadline=std::chrono::steady_clock::now()+std::chrono::seconds(5);
        while(direct.poll(reference.data(),voices)==PluginWorkerAudioClient::Result::Pending){check(std::chrono::steady_clock::now()<deadline,"Pipeline reference timeout");std::this_thread::sleep_for(std::chrono::milliseconds(1));}
        // Simulate spaced callbacks. No sleep/wait exists in pipeline.process.
        std::this_thread::sleep_for(std::chrono::milliseconds(3));
        check(pipeline.process(*request,actual.data()),"Pipeline deadline/processing failure");check(pipeline.copyOutputBus(0,bus.data(),request->frames),"Pipeline bus missing");
        for(unsigned i=0;i<request->frames*2;++i)check(std::abs(bus[i]-actual[i])<1e-7,"Pipeline bus timeline differs");
        expected.insert(expected.end(),reference.begin(),reference.begin()+request->frames*2);output.insert(output.end(),actual.begin(),actual.begin()+request->frames*2);frame+=request->frames;
    }
    double peak=0;for(std::size_t i=0;i<output.size();++i){const float wanted=i<1024?0:expected[i-1024];check(std::abs(output[i]-wanted)<1e-6,"Pipeline fixed latency audio mismatch");peak=std::max(peak,std::abs(double(output[i])));}check(peak>1e-5,"Pipeline silent");
    check(pipeline.drainAndReset(),"Pipeline drain failed");check(!pipeline.copyOutputBus(0,bus.data(),1),"Pipeline drain retained bus cache");
    request->frames=17;request->eventCount=1;request->events[0]={66,1,0,440,.8};check(pipeline.process(*request,actual.data()),"Pipeline resume failed");
    request->events[0]={66,2,0,0,0};check(pipeline.process(*request,actual.data()),"Pipeline queued note off failed");
    bool wrongThread=false;std::thread wrong([&]{try{pipeline.drainAndReset();}catch(const std::exception &){wrongThread=true;}});wrong.join();check(wrongThread,"Pipeline wrong-thread drain accepted");
    check(pipeline.drainAndReset(),"Pipeline queued drain failed");const auto snapshot=remote.saveProjectState();check(!snapshot.empty(),"Pipeline drained state capture failed");
    request->eventCount=0;check(remote.submit(*request),"Pipeline drained client not idle");const auto drainDeadline=std::chrono::steady_clock::now()+std::chrono::seconds(5);
    for(;;){const auto status=remote.poll(actual.data(),voices);check(status!=PluginWorkerAudioClient::Result::Failed,"Pipeline drained client failed");if(status==PluginWorkerAudioClient::Result::Ready)break;check(std::chrono::steady_clock::now()<drainDeadline,"Pipeline drained client timeout");std::this_thread::sleep_for(std::chrono::milliseconds(1));}
    check(voices==0,"Pipeline drain discarded queued note off");check(pipeline.drainAndReset(),"Pipeline second reset failed");
    // No callback spacing: bounded underflow must mute the whole block and latch failure.
    PluginWorkerAudioClient starved(exe,hangPlugin);PluginRenderPipeline rushed(starved);request->frames=256;request->eventCount=0;bool failed=false;
    for(unsigned i=0;i<100 && !failed;++i){actual.fill(1);failed=!rushed.process(*request,actual.data());}
    check(failed && rushed.failureReason()==PluginRenderPipeline::Failure::DeadlineMiss,"Pipeline missed deadline not detected");for(float sample:actual)check(sample==0,"Pipeline underrun not silent");check(!rushed.copyOutputBus(0,bus.data(),256),"Pipeline underrun stale bus");
    const auto diagnostics=rushed.diagnostics();check(diagnostics.failureLatched && diagnostics.failure==static_cast<unsigned>(PluginRenderPipeline::Failure::DeadlineMiss) && diagnostics.failureClock>=512 && diagnostics.failureQueued>0,"Pipeline deadline did not retain its diagnostic snapshot");
    {
        // Both jobs must complete while no device callback runs. The former
        // callback-driven pump could only submit one, so a burst built a backlog.
        PluginWorkerAudioClient burstClient(exe,plugin);PluginRenderPipeline burst(burstClient);
        request->frames=256;double burstPeak=0;
        for(unsigned pair=0;pair<20;++pair){
            for(unsigned part=0;part<2;++part){const unsigned block=pair*2+part;request->projectFrame=block*256;request->beat=block*256*123./(60*48000);request->eventCount=block==0?1:0;if(!block)request->events[0]={123,1,0,431,.7};
                check(burst.process(*request,actual.data()),"Back-to-back bridge callbacks failed");for(auto sample:actual)burstPeak=std::max(burstPeak,std::abs(double(sample)));}
            const auto deadline=std::chrono::steady_clock::now()+std::chrono::seconds(5);
            while(burst.completedJobs()<(pair+1)*2){check(std::chrono::steady_clock::now()<deadline,"Bridge cannot dispatch two queued packets without another device callback");std::this_thread::sleep_for(std::chrono::milliseconds(1));}
        }
        check(burstPeak>1e-5 && burst.latencyFrames()==512,"Burst bridge silent or concealed extra latency");check(burst.drainAndReset(),"Burst dispatcher failed to quiesce for control");
    }
    {
        PluginWorkerAudioClient hanging(exe,hangPlugin);PluginRenderPipeline blocked(hanging);request->frames=17;
        check(blocked.process(*request,actual.data()),"Pipeline hang drain submission failed");
        check(!blocked.drainAndReset(20) && blocked.failureReason()==PluginRenderPipeline::Failure::DrainTimeout,"Pipeline hang drain not bounded");
        check(!blocked.process(*request,actual.data()),"Pipeline timed-out drain resumed");for(unsigned i=0;i<request->frames*2;++i)check(actual[i]==0,"Pipeline failed drain not silent");
    }
    std::cout<<"Worker pipeline PASS: variable blocks, 512-frame delay, independent bus, bounded silent underrun, queued drain/state/stop\n";
}
}
