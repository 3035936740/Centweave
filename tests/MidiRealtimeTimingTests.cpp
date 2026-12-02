// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "core/MidiInputDispatch.h"
#include "core/Model.h"
#include "core/Paths.h"
#include "engine/AudioEngine.h"
#include "engine/AudioInputBridge.h"
#include "../tools/RealtimeAllocationTrace.h"
#include <sndfile.h>
#include <nlohmann/json.hpp>
#include <algorithm>
#include <cmath>
#include <fstream>
#include <iostream>
#include <numbers>
#include <vector>
using namespace cw;
using json=nlohmann::json;
namespace {
void require(bool ok,const char *message){if(!ok)throw std::runtime_error(message);}
struct TraceScope {
    explicit TraceScope(probe::Allocations &a){probe::enter(&a);}
    ~TraceScope(){probe::leave();}
};
constexpr std::uint64_t epoch=100000000000ULL;
std::uint64_t ns(double frames,unsigned rate){return epoch+std::uint64_t(std::llround(frames*1e9/rate));}
std::uint32_t packet(unsigned s,unsigned a,unsigned b=0){return s|(a<<8)|(b<<16);}
enum Action {OnA,OnB,BendB,VolumeZero,Volume,OnC,Pedal,OffHeld,OffB,PedalUp,OffC};
struct Event {
    std::uint32_t packed;
    unsigned frame;
    Action action;
    std::uint64_t source=0,arrival=0,due=0;
    bool delivered=false,executed=false;
};
// Oracle uses immediate events and an independently split renderer. It never
// calls MidiPerformance, raw input translation or the timestamped preview API.
void apply(AudioEngine &e,Action a){
    constexpr std::uint64_t A=(1ULL<<63)|1,B=A+1,C=A+2;
    switch(a){
    case OnA: require(e.previewNote(A,0,431,100./127,true,0),"Reference note A");break;
    case OnB: require(e.previewNote(B,0,431,90./127,true,1),"Reference note B");break;
    case BendB: require(e.previewPitch(B,0,431*std::exp2(100./1200)),"Reference bend");break;
    case VolumeZero: require(e.previewControlChange(0,0,7,0),"Reference volume zero");break;
    case Volume: require(e.previewControlChange(0,0,7,90),"Reference volume");break;
    case OnC: require(e.previewNote(C,0,564.707394928,80./127,true,0),"Reference note C");break;
    case Pedal: case OffHeld: break;
    case OffB: require(e.previewNote(B,0,431,0,false,1),"Reference off B");break;
    case PedalUp: require(e.previewNote(A,0,431,0,false,0),"Reference pedal release");break;
    case OffC: require(e.previewNote(C,0,564.707394928,0,false,0),"Reference off C");break;
    }
}
void devicePreviewScheduling(const std::filesystem::path &root,const std::filesystem::path &asset){
    constexpr unsigned rate=48000,frames=256,offset=128;
    constexpr std::uint64_t stallNs=50000000;
    DevicePreviewClock clock;
    const auto first=clock.next(epoch,frames,rate,stallNs);
    const auto second=clock.next(epoch+12000000,frames,rate,stallNs);
    const auto target=second.advanced(offset).ns;
    require(second.ns==first.advanced(frames).ns && target<epoch+12000000,
            "Fixture did not place MIDI in a gap between measured callbacks");

    auto document=demoDocument();
    document.patterns.front().notes.clear();
    auto &channel=document.channels.front();
    channel.kind="sampler";channel.asset=pathToUtf8(asset);
    channel.sampler.loop=true;
    channel.sampler.attack=channel.sampler.decay=channel.sampler.release=0;
    auto actual=std::make_unique<AudioEngine>();
    auto reference=std::make_unique<AudioEngine>();
    for(auto *engine:{actual.get(),reference.get()}){
        engine->prepare(document,root,rate);
        engine->setAuditionOnly(true);
    }
    std::array<double,128> keys{};keys[69]=431;
    actual->configureMidiInput(0,keys,MidiPerformance{},0);
    std::array<float,frames*2> a{},b{};
    require(actual->enqueueMidiInput({packet(144,69,100),0,target}),"Prequeued device note was rejected");
    AudioInputBridge duplex(*actual,rate,1);
    std::array<float,frames> input{};
    probe::Allocations heap;
    {
        TraceScope trace(heap);
        actual->processInputAt(nullptr,0,a.data(),frames,epoch,first);
    }
    require(actual->instrument(0)->logicalVoices()==0,"Prequeued device note sounded too early");
    reference->processInputAt(nullptr,0,b.data(),frames,epoch);
    {
        TraceScope trace(heap);
        duplex.process(input.data(),a.data(),frames,false,epoch+12000000,second);
    }
    reference->processInputAt(nullptr,0,b.data(),offset,epoch+12000000);
    apply(*reference,OnA);
    reference->processInputAt(nullptr,0,b.data()+2*offset,frames-offset,epoch+12000000);
    require(a==b && actual->instrument(0)->logicalVoices()==1 && !actual->midiInputTiming().late &&
            !heap.allocations && !heap.deallocations,"Continuous preview did not render at the exact sample");

    const auto resume=clock.next(epoch+100000000,frames,rate,stallNs);
    require(resume.ns==epoch+100000000,"Long device stall did not advance the preview clock");
    require(actual->enqueueMidiInput({packet(128,69),0,resume.ns-3000000}),"Delayed device release was rejected");
    actual->processInputAt(nullptr,0,a.data(),frames,resume.ns,resume);
    const auto result=actual->midiInputTiming();
    require(result.received==2 && result.dispatched==2 && result.late==1 && result.maxLatenessNs==3000000 &&
            actual->instrument(0)->logicalVoices()==0,"Real late release did not clamp, count and release");

    clock.reset();
    std::uint64_t next=epoch;
    for(unsigned i=0;i<4000;++i){
        const auto measured=epoch+std::uint64_t(std::llround(double(i)*frames*1e9/rate*1.0005));
        const auto block=clock.next(measured,frames,rate,stallNs);
        require(block.ns==next && block.ns<=measured && measured-block.ns<1500000,
                "Slewed playback clock lost continuity or accumulated drift");
        next=block.advanced(frames).ns;
    }
}

void deviceRecordingIntervals(const std::filesystem::path &root,const std::filesystem::path &asset){
    constexpr unsigned rate=48000,frames=256;
    const PreviewClockBlock rounding{epoch,1.5};
    require(rounding.advanced(1).advanced(0).ns==rounding.advanced(1).ns &&
            rounding.advanced(1).advanced(1).ns==rounding.advanced(2).ns,
            "Nested device splits accumulated rounding error");
    auto document=demoDocument();
    document.patterns.front().notes.clear();
    auto &channel=document.channels.front();
    channel.kind="sampler";channel.asset=pathToUtf8(asset);
    auto engine=std::make_unique<AudioEngine>();
    engine->prepare(document,root,rate);
    AudioInputBridge duplex(*engine,rate,1);
    std::array<float,frames> input{};
    std::array<float,frames*2> output{};
    DevicePreviewClock clock;
    const auto first=clock.next(epoch,frames,rate,50000000);
    const auto second=clock.next(epoch+50000,frames,rate,50000000);
    const auto startOfSecond=first.advanced(frames).ns;
    const auto roundsIntoSecond=startOfSecond-4000;
    const auto insideFirst=first.advanced(64).ns+5000;
    const auto insideSecond=second.advanced(83).ns+5000;
    engine->processInputAt(nullptr,0,output.data(),frames,epoch,first);
    require(engine->midiEventFrameAt(startOfSecond,false,true)==MidiRecordingClock::awaitingCallback &&
            engine->midiEventFrameAt(roundsIntoSecond,false,true)==MidiRecordingClock::awaitingCallback,
            "A recording timestamp at the unrendered boundary was accepted early");
    duplex.process(input.data(),output.data(),frames,false,epoch+50000,second);
    for(bool unfolded:{false,true}){
        require(engine->midiEventFrameAt(insideFirst,unfolded,true)==64 &&
                engine->midiEventFrameAt(startOfSecond,unfolded,true)==256 &&
                engine->midiEventFrameAt(roundsIntoSecond,unfolded,true)==256 &&
                engine->midiEventFrameAt(insideSecond,unfolded,true)==339,
                "Bursting device callbacks moved MIDI recording to the wrong samples");
        for(unsigned offset=0;offset<frames;++offset){
            require(engine->midiEventFrameAt(first.advanced(offset).ns,unfolded,true)==offset &&
                    engine->midiEventFrameAt(second.advanced(offset).ns,unfolded,true)==frames+offset,
                    "A rounded device sample timestamp moved when recording");
        }
    }
    const auto resumed=clock.next(epoch+100000000,frames,rate,50000000);
    duplex.process(input.data(),output.data(),frames,false,epoch+100000000,resumed);
    for(bool unfolded:{false,true}){
        require(engine->midiEventFrameAt(second.advanced(frames).ns-4000,unfolded,true)==MidiRecordingClock::callbackGap &&
                engine->midiEventFrameAt(second.advanced(frames).ns+5000,unfolded,true)==MidiRecordingClock::callbackGap &&
                engine->midiEventFrameAt(resumed.ns,unfolded,true)==512,
                "A stalled device did not preserve the MIDI recording gap");
    }
    engine->seek(0);
    engine->beginCountIn(1,1,64);
    const auto countIn=std::uint32_t(engine->countInRemaining());
    require(countIn>2 && countIn<rate,"Device recording count-in fixture is invalid");
    std::vector<float> split(std::size_t(countIn+frames)*2);
    const PreviewClockBlock countInClock{epoch+200000000,1e9/rate+.27};
    engine->processInputAt(nullptr,0,split.data(),countIn+frames,epoch+201000000,countInClock);
    const auto beatOne=countInClock.advanced(countIn).ns;
    for(bool unfolded:{false,true}){
        require(engine->midiEventFrameAt(beatOne-1,unfolded,true)==-2 &&
                engine->midiEventFrameAt(beatOne,unfolded,true)==0,
                "Device recording count-in moved the first musical sample");
    }
}


void deviceFractionalSplit(const std::filesystem::path &directory,const std::filesystem::path &asset){
    constexpr unsigned frames=256, split=1;
    struct Case {unsigned rate;std::uint64_t noteNs,releaseNs;unsigned noteFrame,releaseFrame;};
    // The timestamps straddle half-sample boundaries on opposite sides of
    // the fractional start of the second software block.
    constexpr Case cases[]{{44100,102041,873016,5,39},{48000,52083,739583,2,35},
                           {96000,26042,369792,3,36},{192000,18229,190104,3,36}};
    for(const auto &test:cases){
        auto document=demoDocument();
        document.patterns.front().notes.clear();
        auto &channel=document.channels.front();
        channel.kind="sampler";channel.asset=pathToUtf8(asset);
        channel.sampler.attack=channel.sampler.decay=channel.sampler.release=0;
        channel.sampler.sustain=1;
        DevicePreviewClock clock;
        const auto block=clock.next(epoch,frames,test.rate,50000000);
        const auto suffix=block.advanced(split);
        require(suffix.roundingRemainder!=0,"Fractional split fixture lost its fractional origin");
        auto unsplit=std::make_unique<AudioEngine>();
        auto splitEngine=std::make_unique<AudioEngine>();
        for(auto *engine:{unsplit.get(),splitEngine.get()}){
            engine->prepare(document,directory,test.rate);
            std::array<double,128> keys{};keys[69]=431;
            engine->configureMidiInput(0,keys,MidiPerformance{},0);
            require(engine->enqueueMidiInput({packet(144,69,100),0,epoch+test.noteNs}) &&
                    engine->enqueueMidiInput({packet(128,69),0,epoch+test.releaseNs}),
                    "Fractional split fixture rejected MIDI");
        }
        std::array<float,frames*2> reference{},actual{};
        probe::Allocations heap;
        {
            TraceScope trace(heap);
            unsplit->processInputAt(nullptr,0,reference.data(),frames,epoch,block);
            splitEngine->processInputAt(nullptr,0,actual.data(),split,epoch,block);
            splitEngine->processInputAt(nullptr,0,actual.data()+2*split,frames-split,suffix.ns,suffix);
        }
        require(std::any_of(reference.begin(),reference.end(),[](float v){return v!=0;}),
                "Fractional split fixture did not sound");
        require(actual==reference,"Fractional split changed the audition onset or release sample");
        for(bool unfolded:{false,true})for(auto *engine:{unsplit.get(),splitEngine.get()}){
            require(engine->midiEventFrameAt(epoch+test.noteNs,unfolded,true)==test.noteFrame &&
                    engine->midiEventFrameAt(epoch+test.releaseNs,unfolded,true)==test.releaseFrame,
                    "Fractional split moved a recorded MIDI event");
        }
        const auto timing=splitEngine->midiInputTiming();
        require(timing.received==2 && timing.dispatched==2 && !timing.late && !heap.allocations && !heap.deallocations,
                "Fractional split lost an event, counted it late, or allocated on the audio thread");
        std::cout<<"MIDI_FRACTIONAL_SPLIT rate="<<test.rate<<" onset="<<test.noteFrame
                 <<" release="<<test.releaseFrame<<" pcmEqual=1 hotNewDelete=0\n";
    }
}

void deviceRecordingHistorySmallBlocks(const std::filesystem::path &root,const std::filesystem::path &asset){
    auto document=demoDocument();
    document.patterns.front().notes.clear();
    auto &channel=document.channels.front();
    channel.kind="sampler";channel.asset=pathToUtf8(asset);
    constexpr unsigned frames=32,delayMs=100;
    for(unsigned rate:{192000u,384000u}){
        auto engine=std::make_unique<AudioEngine>();
        engine->prepare(document,root,rate);
        DevicePreviewClock clock;
        std::array<float,frames*2> output{};
        const auto blocks=rate*delayMs/(1000*frames);
        const auto pendingFrame=2*frames+13;
        const auto pendingStamp=ns(pendingFrame,rate);
        std::uint64_t noteStamp=0,releaseStamp=0;
        PreviewClockBlock last{};
        probe::Allocations heap;
        for(unsigned block=0;block<=blocks;++block){
            const auto measured=ns(block*frames,rate);
            const auto preview=clock.next(measured,frames,rate,50000000);
            if(block==0)noteStamp=preview.advanced(9).ns;
            if(block==2)releaseStamp=preview.advanced(13).ns;
            {
                TraceScope trace(heap);
                engine->processInputAt(nullptr,0,output.data(),frames,measured,preview);
            }
            if(block<=2)for(bool unfolded:{false,true}){
                const auto expected=block<2?MidiRecordingClock::awaitingCallback:std::int64_t(pendingFrame);
                require(engine->midiEventFrameAt(pendingStamp,unfolded,true)==expected &&
                        (block==2 || engine->midiEventFrameAt(pendingStamp,unfolded)==-1),
                        "An early MIDI poll lost or guessed a timestamp beyond a small device block");
            }
            last=preview;
        }
        for(bool unfolded:{false,true}){
            require(engine->midiEventFrameAt(noteStamp,unfolded,true)==9 &&
                    engine->midiEventFrameAt(releaseStamp,unfolded,true)==2*frames+13,
                    "Small device buffers evicted a MIDI timestamp during a 100-ms GUI delay");
        }
        require(!heap.allocations && !heap.deallocations,"MIDI history allocated on the audio callback");
        const auto gapStamp=last.advanced(3*frames).ns;
        for(bool unfolded:{false,true})
            require(engine->midiEventFrameAt(gapStamp,unfolded,true)==MidiRecordingClock::awaitingCallback,
                    "A small device block classified an unconfirmed stall");
        const auto resumed=clock.next(epoch+300000000,frames,rate,50000000);
        engine->processInputAt(nullptr,0,output.data(),frames,resumed.ns,resumed);
        for(bool unfolded:{false,true})
            require(engine->midiEventFrameAt(gapStamp,unfolded,true)==MidiRecordingClock::callbackGap &&
                    engine->midiEventFrameAt(resumed.ns,unfolded,true)==std::int64_t((blocks+1)*frames),
                    "A resumed device backfilled a stalled MIDI recording window");
        const auto oldPending=resumed.advanced(3*frames).ns;
        for(bool unfolded:{false,true})
            require(engine->midiEventFrameAt(oldPending,unfolded,true)==MidiRecordingClock::awaitingCallback,
                    "Restart fixture did not leave a pending MIDI timestamp");
        engine->seek(0);
        clock.reset();
        const auto restarted=clock.next(epoch+400000000,frames,rate,50000000);
        engine->processInputAt(nullptr,0,output.data(),frames,restarted.ns,restarted);
        for(bool unfolded:{false,true})
            require(engine->midiEventFrameAt(oldPending,unfolded,true)==-1 &&
                    engine->midiEventFrameAt(restarted.ns,unfolded,true)==0,
                    "Restart resolved a pending timestamp against the wrong MIDI clock session");
        std::cout<<"MIDI_HISTORY_SMALL_BLOCK rate="<<rate<<" blockFrames="<<frames
                 <<" delayMs="<<delayMs<<" callbacks="<<blocks+1
                 <<" noteFrame=9 releaseFrame="<<2*frames+13<<std::endl;
    }
}
json run(const std::filesystem::path &root,const std::filesystem::path &asset,
         unsigned rate,unsigned period,unsigned jitter,unsigned mode,bool sf2){
    auto d=demoDocument();d.patterns[0].notes.clear();
    d.channels[0].kind=sf2?"sf2":"sampler";d.channels[0].asset=pathToUtf8(asset);
    d.channels[0].sampler.loop=true;d.channels[0].sampler.attack=d.channels[0].sampler.decay=d.channels[0].sampler.release=0;
    // Match the desktop owner: the engine's fixed audio state lives off the stack.
    auto actualEngine=std::make_unique<AudioEngine>();
    auto referenceEngine=std::make_unique<AudioEngine>();
    auto &actual=*actualEngine;
    auto &reference=*referenceEngine;
    actual.prepare(d,root,rate);
    reference.prepare(d,root,rate);
    if(mode==1){actual.setAuditionOnly(true);reference.setAuditionOnly(true);}
    if(mode==2){actual.setAuditionOnly(true);reference.setAuditionOnly(true);actual.setInputMonitor(true,2,-6);reference.setInputMonitor(true,2,-6);}
    // Prepared objects and output storage are excluded from callback tracing.
    std::array<float,8192> a{},b{},input{};
    if(mode==2)for(unsigned i=0;i<input.size();++i)input[i]=float(.002*std::sin(i*.07));
    actual.processInputAt(nullptr,0,a.data(),512,ns(0,rate));
    reference.processInputAt(nullptr,0,b.data(),512,ns(0,rate));
    std::array<double,128> keys{};keys[69]=431;keys[72]=564.707394928;
    actual.configureMidiInput(0,keys,MidiPerformance{},period);
    MidiInputDispatch driver;
    driver.setSink([](void *p,const MidiStampedMessage &m) noexcept {return static_cast<AudioEngine*>(p)->enqueueMidiInput(m);},&actual,17);
    std::vector<Event> events{
        {packet(144,69,100),17,OnA},{packet(145,69,90),37,OnB},
        {packet(225,0,96),period+11,BendB},
        {packet(176,7,0),period+11,VolumeZero},{packet(176,7,90),period+11,Volume},
        {packet(144,72,80),2*period+7,OnC},{packet(176,64,127),2*period+13,Pedal},
        {packet(128,69),3*period+5,OffHeld},{packet(129,69),3*period+7,OffB},
        {packet(176,64,0),4*period+13,PedalUp},{packet(128,72),5*period+9,OffC}};
    const auto lead=std::uint64_t(std::llround(double(period)*1e9/rate));
    for(auto &e:events){e.source=ns(512+e.frame,rate);e.arrival=e.source;e.due=e.source+lead;}
    // One deliberately delayed driver packet tests the clamp-at-current-frame policy.
    if(jitter==2)events[8].arrival+=lead*3;
    const std::array<unsigned,8> sizes{period,period/2,period*2,period-1,1,period+1,period/2,period};
    const std::array<int,8> offsets{0,1,-1,1,0,-1,1,0};
    unsigned frame=512,delivered=0,executed=0;std::uint64_t previous=0,expectedLate=0;
    double maxError=0,peak=0;
    probe::Allocations producerHeap,audioHeap;
    for(unsigned block=0;block<48;++block){
        const auto count=sizes[block%sizes.size()];
        double clockFrame=frame;
        if(jitter)clockFrame+=offsets[block%offsets.size()]*double(period)/4;
        if(jitter==2 && block>=9)clockFrame+=4*period;
        const auto clock=std::max(ns(clockFrame,rate),previous+1);previous=clock;
        // Driver arrival order is explicit; equal timestamps retain insertion order.
        std::array<std::size_t,16> arriving{};unsigned arrivals=0;
        for(std::size_t i=0;i<events.size();++i)if(!events[i].delivered && events[i].arrival<=clock)arriving[arrivals++]=i;
        std::stable_sort(arriving.begin(),arriving.begin()+arrivals,[&](auto x,auto y){return events[x].arrival<events[y].arrival;});
        for(unsigned j=0;j<arrivals;++j){auto &e=events[arriving[j]];bool accepted;
            {TraceScope trace(producerHeap);accepted=driver.deliver({e.packed,e.frame/48,e.source});}
            require(accepted,"Driver delivery rejected");e.delivered=true;++delivered;
        }
        {TraceScope trace(audioHeap);actual.processInputAt(mode==2?input.data():nullptr,1,a.data(),count,clock);}
        std::array<std::size_t,16> due{};unsigned dueCount=0;
        for(std::size_t i=0;i<events.size();++i)if(events[i].delivered && !events[i].executed)due[dueCount++]=i;
        std::stable_sort(due.begin(),due.begin()+dueCount,[&](auto x,auto y){return events[x].due<events[y].due;});
        unsigned cursor=0;
        for(unsigned j=0;j<dueCount;++j){auto &e=events[due[j]];
            const auto offset=e.due<=clock?0ULL:std::uint64_t(std::llround(double(e.due-clock)*rate/1e9));
            if(offset>=count)break;
            const auto target=unsigned(offset);
            if(target>cursor){reference.processInputAt(mode==2?input.data()+cursor:nullptr,1,b.data()+cursor*2,target-cursor,clock+std::uint64_t(std::llround(cursor*1e9/rate)));cursor=target;}
            if(e.due<clock && double(clock-e.due)*rate>5e8)++expectedLate;
            apply(reference,e.action);e.executed=true;++executed;
        }
        if(cursor<count)reference.processInputAt(mode==2?input.data()+cursor:nullptr,1,b.data()+cursor*2,count-cursor,clock+std::uint64_t(std::llround(cursor*1e9/rate)));
        for(unsigned i=0;i<count*2;++i){require(std::isfinite(a[i]),"Nonfinite MIDI audio");maxError=std::max(maxError,std::abs(double(a[i])-b[i]));peak=std::max(peak,std::abs(double(a[i])));}
        frame+=count;
    }
    driver.setSink(nullptr,nullptr);
    unsigned copies=0;while(auto message=driver.pop()){
        const auto it=std::find_if(events.begin(),events.end(),[&](const auto &e){return e.packed==message->packed && e.source==message->timestampNs;});
        require(it!=events.end() && message->audioRouted && message->routeGeneration==17,"Recording provenance changed");++copies;
    }
    const auto late=actual.latePreviewEvents();const auto timing=actual.midiInputTiming();
    json result={{"source",sf2?"sf2":"sampler"},{"rate",rate},{"period",period},{"mode",mode},{"jitter",jitter},
        {"callbacks",48},{"delivered",delivered},{"executed",executed},{"recordingCopies",copies},
        {"maxSampleError",maxError},{"peak",peak},{"lateExpected",expectedLate},{"lateReported",late},
        {"producerAllocations",producerHeap.allocations.load()},{"producerDeallocations",producerHeap.deallocations.load()},
        {"acceptedCounter",timing.received},{"dispatchedCounter",timing.dispatched},{"rawLateCounter",timing.late},{"maxLatenessNs",timing.maxLatenessNs},
        {"audioAllocations",audioHeap.allocations.load()},{"audioDeallocations",audioHeap.deallocations.load()}};
    result["passed"]=delivered==events.size() && executed==events.size() && copies==events.size() &&
        peak>1e-5 && maxError<=1e-6 && late==expectedLate && timing.received==delivered && timing.dispatched==executed && timing.late==expectedLate && (!expectedLate || timing.maxLatenessNs>0) && !actual.takeMidiInputFailure() &&
        !actual.takePluginProcessingError() && !driver.takeFailure() &&
        !producerHeap.allocations && !producerHeap.deallocations && !audioHeap.allocations && !audioHeap.deallocations;
    return result;
}
}
int main(int argc,char **argv){
    json report={{"scope","Deterministic software arrival/callback jitter and executable-linked C++ new/delete only; excludes real devices, DLL-local allocation, malloc, OS locks and acoustic latency"},{"cases",json::array()}};
    std::filesystem::path root;
    try{
        require(argc==3,"SF2 and output directory required");root=std::filesystem::absolute(pathFromUtf8(argv[2]));std::filesystem::create_directories(root);
        const auto sample=root/"timing-sine.wav";SF_INFO info{};info.samplerate=48000;info.channels=1;info.format=SF_FORMAT_WAV|SF_FORMAT_FLOAT;
        auto *file=sf_open(sample.string().c_str(),SFM_WRITE,&info);require(file,"Sample create failed");
        std::vector<float> source(48000);for(unsigned i=0;i<source.size();++i)source[i]=float(.2*std::sin(2*std::numbers::pi*440*i/48000));
        const auto written=sf_writef_float(file,source.data(),source.size());const auto closed=sf_close(file);require(written==source.size() && !closed,"Sample write failed");
        devicePreviewScheduling(root,sample);
        deviceRecordingIntervals(root,sample);
        deviceFractionalSplit(root,sample);
        deviceRecordingHistorySmallBlocks(root,sample);
        report["continuousDevicePreviewPassed"]=true;
        report["deviceRecordingIntervalsPassed"]=true;
        auto restarted=std::make_unique<AudioEngine>();
        restarted->prepare(Document{},std::filesystem::absolute(pathFromUtf8(argv[1])),48000,true);
        std::array<float,512> resetAudio{};
        restarted->processInputAt(nullptr,0,resetAudio.data(),256,epoch);
        for(bool unfolded:{false,true})
            require(restarted->midiEventFirstTimestamp(unfolded)==epoch &&
                    restarted->midiEventFrameAt(epoch+1000000,unfolded)==48,"Reset fixture clock missing");
        PluginEventClock::Snapshot block;
        require(restarted->latestMidiCallback(block) && block.ns==epoch && block.frames==256 &&
                block.frame==0 && block.rate==48000,"Initial MIDI callback snapshot is incorrect");
        const auto initialSequence=block.sequence;
        restarted->reset();
        require(!restarted->latestMidiCallback(block),"Reset exposed the previous MIDI callback snapshot");
        for(bool unfolded:{false,true})
            require(!restarted->midiEventFirstTimestamp(unfolded) &&
                    restarted->midiEventFrameAt(epoch+1000000,unfolded)==-1,"Reset kept stale MIDI timing");
        restarted->processInputAt(nullptr,0,resetAudio.data(),256,epoch+10000000);
        for(bool unfolded:{false,true})
            require(restarted->midiEventFirstTimestamp(unfolded)==epoch+10000000 &&
                    restarted->midiEventFrameAt(epoch+1000000,unfolded)==-1 &&
                    restarted->midiEventFrameAt(epoch+11000000,unfolded)==48,"Restart mixed old and new MIDI timing");
        require(restarted->latestMidiCallback(block) && block.ns==epoch+10000000 &&
                block.frames==256 && block.sequence==initialSequence+1,
                "Restart did not publish a new MIDI callback snapshot");
        report["resetSeparatesRecordingClockSessions"]=true;
        bool passed=true;
        for(bool sf2:{false,true})for(unsigned rate:{44100,48000,96000})for(unsigned period:{64,128,256,512})for(unsigned jitter:{0,1,2})for(unsigned mode:{0,1,2}){
            auto result=run(root,sf2?std::filesystem::absolute(pathFromUtf8(argv[1])):sample,rate,period,jitter,mode,sf2);
            const bool ok=result["passed"].get<bool>();if(!ok)std::cerr<<result.dump()<<'\n';passed=passed && ok;report["cases"].push_back(std::move(result));
        }
        {
            auto d=demoDocument();d.patterns[0].notes.clear();d.channels[0].kind="sampler";d.channels[0].asset=pathToUtf8(sample);
            d.channels[0].sampler.loop=true;d.channels[0].sampler.attack=d.channels[0].sampler.decay=d.channels[0].sampler.release=0;
            auto engine=std::make_unique<AudioEngine>();
            auto &e=*engine;
            e.prepare(d,root,48000);e.setAuditionOnly(true);std::array<double,128> keys{};keys[69]=431;e.configureMidiInput(0,keys,MidiPerformance{},512);
            require(e.enqueueMidiInput({packet(144,69,100),0,ns(128,48000)}),"Deferred note rejected");std::array<float,512> data{};
            e.processInputAt(nullptr,0,data.data(),64,ns(128,48000));
            require(std::all_of(data.begin(),data.begin()+128,[](float x){return x==0;}),"Deferred note sounded early");
            e.processInputAt(nullptr,0,data.data(),256,ns(1024,48000));
            const bool sounded=std::any_of(data.begin(),data.end(),[](float x){return std::abs(x)>.001;});
            const auto late=e.latePreviewEvents();const auto timing=e.midiInputTiming();const bool ok=sounded && late==1 && timing.received==1 && timing.dispatched==1 && timing.late==1 && timing.maxLatenessNs==ns(1024,48000)-ns(128,48000)-std::uint64_t(std::llround(512*1e9/48000));
            report["pendingAcrossCallbackGap"]={{"sounded",sounded},{"lateReported",late},{"lateExpected",1},{"maxLatenessNs",timing.maxLatenessNs},{"passed",ok}};
            e.configureMidiInput(0,keys,MidiPerformance{},512);const auto cleared=e.midiInputTiming();require(!cleared.received && !cleared.dispatched && !cleared.late && !cleared.maxLatenessNs,"New route retained timing counters");
            if(!ok)std::cerr<<report["pendingAcrossCallbackGap"].dump()<<'\n';passed=passed && ok;

            const auto start=ns(2048,48000);
            require(e.enqueueMidiInput({packet(144,69,100),0,start}),"Audition note rejected after route reset");
            e.processInputAt(nullptr,0,data.data(),256,ns(2560,48000));
            require(e.instrument(0)->logicalVoices()==1,"Audition fixture did not hold a note");
            require(e.enqueueMidiInput({0xfe,0,0}) && e.enqueueMidiInput({0xf8,0,UINT64_MAX}),
                "Ignored MIDI system byte canceled the route");
            e.processInputAt(nullptr,0,data.data(),256,ns(2816,48000));
            const auto ignored=e.midiInputTiming();
            require(!e.takeMidiInputFailure() && e.instrument(0)->logicalVoices()==1 &&
                ignored.received==1 && ignored.dispatched==1,"Ignored system bytes changed held audio or timing counters");
            require(e.enqueueMidiInput({packet(128,69,0),0,ns(2560,48000)}),"Note Off rejected after ignored bytes");
            e.processInputAt(nullptr,0,data.data(),256,ns(3072,48000));
            require(e.instrument(0)->logicalVoices()==0,"Note Off did not release the audition voice");
            require(!e.enqueueMidiInput({packet(144,69,100),0,0}) && e.takeMidiInputFailure(),
                "Channel input without a timestamp did not fail safely");
            report["ignoredSystemByteTimestampsPassed"]=true;

            e.configureMidiInput(0,keys,MidiPerformance{},512);
            MidiInputDispatch failingDriver;
            failingDriver.setSink([](void *target,const MidiStampedMessage &message) noexcept {
                return static_cast<AudioEngine *>(target)->enqueueMidiInput(message);
            },&e,18);
            require(failingDriver.deliver({packet(144,69,100),0,ns(3328,48000)}),"Driver could not deliver held note");
            e.processInputAt(nullptr,0,data.data(),256,ns(3840,48000));
            require(e.instrument(0)->logicalVoices()==1,"Driver failure fixture had no held voice");
            require(failingDriver.deliver({packet(144,69,100),0,ns(4608,48000)}),"Driver could not queue future note");
            e.processInputAt(nullptr,0,data.data(),256,ns(4096,48000));
            failingDriver.fail();
            e.processInputAt(nullptr,0,data.data(),256,ns(4352,48000));
            require(failingDriver.takeFailure() && e.takeMidiInputFailure() && e.instrument(0)->logicalVoices()==0,
                "Driver failure did not report loss and release the held audition voice");
            failingDriver.setSink(nullptr,nullptr);
            e.configureMidiInput(0,keys,MidiPerformance{},512);
            e.processInputAt(nullptr,0,data.data(),256,ns(5120,48000));
            require(e.instrument(0)->logicalVoices()==0 && e.midiInputTiming().dispatched==0,
                "The new MIDI route inherited a pending note from the failed route");
            report["driverFailureCancelsPendingAndHeldNotesPassed"]=true;

            const auto early=ns(6144,48000),future=ns(7168,48000);
            const auto droppedBefore=e.droppedPreviewEvents();
            for(unsigned i=0;i<254;++i){
                require(e.previewNote(1,0,431,0,false,0,early),"GUI ingress could not hold a full batch");
                require(e.enqueueMidiInput({packet(128,69,0),i+1,ns(5632,48000)}),"MIDI ingress could not hold a full batch");
            }
            require(e.previewNote(2,0,431,1,true,0,future),"Last GUI note rejected");
            require(e.enqueueMidiInput({packet(144,69,100),255,ns(5632,48000)}),"Last MIDI note rejected");
            e.processInputAt(nullptr,0,data.data(),256,early);
            require(e.midiInputTiming().dispatched==255 && e.instrument(0)->logicalVoices()==1,
                "Merged burst lost MIDI events or played a future GUI note early");
            for(unsigned i=0;i<3;++i)
                require(e.previewNote(1,0,431,0,false,0,ns(6400,48000)),"GUI refill rejected");
            require(e.enqueueMidiInput({packet(128,69,0),256,ns(5888,48000)}),"MIDI release refill rejected");
            e.processInputAt(nullptr,0,data.data(),256,ns(6400,48000));
            require(e.instrument(0)->logicalVoices()==0,"MIDI release was lost during refill");
            e.processInputAt(nullptr,0,data.data(),256,future);
            require(e.instrument(0)->logicalVoices()==1 && e.droppedPreviewEvents()==droppedBefore && !e.takeMidiInputFailure(),
                "Refilling the merged queue lost its deferred note or triggered overflow");
            require(e.previewNote(2,0,431,0,false,0,ns(7424,48000)),"Deferred GUI note release rejected");
            e.processInputAt(nullptr,0,data.data(),256,ns(7424,48000));
            require(e.instrument(0)->logicalVoices()==0,"Deferred GUI note did not release");
            report["fullGuiAndDriverBurstsMergeWithoutDrops"]=true;

            // The wire delivered Note On before Note Off. Reversed timestamps
            // must not make the release execute first at the same output sample.
            constexpr auto lead=std::uint64_t(10666667);
            const std::array<int,3> offsets{-300000,1000,1000000};
            for(unsigned i=0;i<offsets.size();++i){
                const auto sharedFrame=ns(8192+i*512,48000);
                const auto due=std::uint64_t(std::int64_t(sharedFrame)+offsets[i]);
                require(e.enqueueMidiInput({packet(144,69,100),0,due-lead}) &&
                        e.enqueueMidiInput({packet(128,69,0),0,due-lead-500}),
                    "Reversed timestamp fixture failed to enqueue");
                e.processInputAt(nullptr,0,data.data(),256,sharedFrame);
                require(e.instrument(0)->logicalVoices()==0 && !e.takeMidiInputFailure(),
                    "MIDI Note Off ran before Note On at the same sample");
            }
            const auto distinct=ns(16384,48000);
            e.configureMidiInput(0,keys,MidiPerformance{},512);
            MidiInputDispatch mpeDriver;
            mpeDriver.setSink([](void *target,const MidiStampedMessage &message) noexcept {
                return static_cast<AudioEngine*>(target)->enqueueMidiInput(message);
            },&e,18);
            const auto deliver=[&](unsigned status,unsigned key,unsigned value,std::uint64_t target){
                require(mpeDriver.deliver({packet(status,key,value),0,target-lead}),"MPE timestamp fixture failed to enqueue");
            };
            deliver(0xb0,101,0,distinct);
            deliver(0xb0,100,6,distinct);
            deliver(0xb0,6,2,distinct);
            deliver(0x91,69,100,distinct+2000000);
            deliver(0x92,69,100,distinct+500000);
            e.processInputAt(nullptr,0,data.data(),64,distinct);
            require(e.instrument(0)->logicalVoices()==1 && e.midiInputTiming().dispatched==4,
                "Another MPE member's same-key note lost its independent sample position");
            deliver(0x81,69,0,distinct+1000000);
            const auto secondBlock=ns(16384+64,48000);
            e.processInputAt(nullptr,0,data.data(),192,secondBlock);
            const auto ordered=e.midiInputTiming();
            require(e.instrument(0)->logicalVoices()==1 && ordered.dispatched==6 && ordered.late==1 &&
                    ordered.maxLatenessNs==secondBlock-(distinct+1000000),
                "A regressing Note Off left a hanging MPE member or hid its original lateness");

            const auto overlap=ns(16384+256,48000);
            deliver(0x91,69,100,overlap+1000000);
            deliver(0x92,69,0,overlap+2000000);
            e.processInputAt(nullptr,0,data.data(),72,overlap);
            require(e.instrument(0)->logicalVoices()==2,"Same-key MPE members did not overlap");
            e.processInputAt(nullptr,0,data.data(),184,ns(16384+328,48000));
            require(e.instrument(0)->logicalVoices()==1,"One member's Note Off released the other member");
            const auto finalOff=ns(16384+512,48000);
            deliver(0x81,69,0,finalOff);
            e.processInputAt(nullptr,0,data.data(),256,finalOff);
            require(!e.instrument(0)->logicalVoices() && !e.takeMidiInputFailure(),
                "The remaining MPE member did not release");

            const auto oldRoute=ns(16384+768,48000);
            deliver(0x91,69,100,oldRoute+100000000);
            e.processInputAt(nullptr,0,data.data(),256,oldRoute);
            mpeDriver.setSink(nullptr,nullptr);
            e.configureMidiInput(0,keys,MidiPerformance{},512);
            const auto newRoute=ns(16384+1024,48000);
            require(e.enqueueMidiInput({packet(0x91,69,100),0,newRoute-lead}),"Replacement route could not enqueue its first Note On");
            e.processInputAt(nullptr,0,data.data(),256,newRoute);
            require(e.instrument(0)->logicalVoices()==1 && e.midiInputTiming().dispatched==1 && !e.takeMidiInputFailure(),
                "Replacement route inherited the previous device's pending note gate");
            report["sameSampleMidiIngressOrderPassed"]=true;
            report["sameKeyMidiGateOrderAcrossCallbacksPassed"]=true;
        }
        report["passed"]=passed;std::ofstream(root/"report.json")<<report.dump(2);
        std::cout<<"MIDI timing matrix "<<report["cases"].size()<<" cases: "<<(passed?"PASS":"FAIL")<<'\n';return passed?0:1;
    }catch(const std::exception &e){report["error"]=e.what();report["passed"]=false;if(!root.empty())std::ofstream(root/"report.json")<<report.dump(2);std::cerr<<e.what()<<'\n';return 1;}
}
