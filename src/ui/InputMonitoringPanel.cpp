// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "ui/AppShell.h"
#include <imgui.h>
#include <algorithm>
namespace cw {
void AppShell::startInputSession(AudioRecorder *recorder,bool song,bool start){
    const auto cursor=playbackBeat();
    stop();seekBeat_=cursor;
    auto replacement=headlessAudio_?nullptr:std::make_unique<MiniaudioBackend>(engine_,audioSettings_,AudioInputSettings{inputId_,unsigned(recordingChannels_)});
    const auto rate=replacement?replacement->sampleRate():audioSettings_.sampleRate;
    const auto bridgeFrames=replacement?replacement->pluginBridgeFrames():512;
    const auto context=engine_.playbackCompileContext();
    if(!preparedDocument_ || *preparedDocument_!=document_ || context.rate!=rate || context.bridgeFrames!=bridgeFrames){
        engine_.prepare(document_,base_,rate,false,pluginWorkerExecutable(),bridgeFrames);preparedDocument_=std::make_shared<const Document>(document_);
    }
    engine_.reset();engine_.setLoop(song && loop_);engine_.setMetronome(song && metronome_);
    if(song)engine_.seek(std::uint64_t(TempoMap(document_).secondsAt(seekBeat_)*rate));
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
void AppShell::inputMonitorControls(){
    auto box=[](){auto a=ImGui::GetItemRectMin(),b=ImGui::GetItemRectMax();return std::array<float,4>{a.x,a.y,b.x,b.y};};
    bool changed=ImGui::Checkbox(L("Monitor input"),&monitorEnabled_);monitorEnabledBox_=box();
    ImGui::SetNextItemWidth(175);
    changed|=ImGui::InputDouble(L("Monitor gain (dB)"),&monitorDb_,0,0,"%.1f");monitorGainBox_=box();
    monitorDb_=std::isfinite(monitorDb_)?std::clamp(monitorDb_,-60.,12.):-12.;
    monitorRoute_=std::clamp(monitorRoute_,0,int(document_.mixer.size())-1);
    ImGui::SetNextItemWidth(250);
    auto routeName=[&](int i){return i==0?std::string(L("Master")):std::string(L("Insert"))+" "+std::to_string(i);};
    if(ImGui::BeginCombo(L("Monitor Mixer route"),routeName(monitorRoute_).c_str())){
        for(std::size_t i=0;i<document_.mixer.size();++i)if(ImGui::Selectable(routeName(int(i)).c_str(),monitorRoute_==int(i))){monitorRoute_=int(i);changed=true;}
        ImGui::EndCombo();
    }
    monitorRouteBox_=box();
    if(changed)engine_.setInputMonitor(monitorEnabled_,monitorRoute_,monitorDb_);
}
void AppShell::inputMonitoringPanel(){
    if(!inputPanelOpen_)return;
    const auto title=std::string(L("Input monitoring"))+"###input-monitor";
    ImGui::SetNextWindowSize(ImVec2(580,520),ImGuiCond_FirstUseEver);
    if(ImGui::Begin(title.c_str(),&inputPanelOpen_)){
        ImGui::TextWrapped("%s",L("Input runs only after Start. Use headphones when monitoring. WAV capture stays dry."));
        ImGui::BeginDisabled(inputSession_ || bool(recorder_) || recordingFuture_.valid());
        std::string name=L("System default");
        if(!inputId_.empty()){name=L("Unavailable input");for(const auto &entry:inputDevices_)if(entry.id==inputId_)name=entry.name;}
        ImGui::SetNextItemWidth(330);
        if(ImGui::BeginCombo(L("Input device"),name.c_str())){
            if(ImGui::Selectable(L("System default"),inputId_.empty()))inputId_.clear();
            for(const auto &entry:inputDevices_)if(ImGui::Selectable(entry.name.c_str(),inputId_==entry.id))inputId_=entry.id;
            ImGui::EndCombo();
        }
        if(ImGui::Button(L("Refresh devices")))try{if(!headlessAudio_)inputDevices_=MiniaudioBackend::inputs();inputError_.clear();}catch(const std::exception &e){inputError_=e.what();}
        ImGui::SetNextItemWidth(175);
        if(ImGui::BeginCombo(L("Input channels"),L(recordingChannels_==1?"Mono":"Stereo"))){
            if(ImGui::Selectable(L("Mono"),recordingChannels_==1))recordingChannels_=1;
            if(ImGui::Selectable(L("Stereo"),recordingChannels_==2))recordingChannels_=2;
            ImGui::EndCombo();
        }
        ImGui::EndDisabled();
        inputMonitorControls();
        ImGui::BeginDisabled(bool(recorder_) || bool(midiTake_) || bool(pluginTake_) || bool(latencyProbe_) || latencyFuture_.valid() || recordingFuture_.valid() || exportFuture_.valid());
        if(ImGui::Button(L(inputRunning_?"Restart audio input":inputSession_?"Resume audio input":"Start audio input")))try{capturePluginStates();startInputSession(nullptr,playing_);}catch(const std::exception &e){inputError_=e.what();}
        {auto a=ImGui::GetItemRectMin(),b=ImGui::GetItemRectMax();monitorStartBox_={a.x,a.y,b.x,b.y};}
        ImGui::SameLine();
        if(ImGui::Button(L("Close audio input")))try{closeInputSession();}catch(const std::exception &e){inputError_=e.what();}
        {auto a=ImGui::GetItemRectMin(),b=ImGui::GetItemRectMax();monitorStopBox_={a.x,a.y,b.x,b.y};}
        ImGui::EndDisabled();
        if(ImGui::Button(L("Recording latency...")))latencyPanelOpen_=true;
        {auto a=ImGui::GetItemRectMin(),b=ImGui::GetItemRectMax();latencyEntryBox_={a.x,a.y,b.x,b.y};}
        const auto *bridge=headlessInput_?headlessInput_.get():(device_?device_->inputBridge():nullptr);
        ImGui::TextUnformatted(L(inputRunning_?"Audio input running":"Audio input stopped"));
        if(bridge){
            ImGui::ProgressBar(std::clamp(bridge->peak(),0.f,1.f),ImVec2(-1,18),L("Input level"));
            ImGui::Text("%s: %llu",L("Duplex callback frames"),static_cast<unsigned long long>(bridge->frames()));
            ImGui::Text("%s: %llu",L("Missing input frames"),static_cast<unsigned long long>(bridge->missingFrames()));
            ImGui::Text("%s: %u",L("Mixer compensation frames"),engine_.latencyFrames());
        }
        if(device_ && device_->duplex())ImGui::TextWrapped("%s",device_->inputName().c_str());
        ImGui::TextWrapped("%s",L("One callback shares input/output frame positions. Recording compensation is configured separately; clock drift is not corrected."));
        if(!inputError_.empty())ImGui::TextWrapped("%s",L(inputError_.c_str()));
    }
    ImGui::End();
}
}
