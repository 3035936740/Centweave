// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include "core/MidiLoopRecording.h"
inline void midiLoopRecordingTests(){
    auto document=[] {auto d=demoDocument();for(auto &p:d.patterns)p.notes.clear();d.channels[0].kind="raster";d.masterGain=1;d.channels[0].sampler.attack=0;d.loopRange=true;d.loopStart=Beat(1);d.loopEnd=Beat(2);return d;};
    test("MIDI loop frame mapping unfolds stepped and gradual tempo without losing boundary identity",[&]{
        auto d=document();for(bool gradual:{false,true}){d.tempo={{newId(),Beat(0),120,gradual},{newId(),Beat(3),180,false}};const TempoMap tempo(d);const MidiLoopRecording loop(d,44100);
            for(unsigned pass=0;pass<5;++pass){near(loop.beatAt(loop.first+pass*loop.frames),1+pass,1e-12,"Loop boundary unfolded incorrectly");const auto frame=loop.first+loop.frames/2;near(loop.beatAt(frame+pass*loop.frames),tempo.beatAt(double(frame)/44100)+pass,1e-10,"Tempo loop unfolded as linear beats");}
        }
        d.loopRange=false;rejects([&]{MidiLoopRecording bad(d,48000);});d.loopRange=true;d.loopEnd=d.loopStart;rejects([&]{MidiLoopRecording bad(d,48000);});
    });
    test("MIDI loop folding splits held notes and preserves stepped pitch pressure and brightness across passes",[&]{
        const auto d=document();const MidiLoopRecording loop(d,48000);MidiTakeRecorder take("piano",1);
        take.capture({1,69,.75,true},1.5,431);take.capturePitch(1,0,1.5);take.captureExpression({1,69,0,false},1.5);take.captureExpression({1,69,.25,true},1.5);
        take.capturePitch(1,600,2.5);take.captureExpression({1,69,1,false},2.5);take.captureExpression({1,69,.75,true},2.5);
        const auto preview=loop.fold(take.snapshot(2),1,2);check(preview.size()==1,"Unfinished pass entered loop snapshot");near(preview[0].duration.value(),.5,1e-6,"Snapshot held note duration");
        const auto raw=take.finish(3.25);const auto notes=loop.fold(raw,1,3.25);check(notes.size()==3,"Held note not split into three passes");
        check(notes[0].start==Beat(1,2) && notes[0].duration==Beat(1,2) && notes[1].start==Beat(0) && notes[1].duration==Beat(1) && notes[2].duration==Beat(1,4),"Loop segment bounds wrong");
        near(notePitchCurveAt(notes[1],0),0,1e-9,"Bend at loop start lost");near(noteExpressionCurveAt(notes[1].pressureCurve,0,0),0,1e-12,"Pressure continuation lost");near(noteExpressionCurveAt(notes[1].brightnessCurve,0,0),.25,1e-12,"Brightness continuation lost");
        near(notePitchCurveAt(notes[0],.5),0,1e-9,"Future recorded bend leaked into the previous pass");near(notePitchCurveAt(notes[2],0),600,1e-9,"Last bend did not carry");
        check(notes[0].id==preview[0].id && notes[0].id!=notes[1].id && notes[0].pitch.value==431 && notes[1].velocity==.75,"Loop IDs, absolute Hz or velocity changed");
        check(raw[0].duration==Beat(7,4),"Snapshot destructively closed held note");rejects([&]{loop.fold(raw,1,loop.limit(1)+1);});
    });
    test("Loop recording audio clock stays monotonic through multiple wraps and preserves held live voices",[&]{
        auto d=document();d.channels[0].kind="sf2";d.channels[0].asset=pathToUtf8(std::filesystem::path(CW_SOURCE_DIR)/"tests/fixtures/calibrated-sine.sf2");AudioEngine engine;engine.prepare(d,std::filesystem::path(CW_SOURCE_DIR),48000);engine.setLoop(true);engine.seek(24000);engine.setMidiLoopRecording(true);
        check(engine.previewNote((std::uint64_t(1)<<62)|1,0,431,.5,true),"Live loop preview refused");std::vector<float> audio(112000);engine.process(audio.data(),56000);
        check(engine.capturePosition()==80000 && engine.position()==32000,"Unfolded cursor reset on wrap");check(engine.instrument(0)->logicalVoices()==1,"Loop reset killed held MIDI voice");
        const auto ns=engine.midiEventFirstTimestamp(true);const auto stamped=engine.midiEventFrameAt(ns+750000000,true);check(stamped==60000,"Timestamp failed across wrap");const MidiLoopRecording loop(d,48000);near(loop.beatAt(std::uint64_t(stamped)),2.5,1e-12,"Timestamp assigned to wrong pass");
        engine.seek(24000);engine.process(audio.data(),128);check(engine.midiEventFrameAt(engine.midiEventFirstTimestamp())==-2,"Non-recording loop falsely enabled linear clock");
        engine.seek(24000);engine.setMidiLoopRecording(true);engine.beginCountIn(1,1,64);const auto count=unsigned(engine.countInRemaining());engine.process(audio.data(),count+64);check(engine.midiEventFrameAt(engine.midiEventFirstTimestamp())==-2 && engine.midiEventFrameAt(engine.midiEventFirstTimestamp(true),true)==-2 && engine.capturePosition()==24064,"Count-in entered loop recording time");
    });
    test("Completed MIDI overdub plans become audible only at a loop boundary and retire safely",[&]{
        const auto before=document();auto after=before;Pattern pattern;pattern.id=newId();pattern.notes={{newId(),Beat(1,4),Beat(1,2),Pitch{PitchBinding::AbsoluteHz,431},.5}};Clip clip;clip.id=newId();clip.patternId=pattern.id;clip.start=Beat(1);clip.length=Beat(1);clip.channelId="piano";after.patterns.push_back(pattern);after.clips.push_back(clip);
        AudioEngine engine;engine.prepare(before,std::filesystem::path(CW_SOURCE_DIR),48000);engine.setLoop(true);engine.seek(24000);engine.setMidiLoopRecording(true);check(engine.queuePlaybackUpdate(before,after,true),"Loop update refused");
        std::vector<float> audio(48000);engine.process(audio.data(),24000);check(engine.peak()==0 && engine.position()==48000,"Overdub plan applied before boundary");engine.process(audio.data(),4000);check(engine.peak()==0,"Overdub onset too early");engine.process(audio.data(),10000);check(engine.peak()>.001 && engine.instrument(0)->logicalVoices()==1,"Completed pass not heard next cycle");
        check(engine.queuePlaybackUpdate(before,after,true),"Retired loop update not reclaimed");auto invalid=after;invalid.channels[0].kind="sf2";check(!engine.queuePlaybackUpdate(before,invalid,true),"Live loop update changed instrument graph");engine.reset();check(!engine.takePlanRejection(),"Loop publication set a false deadline rejection");
    });
}
