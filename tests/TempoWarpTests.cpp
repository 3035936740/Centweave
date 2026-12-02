// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "engine/TempoWarp.h"
#if defined(_WIN32) && defined(CW_TEMPO_INVERSE_WORKER)
#include "engine/TempoInverseWorker.h"
#include <cstdlib>
#include <thread>
#endif
#ifdef _WIN32
#include "../tools/RealtimeAllocationTrace.h"
#else
namespace cw::probe {struct Allocations {unsigned allocations=0,deallocations=0;};inline void enter(Allocations *){}inline void leave(){}}
#endif
#include <array>
#include <algorithm>
#include <cmath>
#include <iostream>
#include <numbers>
#include <random>
#include <bit>
#include <chrono>
#include <cstring>
using namespace cw;
static void check(bool yes,const char *why){if(!yes)throw std::runtime_error(why);}
template<class F>static void rejects(F f){bool rejected=false;try{f();}catch(const std::exception &){rejected=true;}check(rejected,"Invalid warp configuration accepted");}
static double frequency(std::span<const float> audio,unsigned rate){
    double first=-1,last=0;unsigned crossings=0;
    for(unsigned i=rate/4+1;i<audio.size()/2-rate/8;++i)if(audio[(i-1)*2]<=0 && audio[i*2]>0){const auto at=i-1+double(-audio[(i-1)*2])/(audio[i*2]-audio[(i-1)*2]);if(first<0)first=at;last=at;++crossings;}
    check(crossings>100 && last>first,"Warp output missing stable tone");return (crossings-1)*rate/(last-first);
}
#if defined(_MSC_VER)
__declspec(noinline)
#elif defined(__GNUC__)
__attribute__((noinline))
#endif
static void scalarIdentity(std::span<const float> source,std::span<float> audio,double first,bool loop){
    std::fill(audio.begin(),audio.end(),0.f);const auto frames=std::int64_t(source.size()/2);
    auto sample=[&](std::int64_t at,unsigned channel){if(loop){at%=frames;if(at<0)at+=frames;}return at>=0 && at<frames?source[std::size_t(at)*2+channel]:0.f;};
    for(std::size_t i=0;i<audio.size()/2;++i){const auto position=first+double(i);const auto at=std::int64_t(std::floor(position));const auto fraction=position-double(at);for(unsigned c=0;c<2;++c){const auto a=sample(at,c);audio[i*2+c]=fraction==0?a:float(double(a)+(double(sample(at+1,c))-a)*fraction);}}
}
int main(){try{
#ifndef CW_TEMPO_INVERSE_WORKER
    for(const unsigned rate:{44100u,48000u}){
        auto source=std::make_shared<SampleAsset>();
        source->sampleRate=rate;
        source->stereo.resize(24000);
        for(unsigned i=0;i<source->frames();++i){
            source->stereo[2*i]=float(.12*std::sin(i*.051)+.023*std::cos(i*.131));
            source->stereo[2*i+1]=float(.17*std::sin(i*.067));
        }
        Document song;
        song.bpm=rate==44100?240:60;
        const auto pitch=rate==44100?1.0374:.8137;
        constexpr std::int64_t start=84567;
        TempoStretchVoice serial(source,TempoWarpMap(song,rate,120),256,false);
        const auto configure=[&](TempoStretchVoice &voice){
            voice.setComputationLane(7);
            return voice.setOriginFrame(start,0) && voice.setPitchFactor(pitch);
        };
        std::array<std::array<float,512>,5> expected{};
        check(configure(serial) && serial.seek(start),"Could not prime serial cold checkpoint reference");
        for(auto &block:expected)check(serial.process(block),"Could not render cold checkpoint reference");
        enum class Path {Full,Partial,Unstarted};
        for(const auto path:{Path::Full,Path::Partial,Path::Unstarted}){
            auto worker=serial.unpreparedSibling();
            auto checkpoint=serial.unpreparedSibling();
            check(configure(*worker),"Could not configure cold checkpoint worker");
            struct State {
                Path path;
                TempoStretchVoice &checkpoint;
                bool cancelled=false,published=false,pending=false,resumed=false;
                probe::Allocations trace;
            } state{path,*checkpoint,path==Path::Unstarted};
            const TempoStretchVoice::PrimingCancellation cancel{&state,[](void *data) noexcept{
                return static_cast<State *>(data)->cancelled;
            }};
            const TempoStretchVoice::PrimingCheckpoint publish{*checkpoint,&state,[](void *data) noexcept{
                auto &state=*static_cast<State *>(data);
                state.published=true;
                state.pending=!state.checkpoint.hasReusablePrimedOnset();
                if(state.path==Path::Partial){
                    // Simulate exclusive audio ownership while the worker is
                    // paused at the publication point. The continuation only
                    // touches the separately owned checkpoint processor.
                    probe::enter(&state.trace);
                    state.resumed=state.checkpoint.resumeColdCheckpoint();
                    probe::leave();
                    state.cancelled=true;
                }
            }};
            const bool finished=worker->seekWithColdCheckpoint(start,cancel,publish);
            TempoStretchVoice *render=worker.get();
            switch(path){
            case Path::Full:
                check(finished && state.published && state.pending && worker->hasReusablePrimedOnset(),
                      "Full cold priming did not take precedence over its checkpoint");
                break;
            case Path::Partial:
                check(!finished && state.published && state.pending && state.resumed &&
                      checkpoint->coldSourceAnalysisHits()>0 &&
                      !state.trace.allocations && !state.trace.deallocations,
                      "Cold priming lost the checkpoint, source replay, or allocation bound");
                render=checkpoint.get();
                break;
            case Path::Unstarted:
                check(!finished && !state.published && !checkpoint->resumeColdCheckpoint() &&
                      worker->seek(start),"Unstarted cold work did not allow the synchronous fallback");
                break;
            }
            check(render->position()==start && render->sourceFrame()==0,
                  "Checkpoint continuation changed the first project or source frame");
            std::array<float,512> actual{};
            for(const auto &block:expected)
                check(render->process(actual) &&
                      std::memcmp(actual.data(),block.data(),actual.size()*sizeof(float))==0,
                      "Cold checkpoint continuation changed PCM");
        }
    }
    for(const unsigned rate:{44100u,48000u})for(bool identical:{false,true})for(const double bpm:{60.,120.,240.}){
        auto source=std::make_shared<SampleAsset>();
        source->sampleRate=rate;
        source->stereo.resize(22000);
        for(unsigned i=0;i<source->frames();++i){
            const auto left=float(.15*std::sin(i*.435)+.07*std::sin(i*.113));
            source->stereo[2*i]=left;
            source->stereo[2*i+1]=identical?left:float(.11*std::cos(i*.061)+.07*std::sin(i*.193));
        }
        Document song;song.bpm=bpm;
        TempoStretchVoice cached(source,TempoWarpMap(song,rate,120),256,identical);
        TempoStretchVoice local(source,TempoWarpMap(song,rate,120),256,identical,false);
        constexpr std::int64_t start=84567;
        probe::Allocations trace;
        std::array<float,512> a{},b{};
        for(const double factor:{.25,.938231,1.382543,4.}){
            const auto prior=cached.coldSourceAnalysisHits();
            probe::enter(&trace);
            const bool ready=cached.setOriginFrame(start,0) && cached.setPitchFactor(factor) && cached.seek(start);
            probe::leave();
            check(ready && cached.coldSourceAnalysisHits()>prior &&
                  local.setOriginFrame(start,0) && local.setPitchFactor(factor) && local.seek(start),
                  "Fixed-source pre-roll did not consume exact source analysis");
            for(const unsigned frames:{31u,256u,137u,1u,65u,64u}){
                const auto data=std::span(a).first(frames*2),reference=std::span(b).first(frames*2);
                probe::enter(&trace);
                const bool rendered=cached.process(data);
                probe::leave();
                check(rendered && local.process(reference) && cached.position()==local.position() &&
                      cached.sourceFrame()==local.sourceFrame() &&
                      std::memcmp(data.data(),reference.data(),data.size_bytes())==0,
                      "Pitch-independent source preparation changed the PCM or cursor");
            }
        }
        const auto prior=cached.coldSourceAnalysisHits();
        check(cached.setOriginFrame(start,.023) && cached.seek(start) && local.setOriginFrame(start,.023) &&
              local.seek(start) && cached.coldSourceAnalysisHits()==prior &&
              cached.process(a) && local.process(b) && a==b,
              "A different source offset inherited the fixed-source pre-roll");
        check(!trace.allocations && !trace.deallocations,"Fixed-source pre-roll allocated or freed state on audio");
    }
    for(const double bpm:{60.,120.,240.})for(bool loop:{false,true}){
        auto source=std::make_shared<SampleAsset>();
        source->sampleRate=48000;
        source->stereo.resize(16000);
        for(unsigned i=0;i<8000;++i){
            source->stereo[2*i]=float(.12*std::sin(i*.051)+.023*std::cos(i*.131));
            source->stereo[2*i+1]=float(.17*std::sin(i*.067));
        }
        Document song;
        song.bpm=bpm;
        TempoStretchVoice donor(source,TempoWarpMap(song,48000,120),256,loop);
        auto reused=donor.unpreparedSibling();
        auto reference=donor.unpreparedSibling();
        constexpr std::int64_t origin=123,at=2349;
        constexpr double offset=.04673,pitch=1.109;
        donor.setComputationLane(7);
        reused->setComputationLane(0);
        reference->setComputationLane(0);
        const auto prepare=[&](TempoStretchVoice &voice){
            return voice.setOriginFrame(origin,offset) && voice.setPitchFactor(pitch) && voice.seek(at);
        };
        check(prepare(donor) && prepare(*reference),"Cannot prime tempo onset comparison");
        check(!reused->reusePrimedOnset(donor,origin+1,at,offset,pitch) &&
              !reused->reusePrimedOnset(donor,origin,at+1,offset,pitch) &&
              !reused->reusePrimedOnset(donor,origin,at,offset+.01,pitch) &&
              !reused->reusePrimedOnset(donor,origin,at,offset,1.11),"Reused a different tempo onset");
        constexpr std::int64_t shift=84567;
        const auto receiverAt=at+shift,receiverOrigin=origin+shift;
        check(donor.onsetTimelineMatches(origin,at,receiverOrigin,receiverAt,0) &&
              donor.onsetTimelineMatches(origin,at,origin+1,at+1,0) &&
              !donor.onsetTimelineMatches(origin,at,receiverOrigin,receiverAt+1,0),
              "Constant-tempo onset reuse depends on the absolute project frame");
        check(reference->setOriginFrame(receiverOrigin,offset) && reference->seek(receiverAt),
              "Cannot independently prime the shifted onset");
        probe::Allocations tracing;
        probe::enter(&tracing);
        const bool copied=reused->reusePrimedOnset(donor,receiverOrigin,receiverAt,offset,pitch);
        probe::leave();
        check(copied && reused->position()==receiverAt && !tracing.allocations && !tracing.deallocations,
              "Tempo onset copy failed, kept the donor clock or allocated");
        std::array<float,512> first{},second{};
        for(const std::int64_t clockShift:{std::int64_t{0},shift}){
            check(prepare(donor),"Cannot reset sibling render donor");
            const auto followerOrigin=origin+clockShift,followerAt=at+clockShift;
            auto follower=donor.unpreparedSibling();
            auto independent=donor.unpreparedSibling();
            check(follower->reusePrimedOnset(donor,followerOrigin,followerAt,offset,pitch) &&
                  independent->setOriginFrame(followerOrigin,offset) &&
                  independent->setPitchFactor(pitch) && independent->seek(followerAt),
                  "Cannot start translated sibling render comparison");
            probe::Allocations followTrace;
            constexpr unsigned sharedLengths[]{31,256,137,1,65,64};
            // Keep following across both input-ring wraps and the non-looping
            // source's tail. Independently render some chunks, then rejoin.
            std::array<float,512> detached{};
            for(unsigned i=0;i<192;++i){
                const auto count=sharedLengths[i%std::size(sharedLengths)];
                const auto a=std::span(first).first(count*2);
                const auto b=std::span(second).first(count*2);
                const auto c=std::span(detached).first(count*2);
                probe::enter(&followTrace);
                const bool advanced=donor.process(a) && independent->process(b);
                const bool follows=i%19!=0;
                const bool rendered=advanced && (follows?follower->followRenderedSibling(donor,count):
                    follower->process(c) && std::equal(c.begin(),c.end(),b.begin()));
                probe::leave();
                check(rendered && follower->position()==independent->position() &&
                      follower->position()-donor.position()==clockShift &&
                      follower->sourceFrame()==independent->sourceFrame() && std::equal(a.begin(),a.end(),b.begin()),
                      "Translated sibling could not share render without changing PCM or its project clock");
            }
            check(!followTrace.allocations && !followTrace.deallocations,"Shared render allocated");
            check(follower->setPitchFactor(.987) && independent->setPitchFactor(.987) && donor.process(first) &&
                  !follower->followRenderedSibling(donor,256),"Pitch change stayed attached to the other sibling");
            for(unsigned i=0;i<24;++i)
                check(follower->process(first) && independent->process(second) && first==second,
                      "Sibling pitch change lost the independent DSP history");
        }
        check(donor.setPitchFactor(.91) && donor.process(first),"Cannot process independent onset donor");
        for(unsigned i=0;i<75;++i){
            if(i==21)check(reused->setPitchFactor(.987) && reference->setPitchFactor(.987),"Copied tempo voice rejected pitch change");
            constexpr unsigned sizes[]{31,64,137,1,256,65};
            const auto n=sizes[i%std::size(sizes)]*2;
            check(reused->process(std::span(first).first(n)) && reference->process(std::span(second).first(n)) &&
                  reused->position()==reference->position() && reused->sourceFrame()==reference->sourceFrame() &&
                  std::memcmp(first.data(),second.data(),n*sizeof(float))==0,"Reused tempo onset changed PCM or clock");
        }
        check(!donor.reusePrimedOnset(*reused,origin,reused->position(),offset,.987),
              "Used a rendered voice as a new tempo onset");
    }
    {
        constexpr unsigned rate=48000,hop=480;
        constexpr double pitch=.91;
        auto source=std::make_shared<SampleAsset>();
        source->sampleRate=rate;
        source->stereo.resize(24000);
        std::uint32_t noise=0x1377428du;
        for(unsigned i=0;i<source->frames();++i){
            noise=noise*1664525u+1013904223u;
            const auto value=float(int(noise>>16)-32768)/65536;
            source->stereo[2*i]=source->stereo[2*i+1]=value;
        }
        Document song;
        song.bpm=60;
        TempoStretchVoice donor(source,TempoWarpMap(song,rate,120),1,false,false);
        auto follower=donor.unpreparedSibling();
        donor.setComputationLane(7);
        follower->setComputationLane(7);
        check(donor.setOriginFrame(0,0) && donor.setPitchFactor(pitch) && donor.seek(0) &&
              follower->reusePrimedOnset(donor,0,0,0,pitch),"Cannot start mid-hop tempo sibling comparison");

        // At this half-speed lane's 132nd frame, the first smoothing pass
        // has run and the second one is still pending. The one-frame block
        // lets the receiver leave shared rendering at that exact point.
        constexpr unsigned elapsed=132;
        const auto handoff=hop+(elapsed+hop-donor.outputLatency()%hop)%hop;
        std::array<float,2> expected{},actual{};
        for(unsigned frame=0;frame<handoff;++frame)
            check(donor.process(expected) && follower->followRenderedSibling(donor,1),
                  "Cannot advance to the mid-hop tempo handoff");

        for(unsigned frame=0;frame<2*donor.outputLatency();++frame){
            check(donor.process(expected) && follower->process(actual),
                  "Tempo siblings failed to render independently after handoff");
            if(std::memcmp(expected.data(),actual.data(),expected.size()*sizeof(float))!=0){
                std::cerr<<"TEMPO_MID_HOP_PCM handoff="<<handoff<<" frame="<<handoff+frame
                         <<" donor="<<std::bit_cast<std::uint32_t>(expected[0])
                         <<" follower="<<std::bit_cast<std::uint32_t>(actual[0])<<'\n';
                check(false,"Mid-hop tempo handoff changed independently rendered PCM");
            }
        }
    }
#endif
    {
        auto source=std::make_shared<SampleAsset>();
        source->sampleRate=48000;
        source->stereo.resize(24000);
        for(unsigned i=0;i<12000;++i){
            source->stereo[2*i]=float(.2*std::sin(2*std::numbers::pi*431.25*i/48000));
            source->stereo[2*i+1]=float(.15*std::sin(2*std::numbers::pi*557*i/48000));
        }
        for(const auto bpm:{60.,240.}){
            Document song;
            song.bpm=bpm;
            const TempoWarpMap mapping(song,48000,120);
            TempoStretchVoice early(source,mapping),late(source,mapping);
#if defined(_WIN32) && defined(CW_TEMPO_INVERSE_WORKER)
            constexpr auto env="CENTWEAVE_TEMPO_INVERSE_WORKER";
            const char *setting=std::getenv(env);
            const std::string inverseSetting=setting?setting:"";
            if(!inverseSetting.empty())check(_putenv_s(env,"")==0,"Could not disable worker for the synchronous reference");
            TempoStretchVoice reference(source,mapping);
            if(!inverseSetting.empty())check(_putenv_s(env,inverseSetting.c_str())==0,"Could not restore the inverse worker setting");
            const auto inverseBefore=TempoInverseWorker::stats();
#else
            TempoStretchVoice reference(source,mapping);
#endif
            early.setComputationLane(0);
            late.setComputationLane(7);
            check(early.setPitchFactor(1.125) && late.setPitchFactor(1.125) && reference.setPitchFactor(1.125) &&
                  early.seek(0) && late.seek(0) && reference.seek(0),"Tempo schedule fixture did not prepare");
            std::array<float,512> earlyPcm{},latePcm{},referencePcm{};
            for(unsigned i=0;i<64;++i){
                if(i==21)
                    check(early.setPitchFactor(.95) && late.setPitchFactor(.95) && reference.setPitchFactor(.95),"Tempo schedule lost live transposition");
#if defined(_WIN32) && defined(CW_TEMPO_INVERSE_WORKER)
                if(!inverseSetting.empty()){
                    if(i==42)
                        check(early.seek(3107) && late.seek(3107) && reference.seek(3107),
                              "Could not reposition active inverse jobs");
                    // Exercise both the ready result and the synchronous deadline fallback.
                    if(i%2==0)std::this_thread::sleep_for(std::chrono::microseconds(150));
                }
#endif
                const auto samples=2*(17+(71*i)%240);
                check(early.process(std::span(earlyPcm).first(samples)) &&
                      late.process(std::span(latePcm).first(samples)) &&
                      reference.process(std::span(referencePcm).first(samples)),
                      "Tempo schedule stopped generating PCM");
                auto identical=[&](const auto &pcm){
                    return std::memcmp(pcm.data(),referencePcm.data(),samples*sizeof(float))==0;
                };
                check(identical(earlyPcm) && identical(latePcm),"Tempo schedule changed audio samples");
            }
#if defined(_WIN32) && defined(CW_TEMPO_INVERSE_WORKER)
            if(!inverseSetting.empty()){
                const auto inverse=TempoInverseWorker::stats();
                check(inverse.taken>inverseBefore.taken && inverse.missed>inverseBefore.missed,
                      "Inverse worker comparison did not exercise both audio paths");
                std::cout<<"PASS inverse PCM bpm="<<bpm
                         <<" taken="<<inverse.taken-inverseBefore.taken
                         <<" missed="<<inverse.missed-inverseBefore.missed<<'\n';
            }
#endif
        }
    }
    {
        constexpr auto rate=48000;
        auto source=std::make_shared<SampleAsset>();
        source->sampleRate=rate;
        source->stereo.resize(2*17281);
        for(unsigned i=0;i<source->frames();++i){
            source->stereo[2*i]=float(.1*std::sin(2*std::numbers::pi*431.25*i/rate));
            source->stereo[2*i+1]=float(.15*std::cos(2*std::numbers::pi*503*i/rate));
        }
        for(bool loop:{false,true}){
            Document song;
            song.bpm=240;
            const TempoWarpMap mapping(song,rate,120);
            TempoStretchVoice prototype(source,mapping,256,loop);
            auto first=prototype.unpreparedSibling();
            auto second=prototype.unpreparedSibling();
            TempoStretchVoice reference(source,mapping,256,loop);
            check(first->setPitchFactor(1.05) && second->setPitchFactor(1.11) &&
                  reference.setPitchFactor(1.11),"Source cache fixture rejected pitch");
            second->setComputationLane(7);
            check(first->seek(0) && second->seek(0) && reference.seek(0),"Source cache fixture seek failed");
            std::array<float,512> a{},b{},expected{};
            probe::Allocations trace;
            for(unsigned block=0;block<220;++block){
                if(block==95){
                    check(second->setPitchFactor(.96) && reference.setPitchFactor(.96),
                          "Source cache live pitch update failed");
                }
                if(block==130){
                    check(first->seek(10501) && second->seek(10490) && reference.seek(10490),
                          "Source cache repositioning failed");
                }
                const auto count=2*(32+(31*block)%225);
                probe::enter(&trace);
                const bool success=first->process(std::span(a).first(count)) &&
                    second->process(std::span(b).first(count));
                probe::leave();
                check(success && reference.process(std::span(expected).first(count)),
                      "Source cache fixture did not produce output");
                check(std::memcmp(b.data(),expected.data(),count*sizeof(float))==0,
                      "Shared source window changed the rendered PCM");
            }
            check(second->sharedAnalysisHits()>30 && !trace.allocations && !trace.deallocations,
                  "Source analyses were not shared without allocating");
            std::cout<<"TEMPO_SHARED_SOURCE loop="<<loop<<" cacheHits="<<second->sharedAnalysisHits()<<'\n';
        }
    }
    Document doc;doc.bpm=90;doc.tempo={{"ramp-start",Beat(0),90,true},{"ramp-end",Beat(4),180,false},{"step",Beat(8),120,false}};
    const TempoMap tempo(doc);const double rate=48000,sourceBpm=120,origin=1.25,offset=.37;TempoWarpMap map(doc,rate,sourceBpm,origin,offset);
    std::mt19937 random(42);double maximum=0;
    for(unsigned i=0;i<2000;++i){const auto frame=std::int64_t(random()%2000000);const auto seconds=double(frame)/rate;const auto rampEnd=60./22.5*std::log(2.),stepAt=rampEnd+4./3;const auto beat=seconds<rampEnd?4*std::expm1(seconds*22.5/60):seconds<stepAt?4+(seconds-rampEnd)*3:8+(seconds-stepAt)*2;const auto expected=offset*rate+(beat-origin)*60/sourceBpm*rate;maximum=std::max(maximum,std::abs(expected-map.sourceFrameAt(frame)));}
    check(maximum<1e-7,"Warp map differs from exact musical-time integral");
    {
        Document project;
        project.bpm=60;
        auto source=std::make_shared<SampleAsset>();
        source->sampleRate=48000;
        source->stereo.resize(96000,.1f);
        TempoStretchVoice voice(source,TempoWarpMap(project,48000,120),256);
        unsigned polls=0;
        const TempoStretchVoice::PrimingCancellation cancel{&polls,[](void *value) noexcept{
            return ++*static_cast<unsigned *>(value)>=3;
        }};
        check(!voice.seek(0,&cancel) && polls==3,"Cancelled recycled voice completed priming");
        polls=0;
        check(!voice.preparedAt(0,0,0,1,&cancel) && polls>=3,"Cancelled new voice was published");
        auto reference=voice.preparedAt(0,0,0,1);
        check(voice.seek(0),"Cancelled voice could not be reused");
        std::array<float,512> a{},b{};
        check(voice.process(a) && reference->process(b) && a==b,
              "Cancelled priming changed the next onset");
        TempoStretchVoice identity(source,TempoWarpMap(project,48000,60),256);
        unsigned entryPolls=0;
        const TempoStretchVoice::PrimingCancellation alreadyCancelled{&entryPolls,[](void *value) noexcept{
            ++*static_cast<unsigned *>(value);
            return true;
        }};
        check(!identity.seek(0,&alreadyCancelled) && entryPolls==1 &&
              !identity.process(a),"Cancelled identity seek published an onset");
        entryPolls=0;
        check(!identity.preparedAt(0,0,0,1,&alreadyCancelled) && entryPolls==1,
              "Cancelled identity preparation reached construction or published an onset");
        struct FinalCheck { unsigned polls=0, stopAt=0; } finalCheck;
        const TempoStretchVoice::PrimingCancellation finalCancel{&finalCheck,[](void *value) noexcept{
            auto &state=*static_cast<FinalCheck *>(value);
            return ++state.polls==state.stopAt;
        }};
        check(voice.seek(0,&finalCancel) && finalCheck.polls>2,"Could not count spectral priming checks");
        finalCheck={0,finalCheck.polls};
        check(!voice.seek(0,&finalCancel) && !voice.process(a),
              "Cancellation at the end of spectral priming published an onset");
    }
    rejects([&]{TempoWarpMap bad(doc,rate,0);});rejects([&]{TempoWarpMap bad(doc,NAN,120);});
    for(unsigned sr:{8000u,44100u,48000u,96000u,384000u})for(bool zeroMarker:{false,true}){
        Document fixed;fixed.bpm=127.25;
        if(zeroMarker)fixed.tempo.push_back({"constant-tempo",Beat{},93.7,false});
        const TempoMap reference(fixed);
        TempoWarpMap fast(fixed,sr,120,origin,offset);
        for(std::int64_t frame:{-1000000000LL,-491LL,-1LL,0LL,1LL,255LL,256LL,1000000000LL}){
            const auto expected=offset*sr+(reference.beatAt(double(frame)/sr)-origin)*60/120*sr;
            check(std::abs(fast.sourceFrameAt(frame)-expected)<1e-13*std::max(1.,std::abs(expected)),
                  "Constant tempo mapping changed the musical source coordinate");
        }
        check(fast.setOriginFrame(437,-.25),"Constant tempo origin update failed");
        const auto ratio=reference.bpmAt(0)/120;
        for(std::int64_t frame:{-1LL,0LL,436LL,437LL,438LL,64000LL}){
            const auto expected=-.25*sr+double(frame-437)*ratio;
            check(fast.sourceFrameAt(frame)==expected,"Constant tempo did not use relative frames");
        }
    }
    for(bool loop:{false,true}){
        auto source=std::make_shared<SampleAsset>();
        source->sampleRate=48000;
        source->stereo.resize(1920*2);
        for(unsigned i=0;i<1920;++i){
            source->stereo[2*i]=float(.12*std::sin(i*.051)+.023*std::cos(i*.131));
            source->stereo[2*i+1]=float(.17*std::sin(i*.067));
        }
        Document constant;
        constant.bpm=90;
        constant.tempo={{"repeat-tempo",Beat(4),90,false}};
        TempoStretchVoice first(source,TempoWarpMap(constant,48000,120),256,loop);
        TempoStretchVoice shifted(source,TempoWarpMap(constant,48000,120),256,loop);
        constexpr std::int64_t origin=22145,delta=512;
        constexpr double factor=573.3/2020;
        check(first.setOriginFrame(origin,0) && shifted.setOriginFrame(origin+delta,0) &&
              first.setPitchFactor(factor) && shifted.setPitchFactor(factor),"Could not set translated onset clocks");
        std::array<float,512> a{},b{};
        probe::Allocations trace;
        float peak=0;
        probe::enter(&trace);
        bool matches=first.seek(origin) && shifted.seek(origin+delta);
        for(unsigned i=0;i<28 && matches;++i){
            const auto count=1+(i*67)%256;
            matches=first.process(std::span(a).first(2*count)) && shifted.process(std::span(b).first(2*count)) &&
                first.sourceFrame()==shifted.sourceFrame() && shifted.position()-first.position()==delta &&
                std::memcmp(a.data(),b.data(),2*count*sizeof(float))==0;
            for(const auto sample:std::span(a).first(2*count))peak=std::max(peak,std::abs(sample));
        }
        probe::leave();
        check(matches && peak>.001f && !trace.allocations && !trace.deallocations,
              "Shifting a finite or looping non-unity onset changed its source position or PCM");
    }
    for(unsigned sr:{44100u,48000u,96000u})for(bool ramp:{false,true}){
        Document song;if(ramp){song.bpm=90;song.tempo={{"a",Beat(0),90,true},{"b",Beat(6),150,false}};}else song.bpm=150;
        auto source=std::make_shared<SampleAsset>();source->sampleRate=sr;source->stereo.resize(sr*6*2);
        for(unsigned n=0;n<sr*6;++n){const auto value=float(.2*std::sin(2*std::numbers::pi*431.25*n/sr));source->stereo[n*2]=value;source->stereo[n*2+1]=-.6f*value;}
        TempoWarpMap mapping(song,sr,120);TempoStretchVoice voice(source,mapping,256);check(voice.inputLatency()>0 && voice.outputLatency()>0,"Library latency not exposed");
        probe::Allocations trace;probe::enter(&trace);const bool sought=voice.seek(0);probe::leave();check(sought,"Prepared warp seek failed");
        std::vector<float> heard(sr*2*2,9.f);unsigned done=0;bool processed=true;
        probe::enter(&trace);while(done<sr*2){const auto count=std::min(256u,sr*2-done);processed=voice.process(std::span<float>(heard.data()+done*2,count*2)) && processed;done+=count;}probe::leave();
        check(processed,"Streaming tempo warp rejected valid clock");check(voice.position()==sr*2 && std::abs(voice.sourceFrame()-mapping.sourceFrameAt(sr*2))<1e-8,"Block rounding accumulated musical drift");
        const auto hz=frequency(heard,sr),cents=1200*std::log2(hz/431.25);check(std::abs(cents)<5,"Tempo warp shifted stable input pitch");
        double stereo=0,energy=0,residual=0;for(unsigned n=sr/4;n<sr*2;++n){const auto delta=double(heard[n*2+1])+.6*heard[n*2];stereo=std::max(stereo,std::abs(delta));residual+=delta*delta;energy+=double(heard[n*2])*heard[n*2];}
        const auto relativeResidual=std::sqrt(residual/std::max(energy,1e-20));
        // A spectral time stretcher is nonlinear: proportional channel inputs
        // need not be sample-identical. Require residual below -60 dB relative
        // RMS and -60 dBFS peak, rather than an unsupported bit-identity claim.
        if(!(energy>1 && stereo<.001 && relativeResidual<.001))std::cerr<<"WARP_STEREO rate="<<sr<<" ramp="<<ramp<<" peak="<<stereo<<" relativeRms="<<relativeResidual<<std::endl;
        check(energy>1 && stereo<.001 && relativeResidual<.001,"Stereo residual exceeds -60 dB gate");
        probe::enter(&trace);const bool reset=voice.seek(sr/2);std::array<float,512> block{};const bool resumed=voice.process(block);const bool loopReset=voice.seek(0);const bool looped=voice.process(block);probe::leave();
        check(reset && resumed && loopReset && looped && trace.allocations==0 && trace.deallocations==0,"Seek/process performed audio new/delete or failed");
        check(!voice.seek(INT64_MAX) && !voice.seek(-1),"Invalid warp seek accepted");check(!voice.setPitchFactor(NAN) && !voice.setPitchFactor(0) && voice.setPitchFactor(1),"Pitch factor validation failed");
        std::cout<<"TEMPO_WARP rate="<<sr<<" ramp="<<ramp<<" cents="<<cents<<" stereoError="<<stereo<<" relativeRms="<<relativeResidual<<" audioNew="<<trace.allocations<<" audioDelete="<<trace.deallocations<<'\n';
    }
    for(unsigned rate:{44100u,48000u,96000u})for(double ratio:{.25,.5,2.,4.})for(double pitchFactor:{1.,std::exp2(32./1200)}){
        auto mono=std::make_shared<SampleAsset>();mono->sampleRate=rate;mono->stereo.resize(rate*6*2);
        for(unsigned i=0;i<rate*6;++i)mono->stereo[2*i]=mono->stereo[2*i+1]=float(.2*std::sin(i*2*std::numbers::pi*431.25/rate));
        mono->stereo[mono->stereo.size()-2]=mono->stereo.back()=0.f;
        auto stereo=std::make_shared<SampleAsset>(*mono);
        // The signed-zero difference lies beyond every analysis window used
        // here. It forces the two-channel reference without changing heard PCM.
        stereo->stereo.back()=-0.f;
        Document doc;doc.bpm=120*ratio;TempoWarpMap map(doc,rate,120);
        TempoStretchVoice actual(mono,map,256),reference(stereo,map,256);
        check(actual.setPitchFactor(pitchFactor) && reference.setPitchFactor(pitchFactor) &&
              actual.seek(0) && reference.seek(0),"Mono comparison could not prepare");
        probe::Allocations trace;std::array<float,512> a{},b{};double error=0;
        const unsigned total=rate*3/4;
        for(unsigned at=0;at<total;){
            const auto count=std::min({total-at,256u,1u+(at*37u)%256u});
            probe::enter(&trace);
            const bool processed=actual.process(std::span<float>(a.data(),2*count)) &&
                reference.process(std::span<float>(b.data(),2*count));
            probe::leave();check(processed,"Mono comparison process failed");
            for(unsigned i=0;i<2*count;++i)error=std::max(error,std::abs(double(a[i])-b[i]));
            at+=count;
        }
        std::cout<<"TEMPO_MONO rate="<<rate<<" ratio="<<ratio<<" pitch="<<pitchFactor<<" pcmError="<<error<<std::endl;
        check(error==0 && !trace.allocations && !trace.deallocations,
              "Mono stretch differs from stereo reference or allocates on audio");
    }
    for(unsigned rate:{44100u,48000u,96000u})for(bool loop:{false,true})for(double offset:{0.,.5}){
        auto source=std::make_shared<SampleAsset>();source->sampleRate=rate;source->stereo.resize(2042);
        for(unsigned i=0;i<source->stereo.size();++i)source->stereo[i]=float((int(i*127%997)-498)/512.);
        Document unity;unity.tempo={{"same",Beat(4),120,true},{"still-same",Beat(9),120,false}};
        TempoWarpMap mapping(unity,rate,120);check(mapping.unitRate(),"Equal tempo markers disabled identity mapping");
        TempoStretchVoice voice(source,mapping,256,loop);
        std::vector<float> heard(1240);probe::Allocations trace;
        probe::enter(&trace);
        bool ok=voice.setOriginFrame(1234,offset/rate) && voice.seek(2231);
        unsigned done=0,index=0;constexpr unsigned sizes[]{1,73,256,97};
        while(done<620){const auto n=std::min(sizes[index++%4],620-done);ok=voice.process(std::span<float>(heard.data()+done*2,n*2)) && ok;done+=n;}
        probe::leave();check(ok && !trace.allocations && !trace.deallocations,"Identity seek/process failed or allocated");
        auto sample=[&](unsigned at,unsigned channel){if(loop)at%=1021;return at<1021?source->stereo[at*2+channel]:0.f;};
        for(unsigned i=0;i<620;++i)for(unsigned channel=0;channel<2;++channel){
            const auto a=sample(997+i,channel);const float expected=offset==0?a:float(double(a)+(double(sample(998+i,channel))-a)*.5);
            check(offset==0?heard[i*2+channel]==expected:std::abs(heard[i*2+channel]-expected)<1e-7,
                  "Unity tempo altered original PCM, fractional offset, wrap or padding");
        }
        check(voice.position()==2851 && std::abs(voice.sourceFrame()-(1617+offset))<1e-8,"Identity clock drifted across blocks");
        unity.tempo.back().bpm=121;check(!TempoWarpMap(unity,rate,120).unitRate(),"Future tempo change incorrectly used identity path");
    }
    {
        auto source=std::make_shared<SampleAsset>();source->sampleRate=48000;source->stereo.resize(96000);
        for(unsigned i=0;i<48000;++i)source->stereo[i*2]=source->stereo[i*2+1]=float(.2*std::sin(2*std::numbers::pi*440*i/48000));
        Document unity;TempoStretchVoice voice(source,TempoWarpMap(unity,48000,120)),reference(source,TempoWarpMap(unity,48000,120));
        std::array<float,512> before{},actual{},expected{};check(voice.seek(0) && voice.process(before),"Identity transition setup failed");
        check(reference.setPitchFactor(2) && reference.seek(256),"Identity transition reference failed");
        probe::Allocations trace;probe::enter(&trace);const bool moved=voice.setPitchFactor(2) && voice.process(actual);probe::leave();
        check(moved && reference.process(expected) && actual==expected && !trace.allocations && !trace.deallocations,
              "Live transpose left identity at the wrong time or allocated");
        check(voice.setPitchFactor(1) && reference.setPitchFactor(1) && voice.process(actual) && reference.process(expected) && actual==expected,
              "Returning to unity reset a running spectral voice");
        check(voice.seek(0) && voice.process(actual) && std::equal(actual.begin(),actual.end(),source->stereo.begin()),
              "Explicit unity seek did not restore exact PCM playback");
    }
    for(unsigned length:{2u,997u,4099u})for(bool loop:{false,true}){
        auto source=std::make_shared<SampleAsset>();source->sampleRate=48000;source->stereo.resize(length*2);
        for(unsigned i=0;i<length*2;++i)source->stereo[i]=float(.02+(i*71%937)/4096.);
        auto expanded=std::make_shared<SampleAsset>();expanded->sampleRate=48000;
        // Pad beyond the planar-cache budget to keep the reference on the interleaved path.
        expanded->stereo.resize(1'048'577*2);
        constexpr unsigned prefix=24000;
        for(unsigned i=0;i<96000;++i)for(unsigned c=0;c<2;++c){
            const auto relative=std::int64_t(i);
            auto index=relative;
            if(loop){index%=length;if(index<0)index+=length;}
            if(index>=0 && index<length)expanded->stereo[i*2+c]=source->stereo[std::size_t(index)*2+c];
        }
        Document song;song.bpm=90;
        const auto offset=loop?double(prefix)/48000:0.;
        TempoStretchVoice actual(source,TempoWarpMap(song,48000,120,0,offset),256,loop);
        TempoStretchVoice reference(expanded,TempoWarpMap(song,48000,120,0,offset),256);
        check(actual.seek(0) && reference.seek(0),"Loop/padding fill reference could not seek");
        probe::Allocations trace;
        std::array<float,512> a{},b{};
        bool equal=true;
        probe::enter(&trace);
        for(unsigned n=0;n<192;++n){
            const unsigned count=n%2?73:256;
            equal=actual.process(std::span<float>(a.data(),count*2)) &&
                  reference.process(std::span<float>(b.data(),count*2)) && equal;
            for(unsigned i=0;i<count*2;++i)equal=equal && a[i]==b[i];
        }
        probe::leave();
        check(equal && !trace.allocations && !trace.deallocations,
              "Cached loop repetitions or zero padding differ from explicit interleaved PCM");
    }
    {
        auto source=std::make_shared<SampleAsset>();
        source->sampleRate=48000;
        source->stereo={-0.f,.25f,.375f,-.5f,.625f,-0.f};
        Document unity;
        for(bool loop:{false,true})for(auto start:{-3ll,-1ll,0ll,2ll,1000000000000ll}){
            TempoStretchVoice voice(source,TempoWarpMap(unity,48000,120),256,loop);
            check(voice.setOriginFrame(start<0?-start:0,.375/48000) && voice.seek(start<0?0:start),
                  "Fractional stereo lookup could not seek");
            std::array<float,512> actual{},expected{};
            const auto first=voice.sourceFrame();
            check(voice.process(actual),"Fractional stereo lookup could not render");
            scalarIdentity(source->stereo,expected,first,loop);
            for(std::size_t i=0;i<actual.size();++i)
                check(std::bit_cast<std::uint32_t>(actual[i])==std::bit_cast<std::uint32_t>(expected[i]),
                      "Fractional stereo lookup changed original interpolation, wrap or padding");
        }
    }
    {
        unsigned cases=0;std::uint64_t values=0;probe::Allocations trace;
        for(unsigned length:{2u,3u,17u,997u})for(bool loop:{false,true})for(std::int64_t start:{-8000ll,-1ll,0ll,1ll,997ll,1000000000000ll}){
            auto source=std::make_shared<SampleAsset>();source->sampleRate=48000;source->stereo.resize(length*2);
            for(unsigned i=0;i<length*2;++i)source->stereo[i]=i%11?float(int(i*71%937)-468)/4096:std::bit_cast<float>(std::uint32_t(0x80000000));
            Document song;TempoStretchVoice voice(source,TempoWarpMap(song,48000,120),2048,loop);
            check(voice.setOriginFrame(start<0?-start:0,0) && voice.seek(start<0?0:start),"Identity copy edge seek failed");
            std::array<float,4096> heard{},expected{};std::int64_t sourceFrame=start;bool same=true;
            probe::enter(&trace);
            for(unsigned n=0;n<32;++n){const unsigned sizes[]={1,7,64,127,256,2048};const auto count=sizes[n%6];auto out=std::span<float>(heard.data(),count*2);same=voice.process(out) && same;scalarIdentity(source->stereo,{expected.data(),count*2},double(sourceFrame),loop);for(unsigned i=0;i<count*2;++i)same=same && std::bit_cast<std::uint32_t>(heard[i])==std::bit_cast<std::uint32_t>(expected[i]);sourceFrame+=count;values+=count*2;}
            probe::leave();check(same && voice.sourceFrame()==double(sourceFrame),"Contiguous identity copy changed PCM bits, padding, loop or clock");++cases;
        }
        check(!trace.allocations && !trace.deallocations,"Identity block copy allocated in processing");
        auto source=std::make_shared<SampleAsset>();source->sampleRate=48000;source->stereo.resize(4099*2);for(unsigned i=0;i<source->stereo.size();++i)source->stereo[i]=float(int(i*71%937)-468)/4096;
        Document song;TempoStretchVoice voice(source,TempoWarpMap(song,48000,120),256,true);std::array<float,512> audio{};std::array<double,5> scalarMs{},copyMs{};double checksum=0;
        for(unsigned trial=0;trial<5;++trial){double sums[2]{};for(unsigned pass=0;pass<2;++pass){const bool scalar=(trial+pass)%2==0;check(voice.seek(0),"Identity benchmark seek failed");const auto begin=std::chrono::steady_clock::now();for(unsigned block=0;block<20000;++block){if(scalar)scalarIdentity(source->stereo,audio,double(block)*256,true);else check(voice.process(audio),"Identity benchmark process failed");sums[scalar?0:1]+=audio[block%audio.size()];}const auto elapsed=std::chrono::duration<double,std::milli>(std::chrono::steady_clock::now()-begin).count();(scalar?scalarMs[trial]:copyMs[trial])=elapsed;}check(sums[0]==sums[1],"Identity benchmark did not consume identical PCM");checksum+=sums[1];std::cout<<"TEMPO_IDENTITY_COPY trial="<<trial<<" scalarMs="<<scalarMs[trial]<<" copyMs="<<copyMs[trial]<<std::endl;}
        std::sort(scalarMs.begin(),scalarMs.end());std::sort(copyMs.begin(),copyMs.end());
        std::cout<<"TEMPO_IDENTITY_COPY_SUMMARY cases="<<cases<<" comparedValues="<<values<<" pcmBitsExact=1 audioNew="<<trace.allocations<<" audioDelete="<<trace.deallocations<<" scalarMedianMs="<<scalarMs[2]<<" copyMedianMs="<<copyMs[2]<<" ratio="<<copyMs[2]/scalarMs[2]<<" checksum="<<checksum<<std::endl;
    }
    {
        auto silent=std::make_shared<SampleAsset>();
        silent->sampleRate=48000;
        silent->stereo.resize(94);
        auto signedZero=std::make_shared<SampleAsset>(*silent);
        signedZero->stereo.back()=-0.f; // Force the original spectral path.
        for(bool loop:{false,true})for(double speed:{.5,1.,2.}){
            Document song;song.bpm=120*speed;
            TempoWarpMap map(song,48000,120);
            TempoStretchVoice prototype(silent,map,256,loop),reference(signedZero,map,256,loop);
            auto sibling=prototype.unpreparedSibling();
            auto &actual=*sibling;
            check(actual.inputLatency()==reference.inputLatency() && actual.outputLatency()==reference.outputLatency(),
                  "Silent sibling lost the backend latency");
            check(actual.setPitchFactor(1.25) && reference.setPitchFactor(1.25) &&
                  actual.seek(31) && reference.seek(31),"Silent spectral setup failed");
            std::array<float,512> a{},b{};
            probe::Allocations trace;
            probe::enter(&trace);
            bool same=true;
            for(unsigned block:{1u,63u,137u,256u}){
                const auto first=std::span(a).first(block*2),second=std::span(b).first(block*2);
                same=actual.process(first) && reference.process(second) && same &&
                    std::equal(first.begin(),first.end(),second.begin()) &&
                    actual.sourceFrame()==reference.sourceFrame() && actual.position()==reference.position();
            }
            probe::leave();
            check(same && !trace.allocations && !trace.deallocations,
                  "Silent spectral bypass changed samples, clock or allocation behavior");
        }
    }
    auto tiny=std::make_shared<SampleAsset>();tiny->sampleRate=48000;tiny->stereo={.1f,-.1f,.2f,-.2f};Document straight;TempoWarpMap clock(straight,48000,120);TempoStretchVoice looping(tiny,clock,256,true);check(looping.seek(100000),"Looped source seek failed");std::array<float,512> block{};check(looping.process(block),"Looped source exhausted");check(std::all_of(block.begin(),block.end(),[](float value){return std::isfinite(value);}),"Loop produced nonfinite samples");
    std::fill(block.begin(),block.end(),9.f);
    check(!looping.process(std::span<float>(block.data(),511)) &&
        std::all_of(block.begin(),block.begin()+511,[](float sample){return sample==0.f;}) &&
        block.back()==9.f,"Invalid stereo buffer was not cleared within its bounds");
    std::cout<<"PASS tempo warp core: musical integral, constant/ramped tempo, latency priming, pitch/stereo, clock rounding, prepared seek/loop, invalid requests and audio allocation trace\n";return 0;
}catch(const std::exception &e){probe::leave();std::cerr<<e.what()<<'\n';return 1;}}
