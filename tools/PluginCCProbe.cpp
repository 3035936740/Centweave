// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
// Development-only real-plugin evidence. Never equate SDK acceptance with sound.
#include "core/Paths.h"
#include "plugins/PluginHost.h"
#include "plugins/RemoteInstrument.h"
#include "plugins/PluginProgramPreset.h"
#include <nlohmann/json.hpp>
#include <algorithm>
#include <array>
#include <charconv>
#include <chrono>
#include <cmath>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <string_view>
#include <thread>
using namespace cw;
#include "PluginCCTimeline.h"
static unsigned argumentNumber(const char *text,unsigned maximum,const char *reason){
 const std::string_view value(text);unsigned number=0;const auto result=std::from_chars(value.data(),value.data()+value.size(),number);
 if(result.ec!=std::errc{} || result.ptr!=value.data()+value.size() || number>maximum)throw std::invalid_argument(reason);
 return number;
}
int main(int argc,char **argv){
 if(argc<4){std::cerr<<"Usage: cc-probe host-exe plugin report.json [--isolated] [--prepared] [--sustain] [--timeline | --timeline-volume | --timeline-sound-off | --compare-volume-receiver] [--lead-frames 1..256] [--key 0..127] [--channel 0..15] [--initial-cc number value]\n";return 2;}
 nlohmann::json report={{"ok",false},{"sampleRate",48000},{"blockFrames",256},{"scope","Declared SDK CC transport plus observed volume experiment; not full DAW/chase or universal plugin compatibility"}};
 try{
  const auto host=std::filesystem::absolute(pathFromUtf8(argv[1])),path=std::filesystem::absolute(pathFromUtf8(argv[2]));
  bool isolated=false,prepared=false,sustain=false,timeline=false,timelineVolume=false,timelineSoundOff=false,compareReceiver=false;unsigned key=69,leadFrames=256;std::optional<unsigned> requestedChannel;std::vector<std::array<unsigned,2>> initialControllers;
  for(int arg=4;arg<argc;++arg){
   if(std::string_view(argv[arg])=="--isolated")isolated=true;
   else if(std::string_view(argv[arg])=="--timeline")timeline=true;
   else if(std::string_view(argv[arg])=="--timeline-volume")timelineVolume=true;
   else if(std::string_view(argv[arg])=="--timeline-sound-off")timelineSoundOff=true;
   else if(std::string_view(argv[arg])=="--compare-volume-receiver"){timelineVolume=true;compareReceiver=true;}
   else if(std::string_view(argv[arg])=="--lead-frames" && arg+1<argc){leadFrames=argumentNumber(argv[++arg],256,"Invalid controller lead frames");if(!leadFrames)throw std::invalid_argument("Controller lead must be positive");}
   else if(std::string_view(argv[arg])=="--prepared")prepared=true;
   else if(std::string_view(argv[arg])=="--sustain")sustain=true;
   else if(std::string_view(argv[arg])=="--key" && arg+1<argc)key=argumentNumber(argv[++arg],127,"Invalid MIDI key");
   else if(std::string_view(argv[arg])=="--channel" && arg+1<argc)requestedChannel=argumentNumber(argv[++arg],15,"Invalid MIDI channel");
   else if(std::string_view(argv[arg])=="--initial-cc" && arg+2<argc){const auto cc=argumentNumber(argv[++arg],127,"Invalid initial controller");const auto value=argumentNumber(argv[++arg],127,"Invalid initial controller value");if(initialControllers.size()>=64)throw std::invalid_argument("Too many initial controllers");initialControllers.push_back({cc,value});}
   else throw std::invalid_argument("Unknown probe argument");
  }
  report["plugin"]=pathToUtf8(path);report["host"]=pathToUtf8(host);report["isolated"]=isolated;report["prepared"]=prepared;report["noteKey"]=key;report["controller"]=sustain?64:7;
  report["initialControllers"]=initialControllers;
  if(timeline || timelineVolume || timelineSoundOff){
   if(unsigned(timeline)+unsigned(timelineVolume)+unsigned(timelineSoundOff)>1)throw std::invalid_argument("Choose one project timeline mode");
   if(leadFrames!=256)throw std::invalid_argument("Lead frames apply to receiver probes, not project timelines");
   report["controller"]=timelineSoundOff?120:timelineVolume?7:64;report["blockFrames"]={1,73,256,97};
   report["scope"]="Actual document/audio-engine controller timeline, seek, loop, save/reopen and WAV acceptance; no hardware or plugin GUI acceptance";
   if(compareReceiver){report["diagnosticOnly"]=true;report["scope"]="Diagnostic comparison: independently authored CC7/note sequence through raw receiver and project engine; no seek/loop/save/WAV acceptance or compatibility pass";}
   if(prepared || sustain)throw std::invalid_argument("Timeline owns project preparation and sustain; do not combine --prepared/--sustain");
   if(timelineSoundOff && (requestedChannel || !initialControllers.empty()))throw std::invalid_argument("Sound-off project owns source channels 2/11 and initial controls");
   report["timeline"]=timelineSoundOff?probeSoundOffProject(host,path,pathFromUtf8(argv[3]),isolated,key):timelineVolume?probeVolumeTimeline(host,path,pathFromUtf8(argv[3]),isolated,key,requestedChannel.value_or(0),initialControllers,compareReceiver):probeControllerTimeline(host,path,pathFromUtf8(argv[3]),isolated,key,requestedChannel.value_or(0),initialControllers);report["ok"]=true;
   std::ofstream output(pathFromUtf8(argv[3]));if(!output)throw std::runtime_error("Cannot write timeline report");output<<report.dump(2)<<'\n';if(!output)throw std::runtime_error("Cannot finish timeline report");
   std::cout<<(compareReceiver?"CC_COMPARISON completed; inspect per-path response flags\n":"PASS project controller timeline\n");return 0;
  }
  auto create=[&](const std::string &state)->std::unique_ptr<IInstrument>{return isolated?makeRemotePlugin(host,path,48000,0,state):makePlugin(path,48000,0,state);};
  auto initial=create({});const auto caps=initial->midiCCCapabilities();const auto mapping=initial->midiParameterMap();
  report["initialParameterCount"]=initial->parameters().size();
  report["declaredControllers"]=nlohmann::json::array();unsigned count=0;
  for(unsigned channel=0;channel<16;++channel){nlohmann::json numbers=nlohmann::json::array();for(unsigned cc=0;cc<128;++cc)if(caps.supports(channel,cc)){numbers.push_back(cc);++count;}report["declaredControllers"].push_back({{"channel",channel},{"controllers",numbers}});}
  report["declaredControllerCount"]=count;report["noteChannelMask"]=initial->midiNoteChannelMask();report["hasParameterMapping"]=bool(mapping);
  report["invalidMessagesRejected"]=!initial->sendMidiCC({16,7,64}) && !initial->sendMidiCC({0,128,64}) && !initial->sendMidiCC({0,7,128});
  if(!report["invalidMessagesRejected"].get<bool>())throw std::runtime_error("Invalid CC accepted by adapter");
  report["unmappedMessageRejected"]=nullptr;
  bool checked=false;for(unsigned c=0;c<16 && !checked;++c)for(unsigned cc=0;cc<128 && !checked;++cc)if(!caps.supports(c,cc)){
   const bool rejected=!initial->sendMidiCC({c,cc,64});checked=true;
   report["unmappedMessageRejected"]=rejected;report["unmappedMessage"]={{"channel",c},{"controller",cc},{"value",64}};
   if(!rejected)throw std::runtime_error("Undeclared CC accepted by adapter");
  }
  const auto state=capturePluginState(*initial);report["initialStateBytes"]=state.size();
  auto restored=create(state);report["restoredCapabilitiesMatch"]=restored->midiCCCapabilities()==caps;
  report["restoredParameterCount"]=restored->parameters().size();
  if(!report["restoredCapabilitiesMatch"].get<bool>())throw std::runtime_error("State restoration changed CC capabilities");
  // Unsupported is a valid plugin limitation, never a positive response result.
  const unsigned controller=sustain?64:7;
  unsigned channel=16;for(unsigned c=0;c<16;++c)if((!requestedChannel || c==*requestedChannel) && caps.supports(c,controller) && (initial->midiNoteChannelMask()&(1u<<c))){channel=c;break;}
  report["processingMode"]="offline synchronous probe";report["controllerLeadFrames"]=leadFrames;
  report["volumeChannel"]=channel<16?nlohmann::json(channel):nlohmann::json(nullptr);
  if(channel<16){
   if(mapping)report["controllerParameterId"]=(*mapping)[channel][controller].id;
   std::array<double,2> rms{},released{},attack{};const char *scenes=sustain?"sustainScenes":"volumeScenes";report[scenes]=nlohmann::json::array();
   for(unsigned scene=0;scene<2;++scene){
    const unsigned value=sustain?(scene?127:0):(scene?0:127);
    std::unique_ptr<IInstrument> instrument;bool accepted=false;unsigned refreshes=0;
    if(prepared){
     std::vector<PluginPresetControl> controls;for(const auto &cc:initialControllers)controls.emplace_back(MidiCCMessage{channel,cc[0],cc[1]});controls.emplace_back(MidiCCMessage{channel,controller,value});
     PluginPresetPreparationJob job(path,48000,0,state,controls,1,isolated?host:std::filesystem::path{},512,{},PluginPresetPreparationJob::UnavailablePolicy::Fail,PluginPresetPreparationJob::ReceiverMode::PreserveControls,true);
     const auto deadline=std::chrono::steady_clock::now()+std::chrono::seconds(15);
     for(;;){
      job.pump();const auto status=job.status();
      if(status.phase==PluginPresetPreparationJob::Phase::Ready){
       const auto history=job.acceptedHistory();accepted=history.size()==controls.size() && std::all_of(history.begin(),history.end(),[](auto value){return value==1;});refreshes=status.metadataRefreshes;
       auto receiver=job.takeReceiver(1);if(!receiver)throw std::runtime_error("Prepared receiver ownership transfer failed");
       instrument=std::move(receiver->instrument);break;
      }
      if(status.phase!=PluginPresetPreparationJob::Phase::Running)throw std::runtime_error("Prepared receiver failed: "+status.error);
      if(std::chrono::steady_clock::now()>deadline){job.cancel();throw std::runtime_error("Prepared receiver timed out");}
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
     }
    }else{
     instrument=create(state);instrument->setOfflineRender(true);
     std::array<float,2> discarded{};for(const auto &cc:initialControllers){
      if(!instrument->sendMidiCC({channel,cc[0],cc[1]}))throw std::runtime_error("Initial controller rejected");
      instrument->render(discarded.data(),1);instrument->mainThreadTick();
      if(instrument->takeProcessingError() || instrument->takeRestartRequest())throw std::runtime_error("Initial controller requires preparation");
     }
     accepted=instrument->sendMidiCC({channel,controller,value});
    }
    instrument->setTransport(120,0,4,4,true,false,0,4);
    if(!accepted)throw std::runtime_error("Declared controller was rejected");
    std::array<float,512> audio{};
    instrument->setEventProjectFrame(0);instrument->render(audio.data(),leadFrames);instrument->mainThreadTick();
    if(instrument->takeProcessingError() || instrument->takeRestartRequest())throw std::runtime_error("Controller preparation failed or requested reconfiguration");
    const bool note=instrument->noteOnMidiChannel(1,440*std::exp2((double(key)-69)/12),.8,channel);
    double energy=0,peak=0,attackEnergy=0;unsigned samples=0,attackSamples=0;
    const unsigned blocks=sustain?416:192;
    for(unsigned block=0;block<blocks;++block){
     if(sustain && block==32)instrument->noteOff(1);
     instrument->setEventProjectFrame(leadFrames+block*256);instrument->render(audio.data(),256);instrument->mainThreadTick();
     if(instrument->takeProcessingError() || instrument->takeRestartRequest())throw std::runtime_error("Plugin processing failed or requested reconfiguration");
     for(float sample:audio){if(!std::isfinite(sample))throw std::runtime_error("Nonfinite plugin output");peak=std::max(peak,std::abs(double(sample)));if(block>=16 && block<32){attackEnergy+=double(sample)*sample;++attackSamples;}if(block>=(sustain?368u:16u)){energy+=double(sample)*sample;++samples;}}
    }
    if(!sustain)instrument->noteOff(1);
    else{
     if(!instrument->sendMidiCC({channel,64,0}))throw std::runtime_error("Pedal release rejected");
     double releaseEnergy=0;unsigned releaseSamples=0;
     for(unsigned block=0;block<384;++block){instrument->setEventProjectFrame(leadFrames+(blocks+block)*256);instrument->render(audio.data(),256);instrument->mainThreadTick();if(instrument->takeProcessingError() || instrument->takeRestartRequest())throw std::runtime_error("Pedal release processing failed");for(float sample:audio){if(!std::isfinite(sample))throw std::runtime_error("Nonfinite pedal release");if(block>=336){releaseEnergy+=double(sample)*sample;++releaseSamples;}}}
     released[scene]=std::sqrt(releaseEnergy/releaseSamples);
    }
    instrument->silence();rms[scene]=std::sqrt(energy/samples);attack[scene]=std::sqrt(attackEnergy/attackSamples);
    report[scenes].push_back({{"controller",controller},{"value",value},{"cc7",sustain?nlohmann::json(nullptr):nlohmann::json(value)},{"accepted",accepted},{"noteAccepted",note},{"rms",rms[scene]},{"attackRms",attack[scene]},{"releasedRms",released[scene]},{"peak",peak},{"frames",blocks*256},{"latencyFrames",instrument->latencyFrames()},{"preparedControlFrames",prepared?initialControllers.size()+1:0},{"metadataRefreshes",refreshes}});
   }
   report["audibleReference"]=sustain?(attack[0]>1e-8 && attack[1]>1e-8):rms[0]>1e-8;
   report["volumeResponseObserved"]=!sustain && rms[0]>1e-8 && rms[1]<rms[0]*.1;
   report["sustainResponseObserved"]=sustain && attack[0]>1e-8 && attack[1]>1e-8 && rms[1]>1e-8 && rms[0]<rms[1]*.1 && released[1]<rms[1]*.1;
   report["sustainResponseCriterion"]="Two seconds after Note Off: pedal-held RMS > 10x pedal-off RMS; subsequent pedal release reduces late RMS below 10%; both attacks audible";
   report["volumeResponseCriterion"]="CC7=0 RMS < 10% of CC7=127 RMS, fresh instances from same initial state; natural/random differences remain plugin-dependent";
  }else{report["volumeResponseObserved"]=false;report["volumeResponseNotTestedReason"]="No channel declares both CC7 delivery and explicit note input";}
  report["ok"]=true;
 }catch(const std::exception &e){report["error"]=e.what();}
 try{std::ofstream file(pathFromUtf8(argv[3]));if(!file)throw std::runtime_error("Cannot write report");file<<report.dump(2)<<'\n';}catch(const std::exception &e){std::cerr<<e.what()<<'\n';return 2;}
 std::cout<<"CC_PROBE ok="<<report["ok"]<<" controllers="<<report.value("declaredControllerCount",0u)<<" volumeResponseObserved="<<report.value("volumeResponseObserved",false)<<" sustainResponseObserved="<<report.value("sustainResponseObserved",false)<<'\n';
 return report["ok"].get<bool>()?0:1;
}
