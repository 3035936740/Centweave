// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "project/AudioComp.h"
#include "project/ProjectPublication.h"
#include "core/AudioLoopRecording.h"
#include "core/Paths.h"
#include "engine/RecordingRecovery.h"
#include "instruments/sampler/SampleAsset.h"
#include "instruments/sampler/SincVoice.h"
#include <algorithm>
#include <array>
#include <numbers>
#include <map>
namespace cw {
namespace {
void cancelled(const std::atomic<bool> *cancel){if(cancel && cancel->load())throw std::runtime_error("Audio comp rendering cancelled; originals preserved");}
const CompTake &takeFor(const AudioComp &c,const CompSection &r){return *std::find_if(c.takes.begin(),c.takes.end(),[&](const auto &t){return t.id==r.takeId;});}
double fade(double value,bool power){return power?std::sin(value*std::numbers::pi/2):value;}
std::vector<float> readSection(const AudioComp &c,const CompSection &r,std::uint64_t pre,std::uint64_t post,const std::filesystem::path &base,const std::atomic<bool> *cancel){
    const auto &take=takeFor(c,r);auto path=pathFromUtf8(take.asset);if(path.is_relative())path=base/path;
    const auto info=SampleAsset::inspect(path);if(info.sampleRate!=take.rate || take.firstFrame>info.frames || take.frames>info.frames-take.firstFrame)throw std::runtime_error("Comp source no longer matches its saved range");
    const auto bytes=std::filesystem::file_size(path);const auto stamp=std::filesystem::last_write_time(path);
    auto sample=SampleAsset::loadForPlayback(path,true,SampleLoadMode::Streaming);const auto frames=r.end-r.first+pre+post;std::vector<float> pcm(std::size_t(frames)*2);
    const auto start=double(take.firstFrame)+double(r.source-pre)*take.rate/c.rate;
    if(take.rate==c.rate){int hint=-1;for(std::uint64_t i=0;i<frames;++i){if(!(i%256))cancelled(cancel);if(!sample.readFrame(std::uint64_t(start)+i,pcm[i*2],pcm[i*2+1],hint))throw std::runtime_error("Comp source read failed");}}
    else {SincVoice voice(sample,std::size_t(take.firstFrame),std::size_t(take.firstFrame+take.frames),false,false);const auto step=double(take.rate)/c.rate;if(!voice.reset(start,step))throw std::runtime_error("Comp source resampling failed");for(std::uint64_t i=0;i<frames;){cancelled(cancel);const auto n=int(std::min<std::uint64_t>(256,frames-i));if(voice.render(pcm.data()+i*2,n,step)!=n)throw std::runtime_error("Comp source resampling failed");i+=n;}}
    if(std::filesystem::file_size(path)!=bytes || std::filesystem::last_write_time(path)!=stamp)throw std::runtime_error("Comp source changed during rendering");
    for(auto &value:pcm){if(!std::isfinite(value))throw std::runtime_error("Invalid comp source audio");value*=float(r.gain);}return pcm;
}
}
std::vector<CompSeam> planCompSeams(const AudioComp &c){
    validateAudioComp(c);std::vector<CompSeam> seams;const auto requested=std::uint64_t(std::llround(c.fadeMs*c.rate/1000));
    for(std::size_t i=1;i<c.sections.size();++i){const auto &a=c.sections[i-1],&b=c.sections[i];const auto lenA=a.end-a.first,lenB=b.end-b.first;
        const auto h=std::min({requested/2,lenA/2,lenB/2,compTakeFrames(takeFor(c,a),c.rate)-a.source-lenA,b.source});
        seams.push_back({h,h?0:std::min({requested,lenA/2,lenB/2})});}
    return seams;
}
void renderAudioComp(const AudioComp &c,const std::filesystem::path &base,const std::filesystem::path &output,const std::atomic<bool> *cancel,std::atomic<float> *progress){
    validateAudioComp(c);cancelled(cancel);if(std::filesystem::exists(output))throw std::runtime_error("Output exists; choose a new filename");
    struct SourceStamp {std::uintmax_t bytes;std::filesystem::file_time_type time;};std::map<std::filesystem::path,SourceStamp> stamps;
    for(const auto &section:c.sections){auto path=pathFromUtf8(takeFor(c,section).asset);if(path.is_relative())path=base/path;if(!stamps.contains(path))stamps.emplace(path,SourceStamp{std::filesystem::file_size(path),std::filesystem::last_write_time(path)});}
    auto temporary=output;temporary+=".comp-"+newId()+".wav";auto *file=createRecordingWav(temporary,c.rate,2);
    struct Cleanup {SNDFILE *file;std::filesystem::path path;~Cleanup(){if(file)sf_close(file);std::error_code ec;std::filesystem::remove(path,ec);}} cleanup{file,temporary};
    const auto seams=planCompSeams(c);std::vector<float> pending;std::uint64_t written=0;
    auto write=[&](const float *data,std::uint64_t count){for(std::uint64_t i=0;i<count;){cancelled(cancel);const auto n=std::min<std::uint64_t>(4096,count-i);for(std::uint64_t v=0;v<n*2;++v)if(!std::isfinite(data[i*2+v]))throw std::runtime_error("Non-finite comp output");if(sf_writef_float(file,data+i*2,sf_count_t(n))!=sf_count_t(n))throw std::runtime_error("Comp output write failed");written+=n;i+=n;if(progress)progress->store(float(double(written)/c.frames));}};
    const auto edge=std::uint64_t(std::llround(c.fadeMs*c.rate/1000));
    for(std::size_t i=0;i<c.sections.size();++i){
        const auto &r=c.sections[i];const auto length=r.end-r.first;const auto pre=i?seams[i-1].halfOverlap:0,post=i<seams.size()?seams[i].halfOverlap:0;auto pcm=readSection(c,r,pre,post,base,cancel);
        const auto fadeIn=i?seams[i-1].edgeFade:(c.fadeEdges?std::min(edge,length/2):0),fadeOut=i<seams.size()?seams[i].edgeFade:(c.fadeEdges?std::min(edge,length/2):0);
        for(std::uint64_t f=0;f<fadeIn;++f){const auto gain=fade(fadeIn>1?double(f)/(fadeIn-1):0,c.equalPower);pcm[(pre+f)*2]*=float(gain);pcm[(pre+f)*2+1]*=float(gain);}
        for(std::uint64_t f=0;f<fadeOut;++f){const auto gain=fade(fadeOut>1?double(fadeOut-1-f)/(fadeOut-1):0,c.equalPower);pcm[(pre+length-fadeOut+f)*2]*=float(gain);pcm[(pre+length-fadeOut+f)*2+1]*=float(gain);}
        if(pre){if(pending.size()!=pre*4)throw std::runtime_error("Comp seam state mismatch");for(std::uint64_t f=0;f<pre*2;++f){const auto t=double(f)/(pre*2-1);for(unsigned ch=0;ch<2;++ch)pending[f*2+ch]=float(pending[f*2+ch]*fade(1-t,c.equalPower)+pcm[f*2+ch]*fade(t,c.equalPower));}write(pending.data(),pre*2);}
        const auto begin=pre*2,end=pre+length-post;if(end<begin)throw std::runtime_error("Comp fades exceed section length");write(pcm.data()+begin*2,end-begin);
        pending.assign(pcm.begin()+std::ptrdiff_t(end*2),pcm.end());
    }
    if(written!=c.frames || !pending.empty())throw std::runtime_error("Comp output length mismatch");sf_write_sync(file);const auto closed=sf_close(file);cleanup.file=nullptr;if(closed)throw std::runtime_error("Comp output close failed");cancelled(cancel);
    const auto info=SampleAsset::inspect(temporary);if(info.frames!=c.frames || info.sampleRate!=c.rate || info.channels!=2)throw std::runtime_error("Comp output validation failed");
    for(const auto &[path,stamp]:stamps)if(std::filesystem::file_size(path)!=stamp.bytes || std::filesystem::last_write_time(path)!=stamp.time)throw std::runtime_error("Comp source changed during rendering");
    detail::publishProjectCollection(temporary,output,cancel);if(progress)progress->store(1);
}
Document applyAudioComp(const Document &document,const AudioComp &comp,const std::filesystem::path &output){
    validate(document);const auto saved=std::find_if(document.audioComps.begin(),document.audioComps.end(),[&](const auto &c){return c.id==comp.id;});if(saved==document.audioComps.end() || *saved!=comp)throw std::runtime_error("Comp recipe changed; render again");
    const auto info=SampleAsset::inspect(output);if(info.frames!=comp.frames || info.sampleRate!=comp.rate || info.channels!=2)throw std::runtime_error("Comp output does not match its recipe");
    auto d=document;auto channel=std::find_if(d.channels.begin(),d.channels.end(),[&](const auto &c){return c.id==comp.channelId;});
    if(channel==d.channels.end()){if(d.channels.size()>=32)throw std::runtime_error("32 instrument channel limit");Channel c;c.id=comp.channelId;c.name=comp.name;c.kind="sampler";c.mixer=std::min(int(d.channels.size()+1),int(d.mixer.size()-1));for(const auto &original:d.channels)if(std::find(comp.muteChannels.begin(),comp.muteChannels.end(),original.id)!=comp.muteChannels.end()){c.gain=original.gain;c.pan=original.pan;c.mixer=original.mixer;c.solo=original.solo;break;}for(const auto &original:d.channels)if(std::find(comp.muteChannels.begin(),comp.muteChannels.end(),original.id)!=comp.muteChannels.end()){const auto lanes=d.automation;for(const auto &lane:lanes)if(lane.channelId==original.id && (lane.parameter=="gainDb" || lane.parameter=="pan")){auto copy=lane;copy.id=newId();copy.channelId=c.id;for(auto &point:copy.points)point.id=newId();d.automation.push_back(std::move(copy));}break;}d.channels.push_back(c);channel=std::prev(d.channels.end());}
    channel->kind="sampler";channel->asset=pathToUtf8(std::filesystem::absolute(output));channel->recordedTakes.reset();channel->sampler=SamplerSettings{};channel->sampler.attack=channel->sampler.decay=channel->sampler.release=0;channel->sampler.sustain=1;channel->pluginState.clear();channel->pluginOutputRoutes.clear();channel->pluginOutputIds.clear();channel->vst3OutputIdentities.clear();
    const TempoMap tempo(d);const auto length=recordingBeat(tempo.beatAt(tempo.secondsAt(comp.at.value())+double(comp.frames)/comp.rate)-comp.at.value());
    auto pattern=std::find_if(d.patterns.begin(),d.patterns.end(),[&](const auto &p){return p.id==comp.patternId;});if(pattern==d.patterns.end()){Pattern p;p.id=comp.patternId;p.name=comp.name;d.patterns.push_back(p);pattern=std::prev(d.patterns.end());}
    auto note=std::find_if(pattern->notes.begin(),pattern->notes.end(),[&](const auto &n){return n.id==comp.noteId;});Note n{comp.noteId,Beat{},length,{PitchBinding::AbsoluteHz,440},1,comp.channelId};if(note==pattern->notes.end())pattern->notes.push_back(n);else *note=n;
    if(std::none_of(d.clips.begin(),d.clips.end(),[&](const auto &c){return c.patternId==comp.patternId && c.channelId==comp.channelId;})){Clip clip;clip.id=newId();clip.patternId=comp.patternId;clip.channelId=comp.channelId;clip.start=comp.at;clip.length=length;clip.row=int(channel-d.channels.begin());d.clips.push_back(clip);}
    if(comp.muteOriginals)for(auto &c:d.channels)if(c.id!=comp.channelId && std::find(comp.muteChannels.begin(),comp.muteChannels.end(),c.id)!=comp.muteChannels.end())c.muted=true;
    validate(d);return d;
}
} // namespace cw
