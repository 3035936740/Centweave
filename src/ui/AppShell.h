#include "project/RecoveryWriter.h"
#include "project/ResourceRelink.h"
#include "project/AudioMastering.h"
#include "project/Export.h"
#include "plugins/MainThreadTasks.h"
#include "plugins/PluginProgramPreset.h"
// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include "core/AssetLibrary.h"
#include "analysis/Spectrum.h"
#include "analysis/SpectralResynthesis.h"
#include "core/Localization.h"
#include "core/Model.h"
#include "core/NoteTimeIndex.h"
#include "core/NotePreviewIndex.h"
#include "ui/NotePreviewGeometry.h"
#include "core/MidiTakeRecorder.h"
#include "core/MidiControlTake.h"
#include "core/MidiControlInput.h"
#include "core/MidiSysExInbox.h"
#include "core/MidiLoopRecording.h"
#include "core/PluginAutomationTake.h"
#include "core/EqAutomationTarget.h"
#include "engine/AudioEngine.h"
#include "plugins/PluginInputSessionCache.h"
#include "engine/PlaybackCompiler.h"
#include "engine/AudioRecorder.h"
#include "engine/AudioInputBridge.h"
#include "engine/LatencyCalibration.h"
#include "engine/LatencyProfile.h"
#include "engine/RecordingRecovery.h"
#include "gui/Gui.h"
#include "platform/FileDialogs.h"
#include "platform/MiniaudioBackend.h"
#include "platform/MidiInputPort.h"
#include "ui/Form.h"
#include <array>
#include <filesystem>
#include <functional>
#include <future>
#include <iosfwd>
#include <map>
#include <unordered_set>
namespace cw {
// Application controller and FL-style workspace. Logic methods are shared by all
// panels; panels draw with the software interface toolkit in src/gui.
class AppShell {
    friend struct UiTests;
    bool headlessAudio_ = false;
    int additivePartialIndex_=0;
    std::string rasterSfxChannel_;
    std::vector<std::pair<std::string,std::string>> rasterSfxChoices_;
    Language language_ = Language::Chinese;
    bool light_ = false;
    const char *L(const char *s) const {
        return localized(s, language_);
    }
    gui::Gui *g_ = nullptr;
    gui::Gui &g() {return *g_;}
    // ---------------------------------------------------------------- workspace
    struct PanelWindow {
        gui::Rect rect{};
        bool open = true;
    };
    PanelWindow playlistWin_, rollWin_{{}, false}, rackWin_, mixerWin_;
    gui::Rect workspace_{}, lastWorkspace_{};
    bool browserVisible_ = true;
    float browserWidth_ = 240, browserScroll_ = 0, rackScroll_ = 0, mixerScroll_ = 0;
    bool previewCulling_ = true; // Diagnostic comparison with the uncropped preview.
    NoteTimeIndex rollTimeIndex_;
    NotePreviewGeometry rackPreviewGeometry_;
    NotePreviewIndex rackPreviewIndex_;
    std::map<std::string, gui::Rect> dialogRects_;
    gui::Rect &dialogRect(const std::string &key, float width, float height);
    std::map<std::string, float> dialogContent_;
    std::map<std::string, float> dialogScroll_;
    // Floating dialog with a scrollable form body; height 0 fits the content.
    std::optional<Form> dialog(const char *key, const char *title, bool &open, float width, float height = 0);
    void endDialog(const char *key, std::optional<Form> &form, float height = 0);
    void layoutWindows(bool force);
    void showPlaylist();
    void showPianoRoll();
    void menuBar(gui::Rect r);
    void toolbar(gui::Rect r);
    void statusBar(gui::Rect r);
    void shortcuts();
    void channelRack();
    void channelSettings(Form &form, bool busy);
    void channelSettingsPanel();
    void selectChannel(std::size_t index);
    bool channelSettingsOpen_ = false, noteInspectorOpen_ = false;
    void noteInspectorPanel();
    void midiEventPanel();
    bool editMidiEvents(const std::function<void(Pattern &)> &);
    bool midiEventsOpen_=false;
    int midiEventPage_=0;
    bool midiEventSysExView_=false;
    std::string midiEventSelected_,midiEventError_,midiEventDraftPattern_;
    std::optional<MidiControlEvent> midiEventDraft_;
    void tuningPanel();
    void aboutPanel();
    void exportPanel();
    void meterPanel();
    std::string toolbarMessage() const;
    // ---------------------------------------------------------------- file dialogs
    struct FileRequest {
        FileDialogKind kind = FileDialogKind::AudioFile;
        std::function<void(const std::filesystem::path &)> done;
    };
    std::optional<FileRequest> fileRequest_;
    // Platform chooser is injectable so headless UI tests never open OS windows.
    std::function<std::optional<std::filesystem::path>(FileDialogKind)> fileChooser_ = nativeFileDialog;
    std::filesystem::path fileDirectory_;
    std::optional<std::filesystem::path> fileOverwrite_;
    std::vector<std::filesystem::directory_entry> fileEntries_;
    std::string fileName_, fileError_;
    float fileScroll_ = 0;
    int fileSelection_ = -1;
    void requestFile(FileDialogKind kind, std::function<void(const std::filesystem::path &)> done);
    void refreshFileDialog();
    void fileDialogPanel();

