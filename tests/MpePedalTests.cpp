// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "plugins/LivePluginProgramInput.h"
#include "plugins/PluginInputContinuation.h"
#include "plugins/PluginHost.h"
#include "plugins/PluginRenderPipeline.h"
#include "plugins/RemoteInstrument.h"
#include "plugins/PluginProgramPreset.h"
#include "plugins/PreparedProgramInstrument.h"
#include "engine/AudioEngine.h"
#include "engine/ProgramClipReplayPlan.h"
#include "project/ProjectIO.h"
#include "instruments/sampler/SampleAsset.h"
#include "core/Paths.h"
#include "core/MidiTakeRecorder.h"
#include "platform/Process.h"
#ifdef _WIN32
#include "platform/MiniaudioBackend.h"
#endif
#include "../tools/RealtimeAllocationTrace.h"
#include <cmath>
#include <cstring>
#include <charconv>
#include <chrono>
#include <iostream>
#include <numbers>
#include <limits>
#include <thread>
#ifdef _WIN32
#define NOMINMAX
#include <windows.h>
#include <clap/clap.h>
#endif
using namespace cw;
static void check(bool v,const char *message){if(!v)throw std::runtime_error(message);}
static double toneLevel(std::span<const float> audio,double hz){
 double ss=0,sc=0,cc=0,sy=0,cy=0;const auto frames=audio.size()/2;check(frames>=4096,"Short zone audio oracle");
 for(unsigned i=0;i<4096;++i){const auto phase=2*std::numbers::pi*hz*i/48000,s=std::sin(phase),c=std::cos(phase);const double y=audio[(frames-4096+i)*2];ss+=s*s;sc+=s*c;cc+=c*c;sy+=s*y;cy+=c*y;}
 const auto determinant=ss*cc-sc*sc;return std::hypot((sy*cc-cy*sc)/determinant,(cy*ss-sy*sc)/determinant);
}
static std::array<double,2> twoToneLevels(std::span<const float> audio,double first,double second){
 double m[4][5]{};const double hz[]{first,second};const auto frames=audio.size()/2;
 for(unsigned i=0;i<4096;++i){double v[4];for(unsigned k=0;k<2;++k){const auto phase=2*std::numbers::pi*hz[k]*i/48000;v[2*k]=std::sin(phase);v[2*k+1]=std::cos(phase);}for(unsigned a=0;a<4;++a){for(unsigned b=0;b<4;++b)m[a][b]+=v[a]*v[b];m[a][4]+=v[a]*audio[(frames-4096+i)*2];}}
 for(unsigned k=0;k<4;++k){unsigned pivot=k;for(unsigned j=k+1;j<4;++j)if(std::abs(m[j][k])>std::abs(m[pivot][k]))pivot=j;for(unsigned j=0;j<5;++j)std::swap(m[k][j],m[pivot][j]);const auto d=m[k][k];check(std::abs(d)>1e-8,"Singular master pitch spectrum");for(unsigned j=k;j<5;++j)m[k][j]/=d;for(unsigned a=0;a<4;++a)if(a!=k){const auto scale=m[a][k];for(unsigned j=k;j<5;++j)m[a][j]-=scale*m[k][j];}}
 return {std::hypot(m[0][4],m[1][4]),std::hypot(m[2][4],m[3][4])};
}
static std::array<double,3> threeToneLevels(std::span<const float> audio,std::array<double,3> hz,
                                            unsigned channel=0,unsigned windowFrames=4096,bool taper=false){
 double m[6][7]{};const auto frames=audio.size()/2;
 check(windowFrames>1 && windowFrames<=frames,"Invalid spectrum measurement window");
 for(unsigned i=0;i<windowFrames;++i){
  double v[6];for(unsigned k=0;k<3;++k){const auto phase=2*std::numbers::pi*hz[k]*i/48000;v[k*2]=std::sin(phase);v[k*2+1]=std::cos(phase);}
  const auto weight=taper?.5-.5*std::cos(2*std::numbers::pi*i/(windowFrames-1)):1.;
  const auto sample=audio[(frames-windowFrames+i)*2+channel];
  for(unsigned a=0;a<6;++a){for(unsigned b=0;b<6;++b)m[a][b]+=v[a]*v[b]*weight;m[a][6]+=v[a]*sample*weight;}
 }
 for(unsigned k=0;k<6;++k){unsigned pivot=k;for(unsigned j=k+1;j<6;++j)if(std::abs(m[j][k])>std::abs(m[pivot][k]))pivot=j;for(unsigned j=0;j<7;++j)std::swap(m[k][j],m[pivot][j]);const auto d=m[k][k];check(std::abs(d)>1e-8,"Singular input master spectrum");for(unsigned j=k;j<7;++j)m[k][j]/=d;for(unsigned a=0;a<6;++a)if(a!=k){const auto scale=m[a][k];for(unsigned j=k;j<7;++j)m[a][j]-=scale*m[k][j];}}
 return {std::hypot(m[0][6],m[1][6]),std::hypot(m[2][6],m[3][6]),std::hypot(m[4][6],m[5][6])};
}
static int inputMasterCases(const std::filesystem::path &host,const std::filesystem::path &path){
 for(bool isolated:{false,true})for(bool upper:{false,true}){
  auto seed=makePlugin(path,48000,0,{});check(seed->configureMpeOutput({!upper,7,24}),"Input master output config failed");
  Document doc;doc.patterns[0].notes.clear();doc.patterns[0].midiControls.clear();doc.automation.clear();doc.masterGain=1;doc.channels[0].kind="clap";doc.channels[0].asset=pathToUtf8(path);doc.channels[0].pluginState=capturePluginState(*seed);doc.channels[0].gain=1;doc.channels[0].mixer=0;doc.mixer[0].gain=1;
  auto engine=std::make_unique<AudioEngine>();engine->prepare(doc,path.parent_path(),48000,true,isolated?host:std::filesystem::path{});engine->setAuditionOnly(true);
  const unsigned manager=upper?15:0,member=upper?14:1,foreign=upper?1:14;
  std::array<double,128> keys{};keys[69]=431;keys[70]=445;keys[72]=660;
  MidiPerformance startup;check(!startup.pedalState(member).has_value(),"Unseen pedal treated as an explicit release");
  for(auto m:{MidiMessage{176|manager,101,0},MidiMessage{176|manager,100,6},MidiMessage{176|manager,6,7},MidiMessage{176|manager,64,127},MidiMessage{176|manager,66,127}})startup.dispatch(m,[](MidiAction){});
  check(startup.pedalState(member)==true && startup.pedalState(member,true)==true && !startup.pedalState(foreign).has_value(),"Initial pedal state did not follow input zone scope");
  auto reset=startup;reset.dispatch({176|manager,121,0},[](MidiAction){});check(reset.pedalState(member)==false && reset.pedalState(member,true)==false,"Reset lost explicit pedal-up state");reset.resetInput([](MidiAction){});check(!reset.pedalState(member).has_value() && !reset.pedalState(member,true).has_value(),"New input device inherited stale pedal ownership");
  engine->configureMidiInput(0,keys,startup,0);
  std::uint64_t frame=0;
  auto send=[&](unsigned status,unsigned a,unsigned b=0){check(engine->enqueueMidiInput({status|(a<<8)|(b<<16),0,100000000000ull+std::uint64_t(std::llround(frame*1e9/48000))}),"Input master driver enqueue failed");};
  probe::Allocations trace;
  auto render=[&]{std::vector<float> audio(8192*2);for(unsigned at=0;at<8192;at+=128){const auto clock=100000000000ull+std::uint64_t(std::llround(frame*1e9/48000));probe::enter(&trace);engine->processInputAt(nullptr,0,audio.data()+at*2,128,clock);probe::leave();check(!engine->takePluginProcessingError() && !engine->takeMidiInputFailure(),"Actual engine MPE input failed");frame+=128;}engine->stopProcessing();engine->mainThreadTick();return audio;};
  auto quantized=[](double hz){const auto midi=69+12*std::log2(hz/440);const auto key=std::lround(midi);return 440*std::exp2((key-69+std::lround((midi-key)*8192/24)*24./8192)/12);};
  const double oldHz=quantized(431),newHz=quantized(445),foreignHz=quantized(660),up=std::exp2(1./12),down=1/up;
  send(176|manager,101,0);send(176|manager,100,6);send(176|manager,6,7);send(144|member,69,127);send(144|foreign,72,127);
  auto values=threeToneLevels(render(),{oldHz,newHz,foreignHz});const auto amplitude=values[0];check(amplitude>.01 && values[1]<1e-6 && std::abs(values[2]-amplitude)<1e-6,"Input master baseline voices differ");
  send(176|member,0,1);send(176|member,32,2);send(192|member,5);
  values=threeToneLevels(render(),{oldHz,newHz,foreignHz});
  const auto patchStatus=engine->liveProgramInputStatus();
  check(patchStatus && !patchStatus->preparing && !patchStatus->delayFrames &&
        std::abs(values[0]-amplitude)<1e-6 && values[1]<1e-6 && std::abs(values[2]-amplitude)<1e-6,
        "Poly-mode member patch selection changed audio or started a Program transition");
  send(176|manager,66,127);send(128|member,69);values=threeToneLevels(render(),{oldHz,newHz,foreignHz});check(std::abs(values[0]-amplitude)<1e-6 && std::abs(values[2]-amplitude)<1e-6,"Pedal held before route setup was not inherited by the SDK");
  send(176|manager,64,127);send(128|member,69);send(144|member,70,127);values=threeToneLevels(render(),{oldHz,newHz,foreignHz});for(auto value:values)check(std::abs(value-amplitude)<1e-6,"Physical release lost pedal tail or new member");
  send(224|manager,0,96);values=threeToneLevels(render(),{oldHz*up,newHz*up,foreignHz});for(auto value:values)check(std::abs(value-amplitude)<1e-6,"Input master doubled Hz, missed old tail or changed foreign source");
  constexpr double memberCents=22*4800./8192;const auto moved=quantized(445*std::exp2(memberCents/1200));send(224|member,22,64);values=threeToneLevels(render(),{oldHz*up,moved*up,foreignHz});for(auto value:values)check(std::abs(value-amplitude)<1e-6,"Input member bend changed released voice or was double counted");
  send(224|manager,0,32);values=threeToneLevels(render(),{oldHz*down,moved*down,foreignHz});for(auto value:values)check(std::abs(value-amplitude)<1e-6,"Input negative master missed a voice or changed foreign source");
  send(128|member,70);send(176|manager,64,0);values=threeToneLevels(render(),{oldHz*down,moved*down,foreignHz});check(values[0]<1e-6 && values[1]<1e-6 && std::abs(values[2]-amplitude)<1e-6,"Input pedal release left a stuck member or stopped foreign source");
  send(176|foreign,64,127);send(128|foreign,72);send(224|foreign,0,96);
  const auto foreignKey=std::lround(69+12*std::log2(660./440));const auto foreignBend=std::lround((69+12*std::log2(660*up/440)-foreignKey)*8192/24);const auto foreignMoved=440*std::exp2((foreignKey-69+foreignBend*24./8192)/12);
  check(std::abs(toneLevel(render(),foreignMoved)-amplitude)<1e-6,"Ordinary MIDI pedal-held channel lost channel-wide pitch bend");send(176|foreign,64,0);send(224|foreign,0,64);render();
  const auto snapshot=engine->capturePluginInputContinuation(0);check(snapshot.masterPitch[member]==-100 && snapshot.masterPitch[foreign]==0 && snapshot.pedals && !snapshot.pedals->damper[member],"Continuation lost runtime master/pedal state");
  engine->primePluginInputContinuation(0,snapshot);MidiPerformance performance;
  for(auto m:{MidiMessage{176|manager,101,0},MidiMessage{176|manager,100,6},MidiMessage{176|manager,6,7},MidiMessage{224|manager,0,32},MidiMessage{224|member,22,64}})performance.dispatch(m,[](MidiAction){});
  performance.dispatch({176|(upper?8u:1u),126,7},[](MidiAction){});
  engine->configureMidiInput(0,keys,performance,0);send(144|member,70,127);check(std::abs(toneLevel(render(),moved*down)-amplitude)<1e-6,"Continuation resumed with wrong master decomposition");
  const auto requestFrame=frame;send(176|manager,64,127);send(192|member,5);send(128|member,70);send(144|member,69,127);send(224|manager,0,96);auto programAudio=render();
  const auto deadline=std::chrono::steady_clock::now()+std::chrono::seconds(30);
  while(engine->liveProgramInputStatus()->preparing){check(std::chrono::steady_clock::now()<deadline,"Master-bearing Program preparation timed out");programAudio=render();}
  while(frame<requestFrame+engine->liveProgramInputStatus()->delayFrames+8192)programAudio=render();
  const auto replacement=quantized(431*std::exp2(memberCents/1200));auto pair=twoToneLevels(programAudio,moved*up,replacement*up);check(std::abs(pair[0]-amplitude)<1e-6 && std::abs(pair[1]-amplitude)<1e-6,"Pending Program lost manager pitch, physical pedal or source tails");
  const auto releaseFrame=frame;send(128|member,69);send(224|manager,0,32);programAudio=render();while(frame<releaseFrame+engine->liveProgramInputStatus()->delayFrames+8192)programAudio=render();pair=twoToneLevels(programAudio,moved*down,replacement*down);check(std::abs(pair[0]-amplitude)<1e-6 && std::abs(pair[1]-amplitude)<1e-6,"Program's released tail did not receive manager pitch");
  const auto upFrame=frame,upDelay=engine->liveProgramInputStatus()->delayFrames;send(176|manager,64,0);auto programEnded=render();while(frame<upFrame+upDelay+8192)programEnded=render();for(float sample:std::span(programEnded).last(4096))check(std::abs(sample)<1e-8,"Program pedal-up left a source tail stuck");
  const auto idleFrame=frame,idleDelay=engine->liveProgramInputStatus()->delayFrames;send(176|manager,66,0);render();while(frame<idleFrame+idleDelay+8192)render();check(engine->liveProgramInputStatus()->delayFrames==0,"Released input performance did not catch up before GUI preview");
  send(224|manager,0,64);
  send(144|member,69,127);render();
  send(176|manager,66,127);send(176|member,66,0);send(128|member,69);
  check(std::abs(toneLevel(render(),quantized(431*std::exp2(memberCents/1200)))-amplitude)<1e-6,
        "Input member cleared the manager's sostenuto gate");
  send(176|manager,66,0);
  const auto sostenutoEnded=render();
  for(float sample:std::span(sostenutoEnded).last(4096))check(std::abs(sample)<1e-8,"Manager sostenuto release left a stuck member");
  check(engine->previewMidiPedal(0,member,64,127) && engine->previewMpeMasterPitch(0,member,100) && engine->previewNote(123,0,431*up,1,true,member) && engine->previewPitch(123,0,431*up),"GUI fallback MPE preview enqueue failed");const auto guiAudio=render();const auto guiLevel=toneLevel(guiAudio,oldHz*up);if(std::abs(guiLevel-amplitude)>=1e-6)std::cerr<<"GUI_PEDAL observed="<<guiLevel<<" expected="<<amplitude<<" isolated="<<isolated<<" upper="<<upper<<"\n";check(std::abs(guiLevel-amplitude)<1e-6,"GUI fallback double counted master pitch");
  check(engine->previewMidiPhysicalRelease(123,0) && engine->previewMpeMasterPitch(0,member,-100),"GUI physical release/master enqueue failed");check(std::abs(toneLevel(render(),oldHz*down)-amplitude)<1e-6,"GUI fallback lost released MPE tail");
  check(engine->previewNote(123,0,431,0,false) && engine->previewMidiPedal(0,member,64,0),"GUI final release enqueue failed");const auto ended=render();for(float sample:std::span(ended).last(4096))check(std::abs(sample)<1e-8,"GUI fallback MPE tail stuck after pedal-up");
  const auto removed=upper?8u:7u;
  const auto zoneCheck=[&](bool keptSound,bool removedSound,const char *message){
   const auto levels=threeToneLevels(render(),{oldHz,newHz,foreignHz});
   if(std::abs(levels[0]-(keptSound?amplitude:0))>=1e-6 || std::abs(levels[1]-(removedSound?amplitude:0))>=1e-6 ||
      std::abs(levels[2]-amplitude)>=1e-6){
    std::cerr<<"ZONE_PEDALS upper="<<upper<<" isolated="<<isolated<<" kept="<<levels[0]<<" removed="<<levels[1]<<" outside="<<levels[2]<<"\n";
    check(false,message);
   }
  };
  send(224|manager,0,96);send(224|manager,0,64);send(224|member,0,64);
  send(144|member,69,127);send(144|removed,70,127);send(144|foreign,72,127);
  zoneCheck(true,true,"Zone resize baseline did not start three notes");
  for(unsigned controller:{124u,125u}){
   send(176|manager,controller,0);send(176|member,controller,0);
   zoneCheck(true,true,"MPE Omni message stopped or rerouted a sounding note");
  }
  const auto nonBasic=upper?member:removed;
  for(unsigned controller:{126u,127u}){
   const auto value=controller==126?7u:0u;
   send(176|manager,controller,value);send(176|nonBasic,controller,value);
   zoneCheck(true,true,"Wrong-channel MPE mode command stopped or rerouted a sounding note");
  }
  send(176|(upper?removed:member),127,0);
  zoneCheck(false,false,"Basic-channel mode release did not stay within its zone");
  send(144|member,69,127);send(144|removed,70,127);
  zoneCheck(true,true,"Could not retrigger the MPE members after Basic-channel release");
  send(176|manager,64,127);send(176|manager,66,127);send(128|member,69);send(128|removed,70);
  zoneCheck(true,true,"Zone resize baseline did not hold both member notes");
  send(176|member,121,0);
  zoneCheck(true,true,"Member Reset All Controllers released a zone-owned tail");
  send(176|member,120,0);
  zoneCheck(true,true,"Member All Sound Off released a zone-owned tail");
  send(176|manager,101,0);send(176|manager,100,6);send(176|manager,6,1);
  zoneCheck(true,false,"Shrinking the input zone left a stuck tail or released an unchanged channel");
  send(176|manager,6,7);send(144|removed,70,127);send(128|removed,70);
  zoneCheck(true,true,"Rejoining member did not inherit the depressed sustain");
  send(176|manager,64,0);
  zoneCheck(true,false,"Rejoining member incorrectly inherited an old sostenuto capture");
  send(176|manager,6,0);
  zoneCheck(false,false,"Closing the input zone left the old sostenuto tail");
  send(144|member,69,127);send(128|member,69);
  zoneCheck(false,false,"Former member inherited the removed zone pedal");
  send(176|manager,6,7);send(144|member,69,127);send(144|removed,70,127);
  send(176|manager,64,127);send(128|member,69);
  zoneCheck(true,true,"All Sound Off baseline lost the pedal tail or held key");
  send(176|manager,120,0);
  zoneCheck(false,false,"Manager All Sound Off did not clear its zone or changed a foreign channel");
  send(176|foreign,120,0);
  const auto cleared=render();
  for(float sample:std::span(cleared).last(4096))check(std::abs(sample)<1e-8,"Ordinary channel All Sound Off was not delivered");
  check(!trace.allocations && !trace.deallocations,"MPE actual input/render allocated or reclaimed host C++ objects");
 }
 std::cout<<"PASS actual driver/GUI input MPE master/member split, pedal member reuse, foreign source, continuation; native/isolated and both input zones; host callback new/delete=0\n";return 0;
}
static int inputExpressionCases(const std::filesystem::path &host,const std::filesystem::path &path){
 for(bool isolated:{false,true})for(bool upper:{false,true}){
  auto seed=makePlugin(path,48000,0,{});check(seed->configureMpeOutput({!upper,7,24}),"Expression output zone setup failed");
  Document doc;doc.patterns[0].notes.clear();doc.patterns[0].midiControls.clear();doc.automation.clear();doc.masterGain=1;doc.channels[0].kind="clap";doc.channels[0].asset=pathToUtf8(path);doc.channels[0].pluginState=capturePluginState(*seed);doc.channels[0].gain=1;doc.channels[0].mixer=0;doc.mixer[0].gain=1;
  auto engine=std::make_unique<AudioEngine>();engine->prepare(doc,path.parent_path(),48000,true,isolated?host:std::filesystem::path{});engine->setAuditionOnly(true);
  const unsigned manager=upper?15:0,member=upper?14:1,foreign=upper?1:14;
  std::array<double,128> keys{};keys[69]=431;keys[70]=445;keys[71]=567;keys[72]=660;
  MidiPerformance startup;
  for(auto m:{MidiMessage{176|manager,101,0},MidiMessage{176|manager,100,6},MidiMessage{176|manager,6,7},MidiMessage{176|(upper?8u:1u),126,7},MidiMessage{208|manager,40,0},MidiMessage{176|manager,74,71}})startup.dispatch(m,[](MidiAction){});
  check(startup.masterExpression(member,false)==40./127 && startup.masterExpression(member,true)==71./127 && !startup.masterExpression(foreign,false),"Interpreter manager expression source lookup wrong");
  engine->configureMidiInput(0,keys,startup,0);std::uint64_t frame=0;probe::Allocations trace;
  auto send=[&](unsigned status,unsigned a,unsigned b=0){check(engine->enqueueMidiInput({status|(a<<8)|(b<<16),0,100000000000ull+std::uint64_t(std::llround(frame*1e9/48000))}),"Manager expression driver enqueue failed");};
  auto render=[&]{std::vector<float> audio(8192*2);for(unsigned at=0;at<8192;at+=128){probe::enter(&trace);engine->processInputAt(nullptr,0,audio.data()+at*2,128,100000000000ull+std::uint64_t(std::llround(frame*1e9/48000)));probe::leave();check(!engine->takePluginProcessingError() && !engine->takeMidiInputFailure(),"Actual expression input failed");frame+=128;}engine->stopProcessing();engine->mainThreadTick();return audio;};
  auto quantized=[](double hz){const auto midi=69+12*std::log2(hz/440);const auto key=std::lround(midi);return 440*std::exp2((key-69+std::lround((midi-key)*8192/24)*24./8192)/12);};
  auto level=[](unsigned pressure,unsigned brightness,unsigned masterPressure,unsigned masterBrightness){return .1*(1+std::max(pressure,masterPressure)/127.+std::clamp((int(brightness)+int(masterBrightness)-64)/127.,0.,1.));};
  const double oldHz=quantized(431),newHz=quantized(445),thirdHz=quantized(567),foreignHz=quantized(660),foreignLevel=.1*(1+64./127);
  auto verify=[&](const std::vector<float> &pcm,std::array<double,3> hz,std::array<double,3> expected){for(auto &level:expected)level*=Note::velocityPlaybackGain;const auto actual=threeToneLevels(pcm,hz);for(unsigned i=0;i<3;++i){if(std::abs(actual[i]-expected[i])>=1e-6)std::cerr<<"EXPRESSION upper="<<upper<<" isolated="<<isolated<<" index="<<i<<" actual="<<actual[i]<<" expected="<<expected[i]<<"\n";check(std::abs(actual[i]-expected[i])<1e-6,"Input manager/member expression audio differs from independent oracle");}};
  send(144|member,69,127);send(208|member,32);send(176|member,74,25);send(144|foreign,72,127);
  verify(render(),{oldHz,newHz,foreignHz},{level(32,25,40,71),0,foreignLevel});
  send(176|manager,64,127);send(176|member,64,0);send(128|member,69);send(144|member,70,127);send(208|member,93);send(176|member,74,90);
  verify(render(),{oldHz,newHz,foreignHz},{level(32,25,40,71),level(93,90,40,71),foreignLevel});
  send(208|manager,96);send(176|manager,74,100);
  verify(render(),{oldHz,newHz,foreignHz},{level(32,25,96,100),level(93,90,96,100),foreignLevel});
  send(208|member,12);send(176|member,74,10);
  verify(render(),{oldHz,newHz,foreignHz},{level(32,25,96,100),level(12,10,96,100),foreignLevel});
  send(128|foreign,72);send(192|member,5);send(128|member,70);send(144|member,71,127);send(208|manager,64);send(176|manager,74,40);
  const auto requested=frame;auto audio=render();const auto deadline=std::chrono::steady_clock::now()+std::chrono::seconds(30);
  while(engine->liveProgramInputStatus()->preparing){check(std::chrono::steady_clock::now()<deadline,"Expression-bearing Program preparation timed out");audio=render();}
  while(frame<requested+engine->liveProgramInputStatus()->delayFrames+8192)audio=render();
  verify(audio,{oldHz,newHz,thirdHz},{level(32,25,64,40),level(12,10,64,40),level(12,10,64,40)});
  send(128|member,71);send(208|manager,127);send(176|manager,74,127);const auto changed=frame;audio=render();
  while(frame<changed+engine->liveProgramInputStatus()->delayFrames+8192)audio=render();
  verify(audio,{oldHz,newHz,thirdHz},{level(32,25,127,127),level(12,10,127,127),level(12,10,127,127)});
  const auto snapshot=engine->capturePluginInputContinuation(0);check(snapshot.masterPressure[member]==1 && snapshot.masterBrightness[member]==1 && !snapshot.masterPressure[foreign],"Continuation lost manager expression or leaked to foreign source");
  engine->primePluginInputContinuation(0,snapshot);MidiPerformance performance;
  for(auto m:{MidiMessage{176|manager,101,0},MidiMessage{176|manager,100,6},MidiMessage{176|manager,6,7},MidiMessage{208|manager,127,0},MidiMessage{176|manager,74,127},MidiMessage{176|manager,64,127}})performance.dispatch(m,[](MidiAction){});
  engine->configureMidiInput(0,keys,performance,0);send(144|member,69,127);
  verify(render(),{oldHz,newHz,thirdHz},{level(0,64,127,127),0,0});
  send(128|member,69);send(176|manager,64,0);const auto released=frame;audio=render();while(frame<released+engine->liveProgramInputStatus()->delayFrames+8192)audio=render();for(float sample:std::span(audio).last(4096))check(std::abs(sample)<1e-8,"Expression continuation left pedal tail stuck");
  check(engine->previewMpeMasterExpression(0,member,64./127,false) && engine->previewMpeMasterExpression(0,member,64./127,true) && engine->previewMidiPedal(0,member,64,127) && engine->previewNote(123,0,431,1,true,member) && engine->previewExpression(123,0,64./127,false,0,32./127) && engine->previewExpression(123,0,25./127,true,0,25./127),"GUI manager/member preview rejected");
  verify(render(),{oldHz,newHz,thirdHz},{level(32,25,64,64),0,0});
  check(engine->previewMidiPhysicalRelease(123,0) && engine->previewMpeMasterExpression(0,member,1,false) && engine->previewMpeMasterExpression(0,member,1,true),"GUI released manager expression rejected");
  verify(render(),{oldHz,newHz,thirdHz},{level(32,25,127,127),0,0});
  check(engine->previewNote(123,0,431,0,false) && engine->previewMidiPedal(0,member,64,0),"GUI expression pedal release rejected");render();
  // Use the same incoming key for manager and member, with distinct audio
  // frequencies. Keep the member under the pedal while sending key pressure.
  send(208|manager,0);send(176|manager,74,64);
  send(208|member,0);send(176|member,74,64);
  send(144|manager,69,127);
  constexpr unsigned bend=212;
  send(224|member,bend&127,64+(bend>>7));
  send(144|member,69,127);send(144|foreign,72,127);
  const auto sameKeyMember=quantized(431*std::exp2(bend*48./(8192*12)));
  const auto plainLevel=level(0,64,0,64);
  verify(render(),{oldHz,sameKeyMember,foreignHz},{plainLevel,plainLevel,foreignLevel});
  send(160|manager,69,100);
  verify(render(),{oldHz,sameKeyMember,foreignHz},{level(100,64,0,64),plainLevel,foreignLevel});
  send(176|manager,64,127);send(128|member,69);send(160|manager,69,90);
  verify(render(),{oldHz,sameKeyMember,foreignHz},{level(90,64,0,64),plainLevel,foreignLevel});
  send(160|member,69,110);
  verify(render(),{oldHz,sameKeyMember,foreignHz},{level(90,64,0,64),plainLevel,foreignLevel});
  send(208|manager,40);
  verify(render(),{oldHz,sameKeyMember,foreignHz},{level(40,64,40,64),level(0,64,40,64),foreignLevel});
  send(176|manager,64,0);send(128|manager,69);send(128|foreign,72);
  const auto clean=render();
  for(float sample:std::span(clean).last(4096))check(std::abs(sample)<1e-8,"Key pressure test left a stuck voice");
  std::cout<<"PASS key pressure same key, manager only; channel pressure still reaches member tail"
           <<" upper="<<upper<<" isolated="<<isolated<<"\n";
  check(!trace.allocations && !trace.deallocations,"Manager expression input/render allocated or reclaimed host C++ objects");
  std::cout<<"PASS actual driver/GUI manager pressure/brightness upper="<<upper<<" isolated="<<isolated<<": frozen member reuse, foreign isolation, Program wait/tails, continuation; callback new/delete=0\n";
 }
 return 0;
}
static void preparedMasterCases(const std::filesystem::path &host,const std::filesystem::path &path){
 for(bool isolated:{false,true})for(bool upper:{false,true}){
  const MidiControlAddress addresses[]{{9,2},{9,2},{9,3},{10,2},{9,2}};
  std::array<IInstrument *,5> raw{};std::vector<PreparedProgramInstrument::Receiver> receivers;
  for(unsigned i=0;i<5;++i){
   auto source=isolated?makeRemotePlugin(host,path,48000,0,{}):makePlugin(path,48000,0,{});source->setOfflineRender(true);
   check(source->configureMpeOutput({upper,7,24}) && source->configureProjectMidiSource(addresses[i].channel),"Prepared master receiver configuration failed");raw[i]=source.get();
   receivers.push_back({i+1,addresses[i],i==1?std::optional<unsigned>{7}:i==4?std::optional<unsigned>{8}:std::nullopt,i==0?512u:UINT64_MAX,std::move(source)});
  }
  auto source=std::make_unique<PreparedProgramInstrument>(std::move(receivers));
  check(source->supportsContextMpeMasterPitch({9,2}) && !source->supportsContextMpeMasterPitch({11,2}) && !source->supportsContextMpeMasterPitch({0,2}),"Prepared master source capability differs");
  check(source->restoreMidiProgramReceiverState({9,2},{},1) && source->restoreMidiProgramReceiverState({9,3},{},3) && source->restoreMidiProgramReceiverState({10,2},{},4),"Prepared master baseline activation failed");
  check(source->controlChange({9,2},64,127),"Prepared master pedal setup failed");
  check(source->startMidiNoteInProgramReceiver(1,11,431,1,{},addresses[0]) && source->startMidiNoteInProgramReceiver(3,31,660,1,{},addresses[2]) && source->startMidiNoteInProgramReceiver(4,41,880,1,{},addresses[3]),"Prepared master baseline notes failed");
  probe::Allocations trace;std::uint64_t frame=0;std::array<bool,5> active{true,false,true,true,false};
  auto render=[&]{std::array<std::vector<float>,5> output;for(auto &audio:output)audio.resize(8192*2);std::array<float,512> sum{};
   for(unsigned at=0;at<8192;at+=256){source->setEventProjectFrame(frame);probe::enter(&trace);source->render(sum.data(),256);probe::leave();check(!source->takeProcessingError(),"Prepared master group failed rendering");for(unsigned i=0;i<5;++i)if(active[i])check(raw[i]->copyOutputBus(0,output[i].data()+at*2,256),"Prepared master receiver output unavailable");frame+=256;}return output;};
  auto quantized=[](double hz){const auto midi=69+12*std::log2(hz/440);const auto key=std::lround(midi);return 440*std::exp2((key-69+std::lround((midi-key)*8192/24)*24./8192)/12);};
  const double expected=.1*(1+64./127);auto audio=render();
  for(unsigned i:{0u,2u,3u})check(std::abs(toneLevel(audio[i],quantized(i==0?431:i==2?660:880))-expected)<1e-6,"Prepared baseline PCM differs");
  source->noteOff(11);check(!source->isNoteHeld(11),"Prepared pedal note stayed physically held");
  probe::enter(&trace);const bool bend=source->setContextMpeMasterPitch({9,2},100);probe::leave();check(bend,"Prepared retired-tail master bend rejected");
  check(!source->setContextMpeMasterPitch({11,2},100) && !source->setContextMpeMasterPitch({9,2},201),"Prepared invalid master request accepted");
  check(source->selectMidiProgramReceiver({9,2},2,7) && source->startMidiNoteInProgramReceiver(2,21,450,1,{},addresses[1]),"Prepared future receiver activation failed");active[1]=true;audio=render();
  check(std::abs(toneLevel(audio[0],quantized(431)*std::exp2(1./12))-expected)<1e-6 && std::abs(toneLevel(audio[1],quantized(450)*std::exp2(1./12))-expected)<1e-6,"Prepared old tail or future receiver lost source master bend");
  check(std::abs(toneLevel(audio[2],quantized(660))-expected)<1e-6 && std::abs(toneLevel(audio[3],quantized(880))-expected)<1e-6,"Prepared master leaked to another logical channel or Clip");
  check(source->setContextMpeMasterPitch({9,2},-100),"Prepared second master bend rejected");audio=render();
  check(std::abs(toneLevel(audio[0],quantized(431)*std::exp2(-1./12))-expected)<1e-6 && std::abs(toneLevel(audio[1],quantized(450)*std::exp2(-1./12))-expected)<1e-6,"Prepared source master did not reach both preset epochs");
  check(source->controlChange({9,2},121,0),"Prepared manager reset failed");
  check(source->selectMidiProgramReceiver({9,2},5,8) && source->startMidiNoteInProgramReceiver(5,51,550,1,{},addresses[4]),"Prepared post-reset future receiver activation failed");active[4]=true;audio=render();
  check(std::abs(toneLevel(audio[1],quantized(450))-expected)<1e-6 && std::abs(toneLevel(audio[4],quantized(550))-expected)<1e-6,"Manager reset left stale master pitch in active or future preset");
  source->endMidiControls({10,2});check(!source->setContextMpeMasterPitch({10,2},100),"Closed Clip accepted a new master bend");
  for(unsigned i=0;i<1024;++i)check(raw[1]->sendMidiCC({2,7,127}),"Prepared full receiver setup failed");
  check(!source->setContextMpeMasterPitch({9,2},50),"Partially accepted receiver group master command succeeded");
  if(!isolated){source->noteOff(21);check(source->isNoteHeld(21) && raw[1]->isNoteHeld(21),"Private wrapper forgot a rejected Note Off owner");}
  std::array<float,512> muted;muted.fill(1);source->setEventProjectFrame(frame);source->render(muted.data(),256);check(source->takeProcessingError(),"Partial group delivery did not report failure");for(float value:muted)check(value==0,"Partial master delivery produced audible output");
  source->stopProcessing();check(!trace.allocations && !trace.deallocations,"Prepared master render or command allocated/reclaimed C++ objects");
 }
}
static int managerExpressionCases(const std::filesystem::path &host,const std::filesystem::path &path){
 probe::Allocations trace;
 auto quantized=[](double hz){const auto midi=69+12*std::log2(hz/440);const auto key=std::lround(midi);return 440*std::exp2((key-69+std::lround((midi-key)*8192/24)*24./8192)/12);};
 auto q=[](double value){return std::lround(value*127)/127.;};
 for(bool isolated:{false,true})for(bool upper:{false,true}){
  auto source=isolated?makeRemotePlugin(host,path,48000,0,{}):makePlugin(path,48000,0,{});
  source->setOfflineRender(true);check(source->configureMpeOutput({upper,7,24}) && source->configureProjectMidiSource(2),"Manager expression setup failed");
  const auto snapshot=capturePluginState(*source);
  auto render=[&]{std::vector<float> audio(8192*2);for(unsigned at=0;at<8192;at+=128){probe::enter(&trace);source->render(audio.data()+at*2,128);probe::leave();check(!source->takeProcessingError(),"Manager expression DSP rejected events");}return twoToneLevels(audio,quantized(431),quantized(445));};
  auto command=[&](double value,bool brightness){probe::enter(&trace);const auto result=source->setMpeMasterExpression(value,brightness);probe::leave();return result;};
  auto verify=[&](std::array<double,2> actual,double oldPressure,double oldBrightness,double newPressure,double newBrightness,double managerPressure,double managerBrightness,bool hasNew){
   auto expected=[&](double pressure,double brightness){return .1*(1+std::max(q(pressure),q(managerPressure))+std::clamp(q(brightness)+q(managerBrightness)-64./127,0.,1.));};
   check(std::abs(actual[0]-expected(oldPressure,oldBrightness))<1e-6 && std::abs(actual[1]-(hasNew?expected(newPressure,newBrightness):0))<1e-6,"Manager expression lost released tail, leaked member expression or used wrong channel/value");
  };
  check(source->supportsMpeMasterExpression(false) && source->supportsMpeMasterExpression(true),"Raw MPE manager expression capability missing");
  // First call must reserve the entire unconfigured zone, not just the data message.
  check(command(.125,false) && command(64./127,true),"Initial manager expression rejected");
  for(bool brightness:{false,true})for(double value:{-0.001,1.001,std::numeric_limits<double>::quiet_NaN(),std::numeric_limits<double>::infinity()})check(!command(value,brightness),"Malformed manager expression accepted");
  check(source->sendMidiCC({2,64,127}) && source->noteOn(1,431,1) && source->setPressure(1,.25) && source->setBrightness(1,.2),"Manager expression baseline note failed");
  verify(render(),.25,.2,0,0,.125,64./127,false);
  source->noteOff(1);check(source->noteOn(2,445,1) && source->setPressure(2,.75) && source->setBrightness(2,.8),"Manager expression member reuse failed");
  verify(render(),.25,.2,.75,.8,.125,64./127,true);
  check(command(.5,false) && command(.7,true),"Manager expression update rejected");
  verify(render(),.25,.2,.75,.8,.5,.7,true);
  check(source->setPressure(2,.9) && source->setBrightness(2,.1),"Reused member expression rejected");
  verify(render(),.25,.2,.9,.1,.5,.7,true);
  source->noteOff(2);check(!source->logicalVoices() && command(1,false) && command(0,true),"All-released manager expression rejected");
  verify(render(),.25,.2,.9,.1,1,0,true);
  for(unsigned i=0;i<1024;++i)check(source->sendMidiCC({2,7,127}),"Manager expression queue setup failed");
  check(!command(0,false) && !command(1,true),"Full queue accepted manager expression");
  verify(render(),.25,.2,.9,.1,1,0,true);
  check(command(0,false) && command(64./127,true),"Manager neutralization rejected");
  verify(render(),.25,.2,.9,.1,0,64./127,true);
  check(source->sendMidiCC({2,64,0}),"Manager expression pedal-up rejected");const auto ended=render();for(auto level:ended)check(level<1e-7,"Manager expression left pedal tail stuck");
  // Runtime values are not plugin state; reset/reload must not replay old gestures.
  for(bool reload:{false,true}){
   check(command(1,false) && command(1,true),"Manager reset setup rejected");render();source->stopProcessing();
   if(reload)restorePluginState(*source,snapshot);else source->silence();
   check(source->noteOn(3,431,1),"Post-reset manager note rejected");
   verify(render(),0,64./127,0,0,0,64./127,false);source->silence();render();source->stopProcessing();
  }
  std::cout<<"PASS manager pressure/brightness upper="<<upper<<" isolated="<<isolated<<": initialization, malformed/full queue, frozen member tails, neutral/reset/state\n";
 }
 check(!trace.allocations && !trace.deallocations,"Manager expression callbacks allocated/reclaimed C++ objects");return 0;
}
static int preparedExpressionCases(const std::filesystem::path &host,const std::filesystem::path &path){
 for(bool isolated:{false,true})for(bool upper:{false,true}){
  const MidiControlAddress address{9,2},foreign{9,3},otherClip{10,2};
  const MidiControlAddress addresses[]{address,address,foreign,otherClip,address};
  std::array<IInstrument *,5> raw{};std::vector<PreparedProgramInstrument::Receiver> receivers;
  for(unsigned i=0;i<5;++i){
   auto source=isolated?makeRemotePlugin(host,path,48000,0,{}):makePlugin(path,48000,0,{});source->setOfflineRender(true);
   check(source->configureMpeOutput({upper,7,24}) && source->configureProjectMidiSource(addresses[i].channel),"Prepared expression configuration failed");raw[i]=source.get();
   receivers.push_back({i+1,addresses[i],i==1?std::optional<unsigned>{7}:i==4?std::optional<unsigned>{8}:std::nullopt,i==0?512u:UINT64_MAX,std::move(source),0,false,i==2});
  }
  auto source=std::make_unique<PreparedProgramInstrument>(std::move(receivers));probe::Allocations trace;
  auto command=[&](MidiControlAddress target,double value,bool brightness){probe::enter(&trace);const auto result=source->setContextMpeMasterExpression(target,value,brightness);probe::leave();return result;};
  for(bool brightness:{false,true}){
   check(source->supportsContextMpeMasterExpression(address,brightness) && source->supportsContextMpeMasterExpression(otherClip,brightness),"Prepared source expression capability missing");
   check(!source->supportsContextMpeMasterExpression(foreign,brightness) && !command(foreign,.5,brightness),"Shared receiver accepted independent manager expression");
   for(MidiControlAddress invalid: {MidiControlAddress{0,2},{UINT64_MAX,2},{9,16},{11,2}})check(!command(invalid,.5,brightness),"Invalid prepared expression address accepted");
   for(double value:{-.001,1.001,std::numeric_limits<double>::infinity(),std::numeric_limits<double>::quiet_NaN()})check(!command(address,value,brightness),"Malformed prepared expression accepted");
  }
  check(command(address,.5,false) && command(address,.7,true),"Inactive receiver could not retain initial manager state");
  check(source->restoreMidiProgramReceiverState(address,{},1) && source->restoreMidiProgramReceiverState(foreign,{},3) && source->restoreMidiProgramReceiverState(otherClip,{},4),"Prepared expression activation failed");
  check(source->controlChange(address,64,127) && source->startMidiNoteInProgramReceiver(1,11,431,1,{},address) && source->startMidiNoteInProgramReceiver(3,31,660,1,{},foreign) && source->startMidiNoteInProgramReceiver(4,41,880,1,{},otherClip),"Prepared expression baseline notes failed");
  check(source->setPressure(11,.25) && source->setBrightness(11,.2),"Prepared baseline member expression rejected");
  std::uint64_t frame=0;std::array<bool,5> active{true,false,true,true,false};
  auto render=[&]{std::array<std::vector<float>,5> output;for(auto &audio:output)audio.resize(8192*2);std::array<float,512> sum{};
   for(unsigned at=0;at<8192;at+=256){source->setEventProjectFrame(frame);probe::enter(&trace);source->render(sum.data(),256);probe::leave();check(!source->takeProcessingError(),"Prepared expression render failed");for(unsigned i=0;i<5;++i)if(active[i])check(raw[i]->copyOutputBus(0,output[i].data()+at*2,256),"Prepared expression source output unavailable");frame+=256;}return output;};
  auto quantized=[](double hz){const auto midi=69+12*std::log2(hz/440);const auto key=std::lround(midi);return 440*std::exp2((key-69+std::lround((midi-key)*8192/24)*24./8192)/12);};
  auto q=[](double value){return std::lround(value*127)/127.;};
  auto expected=[&](double ownPressure,double ownBrightness,double pressure,double brightness){return .1*(1+std::max(q(ownPressure),q(pressure))+std::clamp(q(ownBrightness)+q(brightness)-64./127,0.,1.));};
  auto verify=[&](const auto &audio,unsigned receiver,double hz,double amplitude){const auto actual=toneLevel(audio[receiver],quantized(hz));if(std::abs(actual-amplitude)>=1e-6)std::cerr<<"PREP_EXPRESSION receiver="<<receiver<<" isolated="<<isolated<<" upper="<<upper<<" actual="<<actual<<" expected="<<amplitude<<"\n";check(std::abs(actual-amplitude)<1e-6,"Prepared manager expression lost tail/inheritance or leaked context");};
  auto audio=render();verify(audio,0,431,expected(.25,.2,.5,.7));verify(audio,2,660,.1*(1+64./127));verify(audio,3,880,.1*(1+64./127));
  source->noteOff(11);check(!source->isNoteHeld(11),"Prepared expression physical release remained held");
  check(command(address,.75,false) && command(address,.6,true),"Released old preset rejected manager expression");
  check(source->selectMidiProgramReceiver(address,2,7) && source->startMidiNoteInProgramReceiver(2,21,445,1,{},address) && source->setPressure(21,.9) && source->setBrightness(21,.1),"Future preset expression setup failed");active[1]=true;
  audio=render();verify(audio,0,431,expected(.25,.2,.75,.6));verify(audio,1,445,expected(.9,.1,.75,.6));verify(audio,2,660,.1*(1+64./127));verify(audio,3,880,.1*(1+64./127));
  check(command(address,.2,false) && command(address,1,true),"Prepared manager update rejected");audio=render();verify(audio,0,431,expected(.25,.2,.2,1));verify(audio,1,445,expected(.9,.1,.2,1));
  check(source->controlChange(address,121,0),"Prepared manager reset rejected");active[0]=false;
  check(source->selectMidiProgramReceiver(address,5,8) && source->startMidiNoteInProgramReceiver(5,51,550,1,{},address),"Future post-reset preset failed");active[4]=true;
  audio=render();verify(audio,1,445,expected(.9,.1,0,64./127));verify(audio,4,550,.1*(1+64./127));verify(audio,2,660,.1*(1+64./127));verify(audio,3,880,.1*(1+64./127));
  source->endMidiControls(otherClip);active[3]=false;check(!command(otherClip,.5,false) && !command(otherClip,.5,true),"Closed Clip accepted manager expression");
  for(unsigned i=0;i<1024;++i)check(raw[4]->sendMidiCC({2,7,127}),"Prepared expression full queue setup failed");
  check(!command(address,.8,false),"Partly accepted manager expression succeeded");
  std::array<float,512> muted;muted.fill(1);source->setEventProjectFrame(frame);probe::enter(&trace);source->render(muted.data(),256);probe::leave();check(source->takeProcessingError(),"Partial expression delivery did not fail the group");for(float sample:muted)check(sample==0,"Partial expression delivery produced audio");
  source->stopProcessing();check(!trace.allocations && !trace.deallocations,"Prepared manager expression command/render allocated/reclaimed C++ objects");
  std::cout<<"PASS prepared manager expression upper="<<upper<<" isolated="<<isolated<<": inherited inactive/future epochs, old tail, member isolation, shared/foreign/Clip guards, reset, partial-delivery silence; callback new/delete=0\n";
 }
 return 0;
}
static int sharedMidiPitchCases(const std::filesystem::path &host,const std::filesystem::path &path){
 const auto halfStep=std::exp2(50./1200);
 const auto a=440*halfStep,e=440*std::exp2(7./12)*halfStep;
 for(bool isolated:{false,true}){
  auto source=isolated?makeRemotePlugin(host,path,48000,0,{}):makePlugin(path,48000,0,{});
  check(source->supportsLivePitch() && source->usesSharedMidiPitchBend() && !source->supportsMpeMasterPitch(),
        "Expected shared MIDI tuning on the plain MIDI fixture");
  source->setOfflineRender(true);
  const auto render=[&]{
   std::vector<float> pcm(8192*2);
   for(unsigned at=0;at<8192;at+=256)source->render(pcm.data()+2*at,256);
   check(!source->takeProcessingError() && !source->takeRestartRequest(),"Shared MIDI rendering failed");
   return pcm;
  };
  check(source->noteOnMidiChannel(1,440,1,1),"Centered MIDI note rejected");
  check(std::abs(toneLevel(render(),440)-.1)<1e-6,"Centered MIDI note sounded at the wrong pitch");
  source->noteOff(1);
  check(source->noteOn(2,440,1),"Single MIDI note rejected");
  source->setPitch(2,a);
  check(std::abs(toneLevel(render(),a)-.1)<1e-6,"Single-note glide lost the half-semitone pitch");
  source->noteOff(2);
  check(source->noteOnMidiChannel(3,440,1,1),"Centered note on the other channel rejected");
  check(std::abs(toneLevel(render(),440)-.1)<1e-6,"The other channel inherited a stale omni bend");
  source->noteOff(3);
  check(source->noteOn(4,a,1) && source->noteOnMidiChannel(5,e,1,1),"Two notes with the same bend were rejected");
  check(!source->noteOn(6,440,1) && source->logicalVoices()==2,"A conflicting bend was admitted into the chord");
  source->setPitch(4,440);
  const auto chord=twoToneLevels(render(),a,e);
  check(std::abs(chord[0]-.1)<1e-6 && std::abs(chord[1]-.1)<1e-6,"The chord lost its half-semitone pitch");
  check(source->sendMidiCC({1,121,0}),"Reset All Controllers rejected");
  const auto reset=twoToneLevels(render(),a,e);
  check(std::abs(reset[0]-.1)<1e-6 && std::abs(reset[1]-.1)<1e-6,"Controller reset detuned held notes");
  for(unsigned pedal:{64u,66u}){
   check(source->sendMidiCC({0,pedal,127}),"Pedal down rejected");
   source->noteOff(5);
   source->setPitch(4,440);
   check(!source->noteOn(6,440,1) && source->logicalVoices()==1,"A conflicting bend was admitted over a pedal tail");
   const auto held=twoToneLevels(render(),a,e);
   check(std::abs(held[0]-.1)<1e-6 && std::abs(held[1]-.1)<1e-6,"Pitch changed during the overlapping pedal tail");
   check(source->sendMidiCC({0,pedal,0}),"Pedal release rejected");
   source->setPitch(4,440);
   check(std::abs(toneLevel(render(),440)-.1)<1e-6,"After pedal release the single voice could not bend again");
   source->setPitch(4,a);
   if(pedal==64)check(source->noteOnMidiChannel(5,e,1,1),"Same bend after pedal release rejected");
  }
  source->silence();
  check(source->noteOn(7,440,1),"Centered note after panic rejected");
  check(std::abs(toneLevel(render(),440)-.1)<1e-6,"Panic left a stale bend");
  source->stopProcessing();
  std::cout<<"PASS shared MIDI half-semitone pitch, chord, conflicting notes, channel reset, damper, sostenuto, and panic isolated="<<isolated<<'\n';
 }
 return 0;
}
static int manualMidiMpeCases(const std::filesystem::path &host,const std::filesystem::path &path){
 constexpr unsigned rate=48000,range=24;
 const auto quantized=[](double hz){
  const auto delta=12*std::log2(hz/440);
  return 440*std::exp2(std::round(delta*8192/range)*range/8192/12);
 };
 for(bool isolated:{false,true})for(bool upper:{false,true}){
  const auto create=[&](const std::string &state){
   return isolated?makeRemotePlugin(host,path,rate,0,state):makePlugin(path,rate,0,state);
  };
  auto source=create({});
  check(!source->supportsMpeMasterPitch() && source->usesSharedMidiPitchBend() && source->midiNoteChannelMask()==0xffff,
        "Raw MIDI opt-in changed the automatic dialect");
  const MpeOutputConfig config{upper,2,range,true};
  check(source->configureMpeOutput(config) && source->supportsMpeMasterPitch(),"Explicit MIDI-MPE override rejected");
  const auto snapshot=capturePluginState(*source);
  source=create(snapshot);
  check(source->mpeOutputConfiguration()==config && source->supportsMpeMasterPitch(),"MIDI-MPE override was lost on reopen");
  source->setOfflineRender(true);
  const auto render=[&]{
   std::vector<float> audio(8192*2);
   for(unsigned at=0;at<8192;at+=256)source->render(audio.data()+at*2,256);
   check(!source->takeProcessingError() && !source->takeRestartRequest(),"MIDI-MPE override processing failed");
   return audio;
  };
  check(source->noteOn(1,430,1) && source->noteOn(2,450,1),"Same-key MPE notes were rejected");
  const auto first=twoToneLevels(render(),quantized(430),quantized(450));
  check(first[0]>.01 && first[1]>.01,"Same-key MPE voices did not sound independently");
  source->setPitch(2,3520); // Three octaves above the assigned key, with a two-octave range.
  const auto limited=twoToneLevels(render(),quantized(430),quantized(450));
  check(std::abs(limited[0]-first[0])<1e-6 && std::abs(limited[1]-first[1])<1e-6,
        "Out-of-range bend changed the last playable pitch or the other member");
  source->setPitch(2,rate/2);
  const auto limitedAtNyquist=twoToneLevels(render(),quantized(430),quantized(450));
  check(std::abs(limitedAtNyquist[0]-first[0])<1e-6 && std::abs(limitedAtNyquist[1]-first[1])<1e-6,
        "A bend to Nyquist disrupted the held members");
  check(source->sendMidiCC({config.manager(),64,127}),"MPE manager damper rejected");
  source->noteOff(1);
  source->setPitch(2,448);
  const auto held=twoToneLevels(render(),quantized(430),quantized(448));
  check(std::abs(held[0]-first[0])<1e-6 && std::abs(held[1]-first[1])<1e-6,
        "Pitch changed a different voice under the MPE damper");
  check(source->sendMidiCC({config.manager(),64,0}),"MPE manager damper release rejected");
  const auto released=twoToneLevels(render(),quantized(430),quantized(448));
  check(released[0]<1e-6 && std::abs(released[1]-first[1])<1e-6,"MPE damper released the wrong voice");
  source->silence();render();source->stopProcessing();
  check(source->configureMpeOutput({}) && !source->supportsMpeMasterPitch() && source->usesSharedMidiPitchBend(),
        "Disabling the override did not restore ordinary MIDI");

  Document project;
  project.masterGain=1;
  auto &channel=project.channels.front();
  channel.kind="clap";channel.asset=pathToUtf8(path);channel.pluginState=snapshot;channel.gain=1;channel.mixer=0;
  auto &notes=project.patterns.front().notes;
  notes={{newId(),Beat{},Beat(4),Pitch{PitchBinding::AbsoluteHz,430},1,channel.id},
         {newId(),Beat{},Beat(4),Pitch{PitchBinding::AbsoluteHz,450},1,channel.id}};
  notes.back().pitchCurve={{Beat{},0,true},{Beat(1),3600,true},{Beat(2),1200*std::log2(448./450),true}};
  project.clips.front().length=Beat(4);
  auto engine=std::make_unique<AudioEngine>();
  engine->prepare(project,host.parent_path(),rate,true,isolated?host:std::filesystem::path{});
  std::vector<float> playback(rate*3);
  for(unsigned at=0;at<rate*3/2;at+=256)
   engine->process(playback.data()+at*2,std::min(256u,rate*3/2-at));
  check(!engine->takePluginProcessingError(),"Out-of-range project bend stopped playback");
  const auto measure=[&](unsigned first,double hz){
   return twoToneLevels(std::span(playback).subspan(first*2,8192),quantized(430),quantized(hz));
  };
  const auto before=measure(8192,450),outside=measure(32768,450),inside=measure(57344,448);
  check(before[0]>.01 && before[1]>.01 &&
        std::abs(outside[0]-before[0])<1e-6 && std::abs(outside[1]-before[1])<1e-6 &&
        std::abs(inside[0]-before[0])<1e-6 && std::abs(inside[1]-before[1])<1e-6,
        "Project bend affected another member or failed to resume after reentering range");
  engine->stopProcessing();
  std::cout<<"PASS manual MIDI-MPE upper="<<upper<<" isolated="<<isolated<<": same-key pitch, damper isolation, snapshot and project bend\n";
 }
 return 0;
}
static void configureDsynth(IInstrument &source,bool expression){
  const auto parameters=source.parameters();
  const auto set=[&](std::string_view name,double value){
   const auto at=std::ranges::find_if(parameters,[&](const auto &p){return p.name==name;});
   check(at!=parameters.end(),"dsynth parameter missing");
   source.setParameter(at->id,value);
  };
  set("MPE Mode",1);
  set("MPE Note Bend Range",47./95);
  set("Voice Mode",.5); // Poly, the middle of dsynth's five voice modes.
  set("Analog Drift",0);
  set("Component Tolerance",0);
  set("Amp Env Release",0);
  if(expression){
   // dsynth v0.1.3's modulation matrix has twelve sources/destinations.
   // Both assignments attenuate only the voice receiving the expression.
   set("Matrix 1 Source",8./11); // Aftertouch
   set("Matrix 2 Source",10./11); // Timbre
   set("Matrix 1 Destination",1); // Amp
   set("Matrix 2 Destination",1);
   set("Matrix 1 Amount",.12);
   set("Matrix 2 Amount",.12);
  }
  source.setOfflineRender(true);
  std::array<float,512> settle{};
  source.render(settle.data(),256);
  source.mainThreadTick();
  check(!source.takeProcessingError() && !source.takeRestartRequest(),"dsynth parameter setup failed");
  source.stopProcessing();
}
static int dsynthMidiMpeCases(const std::filesystem::path &host,const std::filesystem::path &path,bool expression=false){
 constexpr unsigned rate=48000,range=48;
 const auto quantized=[](double hz){
  return 440*std::exp2(std::round(12*std::log2(hz/440)*8192/range)*range/8192/12);
 };
 for(bool isolated:{false,true})for(bool upper:{false,true}){
  if(upper && !expression)continue;
  const auto create=[&](const std::string &state){
   return isolated?makeRemotePlugin(host,path,rate,0,state):makePlugin(path,rate,0,state);
  };
  auto source=create({});
  check(source->usesSharedMidiPitchBend() && source->midiNoteChannelMask()==0xffff,"dsynth did not select ordinary MIDI by default");
  configureDsynth(*source,expression);
  const MpeOutputConfig config{upper,expression?3u:2u,range,true};
  source=create(capturePluginState(*source));
  check(source->configureMpeOutput(config) && source->supportsMpeMasterPitch(),"dsynth explicit MIDI-MPE route was rejected");
  source=create(capturePluginState(*source));
  check(source->mpeOutputConfiguration()==config,"dsynth MIDI-MPE route was lost on reopen");
  source->setOfflineRender(true);
  const auto render=[&]{
   std::vector<float> audio(16384*2);
   for(unsigned at=0;at<16384;at+=256){source->render(audio.data()+at*2,256);source->mainThreadTick();}
   check(!source->takeProcessingError() && !source->takeRestartRequest(),"dsynth MIDI-MPE processing failed");
   return audio;
  };
  check(source->noteOn(1,430,1) && source->noteOn(2,450,1),"dsynth same-key notes were rejected");
  const std::array originalFrequencies{quantized(430),quantized(450),quantized(470)};
  const auto first=threeToneLevels(render(),originalFrequencies,0,8192,true);
  std::cout<<"DSYNTH_MPE isolated="<<isolated<<" upper="<<upper<<" first="<<first[0]<<','<<first[1]<<std::endl;
  check(first[0]>.01 && first[1]>.01,"dsynth did not produce two same-key MPE pitches");
  if(expression){
   check(source->setPressure(1,1),"dsynth member pressure was rejected");
   const auto pressure=threeToneLevels(render(),originalFrequencies,0,8192,true);
   check(source->setBrightness(2,1),"dsynth member brightness was rejected");
   const auto timbre=threeToneLevels(render(),originalFrequencies,0,8192,true);
   std::cout<<"DSYNTH_EXPRESSION isolated="<<isolated<<" pressure="<<pressure[0]<<','<<pressure[1]
            <<" timbre="<<timbre[0]<<','<<timbre[1]<<std::endl;
   check(pressure[0]<first[0]*.85 && std::abs(pressure[1]-first[1])<first[1]*.03 &&
         timbre[1]<pressure[1]*.85 && std::abs(timbre[0]-pressure[0])<first[0]*.03,
         "dsynth member pressure or brightness changed the wrong voice");
   check(source->setPressure(1,0) && source->setBrightness(2,64./127),"dsynth member expression reset rejected");
   const auto reset=threeToneLevels(render(),originalFrequencies,0,8192,true);
   check(std::abs(reset[0]-first[0])<first[0]*.03 && std::abs(reset[1]-first[1])<first[1]*.03,
         "dsynth member expression reset did not restore its original voice");
  }
  source->setPitch(2,14080); // Five octaves above the assigned key, with a four-octave range.
  const auto limited=threeToneLevels(render(),originalFrequencies,0,8192,true);
  std::cout<<"DSYNTH_MPE isolated="<<isolated<<" limited="<<limited[0]<<','<<limited[1]<<std::endl;
  check(std::abs(limited[0]-first[0])<.05*first[0] && std::abs(limited[1]-first[1])<.05*first[1],
        "Out-of-range bend changed a sounding dsynth member");
  check(source->sendMidiCC({config.manager(),64,127}),"dsynth damper rejected");
  source->noteOff(1);
  source->setPitch(2,470);
  const std::array frequencies{quantized(430),quantized(470),quantized(450)};
  const auto bent=threeToneLevels(render(),frequencies,0,8192,true);
  std::cout<<"DSYNTH_MPE isolated="<<isolated<<" held="<<bent[0]<<','<<bent[1]<<" previousPitch="<<bent[2]<<std::endl;
  check(bent[0]>.55*first[0] && bent[1]>.55*first[1] && bent[2]<.15*first[1],
        "dsynth member bend affected the pedal-held note or kept the old pitch");
  constexpr double reuseHz=440;
  constexpr double releasedMemberHz=445;
  if(expression){
   check(source->noteOn(3,reuseHz,1) && source->setBrightness(3,1),
         "dsynth could not play a new note on the remaining member under damper");
   const auto reused=threeToneLevels(render(),{quantized(430),quantized(470),reuseHz},0,8192,true);
   std::cout<<"DSYNTH_REUSE isolated="<<isolated<<" heldOld="<<reused[0]
            <<" other="<<reused[1]<<" new="<<reused[2]<<std::endl;
   check(std::abs(reused[0]-bent[0])<bent[0]*.03 &&
         std::abs(reused[1]-bent[1])<bent[1]*.03 &&
         reused[2]>first[0]*.1 && reused[2]<first[0]*.85,
         "dsynth reused member changed its former pedal tail or failed to sound");
   check(!source->noteOn(4,releasedMemberHz,1),"A new note took the leased damper member");
  }
  check(source->sendMidiCC({config.manager(),64,0}),"dsynth damper release rejected");
  const auto ended=threeToneLevels(render(),{quantized(430),quantized(470),reuseHz},0,8192,true);
  std::cout<<"DSYNTH_MPE isolated="<<isolated<<" damperUp="<<ended[0]<<','<<ended[1]<<std::endl;
  check(ended[0]<.15*bent[0] && ended[1]>.55*bent[1],"dsynth damper released the wrong note");
  if(expression){
   check(ended[2]>first[0]*.1 && ended[2]<first[0]*.85,"dsynth damper released or reset the new member");
   check(source->noteOn(4,releasedMemberHz,1),"Released dsynth member stayed leased after pedal up");
   const auto reusedAfterUp=threeToneLevels(render(),{quantized(releasedMemberHz),quantized(470),reuseHz},0,8192,true);
   check(reusedAfterUp[0]>.7*first[0] && std::abs(reusedAfterUp[1]-ended[1])<ended[1]*.03 &&
         std::abs(reusedAfterUp[2]-ended[2])<ended[2]*.03,"Reusing the released member changed another voice");
  }
  source->stopProcessing();
 }
 return 0;
}
static int zoneCases(const std::filesystem::path &host,const std::filesystem::path &path,const std::filesystem::path &output){
 std::filesystem::create_directories(output);unsigned cases=0;probe::Allocations trace;
 auto render=[&](IInstrument &source){std::vector<float> out(8192*2);unsigned block=0;constexpr unsigned sizes[]{1,73,256,17};for(unsigned at=0;at<8192;){const auto n=std::min(sizes[block++%4],8192-at);probe::enter(&trace);source.render(out.data()+at*2,int(n));probe::leave();check(!source.takeProcessingError() && !source.takeRestartRequest(),"Zone DSP rejected negotiated events");at+=n;}return out;};
 for(bool isolated:{false,true})for(bool upper:{false,true})for(bool bound:{false,true})for(unsigned mode:{123u,124u}){
  auto source=isolated?makeRemotePlugin(host,path,48000,0,{}):makePlugin(path,48000,0,{});
  source->setOfflineRender(true);
  const MpeOutputConfig zone{upper,2,48};
  check(source->configureMpeOutput(zone) && source->supportsMpeMasterPitch(),"Mode test could not configure MPE zone");
  constexpr unsigned projectChannel=6;
  const double secondHz=standardHz(76);
  if(bound)check(source->configureProjectMidiSource(projectChannel),"Mode test could not bind project source");
  const auto manager=bound?projectChannel:zone.manager();
  const auto member=unsigned(zone.member(0));
  check(source->noteOn(1,440,1) && source->noteOn(2,secondHz,1),"MPE mode test could not start two notes");
  check(!source->noteOn(3,550,1) && !source->noteOnMidiChannel(3,550,1,member),"MPE receiver accepted an unavailable member");
  render(*source);
  check(source->sendMidiCC({member,mode,0}),"MPE member mode command rejected");
  const auto remaining=render(*source);
  check(source->isNoteHeld(1)==bound && source->isNoteHeld(2),"MPE member mode changed the wrong note ownership");
  check((toneLevel(remaining,440)>.01)==bound && toneLevel(remaining,secondHz)>.01,
        "MPE member mode changed the wrong audible voice");
  if(!bound)check(source->noteOn(1,440,1),"Released member was not available for reuse");
  check(source->sendMidiCC({manager,mode,0}) && !source->logicalVoices(),"MPE manager mode left stale note ownership");
  const auto ended=render(*source);
  for(const auto sample:std::span(ended).last(4096))check(std::abs(sample)<1e-8,"MPE manager mode left audio sounding");
  check(source->noteOn(1,440,1) && source->noteOn(2,secondHz,1),"MPE manager mode did not release both member slots");
  check(toneLevel(render(*source),440)>.01,"Reused MPE member did not sound");
  check(source->sendMidiCC({manager,64,127}) && source->sendMidiCC({manager,mode,0}) && !source->logicalVoices(),
        "MPE manager mode under sustain did not release held keys");
  const auto sustained=twoToneLevels(render(*source),440,secondHz);
  check(sustained[0]>.01 && sustained[1]>.01,"MPE manager mode cut off a sustained member");
  check(source->sendMidiCC({manager,64,0}),"MPE sustain release rejected after mode command");
  const auto pedalReleased=render(*source);
  for(const auto sample:std::span(pedalReleased).last(4096))
      check(std::abs(sample)<1e-8,"MPE mode left audio sounding after pedal-up");
  source->stopProcessing();
 }
 for(bool isolated:{false,true})for(bool upper:{false,true})for(unsigned members:{1u,7u,15u})for(unsigned range:{1u,24u,48u,96u}){
  const MpeOutputConfig config{upper,members,range};check(MpeOutputConfig::unpack(config.packed())==config && !MpeOutputConfig::unpack(config.packed()|0x80000000u),"MPE wire config validation failed");
  auto create=[&](const std::string &state){return isolated?makeRemotePlugin(host,path,48000,0,state):makePlugin(path,48000,0,state);};
  auto source=create({});source->setOfflineRender(true);check(source->mpeOutputConfiguration()==MpeOutputConfig{} && source->configureMpeOutput(config),"Zone config unavailable or rejected");
  check(!source->configureMpeOutput({upper,0,range}) && !source->configureMpeOutput({upper,16,range}) && !source->configureMpeOutput({upper,members,0}) && !source->configureMpeOutput({upper,members,97}) && source->mpeOutputConfiguration()==config,"Invalid zone config changed state");
  const auto snapshot=capturePluginState(*source);check(pluginMpeOutputState(snapshot).value_or(MpeOutputConfig{})==config,"Host snapshot lost zone config");
  auto reopened=create(snapshot);check(reopened->mpeOutputConfiguration()==config,"SDK snapshot restore lost zone config");reopened.reset();
  check(source->configureProjectMidiSource(2),"Zone source binding failed");
  check(source->supportsMpeMasterPitch() && source->setMpeMasterPitch(0),"Initial zone master pitch unavailable");
  check(source->sendMidiCC({2,7,64}),"Zone manager CC routing failed");
  const bool reserved=members==7 && range==24;
  if(reserved){
   const std::array<MidiCCMessage,12> inputConfiguration{{{2,101,0},{2,100,6},{2,6,0},{2,38,127},{2,96,0},{2,97,0},{2,101,0},{2,100,0},{2,6,96},{2,38,99},{2,96,0},{2,97,0}}};
   probe::enter(&trace);const auto accepted=source->sendMidiCCBatch(inputConfiguration);probe::leave();check(accepted,"Private input configuration controls rejected");
   const std::array<MidiCCMessage,3> nrpn{{{2,99,0},{2,98,6},{2,6,63}}};check(source->sendMidiCCBatch(nrpn),"Unrelated NRPN 0/6 controls rejected");
  }
  probe::enter(&trace);bool notes=true;for(unsigned i=0;i<members;++i)notes=source->noteOn(i+1,431,1)&&notes;probe::leave();check(notes,"Configured member allocation failed");
  check(source->logicalVoices()==members && !source->configureMpeOutput({!upper,members,range}) && source->mpeOutputConfiguration()==config,"Held zone reconfiguration was not atomic");
  if(!isolated)check(!source->noteOn(1000,431,1) && source->logicalVoices()==members,"Configured member count exceeded");
  const auto offset=69+12*std::log2(431./440)-69;const auto bend=std::clamp(std::lround(8192+offset*8192/range),0l,16383l);const auto hz=440*std::exp2((double(bend)-8192)*range/8192/12);
  const auto baseLevel=members*.1*(1+64./127)*64/127;
  const auto audio=render(*source);check(std::abs(toneLevel(audio,hz)-baseLevel*(reserved?1+.1*63/127:1))<1e-6,"Negotiated zone, bend range or manager CC differs from independent audio oracle");
  if(reserved){
   const std::array<MidiCCMessage,3> invalid{{{2,101,0},{2,100,6},{2,128,0}}};check(!source->sendMidiCCBatch(invalid),"Invalid selector batch accepted");
   if(!isolated){for(unsigned i=0;i<1024;++i)check(source->sendMidiCC({2,7,64}),"Controller capacity setup failed");const std::array<MidiCCMessage,2> selectors{{{2,101,0},{2,100,6}}};check(!source->sendMidiCCBatch(selectors),"Full controller queue accepted new selector");render(*source);}
   check(source->sendMidiCC({2,96,0}),"NRPN increment rejected");auto increment=render(*source);check(std::abs(toneLevel(increment,hz)-baseLevel*(1+.1*64/127))<1e-6,"Rejected batch changed selector or NRPN increment was filtered");
   check(source->sendMidiCC({2,97,0}) && source->sendMidiCC({2,38,127}),"NRPN decrement/fine rejected");auto fine=render(*source);check(std::abs(toneLevel(fine,hz)-baseLevel*(1+.1*63/127+.01))<1e-6,"NRPN decrement or fine data was filtered");
  }
  probe::enter(&trace);for(unsigned i=0;i<members;++i)source->noteOff(i+1);probe::leave();const auto silent=render(*source);for(float value:std::span(silent).last(4096))check(std::abs(value)<1e-8,"Configured zone left a released member sounding");
  if(!isolated)check(!source->configureMpeOutput({!upper,members,range}) && source->mpeOutputConfiguration()==config,"Running processor accepted a zone change after key release");
  check(source->sendMidiCC({2,64,127}) && source->noteOn(1000,431,1),"Zone tail reset setup failed");render(*source);source->noteOff(1000);const auto heldTail=render(*source);check(!source->logicalVoices() && toneLevel(heldTail,hz)>.01,"Zone tail reset test did not sustain a released voice");
  const auto tailLevel=.1*(1+64./127)*64/127*(reserved?1+.1*63/127+.01:1);
  for(double cents:{91.25,-137.5,200.,-200.,0.}){
   probe::enter(&trace);const auto accepted=source->setMpeMasterPitch(cents);probe::leave();check(accepted,"Pedal tail master bend rejected");
   check(!source->setMpeMasterPitch(200.001) && !source->setMpeMasterPitch(-200.001) && !source->setMpeMasterPitch(std::numeric_limits<double>::quiet_NaN()),"Invalid master bend accepted");
   const auto quantized=std::clamp(std::lround(8192+cents*8192/200),0l,16383l)-8192;
   const auto bent=render(*source);check(std::abs(toneLevel(bent,hz*std::exp2(quantized*2./8192/12))-tailLevel)<1e-6,"Master bend did not transpose a released voice independently");
  }
  if(reserved){
   check(source->noteOn(1001,445,1),"Reused member note failed");source->setPitch(1001,450);check(source->setPressure(1001,.2) && source->setBrightness(1001,.8),"Reused member expression failed");
   const auto midi=69+12*std::log2(450./440);const auto newHz=440*std::exp2((std::lround(69+12*std::log2(445./440))-69+std::lround((midi-std::lround(69+12*std::log2(445./440)))*8192/range)*double(range)/8192.)/12);
   const auto newLevel=.1*(1+std::lround(.2*127)/127.+std::lround(.8*127)/127.)*64/127*(1+.1*63/127+.01);
   check(source->setMpeMasterPitch(100),"Combined master/member bend rejected");auto together=twoToneLevels(render(*source),hz*std::exp2(1./12),newHz*std::exp2(1./12));
   check(std::abs(together[0]-tailLevel)<1e-6 && std::abs(together[1]-newLevel)<1e-6,"Master/member expression leaked to reused pedal tail");
   source->noteOff(1001);check(source->setMpeMasterPitch(-100),"All-released master bend rejected");together=twoToneLevels(render(*source),hz*std::exp2(-1./12),newHz*std::exp2(-1./12));check(!source->logicalVoices() && std::abs(together[0]-tailLevel)<1e-6 && std::abs(together[1]-newLevel)<1e-6,"Master bend lost voices after all physical keys released");
   for(unsigned i=0;i<1024;++i)check(source->sendMidiCC({2,7,64}),"Master queue pressure setup failed");check(!source->setMpeMasterPitch(100),"Full queue accepted master bend");together=twoToneLevels(render(*source),hz*std::exp2(-1./12),newHz*std::exp2(-1./12));check(std::abs(together[0]-tailLevel)<1e-6 && std::abs(together[1]-newLevel)<1e-6,"Rejected master bend changed audio or failed the receiver");
  }
  source->stopProcessing();check(source->configureMpeOutput({!upper,members,range}),"Stopped idle zone change rejected");const auto resetTail=render(*source);for(float value:resetTail)check(value==0,"Zone change preserved an unreachable old pedal tail");source->stopProcessing();
  check(source->noteOn(1002,431,1),"Reset master note failed");check(std::abs(toneLevel(render(*source),hz)-.1*(1+64./127)*64/127)<1e-6,"Zone reset retained transient master bend");source->silence();render(*source);source->stopProcessing();
  if(members==7 && range==24){
   const auto preset=preparePluginProgramPreset(path,48000,0,snapshot,{2,0},isolated?host:std::filesystem::path{});auto prepared=create(preset.state);check(prepared->mpeOutputConfiguration()==config,"Private preset reload lost origin MPE config");
   Document doc;doc.masterGain=1;doc.channels[0].kind="clap";doc.channels[0].asset=pathToUtf8(path);doc.channels[0].pluginState=snapshot;doc.channels[0].gain=1;doc.mixer[1].gain=1;
   Note note{newId(),Beat(1,64),Beat(8),Pitch{PitchBinding::AbsoluteHz,431},1,doc.channels[0].id};note.midiChannel=2;doc.patterns[0].notes={note};doc.patterns[0].midiControls={{newId(),Beat{},doc.channels[0].id,2,7,64}};doc.clips[0].length=Beat(8);
   doc.patterns[0].midiCaptureId=newId();
   const std::array<MidiCCMessage,12> configuration{{{2,101,0},{2,100,6},{2,6,0},{2,38,127},{2,96,0},{2,97,0},{2,101,0},{2,100,0},{2,6,96},{2,38,99},{2,96,0},{2,97,0}}};
   for(const auto &message:configuration)doc.patterns[0].midiControls.push_back({newId(),Beat{},doc.channels[0].id,message.channel,message.controller,message.value});
   for(std::size_t i=0;i<doc.patterns[0].midiControls.size();++i)doc.patterns[0].midiControls[i].order=i+1;
   const auto file=output/(std::to_string(isolated)+"-"+std::to_string(upper)+".cwv");saveProject(doc,file);check(loadProject(file)==doc,"Zone project save/reopen changed data");
   auto engine=std::make_unique<AudioEngine>();engine->prepare(loadProject(file),host.parent_path(),48000,true,isolated?host:std::filesystem::path{});std::vector<float> music(8192*2);for(unsigned at=0;at<8192;at+=256)engine->process(music.data()+at*2,256);
   check(!engine->takePluginProcessingError() && std::abs(toneLevel(music,hz)-Note::velocityPlaybackGain*.1*(1+64./127)*64/127)<1e-6,"Project receiver playback lost zone or scoped CC");
  }
  if(config!=MpeOutputConfig{}){auto old=create({});const auto legacy=capturePluginState(*old);restorePluginState(*source,legacy);check(source->mpeOutputConfiguration()==MpeOutputConfig{},"Legacy snapshot did not reset previous host MPE config");}
  ++cases;
 }
 for(bool isolated:{false,true})for(bool upper:{false,true}){
  auto source=isolated?makeRemotePlugin(host,path,48000,0,{}):makePlugin(path,48000,0,{});
  source->setOfflineRender(true);
  check(source->configureMpeOutput({upper,1,2}),"Could not set one-member edge-pitch zone");
  auto hz=[](double semitones){return 440*std::exp2((semitones-69)/12);};
  for(const auto [pitch,bend,unreachable]:{std::array{-1.25,-1.75,-2.5},std::array{128.25,128.75,129.5}}){
   probe::enter(&trace);
   const bool rejected=!source->noteOn(101,hz(unreachable),1);
   const bool started=source->noteOn(102,hz(pitch),1);
   probe::leave();
   check(rejected && started && !source->isNoteHeld(101) && source->isNoteHeld(102),
         "MPE edge note was rejected or an unreachable pitch occupied its member");
   const auto onset=twoToneLevels(render(*source),hz(pitch),hz(bend));
   check(onset[0]>.01 && onset[1]<1e-6,"MPE edge onset did not sound at the requested frequency");
   source->setPitch(102,hz(bend));
   const auto moved=twoToneLevels(render(*source),hz(pitch),hz(bend));
   check(moved[0]<1e-6 && std::abs(moved[1]-onset[0])<1e-6,"MPE edge bend did not follow the held note");
   source->setPitch(102,hz(unreachable));
   const auto limited=twoToneLevels(render(*source),hz(pitch),hz(bend));
   check(limited[0]<1e-6 && std::abs(limited[1]-onset[0])<1e-6,"Out-of-range edge bend changed the sounding key");
   source->setPitch(102,hz(pitch));
   const auto recovered=twoToneLevels(render(*source),hz(pitch),hz(bend));
   check(std::abs(recovered[0]-onset[0])<1e-6 && recovered[1]<1e-6,"Held note could not bend again after leaving the range");
   source->noteOff(102);
   const auto ended=render(*source);
   for(float sample:std::span(ended).last(4096))check(std::abs(sample)<1e-8,"MPE edge note stuck after release");
  }
  source->stopProcessing();
 }
 preparedMasterCases(host,path);
 check(!trace.allocations && !trace.deallocations,"MPE zone audio callbacks allocated or reclaimed C++ objects");std::cout<<"PASS MPE output zones: "<<cases<<" native/isolated lower/upper x 1/7/15 members x 1/24/48/96 semitones; RPN negotiation, scoped CC, independent PCM, snapshot/project/preset roundtrip; prepared old/new epochs and Clip isolation; callback new/delete=0\n";return 0;
}
static std::array<double,3> levels(std::span<const float> audio){
 double hz[3]={431,445,567},m[6][7]{};constexpr unsigned count=4096;
 for(auto &f:hz){const auto midi=69+12*std::log2(f/440);const auto key=f==567?69L:std::lround(midi);const auto bend=std::lround(8192+(midi-key)*8192/48)-8192;f=440*std::exp2((key-69+bend*48./8192)/12);}
 for(unsigned i=0;i<count;++i){double v[6];for(unsigned k=0;k<3;++k){auto p=2*std::numbers::pi*hz[k]*i/48000;v[k*2]=std::sin(p);v[k*2+1]=std::cos(p);}for(unsigned a=0;a<6;++a){for(unsigned b=0;b<6;++b)m[a][b]+=v[a]*v[b];m[a][6]+=v[a]*audio[(audio.size()/2-count+i)*2];}}
 for(unsigned k=0;k<6;++k){unsigned pivot=k;for(unsigned j=k+1;j<6;++j)if(std::abs(m[j][k])>std::abs(m[pivot][k]))pivot=j;for(unsigned j=0;j<7;++j)std::swap(m[k][j],m[pivot][j]);auto d=m[k][k];check(std::abs(d)>1e-8,"Singular live spectrum");for(unsigned j=k;j<7;++j)m[k][j]/=d;for(unsigned a=0;a<6;++a)if(a!=k){auto scale=m[a][k];for(unsigned j=k;j<7;++j)m[a][j]-=scale*m[k][j];}}
 return {std::hypot(m[0][6],m[1][6]),std::hypot(m[2][6],m[3][6]),std::hypot(m[4][6],m[5][6])};
}
static int projectMasterCases(const std::filesystem::path &host,const std::filesystem::path &path,const std::filesystem::path &output,bool native=false){
 std::filesystem::create_directories(output);
 for(bool isolated:{false,true})for(bool upper:{false,true})for(bool initialHistory:{false,true}){
  auto seed=makePlugin(path,48000,0,{});check(seed->configureMpeOutput({upper,7,24}),"Project master output configuration rejected");
  Document d;d.channels.resize(1);d.patterns.resize(1);d.clips.resize(1);d.patterns[0].notes.clear();d.bpm=120;d.tempo.clear();d.masterGain=1;d.channels[0].kind="clap";d.channels[0].asset=pathToUtf8(path);d.channels[0].pluginState=capturePluginState(*seed);d.channels[0].gain=1;d.channels[0].mixer=0;d.mixer[0].gain=1;
  const auto channel=d.channels[0].id;auto &pattern=d.patterns[0];auto &clip=d.clips[0];clip.length=Beat(4);clip.channelId=channel;
  Note old{newId(),Beat{},Beat(1,2),Pitch{PitchBinding::AbsoluteHz,431},1,channel};old.midiChannel=2;
  Note next{newId(),Beat(3,4),Beat(5,4),Pitch{PitchBinding::AbsoluteHz,445},1,channel};next.midiChannel=2;next.pitchCurve={{Beat{},0,true},{Beat(1,4),25,true}};pattern.notes={old,next};
  pattern.midiControls={{newId(),Beat{},channel,2,64,127,false},{newId(),Beat(3),channel,2,64,0,false}};
  pattern.midiControls.insert(pattern.midiControls.begin()+1,
   {newId(),Beat(3,4),channel,2,5,0,false,MidiControlKind::ProgramChange});
  pattern.masterPitch={{newId(),Beat{},channel,2,100},{newId(),Beat(3,2),channel,2,-100},{newId(),Beat(5,2),channel,2,50}};
  // All these changes round to the sample of the first Note On. The final
  // target is the only one audible, regardless of the SDK queue capacity.
  for(unsigned i=0;i<1100;++i)
   pattern.masterPitch.insert(pattern.masterPitch.begin(),{newId(),Beat{},channel,2,i%2?50.:-50.});
  if(initialHistory)pattern.pluginInputStates.push_back({channel,"clap",pathToUtf8(path),0,d.channels[0].pluginState,{{Pattern::PluginInputControl::Kind::Controller,2,7,100}}});
  const auto file=output/(std::string(upper?"upper":"lower")+(initialHistory?"-input":"-plain")+(isolated?"-isolated.cwv":"-native.cwv"));saveProject(d,file);check(loadProject(file)==d,"Project master saved data changed");
  // An event inside the musical interval can still round to its exclusive end.
  auto boundary=d;
  boundary.patterns[0].masterPitch.push_back({newId(),Beat(399999,100000),channel,2,-150});
  const auto boundaryPlan=compilePlayback(boundary,48000);
  check(std::none_of(boundaryPlan.midiEvents.begin(),boundaryPlan.midiEvents.end(),
        [](const auto &event){return event.kind==3 && event.masterCents==-150;}),
        "A bend rounded to the exclusive end was sent one sample early");
  const auto plan=compilePlayback(d,48000);unsigned masterEvents=0;for(const auto &e:plan.midiEvents)if(e.kind==3)++masterEvents;check(masterEvents==3,"Project manager timeline did not coalesce coincident bends");
  std::array<std::uint64_t,2> noteReceivers{};
  unsigned onsets=0;
  for(const auto &event:plan.events){
   if(!event.on || event.pitch || event.expression)continue;
   check(onsets<noteReceivers.size(),"Unexpected Program test onset");
   noteReceivers[onsets++]=event.pluginProgramReceiver;
  }
  check(onsets==2 && noteReceivers[0] && noteReceivers[1] && noteReceivers[0]!=noteReceivers[1],
        "Same-frame Program and Note On did not select a new receiver");
  auto engine=std::make_unique<AudioEngine>();engine->prepare(loadProject(file),path.parent_path(),48000,true,isolated?host:std::filesystem::path{});
  std::vector<float> audio(96000*2);probe::Allocations trace;
  for(unsigned at=0;at<96000;at+=256){const auto count=std::min(256u,96000-at);probe::enter(&trace);engine->process(audio.data()+at*2,count);probe::leave();check(!engine->takePluginProcessingError(),"Project master engine processing failed");}
  check(trace.allocations==0 && trace.deallocations==0,"Project master callback allocated C++ memory");
  auto quantized=[native](double hz){if(native)return hz;const auto midi=69+12*std::log2(hz/440);const auto key=std::lround(midi);return 440*std::exp2((key-69+std::lround((midi-key)*8192/24)*24./8192)/12);};
  const auto oldHz=quantized(431),newHz=quantized(445*std::exp2(25./1200));
  const auto baseline=toneLevel(std::span<const float>(audio).subspan(0,8192*2),oldHz*std::exp2(100./1200));check(baseline>.01,"Project master initial full-Hz note silent or double tuned");
  for(const auto &window:std::array<std::pair<unsigned,double>,3>{{{25000,100},{40000,-100},{61000,50}}}){
   const auto shift=std::exp2(window.second/1200);const auto levels=twoToneLevels(std::span<const float>(audio).subspan(window.first*2,8192*2),oldHz*shift,newHz*shift);
   if(std::abs(levels[0]-baseline)>=1e-6 || std::abs(levels[1]-baseline)>=1e-6)std::cerr<<"PROJECT_MASTER upper="<<upper<<" isolated="<<isolated<<" initial="<<initialHistory<<" from="<<window.first<<" old="<<levels[0]<<" new="<<levels[1]<<" baseline="<<baseline<<"\n";
   check(std::abs(levels[0]-baseline)<1e-6 && std::abs(levels[1]-baseline)<1e-6,"Project manager did not reach released and live SDK members independently");
  }
  for(unsigned i=80000*2;i<88000*2;++i)check(std::abs(audio[i])<1e-7,"Project pedal-up did not release manager-controlled tails");
  auto renderRange=[&](AudioEngine &source,unsigned frames){
   std::vector<float> result(frames*2);
   for(unsigned at=0;at<frames;at+=256){
    source.process(result.data()+at*2,std::min(256u,frames-at));
    check(!source.takePluginProcessingError(),"Project master seek/loop processing failed");
   }
   return result;
  };
  auto verifyPair=[&](std::span<const float> pcm,double cents){
   const auto shift=std::exp2(cents/1200);
   const auto levels=twoToneLevels(pcm,oldHz*shift,newHz*shift);
   check(std::abs(levels[0]-baseline)<1e-6 && std::abs(levels[1]-baseline)<1e-6,
         "Project master seek/loop lost a pedal tail or restored the wrong bend");
  };
  engine->stopProcessing();
  for(const auto &[frame,cents]:std::array<std::pair<unsigned,double>,2>{{{40000,-100},{61000,50}}}){
   engine->seek(frame);
   verifyPair(renderRange(*engine,8192),cents);
   engine->stopProcessing();
  }
  auto loopProject=loadProject(file);
  loopProject.loopRange=true;loopProject.loopStart=Beat(3,2);loopProject.loopEnd=Beat(3);
  auto loopEngine=std::make_unique<AudioEngine>();
  loopEngine->setLoop(true);
  loopEngine->prepare(loopProject,path.parent_path(),48000,true,isolated?host:std::filesystem::path{});
  loopEngine->seek(36000);
  constexpr unsigned period=36000;
  const auto loopAudio=renderRange(*loopEngine,period*3);
  for(unsigned cycle=0;cycle<3;++cycle){
   const auto pass=std::span<const float>(loopAudio).subspan(cycle*period*2,period*2);
   verifyPair(pass.subspan(3000*2,8192*2),-100);
   verifyPair(pass.subspan(25000*2,8192*2),50);
  }
  loopEngine->stopProcessing();
  auto trimmed=loadProject(file);
  trimmed.clips[0].sourceOffset=Beat(7,4);
  trimmed.clips[0].length=Beat(2);
  auto trimEngine=std::make_unique<AudioEngine>();
  trimEngine->prepare(trimmed,path.parent_path(),48000,true,isolated?host:std::filesystem::path{});
  verifyPair(renderRange(*trimEngine,8192),-100);
  trimEngine->stopProcessing();

  auto &controlPattern=trimmed.patterns[0];
  controlPattern.notes.clear();
  controlPattern.midiControls.clear();
  controlPattern.pluginInputStates.clear();
  const auto controlPlan=compilePlayback(trimmed,48000);
  const auto replay=compileProgramClipReplayPlan(trimmed,controlPlan,48000,{});
  check(replay.prefixFrames==42016,"Master-only trimmed clip was omitted from private preroll");
  const auto initialBend=std::find_if(replay.plan->midiEvents.begin(),replay.plan->midiEvents.end(),
    [](const auto &event){return event.kind==3 && event.masterCents==100;});
  check(initialBend!=replay.plan->midiEvents.end() && initialBend->frame<replay.prefixFrames,
        "Master-only preroll lost the original manager event");
  std::cout<<"PASS project master trimmed SDK tails and master-only preroll"<<std::endl;
  std::cout<<"PASS project master seek at two offsets and three loop passes; both pedal-held pitches match the forward oracle"<<std::endl;
  engine->stopProcessing();std::cout<<"PASS project master SDK upper="<<upper<<" isolated="<<isolated<<" initial="<<initialHistory<<" Program handoff/full-Hz onset/member curve/released tails/pedal-up and callback C++ allocations=0\n";
 }
 return 0;
}
static int projectExpressionCases(const std::filesystem::path &host,const std::filesystem::path &path,const std::filesystem::path &output,bool native=false,unsigned pedalMode=0,bool combined=false){
 std::filesystem::create_directories(output);
 for(bool isolated:{false,true})for(bool upper:{false,true})for(bool initialHistory:{false,true}){
  auto seed=makePlugin(path,48000,0,{});check(seed->configureMpeOutput({upper,7,24}),"Project expression zone setup failed");
  if(native)check(seed->supportsPressure() && seed->supportsBrightness() && !seed->supportsMpeMasterExpression(false) && !seed->supportsMpeMasterExpression(true),"Native calibration selected the MPE fallback");
  Document d;d.channels.resize(1);d.patterns.resize(1);d.clips.resize(1);d.patterns[0].notes.clear();d.bpm=120;d.tempo.clear();d.masterGain=1;d.channels[0].kind="clap";d.channels[0].asset=pathToUtf8(path);d.channels[0].pluginState=capturePluginState(*seed);d.channels[0].gain=1;d.channels[0].mixer=0;d.mixer[0].gain=1;
  const auto channel=d.channels[0].id;auto &pattern=d.patterns[0];auto &clip=d.clips[0];clip.length=Beat(4);clip.channelId=channel;
  Note old{newId(),Beat{},Beat(1,2),Pitch{PitchBinding::AbsoluteHz,431},1,channel};old.midiChannel=2;old.pressureCurve={{Beat{},25./127,true}};old.brightnessCurve={{Beat{},25./127,true}};
  Note next{newId(),Beat(3,4),Beat(3,4),Pitch{PitchBinding::AbsoluteHz,445},1,channel};next.midiChannel=2;next.pressureCurve={{Beat{},93./127,true}};next.brightnessCurve={{Beat{},90./127,true}};pattern.notes={old,next};
  pattern.midiControls={{newId(),Beat{},channel,2,64,127,false},{newId(),Beat(3,4),channel,2,5,0,false,MidiControlKind::ProgramChange},{newId(),Beat(3),channel,2,64,0,false}};
  if(pedalMode){
   pattern.midiControls.clear();
   if(pedalMode>1)pattern.midiControls.push_back({newId(),Beat{},channel,2,64,127,false});
   pattern.midiControls.push_back({newId(),Beat(1,4),channel,2,66,127,false});
   pattern.midiControls.push_back({newId(),Beat(3,4),channel,2,5,0,false,MidiControlKind::ProgramChange});
   if(pedalMode>1)pattern.midiControls.push_back({newId(),Beat(7,4),channel,2,pedalMode==2?64u:66u,0,false});
   pattern.midiControls.push_back({newId(),Beat(3),channel,2,pedalMode==3?64u:66u,0,false});
  }
  const bool lateBoth=pedalMode==0 || pedalMode==3;
  pattern.masterExpression={{newId(),Beat{},channel,2,32./127,false},{newId(),Beat{},channel,2,64./127,true},{newId(),Beat(1),channel,2,96./127,false},{newId(),Beat(1),channel,2,100./127,true},{newId(),Beat(2),channel,2,1,false},{newId(),Beat(2),channel,2,0,true}};
  if(combined)pattern.masterPitch={{newId(),Beat{},channel,2,100},{newId(),Beat(1),channel,2,-100},{newId(),Beat(2),channel,2,50}};
  if(initialHistory)pattern.pluginInputStates={{channel,"clap",pathToUtf8(path),0,d.channels[0].pluginState,{}}};
  const auto file=output/(std::to_string(isolated)+"-"+std::to_string(upper)+"-"+std::to_string(initialHistory)+".cwv");saveProject(d,file);check(loadProject(file)==d,"Project expression roundtrip changed data");
  auto engine=std::make_unique<AudioEngine>();engine->prepare(loadProject(file),path.parent_path(),48000,true,isolated?host:std::filesystem::path{});
  probe::Allocations trace;
  auto render=[&](AudioEngine &source,unsigned frames){std::vector<float> audio(frames*2);for(unsigned at=0;at<frames;at+=256){probe::enter(&trace);source.process(audio.data()+at*2,std::min(256u,frames-at));probe::leave();check(!source.takePluginProcessingError(),"Project expression SDK rendering failed");}return audio;};
  auto quantized=[native](double hz){if(native)return hz;const auto midi=69+12*std::log2(hz/440);const auto key=std::lround(midi);return 440*std::exp2((key-69+std::lround((midi-key)*8192/24)*24./8192)/12);};
  auto expected=[](unsigned ownPressure,unsigned ownBrightness,unsigned pressure,unsigned brightness){return Note::velocityPlaybackGain*.1*(1+std::max(ownPressure,pressure)/127.+std::clamp((int(ownBrightness)+int(brightness)-64)/127.,0.,1.));};
  std::string phase="forward";
  auto verify=[&](std::span<const float> audio,unsigned pressure,unsigned brightness,bool both){const auto cents=combined?(pressure==32?100.:pressure==96?-100.:50.):0.;const auto factor=std::exp2(cents/1200);const auto levels=twoToneLevels(audio,quantized(431)*factor,quantized(445)*factor);const auto a=expected(25,25,pressure,brightness),b=both?expected(93,90,pressure,brightness):0;if(std::abs(levels[0]-a)>=1e-6 || std::abs(levels[1]-b)>=1e-6)std::cerr<<"PROJECT_EXPRESSION phase="<<phase<<" isolated="<<isolated<<" upper="<<upper<<" history="<<initialHistory<<" observed="<<levels[0]<<","<<levels[1]<<" expected="<<a<<","<<b<<"\n";check(std::abs(levels[0]-a)<1e-6 && std::abs(levels[1]-b)<1e-6,"Project manager expression lost old/new preset pedal tail or altered member values");};
  const auto audio=render(*engine,96000);verify(std::span(audio).subspan(3000*2,8192*2),32,64,false);verify(std::span(audio).subspan(26000*2,8192*2),96,100,true);verify(std::span(audio).subspan(61000*2,8192*2),127,0,lateBoth);for(float sample:std::span(audio).subspan(80000*2,8192*2))check(std::abs(sample)<1e-8,"Project expression pedal-up left stuck voices");
  engine->stopProcessing();
  for(unsigned frame:{pedalMode?26000u:38000u,61000u}){phase="seek-"+std::to_string(frame);engine->seek(frame);const auto position=render(*engine,8192);verify(position,frame==61000?127:96,frame==61000?0:100,frame==61000?lateBoth:true);engine->stopProcessing();}
  phase="loop";auto looping=loadProject(file);looping.loopRange=true;looping.loopStart=pedalMode?Beat(2):Beat(3,2);looping.loopEnd=Beat(3);auto loopEngine=std::make_unique<AudioEngine>();loopEngine->setLoop(true);loopEngine->prepare(looping,path.parent_path(),48000,true,isolated?host:std::filesystem::path{});const unsigned loopStart=pedalMode?48000:36000,loopFrames=pedalMode?24000:36000;loopEngine->seek(loopStart);const auto loopAudio=render(*loopEngine,loopFrames*3);
  for(unsigned pass=0;pass<3;++pass){const auto cycle=std::span(loopAudio).subspan(pass*loopFrames*2,loopFrames*2);if(pedalMode)verify(cycle.subspan(3000*2,8192*2),127,0,lateBoth);else{verify(cycle.subspan(3000*2,8192*2),96,100,true);verify(cycle.subspan(25000*2,8192*2),127,0,true);}}loopEngine->stopProcessing();
  phase="trim";auto trimmed=loadProject(file);trimmed.clips[0].sourceOffset=Beat(7,4);trimmed.clips[0].length=Beat(2);auto trimEngine=std::make_unique<AudioEngine>();trimEngine->prepare(trimmed,path.parent_path(),48000,true,isolated?host:std::filesystem::path{});const auto latency=trimEngine->latencyFrames();const auto trimAudio=render(*trimEngine,4096+latency);
  std::cout<<"Expression trim reported latency="<<latency<<" isolated="<<isolated<<std::endl;
  verify(std::span(trimAudio).subspan(latency*2,4096*2),96,100,lateBoth);trimEngine->stopProcessing();
  auto controls=trimmed;controls.patterns[0].notes.clear();controls.patterns[0].midiControls.clear();controls.patterns[0].pluginInputStates.clear();const auto controlPlan=compilePlayback(controls,48000);const auto replay=compileProgramClipReplayPlan(controls,controlPlan,48000,{});check(replay.prefixFrames==42016 && std::any_of(replay.plan->midiEvents.begin(),replay.plan->midiEvents.end(),[&](const auto &e){return e.kind==4 && e.frame<replay.prefixFrames;}),"Expression-only clip omitted source preroll");
  auto dense=loadProject(file);auto &events=dense.patterns[0].masterExpression;events.erase(events.begin()+2,events.end());for(unsigned i=0;i<1101;++i)events.push_back({newId(),Beat(1),channel,2,double(i%128)/127,false});const auto densePlan=compilePlayback(dense,48000);check(std::count_if(densePlan.midiEvents.begin(),densePlan.midiEvents.end(),[](const auto &e){return e.kind==4 && e.frame==24000;})==1,"Same-frame manager expression was not coalesced");
  if(combined){
   const auto wav=output/("combined-"+std::to_string(isolated)+"-"+std::to_string(upper)+"-"+std::to_string(initialHistory)+"-"+newId()+".wav");
   exportWav(d,path.parent_path(),wav,48000,nullptr,0,WavEncoding::Float32,false,-100,.5,nullptr,isolated?host:std::filesystem::path{});
   const auto saved=SampleAsset::load(wav);const auto offset=engine->latencyFrames();
   check(saved.frames()==96000 && offset<96000,"Combined expression WAV length or latency mismatch");
   double error=0;for(unsigned i=0;i<96000-offset;++i)for(unsigned side=0;side<2;++side)
    error=std::max(error,std::abs(double(saved.stereo[i*2+side])-audio[(i+offset)*2+side]));
   check(error<1e-6,"Combined expression WAV differs from the internal playback stream");
   for(auto value:std::span(saved.stereo).subspan((96000-offset)*2))check(std::abs(value)<1e-8,"Combined expression WAV retained unexpected tail");
   check(loadProject(file)==d,"Combined expression playback/export changed the source project");
   std::cout<<"COMBINED_MPE_WAV maxError="<<error<<" latency="<<offset<<" frames="<<saved.frames()<<'\n';
  }
  check(!trace.allocations && !trace.deallocations,"Project expression callbacks allocated/reclaimed host C++ objects");
  std::cout<<"PASS project expression combined="<<combined<<" pedalMode="<<pedalMode<<" native="<<native<<" upper="<<upper<<" isolated="<<isolated<<" initialHistory="<<initialHistory<<": old/new preset tails, seek, three loops, crop/control-only preroll, same-frame coalescing, save/reopen; callback new/delete=0\n";
 }
 return 0;
}
static int nativeExpressionResetCases(const std::filesystem::path &host,const std::filesystem::path &path){
 for(bool isolated:{false,true}){
  auto sdk=isolated?makeRemotePlugin(host,path,48000,0,{}):makePlugin(path,48000,0,{});sdk->setOfflineRender(true);check(sdk->configureProjectMidiSource(2,true),"Native reset source binding failed");
  const MidiControlAddress address{9,2};std::vector<PreparedProgramInstrument::Receiver> receivers;receivers.push_back({1,address,{},UINT64_MAX,std::move(sdk)});auto source=std::make_unique<PreparedProgramInstrument>(std::move(receivers));
  check(source->setPlaybackMasterExpression(address,.5,false) && source->setPlaybackMasterExpression(address,.7,true) && source->restoreMidiProgramReceiverState(address,{},1) && source->controlChange(address,64,127),"Native reset context setup failed");
  check(source->startMidiNoteInProgramReceiver(1,11,431,1,{},address) && source->setPressure(11,.25) && source->setBrightness(11,.2) && source->startMidiNoteInProgramReceiver(1,21,445,1,{},address) && source->setPressure(21,.75) && source->setBrightness(21,.8),"Native reset voice setup failed");
  probe::Allocations trace;std::uint64_t frame=0;
  auto render=[&]{std::vector<float> audio(8192*2);for(unsigned at=0;at<8192;at+=256){source->setEventProjectFrame(frame);probe::enter(&trace);source->render(audio.data()+at*2,256);probe::leave();check(!source->takeProcessingError(),"Native reset rendering failed");frame+=256;}return twoToneLevels(audio,431,445);};
  render();source->noteOff(11);check(source->isNoteHeld(11),"Native pedal lifetime did not retain the expression address");auto before=render();check(before[0]>.1 && before[1]>.1,"Native reset test lacks both voices");
  probe::enter(&trace);const auto reset=source->controlChange(address,121,0);probe::leave();check(reset,"Native expression reset rejected");
  auto after=render();check(after[0]<1e-6 && std::abs(after[1]-.1*(1+64./127))<1e-6 && !source->isNoteHeld(11) && source->isNoteHeld(21),"Native reset retained a pedal tail or stale member expression");
  probe::enter(&trace);const auto changed=source->setPlaybackMasterExpression(address,1,false) && source->setPlaybackMasterExpression(address,1,true);probe::leave();check(changed,"Post-reset master update rejected");
  after=render();check(after[0]<1e-6 && std::abs(after[1]-.3)<1e-6,"Post-reset master restored stale member values");
  source->noteOff(21);after=render();check(after[0]<1e-6 && after[1]<1e-6,"Native reset left a stuck note");source->stopProcessing();
  check(!trace.allocations && !trace.deallocations,"Native reset/control/render allocated/reclaimed C++ objects");
 }
 std::cout<<"PASS native expression CC121: released pedal tail ends, held member and manager become neutral, later manager does not resurrect stale member values; direct/isolated and callback new/delete=0\n";return 0;
}
static int unsupportedExpressionCases(const std::filesystem::path &host,const std::filesystem::path &path){
 for(bool isolated:{false,true}){
  Document d;d.channels[0].kind="clap";d.channels[0].asset=pathToUtf8(path);d.channels[0].pluginState.clear();d.patterns[0].notes.clear();
  d.patterns[0].masterExpression={{newId(),Beat{},d.channels[0].id,0,.5,false}};const auto original=d;
  auto engine=std::make_unique<AudioEngine>();bool rejected=false;
  try{engine->prepare(d,path.parent_path(),48000,true,isolated?host:std::filesystem::path{});}
  catch(const std::exception &error){rejected=std::string_view(error.what()).find("cannot preserve independent manager expression")!=std::string_view::npos;if(!rejected)std::cerr<<"Unexpected unsupported-expression error: "<<error.what()<<'\n';}
  check(rejected && d==original,"Expressionless plugin did not reject independent manager events before processing or changed original data");
 }
 std::cout<<"PASS expressionless plugin rejected independent manager events during stopped preparation; direct/isolated and original document unchanged\n";return 0;
}
// Tests a third-party instrument's PCM, without assuming the SDK promises
// that every patch responds to pressure and brightness.
static std::vector<float> renderRealExpression(IInstrument &source,unsigned frames,unsigned opening=128){
    std::vector<float> pcm(frames*2);
    for(unsigned at=0;at<frames;){
        const auto count=std::min(at?128u:opening,frames-at);
        source.render(pcm.data()+2*at,int(count));
        check(!source.takeProcessingError(),"Real native note-expression render failed");
        at+=count;
    }
    check(std::all_of(pcm.begin(),pcm.end(),[](float sample){return std::isfinite(sample);}),
          "Real plugin produced nonfinite audio");
    return pcm;
}
static void configureSteinbergExpression(IInstrument &synth){
    const auto parameters=synth.parameters();
    const std::array<std::pair<std::string_view,double>,8> settings{{
        {"Noise Volume",0},{"Triangle Volume",0},{"Square Volume",0},{"Sinus Volume",.6},
        {"Master Volume",.32},{"Filter Frequency",.5},{"Frequency Mod Depth",.9},{"Filter Q",0}
    }};
    for(const auto &[name,value]:settings){
        const auto param=std::find_if(parameters.begin(),parameters.end(),
            [&](const auto &p){return p.name==name;});
        check(param!=parameters.end(),"Unexpected Steinberg Note Expression Synth parameter list");
        synth.setParameter(param->id,value);
    }
}
static int steinbergNoteExpression(const std::filesystem::path &host,const std::filesystem::path &path){
    constexpr double lower=430,upper=450;
    for(const bool isolated:{false,true}){
        auto synth=isolated?makeRemotePlugin(host,path,48000,0,{}):makePlugin(path,48000,0,{});
        check(synth->midiNoteChannelMask()==1 && synth->supportsLivePitch() &&
              synth->supportsPressure() && synth->supportsBrightness(),
              "Steinberg Note Expression Synth mappings unavailable");
        synth->setOfflineRender(true);
        configureSteinbergExpression(*synth);
        const auto render=[&]{
            return twoToneLevels(renderRealExpression(*synth,16384),lower,upper);
        };
        check(synth->noteOn(1,440,.8) && synth->noteOn(2,440,.8),
              "Steinberg Synth rejected same-key notes");
        // SDK 3.8.0's synth applies the Note On tuning field as octaves.
        // Start at zero cents and use its separate, correctly scaled expression.
        synth->setPitch(1,lower);
        synth->setPitch(2,upper);
        check(synth->setPressure(1,.25) && synth->setPressure(2,.25) &&
              synth->setBrightness(1,.8) && synth->setBrightness(2,.8),
              "Steinberg Synth rejected same-key expression setup");
        const auto both=render();
        check(synth->setPressure(1,.4),"Steinberg Synth pressure refused");
        const auto pressed=render();
        check(synth->setBrightness(2,.15),"Steinberg Synth brightness refused");
        const auto filtered=render();
        check(synth->setPressure(1,.25) && synth->setBrightness(2,.8),
              "Steinberg Synth expression reset refused");
        const auto reset=render();
        synth->noteOff(2);
        const auto released=render();
        std::cout<<"STEINBERG_EXPRESSION isolated="<<isolated
                 <<" lower="<<both[0]<<','<<pressed[0]<<','<<filtered[0]<<','<<reset[0]<<','<<released[0]
                 <<" upper="<<both[1]<<','<<pressed[1]<<','<<filtered[1]<<','<<reset[1]<<','<<released[1]<<'\n';
        const auto nearAmplitude=[](double value,double expected){
            return std::abs(value-expected)<=expected*.06;
        };
        check(both[0]>.001 && both[1]>.001 && pressed[0]>both[0]*1.2 && nearAmplitude(pressed[1],both[1]),
              "Steinberg Synth pressure did not isolate the first of two same-key notes");
        check(nearAmplitude(filtered[0],pressed[0]) && filtered[1]<pressed[1]*.75,
              "Steinberg Synth brightness did not isolate the second of two same-key notes");
        check(nearAmplitude(reset[0],both[0]) && nearAmplitude(reset[1],both[1]) &&
              nearAmplitude(released[0],both[0]) && released[1]<both[1]*.06 && synth->isNoteHeld(1),
              "Steinberg Synth reset or release left stale expression on the other note");
        synth->noteOff(1);
        const auto quarter=standardHz(72)*std::exp2(1./24);
        const auto flat=standardHz(73);
        check(synth->noteOn(3,quarter,.8) && synth->noteOn(4,flat,.8),
              "Steinberg Synth rejected the quarter-tone and its adjacent semitone");
        const auto onset=twoToneLevels(renderRealExpression(*synth,16384),quarter,flat);
        check(onset[0]>.001 && onset[1]>.001,
              "Steinberg Synth collapsed the quarter-tone and its adjacent semitone");
        synth->noteOff(3);
        synth->noteOff(4);
        synth->stopProcessing();
    }
    return 0;
}
static void steinbergProjectExpression(const std::filesystem::path &host,const std::filesystem::path &path,
                                     const std::filesystem::path &output,unsigned pedal){
    constexpr double lowHz=430,highHz=450;
    constexpr unsigned rate=48000,beatFrames=rate/2,tailOffset=beatFrames/2;
    auto seed=makePlugin(path,rate,0,{});
    check(seed->midiNoteChannelMask()==1 && seed->supportsLivePitch() && seed->supportsPressure() &&
          seed->supportsBrightness(),"Steinberg project requires all three native note expressions");
    const auto capabilities=seed->midiCCCapabilities();
    check((pedal==66 || !capabilities.supports(0,64)) && (pedal==64 || !capabilities.supports(0,66)),
          "Steinberg fixture no longer exercises an unmapped pedal");
    seed->setOfflineRender(true);
    configureSteinbergExpression(*seed);
    const auto state=capturePluginState(*seed);
    seed.reset();

    Document project;
    project.bpm=120;
    project.masterGain=1;
    auto &track=project.channels.front();
    track.kind="vst3";
    track.asset=pathToUtf8(path);
    track.pluginState=state;
    auto &clip=project.clips.front();
    clip.channelId=track.id;
    clip.length=Beat(4);
    project.loopRange=true;
    project.loopStart=Beat(2);
    project.loopEnd=Beat(7,2);

    auto &pattern=project.patterns.front();
    Note low{newId(),Beat{},Beat(4),Pitch{PitchBinding::AbsoluteHz,440},.8,track.id};
    Note high{newId(),Beat{},Beat(3,2),Pitch{PitchBinding::AbsoluteHz,440},.8,track.id};
    low.midiChannel=high.midiChannel=0;
    // The SDK example interprets the Note On tuning field as octaves. Keep
    // equal unbent onsets and split the same-key voices by live expression.
    low.pitchCurve={{Beat{},0,true},{Beat(1,4),1200*std::log2(lowHz/440),true}};
    high.pitchCurve={{Beat{},0,true},{Beat(1,4),1200*std::log2(highHz/440),true}};
    low.pressureCurve=high.pressureCurve={{Beat{},.25,true}};
    low.brightnessCurve={{Beat{},.8,true}};
    high.brightnessCurve={{Beat{},.8,true},{Beat(2,3),.6,true}};
    pattern.notes={low,high};
    if(pedal){
        pattern.midiControls={
            {newId(),Beat(3,4),track.id,0,pedal,127,false},
            {newId(),Beat(3),track.id,0,pedal,0,false}
        };
    }else{
        pattern.midiControls={
            {newId(),Beat(3,4),track.id,0,64,127,false},
            {newId(),Beat(7,8),track.id,0,66,127,false},
            {newId(),Beat(9,4),track.id,0,64,0,false},
            {newId(),Beat(3),track.id,0,66,0,false}
        };
    }
    pattern.masterPitch={
        {newId(),Beat(1),track.id,0,100},
        {newId(),Beat(2),track.id,0,-100}
    };
    pattern.masterExpression={
        {newId(),Beat(1),track.id,0,.4,false},
        {newId(),Beat(1),track.id,0,.65,true},
        {newId(),Beat(5,4),track.id,0,.1,true},
        {newId(),Beat(2),track.id,0,.25,false},
        {newId(),Beat(2),track.id,0,64./127,true}
    };
    std::filesystem::create_directories(output);
    const auto file=output/("steinberg-combined-expression-"+std::to_string(pedal)+".cwv");
    saveProject(project,file);
    const auto reopened=loadProject(file);

    check(reopened==project,"VST3 combined manager and member data changed on reopen");

    for(bool isolated:{false,true}){
        auto engine=std::make_unique<AudioEngine>();
        engine->setLoop(false);
        engine->prepare(reopened,path.parent_path(),rate,true,isolated?host:std::filesystem::path{});
        check(engine->hasPreparedProgramSource(0),"VST3 project did not prepare its expression history");
        const auto latency=engine->latencyFrames();
        const auto read=[&](unsigned count,bool serviceLoop=false){
            std::vector<float> audio(count*2);
            for(unsigned at=0;at<count;at+=256){
                const auto block=std::min(256u,count-at);
                engine->process(audio.data()+at*2,block);
                if(serviceLoop){
                    engine->mainThreadTick();
                    // Exercise receiver refill at device pace. An unpaced
                    // offline burst can outrun an independent SDK worker.
                    if(isolated)std::this_thread::sleep_for(std::chrono::duration<double>(double(block)/rate));
                }
                if(engine->takePluginProcessingError()){
                    std::cerr<<"Steinberg project isolated="<<isolated<<" frame="<<at
                             <<" reason="<<engine->processingErrorReason()<<'\n';
                    throw std::runtime_error("VST3 project combined expression processing failed");
                }
            }
            return audio;
        };
        const auto measure=[](const std::vector<float> &audio,unsigned at,double cents){
            constexpr unsigned window=4096;
            check((at+window)*2<=audio.size(),"VST3 frequency window outside capture");
            const auto factor=std::exp2(cents/1200);
            return twoToneLevels(std::span(audio).subspan(at*2,window*2),lowHz*factor,highHz*factor);
        };
        const auto linear=read(4*beatFrames+latency);
        const auto baseline=measure(linear,latency+13000,0);
        const auto transposed=measure(linear,latency+25000,100);
        const auto filtered=measure(linear,latency+31000,100);
        const auto tail=measure(linear,latency+2*beatFrames+tailOffset,-100);
        const auto released=measure(linear,latency+80000,-100);
        std::cout<<"STEINBERG_PROJECT pedal="<<pedal<<" isolated="<<isolated
                 <<" baseline="<<baseline[0]<<','<<baseline[1]
                 <<" transposed="<<transposed[0]<<','<<transposed[1]
                 <<" filtered="<<filtered[0]<<','<<filtered[1]
                 <<" tail="<<tail[0]<<','<<tail[1]
                 <<" released="<<released[0]<<','<<released[1]<<'\n';
        check(baseline[0]>.001 && baseline[1]>.001 && transposed[0]>baseline[0]*1.2 &&
              transposed[1]>.001,"VST3 combined manager events did not reach both same-key voices");
        check(filtered[0]>.001 && filtered[1]<transposed[1]*.5,
              "VST3 independent manager brightness did not damp the upper voice");
        check(tail[0]>.001 && tail[1]>.001 && released[0]>.001 && released[1]<tail[1]*.06,
              "VST3 pedal did not preserve the shifted tail or isolate the surviving key");

        const auto verifyTail=[&](const std::array<double,2> &observed){
            for(unsigned note=0;note<2;++note)
                check(std::abs(observed[note]-tail[note])<tail[note]*.06,
                      "VST3 seek or loop changed the retained voice's combined expression");
        };
        engine->stopProcessing();
        engine->seek(2*beatFrames);
        verifyTail(measure(read(tailOffset+4096+latency),tailOffset+latency,-100));
        engine->stopProcessing();
        engine=std::make_unique<AudioEngine>();
        engine->setLoop(true);
        engine->prepare(reopened,path.parent_path(),rate,true,isolated?host:std::filesystem::path{});
        engine->seek(2*beatFrames);
        constexpr unsigned loopFrames=3*beatFrames/2;
        const auto looped=read(3*loopFrames+latency,true);
        for(unsigned iteration=0;iteration<3;++iteration)
            verifyTail(measure(looped,iteration*loopFrames+tailOffset+latency,-100));
        engine->stopProcessing();

        auto trimmed=reopened;
        trimmed.loopRange=false;
        trimmed.clips.front().sourceOffset=Beat(2);
        trimmed.clips.front().length=Beat(3,2);
        engine=std::make_unique<AudioEngine>();
        engine->setLoop(false);
        const auto worker=isolated?host:std::filesystem::path{};
        engine->prepare(trimmed,path.parent_path(),rate,true,worker);
        const auto trimLatency=engine->latencyFrames();
        const auto cropped=read(loopFrames+trimLatency);
        engine->stopProcessing();
        verifyTail(measure(cropped,tailOffset+trimLatency,-100));

        const auto wav=output/("steinberg-crop-"+std::to_string(pedal)+"-"+std::to_string(isolated)+"-"+newId()+".wav");
        exportWav(trimmed,path.parent_path(),wav,rate,nullptr,0,WavEncoding::Float32,
                  false,-100,.5,nullptr,worker);
        const auto exported=SampleAsset::load(wav);
        check(exported.frames()==loopFrames,"VST3 expression crop WAV changed duration");
        const auto maxError=[](std::span<const float> actual,std::span<const float> expected){
            check(actual.size()==expected.size(),"VST3 expression crop comparison size mismatch");
            double error=0;
            for(std::size_t i=0;i<actual.size();++i)
                error=std::max(error,std::abs(double(actual[i])-expected[i]));
            return error;
        };
        const auto cropPcm=std::span(cropped).subspan(trimLatency*2,loopFrames*2);
        const auto linearPcm=std::span(linear).subspan((2*beatFrames+latency)*2,loopFrames*2);
        const auto cropError=maxError(cropPcm,linearPcm);
        const auto wavError=maxError(exported.stereo,cropPcm);
        std::cout<<"STEINBERG_CROP pedal="<<pedal<<" isolated="<<isolated
                 <<" frames="<<loopFrames<<" latency="<<trimLatency
                 <<" linearError="<<cropError<<" wavError="<<wavError<<'\n';
        check(cropError<=1e-6 && wavError<=1e-6,"VST3 expression crop, project playback and WAV PCM diverged");
        check(loadProject(file)==reopened,"VST3 crop and export changed the saved source project");
    }
}
#ifdef _WIN32
static int steinbergDeviceExpression(const std::filesystem::path &host,const std::filesystem::path &path){
    // Like the SDL desktop owner, keep COM alive until the last VSTGUI
    // factory is released, even after teardown of an individual endpoint.
    struct Apartment {
        HRESULT result=CoInitializeEx(nullptr,COINIT_APARTMENTTHREADED);
        ~Apartment(){if(SUCCEEDED(result))CoUninitialize();}
    } apartment;
    check(SUCCEEDED(apartment.result),"Cannot initialize the device probe COM apartment");
    constexpr unsigned rate=48000,stageFrames=12000,capacity=156000,packetCount=29;
    using Clock=std::chrono::steady_clock;
    struct Capture final:AudioCallbackObserver {
        AudioEngine *engine=nullptr;
        std::array<PluginEventClock::Snapshot,1024> blocks{};
        std::array<PreviewClockBlock,1024> scheduled{};
        PreviewClockBlock currentPreview;
        std::uint64_t currentMeasuredNs=0;
        bool recordingIntervalsValid=true;
        std::size_t blockCount=0;
        std::vector<float> pcm=std::vector<float>(capacity*2);
        std::atomic<unsigned> frames{0};
        std::atomic<std::uint64_t> anchorNs{0};
        unsigned anchorFrame=0;
        void enter() noexcept override {
            const auto frame=frames.load(std::memory_order_relaxed);
            if(frame<4800 || anchorNs.load(std::memory_order_relaxed))return;
            anchorFrame=frame;
            anchorNs.store(std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now().time_since_epoch()).count(),
                           std::memory_order_release);
        }
        void previewClock(const PreviewClockBlock &block,std::uint64_t measuredNs) noexcept override {
            currentPreview=block;
            currentMeasuredNs=measuredNs;
        }
        void leave(float *output,std::uint32_t count) noexcept override {
            PluginEventClock::Snapshot block;
            if(blockCount<blocks.size() && engine->latestMidiCallback(block) &&
               (!blockCount || blocks[blockCount-1].sequence!=block.sequence)){
                recordingIntervalsValid&=block.ns==currentPreview.ns &&
                    block.spanNs==currentPreview.advanced(count).ns-currentPreview.ns;
                scheduled[blockCount]=currentPreview;
                block.ns=currentMeasuredNs; // Keep the raw-arrival timing as the historical comparison.
                blocks[blockCount++]=block;
            }
            const auto frame=frames.load(std::memory_order_relaxed);
            const auto written=std::min(count,capacity-frame);
            std::copy_n(output,written*2,pcm.data()+frame*2);
            frames.store(frame+written,std::memory_order_release);
            std::fill_n(output,count*2,0.f);
        }
    };

    auto seed=makePlugin(path,rate,0,{});
    check(seed->midiNoteChannelMask()==1 && seed->supportsLivePitch() && seed->supportsPressure() &&
          seed->supportsBrightness(),"Device fixture requires single-channel VST3 note expression");
    configureSteinbergExpression(*seed);
    const auto state=capturePluginState(*seed);
    seed.reset();
    for(bool isolated:{false,true})for(bool upper:{false,true}){
        Capture capture;
        auto engine=std::make_unique<AudioEngine>();
        MiniaudioBackend device(*engine);
        check(device.sampleRate()==rate,"Steinberg device case requires a 48 kHz endpoint");
        capture.engine=engine.get();
        device.enableTiming(true);
        device.attachObserver(&capture);
        Document project;
        project.patterns.front().notes.clear();
        project.masterGain=1;
        auto &track=project.channels.front();
        track.kind="vst3";
        track.asset=pathToUtf8(path);
        track.pluginState=state;
        engine->prepare(project,path.parent_path(),rate,false,isolated?host:std::filesystem::path{},device.pluginBridgeFrames());
        engine->setAuditionOnly(true);
        const unsigned manager=upper?15:0,low=upper?14:1,high=upper?13:2;
        MidiPerformance performance;
        for(const auto message:{MidiMessage{176|manager,101,0},MidiMessage{176|manager,100,6},
                                MidiMessage{176|manager,6,2}})
            performance.dispatch(message,[](MidiAction){});
        std::array<double,128> keys{};
        keys[69]=440;
        engine->configureMidiInput(0,keys,performance,0);
        engine->mainThreadTick();
        check(!engine->takePluginRestartRequests(),"Steinberg device fixture requested a startup restart");
        device.start();
        const auto deadline=Clock::now()+std::chrono::seconds(8);
        const auto wait=[&](const auto &ready){
            while(!ready() && Clock::now()<deadline && device.running()){
                engine->mainThreadTick();
                if(engine->takePluginProcessingError() || engine->takeMidiInputFailure() || engine->takePluginRestartRequests())
                    throw std::runtime_error("Steinberg WASAPI MIDI failed: "+engine->processingErrorReason());
                std::this_thread::sleep_for(std::chrono::milliseconds(2));
            }
            check(ready(),"Steinberg WASAPI MIDI capture timed out");
        };
        wait([&]{return capture.anchorNs.load(std::memory_order_acquire)!=0;});
        constexpr unsigned lead=9600;
        const auto startNs=capture.anchorNs.load(std::memory_order_acquire)+200000000;
        const auto startFrame=capture.anchorFrame+lead;
        std::array<std::uint64_t,packetCount> stamps{};
        unsigned sent=0;
        const auto send=[&](unsigned stage,unsigned status,unsigned a,unsigned b=0){
            const auto timestamp=startNs+std::uint64_t(stage)*stageFrames*1000000000/rate;
            check(sent<stamps.size(),"Too many device MPE messages for the trace");
            check(engine->enqueueMidiInput({status|(a<<8)|(b<<16),0,timestamp}),"Device MPE MIDI event was rejected");
            stamps[sent++]=timestamp;
        };
        const auto bend=[&](unsigned stage,unsigned channel,double hz){
            const auto value=unsigned(std::lround(8192+std::log2(hz/440)*8192/4));
            send(stage,224|channel,value&127,value>>7);
            return 440*std::exp2((double(value)-8192)*4/8192);
        };
        const auto lowHz=bend(0,low,430),highHz=bend(0,high,450);
        for(auto member:{low,high}){
            send(0,208|member,32);
            send(0,176|member,74,102);
            send(0,144|member,69,102);
        }
        const auto movedHz=bend(1,high,467);
        send(1,208|high,51);
        send(2,176|high,74,19);
        send(3,176|high,74,102);
        send(3,176|manager,64,127);
        send(3,176|manager,66,127);
        send(3,128|high,69);
        send(4,176|manager,64,0);
        send(4,224|manager,0,96);
        // The old high note is still held by sostenuto when its input
        // member receives a different bent note using the same MIDI key.
        const auto reusedHz=bend(5,high,438);
        send(5,208|high,32);
        send(5,176|high,74,102);
        send(5,144|high,69,102);
        send(6,208|manager,70);
        send(7,176|manager,74,0);
        send(8,208|manager,0);
        send(8,176|manager,74,64);
        send(8,176|high,74,45);
        send(9,176|manager,66,0);
        send(10,128|high,69);
        send(10,128|low,69);
        const auto enqueuedNs=std::uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(
            Clock::now().time_since_epoch()).count());
        check(sent==stamps.size() && enqueuedNs<stamps.front(),"Device MPE messages must all be queued before their timestamps");

        constexpr unsigned measureOffset=5500,measureFrames=4096;
        const auto window=[&](unsigned stage){
            const auto at=startFrame+stage*stageFrames+measureOffset;
            return std::span<const float>(capture.pcm).subspan(at*2,measureFrames*2);
        };
        const auto last=startFrame+10*stageFrames+measureOffset+measureFrames;
        check(last<=capacity,"Device MPE windows exceed the capture capacity");
        wait([&]{return capture.frames.load(std::memory_order_acquire)>=last;});
        check(device.stop(),"Steinberg WASAPI device did not stop");
        const auto midi=engine->midiInputTiming();
        const auto timing=device.callbackTiming();
        const auto events=device.deviceEvents();
        check(timing.coherent && timing.callbacks && !timing.overBudget && events.started==1 &&
              !events.unexpectedStops && !events.rerouted && !events.interruptionBegan &&
              midi.received==sent && midi.dispatched==sent && !midi.rejectedNotes &&
              !engine->takeMidiInputFailure() && !engine->takePluginProcessingError() && !engine->takePluginRestartRequests() &&
              std::all_of(capture.pcm.begin(),capture.pcm.begin()+last*2,[](float s){return std::isfinite(s);}),
              "Steinberg WASAPI lost MIDI packets, failed the session or exceeded the callback period");
        check(capture.blockCount>1 && capture.blockCount<capture.blocks.size() && capture.recordingIntervalsValid,
              "Incomplete WASAPI MIDI clock trace or recording sample interval mismatch");
        const auto blocks=std::span(capture.blocks).first(capture.blockCount);
        unsigned clockGaps=0;
        std::uint64_t maxGapNs=0,previousEndNs=0,previousScheduledEnd=0;
        for(std::size_t i=0;i<blocks.size();++i){
            const auto &block=blocks[i];
            const auto &scheduled=capture.scheduled[i];
            check(scheduled.nsPerFrame>0 && block.rate==1e9/scheduled.nsPerFrame && block.frames &&
                  (!i || (block.sequence==blocks[i-1].sequence+1 && block.ns>=blocks[i-1].ns)),
                  "WASAPI MIDI clock blocks have a mismatched rate or sequence");
            if(i && block.ns>previousEndNs){
                ++clockGaps;
                maxGapNs=std::max(maxGapNs,block.ns-previousEndNs);
            }
            // A timestamp rounding to the block's end is consumed by the next callback.
            previousEndNs=block.ns+std::uint64_t(std::ceil((double(block.frames)-.5)*1e9/rate));
            check(!i || scheduled.ns==previousScheduledEnd,
                  "WASAPI preview schedule is discontinuous without a device interruption");
            previousScheduledEnd=scheduled.advanced(std::uint32_t(block.frames)).ns;
        }
        const auto predictLate=[&](bool scheduled){
            unsigned count=0;
            std::uint64_t maximumNs=0;
            for(const auto timestamp:stamps){
                std::size_t i=0;
                for(;i<blocks.size();++i){
                    const auto time=scheduled?capture.scheduled[i]:PreviewClockBlock{blocks[i].ns,1e9/rate};
                    if(timestamp>time.ns &&
                       std::uint64_t(std::llround(double(timestamp-time.ns)/time.nsPerFrame))>=blocks[i].frames)continue;
                    if(timestamp<time.ns && double(time.ns-timestamp)>.5*time.nsPerFrame){
                        ++count;
                        maximumNs=std::max(maximumNs,time.ns-timestamp);
                    }
                    break;
                }
                check(i<blocks.size(),"WASAPI callback trace did not reach a queued MIDI timestamp");
            }
            return std::pair{count,maximumNs};
        };
        const auto [rawLate,rawMaxNs]=predictLate(false);
        const auto [predictedLate,predictedMaxNs]=predictLate(true);
        std::cout<<"WASAPI_MIDI_CLOCK isolated="<<isolated<<" upper="<<upper
                 <<" prequeued="<<sent<<" blocks="<<blocks.size()<<" firstBlockFrames="<<blocks.front().frames
                 <<" gaps="<<clockGaps<<" maxGapNs="<<maxGapNs
                 <<" rawLate="<<rawLate<<" rawMaxNs="<<rawMaxNs
                 <<" scheduledLate="<<predictedLate<<" reportedLate="<<midi.late
                 <<" scheduledMaxNs="<<predictedMaxNs<<" reportedMaxNs="<<midi.maxLatenessNs<<std::endl;
        check(!predictedLate && !midi.late && !predictedMaxNs && !midi.maxLatenessNs,
              "WASAPI preview schedule reported a prequeued MIDI message as late");

        const auto shift=std::exp2(1./12);
        const auto initial=twoToneLevels(window(0),lowHz,highHz);
        const auto pressed=twoToneLevels(window(1),lowHz,movedHz);
        const auto filtered=twoToneLevels(window(2),lowHz,movedHz);
        const auto held=twoToneLevels(window(3),lowHz,movedHz);
        const auto shifted=twoToneLevels(window(4),lowHz*shift,movedHz*shift);
        const std::array pitches{lowHz*shift,movedHz*shift,reusedHz*shift};
        const auto reused=threeToneLevels(window(5),pitches);
        const auto managerPressure=threeToneLevels(window(6),pitches);
        const auto managerBrightness=threeToneLevels(window(7),pitches);
        const auto memberBrightness=threeToneLevels(window(8),pitches);
        const auto released=threeToneLevels(window(9),pitches);
        const auto nearAmplitude=[](double value,double expected){return std::abs(value-expected)<expected*.12;};
        std::cout<<"STEINBERG_MPE_WASAPI isolated="<<isolated<<" upper="<<upper
                 <<" rate="<<rate<<" period="<<device.period()<<" bridge="<<(isolated?device.pluginBridgeFrames():0)
                 <<" callbacks="<<timing.callbacks<<" overBudget="<<timing.overBudget
                 <<" packets="<<midi.dispatched<<" late="<<midi.late
                 <<" initial="<<initial[0]<<','<<initial[1]<<" pressed="<<pressed[0]<<','<<pressed[1]
                 <<" filtered="<<filtered[0]<<','<<filtered[1]<<" held="<<held[0]<<','<<held[1]
                 <<" shifted="<<shifted[0]<<','<<shifted[1]
                 <<" reused="<<reused[0]<<','<<reused[1]<<','<<reused[2]
                 <<" managerPressure="<<managerPressure[0]<<','<<managerPressure[1]<<','<<managerPressure[2]
                 <<" managerBrightness="<<managerBrightness[0]<<','<<managerBrightness[1]<<','<<managerBrightness[2]
                 <<" memberBrightness="<<memberBrightness[0]<<','<<memberBrightness[1]<<','<<memberBrightness[2]
                 <<" released="<<released[0]<<','<<released[1]<<','<<released[2]<<" outputMuted=1"<<std::endl;
        check(initial[0]>.001 && initial[1]>.001 && pressed[1]>initial[1]*1.15 &&
              filtered[1]<pressed[1]*.75 && nearAmplitude(held[1],pressed[1]),
              "Device VST3 note-on tuning or member pressure/brightness did not reach the selected note");
        for(double a:{pressed[0],filtered[0],held[0],shifted[0],reused[0],memberBrightness[0],released[0]})
            check(nearAmplitude(a,initial[0]),"Device MPE edit changed the other same-key voice");
        check(nearAmplitude(shifted[1],held[1]) && nearAmplitude(reused[1],held[1]) &&
              nearAmplitude(reused[2],initial[1]),"Device MPE member reuse changed the sostenuto tail or the new note");
        for(std::size_t i=0;i<pitches.size();++i)
            check(managerPressure[i]>reused[i]*1.15 && managerBrightness[i]<managerPressure[i]*.8,
                  "Device manager pressure or brightness missed a held or active note");
        check(nearAmplitude(memberBrightness[1],held[1]) && memberBrightness[2]<reused[2]*.8 &&
              memberBrightness[2]>.0001 && nearAmplitude(released[2],memberBrightness[2]) && released[1]<held[1]*.06,
              "Device member brightness leaked to the old tail or pedal-up lost the wrong voice");
        for(float sample:window(10))check(std::abs(sample)<1e-6f,"Device MPE left a sounding note after key release");
    }
    return 0;
}
#endif

