// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "engine/AudioEngine.h"
#include "core/Paths.h"
#include "project/ProjectIO.h"
#include "plugins/PluginHost.h"
#include <array>
#include <chrono>
#include <cmath>
#include <iostream>
#include <thread>
using namespace cw;
static void check(bool ok,const char *message){if(!ok)throw std::runtime_error(message);}
int main(int argc,char **argv){try{
 check(argc==4 || argc==5,"Usage: hard-realtime plugin output worker [isolated]");
 const auto plugin=std::filesystem::absolute(pathFromUtf8(argv[1]));const auto output=std::filesystem::absolute(pathFromUtf8(argv[2]));
 const bool isolated=argc==5;const auto worker=isolated?std::filesystem::absolute(pathFromUtf8(argv[3])):std::filesystem::path{};
 Document d;d.masterGain=1;d.bpm=120;auto &c=d.channels[0];c.kind="clap";c.asset=pathToUtf8(plugin);d.clips[0].length=Beat(4);
 auto &p=d.patterns[0];p.notes.clear();p.midiControls.clear();p.pluginInputStates.clear();
 Note n{newId(),Beat{},Beat(4),Pitch{PitchBinding::AbsoluteHz,440},1,c.id};n.midiChannel=2;p.notes.push_back(n);
 p.midiControls.push_back({newId(),Beat{},c.id,2,7,127,false});
 AudioEngine engine;engine.prepare(d,plugin.parent_path(),48000,false,worker);
 auto verify=[&](AudioEngine &target,double expected){std::array<float,512> audio{};for(unsigned block=0;block<48;++block){target.process(audio.data(),256);
  check(!target.takePluginProcessingError(),"Hard-realtime playback processing failed");
  if(block>=32)for(float value:audio)check(std::abs(value-Note::velocityPlaybackGain*expected)<1e-7,"Hard-realtime CC/note audio changed");
  if(isolated)std::this_thread::sleep_for(std::chrono::milliseconds(6));
 }};
 verify(engine,.11);engine.seek(24000);verify(engine,.11);engine.seek(0);verify(engine,.11);engine.stopProcessing();
 std::filesystem::create_directories(output);const auto project=output/"hard-realtime.cwv";saveProject(d,project);const auto reopened=loadProject(project);check(reopened==d,"Hard-realtime project roundtrip changed data");
 AudioEngine restored;restored.prepare(reopened,plugin.parent_path(),48000,false,worker);verify(restored,.11);restored.stopProcessing();
 // A captured prefix is processed before the receiver changes owners. Its
 // volatile CC state must remain, without a subsequent render-mode switch.
 auto captured=d;captured.patterns[0].midiControls.clear();
 auto seed=makePlugin(plugin,48000,0,{});Pattern::PluginInputState input;input.channelId=c.id;input.sourceKind=c.kind;input.sourceAsset=c.asset;input.origin=capturePluginState(*seed);seed.reset();
 input.controls.push_back({Pattern::PluginInputControl::Kind::Controller,2,7,64});captured.patterns[0].pluginInputStates.push_back(input);
 engine.prepare(captured,plugin.parent_path(),48000,false,worker);verify(engine,.11*64/127);engine.seek(24000);verify(engine,.11*64/127);engine.stopProcessing();
 const auto wav=output/"unsupported-offline.wav";std::error_code error;std::filesystem::remove(wav,error);bool refused=false;
 try{exportWav(d,plugin.parent_path(),wav,48000,nullptr,0,WavEncoding::Float32,false,-100,.5,nullptr,worker);}
 catch(const std::exception &e){refused=std::string(e.what()).find("requires realtime")!=std::string::npos;}
 check(refused,"Offline export did not clearly reject hard-realtime plugin");check(!std::filesystem::exists(wav),"Rejected offline export left a final WAV");
 std::cout<<"PASS hard-realtime CLAP: actual engine CC playback, captured prefix, forward/backward seek, save/reopen, and explicit atomic offline-export rejection\n";return 0;
}catch(const std::exception &e){std::cerr<<e.what()<<'\n';return 1;}}
