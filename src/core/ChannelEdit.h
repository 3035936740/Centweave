// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include "core/Model.h"
#include <algorithm>
namespace cw {
// Preserve the document's nonempty-channel invariant and unrelated Mixer strips.
inline bool removeInstrumentChannel(Document &document,const std::string &id){
    if(document.channels.size()<2 || std::none_of(document.channels.begin(),document.channels.end(),[&](const auto &c){return c.id==id;}))return false;
    std::erase_if(document.channels,[&](const auto &c){return c.id==id;});
    for(auto &pattern:document.patterns){std::erase_if(pattern.notes,[&](const auto &note){return note.channelId==id;});std::erase_if(pattern.masterExpression,[&](const auto &event){return event.channelId==id;});std::erase_if(pattern.masterPitch,[&](const auto &event){return event.channelId==id;});std::erase_if(pattern.midiControls,[&](const auto &event){return event.channelId==id;});std::erase_if(pattern.midiSysEx,[&](const auto &event){return event.channelId==id;});std::erase_if(pattern.pluginInputStates,[&](const auto &state){return state.channelId==id;});}
    std::erase_if(document.clips,[&](const auto &clip){return clip.channelId==id;});
    std::erase_if(document.automation,[&](const auto &lane){return lane.channelId==id;});
    return true;
}
}
