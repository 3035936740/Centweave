// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include "core/AudioLoopRecording.h"
#include <span>
namespace cw {
struct RecordedPunchRegion {std::uint64_t firstFrame=0,frames=0;Beat at,length;};
inline std::vector<RecordedPunchRegion> recordedPunchRegions(const Document &snapshot,const RecordingPunchOrigin &origin,unsigned rate,
        std::uint64_t captured,std::int64_t advance,std::span<const std::uint64_t> boundaries){
    validateRecordingPunch(origin,rate);
    if(captured<2 || captured>33554432 || advance< -std::int64_t(rate)*60 || advance>std::int64_t(rate)*60 || boundaries.size()>1024)
        throw std::invalid_argument("Invalid manual Punch recording");
    std::uint64_t prior=0;for(auto at:boundaries){if(at<prior || at>33554432)throw std::invalid_argument("Invalid manual Punch boundaries");prior=at;}
    const TempoMap tempo(snapshot);std::vector<RecordedPunchRegion> regions;
    for(std::size_t i=0;i<boundaries.size();i+=2){
        const auto first=std::uint64_t(std::clamp(std::int64_t(boundaries[i])+advance,std::int64_t(0),std::int64_t(captured)));
        const auto last=i+1<boundaries.size()?std::uint64_t(std::clamp(std::int64_t(boundaries[i+1])+advance,std::int64_t(0),std::int64_t(captured))):captured;
        if(last<=first || last-first<2)continue;
        const auto target=std::int64_t(origin.playbackStartFrame)+std::int64_t(first)-advance;
        if(target<0)throw std::invalid_argument("Invalid manual Punch target");
        const auto at=tempo.beatAt(double(target)/rate),end=tempo.beatAt(double(target+std::int64_t(last-first))/rate);
        regions.push_back({first,last-first,recordingBeat(at),recordingBeat(end-at)});
    }
    return regions;
}
inline Document addRecordedPunchTrack(const Document &document,const Document &snapshot,const RecordingPunchOrigin &origin,unsigned rate,
        std::uint64_t frames,std::int64_t advance,std::span<const std::uint64_t> boundaries,const std::string &asset,const std::string &name){
    const auto regions=recordedPunchRegions(snapshot,origin,rate,frames,advance,boundaries);
    if(regions.empty())throw std::invalid_argument("No usable Punch regions were captured; WAV retained");
    auto d=document;if(d.channels.size()>=32)throw std::invalid_argument("32 instrument channel limit");
    Channel channel;channel.id=newId();channel.kind="sampler";channel.name=name;channel.asset=asset;
    channel.mixer=std::min(int(d.channels.size()+1),int(d.mixer.size()-1));channel.sampler.attack=channel.sampler.decay=channel.sampler.release=0;channel.sampler.sustain=1;
    for(const auto &region:regions){
        Note note{newId(),Beat{},region.length,{PitchBinding::AbsoluteHz,440},1,channel.id};
        // Independent physical source position; a fresh gate starts a fresh envelope.
        note.sampleOffsetSeconds=std::nextafter(double(region.firstFrame)/rate,std::numeric_limits<double>::infinity());
        if(!region.firstFrame)note.sampleOffsetSeconds=0;
        // A separate Pattern per piece preserves ordinary clip trim/copy semantics.
        Pattern piece;piece.id=newId();piece.name=name;piece.notes.push_back(std::move(note));
        Clip clip;clip.id=newId();clip.patternId=piece.id;clip.channelId=channel.id;clip.start=region.at;clip.length=region.length;clip.row=int(d.channels.size());
        d.patterns.push_back(std::move(piece));d.clips.push_back(std::move(clip));
    }
    d.channels.push_back(std::move(channel));validate(d);return d;
}
} // namespace cw
