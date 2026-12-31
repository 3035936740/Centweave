// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "ui/AppShell.h"
#include "core/IntervalMapping.h"
#include "core/Fjs.h"
#include "ui/ExampleProjects.h"
#include "ui/PlayheadClock.h"
#include "gui/MenuAppearance.h"
#include "project/BundledAssets.h"
#include "extensions/WorkspaceExtensions.h"
#include "ui/MixEditCommit.h"
#include "core/AssetLibrary.h"
#include "core/AudioLoopRecording.h"
#include "core/BeatMath.h"
#include "core/ChannelEdit.h"
#include "core/MixLevelEdit.h"
#include "core/PatternClone.h"
#include "core/PatternEdit.h"
#include "core/PedalAutomation.h"
#include <ranges>
#include "core/Paths.h"
#include "instruments/BuiltinFactory.h"
#include "core/EffectAutomationTarget.h"
#include "instruments/sampler/SampleAsset.h"
#include "platform/Process.h"
#include "platform/windows/WindowOwner.h"
#include "plugins/PluginHost.h"
#include "plugins/PluginLoadBatch.h"
#include "plugins/RemoteInstrument.h"
#include "engine/PatternSourceSlot.h"
#include "engine/IntervalMonitor.h"
#include "core/PluginAutomationTarget.h"
#include "project/Export.h"
#include "project/ProjectIO.h"
#include <algorithm>
#include <bit>
#include <charconv>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <fstream>
namespace cw {
namespace {
void closeLegacyEditorsBeforeAudioStops(AudioEngine &engine,const Document &document){
    for(std::size_t i=0;i<document.channels.size();++i)
        if(auto *source=engine.instrument(i))closeLegacyEditorBeforeAudioStops(*source);
}
bool isProjectDrop(std::string_view path) {
    constexpr std::string_view extension = ".cwv";
    return path.size() > extension.size() &&
        std::equal(extension.begin(), extension.end(), path.end() - extension.size(),
                   [](char expected, unsigned char actual) { return expected == std::tolower(actual); });
}

// Only publish a tone gesture to an unchanged SoundFont receiver. PAT has
// its own projected score, so preserve its loop, markers and note timeline.
bool trySoundFontTone(AudioEngine &engine,std::shared_ptr<const Document> &installed,
                      const Document &before,const Document &draft,bool pattern) {
    if(!installed || engine.playbackUpdatePending() || before.channels.size()!=draft.channels.size() ||
       installed->channels.size()!=draft.channels.size())return false;
    for(std::size_t i=0;i<draft.channels.size();++i){
        const auto &next=draft.channels[i];
        const auto &current=installed->channels[i];
        if(next.kind!="sf2" || (before.channels[i].sf2Tone==next.sf2Tone && current.sf2Tone==next.sf2Tone))continue;
        if(next.id!=current.id)return false;
        if(pattern){
            auto prior=draft;
            prior.channels[i].sf2Tone=before.channels[i].sf2Tone;
            if(prior!=before)return false;
            if(current.sf2Tone==next.sf2Tone)return true;
        }
        auto updated=std::make_shared<Document>(*installed);
        updated->channels[i].sf2Tone=next.sf2Tone;
        if(!pattern && *updated!=draft)return false;
        if(!engine.updateSoundFontTone(i,current,updated->channels[i]))return false;
        installed=std::move(updated);
        return true;
    }
    return false;
}

std::uint32_t changedPlaybackSources(const Document &prepared,const Document &draft){
    if(prepared.channels.size()!=draft.channels.size() || draft.channels.size()>32)return 0;
    auto normalized=draft;
    std::uint32_t mask=0;
    for(std::size_t track=0;track<draft.channels.size();++track){
        const auto &before=prepared.channels[track];
        const auto &after=draft.channels[track];
        if(before==after)continue;
        if(before.id!=after.id || sameInstrumentSource(before,after))return 0;
        normalized.channels[track]=before;
        mask|=std::uint32_t(1)<<track;
    }
    return normalized==prepared?mask:0;
}

bool onlyArrangementAppearanceChanged(const Document &before, const Document &after) {
    if(before.patterns.size() != after.patterns.size())return false;
    std::optional<Document> recolored;
    if(before.rackGroups != after.rackGroups) {
        recolored = before;
        recolored->rackGroups = after.rackGroups;
    }
    if(before.channels.size() == after.channels.size()) {
        for(std::size_t i = 0; i < after.channels.size(); ++i) {
            const auto &previous = before.channels[i];
            const auto &current = after.channels[i];
            if (previous.rackGroup == current.rackGroup && previous.keyLabels == current.keyLabels &&
                previous.tunedKeyLabels==current.tunedKeyLabels) continue;
            if (!recolored) recolored = before;
            recolored->channels[i].rackGroup = current.rackGroup;
            recolored->channels[i].keyLabels = current.keyLabels;
            recolored->channels[i].tunedKeyLabels = current.tunedKeyLabels;
        }
    }
    if(before.automationClipOrder != after.automationClipOrder) {
        if(!recolored)recolored = before;
        recolored->automationClipOrder = after.automationClipOrder;
    }
    if(before.arrangementTracks != after.arrangementTracks) {
        if(!recolored)recolored = before;
        recolored->arrangementTracks = after.arrangementTracks;
        for(const auto &[row,track] : before.arrangementTracks)
            if(track.muted != arrangementTrack(after,row).muted)return false;
        for(const auto &[row,track] : after.arrangementTracks)
            if(track.muted != arrangementTrack(before,row).muted)return false;
    }
    for(std::size_t pattern = 0; pattern < after.patterns.size(); ++pattern) {
        if(before.patterns[pattern].clipColor != after.patterns[pattern].clipColor) {
            if(!recolored)recolored = before;
            recolored->patterns[pattern].clipColor = after.patterns[pattern].clipColor;
        }
        const auto &oldNotes = before.patterns[pattern].notes;
        const auto &newNotes = after.patterns[pattern].notes;
        if(oldNotes.size() != newNotes.size())return false;
        for(std::size_t note = 0; note < newNotes.size(); ++note) {
            if(oldNotes[note].noteColor == newNotes[note].noteColor)continue;
            if(!recolored)recolored = before;
            recolored->patterns[pattern].notes[note].noteColor = newNotes[note].noteColor;
        }
    }
    return recolored && *recolored == after;
}

void followLinkedAutomation(const Document &before, Document &after) {
    if(after.automation.empty() || before.clips==after.clips)return;
    for(auto &lane:after.automation){
        if(lane.anchorPatternId.empty())continue;
        double shift=0;
        if(lane.anchorClipId.empty()){
            const auto clip=std::ranges::find_if(after.clips,[&](const Clip &part){
                return part.patternId==lane.anchorPatternId &&
                    (part.channelId.empty() || part.channelId==lane.channelId);
            });
            if(clip==after.clips.end())continue;
            lane.anchorClipId=clip->id;
            shift=clip->start.value();
        }else{
            const auto old=std::ranges::find(before.clips,lane.anchorClipId,&Clip::id);
            const auto clip=std::ranges::find(after.clips,lane.anchorClipId,&Clip::id);
            if(clip==after.clips.end() || (!clip->channelId.empty() && clip->channelId!=lane.channelId)){
                lane.anchorClipId.clear();
                lane.anchorPatternId.clear();
                continue;
            }
            lane.anchorPatternId=clip->patternId;
            if(old!=before.clips.end())shift=clip->start.value()-old->start.value();
        }
        if(shift==0 || lane.points.empty())continue;
        const auto minimum=-lane.points.front().at.value();
        const auto maximum=1000000.-lane.points.back().at.value();
        shift=std::clamp(shift,minimum,maximum);
        if(shift==0)continue;
        // Use a common rational shift whenever it fits the beat representation.
        const auto delta=recordingBeat(std::abs(shift));
        for(auto &point:lane.points){
            const double at=std::clamp(point.at.value()+shift,0.,1000000.);
            try{point.at=combineBeat(point.at,delta,shift>0?1:-1);}
            catch(const std::invalid_argument &){point.at=recordingBeat(at);}
        }
        // Precision at a distant position can collapse adjacent control nodes.
        const auto discard=std::ranges::unique(lane.points,{},&AutomationPoint::at);
        lane.points.erase(discard.begin(),discard.end());
    }
}
}

bool AppShell::differsOnlyByPluginRoutes(const Document &prepared, const Document &draft) {
    if (prepared.channels.size() != draft.channels.size() || prepared.mixer.size() != draft.mixer.size())
        return false;
    auto normalized = draft;
    for (std::size_t i = 0; i < prepared.channels.size(); ++i) {
        const auto &before = prepared.channels[i];
        auto &channel = normalized.channels[i];
        if(!isPluginKind(before.kind))continue;
        channel.pluginOutputIds = before.pluginOutputIds;
        channel.vst3OutputIdentities = before.vst3OutputIdentities;
        channel.pluginOutputRoutes = before.pluginOutputRoutes;
    }
    for (std::size_t bus = 0; bus < prepared.mixer.size(); ++bus) {
        const auto &before = prepared.mixer[bus].effects;
        auto &after = normalized.mixer[bus].effects;
        if (before.size() != after.size()) return false;
        for (std::size_t slot = 0; slot < before.size(); ++slot)
            after[slot].inputRoutes = before[slot].inputRoutes;
    }
    return normalized == prepared;
}
struct AppShell::ExportCapture {
    Document snapshot;
    bool editableAudition=false,started=false;
    StoppedGraphCapture states;
    std::exception_ptr error;
    std::promise<std::optional<Document>> ready;
#ifdef _WIN64
    std::vector<std::future<void>> closing;
    ~ExportCapture(){
        for(auto &job:closing)if(job.valid())DirectPluginThread::waitForSnapshot(job);
    }
    bool editorsClosed(){
        for(auto &job:closing){
            if(!job.valid())continue;
            if(job.wait_for(std::chrono::seconds(0))!=std::future_status::ready)return false;
            try{job.get();}
            catch(...){if(!error)error=std::current_exception();}
        }
        closing.clear();
        return true;
    }
#endif
};
AppShell::AppShell(std::filesystem::path base, std::filesystem::path user, bool enableDevice, bool suspendExtensions,
                   [[maybe_unused]] bool shareGuiVst2Owner)
    :
#ifdef _WIN64
      guiVst2Scope_(replacementThreads_,shareGuiVst2Owner),
#endif
      base_(std::move(base)), user_(std::move(user)) {
    engine_.enableLiveArrangementMix();
    headlessAudio_ = !enableDevice;
    startupMidiPending_ = enableDevice;
    std::filesystem::create_directories(user_);
    loadStoragePaths();
    try {
        const auto file=user_/"roll-keyboard.json";
        if(std::filesystem::exists(file))rollKeyboard_=readKeyboardLayout(file);
    } catch(const std::exception &e) {status_=e.what();}
    std::ifstream prefs(user_ / "preferences.txt");
    std::string language, theme;
    prefs >> language >> theme;
    if (const auto choice = normalizedLocale(language); !choice.empty()) uiLanguageChoice_ = choice;
    loadLanguagePacks();
    loadThemePacks();
    try {setUiTheme(theme, false);}
    catch (const std::exception &) {setUiTheme("dark", false);}
    if (!enableDevice) {
        document_ = demoDocument();
        playlistVisible_ = false;
    }
    std::string folder;
    std::getline(prefs, folder);
    std::getline(prefs, folder);
    try {
        const auto path=user_/"pitch-link-snap.json";
        if(std::filesystem::exists(path))linkSnap_=loadLinkSnap(path);
    }catch(const std::exception &e){linkSettingsError_=e.what();}
    const auto paneWidth = [](std::string_view text) {
        int width = 0;
        const auto end = text.data() + text.size();
        const auto parsed = std::from_chars(text.data(), end, width);
        return parsed.ec == std::errc{} && parsed.ptr == end && width >= 0 ? std::min(width, 550) : 0;
    };
    for(std::string preference;std::getline(prefs,preference);) {
        if(preference=="note-names=sharps")flatNames_=false;
        else if(preference=="note-names=flats")flatNames_=true;
        else if(preference=="keep-note-positions=on")keepNotePositionsOnReferenceEdit_=true;
        else if(preference=="cross-track-notes=on")rollCrossTrackNotes_=true;
        else if(preference=="cross-track-notes=off")rollCrossTrackNotes_=false;
        else if(preference=="auto-plugin-pitch=on")autoPluginPitch_=true;
        else if(preference=="auto-plugin-pitch=off")autoPluginPitch_=false;
        else if(preference=="note-labels=on")showBlackNoteLabels_=showWhiteNoteLabels_=true;
        else if(preference=="note-labels=off")showBlackNoteLabels_=showWhiteNoteLabels_=false;
        else if(preference=="black-note-labels=on")showBlackNoteLabels_=true;
        else if(preference=="black-note-labels=off")showBlackNoteLabels_=false;
        else if(preference=="white-note-labels=on")showWhiteNoteLabels_=true;
        else if(preference=="white-note-labels=off")showWhiteNoteLabels_=false;
        else if(preference=="roll-degree-numbers=on")rollDegreeNumbers_=true;
        else if(preference=="roll-degree-numbers=off")rollDegreeNumbers_=false;
        else if(preference=="pitch-link-label-arrows=on")rollPitchLinkLabelArrows_=true;
        else if(preference=="pitch-link-label-arrows=off")rollPitchLinkLabelArrows_=false;
        else if(preference=="pitch-link-view=classic")linkView_=LinkView::Classic;
        else if(preference=="pitch-link-view=adaptive")linkView_=LinkView::Adaptive;
        else if(preference=="pitch-link-view=elbows")linkView_=LinkView::Elbows;
        else if(preference.starts_with("roll-notation=")) {
            const auto value = std::string_view(preference).substr(std::string_view("roll-notation=").size());
            const auto option = std::ranges::find(rollNotationOptions_, value, &RollNotationOption::preference);
            if (option != std::end(rollNotationOptions_)) rollNotation_ = option->mode;
        }
        else if(preference=="show-preset-names=off")showPresetNames_=false;
        else if(preference.starts_with("playlist-picker-width="))playlistPickerWidth_.preferred=paneWidth(std::string_view(preference).substr(22));
        else if(preference.starts_with("roll-keyboard-width="))rollKeyboardWidth_.preferred=paneWidth(std::string_view(preference).substr(20));
        else if(preference=="midi-fold-initial-bend=on")foldMidiInitialBend_=true;
        else if(preference=="midi-fold-initial-bend=off")foldMidiInitialBend_=false;
        else if(preference=="midi-expression=on")midiExpressionInput_=true;
        else if(preference=="midi-expression=off")midiExpressionInput_=false;
        else if(preference.starts_with("midi-input="))midiPreferredInput_=preference.substr(11);
    }
    if(rollKeyboard_.preferFlats)rollKeyboard_.preferFlats=flatNames_;
    engine_.setMidiExpressionInput(midiExpressionInput_);
    auditionEngine_.setMidiExpressionInput(midiExpressionInput_);
    const auto sampleLibrary = storageDirectory(StorageLocation::Samples);
    const auto initialLibrary = sampleLibrary.empty() ? base_ / "resources/soundfonts" : sampleLibrary;
    browserDirectory_ = folder.empty() ? initialLibrary : resolveLibraryPath(pathFromUtf8(folder),base_);
    std::error_code browserError;
    if (!std::filesystem::is_directory(browserDirectory_, browserError))
        browserDirectory_ = std::filesystem::is_directory(initialLibrary, browserError) ? initialLibrary : base_ / "resources";
    loadBrowserPreferences();
    refreshResourceLibrary();
    refreshBrowser();
    applyTheme();
    std::vector<std::filesystem::path> licenses{base_ / "LICENSE"};
    if (std::filesystem::is_directory(base_ / "LICENSES"))
        for (const auto &entry : std::filesystem::recursive_directory_iterator(base_ / "LICENSES")) {
            const auto extension = entry.path().extension();
            if (entry.is_regular_file() && (extension == ".txt" || extension == ".md" || extension == ".json"))
                licenses.push_back(entry.path());
        }
    licenses.push_back(base_ / "resources/soundfonts/CC0-1.0.txt");
    std::sort(licenses.begin(), licenses.end());
    for (const auto &path : licenses) {
        std::ifstream file(path);
        if (file)
            licenseTexts_.emplace_back(pathToUtf8(path.lexically_relative(base_)),
                                       std::string(std::istreambuf_iterator<char>(file), {}));
    }

    projectPath_ = pathToUtf8(storageDirectory(StorageLocation::Projects) / "Untitled.cwv");
    sfPath_ = pathToUtf8(sf2Path());
    loadAudioSettings();
    try{if(std::filesystem::exists(user_/"recording-latency.json"))latencyProfiles_=loadLatencyProfiles(user_/"recording-latency.json");}catch(const std::exception &e){latencyError_=e.what();}
    if (enableDevice) {
        try {
            device_ = std::make_unique<MiniaudioBackend>(engine_, audioSettings_);
        } catch (const std::exception &e) {
            status_ = L(e.what());
        }
    }
    if(enableDevice){refreshResources(true);refreshRecordingRecovery(true);beginProjectAudioLoad();}
    initExtensions(suspendExtensions || !enableDevice);
}
void AppShell::configureUi(Language language, bool light, bool persist) {
    setUiLanguage(language == Language::Chinese ? "zh" : "en", false);
    setUiTheme(light ? "light" : "dark", false);
    if (persist)
        savePreferences();
}
void AppShell::savePreferences() {
    std::ofstream file(user_ / "preferences.txt");
    const auto notation = std::ranges::find(rollNotationOptions_, rollNotation_, &RollNotationOption::mode);
    file << uiLanguageChoice_ << "\n"
         << uiThemeChoice_ << "\n"
         << storeLibraryPath(browserDirectory_,base_) << "\n"
         << "note-names=" << (flatNames_ ? "flats" : "sharps") << "\n"
         << "keep-note-positions=" << (keepNotePositionsOnReferenceEdit_ ? "on" : "off") << "\n"
         << "black-note-labels=" << (showBlackNoteLabels_ ? "on" : "off") << "\n"
         << "white-note-labels=" << (showWhiteNoteLabels_ ? "on" : "off") << "\n"
         << "roll-degree-numbers=" << (rollDegreeNumbers_ ? "on" : "off") << "\n"
         << "pitch-link-label-arrows=" << (rollPitchLinkLabelArrows_ ? "on" : "off") << "\n"
         << "pitch-link-view=" << (linkView_==LinkView::Classic ? "classic" : linkView_==LinkView::Elbows ? "elbows" : "adaptive") << "\n"
         << "roll-notation=" << notation->preference << "\n"
         << "show-preset-names=" << (showPresetNames_ ? "on" : "off") << "\n"
         << "playlist-picker-width=" << playlistPickerWidth_.preferred << "\n"
         << "roll-keyboard-width=" << rollKeyboardWidth_.preferred << "\n"
         << "cross-track-notes=" << (rollCrossTrackNotes_ ? "on" : "off") << "\n"
         << "auto-plugin-pitch=" << (autoPluginPitch_ ? "on" : "off") << "\n"
         << "midi-fold-initial-bend=" << (foldMidiInitialBend_ ? "on" : "off") << "\n"
         << "midi-expression=" << (midiExpressionInput_ ? "on" : "off") << "\n"
         << "midi-input=" << midiPreferredInput_ << "\n";
}
void AppShell::setRollNotation(RollNotation mode) {
    if (rollNotation_ == mode) return;
    if(mode==RollNotation::Frequency)previousRollNotation_=rollNotation_;
    rollNotation_ = mode;
    savePreferences();
    if(g_)g().requestRedraw();
}
void AppShell::setRollCrossTrackNotes(bool visible) {
    rollCrossTrackNotes_ = visible;
    if(!visible)rollCrossTrackIndices_.clear();
    savePreferences();
    if(g_)g().requestRedraw();
}
void AppShell::setFlatNames(bool flats) {
    flatNames_=flats;
    rollKeyboard_.preferFlats=flats;
    if(auto &range=rollKeyboard_.arrowBases)range=range->oriented(flats);
    savePreferences();
    storeKeyboardConfig();
}
void AppShell::setEnharmonicPreference(int mode) {
    rollKeyboard_.bothNames=mode==2;
    setFlatNames(mode==2?flatNames_:mode==1);
}
void AppShell::setShowNoteLabels(bool black, bool visible) {
    (black ? showBlackNoteLabels_ : showWhiteNoteLabels_) = visible;
    savePreferences();
    if(g_)g().requestRedraw();
}
const std::vector<std::string> &AppShell::pitchClassChoices() const {
    return pitchClassChoices(flatNames_);
}
const std::vector<std::string> &AppShell::pitchClassChoices(bool flats,bool paired) {
    const auto makeChoices=[](bool useFlats,bool both=false) {
        std::vector<std::string> choices;
        choices.reserve(12);
        for(int pc=0;pc<12;++pc) {
            auto &name=choices.emplace_back(pitchClassName(pc,useFlats));
            if(both && name!=pitchClassName(pc,false))name+="/"+std::string(pitchClassName(pc,false));
        }
        return choices;
    };
    static const auto sharps=makeChoices(false);
    static const auto flatNames=makeChoices(true);
    static const auto pairs=makeChoices(true,true);
    return paired?pairs:flats?flatNames:sharps;
}
std::optional<std::size_t> AppShell::instrumentDropTrack(gui::Id layer, gui::Vec2 point) const {
    if (layer == g_->id("roll") && (rollDropRect_.contains(point) || rollInstrumentDropRect_.contains(point)))
        return channelIndex_;
    const std::vector<gui::Rect> *tracks = nullptr;
    if (layer == g_->id("rack")) tracks = &trackDropRects_;
    if (layer == g_->id("playlist")) tracks = &playlistTrackDropRects_;
    if (tracks)
        for (std::size_t i = 0; i < document_.channels.size() && i < tracks->size(); ++i)
            if ((*tracks)[i].contains(point)) return i;
    return {};
}
static std::string tuningFileSuffix(const std::filesystem::path &path) {
    auto extension=pathToUtf8(path.extension());
    for(auto &ch:extension)if(ch>='A' && ch<='Z')ch+=('a'-'A');
    return extension;
}
static bool isScaleExtension(std::string_view extension) {
    return extension==".scl" || extension==".tun" || extension==".swi";
}
void AppShell::dropFile(const char *text, float x, float y, std::optional<bool> altAtDrop) {
    if (!text || projectAudioLoad_ || audioExportActive())
        return;
    const gui::Vec2 point{x, y};
    const auto layer = g_ ? g().fileDropLayerAt(point) : std::nullopt;
    if (midiTake_ || recordingOpen_ || recorder_ || recordingFuture_.valid()) {
        status_ = L("Finish recording before importing files.");
        return;
    }
    auto path = pathFromUtf8(text);
    if(isMidiFile(path)) {
        if(!layer)return;
        if(*layer == g().id("playlist")) {
            beginPlaylistMidiImport(path,point,altAtDrop);
        } else if(*layer == 0) {
            beginMidiImport(path,std::nullopt);
        } else if(*layer == g().id("rack") && rackMidiDropRect_.contains(point)) {
            for(std::size_t i = 0; i < rackMidiRows_.size() && i < document_.channels.size(); ++i)
                if(rackMidiRows_[i].contains(point)) {beginMidiImport(path, i);return;}
            beginMidiImport(path, std::nullopt);
        } else if(*layer == g().id("roll")) {
            if(const auto target = instrumentDropTrack(*layer, point))beginMidiImport(path, target, true);
        }
        return;
    }
    const auto *settingsChannel = layer ? channelSettingsDropId(*layer) : nullptr;
    if (settingsChannel) {
        if (!channelSettingsWindows_.at(*settingsChannel).drop.contains(point)) return;
        if (assetKind(path).empty() || !std::filesystem::is_regular_file(path)) {
            status_ = L("Select an existing audio or SF2/SF3 file");
            return;
        }
        if (pluginTake_ || exportFuture_.valid()) {
            status_ = L("Finish recording or export before replacing an instrument.");
            return;
        }
        const auto channel = std::ranges::find(document_.channels, *settingsChannel, &Channel::id);
        if (channel != document_.channels.end())
            useAsset(path, std::size_t(channel - document_.channels.begin()));
        return;
    }
    const auto tuningExtension=tuningFileSuffix(path);
    if(tuningExtension==".kbm" || isScaleExtension(tuningExtension)) {
        try { importTuningFile(path); } catch(const std::exception &e) { status_=L(e.what()); }
        return;
    }
    if (!pluginFileKind(path).empty()) {
        try {
            addPluginFromPath(path);
        } catch (const std::exception &e) {
            status_ = e.what();
        }
        return;
    }
    if (std::filesystem::is_directory(path)) {
        openBrowserDirectory(path);
        return;
    }
    const auto target = layer ? instrumentDropTrack(*layer, point) : std::nullopt;
    const bool onPlaylist = layer && *layer == g().id("playlist");
    const bool onTimeline = onPlaylist && playlistDropRect_.contains(point);
    if (onTimeline || (layer && assetKind(path) == "sampler" &&
        (*layer == 0 || (*layer == g().id("rack") && !target)))) {
        const double beat = onTimeline ? playlistBeatAt(x, altAtDrop) : 0.;
        importAudioClip(path, beat, 0);
        if (!playlistWin_.open) showPlaylist();
        return;
    }
    useAsset(path, target, onPlaylist);
}
void AppShell::dropFiles(std::span<const gui::FileDrop> drops) {
    if(audioExportActive())return;
    while(!drops.empty()){
        const auto &first=drops.front();
        std::size_t count=1;
        if(first.batch)while(count<drops.size() && drops[count].batch==first.batch)++count;
        const auto group=drops.first(count);
        drops=drops.subspan(count);
        const auto layer=g().fileDropLayerAt(first.point);
        if (!layer) continue;
        const auto *settingsChannel = channelSettingsDropId(*layer);
        const bool onSettings = settingsChannel != nullptr;
        if(onSettings && dropOnDrumPad(group))continue;
        if (onSettings && !channelSettingsWindows_.at(*settingsChannel).drop.contains(first.point)) continue;
        if (!onSettings && std::any_of(group.begin(), group.end(),
                                [](const gui::FileDrop &drop) { return isProjectDrop(drop.path); })) {
            if (count != 1) {
                status_ = L("Drop one project file at a time.");
                continue;
            }
            try {
                requestProjectAction(ProjectAction::Open, pathFromUtf8(first.path));
            } catch (const std::exception &e) {
                status_ = L(e.what());
            }
            // A project switch or confirmation changes this frame's drop targets.
            return;
        }
        // The topmost window owns the drop. Utility windows such as the
        // Mixer and plugin controls have no instrument or audio import target.
        if (!onSettings && *layer != 0 && *layer != g().id("rack") &&
            *layer != g().id("playlist") && *layer != g().id("roll")) continue;
        if (count == 1) {
            try {
                dropFile(first.path.c_str(), first.point.x, first.point.y, first.altAtDrop);
            } catch (const std::exception &e) {
                status_ = L(e.what());
            }
            continue;
        }
        const auto midi=std::ranges::find_if(group,[](const auto &drop){return isMidiFile(pathFromUtf8(drop.path));});
        if(midi!=group.end()) {
            // The shell may enumerate the tuning first. Never process it as
            // a project-wide scale when it accompanies a MIDI file.
            std::filesystem::path scale,mapping;
            for(auto it=group.begin();it!=group.end();++it){
                if(it==midi)continue;
                const auto file=pathFromUtf8(it->path);
                const auto extension=tuningFileSuffix(file);
                if(isScaleExtension(extension))scale=file;
                if(extension==".kbm" || extension==".map" || extension==".txt" || extension==".json")mapping=file;
            }
            if(onSettings || scale.empty() || count!=(mapping.empty()?2u:3u)){
                status_ = L("Drop one MIDI file at a time.");
                continue;
            }
            if(midiImportDraft_)continue;
            dropFile(midi->path.c_str(),first.point.x,first.point.y,first.altAtDrop);
            if(midiImportDraft_){
                setMidiImportTuning(scale);
                if(midiImportDraft_->tuning && !mapping.empty())setMidiImportMapping(mapping);
            }
            continue;
        }
        if (onSettings || instrumentDropTrack(*layer, first.point)) {
            status_ = L("Drop one instrument file at a time.");
            continue;
        }
        try {
            if (midiTake_ || recordingOpen_ || recorder_ || recordingFuture_.valid())
                throw std::runtime_error("Finish recording before importing files.");
            const bool onTimeline = *layer == g().id("playlist") && playlistDropRect_.contains(first.point);
            std::vector<std::filesystem::path> paths;
            paths.reserve(group.size());
            for (const auto &drop : group) {
                auto path = pathFromUtf8(drop.path);
                if (onTimeline && assetKind(path) != "sampler")
                    throw std::runtime_error("Drop only audio files together onto the Playlist.");
                paths.push_back(std::move(path));
            }
            const bool allAudio = std::ranges::all_of(paths, [](const auto &path) { return assetKind(path) == "sampler"; });
            if (onTimeline || (allAudio && (*layer == 0 || *layer == g().id("rack")))) {
                const double beat = onTimeline ? playlistBeatAt(first.point.x, first.altAtDrop) : 0.;
                importAudioClips(paths, beat);
                if (!playlistWin_.open) showPlaylist();
            } else {
                for (const auto &path : paths)
                    if (assetKind(path) == "sampler") SampleAsset::inspect(path);
                const auto before = document_;
                channelIndex_ = appendAssets(document_, paths);
                normalizeBundledAssets(document_,base_);
                selected_.clear();
                waveform_.clear();
                sfPath_ = pathToUtf8(sf2Path());
                changed(before);
                status_ = L("Instruments added.");
            }
        } catch (const std::exception &e) {
            status_ = L(e.what());
        }
    }
}
AppShell::~AppShell() {
    if(audioGraphEdit_)audioGraphEdit_->captures.reset();
    adaptive_.stop.request_stop();
    for(auto &job:patternWarmups_)job.cancel->store(true);
    if(projectAudioLoad_)projectAudioLoad_->cancel->store(true,std::memory_order_release);
    cancelPluginImports();
    cancelAutoPitch();
    if(midiPreload_)midiPreload_->cancel();
    midiInputHistoryEnabled_=false;
    // Let independent jobs wind down together before waiting for any one of them.
    if(compCancel_)compCancel_->store(true);if(compWaveCancel_)compWaveCancel_->store(true);
    if(recordingRecoveryCancel_)recordingRecoveryCancel_->store(true);
    if(waveformCancel_)waveformCancel_->store(true);
    playlistWaveformCancel_.store(true);
    if(resourceCancel_)resourceCancel_->store(true);
    spectralCancel_.store(true);
    exportCancel_ = true;
    // Release the waiting renderer before joining it. The stopped graph still
    // owns every receiver while the capture destructor drains any last reply.
    exportCapture_.reset();
    pluginPitchSession_.reset();
    if(compFuture_.valid())compFuture_.wait();if(compWaveFuture_.valid())compWaveFuture_.wait();
    if(recordingRecoveryFuture_.valid())recordingRecoveryFuture_.wait();
    if(waveformFuture_.valid())waveformFuture_.wait();
    if(playlistWaveformJob_.valid())playlistWaveformJob_.wait();
    if(resourceFuture_.valid())resourceFuture_.wait();
    midiInput_.reset();
    if (exportFuture_.valid()) {
        while(exportFuture_.wait_for(std::chrono::milliseconds(1))!=std::future_status::ready)
            pluginMainTasks_.pump();
        pluginMainTasks_.pump();
    }
    pluginMainTasks_.close();
    if(device_ && device_->duplex()){device_->stop();device_.reset();}
    headlessInput_.reset();
    if (captureDevice_) captureDevice_->stop();
    captureDevice_.reset();
    if (recorder_) { try { recorder_->finish(); } catch (...) {} }
    recorder_.reset();
    if (recordingFuture_.valid()) recordingFuture_.wait();
    try { finishMidiRecording(true); } catch (...) { midiTake_.reset();midiControlTake_.reset(); }
    stop();
#ifdef _WIN64
    replacementThreads_.drainMidiTasks();
#endif
    auditionEngine_.releasePrepared();
    engine_.releasePrepared();
}
std::filesystem::path AppShell::sf2Path(std::optional<std::size_t> channel) const {
    if (document_.channels.empty()) return {};
    auto path = cw::pathFromUtf8(
        document_.channels[std::min(channel.value_or(channelIndex_), document_.channels.size() - 1)].asset);
    return path.is_absolute() ? path : base_ / path;
}
void AppShell::deleteInstrumentTrack(std::size_t index) {
    if (index >= document_.channels.size()) return;
    const std::array ids{document_.channels[index].id};
    deleteInstrumentTracks(ids);
}

void AppShell::deleteInstrumentTracks(std::span<const std::string> ids) {
    if (ids.empty() || recorder_ || midiTake_ || pluginTake_ || exportFuture_.valid()) return;
    if (std::ranges::none_of(document_.channels, [&](const Channel &channel) {
        return std::ranges::find(ids, channel.id) != ids.end();
    })) return;
    if(device_ && (playing_ || paused_ || rollPreview_ || std::ranges::any_of(document_.channels,
        [](const auto &channel){return isPluginKind(channel.kind);}) ||
        std::ranges::any_of(document_.mixer,[](const auto &bus){return !bus.effects.empty();}))){
        const auto first=std::ranges::find(document_.channels,ids.front(),&Channel::id);
        beginAudioGraphEdit(L("Removing instrument..."),first!=document_.channels.end()?first->name:std::string{},
            [this,keys=std::vector<std::string>(ids.begin(),ids.end())]{applyDeleteInstrumentTracks(keys);});
        return;
    }
    applyDeleteInstrumentTracks(ids);
}
void AppShell::applyDeleteInstrumentTracks(std::span<const std::string> ids) {
    const auto selectedId = channelIndex_ < document_.channels.size() ?
        document_.channels[channelIndex_].id : std::string{};
    if(!audioGraphEdit_){
        stop();
        try { engine_.captureStates(document_); if(auditionStateEditable())auditionEngine_.captureStates(document_); }
        catch(const std::exception &error){status_=error.what();return;}
    }
    auto next=document_;
    for (const auto &id : ids) removeInstrumentChannel(next, id);
    try {validate(next);} catch(const std::exception &error){status_=L(error.what());return;}
    auto before=std::exchange(document_,std::move(next));
    const auto selected = std::ranges::find(document_.channels, selectedId, &Channel::id);
    channelIndex_ = selected != document_.channels.end() ? std::size_t(selected - document_.channels.begin()) :
        document_.channels.empty() ? 0 : std::min(channelIndex_, document_.channels.size() - 1);
    for (const auto &id : ids) {
        cancelAutoPitch(id);
        std::erase(rackChannelSelection_, id);
    }
    reconcilePatternSelection(before);
    selected_.clear();noteSelection_.clear();sfPath_ = pathToUtf8(sf2Path());
    if(!audioGraphEdit_){
        engine_.releasePrepared();auditionEngine_.releasePrepared();preparedDocument_.reset();
    }
    changed(std::move(before));
}
void AppShell::reconcilePatternSelection(const Document &before) {
    const auto clip = std::ranges::find(document_.clips, clipSelection_, &Clip::id);
    if (clip == document_.clips.end()) clipSelection_.clear();
    const auto findPattern = [&](const std::string &id) {
        return std::ranges::find(document_.patterns, id, &Pattern::id);
    };
    if (rollTimeRange_ && findPattern(rollTimeRange_->patternId) == document_.patterns.end()) rollTimeRange_.reset();
    if (patternPlaybackCursor_ && findPattern(patternPlaybackCursor_->patternId) == document_.patterns.end())
        patternPlaybackCursor_.reset();
    const auto oldIndex = std::min(patternIndex_, before.patterns.size() - 1);
    const auto &previousPattern = before.patterns[oldIndex];
    auto active = findPattern(previousPattern.id);
    if (active == document_.patterns.end()) {
        if (clip != document_.clips.end()) active = findPattern(clip->patternId);
        if (!previousPattern.arrangementOnly && (active == document_.patterns.end() || active->arrangementOnly))
            active = std::ranges::find(document_.patterns, false, &Pattern::arrangementOnly);
        selected_.clear();
        noteSelection_.clear();
        midiEventSelected_.clear();
        midiEventDraft_.reset();
    }
    patternIndex_ = active != document_.patterns.end() ? std::size_t(active - document_.patterns.begin()) :
        std::min(oldIndex, document_.patterns.size() - 1);
}
void AppShell::stop(std::uint64_t *stoppedFrame, StopReason reason,std::vector<ProgramRestartEdits> *restartEdits,
                    bool keepPreparedMidi) {
    auto context=joinForStop(reason,keepPreparedMidi);
    if(!context)return;
    if(reason==StopReason::Normal)rollReferenceFocus_.reset();
    try{
        const bool commit=reason!=StopReason::PluginRestart;
        closePatternPluginEditors(commit,context->keepEditor);
        if(commit)capturePatternPluginEditors();
    }catch(const std::exception &error){
        if(reason==StopReason::ProjectSnapshot){
            // The independent PAT receiver may be the only copy of the
            // patch. Keep the stopped pattern available for a retry.
            pluginStateUnsaved_=true;
            auditioning_=false;
            throw;
        }
        status_=error.what();
    }
    completeStop(std::move(*context),stoppedFrame,reason,restartEdits);
}
std::optional<AppShell::StopContext> AppShell::joinForStop(StopReason reason,bool keepPreparedMidi){
    pendingMonitor_=PendingMonitor::None;
    pendingPatternStart_.reset();
    pauseScorePreview();
    liveBaseTempoDeadline_.reset();
    lastParameterPreview_={};
    if(pendingProgramSelection_)pendingProgramSelection_->job->cancel();
    if (recorder_) { finishRecording(); return {}; }
    if (midiTake_) { finishMidiRecording(true); return {}; }
    const bool wasTransportActive=playing_ || paused_;
    const bool wasActive=wasTransportActive || enginePreviewing_;
    const bool wasAuditioning=auditioning_ || rollPreview_ || assetPreview_;
    const auto previousStatus=status_;
    stopAssetPreview();
    // A normal Space transition keeps the same editor and resumes its audio.
    // Closing Serum here queues a costly shutdown on every audition -> play.
    // An explicit MIDI port on the same SONG engine also keeps its editor.
    // Detaching the driver below does not transfer the instrument to another owner.
    const bool keepEditor=reason==StopReason::PlaybackTransition && preparedDocument_ &&
        !inputSession_ && !pluginFailure_ &&
        (!midiMonitoring() || midiMonitor_==MidiMonitor::Automatic || (!rollPreview_ && midiAudioEngine_==&engine_)) &&
        AudioEngine::sameStoppedPlaybackGraph(*preparedDocument_,document_);
    try{
        if(!keepEditor && device_ && device_->running() && (playing_ || enginePreviewing_))
            closeLegacyEditorsBeforeAudioStops(engine_,document_);
        if(!keepEditor && auditionDevice_ && auditionDevice_->running() && auditionGraph_ && rollPreview_)
            closeLegacyEditorsBeforeAudioStops(auditionEngine_,*auditionGraph_->score);
    }catch(const std::exception &error){status_=error.what();}
    cancelPlaybackCompilation(true);
    // A transport stop will join both devices below. Join the MIDI owner
    // before detach so its last callback cannot cancel an unused receiver.
    if(midiAudioEngine_ && midiAudioEngine_->pluginInputParameterEpoch(midiAudioChannel_)){
        auto *owner=midiAudioEngine_==&engine_?device_.get():auditionDevice_.get();
        if(owner && owner->running() && !owner->stop())status_="Audio stop failed; check device connection.";
    }
    releaseMidiNotes();
    // After a plain keyboard phrase the automatic port can go back to
    // listening. Keep explicit monitoring and stateful CC/Program routes intact.
    if(midiMonitor_==MidiMonitor::Automatic && midiInput_ && !midiHistoryQuarantined_ &&
       channelIndex_<document_.channels.size() && (!isPluginKind(document_.channels[channelIndex_].kind) ||
       !hasPluginInputHistory(document_.channels[channelIndex_]))){
        midiMonitor_=MidiMonitor::Waiting;
        keepPreparedMidi=false;
    }
    const bool transport=reason==StopReason::PlaybackTransition && !inputSession_ && !midiMonitoring();
    const auto stopOutput=[transport](MiniaudioBackend &output) {
        return transport ? output.stopForTransport() : output.stop();
    };
    if (device_ && !stopOutput(*device_)){
        device_.reset();inputSession_=false; // Uninit joins a failed callback before reset mutates DSP.
        status_="Audio stop failed; check device connection.";
    }
    // The stopped callback can no longer monitor a queued punch. Preserve
    // older manual edits and let take finalization restore any applied ones.
    if(pluginTake_ && pluginTakeBus_!=SIZE_MAX)engine_.cancelEffectTakeEdits(pluginTakeBus_,pluginTakeSlot_);
    if(!engine_.settleEffectControlEdit(true))status_="Pending mixer parameter was rejected by the plugin.";
    if (auditionDevice_){
        if(!stopOutput(*auditionDevice_)){
            auditionDevice_.reset();
            if(patternPluginEditors_.empty())auditionGraph_.reset();
            status_="Audio stop failed; check device connection.";
        }else auditionDevice_->holdPlayback(false);
    }
    cancelLatencyCalibration();
    settleStoppedPlaybackPublication();
    if(timedPlayback_){engine_.mainThreadTick();settleTimedPlayback(false);}
    keyboardOff();
    if(patternLoopEdit_){
        patternLoopEdit_->resetStopped();
        if(auditionGraph_)auditionGraph_->score=patternLoopEdit_->actual();
        patternLoopEdit_.reset();
    }
    return StopContext{wasTransportActive,wasActive,wasAuditioning,keepPreparedMidi,keepEditor,previousStatus};
}
void AppShell::completeStop(StopContext context,std::uint64_t *stoppedFrame,StopReason reason,
                            std::vector<ProgramRestartEdits> *restartEdits){
    auto &[wasTransportActive,wasActive,wasAuditioning,keepPreparedMidi,keepEditor,previousStatus]=context;
    patternPluginEditors_.clear();
    // All callbacks and pending loop edits are now joined. Reset below
    // clears the outgoing pattern voices on their original project owner.
    returnPatternSources();
    rollPreview_.reset();
    auditionEngine_.setMetronome(false);
    auditionEngine_.setAuditionOutput();
    auditioning_ = false;
    auditionChannel_.clear();
    auditionChannelIndex_=0;
    paused_ = toolbarPaused_ = false;
    enginePreviewing_ = false;
    finishPluginAutomationTake(true);
    clearPluginLoopPreviewStopped();
    clearPlaylistLoopPreviewStopped();
    const bool unapplied=engine_.hasUnappliedPlaybackUpdate();
    // Ordinary edits predict the new document on enqueue. Guarded edits
    // keep the old one until the audio callback acknowledges them. Both
    // still have the same installed receivers if stopped before adoption.
    const bool unpublishedScore=queuedScoreBefore_ &&
        (preparedDocument_==queuedScoreAfter_ || preparedDocument_==queuedScoreBefore_) &&
        !engine_.hasUnappliedPlaybackUpdate(true) && (unapplied || engine_.takePlanRejection());
    if(unpublishedScore){
        preparedDocument_=queuedScoreBefore_;
        if(timedPlayback_ && timedPlayback_->after==queuedScoreAfter_)timedPlayback_.reset();
    }
    queuedScoreBefore_.reset();queuedScoreAfter_.reset();
    const bool retainedReceivers=preparedDocument_ &&
        (AudioEngine::sameStoppedPlaybackGraph(*preparedDocument_,document_) ||
         AudioEngine::canExtendStoppedAutomation(*preparedDocument_,document_));
    const bool sourceChange=preparedDocument_ && !retainedReceivers &&
        compatiblePlaybackUpdate(*preparedDocument_,document_,true) && !compatiblePlaybackDocuments(*preparedDocument_,document_);
    // A rejected live edit may have left the playback queue already. Keep its
    // native state, but don't snapshot a stopped keyboard preview for note edits.
    // Even an unchanged preset can serialize differently and invalidate both
    // SONG and PAT. prepareStoppedMainAudio captures on an actual rebuild.
    const bool dirtyDraft=pluginStateUnsaved_ && preparedDocument_ &&
        (!retainedReceivers || (wasTransportActive && preparedDocument_->patterns!=document_.patterns));
    const bool retainStates=wasActive && (sourceChange || dirtyDraft || (unapplied && (engine_.hasUnappliedPlaybackUpdate(true) || pluginStateUnsaved_)));
    // Restart captures state and remaps routes in one transaction below the
    // transport layer. Capturing here first would leave the draft state out of
    // sync with the stopped graph before that transaction can identify it.
    if(reason!=StopReason::PluginRestart && preparedDocument_ && retainStates){
        try{engine_.captureUnchangedStates(document_,*preparedDocument_);}catch(const std::exception &e){pluginStateUnsaved_=true;playbackCompileError_=e.what();status_="Plugin state capture failed. Edits retained; retry Save.";}
    }
    if(quiescingPluginRestart_ || deferredPluginRestarts_){
        auto requests=std::exchange(quiescingPluginRestart_,{});
        quiescingInsertRequiresChange_=false;
        quiescingInsertSnapshot_.clear();
        requests.merge(std::exchange(deferredPluginRestarts_,{}));
        if(reason!=StopReason::PluginRestart){
            try{
                const auto before=document_;
                engine_.captureStates(document_,true,&requests);
                if(document_!=before)pluginStateUnsaved_=true;
            }catch(const std::exception &e){
                pluginStateUnsaved_=true;
                status_=e.what();
            }
        }
        preparedDocument_.reset();
    }
    // A published target that never ran must not be reused after its queued update is discarded.
    if((unapplied && !unpublishedScore) || engine_.effectReplacementPending() || engine_.programOriginRestartPending())preparedDocument_.reset();
    liveSourceRestartPending_=false;
    sourceHandoffQueued_=false;
    if(stoppedFrame)*stoppedFrame=engine_.position();
    if(restartEdits)*restartEdits=engine_.captureProgramRestartEdits();
    if(keepPreparedMidi && preparedDocument_ && *preparedDocument_==document_ &&
       engine_.pluginInputPrimed(channelIndex_)){
        const auto &source=document_.channels[channelIndex_];
        const auto generation=midiControlInput_.generation();
        const auto prepared=engine_.capturePluginInputContinuation(channelIndex_);
        const auto saved=midiInputHistory_.get(source,base_,generation);
        keepPreparedMidi=prepared.deviceSession==generation && prepared.pristine() &&
            pluginInputDeviceHistory(midiControlInput_,midiInputOwner(source.id)).empty() &&
            (!saved || (saved->origin==prepared.origin && saved->pristine()));
    }else keepPreparedMidi=false;
    if(!keepPreparedMidi){
        if(midiMonitoring() && reason!=StopReason::PluginRestart && preparedDocument_ &&
           AudioEngine::sameStoppedPlaybackGraph(*preparedDocument_,document_))
            resetKeyboardAudio(engine_,channelIndex_);
        else engine_.reset();
    }
    preserveRetiredSourceStates();
    playing_ = false;inputRunning_=false;
    // Stop is also used internally by save/import/error recovery. Replace only
    // transport feedback, and never hide an error produced while stopping.
    if((wasActive || wasAuditioning) && status_==previousStatus &&
       (previousStatus.starts_with("Playing.") || previousStatus=="Paused at the current position." || previousStatus=="Previewing sample; project notes unchanged."))
        status_="Stopped. Space plays from the selected position.";
}
AppShell::TakeResult AppShell::pause() {
    liveBaseTempoDeadline_.reset();
    if (recorder_) { finishRecording(); return TakeResult::None; }
    if (midiTake_) { finishMidiRecording(true); return TakeResult::None; }
    if (!playing_)
        return TakeResult::None;
    cancelPlaybackCompilation(true);
    keyboardOff();
    releaseMidiNotes();
    try{
        if(device_ && device_->running())closeLegacyEditorsBeforeAudioStops(engine_,document_);
    }catch(const std::exception &error){status_=error.what();return TakeResult::Failed;}
    const auto pausedRate=device_?device_->sampleRate():48000;
    const bool stopped=!device_ || ((inputSession_ || midiMonitoring()) ? device_->stop() : device_->stopForTransport());
    if(!stopped){device_.reset();inputSession_=inputRunning_=enginePreviewing_=false;}
    if(pluginTake_ && pluginTakeBus_!=SIZE_MAX)engine_.cancelEffectTakeEdits(pluginTakeBus_,pluginTakeSlot_);
    const bool effectControlSettled=engine_.settleEffectControlEdit(true);
    settleStoppedPlaybackPublication();
    if(timedPlayback_){engine_.mainThreadTick();settleTimedPlayback(false);}
    rememberStoppedPlayback(engine_.position(),pausedRate,renderedTimeline());
    const auto take=finishPluginAutomationTake(true);
    clearPluginLoopPreviewStopped();
    clearPlaylistLoopPreviewStopped();
    playing_ = false;
    paused_ = true;
    if(stopped && inputSession_){
        if(takeRestorePending()){
            inputRunning_=enginePreviewing_=false;
            pendingMonitor_=PendingMonitor::PausedInput;
        }else{
            engine_.beginPausedInputMonitoring();
            if(device_)device_->start();
            enginePreviewing_=true;inputRunning_=true;
        }
    }
    if(take==TakeResult::Failed)return take;
    if(!stopped || !effectControlSettled){
        status_=!stopped?"Audio stop failed; check device connection.":"Pending mixer parameter was rejected by the plugin.";
        return TakeResult::Failed;
    }
    if(take==TakeResult::None)status_="Paused at the current position.";
    return take;
}
void AppShell::stopAtPlaybackAnchor() {
    if(audioExportActive())return;
    if (latencyProbe_) {
        stopLatencyCalibration();
        return;
    }
    const bool monitor = inputSession_ && !recorder_;
    const bool preview = rollPreview_.has_value();
    stop(nullptr,StopReason::PlaybackTransition);
    if (!preview && playbackAnchor_) {
        seekBeat_ = *playbackAnchor_;
        restartResumePoint_.reset();
    }
    if(takeRestorePending()){
        // A modal native editor can postpone the last manual restore. Don't
        // start the device with a punched value or replace its receiver.
        pendingMonitor_=monitor?PendingMonitor::Input:PendingMonitor::Editor;
        return;
    }
    if (monitor)try {startInputSession(nullptr, false);} catch(const std::exception &e) {inputError_ = e.what();}
    else resumeVisiblePluginEditor();
    if(!preview)prepareStoppedSong(false);
}
void AppShell::resumeStoppedMonitor(){
    if(pendingMonitor_==PendingMonitor::None || takeRestorePending())return;
    const auto request=std::exchange(pendingMonitor_,PendingMonitor::None);
    if(closeApproved_ || pendingProjectAction_!=ProjectAction::None || pluginFailure_ ||
       projectAudioLoad_ || audioGraphEdit_ || playing_ || enginePreviewing_ || inputRunning_ ||
       auditioning_ || rollPreview_ || assetPreview_ || recordingOwnsTimeline() || latencyProbe_ ||
       paused_!=(request==PendingMonitor::PausedInput))return;
    if(request==PendingMonitor::Editor){
        resumeVisiblePluginEditor();
        prepareStoppedSong(false);
    }else if(inputSession_){
        try{
            if(paused_){
                engine_.beginPausedInputMonitoring();
                if(device_)device_->start();
                enginePreviewing_=inputRunning_=true;
            }else startInputSession(nullptr,false);
        }catch(const std::exception &e){inputError_=e.what();}
    }
}
void AppShell::resumeVisiblePluginEditor(){
    // Native keys sound on the editor's own instrument, not the MIDI audition
    // copy. Only resume the stopped graph if its editor is still visible.
    if(takeRestorePending() || pluginFailure_ || !device_ || !preparedDocument_ || playing_ || paused_ || enginePreviewing_ ||
       inputSession_ || auditioning_ || projectAudioLoad_ || addedAudioPending_)return;
    for(std::size_t i=0;i<document_.channels.size();++i){
        auto *source=engine_.instrument(i);
        if(!source || !source->editorVisible() || !engine_.sourceMatches(i,document_.channels[i]))continue;
        engine_.setAuditionOnly(true);
        refreshMidiAudio(true);
        device_->start();
        enginePreviewing_=true;
        return;
    }
}
void AppShell::toggleTransport() {
    if(cancelPendingSongStart())return;
    if(pendingPatternStart_){pendingPatternStart_.reset();status_="Project audio ready.";return;}
    if (recorder_) { finishRecording(); return; }
    if (rollPreview_ || playing_ || (paused_ && toolbarPaused_)) {
        stopAtPlaybackAnchor();
        return;
    }
    if (patternTransport_) playCurrentPattern();
    else if (!toggleRollPlayback() && !prepareStoppedSong(true)) play();
}
void AppShell::toggleToolbarPlayback(){
    if(cancelPendingSongStart())return;
    if(pendingPatternStart_){pendingPatternStart_.reset();status_="Project audio ready.";return;}
    if(recorder_){finishRecording();return;}
    if(midiTake_){finishMidiRecording(true);return;}
    if(recordingOpen_)return;
    if(rollPreview_){
        if(auditioning_){
            keyboardOff();
            releaseMidiNotes();
            // Keep the callback alive and hand it silence. Native voices and
            // bridged audio stay on the same clock until the pattern resumes.
            if(auditionDevice_)auditionDevice_->holdPlayback(true);
            auditioning_=false;
            status_="Paused at the current position.";
        }else{
            if(auditionDevice_){
                if(!auditionDevice_->running())auditionDevice_->start();
                auditionDevice_->holdPlayback(false);
            }else if(!headlessAudio_)throw std::runtime_error("No audio device. WAV export is available.");
            auditioning_=true;
            status_=rollPreview_->wholePattern ? "Playing the current pattern." :
                auditionEngine_.loopEnabled() ? "Looping the roll time range. Space stops." : "Playing selected notes.";
        }
        return;
    }
    if(playing_){
        if(!playbackAnchor_)playbackAnchor_=seekBeat_;
        pause();
        toolbarPaused_=paused_;
        return;
    }
    if (patternTransport_) playCurrentPattern();
    else if (!toggleRollPlayback() && !prepareStoppedSong(true)) play();
}
void AppShell::setPatternTransport(bool pattern) {
    if (patternTransport_ == pattern) return;
    cancelPendingSongStart();
    const bool running = playing_ || (rollPreview_ && auditioning_);
    if (playing_ || paused_) stopAtPlaybackAnchor();
    else if (rollPreview_) stop();
    pendingPatternStart_.reset();
    patternTransport_ = pattern;
    if (!running) return;
    if (patternTransport_) playCurrentPattern();
    else play();
}
const Document &AppShell::renderedTimeline() const noexcept {
    if(pendingSourceReplay_ && pendingSourceReplay_->tempoMapOnly &&
       pendingSourceReplay_->loopPublication->phase()==LoopPlaybackPublication::Phase::Adopted)
        return *pendingSourceReplay_->after;
    return preparedDocument_?*preparedDocument_:document_;
}
double AppShell::playbackBeat() const {
    return playing_ || paused_
               ? TempoMap(renderedTimeline()).beatAt(double(engine_.position()) /
                                            (device_ ? device_->sampleRate() : 48000))
               : seekBeat_;
}
double AppShell::playheadBeat() const {
    return playing_ && songPlayhead_ ? *songPlayhead_ : playbackBeat();
}
void AppShell::samplePlayheads() {
    songPlayhead_.reset();
    previewPlayhead_.reset();
    const bool preview=rollPreview_ && auditioning_ && auditionGraph_;
    if(!playing_ && !preview)return;
    const auto now=std::uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count());
    const auto sample=[&](const AudioEngine &engine,const Document &score)->std::optional<double> {
        const auto cursor=engine.playbackCursorSnapshot();
        if(!cursor || !(cursor->sampleRate>0))return {};
        const auto frame=playheadFrame(*cursor,engine.midiEventFrameAt(now,true));
        return TempoMap(score).beatAt(double(frame)/cursor->sampleRate);
    };
    if(playing_)songPlayhead_=sample(engine_,renderedTimeline());
    if(preview)previewPlayhead_=sample(auditionEngine_,*auditionGraph_->score);
}
void AppShell::rememberStoppedPlayback(std::uint64_t frame,double rate,const Document &rendered) {
    // A draft tempo must not reinterpret the stopped graph's sample position.
    const TempoMap tempo(rendered);
    seekBeat_=tempo.beatAt(double(frame)/rate);
    restartResumePoint_.reset();
    if(rendered.bpm==document_.bpm && rendered.tempo==document_.tempo &&
       rendered.tempoAutomationEnabled==document_.tempoAutomationEnabled &&
       rendered.tempoOutsideArrangement==document_.tempoOutsideArrangement)
        restartResumePoint_=RestartResumePoint{frame,rate,seekBeat_,tempo.secondsAt(seekBeat_)};
}
void AppShell::prepareMainAudio(double rate,std::uint32_t bridgeFrames,InitialGraphPlugin initial,
                                std::span<InitialGraphPlugin> projectSources,InitialGraphScore *initialScore,RetiringPlugins *retiring){
    const auto worker=pluginWorkerExecutable();
    PatternPluginSync kept;
    // Adding a channel should not close the editors of the existing tracks.
    // The outgoing and incoming receivers were prepared at the same device clock.
    if(projectAudioLoad_ && projectAudioLoad_->addition && canRetainOnInsert(rate,bridgeFrames)){
        for(std::size_t i=0;i<document_.channels.size() && i<projectSources.size();++i){
            const auto &channel=document_.channels[i];
            if(!isPluginKind(channel.kind) || hasPluginInputHistory(channel))continue;
            if(!projectSources[i].source){
                if(auto *source=engine_.retainedInsertSource(document_,channel.id,base_,worker,audioGraphEdit_.has_value()))kept.insert(source);
            }else if(!worker.empty() && engine_.keepStoppedSourceForInsert(i,channel,projectSources[i],base_,worker))
                kept.insert(projectSources[i].source.get());
        }
        for(std::size_t i=document_.channels.size();i<projectSources.size();++i){
            if(projectSources[i].source)continue;
            auto *fx=engine_.retainedInsertSource(document_,projectSources[i].id,base_,worker,audioGraphEdit_.has_value());
            if(fx && pendingPatternSync_.contains(fx))kept.insert(fx);
        }
    }
    preparedDocument_.reset();
    engine_.prepare(document_,base_,rate,false,worker,bridgeFrames,
                    protectDirectVst3Playback_,directVst3ProtectionFrames_,/*deferDirectVst3RestartOpening=*/true,
                    {},std::move(initial),projectSources,audioGraphEdit_?&audioGraphEdit_->retiring:retiring,
                    nullptr,initialScore);
    pendingPatternSync_=std::move(kept);
    // Legacy initialization and chunk restoration can echo parameter edits
    // before a user can open an editor. Both preloads already include them.
    for(std::size_t i=0;i<document_.channels.size();++i){
        if(document_.channels[i].kind!="vst2")continue;
        if(auto *plugin=engine_.instrument(i);plugin && !pendingPatternSync_.contains(plugin)){
            if(std::ranges::any_of(projectSources,[&](const auto &entry){return entry.pitchSibling==plugin;}))continue;
            PluginEditEvent event;
            while(plugin->popPluginEdit(event)){}
            plugin->takePluginEditOverflow();
            plugin->takeStateDirty();
        }
    }
    preparedDocument_=std::make_shared<const Document>(document_);
}
void AppShell::queueAddedAudio(const Document &before) {
    if(!device_ || addedAudioPending_)return;
    addedAudioPending_ = document_.channels.size() > before.channels.size() ||
        std::ranges::any_of(document_.mixer, [&](const MixerStrip &bus) {
            const auto index = std::size_t(&bus - document_.mixer.data());
            return !bus.effects.empty() && (index >= before.mixer.size() ||
                bus.effects.size() > before.mixer[index].effects.size());
        });
    if(addedAudioPending_ && g_)g().requestRedraw();
}

