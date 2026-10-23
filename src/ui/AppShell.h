#include "project/RecoveryWriter.h"
#include "project/ResourceRelink.h"
#include "project/AudioMastering.h"
#include "plugins/MainThreadTasks.h"
// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include "core/AssetLibrary.h"
#include "analysis/Spectrum.h"
#include "analysis/SpectralResynthesis.h"
#include "core/Localization.h"
#include "core/Model.h"
#include "core/MidiTakeRecorder.h"
#include "core/MidiLoopRecording.h"
#include "core/PluginAutomationTake.h"
#include "engine/AudioEngine.h"
#include "engine/PlaybackCompiler.h"
#include "engine/AudioRecorder.h"
#include "engine/AudioInputBridge.h"
#include "engine/LatencyCalibration.h"
#include "engine/LatencyProfile.h"
#include "platform/windows/MiniaudioBackend.h"
#include "platform/windows/WinMidiInput.h"
#include <array>
#include <filesystem>
#include <future>
#include <unordered_set>
namespace cw {
class AppShell {
    friend struct UiSmoke;
    bool headlessAudio_ = false;
    Language language_ = Language::Chinese;
    bool light_ = false;
    const char *L(const char *s) const {
        return localized(s, language_);
    }
    float transportHeight_=68;
    std::array<float,4> languageBox_{},themeBox_{};
    std::unordered_set<std::string> effectiveNoteSelection() const {
        auto ids=noteSelection_;
        if(ids.empty() && !selected_.empty()) ids.insert(selected_);
        return ids;
    }
    std::array<float,4> deleteTrackButtonBox_{};
    void deleteInstrumentTrack(std::size_t index);
    bool expressionEditorOpen_=false;
    int expressionType_=0,expressionPoint_=-1;
    double expressionBeat_=0,expressionValue_=0,expressionScale_=1,expressionPitchRange_=1200,expressionDragSpan_=1;
    std::string expressionNoteId_;
    std::optional<Document> expressionBefore_;
    std::array<float,4> expressionCanvasBox_{},expressionApplyBox_{},expressionScaleBox_{};
    void expressionEditorPanel();
    void finishExpressionEdit();
    void applyTheme();
    void savePreferences();
    void audioSettingsPanel();
    void midiPanel();
    void quantizePanel();
    void transposePanel();
    void velocityAdjustPanel();
    void duplicateSelectedNotes();
    void noteTimeTransformPanel();
    Beat noteTimeOrigin_;
    double noteTimeStart_=0;
    int noteTimeNumerator_=1,noteTimeDenominator_=1;
    bool noteTimeScaleGlide_=true;
    std::array<float,4> noteTimeBox_{},noteTimeApplyBox_{},noteTimeCancelBox_{};
    std::array<float,4> duplicateNotesBox_{};
    int velocityAdjustMode_=0;
    double velocityAdjustPercent_=75;
    std::array<float,4> velocityAdjustBox_{},velocityAdjustApplyBox_{},velocityAdjustCancelBox_{};
    int transposeSemitones_=0;
    double transposeCents_=0;
    std::array<float,4> transposeButtonBox_{},transposeApplyBox_{},transposeCancelBox_{};
    int quantizeDivision_=16;
    bool quantizeStarts_=true,quantizeLengths_=false,quantizePopupOpen_=false;
    float quantizeStrength_=100,quantizeSwing_=0;
    std::array<float,4> quantizeButtonBox_{},quantizeApplyBox_{},quantizeCancelBox_{};
    void midiTick();
    void startMidiRecording();
    void finishMidiRecording(bool keep);
    void midiRecordingPanel();
    void updateMidiLoopPlayback();
    double midiRecordingBeat() const;
    std::unique_ptr<MidiTakeRecorder> midiTake_;
    std::uint64_t midiRecordFrame_ = 0;
    int midiCountInBars_=0;
    std::optional<MidiLoopRecording> midiLoop_;
    std::string midiLoopPattern_,midiLoopClip_;
    std::uint64_t midiLoopRevision_=0,midiLoopPublishedRevision_=UINT64_MAX;
    double midiLoopPublishedEnd_=-1;
    bool metronome_=false;
    std::array<float,4> metronomeBox_{};
    std::array<float,4> midiRecordBox_{}, midiKeepBox_{}, midiDiscardBox_{};

