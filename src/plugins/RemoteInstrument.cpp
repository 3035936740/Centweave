// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "plugins/RemoteInstrument.h"
#include "plugins/PluginRenderPipeline.h"
#include "plugins/PluginHost.h"
#include "plugins/PluginEventClock.h"
#include "engine/AudioEngine.h"
#include "core/Paths.h"
#include "core/PluginAutomationTake.h"
#include "mixer/LatencyDelay.h"
#include "project/Export.h"
#include <sndfile.h>
#include <nlohmann/json.hpp>
#include <array>
#include <atomic>
#include <algorithm>
#include <cmath>
#include <limits>
#include <stdexcept>
#include <chrono>
#include <thread>
#include <iostream>
namespace cw {
namespace {
class RemoteInstrument final:public IInstrument {
    PluginWorkerAudioClient client_;
    PluginRenderPipeline pipeline_;
    std::unique_ptr<worker::Wire> request_=std::make_unique<worker::Wire>();
    std::array<std::uint64_t,512> notes_{};
    const double rate_;
    const std::thread::id owner_=std::this_thread::get_id();
    const float *input_=nullptr;
    std::atomic<bool> error_{false},feedbackLost_{false};
    bool failed_=false,offline_=false;
    enum class Failure {None,Processing,Events,Exit,Timeout,Transport,Plugin,Deadline,Block,Drain};
    std::atomic<Failure> failure_{Failure::None};
    std::atomic<bool> liveFailed_{false},guiDirty_{false};
    std::array<worker::NoteEvent,256> controls_{};
    std::atomic<unsigned> controlWrite_{0},controlRead_{0};std::uint64_t controlSerial_=0;
    PluginEventClock eventClock_;
    void drainControls(){
        auto read=controlRead_.load(std::memory_order_relaxed);const auto write=controlWrite_.load(std::memory_order_acquire);
        while(read!=write){if(!append(controls_[read]))break;read=(read+1)%controls_.size();}
        controlRead_.store(read,std::memory_order_release);
    }
    std::array<LatencyDelay,17> offlineDelays_;std::array<std::array<float,512>,16> offlineBuses_{};unsigned offlineFrames_=0;
    bool append(worker::NoteEvent event){
        if(failed_)return false;
        if(request_->eventCount==request_->events.size()){fail(Failure::Events);return false;}
        request_->events[request_->eventCount++]=event;return true;
    }
    void fail(Failure reason=Failure::Processing){
        if(reason==Failure::Processing){
            const auto pipeline=pipeline_.failureReason();const auto client=client_.failureReason();
            if(pipeline==PluginRenderPipeline::Failure::DeadlineMiss)reason=Failure::Deadline;
            else if(pipeline==PluginRenderPipeline::Failure::DrainTimeout)reason=Failure::Drain;
            else if(pipeline==PluginRenderPipeline::Failure::InvalidBlock)reason=Failure::Block;
            else if(pipeline==PluginRenderPipeline::Failure::QueueOverflow)reason=Failure::Events;
            else if(client==PluginWorkerAudioClient::Failure::ProcessExit)reason=Failure::Exit;
            else if(client==PluginWorkerAudioClient::Failure::Timeout)reason=Failure::Timeout;
            else if(client==PluginWorkerAudioClient::Failure::TransportError)reason=Failure::Transport;
            else if(client==PluginWorkerAudioClient::Failure::PluginError)reason=Failure::Plugin;
        }
        auto expected=Failure::None;failure_.compare_exchange_strong(expected,reason,std::memory_order_release);
        failed_=true;liveFailed_.store(true,std::memory_order_release);error_.store(true);feedbackLost_.store(true);notes_.fill(0);request_->eventCount=0;}
    void control(){
        if(std::this_thread::get_id()!=owner_)throw std::runtime_error("Remote control requires owner thread");
        if(failed_)throw std::runtime_error("Remote plugin pipeline failed");
        offlineFrames_=0;
        try{if(!pipeline_.drainAndReset()){fail();throw std::runtime_error("Remote plugin pipeline failed");}}
        catch(...){if(pipeline_.failureReason()!=PluginRenderPipeline::Failure::None)fail();throw;}
        drainControls();if(failed_)throw std::runtime_error("Remote control queue could not be applied");
        // Local events have not been rendered yet. Do not silently drop them for state operations.
        if(request_->eventCount){
            auto &wire=*request_;wire.frames=1;wire.input.fill(0);
            if(!client_.submit(wire))throw std::runtime_error("Remote pending events submission failed");
            std::array<float,512> discard{};std::uint32_t voices=0;
            const auto deadline=std::chrono::steady_clock::now()+std::chrono::seconds(5);
            for(;;){auto result=client_.poll(discard.data(),voices);if(result==PluginWorkerAudioClient::Result::Ready)break;
                if(result==PluginWorkerAudioClient::Result::Failed || std::chrono::steady_clock::now()>=deadline){fail();throw std::runtime_error("Remote pending events failed");}
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }
            wire.eventCount=0;client_.stopRemoteProcessing();
        }
    }
public:
    RemoteInstrument(const std::filesystem::path &exe,const std::filesystem::path &plugin,double rate,int index,std::uint32_t bridgeFrames):client_(exe,plugin,rate,index),pipeline_(client_,bridgeFrames),rate_(rate){
        for(auto &delay:offlineDelays_)delay.prepare(pipeline_.latencyFrames());
        if(client_.latencyFrames()>UINT32_MAX-pipeline_.latencyFrames())throw std::runtime_error("Remote latency overflow");
        auto &w=*request_;w.rate=rate;w.clockRate=rate;w.bpm=120;w.beat=0;w.projectFrame=0;w.numerator=4;w.denominator=4;w.playing=0;w.looping=0;w.tempoIncrement=0;
    }
    void setOfflineRender(bool offline) override{control();client_.setOfflineRender(offline);if(client_.latencyFrames()>UINT32_MAX-pipeline_.latencyFrames()){fail();throw std::runtime_error("Remote mode latency overflow");}offline_=offline;offlineFrames_=0;for(auto &delay:offlineDelays_)delay.reset();}
    bool showEditor() override{control();return client_.showEditor();}
    void hideEditor() override{control();client_.hideEditor();}
    bool popPluginEdit(PluginEditEvent &event) override{return client_.popPluginEdit(event);}
    bool takePluginEditOverflow() override{const bool lost=feedbackLost_.exchange(false);return client_.takePluginEditOverflow() || lost;}
    bool takeStateDirty() override{const bool gui=guiDirty_.exchange(false);return client_.takeStateDirty() || gui;}
    std::vector<PluginParameter> parameterSnapshot() override{return client_.parameterSnapshot();}
    bool supportsLiveParameter(std::uint32_t id) const override{return client_.supportsParameterAutomation(id);}
    bool setLiveParameter(std::uint32_t id,double value) override{
        if(std::this_thread::get_id()!=owner_ || liveFailed_.load(std::memory_order_acquire) || !client_.supportsParameterAutomation(id) || !std::isfinite(value) || value<0 || value>1 || controlSerial_==UINT64_MAX)return false;
        const unsigned write=controlWrite_.load(std::memory_order_relaxed),next=unsigned((write+1)%controls_.size());
        if(next==controlRead_.load(std::memory_order_acquire)){feedbackLost_.store(true);return false;}
        const auto serial=++controlSerial_;if(!client_.requestParameter(id,value,serial))return false;
        controls_[write]={id,8,0,value,0,serial};controlWrite_.store(unsigned(next),std::memory_order_release);guiDirty_.store(true);return true;
    }
    void publishUiEventClock(std::int64_t frame,std::uint32_t frames,double rate,std::uint64_t stamp) override{
        eventClock_.publish(frame,frames,rate,stamp);request_->clockFrame=frame;request_->clockFrames=frames;request_->clockRate=rate;request_->clockStamp=stamp;
    }
    std::int64_t uiEventFrameAt(std::uint64_t stamp) const override{return eventClock_.frameAt(stamp);}
    void setParameterTouchGuard(bool enabled) override{request_->touchGuard=enabled;}
    bool parameterGestureActive(std::uint32_t id) const override{return client_.parameterGestureActive(id);}
    bool supportsParameterAutomation(std::uint32_t id) const override{return client_.supportsParameterAutomation(id);}
    bool setAutomationParameter(std::uint32_t id,double value) override{if(!supportsParameterAutomation(id) || !std::isfinite(value) || value<0 || value>1)return false;return append({id,5,0,value,0});}
    std::uint32_t schedulingFlags() const{return client_.audioSchedulingFlags();}
    IsolatedDiagnostics diagnostics() const{return pipeline_.diagnostics();}
    std::uint32_t latencyFrames() const override{return client_.latencyFrames()+pipeline_.latencyFrames();}
    std::optional<std::uint32_t> tailFrames() const override{return client_.tailFrames();}
    std::size_t outputBusCount() const override{return client_.outputBusInfo().size();}
    std::vector<PluginOutputBus> outputBusInfo() const override{return client_.outputBusInfo();}
    bool copyOutputBus(std::size_t bus,float *out,int frames) const override{
        if(!offline_)return !failed_ && pipeline_.copyOutputBus(bus,out,frames);
        if(failed_ || !out || bus>=outputBusCount() || frames<1 || unsigned(frames)>offlineFrames_)return false;std::copy_n(offlineBuses_[bus].begin(),frames*2,out);return true;
    }
    const char *pitchSupport() const override{return "Remote plugin pitch events; actual capability depends on plugin";}
    bool noteOn(std::uint64_t id,double hz,double velocity) override{
        if(failed_ || !id || !std::isfinite(hz) || hz<=0 || hz>=rate_/2 || !std::isfinite(velocity) || velocity<0 || velocity>1)return false;
        if(std::find(notes_.begin(),notes_.end(),id)!=notes_.end())return false;
        const auto free=std::find(notes_.begin(),notes_.end(),0);if(free==notes_.end())return false;
        if(!append({id,1,0,hz,velocity}))return false;*free=id;return true;
    }
    void noteOff(std::uint64_t id) override{auto found=std::find(notes_.begin(),notes_.end(),id);if(!id || found==notes_.end())return;if(append({id,2,0,0,0}))*found=0;}
    void setPitch(std::uint64_t id,double hz) override{if(!id)return;if(std::find(notes_.begin(),notes_.end(),id)==notes_.end())return;if(!std::isfinite(hz) || hz<=0 || hz>=rate_/2){fail();return;}append({id,3,0,hz,0});}
    // Success acknowledges bounded enqueue; unsupported SDK expressions surface as processing errors.
    bool isNoteHeld(std::uint64_t id) const override{return id && !failed_ && std::find(notes_.begin(),notes_.end(),id)!=notes_.end();}
    bool supportsLivePitch() const override{return !failed_ && client_.supportsLivePitch();}
    bool supportsPressure() const override{return !failed_ && client_.supportsPressure();}
    bool supportsBrightness() const override{return !failed_ && client_.supportsBrightness();}
    bool setPressure(std::uint64_t id,double value) override{return supportsPressure() && expression(id,value,6);}
    bool setBrightness(std::uint64_t id,double value) override{return supportsBrightness() && expression(id,value,7);}
    bool expression(std::uint64_t id,double value,std::uint32_t type){
        if(!id || !std::isfinite(value) || value<0 || value>1 || std::find(notes_.begin(),notes_.end(),id)==notes_.end())return false;
        return append({id,type,0,value,0});
    }
    void releaseAllNotes(std::uint64_t throughId=UINT64_MAX) override{for(auto &id:notes_)if(id && id<=throughId && append({id,2,0,0,0}))id=0;}
    void silence() override{notes_.fill(0);request_->eventCount=0;append({0,4,0,0,0});}
    std::size_t logicalVoices() const override{return std::count_if(notes_.begin(),notes_.end(),[](auto id){return id!=0;});}
    void setAudioInput(const float *input) override{input_=input;}
    void setTransport(double bpm,double beat,int numerator,int denominator,bool playing,bool looping,double begin,double end) override{
        auto &w=*request_;w.bpm=bpm;w.beat=beat;w.numerator=static_cast<std::uint32_t>(numerator);w.denominator=static_cast<std::uint32_t>(denominator);w.playing=playing;w.looping=looping;w.loopBegin=begin;w.loopEnd=end;
    }
    void setTempoIncrement(double increment) override{request_->tempoIncrement=increment;}
    void setEventProjectFrame(std::int64_t frame) override{request_->projectFrame=std::max(std::int64_t(0),frame);}
    void render(float *out,int frames) override{
        if(!out || frames<=0)return;
        std::fill_n(out,std::size_t(frames)*2,0.f);
        if(failed_)return;if(frames>256){fail(Failure::Block);return;}
        drainControls();if(failed_)return;
        auto &w=*request_;w.frames=static_cast<std::uint32_t>(frames);
        if(input_)std::copy_n(input_,frames*2,w.input.begin());else std::fill_n(w.input.begin(),frames*2,0.f);input_=nullptr;
        if(offline_){
            offlineFrames_=0;if(!client_.submit(w)){fail();return;}
            std::uint32_t voices=0;
            for(;;){const auto result=client_.poll(out,voices);if(result==PluginWorkerAudioClient::Result::Ready)break;if(result==PluginWorkerAudioClient::Result::Failed){fail();return;}std::this_thread::sleep_for(std::chrono::milliseconds(1));}
            for(std::size_t bus=0;bus<outputBusCount();++bus){if(!client_.copyOutputBus(bus,offlineBuses_[bus].data(),frames)){std::fill_n(out,frames*2,0.f);fail();return;}offlineDelays_[bus+1].process(offlineBuses_[bus].data(),frames);}
            offlineDelays_[0].process(out,frames);offlineFrames_=frames;
        }else if(!pipeline_.process(w,out))fail();w.eventCount=0;
    }
    // Audio-thread lifecycle hook is intentionally nonblocking; owner-thread controls drain later.
    void stopProcessing() override{}
    bool takeProcessingError() override{return error_.exchange(false);}
    const char *processingErrorReason() const override {
        switch(failure_.load(std::memory_order_acquire)){
            case Failure::Exit:return "Isolated plugin process exited. Playback stopped.";
            case Failure::Deadline:return "Isolated plugin missed its audio deadline. Playback stopped.";
            case Failure::Timeout:return "Isolated plugin timed out. Playback stopped.";
            case Failure::Transport:return "Isolated plugin transport failed. Playback stopped.";
            case Failure::Plugin:return "Isolated plugin reported a processing error. Playback stopped.";
            case Failure::Events:return "Isolated plugin event queue overflowed. Playback stopped.";
            case Failure::Block:return "Isolated plugin block exceeds supported limits. Playback stopped.";
            case Failure::Drain:return "Isolated plugin control drain timed out. Playback stopped.";
            default:return "Isolated plugin processing failed. Playback stopped.";
        }
    }
    std::vector<PluginParameter> parameters() override{control();return client_.parameters();}
    void setParameter(std::uint32_t id,double value) override{control();client_.setParameter(id,value);}
    std::vector<std::uint8_t> saveState() override{
        control();const auto snapshot=client_.saveProjectState();constexpr std::string_view prefix="cwv-plugin-state:";
        if(!snapshot.starts_with(prefix))throw std::runtime_error("Remote snapshot format invalid");
        const auto json=nlohmann::json::parse(snapshot.substr(prefix.size()));return decodePluginState(json.at("native").get<std::string>());
    }
    void loadState(const std::vector<std::uint8_t> &state) override{control();notes_.fill(0);for(auto &delay:offlineDelays_)delay.reset();offlineBuses_={};offlineFrames_=0;client_.loadProjectState(encodePluginState(state));}
};
}
std::optional<std::uint32_t> isolatedSchedulingFlags(const IInstrument &source){if(const auto *remote=dynamic_cast<const RemoteInstrument *>(&source))return remote->schedulingFlags();return {};}
std::optional<IsolatedDiagnostics> isolatedDiagnostics(const IInstrument &source){if(const auto *remote=dynamic_cast<const RemoteInstrument *>(&source))return remote->diagnostics();return {};}
std::unique_ptr<IInstrument> makeRemotePlugin(const std::filesystem::path &exe,const std::filesystem::path &plugin,double rate,int index,const std::string &state,std::uint32_t bridgeFrames){
    auto result=std::make_unique<RemoteInstrument>(exe,plugin,rate,index,bridgeFrames);if(!state.empty())restorePluginState(*result,state);return result;
}
void probeRemoteInstrument(const std::filesystem::path &exe,const std::filesystem::path &plugin,bool expectCrash){
    auto check=[](bool value,const char *error){if(!value)throw std::runtime_error(error);};
    auto remote=makeRemotePlugin(exe,plugin,48000,0);check(remote->latencyFrames()==576,"Remote bridge latency missing");
    check(remote->noteOn(7,440,.8) && remote->noteOn(8,442,.8),"Remote note allocation failed");check(remote->logicalVoices()==2,"Remote logical voice count wrong");
    const auto fixtureName=pathToUtf8(plugin.filename());
    if(fixtureName.find("-port")!=std::string::npos){
        check(remote->supportsLivePitch() && remote->supportsPressure() && remote->supportsBrightness(),"Remote expression capability missing");
        check(remote->setPressure(7,.25) && remote->setPressure(8,.75) && remote->setBrightness(7,.2) && remote->setBrightness(8,.8),"Remote expression enqueue failed");
        check(!remote->setPressure(99,.5) && !remote->setBrightness(7,2) && !remote->setPressure(0,.5),"Remote invalid expression accepted");
    }
    std::array<float,512> audio{},bus{};double peak=0;bool fault=false;
    for(unsigned block=0;block<20;++block){
        remote->setEventProjectFrame(block*128);remote->setTransport(123,block*128*123./(60*48000),7,8,true,false,4,12);
        if(block==4 && fixtureName.find("-port")!=std::string::npos)check(remote->setPressure(7,.4) && remote->setBrightness(7,.4),"Remote expression update failed");
        if(block==8){remote->setPitch(7,450);remote->noteOff(8);check(remote->logicalVoices()==1,"Remote independent note off failed");}
        std::this_thread::sleep_for(std::chrono::milliseconds(4));remote->render(audio.data(),128);fault=remote->takeProcessingError();
        if(fault){check(expectCrash,"Remote processing failed");for(unsigned i=0;i<256;++i)check(audio[i]==0,"Remote crash not silent");break;}
        std::array<float,512> sum{};
        for(std::size_t output=0;output<remote->outputBusCount();++output){check(remote->copyOutputBus(output,bus.data(),128),"Remote output bus missing");for(unsigned i=0;i<256;++i)sum[i]+=bus[i];}
        for(unsigned i=0;i<256;++i){check(std::abs(sum[i]-audio[i])<1e-6,"Remote bus timeline mismatch");peak=std::max(peak,std::abs(double(audio[i])));}
    }
    if(expectCrash){check(fault && remote->takePluginEditOverflow() && remote->logicalVoices()==0 && !remote->noteOn(9,440,.8),"Remote failed instrument accepted notes");std::cout<<"Remote IInstrument crash PASS: parent survived, silent failure\n";return;}
    check(peak>1e-5,"Remote IInstrument silent");remote->silence();remote->stopProcessing();
    remote->setParameter(0,.25);const auto state=capturePluginState(*remote);check(remote->logicalVoices()==0,"Remote panic lost");
    // State produced remotely must also restore through the ordinary in-process host.
    auto local=makePlugin(plugin,48000,0,state);auto restored=makeRemotePlugin(exe,plugin,48000,0,state);
    check(restored->latencyFrames()==local->latencyFrames()+PluginRenderPipeline::bridgeLatencyFrames,"Restored worker retained initial latency metadata");
    const auto originalParameters=remote->parameters();check(originalParameters.size()==1 && std::abs(originalParameters[0].value-.25)<1e-5,"Remote parameter edit lost");
    for(auto *instrument:{local.get(),restored.get()}){const auto values=instrument->parameters();check(values.size()==originalParameters.size(),"Remote snapshot parameter count differs");for(std::size_t i=0;i<values.size();++i)check(values[i].id==originalParameters[i].id && std::abs(values[i].value-originalParameters[i].value)<1e-5,"Remote snapshot parameter value differs");}
    std::cout<<"Remote IInstrument PASS: notes/pitch/off/panic, bridge latency, buses, portable state\n";
}
}