bool AppShell::canTransferPluginSources() {
    if(!device_ || (auditionGraph_ && auditionStateEditable()) ||
       !canRetainOnInsert(device_->sampleRate(),device_->pluginBridgeFrames()) ||
       engine_.observePluginRestartRequests())return false;
    const auto worker=pluginWorkerExecutable();
    for(const auto &source:preparedDocument_->channels){
        // A built-in sampler may rebuild its stream without saving any preset.
        if(!isPluginKind(source.kind))continue;
        if(hasPluginInputHistory(source) ||
           !engine_.retainedInsertSource(document_,source.id,base_,worker))return false;
    }
    for(const auto &bus:preparedDocument_->mixer)
        for(const auto &effect:bus.effects)
            if(effect.enabled && !engine_.retainedInsertSource(document_,effect.id,base_,worker))
                return false;
    return true;
}
bool AppShell::beginAddedAudioLoad(bool captured) {
    if(!addedAudioPending_ || !device_ || playing_ || recordingOwnsTimeline() || takeRestorePending() || recordingOpen_ || exportFuture_.valid() || latencyProbe_)
        return false;
    addedAudioPending_ = false;
    if(preparedDocument_ && *preparedDocument_ == document_) {
        nativeSourceStaging_.retire(std::move(addedAudioPlugin_.source));
        addedAudioPlugin_ = {};
        return false;
    }
    try {
        if(!audioGraphEdit_)stop();
        if(preparedDocument_ && !captured){
            checkPluginCapture();
            // A plain append transfers every current plugin intact. A
            // full state dump here can stall the UI for a second per editor.
            // Keep the save path for replacements and mutable audition graphs.
            const auto canAppend=[&]{
                if(addedAudioPlugin_.id.empty())return false;
                const auto &id=addedAudioPlugin_.id;
                const auto fx=effectLocation(document_,id);
                if(fx){
                    if(document_.channels.size()!=preparedDocument_->channels.size() ||
                       fx->bus>=preparedDocument_->mixer.size() ||
                       fx->slot!=preparedDocument_->mixer[fx->bus].effects.size())return false;
                }else if(document_.channels.size()!=preparedDocument_->channels.size()+1 ||
                         document_.channels.back().id!=id)return false;
                return canTransferPluginSources();
            };
            if(!canAppend())capturePluginStates();
        }
        beginProjectAudioLoad(true);
    } catch(const std::exception &error) {
        nativeSourceStaging_.retire(std::move(addedAudioPlugin_.source));
        addedAudioPlugin_ = {};
        status_ = error.what();
    }
    return projectAudioLoad_.has_value();
}

