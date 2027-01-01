#include "project/RecoveryWriter.h"
#include "project/ResourceRelink.h"
#include "project/AudioMastering.h"
#include "project/Export.h"
#include "plugins/MainThreadTasks.h"
#include "plugins/DirectPluginThread.h"
#include "plugins/PluginWorker.h"
#include "plugins/PluginProgramPreset.h"
// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include "ui/TuningBuildControls.h"
#include "ui/PitchOffsetText.h"
#include "core/PianoNoteTools.h"
#include "core/AdaptiveJI.h"
#include "core/AssetLibrary.h"
#include "analysis/Spectrum.h"
#include "analysis/SpectralResynthesis.h"
#include "core/Localization.h"
#include "core/LanguagePack.h"
#include "core/Model.h"
#include "core/KeyboardRows.h"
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
#include "ui/RollLinkSelection.h"
#include "ui/ScorePreview.h"
#include "platform/ReleaseCheck.h"
#include "ui/ThemePack.h"
#include "ui/ViewportNavigation.h"
#include <array>
#include <atomic>
#include <filesystem>
#include <deque>
#include <exception>
#include <functional>
#include <future>
#include <iosfwd>
#include <map>
#include <unordered_map>
#include <unordered_set>
#include <variant>
namespace cw {
namespace extensions { class WorkspaceExtensions; }
namespace pitchTest { struct Test; }
struct ImportedMidi;
struct NominalMarkerDraft;
struct FjsUi;
struct FjsJob;
struct FjsDraft;
struct NominalChangeReview;
struct NominalLinkDraft;
struct NominalGridCache;
class NominalCandidates;
struct SampleFileInfo;
#ifdef _WIN32
class PluginGraphInputGuard;
#endif
enum class MarkerScaleFamily;
enum class HistoricalTuningGroup;
// Application controller and FL-style workspace. Logic methods are shared by all
// panels; panels draw with the software interface toolkit in src/gui.
class AppShell {
    friend struct UiTests;
    friend struct ChannelPanelTests;
    friend struct GuideWalkthrough;
    friend int runBeginnerGuideTest(const std::filesystem::path &,const std::filesystem::path &,Language);
    friend int runAutoPitchUiTest(const std::filesystem::path &,const std::filesystem::path &,Language,const std::filesystem::path &);
    friend int runAudioGraphEditTest(const std::filesystem::path &,const std::filesystem::path &,Language,const std::filesystem::path &);
    friend int runPluginTransportTest(const std::filesystem::path &,const std::filesystem::path &,const std::filesystem::path &);
#ifdef _WIN64
    // Declared before the engines, pending requests and all receiver owners.
    DirectPluginThread directPlugins_;
    DirectPluginPool replacementThreads_;
    GuiVst2Scope guiVst2Scope_;
    DirectPluginPool *inputPluginPool() noexcept {return &replacementThreads_;}
#else
    DirectPluginPool *inputPluginPool() noexcept {return nullptr;}
#endif
    bool headlessAudio_ = false;
    Language language_ = Language::English;
    std::string uiLanguageChoice_ = "auto", systemLocale_, activeLocale_ = "en";
    std::vector<LanguagePack> languagePacks_;
    std::string removeLanguageLocale_;
    bool languageDirty_ = true;
    void loadLanguagePacks();
    void applyUiLanguage();
    void drawLanguageSettings(Form &);
    void installLanguagePack(const std::filesystem::path &);
    void removeLanguagePack(std::string_view);
    std::string languageTitle(std::string_view) const;
    bool light_ = false, themeDirty_ = true;
    std::string uiThemeChoice_ = "dark";
    gui::Theme currentTheme_ = gui::darkTheme();
    std::vector<ThemePack> themePacks_;
    std::string removeThemeId_;
    void loadThemePacks();
    void installThemePack(const std::filesystem::path &);
    void removeThemePack(std::string_view);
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
    static constexpr float defaultBrowserWidth_ = 170.f;
    bool resetWindowLayout_ = false;
    float browserWidth_ = defaultBrowserWidth_, browserResizeStart_ = defaultBrowserWidth_;
    float rackScroll_ = 0, mixerScroll_ = 0;
    struct SidePaneWidth {
        int preferred = 0;
        float widthAtPress = 0;
    };
    SidePaneWidth playlistPickerWidth_, rollKeyboardWidth_;
    float resizeSidePane(gui::Rect, std::string_view key, SidePaneWidth &, float automatic, float minimum, float maximum);
    std::optional<float> mixerDetailWidth_;
    std::string pluginEditorIssue_, pluginEditorIssueChannel_, pendingPluginEditorId_;
    enum class PluginDestination { Instrument, Replacement, Effect };
    struct PluginImport {
        std::filesystem::path path;
        PluginDestination destination;
        std::string channelId;
        std::size_t bus = 0;
    };
    std::deque<PluginImport> pluginImports_;
    struct PreparedProjectPlugin;
    std::future<std::unique_ptr<PreparedProjectPlugin>> pluginImportTask_;
    std::shared_ptr<std::atomic<bool>> pluginImportCancel_;
    double pluginImportRate_ = 0;
    bool pluginImportIsolated_ = false;
    void queuePluginImport(PluginImport);
    // Returns true for an in-place RasterTone replacement after rack drawing.
    bool factoryPluginMenu(bool enabled, std::optional<std::size_t> bus = {}, std::string_view replacement = {});
    void cancelPluginImports();
    void pollPluginImports();
    void commitPluginImport(const PluginImport &,InitialGraphPlugin &);
    std::string insertScannedPlugin(const PluginImport &,std::string initialEffectState={});
    void pollPluginEditor(InitialGraphPlugin initial = {});
    std::map<std::string, IInstrument *> openingPluginEditors_;
    std::map<std::string, IInstrument *> patternPluginEditors_;
    // Identity tokens only. Always look up the current receiver before reading state.
    // An open editor can change an opaque patch without notifying the host.
    // Keep that watch separate from edits received during an async PAT load.
    struct PatternPluginSync {
        std::unordered_set<IInstrument *> dirty,watched;
        void insert(IInstrument *plugin){dirty.insert(plugin);}
        bool contains(IInstrument *plugin) const {return dirty.contains(plugin) || watched.contains(plugin);}
        bool empty() const {return dirty.empty() && watched.empty();}
    } pendingPatternSync_;
    std::uint32_t patternSourceMask_ = 0;
    bool usingProjectSource(std::size_t i) const { return i<32 && (patternSourceMask_ & (std::uint32_t(1)<<i)); }
    bool canSharePatternSource(std::size_t i, const Channel &source);
    IInstrument *patternSourceOwner(const Document &, const Channel &, double rate, std::uint32_t bridge,
                                    const std::filesystem::path &worker);
    void adoptPatternPluginEditors(bool keepEditor);
    void closePatternPluginEditors(bool commit,bool keepEditor);
    void returnPatternSources() noexcept;
    bool syncPatternPluginStates(Document &preview, std::uint32_t shared,bool continuing);
    void updatePatternPluginSnapshot(Document &preview) const;
    IInstrument *patternPluginEditor(const std::string &id);
    void capturePatternPluginEditors(bool *capturedDirty=nullptr,StoppedGraphCapture *staged=nullptr);
    void pollOpeningPluginEditors();
    float mixerSplitGrab_ = 0;
    bool previewCulling_ = true; // Diagnostic comparison with the uncropped preview.
    NoteTimeIndex rollTimeIndex_;
    NoteTimeIndex rollPlaybackIndex_;
    std::weak_ptr<const Document> rollPlaybackScore_;
    std::string rollPlaybackPatternId_;
    std::unordered_map<std::string,NoteTimeIndex> rollCrossTrackIndices_;
    bool rollCrossTrackNotes_ = true;
    NotePreviewGeometry rackPreviewGeometry_;
    NotePreviewIndex rackPreviewIndex_;
    std::map<std::string, gui::Rect> dialogRects_;
    gui::Rect &dialogRect(const std::string &key, float width, float height);
    std::map<std::string, float> dialogContent_;
    std::map<std::string, float> dialogScroll_;
    // Floating dialog with a scrollable form body; height 0 fits the content.
    std::optional<Form> dialog(const char *key, const char *title, bool &open, float width, float height = 0,
                               gui::WindowTitleButton *titleButton = nullptr);
    void endDialog(const char *key, std::optional<Form> &form, float height = 0);
    void layoutWindows(bool force);
    void showPlaylist();
    void showPianoRoll();
    void showPanel(std::string_view key,bool &open);
    void togglePanel(std::string_view key,bool &open);
    void menuBar(gui::Rect r);
    enum class RollCue {
        None, PickPattern, Draw, Place, Pan, LinkOff, SlideOff, Select, Marquee,
        More, Quantizer, Apply, NoChanges, CancelEmpty, Palette, Swatch,
        Move, Resize, Erase, Inspect, VelocityLane, Velocity
    };
    enum class MarkerLesson { None, Origin, Across, Keys, Build, Edt, Meantone, Scala, Disable, Constraints };
    enum class SettingsCue { Output, Input, ApplyAudio, RefreshMidi, MidiDevice, ConnectMidi, Theme, Locations, Close };
    struct GuideState {
        bool open = false, helpOpen = false, observed = false, position = false;
        int section = 0, step = 0, tip = -1, sample = 0;
        float scroll = 0;
        gui::DrawList *layer = nullptr;
        gui::Rect target{}, launcher{}, cue{}, avoid{};
        std::uint64_t practiceProject=0;
        std::string_view wanted;
        bool armed = false;
        RollCue rollCue=RollCue::None;
        unsigned suggestedColor=10;
        bool unchanged=false;
        MarkerLesson markerLesson=MarkerLesson::None;
        KeyPattern previousKeys=KeyPattern::Natural;
        SettingsCue settings=SettingsCue::Output;
        bool embedded=false, popupCue=false, menuCue=false;
        std::string_view beforeRecording;
        const char *markerPrompt=nullptr, *lastMarkerPrompt=nullptr;
        std::string_view lesson;
        std::string laneId;
        std::string drawingPattern,drawingChannel,editNote;
        std::size_t notesAtStart=0,notesAdded=0;
        bool comparedThree=false, gainMenu=false, curvePoint=false;
        bool needsLinkExample=false;
        bool linkGestureLesson() const {
            return open && (wanted=="roll-port" || wanted=="roll-create-link" || wanted=="roll-fjs" ||
                            wanted=="roll-linked" || wanted=="roll-link-cents");
        }
        const char *prompt=nullptr;
        bool noteExercise() const {
            return open && (wanted=="roll-place" || wanted=="roll-group" || wanted=="roll-quantize" || wanted=="roll-color" ||
                wanted=="roll-move" || wanted=="roll-erase" || wanted=="roll-properties" || wanted=="roll-lane");
        }
    } guide_;
    void guideRollCue(RollCue, gui::Rect);
    void guideMarkerHeader(gui::Rect area,bool building);
    void guideMarkerCue(gui::Rect area,const char *instruction,bool popup=false);
    void guidePrepare();
    void guideCloseButton(gui::Rect window);
    void guidePopupCue(gui::Rect area,const char *instruction,bool nested=false);
    void guideMenuChoice(const char *instruction,bool nested=false);
    bool shortcutsOpen_=false;
    std::string shortcutsSearch_;
    int shortcutsSection_=0;
    float shortcutsScroll_=0;
    void shortcutHelpPanel();
    void guideClearRange(gui::Rect ruler,float start,float end);
    void guideMenu();
    void guideTip();
    void guidePanel();
    void guideGo(int section, int step);
    void guideMark(std::string_view target, gui::Rect area);
    std::future<ReleaseCheck> releaseCheckJob_;
    std::optional<ReleaseCheck> releaseCheckResult_;
    void toolbar(gui::Rect r);
    static constexpr float compactToolbarWidth_=1436.f, performancePanelWidth_=168.f;
    enum class PlaybackScroll { Off, Page, Continuous };
    PlaybackScroll playbackScroll_ = PlaybackScroll::Off;
    float playlistScrollAnchor_ = 0.f, rollScrollAnchor_ = 0.f;
    std::optional<float> followPlaybackCursor(float &firstBeat, gui::Rect grid, float beatWidth, double cursor, float anchor);
    void drawAudioPerformance(gui::Rect);
    std::array<float,48> audioLoadHistory_{};
    std::size_t audioLoadHistoryNext_=0, audioLoadHistorySize_=0;
    std::chrono::steady_clock::time_point audioPerformanceAt_{}, memorySampleAt_{};
    float audioLoadPercent_=0;
    unsigned audioProcessingTracks_=0;
    std::optional<std::uint64_t> processResidentBytes_;
    std::optional<std::string> tempoTextEdit_;
    std::optional<std::chrono::steady_clock::time_point> liveBaseTempoDeadline_;
    std::chrono::steady_clock::time_point lastParameterPreview_{};
    void statusBar(gui::Rect r);
    void shortcuts();
    void channelRack();
    void channelRenamePanel();
    void rulerMarkerMenu(gui::Rect ruler, Beat at, bool patternScope, std::string_view hitMarkerId = {}, bool open = false);
    std::pair<std::string, bool> rulerMarkers(gui::Rect ruler, std::span<const Marker> markers, bool roll,
                                            double firstBeat, float beatWidth, const std::function<double(double)> &snap);
    void cancelMarkerDrag();
    void markerEditorPanel();
    struct MarkerDrag {
        gui::Id widget;
        std::string markerId;
        Beat original;
        float pressX;
        bool roll, moved = false;
    };
    std::optional<MarkerDrag> markerDrag_;
    bool rollNoteMoved_ = false;
    struct RulerMarkerTarget {
        Beat at;
        std::string patternId, channelId, hitId;
    };
    struct RootOffsetInput {
        int mode=0;
        std::string text;
        std::optional<TuningRatio> exact;
        int baseKey=0;
        double appliedCents=0;
        bool invalid=false;
    };
    bool rootOffsetField(Form &, RootOffsetInput &, int &note, int &octave, double &cents,
                         bool marker, bool keyChanged, gui::Rect *tutorialTarget = nullptr);
    struct OffsetWidget {RootOffsetInput input;std::uint64_t frame=0;};
    std::unordered_map<gui::Id,OffsetWidget> offsetWidgets_;
    RootOffsetInput &offsetWidget(std::string_view key);
    bool pitchOffsetBox(RootOffsetInput &,std::string_view key,gui::Rect entry,gui::Rect modes,
                        double &cents,double lo,double hi,double step,const char *format,bool enabled,
                        std::string_view suffix,std::optional<double> reset={},std::string_view compactLabel={});
    bool pitchOffsetField(Form &,const char *label,double &cents,double lo,double hi,double step,
                          const char *format,std::string_view suffix={},std::optional<double> reset={},
                          bool *invalid=nullptr);
    struct MarkerDraft {
        Marker value;
        std::string scopeChannel, error;
        bool editing = false, remove = false, focusText = true;
        std::string customName;
        bool customNumerator = false, customDenominator = false;
        float scaleFormHeight = 350.f, scaleFormScroll = 0, scaleDegreeScroll = 0;
        std::optional<MarkerScaleFamily> expandedScaleFamily;
        std::optional<HistoricalTuningGroup> expandedHistoricalGroup;
        bool presetNoticeShown = false;
        ScaleBuildDraft scaleBuilder;
        int appearanceDegree=0;
        std::optional<PatternPitchGrid> appearanceGrid;
        bool octaveLabelsOpen = false;
        bool keyboardEditorOpen=false;
        float keyboardEditorScroll=0.f,keyboardEditorContent=0.f;
        RootOffsetInput rootInput;
        std::shared_ptr<NominalMarkerDraft> mappingPage;
        std::optional<IntervalMapping> proposedMapping;
        std::shared_ptr<NominalChangeReview> review;
    };
    void openMappingPage(MarkerDraft &,PatternPitchGrid);
    void mappingPage(MarkerDraft &);
    void rttEditor(MarkerDraft &);
    void useRttDraft(MarkerDraft &,bool review);
    enum class IntervalSource { None, Draft, Original };
    bool intervalButton(gui::Rect area,IntervalSource source,bool enabled=true);
    void auditionInterval(double sourceHz,double targetHz,IntervalSource source=IntervalSource::Draft);
    void releaseIntervalAudition();
    IntervalSource intervalSource_=IntervalSource::None;
    double intervalAuditionUntil_=0.;
    void finishMarkerMapping(Document &,Marker &,const MarkerDraft &);
    bool reviewMappingChange(Document &,MarkerDraft &,bool direct=false,bool preview=false);
    void mappingReview(MarkerDraft &);
    std::shared_ptr<NominalGridCache> nominalGridCache_;
    const NominalCandidates *markerCandidates(const Marker *);
    std::optional<RulerMarkerTarget> rulerMarkerMenuTarget_;
    std::optional<MarkerDraft> markerDraft_;
    struct ChannelRenameDraft {
        std::string id, name;
        bool focusName = true;
    };
    std::optional<ChannelRenameDraft> channelRenameDraft_;
    struct Sf2PresetEntry {int bank, program; std::string name;};
    struct ChannelSettingsWindow {
        bool open = false;
        gui::Id layer = 0;
        gui::Rect drop{};
        std::string asset, assetDraft;
        int additivePartial = 0, rasterTable = 0, rasterPage = 0;
        int rasterLineTable = -1;
        bool rasterLineMoved = false;
        float rasterScroll = 0;
        std::string rasterSearch;
        int soundFontPage = 0, samplerPage = 0, pluginPage = 0;
        int drumPage=0,drumBank=0,drumPad=0,drumLayer=0;
        std::array<gui::Rect,16> drumTargets{};
        std::string parameterSearch;
        int generalPage = 0, generalFamily = -1, generalPreviewKey = -1;
        float generalScroll = 0, generalLicenseScroll = 0;
        std::string generalSearch;
        std::uint64_t generalPreviewId = 0;
        std::filesystem::path sf2CatalogPath;
        std::filesystem::file_time_type sf2CatalogTime{};
        std::vector<Sf2PresetEntry> sf2Catalog;
        std::string mpeState;
        int pitchMode=-1,pitchVoices=8,lastPitchMode=-1,lastPitchVoices=0;
        MpeOutputConfig mpeDraft{}, mpeSaved{};
        int programChannel = 1, programNumber = 1, bankMsb = 0, bankLsb = 0;
        bool selectBank = false;
    };
    std::map<std::string, ChannelSettingsWindow> channelSettingsWindows_;
    std::string channelSettingsBeforeLoad_;
    std::vector<std::string> rackChannelSelection_;
    static std::string channelSettingsKey(std::string_view id);
    std::string channelSettingsKey() const;
    ChannelSettingsWindow &channelSettingsState();
    void openChannelSettings(std::optional<std::size_t> index = {});
    void closeChannelSettings(std::optional<std::size_t> index = {});
    void channelSettingsPanel();
    void channelSettings(Form &, bool busy, std::size_t index, ChannelSettingsWindow &);
    struct PresetTarget {
        enum class Kind {Channel, PluginEffect, BuiltinEffect};
        Kind kind;
        std::string id;
        std::size_t bus = 0;
        int tab = 0;
        auto operator<=>(const PresetTarget &) const = default;
    };
    using PresetAction = PluginPresetAction;
    bool showPresetNames_ = true;
    std::map<PresetTarget, std::string> presetNames_;
    std::string presetName(const PresetTarget &) const;
    bool presetEditAllowed() const;
    bool presetMenu(const PresetTarget &, gui::Rect, bool clicked, bool enabled, bool titleBar = false);
    void runPresetAction(PresetTarget, PresetAction, bool reopenEditor = false);
    void loadPluginPreset(PresetTarget, const std::string &category, const std::filesystem::path &, bool reopenEditor);
    void saveCurrentPreset(PresetTarget, PresetAction, const std::string &category, const std::filesystem::path &directory, bool plugin);
    PluginEditorAppearance nativeEditorAppearance(const PresetTarget &) const;
    void pollNativePresetMenu();
    void loadSf2Catalog(std::size_t, ChannelSettingsWindow &);
    void sf2PresetControls(Form &, Channel &, ChannelSettingsWindow &);
    void generalInstrumentMenu(bool enabled);
    void rasterTonePanel(Form &, bool busy, std::size_t, ChannelSettingsWindow &);
    void drumPadPanel(Form &,bool,std::size_t,ChannelSettingsWindow &);
    void assignDrumFile(const std::string &,int,int,const std::filesystem::path &);
    bool dropOnDrumPad(std::span<const gui::FileDrop>);
    void generalInstrumentPanel(Form &, bool busy, std::size_t, ChannelSettingsWindow &);
    void generalPreview(Form &, bool busy, std::size_t, ChannelSettingsWindow &);
    void rackChannelBatchMenu(gui::Rect row, bool editable, std::vector<std::string> &cloneTracks);
    void selectChannel(std::size_t index, bool useReusablePattern = true);
    bool noteInspectorOpen_ = false;
    int noteTransposeKind_=0;
    std::array<std::string,3> noteTransposeAmounts_{"100","3/2","-1, 1, 0"};
    std::string noteTransposeError_;
    void noteInspectorPanel();
    void midiEventPanel();
    bool editMidiEvents(const std::function<void(Pattern &)> &);
    bool midiEventsOpen_=false;
    int midiEventPage_=0;
    bool midiEventSysExView_=false;
    std::string midiEventSelected_,midiEventError_,midiEventDraftPattern_;
    std::optional<MidiControlEvent> midiEventDraft_;
    void tuningPanel();
    void clearGridSettings(const std::string &patternId);
    std::optional<PatternPitchGrid> tuningBuildControls(Form &, ScaleBuildDraft &, const PatternPitchGrid &,
        ScaleAppearance &, std::optional<ScaleBuildSource> &, bool forMarker);
    enum class AppearanceTarget { Marker, MarkerBuilder, TuningBuilder };
    void scaleAppearanceFields(Form &, const PatternPitchGrid &, ScaleAppearance &, float &scroll,
                               bool &octaves, AppearanceTarget, double rootOffset);
    void exportPanel();
    void meterPanel();
    std::string toolbarMessage() const;
    // ---------------------------------------------------------------- file dialogs
    struct FileRequest {
        FileDialogKind kind = FileDialogKind::AudioFile;
        std::function<void(const std::filesystem::path &)> done;
        std::filesystem::path shortcutDirectory;
        FileDialogSpec spec;
    };
    std::optional<FileRequest> fileRequest_;
    // Allows headless UI tests to inject a selection or cancellation.
    std::function<std::optional<std::filesystem::path>(FileDialogKind)> fileChooser_;
    std::filesystem::path fileDirectory_;
    std::optional<std::filesystem::path> fileOverwrite_;
    std::vector<std::filesystem::directory_entry> fileEntries_;
    std::string fileName_, fileAddress_, fileError_;
    float fileScroll_ = 0;
    int fileSelection_ = -1;
    void requestFile(FileDialogKind kind, std::function<void(const std::filesystem::path &)> done,
                     std::filesystem::path shortcutDirectory = {}, std::optional<FileDialogSpec> spec = {});
    void refreshFileDialog();
    void fileDialogPanel();

