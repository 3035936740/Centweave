// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include "core/MidiInput.h"
#include <stdexcept>
#include <vector>
#include <string>
#include <string_view>

namespace cw {
inline bool matchesMidiControlOwner(std::string_view event,std::string_view track){
    return track.empty() || event.empty() || event==track || (event.ends_with(":*") && track.starts_with(event.substr(0,event.size()-1)));
}
// GUI-owned, per-input-device history. Recording starts can replay this history in
// order at the take origin. Never coalesce RPN/NRPN selectors or Data Entry bytes.
// This class classifies CC/Program Change; MidiPerformance owns note/expression
// translation. The original source channel and bytes are always preserved.
class MidiControlInput {
  public:
    struct Entry {
        MidiMessage message;
        bool consumed = false;
        // Panic freezes the original receiver set; later MPE zone changes must
        // not retroactively fan historical Bank/Program messages to other voices.
        unsigned targets = 0;
        std::uint64_t inputOrder=0;
        std::string track; // GUI-owned target at receipt; empty is an unassigned/global setup event.
    };
    static constexpr std::size_t capacity = 65536;

  private:
    struct Selector { unsigned msb = 127, lsb = 127; };
    std::array<Selector, 16> selectors_{};
    std::array<bool, 16> rawStateReceived_{};
    std::vector<Entry> history_;
    std::size_t panicEnd_=0;
    MpeInputZones zones_,panicZones_;
    bool raw_ = false, unsupportedMpeRaw_ = false;
    std::uint64_t generation_=1,nextSyntheticOrder_=1;

    int manager(unsigned channel) const noexcept {return zones_.manager(channel);}
    void updateMpeLimit() noexcept {
        for (unsigned channel = 0; channel < 16; ++channel)
            if (manager(channel) >= 0 && rawStateReceived_[channel])
                unsupportedMpeRaw_ = true;
    }

