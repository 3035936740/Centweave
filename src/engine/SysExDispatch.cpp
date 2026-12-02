// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "engine/SysExDispatch.h"
namespace cw {
bool dispatchSysExEvent(const SysExTimeline &plan,const SysExTimeline::Event &e,std::size_t bound,IInstrument &source){
    if(e.context!=bound || e.context>=plan.contexts.size() || e.source>=plan.sources.size() || !source.midiSysExTransportSupported())return false;
    const MidiSysExView message{plan.sources[e.source].bytes};
    if(!message.valid())return false;
    return source.sendMidiSysExBatch({&message,1});
}
bool dispatchSysExFrame(const SysExTimeline &plan,std::span<IInstrument *const> sources,std::uint64_t frame,std::size_t &cursor){
    if(cursor>plan.events.size() || (cursor<plan.events.size() && plan.events[cursor].frame<frame))return false;
    while(cursor<plan.events.size() && plan.events[cursor].frame==frame){
        const auto &e=plan.events[cursor];
        if(e.context>=sources.size() || !sources[e.context] || !dispatchSysExEvent(plan,e,e.context,*sources[e.context]))return false;
        ++cursor;
    }
    return true;
}
} // namespace cw