    std::unordered_set<std::string> effectiveNoteSelection() const {
        auto ids=noteSelection_;
        if(ids.empty() && !selected_.empty()) ids.insert(selected_);
        return ids;
    }
    void deleteInstrumentTrack(std::size_t index);
    void deleteInstrumentTracks(std::span<const std::string> ids);
    void addChannel(const std::string &kind);
    void cloneInstrumentTracks(std::span<const std::string> ids);
    void addFactorySoundFont(const std::string &asset, const std::string &name, double gain=1.);
    std::filesystem::path factorySoundFontMenu(bool enabled, bool replacing = false);
    bool expressionEditorOpen_=false;
    int expressionType_=0,expressionPoint_=-1;
    double expressionBeat_=0,expressionValue_=0,expressionScale_=1,expressionPitchRange_=1200,expressionDragSpan_=1;
    std::string expressionNoteId_;
    std::optional<Document> expressionBefore_;
    void expressionEditorPanel();
    void finishExpressionEdit();
    void applyTheme();
    void savePreferences();
    void setRollCrossTrackNotes(bool visible);
    void setFlatNames(bool);
    void setEnharmonicPreference(int);
    void setShowNoteLabels(bool black, bool visible);
    void noteLabelMenuItems();
    const std::vector<std::string> &pitchClassChoices() const;
    static const std::vector<std::string> &pitchClassChoices(bool flats,bool paired=false);
    enum class SettingsSection {General, Midi, Audio, Theme, Locations, Extensions, About};
    std::unique_ptr<extensions::WorkspaceExtensions> extensions_;
    std::string extensionMessage_, extensionRemoveId_;
    bool extensionTransportPlaying_ = false, extensionTransportPattern_ = false;
    void initExtensions(bool suspended);
    void drawExtensionSettings(Form &);
    void extensionEvent(std::string_view name);
    std::string extensionError(std::string_view message) const;
    void openBasicSettings(SettingsSection section=SettingsSection::General);
    void basicSettingsPanel();
    void drawGeneralSettings(Form &);
    void drawThemeSettings(Form &);
    void drawStorageSettings(Form &);
    void drawAboutSettings(Form &);
    bool basicSettingsOpen_ = false;
    bool adaptiveAboutOpen_ = false;
    bool basicAudioPrepared_ = false;
    SettingsSection settingsSection_=SettingsSection::General;
    int editHistoryLimitDraft_ = 200;
    enum class StorageLocation {Root, Projects, Recordings, Exports, Media, Recovery, Presets, Samples, Plugins, PluginCache, Count};
    using StoragePathSet=std::array<std::filesystem::path,std::size_t(StorageLocation::Count)>;
    StoragePathSet storagePaths_;
    std::array<std::string,std::size_t(StorageLocation::Count)> storagePathDraft_;
    std::vector<std::filesystem::path> previousRecordingDirectories_,previousRecoveryDirectories_;
    std::string storagePathError_;
    std::filesystem::path resolveStorageDirectory(StorageLocation,const StoragePathSet &) const;
    std::filesystem::path storageDirectory(StorageLocation) const;
    void loadStoragePaths();
    void applyStoragePaths(const StoragePathSet &);
    void resetStorageSettingsDraft();
    bool storageSettingsBusy() const noexcept;
    void audioSettingsPanel();
    void openAudioSettings();
    void commitAudioSettings(std::unique_ptr<MiniaudioBackend>,double cursor,bool guided);
    void prepareAudioSettings();
    void drawAudioSettings(Form &);
    void pollSystemAudioOutput();
    std::chrono::steady_clock::time_point nextSystemAudioCheck_{};
    void midiPanel();
    void openMidiPanel();
    void prepareMidiSettings();
    void drawMidiSettings(Form &);
    void refreshMidiDevices();
    void connectMidiDevice(const MidiDevice &,bool waitForInput=false);
    void connectStartupMidi();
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
    void quickQuantize(bool startsOnly);
    void pianoToolsMenu(gui::Rect);
    void pianoToolsShortcuts();
    void pianoToolsPanel();
    void openPianoTool(PianoNoteTool tool,bool immediate=false);
    void applyPianoTool();
    PianoNoteTool pianoTool_=PianoNoteTool::Articulate;
    PianoNoteToolSettings pianoToolSettings_;
    std::string pianoToolPattern_,pianoToolChannel_;
    bool pianoToolsOpen_=false,pianoToolPending_=false;
    int quickQuantizePending_=0;
    bool transposeOpen_=false,velocityAdjustOpen_=false,noteTimeOpen_=false;
    Beat noteTimeOrigin_;
    double noteTimeStart_=0;
    int noteTimeNumerator_=1,noteTimeDenominator_=1;
    bool noteTimeScaleGlide_=true,noteTimeShown_=false;
    int velocityAdjustMode_=0;
    double velocityAdjustPercent_=75;
    int transposeSemitones_=0;
    double transposeCents_=0;
    int quantizeDivision_=16, quantizeNumerator_=1;
    bool quantizeStarts_=true,quantizePopupOpen_=false;
    bool quantizeSoft_=false,quantizeMoveCc_=false;
    int quantizePreset_=0,quantizeTuplet_=0,quantizeCatch_=0,quantizeSafe_=0,quantizeRough_=0,quantizeEndMode_=0;
    std::array<double,4> quantizeGroove_{};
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
    void replaceMidiInput(std::unique_ptr<MidiInputPort>,std::string name={},std::string deviceInterface={},
                          bool waitForInput=false);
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
    void refreshMidiAudio(bool startingMain=false);
    AudioEngine *midiAudioEngine_=nullptr;
    std::array<double,128> midiAudioKeys_{};
    std::array<std::uint16_t,128> midiPressedChannels_{};
    std::size_t midiAudioChannel_=0;
    std::string midiAudioTrack_;
    std::uint64_t midiAudioEpoch_=0,midiAudioGeneration_=0;
    bool midiRouteChanging_=false;
    void releaseMidiNotes(bool resetControllers=false);
    bool hasPluginInputHistory(const Channel &);
    void resetKeyboardAudio(AudioEngine &,std::size_t);
    enum class PendingMonitor { None, Editor, Input, PausedInput };
    PendingMonitor pendingMonitor_=PendingMonitor::None;
    void resumeStoppedMonitor();
    void resumeVisiblePluginEditor();
    void primeMidiControls(AudioEngine &,std::size_t,std::unique_ptr<IInstrument> prepared = {}); // Device must be stopped.
    void prepareKeyboardAudition(std::unique_ptr<IInstrument> preloadedSf2 = {},
                                 std::span<InitialGraphPlugin> sources = {},std::unique_ptr<IInstrument> midiSeed = {},
                                 bool deferHeldKey = false);
    bool auditionGraphMatches(double rate,std::uint32_t bridge,const std::filesystem::path &worker) const;
    std::optional<std::size_t> reusableKeyboardChannel(double rate,std::uint32_t bridge,const std::filesystem::path &worker) const;
    void pollKeyboardSf2();
    bool keyboardNeedsSf2() const;
    bool keyboardSf2Ready();
    void sendKeyboardNote();
    std::unique_ptr<MidiInputPort> midiInput_;
    // A startup port can receive and timestamp input before any sound bank is needed.
    enum class MidiMonitor { Explicit, Waiting, Automatic };
    MidiMonitor midiMonitor_ = MidiMonitor::Explicit;
    std::unique_ptr<PluginProgramInputEpoch::Preload> midiPreload_;
    std::string midiPreloadTrack_;
    std::future<void> retiredMidiPreload_;
    void refreshAutomaticInputPreload(bool graphChanged = false);
    bool midiMonitoring() const noexcept { return midiInput_ && midiMonitor_!=MidiMonitor::Waiting; }
    MidiPerformance midiPerformance_;
    std::vector<MidiDevice> midiDevices_;
    int midiDeviceIndex_ = -1;
    bool midiDevicesEnumerated_=false, startupMidiPending_=false;
    std::string midiPreferredInput_;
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
    bool foldMidiInitialBend_ = true;
    bool midiMain_ = false, midiOutputFailed_ = false, midiExpressionInput_ = false;
    std::size_t midiChannel_ = 0;
    double midiLastHz_ = 0;
    unsigned midiLastKey_ = 0, midiLastChannel_ = 0, midiLastVelocity_ = 0;
    std::string midiTarget_, midiError_, midiConnectedName_, midiConnectedInterface_;
    bool midiHistoryQuarantined_=false; // Raw device history retained, detached from playback until reconnect.
    MidiSysExInbox midiSysExInbox_;
    std::string midiSysExError_;
    unsigned midiSysExInputErrors_=0;

