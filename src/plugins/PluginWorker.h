// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include <atomic>
#include <filesystem>
#include <memory>
#include <span>
#include <thread>
#include "instruments/IInstrument.h"
#include "plugins/PluginWorkerProtocol.h"
#include "plugins/IsolatedDiagnostics.h"
namespace cw {
// Parallelise cold process startup only. Leave CPU for the UI and bound the
// number of simultaneous DLL initialisers even on large workstation CPUs.
inline unsigned isolatedLoadWidth() noexcept {
    const auto cores=std::thread::hardware_concurrency();
    return cores>=6?3u:cores>=4 || !cores?2u:1u;
}
// A stopped-graph load can be cancelled by the caller or by a failed sibling.
// Both flags are observed from the existing IPC wait, without a watcher thread.
class PluginLoadStop {
    const std::atomic<bool> &stop_;
    const std::atomic<bool> *external_;
public:
    PluginLoadStop(const std::atomic<bool> &stop,const std::atomic<bool> *external=nullptr) noexcept
        :stop_(stop),external_(external){}
    bool load(std::memory_order order=std::memory_order_acquire) const noexcept {
        return stop_.load(order) || (external_ && external_->load(order));
    }
};
// Construct/destroy on a non-audio thread. One request may be in flight.
// submit/poll have no waits or heap allocation; caller is the sole render owner.
class PluginWorkerAudioClient {
    struct Impl;
 public:
    // Only while editing a stopped graph on the control thread. Each worker
    // continues its own shutdown after we release our side of the IPC handles.
    class GraphExitScope {
    public:
        GraphExitScope() noexcept;
        ~GraphExitScope();
        GraphExitScope(const GraphExitScope &)=delete;
        GraphExitScope &operator=(const GraphExitScope &)=delete;
        static std::size_t pending() noexcept;
    };
    enum class Result {Pending,Ready,Failed};
    enum class Failure {None,ProcessExit,TransportError,PluginError,Timeout};
    class Standby {
    public:
        explicit Standby(const std::filesystem::path &executable,bool waitUntilReady=false);
        ~Standby();
        // Only for a headless, isolated MIDI receiver adopted on the control thread.
        void deferInputExit() noexcept;
        bool available() const noexcept { return bool(impl_); }
        // Prepare a fresh child off the GUI thread, then transfer it to the control owner.
        void loadForInsert(const std::filesystem::path &plugin,double rate,const std::atomic<bool> &cancel);
        void loadPlugin(const std::filesystem::path &plugin,double rate,int index,const std::string &state,
                        const PluginLoadStop &cancel,std::string *inputOrigin=nullptr);
        // An editor-capable playback receiver inherits the GUI window sampled
        // by the caller. Input standbys and headless loads keep a null owner.
        void loadPlaybackPlugin(const std::filesystem::path &plugin,double rate,int index,const std::string &state,
                                const PluginLoadStop &cancel,std::string *inputOrigin,std::uintptr_t editorOwner);
        // Submit a small VST3 state to this child. The control owner still
        // constructs its client from the completed reply.
        bool beginVst3Load(const std::filesystem::path &plugin,double rate,int index,const std::string &state);
        Result pollVst3Load() noexcept;
    private:
        friend class PluginWorkerAudioClient;
        std::filesystem::path executable_;
        std::unique_ptr<Impl> impl_;
    };
    PluginWorkerAudioClient(const std::filesystem::path &executable,const std::filesystem::path &plugin,double rate=48000,int index=0,std::uint32_t timeoutMs=5000,const std::string &initialState={},Standby *standby=nullptr);
    ~PluginWorkerAudioClient();
    static void pollInputExits() noexcept;
    PluginWorkerAudioClient(const PluginWorkerAudioClient &)=delete;
    bool submit(const worker::Wire &request);
    bool submit(const worker::RenderRequest &request,const worker::RenderRequest *replaySuccessor=nullptr);
    struct ReplaySuccessor {
        float *stereo=nullptr;
        std::span<std::array<float,512>> outputBuses;
        unsigned frames=0; // Valid frames of the second reply.
        bool processed=false;
    };
    Result poll(float *stereo,std::uint32_t &activeNotes);
    // Dedicated bridge thread or offline render owner; bounded wait, never
    // call from a real-time device callback.
    // With outputBuses, the reply is copied directly to the caller's pages
    // instead of being stored for copyOutputBus().
    Result wait(float *stereo,std::uint32_t &activeNotes,std::uint32_t waitMs,worker::RestartNotification *restartReply=nullptr,
                std::span<std::array<float,512>> outputBuses={},ReplaySuccessor *replaySuccessor=nullptr);
    void publishRestart(worker::RestartNotification) noexcept;
    Failure failureReason() const; // Render-owner thread or while externally quiescent.
    IsolatedStartupTiming startupTiming() const noexcept;
    std::uint32_t audioSchedulingFlags() const; // Immutable initialization metadata.
    std::uint32_t workerProcessId() const; // Diagnostics; child created by this client.
    // Owner thread only, with rendering externally suspended; may wait and allocate.
    std::vector<PluginParameter> parameters();
    double setParameter(std::uint32_t id,double normalized);
    std::vector<PluginParameter> parameterSnapshot() const; // GUI; cached atomics only, no IPC.
    std::vector<PlaybackParameterValue> playbackParameterValues() const;
    std::vector<PluginParameter> displayParameters(bool processing,const KeepHiddenPluginParameter &keepHidden);
    std::vector<MidiParameterValue> pendingParameterValues() const; // Unacknowledged host edits at a stopped handoff.
    bool requestParameter(std::uint32_t,double,std::uint64_t serial); // GUI; publishes optimistic value until acknowledged.
    std::string saveProjectState(bool restarting=false,bool activateLatency=false);
    void beginProjectStateCapture(bool restarting,bool activateLatency=false);
    std::optional<std::string> pollProjectStateCapture(bool wait=false);
    std::string finishProjectStateCapture();
    std::optional<std::uint32_t> announcedRestartLatency() const;
    void loadProjectState(const std::string &state);
    void stopRemoteProcessing();
    void setOfflineRender(bool); // Owner thread, rendering externally suspended.
    bool supportsPedalPitchReserve() const;
    void preparePedalPitchReserve();
    void preparePitchOffline(unsigned);
    HostPitchStats pitchStats() const noexcept;
    const HostPitchVoices &pitchVoices() const noexcept; // Sole render owner.
    bool configureProjectMidiSource(unsigned,bool allDialects=false);
    PluginEditorOpenResult requestEditorOpen() noexcept; // GUI owner, independent of audio.
    PluginEditorOpenResult pollEditorOpen() noexcept;
    void cancelEditorOpen() noexcept;
    std::string_view editorOpenError() const noexcept;
    bool showEditor(); // Owner thread, rendering externally suspended.
    void setEditorAppearance(const PluginEditorAppearance &) noexcept;
    PluginPresetAction takePresetMenuRequest() noexcept;
    void hideEditor();
    bool editorVisible() const noexcept; // UI owner only.
    bool closeEditorWhileRendering();
    void deferEditorParameter(std::uint32_t);
    void setEditorReadGuard(std::uint32_t) noexcept;
    bool popPluginEdit(PluginEditEvent &); // Main-thread consumer.
    bool takePluginEditOverflow();
    bool takeStateDirty();
    bool takeRestartRequest(); // Coalesced notification; does not mean worker failure.
    bool restartPending() const noexcept;
    bool confirmReplayControls(std::uint32_t timeoutMs);
    bool deferredRestartPending() const noexcept;
    void allowDeferredClapRestart();
    unsigned renderedFrames() const noexcept;
    bool takeTailChange();
    bool refreshStoppedMetadata(bool keepPorts=false);
    bool parameterGestureActive(std::uint32_t id) const; // Render-owner thread.
    bool supportsParameterAutomation(std::uint32_t id) const; // Immutable preparation metadata.
    bool supportsLivePitch() const;
    bool usesGlobalPitchBendOnly() const;
    bool usesSharedMidiPitchBend() const;
    bool usesMidi2NotePitch() const;
    bool rasterToneNeedsPitchUpgrade() const;
    bool supportsMpeMasterPitch() const;
    bool reservesMpeDamperMembers() const;
    bool reservesMpeSostenutoMembers() const;
    bool defersMpeNoteOffForPedals() const;
    bool supportsMpeMasterExpression(bool brightness) const;
    bool supportsPressure() const;
    bool supportsBrightness() const;
    bool supportsNotePan() const;
    bool midiMetadataValid() const; // Persistent gate until exclusive refresh/state restore.
    std::optional<MpeOutputConfig> mpeOutputConfiguration() const;
    bool configureMpeOutput(MpeOutputConfig);
    MidiCCCapabilities midiCCCapabilities() const;
    bool midiSysExTransportSupported() const;
    MidiProgramCapabilities midiProgramCapabilities() const;
    std::optional<MidiParameterMap> midiParameterMap() const;
    void refreshMidiParameterMap(); // Non-audio owner; adopt restored preset as baseline.
    std::uint32_t midiNoteChannelMask() const;
    std::uint32_t latencyFrames() const;
    std::optional<std::uint32_t> tailFrames() const;
    const std::vector<PluginOutputBus> &outputBusInfo() const; // Immutable preparation metadata.
    std::span<const PluginAudioConfiguration> audioConfigurations() const;
    std::optional<std::uint32_t> audioConfiguration() const;
    const std::vector<PluginInputBus> &inputBusInfo() const; // Immutable after construction.
    std::vector<PluginOutputBus> portInfoWithNames(bool input) const; // GUI metadata; never waits for the worker.
    bool copyOutputBus(std::size_t bus,float *stereo,int frames) const; // Last successful result, no rendering.

