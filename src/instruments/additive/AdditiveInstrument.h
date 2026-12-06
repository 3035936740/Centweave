// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include "core/AdditiveSettings.h"
#include "instruments/IInstrument.h"
#include <array>
namespace cw {
class AdditiveInstrument final:public IInstrument {
    struct Oscillator {double sine=0,cosine=1,stepSine=0,stepCosine=1,releaseGain=0;bool audible=false;};
    struct Voice {std::uint64_t id=0,age=0,releasedAt=0,order=0;double velocity=0,hz=0,noteVolume=1,notePan=0;bool released=false;std::array<Oscillator,32> oscillators;};
    AdditiveSettings settings_;double rate_,releaseFrames_=0;std::array<double,32> ratios_{};
    std::array<Voice,128> voices_{};std::uint64_t order_=0;
    double envelope(const AdditivePartial &,std::uint64_t) const noexcept;
    void tune(Voice &,double) noexcept;
public:
    AdditiveInstrument(double,const AdditiveSettings &);
    bool noteOn(std::uint64_t,double,double) override;
    bool seekNoteWithHistory(std::uint64_t,double,double,const NotePlaybackHistory &) override;
    bool seekNote(std::uint64_t id,double hz,double velocity,double seconds) override{return seekNoteWithHistory(id,hz,velocity,{seconds,hz*seconds});}
    void noteOff(std::uint64_t) override;
    void releaseAllNotes(std::uint64_t through=UINT64_MAX) override;
    void silence() override;
    void setPitch(std::uint64_t,double) override;
    void setNoteVolume(std::uint64_t id,double value) override {for(auto &voice:voices_)if(voice.id==id)voice.noteVolume=value;}
    void setNotePan(std::uint64_t id,double value) override {for(auto &voice:voices_)if(voice.id==id)voice.notePan=value;}
    bool supportsLivePitch() const override{return true;}
    bool isNoteHeld(std::uint64_t) const override;
    void render(float *,int) override;
    std::size_t logicalVoices() const override;
    std::optional<std::uint32_t> tailFrames() const override;
};
}
