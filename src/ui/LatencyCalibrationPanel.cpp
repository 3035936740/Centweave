// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "ui/AppShell.h"
#include <algorithm>
#include <chrono>
#include <imgui.h>
namespace cw {
LatencyDeviceKey AppShell::latencyDeviceKey() const {
    if(!inputSession_ || (!headlessInput_ && (!device_ || !device_->duplex())))throw std::runtime_error("Prepare audio input before configuring latency");
    if(headlessAudio_)return {inputId_.empty()?"headless-input":inputId_,audioSettings_.outputId.empty()?"headless-output":audioSettings_.outputId,"Synthetic input","Synthetic output",audioSettings_.sampleRate,unsigned(recordingChannels_),audioSettings_.bufferFrames,audioSettings_.bufferFrames,audioSettings_.sampleRate,audioSettings_.sampleRate};
    return {device_->inputEndpoint(),device_->outputEndpoint(),device_->inputName(),device_->name(),unsigned(device_->sampleRate()),unsigned(recordingChannels_),audioSettings_.bufferFrames,device_->period(),device_->nativeInputSampleRate(),device_->nativeSampleRate()};
}
void AppShell::cancelLatencyCalibration(){
    if(!latencyProbe_)return;
    if(device_ && device_->duplex())device_->attachCalibration(nullptr);
    if(headlessInput_)headlessInput_->attachCalibration(nullptr);
    latencyProbe_.reset();latencyError_="Latency calibration cancelled";
}
void AppShell::startLatencyCalibration(){
    if(recorder_ || recordingFuture_.valid() || midiTake_ || pluginTake_ || exportFuture_.valid() || latencyFuture_.valid())throw std::runtime_error("Finish the active operation before latency calibration");
    latencyReturnInput_=inputRunning_;capturePluginStates();startInputSession(nullptr,false,false);
    latencyMeasurementKey_=latencyDeviceKey();latencyMeasurement_.reset();latencyError_.clear();
    latencyChannel_=std::clamp(latencyChannel_,1,recordingChannels_);
    auto probe=std::make_unique<LatencyCalibration>(latencyMeasurementKey_.rate,unsigned(latencyChannel_-1));
    if(device_)device_->attachCalibration(probe.get());else headlessInput_->attachCalibration(probe.get());
    try{if(device_)device_->start();}catch(...){device_.reset();headlessInput_.reset();throw;}
    latencyProbe_=std::move(probe);inputRunning_=true;playing_=enginePreviewing_=false;
    status_="Measuring loopback latency; monitoring and accompaniment are bypassed.";
}
void AppShell::finishLatencyCalibration(){
    if(!latencyProbe_ || !latencyProbe_->done())return;
    if(device_ && !device_->stop()){device_.reset();cancelLatencyCalibration();inputSession_=inputRunning_=false;stop();throw std::runtime_error("Audio stop failed; check device connection.");}
    if(device_)device_->attachCalibration(nullptr);if(headlessInput_)headlessInput_->attachCalibration(nullptr);
    auto probe=std::move(latencyProbe_);stop();
    latencyFuture_=std::async(std::launch::async,[probe=std::move(probe)]{return probe->analyze();});
    if(latencyReturnInput_)startInputSession(nullptr,false);
    status_="Analyzing loopback latency...";
}
void AppShell::applyLatencyProfile(bool measured){
    if(latencyProbe_ || latencyFuture_.valid() || recorder_)throw std::runtime_error("Finish latency calibration first");
    const auto key=latencyDeviceKey();
    if(measured && (!latencyMeasurement_ || !latencyMeasurement_->stable || latencyMeasurementKey_!=key))throw std::runtime_error("Latency measurement is unstable or belongs to another device configuration");
    LatencyProfile profile{key,measured?std::int64_t(latencyMeasurement_->frames):latencyManualFrames_,measured,true};
    saveLatencyProfile(user_/"recording-latency.json",profile);latencyProfile_=profile;latencyManualFrames_=int(profile.advanceFrames);latencyError_.clear();status_="Recording latency compensation saved.";
}
void AppShell::latencyCalibrationPanel(){
    auto run=[&](auto action){try{action();}catch(const std::exception &e){latencyError_=e.what();status_=e.what();}};
    if(latencyProbe_ && latencyProbe_->done())run([&]{finishLatencyCalibration();});
    if(latencyFuture_.valid() && latencyFuture_.wait_for(std::chrono::seconds(0))==std::future_status::ready)run([&]{latencyMeasurement_=latencyFuture_.get();latencyManualFrames_=int(latencyMeasurement_->frames);status_="Latency measurement ready; apply it explicitly.";});
    if(!latencyPanelOpen_)return;
    ImGui::SetNextWindowSize(ImVec2(680,660),ImGuiCond_FirstUseEver);
    const auto title=std::string(L("Recording latency"))+"###recording-latency";
    const bool visible=ImGui::Begin(title.c_str(),&latencyPanelOpen_);
    auto box=[](){auto a=ImGui::GetItemRectMin(),b=ImGui::GetItemRectMax();return std::array<float,4>{a.x,a.y,b.x,b.y};};
    if(visible){
        ImGui::TextWrapped("%s",L("Connect a line output to the selected line input. The test plays three quiet sweeps and bypasses monitoring and accompaniment."));
        ImGui::TextWrapped("%s",L("Use a cable, not a microphone and loudspeakers. No input opens until you start the test."));
        const bool busy=bool(latencyProbe_) || latencyFuture_.valid();
        ImGui::BeginDisabled(busy || bool(recorder_) || recordingFuture_.valid());
        ImGui::SetNextItemWidth(150);ImGui::InputInt(L("Calibration input channel"),&latencyChannel_);latencyChannel_=std::clamp(latencyChannel_,1,recordingChannels_);
        if(ImGui::Button(L("Measure loopback latency")))run([&]{startLatencyCalibration();});latencyStartBox_=box();ImGui::EndDisabled();
        if(latencyProbe_){ImGui::SameLine();if(ImGui::Button(L("Cancel calibration")))stop();if(latencyProbe_)ImGui::ProgressBar(latencyProbe_->progress(),ImVec2(-1,18));}
        if(latencyFuture_.valid())ImGui::TextUnformatted(L("Analyzing loopback latency..."));
        if(latencyMeasurement_){const auto &r=*latencyMeasurement_;
            ImGui::Text("%u / %u / %u %s",r.delays[0],r.delays[1],r.delays[2],L("frames"));
            ImGui::Text("%s: %u (%.3f ms)",L("Round-trip latency"),r.frames,1000.*r.frames/latencyMeasurementKey_.rate);
            ImGui::Text("%s: %.3f | %s: %.1f | %.1f ppm",L("Correlation confidence"),r.confidence,L("Jitter frames"),r.jitterFrames,r.driftPpm);
            if(!r.stable)ImGui::TextWrapped("%s",L("Unstable timing: automatic application is disabled. Clock drift is not corrected."));
            ImGui::BeginDisabled(busy || !r.stable || !inputSession_);if(ImGui::Button(L("Use measured latency")))run([&]{applyLatencyProfile(true);});latencyApplyBox_=box();ImGui::EndDisabled();
        }
        ImGui::Separator();ImGui::BeginDisabled(busy || bool(recorder_) || recordingFuture_.valid());
        ImGui::SetNextItemWidth(210);ImGui::InputInt(L("Manual advance frames"),&latencyManualFrames_);latencyManualBox_=box();
        // InputInt reports label and +/- buttons too; expose just the editable text area.
        latencyManualBox_[2]=latencyManualBox_[0]+std::max(1.f,210.f-2*(ImGui::GetFrameHeight()+ImGui::GetStyle().ItemInnerSpacing.x));
        const int limit=int(audioSettings_.sampleRate)*2;latencyManualFrames_=std::clamp(latencyManualFrames_,-limit,limit);
        ImGui::TextWrapped("%s",L("Positive values place recorded audio earlier; negative values place it later. The raw WAV is preserved."));
        ImGui::BeginDisabled(!inputSession_);if(ImGui::Button(L("Save manual compensation")))run([&]{applyLatencyProfile(false);});latencySaveBox_=box();ImGui::EndDisabled();
        if(latencyProfile_){bool enabled=latencyProfile_->enabled;if(ImGui::Checkbox(L("Apply matching latency profile"),&enabled))run([&]{auto next=*latencyProfile_;next.enabled=enabled;saveLatencyProfile(user_/"recording-latency.json",next);latencyProfile_=next;});latencyEnableBox_=box();
            const auto &p=*latencyProfile_;ImGui::TextWrapped("%s → %s",p.device.outputName.c_str(),p.device.inputName.c_str());
            ImGui::Text("%u Hz | %u ch | %u / %u %s | %lld",p.device.rate,p.device.channels,p.device.requestedBuffer,p.device.actualBuffer,L("frames"),static_cast<long long>(p.advanceFrames));
            bool matches=false;try{matches=latencyDeviceKey()==p.device;}catch(...){}
            ImGui::TextWrapped("%s",L(matches?"Latency profile matches the prepared input.":"Latency profile does not match; hardware compensation will not be applied."));
        }
        ImGui::EndDisabled();
        ImGui::TextWrapped("%s",L("Known Mixer latency is additionally compensated with accompaniment. Hardware drift and audio loop recording remain unsupported."));
        if(!latencyError_.empty())ImGui::TextWrapped("%s",L(latencyError_.c_str()));
    }
    ImGui::End();
    if(!latencyPanelOpen_ && latencyProbe_)stop();
}
}
