// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "instruments/sampler/SamplerInstrument.h"
#include "instruments/sampler/SincVoice.h"
#include "instruments/sampler/StreamedSample.h"
#include <algorithm>
namespace cw {
SamplerInstrument::SamplerInstrument(const std::filesystem::path &path, double rate,
                                     const SamplerSettings &settings,bool offline,SampleLoadMode mode)
    : sample_(SampleAsset::loadForPlayback(path,offline,mode)), settings_(settings), sampleRate_(rate) {
    validateSampler(settings_);
    if (!std::isfinite(rate) || rate < 8000 || rate > 384000)
        throw std::invalid_argument("Invalid sampler output rate");
    auto start = settings.startSeconds * sample_.sampleRate;
    auto end = settings.endSeconds == 0 ? double(sample_.frames())
                                        : settings.endSeconds * sample_.sampleRate;
    if (start >= sample_.frames() || end > sample_.frames() + 1e-6 || end - start < 2)
        throw std::invalid_argument("Sample start/end must select at least two available frames");
    first_ = std::size_t(start);
    end_ = std::min(sample_.frames(), std::size_t(end));
    if (end_ - first_ < 2)
        throw std::invalid_argument("Sample region too short");
    if(sample_.stream){
        sample_.stream->warm(first_,std::min(end_,first_+StreamedSample::pageFrames*4),true);
        sample_.stream->warm(end_>StreamedSample::pageFrames*4?std::max(first_,end_-StreamedSample::pageFrames*4):first_,end_,true);
    }
    if(settings_.resamplingQuality==1)
        for(auto &voice:sinc_)voice=std::make_unique<SincVoice>(sample_,first_,end_,settings_.loop,settings_.reverse);
}
SamplerInstrument::~SamplerInstrument()=default;
void SamplerInstrument::prefetchPosition(double position,double step,bool wait){
    if(!sample_.stream || !std::isfinite(position) || !std::isfinite(step))return;
    if(settings_.loop){const auto length=double(end_-first_);position=first_+std::fmod(std::fmod(position-first_,length)+length,length);}
    if(position<first_ || position>=end_)return;
    const auto center=std::size_t(position),radius=std::size_t(std::min(double(StreamedSample::pageFrames*32),std::ceil(std::abs(step)*(sampleRate_*.25+256))+4096));
    const auto begin=center>radius?std::max(first_,center-radius):first_,end=std::min(end_,center+radius+1);
    if(wait)sample_.stream->warm(begin,end);else sample_.stream->request(begin,end);
    if(settings_.loop && (begin==first_ || end==end_)){
        const auto otherBegin=begin==first_?(end_>radius?std::max(first_,end_-radius):first_):first_;
        const auto otherEnd=begin==first_?end_:std::min(end_,first_+radius);
        if(wait)sample_.stream->warm(otherBegin,otherEnd);else sample_.stream->request(otherBegin,otherEnd);
    }
}
double SamplerInstrument::historyPosition(const NotePlaybackHistory &history) const noexcept {
    return (settings_.reverse?double(end_-1):double(first_))+history.frequencySeconds*double(sample_.sampleRate)/settings_.rootHz*std::exp2(settings_.fineCents/1200)*(settings_.reverse?-1:1);
}
void SamplerInstrument::prefetchNote(double hz,double seconds,bool wait){prefetchNoteWithHistory(hz,{seconds,hz*seconds},wait);}
void SamplerInstrument::prefetchNoteWithHistory(double hz,const NotePlaybackHistory &history,bool wait){
    if(!sample_.stream || !std::isfinite(hz) || hz<=0 || !std::isfinite(history.seconds) || history.seconds<0 || !std::isfinite(history.frequencySeconds) || history.frequencySeconds<0)return;
    const auto step=double(sample_.sampleRate)/sampleRate_*hz*std::exp2(settings_.fineCents/1200)/settings_.rootHz*(settings_.reverse?-1:1);
    prefetchPosition(historyPosition(history),step,wait);
}
NoteReadiness SamplerInstrument::noteReadiness(double hz,double seconds) noexcept {return noteReadinessWithHistory(hz,{seconds,hz*seconds});}
NoteReadiness SamplerInstrument::noteReadinessWithHistory(double hz,const NotePlaybackHistory &history) noexcept {
    if(!sample_.stream)return NoteReadiness::Ready;
    if(sample_.stream->failed() || !std::isfinite(history.seconds) || history.seconds<0 || !std::isfinite(history.frequencySeconds) || history.frequencySeconds<0)return NoteReadiness::Failed;
    const auto step=double(sample_.sampleRate)/sampleRate_*hz*std::exp2(settings_.fineCents/1200)/settings_.rootHz*(settings_.reverse?-1:1);
    auto position=historyPosition(history);
    if(!std::isfinite(position) || !std::isfinite(step))return NoteReadiness::Failed;
    if(settings_.loop){const auto length=double(end_-first_);position=first_+std::fmod(std::fmod(position-first_,length)+length,length);}
    if(position<first_ || position>=end_)return NoteReadiness::Ready;
    prefetchPosition(position,step,false);
    const auto center=std::size_t(position),radius=std::size_t(std::min(double(StreamedSample::pageFrames*32),std::ceil(std::abs(step)*512)+4096));
    const auto begin=center>radius?std::max(first_,center-radius):first_,end=std::min(end_,center+radius+1);
    bool ready=sample_.stream->readyRange(begin,end);
    if(settings_.loop && begin==first_)ready=ready && sample_.stream->readyRange(end_>radius?std::max(first_,end_-radius):first_,end_);
    if(settings_.loop && end==end_)ready=ready && sample_.stream->readyRange(first_,std::min(end_,first_+radius));
    return ready?NoteReadiness::Ready:NoteReadiness::Pending;
}
bool SamplerInstrument::noteOn(std::uint64_t id, double hz, double velocity) {
    hz *= std::exp2(settings_.fineCents / 1200);
    if (!id || !std::isfinite(hz) || hz <= 0 || hz >= sampleRate_ / 2 || !std::isfinite(velocity) ||
        velocity <= 0 || velocity > 1)
        return false;
    const auto step=double(sample_.sampleRate)/sampleRate_*hz/settings_.rootHz*(settings_.reverse?-1:1);
    if(!std::isfinite(step) || step==0)return false;
    if(settings_.resamplingQuality && !SincVoice::supportsStep(step))return false;
    auto selected = voices_.begin();
    for (auto it = voices_.begin(); it != voices_.end(); ++it) {
        if (!it->id) {
            selected = it;
            break;
        }
        if ((it->stage == Stage::Release && selected->stage != Stage::Release) ||
            ((it->stage == Stage::Release) == (selected->stage == Stage::Release) &&
             it->age < selected->age))
            selected = it;
    }
    if (selected->id)
        ++stolen_;
    *selected = {};
    selected->id = id;
    selected->age = ++clock_;
    selected->position = settings_.reverse ? double(end_ - 1) : double(first_);
    selected->step = step;
    if(settings_.resamplingQuality && !sinc_[std::size_t(selected-voices_.begin())]->reset(selected->position,step)){selected->id=0;resamplingError_.store(true);return false;}
    selected->velocity = velocity;
    if (settings_.attack == 0) {
        selected->envelope = 1;
        selected->stage = Stage::Decay;
    }
    return true;
}
bool SamplerInstrument::seekNote(std::uint64_t id,double hz,double velocity,double seconds) {
    return seekNoteWithHistory(id,hz,velocity,{seconds,hz*seconds});
}
bool SamplerInstrument::seekNoteWithHistory(std::uint64_t id,double hz,double velocity,const NotePlaybackHistory &history) {
    const double age=std::round(history.seconds*sampleRate_);
    if(!std::isfinite(history.seconds) || history.seconds<0 || !std::isfinite(history.frequencySeconds) || history.frequencySeconds<0 || !std::isfinite(age) || age>=double(UINT64_MAX))return false;
    auto position=historyPosition(history);if(!std::isfinite(position))return false;
    if(settings_.loop){const auto length=double(end_-first_);position=first_+std::fmod(std::fmod(position-first_,length)+length,length);}
    if(position<first_ || position>=end_)return false;
    if(!noteOn(id,hz,velocity))return false;
    const auto attack=std::ceil(settings_.attack*sampleRate_),decay=std::max(1.,std::ceil(settings_.decay*sampleRate_));
    for(auto &v:voices_)if(v.id==id && v.stage!=Stage::Release){
        v.position=position;
        if(age<attack){v.stage=Stage::Attack;v.envelopeFrame=std::uint64_t(age);v.envelope=age/(settings_.attack*sampleRate_);}
        else if(age-attack<decay){const auto at=age-attack;v.stage=Stage::Decay;v.envelopeFrame=std::uint64_t(at);v.envelope=at==0?1:1-(1-settings_.sustain)*at/(settings_.decay*sampleRate_);}
        else{v.stage=Stage::Sustain;v.envelopeFrame=std::uint64_t(age-attack-decay);v.envelope=settings_.sustain;}
        if(settings_.resamplingQuality && !sinc_[std::size_t(&v-voices_.data())]->reset(v.position,v.step)){v.id=0;resamplingError_.store(true);return false;}
        break;
    }
    return true;
}
void SamplerInstrument::setPitch(std::uint64_t id, double hz) {
    hz *= std::exp2(settings_.fineCents / 1200);
    if (!std::isfinite(hz) || hz <= 0 || hz >= sampleRate_ / 2) return;
    const auto step=double(sample_.sampleRate)/sampleRate_*hz/settings_.rootHz*(settings_.reverse?-1:1);
    if(!std::isfinite(step) || step==0)return;
    if(settings_.resamplingQuality && !SincVoice::supportsStep(step))return;
    for (auto &v : voices_) if (v.id == id && v.stage!=Stage::Release)v.step=step;
}
void SamplerInstrument::noteOff(std::uint64_t id) {
    for (auto &v : voices_)
        if (v.id == id && v.stage != Stage::Release) {
            if (settings_.release == 0) {
                v.id = 0;
                continue;
            }
            v.releaseStart = v.envelope;
            v.envelopeFrame = 0;
            v.stage = Stage::Release;
        }
}
void SamplerInstrument::releaseAllNotes(std::uint64_t throughId) {
    for (const auto &voice : voices_) if (voice.id && voice.id<=throughId) noteOff(voice.id);
}
void SamplerInstrument::silence() {
    voices_ = {};
}
double SamplerInstrument::envelope(Voice &v) {
    switch (v.stage) {
    case Stage::Attack:
        v.envelope = std::min(1.0, double(++v.envelopeFrame) / (settings_.attack * sampleRate_));
        if (v.envelope >= 1) {
            v.stage = Stage::Decay;
            v.envelopeFrame = 0;
        }
        break;
    case Stage::Decay:
        v.envelope =
            settings_.decay == 0
                ? settings_.sustain
                : 1 - (1 - settings_.sustain) * std::min(1.0, double(++v.envelopeFrame) /
                                                                  (settings_.decay * sampleRate_));
        if (settings_.decay == 0 || v.envelopeFrame >= settings_.decay * sampleRate_) {
            v.stage = Stage::Sustain;
            v.envelope = settings_.sustain;
        }
        break;
    case Stage::Sustain:
        v.envelope = settings_.sustain;
        break;
    case Stage::Release:
        v.envelope = v.releaseStart * std::max(0.0, 1 - double(++v.envelopeFrame) /
                                                            (settings_.release * sampleRate_));
        if (v.envelope <= 0)
            v.id = 0;
        break;
    }
    return v.envelope;
}
void SamplerInstrument::render(float *output, int frames) {
    std::fill_n(output, std::size_t(frames) * 2, 0.f);
    for (auto &v : voices_) {
        if (!v.id)
            continue;
        prefetchPosition(v.position,v.step,false);
        if(settings_.resamplingQuality){renderSinc(v,*sinc_[std::size_t(&v-voices_.data())],output,frames);continue;}
        for (int i = 0; i < frames && v.id; ++i) {
            if (v.position < first_ || v.position >= end_) {
                if (!settings_.loop) {
                    v.id = 0;
                    break;
                }
                double length = double(end_ - first_);
                auto wrapped = std::fmod(v.position - double(first_), length);
                if (wrapped < 0)
                    wrapped += length;
                v.position = double(first_) + wrapped;
            }
            auto index = std::size_t(v.position);
            auto next = index + 1 < end_ ? index + 1 : (settings_.loop ? first_ : index);
            double fraction = v.position - index;
            auto gain = envelope(v) * v.velocity;
            float a,b,c,d;
            if(!sample_.readFrame(index,a,b,v.streamHint) || !sample_.readFrame(next,c,d,v.streamHint)){resamplingError_.store(true);v.id=0;break;}
            output[2*i]+=float((a+(double(c)-a)*fraction)*gain);output[2*i+1]+=float((b+(double(d)-b)*fraction)*gain);
            v.position += v.step;
        }
    }
}
void SamplerInstrument::renderSinc(Voice &voice,SincVoice &sinc,float *output,int frames){
    std::array<float,512> converted{};
    for(int offset=0;offset<frames && voice.id;){
        int wanted=std::min(256,frames-offset);
        if(!settings_.loop){
            const auto available=voice.step>0?std::ceil((end_-voice.position)/voice.step):std::floor((voice.position-first_)/(-voice.step))+1;
            if(available<=0){voice.id=0;break;}
            wanted=int(std::min(double(wanted),available));
        }
        const auto generated=sinc.render(converted.data(),wanted,voice.step);
        if(generated<0){resamplingError_.store(true);voice.id=0;break;}
        for(int i=0;i<generated && voice.id;++i){const auto gain=envelope(voice)*voice.velocity;output[2*(offset+i)]+=float(converted[2*i]*gain);output[2*(offset+i)+1]+=float(converted[2*i+1]*gain);voice.position+=voice.step;}
        offset+=generated;
        if(settings_.loop){const auto length=double(end_-first_);voice.position=first_+std::fmod(std::fmod(voice.position-first_,length)+length,length);}
        else if(voice.position<first_ || voice.position>=end_)voice.id=0;
        if(generated<wanted)voice.id=0;
    }
}
std::size_t SamplerInstrument::logicalVoices() const {
    std::size_t count = 0;
    for (auto &v : voices_)
        if (v.id && v.stage != Stage::Release)
            ++count;
    return count;
}
} // namespace cw

namespace cw {bool SamplerInstrument::isNoteHeld(std::uint64_t id) const {return id && std::any_of(voices_.begin(),voices_.end(),[&](const auto &v){return v.id==id && v.stage!=Stage::Release;});}}
