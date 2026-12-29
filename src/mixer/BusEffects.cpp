// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#define _USE_MATH_DEFINES
#include "mixer/BusEffects.h"
#include "mixer/LatencyDelay.h"
#include <signalsmith-basics/reverb.h>
#include <signalsmith-basics/limiter.h>
#include <algorithm>
#include <limits>
#include <numbers>
namespace cw {
using P = BuiltinEffectParameter;
static bool prepareLimiter(const MixerStrip &m,std::uint32_t automation) {
    return m.limiterEnabled || (automation & (builtinEffectBit(P::LimiterEnabled) | builtinEffectBit(P::Lookahead)));
}
static double limiterBudget(const MixerStrip &m,std::uint32_t automation,double retainedMs=0) {
    if(automation & builtinEffectBit(P::Lookahead))return builtinEffectControl(P::Lookahead).maximum;
    return retainedMs>0 ? retainedMs : m.limiterLookaheadMs;
}
std::uint32_t BusEffects::plannedLatency(double rate,const MixerStrip &m,std::uint32_t automation) {
    return prepareLimiter(m,automation) ? std::uint32_t(std::ceil(limiterBudget(m,automation)*.001*rate)) : 0;
}
struct BusEffects::Spatial {
    // The detector advances within a fixed output delay. The same envelope
    // as the static limiter follows the variable lookahead without retiming PCM.
    struct VariableLimiter {
        signalsmith::basics::LimiterFloat::ChannelEnvelope envelope;
        // Both taps need the drive at input time. Keep it separate from PCM
        // to preserve the original multiplication order for constant drive.
        struct Frame {
            std::array<float, 2> samples{};
            float drive = 1;
            float maxGain(float ceiling) const {
                const float peak = drive * std::max(std::abs(samples[0]), std::abs(samples[1]));
                return ceiling / std::max(ceiling, peak);
            }
        };
        std::vector<Frame> history;
        std::size_t write = 0;
        std::array<float, 512> pcm{};
        VariableLimiter(std::size_t delay) : history(delay + 1) {
            envelope.configure(int(delay + 1));
            envelope.reset();
            envelope.smoother2.set(1);
        }
        void process(const float *const *input, int count, std::size_t lookahead,
                     float drive, float ceiling, double releaseSamples) {
            const auto oldLookahead = std::size_t(envelope.peakHold.size());
            if (lookahead < oldLookahead) envelope.peakHold.set(int(lookahead));
            envelope.smoother1.set(int(lookahead) + 1);
            constexpr double ln2 = .6931471805599453;
            envelope.releaseSlew = float(ln2 / (releaseSamples + ln2));
            const auto size = history.size();
            // The detector leads the fixed output tap by at most size - 1.
            // At maximum lookahead it reads the sample we just wrote.
            auto detector = write + 1 + std::min(oldLookahead, lookahead);
            if (detector >= size) detector -= size;
            // Grow at the detector end in time order. Only the peak window
            // advances over skipped frames, not release or attack smoothing.
            for (auto ahead = oldLookahead; ahead < lookahead; ++ahead) {
                envelope.peakHold.push(-history[detector].maxGain(ceiling));
                if (++detector == size) detector = 0;
            }
            for(int i = 0; i < count; ++i) {
                history[write] = {{input[0][i], input[1][i]}, drive};
                if (++write == size) write = 0;
                const auto &future = history[detector];
                const auto &output = history[write];
                const float gain = output.drive * envelope(future.maxGain(ceiling));
                for(unsigned ch = 0; ch < 2; ++ch)pcm[2 * i + ch] = output.samples[ch] * gain;
                if (++detector == size) detector = 0;
            }
        }
    };
    std::unique_ptr<signalsmith::basics::ReverbFloat> reverb;
    struct LimiterChain {
        signalsmith::basics::LimiterFloat dsp{100};
        LatencyDelay padding;
        const double lookahead;
        unsigned warmRemaining=0;
        std::array<std::array<float,256>,2> output{};
        std::array<float,512> pcm{};
        LimiterChain(double rate,const MixerStrip &m,std::uint32_t budget):lookahead(m.limiterLookaheadMs){
            dsp.inputGain=std::pow(10.,m.limiterDriveDb/20);dsp.outputLimit=std::pow(10.,m.limiterCeilingDb/20);
            dsp.attackMs=lookahead;dsp.holdMs=0;dsp.releaseMs=m.limiterReleaseMs;dsp.linkChannels=1;dsp.smoothingStages=1;
            if(!dsp.configure(rate,256,2))throw std::runtime_error("Cannot configure limiter");dsp.reset();
            const auto latency=std::uint32_t(dsp.latencySamples());if(latency>budget)throw std::runtime_error("Limiter lookahead exceeds prepared latency budget");
            padding.prepare(budget-latency);
            warmRemaining=std::max(budget+256,std::uint32_t(std::ceil(rate*std::max(.02,m.limiterReleaseMs*.004))));
        }
        void process(const float *const *input,int count){
            float *out[]{output[0].data(),output[1].data()};dsp.process(input,out,count);
            for(int i=0;i<count;++i)for(unsigned side=0;side<2;++side)pcm[2*i+side]=output[side][i];padding.process(pcm.data(),count);
        }
    };
    std::unique_ptr<LimiterChain> limiter;
    std::unique_ptr<VariableLimiter> variableLimiter;
    std::atomic<LimiterChain *> pendingLimiter{nullptr};
    std::array<std::atomic<LimiterChain *>,4> retiredLimiters{};
    LimiterChain *warmingLimiter=nullptr;unsigned limiterFade=0;
    std::atomic<double> activeLookahead{0};
    ~Spatial(){delete pendingLimiter.exchange(nullptr);delete warmingLimiter;for(auto &slot:retiredLimiters)delete slot.exchange(nullptr);}
    void reclaimLimiters(){for(auto &slot:retiredLimiters)delete slot.exchange(nullptr,std::memory_order_acq_rel);}
    std::unique_ptr<LimiterChain> prepareLookahead(double rate,const MixerStrip &m){
        reclaimLimiters();
        if(!configuredLatency || !std::isfinite(m.limiterLookaheadMs) || m.limiterLookaheadMs<1 || m.limiterLookaheadMs>20 || std::ceil(m.limiterLookaheadMs*.001*rate)>configuredLatency)return {};
        return std::make_unique<LimiterChain>(rate,m,configuredLatency);
    }
    void publishLookahead(std::unique_ptr<LimiterChain> candidate) noexcept {
        // One GUI producer. Publish only after every allocation/configuration
        // succeeded; failure must not replace an earlier pending candidate.
        delete pendingLimiter.exchange(candidate.release(),std::memory_order_acq_rel);
    }
    void beginLimiterUpdate(){
        if(warmingLimiter)return;
        bool room=false;for(auto &slot:retiredLimiters)room|=slot.load(std::memory_order_acquire)==nullptr;
        if(!room)return;
        if(auto *candidate=pendingLimiter.exchange(nullptr,std::memory_order_acq_rel)){
            warmingLimiter=candidate;limiterFade=64;limiterNeedsSettings=true;
        }
    }
    void finishLimiterUpdate(){
        if(!warmingLimiter || warmingLimiter->warmRemaining || limiterFade)return;
        auto *old=limiter.release();
        for(auto &slot:retiredLimiters){LimiterChain *empty=nullptr;if(slot.compare_exchange_strong(empty,old,std::memory_order_release)){
            limiter.reset(warmingLimiter);warmingLimiter=nullptr;activeLookahead.store(limiter->lookahead,std::memory_order_release);return;}}
        limiter.reset(old); // Backpressure: keep both live chains, retry later.
    };

