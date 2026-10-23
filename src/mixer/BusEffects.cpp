// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#define _USE_MATH_DEFINES
#include "mixer/BusEffects.h"
#include "mixer/LatencyDelay.h"
#include <signalsmith-basics/reverb.h>
#include <signalsmith-basics/limiter.h>
#include <algorithm>
#include <numbers>
namespace cw {
struct BusEffects::Spatial {
    std::unique_ptr<signalsmith::basics::ReverbFloat> reverb;
    std::unique_ptr<signalsmith::basics::LimiterFloat> limiter;
    LatencyDelay preDelay,limiterMeterDelay;
    std::array<std::array<float,256>,2> input{},output{};
    std::array<float,512> dry{};
    explicit Spatial(double rate,const MixerStrip &m){
        if(m.reverbEnabled){reverb=std::make_unique<signalsmith::basics::ReverbFloat>(200);preDelay.prepare(std::uint32_t(std::ceil(m.reverbPreDelayMs*.001*rate)));}
        if(m.limiterEnabled)limiter=std::make_unique<signalsmith::basics::LimiterFloat>(100);
        update(rate,m);
        if(reverb){if(!reverb->configure(rate,256,2))throw std::runtime_error("Cannot configure reverb");reverb->reset();}
        if(limiter){if(!limiter->configure(rate,256,2))throw std::runtime_error("Cannot configure limiter");limiter->reset();limiterMeterDelay.prepare(std::uint32_t(limiter->latencySamples()));}
    }
    void update(double rate,const MixerStrip &m){
        if(reverb){reverb->dry=0;reverb->wet=1;reverb->roomMs=m.reverbRoomMs;reverb->rt20=m.reverbRt60/3;reverb->early=m.reverbEarly;reverb->detune=m.reverbDetune;reverb->lowCutHz=m.reverbLowCutHz;reverb->highCutHz=std::min(m.reverbHighCutHz,rate*.45);reverb->highDampRate=m.reverbDamping;}
        if(limiter){limiter->inputGain=std::pow(10.,m.limiterDriveDb/20);limiter->outputLimit=std::pow(10.,m.limiterCeilingDb/20);limiter->attackMs=m.limiterLookaheadMs;limiter->holdMs=0;limiter->releaseMs=m.limiterReleaseMs;limiter->linkChannels=1;limiter->smoothingStages=1;}
    }
};
BusEffects::BusEffects()=default;
BusEffects::~BusEffects()=default;
void BusEffects::prepare(double sr,const MixerStrip &initial) {
    sampleRate_ = sr;
    delayBuffer_.assign(std::size_t(std::ceil(sr * 2) + 1) * 2, 0);
    delayWrite_ = 0;
    envelope_ = 0;
    clearEqAutomation();
    for (auto &b : bands_) {
        b.z1 = {};
        b.z2 = {};
        b.oldFrequency = -1;
        b.smoothingLeft = 0;
    }
    copyBuiltinEffects(initial,lastSettings_);
    spatial_=(initial.reverbEnabled || initial.limiterEnabled)?std::make_unique<Spatial>(sr,initial):nullptr;
    update(initial);limiterReduction_=0;
}
void BusEffects::reset(){
    std::fill(delayBuffer_.begin(),delayBuffer_.end(),0);delayWrite_=0;envelope_=0;reduction_=0;limiterReduction_=0;clearEqAutomation();
    for(auto &band:bands_){band.z1={};band.z2={};band.oldFrequency=-1;band.smoothingLeft=0;}
    // Upstream reverb reset omits delay4; fresh construction also resets fade/LFO history.
    spatial_=(lastSettings_.reverbEnabled || lastSettings_.limiterEnabled)?std::make_unique<Spatial>(sampleRate_,lastSettings_):nullptr;
}
std::uint32_t BusEffects::latencyFrames() const {return spatial_ && spatial_->limiter?std::uint32_t(spatial_->limiter->latencySamples()):0;}
void BusEffects::update(const MixerStrip &m) {
    copyBuiltinEffects(m,lastSettings_);
    reverbEnabled_=m.reverbEnabled;reverbMix_=m.reverbMix;limiterEnabled_=m.limiterEnabled;
    if(spatial_)spatial_->update(sampleRate_,m);
    delayEnabled_ = m.delayEnabled;
    delayMs_ = m.delayMs;
    delayFeedback_ = m.delayFeedback;
    delayMix_ = m.delayMix;
    eq_ = m.eqEnabled;
    comp_ = m.compressorEnabled;
    threshold_ = m.thresholdDb;
    ratio_ = m.ratio;
    attack_ = m.attackMs;
    release_ = m.releaseMs;
    sidechain_ = m.sidechain;
    for (int i = 0; i < 3; ++i) {
        bands_[i].frequency = m.eq[i].hz;
        bands_[i].gain = m.eq[i].gainDb;
        bands_[i].q = m.eq[i].q;
    }
}
void BusEffects::reverb(float *data,int frames){
    if(!spatial_ || !spatial_->reverb || !reverbEnabled_.load(std::memory_order_relaxed))return;
    auto &s=*spatial_;const auto mix=reverbMix_.load(std::memory_order_relaxed);
    for(int at=0;at<frames;at+=256){const auto count=std::min(256,frames-at);std::copy_n(data+at*2,count*2,s.dry.data());s.preDelay.process(s.dry.data(),count);
        for(int i=0;i<count;++i)for(int ch=0;ch<2;++ch)s.input[ch][i]=s.dry[2*i+ch];
        const float *input[]{s.input[0].data(),s.input[1].data()};float *output[]{s.output[0].data(),s.output[1].data()};s.reverb->process(input,output,count);
        for(int i=0;i<count;++i)for(int ch=0;ch<2;++ch)data[2*(at+i)+ch]=float(data[2*(at+i)+ch]*(1-mix)+s.output[ch][i]*mix);
    }
}
void BusEffects::limit(float *data,int frames){
    if(!spatial_ || !spatial_->limiter || !limiterEnabled_.load(std::memory_order_relaxed)){limiterReduction_=0;return;}
    auto &s=*spatial_;const auto ceiling=float(double(s.limiter->outputLimit));const auto drive=double(s.limiter->inputGain);double reduction=0;
    for(int at=0;at<frames;at+=256){const auto count=std::min(256,frames-at);
        for(int i=0;i<count;++i)for(int ch=0;ch<2;++ch){s.input[ch][i]=data[2*(at+i)+ch];s.dry[2*i+ch]=float(s.input[ch][i]*drive);}
        s.limiterMeterDelay.process(s.dry.data(),count);
        const float *input[]{s.input[0].data(),s.input[1].data()};float *output[]{s.output[0].data(),s.output[1].data()};s.limiter->process(input,output,count);
        for(int i=0;i<count;++i){
            const auto peak=std::max(std::abs(s.output[0][i]),std::abs(s.output[1][i]));
            const auto safety=peak>ceiling?double(ceiling)/peak:1.;
            for(int ch=0;ch<2;++ch){const auto value=float(s.output[ch][i]*safety);data[2*(at+i)+ch]=value;const auto reference=std::abs(s.dry[2*i+ch]);if(reference>1e-6)reduction=std::max(reduction,-20*std::log10(double(std::max(1e-9f,std::abs(value)))/reference));}
        }
    }limiterReduction_=float(std::max(0.,reduction));
}
bool BusEffects::setEqManualParameter(std::size_t band,EqParameter parameter,double value) noexcept {
    if(band>=bands_.size() || !validEqAutomationValue(parameter,value))return false;
    auto &target=bands_[band];
    switch(parameter){
    case EqParameter::Frequency:target.frequency.store(value,std::memory_order_relaxed);break;
    case EqParameter::GainDb:target.gain.store(value,std::memory_order_relaxed);break;
    case EqParameter::Q:target.q.store(value,std::memory_order_relaxed);break;
    }
    return true;
}
bool BusEffects::setEqAutomation(std::size_t band,EqParameter parameter,double value) noexcept {
    if(band>=bands_.size() || !validEqAutomationValue(parameter,value))return false;
    auto &target=bands_[band];
    const auto index=std::size_t(parameter);target.automation[index]=value;target.automationMask|=1u<<index;
    return true;
}
void BusEffects::delay(float *data, int frames) {
    if (delayBuffer_.empty())
        return;
    auto size = delayBuffer_.size() / 2;
    auto offset = std::clamp<std::size_t>(
        std::size_t(std::llround(delayMs_.load(std::memory_order_relaxed) * sampleRate_ / 1000)), 1,
        size - 1);
    bool enabled = delayEnabled_.load(std::memory_order_relaxed);
    double feedback = enabled ? delayFeedback_.load(std::memory_order_relaxed) : 0,
           mix = enabled ? delayMix_.load(std::memory_order_relaxed) : 0;
    for (int i = 0; i < frames; ++i) {
        auto read = (delayWrite_ + size - offset) % size;
        for (int ch = 0; ch < 2; ++ch) {
            float input = data[2 * i + ch], echo = delayBuffer_[2 * read + ch];
            delayBuffer_[2 * delayWrite_ + ch] = float(input + echo * feedback);
            data[2 * i + ch] = float(input * (1 - mix) + echo * mix);
        }
        delayWrite_ = (delayWrite_ + 1) % size;
    }
}
void BusEffects::eq(float *data, int frames) {
    if (!eq_.load(std::memory_order_relaxed)) {
        for (auto &b : bands_) {
            b.z1 = {};
            b.z2 = {};
            b.oldFrequency = -1;
            b.smoothingLeft = 0;
        }
        return;
    }
    for (auto &b : bands_) {
        double f = b.automationMask&1?b.automation[0]:b.frequency.load(std::memory_order_relaxed),
               g = b.automationMask&2?b.automation[1]:b.gain.load(std::memory_order_relaxed), q = b.automationMask&4?b.automation[2]:b.q.load(std::memory_order_relaxed);
        if (f != b.oldFrequency || g != b.oldGain || q != b.oldQ) {
            double a = std::pow(10., g / 40),
                   w = 2 * std::numbers::pi * std::min(f, sampleRate_ * .45) / sampleRate_,
                   alpha = std::sin(w) / (2 * q), c = std::cos(w), a0 = 1 + alpha / a;
            b.target = {(1 + alpha * a) / a0, -2 * c / a0,
                        (1 - alpha * a) / a0, -2 * c / a0, (1 - alpha / a) / a0};
            if (b.oldFrequency < 0) {
                b.b0=b.target[0];b.b1=b.target[1];b.b2=b.target[2];
                b.a1=b.target[3];b.a2=b.target[4];b.smoothingLeft=0;
            } else {
                // Five milliseconds, advanced per sample rather than per device block.
                b.smoothingLeft=std::max(1,int(std::llround(sampleRate_*.005)));
                const std::array<double,5> current{b.b0,b.b1,b.b2,b.a1,b.a2};
                for(std::size_t k=0;k<5;++k)b.step[k]=(b.target[k]-current[k])/b.smoothingLeft;
            }
            b.oldFrequency = f;
            b.oldGain = g;
            b.oldQ = q;
        }
        for (int i = 0; i < frames; ++i) {
            if (b.smoothingLeft > 0) {
                b.b0+=b.step[0];b.b1+=b.step[1];b.b2+=b.step[2];b.a1+=b.step[3];b.a2+=b.step[4];
                if (--b.smoothingLeft == 0) {
                    b.b0=b.target[0];b.b1=b.target[1];b.b2=b.target[2];b.a1=b.target[3];b.a2=b.target[4];
                }
            }
            for (int ch = 0; ch < 2; ++ch) {
                double input = data[2 * i + ch], out = b.b0 * input + b.z1[ch];
                b.z1[ch] = b.b1 * input - b.a1 * out + b.z2[ch];
                b.z2[ch] = b.b2 * input - b.a2 * out;
                data[2 * i + ch] = float(out);
            }
        }
    }
}
void BusEffects::processCompression(float *data, int frames, const float *detector) {
    if (!comp_.load(std::memory_order_relaxed)) {
        envelope_ = 0;
        reduction_ = 0;
        return;
    }
    double threshold = threshold_.load(std::memory_order_relaxed),
           ratio = ratio_.load(std::memory_order_relaxed);
    double attack = std::exp(-1 / (sampleRate_ * attack_.load(std::memory_order_relaxed) * .001));
    double release = std::exp(-1 / (sampleRate_ * release_.load(std::memory_order_relaxed) * .001));
    double reduction = 0;
    for (int i = 0; i < frames; ++i) {
        double peak =
            detector ? detector[i] : std::max(std::abs(data[2 * i]), std::abs(data[2 * i + 1]));
        double coefficient = peak > envelope_ ? attack : release;
        envelope_ = coefficient * envelope_ + (1 - coefficient) * peak;
        double db = 20 * std::log10(std::max(envelope_, 1e-9));
        reduction = std::max(0., db - threshold) * (1 - 1 / ratio);
        float gain = float(std::pow(10., -reduction / 20));
        data[2 * i] *= gain;
        data[2 * i + 1] *= gain;
    }
    reduction_ = float(reduction);
}
} // namespace cw
