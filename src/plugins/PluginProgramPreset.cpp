// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "plugins/PluginProgramPreset.h"
#include "core/PluginFormat.h"
#include "plugins/PluginHost.h"
#include "plugins/RemoteInstrument.h"
#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cctype>
#include <stdexcept>
#include <thread>
#include <chrono>
namespace cw { namespace {
void checkCancelled(std::stop_token stop){if(stop.stop_requested())throw PluginPresetPreparationCancelled{};}
bool validateRequest(const std::filesystem::path &path,double rate,int index,std::span<const PluginPresetControl> history,std::stop_token stop,bool preserveControls){
    checkCancelled(stop);
    if(history.size()>4096 || !std::isfinite(rate) || rate<=0 || rate>768000 || index<0)throw std::runtime_error("Invalid plugin program request");
    std::size_t bytes=0;
    for(const auto &event:history){
        if(!std::visit([](const auto &message){return message.valid();},event))throw std::runtime_error("Invalid plugin program history message");
        if(const auto *sysex=std::get_if<PluginPresetSysEx>(&event)){if(sysex->bytes.size()>maxProjectSysExBytes-bytes)throw std::runtime_error("Plugin preset SysEx history exceeds byte capacity");bytes+=sysex->bytes.size();}
    }
    auto extension=path.extension().string();std::transform(extension.begin(),extension.end(),extension.begin(),[](unsigned char c){return char(std::tolower(c));});
    // Only replay raw CCs into a retained VST2 instance. This does not
    // authorize native preset reloads, Program Change or SysEx histories.
    if(preserveControls && pluginFileKind(path)=="vst2" && std::ranges::all_of(history,[](const auto &e){
        return std::holds_alternative<MidiCCMessage>(e);
    }))return false;
    if(extension!=".clap" && extension!=".vst3")throw std::runtime_error("Unsupported plugin program format");
    return extension==".vst3";
}
void deliverPresetEvent(IInstrument &receiver,const PluginPresetControl &event,std::stop_token stop){
    checkCancelled(stop);
    if(const auto *program=std::get_if<MidiProgramMessage>(&event)){
        if(!receiver.midiProgramCapabilities().supports(program->channel,program->program))throw std::runtime_error("Plugin program unavailable on this MIDI channel");
        if(!receiver.sendMidiProgramBatch({program,1}))throw std::runtime_error("Plugin rejected program selection");
    }else if(const auto *sysex=std::get_if<PluginPresetSysEx>(&event)){
        const MidiSysExView view{sysex->bytes};if(!receiver.midiSysExTransportSupported() || !receiver.sendMidiSysExBatch({&view,1}))throw std::runtime_error("Plugin rejected preset SysEx history");
    }else if(const auto *parameter=std::get_if<PluginPresetParameter>(&event)){
        if(!receiver.supportsParameterAutomation(parameter->id) || !receiver.setAutomationParameter(parameter->id,parameter->value))throw std::runtime_error("Plugin rejected preset parameter history");
    }else{
        const auto &cc=std::get<MidiCCMessage>(event);if(!receiver.midiCCCapabilities().supports(cc.channel,cc.controller) || !receiver.sendMidiCCBatch({&cc,1}))throw std::runtime_error("Plugin rejected preset controller history");
    }
    std::array<float,2> discarded{};receiver.render(discarded.data(),1);
    if(receiver.takeProcessingError())throw std::runtime_error(receiver.processingErrorReason());checkCancelled(stop);
}
std::size_t presetComponentStateSize(const std::vector<std::uint8_t> &native,bool vst){
    if(native.empty())throw std::runtime_error("Plugin has no restorable native program state");
    if(vst){
        // Processor state is authoritative; setComponentState rebuilds the
        // controller instead of replaying a possibly stale editor block.
        if(native.size()<4)throw std::runtime_error("Invalid VST3 program state");
        std::uint32_t bytes=0;for(unsigned i=0;i<4;++i)bytes|=std::uint32_t(native[i])<<(8*i);
        if(!bytes || bytes>native.size()-4)throw std::runtime_error("Invalid VST3 program component state");return 4+std::size_t(bytes);
    }
    return native.size();
}
std::vector<std::uint8_t> presetNativeState(IInstrument &receiver,bool vst){
    auto native=receiver.saveState();native.resize(presetComponentStateSize(native,vst));return native;
}
PreparedPluginProgram describePreset(IInstrument &receiver,const std::vector<PluginOutputBus> &initialOutputs,std::optional<bool> requiredNativeFormat={}){
    const auto native=receiver.saveState();
    if(requiredNativeFormat)(void)presetComponentStateSize(native,*requiredNativeFormat);
    PreparedPluginProgram result;result.state=capturePluginActualState(receiver,native);result.outputs=receiver.outputBusInfo();result.inputs=receiver.inputBusInfo();result.latency=receiver.latencyFrames();result.programs=receiver.midiProgramCapabilities();result.initialOutputs=initialOutputs;return result;
}
}
struct PluginPresetPreparationJob::Impl {
    // Idle can be rearmed after joining a trial receiver. Exit is permanent,
    // including when the external stop callback races a replacement launch.
    enum class Stage {Idle,Run,Checkpoint,Exit};
    const std::thread::id owner=std::this_thread::get_id();
    std::filesystem::path path,worker;std::string origin;double rate=48000;int index=0;std::uint32_t bridge=512;bool vst=false,replayCanonical=false;
    bool settledDirectVstLatency=false;
    std::vector<PluginPresetControl> history;std::unique_ptr<IInstrument> receiver;
    std::vector<PluginOutputBus> initialOutputs;
    std::chrono::steady_clock::time_point programNotBefore{};
    UnavailablePolicy unavailable=UnavailablePolicy::Fail;std::vector<std::uint8_t> accepted;
    ReceiverMode receiverMode=ReceiverMode::ReloadPreset;
    bool preparationOffline=true;
    std::optional<unsigned> projectMidiSource;bool allDialects=false;
    std::stop_source stop;std::atomic<Stage> stage{Stage::Idle};std::atomic<bool> done{true};
    std::atomic<std::size_t> progress{0};std::thread processing;std::exception_ptr failure;
    struct Relay {Impl *self;void operator()()const noexcept{self->requestCancel();}};
    std::optional<std::stop_callback<Relay>> relay;
    Phase phase=Phase::Running;std::uint64_t generation=0;unsigned refreshes=0;bool stale=false,pumping=false;
    std::string error;std::optional<PreparedPluginProgram> result;
    void control()const{if(std::this_thread::get_id()!=owner)throw std::logic_error("Plugin preset preparation requires its control owner");}
    void requestCancel()noexcept{stop.request_stop();stage.store(Stage::Exit,std::memory_order_release);stage.notify_all();}
    std::unique_ptr<IInstrument> create(const std::string &state,bool offline,PluginWorkerAudioClient::Standby *standby=nullptr){
        checkCancelled(stop.get_token());auto source=worker.empty()?makePlaybackPlugin(path,rate,index,state,bridge):makeRemotePlugin(worker,path,rate,index,state,bridge,standby);
        if(const auto mpe=pluginMpeOutputState(origin);mpe && !source->configureMpeOutput(*mpe))throw std::runtime_error("Preset receiver rejected MPE output configuration");
        if(offline)source->setOfflineRender(true);
        if(projectMidiSource && !source->configureProjectMidiSource(*projectMidiSource,allDialects))throw std::runtime_error("Plugin rejected project MIDI source binding");
        const auto hint=source->midiProgramCapabilities().restoreSettleMs;
        if(hint>5000)throw std::runtime_error("Invalid plugin Program settling hint");
        programNotBefore=std::chrono::steady_clock::now()+std::chrono::milliseconds(hint);
        checkCancelled(stop.get_token());return source;
    }
    void reloadNative(const std::vector<std::uint8_t> &native,bool offline){
        auto snapshot=encodePluginState(native);
        if(const auto layout=receiver->audioConfiguration())
            snapshot=pluginStateWithAudioConfiguration(snapshot,*layout);
        receiver.reset();
        receiver=create(snapshot,offline);
    }
    unsigned settlingMs(std::size_t next)const{
        if(next>=history.size())return 0;
        const auto *program=std::get_if<MidiProgramMessage>(&history[next]);
        if(!program || !receiver->midiProgramCapabilities().supports(program->channel,program->program))return 0;
        const auto now=std::chrono::steady_clock::now();
        if(now>=programNotBefore)return 0;
        return unsigned(std::chrono::ceil<std::chrono::milliseconds>(programNotBefore-now).count());
    }
    bool refreshPreservedMetadata(){
        const bool wasAutomatic=!receiver->midiNoteChannelMask() && receiver->supportsLivePitch();
        if(!receiver->refreshStoppedMetadata())return false;
        if(!worker.empty())(void)receiver->parameters();
        if(receiver->takeRestartRequest() || receiver->takeTailChange())return false;
        const bool automatic=!receiver->midiNoteChannelMask() && receiver->supportsLivePitch();
        if(!vst && projectMidiSource && !allDialects && wasAutomatic!=automatic)replayCanonical=true;
        ++refreshes;return true;
    }
    void checkpoint() noexcept {
        // Cancellation can arrive while a command is in flight. Never
        // overwrite its Exit notification and then park on Checkpoint.
        auto running=Stage::Run;
        stage.compare_exchange_strong(running,Stage::Checkpoint,std::memory_order_acq_rel);
    }
    void run()noexcept{
        try{
            for(;;){
                const auto command=stage.load(std::memory_order_acquire);
                if(command==Stage::Idle || command==Stage::Exit || stop.stop_requested())break;
                if(command!=Stage::Run){stage.wait(command,std::memory_order_acquire);continue;}
                const auto n=progress.load(std::memory_order_relaxed);
                bool available=true;
                if(unavailable==UnavailablePolicy::Skip){
                    if(const auto *program=std::get_if<MidiProgramMessage>(&history[n]))available=receiver->midiProgramCapabilities().supports(program->channel,program->program);
                    else if(const auto *cc=std::get_if<MidiCCMessage>(&history[n]))available=receiver->midiCCCapabilities().supports(cc->channel,cc->controller);
                    else if(const auto *parameter=std::get_if<PluginPresetParameter>(&history[n]))available=receiver->supportsParameterAutomation(parameter->id);
                }
                if(!available){progress.store(n+1,std::memory_order_release);checkpoint();continue;}
                if(settlingMs(n)){checkpoint();continue;}
                receiver->setPlaybackPreparation(true,stop.get_token());deliverPresetEvent(*receiver,history[n],stop.get_token());
                receiver->stopProcessing();receiver->setPlaybackPreparation(false);
                accepted[n]=1;
                progress.store(n+1,std::memory_order_release);checkpoint();
            }
        }catch(...){failure=std::current_exception();try{receiver->stopProcessing();receiver->setPlaybackPreparation(false);}catch(...){}}
        done.store(true,std::memory_order_release);
    }
    void joinCheckpoint(){
        if(!processing.joinable())return;
        auto parked=Stage::Checkpoint;
        stage.compare_exchange_strong(parked,Stage::Idle,std::memory_order_acq_rel);
        stage.notify_one();
        processing.join();
    }
    void startProcessing(){
        auto idle=Stage::Idle;
        if(!stage.compare_exchange_strong(idle,history.empty()?Stage::Checkpoint:Stage::Run,std::memory_order_acq_rel))
            throw PluginPresetPreparationCancelled{};
        done.store(false,std::memory_order_release);
        try { processing=std::thread([this]{run();}); }
        catch(...) { done.store(true,std::memory_order_release);throw; }
    }
    void restartCanonical(){
        // This trial receiver has never been admitted to audio. Rebuild once
        // from the immutable origin and replay the exact journal in a stable
        // private namespace; never repeat increment commands on the same DSP.
        joinCheckpoint();checkCancelled(stop.get_token());receiver.reset();allDialects=true;replayCanonical=false;
        result.reset();phase=Phase::Running;failure={};std::fill(accepted.begin(),accepted.end(),0);progress.store(0);
        // Keep the joined worker marked done until its replacement exists.
        // Otherwise a failed reload leaves pump() waiting for a nonexistent thread.
        receiver=create(origin,preparationOffline);
        startProcessing();
    }
    void terminal(){
        if(processing.joinable())processing.join();
        if(stale){phase=Phase::Cancelled;error="Stale plugin preset preparation request";}
        else if(!error.empty())phase=Phase::Failed;
        else if(stop.stop_requested())phase=Phase::Cancelled;
        else if(failure){try{std::rethrow_exception(failure);}catch(const PluginPresetPreparationCancelled &){phase=Phase::Cancelled;}catch(const std::exception &e){phase=Phase::Failed;error=e.what();}catch(...){phase=Phase::Failed;error="Plugin preset preparation failed";}}
        else phase=Phase::Cancelled;
    }
};
PluginPresetPreparationJob::PluginPresetPreparationJob(const std::filesystem::path &path,double rate,int index,const std::string &origin,std::span<const PluginPresetControl> history,std::uint64_t generation,const std::filesystem::path &worker,std::uint32_t bridge,std::stop_token external,UnavailablePolicy unavailable,ReceiverMode receiverMode,bool preparationOffline,std::optional<unsigned> projectMidiSource,bool allDialects,PluginWorkerAudioClient::Standby *standby):impl_(std::make_unique<Impl>()){
    auto &s=*impl_;s.relay.emplace(external,Impl::Relay{&s});const auto stop=s.stop.get_token();s.vst=validateRequest(path,rate,index,history,stop,receiverMode==ReceiverMode::PreserveControls);
    if(projectMidiSource && *projectMidiSource>15)throw std::invalid_argument("Invalid project MIDI source");
    s.projectMidiSource=projectMidiSource;s.allDialects=allDialects;s.origin=origin;s.path=path;s.rate=rate;s.index=index;s.worker=worker;s.bridge=bridge;s.generation=generation;s.history.assign(history.begin(),history.end());s.unavailable=unavailable;s.receiverMode=receiverMode;s.preparationOffline=preparationOffline;s.accepted.resize(history.size());s.receiver=s.create(origin,preparationOffline,standby);
    s.initialOutputs=s.receiver->outputBusInfo();
    s.startProcessing();
}
PluginPresetPreparationJob::~PluginPresetPreparationJob(){
    if(std::this_thread::get_id()!=impl_->owner)std::terminate();impl_->requestCancel();if(impl_->processing.joinable())impl_->processing.join();
}
void PluginPresetPreparationJob::cancel()noexcept{impl_->requestCancel();}
PluginPresetPreparationJob::Status PluginPresetPreparationJob::status()const{
    const auto &s=*impl_;s.control();
    // Only inspect plugin capabilities while the processing thread is parked.
    const bool parked=s.phase==Phase::Running && s.receiver &&
        s.stage.load(std::memory_order_acquire)==Impl::Stage::Checkpoint;
    const auto completed=s.progress.load(std::memory_order_acquire);
    return {s.phase,completed,s.history.size(),s.generation,s.refreshes,s.error,parked?s.settlingMs(completed):0};
}
std::vector<std::uint8_t> PluginPresetPreparationJob::acceptedHistory()const{
    const auto &s=*impl_;s.control();if(s.phase!=Phase::Ready && s.phase!=Phase::Consumed)throw std::logic_error("Preset history result is not ready");return s.accepted;
}
void PluginPresetPreparationJob::pump(){
    auto &s=*impl_;s.control();
    if(s.pumping)return;s.pumping=true;struct FinishPump {bool &flag;~FinishPump(){flag=false;}} finishPump{s.pumping};
    if(s.phase==Phase::Consumed || s.phase==Phase::Failed || s.phase==Phase::Cancelled)return;
    if(s.phase==Phase::Ready){
        try{
            checkCancelled(s.stop.get_token());
            s.receiver->mainThreadTick();if(!s.worker.empty())(void)s.receiver->parameters();
            const bool restart=s.receiver->takeRestartRequest(),tail=s.receiver->takeTailChange();
            if(restart || tail){
                if(s.receiverMode==ReceiverMode::ReloadPreset || !s.refreshPreservedMetadata())throw std::runtime_error("Prepared plugin metadata changed before ownership transfer");
                if(s.replayCanonical){s.restartCanonical();return;}
                s.result=describePreset(*s.receiver,s.initialOutputs);
            }
            checkCancelled(s.stop.get_token());
        }
        catch(const PluginPresetPreparationCancelled &){s.requestCancel();s.terminal();s.result.reset();s.receiver.reset();}
        catch(const std::exception &e){s.phase=Phase::Failed;s.error=e.what();}
        catch(...){s.phase=Phase::Failed;s.error="Plugin control callback failed during preset preparation";}return;
    }
    if(s.done.load(std::memory_order_acquire)){s.terminal();return;}
    if(s.stop.stop_requested())return;
    try{
        s.receiver->mainThreadTick();
        if(s.stage.load(std::memory_order_acquire)!=Impl::Stage::Checkpoint)return;
        // A direct worker audio reply can precede its owner-thread feedback.
        // Force a stopped control round trip before reading restart flags or
        // sending another message; cached Remote metadata is not that barrier.
        if(!s.worker.empty())(void)s.receiver->parameters();
        const auto completed=s.progress.load(std::memory_order_acquire);
        bool restart=s.receiver->takeRestartRequest(),tail=s.receiver->takeTailChange();
        // Program and Bank Select may silently change the next Program's
        // list or controller assignments. Re-query before validating the next
        // event, including when the final result will be a reloaded preset.
        // PreserveControls additionally refreshes after the final control.
        const auto *bank=completed?std::get_if<MidiCCMessage>(&s.history[completed-1]):nullptr;
        const bool mappingBoundary=completed && s.accepted[completed-1] &&
            (std::holds_alternative<MidiProgramMessage>(s.history[completed-1]) ||
             (bank && (bank->controller==0 || bank->controller==32)));
        const bool controlBoundary=completed &&
            (completed==s.history.size() || mappingBoundary);
        const bool preserving=s.receiverMode!=ReceiverMode::ReloadPreset;
        const bool allowProgramReload=s.receiverMode==ReceiverMode::PreserveProgramMapping;
        // A stopped private VST3 can apply a pure latency change before its
        // state is read. Some plugins serialize the new setting only after activation.
        const bool settleDirectVstLatency=!preserving && s.vst && s.worker.empty() && restart && !tail &&
            s.receiver->announcedRestartLatency().has_value();
        if(settleDirectVstLatency || (preserving && (restart || tail || controlBoundary)) ||
           (!preserving && mappingBoundary && !restart && !tail)){
            if(s.refreshPreservedMetadata()){
                if(s.replayCanonical){s.restartCanonical();return;}
                s.settledDirectVstLatency|=settleDirectVstLatency;
                restart=tail=false;
            }else if(settleDirectVstLatency){
                throw std::runtime_error("Plugin latency change could not be activated during preset preparation");
            }else if(!allowProgramReload || !(restart || tail)){
                throw std::runtime_error(preserving?"Control-preserving preparation could not refresh stopped metadata; original history retained":
                    "Plugin preset history requires a stopped metadata refresh after Bank/Program selection");
            }
        }
        if((restart || tail) && (completed!=s.history.size() || allowProgramReload)){
            if(s.receiverMode==ReceiverMode::PreserveControls)
                throw std::runtime_error("Control-preserving preparation cannot reload native state after plugin restart; original history retained");
            // A structural change may require a fresh instance. Keep the
            // established native-state rebuild for these Program receivers.
            auto native=presetNativeState(*s.receiver,s.vst);checkCancelled(s.stop.get_token());
            s.reloadNative(native,s.preparationOffline);s.receiver->mainThreadTick();
            if(s.receiver->takeRestartRequest() || s.receiver->takeTailChange())throw std::runtime_error("Plugin metadata did not settle after preset refresh");
            ++s.refreshes;
        }
        if(completed==s.history.size()){
            s.joinCheckpoint();checkCancelled(s.stop.get_token());
            if(preserving){
                // Commands after an earlier refresh may have changed mapped
                // values. Publish their actual final baseline without reloading DSP.
                s.receiver->setMidiControlPreparation(true);s.receiver->setMidiControlPreparation(false);
                // Validate the same native bytes used by the full snapshot.
                s.result=describePreset(*s.receiver,s.initialOutputs,s.vst);
            }else{
                const auto restoredLatency=s.receiver->latencyFrames();
                auto native=presetNativeState(*s.receiver,s.vst);checkCancelled(s.stop.get_token());
                s.reloadNative(native,false);
                if(s.settledDirectVstLatency && (s.receiver->latencyFrames()!=restoredLatency ||
                   s.receiver->processingSuspendedForRestart()))
                    throw std::runtime_error("Plugin preset did not restore the activated latency");
                s.result=describePreset(*s.receiver,s.initialOutputs);
            }
            checkCancelled(s.stop.get_token());s.phase=Phase::Ready;return;
        }
        checkCancelled(s.stop.get_token());if(s.settlingMs(completed))return;
        auto parked=Impl::Stage::Checkpoint;
        if(s.stage.compare_exchange_strong(parked,Impl::Stage::Run,std::memory_order_acq_rel))s.stage.notify_one();
    }catch(const PluginPresetPreparationCancelled &){s.requestCancel();if(s.done.load(std::memory_order_acquire))s.terminal();}
    catch(const std::exception &e){s.error=e.what();s.requestCancel();if(s.done.load(std::memory_order_acquire))s.terminal();}
    catch(...){s.error="Plugin control callback failed during preset preparation";s.requestCancel();if(s.done.load(std::memory_order_acquire))s.terminal();}
}
std::optional<PreparedPluginPresetReceiver> PluginPresetPreparationJob::takeReceiver(std::uint64_t expectedGeneration){
    auto &s=*impl_;s.control();if(s.pumping)return {};if(expectedGeneration!=s.generation){s.stale=true;s.requestCancel();}
    pump();if(s.phase!=Phase::Ready)return {};
    PreparedPluginPresetReceiver result{std::move(*s.result),std::move(s.receiver)};s.result.reset();s.phase=Phase::Consumed;return result;
}
std::optional<PreparedPluginProgram> PluginPresetPreparationJob::take(std::uint64_t generation){
    auto result=takeReceiver(generation);if(!result)return {};return std::move(result->preset);
}
std::string captureVst3ProgramComponentState(IInstrument &receiver){
    auto state=encodePluginState(presetNativeState(receiver,true));
    if(const auto layout=receiver.audioConfiguration())
        state=pluginStateWithAudioConfiguration(state,*layout);
    return state;
}
PreparedPluginProgram preparePluginProgramHistory(const std::filesystem::path &path,double rate,int index,const std::string &origin,std::span<const PluginPresetControl> history,const std::filesystem::path &worker,std::uint32_t bridge,std::stop_token stop,std::optional<unsigned> projectMidiSource){
    PluginPresetPreparationJob job(path,rate,index,origin,history,0,worker,bridge,stop,PluginPresetPreparationJob::UnavailablePolicy::Fail,PluginPresetPreparationJob::ReceiverMode::ReloadPreset,true,projectMidiSource);
    for(;;){job.pump();const auto status=job.status();
        if(status.phase==PluginPresetPreparationJob::Phase::Ready){auto result=job.take(0);if(result)return std::move(*result);}
        else if(status.phase==PluginPresetPreparationJob::Phase::Cancelled)throw PluginPresetPreparationCancelled{};
        else if(status.phase==PluginPresetPreparationJob::Phase::Failed)throw std::runtime_error(status.error);
        if(status.settlingMs)std::this_thread::sleep_for(std::chrono::milliseconds(1));else std::this_thread::yield();
    }
}
PreparedPluginProgram preparePluginProgramPreset(const std::filesystem::path &path,double rate,int index,const std::string &origin,MidiProgramMessage program,const std::filesystem::path &worker,std::uint32_t bridge){
    const PluginPresetControl event=program;return preparePluginProgramHistory(path,rate,index,origin,{&event,1},worker,bridge);
}
}
