// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
// Actual piano-roll editing while a controller-bearing project keeps playing.
        if(test=="midi-note-update"){
            app.stop();app.document_=Document{};auto &d=app.document_;d.bpm=120;d.masterGain=1;
            const auto path=std::filesystem::absolute(output/"controller-edit.wav");SF_INFO info{};info.samplerate=48000;info.channels=1;info.format=SF_FORMAT_WAV|SF_FORMAT_FLOAT;
            auto *file=openWaveOutput(path,info);require(file,"Cannot write GUI sample");std::vector<float> wave(48000);for(unsigned i=0;i<wave.size();++i)wave[i]=float(.2*std::sin(6.283185307179586*440*i/48000));require(sf_writef_float(file,wave.data(),wave.size())==wave.size(),"Incomplete GUI sample");sf_close(file);
            d.channels[0].kind="sampler";d.channels[0].asset=pathToUtf8(path);d.channels[0].sampler.loop=true;d.channels[0].sampler.attack=d.channels[0].sampler.decay=d.channels[0].sampler.release=0;
            auto &p=d.patterns[0];p.notes={{newId(),Beat(0),Beat(1,4),{PitchBinding::AbsoluteHz,431},.8,d.channels[0].id}};
            p.midiControls={{newId(),Beat(0),d.channels[0].id,0,7,90,false},{newId(),Beat(0),d.channels[0].id,0,64,127,false},{newId(),Beat(3),d.channels[0].id,0,64,0,false}};d.clips[0].length=Beat(8);const auto original=d;
            app.patternIndex_=app.channelIndex_=0;app.showPianoRoll();app.firstBeat_=4;frame();frame();app.play();require(app.playing_,"CC project did not start");
            auto *receiver=app.engine_.instrument(0);const auto generation=app.engine_.playbackGeneration();std::array<float,512> audio{};app.engine_.process(audio.data(),256);const auto at=app.engine_.position();frame();frame();
            const auto area=app.rollDropRect_;click({area.x+70+.75f*app.beatWidth_,area.y+105});
            require(d.patterns[0].notes.size()==2 && d.patterns[0].midiControls==original.patterns[0].midiControls,"Actual roll drawing failed or changed controllers");const auto edited=d;
            auto settle=[&]{const auto deadline=std::chrono::steady_clock::now()+std::chrono::seconds(10);while(app.playbackCompileTicket_ || app.engine_.playbackUpdatePending()){frame();app.engine_.process(audio.data(),32);require(app.playing_ && !app.pluginFailure_ && std::chrono::steady_clock::now()<deadline,"CC roll update stopped playback or timed out");std::this_thread::sleep_for(std::chrono::milliseconds(1));}frame();require(app.engine_.instrument(0)==receiver && app.engine_.playbackGeneration()==generation && app.engine_.position()>=at,"CC roll update rebuilt or reset playback");};
            settle();key(gui::Key::Z,gui::ModCtrl);settle();require(d==original,"Live CC-note undo failed");key(gui::Key::Z,gui::ModCtrl|gui::ModShift);settle();require(d==edited,"Live CC-note redo failed");
            const auto &drawn=d.patterns[0].notes.back();const auto first=std::uint64_t(std::llround(drawn.start.value()*.5*48000)),last=first+std::uint64_t(std::llround(drawn.duration.value()*.5*48000));double energy=0;
            while(app.engine_.position()<last+256){const auto start=app.engine_.position();app.engine_.process(audio.data(),256);for(unsigned i=0;i<256;++i)if(start+i>=first+64 && start+i<last){energy+=double(audio[i*2])*audio[i*2]+double(audio[i*2+1])*audio[i*2+1];}}
            frame();require(app.playing_ && !app.pluginFailure_ && energy>.001,"Drawn future note did not sound after the held original ended");app.stop();app.saveTo(output/"midi-note-update.cwv");require(loadProject(output/"midi-note-update.cwv")==edited,"CC-note edit did not save/reopen");shot("midi-note-update");std::cout<<"PASS CC piano roll: actual future-note drawing, unchanged CC, live undo/redo, stable receiver/position, audible new note and project roundtrip\n";return 0;
        }
