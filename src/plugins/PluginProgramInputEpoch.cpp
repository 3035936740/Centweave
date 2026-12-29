// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "plugins/PluginProgramInputEpoch.h"
#include "plugins/PluginHost.h"
#include "core/PluginFormat.h"
#include "plugins/DirectPluginThread.h"
#include <stdexcept>
namespace cw {
PluginProgramInputEpoch::Preload::Preload(Config config,std::unique_ptr<Preload> retired)
    :config_(std::move(config)){
    if(retired)retired->cancel();
    future_=std::async(std::launch::async,[this,retired=std::move(retired)]() mutable {
        retired.reset();
        if(cancelled_.load(std::memory_order_acquire))return std::unique_ptr<PluginWorkerAudioClient::Standby>{};
        const auto &c=config_;
        auto child=std::make_unique<PluginWorkerAudioClient::Standby>(pluginWorkerExecutableFor(c.worker,c.plugin));
        child->loadPlugin(c.plugin,c.rate,c.index,c.origin,cancelled_);
        return child;
    });
}
PluginProgramInputEpoch::Preload::~Preload(){
    // The job borrows the immutable descriptor and the cancellation flag.
    cancel();
    if(future_.valid())future_.wait();
}
bool PluginProgramInputEpoch::Preload::matches(const Config &c)const{
    return config_.plugin==c.plugin && config_.worker==c.worker && config_.rate==c.rate &&
           config_.index==c.index && config_.bridgeFrames==c.bridgeFrames && config_.origin==c.origin;
}
bool PluginProgramInputEpoch::Preload::ready()const{
    return future_.wait_for(std::chrono::seconds(0))==std::future_status::ready;
}
std::unique_ptr<PluginWorkerAudioClient::Standby> PluginProgramInputEpoch::Preload::take(){
    auto child=future_.get();
    if(child)child->deferInputExit();
    return child;
}
struct PluginProgramInputEpoch::Impl {
    PluginProgramVoices &bank;Config config;Request request;
    const std::thread::id owner=std::this_thread::get_id();
    std::unique_ptr<DeferredProgramInput> input=std::make_unique<DeferredProgramInput>();
    PluginProgramAdmissionQueue queue;std::unique_ptr<PluginPresetPreparationJob> job;
    std::optional<PluginProgramAdmissionQueue::Token> submitted;
    ReceiverView view;std::atomic<Preparation> preparation{Preparation::Idle};std::atomic<Playback> playback{Playback::Waiting};
    std::atomic<Error> error{Error::None};std::atomic<bool> cancelled{false},retired{false};
    std::atomic<unsigned> queued{0},held{0};std::atomic<std::uint64_t> delay{0};
    std::size_t completed=0,total=0;unsigned refreshes=0;std::string reason;
    bool accepted=false,pumping=false; // Control owner.
    bool admitted=false;std::uint64_t frame=0; // Processing owner.
    // The bank's control owner is the only one that may submit a receiver.
    // Neither type of asynchronous preparation holds a reference to the bank.
    using Standby=PluginWorkerAudioClient::Standby;
    std::vector<PluginPresetControl> pendingHistory;
    std::unique_ptr<Preload> standby;
    using Job=PluginPresetPreparationJob;
    static auto makeJob(const Config &c,std::uint64_t generation,std::span<const PluginPresetControl> history,
                        std::stop_token stop,Standby *loaded=nullptr){
        return std::make_unique<Job>(c.plugin,c.rate,c.index,c.origin,history,generation,c.worker,c.bridgeFrames,stop,
            Job::UnavailablePolicy::Fail,Job::ReceiverMode::PreserveControls,c.offline,c.projectMidiSource,false,loaded);
    }
    void prepare(std::span<const PluginPresetControl> history,Standby *loaded=nullptr){
        job=makeJob(config,request.ticket.generation,history,{},loaded);
    }
#ifdef _WIN64
    // First input on a private MIDI channel can open a second large DLL.
    // Use the seed's SDK loop for legacy DLLs that share hidden windows.
    // Other private instances can use a spare STA. DSP remains independent.
    // The audio owner queues the dated note edges just as for a worker.
    struct DirectLoad {
        struct Result {std::unique_ptr<IInstrument> receiver;unsigned refreshes=0;};
        DirectPluginThread &owner;
        std::stop_source cancel;
        std::future<Result> future;
        DirectLoad(const Config &c,std::uint64_t generation,std::span<const PluginPresetControl> history)
            :owner(c.legacyOwner ? *c.legacyOwner : c.directPool->forLoad(c.plugin)){
            const auto stop=cancel.get_token();
            // Some DLLs share mutable state across simultaneous effOpen /
            // activation calls. Serialize construction, never live DSP,
            // controller replay, or the message loops of ready receivers.
            auto loaded=c.directPool->submitMidiTask(owner,pluginFileKind(c.plugin)=="vst2",
                [config=c,controls=std::vector<PluginPresetControl>(history.begin(),history.end()),
                 generation,stop](std::promise<void> *opened)->Result{
                if(stop.stop_requested())return {};
                auto job=makeJob(config,generation,controls,stop);
                if(opened)opened->set_value();
                std::size_t completed=0;
                unsigned idle=0;
                for(;;){
                    DirectPluginThread::dispatchMessages();
                    job->pump();
                    const auto status=job->status();
                    if(status.phase==Job::Phase::Ready){
                        if(auto result=job->takeReceiver(generation))
                            return {std::move(result->instrument),status.metadataRefreshes};
                    }else if(status.phase==Job::Phase::Failed)throw std::runtime_error(status.error);
                    else if(status.phase==Job::Phase::Cancelled)return {};
                    // A controller can hold the processing thread for many
                    // milliseconds. Keep the message pump responsive without
                    // busy-polling one core per pending channel.
                    if(completed!=status.completed){completed=status.completed;idle=0;}
                    if(status.settlingMs || idle>=4)std::this_thread::sleep_for(std::chrono::milliseconds(1));
                    else{++idle;std::this_thread::yield();}
                }
            });
            // One native message pass after restoration, before the first
            // stopped tail query on the control owner.
            future=owner.submit([loaded=std::move(loaded),stop]() mutable ->Result{
                auto result=loaded.get();
                if(stop.stop_requested())return {};
                return result;
            });
        }
        ~DirectLoad(){
            if(!future.valid())return;
            cancel.request_stop();
            // No join on the UI when closing/replacing the session. FIFO also
            // retires an already completed but unclaimed instance on its STA.
            try{owner.submit([discard=std::move(future)]() mutable { (void)discard.get(); });}catch(...){}
        }
    };
    std::unique_ptr<DirectLoad> direct;
#endif
    Impl(PluginProgramVoices &b,Config c,Request r):bank(b),config(std::move(c)),request(r){}
    void control()const{if(std::this_thread::get_id()!=owner)throw std::logic_error("Program input epoch requires its control owner");}
    void publish()noexcept{queued.store(input->queued(),std::memory_order_relaxed);held.store(input->held(),std::memory_order_relaxed);delay.store(input->delayFrames(),std::memory_order_relaxed);}
    void fail(const char *text){reason=text;preparation.store(Preparation::Failed,std::memory_order_release);cancelled.store(true,std::memory_order_release);}
    void submitReceiver(std::unique_ptr<IInstrument> instrument){
        // Preparation already used the final render mode. Switching
        // modes now could reactivate/reset the retained DSP instance.
        if(instrument->takeRestartRequest())throw std::runtime_error("Program input metadata changed before submission");
        // prepareReceiver reads the final tail while still stopped.
        (void)instrument->takeTailChange();
        if(request.program && instrument->latencyFrames()>bank.latencyFrames()){
            preparation.store(Preparation::LatencyRejected,std::memory_order_release);
            return;
        }
        view.instrument=instrument.get();view.controls=instrument->midiCCCapabilities();
        if(auto mapping=instrument->midiParameterMap()){
            view.mapped=true;view.parameters=(*mapping)[request.address.channel];
            for(unsigned ch=0;ch<16;++ch)view.pedalParameters[ch]={(*mapping)[ch][64].id,(*mapping)[ch][66].id};
            for(unsigned ch=0;ch<16;++ch)for(unsigned cc=0;cc<128;++cc){const auto id=(*mapping)[ch][cc].id;view.mappedParameterIds[ch][cc]=id;if(id==UINT32_MAX)continue;
                for(unsigned gate=0;gate<16;++gate){if((*mapping)[gate][64].id==id)view.pedalAliases[ch][cc]|=1;if((*mapping)[gate][66].id==id)view.pedalAliases[ch][cc]|=2;}}
        }
        view.pitch=instrument->supportsLivePitch();view.pressure=instrument->supportsPressure();view.brightness=instrument->supportsBrightness();view.inputs=instrument->inputBusCount();
        PluginProgramVoices::Receiver receiver{config.receiverKey,std::move(instrument)};
        receiver.followTailChanges=true;
        auto envelope=bank.prepareReceiver(std::move(receiver),true);
#ifdef _WIN64
        if(config.directPool)envelope->deferUnadoptedClose(*config.directPool);
#endif
        submitted=queue.submit(envelope,request.address,request.program.value_or(0));
        if(!submitted)throw std::runtime_error("Program input admission queue is full");
        preparation.store(Preparation::Submitted,std::memory_order_release);
    }
};
PluginProgramInputEpoch::PluginProgramInputEpoch(PluginProgramVoices &bank,Config config,Request request):impl_(std::make_unique<Impl>(bank,std::move(config),request)){
    if(!impl_->config.receiverKey || (request.program && *request.program>127) || !impl_->input->begin(request.ticket,request.address,request.frame))throw std::invalid_argument("Invalid program input epoch");
}
PluginProgramInputEpoch::~PluginProgramInputEpoch(){
    if(std::this_thread::get_id()!=impl_->owner)std::terminate();
}
bool PluginProgramInputEpoch::start(std::span<const PluginPresetControl> history,std::unique_ptr<Preload> preload){
    auto &s=*impl_;s.control();if(s.preparation.load()!=Preparation::Idle || s.cancelled.load())return false;
    try{
        for(const auto &event:history)if(!std::visit([](const auto &m){return m.valid();},event))throw std::invalid_argument("Invalid program input history");
        if(s.request.program){const auto *last=history.empty()?nullptr:std::get_if<MidiProgramMessage>(&history.back());if(!last || last->channel!=s.request.address.channel || last->program!=*s.request.program)throw std::invalid_argument("Program input history does not end at the requested Program");}
        if(!s.config.worker.empty() && !s.config.offline && !s.request.program){
            s.pendingHistory.assign(history.begin(),history.end());
            s.standby=preload && preload->matches(s.config)?std::move(preload):std::make_unique<Preload>(s.config,std::move(preload));
#ifdef _WIN64
        }else if(s.config.directPool && s.config.worker.empty() && !s.config.offline &&
                 s.config.projectMidiSource && !s.request.program){
            s.direct=std::make_unique<Impl::DirectLoad>(s.config,s.request.ticket.generation,history);
#endif
        }else s.prepare(history);
        s.total=history.size();s.preparation.store(Preparation::Loading,std::memory_order_release);return true;
    }catch(const std::exception &e){s.fail(e.what());return false;}
}
bool PluginProgramInputEpoch::startPrepared(std::unique_ptr<IInstrument> instrument){
    auto &s=*impl_;s.control();
    if(!instrument || s.request.program || s.preparation.load()!=Preparation::Idle || s.cancelled.load())return false;
    try{
        if(s.config.projectMidiSource){
            // A prepared origin must get the same zone and channel binding
            // as a freshly restored PluginPresetPreparationJob receiver.
            const auto mpe=s.config.preparedMpe?s.config.preparedMpe:pluginMpeOutputState(s.config.origin);
            if(mpe && !instrument->configureMpeOutput(*mpe))
                throw std::runtime_error("Preset receiver rejected MPE output configuration");
            if(!instrument->configureProjectMidiSource(*s.config.projectMidiSource))
                throw std::runtime_error("Plugin rejected project MIDI source binding");
        }
        s.submitReceiver(std::move(instrument));
        return true;
    }catch(const std::exception &e){s.fail(e.what());return false;}
}
void PluginProgramInputEpoch::cancel()noexcept{impl_->cancelled.store(true,std::memory_order_release);}
void PluginProgramInputEpoch::pump(){
    auto &s=*impl_;s.control();if(s.pumping)return;s.pumping=true;struct Guard {bool &v;~Guard(){v=false;}} guard{s.pumping};
    try{
        const bool cancelled=s.cancelled.load(std::memory_order_acquire);
#ifdef _WIN64
        if(s.direct){
            if(cancelled){
                s.direct.reset();
                s.preparation.store(Preparation::Cancelled,std::memory_order_release);
                return;
            }
            if(s.direct->future.wait_for(std::chrono::seconds(0))!=std::future_status::ready)return;
            auto loading=std::move(s.direct);
            auto ready=loading->future.get();
            if(!ready.receiver)throw std::runtime_error("Direct MIDI receiver preparation was interrupted");
            s.completed=s.total;s.refreshes=ready.refreshes;
            s.submitReceiver(std::move(ready.receiver));
        }
#endif
        if(s.standby){
            if(cancelled){
                s.standby->cancel();
                s.preparation.store(Preparation::Cancelled,std::memory_order_release);
                return;
            }
            if(!s.standby->ready())return;
            auto loading=std::move(s.standby);
            auto child=loading->take();
            s.prepare(s.pendingHistory,child.get());
            s.pendingHistory.clear();
        }
        if(s.job){
            if(cancelled)s.job->cancel();s.job->pump();const auto status=s.job->status();s.completed=status.completed;s.refreshes=status.metadataRefreshes;
            if(status.phase==PluginPresetPreparationJob::Phase::Failed){s.fail(status.error.c_str());s.job.reset();}
            else if(status.phase==PluginPresetPreparationJob::Phase::Cancelled){if(s.preparation.load()!=Preparation::Failed)s.preparation.store(Preparation::Cancelled,std::memory_order_release);s.job.reset();}
            else if(status.phase==PluginPresetPreparationJob::Phase::Ready){
                auto ready=s.job->takeReceiver(s.request.ticket.generation);
                if(!ready)return;
                if(s.cancelled.load()){s.preparation.store(Preparation::Cancelled,std::memory_order_release);s.job.reset();return;}
                s.submitReceiver(std::move(ready->instrument));
                s.job.reset();
            }
        }
        if(s.cancelled.load() && s.submitted)s.queue.cancel(*s.submitted);
        if(auto result=s.queue.take()){
            s.accepted=result->completion.outcome==PluginProgramAdmissionQueue::Outcome::Accepted;
            if(s.accepted){auto old=result->envelope->takeRetired();old.reset();if(s.preparation.load()!=Preparation::Failed)s.preparation.store(s.cancelled.load()?Preparation::Cancelled:Preparation::Active,std::memory_order_release);}
            else if(result->completion.outcome==PluginProgramAdmissionQueue::Outcome::Refused)s.fail("Program input receiver was refused");
            else if(s.preparation.load()!=Preparation::Failed)s.preparation.store(Preparation::Cancelled,std::memory_order_release);
        }
        if(s.accepted && !s.retired.load(std::memory_order_acquire) && !s.cancelled.load()){
            s.view.instrument->mainThreadTick();
            if(s.view.instrument->takeRestartRequest())s.fail("Live plugin metadata changed; reprepare MIDI input");
        }
        if(s.cancelled.load() && s.preparation.load()==Preparation::Idle)s.preparation.store(Preparation::Cancelled,std::memory_order_release);
    }catch(const std::exception &e){s.fail(e.what());}
    catch(...){s.fail("Program input preparation callback failed");}
}
PluginProgramInputEpoch::Status PluginProgramInputEpoch::status()const{
    const auto &s=*impl_;s.control();return {s.preparation.load(),s.playback.load(),s.error.load(),s.completed,s.total,s.refreshes,s.queued.load(),s.held.load(),s.delay.load(),s.reason};
}
bool PluginProgramInputEpoch::append(const DeferredProgramInput::Event &event)noexcept{
    auto &s=*impl_;const auto phase=s.playback.load(std::memory_order_relaxed);
    if((phase!=Playback::Waiting && phase!=Playback::Playing && !(phase==Playback::Releasing && (event.kind==DeferredProgramInput::Kind::MasterPitch || event.kind==DeferredProgramInput::Kind::MasterPressure || event.kind==DeferredProgramInput::Kind::MasterBrightness))) || s.cancelled.load(std::memory_order_acquire))return false;
    const bool accepted=s.input->append(event);s.publish();return accepted;
}
std::optional<PluginProgramAdmissionQueue::Completion> PluginProgramInputEpoch::pollAdmission()noexcept{return impl_->queue.processOne(impl_->bank);}
bool PluginProgramInputEpoch::acceptAdmission(const PluginProgramAdmissionQueue::Completion &result,std::uint64_t frame)noexcept{
    auto &s=*impl_;s.frame=frame;
    if(result.outcome!=PluginProgramAdmissionQueue::Outcome::Accepted){abort(result.outcome==PluginProgramAdmissionQueue::Outcome::Refused?Error::AdmissionFailed:Error::Cancelled,frame);return false;}
    s.admitted=true;
    if(s.cancelled.load(std::memory_order_acquire)){abort(Error::Cancelled,frame);return false;}
    if(!s.bank.activate(s.config.receiverKey) || !s.bank.retain(s.config.receiverKey,true) || !s.input->ready(s.request.ticket,frame)){abort(Error::InputFailed,frame);return false;}
    s.playback.store(Playback::Playing,std::memory_order_release);s.publish();return true;
}
void PluginProgramInputEpoch::acknowledge(PluginProgramAdmissionQueue::Token token)noexcept{if(!impl_->queue.acknowledge(token))abort(Error::AdmissionFailed,impl_->frame);}
void PluginProgramInputEpoch::abort(Error error,std::uint64_t frame)noexcept{
    auto &s=*impl_;if(s.retired.load())return;
    if(s.admitted)s.bank.abandonReceiver(s.config.receiverKey);
    s.input->cancel(s.request.ticket);s.input->releaseStarted(frame,[](const DeferredProgramInput::Event &,std::uint64_t)noexcept{return true;});
    s.cancelled.store(true,std::memory_order_release);s.error.store(error);s.playback.store(error==Error::Cancelled?Playback::Cancelled:Playback::Failed,std::memory_order_release);s.publish();
}
bool PluginProgramInputEpoch::beforeDispatch(std::uint64_t frame)noexcept{
    auto &s=*impl_;s.frame=frame;if(s.retired.load())return false;
    const auto preparation=s.preparation.load(std::memory_order_acquire);
    if(preparation==Preparation::LatencyRejected){abort(Error::Cancelled,frame);return false;}
    if(preparation==Preparation::Failed){abort(Error::PreparationFailed,frame);return false;}
    if(s.cancelled.load(std::memory_order_acquire)){const auto phase=s.playback.load();if(phase!=Playback::Cancelled && phase!=Playback::Failed)abort(Error::Cancelled,frame);return false;}
    if(s.input->phase()==DeferredProgramInput::Phase::Failed){abort(Error::InputFailed,frame);return false;}
    if(s.playback.load()==Playback::Releasing && s.bank.finished(s.config.receiverKey))s.playback.store(Playback::Finished,std::memory_order_release);
    return s.playback.load()==Playback::Playing || s.playback.load()==Playback::Releasing;
}
void PluginProgramInputEpoch::afterDispatch(std::uint64_t frame)noexcept{
    if(impl_->input->phase()==DeferredProgramInput::Phase::Failed)abort(Error::InputFailed,frame);impl_->publish();
}
bool PluginProgramInputEpoch::finish(std::uint64_t frame,bool released)noexcept{
    auto &s=*impl_;if(frame<s.frame || s.playback.load()!=Playback::Playing || s.input->queued() || s.input->held() || !released)return false;
    if(!s.bank.retire(s.config.receiverKey) || !s.bank.retain(s.config.receiverKey,false)){abort(Error::InputFailed,frame);return false;}
    s.playback.store(Playback::Releasing,std::memory_order_release);return true;
}
bool PluginProgramInputEpoch::rewindUnused() noexcept{
    auto &s=*impl_;
    if(s.cancelled || s.retired || s.request.program || s.playback!=Playback::Playing ||
       s.input->phase()!=DeferredProgramInput::Phase::Playing || s.input->queued() || s.input->held())return false;
    // Reset the detached queue, not the already admitted DSP. Otherwise the
    // first event after a transport restart would precede its old clock.
    if(!s.input->discard() || !s.input->begin(s.request.ticket,s.request.address,0) ||
       !s.input->ready(s.request.ticket,0))return false;
    s.frame=s.request.frame=0;
    s.publish();
    return true;
}
bool PluginProgramInputEpoch::catchUp(std::uint64_t frame,bool released)noexcept{auto &s=*impl_;const bool result=s.input->catchUp(s.request.ticket,frame,released);s.publish();return result;}
bool PluginProgramInputEpoch::retireRouting(std::uint64_t key)noexcept{
    auto &s=*impl_;if(key!=s.config.receiverKey)return false;
    s.retired.store(true,std::memory_order_release);s.cancelled.store(true,std::memory_order_release);
    s.input->cancel(s.request.ticket);s.input->releaseStarted(s.frame,[](const DeferredProgramInput::Event &,std::uint64_t)noexcept{return true;});s.playback.store(Playback::Retired,std::memory_order_release);s.publish();return true;
}
DeferredProgramInput &PluginProgramInputEpoch::pending()noexcept{return *impl_->input;}
const PluginProgramInputEpoch::ReceiverView &PluginProgramInputEpoch::receiver()const noexcept{return impl_->view;}
const PluginProgramInputEpoch::ReceiverView *PluginProgramInputEpoch::view()const noexcept{
    const auto &s=*impl_;const auto phase=s.playback.load();return !s.retired.load() && (phase==Playback::Playing || phase==Playback::Releasing)?&s.view:nullptr;
}
std::uint64_t PluginProgramInputEpoch::receiverKey()const noexcept{return impl_->config.receiverKey;}
PluginProgramInputEpoch::Playback PluginProgramInputEpoch::playbackPhase()const noexcept{return impl_->playback.load(std::memory_order_acquire);}
bool PluginProgramInputEpoch::latencyRejected()const noexcept{return impl_->preparation.load(std::memory_order_acquire)==Preparation::LatencyRejected;}
std::optional<std::uint64_t> PluginProgramInputEpoch::nextFrame()const noexcept{return impl_->input->nextFrame();}
}