namespace cw {
void probeRemoteEngine(const std::filesystem::path &exe,const std::filesystem::path &plugin,bool expectCrash){
    auto check=[](bool value,const char *error){if(!value)throw std::runtime_error(error);};
    auto document=demoDocument();document.channels[0].kind=plugin.extension()==L".vst3"?"vst3":"clap";document.channels[0].asset=pathToUtf8(plugin);
    AudioEngine engine;engine.prepare(document,plugin,48000,false,exe);check(engine.latencyFrames()==576,"Remote engine PDC latency wrong");
    std::array<float,256> audio{};double peak=0;bool failed=false;
    for(unsigned block=0;block<24;++block){std::this_thread::sleep_for(std::chrono::milliseconds(4));engine.process(audio.data(),128);failed=engine.takePluginProcessingError();if(failed)break;for(float sample:audio)peak=std::max(peak,std::abs(double(sample)));}
    engine.stopProcessing();
    if(expectCrash){check(failed,"Remote engine crash not surfaced");engine.process(audio.data(),128);for(float sample:audio)check(sample==0,"Remote engine crash audio not muted");std::cout<<"Remote AudioEngine crash PASS: parent survived, engine surfaced error\n";return;}
    check(!failed && peak>1e-5,"Remote engine silent or failed");engine.captureStates(document);check(!document.channels[0].pluginState.empty(),"Remote engine state not captured");
    std::cout<<"Remote AudioEngine PASS: scheduled notes, mixer, 576-frame PDC, portable state\n";
}
}

