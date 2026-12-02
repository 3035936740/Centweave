// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "instruments/sampler/SamplerInstrument.h"
namespace cw {
void SamplerInstrument::bindPlaybackVoice(std::uint64_t id,const PlaybackVoiceIdentity &identity){
    Voice *newest=nullptr;for(auto &voice:voices_)if(id && voice.id==id && voice.stage!=Stage::Release && !voice.editTail && (!newest || voice.age>newest->age))newest=&voice;
    if(newest)newest->playback=identity;
}
std::size_t SamplerInstrument::playbackVoices(std::span<PlaybackVoiceRef> out) const noexcept {
    std::size_t count=0;for(const auto &voice:voices_)if(voice.id && voice.playback.valid){
        if(count<out.size())out[count]={voice.id,voice.age,voice.playback,voice.midi,voice.stage==Stage::Release};++count;
    }return count;
}
bool SamplerInstrument::preparePlaybackTailEdits(std::span<const PlaybackTailEdit> edits) const noexcept {
    for(const auto &e:edits)if(!e.id || !e.instance || e.address.channel>15 || (!e.state.empty() && !ControlState::parse(e.state)))return false;
    return true;
}
void SamplerInstrument::applyPlaybackTailEdits(std::span<const PlaybackTailEdit> edits) noexcept {
    for(const auto &e:edits)for(auto &voice:voices_)if(voice.id==e.id && voice.age==e.instance && voice.stage==Stage::Release){
        if(e.killed){voice.id=0;break;}
        const auto state=e.state.empty()?ControlState{}:*ControlState::parse(e.state);applyControls(voice,state);voice.midi=e.address;
        const auto index=e.bind?controller(e.address,false):controllers_.size();
        voice.controller=index<controllers_.size()?index:SIZE_MAX;voice.controllerGeneration=index<controllers_.size()?controllers_[index].generation:0;
        break;
    }
}
}
