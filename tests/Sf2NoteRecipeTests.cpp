// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "instruments/sf2/Sf2Instrument.h"
#include "core/Paths.h"
#include "../tools/RealtimeAllocationTrace.h"
#include <array>
#include <cmath>
#include <iostream>
#include <stdexcept>
namespace {
void check(bool ok,const char *text){if(!ok)throw std::runtime_error(text);}
void bank(cw::Sf2Instrument &s,cw::MidiControlAddress a,unsigned b,unsigned p){
    check(s.controlChange(a,0,b>>7) && s.controlChange(a,32,b&127) && s.programChange(a,p),"Recipe program setup failed");
}
}
int main(int argc,char **argv){try{
    check(argc==2,"Expected program SF2");unsigned cases=0;
    for(unsigned rate:{44100u,48000u,96000u})for(bool explicitPreset:{false,true}){
        cw::Sf2Instrument s(cw::pathFromUtf8(argv[1]),rate);
        const cw::MidiControlAddress address{41,3};bank(s,address,128,1);
        const cw::PlaybackVoiceIdentity firstIdentity{15,2,-64,.75,true};
        if(explicitPreset)check(s.startMidiNoteWithProgram(100,431,.81,{},address,{2,3}),"Explicit recipe note failed");
        else check(s.noteOnWithMidi(100,431,.81,address),"Recipe note failed");
        s.bindPlaybackVoice(100,firstIdentity);std::array<float,128> audio{};s.render(audio.data(),64);
        s.setPitch(100,600);bank(s,address,0,0);
        cw::Sf2NoteRecipe recipe;
        cw::probe::Allocations allocations;cw::probe::enter(&allocations);
        const auto captured=s.captureNoteRecipe(100,0,recipe);cw::probe::leave();
        check(captured && !allocations.allocations && !allocations.deallocations,"Recipe capture failed or allocated");
        check(recipe.id==100 && recipe.instance && recipe.key==69 && recipe.velocity==103 && recipe.hz==600,"Recipe lost original key/velocity or current pitch");
        check(recipe.bank==(explicitPreset?2:128) && recipe.preset==(explicitPreset?3:1),"Recipe used current preset instead of onset preset");
        check(recipe.playback==firstIdentity && recipe.midi==address && !recipe.releasing && !recipe.noteOffSent,"Recipe lost playback identity/gate");
        const auto firstInstance=recipe.instance;
        check(s.controlChange(address,64,127),"Recipe sustain failed");s.noteOff(100);
        check(s.captureNoteRecipe(100,firstInstance,recipe) && recipe.releasing && !recipe.noteOffSent,"Recipe lost pedal-held key-off");
        check(s.noteOnWithMidi(100,523,.4,address),"Recipe repeated ID failed");
        const cw::PlaybackVoiceIdentity nextIdentity{15,3,960,.75,true};s.bindPlaybackVoice(100,nextIdentity);s.render(audio.data(),64);
        recipe.id=777;check(!s.captureNoteRecipe(100,0,recipe) && recipe.id==777,"Ambiguous ID accepted or changed output");
        check(s.captureNoteRecipe(100,firstInstance,recipe) && recipe.playback==firstIdentity && recipe.key==69 && recipe.hz==600,"Exact old instance was replaced by loop occurrence");
        std::array<cw::PlaybackVoiceRef,128> voices{};const auto count=s.playbackVoices(voices);std::uint64_t nextInstance=0;
        for(std::size_t i=0;i<count;++i)if(voices[i].playback==nextIdentity)nextInstance=voices[i].instance;
        check(nextInstance && nextInstance!=firstInstance,"Loop instance missing from physical registry");
        check(s.captureNoteRecipe(100,nextInstance,recipe) && recipe.key==72 && recipe.velocity==51 && recipe.bank==0 && recipe.preset==0 && recipe.playback==nextIdentity,"New instance recipe incorrect");
        check(s.controlChange(address,64,0),"Recipe sustain release failed");
        check(s.captureNoteRecipe(100,firstInstance,recipe) && recipe.noteOffSent,"Recipe lost native release state");
        recipe.id=777;check(!s.captureNoteRecipe(0,0,recipe) && !s.captureNoteRecipe(100,UINT64_MAX,recipe) && recipe.id==777,"Invalid recipe lookup mutated output");
        s.silence();check(!s.captureNoteRecipe(100,firstInstance,recipe),"Cleared instance survived");++cases;
    }
    std::cout<<"PASS SF2 note recipes: "<<cases<<" rate/preset cases, onset mapping key and velocity, selected preset survives later program/pitch edits, pedal/release state, exact loop instances, unchanged rejection output and zero host C++ capture allocations\n";return 0;
}catch(const std::exception &e){std::cerr<<e.what()<<'\n';return 1;}}
