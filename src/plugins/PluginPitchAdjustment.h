// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include "plugins/HostPitch.h"
#include "instruments/MpeOutput.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <optional>
#include <string>

namespace cw {
class IInstrument;

// Measured on an isolated copy of one patch. Scale the offset at the plugin
// boundary, never a project frequency, the MIDI key or a saved MIDI file.
struct PluginPitchAdjustment {
    // Keep ordinary trimming narrow. The optional, separately verified
    // treble stretch table never changes which key starts a voice.
    static constexpr unsigned firstTrebleKey=84,lastTrebleKey=108;
    static constexpr double normalLimit=8,trebleLimit=48;
    static constexpr double keyLimit(unsigned key) noexcept {
        return key>=firstTrebleKey && key<=lastTrebleKey ? trebleLimit : normalLimit;
    }
    double up=1,down=1;
    bool mappedVst3=false,clapMidi2=false;
    // Keep the pre-test route so clearing a correction also undoes a
    // negotiated switch to MPE or MIDI 2.0, including after reopening.
    std::optional<MpeOutputConfig> originalMpe{};
    double centreLossCents=0;
    bool pitch79=false, mts=false;
    // Signed cents indexed by the voice's original key, even during glides.
    // Unmeasured keys retain their original pitch.
    std::array<double,128> keyCents{};
    double keyOffset(unsigned key) const noexcept {
        return key<keyCents.size() ? keyCents[key]/100. : 0.;
    }
    bool hasKeyTrim() const noexcept {
        return std::ranges::any_of(keyCents,[](double c){return c!=0;});
    }
    // Verified on this channel's patch. Invert the adapter's normal bend
    // order on MIDI routes, or prefer VST3 NoteOn tuning over expression.
    bool reverseBendOrder=false,preferNoteTuning=false;
    bool operator==(const PluginPitchAdjustment &) const = default;
    bool valid() const noexcept {
        for(unsigned key=0;key<keyCents.size();++key)
            if(!(std::abs(keyCents[key])<=keyLimit(key)))return false;
        const auto validGain=[](double gain) {return gain>=1./96 && gain<=96;};
        if (originalMpe && (!originalMpe->valid() || mappedVst3))return false;
        if (!(centreLossCents>=0 && centreLossCents<=2))return false;
        if (pitch79 && !clapMidi2)return false;
        if ((reverseBendOrder || preferNoteTuning) && (mappedVst3 || mts || clapMidi2))return false;
        if (reverseBendOrder && preferNoteTuning)return false;
        if (mts && clapMidi2)return false;
        if (clapMidi2 || mts)return !mappedVst3 && up==1 && down==1 && centreLossCents==0;
        return validGain(up) && validGain(down);
    }
    // Rounded frequencies (e.g. 587.329536 Hz) must not trigger an entire
    // centre trim. Keep the scaled offset itself, even below this threshold.
    static constexpr double centreTolerance=1.e-6; // 0.0001 cent
    double offsetForMotion(double semitones,double motion) const noexcept {
        const double scaled=semitones*(semitones<0?down:up);
        if(centreLossCents==0 || std::abs(motion)<=centreTolerance)return scaled;
        return scaled+std::copysign(centreLossCents/100,motion);
    }
    double offset(double semitones) const noexcept {
        return offsetForMotion(semitones,semitones);
    }
    int wheel(int value) const noexcept {
        if(up==1 && down==1 && centreLossCents==0)return value;
        // Shared channel wheels are expressed in logical +/- 2 semitones.
        const auto bend=offset((value-8192)/4096.)*4096;
        return int(std::clamp(std::lround(8192+bend),0l,16383l));
    }
};

// Only the concrete plugin adapters carry this setting. It is restored by
// the stopped owner before activation and read without locks during playback.
class PluginPitchReceiver {
    friend void restorePluginState(IInstrument &,const std::string &);
  protected:
    PluginPitchAdjustment pitchAdjustment_;
    std::optional<HostPitchConfig> hostPitch_;
    bool unbentKeys_=false; // Private voice. No automatic range/zone setup.
    virtual ~PluginPitchReceiver()=default;
  public:
    PluginPitchAdjustment pitchAdjustment() const noexcept {return pitchAdjustment_;}
    void useUnbentKeys() noexcept {unbentKeys_=true;}
    const std::optional<HostPitchConfig> &hostPitchConfig() const noexcept {return hostPitch_;}
    virtual HostPitchStats pitchStats() const noexcept {return {};}
    virtual void preparePitchOffline(unsigned) {}
};

PluginPitchAdjustment pluginPitchAdjustment(const std::string &state);
std::string pluginStateWithPitchAdjustment(const std::string &state,PluginPitchAdjustment adjustment);
std::string pluginStateWithoutPitchAdjustment(const std::string &state);
// Returns a new candidate for isolated verification, never a statement that
// two opaque chunks sound alike. Changed parameters or routing reject it.
std::optional<std::string> pitchCandidateForPatch(const std::string &tested,const std::string &current,
                                                  const std::string &proposal);
std::string pluginStateWithBendRange(const std::string &state,std::uint32_t parameter,double value);
std::string pluginStateWithMpeOutput(const std::string &state,MpeOutputConfig config);
} // namespace cw