static int steinbergLiveExpression(const std::filesystem::path &host,const std::filesystem::path &path,
                                   const std::filesystem::path &output){
    constexpr unsigned rate=48000;
    auto seed=makePlugin(path,rate,0,{});
    check(seed->midiNoteChannelMask()==1 && seed->supportsLivePitch() && seed->supportsPressure() &&
          seed->supportsBrightness(),"Steinberg live fixture requires single-channel native expression");
    seed->setOfflineRender(true);
    configureSteinbergExpression(*seed);
    const auto state=capturePluginState(*seed);
    seed.reset();

    for(bool isolated:{false,true})for(bool upper:{false,true}){
        Document project;
        project.patterns.front().notes.clear();
        project.masterGain=1;
        auto &track=project.channels.front();
        track.kind="vst3";
        track.asset=pathToUtf8(path);
        track.pluginState=state;
        auto engine=std::make_unique<AudioEngine>();
        engine->prepare(project,path.parent_path(),rate,true,isolated?host:std::filesystem::path{});
        engine->setAuditionOnly(true);

        const unsigned manager=upper?15:0;
        const unsigned lowMember=upper?14:1;
        const unsigned highMember=upper?13:2;
        MidiPerformance performance;
        for(const auto message:{MidiMessage{176|manager,101,0},MidiMessage{176|manager,100,6},
                                MidiMessage{176|manager,6,2}})
            performance.dispatch(message,[](MidiAction){});
        std::array<double,128> keys{};
        keys[69]=440;
        engine->configureMidiInput(0,keys,performance,0);
        const std::string captureId="steinberg-live-mpe";
        MidiTakeRecorder take(track.id,0,true);
        std::uint64_t frame=0,order=0;
        const auto beat=[&]{return 2*double(frame)/rate;};
        const auto timestamp=[&]{return 100000000000ull+std::uint64_t(std::llround(double(frame)*1e9/rate));};
        const auto send=[&](unsigned status,unsigned a,unsigned b=0){
            check(engine->enqueueMidiInput({status|(a<<8)|(b<<16),0,timestamp()}),
                  "Steinberg live MIDI input enqueue failed");
            if(output.empty())return;
            std::uint64_t physicalOrder=0;
            performance.dispatch({status,a,b},[&](MidiAction event){
                if(event.on){
                    take.captureMasterPitch(event.sourceChannel,performance.masterPitchCents(event.sourceChannel),beat());
                    take.capture(event,beat(),keys[event.key],++order,captureId,performance.isMpeMember(event.sourceChannel));
                }else
                    take.capture(event,beat(),{},physicalOrder,captureId);
            },[&](MidiExpression event){
                if(event.pitch)take.capturePitch(event.id,event.pitchCents,beat());
                else take.captureExpression(event,beat(),true);
            },[&](MidiAction event){
                physicalOrder=++order;
                take.capturePhysicalRelease(event,beat(),physicalOrder,captureId,(status&240)==144);
            },[&](unsigned member,double cents){
                take.captureMasterPitch(member,cents,beat());
            },[&](unsigned member,double value,bool brightness){
                take.captureMasterExpression(member,value,brightness,beat());
            });
        };
        const auto render=[&]{
            std::vector<float> pcm(8192*2);
            for(unsigned at=0;at<8192;at+=128){
                engine->processInputAt(nullptr,0,pcm.data()+at*2,128,timestamp());
                if(engine->takePluginProcessingError() || engine->takeMidiInputFailure()){
                    std::cerr<<"Steinberg live isolated="<<isolated<<" upper="<<upper<<" frame="<<frame
                             <<" reason="<<engine->processingErrorReason()<<'\n';
                    throw std::runtime_error("Steinberg live MIDI processing failed");
                }
                frame+=128;
            }
            engine->stopProcessing();
            engine->mainThreadTick();
            return pcm;
        };
        const auto bend=[&](unsigned channel,double hz){
            const auto value=unsigned(std::lround(8192+std::log2(hz/440)*8192/4));
            send(224|channel,value&127,value>>7);
            return 440*std::exp2((double(value)-8192)*4/8192);
        };
        const auto initialLow=output.empty()?440.:bend(lowMember,430.);
        const auto initialHigh=output.empty()?440.:bend(highMember,450.);
        send(144|lowMember,69,102);
        send(144|highMember,69,102);
        std::array<double,2> initial{};
        if(!output.empty()){
            initial=twoToneLevels(render(),initialLow,initialHigh);
            check(initial[0]>.001 && initial[1]>.001,"Pre-bent VST3 onsets did not render both target frequencies");
        }
        const auto activeStart=frame;
        const auto lowHz=bend(lowMember,output.empty()?430.:432.);
        const auto highHz=bend(highMember,output.empty()?450.:453.);
        for(const unsigned member:{lowMember,highMember}){
            send(208|member,32);
            send(176|member,74,102);
        }
        const auto active=twoToneLevels(render(),lowHz,highHz);
        check(active[0]>.001 && active[1]>.001,"Live MPE members did not both reach the VST3 note IDs");
        const auto tailStart=frame;
        send(176|manager,64,127);
        send(128|highMember,69);
        send(224|manager,0,96);
        const auto shift=std::exp2(1./12);
        const auto tail=twoToneLevels(render(),lowHz*shift,highHz*shift);
        const auto releaseStart=frame;
        send(176|manager,64,0);
        const auto released=twoToneLevels(render(),lowHz*shift,highHz*shift);
        std::cout<<"STEINBERG_LIVE isolated="<<isolated<<" upper="<<upper
                 <<" active="<<active[0]<<','<<active[1]<<" tail="<<tail[0]<<','<<tail[1]
                 <<" released="<<released[0]<<','<<released[1]<<'\n';
        check(tail[0]>.001 && tail[1]>.001 && released[0]>.001 && released[1]<tail[1]*.06,
              "Live MPE pedal release or manager pitch changed the wrong VST3 voice");
        const auto stopStart=frame;
        send(128|lowMember,69);
        const auto stopped=render();
        for(const float sample:std::span(stopped).last(8192))
            check(std::abs(sample)<1e-6f,"Live same-key VST3 input left a sounding voice");
        if(output.empty())continue;

        auto &pattern=project.patterns.front();
        pattern.notes=take.finish(beat());
        pattern.midiCaptureId=captureId;
        pattern.masterPitch=take.masterPitch();
        pattern.masterExpression=take.masterExpression();
        check(pattern.notes.size()==2 && pattern.notes[0].mpeMember && pattern.notes[1].mpeMember &&
              pattern.notes[0].midiChannel==lowMember && pattern.notes[1].midiChannel==highMember &&
              pattern.notes[1].midiKeyRelease && pattern.notes[1].duration.value()>pattern.notes[1].midiKeyRelease->at.value(),
              "Recorded MPE members or sustained physical release were lost");
        std::filesystem::create_directories(output);
        const auto name=std::string("recorded-mpe-")+(upper?"upper":"lower")+(isolated?"-isolated":"-direct");
        const auto file=output/(name+".cwv");
        saveProject(project,file);
        const auto reopened=loadProject(file);
        check(reopened==project,"Recorded MPE members changed after saving and reopening");
        engine=std::make_unique<AudioEngine>();
        engine->setLoop(false);
        engine->prepare(reopened,path.parent_path(),rate,true,isolated?host:std::filesystem::path{});
        check(engine->hasPreparedProgramSource(0),"Recorded MPE manager pitch did not prepare its receiver");
        const auto latency=engine->latencyFrames();
        std::vector<float> pcm((frame+latency)*2);
        for(std::uint64_t at=0;at<frame+latency;){
            const auto count=unsigned(std::min<std::uint64_t>(128,frame+latency-at));
            engine->process(pcm.data()+at*2,count);
            if(engine->takePluginProcessingError()){
                std::cerr<<"Recorded MPE fixture "<<name<<" frame="<<at<<" reason="<<engine->processingErrorReason()<<'\n';
                throw std::runtime_error("Recorded MPE VST3 playback failed");
            }
            at+=count;
        }
        const auto window=[&](std::uint64_t at){return std::span<const float>(pcm).subspan((at+latency)*2,8192*2);};
        const auto replayInitial=twoToneLevels(window(0),initialLow,initialHigh);
        const auto replayActive=twoToneLevels(window(activeStart),lowHz,highHz);
        const auto replayTail=twoToneLevels(window(tailStart),lowHz*shift,highHz*shift);
        const auto replayRelease=twoToneLevels(window(releaseStart),lowHz*shift,highHz*shift);
        std::cout<<"STEINBERG_RECORDED_MPE "<<name
                 <<" onsetHz="<<initialLow<<','<<initialHigh
                 <<" liveOnset="<<initial[0]<<','<<initial[1]
                 <<" replayOnset="<<replayInitial[0]<<','<<replayInitial[1]
                 <<" active="<<replayActive[0]<<','<<replayActive[1]<<" tail="<<replayTail[0]<<','<<replayTail[1]
                 <<" released="<<replayRelease[0]<<','<<replayRelease[1]<<'\n';
        for(unsigned member=0;member<2;++member){
            check(std::abs(replayInitial[member]-initial[member])<.0005 &&
                  std::abs(replayActive[member]-active[member])<.0005 &&
                  std::abs(replayTail[member]-tail[member])<.0005 &&
                  std::abs(replayRelease[member]-released[member])<.0005,
                  "Recorded MPE playback diverged from live member pitches or pedal release");
        }
        for(const float sample:window(stopStart).last(8192))
            check(std::abs(sample)<1e-6f,"Recorded same-key VST3 playback left a sounding voice");
    }
    return 0;
}
static int realNativePitch(const std::filesystem::path &host,const std::filesystem::path &path){
    constexpr double lower=430,upper=450,bent=467;
    for(bool isolated:{false,true})for(const auto firstBlock:{1u,128u}){
        auto source=isolated?makeRemotePlugin(host,path,48000,0,{}):makePlugin(path,48000,0,{});
        check(source->supportsLivePitch() && !source->supportsMpeMasterPitch() && !source->usesSharedMidiPitchBend(),
              "Real pitch probe requires native note expression");
        source->setOfflineRender(true);
        auto render=[&](unsigned frames=12288,unsigned opening=128){
            const auto pcm=renderRealExpression(*source,frames,opening);
            return threeToneLevels(pcm,{lower,upper,bent});
        };
        check(source->noteOn(1,lower,.8) && source->noteOn(2,upper,.8) && source->logicalVoices()==2,
              "Real plugin did not accept two pitches on the same MIDI key");
        const auto both=render();
        source->setPitch(2,bent);
        const auto shifted=render();
        check(source->sendMidiCC({0,64,127}),"Real plugin rejected damper down");
        source->noteOff(2);
        const auto sustained=render(48000,firstBlock);
        check(source->sendMidiCC({0,64,0}),"Real plugin rejected damper up");
        const auto released=render(48000);
        check(source->noteOn(3,bent,.8),"Reverse-order note was rejected");
        render();
        source->noteOff(3);
        check(source->sendMidiCC({0,64,127}),"Reverse-order damper was rejected");
        const auto reversed=render(48000,firstBlock);
        std::cout<<"REAL_NATIVE_PITCH isolated="<<isolated<<" firstBlock="<<firstBlock;
        for(const auto &row:{both,shifted,sustained,released,reversed})
            std::cout<<" levels="<<row[0]<<','<<row[1]<<','<<row[2];
        std::cout<<'\n';
        check(both[0]>.001 && both[1]>.001 && both[2]<both[1]*.1,
              "Real native route collapsed the initial same-key microtones");
        check(shifted[2]>both[1]*.5 && shifted[1]<both[1]*.1 &&
              shifted[0]>both[0]*.7 && shifted[0]<both[0]*1.3,
              "Pitch expression moved the other note or failed to move its target");
        check(sustained[2]>shifted[2]*.7 && sustained[0]>shifted[0]*.7,
              "Physical note release lost the real plugin's pedal-held microtone");
        check(source->isNoteHeld(1) && !source->isNoteHeld(2) &&
              released[2]<shifted[2]*.1 && released[0]>shifted[0]*.7,
              "Releasing a bent note also stopped its overlapping note");
        check(reversed[2]<shifted[2]*.1 && reversed[0]>shifted[0]*.7,
              "A damper pressed after Note Off captured the released note");
        source->noteOff(1);
    }
    return 0;
}
static int realPitchBoundary(const std::filesystem::path &host,const std::filesystem::path &path){
    const auto natural=standardHz(72),flat=standardHz(73);
    const auto quarter=natural*std::exp2(50./1200);
    const auto above=natural*std::exp2(55./1200);
    for(const bool isolated:{false,true}){
        auto source=isolated?makeRemotePlugin(host,path,48000,0,{}):makePlugin(path,48000,0,{});
        source->setOfflineRender(true);
        const bool shared=source->usesSharedMidiPitchBend();
        const bool nativeExpression=source->supportsLivePitch() && !shared;
        if(path.stem()=="note-expression-synth")
            configureSteinbergExpression(*source);
        std::uint64_t id=0;
        auto render=[&](std::initializer_list<double> notes){
            source->silence();
            for(const auto hz:notes)check(source->noteOn(++id,hz,.8),"Plugin rejected a C5 test note");
            return renderRealExpression(*source,24000);
        };
        const auto a=render({quarter}),b=render({above}),c=render({flat});
        const auto chord=[&]{
            if(!shared)return render({above,flat});
            source->silence();
            check(source->noteOn(++id,above,.8),"Shared MIDI rejected the first note");
            check(!source->noteOn(++id,flat,.8),"Shared MIDI admitted a conflicting note");
            return renderRealExpression(*source,24000);
        }();
        const auto peak=[](std::span<const float> audio){
            return std::abs(*std::ranges::max_element(audio,{},[](float value){return std::abs(value);}));
        };
        const auto amplitudes=[&](std::span<const float> pcm,std::array<double,3> pitches){
            std::array<double,3> best{};
            for(const double octave:{.5,1.,2.}){
                auto hz=pitches;
                for(auto &pitch:hz)pitch*=octave;
                const auto values=threeToneLevels(pcm,hz,0,8192,true);
                if(*std::ranges::max_element(values)>*std::ranges::max_element(best))best=values;
            }
            return best;
        };
        const auto at50=amplitudes(a,{natural,quarter,flat});
        const auto at55=amplitudes(b,{natural,above,flat});
        const auto at100=amplitudes(c,{natural,above,flat});
        const auto together=amplitudes(chord,{natural,above,flat});
        const bool audible=std::min({peak(a),peak(b),peak(c)})>1e-5f;
        const bool distinct=at50[1]>std::max({.0001,at50[0]*2,at50[2]*2}) &&
            at55[1]>std::max({.0001,at55[0]*2,at55[2]*2}) &&
            at100[2]>std::max({.0001,at100[0]*2,at100[1]*2});
        const bool independent=together[1]>at55[1]*.2 && together[2]>at100[2]*.2;
        const bool conflictProtected=shared && together[1]>at55[1]*.2 && together[2]<together[1]*.25;
        std::cout<<"REAL_PITCH_BOUNDARY "<<pathToUtf8(path.filename())<<" isolated="<<isolated
                 <<" nativeExpression="<<nativeExpression<<" audible="<<audible
                 <<" distinct="<<distinct<<" independent="<<(distinct && independent)
                 <<" shared="<<shared<<" conflictProtected="<<conflictProtected;
        for(const auto &row:{at50,at55,at100,together})
            std::cout<<" levels="<<row[0]<<','<<row[1]<<','<<row[2];
        std::cout<<'\n';
        if(!isolated && path.extension()==".vst3"){
            const auto assignments=vst3PitchBendAssignments(*source);
            std::cout<<"VST3_PITCH_WHEEL "<<pathToUtf8(path.filename())<<" mapped=";
            for(unsigned i=0;i<assignments.size();++i)
                if(assignments[i])std::cout<<i<<':'<<*assignments[i]<<',';
            const auto first=std::ranges::find_if(assignments,[](const auto &id){return id.has_value();});
            if(first!=assignments.end()){
                const auto other=std::find_if(first+1,assignments.end(),[&](const auto &id){return id && id!=*first;});
                const auto channel=unsigned(first-assignments.begin());
                const auto reference=standardHz(76);
                auto bend=[&](double value){
                    return source->setAutomationParameter(**first,value) || source->applyProjectParameter(**first,value).has_value();
                };
                source->silence();
                renderRealExpression(*source,4096);
                const bool setup=bend(.5) && source->noteOnMidiChannel(++id,natural,.8,channel) &&
                    (other==assignments.end() || source->noteOnMidiChannel(++id,reference,.8,unsigned(other-assignments.begin())));
                if(setup){
                    const std::array<double,3> tones{natural,flat,reference};
                    const auto neutral=amplitudes(renderRealExpression(*source,16384),tones);
                    const bool applied=bend(.75);
                    const auto bent=amplitudes(renderRealExpression(*source,16384),tones);
                    const bool moved=applied && neutral[0]>.0001 && bent[1]>std::max({.0001,neutral[1]*2,bent[0]*2});
                    const bool retained=other!=assignments.end() && neutral[2]>.0001 &&
                        std::abs(bent[2]-neutral[2])<=neutral[2]*.25;
                    std::cout<<" applied="<<applied<<" upOneSemitone="<<moved<<" secondVoiceUnchanged="<<(moved && retained)
                             <<" neutral="<<neutral[0]<<','<<neutral[1]<<','<<neutral[2]
                             <<" bent="<<bent[0]<<','<<bent[1]<<','<<bent[2];
                }else std::cout<<" setup=0";
            }
            std::cout<<'\n';
        }
        source->stopProcessing();
        if(nativeExpression)check(audible && distinct && independent,"Native pitch expression did not preserve the half-semitone boundary");
        if(shared)check(audible && distinct && conflictProtected,"Shared MIDI did not preserve the pitched note and reject its conflict");
    }
    return 0;
}
#ifdef _WIN32