    void recordingPanel();
    void openRecording();
    void inputMonitoringPanel();
    void audioInputControls(Form &, std::string &error);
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
    std::unique_ptr<OutputAudioTap> headlessOutput_;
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
    void compPanel();void compEditor(Form &);void newCompFromTakes(std::optional<std::size_t> channel = {});void newCompFromFile(const std::filesystem::path &);void startCompRender();void applyReadyComp();void loadCompWaveform(const CompTake &);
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
    void prepareMainAudio(double rate,std::uint32_t bridgeFrames,InitialGraphPlugin initial = {},
                          std::span<InitialGraphPlugin> projectSources = {},InitialGraphScore *initialScore=nullptr,
                          RetiringPlugins *retiring=nullptr);
    bool prepareStoppedMainAudio(double rate,std::uint32_t bridgeFrames);
    static std::uintptr_t playbackEditorOwner() noexcept;
    struct PreparedProjectPlugin {
        std::string id;
        std::filesystem::path path;
        std::string state;
        int index=0;
        std::unique_ptr<PluginWorkerAudioClient::Standby> playback,midi;
        std::optional<std::string> inputOrigin;
        std::unique_ptr<IInstrument> native;
        void loadNative(double rate,std::uint32_t bridge,bool captureOrigin,const std::atomic<bool> *stop=nullptr);
        void load(const std::filesystem::path &,double,const PluginLoadStop &,bool captureOrigin,bool preloadMidi,
                  std::uintptr_t editorOwner=0);
        InitialGraphPlugin takePlayback(const std::filesystem::path &,double,std::uint32_t);
        InitialGraphPlugin takeMidi(const std::filesystem::path &,double,std::uint32_t);
    };
    struct ProjectAudioLoad {
        InitialGraphScore score;
        std::shared_ptr<const Document> project;
        struct Source { const Channel *channel; const PluginSlot *effect; };
        std::vector<Source> sources;
        std::vector<InitialGraphPlugin> loaded;
        std::future<InitialGraphPlugin> sourceTask;
        std::future<bool> needsVst2Bridge;
        std::deque<std::future<PreparedProjectPlugin>> isolated;
        std::future<std::vector<PreparedProjectPlugin>> keyboard;
        bool wantsPreview=false;
        bool rollEffects=false,rollSources=false;
        enum class Stage { Sources, Graph, Origins, Midi, Keyboard };
        Stage stage=Stage::Sources;
        std::shared_ptr<std::atomic<bool>> cancel=std::make_shared<std::atomic<bool>>(false);
        InitialGraphPlugin midiSeed;
        std::uint64_t midiSeedGeneration=0;
        std::filesystem::path worker;
        double rate;
        std::uint32_t bridge;
        bool presented=false, addition=false;
        InitialGraphPlugin initial;
    };
    std::deque<std::future<PreparedProjectPlugin>> cancelledPluginLoads_;
    std::deque<InitialGraphScore> cancelledProjectScores_;
    struct PreparedRollPlugins {
        std::shared_ptr<const Document> project;
        std::vector<InitialGraphPlugin> plugins;
        std::filesystem::path worker;
        double rate;
        std::uint32_t bridge;
    };
    std::optional<PreparedRollPlugins> preparedRollPlugins_;
    struct PatternWarmup {
        PreparedRollPlugins result;
        std::shared_ptr<std::atomic<bool>> cancel;
        std::future<std::vector<PreparedProjectPlugin>> task;
    };
    std::deque<PatternWarmup> patternWarmups_;
    // A new effect needs a separate PAT receiver. Its worker may be ready
    // before the primary graph, but never owns an editor or a transport.
    struct EffectImport {
        std::string id;
        std::filesystem::path worker;
        double rate;
        std::shared_ptr<std::atomic<bool>> cancel;
        std::future<std::vector<PreparedProjectPlugin>> task;
    };
    std::optional<EffectImport> effectImport_;
    void discardEffectImport();
    void startKeyboardWarmup(ProjectAudioLoad &);
    void setPreparedRollPlugins(std::optional<PreparedRollPlugins> next=std::nullopt);
    void startPatternWarmup(const ProjectAudioLoad &);
    void pollPatternWarmups();
    bool patternWarmupPending() const;
    bool canRetainOnInsert(double rate, std::uint32_t bridge) const;
    bool canTransferPluginSources();
    bool addedAudioPending_ = false;
    InitialGraphPlugin addedAudioPlugin_;
    void queueAddedAudio(const Document &before);
    bool beginAddedAudioLoad(bool captured=false);
    void beginProjectAudioLoad(bool addition = false);
    void pollProjectAudioLoad();
    void drawProjectAudioLoad();
    bool keepStoppedAudioAfterEdit(const Document &before) const;
    std::filesystem::path pluginWorkerExecutable(bool force=false) const;
    std::filesystem::path offlinePluginWorkerExecutable() const;
    bool openPluginEditor(IInstrument *, bool legacyVst2 = false);
    void handlePluginFailure();
    void reloadPlugins();
    bool pluginFailure_=false,nativeMidiFailure_=false;
    std::vector<AudioOutputDevice> audioOutputs_;
    std::string audioError_, audioInputSettingsError_;
    bool audioSettingsOpen_ = false;
    Document document_;
    History history_;
#ifdef _WIN64
    NativeSourceStaging nativeSourceStaging_{&replacementThreads_};
    // Preview cancellation must never invalidate a pending playback edit.
    NativeSourceStaging keyboardStaging_{&replacementThreads_};
    std::shared_ptr<PreparedPluginSource> keyboardSource_;
#else
    NativeSourceStaging nativeSourceStaging_;
#endif
    AudioEngine engine_, auditionEngine_;
#ifdef _WIN64
    // Separate from the plug-in hosts so a slow DLL cannot delay the
    // preview endpoint. Join before releasing the referenced engine.
    DirectPluginThread previewDeviceOwner_;
#endif
    // There is at most one speculative endpoint open, even through rapid
    // project changes. A late result is useful after SONG has been released.
    struct PreviewOpen {
        AudioDeviceSettings settings;
        std::future<std::unique_ptr<MiniaudioBackend>> task;
        std::chrono::steady_clock::time_point deadline;
        std::weak_ptr<const Document> warmWhenReady;
        std::string heldChannel;
        bool effects=false,sources=false;
        bool matches(const AudioDeviceSettings &current) const {
            return settings.outputId==current.outputId && settings.sampleRate==current.sampleRate &&
                   settings.bufferFrames==current.bufferFrames;
        }
    } previewOpen_;
    bool waitingForPreviewDevice() const {
        return !auditionDevice_ && previewOpen_.task.valid() && previewOpen_.matches(audioSettings_);
    }
    bool collectPreviewDevice();
    std::optional<ProjectAudioLoad> projectAudioLoad_;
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
    RecoveryWriter recoveryWriter_{base_};
    std::string projectPath_, sfPath_;
    std::unordered_set<std::string> noteSelection_;
    std::vector<Note> noteClipboard_;
    bool selecting_ = false, velocityDragging_ = false;
    bool rollSelectionToggle_ = false;
    bool keepNotePositionsOnReferenceEdit_ = false;
    struct EditorViewDrag {
        enum class Kind {Pan, VerticalZoom, HorizontalZoom};
        Kind kind;
        int button;
        double anchor = 0;
        double fraction = 0;
        gui::Cursor cursor() const {
            switch (kind) {
            case Kind::VerticalZoom: return gui::Cursor::ResizeV;
            case Kind::HorizontalZoom: return gui::Cursor::ResizeH;
            default: return gui::Cursor::Hand;
            }
        }
    };
    std::optional<EditorViewDrag> rollViewDrag_, playlistViewDrag_;
    struct RollKeyLabelDraft {
        std::string channelId;
        int key;
        std::string label;
        bool hidePitchName = false;
        bool focus = true;
        double openedAt = 0.;
        std::optional<std::int64_t> tunedPitch;
        std::string pitchName;
    };
    std::optional<RollKeyLabelDraft> rollKeyLabelDraft_;
    struct RollKeyLabelFeedback {
        std::string channelId;
        int key;
        bool awaitingRelease = true;
        double frameTime = 0.;
        float level = 0.f;
        std::optional<std::int64_t> tunedPitch;
        std::string pitchName;
    };
    std::optional<RollKeyLabelFeedback> rollKeyLabelFeedback_;
    void rollKeyLabelPanel();
    int rollControlLane_ = 0;
    float rollControlLaneHeight_ = 0;
    bool canEditNotePan(std::size_t channel);
    struct RollCurveDrag {
        std::size_t index;
        std::string noteId;
        Beat at;
        std::vector<std::size_t> selectedThrough;
        bool appliedBatch = false;
        struct PitchPoint {std::size_t note, point; double cents;};
        std::vector<PitchPoint> pitchPoints;
        double pressBeat = 0;
    };
    std::optional<RollCurveDrag> rollCurveDrag_;
    struct RollVelocityStroke {
        std::string channelId;
        double beat, value;
    };
    std::optional<RollVelocityStroke> rollVelocityStroke_;
    struct RollVelocityRamp {
        std::string patternId, channelId;
        double beat, value;
        std::vector<std::size_t> edited;
        int button = 1;
        int lane = 0;
        std::optional<std::pair<std::size_t, std::size_t>> knot;
        bool moved = false;
    };
    std::optional<RollVelocityRamp> rollVelocityRamp_;
    bool rollRightAudition_=false;
    double rollSelectionBeat_ = 0, rollSelectionRow_ = 0;
    std::unordered_set<std::string> rollSelectionBase_;
    struct RollTimeRange {std::string patternId;double start=0,end=0;bool wholePattern=false;};
    std::optional<RollTimeRange> rollTimeRange_, rollPreview_;
    struct PendingPatternStart {
        RollTimeRange range;
        bool repeat;
        std::optional<std::unordered_set<std::string>> selection;
        std::optional<double> startBeat;
        std::string channel;
        bool captured=false;
    };
    std::optional<PendingPatternStart> pendingPatternStart_;
#ifdef _WIN64
    bool deferPatternLoad(const Document &,double,std::uint32_t,const std::filesystem::path &,
                          std::vector<InitialGraphPlugin> &,const RollTimeRange &,bool,double,
                          const std::unordered_set<std::string> *);
#endif
    // Only the UI owns this transaction. Audio callbacks never see a half
    // edited document, and the saved transport belongs to this edit alone.
    // Join callbacks before reading live states. The graph stays stopped
    // until the receiver states have been committed or explicitly retained.
    struct StopContext {
        bool wasTransportActive,wasActive,wasAuditioning,keepPreparedMidi,keepEditor;
        std::string previousStatus;
    };
    struct AudioGraphEdit {
        enum class Stage { Pause, Apply, Rebuild, Load, Retire, Resume };
        Stage stage=Stage::Pause;
        std::string title, item;
        std::function<void()> apply;
        // Acquire an immutable patch while both audio graphs are stopped.
        // No receiver escapes the graph transaction, including on cancellation.
        struct PitchRead {
            std::function<void(std::optional<std::string>,bool)> finish;
            IInstrument *single=nullptr;
            std::optional<std::string> snapshot;
            std::chrono::steady_clock::time_point start=std::chrono::steady_clock::now();
            bool cancel=false,play=false;
        };
        std::optional<PitchRead> pitchRead;
        struct ClapOutput {
            std::size_t index;
            bool mpe;
            std::future<std::optional<Channel>> task;
            std::optional<Channel> result;
            std::future<void> closing;
        };
        // The stopped graph stays alive while an independent instance checks
        // a patch or new port layout. Poll without capturing the graph again.
        std::function<bool()> pollValidation;
        InitialGraphPlugin validatedPreset;
        bool writingPreset=false;
        std::optional<StopContext> stopping;
        std::unique_ptr<MiniaudioBackend> replacementDevice;
        std::string appliedStatus;
        std::vector<gui::DrawList> backdrop;
#ifdef _WIN32
        std::shared_ptr<PluginGraphInputGuard> inputGuard;
#endif
        std::shared_ptr<StoppedGraphCapture> captures;
        std::exception_ptr captureError;
        struct Import { PluginImport request; InitialGraphPlugin initial; };
        std::optional<Import> incoming;
        RetiringPlugins retiring;
        std::future<void> retiringNative;
        std::size_t retireCount=0;
        std::optional<PendingPatternStart> pattern;
        std::optional<double> anchor;
        std::uint64_t frame=0;
        double rate=0;
        bool presented=false, song=false, paused=false, toolbarPaused=false;
        bool patternPaused=false, modified=false, failed=false, closeRequested=false;
    };
    std::optional<AudioGraphEdit> audioGraphEdit_;
    bool beginAudioGraphEdit(std::string title,std::string item,std::function<void()> apply={});
    void pollAudioGraphEdit();
    void drawAudioGraphEdit();
    void restoreAudioGraphTransport(const AudioGraphEdit &);
    void applyDeleteInstrumentTracks(std::span<const std::string>);
    void addMixerInsert();
    void removeMixerEffect(std::size_t bus,std::size_t slot);
    void applyDeleteMixerInsert(std::size_t bus);
    struct PatternPlaybackCursor { std::string patternId; double beat; };
    std::optional<PatternPlaybackCursor> patternPlaybackCursor_;
    double rollRangeAnchor_ = 0;
    gui::Vec2 rollRangePress_{};
    bool rollRangeMoved_=false, rollRangeShift_=false;
    int rollRangeButton_ = -1;
    bool rollQuantizing_ = false;
    bool toggleRollPlayback();
    void playRollRange(const RollTimeRange &, bool repeat, const std::unordered_set<std::string> *selection = nullptr,
                       std::optional<double> startBeat = std::nullopt,bool continuing=false);
    void startRollPreview(Document, const RollTimeRange &, bool repeat, double resumeBeat,
                          const std::unordered_set<std::string> *selection=nullptr,bool continuing=false);
    void pollLiveBaseTempo();
    Document velocityBefore_;
    std::string status_ = "Ready. Draw between the keys.", selected_;
    using RollNotation = PitchNotation;
    KeyboardLayout rollKeyboard_{};
    std::unordered_map<std::string,std::unique_ptr<KeyboardRows>> rollRows_;
    std::unique_ptr<KeyboardRows> markerReferenceKeys_;
    bool keyboardConfigOpen_=false;
    int keyboardDegree_=0,keyboardLayer_=0,keyboardConfigPage_=0;
    int keyboardAboutEdo_=12;
    std::optional<KeyboardRows> keyboardAboutRows_;
    double keyboardEditBeat_=0.;
    void keyboardConfigMenu();
    void keyboardConfigPanel();
    bool keyboardOriginFields(Form &,KeyboardOrigin &);
    void storeKeyboardConfig();
    KeyboardRows &keyboardRowsFor(const PatternPitchGrid *base,const Marker *marker);
    KeyboardRows &keyboardFaceRowsFor(KeyboardRows &native,const Marker *marker);
    std::vector<Marker> rollKeyboardMarkers(const Pattern &,std::string_view channel);
    const PatternPitchGrid *rollKeyboardBase(const Pattern &) const;
    bool tuningKeyboardFor(const PatternPitchGrid *base,const Marker *marker);
    bool tunedNoteNotation(bool tuningKeyboard) const;
    gui::Rgba keyboardGridColor(const PitchRowDescriptor &);
    gui::Rgba keyboardFaceColor(const PitchRowDescriptor &,bool shoulder=false);
    void drawKeyboardGreyShoulder(const PitchRowDescriptor &,gui::Rect key,bool vertical);
    struct RollNotationOption { RollNotation mode; std::string_view preference; const char *label; };
    static constexpr RollNotationOption rollNotationOptions_[]{
        {RollNotation::TwelveTone, "12-tone", "Default"},
        {RollNotation::Automatic, "automatic", "Automatic"},
        {RollNotation::Kud, "ups-downs", "Ups and Downs Notation"},
        {RollNotation::Lambda, "lambda", "Lambda Ups and Downs Notation"},
        {RollNotation::Reference, "reference-cents", "12-EDO reference + cents"},
        {RollNotation::Color, "color", "Color Notation"},
        {RollNotation::Degree, "degree", "Scale degree"},
        {RollNotation::Frequency, "hz", "Frequency notation (Hz)"},
    };
    RollNotation rollNotation_ = RollNotation::Automatic;
    void setRollNotation(RollNotation mode);
    bool frequencyView() const { return rollNotation_ == RollNotation::Frequency; }
    RollNotation previousRollNotation_=RollNotation::Automatic;
    void toggleFrequencyView() { setRollNotation(frequencyView() ? previousRollNotation_ : RollNotation::Frequency); }
    bool playing_ = false, loop_ = false, dragging_ = false,
         resizing_ = false;
    struct RollNotePlacement {
        Note note;
        std::string pattern;
        gui::Vec2 press;
        bool sizing;
        float sizingX;
    };
    std::optional<RollNotePlacement> rollPlacement_;
    Document dragBefore_;
    std::unordered_map<std::string,std::size_t> rollCloneSources_;
    Beat dragStart_, dragDuration_;
    double dragHz_ = 440, dragPitchRatio_ = 1, dragPitchAnchorRatio_ = 1;
    bool rollPitchLocked_ = false;
    float dragX_ = 0, dragY_ = 0, dragPitchViewOffset_ = 0;
    float rollDragScrollVelocity_ = 0;
    float rollDragTimeScrollVelocity_ = 0;
    std::optional<gui::Vec2> rollErasePoint_;
    float rollRulerScrollVelocity_ = 0;
    gui::Vec2 rollPanSpeed_{}, rollArrowSpeed_{};
    double rollDragScrollTime_ = 0;
    float lowMidi_ = 59.5f, highMidi_ = 76.5f, beatWidth_ = 100, firstBeat_ = 0;
    std::string rollDrumChannel_;
    std::optional<std::pair<float,float>> melodicRollRange_;
    int drumRollTarget_=-1;
    std::string fitRollOnOpen_;
    float playlistBeatWidth_ = 36, playlistFirstBeat_ = 0, playlistRowHeight_ = 46;
    EditorViewportNavigation playlistNavigation_, rollNavigation_;
    static constexpr float playlistMinBeatWidth = 1, playlistMaxBeatWidth = 1440;
    static constexpr float rollMinBeatWidth = 1.5f, rollMaxBeatWidth = 3200;
    unsigned rollNoteColor_ = 0;
    enum class RollTool {Draw, Paint, Delete, Select, Slice, Mute};
    RollTool rollTool_ = RollTool::Draw;
    struct RollSlice {
        gui::Vec2 origin;
        std::string pattern, channel, clickedNote;
        bool moved=false;
    };
    std::optional<RollSlice> rollSlice_;
    std::string rollSlideSource_, rollSlideMenuNote_;
    RollLinkSelection rollLinks_;
    bool rollSlideMode_ = false;
    bool rollPitchLinkMode_ = false;
    bool rollPitchLinkLabelArrows_ = false;
    enum class LinkView { Classic, Adaptive, Elbows };
    LinkView linkView_ = LinkView::Elbows;
    // The bundled fifths lesson opens with the illustrated arrows. Keep its
    // presentation local so a visit never writes over the user's View settings.
    struct FifthsPresentation {
        bool previousSlide,previousLink;
        std::optional<LinkSnapCache> previousSnap;
        bool arrows=true;
        LinkView view=LinkView::Classic;
    };
    std::optional<FifthsPresentation> fifthsPresentation_;
    LinkView &currentLinkView(){return fifthsPresentation_?fifthsPresentation_->view:linkView_;}
    bool &currentLabelArrows(){return fifthsPresentation_?fifthsPresentation_->arrows:rollPitchLinkLabelArrows_;}
    bool rollDegreeNumbers_ = false;
    LinkSnapCache linkSnap_=buildLinkSnap({});
    LinkSnapSettings linkDraft_;
    FjsSettings linkFjsDraft_;
    bool linkFjsResume_=false;
    std::shared_ptr<FjsDraft> linkFjsPending_;
    bool adaptiveMode() const {return rollPitchLinkMode_ && linkSnap_.settings.adaptiveMode;}
    bool manualLinkMode() const {return rollPitchLinkMode_ && !linkSnap_.settings.adaptiveMode;}
    struct AdaptivePreview {
        struct Input {
            Pattern pattern;
            AdaptiveContext context;
            std::map<std::string,std::size_t,std::less<>> positions;
            LinkSnapSettings settings;
            std::vector<LinkCandidate> recent;
        };
        std::shared_ptr<const Input> input;
        std::future<AdaptiveResult> task;
        std::stop_source stop;
        AdaptiveResult result;
        std::string pattern,channel,error,manual;
        std::set<std::string> locked,accepted,flashes,reported;
        std::set<std::pair<std::string,std::string>> ignored;
        std::unordered_set<std::string> selection;
        std::shared_ptr<const std::string> restore;
        gui::Rect rect;
        double flashAt=-1.;
        float scroll=0;
        std::size_t row=0,rangeStart=0;
        std::set<std::size_t> selectedRows;
        bool dirty=true,reset=true,dismissed=false,applied=false,shared=false,raise=false;
    } adaptive_;
    void invalidateAdaptive(bool reset=true);
    void adaptivePanel();
    void adaptiveDrawing(const Pattern &,std::string_view channel,gui::Rect grid,
                         std::span<const std::size_t> visible,
                         const std::function<gui::Vec2(const Note &,bool)> &point,
                         const std::function<const Note *(std::string_view)> &findNote);
    std::string linkSourceNames(unsigned mask,bool compact=false) const;
    bool linkAdvanced_=false;
    struct LinkPreviewState {
        std::optional<LinkSnapSettings> inputs;
        std::optional<PatternPitchGrid> marker;
        std::string period, error;
        double hz=0;
        std::vector<LinkCandidate> rows;
        struct Spelling { TuningRatio ratio; std::string label; };
        std::map<int,Spelling> spellings;
        std::shared_ptr<const NominalCandidates> mapping;
        float scroll=0, formScroll=0, formHeight=0;
        int selected=0;
    } linkPreview_;
    void linkGeneratorPanel(gui::Rect area);
    std::string linkSettingsError_;
    std::vector<LinkCandidate> recentLinks_;
    std::vector<std::pair<std::string,std::string>> linkChoices_;
    void linkSnapSettings(gui::Rect);
    std::shared_ptr<FjsUi> fjsUi_;
    std::shared_ptr<FjsJob> fjsJob_;
    std::shared_ptr<FjsDraft> fjsDraft_;
    std::string fjsQuickPattern_,fjsQuickOrigin_;
    FjsName fjsQuickName_;
    bool fjsQuickNominal_=false;
    void beginFjsEdit(Pattern &,std::string source,const Note *target=nullptr,bool create=false);
    void initFjsDraft(FjsDraft &,Pattern &,const std::string &,const Note *,bool);
    void setFjsDrop(FjsDraft &,const Pattern &,const Note &,bool unison);
    void cycleFjs(Pattern &,const Note &,const Note &,int presses);
    void beginFjsLink(Pattern &,std::string source,const Note &target,bool create,PitchLinkEndpoints,bool unison=false,
                      std::optional<FjsName> direct={});
    void fjsDialog();
    void previewFjsLink(FjsDraft &,const Pattern &,bool previewOnly=false);
    void acceptFjsLink(FjsDraft &,Pattern &);
    void applyFjsSettings(Pattern &,const FjsSettings &,const FjsDraft *details);
    void updateFjsCache(const Pattern &);
    void drawFjsLabel(const Note &,gui::Rect,gui::Rgba);
    void commitFjsMetadata(Document before);
    void rememberLink(const PitchLinkInterval &);
    // One in-flight calculation. Its snapshot and result own all data, so
    // cancelling a gesture or undoing an edit never has to wait for the worker.
    struct LinkAnalysisInput {
        std::shared_ptr<const PitchLinkSnapshot> snapshot;
        std::size_t source=0;
        std::optional<std::size_t> omitted,target;
        double referenceHz=0.;
        std::string preferred;
        LinkCompensationQuery query;
        std::shared_ptr<const PatternPitchGrid> markerGrid;
        bool sameTree(const LinkAnalysisInput &) const;
        bool operator==(const LinkAnalysisInput &) const=default;
    };
    struct LinkAnalysisResult {
        LinkAnalysisInput input;
        std::shared_ptr<const PitchLinkPaths> paths;
        std::optional<PitchLinkPath> path;
        std::vector<std::size_t> route;
        LinkCompensations offers;
        bool failed=false;
    };
    std::future<LinkAnalysisResult> linkAnalysisTask_;
    struct LinkAnalysis {
        std::string pattern,period;
        LinkAnalysisResult current;
        bool pending=false,knownTarget=false,pulse=false;
        std::vector<bool> lit;
        double flashAt=-1.;
    } linkAnalysis_;
    std::string linkReference_;
    const LinkCompensations &analyzeLink(const Pattern &,std::size_t source,std::optional<std::size_t> target,
                                       const PitchLinkInterval &,const std::optional<PitchLinkInterval> &marker,
                                       const std::optional<PitchLinkInterval> &expected,const Marker *active,bool refresh=false);
    struct PitchLinkGesture {
        std::string source;
        bool tail=false, dragging=false;
        std::optional<gui::Vec2> press;
        // Shift reuses the displayed interval, including free (unsnapped) cents.
        std::optional<PitchLinkInterval> previous;
        bool previousSnapped=false;
        bool previousMarker=false;
        std::string previousWarning;
        std::optional<LinkMarkerGrid> marker;
        bool linked=false;
        bool targetTail=false;
        std::string gridMarker;
        std::optional<double> gridTarget;
        std::shared_ptr<FjsDraft> tabDraft;
        bool direct=false;
        double previewHz=0.;
        bool previewVisible=false;
        double tabPressedAt=0.,tabRepeatAt=0.;
        std::optional<LinkCandidate> cycledInterval;
        std::optional<PitchLinkInterval> cycleAnchor;
        double cycleBeat=0.;
        int tabIndex=0;
    } rollPitchLinkGesture_;
    struct PitchLinkEditor {
        std::string source, target, value, error, arrowColor, initialValue;
        int initialKind=0, initialDirection=0;
        int kind=0, direction=0;
        PitchLinkEndpoints endpoints;
        std::optional<Note> draft;
        std::optional<PitchLinkInterval> original;
        std::string expected;
        std::optional<LinkCompensation> chosen;
        std::optional<LinkMarkerGrid> marker;
        double desiredHz=0.;
        bool bypass=false;
        std::shared_ptr<NominalLinkDraft> nominal;
    } rollPitchLinkEditor_;
    bool painting_ = false, erasing_ = false;
    double paintNext_ = 0;
    Document eraseBefore_;
    double harmonicRoot_ = 110, seekBeat_ = 0, lastNoteLength_ = 1;
    double lastNoteVelocity_ = .75;
    enum class TimeGridMode { Fraction, Beat, Bar };
    TimeGridMode timeGridMode_ = TimeGridMode::Fraction;
    static constexpr int defaultSnapDivision = 16;
    int snapDivision_ = defaultSnapDivision, snapNumerator_ = 1;
    void resetTimeGrid();
    int gridNumeratorDraft_=4, gridDenominatorDraft_=4;
    bool customTimeGridOpen_=false;
    double timeGridStep(const MeterPosition &meter) const noexcept {
        if(timeGridMode_==TimeGridMode::Beat)return 4. / meter.denominator;
        if(timeGridMode_==TimeGridMode::Bar)return 4. * meter.numerator / meter.denominator;
        return 4. * snapNumerator_ / snapDivision_;
    }
    std::string timeGridLabel() const;
    float timeGridWidth() const;
    void timeGridControl(gui::Rect);
    void customTimeGridPanel();
    std::string meterNumeratorText_, meterDenominatorText_;
    bool transportClockMode_ = false;
    void markerMeterFields(Form &, int &numerator, int &denominator, bool &customNumerator, bool &customDenominator);
    std::optional<double> playbackAnchor_;
    void setPlaybackCursor(double);
    double playbackCursorLimit() const;
    void stopAtPlaybackAnchor();
    void rememberStoppedPlayback(std::uint64_t frame,double rate,const Document &rendered);
    void saveProjectAs();
    void openProject();
    void saveCurrentProject();
    bool canCollectResources() const;
    void collectResources();
    void openExportSettings();
    void startExport(const std::filesystem::path &path);
    bool audioExportActive() const noexcept { return exportRenderActive_ && !exportMidiActive_; }
    void checkPluginCapture();
    struct ExportCapture;
    void stopForAudioExport(ExportCapture *capture=nullptr);
    void captureStoppedAudioSnapshot(Document &,bool editableAudition,StoppedGraphCapture *staged);
    Document stoppedAudioSnapshot(bool editableAudition);
    Document audioExportSnapshot();
    std::unique_ptr<ExportCapture> exportCapture_;
    struct ExportBackdrop {
        std::vector<gui::DrawList> lists;
        float width=0,height=0;
        bool capturing=false;
    } exportBackdrop_;
    void startProjectAudioExport(std::function<std::string(Document)> render,std::string_view patternId={});
    void pollExportCapture();
    void audioExportModal();
    void pluginPitchWarning(Form &form);
    void pollExport();
    MainThreadTasks pluginMainTasks_;
    std::future<std::string> exportFuture_;
    struct PartStretchJob {std::shared_ptr<const Document> snapshot;std::string clipId;double beats=0;std::filesystem::path output;};
    std::optional<PartStretchJob> partStretchJob_;
    double partStretchRatio_=1, audioFadeBeats_=1;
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
    enum class ExportFormat { Wav, Flac, Ogg, Mp3, M4a, Midi };
    enum class ExportScope { Song, Pattern, Range };
    enum class ExportTail { Trim, Fixed, Automatic };
    int exportFormatIndex_=0, exportScopeIndex_=0, exportTailIndex_=int(ExportTail::Trim);
    int exportRateIndex_ = 1;
    int exportLossyRateIndex_=1, exportAudioChannelIndex_=0, exportFlacDepthIndex_=1;
    int exportBitrateIndex_=3, exportFlacCompression_=5;
    bool exportMasterEffects_=true, exportInsertEffects_=true;
    bool exportRenderActive_=false, exportMidiActive_=false;
    std::optional<bool> exportEncoderAvailable_;
    std::atomic<float> exportProgress_{0};
    std::atomic<float> scorePreviewAudioExportProgress_{0};
    std::filesystem::path exportOutput_, completedExport_;
    std::string exportMessage_;
    int exportEncodingIndex_ = 0;
    AudioMasteringOptions exportMastering_;
    AudioMasteringReport exportMasteringReport_;
    MidiExportReport exportMidiReport_;
    void exportMasteringControls(Form &form, bool allowDither);
    void appendMasteringResult();
    double exportTailSeconds_ = 3;
    bool exportAudibleMidiPreRoll_ = false;
    int exportMidiFormatIndex_ = 0;
    bool exportFixedMidiBend_ = false;
    bool exportMidiTunings_ = false, exportMidiMappings_ = true;
    int exportMidiTuningFormat_ = 0;
    int exportMidiBendSemitones_ = 2;
    double exportSilenceDb_ = -100, exportSilenceSeconds_ = .5;
    bool exportSettingsOpen_ = false;
    bool pluginStateUnsaved_ = false;
    std::shared_ptr<const Document> savedDocument_;
    bool documentUnsaved_ = true;
    bool hasUnsavedChanges() const {return documentUnsaved_ || pluginStateUnsaved_ || !panelCommits_.empty();}
    void refreshSaveState() {fjsUi_.reset();documentUnsaved_ = !savedDocument_ || !(document_ == *savedDocument_);}
    enum class ProjectAction {None, Close, New, Demo, Open, Import};
    std::unique_ptr<Document> pendingImportedProject_;
    enum class SaveChoice {Save, Discard, Cancel};
    ProjectAction pendingProjectAction_ = ProjectAction::None;
    std::filesystem::path pendingProjectPath_;
    bool pendingProjectPopup_ = false, closeApproved_ = false;
    void requestProjectAction(ProjectAction, const std::filesystem::path & = {});
    void completeProjectAction();
    void resolveProjectAction(SaveChoice, const std::filesystem::path & = {});
    void projectGuardPanel();
    void saveTo(const std::filesystem::path &,bool fixedCopy=false);
    bool takeProjectPluginDirty();
    void capturePluginStates(bool saving=false);
    void captureStoppedPluginStates(StoppedGraphCapture *staged,bool *capturedDirty=nullptr);
    void ensurePluginPreview(InitialGraphPlugin initial = {}, bool startDevice = true);
    void applyPluginProgram(unsigned midiChannel,unsigned program,std::optional<std::array<unsigned,2>> bank = {});
    bool canSelectPluginProgramDuringPlayback() const;
    void applyClapOutput(std::variant<std::uint32_t,MpeOutputConfig>);
    void commitClapOutput(std::size_t,bool,Channel);
    bool pollClapOutput(AudioGraphEdit::ClapOutput &change);
    struct PendingProgramSelection {
        Channel source;std::filesystem::path base;std::string project;bool isolated=false,cancelling=false;
        std::optional<std::uint64_t> playbackGeneration;
        std::unique_ptr<PluginPresetPreparationJob> job;
    };
    std::unique_ptr<PendingProgramSelection> pendingProgramSelection_;
    void pollPluginProgramSelection();
    bool enginePreviewing_ = false;
    std::shared_ptr<const Document> preparedDocument_;
    std::shared_ptr<const Document> queuedScoreBefore_,queuedScoreAfter_;
    PlaybackCompiler playbackCompiler_;
    struct StoppedSongPreparation {
        std::shared_ptr<const Document> document;
        std::uint64_t ticket=0,generation=0;
        bool playWhenReady=false;
    };
    std::optional<StoppedSongPreparation> stoppedSong_;
    bool prepareStoppedSong(bool playWhenReady);
    void pollStoppedSong();
    bool cancelPendingSongStart();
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
    void preserveRetiredSourceStates();
    // Final drag and typed values are UI work. A busy native editor
    // can defer its poll without cancelling a gesture already under way.
    struct PanelCommit {
        std::weak_ptr<const void> lifetime;
        std::size_t track,slot;
        std::uint32_t parameter;
        double value;
        enum Kind { Manual, Monitor, Restore, FinalRestore } kind=Manual;
        unsigned failures=0;
        bool automated=false,loopEffect=false;
    };
    std::vector<PanelCommit> panelCommits_;
#ifdef _WIN64
    std::optional<PanelCommit> panelDrag_;
#endif
    bool panelCommitPending(const IInstrument &) const;
    bool pollPanelCommits(std::optional<bool> finishingStopped={});
    bool takeRestorePending() const noexcept;
    void restoreTakeParameter(std::size_t track,std::size_t slot,std::uint32_t id,double initial,
                              bool automated,bool stopped,bool loopEffect=false);
    bool applyTakeRestore(IInstrument &,const PanelCommit &,bool stopped);
    bool releaseTakeEffect(std::uint32_t id);
    void applyInstrumentParameter(std::size_t index,IInstrument *,const PluginParameter &,double value,bool processing);
    bool parameterSlider(const PluginParameterDisplay &,IInstrument &,const PluginParameter &,gui::Rect,
                         bool live,bool processing,bool canAutomate,bool &automate,double &value,
                         std::size_t track,std::size_t slot=SIZE_MAX);
    void pluginPanel(Form &form);
    struct PluginPitchSession;
    std::shared_ptr<PluginPitchSession> pluginPitchSession_;
    // Newly inserted instruments are tracked by id, never by rack position.
    // At most one isolated measurement/preparation job owns CPU at a time.
    struct AutoPitch;
    bool autoPluginPitch_=true;
    std::shared_ptr<AutoPitch> autoPitch_;
    void setAutoPluginPitch(bool);
    void trackPluginPitch(const std::string &id,const std::string *origin=nullptr);
    void pluginPitchEdited(std::size_t channel,bool editorOpened=false);
    void cancelAutoPitch(std::string_view id={});
    void withPitchSnapshot(std::size_t index,std::function<void()> continuation);
    void beginPitchRead(std::size_t index,IInstrument *single,
                        std::function<void(std::optional<std::string>,bool)> finish);
    void pollAutoPitch(IInstrument *checked=nullptr,const std::string *snapshotBytes=nullptr);
    std::string autoPitchStatus() const;
    bool pitchTestReady(std::size_t channel);
    bool pitchTestButton(Form &form, std::size_t channel);
    void openPitchTestSession(std::size_t channel);
    void startPitchTest(std::size_t channel,int hostMode=0,unsigned voices=8);
    void launchPitchTest(std::size_t channel,int hostMode,unsigned voices,pitchTest::Test test,bool staged);
    enum class ManualPitch { Apply, Reset, ClearKeys, Restore };
    void requestManualPitchRoute(std::size_t channel,std::string state,ManualPitch action);
    void finishManualPitchRoute(std::size_t channel,ManualPitch action);
    bool manualPitchPending() const;
    void installPitchRoute(std::size_t channel,const std::string &state,
                           std::unique_ptr<IInstrument> prepared={},const std::string *automaticOrigin=nullptr,
                           const std::string *manualOrigin=nullptr);
    void cancelRunningPitchTest();
    void pluginPitchTestPanel();
    void startPluginAutomationTake(std::size_t effectBus=SIZE_MAX,std::size_t effectSlot=SIZE_MAX);
    // A Value returns true only if the caller should also send it to the live insert.
    bool captureEffectAutomation(std::size_t bus,std::size_t slot,PluginEditKind kind,std::uint32_t id,double value=0);
    void setTakeParameterRead(std::uint32_t id,bool enabled);
    void releaseTakeTimelineRead();
    void startEqAutomationTake(std::size_t bus);
    void captureEqAutomation(EqAutomationTarget target,PluginEditKind kind,double value=0);
    std::size_t eqTakeBus_=SIZE_MAX;
    std::array<double,maxEqBands * 3> eqTakeValues_{};
    std::size_t pluginTakeBus_=SIZE_MAX,pluginTakeSlot_=SIZE_MAX;
    struct PendingPluginEdit {
        PluginEditEvent event;
        std::chrono::steady_clock::time_point deadline;
    };
    std::optional<PendingPluginEdit> pendingPluginEdit_;
    bool deferPluginEdit(const PluginEditEvent &event,bool canWait);
    void pluginAutomationTick(bool finalizing=false,IInstrument *interrupted=nullptr,
                              std::optional<PluginEditEvent> firstEdit={});
    struct EffectTweak {
        std::string id;
        std::uint32_t parameter;
        double value;
        std::uint64_t timestamp;
    };
    std::optional<EffectTweak> lastEffectTweak_;
    IInstrument *matchingEffectPlugin(std::size_t bus,std::size_t slot);
    void rememberEffectTweak(std::size_t bus,std::size_t slot,std::uint32_t parameter,double value,
                             std::uint64_t timestamp=0);
    void lastTweakedEffectMenu(bool direct);
    bool forwardPluginInputParameter(std::size_t channel,std::uint32_t id,double value,std::uint64_t timestampNs=0);
    bool pluginRecordOutput_=false,pluginTakeOutput_=false,pluginTakeTimelineCleared_=false;
    bool pluginTakeEditorClock_=false;
    std::uint64_t pluginTakeStartFrame_=0;
    mutable std::uint64_t pluginTakeClockGroup_=0,pluginTakeClockStamp_=0;
    mutable std::int64_t pluginTakeClockFrame_=-1;
    std::uint32_t pluginTakeLatency_=0;
    double pluginTakeBeatAt(std::uint64_t frame) const;
    std::int64_t pluginTakeEventFrame(const PluginEditEvent &,bool editorClock) const;
    enum class TakeResult { None, Finished, Detached, Failed };
    TakeResult finishPluginAutomationTake(bool keep,bool continuePlayback=false);
    void capturePluginAutomation(std::size_t channel, PluginEditKind kind, std::uint32_t id, double value=0);
    std::unique_ptr<PluginAutomationTake> pluginTake_;
    std::unique_ptr<LoopPlaybackPreview> pluginLoopPreview_,playlistLoopPreview_,patternLoopEdit_;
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
    std::vector<std::uint32_t> pluginTakeParameters_;
    bool harmonics_ = false;
    bool showBlackNoteLabels_ = true, showWhiteNoteLabels_ = true;
    bool rollPitchCache_=true; // Benchmark can disable for same-build comparison.
    bool flatNames_ = false;
    void restoreHistory(bool redo, std::size_t steps=1);
    void finishHistoryRestore(const Document &before,bool redo);
    enum class StopReason { Normal, PlaybackTransition, PluginRestart, ProjectSnapshot };
    std::optional<StopContext> joinForStop(StopReason,bool keepPreparedMidi);
    void completeStop(StopContext,std::uint64_t *frame,StopReason,std::vector<ProgramRestartEdits> *restartEdits);
    void stop(std::uint64_t *stoppedFrame=nullptr, StopReason reason=StopReason::Normal,
              std::vector<ProgramRestartEdits> *restartEdits=nullptr, bool keepPreparedMidi=false);
    void play(int countInBars=0,std::span<const ProgramRestartEdits> restartEdits={});
    TakeResult pause();
    void toggleTransport();
    void toggleToolbarPlayback();
    void setPatternTransport(bool pattern);
    void playCurrentPattern();
    bool patternTransport_ = false;
    void roll();
    void rollEditor(gui::Rect area);
    struct RollPitchRange {
        double low, high;
        bool contains(double hz) const;
        void check(double hz) const;
    };
    RollPitchRange rollPitchRange(bool drums) const;
    void restoreRollPitch(RollPitchRange range,Pattern &,const Note &target,const PitchLink &link);
    std::string rollRevealPitch_;
    struct RollReferencePan {
        std::string noteId;
        double sourceBeat;
        float screenX;
        double startedAt;
        double duration=0;
        gui::Vec2 from{},to{}; // first beat and lowest pitch, at unchanged magnification
    };
    std::optional<RollReferencePan> rollReferencePan_;
    // The selected note owns only the roll viewport, independently of the pan's lifetime.
    struct RollReferenceFocus {
        std::string noteId,clipId;
        PlaybackScroll mode;
    };
    std::optional<RollReferenceFocus> rollReferenceFocus_;
    bool editRollPitchLinks(RollPitchRange range,Pattern &,std::string_view channel,gui::Rect grid,
                            std::size_t noteLayer,const std::unordered_set<std::string_view> &linkedNotes,
                            std::span<const std::size_t> visible,
                            const std::function<gui::Vec2(const Note &,bool tail)> &point,
                            const std::function<std::pair<Note,float>(gui::Vec2)> &draftAt,
                            std::span<const Marker> snapMarkers,const Note *hit,bool left,bool right,
                            bool editable,bool followPointer,bool &handleHovered,
                            std::optional<gui::Rect> linkBox,bool clickLink);
    void zoomRollTime(float beatWidth, double anchor, double offset);
    void zoomRollPitch(float span, double anchor, double fraction, float minPitchSpan);
    gui::Vec2 updateRollViewDrag(gui::Rect grid, bool overEditor, bool overKeys, bool overRuler,
                                float minPitchSpan, bool canStart);
    void scrollRollView(gui::Rect grid, float minPitchSpan);
    void seekRollPlayback(double localBeat, double songBeat);
    void rollNavigationShortcuts(float gridWidth);
    void rollSelectionShortcuts(double pointerBeat, double cursorBeat);
    void selectRollByColor();
    bool rollEditorActive() const;
    bool &rollPitchSnap();
    static gui::Rgba noteColor(unsigned index, const gui::Theme &theme);
    std::string rollEditorId_;
    std::optional<bool> rollEditorPitchSnap_;
    std::optional<RollTimeRange> editorSongRange(const Pattern &) const;
    std::optional<RollTimeRange> rollEditorLoopDraft_;
    double rollEditorAuditionUntil_=0.;
    void extensionRollEditor(gui::Rect);
    void extensionRollAction(std::string_view,const nlohmann::json &);
    void convertRollNoteTuning();
    void finishRollNoteDrag();
    void syncRollArrangement(const Document &before);
    void finishRollVelocityDrag();
    void finishRollErase();
    PatternPitchGrid &patternPitchGrid(const std::string &patternId);
    static std::string readScalaFile(const std::filesystem::path &);
    static TuningScale readTuningScale(const std::filesystem::path &);
    static void writeScalaFile(const std::filesystem::path &, const std::string &);
    void exportTuningFile(const std::filesystem::path &, const std::string &patternId = {});
    void importTuningFile(const std::filesystem::path &, const std::string &patternId = {});
    void auditionKey(int, double velocity);
    std::string scaleEditorText_;
    std::string scaleEditorError_, scaleEditorPatternId_, scaleRootPatternId_;
    bool tuningOpen_ = false, scaleEditorOpen_ = false, scaleRootOpen_ = false;
    bool tuningPatternScope_ = false;
    std::optional<MarkerScaleFamily> tuningExpandedScaleFamily_;
    std::optional<HistoricalTuningGroup> tuningExpandedHistoricalGroup_;
    bool tuningPresetNoticeShown_ = false;
    int scaleRootClass_=0,scaleRootOctave_=4;
    double scaleRootOffset_=0;
    RootOffsetInput tuningRootInput_, scaleRootInput_;
    float tuningScroll_ = 0;
    ScaleBuildDraft tuningBuilder_;
    void playlist();
    void playlistEditor(gui::Rect area, bool front);
    void playlistPicker(gui::Rect area);
    struct ArrangementColorTarget {
        int row = -1;
        std::string patternId;
        std::optional<std::string> automationId{};
        bool audio = false;
        std::vector<std::string> pickerIds;
        std::vector<int> trackRows;
    };
    std::unordered_set<int> playlistTrackSelection_;
    void playlistTrackBatchMenu(gui::Rect head, int row, gui::Rgba preview,
                                std::optional<std::uint32_t> color);
    struct ArrangementColorDraft { ArrangementColorTarget target; std::string hex; float hue, saturation, value; };
    struct ArrangementRenameDraft { int row; std::string text; bool focus = true; };
    std::optional<ArrangementColorDraft> arrangementColorDraft_;
    std::optional<ArrangementRenameDraft> arrangementRenameDraft_;
    std::optional<int> arrangementDeleteRow_;
    void arrangementEditPanels();
    void arrangementColorMenu(const ArrangementColorTarget &target, gui::Rgba preview,
                              std::optional<std::uint32_t> overrideColor, bool editable);
    void setArrangementColor(const ArrangementColorTarget &target, std::optional<std::uint32_t> color);
    void setArrangementTrack(int row, ArrangementTrack track);
    void toggleArrangementSolo(int row);
    void removeArrangementRow(int row);
    void removeArrangementRows(std::span<const int> rows);
    struct BatchDeleteDraft {
        enum class Kind { Instruments, Patterns, Audio, Automation, ArrangementRows };
        Kind kind;
        std::vector<std::string> ids;
        std::vector<int> rows;
    };
    std::optional<BatchDeleteDraft> batchDeleteDraft_;
    void batchDeletePanel();

