// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
// Development receiver: released voices freeze member expression, not zone controls.
#include <clap/clap.h>
#include <array>
#include <algorithm>
#include <cmath>
#include <cstring>
#include <numbers>
#ifdef _WIN32
#define NOMINMAX
#include <windows.h>
#endif
#ifndef CW_PEDAL_MIDI_ONLY
#define CW_PEDAL_MIDI_ONLY 0
#endif
#ifndef CW_PEDAL_NATIVE
#define CW_PEDAL_NATIVE 0
#endif
struct Receiver {
 struct Voice{int key=-1,ch=0;bool held=false,latched=false;double hz=0,phase=0,pressure=0,brightness=0;int noteId=-1;};
 std::array<Voice,128> voices{};std::array<int,16> bend{},range{},msb{},lsb{};std::array<double,16> pressure{},brightness{};std::array<bool,16> brightnessReceived{};
 std::array<int,16> fine{},nrpnMsb{},nrpnLsb{};std::array<bool,16> nrpn{};int nrpnCoarse=0,nrpnFine=0;
 int sharedBend=0;
 bool damper=false,sostenuto=false;double rate=48000,volume=1;clap_plugin_t plugin{};
 std::array<double,16> nativeVolume=[] {std::array<double,16> values;values.fill(1);return values;}();
 unsigned manager=0,members=0;std::array<unsigned,2> zones{};bool valid=true;
 const clap_host_t *host=nullptr;
 bool nativeNotes=CW_PEDAL_NATIVE;
#ifdef _WIN32
 HANDLE restartMapping=nullptr;
 volatile LONG *restartSignal=nullptr;
 unsigned noteInput=0; // The stable MIDI-MPE port can move from index 0 to 1.
#endif
 bool sharedMidi()const{return CW_PEDAL_MIDI_ONLY && !members;}
 void release(){for(auto &v:voices)if(v.key>=0 && !v.held && !damper && !v.latched)v={};}
 void message(unsigned status,unsigned a,unsigned b){const auto ch=status&15;switch(status&240){
 case 0xb0:
  if(a==101){msb[ch]=b;nrpn[ch]=false;}if(a==100){lsb[ch]=b;nrpn[ch]=false;}
  if(a==99){nrpnMsb[ch]=b;nrpn[ch]=true;}if(a==98){nrpnLsb[ch]=b;nrpn[ch]=true;}
  if(!nrpn[ch] && msb[ch]==0 && lsb[ch]==0){if(a==6)range[ch]=b;if(a==38)fine[ch]=b;if(a==96)++range[ch];if(a==97)--range[ch];}
  if(nrpn[ch] && ch==manager && nrpnMsb[ch]==0 && nrpnLsb[ch]==6){if(a==6)nrpnCoarse=b;if(a==38)nrpnFine=b;if(a==96)nrpnCoarse=std::min(127,nrpnCoarse+1);if(a==97)nrpnCoarse=std::max(0,nrpnCoarse-1);}
  if(a==6 && !nrpn[ch] && msb[ch]==0 && lsb[ch]==6 && (ch==0 || ch==15)){
   if(b>15){valid=false;return;}const auto zone=ch==15?1u:0u;zones[zone]=b;
   if(b){if(zones[1-zone]){valid=false;return;}manager=ch;members=b;}else if(manager==ch)members=0;
  }
  if(a==74){brightnessReceived[ch]=true;brightness[ch]=b/127.;for(auto &v:voices)if(v.key>=0 && v.held && v.ch==ch)v.brightness=brightness[ch];}
  if(nativeNotes && a==7)nativeVolume[ch]=b/127.;
  if(sharedMidi() && a==121){sharedBend=0;damper=sostenuto=false;for(auto &v:voices)v.latched=false;release();}
  if(ch==manager){if(!nativeNotes && a==7)volume=b/127.;if(a==64){damper=b>=64;release();}if(a==66){const bool down=b>=64;if(down && !sostenuto)for(auto &v:voices)if(v.key>=0 && v.held)v.latched=true;if(!down)for(auto &v:voices)v.latched=false;sostenuto=down;release();}if(a==120)voices={};}break;
 case 0xd0:pressure[ch]=a/127.;for(auto &v:voices)if(v.key>=0 && v.held && v.ch==ch)v.pressure=pressure[ch];break;
 case 0xe0:
  if(sharedMidi()){sharedBend=int(a|(b<<7))-8192;break;}
  bend[ch]=int(a|(b<<7))-8192;for(auto &v:voices)if(v.key>=0 && v.held && v.ch==ch)v.hz=440*std::exp2((v.key-69+bend[ch]*range[ch]/8192.)/12);break;
 case 0x90:if(b){if(nativeNotes || (!sharedMidi() && (!members || (manager==0?(ch<1 || ch>members):(ch>=15 || ch<15-members))))){valid=false;return;}
  const double offset=sharedMidi()?0:bend[ch]*range[ch]/8192.;
  for(auto &v:voices)if(v.key<0){v={int(a),int(ch),true,false,440*std::exp2((int(a)-69+offset)/12),0,pressure[ch],brightness[ch]};break;}break;}[[fallthrough]];
 case 0x80:for(auto &v:voices)if(v.key==int(a) && v.ch==int(ch) && v.held)v.held=false;release();break;
 }}
 bool nativeMessage(const clap_event_header_t *header){
  if(header->type==CLAP_EVENT_NOTE_ON || header->type==CLAP_EVENT_NOTE_OFF){
   const auto &event=*reinterpret_cast<const clap_event_note_t *>(header);
   if(header->type==CLAP_EVENT_NOTE_ON){for(auto &voice:voices)if(voice.key<0){voice={event.key,event.channel,true,false,440*std::exp2((event.key-69)/12.),0,0,64./127,event.note_id};return true;}return false;}
   for(auto &voice:voices)if(voice.key>=0 && voice.noteId==event.note_id)voice.held=false;release();return true;
  }
  if(header->type==CLAP_EVENT_NOTE_EXPRESSION){const auto &event=*reinterpret_cast<const clap_event_note_expression_t *>(header);
   for(auto &voice:voices)if(voice.key>=0 && voice.noteId==event.note_id){
    if(event.expression_id==CLAP_NOTE_EXPRESSION_TUNING)voice.hz=440*std::exp2((voice.key-69+event.value)/12.);
    if(event.expression_id==CLAP_NOTE_EXPRESSION_PRESSURE)voice.pressure=event.value;
    if(event.expression_id==CLAP_NOTE_EXPRESSION_BRIGHTNESS)voice.brightness=event.value;
   }return true;
  }return false;
 }
 static Receiver &self(const clap_plugin_t *p){return *static_cast<Receiver *>(p->plugin_data);}
 explicit Receiver(const clap_plugin_descriptor_t *d,const clap_host_t *owner=nullptr):host(owner){
#ifdef _WIN32
  wchar_t name[128]{};
  const auto length=GetEnvironmentVariableW(L"CW_TEST_PEDAL_RESTART_MAP",name,128);
  if(length && length<128){
   restartMapping=OpenFileMappingW(FILE_MAP_ALL_ACCESS,FALSE,name);
   if(restartMapping)restartSignal=static_cast<volatile LONG *>(MapViewOfFile(restartMapping,FILE_MAP_ALL_ACCESS,0,0,2*sizeof(LONG)));
   if(restartSignal){
    const auto state=InterlockedCompareExchange(restartSignal,0,0);
    if(state==2 || state==4)noteInput=1;
    // State 5 starts a reverse switch in native CLAP mode at port 0.
    if(state==4 || state==5)nativeNotes=true;
   }
  }
#endif
  range.fill(48);msb.fill(127);lsb.fill(127);plugin.desc=d;plugin.plugin_data=this;
  plugin.init=[](const clap_plugin_t *){return true;};plugin.destroy=[](const clap_plugin_t *p){delete &self(p);};plugin.activate=[](const clap_plugin_t *p,double r,uint32_t,uint32_t){self(p).rate=r;return true;};plugin.deactivate=[](const clap_plugin_t *){};plugin.start_processing=[](const clap_plugin_t *){return true;};plugin.stop_processing=[](const clap_plugin_t *){};plugin.reset=[](const clap_plugin_t *p){auto &s=self(p);s.voices={};s.damper=s.sostenuto=false;s.valid=true;s.zones={};s.members=0;s.manager=0;s.nrpn={};s.nrpnCoarse=s.nrpnFine=0;s.pressure={};s.brightness={};s.brightnessReceived={};};plugin.on_main_thread=[](const clap_plugin_t *){};
  plugin.process=[](const clap_plugin_t *p,const clap_process_t *q)->clap_process_status{auto &s=self(p);
#ifdef _WIN32
   // The editable instance and timeline receiver share this one-shot signal.
   // Only the receiver playing the test notes should request a port restart.
   if(s.restartSignal && std::any_of(s.voices.begin(),s.voices.end(),[](const auto &v){return v.key>=0;}) &&
      (InterlockedCompareExchange(s.restartSignal,2,1)==1 ||
       InterlockedCompareExchange(s.restartSignal,4,3)==3))s.host->request_restart(s.host);
#endif
   for(unsigned i=0;i<q->in_events->size(q->in_events);++i){auto *h=q->in_events->get(q->in_events,i);if(h->type!=CLAP_EVENT_MIDI){
#ifdef _WIN32
    if(h->type==CLAP_EVENT_NOTE_ON || h->type==CLAP_EVENT_NOTE_OFF){
     if(reinterpret_cast<const clap_event_note_t *>(h)->port_index!=s.noteInput)return CLAP_PROCESS_ERROR;
     if(s.restartSignal && s.noteInput)InterlockedIncrement(s.restartSignal+1);
    }else if(h->type==CLAP_EVENT_NOTE_EXPRESSION &&
             reinterpret_cast<const clap_event_note_expression_t *>(h)->port_index!=s.noteInput)return CLAP_PROCESS_ERROR;
#endif
    if(s.nativeNotes && s.nativeMessage(h))continue;
    return CLAP_PROCESS_ERROR;
   }auto &m=*reinterpret_cast<const clap_event_midi_t *>(h);
#ifdef _WIN32
   if(m.port_index!=s.noteInput)return CLAP_PROCESS_ERROR;
   if(s.restartSignal && s.noteInput)InterlockedIncrement(s.restartSignal+1);
#endif
   s.message(m.data[0],m.data[1],m.data[2]);}if(!s.valid || (s.members && (s.range[s.manager]!=2 || s.fine[s.manager]!=0)))return CLAP_PROCESS_ERROR;for(unsigned i=0;i<q->frames_count;++i){double sample=0;for(auto &v:s.voices)if(v.key>=0){// Fixture policy only: max pressure, centered additive brightness.
   const auto pressure=std::max(v.pressure,s.pressure[s.manager]);
   const auto brightness=std::clamp(v.brightness+(s.brightnessReceived[s.manager]?s.brightness[s.manager]-64./127:0),0.,1.);
   const auto volume=s.nativeNotes?s.nativeVolume[v.ch]:s.volume;
   const double bend=s.sharedMidi()?s.sharedBend*2/8192.:s.bend[s.manager]*s.range[s.manager]/8192.;
   sample+=std::sin(v.phase)*.1*(1+pressure+brightness)*volume*(1+.1*s.nrpnCoarse/127+.01*s.nrpnFine/127);v.phase+=2*std::numbers::pi*v.hz*std::exp2(bend/12)/s.rate;}for(unsigned ch=0;ch<2;++ch)q->audio_outputs[0].data32[ch][i]=float(sample);}return CLAP_PROCESS_CONTINUE;};
  plugin.get_extension=[](const clap_plugin_t *,const char *id)->const void *{
   static const clap_plugin_note_ports_t notes{
    [](const clap_plugin_t *p,bool input)->uint32_t{
     if(!input)return 0;
#ifdef _WIN32
     return 1+self(p).noteInput;
#else
     return 1;
#endif
    },
    [](const clap_plugin_t *p,uint32_t i,bool input,clap_note_port_info_t *out){
     unsigned active=0;
#ifdef _WIN32
     active=self(p).noteInput;
#endif
     if(!input || i>active)return false;
     *out={};
     if(i!=active){
      out->id=1;
      out->supported_dialects=out->preferred_dialect=CLAP_NOTE_DIALECT_MIDI2;
      return true;
     }
     out->id=0;
     const auto native=self(p).nativeNotes;
     out->supported_dialects=CW_PEDAL_MIDI_ONLY?CLAP_NOTE_DIALECT_MIDI:native?(CLAP_NOTE_DIALECT_CLAP|CLAP_NOTE_DIALECT_MIDI):CLAP_NOTE_DIALECT_MIDI_MPE;
     out->preferred_dialect=CW_PEDAL_MIDI_ONLY?CLAP_NOTE_DIALECT_MIDI:native?CLAP_NOTE_DIALECT_CLAP:CLAP_NOTE_DIALECT_MIDI_MPE;
     return true;
    }};
   static const clap_plugin_audio_ports_t audio{[](const clap_plugin_t *,bool input)->uint32_t{return input?0:1;},[](const clap_plugin_t *,uint32_t i,bool input,clap_audio_port_info_t *out){if(i || input)return false;*out={};out->id=0;out->channel_count=2;out->flags=CLAP_AUDIO_PORT_IS_MAIN;out->port_type=CLAP_PORT_STEREO;out->in_place_pair=CLAP_INVALID_ID;std::strcpy(out->name,"Main");return true;}};
   static const clap_plugin_state_t state{[](const clap_plugin_t *,const clap_ostream_t *s){const char v=80;return s->write(s,&v,1)==1;},[](const clap_plugin_t *p,const clap_istream_t *s){char v=0;if(s->read(s,&v,1)!=1 || v!=80)return false;auto &r=self(p);r.voices={};r.damper=r.sostenuto=false;r.volume=1;r.nativeVolume.fill(1);r.valid=true;r.zones={};r.members=0;r.manager=0;r.nrpn={};r.nrpnCoarse=r.nrpnFine=0;r.pressure={};r.brightness={};r.brightnessReceived={};return true;}};
   if(!std::strcmp(id,CLAP_EXT_STATE))return &state;if(!std::strcmp(id,CLAP_EXT_NOTE_PORTS))return &notes;if(!std::strcmp(id,CLAP_EXT_AUDIO_PORTS))return &audio;return nullptr;
  };
 }
 ~Receiver(){
#ifdef _WIN32
  if(restartSignal)UnmapViewOfFile(const_cast<const LONG *>(restartSignal));
  if(restartMapping)CloseHandle(restartMapping);
#endif
 }
};
// Independent raw-message calibration before exercising Centweave routing.
extern "C" CLAP_EXPORT bool cw_pedal_calibrate(){Receiver r(nullptr);r.message(0xb0,101,0);r.message(0xb0,100,6);r.message(0xb0,6,15);r.message(0xb0,101,127);r.message(0xb0,100,127);r.message(0x91,69,127);r.message(0xb0,64,127);r.message(0x81,69,0);auto hz=r.voices[0].hz;r.message(0xe1,0,96);if(r.voices[0].hz!=hz || r.voices[0].held || r.voices[0].key<0)return false;r.message(0x91,69,127);if(r.voices[1].hz==hz)return false;r.message(0xb0,64,0);return r.voices[0].key<0 && r.voices[1].held;}
static const char *features[]={CLAP_PLUGIN_FEATURE_INSTRUMENT,nullptr};
static const clap_plugin_descriptor_t descriptor{CLAP_VERSION,CW_PEDAL_NATIVE?"org.centweave.native-pedal-test":"org.centweave.pedal-test",CW_PEDAL_NATIVE?"Native Pedal Calibration":"MPE Pedal Calibration","BingAlpha","","","","1","Development-only",features};
static const clap_plugin_factory_t factory{[](const clap_plugin_factory_t *)->uint32_t{return 1;},[](const clap_plugin_factory_t *,uint32_t i)->const clap_plugin_descriptor_t *{return i?nullptr:&descriptor;},[](const clap_plugin_factory_t *,const clap_host_t *host,const char *id)->const clap_plugin_t *{return std::strcmp(id,descriptor.id)?nullptr:&(new Receiver(&descriptor,host))->plugin;}};
extern "C" CLAP_EXPORT const clap_plugin_entry_t clap_entry{CLAP_VERSION,[](const char *){return true;},[]{},[](const char *id)->const void *{return std::strcmp(id,CLAP_PLUGIN_FACTORY_ID)?nullptr:&factory;}};
