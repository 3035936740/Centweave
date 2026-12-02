// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include <atomic>
#include <cstdint>
#include <filesystem>
#include <memory>
#include "engine/RecordingRecovery.h"
namespace cw {
// A single device callback produces; one worker drains and writes the WAV.
class AudioRecorder {
    struct Impl;
    std::unique_ptr<Impl> impl_;
    const std::int64_t compensationFrames_;

  public:
    AudioRecorder(const std::filesystem::path &, unsigned sampleRate, unsigned channels,
                  std::uint64_t maxFrames = 33554432, std::size_t queueFrames = 262144,const RecordingOrigin & = {});
    ~AudioRecorder();
    void push(const float *, unsigned frames) noexcept;
    void endCapture() noexcept; // Audio owner: stop accepting, no I/O or joining.
    void finish(const std::optional<RecordingDeviceInterruption> &interruption={}); // Stop the capture device before calling this.
    unsigned sampleRate() const;
    std::int64_t compensationFrames() const noexcept {return compensationFrames_;}
    unsigned channels() const;
    std::uint64_t frames() const;
    std::uint64_t maximumFrames() const;
    std::uint64_t droppedFrames() const;
    std::uint64_t paddedInputFrames() const; // Captured frames filled because the device supplied no buffer.
    std::uint64_t queuedFrames() const;
    bool accepting() const;
    float peak() const;
    std::uint64_t checkpointedFrames() const;
    bool recoveryHealthy() const;
    bool manualPunch() const noexcept;
    bool requestPunch(bool in) noexcept; // GUI producer; acknowledged on the next audio callback.
    bool punchOpen() const noexcept;
    bool punchPending() const noexcept;
    unsigned punchSegments() const noexcept;
    void applyPunchRequest(std::uint64_t frame) noexcept; // Audio owner; attachment-relative frame.
    void closePunch(std::uint64_t frame) noexcept; // Audio owner, or after capture is stopped.

};
} // namespace cw
