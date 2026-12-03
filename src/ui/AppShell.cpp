// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "ui/AppShell.h"
#include "ui/MixEditCommit.h"
#include "core/AssetLibrary.h"
#include "core/ChannelEdit.h"
#include "core/PatternClone.h"
#include "core/Paths.h"
#include "instruments/BuiltinFactory.h"
#include "instruments/sampler/SampleAsset.h"
#include "platform/Process.h"
#include "plugins/PluginHost.h"
#include "plugins/RemoteInstrument.h"
#include "project/Export.h"
#include "project/ProjectIO.h"
#include <algorithm>
#include <bit>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <fstream>
namespace cw {
namespace {
bool isProjectDrop(std::string_view path) {
    constexpr std::string_view extension = ".cwv";
    return path.size() > extension.size() &&
        std::equal(extension.begin(), extension.end(), path.end() - extension.size(),
                   [](char expected, unsigned char actual) { return expected == std::tolower(actual); });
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
}

bool AppShell::differsOnlyByPluginRoutes(const Document &prepared, const Document &draft) {
    if (prepared.channels.size() != draft.channels.size() || prepared.mixer.size() != draft.mixer.size())
        return false;
    auto normalized = draft;
    for (std::size_t i = 0; i < prepared.channels.size(); ++i) {
        const auto &before = prepared.channels[i];
        auto &channel = normalized.channels[i];
        if(before.kind!="clap" && before.kind!="vst3")continue;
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
AppShell::AppShell(std::filesystem::path base, std::filesystem::path user, bool enableDevice)
    : base_(std::move(base)), user_(std::move(user)) {
    headlessAudio_ = !enableDevice;
    std::filesystem::create_directories(user_);
    std::ifstream prefs(user_ / "preferences.txt");
    std::string language, theme;
    prefs >> language >> theme;
    language_ = language == "en" ? Language::English : Language::Chinese;
    light_ = theme == "light";
    if (!enableDevice) {
        document_ = demoDocument();
        playlistVisible_ = false;
    }
    std::string folder;
    std::getline(prefs, folder);
    std::getline(prefs, folder);
    browserDirectory_ = folder.empty() ? base_ / "resources/soundfonts" : pathFromUtf8(folder);
    if (!std::filesystem::is_directory(browserDirectory_))
        browserDirectory_ = base_ / "resources";
    refreshBrowser();
    applyTheme();
    std::vector<std::filesystem::path> licenses{base_ / "LICENSE"};
    if (std::filesystem::is_directory(base_ / "LICENSES"))
        for (const auto &entry : std::filesystem::recursive_directory_iterator(base_ / "LICENSES"))
            if (entry.is_regular_file())
                licenses.push_back(entry.path());
    licenses.push_back(base_ / "resources/soundfonts/CC0-1.0.txt");
    std::sort(licenses.begin(), licenses.end());
    for (const auto &path : licenses) {
        std::ifstream file(path);
        if (file)
            licenseTexts_.emplace_back(pathToUtf8(path.lexically_relative(base_)),
                                       std::string(std::istreambuf_iterator<char>(file), {}));
    }

    projectPath_ = pathToUtf8(user_ / "Untitled.cwv");
        sfPath_ = pathToUtf8(base_ / document_.channels[0].asset);
    loadAudioSettings();
    try{if(std::filesystem::exists(user_/"recording-latency.json"))latencyProfiles_=loadLatencyProfiles(user_/"recording-latency.json");}catch(const std::exception &e){latencyError_=e.what();}
    if (enableDevice) {
        try {
            device_ = std::make_unique<MiniaudioBackend>(engine_, audioSettings_);
        } catch (const std::exception &e) {
            status_ = L(e.what());
        }
    }
    if (enableDevice && std::filesystem::exists(user_ / "recovery.cwv")) {
        try {
            document_ = loadProject(user_ / "recovery.cwv");
            sfPath_ = pathToUtf8(sf2Path());
            status_ = "Recovered previous session. Save a named project.";
        } catch (const std::exception &e) {
            status_ = e.what();
        }
    }
    if(enableDevice){refreshResources(true);refreshRecordingRecovery(true);}
}
void AppShell::configureUi(Language language, bool light, bool persist) {
    language_ = language;
    light_ = light;
    applyTheme();
    if (persist)
        savePreferences();
}
void AppShell::savePreferences() {
    std::ofstream file(user_ / "preferences.txt");
    file << (language_ == Language::English ? "en" : "zh") << "\n"
         << (light_ ? "light" : "dark") << "\n"
         << pathToUtf8(browserDirectory_) << "\n";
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
void AppShell::dropFile(const char *text, float x, float y, std::optional<bool> altAtDrop) {
    if (!text)
        return;
    const gui::Vec2 point{x, y};
    const auto layer = g_ ? g().fileDropLayerAt(point) : std::nullopt;
    if (midiTake_ || recordingOpen_ || recorder_ || recordingFuture_.valid()) {
        status_ = L("Finish recording before importing files.");
        return;
    }
    auto path = pathFromUtf8(text);
    if (layer && *layer == g().id("channel-settings")) {
        if (!channelSettingsDropRect_.contains(point)) return;
        if (assetKind(path).empty() || !std::filesystem::is_regular_file(path)) {
            status_ = L("Select an existing WAV or SF2 file");
            return;
        }
        if (pluginTake_ || exportFuture_.valid()) {
            status_ = L("Finish recording or export before replacing an instrument.");
            return;
        }
        const auto channel = std::ranges::find(document_.channels, channelSettingsDropId_, &Channel::id);
        if (channel != document_.channels.end())
            useAsset(path, std::size_t(channel - document_.channels.begin()));
        return;
    }
    if(path.extension()==L".scl" || path.extension()==L".SCL" || path.extension()==L".kbm" || path.extension()==L".KBM") {
        try { importTuningFile(path); } catch(const std::exception &e) { status_=L(e.what()); }
        return;
    }
    if (path.extension() == L".vst3" || path.extension() == L".clap") {
        try {
            addPluginFromPath(path);
        } catch (const std::exception &e) {
            status_ = e.what();
        }
        return;
    }
    if (std::filesystem::is_directory(path)) {
        browserDirectory_ = path;
        refreshBrowser();
        browserTab_ = 1;
        return;
    }
    if (layer && *layer == g().id("playlist") && playlistDropRect_.contains(x, y)) {
        try {
            importAudioClip(path,playlistBeatAt(x,altAtDrop),0);
        } catch (const std::exception &e) {
            status_ = e.what();
        }
        return;
    }
    useAsset(path, layer ? instrumentDropTrack(*layer, point) : std::nullopt);
}
void AppShell::dropFiles(std::span<const gui::FileDrop> drops) {
    while(!drops.empty()){
        const auto &first=drops.front();
        std::size_t count=1;
        if(first.batch)while(count<drops.size() && drops[count].batch==first.batch)++count;
        const auto group=drops.first(count);
        drops=drops.subspan(count);
        const auto layer=g().fileDropLayerAt(first.point);
        if (!layer) continue;
        const bool onSettings = *layer == g().id("channel-settings");
        if (onSettings && !channelSettingsDropRect_.contains(first.point)) continue;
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
        if (onSettings || instrumentDropTrack(*layer, first.point)) {
            status_ = L("Drop one instrument file at a time.");
            continue;
        }
        try {
            if (midiTake_ || recordingOpen_ || recorder_ || recordingFuture_.valid())
                throw std::runtime_error("Finish recording before importing files.");
            const bool onPlaylist = *layer == g().id("playlist") && playlistDropRect_.contains(first.point);
            std::vector<std::filesystem::path> paths;
            paths.reserve(group.size());
            for (const auto &drop : group) {
                auto path = pathFromUtf8(drop.path);
                if (onPlaylist && assetKind(path) != "sampler")
                    throw std::runtime_error("Drop only audio files together onto the Playlist.");
                paths.push_back(std::move(path));
            }
            if (onPlaylist) {
                importAudioClips(paths,playlistBeatAt(first.point.x,first.altAtDrop));
            } else {
                const auto before = document_;
                channelIndex_ = appendAssets(document_, paths);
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
    midiInputHistoryEnabled_=false;
    if(compCancel_)compCancel_->store(true);if(compWaveCancel_)compWaveCancel_->store(true);
    if(compFuture_.valid())compFuture_.wait();if(compWaveFuture_.valid())compWaveFuture_.wait();
    if(recordingRecoveryCancel_)recordingRecoveryCancel_->store(true);
    if(recordingRecoveryFuture_.valid())recordingRecoveryFuture_.wait();
    if(waveformCancel_)waveformCancel_->store(true);
    if(waveformFuture_.valid())waveformFuture_.wait();
    if(resourceCancel_)resourceCancel_->store(true);
    if(resourceFuture_.valid())resourceFuture_.wait();
    spectralCancel_.store(true);
    midiInput_.reset();
    exportCancel_ = true;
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
}
std::filesystem::path AppShell::sf2Path() const {
    auto path = cw::pathFromUtf8(
        document_.channels[std::min(channelIndex_, document_.channels.size() - 1)].asset);
    return path.is_absolute() ? path : base_ / path;
}
void AppShell::deleteInstrumentTrack(std::size_t index) {
    if(index>=document_.channels.size() || document_.channels.size()<2 || recorder_ || midiTake_ || pluginTake_ || exportFuture_.valid())return;
    stop();
    try { engine_.captureStates(document_); auditionEngine_.captureStates(document_); }
    catch(const std::exception &error){status_=error.what();return;}
    const auto before=document_;
    const auto id=document_.channels[index].id;
    if(!removeInstrumentChannel(document_,id))return;
    channelIndex_=std::min(index,document_.channels.size()-1);
    selected_.clear();noteSelection_.clear();sfPath_ = pathToUtf8(sf2Path());
    engine_.releasePrepared();auditionEngine_.releasePrepared();preparedDocument_.reset();
    changed(before);status_="Instrument track deleted; Ctrl+Z restores it.";
}
void AppShell::stop(std::uint64_t *stoppedFrame, StopReason reason,std::vector<ProgramRestartEdits> *restartEdits) {
    if(pendingProgramSelection_)pendingProgramSelection_->job->cancel();
    if (recorder_) { finishRecording(); return; }
    if (midiTake_) { finishMidiRecording(true); return; }
    const bool wasActive=playing_ || paused_ || enginePreviewing_;
    const bool wasAuditioning=auditioning_;
    const auto previousStatus=status_;
    cancelPlaybackCompilation(true);
    releaseMidiNotes();
    if (device_ && !device_->stop()){
        device_.reset();inputSession_=false; // Uninit joins a failed callback before reset mutates DSP.
        status_="Audio stop failed; check device connection.";
    }
    if(!engine_.settleEffectControlEdit(true))status_="Pending mixer parameter was rejected by the plugin.";
    if (auditionDevice_ && !auditionDevice_->stop()){
        auditionDevice_.reset();status_="Audio stop failed; check device connection.";
    }
    cancelLatencyCalibration();
    settleStoppedPlaybackPublication();
    if(timedPlayback_){engine_.mainThreadTick();settleTimedPlayback(false);}
    keyboardOff();
    auditioning_ = false;
    auditionChannel_.clear();
    paused_ = false;
    enginePreviewing_ = false;
    finishPluginAutomationTake(true);
    clearPluginLoopPreviewStopped();
    clearPlaylistLoopPreviewStopped();
    const bool unapplied=engine_.hasUnappliedPlaybackUpdate();
    const bool sourceChange=preparedDocument_ && compatiblePlaybackUpdate(*preparedDocument_,document_,true) && !compatiblePlaybackDocuments(*preparedDocument_,document_);
    // A clock-rejected/deferred edit no longer occupies the engine queue, but
    // Play will still rebuild from the desired document. Preserve live native
    // edits before that rebuild just as for a still-queued update.
    const bool dirtyDraft=pluginStateUnsaved_ && preparedDocument_ && *preparedDocument_!=document_;
    const bool retainStates=wasActive && (sourceChange || dirtyDraft || (unapplied && (engine_.hasUnappliedPlaybackUpdate(true) || pluginStateUnsaved_)));
    // Restart captures state and remaps routes in one transaction below the
    // transport layer. Capturing here first would leave the draft state out of
    // sync with the stopped graph before that transaction can identify it.
    if(reason==StopReason::Normal && preparedDocument_ && retainStates){
        try{engine_.captureUnchangedStates(document_,*preparedDocument_);}catch(const std::exception &e){pluginStateUnsaved_=true;playbackCompileError_=e.what();status_="Plugin state capture failed. Edits retained; retry Save.";}
    }
    if(quiescingPluginRestart_ || deferredPluginRestarts_){
        auto requests=std::exchange(quiescingPluginRestart_,{});
        quiescingInsertRequiresChange_=false;
        quiescingInsertSnapshot_.clear();
        requests.merge(std::exchange(deferredPluginRestarts_,{}));
        if(reason==StopReason::Normal){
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
    if(unapplied || engine_.effectReplacementPending() || engine_.programOriginRestartPending())preparedDocument_.reset();
    liveSourceRestartPending_=false;
    sourceHandoffQueued_=false;
    if(stoppedFrame)*stoppedFrame=engine_.position();
    if(restartEdits)*restartEdits=engine_.captureProgramRestartEdits();
    engine_.reset();
    preserveRetiredSourceStates();
    playing_ = false;inputRunning_=false;
    // Stop is also used internally by save/import/error recovery. Replace only
    // transport feedback, and never hide an error produced while stopping.
    if((wasActive || wasAuditioning) && status_==previousStatus &&
       (previousStatus.starts_with("Playing.") || previousStatus=="Paused at the current position." || previousStatus=="Previewing sample; project notes unchanged."))
        status_="Stopped. Space plays from the selected position.";
}
void AppShell::pause() {
    if (recorder_) { finishRecording(); return; }
    if (midiTake_) { finishMidiRecording(true); return; }
    if (!playing_)
        return;
    cancelPlaybackCompilation(true);
    keyboardOff();
    releaseMidiNotes();
    const auto pausedRate=device_?device_->sampleRate():48000;
    const bool stopped=!device_ || device_->stop();
    if(!stopped){device_.reset();inputSession_=inputRunning_=enginePreviewing_=false;}
    const bool effectControlSettled=engine_.settleEffectControlEdit(true);
    settleStoppedPlaybackPublication();
    if(timedPlayback_){engine_.mainThreadTick();settleTimedPlayback(false);}
    seekBeat_=TempoMap(renderedTimeline()).beatAt(double(engine_.position())/pausedRate);
    finishPluginAutomationTake(true);
    clearPluginLoopPreviewStopped();
    clearPlaylistLoopPreviewStopped();
    playing_ = false;
    paused_ = true;
    if(stopped && inputSession_){
        engine_.setInputOnly(true);
        if(device_)device_->start();
        enginePreviewing_=true;inputRunning_=true;
    }
    status_ = stopped ? "Paused at the current position." : "Audio stop failed; check device connection.";
    if(stopped && !effectControlSettled)status_="Pending mixer parameter was rejected by the plugin.";
}
void AppShell::stopAtPlaybackAnchor() {
    if (latencyProbe_) {
        stopLatencyCalibration();
        return;
    }
    const bool monitor = inputSession_ && !recorder_;
    stop();
    if (playbackAnchor_) {
        seekBeat_ = *playbackAnchor_;
        restartResumePoint_.reset();
    }
    if (monitor)try {startInputSession(nullptr, false);} catch(const std::exception &e) {inputError_ = e.what();}
}
void AppShell::toggleTransport() {
    if (recorder_) { finishRecording(); return; }
    if (playing_)
        stopAtPlaybackAnchor();
    else
        play();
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
void AppShell::rememberStoppedPlayback(std::uint64_t frame,double rate,const Document &rendered) {
    // A draft tempo must not reinterpret the stopped graph's sample position.
    const TempoMap tempo(rendered);
    seekBeat_=tempo.beatAt(double(frame)/rate);
    restartResumePoint_.reset();
    if(rendered.bpm==document_.bpm && rendered.tempo==document_.tempo)
        restartResumePoint_=RestartResumePoint{frame,rate,seekBeat_,tempo.secondsAt(seekBeat_)};
}
void AppShell::prepareMainAudio(double rate,std::uint32_t bridgeFrames){
    engine_.prepare(document_,base_,rate,false,pluginWorkerExecutable(),bridgeFrames,
                    protectDirectVst3Playback_,directVst3ProtectionFrames_,/*deferDirectVst3RestartOpening=*/true);
    preparedDocument_=std::make_shared<const Document>(document_);
}
void AppShell::play(int countInBars,std::span<const ProgramRestartEdits> restartEdits) {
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
        if(device_ && !device_->stop())throw std::runtime_error("Audio stop failed; check device connection.");
        engine_.setInputOnly(false);
        releaseMidiNotes();
        keyboardOff();
        engine_.setMetronome(metronome_);
        auto meter=meterAt(document_,TempoMap(document_).beatAt(double(engine_.position())/(device_?device_->sampleRate():48000)));
        engine_.beginCountIn(countInBars,meter.numerator,meter.denominator);
        if (device_)
            device_->start();
        playing_ = true;inputRunning_=inputSession_;enginePreviewing_=false;
        paused_ = false;
        restartResumePoint_.reset();
        status_ = playingStatus();
        return;
    }
    stop();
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
    const bool plugin=source.kind=="clap" || source.kind=="vst3";
    // A disconnected plugin can keep previous MIDI controls on a private receiver.
    const bool controlHistory=plugin && !midiInput_ &&
        (!pluginInputDeviceHistory(midiControlInput_,midiInputOwner(source.id)).empty() ||
         midiInputHistory_.get(source,base_,midiControlInput_.generation()));
    const bool freshGraph=!preparedDocument_ || !(*preparedDocument_ == document_);
    engine_.setDirectVst3ShadowCover(coverDirectVst3OpeningRestarts_ &&
        !isolatePlugins_ && !protectDirectVst3Playback_ && !countInBars && !inputSession_ &&
        !midiInput_ && !controlHistory && restartEdits.empty(),/*extend=*/true);
    engine_.setLoop(loop_);
    if(freshGraph)prepareMainAudio(rate,device_?device_->pluginBridgeFrames():512);
    engine_.setLoop(loop_);
    engine_.seek(frame,device_?device_->playbackServiceFrames():audioSettings_.bufferFrames);
    engine_.restoreProgramRestartEdits(restartEdits);
    if(midiInput_ || !plugin || controlHistory)primeMidiControls(engine_,channelIndex_);
    engine_.setMetronome(metronome_);
    auto meter=meterAt(document_,tempo.beatAt(double(engine_.position())/rate));
    engine_.beginCountIn(countInBars,meter.numerator,meter.denominator);
    if (device_)
        device_->start();
    playing_ = true;inputRunning_=inputSession_;pluginFailure_=false;
    restartResumePoint_.reset();
    status_ = playingStatus();
}
void AppShell::ensurePluginPreview() {
    if (latencyProbe_)
        throw std::runtime_error(L("Finish latency calibration first"));
    if (playing_ || enginePreviewing_)
        return;
    stop();
    if (!device_ && !headlessAudio_)
        throw std::runtime_error("No audio device");
    if (!preparedDocument_ || !(*preparedDocument_ == document_))
        prepareMainAudio(device_?device_->sampleRate():48000,device_?device_->pluginBridgeFrames():512);
    engine_.setAuditionOnly(true);
    primeMidiControls(engine_,channelIndex_);
    enginePreviewing_ = true;inputRunning_=inputSession_;
    if (device_)
        device_->start();
}
void AppShell::requestProjectAction(ProjectAction action, const std::filesystem::path &path) {
    if (pendingProjectAction_ != ProjectAction::None) return;
    if (recordingOwnsTimeline() || exportFuture_.valid()) {
        status_ = "Finish recording or export before replacing or closing the project.";
        return;
    }
    applyQueuedRecordingLoopRange();
    if (engine_.takePluginStateDirty()) pluginStateUnsaved_ = true;
    if (auditionEngine_.takePluginStateDirty()) pluginStateUnsaved_ = true;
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
        } catch (const std::exception &e) {
            status_ = std::string(L("Cannot open project:")) + " " + e.what();
            resolveProjectAction(SaveChoice::Cancel);
            return;
        }
    }
    if(action!=ProjectAction::None){spectralMaskPreviewPending_=false;spectralMaskOpen_=false;spectralMaskWork_.reset();spectralMaskId_.clear();spectralMaskDragging_=spectralMaskSelecting_=false;spectralMaskGesture_.reset();}
    if (action == ProjectAction::None) return;
    if (action == ProjectAction::Close) {closeApproved_ = true;}
    else {
        // Prepare replacement first: a failed read must leave the current project intact.
        auto next = opened ? std::move(*opened) :
                    action == ProjectAction::Demo ? demoDocument() : Document{};
        stop();midiInputHistory_.clear();if(!++midiInputProject_)midiInputProject_=1;document_ = std::move(next);pluginFailure_=false;
        midiEventDraft_.reset();midiEventSelected_.clear();midiEventError_.clear();midiEventPage_=0;
        restartResumePoint_.reset();
        engine_.takePluginStateDirty();auditionEngine_.takePluginStateDirty();
        pluginStateUnsaved_ = false;
        if (action == ProjectAction::Open) {
            savedDocument_ = document_;documentUnsaved_ = false;
            projectPath_ = pathToUtf8(pendingProjectPath_);
        } else {
            savedDocument_.reset();documentUnsaved_ = true;
            projectPath_ = pathToUtf8(user_ / "Untitled.cwv");
        }
        nextRecordingLoopRange_.reset();nextRecordingLoopEditor_.reset();rangeDragging_=false;
        history_ = History{};mixBefore_.reset();mixEdited_ = false;editCommitted_ = true;
        preparedDocument_.reset();clipSelection_.clear();automationPoint_.clear();
        channelIndex_ = patternIndex_ = 0;noteSelection_.clear();selected_.clear();seekBeat_ = 0;
        playbackAnchor_.reset();
        if (action == ProjectAction::New) showPlaylist();
        sfPath_ = pathToUtf8(sf2Path());
        refreshResources(true);
    }
    pendingProjectAction_ = ProjectAction::None;pendingProjectPath_.clear();pendingProjectPopup_ = false;
}
void AppShell::resolveProjectAction(SaveChoice choice, const std::filesystem::path &target) {
    if (pendingProjectAction_ == ProjectAction::None) return;
    if (choice == SaveChoice::Cancel) {
        pendingProjectAction_ = ProjectAction::None;pendingProjectPath_.clear();pendingProjectPopup_ = false;return;
    }
    if (choice == SaveChoice::Save) {
        if (target.empty()) {
            // Cancelling Save As keeps the pending action unapproved.
            requestFile(FileDialogKind::ProjectSave, [this](const std::filesystem::path &path) {
                try {saveTo(path);completeProjectAction();} catch (const std::exception &e) {status_ = e.what();}
            });
            return;
        }
        saveTo(target);
    }
    completeProjectAction();
}
void AppShell::saveTo(const std::filesystem::path &path) {
    if(pluginTake_ || pluginLoopPreview_)pause();
    applyQueuedRecordingLoopRange();
    const bool mainDirty = engine_.takePluginStateDirty();
    const bool auditionDirty = auditionEngine_.takePluginStateDirty();
    pluginStateUnsaved_ = pluginStateUnsaved_ || mainDirty || auditionDirty;
    capturePluginStates();
    auto snapshot = document_;
    saveProject(snapshot, path);
    savedDocument_ = std::move(snapshot);
    projectPath_ = pathToUtf8(path);
    documentUnsaved_ = false;
    pluginStateUnsaved_ = false; // Only successful project save clears the notification.
}
void AppShell::capturePluginStates() {
    if(quiescingPluginRestart_ || deferredPluginRestarts_ || engine_.effectReplacementPending() || engine_.effectControlEditPending() ||
       engine_.programOriginRestartPending() || liveSourceRestartPending_)
        throw std::runtime_error("Plugin ports or latency are being rebuilt. Retry saving after the restart.");
    if(latencyProbe_)throw std::runtime_error("Finish latency calibration first");
    if(recorder_)throw std::runtime_error("Stop recording before saving plugin state");
    if(device_ && !device_->stop()){
        device_.reset();inputSession_=inputRunning_=playing_=enginePreviewing_=false;
        throw std::runtime_error("Audio stop failed; check device connection.");
    }
    if(auditionDevice_ && !auditionDevice_->stop()){
        auditionDevice_.reset();auditioning_=false;
        throw std::runtime_error("Audio stop failed; check device connection.");
    }
    try {
        if(auditionEngine_.observePluginRestartRequests())
            throw std::runtime_error("Plugin ports or latency are being rebuilt. Retry saving after the restart.");
        engine_.captureStates(document_,false,nullptr,true);
        auditionEngine_.captureStates(document_,false,nullptr,true);
        if(preparedDocument_ && !playbackCompileTicket_ && !engine_.playbackUpdatePending()){
            auto baseline=std::make_shared<Document>(*preparedDocument_);
            for(std::size_t i=0;i<document_.channels.size();++i)if(engine_.sourceMatches(i,document_.channels[i]))
                for(auto &channel:baseline->channels)if(channel.id==document_.channels[i].id)channel.pluginState=document_.channels[i].pluginState;
            preparedDocument_=std::move(baseline); // Saving live parameters alone must not recreate their instance on the next note edit.
        }
        if (engine_.takePluginStateDirty()) pluginStateUnsaved_ = true;
        if (auditionEngine_.takePluginStateDirty()) pluginStateUnsaved_ = true;
    } catch (...) {
        if ((playing_ || enginePreviewing_) && device_)
            device_->start();
        if (auditioning_ && auditionDevice_)
            auditionDevice_->start();
        throw;
    }
    if ((playing_ || enginePreviewing_) && device_)
        device_->start();
    if (auditioning_ && auditionDevice_)
        auditionDevice_->start();
}
void AppShell::addPluginFromPath(const std::filesystem::path &path) {
    if (path.empty())
        return;
    if (document_.channels.size() >= 32)
        throw std::runtime_error("32 instrument channel limit");
    scanPluginIsolated(path, user_ / "plugin-scan-cache");
    auto plugin = isolatePlugins_ ? makeRemotePlugin(pluginWorkerExecutable(),path,48000,0) : makePlugin(path, 48000, 0, {});
    Channel channel;
    channel.id = newId();
    channel.name = pathToUtf8(path.stem());
    channel.asset = pathToUtf8(path);
    channel.kind = path.extension() == L".clap" ? "clap" : "vst3";
    channel.pluginState = capturePluginState(*plugin);
    channel.mixer = std::min(int(document_.channels.size() + 1), int(document_.mixer.size() - 1));
    stop();
    const auto before=document_;
    document_.channels.push_back(std::move(channel));
    channelIndex_ = document_.channels.size() - 1;
    changed(before);
    // Keep the added channel even if its optional editor is absent or fails.
    try {
        ensurePluginPreview();
        status_=openPluginEditor(engine_.instrument(channelIndex_))
            ? "Plugin added; editor opened."
            : "Plugin added without a native editor; use parameter controls.";
    } catch(const std::exception &e) {
        status_=std::string(L("Plugin added; editor could not be opened:"))+" "+e.what();
    }
}
void AppShell::replacePluginFromPath(const std::filesystem::path &path) {
    if(path.empty())return;
    if(pluginTake_ || recorder_ || midiTake_ || exportFuture_.valid())throw std::runtime_error("Finish recording or export before replacing a plugin.");
    scanPluginIsolated(path,user_/"plugin-scan-cache");
    auto before=document_;auto &channel=document_.channels.at(channelIndex_);
    const auto kind=path.extension()==L".clap"?"clap":"vst3";const auto asset=pathToUtf8(std::filesystem::absolute(path));
    // Port IDs are scoped to one plugin; a different plugin starts with its main channel route.
    if(channel.kind!=kind || channel.asset!=asset){channel.pluginOutputIds.clear();channel.vst3OutputIdentities.clear();channel.pluginOutputRoutes.clear();}
    channel.kind=kind;channel.asset=asset;channel.recordedTakes.reset();
    channel.preset=0;channel.bank=0;channel.pluginState.clear();channel.name=pathToUtf8(path.stem());
    changed(before);status_="Instrument replaced; notes preserved.";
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
bool AppShell::openPluginEditor(IInstrument *plugin) {
    if(!plugin)return false;
    if(!isolatePlugins_)return plugin->showEditor();
    const auto resume=[&]{if(device_ && (playing_ || enginePreviewing_))device_->start();if(auditionDevice_ && auditioning_)auditionDevice_->start();};
    try{
        if(device_ && !device_->stop())throw std::runtime_error("Audio stop failed; check device connection.");
        if(auditionDevice_ && !auditionDevice_->stop())throw std::runtime_error("Audio stop failed; check device connection.");
        const bool opened=plugin->showEditor();resume();return opened;
    }catch(...){resume();throw;}
}
void AppShell::setPlaybackCursor(double beat) {
    if(recordingOwnsTimeline()){status_="Finish the take before seeking.";return;}
    restartResumePoint_.reset();
    const bool monitor=inputSession_ && inputRunning_ && !recorder_;
    bool resume = playing_;
    stop();
    double end = 8;
    for (const auto &c : document_.clips)
        end = std::max(end, c.start.value() + c.length.value());
    seekBeat_ = std::clamp(beat, 0., end);
    playbackAnchor_ = seekBeat_;
    if (resume)
        play();
    else if(monitor)startInputSession(nullptr,false);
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
void AppShell::updatePlaybackAfterEdit(const Document &before,bool retry) {
    if(loopRangeActivation_ && !loopRangeActivation_->targets(document_))clearLoopRangeActivation();
    if(pluginLoopPreview_){if(playing_ || paused_)seekBeat_=playbackBeat();stop();return;}
    if(playing_ && loop_ && preparedDocument_ && !pluginTake_ && !recorder_ && !midiTake_ &&
        !timedPlayback_ && (playlistLoopPreview_ || (!playbackCompileTicket_ && !playbackReady_ && !engine_.playbackUpdatePending()))){
        auto shape=*preparedDocument_;
        shape.clips=document_.clips;
        if(before.clips!=document_.clips)shape.patterns=document_.patterns;
        if(shape==document_ && (playlistLoopPreview_ || preparedDocument_->clips!=document_.clips)){
            if(!playlistLoopPreview_)playlistLoopPreview_=std::make_unique<LoopPlaybackPreview>(engine_,preparedDocument_);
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
            context.prepareLoopActivation=loopRangeActivation_.has_value();
            for(std::size_t i=0;i<document_.channels.size();++i){const auto &channel=document_.channels[i];
                if(!sameInstrumentSource(preparedDocument_->channels[i],channel) && !isBuiltinInstrument(channel))
                    context.nativeSources[i]=nativeSourceStaging_.request(channel,context.sourceRoot,context.rate,context.offline,context.workerExecutable,context.bridgeFrames);
            }
            playbackCompileTicket_=playbackCompiler_.submit(preparedDocument_,std::make_shared<const Document>(document_),context);
            return;
        }catch(const std::exception &e){status_=e.what();}
    }
    if(playing_ || paused_)seekBeat_=playbackBeat();
    stop();
}
void AppShell::changed(const Document &before) {
    midiInputHistory_.prune(before,document_);
    forgetReplacedPluginInputs(before,document_);
    if (before == document_)
        return;
    // Commit the user edit before stopping: stop may append a separate automation take.
    history_.commit(before, document_);
    editCommitted_ = true;
    updatePlaybackAfterEdit(before);
    refreshSaveState();
    try {
        recoveryWriter_.submit(document_, user_ / "recovery.cwv");
        status_ = "Edited; recovery queued.";
    } catch (const std::exception &e) {
        status_ = e.what();
    }
}
void AppShell::changed(Document &&before){
    midiInputHistory_.prune(before,document_);
    forgetReplacedPluginInputs(before,document_);
    // Live playback still needs the original snapshot for its update comparison.
    if(playing_ || paused_ || pluginTake_){changed(static_cast<const Document &>(before));return;}
    if(before==document_)return;
    history_.commit(std::move(before),document_);
    editCommitted_=true;stop();refreshSaveState();
    try{recoveryWriter_.submit(document_,user_/"recovery.cwv");status_="Edited; recovery queued.";}
    catch(const std::exception &e){status_=e.what();}
}
void AppShell::restoreHistory(bool redo) {
    auto before = document_;
    if (!(redo ? history_.redo(document_) : history_.undo(document_)))
        return;
    // Button/menu undo owns its transaction just like keyboard undo. Do not
    // let the generic end-of-frame edit detector commit the restoration and
    // erase the redo stack.
    editCommitted_=true;
    if(before.spectralMasks!=document_.spectralMasks){spectralMaskWork_.reset();spectralMaskGesture_.reset();spectralMaskDragging_=spectralMaskSelecting_=false;spectralMaskPixelsDirty_=true;spectralRenderedStale_=true;spectralMaskRenderChanged_=true;}
    midiInputHistory_.prune(before,document_);
    refreshSaveState();
    updatePlaybackAfterEdit(before);
    patternIndex_ = std::min(patternIndex_, document_.patterns.size() - 1);
    channelIndex_ = std::min(channelIndex_, document_.channels.size() - 1);
    // Stable IDs keep a curve editor attached through Undo/Redo. Drop only
    // selections that no longer exist in the restored pattern/channel.
    auto previousSelection=std::move(noteSelection_);noteSelection_.clear();
    bool selectedExists=selected_.empty();
    if(!previousSelection.empty() || !selectedExists)for(const auto &note:document_.patterns[patternIndex_].notes)if(note.channelId==document_.channels[channelIndex_].id){
        if(previousSelection.contains(note.id))noteSelection_.insert(note.id);
        if(note.id==selected_)selectedExists=true;
    }
    if(!selectedExists)selected_.clear();
    sfPath_ = pathToUtf8(sf2Path());
    try {
        recoveryWriter_.submit(document_, user_ / "recovery.cwv");
        status_ = redo ? "Redo; recovery queued." : "Undo; recovery queued.";
    } catch (const std::exception &error) {
        status_ = error.what();
    }
}
Note *AppShell::selectedNote() {
    if(selected_.empty())return nullptr;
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
    if (g_)
        g_->setTheme(light_ ? gui::lightTheme() : gui::darkTheme());
}
double AppShell::eventWaitSeconds() const {
    // Detect a suspended plugin before waiting for the next normal redraw.
    // Keep fast polling while waiting for the audio owner to acknowledge.
    if(quiescingPluginRestart_ || (playing_ && (deferredPluginRestarts_ || engine_.pluginRestartNeedsService())))return .002;
    return animating()?1.0/60:0.5;
}
bool AppShell::animating() const {
    return playing_ || enginePreviewing_ || recorder_ || midiTake_ || auditioning_ || keyboardId_ ||
           exportFuture_.valid() || recordingFuture_.valid() || spectrumFuture_.valid() || spectralRenderFuture_.valid() ||
           resourceFuture_.valid() || waveformFuture_.valid() || recordingRecoveryFuture_.valid() || latencyFuture_.valid() ||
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
    pollWaveform();
    pollExport();
    pluginMainTasks_.pump();
    if(auto error=recoveryWriter_.takeError();!error.empty())status_="Recovery save failed: "+error;
    patternIndex_ = std::min(patternIndex_, document_.patterns.size() - 1);
    channelIndex_ = std::min(channelIndex_, document_.channels.size() - 1);
    mixEdited_ = false;
    pollPluginProgramSelection();
    midiTick();
    engine_.mainThreadTick();
    if(!engine_.settleEffectControlEdit())status_="Pending mixer parameter was rejected by the plugin.";
    preserveRetiredSourceStates();
    if(engine_.takePreviousSourceError())status_="Outgoing plugin failed; replacement continues.";
    pluginAutomationTick();
    if (engine_.takePluginStateDirty()) pluginStateUnsaved_ = true;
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
            return (kind=="clap" || kind=="vst3") && cursor>=sourceRestartRecoveredAt_[channel] &&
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
        if(midiInput_){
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
            stop();
            preparedDocument_.reset();
            status_ = "Playback stopped: live update exceeds the supported scope.";
        }
    }
    if(liveSourceRestartPending_ && !engine_.playbackUpdatePending() && !engine_.programOriginRestartPending())
        liveSourceRestartPending_=false;
    pollPlaybackCompilation();
    if(!engine_.playbackUpdatePending() && !pendingSourceReplay_ && !timedPlayback_)sourceHandoffQueued_=false;
    auditionEngine_.mainThreadTick();
    if (auditionEngine_.takePluginStateDirty()) pluginStateUnsaved_ = true;
    if (auditionEngine_.takePluginProcessingError()){const auto reason=auditionEngine_.processingErrorReason();nativeMidiFailure_=reason.starts_with("SF2 ") || reason.starts_with("Sampler ") || reason.starts_with("RasterTone ");handlePluginFailure();status_=reason;}
    if(const auto requests=auditionEngine_.takePluginRestartRequests();requests){
        if(midiAudioEngine_==&auditionEngine_)detachMidiAudio(false);
        if(!midiMain_)midiPerformance_.releaseNotes([](MidiAction){});
        if(!keyboardMain_)keyboardOff();
        if(auditionDevice_ && !auditionDevice_->stop())auditionDevice_.reset();
        status_="Plugin audition stopped for rebuilding. Play a new note to retry.";
        try{
            // Publish only the instrument that owns a stopped keyboard audition.
            // Browser previews and their copied insert effects are disposable.
            if(requests.sources && !playing_ && !enginePreviewing_ && !auditionChannel_.empty()){
                auto channel=std::ranges::find(document_.channels,auditionChannel_,&Channel::id);
                if(channel!=document_.channels.end() && auditionEngine_.pluginInputSourceMatches(0,*channel)){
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
        auditioning_=false;auditionChannel_.clear();
    }
    if (auditioning_ && auditionEngine_.finished()) {
        if (auditionDevice_)
            auditionDevice_->stop();
        auditioning_ = false;
        if(status_=="Previewing sample; project notes unchanged.")status_="Preview finished. Project notes unchanged.";
    }
    if (playing_ && !midiTake_ && !recorder_ && engine_.finished())
        stopAtPlaybackAnchor();
}
void AppShell::draw(gui::Gui &gui) {
    g_ = &gui;
    applyQueuedRecordingLoopRange();
    if(g().focusLost()){
        keyboardOff();
        if(selecting_ && !noteSelection_.empty())selected_=*noteSelection_.begin();
        selecting_=false;
        rollPanning_=false;
        finishRollNoteDrag();
        finishRollVelocityDrag();
        finishRollErase();
        finishPlaylistRangeDrag();
        finishPlaylistClipDrag();
        finishAutomationDrag();
        finishExpressionEdit();
        finishSpectralMaskGesture();
        if (spectralRegionDragging_) {
            spectralRegionDragging_ = false;
            spectralRegionOpen_ = true;
        }
    }
    if (g().theme().dark == light_)
        applyTheme();
    tick();
    // Snapshot the document only when this frame can edit it; idle frames stay cheap.
    const bool keyInput = g().hasKeyInput();
    bool frameSnapshot = playing_ || enginePreviewing_ || bool(recorder_) || bool(midiTake_) || bool(pluginTake_) || exportFuture_.valid() ||
                         g().anyActive() || dragging_ || clipDragging_ || rangeDragging_ || velocityDragging_ || automationDragging_ ||
                         bool(mixBefore_) || g().hasInput();
    if((spectralMaskDragging_ || spectralMaskSelecting_) && !playing_ && !paused_ && !recorder_ && !midiTake_ && !pluginTake_ && !keyInput)frameSnapshot=false;
    const bool otherMouse = g().down(1) || g().down(2) || g().pressed(1) || g().pressed(2) || g().released(1) || g().released(2);
    // Roll wheel navigation changes projection only, not the document. Do not
    // clone every note for a zoom/scroll frame. Editing controls, playback,
    // captures and popups retain the normal transaction path.
    if(!playing_ && !enginePreviewing_ && !recorder_ && !midiTake_ && !pluginTake_ && !exportFuture_.valid() &&
       !dragging_ && !clipDragging_ && !rangeDragging_ && !velocityDragging_ && !automationDragging_ && !mixBefore_ &&
       rollWin_.open && rollDropRect_.contains(g().mouse()) && g().isWindowFront("roll") && !g().modalOpen() && g().wheelOnlyInput())frameSnapshot=false;
    // A stopped note drag already owns its start snapshot and commits on release.
    if(dragging_ && !playing_ && !paused_ && (!enginePreviewing_ || (channelIndex_<document_.channels.size() && document_.channels[channelIndex_].kind!="clap" && document_.channels[channelIndex_].kind!="vst3")) && !recorder_ && !midiTake_ && !pluginTake_ && !exportFuture_.valid() && !clipDragging_ && !rangeDragging_ && !velocityDragging_ && !automationDragging_ && !mixBefore_ && !keyInput && !otherMouse && g().typed().empty() && g().wheel().y==0 && g().wheel().x==0)frameSnapshot=false;
    Document before;
    if(frameSnapshot)before=document_;
    else {before.bpm=document_.bpm;before.referenceHz=document_.referenceHz;}
    const bool wasDragging = dragging_ || clipDragging_ || rangeDragging_ || velocityDragging_ || automationDragging_;
    editCommitted_ = false;
    trackDropRects_.assign(document_.channels.size(), {});
    playlistTrackDropRects_.assign(document_.channels.size(), {});
    rollInstrumentDropRect_ = rollDropRect_ = playlistDropRect_ = {};
    channelSettingsDropRect_ = {};

    const auto &t = g().theme();
    const float width = g().width(), height = g().height();
    menuBar({0, 0, width, 24});
    const float toolbarHeight=width<1280?104.f:54.f;
    toolbar({0, 24, width, toolbarHeight});
    statusBar({0, height - 22, width, 22});
    const float workspaceTop=24+toolbarHeight;
    gui::Rect main{0, workspaceTop, width, std::max(40.f, height - workspaceTop - 22)};
    if (browserVisible_) {
        browserWidth_ = std::clamp(browserWidth_, 170.f, std::max(170.f, width * .45f));
        browser({main.x, main.y, browserWidth_, main.h});
        const gui::Rect splitter{main.x + browserWidth_, main.y, 4, main.h};
        const auto press = g().behavior(g().id("browser-splitter"), splitter);
        if (press.hovered || g().isActive(g().id("browser-splitter")))
            g().setCursor(gui::Cursor::ResizeH);
        if (g().isActive(g().id("browser-splitter")))
            browserWidth_ = std::round(g().mouse().x - 2);
        g().dl().fill(splitter, t.toolbarLine);
        main = main.cutLeft(browserWidth_ + 4);
    }
    workspace_ = main;
    g().dl().fill(workspace_, t.desktop);
    for (float x = workspace_.x + 24; x < workspace_.right(); x += 24)
        g().dl().vline(std::floor(x), workspace_.y, workspace_.bottom(), t.desktopLine);
    for (float y = workspace_.y + 24; y < workspace_.bottom(); y += 24)
        g().dl().hline(workspace_.x, workspace_.right(), std::floor(y), t.desktopLine);
    layoutWindows(false);
    playlist();
    channelRack();
    channelSettingsPanel();
    roll();
    noteInspectorPanel();
    midiEventPanel();
    mixerPanel();
    builtinEffectsPanel();
    tuningPanel();
    tempoPanel();
    audioSettingsPanel();
    midiPanel();
    inputMonitoringPanel();
    latencyCalibrationPanel();
    recordingPanel();
    compPanel();
    quantizePanel();
    transposePanel();
    velocityAdjustPanel();
    noteTimeTransformPanel();
    expressionEditorPanel();
    spectrumPanel();
    resourcePanel();
    recordingRecoveryPanel();
    exportPanel();
    aboutPanel();
    midiRecordingPanel();
    projectGuardPanel();
    fileDialogPanel();
    shortcuts();
    if(g().modalOpen())rollPanning_ = false;
    if(rollPanning_ && rollWin_.open)g().setCursor(gui::Cursor::Hand);

    // Explicit transactions already refreshed the saved baseline. Reuse the
    // remaining frame comparison for generic edits instead of scanning twice.
    bool frameChanged = frameSnapshot && !editCommitted_ && !(before == document_);
    if (frameChanged) refreshSaveState();
    if (!dragging_ && !clipDragging_ && !rangeDragging_ && !velocityDragging_ &&
        !automationDragging_ && !wasDragging && !expressionBefore_) {
        if (!midiTake_ && !recordingOpen_ && !g().keyboardCaptured() && !g().modalOpen()) {
            if (g().key(gui::Key::Z, gui::ModCtrl)) {
                restoreHistory(false);
                frameChanged = false; // restoreHistory owns this edit and its dirty state.
            } else if (g().key(gui::Key::Z, gui::ModCtrl | gui::ModShift) || g().key(gui::Key::Y, gui::ModCtrl)) {
                restoreHistory(true);
                frameChanged = false;
            }
        }
        if (frameChanged && !mixEdited_ && !editCommitted_)
            changed(before);
        if (mixEdited_){
            const auto result=tryApplyMixEdit(document_,mixBefore_,[&](const Document &value){engine_.updateMix(value);});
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
            mixBefore_.reset();
            try {
                recoveryWriter_.submit(document_, user_ / "recovery.cwv");
            } catch (const std::exception &e) {
                status_ = e.what();
            }
        }
    }
    // Platform drops use this frame's final layer geometry. Process them
    // after the frame's edit transaction so each import owns its undo entry.
    if(!g().drops().empty()){
        dropFiles(g().drops());
        g().requestRedraw(0);
    }
    if (animating())
        g().requestRedraw(playing_ || recorder_ || midiTake_ ? 1. / 30 : .1);
}
} // namespace cw
