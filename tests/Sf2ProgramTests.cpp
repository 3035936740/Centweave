// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "instruments/sf2/Sf2Instrument.h"
#include "core/Paths.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <fstream>
#include <iostream>
#include <nlohmann/json.hpp>
using namespace cw;
static void check(bool value,const char *message){if(!value)throw std::runtime_error(message);}
static std::vector<float> render(Sf2Instrument &s,int frames=48000){std::vector<float> data(std::size_t(frames)*2);s.render(data.data(),frames);return data;}
static double difference(const std::vector<float> &a,const std::vector<float> &b){check(a.size()==b.size(),"Reference length mismatch");double peak=0;for(std::size_t i=0;i<a.size();++i)peak=std::max(peak,std::abs(double(a[i])-b[i]));return peak;}
static void bank(Sf2Instrument &s,MidiControlAddress address,unsigned value){check(s.controlChange(address,0,value>>7) && s.controlChange(address,32,value&127),"Bank select rejected");}
static void note(Sf2Instrument &s,std::uint64_t id,double hz,MidiControlAddress address){check(s.noteOnWithMidi(id,hz,.7,address),"Program-selected note rejected");}
static void pitch(const std::vector<float> &samples,double target){double first=0,last=0;unsigned count=0;for(unsigned i=6001;i<42000;++i){const double a=samples[2*i-2],b=samples[2*i];if(a<0 && b>=0){last=i-1-a/(b-a);if(!count)first=last;++count;}}check(count>20,"Selected preset silent");const double measured=48000*(count-1)/(last-first);check(std::abs(1200*std::log2(measured/target))<=.1,"Program change damaged continuous Hz");}
int main(int argc,char **argv){try{
    check(argc==3,"fixture and output directory required");const auto fixture=pathFromUtf8(argv[1]),output=pathFromUtf8(argv[2]);std::filesystem::create_directories(output);
    const std::array<std::pair<int,int>,4> choices{{{0,0},{0,1},{128,1},{2,3}}};
    double peak=0;unsigned comparisons=0;
    for(unsigned channel=0;channel<16;++channel)for(const auto &[selectedBank,program]:choices)for(double hz:{431.,564.707394928}){
        Sf2Instrument source(fixture,48000);check(source.supportsMidiProgramChange(),"SF2 capability missing");const MidiControlAddress address{99,channel};bank(source,address,unsigned(selectedBank));check(source.programChange(address,unsigned(program)),"Available program rejected");note(source,1,hz,address);
        Sf2Instrument reference(fixture,48000,selectedBank,program);note(reference,1,hz,{});const auto actual=render(source),expected=render(reference);const auto delta=difference(actual,expected);if(delta>=1e-5)std::cerr<<"channel="<<channel<<" bank="<<selectedBank<<" program="<<program<<" hz="<<hz<<" sampleDelta="<<delta<<" actual0="<<actual[20000]<<" reference0="<<expected[20000]<<'\n';peak=std::max(peak,delta);check(peak<1e-5,"Source-channel program differs from constructor-selected audio");pitch(actual,hz);++comparisons;
    }
    {
        // Changing a controller's program changes future notes, not held voices.
        Sf2Instrument actual(fixture,48000),old(fixture,48000),fresh(fixture,48000,0,1);const MidiControlAddress address{7,3};note(actual,10,431,address);note(old,10,431,{});render(actual,4096);render(old,4096);check(actual.programChange(address,1),"Live program rejected");note(actual,11,445,address);note(fresh,11,445,{});auto expected=render(old);const auto added=render(fresh);for(std::size_t i=0;i<expected.size();++i)expected[i]+=added[i];check(difference(render(actual),expected)<1e-5 && actual.isNoteHeld(10),"Program change altered or stopped an existing voice");
    }
    {
        Sf2Instrument actual(fixture,48000),quiet(fixture,48000,0,1),normal(fixture,48000);const MidiControlAddress a{12,0},b{13,0};check(actual.programChange(a,1),"Context program rejected");note(actual,20,431,a);note(actual,21,445,b);note(quiet,20,431,{});note(normal,21,445,{});auto expected=render(quiet);const auto added=render(normal);for(std::size_t i=0;i<expected.size();++i)expected[i]+=added[i];check(difference(render(actual),expected)<1e-5,"Overlapping contexts with same MIDI source shared a program");
    }
    {
        // Pending bank is distinct from the bank of the sounding preset.
        Sf2Instrument original(fixture,48000),restored(fixture,48000),normal(fixture,48000),quiet(fixture,48000,128,1);const MidiControlAddress a{21,5},b{22,5};bank(original,a,128);const auto state=original.midiControlState(a);check(restored.restoreMidiControlState(b,state),"Preset/pending-bank snapshot rejected");note(restored,30,431,b);note(normal,30,431,{});check(difference(render(restored),render(normal))<1e-5,"Pending bank changed current preset on restore");Sf2Instrument pendingProbe(fixture,48000);check(pendingProbe.restoreMidiControlState(b,state),"Pending-bank probe restore failed");check(pendingProbe.programChange(b,1),"Restored pending bank lost");note(pendingProbe,31,431,b);note(quiet,31,431,{});check(difference(render(pendingProbe),render(quiet))<1e-5,"Restored bank MSB/LSB did not select bank 128");
        const auto selected=pendingProbe.midiControlState(b);Sf2Instrument copy(fixture,48000);check(copy.restoreMidiControlState(a,selected),"Selected preset snapshot failed");note(copy,32,431,a);Sf2Instrument expected(fixture,48000,128,1);note(expected,32,431,{});check(difference(render(copy),render(expected))<1e-5,"Selected preset not restored");
    }
    {
        Sf2Instrument actual(fixture,48000),normal(fixture,48000);const MidiControlAddress a{31,2};check(actual.programChange(a,1),"Program setup failed");note(actual,40,431,a);const auto before=actual.midiControlState(a);
        for(auto offset:{0u,4u,5u,7u,8u,9u,11u}){auto invalid=before;invalid[offset]=255;check(!actual.restoreMidiControlState(a,invalid) && actual.isNoteHeld(40),"Invalid program snapshot destroyed active context");check(actual.midiControlState(a)==before && actual.takeProcessingError(),"Rejected snapshot mutated state or lost diagnostic");}
        check(!actual.programChange(a,128) && !actual.programChange({0,16},0),"Out-of-range program accepted");check(actual.midiControlState(a)==before && actual.takeProcessingError(),"Invalid program changed state");
        bank(actual,a,5);const auto pending=actual.midiControlState(a);check(!actual.programChange(a,1) && actual.midiControlState(a)==pending && actual.takeProcessingError(),"Missing bank silently fell back to piano");
        Sf2Instrument reused(fixture,48000);check(reused.programChange(a,1),"Reuse setup failed");bank(reused,a,5);reused.endMidiControls(a);check(reused.beginMidiControls(a),"Context reuse failed");note(reused,41,431,a);note(normal,41,431,{});check(difference(render(reused),render(normal))<1e-5,"Reused context retained previous preset or bank");
    }
    {
        Sf2Instrument actual(fixture,48000,128,1),expected(fixture,48000,128,1);const MidiControlAddress a{41,7};bank(actual,a,0);check(actual.programChange(a,0),"Alternate constructor preset setup failed");actual.endMidiControls(a);note(actual,50,431,a);note(expected,50,431,{});check(difference(render(actual),render(expected))<1e-5,"New context ignored project default bank/program");
    }
    nlohmann::json report={{"matrixAudioComparisons",comparisons},{"maximumSampleDifference",peak},{"pitchToleranceCents",.1},{"heldVoicesUnchanged",true},{"sourceAndContextIsolation",true},{"activePresetAndPendingBankRestored",true},{"invalidSnapshotsNondestructive",true},{"missingPresetFallbackRejected",true},{"projectDefaultRestoredOnContextReuse",true},{"guiRecordingAndExportTestedHere",false}};
    std::ofstream(output/"program-audio.json")<<report.dump(2)<<'\n';std::cout<<report.dump(2)<<"\nPASS SF2 program-selection audio and pointer-free state; GUI/record/export coverage lives in separate pipeline/UI tests\n";return 0;
}catch(const std::exception &e){std::cerr<<e.what()<<'\n';return 1;}}
