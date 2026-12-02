// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "instruments/sampler/TempoOnsetPool.h"
#include "engine/TempoWarp.h"
#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <mutex>
#include <optional>
#include <semaphore>
#include <thread>
#include <stdexcept>
namespace cw {
namespace {
constexpr std::size_t maxChordHelpers=TempoColdStartWorkers::capacity;
constexpr std::int64_t auditionChordWindowFrames=128;

// The same pair services prepared work and immediate starts. Only the
// background coordinators wait for completion of a submitted task.
class ChordHelper {
public:
    ChordHelper() noexcept {
        try {
            thread_=std::thread([this]{
                for(;;){
                    available_.acquire();
                    if(!job_)return;
                    const bool detached=detached_;
                    job_(context_,group_);
                    if(detached)release();
                    else finished_.release();
                }
            });
        } catch(...) {
            // An unavailable helper leaves the original serial path usable.
        }
    }
    ~ChordHelper(){
        if(!thread_.joinable())return;
        job_=nullptr;
        available_.release();
        thread_.join();
    }
    bool tryReserve() noexcept {
        return thread_.joinable() && !reserved_.test_and_set(std::memory_order_acquire);
    }
    void release() noexcept {reserved_.clear(std::memory_order_release);}

    template<class Task> void start(const Task &task,std::size_t group,bool detached=false) noexcept {
        context_=&task;
        group_=group;
        detached_=detached;
        job_=[](const void *context,std::size_t index) noexcept {
            (*static_cast<const Task *>(context))(index);
        };
        available_.release();
    }
    void finish() noexcept {
        finished_.acquire();
        release();
    }
private:
    std::atomic_flag reserved_{};
    std::binary_semaphore available_{0},finished_{0};
    const void *context_=nullptr;
    std::size_t group_=0;
    bool detached_=false;
    void (*job_)(const void *,std::size_t) noexcept=nullptr;
    std::thread thread_;
};

auto &chordHelpers(){
    static std::array<ChordHelper,maxChordHelpers> helpers;
    return helpers;
}
}
struct TempoColdStartWorkers::Impl {
    struct Job {
        enum State : unsigned {Idle,Working,Checkpoint,Cancelled,Ready,CheckpointStopped,Failed};
        static_assert(std::atomic<State>::is_always_lock_free);
        mutable std::atomic<State> state{Idle};
        std::unique_ptr<TempoStretchVoice> voice,checkpoint;
        TempoOnset key;
        double factor=1;

        void operator()(std::size_t) const noexcept {
            const TempoStretchVoice::PrimingCancellation cancel{
                &state,[](void *data) noexcept {
                    return static_cast<std::atomic<State> *>(data)->load(std::memory_order_acquire)==Cancelled;
                }
            };
            bool success=false;
            if(state.load(std::memory_order_acquire)==Working &&
               voice->setOriginFrame(key.origin,key.offset) && voice->setPitchFactor(factor)){
                if(checkpoint){
                    const TempoStretchVoice::PrimingCheckpoint publish{
                        *checkpoint,&state,[](void *data) noexcept {
                            auto &current=*static_cast<std::atomic<State> *>(data);
                            auto expected=Working;
                            current.compare_exchange_strong(expected,Checkpoint,
                                                            std::memory_order_release,std::memory_order_relaxed);
                        }
                    };
                    success=voice->seekWithColdCheckpoint(key.at,cancel,publish);
                }else success=voice->seek(key.at,&cancel);
            }
            // A published checkpoint already supplies a usable prefix even
            // if subsequent work on the main processor failed.
            auto current=state.load(std::memory_order_relaxed);
            while(current==Working || current==Checkpoint){
                const auto terminal=success?Ready:current==Checkpoint?CheckpointStopped:Failed;
                if(state.compare_exchange_strong(current,terminal,
                                                 std::memory_order_release,std::memory_order_relaxed))return;
            }
            state.store(Idle,std::memory_order_release);
        }

        State claim() noexcept {
            auto current=state.load(std::memory_order_acquire);
            // A helper may publish one checkpoint and then move to Ready.
            // A successful cancellation gives audio exclusive use of that checkpoint.
            while(current==Working || current==Checkpoint){
                if(state.compare_exchange_strong(current,Cancelled,std::memory_order_acq_rel))return current;
            }
            return current;
        }
        void cancel() noexcept {
            const auto current=claim();
            if(current==Ready || current==CheckpointStopped || current==Failed)
                state.store(Idle,std::memory_order_release);
        }
    };
    std::array<Job,maxChordHelpers> jobs;
    std::array<ChordHelper,maxChordHelpers> &helpers=chordHelpers();

