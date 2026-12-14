// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "plugins/NativeSourceStaging.h"
#include "plugins/PluginHost.h"
#include "plugins/RemoteInstrument.h"
#include "instruments/BuiltinFactory.h"
#include "core/Paths.h"
#include <algorithm>
#include <stdexcept>
namespace cw {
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
void NativeSourceStaging::pump(){
    if(std::this_thread::get_id()!=owner_)throw std::logic_error("Native source pump requires GUI owner");
    ++pumps_;bool created=false;
    for(auto it=sources_.begin();it!=sources_.end();){auto &source=*it;
        if(source.use_count()==1){source->active=nullptr;it=sources_.erase(it);continue;}
        if(source->phase.load()==PreparedPluginSource::Phase::Pending && pumps_>source->afterPump && !created){
            created=true;
            try{
                auto path=pathFromUtf8(source->descriptor.asset);if(path.is_relative())path=source->root/path;
                auto plugin=source->worker.empty()?makePlaybackPlugin(path,source->rate,source->descriptor.preset,source->descriptor.pluginState,source->bridgeFrames):makeRemotePlugin(source->worker,path,source->rate,source->descriptor.preset,source->descriptor.pluginState,source->bridgeFrames);
                if(source->offline)plugin->setOfflineRender(true);
                source->latency=plugin->latencyFrames();source->outputs=plugin->outputBusInfo();
                if(source->outputs.empty() && plugin->outputBusCount()==1)source->outputs.push_back({0,"Main",2,true,false});
                if(source->outputs.empty() || source->outputs.size()>32 || source->outputs.size()!=plugin->outputBusCount())throw std::runtime_error("Native source output layout exceeds supported limits");
                for(const auto &p:plugin->parameters())if(plugin->supportsParameterAutomation(p.id))source->automation.push_back(p.id);
                std::sort(source->automation.begin(),source->automation.end());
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
    for(auto &source:sources_)if(!source->claimed){source->phase.store(PreparedPluginSource::Phase::Canceled,std::memory_order_release);source->active=nullptr;source->owned.reset();}
}
void NativeSourceStaging::close(){
    if(std::this_thread::get_id()!=owner_)std::terminate();
    for(auto &source:sources_){source->phase.store(PreparedPluginSource::Phase::Canceled,std::memory_order_release);source->active=nullptr;source->owned.reset();}sources_.clear();
}
}
