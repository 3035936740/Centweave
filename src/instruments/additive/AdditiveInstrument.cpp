// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "instruments/additive/AdditiveInstrument.h"
#include <algorithm>
#include <cmath>
#include <numbers>
#include <stdexcept>
namespace cw {
namespace {constexpr double tau=2*std::numbers::pi;}
AdditiveInstrument::AdditiveInstrument(double rate,const AdditiveSettings &s):settings_(s),rate_(rate){
    validateAdditiveSettings(s);if(!std::isfinite(rate) || rate<8000 || rate>384000)throw std::invalid_argument("Invalid additive sample rate");
    for(std::size_t i=0;i<s.partials.size();++i){ratios_[i]=s.partials[i].ratio*std::exp2(s.partials[i].cents/1200);releaseFrames_=std::max(releaseFrames_,std::ceil(s.partials[i].release*rate_));}
}
double AdditiveInstrument::envelope(const AdditivePartial &p,std::uint64_t age) const noexcept {
    const auto t=double(age)/rate_;
    if(p.attack>0 && t<p.attack)return t/p.attack;
    if(p.decay>0 && t<p.attack+p.decay)return 1-(1-p.sustain)*(t-p.attack)/p.decay;
    return p.sustain;
}
void AdditiveInstrument::tune(Voice &v,double hz) noexcept {
    v.hz=hz;
    for(std::size_t i=0;i<settings_.partials.size();++i){auto &o=v.oscillators[i];const auto frequency=hz*ratios_[i];o.audible=frequency>0 && frequency<rate_*.5;
        const auto angle=tau*std::remainder(frequency/rate_,1.);o.stepSine=std::sin(angle);o.stepCosine=std::cos(angle);}
}
bool AdditiveInstrument::noteOn(std::uint64_t id,double hz,double velocity){return seekNoteWithHistory(id,hz,velocity,{});}
bool AdditiveInstrument::seekNoteWithHistory(std::uint64_t id,double hz,double velocity,const NotePlaybackHistory &history){
    if(!id || !std::isfinite(hz) || hz<=0 || hz>=rate_*.5 || !std::isfinite(velocity) || velocity<0 || velocity>1 || !std::isfinite(history.seconds) || history.seconds<0 || history.seconds>86400 || !std::isfinite(history.frequencySeconds) || history.frequencySeconds<0 || history.frequencySeconds>1e15 || history.sampleOffsetSeconds!=0)return false;
    auto selected=std::find_if(voices_.begin(),voices_.end(),[&](const auto &v){return v.id==id;});
    if(selected==voices_.end())selected=std::find_if(voices_.begin(),voices_.end(),[](const auto &v){return !v.id;});
    if(selected==voices_.end())selected=std::min_element(voices_.begin(),voices_.end(),[](const auto &a,const auto &b){return a.released!=b.released?a.released:a.order<b.order;});
    *selected={};auto &v=*selected;v.id=id;v.velocity=velocity;v.age=std::uint64_t(std::llround(history.seconds*rate_));v.order=++order_;tune(v,hz);
    for(std::size_t i=0;i<settings_.partials.size();++i){const auto phase=std::remainder(history.frequencySeconds*ratios_[i]+settings_.partials[i].phase,1.);v.oscillators[i].sine=std::sin(tau*phase);v.oscillators[i].cosine=std::cos(tau*phase);}
    return true;
}
void AdditiveInstrument::noteOff(std::uint64_t id){for(auto &v:voices_)if(v.id==id && !v.released){v.released=true;v.releasedAt=v.age;for(std::size_t i=0;i<settings_.partials.size();++i)v.oscillators[i].releaseGain=envelope(settings_.partials[i],v.age);}}
void AdditiveInstrument::releaseAllNotes(std::uint64_t through){for(auto &v:voices_)if(v.id && v.id<=through)noteOff(v.id);}
void AdditiveInstrument::silence(){for(auto &v:voices_)v.id=0;}
void AdditiveInstrument::setPitch(std::uint64_t id,double hz){if(!std::isfinite(hz) || hz<=0 || hz>=rate_*.5)return;for(auto &v:voices_)if(v.id==id)tune(v,hz);}
bool AdditiveInstrument::isNoteHeld(std::uint64_t id) const{for(const auto &v:voices_)if(v.id==id)return !v.released;return false;}
std::size_t AdditiveInstrument::logicalVoices() const{return std::count_if(voices_.begin(),voices_.end(),[](const auto &v){return v.id!=0;});}
std::optional<std::uint32_t> AdditiveInstrument::tailFrames() const{double release=0;for(const auto &p:settings_.partials)release=std::max(release,p.release);return std::uint32_t(std::ceil(release*rate_));}
void AdditiveInstrument::render(float *out,int frames){
    if(frames<=0)return;std::fill_n(out,std::size_t(frames)*2,0.f);
    // Keep oscillator state in registers across a linear envelope segment.
    // The bounded double scratch retains summation precision without heap work.
    std::array<double,256> scratch;
    for(int first=0;first<frames;first+=256){const auto chunk=std::min(256,frames-first);
        for(auto &v:voices_)if(v.id){auto count=chunk;
            if(v.released){const auto remaining=releaseFrames_-double(v.age-v.releasedAt);if(remaining<=0){v.id=0;continue;}count=std::min(count,int(std::min(remaining,256.)));}
            std::fill_n(scratch.data(),count,0.);
            for(std::size_t i=0;i<settings_.partials.size();++i){const auto &p=settings_.partials[i];auto &o=v.oscillators[i];double sine=o.sine,cosine=o.cosine;
                for(int offset=0;offset<count;){const auto age=v.age+offset;auto length=count-offset;double gain=0,slope=0;
                    const auto boundary=[&](double remaining){if(remaining>0)length=std::min(length,int(std::min(double(length),std::ceil(remaining))));};
                    if(v.released){const auto release=p.release*rate_,elapsed=double(age-v.releasedAt);if(release>elapsed){gain=o.releaseGain*(1-elapsed/release);slope=-o.releaseGain/release;boundary(release-elapsed);}}
                    else{const auto attack=p.attack*rate_,decay=p.decay*rate_;if(double(age)<attack){gain=double(age)/attack;slope=1/attack;boundary(attack-double(age));}else if(double(age)<attack+decay){gain=1-(1-p.sustain)*(double(age)-attack)/decay;slope=-(1-p.sustain)/decay;boundary(attack+decay-double(age));}else gain=p.sustain;}
                    length=std::min(length,int(1024-(age&1023)));
                    if(o.audible){const auto level=p.amplitude*gain,step=p.amplitude*slope;
                        for(int n=0;n<length;++n){scratch[offset+n]+=sine*(level+step*n);const auto next=sine*o.stepCosine+cosine*o.stepSine;cosine=cosine*o.stepCosine-sine*o.stepSine;sine=next;}
                    }else for(int n=0;n<length;++n){const auto next=sine*o.stepCosine+cosine*o.stepSine;cosine=cosine*o.stepCosine-sine*o.stepSine;sine=next;}
                    offset+=length;if(((v.age+offset)&1023)==0){const auto norm=std::hypot(sine,cosine);if(norm>0){sine/=norm;cosine/=norm;}}
                }
                o.sine=sine;o.cosine=cosine;
            }
            const double gain = settings_.gain * v.velocity * v.noteVolume;
            const double leftGain = gain * (1. - std::max(0., v.notePan));
            const double rightGain = gain * (1. + std::min(0., v.notePan));
            for(int n=0;n<count;++n) {
                out[(first+n)*2] += float(scratch[n] * leftGain);
                out[(first+n)*2+1] += float(scratch[n] * rightGain);
            }
            v.age+=count;if(v.released && double(v.age-v.releasedAt)>=releaseFrames_)v.id=0;
        }
    }
}
}
