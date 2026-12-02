// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "plugins/PluginProgramPreset.h"
#include "plugins/PluginHost.h"
#include "plugins/RemoteInstrument.h"
#include "engine/PluginProgramPreparation.h"
#include <algorithm>
#include <chrono>
#include <cmath>
#include <iostream>
#include <limits>
#include <numbers>
#include <thread>
using namespace cw;
using Job=PluginPresetPreparationJob;
static void check(bool yes,const char *why){if(!yes)throw std::runtime_error(why);}
static Job::Status drive(Job &job){const auto deadline=std::chrono::steady_clock::now()+std::chrono::seconds(30);for(;;){job.pump();const auto status=job.status();if(status.phase!=Job::Phase::Running)return status;check(std::chrono::steady_clock::now()<deadline,"Parameter history job timed out");std::this_thread::yield();}}
int main(int argc,char **argv){try{
    check(argc==4,"Application, parameter-reset CLAP and opaque VST3 required");unsigned cases=0;
    for(unsigned kind=0;kind<2;++kind)for(bool isolated:{false,true}){
        const auto path=std::filesystem::absolute(argv[kind+2]);const auto worker=isolated?std::filesystem::absolute(argv[1]):std::filesystem::path{};
        auto make=[&](const std::string &state){auto source=isolated?makeRemotePlugin(worker,path,48000,0,state):makePlugin(path,48000,0,state);source->setOfflineRender(true);return source;};
        auto editable=make({});const auto origin=capturePluginState(*editable);const auto id=kind?1002u:0u;
        for(bool after:{false,true}){
            std::vector<PluginPresetControl> history{MidiCCMessage{2,7,127}};
            const PluginPresetParameter parameter{id,.25};const MidiProgramMessage program{2,kind?7u:127u};
            if(after){history.emplace_back(program);history.emplace_back(parameter);}else{history.emplace_back(parameter);history.emplace_back(program);}
            PluginProgramPreparation a;a.plugin=path;a.origin=origin;a.worker=worker;a.controls=history;
            auto b=a;check(a.samePresetInput(b),"Identical parameter input missed preparation cache");
            const unsigned index=after?2:1;std::get<PluginPresetParameter>(b.controls[index]).value=.5;check(!a.samePresetInput(b),"Parameter value aliased a cached preparation");b=a;std::get<PluginPresetParameter>(b.controls[index]).id=id+1;check(!a.samePresetInput(b),"Parameter ID aliased a cached preparation");b=a;std::swap(b.controls[1],b.controls[2]);check(!a.samePresetInput(b),"Parameter/Program order aliased a cached preparation");
            Job job(path,48000,0,origin,history,7,worker);check(drive(job).phase==Job::Phase::Ready,"Ordered parameter history failed");
            check(job.acceptedHistory()==std::vector<std::uint8_t>({1,1,1}),"Accepted parameter history mask changed");auto ready=job.takeReceiver(7);check(ready && ready->instrument,"Prepared parameter receiver lost ownership");
            const double value=after?.25:kind?.75:1.;
            auto verify=[&](IInstrument &source){const auto parameters=source.parameters();const auto found=std::find_if(parameters.begin(),parameters.end(),[&](const auto &p){return p.id==id;});check(found!=parameters.end() && std::abs(found->value-value)<1e-12,"Restored GUI parameter differs from processor history");
                source.setOfflineRender(true);const auto latency=source.latencyFrames();std::vector<float> output((latency+256)*2);std::exception_ptr failure;
                std::thread audio([&]{try{check(source.noteOnWithMidi(42,431,1,{0,2}),"Prepared parameter note rejected");for(unsigned at=0;at<latency+256;){const auto count=std::min(64u,latency+256-at);source.render(output.data()+at*2,count);at+=count;}source.stopProcessing();}catch(...){failure=std::current_exception();}});audio.join();if(failure)std::rethrow_exception(failure);check(!source.takeProcessingError(),"Prepared parameter source processing failed");
                double maximum=0;for(unsigned frame=0;frame<latency+256;++frame){const double expected=frame<latency?0:kind?.11*value+.003+.42*.007:.06*value*std::sin(2*std::numbers::pi*(1-value)+2*std::numbers::pi*431*(frame-latency)/48000.);for(unsigned c=0;c<2;++c)maximum=std::max(maximum,std::abs(output[frame*2+c]-expected));}if(maximum>=3e-7){std::cerr<<"ORDER_AUDIO kind="<<kind<<" isolated="<<isolated<<" after="<<after<<" latency="<<latency<<" max="<<maximum<<" first="<<output[(latency+1)*2]<<" expected="<<(kind?.11*value+.003+.42*.007:.06*value*std::sin(2*std::numbers::pi*(1-value)+2*std::numbers::pi*431/48000.))<<" parameterAfter="<<source.parameters().front().value<<std::endl;}check(maximum<3e-7,"Parameter/Program order changed actual waveform");return maximum;
            };
            const auto maximum=verify(*ready->instrument);auto restored=make(ready->preset.state);check(verify(*restored)<3e-7,"Native parameter state did not reopen");
            check(capturePluginState(*editable)==origin,"Parameter preparation changed the editable preset");++cases;
            std::cout<<"PARAMETER_HISTORY kind="<<kind<<" isolated="<<isolated<<" afterProgram="<<after<<" value="<<value<<" maxError="<<maximum<<" restored=1 originalUnchanged=1\n";
        }
        const std::array<PluginPresetControl,2> unavailable{PluginPresetParameter{UINT32_MAX-1,.5},PluginPresetParameter{id,.5}};
        Job strict(path,48000,0,origin,unavailable,8,worker);check(drive(strict).phase==Job::Phase::Failed,"Unsupported parameter was silently accepted");
        Job skip(path,48000,0,origin,unavailable,9,worker,512,{},Job::UnavailablePolicy::Skip);check(drive(skip).phase==Job::Phase::Ready && skip.acceptedHistory()==std::vector<std::uint8_t>({0,1}),"Unavailable parameter policy lost valid history");auto skipped=skip.takeReceiver(9);check(bool(skipped),"Skipped parameter result lost ownership");const auto valid=skipped->instrument->parameters();const auto found=std::find_if(valid.begin(),valid.end(),[&](const auto &p){return p.id==id;});check(found!=valid.end() && std::abs(found->value-.5)<1e-12,"Skipped invalid parameter discarded the following valid value");
        for(const auto bad: {PluginPresetParameter{UINT32_MAX,.5},PluginPresetParameter{id,-.1},PluginPresetParameter{id,1.1},PluginPresetParameter{id,std::numeric_limits<double>::quiet_NaN()},PluginPresetParameter{id,std::numeric_limits<double>::infinity()}}){bool refused=false;try{const std::array<PluginPresetControl,1> invalid{bad};Job job(path,48000,0,origin,invalid,10,worker);(void)drive(job);}catch(const std::exception &){refused=true;}check(refused,"Invalid parameter history was accepted");}
    }
    check(cases==8,"Parameter history coverage incomplete");std::cout<<"PASS ordered parameter/Program history, cache identity, native reopen, unsupported policy and invalid values\n";return 0;
}catch(const std::exception &e){std::cerr<<e.what()<<'\n';return 1;}}
