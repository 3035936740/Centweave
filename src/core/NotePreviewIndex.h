// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include "core/Model.h"
#include <algorithm>
#if defined(_MSC_VER) && (defined(_M_X64) || defined(_M_IX86))
#include <xmmintrin.h>
#endif
#include <unordered_map>
namespace cw {
// GUI-owned derived geometry. Compare actual authority fields, not addresses or
// a hash/revision: in-place drags, undo and project replacement must invalidate.
class NotePreviewIndex {
public:
    struct Entry {double start=0,end=0;float key=0;};
    struct Channel {float low=1e9f,high=-1e9f;std::vector<Entry> notes;};
private:
    static void prefetchAddress(const void *address) noexcept {
#if defined(_MSC_VER) && (defined(_M_X64) || defined(_M_IX86))
        _mm_prefetch(static_cast<const char *>(address),_MM_HINT_T0);
#elif defined(__GNUC__) || defined(__clang__)
        __builtin_prefetch(address,0,3);
#else
        (void)address;
#endif
    }
    struct Source {
        Beat start,duration;PitchBinding binding;double value;std::size_t channel=0,entry=0;
        bool matches(const Note &n,const std::string &channelId) const {return start==n.start && duration==n.duration && binding==n.pitch.binding && value==n.pitch.value && channelId==n.channelId;}
    };
    double reference_=0,maxEnd_=0;
    std::vector<Source> sources_;
    // Cache-local indices preserve value semantics across copy/move; no
    // source entry owns another copy of the same channel UUID.
    std::vector<std::string> channelIds_;
    std::unordered_map<std::string,Channel> channels_;
public:
    bool sync(const std::vector<Note> &notes,double reference){
        if(!std::isfinite(reference) || reference<=0)throw std::invalid_argument("Invalid preview reference frequency");
        if(reference==reference_ && notes.size()==sources_.size()){
            struct Update {std::size_t index;Entry geometry;};
            std::vector<Update> updates;std::vector<Channel*> dirty;
            bool regroup=false,timeChanged=false;
            for(std::size_t i=0;i<notes.size();++i){
                // Read only valid future GUI-owned notes; prefetch is a hint,
                // never a substitute for the exact authority comparisons.
                if(i+32<notes.size()){const auto &a=notes[i+32];prefetchAddress(&a.start);prefetchAddress(&a.pitch);prefetchAddress(&a.channelId);}
                if(i+8<notes.size())prefetchAddress(notes[i+8].channelId.data());
                const auto &n=notes[i];const auto &source=sources_[i];if(source.matches(n,channelIds_[source.channel]))continue;
                if(channelIds_[source.channel]!=n.channelId){regroup=true;break;}
                const double start=n.start.value(),end=start+n.duration.value();
                if(!std::isfinite(start) || !std::isfinite(end) || end<start)throw std::invalid_argument("Invalid preview note interval");
                const double hz=std::max(1e-6,n.pitch.hz(reference));
                updates.push_back({i,{start,end,float(69+12*std::log2(hz/reference))}});
                auto *channel=&channels_.at(channelIds_[source.channel]);
                if(std::find(dirty.begin(),dirty.end(),channel)==dirty.end())dirty.push_back(channel);
                timeChanged=timeChanged || source.start!=n.start || source.duration!=n.duration;
            }
            if(!regroup){
                // Stage all validation/allocations before changing any cached
                // authority. Ordinary drags keep the per-channel arrays alive.
                for(const auto &update:updates){
                    const auto &n=notes[update.index];auto &source=sources_[update.index];
                    channels_.at(channelIds_[source.channel]).notes[source.entry]=update.geometry;
                    source.start=n.start;source.duration=n.duration;source.binding=n.pitch.binding;source.value=n.pitch.value;
                }
                for(auto *channel:dirty){channel->low=1e9f;channel->high=-1e9f;for(const auto &n:channel->notes){channel->low=std::min(channel->low,n.key);channel->high=std::max(channel->high,n.key);}}
                if(timeChanged){maxEnd_=0;for(const auto &[id,channel]:channels_)for(const auto &n:channel.notes)maxEnd_=std::max(maxEnd_,n.end);}
                return !updates.empty();
            }
        }
        std::vector<Source> sources;sources.reserve(notes.size());
        std::unordered_map<std::string,Channel> channels;
        std::vector<std::string> channelIds;std::unordered_map<std::string,std::size_t> indices;
        std::unordered_map<double,float> keys;keys.reserve(128);double maxEnd=0;
        for(const auto &n:notes){
            const double start=n.start.value(),end=start+n.duration.value();
            if(!std::isfinite(start) || !std::isfinite(end) || end<start)throw std::invalid_argument("Invalid preview note interval");
            const double hz=std::max(1e-6,n.pitch.hz(reference));
            const auto found=keys.find(hz);const float key=found!=keys.end()?found->second:float(69+12*std::log2(hz/reference));
            if(found==keys.end() && keys.size()<8192)keys.emplace(hz,key);
            auto [identifier,inserted]=indices.try_emplace(n.channelId,channelIds.size());if(inserted)channelIds.push_back(n.channelId);
            auto &channel=channels[n.channelId];channel.low=std::min(channel.low,key);channel.high=std::max(channel.high,key);
            channel.notes.push_back({start,end,key});maxEnd=std::max(maxEnd,end);
            // exactRatio is provenance; Pitch::hz resolves binding/value only.
            sources.push_back({n.start,n.duration,n.pitch.binding,n.pitch.value,identifier->second,channel.notes.size()-1});
        }
        sources_.swap(sources);channels_.swap(channels);channelIds_.swap(channelIds);reference_=reference;maxEnd_=maxEnd;return true;
    }
    double maxEnd() const {return maxEnd_;}
    const Channel *channel(const std::string &id) const {const auto found=channels_.find(id);return found==channels_.end()?nullptr:&found->second;}
};
}
