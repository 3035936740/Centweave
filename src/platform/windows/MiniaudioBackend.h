// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include <memory>
#include "engine/RecordingWindow.h"
#include "engine/CallbackTiming.h"
#include <optional>
#include <string>
#include <vector>
namespace cw {
class AudioEngine;
class AudioRecorder;
class AudioInputBridge;
class LatencyCalibration;
struct AudioInputSettings {std::string inputId;unsigned channels=1;};
struct AudioDeviceSettings {
    std::string outputId; // Empty selects the Windows default endpoint.
    unsigned sampleRate = 48000;
    unsigned bufferFrames = 256;
};
struct AudioOutputDevice {
    std::string id, name;
    bool isDefault = false;
};
class MiniaudioBackend {
    struct Impl;
    std::unique_ptr<Impl> impl_;

  public:
    explicit MiniaudioBackend(AudioEngine &, const AudioDeviceSettings & = {},const std::optional<AudioInputSettings> & = {});
    static std::vector<AudioOutputDevice> outputs();
    static std::vector<AudioOutputDevice> inputs();
    unsigned nativeSampleRate() const;
    std::string name() const;
    ~MiniaudioBackend();
    void start();
    bool stop(); // False if the handshake or device stop failed.
    double sampleRate() const;
    unsigned period() const;
    unsigned pluginBridgeFrames() const; // Prepared device timing, at engine sample rate.
    bool duplex() const;
    void attachRecorder(AudioRecorder *,const RecordingWindow & = {},const RecordingPostroll & = {}); // Device stopped; validates exact capture format.
    AudioInputBridge *inputBridge() const;
    std::string inputName() const;
    void attachCalibration(LatencyCalibration *); // Device stopped.
    std::string inputEndpoint() const;
    std::string outputEndpoint() const;
    unsigned nativeInputSampleRate() const;
    void enableTiming(bool); // Device stopped; previous samples remain available.
    CallbackTiming::Snapshot callbackTiming() const noexcept;
    void attachObserver(AudioCallbackObserver *); // Device stopped; non-owning, observer outlives backend.
};
class MiniaudioCapture {
    struct Impl;
    std::unique_ptr<Impl> impl_;

  public:
    MiniaudioCapture(AudioRecorder &, const std::string &inputId, unsigned rate, unsigned channels,
                     unsigned bufferFrames);
    ~MiniaudioCapture();
    void start();
    void stop();
    unsigned sampleRate() const;
};
} // namespace cw