constexpr unsigned dexedProjectFrames=44000;

static unsigned captureDexedProjectOnDevice(AudioEngine &engine,const Document &doc,
        const std::filesystem::path &path,const std::filesystem::path &host,std::vector<float> &pcm) {
    struct Capture final:AudioCallbackObserver {
        explicit Capture(std::span<float> samples):pcm(samples){}
        std::span<float> pcm;
        std::atomic<unsigned> frames{0};
        void enter() noexcept override {}
        void leave(float *output,std::uint32_t count) noexcept override {
            const auto at=frames.load(std::memory_order_relaxed);
            const auto written=std::min(count,dexedProjectFrames-at);
            std::copy_n(output,written*2,pcm.data()+at*2);
            frames.store(at+written,std::memory_order_release);
            std::fill_n(output,count*2,0.f);
        }
    } capture(pcm);
    MiniaudioBackend device(engine);
    check(device.sampleRate()==48000,"Dexed device case requires a 48 kHz endpoint");
    device.enableTiming(true);
    device.attachObserver(&capture);
    engine.setLoop(false);
    engine.prepare(doc,path.parent_path(),device.sampleRate(),false,host,device.pluginBridgeFrames());
    engine.seek(0,device.playbackServiceFrames());
    const auto latency=engine.latencyFrames();
    const auto generation=engine.playbackGeneration();
    device.start();
    const auto deadline=std::chrono::steady_clock::now()+std::chrono::seconds(5);
    while(capture.frames.load(std::memory_order_acquire)<dexedProjectFrames &&
          std::chrono::steady_clock::now()<deadline){
        engine.mainThreadTick();
        check(!engine.takePluginProcessingError() && !engine.takePluginRestartRequests(),
              "Hosted Dexed device processing failed");
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    check(device.stop() && capture.frames.load()==dexedProjectFrames,"Dexed WASAPI capture did not complete");
    const auto timing=device.callbackTiming();
    const auto events=device.deviceEvents();
    check(timing.coherent && timing.callbacks && !timing.overBudget && events.started==1 &&
          !events.unexpectedStops && !events.rerouted && !events.interruptionBegan &&
          engine.playbackGeneration()==generation && !engine.takePluginProcessingError() &&
          !engine.takePluginRestartRequests() &&
          std::all_of(pcm.begin(),pcm.end(),[](float value){return std::isfinite(value);}),
          "Dexed device session or callback budget failed");
    std::cout<<"DEXED_DEVICE isolated="<<!host.empty()<<" rate="<<device.sampleRate()
             <<" period="<<device.period()<<" bridge="<<(host.empty()?0:device.pluginBridgeFrames())
             <<" callbacks="<<timing.callbacks<<" overBudget="<<timing.overBudget
             <<" latency="<<latency<<" endpoint="<<device.name()<<std::endl;
    return latency;
}

struct LiveMidiCapture final:AudioCallbackObserver {
    explicit LiveMidiCapture(std::span<float> samples):pcm(samples){}
    std::span<float> pcm;
    std::atomic<unsigned> frames{0};
    std::atomic<std::uint64_t> anchorNs{0};
    unsigned anchorFrame=0;
    void enter() noexcept override {}
    void previewClock(const PreviewClockBlock &preview,std::uint64_t) noexcept override {
        const auto current=frames.load(std::memory_order_relaxed);
        if(current<4800 || anchorNs.load(std::memory_order_relaxed))return;
        anchorFrame=current;
        anchorNs.store(preview.ns,std::memory_order_release);
    }
    void leave(float *output,std::uint32_t count) noexcept override {
        const auto current=frames.load(std::memory_order_relaxed);
        const auto written=std::min<std::size_t>(count,pcm.size()/2-current);
        std::copy_n(output,written*2,pcm.data()+current*2);
        frames.store(current+unsigned(written),std::memory_order_release);
        std::fill_n(output,count*2,0.f);
    }
};

static std::string polyphoneMpeState(const std::filesystem::path &soundFont);

static int realClapLiveDeviceMpe(const std::filesystem::path &host,const std::filesystem::path &path,
                                const std::filesystem::path &soundFont={},bool dualPedal=false){
    const bool dsynth=soundFont.empty();
    const char *label=dsynth?"DSYNTH":"POLYPHONE";
    constexpr unsigned rate=48000,window=8192,section=16384,lead=9600,range=48;
    constexpr unsigned stages=7;
    const auto timeNs=[](std::uint64_t frames){return (frames*1000000000ull+rate/2)/rate;};
    const auto pitchBend=[](double hz){return unsigned(std::lround(8192+std::log2(hz/440)*8192/4));};
    const auto quantized=[&](double hz){return 440*std::exp2((double(pitchBend(hz))-8192)*4/8192);};
    auto seed=makePlugin(path,rate,0,dsynth?std::string{}:polyphoneMpeState(soundFont));
    if(dsynth)configureDsynth(*seed,true);
    else check(seed->supportsMpeMasterPitch(),"Polyphone must declare an automatic MPE route");
    for(bool isolated:{false,true})for(bool upper:{false,true}){
        const MpeOutputConfig zone{upper,3,range,dsynth};
        check(seed->configureMpeOutput(zone),"Real CLAP device output zone rejected");
        Document project;
        project.masterGain=1;
        project.patterns.front().notes.clear();
        auto &track=project.channels.front();
        track.kind="clap";
        track.asset=pathToUtf8(path);
        track.pluginState=capturePluginState(*seed);
        track.gain=1;

        std::vector<float> pcm((stages*section+48000)*2);
        LiveMidiCapture capture(pcm);
        auto engine=std::make_unique<AudioEngine>();
        MiniaudioBackend device(*engine);
        check(device.sampleRate()==rate,"Live MPE device case requires a 48 kHz endpoint");
        device.enableTiming(true);
        device.attachObserver(&capture);
        const auto bridge=device.pluginBridgeFrames();
        engine->prepare(project,path.parent_path(),rate,false,isolated?host:std::filesystem::path{},bridge);
        engine->setAuditionOnly(true);
        const unsigned manager=zone.manager(),first=upper?14:1,second=upper?13:2;
        MidiPerformance performance;
        for(const auto message:{MidiMessage{176|manager,101,0},MidiMessage{176|manager,100,6},
                                MidiMessage{176|manager,6,2}})
            performance.dispatch(message,[](MidiAction){});
        std::array<double,128> keys{};
        keys[69]=440;
        engine->configureMidiInput(0,keys,performance,0);

        const auto deadline=std::chrono::steady_clock::now()+std::chrono::seconds(8);
        const auto checkProcessing=[&]{
            if(engine->takePluginProcessingError() || engine->takeMidiInputFailure() || engine->takePluginRestartRequests()){
                std::cerr<<label<<"_LIVE_FAILED isolated="<<isolated<<" upper="<<upper
                         <<" reason="<<engine->processingErrorReason()<<std::endl;
                throw std::runtime_error("Real CLAP live MIDI processing failed");
            }
        };
        const auto waitForCapture=[&](auto ready){
            while(!ready() && device.running() && std::chrono::steady_clock::now()<deadline){
                engine->mainThreadTick();
                checkProcessing();
                std::this_thread::sleep_for(std::chrono::milliseconds(2));
            }
            check(ready(),"Live MPE WASAPI capture timed out");
        };
        device.start();
        waitForCapture([&]{return capture.anchorNs.load(std::memory_order_acquire)!=0;});
        const auto epoch=capture.anchorNs.load(std::memory_order_acquire)+timeNs(lead);
        const auto aligned=capture.anchorFrame+lead+engine->latencyFrames();
        const auto captureEnd=aligned+stages*section;
        check(captureEnd<=pcm.size()/2,"Real CLAP device capture overflow");
        unsigned messages=0;
        const auto send=[&](unsigned stage,unsigned status,unsigned a,unsigned b=0){
            const auto at=epoch+timeNs(stage*section+17);
            check(engine->enqueueMidiInput({status|(a<<8)|(b<<16),0,at}),"Real CLAP live MIDI queue full");
            ++messages;
        };
        const auto bend=[&](unsigned stage,unsigned member,double hz){
            const auto value=pitchBend(hz);
            send(stage,224|member,value&127,value>>7);
        };
        bend(0,first,430);bend(0,second,450);
        send(0,144|first,69,110);send(0,144|second,69,110);
        send(1,208|first,64);
        send(2,176|second,74,127);
        send(3,208|first,0);send(3,176|second,74,64);
        send(3,176|manager,64,127);
        send(3,128|first,69);
        if(dualPedal){
            send(3,176|manager,66,127);
            send(3,176|manager,64,0);
        }
        bend(3,first,440);send(3,144|first,69,110);send(3,176|first,74,dsynth?127:64);
        bend(4,second,470);
        send(5,176|manager,dualPedal?66:64,0);
        send(6,128|first,69);send(6,128|second,69);
        check(std::uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(
              std::chrono::steady_clock::now().time_since_epoch()).count())<epoch,"Real CLAP events missed the schedule lead");
        waitForCapture([&]{return capture.frames.load(std::memory_order_acquire)>=captureEnd;});
        check(device.stop(),"Real CLAP WASAPI device did not stop");
        checkProcessing();
        const auto callbacks=device.callbackTiming();
        const auto events=device.deviceEvents();
        const auto midi=engine->midiInputTiming();
        check(callbacks.coherent && callbacks.callbacks && !callbacks.overBudget && events.started==1 &&
              !events.unexpectedStops && !events.rerouted && !events.interruptionBegan &&
              midi.received==messages && midi.dispatched==messages && !midi.late && !midi.rejectedNotes &&
              std::all_of(pcm.begin(),pcm.begin()+captureEnd*2,[](float v){return std::isfinite(v);}),
              "Real CLAP device missed MIDI or interrupted the callback");
        const auto levels=[&](unsigned stage,double secondHz){
            const auto begin=aligned+(stage+1)*section-window;
            return threeToneLevels(std::span<const float>(pcm).subspan(begin*2,window*2),
                                   {quantized(430),quantized(secondHz),440},0,window,true);
        };
        const auto firstNotes=levels(0,450),pressure=levels(1,450),timbre=levels(2,450);
        const auto held=levels(3,450),bent=levels(4,470),released=levels(5,470),ended=levels(6,470);
        const auto unchanged=[](double actual,double reference){return std::abs(actual-reference)<.04*reference;};
        std::cout<<label<<"_LIVE_WASAPI isolated="<<isolated<<" upper="<<upper<<" dualPedal="<<dualPedal
                 <<" endpoint="<<device.name()<<" period="<<device.period()<<" bridge="<<(isolated?bridge:0)
                 <<" callbacks="<<callbacks.callbacks<<" overBudget="<<callbacks.overBudget<<" events="<<messages
                 <<" late="<<midi.late<<" outputMuted=1"<<std::endl;
        for(const auto &entry:{firstNotes,pressure,timbre,held,bent,released,ended})
            std::cout<<label<<"_LIVE_PCM "<<entry[0]<<','<<entry[1]<<','<<entry[2]<<std::endl;
        check(firstNotes[0]>.01 && firstNotes[1]>.01 && firstNotes[2]<.02*std::min(firstNotes[0],firstNotes[1]),
              "Real CLAP live input did not sound two distinct pitches on one key");
        check(pressure[0]<firstNotes[0]*.85 && unchanged(pressure[1],firstNotes[1]) &&
              timbre[1]<pressure[1]*.85 && unchanged(timbre[0],pressure[0]),
              "Real CLAP live member pressure or brightness affected the other voice");
        const bool newNote=dsynth?held[2]>.1*firstNotes[0] && held[2]<.85*firstNotes[0]:
            unchanged(held[2],firstNotes[0]);
        check(unchanged(held[0],firstNotes[0]) && unchanged(held[1],firstNotes[1]) && newNote,
              "The real CLAP source did not retain the pedal tail when its live input member was reused");
        check(unchanged(bent[0],held[0]) && unchanged(bent[1],held[1]) && unchanged(bent[2],held[2]) &&
              levels(4,450)[1]<.05*held[1],"Real CLAP member bend changed or detuned the wrong note");
        check(released[0]<.05*held[0] && unchanged(released[1],bent[1]) && unchanged(released[2],bent[2]),
              "Real CLAP pedal release affected the wrong live voice");
        check(std::ranges::all_of(ended,[](double v){return v<.001;}),"Real CLAP left a live member sounding");
    }
    return 0;
}

