#include "core/ChannelEdit.h"
#include "plugins/OutputRouting.h"
#include "core/ScalaExport.h"
#include "core/TuningPresets.h"
// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "ui/AppShell.h"
#include "instruments/BuiltinFactory.h"
#include "ui/PunchRangeView.h"
#include "core/Paths.h"
#include "core/NoteTranspose.h"
#include "core/NotePaste.h"
#include "instruments/sampler/SampleAsset.h"
#include "platform/windows/FileDialogs.h"
#include "plugins/PluginHost.h"
#include "plugins/RemoteInstrument.h"
#include "project/Export.h"
#include "project/ProjectIO.h"
#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <unordered_map>
#include <imgui.h>
namespace cw {
static void copyPath(std::array<char, 1024> &target, const std::filesystem::path &p) {
    auto bytes = p.u8string();
    std::snprintf(target.data(), target.size(), "%s",
                  reinterpret_cast<const char *>(bytes.c_str()));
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

    copyPath(projectPath_, user_ / "Untitled.cwv");
    copyPath(wavPath_, user_ / "Centweave-render.wav");
    copyPath(sfPath_, base_ / document_.channels[0].asset);
    loadAudioSettings();
    try{if(std::filesystem::exists(user_/"recording-latency.json"))latencyProfile_=loadLatencyProfile(user_/"recording-latency.json");}catch(const std::exception &e){latencyError_=e.what();}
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
            copyPath(sfPath_, sf2Path());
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
void AppShell::applyTheme() {
    if (light_)
        ImGui::StyleColorsLight();
    else
        ImGui::StyleColorsDark();
    auto &s = ImGui::GetStyle();
    s.WindowRounding = 0;
    s.FrameRounding = 4;
    s.GrabRounding = 4;
    s.WindowBorderSize = 0;
    s.FrameBorderSize = 0;
    s.WindowPadding = ImVec2(12, 10);
    s.FramePadding = ImVec2(8, 5);
    s.ItemSpacing = ImVec2(8, 8);
    auto &c = s.Colors;
    if (light_) {
        c[ImGuiCol_WindowBg] = ImVec4(.97f, .97f, .985f, 1);
        c[ImGuiCol_Text] = ImVec4(.18f, .21f, .29f, 1);
        c[ImGuiCol_TextDisabled] = ImVec4(.48f, .51f, .59f, 1);
        c[ImGuiCol_FrameBg] = ImVec4(.91f, .92f, .95f, 1);
        c[ImGuiCol_Button] = ImVec4(.89f, .91f, .95f, 1);
        c[ImGuiCol_ButtonHovered] = ImVec4(.81f, .85f, .94f, 1);
        c[ImGuiCol_Header] = ImVec4(.88f, .9f, .96f, 1);
        c[ImGuiCol_HeaderHovered] = ImVec4(.81f, .85f, .94f, 1);
        c[ImGuiCol_Separator] = ImVec4(.83f, .85f, .9f, 1);
    } else {
        c[ImGuiCol_WindowBg] = ImVec4(.085f, .10f, .14f, 1);
        c[ImGuiCol_FrameBg] = ImVec4(.14f, .17f, .23f, 1);
        c[ImGuiCol_Button] = ImVec4(.19f, .23f, .31f, 1);
    }
    c[ImGuiCol_CheckMark] = ImVec4(.36f, .42f, .78f, 1);
    c[ImGuiCol_SliderGrab] = ImVec4(.40f, .47f, .81f, 1);
    c[ImGuiCol_ButtonActive] = ImVec4(.5f, .56f, .86f, 1);
}
void AppShell::dropFile(const char *text, float x, float y) {
    if (!text)
        return;
    if (midiTake_ || recordingOpen_ || recorder_ || recordingFuture_.valid()) {
        status_ = L("Finish recording before importing files.");
        return;
    }
    auto path = pathFromUtf8(text);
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
    std::optional<std::size_t> target;
    for (std::size_t i = 0; i < document_.channels.size() && i < trackDropBoxes_.size(); ++i) {
        auto &box = trackDropBoxes_[i];
        if (x >= box[0] && x <= box[2] && y >= box[1] && y <= box[3] && box[2] > box[0])
            target = i;
    }
    auto &box = rollDropBox_;
    if (playlistVisible_ && x >= box[0] && x <= box[2] && y >= box[1] && y <= box[3]) {
        try {
            importAudioClip(path, std::max(0., double(firstBeat_ + (x - box[0]) / beatWidth_)),
                            std::clamp(int((y - box[1]) / 58), 0, 127));
        } catch (const std::exception &e) {
            status_ = e.what();
        }
        return;
    }
    if (x >= box[0] && x <= box[2] && y >= box[1] && y <= box[3])
        target = channelIndex_;
    useAsset(path, target);
}
AppShell::~AppShell() {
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
    try { finishMidiRecording(true); } catch (...) { midiTake_.reset(); }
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
    selected_.clear();noteSelection_.clear();copyPath(sfPath_,sf2Path());
    engine_.releasePrepared();auditionEngine_.releasePrepared();preparedDocument_.reset();
    changed(before);status_="Instrument track deleted; Ctrl+Z restores it.";
}
void AppShell::stop() {
    if (recorder_) { finishRecording(); return; }
    if (midiTake_) { finishMidiRecording(true); return; }
    const bool wasActive=playing_ || paused_ || enginePreviewing_;
    cancelPlaybackCompilation();
    releaseMidiNotes();
    if (device_ && !device_->stop()){
        device_.reset();inputSession_=false; // Uninit joins a failed callback before reset mutates DSP.
        status_="Audio stop failed; check device connection.";
    }
    if (auditionDevice_ && !auditionDevice_->stop()){
        auditionDevice_.reset();status_="Audio stop failed; check device connection.";
    }
    cancelLatencyCalibration();
    keyboardOff();
    auditioning_ = false;
    auditionChannel_.clear();
    paused_ = false;
    enginePreviewing_ = false;
    finishPluginAutomationTake(true);
    const bool unapplied=engine_.hasUnappliedPlaybackUpdate();
    const bool sourceChange=preparedDocument_ && compatiblePlaybackUpdate(*preparedDocument_,document_,true) && !compatiblePlaybackDocuments(*preparedDocument_,document_);
    const bool retainStates=wasActive && (sourceChange || (unapplied && (engine_.hasUnappliedPlaybackUpdate(true) || pluginStateUnsaved_)));
    if(preparedDocument_ && retainStates){
        try{engine_.captureUnchangedStates(document_,*preparedDocument_);}catch(const std::exception &e){pluginStateUnsaved_=true;playbackCompileError_=e.what();status_="Plugin state capture failed. Edits retained; retry Save.";}
    }
    // A published target that never ran must not be reused after its queued update is discarded.
    if(unapplied)preparedDocument_.reset();
    engine_.reset();
    preserveRetiredSourceStates();
    playing_ = false;inputRunning_=false;
}
void AppShell::pause() {
    if (recorder_) { finishRecording(); return; }
    if (midiTake_) { finishMidiRecording(true); return; }
    if (!playing_)
        return;
    cancelPlaybackCompilation();
    keyboardOff();
    releaseMidiNotes();
    const auto pausedRate=device_?device_->sampleRate():48000;
    const bool stopped=!device_ || device_->stop();
    if(!stopped){device_.reset();inputSession_=inputRunning_=enginePreviewing_=false;}
    seekBeat_=TempoMap(document_).beatAt(double(engine_.position())/pausedRate);
    finishPluginAutomationTake(true);
    playing_ = false;
    paused_ = true;
    if(stopped && inputSession_){
        engine_.setInputOnly(true);
        if(device_)device_->start();
        enginePreviewing_=true;inputRunning_=true;
    }
    status_ = stopped ? "Paused; Space resumes at the same position." : "Audio stop failed; check device connection.";
}
void AppShell::toggleTransport() {
    if (recorder_) { finishRecording(); return; }
    if (playing_)
        pause();
    else
        play();
}
double AppShell::playbackBeat() const {
    return playing_ || paused_
               ? TempoMap(document_).beatAt(double(engine_.position()) /
                                            (device_ ? device_->sampleRate() : 48000))
               : seekBeat_;
}
void AppShell::play(int countInBars) {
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
        status_ = "Playing. Future-note edits keep playback running.";
        return;
    }
    stop();
    if (!device_ && !headlessAudio_) {
        status_ = "No audio device. WAV export is available.";
        return;
    }
    if (!preparedDocument_ || !(*preparedDocument_ == document_)) {
        engine_.prepare(document_, base_, device_ ? device_->sampleRate() : 48000, false, pluginWorkerExecutable(),device_?device_->pluginBridgeFrames():512);
        preparedDocument_ = std::make_shared<const Document>(document_);
    }
    engine_.setLoop(loop_);
    engine_.seek(std::uint64_t(TempoMap(document_).secondsAt(seekBeat_) *
                               (device_ ? device_->sampleRate() : 48000)));
    engine_.setMetronome(metronome_);
    auto meter=meterAt(document_,TempoMap(document_).beatAt(double(engine_.position())/(device_?device_->sampleRate():48000)));
    engine_.beginCountIn(countInBars,meter.numerator,meter.denominator);
    if (device_)
        device_->start();
    playing_ = true;inputRunning_=inputSession_;pluginFailure_=false;
    status_ = "Playing. Future-note edits keep playback running.";
}
void AppShell::ensurePluginPreview() {
    if (playing_ || enginePreviewing_)
        return;
    stop();
    if (!device_ && !headlessAudio_)
        throw std::runtime_error("No audio device");
    if (!preparedDocument_ || !(*preparedDocument_ == document_)) {
        engine_.prepare(document_, base_, device_ ? device_->sampleRate() : 48000, false, pluginWorkerExecutable(),device_?device_->pluginBridgeFrames():512);
        preparedDocument_ = std::make_shared<const Document>(document_);
    }
    engine_.setAuditionOnly(true);
    enginePreviewing_ = true;inputRunning_=inputSession_;
    if (device_)
        device_->start();
}
void AppShell::requestProjectAction(ProjectAction action, const std::filesystem::path &path) {
    if (pendingProjectAction_ != ProjectAction::None) return;
    if (recorder_ || midiTake_ || pluginTake_ || exportFuture_.valid()) {
        status_ = "Finish recording or export before replacing or closing the project.";
        return;
    }
    if (engine_.takePluginStateDirty()) pluginStateUnsaved_ = true;
    if (auditionEngine_.takePluginStateDirty()) pluginStateUnsaved_ = true;
    refreshSaveState();
    pendingProjectAction_ = action;pendingProjectPath_ = path;
    if (hasUnsavedChanges()) pendingProjectPopup_ = true;
    else completeProjectAction();
}
void AppShell::completeProjectAction() {
    const auto action = pendingProjectAction_;
    if (action == ProjectAction::None) return;
    if (action == ProjectAction::Close) {closeApproved_ = true;}
    else {
        // Prepare replacement first: a failed read must leave the current project intact.
        auto next = action == ProjectAction::Open ? loadProject(pendingProjectPath_) :
                    action == ProjectAction::Demo ? demoDocument() : Document{};
        stop();document_ = std::move(next);pluginFailure_=false;
        engine_.takePluginStateDirty();auditionEngine_.takePluginStateDirty();
        pluginStateUnsaved_ = false;
        if (action == ProjectAction::Open) {
            savedDocument_ = document_;documentUnsaved_ = false;
            copyPath(projectPath_, pendingProjectPath_);
        } else {
            savedDocument_.reset();documentUnsaved_ = true;
            copyPath(projectPath_, user_ / "Untitled.cwv");
        }
        history_ = History{};mixBefore_.reset();mixEdited_ = false;editCommitted_ = true;
        preparedDocument_.reset();clipSelection_.clear();automationPoint_.clear();
        channelIndex_ = patternIndex_ = 0;noteSelection_.clear();selected_.clear();seekBeat_ = 0;
        playlistVisible_ = action == ProjectAction::New;
        copyPath(sfPath_, sf2Path());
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
        auto path = target.empty() ? chooseProjectFile(true) : target;
        if (path.empty()) return; // Cancelling Save As keeps the pending action unapproved.
        saveTo(path);
    }
    completeProjectAction();
}
void AppShell::projectGuardPanel() {
    const auto title = std::string(L("Save changes?")) + "###unsaved-project";
    if (pendingProjectPopup_) {ImGui::OpenPopup(title.c_str());pendingProjectPopup_ = false;}
    if (ImGui::BeginPopupModal(title.c_str(), nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
        if (pendingProjectAction_ == ProjectAction::None) ImGui::CloseCurrentPopup();
        else {
            ImGui::TextUnformatted(L("Save the current project before continuing?"));
            auto box=[] {auto a=ImGui::GetItemRectMin(),b=ImGui::GetItemRectMax();return std::array<float,4>{a.x,a.y,b.x,b.y};};
            try {
                if (ImGui::Button(L("Save"))) resolveProjectAction(SaveChoice::Save);
                saveChangesBox_=box();ImGui::SameLine();
                if (ImGui::Button(L("Discard changes"))) resolveProjectAction(SaveChoice::Discard);
                discardChangesBox_=box();ImGui::SameLine();
                if (ImGui::Button(L("Cancel"))) resolveProjectAction(SaveChoice::Cancel);
                cancelChangesBox_=box();
            } catch (const std::exception &e) {status_=e.what();}
            ImGui::TextWrapped("%s",L(status_.c_str()));
            if (pendingProjectAction_ == ProjectAction::None) ImGui::CloseCurrentPopup();
        }
        ImGui::EndPopup();
    }
}
void AppShell::saveTo(const std::filesystem::path &path) {
    if(pluginTake_)pause();
    const bool mainDirty = engine_.takePluginStateDirty();
    const bool auditionDirty = auditionEngine_.takePluginStateDirty();
    pluginStateUnsaved_ = pluginStateUnsaved_ || mainDirty || auditionDirty;
    capturePluginStates();
    auto snapshot = document_;
    saveProject(snapshot, path);
    savedDocument_ = std::move(snapshot);
    copyPath(projectPath_, path);
    documentUnsaved_ = false;
    pluginStateUnsaved_ = false; // Only successful project save clears the notification.
}
void AppShell::capturePluginStates() {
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
        engine_.captureStates(document_);
        auditionEngine_.captureStates(document_);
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
    if(channel.kind!=kind || channel.asset!=asset){channel.pluginOutputIds.clear();channel.pluginOutputRoutes.clear();}
    channel.kind=kind;channel.asset=asset;
    channel.preset=0;channel.bank=0;channel.pluginState.clear();channel.name=pathToUtf8(path.stem());
    changed(before);status_="Instrument replaced; notes preserved.";
}
void AppShell::addPlugin() {
    try {
        addPluginFromPath(choosePluginFile());
    } catch (const std::exception &e) {
        status_ = e.what();
    }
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
void AppShell::pluginPanel() {
    const auto channel = document_.channels[channelIndex_];
    if (channel.kind != "clap" && channel.kind != "vst3")
        return;
    // Never expose the outgoing instance as the newly selected plugin.
    if((playbackCompileTicket_ || engine_.playbackUpdatePending() || !playbackCompileError_.empty()) && !engine_.sourceMatches(channelIndex_,channel)){
        ImGui::TextWrapped("%s",L("Preparing replacement plugin; original sound continues."));return;
    }
    auto *plugin = (playing_ || enginePreviewing_ || (isolatePlugins_ && preparedDocument_)) ? engine_.instrument(channelIndex_) : nullptr;
    if (ImGui::Button(L("Open plugin"))) {
        try {
            if (!plugin) {
                ensurePluginPreview();
                plugin = engine_.instrument(channelIndex_);
            }
            if (plugin && !openPluginEditor(plugin))
                status_ = "Plugin has no supported native editor; use parameter controls.";
        } catch (const std::exception &e) {
            status_ = e.what();
        }
    }
    auto routingBox=[] {auto a=ImGui::GetItemRectMin(),b=ImGui::GetItemRectMax();return std::array<float,4>{a.x,a.y,b.x,b.y};};
    bool separateOutputs=!channel.pluginOutputRoutes.empty();
    ImGui::BeginDisabled(bool(pluginTake_) || bool(recorder_) || bool(midiTake_) || exportFuture_.valid());
    if(ImGui::Checkbox(L("Separate plugin outputs"),&separateOutputs)){
        try{
            auto before=document_;
            std::vector<int> routes;
            std::vector<std::uint32_t> outputIds;
            if(separateOutputs){
                if(!plugin){ensurePluginPreview();plugin=engine_.instrument(channelIndex_);}
                if(!plugin || plugin->outputBusCount()<1 || plugin->outputBusCount()>32)throw std::runtime_error("Unsupported plugin output layout");
                routes.assign(plugin->outputBusCount(),channel.mixer);
                const auto ports=plugin->outputBusInfo();
                if(channel.kind=="clap" && ports.size()==routes.size() && std::all_of(ports.begin(),ports.end(),[](const auto &port){return port.stableId;}))for(const auto &port:ports)outputIds.push_back(port.id);
            }
            stop();document_.channels[channelIndex_].pluginOutputRoutes=std::move(routes);document_.channels[channelIndex_].pluginOutputIds=std::move(outputIds);changed(before);
        }catch(const std::exception &e){status_=e.what();}
        ImGui::EndDisabled();return;
    }
    pluginSeparateBox_=routingBox();
    if(separateOutputs && !channel.pluginOutputIds.empty()){
        if(ImGui::Button(L("Refresh output ports"))){
            try{
                auto before=document_;stop();preparedDocument_.reset();ensurePluginPreview();
                const auto *loaded=engine_.instrument(channelIndex_);
                if(!loaded)throw std::runtime_error("Plugin output layout unavailable");
                const auto updated=reconcileOutputPorts(document_.channels[channelIndex_],loaded->outputBusInfo());
                if(updated!=document_.channels[channelIndex_]){document_.channels[channelIndex_]=updated;changed(before);}
            }catch(const std::exception &e){status_=e.what();}
            ImGui::EndDisabled();return;
        }
        pluginRefreshOutputsBox_=routingBox();
        if(ImGui::Button(L("Remove missing output routes"))){
            try{
                auto before=document_;stop();preparedDocument_.reset();ensurePluginPreview();
                const auto *loaded=engine_.instrument(channelIndex_);
                if(!loaded)throw std::runtime_error("Plugin output layout unavailable");
                const auto updated=reconcileOutputPorts(document_.channels[channelIndex_],loaded->outputBusInfo(),true);
                if(updated!=document_.channels[channelIndex_]){document_.channels[channelIndex_]=updated;changed(before);}
            }catch(const std::exception &e){status_=e.what();}
            ImGui::EndDisabled();return;
        }
        pluginPruneOutputsBox_=routingBox();
    }
    if(separateOutputs){
        const auto portInfo=plugin?plugin->outputBusInfo():std::vector<PluginOutputBus>{};
        for(std::size_t output=0;output<channel.pluginOutputRoutes.size();++output){
            ImGui::PushID(int(output));
            const int route=channel.pluginOutputRoutes[output];
            const auto destination=route<0?std::string(L("Disabled")):route==0?std::string(L("Master")):std::string(L("Insert"))+" "+std::to_string(route);
            ImGui::SetNextItemWidth(180);
            std::string portName;
            if(!channel.pluginOutputIds.empty()){
                const auto id=channel.pluginOutputIds[output];
                const auto found=std::find_if(portInfo.begin(),portInfo.end(),[&](const auto &port){return port.stableId && port.id==id;});
                portName=found==portInfo.end()?"ID "+std::to_string(id):found->name;
            }else if(output<portInfo.size())portName=portInfo[output].name;
            const auto label=std::string(L("Output"))+" "+std::to_string(output+1)+(portName.empty()?"":" · "+portName);
            bool modified=false;
            const bool routeOpen=ImGui::BeginCombo(label.c_str(),destination.c_str());
            pluginRouteBoxes_[output]=routingBox();
            if(routeOpen){
                for(int target=-1;target<int(document_.mixer.size());++target){
                    const auto name=target<0?std::string(L("Disabled")):target==0?std::string(L("Master")):std::string(L("Insert"))+" "+std::to_string(target);
                    const bool selectedRoute=ImGui::Selectable(name.c_str(),route==target);
                    if(std::size_t(target+1)<pluginDestinationBoxes_.size())pluginDestinationBoxes_[target+1]=routingBox();
                    if(selectedRoute){
                        auto before=document_;stop();document_.channels[channelIndex_].pluginOutputRoutes[output]=target;changed(before);modified=true;
                    }
                }
                ImGui::EndCombo();
            }
            ImGui::PopID();
            if(modified){ImGui::EndDisabled();return;}
        }
    }
    ImGui::EndDisabled();
    if (plugin) {
        ImGui::TextWrapped("%s", plugin->pitchSupport());
        auto itemBox=[] {auto a=ImGui::GetItemRectMin(),b=ImGui::GetItemRectMax();return std::array<float,4>{a.x,a.y,b.x,b.y};};
        if(pluginTake_){
            ImGui::TextUnformatted(L(pluginTakeOutput_?"Recording plugin edit events":"Recording host parameter controls"));
            if(ImGui::Button(L("Keep automation take")))pause();
            pluginTakeKeepBox_=itemBox();ImGui::SameLine();
            if(ImGui::Button(L("Discard automation take"))){finishPluginAutomationTake(false);}
            pluginTakeDiscardBox_=itemBox();
        }else{
            ImGui::SetNextItemWidth(100);
            if(ImGui::BeginCombo(L("Automation write mode"),pluginWriteMode_==0?"Touch":"Write")){
                if(ImGui::Selectable("Touch",pluginWriteMode_==0))pluginWriteMode_=0;
                if(ImGui::Selectable("Write",pluginWriteMode_==1))pluginWriteMode_=1;
                ImGui::EndCombo();
            }
            ImGui::Checkbox(L("Use plugin edit events"),&pluginRecordOutput_);
            if(ImGui::GetContentRegionAvail().x>360)ImGui::SameLine();
            ImGui::BeginDisabled(!playing_ || loop_ || recorder_ || midiTake_ || exportFuture_.valid());
            if(ImGui::Button(L(pluginRecordOutput_?"Record plugin edit events":"Record parameter controls"))){try{startPluginAutomationTake();}catch(const std::exception &e){status_=e.what();}}
            pluginTakeStartBox_=itemBox();ImGui::EndDisabled();
        }
        const bool processing=playing_ || enginePreviewing_;
        if (ImGui::TreeNodeEx(L("Plugin parameters"),ImGuiTreeNodeFlags_DefaultOpen)) {
            for (auto &parameter : (processing?plugin->parameterSnapshot():plugin->parameters())) {
                ImGui::PushID(int(parameter.id));
                float value = float(parameter.value);
                ImGui::SetNextItemWidth(120);
                ImGui::BeginDisabled(processing && !plugin->supportsLiveParameter(parameter.id));
                const bool edited=ImGui::SliderFloat(parameter.name.c_str(), &value, 0, 1);
                pluginParameterBox_=itemBox();
                if(ImGui::IsItemActivated())capturePluginAutomation(channelIndex_,PluginEditKind::Begin,parameter.id);
                if(edited){
                    capturePluginAutomation(channelIndex_,PluginEditKind::Value,parameter.id,value);
                    try{if(processing){if(!plugin->setLiveParameter(parameter.id,value)){status_="Plugin control queue full or parameter unavailable";if(pluginTake_)pluginTake_->invalidate();}}
                    else plugin->setParameter(parameter.id,value);
                    }catch(const std::exception &e){status_=e.what();if(pluginTake_)pluginTake_->invalidate();}
                    pluginStateUnsaved_=true;
                }
                if(ImGui::IsItemDeactivated())capturePluginAutomation(channelIndex_,PluginEditKind::End,parameter.id);
                ImGui::EndDisabled();
                if(processing && !plugin->supportsLiveParameter(parameter.id) && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))ImGui::SetTooltip("%s",L("Pause playback to edit this parameter."));
                if(ImGui::GetContentRegionAvail().x>340)ImGui::SameLine();
                ImGui::BeginDisabled(pluginTake_ || !plugin->supportsParameterAutomation(parameter.id));
                if(ImGui::SmallButton(L("Parameter automation"))){
                    auto before=document_;const auto target="plugin:"+std::to_string(parameter.id);
                    const auto lane=std::find_if(document_.automation.begin(),document_.automation.end(),[&](const auto &a){return a.channelId==channel.id && a.parameter==target;});
                    if(lane==document_.automation.end())document_.automation.push_back({newId(),channel.id,target,true,false,{{newId(),Beat{},parameter.value},{newId(),Beat(8),parameter.value}}});
                    automationParameter_=3;automationPluginId_=parameter.id;automationPoint_.clear();changed(before);
                }
                ImGui::EndDisabled();
                ImGui::PopID();
            }
            ImGui::TreePop();
        }
    }
}
void AppShell::projectActions() {
    auto save = [&] {
        auto path = chooseProjectFile(true);
        if (!path.empty()) {
            saveTo(path);
            status_ = "Project saved.";
        }
    };
    try {
        if (ImGui::Button(L("Save .cwv")))
            save();
        ImGui::SameLine();
        if (ImGui::SmallButton("v##save-options"))
            ImGui::OpenPopup("##save-options");
        auto buttonMin = ImGui::GetItemRectMin(), buttonMax = ImGui::GetItemRectMax();
        saveMenuBox_ = {buttonMin.x, buttonMin.y, buttonMax.x, buttonMax.y};
        saveMenuOpen_ = ImGui::BeginPopup("##save-options");
        if (saveMenuOpen_) {
            if(ImGui::MenuItem(L("Project resources..."))){resourceOpen_=true;refreshResources();}
            if(ImGui::MenuItem(L("Input monitoring...")))inputPanelOpen_=true;
            {auto a=ImGui::GetItemRectMin(),b=ImGui::GetItemRectMax();monitorMenuBox_={a.x,a.y,b.x,b.y};}
            if(ImGui::MenuItem(L("Recover recordings..."))){recordingRecoveryOpen_=true;refreshRecordingRecovery();}
            if (ImGui::MenuItem(L("Collect resources..."), nullptr, false,
                                !exportFuture_.valid())) {
                try {
                    auto parent = chooseAudioFolder();
                    if (!parent.empty()) {
                        capturePluginStates();
                        auto snapshot = document_;
                        auto root = base_;
                        auto folder = parent / ("Centweave-" + newId().substr(0, 8));
                        auto message = std::string(L("Collected project: "));
                        exportCancel_ = false;
                        collectingResources_ = true;
                        exportFuture_ =
                            std::async(std::launch::async, [this, snapshot = std::move(snapshot),
                                                            root, folder, message] {
                                try {
                                    auto path =
                                        collectProject(snapshot, folder, root, &exportCancel_);
                                    return message + pathToUtf8(path);
                                } catch (const std::exception &e) {
                                    return std::string(e.what());
                                }
                            });
                        status_ = L("Collecting resources in background...");
                    }
                } catch (const std::exception &e) {
                    status_ = e.what();
                }
            }
            ImGui::TextDisabled("%s", L("Creates a portable copy; plugins remain external."));
            ImGui::EndPopup();
        }
        ImGui::SameLine();
        if (ImGui::Button(L("Open .cwv"))) {
            auto path = chooseProjectFile(false);
            if (!path.empty()) {
                requestProjectAction(ProjectAction::Open, path);
            }
        }
        ImGui::SameLine();
        if (exportFuture_.valid()) {
            if (exportFuture_.wait_for(std::chrono::seconds(0)) == std::future_status::ready) {
                status_ = exportFuture_.get();
                if(!collectingResources_)appendMasteringResult();
                collectingResources_ = false;
            } else if (ImGui::Button(
                           L(collectingResources_ ? "Cancel collection" : "Cancel export")))
                exportCancel_ = true;
        } else if (ImGui::Button(L("Export"))) {
            ImGui::OpenPopup("##export-settings");
        }
        buttonMin = ImGui::GetItemRectMin();
        buttonMax = ImGui::GetItemRectMax();
        exportButtonBox_ = {buttonMin.x, buttonMin.y, buttonMax.x, buttonMax.y};
        exportSettingsOpen_ = ImGui::BeginPopup("##export-settings");
        if (exportSettingsOpen_) {
            constexpr int rates[] = {44100, 48000, 88200, 96000, 176400, 192000};
            ImGui::SetNextItemWidth(140);
            ImGui::Combo(L("Sample rate"), &exportRateIndex_,
                         "44100 Hz\0"
                         "48000 Hz\0"
                         "88200 Hz\0"
                         "96000 Hz\0"
                         "176400 Hz\0"
                         "192000 Hz\0");
            ImGui::SetNextItemWidth(140);
            ImGui::Combo(L("WAV encoding"), &exportEncodingIndex_, "32-bit float\0" "16-bit PCM\0" "24-bit PCM\0");
            ImGui::SetNextItemWidth(140);
            ImGui::PushItemFlag(ImGuiItemFlags_LiveEditOnInputScalar, true);
            ImGui::Checkbox(L("Automatic release tail"), &exportAutomaticTail_);
            {auto a=ImGui::GetItemRectMin(),b=ImGui::GetItemRectMax();exportAutoTailBox_={a.x,a.y,b.x,b.y};}
            if(exportAutomaticTail_)ImGui::TextWrapped("%s",L("Automatic tail window may increase for delays/plugins; up to 120 seconds."));
            ImGui::InputDouble(L(exportAutomaticTail_ ? "Minimum tail seconds" : "Tail seconds"), &exportTailSeconds_, 0, 0, "%.2f");
            ImGui::PopItemFlag();
            auto tailMin = ImGui::GetItemRectMin(), tailMax = ImGui::GetItemRectMax();
            exportTailBox_ = {tailMin.x, tailMin.y, tailMax.x, tailMax.y};
            exportTailSeconds_ =
                std::isfinite(exportTailSeconds_) ? std::clamp(exportTailSeconds_, 0., 120.) : 3;
            if(exportAutomaticTail_){
                ImGui::PushItemFlag(ImGuiItemFlags_LiveEditOnInputScalar,true);
                ImGui::SetNextItemWidth(140);ImGui::InputDouble(L("Silence threshold (dBFS)"),&exportSilenceDb_,0,0,"%.1f");
                {auto a=ImGui::GetItemRectMin(),b=ImGui::GetItemRectMax();exportSilenceDbBox_={a.x,a.y,b.x,b.y};}
                ImGui::SetNextItemWidth(140);ImGui::InputDouble(L("Minimum silence window (s)"),&exportSilenceSeconds_,0,0,"%.2f");
                {auto a=ImGui::GetItemRectMin(),b=ImGui::GetItemRectMax();exportSilenceSecondsBox_={a.x,a.y,b.x,b.y};}
                ImGui::PopItemFlag();
                exportSilenceDb_=std::isfinite(exportSilenceDb_)?std::clamp(exportSilenceDb_,-144.,-20.):-100.;
                exportSilenceSeconds_=std::isfinite(exportSilenceSeconds_)?std::clamp(exportSilenceSeconds_,.05,120.):.5;
            }
            ImGui::TextDisabled("%s",
                                L("PCM clips peaks above 0 dBFS. Encoding applies to WAV only."));
            exportMasteringControls();
            if (ImGui::Button(L("Choose output...")) && !exportFuture_.valid()) {
                try {
                    auto path = chooseExportFile();
                    if (!path.empty()) {
                        capturePluginStates();
                        exportCancel_ = false;
                        auto snapshot = document_;
                        auto root = base_;
                        ExportOptions options{rates[exportRateIndex_], exportTailSeconds_,
                                              static_cast<WavEncoding>(exportEncodingIndex_), exportAutomaticTail_, exportSilenceDb_, exportSilenceSeconds_, &pluginMainTasks_};
                        options.workerExecutable=pluginWorkerExecutable();
                        options.mastering=exportMastering_;
                        if(exportEncodingIndex_==0)options.mastering.dither=ExportDither::None;
                        exportMasteringReport_={};options.masteringReport=&exportMasteringReport_;
                        exportFuture_ =
                            std::async(std::launch::async, [this, snapshot = std::move(snapshot),
                                                            root, path, options] {
                                try {
                                    const bool limitReached=exportProject(snapshot, root, path, &exportCancel_, options);
                                    return std::string(limitReached ? "Export completed; tail reached 120s limit and may be truncated." : "Export completed.");
                                } catch (const std::exception &e) {
                                    return std::string(e.what());
                                }
                            });
                        status_ = "Exporting in background...";
                        ImGui::CloseCurrentPopup();
                    }
                } catch (const std::exception &e) {
                    status_ = e.what();
                }
            }
            ImGui::EndPopup();
        }
        if (!midiTake_ && !recordingOpen_ && !ImGui::GetIO().WantTextInput && ImGui::GetIO().KeyCtrl &&
            ImGui::IsKeyPressed(ImGuiKey_S, false))
            save();
    } catch (const std::exception &e) {
        status_ = e.what();
    }
}
void AppShell::setPlaybackCursor(double beat) {
    const bool monitor=inputSession_ && inputRunning_ && !recorder_;
    bool resume = playing_;
    stop();
    double end = 8;
    for (const auto &c : document_.clips)
        end = std::max(end, c.start.value() + c.length.value());
    seekBeat_ = std::clamp(beat, 0., end);
    if (resume)
        play();
    else if(monitor)startInputSession(nullptr,false);
}
void AppShell::updatePlaybackAfterEdit(const Document &) {
    if(playing_ && preparedDocument_ && compatiblePlaybackUpdate(*preparedDocument_,document_,true) && ((!pluginTake_ && !recorder_ && !midiTake_) || compatiblePlaybackDocuments(*preparedDocument_,document_))){
        try{
            engine_.updateMix(document_);playbackCompileError_.clear();
            playbackReady_.reset();
            auto context=engine_.playbackCompileContext();context.allowNative=true;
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
    refreshSaveState();
    updatePlaybackAfterEdit(before);
    patternIndex_ = std::min(patternIndex_, document_.patterns.size() - 1);
    channelIndex_ = std::min(channelIndex_, document_.channels.size() - 1);
    noteSelection_.clear();
    selected_.clear();
    copyPath(sfPath_, sf2Path());
    try {
        recoveryWriter_.submit(document_, user_ / "recovery.cwv");
        status_ = redo ? "Redo; recovery queued." : "Undo; recovery queued.";
    } catch (const std::exception &error) {
        status_ = error.what();
    }
}
Note *AppShell::selectedNote() {
    for (auto &n : document_.patterns[patternIndex_].notes)
        if (n.id == selected_ &&
            n.channelId ==
                document_.channels[std::min(channelIndex_, document_.channels.size() - 1)].id)
            return &n;
    return nullptr;
}
void AppShell::inspector() {
    ImGui::TextColored(ImVec4(.40f, .46f, .75f, 1), L("NOTE INSPECTOR"));
    if (auto *n = selectedNote()) {
        double hz = n->pitch.hz(document_.referenceHz), start = n->start.value(),
               length = n->duration.value(), velocity = n->velocity;
        bool edited = false;
        const double velocityLow = 0, velocityHigh = 1;
        if (ImGui::InputDouble(L("Frequency / Hz"), &hz, .01, 1, "%.9f") && std::isfinite(hz) &&
            hz > 0 && hz < 1e9) {
            n->pitch.value = n->pitch.binding == PitchBinding::AbsoluteHz
                                 ? hz
                                 : std::log2(hz / document_.referenceHz);
            n->pitch.exactRatio.reset();
            edited = true;
        }
        if (ImGui::InputDouble(L("Start / beats"), &start, .25, 1, "%.6f") &&
            std::isfinite(start) && start >= 0 && start < 100000) {
            n->start = Beat::fromDouble(start);
            edited = true;
        }
        if (ImGui::InputDouble(L("Length / beats"), &length, .25, 1, "%.6f") &&
            std::isfinite(length) && length > 0 && length < 100000) {
            n->duration = Beat::fromDouble(length);
            edited = true;
        }
        if (ImGui::SliderScalar(L("Velocity"), ImGuiDataType_Double, &velocity, &velocityLow,
                                &velocityHigh, "%.2f")) {
            n->velocity = velocity;
            edited = true;
        }
        ImGui::SetNextItemWidth(-1);
        edited |= ImGui::InputDouble(L("Glide cents"), &n->glideCents, 0, 0, "%.2f");
        n->glideCents = std::isfinite(n->glideCents) ? std::clamp(n->glideCents, -9600., 9600.) : 0;
        ImGui::SetNextItemWidth(-1);
        edited |= ImGui::InputDouble(L("Glide beats"), &n->glideBeats, 0, 0, "%.3f");
        n->glideBeats = std::isfinite(n->glideBeats) ? std::clamp(n->glideBeats, .001, 100000.) : 1;
        bool relative = n->pitch.binding == PitchBinding::RelativeToReference;
        if (ImGui::Checkbox(L("Follow project tuning"), &relative)) {
            n->pitch.binding =
                relative ? PitchBinding::RelativeToReference : PitchBinding::AbsoluteHz;
            n->pitch.value = relative ? std::log2(hz / document_.referenceHz) : hz;
            edited = true;
        }
        if (edited)
            stop();
        ImGui::TextUnformatted(
            describePitch(n->pitch.hz(document_.referenceHz), document_.referenceHz, flatNames_)
                .name.c_str());
        ImGui::Text(L("%.3f cents from A4"),
                    hzToCents(n->pitch.hz(document_.referenceHz), document_.referenceHz));
        if (hz >= 24000)
            ImGui::TextWrapped(L("Above Nyquist at 48 kHz: stored, but not played."));
        if(ImGui::Button(L("Note expression curves")))expressionEditorOpen_=true;
        if (ImGui::Button(L("Delete note"))) {
            auto &notes = document_.patterns[patternIndex_].notes;
            notes.erase(std::remove_if(notes.begin(), notes.end(),
                                       [&](auto &x) { return x.id == selected_; }),
                        notes.end());
            selected_.clear();
        }
    } else
        ImGui::TextWrapped(L("Select a note. Left click draws, right click deletes, drag moves, "
                             "drag the right edge resizes. Alt bypasses both snaps."));
}
void AppShell::roll() {
    auto nextRollControl=[&](const char *label,float extra=0.f) {
        ImGui::SameLine();
        const float width=ImGui::CalcTextSize(label).x+ImGui::GetStyle().FramePadding.x*2+extra;
        if(ImGui::GetCursorPosX()+width>ImGui::GetWindowWidth()-ImGui::GetStyle().WindowPadding.x)
            ImGui::NewLine();
    };

    ImGui::Begin("##roll-panel", nullptr,
                 ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove |
                     ImGuiWindowFlags_NoSavedSettings);
    ImGui::TextUnformatted(L(frequency_ ? "Frequency roll" : "Piano roll"));
    ImGui::SameLine();
    ImGui::SetNextItemWidth(125);
    if (ImGui::BeginCombo("##roll-pattern", document_.patterns[patternIndex_].name.c_str())) {
        for (std::size_t i = 0; i < document_.patterns.size(); ++i)
            if (std::any_of(document_.clips.begin(), document_.clips.end(),
                            [&](auto &c) {
                                return c.patternId == document_.patterns[i].id &&
                                       (c.channelId.empty() ||
                                        c.channelId == document_.channels[channelIndex_].id);
                            }) &&
                ImGui::Selectable(document_.patterns[i].name.c_str(), i == patternIndex_)) {
                patternIndex_ = i;
                selected_.clear();
            }
        ImGui::EndCombo();
    }
    ImGui::SameLine();
    ImGui::TextDisabled(" / %s / %s", document_.patterns[patternIndex_].name.c_str(),
                        document_.channels[channelIndex_].name.c_str());
    ImGui::SameLine();
    ImGui::SetNextItemWidth(180);
    if (ImGui::BeginCombo("##roll-track", document_.channels[channelIndex_].name.c_str())) {
        for (std::size_t i = 0; i < document_.channels.size(); ++i) {
            ImGui::PushID(int(i));
            if (ImGui::Selectable(document_.channels[i].name.c_str(), i == channelIndex_)) {
                keyboardOff();
                channelIndex_ = i;
                auto part =
                    std::find_if(document_.clips.begin(), document_.clips.end(),
                                 [&](auto &c) { return c.channelId == document_.channels[i].id; });
                if (part != document_.clips.end()) {
                    patternIndex_ =
                        std::find_if(document_.patterns.begin(), document_.patterns.end(),
                                     [&](auto &p) { return p.id == part->patternId; }) -
                        document_.patterns.begin();
                } else {
                    playlistVisible_ = true;
                }
                selected_.clear();
                noteSelection_.clear();
                copyPath(sfPath_, sf2Path());
            }
            ImGui::PopID();
        }
        ImGui::EndCombo();
    }
    assetDropTarget(channelIndex_);
    ImGui::SameLine();
    if (ImGui::Button(L("Playlist")))
        playlistVisible_ = true;
    ImGui::Separator();
    ImGui::Checkbox(L("Frequency view"), &frequency_);
    ImGui::SameLine();
    ImGui::Checkbox(L("Time snap"), &document_.timeSnap);
    ImGui::SameLine();
    ImGui::Checkbox(L("Pitch snap"), &document_.pitchSnap);
    ImGui::SameLine();
    if (document_.tuning.mode == "edo") {
        ImGui::SetNextItemWidth(90);
        ImGui::InputInt("EDO", &document_.edo);
        document_.edo = std::clamp(document_.edo, 1, 4096);
    }
    ImGui::SameLine();
    if (ImGui::Button(L("Tuning scale")))
        ImGui::OpenPopup("##tuning-scale");
    auto tuningMin=ImGui::GetItemRectMin(), tuningMax=ImGui::GetItemRectMax();
    tuningButtonBox_={tuningMin.x,tuningMin.y,tuningMax.x,tuningMax.y};
    tuningOpen_=false;
    if (ImGui::BeginPopup("##tuning-scale")) {
        tuningOpen_=true;
        if (ImGui::Selectable(L("Equal temperament"), document_.tuning.mode == "edo")) {
            document_.tuning.mode = "edo";
            document_.tuning.keyboardMapping.reset();
        }
        if (ImGui::Selectable(L("Just intonation (5-limit)"), document_.tuning.mode == "just"))
            document_.tuning = justScale();
        for (const char *family : {"Historical temperaments", "Arabic Jins", "Arabic Maqam", "Indian Thaat", "Turkish Makam"}) {
            bool menuOpen=ImGui::BeginMenu(L(family));
            if (std::string_view(family)=="Historical temperaments") { auto a=ImGui::GetItemRectMin(),b=ImGui::GetItemRectMax(); historicalMenuBox_={a.x,a.y,b.x,b.y}; }
            if (menuOpen) {
                for (const auto &preset : tuningPresets()) if (preset.family==family) {
                    if (ImGui::Selectable(L(preset.name.c_str()),document_.tuning.name==preset.name)) {
                        auto root=document_.tuning.rootCents;
                        document_.tuning=preset.scale;
                        document_.tuning.rootCents=root;
                    }
                    if (preset.name=="Werckmeister III") { auto a=ImGui::GetItemRectMin(),b=ImGui::GetItemRectMax(); werckPresetBox_={a.x,a.y,b.x,b.y}; }
                    if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s",L(preset.description.c_str()));
                }
                ImGui::EndMenu();
            }
        }
        ImGui::TextWrapped("%s",L("Preset changes affect the grid only; existing notes keep their pitch."));
        if (ImGui::Button(L("Import Scala .scl"))) {
            try { auto path=chooseScaleFile(); if(!path.empty()) importTuningFile(path); }
            catch(const std::exception &e) { status_=L(e.what()); }
        }
        ImGui::SameLine();
        if(ImGui::Button(L("Edit custom scale"))) {
            try {
                auto text=serializeScala(document_);
                scaleEditorText_.assign(1024*1024+1,0);
                std::copy(text.begin(),text.end(),scaleEditorText_.begin());
                scaleEditorError_.clear();ImGui::OpenPopup("##custom-scale-editor");
            } catch(const std::exception &e) {status_=L(e.what());}
        }
        {auto a=ImGui::GetItemRectMin(),b=ImGui::GetItemRectMax();scaleEditBox_={a.x,a.y,b.x,b.y};}
        if(ImGui::BeginPopup("##custom-scale-editor")) {
            ImGui::PushTextWrapPos(ImGui::GetCursorPosX()+520);
            ImGui::TextWrapped("%s",L("Edit Scala text: name, interval count, then ratios or decimal cents. Last interval is the repeat period."));
            ImGui::TextWrapped("%s",L("Applying preserves notes and root, and removes the old keyboard mapping."));
            ImGui::PopTextWrapPos();
            if(ImGui::InputTextMultiline("##scale-source",scaleEditorText_.data(),scaleEditorText_.size(),ImVec2(520,260))) {
                try {parseScala(scaleEditorText_.data());scaleEditorError_.clear();}
                catch(const std::exception &e) {scaleEditorError_=L(e.what());}
            }
            if(!scaleEditorError_.empty()) ImGui::TextWrapped("%s",scaleEditorError_.c_str());
            ImGui::BeginDisabled(!scaleEditorError_.empty());
            if(ImGui::Button(L("Apply scale"))) {
                try {
                    auto scale=parseScala(scaleEditorText_.data());
                    scale.rootCents=document_.tuning.rootCents;
                    document_.tuning=std::move(scale);ImGui::CloseCurrentPopup();
                } catch(const std::exception &e) {scaleEditorError_=L(e.what());}
            }
            {auto a=ImGui::GetItemRectMin(),b=ImGui::GetItemRectMax();scaleEditApplyBox_={a.x,a.y,b.x,b.y};}
            ImGui::EndDisabled();ImGui::SameLine();
            if(ImGui::Button(L("Cancel"))) ImGui::CloseCurrentPopup();
            {auto a=ImGui::GetItemRectMin(),b=ImGui::GetItemRectMax();scaleEditCancelBox_={a.x,a.y,b.x,b.y};}
            ImGui::EndPopup();
        }
        if(ImGui::Button(L("Copy Scala scale"))) {
            try { auto text=serializeScala(document_);ImGui::SetClipboardText(text.c_str());status_=L("Scala scale copied."); }
            catch(const std::exception &e) { status_=L(e.what()); }
        }
        {auto a=ImGui::GetItemRectMin(),b=ImGui::GetItemRectMax();scaleCopyBox_={a.x,a.y,b.x,b.y};}
        ImGui::SameLine();
        if(ImGui::Button(L("Export Scala .scl"))) {
            try {
                auto text=serializeScala(document_);auto path=chooseScaleExportFile();
                if(!path.empty()) {
                    exportTuningFile(path);
                    status_=L("Scala scale exported.");
                }
            } catch(const std::exception &e) { status_=L(e.what()); }
        }
        ImGui::PushTextWrapPos(ImGui::GetCursorPosX()+440);
        ImGui::TextWrapped("%s",L("SCL contains intervals only; root Hz, KBM and notes remain in the project."));
        ImGui::PopTextWrapPos();
        ImGui::BeginDisabled(document_.tuning.mode=="edo");
        if (ImGui::Button(L("Import Scala .kbm"))) {
            try { auto path=chooseKeyboardMappingFile(); if(!path.empty()) importTuningFile(path); }
            catch(const std::exception &e) { status_=L(e.what()); }
        }
        ImGui::EndDisabled();
        if(document_.tuning.keyboardMapping) {
            const auto &m=*document_.tuning.keyboardMapping;
            ImGui::Text(L("KBM: keys %d-%d; reference key %d = %.4f Hz"),m.firstKey,m.lastKey,m.referenceKey,m.referenceHz);
            ImGui::Text(L("Map size %d; middle %d; formal period %d"),m.size,m.middleKey,m.formalOctave);
            ImGui::TextWrapped("%s",L("KBM frequency is absolute. Unmapped keys are silent; existing notes keep their Hz."));
            if(ImGui::Button(L("Copy Scala mapping"))) {
                try {auto text=serializeKeyboardMapping(m);ImGui::SetClipboardText(text.c_str());status_=L("Scala mapping copied.");}
                catch(const std::exception &e) {status_=L(e.what());}
            }
            {auto a=ImGui::GetItemRectMin(),b=ImGui::GetItemRectMax();mappingCopyBox_={a.x,a.y,b.x,b.y};}
            ImGui::SameLine();
            if(ImGui::Button(L("Export Scala .kbm"))) {
                try {auto path=chooseScaleExportFile(true);if(!path.empty()){exportTuningFile(path);status_=L("Scala mapping exported.");}}
                catch(const std::exception &e){status_=L(e.what());}
            }
            ImGui::PushTextWrapPos(ImGui::GetCursorPosX()+440);
            ImGui::TextWrapped("%s",L("Export the matching SCL too; KBM alone contains no scale intervals."));
            ImGui::PopTextWrapPos();
            if(ImGui::Button(L("Remove keyboard mapping"))) document_.tuning.keyboardMapping.reset();
            auto a=ImGui::GetItemRectMin(), b=ImGui::GetItemRectMax(); mappingClearBox_={a.x,a.y,b.x,b.y};
        }
        if (document_.tuning.mode != "edo") {
            ImGui::TextUnformatted(document_.tuning.name.c_str());
            double root = document_.referenceHz * std::exp2(document_.tuning.rootCents / 1200);
            ImGui::SetNextItemWidth(160);
            ImGui::BeginDisabled(bool(document_.tuning.keyboardMapping));
            if (ImGui::InputDouble(L("Scale root Hz"), &root, 0, 0, "%.4f",
                                   ImGuiInputTextFlags_EnterReturnsTrue) &&
                std::isfinite(root) && root > 0 && root < 1000000)
                document_.tuning.rootCents = hzToCents(root, document_.referenceHz);
            ImGui::SameLine();
            if(ImGui::Button(L("Choose root note"))) {
                double midi=69+document_.tuning.rootCents/100;
                auto key=std::clamp(int(std::round(midi)),12,143);
                scaleRootClass_=key%12;scaleRootOctave_=key/12-1;
                scaleRootOffset_=std::clamp((midi-key)*100,-100.,100.);
                ImGui::OpenPopup("##scale-root-note");
            }
            {auto a=ImGui::GetItemRectMin(),b=ImGui::GetItemRectMax();scaleRootButtonBox_={a.x,a.y,b.x,b.y};}
            ImGui::EndDisabled();
            if(ImGui::BeginPopup("##scale-root-note")) {
                ImGui::SetNextItemWidth(100);
                ImGui::Combo(L("Root note"),&scaleRootClass_,"C\0C# / Db\0D\0D# / Eb\0E\0F\0F# / Gb\0G\0G# / Ab\0A\0A# / Bb\0B\0");
                ImGui::SetNextItemWidth(100);ImGui::InputInt(L("Octave"),&scaleRootOctave_);
                scaleRootOctave_=std::clamp(scaleRootOctave_,0,10);
                ImGui::SetNextItemWidth(150);ImGui::InputDouble(L("Root offset cents"),&scaleRootOffset_,0,0,"%.4f");
                double cents=(12*(scaleRootOctave_+1)+scaleRootClass_-69)*100.+scaleRootOffset_;
                double frequency=document_.referenceHz*std::exp2(cents/1200);
                bool valid=std::isfinite(scaleRootOffset_) && std::abs(scaleRootOffset_)<=100 && std::isfinite(frequency) && frequency>0 && frequency<1000000;
                if(valid) {
                    const char *names[]={"C",flatNames_?"Db":"C#","D",flatNames_?"Eb":"D#","E","F",flatNames_?"Gb":"F#","G",flatNames_?"Ab":"G#","A",flatNames_?"Bb":"A#","B"};
                    ImGui::Text("%s%d %+.4f cent  |  %.6f Hz",names[scaleRootClass_],scaleRootOctave_,scaleRootOffset_,frequency);
                }
                else ImGui::TextUnformatted(L("Enter a finite offset between -100 and +100 cents."));
                ImGui::TextUnformatted(L("Changes the grid root; existing notes keep their pitch."));
                ImGui::BeginDisabled(!valid || bool(document_.tuning.keyboardMapping));
                if(ImGui::Button(L("Apply root"))) { document_.tuning.rootCents=cents;root=frequency;ImGui::CloseCurrentPopup(); }
                {auto a=ImGui::GetItemRectMin(),b=ImGui::GetItemRectMax();scaleRootApplyBox_={a.x,a.y,b.x,b.y};}
                ImGui::EndDisabled();ImGui::SameLine();
                if(ImGui::Button(L("Cancel"))) ImGui::CloseCurrentPopup();
                {auto a=ImGui::GetItemRectMin(),b=ImGui::GetItemRectMax();scaleRootCancelBox_={a.x,a.y,b.x,b.y};}
                ImGui::EndPopup();
            }
            for (const auto &preset:tuningPresets()) if (preset.scale.name==document_.tuning.name && preset.scale.intervals==document_.tuning.intervals) {
                ImGui::PushTextWrapPos(ImGui::GetCursorPosX()+440);
                ImGui::TextWrapped("%s",L(preset.description.c_str()));
                ImGui::PopTextWrapPos();
                break;
            }
            if(document_.tuning.keyboardMapping)
                ImGui::TextUnformatted(L("Hz depends on KBM mapping; this table shows relative intervals."));
            auto degrees=scaleCents(document_.tuning);
            ImGui::BeginChild("##scale-intervals",ImVec2(440,180));
            if(ImGui::BeginTable("##tuning-degrees",4,ImGuiTableFlags_Borders|ImGuiTableFlags_RowBg)) {
                ImGui::TableSetupColumn(L("Degree"));ImGui::TableSetupColumn(L("Ratio / cents"));
                ImGui::TableSetupColumn(L("Cents"));ImGui::TableSetupColumn("Hz");ImGui::TableHeadersRow();
                ImGuiListClipper clipper;clipper.Begin(int(degrees.size()));
                while(clipper.Step()) for(int i=clipper.DisplayStart;i<clipper.DisplayEnd;++i) {
                    ImGui::TableNextRow();ImGui::TableNextColumn();ImGui::Text("%d",i);
                    ImGui::TableNextColumn();ImGui::TextUnformatted(i==0?"1/1":document_.tuning.intervals[i-1].c_str());
                    ImGui::TableNextColumn();ImGui::Text("%.4f",degrees[i]);
                    ImGui::TableNextColumn();
                    if(document_.tuning.keyboardMapping) ImGui::TextUnformatted("-");
                    else ImGui::Text("%.4f",root*std::exp2(degrees[i]/1200));
                }
                ImGui::EndTable();
            }
            ImGui::EndChild();
        }
        ImGui::EndPopup();
    }
    ImGui::SameLine();
    if (ImGui::Button(L("View settings")))
        ImGui::OpenPopup("##view-settings");
    if (ImGui::BeginPopup("##view-settings")) {
        ImGui::Checkbox(L("Note labels"), &showNoteLabels_);
        ImGui::Checkbox(L("Use flats"), &flatNames_);
        ImGui::SetNextItemWidth(120);
        ImGui::SliderFloat(L("Beat width"), &beatWidth_, 30, 260, "%.0f");
        ImGui::SameLine();
        ImGui::SetNextItemWidth(100);
        ImGui::SliderFloat(L("First beat"), &firstBeat_, 0, 64, "%.1f");
        ImGui::SetNextItemWidth(100);
        ImGui::SliderFloat(L("Low key"), &lowMidi_, 12, 119, "%.1f");
        ImGui::SameLine();
        ImGui::SetNextItemWidth(100);
        ImGui::SliderFloat(L("High key"), &highMidi_, 24, 143, "%.1f");
        auto editedClip =
            std::find_if(document_.clips.begin(), document_.clips.end(), [&](auto &c) {
                return c.patternId == document_.patterns[patternIndex_].id;
            });
        if (editedClip != document_.clips.end()) {
            double length = editedClip->length.value();
            ImGui::SameLine();
            ImGui::SetNextItemWidth(70);
            if (ImGui::InputDouble(L("Clip beats"), &length, 0, 0, "%.2f") &&
                std::isfinite(length) && length > 0 && length < 100000)
                editedClip->length = Beat::fromDouble(length);
        }
        if (highMidi_ < lowMidi_ + 6)
            highMidi_ = lowMidi_ + 6;
        ImGui::SameLine();
        ImGui::Checkbox(L("Harmonics"), &harmonics_);
        ImGui::SameLine();
        ImGui::SetNextItemWidth(95);
        ImGui::InputDouble(L("Root Hz"), &harmonicRoot_, 0, 0, "%.2f");
        ImGui::EndPopup();
    }
    ImGui::SetNextItemWidth(88);
    if (ImGui::BeginCombo(L("Time grid"), ("1/" + std::to_string(snapDivision_)).c_str())) {
        for (int division : {4, 8, 12, 16, 24, 32, 48, 64})
            if (ImGui::Selectable(("1/" + std::to_string(division)).c_str(),
                                  division == snapDivision_))
                snapDivision_ = division;
        ImGui::EndCombo();
    }
    nextRollControl(L("Quantize selected"));
    quantizePanel();
    nextRollControl(L("Transpose selected"));transposePanel();
    nextRollControl(L("Adjust selected velocity"));velocityAdjustPanel();
    nextRollControl(L("Repeat selected"));
    if(ImGui::Button(L("Repeat selected"))) duplicateSelectedNotes();
    {auto a=ImGui::GetItemRectMin(),b=ImGui::GetItemRectMax();duplicateNotesBox_={a.x,a.y,b.x,b.y};}
    if(ImGui::IsItemHovered()) ImGui::SetTooltip("%s",L("Ctrl+D: repeat current-track selection after its end; exact timing and pitch are preserved."));
    nextRollControl(L("Selection"));
    if(ImGui::Button(L("Selection"))) ImGui::OpenPopup("##note-selection");
    if(ImGui::BeginPopup("##note-selection")) {
        if(ImGui::MenuItem(L("Select current track"),"Ctrl+A")) {
            noteSelection_.clear();
            for(const auto &note:document_.patterns[patternIndex_].notes)
                if(note.channelId==document_.channels[channelIndex_].id) noteSelection_.insert(note.id);
            selected_=noteSelection_.empty() ? std::string{} : *noteSelection_.begin();
        }
        if(ImGui::MenuItem(L("Invert current track"),"Ctrl+I")) {
            auto old=effectiveNoteSelection();
            noteSelection_.clear();
            for(const auto &note:document_.patterns[patternIndex_].notes)
                if(note.channelId==document_.channels[channelIndex_].id && !old.contains(note.id)) noteSelection_.insert(note.id);
            selected_=noteSelection_.empty() ? std::string{} : *noteSelection_.begin();
        }
        if(ImGui::MenuItem(L("Clear selection"),"Esc")) {noteSelection_.clear();selected_.clear();}
        ImGui::Separator();
        ImGui::TextDisabled("%s",L("Roll edit shortcuts"));
        ImGui::TextUnformatted(L("Ctrl+C copy | Ctrl+X cut | Ctrl+V paste | Ctrl+D repeat"));
        ImGui::TextUnformatted(L("Ctrl+Shift+V paste at playback cursor"));
        ImGui::TextUnformatted(L("Home: return cursor and view to start"));
        ImGui::TextUnformatted(L("End: stop and locate arrangement end"));
        ImGui::TextUnformatted(L("Up/Down semitone | Shift octave | Ctrl 1 cent"));
        ImGui::EndPopup();
    }
    noteTimeTransformPanel();
    nextRollControl(L("Time signature"));
    if (ImGui::Button(L("Time signature")))
        ImGui::OpenPopup("##meter");
    if (ImGui::BeginPopup("##meter")) {
        ImGui::SetNextItemWidth(80);
        ImGui::InputInt(L("Numerator"), &meterNumerator_);
        ImGui::SetNextItemWidth(80);
        ImGui::InputInt(L("Denominator"), &meterDenominator_);
        meterNumerator_ = std::clamp(meterNumerator_, 1, 32);
        if (ImGui::Button(L("Apply at cursor")) && meterDenominator_ > 0 &&
            meterDenominator_ <= 32 && !(meterDenominator_ & (meterDenominator_ - 1))) {
            auto found =
                std::find_if(document_.markers.begin(), document_.markers.end(), [&](auto &m) {
                    return m.type == "meter" && std::abs(m.at.value() - seekBeat_) < 1e-8;
                });
            if (found == document_.markers.end()) {
                document_.markers.push_back({newId(), "meter", "", Beat::fromDouble(seekBeat_)});
                found = document_.markers.end() - 1;
            }
            found->numerator = meterNumerator_;
            found->denominator = meterDenominator_;
            ImGui::CloseCurrentPopup();
        }
        ImGui::EndPopup();
    }
    nextRollControl(L("Root note"),70.f);
    ImGui::SetNextItemWidth(70);
    const char *roots[] = {"C", "Db", "D", "Eb", "E", "F", "Gb", "G", "Ab", "A", "Bb", "B"};
    ImGui::BeginDisabled(bool(document_.tuning.keyboardMapping));
    if (ImGui::Combo(L("Root note"), &scaleRoot_, roots, 12)) {
        document_.tuning.rootCents = (scaleRoot_ - 9) * 100.;
    }
    ImGui::EndDisabled();
    nextRollControl(L("Scale / mode"),155.f);
    ImGui::SetNextItemWidth(155);
    if (ImGui::BeginCombo(L("Scale / mode"), document_.tuning.mode == "edo"
                                                 ? L("Chromatic")
                                                 : document_.tuning.name.c_str())) {
        if (ImGui::Selectable(L("Chromatic"))) {
            document_.tuning.mode = "edo";
            document_.tuning.keyboardMapping.reset();
        }
        for (auto mode :
             {"Major", "Minor", "Dorian", "Phrygian", "Lydian", "Mixolydian", "Locrian"})
            if (ImGui::Selectable(L(mode)))
                document_.tuning = modeScale(mode, scaleRoot_);
        ImGui::EndCombo();
    }
    ImGui::SameLine();
    auto meter = meterAt(document_, seekBeat_);
    ImGui::TextDisabled("%d/%d | %.2f", meter.numerator, meter.denominator, seekBeat_);
    auto size = ImGui::GetContentRegionAvail();
    size.y = std::max(120.f, size.y);
    auto origin = ImGui::GetCursorScreenPos();
    const float keyboard = 74;
    auto grid = ImVec2(origin.x + keyboard, origin.y + 28);
    float width = size.x - keyboard, height = std::max(16.f, size.y - 104);
    ImGui::InvisibleButton("##roll", size,
                           ImGuiButtonFlags_MouseButtonLeft | ImGuiButtonFlags_MouseButtonRight);
    assetDropTarget(channelIndex_);
    keyboardBox_ = {origin.x, grid.y, grid.x, grid.y + height};
    rollDropBox_ = {origin.x, origin.y, origin.x + size.x, origin.y + size.y};
    auto *draw = ImGui::GetWindowDrawList();
    draw->PushClipRect(origin, ImVec2(origin.x + size.x, origin.y + size.y), true);
    draw->AddRectFilled(origin, ImVec2(origin.x + size.x, origin.y + size.y),
                        light_ ? IM_COL32(252, 252, 254, 255) : IM_COL32(20, 50, 65, 255));
    auto y = [&](double hz) {
        double midi = 69 + 12 * std::log2(hz / document_.referenceHz);
        return grid.y + float((highMidi_ - midi) / (highMidi_ - lowMidi_)) * height;
    };
    auto x = [&](double beat) { return grid.x + float(beat - firstBeat_) * beatWidth_; };
    auto freqAt = [&](float py) {
        double midi = highMidi_ - (py - grid.y) / height * (highMidi_ - lowMidi_);
        return document_.referenceHz * std::exp2((midi - 69) / 12);
    };
    static const char *sharpNames[] = {"C",  "C#", "D",  "D#", "E",  "F",
                                       "F#", "G",  "G#", "A",  "A#", "B"};
    static const char *flatNames[] = {"C",  "Db", "D",  "Eb", "E",  "F",
                                      "Gb", "G",  "Ab", "A",  "Bb", "B"};
    auto names = flatNames_ ? flatNames : sharpNames;
    for (int key = int(std::floor(lowMidi_)); key <= int(std::ceil(highMidi_)); ++key) {
        float py = y(document_.referenceHz * std::exp2((key - 69 - .5) / 12.0));
        float next = y(document_.referenceHz * std::exp2((key - 69 + .5) / 12.0));
        int pc = ((key % 12) + 12) % 12;
        bool black = pc == 1 || pc == 3 || pc == 6 || pc == 8 || pc == 10;
        draw->AddRectFilled(
            ImVec2(origin.x, next), ImVec2(grid.x, py),
            key == activeKey_ ? IM_COL32(114, 144, 229, 255)
            : black           ? IM_COL32(65, 71, 87, 255)
                    : (light_ ? IM_COL32(237, 240, 246, 255) : IM_COL32(105, 117, 136, 255)));
        draw->AddRectFilled(
            ImVec2(grid.x, next), ImVec2(grid.x + width, py),
            light_ ? (black ? IM_COL32(241, 243, 248, 255) : IM_COL32(251, 252, 254, 255))
                   : (black ? IM_COL32(24, 30, 42, 255) : IM_COL32(29, 36, 49, 255)));
        draw->AddLine(ImVec2(origin.x, py), ImVec2(grid.x + width, py),
                      light_ ? IM_COL32(214, 220, 230, 210) : IM_COL32(46, 57, 73, 190));
        char label[64];
        if (frequency_)
            std::snprintf(label, sizeof(label), "%.1f",
                          document_.referenceHz * std::exp2((key - 69) / 12.0));
        else
            std::snprintf(label, sizeof(label), "%s%d", names[pc], key / 12 - 1);
        if (py - next > 8)
            draw->AddText(
                ImGui::GetFont(), std::min(12.f, py - next - 1), ImVec2(origin.x + 5, next),
                (black || !light_) ? IM_COL32(230, 234, 241, 255) : IM_COL32(76, 85, 102, 255),
                label);
    }
    if (document_.pitchSnap && !(document_.tuning.mode == "edo" && document_.edo == 12)) {
        for (auto hz :
             tuningGrid(document_, document_.referenceHz * std::exp2((lowMidi_ - 69) / 12),
                        document_.referenceHz * std::exp2((highMidi_ - 69) / 12))) {
            float py = y(hz);
            draw->AddLine(ImVec2(grid.x, py), ImVec2(grid.x + width, py),
                          light_ ? IM_COL32(115, 129, 173, 30) : IM_COL32(91, 101, 169, 60));
        }
    }
    auto mouse = ImGui::GetIO().MousePos;
    double step = 4. / snapDivision_, endBeat = firstBeat_ + width / beatWidth_;
    if (step * beatWidth_ < 6)
        step = std::max(step, 1.);
    for (double at = std::floor(firstBeat_ / step) * step; at <= endBeat; at += step) {
        float px = x(at);
        draw->AddLine(ImVec2(px, grid.y), ImVec2(px, grid.y + height),
                      light_ ? IM_COL32(224, 229, 237, 180) : IM_COL32(29, 66, 82, 180));
    }
    double bar = meterAt(document_, firstBeat_).barStart;
    for (int n = 0; n < 2000 && bar <= endBeat; ++n) {
        auto meter = meterAt(document_, bar + 1e-8);
        double next = bar + meter.numerator * 4. / meter.denominator;
        for (auto &mark : document_.markers)
            if (mark.type == "meter" && mark.at.value() > bar + 1e-7 && mark.at.value() < next)
                next = mark.at.value();
        for (int beat = 0; beat < meter.numerator; ++beat) {
            double at = bar + beat * 4. / meter.denominator;
            if (at >= next)
                break;
            float px = x(at);
            draw->AddLine(ImVec2(px, grid.y), ImVec2(px, grid.y + height),
                          beat == 0 ? IM_COL32(100, 145, 160, 210) : IM_COL32(85, 115, 140, 110));
        }
        char label[32];
        std::snprintf(label, sizeof(label), "%d", meter.bar);
        draw->AddText(ImVec2(x(bar) + 4, origin.y + 3), IM_COL32(130, 155, 170, 255), label);
        bar = next;
    }
    if(recordingPunchEnabled_)drawPunchRange(draw,ImVec2(grid.x,origin.y),width,height+28,28,firstBeat_,beatWidth_,punchInBeat_,punchOutBeat_);
    bool overRuler = ImGui::IsItemHovered() && mouse.x >= grid.x && mouse.x < grid.x + width &&
                     mouse.y >= origin.y && mouse.y < grid.y;
    if (overRuler && ImGui::IsMouseClicked(ImGuiMouseButton_Left))
        setPlaybackCursor(firstBeat_ + (mouse.x - grid.x) / beatWidth_);
    double cursorBeat = playbackBeat();
    auto cursorX = x(cursorBeat);
    draw->AddTriangleFilled(ImVec2(cursorX - 5, grid.y - 10), ImVec2(cursorX + 5, grid.y - 10),
                            ImVec2(cursorX, grid.y - 3), IM_COL32(242, 185, 92, 255));
    if (!playing_)
        draw->AddLine(ImVec2(cursorX, grid.y), ImVec2(cursorX, grid.y + height),
                      IM_COL32(242, 185, 92, 150));
    if (harmonics_ && std::isfinite(harmonicRoot_) && harmonicRoot_ > 0) {
        double maxHz = freqAt(grid.y);
        int count = int(std::min(512.0, std::floor(maxHz / harmonicRoot_)));
        for (int k = 1; k <= count; ++k) {
            float py = y(k * harmonicRoot_);
            if (py < grid.y || py > grid.y + height)
                continue;
            draw->AddLine(ImVec2(grid.x, py), ImVec2(grid.x + width, py),
                          IM_COL32(207, 158, 85, 180));
            char label[48];
            std::snprintf(label, sizeof(label), "H%d %.2f Hz", k, k * harmonicRoot_);
            draw->AddText(ImVec2(grid.x + 6, py - 13), IM_COL32(232, 184, 107, 220), label);
        }
    }

    bool overKeyboard = ImGui::IsItemHovered() && mouse.x >= origin.x && mouse.x < grid.x &&
                        mouse.y >= grid.y && mouse.y <= grid.y + height;
    if (overKeyboard && ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
        auto key = int(std::round(69 + 12 * std::log2(freqAt(mouse.y) / document_.referenceHz)));
        auditionKey(key);
    }
    if (overKeyboard && ImGui::IsMouseDown(ImGuiMouseButton_Left) && activeKey_ >= 0) {
        auto key = int(std::round(69 + 12 * std::log2(freqAt(mouse.y) / document_.referenceHz)));
        if (key != activeKey_) {
            auditionKey(key);
        }
    }
    if (keyboardId_ && ImGui::IsMouseReleased(ImGuiMouseButton_Left))
        keyboardOff();
    const float noteHalf = std::clamp(height / (highMidi_ - lowMidi_) * .43f, 5.f, 10.f);
    int hit = -1;
    float nearestDistance = 9;
    auto &notes = document_.patterns[patternIndex_].notes;
    std::unordered_map<double,PitchLabel> framePitchLabels;
    if(showNoteLabels_ && rollPitchCache_)framePitchLabels.reserve(128);
    for (size_t i = 0; i < notes.size(); ++i) {
        auto &n = notes[i];
        float left = x(n.start.value()), right = x(n.start.value() + n.duration.value());
        if (right < grid.x || left > grid.x + width)continue;
        const double noteHz=n.pitch.hz(document_.referenceHz);
        const float py=y(noteHz);
        if(py < grid.y || py > grid.y + height)continue;
        bool ghost = n.channelId != document_.channels[channelIndex_].id;
        bool selected = n.id == selected_ || noteSelection_.contains(n.id);
        draw->AddRectFilled(ImVec2(std::max(grid.x, left), py - noteHalf),
                            ImVec2(std::min(grid.x + width, right), py + noteHalf),
                            ghost ? IM_COL32(93, 110, 130, 150)
                                  : (selected ? IM_COL32(168, 159, 255, 255)
                                              : (light_ ? IM_COL32(101, 128, 206, 255)
                                                        : IM_COL32(142, 197, 171, 255))),
                            3);
        if (n.glideCents != 0) {
            auto targetX = x(n.start.value() + std::min(n.glideBeats, n.duration.value()));
            auto targetY = y(n.pitch.hz(document_.referenceHz) * std::exp2(n.glideCents / 1200));
            draw->AddLine(ImVec2(left, py), ImVec2(targetX, targetY), IM_COL32(243, 188, 92, 240),
                          2);
            draw->AddCircleFilled(ImVec2(targetX, targetY), 3, IM_COL32(243, 188, 92, 240));
        }
        if (showNoteLabels_ && right - left > 8) {
            PitchLabel uncached;
            const PitchLabel *pitch;
            if(rollPitchCache_){
                auto found=framePitchLabels.find(noteHz);
                if(found==framePitchLabels.end())found=framePitchLabels.emplace(noteHz,describePitch(noteHz,document_.referenceHz,flatNames_)).first;
                pitch=&found->second;
            }else {uncached=describePitch(noteHz,document_.referenceHz,flatNames_);pitch=&uncached;}
            const auto &text=frequency_?pitch->frequency:pitch->name;
            // Text belongs to the note rectangle: no callout, backing box or displaced hit area.
            ImVec4 clip(std::max(grid.x, left + 2), py - noteHalf,
                        std::min(grid.x + width, right - 2), py + noteHalf);
            if (clip.z > clip.x)
                draw->AddText(ImGui::GetFont(), std::min(13.f, noteHalf * 2 - 2),
                              ImVec2(left + 3, py - noteHalf + 1),
                              (light_ ? IM_COL32(250, 252, 255, ghost ? 180 : 255)
                                      : IM_COL32(18, 43, 46, ghost ? 180 : 255)),
                              text.c_str(), nullptr, 0.f, &clip);
        }
        if (!ghost && mouse.x >= left && mouse.x <= right &&
            std::abs(mouse.y - py) <= nearestDistance) {
            hit = int(i);
            nearestDistance = std::abs(mouse.y - py);
        }
    }
    if (hit >= 0 && ImGui::IsItemHovered()) {
        auto text = describePitch(notes[std::size_t(hit)].pitch.hz(document_.referenceHz),
                                  document_.referenceHz, flatNames_);
        ImGui::BeginTooltip();
        ImGui::TextUnformatted(text.name.c_str());
        ImGui::Text("%.9f Hz", notes[std::size_t(hit)].pitch.hz(document_.referenceHz));
        ImGui::EndTooltip();
    }
    if (playing_) {
        float px = x(playbackBeat());
        draw->AddLine(ImVec2(px, grid.y), ImVec2(px, grid.y + height), IM_COL32(243, 223, 145, 255),
                      2);
    }
    float velocityTop = grid.y + height + 18;
    draw->AddRectFilled(ImVec2(origin.x, grid.y + height + 2),
                        ImVec2(origin.x + size.x, origin.y + size.y),
                        light_ ? IM_COL32(235, 239, 247, 255) : IM_COL32(19, 25, 35, 255));
    draw->AddText(ImVec2(origin.x + 6, velocityTop),
                  light_ ? IM_COL32(93, 107, 132, 255) : IM_COL32(157, 171, 195, 255),
                  L("Velocity"));
    for (auto &note : notes) {
        float px = x(note.start.value());
        if (px < grid.x || px > grid.x + width)
            continue;
        float bottom = origin.y + size.y - 6, top = bottom - float(note.velocity) * 44;
        auto color = note.channelId == document_.channels[channelIndex_].id
                         ? IM_COL32(101, 128, 206, 230)
                         : IM_COL32(160, 174, 197, 150);
        draw->AddRectFilled(ImVec2(px, top), ImVec2(px + 5, bottom), color, 2);
        draw->AddCircleFilled(ImVec2(px + 2.5f, top), 3, color);
    }
    draw->PopClipRect();
    bool inside = ImGui::IsItemHovered() && mouse.x >= grid.x && mouse.x <= grid.x + width &&
                  mouse.y >= grid.y && mouse.y <= grid.y + height;
    auto snapBeat = [&](double b) {
        b = std::max(0.0, b);
        return document_.timeSnap && !ImGui::GetIO().KeyAlt
                   ? std::round(b * snapDivision_ / 4) * 4 / snapDivision_
                   : b;
    };
    auto snapHz = [&](double hz) {
        return document_.pitchSnap && !ImGui::GetIO().KeyAlt ? tuningSnap(hz, document_) : hz;
    };
    if (inside && ImGui::IsMouseClicked(ImGuiMouseButton_Right) && hit >= 0) {
        notes.erase(notes.begin() + hit);
        selected_.clear();
    }
    if (inside && ImGui::GetIO().KeyCtrl && hit < 0 && ImGui::IsMouseClicked(0)) {
        selecting_ = true;
        selectX_ = mouse.x;
        selectY_ = mouse.y;
        noteSelection_.clear();
        selected_.clear();
    }
    if (selecting_) {
        float left = std::min(selectX_, mouse.x), right = std::max(selectX_, mouse.x),
              top = std::min(selectY_, mouse.y), bottom = std::max(selectY_, mouse.y);
        draw->AddRectFilled(ImVec2(left, top), ImVec2(right, bottom), IM_COL32(132, 157, 204, 40));
        draw->AddRect(ImVec2(left, top), ImVec2(right, bottom), IM_COL32(145, 179, 225, 220));
        noteSelection_.clear();
        for (auto &note : notes)
            if (note.channelId == document_.channels[channelIndex_].id &&
                x(note.start.value()) <= right &&
                x(note.start.value() + note.duration.value()) >= left &&
                y(note.pitch.hz(document_.referenceHz)) >= top &&
                y(note.pitch.hz(document_.referenceHz)) <= bottom)
                noteSelection_.insert(note.id);
        if (!ImGui::IsMouseDown(0)) {
            selecting_ = false;
            if (!noteSelection_.empty())
                selected_ = *noteSelection_.begin();
        }
    }
    bool inVelocity = ImGui::IsItemHovered() && mouse.x >= grid.x && mouse.x < grid.x + width &&
                      mouse.y >= velocityTop && mouse.y < origin.y + size.y;
    if (inVelocity && ImGui::IsMouseClicked(0)) {
        velocityBefore_ = document_;
        velocityDragging_ = true;
    }
    if (velocityDragging_) {
        if (ImGui::IsMouseDown(0)) {
            for (auto &note : notes)
                if (note.channelId == document_.channels[channelIndex_].id &&
                    std::abs(x(note.start.value()) - mouse.x) < 8)
                    note.velocity =
                        std::clamp(double(origin.y + size.y - 6 - mouse.y) / 44, .01, 1.);
        } else {
            velocityDragging_ = false;
            changed(velocityBefore_);
        }
    }
    if ((inside || inVelocity) && !ImGui::GetIO().WantTextInput && !ImGui::IsAnyItemActive() &&
        !ImGui::IsPopupOpen(nullptr,ImGuiPopupFlags_AnyPopupId) && !dragging_ && !selecting_ &&
        !velocityDragging_ && !rangeDragging_) {
        if (!ImGui::IsAnyItemActive() && !ImGui::IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopupId) &&
            !dragging_ && !selecting_ && !velocityDragging_ && !rangeDragging_ &&
            !ImGui::GetIO().KeyAlt && !(ImGui::GetIO().KeyCtrl && ImGui::GetIO().KeyShift)) {
            if(ImGui::GetIO().KeyCtrl && !ImGui::GetIO().KeyShift && ImGui::IsKeyPressed(ImGuiKey_D,false))
                duplicateSelectedNotes();
            const int direction = int(ImGui::IsKeyPressed(ImGuiKey_UpArrow, false)) -
                                  int(ImGui::IsKeyPressed(ImGuiKey_DownArrow, false));
            if (direction) {
                auto selection = effectiveNoteSelection();
                try {
                    auto next = document_;
                    const double cents = direction * (ImGui::GetIO().KeyShift ? 1200. :
                                                       ImGui::GetIO().KeyCtrl ? 1. : 100.);
                    auto count = transposeNotes(next.patterns[patternIndex_], selection,
                                               document_.channels[channelIndex_].id, cents,
                                               document_.referenceHz);
                    validate(next);
                    if (count) document_.patterns[patternIndex_] = std::move(next.patterns[patternIndex_]);
                } catch (const std::exception &e) { status_ = e.what(); }
            }
        }
        if(ImGui::IsKeyPressed(ImGuiKey_Home,false) && !ImGui::GetIO().KeyCtrl && !ImGui::GetIO().KeyAlt) {
            try {setPlaybackCursor(0);firstBeat_=0;} catch(const std::exception &e) {status_=e.what();}
        }
        if(ImGui::IsKeyPressed(ImGuiKey_End,false) && !ImGui::GetIO().KeyCtrl && !ImGui::GetIO().KeyAlt) {
            double end = 8;
            for (const auto &clip : document_.clips)
                end = std::max(end, clip.start.value() + clip.length.value());
            stop();
            setPlaybackCursor(end);
            firstBeat_ = float(std::max(0., end - width / beatWidth_ * .8));
        }
        if(!dragging_ && !velocityDragging_ && !rangeDragging_ && ImGui::GetIO().KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_Q)) {
            quantizeDivision_=snapDivision_;ImGui::OpenPopup("##quantize");
        }
        if (ImGui::GetIO().KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_A)) {
            noteSelection_.clear();
            for (auto &note : notes)
                if (note.channelId == document_.channels[channelIndex_].id)
                    noteSelection_.insert(note.id);
            selected_=noteSelection_.empty() ? std::string{} : *noteSelection_.begin();
        }
        if(ImGui::GetIO().KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_I,false)) {
            auto old=effectiveNoteSelection();
            noteSelection_.clear();
            for(const auto &note:notes)
                if(note.channelId==document_.channels[channelIndex_].id && !old.contains(note.id)) noteSelection_.insert(note.id);
            selected_=noteSelection_.empty() ? std::string{} : *noteSelection_.begin();
        }
        if(ImGui::IsKeyPressed(ImGuiKey_Escape,false)) {noteSelection_.clear();selected_.clear();}
        if (ImGui::GetIO().KeyCtrl && (ImGui::IsKeyPressed(ImGuiKey_C,false) || ImGui::IsKeyPressed(ImGuiKey_X,false))) {
            const auto selection=effectiveNoteSelection();
            std::vector<Note> copied;
            for (auto &note : notes)
                if (note.channelId==document_.channels[channelIndex_].id &&
                    selection.contains(note.id))
                    copied.push_back(note);
            const bool cutting=ImGui::IsKeyPressed(ImGuiKey_X,false);
            if(!cutting || !copied.empty()) noteClipboard_=std::move(copied);
            if(cutting && std::any_of(notes.begin(),notes.end(),[&](const auto &n){return n.channelId==document_.channels[channelIndex_].id && selection.contains(n.id);})) {
                std::unordered_set<std::string> cutIds;
                for(const auto &note:noteClipboard_) cutIds.insert(note.id);
                std::erase_if(notes,[&](const auto &note){return cutIds.contains(note.id);});
                noteSelection_.clear();selected_.clear();
            }
        }
        if (ImGui::GetIO().KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_V) && !noteClipboard_.empty()) {
            try {
                auto next=document_;
                auto ids=pasteNotes(next.patterns[patternIndex_],noteClipboard_,document_.channels[channelIndex_].id,
                                   Beat::fromDouble(ImGui::GetIO().KeyShift ? playbackBeat() : snapBeat(firstBeat_+(mouse.x-grid.x)/beatWidth_)));
                validate(next);
                if(!ids.empty()) {
                    document_.patterns[patternIndex_]=std::move(next.patterns[patternIndex_]);
                    noteSelection_.clear();noteSelection_.insert(ids.begin(),ids.end());selected_=ids.front();
                }
            } catch(const std::exception &e) {status_=e.what();}
        }
        if (ImGui::IsKeyPressed(ImGuiKey_Delete)) {
            const auto selection=effectiveNoteSelection();
                std::erase_if(notes, [&](auto &note) {
                return note.channelId == document_.channels[channelIndex_].id &&
                       selection.contains(note.id);
            });
            noteSelection_.clear();
            selected_.clear();
        }
    }
    if (inside && !selecting_ && !(ImGui::GetIO().KeyCtrl && hit < 0) &&
        ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
        dragBefore_ = document_;
        if (hit < 0) {
            Note n{newId(),
                   Beat::fromDouble(snapBeat(firstBeat_ + (mouse.x - grid.x) / beatWidth_)),
                   Beat::fromDouble(lastNoteLength_),
                   Pitch{PitchBinding::AbsoluteHz, snapHz(freqAt(mouse.y)), {}},
                   .75,
                   document_.channels[channelIndex_].id};
            notes.push_back(n);
            hit = int(notes.size() - 1);
        } else if (ImGui::GetIO().KeyCtrl) {
            auto copy = notes[size_t(hit)];
            copy.id = newId();
            notes.push_back(copy);
            hit = int(notes.size() - 1);
        }
        auto &n = notes[size_t(hit)];
        if (!noteSelection_.contains(n.id))
            noteSelection_.clear();
        noteSelection_.insert(n.id);
        selected_ = n.id;
        dragStart_ = n.start;
        dragDuration_ = n.duration;
        dragHz_ = n.pitch.hz(document_.referenceHz);
        dragX_ = mouse.x;
        dragY_ = mouse.y;
        resizing_ = mouse.x >= x(n.start.value() + n.duration.value()) - 8;
        dragging_ = true;
    }
    if (dragging_ && ImGui::IsMouseDown(ImGuiMouseButton_Left) &&
        ImGui::IsMouseDragging(ImGuiMouseButton_Left, 2.f)) {
        if (auto *anchor = selectedNote()) {
            double delta = (mouse.x - dragX_) / beatWidth_;
            double moved = snapBeat(dragStart_.value() + delta) - dragStart_.value();
            double minStart = dragStart_.value();
            std::unordered_map<std::string, const Note *> dragSources;
            dragSources.reserve(noteSelection_.size());
            for (auto &original : dragBefore_.patterns[patternIndex_].notes)
                if (original.channelId == document_.channels[channelIndex_].id &&
                    noteSelection_.contains(original.id))
                {
                    minStart = std::min(minStart, original.start.value());
                    dragSources.emplace(original.id, &original);
                }
            moved = std::max(-minStart, moved);
            bool pitchMoved = std::abs(mouse.y - dragY_) >= 2.f;
            double target = pitchMoved ? snapHz(
                dragHz_ * std::exp2(-(mouse.y - dragY_) / height * (highMidi_ - lowMidi_) / 12)) : dragHz_;
            double ratio = target / dragHz_;
            for (auto &note : notes)
                if (note.channelId == document_.channels[channelIndex_].id &&
                    noteSelection_.contains(note.id)) {
                    const auto found = dragSources.find(note.id);
                    const Note *source = found == dragSources.end() ? nullptr : found->second;
                    if (!source && note.id != selected_)continue;
                    double start = source ? source->start.value() : dragStart_.value(),
                           duration = source ? source->duration.value() : dragDuration_.value(),
                           hz = source ? source->pitch.hz(document_.referenceHz) : dragHz_;
                    if (resizing_)
                        note.duration =
                            Beat::fromDouble(std::max(.0625, snapBeat(duration + delta)));
                    else {
                        note.start = Beat::fromDouble(std::max(0., start + moved));
                        if (pitchMoved) {
                            note.pitch.value = note.pitch.binding == PitchBinding::AbsoluteHz
                                                   ? hz * ratio
                                                   : std::log2(hz * ratio / document_.referenceHz);
                            note.pitch.exactRatio.reset();
                        } else if (source) {
                            note.pitch = source->pitch;
                        } else {
                            note.pitch.value = note.pitch.binding == PitchBinding::AbsoluteHz
                                                   ? hz : std::log2(hz / document_.referenceHz);
                        }
                    }
                }
        }
    }
    if (dragging_ && ImGui::IsMouseReleased(ImGuiMouseButton_Left)) {
        dragging_ = false;
        if (auto *note = selectedNote())
            lastNoteLength_ = note->duration.value();
        changed(std::move(dragBefore_));
    }
    if ((inside || overKeyboard) && ImGui::GetIO().MouseWheel != 0) {
        auto &io = ImGui::GetIO();
        if (io.KeyAlt) {
            double span = highMidi_ - lowMidi_,
                   ratio = std::clamp(double(mouse.y - grid.y) / height, 0.0, 1.0);
            double anchor = highMidi_ - ratio * span;
            span = std::clamp(span * std::pow(1.15, -io.MouseWheel), 2.0, 131.0);
            double high = anchor + ratio * span, low = high - span;
            if (low < 12) {
                high += 12 - low;
                low = 12;
            }
            if (high > 143) {
                low -= high - 143;
                high = 143;
            }
            lowMidi_ = float(low);
            highMidi_ = float(high);
        } else if (io.KeyCtrl)
            beatWidth_ = std::clamp(beatWidth_ + io.MouseWheel * 10, 30.f, 260.f);
        else {
            float span = highMidi_ - lowMidi_;
            lowMidi_ = std::clamp(lowMidi_ + io.MouseWheel * 3, 12.f, 143.f - span);
            highMidi_ = lowMidi_ + span;
        }
    }
    ImGui::End();
}
void AppShell::reloadPlugins() {
    if(!pluginFailure_ || recorder_ || midiTake_ || exportFuture_.valid())return;
    try{play();if(playing_)pluginFailure_=false;}catch(const std::exception &e){status_=e.what();pluginFailure_=true;}
}
void AppShell::handlePluginFailure() {
    const auto cursor=playbackBeat();
    // If stop acknowledgement fails, uninitialization joins callbacks before freeing sources.
    const bool lostDevice=device_ && !device_->stop();
    if(lostDevice)device_.reset();
    if(auditionDevice_ && !auditionDevice_->stop())auditionDevice_.reset();
    if(recorder_)finishRecording(true);
    stop();seekBeat_=cursor;preparedDocument_.reset();
    engine_.releasePrepared();auditionEngine_.releasePrepared();
    if(lostDevice && !headlessAudio_){try{device_=std::make_unique<MiniaudioBackend>(engine_,audioSettings_);}catch(...){}}
    pluginFailure_=true;
    status_="Plugin processing failed. Playback stopped.";
}
void AppShell::draw() {
    pollWaveform();
    pluginMainTasks_.pump();
    if(auto error=recoveryWriter_.takeError();!error.empty())status_="Recovery save failed: "+error;
    patternIndex_ = std::min(patternIndex_, document_.patterns.size() - 1);
    mixEdited_ = false;
    midiTick();
    engine_.mainThreadTick();
    preserveRetiredSourceStates();
    if(engine_.takePreviousSourceError())status_="Outgoing plugin failed; replacement continues.";
    pluginAutomationTick();
    if (engine_.takePluginStateDirty()) pluginStateUnsaved_ = true;
    if (engine_.takePluginProcessingError()) {
        const auto reason=engine_.processingErrorReason();
        handlePluginFailure(); // Destroy failed instances outside the audio thread.
        status_=reason;
    }
    if (engine_.takePluginRestartRequest()) {
        if(recorder_)finishRecording(true);
        seekBeat_ = playbackBeat();
        stop();
        preparedDocument_.reset();
        try {
            engine_.captureStates(document_);
            status_ = "Plugin restart requested. Playback stopped; play again to rebuild.";
        } catch (const std::exception &e) {status_ = e.what();}
    }
    if (engine_.takePlanRejection()) {
        if(recorder_)finishRecording(true);
        seekBeat_ = playbackBeat();
        stop();
        preparedDocument_.reset();
        status_ = "Playback stopped: live update exceeds the supported scope.";
    }
    pollPlaybackCompilation();
    auditionEngine_.mainThreadTick();
    if (auditionEngine_.takePluginStateDirty()) pluginStateUnsaved_ = true;
    if (auditionEngine_.takePluginProcessingError()){const auto reason=auditionEngine_.processingErrorReason();handlePluginFailure();status_=reason;}
    const auto &frameIo=ImGui::GetIO();
    bool frameSnapshot=playing_ || enginePreviewing_ || bool(recorder_) || bool(midiTake_) || bool(pluginTake_) || exportFuture_.valid() || ImGui::IsAnyItemActive() || dragging_ || clipDragging_ || rangeDragging_ || velocityDragging_ || automationDragging_ || bool(mixBefore_) || !frameIo.InputQueueCharacters.empty() || frameIo.MouseWheel!=0 || frameIo.MouseWheelH!=0;
    for(int button=0;button<5;++button)frameSnapshot=frameSnapshot || ImGui::IsMouseDown(button) || ImGui::IsMouseClicked(button) || ImGui::IsMouseReleased(button);
    bool keyInput=false;
    // Named keys also include mouse aliases; those are handled separately below.
    for(int key=ImGuiKey_NamedKey_BEGIN;key<ImGuiKey_NamedKey_END;++key) {
        if(key>=ImGuiKey_MouseLeft && key<=ImGuiKey_MouseWheelY)continue;
        keyInput=keyInput || ImGui::IsKeyDown(ImGuiKey(key)) || ImGui::IsKeyReleased(ImGuiKey(key));
    }
    frameSnapshot=frameSnapshot || keyInput;
    // A stopped note drag already owns its start snapshot and commits on release.
    bool otherMouse=false;for(int button=1;button<5;++button)otherMouse=otherMouse || ImGui::IsMouseDown(button) || ImGui::IsMouseClicked(button) || ImGui::IsMouseReleased(button);
    if(dragging_ && !playing_ && !paused_ && (!enginePreviewing_ || (channelIndex_<document_.channels.size() && document_.channels[channelIndex_].kind!="clap" && document_.channels[channelIndex_].kind!="vst3")) && !recorder_ && !midiTake_ && !pluginTake_ && !exportFuture_.valid() && !clipDragging_ && !rangeDragging_ && !velocityDragging_ && !automationDragging_ && !mixBefore_ && !keyInput && !otherMouse && frameIo.InputQueueCharacters.empty() && frameIo.MouseWheel==0 && frameIo.MouseWheelH==0)frameSnapshot=false;
    Document before;
    if(frameSnapshot)before=document_;
    else {before.bpm=document_.bpm;before.referenceHz=document_.referenceHz;}
    bool wasDragging = dragging_ || clipDragging_ || rangeDragging_ || velocityDragging_ || automationDragging_;
    editCommitted_ = false;
    ImGui::BeginDisabled(bool(midiTake_));
    for (auto &box : trackDropBoxes_)
        box = {};
    auto *viewport = ImGui::GetMainViewport();
    ImGui::SetNextWindowPos(viewport->Pos);
    ImGui::SetNextWindowSize(ImVec2(viewport->Size.x, transportHeight_));
    if (ImGui::Begin("##transport", nullptr,
                     ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove |
                         ImGuiWindowFlags_NoSavedSettings)) {
        auto nextControl=[&](const char *label,float extra=0.f) {
            ImGui::SameLine();
            float width=ImGui::CalcTextSize(label).x+ImGui::GetStyle().FramePadding.x*2+extra;
            if(ImGui::GetCursorPosX()+width>ImGui::GetWindowWidth()-ImGui::GetStyle().WindowPadding.x)
                ImGui::NewLine();
        };
        ImGui::TextColored(ImVec4(.40f, .46f, .75f, 1), "CENTWEAVE");
        if (hasUnsavedChanges()) {
            nextControl(L("Unsaved changes"));
            ImGui::TextColored(ImVec4(1.f,.72f,.35f,1.f),"* %s",L("Unsaved changes"));
        }
        nextControl(playing_ ? L("Pause") : L("Play"));
        if (ImGui::Button(playing_ ? L("Pause") : L("Play"))) {
            try {
                if (midiTake_) finishMidiRecording(true); else toggleTransport();
            } catch (const std::exception &e) {
                status_ = e.what();
            }
        }
        nextControl(L("Stop"));
        if (ImGui::Button(L("Stop"))){
            const bool monitor=inputSession_ && !recorder_;
            stop();
            if(monitor)try{startInputSession(nullptr,false);}catch(const std::exception &e){inputError_=e.what();}
        }
        nextControl(L("Loop"));
        ImGui::BeginDisabled(bool(pluginTake_));
        if (ImGui::Checkbox(L("Loop"), &loop_))
            engine_.setLoop(loop_);
        ImGui::EndDisabled();
        nextControl("BPM",90.f);
        ImGui::SetNextItemWidth(90);
        if (ImGui::InputDouble("BPM", &document_.bpm, 0, 0, "%.1f"))
            document_.bpm =
                std::isfinite(document_.bpm) ? std::clamp(document_.bpm, 10.0, 1000.0) : before.bpm;
        nextControl("4/4");
        auto currentMeter = meterAt(document_, seekBeat_);
        char meterTitle[24];
        std::snprintf(meterTitle, sizeof(meterTitle), "%d/%d", currentMeter.numerator,
                      currentMeter.denominator);
        if (ImGui::Button(meterTitle)) {
            meterNumerator_ = currentMeter.numerator;
            meterDenominator_ = currentMeter.denominator;
            ImGui::OpenPopup("##transport-meter");
        }
        if (ImGui::BeginPopup("##transport-meter")) {
            ImGui::TextUnformatted(L("Time signature"));
            ImGui::SetNextItemWidth(110);
            ImGui::InputInt(L("Numerator"), &meterNumerator_);
            meterNumerator_ = std::clamp(meterNumerator_, 1, 32);
            const char *denominators[] = {"1", "2", "4", "8", "16", "32", "64"};
            int index = 0;
            for (int value = meterDenominator_; value > 1; value /= 2)
                ++index;
            ImGui::SetNextItemWidth(110);
            if (ImGui::Combo(L("Denominator"), &index, denominators, 7))
                meterDenominator_ = 1 << index;
            if (ImGui::Button(L("Apply at cursor"))) {
                auto marker =
                    std::find_if(document_.markers.begin(), document_.markers.end(), [&](auto &m) {
                        return m.type == "meter" && std::abs(m.at.value() - seekBeat_) < 1e-9;
                    });
                if (marker == document_.markers.end()) {
                    document_.markers.push_back(
                        {newId(), "meter", "", Beat::fromDouble(seekBeat_)});
                    marker = document_.markers.end() - 1;
                }
                marker->numerator = meterNumerator_;
                marker->denominator = meterDenominator_;
                marker->grouping.clear();
                ImGui::CloseCurrentPopup();
            }
            ImGui::EndPopup();
        }
        nextControl(L("A4 Hz"),90.f);
        ImGui::SetNextItemWidth(90);
        if (ImGui::InputDouble(L("A4 Hz"), &document_.referenceHz, 0, 0, "%.2f"))
            document_.referenceHz = std::isfinite(document_.referenceHz)
                                        ? std::clamp(document_.referenceHz, 20.0, 2000.0)
                                        : before.referenceHz;
        nextControl(L("Undo"));
        if (ImGui::Button(L("Undo"))) {
            restoreHistory(false);
            before = document_;
        }
        nextControl(L("Redo"));
        if (ImGui::Button(L("Redo"))) {
            restoreHistory(true);
            before = document_;
        }
        projectActions();
        nextControl(L(playlistVisible_ ? "Piano roll" : "Playlist"));
        if (ImGui::Button(L(playlistVisible_ ? "Piano roll" : "Playlist")))
            playlistVisible_ = !playlistVisible_;
        nextControl(L("Record audio"));
        recordingPanel();
        nextControl(L("Audio settings"));
        audioSettingsPanel();
        nextControl(L("MIDI input"));
        midiPanel();
        ImGui::SameLine();if(ImGui::Button(L("Spectrum analysis"))){spectrumOpen_=true;if(document_.channels[channelIndex_].kind=="sampler")spectrumPath_=sf2Path();}
        nextControl(L("About"));
        if (ImGui::Button(L("About")))
            about_ = true;
        nextControl("",112.f);
        ImGui::SetNextItemWidth(112);
        if (ImGui::BeginCombo("##language", language_ == Language::Chinese ? "中文" : "English")) {
            if (ImGui::Selectable("中文", language_ == Language::Chinese)) {
                language_ = Language::Chinese;
                savePreferences();
            }
            if (ImGui::Selectable("English", language_ == Language::English)) {
                language_ = Language::English;
                savePreferences();
            }
            ImGui::EndCombo();
        }
        {auto a=ImGui::GetItemRectMin(),b=ImGui::GetItemRectMax();languageBox_={a.x,a.y,b.x,b.y};}
        nextControl(light_ ? L("Dark workspace") : L("Light workspace"));
        if (ImGui::Button(light_ ? L("Dark workspace") : L("Light workspace"))) {
            light_ = !light_;
            applyTheme();
            savePreferences();
        }
        {auto a=ImGui::GetItemRectMin(),b=ImGui::GetItemRectMax();themeBox_={a.x,a.y,b.x,b.y};}
        double beat = playbackBeat();
        double seconds = TempoMap(document_).secondsAt(beat);
        if(ImGui::Checkbox(L("Metronome"),&metronome_)) engine_.setMetronome(metronome_);
        {auto a=ImGui::GetItemRectMin(),b=ImGui::GetItemRectMax();metronomeBox_={a.x,a.y,b.x,b.y};}
        nextControl("",410.f);
        auto positionMeter = meterAt(document_, beat);
        ImGui::TextDisabled("%02d:%02d:%03d   |   %s %d  + %.2f   |   %s", int(seconds) / 60,
                            int(seconds) % 60, int(seconds * 1000) % 1000, L("Bar"),
                            positionMeter.bar, beat - positionMeter.barStart,
                            document_.patterns[patternIndex_].name.c_str());
        transportHeight_=std::max(68.f,ImGui::GetCursorPosY()+ImGui::GetStyle().WindowPadding.y);
        ImGui::SetWindowSize(ImVec2(viewport->Size.x,transportHeight_));
        ImGui::End();
    }
    inputMonitoringPanel();
    latencyCalibrationPanel();
    if (!ImGui::GetIO().WantTextInput && (!recordingOpen_ || recorder_)) {
        if (ImGui::IsKeyPressed(ImGuiKey_Space, false)) {
            try {
                toggleTransport();
            } catch (const std::exception &e) {
                status_ = e.what();
            }
        }
        if (!recordingOpen_ && ImGui::IsKeyPressed(ImGuiKey_F9, false))
            mixerVisible_ = !mixerVisible_;
    }
    if (auditioning_ && auditionEngine_.finished()) {
        if (auditionDevice_)
            auditionDevice_->stop();
        auditioning_ = false;
    }
    if (playing_ && !midiTake_ && !recorder_ && engine_.finished()){
        const bool monitor=inputSession_;stop();
        if(monitor)try{startInputSession(nullptr,false);}catch(const std::exception &e){inputError_=e.what();}
    }
    ImGui::SetNextWindowPos(ImVec2(viewport->Pos.x, viewport->Pos.y + transportHeight_));
    ImGui::SetNextWindowSize(ImVec2(264, viewport->Size.y - transportHeight_ - 44));
    ImGui::Begin((std::string(L("Browser / Project")) + "###browser").c_str(), nullptr,
                 ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove |
                     ImGuiWindowFlags_NoSavedSettings);
    ImGui::PushItemWidth(110);
    ImGui::Text("CENTWEAVE");
    ImGui::TextDisabled("%s", L("Beyond the Twelve Notes."));
    if (ImGui::CollapsingHeader(L("Project files"))) {
        if (ImGui::Button(L("New empty"))) {
            requestProjectAction(ProjectAction::New);
        }
        ImGui::SameLine();
        if (ImGui::Button(L("Load demo"))) {
            requestProjectAction(ProjectAction::Demo);
        }
        ImGui::Separator();
        ImGui::TextWrapped("%s", projectPath_.data());
    }
    auto requestedBrowserTab = browserTab_;
    browserTab_ = -1;
    if (ImGui::BeginTabBar("##sidebar-tabs")) {
        if (ImGui::BeginTabItem(L("Tracks"), nullptr,
                                requestedBrowserTab == 0 ? ImGuiTabItemFlags_SetSelected : 0)) {
            browserTab_ = -1;
            ImGui::TextColored(ImVec4(.40f, .46f, .75f, 1), L("INSTRUMENT"));
            channelIndex_ = std::min(channelIndex_, document_.channels.size() - 1);
            ImGui::SetNextItemWidth(-1);
            if (ImGui::BeginCombo("##channel", document_.channels[channelIndex_].name.c_str())) {
                for (std::size_t i = 0; i < document_.channels.size(); ++i) {
                    ImGui::PushID(int(i));
                    if (ImGui::Selectable(document_.channels[i].name.c_str(), channelIndex_ == i)) {
                        channelIndex_ = i;
                        selected_.clear();
                        copyPath(sfPath_, sf2Path());
                    }
                    ImGui::PopID();
                }
                ImGui::EndCombo();
            }
            for (auto &box : trackDropBoxes_)
                box = {};
            std::optional<std::size_t> deleteTrack;
            for (std::size_t i = 0; i < document_.channels.size(); ++i) {
                ImGui::PushID(int(i));
                auto label = (document_.channels[i].kind == "sf2"      ? "[SF2] "
                              : document_.channels[i].kind == "raster" ? "[DSP] "
                              : document_.channels[i].kind == "clap"   ? "[CLAP] "
                              : document_.channels[i].kind == "vst3"   ? "[VST3] "
                                                                       : "[WAV] ") +
                             document_.channels[i].name;
                if (ImGui::Selectable(label.c_str(), i == channelIndex_)) {
                    keyboardOff();
                    channelIndex_ = i;
                    selected_.clear();
                    copyPath(sfPath_, sf2Path());
                }
                if(ImGui::BeginPopupContextItem("##track-actions")){
                    ImGui::BeginDisabled(document_.channels.size()<2 || bool(recorder_) || bool(midiTake_) || bool(pluginTake_) || exportFuture_.valid());
                    if(ImGui::MenuItem(L("Delete instrument track")))deleteTrack=i;
                    ImGui::EndDisabled();
                    if(document_.channels.size()<2)ImGui::TextDisabled("%s",L("Keep at least one instrument track"));
                    ImGui::EndPopup();
                }
                auto min = ImGui::GetItemRectMin(), max = ImGui::GetItemRectMax();
                trackDropBoxes_[i] = {min.x, min.y, max.x, max.y};
                if (ImGui::BeginDragDropSource()) {
                    auto &id = document_.channels[i].id;
                    ImGui::SetDragDropPayload("CW_CHANNEL", id.c_str(), id.size() + 1);
                    ImGui::TextUnformatted(document_.channels[i].name.c_str());
                    ImGui::EndDragDropSource();
                }
                assetDropTarget(i);
                ImGui::PopID();
            }
            ImGui::BeginDisabled(document_.channels.size()<2 || bool(recorder_) || bool(midiTake_) || bool(pluginTake_) || exportFuture_.valid());
            if(ImGui::Button(L("Delete instrument track")))deleteTrack=channelIndex_;
            {const auto min=ImGui::GetItemRectMin(),max=ImGui::GetItemRectMax();deleteTrackButtonBox_={min.x,min.y,max.x,max.y};}
            ImGui::EndDisabled();
            if(document_.channels.size()<2 && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))ImGui::SetTooltip("%s",L("Keep at least one instrument track"));
            if(deleteTrack)deleteInstrumentTrack(*deleteTrack);
            if (ImGui::Button(L("Add plugin")))
                addPlugin();
            ImGui::SameLine();
            if (ImGui::Button(L("VST3 folder"))) {
                try {
                    auto path = chooseAudioFolder();
                    if (!path.empty()) {
                        if (path.extension() != L".vst3")
                            throw std::runtime_error("Choose the .vst3 bundle folder");
                        addPluginFromPath(path);
                    }
                } catch (const std::exception &e) {
                    status_ = e.what();
                }
            }
            ImGui::BeginDisabled(bool(pluginTake_) || bool(recorder_) || bool(midiTake_) || exportFuture_.valid());
            if(ImGui::Button(L("Replace plugin..."))){try{replacePluginFromPath(choosePluginFile());}catch(const std::exception &e){status_=e.what();}}
            ImGui::EndDisabled();
            pluginPanel();
            if (ImGui::Button("+ RasterTone")) {
                stop();
                Channel channel;
                channel.id = newId();
                channel.name = "RasterTone";
                channel.kind = "raster";
                channel.asset.clear();
                channel.preset = 0;
                document_.channels.push_back(channel);
                channelIndex_ = document_.channels.size() - 1;
            }
            if (document_.channels[channelIndex_].kind == "raster") {
                auto &tone = document_.channels[channelIndex_].preset;
                ImGui::SliderInt(L("Tone"), &tone, 0, 14);
            }
            if (ImGui::Button(L("Choose sample"))) {
                try {
                    auto file = chooseAudioFile();
                    if (!file.empty())
                        useAsset(file, channelIndex_);
                } catch (const std::exception &e) {
                    status_ = e.what();
                }
            }

            if (document_.channels.size() < 32 && ImGui::Button(L("Add sampler"))) {
                stop();
                Channel channel;
                channel.id = newId();
                channel.name = "Sampler " + std::to_string(document_.channels.size() + 1);
                channel.kind = "sampler";
                channel.asset = "";
                channel.mixer =
                    std::min(int(document_.channels.size() + 1), int(document_.mixer.size() - 1));
                document_.channels.push_back(channel);
                channelIndex_ = document_.channels.size() - 1;
                selected_.clear();
                sfPath_[0] = 0;
            }
            ImGui::SameLine();
            if (document_.channels.size() < 32 && ImGui::Button(L("Add SF2"))) {
                stop();
                Channel channel;
                channel.id = newId();
                channel.name = "SF2 " + std::to_string(document_.channels.size() + 1);
                channel.mixer =
                    std::min(int(document_.channels.size() + 1), int(document_.mixer.size() - 1));
                document_.channels.push_back(channel);
                channelIndex_ = document_.channels.size() - 1;
                selected_.clear();
                copyPath(sfPath_, sf2Path());
            }
            assetDropTarget({});
            auto &channel = document_.channels[channelIndex_];
            ImGui::TextDisabled("%s", channel.kind == "sf2" ? L("SoundFont") : L("Sampler"));
            ImGui::TextWrapped("%s", L("Drop WAV / SF2 to add instruments"));
            ImGui::Separator();
            const bool instrumentSettings=ImGui::CollapsingHeader(L("Instrument settings"));
            {const auto a=ImGui::GetItemRectMin(),b=ImGui::GetItemRectMax();instrumentSettingsBox_={a.x,a.y,b.x,b.y};}
            if (instrumentSettings) {
                ImGui::TextUnformatted(L("Audio asset"));
                ImGui::SetNextItemWidth(-1);
                ImGui::InputText("##asset", sfPath_.data(), sfPath_.size());
                if (ImGui::Button(L("Apply asset"))) {
                    channel.asset = sfPath_.data();
                    status_ = "Asset updated; Play validates file and settings.";
                }
                ImGui::Checkbox(L("Mute"), &channel.muted);
                ImGui::SameLine();
                ImGui::Checkbox(L("Solo"), &channel.solo);
                float channelGain = float(channel.gain), channelPan = float(channel.pan);
                if (ImGui::SliderFloat(L("Channel gain"), &channelGain, 0, 2))
                    channel.gain = channelGain;
                if (ImGui::SliderFloat(L("Channel pan"), &channelPan, -1, 1))
                    channel.pan = channelPan;
                if (channel.kind == "sf2") {
                    ImGui::InputInt(L("Bank"), &channel.bank);
                    channel.bank = std::clamp(channel.bank, 0, 16383);
                    ImGui::InputInt(L("Preset"), &channel.preset);
                    channel.preset = std::clamp(channel.preset, 0, 127);
                } else {
                    if(waveformFuture_.valid()){
                        if(ImGui::Button(L("Cancel waveform loading")))waveformCancel_->store(true);
                    }else if(ImGui::Button(L("Load waveform preview"))){try{startWaveform();}catch(const std::exception &error){status_=error.what();}}
                    if (!waveform_.empty() && waveformAsset_ == channel.asset)
                        ImGui::PlotHistogram(L("Waveform peaks"), waveform_.data(),
                                             int(waveform_.size()), 0, nullptr, 0, 1,
                                             ImVec2(0, 60));
                    auto &settings = channel.sampler;
                    ImGui::TextWrapped("%s",L("Long audio uses a 16 MiB disk cache; short samples stay in memory."));
                    const char *qualities[]{L("Linear (legacy)"),L("Band-limited sinc")};
                    ImGui::TextUnformatted(L("Resampling quality"));ImGui::SetNextItemWidth(-1);
                    const bool qualityPopup=ImGui::BeginCombo("##sampler-resampling",qualities[settings.resamplingQuality]);
                    {const auto a=ImGui::GetItemRectMin(),b=ImGui::GetItemRectMax();samplerQualityBox_={a.x,a.y,b.x,b.y};}
                    if(qualityPopup){for(int quality=0;quality<2;++quality){if(ImGui::Selectable(qualities[quality],settings.resamplingQuality==quality))settings.resamplingQuality=quality;if(quality==1){const auto a=ImGui::GetItemRectMin(),b=ImGui::GetItemRectMax();samplerSincOptionBox_={a.x,a.y,b.x,b.y};}}ImGui::EndCombo();}
                    if(settings.resamplingQuality)ImGui::TextWrapped("%s",L("Sinc: source step 1/256 to 256. Higher CPU and memory use."));
                    ImGui::InputDouble(L("Root Hz"), &settings.rootHz);
                    settings.rootHz = std::clamp(settings.rootHz, .001, 192000.0);
                    ImGui::InputDouble(L("Start seconds"), &settings.startSeconds);
                    settings.startSeconds = std::max(0.0, settings.startSeconds);
                    ImGui::InputDouble(L("End seconds (0=full)"), &settings.endSeconds);
                    settings.endSeconds = std::max(0.0, settings.endSeconds);
                    ImGui::InputDouble(L("Fine cents"), &settings.fineCents);
                    settings.fineCents = std::clamp(settings.fineCents, -9600.0, 9600.0);
                    ImGui::Checkbox(L("Loop sample"), &settings.loop);
                    ImGui::SameLine();
                    ImGui::Checkbox(L("Reverse"), &settings.reverse);
                    ImGui::InputDouble(L("Attack"), &settings.attack);
                    settings.attack = std::clamp(settings.attack, 0.0, 60.0);
                    ImGui::InputDouble(L("Decay"), &settings.decay);
                    settings.decay = std::clamp(settings.decay, 0.0, 60.0);
                    ImGui::InputDouble(L("Sustain"), &settings.sustain);
                    settings.sustain = std::clamp(settings.sustain, 0.0, 1.0);
                    ImGui::InputDouble(L("Release"), &settings.release);
                    settings.release = std::clamp(settings.release, 0.0, 60.0);
                }
            }
            ImGui::Separator();
            inspector();
            ImGui::Separator();

            if (device_)
                ImGui::Text(L("WASAPI %.0f Hz / %u frames"), device_->sampleRate(),
                            device_->period());
            ImGui::EndTabItem();
        }
        if (ImGui::BeginTabItem(L("Sample browser"), nullptr,
                                requestedBrowserTab == 1 ? ImGuiTabItemFlags_SetSelected : 0)) {
            browserTab_ = -1;
            browser();
            ImGui::EndTabItem();
        }
        ImGui::EndTabBar();
    }
    ImGui::PopItemWidth();
    ImGui::End();
    ImGui::SetNextWindowPos(ImVec2(viewport->Pos.x + 272, viewport->Pos.y + transportHeight_ + 8));
    ImGui::SetNextWindowSize(ImVec2(viewport->Size.x - 280,
                                    viewport->Size.y - transportHeight_ - (mixerVisible_ ? mixerHeight_ + 68 : 60)));
    channelIndex_ = std::min(channelIndex_, document_.channels.size() - 1);
    if (playlistVisible_)
        playlist();
    else
        roll();
    if (mixerVisible_)
        mixerPanel();
    builtinEffectsPanel();
    ImGui::SetNextWindowPos(ImVec2(viewport->Pos.x, viewport->Pos.y + viewport->Size.y - 44));
    ImGui::SetNextWindowSize(ImVec2(viewport->Size.x, 44));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(16, 7));
    ImGui::Begin("##output", nullptr,
                 ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove |
                     ImGuiWindowFlags_NoSavedSettings);
    float gain = float(document_.masterGain);
    ImGui::SetNextItemWidth(130);
    if (ImGui::SliderFloat(L("Master gain"), &gain, 0, 1)) {
        if (!mixBefore_)
            mixBefore_ = document_;
        document_.masterGain = gain;
        mixEdited_ = true;
    }
    ImGui::SameLine();
    if (ImGui::Button(L("Mixer")))
        mixerVisible_ = !mixerVisible_;
    ImGui::SameLine();
    ImGui::ProgressBar(std::min(engine_.peak(), 1.f), ImVec2(90, 18), "");
    ImGui::SameLine();
    if (document_.tuning.mode == "edo")
        ImGui::TextDisabled("%zu  |  %d EDO", document_.patterns[patternIndex_].notes.size(),
                            document_.edo);
    else
        ImGui::TextDisabled("%zu  |  %s", document_.patterns[patternIndex_].notes.size(),
                            document_.tuning.name.c_str());
    ImGui::SameLine();
    if(pluginFailure_){
        ImGui::BeginDisabled(bool(recorder_) || bool(midiTake_) || exportFuture_.valid());
        if(ImGui::Button(L("Reload plugins")))reloadPlugins();
        const auto reloadMin=ImGui::GetItemRectMin(),reloadMax=ImGui::GetItemRectMax();
        pluginReloadBox_={reloadMin.x,reloadMin.y,reloadMax.x,reloadMax.y};
        ImGui::EndDisabled();
        if(ImGui::IsItemHovered())ImGui::SetTooltip("%s",L("Plugin failed. Project retained using the last captured plugin state; uncaptured edits may be lost."));
        ImGui::SameLine();
        ImGui::TextColored(ImVec4(1,.65f,.3f,1),"%s",L("Uncaptured plugin edits may be lost"));
        ImGui::SameLine();
    }
    ImGui::TextUnformatted(L((playbackCompileTicket_ || engine_.playbackUpdatePending())?"Preparing playback update...":status_.c_str()));
    if(!playbackCompileError_.empty() && ImGui::IsItemHovered())ImGui::SetTooltip("%s",playbackCompileError_.c_str());
    ImGui::End();
    ImGui::PopStyleVar();
    // Explicit transactions already refreshed the saved baseline. Reuse the
    // remaining frame comparison for generic edits instead of scanning twice.
    bool frameChanged = frameSnapshot && !editCommitted_ && !(before == document_);
    if (frameChanged) refreshSaveState();
    if (!dragging_ && !clipDragging_ && !rangeDragging_ && !velocityDragging_ &&
        !automationDragging_ && !wasDragging && !expressionBefore_) {
        if (!midiTake_ && !recordingOpen_ && ImGui::IsKeyPressed(ImGuiKey_Z) && ImGui::GetIO().KeyCtrl &&
            !ImGui::GetIO().WantTextInput) {
            if (ImGui::GetIO().KeyShift)
                restoreHistory(true);
            else
                restoreHistory(false);
            frameChanged = false; // restoreHistory owns this edit and its dirty state.
        }
        if (frameChanged && !mixEdited_ && !editCommitted_)
            changed(before);
        if (mixEdited_)
            engine_.updateMix(document_);
        if (mixBefore_ && !ImGui::IsAnyItemActive()) {
            history_.commit(*mixBefore_, document_);
            mixBefore_.reset();
            try {
                recoveryWriter_.submit(document_, user_ / "recovery.cwv");
            } catch (const std::exception &e) {
                status_ = e.what();
            }
        }
    }
    expressionEditorPanel();
    spectrumPanel();
    resourcePanel();
    recordingRecoveryPanel();
    projectGuardPanel();
    if (about_) {
        ImGui::Begin(L("About Centweave"), &about_);
        ImGui::Text(L("Centweave - Beyond the Twelve Notes."));
        ImGui::Text("Copyright (c) 2026 BingAlpha");
        ImGui::TextWrapped(L("Centweave original application code is licensed under MIT. "
                             "Third-party components retain their own licenses."));

        ImGui::TextWrapped(L("Thanks to BioHazard for MusicBoxDesigner, providing design "
                             "references and reusable technical resources."));
        ImGui::Text("Copyright (c) 2023 BioHazard (MIT)");
        if (!licenseTexts_.empty()) {
            if (ImGui::BeginCombo(L("License"), licenseTexts_[licenseIndex_].first.c_str())) {
                for (size_t i = 0; i < licenseTexts_.size(); ++i)
                    if (ImGui::Selectable(licenseTexts_[i].first.c_str(), licenseIndex_ == int(i)))
                        licenseIndex_ = int(i);
                ImGui::EndCombo();
            }
            ImGui::BeginChild(L("License text"), ImVec2(620, 230), ImGuiChildFlags_Borders);
            ImGui::TextWrapped("%s", licenseTexts_[licenseIndex_].second.c_str());
            ImGui::EndChild();
        }

        ImGui::TextWrapped("%s", L("Upright Piano KW: FreePats / CC0. SDL: zlib; ImGui / JSON / "
                                   "miniz: MIT; miniaudio: MIT-0; FluidSynth / libsndfile: LGPL. "
                                   "See THIRD_PARTY_NOTICES.md and LICENSES for full texts."));
        ImGui::End();
    }
    ImGui::EndDisabled();
    midiRecordingPanel();
}
} // namespace cw