    std::unordered_set<std::string> effectiveNoteSelection() const {
        auto ids=noteSelection_;
        if(ids.empty() && !selected_.empty()) ids.insert(selected_);
        return ids;
    }
    void deleteInstrumentTrack(std::size_t index);
    void addChannel(const std::string &kind);
    bool expressionEditorOpen_=false;
    int expressionType_=0,expressionPoint_=-1;
    double expressionBeat_=0,expressionValue_=0,expressionScale_=1,expressionPitchRange_=1200,expressionDragSpan_=1;
    std::string expressionNoteId_;
    std::optional<Document> expressionBefore_;
    void expressionEditorPanel();
    void finishExpressionEdit();
    void applyTheme();
    void savePreferences();
    void audioSettingsPanel();
    void openAudioSettings();
    void midiPanel();
    void openMidiPanel();
    void refreshMidiDevices();
    void updateMidiDeviceLists(std::vector<MidiDevice> inputs
#ifdef _WIN32
                               ,std::vector<MidiDevice> outputs
#endif
    );
    bool midiPanelOpen_ = false;
    void quantizePanel();
    void transposePanel();
    void velocityAdjustPanel();
    void duplicateSelectedNotes();
    void noteTimeTransformPanel();
    void openQuantize();
    bool transposeOpen_=false,velocityAdjustOpen_=false,noteTimeOpen_=false;
    Beat noteTimeOrigin_;
    double noteTimeStart_=0;
    int noteTimeNumerator_=1,noteTimeDenominator_=1;
    bool noteTimeScaleGlide_=true,noteTimeShown_=false;
    int velocityAdjustMode_=0;
    double velocityAdjustPercent_=75;
    int transposeSemitones_=0;
    double transposeCents_=0;
    int quantizeDivision_=16;
    bool quantizeStarts_=true,quantizeLengths_=false,quantizePopupOpen_=false;
    float quantizeStrength_=100,quantizeSwing_=0;
    void midiTick();
    void startMidiRecording();
    void finishMidiRecording(bool keep);
    void midiRecordingPanel();
    bool midiLoopNeedsFullHistory() const;
    void updateMidiLoopPlayback();
    void settleMidiLoopPublication();
    double midiRecordingBeat() const;
    std::unique_ptr<MidiTakeRecorder> midiTake_;
    std::unique_ptr<MidiControlTake> midiControlTake_;
    std::optional<Pattern::PluginInputState> midiTakeInputState_;
    MidiControlInput midiControlInput_;
    PluginInputSessionCache midiInputHistory_;
    bool midiInputHistoryEnabled_=true;
    std::uint64_t midiInputProject_=1;
    std::string midiInputOwner(const std::string &id)const{return std::to_string(midiInputProject_)+":"+id;}
    enum class MidiDrain {Immediate, Poll, FinishTake};
    bool retainMidiInputHistory(MidiDrain mode=MidiDrain::Immediate);
    void replaceMidiInput(std::unique_ptr<MidiInputPort>,std::string name={},std::string deviceInterface={});
    std::uint64_t midiRecordFrame_ = 0;
    int midiTakeAdvanceMs_=0;
    int midiCountInBars_=0;
    std::optional<MidiLoopRecording> midiLoop_;
    std::string midiLoopPattern_,midiLoopClip_;
    std::uint64_t midiLoopRevision_=0,midiLoopPublishedRevision_=UINT64_MAX;
    double midiLoopPublishedEnd_=-1;
    std::shared_ptr<const Document> midiLoopPlaybackDocument_;
    struct PendingMidiLoopPublication {
        std::shared_ptr<const Document> document;
        std::shared_ptr<LoopPlaybackPublication> receipt;
        std::uint64_t generation,revision;
        double end;
    };
    std::optional<PendingMidiLoopPublication> pendingMidiLoopPublication_;
    bool metronome_=false;

