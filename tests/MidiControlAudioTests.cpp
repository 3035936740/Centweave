// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "engine/MidiPlayback.h"
#include "instruments/sf2/Sf2Instrument.h"
#include "instruments/sampler/SampleAsset.h"
#include "project/Export.h"
#include "project/ProjectIO.h"
#include "project/MidiImport.h"
#include "analysis/Spectrum.h"
#include "core/Paths.h"
#include <algorithm>
#include <array>
#include <chrono>
#include <complex>
#include <iomanip>
#include <memory>
#include <numbers>
#include <span>
#include <iostream>
#include <fstream>
#include <thread>
using namespace cw;
void check(bool ok,const char *message){if(!ok)throw std::runtime_error(message);}
std::vector<float> audio(IInstrument &instrument,int frames=48000){std::vector<float> out(std::size_t(frames)*2);instrument.render(out.data(),frames);return out;}
double tone(const std::vector<float> &samples,double hz,int channel=0,int begin=12000,int count=24000){
    std::complex<double> sum{};for(int i=0;i<count;++i){const auto phase=-2*std::numbers::pi*hz*(begin+i)/48000;sum+=double(samples[2*(begin+i)+channel])*std::complex<double>(std::cos(phase),std::sin(phase));}return std::abs(sum)*2/count;
}
double rms(const std::vector<float> &samples,int begin,int count,int channel=0){double sum=0;for(int i=begin;i<begin+count;++i)sum+=double(samples[2*i+channel])*samples[2*i+channel];return std::sqrt(sum/count);}
double frequency(const std::vector<float> &samples){double first=0,last=0;int count=0;for(int i=6001;i<42000;++i){const double a=samples[2*i-2],b=samples[2*i];if(a<0 && b>=0){last=i-1-a/(b-a);if(!count)first=last;++count;}}check(count>20,"Not enough audible cycles");return 48000*(count-1)/(last-first);}
void pitch(const std::vector<float> &samples,double hz){const auto error=std::abs(1200*std::log2(frequency(samples)/hz));std::cout<<"pitch "<<hz<<" error "<<error<<" cents\n";check(error<.1,"Controller processing corrupted microtonal frequency");}
void cc(Sf2Instrument &instrument,MidiControlAddress address,unsigned controller,unsigned value){check(instrument.controlChange(address,controller,value),"Controller rejected");}
std::vector<float> render(AudioEngine &engine,int frames){std::vector<float> out(std::size_t(frames)*2);for(int at=0;at<frames;){const int size=std::min(frames-at,at%3==0?73:256);engine.process(out.data()+2*at,size);at+=size;}check(!engine.takePluginProcessingError(),"Controller playback reported processing error");return out;}
namespace {
constexpr unsigned pitchProbeRate=48000;
constexpr unsigned pitchWindow=32768;

std::vector<float> renderPitchProbe(AudioEngine &engine,unsigned frames,bool isolated){
    std::vector<float> pcm(std::size_t(frames)*2);
    for(unsigned at=0;at<frames;){
        const auto count=std::min(256u,frames-at);
        engine.mainThreadTick();
        engine.process(pcm.data()+2*at,count);
        if(engine.takePluginProcessingError())
            throw std::runtime_error("Plugin pitch render failed: "+engine.processingErrorReason());
        at+=count;
        // Give the isolated realtime worker its normal time to render each block.
        if(isolated)std::this_thread::sleep_for(std::chrono::duration<double>(double(count)/pitchProbeRate));
    }
    return pcm;
}

double measuredPitch(std::span<const float> pcm,unsigned start){
    SampleAsset window;
    window.sampleRate=pitchProbeRate;
    const auto samples=pcm.subspan(std::size_t(start)*2,pitchWindow*2);
    window.stereo.assign(samples.begin(),samples.end());
    SpectrumSettings settings;
    settings.fftSize=settings.hop=pitchWindow;
    settings.durationSeconds=double(pitchWindow)/pitchProbeRate;
    settings.maxWindows=1;
    settings.minimumHz=40;
    settings.maximumHz=18000;
    settings.thresholdDb=-70;
    const auto spectrum=analyzeSpectrum(window,settings);
    const auto strongest=std::ranges::max_element(spectrum.peaks,{},&SpectralPeak::db);
    check(strongest!=spectrum.peaks.end(),"Plugin pitch render has no audible spectral peak");
    // Pulse and wavetable patches can have a stronger upper partial.
    for(auto i=spectrum.peaks.begin();i!=strongest;++i){
        if(i->db<strongest->db-24)continue;
        const auto ratio=strongest->hz/i->hz;
        const auto partial=std::round(ratio);
        if(partial>=2 && partial<=16 && std::abs(1200*std::log2(ratio/partial))<2)return i->hz;
    }
    return strongest->hz;
}

bool reportPitchProbe(std::string_view stage,const std::array<double,2> &played,const std::array<double,2> &target){
    const auto firstError=1200*std::log2(played[0]/target[0]);
    const auto secondError=1200*std::log2(played[1]/target[1]);
    const auto interval=1200*std::log2(played[1]/played[0]);
    std::cout<<stage<<std::fixed<<std::setprecision(4)
             <<" C5+50="<<played[0]<<" Hz ("<<firstError<<" cents)"
             <<" Db5="<<played[1]<<" Hz ("<<secondError<<" cents)"
             <<" interval="<<interval<<" cents\n";
    constexpr double tolerance=2;
    return std::abs(firstError)<tolerance && std::abs(secondError)<tolerance && std::abs(interval-50)<tolerance;
}

void checkPluginPitches(const std::filesystem::path &plugin,const std::filesystem::path &output,
                        const std::filesystem::path &worker){
    auto extension=pathToUtf8(plugin.extension());
    for(auto &ch:extension)if(ch>='A' && ch<='Z')ch+=char('a'-'A');
    check(extension==".vst3" || extension==".clap","A VST3 or CLAP instrument is required");
    const bool isolated=!worker.empty();
    std::cout<<pathToUtf8(plugin)<<" isolated="<<isolated<<std::endl;
    std::filesystem::create_directories(output);
    const std::array target{standardHz(72.5),standardHz(73)};
    Document document;
    document.bpm=120;
    auto &source=document.channels.front();
    source.kind=extension.substr(1);
    source.asset=pathToUtf8(plugin);
    document.clips.front().length=Beat(8);
    auto &notes=document.patterns.front().notes;
    for(std::size_t i=0;i<target.size();++i){
        const auto pitch=Pitch{PitchBinding::AbsoluteHz,target[i]};
        notes.push_back({newId(),Beat(4*int(i)),Beat(3),pitch,.8,source.id});
    }
    const auto project=output/(newId()+"-plugin-pitch.cwv");
    saveProject(document,project);
    auto reopened=loadProject(project);
    check(reopened==document,"Saved project changed the microtonal notes");
    const auto plan=compilePlayback(reopened,pitchProbeRate);
    std::size_t playedCount=0;
    for(const auto &event:plan.events)if(event.on){
        check(playedCount<target.size() && std::abs(event.hz-target[playedCount])<1e-9,
              "Playback scheduling changed the microtonal pitch before processing");
        ++playedCount;
    }
    check(playedCount==target.size(),"Playback did not schedule both microtonal notes");

    auto engine=std::make_unique<AudioEngine>();
    constexpr unsigned settling=pitchProbeRate/8;
    engine->prepare(reopened,output,pitchProbeRate,false,worker);
    engine->setLoop(false);
    engine->seek(0);
    auto latency=engine->latencyFrames();
    const auto pcm=renderPitchProbe(*engine,2*pitchProbeRate+settling+pitchWindow+latency,isolated);
    const std::array playback{measuredPitch(pcm,settling+latency),measuredPitch(pcm,2*pitchProbeRate+settling+latency)};
    const bool playbackOk=reportPitchProbe("project playback",playback,target);

    engine->releasePrepared();
    reopened.patterns.front().notes.clear();
    engine->prepare(reopened,output,pitchProbeRate,false,worker);
    engine->setLoop(false);
    engine->setAuditionOnly(true);
    latency=engine->latencyFrames();
    std::array<double,2> audition{};
    for(std::size_t i=0;i<target.size();++i){
        const auto id=(std::uint64_t(1)<<63)+i+1;
        check(engine->previewNote(id,0,target[i],.8,true),"Could not queue the keyboard audition");
        const auto preview=renderPitchProbe(*engine,settling+pitchWindow+latency,isolated);
        audition[i]=measuredPitch(preview,settling+latency);
        check(engine->previewNote(id,0,target[i],0,false),"Could not release the keyboard audition");
        (void)renderPitchProbe(*engine,pitchProbeRate/2,isolated);
    }
    const bool auditionOk=reportPitchProbe("keyboard audition",audition,target);
    check(playbackOk && auditionOk,"Plugin PCM did not preserve both target frequencies and their 50-cent interval");
}
}
static void checkSmfAudio(const std::filesystem::path &sine,const std::filesystem::path &out){
    // Format 1, 96 ticks/beat. The conductor has all CCs and bend data.
    const auto path=out/("cross-track-"+newId()+".mid");
    const std::vector<unsigned char> state{
        0,0xb0,7,110,0,10,64,0,11,127,
        0x81,0x40,0xb0,101,0,0,100,0,0,6,2,0,0xe0,0,80,
        96,0xe0,0,64,0,0xb0,10,0,96,10,127,
        96,7,0,96,7,110,0,11,0,96,11,127,0,10,64,0,64,127,
        0x81,0x40,64,0,0,0xff,0x2f,0};
    const std::vector<unsigned char> keys{
        0,0x90,69,30,96,69,0,0,69,110,96,69,0,0,69,110,
        0x84,0x40,0x80,69,51,0,0xff,0x2f,0};
    std::ofstream file(path,std::ios::binary);
    file.write("MThd\0\0\0\6\0\1\0\2\0\x60",14);
    for(const auto *track:{&state,&keys}){
        file.write("MTrk\0\0\0",7);
        file.put(char(track->size()));
        file.write(reinterpret_cast<const char *>(track->data()),track->size());
    }
    file.close();
    const auto midi=readMidiFile(path);
    std::array<bool,16> enabled{};
    enabled[0]=true;
    const auto lanes=midi_import::lanes(midi,0,enabled,false,true);
    check(lanes.size()==1 && lanes.front().track==1,"Control-only track created a silent instrument");
    Document score;
    score.bpm=120;
    score.clips[0].length=Beat(10);
    score.channels[0].asset=pathToUtf8(std::filesystem::absolute(sine));
    auto &part=score.patterns[0];
    std::uint64_t order=0;
    midi_import::appendLane(part,lanes.front(),midi.division,score.channels[0].id,0,order);
    midi_import::sortEvents(part);
    check(part.notes.size()==3 && part.notes[0].velocity==30./127 && part.notes[1].velocity==110./127,
          "Running status or imported velocity changed");
    const auto saved=out/("cross-track-"+newId()+".cwv");
    saveProject(score,saved);
    const auto reopened=loadProject(saved);
    check(reopened.patterns==score.patterns,"SMF controls or release data changed after save");
    auto vst2=reopened;
    vst2.channels[0].kind="vst2";
    vst2.channels[0].asset="test.dll";
    check(!compilePlayback(vst2,48000).pluginProgramReceivers.empty(),
          "VST2 CC playback requires a receiver with replayable history");
    auto engine=std::make_unique<AudioEngine>();
    engine->prepare(reopened,sine,48000,false);
    engine->setLoop(false);
    const auto audio=render(*engine,240000);
    const auto level=[&](int beat,int channel=0){return rms(audio,beat*24000+7000,12000,channel);};
    check(level(0)>1.e-6 && level(1)>2*level(0),"Imported SF2 velocities sound identical or silent");
    check(tone(audio,440*std::exp2(50./1200),0,55000,12000)>10*tone(audio,440,0,55000,12000),
          "Imported bend did not produce a 50-cent offset");
    check(level(3)>50*level(3,1) && level(4,1)>50*level(4),"Cross-track CC10 missing");
    // FluidSynth has a finite attenuation floor. Check at least 90 dB of
    // attenuation relative to the same voice before each controller mute.
    const auto floor=level(4,1)*std::pow(10.,-90./20);
    check(level(5,1)<floor && level(6,1)<floor && level(7)>.001,"CC7 or CC11 mute/restore failed");
    check(level(8)>.001 && level(9)<.001,"Cross-track CC64 hold or release failed");
    const auto wav=out/("cross-track-"+newId()+".wav");
    exportWav(reopened,sine,wav,48000,nullptr,0,WavEncoding::Float32);
    const auto rendered=SampleAsset::load(wav);
    const auto delay=std::size_t(engine->latencyFrames())*2;
    check(rendered.stereo.size()==audio.size(),"Imported MIDI WAV duration changed");
    double delta=0;
    for(std::size_t i=0;i+delay<audio.size();++i)
        delta=std::max(delta,std::abs(double(audio[i+delay])-rendered.stereo[i]));
    std::cout<<"SMF velocity RMS "<<level(0)<<" / "<<level(1)<<", live vs WAV max "<<delta<<'\n';
    check(delta<1e-6,"Imported MIDI playback differs from WAV");
}
int main(int argc,char **argv){try{
    if(argc>=2 && std::string_view(argv[1])=="--plugin-pitch"){
        check(argc==4 || argc==5,"Expected --plugin-pitch PLUGIN OUTPUT_DIRECTORY [WORKER_EXE]");
        const auto absolute=[](const char *path){return std::filesystem::absolute(pathFromUtf8(path));};
        checkPluginPitches(absolute(argv[2]),absolute(argv[3]),argc==5?absolute(argv[4]):std::filesystem::path{});
        return 0;
    }
    check(argc==3,"Fixture and output directory required");const auto sine=std::filesystem::path(argv[1]),output=std::filesystem::path(argv[2]);std::filesystem::create_directories(output);
    checkSmfAudio(sine,output);
    const MidiControlAddress a{101,0},b{101,1},other{102,0};
    {Sf2Instrument s(sine,48000);check(s.noteOnWithMidi(1,431,.8,a) && s.noteOnWithMidi(2,445,.8,b),"Note allocation failed");cc(s,a,7,0);auto out=audio(s);check(tone(out,445)>.005 && tone(out,431)<tone(out,445)*.03,"CC crossed original MIDI channels");cc(s,b,11,0);const auto silent=rms(audio(s),12000,24000);std::cout<<"Expression-zero RMS "<<silent<<" normal "<<rms(out,12000,24000)<<'\n';check(silent<rms(out,12000,24000)*std::pow(10.,-85./20),"Expression attenuation less than 85 dB");cc(s,b,121,0);pitch(audio(s),445);}
    {Sf2Instrument s(sine,48000);cc(s,a,10,0);check(s.noteOnWithMidi(1,431.123456,.8,a),"Pan note failed");auto out=audio(s);check(rms(out,12000,24000,0)>100*rms(out,12000,24000,1),"Pan left not applied before Note On");cc(s,a,10,127);out=audio(s);check(rms(out,12000,24000,1)>100*rms(out,12000,24000,0),"Pan right not applied to active voice");cc(s,a,10,64);cc(s,a,121,0);pitch(audio(s),431.123456);}
    {Sf2Instrument s(sine,48000);cc(s,a,101,0);cc(s,a,100,1);cc(s,a,38,0);cc(s,a,6,80);check(s.noteOnWithMidi(1,431,.8,a),"RPN note failed");pitch(audio(s),431*std::exp2(25./1200));cc(s,a,121,0);pitch(audio(s),431);s.setPitch(1,564.707394928);pitch(audio(s),564.707394928);}
    {Sf2Instrument s(sine,48000);cc(s,a,101,0);const auto before=s.midiControlState(a);
        for(unsigned rpn:{3u,4u}){check(!s.controlChange(a,100,rpn),"Allocating tuning RPN accepted");check(s.midiControlState(a)==before,"Rejected RPN changed controller state");check(s.takeProcessingError(),"Rejected RPN did not report failure");}
        cc(s,a,101,127);cc(s,a,100,3);const auto reverse=s.midiControlState(a);check(!s.controlChange(a,101,0),"LSB-first tuning RPN accepted");check(s.midiControlState(a)==reverse,"Rejected LSB-first RPN changed state");
        cc(s,a,100,1);cc(s,a,101,0);cc(s,a,38,0);cc(s,a,6,80);check(s.noteOnWithMidi(1,431,.8,a),"RPN recovery failed");pitch(audio(s),431*std::exp2(25./1200));}
    {Sf2Instrument source(sine,48000),restored(sine,48000);
        for(auto [number,value]:std::vector<std::pair<unsigned,unsigned>>{{7,91},{10,33},{1,0},{74,69},{101,0},{100,1},{38,0},{6,72},{99,120},{98,GEN_FILTERFC},{38,0},{6,65},{101,0},{100,5},{38,32},{6,1}})cc(source,a,number,value);
        const auto state=source.midiControlState(a);check(restored.restoreMidiControlState(other,state),"State restore failed");
        check(source.noteOnWithMidi(1,431,.8,a) && restored.noteOnWithMidi(1,431,.8,other),"State note failed");
        auto left=audio(source),right=audio(restored);double delta=0;for(std::size_t i=0;i<left.size();++i)delta=std::max(delta,std::abs(double(left[i])-right[i]));std::cout<<"RPN/NRPN snapshot waveform delta "<<delta<<'\n';check(delta<1e-7,"Ordered RPN/NRPN state was lost on new voice or restore");
    }
    {Sf2Instrument plain(sine,48000),modulated(sine,48000);cc(modulated,a,1,127);check(plain.noteOnWithMidi(1,431,.8,a) && modulated.noteOnWithMidi(1,431,.8,a),"Modulation notes failed");
        const auto dry=audio(plain),wet=audio(modulated);double error=0,energy=0;for(std::size_t i=24000;i<72000;++i){error+=std::pow(double(dry[i])-wet[i],2);energy+=double(dry[i])*dry[i];}std::cout<<"CC1 relative waveform change "<<std::sqrt(error/energy)<<'\n';check(error>energy*.01,"Mod wheel did not reach SoundFont modulation");}
    {Sf2Instrument s(sine,48000);check(s.noteOnWithMidi(1,431,.8,a),"Sustain note failed");cc(s,a,64,127);s.noteOff(1);check(tone(audio(s),431)>.005,"Sustain did not retain released note");cc(s,a,64,0);check(rms(audio(s),12000,24000)<1e-7,"Sustain release stuck");}
    {Sf2Instrument s(sine,48000);check(s.noteOnWithMidi(1,431,.8,a),"Sostenuto note failed");cc(s,a,66,127);check(s.noteOnWithMidi(2,445,.8,a),"Later sostenuto note failed");s.noteOff(1);s.noteOff(2);auto out=audio(s);check(tone(out,431)>.005 && tone(out,445)<tone(out,431)*.03,"Sostenuto captured a note played after the pedal");s.endMidiControls(a);check(rms(audio(s),12000,24000)<1e-7,"Clip end did not release held pedals");cc(s,other,7,100);check(s.noteOnWithMidi(3,445,.8,other),"Reused channel failed");pitch(audio(s),445);}
    for(unsigned releasedPedal:{64u,66u}){Sf2Instrument s(sine,48000);check(s.noteOnWithMidi(1,431,.8,a),"Mixed-pedal note failed");cc(s,a,66,127);cc(s,a,64,127);s.noteOff(1);cc(s,a,releasedPedal,0);check(tone(audio(s),431)>.005,"Releasing one pedal cut a note held by the other pedal");cc(s,a,releasedPedal==64?66:64,0);check(rms(audio(s),12000,24000)<1e-7,"Both pedals released but note stuck");}
    {Sf2Instrument s(sine,48000);check(s.noteOnWithMidi(1,431,.8,a),"Repeated pedal note failed");cc(s,a,66,127);s.noteOff(1);check(s.noteOnWithMidi(2,445,.8,a),"Later repeated pedal note failed");cc(s,a,66,127);s.noteOff(2);auto out=audio(s);check(tone(out,431)>.005 && tone(out,445)<tone(out,431)*.03,"Repeated sostenuto On lost original or captured later note");cc(s,a,121,0);check(rms(audio(s),12000,24000)<1e-7,"Reset controllers retained pedal-held voice");}
    {Sf2Instrument s(sine,48000);check(s.noteOnWithMidi(1,431,.8,a),"Pedal CC123 note failed");cc(s,a,64,127);cc(s,a,123,0);check(tone(audio(s),431)>.005,"All Notes Off bypassed sustain hold");cc(s,a,64,0);check(rms(audio(s),12000,24000)<1e-7,"All Notes Off hold failed to release");}
    {Sf2Instrument plain(sine,48000),expressive(sine,48000);for(auto *s:{&plain,&expressive}){cc(*s,a,10,0);cc(*s,b,10,127);check(s->noteOnWithMidi(1,431,.8,a) && s->noteOnWithMidi(2,445,.8,b),"Expression notes failed");}
        check(expressive.setPressure(1,1),"Per-note pressure not supported");check(!expressive.setPressure(1,2) && !expressive.setBrightness(1,-1),"Invalid expression accepted");
        auto dry=audio(plain),wet=audio(expressive);double left=0,right=0;for(std::size_t i=12000;i<36000;++i){left+=std::pow(double(dry[2*i])-wet[2*i],2);right=std::max(right,std::abs(double(dry[2*i+1])-wet[2*i+1]));}check(left>1e-5 && right<1e-7,"Per-note pressure missing or leaked to another voice");
        check(expressive.setBrightness(1,0),"Per-note brightness not supported");check(!expressive.setBrightness(999,1),"Unknown expression voice accepted");}
    {Sf2Instrument s(sine,48000);cc(s,a,7,0);cc(s,other,7,100);check(s.noteOnWithMidi(1,431,.8,a) && s.noteOnWithMidi(2,445,.8,other),"Context notes failed");auto out=audio(s);check(tone(out,445)>.005 && tone(out,431)<tone(out,445)*.03,"Overlapping clips shared controller state");cc(s,other,120,0);check(rms(audio(s),12000,24000)<1e-5,"All sound off failed");check(!s.controlChange(a,124,0),"Unsafe Omni mode accepted");}
    {Sf2Instrument s(sine,48000);for(unsigned i=0;i<128;++i)check(s.beginMidiControls({i+1,0}),"Preallocated context failed");check(!s.beginMidiControls({1000,0}),"Controller pool overflow accepted");s.endMidiControls({1,0});check(s.beginMidiControls({1000,0}),"Ended context not reusable");s.clearMidiControls();}
    auto base=demoDocument();base.bpm=120;base.tempo.clear();base.channels[0].asset=pathToUtf8(std::filesystem::absolute(sine));base.patterns[0].notes={{newId(),Beat(0),Beat(4),Pitch{PitchBinding::AbsoluteHz,431},.8,base.channels[0].id}};base.clips[0].start=Beat(0);base.clips[0].length=Beat(4);base.loopRange=false;
    auto add=[&](Document &d,double at,unsigned controller,unsigned value,unsigned channel=0){d.patterns[0].midiControls.push_back({newId(),Beat::fromDouble(at),d.channels[0].id,channel,controller,value,false});};
    for(unsigned rpn:{3u,4u}){auto d=base;add(d,1,101,0);add(d,1,100,rpn);add(d,1,6,1);bool rejected=false;try{AudioEngine engine;engine.prepare(d,sine,48000,true);}catch(const std::exception &){rejected=true;}check(rejected,"Future unsafe tuning RPN not rejected before playback");}
    {auto d=base;add(d,0,7,0);add(d,.5,7,100);add(d,2,11,0);AudioEngine engine;engine.prepare(d,sine,48000,true);auto out=render(engine,96000);check(rms(out,3000,6000)<1e-5 && rms(out,18000,12000)>.001 && rms(out,60000,12000)<1e-5,"Scheduled CC did not change actual audio at the requested beat");
        const auto wav=output/"controllers.wav";std::error_code ignored;std::filesystem::remove(wav,ignored);exportWav(d,sine,wav,48000,nullptr,0,WavEncoding::Float32);auto saved=SampleAsset::load(wav);check(saved.frames()>=96000,"Controller WAV truncated");
        double delta=0;const auto delay=std::size_t(engine.latencyFrames())*2;for(std::size_t i=0;i+delay<out.size();++i)delta=std::max(delta,std::abs(double(out[i+delay])-saved.stereo[i]));std::cout<<"Controller WAV versus variable audio blocks delta "<<delta<<'\n';check(delta<=1e-6,"CC WAV differs from the same engine with varying callback sizes");
        std::cout<<"scheduled output audible RMS "<<rms(out,18000,12000)<<'\n';
        auto snapshot=d;auto context=engine.playbackCompileContext();context.midi.reset();check(compatiblePlaybackDocuments(d,snapshot) && !compilePlaybackChange(d,snapshot,context),"Unprepared hot controller snapshot accepted");
    }
    {auto d=base;d.clips[0].sourceOffset=Beat(1);d.clips[0].length=Beat(1);d.clips[0].repeat=true;d.clips[0].loopLength=Beat(1,2);add(d,0,11,0);add(d,.5,11,127);add(d,1.25,11,0);AudioEngine engine;engine.prepare(d,sine,48000,true);auto out=render(engine,24000);check(rms(out,1000,3000)>.001 && rms(out,8000,3000)<1e-5 && rms(out,14000,3000)>.001 && rms(out,20000,3000)<1e-5,"Clip crop/repeat failed to chase controller prefix");}
    {auto d=base;d.patterns[0].notes[0].duration=Beat(1,4);add(d,0,64,127);add(d,3,64,0);AudioEngine engine;engine.prepare(d,sine,48000,true);engine.seek(24000);check(rms(render(engine,24000),3000,12000)>.001,"Seek failed to restore a sustain-held note after its Note Off");engine.seek(80000);check(rms(render(engine,16000),3000,12000)<1e-7,"Seek revived a note after sustain release");
        d.loopRange=true;d.loopStart=Beat(1);d.loopEnd=Beat(2);AudioEngine loop;loop.prepare(d,sine,48000,true);loop.setLoop(true);loop.seek(24000);auto out=render(loop,72000);for(int offset:{3000,27000,51000})check(rms(out,offset,12000)>.001,"Loop lost pre-loop sustain state or held voice");
    }
    {auto d=base;d.patterns[0].notes[0].duration=Beat(1,4);add(d,0,11,127);add(d,.125,66,127);add(d,3,66,0);AudioEngine engine;engine.prepare(d,sine,48000,true);engine.seek(24000);check(rms(render(engine,24000),3000,12000)>.001,"Seek failed to restore sostenuto capture order");engine.seek(80000);check(rms(render(engine,16000),3000,12000)<1e-7,"Sostenuto chase retained released note");}
    {auto d=base;d.patterns[0].notes[0].duration=Beat(1,4);add(d,.125,66,127);add(d,.5,66,127);add(d,3,66,0);AudioEngine engine;engine.prepare(d,sine,48000,true);engine.seek(24000);check(rms(render(engine,24000),3000,12000)>.001,"Repeated pedal On removed a chased sostenuto note");}
    {auto d=base;d.patterns[0].notes[0].duration=Beat(1,4);add(d,.0625,66,127);add(d,.125,64,127);add(d,.5,66,0);add(d,3,64,0);AudioEngine direct,chased;direct.prepare(d,sine,48000,true);chased.prepare(d,sine,48000,true);auto normal=render(direct,48000);chased.seek(24000);check(rms(normal,27000,12000)>.001 && rms(render(chased,24000),3000,12000)>.001,"Mixed pedal playback and seek disagree");}
    for(bool sostenuto:{false,true}){auto d=base;d.patterns[0].notes[0].duration=sostenuto?Beat(2):Beat(1,4);d.clips[0].sourceOffset=sostenuto?Beat(3,2):Beat(1);d.clips[0].length=Beat(3);add(d,sostenuto?1:0,sostenuto?66:64,127);add(d,3,sostenuto?66:64,0);AudioEngine engine;engine.prepare(d,sine,48000,true);auto out=render(engine,72000);check(rms(out,18000,12000)>.001,"Cropped clip lost pre-crop pedal capture or held voice");check(rms(out,57000,12000)<1e-7,"Cropped clip did not release at source pedal Off");}
    {auto d=base;auto second=d.patterns[0];second.id=newId();second.notes[0].id=newId();second.notes[0].pitch.value=445;
        second.midiControls.push_back({newId(),Beat(0),d.channels[0].id,0,7,100,false});add(d,0,7,0);d.patterns.push_back(second);
        auto clip=d.clips[0];clip.id=newId();clip.patternId=second.id;d.clips.push_back(clip);AudioEngine engine;engine.prepare(d,sine,48000,true);auto out=render(engine,48000);check(tone(out,445)>.005 && tone(out,431)<tone(out,445)*.03,"Scheduled overlapping Clips shared a controller context");
    }
    {auto d=base;add(d,.5,123,0);AudioEngine engine;engine.prepare(d,sine,48000,true);engine.seek(24000);check(rms(render(engine,24000),3000,12000)<1e-7,"All Notes Off chase revived a source note whose written duration extends past CC123");}
    std::cout<<"PASS SF2 MIDI controllers: source/Clip isolation, RPN/NRPN, reset pitch, sustain/sostenuto, slots, scheduled audio, WAV, crop, repeats and seek/loop chase\n";return 0;
}catch(const std::exception &e){std::cerr<<e.what()<<'\n';return 1;}}