std::uintptr_t AppShell::playbackEditorOwner() noexcept {
#ifdef _WIN32
    // Only the GUI thread can resolve the parent. The worker validates its
    // process and window again before creating a native editor.
    return reinterpret_cast<std::uintptr_t>(applicationWindowOwner());
#else
    return 0;
#endif
}
void AppShell::PreparedProjectPlugin::load(const std::filesystem::path &worker,double rate,
                                            const PluginLoadStop &cancel,bool captureOrigin,bool preloadMidi,
                                            std::uintptr_t editorOwner){
    // Choose the DLL's architecture before launching a process. Otherwise
    // Standby must shut down an unused x64 process before loading an x86 VST2.
    const auto host=pluginWorkerExecutableFor(worker,path);
    const bool savedOrigin=captureOrigin && pluginStateHasParameterSnapshot(state);
    const auto loadMidi=[&](const std::string &origin) -> std::unique_ptr<PluginWorkerAudioClient::Standby>{
        try{
            auto receiver=std::make_unique<PluginWorkerAudioClient::Standby>(host);
            receiver->loadPlugin(path,rate,index,origin,cancel);
            return receiver;
        }catch(const std::exception &){return {};}
    };
    // Both receivers restore the same authoritative project snapshot. A fresh
    // plugin without saved state needs a captured baseline before it can be cloned.
    std::future<std::unique_ptr<PluginWorkerAudioClient::Standby>> savedMidi;
    if(preloadMidi && savedOrigin)
        savedMidi=std::async(std::launch::async,[&]{return loadMidi(state);});
    playback=std::make_unique<PluginWorkerAudioClient::Standby>(host);
    playback->loadPlaybackPlugin(path,rate,index,state,cancel,
        captureOrigin && !savedOrigin?&inputOrigin.emplace():nullptr,editorOwner);
    if(savedOrigin)inputOrigin=state;
    if(preloadMidi)midi=savedMidi.valid()?savedMidi.get():loadMidi(*inputOrigin);
}
void AppShell::PreparedProjectPlugin::loadNative(double rate,std::uint32_t bridge,bool captureOrigin,
                                                const std::atomic<bool> *stop){
    native=makePlaybackPlugin(path,rate,index,state,bridge,stop);
    // Settle initial port changes before taking the same baseline that
    // prepareInputOrigins() would otherwise read synchronously on first use.
    if(native->processingSuspendedForRestart() && pluginFileKind(path)=="clap" &&
       !native->refreshStoppedMetadata(false))
        throw std::runtime_error("CLAP startup could not stabilize audio ports or latency");
    if(captureOrigin)inputOrigin=capturePluginState(*native);
}
InitialGraphPlugin AppShell::PreparedProjectPlugin::takePlayback(const std::filesystem::path &worker,double rate,
                                                                std::uint32_t bridge){
    if(native)return {id,std::move(native),std::move(inputOrigin)};
    return {id,makeRemotePlugin(worker,path,rate,index,state,bridge,playback.get()),std::move(inputOrigin)};
}
InitialGraphPlugin AppShell::PreparedProjectPlugin::takeMidi(const std::filesystem::path &worker,double rate,
                                                            std::uint32_t bridge){
    if(!midi)return {};
    return {id,makeRemotePlugin(worker,path,rate,index,*inputOrigin,bridge,midi.get())};
}
static auto patternWarmupSource(bool isolated) {
    return [isolated](const Channel &channel) {
        return channel.kind=="vst2" || (isolated && isPluginKind(channel.kind));
    };
}
void AppShell::beginProjectAudioLoad(bool addition) {
    addedAudioPending_ = false;
    if(!device_)return;
    pendingPatternStart_.reset();
    if(addition && patternWarmupPending()){
        // A rapid second insert may overtake the first PAT warmup. Collect
        // completed work, or recover only the parked instances owned by the UI.
        pollPatternWarmups();
        if(patternWarmupPending()){
            auto &parked=patternWarmups_.back().result;
            // After construction the task may still be gathering tail and
            // parameter metadata. Never give unfinished entries to a new PAT.
            for(auto &entry:parked.plugins)if(!entry.controlsReady())
                nativeSourceStaging_.retire(std::move(entry.source));
            std::erase_if(parked.plugins,[](const auto &entry){return !entry.source;});
            setPreparedRollPlugins(std::move(parked));
        }
    }
    for(auto &job:patternWarmups_)job.cancel->store(true);
    if(!addition)setPreparedRollPlugins();

    ProjectAudioLoad load;
    load.project=std::make_shared<const Document>(document_);
    load.worker=pluginWorkerExecutable();
    load.rate=device_->sampleRate();
    load.bridge=device_->pluginBridgeFrames();
    for(const auto &channel:load.project->channels)load.sources.push_back({&channel,nullptr});
    for(const auto &bus:load.project->mixer)
        for(const auto &effect:bus.effects)
            if(effect.enabled)load.sources.push_back({nullptr,&effect});
    if(load.sources.empty())return;
    load.addition = addition;
    if(addition)load.initial = std::move(addedAudioPlugin_);
    else addedAudioPlugin_ = {};
    load.loaded.reserve(load.sources.size());
    load.rollEffects=!load.worker.empty() && std::ranges::any_of(load.sources,[](const auto &s){return s.effect!=nullptr;});
    load.rollSources=std::ranges::any_of(load.project->channels,patternWarmupSource(!load.worker.empty()));
    const bool previewSf=!headlessAudio_ && std::ranges::any_of(load.project->channels,[](const auto &c){return c.kind=="sf2";});
    load.wantsPreview=previewSf || load.rollSources || load.rollEffects;
    previewOpen_.warmWhenReady.reset();
#ifdef _WIN64
    collectPreviewDevice();
    if(load.wantsPreview && !auditionDevice_ && !previewOpen_.task.valid()){
        try{
            previewOpen_.settings=audioSettings_;
            previewOpen_.task=MiniaudioBackend::preparePreview(previewDeviceOwner_,auditionEngine_,audioSettings_);
            previewOpen_.deadline=std::chrono::steady_clock::now()+std::chrono::milliseconds(250);
        }catch(const std::exception &){ /* Retry on explicit audition. */ }
    }
    if(auditionDevice_)startKeyboardWarmup(load);
#else
    startKeyboardWarmup(load);
#endif
    // Keep light empty/default projects synchronous. A plugin load already
    // spans UI frames, so overlap score compilation with its control work.
    if(std::ranges::any_of(load.sources,[](const auto &s){return s.effect || isPluginKind(s.channel->kind);})){
        try{load.score.start(load.project,load.rate,load.cancel);}
        catch(const std::system_error &){ /* prepare() can compile synchronously. */ }
    }
    projectAudioLoad_.emplace(std::move(load));
}
bool AppShell::collectPreviewDevice(){
    auto &job=previewOpen_;
    if(!job.task.valid() || job.task.wait_for(std::chrono::seconds(0))!=std::future_status::ready)return false;
    try{
        auto endpoint=job.task.get();
        if(!auditionDevice_ && job.matches(audioSettings_)){
            auditionDevice_=std::move(endpoint);
            return true;
        }
#ifdef _WIN64
        // A settings change or explicit audition overtook the open. Release
        // the dormant device on its COM owner without blocking this frame.
        previewDeviceOwner_.submit([old=std::move(endpoint)]() mutable {old.reset();});
#endif
    }catch(const std::exception &){ /* A failed preview cannot block SONG. */ }
    return false;
}
void AppShell::startKeyboardWarmup(ProjectAudioLoad &load){
    if(midiMonitoring() && !midiHistoryQuarantined_ && !load.worker.empty() && channelIndex_<load.project->channels.size()){
        const auto &channel=load.project->channels[channelIndex_];
        if((isPluginKind(channel.kind)) && !hasPluginInputHistory(channel)){
            try{
#ifndef _WIN64
                if(!auditionDevice_)auditionDevice_=std::make_unique<MiniaudioBackend>(auditionEngine_,audioSettings_);
#endif
                load.keyboard=std::async(std::launch::async,[project=load.project,selected=channelIndex_,worker=load.worker,
                                                              root=base_,rate=auditionDevice_->sampleRate(),cancel=load.cancel]{
                    const auto &source=project->channels[selected];
                    const auto atRoot=[&](const std::string &asset){
                        auto path=pathFromUtf8(asset);return path.is_relative()?root/path:path;
                    };
                    std::vector<PreparedProjectPlugin> plugins;
                    plugins.push_back({source.id,atRoot(source.asset),source.pluginState,source.preset});
                    plugins.back().load(worker,rate,*cancel,true,true);
                    for(const auto &bus:project->mixer)for(const auto &effect:bus.effects)if(effect.enabled){
                        plugins.push_back({effect.id,atRoot(effect.asset),effect.state,effect.index});
                        plugins.back().load(worker,rate,*cancel,false,false);
                    }
                    return plugins;
                });
            }catch(const std::exception &error){midiError_=error.what();}
        }
    }
}
bool AppShell::canRetainOnInsert(double rate,std::uint32_t bridge) const {
    return preparedDocument_ && !pluginFailure_ && !inputSession_ && !midiMonitoring() &&
        !patternSourceMask_ && (!device_ || !device_->running()) && (!auditionDevice_ || !auditionDevice_->running()) &&
        engine_.playbackTimingMatches(rate,bridge);
}

IInstrument *AppShell::patternSourceOwner(const Document &score,const Channel &channel,double rate,
                                          std::uint32_t bridge,const std::filesystem::path &worker) {
    // Only plain stopped receivers can be handed off. MIDI validation and
    // program/parameter chase need an independent, fully functional receiver.
    const bool soundFont=channel.kind=="sf2";
    if(!preparedDocument_ || inputSession_ || midiMonitoring() || pluginFailure_ ||
       (!soundFont && !isPluginKind(channel.kind)) || !engine_.playbackTimingMatches(rate,bridge) ||
       (device_ && device_->running()) || (auditionDevice_ && auditionDevice_->running()) ||
       hasPluginInputHistory(channel))return nullptr;
    if(!soundFont && worker.empty()){
        if(recordingOwnsTimeline())return nullptr;
        // VST2 can move between stopped graphs on its original control thread.
        // Direct VST3 also needs the specialised opening/restart checks.
        if(channel.kind!="vst2" && (channel.kind!="vst3" || protectDirectVst3Playback_ ||
           coverDirectVst3OpeningRestarts_ ||
           std::ranges::any_of(score.mixer,[](const auto &bus){return !bus.effects.empty();})))return nullptr;
    }
    const auto targetsSource=[&](const auto &event){return event.channelId==channel.id;};
    // A clip may redirect channel events to a different rack instrument.
    // Unrelated tracks' control data must not force a second synth instance.
    const bool redirected=std::ranges::any_of(score.clips,[&](const auto &clip){
        return !clip.channelScoped && clip.channelId==channel.id;
    });
    const auto applicable=[&](const auto &events){
        return redirected?!events.empty():std::ranges::any_of(events,targetsSource);
    };
    if(std::ranges::any_of(score.patterns,[&](const Pattern &part){
        return !part.midiSysEx.empty() || applicable(part.midiControls) || applicable(part.pluginInputStates) ||
               applicable(part.masterPitch) || applicable(part.masterExpression);
    }) || std::ranges::any_of(score.automation,[&](const AutomationLane &lane){
        return lane.channelId==channel.id && lane.enabled && !lane.outsideArrangement &&
               (pluginAutomationId(lane.parameter).has_value() || pedalAutomationTarget(lane.parameter));
    }))return nullptr;
    if(soundFont){
        const auto &channels=preparedDocument_->channels;
        const auto found=std::ranges::find(channels,channel.id,&Channel::id);
        if(found!=channels.end() && found->sf2Tone!=channel.sf2Tone){
            const auto index=std::size_t(found-channels.begin());
            auto updated=std::make_shared<Document>(*preparedDocument_);
            auto &source=updated->channels[index];
            source.sf2Tone=channel.sf2Tone;
            if(sameInstrumentSource(source,channel) && engine_.updateSoundFontTone(index,*found,source))
                preparedDocument_=std::move(updated);
        }
    }
    auto *owner=engine_.retainedInsertSource(score,channel.id,base_,worker);
    if(!owner || soundFont)return owner;
    if(worker.empty()){
        if(channel.kind=="vst2")return (canShareDirectVst2Transport(*owner) || isolatedSchedulingFlags(*owner))?owner:nullptr;
        return canShareDirectVst3Transport(*owner)?owner:nullptr;
    }
    return isolatedSchedulingFlags(*owner)?owner:nullptr;
}

void AppShell::setPreparedRollPlugins(std::optional<PreparedRollPlugins> next) {
    // Matched receivers have already moved into the new PAT or its graph.
    // Evict only the unused ones. Dropping the optional directly can wait
    // for a native SDK owner even after the warmup itself has finished.
    if(preparedRollPlugins_){
        using Stage=AudioGraphEdit::Stage;
        const bool rebuilding=audioGraphEdit_ &&
            (audioGraphEdit_->stage==Stage::Rebuild || audioGraphEdit_->stage==Stage::Load);
        for(auto &entry:preparedRollPlugins_->plugins){
            if(!entry.source || isPatternSourceSlot(entry.source.get()))continue;
            if(rebuilding)audioGraphEdit_->retiring.push_back(std::move(entry.source));
            else nativeSourceStaging_.retire(std::move(entry.source));
        }
    }
    preparedRollPlugins_=std::move(next);
}

void AppShell::startPatternWarmup(const ProjectAudioLoad &load) {
    const auto isolated = !load.worker.empty();
    const auto preloadRollSource = patternWarmupSource(isolated);
    const bool hasRollEffects=load.rollEffects;
#ifndef _WIN64
    if(load.wantsPreview && !auditionDevice_){
        try{auditionDevice_=std::make_unique<MiniaudioBackend>(auditionEngine_,audioSettings_);}
        catch(const std::exception &){ /* Retry on explicit audition. */ }
    }
#endif
    if (auditionDevice_ && (hasRollEffects || load.rollSources)) {
        try{
            const auto rate=auditionDevice_->sampleRate();
            const auto bridge=auditionDevice_->pluginBridgeFrames();
            PreparedRollPlugins next{load.project,{},load.worker,rate,bridge};
            std::unordered_set<std::string> ready;
            // Capture on insertion can turn an empty preset into a serialized
            // one. Keep the parked receiver's real descriptor until PAT can
            // verify the exchange with the live project owner.
            std::shared_ptr<Document> parked;
            const auto reusable=[&](const Document &old,const std::string &id){
                const auto a=std::ranges::find(old.channels,id,&Channel::id);
                const auto b=std::ranges::find(load.project->channels,id,&Channel::id);
                if(a==old.channels.end() || b==load.project->channels.end())return false;
                if(sameInstrumentSource(*a,*b))return true;
                const auto index=std::size_t(b-load.project->channels.begin());
                if(!isolated || !load.addition || midiMonitoring() || a->kind!=b->kind || a->asset!=b->asset ||
                   a->preset!=b->preset || a->bank!=b->bank || !pendingPatternSync_.contains(engine_.instrument(index)))
                    return false;
                if(!parked)parked=std::make_shared<Document>(*load.project);
                parked->channels[index].pluginState=a->pluginState;
                return true;
            };
            if(preparedRollPlugins_ && preparedRollPlugins_->rate==rate &&
               preparedRollPlugins_->bridge==bridge && preparedRollPlugins_->worker==load.worker){
                const auto &old=*preparedRollPlugins_->project;
                for(auto &entry:preparedRollPlugins_->plugins){
                    // Layouts have no preset of their own. Recreate them from
                    // the retained owner after capture rather than restoring
                    // a previous, possibly empty, serialized state.
                    if(isPatternSourceSlot(entry.source.get()))continue;
                    bool match=reusable(old,entry.id);
                    if(const auto prev=effectLocation(old,entry.id)){
                        const auto now=effectLocation(*load.project,entry.id);
                        match=now && old.mixer[prev->bus].effects[prev->slot]==load.project->mixer[now->bus].effects[now->slot];
                    }
                    if(match && entry.source){
                        ready.insert(entry.id);
                        next.plugins.push_back(std::move(entry));
                    }
                }
            }
            if(load.addition && auditionGraphMatches(rate,bridge,load.worker) && auditionGraph_->range &&
               !auditionDevice_->running() && !midiMonitoring()){
                const auto &old=*auditionGraph_->score;
                for(const auto &channel:old.channels){
                    if(ready.contains(channel.id) || !preloadRollSource(channel))continue;
                    auto *parkedSource=auditionEngine_.retainedInsertSource(old,channel.id,base_,load.worker);
                    if(parkedSource && !isPatternSourceSlot(parkedSource) && reusable(old,channel.id))
                        ready.insert(channel.id);
                }
                // Adding another channel doesn't invalidate an unchanged
                // parked insert. Playback verifies the descriptor again.
                if(hasRollEffects)for(const auto &bus:load.project->mixer)for(const auto &fx:bus.effects)
                    if(fx.enabled && auditionEngine_.retainedInsertSource(*load.project,fx.id,base_,load.worker))
                        ready.insert(fx.id);
            }
            bool needWorker=hasRollEffects && std::ranges::any_of(load.project->mixer,[&](const auto &bus){
                return std::ranges::any_of(bus.effects,[&](const auto &fx){
                    return fx.enabled && !ready.contains(fx.id);
                });
            });
            for(const auto &channel:load.project->channels){
                if(!preloadRollSource(channel) || ready.contains(channel.id))continue;
                if(auto *owner=patternSourceOwner(*load.project,channel,rate,bridge,load.worker)){
                    ready.insert(channel.id);
                    next.plugins.push_back({channel.id,std::make_unique<PatternSourceSlot>(*owner)});
                }else needWorker=true;
            }
            if(parked)next.project=std::move(parked);
            if(!needWorker){
                setPreparedRollPlugins(std::move(next));
                return;
            }
            setPreparedRollPlugins();
            if(effectImport_ && (!load.addition || load.worker!=effectImport_->worker || rate!=effectImport_->rate ||
               effectImport_->id.empty() || !effectLocation(*load.project,effectImport_->id)))discardEffectImport();
            auto cancel=effectImport_?effectImport_->cancel:std::make_shared<std::atomic<bool>>(false);
            auto task=std::async(std::launch::async,[project=load.project,root=base_,worker=load.worker,
                rate,cancel,preloadRollSource,owner=playbackEditorOwner(),ready=std::move(ready),fx=std::exchange(effectImport_,{})]() mutable {
                const auto host=currentExecutable();
                std::vector<PreparedProjectPlugin> plugins;
                // Capture pristine MIDI origins during preload, not from the
                // GUI thread in the first seek after pressing Space.
                const auto collect = [&](const std::string &id,const std::string &asset,const std::string &state,int index,bool instrument) {
                    if(ready.contains(id))return;
                    auto path=pathFromUtf8(asset);
                    if(path.is_relative())path=root/path;
                    if(!instrument && fx && fx->id==id){
                        try{
                            auto prepared=fx->task.get();
                            auto &slot=prepared.front();
                            if(slot.path==path && slot.index==index &&
                               (slot.state==state || (slot.inputOrigin && *slot.inputOrigin==state))){
                                slot.id=id;
                                plugins.push_back(std::move(slot));
                                return;
                            }
                        }catch(const std::exception &){
                            if(cancel->load())return;
                            // Retry with the full project descriptor below.
                        }
                    }
                    // Never open a native DLL on a short-lived loader thread.
                    // Some plugins need that thread all the way through effClose.
                    // Unshareable native receivers are created by startRollPreview.
                    if(worker.empty() && pluginWorkerExecutableFor(host,path)==host)return;
                    plugins.push_back({id,std::move(path),state,index});
                };
                for(const auto &channel:project->channels){
                    if(cancel->load())return plugins;
                    if(preloadRollSource(channel))collect(channel.id,channel.asset,channel.pluginState,channel.preset,true);
                }
                const auto instruments=plugins.size();
                if(!worker.empty())for(const auto &bus:project->mixer)for(const auto &effect:bus.effects){
                    if(cancel->load())return plugins;
                    if(effect.enabled)collect(effect.id,effect.asset,effect.state,effect.index,false);
                }
                loadIsolatedBatch(plugins.size(),cancel.get(),[&](std::size_t i,const PluginLoadStop &stop){
                    auto &plugin=plugins[i];
                    if(plugin.playback)return; // Already prepared by effect import.
                    const bool instrument=i<instruments;
                    plugin.load(worker.empty()?host:worker,rate,stop,instrument || plugin.state.empty(),false,instrument?owner:0);
                });
                return plugins;
            });
            patternWarmups_.push_back({std::move(next),std::move(cancel),std::move(task)});
        }catch(const std::exception &error){status_=std::string(L("Pattern plugin preload failed."))+" "+error.what();}
    }
    else setPreparedRollPlugins();
}

