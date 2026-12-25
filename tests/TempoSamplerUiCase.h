// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
// Included by UiTests::run; drives the production sampler settings widgets.
        if(test=="tempo-sampler" || test.starts_with("tempo-sampler-device")){
            const auto source=std::filesystem::absolute(output/"tempo-source.wav");SF_INFO info{};info.channels=2;info.samplerate=48000;info.format=SF_FORMAT_WAV|SF_FORMAT_FLOAT;
#ifdef _WIN32
            auto *file=sf_wchar_open(source.c_str(),SFM_WRITE,&info);
#else
            auto *file=sf_open(source.c_str(),SFM_WRITE,&info);
#endif
            require(file,"Cannot write tempo UI source");std::vector<float> pcm(48000*4);for(unsigned n=0;n<48000*2;++n)pcm[n*2]=pcm[n*2+1]=float(.15*std::sin(2*3.14159265358979323846*431.25*n/48000));const auto count=sf_writef_float(file,pcm.data(),48000*2);const auto closed=sf_close(file);require(count==48000*2 && !closed,"Tempo UI source incomplete");
            app.document_=Document{};auto &channel=app.document_.channels[0];channel.kind="sampler";channel.asset=pathToUtf8(source);channel.name="Tempo audio";channel.sampler.rootHz=431.25;app.document_.bpm=150;Note note;note.id=newId();note.pitch.value=431.25;note.duration=Beat(4);app.document_.patterns[0].notes={note};app.history_=History{};app.channelIndex_=app.patternIndex_=0;
#ifdef _WIN32
            if(test.starts_with("tempo-sampler-device")){
                const bool burst=test.ends_with("-burst");
                const bool sustained=!burst && test!="tempo-sampler-device";
                const bool doubleSpeed=test.starts_with("tempo-sampler-device-double");
                const bool unison=test.ends_with("-unison");
                const bool trace=test.ends_with("-trace");
                const bool transposed=test.ends_with("-transposed") || test.ends_with("-transposed-trace");
                const bool halfSpeed=test.ends_with("-half") || test.ends_with("-half-trace");
                const double ratio=burst || halfSpeed?.5:doubleSpeed?2.:1.;
                const unsigned voices=sustained?8:1;
                struct MutedOutput final:AudioCallbackObserver {
                    AudioEngine *burstEngine=nullptr;
                    std::uint64_t burstBegin=0,burstEnd=0,callbackBegin=0;
                    unsigned burstSpacing=0;
                    std::atomic<unsigned> audibleFrames{0},invalidSamples{0},burstNotesHeard{0};

                    using WallClock=std::chrono::steady_clock;
                    struct TraceRow {
                        std::uint64_t frame=0,endFrame=0,wallNs=0,cycles=0;
                        std::uint32_t frames=0,firstCpu=0,lastCpu=0;
                        bool cyclesValid=false;
#ifdef CW_TEMPO_STAGE_TRACE
                        tempoTrace::Callback stages{};
#endif
                    };
                    AudioEngine *traceEngine=nullptr;
                    std::vector<TraceRow> traceRows;
                    std::size_t traceCount=0,traceOverflow=0;
                    WallClock::time_point traceStarted{};
                    ULONG64 cyclesBefore=0;
                    bool cycleStartValid=false;
                    static std::uint32_t cpuIndex() noexcept {
                        PROCESSOR_NUMBER processor{};
                        GetCurrentProcessorNumberEx(&processor);
                        return (std::uint32_t(processor.Group)<<8) | processor.Number;
                    }
                    void enter() noexcept override {
                        if(burstEngine)callbackBegin=burstEngine->capturePosition();
                        if(traceEngine && traceCount<traceRows.size()) {
                            auto &row=traceRows[traceCount];
                            row.frame=traceEngine->capturePosition();
                            row.firstCpu=cpuIndex();
                            cycleStartValid=QueryThreadCycleTime(GetCurrentThread(),&cyclesBefore)!=0;
                            traceStarted=WallClock::now();
#ifdef CW_TEMPO_STAGE_TRACE
                            tempoTrace::callback=&row.stages;
#endif
                        }
                    }
                    void leave(float *samples,std::uint32_t frames) noexcept override {
#ifdef CW_TEMPO_STAGE_TRACE
                        tempoTrace::callback=nullptr;
#endif
                        if(traceEngine){
                            if(traceCount<traceRows.size()){
                                const auto elapsed=WallClock::now()-traceStarted;
                                ULONG64 cyclesAfter=0;
                                auto &row=traceRows[traceCount++];
                                row.cyclesValid=QueryThreadCycleTime(GetCurrentThread(),&cyclesAfter)!=0 &&
                                    cycleStartValid && cyclesAfter>=cyclesBefore;
                                row.wallNs=std::chrono::duration_cast<std::chrono::nanoseconds>(elapsed).count();
                                row.cycles=row.cyclesValid?cyclesAfter-cyclesBefore:0;
                                row.frames=frames;
                                row.endFrame=traceEngine->capturePosition();
                                row.lastCpu=cpuIndex();
                            }else ++traceOverflow;
                        }
                        const bool progressing=burstEngine &&
                            burstEngine->capturePosition()==callbackBegin+frames;
                        unsigned audible=0,invalid=0;
                        for(unsigned i=0;i<frames;++i){
                            const auto left=samples[2*i],right=samples[2*i+1];
                            invalid+=!std::isfinite(left)+!std::isfinite(right);
                            audible+=std::abs(left)>1e-6f || std::abs(right)>1e-6f;
                        }
                        if(progressing){
                            const auto end=std::min(callbackBegin+frames,burstEnd);
                            unsigned heard=0;
                            for(auto at=std::max(callbackBegin,burstBegin);at<end;++at){
                                const auto i=2*(at-callbackBegin);
                                if(std::abs(samples[i])>1e-6f || std::abs(samples[i+1])>1e-6f)
                                    heard|=1u<<((at-burstBegin)/burstSpacing);
                            }
                            if(heard)burstNotesHeard.fetch_or(heard,std::memory_order_relaxed);
                        }
                        audibleFrames.fetch_add(audible,std::memory_order_relaxed);
                        invalidSamples.fetch_add(invalid,std::memory_order_relaxed);
                        std::fill_n(samples,std::size_t(frames)*2,0.f);
                    }
                } observed;
                if(trace){
                    observed.traceEngine=&app.engine_;
                    observed.traceRows.resize(4096);
                }
                app.device_=std::make_unique<MiniaudioBackend>(app.engine_);
                auto &device=*app.device_;
                struct DetachObserver {
                    AppShell &app;
                    ~DetachObserver(){
                        if(app.device_ && app.device_->stop())app.device_->attachObserver(nullptr);
                        else app.device_.reset();
                    }
                } detach{app};
                device.attachObserver(&observed);
                device.enableTiming(true);
                const auto rate=static_cast<unsigned>(device.sampleRate());
                const auto openingFrames=device.playbackServiceFrames();
                const auto period=unsigned(std::ceil(device.period()*device.sampleRate()/device.nativeSampleRate()));
                require(period>32,"Audio service period is too small for the onset fixture");
                app.document_.bpm=120;
                channel.sampler.tempoSync=true;
                channel.sampler.sourceBpm=100;
                channel.sampler.tempoVoices=voices;
                app.loop_=false;
                auto &notes=app.document_.patterns[0].notes;
                notes.front().duration=Beat(period,rate);
                Note second=notes.front();
                second.id=newId();
                const auto secondFrame=2*period+period/2;
                second.start=Beat(2*secondFrame+1,rate);
                notes.push_back(second);
                const auto thirdFrame=std::max(openingFrames,secondFrame)+8*period;
                Note third=second;
                third.id=newId();
                third.start=Beat(2*thirdFrame+1,rate);
                third.duration=Beat(2,1);
                notes.push_back(third);
                if(sustained){
                    if(!fixture.empty())channel.asset=pathToUtf8(std::filesystem::absolute(fixture));
                    app.document_.bpm=120*ratio;
                    app.document_.clips[0].length=Beat(32);
                    channel.sampler.sourceBpm=120;
                    channel.sampler.loop=true;
                    channel.sampler.rootHz=440;
                    channel.sampler.attack=channel.sampler.decay=0;
                    channel.sampler.sustain=1;
                    notes.clear();
                    for(unsigned index=0;index<voices;++index){
                        Note held;
                        held.id=newId();
                        held.duration=Beat(32);
                        const unsigned semitones=unison?0:transposed?1+index%2:index%3;
                        held.pitch={PitchBinding::AbsoluteHz,440*std::exp2(double(semitones)/12)};
                        held.velocity=.0625;
                        notes.push_back(held);
                    }
                }
                constexpr unsigned burstNotes=8,spacing=32;
                const auto burstFrame=std::max(rate/5,openingFrames+8*period);
                if(burst){
                    observed.burstEngine=&app.engine_;
                    observed.burstBegin=burstFrame;
                    observed.burstEnd=burstFrame+burstNotes*spacing;
                    observed.burstSpacing=spacing;
                    if(!fixture.empty()){
                        channel.asset=pathToUtf8(std::filesystem::absolute(fixture));
                        // Use the already sounding part of the CC0 piano for sub-ms notes.
                        channel.sampler.startSeconds=.002;
                    }
                    app.document_.bpm=60;
                    channel.sampler.sourceBpm=120;
                    channel.sampler.loop=true;
                    channel.sampler.attack=channel.sampler.decay=channel.sampler.release=0;
                    channel.sampler.sustain=1;
                    notes.resize(1);
                    notes.front().duration=Beat(period,rate);
                    for(unsigned i=0;i<burstNotes;++i){
                        Note rapid=notes.front();
                        rapid.id=newId();
                        rapid.start=Beat(burstFrame+i*spacing,rate);
                        rapid.duration=Beat(spacing-1,rate);
                        rapid.pitch.value=405.+i*11;
                        notes.push_back(std::move(rapid));
                    }
                }
#ifdef CW_TEMPO_INVERSE_WORKER
                const auto inverseBefore=TempoInverseWorker::stats();
#endif
                const auto targetFrame=burst ? burstFrame+burstNotes*spacing+10*period
                    : sustained ? rate*6u : thirdFrame+12*period;
                app.play();
                auto *sampler=dynamic_cast<SamplerInstrument *>(app.engine_.instrument(0));
                require(app.playing_ && sampler,"Device did not start Tempo sampler playback");
                const auto deadline=std::chrono::steady_clock::now()+std::chrono::seconds(sustained?12:3);
                while(app.engine_.capturePosition()<targetFrame &&
                      std::chrono::steady_clock::now()<deadline && device.running())
                    std::this_thread::sleep_for(std::chrono::milliseconds(2));
                require(app.engine_.capturePosition()>=targetFrame && device.running(),
                        "Device fixture did not reach the target frame");
                require(device.stop(),"Could not stop device after the Tempo probe");
                if(sustained)require(sampler->logicalVoices()==voices,"Device did not sustain all eight sampler voices");
                const auto stats=sampler->tempoOnsetPoolStats();
                const auto timing=device.callbackTiming();
                const auto events=device.deviceEvents();
                if(sustained){
                    if(trace){
                        require(!observed.traceOverflow && observed.traceCount==timing.callbacks,
                                "Tempo callback trace lost timing samples");
                        std::ofstream table(output/"callback-trace.csv");
                        require(bool(table),"Cannot open Tempo callback trace");
                        table<<"frame,endFrame,frames,wallNs,cycles,cyclesValid,firstCpu,lastCpu";
#ifdef CW_TEMPO_STAGE_TRACE
                        for(const auto name:tempoTrace::stageNames)
                            table<<','<<name<<"Ns,"<<name<<"Steps,"<<name<<"Lanes";
                        tempoTrace::Callback stageTotals{};
#endif
                        table<<'\n';
                        std::size_t progressing=0;
                        for(std::size_t i=0;i<observed.traceCount;++i){
                            const auto &row=observed.traceRows[i];
                            const bool advances=row.endFrame==row.frame+row.frames;
                            if(advances)
                                require(row.cyclesValid && row.cycles>0 && row.wallNs>0,
                                        "Advancing Tempo callback has an invalid timing sample");
                            progressing+=advances;
                            table<<row.frame<<','<<row.endFrame<<','<<row.frames<<','<<row.wallNs<<','
                                 <<row.cycles<<','<<row.cyclesValid<<','<<row.firstCpu<<','<<row.lastCpu;
#ifdef CW_TEMPO_STAGE_TRACE
                            std::uint64_t stageNs=0;
                            for(std::size_t stage=0;stage<row.stages.size();++stage){
                                const auto &times=row.stages[stage];
                                stageNs+=times.nanoseconds;
                                stageTotals[stage].steps+=times.steps;
                                stageTotals[stage].lanes|=times.lanes;
                                table<<','<<times.nanoseconds<<','<<times.steps<<','<<times.lanes;
                            }
                            require(stageNs<=row.wallNs,"Tempo stage timers overlapped or exceeded the callback");
#endif
                            table<<'\n';
                        }
#ifdef CW_TEMPO_STAGE_TRACE
                        for(const auto &total:stageTotals)
                            require(total.steps && (total.lanes&255u)==255u,"Tempo stage trace did not span all prepared voices");
#endif
                        table.close();
                        require(bool(table) && progressing>=500,"Tempo callback trace lacks advancing audio");
                        std::cout<<"TEMPO_CALLBACK_TRACE rows="<<observed.traceCount<<" advancing="<<progressing
                                 <<" hop="<<unsigned(rate*.01)<<std::endl;
                    }
#ifdef CW_TEMPO_INVERSE_WORKER
                    const auto inverse=TempoInverseWorker::stats();
                    std::cout<<"TEMPO_INVERSE_WORKER offered="<<inverse.offered-inverseBefore.offered
                             <<" taken="<<inverse.taken-inverseBefore.taken
                             <<" missed="<<inverse.missed-inverseBefore.missed
                             <<" full="<<inverse.full-inverseBefore.full<<'\n';
#endif
                    constexpr double targetLoad=.7;
                    const auto p999=timing.percentile(.999);
                    // The histogram rounds upward. Exclude the bin spanning the target
                    // to get a lower bound on callbacks that exceeded the budget.
                    const auto aboveTarget=timing.histogram.begin()+std::size_t(std::ceil(targetLoad*1024))+1;
                    const auto overTargetMin=std::accumulate(aboveTarget,timing.histogram.end(),std::uint64_t{});
                    const auto mappedVoices=unison?0:transposed?voices:voices-(voices+2)/3;
                    std::cout<<"TEMPO_DEVICE_SUSTAIN ratio="<<ratio<<" voices="<<voices
                             <<" mappedVoices="<<mappedVoices<<" rate="<<rate<<" nativePeriod="<<device.period()
                             <<" frames="<<timing.frames<<" callbacks="<<timing.callbacks
                             <<" preparedStarts="<<sampler->preparedTempoStarts()
                             <<" preparationMisses="<<sampler->tempoPreparationMisses()
                             <<" maxNs="<<timing.maxNs<<" overFullPeriod="<<timing.overBudget
                             <<" p95LoadUpperBound="<<timing.percentile(.95)
                             <<" p99LoadUpperBound="<<timing.percentile(.99)
                             <<" p999LoadUpperBound="<<p999<<" targetLoad="<<targetLoad
                             <<" overTargetMin="<<overTargetMin
                             <<" maxLoad="<<timing.maxLoad<<" audibleFrames="<<observed.audibleFrames.load()
                             <<" outputMuted=1"<<std::endl;
                    require(timing.coherent && timing.callbacks>=500 && !timing.invalid &&
                            sampler->preparedTempoStarts()==voices && !sampler->tempoPreparationMisses() &&
                            observed.audibleFrames.load()>rate && !observed.invalidSamples.load() &&
                            !app.engine_.takePluginProcessingError() && events.started==1 &&
                            !events.unexpectedStops && !events.rerouted && !events.interruptionBegan,
                            "Device sustain probe did not cover all prepared voices");
                    return p999>=targetLoad || timing.overBudget ? 1 : 0;
                }
                if(burst){
                    std::cout<<"TEMPO_DEVICE_BURST rate="<<rate<<" nativePeriod="<<device.period()
                             <<" at="<<burstFrame<<" spacing="<<spacing<<" voices="<<voices
                             <<" preparedStarts="<<sampler->preparedTempoStarts()
                             <<" preparationMisses="<<sampler->tempoPreparationMisses()
                             <<" backgroundTaken="<<stats.taken<<" callbacks="<<timing.callbacks
                             <<" overFullPeriod="<<timing.overBudget<<" maxNs="<<timing.maxNs
                             <<" audibleFrames="<<observed.audibleFrames.load()
                             <<" burstHeardMask="<<observed.burstNotesHeard.load()<<" outputMuted=1"<<std::endl;
                    require(timing.coherent && timing.callbacks>=10 && !timing.invalid &&
                            observed.burstNotesHeard.load()==((1u<<burstNotes)-1) &&
                            !observed.invalidSamples.load() &&
                            !app.engine_.takePluginProcessingError() && events.started==1 &&
                            !events.unexpectedStops && !events.rerouted && !events.interruptionBegan,
                            "Device burst did not produce a valid audio session");
                    require(sampler->preparedTempoStarts()==burstNotes+1 && stats.taken==burstNotes &&
                            !sampler->tempoPreparationMisses() && !timing.overBudget,
                            "Device burst fell back to synchronous preparation or exceeded its callback period");
                    return 0;
                }
                std::cout<<"TEMPO_DEVICE_ONSETS rate="<<rate<<" nativePeriod="<<device.period()
                         <<" enginePeriod="<<period<<" openingFrames="<<openingFrames<<" secondFrame="<<secondFrame
                         <<" thirdFrame="<<thirdFrame<<" preparedStarts="<<sampler->preparedTempoStarts()
                         <<" preparationMisses="<<sampler->tempoPreparationMisses()
                         <<" backgroundTaken="<<stats.taken<<" callbacks="<<timing.callbacks
                         <<" overFullPeriod="<<timing.overBudget<<" maxNs="<<timing.maxNs
                         <<" audibleFrames="<<observed.audibleFrames.load()<<" outputMuted=1"<<std::endl;
                require(observed.audibleFrames.load()>period && !observed.invalidSamples.load() &&
                        !app.engine_.takePluginProcessingError() && events.started==1 &&
                        !events.unexpectedStops && !events.rerouted && !events.interruptionBegan,
                        "Device Tempo sampler did not produce valid continuous output");
                require(sampler->preparedTempoStarts()==3 && stats.taken>=1 &&
                        !sampler->tempoPreparationMisses(),"Device Tempo sampler used synchronous onset priming");
                return 0;
            }
#endif
            app.openChannelSettings();app.dialogRects_[app.channelSettingsKey()]={400,40,740,800};frame();frame();gui.bringToFront(app.channelSettingsKey());frame();
            auto scrollTo=[&](const char *label){for(unsigned at=0;at<60;++at){app.dialogScroll_[app.channelSettingsKey()]=float(at*60);frame();frame();const auto box=app.dialogRects_[app.channelSettingsKey()];for(const auto *list:gui.drawOrder())for(const auto &cmd:list->commands())if(cmd.type==gui::DrawCmd::Text && std::string_view(list->textData()).substr(cmd.offset,cmd.count)==localized(label,language) && cmd.rect.cy()>box.y+32 && cmd.rect.cy()<box.bottom()-16)return gui::Vec2{cmd.rect.cx(),cmd.rect.cy()};}throw std::runtime_error(std::string("Tempo sampler control not visible: ")+label);};
            const auto original=app.document_;click(scrollTo("Follow project Tempo"));require(app.document_.channels[0].sampler.tempoSync,"Tempo checkbox did not enable playback mode");
            auto number=[&](const char *label,const char *value){const auto row=scrollTo(label);click({app.dialogRects_[app.channelSettingsKey()].x+240,row.y},2);gui::Input input;input.text=value;frame(input);key(gui::Key::Enter);};
            number("Source BPM","100");number("Tempo voices","2");
            click(scrollTo("Sample and region"));
            click(scrollTo("Loop sample"));const auto edited=app.document_;require(edited.channels[0].sampler.sourceBpm==100 && edited.channels[0].sampler.tempoVoices==2 && edited.channels[0].sampler.loop,"Tempo source/voice/loop fields not applied");
            key(gui::Key::Z,gui::ModCtrl);require(!app.document_.channels[0].sampler.loop,"Tempo field undo failed");key(gui::Key::Z,gui::ModCtrl|gui::ModShift);require(app.document_==edited,"Tempo field redo failed");app.dialogScroll_[app.channelSettingsKey()]=160;frame();shot("tempo-settings");
            app.closeChannelSettings();app.loop_=false;app.lowMidi_=63;app.highMidi_=75;app.firstBeat_=0;app.showPianoRoll();frame();
            key(gui::Key::Space);require(app.playing_,"Tempo sampler did not start from UI");std::vector<float> heard(8192);app.engine_.process(heard.data(),4096);require(std::any_of(heard.begin(),heard.end(),[](float value){return std::abs(value)>.005f;}) && !app.engine_.takePluginProcessingError(),"Tempo sampler UI produced no Mixer audio");
            frame();frame();
            const auto label=describePitch(431.25,app.document_.referenceHz,app.flatNames_).name;
            std::optional<gui::Vec2> notePoint;
            for(const auto *list:gui.drawOrder())for(const auto &command:list->commands())if(command.type==gui::DrawCmd::Text &&
                std::string_view(list->textData()).substr(command.offset,command.count)==label &&
                app.rollDropRect_.contains({command.rect.cx(),command.rect.cy()}))notePoint=gui::Vec2{command.rect.cx(),command.rect.cy()};
            require(bool(notePoint),"Sounding Tempo note label not found in piano roll");
            const auto generation=app.engine_.playbackGeneration();
            auto settleEdit=[&](const IInstrument *previous){
                const auto deadline=std::chrono::steady_clock::now()+std::chrono::seconds(5);
                do{
                    frame();require(app.playing_ && app.engine_.playbackGeneration()==generation,"Tempo edit stopped or restarted playback");
                    if(std::chrono::steady_clock::now()>=deadline)
                        throw std::runtime_error("Tempo live edit did not settle: "+app.status_+" "+app.playbackCompileError_);
                    if(app.engine_.playbackUpdatePending())app.engine_.process(heard.data(),256);
                    else if(!app.playbackCompileTicket_ && !app.pendingSourceReplay_ && app.preparedDocument_ &&
                            *app.preparedDocument_==app.document_ && app.engine_.instrument(0)!=previous)break;
                    else {app.engine_.process(heard.data(),32);std::this_thread::sleep_for(std::chrono::milliseconds(1));}
                }while(true);
            };
            const auto *beforeDelete=app.engine_.instrument(0);
            gui::Input remove;remove.mouse=*notePoint;remove.buttons[1]=true;remove.presses[1]=1;frame(remove);
            remove.buttons[1]=false;remove.presses[1]=0;remove.releases[1]=1;frame(remove);frame();
            require(app.document_.patterns[0].notes.empty(),"Piano Roll did not delete the sounding Tempo note");settleEdit(beforeDelete);
            const auto *beforeUndo=app.engine_.instrument(0);
            key(gui::Key::Z,gui::ModCtrl);require(app.document_==edited,"Tempo note undo did not restore the document");settleEdit(beforeUndo);
            std::cout<<"PASS sounding Tempo note UI: piano-roll right-click delete and Undo during continuous playback\n";
            app.stop();
            const auto saved=app.document_;const auto project=std::filesystem::absolute(output/"tempo-ui.cwv");app.fileChooser_=[&](FileDialogKind kind)->std::optional<std::filesystem::path>{return kind==FileDialogKind::ProjectSave?project:std::filesystem::path{};};key(gui::Key::S,gui::ModCtrl|gui::ModShift);require(std::filesystem::is_regular_file(project) && loadProject(project)==saved,"Tempo UI Save As lost settings");app.pendingProjectAction_=AppShell::ProjectAction::Open;app.pendingProjectPath_=project;app.completeProjectAction();require(app.document_==saved,"Tempo sampler project reopen changed data");app.openChannelSettings();frame();frame();gui.bringToFront(app.channelSettingsKey());frame();shot("tempo-reopened");
            require(original.patterns==saved.patterns,"Tempo controls changed original notes");
            // Record from the actual loopback/GUI path while Tempo preparation
            // is blocked, proving monitoring delay never shifts the raw take.
            app.stop();app.loop_=false;app.seekBeat_=0;app.midiCountInBars_=0;app.midiControlInput_.reset();
            app.midiInput_=MidiInputPort::createLoopback();app.midiConnectedName_="Tempo loopback";app.midiDevices_.clear();
            app.saveMidiRecordingAdvance("Tempo loopback",0);app.startMidiRecording();app.refreshMidiAudio();
            require(app.midiTake_ && app.midiAudioEngine_==&app.engine_,"Tempo recording did not attach its input session");
            const auto epoch=std::uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch()).count());
            auto stamp=[&](unsigned n){return epoch+(std::uint64_t(n)*1000000000+24000)/48000;};
            std::array<float,1024> monitor{};app.engine_.processInputAt(nullptr,0,monitor.data(),256,epoch);
            auto *sampler=dynamic_cast<SamplerInstrument *>(app.engine_.instrument(0));require(sampler,"Tempo recording source lost sampler");
            const TempoOnset blockers[]={{990001,990,0,0,0,431.25,0,true},{990002,990,0,0,0,440,0,true}};
            for(const auto &key:blockers){require(sampler->requestTempoOnset(key),"Cannot block recording preparation");const auto until=std::chrono::steady_clock::now()+std::chrono::seconds(3);while(!sampler->readyTempoOnset(key)){require(std::chrono::steady_clock::now()<until,"Recording preparation blocker timed out");std::this_thread::sleep_for(std::chrono::milliseconds(1));}}
            require(app.midiInput_->inject({144u|(69u<<8)|(100u<<16),0,stamp(329)}) && app.midiInput_->inject({128u|(69u<<8),0,stamp(377)}) && app.midiInput_->inject({176u|(7u<<8)|(80u<<16),0,stamp(400)}),"Tempo recording injection failed");
            app.engine_.processInputAt(nullptr,0,monitor.data(),512,stamp(256));app.midiTick();
            const auto on=app.engine_.midiEventFrameAt(stamp(329)),off=app.engine_.midiEventFrameAt(stamp(377));
            require(std::abs(on-329)<=1 && std::abs(off-377)<=1 && app.engine_.tempoAuditionStatus(0)->waiting,"Monitoring wait changed the recording clock or was not exercised");
            for(const auto &key:blockers)require(sampler->cancelTempoOnset(key),"Cannot unblock recording preparation");
            for(unsigned i=0;i<24;++i){app.engine_.processInputAt(nullptr,0,monitor.data(),512,stamp(768+i*512));std::this_thread::sleep_for(std::chrono::milliseconds(1));}
            const auto tempoStatus=app.engine_.tempoAuditionStatus(0);require(tempoStatus && !tempoStatus->failed && !tempoStatus->waiting && tempoStatus->delayFrames>0 && !sampler->tempoPreparationMisses(),"Tempo recording did not finish its asynchronous onset");
            app.midiPanelOpen_=true;app.dialogRects_["midi"]={260,24,700,800};bool visible=false;
            for(unsigned scroll=0;scroll<30 && !visible;++scroll){app.dialogScroll_["midi"]=float(scroll*60);frame();frame();gui.bringToFront("midi");frame();const auto box=app.dialogRects_["midi"];for(const auto *list:gui.drawOrder())for(const auto &cmd:list->commands())if(cmd.type==gui::DrawCmd::Text && std::string_view(list->textData()).substr(cmd.offset,cmd.count)==localized("Tempo audition delay",language) && cmd.rect.cy()>box.y+32 && cmd.rect.cy()<box.bottom()-16)visible=true;}
            require(visible,"Localized Tempo audition delay was not visible in MIDI panel");shot("tempo-audition-delay");app.midiPanelOpen_=false;
            app.finishMidiRecording(true);const auto &take=app.document_.patterns.back();const TempoMap tempo(saved);
            require(take.notes.size()==1 && std::abs(take.notes[0].start.value()-tempo.beatAt(double(on)/48000))<1e-6 && std::abs(take.notes[0].duration.value()-(tempo.beatAt(double(off)/48000)-tempo.beatAt(double(on)/48000)))<1e-6,"Tempo monitoring delay shifted the recorded note or duration");
            require(std::any_of(take.midiControls.begin(),take.midiControls.end(),[&](const auto &e){return e.controller==7 && e.value==80 && std::abs(e.at.value()-tempo.beatAt(400./48000))<1e-6;}),"Tempo monitoring wait shifted or lost recorded CC");
            app.saveTo(output/"tempo-recorded.cwv");require(loadProject(output/"tempo-recorded.cwv")==app.document_,"Delayed Tempo take failed project roundtrip");
            std::cout<<"TEMPO_GUI_RECORD originalOn="<<on<<" originalOff="<<off<<" auditionDelay="<<tempoStatus->delayFrames<<" language="<<(language==Language::Chinese?"zh":"en")<<'\n';
std::cout<<"PASS tempo sampler GUI: actual enable/source-BPM/polyphony/loop controls, undo-redo, Mixer playback and Save As/reopen; original notes preserved="<<(original.patterns==saved.patterns)<<'\n';return 0;
        }
