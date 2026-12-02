// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "instruments/sampler/StreamedSample.h"
#include <sndfile.h>
#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <limits>
#include <stdexcept>
#include <thread>
namespace cw {
static_assert(std::atomic<std::uint64_t>::is_always_lock_free && std::atomic<unsigned>::is_always_lock_free,
              "Sample streaming requires lock-free integer atomics");
struct StreamedSample::Impl {
    static constexpr std::uint64_t empty=std::numeric_limits<std::uint64_t>::max();
    static constexpr std::size_t queueSize=4096,hintCount=1024;
    enum : unsigned {Empty,Writing,Ready,Reading};
    struct Page {
        std::atomic<unsigned> state{Empty};
        std::atomic<std::uint64_t> tag{empty},stamp{0};
        std::atomic<bool> pinned{false};
        std::array<float,pageFrames*2> data{};
    };
    struct Close {void operator()(SNDFILE *f) const {if(f)sf_close(f);}};
    std::unique_ptr<SNDFILE,Close> file;
    SF_INFO info{};
    bool offline=false;
    std::unique_ptr<Page[]> pages;
    std::array<std::atomic<int>,hintCount> hints;
    std::array<std::atomic<std::uint64_t>,hintCount> pending{};
    std::array<std::uint64_t,queueSize> queue{};
    std::atomic<std::uint32_t> head{0},tail{0};
    std::atomic<bool> stop{false},error{false};
    std::atomic<std::uint64_t> misses{0},clock{1};
    std::array<float,pageFrames*2> monoInput{};
    sf_count_t nextFrame=-1;
    std::thread worker;
    Impl(const std::filesystem::path &path,bool mode):offline(mode){
#ifdef _WIN32
        file.reset(sf_wchar_open(path.c_str(),SFM_READ,&info));
#else
        file.reset(sf_open(path.c_str(),SFM_READ,&info));
#endif
        if(!file)throw std::runtime_error("Cannot open streaming sample");
        if(info.channels<1 || info.channels>2 || info.samplerate<8000 || info.samplerate>384000 || info.frames<2 || info.frames>(sf_count_t(1)<<48) || !info.seekable)
            throw std::runtime_error("Streaming requires seekable mono/stereo audio at 8-384 kHz");
        pages=std::make_unique<Page[]>(pageCount);for(auto &hint:hints)hint.store(-1);
        if(!offline)worker=std::thread([this]{run();});
    }
    ~Impl(){stop.store(true);if(worker.joinable())worker.join();}
    static std::size_t hash(std::uint64_t page){return std::size_t((page^(page>>16))*0x9e3779b97f4a7c15ULL)&(hintCount-1);}
    int find(std::uint64_t page) const noexcept {
        const auto hinted=hints[hash(page)].load(std::memory_order_relaxed);
        if(hinted>=0 && pages[hinted].tag.load(std::memory_order_acquire)==page && pages[hinted].state.load(std::memory_order_acquire)==Ready)return hinted;
        for(std::size_t i=0;i<pageCount;++i)if(pages[i].tag.load(std::memory_order_acquire)==page && pages[i].state.load(std::memory_order_acquire)==Ready)return int(i);
        return -1;
    }
    void enqueue(std::uint64_t page) noexcept {
        if(page>=std::uint64_t(info.frames+pageFrames-1)/pageFrames)return;
        if(const auto i=find(page);i>=0){pages[i].stamp.store(clock.fetch_add(1,std::memory_order_relaxed),std::memory_order_relaxed);return;}
        if(offline)return;const auto bucket=hash(page),key=page+1;
        if(pending[bucket].load(std::memory_order_relaxed)==key)return;
        const auto write=head.load(std::memory_order_relaxed),read=tail.load(std::memory_order_acquire);
        if(std::uint32_t(write-read)>=queueSize)return; // Retry next block; never block the producer.
        queue[write&(queueSize-1)]=page;pending[bucket].store(key,std::memory_order_relaxed);head.store(write+1,std::memory_order_release);
    }
    bool fill(std::uint64_t number) noexcept {
        if(find(number)>=0)return true;
        for(std::size_t i=0;i<pageCount;++i)if(pages[i].tag.load(std::memory_order_acquire)==number && pages[i].state.load(std::memory_order_acquire)==Reading)return true;
        int chosen=-1;std::uint64_t oldest=empty;
        for(std::size_t i=0;i<pageCount;++i){auto &p=pages[i];const auto state=p.state.load(std::memory_order_acquire);
            if(state==Empty){chosen=int(i);break;}
            if(state==Ready && !p.pinned.load(std::memory_order_relaxed)){const auto age=p.stamp.load(std::memory_order_relaxed);if(age<oldest){oldest=age;chosen=int(i);}}
        }
        if(chosen<0)return false;auto &page=pages[chosen];auto state=page.state.load(std::memory_order_acquire);
        if((state!=Empty && state!=Ready) || !page.state.compare_exchange_strong(state,Writing,std::memory_order_acq_rel))return false;
        if(state==Ready && page.pinned.load(std::memory_order_acquire)){page.state.store(Ready,std::memory_order_release);return false;}
        const auto first=sf_count_t(number*pageFrames),count=std::min(sf_count_t(pageFrames),info.frames-first);
        bool okay=count>0;
        if(okay && nextFrame!=first)okay=sf_seek(file.get(),first,SEEK_SET)==first;
        if(okay)okay=sf_readf_float(file.get(),monoInput.data(),count)==count;
        nextFrame=okay?first+count:-1;
        for(sf_count_t i=0;okay && i<count;++i){const auto left=monoInput[std::size_t(i)*info.channels],right=monoInput[std::size_t(i)*info.channels+(info.channels==2?1:0)];
            if(!std::isfinite(left) || !std::isfinite(right)){okay=false;break;}page.data[std::size_t(i)*2]=left;page.data[std::size_t(i)*2+1]=right;
        }
        if(!okay){error.store(true,std::memory_order_release);page.tag.store(empty,std::memory_order_relaxed);page.state.store(Empty,std::memory_order_release);return false;}
        page.stamp.store(clock.fetch_add(1,std::memory_order_relaxed),std::memory_order_relaxed);page.tag.store(number,std::memory_order_relaxed);page.state.store(Ready,std::memory_order_release);hints[hash(number)].store(chosen,std::memory_order_relaxed);return true;
    }
    void run() noexcept {
        while(!stop.load(std::memory_order_acquire)){
            const auto read=tail.load(std::memory_order_relaxed),write=head.load(std::memory_order_acquire);
            if(read==write){std::this_thread::sleep_for(std::chrono::milliseconds(1));continue;}
            const auto page=queue[read&(queueSize-1)];fill(page);auto key=page+1;
            pending[hash(page)].compare_exchange_strong(key,0,std::memory_order_relaxed);tail.store(read+1,std::memory_order_release);
        }
    }
    bool read(std::uint64_t frame,float &left,float &right,int &hint) noexcept {
        if(frame>=std::uint64_t(info.frames) || error.load(std::memory_order_acquire))return false;
        const auto number=frame/pageFrames;
        if(hint<0 || hint>=int(pageCount) || pages[hint].tag.load(std::memory_order_acquire)!=number)hint=find(number);
        if(hint<0 && offline && fill(number))hint=find(number);
        if(hint<0){enqueue(number);return false;}
        auto &page=pages[hint];unsigned state=Ready;
        if(!page.state.compare_exchange_strong(state,Reading,std::memory_order_acquire))return false;
        const bool matches=page.tag.load(std::memory_order_relaxed)==number;
        if(matches){const auto index=std::size_t(frame%pageFrames)*2;left=page.data[index];right=page.data[index+1];}
        page.state.store(Ready,std::memory_order_release);if(!matches){hint=-1;enqueue(number);}return matches;
    }
};
StreamedSample::StreamedSample(const std::filesystem::path &p,bool offline):impl_(std::make_unique<Impl>(p,offline)){}
StreamedSample::~StreamedSample()=default;
std::uint64_t StreamedSample::frames() const {return std::uint64_t(impl_->info.frames);}
int StreamedSample::sampleRate() const {return impl_->info.samplerate;}
bool StreamedSample::readFrame(std::uint64_t frame,float &left,float &right,int &hint) noexcept {
    if(impl_->read(frame,left,right,hint))return true;left=right=0;impl_->misses.fetch_add(1,std::memory_order_relaxed);return false;
}
void StreamedSample::request(std::uint64_t first,std::uint64_t end) noexcept {
    end=std::min(end,frames());if(first>=end)return;auto beginPage=first/pageFrames,last=(end-1)/pageFrames;
    last=std::min(last,beginPage+95);for(auto page=beginPage;page<=last;++page)impl_->enqueue(page);
}
bool StreamedSample::readyRange(std::uint64_t first,std::uint64_t end) const noexcept {
    if(impl_->offline)return !failed(); // Offline reads may synchronously fill cache pages.
    end=std::min(end,frames());if(first>=end)return true;
    const auto last=(end-1)/pageFrames;
    if(last-first/pageFrames>=96 || failed())return false;
    for(auto page=first/pageFrames;page<=last;++page)if(impl_->find(page)<0)return false;
    return true;
}
void StreamedSample::warm(std::uint64_t first,std::uint64_t end,bool pin){
    end=std::min(end,frames());if(first>=end)return;
    const auto beginPage=first/pageFrames,last=(end-1)/pageFrames;
    if(last-beginPage>=96 || (pin && last-beginPage>=16))throw std::invalid_argument("Streaming warmup range exceeds cache budget");
    const auto deadline=std::chrono::steady_clock::now()+std::chrono::seconds(5);
    for(auto page=beginPage;page<=last;++page){
        if(impl_->offline && !impl_->fill(page))throw std::runtime_error("Streaming sample decode failed");
        while(true){
            if(impl_->error.load())throw std::runtime_error("Streaming sample decode failed");
            const auto i=impl_->find(page);
            if(i>=0){
                if(!pin)break;
                auto &candidate=impl_->pages[i];unsigned state=Impl::Ready;
                if(candidate.state.compare_exchange_strong(state,Impl::Reading,std::memory_order_acquire)){
                    const bool matches=candidate.tag.load(std::memory_order_relaxed)==page;
                    if(matches)candidate.pinned.store(true,std::memory_order_release);
                    candidate.state.store(Impl::Ready,std::memory_order_release);if(matches)break;
                }
            }
            if(std::chrono::steady_clock::now()>=deadline)throw std::runtime_error("Streaming sample warmup timed out");
            impl_->enqueue(page);std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
    }
}
std::uint64_t StreamedSample::underruns() const noexcept {return impl_->misses.load(std::memory_order_relaxed);}
bool StreamedSample::failed() const noexcept {return impl_->error.load(std::memory_order_acquire);}
void StreamedSample::startRealtime(){
    if(!impl_->offline)return;
    impl_->worker=std::thread([owner=impl_.get()]{owner->run();});
    impl_->offline=false;
}
bool StreamedSample::realtime() const noexcept {return !impl_->offline;}
}