bool AppShell::patternWarmupPending() const {
    return !patternWarmups_.empty() && !patternWarmups_.back().cancel->load();
}

#ifdef _WIN64
bool AppShell::deferPatternLoad(const Document &preview,double rate,std::uint32_t bridge,
        const std::filesystem::path &worker,std::vector<InitialGraphPlugin> &ready,
        const RollTimeRange &range,bool repeat,double resumeBeat,const std::unordered_set<std::string> *selection){
    // Creating a second copy of every native DLL at project load wastes
    // memory on SONG-only sessions. Fill just the holes left after loans
    // and exact parked receivers have been accounted for.
    if(!auditionDevice_ || channelIndex_>=document_.channels.size())return false;
    std::vector<PreparedProjectPlugin> missing;
    const auto add=[&](const std::string &id,const std::string &asset,const std::string &state,int index){
        if(std::ranges::find(ready,id,&InitialGraphPlugin::id)==ready.end())
            missing.push_back({id,base_/pathFromUtf8(asset),state,index});
    };
    for(const auto &channel:preview.channels)if(isPluginKind(channel.kind))
        add(channel.id,channel.asset,channel.pluginState,channel.preset);
    const auto instruments=missing.size();
    for(const auto &bus:preview.mixer)for(const auto &fx:bus.effects)if(fx.enabled)
        add(fx.id,fx.asset,fx.state,fx.index);
    if(missing.empty())return false;
    PendingPatternStart pending{range,repeat,{},resumeBeat,document_.channels[channelIndex_].id,true};
    if(selection)pending.selection=*selection;
    else if(!repeat && !preview.patterns.empty()){
        // Tempo edits re-enter with an already filtered selection.
        auto &ids=pending.selection.emplace();
        for(const auto &note:preview.patterns.front().notes)ids.insert(note.id);
    }
    auto cancel=std::make_shared<std::atomic<bool>>(false);
    // Null entries and source layouts are loans. Re-evaluate them at
    // adoption, since the user can still edit or stop during loading.
    std::erase_if(ready,[](const auto &entry){return !entry.source || isPatternSourceSlot(entry.source.get());});
    PreparedRollPlugins result{std::make_shared<Document>(preview),std::move(ready),worker,rate,bridge};
    std::vector<std::shared_ptr<DirectPluginThread>> legacy;
    if(worker.empty())for(const auto &plugin:missing)legacy.push_back(replacementThreads_.legacyOwner(plugin.path));
    auto prepare=[plugins=std::move(missing),legacy=std::move(legacy),cancel,instruments,worker,rate,bridge,
                  owner=playbackEditorOwner()]() mutable {
        if(worker.empty()){
            const auto host=currentExecutable();
            for(std::size_t i=0;i<plugins.size() && !cancel->load();++i){
                auto &plugin=plugins[i];
                if(pluginWorkerExecutableFor(host,plugin.path)!=host)
                    plugin.load(host,rate,*cancel,i<instruments,false,i<instruments?owner:0);
                else if(legacy[i]){
                    legacy[i]->invoke([&]{
                        if(!cancel->load())plugin.loadNative(rate,bridge,i<instruments,cancel.get());
                    });
                }else plugin.loadNative(rate,bridge,i<instruments,cancel.get());
            }
        }else{
            loadIsolatedBatch(plugins.size(),cancel.get(),[&](std::size_t i,const PluginLoadStop &stop){
                plugins[i].load(worker,rate,stop,i<instruments,false,i<instruments?owner:0);
            });
        }
        return std::move(plugins);
    };
    // Do not queue heavy constructors ahead of an active SONG editor.
    auto task=worker.empty()?replacementThreads_.available().submit(std::move(prepare)):
                             std::async(std::launch::async,std::move(prepare));
    patternWarmups_.push_back({std::move(result),std::move(cancel),std::move(task)});
    pendingPatternStart_=std::move(pending);
    status_="Preparing pattern instruments...";
    return true;
}
#endif

void AppShell::pollPatternWarmups() {
    PluginWorkerAudioClient::GraphExitScope deferWorkerExits;
    for(auto it=patternWarmups_.begin();it!=patternWarmups_.end();){
        // Destroying a running async future would wait on the window thread.
        if(it->task.valid() && it->task.wait_for(std::chrono::seconds(0))!=std::future_status::ready){++it;continue;}
        auto &result=it->result;
        const auto retire=[&]{
            for(auto &entry:result.plugins)nativeSourceStaging_.retire(std::move(entry.source));
        };
        if(it->cancel->load()){
            // A completed DLL load can race cancellation. Both the task and
            // the parked slots may own unused instances on different loops.
            if(it->task.valid())try{
                for(auto &plugin:it->task.get())nativeSourceStaging_.retire(std::move(plugin.native));
            }catch(...){/* A cancelled warmup has no error to publish. */}
            retire();
        }else try{
            // Once construction completes, dispatch the same metadata reads
            // as the SONG graph. A busy SDK loop must not hold up the next
            // frame or a Space press cancelling the pending PAT start.
            if(it->task.valid())for(auto &plugin:it->task.get()){
                auto &entry=result.plugins.emplace_back(plugin.takePlayback(
                    result.worker.empty()?currentExecutable():result.worker,result.rate,result.bridge));
                if(result.worker.empty() && result.project)
                    entry.stageControls(entry.source.get(),effectLocation(*result.project,entry.id).has_value());
            }
            if(!std::ranges::all_of(result.plugins,&InitialGraphPlugin::controlsReady)){++it;continue;}
            setPreparedRollPlugins(std::move(result));
        }catch(const std::exception &error){
            retire();
            pendingPatternStart_.reset();
            status_=std::string(L("Pattern plugin preload failed."))+" "+error.what();
        }
        it=patternWarmups_.erase(it);
    }
    if(!patternWarmupPending() && pendingPatternStart_ && !waitingForPreviewDevice()){
        auto request=std::move(*pendingPatternStart_);
        pendingPatternStart_.reset();
        if(!playing_ && !rollPreview_ && !closeApproved_ && channelIndex_<document_.channels.size() &&
           document_.channels[channelIndex_].id==request.channel && patternIndex_<document_.patterns.size() &&
           document_.patterns[patternIndex_].id==request.range.patternId){
            try{playRollRange(request.range,request.repeat,request.selection?&*request.selection:nullptr,
                              request.startBeat,request.captured);}
            catch(const std::exception &error){status_=error.what();}
        }
    }
}

