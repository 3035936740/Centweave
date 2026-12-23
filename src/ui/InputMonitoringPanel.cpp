// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "ui/AppShell.h"
#include <cstdio>
#include <algorithm>
namespace cw {
void AppShell::startInputSession(AudioRecorder *recorder,bool song,bool start){
    detachMidiAudio();
    const auto cursor=playbackBeat();
    stop();seekBeat_=cursor;
    auto replacement=headlessAudio_?nullptr:std::make_unique<MiniaudioBackend>(engine_,audioSettings_,AudioInputSettings{inputId_,unsigned(recordingChannels_)});
    const auto rate=replacement?replacement->sampleRate():audioSettings_.sampleRate;
    const auto bridgeFrames=replacement?replacement->pluginBridgeFrames():512;
    const auto context=engine_.playbackCompileContext();
    if(!preparedDocument_ || *preparedDocument_!=document_ || context.rate!=rate || context.bridgeFrames!=bridgeFrames){
        prepareMainAudio(rate,bridgeFrames);
    }
    engine_.reset();engine_.setLoop(song && loop_);engine_.setMetronome(song && metronome_);
    if(song)engine_.seek(std::uint64_t(TempoMap(document_).secondsAt(seekBeat_)*rate),
                         replacement?replacement->playbackServiceFrames():audioSettings_.bufferFrames);
    else engine_.setAuditionOnly(true);
    engine_.setInputMonitor(monitorEnabled_,monitorRoute_,monitorDb_);
    auto bridge=headlessAudio_?std::make_unique<AudioInputBridge>(engine_,unsigned(rate),unsigned(recordingChannels_)):nullptr;
    if(replacement)replacement->attachRecorder(recorder);else bridge->attachRecorder(recorder);
    try{if(replacement && start)replacement->start();}
    catch(...){replacement.reset();throw;}
    device_=std::move(replacement);headlessInput_=std::move(bridge);
    inputSession_=true;inputRunning_=start;playing_=song && start;enginePreviewing_=!song && start;paused_=false;
    inputError_.clear();
    status_=!start?"Audio input prepared.":song?"Playing. Future-note edits keep playback running.":"Audio input started; transport stopped.";
}
void AppShell::closeInputSession(){
    if(recorder_)throw std::runtime_error("Stop recording before closing audio input");
    const auto cursor=playbackBeat();stop();
    inputSession_=inputRunning_=false;headlessInput_.reset();
    if(device_ && device_->duplex())device_.reset(); // Uninit joins before releasing any capture owner.
    if(!device_ && !headlessAudio_)device_=std::make_unique<MiniaudioBackend>(engine_,audioSettings_);
    seekBeat_=cursor;status_="Audio input closed.";
}
void AppShell::audioInputControls(Form &form, std::string &error) {
    gui::Gui::Scope scope(g(), "audio-input-controls");
    form.pushDisabled(inputSession_ || recorder_ || recordingFuture_.valid() || latencyProbe_ || latencyFuture_.valid());
    std::string name = inputId_.empty() ? L("System default") : L("Unavailable input");
    for (const auto &entry : inputDevices_)
        if (entry.id == inputId_) name = entry.name;
    const bool deviceList=form.beginCombo(L("Input device"), name);
    if (deviceList) {
        if (form.option(L("System default"), inputId_.empty())) inputId_.clear();
        for (const auto &entry : inputDevices_) {
            gui::Gui::Scope device(g(), entry.id);
            if (form.option(entry.name, inputId_ == entry.id)) inputId_ = entry.id;
        }
        form.endCombo();
    }
    if(guide_.open && guide_.wanted=="settings-panel" && guide_.lesson=="settings-audio" &&
       guide_.settings==SettingsCue::Input && !guide_.observed && basicSettingsOpen_ && g().isWindowFront("basic-settings")){
        guideMark("settings-panel",form.lastRect().cutLeft(form.labelWidth()));
        if(guide_.layer)guide_.prompt="Open Input device to check which microphone would be used. Esc closes the list. This does not start recording.";
        if(deviceList)guide_.settings=SettingsCue::ApplyAudio;
    }
    if (form.button(L("Refresh devices"))) {
        try {
            if (!headlessAudio_) inputDevices_ = MiniaudioBackend::inputs();
            error.clear();
        } catch (const std::exception &failure) {
            error = L(failure.what());
        }
    }
    int channels = recordingChannels_ == 1 ? 0 : 1;
    if (form.combo(L("Input channels"), channels, {L("Mono"), L("Stereo")})) recordingChannels_ = channels + 1;
    form.popDisabled();
}
void AppShell::inputMonitorControls(Form &f){
    bool changed=f.checkbox(L("Monitor input"),monitorEnabled_);
    changed|=f.number(L("Monitor gain (dB)"),monitorDb_,-60,12,.5,"%.1f","dB");
    monitorRoute_=std::clamp(monitorRoute_,0,int(document_.mixer.size())-1);
    std::vector<std::string> routes;
    for(std::size_t i=0;i<document_.mixer.size();++i)routes.push_back(i==0?std::string(L("Master")):std::string(L("Insert"))+" "+std::to_string(i));
    changed|=f.combo(L("Monitor Mixer route"),monitorRoute_,routes);
    if(changed)engine_.setInputMonitor(monitorEnabled_,monitorRoute_,monitorDb_);
}
void AppShell::inputMonitoringPanel(){
    auto f=dialog("input-monitor",L("Input monitoring"),inputPanelOpen_,520);
    if(f){
        const auto &t=g().theme();
        f->dim(L("Input runs only after Start. Use headphones when monitoring. WAV capture stays dry."));
        audioInputControls(*f, inputError_);
        inputMonitorControls(*f);
        f->pushDisabled(bool(recorder_) || bool(midiTake_) || bool(pluginTake_) || bool(latencyProbe_) || latencyFuture_.valid() || recordingFuture_.valid() || exportFuture_.valid());
        if(f->button(L(inputRunning_?"Restart audio input":inputSession_?"Resume audio input":"Start audio input"),gui::ButtonStyle::Accent))try{capturePluginStates();startInputSession(nullptr,playing_);}catch(const std::exception &e){inputError_=e.what();}
        f->sameLine();
        if(f->button(L("Close audio input")))try{closeInputSession();}catch(const std::exception &e){inputError_=e.what();}
        f->popDisabled();
        f->sameLine();
        if(f->button(L("Recording latency...")))latencyPanelOpen_=true;
        const auto *bridge=headlessInput_?headlessInput_.get():(device_?device_->inputBridge():nullptr);
        const bool interrupted=inputRunning_ && device_ && device_->duplex() &&
            (!device_->running() || device_->deviceEvents().streamDisrupted());
        if(interrupted)f->warning(L("Audio input interrupted. Restart audio input to resume monitoring."));
        else f->text(L(inputRunning_?"Audio input running":"Audio input stopped"),inputRunning_?t.green:t.textDim);
        if(bridge){
            const float peak=interrupted?0.f:std::clamp(bridge->peak(),0.f,1.f);
            g().meter(f->row(12),peak,peak,false);
            f->valueRow(L("Duplex callback frames"),std::to_string(bridge->frames()));
            f->valueRow(L("Missing input frames"),std::to_string(bridge->missingFrames()));
            f->valueRow(L("Mixer compensation frames"),std::to_string(engine_.latencyFrames()));
        }
        if(device_ && device_->duplex())f->wrapped(device_->inputName(),t.textDim);
        f->dim(L("One callback shares input/output frame positions. Recording compensation is configured separately; clock drift is not corrected."));
        if(!inputError_.empty())f->text(L(inputError_.c_str()),t.red);
    }
    endDialog("input-monitor",f);
}
}
