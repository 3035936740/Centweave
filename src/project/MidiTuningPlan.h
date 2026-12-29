// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include "project/MidiTuningBundle.h"
#include <unordered_map>

namespace cw {
// Owned by one export pass. The spans refer to the original score (or the
// pre-roll projection), never to temporary controller-history projections.
struct MidiTuningPlan {
    struct Source {
        const TuningScale *scale;
        int edo;
        const Marker *marker=nullptr;
        int unison() const {
            if(marker && marker->midiUnisonKey)return *marker->midiUnisonKey;
            return int(std::clamp(69.+std::round(scale->rootCents/100.),0.,127.));
        }
    };
    struct Span {
        double start,end,local;
        const Clip *clip;
        const Pattern *pattern;
        const Channel *instrument;
        std::string_view sourceId;
        unsigned cycle;
        Source tuning;
    };
    struct Key {
        int number;
        double base; // MIDI semitones at the actual mapped frequency, A4 = 440 Hz.
        std::size_t span;
    };
    struct Onset {
        std::uint32_t tick;
        std::size_t port;
        unsigned channel;
        Key key;
    };
    std::vector<Span> spans;
    std::unordered_map<std::uint64_t,Key> keys;
    std::vector<Onset> onsets;
    // A standalone file can center its range on the whole trajectory. A
    // package must keep the mapped attack key, even for a wide slide.
    static Key resolve(const MidiTuningPlan *plan,std::uint64_t id,double low,double high) {
        if(!plan){
            const int number=int(std::lround(std::clamp((low+high)*.5,0.,127.)));
            return {number,double(number),0};
        }
        const auto it=plan->keys.find(id);
        if(it==plan->keys.end())throw std::runtime_error("Missing keyboard mapping for a MIDI note");
        return it->second;
    }
    void record(std::uint64_t id,std::uint32_t tick,std::size_t port,unsigned channel) {
        onsets.push_back({tick,port,channel,keys.at(id)});
    }
};
MidiTuningPlan planMidiTunings(const Document &,const std::atomic<bool> *);
void writeMidiTuningZip(const Document &,const std::filesystem::path &midi,const std::filesystem::path &output,
                        const MidiTuningPlan &,MidiTuningBundle,double lead,const std::atomic<bool> *);
}
