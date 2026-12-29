// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "plugins/LivePluginProgramInput.h"
#include "plugins/DirectPluginThread.h"
#include "plugins/PluginInputContinuation.h"
#include "plugins/PluginHost.h"
#include "plugins/RemoteInstrument.h"
#include "core/Paths.h"
#include "../tools/RealtimeAllocationTrace.h"
#include <cmath>
#include <chrono>
#include <iostream>
#include <numbers>
#include <thread>
using namespace cw;
static void check(bool v,const char *message){if(!v)throw std::runtime_error(message);}
static std::array<double,3> levels(std::span<const float> audio){
 double hz[3]={431,445,567},m[6][7]{};constexpr unsigned count=4096;
 for(auto &f:hz){const auto midi=69+12*std::log2(f/440);const auto key=std::lround(midi);const auto bend=std::lround(8192+(midi-key)*8192/48)-8192;f=440*std::exp2((key-69+bend*48./8192)/12);}
 for(unsigned i=0;i<count;++i){double v[6];for(unsigned k=0;k<3;++k){auto p=2*std::numbers::pi*hz[k]*i/48000;v[k*2]=std::sin(p);v[k*2+1]=std::cos(p);}for(unsigned a=0;a<6;++a){for(unsigned b=0;b<6;++b)m[a][b]+=v[a]*v[b];m[a][6]+=v[a]*audio[(audio.size()/2-count+i)*2];}}
 for(unsigned k=0;k<6;++k){unsigned pivot=k;for(unsigned j=k+1;j<6;++j)if(std::abs(m[j][k])>std::abs(m[pivot][k]))pivot=j;for(unsigned j=0;j<7;++j)std::swap(m[k][j],m[pivot][j]);auto d=m[k][k];check(std::abs(d)>1e-8,"Singular live spectrum");for(unsigned j=k;j<7;++j)m[k][j]/=d;for(unsigned a=0;a<6;++a)if(a!=k){auto scale=m[a][k];for(unsigned j=k;j<7;++j)m[a][j]-=scale*m[k][j];}}
 return {std::hypot(m[0][6],m[1][6]),std::hypot(m[2][6],m[3][6]),std::hypot(m[4][6],m[5][6])};
}
int main(int argc,char **argv){try{
 check(argc==3 || argc==4,"host MPE fixture [isolated] required");const auto plugin=std::filesystem::absolute(pathFromUtf8(argv[2]));const auto worker=argc==4?std::filesystem::absolute(pathFromUtf8(argv[1])):std::filesystem::path{};
 auto make=[&]{auto p=worker.empty()?makePlugin(plugin,48000,0,{}):makeRemotePlugin(worker,plugin,48000,0,{});p->setOfflineRender(true);return p;};
 auto budget=make();const auto origin=capturePluginState(*budget);PluginProgramInputEpoch::Config config{plugin,worker,48000,0,origin,512,0,true};
 {
  auto streaming=config;
  streaming.offline=false;
#ifdef _WIN64
  DirectPluginPool pool;
  if(worker.empty())streaming.directPool=&pool;
#endif
  auto seed=worker.empty()?makePlaybackPlugin(plugin,48000,0,origin,512):makeRemotePlugin(worker,plugin,48000,0,origin);
  LivePluginProgramInput session(streaming,std::move(seed));
  PluginInputContinuation baseline;
  baseline.origin=origin;
  baseline.deviceSession=5;
  session.prime(baseline,0);
  check(session.status().active==1 && session.rewindUnused(5,origin),"Unused MPE sources started eagerly or blocked rewind");
  for(unsigned ch=0;ch<16;++ch)check(session.selected(ch),"An idle MIDI source cannot accept its first note");
  probe::Allocations realtime;
  probe::enter(&realtime);
  // Release a key on the unmuted source before its first admission.
  // A missed note-off would make 431 Hz audible in the first block below.
  const bool queued=session.controller(2,7,0,0,1) && session.noteOn(10,2,431,1,0) &&
      session.noteOn(11,2,445,1,0) && session.noteOn(12,11,567,1,0) &&
      session.noteOn(13,11,431,1,0) && session.noteOff(13,0);
  probe::leave();
  check(queued && session.status().preparing==2,"Distinct sources did not reserve separate pending receivers");
  const auto timeout=std::chrono::steady_clock::now()+std::chrono::seconds(12);
  std::uint64_t time=0;
  do{
   session.pump();
   probe::enter(&realtime);
   session.process(time);
   probe::leave();
   check(!session.failed() && std::chrono::steady_clock::now()<timeout,"On-demand MIDI admission failed");
   std::this_thread::sleep_for(std::chrono::milliseconds(1));
   time+=128;
  }while(session.status().preparing);
  check(session.status().active==3 && session.owns(10) && session.owns(11) && session.owns(12) && !session.owns(13),
        "First MPE chord lost ownership or spawned unused channels");
  const auto history=session.captureContinuation();
  check(!history.failed && history.controls.size()==1 && history.inputOrders==std::vector<std::uint64_t>{1}
        && std::holds_alternative<MidiCCMessage>(history.controls[0]),"Activating MIDI sources changed the control history");
  const auto render=[&]{
   std::vector<float> block(2*8192);
   bool ok=true;
   std::thread audio([&]{
    // Never compress late blocks into a burst faster than the real-time bridge.
    for(unsigned at=0;at<8192;at+=256){
     probe::enter(&realtime);
     session.process(time);
     if(!session.render(block.data()+2*at,256))ok=false;
     probe::leave();
     time+=256;
     std::this_thread::sleep_for(std::chrono::milliseconds(6));
    }
    session.stopProcessing();
   });
   audio.join();
   session.pump();
   if(!ok || session.failed())throw std::runtime_error("Streaming the deferred receivers failed: "+session.status().reason+" frame "+std::to_string(time));
   return levels(block);
  };
  const auto m=render();
  check(m[0]<1e-4 && m[1]<1e-4 && m[2]>.01,"Deferred origin lost its CC prefix or muted a different source");
  check(session.controller(2,7,127,time,2),"Restoring the deferred origin rejected its controller");
  const auto sound=render();
  for(auto level:sound)check(level>.01,"A deferred microtonal voice did not reach the output");
  check(!realtime.allocations && !realtime.deallocations,"Deferred MIDI activation allocated on the render thread");
  check(session.noteOn(14,6,440,1,time),"Could not request another channel");
  session.pump();
  session.cancel();
  session.pump();
  if(worker.empty()){
   streaming.directPool=nullptr;
   LivePluginProgramInput restored(streaming,makePlaybackPlugin(plugin,48000,0,origin,512));
   restored.prime(history,0);
   check(restored.status().active==16,"Direct input history was deferred during restoration");
  }
 }
 LivePluginProgramInput live(config,std::move(budget));live.prime(0);
 std::uint64_t frame=0;probe::Allocations trace;
 auto advance=[&](LivePluginProgramInput &session,auto input){std::vector<float> result(8192*2);std::exception_ptr failure;std::thread audio([&]{try{
  probe::enter(&trace);input(session,frame);probe::leave();
  for(unsigned at=0;at<8192;){unsigned n=std::min(127u,8192-at);probe::enter(&trace);session.process(frame);if(auto next=session.nextFrame();next && *next>frame)n=unsigned(std::min<std::uint64_t>(n,*next-frame));check(session.render(result.data()+at*2,n),"Live MPE render failed");probe::leave();at+=n;frame+=n;}session.stopProcessing();
 }catch(...){probe::leave();failure=std::current_exception();}});audio.join();if(failure)std::rethrow_exception(failure);session.pump();check(!session.failed(),"Live MPE session failed");return levels(result);};
 auto notes=[](auto &s,auto at){check(s.noteOn(10,2,431,1,at) && s.noteOn(11,2,445,1,at) && s.noteOn(12,11,567,1,at),"Live MPE notes rejected");};
 const auto on=advance(live,notes);for(auto v:on)check(v>.01,"Missing live source tone");
 const auto muted=advance(live,[](auto &s,auto at){check(s.controller(2,7,0,at),"Live mute rejected");});
 check(muted[0]<1e-6 && muted[1]<1e-6 && std::abs(muted[2]-on[2])<1e-6,"Live source CC muted one member or a foreign source");
 check(live.status().active==16,"MPE live baseline did not prepare sixteen independent origins");
 const auto restored=advance(live,[](auto &s,auto at){check(s.controller(2,7,127,at),"Live unmute rejected");});for(unsigned i=0;i<3;++i)check(std::abs(restored[i]-on[i])<1e-6,"Live source unmute changed another voice");
 advance(live,[](auto &s,auto at){check(s.controller(2,7,0,at),"Continuation mute rejected");});const auto snapshot=live.captureContinuation();
 LivePluginProgramInput resumed(config,make());resumed.prime(snapshot,frame);check(resumed.status().active==16,"MPE continuation regrouped logical origins");const auto continued=advance(resumed,notes);check(continued[0]<1e-6 && continued[1]<1e-6 && std::abs(continued[2]-on[2])<1e-6,"MPE continuation lost per-source controller history");
 const auto bothMuted=advance(resumed,[](auto &s,auto at){check(s.controller(11,7,0,at),"Foreign source mute rejected");});for(auto v:bothMuted)check(v<1e-6,"A private MPE receiver ignored its own source");
 advance(resumed,[](auto &s,auto at){check(s.program(2,5,at) && s.noteOff(10,at) && s.noteOff(11,at) && s.noteOn(13,2,431,1,at),"MPE Program and queued note rejected");});
 const auto deadline=std::chrono::steady_clock::now()+std::chrono::seconds(30);
 while(resumed.status().preparing){check(std::chrono::steady_clock::now()<deadline,"MPE Program admission timed out");advance(resumed,[](auto &,auto){});}
 const auto controlAt=frame,delay=resumed.status().delayFrames;
 auto changed=advance(resumed,[](auto &s,auto at){check(s.controller(2,7,127,at),"MPE Program source unmute rejected");});
 // Deferred input preserves intervals by its reported uniform preparation
 // delay. Observe the unmute after its actual scheduled frame, not on enqueue.
 while(frame<controlAt+delay+8192)changed=advance(resumed,[](auto &,auto){});
 std::cout<<"LIVE_PROGRAM_LEVELS "<<changed[0]<<','<<changed[1]<<','<<changed[2]<<" expected="<<on[0]<<" owns="<<resumed.owns(13)<<'\n';
 check(std::abs(changed[0]-on[0])<1e-6 && changed[1]<1e-6 && changed[2]<1e-6 && resumed.owns(13),"New Program receiver lost the source binding or retained old notes");
 check(!trace.allocations && !trace.deallocations,"Live MPE processing allocated or destroyed C++ objects");
 live.cancel();live.pump();resumed.cancel();resumed.pump();std::cout<<"PASS live MPE two same-source notes, foreign source, mute/unmute, continuation, Program handoff and new/delete=0; isolated="<<(argc==4)<<'\n';
}catch(const std::exception &e){std::cerr<<e.what()<<'\n';return 1;}}