    LatencyDelay preDelay,limiterMeterDelay,limiterBypassDelay;
    static_assert(std::atomic<double>::is_always_lock_free);
    static constexpr auto spatialControlCount = std::size_t(P::CompressorEnabled);
    using SpatialValues = std::array<double, spatialControlCount>;
    std::array<std::atomic<double>, spatialControlCount> desired{};
    SpatialValues manual{}, effective{};
    double drive = 1, ceiling = 1;
    double value(P parameter) const noexcept {return effective[std::size_t(parameter)];}
    std::atomic<std::uint64_t> revision{0};
    std::uint64_t appliedRevision=UINT64_MAX; // Audio owner only.
    const double configuredLookaheadMs;
    std::uint32_t configuredLatency=0; // Immutable between stopped preparations.
    std::array<std::array<float,256>,2> input{},output{};
    std::array<float,512> dry{};
    double wet=0,wetTarget=0,wetStep=0;unsigned wetFade=0;
    bool reverbStarted=false;
    double limiterWet=1,limiterWetTarget=1,limiterWetStep=0;unsigned limiterWetFade=0;
    std::array<float,512> bypass{};
    explicit Spatial(double rate, const MixerStrip &m, std::uint32_t automation,
                     bool keepLimiter = false, double budgetMs = 0)
        : configuredLookaheadMs(limiterBudget(m,automation,budgetMs)) {
        limiterWet = limiterWetTarget = m.limiterEnabled ? 1 : 0;
        if(m.reverbEnabled || (automation & builtinEffectBit(P::ReverbEnabled))) {
            reverb = std::make_unique<signalsmith::basics::ReverbFloat>(200);
            preDelay.prepare(std::uint32_t(std::ceil(m.reverbPreDelayMs * .001 * rate)),
                             std::uint32_t(std::min(480000., std::ceil(.5 * rate))));
        }
        if(keepLimiter || prepareLimiter(m,automation)) {
            configuredLatency = std::uint32_t(std::ceil(configuredLookaheadMs * .001 * rate));
            if(automation & builtinEffectBit(P::Lookahead))variableLimiter = std::make_unique<VariableLimiter>(configuredLatency);
            else {
                limiter = std::make_unique<LimiterChain>(rate, m, configuredLatency);
                limiter->warmRemaining = 0;
            }
            activeLookahead.store(m.limiterLookaheadMs);
        }
        publish(m);
        applyDesired(rate, 0, {});
        if(reverb) {
            if(!reverb->configure(rate, 256, 2))throw std::runtime_error("Cannot configure reverb");
            reverb->reset();
        }
        if(configuredLatency) {
            limiterMeterDelay.prepare(configuredLatency);
            limiterBypassDelay.prepare(configuredLatency);
        }
    }
    void publish(const MixerStrip &m) {
        // The control thread publishes complete manual snapshots. Automation
        // overrides are written only by the audio owner.
        revision.fetch_add(1);
        for(std::size_t i = 0; i < desired.size(); ++i)desired[i].store(builtinEffectControls[i].value(m));
        revision.fetch_add(1);
    }
    void applyDesired(double rate, std::uint32_t mask, const BuiltinEffectValues &values) {
        for(unsigned attempt = 0; attempt < 2; ++attempt) {
            const auto before = revision.load();
            if(before == appliedRevision)break;
            if(before & 1)continue;
            SpatialValues next{};
            for(std::size_t i = 0; i < next.size(); ++i)next[i] = desired[i].load();
            if(revision.load() != before)continue;
            manual = next;
            appliedRevision = before;
            break;
        }
        auto next = manual;
        for(std::size_t i = 0; i < next.size(); ++i)
            if(mask & (std::uint32_t{1} << i))next[i] = values[i];
        if(next == effective && !limiterNeedsSettings)return;
        effective = next;
        if(reverb) {
            reverb->dry = 0;
            reverb->wet = 1;
            reverb->roomMs = value(P::Room);
            reverb->rt20 = value(P::Decay) / 3;
            reverb->early = value(P::Reflections);
            reverb->detune = value(P::Modulation);
            reverb->lowCutHz = value(P::LowCut);
            reverb->highCutHz = std::min(value(P::HighCut), rate * .45);
            reverb->highDampRate = value(P::Damping);
        }
        drive = std::pow(10., value(P::Drive) / 20);
        ceiling = std::pow(10., value(P::Ceiling) / 20);
        const auto configure = [&](LimiterChain *chain) {
            if(!chain)return;
            chain->dsp.inputGain = drive;
            chain->dsp.outputLimit = ceiling;
            chain->dsp.releaseMs = value(P::Release);
        };
        configure(limiter.get());
        configure(warmingLimiter);
        limiterNeedsSettings = false;
    }
    bool limiterNeedsSettings = false;

};
BusEffects::BusEffects()=default;
BusEffects::~BusEffects()=default;
void BusEffects::releasePrepared() noexcept {
    spatial_.reset();
    std::vector<float>().swap(delayBuffer_);
    delayWrite_=delayHistory_=0;
    // A later stopped reset must not rebuild the discarded graph.
    preparedAutomation_=0;
    lastSettings_={};
}
void BusEffects::prepare(double sr,const MixerStrip &initial,std::uint32_t automation) {
    preparedAutomation_ = automation;
    clearBuiltinAutomation();
    sampleRate_ = sr;
    delayBuffer_.resize(std::size_t(std::ceil(sr * 2) + 1) * 2);
    delayWrite_ = delayHistory_ = 0;
    envelope_ = 0;
    clearEqAutomation();
    clearEqHistory();
    copyBuiltinEffects(initial,lastSettings_);
    spatial_=(initial.reverbEnabled || initial.limiterEnabled || preparedAutomation_)?
        std::make_unique<Spatial>(sr,initial,preparedAutomation_):nullptr;
    update(initial);limiterReduction_=0;
}
void BusEffects::reset(){
    // Invalidate by cursor. Clearing two seconds of stereo per bus on every
    // stop/seek can touch tens of MiB even for a short preview.
    delayWrite_=delayHistory_=0;
    envelope_=0;reduction_=0;limiterReduction_=0;clearEqAutomation();clearBuiltinAutomation();
    clearEqHistory();
    // Upstream reverb reset omits delay4; fresh construction also resets fade/LFO history.
    const bool keepLimiter=hasPreparedLimiter();
    // Seek/loop reset must not discard a bypassed prepared limiter while the
    // engine's PDC layout still includes its delay. Full prepare releases it.
    auto resetSettings=lastSettings_;
    // Reset clears history inside the existing graph. It may not adopt a new
    // delay or activate a cold limiter without rebuilding that graph's PDC.
    const auto budgetMs=keepLimiter?spatial_->configuredLookaheadMs:0;
    if(keepLimiter && !canUpdateLimiterLookahead(resetSettings.limiterLookaheadMs))resetSettings.limiterLookaheadMs=spatial_->activeLookahead.load(std::memory_order_acquire);
    else if(!keepLimiter)resetSettings.limiterEnabled=false;
    spatial_=(resetSettings.reverbEnabled || keepLimiter || preparedAutomation_)?
        std::make_unique<Spatial>(sampleRate_,resetSettings,preparedAutomation_,keepLimiter,budgetMs):nullptr;
}
std::uint32_t BusEffects::latencyFrames() const {return spatial_?spatial_->configuredLatency:0;}
bool BusEffects::hasPreparedReverb() const noexcept {return spatial_ && bool(spatial_->reverb);}
bool BusEffects::hasPreparedLimiter() const noexcept {return spatial_ && spatial_->configuredLatency!=0;}
bool BusEffects::canUpdateLimiterLookahead(double ms) const noexcept {return hasPreparedLimiter() && std::isfinite(ms) && ms>=1 && ms<=20 && std::ceil(ms*.001*sampleRate_)<=spatial_->configuredLatency;}
double BusEffects::activeLimiterLookaheadMs()const noexcept{return spatial_?spatial_->activeLookahead.load(std::memory_order_acquire):0;}
void BusEffects::reclaimLimiterUpdates(){if(spatial_)spatial_->reclaimLimiters();}
void BusEffects::update(const MixerStrip &m, const EqReadFlags *eqReads) {
    const bool lookaheadChanged=m.limiterLookaheadMs!=lastSettings_.limiterLookaheadMs;
    // Preparation is the only throwing stage. Do not change the target cache,
    // bypass flags or ordinary parameter payload before it has succeeded.
    std::unique_ptr<Spatial::LimiterChain> candidate;
    if(spatial_ && !spatial_->variableLimiter && lookaheadChanged)candidate=spatial_->prepareLookahead(sampleRate_,m);
    MixerStrip nextSpatial;
    copyBuiltinEffects(m,nextSpatial);
    const bool changedSpatial=nextSpatial!=lastSettings_;
    copyBuiltinEffects(m,lastSettings_);
    if(spatial_){
        if(changedSpatial)spatial_->publish(m);
        if(candidate)spatial_->publishLookahead(std::move(candidate));
        else spatial_->reclaimLimiters();
    }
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
    for (unsigned i = 0; i < maxEqBands; ++i) {
        // A recording gesture owns only its held controls until reads resume.
        const auto read = [&](EqParameter parameter) {
            return !eqReads || (*eqReads)[i * 3 + std::size_t(parameter)].load(std::memory_order_relaxed);
        };
        if (read(EqParameter::Frequency)) bands_[i].frequency = m.eq[i].hz;
        if (read(EqParameter::GainDb)) bands_[i].gain = m.eq[i].gainDb;
        if (read(EqParameter::Q)) bands_[i].q = m.eq[i].q;
    }
    eqBandCount_.store(m.eqBandCount, std::memory_order_release);
}
void BusEffects::setBuiltinAutomation(BuiltinEffectParameter parameter,double value) noexcept {
    builtinAutomation_[std::size_t(parameter)] = value;
    builtinAutomationMask_ |= builtinEffectBit(parameter);
}
void BusEffects::reverb(float *data,int frames){
    if(frames<=0 || !spatial_ || !spatial_->reverb)return;
    auto &s=*spatial_;
    s.applyDesired(sampleRate_, builtinAutomationMask_, builtinAutomation_);
    const double target=s.value(P::ReverbEnabled)>=.5 ? s.value(P::WetMix)*.01 : 0.;
    const auto preDelay=std::uint32_t(std::ceil(s.value(P::PreDelay)*.001*sampleRate_));
    if(!s.reverbStarted){
        // The first automation values arrive after prepare/reset. The ring
        // still contains only padding, so the initial tap needs no history.
        s.wet=s.wetTarget=target;
        if(preDelay<=s.preDelay.capacityFrames())s.preDelay.retargetPrepared(preDelay,0);
        s.reverbStarted=true;
    }else if(target!=s.wetTarget){s.wetTarget=target;s.wetStep=(target-s.wet)/64;s.wetFade=64;}
    for(int at=0;at<frames;at+=256){const auto count=std::min(256,frames-at);std::copy_n(data+at*2,count*2,s.dry.data());(void)s.preDelay.setDelay(preDelay);s.preDelay.process(s.dry.data(),count);
        for(int i=0;i<count;++i)for(int ch=0;ch<2;++ch)s.input[ch][i]=s.dry[2*i+ch];
        const float *input[]{s.input[0].data(),s.input[1].data()};float *output[]{s.output[0].data(),s.output[1].data()};s.reverb->process(input,output,count);
        for(int i=0;i<count;++i){if(s.wetFade){s.wet+=s.wetStep;if(!--s.wetFade)s.wet=s.wetTarget;}for(int ch=0;ch<2;++ch)data[2*(at+i)+ch]=float(data[2*(at+i)+ch]*(1-s.wet)+s.output[ch][i]*s.wet);}
    }
}
void BusEffects::limit(float *data,int frames){
    if(!hasPreparedLimiter()){limiterReduction_=0;return;}
    auto &s=*spatial_;
    s.beginLimiterUpdate();
    s.applyDesired(sampleRate_, builtinAutomationMask_, builtinAutomation_);
    const auto ceiling=float(s.ceiling);
    const auto drive=s.drive;
    // Maximum attenuation is the smallest wet/reference ratio. Convert to
    // dB once per meter publication, keeping the delayed reference and fade.
    double minimumRatio=1;
    const double wetTarget=s.value(P::LimiterEnabled)>=.5 ? 1. : 0.;
    if(wetTarget!=s.limiterWetTarget){s.limiterWetTarget=wetTarget;s.limiterWetStep=(wetTarget-s.limiterWet)/64;s.limiterWetFade=64;}
    for(int at=0;at<frames;at+=256){const auto count=std::min(256,frames-at);
        std::copy_n(data+at*2,count*2,s.bypass.data());s.limiterBypassDelay.process(s.bypass.data(),count);
        for(int i=0;i<count;++i)for(int ch=0;ch<2;++ch){s.input[ch][i]=data[2*(at+i)+ch];s.dry[2*i+ch]=float(s.input[ch][i]*drive);}
        s.limiterMeterDelay.process(s.dry.data(),count);
        const float *input[]{s.input[0].data(),s.input[1].data()};
        const float *limitedPcm;
        if(s.variableLimiter) {
            const auto lookahead=s.value(P::Lookahead);
            const auto attack=std::min(s.configuredLatency,std::uint32_t(std::ceil(lookahead*.001*sampleRate_)));
            s.activeLookahead.store(lookahead,std::memory_order_relaxed);
            s.variableLimiter->process(input,count,attack,float(drive),ceiling,s.value(P::Release)*.001*sampleRate_);
            limitedPcm=s.variableLimiter->pcm.data();
        } else {
            s.limiter->process(input,count);
            if(s.warmingLimiter)s.warmingLimiter->process(input,count);
            limitedPcm=s.limiter->pcm.data();
        }
        for(int i=0;i<count;++i){
            double replacement=0;
            if(s.warmingLimiter){if(s.warmingLimiter->warmRemaining)--s.warmingLimiter->warmRemaining;else {if(s.limiterFade)--s.limiterFade;replacement=double(64-s.limiterFade)/64;}}
            for(unsigned side=0;side<2;++side){const auto old=limitedPcm[2*i+side];s.output[side][i]=s.warmingLimiter?float(old+(s.warmingLimiter->pcm[2*i+side]-old)*replacement):old;}
            if(s.limiterWetFade){s.limiterWet+=s.limiterWetStep;if(!--s.limiterWetFade)s.limiterWet=s.limiterWetTarget;}
            const auto peak=std::max(std::abs(s.output[0][i]),std::abs(s.output[1][i]));
            const auto safety=peak>ceiling?double(ceiling)/peak:1.;
            for(int ch=0;ch<2;++ch){
                const auto limited=float(s.output[ch][i]*safety);
                const auto value=s.limiterWet>=1?limited:s.limiterWet<=0?s.bypass[2*i+ch]:float(s.bypass[2*i+ch]*(1-s.limiterWet)+limited*s.limiterWet);
                data[2*(at+i)+ch]=value;
                const auto reference=std::abs(s.dry[2*i+ch]);
                if(s.limiterWet>0 && reference>1e-6)
                    minimumRatio=std::min(minimumRatio,double(std::max(1e-9f,std::abs(value)))/reference);
            }
        }
        s.finishLimiterUpdate();
    }
    limiterReduction_=minimumRatio<1?float(-20*std::log10(minimumRatio)):0.f;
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
    eqAutomationActive_=true;
    return true;
}
void BusEffects::delay(float *data, int frames) {
    if (delayBuffer_.empty() || frames <= 0)
        return;
    const auto size = delayBuffer_.size() / 2;
    const auto history = delayHistory_;
    delayHistory_ = std::min(size, history + std::size_t(frames));
    const bool enabled = builtinValue(P::DelayEnabled, delayEnabled_.load(std::memory_order_relaxed)) >= .5;
    const double feedback = enabled ? builtinValue(P::DelayFeedback, delayFeedback_.load(std::memory_order_relaxed) * 100) * .01 : 0;
    const double mix = enabled ? builtinValue(P::DelayMix, delayMix_.load(std::memory_order_relaxed) * 100) * .01 : 0;
    const auto ms = builtinValue(P::DelayTime, delayMs_.load(std::memory_order_relaxed));
    const auto offset = std::clamp<std::size_t>(std::size_t(std::llround(ms * sampleRate_ / 1000)), 1, size - 1);
    if (mix == 0 && feedback == 0) {
        // The bypassed span is still audible if the delay is enabled later.
        // Only negative zero needs a tap to preserve the exact sign of
        // input + echo * 0 in both the ring and floating-point exports.
        auto available = history;
        while (frames > 0) {
            const auto count = std::min(std::size_t(frames), size - delayWrite_);
            auto *write = delayBuffer_.data() + 2 * delayWrite_;
            for (std::size_t i = 0; i < 2 * count; ++i) {
                auto input = data[i];
                float zero = 0.f;
                if (input == 0.f && std::signbit(input) && available + i / 2 >= offset) {
                    const auto position = delayWrite_ + i / 2;
                    const auto tap = position >= offset ? position - offset : position + size - offset;
                    zero = std::copysign(0.f, delayBuffer_[2 * tap + i % 2]);
                }
                write[i] = data[i] = input + zero;
            }
            available += count;
            data += 2 * count;
            frames -= int(count);
            delayWrite_ += count;
            if (delayWrite_ == size) delayWrite_ = 0;
        }
        return;
    }
    // Before the first wrap, any tap preceding the latest reset reads
    // silence. Split just the missing prefix, keeping the steady loop intact.
    if (history < offset) {
        const auto missing = std::min(offset - history, std::size_t(frames));
        auto *write = delayBuffer_.data() + 2 * delayWrite_;
        for (std::size_t i = 0; i < 2 * missing; ++i) {
            const auto input = data[i];
            write[i] = float(input + 0.f * feedback);
            data[i] = float(input * (1 - mix) + 0.f * mix);
        }
        delayWrite_ += missing; // never beyond offset, and offset < size
        data += 2 * missing;
        frames -= int(missing);
    }
    auto read = delayWrite_ >= offset ? delayWrite_ - offset : delayWrite_ + size - offset;
    for (int i = 0; i < frames; ++i) {
        for (int ch = 0; ch < 2; ++ch) {
            float input = data[2 * i + ch], echo = delayBuffer_[2 * read + ch];
            delayBuffer_[2 * delayWrite_ + ch] = float(input + echo * feedback);
            data[2 * i + ch] = float(input * (1 - mix) + echo * mix);
        }
        if (++read == size) read = 0;
        if (++delayWrite_ == size) delayWrite_ = 0;
    }
}
void BusEffects::clearEqHistory() noexcept {
    for (auto &b : bands_) {
        b.z1 = {};
        b.z2 = {};
        b.oldFrequency = -1;
        b.smoothingLeft = 0;
    }
    eqHistoryActive_ = false;
}
void BusEffects::eq(float *data, int frames) {
    if (beginEq()) processEnabledEq(data, frames);
}
void BusEffects::processEnabledEq(float *data, int frames) {
    eqHistoryActive_ = true;
    const auto count = eqBandCount_.load(std::memory_order_acquire);
    for (unsigned i = count; i < maxEqBands; ++i) {
        bands_[i].oldFrequency = -1;
        bands_[i].z1 = {};
        bands_[i].z2 = {};
    }
    for (auto &b : std::span(bands_).first(count)) {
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
    if (builtinValue(P::CompressorEnabled, comp_.load(std::memory_order_relaxed)) < .5) {
        envelope_ = 0;
        reduction_ = 0;
        return;
    }
    const double threshold = builtinValue(P::Threshold, threshold_.load(std::memory_order_relaxed));
    const double ratio = builtinValue(P::Ratio, ratio_.load(std::memory_order_relaxed));
    const double attackMs = builtinValue(P::CompressorAttack, attack_.load(std::memory_order_relaxed));
    const double releaseMs = builtinValue(P::CompressorRelease, release_.load(std::memory_order_relaxed));
    const double attack = std::exp(-1 / (sampleRate_ * attackMs * .001));
    const double release = std::exp(-1 / (sampleRate_ * releaseMs * .001));
    // Allow for rounding in the inverse dB conversion. Around the knee use
    // the original dB test, including its exact result for the meter.
    const double belowThreshold = ratio == 1. ? std::numeric_limits<double>::infinity()
        : std::pow(10., threshold / 20) * (1 - 64 * std::numeric_limits<double>::epsilon());
    const double slope = 1 - 1 / ratio;
    double envelope = envelope_;
    double reduction = 0;
    for (int i = 0; i < frames; ++i) {
        const double peak =
            detector ? detector[i] : std::max(std::abs(data[2 * i]), std::abs(data[2 * i + 1]));
        const double coefficient = peak > envelope ? attack : release;
        envelope = coefficient * envelope + (1 - coefficient) * peak;
        // Even at 1:1 the detector must keep tracking the sidechain.
        if (envelope < belowThreshold) {
            reduction = 0;
            continue;
        }
        const double db = 20 * std::log10(std::max(envelope, 1e-9));
        reduction = std::max(0., db - threshold) * slope;
        const float gain = float(std::pow(10., -reduction / 20));
        data[2 * i] *= gain;
        data[2 * i + 1] *= gain;
    }
    envelope_ = envelope;
    reduction_ = float(reduction);
}
} // namespace cw
