// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "project/PartStretch.h"
#include "project/TimeStretch.h"
#include "engine/AudioEngine.h"
#include "instruments/sampler/SampleAsset.h"
#include "core/Paths.h"
#include "core/PatternClone.h"
#include "core/PatternEdit.h"
#include <algorithm>
namespace cw {
namespace {
const Clip &part(const Document &d,const std::string &id){
    const auto found=std::find_if(d.clips.begin(),d.clips.end(),[&](const auto &p){return p.id==id;});
    if(found==d.clips.end())throw std::invalid_argument("Audio part is unavailable");return *found;
}
const Channel &instrument(const Document &d,const Clip &p){
    const auto found=std::find_if(d.channels.begin(),d.channels.end(),[&](const auto &c){return c.id==p.channelId;});
    if(found==d.channels.end() || found->kind!="sampler")throw std::invalid_argument("Select a sampler audio part");return *found;
}
std::uint64_t targetFrames(const Document &d,const Clip &p,double beats){
    if(!std::isfinite(beats) || beats<=0 || beats>1000000)throw std::invalid_argument("Invalid stretched part length");
    const TempoMap tempo(d);const auto first=std::llround(tempo.secondsAt(p.start.value())*48000);
    const auto source=std::llround(tempo.secondsAt(p.start.value()+p.length.value())*48000)-first;
    const auto target=std::llround(tempo.secondsAt(p.start.value()+beats)*48000)-first;
    if(source<2 || target<2 || double(target)/source<.25 || double(target)/source>4)throw std::invalid_argument("Time stretch duration ratio must be between 0.25 and 4");return std::uint64_t(target);
}
}
bool canStretchPart(const Document &d,const std::string &id){
    if(d.channels.size()>=32)return false;
    try{const auto &p=part(d,id);return !p.muted && instrument(d,p).kind=="sampler";}catch(const std::invalid_argument &){return false;}
}
void renderStretchedPart(const Document &d,const std::string &id,double beats,const std::filesystem::path &root,const std::filesystem::path &output,const std::atomic<bool> *cancel,std::atomic<float> *progress){
    validate(d);if(!canStretchPart(d,id))throw std::invalid_argument("Select an unmuted sampler part and leave a free instrument track");
    const auto &p=part(d,id);const auto &channel=instrument(d,p);const auto frames=targetFrames(d,p,beats);
    if(std::filesystem::exists(output))throw std::runtime_error("Output exists; choose a new filename");
    auto source=output;source+=".part-render.wav";
    if(std::filesystem::exists(source))throw std::runtime_error("Temporary output exists; choose a new filename");
    struct Cleanup {std::filesystem::path path;~Cleanup(){std::error_code error;std::filesystem::remove(path,error);}} cleanup{source};
    auto render=d;render.channels={channel};auto &dry=render.channels[0];dry.gain=1;dry.pan=0;dry.muted=false;dry.solo=false;dry.mixer=0;
    const auto pattern=std::find_if(d.patterns.begin(),d.patterns.end(),[&](const auto &value){return value.id==p.patternId;});
    render.patterns={*pattern};
    keepPatternChannel(render.patterns[0], channel.id);
    // The temporary row is only a render destination. Do not bake the playlist's mute/solo mask.
    render.arrangementTracks.clear();
    render.arrangementSoloRows.clear();
    std::erase_if(render.markers,[](const auto &m){return !m.arrangementGlobal();});
    render.clips={p};render.clips[0].row=0;render.automation.clear();render.masterGain=1;render.mixer=std::vector<MixerStrip>(d.mixer.size());render.loopRange=false;
    exportWav(render,root,source,48000,cancel,0,WavEncoding::Float32,false,-100,.5,nullptr,{},p.start.value(),p.start.value()+p.length.value());
    timeStretchFile(source,output,frames,cancel,progress);
}
Document applyStretchedPart(const Document &d,const std::string &id,double beats,const std::filesystem::path &audio){
    validate(d);if(!canStretchPart(d,id))throw std::invalid_argument("Select an unmuted sampler part and leave a free instrument track");
    const auto &source=part(d,id);const auto &original=instrument(d,source);const auto frames=targetFrames(d,source,beats);
    const auto metadata=SampleAsset::inspect(audio);if(metadata.frames!=frames || metadata.sampleRate!=48000 || metadata.channels!=2)throw std::invalid_argument("Stretched audio does not match part duration");
    auto result=d;for(auto &p:result.clips)if(p.id==id)p.muted=true;
    auto channel=original;channel.recordedTakes.reset();channel.id=newId();channel.name+=" [stretch]";channel.asset=pathToUtf8(std::filesystem::absolute(audio));channel.sampler=SamplerSettings{};
    channel.sampler.attack=channel.sampler.decay=channel.sampler.release=0;channel.sampler.sustain=1;channel.sampler.resamplingQuality=original.sampler.resamplingQuality;
    Pattern pattern;pattern.id=newId();pattern.name=channel.name;pattern.notes.push_back({newId(),Beat(0),Beat::fromDouble(beats),Pitch{},1,channel.id});
    Clip clip;clip.id=newId();clip.patternId=pattern.id;clip.start=source.start;clip.length=Beat::fromDouble(beats);clip.channelId=channel.id;clip.row=int(result.channels.size());
    // The source is already rendered. Give the result the same playback semantics as imported audio.
    pattern.arrangementOnly=true;
    bindAudioClipChannel(pattern,channel.id);
    clip.audioSource=true;
    clip.channelScoped=true;
    if(!arrangementRowAudible(d,clip.row) && arrangementRowAudible(d,source.row))clip.row=source.row;
    for(const auto &lane:d.automation)if(lane.channelId==original.id && (lane.parameter=="gainDb" || lane.parameter=="pan")){
        auto copy=lane;copy.id=newId();copy.channelId=channel.id;
        if(copy.anchorClipId==source.id) {
            copy.anchorPatternId=pattern.id;
            copy.anchorClipId=clip.id;
        }
        for(auto &point:copy.points)point.id=newId();
        result.automation.push_back(std::move(copy));
    }
    result.channels.push_back(std::move(channel));result.patterns.push_back(std::move(pattern));result.clips.push_back(std::move(clip));validate(result);return result;
}
}
