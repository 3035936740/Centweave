// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "engine/PluginProgramPreparation.h"
#include "plugins/PluginHost.h"
#include "plugins/RemoteInstrument.h"
#include "core/Paths.h"
#include <array>
#include <cmath>
#include <iostream>
#include <thread>
using namespace cw;
static void check(bool b,const char *message){if(!b)throw std::runtime_error(message);}
template<class F>static void rejects(F f,const char *message){bool bad=false;try{f();}catch(const std::exception &){bad=true;}check(bad,message);}
static Document document(const std::filesystem::path &path){
    auto d=demoDocument();d.channels.resize(1);d.patterns.resize(1);d.clips.resize(1);d.loopRange=false;
    auto &c=d.channels[0];c.kind=path.extension()==".clap"?"clap":"vst3";c.preset=0;c.asset=pathToUtf8(path);c.pluginState.clear();
    auto &p=d.patterns[0];p.notes.clear();p.midiControls.clear();p.midiCaptureId="capture";
    for(unsigned i=0;i<4;++i){MidiControlEvent e;e.id="control-"+std::to_string(i);e.at=Beat(1);e.orderAt=e.at;e.order=i+1;e.channelId=c.id;e.midiChannel=2;
        e.kind=i%2?MidiControlKind::ProgramChange:MidiControlKind::Controller;e.controller=i%2?(i==1?6:2):7;e.value=i%2?0:(i==0?91:23);p.midiControls.push_back(e);}
    auto &clip=d.clips[0];clip.start=Beat{};clip.length=Beat(4);clip.sourceOffset=Beat{};clip.channelId.clear();clip.repeat=false;return d;
}
static std::size_t receiver(const RenderPlan &plan,std::size_t event){
    for(std::size_t i=0;i<plan.pluginProgramReceivers.size();++i)if(plan.pluginProgramReceivers[i].event==event)return i;
    throw std::runtime_error("Receiver missing");
}
int main(int argc,char **argv){try{
    check(argc==4,"Application, CLAP and opaque VST3 fixtures required");unsigned preparedCount=0,audioCount=0;
    for(unsigned kind=0;kind<2;++kind){
        auto d=document(argv[2+kind]);const auto original=d;auto plan=compilePlayback(d,48000);
        auto baseline=compilePluginProgramPreparation(plan,receiver(plan,SIZE_MAX),d.channels[0],{},48000);
        check(baseline.controls.empty() && baseline.index==0,"Baseline was converted to Program 0");
        auto first=compilePluginProgramPreparation(plan,receiver(plan,1),d.channels[0],{},48000);
        auto second=compilePluginProgramPreparation(plan,receiver(plan,3),d.channels[0],{},48000);
        {
            auto unbound=plan;unbound.events.push_back({0,999,440,1,true,0});auto unavailable=d.channels[0];unavailable.asset="not-loaded.clap";
            bool rejected=false;try{prepareForwardPluginProgramInstrument(unbound,0,unavailable,{},48000);}catch(const std::exception &e){rejected=std::string(e.what())=="Forward program source contains an unbound note scope";}
            check(rejected,"Forward factory could silently omit an unbound lane or load SDK before validating it");
        }
        check(first.controls.size()==2 && second.controls.size()==4,"Program prefix included future events or dropped earlier controls");
        check(std::get<MidiCCMessage>(first.controls[0]).value==91 && std::get<MidiProgramMessage>(first.controls[1]).program==6,"Captured source order changed");
        check(!first.samePresetInput(second),"Different history reused source input identity");
        auto edited=d;edited.patterns[0].midiControls[0].value=90;const auto editedPlan=compilePlayback(edited,48000);
        auto editedJob=compilePluginProgramPreparation(editedPlan,receiver(editedPlan,1),edited.channels[0],{},48000);
        check(editedJob.key==first.key && !editedJob.samePresetInput(first),"Recompiling an edited event reused stale state under the same binding key");
        auto repeated=d;auto clip=repeated.clips[0];clip.id="second-instance";clip.start=Beat(4);repeated.clips.push_back(clip);
        const auto repeatedPlan=compilePlayback(repeated,48000);bool matched=false;
        for(std::size_t i=0;i<repeatedPlan.pluginProgramReceivers.size();++i){const auto &r=repeatedPlan.pluginProgramReceivers[i];
            if(r.event==1 && r.key!=first.key){const auto job=compilePluginProgramPreparation(repeatedPlan,i,repeated.channels[0],{},48000);
                check(job.samePresetInput(first),"Equivalent repeated Clip state confused source content with receiver lifetime");matched=true;}}
        check(matched,"Repeated Clip preparation was not exercised");
        auto renamed=first;renamed.key^=1;check(first.samePresetInput(renamed),"Playback epoch leaked into preset-content identity");
        renamed.origin="changed";check(!first.samePresetInput(renamed),"Source state edit not detected");
        renamed=first;renamed.rate=44100;check(!first.samePresetInput(renamed),"Sample rate edit not detected");
        renamed=first;std::get<MidiCCMessage>(renamed.controls[0]).value=90;check(!first.samePresetInput(renamed),"Same event ID concealed changed controller value");
        auto invalid=plan;invalid.pluginProgramReceivers[receiver(plan,1)].address.channel=3;
        rejects([&]{compilePluginProgramPreparation(invalid,receiver(plan,1),d.channels[0],{},48000);},"Mismatched source scope accepted");
        auto changed=d.channels[0];changed.id="other";
        rejects([&]{compilePluginProgramPreparation(plan,receiver(plan,1),changed,{},48000);},"Changed source identity accepted");
        invalid=plan;invalid.pluginProgramHistories[0].events[0].order=0;
        rejects([&]{compilePluginProgramPreparation(invalid,receiver(plan,1),d.channels[0],{},48000);},"Partly ordered capture guessed missing CC position");
        invalid=plan;invalid.pluginProgramHistories[0].events[0].order=2;
        rejects([&]{compilePluginProgramPreparation(invalid,receiver(plan,1),d.channels[0],{},48000);},"Duplicate captured order accepted");
        invalid=plan;invalid.pluginProgramHistories[0].events[1].value=1;
        rejects([&]{compilePluginProgramPreparation(invalid,receiver(plan,1),d.channels[0],{},48000);},"Malformed Program payload silently dropped");
        // Invalidated capture anchors use stable musical/document order instead.
        invalid=plan;invalid.pluginProgramHistories[0].captureId.clear();
        auto fallback=compilePluginProgramPreparation(invalid,receiver(plan,1),d.channels[0],{},48000);
        check(fallback.samePresetInput(first),"Fallback musical order changed same-beat source order");
        invalid=plan;invalid.pluginProgramHistories[0].events[0].at=Beat(3);invalid.pluginProgramHistories[0].events[0].orderAt=Beat(3);
        auto captured=compilePluginProgramPreparation(invalid,receiver(plan,1),d.channels[0],{},48000);
        check(captured.controls.size()==1 && std::holds_alternative<MidiProgramMessage>(captured.controls[0]),"Moved future CC entered an earlier Program prefix");
        invalid.pluginProgramHistories[0].events[0].order=0;invalid.pluginProgramHistories[0].events[0].orderAt=Beat{};
        auto moved=compilePluginProgramPreparation(invalid,receiver(plan,1),d.channels[0],{},48000);
        check(moved.samePresetInput(captured),"Cleared future capture anchor invalidated an earlier Program prefix");
        auto cancelled=first;cancelled.plugin="nonexistent-plugin.clap";std::stop_source stop;stop.request_stop();
        bool stopped=false;try{cancelled.prepare(stop.get_token());}catch(const PluginPresetPreparationCancelled &){stopped=true;}check(stopped,"Cancellation did not precede SDK loading");
        plan={};d={}; // Job owns every input; no pointers into mutable source data.
        for(unsigned epoch=0;epoch<2;++epoch)for(bool isolated:{false,true}){
            auto job=epoch?second:first;job.worker=isolated?std::filesystem::path(argv[1]):std::filesystem::path{};
            const auto result=job.prepare();++preparedCount;
            const double program=epoch?2:6,count=kind?7:127;
            const double cc=kind?.25+.5*program/count:(epoch?23:91)/127.;
            const double expected=cc*.1+program/count*.003+(kind?(.4*program/count+.02)*.007:0);
            for(bool remote:{false,true}){
                auto plugin=remote?makeRemotePlugin(argv[1],job.plugin,48000,0,result.state):makePlugin(job.plugin,48000,0,result.state);
                plugin->setOfflineRender(true);const auto latency=plugin->latencyFrames();
                std::exception_ptr error;std::thread process([&]{try{
                    std::array<float,512> samples{};
                    for(unsigned block=0;block*256<latency+256;++block){
                        plugin->render(samples.data(),256);check(!plugin->takeProcessingError(),"Prepared source processing failed");
                        for(unsigned f=0;f<256;++f){const auto target=block*256+f<latency?0:expected;
                            check(std::abs(samples[2*f]-target)<3e-7 && samples[2*f]==samples[2*f+1],"Compiled Program prefix did not restore expected actual audio");}
                    }plugin->stopProcessing();
                }catch(...){error=std::current_exception();plugin->stopProcessing();}});process.join();if(error)std::rethrow_exception(error);++audioCount;
            }
        }
        check(original.patterns[0].midiControls.size()==4,"Owned job changed original capture");
    }
    std::cout<<"PASS compiled preset preparation: "<<preparedCount<<" native/isolated source jobs, "<<audioCount<<" cross-host audio comparisons, owned inputs, exact content identity, order validation and cancellation\n";
    return 0;
}catch(const std::exception &e){std::cerr<<e.what()<<'\n';return 1;}}
