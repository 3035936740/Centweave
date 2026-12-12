// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "engine/TempoWarp.h"
#include "engine/StretchBackend.h"
#include "engine/ScopedDspDenormals.h"
#include "engine/TempoSilenceMap.h"
#include <algorithm>
#include <array>
#include <atomic>
#ifdef CW_TEMPO_INVERSE_WORKER
#include <cstdlib>
#include <semaphore>
#include <thread>
#endif
#include <cmath>
#include <limits>
#include <optional>
#include <stdexcept>
#if defined(_M_X64) || defined(__SSE2__)
#include <emmintrin.h>
#endif
namespace cw {
#ifdef CW_TEMPO_INVERSE_WORKER
namespace {
std::atomic<TempoInverseWorker *> inverseInstance{nullptr};
}
struct TempoInverseWorker::Impl {
    enum State : unsigned { Empty, Writing, Queued, Running, Ready, Abandoned };
    struct Slot {
        std::atomic<unsigned> state{Empty};
        std::vector<std::complex<float>> spectrum;
        std::vector<float> time;
    };
    const std::size_t samples;
    std::array<Slot,32> slots;
    signalsmith::linear::RealFFT<float,false,true> fft;
    std::atomic<unsigned> nextSlot{0};
    std::atomic<bool> pending{false},stopping{false};
    std::atomic<std::uint64_t> offered{0},taken{0},missed{0},full{0};
    std::binary_semaphore signal{0};
    std::thread thread;

    explicit Impl(std::size_t size):samples(size),fft(size) {
        for(auto &slot:slots){
            slot.spectrum.resize(samples/2);
            slot.time.resize(samples);
        }
        thread=std::thread([this] { run(); });
    }
    ~Impl() {
        stopping.store(true,std::memory_order_release);
        wake();
        thread.join();
    }
    void wake() noexcept {
        if(!pending.exchange(true,std::memory_order_acq_rel))signal.release();
    }
    void run() noexcept {
        ScopedDspDenormals denormals;
        for(;;){
            signal.acquire();
            // Acquire submissions (including stop) coalesced into this wake.
            // A plain store can erase the final notification before join().
            pending.exchange(false,std::memory_order_acq_rel);
            if(stopping.load(std::memory_order_acquire))return;
            for(auto &slot:slots){
                unsigned state=Queued;
                if(!slot.state.compare_exchange_strong(state,Running,std::memory_order_acq_rel))continue;
                fft.ifft(slot.spectrum.data(),slot.time.data());
                state=Running;
                if(!slot.state.compare_exchange_strong(state,Ready,std::memory_order_release,std::memory_order_relaxed))
                    slot.state.store(Empty,std::memory_order_release);
            }
        }
    }
};

TempoInverseWorker::TempoInverseWorker(std::size_t samples):impl_(new Impl(samples)) {}
TempoInverseWorker::~TempoInverseWorker(){delete impl_;}
TempoInverseWorker *TempoInverseWorker::prepare(std::size_t samples) {
    static TempoInverseWorker worker(samples);
    if(worker.impl_->samples!=samples)return nullptr;
    inverseInstance.store(&worker,std::memory_order_release);
    return &worker;
}
TempoInverseWorker::Stats TempoInverseWorker::stats() noexcept {
    auto *worker=inverseInstance.load(std::memory_order_acquire);
    if(!worker)return {};
    const auto &s=*worker->impl_;
    return {s.offered.load(std::memory_order_relaxed),s.taken.load(std::memory_order_relaxed),
            s.missed.load(std::memory_order_relaxed),s.full.load(std::memory_order_relaxed)};
}
unsigned TempoInverseWorker::submit(const std::complex<float> *spectrum) noexcept {
    auto &s=*impl_;
    const auto start=s.nextSlot.fetch_add(1,std::memory_order_relaxed);
    for(unsigned n=0;n<s.slots.size();++n){
        const auto at=(start+n)%s.slots.size();
        auto &slot=s.slots[at];
        unsigned state=Impl::Empty;
        if(!slot.state.compare_exchange_strong(state,Impl::Writing,std::memory_order_acq_rel))continue;
        std::copy_n(spectrum,s.samples/2,slot.spectrum.data());
        slot.state.store(Impl::Queued,std::memory_order_release);
        s.offered.fetch_add(1,std::memory_order_relaxed);
        s.wake();
        return unsigned(at);
    }
    s.full.fetch_add(1,std::memory_order_relaxed);
    return noTicket;
}
float *TempoInverseWorker::borrow(unsigned ticket) noexcept {
    auto &s=*impl_;
    auto &slot=s.slots[ticket];
    unsigned state=slot.state.load(std::memory_order_acquire);
    // The only competing transitions are Queued -> Running -> Ready.
    for(;;){
        if(state==Impl::Ready){
            // The consumer holds the Ready slot until its overlap pass ends.
            s.taken.fetch_add(1,std::memory_order_relaxed);
            return slot.time.data();
        }
        const auto next=state==Impl::Running?Impl::Abandoned:Impl::Empty;
        if(slot.state.compare_exchange_strong(state,next,std::memory_order_acq_rel))break;
    }
    s.missed.fetch_add(1,std::memory_order_relaxed);
    return nullptr;
}
void TempoInverseWorker::release(unsigned ticket) noexcept {
    impl_->slots[ticket].state.store(Impl::Empty,std::memory_order_release);
}
void TempoInverseWorker::cancel(unsigned ticket) noexcept {
    if(ticket==noTicket)return;
    auto &slot=impl_->slots[ticket];
    unsigned state=slot.state.load(std::memory_order_acquire);
    while(!slot.state.compare_exchange_strong(state,state==Impl::Running?Impl::Abandoned:Impl::Empty,
                                              std::memory_order_acq_rel)){}
}
#endif
namespace {
void splitStereo(const float *pcm,float *left,float *right,unsigned frames) noexcept {
    unsigned n=0;
#if defined(_M_X64) || defined(__SSE2__)
    for(;n+4<=frames;n+=4){
        const auto a=_mm_loadu_ps(pcm+2*n);
        const auto b=_mm_loadu_ps(pcm+2*n+4);
        _mm_storeu_ps(left+n,_mm_shuffle_ps(a,b,_MM_SHUFFLE(2,0,2,0)));
        if(right!=left)_mm_storeu_ps(right+n,_mm_shuffle_ps(a,b,_MM_SHUFFLE(3,1,3,1)));
    }
#endif
    for(;n<frames;++n){
        left[n]=pcm[2*n];
        if(right!=left)right[n]=pcm[2*n+1];
    }
}

template<bool muted>
void joinStereo(float *pcm,const float *left,const float *right,unsigned frames) noexcept {
    unsigned n=0;
#if defined(_M_X64) || defined(__SSE2__)
    for(;n+4<=frames;n+=4){
        auto l=_mm_loadu_ps(left+n);
        auto r=_mm_loadu_ps(right+n);
        if constexpr (muted){
            l=_mm_mul_ps(l,_mm_setzero_ps());
            r=_mm_mul_ps(r,_mm_setzero_ps());
        }
        _mm_storeu_ps(pcm+2*n,_mm_unpacklo_ps(l,r));
        _mm_storeu_ps(pcm+2*n+4,_mm_unpackhi_ps(l,r));
    }
#endif
    for(;n<frames;++n){
        // Multiplication preserves the sign of a muted sample's zero.
        pcm[2*n]=muted?left[n]*0.f:left[n];
        pcm[2*n+1]=muted?right[n]*0.f:right[n];
    }
}

bool finiteStereoBlock(const float *left,const float *right,unsigned frames) noexcept {
    unsigned n=0;
#if defined(_M_X64) || defined(__SSE2__)
    // Test the IEEE-754 exponent without floating-point comparisons. Reducing
    // after the loop keeps the usual finite output path free of per-frame branches.
    const auto signMask=_mm_set1_epi32(0x7fffffff);
    const auto largestFinite=_mm_set1_epi32(0x7f7fffff);
    auto invalid=_mm_setzero_si128();
    for(;n+4<=frames;n+=4){
        const auto leftBits=_mm_and_si128(_mm_castps_si128(_mm_loadu_ps(left+n)),signMask);
        const auto rightBits=_mm_and_si128(_mm_castps_si128(_mm_loadu_ps(right+n)),signMask);
        invalid=_mm_or_si128(invalid,_mm_cmpgt_epi32(leftBits,largestFinite));
        invalid=_mm_or_si128(invalid,_mm_cmpgt_epi32(rightBits,largestFinite));
    }
    if(_mm_movemask_epi8(invalid))return false;
#endif
    for(;n<frames;++n)if(!std::isfinite(left[n]) || !std::isfinite(right[n]))return false;
    return true;
}

// Each entry belongs to one immutable PCM source and one STFT configuration.
class TempoAnalysisCache {
    using Complex = std::complex<float>;
    static constexpr std::size_t ways = 8, channels = 2;
    struct Entry {
        std::atomic_flag busy{};
        std::int64_t end = INT64_MIN;
    };
    std::array<Entry, ways*channels> entries_;
    std::vector<Complex> storage_;
    size_t bins_ = 0;

