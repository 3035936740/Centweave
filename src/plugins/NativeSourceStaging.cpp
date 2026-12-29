// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "plugins/NativeSourceStaging.h"
#include "plugins/DirectPluginThread.h"
#include "platform/Process.h"
#include "plugins/PluginHost.h"
#include "plugins/RemoteInstrument.h"
#ifdef _WIN64
#include "platform/windows/WindowOwner.h"
#endif
#include "instruments/BuiltinFactory.h"
#include "core/Paths.h"
#include <algorithm>
#include <stdexcept>
namespace cw {
namespace {
struct SourceMetadata {
    std::uint32_t latency=0;
    std::vector<PluginOutputBus> outputs;
    std::vector<std::uint32_t> automation;

    void read(IInstrument &plugin,bool preparedWorker=false){
        latency=plugin.latencyFrames();
        outputs=plugin.outputBusInfo();
        if(outputs.empty() && plugin.outputBusCount()==1)outputs.push_back({0,"Main",2,true,false});
        if(outputs.empty() || outputs.size()>32 || outputs.size()!=plugin.outputBusCount())
            throw std::runtime_error("Native source output layout exceeds supported limits");
        const auto collect=[&](const auto &parameters){
            for(const auto &p:parameters)if(plugin.supportsParameterAutomation(p.id))automation.push_back(p.id);
        };
        // Standby already fetched the complete table after restoring the
        // preset. A second parameters() here would wait for another IPC reply.
        if(preparedWorker)collect(plugin.playbackParameterValues());
        else collect(plugin.parameters());
        std::sort(automation.begin(),automation.end());
    }
    void publish(PreparedPluginSource &source){
        source.latency=latency;
        source.outputs=std::move(outputs);
        source.automation=std::move(automation);
    }
};
}
#ifdef _WIN64
struct NativeSourceStaging::Opening {
    std::weak_ptr<PreparedPluginSource> source;
    std::atomic<bool> cancel{false};
    std::filesystem::path host;
    std::unique_ptr<PluginWorkerAudioClient::Standby> standby;
    std::unique_ptr<IInstrument> native;
    SourceMetadata metadata;
};
#endif
std::unique_ptr<IInstrument> PreparedPluginSource::claim(){
    if(std::this_thread::get_id()!=owner)throw std::logic_error("Native source claim requires its GUI owner");
    if(phase.load(std::memory_order_acquire)!=Phase::Ready || claimed || !owned)throw std::runtime_error("Native source preparation is no longer available");
    claimed=true;return std::move(owned);
}
void PreparedPluginSource::detach(IInstrument *source) noexcept {if(active==source)active=nullptr;}
NativeSourceStaging::~NativeSourceStaging(){close();}
std::shared_ptr<PreparedPluginSource> NativeSourceStaging::request(const Channel &c,const std::filesystem::path &root,double rate,bool offline,const std::filesystem::path &worker,std::uint32_t bridgeFrames){
    if(std::this_thread::get_id()!=owner_)throw std::logic_error("Native source request requires GUI owner");
    if(!isPluginKind(c.kind))throw std::invalid_argument("Not a native plugin source");
    for(const auto &source:sources_)if(!source->claimed && source->phase.load()!=PreparedPluginSource::Phase::Failed && source->phase.load()!=PreparedPluginSource::Phase::Canceled && source->descriptor.id==c.id && sameInstrumentSource(source->descriptor,c) && source->root==root && source->worker==worker && source->rate==rate && source->offline==offline && source->bridgeFrames==bridgeFrames)return source;
    if(sources_.size()>=64)throw std::runtime_error("Native source preparation queue full");
    auto source=std::make_shared<PreparedPluginSource>();source->descriptor=c;source->root=root;source->worker=worker;source->rate=rate;source->offline=offline;source->bridgeFrames=bridgeFrames;source->afterPump=pumps_+1;sources_.push_back(source);return source;
}
std::unique_ptr<IInstrument> NativeSourceStaging::openSource(const std::shared_ptr<PreparedPluginSource> &source){
    auto path=pathFromUtf8(source->descriptor.asset);
    if(path.is_relative())path=source->root/path;
    const auto &d=source->descriptor;
#ifdef _WIN64
    if(threads_ && !source->offline){
        if(opening_){
            if(opening_->source.lock()!=source || loading_.wait_for(std::chrono::seconds(0))!=std::future_status::ready)
                return {};
            auto ready=std::move(opening_);
            loading_.get();
            // The proxy, its render pipeline and editor controls must acquire
            // their owner here. Only the unbound child crosses threads.
            if(ready->standby){
                ready->native=makeRemotePlugin(ready->host,path,source->rate,d.preset,d.pluginState,
                                               source->bridgeFrames,ready->standby.get());
                ready->metadata.read(*ready->native,true);
            }
            ready->metadata.publish(*source);
            return std::move(ready->native);
        }
        auto job=std::make_shared<Opening>();
        job->source=source;
        // The SDK task owns its input even if Stop cancels the compiler and
        // the GUI drops the entire request before the constructor returns.
        auto &owner=source->worker.empty()?threads_->forLoad(path):threads_->available();
        loading_=owner.submit([job,path=std::move(path),worker=source->worker,
            rate=source->rate,preset=d.preset,state=d.pluginState,bridge=source->bridgeFrames,
            vst2=d.kind=="vst2",owner=reinterpret_cast<std::uintptr_t>(applicationWindowOwner())]{
            if(job->cancel.load())return;
            if(!worker.empty() || vst2){
                const auto host=worker.empty()?currentExecutable():worker;
                const auto target=pluginWorkerExecutableFor(host,path);
                if(!worker.empty() || target!=host){
                    job->host=host;
                    auto child=std::make_unique<PluginWorkerAudioClient::Standby>(target);
                    child->loadPlaybackPlugin(path,rate,preset,state,job->cancel,nullptr,owner);
                    if(!job->cancel.load())job->standby=std::move(child);
                    return;
                }
            }
            auto plugin=makePlaybackPlugin(path,rate,preset,state,bridge,&job->cancel);
            if(job->cancel.load())return;
            job->metadata.read(*plugin);
            if(!job->cancel.load())job->native=std::move(plugin);
        });
        opening_=std::move(job);
        return {};
    }
#endif
    auto plugin=source->worker.empty()?makePlaybackPlugin(path,source->rate,d.preset,d.pluginState,source->bridgeFrames):
        makeRemotePlugin(source->worker,path,source->rate,d.preset,d.pluginState,source->bridgeFrames);
    if(source->offline)plugin->setOfflineRender(true);
    SourceMetadata metadata;
    metadata.read(*plugin);
    metadata.publish(*source);
    return plugin;
}
void NativeSourceStaging::retire(std::unique_ptr<IInstrument> plugin) noexcept {
#ifdef _WIN64
    if(threads_ && plugin){
        if(auto *owner=directPluginOwner(*plugin)){
            try{owner->submit([p=std::move(plugin)]() mutable {p.reset();});}
            catch(...){/* On allocation failure the native deleter still honours its owner. */}
        }else{
            PluginWorkerAudioClient::GraphExitScope defer;
            plugin.reset();
        }
    }
#else
    (void)plugin;
#endif
}
#ifdef _WIN64
void NativeSourceStaging::discardOpening() noexcept {
    if(!opening_)return;
    opening_->cancel.store(true);
    // A ready result can race cancellation. An unfinished job keeps its
    // own reference, so dropping the promise future never joins a DLL load.
    if(loading_.wait_for(std::chrono::seconds(0))==std::future_status::ready)
        retire(std::move(opening_->native));
    PluginWorkerAudioClient::GraphExitScope defer;
    opening_.reset();
    loading_={};
}
#endif
void NativeSourceStaging::pump(){
    if(std::this_thread::get_id()!=owner_)throw std::logic_error("Native source pump requires GUI owner");
    ++pumps_;
    bool created=false;
#ifdef _WIN64
    PluginWorkerAudioClient::GraphExitScope defer;
    if(opening_){
        // A cancelled constructor can still be inside a third-party DLL.
        // Drain it before starting the next one so rapid replacements cannot
        // spawn an unbounded number of SDK threads.
        const auto owner=opening_->source.lock();
        if(!owner || owner->phase.load()!=PreparedPluginSource::Phase::Pending){
            opening_->cancel.store(true);
            if(loading_.wait_for(std::chrono::seconds(0))==std::future_status::ready)discardOpening();
            else created=true;
        }
    }
#endif
    for(auto it=sources_.begin();it!=sources_.end();){auto &source=*it;
        if(source.use_count()==1){
            source->active=nullptr;
            retire(std::move(source->owned));
            it=sources_.erase(it);
            continue;
        }
        if(source->phase.load()==PreparedPluginSource::Phase::Pending && pumps_>source->afterPump && !created){
            try{
                auto plugin=openSource(source);
                created=true;
                if(!plugin){++it;continue;}
                source->active=plugin.get();source->owned=std::move(plugin);source->phase.store(PreparedPluginSource::Phase::Ready,std::memory_order_release);
            }catch(const std::exception &e){source->error=e.what();source->phase.store(PreparedPluginSource::Phase::Failed,std::memory_order_release);}
        }
        if(source->active && source->phase.load()==PreparedPluginSource::Phase::Ready){
            try{
                source->active->mainThreadTick();
                // Once claimed, the audio engine will observe this instance's
                // notice after its handoff. Staging must leave it queued.
                if(!source->claimed && source->active->takeRestartRequest())
                    throw std::runtime_error("Prepared native source requested a graph restart");
            }
            catch(const std::exception &e){source->error=e.what();source->phase.store(PreparedPluginSource::Phase::Failed,std::memory_order_release);}
        }
        ++it;
    }
}
void NativeSourceStaging::cancelUnclaimed(){
    if(std::this_thread::get_id()!=owner_)throw std::logic_error("Native source cancellation requires GUI owner");
#ifdef _WIN64
    if(opening_)opening_->cancel.store(true);
#endif
    for(auto &source:sources_)if(!source->claimed){
        source->phase.store(PreparedPluginSource::Phase::Canceled,std::memory_order_release);
        source->active=nullptr;
        retire(std::move(source->owned));
    }
}
void NativeSourceStaging::close(){
    if(std::this_thread::get_id()!=owner_)std::terminate();
#ifdef _WIN64
    discardOpening();
#endif
    for(auto &source:sources_){
        source->phase.store(PreparedPluginSource::Phase::Canceled,std::memory_order_release);
        source->active=nullptr;
        retire(std::move(source->owned));
    }
    sources_.clear();
}
}