static constexpr double dexedWideMasterCents=300;
static constexpr std::array<MidiMessage,5> dexedWideManagerBend(unsigned manager){
    // RPN 0/0 selects a 12-semitone range. Wheel position 10240 is +300 cents.
    return {{{176|manager,101,0},{176|manager,100,0},{176|manager,6,12},
             {176|manager,38,0},{224|manager,0,80}}};
}

static int realDexedLiveMpe(const std::filesystem::path &host,const std::filesystem::path &path,
                            const std::string &raw,unsigned range,bool realtimeDevice) {
    constexpr unsigned rate=48000,block=128,window=8192;
    constexpr unsigned section=window+1024;
    constexpr unsigned releaseStart=3*section+2*window,zoneStart=releaseStart+3*window;
    constexpr std::array offsets{0u,section,2*section,3*section,releaseStart,
                                 zoneStart,zoneStart+section,zoneStart+2*section,zoneStart+2*section+2*window};
    constexpr auto phraseFrames=offsets.back()+3*window;
    constexpr unsigned deviceLead=9600,deviceCapacity=phraseFrames+24000;
    using Clock=std::chrono::steady_clock;
    const auto masterCents=realtimeDevice?100.:dexedWideMasterCents;
    const auto shifted=std::exp2(masterCents/1200);
    const auto durationNs=[](std::uint64_t frames){return (frames*1000000000ull+rate/2)/rate;};
    std::array<std::array<std::array<double,3>,2>,2> unchanged{};
    for(bool shrink:{false,true})for(bool isolated:{false,true})for(bool upper:{false,true}){
        const MpeOutputConfig config{upper,2,range,true};
        auto seed=makePlugin(path,rate,0,raw);
        check(seed->configureMpeOutput(config),"Cannot configure real Dexed live MPE");
        Document project;
        project.masterGain=1;
        project.patterns.front().notes.clear();
        auto &track=project.channels.front();
        track.kind="clap";
        track.asset=pathToUtf8(path);
        track.pluginState=capturePluginState(*seed);
        track.gain=1;
        seed.reset();

        std::vector<float> pcm((realtimeDevice?deviceCapacity:phraseFrames+512)*2);
        LiveMidiCapture observer(pcm);
        auto engine=std::make_unique<AudioEngine>();
        std::unique_ptr<MiniaudioBackend> device;
        if(realtimeDevice){
            device=std::make_unique<MiniaudioBackend>(*engine);
            check(device->sampleRate()==rate,"Dexed live device test requires a 48 kHz endpoint");
            device->enableTiming(true);
            device->attachObserver(&observer);
        }
        const auto bridge=device?device->pluginBridgeFrames():512u;
        engine->prepare(project,path.parent_path(),rate,!device,isolated?host:std::filesystem::path{},bridge);
        engine->setAuditionOnly(true);
        const unsigned manager=config.manager();
        const unsigned first=upper?14:1,second=upper?13:2;
        MidiPerformance performance;
        for(const auto message:{MidiMessage{176|manager,101,0},MidiMessage{176|manager,100,6},
                                MidiMessage{176|manager,6,2}})
            performance.dispatch(message,[](MidiAction){});
        std::array<double,128> keys{};
        keys[69]=440;
        engine->configureMidiInput(0,keys,performance,0);
        const auto checkProcessing=[&]{
            if(engine->takePluginProcessingError() || engine->takeMidiInputFailure() ||
               engine->takePluginRestartRequests()){
                const auto status=engine->liveProgramInputStatus();
                std::cerr<<"DEXED_LIVE_FAILED isolated="<<isolated<<" upper="<<upper<<" device="<<realtimeDevice
                         <<" reason="<<engine->processingErrorReason()
                         <<" inputReason="<<(status?status->reason:std::string{})<<'\n';
                throw std::runtime_error("Dexed live input processing failed");
            }
        };
        const auto deadline=Clock::now()+std::chrono::seconds(8);
        const auto waitForCapture=[&](const auto &ready){
            while(!ready() && Clock::now()<deadline && device->running()){
                engine->mainThreadTick();
                checkProcessing();
                std::this_thread::sleep_for(std::chrono::milliseconds(2));
            }
            check(ready(),"Dexed live WASAPI capture timed out");
        };
        unsigned startFrame=0;
        std::uint64_t epoch=100000000000ull;
        if(device){
            device->start();
            waitForCapture([&]{return observer.anchorNs.load(std::memory_order_acquire)!=0;});
            startFrame=observer.anchorFrame+deviceLead;
            epoch=observer.anchorNs.load(std::memory_order_acquire)+durationNs(deviceLead);
        }
        unsigned count=0;
        const auto send=[&](unsigned stage,unsigned status,unsigned a,unsigned b=0){
            auto at=epoch+durationNs(offsets[stage]+17);
            check(engine->enqueueMidiInput({status|(a<<8)|(b<<16),0,at}),
                  "Dexed live MIDI enqueue failed");
            ++count;
        };
        const auto bend=[&](unsigned stage,unsigned member,double hz){
            const auto value=unsigned(std::lround(8192+std::log2(hz/440)*8192/4));
            send(stage,224|member,value&127,value>>7);
        };
        bend(0,first,430);bend(0,second,450);
        send(0,144|first,69,110);send(0,144|second,69,110);
        send(1,176|manager,66,127);send(1,176|manager,64,127);send(1,128|second,69);
        bend(1,second,467);send(1,144|second,69,110);
        send(2,176|manager,64,0);
        if(realtimeDevice)send(2,224|manager,0,96);
        else for(const auto message:dexedWideManagerBend(manager))
            send(2,message.status,message.key,message.value);
        send(3,176|manager,66,0);
        send(4,128|first,69);send(4,128|second,69);

        // Start two fresh, well-separated tones to measure zone changes independently.
        send(5,224|manager,0,64);bend(5,first,330);bend(5,second,555);
        send(5,144|first,69,110);send(5,144|second,69,110);
        send(6,176|manager,64,127);send(6,128|first,69);send(6,128|second,69);
        send(6,176|first,121,0);send(6,176|second,120,0);
        send(7,176|manager,101,0);send(7,176|manager,100,6);send(7,176|manager,6,shrink?1:2);
        send(8,176|manager,64,0);

        const auto latency=engine->latencyFrames();
        const auto captureEnd=startFrame+phraseFrames+latency;
        check(captureEnd<=pcm.size()/2,"Dexed live phrase exceeds the capture capacity");
        if(device){
            const auto enqueuedNs=std::uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(
                Clock::now().time_since_epoch()).count());
            check(enqueuedNs<epoch,"Dexed live device events were not scheduled ahead of the callback");
            waitForCapture([&]{return observer.frames.load(std::memory_order_acquire)>=captureEnd;});
            check(device->stop(),"Dexed live WASAPI device did not stop");
            const auto timing=device->callbackTiming();
            const auto events=device->deviceEvents();
            std::cout<<"DEXED_LIVE_WASAPI isolated="<<isolated<<" upper="<<upper<<" shrink="<<shrink
                     <<" rate="<<rate<<" period="<<device->period()<<" bridge="<<(isolated?bridge:0)
                     <<" latency="<<latency<<" callbacks="<<timing.callbacks
                     <<" overBudget="<<timing.overBudget<<" interruptions="<<events.interruptionBegan<<std::endl;
            check(timing.coherent && timing.callbacks && !timing.overBudget && events.started==1 &&
                  !events.unexpectedStops && !events.rerouted && !events.interruptionBegan,
                  "Dexed live WASAPI exceeded the callback period or interrupted playback");
        }else{
            for(unsigned at=0;at<captureEnd;){
                const auto size=std::min(block,captureEnd-at);
                engine->processInputAt(nullptr,0,pcm.data()+at*2,size,epoch+durationNs(at));
                checkProcessing();
                at+=size;
            }
            engine->stopProcessing();
            engine->mainThreadTick();
        }
        checkProcessing();
        check(std::all_of(pcm.begin(),pcm.begin()+captureEnd*2,[](float sample){return std::isfinite(sample);}),
              "Dexed live input produced non-finite audio");
        const auto levels=[&](unsigned stage,std::array<double,3> frequencies){
            const auto end=stage+1<offsets.size()?offsets[stage+1]:phraseFrames;
            const auto begin=startFrame+latency+end-window;
            const auto samples=std::span<const float>(pcm).subspan(2*begin,2*window);
            return threeToneLevels(samples,frequencies,0,window,true);
        };
        const auto initial=levels(0,{430.,440.,450.});
        check(initial[0]>.006 && initial[2]>.006 && initial[1]<std::min(initial[0],initial[2])*.15,
              "Live MPE did not produce two distinct pitches on the same key");
        const auto reused=levels(1,{430.,450.,467.});
        std::cout<<"DEXED_LIVE_MEMBER isolated="<<isolated<<" upper="<<upper
                 <<" initial="<<initial[0]<<','<<initial[1]<<','<<initial[2]
                 <<" reused="<<reused[0]<<','<<reused[1]<<','<<reused[2]<<std::endl;
        check(reused[0]>.003 && reused[1]>.003 && reused[2]>.006,
              "Reusing an input member moved or dropped its pedal-held Dexed voice");
        const std::array<double,3> transposed{430*shifted,450*shifted,467*shifted};
        const auto held=levels(2,transposed);
        std::cout<<"DEXED_LIVE_MANAGER isolated="<<isolated<<" upper="<<upper
                 <<" cents="<<masterCents<<" hz="<<transposed[0]<<','<<transposed[1]<<','<<transposed[2]
                 <<" held="<<held[0]<<','<<held[1]<<','<<held[2]<<std::endl;
        check(held[0]>.002 && held[1]>.002 && held[2]>.003,
              "Dexed manager pitch did not reach both held members and the pedal-deferred voice");
        const auto released=levels(3,transposed);
        std::cout<<"DEXED_LIVE_PEDAL isolated="<<isolated<<" upper="<<upper
                 <<" held="<<held[0]<<','<<held[1]<<','<<held[2]
                 <<" released="<<released[0]<<','<<released[1]<<','<<released[2]<<std::endl;
        check(released[0]>.0005 && released[1]<held[1]*.35 && released[2]>.001,
              "The final pedal did not release only the old voice on the reused member");
        constexpr std::array zoneFrequencies{330.,440.,555.};
        const auto damper=levels(6,zoneFrequencies);
        const auto resized=levels(7,zoneFrequencies);
        std::cout<<"DEXED_LIVE_ZONE isolated="<<isolated<<" upper="<<upper<<" shrink="<<shrink
                 <<" damper="<<damper[0]<<','<<damper[2]
                 <<" resized="<<resized[0]<<','<<resized[2]<<std::endl;
        check(damper[0]>.003 && damper[2]>.003,"Zone change did not start with both notes held");
        // Compare the same render window: Dexed's envelopes decay while the damper is down.
        auto &reference=unchanged[isolated][upper];
        if(!shrink){
            check(resized[0]>1e-4 && resized[2]>1e-4,"Zone control case did not hold both Dexed notes");
            reference=resized;
        }else{
            check(std::abs(resized[0]-reference[0])<reference[0]*.02 && resized[2]<reference[2]*.15,
                  "Shrinking the live input zone did not release only the removed Dexed tail");
        }
        const auto zoneEnded=levels(8,zoneFrequencies);
        check(zoneEnded[0]<resized[0]*.15 && zoneEnded[2]<reference[2]*.15,"Zone change left a Dexed note sounding");
        const auto ended=levels(4,transposed);
        const auto timing=engine->midiInputTiming();
        check(ended[0]<released[0]*.15 && ended[1]<held[1]*.15 && ended[2]<released[2]*.15 &&
              timing.received==count && timing.dispatched==count && !timing.late && !timing.rejectedNotes,
              "Dexed live input lost timed messages or left notes sounding");
        std::cout<<"DEXED_LIVE_DONE isolated="<<isolated<<" upper="<<upper
                 <<" events="<<count<<" late="<<timing.late
                 <<" ended="<<ended[0]<<','<<ended[1]<<','<<ended[2]<<std::endl;
    }
    return 0;
}

