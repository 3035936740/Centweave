// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "instruments/drumpads/DrumPadInstrument.h"
#include "instruments/sampler/SampleAsset.h"
#include "core/Model.h"
#include "core/Paths.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <map>
#include <stdexcept>

namespace cw {
std::size_t drumSampleFrames(const std::filesystem::path &path) {
    const auto info=SampleAsset::inspect(path);
    if(info.sampleRate<=0 || !info.frames || info.frames>std::uint64_t(info.sampleRate)*30 || info.frames>6000000)
        throw std::invalid_argument("Drum samples must be at most 30 seconds long.");
    return std::size_t(info.frames);
}
namespace {
class DrumPadInstrument final : public IInstrument {
    struct Voice {
        std::uint64_t id=0, order=0;
        const SampleAsset *sample=nullptr;
        const DrumPad *pad=nullptr;
        double position=0, step=0, time=0, velocity=1, volume=1, pan=0;
        bool held=false;
        int fade=0;
        double level=0, slope=0;
    };
    DrumKit kit_;
    std::map<std::filesystem::path,SampleAsset> samples_;
    std::array<std::array<const SampleAsset *,4>,DrumKit::padCount> layers_{};
    std::array<Voice,128> voices_{};
    std::array<int,128> keys_{};
    std::array<double,DrumKit::padCount> rates_{};
    double rate_;
    bool solo_=false;
    std::uint64_t order_=0;
    std::uint32_t tail_=0;

