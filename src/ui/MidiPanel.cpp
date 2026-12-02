// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "ui/AppShell.h"
#include "instruments/sf2/Sf2Instrument.h"
#include "plugins/PluginInputContinuation.h"
#include "plugins/PluginInputHistory.h"
#include "core/Paths.h"
#include "core/SettingsFileWriteLock.h"
#ifdef _WIN32
#include "platform/windows/WinMidiShortInput.h"
#endif
#include <cstdio>
#include <fstream>
#include <iomanip>
#include <cmath>
#include <exception>
#include <algorithm>
#include <utility>
namespace cw {
namespace {
int refreshedMidiSelection(const std::vector<MidiDevice> &previous,int index,
                           const std::vector<MidiDevice> &current,bool firstEnumeration) {
    if(firstEnumeration)return current.empty()?-1:0;
    if(index<0 || std::size_t(index)>=previous.size())return -1;

    const auto &selected=previous[std::size_t(index)];
    const auto matches=[&](const MidiDevice &port){
        return port.name==selected.name && port.deviceInterface==selected.deviceInterface;
    };
    if(std::count_if(previous.begin(),previous.end(),matches)!=1 ||
       std::count_if(current.begin(),current.end(),matches)!=1)return -1;

    const auto found=std::find_if(current.begin(),current.end(),matches);
    // Without a device path, a name alone cannot identify a renumbered port.
    if(selected.deviceInterface.empty() && found->id!=selected.id)return -1;
    return int(found-current.begin());
}
std::vector<std::string> midiPortLabels(const std::vector<MidiDevice> &ports) {
    std::vector<std::string> labels;
    labels.reserve(ports.size());
    for(const auto &port:ports){
        auto label=port.name;
        if(std::count_if(ports.begin(),ports.end(),[&](const auto &other){return other.name==port.name;})>1)
            label+=" (#"+std::to_string(port.id)+")";
        labels.push_back(std::move(label));
    }
    return labels;
}
} // namespace

std::string AppShell::midiRecordingProfileKey(std::string_view name,std::string_view deviceInterface) const {
    if(name.empty())return {};
    if(!deviceInterface.empty() && std::count_if(midiDevices_.begin(),midiDevices_.end(),[&](const auto &port){
        return port.name==name && port.deviceInterface==deviceInterface;
    })<=1){
        // A device interface can expose several WinMM ports. Include its
        // port name and keep the transient numeric ID out of persisted keys.
        return "winmm:"+std::to_string(deviceInterface.size())+":"+std::string(deviceInterface)+std::string(name);
    }
    if(std::count_if(midiDevices_.begin(),midiDevices_.end(),[&](const auto &port){return port.name==name;})>1)return {};
    return std::string(name);
}
int AppShell::midiRecordingAdvance(std::string_view name,std::string_view deviceInterface) const {
    const auto key=midiRecordingProfileKey(name,deviceInterface);
    if(key.empty())return 0;
    if(const auto it=midiRecordingAdvances_.find(key);it!=midiRecordingAdvances_.end())return it->second;
    const auto legacyKey=midiRecordingProfileKey(name,{});
    const auto legacy=midiRecordingAdvances_.find(legacyKey);
    return legacy==midiRecordingAdvances_.end()?0:legacy->second;
}
std::pair<std::string_view,std::string_view> AppShell::midiOffsetProfile() const noexcept {
#ifdef _WIN32
    if(midiLoopbackInputIndex_>=0 && midiLoopbackInputIndex_<int(midiDevices_.size())){
        const auto &port=midiDevices_[std::size_t(midiLoopbackInputIndex_)];
        return {port.name,port.deviceInterface};
    }
#endif
    if(!midiInput_ && midiDeviceIndex_>=0 && midiDeviceIndex_<int(midiDevices_.size())){
        const auto &port=midiDevices_[std::size_t(midiDeviceIndex_)];
        return {port.name,port.deviceInterface};
    }
    return {midiConnectedName_,midiConnectedInterface_};
}
#ifdef _WIN32
bool AppShell::midiLoopbackInputConflicts(const MidiDevice &port) const noexcept {
    if(!midiInput_)return false;
    if(midiConnectedName_.empty())return true;
    return port.name==midiConnectedName_ && (port.deviceInterface.empty() || midiConnectedInterface_.empty() ||
                                             port.deviceInterface==midiConnectedInterface_);
}
bool AppShell::canMeasureMidiLoopback() const noexcept {
    if(midiLoopbackFuture_.valid() || midiTake_ || recorder_ || pluginTake_ ||
       midiLoopbackInputIndex_<0 || midiLoopbackInputIndex_>=int(midiDevices_.size()) ||
       midiLoopbackOutputIndex_<0 || midiLoopbackOutputIndex_>=int(midiLoopbackOutputs_.size()))return false;
    const auto &input=midiDevices_[std::size_t(midiLoopbackInputIndex_)];
    const auto &output=midiLoopbackOutputs_[std::size_t(midiLoopbackOutputIndex_)];
    return !midiLoopbackInputConflicts(input) && findWinMidiDevice(input,midiDevices_,true) &&
        findWinMidiDevice(output,midiLoopbackOutputs_,true);
}
#endif
std::map<std::string,int> AppShell::readMidiRecordingAdvances(std::istream &file,bool requireComplete) {
    std::map<std::string,int> offsets;
    while(file>>std::ws){
        if(file.eof())break;
        std::string device;
        int advance=0;
        if(!(file>>std::quoted(device)>>advance)){
            if(requireComplete)throw std::runtime_error("Could not save MIDI recording offset.");
            break;
        }
        if(!device.empty() && advance>=-midiRecordingAdvanceLimitMs_ && advance<=midiRecordingAdvanceLimitMs_)
            offsets.insert_or_assign(std::move(device),advance);
    }
    if(requireComplete && file.bad())throw std::runtime_error("Could not save MIDI recording offset.");
    return offsets;
}
void AppShell::saveMidiRecordingAdvance(const std::string &name,int milliseconds,std::string_view deviceInterface){
    const auto key=midiRecordingProfileKey(name,deviceInterface);
    if(midiTake_ || key.empty() || milliseconds< -midiRecordingAdvanceLimitMs_ || milliseconds>midiRecordingAdvanceLimitMs_)
        throw std::invalid_argument("MIDI recording offset cannot be applied.");
    const auto path=user_/"midi-recording-offsets.txt";
    const SettingsFileWriteLock lock(path,"Could not save MIDI recording offset.","Could not save MIDI recording offset.");
    std::map<std::string,int> next;
    {
        std::ifstream saved(path);
        if(saved)next=readMidiRecordingAdvances(saved,true);
        else if(std::filesystem::exists(path))throw std::runtime_error("Could not save MIDI recording offset.");
    }
    // Explicit zero on an identified port overrides its old name-only profile.
    if(milliseconds || key!=name)next.insert_or_assign(key,milliseconds);
    else next.erase(key);
    const auto temporary=user_/("midi-recording-offset-"+newId()+".tmp");
    try{
        std::ofstream file(temporary);
        for(const auto &[name,advance]:next)file << std::quoted(name) << ' ' << advance << '\n';
        file.close();
        if(!file)throw std::runtime_error("Could not save MIDI recording offset.");
        std::filesystem::rename(temporary,path);
    }catch(...){
        std::error_code ignored;std::filesystem::remove(temporary,ignored);
        throw;
    }
    midiRecordingAdvances_.swap(next);
}
std::optional<double> AppShell::midiCaptureBeat(std::uint64_t timestamp, std::optional<std::int64_t> resolvedFrame) const {
    if(!midiTake_)return 0.;
    if(resolvedFrame && *resolvedFrame<0)return {};
    double beat=midiRecordingBeat();
    if(timestamp){
        const auto frame=resolvedFrame?*resolvedFrame:engine_.midiEventFrameAt(timestamp,bool(midiLoop_));
        if(frame==-2 || (frame<0 && (!engine_.midiEventFirstTimestamp(bool(midiLoop_)) || timestamp<engine_.midiEventFirstTimestamp(bool(midiLoop_)))))return {};
        if(frame<0)throw std::runtime_error("MIDI timestamp outside audio clock history");
        if(std::uint64_t(frame)<midiRecordFrame_)return {};
        const double rate=device_?device_->sampleRate():48000;
        // Shift the resolved project frame, keeping driver admission and
        // live audition on the original clock.
        const auto advance=std::llround(midiTakeAdvanceMs_*rate/1000);
        const auto corrected=std::max<std::int64_t>(std::int64_t(midiRecordFrame_),frame-advance);
        beat=midiLoop_?midiLoop_->beatAt(std::uint64_t(corrected)):TempoMap(document_).beatAt(double(corrected)/rate);
        if(advance)beat=std::max(beat,midiTake_->origin());
    }
    // Preserve receipt order when a driver timestamp regresses or a later
    // short packet was stamped before an already captured SysEx completed.
    // Only the take position is clamped; live audition uses the driver clock.
    beat=std::max({beat,midiTake_->latestBeat(),midiControlTake_?midiControlTake_->latestBeat():0.});
    if(midiLoop_ && beat>=midiLoop_->limit(midiTake_->origin()))return {};
    return beat;
}
void AppShell::appendMidiSysExToInbox(const MidiSysExMessage &message){
    if(!midiSysExInbox_.accept(message))midiSysExError_="SysEx inbox full; save or clear received messages";
}
void AppShell::collectMidiSysExErrors(MidiInputPort *port){
    if(!port)port=midiInput_.get();
    if(!port)return;
    const auto errors=port->takeSysExErrors();
    if(!errors)return;
    midiSysExInputErrors_|=errors;
    if(midiTake_ && midiTakeSysEx_)midiTakeSysExLoss_=true;
}
void AppShell::drainMidiInput(MidiDrain mode){
    if(!midiInput_ || midiDraining_)return;
    midiDraining_=true;struct Finish {bool &v;~Finish(){v=false;}} finish{midiDraining_};
    if(midiPendingPort_!=midiInput_.get()){
        midiPendingPort_=midiInput_.get();midiPendingShort_.reset();midiPendingSysEx_.reset();
        midiClockWaitUntil_={};
    }
    const auto captureActive=[&]{
        return midiTake_ && !latencyProbe_ && !recordingOpen_ && !engine_.countInRemaining();
    };
    const auto recordingFrame=[&](std::uint64_t stamp){
        return engine_.midiEventFrameAt(stamp,bool(midiLoop_),mode!=MidiDrain::Immediate);
    };
    const auto missedClock=[&](std::int64_t frame,std::uint64_t stamp){
        if(frame==MidiRecordingClock::awaitingCallback || frame==MidiRecordingClock::callbackGap)return true;
        if(frame!=-1)return false;
        // A message received before the audio session started does not
        // belong to the take. A missing block within it is timing loss.
        const auto first=engine_.midiEventFirstTimestamp(bool(midiLoop_));
        return (first && stamp>=first) || midiClockWaitUntil_!=std::chrono::steady_clock::time_point{};
    };
    auto defer=[&](bool pending){
        if(mode==MidiDrain::Poll && pending){
            const auto now=std::chrono::steady_clock::now();
            if(midiClockWaitUntil_==std::chrono::steady_clock::time_point{})
                midiClockWaitUntil_=now+std::chrono::milliseconds(100);
            if(now<midiClockWaitUntil_)return true;
        }
        midiClockWaitUntil_={};
        return false;
    };
    auto system=[&]{if(!midiPendingSysEx_){midiPendingSysEx_=midiInput_->popSysEx();
        if(midiPendingSysEx_)appendMidiSysExToInbox(*midiPendingSysEx_);}};
    for(unsigned i=0;i<512;++i){
        if(!midiPendingShort_)midiPendingShort_=midiInput_->popStamped();system();
        // Admission is shared by both producers. After observing either head,
        // recheck the missing head: an older message may have just been published.
        if(!midiPendingShort_ && midiPendingSysEx_)midiPendingShort_=midiInput_->popStamped();
        if(!midiPendingSysEx_ && midiPendingShort_)system();
        if(!midiPendingShort_ && !midiPendingSysEx_)break;
        if(midiPendingSysEx_ && (!midiPendingShort_ || midiPendingSysEx_->inputOrder<midiPendingShort_->inputOrder)){
            const bool recording=midiTakeSysEx_ && captureActive();
            const bool capture=recording && midiPendingSysEx_->timestampNs;
            if(recording && !capture)midiTakeSysExLoss_=true;
            const auto completed=midiPendingSysEx_->completedAtNs;
            const auto frame=capture?recordingFrame(completed):0;
            const bool missed=capture && missedClock(frame,completed);
            if(defer(frame==MidiRecordingClock::awaitingCallback))break;
            auto message=std::move(*midiPendingSysEx_);midiPendingSysEx_.reset();
            if(!message.inputOrder)throw std::runtime_error("Invalid MIDI input sequence");
            if(!capture)continue;
            if(frame<0){
                // The inbox already has the complete message. An evicted
                // clock block cannot place it in the take, but the port is healthy.
                if(missed)midiTakeTimingLoss_=true;
                continue;
            }
            // Use the same clock lookup that passed admission. A callback
            // may publish and overwrite that history before a second lookup.
            if(const auto beat=midiCaptureBeat(completed,frame)){
                if(!midiControlTake_->tryCaptureSysEx({message.bytes.data(),message.size},*beat)){
                    midiTakeSysExLoss_=true;
                    midiSysExError_="SysEx take limit reached";
                }else if(midiLoop_){
                    engine_.deferMidiLoopPublication();
                    ++midiLoopRevision_;
                }
            }
        }else{
            const auto message=*midiPendingShort_;
            if(!message.timestampNs || !message.inputOrder){
                // Drop this copy before reporting the fault. A final take
                // drain must reach the complete records queued after it.
                midiPendingShort_.reset();
                if(captureActive())midiTakeTimingLoss_=true;
                if(mode==MidiDrain::FinishTake)continue;
                throw std::runtime_error("Invalid MIDI driver timestamp");
            }
            const bool stale=message.audioRouted && message.routeGeneration!=midiAudioEpoch_;
            std::optional<std::int64_t> frame;
            if(!stale && captureActive())frame=recordingFrame(message.timestampNs);
            const bool missed=frame && missedClock(*frame,message.timestampNs);
            if(defer(frame==MidiRecordingClock::awaitingCallback))break;
            midiPendingShort_.reset();
            if(stale)continue;
            if(missed){
                midiTakeTimingLoss_=true;
                if(mode==MidiDrain::FinishTake)continue;
            }
            handleMidi(message.packed,message.timestampNs,message.audioRouted,message.inputOrder,!missed,frame);
        }
    }
    collectMidiSysExErrors();
}
void AppShell::primeMidiControls(AudioEngine &engine,std::size_t channel) {
    if(midiHistoryQuarantined_)return;
    auto *instrument=engine.instrument(channel);if(!instrument)return;
    const auto &kind=document_.channels[channelIndex_].kind;
    const auto owner=midiInputOwner(document_.channels[channelIndex_].id);
    if(kind=="clap" || kind=="vst3"){
        if(engine.pluginInputPrimed(channel) && engine.capturePluginInputContinuation(channel).deviceSession==midiControlInput_.generation())return; // Attach once, only within the same device cohort.
        const auto &source=document_.channels[channelIndex_];const auto deviceHistory=pluginInputDeviceHistory(midiControlInput_,owner);
        const auto invalidations=midiInputHistory_.invalidations();
        if(auto cached=midiInputHistory_.get(source,base_,midiControlInput_.generation())){
            const auto merged=mergePluginInputDeviceHistory(*cached,midiControlInput_.generation(),deviceHistory);
            engine.primePluginInputContinuation(channel,merged);status_="Plugin input history restored for this track";
        }else if(engine.primePluginInputDeviceHistory(channel,deviceHistory,midiControlInput_.generation()))midiError_="Unavailable historical plugin controls skipped; previous valid sound retained";
        if(midiInputHistory_.invalidations()!=invalidations)midiError_="Plugin input cache invalidated; source or device session changed";
        return;
    }
    for(unsigned source=0;source<16;++source)instrument->endMidiControls({0,source});
    MidiPerformance performance;
    const auto native=midiControlInput_.nativeProjection();
    for(const auto &entry:native.history()){
        const auto &m=entry.message;
        if(!entry.consumed && matchesMidiControlOwner(entry.track,owner)){const auto targets=entry.targets?entry.targets:performance.controllerTargets(m.status&15);
            for(unsigned source=0;source<16;++source)if(targets&(1u<<source)){
                const bool program=(m.status&240)==192;
                if(program?!instrument->supportsMidiProgramChange():!instrument->supportsMidiController(m.key)){midiError_=program?"Program Change retained; this instrument does not support program playback yet":"CC retained; this instrument does not support controller playback yet";continue;}
                if(program)if(auto *sf2=dynamic_cast<Sf2Instrument*>(instrument);sf2 && !sf2->hasMidiProgram({0,source},m.key)){
                    midiError_="Unavailable historical Program Change skipped; previous valid sound retained";
                    continue; // Keep raw input history, but do not poison a fresh synth.
                }
                if(!(program?instrument->programChange({0,source},m.key):instrument->controlChange({0,source},m.key,m.value)))throw std::runtime_error("Failed to restore MIDI channel state before recording");
            }
        }
        performance.dispatch(m,[](MidiAction){});
    }
}
bool AppShell::retainMidiInputHistory(MidiDrain mode){
    if(!midiInputHistoryEnabled_ || midiRouteChanging_ || channelIndex_>=document_.channels.size() || midiHistoryQuarantined_)return true;
    const auto &source=document_.channels[channelIndex_];if(source.kind!="clap" && source.kind!="vst3")return true;
    AudioEngine *engine=nullptr;std::size_t channel=0;MiniaudioBackend *device=nullptr;
    if(midiAudioEngine_ && midiAudioTrack_==source.id){engine=midiAudioEngine_;channel=midiAudioChannel_;device=engine==&engine_?device_.get():auditionDevice_.get();}
    else if((playing_ || enginePreviewing_) && engine_.pluginInputSourceMatches(channelIndex_,source)){engine=&engine_;channel=channelIndex_;device=device_.get();}
    else if(auditioning_ && auditionChannel_==source.id){engine=&auditionEngine_;device=auditionDevice_.get();}
    if(!engine || !engine->pluginInputSourceMatches(channel,source) || !engine->pluginInputParameterEpoch(channel))return true;
    midiRouteChanging_=true;struct EndCapture {bool &flag;~EndCapture(){flag=false;}}endCapture{midiRouteChanging_};
    const bool wasRunning=device && device->running();
    const auto resume=[&]{
        if(midiInput_ && midiAudioEngine_==engine)midiInput_->setAudioSink([](void *target,const MidiStampedMessage &m) noexcept {return static_cast<AudioEngine*>(target)->enqueueMidiInput(m);},engine,midiAudioEpoch_);
        if(wasRunning && device)device->start();
    };
    try{
        if(midiInput_)midiInput_->setAudioSink(nullptr,nullptr);
        drainMidiInput(mode);
        if(wasRunning && !device->stop())throw std::runtime_error("Audio stop failed; check device connection.");
        auto snapshot=engine->capturePluginInputContinuation(channel);
        // Route setup may release the outgoing, already-cached candidate again.
        // Never overwrite the staged new cohort with that old candidate.
        if(snapshot.deviceSession!=midiControlInput_.generation()){resume();return true;}
        snapshot=engine->capturePluginInputContinuation(channel,true);
        // Opening a plugin editor can prime an input receiver without making
        // any performance changes. Do not restore it as a distinct live source.
        const auto hasValue=[](const auto &values){
            return std::any_of(values.begin(),values.end(),[](const auto &value){return bool(value);});
        };
        if(!snapshot.failed && !snapshot.collapsedDevicePrefix && snapshot.origin==source.pluginState &&
           snapshot.controls.empty() && snapshot.rejectedDeviceControls.empty() &&
           (!snapshot.pedals || !snapshot.pedals->channels) &&
           !hasValue(snapshot.masterPitch) && !hasValue(snapshot.masterPressure) && !hasValue(snapshot.masterBrightness)){
            midiInputHistory_.eraseTrack(source.id);
            resume();return true;
        }
        const auto stored=midiInputHistory_.put(source,base_,std::move(snapshot));
        if(!stored.stored)throw std::runtime_error("Cannot retain plugin input history for this source");
        if(stored.evicted)midiError_="Plugin input cache limit reached; older track histories were discarded";
        resume();return true;
    }catch(const std::exception &error){midiError_=error.what();try{resume();}catch(const std::exception &e){midiError_=e.what();}status_=midiError_;return false;}
}
void AppShell::detachMidiAudio(bool drain,MidiDrain mode) {
    if(midiRouteChanging_)return;
    if(drain && !retainMidiInputHistory(mode) && channelIndex_<document_.channels.size())midiInputHistory_.eraseTrack(document_.channels[channelIndex_].id);
    midiRouteChanging_=true;
    if(midiInput_)midiInput_->setAudioSink(nullptr,nullptr);
    auto *previous=midiAudioEngine_;midiAudioEngine_=nullptr;
    try{
        if(drain && midiInput_)drainMidiInput(mode);
    }catch(...){if(previous)previous->cancelMidiInput();++midiAudioEpoch_;midiRouteChanging_=false;throw;}
    if(previous)previous->cancelMidiInput();
    ++midiAudioEpoch_;midiRouteChanging_=false;
}
void AppShell::refreshMidiAudio(){
    if(!midiInput_ || midiRouteChanging_ || pluginFailure_ || latencyProbe_ || recordingOpen_ || (midiTake_ && engine_.countInRemaining()))return;
    if(!midiAudioEngine_ && midiPerformance_.voices())return; // Finish a legacy fallback key before switching its ownership.
    const bool main=playing_ || (enginePreviewing_ && !paused_);
    if(!main && auditioning_ && auditionChannel_.empty())return; // Browser preview remains audible until a key arrives.
    std::array<double,128> keys{};
    for(unsigned key=0;key<128;++key)keys[key]=document_.tuning.keyboardMapping?mappedKeyHz(document_.tuning,int(key)).value_or(0):standardHz(key)*document_.referenceHz/440;
    auto &engine=main?engine_:auditionEngine_;const auto channel=main?channelIndex_:0;
    const auto &track=document_.channels[channelIndex_].id;
    if(midiAudioEngine_==&engine && midiAudioTrack_==track && midiAudioChannel_==channel && midiAudioKeys_==keys && midiAudioGeneration_==engine.playbackGeneration())return;
    releaseMidiNotes();
    prepareKeyboardAudition();
    auto *device=main?device_.get():auditionDevice_.get();
    if(device && !device->stop())throw std::runtime_error("Audio stop failed; check device connection.");
    try{
        primeMidiControls(engine,channel);
        const auto nativeRate=device?device->nativeSampleRate():48000;
        const auto lead=device?midiInputLeadFrames(device->period(),nativeRate,device->sampleRate()):256;
        engine.configureMidiInput(channel,keys,midiPerformance_,lead);
    }catch(...){if(device)device->start();throw;}
    midiAudioEngine_=&engine;midiAudioChannel_=channel;midiAudioTrack_=track;midiAudioKeys_=keys;midiAudioGeneration_=engine.playbackGeneration();
    midiTarget_=track;midiMain_=main;midiChannel_=channel;
    midiInput_->setAudioSink([](void *target,const MidiStampedMessage &m) noexcept {return static_cast<AudioEngine*>(target)->enqueueMidiInput(m);},&engine,midiAudioEpoch_);
    if(device)device->start();
}
void AppShell::releaseMidiNotes(bool resetControllers) {
    // Panic and release must finish even when a pending message has no
    // recordable timestamp. The release below closes the held notes.
    detachMidiAudio(true,midiTake_?MidiDrain::FinishTake:MidiDrain::Immediate);
    const auto sink=[&](MidiAction action) {
        if(midiTake_)midiTake_->capture(action,std::max(midiRecordingBeat(),midiTake_->latestBeat()));
        if (!(midiMain_ ? engine_ : auditionEngine_)
                 .previewNote(action.id, midiChannel_, 440, 0, false))
            midiOutputFailed_ = true;
    };
    std::array<unsigned,2> knownMaster{};
    if(resetControllers && midiTake_ && midiTake_->recordsIndependentExpression())
        for(unsigned source=0;source<16;++source)for(bool brightness:{false,true})
            if(midiPerformance_.masterExpression(source,brightness))knownMaster[brightness]|=1u<<source;
    if(resetControllers)midiPerformance_.panic(sink);else midiPerformance_.releaseNotes(sink);
    if(resetControllers){
        auto next=midiControlInput_.panicHistory(midiInputOwner("*"));auto staged=midiInputHistory_.copyHistories();
        const auto main=playing_ || (enginePreviewing_ && !paused_);auto &engine=main?engine_:auditionEngine_;const auto channel=main?channelIndex_:0;
        auto *device=main?device_.get():auditionDevice_.get();const bool running=device && device->running();
        if(running && !device->stop())throw std::runtime_error("Audio stop failed; check device connection.");
        try{
            const auto rate=device?device->sampleRate():48000;const auto bridge=device?device->pluginBridgeFrames():512;
            const auto invalidations=staged->invalidations();std::optional<PluginInputContinuation> selected;
            for(const auto &source:document_.channels)if(source.kind=="clap" || source.kind=="vst3"){
                if(auto cached=staged->get(source,base_,next.generation())){
                    auto path=pathFromUtf8(source.asset);if(path.is_relative())path=base_/path;
                    auto reset=appendPluginInputDeviceHistory(*cached,pluginInputDeviceHistory(next,midiInputOwner(source.id)),path,rate,source.preset,pluginWorkerExecutable(),bridge);
                    if(source.id==document_.channels[channelIndex_].id)selected=reset;
                    const auto stored=staged->put(source,base_,std::move(reset));
                    if(!stored.stored || stored.evicted)throw std::runtime_error("Cannot retain plugin input history for this source");
                }
            }
            if(staged->invalidations()!=invalidations)throw std::runtime_error("Plugin input cache invalidated; source or device session changed");
            // Stage take edits as well: a capacity/allocation failure must not
            // partially record the internally generated controller reset.
            auto controls=midiControlTake_?std::make_unique<MidiControlTake>(*midiControlTake_):nullptr;
            auto take=midiTake_?std::make_unique<MidiTakeRecorder>(*midiTake_):nullptr;
            if(take){
                const auto beat=std::max(midiRecordingBeat(),take->latestBeat());
                for(unsigned source=0;source<16;++source){
                    take->captureMasterPitch(source,0,beat);
                    for(bool brightness:{false,true})if(knownMaster[brightness]&(1u<<source))
                        take->captureMasterExpression(source,brightness?64./127:0,brightness,beat);
                }
            }
            for(std::size_t i=midiControlInput_.history().size();i<next.history().size();++i){const auto &entry=next.history()[i];
                bool accepted=!selected;
                if(selected)accepted=std::find(selected->inputOrders.begin(),selected->inputOrders.end(),entry.inputOrder)!=selected->inputOrders.end();
                if(accepted && controls)controls->capture(entry.message,std::max(midiRecordingBeat(),controls->latestBeat()),false);
            }
            if(selected && engine.pluginInputSourceMatches(channel,document_.channels[channelIndex_]))engine.primePluginInputContinuation(channel,*selected);
            else if(auto *instrument=engine.instrument(channel))for(std::size_t i=midiControlInput_.history().size();i<next.history().size();++i){const auto &m=next.history()[i].message;
                if(instrument->supportsMidiController(m.key) && !engine.previewControlChange(channel,m.status&15,m.key,m.value))midiOutputFailed_=true;
            }
            midiControlInput_=std::move(next);midiInputHistory_.swapHistories(*staged);
            if(controls)midiControlTake_=std::move(controls);
            if(take)midiTake_=std::move(take);
            if(midiTake_ && midiLoop_){
                if(midiLoopNeedsFullHistory())engine_.deferMidiLoopPublication();
                ++midiLoopRevision_;
            }
        }catch(...){if(running)device->start();throw;}
        if(running)device->start();
    }
}
void AppShell::handleMidi(std::uint32_t packed,std::uint64_t timestampNs,bool audioRouted,std::uint64_t inputOrder,
                          bool capture,std::optional<std::int64_t> resolvedFrame) {
    auto message = decodeMidi(packed);
    if (!message || latencyProbe_ || recordingOpen_ || (midiTake_ && engine_.countInRemaining()))
        return;
    const auto &channel = document_.channels[channelIndex_];
    const bool main = playing_ || (enginePreviewing_ && !paused_);
    if (midiTarget_ != channel.id || (midiPerformance_.voices() && main != midiMain_)){
        releaseMidiNotes();
        if(main){
            if(device_ && !device_->stop())throw std::runtime_error("Audio stop failed; check device connection.");
            try{primeMidiControls(engine_,channelIndex_);}catch(...){if(device_)device_->start();throw;}
            if(device_)device_->start();
        }
    }
    midiTarget_ = channel.id;
    const auto capturedBeat=capture?midiCaptureBeat(timestampNs,resolvedFrame):std::optional<double>{0.};
    if(!capturedBeat)return;
    const double recordEventBeat=*capturedBeat;
    if((message->status&240)==176 || (message->status&240)==192){
        // A new audition engine chases the history before appending this byte;
        // otherwise incremental controllers (CC96/97) would run twice.
        prepareKeyboardAudition();
        const bool consumed=midiControlInput_.consume(*message,inputOrder,midiInputOwner(channel.id));
        const auto controlOrder=midiControlInput_.history().back().inputOrder;
        const auto targets=consumed?(1u<<(message->status&15)):midiPerformance_.controllerTargets(message->status&15);
        for(unsigned source=0;source<16;++source)if(targets&(1u<<source)){
            const MidiMessage routed{(message->status&240)|source,message->key,message->value};
            if(capture && midiControlTake_)midiControlTake_->capture(routed,recordEventBeat,consumed);
            if(!consumed){
                prepareKeyboardAudition();midiMain_=keyboardMain_;midiChannel_=keyboardChannel_;
                auto &engine=midiMain_?engine_:auditionEngine_;
                const bool program=(message->status&240)==192;
                if(auto *instrument=engine.instrument(midiChannel_);instrument && (program?(engine.supportsLiveProgramInput(midiChannel_) || instrument->supportsMidiProgramChange()):(engine.journalsLiveControllerInput(midiChannel_,source,message->key) || instrument->supportsMidiController(message->key)))){
                    if(!audioRouted && !(program?engine.previewProgramChange(midiChannel_,source,message->key,0,controlOrder):engine.previewControlChange(midiChannel_,source,message->key,message->value,0,controlOrder)))midiOutputFailed_=true;
                }else midiError_=program?"Program Change retained; this instrument does not support program playback yet":"CC retained; this instrument does not support controller playback yet";
            }
        }
    }
    std::uint64_t physicalReleaseOrder=0;
    midiPerformance_.dispatch(*message, [&](MidiAction action) {
        if (action.on) {
            std::optional<double> hz;
            if (document_.tuning.keyboardMapping)
                hz = mappedKeyHz(document_.tuning, int(action.key));
            else
                hz = standardHz(action.key) * document_.referenceHz / 440;
            if (!hz)
                return;
            if (capture && midiTake_){
                midiTake_->captureMasterPitch(action.sourceChannel,midiPerformance_.masterPitchCents(action.sourceChannel),recordEventBeat);
                midiTake_->capture(action, recordEventBeat, hz,
                    midiControlTake_?midiControlTake_->nextNoteOrder():0,
                    midiControlTake_?midiControlTake_->captureId():std::string{},
                    midiPerformance_.isMpeMember(action.sourceChannel));
            }
            midiLastHz_ = *hz*std::exp2(action.pitchCents/1200);
            midiLastKey_ = action.key;
            if (!device_ && !headlessAudio_)
                throw std::runtime_error("No audio device. WAV export is available.");
            keyboardOff();
            prepareKeyboardAudition();
            midiMain_ = keyboardMain_;
            midiChannel_ = keyboardChannel_;
            if(!audioRouted){
                if(!(midiMain_?engine_:auditionEngine_).previewMpeMasterPitch(midiChannel_,action.sourceChannel,midiPerformance_.masterPitchCents(action.sourceChannel)))midiOutputFailed_=true;
                for(bool brightness:{false,true})if(auto value=midiPerformance_.masterExpression(action.sourceChannel,brightness))
                    if(!(midiMain_?engine_:auditionEngine_).previewMpeMasterExpression(midiChannel_,action.sourceChannel,*value,brightness))midiOutputFailed_=true;
            }
            if(!audioRouted)for(unsigned cc:{64u,66u})if(const auto state=midiPerformance_.pedalState(action.sourceChannel,cc==66))
                if(!(midiMain_?engine_:auditionEngine_).previewMidiPedal(midiChannel_,action.sourceChannel,cc,*state?127:0))midiOutputFailed_=true;
            if (!audioRouted && !(midiMain_ ? engine_ : auditionEngine_)
                     .previewNote(action.id, midiChannel_, midiLastHz_, action.velocity, true,action.sourceChannel,0,
                                  midiPerformance_.isMpeMember(action.sourceChannel)))
                midiOutputFailed_ = true;
        } else {
            if (capture && midiTake_)
                midiTake_->capture(action, recordEventBeat,{},
                    physicalReleaseOrder,
                    midiControlTake_?midiControlTake_->captureId():std::string{});
            else if(midiTake_){
                // Close an already recorded note at the observed cursor.
                // Do not add a timestamped physical release for a lost event.
                const auto cutoff=std::max({midiRecordingBeat(),midiTake_->latestBeat(),
                                            midiControlTake_?midiControlTake_->latestBeat():0.});
                midiTake_->capture(action,cutoff);
                if(midiLoop_){
                    engine_.deferMidiLoopPublication();
                    ++midiLoopRevision_;
                }
            }
            if (!audioRouted && !(midiMain_ ? engine_ : auditionEngine_)
                     .previewNote(action.id, midiChannel_, 440, 0, false))
                midiOutputFailed_ = true;
        }
    },[&](MidiExpression expression){
        if(expression.pitch){
            if(capture && midiTake_)midiTake_->capturePitch(expression.id,expression.pitchCents,recordEventBeat);
            const auto root=document_.tuning.keyboardMapping?mappedKeyHz(document_.tuning,int(expression.key)):std::optional<double>(standardHz(expression.key)*document_.referenceHz/440);
            if(!audioRouted && root && !(midiMain_?engine_:auditionEngine_).previewPitch(expression.id,midiChannel_,*root*std::exp2(expression.pitchCents/1200)))midiOutputFailed_=true;
            return;
        }
        if(capture && midiTake_)midiTake_->captureExpression(expression,recordEventBeat,midiTake_->recordsIndependentExpression());
        if(!audioRouted && !(midiMain_?engine_:auditionEngine_).previewExpression(expression.id,midiChannel_,expression.value,expression.brightness,0,expression.memberValue))midiOutputFailed_=true;
    },[&](MidiAction action){
        const auto source=action.sourceChannel;const bool member=(source>0 && source<=midiPerformance_.lowerZoneMembers()) || (source<15 && source>=15-midiPerformance_.upperZoneMembers());
        if(!audioRouted && member && !(midiMain_?engine_:auditionEngine_).previewMidiPhysicalRelease(action.id,midiChannel_))midiOutputFailed_=true;
        if(!capture || !midiTake_ || !midiControlTake_)return;
        physicalReleaseOrder=midiControlTake_->nextNoteOrder();
        midiTake_->capturePhysicalRelease(action,recordEventBeat,physicalReleaseOrder,midiControlTake_->captureId(),(message->status&240)==144);
    },[&](unsigned source,double cents){
        if(capture && midiTake_)midiTake_->captureMasterPitch(source,cents,recordEventBeat);
        if(!audioRouted && !(midiMain_?engine_:auditionEngine_).previewMpeMasterPitch(midiChannel_,source,cents))midiOutputFailed_=true;
    },[&](unsigned source,double value,bool brightness){
        if(capture && midiTake_ && midiTake_->recordsIndependentExpression())midiTake_->captureMasterExpression(source,value,brightness,recordEventBeat);
        if(!audioRouted && !(midiMain_?engine_:auditionEngine_).previewMpeMasterExpression(midiChannel_,source,value,brightness))midiOutputFailed_=true;
    },[&](unsigned source,unsigned controller,unsigned value){
        if(audioRouted)return;
        midiMain_=keyboardMain_;midiChannel_=keyboardChannel_;
        if(!(midiMain_?engine_:auditionEngine_).previewMidiPedal(midiChannel_,source,controller,value))midiOutputFailed_=true;
    });
    if(midiControlInput_.hasUnsupportedMpeRaw())midiError_="MPE raw MIDI routing is partial; original input history is retained, member voice lifetimes are not isolated";
    if(capture && midiTake_ && midiLoop_){
        if(midiLoopNeedsFullHistory())engine_.deferMidiLoopPublication();
        ++midiLoopRevision_;
    }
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
        drainMidiInput(MidiDrain::Poll);
        const auto inputSound=midiAudioEngine_?midiAudioEngine_->liveProgramInputStatus():std::nullopt;
        if(inputSound && inputSound->failed)
            midiError_=inputSound->reason.empty()?"Input sound failed. Keep the take and repair MIDI events.":inputSound->reason;
        if(engine_.takeMidiInputFailure() || auditionEngine_.takeMidiInputFailure())
            throw std::runtime_error(inputSound && inputSound->failed && !inputSound->reason.empty()?inputSound->reason:"MIDI audition queue overflow");
        if (midiInput_->takeFailure())
            throw std::runtime_error("MIDI input overflow or driver error");
        updateMidiLoopPlayback();
        refreshMidiAudio();
        if (midiOutputFailed_)
            throw std::runtime_error("MIDI audition queue overflow");
    } catch (const std::exception &e) {
        // Preserve accepted driver copies before destroying a faulted port. A
        // timestamp/history error may still reject later bytes, but must not
        // discard the take that was already captured.
        const auto failedInput=midiAudioEngine_?midiAudioEngine_->liveProgramInputStatus():std::nullopt;
        const bool repairTake=failedInput && failedInput->failed && bool(midiTake_);
        if(midiInput_)midiInput_->stopReceiving();
        try{detachMidiAudio(true,MidiDrain::FinishTake);}catch(...){}
        // An invalid short message or take timestamp can interrupt the
        // ordered drain. Keep any remaining complete SysEx in the raw inbox.
        if(midiInput_)try{
            while(const auto message=midiInput_->popSysEx())appendMidiSysExToInbox(*message);
            collectMidiSysExErrors();
        }catch(const std::exception &error){midiSysExError_=error.what();}
        midiInput_.reset();
        midiPendingPort_=nullptr;midiPendingShort_.reset();midiPendingSysEx_.reset();
        midiClockWaitUntil_={};
        midiConnectedName_.clear();
        midiConnectedInterface_.clear();
        midiLastHz_=0;
        try{stop();}catch(...){
            if(device_ && !device_->stop())device_.reset();
            playing_=false;inputRunning_=false; // Preserve the staged take for explicit Keep/Discard.
        }
        midiOutputFailed_ = false;
        midiError_ = e.what();
        status_ = midiError_;
        if(failedInput && failedInput->failed){
            midiHistoryQuarantined_=true;midiPerformance_.resetInput([](MidiAction){});preparedDocument_.reset();
            if(repairTake && !midiTake_){
                midiEventError_=failedInput->reason.empty()?e.what():failedInput->reason;
                pluginFailure_=true;nativeMidiFailure_=true;midiEventsOpen_=true;midiError_.clear();
                status_="MIDI take kept. Repair the events and retry playback.";
            }
        }
    }
}
void AppShell::openMidiPanel() {
    midiPanelOpen_=true;
    refreshMidiDevices();
}
void AppShell::refreshMidiDevices() {
#ifdef _WIN32
    // The result belongs to the pair selected when measuring started.
    if(midiLoopbackFuture_.valid())return;
    updateMidiDeviceLists(MidiInputPort::devices(),midiLoopbackOutputs());
#else
    updateMidiDeviceLists(MidiInputPort::devices());
#endif
}
void AppShell::updateMidiDeviceLists(std::vector<MidiDevice> inputs
#ifdef _WIN32
                                    ,std::vector<MidiDevice> outputs
#endif
) {
    const bool firstEnumeration=!std::exchange(midiDevicesEnumerated_,true);
    midiDeviceIndex_=refreshedMidiSelection(midiDevices_,midiDeviceIndex_,inputs,firstEnumeration);
#ifdef _WIN32
    midiLoopbackInputIndex_=refreshedMidiSelection(midiDevices_,midiLoopbackInputIndex_,inputs,false);
    midiLoopbackOutputIndex_=refreshedMidiSelection(midiLoopbackOutputs_,midiLoopbackOutputIndex_,
                                                  outputs,firstEnumeration);
    if(midiLoopbackInputIndex_<0 || midiLoopbackOutputIndex_<0 ||
       inputs[std::size_t(midiLoopbackInputIndex_)].deviceInterface.empty() ||
       outputs[std::size_t(midiLoopbackOutputIndex_)].deviceInterface.empty())
        midiLoopbackTiming_.reset();
    midiLoopbackOutputs_=std::move(outputs);
#endif
    midiDevices_=std::move(inputs);
}
void AppShell::replaceMidiInput(std::unique_ptr<MidiInputPort> input,std::string name,std::string deviceInterface){
    if(midiTake_)throw std::runtime_error("Finish the MIDI take before changing input devices");
    keyboardOff();
    if(!retainMidiInputHistory())throw std::runtime_error("Cannot retain plugin input history for this source");
    releaseMidiNotes();
    // Build the next cohort and all inherited histories before committing the
    // port. Old receipt IDs never enter the new device's observation ledger.
    auto nextControls=midiControlInput_;nextControls.reset();
    std::unique_ptr<PluginInputSessionCache> nextCache;
    try{nextCache=midiHistoryQuarantined_?std::make_unique<PluginInputSessionCache>():midiInputHistory_.rebound(midiControlInput_.generation(),nextControls.generation());}
    catch(...){try{refreshMidiAudio();}catch(...){}throw;}
    auto previousInput=std::move(midiInput_);auto previousControls=std::move(midiControlInput_);auto previousPerformance=midiPerformance_;
    auto previousName=std::move(midiConnectedName_);auto *previousPendingPort=midiPendingPort_;
    auto previousInterface=std::move(midiConnectedInterface_);
    auto previousShort=std::move(midiPendingShort_);auto previousSysEx=std::move(midiPendingSysEx_);
    const auto previousClockWait=std::exchange(midiClockWaitUntil_,{});
    const bool previousQuarantine=midiHistoryQuarantined_;
    midiInput_=std::move(input);midiControlInput_=std::move(nextControls);midiPerformance_.resetInput([](MidiAction){});
    midiConnectedName_=std::move(name);midiHistoryQuarantined_=false;midiPendingPort_=nullptr;midiPendingShort_.reset();midiPendingSysEx_.reset();
    midiConnectedInterface_=std::move(deviceInterface);
    midiInputHistory_.swapHistories(*nextCache);
    const auto attach=[&]{
        if(midiInput_){refreshMidiAudio();return;}
        // A disconnected virtual keyboard still needs the inherited controls.
        const bool main=playing_ || (enginePreviewing_ && !paused_);auto &target=main?engine_:auditionEngine_;const auto channel=main?channelIndex_:0;
        if(!target.pluginInputSourceMatches(channel,document_.channels[channelIndex_]))return;
        auto *device=main?device_.get():auditionDevice_.get();const bool running=device && device->running();
        if(running && !device->stop())throw std::runtime_error("Audio stop failed; check device connection.");
        try{primeMidiControls(target,channel);}catch(...){if(running)device->start();throw;}
        if(running)device->start();
    };
    try{attach();midiError_.clear();midiOutputFailed_=false;}
    catch(...){
        const auto failure=std::current_exception();detachMidiAudio(false);
        midiInputHistory_.swapHistories(*nextCache);midiInput_=std::move(previousInput);midiControlInput_=std::move(previousControls);midiPerformance_=previousPerformance;
        midiConnectedName_=std::move(previousName);midiHistoryQuarantined_=previousQuarantine;midiPendingPort_=previousPendingPort;midiPendingShort_=std::move(previousShort);midiPendingSysEx_=std::move(previousSysEx);
        midiConnectedInterface_=std::move(previousInterface);
        midiClockWaitUntil_=previousClockWait;
        try{attach();}catch(const std::exception &e){midiError_=e.what();status_=midiError_;}
        std::rethrow_exception(failure);
    }
    midiLastHz_=0;
    if(previousInput){
        // Close only after commit so a failed attach can restore a working port.
        // This is the raw inbox, outside any take or new device control history.
        previousInput->stopReceiving();
        try{
            while(const auto message=previousInput->popSysEx())appendMidiSysExToInbox(*message);
            collectMidiSysExErrors(previousInput.get());
        }catch(const std::exception &e){midiSysExError_=e.what();}
    }
}
void AppShell::midiPanel() {
    bool measuring=false;
#ifdef _WIN32
    if(midiLoopbackFuture_.valid() && midiLoopbackFuture_.wait_for(std::chrono::seconds(0))==std::future_status::ready){
        try{midiLoopbackTiming_=midiLoopbackFuture_.get();}
        catch(const std::exception &e){midiError_=e.what();}
    }
    measuring=midiLoopbackFuture_.valid();
#endif
    auto f = dialog("midi", L("MIDI input"), midiPanelOpen_, 480);
    if (f) {
        const auto &t = g().theme();
        if (midiDevices_.empty())
            f->warning(L("No MIDI input devices found"));
        const auto names=midiPortLabels(midiDevices_);
        f->pushDisabled(measuring);
        if(!names.empty())f->combo(L("Input device"),midiDeviceIndex_,names);
        if(f->button(L("Refresh devices")))refreshMidiDevices();
        f->popDisabled();
        f->pushDisabled(measuring || midiDeviceIndex_ < 0 || midiDeviceIndex_ >= int(midiDevices_.size()));
        if (f->button(L("Connect MIDI"), gui::ButtonStyle::Accent)) {
            try {
                const auto &device=midiDevices_[std::size_t(midiDeviceIndex_)];
#ifdef _WIN32
                auto input = std::make_unique<MidiInputPort>(device);
#else
                auto input = std::make_unique<MidiInputPort>(device.id);
#endif
                replaceMidiInput(std::move(input),device.name,device.deviceInterface);
            } catch (const std::exception &e) {
                midiError_ = e.what();
            }
        }
        f->popDisabled();
        f->sameLine();
        if (f->button(L("Disconnect MIDI"))) {
            try{replaceMidiInput(nullptr);}catch(const std::exception &e){midiError_=e.what();status_=midiError_;}
        }
        f->sameLine();
        if (f->button(L("MIDI Panic"))) {
            try{releaseMidiNotes(true);}catch(const std::exception &e){midiError_=e.what();status_=midiError_;}
        }
        f->separator();
        if (!midiConnectedName_.empty())
            f->valueRow(L("Connected"), midiConnectedName_);
        if(midiHistoryQuarantined_)f->dim(L("Input disconnected for repair. Reconnect to start a new input session."));
#ifdef _WIN32
        if(!names.empty()){
            auto inputs=names;
            inputs.insert(inputs.begin(),L("Select a return input"));
            auto selected=midiLoopbackInputIndex_+1;
            f->pushDisabled(measuring);
            if(f->combo(L("MIDI loopback input"),selected,inputs)){
                midiLoopbackInputIndex_=selected-1;
                midiLoopbackTiming_.reset();
            }
            f->popDisabled();
        }
        if(!midiLoopbackOutputs_.empty()){
            const auto outputs=midiPortLabels(midiLoopbackOutputs_);
            f->pushDisabled(measuring);
            if(f->combo(L("MIDI loopback output"),midiLoopbackOutputIndex_,outputs))midiLoopbackTiming_.reset();
            f->popDisabled();
            f->wrapped(L("Connect DIN MIDI OUT to DIN MIDI IN and select both loopback ports. If your keyboard only has MIDI OUT, use another MIDI interface for the return."));
            if(midiLoopbackInputIndex_>=0 && midiLoopbackInputIndex_<int(midiDevices_.size()) &&
               midiLoopbackInputConflicts(midiDevices_[std::size_t(midiLoopbackInputIndex_)]))
                f->warning(L("Select a separate loopback input from the connected playing port."));
            f->pushDisabled(!canMeasureMidiLoopback());
            if(f->button(L("Measure MIDI round trip"))){
                midiLoopbackTiming_.reset();midiError_.clear();
                const auto &input=midiDevices_[std::size_t(midiLoopbackInputIndex_)];
                const auto &output=midiLoopbackOutputs_[std::size_t(midiLoopbackOutputIndex_)];
                try{midiLoopbackFuture_=std::async(std::launch::async,measureMidiLoopback,input,output);}
                catch(const std::exception &e){midiError_=e.what();}
            }
            f->popDisabled();
            if (midiLoopbackFuture_.valid()) {
                f->dim(L("Measuring MIDI round trip..."));
                g().requestRedraw(.05);
            }
            if(midiLoopbackTiming_){
                char text[64];
                std::snprintf(text,sizeof(text),"%.2f ms",midiLoopbackTiming_->medianMs);
                f->valueRow(L("MIDI round-trip median"),text);
                std::snprintf(text,sizeof(text),"%.2f ms",midiLoopbackTiming_->spreadMs);
                f->valueRow(L("MIDI round-trip spread"),text);
                f->wrapped(L("This measurement includes MIDI output and cable delay. Enter the input delay separately."));
            }
        }
#endif
        const auto [profileDevice,profileInterface]=midiOffsetProfile();
        const bool ambiguous=!profileDevice.empty() && midiRecordingProfileKey(profileDevice,profileInterface).empty();
        if(!profileDevice.empty()){
            auto label=profileDevice;
#ifdef _WIN32
            if(midiLoopbackInputIndex_>=0 && midiLoopbackInputIndex_<int(names.size()))
                label=names[std::size_t(midiLoopbackInputIndex_)];
#endif
            f->valueRow(L("MIDI offset profile"),label);
        }
        if(ambiguous)f->warning(L("These MIDI input ports have the same identity. Recording offset is disabled for them."));
        auto advance=midiRecordingAdvance(profileDevice,profileInterface);
        f->pushDisabled(measuring || bool(midiTake_) || profileDevice.empty() || ambiguous);
        if(f->integer(L("MIDI recording advance (ms)"),advance,-midiRecordingAdvanceLimitMs_,midiRecordingAdvanceLimitMs_)){
            try{saveMidiRecordingAdvance(std::string(profileDevice),advance,profileInterface);}catch(const std::exception &e){midiError_=e.what();}
        }
        f->popDisabled();
        f->wrapped(L("Enter the measured MIDI delay. Positive values place recorded events earlier; negative values place them later. Audition timing stays the same."));
        f->valueRow(L("Target track"), document_.channels[channelIndex_].name);
        f->valueRow(L("Held MIDI keys"), std::to_string(midiPerformance_.voices()));
        f->valueRow(L("Input note capacity"),std::to_string(MidiPerformance::voiceCapacity()));
        f->valueRow(L("Rejected input notes"),std::to_string(midiPerformance_.rejectedNoteOns()));
        if(midiPerformance_.rejectedNoteOns())
            f->wrapped(L("Input note capacity exceeded. Rejected notes were not played or recorded; release the pedal or use Panic. Reconnect to clear this counter."),t.red);
        f->valueRow(L("Received SysEx messages"),std::to_string(midiSysExInbox_.messages().size())+" / 64");
        f->pushDisabled(midiSysExInbox_.messages().empty());
        if(f->button(L("Save received SysEx"))){
            auto snapshot=std::make_shared<MidiSysExInbox>(midiSysExInbox_);
            requestFile(FileDialogKind::SysExSave,[this,snapshot](const auto &path){
                try{snapshot->save(path);status_="Received SysEx saved; raw bytes only, without timing";}
                catch(const std::exception &e){midiSysExError_=e.what();}
            });
        }
        f->popDisabled();
        f->sameLine();
        f->pushDisabled(midiSysExInbox_.messages().empty() && midiSysExError_.empty() && !midiSysExInputErrors_);
        if(f->button(L("Clear received SysEx"))){
            midiSysExInbox_.clear();midiSysExError_.clear();midiSysExInputErrors_=0;
        }
        f->popDisabled();
        if(!midiSysExError_.empty())f->text(L(midiSysExError_.c_str()),t.red);
        constexpr std::pair<unsigned,const char *> inputDiagnostics[]={
            {SysExMalformed,"Incomplete or malformed SysEx rejected."},
            {SysExTooLarge,"SysEx message exceeded 16384 bytes and was rejected."},
            {SysExOverflow,"SysEx input queue filled. Incoming messages were lost."},
            {SysExDriverError,"MIDI driver interrupted SysEx reception."},
            {SysExConcurrentProducer,"Concurrent MIDI callbacks interrupted SysEx reception."},
            {SysExInvalidTimestamp,"Invalid SysEx timestamp. Complete packets may still be saved as raw SysEx."}
        };
        for(const auto &[flag,message]:inputDiagnostics)
            if(midiSysExInputErrors_&flag)f->wrapped(L(message),t.red);
        f->dim(L("Session inbox is separate from the MIDI take; save .syx before closing."));
        f->valueRow(L("MPE lower zone members"), std::to_string(midiPerformance_.lowerZoneMembers()));
        f->valueRow(L("MPE upper zone members"), std::to_string(midiPerformance_.upperZoneMembers()));
        if (midiInput_) {
            if (midiLastHz_ > 0) {
                char text[64];
                std::snprintf(text, sizeof(text), "%u / %.6f Hz", midiLastKey_, midiLastHz_);
                f->valueRow(L("Last MIDI note"), text);
            } else {
                f->valueRow(L("Last MIDI note"), L("Waiting for a note"));
            }
        }
        if(midiAudioEngine_){
            const auto timing=midiAudioEngine_->midiInputTiming();
            f->separator();
            f->valueRow(L("MIDI received"),std::to_string(timing.received));
            f->valueRow(L("MIDI dispatched"),std::to_string(timing.dispatched));
            f->valueRow(L("Rejected audition notes"),std::to_string(timing.rejectedNotes));
            if(timing.rejectedNotes)f->wrapped(L("Instrument rejected audition notes. Check its pitch range, voice capacity or preparation deadline. Recording keeps the input notes."),t.red);
            f->valueRow(L("Late MIDI events"),std::to_string(timing.late));
            char text[64];std::snprintf(text,sizeof(text),"%.3f ms",double(timing.maxLatenessNs)/1e6);
            f->valueRow(L("Max MIDI lateness"),text);
            f->dim(L("Current input route only. Late events play immediately. Recording uses the driver timestamp and the saved recording offset."));
            if(auto tempo=midiAudioEngine_->tempoAuditionStatus(midiAudioChannel_)){
                std::snprintf(text,sizeof(text),"%.3f ms",double(tempo->delayFrames)*1000/tempo->sampleRate);
                f->valueRow(L("Tempo audition delay"),text);
                if(tempo->waiting)f->dim(L("Preparing Tempo audition; recording keeps the original input time."));
                if(tempo->failed)f->wrapped(L("Tempo audition preparation or playback failed. Stop or reconnect input to retry; the recorded take is retained."),t.red);
            }
            if(auto programs=midiAudioEngine_->liveProgramInputStatus()){
                f->valueRow(L("Preparing input sounds"),std::to_string(programs->preparing));
                std::snprintf(text,sizeof(text),"%.3f ms",double(programs->delayFrames)*1000/(device_?device_->sampleRate():48000));
                f->valueRow(L("Program audition delay"),text);
                if(programs->failed)f->wrapped(L(programs->reason.empty()?"Live Program input failed; reconnect input to recover":programs->reason.c_str()),t.red);
                else if(!programs->reason.empty())f->dim(L(programs->reason.c_str()));
            }
        }
        f->pushDisabled(bool(midiTake_));
        f->checkbox(L("Include SysEx in MIDI take"),midiRecordSysEx_);
        f->popDisabled();
        if(midiRecordSysEx_)f->dim(L("SysEx needs a compatible plugin; MIDI export preserves source channels on isolated ports."));
        f->combo(L("Count-in"), midiCountInBars_, {L("No count-in"), L("One bar"), L("Two bars")});
        f->pushDisabled(!midiInput_ && !headlessAudio_);
        if (f->button(L("Record MIDI take"), gui::ButtonStyle::Danger)) {
            try {
                startMidiRecording();
                midiPanelOpen_ = false;
            } catch (const std::exception &e) {
                midiError_ = e.what();
            }
        }
        f->popDisabled();
        f->dim(L("Timestamped MIDI recording, loop overdub, pitch and expression."));
        f->dim(L("KBM mapping or chromatic project tuning; up to 32 held MIDI notes"));
        if (!midiError_.empty())
            f->text(L(midiError_.c_str()), t.red);
    }
    endDialog("midi", f);
}
} // namespace cw