void AppShell::pollProjectAudioLoad() {
    auto &load=*projectAudioLoad_;
    if(!load.presented)return;
    std::string name;
    try {
        using Stage=ProjectAudioLoad::Stage;
        if(collectPreviewDevice() && load.wantsPreview)startKeyboardWarmup(load);
        // Cached entries require no SDK work. Consume them in the same poll
        // instead of waiting for a repaint for every existing track and effect.
        if(load.stage==Stage::Sources && load.addition && !load.sourceTask.valid() &&
           !load.needsVst2Bridge.valid() && load.isolated.empty()){
            const bool retain=canRetainOnInsert(load.rate,load.bridge);
            while(load.loaded.size()<load.sources.size()){
                const auto [channel,effect]=load.sources[load.loaded.size()];
                const auto &id=channel?channel->id:effect->id;
                if(load.initial.source && load.initial.id==id)
                    load.loaded.push_back(std::move(load.initial));
                else if(retain && (!channel || channel->kind=="sf2" ||
                        (isPluginKind(channel->kind) && !hasPluginInputHistory(*channel))) &&
                        engine_.retainedInsertSource(*load.project,id,base_,load.worker,audioGraphEdit_.has_value()))
                    load.loaded.push_back({id,{}});
                else break;
            }
        }
        if(load.loaded.size()==load.sources.size()){
            if(load.stage==Stage::Sources){
                if(load.worker.empty()){
                    // Parameter enumeration and tail queries can block behind
                    // an editor. Dispatch them to each native owner in advance.
                    for(std::size_t i=0;i<load.loaded.size();++i){
                        auto &entry=load.loaded[i];
                        auto *receiver=entry.source.get();
                        if(!receiver && load.addition)
                            receiver=engine_.retainedInsertSource(*load.project,entry.id,base_,load.worker,audioGraphEdit_.has_value());
                        entry.stageControls(receiver,load.sources[i].effect!=nullptr);
                    }
                }
                load.stage=Stage::Graph;
                if(!load.addition)return;
            }
            if(load.stage==Stage::Graph){
                if(!load.score.ready() || !std::ranges::all_of(load.loaded,&InitialGraphPlugin::controlsReady))return;
                engine_.setLoop(loop_);
                // An append can keep the receiver while its editor is opening.
                // pollOpeningPluginEditors verifies the id and pointer before
                // consuming the result and discards any retired requests.
                if(!load.addition)openingPluginEditors_.clear();
                prepareMainAudio(load.rate,load.bridge,{},load.loaded,&load.score);
                load.stage=Stage::Origins;
                return;
            }
            if(load.stage==Stage::Origins){
                engine_.prepareInputOrigins();
                load.stage=Stage::Midi;
                if(midiMonitoring()){
                    // Construct only the SDK seed here. Live MIDI and its
                    // input history stay bound to their original control owner.
                    if(load.worker.empty() && !load.midiSeed.source && !midiHistoryQuarantined_ &&
                       channelIndex_<document_.channels.size()){
                        const auto &source=document_.channels[channelIndex_];
                        try{
                            if(isPluginKind(source.kind) && !hasPluginInputHistory(source)){
                                load.midiSeedGeneration=midiControlInput_.generation();
                                load.sourceTask=engine_.stageDirectInputSeed(channelIndex_,load.cancel);
                            }
                        }catch(const std::exception &error){midiError_=error.what();load.stage=Stage::Keyboard;}
                    }
                    return;
                }
            }
            if(load.stage==Stage::Midi && load.sourceTask.valid()){
                if(load.sourceTask.wait_for(std::chrono::seconds(0))!=std::future_status::ready)return;
                try{
                    auto seed=load.sourceTask.get();
                    const bool monitoring=midiMonitoring() && !midiHistoryQuarantined_ && channelIndex_<document_.channels.size();
                    if(!monitoring || load.midiSeedGeneration!=midiControlInput_.generation() ||
                       seed.id!=document_.channels[channelIndex_].id || hasPluginInputHistory(document_.channels[channelIndex_])){
                        nativeSourceStaging_.retire(std::move(seed.source));
                        if(monitoring){load.stage=Stage::Origins;return;}
                    }else load.midiSeed=std::move(seed);
                }catch(const std::exception &error){midiError_=error.what();load.stage=Stage::Keyboard;}
            }
            if(load.stage==Stage::Midi){
                if(midiMonitoring() && channelIndex_<document_.channels.size()){
                    const auto &kind=document_.channels[channelIndex_].kind;
                    if(isPluginKind(kind)){
                        // The stopped graph can prepare the live receiver before
                        // playback. Play reuses it for the same MIDI device epoch.
                        try{
                            auto seed=load.midiSeed.id==document_.channels[channelIndex_].id?
                                std::move(load.midiSeed.source):nullptr;
                            primeMidiControls(engine_,channelIndex_,std::move(seed));
                        }
                        catch(const std::exception &error){midiError_=error.what();}
                    }
                }
                nativeSourceStaging_.retire(std::move(load.midiSeed.source));
                load.stage=Stage::Keyboard;
                if(load.keyboard.valid())return;
            }
            // Keep drawing while the endpoint opens. An unavailable driver
            // must not hold up an otherwise ready SONG indefinitely.
            if(load.wantsPreview && waitingForPreviewDevice()){
                if(std::chrono::steady_clock::now()<previewOpen_.deadline)return;
                previewOpen_.warmWhenReady=preparedDocument_;
                previewOpen_.effects=load.rollEffects;
                previewOpen_.sources=load.rollSources;
            }
            if(load.keyboard.valid()){
                if(load.keyboard.wait_for(std::chrono::seconds(0))!=std::future_status::ready)return;
                try{
                    auto plugins=load.keyboard.get();
                    if(midiMonitoring() && auditionDevice_ && channelIndex_<document_.channels.size() &&
                       plugins.front().id==document_.channels[channelIndex_].id){
                        const auto rate=auditionDevice_->sampleRate();
                        const auto bridge=auditionDevice_->pluginBridgeFrames();
                        auto midi=plugins.front().takeMidi(load.worker,rate,bridge);
                        std::vector<InitialGraphPlugin> sources;
                        sources.reserve(plugins.size());
                        for(auto &plugin:plugins)sources.push_back(plugin.takePlayback(load.worker,rate,bridge));
                        prepareKeyboardAudition({},sources,std::move(midi.source));
                    }
                }catch(const std::exception &error){midiError_=error.what();}
            }
            status_="Project audio ready.";
            startPatternWarmup(load);
            refreshAutomaticInputPreload(true);
            projectAudioLoad_.reset();
            if(g_)g().requestRedraw();
            return;
        }
        const auto [channel,effect]=load.sources[load.loaded.size()];
        const auto &id=channel?channel->id:effect->id;
        const auto &asset=channel?channel->asset:effect->asset;
        name=channel?channel->name:pathToUtf8(pathFromUtf8(asset).stem());
        InitialGraphPlugin source;
        auto worker=load.worker;
#ifdef _WIN32
        // A 32-bit VST2 always has its own process, including in direct mode.
        // Determine the route once. Opening the DLL from the UI on every
        // progress frame also races the loader on slow or network drives.
        if(worker.empty() && !load.sourceTask.valid() &&
           (channel?channel->kind=="vst2":pluginFileKind(pathFromUtf8(asset))=="vst2")){
            const auto host=pluginWorkerExecutable(true);
#ifdef _WIN64
            if(!load.isolated.empty())worker=host;
            else{
                if(!load.needsVst2Bridge.valid()){
                    directPlugins_.start();
                    load.needsVst2Bridge=directPlugins_.submit([host,path=base_/pathFromUtf8(asset)]{
                        return pluginWorkerExecutableFor(host,path)!=host;
                    });
                    return;
                }
                if(load.needsVst2Bridge.wait_for(std::chrono::seconds(0))!=std::future_status::ready)return;
                if(load.needsVst2Bridge.get())worker=host;
            }
#else
            if(!load.isolated.empty() || pluginWorkerExecutableFor(host,base_/pathFromUtf8(asset))!=host)worker=host;
#endif
        }
#endif
        if(channel && isBuiltinInstrument(*channel)){
            if(!load.sourceTask.valid()){
                load.sourceTask=std::async(std::launch::async,
                    [channel,project=load.project,base=base_,rate=load.rate]{
                        return InitialGraphPlugin{channel->id,makeBuiltinInstrument(*channel,base,rate,false,{},project.get())};
                    });
                return;
            }
            if(load.sourceTask.wait_for(std::chrono::seconds(0))!=std::future_status::ready)return;
            source=load.sourceTask.get();
        }else if(!worker.empty()){
            // Only independent, process-isolated receivers may initialise together.
            // Inserts still check retention before each launch. Direct-mode
            // bridges are scheduled singly, without looking ahead to a native SDK.
            const auto width=load.addition || load.worker.empty()?1u:isolatedLoadWidth();
            while(load.isolated.size()<width && load.loaded.size()+load.isolated.size()<load.sources.size()){
                const auto next=load.sources[load.loaded.size()+load.isolated.size()];
                if(next.channel && isBuiltinInstrument(*next.channel))break;
                const bool preloadMidi=next.channel && midiMonitoring() && !midiHistoryQuarantined_ &&
                    channelIndex_<load.project->channels.size() && next.channel==&load.project->channels[channelIndex_] &&
                    !hasPluginInputHistory(*next.channel);
                load.isolated.push_back(std::async(std::launch::async,
                    [worker,rate=load.rate,cancel=load.cancel,root=base_,project=load.project,next,
                     preloadMidi,owner=next.channel?playbackEditorOwner():0]{
                        (void)project; // Keeps both document pointers in next alive.
                        const auto [ch,fx]=next;
                        auto path=pathFromUtf8(ch?ch->asset:fx->asset);
                        if(path.is_relative())path=root/path;
                        PreparedProjectPlugin result{ch?ch->id:fx->id,std::move(path),
                            ch?ch->pluginState:fx->state,ch?ch->preset:fx->index};
                        result.load(worker,rate,*cancel,bool(ch),preloadMidi,owner);
                        return result;
                    }));
            }
            // Let a fast effect free its slot even when a large instrument
            // is still loading. The graph binds by ID in original document order.
            const auto ready=std::ranges::find_if(load.isolated,[](const auto &job){
                return job.wait_for(std::chrono::seconds(0))==std::future_status::ready;
            });
            if(ready==load.isolated.end())return;
            if(ready!=load.isolated.begin()){
                const auto first=load.loaded.size();
                std::swap(load.sources[first],load.sources[first+std::size_t(ready-load.isolated.begin())]);
                std::iter_swap(ready,load.isolated.begin());
                const auto [ch,fx]=load.sources[first];
                name=ch?ch->name:pathToUtf8(pathFromUtf8(fx->asset).stem());
            }
            auto isolated=load.isolated.front().get();
            load.isolated.pop_front();
            if(isolated.midi)load.midiSeed=isolated.takeMidi(worker,load.rate,load.bridge);
            load.loaded.push_back(isolated.takePlayback(worker,load.rate,load.bridge));
            return;
        }else{
#ifdef _WIN64
            if(!load.sourceTask.valid()){
                // Opening remains serial, but an instrument's native windows
                // must not delay transport queries to the other instruments
                // or the insert chain. Keep each on a reusable SDK owner.
                auto path=base_/pathFromUtf8(asset);
                auto &owner=replacementThreads_.forLoad(path,channel?nullptr:&directPlugins_);
                load.sourceTask=owner.submit([id,path=std::move(path),rate=load.rate,capture=bool(channel),
                        preset=channel?channel->preset:effect->index,state=channel?channel->pluginState:effect->state,
                        bridge=load.bridge,cancel=load.cancel]() mutable -> InitialGraphPlugin {
                    if(cancel->load())return {};
                    PreparedProjectPlugin plugin{id,std::move(path),std::move(state),preset};
                    plugin.loadNative(rate,bridge,capture,cancel.get());
                    return plugin.takePlayback({},rate,bridge);
                });
                return;
            }
            if(load.sourceTask.wait_for(std::chrono::seconds(0))!=std::future_status::ready)return;
            source=load.sourceTask.get();
#else
            source={id,makePlaybackPlugin(base_/pathFromUtf8(asset),load.rate,channel?channel->preset:effect->index,
                                      channel?channel->pluginState:effect->state,load.bridge)};
#endif
        }
        load.loaded.push_back(std::move(source));
    }catch(const std::exception &error){
        load.cancel->store(true,std::memory_order_release);
        // Another process can still be opening its instrument when a sibling
        // fails. Dropping its last async future here would block the GUI.
        for(auto &job:load.isolated)
            if(job.valid())cancelledPluginLoads_.push_back(std::move(job));
        if(!load.score.ready())cancelledProjectScores_.push_back(std::move(load.score));
        if(load.keyboard.valid())patternWarmups_.push_front({{},load.cancel,std::move(load.keyboard)});
        PluginWorkerAudioClient::GraphExitScope deferWorkerExits;
        // One failed instance must not wait on a previously opened editor
        // while unwinding the rest of this batch.
        for(auto &entry:load.loaded)nativeSourceStaging_.retire(std::move(entry.source));
        nativeSourceStaging_.retire(std::move(load.initial.source));
        nativeSourceStaging_.retire(std::move(load.midiSeed.source));
        projectAudioLoad_.reset();
        preparedDocument_.reset();
        engine_.releasePrepared(audioGraphEdit_?&audioGraphEdit_->retiring:nullptr);
        status_=std::string(L("Project audio preload failed."))+" "+name+(name.empty()?"":" — ")+error.what();
        if(audioGraphEdit_)audioGraphEdit_->failed=true;
        if(g_)g().requestRedraw();
    }
}
void AppShell::drawProjectAudioLoad(){
    auto &load=*projectAudioLoad_;
    // Loading skips all workspace windows. On the next frame their draw
    // order would otherwise bring the mixer in front of the instrument.
    if (!load.presented && load.addition && channelIndex_<document_.channels.size() &&
        g().isWindowFront(channelSettingsKey()))
        channelSettingsBeforeLoad_=document_.channels[channelIndex_].id;
    load.presented=true;
    const auto &theme=g().theme();
    const float width=g().width(),height=g().height();
    const float cardWidth=std::min(480.f,std::max(160.f,width-32.f));
    const gui::Rect card{(width-cardWidth)*.5f,(height-124.f)*.5f,cardWidth,124.f};
    g().dl().fill({0,0,width,height},theme.desktop);
    g().dl().fill(card,theme.panel);
    g().label({card.x+18,card.y+12,card.w-36,25},L(load.addition ? "Loading added audio..." : "Loading project audio..."),theme.text,theme.titleFont);
    using Stage=ProjectAudioLoad::Stage;
    const auto total=load.sources.size()+2+std::size_t(midiMonitoring())+std::size_t(load.keyboard.valid());
    auto done=load.loaded.size();
    std::string item;
    if(done<load.sources.size()){
        const auto [channel,effect]=load.sources[done];
        item=channel?channel->name:pathToUtf8(pathFromUtf8(effect->asset).stem());
    }else if(load.stage==Stage::Origins){
        ++done;
        item=L("Capturing initial instrument states...");
    }else if(load.stage==Stage::Midi){
        done+=2;
        item=L("Preparing MIDI input...");
    }else if(load.stage==Stage::Keyboard){
        done=total-1;
        item=L("Preparing keyboard preview...");
    }else item=L("Connecting instruments and mixer...");
    g().label({card.x+18,card.y+40,card.w-36,22},item,theme.textDim,theme.fontSize);
    const gui::Rect progress{card.x+18,card.y+71,card.w-36,6};
    g().dl().fill(progress,theme.desktop);
    g().dl().fill({progress.x,progress.y,progress.w*float(done)/float(total),progress.h},theme.accent);
    g().label({card.x+18,card.y+84,card.w-36,22},std::to_string(done)+" / "+std::to_string(total),
              theme.textDim,theme.smallFont,gui::Align::Right);
}
bool AppShell::prepareStoppedMainAudio(double rate,std::uint32_t bridgeFrames){
    if(preparedDocument_ && engine_.playbackTimingMatches(rate,bridgeFrames)){
        if(*preparedDocument_==document_){
            engine_.updateMix(document_); // An undo can match the score after a live fader edit.
            return false;
        }
        auto next=std::make_shared<const Document>(document_);
        if(engine_.refreshStoppedPlayback(*preparedDocument_,*next)){
            preparedDocument_=std::move(next);
            return false;
        }
    }
    // A later tempo or bypass edit can disqualify a stopped take for reuse.
    // Capture only on actual rebuild; the engine checks each receiver's ID,
    // preset and saved bytes so a deliberate replacement or undo wins.
    if(pluginStateUnsaved_ && preparedDocument_)
        engine_.captureUnchangedStates(document_,*preparedDocument_);
    prepareMainAudio(rate,bridgeFrames);
    return true;
}
void AppShell::play(int countInBars,std::span<const ProgramRestartEdits> restartEdits) {
    if(takeRestorePending()){status_="Plugin control queue full or parameter unavailable";return;}
    if(stoppedSong_){playbackCompiler_.cancel();stoppedSong_.reset();}
    if(audioExportActive() || projectAudioLoad_ || beginAddedAudioLoad())return;
    pauseScorePreview();
    if (document_.channels.empty()) {status_ = L("Add an instrument track to play.");return;}
    if (latencyProbe_)
        throw std::runtime_error(L("Finish latency calibration first"));
    if(!recoveringPluginRestart_){
        pluginRestartRecoveries_=0;
        recoveredPluginRestarts_={};
        sourceRestartReadyAt_={};
        sourceRestartRecoveredAt_={};
        insertRestartReadyAt_={};
        insertRestartRecoveredAt_={};
        quiescingInsertRequiresChange_=false;
        quiescingInsertSnapshot_.clear();
    }
    auto playingStatus=[&]{for(std::size_t i=0;i<document_.channels.size();++i)if(engine_.renderInstrument(i)!=engine_.instrument(i))return "Playing. Compatible future-note edits stay live; other changes need preparation.";return "Playing. Future-note edits keep playback running.";};
    if (paused_ && preparedDocument_ && *preparedDocument_==document_ && (device_ || headlessAudio_) && !engine_.finished()) {
        if(device_ && device_->running() && !device_->stop())throw std::runtime_error("Audio stop failed; check device connection.");
        releaseMidiNotes();
        keyboardOff();
        engine_.resumePausedPlayback(device_?device_->playbackServiceFrames():audioSettings_.bufferFrames);
        engine_.setMetronome(metronome_);
        auto meter=meterAt(document_,TempoMap(document_).beatAt(double(engine_.position())/(device_?device_->sampleRate():48000)));
        engine_.beginCountIn(countInBars,meter.numerator,meter.denominator);
        if (device_)
            device_->start();
        playing_ = true;inputRunning_=inputSession_;enginePreviewing_=false;
        paused_ = toolbarPaused_ = false;
        restartResumePoint_.reset();
        status_ = playingStatus();
        return;
    }
    const bool resetByStop = !recorder_ && !midiTake_;
    // Space has already reset the transport on Stop. Keep that graph and seek
    // it directly unless a take, preview, or pending edit still needs settling.
    const bool idleMain=preparedDocument_ && engine_.position()==0 &&
        !playing_ && !paused_ && !enginePreviewing_ && !rollPreview_ &&
        !recorder_ && !midiTake_ && !pluginTake_ && !inputSession_ &&
        !pendingProgramSelection_ && !playbackCompileTicket_ && !playbackReady_ &&
        !pendingSourceReplay_ && !timedPlayback_ && !engine_.playbackUpdatePending() &&
        !engine_.effectReplacementPending() && !engine_.programOriginRestartPending() &&
        (!device_ || !device_->running());
    const bool alreadyStopped=idleMain && !midiMonitoring() && !assetPreview_ && !auditioning_ && (!auditionDevice_ || !auditionDevice_->running());
    if(!alreadyStopped){
        // Stop the keyboard preview without discarding an unused playback
        // receiver. If MIDI controls changed, Stop falls back to a full reset.
        const bool keepPreparedMidi=idleMain && midiMonitoring() && midiAudioEngine_!=&engine_ &&
            engine_.pluginInputPrimed(channelIndex_);
        stop(nullptr,StopReason::PlaybackTransition,nullptr,keepPreparedMidi);
        if(takeRestorePending())return;
    }
    if (!device_ && !headlessAudio_) {
        status_ = "No audio device. WAV export is available.";
        return;
    }
    const double rate=device_?device_->sampleRate():48000;
    const TempoMap tempo(document_);
    const double seconds=tempo.secondsAt(seekBeat_);
    if (restartResumePoint_ && (restartResumePoint_->rate!=rate ||
        restartResumePoint_->beat!=seekBeat_ || restartResumePoint_->secondsAtBeat!=seconds))
        restartResumePoint_.reset();
    const auto frame=restartResumePoint_?restartResumePoint_->frame:std::uint64_t(seconds*rate);
    const auto &source=document_.channels[channelIndex_];
    const bool plugin=isPluginKind(source.kind);
    // A disconnected plugin can keep previous MIDI controls on a private receiver.
    const bool controlHistory=plugin && !midiMonitoring() && hasPluginInputHistory(source);
    engine_.setDirectVst3ShadowCover(coverDirectVst3OpeningRestarts_ &&
        !isolatePlugins_ && !protectDirectVst3Playback_ && !countInBars && !inputSession_ &&
        !midiMonitoring() && !controlHistory && restartEdits.empty(),/*extend=*/true);
    engine_.setLoop(loop_);
    const bool freshGraph=prepareStoppedMainAudio(rate,device_?device_->pluginBridgeFrames():512);
    // Stop has already silenced the retained receivers. Leave the ordinary
    // seek reset in place for a freshly prepared graph and its private pools.
    const auto seekState = !freshGraph && resetByStop ? AudioEngine::SeekState::AlreadyReset : AudioEngine::SeekState::Reset;
    engine_.seek(frame,device_?device_->playbackServiceFrames():audioSettings_.bufferFrames,seekState);
    engine_.restoreProgramRestartEdits(restartEdits);
    if(midiMonitoring() || !plugin || controlHistory)primeMidiControls(engine_,channelIndex_);
    engine_.setMetronome(metronome_);
    auto meter=meterAt(document_,tempo.beatAt(double(engine_.position())/rate));
    engine_.beginCountIn(countInBars,meter.numerator,meter.denominator);
    if (device_){
        refreshMidiAudio(true);
        if(countInBars || inputSession_ || midiMonitoring() || recordingOwnsTimeline())device_->start();
        else device_->startTransport();
    }
    playing_ = true;inputRunning_=inputSession_;pluginFailure_=false;
    restartResumePoint_.reset();
    status_ = playingStatus();
}
void AppShell::ensurePluginPreview(InitialGraphPlugin initial,bool startDevice) {
    if (latencyProbe_)
        throw std::runtime_error(L("Finish latency calibration first"));
    if (playing_ || enginePreviewing_)
        return;
    // A pending take restore still needs the stopped receiver. Callers
    // must not use that receiver as a newly prepared preview either.
    if (takeRestorePending())
        throw std::runtime_error("Plugin control queue full or parameter unavailable");
    stop();
    const auto rate = device_ ? device_->sampleRate() : 48000.;
    const auto bridge = device_ ? device_->pluginBridgeFrames() : 512u;
    if (initial.source) prepareMainAudio(rate, bridge, std::move(initial));
    else prepareStoppedMainAudio(rate, bridge);
    if (!device_ && !headlessAudio_) return;
    engine_.setAuditionOnly(true);
    if(channelIndex_<document_.channels.size()){
        const auto &source=document_.channels[channelIndex_];
        const bool plugin=isPluginKind(source.kind);
        if(!plugin || midiMonitoring() || hasPluginInputHistory(source))
            primeMidiControls(engine_,channelIndex_);
    }
    // A rack selection can open the editor in the same frame, after midiTick.
    refreshAutomaticInputPreload();
    enginePreviewing_ = true;inputRunning_=inputSession_;
    if (device_ && startDevice)
        device_->start();
}
void AppShell::requestProjectAction(ProjectAction action, const std::filesystem::path &path) {
    if(audioGraphEdit_){
        if(action==ProjectAction::Close)audioGraphEdit_->closeRequested=true;
        return;
    }
    if (pendingProjectAction_ != ProjectAction::None) return;
    if (recordingOwnsTimeline() || exportFuture_.valid()) {
        status_ = "Finish recording or export before replacing or closing the project.";
        return;
    }
    applyQueuedRecordingLoopRange();
    if (engine_.takePluginStateDirty()) pluginStateUnsaved_ = true;
    if (auditionEngine_.takePluginStateDirty() && (auditionStateEditable() || patternSourceMask_ || !patternPluginEditors_.empty())) pluginStateUnsaved_ = true;
    refreshSaveState();
    pendingProjectAction_ = action;pendingProjectPath_ = path;
    if (hasUnsavedChanges()) pendingProjectPopup_ = true;
    else completeProjectAction();
}
void AppShell::completeProjectAction() {
    const auto action = pendingProjectAction_;
    std::optional<Document> opened;
    if (action == ProjectAction::Open) {
        try {
            opened.emplace(loadProject(pendingProjectPath_));
            normalizeBundledAssets(*opened,base_,true);
        } catch (const std::exception &e) {
            status_ = std::string(L("Cannot open project:")) + " " + e.what();
            resolveProjectAction(SaveChoice::Cancel);
            return;
        }
    }
    if(action!=ProjectAction::None){spectralMaskPreviewPending_=false;spectralMaskOpen_=false;spectralMaskWork_.reset();spectralMaskId_.clear();spectralMaskDragging_=spectralMaskSelecting_=false;spectralMaskGesture_.reset();}
    if (action == ProjectAction::None) return;
    cancelPluginImports();
    cancelAutoPitch();
    if (action == ProjectAction::Close) {closeApproved_ = true;}
    else {
        // Prepare replacement first: a failed read must leave the current project intact.
        auto next = action == ProjectAction::Import ? std::move(*pendingImportedProject_) : opened ? std::move(*opened) :
                    action == ProjectAction::Demo ? demoDocument() : Document{};
        stop();
        engine_.releasePrepared();
        auditionEngine_.releasePrepared();
        pendingPatternSync_={};
        openingPluginEditors_.clear();
        invalidateWaveforms();
        if(compCancel_)compCancel_->store(true);
        if(compWaveCancel_)compWaveCancel_->store(true);
        compReady_.reset();compWave_.reset();compError_.clear();
        compDragging_=false;compDragTake_.clear();compSelected_.clear();
        midiInputHistory_.clear();if(!++midiInputProject_)midiInputProject_=1;document_ = std::move(next);pluginFailure_=false;
        if(action==ProjectAction::New)resetTimeGrid();
        guide_.practiceProject=action==ProjectAction::New && guide_.open ? midiInputProject_ : 0;
        if (g_) g().closeAllPopups();
        channelRenameDraft_.reset();
        rackPatternNameDraft_.reset();
        rackFilter_.reset();
        rackGroupDraft_.reset();
        midiImportDraft_.reset();
        automationClipDraft_.reset();
        automationValueDraft_.reset();
        lastEffectTweak_.reset();
        playlistAutomationSelection_.reset();
        arrangementColorDraft_.reset();arrangementRenameDraft_.reset();arrangementDeleteRow_.reset();
        batchDeleteDraft_.reset();
        rackPatternId_.clear();
        pendingPluginEditorId_.clear();
        setPreparedRollPlugins();
        presetNames_.clear();
        pluginEditorIssueChannel_.clear();
        pluginEditorIssue_.clear();
        rollPlacement_.reset();
        markerDraft_.reset();rulerMarkerMenuTarget_.reset();cancelMarkerDrag();
        midiEventDraft_.reset();midiEventSelected_.clear();midiEventError_.clear();midiEventPage_=0;
        restartResumePoint_.reset();
        engine_.takePluginStateDirty();auditionEngine_.takePluginStateDirty();
        pluginStateUnsaved_ = false;
        if (action == ProjectAction::Open) {
            savedDocument_ = std::make_shared<const Document>(document_);documentUnsaved_ = false;
            projectPath_ = pathToUtf8(pendingProjectPath_);
        } else {
            savedDocument_.reset();documentUnsaved_ = true;
            projectPath_ = pathToUtf8(storageDirectory(StorageLocation::Projects) / "Untitled.cwv");
        }
        nextRecordingLoopRange_.reset();nextRecordingLoopEditor_.reset();rangeDragging_=false;playlistRangeButton_=-1;
        history_.reset(savedDocument_);history_.setActionLimit(std::size_t(editHistoryLimit_));
        linkAnalysis_={};
        invalidateAdaptive();
        linkReference_.clear();
        browserScroll_[std::size_t(BrowserTab::History)]=0;mixBefore_.reset();pointerEditBefore_.reset();mixEdited_ = false;editCommitted_ = true;
        if(auditionGraph_ && auditionGraph_->range)auditionEngine_.releasePrepared();
        preparedDocument_.reset();auditionGraph_.reset();clipSelection_.clear();rackPatternDeleteId_.clear();automationPoint_.clear();automationLaneId_.clear();tempoPoint_.clear();automationAll_=tempoAll_=false;
        automationGraphView_ = {};
        floatingTempoGraphView_ = {};
        automationPanWidget_ = 0;
        playlistClipSelection_.clear();playlistSelectionBase_.clear();playlistSelecting_=false;playlistSliceStart_.reset();playlistEraseSweep_.reset();
        playlistPatternSelection_.clear();playlistAudioSelection_.clear();playlistAutomationAssetSelection_.clear();
        playlistAudioSourceId_.clear();playlistPickerDrag_.reset();playlistTrackSelection_.clear();
        channelSettingsWindows_.clear();rackChannelSelection_.clear();
        playlistClipboard_={};
        channelIndex_ = patternIndex_ = 0;noteSelection_.clear();selected_.clear();seekBeat_ = 0;
        playbackAnchor_.reset();
        patternPlaybackCursor_.reset();
        rollTimeRange_.reset();rollRangeButton_=-1;rollQuantizing_=false;
        rollViewDrag_.reset();playlistViewDrag_.reset();rollKeyLabelDraft_.reset();rollKeyLabelFeedback_.reset();
        if (action == ProjectAction::New) showPlaylist();
        const bool example = action==ProjectAction::Open && pendingProjectPath_.parent_path()==base_/"example";
        const bool fifths = example && pendingProjectPath_.filename()==examples::links &&
                            !document_.patterns.empty() && document_.patterns.front().id==examples::chainId;
        const bool samples = example && pendingProjectPath_.filename()==examples::audio;
        const bool arrangement = example && (pendingProjectPath_.filename()==examples::testament ||
                                             pendingProjectPath_.filename()==examples::overclocked);
        if(fifthsPresentation_){
            rollSlideMode_=fifthsPresentation_->previousSlide;
            rollPitchLinkMode_=fifthsPresentation_->previousLink;
            if(fifthsPresentation_->previousSnap)linkSnap_=std::move(*fifthsPresentation_->previousSnap);
            fifthsPresentation_.reset();
        }
        if(fifths){
            // A saved Adaptive JI configuration hides the chain's manual
            // handles. Isolate the practice settings from the user's presets.
            fifthsPresentation_=FifthsPresentation{rollSlideMode_,rollPitchLinkMode_,{}};
            if(guide_.open || linkSnap_.settings.adaptiveMode)
                fifthsPresentation_->previousSnap=std::exchange(linkSnap_,buildLinkSnap({}));
            rollSlideMode_=false;
            rollPitchLinkMode_=true;
            showPianoRoll();
        }
        if(samples || fifths || arrangement) {
            // Start the example in SONG and show its arrangement from bar one.
            setPatternTransport(false);
            playlistFirstBeat_=trackOffset_=0;
            playlistPanSpeed_={};
            const float beats=std::max(1.f,float(document_.loopEnd.value()));
            playlistBeatWidth_=playlistDropRect_.w>0?
                std::clamp(playlistDropRect_.w/(beats+1),playlistMinBeatWidth,playlistMaxBeatWidth):
                (arrangement?playlistMinBeatWidth:36.f);
            if(arrangement && playlistDropRect_.h>0)
                playlistRowHeight_=std::clamp(playlistDropRect_.h/float(std::max(std::size_t{1},document_.channels.size())),18.f,46.f);
            playlistPickerTab_=samples?PlaylistPickerTab::Audio:PlaylistPickerTab::Patterns;
            if(samples || arrangement)showPlaylist();
        }
        // A saved range belongs to this project. Do not inherit a previous
        // transport's loop switch or leave a highlighted range inactive.
        loop_ = document_.loopRange;
        engine_.setLoop(loop_);
        if (action == ProjectAction::Import) showPianoRoll();
        fitRollOnOpen_=(action==ProjectAction::Import || fifths)?document_.patterns.front().id:std::string{};
        sfPath_ = pathToUtf8(sf2Path());
        refreshResources(true);
        beginProjectAudioLoad();
        if(autoPluginPitch_)for(const auto &c:document_.channels)
            if(isPluginKind(c.kind) && c.autoPluginPitch)trackPluginPitch(c.id,&c.pluginState);
        extensionEvent(action == ProjectAction::Open ? "project.opened" : "project.new");
        if (action == ProjectAction::Import) extensionEvent("project.imported");
    }
    pendingImportedProject_.reset();
    pendingProjectAction_ = ProjectAction::None;pendingProjectPath_.clear();pendingProjectPopup_ = false;
}
void AppShell::resolveProjectAction(SaveChoice choice, const std::filesystem::path &target) {
    if (pendingProjectAction_ == ProjectAction::None) return;
    if (choice == SaveChoice::Cancel) {
        pendingImportedProject_.reset();
        pendingProjectAction_ = ProjectAction::None;pendingProjectPath_.clear();pendingProjectPopup_ = false;return;
    }
    if (choice == SaveChoice::Save) {
        if (target.empty()) {
            // Cancelling Save As keeps the pending action unapproved.
            requestFile(FileDialogKind::ProjectSave, [this](const std::filesystem::path &path) {
                try {saveTo(path);if(!hasUnsavedChanges())completeProjectAction();} catch (const std::exception &e) {status_ = e.what();}
            });
            return;
        }
        saveTo(target);
        if(hasUnsavedChanges())return;
    }
    completeProjectAction();
}
bool AppShell::takeProjectPluginDirty() {
    const bool mainDirty=engine_.takePluginStateDirty();
    const bool auditionDirty=auditionEngine_.takePluginStateDirty() &&
        (auditionStateEditable() || patternSourceMask_ || !patternPluginEditors_.empty());
    return mainDirty || auditionDirty;
}
void AppShell::saveTo(const std::filesystem::path &path,bool fixedCopy) {
    if(fixedCopy && !projectPath_.empty()) {
        const auto current=pathFromUtf8(projectPath_);
        std::error_code ec;
        if(path.lexically_normal()==current.lexically_normal() || std::filesystem::equivalent(path,current,ec))
            throw std::invalid_argument(L("Choose another file for the fixed-interval copy."));
    }
    const auto take=(pluginTake_ || pluginLoopPreview_)?pause():TakeResult::None;
    if(take==TakeResult::Failed || pluginTake_ || pluginLoopPreview_){
        const auto reason=take==TakeResult::Failed?status_.c_str():"Stop recording before saving plugin state";
        throw std::runtime_error(std::string(L("Project not saved."))+" "+L(reason));
    }
    const std::string takeWarning=take==TakeResult::Detached?L(status_.c_str()):"";
    applyQueuedRecordingLoopRange();
    if(takeProjectPluginDirty())pluginStateUnsaved_=true;
    capturePluginStates(true);
    if(fixedCopy) {
        saveProject(fixedIntervalCopy(document_),path,base_);
        status_=L(std::ranges::any_of(document_.patterns,hasFjs)?
            "Saved a fixed copy without FJS or mappings. The open project is unchanged.":
            "Saved a copy with fixed intervals. The open project keeps its mappings.");
        return;
    }
    auto snapshot = std::make_shared<const Document>(document_);
    saveProject(*snapshot, path, base_);
    savedDocument_ = std::move(snapshot);
    projectPath_ = pathToUtf8(path);
    documentUnsaved_ = false;
    // The save acknowledged each receiver at its own snapshot. Keep newer
    // edits, including edits made while another plug-in or the file was busy.
    pluginStateUnsaved_=takeProjectPluginDirty();
    status_=pluginStateUnsaved_?L("Project saved. New plugin edits still need saving."):L("Project saved.");
    if(!takeWarning.empty())status_=takeWarning+" "+status_;
    extensionEvent("project.saved");
}
void AppShell::checkPluginCapture() {
    if(!pollPanelCommits())throw std::runtime_error("Plugin control queue full or parameter unavailable");
    if(quiescingPluginRestart_ || deferredPluginRestarts_ || engine_.effectReplacementPending() || engine_.effectControlEditPending() ||
       engine_.programOriginRestartPending() || liveSourceRestartPending_)
        throw std::runtime_error("Plugin ports or latency are being rebuilt. Retry saving after the restart.");
    if(latencyProbe_)throw std::runtime_error("Finish latency calibration first");
    if(recorder_)throw std::runtime_error("Stop recording before saving plugin state");
}
void AppShell::stopForAudioExport([[maybe_unused]] ExportCapture *capture) {
    checkPluginCapture();
    cancelRunningPitchTest();
    const bool pattern=rollPreview_.has_value();
    // The normal stop returns borrowed PAT instruments and joins both callbacks.
    // Do not restart monitoring, editor audio or the transport behind the modal.
    stop(nullptr,StopReason::ProjectSnapshot);
    if(!pattern && playbackAnchor_){
        seekBeat_=*playbackAnchor_;
        restartResumePoint_.reset();
    }
    // Native editor windows receive input outside the CWV modal. Close their
    // views only, leaving the live instruments, inserts and sample banks ready.
    pendingPluginEditorId_.clear();
    const auto hide=[&](IInstrument *plugin){
        if(!plugin)return;
        if(hideStoppedRemoteEditor(*plugin))return;
#ifdef _WIN64
        if(capture)if(auto *owner=dynamic_cast<DirectPluginOwner *>(plugin)){
            // Preallocate a slot so a failed allocation never orphans a job.
            auto &job=capture->closing.emplace_back();
            job=owner->hideForTransition(*plugin);
            return;
        }
#endif
        plugin->hideEditor();
    };
    for(std::size_t i=0;i<document_.channels.size();++i)
        if(isPluginKind(document_.channels[i].kind))hide(engine_.instrument(i));
    for(std::size_t bus=0;bus<document_.mixer.size();++bus)
        for(std::size_t slot=0;slot<document_.mixer[bus].effects.size();++slot)
            hide(engine_.effect(bus,slot));
    openingPluginEditors_.clear();
}
Document AppShell::audioExportSnapshot() {
    const bool editableAudition=auditionStateEditable();
    stopForAudioExport();
    return stoppedAudioSnapshot(editableAudition);
}
// Both playback callbacks must be stopped and any borrowed PAT sources returned.
Document AppShell::stoppedAudioSnapshot(bool editableAudition) {
    auto snapshot=document_;
    captureStoppedAudioSnapshot(snapshot,editableAudition,nullptr);
    return snapshot;
}
void AppShell::captureStoppedAudioSnapshot(Document &snapshot,bool editableAudition,StoppedGraphCapture *staged) {
    engine_.captureExportStates(snapshot,staged);
    if(editableAudition){
        // Audition inserts are disposable copies. Only a keyboard instrument
        // may contribute edits, never replace the project mixer's live state.
        Document keyboard;
        keyboard.channels=std::move(snapshot.channels);
        auditionEngine_.captureExportStates(keyboard,staged);
        snapshot.channels=std::move(keyboard.channels);
    }
}
void AppShell::startProjectAudioExport(std::function<std::string(Document)> render,std::string_view patternId) {
    auto capture=std::make_unique<ExportCapture>();
    capture->editableAudition=auditionStateEditable();
    stopForAudioExport(capture.get());
    capture->snapshot=document_;
    // PAT does not play arrangement automation. Decide this before taking
    // the stopped mixer snapshot, while its SONG plan may still be active.
    if(!patternId.empty())isolatePatternPlaybackSettings(capture->snapshot,patternId,true);
    // Keep one export future (and its input lock) across capture and render.
    // Only a finished private document crosses to the rendering thread.
    exportFuture_=std::async(std::launch::async,
        [input=capture->ready.get_future(),render=std::move(render)]() mutable {
            try {
                auto snapshot=input.get();
                if(!snapshot)return std::string("Export cancelled");
                return render(std::move(*snapshot));
            } catch(const std::exception &error) {
                return std::string(error.what());
            }
        });
    exportCapture_=std::move(capture);
}
void AppShell::pollExportCapture() {
    auto &capture=*exportCapture_;
#ifdef _WIN64
    // Drain on cancellation too. A late hide must not close a reopened view.
    if(!capture.editorsClosed())return;
#endif
    if(!capture.error && !exportCancel_.load()){
        try {
            if(!capture.started){
                capture.started=true;
                engine_.beginStoppedGraphCapture(capture.snapshot,capture.states);
                if(capture.editableAudition){
                    Document keyboard;
                    keyboard.channels=std::move(capture.snapshot.channels);
                    auditionEngine_.beginStoppedGraphCapture(keyboard,capture.states);
                    capture.snapshot.channels=std::move(keyboard.channels);
                }
                // Give the modal a frame between queuing worker requests and
                // starting any direct calls that require this thread.
                if(capture.states.size())return;
            }
            if(!capture.states.poll())return;
            captureStoppedAudioSnapshot(capture.snapshot,capture.editableAudition,&capture.states);
        } catch(...) {
            capture.error=std::current_exception();
        }
    }
    if(capture.error || exportCancel_.load()){
        if(!capture.states.drain())return;
        if(exportCancel_.load())capture.ready.set_value(std::nullopt);
        else capture.ready.set_exception(capture.error);
    }else capture.ready.set_value(std::move(capture.snapshot));
    exportCapture_.reset();
}
void AppShell::captureStoppedPluginStates(StoppedGraphCapture *staged,bool *capturedDirty) {
    engine_.captureStates(document_,false,nullptr,true,nullptr,staged,capturedDirty);
    if(auditionStateEditable())auditionEngine_.captureStates(document_,false,nullptr,true,nullptr,staged,capturedDirty);
    if(preparedDocument_ && !playbackCompileTicket_ && !engine_.playbackUpdatePending()){
        auto baseline=std::make_shared<Document>(*preparedDocument_);
        for(std::size_t i=0;i<document_.channels.size();++i)if(engine_.sourceMatches(i,document_.channels[i]))
            for(auto &channel:baseline->channels)if(channel.id==document_.channels[i].id)channel.pluginState=document_.channels[i].pluginState;
        // captureStates updates the engine's insert descriptor too. A
        // stale copy here causes the next Space to reload a healthy chain.
        // A pending routing edit or a different PAT snapshot stays dirty.
        for(std::size_t bus=0;bus<std::min(baseline->mixer.size(),document_.mixer.size());++bus){
            auto &old=baseline->mixer[bus].effects;
            const auto &now=document_.mixer[bus].effects;
            for(std::size_t slot=0;slot<std::min(now.size(),old.size());++slot)
                if(engine_.effect(bus,slot) && engine_.effectMatches(bus,slot,old[slot]) &&
                   engine_.effectMatches(bus,slot,now[slot],true) && old[slot].enabled==now[slot].enabled &&
                   old[slot].inputRoutes==now[slot].inputRoutes)
                    old[slot].state=now[slot].state;
        }
        preparedDocument_=std::move(baseline); // Saving live parameters alone must not recreate their instance on the next note edit.
    }
    if(capturedDirty)return; // Keep all later notifications until saveTo commits.
    if (engine_.takePluginStateDirty()) pluginStateUnsaved_ = true;
    if (auditionEngine_.takePluginStateDirty() && auditionStateEditable()) pluginStateUnsaved_ = true;
}
void AppShell::capturePluginStates(bool saving) {
    checkPluginCapture();
    if(device_ && device_->running() && (playing_ || enginePreviewing_))
        closeLegacyEditorsBeforeAudioStops(engine_,document_);
    if(auditionDevice_ && auditionDevice_->running() && auditionGraph_ && rollPreview_)
        closeLegacyEditorsBeforeAudioStops(auditionEngine_,*auditionGraph_->score);
    if(device_ && !device_->stop()){
        device_.reset();inputSession_=inputRunning_=playing_=enginePreviewing_=false;
        throw std::runtime_error("Audio stop failed; check device connection.");
    }
    if(auditionDevice_ && !auditionDevice_->stop()){
        auditionDevice_.reset();auditioning_=false;
        returnPatternSources();
        throw std::runtime_error("Audio stop failed; check device connection.");
    }
    // A save during PAT still belongs to the project. Temporarily put the
    // edited sources back, then restore the running layout even on failure.
    std::uint32_t shared=0;
    try {
        adoptPatternPluginEditors(true);
        shared=patternSourceMask_;
        engine_.exchangeStoppedSources(auditionEngine_,shared);
        if(auditionStateEditable() && auditionEngine_.observePluginRestartRequests())
            throw std::runtime_error("Plugin ports or latency are being rebuilt. Retry saving after the restart.");
        auto *capturedDirty=saving?&pluginStateUnsaved_:nullptr;
        capturePatternPluginEditors(capturedDirty);
        captureStoppedPluginStates(nullptr,capturedDirty);
    } catch (...) {
        engine_.exchangeStoppedSources(auditionEngine_,shared);
        if(saving && takeProjectPluginDirty())pluginStateUnsaved_=true;
        if ((playing_ || enginePreviewing_) && device_)
            device_->start();
        if (auditioning_ && auditionDevice_)
            auditionDevice_->start();
        throw;
    }
    engine_.exchangeStoppedSources(auditionEngine_,shared);
    if ((playing_ || enginePreviewing_) && device_)
        device_->start();
    if (auditioning_ && auditionDevice_)
        auditionDevice_->start();
}
void AppShell::addPluginFromPath(const std::filesystem::path &path) {
    if (path.empty()) return;
    queuePluginImport({path, PluginDestination::Instrument, {}});
}
void AppShell::addPlugin() {
    requestFile(FileDialogKind::PluginFile, [this](const std::filesystem::path &path) {
        try {
            addPluginFromPath(path);
        } catch (const std::exception &e) {
            status_ = e.what();
        }
    });
}
bool AppShell::openPluginEditor(IInstrument *plugin,bool legacyVst2) {
    if(!plugin)return false;
    if(!isolatePlugins_ && !legacyVst2)return plugin->showEditor();
    const auto resume=[&]{if(device_ && (playing_ || enginePreviewing_))device_->start();if(auditionDevice_ && auditioning_)auditionDevice_->start();};
    try{
        if(device_ && !device_->stop())throw std::runtime_error("Audio stop failed; check device connection.");
        if(auditionDevice_ && !auditionDevice_->stop())throw std::runtime_error("Audio stop failed; check device connection.");
        const bool opened=plugin->showEditor();resume();return opened;
    }catch(...){resume();throw;}
}
double AppShell::playbackCursorLimit() const {
    double end = 8;
    for (const auto &clip : document_.clips)
        end = std::max(end, clip.start.value() + clip.length.value());
    return end;
}
void AppShell::setPlaybackCursor(double beat) {
    if(recordingOwnsTimeline()){status_="Finish the take before seeking.";return;}
    restartResumePoint_.reset();
    const bool monitor=inputSession_ && inputRunning_ && !recorder_;
    bool resume = playing_;
    stop();
    seekBeat_ = std::clamp(beat, 0., playbackCursorLimit());
    playbackAnchor_ = seekBeat_;
    if (resume)
        play();
    else if(monitor)startInputSession(nullptr,false);
    else resumeVisiblePluginEditor();
}
void AppShell::setMetronomeEnabled(bool enabled) {
    metronome_ = enabled;
    engine_.setMetronome(enabled);
    auditionEngine_.setMetronome(enabled && rollPreview_ && rollPreview_->wholePattern);
}
void AppShell::clearLoopRangeActivation(){
    if(!loopRangeActivation_)return;
    engine_.cancelLoopActivation(loopRangeActivation_->token);
    loopRangeActivation_.reset();
    loop_=engine_.loopEnabled();
}
void AppShell::toggleLoop(){
    const bool enable=!(loop_ || loopRangeActivation_);
    clearLoopRangeActivation();
    if(enable && playing_ && preparedDocument_ && engine_.hasPreparedProgramSources() &&
       !midiTake_ && !recorder_ && !pluginTake_){
        auto rangeOnly=*preparedDocument_;
        rangeOnly.loopRange=document_.loopRange;
        rangeOnly.loopStart=document_.loopStart;
        rangeOnly.loopEnd=document_.loopEnd;
        if(rangeOnly==document_){
            loopRangeActivation_=LoopRangeActivation{engine_.loopModeToken(),document_.loopRange,document_.loopStart,document_.loopEnd};
            updatePlaybackAfterEdit(*preparedDocument_);
            return;
        }
    }
    loop_=enable;
    engine_.setLoop(enable);
}
bool AppShell::keepStoppedAudioAfterEdit(const Document &before) const{
    return !playing_ && !paused_ && !rollPreview_ && !playlistLoopPreview_ && !latencyProbe_ &&
        !recordingOwnsTimeline() && (!auditioning_ || !auditionChannel_.empty()) &&
        (AudioEngine::sameStoppedPlaybackGraph(before,document_) ||
         (!auditioning_ && !enginePreviewing_ && !midiMonitoring() && !inputSession_ &&
          AudioEngine::canRefreshStoppedPlayback(before,document_)));
}
void AppShell::updatePlaybackAfterEdit(const Document &before,bool retry) {
    if(!recordingOwnsTimeline()){
        if(rollPreview_ && auditionGraph_ && !patternLoopEdit_ &&
           trySoundFontTone(auditionEngine_,auditionGraph_->score,before,document_,true))return;
        if(playing_ && preparedDocument_ && !playbackCompileTicket_ && !playbackReady_ &&
           !playbackRecompilePending_ && !pendingSourceReplay_ && !timedPlayback_ &&
           !playlistLoopPreview_ && !pluginLoopPreview_ && !pendingMidiLoopPublication_ &&
           trySoundFontTone(engine_,preparedDocument_,*preparedDocument_,document_,false))return;
    }
    // Gain, pan, mute and solo are read directly by the running mixer.
    // Publishing a new note schedule for them can discard a pending edit
    // or spend hundreds of milliseconds rebuilding the same pitch events.
    if(!retry && playing_ && !recordingOwnsTimeline() && preparedDocument_ &&
       !playbackCompileTicket_ && !playbackReady_ && !playbackRecompilePending_ &&
       !pendingSourceReplay_ && !timedPlayback_ && !playlistLoopPreview_ && !pluginLoopPreview_ &&
       !pendingMidiLoopPublication_ && !engine_.playbackUpdatePending() &&
       !engine_.effectReplacementPending() && !engine_.programOriginRestartPending() &&
       onlyMixLevelsChanged(*preparedDocument_,document_)){
        engine_.updateMix(document_);
        preparedDocument_=std::make_shared<const Document>(document_);
        return;
    }
    // A held control can already have delivered its final value before mouse-up.
    if(!retry && playing_ && lastParameterPreview_!=std::chrono::steady_clock::time_point{} &&
       preparedDocument_ && !playbackCompileTicket_ && !playbackReady_ && !playbackRecompilePending_ &&
       !pendingSourceReplay_ && !timedPlayback_ && !engine_.playbackUpdatePending() &&
       *preparedDocument_==document_)return;
    if(!retry && (before.arrangementSoloRows!=document_.arrangementSoloRows ||
                  before.arrangementTracks!=document_.arrangementTracks)){
        auto rows=before;
        rows.arrangementSoloRows=document_.arrangementSoloRows;
        rows.arrangementTracks=document_.arrangementTracks;
        if(rows==document_){
            if(rollPreview_)return; // Playlist track switches never change PAT.
            if(playing_ && preparedDocument_ && !recordingOwnsTimeline() &&
               AudioEngine::canMixArrangementRows(document_)){
                engine_.updateMix(document_);
                if(*preparedDocument_==before && !playbackCompileTicket_ && !playbackReady_ &&
                   !engine_.playbackUpdatePending() && !pendingSourceReplay_ && !playlistLoopPreview_ &&
                   !timedPlayback_ && !pluginLoopPreview_ && !pendingMidiLoopPublication_){
                    preparedDocument_=std::make_shared<const Document>(document_);
                    return;
                }
            }
        }
    }
    if(!retry && onlyArrangementAppearanceChanged(before, document_)) {
        if(preparedDocument_ && !playbackCompileTicket_ && !playbackReady_ && !playbackRecompilePending_ &&
           !timedPlayback_ && !pendingSourceReplay_ && !pendingMidiLoopPublication_ && !engine_.playbackUpdatePending() &&
           !pluginLoopPreview_ && !playlistLoopPreview_ && *preparedDocument_ == before)
            preparedDocument_ = std::make_shared<const Document>(document_);
        return;
    }
    if(rollPreview_ && !recordingOwnsTimeline() && before.bpm!=document_.bpm &&
       onlyTempoMapChanged(before,document_)) {
        // PAT owns a separate, projected clock. SONG uses the live compiler.
        liveBaseTempoDeadline_=std::chrono::steady_clock::now()+std::chrono::milliseconds(90);
        return;
    }
    if(rollPreview_ && rollPreview_->wholePattern && before.automation!=document_.automation){
        // Arrangement lanes are not part of PAT. Rack pedals still run in PAT.
        auto edited=before;
        edited.automation=document_.automation;
        edited.automationClipOrder=document_.automationClipOrder;
        const auto pedal=[](const AutomationLane &lane){return bool(pedalAutomationTarget(lane.parameter));};
        if(edited==document_ && std::ranges::equal(before.automation|std::views::filter(pedal),
                                                  document_.automation|std::views::filter(pedal)))return;
    }
    if(rollPreview_ && auditionGraph_ && auditionEngine_.loopEnabled() &&
       !recordingOwnsTimeline() && before.patterns.size()==document_.patterns.size()){
        const auto old=std::ranges::find(before.patterns,rollPreview_->patternId,&Pattern::id);
        const auto next=std::ranges::find(document_.patterns,rollPreview_->patternId,&Pattern::id);
        if(old!=before.patterns.end() && next!=document_.patterns.end()){
            auto scoreOnly=before;
            scoreOnly.clips=document_.clips;
            scoreOnly.patterns[std::size_t(old-before.patterns.begin())].notes=next->notes;
            if(scoreOnly==document_ &&
               (!rollPreview_->wholePattern || patternPlaybackLength(document_,*next)<=rollPreview_->end)){
                auto preview=std::make_shared<Document>(*auditionGraph_->score);
                preview->patterns.front().notes=next->notes;
                if(!patternLoopEdit_)
                    patternLoopEdit_=std::make_unique<LoopPlaybackPreview>(auditionEngine_,auditionGraph_->score,LoopPlaybackPreview::Kind::LiveEdit);
                patternLoopEdit_->request(std::move(preview),true);
                return;
            }
        }
    }
    if(rollPreview_)stop();
    if(loopRangeActivation_ && !loopRangeActivation_->targets(document_))clearLoopRangeActivation();
    if(pluginLoopPreview_){if(playing_ || paused_)seekBeat_=playbackBeat();stop();return;}
    if(playing_ && loop_ && preparedDocument_ && !pluginTake_ && !recorder_ && !midiTake_ &&
        !timedPlayback_ && (playlistLoopPreview_ || (!playbackCompileTicket_ && !playbackReady_ && !engine_.playbackUpdatePending()))){
        auto shape=*preparedDocument_;
        shape.clips=document_.clips;
        if(before.clips!=document_.clips)shape.patterns=document_.patterns;
        if(shape==document_ && (playlistLoopPreview_ || preparedDocument_->clips!=document_.clips)){
            if(!playlistLoopPreview_)playlistLoopPreview_=std::make_unique<LoopPlaybackPreview>(engine_,preparedDocument_,LoopPlaybackPreview::Kind::LiveEdit);
            playlistLoopPreview_->request(std::make_shared<const Document>(document_),true);
            return;
        }
    }
    if(playlistLoopPreview_){seekBeat_=playbackBeat();stop();return;}
    if(before.spectralMasks!=document_.spectralMasks){auto musical=before;musical.spectralMasks=document_.spectralMasks;if(musical==document_)return;}
    settleTimedPlayback(false);
    if(!retry){
        timedPlaybackRetries_=0;sourceReplayRetries_=0;
        if(pendingSourceReplay_ && pendingSourceReplay_->loopPublication){
            const auto &pending=*pendingSourceReplay_;
            auto &receipt=*pending.loopPublication;
            const bool changedTarget=*pending.after!=document_;
            if(changedTarget && playing_ && pending.loopSourceEdit && preparedDocument_ &&
               pending.generation==engine_.playbackGeneration() && *pending.before==*preparedDocument_ &&
               *pending.before==document_)
                receipt.cancelKeepingOutgoingPlayback();
            else if(changedTarget || receipt.keepsOutgoingPlayback())receipt.cancel();
        }
    }
    bool spatialReady=true;
    if(playing_)for(std::size_t i=0;i<document_.mixer.size();++i)if((document_.mixer[i].reverbEnabled && !engine_.hasPreparedReverb(i)) || (document_.mixer[i].limiterEnabled && !engine_.hasPreparedLimiter(i))){spatialReady=false;break;}
    if(playing_ && spatialReady && preparedDocument_){
        if(preparedDocument_->mixer.size()!=document_.mixer.size())spatialReady=false;
        else for(std::size_t bus=0;bus<document_.mixer.size() && spatialReady;++bus){
            const auto &prepared=preparedDocument_->mixer[bus];
            const auto &current=document_.mixer[bus];
            if((prepared.limiterLookaheadMs!=current.limiterLookaheadMs && !engine_.canUpdateLimiterLookahead(bus,current.limiterLookaheadMs)) ||
               prepared.effects.size()!=current.effects.size()) {spatialReady=false;break;}
            for(std::size_t slot=0;slot<current.effects.size();++slot){
                const auto &effect=current.effects[slot];
                if((effect.enabled || prepared.effects[slot].inputRoutes!=effect.inputRoutes) && !engine_.effect(bus,slot)){
                    spatialReady=false;break;
                }
            }
        }
    }

    if(playing_ && spatialReady && preparedDocument_ && compatiblePlaybackUpdate(*preparedDocument_,document_,true) && ((!pluginTake_ && !recorder_ && !midiTake_) || compatiblePlaybackDocuments(*preparedDocument_,document_))){
        try{
            engine_.updateMix(document_);playbackCompileError_.clear();
            playbackReady_.reset();
            if(timedPlaybackWaitClock_){playbackCompiler_.cancel();playbackCompileTicket_=0;playbackRecompilePending_=true;return;}
            if(engine_.playbackUpdatePending()){
                playbackCompiler_.cancel();playbackCompileTicket_=0;playbackRecompilePending_=true;return;
            }
            playbackRecompilePending_=false;
            auto context=engine_.playbackCompileContext();context.allowNative=true;
            context.followPlayheadTempo=!recordingOwnsTimeline();
            context.prepareLoopActivation=loopRangeActivation_.has_value();
            for(std::size_t i=0;i<document_.channels.size();++i){const auto &channel=document_.channels[i];
                if(!sameInstrumentSource(preparedDocument_->channels[i],channel) && !isBuiltinInstrument(channel))
                    context.nativeSources[i]=nativeSourceStaging_.request(channel,context.sourceRoot,context.rate,context.offline,context.workerExecutable,context.bridgeFrames);
            }
            playbackCompileTicket_=playbackCompiler_.submit(preparedDocument_,std::make_shared<const Document>(document_),context);
            return;
        }catch(const std::exception &e){status_=e.what();}
    }
    if(keepStoppedAudioAfterEdit(before)){
        prepareStoppedSong(false);
        return;
    }
    if(playing_ || paused_)seekBeat_=playbackBeat();
    const bool pausedNotes=paused_ && !rollPreview_ && !recordingOwnsTimeline() &&
        !enginePreviewing_ && !auditionChannel_.empty() && channelIndex_<document_.channels.size() &&
        document_.channels[channelIndex_].kind=="sf2" && AudioEngine::sameStoppedPlaybackGraph(before,document_);
    stop(nullptr,pausedNotes ? StopReason::PlaybackTransition : StopReason::Normal);
    prepareStoppedSong(false);
}
void AppShell::pollLiveBaseTempo() {
    if(!liveBaseTempoDeadline_ || std::chrono::steady_clock::now()<*liveBaseTempoDeadline_)return;
    liveBaseTempoDeadline_.reset();
    if(recordingOwnsTimeline())return;
    try {
        if(rollPreview_ && auditionGraph_) {
            const auto range=*rollPreview_;
            Document preview=*auditionGraph_->score;
            const auto rate=auditionDevice_ ? auditionDevice_->sampleRate() : 48000.;
            const double beat=TempoMap(preview).beatAt(double(auditionEngine_.position())/rate);
            const bool repeat=preview.loopRange;
            if(!repeat && beat>=range.end)return;
            preview.bpm=document_.bpm;
            if(!range.wholePattern)preview.tempo=document_.tempo;
            startRollPreview(std::move(preview),range,repeat,
                             std::clamp(beat,range.start,std::nextafter(range.end,range.start)));
        } else if(playing_ && renderedTimeline().bpm!=document_.bpm) {
            seekBeat_=playbackBeat();
            play();
        }
    } catch(const std::exception &error) {status_=L(error.what());}
}
static void reconcileEditedPitchLinks(const Document &before,Document &after) {
    for(auto &pattern:after.patterns) {
        const auto old=std::ranges::find(before.patterns,pattern.id,&Pattern::id);
        if(old!=before.patterns.end()) {
            reconcilePitchLinks(pattern,*old,after.referenceHz);
            if(!hasNominalLinks(pattern))reconcileAdaptive(pattern,*old,after.referenceHz);
        }
    }
    if(hasIntervalMappings(after))refreshNominalLinks(after,&before);
}

