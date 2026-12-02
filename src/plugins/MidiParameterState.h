// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include "instruments/IInstrument.h"
#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <stdexcept>
namespace cw {
// SDK-independent normalized parameter state. A receiver channel is leased to
// one Clip context; aliased global parameters cannot be leased simultaneously.
// Independent receiver instances are required for those conflicts.
class MidiParameterState {
public:
    using Map=MidiParameterMap;
private:
    Map baseline_{};
    struct Channel {MidiControlAddress address{};std::array<double,128> values{};std::array<bool,128> touched{};bool active=false;};
    std::array<Channel,16> channels_{};
    std::array<std::array<bool,128>,16> performed_{};
    std::array<unsigned,16> conflicts_{};
    std::array<std::uint64_t,16> signatures_{};
    bool configured_=false;
    bool preparing_=false;
    static void hash(std::uint64_t &h,std::uint64_t word){for(unsigned i=0;i<8;++i){h^=(word>>(i*8))&255;h*=1099511628211ull;}}
    static std::size_t unique(std::array<MidiParameterValue,128> &out,const std::array<MidiParameterValue,128> &mapping,const std::array<double,128> &values,const std::array<bool,128> &touched,const std::array<bool,128> *previous){
        std::size_t count=0;
        for(unsigned cc=0;cc<128;++cc){const auto id=mapping[cc].id;if(id==UINT32_MAX)continue;
            // Unchanged mappings may represent MIDI commands, not passive
            // parameters (Reset Controllers, All Notes Off, increments, ...).
            // Restoring an untouched baseline must not send these commands.
            if(!touched[cc] && (!previous || !(*previous)[cc]))continue;
            bool seen=false;for(std::size_t i=0;i<count;++i)if(out[i].id==id){seen=true;break;}
            if(!seen)out[count++]={id,values[cc]};
        }
        return count;
    }
public:
    const Map &mapping() const {return baseline_;}
    void configure(const Map &map){
        const auto sameBits=[](const auto &a,const auto &b){
            return a.id==b.id && std::bit_cast<std::uint64_t>(a.value)==std::bit_cast<std::uint64_t>(b.value);
        };
        if(configured_ && std::equal(map.begin(),map.end(),baseline_.begin(),[&](const auto &a,const auto &b){
            return std::equal(a.begin(),a.end(),b.begin(),sameBits);
        })){
            channels_={};performed_={};
            return;
        }

        // A plugin parameter has one baseline even when controllers from
        // different MIDI channels map to it. Validate the whole map before
        // replacing any active lease, captured value or performance marker.
        struct Mapping {std::uint32_t id;unsigned channel;double value;};
        std::array<Mapping,16*128> assigned;
        auto last=assigned.begin();
        for(unsigned channel=0;channel<map.size();++channel)for(const auto &entry:map[channel]){
            if(!std::isfinite(entry.value) || entry.value<0 || entry.value>1 || (entry.id==UINT32_MAX && entry.value!=0))
                throw std::runtime_error("Invalid MIDI parameter baseline");
            if(entry.id!=UINT32_MAX)*last++={entry.id,channel,entry.value};
        }
        std::sort(assigned.begin(),last,[](const auto &a,const auto &b){return a.id<b.id;});
        std::array<unsigned,16> conflictsByChannel{};
        for(auto first=assigned.begin();first!=last;){
            unsigned channels=0;
            auto next=first;
            for(;next!=last && next->id==first->id;++next){
                if(first->value!=next->value)throw std::runtime_error("Inconsistent aliased MIDI baseline");
                channels|=1u<<next->channel;
            }
            for(auto bits=channels;bits;bits&=bits-1)conflictsByChannel[std::countr_zero(bits)]|=channels;
            first=next;
        }
        baseline_=map;channels_={};performed_={};conflicts_=conflictsByChannel;
        for(unsigned c=0;c<16;++c){auto &h=signatures_[c];h=14695981039346656037ull;hash(h,c);
            for(const auto &entry:map[c]){hash(h,entry.id);hash(h,std::bit_cast<std::uint64_t>(entry.value));}
        }
        configured_=true;
    }
    void preparation(bool enabled){preparing_=enabled;channels_={};}
    bool preparing() const {return preparing_;}
    bool aliases(unsigned a,unsigned b) const {return a<16 && b<16 && (conflicts_[a]&(1u<<b));}
    std::optional<MidiControlAddress> lease(unsigned channel) const {if(channel<16 && channels_[channel].active)return channels_[channel].address;return std::nullopt;}
    bool supports(unsigned cc) const {if(cc>127)return false;for(const auto &c:baseline_)if(c[cc].id!=UINT32_MAX)return true;return false;}
    bool available(MidiControlAddress address) const {
        if(address.channel>15)return false;
        for(unsigned c=0;c<16;++c)if(channels_[c].active && channels_[c].address!=address && (c==address.channel || aliases(c,address.channel)))return false;
        return true;
    }
    bool active(MidiControlAddress address) const {return address.channel<16 && channels_[address.channel].active && channels_[address.channel].address==address;}
    // Non-processing capture only. Do not replace a source's initial parameters
    // with the final CC value of a recording or scheduled performance.
    template<class Apply> void projectBaseline(Apply &&apply) const {
        for(unsigned c=0;c<16;++c)for(unsigned cc=0;cc<128;++cc)
            if(performed_[c][cc] && baseline_[c][cc].id!=UINT32_MAX)apply(baseline_[c][cc]);
    }
    bool begin(MidiControlAddress address){
        if(!available(address))return false;
        // Stop releases the lease before a later Save. Retain the distinction
        // between source defaults and performance feedback until re-preparation.
        auto &state=channels_[address.channel];if(!state.active){state.address=address;state.active=true;for(unsigned cc=0;cc<128;++cc)state.values[cc]=baseline_[address.channel][cc].value;}return true;
    }
    template<class Write> bool change(MidiControlAddress address,unsigned cc,unsigned value,Write &&write){
        if(address.channel>15 || cc>127 || value>127 || baseline_[address.channel][cc].id==UINT32_MAX || !available(address))return false;
        const MidiParameterValue change{baseline_[address.channel][cc].id,double(value)/127};
        if(!preparing_ && !write(std::span<const MidiParameterValue>(&change,1)))return false;
        begin(address);auto &state=channels_[address.channel];
        for(unsigned i=0;i<128;++i)if(baseline_[address.channel][i].id==change.id){state.values[i]=change.value;state.touched[i]=true;if(!preparing_)performed_[address.channel][i]=true;}
        return true;
    }
    std::vector<std::uint8_t> capture(MidiControlAddress address) const {
        if(!active(address))throw std::runtime_error("MIDI parameter context is not active");
        std::vector<std::uint8_t> bytes{'C','W','P',2,std::uint8_t(address.channel)};
        auto append=[&](std::uint64_t value){for(unsigned i=0;i<8;++i)bytes.push_back(std::uint8_t(value>>(8*i)));};
        append(signatures_[address.channel]);for(double value:channels_[address.channel].values)append(std::bit_cast<std::uint64_t>(value));
        for(unsigned byte=0;byte<16;++byte){unsigned bits=0;for(unsigned bit=0;bit<8;++bit)if(channels_[address.channel].touched[byte*8+bit])bits|=1u<<bit;bytes.push_back(std::uint8_t(bits));}return bytes;
    }
    template<class Write> bool restore(MidiControlAddress address,std::span<const std::uint8_t> bytes,Write &&write){
        if(address.channel>15 || bytes.size()!=1053 || bytes[0]!='C' || bytes[1]!='W' || bytes[2]!='P' || bytes[3]!=2 || bytes[4]!=address.channel || !available(address))return false;
        auto read=[&](unsigned offset){std::uint64_t value=0;for(unsigned i=0;i<8;++i)value|=std::uint64_t(bytes[offset+i])<<(8*i);return value;};
        if(read(5)!=signatures_[address.channel])return false;
        std::array<double,128> values{};
        std::array<bool,128> touched{};for(unsigned cc=0;cc<128;++cc)touched[cc]=(bytes[1037+cc/8]&(1u<<(cc%8)))!=0;
        for(unsigned cc=0;cc<128;++cc){const auto value=std::bit_cast<double>(read(13+cc*8));if(!std::isfinite(value) || value<0 || value>1 || (baseline_[address.channel][cc].id==UINT32_MAX && value!=0))return false;values[cc]=value;}
        for(unsigned a=0;a<128;++a){if((touched[a] && baseline_[address.channel][a].id==UINT32_MAX) || (!touched[a] && values[a]!=baseline_[address.channel][a].value))return false;
            if(baseline_[address.channel][a].id!=UINT32_MAX)for(unsigned b=0;b<a;++b)if(baseline_[address.channel][a].id==baseline_[address.channel][b].id && (values[a]!=values[b] || touched[a]!=touched[b]))return false;}
        std::array<MidiParameterValue,128> changes{};const auto count=unique(changes,baseline_[address.channel],values,touched,active(address)?&channels_[address.channel].touched:nullptr);
        if(!preparing_ && !write(std::span<const MidiParameterValue>(changes.data(),count)))return false;
        begin(address);channels_[address.channel].values=values;channels_[address.channel].touched=touched;
        if(!preparing_)for(unsigned cc=0;cc<128;++cc)for(std::size_t i=0;i<count;++i)if(baseline_[address.channel][cc].id==changes[i].id)performed_[address.channel][cc]=true;return true;
    }
    template<class Write> bool end(MidiControlAddress address,Write &&write){
        if(!active(address))return true;
        std::array<double,128> values{};for(unsigned cc=0;cc<128;++cc)values[cc]=baseline_[address.channel][cc].value;
        const std::array<bool,128> untouched{};std::array<MidiParameterValue,128> changes{};const auto count=unique(changes,baseline_[address.channel],values,untouched,&channels_[address.channel].touched);
        if(!preparing_ && !write(std::span<const MidiParameterValue>(changes.data(),count)))return false;
        channels_[address.channel]={};return true;
    }
    template<class Write> bool clear(bool playbackOnly,Write &&write){
        for(auto &state:channels_)if(state.active && (!playbackOnly || state.address.context))if(!end(state.address,write))return false;
        return true;
    }
};
} // namespace cw