  public:
    // Throws before modifying state for malformed input or a full history. A
    // return value of true keeps the raw receipt out of controller playback.
    bool consume(MidiMessage message,std::uint64_t inputOrder=0,std::string track={}) {
        const bool program=(message.status&240)==192;
        if (message.status < 176 || message.status > 207 ||
            message.key > 127 || (!program && message.value > 127))
            throw std::invalid_argument("Invalid MIDI controller input");
        if (history_.size() >= capacity)
            throw std::runtime_error("MIDI controller input history limit reached");
        const unsigned channel = message.status & 15, cc = message.key;
        const auto order=inputOrder?inputOrder:(std::uint64_t(1)<<63)|nextSyntheticOrder_;
        const bool ignored=zones_.ignores(message);
        if(program){
            message.value=0;
            history_.push_back({message,ignored,0,order,std::move(track)});
            if(!inputOrder)++nextSyntheticOrder_;
            if(!ignored){raw_=true;rawStateReceived_[channel]=true;updateMpeLimit();}
            return ignored;
        }

        const auto selector = selectors_[channel];
        const bool translatedData = isMidiPitchSensitivityData(cc,selector.msb,selector.lsb) ||
                                    ((cc == 6 || cc == 38) && selector.msb == 0 && selector.lsb == 6);
        const bool consumed = cc == 64 || cc == 66 || cc == 74 || cc == 123 ||
                              translatedData || ignored;
        // Push first: an allocation failure must not advance the selector state.
        history_.push_back({message, consumed,0,order,std::move(track)});if(!inputOrder)++nextSyntheticOrder_;
        zones_.updateMode(message);
        raw_ |= !consumed;
        if (!consumed && cc != 101 && cc != 100 && cc != 99 && cc != 98)
            rawStateReceived_[channel] = true;

        if (cc == 101) selectors_[channel].msb = message.value;
        else if (cc == 100) selectors_[channel].lsb = message.value;
        else if (cc == 99 || cc == 98) selectors_[channel] = {};
        else if (cc == 6 && selector.msb == 0 && selector.lsb == 6 &&
                 (channel == 0 || channel == 15) && message.value <= 15) {
            std::array<int, 16> old{};
            for (unsigned c = 0; c < 16; ++c) old[c] = manager(c);
            zones_.configure(channel,message.value);
            for (unsigned c = 0; c < 16; ++c)
                if (old[c] != manager(c)) selectors_[c] = {};
            selectors_[channel] = {0, 6};
        } else if (cc == 121 && (manager(channel) < 0 || manager(channel) == int(channel))) {
            for (unsigned c = 0; c < 16; ++c)
                if (c == channel || (manager(channel) == int(channel) && manager(c) == int(channel)))
                    selectors_[c] = {};
        }
        updateMpeLimit();
        return consumed;
    }
    const std::vector<Entry> &history() const noexcept { return history_; }
    std::uint64_t generation()const noexcept{return generation_;}
    bool hasRaw() const noexcept { return raw_; }
    unsigned lowerZoneMembers() const noexcept { return zones_.lower; }
    unsigned upperZoneMembers() const noexcept { return zones_.upper; }
    // Sticky until reset: generic raw controllers in an MPE zone need routing
    // beyond source-channel identity (manager fanout and member lifetime). The
    // caller must surface this limitation; we do not invent expanded CC bytes.
    // Selectors alone do not trigger it. Includes raw state received before MCM.
    bool hasUnsupportedMpeRaw() const noexcept { return unsupportedMpeRaw_; }
    // Panic is an ordered operation on the same physical connection. Keep its
    // complete receipt ledger; never make the retained Programs run a second time.
    MidiControlInput panicHistory(std::string owner={})const{
        constexpr std::size_t commands=16*7;
        if(history_.size()>capacity-commands)throw std::runtime_error("Panic history limit reached; reconnect MIDI input to clear history");
        auto next=*this;next.history_.reserve(next.history_.size()+commands);
        for(unsigned channel=0;channel<16;++channel)for(auto [cc,value]:{std::pair{120u,0u},std::pair{121u,0u},std::pair{64u,0u},std::pair{66u,0u},std::pair{7u,100u},std::pair{10u,64u},std::pair{11u,127u}}){
            next.consume({176u|channel,cc,value},0,owner);auto &entry=next.history_.back();
            entry.consumed=false;entry.targets=1u<<channel; // Explicit per-source reset, not a manager fanout.
        }
        next.panicEnd_=next.history_.size();next.panicZones_=next.zones_;return next;
    }
    // Native instruments start with reset controllers. Retain ordered sound
    // requests/MPE configuration, then only controls received after the latest
    // Panic. The original full plugin receipt ledger remains untouched.
    MidiControlInput nativeProjection()const{
        if(!panicEnd_)return *this;
        auto next=*this;
        next.history_.resize(panicEnd_);next.zones_=panicZones_;next.resetControllers();
        for(std::size_t i=panicEnd_;i<history_.size();++i){const auto &entry=history_[i];next.consume(entry.message,entry.inputOrder,entry.track);next.history_.back()=entry;}
        return next;
    }
    void resetControllers() {
        std::vector<Entry> sounds;
        sounds.reserve(history_.size());
        MidiPerformance performance;
        for(const auto &entry:history_){
            const auto &m=entry.message;
            if((m.status&240)==192 || ((m.status&240)==176 && (m.key==0 || m.key==32))){
                auto retained=entry;
                if(!entry.consumed && !entry.targets)retained.targets=performance.controllerTargets(m.status&15);
                sounds.push_back(retained);
            }
            performance.dispatch(m,[](MidiAction){});
        }
        const auto prefix=(zones_.lower?5u:0u)+(zones_.upper?5u:0u);
        if(sounds.size()>capacity-prefix)throw std::runtime_error("Panic history limit reached; reconnect MIDI input to clear history");
        MidiControlInput next;
        next.generation_=generation_+1;if(!next.generation_)next.generation_=1;next.nextSyntheticOrder_=nextSyntheticOrder_;
        next.history_.reserve(prefix+sounds.size());
        for(auto [channel,members]:{std::pair{0u,zones_.lower},std::pair{15u,zones_.upper}})if(members){
            for(auto [cc,value]:{std::pair{101u,0u},std::pair{100u,6u},std::pair{6u,members},std::pair{101u,127u},std::pair{100u,127u}}){
                next.consume({176u|channel,cc,value});next.history_.back().consumed=true;
            }
        }
        next.zones_=zones_;
        next.raw_=false;
        // Preserve each receipt's decision at its original mode and channels.
        // Chase still needs every accepted request when an instrument rejects one.
        for(auto &entry:sounds){
            if(!entry.consumed){
                next.raw_=true;
                next.rawStateReceived_[entry.message.status&15]=true;
            }
            next.history_.push_back(std::move(entry));
        }
        next.updateMpeLimit();
        *this=std::move(next); // Commit only after capacity/allocation checks succeed.
    }

    void reset() noexcept {
        if(!++generation_)generation_=1;nextSyntheticOrder_=1;
        selectors_.fill(Selector{});
        rawStateReceived_.fill(false);
        history_.clear();
        panicEnd_=0;
        zones_=panicZones_={};
        raw_ = unsupportedMpeRaw_ = false;
    }
};
} // namespace cw