namespace cw {
void probeRemoteAutomation(const std::filesystem::path &exe,const std::filesystem::path &plugin){
    auto check=[](bool value,const char *error){if(!value)throw std::runtime_error(error);};
    auto document=demoDocument();document.channels[0].kind=plugin.extension()==L".vst3"?"vst3":"clap";document.channels[0].asset=pathToUtf8(plugin);
    document.automation={{newId(),document.channels[0].id,"plugin:0",true,true,{{newId(),Beat{},0},{newId(),Beat(1,16),1}}}};
    AudioEngine engine;engine.prepare(document,plugin,48000,false,exe);std::array<float,256> audio{};double laterPeak=0;std::uint64_t firstAudible=UINT64_MAX;
    for(unsigned block=0;block<48;++block){std::this_thread::sleep_for(std::chrono::milliseconds(4));engine.process(audio.data(),128);check(!engine.takePluginProcessingError(),"Remote engine automation processing failed");
        for(unsigned i=0;i<audio.size();++i){const auto frame=block*128+i/2;const auto sample=audio[i];if(frame<2076)check(sample==0,"Remote curve changed before its scheduled frame");if(std::abs(sample)>1e-5)firstAudible=std::min(firstAudible,std::uint64_t(frame));if(block>24)laterPeak=std::max(laterPeak,std::abs(double(sample)));}}
    check(laterPeak>1e-5 && firstAudible==2076,"Remote curve offset/latency differs");engine.stopProcessing();engine.captureStates(document);
    auto restored=makeRemotePlugin(exe,plugin,48000,0,document.channels[0].pluginState);check(std::abs(restored->parameters()[0].value-1)<1e-5,"Remote automated state lost");
    check(!restored->setAutomationParameter(999,0) && !restored->setAutomationParameter(0,2),"Remote invalid automation accepted");
    document.automation[0].step=false;document.channels[0].pluginState.clear();AudioEngine ramp;ramp.prepare(document,plugin,48000,false,exe);firstAudible=UINT64_MAX;
    for(unsigned block=0;block<24;++block){std::this_thread::sleep_for(std::chrono::milliseconds(4));ramp.process(audio.data(),128);check(!ramp.takePluginProcessingError(),"Remote ramp automation failed");for(unsigned i=0;i<audio.size();++i)if(std::abs(audio[i])>1e-5)firstAudible=std::min(firstAudible,std::uint64_t(block*128+i/2));}
    check(firstAudible==608,"Remote ramp first 32-frame update misplaced");ramp.stopProcessing();
    std::cout<<"Remote automation PASS: step frame 2076, ramp frame 608, state, invalid events\n";
}
}

