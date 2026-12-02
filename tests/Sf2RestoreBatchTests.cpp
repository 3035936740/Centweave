// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "instruments/sf2/Sf2Instrument.h"
#include "core/Paths.h"
#include "../tools/RealtimeAllocationTrace.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <iostream>
#include <memory>
#include <stdexcept>
#include <vector>
namespace cw {struct Sf2ExpressionTestAccess {static fluid_synth_t *native(Sf2Instrument &s){return s.synth_;}};}
using namespace cw;
namespace {
void check(bool v,const char *s){if(!v)throw std::runtime_error(s);}
std::vector<float> render(Sf2Instrument &s,unsigned n){std::vector<float> a(n*2);s.render(a.data(),int(n));return a;}
void equal(const std::vector<float> &a,const std::vector<float> &b){check(a.size()==b.size(),"PCM size mismatch");double peak=0,energy=0;for(std::size_t i=0;i<a.size();++i){peak=std::max(peak,std::abs(double(a[i])-b[i]));energy+=double(b[i])*b[i];}check(energy>1e-12,"Silent batch oracle");if(peak>1e-6){std::cerr<<"Batch PCM error="<<peak<<'\n';throw std::runtime_error("Batch changed target or unrelated DSP");}}
bool restore(Sf2Instrument &s,std::span<const Sf2Instrument::RestoreRequest> r){probe::Allocations a;probe::enter(&a);const bool ok=s.restoreNotesAtBoundary(r);probe::leave();check(!a.allocations && !a.deallocations,"Batch allocated/deleted host C++ objects");return ok;}
constexpr MidiControlAddress a{31,0},b{41,1},ambient{51,2};
void controls(Sf2Instrument &s){for(auto address:{a,b})check(s.beginMidiControls(address) && s.controlChange(address,10,33) && s.controlChange(address,11,95),"Batch controls failed");}
}
int main(int argc,char **argv){try{
 check(argc==4,"Expected calibrated, piano and partial-layer SF2");unsigned cases=0;
 for(unsigned font=1;font<4;++font)for(unsigned rate:{44100u,48000u,96000u})for(unsigned gate=0;gate<4;++gate)for(bool reverse:{false,true})for(bool biased:{false,true}){
  const auto path=pathFromUtf8(argv[font]);Sf2Instrument receiver(path,rate),reference(path,rate);auto sourceA=std::make_unique<Sf2Instrument>(path,rate),sourceB=std::make_unique<Sf2Instrument>(path,rate);
  for(auto *s:{&receiver,&reference,sourceA.get(),sourceB.get()}){controls(*s);
   if(s==&receiver || s==&reference)check(s->noteOnWithMidi(200,523,.2,ambient) && s->noteOnWithMidi(201,659,.15,ambient),"Ambient failed");
   if(s==&reference || s==sourceA.get())check(s->noteOnWithMidi(100,431,.71,a),"First target failed");
   if(s==&reference || s==sourceB.get())check(s->noteOnWithMidi(101,433,.63,b),"Second target failed");render(*s,4096);
   const std::int64_t bias=biased?(s==sourceA.get()?64:s==sourceB.get()?128:0):0;for(auto address:{a,b})check(s->controlChangeAt(address,121,0,4000+bias),"Batch reset failed");if(s!=&receiver){s->setPitch(100,600);s->setPitch(101,602);s->setPlaybackExpression(100,1,.7,4010+bias);s->setPlaybackExpression(101,2,.6,4011+bias);}
   for(auto address:{a,b}){if(gate==1)check(s->controlChange(address,64,127),"Sustain failed");if(gate==3)check(s->controlChange(address,66,127),"Sostenuto failed");}
   if(gate){s->noteOff(100);s->noteOff(101);}render(*s,64);
  }
  std::array<Sf2Instrument::RestoreRequest,2> requests{{{sourceA.get(),100,0,biased?64:0},{sourceB.get(),101,0,biased?128:0}}};if(reverse)std::reverse(requests.begin(),requests.end());
  check(restore(receiver,requests),"Valid batch rejected");Sf2NoteRecipe first,second;check(receiver.captureNoteRecipe(100,0,first) && receiver.captureNoteRecipe(101,0,second),"Batch bindings missing");check(first.instance!=second.instance && first.hz==600 && second.hz==602,"Identity/pitch lost");
  sourceA.reset();sourceB.reset();equal(render(receiver,1024),render(reference,1024));for(auto address:{a,b})check(receiver.controlChange(address,10,96) && reference.controlChange(address,10,96),"Future pan failed");
  if(gate==1 || gate==3)for(auto address:{a,b})check(receiver.controlChange(address,gate==1?64:66,0) && reference.controlChange(address,gate==1?64:66,0),"Pedal release failed");equal(render(receiver,512),render(reference,512));++cases;
 }
 // Both recipes pass initial preflight: four native voices are free. First
 // provisional three-layer onset leaves two survivors; second onset needs
 // three but now only two are free. Roll back the already imported first note.
 for(unsigned rate:{44100u,48000u,96000u}){
  std::cout<<"rollback rate="<<rate<<std::endl;const auto path=pathFromUtf8(argv[3]);Sf2Instrument receiver(path,rate),reference(path,rate),sourceA(path,rate),sourceB(path,rate);
  for(auto *s:{&receiver,&reference,&sourceA,&sourceB}){controls(*s);
   if(s==&receiver || s==&reference){check(fluid_synth_set_polyphony(Sf2ExpressionTestAccess::native(*s),6)==FLUID_OK,"Capacity setup failed");check(s->noteOnWithMidi(200,523,.2,ambient),"Capacity ambient failed");}
   if(s==&sourceA)check(s->noteOnWithMidi(100,431,.71,a),"Capacity source A failed");if(s==&sourceB)check(s->noteOnWithMidi(101,433,.63,b),"Capacity source B failed");render(*s,4096);
  }
  const auto before=fluid_synth_get_gen(Sf2ExpressionTestAccess::native(receiver),1,GEN_FINETUNE);
  const std::array<Sf2Instrument::RestoreRequest,2> requests{{{&sourceA,100,0,0},{&sourceB,101,0,0}}};check(!restore(receiver,requests),"Aggregate capacity overflow accepted");
  check(fluid_synth_get_gen(Sf2ExpressionTestAccess::native(receiver),1,GEN_FINETUNE)!=before,"Did not reach provisional staging");
  Sf2NoteRecipe recipe;check(!receiver.captureNoteRecipe(100,0,recipe) && !receiver.captureNoteRecipe(101,0,recipe),"Partial registry published");check(receiver.nativeVoices()==2 && receiver.stolen()==0,"Rollback leaked/stole native voices");check(!receiver.takeProcessingError(),"Rollback ownership cleanup failed");equal(render(receiver,512),render(reference,512));
  check(receiver.noteOnWithMidi(300,600,.4,a) && reference.noteOnWithMidi(300,600,.4,a),"Rollback slot reuse failed");std::cout<<"rollback reused PCM"<<std::endl;equal(render(receiver,1024),render(reference,1024));++cases;
 }
 for(unsigned invalid=0;invalid<5;++invalid){std::cout<<"invalid="<<invalid<<std::endl;
  const auto path=pathFromUtf8(argv[1]);Sf2Instrument receiver(path,48000),reference(path,48000),sourceA(path,48000),sourceB(path,48000);
  for(auto *s:{&receiver,&reference,&sourceA,&sourceB}){controls(*s);if(s==&receiver || s==&reference)check(s->noteOnWithMidi(200,523,.2,ambient),"Guard ambient failed");if(s==&sourceA)check(s->noteOnWithMidi(100,431,.71,a),"Guard A failed");if(s==&sourceB)check(s->noteOnWithMidi(101,433,.63,b),"Guard B failed");render(*s,4096);}
  std::array<Sf2Instrument::RestoreRequest,2> requests{{{&sourceA,100,0,0},{&sourceB,101,0,0}}};
  if(invalid==0)requests[1].id=100;if(invalid==1)requests[1].instance=UINT64_MAX;if(invalid==2)requests[1].source=nullptr;if(invalid==3)requests[1].sourceFrameBias=-1;if(invalid==4){check(sourceB.controlChange(b,10,99),"Guard controls failed");check(sourceB.synchronizeNativeBoundary(),"Guard sync failed");}
  check(!restore(receiver,requests),"Invalid later request accepted");Sf2NoteRecipe recipe;check(!receiver.captureNoteRecipe(100,0,recipe),"Preflight failure imported first note");equal(render(receiver,512),render(reference,512));++cases;
 }
 {
  std::cout<<"full 128"<<std::endl;const auto path=pathFromUtf8(argv[1]);Sf2Instrument receiver(path,48000),reference(path,48000);auto source=std::make_unique<Sf2Instrument>(path,48000);check(receiver.beginMidiControls(a),"Full batch context failed");std::array<Sf2Instrument::RestoreRequest,128> requests{};
  for(unsigned i=0;i<128;++i){const double hz=300+i*.75;check(source->noteOnWithMidi(100+i,hz,.1,a) && reference.noteOnWithMidi(100+i,hz,.1,a),"Full batch source failed");requests[i]={source.get(),100+i,0,0};}
  render(*source,4096);render(reference,4096);check(restore(receiver,requests),"128-note batch rejected");check(receiver.logicalVoices()==128 && receiver.stolen()==0,"Full batch lost voices");source.reset();std::cout<<"full held"<<std::endl;equal(render(receiver,512),render(reference,512));receiver.releaseAllNotes();reference.releaseAllNotes();std::cout<<"full release"<<std::endl;equal(render(receiver,512),render(reference,512));++cases;
 }
 std::cout<<"PASS SF2 restore batch: "<<cases<<" independent PCM/atomic cases; multiple donors, same-key microtones, three fonts/rates, gates, reversed order, partial-layer capacity rollback, invalid later request, future slot reuse, 128-note commit and zero host C++ allocations\n";return 0;
}catch(const std::exception &e){std::cerr<<e.what()<<'\n';return 1;}}
