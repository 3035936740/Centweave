// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "engine/AudioEngine.h"
#include "plugins/PluginHost.h"
#include "plugins/PreparedProgramInstrument.h"
#include "plugins/RemoteInstrument.h"
#include "core/Paths.h"
#include "project/ProjectIO.h"
#include "instruments/sampler/SampleAsset.h"
#include "../tools/RealtimeAllocationTrace.h"
#include <algorithm>
#include <cmath>
#include <iostream>
#include <memory>
using namespace cw;
static void check(bool ok,const char *message){if(!ok)throw std::runtime_error(message);}
static std::vector<float> render(AudioEngine &e,unsigned frames){std::vector<float> audio(frames*2);unsigned at=0,index=0;constexpr unsigned sizes[]{1,73,256,97};probe::Allocations allocations;
 struct Guard {explicit Guard(probe::Allocations &a){probe::enter(&a);}~Guard(){probe::leave();}};
 while(at<frames){const auto n=std::min(sizes[index++%4],frames-at);{Guard guard(allocations);e.process(audio.data()+at*2,n);}at+=n;}
 check(!allocations.allocations && !allocations.deallocations,"Action CC processing allocated or reclaimed heap storage");check(!e.takePluginProcessingError(),"Action CC audio processing failed");return audio;}
// MIDI source 11 contributes a constant .22 while source 2 receives commands.
// Every checkpoint also verifies that these commands leave source 11 sounding.
static void at(const std::vector<float> &audio,unsigned frame,double expected){expected=(expected+.22)*Note::velocityPlaybackGain;for(unsigned i=frame*2;i<(frame+128)*2;++i)if(std::abs(audio.at(i)-expected)>1e-7){std::cerr<<"sample="<<i<<" actual="<<audio[i]<<" expected="<<expected<<'\n';throw std::runtime_error("Action CC history audio changed");}}
int main(int argc,char **argv){try{
 check(argc==4 || argc==5,"Usage: action-cc plugin output host [isolated]");const auto plugin=std::filesystem::absolute(pathFromUtf8(argv[1]));const auto out=std::filesystem::absolute(pathFromUtf8(argv[2]));const auto worker=argc==5?std::filesystem::absolute(pathFromUtf8(argv[3])):std::filesystem::path{};std::filesystem::create_directories(out);
 // Multiple action controllers at one sample must retain multiplicity and
 // cross-controller order, including calls split across separate API batches.
 {
  auto instrument=worker.empty()?makePlugin(plugin,48000,0,{}):makeRemotePlugin(worker,plugin,48000,0);
  instrument->setOfflineRender(true);
  check(instrument->sendMidiCC({2,7,0}) && instrument->sendMidiCC({11,7,127}),"Ordered CC setup failed");
  check(instrument->noteOnMidiChannel(1,440,1,2) && instrument->noteOnMidiChannel(2,440,1,11),"Ordered CC notes failed");
  std::array<float,512> samples{};
  auto settle=[&](double expected,double background=.22){
   probe::Allocations allocations;
   for(unsigned block=0;block<4;++block){probe::enter(&allocations);instrument->render(samples.data(),256);probe::leave();check(!instrument->takeProcessingError(),"Ordered action CC processing failed");}
   check(!allocations.allocations && !allocations.deallocations,"Ordered action CC allocated on host render path");
   for(unsigned f=128;f<256;++f)if(std::abs(double(samples[2*f])-(expected+background))>1e-7){std::cerr<<"ordered sample="<<samples[2*f]<<" expected="<<expected+background<<'\n';throw std::runtime_error("Same-sample action CC order or multiplicity changed");}
  };
  settle(0);
  check(instrument->supportsMidiParameter(2096) && !instrument->supportsMidiParameter(UINT32_MAX),
        "Mapped action alias or sentinel capability is wrong");
  const std::array<MidiCCMessage,2> ordinaryAlias{{{15,74,0},{15,74,0}}};
  check(instrument->sendMidiCCBatch(ordinaryAlias),"Ordinary alias of action parameter rejected");
  settle(.055);
  const std::array<MidiParameterValue,2> aliasValues{{{2121,0},{2096,0}}};
  check(instrument->sendMidiParameterBatch(aliasValues),"Normalized alias updates rejected");
  settle(.0275);
  check(instrument->sendMidiCC({2,121,0}),"Alias fixture reset rejected");settle(0);
  const std::array<MidiCCMessage,2> incrementTwice{{{2,96,0},{2,96,0}}};
  check(instrument->sendMidiCCBatch(incrementTwice),"Repeated same-sample increments rejected");settle(.055);
  const std::array<MidiCCMessage,4> resetThenActions{{{2,121,0},{2,96,0},{2,96,0},{2,97,0}}};
  check(instrument->sendMidiCCBatch(resetThenActions),"Mixed same-sample action batch rejected");settle(.0275);
  check(instrument->sendMidiCC({2,96,0}) && instrument->sendMidiCC({2,121,0}) && instrument->sendMidiCC({2,96,0}),"Separate ordered CC calls rejected");settle(.0275);
  const std::array<MidiCCMessage,3> interleaved{{{2,96,0},{2,7,32},{2,96,0}}};
  check(instrument->sendMidiCCBatch(interleaved),"Interleaved volume and action batch rejected");settle((32./127+.25)*.11);
  const std::vector<MidiCCMessage> almostFull(maxMidiCCBatch-1,{2,96,0});
  check(instrument->sendMidiCCBatch(almostFull),"Ordered CC queue rejected its declared capacity");
  const std::array<MidiCCMessage,2> overflow{{{2,7,0},{2,97,0}}};
  check(!instrument->sendMidiCCBatch(overflow),"Ordered CC overflow accepted a partial transaction");
  check(instrument->sendMidiCC({2,97,0}),"Rejected ordered CC batch consumed remaining capacity");settle(.0825);
  check(instrument->sendMidiCC({2,121,0}) && instrument->sendMidiCC({2,96,0}),"Ordered queue did not recover after drain");settle(.0275);
  check(instrument->sendMidiCC({2,7,127}) && instrument->sendMidiCC({2,96,0}),"Pre-silence command setup rejected");
  instrument->silence();check(!instrument->logicalVoices(),"Silence retained logical note ownership");
  settle(.025,.2); // Existing controller values remain, pending performance does not.
  check(instrument->sendMidiCC({2,96,0}),"Post-silence command rejected");settle(.05,.2);
  const auto beforeRestore=instrument->saveState();
  check(instrument->sendMidiCC({2,96,0}) && instrument->noteOnMidiChannel(3,440,1,2),"Pre-restore events rejected");
  instrument->loadState(beforeRestore);settle(.05,.2);
  check(instrument->sendMidiCC({2,96,0}),"Post-restore command rejected");settle(.075,.2);
 }
 // Captured VST3 inputs share controller history. A same-frame hard stop
 // must be able to cancel queued notes from its own channel before modes run.
 {
  const auto receiver=[&](unsigned channel,unsigned other){
   auto p=worker.empty()?makePlugin(plugin,48000,0,{}):makeRemotePlugin(worker,plugin,48000,0);
   p->setOfflineRender(true);
   check(p->sendMidiCC({channel,7,127}) && p->sendMidiCC({other,7,0}),"Captured CC source setup failed");
   return p;
  };
  const MidiControlAddress target{81,2},other{82,11};
  std::vector<PreparedProgramInstrument::Receiver> slots;
  slots.push_back({1,target,{},UINT64_MAX,receiver(2,11),0,false,true});
  slots.push_back({2,other,{},UINT64_MAX,receiver(11,2),0,false,true});
  PreparedProgramInstrument prepared(std::move(slots));
  std::int64_t frame=0;
  prepared.setEventProjectFrame(frame);
  check(prepared.startMidiNoteInProgramReceiver(1,1,431,1,{},target) &&
        prepared.startMidiNoteInProgramReceiver(2,2,220,1,{},other),"Captured CC earlier notes failed");
  const auto settle=[&](double expected){
   std::array<float,512> pcm{};
   for(unsigned i=0;i<5;++i){
    prepared.setEventProjectFrame(frame);
    prepared.render(pcm.data(),256);
    frame+=256;
    check(!prepared.takeProcessingError(),"Captured same-frame CC rendering failed");
   }
   for(float sample:pcm)if(std::abs(sample-expected)>2e-7){
    std::cerr<<"Captured CC actual="<<sample<<" expected="<<expected<<std::endl;
    throw std::runtime_error("Captured CC affected the wrong note");
   }
  };
  settle(.33);
  prepared.setEventProjectFrame(frame);
  check(prepared.startMidiNoteInProgramReceiver(1,3,443,1,{},target),"Captured CC queued note failed");
  check(prepared.controlChange(target,120,0),"Captured hard stop rejected a covered same-frame note");
  check(prepared.controlChange(target,124,0) && prepared.controlChange(target,127,0),
        "Captured hard stop left stale ordering restrictions on subsequent commands");
  check(prepared.startMidiNoteInProgramReceiver(1,4,523.251,.5,{},target),"Captured CC replacement note failed");
  check(!prepared.isNoteHeld(1) && !prepared.isNoteHeld(3) && prepared.isNoteHeld(2) && prepared.isNoteHeld(4),
        "Captured same-frame CC changed the wrong logical note");
  settle(.325);
  prepared.stopProcessing();
  std::cout<<"PASS captured VST3 same-frame note, hard stop, two modes and replacement note"<<std::endl;
 }
 // A processor failure after an earlier command has committed cannot be
 // rolled back. Keep the source failed/silent until explicit state recovery.
 {
  auto source=worker.empty()?makePlugin(plugin,48000,0,{}):makeRemotePlugin(worker,plugin,48000,0);
  source->setOfflineRender(true);const auto clean=source->saveState();
  const std::array<MidiCCMessage,3> partial{{{2,96,0},{2,96,64},{2,96,0}}};
  check(source->sendMidiCCBatch(partial),"Valid processor-failure batch rejected during preflight");
  std::array<float,512> samples{};bool failed=false;
  for(unsigned block=0;block<4 && !failed;++block){source->render(samples.data(),256);failed=source->takeProcessingError();}
  check(failed,"Injected native command failure was not reported");
  for(unsigned block=0;block<4;++block){
   samples.fill(1);source->render(samples.data(),256);
   const bool notified=source->takeProcessingError();
   // The isolated proxy reports a consumable notification once; its persistent
   // failed state is checked by silence and rejected API calls below.
   if(worker.empty())check(notified,"Command failure did not remain latched");
   check(std::all_of(samples.begin(),samples.end(),[](float x){return x==0;}),"Partially executed command state became audible after failure");
  }
  check(!source->sendMidiCC({2,96,0}) && !source->noteOnMidiChannel(9,440,1,2),"Failed source accepted a new performance");
  bool refusedSave=false;try{(void)source->saveState();}catch(const std::exception &){refusedSave=true;}
  check(refusedSave,"Partially executed native state was saved as valid");
  if(worker.empty())source->loadState(clean);
  else source=makeRemotePlugin(worker,plugin,48000,0,encodePluginState(clean));
  source->setOfflineRender(true);check(source->sendMidiCC({2,96,0}),"Recovered source rejected a valid command");
  for(unsigned block=0;block<4;++block){source->render(samples.data(),256);check(!source->takeProcessingError(),"Explicit command-state recovery failed");}
  for(unsigned f=128;f<256;++f)check(std::abs(samples[f*2]-.025f)<1e-7,"Recovered source replayed old partial commands");
 }
 Document d;d.masterGain=1;d.bpm=120;auto &c=d.channels[0];c.kind="vst3";c.asset=pathToUtf8(plugin);d.clips[0].length=Beat(2);auto &p=d.patterns[0];p.notes.clear();p.midiControls.clear();
 Note n{newId(),Beat{},Beat(2),Pitch{PitchBinding::AbsoluteHz,440},1,c.id};n.midiChannel=2;p.notes.push_back(n);
 auto other=n;other.id=newId();other.midiChannel=11;p.notes.push_back(other);p.midiControls.push_back({newId(),Beat{},c.id,11,7,127,false});
 auto add=[&](Beat beat,unsigned cc,unsigned value=0){p.midiControls.push_back({newId(),beat,c.id,2,cc,value,false});};add(Beat{},7);add(Beat(1,4),96);add(Beat(1,4),96);add(Beat(3,8),122,0);add(Beat(1,2),96);add(Beat(3,4),97);add(Beat(7,8),122,127);add(Beat(1),121);add(Beat(5,4),96);add(Beat(3,2),123);
 auto engineStorage=std::make_unique<AudioEngine>();auto &engine=*engineStorage;engine.prepare(d,plugin.parent_path(),48000,true,worker);const auto latency=engine.latencyFrames();const auto audio=render(engine,50064);
 at(audio,1000,0);at(audio,7000,.055);at(audio,14000,.0825);at(audio,20000,.055);at(audio,26000,0);at(audio,32000,.0275);at(audio,38000,.025);
 engine.seek(15000);at(render(engine,3000),1500,.0825);engine.seek(8000);at(render(engine,3000),1500,.055);engine.seek(39000);at(render(engine,3000),1500,.025);
 engine.captureStates(d);saveProject(d,out/"actions.cwv");const auto saved=loadProject(out/"actions.cwv");check(saved==d,"Action CC project roundtrip changed document");engine.stopProcessing();
 auto reopenedStorage=std::make_unique<AudioEngine>();auto &reopened=*reopenedStorage;reopened.prepare(saved,plugin.parent_path(),48000,true,worker);const auto restored=render(reopened,50064);check(restored==audio,"Action CC save/reopen audio changed");reopened.stopProcessing();
 auto loop=saved;loop.loopRange=true;loop.loopStart=Beat(1,2);loop.loopEnd=Beat(3,2);auto loopingStorage=std::make_unique<AudioEngine>();auto &looping=*loopingStorage;looping.prepare(loop,plugin.parent_path(),48000,true,worker);looping.setLoop(true);looping.seek(12000);const auto repeated=render(looping,72000);
 for(unsigned base:{0u,24000u,48000u}){at(repeated,base+1500,.0825);at(repeated,base+8000,.055);at(repeated,base+14000,0);at(repeated,base+20000,.0275);}looping.stopProcessing();
 auto crop=saved;crop.clips[0].sourceOffset=Beat(1,2);crop.clips[0].length=Beat(1);auto croppedStorage=std::make_unique<AudioEngine>();auto &cropped=*croppedStorage;cropped.prepare(crop,plugin.parent_path(),48000,true,worker);const auto trimmed=render(cropped,24000);
 at(trimmed,1500,.0825);at(trimmed,8000,.055);at(trimmed,14000,0);at(trimmed,20000,.0275);cropped.stopProcessing();
 const auto wav=out/"actions.wav";std::error_code error;std::filesystem::remove(wav,error);exportWav(saved,plugin.parent_path(),wav,48000,nullptr,0,WavEncoding::Float32,false,-100,.5,nullptr,worker);const auto sample=SampleAsset::load(wav);check(sample.frames()==48000,"Action CC WAV length changed");double delta=0;for(std::size_t i=0;i<sample.stereo.size();++i)delta=std::max(delta,std::abs(double(sample.stereo[i])-audio.at(i+latency*2)));check(delta<1e-6,"Action CC WAV differs from playback");
 auto soundOff=saved;const auto channelId=soundOff.channels[0].id;auto &soundPattern=soundOff.patterns[0];soundPattern.midiControls.clear();
 soundPattern.midiControls.push_back({newId(),Beat{},channelId,11,7,127,false});soundPattern.midiControls.push_back({newId(),Beat{},channelId,2,7,127,false});
 for(const auto beat:{Beat(1,2),Beat(3,2)})soundPattern.midiControls.push_back({newId(),beat,channelId,2,120,0,false});
 auto retrigger=n;retrigger.id=newId();retrigger.start=Beat(1);retrigger.duration=Beat(1);soundPattern.notes.push_back(retrigger);retrigger.id=newId();retrigger.start=Beat(7,4);retrigger.duration=Beat(1,4);soundPattern.notes.push_back(retrigger);
 auto killedStorage=std::make_unique<AudioEngine>();auto &killed=*killedStorage;killed.prepare(soundOff,plugin.parent_path(),48000,true,worker);const auto killLatency=killed.latencyFrames();const auto killAudio=render(killed,50064);
 at(killAudio,1000,.11);at(killAudio,14000,0);at(killAudio,26000,.11);at(killAudio,38000,0);at(killAudio,44000,.11);
 killed.seek(14000);at(render(killed,3000),1500,0);killed.seek(26000);at(render(killed,3000),1500,.11);killed.seek(38000);at(render(killed,3000),1500,0);killed.seek(8000);at(render(killed,3000),1500,.11);
 killed.captureStates(soundOff);saveProject(soundOff,out/"sound-off.cwv");const auto kept=loadProject(out/"sound-off.cwv");check(kept==soundOff,"Sound-off project roundtrip changed data");killed.stopProcessing();
 auto killRestoredStorage=std::make_unique<AudioEngine>();auto &killRestored=*killRestoredStorage;killRestored.prepare(kept,plugin.parent_path(),48000,true,worker);check(render(killRestored,50064)==killAudio,"Sound-off reopened audio changed");killRestored.stopProcessing();
 auto killLoop=kept;killLoop.loopRange=true;killLoop.loopStart=Beat(1,2);killLoop.loopEnd=Beat(3,2);auto killLoopingStorage=std::make_unique<AudioEngine>();auto &killLooping=*killLoopingStorage;killLooping.prepare(killLoop,plugin.parent_path(),48000,true,worker);killLooping.setLoop(true);killLooping.seek(12000);const auto cycles=render(killLooping,72000);for(unsigned base:{0u,24000u,48000u}){at(cycles,base+1500,0);at(cycles,base+14000,.11);}killLooping.stopProcessing();
 auto killCrop=kept;killCrop.clips[0].sourceOffset=Beat(1,2);killCrop.clips[0].length=Beat(1);auto killCroppedStorage=std::make_unique<AudioEngine>();auto &killCropped=*killCroppedStorage;killCropped.prepare(killCrop,plugin.parent_path(),48000,true,worker);const auto killTrimmed=render(killCropped,24000);at(killTrimmed,1500,0);at(killTrimmed,14000,.11);killCropped.stopProcessing();
 const auto killWav=out/"sound-off.wav";std::filesystem::remove(killWav,error);exportWav(kept,plugin.parent_path(),killWav,48000,nullptr,0,WavEncoding::Float32,false,-100,.5,nullptr,worker);const auto killSample=SampleAsset::load(killWav);check(killSample.frames()==48000,"Sound-off WAV duration changed");for(std::size_t i=0;i<killSample.stereo.size();++i)check(std::abs(double(killSample.stereo[i])-killAudio.at(i+killLatency*2))<1e-6,"Sound-off WAV differs from playback");
 auto modes=kept;auto &mp=modes.patterns[0];mp.midiControls.clear();std::erase_if(mp.notes,[](const auto &note){return note.midiChannel==2;});
 mp.midiControls.push_back({newId(),Beat{},channelId,2,7,127,false});mp.midiControls.push_back({newId(),Beat{},channelId,11,7,127,false});
 for(unsigned i=0;i<4;++i){Note note{newId(),Beat(i,2),Beat(2),Pitch{PitchBinding::AbsoluteHz,431},1,channelId};note.midiChannel=2;mp.notes.push_back(note);mp.midiControls.push_back({newId(),Beat(2*i+1,4),channelId,2,124+i,i==2?4u:0u,false});}
 auto modeEngine=std::make_unique<AudioEngine>();modeEngine->prepare(modes,plugin.parent_path(),48000,true,worker);const auto modeLatency=modeEngine->latencyFrames();const auto modeAudio=render(*modeEngine,50064);
 for(unsigned base:{0u,12000u,24000u,36000u}){at(modeAudio,base+1500,.11);at(modeAudio,base+8000,.1);}
 modeEngine->seek(25000);at(render(*modeEngine,3000),1500,.11);modeEngine->seek(8000);at(render(*modeEngine,3000),1500,.1);
 modeEngine->captureStates(modes);saveProject(modes,out/"channel-modes.cwv");const auto restoredModes=loadProject(out/"channel-modes.cwv");check(restoredModes==modes,"Channel modes lost in project roundtrip");modeEngine->stopProcessing();
 auto modeReopened=std::make_unique<AudioEngine>();modeReopened->prepare(restoredModes,plugin.parent_path(),48000,true,worker);check(render(*modeReopened,50064)==modeAudio,"Channel-mode reopen changed audio");modeReopened->stopProcessing();
 auto modeCrop=restoredModes;modeCrop.clips[0].sourceOffset=Beat(1,2);modeCrop.clips[0].length=Beat(1);auto modeCropped=std::make_unique<AudioEngine>();modeCropped->prepare(modeCrop,plugin.parent_path(),48000,true,worker);const auto modeTrimmed=render(*modeCropped,24000);at(modeTrimmed,1500,.11);at(modeTrimmed,8000,.1);at(modeTrimmed,14000,.11);at(modeTrimmed,20000,.1);modeCropped->stopProcessing();
 auto modeLoop=restoredModes;modeLoop.loopRange=true;modeLoop.loopStart=Beat(1,2);modeLoop.loopEnd=Beat(3,2);auto modeLooping=std::make_unique<AudioEngine>();modeLooping->prepare(modeLoop,plugin.parent_path(),48000,true,worker);modeLooping->setLoop(true);modeLooping->seek(12000);const auto modeCycles=render(*modeLooping,72000);for(unsigned base:{0u,24000u,48000u}){at(modeCycles,base+1500,.11);at(modeCycles,base+8000,.1);at(modeCycles,base+14000,.11);at(modeCycles,base+20000,.1);}modeLooping->stopProcessing();
 const auto modeWav=out/"channel-modes.wav";std::filesystem::remove(modeWav,error);exportWav(restoredModes,plugin.parent_path(),modeWav,48000,nullptr,0,WavEncoding::Float32,false,-100,.5,nullptr,worker);const auto modeSample=SampleAsset::load(modeWav);check(modeSample.frames()==48000,"Mode WAV duration changed");for(std::size_t i=0;i<modeSample.stereo.size();++i)check(std::abs(double(modeSample.stereo[i])-modeAudio.at(i+modeLatency*2))<1e-6,"Mode WAV differs from playback");
 std::cout<<"PASS action VST3 CC including CC124-127: release/retrigger, independent source 11, variable blocks with new/delete=0, bidirectional seek, crop, loop, capture/reopen and WAV\n";return 0;
}catch(const std::exception &e){std::cerr<<e.what()<<'\n';return 1;}}
