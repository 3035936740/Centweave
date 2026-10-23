// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include "instruments/IInstrument.h"
#include <array>
#include <cstdint>
#include <filesystem>
#include <fluidsynth.h>
namespace cw {
class Sf2Instrument final : public IInstrument {
    struct Slot {
        std::uint64_t id = 0, age = 0;
        int key = 0;
        bool releasing = false;
    };
    fluid_settings_t *settings_ = nullptr;
    fluid_synth_t *synth_ = nullptr;
    std::array<Slot, 128> slots_{};
    double sampleRate_;
    std::uint64_t clock_ = 0, stolen_ = 0, rejected_ = 0;
    void refreshSlots();

  public:
    Sf2Instrument(const std::filesystem::path &, double sampleRate, int bank = 0, int preset = 0);
    ~Sf2Instrument() override;
    Sf2Instrument(const Sf2Instrument &) = delete;
    Sf2Instrument &operator=(const Sf2Instrument &) = delete;
    bool noteOn(std::uint64_t id, double hz, double velocity) override;
    void setPitch(std::uint64_t id, double hz) override;
    bool supportsLivePitch() const override {return true;}
    bool isNoteHeld(std::uint64_t) const override;
    void noteOff(std::uint64_t id) override;
    void releaseAllNotes(std::uint64_t throughId=UINT64_MAX) override;
    void silence() override;
    void render(float *interleaved, int frames) override;
    std::size_t logicalVoices() const override;
    std::uint64_t stolen() const {
        return stolen_;
    }
    std::uint64_t rejected() const {
        return rejected_;
    }
};
} // namespace cw
