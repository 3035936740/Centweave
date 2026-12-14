// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "plugins/LivePluginProgramInput.h"
#include "plugins/PluginInputContinuation.h"
#include "plugins/PluginHost.h"
#include "plugins/RemoteInstrument.h"
#include "core/Paths.h"
#include "engine/AudioEngine.h"
#include "project/ProjectIO.h"
#include "instruments/sampler/SampleAsset.h"
#include "../tools/RealtimeAllocationTrace.h"
#include <bit>
#include <cmath>
#include <chrono>
#include <iostream>
#include <numbers>
#include <thread>
using namespace cw;
static void check(bool v,const char *message){if(!v)throw std::runtime_error(message);}
static std::array<double,3> levels(std::span<const float> audio,bool mpe,bool thirdUsesMpe=false){
 double hz[3]={431,445,567},m[6][7]{};constexpr unsigned count=4096;
 for(unsigned k=0;k<(mpe?(thirdUsesMpe?3u:2u):0u);++k){auto &f=hz[k];const auto midi=69+12*std::log2(f/440);const auto key=std::lround(midi);const auto bend=std::lround(8192+(midi-key)*8192/48)-8192;f=440*std::exp2((key-69+bend*48./8192)/12);}
 for(unsigned i=0;i<count;++i){double v[6];for(unsigned k=0;k<3;++k){auto p=2*std::numbers::pi*hz[k]*i/48000;v[k*2]=std::sin(p);v[k*2+1]=std::cos(p);}for(unsigned a=0;a<6;++a){for(unsigned b=0;b<6;++b)m[a][b]+=v[a]*v[b];m[a][6]+=v[a]*audio[(audio.size()/2-count+i)*2];}}
 for(unsigned k=0;k<6;++k){unsigned pivot=k;for(unsigned j=k+1;j<6;++j)if(std::abs(m[j][k])>std::abs(m[pivot][k]))pivot=j;for(unsigned j=0;j<7;++j)std::swap(m[k][j],m[pivot][j]);auto d=m[k][k];check(std::abs(d)>1e-8,"Singular live spectrum");for(unsigned j=k;j<7;++j)m[k][j]/=d;for(unsigned a=0;a<6;++a)if(a!=k){auto scale=m[a][k];for(unsigned j=k;j<7;++j)m[a][j]-=scale*m[k][j];}}
 return {std::hypot(m[0][6],m[1][6]),std::hypot(m[2][6],m[3][6]),std::hypot(m[4][6],m[5][6])};
}
int main(int argc,char **argv){try{
 check(argc==4 || argc==5,"host dynamic MPE fixture output [isolated] required");const auto plugin=std::filesystem::absolute(pathFromUtf8(argv[2]));const auto worker=argc==5?std::filesystem::absolute(pathFromUtf8(argv[1])):std::filesystem::path{};
 auto make=[&](const std::string &state=std::string{}){auto p=worker.empty()?makePlugin(plugin,48000,0,state):makeRemotePlugin(worker,plugin,48000,0,state);p->setOfflineRender(true);return p;};
 auto tick=[](IInstrument &p){std::array<float,2> out{};std::exception_ptr failure;std::thread audio([&]{try{p.render(out.data(),1);p.stopProcessing();}catch(...){failure=std::current_exception();}});audio.join();if(failure)std::rethrow_exception(failure);return out;};
 auto renderTones=[](IInstrument &p,bool mpe){
  std::vector<float> audio(8192*2);
  std::exception_ptr failure;
  std::thread audioThread([&]{
   try{
    for(unsigned frame=0;frame<8192;frame+=256)p.render(audio.data()+frame*2,256);
    p.stopProcessing();
   }catch(...){failure=std::current_exception();}
  });
  audioThread.join();
  if(failure)std::rethrow_exception(failure);
  check(!p.takeProcessingError(),"Stopped metadata audio processing failed");
  return levels(audio,mpe);
 };
 {auto p=make();const MidiProgramMessage change{2,1};check(p->sendMidiProgramBatch({&change,1}),"Unbound transition setup failed");tick(*p);check(!p->refreshStoppedMetadata(),"Unbound active mapping was silently renegotiated");}
 {auto p=make();check(p->configureProjectMidiSource(2,true) && p->sendMidiCC({2,7,127}),"Private transition setup failed");check(!p->refreshStoppedMetadata(),"Pending events were discarded by refresh");tick(*p);const MidiProgramMessage change{2,1};check(p->sendMidiProgramBatch({&change,1}),"Private switch rejected");tick(*p);check(p->refreshStoppedMetadata() && p->midiNoteChannelMask()==0,"Private MPE metadata not published");check(p->noteOn(1,431,1) && p->noteOn(2,445,1),"Private transition held notes rejected");tick(*p);const MidiProgramMessage back{2,0};check(p->sendMidiProgramBatch({&back,1}),"Held reverse setup failed");tick(*p);check(!p->refreshStoppedMetadata() && p->midiNoteChannelMask()==0,"Held receiver was deactivated during refresh");}
 {auto p=make();check(p->configureProjectMidiSource(2,true),"Quiescent reverse setup failed");for(unsigned program:{1u,0u}){const MidiProgramMessage change{2,program};check(p->sendMidiProgramBatch({&change,1}),"Quiescent reverse program rejected");tick(*p);check(p->refreshStoppedMetadata() && p->midiNoteChannelMask()==(program==1?0u:65535u),"Quiescent reverse metadata failed");}}
 {
  auto p=make();
  check(p->configureProjectMidiSource(2,true),"MPE port replacement setup failed");
  for(unsigned program:{1u,3u}){
   const MidiProgramMessage change{2,program};
   check(p->sendMidiProgramBatch({&change,1}),"MPE port replacement program rejected");
   tick(*p);
   check(p->refreshStoppedMetadata() && p->midiNoteChannelMask()==0 && p->supportsLivePitch(),
         "Stopped receiver did not accept the same-index MIDI-MPE port replacement");
  }
  check(p->noteOn(1,431,1) && p->noteOn(2,445,1),"Replaced MPE port rejected same-key microtones");
  tick(*p);
  check(!p->takeProcessingError(),"Replaced MPE port failed to process notes");
 }
 {
  // The fixture serializes its gain as a double. This preset declares CLAP and MIDI-MPE on the same port.
  const auto native=std::bit_cast<std::array<std::uint8_t,sizeof(double)>>(.8125);
  auto p=make(encodePluginState(std::vector<std::uint8_t>(native.begin(),native.end())));
  check(p->configureProjectMidiSource(2,true) && p->midiNoteChannelMask()==65535 &&
        p->midiCCCapabilities().supports(2,7) && p->midiProgramCapabilities().supports(2,4) &&
        p->midiSysExTransportSupported(),"Native and MIDI-MPE capabilities missing before rescan");
  const auto latency=p->latencyFrames();
  const MidiProgramMessage change{2,4};
  check(p->sendMidiProgramBatch({&change,1}),"Capability change program rejected");
  tick(*p);
  check(p->refreshStoppedMetadata() && p->latencyFrames()==latency && !p->takeRestartRequest(),
        "Stopped refresh rejected a same-port MIDI-MPE capability change");
  const auto checkNativeOnly=[&](IInstrument &receiver){
   const std::array<std::uint8_t,4> bytes{0xf0,0x7d,1,0xf7};
   const MidiSysExView sysex{bytes};
   check(receiver.midiNoteChannelMask()==65535 && receiver.supportsLivePitch() &&
         !receiver.supportsMpeMasterPitch() && !receiver.midiCCCapabilities().supports(2,7) &&
         !receiver.midiProgramCapabilities().supports(2,4) && !receiver.midiSysExTransportSupported(),
         "Native port retained retired MIDI-MPE capabilities");
   check(!receiver.sendMidiCC({2,7,127}) && !receiver.sendMidiProgramBatch({&change,1}) &&
         !receiver.sendMidiSysExBatch({&sysex,1}),"Retired raw MIDI traffic was accepted");
  };
  checkNativeOnly(*p);
  auto reopened=make(capturePluginState(*p));
  checkNativeOnly(*reopened);
  check(p->noteOn(1,431,1) && p->noteOn(2,445,1),"Native port rejected same-key microtones after rescan");
  const auto measured=renderTones(*p,false);
  check(std::abs(measured[0]-.125)<1e-6 && std::abs(measured[1]-.125)<1e-6,
        "Native port lost same-key microtones after rescan");
 }
 {
  // Program 5 swaps the ID of the separate MIDI-MPE port while native input stays selected.
  const auto split=std::bit_cast<std::array<std::uint8_t,sizeof(double)>>(.875);
  auto p=make(encodePluginState(std::vector<std::uint8_t>(split.begin(),split.end())));
  check(p->configureProjectMidiSource(2,true) && p->midiNoteChannelMask()==65535,
        "Separate MIDI-MPE port setup failed");
  const auto latency=p->latencyFrames();
  const MidiProgramMessage replacePort{2,5};
  check(p->sendMidiProgramBatch({&replacePort,1}),"Separate MIDI-MPE port program rejected");
  tick(*p);
  check(p->refreshStoppedMetadata() && p->latencyFrames()==latency && p->midiNoteChannelMask()==65535 &&
        !p->takeRestartRequest(),"Stopped refresh rejected the separate MIDI-MPE port replacement");
  constexpr double amplitude=.2*.9375;
  check(p->noteOn(1,431,1) && p->noteOn(2,445,1),"Native input rejected notes after the separate port replacement");
  const auto native=renderTones(*p,false);
  check(std::abs(native[0]-amplitude)<1e-6 && std::abs(native[1]-amplitude)<1e-6,
        "Separate port replacement changed native note routing");
  p->noteOff(1);p->noteOff(2);tick(*p);
  check(p->configureMpeOutput({false,15,48,true}) && p->supportsMpeMasterPitch() && p->midiNoteChannelMask()==0,
        "Replaced MIDI-MPE port could not be selected");
  auto checkMpeTones=[&](IInstrument &receiver,double expected){
   check(receiver.noteOn(3,431,1) && receiver.noteOn(4,445,1) &&
         receiver.setPressure(3,32./127) && receiver.setBrightness(4,95./127),
         "Separate MIDI-MPE port rejected same-key microtones or member expression");
   const auto mpe=renderTones(receiver,true);
   check(std::abs(mpe[0]-expected*(1+32./127))<1e-6 && std::abs(mpe[1]-expected*(1+31./127))<1e-6,
         "Separate MIDI-MPE port lost member pitch, pressure or brightness");
   receiver.noteOff(3);receiver.noteOff(4);tick(receiver);
  };
  checkMpeTones(*p,amplitude);

  const MidiProgramMessage reorderPorts{2,6};
  check(p->sendMidiProgramBatch({&reorderPorts,1}),"MIDI-MPE input reorder program rejected");
  tick(*p);
  check(p->refreshStoppedMetadata() && p->latencyFrames()==latency &&
        p->supportsMpeMasterPitch() && !p->takeRestartRequest(),"Stopped refresh rejected the MIDI-MPE port reorder");
  // The fixture now requires MIDI events on absolute input 2, the new index of ID 101.
  constexpr double reorderedAmplitude=.2*.96875;
  checkMpeTones(*p,reorderedAmplitude);

  // A fresh instance starts with the first eligible MPE input, now ID 102 on input 1.
  auto reopened=make(capturePluginState(*p));
  check(reopened->supportsMpeMasterPitch(),"Fresh receiver lost the explicit MIDI-MPE mode");
  checkMpeTones(*reopened,reorderedAmplitude);
  check(p->configureMpeOutput({}) && p->midiNoteChannelMask()==65535 &&
        p->noteOn(5,431,1) && p->noteOn(6,445,1),"MIDI-MPE reorder changed the native input selection");
  const auto restoredNative=renderTones(*p,false);
  check(std::abs(restoredNative[0]-reorderedAmplitude)<1e-6 && std::abs(restoredNative[1]-reorderedAmplitude)<1e-6,
        "Native input no longer sounds after MIDI-MPE reordering");
 }
 {auto p=make();check(p->configureProjectMidiSource(2,true),"Layout guard setup failed");const MidiProgramMessage change{2,2};check(p->sendMidiProgramBatch({&change,1}),"Layout change setup failed");tick(*p);check(!p->refreshStoppedMetadata(),"Audio bus change bypassed the graph guard");const auto silent=tick(*p);check(silent[0]==0 && silent[1]==0 && (p->takeProcessingError() || p->takeRestartRequest()),"Rejected layout did not stay silent with restart/failure feedback");}
 {
  auto seed=make();
  check(seed->configureProjectMidiSource(2,true),"Capacity seed failed");
  const MidiProgramMessage change{2,1};
  check(seed->sendMidiProgramBatch({&change,1}),"Capacity seed program rejected");
  tick(*seed);
  check(seed->refreshStoppedMetadata(),"Capacity seed refresh failed");
  const auto state=capturePluginState(*seed);
  for(const bool upper:{false,true}){
   auto p=make(state);
   const MpeOutputConfig config{upper,15,48,true};
   check(p->configureMpeOutput(config) && p->midiNoteChannelMask()==0 && p->supportsMpeMasterPitch(),
         "Raw MPE capacity seed state failed");
   const std::array<MidiCCMessage,2> selector{{{config.manager(),99,1},{config.manager(),98,2}}};
   const MidiCCMessage muteMember{unsigned(config.member(0)),7,0};
   constexpr unsigned rawSlots=1024;
   std::vector<MidiCCMessage> messages(rawSlots+1,{config.manager(),1,0});
   messages[0]=muteMember;
   messages[1]=selector[0];
   messages[2]=selector[1];
   const auto full=std::span<const MidiCCMessage>(messages).subspan(1);
   const auto fillAndVerify=[&](const char *capacityFailure){
    check(!p->sendMidiCCBatch(messages) && !p->takeProcessingError(),
          "Oversized raw MPE batch was not rejected atomically");
    check(p->sendMidiCCBatch(full),capacityFailure);
    check(!p->sendMidiCC(muteMember) && !p->noteOn(1,431,1) &&
          !p->logicalVoices() && !p->isNoteHeld(1) && !p->takeProcessingError(),
          "A full raw MPE block accepted another command or changed voice ownership");
    tick(*p);
    check(!p->takeProcessingError() && !p->takeRestartRequest() && p->noteOn(2,445,1),
          "Raw MPE capacity rejection corrupted the next block");
    const auto audible=renderTones(*p,true);
    check(audible[0]<1e-6 && std::abs(audible[1]-.05)<1e-6,
          "A rejected note or mute leaked into the recovered raw MPE audio");
    p->noteOff(2);
    tick(*p);
   };
   fillAndVerify("The first raw MPE block did not accept all 1024 CCs");
   fillAndVerify("A warm raw MPE block did not accept all 1024 CCs");
   check(p->setMpeMasterExpression(.5,false) && p->setMpeMasterExpression(.5,true) &&
         p->sendMidiCCBatch(selector),"Could not seed the maximum cold MPE setup");
   tick(*p);
   // Silence drops the configured zone but retains both manager expressions
   // and the two NRPN selector bytes. Send it separately from the 1024 CCs.
   p->silence();
   tick(*p);
   fillAndVerify("The 21-event cold MPE setup stole capacity from 1024 user CCs");

   const std::vector<MidiCCMessage> ordinary(1015,{config.manager(),1,0});
   for(const unsigned count:{1012u,1013u,1015u}){
    p->silence();
    tick(*p);
    check(p->sendMidiCCBatch(std::span<const MidiCCMessage>(ordinary).first(count)),
          "Raw MPE rejected the same-block CC prefix");
    const bool noteAccepted=p->noteOn(3,431,1);
    check(noteAccepted==(count!=1015) && p->isNoteHeld(3)==noteAccepted &&
          p->logicalVoices()==unsigned(noteAccepted),"Raw MPE admitted the wrong note or changed voice ownership");
    double expected=0;
    if(noteAccepted){
     check(p->setPressure(3,32./127),"Raw MPE rejected pressure that fit after the note");
     const bool brightnessAccepted=p->setBrightness(3,95./127);
     check(brightnessAccepted==(count==1012),"Raw MPE admitted the wrong final expression");
     expected=.05*(1+32./127)*(brightnessAccepted?1+31./127:1);
    }
    check(!p->takeProcessingError() && !p->takeRestartRequest(),
          "Raw MPE reported a recoverable capacity rejection as a processing failure");
    const auto sameFrame=renderTones(*p,true);
    check(!p->takeRestartRequest() && std::abs(sameFrame[0]-expected)<1e-6 && sameFrame[1]<1e-6,
          "The raw MPE audio did not match the same-frame admission result");
    check(p->noteOn(4,445,1),"Raw MPE rejected a new note after draining the full block");
    const auto following=renderTones(*p,true);
    check(!p->takeRestartRequest() && std::abs(following[0]-expected)<1e-6 && std::abs(following[1]-.05)<1e-6,
          "A raw MPE capacity rejection damaged the next segment");
   }
  }
 }
 {
  Document d;
  d.masterGain=1;
  auto &source=d.channels[0];
  source.kind="clap";source.asset=pathToUtf8(plugin);source.gain=1;
  auto &pattern=d.patterns[0];
  pattern.notes.clear();
  d.clips[0].length=Beat(12);
  for(double hz:{431.,445.})
   pattern.notes.push_back({newId(),Beat{},Beat(3),Pitch{PitchBinding::AbsoluteHz,hz},1,source.id});
  pattern.notes[0].pressureCurve={{Beat(1,8),.75,true}};
  pattern.notes[1].brightnessCurve={{Beat(1,8),32./127,true}};
  pattern.notes.push_back({newId(),Beat(3),Beat(8),Pitch{PitchBinding::AbsoluteHz,567},1,source.id});
  auto engine=std::make_unique<AudioEngine>();
  engine->prepare(d,plugin.parent_path(),48000,true,worker);
  const auto generation=engine->playbackGeneration();
  auto render=[&](unsigned frames){
   std::vector<float> out(frames*2);
   for(unsigned at=0;at<frames;){
    const auto block=std::min(127u,frames-at);
    engine->process(out.data()+at*2,block);
    engine->mainThreadTick();
    at+=block;
   }
   check(!engine->takePluginProcessingError(),"Shared restart plugin processing failed");
   return out;
  };
  auto checkTones=[&](bool mpe,double amplitude,bool preview=false){
   amplitude*=Note::velocityPlaybackGain;
        const auto measured=levels(render(8192),mpe,mpe);
   const std::array expected{amplitude*(1+(mpe?95./127:.75)),amplitude*(1-32./127),
                             preview?amplitude*(1+(mpe?32./127:.25)):0};
   for(unsigned i=0;i<expected.size();++i){
    if(std::abs(measured[i]-expected[i])>=1e-6)
     std::cerr<<"Shared MPE mode="<<mpe<<" voice="<<i<<" expected="<<expected[i]<<" measured="<<measured[i]<<'\n';
    check(std::abs(measured[i]-expected[i])<1e-6,"Shared restart lost a sounding microtonal note or its expression");
   }
  };
  checkTones(false,.15);
  for(unsigned program:{1u,0u}){
   auto *old=engine->instrument(0);
   const MidiProgramMessage change{2,program};
   check(old->sendMidiProgramBatch({&change,1}),"Shared restart trigger rejected");
   render(256);
   const auto requests=engine->takePluginRestartRequests();
   check(requests.sources==1 && !requests.replaySources &&
         engine->requestSourceQuiescence(0),"Active shared receiver did not enter source quiescence");
   render(127);
   check(engine->sourceReadyForRestartCapture(0),"Shared receiver is still processing");
   constexpr std::uint64_t heldPreview=1000,releasedPreview=1001;
   check(engine->previewNote(heldPreview,0,567,1,true,2) &&
         engine->previewExpression(heldPreview,0,.25,false) &&
         engine->previewNote(releasedPreview,0,567,1,true,3) &&
         engine->previewNote(releasedPreview,0,567,0,false,3),"Quiesced preview event rejected");
   render(512);
   auto updated=d;
   check(engine->queueSourceRestart(d,updated,0),"Shared source replacement did not queue");
   checkTones(program==1,program==1?.05:.15,true);
   check(engine->previewNote(heldPreview,0,567,0,false,2),"Restored preview key release rejected");
   checkTones(program==1,program==1?.05:.15);
   check(engine->instrument(0)!=old && engine->instrument(0)->midiNoteChannelMask()==(program==1?0u:65535u) &&
         engine->playbackGeneration()==generation && !engine->playbackUpdatePending(),
         "Replacement did not publish its new note dialect within the same playback generation");
   d=std::move(updated);
  }
  // A new note must not inherit the expression of the voice that used the old slot.
  const auto later=levels(render(72000),false);
  check(later[0]<1e-6 && later[1]<1e-6 && std::abs(later[2]-.15*Note::velocityPlaybackGain)<1e-6,
        "A released expression leaked into a fresh shared receiver note");
  engine->stopProcessing();
 }
 auto budget=make();check(budget->midiNoteChannelMask()==65535,"Dynamic fixture must start with native expressions");const auto origin=capturePluginState(*budget);PluginProgramInputEpoch::Config config{plugin,worker,48000,0,origin,512,0,true};
 LivePluginProgramInput live(config,std::move(budget));live.prime(0);check(live.status().active==1,"Native baseline was unnecessarily split");
 std::uint64_t frame=0;probe::Allocations trace;
 auto advance=[&](LivePluginProgramInput &s,auto input){std::vector<float> out(8192*2);std::exception_ptr failure;std::thread audio([&]{try{
  probe::enter(&trace);input(s,frame);probe::leave();
  for(unsigned at=0;at<8192;){unsigned n=std::min(127u,8192-at);probe::enter(&trace);s.process(frame);if(auto next=s.nextFrame();next && *next>frame)n=unsigned(std::min<std::uint64_t>(n,*next-frame));check(s.render(out.data()+at*2,n),"Dynamic MPE render failed");probe::leave();at+=n;frame+=n;}s.stopProcessing();
 }catch(...){probe::leave();failure=std::current_exception();}});audio.join();if(failure)std::rethrow_exception(failure);s.pump();const auto status=s.status();if(status.failed)throw std::runtime_error("Dynamic MPE preparation: "+status.reason);return out;};
 auto idle=[](auto &,auto){};
 auto ready=[&](LivePluginProgramInput &s){const auto deadline=std::chrono::steady_clock::now()+std::chrono::seconds(30);while(s.status().preparing){check(std::chrono::steady_clock::now()<deadline,"Dynamic port preparation timed out");advance(s,idle);}return advance(s,idle);};
 auto action=[&](LivePluginProgramInput &s,auto call){const auto at=frame;auto out=advance(s,call);const auto delay=s.status().delayFrames;while(frame<at+delay+8192)out=advance(s,idle);return out;};
 constexpr double scale=8229./16383*127/128;
 advance(live,[](auto &s,auto at){check(s.controller(2,99,1,at) && s.controller(2,98,3,at) && s.controller(2,97,0,at) && s.controller(2,99,1,at) && s.controller(2,98,2,at) && s.controller(2,6,64,at) && s.controller(2,7,64,at) && s.program(2,1,at) && s.controller(2,38,37,at) && s.noteOn(10,2,431,1,at) && s.noteOn(11,2,445,1,at) && s.noteOn(12,11,567,1,at),"Dynamic native-to-MPE request rejected");});
 const auto on=levels(ready(live),true);std::cout<<"DYNAMIC_PREFIX_LEVELS "<<on[0]<<','<<on[1]<<','<<on[2]<<'\n';check(std::abs(on[0]-.05*64/127*scale)<1e-6 && std::abs(on[1]-.05*64/127*scale)<1e-6 && std::abs(on[2]-.15)<1e-6,"Native-to-MPE switch lost NRPN/controller prefix, per-note pitch or foreign native source");
 const auto muted=levels(action(live,[](auto &s,auto at){check(s.controller(2,7,0,at),"Dynamic source mute rejected");}),true);
 check(muted[0]<1e-6 && muted[1]<1e-6 && std::abs(muted[2]-.15)<1e-6,"Dynamic MPE source controls did not reach the zone master");
 const auto snapshot=live.captureContinuation();LivePluginProgramInput resumed(config,make());resumed.prime(snapshot,frame);check(resumed.status().active==2,"Continuation discarded the native group or MPE origin");
 const auto silent=levels(action(resumed,[](auto &s,auto at){check(s.noteOn(20,2,431,1,at) && s.noteOn(21,2,445,1,at) && s.noteOn(22,11,567,1,at),"Dynamic continuation notes rejected");}),true);check(silent[0]<1e-6 && silent[1]<1e-6 && std::abs(silent[2]-.15)<1e-6,"Dynamic continuation lost mute or isolated source");
 const auto unmuted=levels(action(resumed,[](auto &s,auto at){check(s.controller(2,7,127,at),"Dynamic continuation unmute rejected");}),true);check(std::abs(unmuted[0]-.05*scale)<1e-6 && std::abs(unmuted[1]-.05*scale)<1e-6 && std::abs(unmuted[2]-.15)<1e-6,"Restored dynamic MPE source differs");
 advance(resumed,[](auto &s,auto at){check(s.program(2,0,at) && s.noteOff(20,at) && s.noteOff(21,at) && s.noteOn(30,2,431,1,at) && s.noteOn(31,2,445,1,at),"Dynamic MPE-to-native request rejected");});
 ready(resumed);const auto returned=levels(action(resumed,idle),false);for(unsigned k=0;k<3;++k)check(std::abs(returned[k]-.15*(k==2?1:scale))<1e-6,"MPE-to-native switch lost notes or retained the old dialect");
 const auto nativeMuted=levels(action(resumed,[](auto &s,auto at){check(s.controller(2,7,0,at),"Returned native mute rejected");}),false);check(nativeMuted[0]<1e-6 && nativeMuted[1]<1e-6 && std::abs(nativeMuted[2]-.15)<1e-6,"Returned native controls affected foreign source");
 check(!trace.allocations && !trace.deallocations,"Dynamic MPE audio path allocated or reclaimed C++ objects");live.cancel();live.pump();resumed.cancel();resumed.pump();

 {
  Document d;d.masterGain=1;d.bpm=120;auto &c=d.channels[0];c.kind="clap";c.asset=pathToUtf8(plugin);c.pluginState=origin;c.gain=1;const auto instrument=c.id;
  auto other=c;other.id=newId();other.name="Independent native source";const auto foreign=other.id;d.channels.push_back(other);
  auto &p=d.patterns[0];p.notes.clear();p.midiControls.clear();p.midiCaptureId="dynamic-mpe-take";d.clips[0].length=Beat(2);
  auto cc=[&](Beat at,unsigned number,unsigned value,unsigned order){MidiControlEvent e;e.id=newId();e.at=at;e.channelId=instrument;e.midiChannel=2;e.controller=number;e.value=value;e.orderAt=at;e.order=order;p.midiControls.push_back(e);};
  cc(Beat{},99,1,1);cc(Beat{},98,3,2);cc(Beat{},97,0,3);cc(Beat{},99,1,4);cc(Beat{},98,2,5);cc(Beat{},6,64,6);cc(Beat{},7,64,7);
  {MidiControlEvent e;e.id=newId();e.channelId=instrument;e.midiChannel=2;e.kind=MidiControlKind::ProgramChange;e.controller=1;e.order=8;p.midiControls.push_back(e);}
  cc(Beat{},38,37,9);cc(Beat(1,2),7,0,100);cc(Beat(1),7,127,101);
  for(unsigned i=0;i<3;++i){Note n{newId(),Beat{},Beat(2),Pitch{PitchBinding::AbsoluteHz,i==0?431.:i==1?445.:567.},1,i==2?foreign:instrument};n.midiChannel=i==2?11:2;n.midiCaptureId=p.midiCaptureId;n.midiOrder=i+10;p.notes.push_back(n);}
  auto render=[&](AudioEngine &e,unsigned frames){std::vector<float> out(frames*2);for(unsigned at=0;at<frames;){const auto n=std::min(127u,frames-at);probe::enter(&trace);e.process(out.data()+at*2,n);probe::leave();at+=n;}check(!e.takePluginProcessingError(),"Dynamic project plugin processing failed");return out;};
  auto audioLevels=[&](std::span<const float> audio,unsigned start,const auto &expected){const auto actual=levels(audio.subspan(start*2,8192),true);for(unsigned k=0;k<3;++k){if(std::abs(actual[k]-Note::velocityPlaybackGain*expected[k])>1e-6)std::cerr<<"DYNAMIC_PROJECT tone="<<k<<" at="<<start<<" actual="<<actual[k]<<" expected="<<Note::velocityPlaybackGain*expected[k]<<'\n';check(std::abs(actual[k]-Note::velocityPlaybackGain*expected[k])<1e-6,"Dynamic project controller history differs");}};
  const std::array<double,3> first{.05*64/127*scale,.05*64/127*scale,.15},muted{0,0,.15},last{.05*scale,.05*scale,.15};
  auto e=std::make_unique<AudioEngine>();e->prepare(d,plugin.parent_path(),48000,true,worker);const auto latency=e->latencyFrames();const auto audio=render(*e,50064);audioLevels(audio,3000,first);audioLevels(audio,16000,muted);audioLevels(audio,30000,last);
  e->seek(15000);audioLevels(render(*e,8192),1000,muted);e->seek(30000);audioLevels(render(*e,8192),1000,last);
  const auto original=d;e->captureStates(d);check(d==original,"Dynamic project performance replaced its editable origin");e->stopProcessing();
  const auto root=std::filesystem::absolute(pathFromUtf8(argv[3]));std::filesystem::create_directories(root);const auto project=root/"dynamic-mpe.cwv";saveProject(d,project);const auto saved=loadProject(project);check(saved==d,"Dynamic project roundtrip changed data");
  auto compare=[](std::span<const float> a,std::span<const float> b){check(a.size()==b.size(),"Dynamic PCM length differs");for(unsigned i=0;i<a.size();++i)check(std::abs(a[i]-b[i])<1e-6,"Dynamic PCM changed after reopen or export");};
  auto opened=std::make_unique<AudioEngine>();opened->prepare(saved,plugin.parent_path(),48000,true,worker);compare(render(*opened,50064),audio);opened->stopProcessing();
  auto crop=saved;crop.clips[0].sourceOffset=Beat(3,4);crop.clips[0].length=Beat(1);auto trimmed=std::make_unique<AudioEngine>();trimmed->prepare(crop,plugin.parent_path(),48000,true,worker);const auto cut=render(*trimmed,24000);audioLevels(cut,1000,muted);audioLevels(cut,10000,last);trimmed->stopProcessing();
  auto loop=saved;loop.loopRange=true;loop.loopStart=Beat(1,2);loop.loopEnd=Beat(3,2);auto repeated=std::make_unique<AudioEngine>();repeated->prepare(loop,plugin.parent_path(),48000,true,worker);repeated->setLoop(true);repeated->seek(12000);const auto cycles=render(*repeated,72000);for(unsigned base:{0u,24000u,48000u}){audioLevels(cycles,base+1000,muted);audioLevels(cycles,base+14000,last);}repeated->stopProcessing();
  const auto wav=root/(newId()+".wav");exportWav(saved,plugin.parent_path(),wav,48000,nullptr,0,WavEncoding::Float32,false,-100,.5,nullptr,worker);const auto sample=SampleAsset::load(wav);check(sample.frames()==48000,"Dynamic WAV length differs");compare(sample.stereo,std::span(audio).subspan(latency*2,96000));check(!trace.allocations && !trace.deallocations,"Dynamic project callback allocated C++ storage");
 }
 std::cout<<"PASS native/MPE/native port negotiation, two same-key microtones, foreign source, continuation, deferred controls and new/delete=0; isolated="<<(argc==5)<<'\n';
}catch(const std::exception &e){std::cerr<<e.what()<<'\n';return 1;}}