    void removePlaylistAutomation(std::string_view laneId);
    void placePlaylistAutomation(std::string_view laneId, int row, double beat);
    void moveInstrumentTrack(std::size_t from, std::size_t to);
    enum class PlaylistPickerTab { Patterns, Audio, Automation };
    PlaylistPickerTab playlistPickerTab_ = PlaylistPickerTab::Patterns;
    bool playlistPickerOpen_ = true;
    std::string playlistAudioSourceId_;
    void channelAudioClipRollButton(Form &,const Channel &,bool busy);
    void openAudioClipRoll(const Pattern &,const Channel &,const Clip *);
    void syncAudioClipArrangement(const Document &before);
    std::vector<std::string> playlistPatternSelection_, playlistAudioSelection_, playlistAutomationAssetSelection_;
    struct PlaylistPickerDrag {
        PlaylistPickerTab tab;
        std::vector<std::string> ids;
    };
    std::optional<PlaylistPickerDrag> playlistPickerDrag_;
    void startPlaylistPickerDrag(PlaylistPickerTab tab, std::vector<std::string> &selection,
                                 const std::string &id, const std::string &name);
    void playlistPickerBatchMenu(gui::Rect row, PlaylistPickerTab tab,
                                 const std::vector<std::string> &ids, bool editable);
    void placePlaylistPickerGroup(int row, double beat);
    struct AudioClipDraft {
        enum class Action { Rename, Delete, Group, RenameGroup };
        Action action;
        std::vector<std::string> ids;
        std::string text;
        bool focus = true;
    };
    std::optional<AudioClipDraft> audioClipDraft_;
    void playlistAudioPicker(gui::Rect view, bool editable);
    void audioClipEditPanel();
    const Pattern *playlistAudioSource(std::string_view id) const;
    Clip makeArrangementAudioClip(const Pattern &pattern,int row,double beat) const;
    float playlistPickerScroll_ = 0;
    double playlistAutomationDragOffset_ = 0;
    std::optional<std::string> playlistAutomationSelection_;
    Clip makeArrangementPatternClip(const Pattern &pattern, int row, double beat) const;
    void tempoPanel();
    struct TempoEstimate { double bpm = 0, score = 0; };
    struct AudioTempoResult { double seconds = 0; std::array<TempoEstimate, 5> candidates; };
    struct AudioTempoDraft {
        std::filesystem::path path;
        std::string channel, asset, error;
        AudioTempoResult result;
        int range = 0, input = 0;
        double bpm = 120, beats = 4;
        bool fit = false, open = true;
    };
    bool tapTempoOpen_ = false;
    std::vector<double> tempoTaps_;
    int tapTempoMeter_ = 2;
    unsigned tapTempoBeat_ = 0;
    double tappedBpm_ = 0;
    std::optional<double> tapPadHeldSince_;
    std::optional<AudioTempoDraft> audioTempoDraft_;
    std::future<AudioTempoResult> audioTempoJob_;
    std::string audioTempoMenuClip_;
    void tempoToolsPanels();
    void startAudioTempo(std::filesystem::path path, const Channel *channel, bool fit);
    void applyAudioTempo(const AudioTempoDraft &, double bpm, bool fit);
    void applyToolBpm(double bpm);
    bool tempoOpen_ = false;
    const Document &renderedTimeline() const noexcept;
    double playbackBeat() const;
    // Shared only by the views painted in this frame. Editing and transport
    // commands continue to use playbackBeat() and the engine position.
    std::optional<double> songPlayhead_, previewPlayhead_;
    double playheadBeat() const;
    void samplePlayheads();
    double tempoEdit_ = 120, tempoEditBeat_ = 0;
    void automationPanel(gui::Rect area);
    void tempoAutomationCanvas(gui::Rect area, bool floating = false);
    struct AutomationGraphView {
        std::string laneId;
        std::optional<std::pair<double, double>> values;
        std::optional<float> beatWidth;
        float firstBeat = 0;
        gui::Vec2 panSpeed{}, arrowSpeed{};
        double panTime = 0;
    };
    AutomationGraphView automationGraphView_, floatingTempoGraphView_;
    gui::Id automationPanWidget_ = 0;
    gui::Vec2 automationEdgeVelocity_{};
    double automationViewTime_ = 0;
    void updateAutomationGraphView(AutomationGraphView &, gui::Id, gui::Rect, float &firstBeat, float &beatWidth,
                                   double &low, double &high, double minValue, double maxValue, bool editable);
    bool automationDeleteKey(bool focused, bool hasPoints, bool &all, std::string &point);
    bool automationKeyboardFocus_ = false, automationAll_ = false, tempoAll_ = false;
    std::string tempoPoint_, automationLaneId_;
    struct AutomationClipDraft { std::string id, name; bool remove = false, focus = true; };
    std::optional<AutomationClipDraft> automationClipDraft_;
    void automationClipMenu(gui::Rect row, const AutomationLane *lane, std::string_view name, bool editable);
    void automationClipEditPanel();
    struct AutomationValueDraft {
        std::string lane, point, text, unit;
        double low, high;
        bool focus = true;
        std::optional<Beat> noteCurveAt;
        bool noteCurveVolume = false;
        int notation = 0;
        PitchOffsetText offsetText;
    };
    std::optional<AutomationValueDraft> automationValueDraft_;
    void beginAutomationValueEdit(std::string lane, std::string point, double value, double low, double high, const char *unit);
    void automationValueEditPanel();
    void deleteAutomationClip(std::string_view id);
    gui::Rgba automationClipColor(const AutomationLane *lane) const;
    gui::Id automationDragWidget_ = 0;
    gui::Vec2 automationPointPress_{};
    float automationHeight_ = 190.f;
    bool rackStepView_ = false;
    int builtinEffectTab_ = 0;
    std::string rackPatternId_;
    std::string rackPatternDeleteId_;
    struct PatternNameDraft { std::string id, name; bool focusName = true; std::string insertBefore{}; };
    void beginRackPatternCreate(std::string_view insertBefore = {});
    void commitPatternList(Document next, std::string newPatternId = {});
    void revealPlaylistPosition(int row, double start, double end);
    std::optional<PatternNameDraft> rackPatternNameDraft_;
    std::size_t activeUserPatternIndex();
    void rackPatternDeletePanel();
    void rackPatternNamePanel();
    void reconcilePatternSelection(const Document &before);
    void reconcileDocumentEditors(const Document &before);
    struct AutomationPointAction {
        enum class Kind { Delete, SetShape, Link };
        Kind kind;
        AutomationShape shape;
    };
    std::optional<AutomationPointAction> automationPointMenu(gui::Rect plot, AutomationShape shape, bool tempo, bool editable,
                                                           bool allowDelete = true, bool allowSlideLink = false);
    std::vector<const AutomationLane *> orderedAutomationClips() const;
    std::string automationLabel(const AutomationLane &lane) const;
    void openAutomationClip(const AutomationLane *lane);
    void openAutomationEditor(int target);
    void selectTempoAutomation();
    void selectMixAutomation(std::size_t index, bool pan, bool mixerBus);
    void ensureAutomation(std::string owner, std::string key, double value, std::string name = {});
    void linkAutomationToPattern(AutomationLane &lane);
    std::pair<Beat, Beat> automationRange() const;
    std::optional<Beat> automationEditBeat(double beat, double minimum = 0., double maximum = 1000000.) const;
    void drawAutomationTimeGrid(gui::Rect plot, double firstBeat, float beatWidth, bool barLabels = false);
    std::string mixerAutomationLane_;
    struct AutomationClipDrag { std::string laneId; float pointerX; double start; };
    std::optional<AutomationClipDrag> automationClipDrag_;
    void finishAutomationDrag();
    bool automationVisible_ = false, automationDragging_ = false;
    bool automationTransformOpen_ = false;
    int automationParameter_ = 0;
    std::uint32_t automationPluginId_=0;
    std::string automationEffectId_;
    void selectEffectAutomation(const std::string &id,std::uint32_t parameter,double value,
                                 std::string_view parameterName = {});
    EqAutomationTarget automationEq_{0,1,EqParameter::GainDb};
    void selectEqAutomation(EqAutomationTarget target);
    std::string automationPoint_;
    Document automationBefore_;
    double automationPreview_=0;
    std::optional<AutomationLane> automationClipboard_;
    Beat automationTransformOrigin_;
    double automationTransformStart_=0;
    int automationTransformNumerator_=1,automationTransformDenominator_=1;
    static void appendSamplePart(Document &, std::size_t channel, double at, const SampleFileInfo &,
                                 double offsetSeconds = 0, bool recordedTake = false);
    void selectImportedAudio();
    void invalidateWaveforms(const std::string &asset = {});
    void pollPlaylistWaveform();
    const std::vector<float> *playlistWaveform(const std::string &asset);
    std::atomic<bool> playlistWaveformCancel_{false};
    std::future<std::vector<float>> playlistWaveformJob_;
    std::string playlistWaveformAsset_;
    std::unordered_map<std::string, std::vector<float>> playlistWaveforms_;
    void importAudioClip(const std::filesystem::path &, double, int,double sourceOffsetSeconds=0);
    void importAudioClips(std::span<const std::filesystem::path>, double, double sourceOffsetSeconds=0,
                          bool recordedTake=false);
    double playlistBeatAt(float x, std::optional<bool> bypassSnap = {}) const;
    void playlistSlice(gui::Rect grid,float rowHeight,float trackOffset,int rowCount,bool enabled);
    std::optional<gui::Vec2> playlistSliceStart_;
    struct PlaylistEraseSweep {
        gui::Vec2 press;
        double beat, row;
        std::string clicked;
        std::optional<std::string> clickedAutomation;
        bool audioMenuOnClick = false;
        bool moved = false;
        float verticalSpeed = 0;
        std::unordered_set<std::string> clips;
        std::unordered_set<std::string> automation;
    };
    std::optional<PlaylistEraseSweep> playlistEraseSweep_;
    double snapPlaylistBeat(double beat, bool bypass) const;
    double playlistBarEnd(const MeterPosition &) const;
    std::pair<double, double> playlistSnapNeighbors(double beat) const;
    void finishPlaylistRangeDrag();
    void finishPlaylistClipDrag();
    void deletePlaylistClips(const std::unordered_set<std::string> &ids,
                             const std::unordered_set<std::string> &automationIds = {});
    bool rangeDragging_ = false;
    int playlistRangeButton_ = -1;
    gui::Vec2 playlistRulerPress_{};
    bool playlistRangeShift_ = false;
    struct LoopRangeActivation {
        std::uint64_t token;
        bool explicitRange;
        Beat start,end;
        bool targets(const Document &d) const {return d.loopRange==explicitRange && d.loopStart==start && d.loopEnd==end;}
    };
    std::optional<LoopRangeActivation> loopRangeActivation_;
    void clearLoopRangeActivation();
    void toggleLoop();
    void setMetronomeEnabled(bool enabled);
    struct PlaylistLoopRange {Beat start,end;bool preserveTakeStatus=false;};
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
    float trackOffset_ = 0; // Fractional tracks keep vertical scrolling continuous at any zoom.
    std::string clipSelection_;
    bool partPropertiesOpen_ = false;
    RollTool playlistTool_ = RollTool::Draw;
    bool clipDragging_ = false, clipResizing_ = false;
    bool playlistPainting_ = false, playlistSelecting_ = false;
    bool playlistDragCloned_ = false;
    bool playlistCtrlBoxClick_ = false;
    gui::Vec2 playlistDragOrigin_{}, playlistPaintAt_{}, playlistSelectOrigin_{};
    float playlistSelectionScrollSpeed_ = 0;
    double playlistDragOriginBeat_ = 0;
    float playlistDragScrollVelocity_ = 0;
    float playlistClipScrollSpeed_ = 0;
    gui::Vec2 playlistPanSpeed_{}, playlistArrowSpeed_{};
    double playlistDragScrollTime_ = 0;
    bool playlistOwnsClipDrop_ = false;
    double playlistBrushStart_ = 0, playlistBrushSize_ = 4;
    int playlistDragRowShift_ = 0;
    std::unordered_set<std::string> playlistClipSelection_, playlistSelectionBase_;
    struct PlaylistClipboard {
        std::vector<Clip> clips;
        std::vector<Pattern> sources;
        std::vector<Marker> markers;
    } playlistClipboard_;
    struct PlaylistClipDrag { std::string id; Beat start, length; int row; };
    std::vector<PlaylistClipDrag> playlistDragClips_;
    Document clipBefore_;
    void inspector(Form &form);
    void browser(gui::Rect area);
    void mixerPanel();
    void mixerInsertPanel(gui::Rect area);
    bool canDeleteMixerInsert(std::size_t bus) const;
    void deleteMixerInsert(std::size_t bus);
    void updateMixerTopologyUi(const Document &before, std::optional<std::size_t> deletedBus = std::nullopt);
    void refreshBrowser();
    void refreshResourceLibrary();
    void showResourceLibrary(bool practice=false);
    void openBrowserDirectory(const std::filesystem::path &);
    struct BrowserTag {
        std::string name;
        std::vector<std::filesystem::path> assets;
    };
    void useBrowserPlugin(const std::filesystem::path &, std::optional<std::size_t> replace = {},
                          std::optional<std::size_t> bus = {});
    void loadBrowserPreferences();
    void saveBrowserPreferences(int historyLimit,std::span<const AssetEntry> favorites,std::span<const BrowserTag> tags) const;
    void drawEditHistory(gui::Rect);
    void toggleBrowserFavorite(const AssetEntry &);
    void browserContextMenu();
    void browserDialogs();
    void placeBrowserAsset(const std::filesystem::path &);
    void queueBrowserRecycle(const AssetEntry &);
    std::optional<std::string> browserRecycleBlock(const AssetEntry &) const;
    void recycleBrowserAsset(const AssetEntry &);
    void useAsset(const std::filesystem::path &, std::optional<std::size_t>,bool channelOnly=false);
    bool assetDropTarget(gui::Rect r, std::optional<std::size_t>); // Consumed: caller must stop using old document references.
    // A file preview must never replace the running PAT or MIDI audition graph.
    struct AssetPreview {
        AudioEngine engine;
        std::unique_ptr<MiniaudioBackend> device; // Stop callbacks before destroying the engine.
        std::filesystem::path file;
    };
    std::unique_ptr<AssetPreview> assetPreview_;
    void previewAsset(const std::filesystem::path &);
    void stopAssetPreview(bool completed=false);
    void pollAssetPreview();
    void keyboardOn(double hz, double velocity = .8, bool rollKey = false);
    void keyboardOff();
    bool typingPianoAvailable();
    void typingPianoKeyboard();
    bool typingPiano_ = false;
    gui::Key typingPianoKey_ = gui::Key::None;
    std::filesystem::path browserDirectory_, selectedAsset_;
    enum class BrowserTab {Files,History,Favorites};
    BrowserTab browserTab_=BrowserTab::Files;
    std::array<float,3> browserScroll_{};
    bool historyFollowLatest_=true;
    std::vector<AssetEntry> browserEntries_,browserFavorites_;
    struct BrowserResourceGroup {
        std::string folder, title;
        std::vector<AssetEntry> entries;
        std::vector<BrowserResourceGroup> children;
        std::size_t count=0;
        bool expanded=false;
    };
    std::vector<BrowserResourceGroup> browserResources_;
    float browserResourceScroll_=0;
    bool browserResourcesOpen_=true, browserLocalOpen_=true;
    std::vector<BrowserTag> browserTags_;
    std::optional<AssetEntry> browserContext_,browserRecycle_;
    struct BrowserTagDraft {
        std::filesystem::path asset;
        std::string name,error;
        int index=-1; // -1 adds or assigns a tag; otherwise rename that tag.
        bool focusName=true;
    };
    std::optional<BrowserTagDraft> browserTagDraft_;
    static constexpr int maxEditHistoryLimit_=10000;
    int editHistoryLimit_=200;
    std::string browserPath_, browserSearch_, browserError_;
    std::optional<Document> mixBefore_;
    std::optional<Document> pointerEditBefore_;
    bool paused_ = false, toolbarPaused_ = false, keyboardMain_ = false;
    bool autoPreview_ = true, mixerDetails_ = false, auditioning_ = false, mixEdited_ = false;
    int activeKey_ = -1, mixerSelection_ = 0;
    std::string auditionChannel_;
    std::size_t auditionChannelIndex_=0;
    struct AuditionGraph {
        std::shared_ptr<const Document> score;
        std::filesystem::path root,worker;
        std::uint64_t generation;
        bool range;
    };
    std::optional<AuditionGraph> auditionGraph_;
    bool scorePreviewOpen_ = false, scorePreviewPlaying_ = false, scorePreviewExporting_ = false;
    int scorePreviewTab_ = 0;
    bool scorePreviewShowTree_ = true, scorePreviewShowInspector_ = true, scorePreviewPreferTree_ = true;
    bool scorePreviewAdvanced_ = false, scorePreviewInfo_ = false;
    bool scoreChordAboutOpen_ = false, scoreChordDetailsOpen_ = false;
    ScoreChordCache scoreChordCache_;
    ChordAnnotations scoreMidiChordAnnotations_;
    std::string scoreChordEditKey_, scoreChordDraft_, scoreChordSearch_;
    std::string scoreChordEditError_;
    int scoreChordManualRoot_ = 0;
    bool scorePreviewLoop_ = false, scorePreviewMuted_ = false;
    std::array<std::unique_ptr<gui::Font>, 2> scorePreviewTitleFonts_;
    float scorePreviewTreeScroll_ = 0;
    std::array<float, 3> scorePreviewStyleScroll_{}, scorePreviewOptionsHeight_{};
    double scorePreviewPosition_ = 0;
    gui::Vec2 scorePreviewViewPan_{};
    bool scorePreviewViewDragging_ = false;
    std::optional<double> scorePreviewScrub_;
    enum class ScoreRangeDrag { None, Start, End, Move };
    ScoreRangeDrag scoreRangeDrag_=ScoreRangeDrag::None;
    ScorePreviewRange scoreRangeAnchor_;
    double scoreRangeGrab_=0.;
    ScorePreviewExportPlayback scorePreviewExportPlayback_;
    bool scorePreviewResumeAfterScrub_ = false;
    std::optional<bool> scorePreviewArrowResume_;
    std::string scorePreviewTimeInput_;
    std::string scorePreviewName_, scorePreviewError_;
    std::shared_ptr<const Document> scorePreviewMidi_;
    // Unfiltered input, before preview-only track selection and clip placement.
    std::shared_ptr<const Document> scorePreviewProject_;
    struct ScorePreviewAudio {
        std::shared_ptr<const ScorePreviewSoundtrack> soundtrack;
        AudioEngine engine;
        std::unique_ptr<MiniaudioBackend> device;
        double rate = 48000;
        unsigned openingFrames = 256;
        double position() const;
        double presentationPosition(double leadIn) const;
        void seek(double seconds);
    };
    std::unique_ptr<ScorePreviewAudio> scorePreviewAudio_;
    std::future<std::unique_ptr<ScorePreviewAudio>> scorePreviewSeek_;
    bool scorePreviewStartAfterSeek_ = false;
    struct ScorePreviewLoad {
        std::filesystem::path midi;
        // Absent keeps this MIDI's soundtrack. An empty path restores its instruments.
        std::optional<std::filesystem::path> replacement;
        double position = 0.;
        bool resetSource = false, currentProject = false, playWhenReady = false;
        std::shared_ptr<const Document> project;
        std::chrono::steady_clock::time_point startAfter;
        struct Result {
            std::shared_ptr<const Document> midi;
            std::shared_ptr<const ScorePreviewScene> scene;
            std::unique_ptr<ScorePreviewAudio> audio;
        };
        std::future<Result> work;
    };
    std::optional<ScorePreviewLoad> scorePreviewLoad_;
    std::unordered_set<std::string> scorePreviewExcluded_;
    std::unordered_set<std::string> scorePreviewExpanded_;
    std::optional<std::pair<std::string, std::string>> scorePreviewLayerDrag_;
    std::shared_ptr<const ScorePreviewScene> scorePreviewScene_;
    std::optional<ScorePreviewLayers> scorePreviewLayers_;
    ScorePreviewSettings scorePreviewSettings_;
    std::optional<TonnetzView> tonnetzDraft_;
    std::string tonnetzBound_,appearanceBound_,jiBound_;
    PitchOffsetText tonnetzOffsetText_;
    void tonnetzControls(Form &);
    void openScorePreview();
    void scorePreviewPanel();
    void scoreChordAbout(Form &);
    void scoreChordDetails(Form &, bool activeFrame);
    void refreshScorePreview(bool currentProject = false, std::filesystem::path midi = {},
                             std::optional<std::filesystem::path> replacement = {});
    void pollScorePreviewLoad();
    void pauseScorePreview();
    double scorePreviewDuration() const;
    void updateScorePreviewOutput();
    void startPreparedScorePreview();
    std::shared_ptr<const Document> scorePreviewProjectInput(bool startingPlayback);
    void playScorePreview(double seconds, bool checkProject = true);
    void startScorePreviewExport(std::filesystem::path);
    bool auditionStateEditable() const noexcept {
        return !rollPreview_ && (!auditionGraph_ || !auditionGraph_->range ||
            (auditioning_ && !auditionChannel_.empty() && auditionGraph_->score->channels.size()==1 &&
             auditionGraph_->score->automation.empty()));
    }
    struct Sf2KeyboardLoad {
        Channel source;
        std::filesystem::path root;
        double rate;
        std::future<std::unique_ptr<IInstrument>> future;
    };
    std::optional<Sf2KeyboardLoad> keyboardSf2Load_;
    std::string keyboardSf2PendingChannel_;
    std::uint64_t keyboardId_ = 0, previewCounter_ = 1;
    std::uint64_t linkPreviewId_ = 0;
    double linkPreviewUntil_ = 0.;
    double nextLinkAttack_ = 0.;
    bool keyboardRollKey_ = false;
    double keyboardHz_ = 0;
    double keyboardVelocity_ = .8;
    std::size_t keyboardChannel_ = 0;
    bool editCommitted_ = false;
    float effectsScroll_ = 0;
    std::unordered_set<std::string> effectsExpanded_;
    std::vector<gui::Rect> trackDropRects_, playlistTrackDropRects_;
    std::vector<gui::Rect> rackMidiRows_;
    gui::Rect rackMidiDropRect_{};
    std::optional<std::string> rackFilter_; // Empty string selects ungrouped channels.
    struct RackGroupDraft {std::string oldName, name; bool focus = true;};
    std::optional<RackGroupDraft> rackGroupDraft_;
    void rackGroupsBar(gui::Rect area, bool editable);
    void rackGroupPanel();
    struct MidiImportDraft {
        std::shared_ptr<const ImportedMidi> midi;
        std::string name, channelId, patternId;
        std::string tuningFile, mappingFile, tuningLabel;
        float scroll = 0;
        std::optional<TuningScale> tuning;
        std::optional<KeyboardMapping> mapping;
        // Pitch of 1/1 and MIDI key alignment are independent.
        int rootNote = 0, rootOctave = 4;
        double rootOffset = 0.;
        RootOffsetInput offsetInput;
        int anchorKey = 60, anchorDegree = 0, anchorOctave = 4;
        std::vector<std::string> degreeLabels;
        std::vector<double> degrees;
        int unisonKey() const {
            return anchorKey-anchorDegree-(anchorOctave-rootOctave)*int(degreeLabels.size());
        }
        double rootCents() const {return (rootNote-9)*100.+(rootOctave-4)*1200.+rootOffset;}
        bool multipleParts = false, splitParts = true;
        int track = 0, source = 0;
        std::optional<int> playlistRow;
        Beat playlistStart;
        std::string error;
        std::array<bool,16> channels;
        bool tempo, meters, merge = true;
    };
    std::optional<MidiImportDraft> midiImportDraft_;
    void setMidiImportTuning(const std::filesystem::path &);
    void setMidiImportMapping(const std::filesystem::path &);
    void beginMidiImport(const std::filesystem::path &, std::optional<std::size_t>, bool fromRoll = false);
    void beginPlaylistMidiImport(const std::filesystem::path &,gui::Vec2,std::optional<bool> bypassSnap={});
    void midiImportPanel();
    void applyMidiImport(const MidiImportDraft &);
    gui::Rect rollInstrumentDropRect_, rollDropRect_{}, rollGridRect_{}, playlistDropRect_{};
    const std::string *channelSettingsDropId(gui::Id layer) const;
    int eqDragBand_ = -1, eqDragBus_ = -1;