namespace cw {
void probeRemoteEdits(const std::filesystem::path &exe,const std::filesystem::path &plugin){
    auto check=[](bool value,const char *error){if(!value)throw std::runtime_error(error);};
    auto remote=makeRemotePlugin(exe,plugin,48000,0);remote->noteOn(7,440,.8);std::array<float,512> audio{};
    auto document=demoDocument();document.channels[0].kind=plugin.extension()==L".vst3"?"vst3":"clap";document.channels[0].asset=pathToUtf8(plugin);
    PluginAutomationTake touch(document,document.channels[0].id,AutomationWriteMode::Touch,0,{{0,.5}}),write(document,document.channels[0].id,AutomationWriteMode::Write,0,{{0,.5}});
    unsigned received=0;std::int64_t previous=-1;
    for(unsigned block=0;block<12;++block){remote->setEventProjectFrame(block*128);remote->setTransport(120,block*128./24000,4,4,true,false,0,8);std::this_thread::sleep_for(std::chrono::milliseconds(4));remote->render(audio.data(),128);check(!remote->takeProcessingError(),"Remote edit processing failed");
        PluginEditEvent event;while(remote->popPluginEdit(event)){
            check(event.parameter==0 && event.projectFrame>=previous,"Remote edit identity/order lost");previous=event.projectFrame;
            const auto packet=(received/3)*256;const auto offset=received%3==0?8:received%3==1?16:24;
            check(event.projectFrame==packet+offset && event.sampleOffset==offset,"Remote edit exact frame lost");
            check(event.kind==(received%3==0?PluginEditKind::Begin:received%3==1?PluginEditKind::Value:PluginEditKind::End),"Remote edit kind lost");
            if(event.kind==PluginEditKind::Value)check(std::abs(event.value-.8)<1e-12,"Remote edit value lost");
            const auto beat=event.projectFrame/24000.;check(touch.capture(event,beat) && write.capture(event,beat),"Remote edit take rejected");++received;
        }
        check(!remote->takePluginEditOverflow(),"Remote edit queue overflowed");
    }
    check(received>=9,"Remote edits missing");check(remote->takeStateDirty(),"Remote output edit dirty notification lost");
    const auto touched=touch.finish(document,.1),written=write.finish(document,.1);check(!touched.automation.empty() && !written.automation.empty(),"Remote edits did not commit curves");
    for(const auto *saved:{&touched,&written})check(std::any_of(saved->automation[0].points.begin(),saved->automation[0].points.end(),[](const auto &p){return std::abs(p.value-.8)<1e-12;}),"Remote take value not recorded");
    // Stop consuming on purpose: the bounded parent queue must report lost feedback.
    for(unsigned block=12;block<220;++block){remote->setEventProjectFrame(block*128);remote->setTransport(120,block*128./24000,4,4,true,false,0,8);std::this_thread::sleep_for(std::chrono::milliseconds(4));remote->render(audio.data(),128);check(!remote->takeProcessingError(),"Remote overflow audio failed");}
    check(remote->takePluginEditOverflow(),"Remote feedback loss was silent");
    PluginAutomationTake lost(document,document.channels[0].id,AutomationWriteMode::Touch,0,{{0,.5}});lost.invalidate();bool rejected=false;try{lost.finish(document,2);}catch(const std::exception &){rejected=true;}check(rejected,"Lost remote gesture take committed");
    std::cout<<"Remote edits PASS: begin/value/end, exact project frames, dirty, Touch/Write take, explicit overflow\n";
}
}

