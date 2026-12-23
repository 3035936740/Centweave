// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
// Included by UiTests::run; exercises production controls and history.
        if(test=="additive"){
            app.document_=Document{};app.history_=History{};app.channelIndex_=0;app.patternIndex_=0;app.rackWin_.open=true;app.rackWin_.rect={260,100,800,300};frame();frame();gui.bringToFront("rack");frame();
            const auto initial=app.document_;
            click(textPoint(localized("Add instrument  |  drop audio, SF2/SF3 or MIDI",language)));shot("rack-add-menu");click(textPoint(localized("Add additive synthesizer",language)));
            require(app.document_.channels.size()==2 && app.document_.channels[1].kind=="additive","Actual rack add menu did not add additive source");
            app.openChannelSettings();app.dialogRects_[app.channelSettingsKey()]={400,40,720,800};frame();frame();gui.bringToFront(app.channelSettingsKey());frame();
            auto scrollTo=[&](const char *label){for(unsigned at=0;at<50;++at){app.dialogScroll_[app.channelSettingsKey()]=float(at*60);frame();frame();const auto box=app.dialogRects_[app.channelSettingsKey()];for(const auto *list:gui.drawOrder())for(const auto &cmd:list->commands())if(cmd.type==gui::DrawCmd::Text && std::string_view(list->textData()).substr(cmd.offset,cmd.count)==localized(label,language) && cmd.rect.cy()>box.y+32 && cmd.rect.cy()<box.bottom()-16)return gui::Vec2{cmd.rect.cx(),cmd.rect.cy()};}throw std::runtime_error(std::string("Additive control not visible: ")+label);};
            auto action=[&](const char *label){click(scrollTo(label));};
            auto number=[&](const char *label,const char *value){const auto pos=scrollTo(label);click({pos.x,pos.y+55},2);gui::Input input;input.text=value;frame(input);key(gui::Key::Enter);};
            const auto initialSeries=readAdditiveSettings(app.document_.channels[1].pluginState);
            require(initialSeries.partials.size()==8,"New additive channel is not harmonic");
            for(int n=1;n<=8;++n)require(initialSeries.partials[n-1].ratio==n && initialSeries.partials[n-1].amplitude==1./n,"Bad default harmonic");
            const auto checkPitch=[&](const char *capture,const char *expectedRms) {
                const auto before=app.document_;
                action("Pitch accuracy test");
                require(bool(app.pluginPitchSession_),"Additive pitch test did not start");
                const auto deadline=std::chrono::steady_clock::now()+std::chrono::seconds(30);
                while(!app.pitchTestReady(1) && std::chrono::steady_clock::now()<deadline) {
                    frame();
                    std::this_thread::sleep_for(std::chrono::milliseconds(5));
                }
                require(app.pitchTestReady(1),"Additive pitch test timed out");
                shot(capture);
                textPoint("12 EDO");
                textPoint("127 / 127");
                textPoint(expectedRms);
                require(app.document_==before && !app.playing_ && !app.rollPreview_,"Pitch test changed the project or started playback");
                const auto report=app.dialogRects_.at("pitch-test");
                click({report.right()-13,report.y+11});
                frame();
                require(!app.pluginPitchSession_,"Additive pitch report did not close");
            };
            shot("additive-default");
            checkPitch("additive-pitch","0.00 ¢");
            action("Pure sine");
            require(readAdditiveSettings(app.document_.channels[1].pluginState).partials.size()==1,"Pure sine failed");
            number("Partial cents","5");
            checkPitch("additive-pitch-detuned","5.00 ¢");
            action("Harmonic series");require(readAdditiveSettings(app.document_.channels[1].pluginState).partials.size()==8,"Harmonic preset button failed");
            action("Add partial");number("Frequency ratio","4.5");number("Partial cents","32");number("Partial amplitude","0.35");number("Phase / turns","0.25");number("Attack seconds","0.012");number("Decay seconds","0.15");number("Sustain level","0.4");number("Release seconds","0.3");
            const auto settings=readAdditiveSettings(app.document_.channels[1].pluginState);const auto &partial=settings.partials[8];
            require(settings.partials.size()==9 && partial.ratio==4.5 && partial.cents==32 && partial.amplitude==.35 && partial.phase==.25 && partial.attack==.012 && partial.decay==.15 && partial.sustain==.4 && partial.release==.3,"Actual partial fields did not persist");
            const auto edited=app.document_;key(gui::Key::Z,gui::ModCtrl);require(readAdditiveSettings(app.document_.channels[1].pluginState).partials[8].release!=.3,"Partial field undo failed");key(gui::Key::Z,gui::ModCtrl|gui::ModShift);require(app.document_==edited,"Partial field redo failed");
            action("Remove partial");require(readAdditiveSettings(app.document_.channels[1].pluginState).partials.size()==8,"Partial delete button failed");key(gui::Key::Z,gui::ModCtrl);require(app.document_==edited,"Partial removal undo failed");const auto levels=scrollTo("Partial levels");
            const auto box=app.dialogRects_[app.channelSettingsKey()];
            click({box.right()-48,levels.y+60});
            require(app.channelSettingsState().additivePartial==8,"Actual partial selection failed");
            app.dialogScroll_[app.channelSettingsKey()]=0;frame();shot("additive-partials");
            if(language==Language::Chinese && std::ranges::find(app.themePacks_,"skeuomorphism",&ThemePack::id)!=app.themePacks_.end()){
                app.setUiTheme("skeuomorphism",false);frame();frame();shot("additive-wood");
            }
            const auto beforeNotes=app.document_;Note note;note.id=newId();note.channelId=app.document_.channels[1].id;note.pitch.value=431.25;note.duration=Beat(1);app.document_.patterns[0].notes.push_back(note);app.changed(beforeNotes);
            app.play();require(app.playing_,"Additive GUI song did not start");std::vector<float> heard(8192);app.engine_.process(heard.data(),4096);require(std::any_of(heard.begin(),heard.end(),[](float x){return std::abs(x)>1e-4f;}),"Added instrument did not reach Mixer output");app.stop();
            const auto saved=app.document_;const auto project=std::filesystem::absolute(output/"additive-ui.cwv");app.fileChooser_=[&](FileDialogKind kind)->std::optional<std::filesystem::path>{return kind==FileDialogKind::ProjectSave?project:std::filesystem::path{};};key(gui::Key::S,gui::ModCtrl|gui::ModShift);require(std::filesystem::is_regular_file(project) && loadProject(project)==saved,"Save As shortcut lost additive parameters");
            app.pendingProjectAction_=AppShell::ProjectAction::Open;app.pendingProjectPath_=project;app.completeProjectAction();require(app.document_==saved,"Reopened additive project changed data");app.selectChannel(1);app.openChannelSettings();frame();frame();gui.bringToFront(app.channelSettingsKey());frame();shot("additive-reopened");
            require(initial.channels[0]==app.document_.channels[0],"Additive edits changed the original instrument");
            std::cout<<"PASS additive GUI: actual rack add, harmonic preset, default and detuned pitch tests, partial addition/removal, ratio/cents/level/phase/ADSR fields, undo-redo, Mixer audio and Save As/reopen\n";return 0;
        }