void AppShell::commitFjsMetadata(Document before) {
    // View and naming changes have no audible component. Keep transport,
    // pending automation, live voices and plugin instances untouched.
    if(before==document_)return;
    history_.commit(std::move(before),document_);
    historyFollowLatest_=true;
    editCommitted_=true;
    extensionEvent("project.changed");
    refreshSaveState();
    try {recoveryWriter_.submit(document_,storageDirectory(StorageLocation::Recovery) / "recovery.cwv");}
    catch(const std::exception &ex){status_=ex.what();}
    g().requestRedraw();
}
void AppShell::changed(const Document &before) {
    linkAnalysis_={};
    invalidateAdaptive();
    try {reconcileEditedPitchLinks(before,document_);}
    catch(const std::exception &error) {
        document_=before;status_=error.what();g().requestRedraw();return;
    }
    syncAudioClipArrangement(before);
    followLinkedAutomation(before,document_);
    midiInputHistory_.prune(before,document_);
    forgetReplacedPluginInputs(before,document_);
    if (before == document_)
        return;
    // Commit the user edit before stopping: stop may append a separate automation take.
    history_.commit(before, document_);
    historyFollowLatest_=true;
    extensionEvent("project.changed");
    editCommitted_ = true;
    if(audioGraphEdit_ && audioGraphEdit_->stage==AudioGraphEdit::Stage::Apply)audioGraphEdit_->modified=true;
    else updatePlaybackAfterEdit(before);
    queueAddedAudio(before);
    refreshSaveState();
    try {
        recoveryWriter_.submit(document_, storageDirectory(StorageLocation::Recovery) / "recovery.cwv");
        status_ = "Edited. Press Ctrl+S to save the project.";
    } catch (const std::exception &e) {
        status_ = e.what();
    }
}
void AppShell::changed(Document &&before, bool keepKeyboardAudition){
    linkAnalysis_={};
    invalidateAdaptive();
    if(playing_ || paused_ || rollPreview_ || pluginTake_){changed(static_cast<const Document &>(before));return;}
    try {reconcileEditedPitchLinks(before,document_);}
    catch(const std::exception &error) {
        document_=std::move(before);status_=error.what();g().requestRedraw();return;
    }
    syncAudioClipArrangement(before);
    followLinkedAutomation(before,document_);
    midiInputHistory_.prune(before,document_);
    forgetReplacedPluginInputs(before,document_);
    if(before==document_)return;
    const bool hasNoteAudition = enginePreviewing_ || !keyboardSf2PendingChannel_.empty() || (auditioning_ && !auditionChannel_.empty());
    const bool keepKeyboard = keepKeyboardAudition && hasNoteAudition && !rollPreview_ && !recorder_ && !midiTake_ && !latencyProbe_;
    const bool keepStoppedAudio=keepKeyboard || keepStoppedAudioAfterEdit(before);
    queueAddedAudio(before);
    history_.commit(std::move(before),document_);
    historyFollowLatest_=true;
    extensionEvent("project.changed");
    editCommitted_=true;
    if(audioGraphEdit_ && audioGraphEdit_->stage==AudioGraphEdit::Stage::Apply)audioGraphEdit_->modified=true;
    else if(!keepStoppedAudio)stop();
    else if(!keepKeyboard)prepareStoppedSong(false);
    refreshSaveState();
    try{recoveryWriter_.submit(document_,storageDirectory(StorageLocation::Recovery) / "recovery.cwv");status_="Edited. Press Ctrl+S to save the project.";}
    catch(const std::exception &e){status_=e.what();}
}
void AppShell::restoreHistory(bool redo, std::size_t steps) {
    auto before = document_;
    if (!(redo ? history_.redo(document_,steps) : history_.undo(document_,steps)))
        return;
    if(guide_.open && guide_.lesson=="browser-history" && !guide_.observed && steps==1){
        if(!redo)guide_.armed=true;
        else if(guide_.armed)guide_.observed=true;
    }
    finishHistoryRestore(before,redo);
}
#ifdef _WIN64
// Compare both directions so removal, insertion and replacement in the
// same slot all use the native loader. A score or mixer level edit keeps
// the normal stopped/live update path.
static bool pluginSourcesChanged(const Document &from,const Document &to) {
    for(std::size_t i=0;i<from.channels.size();++i){
        const auto &channel=from.channels[i];
        if(!isPluginKind(channel.kind))continue;
        if(i>=to.channels.size() || to.channels[i].id!=channel.id ||
           !sameInstrumentSource(channel,to.channels[i]))return true;
    }
    for(std::size_t bus=0;bus<from.mixer.size();++bus){
        const auto &effects=from.mixer[bus].effects;
        for(std::size_t slot=0;slot<effects.size();++slot){
            const auto &fx=effects[slot];
            if(!fx.enabled)continue;
            if(bus>=to.mixer.size() || slot>=to.mixer[bus].effects.size())return true;
            const auto &next=to.mixer[bus].effects[slot];
            if(!next.enabled || next.id!=fx.id || next.asset!=fx.asset ||
               next.index!=fx.index || next.state!=fx.state)return true;
        }
    }
    return false;
}
#endif
void AppShell::finishHistoryRestore(const Document &before,bool redo) {
    releaseIntervalAudition();
    fjsDraft_.reset();
    fjsQuickPattern_.clear();
    if(!scorePreviewMidi_ && before.tonnetz!=document_.tonnetz){
        scorePreviewSettings_.tonnetz=document_.tonnetz;
        tonnetzDraft_.reset();
    }
    extensionEvent("project.changed");
    // Button/menu undo owns its transaction just like keyboard undo. Do not
    // let the generic end-of-frame edit detector commit the restoration and
    // erase the redo stack.
    editCommitted_=true;
    reconcileDocumentEditors(before);
    midiInputHistory_.prune(before,document_);
    refreshSaveState();
    if(!fjsMetadataOnly(before,document_))updatePlaybackAfterEdit(before);
#ifdef _WIN64
    // A compatible live replacement already has a compiler handoff. When
    // history stopped the transport, prepare the new receivers before Play
    // or the editor can fall back to constructing a DLL on the window thread.
    if(device_ && !isolatePlugins_ && !playing_ && !paused_ && !enginePreviewing_ &&
       !auditioning_ && !rollPreview_ && !device_->running() &&
       (pluginSourcesChanged(before,document_) || pluginSourcesChanged(document_,before)) &&
       (!preparedDocument_ || *preparedDocument_!=document_) &&
       beginAudioGraphEdit(L(redo?"Redo":"Undo"),L("Preparing audio"))){
        audioGraphEdit_->modified=true;
        audioGraphEdit_->stage=AudioGraphEdit::Stage::Rebuild;
    }
#endif
    try {
        recoveryWriter_.submit(document_, storageDirectory(StorageLocation::Recovery) / "recovery.cwv");
        status_ = redo ? "Redo; recovery queued." : "Undo; recovery queued.";
    } catch (const std::exception &error) {
        status_ = error.what();
    }
}
void AppShell::reconcileDocumentEditors(const Document &before) {
    linkAnalysis_={};
    invalidateAdaptive();
    rollLinks_={};
    if(before.spectralMasks!=document_.spectralMasks){spectralMaskWork_.reset();spectralMaskGesture_.reset();spectralMaskDragging_=spectralMaskSelecting_=false;spectralMaskPixelsDirty_=true;spectralRenderedStale_=true;spectralMaskRenderChanged_=true;}
    reconcilePatternSelection(before);
    if (channelIndex_ < before.channels.size()) {
        const auto channel = std::ranges::find(document_.channels, before.channels[channelIndex_].id, &Channel::id);
        if (channel != document_.channels.end()) channelIndex_ = std::size_t(channel - document_.channels.begin());
    }
    channelIndex_ = document_.channels.empty() ? 0 : std::min(channelIndex_, document_.channels.size() - 1);
    if (before.mixer.size() != document_.mixer.size()) {
        updateMixerTopologyUi(before);
        if (g_) g().closeAllPopups();
    }
    // Stable IDs keep a curve editor attached through Undo/Redo. Drop only
    // selections that no longer exist in the restored pattern/channel.
    auto previousSelection=std::move(noteSelection_);noteSelection_.clear();
    bool selectedExists=selected_.empty();
    if(!document_.channels.empty() && (!previousSelection.empty() || !selectedExists))for(const auto &note:document_.patterns[patternIndex_].notes)if(note.channelId==document_.channels[channelIndex_].id){
        if(previousSelection.contains(note.id))noteSelection_.insert(note.id);
        if(note.id==selected_)selectedExists=true;
    }
    if(!selectedExists)selected_.clear();
    sfPath_ = pathToUtf8(sf2Path());
}
Note *AppShell::selectedNote() {
    if(selected_.empty() || document_.channels.empty())return nullptr;
    for (auto &n : document_.patterns[patternIndex_].notes)
        if (n.id == selected_ &&
            n.channelId ==
                document_.channels[std::min(channelIndex_, document_.channels.size() - 1)].id)
            return &n;
    return nullptr;
}
void AppShell::reloadPlugins() {
    if(!pluginFailure_ || recorder_ || midiTake_ || exportFuture_.valid())return;
    try{play();if(playing_)pluginFailure_=false;}catch(const std::exception &e){status_=e.what();pluginFailure_=true;}
}
void AppShell::handlePluginFailure() {
    const bool keepCursor=(playing_ || paused_) && !recorder_ && !midiTake_ && !pluginTake_;
    const auto stoppedTimeline=keepCursor?preparedDocument_:nullptr;
    const auto fallbackCursor=keepCursor?seekBeat_:playbackBeat();
    const double stoppedRate=device_?device_->sampleRate():48000;
    // If stop acknowledgement fails, uninitialization joins callbacks before freeing sources.
    const bool lostDevice=device_ && !device_->stop();
    if(lostDevice)device_.reset();
    if(auditionDevice_ && !auditionDevice_->stop())auditionDevice_.reset();
    if(recorder_)finishRecording(true);
    std::uint64_t stoppedFrame=0;
    stop(keepCursor?&stoppedFrame:nullptr);
    if(keepCursor)rememberStoppedPlayback(stoppedFrame,stoppedRate,stoppedTimeline?*stoppedTimeline:document_);
    else seekBeat_=fallbackCursor;
    preparedDocument_.reset();
    engine_.releasePrepared();auditionEngine_.releasePrepared();
    if(lostDevice && !headlessAudio_){try{device_=std::make_unique<MiniaudioBackend>(engine_,audioSettings_);}catch(...){}}
    pluginFailure_=true;
    status_="Plugin processing failed. Playback stopped.";
}
void AppShell::applyTheme() {
    if (g_) {
        g_->setTheme(currentTheme_);
        themeDirty_ = false;
    }
}
double AppShell::eventWaitSeconds() const {
    // Detect a suspended plugin before waiting for the next normal redraw.
    // Keep fast polling while waiting for the audio owner to acknowledge.
    if(quiescingPluginRestart_ || (playing_ && (deferredPluginRestarts_ || engine_.pluginRestartNeedsService())))return .002;
    if(animating())return 1.0/60;
    if(autoPitch_)return .1;
    return midiInput_ && (rollWin_.open || (keyboardSf2Load_ && !midiAudioEngine_ && midiMonitoring())) ? 1.0/30 : .5;
}
bool AppShell::animating() const {
    return pendingMonitor_!=PendingMonitor::None || !panelCommits_.empty() || audioGraphEdit_ || assetPreview_ || pendingPatternStart_ || !patternWarmups_.empty() || !cancelledPluginLoads_.empty() ||
           !cancelledProjectScores_.empty() ||
           projectAudioLoad_ || addedAudioPending_ || playing_ || enginePreviewing_ || recorder_ || midiTake_ || auditioning_ || keyboardId_ || !pendingPluginEditorId_.empty() || !openingPluginEditors_.empty() || !pluginImports_.empty() ||
           exportFuture_.valid() || recordingFuture_.valid() || spectrumFuture_.valid() || spectralRenderFuture_.valid() ||
           resourceFuture_.valid() || waveformFuture_.valid() || playlistWaveformJob_.valid() || recordingRecoveryFuture_.valid() || latencyFuture_.valid() ||
           compFuture_.valid() || compWaveFuture_.valid() ||
           latencyProbe_ || playbackCompileTicket_ || engine_.playbackUpdatePending() || inputRunning_;

}
std::string AppShell::windowTitle() const {
    auto name = pathToUtf8(pathFromUtf8(projectPath_).stem());
    if (name.empty())
        name = "Untitled";
    return name + (hasUnsavedChanges() ? " *" : "") + " - Centweave";
}
// Engine and background-job housekeeping that runs once per interface frame.
void AppShell::tick() {
    if(!audioGraphEdit_)PluginWorkerAudioClient::GraphExitScope::pending();
    if(!cancelledProjectScores_.empty())
        std::erase_if(cancelledProjectScores_,[](const auto &score){return score.ready();});
    if(!cancelledPluginLoads_.empty()){
        PluginWorkerAudioClient::GraphExitScope deferWorkerExits;
        std::erase_if(cancelledPluginLoads_,[](const auto &job){
            return job.wait_for(std::chrono::seconds(0))==std::future_status::ready;
        });
    }
    if(device_)device_->releaseIdleTransport();
    if(auditionDevice_)auditionDevice_->releaseIdleTransport();
    if(audioExportActive()){
        if(autoPitch_)pollAutoPitch();
        // The audio inputs are detached. Do not replay anything pressed while
        // the modal was open when the next live session starts.
        pluginMainTasks_.pump();
        if(midiInput_){
            midiPendingShort_.reset();
            midiPendingSysEx_.reset();
            for(unsigned i=0;i<MidiMessageQueue::maxPending && midiInput_->popStamped();++i){}
            for(unsigned i=0;i<MidiMessageQueue::maxPending && midiInput_->popSysEx();++i){}
        }
        pollExport();
        return;
    }
    if(audioGraphEdit_){
        pluginMainTasks_.pump();
        if(!closeApproved_)pollAudioGraphEdit();
        return;
    }
    if(assetPreview_)pollAssetPreview();
    if(!projectAudioLoad_ && !closeApproved_)beginAddedAudioLoad();
    if(projectAudioLoad_){
        if(autoPitch_)pollAutoPitch();
        pluginMainTasks_.pump();
        if(!closeApproved_)pollProjectAudioLoad();
        return;
    }
    if(collectPreviewDevice() && preparedDocument_ && previewOpen_.warmWhenReady.lock()==preparedDocument_ &&
       !patternWarmupPending() && !rollPreview_ && (previewOpen_.effects || previewOpen_.sources)){
        ProjectAudioLoad late;
        late.project=preparedDocument_;
        late.worker=pluginWorkerExecutable();
        late.rollEffects=previewOpen_.effects;
        late.rollSources=previewOpen_.sources;
        startPatternWarmup(late);
    }
    if(!patternWarmups_.empty() || pendingPatternStart_)pollPatternWarmups();
    pollWaveform();
    pollPlaylistWaveform();
    pollExport();
    pollSystemAudioOutput();
    pluginMainTasks_.pump();
    if(auto error=recoveryWriter_.takeError();!error.empty())status_="Recovery save failed: "+error;
    patternIndex_ = std::min(patternIndex_, document_.patterns.size() - 1);
    activeUserPatternIndex();
    channelIndex_ = document_.channels.empty() ? 0 : std::min(channelIndex_, document_.channels.size() - 1);
    mixEdited_ = false;
    pollPluginProgramSelection();
    midiTick();
    DirectEditorFrame editorFrame;
    editorFrame.poll([&]{engine_.mainThreadTick();});
    pollPanelCommits();
    if(!engine_.settleEffectControlEdit())status_="Pending mixer parameter was rejected by the plugin.";
    preserveRetiredSourceStates();
    if(engine_.takePreviousSourceError())status_="Outgoing plugin failed; replacement continues.";
    pluginAutomationTick();
    if (engine_.takePluginProcessingError()) {
        const auto reason=engine_.processingErrorReason();
        nativeMidiFailure_=reason.starts_with("SF2 ") || reason.starts_with("Sampler ") || reason.starts_with("RasterTone ");
        handlePluginFailure(); // Destroy failed instances outside the audio thread.
        status_=reason;
    }
    // Deferred requests still refer to the old instances. Fresh requests
    // from an adopted receiver are read separately below.
    const auto replacedOwners=engine_.takeReplacedRestartOwners();
    quiescingPluginRestart_.sources&=~replacedOwners;
    deferredPluginRestarts_.sources&=~replacedOwners;
    auto requests=engine_.takePluginRestartRequests();
    requests.merge(quiescingPluginRestart_);
    requests.merge(std::exchange(deferredPluginRestarts_,{}));
    if(requests && patternSourceMask_){
        // A restart from a parked PAT receiver does not describe the project
        // editor. Return that editor before restarting any project sources.
        requests.sources&=~patternSourceMask_;
        stop();
        auditionGraph_.reset();
    }
    const bool hasEffects=std::any_of(requests.effects.begin(),requests.effects.end(),[](auto slots){return slots!=0;});
    const bool sourceHandoffBusy=liveSourceRestartPending_ &&
        (engine_.playbackUpdatePending() || engine_.programOriginRestartPending());
    const bool sourceHistoryBusy=quiescingPluginRestart_.sources &&
        engine_.sourceRestartHistoryPending(std::countr_zero(quiescingPluginRestart_.sources));
    // A published edit can retire a restart requester. Wait for its
    // outcome before applying requests to the installed graph.
    const bool sourceEditBusy=sourceHandoffQueued_ &&
        (engine_.playbackUpdatePending() || pendingSourceReplay_ || timedPlayback_);
    const bool hasLiveRestarts=(requests.sources || hasEffects) && !requests.replaySources;
    const bool tempoPublicationBusy=playing_ && hasLiveRestarts && pendingSourceReplay_ &&
        pendingSourceReplay_->tempoMapOnly && !pluginTake_ && !pluginLoopPreview_ &&
        !playlistLoopPreview_ && !recorder_ && !midiTake_ && !inputSession_ && !pendingProgramSelection_;
    if(tempoPublicationBusy){
        auto &pending=*pendingSourceReplay_;
        if(pending.loopPublication->cancel())pending.rescheduleAfterRestart=true;
    }
    if(playing_ && sourceEditBusy && pendingSourceReplay_ && pendingSourceReplay_->loopSourceEdit &&
       hasLiveRestarts && !pluginTake_ &&
       !pluginLoopPreview_ && !playlistLoopPreview_ && !recorder_ && !midiTake_ && !inputSession_){
        // An unrelated restart need not wait for a long loop. Cancel only an
        // unclaimed publication and rebuild the authored edit after the restart.
        auto &pending=*pendingSourceReplay_;
        if(pending.loopPublication->phase()==LoopPlaybackPublication::Phase::Queued){
            const auto changed=changedPlaybackSources(*pending.before,*pending.after);
            if(changed && !(changed&requests.sources) && pending.loopPublication->cancel())
                pending.rescheduleAfterRestart=true;
        }
    }
    if(playing_ && requests && !requests.replaySources &&
       (sourceEditBusy || tempoPublicationBusy || sourceHandoffBusy || sourceHistoryBusy || engine_.effectReplacementPending())){
        // Only one transaction can change the graph's latency budget at a
        // time. An acknowledged independent worker can initialize privately.
        if(sourceHandoffBusy && !hasEffects && preparedDocument_ && *preparedDocument_==document_ && !playbackCompileTicket_)
            engine_.stageFollowingSourceRestart(document_,requests.sources,sourceRestartTiming_!=nullptr);
        deferredPluginRestarts_=std::exchange(requests,{});
    }
    if (requests) {
        // A linear host Touch take keeps its own project-time clock and
        // can continue across a latency-only rebuild of its source. Isolated
        // receivers report the precise restart reason after the snapshot.
        const bool touchRestart=pluginTake_ && !pluginTake_->failed() && !pluginTakeOutput_ &&
            pluginWriteMode_==0 && !loop_ && eqTakeBus_==SIZE_MAX && pluginTakeBus_==SIZE_MAX &&
            !hasEffects && !requests.replaySources && pluginTakeChannel_<document_.channels.size() &&
            pluginTakeChannel_<32 && requests.sources==(std::uint32_t(1)<<pluginTakeChannel_) &&
            document_.channels[pluginTakeChannel_].kind=="vst3" &&
            !engine_.hasPreparedProgramSource(pluginTakeChannel_) &&
            std::all_of(pluginTakeParameters_.begin(),pluginTakeParameters_.end(),[&](auto id){
                if(!pluginTake_->touchingParameter(id))return true;
                const auto key="plugin:"+std::to_string(id);
                return std::any_of(document_.automation.begin(),document_.automation.end(),[&](const auto &lane){
                    return lane.channelId==document_.channels[pluginTakeChannel_].id && lane.parameter==key &&
                        lane.enabled && !lane.points.empty();
                });
            });
        // stop() retires any old route transition before port migration.
        // A queued edit that also changes musical data requires explicit Play.
        const bool eligible=playing_ && (!pluginTake_ || touchRestart) && !pluginLoopPreview_ && !playlistLoopPreview_ &&
            !recorder_ && !midiTake_ && !inputSession_ && !timedPlayback_ && !pendingSourceReplay_ &&
            !pendingProgramSelection_ &&
            preparedDocument_ && (!engine_.playbackUpdatePending() || queuedPluginRoutesOnly_);
        const bool canResume=eligible && (*preparedDocument_==document_ ? !playbackCompileTicket_ :
            differsOnlyByPluginRoutes(*preparedDocument_,document_));
        const bool resume=canResume && !recoveredPluginRestarts_.intersects(requests);
        const bool singleSource=!hasEffects && !requests.replaySources && std::has_single_bit(requests.sources);
        const auto sourceIndex=std::size_t(std::countr_zero(requests.sources));
        const auto cursor=engine_.capturePosition();
        // After the replacement has rendered, a repeated request can be
        // probed for a new layout or latency. Unchanged metadata still stops.
        const auto canProbeConfiguration=[&](std::size_t channel){
            if(channel>=document_.channels.size())return false;
            const auto &kind=document_.channels[channel].kind;
            return (isPluginKind(kind)) && cursor>=sourceRestartRecoveredAt_[channel] &&
                cursor-sourceRestartRecoveredAt_[channel]>=std::max(256u,engine_.latencyFrames());
        };
        const auto cooledSource=[&](std::size_t channel){
            return sourceRestartReadyAt_[channel] && cursor>=sourceRestartReadyAt_[channel];
        };
        const auto recoveredSources=recoveredPluginRestarts_.sources|recoveredPluginRestarts_.replaySources;
        const bool considerLayoutResume=canResume && !resume && singleSource &&
            canProbeConfiguration(sourceIndex) && document_.channels[sourceIndex].kind=="clap";
        PluginRestartRequests selected;
        const auto compilingSources=eligible && hasLiveRestarts &&
            (playbackCompileTicket_ || playbackRecompilePending_) && !engine_.playbackUpdatePending()?
            changedPlaybackSources(*preparedDocument_,document_):0u;
        const bool restartBeforeTempoEdit=eligible && hasLiveRestarts &&
            !engine_.playbackUpdatePending() && onlyTempoMapChanged(*preparedDocument_,document_);
        const bool restartBeforeEdit=restartBeforeTempoEdit || (compilingSources && !(compilingSources&requests.sources));
        bool liveRestart=playbackCompileTicket_ && (compilingSources&requests.sources);
        const bool canHandoff=restartBeforeEdit ||
            (canResume && !requests.replaySources && !engine_.playbackUpdatePending() &&
             *preparedDocument_==document_ && !playbackCompileTicket_);
        auto eligibleSources=requests.sources;
        if(midiMonitoring()){
            // A known route may stay attached. On its own track this requires
            // a separate playing MIDI receiver and a compatible replacement.
            const bool routed=midiAudioEngine_==&engine_ && midiAudioChannel_==channelIndex_ &&
                midiAudioChannel_<32 && midiAudioTrack_==document_.channels[channelIndex_].id &&
                midiAudioGeneration_==engine_.playbackGeneration();
            if(!routed)eligibleSources=0;
            else if(!engine_.canCarryLiveProgramInput(midiAudioChannel_))
                eligibleSources&=~(std::uint32_t(1)<<midiAudioChannel_);
        }
        if(canHandoff && eligibleSources &&
           (!quiescingPluginRestart_ || (quiescingPluginRestart_.sources&eligibleSources))){
            // Keep the source already acknowledged by the audio owner. If no
            // UI request is in flight, try each source until one can be claimed.
            for(auto waiting=eligibleSources;!quiescingPluginRestart_ && waiting;waiting&=waiting-1){
                const auto channel=std::size_t(std::countr_zero(waiting));
                const auto bit=std::uint32_t(1)<<channel;
                if((!(recoveredSources&bit) || cooledSource(channel) || canProbeConfiguration(channel)) &&
                   engine_.requestSourceQuiescence(channel))
                    quiescingPluginRestart_.sources=bit;
            }
            if(const auto active=quiescingPluginRestart_.sources){
                selected=quiescingPluginRestart_;
                const auto channel=std::size_t(std::countr_zero(active));
                const auto following=!hasEffects && !touchRestart?eligibleSources&~active:0u;
                if(restartBeforeEdit && playbackCompileTicket_){
                    // The authored edit already lives in document_. Recompile it
                    // when the restarted graph has published its new bindings.
                    cancelPlaybackCompilation();
                    playbackRecompilePending_=true;
                }
                const auto &restartDocument=restartBeforeEdit?*preparedDocument_:document_;
                const bool ready=engine_.sourceReadyForRestartCapture(channel);
                if(ready && following)engine_.preloadIsolatedRestartGroup(restartDocument,channel,following,sourceRestartTiming_!=nullptr);
                const bool waiting=ready && engine_.waitingForSourceRestartStandby(channel);
                if(!ready || waiting ||
                   (engine_.hasPreparedProgramSource(channel) && engine_.linearRestartNeedsService()) ||
                   (following && engine_.prepareNativeRestartGroup(restartDocument,channel,following,sourceRestartTiming_!=nullptr))){
                    // Give the playing receiver priority over rebuilding its editable origin.
                    liveRestart=true;
                }else{
                    try{
                        auto draft=std::make_shared<Document>(restartDocument);
                        const bool requireConfigurationChange=(recoveredSources&active) && !cooledSource(channel);
                        const bool anotherPluginWaiting=hasEffects || (requests.sources&~active)!=0;
                        std::uint32_t published=0;
                        if(engine_.queueSourceRestart(*preparedDocument_,*draft,channel,sourceRestartTiming_,
                                                      requireConfigurationChange,anotherPluginWaiting,touchRestart,
                                                      following,&published,sourceRestartTimings_,true)){
                            // Rate-limit repeat requests without blocking sources
                            // whose replacement has not been published yet.
                            const auto rate=device_?device_->sampleRate():48000u;
                            const auto recoveredAt=engine_.capturePosition();
                            for(auto bits=published;bits;bits&=bits-1){
                                const auto track=std::size_t(std::countr_zero(bits));
                                midiInputHistory_.eraseTrack(document_.channels[track].id);
                                if(restartBeforeEdit)document_.channels[track]=draft->channels[track];
                                sourceRestartRecoveredAt_[track]=recoveredAt;
                                sourceRestartReadyAt_[track]=recoveredAt+
                                    std::max<std::uint64_t>(rate,std::uint64_t(engine_.latencyFrames())+64);
                            }
                            if(!restartBeforeEdit)document_=*draft;
                            preparedDocument_=std::move(draft);
                            selected.sources=published;
                            recoveredPluginRestarts_.merge(selected);
                            pluginStateUnsaved_=true;
                            liveSourceRestartPending_=true;
                            liveRestart=true;
                            quiescingPluginRestart_={};
                            status_="Plugin instrument rebuilt during playback.";
                        }else if(engine_.sourceRestartHistoryPending(channel)){
                            liveRestart=true;
                        }
                    }catch(const std::exception &){ /* Retry via the stopped recovery below. */ }
                }
            }
        }
        if(canHandoff && hasEffects && !selected && (!requests.sources || quiescingPluginRestart_)){
            const auto cooledInsert=[&](std::size_t bus,std::size_t slot){
                const auto readyAt=insertRestartReadyAt_[bus][slot];
                return readyAt && cursor>=readyAt;
            };
            const auto canProbeInsert=[&](std::size_t bus,std::size_t slot){
                const auto recoveredAt=insertRestartRecoveredAt_[bus][slot];
                // The preceding graph transaction has already been adopted.
                // A fresh request can be probed before its full wet delay fills.
                return cursor>=recoveredAt && cursor-recoveredAt>=256;
            };
            // Finish an Insert already claimed before servicing a newly
            // suspended instrument. Otherwise, select an eligible Insert.
            for(std::size_t bus=0;!quiescingPluginRestart_ && bus<document_.mixer.size();++bus){
                for(auto waiting=requests.effects[bus];!quiescingPluginRestart_ && waiting;waiting&=waiting-1){
                    const auto slot=std::size_t(std::countr_zero(waiting));
                    const auto bit=std::uint32_t(1)<<slot;
                    const bool repeated=(recoveredPluginRestarts_.effects[bus]&bit)!=0;
                    const bool cooled=cooledInsert(bus,slot);
                    if(slot<document_.mixer[bus].effects.size() &&
                       (!repeated || cooled || canProbeInsert(bus,slot)) && engine_.requestEffectQuiescence(bus,slot)){
                        quiescingPluginRestart_.effects[bus]=bit;
                        // Draining can cross the end of cooldown. Keep the guard
                        // attached to the request that was claimed during it.
                        quiescingInsertRequiresChange_=repeated && !cooled;
                    }
                }
            }
            auto active=std::find_if(quiescingPluginRestart_.effects.begin(),quiescingPluginRestart_.effects.end(),
                                     [](auto slots){return slots!=0;});
            if(active!=quiescingPluginRestart_.effects.end()){
                selected=quiescingPluginRestart_;
                const auto bus=std::size_t(active-quiescingPluginRestart_.effects.begin());
                const auto slot=std::size_t(std::countr_zero(*active));
                if(restartBeforeEdit && playbackCompileTicket_){
                    cancelPlaybackCompilation();
                    playbackRecompilePending_=true;
                }
                if(!engine_.effectReadyForRestartCapture(bus,slot)){
                    liveRestart=true;
                }else{
                    try{
                        auto &effect=*engine_.effect(bus,slot);
                        if(quiescingInsertSnapshot_.empty())
                            quiescingInsertSnapshot_=captureRestartingPluginState(effect,true);
                        if(effect.announcedRestartLatency() && !engine_.effectRestartAudioDrained(bus,slot)){
                            liveRestart=true;
                        }else{
                            // Advance only the Insert in the playing snapshot while an edit waits.
                            auto next=std::make_shared<Document>(restartBeforeEdit?*preparedDocument_:document_);
                            auto &replacement=next->mixer[bus].effects[slot];
                            replacement.state=quiescingInsertSnapshot_;
                            if(engine_.queueEffectReplacement(bus,slot,replacement,&document_.mixer[bus].effects[slot],
                                                              quiescingInsertRequiresChange_,true)){
                                preparedDocument_=std::move(next);
                                recoveredPluginRestarts_.merge(selected);
                                // The cooldown covers draining the preceding delay
                                // and receiving feedback from the new processor.
                                // Within it, only a verified configuration can replace again.
                                const auto latency=std::uint64_t(engine_.latencyFrames());
                                insertRestartRecoveredAt_[bus][slot]=engine_.capturePosition();
                                insertRestartReadyAt_[bus][slot]=insertRestartRecoveredAt_[bus][slot]+
                                    std::max<std::uint64_t>(2048,2*latency+256);
                                pluginStateUnsaved_=true;
                                status_="Plugin insert rebuilt during playback.";
                                liveRestart=true;
                                quiescingPluginRestart_={};
                                quiescingInsertRequiresChange_=false;
                                quiescingInsertSnapshot_.clear();
                            }
                        }
                    }catch(const std::exception &){ /* Retry via the stopped recovery below. */ }
                }
            }
        }
        if(liveRestart){
            // Continue to track the selected plugin until quiescence, and
            // queue the remaining requests for the next transaction.
            deferredPluginRestarts_=requests;
            deferredPluginRestarts_.sources&=~selected.sources;
            for(std::size_t bus=0;bus<selected.effects.size();++bus)
                deferredPluginRestarts_.effects[bus]&=~selected.effects[bus];
        }else{
            quiescingPluginRestart_={};
            quiescingInsertRequiresChange_=false;
            quiescingInsertSnapshot_.clear();
            const bool keepCursor=(playing_ || paused_) && !recorder_ && !midiTake_ && !pluginTake_;
            const auto stoppedTimeline=keepCursor?preparedDocument_:nullptr;
            if(recorder_)finishRecording(true);
            if(midiTake_)finishMidiRecording(true);
            if(!keepCursor)seekBeat_=playbackBeat();
            const double restartRate=device_?device_->sampleRate():48000;
            std::uint64_t stoppedFrame=0;
            std::vector<ProgramRestartEdits> restartEdits;
            stop(keepCursor?&stoppedFrame:nullptr,StopReason::PluginRestart,(resume || considerLayoutResume)?&restartEdits:nullptr);
            if(keepCursor)rememberStoppedPlayback(stoppedFrame,restartRate,stoppedTimeline?*stoppedTimeline:document_);
            else restartResumePoint_.reset();
            preparedDocument_.reset();
            try {
                const auto beforeRestart=document_;
                // Restart can invalidate the opaque input receiver even when the
                // plugin serializes the same bytes. The stopped graph identifies
                // requesters independently of any draft ordering.
                for (const auto &channel : beforeRestart.channels)
                    for (std::size_t index = 0; index < 32; ++index)
                        if ((requests.sources & (std::uint32_t(1) << index)) &&
                            engine_.pluginInputSourceMatches(index,channel)) {
                            midiInputHistory_.eraseTrack(channel.id);
                            break;
                        }
                std::uint32_t changedLayouts=0;
                engine_.captureStates(document_,true,&requests,false,considerLayoutResume?&changedLayouts:nullptr);
                if(document_!=beforeRestart)pluginStateUnsaved_=true;
                // Opaque input baselines can expose the old ports/latency. Apply
                // the same state-boundary invalidation as an explicit preset edit;
                // raw device controls remain in midiControlInput_ for re-priming.
                midiInputHistory_.prune(beforeRestart,document_);
                status_ = "Plugin restart requested. Playback stopped; play again to rebuild.";
                if((resume || changedLayouts) && (device_ || headlessAudio_)){
                    // Route-only edits preserve graph slot identity across this rebuild.
                    recoveredPluginRestarts_.merge(requests);
                    if(singleSource)sourceRestartRecoveredAt_[sourceIndex]=stoppedFrame;
                    ++pluginRestartRecoveries_;
                    recoveringPluginRestart_=true;
                    struct Finish {bool &flag;~Finish(){flag=false;}}finish{recoveringPluginRestart_};
                    play(0,restartEdits);
                    if(playing_)status_="Plugin restarted at the same position. Audio was interrupted during rebuild.";
                }
            } catch (const std::exception &e) {
                // Do not expose the rejected receiver to a later save with the old routes.
                if(device_ && device_->running() && !device_->stop())device_.reset();
                preparedDocument_.reset();
                engine_.releasePrepared();
                status_ = e.what();
            }
        }
    }
    const bool planPublicationPending=engine_.playbackUpdatePending();
    if (engine_.takePlanRejection() && !recoverTimedPlaybackRejection()) {
        const bool sourceRestartFailed=liveSourceRestartPending_;
        if(recorder_)finishRecording(true);
        if(sourceRestartFailed){
            const auto rendered=preparedDocument_;
            const double rate=device_?device_->sampleRate():48000;
            std::uint64_t stoppedFrame=0;
            stop(&stoppedFrame);
            rememberStoppedPlayback(stoppedFrame,rate,rendered?*rendered:document_);
            preparedDocument_.reset();
            engine_.releasePrepared();
            status_ = "Plugin rebuild could not restore playback. Press Play to retry.";
        }else{
            seekBeat_ = playbackBeat();
            const bool rejectedScore=queuedScoreBefore_ && preparedDocument_==queuedScoreAfter_;
            if(rejectedScore)preparedDocument_=queuedScoreBefore_;
            stop();
            if(!rejectedScore)preparedDocument_.reset();
            status_ = "Playback stopped: live update exceeds the supported scope.";
        }
    }
    if(liveSourceRestartPending_ && !engine_.playbackUpdatePending() && !engine_.programOriginRestartPending())
        liveSourceRestartPending_=false;
    if(!planPublicationPending){queuedScoreBefore_.reset();queuedScoreAfter_.reset();}
    editorFrame.poll([&]{pollPlaybackCompilation();});
    pollLiveBaseTempo();
    if(!engine_.playbackUpdatePending() && !pendingSourceReplay_ && !timedPlayback_)sourceHandoffQueued_=false;
    if(patternLoopEdit_){
        editorFrame.poll([&]{patternLoopEdit_->pump();});
        if(auditionGraph_)auditionGraph_->score=patternLoopEdit_->actual();
        if(!patternLoopEdit_->error().empty()){
            auto error=patternLoopEdit_->error();
            stop();
            status_=error+" Playback stopped; edits retained.";
        }else if(patternLoopEdit_->settled())patternLoopEdit_.reset();
    }else editorFrame.poll([&]{auditionEngine_.mainThreadTick();});
    // A newly loaded receiver must see this frame's Escape/drop and latest
    // pointer position before it can play a pending link.
    if(!linkPreviewId_ || (previewOpen_.heldChannel.empty() && keyboardSf2PendingChannel_.empty()))
        pollKeyboardSf2();
    if (auditionEngine_.takePluginStateDirty() && (auditionStateEditable() || patternSourceMask_ || !patternPluginEditors_.empty())) pluginStateUnsaved_ = true;
    if (auditionEngine_.takePluginProcessingError()){const auto reason=auditionEngine_.processingErrorReason();nativeMidiFailure_=reason.starts_with("SF2 ") || reason.starts_with("Sampler ") || reason.starts_with("RasterTone ");handlePluginFailure();status_=reason;}
    if(const auto requests=auditionEngine_.takePluginRestartRequests();requests){
        if(midiAudioEngine_==&auditionEngine_)detachMidiAudio(false);
        if(!midiMain_)midiPerformance_.releaseNotes([](MidiAction){});
        if(!keyboardMain_)keyboardOff();
        if(auditionDevice_ && !auditionDevice_->stop())auditionDevice_.reset();
        const auto projectRestart=requests.sources & patternSourceMask_;
        if(patternSourceMask_)stop();
        if(projectRestart)deferredPluginRestarts_.sources|=projectRestart;
        status_="Plugin audition stopped for rebuilding. Play a new note to retry.";
        try{
            // Publish only the instrument that owns a stopped keyboard audition.
            // Browser previews and their copied insert effects are disposable.
            if(requests.sources && !playing_ && !enginePreviewing_ && !auditionChannel_.empty()){
                auto channel=std::ranges::find(document_.channels,auditionChannel_,&Channel::id);
                if(channel!=document_.channels.end() && auditionEngine_.pluginInputSourceMatches(auditionChannelIndex_,*channel)){
                    midiInputHistory_.eraseTrack(channel->id);
                    auto staged=document_;
                    for(auto &bus:staged.mixer)bus.effects.clear();
                    auditionEngine_.captureStates(staged,true,&requests);
                    auto &rebuilt=staged.channels[std::size_t(channel-document_.channels.begin())];
                    if(*channel!=rebuilt){
                        *channel=std::move(rebuilt);
                        pluginStateUnsaved_=true;
                    }
                }
            }
        }catch(const std::exception &e){status_=e.what();}
        auditionEngine_.releasePrepared();
        auditionEngine_.setMetronome(false);
        auditionGraph_.reset();
        auditioning_=false;auditionChannel_.clear();rollPreview_.reset();
    }
    if (auditioning_ && auditionEngine_.finished()) {
        auditionEngine_.setAuditionOutput();
        if(rollPreview_){
            stop();
            status_=L("Roll preview finished.");
        }
        if (auditionDevice_)
            auditionDevice_->stop();
        auditioning_ = false;
    }
    if (playing_ && !midiTake_ && !recorder_ && engine_.finished())
        stopAtPlaybackAnchor();
    pollOpeningPluginEditors();
    pollPluginImports();
    pollPluginEditor();
    editorFrame.poll([&]{pollNativePresetMenu();});
    resumeStoppedMonitor();
    if(autoPitch_)pollAutoPitch();
}
bool AppShell::intervalButton(gui::Rect area,IntervalSource source,bool enabled) {
    const bool listening=intervalSource_==source;
    const auto label=listening?"Stop preview":source==IntervalSource::Original?"Original":"Audition draft";
    if(!g().button(L(label),area,listening?gui::ButtonStyle::Accent:gui::ButtonStyle::Normal,enabled || listening))return false;
    if(!listening)return true;
    releaseIntervalAudition();
    return false;
}
void AppShell::auditionInterval(double sourceHz,double targetHz,IntervalSource source) {
    if(latencyProbe_ || audioExportActive())return;
    if(!device_) {
        if(!headlessAudio_)status_=L("No audio device. WAV export is available.");
        return;
    }
    try {
        device_->previewInterval(sourceHz,targetHz);
        intervalSource_=source;
        intervalAuditionUntil_=g().time()+IntervalMonitor::durationSeconds+.1;
        g().requestRedraw();
    } catch(const std::exception &e){status_=L(e.what());}
}
void AppShell::releaseIntervalAudition() {
    if(intervalSource_==IntervalSource::None)return;
    intervalSource_=IntervalSource::None;
    if(device_)device_->releaseInterval();
    intervalAuditionUntil_=g().time()+.05;
    g().requestRedraw();
}
void AppShell::draw(gui::Gui &gui) {
    g_ = &gui;
    rollPitchLinkGesture_.previewVisible=false;
    if(linkPreviewId_ && keyboardId_==linkPreviewId_ &&
       ((linkPreviewUntil_ && gui.time()>=linkPreviewUntil_) || audioExportActive() || latencyProbe_))
        keyboardOff();
    if(intervalAuditionUntil_) {
        if(gui.time()>=intervalAuditionUntil_) {
            intervalSource_=IntervalSource::None;
            intervalAuditionUntil_=0.;
        } else gui.requestRedraw(intervalAuditionUntil_-gui.time());
    }
    // Reserve input before polling, including the frame that retires the job.
    // A queued click or Space during completion must not reach the workspace.
    const bool rendering=audioExportActive();
    if(rendering)gui.deferInputToModal("audio-export");
    const bool editingAudio=audioGraphEdit_.has_value();
    if(editingAudio && audioGraphEdit_->pitchRead){
        // Esc can cancel the pending read. Space also remembers the user's
        // transport request until the SDK has returned the live receiver.
        auto &read=*audioGraphEdit_->pitchRead;
        if(gui.key(gui::Key::Escape,gui::ModNone,false)){
            read.cancel=true;
            read.play=false;
        }else if(gui.key(gui::Key::Space,gui::ModNone,false)){
            read.cancel=true;
            read.play=!read.play;
        }
    }
    if(editingAudio)gui.deferInputToModal("audio-graph-edit");
    if (extensions_ && extensions_->installing()) {
        try {
            if (auto name = extensions_->finishInstall()) extensionMessage_ = std::string(L("Extension installed.")) + " " + *name;
        } catch (const std::exception &e) { extensionMessage_ = std::string(L("Extension installation failed.")) + " " + extensionError(e.what()); }
        gui.requestRedraw(.05);
    }
    if (extensions_ && extensions_->active()) {
        gui.surfaceHook = [&](std::string_view key, gui::Rect area, bool replace) { return extensions_->drawSurface(gui, key, area, replace); };
        gui.menuHook = [&](std::string_view key) { extensions_->drawMenu(gui, key); };
        if (extensions_->hasLayouts()) gui.controlLayoutHook = [&](std::string_view surface, std::string_view key, gui::Rect &area) {
            return extensions_->placeControl(surface, key, area);
        };
    }
    if(guide_.open) {
        gui.menuHook=[&,other=std::move(gui.menuHook)](std::string_view key) {
            if(guide_.gainMenu && key=="parameter-context") {
                auto choice=gui.popupContent().takeTop(gui::menuItemHeight);
                choice.y=gui.menuCursor()-gui::menuItemHeight;
                guidePopupCue(choice,"Click Create automation clip. A volume curve opens below the playlist.");
            }
            if(other)other(key);
        };
    }
    struct ClearHooks {
        gui::Gui &ui;
        ~ClearHooks() { ui.surfaceHook = {}; ui.menuHook = {}; ui.controlLayoutHook = {}; ui.baseSurface = {}; }
    } clearHooks{gui};
    applyUiLanguage();
    gui.setControlMenuLabels(L("Reset to default"), L("Create automation clip"));
    applyQueuedRecordingLoopRange();
    if(g().focusLost()){
        releaseIntervalAudition();
        fjsDraft_.reset();
        cancelMarkerDrag();
        rollPlacement_.reset();
        keyboardOff();
        if(selecting_ && !noteSelection_.empty())selected_=*noteSelection_.begin();
        if(selecting_)rollLinks_={};
        selecting_=false;
        rollSelectionBase_.clear();rollRangeButton_=-1;rollQuantizing_=false;
        rollViewDrag_.reset();
        playlistViewDrag_.reset();
        rollRightAudition_=false;
        finishRollNoteDrag();
        finishRollVelocityDrag();
        finishRollErase();
        playlistRangeButton_=-1;
        finishPlaylistRangeDrag();
        finishPlaylistClipDrag();
        finishAutomationDrag();
        automationPanWidget_ = 0;
        finishExpressionEdit();
        finishSpectralMaskGesture();
        if (spectralRegionDragging_) {
            spectralRegionDragging_ = false;
            spectralRegionOpen_ = true;
        }
    }
    // A device or SoundFont can become ready in tick(), before the input
    // widgets see this frame's release. Only cancel notes still waiting to start.
    if(!previewOpen_.heldChannel.empty() || !keyboardSf2PendingChannel_.empty()){
        if(typingPianoKey_!=gui::Key::None){
            if(!gui.keyHeld(typingPianoKey_))keyboardOff();
        }else if(rollEditorAuditionUntil_>0.){
            if(gui.time()>=rollEditorAuditionUntil_){keyboardOff();rollEditorAuditionUntil_=0.;}
        }else if(!linkPreviewId_ && gui.released(rollRightAudition_?1:0))keyboardOff();
    }
    if (themeDirty_) applyTheme();
    tick();
    samplePlayheads();
    if(!editingAudio && audioGraphEdit_ && audioGraphEdit_->pitchRead)
        gui.deferInputToModal("audio-graph-edit");
    // Keep polling the modal and plugin owners at full speed. The inert
    // workspace needs no document copy or controller reads behind the modal.
    // Repaint once after capture to remove file/settings panels. Leave
    // live score progress, guide arrows and extension surfaces interactive
    // with their usual draw cadence, still subject to the export input lock.
    const bool freezeWorkspace=audioExportActive() && !guide_.open &&
        !(scorePreviewExporting_ && scorePreviewOpen_) && !(extensions_ && extensions_->active());
    if(exportCapture_ || (freezeWorkspace && !exportBackdrop_.capturing && !exportBackdrop_.lists.empty() &&
        gui.width()==exportBackdrop_.width && gui.height()==exportBackdrop_.height)){
        if(!exportBackdrop_.lists.empty())gui.drawBackdrop(exportBackdrop_.lists);
        audioExportModal();
        return;
    }
    if(editingAudio && audioGraphEdit_ && (!audioGraphEdit_->backdrop.empty() ||
       audioGraphEdit_->closeRequested || audioGraphEdit_->captures)){
        drawAudioGraphEdit();
        return;
    }
    if(projectAudioLoad_){
        drawProjectAudioLoad();
        return;
    }
    if (!rendering && fileRequest_) gui.deferInputToModal(fileOverwrite_ ? "overwrite-file" : "file-dialog");
    // Snapshot the document only when this frame can edit it; idle frames stay cheap.
    const bool keyInput = g().hasKeyInput();
    bool frameSnapshot = playing_ || enginePreviewing_ || bool(recorder_) || bool(midiTake_) || bool(pluginTake_) || exportFuture_.valid() ||
                         g().anyActive() || dragging_ || clipDragging_ || rangeDragging_ || velocityDragging_ || automationDragging_ ||
                         bool(mixBefore_) || bool(pointerEditBefore_) || g().hasInput();
    if((spectralMaskDragging_ || spectralMaskSelecting_) && !playing_ && !paused_ && !recorder_ && !midiTake_ && !pluginTake_ && !keyInput)frameSnapshot=false;
    const bool otherMouse = g().down(1) || g().down(2) || g().pressed(1) || g().pressed(2) || g().released(1) || g().released(2);
    // Roll wheel navigation changes projection only, not the document. Do not
    // clone every note for a zoom/scroll frame. Editing controls, playback,
    // captures and popups retain the normal transaction path.
    if(!playing_ && !enginePreviewing_ && !recorder_ && !midiTake_ && !pluginTake_ && !exportFuture_.valid() &&
       !dragging_ && !clipDragging_ && !rangeDragging_ && !velocityDragging_ && !automationDragging_ && !mixBefore_ &&
       rollWin_.open && rollDropRect_.contains(g().mouse()) && g().isWindowFront("roll") && !g().modalOpen() &&
       !(g().ctrl() && g().alt()) && g().wheelOnlyInput())frameSnapshot=false;
    // A stopped note drag already owns its start snapshot and commits on release.
    if(dragging_ && !playing_ && !paused_ && (!enginePreviewing_ || (channelIndex_<document_.channels.size() && !isPluginKind(document_.channels[channelIndex_].kind))) && !recorder_ && !midiTake_ && !pluginTake_ && !exportFuture_.valid() && !clipDragging_ && !rangeDragging_ && !velocityDragging_ && !automationDragging_ && !mixBefore_ && !keyInput && !otherMouse && g().typed().empty() && g().wheel().y==0 && g().wheel().x==0)frameSnapshot=false;
    // These gestures already own their undo snapshot. A stopped drag needs no
    // per-frame copy of all patterns, sample metadata and plugin state.
    if((automationDragging_ || pointerEditBefore_) && g().down(0) && !keyInput && !otherMouse &&
       !playing_ && !paused_ && !rollPreview_ && !enginePreviewing_ && !recordingOwnsTimeline() &&
       !exportFuture_.valid() && !mixBefore_ && g().typed().empty() && g().wheel().x==0 && g().wheel().y==0)
        frameSnapshot=false;
    Document before;
    if(frameSnapshot)before=document_;
    else {before.bpm=document_.bpm;before.referenceHz=document_.referenceHz;}
    const bool wasDragging = dragging_ || clipDragging_ || rangeDragging_ || velocityDragging_ || automationDragging_;
    editCommitted_ = false;
    rackMidiRows_.assign(document_.channels.size(), {});
    rackMidiDropRect_ = {};
    trackDropRects_.assign(document_.channels.size(), {});
    playlistTrackDropRects_.assign(document_.channels.size(), {});
    rollInstrumentDropRect_ = rollDropRect_ = playlistDropRect_ = {};
    for (auto &[id, settings] : channelSettingsWindows_) settings.drop = {};

    const auto &t = g().theme();
    const float width = g().width(), height = g().height();
    const auto surface = [&](std::string_view name, gui::Rect area, auto native) {
        gui.baseSurface = name;
        if (!gui.surfaceHook || !gui.surfaceHook(name, area, true)) native(area);
        if (gui.surfaceHook) gui.surfaceHook(name, area, false);
        gui.baseSurface = {};
    };
    guide_.layer = nullptr;
    guide_.rollCue = RollCue::None;
    guide_.embedded = guide_.popupCue = false;
    guide_.markerPrompt = nullptr;
    guide_.target = {};
    guide_.launcher = {};
    if(guide_.open)guidePrepare();
    surface("app.menu", {0, 0, width, 24}, [&](gui::Rect r) { menuBar(r); });
    const float toolbarHeight=width<compactToolbarWidth_?104.f:54.f;
    surface("app.toolbar", {0, 24, width, toolbarHeight}, [&](gui::Rect r) { toolbar(r); });
    surface("app.status", {0, height - 22, width, 22}, [&](gui::Rect r) { statusBar(r); });
    const float workspaceTop=24+toolbarHeight;
    gui::Rect main{0, workspaceTop, width, std::max(40.f, height - workspaceTop - 22)};
    if (resetWindowLayout_) browserWidth_ = defaultBrowserWidth_;
    if (browserVisible_) {
        const float maxBrowserWidth=std::max(170.f,width*.45f);
        browserWidth_=std::clamp(browserWidth_,170.f,maxBrowserWidth);
        const gui::Rect splitter{main.x+browserWidth_,main.y,4,main.h};
        const auto press = g().behavior(g().id("browser-splitter"), splitter);
        if(press.pressed)browserResizeStart_=browserWidth_;
        if(press.held)browserWidth_=std::clamp(std::round(browserResizeStart_+g().mouse().x-g().pressPosition().x),170.f,maxBrowserWidth);
        if(press.hovered || press.held)g().setCursor(gui::Cursor::ResizeH);
        surface("app.browser", {main.x,main.y,browserWidth_,main.h}, [&](gui::Rect r) { browser(r); });
        g().dl().fill({main.x+browserWidth_,main.y,4,main.h},press.hovered || press.held?t.border:t.toolbarLine);
        main = main.cutLeft(browserWidth_ + 4);
    }
    workspace_ = main;
    surface("app.desktop", workspace_, [&](gui::Rect) {
    g().dl().fill(workspace_, t.desktop);
    gui::drawSkin(g().dl(), workspace_, t, gui::SkinSurface::Desktop);
    g().drawDesktopBubbles(workspace_);
    for (float x = workspace_.x + 24; x < workspace_.right(); x += 24)
        g().dl().vline(std::floor(x), workspace_.y, workspace_.bottom(), t.desktopLine);
    for (float y = workspace_.y + 24; y < workspace_.bottom(); y += 24)
        g().dl().hline(workspace_.x, workspace_.right(), std::floor(y), t.desktopLine);
    });
    layoutWindows(resetWindowLayout_);
    resetWindowLayout_ = false;
    playlist();
    audioClipEditPanel();
    channelRack();
    if (!document_.channels.empty()) {
        channelSettingsPanel();
        typingPianoKeyboard();
        roll();
        if(fjsDraft_)fjsDialog();
        adaptivePanel();
        noteInspectorPanel();
        midiEventPanel();
    }
    mixerPanel();
    if (!channelSettingsBeforeLoad_.empty()) {
        const auto panel=channelSettingsWindows_.find(channelSettingsBeforeLoad_);
        if (panel!=channelSettingsWindows_.end() && panel->second.open)
            gui.bringToFront(channelSettingsKey(panel->first));
        channelSettingsBeforeLoad_.clear();
    }
    builtinEffectsPanel();
    tuningPanel();
    tempoPanel();
    // Either the playlist or the floating tempo editor owns the canvas.
    // Commit after both have had a chance to read the final pointer position.
    if (!g().down(0)) finishAutomationDrag();
    tempoToolsPanels();
    scorePreviewPanel();
    if (extensions_ && extensions_->active()) extensions_->drawPanels(gui);
    basicSettingsPanel();
    audioSettingsPanel();
    midiPanel();
    inputMonitoringPanel();
    latencyCalibrationPanel();
    recordingPanel();
    compPanel();
    if (!document_.channels.empty()) {
        quantizePanel();
        pianoToolsPanel();
        transposePanel();
        velocityAdjustPanel();
        noteTimeTransformPanel();
        expressionEditorPanel();
    }
    oscilloscopePanel();
    spectrumPanel();
    pluginPitchTestPanel();
    resourcePanel();
    recordingRecoveryPanel();
    exportPanel();
    if (!document_.channels.empty()) midiRecordingPanel();
    markerEditorPanel();
    channelRenamePanel();
    rollKeyLabelPanel();
    keyboardConfigPanel();
    rackPatternNamePanel();
    rackPatternDeletePanel();
    batchDeletePanel();
    rackGroupPanel();
    midiImportPanel();
    automationClipEditPanel();
    automationValueEditPanel();
    arrangementEditPanels();
    browserDialogs();
    customTimeGridPanel();
    shortcutHelpPanel();
    guidePanel();
    projectGuardPanel();
    fileDialogPanel();
    if (!rendering && !audioExportActive()) shortcuts();
    if(markerDrag_ && (g().modalOpen() || !g().isActive(markerDrag_->widget) ||
        !(markerDrag_->roll ? rollWin_.open : playlistWin_.open)))cancelMarkerDrag();
    if(typingPianoKey_ != gui::Key::None && !typingPianoAvailable()) {
        keyboardOff();
        g().requestRedraw();
    }
    if (g().modalOpen() || !rollWin_.open) rollViewDrag_.reset();
    if (g().modalOpen() || !playlistWin_.open) playlistViewDrag_.reset();
    if (rollViewDrag_) g().setCursor(rollViewDrag_->cursor());
    else if (playlistViewDrag_) g().setCursor(playlistViewDrag_->cursor());

    // Explicit transactions already refreshed the saved baseline. Reuse the
    // remaining frame comparison for generic edits instead of scanning twice.
    bool frameChanged = frameSnapshot && !editCommitted_ && !(before == document_);
    if (frameChanged) refreshSaveState();
    if (!dragging_ && !clipDragging_ && !rangeDragging_ && !velocityDragging_ &&
        !automationDragging_ && !wasDragging && !expressionBefore_) {
        const bool pointerHeld = !g().focusLost() && (g().down(0) || g().down(1) || g().down(2));
        // Generic controls mutate their values each frame. Keep the first
        // snapshot until the gesture ends, just like the dedicated note drags.
        if (frameChanged && !mixEdited_ && pointerHeld && !pointerEditBefore_)
            pointerEditBefore_.emplace(std::move(before));
        if(pointerEditBefore_ && rollPreview_ && auditionGraph_ && !patternLoopEdit_ && !recordingOwnsTimeline())
            trySoundFontTone(auditionEngine_,auditionGraph_->score,*pointerEditBefore_,document_,true);
        if (pointerEditBefore_ && !pointerHeld) {
            auto gestureBefore = std::move(*pointerEditBefore_);
            pointerEditBefore_.reset();
            changed(std::move(gestureBefore));
            frameChanged = false;
        }
        if (!pointerEditBefore_ && !midiTake_ && !recordingOpen_ && !g().keyboardCaptured() && !g().modalOpen()) {
            if (g().key(gui::Key::Z, gui::ModCtrl)) {
                restoreHistory(false);
                frameChanged = false; // restoreHistory owns this edit and its dirty state.
            } else if (g().key(gui::Key::Z, gui::ModCtrl | gui::ModShift) || g().key(gui::Key::Y, gui::ModCtrl)) {
                restoreHistory(true);
                frameChanged = false;
            }
        }
        if (frameChanged && !pointerEditBefore_ && !mixEdited_ && !editCommitted_)
            changed(before);
        if (mixEdited_){
            const auto result=tryApplyMixEdit(document_,mixBefore_,[&](const Document &value){
                engine_.updateMix(value);
                if(rollPreview_ && auditionGraph_)auditionEngine_.updateMix(value);
            });
            if(!result.applied){
                mixEdited_=false;editCommitted_=true;
                // End the failed gesture: held-pointer motion must not retry
                // the rolled-back edit or create a second history transaction.
                g().clearActive();
                if(result.needsStop){stop();engine_.releasePrepared();preparedDocument_.reset();}
                refreshSaveState();status_=L("Mixer change could not be applied.");status_+=" ";status_+=result.reason.data();
                if(result.needsStop){status_+=" ";status_+=L("Playback stopped; prepare the project again.");}
            }
        }
        if (mixBefore_ && !g().anyActive()) {
            history_.commit(*mixBefore_, document_);
            historyFollowLatest_=true;
            extensionEvent("project.changed");
            mixBefore_.reset();
            try {
                recoveryWriter_.submit(document_, storageDirectory(StorageLocation::Recovery) / "recovery.cwv");
            } catch (const std::exception &e) {
                status_ = e.what();
            }
        }
    }
    // Preview the latest gesture value without creating undo or recovery
    // entries. Allow the compiler to finish before submitting another value:
    // cancelling it on every mouse move can starve a large score indefinitely.
    const bool adjusting=automationDragging_ || pointerEditBefore_.has_value();
    if(playing_ && preparedDocument_ && !recordingOwnsTimeline() && !playlistLoopPreview_ &&
       !pluginLoopPreview_ && !timedPlayback_ && !pendingMidiLoopPublication_){
        const auto now=std::chrono::steady_clock::now();
        if(adjusting && !playbackCompileTicket_ && !playbackReady_ && !playbackRecompilePending_ &&
           !pendingSourceReplay_ && !engine_.playbackUpdatePending() &&
           now-lastParameterPreview_>=std::chrono::milliseconds(32)){
            const auto &current=*preparedDocument_;
            const bool parameters=current.bpm!=document_.bpm || current.tempo!=document_.tempo ||
                current.automation!=document_.automation ||
                (current.channels.size()==document_.channels.size() &&
                 !std::ranges::equal(current.channels,document_.channels,[](const Channel &a,const Channel &b){
                     if(b.kind=="sf2")return a.sf2Tone==b.sf2Tone;
                     return b.kind!="sampler" || a.sampler==b.sampler;
                 }));
            if(parameters && compatiblePlaybackUpdate(current,document_,true)){
                lastParameterPreview_=now;
                updatePlaybackAfterEdit(current,true);
            }
        }else if(!adjusting && !editCommitted_ && lastParameterPreview_!=std::chrono::steady_clock::time_point{}){
            // Returning to the gesture's start creates no history entry, but a
            // previously previewed intermediate value can still be in flight.
            if(*preparedDocument_!=document_ || playbackCompileTicket_ || pendingSourceReplay_ || engine_.playbackUpdatePending())
                updatePlaybackAfterEdit(*preparedDocument_,true);
        }
    }
    if(!adjusting)lastParameterPreview_={};
    // Platform drops use this frame's final layer geometry. Process them
    // after the frame's edit transaction so each import owns its undo entry.
    if(!rendering && !audioExportActive() && !g().drops().empty()){
        dropFiles(g().drops());
        g().requestRedraw(0);
    }
    if (extensions_ && extensions_->active()) {
        const bool running = playing_ || (rollPreview_ && auditioning_);
        if (running != extensionTransportPlaying_ || patternTransport_ != extensionTransportPattern_) {
            extensions_->event("transport.changed", {{"playing", running}, {"mode", patternTransport_ ? "pattern" : "song"}});
            extensionTransportPlaying_ = running;
            extensionTransportPattern_ = patternTransport_;
        }
        extensions_->dispatch(gui);
    }
    if (extensions_) extensions_->advanceLoading(gui);
    if(exportCapture_ || (freezeWorkspace && audioExportActive()))
        exportBackdrop_={gui.snapshotWorkspace(),gui.width(),gui.height(),bool(exportCapture_)};
    audioExportModal();
    if(!rollPitchLinkGesture_.previewVisible)rollPitchLinkGesture_.previewHz=0.;
    else if(linkPreviewId_ && (!previewOpen_.heldChannel.empty() || !keyboardSf2PendingChannel_.empty()))
        pollKeyboardSf2();
    if(linkPreviewId_ && linkPreviewId_==keyboardId_) {
        if(!rollPitchLinkGesture_.previewVisible)keyboardOff();
        else if(keyboardSf2PendingChannel_.empty() && previewOpen_.heldChannel.empty()) {
            // Count the gate from note-on, excluding a cold SoundFont or device start.
            if(!linkPreviewUntil_)linkPreviewUntil_=gui.time()+.36;
            gui.requestRedraw(linkPreviewUntil_-gui.time());
        }
    }
    if(audioGraphEdit_ && audioGraphEdit_->backdrop.empty()){
        audioGraphEdit_->backdrop=gui.snapshotWorkspace();
        gui.requestRedraw(0);
    }
    if (animating())
        g().requestRedraw(playing_ || rollPreview_ || recorder_ || midiTake_ ? 1. / 30 : .1);
}
} // namespace cw