static int realDexedHostedMpe(const std::filesystem::path &host,const std::filesystem::path &path,
                              const std::vector<std::uint8_t> &state,unsigned range,
                              const std::filesystem::path &output,bool realtimeDevice) {
    const auto raw=encodePluginState(state);
    if(!output.empty())std::filesystem::create_directories(output);
    for(bool isolated:{false,true})for(bool upper:{false,true}){
        const MpeOutputConfig config{upper,2,range,true};
        auto seed=makePlugin(path,48000,0,raw);
        auto wrong=config;
        wrong.bendSemitones=range==96?95:range+1;
        check(!seed->configureMpeOutput(wrong) && seed->usesSharedMidiPitchBend() && !seed->supportsMpeMasterPitch(),
              "Dexed accepted a mismatched bend range or enabled MPE implicitly");
        check(seed->configureMpeOutput(config),"Dexed MPE settings rejected the verified native state");
        const auto saved=capturePluginState(*seed);
        seed.reset();
        auto source=isolated?makeRemotePlugin(host,path,48000,0,saved):makePlugin(path,48000,0,saved);
        source->setOfflineRender(true);
        check(source->mpeOutputConfiguration()==config && source->supportsLivePitch() &&
              source->supportsMpeMasterPitch() && source->defersMpeNoteOffForPedals() &&
              !source->supportsPressure() && !source->supportsBrightness(),
              "Dexed restored the wrong MPE capability set");
        auto capture=[&](unsigned blocks){
            std::vector<float> audio(blocks*256);
            for(unsigned i=0;i<blocks;++i){
                source->render(audio.data()+256*i,128);
                source->mainThreadTick();
                check(!source->takeProcessingError() && !source->takeRestartRequest(),"Hosted Dexed audio failed");
            }
            return audio;
        };
        const auto manager=config.manager();
        const auto cc=[&](unsigned controller,unsigned value){
            check(source->sendMidiCC({manager,controller,value}),"Hosted Dexed rejected the zone pedal");
        };
        capture(48);
        check(source->noteOn(41,430,110./127) && source->noteOn(42,450,110./127),
              "Hosted Dexed rejected same-key microtonal notes");
        const auto initial=threeToneLevels(capture(72),{430.,440.,450.},0,8192,true);
        check(initial[0]>.01 && initial[2]>.01 && initial[1]<std::min(initial[0],initial[2])*.1,
              "Hosted Dexed initial member bends collapsed to the same pitch");
        cc(66,127);
        cc(64,127);
        source->noteOff(42);
        check(source->isMpeNoteOffDeferred(42) && !source->noteOn(43,440,.8),
              "Hosted Dexed reassigned a pedal-held MIDI member");
        source->setPitch(42,523.25);
        const auto bent=threeToneLevels(capture(72),{430.,450.,523.25},0,8192,true);
        check(bent[0]>.005 && bent[2]>.005 && bent[1]<bent[2]*.1,
              "Hosted Dexed did not bend the pedal-held voice");
        cc(64,0);
        capture(40);
        check(source->isMpeNoteOffDeferred(42),"The first pedal release dropped the sostenuto voice");
        cc(66,0);
        check(!source->isNoteHeld(42) && source->isNoteHeld(41) && source->noteOn(43,458,.8),
              "The second pedal release did not free exactly its member");
        const auto reused=threeToneLevels(capture(64),{430.,458.,523.25},0,8192,true);
        check(reused[0]>.0005 && reused[1]>.01,"Hosted Dexed member reuse lost pitch isolation");
        source->noteOff(41);
        source->noteOff(43);
        capture(2);
        // Run the bend-boundary phrase independently of the pedal/reuse oracle.
        source->silence();
        capture(48);
        check(range>=2 && range<=69,"Hosted Dexed cannot measure its bend edge below Nyquist");
        constexpr double companionHz=430,returnHz=523.25;
        const double heldEdgeHz=440*std::exp2(double(range-1)/12);
        const double clippedHz=440*std::exp2(double(range)/12);
        const double shiftedCompanionHz=companionHz*std::exp2(2./12);
        check(source->noteOn(41,companionHz,110./127) && source->noteOn(42,450,110./127),
              "Hosted Dexed rejected the two voices for its combined bend edge");
        capture(48);
        cc(64,127);
        source->noteOff(42);
        check(source->isMpeNoteOffDeferred(42) && !source->noteOn(43,440,.8),
              "Hosted Dexed released its edge-bend member before the pedal lifted");
        source->setPitch(42,heldEdgeHz);
        const auto atEdge=threeToneLevels(capture(48),{companionHz,heldEdgeHz,clippedHz},0,4096,true);
        check(atEdge[0]>.005 && atEdge[1]>.0005,"Hosted Dexed did not establish both pitches at the bend edge");
        check(source->setMpeMasterPitch(200),"Hosted Dexed rejected a legal manager bend for one out-of-range member");
        const auto shifted=threeToneLevels(capture(48),{shiftedCompanionHz,heldEdgeHz,clippedHz},0,4096,true);
        check(shifted[0]>.005 && shifted[1]>.25*atEdge[1] && shifted[2]<.15*shifted[1] &&
              source->isMpeNoteOffDeferred(42),
              "Hosted Dexed failed to bend the legal voice or moved the deferred out-of-range voice");
        check(source->setMpeMasterPitch(0),"Hosted Dexed rejected the manager bend recenter");
        const auto centerPcm=capture(48);
        const auto centered=threeToneLevels(centerPcm,{companionHz,heldEdgeHz,shiftedCompanionHz},0,4096,true);
        const auto centerLimit=threeToneLevels(centerPcm,{companionHz,heldEdgeHz,clippedHz},0,4096,true)[2];
        std::cout<<"DEXED_COMBINED_BEND_CENTER isolated="<<isolated<<" upper="<<upper
                 <<" edge="<<atEdge[0]<<','<<atEdge[1]<<','<<atEdge[2]
                 <<" centered="<<centered[0]<<','<<centered[1]<<','<<centered[2]<<std::endl;
        // The sustained patch decays while these windows are captured.
        // Compare the returned pitches to competing frequencies in this window.
        check(centered[0]>.001 && centered[1]>.001 && centered[2]<.15*centered[0] &&
              centerLimit<.15*centered[1],
              "Hosted Dexed did not recover the original member bends after recentering");
        source->setPitch(42,returnHz);
        const auto recovered=threeToneLevels(capture(48),{companionHz,returnHz,heldEdgeHz},0,4096,true);
        check(recovered[0]>.001 && recovered[1]>.001 && recovered[2]<.15*recovered[1],
              "Hosted Dexed did not recover the deferred member's next legal bend");
        cc(64,0);
        check(!source->isNoteHeld(42) && source->isNoteHeld(41) && source->noteOn(43,458,.8),
              "Hosted Dexed changed pedal-held member ownership across the bend edge");
        source->noteOff(41);
        source->noteOff(43);
        capture(2);
        std::cout<<"DEXED_COMBINED_BEND isolated="<<isolated<<" upper="<<upper
                 <<" edgeHz="<<heldEdgeHz<<" shiftedCompanionHz="<<shiftedCompanionHz
                 <<" shifted="<<shifted[0]<<','<<shifted[1]<<','<<shifted[2]
                 <<" recovered="<<recovered[0]<<','<<recovered[1]<<','<<recovered[2]<<std::endl;
        source->stopProcessing();
        if(!output.empty()){
            Document doc;
            doc.bpm=120;doc.tempo.clear();doc.masterGain=1;
            auto &channel=doc.channels.front();
            channel.kind="clap";channel.asset=pathToUtf8(path);channel.pluginState=saved;channel.gain=1;
            channel.mixer=0;doc.mixer.front().gain=1;
            auto &pattern=doc.patterns.front();
            const unsigned inputMember=upper && !realtimeDevice?13:2;
            auto note=[&](Beat at,Beat duration,double hz){
                Note n{newId(),at,duration,Pitch{PitchBinding::AbsoluteHz,hz},110./127,channel.id};
                n.midiChannel=inputMember;return n;
            };
            pattern.notes={note(Beat{},Beat(2),430),note(Beat{},Beat(1,2),450),
                           note(Beat(9,8),Beat(3,8),458)};
            pattern.midiControls={{newId(),Beat(1,8),channel.id,inputMember,64,127,false},
                                  {newId(),Beat(1,4),channel.id,inputMember,66,127,false},
                                  {newId(),Beat(3,4),channel.id,inputMember,64,0,false},
                                  {newId(),Beat(1),channel.id,inputMember,66,0,false}};
            if(!realtimeDevice){
                MidiPerformance input;
                for(const auto message:{MidiMessage{176|manager,101,0},MidiMessage{176|manager,100,6},
                                        MidiMessage{176|manager,6,2}})
                    input.dispatch(message,[](MidiAction){});
                MidiTakeRecorder take(channel.id,0,true);
                // Record after both existing pedal and reassignment measurement windows.
                constexpr double bendBeat=35./24;
                for(const auto message:dexedWideManagerBend(manager))
                    input.dispatch(message,[](MidiAction){},{},{},[&](unsigned member,double cents){
                        if(member==inputMember)take.captureMasterPitch(member,cents,bendBeat);
                    });
                pattern.masterPitch=take.masterPitch();
                check(pattern.masterPitch.size()==1 &&
                      pattern.masterPitch.front().midiChannel==inputMember &&
                      pattern.masterPitch.front().cents==dexedWideMasterCents,
                      "Dexed take did not capture the exact wide manager bend");
            }
            doc.clips.front().channelId=channel.id;
            doc.clips.front().length=Beat(3);
            const auto file=output/(std::string(upper?"upper":"lower")+(isolated?"-isolated.cwv":"-native.cwv"));
            saveProject(doc,file);
            const auto reopened=loadProject(file);
            check(reopened==doc,"Dexed MPE project did not roundtrip");
            auto engine=std::make_unique<AudioEngine>();
            const auto worker=isolated?host:std::filesystem::path{};
            std::vector<float> music(2*dexedProjectFrames);
            unsigned latency=0;
            const auto renderProject=[&](std::span<float> pcm){
                const auto frames=unsigned(pcm.size()/2);
                for(unsigned at=0;at<frames;at+=128){
                    engine->process(pcm.data()+at*2,std::min(128u,frames-at));
                    engine->mainThreadTick();
                    check(!engine->takePluginProcessingError() && !engine->takePluginRestartRequests(),
                          "Hosted Dexed project playback failed");
                }
            };
            if(realtimeDevice){
                latency=captureDexedProjectOnDevice(*engine,reopened,path,worker,music);
            }else{
                engine->prepare(reopened,path.parent_path(),48000,true,worker,512);
                renderProject(music);
                latency=engine->latencyFrames();
            }
            check(latency<3000,"Unexpected Dexed project latency");
            const auto window=[&](unsigned end){return std::span<const float>(music.data(),2*(end+latency));};
            const auto retained=threeToneLevels(window(24000),{430.,450.,458.},0,4096,true);
            const auto next=threeToneLevels(window(34000),{430.,450.,458.},0,4096,true);
            std::cout<<"DEXED_MPE_PROJECT isolated="<<isolated<<" upper="<<upper<<" device="<<realtimeDevice
                     <<" retained="<<retained[0]<<','<<retained[1]<<','<<retained[2]
                     <<" next="<<next[0]<<','<<next[1]<<','<<next[2]<<std::endl;
            check(retained[0]>.004 && retained[1]>.004 && retained[2]<.25*retained[1] &&
                  next[0]>.001 && next[1]<.4*retained[1] && next[2]>.01,
                  "Dexed project roundtrip lost a sustained or reassigned voice");
            engine->stopProcessing();
            if(!realtimeDevice){
                const auto bent=430*std::exp2(dexedWideMasterCents/1200);
                const auto linear=threeToneLevels(music,{bent,430.,458.},0,4096,true);
                constexpr unsigned seekFrame=37000,recallFrames=8192;
                std::vector<float> recall(2*recallFrames);
                engine->seek(seekFrame);
                renderProject(recall);
                const auto sought=threeToneLevels(recall,{bent,430.,458.},0,4096,true);
                std::cout<<"DEXED_PROJECT_MANAGER isolated="<<isolated<<" upper="<<upper
                         <<" hz="<<bent<<" playback="<<linear[0]<<','<<linear[1]
                         <<" seek="<<sought[0]<<','<<sought[1]<<std::endl;
                check(linear[0]>.001 && linear[1]<.2*linear[0] &&
                      sought[0]>.001 && sought[1]<.2*sought[0],
                      "Dexed reopened playback or seek lost the recorded wide manager bend");
                engine->stopProcessing();
            }
        }
        std::cout<<"DEXED_HOSTED_MPE isolated="<<isolated<<" upper="<<upper
                 <<" onset="<<initial[0]<<','<<initial[1]<<','<<initial[2]
                 <<" pedalBend="<<bent[0]<<','<<bent[1]<<','<<bent[2]
                 <<" reused="<<reused[0]<<','<<reused[1]<<','<<reused[2]<<std::endl;
    }
    return 0;
}