    void handleMidi(std::uint32_t,std::uint64_t timestampNs=0,bool audioRouted=false,
                    std::uint64_t inputOrder=0,bool capture=true,std::optional<std::int64_t> resolvedFrame={});
    void drainMidiInput(MidiDrain mode=MidiDrain::Immediate);
    bool midiTakeTimingLoss_=false;
    std::chrono::steady_clock::time_point midiClockWaitUntil_{};
    void appendMidiSysExToInbox(const MidiSysExMessage &);
    void collectMidiSysExErrors(MidiInputPort *port=nullptr);
    std::optional<double> midiCaptureBeat(std::uint64_t, std::optional<std::int64_t> resolvedFrame={}) const;
    bool midiDraining_=false,midiRecordSysEx_=false,midiTakeSysEx_=false,midiTakeSysExLoss_=false;
    MidiInputPort *midiPendingPort_=nullptr;
    std::optional<MidiStampedMessage> midiPendingShort_;
    std::optional<MidiSysExMessage> midiPendingSysEx_;
    void detachMidiAudio(bool drain=true,MidiDrain mode=MidiDrain::Immediate);
    void refreshMidiAudio();
    AudioEngine *midiAudioEngine_=nullptr;
    std::array<double,128> midiAudioKeys_{};
    std::size_t midiAudioChannel_=0;
    std::string midiAudioTrack_;
    std::uint64_t midiAudioEpoch_=0,midiAudioGeneration_=0;
    bool midiRouteChanging_=false;
    void releaseMidiNotes(bool resetControllers=false);
    void primeMidiControls(AudioEngine &,std::size_t); // Device must be stopped.
    void prepareKeyboardAudition();
    std::unique_ptr<MidiInputPort> midiInput_;
    MidiPerformance midiPerformance_;
    std::vector<MidiDevice> midiDevices_;
    int midiDeviceIndex_ = -1;
    bool midiDevicesEnumerated_=false;
    static constexpr int midiRecordingAdvanceLimitMs_=250;
    std::map<std::string,int> midiRecordingAdvances_;
    static std::map<std::string,int> readMidiRecordingAdvances(std::istream &,bool requireComplete=false);
    std::string midiRecordingProfileKey(std::string_view name,std::string_view deviceInterface) const;
    int midiRecordingAdvance(std::string_view name,std::string_view deviceInterface={}) const;
    void saveMidiRecordingAdvance(const std::string &name,int milliseconds,std::string_view deviceInterface={});
    std::pair<std::string_view,std::string_view> midiOffsetProfile() const noexcept;
#ifdef _WIN32
    std::vector<MidiDevice> midiLoopbackOutputs_;
    int midiLoopbackInputIndex_=-1,midiLoopbackOutputIndex_=-1;
    bool midiLoopbackInputConflicts(const MidiDevice &) const noexcept;
    bool canMeasureMidiLoopback() const noexcept;
    std::future<MidiLoopbackTiming> midiLoopbackFuture_;
    std::optional<MidiLoopbackTiming> midiLoopbackTiming_;
#endif
    bool midiMain_ = false, midiOutputFailed_ = false;
    std::size_t midiChannel_ = 0;
    double midiLastHz_ = 0;
    unsigned midiLastKey_ = 0;
    std::string midiTarget_, midiError_, midiConnectedName_, midiConnectedInterface_;
    bool midiHistoryQuarantined_=false; // Raw device history retained, detached from playback until reconnect.
    MidiSysExInbox midiSysExInbox_;
    std::string midiSysExError_;
    unsigned midiSysExInputErrors_=0;

