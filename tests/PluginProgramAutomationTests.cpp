// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "engine/PluginProgramPosition.h"
#include "plugins/PluginHost.h"
#include "plugins/RemoteInstrument.h"
#include "core/Paths.h"
#include <algorithm>
#include <cmath>
#include <iostream>
#include <numbers>
#include <thread>
using namespace cw;
static void check(bool b,const char *m){if(!b)throw std::runtime_error(m);}
static Document document(const std::filesystem::path &path,const std::string &state,bool clap,bool step){
    auto d=demoDocument();d.channels.resize(1);d.patterns.resize(1);d.clips.resize(1);d.bpm=120;d.tempo.clear();d.automation.clear();d.loopRange=false;
    auto &c=d.channels[0];c.kind=clap?"clap":"vst3";c.asset=pathToUtf8(path);c.preset=0;c.pluginState=state;
    auto &p=d.patterns[0];p.notes.clear();p.midiControls.clear();p.midiCaptureId.clear();
    for(unsigned i=0;i<3;++i){Note n;n.id="automation-note-"+std::to_string(i);n.channelId=c.id;n.midiChannel=2;n.velocity=1;
        n.pitch.value=i==0?440:i==1?440*std::exp2(32./1200):431;n.start=Beat(i==0?0:i==1?100:300,24000);n.duration=Beat(400-(i==0?0:i==1?100:300),24000);p.notes.push_back(n);}
    MidiControlEvent program;program.id="automation-program";program.at=Beat(100,24000);program.channelId=c.id;program.midiChannel=2;program.kind=MidiControlKind::ProgramChange;program.controller=clap?127:7;p.midiControls.push_back(program);
    auto &clip=d.clips[0];clip.start=Beat{};clip.length=Beat(1600,24000);clip.sourceOffset=Beat{};clip.channelId.clear();clip.repeat=false;
    AutomationLane lane;lane.id="native-parameter";lane.channelId=c.id;lane.parameter=clap?"plugin:0":"plugin:1002";lane.step=step;
    lane.points={{"start",Beat{},.25},{"change",Beat(200,24000),.75}};d.automation.push_back(lane);return d;
}
int main(int argc,char **argv){try{
    check(argc==4,"Application, voice CLAP and MIDI VST3 fixtures required");unsigned frames=0,positions=0;
    {
        auto raw=makePlugin(argv[2],48000,0,{});raw->setParameter(0,1);std::exception_ptr error;
        std::thread audio([&]{try{
            check(raw->sendMidiCC({2,7,127}) && raw->setAutomationParameter(0,.25) && raw->noteOnMidiChannel(1,440,1,2) && raw->setAutomationParameter(0,.75) && raw->noteOnMidiChannel(2,440,.5,2),"Interleaved automation/notes rejected");
            std::array<float,512> out{};raw->render(out.data(),256);check(!raw->takeProcessingError(),"Interleaved automation processing failed");
            for(unsigned f=0;f<256;++f){const int n=int(f)-32;const double angle=2*std::numbers::pi*440*n/48000.;
                const double target=n<0?0:.02*.75*(std::sin(angle+1.5*std::numbers::pi)+.5*std::sin(angle+.5*std::numbers::pi));
                check(std::abs(out[2*f]-target)<2e-6 && out[2*f]==out[2*f+1],"Automation was coalesced across Note On or overwritten by pending GUI state");++frames;
            }raw->silence();raw->stopProcessing();
        }catch(...){error=std::current_exception();raw->stopProcessing();}});audio.join();if(error)std::rethrow_exception(error);
    }
    for(unsigned kind=0;kind<2;++kind)for(bool isolated:{false,true})for(bool step:{false,true}){
        const std::filesystem::path path=argv[2+kind];auto seed=makePlugin(path,48000,0,{});const MidiCCMessage cc{2,7,127};check(seed->sendMidiCC(cc),"Automation origin volume failed");
        std::thread init([&]{std::array<float,2> out{};seed->render(out.data(),1);seed->stopProcessing();});init.join();
        const auto originalState=capturePluginState(*seed);auto d=document(path,originalState,kind==0,step);const auto original=d;
        auto compiled=compilePlayback(d,48000);
        check(compiled.pluginAutomation.size()==1,"Automation fixture did not compile one source lane");
        constexpr std::size_t foreignLanes=128;
        constexpr std::uint32_t foreignParameter=1234567;
        auto otherTrack=compiled.pluginAutomation.front();
        otherTrack.channel=1;
        otherTrack.parameter=foreignParameter;
        compiled.pluginAutomation.insert(compiled.pluginAutomation.begin(),foreignLanes,otherTrack);
        auto mixerEffect=compiled.pluginAutomation[foreignLanes];
        mixerEffect.bus=0;
        mixerEffect.slot=0;
        mixerEffect.curve.points.front().value=.99;
        compiled.pluginAutomation.insert(compiled.pluginAutomation.end(),foreignLanes,mixerEffect);
        auto plan=std::make_shared<const RenderPlan>(std::move(compiled));const auto worker=isolated?std::filesystem::path(argv[1]):std::filesystem::path{};
        auto source=preparePluginProgramPosition(plan,0,d.channels[0],{},48000,0,worker,1024);const auto latency=source->latencyFrames();std::vector<float> golden(3200);
        check(source->instrument().supportsParameterAutomation(kind?1002:0),"Prepared epoch automation capability missing");
        check(!source->setAutomationRead(foreignParameter,false),"Another instrument's automation was bound to this source");
        if(kind){
            auto metadata=isolated?makeRemotePlugin(argv[1],path,48000,0,originalState):makePlugin(path,48000,0,originalState);
            const auto parameters=metadata->parameters();const auto selected=std::find_if(parameters.begin(),parameters.end(),[](const auto &p){return p.id==3002;});
            check(selected!=parameters.end() && selected->programSelector && !source->instrument().supportsParameterAutomation(3002),"VST3 program selector role was lost or exposed as ordinary epoch automation");
            auto unsafe=std::make_shared<RenderPlan>(*plan);unsafe->pluginAutomation[foreignLanes].parameter=3002;bool rejected=false;
            try{preparePluginProgramPosition(unsafe,0,d.channels[0],{},48000,0,worker,1024);}catch(const std::exception &e){rejected=std::string(e.what())=="Program position automation parameter is unavailable or selects a preset";}check(rejected,"Program-selector automation bypassed receiver lifecycle");
        }
        auto gain=[&](int t){if(t>=200)return .75;return step?.25:.25+.5*((t/32)*32)/200.;};
        std::exception_ptr error;std::thread render([&]{try{
            source->instrument().setPlaybackPreparation(true);unsigned at=0,chunk=0;const unsigned sizes[]{17,111,64,256,32,193};
            while(at<1600){const auto count=std::min(sizes[chunk++%6],1600-at);check(source->render(golden.data()+at*2,int(count)),"Automated forward source failed");
                for(unsigned f=0;f<count;++f){const int t=int(at+f)-int(latency);double expected=0;
                    if(kind==0 && t>=0 && t<464){const double env=t<400?1:(464-t)/64.,g=gain(t);
                        expected+=.02*g*env*std::sin(2*std::numbers::pi*440*t/48000.+2*std::numbers::pi*(1-gain(0)));
                        if(t>=100)expected+=.06*g*env*std::sin(2*std::numbers::pi*(440*std::exp2(32./1200))*(t-100)/48000.+2*std::numbers::pi*(1-gain(100)));
                        if(t>=300)expected+=.06*g*env*std::sin(2*std::numbers::pi*431*(t-300)/48000.+2*std::numbers::pi*(1-gain(300)));
                    }
                    // This fixture emits a constant parameter signal even with
                    // no held notes. The current epoch stays live until Clip end.
                    if(kind){if(t>=0 && t<464)expected+=(.1+(t<400?.01:0))*gain(t);if(t>=100)expected+=(.1+(t<400?.01:0)+(t>=300 && t<400?.01:0))*gain(t)+.003;}
                    if(std::abs(golden[(at+f)*2]-expected)>=2e-6 || golden[(at+f)*2]!=golden[(at+f)*2+1]){
                        std::cerr<<"kind="<<kind<<" isolated="<<isolated<<" step="<<step<<" frame="<<at+f<<" source="<<t<<" latency="<<latency<<" actual="<<golden[(at+f)*2]<<" expected="<<expected<<'\n';
                        check(false,"Step/ramp automation, activation parameter order, old voice/tail or PDC disagreed with independent audio");
                    }++frames;
                }at+=count;
            }source->stopProcessing();source->instrument().setPlaybackPreparation(false);
        }catch(...){error=std::current_exception();source->stopProcessing();}});render.join();if(error)std::rethrow_exception(error);
        for(std::uint64_t start:{0u,99u,100u,201u,1107u,1301u}){
            auto positioned=preparePluginProgramPosition(plan,0,d.channels[0],{},48000,start,worker,1024);std::thread continued([&]{try{
                std::array<float,512> out{};unsigned at=unsigned(start);while(at<1600 && at<start+512){const auto count=unsigned(std::min<std::uint64_t>({73,1600-at,start+512-at}));
                    check(positioned->render(out.data(),int(count)),"Automated position continuation failed");for(unsigned i=0;i<count*2;++i)check(std::abs(out[i]-golden[at*2+i])<2e-6,"Automated position changed held value, phase or envelope");
                    at+=count;if(isolated)std::this_thread::sleep_for(std::chrono::milliseconds(3));
                }positioned->stopProcessing();
            }catch(...){error=std::current_exception();positioned->stopProcessing();}});continued.join();if(error)std::rethrow_exception(error);++positions;
        }
        check(d==original && capturePluginState(*seed)==originalState,"Playback automation changed project origin");
    }
    std::cout<<"PASS preset automation: "<<frames<<" independently calibrated stereo frames, "<<positions<<" native/isolated CLAP/VST3 positions; step/ramp, pre-attack/new epoch values, old voices/tails, selector roles and unchanged origin\n";return 0;
}catch(const std::exception &e){std::cerr<<e.what()<<'\n';return 1;}}