static std::pair<std::vector<std::uint8_t>,unsigned> dexedMpeState(const std::filesystem::path &path) {
    auto source=makePlugin(path,48000,0,{});
    check(source->usesSharedMidiPitchBend() && !source->supportsMpeMasterPitch() &&
          !source->supportsPressure() && !source->supportsBrightness(),
          "Dexed fixture no longer uses the generic MIDI route");
    auto state=source->saveState();
    source.reset();
    const std::string_view saved(reinterpret_cast<const char *>(state.data()),state.size());
    const auto rootStart=saved.find("<dexedState");
    const auto rootEnd=saved.find('>',rootStart);
    check(rootStart!=saved.npos && rootEnd!=saved.npos,
          "Dexed raw test could not read the versioned native state");
    const auto root=saved.substr(rootStart,rootEnd-rootStart);
    constexpr std::string_view enable=" mpeEnabled=\"",bendRange=" mpePitchBendRange=\"";
    const auto flag=root.find(enable),range=root.find(bendRange);
    check(flag!=root.npos && range!=root.npos,"Dexed raw test could not locate its MPE settings");
    const auto first=root.data()+range+bendRange.size(),end=root.data()+root.size();
    unsigned semitones=0;
    const auto parsed=std::from_chars(first,end,semitones);
    check(parsed.ec==std::errc{} && parsed.ptr<end && *parsed.ptr=='"' && semitones && semitones<=96,
          "Dexed raw test found an unsupported MPE bend range");
    // Change a single byte to enable the same MPE option as the plugin UI.
    state[rootStart+flag+enable.size()]='1';
    return {std::move(state),semitones};
}

// Minimal Polyphone 2.7.3 ValueTree state: select MPE and the calibration SF2.
static std::string polyphoneMpeState(const std::filesystem::path &soundFont){
    check(std::filesystem::is_regular_file(soundFont),"Polyphone calibration SoundFont is missing");
    std::vector<std::uint8_t> state;
    const auto string=[&](std::string_view value){
        state.insert(state.end(),value.begin(),value.end());
        state.push_back(0);
    };
    const auto compressed=[&](std::uint32_t value){
        std::array<std::uint8_t,4> bytes{};
        std::size_t count=0;
        for(;value;value>>=8)bytes[count++]=std::uint8_t(value);
        state.push_back(std::uint8_t(count));
        state.insert(state.end(),bytes.begin(),bytes.begin()+count);
    };
    string("PolyphonePlugin");
    compressed(1);
    string("mode");
    compressed(5);
    state.insert(state.end(),{1,2,0,0,0}); // Integer property, value 2 (MPE).
    compressed(1);
    string("Soundfont");
    compressed(1);
    string("path");
    const auto path=pathToUtf8(soundFont);
    compressed(std::uint32_t(path.size()+2));
    state.push_back(5); // String property.
    string(path);
    compressed(0);
    return encodePluginState(state);
}

static int polyphoneMidiMpe(const std::filesystem::path &host,const std::filesystem::path &path,
                            const std::filesystem::path &soundFont){
    constexpr unsigned rate=48000,range=48;
    const auto quantized=[](double hz){
        return 440*std::exp2(std::round(12*std::log2(hz/440)*8192/range)*range/8192/12);
    };
    const std::array frequencies{quantized(430),quantized(450),quantized(470)};
    const auto state=polyphoneMpeState(soundFont);
    for(const bool isolated:{false,true})for(const bool upper:{false,true}){
        auto seed=makePlugin(path,rate,0,state);
        const MpeOutputConfig zone{upper,3,range,false};
        check(seed->supportsMpeMasterPitch() &&
              std::string_view(seed->pitchSupport()).starts_with("CLAP MPE:") &&
              seed->configureMpeOutput(zone),"Polyphone must automatically select MIDI-MPE");
        const auto projectState=capturePluginState(*seed);
        auto source=isolated?makeRemotePlugin(host,path,rate,0,projectState):makePlugin(path,rate,0,projectState);
        check(source->mpeOutputConfiguration()==zone && source->supportsMpeMasterPitch(),
              "Polyphone lost its automatic MPE route when reopening");
        source->setOfflineRender(true);
        const auto render=[&](auto pitches){
            std::vector<float> pcm(16384*2);
            for(unsigned at=0;at<16384;at+=256){
                source->render(pcm.data()+at*2,256);
                source->mainThreadTick();
            }
            check(!source->takeProcessingError() && !source->takeRestartRequest(),"Polyphone render requested recovery");
            return threeToneLevels(pcm,pitches,0,8192,true);
        };
        check(source->noteOn(1,430,.8) && source->noteOn(2,450,.8),"Polyphone rejected same-key notes");
        const auto original=render(frequencies);
        check(source->setPressure(1,.9),"Polyphone member pressure rejected");
        const auto pressure=render(frequencies);
        check(source->setBrightness(2,.95),"Polyphone member brightness rejected");
        const auto brightness=render(frequencies);
        check(source->setPressure(1,0) && source->setBrightness(2,64./127),
              "Polyphone member expression reset rejected");
        const auto reset=render(frequencies);
        check(source->sendMidiCC({zone.manager(),64,127}),"Polyphone damper down rejected");
        source->noteOff(1);
        source->setPitch(2,470);
        const auto pedal=render(frequencies);
        check(source->noteOn(3,440,.8),"Polyphone rejected a new note under damper");
        const std::array renewed{frequencies[0],440.,frequencies[2]};
        const auto added=render(renewed);
        check(!source->noteOn(4,445,.8),"Polyphone gave a pedal-held member to a fourth note");
        check(source->sendMidiCC({zone.manager(),64,0}),"Polyphone damper up rejected");
        const auto released=render(renewed);
        check(source->noteOn(4,445,.8),"Polyphone did not free the member on damper release");
        const std::array reusedPitches{quantized(445),440.,frequencies[2]};
        const auto reused=render(reusedPitches);
        source->noteOff(2);
        source->noteOff(3);
        source->noteOff(4);
        const auto ended=render(renewed);
        std::cout<<"POLYPHONE_MPE isolated="<<isolated<<" upper="<<upper
                 <<" original="<<original[0]<<','<<original[1]
                 <<" pressure="<<pressure[0]<<','<<pressure[1]
                 <<" brightness="<<brightness[0]<<','<<brightness[1]
                 <<" reset="<<reset[0]<<','<<reset[1]
                 <<" pedal="<<pedal[0]<<','<<pedal[1]<<','<<pedal[2]
                 <<" added="<<added[0]<<','<<added[1]<<','<<added[2]
                 <<" released="<<released[0]<<','<<released[1]<<','<<released[2]
                 <<" reused="<<reused[0]<<','<<reused[1]<<','<<reused[2]
                 <<" end="<<ended[0]<<','<<ended[1]<<','<<ended[2]<<std::endl;
        const auto unchanged=[](double value,double reference){return std::abs(value-reference)<reference*.06;};
        check(original[0]>.005 && original[1]>.005 &&
              pressure[0]<original[0]*.8 && unchanged(pressure[1],original[1]) &&
              unchanged(brightness[0],pressure[0]) && brightness[1]<original[1]*.8 &&
              unchanged(reset[0],original[0]) && unchanged(reset[1],original[1]),
              "Polyphone member pressure or brightness was not isolated");
        check(unchanged(pedal[0],reset[0]) && pedal[1]<reset[1]*.06 && unchanged(pedal[2],reset[1]),
              "Polyphone did not preserve independent same-key pitch and pedal bend");
        check(unchanged(added[0],pedal[0]) && added[1]>.005 && unchanged(added[2],pedal[2]),
              "Polyphone reused a member that was still sounding under the damper");
        check(released[0]<original[0]*.06 && unchanged(released[1],added[1]) && unchanged(released[2],added[2]) &&
              reused[0]>.005 && unchanged(reused[1],added[1]) && unchanged(reused[2],added[2]) &&
              std::ranges::all_of(ended,[](double value){return value<1e-4;}),
              "Polyphone damper release affected a held note or left a stuck note");

        const auto pedalChange=[&](unsigned cc,bool down){
            check(source->sendMidiCC({zone.manager(),cc,down?127u:0u}),"Polyphone pedal change rejected");
        };
        // CC66 captures current keys and tails already kept by CC64.
        // In the reverse order Polyphone carries CC66 tails into CC64.
        for(const auto firstPedal:{66u,64u}){
            const auto secondPedal=firstPedal==66?64u:66u;
            for(const bool transfer:{false,true}){
                if(!transfer && firstPedal==64)continue; // CC64 alone is covered above.
                check(source->noteOn(5,430,.8),"Polyphone rejected the selective pedal note");
                const auto initial=render(frequencies);
                pedalChange(firstPedal,true);
                source->noteOff(5);
                if(transfer){
                    pedalChange(secondPedal,true);
                    pedalChange(firstPedal,false);
                }
                check(source->noteOn(6,450,.8) && source->noteOn(7,470,.8),
                      "Polyphone could not play on the remaining members");
                const auto overlap=render(frequencies);
                std::cout<<"POLYPHONE_DUAL_PEDAL isolated="<<isolated<<" upper="<<upper
                         <<" first="<<firstPedal<<" transfer="<<transfer
                         <<" before="<<initial[0]<<" overlap="<<overlap[0]<<','<<overlap[1]<<','<<overlap[2]
                         <<std::endl;
                check(unchanged(overlap[0],initial[0]) && overlap[1]>.005 && overlap[2]>.005 &&
                      !source->noteOn(8,440,.8),"Polyphone reused a captured pedal member");
                const auto lastPedal=transfer?secondPedal:firstPedal;
                if(lastPedal==66){
                    pedalChange(66,true); // A repeated down must not capture the new notes.
                    source->noteOff(7);
                    const auto selective=render(frequencies);
                    check(unchanged(selective[0],initial[0]) && unchanged(selective[1],overlap[1]) &&
                          selective[2]<.001,"Polyphone sostenuto captured a later key on repeat-down");
                    check(source->noteOn(7,470,.8),"A later key did not release its member");
                }
                pedalChange(lastPedal,false);
                const auto tail=render(frequencies);
                check(tail[0]<.001 && unchanged(tail[1],overlap[1]) && unchanged(tail[2],overlap[2]) &&
                      source->noteOn(8,440,.8),"Polyphone did not free only the pedal-held member");
                source->noteOff(6);
                source->noteOff(7);
                source->noteOff(8);
                const auto stopped=render(renewed);
                check(std::ranges::all_of(stopped,[](double v){return v<1e-4;}),"Polyphone dual pedal left a stuck note");
            }
        }

        check(source->noteOn(9,430,.8),"Polyphone rejected the reset fixture");
        pedalChange(64,true);
        pedalChange(66,true);
        source->noteOff(9);
        check(source->noteOn(10,450,.8) && source->noteOn(11,470,.8),"Polyphone reset fixture exhausted members");
        const auto both=render(frequencies);
        // Keep the new note far from the old cluster so it does not leak
        // into the three-tone estimate of the released and remaining notes.
        constexpr double resetHz=880;
        check(std::ranges::all_of(both,[](double v){return v>.005;}) && !source->noteOn(12,resetHz,.8),
              "Both pedals should reserve the released member before CC121");
        check(source->sendMidiCC({zone.manager(),121,0}) && source->noteOn(12,resetHz,.8),
              "Reset All Controllers did not make the pedal-held member available");
        const auto afterReset=render(frequencies);
        const std::array resetPitches{frequencies[1],resetHz,frequencies[2]};
        const auto resetNote=render(resetPitches);
        std::cout<<"POLYPHONE_DUAL_RESET isolated="<<isolated<<" upper="<<upper
                 <<" before="<<both[0]<<','<<both[1]<<','<<both[2]
                 <<" after="<<afterReset[0]<<','<<afterReset[1]<<','<<afterReset[2]
                 <<" new="<<resetNote[1]<<std::endl;
        check(afterReset[0]<.001 && unchanged(afterReset[1],both[1]) &&
              unchanged(afterReset[2],both[2]) && resetNote[1]>.005,
              "Reset All Controllers affected the wrong member or left a pedal tail");
        source->noteOff(10);
        source->noteOff(11);
        source->noteOff(12);
        const auto afterRelease=render(resetPitches);
        check(std::ranges::all_of(afterRelease,[](double v){return v<1e-4;}),
              "Reset All Controllers left a stuck note");
        source->stopProcessing();
    }
    return 0;
}

