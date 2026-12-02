// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "engine/AudioEngine.h"
#include "plugins/PluginHost.h"
#include "plugins/RemoteInstrument.h"
#include "core/Paths.h"
#include "project/ProjectIO.h"
#include "instruments/sampler/SampleAsset.h"
#include "../tools/RealtimeAllocationTrace.h"
#include <array>
#include <cmath>
#include <iostream>
#include <numbers>
using namespace cw;
static void check(bool value,const char *message){if(!value)throw std::runtime_error(message);}
int main(int argc,char **argv){try{
 check(argc==4 || argc==5,"host MPE-only plugin output [isolated] required");const auto host=std::filesystem::absolute(pathFromUtf8(argv[1])),plugin=std::filesystem::absolute(pathFromUtf8(argv[2])),root=std::filesystem::absolute(pathFromUtf8(argv[3]));const bool isolated=argc==5;std::filesystem::create_directories(root);
 {
  auto sdk=isolated?makeRemotePlugin(host,plugin,48000,0,{}):makePlugin(plugin,48000,0,{});sdk->setOfflineRender(true);
  check(sdk->midiNoteChannelMask()==0 && sdk->supportsLivePitch() && sdk->noteOn(1,431,1) && sdk->noteOn(2,445,1),"MPE calibration setup failed");
  auto rms=[&]{std::array<float,512> samples{};double energy=0;for(unsigned i=0;i<12;++i){sdk->render(samples.data(),256);check(!sdk->takeProcessingError(),"MPE calibration processing failed");if(i>=10)for(float value:samples)energy+=double(value)*value;}return std::sqrt(energy/1024);};
  check(rms()>1e-5 && sdk->sendMidiCC({0,7,0}) && rms()<1e-10,"Calibration plugin failed physical master-channel volume");sdk->silence();sdk->stopProcessing();
 }
 {
  auto sdk=isolated?makeRemotePlugin(host,plugin,48000,0,{}):makePlugin(plugin,48000,0,{});sdk->setOfflineRender(true);check(!sdk->configureProjectMidiSource(16) && sdk->configureProjectMidiSource(2),"Private MPE source binding validation failed");
  auto settle=[&]{
   std::array<float,512> samples{};
   for(unsigned i=0;i<12;++i){
    sdk->render(samples.data(),256);
    check(!sdk->takeProcessingError(),"Private MPE processing failed");
   }
   double energy=0;
   for(float value:samples)energy+=double(value)*value;
   return energy;
  };
  const std::array<MidiCCMessage,3> select{{{2,99,1},{2,98,2},{2,6,64}}};check(sdk->sendMidiCCBatch(select) && sdk->noteOn(10,431,1),"Private NRPN setup failed");settle();
  check(!sdk->configureProjectMidiSource(11),"Active source rebinding was accepted");
  check(sdk->sendMidiCC({11,7,0}),"Foreign private source was not safely consumed");
  check(settle()>1e-4,"Foreign MPE source muted this private receiver");
  check(sdk->sendMidiCC({2,38,127}),"Private NRPN fine value rejected");settle();const auto parameters=sdk->parameters();check(!parameters.empty() && std::abs(parameters[0].value-8319./16383)<1e-12,"MPE zone initialization clobbered a project NRPN selector");
  std::array<MidiCCMessage,maxMidiCCBatch> foreignCc;
  foreignCc.fill({11,7,0});
  check(sdk->sendMidiCCBatch(foreignCc) && sdk->noteOn(12,445,1) && sdk->setPressure(12,.5),
        "Foreign CCs exhausted this source's note and expression queue");
  check(settle()>1e-4 && sdk->isNoteHeld(10) && sdk->isNoteHeld(12),
        "Foreign CCs disturbed the private receiver");
  sdk->noteOff(12);settle();
  std::array<MidiProgramMessage,maxMidiCCBatch> foreignPrograms;
  foreignPrograms.fill({11,1});
  check(sdk->sendMidiProgramBatch(foreignPrograms) && sdk->sendMidiCC({2,7,0}),
        "Foreign Program Changes exhausted this source's controller queue");
  check(settle()<1e-12 && sdk->isNoteHeld(10),"The bound source's mute was lost after foreign Program Changes");
  foreignCc.back()={2,7,127};
  check(sdk->sendMidiCCBatch(foreignCc) && sdk->noteOn(13,445,1) && sdk->setBrightness(13,.75),
        "A mixed batch left no queue space after its bound controller");
  check(settle()>1e-4 && sdk->isNoteHeld(10) && sdk->isNoteHeld(13),
        "The bound controller at the end of a mixed batch was lost");
  check(sdk->sendMidiCC({2,120,0}),"Private MPE sound-off rejected");check(sdk->logicalVoices()==0 && !sdk->isNoteHeld(10),"Private MPE kill retained proxy note ownership");settle();sdk->noteOff(10);check(sdk->noteOn(11,445,1),"Private MPE retrigger failed");settle();sdk->silence();sdk->stopProcessing();
 }
 Document d;d.masterGain=1;d.bpm=120;auto &channel=d.channels[0];channel.kind="clap";channel.asset=pathToUtf8(plugin);channel.gain=1;{auto seed=makePlugin(plugin,48000,0,{});channel.pluginState=capturePluginState(*seed);}const auto channelId=channel.id;auto &pattern=d.patterns[0];pattern.notes.clear();pattern.midiControls.clear();d.clips[0].length=Beat(2);
 for(double hz:{431.,445.}){Note note{newId(),Beat{},Beat(2),Pitch{PitchBinding::AbsoluteHz,hz},1,channelId};note.midiChannel=2;pattern.notes.push_back(note);}
 for(unsigned i=0;i<3;++i)pattern.midiControls.push_back({newId(),Beat(i,2),channelId,2,7,i==1?0u:127u,false});
 {Note other{newId(),Beat{},Beat(2),Pitch{PitchBinding::AbsoluteHz,567},1,channelId};other.midiChannel=11;pattern.notes.push_back(other);pattern.midiControls.push_back({newId(),Beat{},channelId,11,7,127,false});}
 std::stable_sort(pattern.midiControls.begin(),pattern.midiControls.end(),[](const auto &a,const auto &b){return a.at.value()<b.at.value();});
 auto render=[](AudioEngine &engine,unsigned frames){std::vector<float> audio(frames*2);probe::Allocations trace;for(unsigned at=0;at<frames;){const auto count=std::min(127u,frames-at);probe::enter(&trace);engine.process(audio.data()+at*2,count);probe::leave();at+=count;}check(!engine.takePluginProcessingError(),"MPE source project processing failed");check(!trace.allocations && !trace.deallocations,"MPE source processing allocated or reclaimed host C++ storage");return audio;};
 auto equal=[](std::span<const float> a,std::span<const float> b){check(a.size()==b.size(),"MPE comparison length mismatch");for(std::size_t i=0;i<a.size();++i)if(std::abs(a[i]-b[i])>1e-6){std::cerr<<"MPE_PCM sample="<<i<<" actual="<<a[i]<<" expected="<<b[i]<<'\n';throw std::runtime_error("MPE source audio history changed");}};
 auto engine=std::make_unique<AudioEngine>();engine->prepare(d,plugin.parent_path(),48000,true,isolated?host:std::filesystem::path{});
 const auto latency=engine->latencyFrames();const auto audio=render(*engine,50064);
 auto rms=[&](unsigned start){double energy=0;for(unsigned i=start;i<start+2048;++i)energy+=double(audio[i*2])*audio[i*2];return std::sqrt(energy/2048);};
 const auto before=rms(6000),muted=rms(18000),after=rms(30000);std::cout<<"MPE_SOURCE isolated="<<isolated<<" before="<<before<<" muted="<<muted<<" after="<<after<<'\n';
 auto reference=d;std::erase_if(reference.patterns[0].notes,[](const auto &n){return n.midiChannel==2;});std::erase_if(reference.patterns[0].midiControls,[](const auto &c){return c.midiChannel==2;});
 auto solo=std::make_unique<AudioEngine>();solo->prepare(reference,plugin.parent_path(),48000,true,isolated?host:std::filesystem::path{});const auto independent=render(*solo,50064);solo->stopProcessing();
 equal(std::span(audio).subspan(18000*2,4096),std::span(independent).subspan(18000*2,4096));
 double firstDelta=0,lastDelta=0;for(unsigned i=0;i<4096;++i){firstDelta=std::max(firstDelta,std::abs(double(audio[12000+i])-independent[12000+i]));lastDelta=std::max(lastDelta,std::abs(double(audio[60000+i])-independent[60000+i]));}check(before>1e-5 && after>1e-5 && firstDelta>1e-5 && lastDelta>1e-5,"MPE source mute/unmute lost source 2 or independent source 11");
 // Seek reconstructs held MIDI notes, not opaque oscillator phase. Fit each
 // frequency independently; retain strict PCM checks for reopen and WAV.
 auto amplitudes=[](std::span<const float> samples,unsigned start){
  double m[6][7]{};constexpr unsigned count=4096;double hz[3]={431,445,567};
  // MIDI MPE uses 14-bit bend with the host's advertised +/-48 semitones.
  for(auto &f:hz){const auto midi=69+12*std::log2(f/440);const auto key=std::lround(midi);const auto bend=std::lround((midi-key)*8192/48);f=440*std::exp2((key-69+bend*48./8192)/12);}
  for(unsigned i=0;i<count;++i){double v[6];for(unsigned k=0;k<3;++k){const double p=2*std::numbers::pi*hz[k]*i/48000;v[k*2]=std::sin(p);v[k*2+1]=std::cos(p);}for(unsigned a=0;a<6;++a){for(unsigned b=0;b<6;++b)m[a][b]+=v[a]*v[b];m[a][6]+=v[a]*samples[(start+i)*2];}}
  for(unsigned k=0;k<6;++k){unsigned pivot=k;for(unsigned j=k+1;j<6;++j)if(std::abs(m[j][k])>std::abs(m[pivot][k]))pivot=j;for(unsigned j=0;j<7;++j)std::swap(m[k][j],m[pivot][j]);const auto divisor=m[k][k];check(std::abs(divisor)>1e-8,"Singular spectral oracle");for(unsigned j=k;j<7;++j)m[k][j]/=divisor;for(unsigned a=0;a<6;++a)if(a!=k){const auto scale=m[a][k];for(unsigned j=k;j<7;++j)m[a][j]-=scale*m[k][j];}}
  std::array<double,3> result{};for(unsigned k=0;k<3;++k)result[k]=std::hypot(m[k*2][6],m[k*2+1][6]);return result;
 };
 const auto aMuted=amplitudes(audio,18000),aAfter=amplitudes(audio,30000);check(aMuted[0]<1e-6 && aMuted[1]<1e-6 && aMuted[2]>.01 && aAfter[0]>.01 && aAfter[1]>.01,"MPE spectral source isolation failed");
 auto levels=[&](std::span<const float> samples,unsigned start,const auto &expected){const auto actual=amplitudes(samples,start);for(unsigned k=0;k<3;++k){if(std::abs(actual[k]-expected[k])>1e-6)std::cerr<<"MPE_LEVEL sourceTone="<<k<<" start="<<start<<" actual="<<actual[k]<<" expected="<<expected[k]<<'\n';check(std::abs(actual[k]-expected[k])<=1e-6,"MPE restored frequency amplitude differs");}};
 engine->seek(15000);levels(render(*engine,8192),1000,aMuted);engine->seek(30000);levels(render(*engine,8192),1000,aAfter);
 const auto original=d;engine->captureStates(d);check(d==original,"MPE performance became the editable preset");engine->stopProcessing();const auto project=root/"mpe-sources.cwv";saveProject(d,project);const auto saved=loadProject(project);check(saved==d,"MPE source project roundtrip changed data");
 auto reopened=std::make_unique<AudioEngine>();reopened->prepare(saved,plugin.parent_path(),48000,true,isolated?host:std::filesystem::path{});equal(render(*reopened,50064),audio);reopened->stopProcessing();
 auto cropped=saved;cropped.clips[0].sourceOffset=Beat(3,4);cropped.clips[0].length=Beat(1);auto cut=std::make_unique<AudioEngine>();cut->prepare(cropped,plugin.parent_path(),48000,true,isolated?host:std::filesystem::path{});const auto trimmed=render(*cut,24000);levels(trimmed,1000,aMuted);levels(trimmed,10000,aAfter);cut->stopProcessing();
 auto loop=saved;loop.loopRange=true;loop.loopStart=Beat(1,2);loop.loopEnd=Beat(3,2);auto looping=std::make_unique<AudioEngine>();looping->prepare(loop,plugin.parent_path(),48000,true,isolated?host:std::filesystem::path{});looping->setLoop(true);looping->seek(12000);const auto cycles=render(*looping,72000);for(unsigned base:{0u,24000u,48000u}){levels(cycles,base+1000,aMuted);levels(cycles,base+14000,aAfter);}looping->stopProcessing();
 const auto wav=root/(newId()+".wav");exportWav(saved,plugin.parent_path(),wav,48000,nullptr,0,WavEncoding::Float32,false,-100,.5,nullptr,isolated?host:std::filesystem::path{});const auto sample=SampleAsset::load(wav);check(sample.frames()==48000,"MPE WAV duration changed");equal(sample.stereo,std::span(audio).subspan(latency*2,96000));
 std::cout<<"PASS MPE-only source 2 CC7, independent source 11, NRPN, kill/retrigger, seek/crop/loop/reopen/WAV and host new/delete=0\n";
}catch(const std::exception &e){std::cerr<<e.what()<<'\n';return 1;}}
