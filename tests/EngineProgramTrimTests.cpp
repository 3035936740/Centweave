// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "engine/AudioEngine.h"
#include "plugins/PluginHost.h"
#include "core/Paths.h"
#include "../tools/RealtimeAllocationTrace.h"
#include <sndfile.h>
#include <algorithm>
#include <atomic>
#include <cmath>
#include <iostream>
#include <numbers>
#include <thread>
using namespace cw;
static void check(bool value,const char *message){if(!value)throw std::runtime_error(message);}
static void close(float actual,double expected,const char *phase,unsigned sourceCase,std::uint64_t frame,unsigned channel){
    if(!std::isfinite(actual) || std::abs(actual-expected)>3e-6){std::cerr<<"Trim PCM phase="<<phase<<" case="<<sourceCase<<" frame="<<frame<<" channel="<<channel<<" actual="<<actual<<" expected="<<expected<<'\n';throw std::runtime_error("Trimmed plugin source history or audible gate changed");}
}
static Document document(const std::filesystem::path &path,bool clap,unsigned placement,unsigned trim,bool plain){
    auto seed=makePlugin(path,48000,0,{});check(seed->sendMidiCC({2,7,127}),"Trim seed CC failed");
    std::thread init([&]{std::array<float,2> out{};seed->render(out.data(),1);seed->stopProcessing();});init.join();
    auto d=demoDocument();d.channels.resize(1);d.patterns.resize(1);d.clips.resize(1);d.bpm=120;d.tempo.clear();d.automation.clear();d.loopRange=false;d.masterGain=1;d.mixer.assign(3,MixerStrip{});
    auto &c=d.channels[0];c.kind=clap?"clap":"vst3";c.asset=pathToUtf8(path);c.preset=0;c.pluginState=capturePluginState(*seed);c.mixer=0;c.gain=1;c.pan=0;c.pluginOutputRoutes={1,2};
    auto &p=d.patterns[0];p.notes.clear();p.midiControls.clear();p.midiCaptureId.clear();
    for(unsigned i=0;i<2;++i){Note n;n.id="trim-note-"+std::to_string(i);n.channelId=c.id;n.midiChannel=2;n.velocity=1;n.pitch.value=i?440*std::exp2(32./1200):440;n.start=Beat(i?100:0,24000);n.duration=Beat(i?300:200,24000);p.notes.push_back(n);}
    MidiControlEvent e;e.id="trim-program";e.channelId=c.id;e.midiChannel=2;e.kind=MidiControlKind::ProgramChange;e.controller=clap?127:7;e.at=Beat(100,24000);p.midiControls.push_back(e);
    if(clap && trim==220){
        auto pedal=e;pedal.id="trim-pedal-on";pedal.kind=MidiControlKind::Controller;pedal.controller=64;pedal.value=127;pedal.at=Beat(50,24000);p.midiControls.insert(p.midiControls.begin(),pedal);
        pedal.id="trim-pedal-off";pedal.value=0;pedal.at=Beat(250,24000);p.midiControls.push_back(pedal);
    }
    if(plain)std::erase_if(p.midiControls,[](const auto &e){return e.kind==MidiControlKind::ProgramChange;});
    auto &clip=d.clips[0];clip.start=Beat(placement,24000);clip.length=Beat(8000,24000);clip.sourceOffset=Beat(trim,24000);clip.channelId.clear();clip.repeat=false;
    AutomationLane a;a.id="trim-gain";a.channelId=c.id;a.parameter=clap?"plugin:0":"plugin:1002";a.step=true;a.points={{"start",Beat{},.5},{"tail",Beat(placement+300-trim,24000),.75}};d.automation.push_back(a);return d;
}
static double wave(int t,bool clap,bool pedal=false,bool plain=false){
    if(t<0)return 0;const double gain=t<300?.5:.75;
    if(!clap && plain)return gain*(.1+(t<200?.01:0)+(t>=100 && t<400?.01:0));
    if(!clap)return (t<328?(.1+(t<200?.01:0))*gain:0)+(t>=100?(.1+(t<400?.01:0))*gain+.003:0);
    auto note=[&](int start,int end,double hz,double amplitude){if(t<start || t>=end+64)return 0.;return amplitude*gain*(t<end?1:(end+64-t)/64.)*std::sin(2*std::numbers::pi*hz*(t-start)/48000.+std::numbers::pi);};
    return note(0,pedal?250:200,440,.02)+note(100,400,440*std::exp2(32./1200),plain?.02:.06);
}
int main(int argc,char **argv){try{
    check(argc==5 || argc==6 || argc==7,"Application, multibus CLAP/VST3 and output directory required");const auto root=std::filesystem::absolute(argv[4]);std::filesystem::create_directories(root);unsigned samples=0,cycles=0,cases=0,caseIndex=0;
    const bool plain=argc==7;check(!plain || std::string_view(argv[6])=="plain","Unknown trim mode");
    const bool filtered=argc>=6 && std::string_view(argv[5])!="all";
    for(unsigned kind=0;kind<2;++kind)for(bool isolated:{false,true})for(bool offline:{false,true})for(unsigned placement:{0u,1000u})for(unsigned trim:{150u,220u,240u}){
        const auto current=caseIndex++;if(filtered && unsigned(std::stoul(argv[5]))!=current)continue;++cases;
        const auto worker=isolated?std::filesystem::path(argv[1]):std::filesystem::path{};auto d=document(std::filesystem::absolute(argv[2+kind]),kind==0,placement,trim,plain);const auto original=d;
        AudioEngine engine;engine.prepare(d,root,48000,offline,worker,1024);check(engine.renderInstrument(0)->usesPreparedProgramReceivers(),"Trim source was not independently prepared");const auto latency=engine.latencyFrames();
        std::exception_ptr error;
        auto expected=[&](std::int64_t frame,unsigned channel,bool loop){const auto local=frame-placement;if(local<0)return 0.;return Note::velocityPlaybackGain*wave(int(local)+int(trim),kind==0,trim==220,plain)*(kind?(loop?.5:.75):(channel?(loop?.875:.75):(loop?1.75:1.5)));};
        auto render=[&](unsigned start,unsigned count){
            std::thread audio([&]{try{std::array<float,512> out{};for(unsigned at=0;at<count;){const auto n=std::min(127u,count-at);engine.process(out.data(),n);check(!engine.takePluginProcessingError(),"Trim source processing failed");
                for(unsigned f=0;f<n;++f)for(unsigned c=0;c<2;++c){close(out[2*f+c],expected(std::int64_t(start+at+f)-latency,c,false),start?"seek":"linear",current,start+at+f,c);++samples;}
                at+=n;if(isolated && !offline)std::this_thread::sleep_for(std::chrono::milliseconds(3));}engine.stopProcessing();
            }catch(...){error=std::current_exception();engine.stopProcessing();}});audio.join();if(error)std::rethrow_exception(error);
        };
        render(0,placement+latency+1000);auto saved=d;engine.captureStates(saved);check(saved==original,"Trim replay changed the project or its initial preset");
        engine.seek(placement+70);render(placement+70,600);
        if(!offline && !placement && trim==150){
            constexpr unsigned loopStart=100,loopEnd=8000,period=loopEnd-loopStart;
            const auto loopFrame=[](std::int64_t elapsed){
                return elapsed<loopEnd?elapsed:loopStart+(elapsed-loopEnd)%period;
            };
            auto loop=d;loop.loopRange=true;loop.loopStart=Beat(loopStart,24000);loop.loopEnd=Beat(loopEnd,24000);engine.setLoop(true);engine.prepare(loop,root,48000,false,worker,1024);
            const auto loopLatency=engine.latencyFrames();
            std::atomic<bool> done=false;cw::probe::Allocations allocations;
            std::thread audio([&]{try{std::array<float,512> out{};
                for(unsigned elapsed=0;elapsed<loopEnd+8*period+loopLatency;elapsed+=127){
                    check(engine.position()==loopFrame(elapsed),"Trim loop transport drifted from the sample clock");
                    cw::probe::enter(&allocations);engine.process(out.data(),127);cw::probe::leave();check(!engine.takePluginProcessingError(),"Trim loop preparation failed");
                    for(unsigned f=0;f<127;++f){
                        const auto frame=loopFrame(elapsed+f);
                        // The outgoing receiver owns the latency window after
                        // the wrap, so apply latency before folding the clock.
                        const auto sourceFrame=loopFrame(std::int64_t(elapsed+f)-loopLatency);
                        if(frame==loopStart && elapsed+f>=loopEnd)++cycles;
                        for(unsigned c=0;c<2;++c){close(out[2*f+c],expected(sourceFrame,c,true),"loop",current,frame,c);++samples;}
                    }
                    std::this_thread::sleep_for(std::chrono::milliseconds(3));}engine.stopProcessing();
            }catch(...){cw::probe::leave();error=std::current_exception();engine.stopProcessing();}done=true;});
            while(!done.load()){engine.mainThreadTick();std::this_thread::sleep_for(std::chrono::milliseconds(1));}audio.join();if(error)std::rethrow_exception(error);
            check(!allocations.allocations && !allocations.deallocations,"Trim loop audio path allocated or destroyed C++ objects");
        }
        if(offline){const auto file=root/((plain?"plain-trim-":"trim-")+std::to_string(kind)+"-"+std::to_string(placement)+"-"+std::to_string(trim)+(isolated?"-isolated":"-native")+".wav");
            std::filesystem::remove(file); // Only this case's generated fixture; keep product overwrite protection.
            check(!exportWav(d,root,file,48000,nullptr,0,WavEncoding::Float32,false,-96,.25,nullptr,worker,(placement+50.)/24000,(placement+650.)/24000),"Trim WAV unexpectedly reached tail safety limit");
            SF_INFO info{};auto *handle=sf_wchar_open(file.c_str(),SFM_READ,&info);check(handle && info.frames==600,"Trim WAV range length changed");std::vector<float> pcm(1200);check(sf_readf_float(handle,pcm.data(),600)==600,"Trim WAV read failed");sf_close(handle);
            for(unsigned f=0;f<600;++f)for(unsigned c=0;c<2;++c){close(pcm[2*f+c],expected(placement+50+f,c,false),"export",current,placement+50+f+latency,c);++samples;}
        }
    }
    check(cases>0,"No selected trim case");
    std::cout<<(plain?"PASS trimmed plain engine: ":"PASS trimmed program engine: ")<<samples<<" independent interleaved samples, "<<cycles<<" loop handoffs, "<<cases<<" source cases; "<<(filtered?"selected trim subset":"CLAP/VST3 native/isolated realtime/offline, hidden source prehistory, late Clip gating, seek, preset preservation and WAV")<<"\n";return 0;
}catch(const std::exception &e){std::cerr<<e.what()<<'\n';return 1;}}