    void handleMidi(std::uint32_t,std::uint64_t timestampNs=0);
    void releaseMidiNotes();
    void prepareKeyboardAudition();
    std::unique_ptr<WinMidiInput> midiInput_;
    MidiPerformance midiPerformance_;
    std::vector<MidiDevice> midiDevices_;
    int midiDeviceIndex_ = -1;
    bool midiMain_ = false, midiOutputFailed_ = false;
    std::size_t midiChannel_ = 0;
    double midiLastHz_ = 0;
    unsigned midiLastKey_ = 0;
    std::array<float,4> midiButtonBox_{}, midiPanicBox_{};
    bool midiPopupOpen_ = false;
    std::string midiTarget_, midiError_, midiConnectedName_;

    void recordingPanel();
    void inputMonitoringPanel();
    void inputMonitorControls();
    void startInputSession(AudioRecorder *,bool song,bool start=true);
    void closeInputSession();
    void latencyCalibrationPanel();
    void startLatencyCalibration();
    void finishLatencyCalibration();
    void cancelLatencyCalibration(); // Callback already stopped.
    LatencyDeviceKey latencyDeviceKey() const;
    void applyLatencyProfile(bool measured);
    std::optional<LatencyProfile> latencyProfile_;
    std::optional<LatencyMeasurement> latencyMeasurement_;
    LatencyDeviceKey latencyMeasurementKey_;
    std::unique_ptr<LatencyCalibration> latencyProbe_;
    std::future<LatencyMeasurement> latencyFuture_;
    bool latencyPanelOpen_=false,latencyReturnInput_=false;
    int latencyChannel_=1,latencyManualFrames_=0;
    std::string latencyError_;
    std::array<float,4> latencyEntryBox_{},latencyStartBox_{},latencyApplyBox_{},latencyManualBox_{},latencySaveBox_{},latencyEnableBox_{};
    void importRecordedTake(const std::filesystem::path &,double fallbackBeat);
    std::unique_ptr<AudioInputBridge> headlessInput_;
    bool inputPanelOpen_=false,inputSession_=false,inputRunning_=false,monitorEnabled_=false,recordingReturnInput_=false;
    int monitorRoute_=0;
    double monitorDb_=-12;
    std::string inputError_;
    std::array<float,4> monitorStartBox_{},monitorStopBox_{},monitorEnabledBox_{},monitorGainBox_{},monitorRouteBox_{},monitorMenuBox_{};
    void finishRecording(bool immediate=false);
    void confirmRecordingAdded(const std::filesystem::path &wav);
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
    std::array<float,4> recordingRecoveryListBox_{},recordingRecoveryStartBox_{},recordingRecoveryAddBox_{},recordingRecoverySnapshotBox_{};
    std::array<float,4> recordingRecoveryKeepBox_{};
    std::unique_ptr<AudioRecorder> recorder_;
    std::unique_ptr<MiniaudioCapture> captureDevice_;
    struct RecordingResult { std::uint64_t frames=0, dropped=0; std::string error;bool cancelledBeforePunch=false; };
    std::future<RecordingResult> recordingFuture_;
    RecordingResult recordingResult_;
    bool recordingPartial_ = false;
    std::array<float,4> recordRecoverBox_{}, recordCopyPathBox_{};
    std::filesystem::path recordingPath_;
    std::vector<AudioOutputDevice> inputDevices_;
    std::string inputId_, recordingError_;
    unsigned recordingRate_ = 48000;
    int recordingChannels_ = 1, recordingSeconds_ = 120;
    double recordingBeat_ = 0;
    std::array<float, 4> recordButtonBox_{}, recordStartBox_{}, recordStopBox_{},recordCloseBox_{};
    bool recordingOpen_ = false;
    bool recordingAccompaniment_ = false;
    bool recordingPlayback_ = false,recordingPostroll_=false;
    std::uint64_t recordingPostrollFrames_=0; // Frozen at take start, including if the input device is lost.
    bool recordingPunchEnabled_=false,recordingPunchActive_=false;
    double punchInBeat_=0,punchOutBeat_=4;
    std::array<float,4> punchEnableBox_{},punchInBox_{},punchOutBox_{},punchRangeBox_{};
    void loadAudioSettings();
    AudioDeviceSettings audioSettings_, audioDraft_;
    bool isolatePlugins_=false, isolatePluginsDraft_=false;
    std::filesystem::path pluginWorkerExecutable(bool force=false) const;
    bool openPluginEditor(IInstrument *);
    void handlePluginFailure();
    void reloadPlugins();
    std::array<float,4> pluginReloadBox_{};
    bool pluginFailure_=false;
    std::vector<AudioOutputDevice> audioOutputs_;
    std::string audioError_;
    std::array<float, 4> audioButtonBox_{}, audioApplyBox_{};
    bool audioSettingsOpen_ = false;
    Document document_;
    History history_;
    NativeSourceStaging nativeSourceStaging_;
    AudioEngine engine_, auditionEngine_;
    std::unique_ptr<MiniaudioBackend> device_, auditionDevice_;
    std::filesystem::path base_, user_;
    RecoveryWriter recoveryWriter_;
    std::array<char, 1024> projectPath_{}, wavPath_{}, sfPath_{};
    std::unordered_set<std::string> noteSelection_;
    std::vector<Note> noteClipboard_;
    bool selecting_ = false, velocityDragging_ = false;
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
    double harmonicRoot_ = 110, seekBeat_ = 0, lastNoteLength_ = 1;
    int snapDivision_ = 16, scaleRoot_ = 0, meterNumerator_ = 4, meterDenominator_ = 4;
    void setPlaybackCursor(double);
    void projectActions();
    MainThreadTasks pluginMainTasks_;
    std::future<std::string> exportFuture_;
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
    std::array<char,4096> resourceReplacement_{};
    std::string resourceError_,resourceNotice_;
    std::array<float,4> resourceValidateBox_{},resourceApplyBox_{};
    void refreshResources(bool autoOpen=false);
    void startResourceSearch(const std::filesystem::path &);
    void startResourceValidation();
    void applyReadyResources();
    void resourcePanel();
    int exportRateIndex_ = 1;
    int exportEncodingIndex_ = 0;
    AudioMasteringOptions exportMastering_;
    AudioMasteringReport exportMasteringReport_;
    std::array<float,4> exportMasteringBox_{},exportNormalizationBox_{},exportLufsBox_{},exportPeakCeilingBox_{},exportDitherBox_{};
    std::array<std::array<float,4>,3> exportNormalizationItems_{};
    void exportMasteringControls();
    void appendMasteringResult();
    double exportTailSeconds_ = 3;
    bool exportAutomaticTail_ = false;
    double exportSilenceDb_ = -100, exportSilenceSeconds_ = .5;
    std::array<float, 4> saveMenuBox_{}, exportButtonBox_{}, exportTailBox_{}, exportAutoTailBox_{}, exportSilenceDbBox_{}, exportSilenceSecondsBox_{};
    bool saveMenuOpen_ = false, exportSettingsOpen_ = false;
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
    std::array<float,4> saveChangesBox_{},discardChangesBox_{},cancelChangesBox_{};
    void requestProjectAction(ProjectAction, const std::filesystem::path & = {});
    void completeProjectAction();
    void resolveProjectAction(SaveChoice, const std::filesystem::path & = {});
    void projectGuardPanel();
    void saveTo(const std::filesystem::path &);
    void capturePluginStates();
    void ensurePluginPreview();
    bool enginePreviewing_ = false;
    std::shared_ptr<const Document> preparedDocument_;
    PlaybackCompiler playbackCompiler_;
    std::string playbackCompileError_;
    std::unique_ptr<PlaybackCompiler::Result> playbackReady_;
    std::uint64_t playbackCompileTicket_=0;
    double playbackLoopEnd_=-1,midiLoopRequestedEnd_=-1;
    std::uint64_t playbackLoopRevision_=0,midiLoopRequestedRevision_=UINT64_MAX;
    void cancelPlaybackCompilation();
    void pollPlaybackCompilation();
    void addPlugin();
    void addPluginFromPath(const std::filesystem::path &);
    void replacePluginFromPath(const std::filesystem::path &);
    void preserveRetiredSourceStates();
    void pluginPanel();
    void startPluginAutomationTake(std::size_t effectBus=SIZE_MAX,std::size_t effectSlot=SIZE_MAX);
    void captureEffectAutomation(std::size_t bus,std::size_t slot,PluginEditKind kind,std::uint32_t id,double value=0);
    void setTakeParameterRead(std::uint32_t id,bool enabled);
    void startEqAutomationTake(std::size_t bus);
    void captureEqAutomation(EqAutomationTarget target,PluginEditKind kind,double value=0);
    std::size_t eqTakeBus_=SIZE_MAX;
    std::array<double,9> eqTakeValues_{};
    std::array<float,4> eqRecordBox_{},eqDiscardBox_{};
    std::array<float,4> pluginSeparateBox_{},pluginRefreshOutputsBox_{},pluginPruneOutputsBox_{};
    std::array<std::array<float,4>,32> pluginRouteBoxes_{};
    std::array<std::array<float,4>,34> pluginDestinationBoxes_{};
    std::array<std::array<float,4>,3> eqGainBoxes_{};
    std::size_t pluginTakeBus_=SIZE_MAX,pluginTakeSlot_=SIZE_MAX;
    void pluginAutomationTick();
    bool pluginRecordOutput_=false,pluginTakeOutput_=false;
    std::uint64_t pluginTakeStartFrame_=0;
    std::uint32_t pluginTakeLatency_=0;
    double pluginTakeBeatAt(std::uint64_t frame) const;
    void finishPluginAutomationTake(bool keep);
    void capturePluginAutomation(std::size_t channel, PluginEditKind kind, std::uint32_t id, double value=0);
    std::unique_ptr<PluginAutomationTake> pluginTake_;
    std::unique_ptr<TempoMap> pluginTakeTempo_;
    double pluginAutomationBeat() const;
    std::size_t pluginTakeChannel_=0;
    int pluginWriteMode_=0;
    std::vector<std::uint32_t> pluginTakeParameters_;
    std::array<float,4> pluginTakeStartBox_{},pluginTakeKeepBox_{},pluginTakeDiscardBox_{},pluginParameterBox_{};
    bool harmonics_ = false;
    bool showNoteLabels_ = true;
    bool rollPitchCache_=true; // Benchmark can disable for same-build comparison.
    bool flatNames_ = true;
    void restoreHistory(bool redo);
    void stop();
    void play(int countInBars=0);
    void pause();
    void toggleTransport();
    void roll();
    void exportTuningFile(const std::filesystem::path &);
    void importTuningFile(const std::filesystem::path &);
    void auditionKey(int);
    std::array<float,4> tuningButtonBox_{}, mappingClearBox_{}, historicalMenuBox_{}, werckPresetBox_{}, scaleCopyBox_{}, mappingCopyBox_{};
    std::vector<char> scaleEditorText_;
    std::string scaleEditorError_;
    std::array<float,4> scaleEditBox_{},scaleEditApplyBox_{},scaleEditCancelBox_{};
    bool tuningOpen_ = false;
    int scaleRootClass_=0,scaleRootOctave_=4;
    double scaleRootOffset_=0;
    std::array<float,4> scaleRootButtonBox_{},scaleRootApplyBox_{},scaleRootCancelBox_{};
    void playlist();
    void tempoPanel();
    double playbackBeat() const;
    double tempoEdit_ = 120;
    std::array<float, 4> tempoButtonBox_{}, tempoAddBox_{}, tempoRampBox_{}, tempoLastRampBox_{};
    void automationPanel();
    bool automationVisible_ = false, automationDragging_ = false;
    int automationParameter_ = 0;
    std::uint32_t automationPluginId_=0;
    std::string automationEffectId_;
    void selectEffectAutomation(const std::string &,std::uint32_t,double);
    EqAutomationTarget automationEq_{0,1,EqParameter::GainDb};
    void selectEqAutomation(EqAutomationTarget target);
    std::string automationPoint_;
    Document automationBefore_;
    std::array<float, 4> automationBox_{},automationCreateBox_{},automationReadBox_{};
    double automationPreview_=0;
    std::optional<AutomationLane> automationClipboard_;
    std::array<float,4> automationCopyBox_{},automationPasteBox_{},automationPasteCursorBox_{};
    Beat automationTransformOrigin_;
    double automationTransformStart_=0;
    int automationTransformNumerator_=1,automationTransformDenominator_=1;
    std::array<float,4> automationTransformBox_{},automationTransformApplyBox_{},automationTransformCancelBox_{};
    void importAudioClip(const std::filesystem::path &, double, int,double sourceOffsetSeconds=0);
    bool rangeDragging_ = false;
    double rangeAnchor_ = 0;
    Document rangeBefore_;
    bool playlistVisible_ = true;
    std::size_t patternIndex_ = 0;
    int trackOffset_ = 0;
    std::string clipSelection_;
    std::array<float, 4> partHeaderBox_{}, partRepeatBox_{};
    bool clipDragging_ = false, clipResizing_ = false;
    double clipDragStart_ = 0, clipDragLength_ = 8;
    float clipDragX_ = 0, clipDragY_ = 0;
    int clipDragRow_ = 0;
    Document clipBefore_;
    void inspector();
    void browser();
    void mixerPanel();
    void refreshBrowser();
    void useAsset(const std::filesystem::path &, std::optional<std::size_t>);
    void assetDropTarget(std::optional<std::size_t>);
    void previewAsset(const std::filesystem::path &,bool fullLength=false);
    void keyboardOn(double);
    void keyboardOff();
    std::filesystem::path browserDirectory_, selectedAsset_;
    std::vector<AssetEntry> browserEntries_;
    std::array<char, 1024> browserPath_{};
    std::array<char, 128> browserSearch_{};
    std::optional<Document> mixBefore_;
    bool paused_ = false, keyboardMain_ = false;
    float mixerHeight_ = 300;
    bool autoPreview_ = true, mixerVisible_ = true, auditioning_ = false, mixEdited_ = false;
    int browserTab_ = 0, activeKey_ = -1, mixerSelection_ = 0;
    std::string auditionChannel_;
    std::uint64_t keyboardId_ = 0, previewCounter_ = 1;
    std::size_t keyboardChannel_ = 0;
    std::array<std::array<float, 4>, 32> trackDropBoxes_{};
    std::array<float, 4> rollDropBox_{};
    std::array<float, 4> keyboardBox_{}, masterDbBox_{};
    std::vector<std::pair<std::filesystem::path, std::array<float, 4>>> browserBoxes_;
    bool editCommitted_ = false;