    void recordingPanel();
    void openRecording();
    void inputMonitoringPanel();
    void inputMonitorControls(Form &form);
    void startInputSession(AudioRecorder *,bool song,bool start=true);
    void closeInputSession();
    void latencyCalibrationPanel();
    void startLatencyCalibration();
    void finishLatencyCalibration();
    void resumeLatencyMonitoring();
    void stopLatencyCalibration();
    void cancelLatencyCalibration(); // Callback already stopped.
    std::optional<LatencyDeviceKey> preparedLatencyDeviceKey() const;
    LatencyDeviceKey latencyDeviceKey() const;
    void applyLatencyProfile(bool measured);
    LatencyProfiles latencyProfiles_;
    std::optional<LatencyMeasurement> latencyMeasurement_;
    LatencyDeviceKey latencyMeasurementKey_;
    std::optional<LatencyDeviceKey> latencyManualKey_;
    std::unique_ptr<LatencyCalibration> latencyProbe_;
    std::future<LatencyMeasurement> latencyFuture_;
    bool latencyPanelOpen_=false,latencyReturnInput_=false,latencyDiscardAnalysis_=false;
    int latencyChannel_=1,latencyOutput_=0,latencyManualFrames_=0;
    bool latencyDriftMode_=false;
    std::string latencyError_;
    void importRecordedTake(const std::filesystem::path &,double fallbackBeat);
    std::unique_ptr<AudioInputBridge> headlessInput_;
    bool inputPanelOpen_=false,inputSession_=false,inputRunning_=false,monitorEnabled_=false,recordingReturnInput_=false;
    int monitorRoute_=0;
    double monitorDb_=-12;
    std::string inputError_;
    bool recordingDeviceInterrupted() const;
    void finishRecording(bool immediate=false,bool deviceInterrupted=false);
    void confirmRecordingAdded(const std::filesystem::path &wav);
    void importLoopRecordedTake(const std::filesystem::path &,const RecordingLoopOrigin &,unsigned,std::int64_t,const std::filesystem::path &);
    void importPunchRecordedTake(const std::filesystem::path &,const RecordingPunchOrigin &,unsigned,std::int64_t,std::span<const std::uint64_t>,const std::filesystem::path &);
    void recordingRecoveryPanel();
    void refreshRecordingRecovery(bool autoOpen=false);
    void startRecordingRecovery();
    void addRecoveredRecording();
    struct RecordingRecoveryJob {RecordingScan scan;std::optional<RecoveredRecording> recovered;};
    std::future<RecordingRecoveryJob> recordingRecoveryFuture_;
    std::shared_ptr<std::atomic<bool>> recordingRecoveryCancel_;
    std::vector<RecordingTake> recordingRecoveryRows_;
    std::optional<RecoveredRecording> recoveredRecording_;
    int recordingRecoveryRow_=-1;
    bool recordingRecoveryOpen_=false,recordingRecoveryAutoOpen_=false,recordingRecoveryTruncated_=false;
    std::string recordingRecoveryError_;
    std::filesystem::path recoveredJournal_;
    float recordingRecoveryScroll_ = 0;
    std::unique_ptr<AudioRecorder> recorder_;
    std::unique_ptr<MiniaudioCapture> captureDevice_;
    struct RecordingResult { std::uint64_t frames=0, dropped=0, paddedInput=0; std::string error;bool cancelledBeforePunch=false;
        std::uint64_t captureDiscontinuities=0;
        std::optional<std::uint64_t> captureGapFrames;
        unsigned captureNativeRate=0;
     };
    std::future<RecordingResult> recordingFuture_;
    RecordingResult recordingResult_;
    bool recordingPartial_ = false;
    std::filesystem::path recordingPath_;
    std::vector<AudioOutputDevice> inputDevices_;
    std::string inputId_, recordingError_;
    unsigned recordingRate_ = 48000;
    int recordingChannels_ = 1, recordingSeconds_ = 120;
    double recordingBeat_ = 0;
    bool recordingOpen_ = false;
    bool recordingAccompaniment_ = false;
    bool recordingPlayback_ = false,recordingPostroll_=false;
    std::uint64_t recordingPostrollFrames_=0; // Frozen at take start, including if the input device is lost.
    bool recordingPunchEnabled_=false,recordingPunchActive_=false;
    void compPanel();void compEditor(Form &);void newCompFromTakes();void newCompFromFile(const std::filesystem::path &);void startCompRender();void applyReadyComp();void loadCompWaveform(const CompTake &);
    bool compOpen_=false,compDragging_=false;std::string compSelected_,compDragTake_,compError_;
    int compSection_=0,compTake_=0;float compScroll_=0;double compSplitSeconds_=0;
    std::uint64_t compDragFrame_=0;
    struct CompJob {AudioComp recipe;std::filesystem::path output;};
    std::optional<CompJob> compReady_;
    std::future<CompJob> compFuture_;std::shared_ptr<std::atomic<bool>> compCancel_;std::shared_ptr<std::atomic<float>> compProgress_;
    struct CompWave {CompTake take;std::vector<float> peaks;};
    std::future<CompWave> compWaveFuture_;std::shared_ptr<std::atomic<bool>> compWaveCancel_;std::optional<CompWave> compWave_;
    bool recordingLoopEnabled_=false,recordingManualPunchEnabled_=false;
    std::optional<RecordingLoopOrigin> recordingLoop_;
    double punchInBeat_=0,punchOutBeat_=4;
    void loadAudioSettings();
    AudioDeviceSettings audioSettings_, audioDraft_;
#ifdef _WIN32
    bool isolatePlugins_=true, isolatePluginsDraft_=true;
#else
    bool isolatePlugins_=false, isolatePluginsDraft_=false;
#endif
    bool protectDirectVst3Playback_=false,protectDirectVst3PlaybackDraft_=false;
    bool coverDirectVst3OpeningRestarts_=false,coverDirectVst3OpeningRestartsDraft_=false;
    std::uint32_t directVst3ProtectionFrames_=directVst3PlaybackProtectionFrames;
    std::uint32_t directVst3ProtectionFramesDraft_=directVst3PlaybackProtectionFrames;
    void prepareMainAudio(double rate,std::uint32_t bridgeFrames);
    std::filesystem::path pluginWorkerExecutable(bool force=false) const;
    bool openPluginEditor(IInstrument *);
    void handlePluginFailure();
    void reloadPlugins();
    bool pluginFailure_=false,nativeMidiFailure_=false;
    std::vector<AudioOutputDevice> audioOutputs_;
    std::string audioError_;
    bool audioSettingsOpen_ = false;
    Document document_;
    History history_;
    NativeSourceStaging nativeSourceStaging_;
    AudioEngine engine_, auditionEngine_;
    unsigned pluginRestartRecoveries_=0;
    PluginRestartRequests recoveredPluginRestarts_;
    std::array<std::uint64_t,32> sourceRestartReadyAt_{},sourceRestartRecoveredAt_{};
    std::array<std::array<std::uint64_t,8>,33> insertRestartReadyAt_{},insertRestartRecoveredAt_{};
    PluginRestartRequests quiescingPluginRestart_;
    bool quiescingInsertRequiresChange_=false;
    std::string quiescingInsertSnapshot_;
    PluginRestartRequests deferredPluginRestarts_; // Suspended plugins waiting for the audio handoff.
    bool liveSourceRestartPending_=false;
    AudioEngine::SourceRestartTiming *sourceRestartTiming_=nullptr;
    std::span<AudioEngine::SourceRestartTiming> sourceRestartTimings_;
    bool recoveringPluginRestart_=false;
    struct RestartResumePoint { std::uint64_t frame; double rate, beat, secondsAtBeat; };
    std::optional<RestartResumePoint> restartResumePoint_;
    std::unique_ptr<MiniaudioBackend> device_, auditionDevice_;
    std::filesystem::path base_, user_;
    RecoveryWriter recoveryWriter_;
    std::string projectPath_, sfPath_;
    std::unordered_set<std::string> noteSelection_;
    std::vector<Note> noteClipboard_;
    bool selecting_ = false, velocityDragging_ = false, rollPanning_ = false;
    float selectX_ = 0, selectY_ = 0;
    Document velocityBefore_;
    std::string status_ = "Ready. Draw between the keys.", selected_;
    bool playing_ = false, loop_ = false, frequency_ = false, about_ = false, dragging_ = false,
         resizing_ = false;
    Document dragBefore_;
    Beat dragStart_, dragDuration_;
    double dragHz_ = 440;
    float dragX_ = 0, dragY_ = 0;
    float lowMidi_ = 59.5f, highMidi_ = 76.5f, beatWidth_ = 100, firstBeat_ = 0;
    float playlistBeatWidth_ = 36, playlistFirstBeat_ = 0;
    int rollTool_ = 0; // 0 draw, 1 paint, 2 delete, 3 select
    bool painting_ = false, erasing_ = false;
    double paintNext_ = 0;
    Document eraseBefore_;
    double harmonicRoot_ = 110, seekBeat_ = 0, lastNoteLength_ = 1;
    int snapDivision_ = 16, meterNumerator_ = 4, meterDenominator_ = 4;
    std::optional<double> playbackAnchor_;
    void setPlaybackCursor(double);
    void stopAtPlaybackAnchor();
    void rememberStoppedPlayback(std::uint64_t frame,double rate,const Document &rendered);
    void saveProjectAs();
    void openProject();
    void collectResources();
    void startExport(const std::filesystem::path &path);
    void pollExport();
    MainThreadTasks pluginMainTasks_;
    std::future<std::string> exportFuture_;
    struct PartStretchJob {std::shared_ptr<const Document> snapshot;std::string clipId;double beats=0;std::filesystem::path output;};
    std::optional<PartStretchJob> partStretchJob_;
    double partStretchRatio_=1;
    std::atomic<float> partStretchProgress_{0};
    void startPartStretch(const std::string &,double beats);
    std::atomic<bool> exportCancel_{false};
    bool collectingResources_ = false;
    struct ResourceJobResult {
        std::vector<ProjectResource> rows;
        ResourceSearchResult search;
        std::vector<ResourceRelinkPlan> plans;
    };
    enum class ResourceJob {None,Audit,Search,Validate};
    ResourceJob resourceJob_=ResourceJob::None;
    std::future<ResourceJobResult> resourceFuture_;
    std::shared_ptr<std::atomic<bool>> resourceCancel_;
    std::uint64_t resourceEpoch_=0,resourceJobEpoch_=0;
    bool resourceOpen_=false,resourceAutoOpen_=false,resourceAuditPending_=false,resourceAllUses_=true;
    int resourceRow_=-1;
    std::vector<ProjectResource> resourceRows_;
    ResourceSearchResult resourceSearch_;
    std::vector<ResourceRelinkPlan> resourcePlans_;
    std::string resourceReplacement_;
    std::string resourceError_,resourceNotice_;
    float resourceScroll_ = 0;
    void refreshResources(bool autoOpen=false);
    void startResourceSearch(const std::filesystem::path &);
    void startResourceValidation();
    void applyReadyResources();
    void resourcePanel();
    int exportRateIndex_ = 1;
    int exportEncodingIndex_ = 0;
    AudioMasteringOptions exportMastering_;
    AudioMasteringReport exportMasteringReport_;
    MidiExportReport exportMidiReport_;
    void exportMasteringControls(Form &form);
    void appendMasteringResult();
    double exportTailSeconds_ = 3;
    bool exportAutomaticTail_ = false;
    bool exportAudibleMidiPreRoll_ = false;
    double exportSilenceDb_ = -100, exportSilenceSeconds_ = .5;
    bool exportSettingsOpen_ = false;
    bool pluginStateUnsaved_ = false;
    std::optional<Document> savedDocument_;
    bool documentUnsaved_ = true;
    bool hasUnsavedChanges() const {return documentUnsaved_ || pluginStateUnsaved_;}
    void refreshSaveState() {documentUnsaved_ = !savedDocument_ || !(document_ == *savedDocument_);}
    enum class ProjectAction {None, Close, New, Demo, Open};
    enum class SaveChoice {Save, Discard, Cancel};
    ProjectAction pendingProjectAction_ = ProjectAction::None;
    std::filesystem::path pendingProjectPath_;
    bool pendingProjectPopup_ = false, closeApproved_ = false;
    void requestProjectAction(ProjectAction, const std::filesystem::path & = {});
    void completeProjectAction();
    void resolveProjectAction(SaveChoice, const std::filesystem::path & = {});
    void projectGuardPanel();
    void saveTo(const std::filesystem::path &);
    void capturePluginStates();
    void ensurePluginPreview();
    void applyPluginProgram(unsigned midiChannel,unsigned program,std::optional<std::array<unsigned,2>> bank = {});
    bool canSelectPluginProgramDuringPlayback() const;
    void applyPluginMpeOutput(MpeOutputConfig);
    void applyPluginAudioConfiguration(std::uint32_t);
    std::string mpeDraftChannel_,mpeDraftState_;
    MpeOutputConfig mpeDraft_,mpeSaved_;
    struct PendingProgramSelection {
        Channel source;std::filesystem::path base;std::string project;bool isolated=false,cancelling=false;
        std::optional<std::uint64_t> playbackGeneration;
        std::unique_ptr<PluginPresetPreparationJob> job;
    };
    std::unique_ptr<PendingProgramSelection> pendingProgramSelection_;
    void pollPluginProgramSelection();
    bool enginePreviewing_ = false;
    std::shared_ptr<const Document> preparedDocument_;
    PlaybackCompiler playbackCompiler_;
    std::string playbackCompileError_;
    std::unique_ptr<PlaybackCompiler::Result> playbackReady_;
    bool queuedPluginRoutesOnly_=false;
    bool sourceHandoffQueued_=false;
    static bool differsOnlyByPluginRoutes(const Document &prepared,const Document &draft);
    std::uint64_t playbackCompileTicket_=0;
    bool playbackRecompilePending_=false;
    struct TimedPlayback {
        std::shared_ptr<Sf2PreparedRestore> packet;
        std::shared_ptr<const Document> before,after;
        std::uint64_t generation=0;
    };
    std::optional<TimedPlayback> timedPlayback_;
    struct PendingSourceReplay {
        std::shared_ptr<const Document> before,after;
        std::uint64_t generation=0;
        std::shared_ptr<LoopPlaybackPublication> loopPublication;
        bool midiEventsOnly=false;
        bool loopSourceEdit=false;
        bool rescheduleAfterRestart=false;
        bool tempoMapOnly=false;
    };
    std::optional<PendingSourceReplay> pendingSourceReplay_;
    unsigned sourceReplayRetries_=0;
    bool timedPlaybackWaitClock_=false;
    unsigned timedPlaybackRetries_=0;
    void settleTimedPlayback(bool report=true);
    bool recoverTimedPlaybackRejection();
    double playbackLoopEnd_=-1,midiLoopRequestedEnd_=-1;
    std::uint64_t playbackLoopRevision_=0,midiLoopRequestedRevision_=UINT64_MAX;
    void cancelPlaybackCompilation(bool keepTimelinePublication=false);
    void settleStoppedPlaybackPublication();
    void pollPlaybackCompilation();
    void addPlugin();
    void addPluginFromPath(const std::filesystem::path &);
    void replacePluginFromPath(const std::filesystem::path &);
    void preserveRetiredSourceStates();
    void pluginPanel(Form &form);
    void startPluginAutomationTake(std::size_t effectBus=SIZE_MAX,std::size_t effectSlot=SIZE_MAX);
    void captureEffectAutomation(std::size_t bus,std::size_t slot,PluginEditKind kind,std::uint32_t id,double value=0);
    void setTakeParameterRead(std::uint32_t id,bool enabled);
    void releaseTakeTimelineRead();
    void startEqAutomationTake(std::size_t bus);
    void captureEqAutomation(EqAutomationTarget target,PluginEditKind kind,double value=0);
    std::size_t eqTakeBus_=SIZE_MAX;
    std::array<double,9> eqTakeValues_{};
    std::size_t pluginTakeBus_=SIZE_MAX,pluginTakeSlot_=SIZE_MAX;
    void pluginAutomationTick();
    bool forwardPluginInputParameter(std::size_t channel,std::uint32_t id,double value,std::uint64_t timestampNs=0);
    bool pluginRecordOutput_=false,pluginTakeOutput_=false,pluginTakeTimelineCleared_=false;
    std::uint64_t pluginTakeStartFrame_=0;
    mutable std::uint64_t pluginTakeClockGroup_=0,pluginTakeClockStamp_=0;
    mutable std::int64_t pluginTakeClockFrame_=-1;
    std::uint32_t pluginTakeLatency_=0;
    double pluginTakeBeatAt(std::uint64_t frame) const;
    std::int64_t pluginTakeEventFrame(const PluginEditEvent &,bool vst3) const;
    void finishPluginAutomationTake(bool keep);
    void capturePluginAutomation(std::size_t channel, PluginEditKind kind, std::uint32_t id, double value=0);
    std::unique_ptr<PluginAutomationTake> pluginTake_;
    std::unique_ptr<LoopPlaybackPreview> pluginLoopPreview_,playlistLoopPreview_;
    void clearPlaylistLoopPreviewStopped();
    std::shared_ptr<const Document> pluginLoopBaseline_;
    std::optional<double> pluginLoopPreviewEnd_;
    bool pluginLoopFinalizing_=false;
    std::array<std::array<std::uint64_t,8>,33> effectFeedbackCutoff_{};
    void closeEffectFeedbackWindow() noexcept;
    void pollPluginLoopPreview();
    void clearPluginLoopPreviewStopped();
    double pluginAutomationBeat() const;
    std::size_t pluginTakeChannel_=0;
    int pluginWriteMode_=0;
    int pluginProgramChannel_=1,pluginProgramNumber_=1; // Display is one-based.
    bool pluginSelectBank_=false;
    int pluginBankMsb_=0,pluginBankLsb_=0; // MIDI Bank Select bytes are zero-based.
    std::vector<std::uint32_t> pluginTakeParameters_;
    bool harmonics_ = false;
    bool showNoteLabels_ = true;
    bool rollPitchCache_=true; // Benchmark can disable for same-build comparison.
    bool flatNames_ = true;
    void restoreHistory(bool redo);
    enum class StopReason { Normal, PluginRestart };
    void stop(std::uint64_t *stoppedFrame=nullptr, StopReason reason=StopReason::Normal,
              std::vector<ProgramRestartEdits> *restartEdits=nullptr);
    void play(int countInBars=0,std::span<const ProgramRestartEdits> restartEdits={});
    void pause();
    void toggleTransport();
    void roll();
    void rollEditor(gui::Rect area);
    void finishRollNoteDrag();
    void finishRollVelocityDrag();
    void finishRollErase();
    PatternPitchGrid &patternPitchGrid(const std::string &patternId);
    void exportTuningFile(const std::filesystem::path &, const std::string &patternId = {});
    void importTuningFile(const std::filesystem::path &, const std::string &patternId = {});
    void auditionKey(int);
    std::string scaleEditorText_;
    std::string scaleEditorError_, scaleEditorPatternId_, scaleRootPatternId_;
    bool tuningOpen_ = false, scaleEditorOpen_ = false, scaleRootOpen_ = false;
    bool tuningPatternScope_ = false;
    int scaleRootClass_=0,scaleRootOctave_=4;
    double scaleRootOffset_=0;
    float tuningScroll_ = 0;
    void playlist();
    void playlistEditor(gui::Rect area);
    void tempoPanel();
    bool tempoOpen_ = false;
    const Document &renderedTimeline() const noexcept;
    double playbackBeat() const;
    double tempoEdit_ = 120, tempoEditBeat_ = 0;
    void automationPanel(gui::Rect area);
    void finishAutomationDrag();
    bool automationVisible_ = false, automationDragging_ = false;
    bool automationTransformOpen_ = false;
    int automationParameter_ = 0;
    std::uint32_t automationPluginId_=0;
    std::string automationEffectId_;
    void selectEffectAutomation(const std::string &,std::uint32_t,double);
    EqAutomationTarget automationEq_{0,1,EqParameter::GainDb};
    void selectEqAutomation(EqAutomationTarget target);
    std::string automationPoint_;
    Document automationBefore_;
    double automationPreview_=0;
    std::optional<AutomationLane> automationClipboard_;
    Beat automationTransformOrigin_;
    double automationTransformStart_=0;
    int automationTransformNumerator_=1,automationTransformDenominator_=1;
    void importAudioClip(const std::filesystem::path &, double, int,double sourceOffsetSeconds=0);
    void importAudioClips(std::span<const std::filesystem::path>, double, double sourceOffsetSeconds=0,
                          bool recordedTake=false);
    double playlistBeatAt(float x, std::optional<bool> bypassSnap = {}) const;
    void finishPlaylistRangeDrag();
    void finishPlaylistClipDrag();
    bool rangeDragging_ = false;
    struct LoopRangeActivation {
        std::uint64_t token;
        bool explicitRange;
        Beat start,end;
        bool targets(const Document &d) const {return d.loopRange==explicitRange && d.loopStart==start && d.loopEnd==end;}
    };
    std::optional<LoopRangeActivation> loopRangeActivation_;
    void clearLoopRangeActivation();
    void toggleLoop();
    struct PlaylistLoopRange {Beat start,end;};
    double rangeAnchor_ = 0;
    PlaylistLoopRange rangeDraft_;
    std::optional<PlaylistLoopRange> nextRecordingLoopRange_;
    std::optional<std::pair<double,double>> nextRecordingLoopEditor_;
    bool recordingOwnsTimeline() const noexcept;
    void queueRecordingLoopRange(PlaylistLoopRange);
    void applyQueuedRecordingLoopRange();
    void commitPlaylistLoopRange(PlaylistLoopRange);
    void recordingLoopRangeControls(Form &);
    bool playlistVisible_ = true;
    std::size_t patternIndex_ = 0;
    int trackOffset_ = 0;
    std::string clipSelection_;
    bool partPropertiesOpen_ = false;
    bool clipDragging_ = false, clipResizing_ = false;
    double clipDragStart_ = 0, clipDragLength_ = 8;
    float clipDragX_ = 0, clipDragY_ = 0;
    int clipDragRow_ = 0;
    Document clipBefore_;
    void inspector(Form &form);
    void browser(gui::Rect area);
    void mixerPanel();
    void mixerInsertPanel(gui::Rect area);
    void refreshBrowser();
    void useAsset(const std::filesystem::path &, std::optional<std::size_t>);
    bool assetDropTarget(gui::Rect r, std::optional<std::size_t>); // Consumed: caller must stop using old document references.
    void previewAsset(const std::filesystem::path &,bool fullLength=false);
    void keyboardOn(double);
    void keyboardOff();
    std::filesystem::path browserDirectory_, selectedAsset_;
    std::vector<AssetEntry> browserEntries_;
    std::string browserPath_, browserSearch_, browserError_;
    std::optional<Document> mixBefore_;
    bool paused_ = false, keyboardMain_ = false;
    bool autoPreview_ = true, mixerDetails_ = false, auditioning_ = false, mixEdited_ = false;
    int browserTab_ = 0, activeKey_ = -1, mixerSelection_ = 0;
    std::string auditionChannel_;
    std::uint64_t keyboardId_ = 0, previewCounter_ = 1;
    double keyboardHz_ = 0;
    std::size_t keyboardChannel_ = 0;
    bool editCommitted_ = false;
    float effectsScroll_ = 0;
    std::unordered_set<std::string> effectsExpanded_;
    std::vector<gui::Rect> trackDropRects_, playlistTrackDropRects_;
    gui::Rect rollInstrumentDropRect_, rollDropRect_{}, playlistDropRect_{};
    gui::Rect channelSettingsDropRect_{};
    std::string channelSettingsDropId_;
    int eqDragBand_ = -1, eqDragBus_ = -1;

