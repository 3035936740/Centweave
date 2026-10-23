// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "ui/AppShell.h"
#include <imgui.h>
#include <cmath>
namespace cw {
void AppShell::releaseMidiNotes() {
    midiPerformance_.panic([&](MidiAction action) {
        if (!(midiMain_ ? engine_ : auditionEngine_)
                 .previewNote(action.id, midiChannel_, 440, 0, false))
            midiOutputFailed_ = true;
    });
}
void AppShell::handleMidi(std::uint32_t packed,std::uint64_t timestampNs) {
    auto message = decodeMidi(packed);
    if (!message || latencyProbe_ || recordingOpen_ || (midiTake_ && engine_.countInRemaining()))
        return;
    const auto &channel = document_.channels[channelIndex_];
    const bool main = playing_ || (enginePreviewing_ && !paused_);
    if (midiTarget_ != channel.id || (midiPerformance_.voices() && main != midiMain_))
        releaseMidiNotes();
    midiTarget_ = channel.id;
    double recordEventBeat=midiTake_?midiRecordingBeat():0.;
    if(midiTake_ && timestampNs){const auto frame=engine_.midiEventFrameAt(timestampNs,bool(midiLoop_));if(frame==-2 || (frame<0 && (!engine_.midiEventFirstTimestamp(bool(midiLoop_)) || timestampNs<engine_.midiEventFirstTimestamp(bool(midiLoop_)))))return; if(frame<0)throw std::runtime_error("MIDI timestamp outside audio clock history");if(std::uint64_t(frame)<midiRecordFrame_)return;recordEventBeat=midiLoop_?midiLoop_->beatAt(std::uint64_t(frame)):TempoMap(document_).beatAt(double(frame)/(device_?device_->sampleRate():48000));}
    if(midiTake_ && midiLoop_ && recordEventBeat>=midiLoop_->limit(midiTake_->origin()))return;
    midiPerformance_.dispatch(*message, [&](MidiAction action) {
        if (action.on) {
            std::optional<double> hz;
            if (document_.tuning.keyboardMapping)
                hz = mappedKeyHz(document_.tuning, int(action.key));
            else
                hz = standardHz(action.key) * document_.referenceHz / 440;
            if (!hz)
                return;
            if (midiTake_)
                midiTake_->capture(action, recordEventBeat, hz);
            midiLastHz_ = *hz;
            midiLastKey_ = action.key;
            if (!device_ && !headlessAudio_)
                throw std::runtime_error("No audio device. WAV export is available.");
            keyboardOff();
            prepareKeyboardAudition();
            midiMain_ = keyboardMain_;
            midiChannel_ = keyboardChannel_;
            if (!(midiMain_ ? engine_ : auditionEngine_)
                     .previewNote(action.id, midiChannel_, *hz, action.velocity, true))
                midiOutputFailed_ = true;
        } else {
            if (midiTake_)
                midiTake_->capture(action, recordEventBeat);
            if (!(midiMain_ ? engine_ : auditionEngine_)
                     .previewNote(action.id, midiChannel_, 440, 0, false))
                midiOutputFailed_ = true;
        }
    },[&](MidiExpression expression){
        if(expression.pitch){
            if(midiTake_)midiTake_->capturePitch(expression.id,expression.pitchCents,recordEventBeat);
            const auto root=document_.tuning.keyboardMapping?mappedKeyHz(document_.tuning,int(expression.key)):std::optional<double>(standardHz(expression.key)*document_.referenceHz/440);
            if(root && !(midiMain_?engine_:auditionEngine_).previewPitch(expression.id,midiChannel_,*root*std::exp2(expression.pitchCents/1200)))midiOutputFailed_=true;
            return;
        }
        if(midiTake_)midiTake_->captureExpression(expression,recordEventBeat);
        if(!(midiMain_?engine_:auditionEngine_).previewExpression(expression.id,midiChannel_,expression.value,expression.brightness))midiOutputFailed_=true;
    });
    if(midiTake_ && midiLoop_)++midiLoopRevision_;
}
void AppShell::midiTick() {
    try {
    if (midiTake_ && (document_.channels[channelIndex_].id != midiTake_->channel() ||
                      ((midiLoop_?engine_.capturePosition():engine_.position()) >= midiRecordFrame_ &&
                       (midiLoop_?engine_.capturePosition():engine_.position()) - midiRecordFrame_ >=
                           std::uint64_t((device_ ? device_->sampleRate() : 48000) * 600))))
        finishMidiRecording(true);
    if (midiTarget_ != document_.channels[channelIndex_].id || recordingOpen_)
        releaseMidiNotes();
    if(midiTake_ && midiLoop_ && midiRecordingBeat()>=midiLoop_->limit(midiTake_->origin()))finishMidiRecording(true);
    if (!midiInput_){updateMidiLoopPlayback();return;}
        if (midiInput_->takeFailure())
            throw std::runtime_error("MIDI input overflow or driver error");
        for (int i = 0; i < 16; ++i) {
            auto message = midiInput_->popStamped();
            if (!message)
                break;
            if(!message->timestampNs)throw std::runtime_error("Invalid MIDI driver timestamp");
            handleMidi(message->packed,message->timestampNs);
        }
        updateMidiLoopPlayback();
        if (midiOutputFailed_)
            throw std::runtime_error("MIDI audition queue overflow");
    } catch (const std::exception &e) {
        midiInput_.reset();
        midiConnectedName_.clear();
        try{stop();}catch(...){
            if(device_ && !device_->stop())device_.reset();
            playing_=false;inputRunning_=false; // Preserve the staged take for explicit Keep/Discard.
        }
        midiOutputFailed_ = false;
        midiError_ = e.what();
        status_ = midiError_;
    }
}
void AppShell::midiPanel() {
    if (ImGui::Button(L("MIDI input"))) {
        midiDevices_ = WinMidiInput::devices();
        midiDeviceIndex_ = midiDevices_.empty() ? -1 : 0;
        ImGui::OpenPopup("MidiInput");
    }
    auto box = [](auto &value) {
        auto a = ImGui::GetItemRectMin(), b = ImGui::GetItemRectMax();
        value = {a.x, a.y, b.x, b.y};
    };
    box(midiButtonBox_);
    midiPopupOpen_ = false;
    ImGui::SetNextWindowSize(ImVec2(480, 0), ImGuiCond_Appearing);
    if (!ImGui::BeginPopup("MidiInput"))
        return;
    midiPopupOpen_ = true;
    ImGui::TextUnformatted(L("MIDI input"));
    ImGui::Separator();
    if (midiDevices_.empty())
        ImGui::TextWrapped("%s", L("No MIDI input devices found"));
    const char *selected = midiDeviceIndex_ >= 0 && midiDeviceIndex_ < int(midiDevices_.size())
                               ? midiDevices_[midiDeviceIndex_].name.c_str()
                               : L("No device selected");
    if (ImGui::BeginCombo(L("Input device"), selected)) {
        for (std::size_t i = 0; i < midiDevices_.size(); ++i)
            if (ImGui::Selectable(midiDevices_[i].name.c_str(), midiDeviceIndex_ == int(i)))
                midiDeviceIndex_ = int(i);
        ImGui::EndCombo();
    }
    if (ImGui::Button(L("Refresh devices"))) {
        midiDevices_ = WinMidiInput::devices();
        midiDeviceIndex_ = midiDevices_.empty() ? -1 : 0;
    }
    ImGui::BeginDisabled(midiDeviceIndex_ < 0 || midiDeviceIndex_ >= int(midiDevices_.size()));
    if (ImGui::Button(L("Connect MIDI"))) {
        try {
            auto input = std::make_unique<WinMidiInput>(midiDevices_[midiDeviceIndex_].id);
            releaseMidiNotes();
            midiInput_ = std::move(input);
            midiConnectedName_ = midiDevices_[midiDeviceIndex_].name;
            midiError_.clear();
            midiOutputFailed_ = false;
        } catch (const std::exception &e) {
            midiError_ = e.what();
        }
    }
    ImGui::EndDisabled();
    ImGui::SameLine();
    if (ImGui::Button(L("Disconnect MIDI"))) {
        midiInput_.reset();
        releaseMidiNotes();
        midiConnectedName_.clear();
    }
    ImGui::SameLine();
    if (ImGui::Button(L("MIDI Panic")))
        releaseMidiNotes();
    box(midiPanicBox_);
    if (!midiConnectedName_.empty())
        ImGui::TextWrapped("%s: %s", L("Connected"), midiConnectedName_.c_str());
    ImGui::TextWrapped("%s: %s", L("Target track"), document_.channels[channelIndex_].name.c_str());
    ImGui::Text("%s: %u", L("Held MIDI keys"), midiPerformance_.voices());
    if (midiLastHz_ > 0)
        ImGui::Text("%s: %u / %.6f Hz", L("Last MIDI note"), midiLastKey_, midiLastHz_);
    const char *countOptions[] = {L("No count-in"), L("One bar"), L("Two bars")};
    ImGui::SetNextItemWidth(180);
    ImGui::Combo(L("Count-in"), &midiCountInBars_, countOptions, 3);
    ImGui::BeginDisabled(!midiInput_ && !headlessAudio_);
    if (ImGui::Button(L("Record MIDI take"))) {
        try {
            startMidiRecording();
            ImGui::CloseCurrentPopup();
        } catch (const std::exception &e) {
            midiError_ = e.what();
        }
    }
    box(midiRecordBox_);
    ImGui::EndDisabled();
    ImGui::TextWrapped("%s", L("Timestamped MIDI recording; loop overdub, pitch, pressure and brightness; no SysEx"));
    ImGui::TextWrapped("%s",
                       L("KBM mapping or chromatic project tuning; up to 32 held MIDI notes"));
    if (!midiError_.empty())
        ImGui::TextWrapped("%s", L(midiError_.c_str()));
    ImGui::EndPopup();
}
} // namespace cw
