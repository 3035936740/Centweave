// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "ui/AppShell.h"
#include <algorithm>
#include <chrono>
#include <cstdio>
#include <utility>
namespace cw {
std::optional<LatencyDeviceKey> AppShell::preparedLatencyDeviceKey() const {
    if(!inputSession_)return {};
    if(headlessInput_)return LatencyDeviceKey{inputId_.empty()?"headless-input":inputId_,
        audioSettings_.outputId.empty()?"headless-output":audioSettings_.outputId,"Synthetic input","Synthetic output",
        audioSettings_.sampleRate,unsigned(recordingChannels_),audioSettings_.bufferFrames,audioSettings_.bufferFrames,
        audioSettings_.sampleRate,audioSettings_.sampleRate};
    return device_?device_->recordingLatencyKey():std::nullopt;
}
LatencyDeviceKey AppShell::latencyDeviceKey() const {
    if(auto key=preparedLatencyDeviceKey())return std::move(*key);
    if(inputSession_ && device_ && device_->deviceEvents().streamDisrupted())
        throw std::runtime_error("Audio device changed or stopped during latency calibration. Reconnect it and measure again.");
    throw std::runtime_error("Prepare audio input before configuring latency");
}
void AppShell::cancelLatencyCalibration(){
    if(!latencyProbe_)return;
    if(device_ && device_->duplex())device_->attachCalibration(nullptr);
    if(headlessInput_)headlessInput_->attachCalibration(nullptr);
    latencyProbe_.reset();latencyError_="Latency calibration cancelled";
}
void AppShell::startLatencyCalibration(){
    if(recorder_ || recordingFuture_.valid() || midiTake_ || pluginTake_ || exportFuture_.valid() || latencyFuture_.valid())throw std::runtime_error("Finish the active operation before latency calibration");
    latencyReturnInput_=inputRunning_;
    if (inputSession_) {
        const auto cursor=playbackBeat();
        stop();
        seekBeat_=cursor;
        if (!inputSession_ || (!headlessInput_ && (!device_ || !device_->duplex())) ||
            (device_ && device_->deviceEvents().streamDisrupted())) {
            throw std::runtime_error("Audio device changed or stopped during latency calibration. Reconnect it and measure again.");
        }
    } else {
        capturePluginStates();
        startInputSession(nullptr,false,false);
    }
    latencyMeasurementKey_=latencyDeviceKey();latencyMeasurement_.reset();latencyError_.clear();
    latencyChannel_=std::clamp(latencyChannel_,1,int(latencyMeasurementKey_.channels));
    const auto mode=latencyDriftMode_?LatencyCalibration::Mode::Drift:LatencyCalibration::Mode::Latency;
    using Output = LatencyCalibration::Output;
    constexpr std::array outputs{Output::Both,Output::Left,Output::Right};
    auto probe=std::make_unique<LatencyCalibration>(latencyMeasurementKey_.rate,unsigned(latencyChannel_-1),
                                                   mode,outputs[latencyOutput_]);
    if(device_)device_->attachCalibration(probe.get());else headlessInput_->attachCalibration(probe.get());
    try{
        if(device_)device_->start();
    }catch(...){
        device_.reset();
        headlessInput_.reset();
        inputSession_=inputRunning_=false;
        throw;
    }
    latencyProbe_=std::move(probe);inputRunning_=true;playing_=enginePreviewing_=false;
    status_="Measuring loopback latency; monitoring and accompaniment are bypassed.";
}
void AppShell::resumeLatencyMonitoring(){
    if (!latencyReturnInput_ || !inputSession_)
        return;
    if (device_ && device_->deviceEvents().streamDisrupted()) {
        inputError_="Audio device changed or stopped during latency calibration. Reconnect it and measure again.";
        return;
    }
    engine_.setLoop(false);
    engine_.setMetronome(false);
    engine_.setAuditionOnly(true);
    engine_.setInputMonitor(monitorEnabled_,monitorRoute_,monitorDb_);
    try {
        if (device_) device_->start();
        inputRunning_=enginePreviewing_=true;
    } catch (const std::exception &e) {
        inputError_=e.what();
        device_.reset();
        inputSession_=false;
    }
}
void AppShell::stopLatencyCalibration(){
    stop();
    resumeLatencyMonitoring();
}
void AppShell::finishLatencyCalibration(){
    if(!latencyProbe_)return;
    const auto rejectDeviceChange=[&]{
        try{
            closeInputSession();
        }catch(const std::exception &e){
            inputError_=e.what();
        }
        throw std::runtime_error("Audio device changed or stopped during latency calibration. Reconnect it and measure again.");
    };
    if(!headlessAudio_ && (!device_ || !device_->running() || device_->deviceEvents().streamDisrupted()))
        rejectDeviceChange();
    if (const auto *error=latencyProbe_->captureError()) {
        stopLatencyCalibration();
        throw std::runtime_error(error);
    }
    if(!latencyProbe_->done())return;

    if(device_){
        const bool stopped=device_->stop();
        const auto key=preparedLatencyDeviceKey();
        if(!stopped || !key || !key->matchesConfiguration(latencyMeasurementKey_))
            rejectDeviceChange();
        device_->attachCalibration(nullptr);
    }
    if(headlessInput_)headlessInput_->attachCalibration(nullptr);
    auto probe=std::move(latencyProbe_);stop();
    latencyDiscardAnalysis_=false;
    latencyFuture_=std::async(std::launch::async,[probe=std::move(probe)]{return probe->analyze();});
    resumeLatencyMonitoring();
    status_="Analyzing loopback latency...";
}
void AppShell::applyLatencyProfile(bool measured){
    if(latencyProbe_ || latencyFuture_.valid() || recorder_)throw std::runtime_error("Finish latency calibration first");
    const auto key=latencyDeviceKey();
    if (!measured && (!latencyManualKey_ || !latencyManualKey_->matchesConfiguration(key)))
        throw std::runtime_error("Prepare the audio configuration before editing manual compensation.");
    if(measured && (!latencyMeasurement_ || !latencyMeasurement_->stable || !latencyMeasurementKey_.matchesConfiguration(key)))throw std::runtime_error("Latency measurement is unstable or belongs to another device configuration");
    LatencyProfile profile{key,measured?std::int64_t(latencyMeasurement_->frames):latencyManualFrames_,measured,true};
    saveLatencyProfile(user_/"recording-latency.json",latencyProfiles_,std::move(profile));latencyError_.clear();status_="Recording latency compensation saved.";
}
void AppShell::latencyCalibrationPanel(){
    auto run=[&](auto action){try{action();}catch(const std::exception &e){latencyError_=e.what();status_=e.what();}};
    const auto cancel=[&]{
        if (latencyProbe_) stopLatencyCalibration();
        if (latencyFuture_.valid()) {
            latencyDiscardAnalysis_=true;
            latencyError_="Latency calibration cancelled";
        }
    };
    if(latencyProbe_){
        if(latencyPanelOpen_)run([&]{finishLatencyCalibration();});
        else run(cancel);
    }
    auto f=dialog("latency",L("Recording latency"),latencyPanelOpen_,560);
    if(f){
        const auto &t=g().theme();
        f->wrapped(L("Connect a line output to the selected line input. The test plays three quiet sweeps and bypasses monitoring and accompaniment."));
        f->dim(L("Use a cable, not a microphone and loudspeakers. No input opens until you start the test."));
        const bool busy=bool(latencyProbe_) || latencyFuture_.valid();
        f->pushDisabled(busy || bool(recorder_) || recordingFuture_.valid());
        f->integer(L("Calibration input channel"),latencyChannel_,1,std::max(1,recordingChannels_));
        f->combo(L("Calibration output channel"),latencyOutput_,
                 {L("Both output channels"),L("Left output channel"),L("Right output channel")});
        f->checkbox(L("Measure clock drift over 30 seconds"),latencyDriftMode_);
        if(f->button(L("Measure loopback latency"),gui::ButtonStyle::Accent))run([&]{startLatencyCalibration();});
        f->popDisabled();
        if(latencyProbe_){f->sameLine();if(f->button(L("Cancel calibration")))run(cancel);if(latencyProbe_)f->progress(latencyProbe_->progress());}
        if(latencyFuture_.valid() && !latencyDiscardAnalysis_){
            if(f->button(L("Cancel calibration")))run(cancel);
            if(!latencyDiscardAnalysis_)f->text(L("Analyzing loopback latency..."),t.accent);
        }
        const auto key=preparedLatencyDeviceKey();
        std::optional<LatencyProfile> profile;
        if (key)
            if (const auto *saved=findLatencyProfile(latencyProfiles_,*key)) profile=*saved;
        if (key && (!latencyManualKey_ || !latencyManualKey_->matchesConfiguration(*key))) {
            const auto manualId=g().id(L("Manual advance frames"));
            if (g().focused()==manualId) g().unfocus();
            if (g().isActive(manualId)) g().clearActive();
            latencyManualFrames_=profile ? int(profile->advanceFrames) : 0;
            latencyManualKey_=key;
        }
        if(latencyMeasurement_){
            const auto &r=*latencyMeasurement_;
            const bool matchingDevice=key && key->matchesConfiguration(latencyMeasurementKey_);
            f->wrapped(latencyMeasurementKey_.outputName+" \xe2\x86\x92 "+latencyMeasurementKey_.inputName);
            char text[160];
            std::snprintf(text,sizeof(text),"%u / %u / %u %s",r.delays[0],r.delays[1],r.delays[2],L("frames"));f->text(text);
            std::snprintf(text,sizeof(text),"%s: %u (%.3f ms)",L("Round-trip latency"),r.frames,1000.*r.frames/latencyMeasurementKey_.rate);f->text(text,t.lcdText);
            std::snprintf(text,sizeof(text),"%s: %.3f | %s: %.1f",L("Correlation confidence"),r.confidence,L("Delay spread (frames)"),r.jitterFrames);f->text(text);
            std::snprintf(text,sizeof(text),"%s: %+.2f ppm (%u s)",L("Clock drift"),r.driftPpm,r.driftSpanFrames/latencyMeasurementKey_.rate);f->text(text);
            if(!r.stable)f->warning(L("Unstable timing: automatic application is disabled. Clock drift is not corrected."));
            if (!matchingDevice)
                f->dim(L("Prepare the measured input and output configuration to apply this result."));
            f->pushDisabled(busy || !r.stable || !matchingDevice || bool(recorder_));
            if(f->button(L("Use measured latency")))run([&]{applyLatencyProfile(true);});
            f->popDisabled();
        }
        f->separator();
        f->pushDisabled(busy || bool(recorder_) || recordingFuture_.valid());
        const int limit=int(key ? key->rate : audioSettings_.sampleRate)*2;
        f->pushDisabled(!key);
        int manualFrames=key ? latencyManualFrames_ : 0;
        if (f->integer(L("Manual advance frames"),manualFrames,-limit,limit))
            latencyManualFrames_=manualFrames;
        f->dim(L("Positive values place recorded audio earlier; negative values place it later. The raw WAV is preserved."));
        if(f->button(L("Save manual compensation")))run([&]{applyLatencyProfile(false);});
        f->popDisabled();
        if (profile) {
            const auto p=*profile;
            bool enabled=p.enabled;
            if(f->checkbox(L("Apply matching latency profile"),enabled))run([&]{
                setLatencyProfileEnabled(user_/"recording-latency.json",latencyProfiles_,p.device,enabled);
            });
            f->wrapped(p.device.outputName+" \xe2\x86\x92 "+p.device.inputName);
            char text[160];
            std::snprintf(text,sizeof(text),"%u Hz | %u ch | %u / %u %s | %lld",p.device.rate,p.device.channels,p.device.requestedBuffer,p.device.actualBuffer,L("frames"),static_cast<long long>(p.advanceFrames));
            f->text(text);
            f->dim(L("Latency profile matches the prepared input."));
        } else if (!latencyProfiles_.empty()) {
            f->dim(L("Latency profile does not match; hardware compensation will not be applied."));
        }
        f->popDisabled();
        f->dim(L("With accompaniment, recording compensation includes known Mixer latency. The profile applies a fixed offset."));
        if(!latencyError_.empty())f->warning(L(latencyError_.c_str()));
    }
    endDialog("latency",f);
    if (!latencyFuture_.valid())
        return;
    if (!latencyPanelOpen_ && !latencyDiscardAnalysis_)
        cancel();
    if (latencyFuture_.wait_for(std::chrono::seconds(0))!=std::future_status::ready)
        return;
    const bool discarded=std::exchange(latencyDiscardAnalysis_,false);
    if (discarded) {
        try { latencyFuture_.get(); } catch (...) {} // The result and any analysis error belong to a cancelled run.
    } else {
        run([&]{
            latencyMeasurement_=latencyFuture_.get();
            status_="Latency measurement ready; apply it explicitly.";
        });
    }
    g().requestRedraw(0);
}
}