    static bool exchange(void *context, std::int64_t end, size_t channel,
                         Complex *spectrum, size_t bins, bool publish) noexcept {
        auto &cache = *static_cast<TempoAnalysisCache *>(context);
        if (channel >= channels || bins != cache.bins_) return false;
        auto hash = std::uint64_t(end);
        hash ^= hash >> 32;
        hash ^= hash >> 16;
        hash ^= hash >> 8;
        const auto index = (hash % ways) * channels + channel;
        auto &entry = cache.entries_[index];
        if (entry.busy.test_and_set(std::memory_order_acquire)) return false;
        auto *stored = cache.storage_.data() + index*bins;
        const bool hit = entry.end == end;
        if (publish && !hit) {
            std::copy_n(spectrum, bins, stored);
            entry.end = end;
        } else if (!publish && hit) {
            std::copy_n(stored, bins, spectrum);
        }
        entry.busy.clear(std::memory_order_release);
        return hit;
    }

public:
    void prepare(size_t bins) {
        constexpr size_t budget = 1024*1024;
        if (!bins || bins > budget/(ways*channels*sizeof(Complex))) return;
        storage_.resize(ways*channels*bins);
        bins_ = bins;
    }

    void attach(signalsmith::stretch::SignalsmithStretch<float> &stretch) noexcept {
        if (bins_) stretch.setSourceAnalysisCache(this, exchange);
    }
};

struct TempoSourceData {
    using ColdSourcePrefix=signalsmith::stretch::SignalsmithStretch<float>::ColdSourcePrefix;
    TempoSilenceMap envelope;
    std::array<std::vector<float>,2> planar;
    mutable TempoAnalysisCache analysis;
    std::optional<ColdSourcePrefix> coldSource;
    double coldRatio=0;

    const unsigned inputLatency,outputLatency,seekLength;

