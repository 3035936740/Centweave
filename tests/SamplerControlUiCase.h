// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
        if(test=="sampler-control-history" || test=="sf2-control-history"){
            const bool sf2=test=="sf2-control-history";require(!sf2 || std::filesystem::is_regular_file(fixture),"SF2 control UI fixture missing");
            app.stop();app.document_=Document{};auto &d=app.document_;d.bpm=120;d.masterGain=1;
            const auto path=std::filesystem::absolute(output/"control-live.wav");SF_INFO info{};info.samplerate=48000;info.channels=1;info.format=SF_FORMAT_WAV|SF_FORMAT_FLOAT;auto *file=openWaveOutput(path,info);require(file,"Cannot create GUI control sample");std::vector<float> wave(48000);for(unsigned i=0;i<wave.size();++i)wave[i]=float(.2*std::sin(6.283185307179586*440*i/48000));require(sf_writef_float(file,wave.data(),wave.size())==wave.size(),"Incomplete GUI control sample");sf_close(file);
            d.channels[0].kind=sf2?"sf2":"sampler";d.channels[0].asset=pathToUtf8(sf2?fixture:path);d.channels[0].sampler.loop=true;d.channels[0].sampler.attack=d.channels[0].sampler.decay=d.channels[0].sampler.release=0;
            d.patterns[0].notes={{newId(),Beat(0),Beat(64),{PitchBinding::AbsoluteHz,431},.8,d.channels[0].id}};d.patterns[0].midiControls={{newId(),Beat(0),d.channels[0].id,0,7,100,false}};d.clips[0].length=Beat(64);const auto original=d;
            app.channelIndex_=app.patternIndex_=0;app.showPianoRoll();frame();frame();app.play();require(app.playing_,"GUI control project did not start");std::array<float,512> audio{};for(unsigned at=0;at<36000;){const auto n=std::min(256u,36000-at);app.engine_.process(audio.data(),n);at+=n;}
            auto *receiver=app.engine_.instrument(0);const auto generation=app.engine_.playbackGeneration();
            auto settle=[&]{const auto end=std::chrono::steady_clock::now()+std::chrono::seconds(10);while(app.playbackCompileTicket_ || app.engine_.playbackUpdatePending()){frame();app.engine_.process(audio.data(),32);require(app.playing_ && std::chrono::steady_clock::now()<end,"GUI controller edit stopped or timed out");std::this_thread::sleep_for(std::chrono::milliseconds(1));}frame();require(app.playing_ && !app.pluginFailure_ && app.midiEventError_.empty() && app.engine_.instrument(0)==receiver && app.engine_.playbackGeneration()==generation,"GUI control edit reset/replaced source");};
            auto energy=[&]{for(unsigned i=0;i<20;++i)app.engine_.process(audio.data(),256);double result=0;for(unsigned i=0;i<20;++i){app.engine_.process(audio.data(),256);for(auto value:audio)result+=double(value)*value;}require(result>1e-8,"GUI control voice lost");return result;};const auto loud=energy();
            click(textPoint(localized("EDIT",language)));click(textPoint(localized("MIDI event editor",language)));require(app.midiEventsOpen_,"Actual MIDI editor menu failed");
            auto rowPoint=[&](std::string_view part){std::optional<gui::Vec2> point;for(const auto *list:gui.drawOrder())for(const auto &c:list->commands())if(c.type==gui::DrawCmd::Text && std::string_view(list->textData()).substr(c.offset,c.count).find(part)!=std::string_view::npos)point=gui::Vec2{c.rect.cx(),c.rect.cy()};require(bool(point),"Control editor row missing");return *point;};
            click(rowPoint(" 7 = 100"));click(textPoint("100"),2);gui::Input input;input.text="50";frame(input);key(gui::Key::Enter);settle();require(d.patterns[0].midiControls[0].value==50 && d.patterns[0].notes==original.patterns[0].notes,"Typing CC changed notes or failed");const auto edited=d;const auto quiet=energy();
            std::cout<<"Live CC7 energy before="<<loud<<" after="<<quiet<<" ratio="<<quiet/loud<<std::endl;
            require(quiet/loud>.055 && quiet/loud<.07,"Live CC7 value did not reach actual audio");
            key(gui::Key::Z,gui::ModCtrl);settle();require(d==original,"Live control undo failed");require(energy()/loud>.95,"Control undo did not restore loudness");key(gui::Key::Z,gui::ModCtrl|gui::ModShift);settle();require(d==edited,"Live control redo failed");require(energy()/loud<.07,"Control redo did not restore quiet audio");
            click(textPoint(localized("Delete MIDI event",language)));settle();require(d.patterns[0].midiControls.empty() && energy()/loud>.95,"Deleting all CC did not migrate back to default controls");const auto empty=d;
            key(gui::Key::Z,gui::ModCtrl);settle();require(d==edited && energy()/loud<.07,"Undo deletion did not restore first CC live");key(gui::Key::Z,gui::ModCtrl|gui::ModShift);settle();require(d==empty && energy()/loud>.95,"Redo control deletion failed");
            click(textPoint(localized("Add CC event",language)));
            require(app.midiEventDraft_ && d==empty,"Adding CC did not open a draft");
            click(textPoint(localized("Insert MIDI event",language)));settle();require(d.patterns[0].midiControls.size()==1,"Adding first CC failed");click(textPoint("100"),2);input={};input.text="25";frame(input);key(gui::Key::Enter);settle();const auto quieter=energy()/loud;require(quieter>.0035 && quieter<.0044,"Added first control not applied to existing voice");click(textPoint("25"),2);input={};input.text="75";frame(input);key(gui::Key::Enter);const auto deadline=std::chrono::steady_clock::now()+std::chrono::seconds(5);while(!app.engine_.playbackUpdatePending()){frame();require(app.playing_ && std::chrono::steady_clock::now()<deadline,"First rapid control edit not queued");std::this_thread::sleep_for(std::chrono::milliseconds(1));}click(textPoint("75"),2);input={};input.text="100";frame(input);key(gui::Key::Enter);settle();require(d.patterns[0].midiControls[0].value==100 && energy()/loud>.95,"Rapid control edits did not rebase to the latest value");{
                app.stop();app.play();require(app.playing_,"Controlled source GUI restart failed");
                for(unsigned at=0;at<12000;){const auto count=std::min(256u,12000-at);app.engine_.process(audio.data(),count);at+=count;}
                const auto baseline=d;const auto sourceOwner=app.engine_.instrument(0);
                const auto sourceGeneration=app.engine_.playbackGeneration();
                const auto replacement=std::filesystem::absolute(output/(sf2?"controlled-source-copy.sf2":"controlled-source-copy.wav"));
                std::filesystem::copy_file(sf2?fixture:path,replacement,std::filesystem::copy_options::overwrite_existing);
                app.midiEventsOpen_=false;gui.bringToFront("roll");frame();frame();
                gui::Input drop;drop.drops.push_back({pathToUtf8(replacement),{app.rollDropRect_.cx(),app.rollDropRect_.cy()}});
                frame(drop);frame();
                require(app.playing_ && app.playbackCompileTicket_ && d.patterns==baseline.patterns,
                    "Controlled source drop stopped playback or changed notes");
                const auto readyUntil=std::chrono::steady_clock::now()+std::chrono::seconds(10);
                while(!app.pendingSourceReplay_){frame();require(app.playing_ && std::chrono::steady_clock::now()<readyUntil,
                    "Controlled source GUI did not queue its replay");std::this_thread::sleep_for(std::chrono::milliseconds(1));}
                require(app.preparedDocument_ && *app.preparedDocument_==baseline &&
                        app.engine_.instrument(0)==sourceOwner,"GUI acknowledged a controlled source before audio adoption");
                auto settleSource=[&]{
                    const auto deadline=std::chrono::steady_clock::now()+std::chrono::seconds(10);
                    while(app.playbackCompileTicket_ || app.pendingSourceReplay_ || app.engine_.playbackUpdatePending() || app.playbackRecompilePending_){
                        frame();app.engine_.process(audio.data(),32);
                        require(app.playing_ && std::chrono::steady_clock::now()<deadline,"Controlled source UI stopped or timed out");
                        std::this_thread::sleep_for(std::chrono::milliseconds(1));
                    }
                    frame();require(app.preparedDocument_ && *app.preparedDocument_==d &&
                        app.engine_.playbackGeneration()==sourceGeneration,"Controlled source acknowledgement lost its document or transport");
                };
                settleSource();
                require(app.engine_.instrument(0)!=sourceOwner && d.channels[0].asset==pathToUtf8(replacement),
                    "Controlled source was not adopted");
                const auto replaced=d;
                key(gui::Key::Z,gui::ModCtrl);settleSource();require(d==baseline,"Controlled source Undo failed");
                key(gui::Key::Z,gui::ModCtrl|gui::ModShift);settleSource();require(d==replaced,"Controlled source Redo failed");
                require(energy()>1e-8,"Controlled source GUI became silent");
                std::cout<<(sf2?"PASS SF2":"PASS sampler")<<" controlled source GUI drop, deferred acknowledgement, Undo/Redo and continuous transport"<<std::endl;
            }
            const auto final=d;shot(sf2?"sf2-control-history":"sampler-control-history");app.stop();app.saveTo(output/"control-history.cwv");require(loadProject(output/"control-history.cwv")==final,"GUI control history did not roundtrip");std::cout<<(sf2?"PASS live SF2 control editor:":"PASS live sampler control editor:")<<" actual value typing and audio gain, undo/redo, delete all/add first CC, context migration, stable receiver/generation and save/reopen\n";return 0;
        }
