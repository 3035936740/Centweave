// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "engine/AudioEngine.h"
#include "core/Paths.h"
#include "plugins/PluginHost.h"
#include "plugins/PluginInputContinuation.h"
#include "../tools/RealtimeAllocationTrace.h"
#include <chrono>
#include <cmath>
#include <iostream>
#include <limits>
using namespace cw;
static void check(bool yes,const char *why){if(!yes)throw std::runtime_error(why);}
int main(int argc,char **argv){try{
    check(argc==4,"Application, CLAP and VST3 fixtures required");
    for(unsigned kind=0;kind<2;++kind)for(bool isolated:{false,true})for(bool parameterLast:{false,true}){
        const auto path=std::filesystem::absolute(argv[kind+2]);const auto worker=isolated?std::filesystem::absolute(argv[1]):std::filesystem::path{};
        auto seed=makePlugin(path,48000,0,{});check(seed->sendMidiCC({2,7,127}),"Seed CC refused");
        std::thread seedAudio([&]{std::array<float,2> out{};seed->render(out.data(),1);seed->stopProcessing();});seedAudio.join();
        auto d=demoDocument();d.patterns[0].notes.clear();d.patterns[0].midiControls.clear();d.automation.clear();d.masterGain=1;d.mixer.assign(2,MixerStrip{});
        d.channels[0].kind=kind?"vst3":"clap";d.channels[0].asset=pathToUtf8(path);d.channels[0].pluginState=capturePluginState(*seed);d.channels[0].mixer=0;
        AudioEngine actual,reference,background;actual.prepare(d,path.parent_path(),48000,true,worker);reference.prepare(d,path.parent_path(),48000,true,worker);background.prepare(d,path.parent_path(),48000,true,worker);actual.setAuditionOnly(true);reference.setAuditionOnly(true);background.setAuditionOnly(true);
        std::array<double,128> keys{};keys[69]=431;actual.configureMidiInput(0,keys,MidiPerformance{},0);
        // Input attachment captures its original source; reproduce that SDK state-flush lifecycle for the idle reference.
        (void)capturePluginState(*background.instrument(0));
        const auto id=kind?1002u:0u;const auto epoch=actual.pluginInputParameterEpoch(0);
        check(epoch && actual.supportsLiveParameterInput(0,id) && !actual.pluginInputParameterEpoch(1),"Private input parameter metadata unavailable");
        const auto origin=std::uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch()).count());
        auto stamp=[&](unsigned frame){return origin+std::uint64_t(std::llround(double(frame)*1e9/48000));};
        check(!actual.previewPluginInputParameter(0,id,-.1,epoch) && !actual.previewPluginInputParameter(0,id,std::numeric_limits<double>::quiet_NaN(),epoch) && !actual.previewPluginInputParameter(0,UINT32_MAX,.5,epoch) && !actual.previewPluginInputParameter(0,id,.5,epoch,1),"Invalid/stale parameter request accepted");
        check(actual.previewNote(99,0,431,1,true,2,stamp(0)) && reference.previewNote(99,0,431,1,true,2,stamp(0)),"Initial note rejected");
        const auto parameter=[&]{return actual.previewPluginInputParameter(0,id,.25,epoch,stamp(96));};
        const auto cc=[&]{return actual.previewControlChange(0,2,7,32,stamp(96));};
        check(parameterLast?(cc() && parameter()):(parameter() && cc()),"Ordered GUI parameter/CC enqueue rejected");
        const unsigned total=512+actual.latencyFrames();std::vector<float> heard(total*2),wanted(total*2),idle(total*2);probe::Allocations trace;std::exception_ptr failure;
        std::thread audio([&]{try{
            for(unsigned at=0;at<total;){
                if(at==96){auto *source=reference.renderInstrument(0);const std::array<MidiCCMessage,1> cc{{{2,7,32}}};
                    // CLAP has independent gain and CC volume; VST3 maps CC7 to this parameter.
                    check(kind ? (parameterLast?source->setAutomationParameter(id,.25):source->sendMidiCCBatch(cc)) : (source->setAutomationParameter(id,.25) && source->sendMidiCCBatch(cc)),"Independent reference control rejected");}
                auto count=std::min(64u,total-at);if(at<96)count=std::min(count,96-at);
                {probe::enter(&trace);struct Leave{~Leave(){probe::leave();}}leave;actual.processInputAt(nullptr,0,heard.data()+at*2,count,stamp(at));}
                reference.processInputAt(nullptr,0,wanted.data()+at*2,count,stamp(at));background.processInputAt(nullptr,0,idle.data()+at*2,count,stamp(at));for(unsigned i=at*2;i<(at+count)*2;++i)wanted[i]+=idle[i];at+=count;
            }actual.stopProcessing();reference.stopProcessing();background.stopProcessing();
        }catch(...){failure=std::current_exception();}});audio.join();if(failure)std::rethrow_exception(failure);
        double error=0;for(unsigned i=0;i<heard.size();++i)error=std::max(error,double(std::abs(heard[i]-wanted[i])));
        const bool midiFailure=actual.takeMidiInputFailure(),processingFailure=actual.takePluginProcessingError();
        if(error>=4e-6 || trace.allocations || trace.deallocations || midiFailure || processingFailure){std::cerr<<"DETAIL kind="<<kind<<" isolated="<<isolated<<" parameterLast="<<parameterLast<<" error="<<error<<" allocations="<<trace.allocations<<" frees="<<trace.deallocations<<" midi="<<midiFailure<<" processing="<<processingFailure<<" latency="<<actual.latencyFrames()<<std::endl;for(unsigned i=0;i<heard.size();++i)if(std::abs(heard[i]-wanted[i])>4e-6){std::cerr<<"FIRST frame="<<i/2<<" actual="<<heard[i]<<" reference="<<wanted[i]<<std::endl;break;}}
        check(error<4e-6 && !trace.allocations && !trace.deallocations && !midiFailure && !processingFailure,"GUI queue audio precedence/timing or realtime safety failed");
        auto saved=d;actual.captureStates(saved);check(saved==d,"Queued private parameter mutated original project preset");
        check(actual.previewPluginInputParameter(0,id,.9,epoch,stamp(total+32)),"Future parameter rejected");
        actual.configureMidiInput(0,keys,MidiPerformance{},0);const auto nextEpoch=actual.pluginInputParameterEpoch(0);
        check(nextEpoch && nextEpoch!=epoch && !actual.previewPluginInputParameter(0,id,.9,epoch),"Reconfigured input accepted obsolete epoch");
        std::thread resumed([&]{std::array<float,256> out{};actual.processInputAt(nullptr,0,out.data(),128,stamp(total));actual.stopProcessing();});resumed.join();
        check(actual.staleInputParameters()==1 && !actual.takeMidiInputFailure(),"Queued old parameter leaked into replacement session");
        const auto stoppedAt=actual.position();const auto timingBefore=actual.midiInputTiming();
        check(actual.previewPluginInputParameter(0,id,.61,nextEpoch,stamp(total+900)) && actual.previewPluginInputParameter(0,id,.42,nextEpoch,stamp(total+600)),"Stopped capture parameter setup failed");
        MidiStampedMessage pending{};pending.packed=178|(7<<8)|(50<<16);pending.timestampNs=stamp(total+700);pending.inputOrder=401;
        check(actual.enqueueMidiInput(pending),"Stopped capture driver setup failed");
        check(actual.capturePluginInputContinuation(0).controls.empty(),"Ordinary capture consumed pending audio input");
        const auto flushed=actual.capturePluginInputContinuation(0,true);
        check(flushed.controls.size()==3 && !flushed.failed && actual.position()==stoppedAt,"Stopped capture lost input or advanced transport");
        check(std::get<PluginPresetParameter>(flushed.controls[0]).value==.42 && std::get<MidiCCMessage>(flushed.controls[1]).value==50 && std::get<PluginPresetParameter>(flushed.controls[2]).value==.61,"Stopped capture failed timestamp order across GUI/driver queues");
        const auto capturedAgain=actual.capturePluginInputContinuation(0,true);
        check(flushed.inputOrders==std::vector<std::uint64_t>{0,401,0} && capturedAgain.controls.size()==3 && capturedAgain.inputOrders==flushed.inputOrders && std::get<PluginPresetParameter>(capturedAgain.controls.back()).value==.61,"Stopped capture lost device receipts or applied an event twice");
        const auto timingAfter=actual.midiInputTiming();
        check(timingAfter.late==timingBefore.late && timingAfter.dispatched==timingBefore.dispatched+1,"Control-owner capture polluted callback lateness or lost driver accounting");
        actual.cancelMidiInput();check(!actual.pluginInputParameterEpoch(0) && !actual.previewPluginInputParameter(0,id,.2,nextEpoch),"Detached input still accepts GUI edits");
        bool cancelledCaptureRejected=false;try{(void)actual.capturePluginInputContinuation(0,true);}catch(const std::runtime_error &){cancelledCaptureRejected=true;}
        check(cancelledCaptureRejected,"Stopped capture silently consumed a cancelled session");
        std::thread detached([&]{std::array<float,128> out{};actual.processInputAt(nullptr,0,out.data(),64,stamp(total+128));actual.stopProcessing();});detached.join();
        check(!actual.pluginInputParameterEpoch(0) && !actual.previewPluginInputParameter(0,id,.2,nextEpoch),"Consumed cancellation reopened a closed parameter session");
        actual.mainThreadTick();
        actual.primePluginInputDeviceHistory(0,{},91);const auto primedEpoch=actual.pluginInputParameterEpoch(0);
        check(primedEpoch && actual.previewPluginInputParameter(0,id,.31,primedEpoch),"Prepared virtual input did not accept its own GUI parameter");
        actual.configureMidiInput(0,keys,MidiPerformance{},0);
        check(actual.pluginInputParameterEpoch(0)==primedEpoch,"Initial routing invalidated the already prepared input parameter epoch");
        const auto primedInput=actual.capturePluginInputContinuation(0,true);
        check(primedInput.controls.size()==1 && std::get<PluginPresetParameter>(primedInput.controls[0]).value==.31 && primedInput.deviceSession==91,"Initial routing discarded a valid queued GUI parameter");
        actual.primePluginInputContinuation(0,primedInput);check(actual.pluginInputPrimed(0),"Fresh continuation was not ready for attachment");actual.cancelMidiInput();
        std::thread cancelledPrime([&]{std::array<float,128> out{};actual.process(out.data(),64);actual.stopProcessing();});cancelledPrime.join();
        check(!actual.pluginInputPrimed(0),"A cancelled primed receiver remained eligible for attachment");
        actual.primePluginInputDeviceHistory(0,{},92);actual.configureMidiInput(0,keys,MidiPerformance{},0);
        const auto healthyEpoch=actual.pluginInputParameterEpoch(0);check(healthyEpoch && !actual.invalidatePluginInputHistory(1,"Wrong source") && actual.pluginInputParameterEpoch(0)==healthyEpoch,"Unrelated source invalidated input");
        check(actual.invalidatePluginInputHistory(0,"Missing native edit history") && actual.invalidatePluginInputHistory(0,"Later error") && !actual.pluginInputParameterEpoch(0) && !actual.previewPluginInputParameter(0,id,.2,healthyEpoch),"Lost edit history continued accepting a stale input epoch");
        const auto broken=actual.liveProgramInputStatus();check(broken && broken->failed && broken->reason=="Missing native edit history" && actual.capturePluginInputContinuation(0).failed,"Failed native edit history was captured as healthy or lost its first reason");
        bool failedReplayRejected=false;try{actual.primePluginInputContinuation(0,actual.capturePluginInputContinuation(0));}catch(const std::invalid_argument &){failedReplayRejected=true;}check(failedReplayRejected,"Failed input continuation was replayed");
        std::thread invalidated([&]{std::array<float,128> out{};actual.process(out.data(),64);actual.stopProcessing();});invalidated.join();
        check(!actual.pluginInputPrimed(0) && actual.liveProgramInputStatus()->failed && !actual.takePluginProcessingError(),"Input cancellation poisoned arrangement/source processing or made the failed prefix reusable");
        actual.prepare(d,path.parent_path(),48000,true,worker);actual.setAuditionOnly(true);actual.primePluginInputDeviceHistory(0,{},93);actual.configureMidiInput(0,keys,MidiPerformance{},0);
        const auto repairedEpoch=actual.pluginInputParameterEpoch(0);check(repairedEpoch && repairedEpoch!=healthyEpoch && actual.previewPluginInputParameter(0,id,.42,repairedEpoch) && actual.previewNote(777,0,431,1,true,2),"Known-state reprepare could not accept fresh input");
        std::vector<float> repaired((actual.latencyFrames()+2048)*2);std::thread recovered([&]{for(unsigned at=0;at<repaired.size()/2;){const auto count=std::min<unsigned>(256,unsigned(repaired.size()/2)-at);actual.process(repaired.data()+at*2,count);at+=count;}actual.stopProcessing();});recovered.join();
        check(!actual.liveProgramInputStatus()->failed && !actual.takeMidiInputFailure() && !actual.takePluginProcessingError() && std::any_of(repaired.begin(),repaired.end(),[](float v){return std::abs(v)>1e-5f;}),"Reprepared input remained faulted or silent");
        check(!actual.capturePluginInputContinuation(0).failed,"Known-state recovery retained the poisoned prefix");
        std::cout<<"ENGINE_INPUT_PARAMETER kind="<<kind<<" isolated="<<isolated<<" parameterLast="<<parameterLast<<" maxError="<<error<<" hotNewDelete=0 staleEpochDiscarded=1 originalUnchanged=1\n";
    }
    std::cout<<"PASS timestamped GUI parameter queue, independent SDK audio, same-frame CC precedence and session cancellation\n";return 0;
}catch(const std::exception &e){std::cerr<<e.what()<<'\n';return 1;}}