namespace cw {
void probeRemoteTouch(const std::filesystem::path &exe,const std::filesystem::path &plugin){
    auto check=[](bool value,const char *error){if(!value)throw std::runtime_error(error);};
    auto remote=makeRemotePlugin(exe,plugin,48000,0);remote->setParameterTouchGuard(true);check(remote->noteOn(7,440,.8),"Remote touch note rejected");std::array<float,64> audio{};std::uint64_t firstAudible=UINT64_MAX;unsigned begins=0,values=0;
    for(unsigned block=0;block<64;++block){
        remote->setEventProjectFrame(block*32);remote->setTransport(120,block*32./24000,4,4,true,false,0,8);
        check(remote->setAutomationParameter(0,0),"Remote touch automation rejected");std::this_thread::sleep_for(std::chrono::milliseconds(2));remote->render(audio.data(),32);check(!remote->takeProcessingError(),"Remote touch processing failed");
        for(unsigned i=0;i<audio.size();++i)if(std::abs(audio[i])>1e-5)firstAudible=std::min(firstAudible,std::uint64_t(block*32+i/2));
        PluginEditEvent event;while(remote->popPluginEdit(event)){if(event.kind==PluginEditKind::Begin)++begins;if(event.kind==PluginEditKind::Value)++values;}
    }
    check(begins==1 && values>4 && remote->parameterGestureActive(0),"Remote held gesture feedback lost");check(firstAudible==608,"Remote execution guard did not protect touched parameter");
    remote->setParameterTouchGuard(false);
    for(unsigned block=64;block<112;++block){remote->setEventProjectFrame(block*32);remote->setTransport(120,block*32./24000,4,4,true,false,0,8);check(remote->setAutomationParameter(0,0),"Remote touch guard disable failed");std::this_thread::sleep_for(std::chrono::milliseconds(2));remote->render(audio.data(),32);check(!remote->takeProcessingError(),"Remote disabled guard failed");if(block>96)for(float value:audio)check(value==0,"Remote disabled guard still suppresses curve");PluginEditEvent event;while(remote->popPluginEdit(event)){} }
    check(!remote->takePluginEditOverflow(),"Remote touch feedback overflow");
    std::cout<<"Remote Touch guard PASS: held gesture, worker-side curve suppression, guard disable\n";
}
}