    explicit Impl(const TempoStretchVoice &prototype) {
        for(auto &job:jobs)job.voice=prototype.unpreparedSibling();
#ifndef CW_TEMPO_INVERSE_WORKER
        for(auto &job:jobs){
            try{job.checkpoint=prototype.unpreparedSibling();}
            catch(const std::bad_alloc &){break;} // Full-result handoff still works.
        }
#endif
    }
    ~Impl() {
        // The instrument's exclusive, non-realtime destruction owns this
        // wait, just as it owns teardown of the ordinary preparation pools.
        for(auto &job:jobs){
            job.cancel();
            while(job.state.load(std::memory_order_acquire)==Job::Cancelled)
                std::this_thread::yield();
        }
    }
};
TempoColdStartWorkers::TempoColdStartWorkers(const TempoStretchVoice &voice):impl_(std::make_unique<Impl>(voice)){}
TempoColdStartWorkers::~TempoColdStartWorkers()=default;
unsigned TempoColdStartWorkers::start(const TempoOnset &key,double factor) noexcept {
    for(unsigned i=0;i<impl_->jobs.size();++i){
        auto &job=impl_->jobs[i];
        if(job.state.load(std::memory_order_acquire)!=Impl::Job::Idle)continue;
        const auto helper=std::find_if(impl_->helpers.begin(),impl_->helpers.end(),[](ChordHelper &candidate){
            return candidate.tryReserve();
        });
        if(helper==impl_->helpers.end())break;
        job.key=key;job.factor=factor;
        job.state.store(Impl::Job::Working,std::memory_order_release);
        helper->start(job,0,true);
        return i;
    }
    return unavailable;
}
TempoColdStartWorkers::Take TempoColdStartWorkers::take(unsigned index,std::unique_ptr<TempoStretchVoice> &voice,
                                                       const TempoOnset &key,double factor) noexcept {
    if(index>=impl_->jobs.size())return Take::Unavailable;
    auto &job=impl_->jobs[index];
    const auto state=job.claim();
    if(state==Impl::Job::Checkpoint || state==Impl::Job::CheckpointStopped){
        const bool adopted=voice && job.key==key && job.factor==factor && job.checkpoint &&
            voice->canExchangeColdStartWorkspace(*job.checkpoint) && job.checkpoint->resumeColdCheckpoint();
        if(adopted){
            voice.swap(job.checkpoint);
            job.checkpoint->setComputationLane(8);
        }
        if(state==Impl::Job::CheckpointStopped)job.state.store(Impl::Job::Idle,std::memory_order_release);
        return adopted?Take::Partial:Take::Unavailable;
    }
    if(state!=Impl::Job::Ready){
        if(state==Impl::Job::Failed)job.state.store(Impl::Job::Idle,std::memory_order_release);
        return Take::Unavailable;
    }
    bool adopted=false;
    if(voice && job.key==key && job.factor==factor){
        if(voice->canExchangeColdStartWorkspace(*job.voice) && job.voice->hasReusablePrimedOnset()){
            // Ready is the worker's last access. Return the unused voice
            // workspace to this job before publishing it Idle again.
            voice.swap(job.voice);
            job.voice->setComputationLane(8);
            adopted=true;
        }else adopted=voice->reusePrimedOnset(*job.voice,key.origin,key.at,key.offset,factor);
    }
    job.state.store(Impl::Job::Idle,std::memory_order_release);
    return adopted?Take::Full:Take::Unavailable;
}
void TempoColdStartWorkers::cancel(unsigned index) noexcept {
    if(index<impl_->jobs.size())impl_->jobs[index].cancel();
}

struct TempoOnsetPool::Impl {
    enum State:unsigned {Empty,Preparing,Ready,Returned,Returning};
    struct Node {std::atomic<unsigned> state{Empty};TempoOnset key;std::uint64_t generation=0,sequence=0;std::unique_ptr<TempoStretchVoice> processor;};
    struct Request {TempoOnset key;std::uint64_t sequence=0,generation=0;};
    struct PrimedSeed {
        std::unique_ptr<TempoStretchVoice> processor;
        std::uint64_t through=0,generation=0,loopEnd=UINT64_MAX;
    };
    using LoopSeeds=std::array<PrimedSeed,4>;
    static constexpr unsigned queueCapacity=128,maxRegularSlots=32,extraBurstSlots=8,maxPitchSlots=4;
    static constexpr unsigned maxSlots=maxRegularSlots+extraBurstSlots+maxPitchSlots;
    TempoStretchVoice::SiblingFactory makeSibling;
    const void *workspaceSource=nullptr;
    const std::shared_ptr<const TempoStretchVoice> nativeStart;
    const unsigned regularCapacity,scoreCapacity,pitchSlots,capacity,burstFrames;
    double root,fineFactor;
    bool identity=false;
    std::array<Node,maxSlots> nodes;
    std::array<Request,queueCapacity> queue{};
    std::array<std::atomic<std::uint64_t>,queueCapacity+1> cancellations{};
    std::array<std::atomic<std::uint64_t>,queueCapacity+1> finished{};
    std::array<Request,queueCapacity+1> recent{}; // Audio-owned dedup, including the in-flight job.
    std::atomic<std::uint64_t> write{0},read{0},completed{0},cycle{0},generation{0},auditionGeneration{0};std::atomic<std::int64_t> frame{0};
    std::uint64_t writeCursor=0; // Audio-owned tail, including the staged score deadline.
    std::atomic<std::uint64_t> requests{0},prepared{0},taken{0},expired{0},failed{0},full{0},cancelled{0},retired{0};
    std::atomic<std::uint64_t> reusedPriming{0},parallelAuditionStarts{0},parallelScoreStarts{0};
    const unsigned processors=std::thread::hardware_concurrency();
    std::array<ChordHelper,maxChordHelpers> *helpers=nullptr;
    // Only transitions between loop iterations need to publish both clock
    // fields together. The audio owner is the sole writer.
    std::atomic<std::uint64_t> clockRevision{0};
    std::atomic<bool> allowFutureCycles{true};
    std::atomic<std::uint64_t> loopEnd{UINT64_MAX};
    std::atomic<bool> stopping{false},wakePending{false};std::binary_semaphore signal{0};std::thread worker;
    Impl(std::unique_ptr<TempoStretchVoice> source,unsigned count,double rootHz,double fine,unsigned burst,unsigned livePitchSlots,
         std::shared_ptr<const TempoStretchVoice> rootOnset)
        :nativeStart(std::move(rootOnset)),regularCapacity(count),scoreCapacity(count+(burst?extraBurstSlots:0)),
         pitchSlots(burst?maxPitchSlots:std::min(livePitchSlots,maxPitchSlots)),capacity(scoreCapacity+pitchSlots),
         burstFrames(burst),root(rootHz),fineFactor(std::exp2(fine/1200)){
        // Prepared processors are lazy. A full voice budget can still stage
        // starts following a release, or optional first-pitch preparations.
        if(!source || !regularCapacity || regularCapacity>maxRegularSlots || (burst && livePitchSlots) ||
           !std::isfinite(root) || root<=0 || !std::isfinite(fineFactor) || fineFactor<=0)
            throw std::invalid_argument("Invalid tempo onset pool");
        makeSibling=source->onsetSiblingFactory();
        workspaceSource=source->workspaceSource();
        identity=source->identityMapping();
        if(processors>=4)helpers=&chordHelpers();
        // Use the already warmed processor for the first request. Keep only
        // its immutable configuration for constructing additional processors.
        nodes.front().processor=std::move(source);
        start();
    }
    ~Impl(){stop();}
    void wake() noexcept {if(!wakePending.exchange(true,std::memory_order_acq_rel))signal.release();}
    void start(){stopping.store(false,std::memory_order_release);worker=std::thread([this]{run();});wake();}
    void stop(){stopping.store(true,std::memory_order_release);wake();if(worker.joinable())worker.join();}
    void reset(){
        stop();
        for(auto r=read.load();r<writeCursor;++r)if(!isCancelled(queue[r%queueCapacity].sequence))cancelled.fetch_add(1,std::memory_order_relaxed);
        for(auto &tag:cancellations)tag.store(0,std::memory_order_relaxed);
        for(auto &tag:finished)tag.store(0,std::memory_order_relaxed);
        while(signal.try_acquire()){}wakePending.store(false,std::memory_order_relaxed);
        for(unsigned i=0;i<capacity;++i)nodes[i].state.store(Empty,std::memory_order_relaxed);
        clockRevision.store(0,std::memory_order_relaxed);
        allowFutureCycles.store(true,std::memory_order_relaxed);
        loopEnd.store(UINT64_MAX,std::memory_order_relaxed);
        writeCursor=0;write.store(0);read.store(0);completed.store(0);frame.store(0);cycle.store(0);generation.store(0);auditionGeneration.store(0);recent.fill({});start();
    }
    bool valid(const TempoOnset &key) const noexcept {
        const auto factor=(key.hz*fineFactor)/root;
        return key.id && key.at>=0 && (!key.pitchTransition || (pitchSlots && key.audition==(burstFrames==0))) &&
               std::isfinite(key.offset) && key.offset>=0 && key.offset<=86400 && std::isfinite(factor) && factor>=.25 && factor<=4;
    }
    bool isCancelled(std::uint64_t sequence) const noexcept {return sequence && cancellations[sequence%(queueCapacity+1)].load(std::memory_order_acquire)==sequence;}
    bool isFinished(std::uint64_t sequence) const noexcept {return sequence && finished[sequence%finished.size()].load(std::memory_order_acquire)==sequence;}
    void finish(std::uint64_t sequence) noexcept {finished[sequence%finished.size()].store(sequence,std::memory_order_release);}
    std::uint64_t versionFor(const TempoOnset &key) const noexcept {return (key.audition?auditionGeneration:generation).load(std::memory_order_acquire);}
    bool stale(const TempoOnset &key,std::uint64_t version,std::uint64_t sequence=0) const noexcept {
        if(version!=versionFor(key) || isCancelled(sequence))return true;
        if(key.audition)return false;
        if(std::uint64_t(key.at)>=loopEnd.load(std::memory_order_acquire))return true;
        const auto revision=clockRevision.load(std::memory_order_acquire);
        const auto current=cycle.load(std::memory_order_acquire);
        const auto at=frame.load(std::memory_order_acquire);
        // The worker can retry at its next cancellation poll. Never expire
        // an onset by comparing the new iteration with the old frame.
        if((revision&1) || revision!=clockRevision.load(std::memory_order_acquire))return false;
        return key.cycle<current || (key.cycle==current && key.at<at) ||
            (key.cycle>current && !allowFutureCycles.load(std::memory_order_acquire));
    }
    bool ready(const TempoOnset &key) const noexcept {
        // Only the coordinator binds a node to a key before preparation.
        // Acquiring Ready makes the key stable until audio returns the node.
        const auto version=versionFor(key);
        for(unsigned i=0;i<capacity;++i)if(nodes[i].state.load(std::memory_order_acquire)==Ready && nodes[i].generation==version && !isCancelled(nodes[i].sequence) && nodes[i].key==key)return true;
        return false;
    }
    void reap() noexcept {
        bool returned=false;
        for(unsigned i=0;i<capacity;++i){auto &node=nodes[i];if(node.state.load(std::memory_order_acquire)==Ready && stale(node.key,node.generation,node.sequence)){node.state.store(Returned,std::memory_order_release);retired.fetch_add(1,std::memory_order_relaxed);returned=true;}}
        if(returned)wake();
    }
    void flushRequests() noexcept {
        if(writeCursor==write.load(std::memory_order_relaxed))return;
        write.store(writeCursor,std::memory_order_release);
        wake();
    }
    TempoOnsetRequest tryRequest(const TempoOnset &key,bool batchScoreFrame) noexcept {
        reap();
        const auto version=versionFor(key);
        if(!valid(key) || stale(key,version))return TempoOnsetRequest::Unavailable;
        const bool defer=batchScoreFrame && !key.audition && !key.pitchTransition;
        if(writeCursor!=write.load(std::memory_order_relaxed)){
            const auto &previous=queue[(writeCursor-1)%queueCapacity].key;
            if(!defer || previous.at!=key.at || previous.cycle!=key.cycle)flushRequests();
        }
        const auto done=completed.load(std::memory_order_acquire);
        // Observe completion before Ready. Its release publishes the stable
        // node; reversing these reads can requeue a just-finished request.
        if(ready(key))return TempoOnsetRequest::Accepted;
        const auto w=writeCursor;
        // The audio owner writes recent before publishing the queue. The worker
        // advances a contiguous watermark. A chord may finish some requests
        // above that watermark before the remaining pitches are ready.
        auto slot=w%recent.size();
        for(auto sequence=w;sequence>done;--sequence){
            slot=slot?slot-1:recent.size()-1;
            const auto &r=recent[slot];
            if(r.generation==version && r.key==key && !isCancelled(sequence) && !isFinished(sequence))
                return TempoOnsetRequest::Accepted;
        }
        if(w==UINT64_MAX || w-read.load(std::memory_order_acquire)>=queueCapacity){
            flushRequests();
            full.fetch_add(1,std::memory_order_relaxed);
            return key.pitchTransition && !key.audition ? TempoOnsetRequest::Unavailable : TempoOnsetRequest::Full;
        }
        const Request job{key,w+1,version};queue[w%queueCapacity]=job;recent[w%(queueCapacity+1)]=job;
        ++writeCursor;
        requests.fetch_add(1,std::memory_order_relaxed);
        if(!defer)flushRequests();
        return TempoOnsetRequest::Accepted;
    }
    bool cancel(const TempoOnset &key) noexcept {
        const auto version=versionFor(key),done=completed.load(std::memory_order_acquire);
        bool found=false;
        // At most one in-flight plus queueCapacity pending jobs can exist.
        // Tags have an extra slot so a pending job cannot lose its cancellation
        // to a newer job reusing the ring. Ready nodes are returned directly.
        const auto written=writeCursor;
        auto slot=written%recent.size();
        for(auto sequence=written;sequence>done;--sequence){
            slot=slot?slot-1:recent.size()-1;
            const auto &r=recent[slot];
            if(r.generation!=version || r.key!=key || isFinished(sequence))continue;
            if(cancellations[sequence%cancellations.size()].exchange(sequence,std::memory_order_acq_rel)!=sequence)
                cancelled.fetch_add(1,std::memory_order_relaxed);
            found=true;
        }
        for(unsigned i=0;i<capacity;++i){auto &node=nodes[i];
            if(node.state.load(std::memory_order_acquire)!=Ready || node.generation!=version || node.key!=key)continue;
            if(!isCancelled(node.sequence))cancelled.fetch_add(1,std::memory_order_relaxed);
            node.state.store(Returned,std::memory_order_release);found=true;
        }
        if(found)wake();return found;
    }
    Node *claimAvailable(unsigned first,unsigned last) noexcept {
        for(unsigned i=first;i<last;++i){auto state=nodes[i].state.load(std::memory_order_acquire);
            if((state==Empty || state==Returned) && nodes[i].state.compare_exchange_strong(state,Preparing,std::memory_order_acq_rel))return &nodes[i];}
        return nullptr;
    }
    bool followsWithinBurst(const TempoOnset &earlier,const TempoOnset &later) const noexcept {
        // Cycle offsets unfold the transport clock, including across a loop seam.
        // Check addition before comparing so a wrapped timestamp cannot appear nearby.
        const auto first=std::uint64_t(earlier.at),next=std::uint64_t(later.at);
        if(first>UINT64_MAX-earlier.cycle || next>UINT64_MAX-later.cycle)return false;
        const auto start=first+earlier.cycle,end=next+later.cycle;
        return end>=start && end-start<=burstFrames;
    }
    Node *available(const Request &job) noexcept {
        if(job.key.pitchTransition)return claimAvailable(scoreCapacity,capacity);
        if(auto *node=claimAvailable(0,regularCapacity))return node;
        if(regularCapacity==scoreCapacity || job.key.audition)return nullptr;
        // A full regular pool is fine for sparse notes: let the next note
        // recycle its processor. Close starts need to coexist before playback.
        const auto nearby=std::any_of(nodes.begin(),nodes.begin()+regularCapacity,[&](const Node &node){
            return node.state.load(std::memory_order_acquire)==Ready &&
                   !node.key.audition && !stale(node.key,node.generation,node.sequence) &&
                   followsWithinBurst(node.key,job.key);
        });
        return nearby ? claimAvailable(regularCapacity,scoreCapacity) : nullptr;
    }
    std::uint64_t repeatingLoopEnd(const TempoOnset &key) const noexcept {
        return key.cycle && allowFutureCycles.load(std::memory_order_acquire)
            ? loopEnd.load(std::memory_order_acquire) : UINT64_MAX;
    }
    bool savePriming(const Request &job,const TempoStretchVoice &source,double factor,
                     std::unique_ptr<TempoStretchVoice> &seed) noexcept {
        // Keep the seed private. The audio owner may take a Ready node as
        // soon as it is published.
        try{
            if(!seed)seed=makeSibling(factor);
            return seed->reusePrimedOnset(source,job.key.origin,job.key.at,job.key.offset,factor);
        }catch(...){return false;}
    }
    void rememberPriming(const Request &job,const TempoStretchVoice &source,double factor,
                         PrimedSeed &burstSeed,LoopSeeds &loopSeeds) noexcept {
        if(!burstFrames || job.key.audition || !source.hasReusablePrimedOnset())return;
        const auto repeatEnd=repeatingLoopEnd(job.key);
        if(repeatEnd!=UINT64_MAX){
            const auto slot=std::find_if(loopSeeds.begin(),loopSeeds.end(),[&](const PrimedSeed &seed){
                return seed.generation!=job.generation || seed.loopEnd!=repeatEnd;
            });
            // Keep the first distinct starts of the loop. A longer loop must
            // not continually evict and copy seeds it won't use next time.
            if(slot!=loopSeeds.end()){
                slot->loopEnd=UINT64_MAX;
                if(savePriming(job,source,factor,slot->processor)){
                    slot->generation=job.generation;
                    slot->loopEnd=repeatEnd;
                    return;
                }
            }
        }
        if(burstSeed.generation==job.generation && burstSeed.through>job.sequence)return;
        const auto first=read.load(std::memory_order_relaxed);
        const auto queued=std::min<std::uint64_t>(write.load(std::memory_order_acquire)-first,extraBurstSlots);
        std::uint64_t through=0;
        // Only the worker advances read, so the producer cannot reuse these
        // slots during the scan. Note identity stays with each queued job.
        for(auto n=first;n<first+queued;++n){
            const auto &other=queue[n%queueCapacity];
            if(other.sequence>job.sequence && other.generation==job.generation && !other.key.audition &&
               other.key.offset==job.key.offset && other.key.hz==job.key.hz &&
               source.onsetTimelineMatches(job.key.origin,job.key.at,other.key.origin,other.key.at,job.key.offset) &&
               !stale(other.key,other.generation,other.sequence))through=other.sequence;
        }
        if(!through)return;
        burstSeed.through=0;
        if(savePriming(job,source,factor,burstSeed.processor)){
            burstSeed.through=through;
            burstSeed.generation=job.generation;
        }
    }
    struct CancellationProbe {
        const Impl &pool;
        const Request &job;
        bool cancelled=false;
        bool requested() noexcept {
            // Latch invalidation if the audio owner changes loop/session
            // state again before a preparation finishes.
            return cancelled=cancelled || pool.stopping.load(std::memory_order_acquire) ||
                pool.stale(job.key,job.generation,job.sequence);
        }
        TempoStretchVoice::PrimingCancellation token() noexcept {
            return {this,[](void *data) noexcept {return static_cast<CancellationProbe *>(data)->requested();}};
        }
    };
    using AuditionSeeds=std::array<std::unique_ptr<TempoStretchVoice>,4>;
    void rememberAudition(const Request &job,const TempoStretchVoice &processor,double factor,
                          AuditionSeeds &seeds,std::size_t seedCapacity,std::size_t &next) noexcept {
        if(!processor.hasReusablePrimedOnset())return;
        auto &seed=seeds[next];
        if(savePriming(job,processor,factor,seed))next=(next+1)%seedCapacity;
        else seed.reset();
    }
    struct PreparationState {
        PrimedSeed burst;
        LoopSeeds loops;
        AuditionSeeds audition;
        std::size_t nextAuditionSeed=0;
    };
    struct PreparationTask {
        Request job;
        Node *node;
        std::optional<std::size_t> matchingLoopSeed;
        bool success=false,reused=false,cancelled=false;
    };
    void prime(PreparationTask &task,const PreparationState &seeds,std::size_t auditionCapacity,
               const TempoStretchVoice *sibling=nullptr,std::mutex *seedAccess=nullptr) noexcept {
        const auto &job=task.job;
        const auto factor=(job.key.hz*fineFactor)/root;
        CancellationProbe probe{*this,job};
        const auto cancellation=probe.token();
        try{
            if(!probe.requested()){
                auto &processor=task.node->processor;
                // A reused audition slot can return a processor from an
                // older waveform. Retire it on this worker, before priming.
                if(processor && processor->workspaceSource()!=workspaceSource)processor.reset();
                auto fresh=processor?std::unique_ptr<TempoStretchVoice>{}:makeSibling(factor);
                auto &candidate=processor?*processor:*fresh;
                const auto copy=[&](const auto &seed){
                    return seed && candidate.reusePrimedOnset(*seed,job.key.origin,job.key.at,job.key.offset,factor);
                };
                task.reused=sibling && candidate.reusePrimedOnset(
                    *sibling,job.key.origin,job.key.at,job.key.offset,factor);
                if(!task.reused){
                    std::unique_lock<std::mutex> lock;
                    if(seedAccess)lock=std::unique_lock(*seedAccess);
                    if(job.key.audition){
                        task.reused=std::any_of(seeds.audition.begin(),seeds.audition.begin()+auditionCapacity,copy);
                    }else{
                        task.reused=seeds.burst.generation==job.generation && seeds.burst.through>=job.sequence &&
                            copy(seeds.burst.processor);
                        const auto repeatEnd=repeatingLoopEnd(job.key);
                        if(!task.reused && repeatEnd!=UINT64_MAX){
                            // Exact source matches survive edits to the score.
                            const auto seed=std::find_if(seeds.loops.begin(),seeds.loops.end(),[&](const PrimedSeed &entry){
                                return entry.loopEnd==repeatEnd && copy(entry.processor);
                            });
                            if(seed!=seeds.loops.end()){task.matchingLoopSeed=std::size_t(seed-seeds.loops.begin());task.reused=true;}
                        }
                    }
                }
                if(!task.reused)task.reused=copy(nativeStart);
                task.success=!probe.requested() && (task.reused ||
                    (candidate.setOriginFrame(job.key.origin,job.key.offset) &&
                     candidate.setPitchFactor(factor) && candidate.seek(job.key.at,&cancellation)));
                if(task.success && fresh)processor=std::move(fresh);
            }
        }catch(...){task.success=false;}
        task.cancelled=probe.requested();
    }
    void publish(PreparationTask &task,PreparationState &seeds,std::size_t auditionCapacity) noexcept {
        const auto &job=task.job;
        auto &node=*task.node;
        const auto invalid=[&]{
            return task.cancelled || stopping.load(std::memory_order_acquire) || stale(job.key,job.generation,job.sequence);
        };
        if(task.success && !task.reused && !invalid()){
            const auto factor=(job.key.hz*fineFactor)/root;
            if(job.key.audition)
                rememberAudition(job,*node.processor,factor,seeds.audition,auditionCapacity,seeds.nextAuditionSeed);
            else rememberPriming(job,*node.processor,factor,seeds.burst,seeds.loops);
        }
        if(invalid()){
            if(!isCancelled(job.sequence))expired.fetch_add(1,std::memory_order_relaxed);
            node.state.store(Returned,std::memory_order_release);
        }else if(!task.success){
            failed.fetch_add(1,std::memory_order_relaxed);
            node.state.store(Returned,std::memory_order_release);
        }else{
            if(task.matchingLoopSeed)seeds.loops[*task.matchingLoopSeed].generation=job.generation;
            if(task.reused)reusedPriming.fetch_add(1,std::memory_order_relaxed);
            prepared.fetch_add(1,std::memory_order_relaxed);
            node.state.store(Ready,std::memory_order_release);
        }
    }
    bool prepareChord(const Request &firstJob,Node &firstNode,PreparationState &seeds,
                      std::size_t auditionCapacity) noexcept {
        const auto &first=firstJob.key;
        if(first.pitchTransition || !helpers || (!first.audition && (!burstFrames || processors<6)))return false;
        const auto firstUnread=read.load(std::memory_order_relaxed);
        const auto published=write.load(std::memory_order_acquire);
        if(firstUnread==published)return false;
        std::array<PreparationTask,extraBurstSlots> tasks{};
        std::array<std::size_t,extraBurstSlots> groups{};
        std::array<std::size_t,1+maxChordHelpers> leaders{};
        std::array<ChordHelper *,maxChordHelpers> reserved{};
        tasks[0]={firstJob,&firstNode};
        std::size_t count=1,groupCount=1;
        for(auto index=firstUnread;index<published && count<tasks.size();++index){
            const auto next=queue[index%queueCapacity];
            const auto &key=next.key;
            const bool chord=first.audition
                ? key.at>=first.at && key.at-first.at<=auditionChordWindowFrames && key.scope==first.scope
                : key.at==first.at && key.cycle==first.cycle;
            if(key.audition!=first.audition || key.pitchTransition || !chord ||
               next.generation!=firstJob.generation || stale(key,next.generation,next.sequence) || ready(key))
                break;

            // Different clips can share a deadline. A repeated pitch only
            // shares the DSP state when the entire source read also matches.
            const auto groupEnd=leaders.begin()+groupCount;
            const auto leader=std::find_if(leaders.begin(),groupEnd,[&](std::size_t i){
                const auto &earlier=tasks[i].job.key;
                return earlier.hz==key.hz && earlier.origin==key.origin &&
                    earlier.at==key.at && earlier.offset==key.offset;
            });
            const bool newGroup=leader==groupEnd;
            ChordHelper *helper=nullptr;
            if(newGroup){
                if(groupCount==leaders.size())break;
                const auto slot=std::find_if(helpers->begin(),helpers->end(),
                    [](ChordHelper &candidate){return candidate.tryReserve();});
                if(slot==helpers->end())break;
                helper=&*slot;
            }
            auto *node=available(next);
            if(!node){
                if(helper)helper->release();
                break;
            }
            groups[count]=std::size_t(leader-leaders.begin());
            if(newGroup){
                reserved[groupCount-1]=helper;
                leaders[groupCount++]=count;
            }
            tasks[count++]={next,node};
            node->key=key;node->generation=next.generation;node->sequence=next.sequence;
        }
        if(count==1)return false;

        // Only the preparation threads use this mutex. Each group copies its
        // sibling before releasing any node to the audio owner.
        std::mutex seedAccess;
        const auto primeGroup=[&](std::size_t group) noexcept {
            const TempoStretchVoice *sibling=nullptr;
            for(auto i=leaders[group];i<count;++i){
                if(groups[i]!=group)continue;
                auto &task=tasks[i];
                prime(task,seeds,auditionCapacity,sibling,&seedAccess);
                if(!sibling && task.success && !task.cancelled &&
                   task.node->processor->hasReusablePrimedOnset())sibling=task.node->processor.get();
            }
            const std::lock_guard lock(seedAccess);
            for(auto i=leaders[group];i<count;++i)if(groups[i]==group){
                publish(tasks[i],seeds,auditionCapacity);
                finish(tasks[i].job.sequence);
            }
        };
        for(std::size_t group=1;group<groupCount;++group)reserved[group-1]->start(primeGroup,group);
        primeGroup(0);
        for(std::size_t group=1;group<groupCount;++group)reserved[group-1]->finish();
        if(groupCount>1)
            (first.audition?parallelAuditionStarts:parallelScoreStarts).fetch_add(groupCount,std::memory_order_relaxed);
        // Readers can take completed nodes immediately. Keep the request
        // watermark contiguous so the audio owner can still cancel slow jobs.
        completed.store(tasks[count-1].job.sequence,std::memory_order_release);
        read.store(firstUnread+count-1,std::memory_order_release);
        return true;
    }
    void run() noexcept {
        Request job;bool pending=false;PreparationState seeds;
        const auto auditionCapacity=std::min<std::size_t>(regularCapacity,seeds.audition.size());
        for(;;){
            signal.acquire();
            // A producer can merge its wake into the already posted signal.
            // Acquire that producer's publication before checking stop/work.
            wakePending.exchange(false,std::memory_order_acq_rel);
            if(stopping.load(std::memory_order_acquire))break;
            while(!stopping.load(std::memory_order_acquire)){
                if(!pending){const auto r=read.load(std::memory_order_relaxed);if(r==write.load(std::memory_order_acquire))break;job=queue[r%queueCapacity];read.store(r+1,std::memory_order_release);pending=true;}
                if(stale(job.key,job.generation,job.sequence)){if(!isCancelled(job.sequence))expired.fetch_add(1,std::memory_order_relaxed);completed.store(job.sequence,std::memory_order_release);pending=false;continue;}
                if(ready(job.key)){completed.store(job.sequence,std::memory_order_release);pending=false;continue;}
                auto *node=available(job);
                if(!node){
                    // An optional score bend can fall back in-place. Holding
                    // it at the queue head would stop later Note On requests.
                    if(!job.key.pitchTransition || job.key.audition)break;
                    full.fetch_add(1,std::memory_order_relaxed);
                    completed.store(job.sequence,std::memory_order_release);
                    pending=false;
                    continue;
                }
                node->key=job.key;node->generation=job.generation;node->sequence=job.sequence;
                if(!prepareChord(job,*node,seeds,auditionCapacity)){
                    PreparationTask task{job,node};
                    prime(task,seeds,auditionCapacity);
                    publish(task,seeds,auditionCapacity);
                    completed.store(job.sequence,std::memory_order_release);
                }
                pending=false;
            }
        }
        if(pending && !isCancelled(job.sequence))cancelled.fetch_add(1,std::memory_order_relaxed);
    }
};
TempoOnsetPool::TempoOnsetPool(std::unique_ptr<TempoStretchVoice> p,unsigned c,double root,double fine,
                               unsigned burstFrames,unsigned auditionPitchSlots,
                               std::shared_ptr<const TempoStretchVoice> nativeStart)
    :impl_(std::make_unique<Impl>(std::move(p),c,root,fine,burstFrames,auditionPitchSlots,std::move(nativeStart))){}
TempoOnsetPool::~TempoOnsetPool()=default;
void TempoOnsetPool::reset(){impl_->reset();}
unsigned TempoOnsetPool::auditionPitchCapacity() const noexcept{return impl_->burstFrames?0:impl_->pitchSlots;}
bool TempoOnsetPool::identityMapping() const noexcept{return impl_->identity;}
std::optional<double> TempoOnsetPool::pitchFactor(double hz,double sampleRate) const noexcept {
    hz*=impl_->fineFactor;
    if(!std::isfinite(hz) || hz<=0 || hz>=sampleRate/2)return {};
    const auto factor=hz/impl_->root;
    if(factor<.25 || factor>4)return {};
    return factor;
}
TempoOnsetRequest TempoOnsetPool::tryRequest(const TempoOnset &key,bool batchScoreFrame) noexcept{return impl_->tryRequest(key,batchScoreFrame);}
void TempoOnsetPool::flushRequests() noexcept {impl_->flushRequests();}
bool TempoOnsetPool::cancel(const TempoOnset &key) noexcept{return impl_->cancel(key);}
bool TempoOnsetPool::ready(const TempoOnset &key) const noexcept{impl_->reap();return !impl_->stale(key,impl_->versionFor(key)) && impl_->ready(key);}
bool TempoOnsetPool::take(const TempoOnset &key,std::unique_ptr<TempoStretchVoice> &voice) noexcept {
    impl_->reap();const auto version=impl_->versionFor(key);
    if((!voice && !key.audition) || impl_->stale(key,version))return false;
    for(unsigned i=0;i<impl_->capacity;++i){
        auto &node=impl_->nodes[i];
        if(node.state.load(std::memory_order_acquire)!=Impl::Ready || node.generation!=version ||
           impl_->isCancelled(node.sequence) || node.key!=key)continue;
        voice.swap(node.processor);
        if(node.sequence>impl_->completed.load(std::memory_order_acquire))impl_->finish(node.sequence);
        node.state.store(Impl::Returned,std::memory_order_release);
        impl_->taken.fetch_add(1,std::memory_order_relaxed);
        impl_->wake();return true;
    }
    return false;
}
bool TempoOnsetPool::reuseReadyScoreStart(const TempoOnset &key,TempoStretchVoice &voice,double factor) noexcept {
    const auto version=impl_->versionFor(key);
    if(impl_->stale(key,version))return false;
    for(unsigned i=0;i<impl_->scoreCapacity;++i){
        const auto &node=impl_->nodes[i];
        // Ready remains owned by the audio consumer until it returns the node.
        if(node.state.load(std::memory_order_acquire)==Impl::Ready && node.key.canShareScoreStartWith(key) &&
           !impl_->stale(node.key,node.generation,node.sequence) &&
           voice.reusePrimedOnset(*node.processor,key.origin,key.at,key.offset,factor))return true;
    }
    return false;
}
void TempoOnsetPool::recycle(std::unique_ptr<TempoStretchVoice> &voice) noexcept {
    if(!voice)return;
    for(unsigned i=0;i<impl_->regularCapacity;++i){auto &node=impl_->nodes[i];unsigned empty=Impl::Empty;if(node.state.compare_exchange_strong(empty,Impl::Returning,std::memory_order_acq_rel)){voice.swap(node.processor);node.state.store(Impl::Returned,std::memory_order_release);impl_->wake();return;}}
}
void TempoOnsetPool::advance(std::uint64_t cycle,std::int64_t frame,std::uint64_t generation,std::optional<std::uint64_t> auditionGeneration,bool allowFutureCycles,std::uint64_t loopEnd) noexcept {
    // Only the audio owner writes this flag. Avoid an atomic read-modify-write
    // for every track on every unchanged callback.
    const bool wasAllowed=impl_->allowFutureCycles.load(std::memory_order_relaxed);
    const auto previousEnd=impl_->loopEnd.load(std::memory_order_relaxed);
    if((wasAllowed && !allowFutureCycles) || loopEnd<previousEnd){
        // Persist cancellations even if the worker misses a brief toggle.
        const auto done=impl_->completed.load(std::memory_order_acquire);
        const auto written=impl_->writeCursor;
        for(auto sequence=done+1;sequence && sequence<=written;++sequence){
            const auto &request=impl_->recent[(sequence-1)%impl_->recent.size()];
            if(request.key.audition || impl_->isFinished(sequence))continue;
            const bool outsideLoop=std::uint64_t(request.key.at)>=loopEnd;
            const bool futureDisabled=!allowFutureCycles && request.key.cycle>cycle;
            if(!outsideLoop && !futureDisabled)continue;
            auto &tag=impl_->cancellations[request.sequence%impl_->cancellations.size()];
            if(tag.exchange(request.sequence,std::memory_order_acq_rel)!=request.sequence)
                impl_->cancelled.fetch_add(1,std::memory_order_relaxed);
        }
    }
    // Publish both restrictions after marking requests, so the worker
    // can distinguish explicit cancellation from a missed playback deadline.
    if(wasAllowed!=allowFutureCycles)
        impl_->allowFutureCycles.store(allowFutureCycles,std::memory_order_release);
    if(previousEnd!=loopEnd)impl_->loopEnd.store(loopEnd,std::memory_order_release);
    if(cycle!=impl_->cycle.load(std::memory_order_relaxed)){
        const auto revision=impl_->clockRevision.load(std::memory_order_relaxed);
        impl_->clockRevision.store(revision+1,std::memory_order_release);
        impl_->frame.store(frame,std::memory_order_release);
        impl_->cycle.store(cycle,std::memory_order_release);
        impl_->clockRevision.store(revision+2,std::memory_order_release);
    }else impl_->frame.store(frame,std::memory_order_release);
    impl_->generation.store(generation,std::memory_order_release);
    impl_->auditionGeneration.store(auditionGeneration.value_or(generation),std::memory_order_release);
    impl_->reap();if(impl_->write.load(std::memory_order_acquire)!=impl_->completed.load(std::memory_order_acquire))impl_->wake();
}
TempoOnsetPoolStats TempoOnsetPool::stats() const noexcept{return {impl_->requests.load(),impl_->prepared.load(),impl_->taken.load(),impl_->expired.load(),impl_->failed.load(),impl_->full.load(),impl_->cancelled.load(),impl_->retired.load(),impl_->reusedPriming.load(),impl_->parallelAuditionStarts.load(),impl_->parallelScoreStarts.load()};}
}
