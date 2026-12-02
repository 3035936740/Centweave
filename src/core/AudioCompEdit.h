// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include "core/AudioLoopRecording.h"
namespace cw {
inline AudioComp audioCompFromTakes(const Document &d,std::size_t index){
    if(index>=d.channels.size() || !d.channels[index].recordedTakes)throw std::invalid_argument("Select a recorded take track");
    const auto &channel=d.channels[index];const auto &g=*channel.recordedTakes;validateRecordedAudioTakes(g);
    auto initial=g.selected;if(g.regions[initial].offset.value()!=0 || g.regions[initial].length!=g.length){for(unsigned i=0;i<g.regions.size();++i)if(g.regions[i].offset.value()==0 && g.regions[i].length==g.length){initial=i;break;}}const auto &selected=g.regions[initial];
    AudioComp c;c.id=newId();c.name=channel.name+" [comp]";c.channelId=newId();c.patternId=newId();c.noteId=newId();c.at=recordingBeat(g.at.value()+selected.offset.value());c.rate=g.rate;c.frames=selected.frames;c.muteChannels={channel.id};
    const TempoMap tempo(d);const auto start=tempo.secondsAt(c.at.value());
    for(const auto &take:g.regions)c.takes.push_back({newId(),"Take "+std::to_string(take.pass+1),channel.asset,g.rate,take.firstFrame,take.frames,tempo.secondsAt(g.at.value()+take.offset.value())-start});
    c.sections.push_back({newId(),c.takes[initial].id,0,c.frames,0,1});validateAudioComp(c);return c;
}
inline void splitCompSection(AudioComp &comp,std::uint64_t frame){
    auto c=comp;validateAudioComp(c);
    for(std::size_t i=0;i<c.sections.size();++i){auto &r=c.sections[i];if(frame==r.first || frame==r.end)return;if(frame>r.first && frame<r.end){
        if(frame-r.first<2 || r.end-frame<2)throw std::invalid_argument("Comp section needs at least two frames");
        auto right=r;right.id=newId();right.source+=frame-r.first;right.first=frame;r.end=frame;c.sections.insert(c.sections.begin()+i+1,std::move(right));validateAudioComp(c);comp=std::move(c);return;}}
    throw std::invalid_argument("Comp split is outside the output");
}
inline void chooseCompRange(AudioComp &comp,const std::string &takeId,std::uint64_t first,std::uint64_t end){
    auto c=comp;validateAudioComp(c);if(first>=end || end>c.frames || end-first<2)throw std::invalid_argument("Invalid comp selection");
    const auto take=std::find_if(c.takes.begin(),c.takes.end(),[&](const auto &t){return t.id==takeId;});if(take==c.takes.end())throw std::invalid_argument("Comp take is unavailable");
    const auto offset=std::llround((double(first)/c.rate-take->timelineSeconds)*c.rate);
    if(offset<0 || std::uint64_t(offset)>compTakeFrames(*take,c.rate) || end-first>compTakeFrames(*take,c.rate)-std::uint64_t(offset))throw std::invalid_argument("Take does not cover the selected range");
    splitCompSection(c,first);splitCompSection(c,end);
    for(auto &r:c.sections)if(r.first>=first && r.end<=end){r.takeId=takeId;r.source=std::uint64_t(offset)+r.first-first;}
    validateAudioComp(c);comp=std::move(c);
}
inline void moveCompBoundary(AudioComp &comp,std::size_t right,std::uint64_t frame){
    auto c=comp;validateAudioComp(c);if(!right || right>=c.sections.size())throw std::invalid_argument("Invalid comp boundary");
    auto &a=c.sections[right-1],&b=c.sections[right];if(frame<a.first+2 || frame+2>b.end)throw std::invalid_argument("Comp section needs at least two frames");
    const auto offset=std::int64_t(b.source)+std::int64_t(frame)-std::int64_t(b.first);if(offset<0)throw std::invalid_argument("Comp boundary exceeds its take");a.end=frame;b.first=frame;b.source=std::uint64_t(offset);
    validateAudioComp(c);comp=std::move(c);
}
} // namespace cw