namespace cw {
void probeRemoteEditor(const std::filesystem::path &exe,const std::filesystem::path &plugin){
    auto check=[](bool value,const char *error){if(!value)throw std::runtime_error(error);};
    auto remote=makeRemotePlugin(exe,plugin,48000,0);
    check(remote->showEditor(),"Remote editor did not open");
    // No audio requests: WM_TIMER and on_main_thread must still run in the worker.
    std::this_thread::sleep_for(std::chrono::milliseconds(200));auto values=remote->parameters();
    check(values.size()==1 && std::abs(values[0].value-.83)<1e-12,"Remote idle GUI timer/resize/callback did not run");check(remote->takeStateDirty(),"Remote GUI dirty notification missing");
    remote->hideEditor();check(remote->showEditor(),"Remote editor did not reopen");std::this_thread::sleep_for(std::chrono::milliseconds(200));values=remote->parameters();check(std::abs(values[0].value-.83)<1e-12,"Remote reopened editor failed");
    remote->hideEditor();const auto state=capturePluginState(*remote);auto restored=makeRemotePlugin(exe,plugin,48000,0,state);check(std::abs(restored->parameters()[0].value-.83)<1e-12,"Remote GUI parameter not persisted");
    std::cout<<"Remote editor PASS: open/hide/reopen, idle messages, resize validation, main callback, state\n";
}
}