    void changed(const Document &);
    void setEffectInputRoutes(std::size_t,std::size_t,std::vector<PluginInputRoute>);
    void changed(Document &&, bool keepKeyboardAudition = false);
    void updatePlaybackAfterEdit(const Document &,bool retry=false);
    Note *selectedNote();
    std::vector<std::pair<std::string, std::string>> licenseTexts_;
    int licenseIndex_ = 0;
    float licenseScroll_ = 0;
    std::size_t channelIndex_ = 0;
    bool builtinEffectsOpen_=false;
    void builtinEffectsPanel();
    void builtinEqPanel(Form &form, std::size_t bus, bool editable);
    bool oscilloscopeOpen_=false;
    void oscilloscopePanel();
    struct ScopeDisplay {
        OutputAudioTap::Stereo samples{}, pending{};
        unsigned frames=0;
        double rate=0, frequency=130.812783;
        int channel=0;
        bool pattern=false, preview=false, capturing=false, frozen=false, overlay=true, autoGain=true;
    };
    std::unique_ptr<ScopeDisplay> scopeDisplay_;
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
    void startWaveform(std::optional<std::size_t> channel = {});
    void pollWaveform();
    std::filesystem::path sf2Path(std::optional<std::size_t> channel = {}) const;

  public:
    AppShell(std::filesystem::path base, std::filesystem::path user, bool enableDevice, bool suspendExtensions = false,
             bool shareGuiVst2Owner = false);
    ~AppShell();
    void setEditHistoryLimit(int limit);
    void draw(gui::Gui &gui);
    void cancelKeyboardAudition() {keyboardOff();}
    void requestClose() {requestProjectAction(ProjectAction::Close);}
    bool closeApproved() const {return closeApproved_;}
    void dropFile(const char *path, float x = -1, float y = -1, std::optional<bool> altAtDrop = {});
    std::optional<std::size_t> instrumentDropTrack(gui::Id layer, gui::Vec2 point) const;
    void dropFiles(std::span<const gui::FileDrop>);
    void configureUi(Language language, bool light, bool persist = true);
    void setUiLanguage(std::string_view choice, bool persist = true);
    void setSystemLocale(std::string_view locale);
    void setUiTheme(std::string_view id, bool persist = true);
    bool themedWindowFrame() const noexcept { return currentTheme_.windowFrame != 0; }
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
