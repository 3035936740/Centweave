// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include <atomic>
namespace cw {
class IInstrument;
// Only for instruments confirmed to output a previous take after a transport panic.
// Ordinary note-offs and loop wraps must retain their natural releases.
enum class StoppedRelease { Native, Discard, ResetAndDiscard };
// A transport reset may leave a release in the DSP. Let it drain, but do
// not pass it to the mixer before the next accepted note or editor input.
class PluginTransportSound {
    enum class State { Fresh, Playing, Stopped };
    std::atomic<State> state_{State::Fresh};
public:
    void reset() noexcept {state_=State::Fresh;}
    void play() noexcept {state_=State::Playing;}
    bool stopIfPlaying() noexcept {
        auto playing=State::Playing;
        return state_.compare_exchange_strong(playing,State::Stopped);
    }
    bool stopped() const noexcept {return state_==State::Stopped;}
};
bool resetStoppedClapInsert(IInstrument &) noexcept;
void discardStoppedVst2Audio(IInstrument &) noexcept;
void discardStoppedVst3Audio(IInstrument &) noexcept;
StoppedRelease vst2StoppedRelease(const IInstrument &) noexcept;
StoppedRelease vst3StoppedRelease(const IInstrument &) noexcept;
}