    TempoSourceData(const SampleAsset &source,std::size_t loopPadding,unsigned input,unsigned output,unsigned history,std::size_t analysisBins)
        :envelope(source.stereo),inputLatency(input),outputLatency(output),seekLength(history) {
        if(envelope.allPositiveZero())return;
        try {
            analysis.prepare(analysisBins);
        } catch (const std::bad_alloc &) {
            // The local transform remains available without the cache.
        }
        // Keep the interleaved source for exact identity playback. Bound the
        // optional extra copy and share it with all voices and onset workers.
        constexpr std::size_t planarBudget=8*1024*1024;
        const bool mono=envelope.identicalChannels();
        const auto frames=source.frames();
        const auto capacity=planarBudget/(sizeof(float)*(mono?1:2));
        if(frames>capacity)return;
        const auto padded=frames+std::min(loopPadding,capacity-frames);
        try{
            std::array<std::vector<float>,2> copy;
            copy[0].resize(padded);
            if(!mono)copy[1].resize(padded);
            splitStereo(source.stereo.data(),copy[0].data(),
                        mono?copy[0].data():copy[1].data(),unsigned(frames));
            // Extend each channel with whole repetitions before publishing.
            // Doubling the available prefix also handles two-frame loops.
            for(auto &channel:copy){
                for(auto filled=frames;filled<channel.size();){
                    const auto count=std::min(filled,channel.size()-filled);
                    std::copy_n(channel.data(),count,channel.data()+filled);
                    filled+=count;
                }
            }
            planar=std::move(copy);
        }catch(const std::bad_alloc &){
            // Scratch buffers still support the original interleaved source.
        }
    }
};
}
TempoWarpMap::TempoWarpMap(const Document &doc,double rate,double sourceBpm,double origin,double offset,double playbackRate)
    :tempo_(doc),rate_(rate),sourceBpm_(sourceBpm/playbackRate),origin_{origin,0,offset*rate}{
    validate(doc);
    if(!std::isfinite(rate) || rate<8000 || rate>384000 || !std::isfinite(sourceBpm) || sourceBpm<20 || sourceBpm>999 || !std::isfinite(origin) || std::abs(origin)>1000000 || !std::isfinite(offset) || std::abs(offset)>86400)throw std::invalid_argument("Invalid tempo warp mapping");
    if(!std::isfinite(playbackRate) || playbackRate<SamplerSettings::minPlaybackRate ||
       playbackRate>SamplerSettings::maxPlaybackRate)throw std::invalid_argument("Invalid sample playback speed");
    const auto initialBpm=tempo_.bpmAt(0);
    if(std::ranges::all_of(playbackTempoPoints(doc),[initialBpm](const auto &point){return point.bpm==initialBpm;})){
        constantBpm_=initialBpm;
        constantRatio_=constantBpm_/sourceBpm_;
        unitRate_=constantBpm_==sourceBpm_;
        origin_.frame=origin*60/constantBpm_*rate_;
    }
}
double TempoWarpMap::projectBeatAt(double seconds) const noexcept {
    return constantBpm_ ? (seconds-0.0)*constantBpm_/60+0.0 : tempo_.beatAt(seconds);
}
double TempoWarpMap::sourceFrameAt(std::int64_t frame,const Origin &origin) const noexcept{
    // Subtract before scaling so translated onsets read the same source
    // frames, even at integer boundaries in a non-unity tempo map.
    if(constantRatio_)return origin.offsetFrames+(double(frame)-origin.frame)*constantRatio_;
    return origin.offsetFrames+(projectBeatAt(double(frame)/rate_)-origin.beat)*60/sourceBpm_*rate_;
}
double TempoWarpMap::sourceFrameAt(std::int64_t frame) const noexcept{return sourceFrameAt(frame,origin_);}
std::optional<TempoWarpMap::Origin> TempoWarpMap::originAt(std::int64_t frame,double offset) const noexcept{
    const auto beat=projectBeatAt(double(frame)/rate_);
    if(!std::isfinite(beat) || std::abs(beat)>1000000 || !std::isfinite(offset) || std::abs(offset)>86400)return {};
    return Origin{beat,double(frame),offset*rate_};
}
bool TempoWarpMap::setOriginFrame(std::int64_t frame,double offset) noexcept{
    const auto origin=originAt(frame,offset);
    if(!origin)return false;
    origin_=*origin;
    return true;
}
namespace {
#ifndef CW_TEMPO_INVERSE_WORKER
std::atomic<std::uint64_t> nextTempoRenderState{1};
#endif
}
class TempoStretchVoice::Impl {
public:
    using ColdSourcePrefix=TempoSourceData::ColdSourcePrefix;
    std::shared_ptr<const SampleAsset> source;TempoWarpMap map;unsigned maximum;bool loop;
    std::shared_ptr<const TempoSourceData> prepared;
    std::optional<signalsmith::stretch::SignalsmithStretch<float>> stretch;
    std::array<std::vector<float>,2> input,output;std::array<float *,2> in{},out{};
    std::int64_t audibleFrame=0,processingFrame=0,readFrame=0;bool ready=false,identityActive=false;double pitchFactor=1;
    std::int64_t originFrame=0;
    double sourceOffset=0;
    bool explicitOrigin=false,justPrimed=false;
    std::uint64_t renderState=0;
    unsigned primingLeft=0;
    unsigned queuedFirst=0,queuedFrames=0;
#ifdef CW_TEMPO_STAGE_TRACE
    unsigned traceLane=8;
#endif
    // Source positions for the two spectral cursors. A seek initializes both;
    // each contiguous block promotes its exact endpoint to the next start.
    double mappedAudibleFrame=0,mappedProcessingFrame=0;
    Impl(std::shared_ptr<const SampleAsset> asset,TempoWarpMap mapping,unsigned block,bool looping,
         std::shared_ptr<const TempoSourceData> data={},bool warm=true,bool prepareSourcePrefix=false)
        :source(std::move(asset)),map(std::move(mapping)),maximum(block),loop(looping),prepared(std::move(data)){
        if(!source || source->stream || source->sampleRate!=map.outputRate() || source->stereo.size()%2 || source->frames()<2 || source->frames()>33554432 || block<1 || block>2048)throw std::invalid_argument("Tempo stretch requires prepared resident stereo PCM at output rate");
        // A shorter analysis hop removes the large quarter-speed pitch error.
        // Keep the 120 ms analysis window; changing its size also changes the
        // spectral resolution. Dynamic-tempo precision is tested separately.
        ScopedDspDenormals denormals;
        if(!prepared || !prepared->envelope.allPositiveZero()){
            stretch.emplace(0);
            stretch->configure(2,int(map.outputRate()*.12),int(map.outputRate()*.01),true,true);
#ifdef CW_TEMPO_INVERSE_WORKER
            if(map.outputRate()==48000 && std::getenv("CENTWEAVE_TEMPO_INVERSE_WORKER"))
                stretch->setInverseWorker(TempoInverseWorker::prepare(stretch->inverseFftSamples()));
#endif
        }
        std::shared_ptr<TempoSourceData> newSource;
        if(!prepared){
            const auto history=unsigned(stretch->seekLength());
            const auto capacity=std::max(history,maximum*4+2);
            newSource=std::make_shared<TempoSourceData>(*source,loop?capacity-1:0,
                unsigned(stretch->inputLatency()),unsigned(stretch->outputLatency()),history,stretch->analysisBinCount());
            prepared=newSource;
        }
        // Silent siblings use the exact backend latency measured when their
        // source was prepared. They need no independent FFT or input storage.
        if(prepared->envelope.allPositiveZero())stretch.reset();
        const auto capacity=std::max(prepared->seekLength,maximum*4+2);
        const bool sharedInput=prepared->envelope.identicalChannels();
        if(stretch){
            stretch->setIdenticalInputChannels(sharedInput);
            stretch->setTransposeFactor(1);
            prepared->analysis.attach(*stretch);
        }
        for(unsigned c=0;c<2;++c){
            if(stretch && (c==0 || !sharedInput))input[c].resize(capacity);
            output[c].resize(maximum);
            in[c]=c==1 && sharedInput?input[0].data():input[c].data();
            out[c]=output[c].data();
        }
        // Library seek/process paths contain vectors whose capacity must exist
        // before publication to an audio owner. Warm both with prepared buffers.
        if(warm && stretch){
            const auto samples=readInput(0,int(prepared->seekLength));
            stretch->seek(samples,int(prepared->seekLength),1);
            stretch->process(samples,1,out,1);
            stretch->reset();
        }
#ifndef CW_TEMPO_INVERSE_WORKER
        if(prepareSourcePrefix && newSource && stretch && map.constantRatio_>=.25 && map.constantRatio_<=4){
            const auto origin=map.origin_;
            try{
                ColdSourcePrefix prefix;
                if(stretch->allocateColdSourcePrefix(prefix) && map.setOriginFrame(0,0) && seek(0,nullptr,&prefix)){
                    newSource->coldSource.emplace(std::move(prefix));
                    newSource->coldRatio=map.constantRatio_;
                }
            }catch(...){
                // The source continues to use local analysis if preparation fails.
            }
            map.origin_=origin;
            stretch->reset();
            audibleFrame=processingFrame=readFrame=0;
            mappedAudibleFrame=mappedProcessingFrame=0;
        }
#else
        (void)prepareSourcePrefix;
#endif
    }
    std::array<const float *,2> readInput(std::int64_t first,int count) noexcept {
#ifdef CW_TEMPO_STAGE_TRACE
        const tempoTrace::StageScope inputTimer(tempoTrace::Stage::Input);
#endif
        if(count>0 && !prepared->planar[0].empty()){
            const auto frames=std::int64_t(source->frames());
            if(loop){first%=frames;if(first<0)first+=frames;}
            if(first>=0 && first<=std::int64_t(prepared->planar[0].size())-count){
                const auto *left=prepared->planar[0].data()+first;
                const auto *right=prepared->planar[1].empty()?left:prepared->planar[1].data()+first;
                return {left,right};
            }
        }
        fill(first,count);
        return {in[0],in[1]};
    }
    void fill(std::int64_t first,int count) noexcept {
        const auto frames=std::int64_t(source->frames());
        int written=0;
        if(loop){first%=frames;if(first<0)first+=frames;}
        else if(first<0){
            const auto padding=int(std::min<std::int64_t>(count,-first));
            std::fill_n(in[0],padding,0.f);
            if(in[1]!=in[0])std::fill_n(in[1],padding,0.f);
            written=padding;first+=padding;
        }
        while(written<count){
            if(first>=frames){
                if(loop)first=0;
                else{
                    std::fill_n(in[0]+written,count-written,0.f);
                    if(in[1]!=in[0])std::fill_n(in[1]+written,count-written,0.f);
                    break;
                }
            }
            const auto size=int(std::min<std::int64_t>(count-written,frames-first));
            const auto *pcm=source->stereo.data()+std::size_t(first)*2;
            splitStereo(pcm,in[0]+written,in[1]+written,unsigned(size));
            written+=size;first+=size;
        }
    }
    bool block(unsigned frames, bool shareAnalysis = true) {
        if(processingFrame>INT64_MAX-std::int64_t(frames))return false;
        const auto a=mappedProcessingFrame,b=map.sourceFrameAt(processingFrame+frames);
        if(!std::isfinite(a) || !std::isfinite(b) || std::abs(a)>1e15 || std::abs(b)>1e15 || b-a<.25*frames-1e-7 || b-a>4.*frames+1e-7)return false;
        const auto end=std::int64_t(std::floor(b))+prepared->inputLatency;const auto count=end-readFrame;
        if(count<0 || count>std::int64_t(std::max(prepared->seekLength,maximum*4+2)))return false;
        if(!stretch){
            // The complete immutable source, including loop repetitions
            // and out-of-range padding, is positive zero.
            for(auto *channel:out)std::fill_n(channel,frames,0.f);
        }else{
            const auto samples=readInput(readFrame,int(count));
            stretch->process(samples,int(count),out,int(frames),shareAnalysis ? readFrame : INT64_MIN);
        }
#ifdef CW_TEMPO_STAGE_TRACE
        const tempoTrace::StageScope outputTimer(tempoTrace::Stage::Output);
#endif
        readFrame=end;processingFrame+=frames;mappedProcessingFrame=b;
        return finiteStereoBlock(out[0],out[1],frames);
    }
    void copyIdentity(std::span<float> audio,double first) noexcept {
        const auto frames=std::int64_t(source->frames());
        if(first==std::floor(first)){
            // An integer identity mapping needs neither interpolation nor a
            // per-sample modulo. Copy immutable interleaved PCM in contiguous
            // runs, preserving all original float bits (including signed zero).
            auto position=std::int64_t(first);std::size_t written=0,total=audio.size()/2;
            if(loop){position%=frames;if(position<0)position+=frames;}
            else if(position<0){const auto padding=std::min<std::int64_t>(std::int64_t(total),-position);std::fill_n(audio.data(),std::size_t(padding)*2,0.f);written=std::size_t(padding);position+=padding;}
            while(written<total){
                if(position>=frames){if(loop)position=0;else{std::fill(audio.begin()+written*2,audio.end(),0.f);break;}}
                const auto count=std::min<std::size_t>(total-written,std::size_t(frames-position));
                std::copy_n(source->stereo.data()+std::size_t(position)*2,count*2,audio.data()+written*2);
                written+=count;position+=std::int64_t(count);
            }
            audibleFrame+=std::int64_t(total);processingFrame=audibleFrame;return;
        }
        const float silence[2]{};
        const auto *pcm=source->stereo.data();
        const auto frameData=[&](std::int64_t at){
            return at>=0 && at<frames?pcm+std::size_t(at)*2:silence;
        };
        for(std::size_t i=0;i<audio.size()/2;++i){
            const auto position=first+double(i);
            auto at=std::int64_t(std::floor(position));
            const auto fraction=position-double(at);
            if(loop){at%=frames;if(at<0)at+=frames;}
            const auto *a=frameData(at);
            // At very large positions even a fractional starting offset can
            // round to an integer later in the block. Preserve that PCM bitwise.
            if(fraction==0){
                audio[i*2]=a[0];audio[i*2+1]=a[1];
                continue;
            }
            const auto *b=frameData(loop && at+1==frames?0:at+1);
            for(unsigned channel=0;channel<2;++channel)
                audio[i*2+channel]=float(double(a[channel])+(double(b[channel])-a[channel])*fraction);
        }
        audibleFrame+=std::int64_t(audio.size()/2);processingFrame=audibleFrame;
    }
    // The receiver retains its allocation and computation lane. A freshly
    // borrowed voice needs all input history, a synchronized one only the delta.
    bool copyRenderedState(const Impl &from,std::size_t inputAdvance,std::int64_t shift) noexcept {
        if(!stretch->copyOnsetStateFrom(*from.stretch,inputAdvance))return false;
        audibleFrame=from.audibleFrame+shift;
        processingFrame=from.processingFrame+shift;
        readFrame=from.readFrame;
        mappedAudibleFrame=from.mappedAudibleFrame;
        mappedProcessingFrame=from.mappedProcessingFrame;
        queuedFirst=from.queuedFirst;
        queuedFrames=from.queuedFrames;
        for(unsigned c=0;c<2;++c)
            std::copy_n(from.out[c]+from.queuedFirst,from.queuedFrames,out[c]+queuedFirst);
        justPrimed=false;
        return true;
    }
    void clearPriming() noexcept {
        primingLeft=0;
        if(!stretch)return;
        stretch->setPrimingVerticalReuse(false);
        stretch->setColdSourcePrefix(nullptr,nullptr);
    }
    struct PrimingScope {
        Impl &voice;
        ~PrimingScope(){voice.clearPriming();}
    };
    bool copyColdCheckpointFrom(const Impl &from) noexcept {
        if(!stretch || !from.stretch || !from.primingLeft || !stretch->copyOnsetStateFrom(*from.stretch))
            return false;
        stretch->copyColdPrimingPositionFrom(*from.stretch);
        map.origin_=from.map.origin_;
        originFrame=from.originFrame;
        sourceOffset=from.sourceOffset;
        explicitOrigin=from.explicitOrigin;
        audibleFrame=from.audibleFrame;
        processingFrame=from.processingFrame;
        readFrame=from.readFrame;
        mappedAudibleFrame=from.mappedAudibleFrame;
        mappedProcessingFrame=from.mappedProcessingFrame;
        pitchFactor=from.pitchFactor;
        primingLeft=from.primingLeft;
        identityActive=ready=justPrimed=false;
        renderState=0;
        queuedFirst=queuedFrames=0;
        return true;
    }
    bool advancePriming(unsigned remaining,const PrimingCancellation *cancel) {
        while(primingLeft>remaining){
            if(cancel && cancel->requested(cancel->context))return false;
            const auto count=std::min({primingLeft,maximum,64u});
            if(!block(count,false))return false;
            primingLeft-=count;
        }
        return true;
    }
    bool completePriming(const PrimingCancellation *cancel,bool record=false) {
        if(!advancePriming(0,cancel) || (cancel && cancel->requested(cancel->context)))return false;
        if(record)return true;
        justPrimed=explicitOrigin && bool(stretch);
#ifndef CW_TEMPO_INVERSE_WORKER
        if(justPrimed)renderState=nextTempoRenderState.fetch_add(1,std::memory_order_relaxed);
#endif
        ready=true;return true;
    }
    bool seek(std::int64_t frame,const PrimingCancellation *cancel,ColdSourcePrefix *record=nullptr,
              const PrimingCheckpoint *checkpoint=nullptr) {
        if(primingLeft)clearPriming();
        ready=false;justPrimed=false;renderState=0;queuedFrames=queuedFirst=0;if(frame<0 || frame>INT64_MAX-std::int64_t(prepared->outputLatency)-2048)return false;
        if(cancel && cancel->requested(cancel->context))return false;
        const auto at=map.sourceFrameAt(frame),next=map.sourceFrameAt(frame+1);
        if( !std::isfinite(at) || std::abs(at)>1e15 || !std::isfinite(next) || next-at<.25-1e-7 || next-at>4+1e-7)return false;
        identityActive=!record && map.unitRate() && pitchFactor==1;
        if(identityActive){audibleFrame=processingFrame=frame;mappedAudibleFrame=at;ready=true;return true;}
        readFrame=std::int64_t(std::floor(at))+prepared->inputLatency;
        if(stretch){
            {
#ifdef CW_TEMPO_STAGE_TRACE
                auto *trace=tempoTrace::priming;
                const tempoTrace::StageScope timer(trace?&trace->reset:nullptr);
#endif
                stretch->reset();stretch->resetRandomSeed(0);
            }
#ifdef CW_TEMPO_STAGE_TRACE
            auto *trace=tempoTrace::priming;
            const tempoTrace::StageScope timer(trace?&trace->history:nullptr);
#endif
            const auto history=int(prepared->seekLength);
            const auto samples=readInput(readFrame-history,history);
            stretch->seek(samples,history,next-at);
        }
        audibleFrame=processingFrame=frame;
        mappedAudibleFrame=mappedProcessingFrame=at;
        // The seek initialized the complete predictor. The first live block
        // resumes the normal path even when the last priming hop is partial.
        const auto *replay=!record && prepared->coldSource && prepared->coldRatio==map.constantRatio_ &&
            explicitOrigin && originFrame==frame && sourceOffset==0 && frame<(std::int64_t(1)<<51)
            ? &*prepared->coldSource : nullptr;
        const PrimingScope predictionScope{*this};
        primingLeft=prepared->outputLatency;
        if(stretch){
            stretch->setPrimingVerticalReuse(true);
            stretch->setColdSourcePrefix(record,replay);
        }
#ifdef CW_TEMPO_STAGE_TRACE
        auto *trace=tempoTrace::priming;
        const tempoTrace::StageScope timer(trace?&trace->preRoll:nullptr);
#endif
        if(checkpoint){
            // Stop on an existing input/output dispatch boundary, without
            // changing the DSP block sizes even if the hop size varies.
            const auto step=std::min(64u,maximum);
            const auto prefix=(primingLeft*4/7)/step*step;
            if(prefix){
                if(!advancePriming(primingLeft-prefix,cancel))return false;
                if(checkpoint->destination.impl_->copyColdCheckpointFrom(*this))
                    checkpoint->completed(checkpoint->context);
            }
        }
        return completePriming(cancel,record!=nullptr);
    }
};
TempoStretchVoice::TempoStretchVoice(std::shared_ptr<const SampleAsset> source,TempoWarpMap map,unsigned maximum,
                                   bool loop,bool prepareSourcePrefix)
    :impl_(std::make_unique<Impl>(std::move(source),std::move(map),maximum,loop,nullptr,true,prepareSourcePrefix)){}
TempoStretchVoice::TempoStretchVoice(std::unique_ptr<Impl> impl):impl_(std::move(impl)){}
TempoStretchVoice::~TempoStretchVoice()=default;
std::unique_ptr<TempoStretchVoice> TempoStretchVoice::preparedAt(std::int64_t origin,std::int64_t at,double offset,double pitch,
        const PrimingCancellation *cancel,const TempoStretchVoice *primedSibling) const{
    if(cancel && cancel->requested(cancel->context))return {};
    const bool warm=impl_->map.unitRate() && pitch==1;
    auto result=std::unique_ptr<TempoStretchVoice>(new TempoStretchVoice(
        std::make_unique<Impl>(impl_->source,impl_->map,impl_->maximum,impl_->loop,impl_->prepared,warm)));
    if(cancel && cancel->requested(cancel->context))return {};
    if(primedSibling && result->reusePrimedOnset(*primedSibling,origin,at,offset,pitch))return result;
    if(!result->setOriginFrame(origin,offset) || !result->setPitchFactor(pitch) || !result->seek(at,cancel)){
        if(cancel && cancel->requested(cancel->context))return {};
        throw std::invalid_argument("Invalid prepared tempo onset");
    }
    return result;
}
std::unique_ptr<TempoStretchVoice> TempoStretchVoice::unpreparedSibling() const{return std::unique_ptr<TempoStretchVoice>(new TempoStretchVoice(std::make_unique<Impl>(impl_->source,impl_->map,impl_->maximum,impl_->loop,impl_->prepared)));}
TempoStretchVoice::SiblingFactory TempoStretchVoice::onsetSiblingFactory() const {
    return [source=impl_->source,map=impl_->map,maximum=impl_->maximum,loop=impl_->loop,
            prepared=impl_->prepared](double pitch) {
        // A spectral seek warms its own processing path. At identity speed
        // and pitch, warm it now for a later transpose on the audio owner.
        const bool warm=map.unitRate() && pitch==1;
        return std::unique_ptr<TempoStretchVoice>(new TempoStretchVoice(
            std::make_unique<Impl>(source,map,maximum,loop,prepared,warm)));
    };
}
bool TempoStretchVoice::seek(std::int64_t frame,const PrimingCancellation *cancel) noexcept{
    ScopedDspDenormals denormals;
    try{return impl_->seek(frame,cancel);}catch(...){impl_->ready=false;return false;}
}
bool TempoStretchVoice::seekWithColdCheckpoint(std::int64_t frame,const PrimingCancellation &cancel,
                                               const PrimingCheckpoint &checkpoint) noexcept {
    if(this==&checkpoint.destination || !checkpoint.completed || !canExchangeColdStartWorkspace(checkpoint.destination))
        return seek(frame,&cancel);
    ScopedDspDenormals denormals;
    try{return impl_->seek(frame,&cancel,nullptr,&checkpoint);}catch(...){impl_->ready=false;return false;}
}
bool TempoStretchVoice::resumeColdCheckpoint() noexcept {
    if(!impl_->primingLeft)return false;
    ScopedDspDenormals denormals;
    const Impl::PrimingScope scope{*impl_};
    try{return impl_->completePriming(nullptr);}catch(...){impl_->ready=false;return false;}
}
bool TempoStretchVoice::canStageColdStart(std::int64_t at,double offset,double pitch) const noexcept {
    const auto &voice=*impl_;
    const auto &map=voice.map;
    // Bound the projection and pre-roll to a constant, resident source
    // starting at the note's own origin. The caller has checked the pitch.
    return voice.stretch && (!map.unitRate() || pitch!=1) &&
           map.constantRatio_>.25 && map.constantRatio_<4 &&
           at>=0 && at<(std::int64_t(1)<<51) && offset>=0 && map.originAt(at,offset).has_value();
}
bool TempoStretchVoice::canExchangeColdStartWorkspace(const TempoStretchVoice &other) const noexcept {
#ifdef CW_TEMPO_INVERSE_WORKER
    (void)other;
    return false;
#else
    const auto &a=*impl_,&b=*other.impl_;
    return a.prepared==b.prepared && a.maximum==b.maximum && a.loop==b.loop &&
           a.stretch && b.stretch && a.map.outputRate()==b.map.outputRate() &&
           a.map.constantRatio_ && a.map.constantRatio_==b.map.constantRatio_ &&
           a.map.constantBpm_==b.map.constantBpm_ && a.map.sourceBpm_==b.map.sourceBpm_;
#endif
}
bool TempoStretchVoice::hasReusablePrimedOnset() const noexcept {
#ifdef CW_TEMPO_INVERSE_WORKER
    return false; // A partial hop may still own a worker ticket.
#else
    return impl_->justPrimed;
#endif
}
bool TempoStretchVoice::onsetTimelineMatches(std::int64_t origin,std::int64_t at,
                                           std::int64_t otherOrigin,std::int64_t otherAt,double offset) const noexcept {
    if(origin==otherOrigin && at==otherAt)return true;
    const auto &voice=*impl_;
    const auto &map=voice.map;
    constexpr std::int64_t limit=std::int64_t(1)<<51;
    if(at<0 || at>=limit || otherAt<0 || otherAt>=limit || origin<=-limit || origin>=limit ||
       otherOrigin<=-limit || otherOrigin>=limit || at-origin!=otherAt-otherOrigin)return false;
    if(map.unitRate())return true;
    // The bounded integer frame differences above are exactly represented.
    // With a constant ratio every seek and pre-roll read therefore agrees.
    return map.constantRatio_ && map.originAt(origin,offset) && map.originAt(otherOrigin,offset);
}
bool TempoStretchVoice::reusePrimedOnset(const TempoStretchVoice &source,std::int64_t origin,
                                       std::int64_t at,double offset,double factor) noexcept {
#ifdef CW_TEMPO_INVERSE_WORKER
    // An inverse transform can still own a worker ticket at a partial hop.
    // That state cannot be duplicated into another worker client.
    (void)source;(void)origin;(void)at;(void)offset;(void)factor;
    return false;
#else
    auto &to=*impl_;
    const auto &from=*source.impl_;
    if(!source.hasReusablePrimedOnset() || to.prepared!=from.prepared ||
       to.maximum!=from.maximum || to.loop!=from.loop || !to.stretch || from.sourceOffset!=offset ||
       from.pitchFactor!=factor || !onsetTimelineMatches(origin,at,from.originFrame,from.audibleFrame,offset))return false;
    const auto preroll=from.processingFrame-from.audibleFrame;
    const auto renderState=from.renderState;
    const auto mapping=to.map.originAt(origin,offset);
    if(!mapping || (this!=&source && !to.stretch->copyOnsetStateFrom(*from.stretch)))return false;
    if(to.primingLeft)to.clearPriming();
    // Commit after the copy succeeds so a failed offer leaves a live voice intact.
    to.map.origin_=*mapping;
    to.originFrame=origin;
    to.sourceOffset=offset;
    to.explicitOrigin=true;
    to.queuedFirst=to.queuedFrames=0;
    to.audibleFrame=at;
    to.processingFrame=at+preroll;
    to.readFrame=from.readFrame;
    to.mappedAudibleFrame=to.map.sourceFrameAt(at);
    to.mappedProcessingFrame=to.map.sourceFrameAt(to.processingFrame);
    to.pitchFactor=factor;
    to.identityActive=false;
    to.renderState=renderState;
    to.ready=to.justPrimed=true;
    return true;
#endif
}
bool TempoStretchVoice::reusePrimedPitchChange(const TempoStretchVoice &source,double factor) noexcept {
    const auto &voice=*impl_;
    return voice.ready && voice.identityActive && voice.explicitOrigin && factor!=1 &&
           reusePrimedOnset(source,voice.originFrame,voice.audibleFrame,voice.sourceOffset,factor);
}
std::uint64_t TempoStretchVoice::renderState() const noexcept {
    return impl_->ready?impl_->renderState:0;
}
bool TempoStretchVoice::canBorrowExactOnset(const TempoStretchVoice &source,std::int64_t origin,
                                          std::int64_t at,double offset,double factor) const noexcept {
    const auto &from=*source.impl_;
    return this!=&source && from.justPrimed && from.ready && from.renderState && !from.identityActive &&
           from.explicitOrigin && from.originFrame==origin && from.audibleFrame==at &&
           from.sourceOffset==offset && from.pitchFactor==factor && canExchangeColdStartWorkspace(source);
}
bool TempoStretchVoice::copyExactRenderedSibling(const TempoStretchVoice &source) noexcept {
    const auto &from=*source.impl_;
    if(this==&source || !from.ready || !from.renderState || from.identityActive ||
       !from.explicitOrigin || !canExchangeColdStartWorkspace(source))return false;
    if(from.justPrimed)
        return reusePrimedOnset(source,from.originFrame,from.audibleFrame,from.sourceOffset,from.pitchFactor);
    auto &to=*impl_;
    if(!to.copyRenderedState(from,SIZE_MAX,0))return false;
    if(to.primingLeft)to.clearPriming();
    to.map.origin_=from.map.origin_;
    to.originFrame=from.originFrame;
    to.sourceOffset=from.sourceOffset;
    to.explicitOrigin=true;
    to.pitchFactor=from.pitchFactor;
    to.identityActive=false;
    to.renderState=from.renderState;
    to.ready=true;
    return true;
}
bool TempoStretchVoice::canFollowRenderedSibling(const TempoStretchVoice &source,unsigned frames) const noexcept {
#ifdef CW_TEMPO_INVERSE_WORKER
    (void)source;(void)frames;
    return false;
#else
    const auto &to=*impl_;
    const auto &from=*source.impl_;
    if(this==&source || !frames || !to.ready || !from.ready || !to.renderState ||
       to.renderState!=from.renderState || to.prepared!=from.prepared || to.maximum!=from.maximum ||
       to.sourceOffset!=from.sourceOffset || to.pitchFactor!=from.pitchFactor ||
       to.loop!=from.loop || !to.stretch || !from.stretch)return false;
    const auto previousFrame=from.audibleFrame-frames;
    return onsetTimelineMatches(to.originFrame,to.audibleFrame,from.originFrame,previousFrame,to.sourceOffset);
#endif
}
bool TempoStretchVoice::followRenderedSibling(const TempoStretchVoice &source,unsigned frames) noexcept {
#ifdef CW_TEMPO_INVERSE_WORKER
    (void)source;(void)frames;
    return false;
#else
    if(!canFollowRenderedSibling(source,frames))return false;
    auto &to=*impl_;
    const auto &from=*source.impl_;
    const auto previousFrame=from.audibleFrame-frames;
    // The shared state and matching timeline guarantee the same input history
    // up to the follower's cursor. Only the newly written source frames changed.
    const auto inputAdvance=from.readFrame>=to.readFrame?std::size_t(from.readFrame-to.readFrame):SIZE_MAX;
    // Translated constant-tempo onsets retain the receiver's project clock.
    return to.copyRenderedState(from,inputAdvance,to.audibleFrame-previousFrame);
#endif
}
bool TempoStretchVoice::process(std::span<float> audio) noexcept {
#ifdef CW_TEMPO_STAGE_TRACE
    const tempoTrace::VoiceScope traceVoice(impl_->traceLane);
#endif
    ScopedDspDenormals denormals;
    const auto silence=[&]() noexcept {
        std::fill(audio.begin(),audio.end(),0.f);
        return false;
    };
    if(audio.size()%2 || audio.size()/2>impl_->maximum || !impl_->ready)return silence();
    const auto frames=unsigned(audio.size()/2);
    if(!frames)return true;
    impl_->justPrimed=false;
    if(impl_->audibleFrame>INT64_MAX-std::int64_t(frames))return silence();
    if(impl_->identityActive){
#ifdef CW_TEMPO_STAGE_TRACE
        const tempoTrace::StageScope outputTimer(tempoTrace::Stage::Output);
#endif
        const auto end=impl_->map.sourceFrameAt(impl_->audibleFrame+frames);
        if(!std::isfinite(end) || std::abs(end)>1e15){impl_->ready=false;return silence();}
        impl_->copyIdentity(audio,impl_->mappedAudibleFrame);
        impl_->mappedAudibleFrame=end;
        return true;
    }
    try{
        unsigned done=0;
        while(done<frames){
            if(!impl_->queuedFrames){
                const auto count=std::min(64u,impl_->maximum);
                if(!impl_->block(count)){impl_->ready=false;return silence();}
                impl_->queuedFirst=0;
                impl_->queuedFrames=count;
            }
#ifdef CW_TEMPO_STAGE_TRACE
            const tempoTrace::StageScope outputTimer(tempoTrace::Stage::Output);
#endif
            const auto count=std::min(frames-done,impl_->queuedFrames);
            // The next block is generated only after these planar frames
            // have been consumed, including across calls split at events.
            const auto *left=impl_->out[0]+impl_->queuedFirst;
            const auto *right=impl_->out[1]+impl_->queuedFirst;
            auto *destination=audio.data()+done*2;
            const auto mappedEnd=impl_->map.sourceFrameAt(impl_->audibleFrame+count);
            const auto &envelope=impl_->prepared->envelope;
            const auto gainMode=envelope.gainMode(impl_->mappedAudibleFrame,mappedEnd,impl_->loop);
            if(gainMode==TempoSilenceMap::GainMode::Varying){
                for(unsigned i=0;i<count;++i){
                    const auto sourceFrame=i?impl_->map.sourceFrameAt(impl_->audibleFrame+i):impl_->mappedAudibleFrame;
                    const auto gain=envelope.gainAt(sourceFrame,impl_->loop);
                    destination[i*2]=left[i]*gain;
                    destination[i*2+1]=right[i]*gain;
                }
            }else if(gainMode==TempoSilenceMap::GainMode::Muted){
                joinStereo<true>(destination,left,right,count);
            }else{
                joinStereo<false>(destination,left,right,count);
            }
            impl_->queuedFirst+=count;impl_->queuedFrames-=count;impl_->audibleFrame+=count;
            impl_->mappedAudibleFrame=mappedEnd;done+=count;
        }
        return true;
    }catch(...){impl_->ready=false;return silence();}
}
void TempoStretchVoice::setComputationLane(unsigned lane) noexcept{
#ifdef CW_TEMPO_STAGE_TRACE
    impl_->traceLane=lane;
#endif
    if(impl_->stretch)impl_->stretch->setSynthesisLane(lane);
}
bool TempoStretchVoice::setPitchFactor(double value) noexcept{
    if(!std::isfinite(value) || value<.25 || value>4)return false;
    if(value==impl_->pitchFactor)return true;
    if(impl_->primingLeft)impl_->clearPriming();
    impl_->justPrimed=false;
    impl_->renderState=0;
    if(impl_->stretch)impl_->stretch->setTransposeFactor(float(value));
    impl_->pitchFactor=value;
    // A live transpose leaves the identity path at its current audible clock.
    // Keep the spectral path thereafter; do not switch back mid-voice and jump
    // phase when an automation curve crosses unity again.
    if(impl_->ready && impl_->identityActive)return seek(impl_->audibleFrame);
    return true;
}
bool TempoStretchVoice::setOriginFrame(std::int64_t frame,double offset) noexcept{
    if(!impl_->map.setOriginFrame(frame,offset))return false;
    if(impl_->primingLeft)impl_->clearPriming();
#ifdef CW_TEMPO_INVERSE_WORKER
    if(impl_->stretch)impl_->stretch->cancelInverseTransforms();
#endif
    impl_->originFrame=frame;impl_->sourceOffset=offset;impl_->explicitOrigin=true;
    impl_->ready=impl_->justPrimed=false;impl_->renderState=0;impl_->queuedFrames=impl_->queuedFirst=0;return true;
}
bool TempoStretchVoice::identityMapping() const noexcept{return impl_->map.unitRate();}
bool TempoStretchVoice::looping() const noexcept{return impl_->loop;}
const void *TempoStretchVoice::workspaceSource() const noexcept{return impl_->prepared.get();}
bool TempoStretchVoice::matchesIdentityVoice(std::int64_t origin,std::int64_t at,double offset) const noexcept{
    return impl_->ready && impl_->identityActive && impl_->explicitOrigin &&
           impl_->audibleFrame==at && impl_->originFrame==origin && impl_->sourceOffset==offset;
}
std::int64_t TempoStretchVoice::position() const noexcept{return impl_->audibleFrame;}
double TempoStretchVoice::sourceFrame() const noexcept {
    if(impl_->ready)return impl_->mappedAudibleFrame;
    return impl_->map.sourceFrameAt(impl_->audibleFrame);
}
unsigned TempoStretchVoice::inputLatency() const noexcept{return impl_->prepared->inputLatency;}
unsigned TempoStretchVoice::outputLatency() const noexcept{return impl_->prepared->outputLatency;}
std::uint64_t TempoStretchVoice::sharedAnalysisHits() const noexcept {
    return impl_->stretch ? impl_->stretch->sharedAnalysisHits() : 0;
}
std::uint64_t TempoStretchVoice::coldSourceAnalysisHits() const noexcept {
    return impl_->stretch?impl_->stretch->coldSourceAnalysisHits():0;
}
}
