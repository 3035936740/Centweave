// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include "instruments/IInstrument.h"
#include "core/Model.h"
#include "core/RasterSettings.h"
#include "instruments/rastertone/SynthEngine.h"
#include <algorithm>
namespace cw {
class RasterInstrument final : public IInstrument {
    rastertone::SynthEngine engine_;
    rastertone::Preset preset_;
    SamplerSettings envelope_;
    RasterSettings settings_;
    double bpm_=120;
public:
    RasterInstrument(double rate, int tone, const SamplerSettings &e,const std::string &state={}) : envelope_(e),settings_(readRasterSettings(state)) {
        engine_.prepare(rate);engine_.configureRendering(settings_.internalRate,settings_.bits,settings_.extension,settings_.smoothing);engine_.setTiming(120,settings_.bars);engine_.configureIntervalTuning(settings_.intervalDivisions);
        if(settings_.customTones)for(unsigned i=0;i<4;++i){const auto &a=(*settings_.customTones)[i];auto &b=preset_.customTones[i];
            b.waveform=a.waveform;b.pitch=a.pitch;b.volume=a.volume;b.waveformType=a.waveformType;b.amplitude=a.amplitude;b.effect=a.effect;b.pitchSpeed=a.pitchSpeed;b.pitchDepth=a.pitchDepth;b.pitchOneShot=a.pitchOneShot;b.volumeSpeed=a.volumeSpeed;b.volumeDepth=a.volumeDepth;b.volumeOneShot=a.volumeOneShot;b.volumeCurveType=a.volumeCurveType;
        }
        if(settings_.sequence){const auto &q=*settings_.sequence;preset_.kind=rastertone::PresetKind::importedSfx;preset_.name=q.name;preset_.rootNote=q.rootNote;preset_.lengthTicks=q.lengthTicks;preset_.secondsPerTick=q.secondsPerTick;for(const auto &e:q.events)preset_.events.push_back({e.tick,e.lane,e.note,e.tone,e.volume,e.effect,e.expression,e.pan,e.envelope});}
        preset_.customVolumeGain = float(settings_.customVolume) / RasterSettings::defaultVolume;
        preset_.tone = std::clamp(tone, 0, 18);preset_.volume=settings_.volume;preset_.effect=settings_.effect;preset_.expression=settings_.expression;preset_.pan=float(settings_.pan);preset_.envelope=settings_.envelope;
    }
    void setTransport(double bpm,double,int,int,bool,bool,double,double) override {if(settings_.followTempo){bpm_=bpm;engine_.setTiming(bpm_,settings_.bars);}}
    void setTempoIncrement(double value) override {if(settings_.followTempo)engine_.setTiming(bpm_,settings_.bars,value);}
    bool noteOn(std::uint64_t id, double hz, double v) override { return engine_.noteOn(id, hz, float(v), preset_); }
    void noteOff(std::uint64_t id) override { engine_.noteOff(id); }
    void setPitch(std::uint64_t id, double hz) override { engine_.setPitch(id, hz); }
    void setNoteVolume(std::uint64_t id, double value) override { engine_.setNoteVolume(id, float(value)); }
    void setNotePan(std::uint64_t id, double value) override { engine_.setNotePan(id, float(value)); }
    bool supportsLivePitch() const override {return true;}
    bool isNoteHeld(std::uint64_t id) const override {return engine_.isNoteHeld(id);}
    void releaseAllNotes(std::uint64_t throughId=UINT64_MAX) override { engine_.releaseAllNotes(throughId); }
    void silence() override { engine_.reset(); }
    void render(float *out, int frames) override { engine_.render(out, frames, preset_, float(settings_.gain), float(envelope_.attack), float(envelope_.release), float(envelope_.decay), float(envelope_.sustain)); }
    std::size_t logicalVoices() const override { return engine_.logicalVoices(); }
};
} // namespace cw
