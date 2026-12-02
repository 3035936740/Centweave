// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "engine/PluginProgramPresetCache.h"
#include "plugins/PluginModuleSignature.h"
#include <thread>
#include <algorithm>
namespace cw {
struct PluginProgramPresetCache::Impl {
    using Signature=PluginModuleSignature;
    struct Entry {PluginProgramPreparation input;std::shared_ptr<const PreparedPluginProgram> preset;Signature file;std::size_t bytes;bool preserved;};
    std::thread::id owner=std::this_thread::get_id();std::vector<Entry> entries;
    std::size_t capacity=0,maxEntries=0,bytes=0;std::uint64_t hits=0,preparations=0;
    void check()const{if(std::this_thread::get_id()!=owner)throw std::logic_error("Plugin preset cache requires its control owner");}
    static std::optional<Signature> signature(const std::filesystem::path &path){
        return pluginModuleSignature(path);
    }
    static std::size_t cost(const PluginProgramPreparation &job,const PreparedPluginProgram &preset){
        std::size_t n=sizeof(Entry)+job.origin.size()+preset.state.size()+job.channelId.size()+job.kind.size();
        n+=(job.plugin.native().size()+job.worker.native().size())*sizeof(std::filesystem::path::value_type);
        n+=job.controls.size()*sizeof(PluginPresetControl);
        for(const auto &c:job.controls)if(const auto *m=std::get_if<PluginPresetSysEx>(&c))n+=m->bytes.size();
        n+=preset.inputs.size()*sizeof(PluginInputBus)+preset.outputs.size()*sizeof(PluginOutputBus);
        for(const auto &b:preset.inputs)n+=b.name.size();for(const auto &b:preset.outputs)n+=b.name.size();return n;
    }
};
PluginProgramPresetCache::PluginProgramPresetCache(std::size_t bytes,std::size_t count):impl_(std::make_unique<Impl>()){
    if(bytes>64*1024*1024 || count>64)throw std::invalid_argument("Plugin preset cache capacity exceeds limit");impl_->capacity=bytes;impl_->maxEntries=count;
}
PluginProgramPresetCache::~PluginProgramPresetCache()=default;
std::shared_ptr<const PreparedPluginProgram> PluginProgramPresetCache::get(const PluginProgramPreparation &job,std::stop_token cancel,
        const std::function<PreparedPluginProgram()> &preparePreserved){
    auto &s=*impl_;s.check();if(cancel.stop_requested())throw PluginPresetPreparationCancelled{};
    const bool preserved=bool(preparePreserved);
    const auto signature=Impl::signature(job.plugin);
    if(signature)for(std::size_t i=0;i<s.entries.size();++i){
        if(cancel.stop_requested())throw PluginPresetPreparationCancelled{};
        auto &e=s.entries[i];if(e.preserved!=preserved || e.file!=*signature || !e.input.samePresetInput(job))continue;
        auto preset=e.preset;if(i+1<s.entries.size())std::rotate(s.entries.begin()+i,s.entries.begin()+i+1,s.entries.end());++s.hits;return preset;
    }
    ++s.preparations;
    auto preset=std::make_shared<const PreparedPluginProgram>(preserved?preparePreserved():job.prepare(cancel));
    if(cancel.stop_requested())throw PluginPresetPreparationCancelled{};
    if(preserved && !preset->programs.restorableProgramSnapshot)return preset;
    const auto after=Impl::signature(job.plugin);if(!signature || !after || *after!=*signature)return preset;
    const auto bytes=Impl::cost(job,*preset)+signature->binary.native().size()*sizeof(std::filesystem::path::value_type);if(!s.maxEntries || bytes>s.capacity)return preset;
    while(!s.entries.empty() && (s.entries.size()>=s.maxEntries || bytes>s.capacity-s.bytes)){s.bytes-=s.entries.front().bytes;s.entries.erase(s.entries.begin());}
    s.entries.push_back({job,preset,*signature,bytes,preserved});s.bytes+=bytes;return preset;
}
void PluginProgramPresetCache::clear(){auto &s=*impl_;s.check();s.entries.clear();s.bytes=0;}
std::uint64_t PluginProgramPresetCache::hits()const{impl_->check();return impl_->hits;}
std::uint64_t PluginProgramPresetCache::preparations()const{impl_->check();return impl_->preparations;}
std::size_t PluginProgramPresetCache::payloadBytes()const{impl_->check();return impl_->bytes;}
} // namespace cw