    void changed(const Document &);
    void changed(Document &&);
    void updatePlaybackAfterEdit(const Document &);
    Note *selectedNote();
    std::vector<std::pair<std::string, std::string>> licenseTexts_;
    int licenseIndex_ = 0;
    std::size_t channelIndex_ = 0;
    bool builtinEffectsOpen_=false;
    void builtinEffectsPanel();
    std::array<float,4> reverbEnableBox_{},limiterEnableBox_{},builtinLookaheadBox_{};
    bool spectrumOpen_=false;
    double spectralLowerHz_=0,spectralUpperHz_=20000,spectralGainDb_=0;
    std::atomic<bool> spectralCancel_{false};
    std::future<std::filesystem::path> spectralRenderFuture_;
    std::filesystem::path spectralRenderedPath_;
    std::array<float,4> spectralAudioImportBox_{},spectralHeaderBox_{};
    std::vector<SpectralRegion> spectralRegions_;
    std::vector<std::vector<SpectralRegion>> spectralRegionUndo_,spectralRegionRedo_;
    SpectralRegion spectralRegionDraft_;
    int spectralRegionIndex_=-1;
    bool spectralRegionOpen_=false,spectralRegionDragging_=false,spectralRenderedStale_=false;
    std::array<double,2> spectralRegionAnchor_{};
    std::array<float,4> spectralRegionAddBox_{},spectralRegionApplyBox_{},spectralRegionDeleteBox_{},spectralRegionUndoBox_{},spectralRegionRedoBox_{};
    void spectralRegionPanel();
    void commitSpectralRegions(std::vector<SpectralRegion>);
    void startSpectralRender(const std::filesystem::path &);
    void importSpectralAudio();
    std::filesystem::path spectrumPath_,spectrumResultPath_;
    SpectrumSettings spectrumSettings_;
    std::future<SpectrumResult> spectrumFuture_;
    std::optional<SpectrumResult> spectrumResult_;
    std::vector<bool> spectrumSelection_;
    std::string spectrumError_;
    int spectrumFrame_=-1,spectrumSelectionFrame_=-2;
    std::array<float,4> spectrumHeatmapBox_{},spectrumHeatmapTabBox_{};
    void selectSpectrumFrame(int frame);
    std::array<float,4> spectrumImportBox_{};
    void startSpectrumAnalysis();
    void spectrumPanel();
    void importSpectralPeaks();
    void importSpectralTracks();
    void commitSpectralNotes(std::vector<Note>,std::string name);
    std::array<float,4> spectrumTrackImportBox_{};
    std::array<float,4> samplerQualityBox_{},samplerSincOptionBox_{},instrumentSettingsBox_{};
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
    void draw();
    void requestClose() {requestProjectAction(ProjectAction::Close);}
    bool closeApproved() const {return closeApproved_;}
    void dropFile(const char *path, float x = -1, float y = -1);
    void configureUi(Language language, bool light, bool persist = true);
    Language language() const {
        return language_;
    }
    bool lightTheme() const {
        return light_;
    }
};
} // namespace cw
