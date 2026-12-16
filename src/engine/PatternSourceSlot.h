// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include "instruments/IInstrument.h"

namespace cw {
// Instrument layout on the inactive transport. No DSP or editor handle
// is retained here. Both engines own their own graph, but only
// the one allowed to run owns the DSP. Swap before seek and back after stop.
class PatternSourceSlot final : public IInstrument {
public:
    explicit PatternSourceSlot(const IInstrument &source)
        : latency_(source.latencyFrames()), tail_(source.tailFrames()), mpe_(source.mpeOutputConfiguration()),
          count_(source.outputBusCount()), ports_(source.outputBusInfo()) {}
    std::uint32_t latencyFrames() const override { return latency_; }
    std::optional<std::uint32_t> tailFrames() const override { return tail_; }
    std::optional<MpeOutputConfig> mpeOutputConfiguration() const override { return mpe_; }
    std::size_t outputBusCount() const override { return count_; }
    std::vector<PluginOutputBus> outputBusInfo() const override { return ports_; }

    bool noteOn(std::uint64_t,double,double) override { unexpectedUse_=true; return false; }
    void noteOff(std::uint64_t) override {}
    void releaseAllNotes(std::uint64_t) override {}
    void silence() override {}
    std::size_t logicalVoices() const override { return 0; }
    void render(float *output,int frames) override {
        unexpectedUse_=true;
        std::fill_n(output,2*frames,0.f);
    }
    bool takeProcessingError() override { return unexpectedUse_; }
private:
    std::uint32_t latency_;
    std::optional<std::uint32_t> tail_;
    std::optional<MpeOutputConfig> mpe_;
    std::size_t count_;
    std::vector<PluginOutputBus> ports_;
    bool unexpectedUse_=false;
};
inline bool isPatternSourceSlot(const IInstrument *source) noexcept {
    return dynamic_cast<const PatternSourceSlot *>(source)!=nullptr;
}
} // namespace cw
