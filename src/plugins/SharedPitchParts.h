// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include <array>
#include <cmath>
#include <cstdint>
#include <memory>
#include <vector>

namespace cw {
// For verified pitch adapters only. Prepare the extra processors on the
// owner thread. Never instantiate a plugin on a note, a seek or a loop boundary.
template<class Host> class SharedPitchParts {
    std::vector<std::unique_ptr<Host>> parts_;
    std::size_t next_=0;
public:
    void add(std::unique_ptr<Host> part) {parts_.push_back(std::move(part));}
    void clear() {parts_.clear();next_=0;}
    template<class Factory> void prepare(Factory create) {
        // Keep the original processor for unbent notes. Bound the cost of
        // duplicating a synth independently of project length and polyphony.
        for(int i=0;i<4;++i)parts_.push_back(create());
    }
    bool empty() const {return parts_.empty();}
    auto begin() const {return parts_.begin();}
    auto end() const {return parts_.end();}
    Host *owner(std::uint64_t id) const {
        for(auto &part:parts_)if(part->isNoteHeld(id))return part.get();
        return nullptr;
    }
    std::size_t held() const {
        std::size_t count=0;
        for(auto &part:parts_)count+=part->logicalVoices();
        return count;
    }
    Host *available() {
        // Rotate so the last released voice has time to decay before retuning.
        for(std::size_t i=0;i<parts_.size();++i){
            auto *part=parts_[next_].get();
            next_=(next_+1)%parts_.size();
            if(!part->logicalVoices())return part;
        }
        return nullptr;
    }
    void silence() {
        for(auto &part:parts_)part->silence();
        next_=0;
    }
    // Merge before the host copies its bus so bus reads and stereo playback
    // see exactly the same signal. Always drain releases and parameter edits.
    bool mix(float **channels,int count,int frames) {
        if(count!=1 && count!=2)return false;
        std::array<float,512> audio;
        bool ok=true;
        for(auto &part:parts_){
            part->render(audio.data(),frames);
            if(part->takeProcessingError()){ok=false;continue;}
            for(int c=0;c<count;++c)for(int i=0;i<frames;++i)
                channels[c][i]+=audio[2*i+c];
        }
        return ok;
    }
};
} // namespace cw