// Exercise a known MIDI-only plugin without claiming undeclared host features.
static int realDexedRawMpe(const std::filesystem::path &path,bool verifyPedal,bool comparePedalGate=false,
                          const std::filesystem::path &productionHost={},const std::filesystem::path &output={},
                          bool realtimeDevice=false) {
    const auto [state,semitones]=dexedMpeState(path);
    if(!productionHost.empty())return realDexedHostedMpe(productionHost,path,state,semitones,output,realtimeDevice);
    std::cout<<"DEXED_RAW_MPE memberRange="<<semitones<<std::endl;

    struct Module {
        HMODULE library=nullptr;
        const clap_plugin_entry_t *entry=nullptr;
        bool initialized=false;
        ~Module(){
            if(initialized)entry->deinit();
            if(library)FreeLibrary(library);
        }
    } module;
    module.library=LoadLibraryW(path.c_str());
    check(module.library!=nullptr,"Could not load the Dexed CLAP fixture");
    module.entry=reinterpret_cast<const clap_plugin_entry_t *>(
        GetProcAddress(module.library,"clap_entry"));
    const auto filename=pathToUtf8(path);
    check(module.entry && module.entry->init(filename.c_str()),"Dexed CLAP entry initialization failed");
    module.initialized=true;
    const auto *factory=static_cast<const clap_plugin_factory_t *>(module.entry->get_factory(CLAP_PLUGIN_FACTORY_ID));
    check(factory && factory->get_plugin_count(factory)==1,"Expected a single Dexed CLAP descriptor");
    const auto *desc=factory->get_plugin_descriptor(factory,0);
    check(desc && desc->id && desc->version && std::string_view(desc->id)=="com.digital-suburban.dexed" &&
          std::string_view(desc->version)=="1.0.1","Expected Dexed CLAP 1.0.1");
    const clap_host_t host{CLAP_VERSION,nullptr,"Centweave probe","BingAlpha","","1",
        [](const clap_host_t *,const char *)->const void *{return nullptr;},
        [](const clap_host_t *){},[](const clap_host_t *){},[](const clap_host_t *){}};

    constexpr double low=430.,high=450.,newHigh=467.,pedalBend=523.25;
    struct PedalResult {
        std::array<double,3> after{};
        std::array<double,3> bendWhileHeld{};
        std::vector<float> heldPcm,releasePcm;
    };
    const auto run=[&](bool bendBeforeOn,bool releasePedal,bool gateInHost=false,bool bendDuringHold=false) {
        struct Instance {
            const clap_plugin_t *plugin=nullptr;
            bool active=false,running=false;
            ~Instance(){
                if(running)plugin->stop_processing(plugin);
                if(active)plugin->deactivate(plugin);
                if(plugin)plugin->destroy(plugin);
            }
        } instance;
        instance.plugin=factory->create_plugin(factory,&host,desc->id);
        const auto *plugin=instance.plugin;
        check(plugin && plugin->init(plugin),"Dexed fixture initialization failed");
        const auto *ports=static_cast<const clap_plugin_note_ports_t *>(plugin->get_extension(plugin,CLAP_EXT_NOTE_PORTS));
        clap_note_port_info_t port{};
        check(ports && ports->get(plugin,0,true,&port) &&
              port.supported_dialects==CLAP_NOTE_DIALECT_MIDI,
              "Dexed fixture no longer advertises only raw MIDI");
        const auto *stateExtension=static_cast<const clap_plugin_state_t *>(plugin->get_extension(plugin,CLAP_EXT_STATE));
        struct StateInput {std::span<const std::uint8_t> bytes;std::size_t cursor=0;} input{state};
        const clap_istream_t stream{&input,[](const clap_istream_t *s,void *dst,std::uint64_t count)->std::int64_t {
            auto &input=*static_cast<StateInput *>(s->ctx);
            const auto n=std::min<std::uint64_t>(count,input.bytes.size()-input.cursor);
            if(n)std::memcpy(dst,input.bytes.data()+input.cursor,std::size_t(n));
            input.cursor+=n;
            return std::int64_t(n);
        }};
        check(stateExtension && stateExtension->load(plugin,&stream),"Dexed rejected its MPE state");
        check(plugin->activate(plugin,48000,1,128),"Dexed CLAP activation failed");
        instance.active=true;
        check(plugin->start_processing(plugin),"Dexed CLAP processing did not start");
        instance.running=true;
        std::array<clap_event_midi_t,4> events{};
        std::uint32_t eventCount=0;
        const auto send=[&](unsigned status,unsigned msb,unsigned lsb) {
            auto &event=events.at(eventCount++);
            event.header={sizeof(event),0,CLAP_CORE_EVENT_SPACE_ID,CLAP_EVENT_MIDI,0};
            event.port_index=0;
            event.data[0]=std::uint8_t(status);
            event.data[1]=std::uint8_t(msb);
            event.data[2]=std::uint8_t(lsb);
        };
        const auto bend=[&](unsigned channel,double hz){
            const auto value=unsigned(std::lround(8192+12*std::log2(hz/440.)*8192/semitones));
            send(0xe0|channel,value&127,value>>7);
        };
        struct EventInput {const decltype(events) &messages;const std::uint32_t &count;} eventInput{events,eventCount};
        const clap_input_events_t inEvents{&eventInput,
            [](const clap_input_events_t *in){return static_cast<EventInput *>(in->ctx)->count;},
            [](const clap_input_events_t *in,std::uint32_t index)->const clap_event_header_t *{
                return &static_cast<EventInput *>(in->ctx)->messages[index].header;
            }};
        const clap_output_events_t outEvents{nullptr,[](const clap_output_events_t *,const clap_event_header_t *){return true;}};
        std::int64_t clock=0;
        auto capture=[&](unsigned blocks=72){
            float left[128]{},right[128]{};
            float *channels[]{left,right};
            clap_audio_buffer_t output{};
            output.channel_count=2;output.data32=channels;
            std::vector<float> pcm(blocks*256);
            for(unsigned b=0;b<blocks;++b){
                clap_process_t process{};
                process.steady_time=clock;process.frames_count=128;
                process.audio_outputs=&output;process.audio_outputs_count=1;
                process.in_events=&inEvents;process.out_events=&outEvents;
                check(plugin->process(plugin,&process)!=CLAP_PROCESS_ERROR,"Dexed raw-MIDI rendering failed");
                eventCount=0;clock+=128;
                for(unsigned i=0;i<128;++i){
                    pcm[b*256+i*2]=left[i];pcm[b*256+i*2+1]=right[i];
                }
            }
            return pcm;
        };
        capture();
        for(const auto [channel,hz]:{std::pair{1u,low},std::pair{2u,high}}){
            if(bendBeforeOn)bend(channel,hz);
            send(0x90|channel,69,110);
            if(!bendBeforeOn)bend(channel,hz);
        }
        const auto onset=threeToneLevels(capture(),{low,440.,high});
        bend(2,newHigh);
        const auto moved=threeToneLevels(capture(),{low,high,newHigh});
        std::cout<<"DEXED_RAW_MPE beforeOn="<<bendBeforeOn<<" onset="<<onset[0]<<','<<onset[1]<<','<<onset[2]
                 <<" moved="<<moved[0]<<','<<moved[1]<<','<<moved[2]<<std::endl;
        if(bendBeforeOn)check(onset[1]>.001 && onset[0]<onset[1]*.25 && onset[2]<onset[1]*.25,
                             "Dexed unexpectedly retained inactive channel bends");
        else {
            check(onset[0]>.001 && onset[2]>.001 && onset[1]<std::min(onset[0],onset[2])*.25 &&
                  moved[0]>.001 && moved[2]>.001 && moved[1]<std::min(moved[0],moved[2])*.25,
                  "Dexed did not preserve the other same-key member during independent pitch bend");
            if(!gateInHost){
                send(0xb0,64,127);
                send(0x82,69,0);
            }
            PedalResult result;
            result.heldPcm=capture(96);
            const auto held=threeToneLevels(result.heldPcm,{low,high,newHigh});
            check(held[0]>.001 && held[2]>held[0]*.5,"Dexed lost the pedal-held member");
            if(bendDuringHold){
                bend(2,pedalBend);
                result.bendWhileHeld=threeToneLevels(capture(80),{low,newHigh,pedalBend},0,8192,true);
            }
            if(releasePedal){
                if(gateInHost)send(0x82,69,0);
                else send(0xb0,64,0);
            }
            result.releasePcm=capture(160);
            result.after=threeToneLevels(result.releasePcm,{low,high,bendDuringHold && gateInHost?pedalBend:newHigh});
            std::cout<<"DEXED_RAW_MPE hostGate="<<gateInHost<<" pedalHeld="<<held[0]<<','<<held[2]
                     <<" pedalUp="<<releasePedal<<" after="<<result.after[0]<<','<<result.after[2]<<std::endl;
            return result;
        }
        return PedalResult{};
    };
    if(comparePedalGate){
        const auto native=run(false,true);
        const auto host=run(false,true,true);
        const auto difference=[](std::span<const float> a,std::span<const float> b){
            check(a.size()==b.size(),"Different PCM lengths in the Dexed pedal comparison");
            double peak=0;
            for(std::size_t i=0;i<a.size();++i)peak=std::max(peak,std::abs(double(a[i])-b[i]));
            return peak;
        };
        const auto beforeDifference=difference(native.heldPcm,host.heldPcm);
        const auto releaseDifference=difference(native.releasePcm,host.releasePcm);
        const auto nativeBend=run(false,true,false,true).bendWhileHeld;
        const auto hostBend=run(false,true,true,true).bendWhileHeld;
        std::cout<<"DEXED_PEDAL_GATE pcmDifference="<<beforeDifference<<','<<releaseDifference
                 <<" native="<<nativeBend[0]<<','<<nativeBend[1]<<','<<nativeBend[2]
                 <<" host="<<hostBend[0]<<','<<hostBend[1]<<','<<hostBend[2]<<std::endl;
        check(beforeDifference<=1e-6 && releaseDifference<=1e-6,
              "Host gate changed the held or released Dexed PCM without additional expression");
        check(nativeBend[1]>.001 && nativeBend[2]<nativeBend[1]*.1 &&
              hostBend[2]>.001 && hostBend[1]<hostBend[2]*.1 &&
              nativeBend[0]>.001 && std::abs(hostBend[0]/nativeBend[0]-1)<.1,
              "Host gate did not isolate bending of the pedal-held Dexed member");
        return 0;
    }
    run(true,false);
    const auto held=run(false,false).after;
    if(verifyPedal){
        const auto released=run(false,true).after;
        // The factory patch decays on both sustained notes, so compare equal times.
        check(held[0]>.0001 && held[2]>.0001 &&
              std::abs(released[0]/held[0]-1)<.1 && released[2]<held[2]*.8,
              "Dexed raw MIDI pedal release affected the other same-key member");
    }
    return 0;
}

