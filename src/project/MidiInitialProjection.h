// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include "core/Model.h"
#include "core/ChannelSolo.h"
#include <algorithm>
#include <limits>
namespace cw {
// Export-only copy. One exact source beat of pre-roll places every initial
// command before the original capture without changing arrangement positions,
// note-relative curves, or capture ordering at the original musical positions.
inline Document projectInitialHistoryToMidi(const Document &source,bool *nativeOriginsOmitted=nullptr){
    if(nativeOriginsOmitted)*nativeOriginsOmitted=false;
    validate(source);auto out=source;
    const bool solo=std::any_of(out.channels.begin(),out.channels.end(),[](const auto &c){return c.solo;});
    auto audible=[&](const std::string &id){
        const auto c=std::find_if(out.channels.begin(),out.channels.end(),[&](const auto &v){return v.id==id;});
        return c!=out.channels.end() && !channelMutedByMix(c->muted, c->solo, solo);
    };
    auto shift=[](Beat &at){if(at.numerator>INT64_MAX-at.denominator)throw std::runtime_error("MIDI initial history time exceeds range");at=Beat(at.numerator+at.denominator,at.denominator);};
    for(auto &p:out.patterns){
        // Native state outside the exported arrangement must neither add a
        // prefix nor reject an unrelated audible part. Override routing decides
        // audibility, not the original channel stored in the captured state.
        std::erase_if(p.pluginInputStates,[&](const auto &state){
            return std::none_of(out.clips.begin(),out.clips.end(),[&](const auto &clip){
                return !clip.muted && clip.patternId==p.id && clip.includesChannel(state.channelId) && audible(clip.channelId.empty()?state.channelId:clip.channelId);
            });
        });
        if(p.pluginInputStates.empty())continue;
        if(nativeOriginsOmitted)*nativeOriginsOmitted=true;
        for(const auto &clip:out.clips)if(!clip.muted && clip.patternId==p.id && !clip.channelScoped && !clip.channelId.empty() && audible(clip.channelId) && p.pluginInputStates.size()>1)
            throw std::runtime_error("MIDI export cannot merge independent initial plugin origins through a Clip override");
        std::vector<MidiControlEvent> prefix;
        std::uint64_t order=0;
        for(const auto &e:p.midiControls)order=std::max(order,e.order);
        for(const auto &e:p.midiSysEx)order=std::max(order,e.order);
        for(const auto &n:p.notes)if(n.midiCaptureId==p.midiCaptureId)order=std::max(order,n.midiOrder);
        for(const auto &state:p.pluginInputStates)for(const auto &c:state.controls){
            using Kind=Pattern::PluginInputControl::Kind;
            if(c.kind==Kind::Parameter)continue; // Reported by the export caller.
            MidiControlEvent e;e.id=newId();e.channelId=state.channelId;e.midiChannel=c.channel;e.controller=c.number;e.value=unsigned(c.value);
            e.kind=c.kind==Kind::Program?MidiControlKind::ProgramChange:MidiControlKind::Controller;
            if(!p.midiCaptureId.empty()){if(order>=1000000)throw std::runtime_error("MIDI initial history order exceeds range");e.order=++order;}
            prefix.push_back(std::move(e));
        }
        p.pluginInputStates.clear();
        if(prefix.empty())continue;
        if(prefix.size()>65536-p.midiControls.size())throw std::runtime_error("MIDI initial history exceeds controller capacity");
        for(auto &n:p.notes){shift(n.start);if(n.midiOrder)shift(n.midiOrderAt);}
        for(auto &e:p.midiControls){shift(e.at);if(e.order)shift(e.orderAt);}
        for(auto &e:p.masterPitch)shift(e.at);
        for(auto &e:p.masterExpression)shift(e.at);
        for(auto &e:p.midiSysEx){shift(e.at);if(e.order)shift(e.orderAt);}
        for(auto &clip:out.clips)if(clip.patternId==p.id)shift(clip.sourceOffset);
        prefix.insert(prefix.end(),p.midiControls.begin(),p.midiControls.end());p.midiControls=std::move(prefix);
    }
    validate(out);return out;
}
} // namespace cw
