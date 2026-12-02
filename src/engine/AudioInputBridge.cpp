// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "engine/AudioInputBridge.h"
#include "engine/AudioEngine.h"
#include "engine/AudioRecorder.h"
#include "engine/LatencyCalibration.h"
#include <algorithm>
#include <chrono>
#include <cmath>
#include <stdexcept>
namespace cw {
AudioInputBridge::AudioInputBridge(AudioEngine &engine,unsigned rate,unsigned channels):engine_(engine),rate_(rate),channels_(channels){
    if(rate<8000 || rate>384000 || channels<1 || channels>2)throw std::runtime_error("Invalid audio input format");
}
void AudioInputBridge::attachRecorder(AudioRecorder *recorder,const RecordingWindow &window,const RecordingPostroll &postroll){
    if(recorder && calibration_)throw std::runtime_error("Stop latency calibration before recording");
    if(recorder && (recorder->sampleRate()!=rate_ || recorder->channels()!=channels_))throw std::runtime_error("Capture settings do not match recording format");
    if(recorder && window.last<=window.first)throw std::runtime_error("Invalid recording window");
    if(recorder && postroll.frames && (window.first || postroll.trigger==0 ||
        postroll.trigger>recorder->maximumFrames() || postroll.frames>recorder->maximumFrames()-postroll.trigger ||
        window.last!=postroll.trigger+postroll.frames))throw std::runtime_error("Invalid recording post-roll");
    recorder_=recorder;window_=window;windowLast_=window.last;postroll_=postroll;
    postrollActive_=false;postrollRequested_=false;recordingCursor_=0;recordingPosition_=0;
    recordingPhase_=!recorder?RecordingPhase::Idle:window.first?RecordingPhase::Waiting:RecordingPhase::Capturing;
}
void AudioInputBridge::attachCalibration(LatencyCalibration *probe){
    if(probe && (recorder_ || probe->rate()!=rate_))throw std::runtime_error("Latency probe format or recording conflict");
    calibration_=probe;
}
bool AudioInputBridge::requestPostroll() noexcept {
    if(!postroll_.frames)return false;
    postrollRequested_.store(true,std::memory_order_release);return true;
}
void AudioInputBridge::process(const float *input,float *output,std::uint32_t frames,bool streamDisrupted,
                               std::uint64_t callbackNs,PreviewClockBlock previewClock) noexcept {
    // Only the audio owner may close a Punch gate or stop accepting input.
    if(streamDisrupted && (recorder_ || calibration_)){
        if(recorder_ && recordingPhase_.load(std::memory_order_relaxed)!=RecordingPhase::Failed){
            recorder_->endCapture();
            recordingPhase_.store(RecordingPhase::Failed,std::memory_order_release);
        }
        peak_.store(0,std::memory_order_relaxed);
        std::fill_n(output,std::size_t(frames)*2,0.f);
        return;
    }
    // A disrupted input cannot feed the Mixer, even if output callbacks continue.
    if(streamDisrupted)input=nullptr;
    const auto ns=callbackNs?callbackNs:std::uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch()).count());
    float peak=0;
    if(input)for(std::size_t i=0;i<std::size_t(frames)*channels_;++i)if(std::isfinite(input[i]))peak=std::max(peak,std::abs(input[i]));
    if(!input)missing_.fetch_add(frames,std::memory_order_relaxed);
    peak_.store(peak,std::memory_order_relaxed);
    if(calibration_)calibration_->process(input,channels_,output,frames);
    else {
        auto beginPostroll=[&]{
            if(!postrollActive_ && postroll_.frames && recorder_ && recorder_->accepting() &&
               (postrollRequested_.load(std::memory_order_acquire) || recordingCursor_>=postroll_.trigger)){
                postrollActive_=true;
                windowLast_.store(std::min(window_.last,recordingCursor_+postroll_.frames),std::memory_order_release);
                recorder_->closePunch(recordingCursor_);
                engine_.beginPostroll(); // Note Off, never reset PDC/FX/plugin state.
            }
        };
        if(recorder_)recorder_->applyPunchRequest(recordingCursor_);
        beginPostroll();
        std::uint32_t offset=0;
        while(offset<frames){
            auto count=frames-offset;
            if(recorder_ && !postrollActive_ && postroll_.frames && recordingCursor_<postroll_.trigger)
                count=std::uint32_t(std::min(std::uint64_t(count),postroll_.trigger-recordingCursor_));
            const auto *source=input?input+std::size_t(offset)*channels_:nullptr;
            if(recorder_){
                const auto end=recordingCursor_+std::min(std::uint64_t(count),UINT64_MAX-recordingCursor_);
                const auto first=std::max(recordingCursor_,window_.first),last=std::min(end,windowLast_.load(std::memory_order_relaxed));
                if(last>first && recorder_->accepting())recorder_->push(source?source+std::size_t(first-recordingCursor_)*channels_:nullptr,unsigned(last-first));
                recordingCursor_=end;recordingPosition_.store(end,std::memory_order_relaxed);
                if(end>=windowLast_.load(std::memory_order_relaxed))recorder_->endCapture();
                if(!recorder_->accepting())recorder_->closePunch(std::min(recordingCursor_,recorder_->frames()));
            }
            engine_.processInputAt(source,channels_,output+std::size_t(offset)*2,count,
                                   ns+std::uint64_t(double(offset)*1e9/rate_),previewClock.advanced(offset));
            offset+=count;
            beginPostroll(); // Also acknowledge an exact end-of-block automatic cut.
        }
        if(recorder_){
            const auto phase=!recorder_->accepting()?(recorder_->droppedFrames()?RecordingPhase::Failed:RecordingPhase::Complete):
                postrollActive_?RecordingPhase::Postroll:recordingCursor_<window_.first?RecordingPhase::Waiting:RecordingPhase::Capturing;
            recordingPhase_.store(phase,std::memory_order_release);
        }
    }
    frames_.fetch_add(frames,std::memory_order_relaxed);
}
}
