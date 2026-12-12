// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
// Included inside UiTests::run: exercises the real AppShell controls.
        if(test=="audio-comp"){
            app.stop();app.document_=demoDocument();auto &d=app.document_;
            d.channels.resize(1);d.channels[0].kind="sampler";
            for(auto &p:d.patterns){p.notes.clear();p.midiControls.clear();}d.clips.clear();d.tempo.clear();d.bpm=120;
            d.loopRange=true;d.loopStart=Beat(0);d.loopEnd=Beat(1,2);
            const auto source=std::filesystem::absolute(output/"comp-source.wav");
            std::vector<float> raw(48000);for(unsigned i=0;i<24000;++i){raw[i*2]=i<12000?.25f:-.5f;raw[i*2+1]=i<12000?-.125f:.375f;}
            SF_INFO info{};info.samplerate=48000;info.channels=2;info.format=SF_FORMAT_WAV|SF_FORMAT_FLOAT;
            auto *file=openWaveOutput(source,info);require(file,"Cannot create comp GUI source");const auto written=sf_writef_float(file,raw.data(),24000);sf_close(file);require(written==24000,"Incomplete comp GUI source");
            d.channels[0].asset=pathToUtf8(source);d.channels[0].recordedTakes=splitRecordedAudioLoop(d,compileAudioRecordingLoop(d,48000),48000,24000,0);selectRecordedAudioTake(d,0,0);
            const auto original=d;app.channelIndex_=0;app.openChannelSettings();frame();frame();
            click(textPoint(localized("Create comp from takes",language)));require(app.compOpen_ && d.audioComps.size()==1 && !app.channelSettingsState().open,"Actual create-comp button failed");
            frame();frame();require(d.audioComps[0].takes.size()==2 && d.audioComps[0].frames==12000,"Comp creation lost loop take ranges");shot("comp-lanes");
            click(textPoint(localized("Load selected take waveform",language)));
            auto until=std::chrono::steady_clock::now()+std::chrono::seconds(15);while(app.compWaveFuture_.valid() && std::chrono::steady_clock::now()<until){frame();std::this_thread::sleep_for(std::chrono::milliseconds(2));}
            require(app.compWave_ && app.compError_.empty() && app.compWave_->peaks.size()==512,"Actual take waveform loading failed");
            app.dialogScroll_["audio-comp"]=10000;frame();frame();click(textPoint(localized("Split comp section",language)));
            require(d.audioComps[0].sections.size()==2 && d.audioComps[0].sections[0].end==6000,"Actual split button failed");
            app.dialogScroll_["audio-comp"]=0;frame();frame();
            // Resolve the actual lane rectangle from its painted row, rather than
            // hard-code desktop or translated label dimensions.
            gui::Rect lane{};for(const auto *list:gui.drawOrder())for(const auto &cmd:list->commands())if(cmd.type==gui::DrawCmd::Text && std::string_view(list->textData()).substr(cmd.offset,cmd.count)=="Take 2"){
                for(const auto &row:list->commands())if(row.rect.h==32 && row.rect.w>400 && std::abs(row.rect.cy()-cmd.rect.cy())<12)lane={row.rect.x+140,row.rect.y,row.rect.w-140,32};
            }
            require(lane.w>400,"Comp lane was not drawn");
            gui::Input drag;drag.mouse={lane.x+lane.w*.25f,lane.cy()};frame(drag);drag.buttons[0]=true;drag.presses[0]=1;frame(drag);drag.presses[0]=0;drag.mouse.x=lane.x+lane.w*.75f;frame(drag);drag.buttons[0]=false;drag.releases[0]=1;frame(drag);frame();
            bool first=false,second=false;for(const auto &section:d.audioComps[0].sections){first|=section.takeId==d.audioComps[0].takes[0].id;second|=section.takeId==d.audioComps[0].takes[1].id;}
            require(first && second && app.compError_.empty(),"Dragging on a take lane did not select its region");
            const auto edited=d;key(gui::Key::Z,gui::ModCtrl);require(d!=edited && d.audioComps.size()==1,"Comp swipe undo failed");key(gui::Key::Z,gui::ModCtrl|gui::ModShift);require(d==edited,"Comp swipe redo failed");shot("comp-selected");
            app.dialogScroll_["audio-comp"]=10000;frame();frame();click(textPoint(localized("Render and apply comp",language)));
            require(app.compFuture_.valid(),"Actual comp render button failed");
            // Hold the existing export-operation gate while the independent comp
            // worker finishes. Release it on failure too, so teardown cannot hang.
            std::promise<std::string> exportGate;struct ReleaseGate {std::promise<std::string> &p;~ReleaseGate(){try{p.set_value("Export gate released");}catch(...) {}}} releaseGate{exportGate};app.exportFuture_=exportGate.get_future();
            until=std::chrono::steady_clock::now()+std::chrono::seconds(20);while(app.compFuture_.valid() && std::chrono::steady_clock::now()<until){frame();std::this_thread::sleep_for(std::chrono::milliseconds(2));}
            require(!app.compFuture_.valid() && app.compReady_ && d==edited,"Busy export did not retain the ready comp without changing the document");
            exportGate.set_value("Export gate released");frame();frame();require(app.compReady_.has_value(),"Ready comp was applied without the explicit apply action");
            const auto lateBefore=d;d.channels[0].name="Original edited while comp was ready";app.changed(lateBefore);const auto waiting=d;frame();frame();
            click(textPoint(localized("Apply rendered comp",language)));
            require(!app.compReady_ && app.compError_.empty() && d.channels.size()==2 && d.channels[0].name==waiting.channels[0].name,"Comp worker did not apply its result or lost a later edit");require(d.channels[0].muted && d.channels[0].recordedTakes==original.channels[0].recordedTakes,"Comp changed original takes");
            const auto pcm=SampleAsset::load(pathFromUtf8(d.channels.back().asset));require(pcm.frames()==12000 && pcm.stereo[2000]==.25f && pcm.stereo[10000]==-.5f && pcm.stereo[22000]==.25f,"GUI comp rendered the wrong takes or timing");
            const auto saved=d;app.saveTo(output/"comp.cwv");require(loadProject(output/"comp.cwv")==saved,"GUI comp did not save and reopen");key(gui::Key::Z,gui::ModCtrl);require(d==waiting,"Comp apply was not one undo transaction");key(gui::Key::Z,gui::ModCtrl|gui::ModShift);require(d==saved,"Comp apply redo failed");
            require(SampleAsset::load(source).stereo==raw,"Comp GUI modified original recording");shot("comp-applied");
            // Reopen the same recipe after the workers finish, before the next UI poll.
            auto waitReady=[&](auto &job){
                require(job.valid() && job.wait_for(std::chrono::seconds(15))==std::future_status::ready,"Worker did not finish");
            };
            if(app.playlistWaveformJob_.valid()){waitReady(app.playlistWaveformJob_);app.pollPlaylistWaveform();}
            if(app.waveformFuture_.valid()){waitReady(app.waveformFuture_);app.pollWaveform();}
            const auto asset=pathToUtf8(source);
            app.playlistWaveforms_.erase(asset);
            app.playlistWaveform(asset);
            app.startWaveform(0);
            app.compSelected_=d.audioComps.front().id;
            app.loadCompWaveform(d.audioComps.front().takes.front());
            app.startCompRender();
            waitReady(app.playlistWaveformJob_);waitReady(app.waveformFuture_);
            waitReady(app.compWaveFuture_);waitReady(app.compFuture_);
            app.pendingProjectAction_=AppShell::ProjectAction::Open;
            app.pendingProjectPath_=output/"comp.cwv";
            app.completeProjectAction();
            app.pollPlaylistWaveform();
            app.pollWaveform();
            require(app.playlistWaveforms_.empty() && app.waveform_.empty() && app.waveformAsset_.empty(),
                    "Previous project's waveform survived reopen");
            app.playlistWaveform(asset);waitReady(app.playlistWaveformJob_);app.pollPlaylistWaveform();
            require(app.playlistWaveforms_.at(asset).size()==1024,"New project could not decode the same asset");
            frame();
            require(d==saved && !app.compReady_ && !app.compWave_ && app.compError_.empty() &&
                    !app.compWaveFuture_.valid() && !app.compFuture_.valid(),"Stale comp result survived project replacement");
            std::cout<<"PASS comp GUI: loop take entry, waveform, split, lane swipe, undo/redo, worker render/apply, source preservation and save/reopen\n";return 0;
        }
