// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include "engine/RecordingWindow.h"
#include "engine/DevicePreviewClock.h"
#include <atomic>
#include <cstdint>
namespace cw {
class AudioEngine;
class AudioRecorder;
class LatencyCalibration;
// One duplex callback owns process(). Attach/detach only with that callback stopped.
class AudioInputBridge {
    AudioEngine &engine_;
    AudioRecorder *recorder_=nullptr;
    LatencyCalibration *calibration_=nullptr;
    RecordingWindow window_; // First immutable; effective last is published separately.
    RecordingPostroll postroll_;
    bool postrollActive_=false; // Audio owner.
    std::atomic<bool> postrollRequested_{false};
    std::atomic<std::uint64_t> windowLast_{UINT64_MAX};
    std::uint64_t recordingCursor_=0;
    std::atomic<std::uint64_t> recordingPosition_{0};
    std::atomic<RecordingPhase> recordingPhase_{RecordingPhase::Idle};
    unsigned rate_,channels_;
    std::atomic<std::uint64_t> frames_{0},missing_{0};
    std::atomic<float> peak_{0};
  public:
    AudioInputBridge(AudioEngine &,unsigned rate,unsigned channels);
    void attachRecorder(AudioRecorder *,const RecordingWindow & = {},const RecordingPostroll & = {});
    bool requestPostroll() noexcept; // GUI producer; cut is acknowledged at the next callback boundary.
    void attachCalibration(LatencyCalibration *);
    void process(const float *,float *,std::uint32_t frames,bool streamDisrupted=false,
                 std::uint64_t callbackNs=0,PreviewClockBlock previewClock={}) noexcept;
    std::uint64_t frames() const noexcept {return frames_.load(std::memory_order_relaxed);}
    std::uint64_t missingFrames() const noexcept {return missing_.load(std::memory_order_relaxed);}
    float peak() const noexcept {return peak_.load(std::memory_order_relaxed);}
    RecordingPhase recordingPhase() const noexcept {return recordingPhase_.load(std::memory_order_acquire);}
    std::uint64_t recordingPosition() const noexcept {return recordingPosition_.load(std::memory_order_relaxed);}
    RecordingWindow recordingWindow() const noexcept {return {window_.first,windowLast_.load(std::memory_order_acquire)};}
};
}