static void realSixSinesDevice(const std::filesystem::path &host,const std::filesystem::path &path,
                               const std::string &state,const MpeOutputConfig &mpe){
    constexpr unsigned rate=48000,capacity=132000;
    constexpr double first=430,second=450,bent=467,reused=438;
    struct Capture final:AudioCallbackObserver {
        std::vector<float> pcm=std::vector<float>(capacity*2);
        std::atomic<unsigned> frames{0};
        void enter() noexcept override {}
        void leave(float *output,std::uint32_t count) noexcept override {
            const auto at=frames.load(std::memory_order_relaxed);
            const auto written=std::min(count,capacity-at);
            std::copy_n(output,written*2,pcm.data()+at*2);
            frames.store(at+written,std::memory_order_release);
            std::fill_n(output,count*2,0.f);
        }
    } capture;
    Document d;
    d.bpm=120;d.masterGain=1;
    auto &instrument=d.channels[0];
    instrument.kind="clap";instrument.asset=pathToUtf8(path);
    instrument.pluginState=state;instrument.gain=1;instrument.mixer=0;
    auto &pattern=d.patterns[0];
    d.clips[0].length=Beat(7);
    auto note=[&](Beat at,Beat duration,double hz){
        Note value{newId(),at,duration,Pitch{PitchBinding::AbsoluteHz,hz},.8,instrument.id};
        value.midiChannel=6;
        return value;
    };
    auto changed=note(Beat(1,4),Beat(7,4),second);
    changed.pitchCurve={{Beat{},0,true},{Beat(1),1200*std::log2(bent/second),true}};
    changed.pressureCurve={{Beat{},0,true},{Beat(1),.625,true}};
    changed.brightnessCurve={{Beat{},64./127,true},{Beat(1),.875,true}};
    pattern.notes={note(Beat{},Beat(7),first),changed,
                   note(mpe.members==3?Beat(11,4):Beat(17,4),Beat(3),reused)};
    pattern.midiControls={{newId(),Beat(7,4),instrument.id,6,64,127,false},
                          {newId(),Beat(4),instrument.id,6,64,0,false}};

    const auto stage=[&](const char *name){
        std::cout<<"SIX_SINES_MPE_DEVICE_STAGE isolated="<<!host.empty()<<" upper="<<mpe.upper
                 <<" members="<<mpe.members<<" stage="<<name<<std::endl;
    };
    auto engine=std::make_unique<AudioEngine>();
    stage("open-device");
    MiniaudioBackend device(*engine);
    check(device.sampleRate()==rate,"Six Sines device case requires a 48 kHz endpoint");
    device.enableTiming(true);
    device.attachObserver(&capture);
    engine->setLoop(false);
    stage("prepare-engine");
    engine->prepare(d,path.parent_path(),rate,false,host,device.pluginBridgeFrames());
    stage("settle-editor");
    check(engine->hasPreparedProgramSource(0) && engine->instrument(0)->mpeOutputConfiguration()==mpe &&
          engine->instrument(0)->supportsMpeMasterPitch(),"Device fixture did not use the configured MIDI-MPE receiver");
    // Complete state-load parameter notifications for the stopped editor
    // instance before measuring playback through the private receiver.
    auto *origin=engine->instrument(0);
    origin->stopProcessing();
    engine->mainThreadTick();
    const auto startup=engine->takePluginRestartRequests();
    auto originOnly=startup;
    originOnly.sources=0;
    check(!originOnly && (!startup.sources ||
          (startup.sources==1 && origin->refreshStoppedMetadata())),
          "Six Sines could not settle its stopped editor after loading state");
    stage("seek");
    engine->seek(0,device.playbackServiceFrames());
    const auto latency=engine->latencyFrames();
    const auto generation=engine->playbackGeneration();
    std::cout<<"SIX_SINES_MPE_DEVICE_BEGIN isolated="<<!host.empty()
             <<" upper="<<mpe.upper<<" members="<<mpe.members<<std::endl;
    device.start();
    const auto deadline=std::chrono::steady_clock::now()+std::chrono::seconds(8);
    while(capture.frames.load(std::memory_order_acquire)<capacity && std::chrono::steady_clock::now()<deadline){
        engine->mainThreadTick();
        const bool processingError=engine->takePluginProcessingError();
        const auto restart=engine->takePluginRestartRequests();
        if(processingError || restart){
            std::cerr<<"SIX_SINES_MPE_DEVICE_FAILURE isolated="<<!host.empty()<<" upper="<<mpe.upper
                     <<" members="<<mpe.members<<" position="<<engine->position()<<" processingError="<<processingError
                     <<" origin="<<restart.sources<<" receiver="<<restart.replaySources
                     <<" originSuspended="<<engine->instrument(0)->processingSuspendedForRestart()
                     <<" receiverSuspended="<<engine->renderInstrument(0)->processingSuspendedForRestart()<<std::endl;
            throw std::runtime_error(engine->processingErrorReason().empty()?
                "Six Sines device processing requested restart":engine->processingErrorReason());
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    check(device.stop() && capture.frames.load()==capacity,"Six Sines device capture did not complete");
    const auto timing=device.callbackTiming();
    const auto events=device.deviceEvents();
    check(timing.coherent && timing.callbacks && !timing.overBudget && events.started==1 &&
          !events.unexpectedStops && !events.rerouted && !events.interruptionBegan &&
          engine->playbackGeneration()==generation && !engine->takePluginProcessingError() &&
          std::all_of(capture.pcm.begin(),capture.pcm.end(),[](float value){return std::isfinite(value);}),
          "Six Sines MIDI-MPE device session or callback budget failed");

    const auto levels=[&](unsigned frame,std::array<double,3> frequencies){
        check(frame+latency+4096<=capacity,"Six Sines measurement exceeds capture");
        const auto window=std::span(capture.pcm).subspan(2*(frame+latency),8192);
        return std::array{threeToneLevels(window,frequencies,0),threeToneLevels(window,frequencies,1)};
    };
    const auto magnitude=[](const auto &stereo,unsigned tone){return std::hypot(stereo[0][tone],stereo[1][tone]);};
    const auto pan=[](const auto &stereo,unsigned tone){return stereo[1][tone]/std::max(1e-9,stereo[0][tone]);};
    const auto before=levels(16000,{first,second,bent});
    const auto moving=levels(39000,{first,bent,reused});
    const auto held=levels(56000,{first,bent,reused});
    const auto next=levels(81000,{first,bent,reused});
    const auto released=levels(113000,{first,bent,reused});
    std::cout<<"SIX_SINES_MPE_DEVICE isolated="<<!host.empty()<<" upper="<<mpe.upper<<" members="<<mpe.members
             <<" rate="<<rate<<" period="<<device.period()<<" bridge="<<(host.empty()?0:device.pluginBridgeFrames())
             <<" callbacks="<<timing.callbacks<<" overBudget="<<timing.overBudget
             <<" first="<<magnitude(before,0)<<" second="<<magnitude(before,1)
             <<" bentBeforeRelease="<<magnitude(moving,1)<<" panBeforeRelease="<<pan(moving,1)
             <<" bentTail="<<magnitude(held,1)<<" bentPan="<<pan(held,1)
             <<" heldWithNew="<<magnitude(next,1)<<" newDuringTail="<<magnitude(next,2)
             <<" releasedTail="<<magnitude(released,1)<<" reused="<<magnitude(released,2)
             <<" outputMuted=1"<<std::endl;
    check(magnitude(before,0)>.001 && magnitude(before,1)>.001 && magnitude(held,1)>magnitude(before,1)*1.2 &&
          pan(held,1)>pan(before,1)*1.2,"Same-key pitch, pressure or timbre did not reach the pedal-held voice");
    for(const auto &part:{held,next,released})
        check(std::abs(magnitude(part,0)/magnitude(before,0)-1)<.12,"MPE expression or reuse changed the other note");
    check(std::abs(magnitude(next,1)/magnitude(held,1)-1)<.12 &&
          (mpe.members==3?magnitude(next,2)>.001:magnitude(next,2)<.001),
          "A member change altered the reserved tail");
    check(magnitude(released,1)<magnitude(held,1)*.1 && magnitude(released,2)>.001 &&
          std::abs(pan(released,2)/pan(before,1)-1)<.12,
          "Pedal release did not release the old tone or the new note inherited its expression");
}
#endif
static int realSixSinesModulation(const std::filesystem::path &host,const std::filesystem::path &path,
                                  bool device=false,bool upperZone=false,
                                  std::optional<bool> isolatedMode=std::nullopt,bool resetDamper=false){
    constexpr double lower=430,upper=450,bent=467;
    // Six Sines v1.2.1 Main modulation slots. Pressure drives gain,
    // bipolar timbre drives pan. CC74=64 keeps the init patch centred.
    constexpr std::array<std::pair<unsigned,double>,7> patch{{
        {500,.45},{620,5100./8192},{621,.8},{650,10./2000},
        {622,5103./8192},{623,.8},{651,15./2000}
    }};
    for(bool isolated:{false,true})for(unsigned members:{2u,3u}){
        if(isolatedMode && isolated!=*isolatedMode)continue;
        const auto create=[&](const std::string &state){
            return isolated && !device?makeRemotePlugin(host,path,48000,0,state):makePlugin(path,48000,0,state);
        };
        auto source=create({});
        check(source->supportsLivePitch() && !source->supportsMpeMasterPitch() && !source->usesSharedMidiPitchBend(),
              "Six Sines should start on its native dialect");
        // Activate the synth's own MPE mode in the version-pinned test state.
        const auto saved=source->saveState();
        std::string native(saved.begin(),saved.end());
        const auto start=native.find("<mpe active=\"0\"");
        check(start!=std::string::npos,"Six Sines MPE state marker missing");
        const auto end=native.find("/>",start);
        check(end!=std::string::npos,"Six Sines MPE state is incomplete");
        native.replace(start,end-start+2,"<mpe active=\"1\" bendRange=\"24\" />");
        source->loadState(std::vector<std::uint8_t>(native.begin(),native.end()));
        source->stopProcessing();
        if(source->takeRestartRequest())
            check(source->refreshStoppedMetadata(),"Six Sines could not refresh restored metadata while stopped");
        const MpeOutputConfig mpe{upperZone,members,24,true};
        const auto configured=source->configureMpeOutput(mpe);
        if(!configured || !source->supportsMpeMasterPitch() || !source->supportsPressure() ||
           !source->supportsBrightness() || source->midiNoteChannelMask()){
            std::cerr<<"Six Sines MPE metadata: isolated="<<isolated<<" configured="<<configured
                     <<" pitch="<<source->supportsMpeMasterPitch()<<" pressure="<<source->supportsPressure()
                     <<" brightness="<<source->supportsBrightness()<<" direct channels="<<source->midiNoteChannelMask()
                     <<" restart requested="<<source->takeRestartRequest()<<'\n';
            throw std::runtime_error("Six Sines MIDI-MPE dialect selection or metadata failed");
        }
        source->setOfflineRender(true);
        renderRealExpression(*source,1024);
        source->stopProcessing();
        for(const auto &[id,value]:patch){
            source->setParameter(id,value);
            renderRealExpression(*source,512);
            source->stopProcessing();
        }
        const auto settings=source->parameters();
        for(const auto &[id,value]:patch){
            const auto found=std::find_if(settings.begin(),settings.end(),[&](const auto &p){return p.id==id;});
            check(found!=settings.end() && std::abs(found->value-value)<1e-5,"Six Sines modulation slot did not apply");
        }
        const auto restored=capturePluginState(*source);
#ifdef _WIN32
        if(device){
            source.reset();
            realSixSinesDevice(isolated?host:std::filesystem::path{},path,restored,mpe);
            continue;
        }
#endif
        source=create(restored);
        check(source->mpeOutputConfiguration()==mpe && source->supportsMpeMasterPitch() &&
              source->reservesMpeDamperMembers(),
              "Six Sines MIDI-MPE tail policy did not survive state restore");
        const auto controllerChannel=members==3?6u:mpe.manager();
        if(members==3)
            check(source->configureProjectMidiSource(controllerChannel,true),"Could not bind the real project MPE source");
        source->setOfflineRender(true);
        // Six Sines applies restored MPE state on its first audio block.
        renderRealExpression(*source,1024);
        auto render=[&]{
            const auto pcm=renderRealExpression(*source,12288);
            return std::array{threeToneLevels(pcm,{lower,upper,bent},0),threeToneLevels(pcm,{lower,upper,bent},1)};
        };
        const auto magnitude=[](const auto &stereo,unsigned tone){return std::hypot(stereo[0][tone],stereo[1][tone]);};
        const auto pan=[](const auto &stereo,unsigned tone){return stereo[1][tone]/std::max(1e-9,stereo[0][tone]);};
        check(source->noteOn(1,lower,.8) && source->noteOn(2,upper,.8),"Six Sines modulation notes rejected");
        const auto base=render();
        check(source->setPressure(1,.875),"Six Sines pressure delivery rejected");
        const auto pressed=render();
        check(source->setBrightness(2,.875),"Six Sines brightness delivery rejected");
        source->setPitch(2,bent);
        const auto combined=render();
        check(source->setPressure(1,0) && source->setBrightness(2,64./127),"Six Sines expression reset rejected");
        const auto reset=render();
        std::cout<<"SIX_SINES_MIDI_MPE_EXPRESSION isolated="<<isolated
                 <<" gain1="<<magnitude(base,0)<<','<<magnitude(pressed,0)<<','<<magnitude(combined,0)<<','<<magnitude(reset,0)
                 <<" gain2="<<magnitude(base,1)<<','<<magnitude(pressed,1)<<','<<magnitude(combined,2)<<','<<magnitude(reset,2)
                 <<" pan1="<<pan(base,0)<<','<<pan(pressed,0)<<','<<pan(combined,0)
                 <<" pan2="<<pan(base,1)<<','<<pan(pressed,1)<<','<<pan(combined,2)<<','<<pan(reset,2)<<'\n';
        check(magnitude(base,0)>.001 && magnitude(base,1)>.001 &&
              magnitude(pressed,0)>magnitude(base,0)*1.2 &&
              std::abs(magnitude(pressed,1)/magnitude(base,1)-1)<.1,
              "Pressure did not change just the target voice");
        check(pan(combined,2)>pan(base,1)*1.2 &&
              std::abs(pan(combined,0)/pan(pressed,0)-1)<.1 &&
              std::abs(magnitude(combined,0)/magnitude(pressed,0)-1)<.1 &&
              magnitude(combined,1)<magnitude(base,1)*.1,
              "Brightness and pitch did not change just the target voice");
        check(std::abs(magnitude(reset,0)/magnitude(base,0)-1)<.1 &&
              std::abs(pan(reset,2)/pan(base,1)-1)<.1 && magnitude(reset,2)>.001,
              "Expression reset changed the wrong voice or lost its pitch");

        // A full zone must retain the damper-held member. With another
        // channel available, the replacement can sound during the tail.
        constexpr double replacement=438,replacementBent=518;
        const auto measure=[&](double newFrequency,unsigned frames=48000){
            const auto pcm=renderRealExpression(*source,frames);
            return std::array{threeToneLevels(pcm,{lower,bent,newFrequency},0),
                              threeToneLevels(pcm,{lower,bent,newFrequency},1)};
        };
        const auto same=[&](const auto &before,const auto &after,unsigned tone){
            return std::abs(magnitude(after,tone)/magnitude(before,tone)-1)<.12 &&
                   std::abs(pan(after,tone)/pan(before,tone)-1)<.12;
        };
        if(members==2)
            check(!source->noteOn(3,replacement,.8),"A live MPE zone exceeded its two members");
        check(source->setPressure(2,.625) && source->setBrightness(2,.875),
              "Could not give the damper-held note identifiable expression");
        const auto beforePedal=measure(replacement);
        check(source->sendMidiCC({controllerChannel,64,127}),"Six Sines damper down rejected");
        renderRealExpression(*source,256);
        source->noteOff(2);
        if(resetDamper){
            const auto foreign=members==3?7u:unsigned(mpe.member(1));
            check(source->sendMidiCC({foreign,121,0}),"Foreign source Reset All Controllers was rejected");
        }else if(members==3)
            check(source->sendMidiCC({7,64,0}),"Foreign source controller delivery failed");
        const auto pedal=measure(replacement);
        check(source->isNoteHeld(1) && !source->isNoteHeld(2) && same(beforePedal,pedal,1),
              "Six Sines lost a released note or its expression under the damper");
        if(members==2){
            check(!source->noteOn(3,replacement,.8),"The damper-held member was allocated prematurely");
            const auto denied=measure(replacement);
            check(same(pedal,denied,0) && same(pedal,denied,1),
                  "An exhausted MPE zone changed an existing voice");
        }
        if(resetDamper){
            std::array<MidiCCMessage,maxMidiCCBatch> full{};
            full.fill(MidiCCMessage{controllerChannel,1,0});
            full.front()={controllerChannel,121,0};
            check(!source->sendMidiCCBatch(full),"Oversized expanded reset batch was accepted");
            if(members==2)check(!source->noteOn(3,replacement,.8),"Rejected reset batch freed a reserved member");
            const std::array resetBatch{MidiCCMessage{controllerChannel,121,0},MidiCCMessage{controllerChannel,121,0}};
            check(source->sendMidiCCBatch(resetBatch),"Six Sines damper reset batch rejected");
        }else if(members==2)
            check(source->sendMidiCC({controllerChannel,64,0}),"Six Sines damper release rejected");
        const bool accepted=source->noteOn(3,replacement,.8);
        if(resetDamper && !accepted){
            const auto afterReset=measure(replacement);
            std::cerr<<"Six Sines old tone before/after raw CC121 "<<magnitude(pedal,1)<<'/'<<magnitude(afterReset,1)<<'\n';
        }
        check(accepted,"Six Sines did not allocate the available member");
        const auto reused=measure(replacement);
        check(!source->setPressure(2,.125) && !source->setBrightness(2,.125),
              "A released logical note still accepted member expression");
        source->setPitch(2,380);source->noteOff(2);
        check(source->setPressure(3,.875) && source->setBrightness(3,.875),
              "Six Sines replacement did not accept member expression");
        source->setPitch(3,replacementBent);
        const auto modified=measure(replacementBent);
        check(source->sendMidiCC({controllerChannel,64,0}),"Six Sines damper up rejected");
        const auto pedalUp=measure(replacementBent);
        std::cout<<"SIX_SINES_MIDI_MPE_PEDAL isolated="<<isolated<<" members="<<members
                 <<" upper="<<upperZone<<" reset="<<resetDamper;
        for(const auto &row:{beforePedal,pedal,reused,modified,pedalUp})
            std::cout<<" gain="<<magnitude(row,0)<<','<<magnitude(row,1)<<','<<magnitude(row,2)
                     <<" pan="<<pan(row,0)<<','<<pan(row,1)<<','<<pan(row,2);
        std::cout<<std::endl;
        check(same(pedal,reused,0) && magnitude(reused,2)>.001 &&
              std::abs(pan(reused,2)/pan(base,1)-1)<.12,
              "A new member inherited stale expression or changed the held note");
        if(members==3 && !resetDamper)
            check(same(pedal,reused,1) && same(reused,modified,1),
                  "An available MPE member changed the sustained note's expression");
        else
            check(magnitude(reused,1)<magnitude(pedal,1)*.1,
                  "Pedal up did not release the reserved MPE member");
        check(same(reused,modified,0) && magnitude(modified,2)>magnitude(reused,2)*1.2 &&
              pan(modified,2)>pan(reused,2)*1.2,
              "Bend, pressure or brightness on the new member changed the wrong note");
        check(same(modified,pedalUp,0) && same(modified,pedalUp,2) &&
              magnitude(pedalUp,1)<magnitude(pedal,1)*.1,
              "Damper up did not release just the physically released MPE note");

        if(resetDamper){
            check(source->sendMidiCC({controllerChannel,64,127}),"Could not hold the tail for zone All Sound Off");
            renderRealExpression(*source,256);
            source->noteOff(3);
            const auto held=measure(replacementBent);
            if(members==3){
                check(source->sendMidiCC({7,120,0}),"Could not send unbound All Sound Off");
                const auto foreign=measure(replacementBent);
                check(same(held,foreign,0) && same(held,foreign,2),"Unbound All Sound Off affected the private zone");
            }
            check(source->sendMidiCC({controllerChannel,120,0}),"Zone All Sound Off was rejected");
            check(!source->isNoteHeld(1) && !source->isNoteHeld(3),"All Sound Off did not clear logical notes");
            constexpr double next=493;
            check(source->noteOn(4,next,.8),"All Sound Off did not make a member immediately available");
            const auto freshAudio=renderRealExpression(*source,12288);
            const auto cleared=std::array{threeToneLevels(freshAudio,{lower,bent,replacementBent},0,4096,true),
                                          threeToneLevels(freshAudio,{lower,bent,replacementBent},1,4096,true)};
            const auto fresh=threeToneLevels(freshAudio,{lower,replacementBent,next},0,4096,true);
            std::cout<<"SIX_SINES_ZONE_SOUND_OFF upper="<<upperZone<<" isolated="<<isolated<<" members="<<members
                     <<" held="<<magnitude(held,0)<<','<<magnitude(held,2)
                     <<" after="<<magnitude(cleared,0)<<','<<magnitude(cleared,2)<<" new="<<fresh[2]<<'\n';
            check(magnitude(held,0)>.001 && magnitude(held,2)>.001 &&
                  magnitude(cleared,0)<magnitude(held,0)*.03 && magnitude(cleared,2)<magnitude(held,2)*.03 &&
                  fresh[2]>.001,"Zone All Sound Off left a sounding old note or choked the new note");
        }

    }
    return 0;
}
#ifdef _WIN32
static int projectMpeRestart(const std::filesystem::path &host,const std::filesystem::path &path,bool nativeBefore,bool nativeAfter,unsigned bridge){
 struct RestartSignal {
  HANDLE mapping=nullptr;
  volatile LONG *value=nullptr;
  ~RestartSignal(){
   SetEnvironmentVariableW(L"CW_TEST_PEDAL_RESTART_MAP",nullptr);
   if(value)UnmapViewOfFile(const_cast<const LONG *>(value));
   if(mapping)CloseHandle(mapping);
  }
 } signal;
 static std::atomic<unsigned> wakes{0};
 struct WakeScope {
  WakeScope(){setPluginRestartWakeup([]() noexcept {wakes.fetch_add(1,std::memory_order_relaxed);});}
  ~WakeScope(){setPluginRestartWakeup(nullptr);}
 } wakeScope;
 const auto name=L"Local\\Centweave.PedalRestart."+std::to_wstring(GetCurrentProcessId());
 signal.mapping=CreateFileMappingW(INVALID_HANDLE_VALUE,nullptr,PAGE_READWRITE,0,2*sizeof(LONG),name.c_str());
 check(bool(signal.mapping),"Cannot create one-shot restart signal");
 signal.value=static_cast<volatile LONG *>(MapViewOfFile(signal.mapping,FILE_MAP_ALL_ACCESS,0,0,2*sizeof(LONG)));
 check(signal.value && SetEnvironmentVariableW(L"CW_TEST_PEDAL_RESTART_MAP",name.c_str()),"Cannot share one-shot restart signal");
 for(bool isolated:{false,true})for(bool upper:{false,true}){
  wakes.store(0,std::memory_order_relaxed);
  InterlockedExchange(signal.value,nativeBefore?5:0);
  InterlockedExchange(signal.value+1,0);
  Document d;
  d.channels[0].kind="clap";d.channels[0].asset=pathToUtf8(path);d.masterGain=1;d.bpm=120;
  auto seed=makePlugin(path,48000,0,{});
  check(seed->configureMpeOutput({upper,7,48}),"Timeline MPE output configuration rejected");
  d.channels[0].pluginState=capturePluginState(*seed);
  const auto channel=d.channels[0].id;
  auto &p=d.patterns[0];
  d.clips[0].length=Beat(8);
  Note held{newId(),Beat{},Beat(1,2),Pitch{PitchBinding::AbsoluteHz,431},1,channel};
  held.midiChannel=2;held.pressureCurve={{Beat{},25./127,true}};
  Note next{newId(),Beat(3,4),Beat(3),Pitch{PitchBinding::AbsoluteHz,445},1,channel};
  next.midiChannel=2;
  p.notes={held,next};
  p.midiControls={{newId(),Beat{},channel,2,64,127,false},{newId(),Beat{},channel,2,7,80,false},
                  {newId(),Beat(26,25),channel,2,7,101,false},{newId(),Beat(5,2),channel,2,64,0,false}};
  p.masterExpression={{newId(),Beat{},channel,2,48./127,true}};
  p.masterPitch={{newId(),Beat{},channel,2,50},{newId(),Beat(26,25),channel,2,-50}};
  auto engine=std::make_unique<AudioEngine>();
  engine->prepare(d,path.parent_path(),48000,false,isolated?host:std::filesystem::path{},bridge);
  check(engine->hasPreparedProgramSource(0),"Project did not use its history receiver");
  const auto generation=engine->playbackGeneration();
  std::vector<float> pcm(81920*2);
  bool sawRestart=false,sawAdoption=false;
  for(unsigned at=0;at<81920;at+=256){
   if(at==24576)InterlockedExchange(signal.value,nativeAfter?3:1);
   engine->process(pcm.data()+2*at,256);
   engine->mainThreadTick();
   const bool restarting=engine->linearRestartNeedsService();
   sawAdoption=sawAdoption || (sawRestart && !restarting);
   sawRestart=sawRestart || restarting;
   const bool processingError=engine->takePluginProcessingError();
   const auto restart=engine->takePluginRestartRequests();
   if(processingError || restart){
    std::cerr<<"Timeline MPE frame="<<at<<" isolated="<<isolated<<" upper="<<upper
             <<" nativeBefore="<<nativeBefore<<" nativeAfter="<<nativeAfter
             <<" restartSources="<<restart.sources<<" replaySources="<<restart.replaySources
             <<" processingError="<<processingError<<" reason="<<engine->processingErrorReason()<<'\n';
    throw std::runtime_error("Timeline MPE requested transport stop");
   }
   std::this_thread::sleep_for(std::chrono::milliseconds(6));
  }
  check(InterlockedCompareExchange(signal.value,0,0)==(nativeAfter?4:2) && sawRestart && sawAdoption &&
        engine->playbackGeneration()==generation,"Timeline MPE did not adopt an online replay");
  const auto notifications=wakes.load(std::memory_order_relaxed);
  check(notifications>=(isolated?2u:1u),"Completed restart history did not wake its control owner");
  std::cout<<"Timeline MPE isolated="<<isolated<<" upper="<<upper<<" wake notifications="<<notifications<<'\n';
  const auto newPortMessages=InterlockedCompareExchange(signal.value+1,0,0);
  check(newPortMessages>0,"Replacement replay never sent events through the relocated note port");
  std::cout<<"Timeline MPE isolated="<<isolated<<" upper="<<upper<<" nativeBefore="<<nativeBefore
           <<" nativeAfter="<<nativeAfter<<" index 1 messages="<<newPortMessages<<'\n';
  const auto quantize=[](double hz){
   const auto midi=69+12*std::log2(hz/440);
   const auto key=std::round(midi);
   return 440*std::exp2((key-69+std::round((midi-key)*8192/48)*48/8192)/12);
  };
  const auto verify=[&](unsigned frame,bool tail,unsigned volume,double cents){
   const auto factor=std::exp2(cents/1200);
   const bool native=frame>=43000?nativeAfter:nativeBefore;
   const auto observed=twoToneLevels(std::span(pcm).subspan(2*frame,8192),(native?431:quantize(431))*factor,(native?445:quantize(445))*factor);
   const std::array expected{tail?Note::velocityPlaybackGain*.1*(1+25./127+48./127)*volume/127.:0.,Note::velocityPlaybackGain*.1*(1+48./127)*volume/127.};
   std::cout<<"Timeline MPE isolated="<<isolated<<" upper="<<upper<<" frame="<<frame
            <<" observed="<<observed[0]<<','<<observed[1]<<" expected="<<expected[0]<<','<<expected[1]<<'\n';
   check(std::abs(observed[0]-expected[0])<1e-6 && std::abs(observed[1]-expected[1])<1e-6,
         "Timeline MPE lost CC, expression or retained a released pedal tail");
  };
  verify(19300,true,80,50);verify(43000,true,101,-50);verify(69000,false,101,-50);
  engine->stopProcessing();
 }
 return 0;
}
#endif
static int exaktMemberPitch(const std::filesystem::path &host,const std::filesystem::path &path) {
    constexpr unsigned rate=48000,block=256,frames=12288;
    constexpr std::array<double,3> frequencies{430.,450.,475.};
    ClapNotePortScan raw;
    {
        auto plugin=makeClap(path,rate,0,raw);
        check(plugin && raw.descriptorId=="com.Sonicbits.Exakt" && raw.descriptorVersion=="v1.4.0" &&
              raw.inputs.size()==1 && raw.inputs[0].supportedDialects==2 && raw.selectedInput &&
              raw.selectedInput->dialect==2 && plugin->usesSharedMidiPitchBend(),
              "Expected the unmodified Exakt v1.4.0 ordinary MIDI declaration");
    }
    bool passed=true;
    for(bool isolated:{false,true})for(bool upper:{false,true}){
        const auto create=[&](const std::string &state){
            return isolated?makeRemotePlugin(host,path,rate,0,state):makePlugin(path,rate,0,state);
        };
        auto source=create({});
        const MpeOutputConfig config{upper,2,48,true};
        check(source->configureMpeOutput(config) && source->supportsLivePitch(),
              "Exakt explicit MIDI-MPE selection failed");
        const auto parameters=source->parameters();
        const auto mpe=std::ranges::find(parameters,std::string("MPE"),&PluginParameter::name);
        check(mpe!=parameters.end() && !mpe->readOnly,"Exakt MPE preset setting is unavailable");
        const auto setPatchParameter=[&](std::string_view name,double value){
            const auto found=std::ranges::find(parameters,name,&PluginParameter::name);
            check(found!=parameters.end() && !found->readOnly,"Exakt test patch control is unavailable");
            source->setParameter(found->id,value);
        };
        source->setParameter(mpe->id,1);
        // Exakt's CLAP value labels identify sources 7/8 (Pressure/Timbre)
        // out of 0..8 and destination 1 (Op A Level) out of 0..17.
        setPatchParameter("Operator A Level",.45);
        setPatchParameter("Mod 1 Source",7./8);
        setPatchParameter("Mod 1 Destination",1./17);
        setPatchParameter("Mod 1 Amount",.8);
        setPatchParameter("Mod 2 Source",1.);
        setPatchParameter("Mod 2 Destination",1./17);
        setPatchParameter("Mod 2 Amount",.8);
        source->setOfflineRender(true);
        source->setTransport(120,0,4,4,true,false,0,4);
        std::array<float,block*2> preroll{};
        source->render(preroll.data(),block);
        source->mainThreadTick();
        check(!source->takeProcessingError() && !source->takeRestartRequest(),"Exakt MPE preset setup failed");
        source->stopProcessing();
        source=create(capturePluginState(*source));
        const auto applied=source->parameters();
        const auto enabled=std::ranges::find(applied,mpe->id,&PluginParameter::id);
        check(enabled!=applied.end() && enabled->value==1 && source->mpeOutputConfiguration()==config &&
              source->supportsLivePitch(),"Exakt did not restore the host override or plug-in MPE setting");
        source->setOfflineRender(true);
        source->setTransport(120,0,4,4,true,false,0,4);
        const auto render=[&]{
            std::vector<float> pcm(frames*2);
            for(unsigned at=0;at<frames;at+=block)source->render(pcm.data()+at*2,block);
            source->mainThreadTick();
            check(!source->takeProcessingError() && !source->takeRestartRequest() &&
                  std::ranges::all_of(pcm,[](float sample){return std::isfinite(sample);}),"Exakt render failed");
            return threeToneLevels(pcm,frequencies,0,8192,true);
        };
        check(source->noteOn(1,frequencies[0],.8),"Exakt first microtonal note was rejected");
        const auto solo=render();
        check(source->noteOn(2,frequencies[1],.8) && source->isNoteHeld(1) && source->isNoteHeld(2),
              "Exakt did not retain both notes in the host");
        const auto initial=render();
        source->setPitch(2,frequencies[2]);
        const auto shifted=render();
        check(source->setPressure(1,.8),"Exakt member pressure rejected");
        const auto pressure=render();
        check(source->setBrightness(2,.9),"Exakt member CC74 rejected");
        const auto timbre=render();
        check(source->setPressure(1,0) && source->setBrightness(2,64./127),"Exakt expression reset rejected");
        const auto neutral=render();
        check(source->setPressure(2,.8) && source->setBrightness(2,.9),"Exakt reused-member setup rejected");
        (void)render();
        source->noteOff(2);
        (void)render();
        check(source->noteOn(3,frequencies[2],.8),"Exakt reused-member note rejected");
        const auto reused=render();
        source->stopProcessing();
        const bool independent=solo[0]>.005 && initial[0]>solo[0]*.5 && initial[1]>.005 &&
            initial[2]<initial[1]*.1 && shifted[0]>initial[0]*.5 && shifted[2]>.005 &&
            shifted[1]<initial[1]*.1;
        const bool independentPressure=std::abs(pressure[0]-shifted[0])>.005 &&
            std::abs(pressure[2]-shifted[2])<.0001;
        const bool independentTimbre=std::abs(timbre[2]-pressure[2])>.005 &&
            std::abs(timbre[0]-pressure[0])<.0001;
        const bool reset=std::abs(neutral[0]-shifted[0])<.0001 && std::abs(neutral[2]-shifted[2])<.0001;
        const bool reuseNeutral=std::abs(reused[0]-shifted[0])<.0001 && std::abs(reused[2]-shifted[2])<.0001;
        std::cout<<"EXAKT_EXPRESSION upper="<<upper<<" isolated="<<isolated
                 <<" reference=["<<shifted[0]<<','<<shifted[2]<<"] pressure=["<<pressure[0]<<','<<pressure[2]
                 <<"] cc74=["<<timbre[0]<<','<<timbre[2]<<"] neutral=["<<neutral[0]<<','<<neutral[2]
                 <<"] reused=["<<reused[0]<<','<<reused[2]<<"] pressureIndependent="<<independentPressure
                 <<" cc74Independent="<<independentTimbre<<" reset="<<reset<<" reuseNeutral="<<reuseNeutral<<'\n';
        std::cout<<"EXAKT_MEMBER_PITCH upper="<<upper<<" isolated="<<isolated
                 <<" solo=["<<solo[0]<<','<<solo[1]<<','<<solo[2]<<"] initial=["<<initial[0]<<','<<initial[1]<<','<<initial[2]
                 <<"] shifted=["<<shifted[0]<<','<<shifted[1]<<','<<shifted[2]<<"] independent="<<independent<<'\n';
        passed=passed && independent && independentPressure && independentTimbre && reset && reuseNeutral;
    }
    check(passed,"Exakt pitch, pressure or CC74 did not stay independent in every case");
    return 0;
}
static int talModMemberPitch(const std::filesystem::path &host,const std::filesystem::path &path) {
    constexpr unsigned rate=48000,block=256,frames=12288;
    ClapNotePortScan raw;
    const auto scanned=makeClap(path,rate,0,raw);
    check(scanned && raw.descriptorId=="ch.toguaudioline.talmod" &&
          raw.descriptorVersion=="2.0.1" && raw.inputs.size()==1 &&
          raw.inputs[0].supportedDialects==6 && raw.selectedInput && raw.selectedInput->dialect==4,
          "Expected the TAL-Mod 2.0.1 MIDI-MPE input");

    bool passed=true;
    for(bool isolated:{false,true})for(bool upper:{false,true})for(bool sameKey:{false,true}){
        const std::array<double,3> frequencies=sameKey?std::array{430.,450.,475.}:std::array{430.,530.,555.};
        auto source=isolated?makeRemotePlugin(host,path,rate,0,{}):makePlugin(path,rate,0,{});
        source->setOfflineRender(true);
        source->setTransport(120,0,4,4,true,false,0,4);
        check(source->supportsLivePitch() && source->configureMpeOutput({upper,2,48}),
              "TAL-Mod host MPE configuration failed");
        const auto parameters=source->parameters();
        const auto mpe=std::ranges::find(parameters,std::string("MPE enabled"),&PluginParameter::name);
        const auto mpePitch=std::ranges::find(parameters,std::string("MPE Pitch enabled"),&PluginParameter::name);
        const auto osc2=std::ranges::find(parameters,std::string("Osc2 Volume"),&PluginParameter::name);
        const auto voices=std::ranges::find(parameters,std::string("Number of Voices"),&PluginParameter::name);
        check(mpe!=parameters.end() && mpePitch!=parameters.end() && osc2!=parameters.end() && voices!=parameters.end(),
              "TAL-Mod test patch parameters missing");
        source->setParameter(voices->id,1);
        source->setParameter(mpe->id,1);
        source->setParameter(mpePitch->id,1);
        source->setParameter(osc2->id,0);
        const auto render=[&]{
            std::vector<float> pcm(frames*2);
            for(unsigned at=0;at<frames;at+=block)source->render(pcm.data()+at*2,block);
            source->mainThreadTick();
            check(!source->takeProcessingError() && !source->takeRestartRequest() &&
                  std::ranges::all_of(pcm,[](float sample){return std::isfinite(sample);}),
                  "TAL-Mod test render failed");
            return threeToneLevels(pcm,frequencies,0,8192,true);
        };
        (void)render();
        const auto applied=source->parameters();
        const auto enabled=std::ranges::find(applied,mpe->id,&PluginParameter::id);
        const auto voiceCount=std::ranges::find(applied,voices->id,&PluginParameter::id);
        check(enabled!=applied.end() && enabled->value==1 && voiceCount!=applied.end() && voiceCount->value==1,
              "TAL-Mod test patch did not apply MPE/polyphony");
        check(source->noteOn(1,frequencies[0],.8),"TAL-Mod rejected the first microtonal note");
        const auto solo=render();
        check(source->noteOn(2,frequencies[1],.8) && source->isNoteHeld(1) && source->isNoteHeld(2),
              "TAL-Mod host did not retain both microtonal notes");
        const auto initial=render();
        source->setPitch(2,frequencies[2]);
        const auto shifted=render();
        source->stopProcessing();
        const bool independent=solo[0]>.01 && initial[0]>solo[0]*.5 && initial[1]>.01 && initial[2]<initial[1]*.1 &&
            shifted[0]>initial[0]*.5 && shifted[2]>.01 && shifted[1]<initial[1]*.1;
        std::cout<<"TAL_MOD_MEMBER_PITCH upper="<<upper<<" isolated="<<isolated<<" sameKey="<<sameKey
                 <<" solo=["<<solo[0]<<','<<solo[1]<<','<<solo[2]<<"] initial=["<<initial[0]<<','<<initial[1]<<','<<initial[2]
                 <<"] shifted=["<<shifted[0]<<','<<shifted[1]<<','<<shifted[2]<<"] independent="<<independent<<'\n';
        passed=passed && independent;
    }
    check(passed,"TAL-Mod did not independently retune the second member in every case");
    return 0;
}
static int obtuseGlobalBendProfile(const std::filesystem::path &host,const std::filesystem::path &path) {
    constexpr unsigned rate=48000,block=256,frames=8192;
    constexpr double a4=440;
    const double e5=a4*std::exp2(7./12);
    const double attemptedPitch=a4*std::exp2(9./12);
    {
        ClapNotePortScan raw;
        const auto scanned=makeClap(path,rate,0,raw);
        check(scanned && (raw.descriptorId=="obtuse.synthfm" || raw.descriptorId=="obtuse.sampler") && raw.inputs.size()==1 &&
              raw.inputs.front().supportedDialects==4 && raw.inputs.front().preferredDialect==4 &&
              raw.selectedInput && raw.selectedInput->dialect==4,
              "The Obtuse profile changed the vendor's raw MIDI-MPE note-port selection");
    }
    for(const bool isolated:{false,true}){
        const auto observe=[&](bool secondNote,bool exerciseProfile){
            auto source=isolated?makeRemotePlugin(host,path,rate,0,{}):makePlugin(path,rate,0,{});
            check(!source->supportsLivePitch() && !source->supportsPressure() &&
                  !source->supportsBrightness() && !source->supportsMpeMasterPitch() &&
                  source->midiNoteChannelMask()==0xffff,
                  "Obtuse reported unsupported member expression or lost base MIDI");
            source->setOfflineRender(true);
            source->setTransport(120,0,4,4,true,false,0,4);
            const auto render=[&]{
                std::vector<float> pcm(frames*2);
                for(unsigned at=0;at<frames;at+=block)source->render(pcm.data()+2*at,block);
                check(!source->takeProcessingError() && !source->takeRestartRequest() &&
                      std::ranges::all_of(pcm,[](float value){return std::isfinite(value);}),
                      "Obtuse could not render a valid base MIDI block");
                return pcm;
            };
            check(source->noteOn(1,a4,.8),"Obtuse rejected its unchanged A4");
            const auto sounding=render();
            check(std::ranges::any_of(sounding,[](float value){return std::abs(value)>.01f;}),
                  "Obtuse accepted A4 but did not produce audio");
            if(secondNote)check(source->noteOn(2,e5,.8),"Obtuse rejected a second exact MIDI note");
            if(exerciseProfile){
                check(!source->noteOn(3,445,.8) && !source->isNoteHeld(3),
                      "Obtuse accepted an off-grid note or changed note ownership");
                source->setPitch(1,attemptedPitch);
                source->setPitch(2,attemptedPitch);
                check(!source->setPressure(1,.5) && !source->setBrightness(2,.25) &&
                      !source->setMpeMasterPitch(100),
                      "Obtuse accepted an unsupported expression operation");
            }
            auto pcm=render();
            source->stopProcessing();
            return pcm;
        };
        const auto solo=observe(false,false);
        const auto unmodifiedPair=observe(true,false);
        const auto attemptedPair=observe(true,true);
        float secondNoteDifference=0,pitchDifference=0;
        for(std::size_t i=0;i<attemptedPair.size();++i){
            secondNoteDifference=std::max(secondNoteDifference,std::abs(unmodifiedPair[i]-solo[i]));
            pitchDifference=std::max(pitchDifference,std::abs(attemptedPair[i]-unmodifiedPair[i]));
        }
        check(secondNoteDifference>.01f,"Obtuse's second exact note did not contribute audio");
        check(pitchDifference<=1e-6f,"Rejected Obtuse expression changed the sounding notes");
        std::cout<<"OBTUSE_GLOBAL_BEND_PROFILE isolated="<<isolated<<" frames="<<frames
                 <<" secondNoteDifference="<<secondNoteDifference<<" expressionDifference="<<pitchDifference<<'\n';
    }
    return 0;
}
int main(int argc,char **argv){try{
 if(argc==4 && std::string_view(argv[3])=="--exakt-member-pitch")
  return exaktMemberPitch(std::filesystem::absolute(pathFromUtf8(argv[1])),
                           std::filesystem::absolute(pathFromUtf8(argv[2])));
 if(argc==4 && std::string_view(argv[3])=="--tal-mod-member-pitch")
  return talModMemberPitch(std::filesystem::absolute(pathFromUtf8(argv[1])),
                           std::filesystem::absolute(pathFromUtf8(argv[2])));
 if(argc==4 && std::string_view(argv[3])=="--obtuse-global-bend-profile")
  return obtuseGlobalBendProfile(std::filesystem::absolute(pathFromUtf8(argv[1])),
                                std::filesystem::absolute(pathFromUtf8(argv[2])));
#ifdef _WIN32
 if(argc==4){
  const std::string_view mode=argv[3];
  if(mode=="--project-mpe-restart" || mode=="--project-mpe-restart-native-port" ||
     mode=="--project-mpe-restart-to-mpe" || mode=="--project-mpe-restart-tight")
   return projectMpeRestart(std::filesystem::absolute(pathFromUtf8(argv[1])),std::filesystem::absolute(pathFromUtf8(argv[2])),
                            mode=="--project-mpe-restart-to-mpe",mode=="--project-mpe-restart-native-port",
                            mode=="--project-mpe-restart-tight"?768:1024);
 }
#endif
#ifdef _WIN32
 if(argc==5 && std::string_view(argv[3])=="--polyphone-midi-mpe")
     return polyphoneMidiMpe(std::filesystem::absolute(pathFromUtf8(argv[1])),
                             std::filesystem::absolute(pathFromUtf8(argv[2])),
                             std::filesystem::absolute(pathFromUtf8(argv[4])));
 if(argc==5 && (std::string_view(argv[3])=="--polyphone-live-device-mpe" ||
                std::string_view(argv[3])=="--polyphone-live-device-dual-pedal"))
     return realClapLiveDeviceMpe(std::filesystem::absolute(pathFromUtf8(argv[1])),
                                 std::filesystem::absolute(pathFromUtf8(argv[2])),
                                 std::filesystem::absolute(pathFromUtf8(argv[4])),
                                 std::string_view(argv[3])=="--polyphone-live-device-dual-pedal");
 if(argc==4 && std::string_view(argv[3])=="--dsynth-live-device-mpe")
     return realClapLiveDeviceMpe(std::filesystem::absolute(pathFromUtf8(argv[1])),
                                 std::filesystem::absolute(pathFromUtf8(argv[2])));
 if(argc==4 && std::string_view(argv[3])=="--steinberg-device-expression")
     return steinbergDeviceExpression(std::filesystem::absolute(pathFromUtf8(argv[1])),
                                      std::filesystem::absolute(pathFromUtf8(argv[2])));
 if((argc==4 || argc==5) && std::string_view(argv[3])=="--real-dexed-hosted-mpe")
     return realDexedRawMpe(std::filesystem::absolute(pathFromUtf8(argv[2])),false,false,
                           std::filesystem::absolute(pathFromUtf8(argv[1])),
                           argc==5?std::filesystem::absolute(pathFromUtf8(argv[4])):std::filesystem::path{});
 if(argc==4 && (std::string_view(argv[3])=="--real-dexed-live-mpe" ||
                std::string_view(argv[3])=="--real-dexed-live-device-mpe")){
     const auto host=std::filesystem::absolute(pathFromUtf8(argv[1]));
     const auto path=std::filesystem::absolute(pathFromUtf8(argv[2]));
     const auto [state,semitones]=dexedMpeState(path);
     return realDexedLiveMpe(host,path,encodePluginState(state),semitones,
                             std::string_view(argv[3])=="--real-dexed-live-device-mpe");
 }
 if(argc==5 && std::string_view(argv[3])=="--real-dexed-device-mpe")
     return realDexedRawMpe(std::filesystem::absolute(pathFromUtf8(argv[2])),false,false,
                           std::filesystem::absolute(pathFromUtf8(argv[1])),
                           std::filesystem::absolute(pathFromUtf8(argv[4])),true);
 if(argc==4 && (std::string_view(argv[3])=="--real-dexed-raw-mpe" ||
               std::string_view(argv[3])=="--real-dexed-raw-pedal" ||
               std::string_view(argv[3])=="--real-dexed-host-pedal-probe"))
     return realDexedRawMpe(std::filesystem::absolute(pathFromUtf8(argv[2])),
                           std::string_view(argv[3])=="--real-dexed-raw-pedal",
                           std::string_view(argv[3])=="--real-dexed-host-pedal-probe");
 if((argc==4 || argc==5) && (std::string_view(argv[3])=="--real-six-sines-device" ||
                            std::string_view(argv[3])=="--real-six-sines-device-upper")){
     std::optional<bool> isolated;
     if(argc==5){
         const std::string_view mode=argv[4];
         check(mode=="direct" || mode=="isolated","Expected direct or isolated");
         isolated=mode=="isolated";
     }
     return realSixSinesModulation(std::filesystem::absolute(pathFromUtf8(argv[1])),
                                   std::filesystem::absolute(pathFromUtf8(argv[2])),true,
                                   std::string_view(argv[3])=="--real-six-sines-device-upper",isolated);
 }
#endif
 if(argc==4 && std::string_view(argv[3])=="--real-six-sines-reset"){
     const auto host=std::filesystem::absolute(pathFromUtf8(argv[1]));
     const auto plugin=std::filesystem::absolute(pathFromUtf8(argv[2]));
     for(const auto upper:{false,true})realSixSinesModulation(host,plugin,false,upper,std::nullopt,true);
     return 0;
 }
 if(argc==4 && std::string_view(argv[3])=="--real-six-sines-modulation")
     return realSixSinesModulation(std::filesystem::absolute(pathFromUtf8(argv[1])),std::filesystem::absolute(pathFromUtf8(argv[2])));
 if(argc==4 && std::string_view(argv[3])=="--steinberg-note-expression")
     return steinbergNoteExpression(std::filesystem::absolute(pathFromUtf8(argv[1])),std::filesystem::absolute(pathFromUtf8(argv[2])));
 if(argc==5 && std::string_view(argv[3])=="--steinberg-project-expression"){
     const auto host=std::filesystem::absolute(pathFromUtf8(argv[1]));
     const auto plugin=std::filesystem::absolute(pathFromUtf8(argv[2]));
     const auto output=std::filesystem::absolute(pathFromUtf8(argv[4]));
     for(const unsigned pedal:{64u,66u,0u})steinbergProjectExpression(host,plugin,output,pedal);
     return 0;
 }
 if((argc==4 || argc==5) && std::string_view(argv[3])=="--steinberg-live-expression")
     return steinbergLiveExpression(std::filesystem::absolute(pathFromUtf8(argv[1])),
                                   std::filesystem::absolute(pathFromUtf8(argv[2])),
                                   argc==5?std::filesystem::absolute(pathFromUtf8(argv[4])):std::filesystem::path{});
 if(argc==4 && std::string_view(argv[3])=="--real-native-pitch")
     return realNativePitch(std::filesystem::absolute(pathFromUtf8(argv[1])),std::filesystem::absolute(pathFromUtf8(argv[2])));
 if(argc==4 && std::string_view(argv[3])=="--real-pitch-boundary")
     return realPitchBoundary(std::filesystem::absolute(pathFromUtf8(argv[1])),std::filesystem::absolute(pathFromUtf8(argv[2])));
 if(argc==5 && (std::string_view(argv[3])=="--project-combined" || std::string_view(argv[3])=="--project-combined-native")){
  const auto host=std::filesystem::absolute(pathFromUtf8(argv[1])),path=std::filesystem::absolute(pathFromUtf8(argv[2])),output=std::filesystem::absolute(pathFromUtf8(argv[4]));
  const bool native=std::string_view(argv[3])=="--project-combined-native";
  for(unsigned mode=0;mode<4;++mode){const auto result=projectExpressionCases(host,path,output/std::to_string(mode),native,mode,true);if(result)return result;}return 0;
 }
 if(argc==4 && std::string_view(argv[3])=="--native-expression-reset")return nativeExpressionResetCases(std::filesystem::absolute(pathFromUtf8(argv[1])),std::filesystem::absolute(pathFromUtf8(argv[2])));
 if(argc==4 && std::string_view(argv[3])=="--reject-expression")return unsupportedExpressionCases(std::filesystem::absolute(pathFromUtf8(argv[1])),std::filesystem::absolute(pathFromUtf8(argv[2])));
 if(argc==5 && std::string_view(argv[3])=="--project-native-pedals"){
  const auto host=std::filesystem::absolute(pathFromUtf8(argv[1])),path=std::filesystem::absolute(pathFromUtf8(argv[2])),output=std::filesystem::absolute(pathFromUtf8(argv[4]));
  for(unsigned mode:{1u,2u,3u}){const auto result=projectExpressionCases(host,path,output/std::to_string(mode),true,mode);if(result)return result;}return 0;
 }
 if(argc==5 && std::string_view(argv[3])=="--project-native-expression")return projectExpressionCases(std::filesystem::absolute(pathFromUtf8(argv[1])),std::filesystem::absolute(pathFromUtf8(argv[2])),std::filesystem::absolute(pathFromUtf8(argv[4])),true);
 if(argc==5 && std::string_view(argv[3])=="--project-expression")return projectExpressionCases(std::filesystem::absolute(pathFromUtf8(argv[1])),std::filesystem::absolute(pathFromUtf8(argv[2])),std::filesystem::absolute(pathFromUtf8(argv[4])));
 if(argc==4 && std::string_view(argv[3])=="--prepared-expression")return preparedExpressionCases(std::filesystem::absolute(pathFromUtf8(argv[1])),std::filesystem::absolute(pathFromUtf8(argv[2])));
 if(argc==4 && std::string_view(argv[3])=="--input-expression")return inputExpressionCases(std::filesystem::absolute(pathFromUtf8(argv[1])),std::filesystem::absolute(pathFromUtf8(argv[2])));
 if(argc==4 && std::string_view(argv[3])=="--manager-expression")return managerExpressionCases(std::filesystem::absolute(pathFromUtf8(argv[1])),std::filesystem::absolute(pathFromUtf8(argv[2])));
 if(argc==5 && std::string_view(argv[3])=="--project-native-master")return projectMasterCases(std::filesystem::absolute(pathFromUtf8(argv[1])),std::filesystem::absolute(pathFromUtf8(argv[2])),std::filesystem::absolute(pathFromUtf8(argv[4])),true);
 if(argc==5 && std::string_view(argv[3])=="--project-master")return projectMasterCases(std::filesystem::absolute(pathFromUtf8(argv[1])),std::filesystem::absolute(pathFromUtf8(argv[2])),std::filesystem::absolute(pathFromUtf8(argv[4])));
 if(argc==4 && std::string_view(argv[3])=="--input")return inputMasterCases(std::filesystem::absolute(pathFromUtf8(argv[1])),std::filesystem::absolute(pathFromUtf8(argv[2])));
 if(argc==5 && std::string_view(argv[3])=="--zones")return zoneCases(std::filesystem::absolute(pathFromUtf8(argv[1])),std::filesystem::absolute(pathFromUtf8(argv[2])),std::filesystem::absolute(pathFromUtf8(argv[4])));
 if(argc==4 && std::string_view(argv[3])=="--plain-midi-mpe")return manualMidiMpeCases(std::filesystem::absolute(pathFromUtf8(argv[1])),std::filesystem::absolute(pathFromUtf8(argv[2])));
 if(argc==4 && std::string_view(argv[3])=="--shared-midi-pitch")return sharedMidiPitchCases(std::filesystem::absolute(pathFromUtf8(argv[1])),std::filesystem::absolute(pathFromUtf8(argv[2])));
 if(argc==4 && (std::string_view(argv[3])=="--dsynth-midi-mpe" || std::string_view(argv[3])=="--dsynth-midi-mpe-expression"))
  return dsynthMidiMpeCases(std::filesystem::absolute(pathFromUtf8(argv[1])),std::filesystem::absolute(pathFromUtf8(argv[2])),
                            std::string_view(argv[3])=="--dsynth-midi-mpe-expression");
 check(argc==3 || argc==4,"host pedal fixture [isolated] required");const auto path=std::filesystem::absolute(pathFromUtf8(argv[2]));SharedLibrary module(path);auto calibrate=reinterpret_cast<bool(*)()>(module.symbol("cw_pedal_calibrate"));check(calibrate && calibrate(),"Raw receiver calibration failed");
 auto p=argc==4?makeRemotePlugin(std::filesystem::absolute(pathFromUtf8(argv[1])),path,48000,0,{}):makePlugin(path,48000,0,{});p->setOfflineRender(true);probe::Allocations trace;
 auto run=[&](auto input){std::vector<float> out(8192*2);std::exception_ptr failure;std::thread audio([&]{try{probe::enter(&trace);input();probe::leave();for(unsigned at=0;at<8192;){const auto n=std::min(127u,8192-at);probe::enter(&trace);p->render(out.data()+at*2,n);probe::leave();at+=n;}p->stopProcessing();}catch(...){probe::leave();failure=std::current_exception();}});audio.join();if(failure)std::rethrow_exception(failure);check(!p->takeProcessingError(),"Pedal SDK processing failed");return levels(out);};
 auto same=[](double a,double b){if(std::abs(a-b)>=1e-6)std::cerr<<"PEDAL actual="<<a<<" expected="<<b<<"\n";check(std::abs(a-b)<1e-6,"Pedal voice amplitude/frequency changed unexpectedly");};
 auto first=run([&]{for(unsigned i=0;i<8;++i){p->noteOff(0);p->setPitch(0,880);}check(!p->logicalVoices() && !p->isNoteHeld(0),"Zero ID became a held voice");check(p->sendMidiCC({0,64,127}) && p->noteOn(1,431,1) && p->setPressure(1,.25) && p->setBrightness(1,.2),"Zero-ID events exhausted the valid note queue");});
 auto pair=run([&]{p->noteOff(1);check(p->noteOn(2,445,1) && p->setPressure(2,.75) && p->setBrightness(2,.8),"Reused member note failed");});same(pair[0],first[0]);check(pair[1]>.01,"Reused member was silent");
 auto bent=run([&]{p->setPitch(2,567);check(p->setPressure(2,1) && p->setBrightness(2,0),"New member expression rejected");});same(bent[0],first[0]);same(bent[1],0);check(bent[2]>.01,"New member pitch did not move");
 auto global=run([&]{check(p->sendMidiCC({0,7,64}),"Zone volume rejected");});same(global[0],bent[0]*64/127);same(global[2],bent[2]*64/127);
 auto up=run([&]{check(p->sendMidiCC({0,64,0}),"Damper release rejected");});same(up[0],0);same(up[2],global[2]);
 run([&]{p->noteOff(2);check(p->sendMidiCC({0,7,127}),"Volume reset rejected");});
 auto selected=run([&]{check(p->noteOn(3,431,1) && p->sendMidiCC({0,66,127}),"Sostenuto selection failed");});
 auto sost=run([&]{check(p->noteOn(4,445,1),"Later Sostenuto note failed");p->noteOff(3);p->noteOff(4);});same(sost[0],selected[0]);same(sost[1],0);
 auto ended=run([&]{check(p->sendMidiCC({0,66,0}),"Sostenuto release rejected");});for(auto value:ended)same(value,0);
 auto full=run([&]{check(p->noteOn(101,431,1),"First full-zone member failed");for(unsigned i=1;i<15;++i)check(p->noteOn(101+i,445,1),"Full MPE member allocation failed");});
 check(p->logicalVoices()==15 && full[0]>.01 && full[1]>1,"Full MPE zone did not sound independently");
 if(argc==3){check(!p->noteOn(9999,445,1) && p->logicalVoices()==15 && !p->isNoteHeld(9999),"Member exhaustion changed existing ownership");}
 auto reused=run([&]{check(p->sendMidiCC({0,64,127}) && p->sendMidiCC({0,66,127}),"Dual pedal setup failed");p->noteOff(101);check(p->noteOn(201,445,1),"Full-zone released member was not reusable");p->setPitch(201,567);check(p->setPressure(201,1) && p->setBrightness(201,0),"Full-zone new member expression failed");});
 same(reused[0],full[0]);same(reused[1],full[1]);check(reused[2]>.01 && p->logicalVoices()==15,"Full-zone reuse lost a held note");
 auto late=run([&]{for(unsigned i=0;i<8;++i)p->noteOff(101);});for(unsigned i=0;i<3;++i)same(late[i],reused[i]);check(p->isNoteHeld(201),"Late Note Off stopped the reused member");
 auto damperUp=run([&]{check(p->sendMidiCC({0,64,0}),"Dual pedal damper up failed");});for(unsigned i=0;i<3;++i)same(damperUp[i],reused[i]);
 auto bothUp=run([&]{check(p->sendMidiCC({0,66,0}),"Dual pedal sostenuto up failed");});same(bothUp[0],0);same(bothUp[1],full[1]);same(bothUp[2],reused[2]);
 run([&]{p->noteOff(201);check(p->noteOn(301,431,1) && p->sendMidiCC({0,66,127}) && p->sendMidiCC({0,64,127}),"Reverse dual pedal setup failed");});
 auto reverse=run([&]{p->noteOff(301);check(p->noteOn(401,445,1),"Reverse dual pedal member reuse failed");p->setPitch(401,567);check(p->setPressure(401,1) && p->setBrightness(401,0),"Reverse dual pedal expression failed");});
 same(reverse[0],full[0]);same(reverse[1],full[1]);same(reverse[2],reused[2]);
 auto sostFirstUp=run([&]{check(p->sendMidiCC({0,66,0}),"Reverse dual pedal sostenuto up failed");});for(unsigned i=0;i<3;++i)same(sostFirstUp[i],reverse[i]);
 auto reverseUp=run([&]{check(p->sendMidiCC({0,64,0}),"Reverse dual pedal damper up failed");});for(unsigned i=0;i<3;++i)same(reverseUp[i],bothUp[i]);
 if(argc==3){
  auto congested=run([&]{for(unsigned i=0;i<1024;++i)check(p->sendMidiCC({0,1,0}),"Could not fill native MPE event queue");p->noteOff(401);check(p->isNoteHeld(401),"Full queue forgot an undelivered MPE Note Off");check(p->takeProcessingError(),"Undelivered MPE Note Off was not reported");});
  for(unsigned i=0;i<3;++i)same(congested[i],bothUp[i]);
  auto retried=run([&]{p->noteOff(401);check(!p->isNoteHeld(401),"Drained MPE Note Off retry remained held");});same(retried[0],0);same(retried[1],full[1]);same(retried[2],0);
 }
 auto panic=run([&]{p->silence();check(!p->logicalVoices(),"Panic left full-zone held members");});for(auto value:panic)same(value,0);
 if(argc==4){
  auto exhausted=makeRemotePlugin(std::filesystem::absolute(pathFromUtf8(argv[1])),path,48000,0,{});exhausted->setOfflineRender(true);std::array<float,512> out{};
  for(unsigned i=0;i<15;++i)check(exhausted->noteOn(i+1,445,1),"Isolated full-zone setup enqueue failed");exhausted->render(out.data(),256);check(!exhausted->takeProcessingError(),"Valid isolated full zone failed");
  check(!exhausted->noteOn(16,445,1) && exhausted->logicalVoices()==15 && !exhausted->isNoteHeld(16),
        "Isolated member exhaustion was not rejected before enqueue");
  for(unsigned block=0;block<4;++block)exhausted->render(out.data(),256);
  check(!exhausted->takeProcessingError() && std::any_of(out.begin(),out.end(),[](float value){return std::abs(value)>.01;}),
        "Exhausting the member pool interrupted existing isolated audio");
  exhausted->noteOff(1);
  check(exhausted->noteOn(16,445,1) && exhausted->logicalVoices()==15,"Isolated member did not become reusable");
 }
 check(!trace.allocations && !trace.deallocations,"Pedal host audio path allocated/reclaimed C++ objects");std::cout<<"PASS raw calibration, member expression freeze, 15-member exhaustion/reuse, dual pedals, late Note Off, queue-pressure release retry (native), panic; successful callback new/delete=0\n";
}catch(const std::exception &e){std::cerr<<e.what()<<'\n';return 1;}}