 private:
    explicit PluginWorkerAudioClient(std::unique_ptr<Impl> impl) noexcept;
    void finishStartup(const std::wstring &extension,const std::string &initialState,bool inlineState);
    template<class Request> bool submitBlock(const Request &,const worker::RenderRequest *replaySuccessor=nullptr);
    std::unique_ptr<Impl> impl_;
};
void probePluginWorkerExpressionBurst(const std::filesystem::path &executable,const std::filesystem::path &plugin);
void probePluginWorkerMainStall(const std::filesystem::path &executable,const std::filesystem::path &plugin);
void probePluginWorkerAsync(const std::filesystem::path &executable,const std::filesystem::path &plugin,bool expectCrash=false,bool verifyBuses=false,bool verifyControls=false);
void probePluginWorkerRoundTrip(const std::filesystem::path &executable,const std::filesystem::path &plugin,bool exact=false,int noteKey=69);
void probePluginWorkerTimeout(const std::filesystem::path &executable,const std::filesystem::path &plugin);
int runPluginWorkerParentWait(const std::filesystem::path &event);
void probePluginWorkerOrphan(const std::filesystem::path &executable,const std::filesystem::path &plugin);
int runPluginWorker(const std::filesystem::path &mapping);
void probePluginWorker(const std::filesystem::path &executable,const std::filesystem::path &plugin,bool expectCrash=false,bool verifyParameters=false,bool verifyState=false);
}
