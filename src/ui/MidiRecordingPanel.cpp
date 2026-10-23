// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "project/ProjectIO.h"
#include "ui/AppShell.h"
#include <algorithm>
#include <imgui.h>
namespace cw {
double AppShell::midiRecordingBeat() const {
    if(midiLoop_){const auto beat=midiLoop_->beatAt(engine_.capturePosition());return midiTake_?std::min(beat,midiLoop_->limit(midiTake_->origin())):beat;}
    return TempoMap(document_).beatAt(double(engine_.position()) /
                                      (device_ ? device_->sampleRate() : 48000));
}
void AppShell::startMidiRecording() {
    if (midiTake_)
        return;
    if (!midiInput_ && !headlessAudio_)
        throw std::runtime_error("Connect MIDI input before recording");

    if (pluginTake_ || recordingOpen_ || recorder_ || recordingFuture_.valid() || dragging_ || clipDragging_ ||
        velocityDragging_ || automationDragging_ || rangeDragging_ || mixBefore_)
        throw std::runtime_error("Finish current edit or audio recording first");
    if (playing_ && midiCountInBars_)
        throw std::runtime_error("Stop playback before count-in recording");
    midiLoop_.reset();
    if(loop_){
        midiLoop_.emplace(document_,device_?device_->sampleRate():48000);
        if(playing_ && (engine_.position()<midiLoop_->first || engine_.position()>midiLoop_->last))throw std::runtime_error("Move playback inside the loop range before recording");
        if(!playing_ && (seekBeat_<midiLoop_->start || seekBeat_>=midiLoop_->end)){seekBeat_=midiLoop_->start;paused_=false;}
    }
    if (!playing_)
        play(midiCountInBars_);
    if (!playing_)
        throw std::runtime_error("No audio device. WAV export is available.");
    releaseMidiNotes();
    midiTake_ = std::make_unique<MidiTakeRecorder>(document_.channels[channelIndex_].id,
                                                   midiRecordingBeat());
    midiRecordFrame_ = midiLoop_?engine_.capturePosition():engine_.position();
    engine_.setMidiLoopRecording(bool(midiLoop_));
    midiLoopPattern_=newId();midiLoopClip_=newId();midiLoopRevision_=0;midiLoopPublishedRevision_=UINT64_MAX;midiLoopPublishedEnd_=-1;
    midiError_.clear();
    status_ = "Recording MIDI take";
}
void AppShell::finishMidiRecording(bool keep) {
    if (!midiTake_)
        return;
    // Freeze the callback before observing the final unfolded position.
    if(device_ && !device_->stop()){device_.reset();inputSession_=false;}
    const auto stateBefore=document_;
    bool stateFailed=false;
    try{engine_.captureStates(document_);}catch(const std::exception &e){stateFailed=true;midiError_=e.what();}
    if(!keep){
        const bool looping=bool(midiLoop_),stateChanged=stateBefore!=document_;
        midiTake_.reset();midiLoop_.reset();if(looping)preparedDocument_.reset();stop();changed(stateBefore);
        status_=stateFailed?"MIDI take discarded; plugin state capture failed. Open MIDI input for details.":stateChanged?"MIDI take discarded; current plugin state retained":"MIDI take discarded; project unchanged";return;
    }
    const double beat = midiRecordingBeat(), origin = midiTake_->origin();
    const auto &raw = midiTake_->finish(std::max({beat, origin, midiTake_->latestBeat()}));
    const auto notes=midiLoop_?midiLoop_->fold(raw,origin,std::max(beat,midiTake_->latestBeat())):raw;
    const bool looping=bool(midiLoop_);
    if (!keep || notes.empty()) {
        midiTake_.reset();midiLoop_.reset();
        if(looping)preparedDocument_.reset();
        stop();changed(stateBefore);
        status_=stateFailed?"MIDI take kept; plugin state capture failed. Open MIDI input for details.":stateBefore!=document_?"MIDI recording empty; current plugin state retained":"MIDI recording empty; project unchanged";
        return;
    }
    auto before = document_, next = document_;
    Pattern pattern;
    pattern.id = looping?midiLoopPattern_:newId();
    pattern.name = std::string(L("MIDI take")) + " " + std::to_string(next.patterns.size() + 1);
    pattern.notes = notes;
    Clip clip;
    clip.id = looping?midiLoopClip_:newId();
    clip.patternId = pattern.id;
    clip.channelId = midiTake_->channel();
    clip.start = Beat::fromDouble(looping?midiLoop_->start:origin);
    double length = std::max(1. / 480, beat - origin);
    for (const auto &note : notes)
        length = std::max(length, note.start.value() + note.duration.value());
    clip.length = Beat::fromDouble(looping?midiLoop_->length:length);
    auto track = std::find_if(next.channels.begin(), next.channels.end(),
                              [&](const auto &channel) { return channel.id == clip.channelId; });
    if (track == next.channels.end())
        throw std::runtime_error("Recorded MIDI target track is missing");
    clip.row = int(track - next.channels.begin());
    next.patterns.push_back(std::move(pattern));
    next.clips.push_back(clip);
    validate(next);
    midiTake_.reset();midiLoop_.reset();
    if(looping)preparedDocument_.reset();
    stop();
    document_ = std::move(next);
    patternIndex_ = document_.patterns.size() - 1;
    clipSelection_ = clip.id;
    playlistVisible_ = true;
    changed(before);
    status_ = stateFailed?"MIDI take kept; plugin state capture failed. Open MIDI input for details.":"MIDI take recorded; Undo removes the take";
}
void AppShell::updateMidiLoopPlayback(){
    if(!midiTake_ || !midiLoop_ || engine_.countInRemaining() || playbackCompileTicket_)return;
    const auto finish=std::min(midiLoop_->completedEnd(engine_.capturePosition()),midiLoop_->limit(midiTake_->origin()));
    if(finish<=midiTake_->origin() || (finish==midiLoopRequestedEnd_ && midiLoopRequestedRevision_==midiLoopRevision_))return;
    auto notes=midiLoop_->fold(midiTake_->snapshot(finish),midiTake_->origin(),finish);
    if(notes.empty())return;
    auto next=document_;Pattern pattern;pattern.id=midiLoopPattern_;pattern.name="MIDI loop overdub";pattern.notes=std::move(notes);
    Clip clip;clip.id=midiLoopClip_;clip.patternId=pattern.id;clip.channelId=midiTake_->channel();clip.start=Beat::fromDouble(midiLoop_->start);clip.length=Beat::fromDouble(midiLoop_->length);clip.row=int(channelIndex_);
    next.patterns.push_back(std::move(pattern));next.clips.push_back(std::move(clip));
    playbackReady_.reset();playbackLoopEnd_=finish;playbackLoopRevision_=midiLoopRevision_;
    playbackCompileTicket_=playbackCompiler_.submit(preparedDocument_,std::make_shared<const Document>(std::move(next)),engine_.playbackCompileContext(),true);
    midiLoopRequestedEnd_=finish;midiLoopRequestedRevision_=midiLoopRevision_;
}
void AppShell::midiRecordingPanel() {
    const auto title = std::string(L("Recording MIDI take")) + "###midi-recording";
    if (!midiTake_) {
        // Space, automatic limits and transport may finish outside this popup.
        if (ImGui::IsPopupOpen(title.c_str()) && ImGui::BeginPopupModal(title.c_str())) {
            ImGui::CloseCurrentPopup();
            ImGui::EndPopup();
        }
        return;
    }
    ImGui::SetNextWindowSize(ImVec2(480, 0), ImGuiCond_Appearing);
    if (!ImGui::IsPopupOpen(title.c_str()))
        ImGui::OpenPopup(title.c_str());
    if (!ImGui::BeginPopupModal(title.c_str(), nullptr,
                                ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_AlwaysAutoResize))
        return;
    if (engine_.countInRemaining()) {
        ImGui::Text("%s: %.2f s", L("Count-in"),
                    double(engine_.countInRemaining()) / (device_ ? device_->sampleRate() : 48000));
        ImGui::TextWrapped("%s", L("Count-in keys are ignored; play after the countdown"));
    } else
        ImGui::TextUnformatted(L("Recording MIDI take"));
    ImGui::Text("%s: %s", L("Target track"), document_.channels[channelIndex_].name.c_str());
    ImGui::Text("%s: %zu", L("Recorded notes"), midiTake_->size());
    ImGui::Text("%s: %.3f", L("Start / beats"), midiLoop_?midiLoop_->start+std::fmod(midiTake_->origin()-midiLoop_->start,midiLoop_->length):midiTake_->origin());
    ImGui::Text("%s: %.3f", L("Position / beats"), midiLoop_?TempoMap(document_).beatAt(double(engine_.position())/(device_?device_->sampleRate():48000)):midiRecordingBeat());
    if(midiLoop_){
        ImGui::Text("%s: %.3f - %.3f",L("MIDI loop range"),midiLoop_->start,midiLoop_->end);
        ImGui::Text("%s: %.0f",L("Loop pass"),std::min(512.,1+std::floor((midiRecordingBeat()-midiLoop_->start)/midiLoop_->length+1e-9)-std::floor((midiTake_->origin()-midiLoop_->start)/midiLoop_->length+1e-9)));
        ImGui::TextWrapped("%s",L("Limits: 10 minutes, 512 passes, 8192 input notes; 32768 folded segments."));
        ImGui::TextWrapped("%s",L("Completed passes join playback at a later loop boundary. Held keys stay live; Keep merges the passes into one part."));
        ImGui::TextDisabled("%s",playbackCompileTicket_?L("Preparing playback update..."):" ");
    }
    ImGui::TextWrapped("%s", L("Sustain is recorded as note length; no input latency calibration"));
    auto box = [](auto &value) {
        auto a = ImGui::GetItemRectMin(), b = ImGui::GetItemRectMax();
        value = {a.x, a.y, b.x, b.y};
    };
    try {
        if (ImGui::Button(L("Stop and keep MIDI take"))) {
            finishMidiRecording(true);
            ImGui::CloseCurrentPopup();
        }
        box(midiKeepBox_);
        ImGui::SameLine();
        if (ImGui::Button(L("Discard MIDI take"))) {
            finishMidiRecording(false);
            ImGui::CloseCurrentPopup();
        }
        box(midiDiscardBox_);
    } catch (const std::exception &e) {
        midiError_ = e.what();
    }
    if (!midiError_.empty())
        ImGui::TextWrapped("%s", L(midiError_.c_str()));
    ImGui::EndPopup();
}
} // namespace cw