    static double envelope(const Voice &v) noexcept {
        const auto &p=*v.pad;
        if(v.time<p.attack)return v.time/p.attack;
        if(v.time<p.attack+p.decay)return 1.-(v.time-p.attack)*(1.-p.sustain)/p.decay;
        return p.sustain;
    }
    void release(Voice &v,bool choke=false) noexcept {
        if(!choke && !v.held)return;
        v.held=false;
        if(!choke && v.pad->oneShot)return;
        const int frames=int(std::ceil((choke?.003:v.pad->release)*rate_));
        if(!frames){v.id=0;return;}
        if(v.fade && v.fade<=frames)return;
        if(!v.fade)v.level=envelope(v);
        v.fade=frames;
        v.slope=v.level/frames;
    }
public:
    DrumPadInstrument(const DrumKit &kit,const std::filesystem::path &base,double rate,bool offline)
        :kit_(kit),rate_(rate) {
        validateDrumKit(kit_);
        if(!std::isfinite(rate_) || rate_<=0 || rate_>768000)throw std::invalid_argument("Invalid drum sample rate");
        keys_.fill(-1);
        std::size_t remaining=24*1024*1024;
        for(int i=0;i<DrumKit::padCount;++i){
            const auto &pad=kit_.pads[i];
            keys_[pad.key]=i;
            solo_|=pad.solo;
            rates_[i]=std::exp2(pad.cents/1200.)/rate_;
            for(int l=0;l<4;++l){
                if(pad.layers[l].asset.empty())continue;
                const auto path=(base/pathFromUtf8(pad.layers[l].asset)).lexically_normal();
                auto [it,fresh]=samples_.try_emplace(path);
                if(fresh){
                    const auto frames=drumSampleFrames(path);
                    if(frames>remaining)throw std::invalid_argument("Drum kit exceeds the sample memory limit.");
                    it->second=SampleAsset::loadForPlayback(path,offline,SampleLoadMode::Memory);
                    if(it->second.frames()!=frames)throw std::runtime_error("Drum sample changed during loading.");
                    remaining-=frames;
                }
                const auto &sound=it->second;
                layers_[i][l]=&sound;
                const double length=double(sound.frames())/(rates_[i]*sound.sampleRate);
                const double tail=pad.oneShot?length:std::min(length,pad.release*rate_);
                tail_=std::max(tail_,std::uint32_t(std::min(double(UINT32_MAX),std::ceil(tail))));
            }
        }
    }
    bool noteOn(std::uint64_t id,double hz,double velocity) override {return seekNote(id,hz,velocity,0);}
    bool seekNote(std::uint64_t id,double hz,double velocity,double seconds) override {
        if(!id || !std::isfinite(hz) || hz<=0 || !std::isfinite(velocity) || velocity<=0 || velocity>1 ||
           !std::isfinite(seconds) || seconds<0)return false;
        const auto key=std::round(69.+12.*std::log2(hz/440.));
        if(!(key>=0 && key<128))return true;
        const int i=keys_[int(key)];
        if(i<0)return true;
        const auto &pad=kit_.pads[i];
        if(pad.muted || (solo_ && !pad.solo))return true;
        const auto l=pad.layerFor(std::max(1,int(std::round(127*velocity))));
        if(l<0)return true;
        const auto *sample=layers_[i][l];
        const double step=rates_[i]*sample->sampleRate;
        const double start=seconds*rate_*step;
        if(start>=sample->frames())return true;
        Voice *slot=nullptr, *oldest=&voices_[0];
        for(auto &v:voices_){
            if(v.id==id)v.id=0;
            if(v.id && pad.choke && pad.choke==v.pad->choke)release(v,true);
            if(!v.id && !slot)slot=&v;
            if(v.order<oldest->order)oldest=&v;
        }
        if(!slot)slot=oldest;
        *slot={id,++order_,sample,&pad,start,step,seconds,velocity,1,0,true};
        return true;
    }
    bool isNoteHeld(std::uint64_t id) const override {
        for(const auto &v:voices_)if(v.id && v.id==id)return v.held;
        return false;
    }
    void noteOff(std::uint64_t id) override {for(auto &v:voices_)if(v.id && v.id==id)release(v);}
    void releaseAllNotes(std::uint64_t throughId) override {for(auto &v:voices_)if(v.id && v.id<=throughId)release(v);}
    void silence() override {for(auto &v:voices_)v.id=0;}
    void setNoteVolume(std::uint64_t id,double value) override {for(auto &v:voices_)if(v.id==id)v.volume=value;}
    bool supportsNotePan() const override {return true;}
    void setNotePan(std::uint64_t id,double value) override {for(auto &v:voices_)if(v.id==id)v.pan=value;}
    std::optional<std::uint32_t> tailFrames() const override {return tail_;}
    std::size_t logicalVoices() const override {
        return std::count_if(voices_.begin(),voices_.end(),[](const Voice &v){return v.id!=0;});
    }
    void render(float *out,int frames) override {
        if(frames<=0)return;
        std::fill_n(out,std::size_t(frames)*2,0.f);
        const double tick=1./rate_;
        for(auto &v:voices_)if(v.id){
            const auto size=v.sample->frames();
            const float *data=v.sample->stereo.data();
            const double pan=std::clamp(v.pad->pan+v.pan,-1.,1.);
            // The note bus boosts synthesized voices. One-shots are already
            // mastered samples, so unity pad gain must keep the WAV level.
            const double amp=v.pad->gain*v.velocity*v.volume/Note::velocityPlaybackGain;
            const double left=amp*std::min(1.,1.-pan),right=amp*std::min(1.,1.+pan);
            for(int frame=0;frame<frames;++frame){
                const auto index=std::size_t(v.position);
                const auto next=std::min(index+1,size-1);
                const double f=v.position-double(index);
                const double level=v.fade?v.level:envelope(v);
                out[frame*2]+=float((data[index*2]*(1.-f)+data[next*2]*f)*level*left);
                out[frame*2+1]+=float((data[index*2+1]*(1.-f)+data[next*2+1]*f)*level*right);
                v.position+=v.step;
                v.time+=tick;
                if(v.fade)v.level-=v.slope;
                if(v.position>=size || (v.fade && --v.fade==0)){v.id=0;break;}
            }
        }
    }
};
}
std::unique_ptr<IInstrument> makeDrumPadInstrument(const DrumKit &kit,const std::filesystem::path &base,double rate,bool offline) {
    return std::make_unique<DrumPadInstrument>(kit,base,rate,offline);
}
}
