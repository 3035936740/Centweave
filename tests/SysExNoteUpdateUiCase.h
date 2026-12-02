// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
// Uses the production piano roll, undo commands and background compiler.
#ifdef _WIN32
if(test.starts_with("future-cc-device")){
    const bool isolated=test.ends_with("-isolated");
    const bool first=test.starts_with("future-cc-device-first");
    const bool adding=first || test.starts_with("future-cc-device-add");
    const bool clap=fixture.extension()==".clap";
    const auto kind=clap?"clap":"vst3";
    const bool firstClap=first && clap;
    const bool late=test.starts_with("future-cc-device-first-late");
    const bool looping=test.starts_with("future-cc-device-first-loop");
    const bool loopHistory=test.starts_with("future-cc-device-first-loop-history");
    const bool pastPosition=late || (looping && !clap);
    const unsigned loopFrames=38400;
    require(std::filesystem::is_regular_file(fixture),"Real plugin fixture is missing");
    app.stop();
    app.document_=Document{};
    app.history_=History{};
    app.document_.bpm=120;
    app.document_.masterGain=1;
    if(looping){
        app.document_.loopRange=true;
        app.document_.loopStart=loopHistory?Beat(1,4):Beat{};
        app.document_.loopEnd=Beat(8,5);
    }
    auto &channel=app.document_.channels.front();
    channel.kind=kind;
    channel.asset=pathToUtf8(std::filesystem::absolute(fixture));
    channel.gain=1;
    auto &pattern=app.document_.patterns.front();
    Note held;
    held.id="device-held";
    held.channelId=channel.id;
    held.pitch={PitchBinding::AbsoluteHz,440};
    held.duration=first?Beat(1):Beat(1,4);
    if(loopHistory){held.start=Beat(1,2);held.duration=Beat(1,2);}
    held.midiChannel=0;
    held.velocity=.85;
    pattern.notes={held};
    if(!first)pattern.midiControls={{"hold",Beat(1,8),channel.id,0,64,127,false},
                          {"release",Beat(3,2),channel.id,0,64,0,false}};
    app.document_.clips.front().length=Beat(4);
    const auto original=app.document_;
    auto edited=original;
    if(!first)edited.patterns.front().midiControls[1].at=Beat(3,4);
    app.isolatePlugins_=app.isolatePluginsDraft_=isolated;
    app.patternIndex_=app.channelIndex_=0;
    app.loop_=looping;
    app.seekBeat_=0;
    app.midiEventsOpen_=true;
    app.midiEventSelected_="release";
    frame();frame();
    const auto timeField=adding?gui::Vec2{}:textPoint("1.500000");

    const unsigned captureFrames=looping?96000:48000;
    struct Capture final:AudioCallbackObserver {
        explicit Capture(unsigned count):samples(2*count),limit(count){}
        std::vector<float> samples;
        const unsigned limit;
        std::atomic<unsigned> frames{0};
        void enter() noexcept override {}
        void leave(float *audio,std::uint32_t count) noexcept override {
            const auto at=frames.load(std::memory_order_relaxed);
            const auto copy=std::min(count,limit-at);
            std::copy_n(audio,2*copy,samples.data()+2*at);
            frames.store(at+copy,std::memory_order_release);
            std::fill_n(audio,2*count,0.f);
        }
    } capture(captureFrames);
    app.device_=std::make_unique<MiniaudioBackend>(app.engine_);
    auto *device=app.device_.get();
    struct Detach {
        AppShell &app;
        ~Detach(){
            if(app.device_ && app.device_->stop())app.device_->attachObserver(nullptr);
            else app.device_.reset();
        }
    } detach{app};
    require(device->sampleRate()==48000,"Real-plugin endpoint did not start at 48 kHz");
    device->attachObserver(&capture);
    device->enableTiming(true);
    const auto bridge=device->pluginBridgeFrames();
    app.play();
    const auto generation=app.engine_.playbackGeneration();
    const auto *source=app.engine_.renderInstrument(0);
    const auto latency=app.engine_.latencyFrames();
    const auto deadline=std::chrono::steady_clock::now()+std::chrono::seconds(5);
    auto keepPlaying=[&]{
        require(app.playing_ && !app.pluginFailure_ && app.device_.get()==device && device->running() &&
                app.engine_.playbackGeneration()==generation && (firstClap || app.engine_.renderInstrument(0)==source),
                ("Real-plugin device edit interrupted playback: "+app.status_).c_str());
    };
    auto wait=[&](auto done){
        while(!done() && std::chrono::steady_clock::now()<deadline){
            if(app.engine_.renderInstrument(0)==source){
                const auto diagnostics=isolatedDiagnostics(*source);
                if(diagnostics && diagnostics->failureLatched){
                    const auto &d=*diagnostics;
                    std::cerr<<"DEVICE_CC_ISOLATED_FAILURE clock="<<d.failureClock<<" due="<<d.failureDue
                             <<" queued="<<d.failureQueued<<" submitted="<<d.submitted<<" completed="<<d.completed
                             <<" roundTripNs="<<d.failureRoundTripNs<<" maxQueueNs="<<d.maxQueueNs
                             <<" captured="<<capture.frames.load()<<" bridge="<<d.bridgeFrames<<std::endl;
                }
            }
            app.tick();
            keepPlaying();
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
        require(done(),("Real-plugin device edit timed out: "+app.status_).c_str());
        keepPlaying();
    };
    wait([&]{return capture.frames.load(std::memory_order_acquire)>=4096;});
    auto setField=[&](gui::Vec2 field,std::string_view value){
        click(field,2);
        gui::Input text;text.text=value;
        frame(text);key(gui::Key::Enter);
    };
    if(adding){
        click(textPoint(localized("Add CC event",language)));
        require(app.midiEventDraft_ && app.document_==original,"Opening a CC draft changed the project");
        click(textPoint(localized("Cancel",language)));
        require(!app.midiEventDraft_ && app.document_==original && !app.playbackCompileTicket_,
                "Cancelling a CC draft changed playback or the project");
        click(textPoint(localized("Add CC event",language)));
        setField(textPoint("0.000000"),pastPosition?"0.125":"0.75");
        setField(textPoint("7"),"64");
        setField(textPoint("100"),first?"127":"0");
        require(app.midiEventDraft_ && app.document_==original,"An unconfirmed CC draft reached the project");
        const MidiControlEvent pedal{app.midiEventDraft_->id,pastPosition?Beat(1,8):Beat(3,4),original.channels.front().id,0,64,first?127u:0u,false};
        edited=original;
        auto &controls=edited.patterns.front().midiControls;
        controls.insert(controls.begin()+(first?0:1),pedal);
        click(textPoint(localized("Insert MIDI event",language)));
        require(!app.midiEventDraft_,"Confirming the CC draft did not close it");
    }else setField(timeField,"0.75");
    require(app.document_==edited,"MIDI event editor did not commit the expected pedal");
    if(late){
        wait([&]{return !app.playbackCompileTicket_ && !app.engine_.playbackUpdatePending();});
        require(app.preparedDocument_ && *app.preparedDocument_==original &&
                app.engine_.renderInstrument(0)==source &&
                app.status_=="MIDI event edits will apply on the next playback.",
                "Missed first CC did not retain the current playback");
    }else{
        wait([&]{return app.preparedDocument_ && *app.preparedDocument_==edited && !app.engine_.playbackUpdatePending();});
    }
    const auto adoptionFrame=app.engine_.position();
    if(firstClap && !late)require(app.engine_.hasPreparedProgramSource(0) && app.engine_.instrument(0)==source,
                         "First CLAP controller replaced the editable plugin instead of publishing a receiver");
    if(!firstClap && !late && !looping)require(adoptionFrame<18000,"Pedal edit result arrived after the new event");
    wait([&]{return capture.frames.load(std::memory_order_acquire)==captureFrames;});
    const auto events=device->deviceEvents();
    require(device->stop(),"The real-plugin device did not stop cleanly");
    const auto timing=device->callbackTiming();
    require(events.started==1 && !events.unexpectedStops && !events.rerouted && !events.interruptionBegan &&
            timing.coherent && timing.callbacks && !timing.overBudget && !timing.invalid,
            "Real-plugin test encountered an invalid or late device callback");

    const auto worker=isolated?currentExecutable():std::filesystem::path{};
    auto reference=std::make_unique<AudioEngine>();
    auto unedited=std::make_unique<AudioEngine>();
    reference->setLoop(looping && !loopHistory);unedited->setLoop(looping);
    // A mapped VST3 instance keeps its DSP between passes. The reference must
    // hear the original first pass before receiving the pedal on later ones.
    const bool mappedLoop=looping && !clap && !loopHistory;
    auto expectedDocument=mappedLoop?original:edited;
    if(loopHistory){
        // Unroll the arrangement with the real original first pass. Place the
        // chased pedal at the opening of each subsequent pass.
        expectedDocument=original;
        expectedDocument.clips.front().length=original.loopEnd;
        auto repeated=edited.patterns.front();
        repeated.id="history-reference-pattern";
        repeated.notes.front().id="history-reference-held";
        repeated.notes.front().start=Beat(1,4);
        repeated.midiControls.front().at=Beat{};
        expectedDocument.patterns.push_back(repeated);
        auto clip=original.clips.front();
        clip.id="history-reference-clip";
        clip.patternId=repeated.id;
        clip.start=original.loopEnd;
        clip.length=Beat(27,10);
        clip.repeat=true;
        clip.loopLength=Beat(27,20);
        expectedDocument.clips.push_back(clip);
    }
    reference->prepare(expectedDocument,base,48000,true,worker,bridge);
    unedited->prepare(original,base,48000,true,worker,bridge);
    require(reference->latencyFrames()==latency && unedited->latencyFrames()==latency,
            "Real-plugin device reference has different latency");
    double maxError=0,editEnergy=0;
    std::array<double,3> loopError{};
    unsigned maxErrorFrame=0;
    std::vector<float> deferredReference(late?2*captureFrames:0);
    std::array<float,512> expected{},old{};
    for(unsigned at=0;at<captureFrames;){
        auto count=std::min(256u-at%256u,captureFrames-at);
        if(mappedLoop && at>=loopFrames){
            constexpr unsigned pedalFrame=3000;
            const auto phase=at%loopFrames;
            if(phase<pedalFrame)count=std::min(count,pedalFrame-phase);
            else if(phase==pedalFrame){
                const MidiControlAddress scope{midiClipContext(original.clips.front().id,0),0};
                auto &instrument=*reference->instrument(0);
                require(instrument.beginMidiControls(scope) && instrument.controlChangeAt(scope,64,127,pedalFrame),
                        "Mapped-loop reference rejected the pedal");
            }
        }
        reference->process(expected.data(),count);unedited->process(old.data(),count);
        for(unsigned i=0;i<2*count;++i){
            const auto actual=capture.samples[2*at+i];
            require(std::isfinite(actual) && std::isfinite(expected[i]) && std::isfinite(old[i]),"Nonfinite device CC audio");
            const bool originalPass=late || (looping && at+i/2<loopFrames+latency);
            const auto sample=at+i/2;
            const auto error=std::abs(double(actual)-(originalPass?old[i]:expected[i]));
            if(error>maxError){maxError=error;maxErrorFrame=sample;}
            if(looping){
                const auto pass=std::min(2u,(sample-std::min(sample,unsigned(latency)))/loopFrames);
                loopError[pass]=std::max(loopError[pass],error);
            }
            const auto difference=double(expected[i])-old[i];
            editEnergy+=difference*difference;
            if(late)deferredReference[2*at+i]=expected[i];
        }
        at+=count;
    }
    reference->stopProcessing();unedited->stopProcessing();
    require(!reference->takePluginProcessingError() && !unedited->takePluginProcessingError(),
            "Could not render real-plugin comparison");
    if(late){
        app.stop();
        capture.frames.store(0,std::memory_order_release);
        app.seekBeat_=0;
        app.play();
        require(app.playing_ && app.device_.get()==device && app.preparedDocument_ &&
                *app.preparedDocument_==edited,"Next playback did not apply the missed controller");
        const auto until=std::chrono::steady_clock::now()+std::chrono::seconds(4);
        while(capture.frames.load(std::memory_order_acquire)<captureFrames && std::chrono::steady_clock::now()<until){
            app.tick();
            require(app.playing_ && !app.pluginFailure_,"Next playback of the missed controller stopped");
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
        require(capture.frames.load(std::memory_order_acquire)==captureFrames && device->stop(),
                "Next playback could not be captured");
        for(std::size_t i=0;i<deferredReference.size();++i)
            require(std::abs(double(capture.samples[i])-deferredReference[i])<=1.0/32768+1e-7,
                    "Next playback did not render the missed controller");
    }
    if(adding){
        app.stop();
        app.restoreHistory(false);
        require(app.document_==original,"One Undo did not remove the inserted event");
        app.restoreHistory(true);
        require(app.document_==edited,"One Redo did not restore the inserted event");
    }
    std::cout<<"DEVICE_FUTURE_CC format="<<kind<<" isolated="<<isolated<<" operation="<<(loopHistory?"first-loop-history":looping?"first-loop":late?"first-late":first?"first":adding?"add":"move")
             <<" endpoint="<<device->name()
             <<" period="<<device->period()<<" openingFrames="<<device->playbackServiceFrames()
             <<" bridge="<<(isolated?bridge:0)<<" adoptionFrame="<<adoptionFrame
             <<" callbacks="<<timing.callbacks<<" overBudget="<<timing.overBudget<<" maxLoad="<<timing.maxLoad
             <<" capturedFrames="<<captureFrames<<" maxAbsError="<<maxError<<" editEnergy="<<editEnergy
             <<" maxErrorFrame="<<maxErrorFrame<<" loopError="<<loopError[0]<<","<<loopError[1]<<","<<loopError[2]
             <<" outputMuted=1"<<std::endl;
    require(editEnergy>1e-6 && maxError<=1.0/32768+1e-7,"Real-plugin device CC audio differs from the edited reference");
    return 0;
}
#endif
if(test=="future-cc-deadline"){
    SharedLibrary control(fixture);
    using Gate=unsigned (*)(unsigned);
    auto gate=reinterpret_cast<Gate>(control.symbol("cw_test_render_gate"));
    auto policy=reinterpret_cast<Gate>(control.symbol("cw_test_render"));
    require(gate && policy,"Future CC fixture has no render gate or MIDI mode");
    policy(512); // Use the fixture's MIDI 1.0 input port.
    for(const bool expires:{true,false}){
        app.stop();
        app.history_=History{};
        app.document_=Document{};
        app.document_.bpm=120;
        app.loop_=false;app.seekBeat_=0;
        app.isolatePlugins_=false;
        app.channelIndex_=app.patternIndex_=0;
        auto &channel=app.document_.channels.front();
        channel.kind="clap";
        channel.asset=pathToUtf8(std::filesystem::absolute(fixture));
        auto &pattern=app.document_.patterns.front();
        pattern.notes={{"deadline-held",Beat{},Beat(3),{PitchBinding::AbsoluteHz,440},.8,channel.id}};
        pattern.midiControls={{"initial",Beat{},channel.id,0,7,100,false},
                              {"move",Beat(1,2),channel.id,0,7,51,false}};
        app.document_.clips.front().length=Beat(4);
        const auto before=app.document_;
        auto after=before;
        after.patterns.front().midiControls[1].value=23;
        app.midiEventsOpen_=true;app.midiEventSelected_="move";
        frame();frame();app.play();
        const auto generation=app.engine_.playbackGeneration();
        const auto *source=app.engine_.renderInstrument(0);
        const unsigned frames=expires?16000:256;
        std::vector<float> captured(2*frames+512);
        gate(1);
        auto audio=std::async(std::launch::async,[&]{app.engine_.process(captured.data(),frames);});
        struct ReleaseGate {
            Gate gate;std::future<void> &audio;
            ~ReleaseGate(){gate(2);if(audio.valid())audio.wait();}
        } release{gate,audio};
        const auto deadline=std::chrono::steady_clock::now()+std::chrono::seconds(5);
        while(!gate(0)){
            if(audio.wait_for(std::chrono::milliseconds(0))==std::future_status::ready){
                audio.get();
                throw std::runtime_error("Callback finished before the MIDI gate: "+app.engine_.processingErrorReason());
            }
            require(std::chrono::steady_clock::now()<deadline,"Future CC deadline fixture did not stall");
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        click(textPoint("51"),2);
        gui::Input value;value.text="23";frame(value);key(gui::Key::Enter);
        require(app.document_==after,"Future CC edit did not update the draft");
        while(!app.pendingSourceReplay_ || !app.pendingSourceReplay_->midiEventsOnly){
            frame();
            require(app.playing_ && std::chrono::steady_clock::now()<deadline,"Future CC did not publish while callback was busy");
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        require(app.preparedDocument_ && *app.preparedDocument_==before,
                "UI claimed the future MIDI edit before audio adoption");
        const auto receipt=app.pendingSourceReplay_->loopPublication;
        gate(2);audio.get();
        app.engine_.process(captured.data()+2*frames,256);
        if(expires){
            require(receipt->phase()==LoopPlaybackPublication::Phase::Rejected,
                    "Expired future CC did not receive an audio rejection");
            frame();
            require(app.playing_ && app.engine_.renderInstrument(0)==source &&
                    app.engine_.playbackGeneration()==generation && app.preparedDocument_ &&
                    *app.preparedDocument_==before && app.document_==after &&
                    app.status_=="MIDI event edits will apply on the next playback.",
                    "Expired future CC stopped the original plan or lost the edit");
            auto reference=std::make_unique<AudioEngine>();
            reference->setLoop(false);reference->prepare(before,base,48000,true);
            std::vector<float> expected(captured.size());
            reference->process(expected.data(),frames);
            reference->process(expected.data()+2*frames,256);
            reference->stopProcessing();
            double energy=0;
            for(std::size_t i=0;i<expected.size();++i){
                require(std::abs(double(captured[i])-expected[i])<=1e-6,
                        "Expired future CC changed existing audio");
                energy+=double(expected[i])*expected[i];
            }
            require(energy>1e-6,"Expired future CC test captured no audio");
        }else{
            require(receipt->phase()==LoopPlaybackPublication::Phase::Adopted,
                    "Valid future CC was not adopted");
            app.stop();
            require(app.preparedDocument_ && *app.preparedDocument_==after,
                    "Stop before GUI acknowledgement lost the applied MIDI edit");
        }
    }
    std::cout<<"PASS future CC deadline and stop-before-ack, original PCM preserved on rejection"<<std::endl;
    return 0;
}
if(test=="sysex-note-update" || test=="sysex-note-update-isolated" || test=="future-cc-update" || test=="future-cc-update-isolated"){
    const bool futureCC=test.starts_with("future-cc-update");
    const bool isolated=test.ends_with("-isolated");
    require(fixture.extension()==".clap" || fixture.extension()==".vst3","SysEx fixture required");
    app.stop();app.document_=Document{};auto &d=app.document_;d.bpm=120;d.masterGain=1;
    auto &channel=d.channels[0];channel.kind=fixture.extension()==".clap"?"clap":"vst3";channel.asset=pathToUtf8(std::filesystem::absolute(fixture));
    auto seed=makePlugin(std::filesystem::absolute(fixture),48000,0,{});channel.pluginState=capturePluginState(*seed);seed.reset();
    auto &p=d.patterns[0];p.midiCaptureId="ui-live-sysex";
    p.notes={{"held",Beat{},Beat(3),{PitchBinding::AbsoluteHz,431},.8,channel.id}};
    p.notes[0].midiCaptureId=p.midiCaptureId;p.notes[0].midiOrder=3;p.notes[0].midiOrderAt=Beat{};
    p.midiControls={{"volume",Beat{},channel.id,0,7,90,false}};
    p.midiControls[0].order=1;p.midiControls[0].orderAt=Beat{};
    if(futureCC){auto e=p.midiControls[0];e.id="future-volume";e.at=Beat(5);e.orderAt=e.at;e.order=4;e.value=51;p.midiControls.push_back(e);}
    p.midiSysEx={{"opaque",Beat{},channel.id,{0xf0,0x7d,3,7,0xf7},2,Beat{}}};
    d.clips[0].length=Beat(8);const auto original=d;
    app.isolatePlugins_=app.isolatePluginsDraft_=isolated;app.loop_=false;app.seekBeat_=0;
    app.patternIndex_=app.channelIndex_=0;app.showPianoRoll();app.firstBeat_=4;frame();frame();app.play();
    require(app.playing_,"SysEx project did not start");
    auto *receiver=app.engine_.instrument(0);auto *renderReceiver=app.engine_.renderInstrument(0);
    const auto generation=app.engine_.playbackGeneration();std::array<float,512> audio{};
    app.engine_.process(audio.data(),256);frame();frame();
    if(futureCC){
        click(textPoint(localized("EDIT",language)));click(textPoint(localized("MIDI event editor",language)));
        const auto part=std::string(localized("CC event",language))+" 7 = 51";
        std::optional<gui::Vec2> row;
        for(const auto *list:gui.drawOrder())for(const auto &c:list->commands())if(c.type==gui::DrawCmd::Text && std::string_view(list->textData()).substr(c.offset,c.count).find(part)!=std::string_view::npos)row=gui::Vec2{c.rect.cx(),c.rect.cy()};
        require(row.has_value(),"Future CC row was not rendered");click(*row);
        click(textPoint("51"),2);
        gui::Input input;input.text="23";frame(input);key(gui::Key::Enter);
        auto expected=original;expected.patterns[0].midiControls[1].value=23;
        require(d==expected,"Actual future CC value editor changed unrelated project data");
    }else{
        const auto area=app.rollDropRect_;click({area.x+70+.75f*app.beatWidth_,area.y+105});
        require(d.patterns[0].notes.size()==2 && d.patterns[0].midiControls==original.patterns[0].midiControls &&
            d.patterns[0].midiSysEx==original.patterns[0].midiSysEx,"Roll drawing changed opaque history or did not create note");
    }
    const auto edited=d;
    auto settle=[&]{const auto deadline=std::chrono::steady_clock::now()+std::chrono::seconds(15);
        while(app.playbackCompileTicket_ || app.engine_.playbackUpdatePending()){
            frame();app.engine_.process(audio.data(),32);
            require(app.playing_ && !app.pluginFailure_ && std::chrono::steady_clock::now()<deadline,"SysEx roll update stopped playback or timed out");
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }frame();
        require(app.playing_ && app.engine_.instrument(0)==receiver && app.engine_.renderInstrument(0)==renderReceiver &&
            app.engine_.playbackGeneration()==generation,"SysEx roll edit rebuilt receiver or reset playback");
    };
    settle();key(gui::Key::Z,gui::ModCtrl);settle();require(d==original,"Live SysEx note undo changed history");
    key(gui::Key::Z,gui::ModCtrl|gui::ModShift);settle();require(d==edited,"Live SysEx note redo changed history");
    require(app.preparedDocument_ && *app.preparedDocument_==edited,"SysEx roll edit never reached prepared playback document");
    app.stop();app.saveTo(output/"sysex-note-update.cwv");require(loadProject(output/"sysex-note-update.cwv")==edited,"Live SysEx edit did not save/reopen");
    shot(futureCC?"future-cc-update":"sysex-note-update");std::cout<<(futureCC?"PASS future CC editor: actual value editing":"PASS SysEx piano roll: actual drawing")<<", playing undo/redo, same DSP/generation and project roundtrip\n";return 0;
}