namespace cw {
void probeRemoteOffline(const std::filesystem::path &exe,const std::filesystem::path &plugin,bool automation){
    auto check=[](bool value,const char *error){if(!value)throw std::runtime_error(error);};
    auto document=demoDocument();document.channels[0].kind=plugin.extension()==L".vst3"?"vst3":"clap";document.channels[0].asset=pathToUtf8(plugin);document.patterns[0].notes.resize(1);document.patterns[0].notes[0].duration=Beat(1,4);document.clips[0].length=Beat(1,4);
    if(automation){
        auto candidate=makeRemotePlugin(exe,plugin,48000,0);
        const auto parameters=candidate->parameters();
        const auto found=std::find_if(parameters.begin(),parameters.end(),[&](const auto &parameter){return candidate->supportsParameterAutomation(parameter.id);});
        check(found!=parameters.end(),"Offline automation probe: plugin declares no automatable parameter");
        document.automation={{newId(),document.channels[0].id,"plugin:"+std::to_string(found->id),true,false,{{newId(),Beat{},0},{newId(),Beat(1,16),1}}}};
        std::cout<<"Offline automation parameter: "<<found->id<<" "<<found->name<<"\n";
    }
    auto read=[](const std::filesystem::path &path){SF_INFO info{};auto *file=sf_wchar_open(path.c_str(),SFM_READ,&info);if(!file)throw std::runtime_error("Offline test WAV read failed");struct Close{SNDFILE *file;~Close(){sf_close(file);}}close{file};if(info.channels!=2 || info.samplerate!=48000 || info.frames!=6000)throw std::runtime_error("Offline WAV content length differs");std::vector<float> samples(std::size_t(info.frames)*2);if(sf_readf_float(file,samples.data(),info.frames)!=info.frames)throw std::runtime_error("Offline WAV short read");return samples;};
    const auto directory=std::filesystem::current_path()/"test-output"/("remote-offline-"+newId());std::filesystem::create_directories(directory);
    ExportOptions options;options.tailSeconds=0;exportProject(document,plugin,directory/"local.wav",nullptr,options);options.workerExecutable=exe;exportProject(document,plugin,directory/"remote.wav",nullptr,options);
    const auto local=read(directory/"local.wav"),remote=read(directory/"remote.wav");double peak=0;
    for(std::size_t i=0;i<local.size();++i){check(std::isfinite(remote[i]) && std::abs(local[i]-remote[i])<=1e-6,"Remote offline WAV differs from local host");peak=std::max(peak,std::abs(double(remote[i])));}check(peak>1e-5,"Remote offline WAV silent");
    // Owner constructs and configures; a separate export thread performs all processing.
    auto instrument=makeRemotePlugin(exe,plugin,48000,0);instrument->setOfflineRender(true);check(!instrument->showEditor(),"Offline remote editor opened");
    bool okay=false;std::thread render([&]{try{std::array<float,512> audio{},bus{};check(instrument->noteOn(9,440,.8),"Offline threaded note rejected");for(unsigned block=0;block<8;++block){instrument->setEventProjectFrame(block*256);instrument->render(audio.data(),256);check(!instrument->takeProcessingError() && instrument->copyOutputBus(0,bus.data(),256),"Offline threaded rendering failed");for(unsigned i=0;i<audio.size();++i)check(std::abs(bus[i]-audio[i])<1e-7,"Offline bus delay differs");}instrument->silence();instrument->stopProcessing();okay=true;}catch(...){}});render.join();check(okay,"Remote export thread ownership failed");
    const auto state=capturePluginState(*instrument);check(!state.empty(),"Offline final state capture failed");instrument->setOfflineRender(false);
    std::cout<<"Remote offline PASS: 6000-frame WAV matches local, automation="<<automation<<", bus delay, export thread, mode switch\n";
}
}

