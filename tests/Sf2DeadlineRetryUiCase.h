// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
        if(test=="sf2-deadline-retry"){
          for(unsigned scenario=0;scenario<7;++scenario){
            require(std::filesystem::is_regular_file(fixture),"Deadline test CLAP fixture missing");
            app.stop();app.midiEventsOpen_=false;app.midiEventSelected_.clear();app.midiEventPage_=0;app.midiEventError_.clear();app.isolatePlugins_=false;app.document_=Document{};auto &d=app.document_;d.bpm=120;d.masterGain=1;
            d.channels[0].kind="sf2";d.channels[0].asset=pathToUtf8(base/"resources/soundfonts/UprightPianoKW-small.sf2");
            auto channel=d.channels[0];channel.id=newId();channel.kind="clap";channel.asset=pathToUtf8(fixture);channel.preset=0;d.channels.push_back(channel);
            d.patterns[0].notes={{newId(),Beat(0),Beat(64),{PitchBinding::AbsoluteHz,431},.6,d.channels[0].id},{newId(),Beat(0),Beat(64),{PitchBinding::AbsoluteHz,439},.3,d.channels[0].id}};
            d.patterns[0].midiControls={{newId(),Beat(1,2),d.channels[0].id,0,120,0,false}};d.clips[0].length=Beat(64);
            app.channelIndex_=app.patternIndex_=0;app.seekBeat_=0;app.loop_=false;app.showPianoRoll();frame();app.play();const auto original=d;auto desired=d;desired.patterns[0].midiControls.clear();
            std::array<float,512> audio{};for(unsigned at=0;at<36000;){const auto n=std::min(256u,36000-at);app.engine_.process(audio.data(),n);at+=n;}const auto generation=app.engine_.playbackGeneration();auto *sf2=app.engine_.instrument(0);
            SharedLibrary control(fixture);using Gate=unsigned (*)(unsigned);auto gate=reinterpret_cast<Gate>(control.symbol("cw_test_render_gate"));require(gate,"Deadline render-gate export missing");
            gate(1);std::vector<float> stalled(48000*2);const unsigned callbackFrames=scenario==5?128:48000;auto callback=std::async(std::launch::async,[&]{app.engine_.process(stalled.data(),callbackFrames);});
            struct ReleaseGate {Gate gate;std::future<void> &callback;~ReleaseGate(){gate(2);if(callback.valid())try{callback.get();}catch(...){}}} release{gate,callback};
            const auto enterLimit=std::chrono::steady_clock::now()+std::chrono::seconds(5);while(!gate(0)){require(std::chrono::steady_clock::now()<enterLimit,"Audio render gate never entered");std::this_thread::sleep_for(std::chrono::milliseconds(1));}
            // The callback has already observed an empty update queue. GUI
            // publication now occurs while that actual render is in flight.
            click(textPoint(localized("EDIT",language)));click(textPoint(localized("MIDI event editor",language)));std::optional<gui::Vec2> row;
            for(const auto *list:gui.drawOrder())for(const auto &command:list->commands())if(command.type==gui::DrawCmd::Text && std::string_view(list->textData()).substr(command.offset,command.count).find(" 120 = 0")!=std::string_view::npos)row=gui::Vec2{command.rect.cx(),command.rect.cy()};
            require(bool(row),"Deadline CC120 row missing");click(*row);click(textPoint(localized("Delete MIDI event",language)));
            const auto queueLimit=std::chrono::steady_clock::now()+std::chrono::seconds(10);while(!app.engine_.playbackUpdatePending()){frame();require(app.playing_ && std::chrono::steady_clock::now()<queueLimit,"Prepared restoration was not queued during stalled callback");std::this_thread::sleep_for(std::chrono::milliseconds(1));}
            if(scenario==1){key(gui::Key::Z,gui::ModCtrl);require(d==original,"Queued restore undo changed the wrong document");desired=original;}
            if(scenario==2){key(gui::Key::Z,gui::ModCtrl);key(gui::Key::Z,gui::ModCtrl|gui::ModShift);require(d==desired,"Queued restore undo/redo lost the latest document");}
            if(scenario==3){click(textPoint(localized("Add CC event",language)));click(textPoint("100"),2);gui::Input value;value.text="50";frame(value);key(gui::Key::Enter);click(textPoint(localized("Insert MIDI event",language)));require(d.patterns[0].notes==original.patterns[0].notes && d.patterns[0].midiControls.size()==1 && d.patterns[0].midiControls[0].controller==7 && d.patterns[0].midiControls[0].value==50,"Queued restore latest CC edit failed");desired=d;}
            const bool baseUnchanged=app.preparedDocument_ && *app.preparedDocument_==original;
            gate(2);callback.get();require(app.engine_.position()==36000+callbackFrames,"Stalled callback did not finish the requested old-plan frames");require(baseUnchanged,"GUI adopted the desired document before audio confirmation");
            if(scenario==5){
                // Commit on audio, then stop before any GUI acknowledgement.
                // A later Undo/Play must not reuse the newly committed plan
                // under the old document pointer.
                app.engine_.process(stalled.data(),15000);app.stop();require(app.preparedDocument_ && *app.preparedDocument_==desired,"Stop lost an already committed timed document");key(gui::Key::Z,gui::ModCtrl);require(d==original,"Stopped timed edit undo failed");app.play();
                for(unsigned at=0;at<36000;){const auto n=std::min(256u,36000-at);app.engine_.process(audio.data(),n);at+=n;}double silent=0;for(auto x:audio)silent+=double(x)*x;require(silent<1e-12,"Undo/Play reused the wrong committed MIDI plan");key(gui::Key::Z,gui::ModCtrl|gui::ModShift);
            }else {app.engine_.process(audio.data(),256);frame();require(app.playing_,"Expired queued SF2 restoration stopped playback instead of retrying");}
            if(scenario==4 || scenario==6){
                for(unsigned repeat=0;repeat<3;++repeat){
                    const auto deadline=std::chrono::steady_clock::now()+std::chrono::seconds(10);while(!app.engine_.playbackUpdatePending()){app.engine_.process(audio.data(),64);frame();require(app.playing_ && std::chrono::steady_clock::now()<deadline,"Repeated-clock restore was not queued");std::this_thread::sleep_for(std::chrono::milliseconds(1));}
                    app.loop_=!app.loop_;app.engine_.setLoop(app.loop_);app.engine_.process(audio.data(),256);frame();require(app.playing_,"Repeated clock rejection stopped original playback");
                }
                require(app.status_=="Live update delayed; original playback continues. Edit again or stop/play to apply.","Repeated clock failures did not suspend automatic retry with feedback");
                for(unsigned i=0;i<20;++i){app.engine_.process(audio.data(),64);frame();require(app.playing_ && !app.playbackCompileTicket_ && !app.engine_.playbackUpdatePending(),"Suspended deadline retry kept compiling or stopped playback");}
                require(app.preparedDocument_ && *app.preparedDocument_==original && d==desired,"Suspended retry lost the actual score or desired edits");shot("sf2-deadline-deferred");
                if(scenario==6){
                    auto *native=app.engine_.instrument(1);native->setParameter(0,.25);app.engine_.process(audio.data(),256);auto values=native->parameters();require(!values.empty() && std::abs(values.front().value-.25)<1e-12,"Deferred native parameter edit did not reach the live plugin");
                    auto dirty=reinterpret_cast<bool (*)()>(control.symbol("cw_test_dirty"));require(dirty && dirty(),"Deferred native dirty notification failed");frame();require(app.pluginStateUnsaved_,"Deferred native state was not marked unsaved");
                    app.stop();app.play();values=app.engine_.instrument(1)->parameters();if(!values.empty() && std::abs(values.front().value-.25)>=1e-12)std::cerr<<"Deferred native gain="<<values.front().value<<'\n';require(!values.empty() && std::abs(values.front().value-.25)<1e-12,"Stop/Play after deferred restoration lost an unsaved native plugin state");
                    require(d.patterns==desired.patterns && !d.channels[1].pluginState.empty(),"Deferred state capture changed the music or did not persist the native snapshot");desired=d;
                    for(unsigned at=0;at<36000;){const auto n=std::min(256u,36000-at);app.engine_.process(audio.data(),n);at+=n;}
                }else {key(gui::Key::Z,gui::ModCtrl);const auto undoLimit=std::chrono::steady_clock::now()+std::chrono::seconds(10);while(app.playbackCompileTicket_ || app.engine_.playbackUpdatePending()){app.engine_.process(audio.data(),64);frame();require(app.playing_ && std::chrono::steady_clock::now()<undoLimit,"Deferred edit undo timed out");std::this_thread::sleep_for(std::chrono::milliseconds(1));}key(gui::Key::Z,gui::ModCtrl|gui::ModShift);}
            }
            const auto retryLimit=std::chrono::steady_clock::now()+std::chrono::seconds(15);
            do{app.engine_.process(audio.data(),256);frame();require(app.playing_ && std::chrono::steady_clock::now()<retryLimit,"SF2 deadline retry stopped or timed out");std::this_thread::sleep_for(std::chrono::milliseconds(1));}while(!app.preparedDocument_ || *app.preparedDocument_!=desired || app.playbackCompileTicket_ || app.engine_.playbackUpdatePending());
            require(d==desired && (scenario>=5 || (app.engine_.instrument(0)==sf2 && app.engine_.playbackGeneration()==generation)),"Deadline retry changed written data or reset the source/transport");
            auto reference=std::make_unique<AudioEngine>();reference->prepare(desired,base,48000,true);reference->seek(0);std::array<float,512> expected{};
            for(std::uint64_t at=0;at<app.engine_.position();){const auto n=unsigned(std::min<std::uint64_t>(256,app.engine_.position()-at));reference->process(expected.data(),n);at+=n;}
            double error=0,energy=0;for(unsigned k=0;k<8;++k){app.engine_.process(audio.data(),256);reference->process(expected.data(),256);for(unsigned i=0;i<512;++i){error=std::max(error,std::abs(double(audio[i])-expected[i]));energy+=double(expected[i])*expected[i];}}
            if(error>1e-6)std::cerr<<"Deadline retry PCM error="<<error<<" scenario="<<scenario<<'\n';require(error<=1e-6 && (scenario==1?energy<1e-12:energy>1e-12),"Deadline retry does not match continuous reference audio");
            const auto shotName="sf2-deadline-retry-"+std::to_string(scenario);shot(shotName.c_str());app.stop();const auto saveFile=output/(shotName+".cwv");app.saveTo(saveFile);const auto saved=app.document_;require(saved.patterns==desired.patterns && saved.clips==desired.clips && saved.channels[0]==desired.channels[0] && !saved.channels[1].pluginState.empty(),"Deadline save changed written music or lost the native plugin snapshot");require(loadProject(saveFile)==saved,"Deadline retry save/reopen differs");
            if(scenario==6){
                // Unlike a deferred live update, a note edit during stopped audition
                // can keep the dirty receiver. Its new value must still reach Save.
                app.channelIndex_=1;
                // cw_test_dirty targets the most recently created host. Prepare
                // the preview after the offline comparison engine above.
                app.preparedDocument_.reset();
                app.ensurePluginPreview();
                auto *preview=app.engine_.instrument(1);
                require(preview && app.enginePreviewing_,"Missing stopped CLAP preview");
                preview->setParameter(0,.375);
                app.engine_.process(audio.data(),256);
                auto notifyDirty=reinterpret_cast<bool (*)()>(control.symbol("cw_test_dirty"));
                require(notifyDirty && notifyDirty(),"Preview dirty notification failed");
                frame();
                require(app.pluginStateUnsaved_,"Preview was not marked dirty");
                auto beforeStretch=d;
                d.patterns[0].notes.front().duration=Beat(65);
                app.changed(std::move(beforeStretch),true);
                app.play();
                require(app.playing_ && app.engine_.instrument(1)==preview &&
                        d.channels[1].pluginState==saved.channels[1].pluginState && app.pluginStateUnsaved_,
                        "Stretching a note captured or replaced the stopped preview");
                app.stop();
                const auto afterStretch=output/"stretched-preview.cwv";
                app.saveTo(afterStretch);
                auto restored=makePlugin(fixture,48000,0,loadProject(afterStretch).channels[1].pluginState);
                const auto params=restored->parameters();
                require(!params.empty() && std::abs(params.front().value-.375)<1e-12,
                        "Saving after the stretch lost the preview parameter");
            }
          }
          std::cout<<"PASS SF2 deadline UI: seven scenarios; actual concurrent CLAP render stall, publication during old callback, expired audio-owner rejection, automatic retry without stop, queued undo/redo/latest CC rebasing, bounded deferral and new-edit recovery, audio-confirmed document adoption, stop-before-GUI-ack correctness, deferred unsaved native state, continuous PCM and save/reopen\n";return 0;
        }
