// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "plugins/PluginProgramPreset.h"
#include "plugins/PluginHost.h"
#include "plugins/RemoteInstrument.h"
#include <array>
#include <cmath>
#include <exception>
#include <iostream>
#include <limits>
#include <thread>
using namespace cw;
static void check(bool ok,const char *message){if(!ok)throw std::runtime_error(message);}
static void process(IInstrument &instrument,std::array<float,512> &audio){
    std::exception_ptr error;std::thread thread([&]{try{instrument.render(audio.data(),256);instrument.stopProcessing();}catch(...){error=std::current_exception();}});thread.join();if(error)std::rethrow_exception(error);
    check(!instrument.takeProcessingError(),"Preset processing failed");
}
int main(int argc,char **argv){try{
    check(argc==5,"Application, CLAP and two VST3 fixtures required");
    unsigned cases=0,histories=0;
    for(unsigned kind=0;kind<3;++kind){
        const std::filesystem::path path=argv[2+kind];const unsigned count=kind?8:128,delay=kind?64:0;
        auto seed=makePlugin(path,48000,0,{});seed->setOfflineRender(true);
        const std::array<MidiCCMessage,2> controls{{{2,7,47},{11,7,81}}};
        const std::array<MidiProgramMessage,2> programs{{{2,1},{11,2}}};
        check(seed->sendMidiCCBatch(controls) && (kind==2 || seed->sendMidiProgramBatch(programs)),"Preset origin setup failed");
        std::array<float,512> audio{};process(*seed,audio);
        const auto origin=capturePluginState(*seed);
        for(bool isolated:{false,true})for(unsigned channel:{2u,11u})for(unsigned program:{0u,count-1}){
            const auto prepared=preparePluginProgramPreset(path,48000,0,origin,{channel,program},isolated?std::filesystem::path(argv[1]):std::filesystem::path{});
            check(!prepared.state.empty() && prepared.outputs.size()==1 && prepared.inputs.size()==(kind?2:0),"Preset metadata missing");
            check(prepared.initialOutputs.size()==1 &&
                prepared.initialOutputs[0].name==prepared.outputs[0].name &&
                prepared.initialOutputs[0].channels==prepared.outputs[0].channels,
                "Preset preparation lost its original output inventory");
            check(prepared.programs.counts[channel]==count && prepared.latency>=delay,"Prepared preset metadata inconsistent");
            // Reopen through each host, rather than trusting a successful save call.
            for(bool remote:{false,true}){
                auto reopened=remote?makeRemotePlugin(argv[1],path,48000,0,prepared.state):makePlugin(path,48000,0,prepared.state);
                reopened->setOfflineRender(true);
                const double selected2=channel==2?program:(kind==2?0:1),selected11=channel==11?program:(kind==2?0:2);
                const double cc2=kind==2 && channel==2?.25+.5*program/(count-1):47./127;
                const double colour=kind==2?(.4*program/(count-1)+.01*channel)*.007:0;
                const double expected=cc2*.1+81./127*.2+(selected2*3+selected11*12)/(count-1)*.001+colour;
                const auto latency=reopened->latencyFrames();
                for(unsigned block=0;block*256<latency+256;++block){
                    process(*reopened,audio);
                    for(unsigned f=0;f<256;++f){
                        const double target=block*256+f<latency?0:expected;
                        if(std::abs(audio[f*2]-target)>=3e-7 || audio[f*2]!=audio[f*2+1]){
                            std::cerr<<"kind="<<kind<<" preparedIsolated="<<isolated<<" reopenedIsolated="<<remote<<" channel="<<channel<<" program="<<program<<" frame="<<block*256+f<<" latency="<<latency<<" actual="<<audio[f*2]<<" expected="<<target<<'\n';
                            throw std::runtime_error("Opaque preset/CC state or source-channel selection changed on reopen");
                        }
                    }
                }
                // A previous manual snapshot must not override the new program.
                check(!reopened->supportsMidiProgramChange(),"Preset selection falsely enabled historical program chase");
            }
            check(capturePluginState(*seed)==origin,"Preparing preset modified its source instance");++cases;
        }
        for(bool isolated:{false,true})for(bool ccAfter:{false,true}){
            // The opaque VST3 preset resets CC7. The final CC must be applied
            // after that reset, rather than coalesced with earlier messages.
            std::vector<PluginPresetControl> history{MidiCCMessage{2,7,17},MidiProgramMessage{2,1},
                MidiCCMessage{2,7,91},MidiProgramMessage{2,count-2},MidiProgramMessage{2,count-2}};
            if(ccAfter)history.emplace_back(MidiCCMessage{2,7,23});
            const auto prepared=preparePluginProgramHistory(path,48000,0,origin,history,isolated?std::filesystem::path(argv[1]):std::filesystem::path{});
            for(bool remote:{false,true}){
                auto reopened=remote?makeRemotePlugin(argv[1],path,48000,0,prepared.state):makePlugin(path,48000,0,prepared.state);
                reopened->setOfflineRender(true);
                const double selected2=count-2,selected11=kind==2?0:2;
                const double cc2=ccAfter?23./127:kind==2?.25+.5*selected2/(count-1):91./127;
                const double colour=kind==2?(.4*selected2/(count-1)+.02)*.007:0;
                const double expected=cc2*.1+81./127*.2+(selected2*3+selected11*12)/(count-1)*.001+colour;
                const auto latency=reopened->latencyFrames();
                for(unsigned block=0;block*256<latency+256;++block){
                    process(*reopened,audio);
                    for(unsigned f=0;f<256;++f){
                        const double target=block*256+f<latency?0:expected;
                        check(std::abs(audio[f*2]-target)<3e-7 && audio[f*2]==audio[f*2+1],"Ordered CC/Program history changed on reopen");
                    }
                }
            }
            check(capturePluginState(*seed)==origin,"History preparation modified source instance");++histories;
        }
        const auto baseline=preparePluginProgramHistory(path,48000,0,origin,{});
        check(!baseline.state.empty(),"Empty history lost source preset");
        for(bool remote:{false,true}){
            auto original=remote?makeRemotePlugin(argv[1],path,48000,0,origin):makePlugin(path,48000,0,origin);
            auto reopened=remote?makeRemotePlugin(argv[1],path,48000,0,baseline.state):makePlugin(path,48000,0,baseline.state);
            original->setOfflineRender(true);reopened->setOfflineRender(true);
            for(unsigned block=0;block<4;++block){
                std::array<float,512> reference{};process(*original,reference);process(*reopened,audio);
                for(unsigned i=0;i<audio.size();++i)check(std::abs(audio[i]-reference[i])<3e-7,"Empty history changed source preset audio");
            }
        }
        bool rejected=false;
        const PluginPresetControl invalid=MidiCCMessage{0,7,128};
        try{preparePluginProgramHistory(path,48000,0,origin,{&invalid,1});}catch(const std::exception &){rejected=true;}
        check(rejected,"Invalid history CC accepted");
        std::vector<PluginPresetControl> oversized(4097,MidiCCMessage{2,7,64});
        rejected=false;try{preparePluginProgramHistory(path,48000,0,origin,oversized);}catch(const std::exception &){rejected=true;}
        check(rejected,"Unbounded preset history accepted");
        if(kind){
            const PluginPresetControl unavailable=MidiCCMessage{2,1,64};
            for(bool isolated:{false,true}){
                rejected=false;try{preparePluginProgramHistory(path,48000,0,origin,{&unavailable,1},isolated?std::filesystem::path(argv[1]):std::filesystem::path{});}catch(const std::exception &){rejected=true;}
                check(rejected,"Unsupported controller silently omitted from history");
            }
        }
        rejected=false;try{preparePluginProgramPreset(path,48000,0,origin,{16,0});}catch(const std::exception &){rejected=true;}check(rejected,"Invalid source channel accepted");
        rejected=false;try{preparePluginProgramPreset(path,48000,0,origin,{0,count});}catch(const std::exception &){rejected=true;}check(rejected,"Unsupported program accepted");
        rejected=false;try{preparePluginProgramPreset(path,std::numeric_limits<double>::quiet_NaN(),0,origin,{0,0});}catch(const std::exception &){rejected=true;}check(rejected,"NaN sample rate accepted");
        check(capturePluginState(*seed)==origin,"Failed preparation changed origin");
    }
    std::cout<<"PASS "<<cases<<" native/isolated full program presets, "<<cases*2<<" actual reopen audio comparisons; "<<histories<<" ordered CC/Program histories, "<<histories*2<<" history reopen audio comparisons; independent controller resync, opaque DSP and changed/preserved CC state\n";return 0;
}catch(const std::exception &e){std::cerr<<e.what()<<'\n';return 1;}}
