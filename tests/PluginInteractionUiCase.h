// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
// Opt-in real instrument regression. Keep the default SF2 channel, just like a new project.
// Observe actual device callbacks, then zero them so a timing run is silent.
static int checkPluginInteraction(const std::filesystem::path &base,const std::filesystem::path &output,
                                  const std::filesystem::path &fixture,bool pattern) {
    using Clock=std::chrono::steady_clock;
    using namespace std::chrono_literals;
    std::filesystem::create_directories(output);
    nlohmann::json report;
    const auto write=[&]{std::ofstream(output/"interaction.json")<<report.dump(2)<<'\n';};
    try{
        struct Tap final:AudioCallbackObserver {
            const AudioEngine *engine=nullptr;
            std::uint64_t position=0;
            std::atomic<std::int64_t> first{0},firstPlayback{0};
            std::atomic<bool> checkSilence{false};
            std::atomic<float> emptyPeak{0};
            std::atomic<std::uint64_t> lastSound{0};
            void enter() noexcept override {position=engine->position();}
            void leave(float *pcm,std::uint32_t count) noexcept override {
                // Song audition and transport use one device. A late preview
                // block must never count as the first transport sample.
                auto &time=position==engine->position()?first:firstPlayback;
                if(!time.load())for(std::size_t i=0;i<2*count;++i){
                    if(std::abs(pcm[i])>1.e-5f){
                        time=std::chrono::duration_cast<std::chrono::microseconds>(Clock::now().time_since_epoch()).count();
                        break;
                    }
                }
                if(checkSilence.load(std::memory_order_acquire) && position!=engine->position()){
                    auto peak=emptyPeak.load(std::memory_order_relaxed);
                    auto last=lastSound.load(std::memory_order_relaxed);
                    for(std::size_t i=0;i<2*count;++i){
                        const auto sample=std::abs(pcm[i]);
                        if(sample>1.e-5f)last=position+i/2+1;
                        peak=std::max(peak,sample);
                    }
                    lastSound.store(last,std::memory_order_relaxed);
                    emptyPeak.store(peak,std::memory_order_release);
                }
                std::fill_n(pcm,2*count,0.f);
            }
        } songTap,patTap;
        gui::Font font;
        font.load(base/"resources/fonts/CentweaveSansSC-Regular.ttf");
        gui::Gui gui(font);
        PluginTestOwner windowOwner(true);
        auto shell=std::make_unique<AppShell>(base,output/"user-data",true,true);
        auto &app=*shell;
        require(bool(app.device_),"The timing test needs a playback device");
        const bool useMidi=GetEnvironmentVariableW(L"CW_TEST_STARTUP_MIDI",nullptr,0)>0;
        const bool injectMidi=GetEnvironmentVariableW(L"CW_TEST_MIDI_KEY",nullptr,0)>0;
        app.startupMidiPending_=useMidi && !injectMidi;
        app.isolatePlugins_=true;
        app.configureUi(Language::English,true,false);
        songTap.engine=&app.engine_;
        patTap.engine=&app.auditionEngine_;
        app.device_->attachObserver(&songTap);
        const bool showEditor=GetEnvironmentVariableW(L"CW_TEST_OPEN_EDITOR",nullptr,0)>0;
        const bool early=GetEnvironmentVariableW(L"CW_TEST_EARLY_INPUT",nullptr,0)>0;
        if(useMidi || injectMidi){
            app.auditionDevice_=std::make_unique<MiniaudioBackend>(app.auditionEngine_,app.audioSettings_);
            app.auditionDevice_->attachObserver(&patTap);
        }
        const auto start=Clock::now();
        const auto elapsed=[](auto t){return std::chrono::duration<double,std::milli>(Clock::now()-t).count();};
        const auto heard=[](const auto &time,auto t){
            return double(time.load()-std::chrono::duration_cast<std::chrono::microseconds>(t.time_since_epoch()).count())/1000.;
        };
        double longest=0;
        const auto frame=[&]{
            if(!showEditor)app.pendingPluginEditorId_.clear();
            const auto t=Clock::now();
            windowOwner.pump();
            gui.beginFrame({},1440,900,elapsed(start)/1000.);
            app.draw(gui);
            gui.endFrame();
            longest=std::max(longest,elapsed(t));
            require(!app.pluginFailure_,app.status_.c_str());
        };
        const auto until=[&](auto ready){
            const auto deadline=Clock::now()+45s;
            while(!ready()){
                frame();
                if(Clock::now()>deadline){
                    report["timeoutFrameMs"]=longest;
                    throw std::runtime_error("Timeout: "+app.status_);
                }
                std::this_thread::sleep_for(3ms);
            }
        };
        frame();
        if(injectMidi){
            app.replaceMidiInput(MidiInputPort::createLoopback(),"Automatic input",{},true);
            require(!app.midiMonitoring() && !app.midiAudioEngine_,"Idle MIDI port created an audio route");
        }
        report["midi"]=bool(app.midiInput_);
        report["midiError"]=app.midiError_;
        write();
        auto &doc=app.document_;
        if(GetEnvironmentVariableW(L"CW_TEST_SAMPLER",nullptr,0)){
            auto &source=doc.channels.front();
            source.kind="sampler";
            source.asset.clear();
            app.prepareMainAudio(app.device_->sampleRate(),app.device_->pluginBridgeFrames());
        }
        const auto insert=[&](const std::filesystem::path &path){
            const auto previous=doc.channels.size();
            const auto t=Clock::now();
            longest=0;
            app.addPluginFromPath(path);
            until([&]{return app.pluginImports_.empty() && !app.projectAudioLoad_ && !app.addedAudioPending_;});
            const auto ready=elapsed(t);
            report["midi"]=bool(app.midiInput_);
            report["midiMonitoring"]=app.midiMonitoring();
            report["midiError"]=app.midiError_;
            require(doc.channels.size()==previous+1,app.status_.c_str());
            if(!early)until([&]{return app.pendingPluginEditorId_.empty() && app.openingPluginEditors_.empty();});
            report["imports"].push_back({{"file",pathToUtf8(path.filename())},{"readyMs",ready},
                {"editorMs",elapsed(t)},{"frameMs",longest},{"warming",app.patternWarmupPending()},
                {"editorError",app.pluginEditorIssue_}});
            require(app.engine_.instrument(previous),"Missing imported receiver");
            if(showEditor && !early)require(app.pluginEditorIssue_.empty(),app.pluginEditorIssue_.c_str());
            const auto worker=isolatedStartupTiming(*app.engine_.instrument(previous));
            report["imports"].back()["worker"]={{"launch",worker.launchMs},{"reply",worker.replyMs},
                {"plugin",worker.pluginMs},{"setup",worker.workerSetupMs},{"metadata",worker.metadataMs},
                {"restore",worker.restoreMs},{"origin",worker.inputOriginMs},{"bridge",worker.bridgeSetupMs}};
            write();
        };
        std::array<wchar_t,1024> extra{};
        const auto count=GetEnvironmentVariableW(L"CW_TEST_SECOND_INSTRUMENT",extra.data(),DWORD(extra.size()));
        require(count<extra.size(),"Extra fixture path too long");
        if(count)insert(extra.data());
        auto *earlier=count?app.engine_.instrument(doc.channels.size()-1):nullptr;
        insert(fixture);
        const auto i=doc.channels.size()-1;
        require(!earlier || app.engine_.instrument(i-1)==earlier,"Import rebuilt the previous plugin");
        if(!app.auditionDevice_)app.auditionDevice_=std::make_unique<MiniaudioBackend>(app.auditionEngine_,app.audioSettings_);
        if(!useMidi && !injectMidi)app.auditionDevice_->attachObserver(&patTap);
        if(GetEnvironmentVariableW(L"CW_TEST_REOPEN",nullptr,0)>0){
            const auto file=output/"transport-reopen.cwv";
            const auto saved=Clock::now();
            app.saveTo(file);
            report["saveMs"]=elapsed(saved);
            const auto snapshot=doc.channels[i].pluginState;
            require(!snapshot.empty(),"Saving omitted the plugin state");
            const auto open=Clock::now();
            longest=0;
            app.requestProjectAction(AppShell::ProjectAction::Open,file);
            if(app.pendingProjectPopup_)app.resolveProjectAction(AppShell::SaveChoice::Discard,{});
            const auto callMs=elapsed(open);
            until([&]{return app.preparedDocument_ && !app.projectAudioLoad_ && !app.addedAudioPending_;});
            require(doc.channels.at(i).pluginState==snapshot && app.engine_.instrument(i),
                    "Saved instrument was not restored");
            report["reopen"]={{"stateBytes",snapshot.size()},{"openMs",callMs},{"readyMs",elapsed(open)},{"frameMs",longest}};
            write();
            // Loading selects the first rack entry. Process the instrument
            // selection before opening its editor or waiting for a spare.
            app.selectChannel(i);
            frame();
            if(showEditor){
                app.pendingPluginEditorId_=doc.channels[i].id;
                if(!early)until([&]{return app.pendingPluginEditorId_.empty() && app.openingPluginEditors_.empty();});
            }
        }
        auto *main=app.engine_.instrument(i);
        app.selectChannel(i);
        app.setPatternTransport(pattern);
        app.loop_=true;
        std::array<wchar_t,1024> fxPath{};
        const auto fxCount=GetEnvironmentVariableW(L"CW_TEST_INSERT",fxPath.data(),DWORD(fxPath.size()));
        require(fxCount<fxPath.size(),"Effect path too long");
        if(fxCount){
            const auto bus=std::size_t(doc.channels[i].mixer);
            const auto prior=doc.mixer.at(bus).effects.size();
            const auto startFx=Clock::now();
            longest=0;
            app.queuePluginImport({fxPath.data(),AppShell::PluginDestination::Effect,{},bus});
            until([&]{return app.pluginImports_.empty() && !app.projectAudioLoad_ && !app.addedAudioPending_;});
            require(doc.mixer.at(bus).effects.size()>prior,app.status_.c_str());
            report["fx"]={{"readyMs",elapsed(startFx)},{"frameMs",longest},{"same",app.engine_.instrument(i)==main}};
            write();
            require(app.engine_.instrument(i)==main,"Effect insert replaced an existing instrument");
            if(!early)until([&]{return !app.patternWarmupPending();});
        }
        const auto channel=doc.channels[i];
        const bool curve=GetEnvironmentVariableW(L"CW_TEST_CURVE",nullptr,0)>0;
        const bool pedal=GetEnvironmentVariableW(L"CW_TEST_MIDI_PEDAL",nullptr,0)>0;
        if(injectMidi){
            const auto send=[&](unsigned message){
                auto timestamp=std::uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(
                    Clock::now().time_since_epoch()).count());
                require(app.midiInput_ && app.midiInput_->inject({message,0,timestamp}),"MIDI loopback rejected input");
            };
            if(GetEnvironmentVariableW(L"CW_TEST_WARM_INPUT",nullptr,0)){
                const auto warm=Clock::now();
                until([&]{return app.midiPreload_ && app.midiPreloadTrack_==doc.channels[i].id &&
                                  app.midiPreload_->ready();});
                report["warmMs"]=elapsed(warm);
            }
            longest=0;
            songTap.first=patTap.first=0;
            const auto at=Clock::now();
            if(pedal)send(0x7f40b0);
            send(0x604590);
            until([&]{return app.midiMonitoring() && app.midiLastHz_==440 &&
                             (songTap.first.load() || patTap.first.load());});
            report["firstMidi"]={{"delayMs",elapsed(at)},{"frameMs",longest},{"main",app.midiMain_}};
            write();
            send(0x004580);
            if(pedal){
                frame();
                require(app.midiPerformance_.voices()!=0,"Pedal failed to hold the first note");
                send(0x0040b0);
            }
            until([&]{return !app.midiPerformance_.voices();});
            require(app.midiInput_ && app.midiError_.empty(),"First MIDI note lost its input route");
            for(int n=0;n<10;++n){frame();std::this_thread::sleep_for(12ms);}
        }
        auto &tap=pattern?patTap:songTap;
        auto &engine=pattern?app.auditionEngine_:app.engine_;
        std::optional<PluginParameter> editedEffect;
        IInstrument *firstEffect=nullptr;
        for(int pass=0;pass<5;++pass){
            longest=0;
            if(pass==1 && GetEnvironmentVariableW(L"CW_TEST_APPEND_AFTER_PLAY",nullptr,0)){
                insert(fixture);
                app.selectChannel(i);
                require(app.engine_.instrument(i)==main,"Appending a channel replaced a played instrument");
                require(!app.patternWarmupPending(),"Appending a channel reloaded a parked effect");
            }
            if(fxCount && pass==2 && GetEnvironmentVariableW(L"CW_TEST_FX_EDIT",nullptr,0)){
                auto *fx=app.engine_.effect(channel.mixer,0);
                require(fx,"No project effect after transport");
                const bool processing=app.playing_ || app.enginePreviewing_;
                report["fx"]["processing"]=processing;
                report["fx"]["running"]=app.device_->running();
                write();
                const auto parameters=fx->parameterSnapshot();
                for(const auto &parameter:parameters){
                    if(parameter.readOnly || parameter.programSelector || parameter.hidden)continue;
                    auto value=parameter.value<.48?.75:.25;
                    if(processing)require(fx->setLiveParameter(parameter.id,value),"Effect parameter could not be queued");
                    else fx->setParameter(parameter.id,value);
                    app.engine_.rememberEffectManualParameter(channel.mixer,0,parameter.id,value);
                    app.rememberEffectTweak(channel.mixer,0,parameter.id,value);
                    editedEffect=parameter;
                    editedEffect->value=value;
                    app.pendingPatternSync_.insert(fx);
                    app.pluginStateUnsaved_=true;
                    break;
                }
                require(bool(editedEffect),"No writable effect parameter");
            }
            const auto before=doc;
            auto &notes=doc.patterns.front().notes;
            if(!pass){
                doc.clips.front().channelId=channel.id;
                doc.clips.front().length=Beat(4);
                notes.clear();
                notes.push_back({newId(),Beat{},Beat(2),Pitch{PitchBinding::AbsoluteHz,standardHz(60)},.8,channel.id});
            }else if(pass==1){
                notes.front().pitch.value=standardHz(62);
            }else if(pass==2){
                for(const double ratio:{1.25,1.5})
                    notes.push_back({newId(),Beat{},Beat(2),Pitch{PitchBinding::AbsoluteHz,standardHz(62)*ratio},.8,channel.id});
            }else if(pass==3){
                doc.channels[i].pan=-.42;
                doc.channels[i].gain=.59;
                doc.mixer[channel.mixer].gain=.77;
            }
            if(curve){
                if(!pass)doc.automation.push_back({newId(),channel.id,"gainDb",true,false,
                    {{newId(),Beat{},-3.},{newId(),Beat(2),-6.}}});
                else doc.automation.back().points.front().value=-3.-pass;
            }
            songTap.first=patTap.first=0;
            const auto click=Clock::now();
            app.keyboardOn(notes.front().pitch.value);
            const auto clickMs=elapsed(click);
            require(app.keyboardId_!=0,app.status_.c_str());
            const bool previewMain=app.keyboardMain_;
            until([&]{return (previewMain?songTap:patTap).first.load()!=0;});
            const auto audition=heard((previewMain?songTap:patTap).first,click);
            const auto edit=Clock::now();
            app.keyboardOff();
            app.syncRollArrangement(before);
            app.changed(Document(before),true);
            const auto editMs=elapsed(edit);
            const bool waiting=app.patternWarmupPending();
            tap.firstPlayback=0;
            const auto play=Clock::now();
            app.toggleTransport();
            const auto playMs=elapsed(play);
            until([&]{
                return (pattern?app.auditioning_:app.playing_) && engine.position()>=4800 &&
                       engine.channelPeak(i)>.0001f && tap.firstPlayback.load();
            });
            const auto audible=heard(tap.firstPlayback,play);
            const bool owner=engine.instrument(i)==main;
            if(fxCount){
                auto *fx=engine.effect(channel.mixer,0);
                require(fx,"Missing effect on playback");
                if(!firstEffect)firstEffect=fx;
                report["fx"]["reused"]=firstEffect==fx;
                require(firstEffect==fx,"A compatible edit rebuilt the effect instance");
            }
            if(editedEffect){
                const auto values=firstEffect->parameterSnapshot();
                const auto p=std::ranges::find(values,editedEffect->id,&PluginParameter::id);
                require(p!=values.end() && std::abs(p->value-editedEffect->value)<.001,
                        "Effect standby ignored an editor change");
            }
            const auto stop=Clock::now();
            app.toggleTransport();
            const auto stopMs=elapsed(stop);
            const bool same=app.engine_.instrument(i)==main;
            report["passes"].push_back({{"pass",pass},{"clickMs",clickMs},{"clickSoundMs",audition},
                {"editMs",editMs},{"playMs",playMs},{"soundMs",audible},{"stopMs",stopMs},{"frameMs",longest},
                {"warming",waiting},{"previewMain",previewMain},{"playedMain",owner},{"retained",same}});
            write();
            require(same,"An ordinary edit replaced the main receiver");
            if(pattern && !pass && isPatternSourceSlot(engine.instrument(i))){
                auto copy=doc;
                engine.captureExportStates(copy);
                require(copy.channels[i].pluginState==doc.channels[i].pluginState,
                        "Inactive PAT layout overwrote the project preset");
            }
            if(injectMidi && !pedal)require(!app.midiMonitoring(),"Released keyboard kept a private automatic route active");
            if(!app.midiMonitoring()){
                require(previewMain,"Keyboard audition created a preview copy");
                require(owner && !waiting,"Compatible first playback must use the ready plugin without another warmup");
            }
        }
        if(early)until([&]{return app.pendingPluginEditorId_.empty() && app.openingPluginEditors_.empty();});
        if(GetEnvironmentVariableW(L"CW_TEST_EMPTY_REPLAY",nullptr,0)){
            // Clear the opening chord. Keep a later event so an empty PAT
            // is playable. Use only effects whose silent input is silent.
            auto before=doc;
            auto &notes=doc.patterns.front().notes;
            notes.clear();
            notes.push_back({newId(),Beat(3),Beat(1),Pitch{PitchBinding::AbsoluteHz,440.},.8,channel.id});
            app.syncRollArrangement(before);
            app.changed(std::move(before),true);
            tap.firstPlayback=0;
            tap.checkSilence.store(true,std::memory_order_release);
            app.toggleTransport();
            const auto &device=pattern?app.auditionDevice_:app.device_;
            const auto rate=device->sampleRate();
            until([&]{return (pattern?app.auditioning_:app.playing_) && engine.position()>=rate*1.35;});
            tap.checkSilence.store(false,std::memory_order_release);
            report["emptyRestartPeak"]=tap.emptyPeak.load();
            report["lastSoundFrame"]=tap.lastSound.load();
            report["rate"]=rate;
            report["bridgeFrames"]=device->pluginBridgeFrames();
            report["latencyFrames"]=engine.latencyFrames();
            if(fxCount){
                const auto *fx=engine.effect(channel.mixer,0);
                require(fx,"Insert lost on empty restart");
                report["fx"]["latencyFrames"]=fx->latencyFrames();
            }
            // Also check that the new note still sounds, before the next loop.
            until([&]{return tap.firstPlayback.load() || engine.position()>=rate*1.95;});
            report["laterNoteHeard"]=tap.firstPlayback.load()!=0;
            app.toggleTransport();
            require(tap.emptyPeak.load()<1.e-5f,"Old sound survived Stop and an empty restart");
            require(report["laterNoteHeard"]==true,"The first new note after Stop was lost");
        }
        require(app.midiError_.empty(),app.midiError_.c_str());
        report["passed"]=true;
    }catch(const std::exception &error){
        report["error"]=error.what();
        report["passed"]=false;
    }
    write();
    return report["passed"]==true?0:1;
}
