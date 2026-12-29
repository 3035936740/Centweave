// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include "mixer/LatencyDelay.h"
#include <algorithm>
#include <array>
namespace cw {
// Audio-owner only after prepare. The caller supplies a copy of the effect's
// dry input and its continuously processed wet output; neither is allocated here.
class PluginBypass {
    LatencyDelay dry_, wetPadding_;
    float wet_=1;
    std::uint32_t warmRemaining_=0, queuedWetFrames_=0;
    bool restartBridgeExhausted_=false,restartDryStarted_=false;
    bool rendered_=false;
    std::uint32_t staleWet_=0;
    static constexpr unsigned transitionFrames=64;
    std::array<float,2> lastDifference_{},restartDifference_{};
    unsigned restartFadeRemaining_=0;

    void applyRestartFade(float *output,int frames) noexcept {
        const auto count=std::min(restartFadeRemaining_,unsigned(frames));
        for(unsigned frame=0;frame<count;++frame){
            const float gain=float(--restartFadeRemaining_)/transitionFrames;
            output[2*frame]+=restartDifference_[0]*gain;
            output[2*frame+1]+=restartDifference_[1]*gain;
        }
    }
public:
    bool rendered() const noexcept {return rendered_;}
    void prepare(std::uint32_t latency,std::uint32_t budget,std::uint32_t capacity,bool retainedAudio=false){
        rendered_=retainedAudio;
        dry_.prepare(budget,capacity);
        wetPadding_.prepare(budget-latency);
        reset(true);
    }
    void reset(bool enabled,bool discardDelay=false) noexcept {
        // A stopped VST insert may retain its own delay across stopProcessing.
        // This prefix contains no new input. Exclude downstream padding and
        // retain the very first frame of new audio without fading the attack.
        staleWet_=discardDelay && rendered_?dry_.delayFrames()-wetPadding_.delayFrames():0;
        dry_.reset();wetPadding_.reset();wet_=enabled?1.f:0.f;
        warmRemaining_=queuedWetFrames_=restartFadeRemaining_=0;
        restartBridgeExhausted_=restartDryStarted_=false;
        lastDifference_=restartDifference_={};
    }
    std::uint32_t latencyBudget() const noexcept {return dry_.delayFrames();}
    std::uint32_t latencyCapacity() const noexcept {return dry_.capacityFrames();}
    bool fullyDry() const noexcept {return wet_==0.f && !restartFadeRemaining_;}
    // A compensated insert can already hold its entire next audible block.
    // Only peek a settled wet mix. Normal processing must still run once on
    // the real input before this segment ends (including during a restart).
    bool canReadAhead(unsigned frames) const noexcept {
        return wet_==1.f && !warmRemaining_ && !restartFadeRemaining_ && !restartBridgeExhausted_ &&
            queuedWetFrames_>=frames && dry_.canReadAhead(frames) && wetPadding_.canReadAhead(frames);
    }
    // An opening block can overlap another processor even before there
    // is recorded wet history. This does not authorize early delivery:
    // a first-block restart may take the dry route, so *both* tap windows
    // must still contain only reset padding. Always join before returning.
    bool startsWithPadding(unsigned frames) const noexcept {
        return wet_==1.f && !warmRemaining_ && !restartFadeRemaining_ && !restartBridgeExhausted_ &&
            dry_.startsWithPadding(frames) && wetPadding_.startsWithPadding(frames);
    }
    void readAhead(float *output,float *dry,unsigned frames) const noexcept {
        dry_.readAhead(dry,frames);
        wetPadding_.readAhead(output,frames);
        // Match process(), including its floating-point rounding at unity.
        for(unsigned i=0;i<2*frames;++i)output[i]=dry[i]+(output[i]-dry[i])*wet_;
    }
    void renderedWet(float *wet,unsigned frames) noexcept {
        rendered_=true;
        if(staleWet_){
            const auto discard=std::min(staleWet_,frames);
            std::fill_n(wet,2*discard,0.f);
            staleWet_-=discard;
        }
    }
    void resumeWithFreshEffect(LatencyDelay &padding,std::uint32_t budget,bool replacement=true) noexcept {
        if(replacement)rendered_=false;
        staleWet_=0;
        dry_.retargetPrepared(budget,64);
        std::swap(wetPadding_,padding);
        wet_=0;
        warmRemaining_=latencyBudget();
        queuedWetFrames_=0;
        restartBridgeExhausted_=restartDryStarted_=false;
    }
    // A running downstream effect can lend its unused padding to an
    // upstream Insert. Keep its valid wet history and bypass envelope.
    void reduceLatencyPadding(std::uint32_t frames) noexcept {
        dry_.retargetPrepared(dry_.delayFrames()-frames,transitionFrames);
        wetPadding_.retargetPrepared(wetPadding_.delayFrames()-frames,transitionFrames);
    }
    bool restartBridgeExhausted() const noexcept {return restartBridgeExhausted_;}
    bool restartAudioDrained() const noexcept {return restartBridgeExhausted_ && !queuedWetFrames_;}
    void renderRestart(float *dry,float *output,int frames,unsigned validWet,bool enabled) noexcept {
        // Preserve completed DSP output and any wet samples already in the
        // alignment line. Use compensated dry at the first unavailable frame.
        // Once a gap ends the bridge prefix, only the local alignment line
        // can contribute wet audio until a fresh effect is installed.
        validWet=restartBridgeExhausted_?0u:std::min(validWet,unsigned(frames));
        const auto available=validWet+(validWet?wetPadding_.delayFrames():queuedWetFrames_);
        const auto wetFrames=std::min(available,unsigned(frames));
        std::fill(output+2*validWet,output+2*frames,0.f);
        if(wetFrames)process(dry,output,int(wetFrames),enabled);
        queuedWetFrames_=available-wetFrames;
        restartBridgeExhausted_=validWet<unsigned(frames);
        if(wetFrames<unsigned(frames)){
            auto *tail=dry+2*wetFrames;
            const auto tailFrames=frames-int(wetFrames);
            dry_.process(tail,tailFrames);
            auto *destination=output+2*wetFrames;
            std::copy_n(tail,2*tailFrames,destination);
            if(!restartDryStarted_){
                // A replacement interrupted during dry-only warm-up has
                // nothing new to fade. Keep the previous envelope running.
                if(lastDifference_[0]!=0.f || lastDifference_[1]!=0.f){
                    restartDifference_=lastDifference_;
                    restartFadeRemaining_=transitionFrames;
                }
                restartDryStarted_=true;
            }
            applyRestartFade(destination,tailFrames);
            lastDifference_={};
            wet_=0;
        }
    }
    void process(float *dry,float *wet,int frames,bool enabled) noexcept {
        wetPadding_.process(wet,frames);
        queuedWetFrames_=wetPadding_.delayFrames();
        restartBridgeExhausted_=false;
        dry_.process(dry,frames);
        if(enabled && wet_==1.f && !warmRemaining_){
            // Preserve the rounding used by the crossfade and readAhead.
            for(int i=0;i<2*frames;++i)wet[i]=dry[i]+(wet[i]-dry[i]);
        }else for(int frame=0;frame<frames;++frame){
            const float target=enabled && !warmRemaining_?1.f:0.f;
            if(warmRemaining_)--warmRemaining_;
            wet_+=std::clamp(target-wet_,-1.f/64,1.f/64);
            for(unsigned side=0;side<2;++side){const auto i=2*frame+side;wet[i]=dry[i]+(wet[i]-dry[i])*wet_;}
        }
        if(frames<=0)return;
        const auto last=2*(frames-1);
        const bool hasWet=wet_!=0.f && (wet[last]!=dry[last] || wet[last+1]!=dry[last+1]);
        applyRestartFade(wet,frames);
        // Rebase from the combined output only when fresh wet audio was audible.
        for(unsigned side=0;side<2;++side)
            lastDifference_[side]=hasWet?wet[last+side]-dry[last+side]:0.f;
    }
};
}
