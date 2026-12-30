// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include <memory>
#ifdef _WIN64
#include <future>
#endif
#include "engine/RecordingWindow.h"
#include "engine/MixerAudioTap.h"
#include "engine/LatencyProfile.h"
#include "engine/CallbackTiming.h"
#include <optional>
#include <array>
#include <string>
#include <vector>
namespace cw {
class AudioEngine;
#ifdef _WIN64
class DirectPluginThread;
#endif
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
#ifdef CW_WASAPI_PADDING_PROBE
struct WasapiClockSample {
    std::uint64_t positionUnits=0;
    std::uint64_t qpc100ns=0;
};
struct WasapiDuplexClockSamples {
    std::optional<WasapiClockSample> input,output,inputPacket;
};
struct WasapiCapturePacket {
    std::uint64_t position=0,qpc100ns=0;
    unsigned frames=0,flags=0;
    bool disrupted=false;
    std::optional<std::uint64_t> gapFrames;
};
struct WasapiCapturePacketTrace {
    std::array<WasapiCapturePacket,16> first{};
    std::uint64_t packets=0,discontinuityFlags=0,timestampErrors=0,unflaggedDiscontinuities=0;
};
struct WasapiRenderPaddingSnapshot {
    std::uint64_t samples=0,empty=0,belowPeriod=0,queryFailures=0,maximumQueryNs=0;
    std::uint32_t minimumFrames=0;
};
enum class WasapiEndpointProbeEvent { UnrelatedRemoval, Active, Disabled, Unplugged, Removed };
#endif
class MiniaudioBackend {
    struct Impl;
    std::unique_ptr<Impl> impl_;
    void startPlayback(bool clickOnly,bool transport=false);

  public:
    explicit MiniaudioBackend(AudioEngine &, const AudioDeviceSettings & = {},const std::optional<AudioInputSettings> & = {});
#ifdef _WIN64
    // The control loop and engine must outlive the opening and the returned
    // device. The device stays stopped until the normal preview starts it.
    static std::future<std::unique_ptr<MiniaudioBackend>> preparePreview(
        DirectPluginThread &owner,AudioEngine &engine,AudioDeviceSettings settings);
#endif
    static std::vector<AudioOutputDevice> outputs();
    static std::vector<AudioOutputDevice> inputs();
    unsigned nativeSampleRate() const;
    std::string name() const;
    ~MiniaudioBackend();
    void start();
    void startTransport(); // Playback only. Recording and live input use start().
    void setPlaybackLeadIn(std::uint32_t frames) noexcept; // Set while playback is held.
    std::uint32_t playbackLeadIn() const noexcept;
    void holdPlayback(bool held) noexcept; // Keep the device running without advancing the engine.
    void previewMetronomeClick(bool accent);
    void previewInterval(double root,double target);
    void releaseInterval() noexcept;
    void stopPreviewOnly();
    bool running() const;
    // Last completed block, from callback entry through both delivery and DSP.
    double callbackLoadPercent() const noexcept;
    bool stop(); // False if the handshake or device stop failed.
    // Quiesce the engine on the audio owner. A short playback-only WASAPI
    // transition can leave the endpoint streaming silence until the next start.
    bool stopForTransport();
    void releaseIdleTransport(); // Control owner, once per UI tick.
    double sampleRate() const;
    OutputAudioTap &outputTap() noexcept;
    unsigned period() const;
    unsigned playbackServiceFrames() const; // Startup lookahead in engine frames, including WASAPI buffer fill.
    unsigned pluginBridgeFrames() const; // Prepared device timing, at engine sample rate.
    bool duplex() const;
    void attachRecorder(AudioRecorder *,const RecordingWindow & = {},const RecordingPostroll & = {}); // Device stopped; validates exact capture format.
    AudioInputBridge *inputBridge() const;
    std::string inputName() const;
    void attachCalibration(LatencyCalibration *); // Device stopped.
    std::string inputEndpoint() const;
    std::string outputEndpoint() const;
    bool systemDefaultOutputChanged() const;
    unsigned nativeInputSampleRate() const;
    std::optional<LatencyDeviceKey> recordingLatencyKey() const;
    void enableTiming(bool); // Device stopped; previous samples remain available.
    // Device callback through PCM delivery, including any prior DSP spill.
    CallbackTiming::Snapshot callbackTiming() const noexcept;
    struct MixTiming {
        // Worker blocks only. Full work ends at the later of delivery and
        // DSP completion. It can exceed a period while PCM arrives on time.
        std::uint64_t blocks=0,early=0,fullWorkOverBudget=0,maxFullWorkNs=0;
        bool deviceUsesBasePriority=false; // Shared WASAPI without MMCSS.
        unsigned deadlineThreadLimit=0; // Zero unless both handoff threads opted in.
    };
    MixTiming mixTiming() const noexcept;
    AudioDeviceEvents::Snapshot deviceEvents() const noexcept;
#ifdef CW_WASAPI_PADDING_PROBE
    std::array<unsigned,2> nativeDuplexChannels() const noexcept;
    bool prepareDuplexClockProbe(); // Control owner, stopped and fixed endpoints.
    std::array<std::uint64_t,2> duplexClockFrequencies() const noexcept;
    WasapiDuplexClockSamples sampleDuplexClocks() const noexcept;
    WasapiCapturePacketTrace capturePacketTrace() const noexcept; // After successful stop only.
    bool injectEndpointProbeEvent(bool input,WasapiEndpointProbeEvent) const noexcept;
    void observeRenderPadding(bool enabled) noexcept;
    std::optional<bool> wasapiCallbackMmcss() const noexcept;
    WasapiRenderPaddingSnapshot renderPadding() const noexcept;
#endif
    // Attach while stopped. The observer outlives the backend. By default
    // leave() sees the completed engine block. PcmOnly allows leave() to
    // inspect or silence the output while the mixer finishes its DSP work.
    enum class ObserverScope { Engine, PcmOnly };
    void attachObserver(AudioCallbackObserver *,ObserverScope=ObserverScope::Engine);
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
