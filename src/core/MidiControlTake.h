// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include "core/Model.h"
#include "core/MidiInput.h"
#include "core/MidiSysExData.h"
#include <algorithm>
namespace cw {
// Worker/GUI-owned raw CC capture. Do not coalesce equal-time RPN/NRPN bytes.
class MidiControlTake {
    std::string track_;
    double origin_,last_;
    std::vector<MidiControlEvent> events_;
    std::string captureId_=newId();std::uint64_t order_=0;
    std::vector<Pattern::SysExEvent> sysEx_;
    std::size_t sysExBytes_=0;
    std::size_t sysExLimit_=maxProjectSysExBytes;
public:
    MidiControlTake(std::string track,double origin,std::size_t sysExLimit=maxProjectSysExBytes):track_(std::move(track)),origin_(origin),last_(origin),sysExLimit_(sysExLimit){
        if(sysExLimit>maxProjectSysExBytes)throw std::invalid_argument("Invalid SysEx take byte budget");
        if(track_.empty() || !std::isfinite(origin) || origin<0 || origin>1000000)throw std::invalid_argument("Invalid controller take origin");
    }
    const std::string &captureId() const{return captureId_;}
    std::uint64_t nextNoteOrder(){if(order_>=1000000)throw std::runtime_error("MIDI capture order limit reached");return ++order_;}
    void capture(MidiMessage message,double beat,bool consumed=false){
        const bool program=(message.status&240)==192;
        if((!program && (message.status&240)!=176) || message.status<176 || message.status>207 || message.key>127 || (!program && message.value>127) || (program && consumed) || !std::isfinite(beat) || beat<last_ || beat>1000000)throw std::invalid_argument("Invalid recorded controller message or time");
        if(events_.size()>=65536 || order_>=1000000)throw std::runtime_error("MIDI controller take limit reached");
        MidiControlEvent event{newId(),Beat::fromDouble(beat-origin_),track_,message.status&15,message.key,program?0u:message.value,consumed,program?MidiControlKind::ProgramChange:MidiControlKind::Controller};
        event.order=order_+1;event.orderAt=event.at;events_.push_back(std::move(event));++order_;last_=beat;
    }
    std::vector<MidiControlEvent> snapshot(double end,bool includeEnd=true)const{
        if(!std::isfinite(end) || end<origin_ || end>1000000)throw std::invalid_argument("Invalid controller snapshot time");
        const auto cutoff=Beat::fromDouble(end-origin_).value();
        const auto stop=includeEnd?std::upper_bound(events_.begin(),events_.end(),cutoff,[](double at,const auto &e){return at<e.at.value();}):
            std::lower_bound(events_.begin(),events_.end(),cutoff,[](const auto &e,double at){return e.at.value()<at;});
        return {events_.begin(),stop};
    }
    const auto &events()const{return events_;}
    bool tryCaptureSysEx(std::span<const std::uint8_t> bytes,double beat){
        if(!validMidiSysExData(bytes) || !std::isfinite(beat) || beat<origin_ || beat>1000000)throw std::invalid_argument("Invalid recorded SysEx message or time");
        if(sysEx_.size()>=maxPatternSysExEvents || bytes.size()>sysExLimit_-sysExBytes_ || order_>=1000000)return false;
        Pattern::SysExEvent e{newId(),Beat::fromDouble(beat-origin_),track_,{bytes.begin(),bytes.end()},order_+1};e.orderAt=e.at;
        const auto at=std::upper_bound(sysEx_.begin(),sysEx_.end(),e.at.value(),[](double value,const auto &v){return value<v.at.value();});
        sysEx_.insert(at,std::move(e));sysExBytes_+=bytes.size();++order_;last_=std::max(last_,beat);
        return true;
    }
    void captureSysEx(std::span<const std::uint8_t> bytes,double beat){
        if(!tryCaptureSysEx(bytes,beat))throw std::runtime_error("SysEx take limit reached");
    }
    const auto &sysExEvents()const{return sysEx_;}
    double latestBeat()const{return last_;}
    bool hasRaw()const{return !sysEx_.empty() || std::any_of(events_.begin(),events_.end(),[](const auto &event){return !event.consumed;});}
};
// Fold in original chronological order; equal-time controller bytes stay ordered.
inline std::vector<MidiControlEvent> foldMidiControls(const std::vector<MidiControlEvent> &source,double origin,double loopStart,double loopLength,double finish){
    if(!std::isfinite(origin) || !std::isfinite(loopStart) || !std::isfinite(loopLength) || !std::isfinite(finish) || loopStart<0 || loopLength<=0 || origin<loopStart || finish<origin || finish>1000000)throw std::invalid_argument("Invalid controller loop bounds");
    if(source.size()>65536)throw std::invalid_argument("Controller loop event limit exceeded");
    std::vector<MidiControlEvent> result;result.reserve(source.size());
    for(const auto &event:source){if(!std::isfinite(event.at.value()) || event.at.value()<0 || event.midiChannel>15 || event.controller>127 || event.value>127 || (event.kind!=MidiControlKind::Controller && event.kind!=MidiControlKind::ProgramChange) || (event.kind==MidiControlKind::ProgramChange && (event.value || event.consumed)))throw std::invalid_argument("Invalid controller loop event");
        const double at=origin+event.at.value();if(at<origin || at>=finish)continue;
        auto copy=event;copy.at=Beat::fromDouble(std::fmod(at-loopStart,loopLength));result.push_back(std::move(copy));}
    std::stable_sort(result.begin(),result.end(),[](const auto &a,const auto &b){return a.at.value()<b.at.value();});return result;
}
} // namespace cw