namespace cw {
void probeRemoteExpressionState(const std::filesystem::path &exe,const std::filesystem::path &plugin){
    auto check=[](bool value,const char *message){if(!value)throw std::runtime_error(message);};
    auto remote=makeRemotePlugin(exe,plugin,48000,0);remote->setOfflineRender(true);
    auto silent=[&]{std::array<float,512> audio{};for(int i=0;i<4;++i){remote->render(audio.data(),256);check(!remote->takeProcessingError(),"Restored silence processing failed");for(float x:audio)check(x==0,"State restore retained old SDK voices or bridge audio");}};
    auto audible=[&]{std::array<float,512> audio{};double peak=0;
        for(int i=0;i<12;++i){remote->render(audio.data(),256);check(!remote->takeProcessingError(),"Restored expression processing failed");for(float x:audio)peak=std::max(peak,std::abs(double(x)));}
        check(peak>1e-5,"Restored expression instrument silent");};
    check(!remote->supportsLivePitch() && !remote->supportsPressure() && !remote->supportsBrightness(),"Plain MIDI advertised per-note expression");
    const auto plain=remote->saveState();
    check(remote->noteOn(1,440,.8) && !remote->setPressure(1,.5) && !remote->setBrightness(1,.5),"Plain MIDI expression not rejected locally");audible();
    remote->setParameter(0,.25);const auto mpe=remote->saveState();remote->loadState(mpe);silent();
    check(remote->logicalVoices()==0 && remote->supportsLivePitch() && remote->supportsPressure() && remote->supportsBrightness(),"Restored MPE metadata or voices stale");
    check(!remote->setPressure(1,.5),"State restore retained old note ID");
    check(remote->noteOn(2,440,.8) && remote->noteOn(3,441,.8),"MPE same-key notes rejected");
    check(remote->setPressure(2,.25) && remote->setPressure(3,.75) && remote->setBrightness(2,.2) && remote->setBrightness(3,.8),"Restored MPE expressions rejected");audible();
    remote->loadState(plain);silent();check(remote->logicalVoices()==0 && !remote->supportsLivePitch() && !remote->supportsPressure() && !remote->supportsBrightness(),"Restored plain MIDI metadata or voices stale");
    check(remote->noteOn(4,440,.8) && !remote->setPressure(4,.5) && !remote->setBrightness(4,.5),"Restored plain MIDI expression accepted");audible();
    remote->loadState(mpe);check(remote->supportsLivePitch() && remote->supportsPressure() && remote->supportsBrightness() && remote->logicalVoices()==0,"Repeated MPE restore failed");
    std::cout<<"Remote expression state PASS: plain MIDI/MPE/plain MIDI, child values, stale IDs, audible rejected-expression recovery\n";
}
}
