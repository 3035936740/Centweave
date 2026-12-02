// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include "core/Model.h"
#include "core/Paths.h"
#include "plugins/PluginInputContinuation.h"
#include "plugins/PluginModuleSignature.h"
#include <algorithm>
#include <memory>
#include <thread>
namespace cw {
// GUI-owned, project-local next-phrase histories. No live SDKs, held notes or
// device callbacks are retained here. Device reset starts a different cohort.
class PluginInputSessionCache {
    struct Entry {
        std::string id,kind,asset;int index=0;PluginModuleSignature file;
        PluginInputContinuation input;std::size_t bytes=0;
    };
    std::thread::id owner_=std::this_thread::get_id();std::vector<Entry> entries_;
    std::size_t capacity_,count_,bytes_=0;std::uint64_t hits_=0,invalidations_=0;
    void check()const{if(std::this_thread::get_id()!=owner_)throw std::logic_error("Plugin input cache requires its control owner");}
    static bool matches(const Entry &e,const Channel &c){return e.id==c.id && e.kind==c.kind && e.asset==c.asset && e.index==c.preset;}
    static std::filesystem::path module(const Channel &c,const std::filesystem::path &root){auto path=pathFromUtf8(c.asset);return path.is_relative()?root/path:path;}
    void erase(std::size_t at){bytes_-=entries_[at].bytes;entries_.erase(entries_.begin()+at);}
public:
    struct Stored {bool stored=false;std::size_t evicted=0;};
    explicit PluginInputSessionCache(std::size_t bytes=64*1024*1024,std::size_t count=32):capacity_(bytes),count_(count){
        if(bytes>64*1024*1024 || count>32)throw std::invalid_argument("Plugin input cache capacity exceeds limit");
    }
    PluginInputSessionCache(const PluginInputSessionCache &)=delete;
    Stored put(const Channel &c,const std::filesystem::path &root,PluginInputContinuation input){
        check();(void)planPluginInputContinuation(input);
        if((c.kind!="clap" && c.kind!="vst3") || c.id.empty() || c.asset.empty() || c.asset.size()>32768 || c.preset<0 || input.origin.size()>16*1024*1024 || !input.deviceSession || input.collapsedDevicePrefix)
            throw std::invalid_argument("Plugin input cache requires an identified source history");
        std::vector<PluginInputDeviceControl> observed=input.rejectedDeviceControls;
        for(std::size_t i=input.inheritedControls;i<input.controls.size();++i)if(!std::holds_alternative<PluginPresetParameter>(input.controls[i]))observed.push_back({input.inputOrders.empty()?0:input.inputOrders[i],input.controls[i]});
        (void)mergePluginInputDeviceHistory(input,input.deviceSession,observed);
        const auto file=pluginModuleSignature(module(c,root));if(!file)return {};
        const auto bytes=sizeof(Entry)+c.id.size()+c.kind.size()+c.asset.size()+input.origin.capacity()+input.controls.capacity()*sizeof(PluginPresetControl)+input.inputOrders.capacity()*sizeof(std::uint64_t)+input.rejectedDeviceControls.capacity()*sizeof(PluginInputDeviceControl)+file->binary.native().size()*sizeof(std::filesystem::path::value_type);
        if(!count_ || bytes>capacity_)return {};
        for(std::size_t i=0;i<entries_.size();++i)if(entries_[i].id==c.id){erase(i);break;}
        Stored result{true,0};
        while(!entries_.empty() && (entries_.size()>=count_ || bytes>capacity_-bytes_)){erase(0);++result.evicted;}
        entries_.push_back({c.id,c.kind,c.asset,c.preset,*file,std::move(input),bytes});bytes_+=bytes;return result;
    }
    std::optional<PluginInputContinuation> get(const Channel &c,const std::filesystem::path &root,std::uint64_t session){
        check();for(std::size_t i=0;i<entries_.size();++i)if(entries_[i].id==c.id){
            const auto file=pluginModuleSignature(module(c,root));auto &e=entries_[i];
            if(!matches(e,c) || !session || e.input.deviceSession!=session || !file || e.file!=*file){erase(i);++invalidations_;return {};}
            auto input=e.input;if(i+1<entries_.size())std::rotate(entries_.begin()+i,entries_.begin()+i+1,entries_.end());++hits_;return input;
        }return {};
    }
    void prune(const Document &before,const Document &after){
        check();for(std::size_t i=0;i<entries_.size();){const auto &e=entries_[i];
            const auto old=std::find_if(before.channels.begin(),before.channels.end(),[&](const auto &c){return c.id==e.id;});
            const auto now=std::find_if(after.channels.begin(),after.channels.end(),[&](const auto &c){return c.id==e.id;});
            if(old==before.channels.end() || now==after.channels.end() || !matches(e,*now) || old->pluginState!=now->pluginState)erase(i);else ++i;
        }
    }
    void clear(){check();entries_.clear();bytes_=0;}
    // Stage all histories before replacing a device. Swap back on setup failure;
    // do not relabel old receipt IDs as if the new device had sent them.
    std::unique_ptr<PluginInputSessionCache> copyHistories()const{
        check();auto next=std::make_unique<PluginInputSessionCache>(capacity_,count_);
        next->entries_=entries_;next->bytes_=bytes_;next->hits_=hits_;next->invalidations_=invalidations_;
        return next;
    }
    std::unique_ptr<PluginInputSessionCache> rebound(std::uint64_t oldSession,std::uint64_t newSession)const{
        auto next=copyHistories();
        for(auto &entry:next->entries_){if(entry.input.deviceSession!=oldSession)throw std::invalid_argument("Cached input belongs to a different device session");entry.input=rebindPluginInputDeviceSession(entry.input,newSession);}
        return next;
    }
    void swapHistories(PluginInputSessionCache &other){
        check();other.check();if(capacity_!=other.capacity_ || count_!=other.count_)throw std::logic_error("Input cache budgets differ");
        entries_.swap(other.entries_);std::swap(bytes_,other.bytes_);std::swap(hits_,other.hits_);std::swap(invalidations_,other.invalidations_);
    }
    void eraseTrack(const std::string &id){check();for(std::size_t i=0;i<entries_.size();++i)if(entries_[i].id==id){erase(i);return;}}
    std::size_t size()const{check();return entries_.size();}
    std::size_t payloadBytes()const{check();return bytes_;}
    std::uint64_t hits()const{check();return hits_;}
    std::uint64_t invalidations()const{check();return invalidations_;}
};
}