    void changed(const Document &);
    void setEffectInputRoutes(std::size_t,std::size_t,std::vector<PluginInputRoute>);
    void changed(Document &&);
    void updatePlaybackAfterEdit(const Document &,bool retry=false);
    Note *selectedNote();
    std::vector<std::pair<std::string, std::string>> licenseTexts_;
    int licenseIndex_ = 0;
    float licenseScroll_ = 0;
    std::size_t channelIndex_ = 0;
    bool builtinEffectsOpen_=false;
    void builtinEffectsPanel();
    bool spectrumOpen_=false;
    double spectralLowerHz_=0,spectralUpperHz_=20000,spectralGainDb_=0;
    std::atomic<bool> spectralCancel_{false};
    std::future<std::filesystem::path> spectralRenderFuture_;
    std::filesystem::path spectralRenderedPath_;
    std::vector<SpectralRegion> spectralRegions_;
    std::vector<std::vector<SpectralRegion>> spectralRegionUndo_,spectralRegionRedo_;
    SpectralRegion spectralRegionDraft_;
    int spectralRegionIndex_=-1;
    bool spectralRegionOpen_=false,spectralRegionDragging_=false,spectralRenderedStale_=false;
    std::array<double,2> spectralRegionAnchor_{};
    void spectralRegionPanel(Form &form);
    bool spectralMaskOpen_=false,spectralMaskDragging_=false,spectralMaskSelecting_=false;
    bool spectralMaskPixelsDirty_=true,spectralMaskPreviewPending_=false,spectralMaskRenderChanged_=false;
    int spectralMaskTool_=0;
    double spectralMaskBrushDb_=-24,spectralMaskRadius_=14,spectralMaskMoveSeconds_=0,spectralMaskMoveCents_=0;
    std::string spectralMaskId_;
    std::optional<SpectralMaskEdit> spectralMaskWork_,spectralMaskGesture_;
    std::array<double,2> spectralMaskLast_{};
    std::array<double,4> spectralMaskSelection_{};
    bool spectralMaskHasSelection_=false;
    std::vector<std::uint32_t> spectralMaskPixels_;
    bool prepareSpectralMask();
    void commitSpectralMask();
    void finishSpectralMaskGesture();
    void spectralMaskPanel();
    void loadSpectralMask(std::size_t);
    void prepareSpectrogramPixels(const SpectrumResult &);
    void commitSpectralRegions(std::vector<SpectralRegion>);
    void startSpectralRender(const std::filesystem::path &);
    void importSpectralAudio();
    std::filesystem::path spectrumPath_,spectrumResultPath_;
    SpectrumSettings spectrumSettings_;
    std::future<SpectrumResult> spectrumFuture_;
    std::optional<SpectrumResult> spectrumResult_;
    std::vector<bool> spectrumSelection_;
    std::string spectrumError_;
    int spectrumFrame_=-1,spectrumSelectionFrame_=-2,spectrumTab_=0;
    float spectrumScroll_=0,spectrumListScroll_=0;
    std::vector<std::uint32_t> spectrogramPixels_;
    const SpectrumResult *spectrogramSource_=nullptr;
    void selectSpectrumFrame(int frame);
    void startSpectrumAnalysis(const std::string &maskId={});
    void spectrumPanel();
    void importSpectralPeaks();
    void importSpectralTracks();
    void commitSpectralNotes(std::vector<Note>,std::string name);
    std::vector<float> waveform_;
    std::string waveformAsset_;
    std::future<std::vector<float>> waveformFuture_;
    std::shared_ptr<std::atomic<bool>> waveformCancel_;
    std::string waveformJobAsset_;
    void startWaveform();
    void pollWaveform();
    std::filesystem::path sf2Path() const;

  public:
    AppShell(std::filesystem::path base, std::filesystem::path user, bool enableDevice);
    ~AppShell();
    void draw(gui::Gui &gui);
    void requestClose() {requestProjectAction(ProjectAction::Close);}
    bool closeApproved() const {return closeApproved_;}
    void dropFile(const char *path, float x = -1, float y = -1, std::optional<bool> altAtDrop = {});
    std::optional<std::size_t> instrumentDropTrack(gui::Id layer, gui::Vec2 point) const;
    void dropFiles(std::span<const gui::FileDrop>);
    void configureUi(Language language, bool light, bool persist = true);
    Language language() const {
        return language_;
    }
    bool lightTheme() const {
        return light_;
    }
    // Main-thread maintenance also runs when the window has no drawable surface.
    void tick();
    bool animating() const;
    double eventWaitSeconds() const;
    std::string windowTitle() const;
};
} // namespace cw
