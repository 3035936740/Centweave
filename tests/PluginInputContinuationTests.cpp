// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "plugins/PluginInputContinuation.h"
#include "plugins/LivePluginProgramInput.h"
#include "plugins/PluginHost.h"
#include "plugins/RemoteInstrument.h"
#include "../tools/RealtimeAllocationTrace.h"
#include <chrono>
#include <cmath>
#include <iostream>
#include <limits>
using namespace cw;
static void check(bool yes,const char *why){if(!yes)throw std::runtime_error(why);}
static void units(){
    PluginInputContinuation empty;auto plans=planPluginInputContinuation(empty);check(plans.size()==1 && plans[0].channels==65535 && plans[0].controls.empty(),"Empty continuation lost baseline sources");
    PluginInputContinuation snapshot{{},{MidiCCMessage{2,7,127},PluginPresetParameter{0,.5},MidiProgramMessage{2,7},PluginPresetParameter{0,.4},MidiProgramMessage{11,5},MidiCCMessage{11,7,90}}};
    plans=planPluginInputContinuation(snapshot);check(plans.size()==3,"Independent receiver groups collapsed");
    check(plans[0].controls==std::vector<std::size_t>{0,1,3,5} && plans[1].controls==std::vector<std::size_t>{0,1,2,3,5} && plans[2].controls==std::vector<std::size_t>{0,1,2,3,4,5},"Program prefix or later non-Program ordering changed");
    snapshot.controls.emplace_back(MidiProgramMessage{2,6});plans=planPluginInputContinuation(snapshot);check(plans.size()==3 && plans[1].selectedProgram==4 && plans[2].selectedProgram==6 && plans[2].controls.size()==7,"Latest selection lost its complete causal prefix");
    snapshot.controls.clear();for(unsigned ch=0;ch<16;++ch)snapshot.controls.emplace_back(MidiProgramMessage{ch,1});plans=planPluginInputContinuation(snapshot);unsigned covered=0;
    for(const auto &plan:plans){check(!(covered&plan.channels),"Receiver sources overlap");covered|=plan.channels;}check(plans.size()==16 && covered==65535,"All-channel selection retained an unused baseline or omitted sources");
    auto rejected=[](PluginInputContinuation value){try{(void)planPluginInputContinuation(value);return false;}catch(const std::invalid_argument &){return true;}};
    auto performance=empty;performance.masterPitch[2]=-100;performance.pedals=PluginInputPedals{};performance.pedals->damper[2]=true;check(planPluginInputContinuation(performance).size()==1,"Runtime performance changed receiver grouping");performance.masterPitch[2]=std::numeric_limits<double>::infinity();check(rejected(performance),"Nonfinite continuation manager pitch accepted");performance.masterPitch[2]=12800.01;check(rejected(performance),"Out-of-range continuation manager pitch accepted");
    check(rejected({{},{MidiCCMessage{16,7,1}}}) && rejected({{},{MidiProgramMessage{0,128}}}) && rejected({{},{PluginPresetParameter{0,std::numeric_limits<double>::quiet_NaN()}}}) && rejected({{}, {},true}) && rejected({{},{PluginPresetSysEx{{0xf0,1,0xf7}}}}),"Invalid, failed or unsupported history was silently accepted");
    snapshot.controls.assign(4096,PluginPresetParameter{0,.5});check(planPluginInputContinuation(snapshot)[0].controls.size()==4096,"Exact history capacity failed");snapshot.controls.emplace_back(PluginPresetParameter{0,.6});check(rejected(snapshot),"Oversized history accepted");
    try{(void)pluginInputReceiverHistory(empty,{1,{}, {0}});throw std::runtime_error("Out-of-range receiver indices accepted");}catch(const std::invalid_argument &){}
}
int main(int argc,char **argv){try{
    check(argc==6,"Application, normal/reset CLAP and normal/reset VST3 required");units();
    for(unsigned kind=0;kind<4;++kind)for(bool isolated:{false,true}){
        const bool clap=kind<2;const auto path=std::filesystem::absolute(argv[kind+2]),worker=isolated?std::filesystem::absolute(argv[1]):std::filesystem::path{};const unsigned id=clap?0:1002,program=clap?127:7;
        auto make=[&](const std::string &state){auto source=isolated?makeRemotePlugin(worker,path,48000,0,state):makePlugin(path,48000,0,state);source->setOfflineRender(true);return source;};
        auto original=make({});const auto origin=capturePluginState(*original);LivePluginProgramInput session({path,worker,48000,0,origin,512,0,true},make(origin));session.prime(0);probe::Allocations trace;
        probe::enter(&trace);const bool accepted=session.controller(2,7,127,0) && session.controller(11,7,127,0) && session.controller(3,7,127,0) && session.parameter(id,.5,0) && session.program(2,program,0) && session.parameter(id,.4,0) && session.program(11,program,0) && session.controller(11,7,90,0);probe::leave();check(accepted,"Mixed continuation setup rejected");
        std::uint64_t frame=0;auto advance=[&](unsigned frames){std::exception_ptr failure;std::thread audio([&]{try{std::array<float,128> out{};while(frames){const auto n=std::min(64u,frames);{probe::enter(&trace);struct Leave{~Leave(){probe::leave();}}leave;session.process(frame);check(session.render(out.data(),n),"Continuation preparation audio failed");}frame+=n;frames-=n;}session.stopProcessing();}catch(...){failure=std::current_exception();}});audio.join();if(failure)std::rethrow_exception(failure);};
        advance(64);const auto deadline=std::chrono::steady_clock::now()+std::chrono::seconds(30);
        for(;;){session.pump();advance(64);const auto status=session.status();check(!status.failed,"Mixed continuation preparation failed");if(status.active==3 && !status.preparing)break;check(std::chrono::steady_clock::now()<deadline,"Continuation preparation timed out");}
        advance(2048);const auto snapshot=session.captureContinuation();check(!snapshot.failed && snapshot.origin==origin && snapshot.controls.size()==8,"Quiescent snapshot lost its origin or pending control journal");
        const auto plans=planPluginInputContinuation(snapshot);check(plans.size()==3,"Audio receiver selections collapsed into one preset");std::vector<std::unique_ptr<IInstrument>> restored;
        for(const auto &plan:plans){const auto controls=pluginInputReceiverHistory(snapshot,plan);restored.push_back(make(preparePluginProgramHistory(path,48000,0,snapshot.origin,controls,worker).state));}
        constexpr unsigned frames=1024;std::vector<float> actual(frames*2),expected(frames*2);std::exception_ptr failure;
        std::thread audio([&]{try{
            std::array<float,128> scratch{};for(auto &source:restored)for(unsigned i=0;i<32;++i)source->render(scratch.data(),64);
            for(auto channel:{2u,11u,3u}){const auto note=100+channel;const auto hz=channel==2?431.:channel==11?567.:761.25;probe::enter(&trace);const bool on=session.noteOn(note,channel,hz,1,frame);probe::leave();check(on,"Original selected receiver refused new phrase");
                std::size_t at=0;while(at<plans.size() && !(plans[at].channels&(1u<<channel)))++at;check(at<plans.size() && restored[at]->noteOnWithMidi(note,hz,1,{0,channel}),"Recovered receiver source routing failed");}
            for(unsigned at=0;at<frames;at+=64){
                {probe::enter(&trace);struct Leave{~Leave(){probe::leave();}}leave;session.process(frame);check(session.render(actual.data()+at*2,64),"Original continuation render failed");}frame+=64;
                for(auto &source:restored){source->render(scratch.data(),64);for(unsigned i=0;i<128;++i)expected[at*2+i]+=scratch[i];}
            }session.stopProcessing();for(auto &source:restored)source->stopProcessing();
        }catch(...){failure=std::current_exception();}});audio.join();if(failure)std::rethrow_exception(failure);
        double maximum=0;for(unsigned i=0;i<actual.size();++i)maximum=std::max(maximum,double(std::abs(actual[i]-expected[i])));
        if(maximum>=4e-6)std::cerr<<"CONTINUATION mismatch kind="<<kind<<" isolated="<<isolated<<" error="<<maximum<<std::endl;
        check(maximum<4e-6 && !trace.allocations && !trace.deallocations,"Recovered per-source presets changed audio or hot path allocation");check(capturePluginState(*original)==origin,"Continuation mutated editable project state");
        check(session.parameter(id,.2,frame),"Post-snapshot parameter rejected");const auto later=session.captureContinuation();check(later.controls.size()==9 && snapshot.controls.size()==8,"Snapshot aliased subsequent control history");session.cancel();advance(64);session.pump();
        std::cout<<"INPUT_CONTINUATION kind="<<kind<<" isolated="<<isolated<<" receivers=3 sources=16 maxError="<<maximum<<" hotNewDelete=0 originalUnchanged=1 independentSnapshot=1\n";
    }
    std::cout<<"PASS quiescent continuation capture, bounded per-source plans and eight SDK audio recoveries\n";return 0;
}catch(const std::exception &e){std::cerr<<e.what()<<'\n';return 1;}}
