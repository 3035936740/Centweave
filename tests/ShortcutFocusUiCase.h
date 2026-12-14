// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
// Included in UiTests::run; real project guard, keyboard routing and history.
        if(test=="shortcut-focus"){
            {
                gui::Gui editor(font);
                std::string first,second,modalText;
                bool showModal=false;
                gui::Rect modalField{};
                const gui::Rect firstField{20,20,220,24},secondField{20,58,220,24};
                auto edit=[&](gui::Input input={}){
                    clock+=1./30;
                    editor.beginFrame(input,width,height,clock);
                    editor.textField("first-text",firstField,first);
                    editor.textField("second-text",secondField,second);
                    if(showModal){
                        if(editor.beginModal("text-modal","Text modal",330,130,&showModal)){
                            modalField=editor.windowContent();
                            modalField.h=24;
                            editor.textField("modal-text",modalField,modalText);
                        }
                        editor.endModal();
                    }
                    editor.endFrame();
                };
                auto press=[&](gui::Rect rect){
                    gui::Input input;input.mouse={rect.cx(),rect.cy()};
                    input.buttons[0]=true;input.presses[0]=1;
                    return input;
                };
                edit();edit(press(firstField));
                const auto firstOwner=editor.textEntryOwner();
                require(firstOwner!=0,"Text input had no owner after focusing the first field");
                const auto emptyCursor=editor.textEntryCursor();
                gui::Input commit;commit.textOwner=firstOwner;commit.text="\xe9\x9f\xb3";
                edit(commit);
                require(first==commit.text && editor.textEntryCursor()>emptyCursor,
                        "Committed Unicode text did not advance the native cursor anchor");
                auto change=press(secondField);
                change.textOwner=firstOwner;change.text=commit.text;
                edit(change);
                const auto secondOwner=editor.textEntryOwner();
                require(secondOwner && secondOwner!=firstOwner && second.empty(),
                        "A queued commit crossed into the newly focused field");
                const auto initialText=commit.text;
                SDL_TextInputEvent nativeCommit{};
                nativeCommit.type=SDL_EVENT_TEXT_INPUT;
                nativeCommit.windowID=2;
                nativeCommit.text="foreign";
                gui::Input nativeBatch;
                nativeBatch.textOwner=secondOwner;
                nativeBatch.composition="yin";
                receiveWindowText(nativeBatch,1,nativeCommit);
                require(nativeBatch.text.empty() && nativeBatch.composition=="yin",
                        "A foreign window's text changed the active composition");
                nativeCommit.windowID=1;
                nativeCommit.text=initialText.c_str();
                receiveWindowText(nativeBatch,1,nativeCommit);
                require(nativeBatch.composition.empty(),"Native commit did not end pre-edit");
                nativeBatch.focusLost=true;
                nativeCommit.text="stale";
                receiveWindowText(nativeBatch,1,nativeCommit);
                edit(nativeBatch);
                require(first==initialText && second==initialText,
                        "The focus boundary lost the committed text or appended a stale commit");
                nativeBatch={};
                receiveWindowText(nativeBatch,1,nativeCommit);
                require(nativeBatch.text.empty(),"A commit arrived without an active text session");
                nativeBatch.textOwner=secondOwner;
                nativeCommit.text=initialText.c_str();
                receiveWindowText(nativeBatch,1,nativeCommit);
                edit(nativeBatch);
                require(second==initialText+initialText,"The field could not accept text after focus returned");
                gui::Input blur;blur.keys.push_back({gui::Key::Escape,0,false});
                edit(blur);
                require(!editor.textEntryOwner(),"A cancelled field retained its native text session");
                edit(press(firstField));
                require(editor.textEntryOwner()==firstOwner,"Could not restore the background text field");
                showModal=true;edit();
                require(!editor.textEntryOwner(),"Opening a modal retained background text focus");
                auto blocked=press(firstField);blocked.textOwner=firstOwner;blocked.text=commit.text;
                edit(blocked);
                require(first==commit.text && !editor.textEntryOwner(),"A background edit received text behind a modal");
                edit(press(modalField));
                require(editor.textEntryOwner()!=0,"The modal editor could not claim text input");
                commit.focusLost=false;commit.textOwner=editor.textEntryOwner();
                edit(commit);
                require(modalText==commit.text && first==commit.text,"The modal editor lost or leaked a Unicode commit");
                editor.startDrag("fixture","wave","Wave");
                require(editor.dragging("fixture"),"Pointer cancellation fixture did not start dragging");
                editor.cancelPointerCapture();
                require(!editor.dragging() && editor.textEntryOwner()!=0,
                        "Pointer cancellation must end the drag while preserving the editor field");
                std::cout<<"PASS text input owner, Unicode cursor anchor, focus loss, field switch and modal routing\n";
            }
            for(unsigned size=0;size<2;++size){
                width=size?1920:1280;height=size?1080:720;frame();frame();
                app.history_=History{};const auto original=app.document_;
                app.document_.referenceHz=original.referenceHz==442?443:442;
                app.changed(original);const auto edited=app.document_;
                unsigned chooserCalls=0;
                app.fileChooser_=[&](FileDialogKind)->std::optional<std::filesystem::path>{++chooserCalls;return output/"should-not-save.cwv";};
                key(gui::Key::N,gui::ModCtrl);require(app.pendingProjectPopup_ && gui.modalOpen(),"Unsaved-project modal did not open");
                key(gui::Key::Z,gui::ModCtrl);require(app.document_==edited,"Undo changed the project behind the save-confirmation modal");
                key(gui::Key::Space);require(!app.playing_,"Space started playback behind a modal");
                key(gui::Key::S,gui::ModCtrl);require(chooserCalls==0,"Save shortcut opened another chooser behind a modal");
                shot(size?"shortcut-modal-large":"shortcut-modal-small");
                click(textPoint(localized("Cancel",language)));frame();frame();
                require(app.pendingProjectAction_==AppShell::ProjectAction::None && app.document_==edited,"Cancel changed the project");
                key(gui::Key::Z,gui::ModCtrl);require(app.document_==original,"Undo after modal close did not restore the original edit");
                key(gui::Key::N,gui::ModCtrl);require(app.pendingProjectPopup_ && gui.modalOpen(),"Redo fixture modal did not open");
                key(gui::Key::Y,gui::ModCtrl);require(app.document_==original,"Ctrl+Y changed the project behind a modal");
                key(gui::Key::Z,gui::ModCtrl|gui::ModShift);require(app.document_==original,"Ctrl+Shift+Z changed the project behind a modal");
                click(textPoint(localized("Cancel",language)));frame();frame();
                key(gui::Key::Y,gui::ModCtrl);require(app.document_==edited,"Modal shortcuts consumed or corrupted the redo entry");
                key(gui::Key::Z,gui::ModCtrl);require(app.document_==original,"Normal undo stopped working after modal interaction");
                key(gui::Key::Z,gui::ModCtrl|gui::ModShift);require(app.document_==edited,"Normal alternate redo stopped working");
                app.fileChooser_=[](FileDialogKind){return std::optional<std::filesystem::path>{};};
            }
            {
                app.rollWin_.open=false;
                const auto original=app.document_;
                app.selecting_=true;
                app.noteSelection_.insert("last-box-selection");
                app.keyboardId_=123;
                gui::Input lost;
                lost.focusLost=true;
                frame(lost);
                require(!app.selecting_ && app.noteSelection_.contains("last-box-selection") &&
                        app.keyboardId_==0 && app.document_==original,
                        "Losing focus with a hidden roll left a stuck audition or box-selection gesture");
                app.noteSelection_.erase("last-box-selection");
                app.history_=History{};
                app.dragBefore_=original;
                auto &notes=app.document_.patterns[app.patternIndex_].notes;
                notes.push_back(Note{"focus-paint",Beat(2),Beat(1,2),
                    {PitchBinding::AbsoluteHz,440},.75,app.document_.channels[app.channelIndex_].id});
                app.selected_=notes.back().id;
                app.dragging_=app.painting_=true;
                app.rollViewDrag_=AppShell::EditorViewDrag{AppShell::EditorViewDrag::Kind::Pan, 2};
                const auto edited=app.document_;
                frame(lost);
                require(!app.dragging_ && !app.painting_ && !app.rollViewDrag_ &&
                        app.document_==edited,"Losing focus did not finalize the hidden roll edit");
                frame();
                key(gui::Key::Z,gui::ModCtrl);
                require(app.document_==original,"Undo did not remove the interrupted roll edit");
                key(gui::Key::Y,gui::ModCtrl);
                require(app.document_==edited,"Redo did not restore the interrupted roll edit");
                for(const bool erase:{false,true}){
                    app.history_=History{};
                    const auto before=app.document_;
                    auto &activeNotes=app.document_.patterns[app.patternIndex_].notes;
                    if(erase){
                        app.eraseBefore_=before;
                        app.erasing_=true;
                        activeNotes.pop_back();
                    }else{
                        app.velocityBefore_=before;
                        app.velocityDragging_=true;
                        activeNotes.back().velocity=.25;
                    }
                    const auto after=app.document_;
                    frame(lost);
                    frame();
                    require(!app.erasing_ && !app.velocityDragging_ && app.document_==after,
                            "Losing focus did not finalize the hidden erase or velocity edit");
                    key(gui::Key::Z,gui::ModCtrl);
                    require(app.document_==before,"Undo did not restore the interrupted erase or velocity edit");
                    key(gui::Key::Y,gui::ModCtrl);
                    require(app.document_==after,"Redo did not reapply the interrupted erase or velocity edit");
                }
                app.selected_.clear();
            }
            {
                const bool playlistOpen = app.playlistWin_.open;
                const bool loopEnabled = app.loop_;
                app.playlistWin_.open = false;
                gui::Input lost;
                lost.focusLost = true;
                for (const bool range : {false, true}) {
                    app.history_ = History{};
                    const auto before = app.document_;
                    auto after=before;
                    if (range) {
                        app.rangeDraft_={Beat(3),Beat(7)};
                        app.rangeDragging_ = true;
                        after.loopStart=app.rangeDraft_.start;
                        after.loopEnd=app.rangeDraft_.end;
                        after.loopRange=true;
                    } else {
                        require(!before.clips.empty(), "Playlist fixture has no clip to resize");
                        app.clipBefore_ = before;
                        app.clipDragging_ = app.clipResizing_ = true;
                        app.document_.clips.front().length = Beat(10);
                        after=app.document_;
                    }
                    require(before != after, "Playlist focus fixture did not edit the document");
                    frame(lost);
                    frame();
                    require(!app.rangeDragging_ && !app.clipDragging_ && !app.clipResizing_ &&
                            (!range || app.loop_) && app.document_ == after,
                            "Focus loss did not finalize the hidden Playlist gesture");
                    key(gui::Key::Z, gui::ModCtrl);
                    require(app.document_ == before, "Undo did not restore the interrupted Playlist edit");
                    key(gui::Key::Y, gui::ModCtrl);
                    require(app.document_ == after, "Redo did not restore the interrupted Playlist edit");
                    key(gui::Key::Z, gui::ModCtrl);
                    require(app.document_ == before, "Playlist fixture did not return to its original state");
                }
                app.playlistWin_.open = playlistOpen;
                app.loop_ = loopEnabled;
                app.engine_.setLoop(loopEnabled);
            }
            {
                const auto before = app.document_;
                const bool mixerOpen = app.mixerWin_.open;
                const bool expressionOpen = app.expressionEditorOpen_;
                app.mixerWin_.open = false;
                app.expressionEditorOpen_ = false;
                gui::Input lost;
                lost.focusLost = true;
                auto verifyFocusHistory = [&] {
                    const auto after = app.document_;
                    frame(lost);
                    frame();
                    require(!app.automationDragging_ && !app.expressionBefore_ && !app.mixBefore_ &&
                            app.document_ == after, "Focus loss left a pending edit in another panel");
                    key(gui::Key::Z, gui::ModCtrl);
                    require(app.document_ == before, "Undo did not restore the interrupted panel edit");
                    key(gui::Key::Y, gui::ModCtrl);
                    require(app.document_ == after, "Redo did not restore the interrupted panel edit");
                    key(gui::Key::Z, gui::ModCtrl);
                    require(app.document_ == before, "Panel focus fixture did not restore the document");
                };

                app.history_ = History{};
                app.automationBefore_ = before;
                app.automationDragging_ = true;
                AutomationLane lane;
                lane.id = "focus-master-gain";
                lane.points.push_back({"focus-master-point", Beat(1), -6.});
                app.document_.automation.push_back(std::move(lane));
                verifyFocusHistory();

                app.history_ = History{};
                app.expressionBefore_ = before;
                auto &notes = app.document_.patterns.front().notes;
                notes.push_back(Note{"focus-expression", Beat(3), Beat(1),
                    {PitchBinding::AbsoluteHz, 440}, .75, app.document_.channels.front().id});
                notes.back().pitchCurve.push_back({Beat(1, 2), 32.});
                verifyFocusHistory();

                app.history_ = History{};
                app.mixBefore_ = before;
                app.document_.masterGain = .625;
                verifyFocusHistory();

                app.mixerWin_.open = mixerOpen;
                app.expressionEditorOpen_ = expressionOpen;
            }
            {
                require(!app.inputSession_, "Latency focus fixture requires no prepared input");
                app.latencyManualFrames_ = -17;
                app.latencyMeasurementKey_.rate = 48000;
                app.latencyMeasurementKey_.inputName = "Measured input";
                app.latencyMeasurementKey_.outputName = "Measured output";
                std::promise<LatencyMeasurement> analysis;
                app.latencyFuture_ = analysis.get_future();
                LatencyMeasurement measured;
                measured.frames = 137;
                measured.stable = true;
                analysis.set_value(measured);
                app.latencyPanelOpen_ = true;
                frame();
                frame();
                require(app.latencyMeasurement_ && app.latencyMeasurement_->frames == 137 &&
                        app.latencyManualFrames_ == -17,
                        "An old device measurement changed the manual adjustment");
                textPoint(localized("Prepare the measured input and output configuration to apply this result.",language));
                app.latencyMeasurement_.reset();
                const auto originalInput = app.inputId_;
                const auto originalProfiles = app.latencyProfiles_;
                app.inputId_ = "latency-first";
                app.startInputSession(nullptr,false,false);
                const auto first = app.latencyDeviceKey();
                app.latencyProfiles_ = {{first,-23,false,true}};
                frame();
                require(app.latencyManualFrames_ == -23, "Manual field did not load the prepared profile");
                app.latencyManualFrames_ = -41;
                frame();
                require(app.latencyManualFrames_ == -41, "A redraw discarded unsaved manual compensation");
                app.inputId_ = "latency-second";
                app.startInputSession(nullptr,false,false);
                bool denied = false;
                try { app.applyLatencyProfile(false); }
                catch (const std::runtime_error &) { denied = true; }
                require(denied, "A draft could be saved against a different audio configuration");
                frame();
                require(app.latencyManualFrames_ == 0, "A new device inherited another device's draft");
                app.inputId_ = "latency-first";
                app.startInputSession(nullptr,false,false);
                frame();
                require(app.latencyManualFrames_ == -23, "Switching back did not recall saved compensation");
                app.startInputSession(nullptr,false);
                const auto *calibrationBridge=app.headlessInput_.get();
                const auto monitorKey=app.latencyDeviceKey();
                app.startLatencyCalibration();
                require(app.latencyProbe_ && app.latencyReturnInput_ &&
                        app.headlessInput_.get()==calibrationBridge &&
                        app.latencyMeasurementKey_.matchesConfiguration(monitorKey),
                        "Calibration replaced the running monitor or changed its format");
                const auto *activeProbe=app.latencyProbe_.get();
                key(gui::Key::Space);
                require(app.latencyProbe_.get()==activeProbe && !app.playing_ &&
                        app.status_==localized("Finish latency calibration first",language),
                        "Space started playback or interrupted calibration");
                app.previewAsset({});
                require(app.latencyProbe_.get()==activeProbe && !app.auditioning_ &&
                        app.status_==localized("Finish latency calibration first",language),
                        "Browser audition started or interrupted calibration");
                bool previewBlocked=false;
                try{app.ensurePluginPreview();}
                catch(const std::runtime_error &){previewBlocked=true;}
                require(previewBlocked && app.latencyProbe_.get()==activeProbe,
                        "Plugin preview interrupted calibration");
                std::array<float,32> missingInputOutput{};
                app.headlessInput_->process(nullptr,missingInputOutput.data(),16);
                frame();
                require(!app.latencyProbe_ && !app.latencyFuture_.valid() && app.inputRunning_ &&
                        app.headlessInput_.get()==calibrationBridge &&
                        app.latencyError_=="Latency capture has missing or invalid input",
                        "A dropped calibration input did not report failure and restore monitoring");
                app.startLatencyCalibration();
                std::vector<float> clippedInput(16u*unsigned(app.recordingChannels_),1.f);
                app.headlessInput_->process(clippedInput.data(),missingInputOutput.data(),16);
                frame();
                require(!app.latencyProbe_ && !app.latencyFuture_.valid() && app.inputRunning_ &&
                        app.latencyError_=="Latency input clipped; lower the input level",
                        "A clipped calibration did not report failure and restore monitoring");
                app.startLatencyCalibration();
                app.latencyPanelOpen_ = false;
                frame();
                require(!app.latencyProbe_ && !app.latencyFuture_.valid() && app.inputRunning_ &&
                        app.inputSession_ && !app.playing_,
                        "Closing calibration did not restore the previously running monitor");
                app.latencyPanelOpen_ = true;
                app.startLatencyCalibration();
                app.stopAtPlaybackAnchor();
                require(!app.latencyProbe_ && app.inputRunning_ && app.headlessInput_.get()==calibrationBridge,
                        "Transport Stop did not restore the same active monitoring device");
                app.closeInputSession();
                app.latencyPanelOpen_ = true;
                app.startLatencyCalibration();
                require(app.latencyProbe_ && !app.latencyReturnInput_,
                        "Calibration treated a closed input as running");
                app.latencyPanelOpen_ = false;
                frame();
                require(!app.latencyProbe_ && !app.latencyFuture_.valid() && !app.inputRunning_,
                        "Cancelling calibration started an inactive monitor");
                app.latencyPanelOpen_ = true;
                app.startLatencyCalibration();
                app.stopAtPlaybackAnchor();
                require(!app.latencyProbe_ && !app.inputRunning_,
                        "Transport Stop started a monitor that was inactive before calibration");
                std::promise<LatencyMeasurement> cancelledAnalysis;
                app.latencyFuture_=cancelledAnalysis.get_future();
                app.latencyPanelOpen_=true;
                frame();
                app.latencyPanelOpen_=false;
                frame();
                require(app.latencyDiscardAnalysis_ && app.latencyFuture_.valid(),
                        "Closing calibration did not discard pending analysis");
                app.latencyPanelOpen_=true;
                cancelledAnalysis.set_value(measured);
                frame();
                require(!app.latencyFuture_.valid() && !app.latencyMeasurement_ &&
                        !app.latencyDiscardAnalysis_ && app.latencyError_=="Latency calibration cancelled",
                        "A cancelled result reappeared after reopening calibration");
                app.closeInputSession();
                app.inputId_ = originalInput;
                app.latencyProfiles_ = originalProfiles;
                app.latencyPanelOpen_ = false;
            }
            const auto wave = std::filesystem::absolute(output/"drop-focus.wav");
            const auto wavePath = pathToUtf8(wave);
            SF_INFO format{};
            format.channels = 2;
            format.samplerate = 48000;
            format.format = SF_FORMAT_WAV | SF_FORMAT_FLOAT;
#ifdef _WIN32
            auto *sample = sf_wchar_open(wave.c_str(), SFM_WRITE, &format);
#else
            auto *sample = sf_open(wave.c_str(), SFM_WRITE, &format);
#endif
            require(sample, "Cannot create file-drop WAV fixture");
            const std::vector<float> pcm(9600, .125f);
            const auto written = sf_writef_float(sample, pcm.data(), 4800);
            const auto closed = sf_close(sample);
            require(written == 4800 && closed == 0, "Cannot write file-drop WAV fixture");

            app.rackWin_.open = app.mixerWin_.open = false;
            app.rollWin_.open = app.playlistWin_.open = true;
            app.rollWin_.rect = app.playlistWin_.rect = {400, 160, 950, 650};
            gui.bringToFront("roll");
            frame();frame();
            const auto area = app.rollDropRect_.intersect(app.playlistDropRect_);
            require(!area.empty(), "Roll/Playlist overlap fixture is empty");
            const gui::Vec2 dropAt{area.cx(), area.cy()};
            auto drop = [&] {
                gui::Input input;
                input.focusLost = true; // Explorer may own focus before the drop.
                input.drops.push_back({wavePath, dropAt});
                frame(input);frame();
            };
            // The playlist accepts replacement drops only on a row bound to the instrument.
            require(!app.document_.clips.empty(),"Missing playlist drop fixture");
            app.document_.clips.front().channelId=app.document_.channels.at(app.channelIndex_).id;
            app.document_.clips.front().row=0;
            app.trackOffset_=0;
            frame();frame();
            const auto beforeDrop = app.document_;
            const auto target = app.channelIndex_;
            key(gui::Key::N, gui::ModCtrl);
            require(gui.modalOpen(), "Save confirmation missing during file drop");
            drop();
            require(app.document_ == beforeDrop, "WAV imported behind a modal");
            click(textPoint(localized("Cancel", language)));frame();frame();

            drop();
            require(app.document_.channels.size() == beforeDrop.channels.size() &&
                    app.document_.channels.at(target).asset == wavePath &&
                    app.document_.patterns == beforeDrop.patterns && app.document_.clips == beforeDrop.clips,
                    "Front Roll did not replace its selected source, or hidden Playlist received the WAV");
            key(gui::Key::Z, gui::ModCtrl);
            require(app.document_ == beforeDrop, "Roll file drop did not undo in one transaction");

            gui.bringToFront("playlist");frame();
            drop();
            require(app.document_.channels.size() == beforeDrop.channels.size() + 1 &&
                    app.document_.clips.size() == beforeDrop.clips.size() + 1 &&
                    app.document_.channels.back().asset == wavePath &&
                    app.document_.channels.at(target) == beforeDrop.channels.at(target),
                    "Front Playlist did not create an audio clip, or hidden Roll replaced a source");
            key(gui::Key::Z, gui::ModCtrl);
            require(app.document_ == beforeDrop, "Playlist file drop did not undo in one transaction");
            const auto secondWave=wave.parent_path()/pathFromUtf8("drop-focus-\xe9\x9f\xb3\xe7\xbb\x87.wav");
            std::filesystem::copy_file(wave,secondWave,std::filesystem::copy_options::overwrite_existing);
            const auto secondPath=pathToUtf8(secondWave);
            const auto missingPath=pathToUtf8(wave.parent_path()/"missing-drop-focus.wav");
            app.snapDivision_=16; // A sixteenth note is one quarter of a beat in this fixture.
            const float dropOffset=app.playlistBeatWidth_*.36f;
            const gui::Vec2 batchAt{app.playlistDropRect_.x+dropOffset,dropAt.y};
            require(app.playlistDropRect_.contains(batchAt),"Batch drop fixture is outside Playlist");
            const auto requestedBeat=std::max(0.,double(app.playlistFirstBeat_+
                (batchAt.x-app.playlistDropRect_.x)/app.playlistBeatWidth_));
            const auto snapped=Beat::fromDouble(std::round(requestedBeat*4)/4);
            require(beforeDrop.timeSnap && snapped!=Beat::fromDouble(requestedBeat),"Batch fixture must use a non-grid drop");
            auto batchDrop=[&](const std::string &first,const std::string &second,unsigned mods=0,
                              std::optional<bool> altAtDrop={}){
                gui::Input input;input.mods=mods;input.focusLost=true;
                const gui::Vec2 laterPoint{batchAt.x+app.playlistBeatWidth_,batchAt.y};
                input.drops={{first,batchAt,1,altAtDrop},{second,laterPoint,1,altAtDrop}};
                frame(input);frame();
            };
            batchDrop(wavePath,missingPath);
            require(app.document_==beforeDrop,"Invalid second file partly committed a Playlist batch");
            const auto unsupported=pathToUtf8(wave.parent_path()/"unsupported-drop-focus.txt");
            batchDrop(wavePath,unsupported);
            require(app.document_==beforeDrop,"Non-audio second file partly committed a Playlist batch");
            require(app.status_==app.L("Drop only audio files together onto the Playlist."),
                    "Mixed Playlist drop did not show the localized audio-only error");
            batchDrop(unsupported,wavePath);
            require(app.document_==beforeDrop,"Non-audio first file partly committed a Playlist batch");
#ifdef _WIN32
            {
                struct Video {
                    Video(){require(SDL_InitSubSystem(SDL_INIT_VIDEO), "Cannot initialize Windows file-drop fixture");}
                    ~Video(){SDL_QuitSubSystem(SDL_INIT_VIDEO);}
                } video;
                const std::unique_ptr<SDL_Window, decltype(&SDL_DestroyWindow)> window(
                    SDL_CreateWindow("Centweave file drop fixture", int(width), int(height), SDL_WINDOW_HIDDEN),
                    SDL_DestroyWindow);
                require(bool(window), "Cannot create the hidden SDL drop window");
                const auto hwnd = static_cast<HWND>(SDL_GetPointerProperty(SDL_GetWindowProperties(window.get()),
                    SDL_PROP_WINDOW_WIN32_HWND_POINTER, nullptr));
                require(hwnd != nullptr, "SDL file-drop fixture has no HWND");
                const auto windowId = SDL_GetWindowID(window.get());
                struct RestoreModifierState {
                    SDL_Keymod previous=SDL_GetModState();
                    ~RestoreModifierState(){SDL_SetModState(previous);}
                } restoreModifierState;
                WindowDropModifiers dropModifiers(windowId,[]{return (SDL_GetModState()&SDL_KMOD_ALT)!=0;});
                SDL_SetModState(SDL_KMOD_ALT);
                const auto folder=wave.parent_path();
                const std::array<std::filesystem::path,2> fixtures{wave,secondWave};
                const std::array<std::wstring,2> paths{fixtures[0].wstring(),fixtures[1].wstring()};
                auto sendDrop = [&](POINT point, bool client) {
                    const auto units = paths[0].size() + paths[1].size() + 3;
                    const auto payload = GlobalAlloc(GMEM_MOVEABLE | GMEM_ZEROINIT,
                        sizeof(DROPFILES) + units * sizeof(wchar_t));
                    require(payload != nullptr, "Cannot allocate HDROP fixture");
                    auto *header = static_cast<DROPFILES *>(GlobalLock(payload));
                    if (!header) GlobalFree(payload);
                    require(header != nullptr, "Cannot populate HDROP fixture");
                    header->pFiles = sizeof(DROPFILES);
                    header->pt = point;
                    header->fNC = !client;
                    header->fWide = TRUE;
                    auto *names = reinterpret_cast<wchar_t *>(header + 1);
                    for (const auto &path : paths) {
                        names = std::copy(path.begin(), path.end(), names) + 1;
                    }
                    GlobalUnlock(payload);
                    SendMessageW(hwnd, WM_DROPFILES, reinterpret_cast<WPARAM>(payload), 0);
                };
                auto checkDrop = [&](POINT point, bool client, bool alt=true) {
                    unsigned begin = 0, position = 0, files = 0, complete = 0;
                    WindowFileDrops platformDrops(windowId);
                    SDL_Event event{};
                    while (SDL_PollEvent(&event)) {
                        if (event.type < SDL_EVENT_DROP_FILE || event.type > SDL_EVENT_DROP_POSITION ||
                            event.drop.windowID != windowId) continue;
                        if(event.type==SDL_EVENT_DROP_COMPLETE){
                            const auto captured=dropModifiers.take(event.drop.timestamp);
                            require(captured==alt,"Native release modifiers were replaced by the current modifiers");
                            platformDrops.receive(event.drop,captured);
                        }else platformDrops.receive(event.drop);
                        if (event.type != SDL_EVENT_DROP_COMPLETE)
                            require(platformDrops.take(640,480,640,480).empty(),
                                    "Windows drop published before the gesture completed");
                        if (event.type == SDL_EVENT_DROP_BEGIN) ++begin;
                        if (event.type == SDL_EVENT_DROP_COMPLETE) ++complete;
                        if (event.type == SDL_EVENT_DROP_POSITION || event.type == SDL_EVENT_DROP_FILE) {
                            require(event.drop.x == float(point.x) && event.drop.y == float(point.y),
                                "Windows drop lost its client coordinates");
                        }
                        if (event.type == SDL_EVENT_DROP_POSITION) ++position;
                        if (event.type == SDL_EVENT_DROP_FILE) {
                            require(begin == 1 && position == 1 && complete == 0 && files < paths.size() &&
                                    event.drop.data && pathToUtf8(paths[files]) == event.drop.data,
                                    "Windows drop changed file order or Unicode names");
                            ++files;
                        }
                    }
                    require(client ? begin == 1 && position == 1 && files == paths.size() && complete == 1
                                   : !(begin || position || files || complete),
                            "Windows drop event sequence is incomplete");
                    require(platformDrops.take(0,480,640,480).empty() &&
                            platformDrops.take(640,480,0,480).empty(),
                            "Completed native batch escaped without usable geometry");
                    auto ready=platformDrops.take(640,480,1280,960);
                    require(platformDrops.take(640,480,1280,960).empty(),
                            "Restored window delivered the same native batch twice");
                    require(ready.size()==(client?paths.size():0),"Completed native batch lost files");
                    for(std::size_t i=0;i<ready.size();++i)
                        require(ready[i].path==pathToUtf8(paths[i]) &&
                                ready[i].point.x==float(point.x) && ready[i].point.y==float(point.y) &&
                                ready[i].batch!=0 && ready[i].batch==ready.front().batch &&
                                ready[i].altAtDrop==alt,
                                "Native batch lost file order, coordinates or release modifiers");
                    return ready;
                };
                sendDrop({41,29},true);checkDrop({41,29},true);
                sendDrop({3,9},false);checkDrop({3,9},false);
                sendDrop({0,0},true);checkDrop({0,0},true);

                auto parsePath=[&](const std::filesystem::path &path){
                    PIDLIST_ABSOLUTE raw=nullptr;
                    const auto result=SHParseDisplayName(path.c_str(),nullptr,&raw,0,nullptr);
                    std::unique_ptr<ITEMIDLIST,decltype(&CoTaskMemFree)> id(raw,CoTaskMemFree);
                    require(SUCCEEDED(result) && bool(id),"Could not parse Shell drop fixture path");
                    return id;
                };
                const auto parent=parsePath(folder);
                const auto first=parsePath(fixtures[0]);
                const auto second=parsePath(fixtures[1]);
                PCUITEMID_CHILD children[]{ILFindLastID(first.get()),ILFindLastID(second.get())};
                IDataObject *rawFiles=nullptr;
                const auto created=SHCreateDataObject(parent.get(),2,children,nullptr,IID_PPV_ARGS(&rawFiles));
                std::unique_ptr<IDataObject,void(*)(IDataObject *)> files(rawFiles,
                    [](IDataObject *object){object->Release();});
                require(SUCCEEDED(created) && bool(files),"Could not create the Shell drop data object");
                FORMATETC format{CF_HDROP,nullptr,DVASPECT_CONTENT,-1,TYMED_HGLOBAL};
                require(files->QueryGetData(&format)==S_OK,"Shell drop data object has no CF_HDROP files");
                constexpr wchar_t caption[]=L"Shell file selection";
                FORMATETC textFormat{CF_UNICODETEXT,nullptr,DVASPECT_CONTENT,-1,TYMED_HGLOBAL};
                STGMEDIUM textMedium{};
                textMedium.tymed=TYMED_HGLOBAL;
                textMedium.hGlobal=GlobalAlloc(GMEM_MOVEABLE,sizeof(caption));
                require(textMedium.hGlobal!=nullptr,"Could not allocate Shell drop caption");
                if(auto *data=GlobalLock(textMedium.hGlobal)){
                    std::memcpy(data,caption,sizeof(caption));
                    GlobalUnlock(textMedium.hGlobal);
                }else{
                    ReleaseStgMedium(&textMedium);
                    require(false,"Could not populate Shell drop caption");
                }
                const auto addedText=files->SetData(&textFormat,&textMedium,TRUE);
                if(addedText!=S_OK)ReleaseStgMedium(&textMedium);
                require(addedText==S_OK && files->QueryGetData(&textFormat)==S_OK &&
                        files->QueryGetData(&format)==S_OK,"Shell fixture did not advertise both text and files");
                const POINT client{std::lround(batchAt.x),std::lround(batchAt.y)};
                POINT screen=client;
                require(ClientToScreen(hwnd,&screen),"Could not place the OLE drop in screen coordinates");
                const auto nativeBeat=std::max(0.,double(app.playlistFirstBeat_+
                    (client.x-app.playlistDropRect_.x)/app.playlistBeatWidth_));
                require(Beat::fromDouble(std::round(nativeBeat*4)/4)==snapped &&
                        Beat::fromDouble(nativeBeat)!=snapped,"OLE fixture must drop between grid lines");
                const POINTL screenPoint{screen.x,screen.y};
                for(DWORD allowed:{DROPEFFECT_NONE,DROPEFFECT_MOVE,DROPEFFECT_LINK,
                                   DROPEFFECT_MOVE|DROPEFFECT_LINK}){
                    DWORD enter=allowed,over=allowed,effect=allowed;
                    require(CW_TestWindowsOleHover(window.get(),files.get(),screenPoint,screenPoint,0,&enter,&over)==S_OK &&
                            enter==DROPEFFECT_NONE && over==DROPEFFECT_NONE &&
                            CW_TestWindowsOleDrop(window.get(),files.get(),screenPoint,0,&effect)==S_OK &&
                            effect==DROPEFFECT_NONE,"SDL accepted a Shell offer without copy permission");
                    checkDrop(client,false);
                }
                {
                    DWORD enter=DROPEFFECT_COPY|DROPEFFECT_MOVE,over=DROPEFFECT_COPY|DROPEFFECT_LINK;
                    require(CW_TestWindowsOleHover(window.get(),files.get(),screenPoint,screenPoint,0,&enter,&over)==S_OK &&
                            enter==DROPEFFECT_COPY && over==DROPEFFECT_COPY,"SDL did not offer copy feedback");
                    DWORD effect=DROPEFFECT_MOVE;
                    require(CW_TestWindowsOleDrop(window.get(),files.get(),screenPoint,MK_ALT,&effect)==S_OK &&
                            effect==DROPEFFECT_NONE,"SDL ignored the final Shell release offer");
                    std::vector<Uint32> events;
                    SDL_Event event{};
                    while(SDL_PollEvent(&event)){
                        if(event.type<SDL_EVENT_DROP_FILE || event.type>SDL_EVENT_DROP_POSITION ||
                           event.drop.windowID!=windowId)continue;
                        if(event.type==SDL_EVENT_DROP_COMPLETE)
                            require(dropModifiers.take(event.drop.timestamp)==true,"Rejected release lost its modifier snapshot");
                        events.push_back(event.type);
                    }
                    require(events==std::vector<Uint32>{SDL_EVENT_DROP_BEGIN,SDL_EVENT_DROP_POSITION,
                                SDL_EVENT_DROP_POSITION,SDL_EVENT_DROP_COMPLETE},
                            "A rejected release delivered data or left the OLE drag active");
                }
                RECT clientRect{};
                require(GetClientRect(hwnd,&clientRect)!=0,"Could not measure the OLE target client area");
                auto onScreen=[&](POINT point){
                    require(ClientToScreen(hwnd,&point)!=0,"Could not place a client-boundary OLE point");
                    return POINTL{point.x,point.y};
                };
                const auto readAbortedDrag=[&](std::optional<bool> expectedAlt){
                    std::vector<Uint32> types;
                    SDL_Event event{};
                    while(SDL_PollEvent(&event)){
                        if(event.type<SDL_EVENT_DROP_FILE || event.type>SDL_EVENT_DROP_POSITION ||
                           event.drop.windowID!=windowId)continue;
                        if(event.type==SDL_EVENT_DROP_COMPLETE){
                            const auto captured=dropModifiers.take(event.drop.timestamp);
                            require(!expectedAlt || captured==expectedAlt,
                                    "Aborted OLE drop lost the release modifier");
                        }
                        types.push_back(event.type);
                    }
                    return types;
                };
                for(POINT outside:{POINT{-1,client.y},POINT{client.x,-1},
                                   POINT{clientRect.right,client.y},POINT{client.x,clientRect.bottom}}){
                    const auto screenOutside=onScreen(outside);
                    DWORD enter=DROPEFFECT_COPY,over=DROPEFFECT_COPY,effect=DROPEFFECT_COPY;
                    require(CW_TestWindowsOleHover(window.get(),files.get(),screenOutside,screenOutside,0,&enter,&over)==S_OK &&
                            enter==DROPEFFECT_NONE && over==DROPEFFECT_NONE &&
                            CW_TestWindowsOleDrop(window.get(),files.get(),screenOutside,0,&effect)==S_OK &&
                            effect==DROPEFFECT_NONE,
                            "OLE accepted a Shell drop outside the client area");
                    require(CW_TestWindowsOleLeave(window.get())==S_OK && readAbortedDrag({}).empty(),
                            "OLE leave started a phantom drag after a rejected hover");
                }
                {
                    const auto framePoint=onScreen({client.x,-1});
                    DWORD enter=DROPEFFECT_COPY,over=DROPEFFECT_COPY,effect=DROPEFFECT_COPY;
                    require(CW_TestWindowsOleHover(window.get(),files.get(),screenPoint,screenPoint,0,&enter,&over)==S_OK &&
                            enter==DROPEFFECT_COPY && over==DROPEFFECT_COPY &&
                            CW_TestWindowsOleDrop(window.get(),files.get(),framePoint,MK_ALT,&effect)==S_OK &&
                            effect==DROPEFFECT_NONE && CW_TestWindowsOleLeave(window.get())==S_OK,
                            "OLE release outside the client did not cancel the active drag");
                    require(readAbortedDrag(true)==std::vector<Uint32>{SDL_EVENT_DROP_BEGIN,
                                SDL_EVENT_DROP_POSITION,SDL_EVENT_DROP_POSITION,SDL_EVENT_DROP_COMPLETE},
                            "OLE release outside the client delivered data or completed twice");

                    enter=over=DROPEFFECT_COPY;
                    require(CW_TestWindowsOleHover(window.get(),files.get(),screenPoint,framePoint,0,&enter,&over)==S_OK &&
                            enter==DROPEFFECT_COPY && over==DROPEFFECT_NONE &&
                            CW_TestWindowsOleLeave(window.get())==S_OK,
                            "OLE crossing from the canvas onto the frame did not cancel feedback");
                    require(readAbortedDrag({})==std::vector<Uint32>{SDL_EVENT_DROP_BEGIN,
                                SDL_EVENT_DROP_POSITION,SDL_EVENT_DROP_COMPLETE},
                            "OLE leaving the client did not end the drag exactly once");
                }
                auto dropFromShell=[&](bool alt){
                    SDL_SetModState(alt?SDL_KMOD_NONE:SDL_KMOD_ALT);
                    DWORD effect=DROPEFFECT_COPY|DROPEFFECT_MOVE|DROPEFFECT_LINK;
                    require(CW_TestWindowsOleDrop(window.get(),files.get(),{screen.x,screen.y},
                                alt?MK_ALT:0,&effect)==S_OK && effect==DROPEFFECT_COPY,
                            "SDL rejected the Shell OLE file drop");
                    gui::Input nativeInput;
                    nativeInput.focusLost=true;
                    nativeInput.mods=alt?0u:gui::ModAlt;
                    nativeInput.drops=checkDrop(client,true,alt);
                    frame(nativeInput);frame();
                };
                dropFromShell(true);
                require(app.document_.clips.size()==beforeDrop.clips.size()+2 &&
                        app.document_.clips[beforeDrop.clips.size()].start==Beat::fromDouble(nativeBeat) &&
                        app.document_.clips.back().start==Beat::fromDouble(nativeBeat),
                        "OLE Alt did not bypass snap for the whole batch");
                key(gui::Key::Z,gui::ModCtrl);
                require(app.document_==beforeDrop,"Undo did not restore the project after the Alt batch");
                dropFromShell(false);
                std::cout<<"PASS Shell OLE copy negotiation, file priority and release modifiers in the Playlist batch\n";
            }
#else
            batchDrop(wavePath,secondPath,gui::ModAlt,false);
#endif
            const auto imported=app.document_;
            require(imported.channels.size()==beforeDrop.channels.size()+2 &&
                    imported.clips.size()==beforeDrop.clips.size()+2 &&
                    imported.channels[beforeDrop.channels.size()].asset==wavePath &&
                    imported.channels.back().asset==secondPath &&
                    imported.clips[beforeDrop.clips.size()].start==snapped && imported.clips.back().start==snapped &&
                    imported.clips[beforeDrop.clips.size()].channelId==imported.channels[beforeDrop.channels.size()].id &&
                    imported.clips.back().channelId==imported.channels.back().id,
                    "Playlist batch changed order, track binding or snapped placement");
            key(gui::Key::Z,gui::ModCtrl);require(app.document_==beforeDrop,"Undo removed only part of the WAV batch");
            key(gui::Key::Y,gui::ModCtrl);require(app.document_==imported,"Redo did not restore the WAV batch");
            key(gui::Key::Z,gui::ModCtrl);
            batchDrop(wavePath,secondPath,0,true);
            require(app.document_.clips.back().start==Beat::fromDouble(requestedBeat),"Alt did not bypass native drop snap");
            key(gui::Key::Z,gui::ModCtrl);require(app.document_==beforeDrop,"Alt WAV batch failed to undo");
            gui::Input singleAltDrop;
            singleAltDrop.drops={{wavePath,batchAt,1,true}};
            frame(singleAltDrop);frame();
            require(app.document_.clips.back().start==Beat::fromDouble(requestedBeat),
                    "Single WAV drop lost the Alt state captured on release");
            key(gui::Key::Z,gui::ModCtrl);require(app.document_==beforeDrop,"Alt single WAV failed to undo");

            auto dropPairAt=[&](const std::string &second, gui::Vec2 point){
                gui::Input input;
                input.drops={{wavePath,point,1},{second,batchAt,1}};
                frame(input);frame();
            };
            const auto header=app.playlistTrackDropRects_.at(target);
            require(!header.empty(), "Playlist replacement header is not visible");
            dropPairAt(secondPath,{header.cx(),header.cy()});
            require(app.document_==beforeDrop && app.status_==app.L("Drop one instrument file at a time."),
                    "Playlist track header applied part of a multiple-file replacement");
            gui.bringToFront("roll");frame();
            dropPairAt(secondPath,dropAt);
            require(app.document_==beforeDrop && app.status_==app.L("Drop one instrument file at a time."),
                    "Front Roll allowed a multiple-file replacement through to the Playlist");
            const auto previousMixer = app.mixerWin_;
            app.mixerWin_.open = true;
            app.mixerWin_.rect = {dropAt.x-40,dropAt.y-45,340,200};
            gui.bringToFront("mixer");frame();frame();
            require(gui.fileDropLayerAt(dropAt)==gui.id("mixer"),"Mixer did not cover the Playlist drop point");
            gui::Input mixerDrop;
            mixerDrop.drops={{wavePath,dropAt}};
            frame(mixerDrop);frame();
            require(app.document_==beforeDrop,"Mixer consumed a WAV drop as a new instrument");
            dropPairAt(secondPath,dropAt);
            require(app.document_==beforeDrop,"Mixer let a file batch reach an underlying import target");
            app.mixerWin_=previousMixer;
            gui.bringToFront("playlist");frame();
            const gui::Vec2 ruler{batchAt.x,app.playlistDropRect_.y-12};
            require(gui.fileDropLayerAt(ruler)==gui.id("playlist"), "Playlist ruler is not the front drop layer");
            dropPairAt(missingPath,ruler);
            require(app.document_==beforeDrop, "Invalid instrument batch added an instrument");
            dropPairAt(secondPath,ruler);
            const auto instruments=app.document_;
            require(instruments.channels.size()==beforeDrop.channels.size()+2 &&
                    instruments.channels[beforeDrop.channels.size()].asset==wavePath &&
                    instruments.channels.back().asset==secondPath &&
                    instruments.clips==beforeDrop.clips && instruments.patterns==beforeDrop.patterns,
                    "Instrument batch lost order or changed the score");
            key(gui::Key::Z,gui::ModCtrl);require(app.document_==beforeDrop,"Instrument batch undo was partial");
            key(gui::Key::Y,gui::ModCtrl);require(app.document_==instruments,"Instrument batch redo was partial");
            key(gui::Key::Z,gui::ModCtrl);

            const auto project=wave.parent_path()/pathFromUtf8("drop-focus-\xe9\x9f\xb3\xe7\xbb\x87.CwV");
            auto replacement=beforeDrop;
            replacement.referenceHz=446;
            saveProject(replacement,project);
            const auto broken=wave.parent_path()/"broken-drop-focus.cwv";
            std::ofstream(broken,std::ios::binary)<<"invalid project";
            auto dropProject=[&](const std::filesystem::path &path){
                gui::Input input;input.focusLost=true;
                input.drops.push_back({pathToUtf8(path),batchAt});
                frame(input);frame();
            };
            batchDrop(wavePath,pathToUtf8(project));
            require(app.document_==beforeDrop && !app.pendingProjectPopup_ &&
                    app.status_==app.L("Drop one project file at a time."),
                    "Mixed project drop changed the document or missed the localized error");

            app.document_.referenceHz=445;
            app.changed(beforeDrop);
            const auto dirty=app.document_;
            const auto originalProjectPath=app.projectPath_;
            dropProject(project);
            require(gui.modalOpen() && app.pendingProjectPath_==project && app.document_==dirty,
                    "Project drop did not request confirmation before replacing unsaved edits");
            click(textPoint(localized("Cancel",language)));frame();frame();
            require(app.document_==dirty && app.projectPath_==originalProjectPath && app.hasUnsavedChanges(),
                    "Cancelled project drop lost edits or changed the current file");

            dropProject(broken);
            click(textPoint(localized("Discard changes",language)));frame();frame();
            require(!gui.modalOpen() && app.pendingProjectAction_==AppShell::ProjectAction::None &&
                    app.document_==dirty && app.projectPath_==originalProjectPath && app.hasUnsavedChanges() &&
                    app.status_.starts_with(app.L("Cannot open project:")),
                    "Failed project drop left the modal open or lost the current project");
            key(gui::Key::Z,gui::ModCtrl);
            require(app.document_==beforeDrop,"Failed project drop cleared undo history");
            key(gui::Key::Y,gui::ModCtrl);
            require(app.document_==dirty,"Failed project drop cleared redo history");

            dropProject(project);
            click(textPoint(localized("Discard changes",language)));frame();frame();
            require(app.document_==replacement && app.projectPath_==pathToUtf8(project) && !app.hasUnsavedChanges(),
                    "Retry did not open the dropped project as a clean document");
            dropProject(broken);
            require(!gui.modalOpen() && app.pendingProjectAction_==AppShell::ProjectAction::None &&
                    app.document_==replacement && app.projectPath_==pathToUtf8(project) && !app.hasUnsavedChanges(),
                    "Failed immediate project drop stranded the open action or changed the saved document");
            std::cout<<"PASS shortcut focus: actual save-confirmation modal blocks undo, both redo aliases, Space and Save; Cancel preserves document/history; undo-redo resumes at 1280x720 and 1920x1080; file drops respect modal and overlapping panel order\n";return 0;
        }
