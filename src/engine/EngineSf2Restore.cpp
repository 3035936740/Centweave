// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "engine/AudioEngine.h"
#include "engine/Sf2PreparedRestore.h"
namespace cw {
bool AudioEngine::stageSf2Restore(PlanUpdate &update) noexcept {
    if(!update.sf2Restore)return true;
    std::array<Sf2PreparedRestore::View,32> views{};
    for(std::size_t channel=0;channel<instruments_.size();++channel){
        auto &view=views[channel];
        if(update.midiControlMask&(std::uint32_t(1)<<channel)){
            auto first=midiControlEditOffsets_[channel],last=midiControlEditOffsets_[channel+1];view.controls={midiControlEdits_->data()+first,last-first};
            first=playbackTailOffsets_[channel];last=playbackTailOffsets_[channel+1];view.tails={playbackTailEdits_->data()+first,last-first};
        }
        if(update.hasMidiGateEdits){const auto first=midiVoiceEditOffsets_[channel],last=midiVoiceEditOffsets_[channel+1];view.gates={midiVoiceEdits_->data()+first,last-first};}
    }
    return update.sf2Restore->stage({audioInstruments_.data(),instruments_.size()},{views.data(),instruments_.size()},
        renderEpoch_,position_,!update.linearProgramReplacement && cursorConsumed());
}
}
