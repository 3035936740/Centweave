// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "plugins/PluginHost.h"
#include "plugins/RemoteInstrument.h"
#include "core/Paths.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdlib>
#include <iostream>
using namespace cw;
static void check(bool ok,const char *message){if(!ok)throw std::runtime_error(message);}
int main(int argc,char **argv){try{
 check(argc==3 || argc==4,"Usage: sound-off host plugin [isolated]");const auto host=std::filesystem::absolute(pathFromUtf8(argv[1])),plugin=std::filesystem::absolute(pathFromUtf8(argv[2]));
 const auto create=[&]{
  auto instance=argc==4?makeRemotePlugin(host,plugin,48000,0,{}):makePlugin(plugin,48000,0,{});
  instance->setOfflineRender(true);
  return instance;
 };
 auto instrument=create();
 for(unsigned i=0;i<8;++i){instrument->noteOff(0);instrument->setPitch(0,880);}
 auto measure=[&]{std::array<float,512> audio{};double energy=0;for(unsigned block=0;block<16;++block){instrument->render(audio.data(),256);instrument->mainThreadTick();check(!instrument->takeProcessingError() && !instrument->takeRestartRequest(),"Sound-off SDK processing failed");if(block>=12)for(float value:audio)energy+=double(value)*value;}return std::sqrt(energy/(4*512));};
 check(instrument->sendMidiCC({2,7,127}) && instrument->noteOnMidiChannel(1,440,1,2),"Sound-off initial note failed");const auto reference=measure();check(reference>1e-8 && instrument->logicalVoices()==1,"Initial SDK reference silent or untracked");
 if(instrument->midiParameterMap()){
  instrument->setMidiControlPreparation(true);check(instrument->controlChange({UINT64_MAX,2},120,0),"Mapped sound-off dry preparation rejected");check(instrument->logicalVoices()==1,"Dry preparation changed held voices");instrument->setMidiControlPreparation(false);check(measure()>reference*.5,"Dry preparation sent a real sound-off command");
 }
 const std::array<MidiCCMessage,2> invalid{{{2,120,0},{2,128,0}}};check(!instrument->sendMidiCCBatch(invalid) && instrument->logicalVoices()==1 && instrument->isNoteHeld(1),"Rejected CC batch cleared voice tracking");check(measure()>reference*.5,"Rejected CC batch killed audio");
 check(instrument->sendMidiCC({2,120,0}),"Declared All Sound Off rejected");check(instrument->logicalVoices()==0 && !instrument->isNoteHeld(1),"All Sound Off left a held SDK voice");instrument->noteOff(1);check(measure()<1e-8,"All Sound Off did not stop audio");
 check(instrument->noteOnMidiChannel(2,440,1,2) && instrument->sendMidiCC({2,120,0}),"Queued note/kill failed");check(instrument->logicalVoices()==0,"Queued killed note retained voice tracking");check(measure()<1e-8,"Queued Note On survived a later All Sound Off");
 check(instrument->noteOnMidiChannel(20,440,1,2),"Queued short note failed");instrument->noteOff(20);check(instrument->sendMidiCC({2,120,0}),"Queued Note Off/kill failed");check(measure()<1e-8,"Queued Note Off was delivered after native kill");
 check(instrument->sendMidiCC({2,120,0}) && instrument->noteOnMidiChannel(21,440,1,2),"Queued kill/new note failed");check(instrument->logicalVoices()==1 && measure()>reference*.5,"All Sound Off swallowed a later queued Note On");check(instrument->sendMidiCC({2,120,0}) && measure()<1e-8,"Cleanup after queued retrigger failed");
 check(instrument->noteOnMidiChannel(3,440,1,2),"Retrigger after kill failed");check(measure()>reference*.5,"Controller state or playback lost after kill");check(instrument->sendMidiCC({2,120,0}),"Second kill failed");check(measure()<1e-8,"Second kill left sound");
 if(instrument->midiParameterMap()){
  check(instrument->noteOnMidiChannel(22,440,1,2),"Mapped control retrigger failed");measure();check(instrument->controlChange({UINT64_MAX,2},120,0),"Mapped live All Sound Off rejected");check(instrument->logicalVoices()==0 && measure()<1e-8,"Mapped live All Sound Off bypassed voice cleanup");
 }
 check(instrument->sendMidiCC({11,7,127}) && instrument->noteOnMidiChannel(11,880,1,11),"Independent source setup failed");const auto other=measure();check(other>1e-8,"Independent source silent");
 check(instrument->noteOnMidiChannel(4,440,1,2),"Combined source setup failed");measure();check(instrument->sendMidiCC({2,120,0}),"Source-only kill failed");const auto remaining=measure();check(instrument->logicalVoices()==1 && instrument->isNoteHeld(11) && !instrument->isNoteHeld(4),"Channel kill affected other voice ownership");check(std::abs(remaining-other)<other*.05,"Channel kill changed independent source audio");
#ifdef _WIN32
 if(plugin.extension()==".clap")for(bool nativeOnly:{false,true}){
  instrument->stopProcessing();
  struct RestoreEnv {
   ~RestoreEnv(){
    _putenv_s("CENTWEAVE_TEST_CLAP_NATIVE_RELEASE_ONLY","");
    _putenv_s("CENTWEAVE_TEST_RECORDING_TAIL","");
   }
  } restore;
  check(_putenv_s("CENTWEAVE_TEST_CLAP_NATIVE_RELEASE_ONLY",nativeOnly?"no-midi":"mixed")==0 &&
        _putenv_s("CENTWEAVE_TEST_RECORDING_TAIL","finite")==0,"Could not configure the CLAP tail fixture");
  instrument=create();
  check(instrument->midiCCCapabilities().supports(2,120),"Native CLAP All Sound Off unavailable");
  if(!nativeOnly)
   check(instrument->sendMidiCC({2,7,127}) && instrument->sendMidiCC({11,7,127}) &&
         instrument->sendMidiCC({2,64,127}),"Native CLAP pedal fixture setup failed");
  check(instrument->noteOnMidiChannel(101,375,1,11),"Native CLAP independent note rejected");
  const auto unaffected=measure();
  check(unaffected>1e-6 && instrument->noteOnMidiChannel(102,750,1,2) && measure()>unaffected*1.2,
        "Native CLAP tail fixture target was silent");
  instrument->noteOff(102);
  // The unpedalled fixture decays for 10,000 frames. The last quarter of
  // this read sees the tail at roughly 65% gain in the native path.
  check(instrument->logicalVoices()==1 && measure()>unaffected*1.1,
        "Native CLAP did not retain the released tail");
  check(instrument->sendMidiCC({2,120,0}) && std::abs(measure()-unaffected)<1e-7 &&
        instrument->isNoteHeld(101),"Native CLAP All Sound Off left a released tail or killed another channel");
  check(instrument->noteOnMidiChannel(102,750,1,2) && instrument->sendMidiCC({2,120,0}) &&
        instrument->noteOnMidiChannel(102,750,1,2) && instrument->isNoteHeld(102) &&
        measure()>unaffected*1.2,"Native CLAP hard stop swallowed a later same-sample note");
  check(instrument->sendMidiCC({2,120,0}) && std::abs(measure()-unaffected)<1e-7,
        "Native CLAP hard stop did not clear the retriggered sound");
  if(argc==3 && !nativeOnly){
   check(instrument->noteOnMidiChannel(102,750,1,2) && measure()>unaffected*1.2,
         "Native CLAP full queue target was silent");
   for(unsigned i=0;i<1023;++i)check(instrument->sendMidiCC({2,7,127}),"Could not fill the CLAP event queue");
   check(!instrument->sendMidiCC({2,120,0}) && instrument->isNoteHeld(102) &&
         instrument->isNoteHeld(101) && !instrument->takeProcessingError(),
         "Mixed CLAP hard stop was partly queued");
   check(instrument->sendMidiCC({2,7,127}) && measure()>unaffected*1.2,
         "Rejected CLAP hard stop consumed a slot or changed audio");
   check(instrument->sendMidiCC({2,120,0}) && std::abs(measure()-unaffected)<1e-7,
         "CLAP hard stop could not be retried after the queue drained");
  }
  std::cout<<"PASS native CLAP All Sound Off with released tail, nativeOnly="<<nativeOnly<<"\n";
 }
#endif
 std::cout<<"PASS SDK All Sound Off: rejected batch atomicity, held/queued voice bookkeeping, no stale Note Off, repeated kill/retrigger, retained controls and independent channel 11\n";return 0;
}catch(const std::exception &e){std::cerr<<e.what()<<'\n';return 1;}}
