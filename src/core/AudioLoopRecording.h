// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include "core/Model.h"
#include "engine/RecordingRecovery.h"
#include <algorithm>
#include <limits>
namespace cw {
// GUI/worker only. The audio callback continues writing one bounded WAV.
inline RecordingLoopOrigin compileAudioRecordingLoop(const Document &d,unsigned rate){
    if(rate<8000 || rate>384000)throw std::invalid_argument("Invalid loop recording sample rate");
    if(!d.loopRange)throw std::invalid_argument("Set a loop range before loop audio recording");
    const TempoMap tempo(d);
    RecordingLoopOrigin loop{d.loopStart.value(),d.loopEnd.value(),
        std::uint64_t(std::llround(tempo.secondsAt(d.loopStart.value())*rate)),0};
    const auto last=std::uint64_t(std::llround(tempo.secondsAt(d.loopEnd.value())*rate));
    if(last<=loop.firstFrame)throw std::invalid_argument("Audio loop is too short");
    loop.frames=last-loop.firstFrame;validateRecordingLoop(loop,rate);return loop;
}
inline std::uint64_t loopRecordingLimit(const RecordingLoopOrigin &loop,std::int64_t advance,std::uint64_t requested){
    // At most 512 passes, independent of the callback's block size.
    if(loop.frames<2 || loop.frames>33554432 || !requested || requested>33554432 || advance<-23040000 || advance>23040000)
        throw std::invalid_argument("Invalid loop recording duration");
    const auto end=std::int64_t(loop.frames)*512+advance;
    if(end<2)throw std::invalid_argument("Recording compensation exceeds the loop take limit");
    return std::min(requested,std::uint64_t(end));
}
inline Beat recordingBeat(double value){
    if(!std::isfinite(value) || value<0 || value>1000000)throw std::invalid_argument("Invalid audio take time");
    // Retain finer precision for short partial passes without exceeding Beat's limits.
    const auto denominator=std::int64_t(std::min(1e9,std::floor(1e12/std::max(1.,value))));
    return Beat(std::llround(value*denominator),denominator);
}
struct AudioClipTiming {Beat start,length;double sampleStartSeconds=0;};
inline AudioClipTiming audioClipTiming(const TempoMap &tempo,double at,double sourceOffsetSeconds,
                                      std::uint64_t frames,unsigned sampleRate,bool recordedTake){
    if(!frames || !sampleRate)throw std::invalid_argument("Empty audio file");
    const auto roundedOffset=std::round(sourceOffsetSeconds*sampleRate);
    if(frames<2 || !(sourceOffsetSeconds>=0) || roundedOffset>=0x1p64 ||
       std::uint64_t(roundedOffset)>frames-2)
        throw std::invalid_argument("Recording compensation leaves fewer than two audio frames; WAV retained");
    const auto skipFrames=std::uint64_t(roundedOffset);
    // Recorded takes already align to samples and need finer beat precision.
    const auto encodeBeat=recordedTake?recordingBeat:Beat::fromDouble;
    const auto start=encodeBeat(at);
    const auto end=tempo.beatAt(tempo.secondsAt(at)+double(frames-skipFrames)/sampleRate);
    const auto duration=encodeBeat(end-(recordedTake?start.value():at));
    const auto sampleStart=skipFrames?std::nextafter(double(skipFrames)/sampleRate,std::numeric_limits<double>::infinity()):0.;
    return {start,duration,sampleStart};
}
inline RecordedAudioTakes splitRecordedAudioLoop(const Document &snapshot,const RecordingLoopOrigin &loop,
                                                 unsigned rate,std::uint64_t captured,std::int64_t advance){
    validateRecordingLoop(loop,rate);
    if(compileAudioRecordingLoop(snapshot,rate)!=loop || captured<2 || captured>33554432 ||
       advance< -std::int64_t(rate)*60 || advance>std::int64_t(rate)*60)
        throw std::invalid_argument("Loop recording does not match its project snapshot");
    const TempoMap tempo(snapshot);
    RecordedAudioTakes group{newId(),newId(),newId(),rate,0,captured,recordingBeat(loop.startBeat),recordingBeat(loop.endBeat-loop.startBeat)};
    auto raw=std::uint64_t(std::max<std::int64_t>(0,advance));
    while(raw<captured){
        const auto musical=std::uint64_t(std::int64_t(raw)-advance),pass=musical/loop.frames,offset=musical%loop.frames;
        if(pass>=512)throw std::invalid_argument("Loop recording exceeds 512 passes");
        const auto count=std::min(captured-raw,loop.frames-offset);
        if(count>=2){
            const double a=offset?std::clamp(tempo.beatAt(double(loop.firstFrame+offset)/rate),loop.startBeat,loop.endBeat):loop.startBeat;
            const double b=offset+count==loop.frames?loop.endBeat:std::clamp(tempo.beatAt(double(loop.firstFrame+offset+count)/rate),a,loop.endBeat);
            group.regions.push_back({newId(),raw,count,pass,recordingBeat(a-loop.startBeat),recordingBeat(b-a)});
        }
        raw+=count;
    }
    if(group.regions.empty())throw std::invalid_argument("Recording compensation leaves fewer than two audio frames; WAV retained");
    group.selected=unsigned(group.regions.size()-1); // Keep the last pass active, including a usable partial pass.
    validateRecordedAudioTakes(group);return group;
}
inline void selectRecordedAudioTake(Document &document,std::size_t channelIndex,unsigned selected){
    auto d=document;
    if(channelIndex>=d.channels.size() || !d.channels[channelIndex].recordedTakes)throw std::invalid_argument("Recorded audio takes are unavailable");
    auto &channel=d.channels[channelIndex];auto &group=*channel.recordedTakes;validateRecordedAudioTakes(group);
    if(selected>=group.regions.size() || channel.kind!="sampler")throw std::invalid_argument("Invalid recorded audio take selection");
    const auto &region=group.regions[selected];
    channel.sampler.startSeconds=std::nextafter(double(region.firstFrame)/group.rate,std::numeric_limits<double>::infinity());
    channel.sampler.endSeconds=std::nextafter(double(region.firstFrame+region.frames)/group.rate,std::numeric_limits<double>::infinity());
    group.selected=selected;
    auto pattern=std::find_if(d.patterns.begin(),d.patterns.end(),[&](const auto &p){return p.id==group.patternId;});
    if(pattern==d.patterns.end()){Pattern p;p.id=group.patternId;p.name=channel.name;d.patterns.push_back(std::move(p));pattern=std::prev(d.patterns.end());}
    auto note=std::find_if(pattern->notes.begin(),pattern->notes.end(),[&](const auto &n){return n.id==group.noteId;});
    const auto rate=channel.sampler.playbackRate;
    const auto scale=[rate](Beat beat){return rate==1.?beat:recordingBeat(beat.value()/rate);};
    Note replacement{group.noteId,scale(region.offset),scale(region.length),{PitchBinding::AbsoluteHz,440},1,channel.id};
    if(note==pattern->notes.end())pattern->notes.push_back(std::move(replacement));else *note=std::move(replacement);
    if(std::none_of(d.clips.begin(),d.clips.end(),[&](const auto &c){return c.patternId==group.patternId && c.channelId==channel.id;})){
        Clip clip;clip.id=newId();clip.patternId=group.patternId;clip.start=group.at;clip.length=scale(group.length);clip.row=int(channelIndex);clip.channelId=channel.id;d.clips.push_back(std::move(clip));
    }
    validate(d);document=std::move(d);
}
inline void removeRecordedAudioTake(Document &document,std::size_t index){
    auto next=document;
    if(index>=next.channels.size() || !next.channels[index].recordedTakes)throw std::invalid_argument("Recorded audio takes are unavailable");
    auto &group=*next.channels[index].recordedTakes;validateRecordedAudioTakes(group);
    if(group.regions.size()<2)throw std::invalid_argument("Keep at least one recorded pass");
    group.regions.erase(group.regions.begin()+group.selected);
    group.selected=std::min(group.selected,unsigned(group.regions.size()-1));
    selectRecordedAudioTake(next,index,group.selected);document=std::move(next);
}
} // namespace cw
