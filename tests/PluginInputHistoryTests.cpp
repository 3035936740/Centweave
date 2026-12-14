// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "plugins/PluginInputHistory.h"
#include "plugins/PluginHost.h"
#include "plugins/RemoteInstrument.h"
#include "engine/AudioEngine.h"
#include "core/Paths.h"
#include "../tools/RealtimeAllocationTrace.h"
#include <cmath>
#include <iostream>
#include <thread>
using namespace cw;
static void check(bool v,const char *m){if(!v)throw std::runtime_error(m);}
static void value(IInstrument &source,double expected){std::exception_ptr failure;std::thread thread([&]{try{
    std::array<float,512> out{};for(unsigned i=0;i<8;++i)source.render(out.data(),256);source.stopProcessing();check(!source.takeProcessingError(),"Restored source processing failed");for(auto v:out)check(std::abs(v-expected)<3e-7,"Restored history changed Program/CC state");
}catch(...){failure=std::current_exception();}});thread.join();if(failure)std::rethrow_exception(failure);}
int main(int argc,char **argv){try{
    check(argc==5,"Application, incremental CLAP, VST3 and dynamic VST3 required");
    for(bool isolated:{false,true}){
        const auto worker=isolated?std::filesystem::path(argv[1]):std::filesystem::path{};
        for(unsigned kind=0;kind<2;++kind){
            const auto path=std::filesystem::absolute(argv[3+kind]);
            std::vector<PluginPresetControl> history{MidiCCMessage{2,7,47},MidiProgramMessage{2,7},MidiProgramMessage{2,127},MidiCCMessage{2,126,91},MidiCCMessage{2,7,91}};
            if(kind)history.emplace_back(MidiProgramMessage{2,2});
            auto result=restorePluginInputHistory(path,48000,0,{},history,worker);check(result.skipped==2 && result.accepted[0] && result.accepted[1] && !result.accepted[2] && !result.accepted[3] && result.accepted[4],"Unavailable history selection mask wrong");
            auto restored=isolated?makeRemotePlugin(worker,path,48000,0,result.preset.state):makePlugin(path,48000,0,result.preset.state);restored->setOfflineRender(true);value(*restored,.1*91/127.+(kind?.002:.003));
        }
        const auto path=std::filesystem::absolute(argv[2]);
        std::vector<PluginPresetControl> boundary(4095,MidiCCMessage{2,7,0});for(unsigned i=0;i<5;++i)boundary.emplace_back(MidiCCMessage{2,96,0});
        auto chunked=restorePluginInputHistory(path,48000,0,{},boundary,worker);check(chunked.accepted.size()==4100 && !chunked.skipped,"Large input history was truncated");
        auto loaded=isolated?makeRemotePlugin(worker,path,48000,0,chunked.preset.state):makePlugin(path,48000,0,chunked.preset.state);loaded->setOfflineRender(true);value(*loaded,.1*5/127.);
        auto d=demoDocument();d.patterns[0].notes.clear();d.automation.clear();d.masterGain=1;d.channels[0].kind="clap";d.channels[0].asset=pathToUtf8(path);d.channels[0].mixer=0;
        AudioEngine engine;engine.prepare(d,path.parent_path(),48000,true,worker);engine.setAuditionOnly(true);std::array<double,128> keys{};keys[69]=431;
        check(!engine.primePluginInputHistory(0,{}),"Empty history failed to establish baseline");engine.configureMidiInput(0,keys,MidiPerformance{},0);
        const std::array<MidiCCMessage,4> increments{{{2,96,0},{2,96,0},{2,96,0},{2,96,0}}};check(engine.instrument(0)->sendMidiCCBatch(increments),"Original SDK increment batch rejected");
        std::array<float,4096> out{};std::exception_ptr failure;std::thread before([&]{try{engine.process(out.data(),2048);engine.stopProcessing();}catch(...){failure=std::current_exception();}});before.join();if(failure)std::rethrow_exception(failure);
        const auto originState=capturePluginState(*engine.instrument(0));
        check(engine.previewControlChange(0,2,96,0),"Queued pre-record increment rejected");engine.cancelMidiInput();
        for(unsigned pass=0;pass<3;++pass){
            std::vector<PluginPresetControl> history(pass?2:5,MidiCCMessage{2,96,0});history.emplace_back(MidiCCMessage{11,7,10});
            check(!engine.primePluginInputHistory(0,history) && engine.acceptedPluginInputHistory().size()==history.size(),"Engine did not restore input prefix");if(pass)engine.configureMidiInput(0,keys,MidiPerformance{},0);
            check(engine.previewNote(100+pass,0,431,1,true,2),"Restored input key rejected");probe::Allocations allocations;
            std::thread audio([&]{try{probe::enter(&allocations);{struct Leave{~Leave(){probe::leave();}}leave;engine.process(out.data(),2048);}engine.stopProcessing();}catch(...){failure=std::current_exception();}});audio.join();if(failure)std::rethrow_exception(failure);
            const double v=double(pass?2:5)/127.,expected=(.1*4/127.+.11*v+.2*10/127.)*Note::velocityPlaybackGain;for(unsigned i=out.size()-128;i<out.size();++i)if(std::abs(out[i]-expected)>=4e-7){std::cerr<<"RESTORE_AUDIO isolated="<<isolated<<" pass="<<pass<<" actual="<<out[i]<<" expected="<<expected<<'\n';throw std::runtime_error("Reconnection replayed increments twice, lost source identity or discarded the restored baseline");}
            check(!allocations.allocations && !allocations.deallocations && !engine.takePluginProcessingError() && capturePluginState(*engine.instrument(0))==originState,"Private restore mutated the editable source or allocated in callback");
        }
        std::cout<<"INPUT_HISTORY isolated="<<isolated<<" unavailableAndDynamic=verified chunkEvents=4100 repeatedEngineRestore=3 originalUnchanged=1 hotNewDelete=0\n";
    }
    std::stop_source stop;stop.request_stop();bool cancelled=false;try{restorePluginInputHistory("not-opened.clap",48000,0,{}, {},{},512,stop.get_token());}catch(const PluginPresetPreparationCancelled &){cancelled=true;}check(cancelled,"Cancelled restore opened a plugin");
    std::cout<<"PASS plugin input history restoration and stable pre-input baseline\n";return 0;
}catch(const std::exception &e){std::cerr<<e.what()<<'\n';return 1;}}
