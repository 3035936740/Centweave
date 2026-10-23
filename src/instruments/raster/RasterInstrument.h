// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include "instruments/IInstrument.h"
#include "core/Model.h"
#include "SynthEngine.h"
namespace cw {
class RasterInstrument final : public IInstrument {
    lovely::SynthEngine engine_;
    lovely::Preset preset_;
    SamplerSettings envelope_;
public:
    RasterInstrument(double rate, int tone, const SamplerSettings &e) : envelope_(e) {
        engine_.prepare(rate); preset_.tone = std::clamp(tone, 0, 14);
    }
    bool noteOn(std::uint64_t id, double hz, double v) override { return engine_.noteOn(id, hz, float(v), preset_); }
    void noteOff(std::uint64_t id) override { engine_.noteOff(id); }
    void setPitch(std::uint64_t id, double hz) override { engine_.setPitch(id, hz); }
    bool supportsLivePitch() const override {return true;}
    bool isNoteHeld(std::uint64_t id) const override {return engine_.isNoteHeld(id);}
    void releaseAllNotes(std::uint64_t throughId=UINT64_MAX) override { engine_.releaseAllNotes(throughId); }
    void silence() override { engine_.reset(); }
    void render(float *out, int frames) override { engine_.render(out, frames, preset_, .25f, float(envelope_.attack), float(envelope_.release), float(envelope_.decay), float(envelope_.sustain)); }
    std::size_t logicalVoices() const override { return engine_.logicalVoices(); }
};
} // namespace cw
