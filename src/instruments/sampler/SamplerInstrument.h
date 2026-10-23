// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include "core/Model.h"
#include "instruments/IInstrument.h"
#include "instruments/sampler/SampleAsset.h"
#include <array>
#include <memory>
#include <atomic>
namespace cw {
class SincVoice;
class SamplerInstrument final : public IInstrument {
    enum class Stage { Attack, Decay, Sustain, Release };
    struct Voice {
        std::uint64_t id = 0, age = 0;
        double position = 0, step = 1, velocity = 1, envelope = 0, releaseStart = 0;
        std::uint64_t envelopeFrame = 0;
        Stage stage = Stage::Attack;
        int streamHint=-1;
    };
    SampleAsset sample_;
    SamplerSettings settings_;
    double sampleRate_;
    std::size_t first_ = 0, end_ = 0;
    std::array<Voice, 128> voices_{};
    std::array<std::unique_ptr<SincVoice>,128> sinc_{};
    std::atomic<bool> resamplingError_{false};
    std::uint64_t clock_ = 0, stolen_ = 0;
    double envelope(Voice &);
    void renderSinc(Voice &,SincVoice &,float *,int);
    void prefetchPosition(double position,double step,bool wait);
    double historyPosition(const NotePlaybackHistory &) const noexcept;

  public:
    SamplerInstrument(const std::filesystem::path &, double outputRate, const SamplerSettings &,bool offline=false,SampleLoadMode=SampleLoadMode::Automatic);
    ~SamplerInstrument() override;
    bool takeProcessingError() override {return resamplingError_.exchange(false);}
    bool usesStreaming() const override {return bool(sample_.stream);}
    const char *processingErrorReason() const override {return sample_.stream?"Sample streaming failed or cache underrun. Playback stopped; check disk speed and retry.":"Sample resampling failed. Playback stopped.";}
    void prefetchNote(double hz,double seconds,bool wait=false) override;
    NoteReadiness noteReadiness(double hz,double seconds) noexcept override;
    void prefetchNoteWithHistory(double,const NotePlaybackHistory &,bool=false) override;
    NoteReadiness noteReadinessWithHistory(double,const NotePlaybackHistory &) noexcept override;
    const char *pitchSupport() const override {return settings_.resamplingQuality?"Band-limited sinc; source step 1/256 to 256":"Native continuous pitch (linear)";}
    bool noteOn(std::uint64_t, double, double) override;
    bool seekNote(std::uint64_t,double,double,double) override;
    bool seekNoteWithHistory(std::uint64_t,double,double,const NotePlaybackHistory &) override;
    void setPitch(std::uint64_t id, double hz) override;
    bool supportsLivePitch() const override {return true;}
    bool isNoteHeld(std::uint64_t) const override;
    void noteOff(std::uint64_t) override;
    void releaseAllNotes(std::uint64_t throughId=UINT64_MAX) override;
    void silence() override;
    void render(float *, int) override;
    std::size_t logicalVoices() const override;
    std::uint64_t stolen() const {
        return stolen_;
    }
};
} // namespace cw
