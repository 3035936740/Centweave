// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
// Included in UiTests to exercise the transport and the actual export snapshot.
static int checkAudioExportParity(const std::filesystem::path &base,const std::filesystem::path &output,
                                  const std::filesystem::path &fixture) {
    using Scope=AppShell::ExportScope;
    auto dir=std::filesystem::absolute(output);
    // Export deliberately refuses to overwrite an existing file. Preserve prior runs.
    if(std::filesystem::exists(dir/"parity.csv"))dir/=newId();
    std::filesystem::create_directories(dir);
    std::ofstream report(dir/"parity.csv");
    report<<"case,block,frames,latency,livePeak,filePeak,maxError,rmsError\n";
    require(bool(report),"Cannot write parity report");
    enum class Output { Float, Pcm16, Pcm24, Mono, Flac, Tail };
    const auto render=[](AppShell &app,const std::filesystem::path &path) {
        if(path.extension()==".mp4")app.startScorePreviewExport(path);
        else app.startExport(path);
        const auto deadline=std::chrono::steady_clock::now()+std::chrono::seconds(30);
        while(app.exportFuture_.valid() && std::chrono::steady_clock::now()<deadline) {
            app.pluginMainTasks_.pump();
            app.pollExport();
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        if(app.completedExport_!=path)throw std::runtime_error(app.status_);
    };
    const auto hasPlugins=[](const Document &score) {
        return std::ranges::any_of(score.mixer,[](const auto &bus){return !bus.effects.empty();}) ||
            std::ranges::any_of(score.channels,[](const auto &channel){return isPluginKind(channel.kind);});
    };
    const auto waitPreview=[](AppShell &app) {
        const auto deadline=std::chrono::steady_clock::now()+std::chrono::seconds(30);
        while(app.scorePreviewLoad_ && std::chrono::steady_clock::now()<deadline) {
            app.pollScorePreviewLoad();
            app.pluginMainTasks_.pump();
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        if(!app.scorePreviewError_.empty())throw std::runtime_error(app.scorePreviewError_);
        require(!app.scorePreviewLoad_ && app.scorePreviewScene_,"Score preview preparation timed out");
    };
    constexpr double effectPreset=.375,manualGain=.625;
    enum class Edit { None, ReplaceSource, Instrument, Insert, DuringPlayback };
    bool passed=true;
    const auto check=[&](std::string name,const Document &score,Scope scope=AppShell::ExportScope::Song,
                         unsigned block=512,bool isolated=false,Output format=Output::Float,Edit edit=Edit::None) {
        try {
            gui::Font font;
            gui::Gui ui(font);
            auto shell=std::make_unique<AppShell>(base,dir/name,false);
            auto &app=*shell;
            app.headlessAudio_=true;
            app.isolatePlugins_=isolated;
#ifdef _WIN32
            require(!app.offlinePluginWorkerExecutable().empty() && app.pluginWorkerExecutable().empty()==!isolated,
                    "Offline isolation changed the playback worker policy");
#endif
            app.document_=score;
            app.metronome_=app.loop_=false;
            // Compare the same arrangement. Intro silence, outro gain and a
            // separate MIDI soundtrack are deliberate presentation choices.
            const bool compareScore=(scope==Scope::Song && format==Output::Float) || edit==Edit::DuringPlayback;
            const auto openPreview=[&] {
                app.g_=&ui;
                app.scorePreviewOpen_=true;
                app.scorePreviewSettings_.intro=0;
                app.scorePreviewSettings_.outroFade=false;
                app.refreshScorePreview(true);
                waitPreview(app);
            };
            if(edit!=Edit::None && edit!=Edit::DuringPlayback) {
                if(edit==Edit::ReplaceSource)app.document_.channels[0]=Channel{"piano",Channel::defaultPianoName,"sf2",Channel::defaultPianoAsset};
                openPreview();
                app.document_=score;
            }
            const bool pat=scope==Scope::Pattern;
            if(pat)app.playCurrentPattern();
            else {
                if(scope==Scope::Range)app.seekBeat_=score.loopStart.value();
                app.play();
            }
            require(pat?app.auditioning_:app.playing_,"Transport failed to start");
            auto &engine=pat?app.auditionEngine_:app.engine_;
            const bool plugins=hasPlugins(score);
            if(plugins)app.tick();
            const bool automatedEffect=name=="effect-automation" || name=="effect-automation-isolated";
            if(automatedEffect) {
                auto *target=engine.effect(0,0);
                require(target && std::abs(target->parameterSnapshot().at(0).value-effectPreset)<1.e-6,
                        "Automated insert did not start from its preset gain");
                // TestClap exposes one gain. Edit a second instance on the same
                // bus so reusing the whole saved chain cannot pass this check.
                auto *insert=engine.effect(0,1);
                require(insert && engine.editLiveEffectParameter(0,1,insert->parameterSnapshot().at(0),manualGain),
                        "Manual insert gain was rejected");
            }
            // Native editor state can change while the document still holds
            // the original preset. Force a different audible gain on the fixture.
            if(edit==Edit::Instrument || edit==Edit::Insert || edit==Edit::DuringPlayback) {
                auto *plugin=edit==Edit::Insert ? engine.effect(1,0) : engine.instrument(0);
                require(plugin!=nullptr,"No live plugin to edit");
                if(pat && !app.usingProjectSource(0)) {
                    // Mirror pollPluginEditor: only an explicitly edited PAT
                    // receiver owns a preset. Other PAT copies are disposable.
                    const auto &id=score.channels[0].id;
                    require(app.patternPluginEditor(id)==plugin,"Edited the wrong PAT receiver");
                    app.patternPluginEditors_[id]=plugin;
                }
                plugin->setParameter(0,.25);
            }
            // Capture one pass at device rate, including the delay the host trims for a file.
            const auto body=scope==Scope::Range?48000:pat?96000:compilePlayback(score,48000).length;
            const auto frames=std::size_t(body)+(format==Output::Tail?48000:0);
            require(frames && frames<=48000*120,"Unexpected test length");
            // Align every path to the first audible frame, accounting for
            // both the plugin bridge and effect lookahead on that engine.
            const auto capture=[&](AudioEngine &source,bool tickSource,std::size_t lead=0) {
                const auto delay=source.latencyFrames();
                const auto total=lead+frames+delay;
                std::vector<float> samples(2*total);
                for(std::size_t pos=0;pos<total;) {
                    const auto count=unsigned(std::min<std::size_t>(block,total-pos));
                    source.processInputAt(nullptr,0,samples.data()+2*pos,count,1'000'000'000ull+pos*1'000'000'000ull/48000);
                    if(source.takePluginProcessingError())throw std::runtime_error(source.processingErrorReason());
                    pos+=count;
                    if(!plugins)continue;
                    if(pos<lead+frames && pos%(2*block)==0) {
                        if(tickSource)source.mainThreadTick();
                        else app.tick();
                    }
                    // Even direct 32-bit VST2 uses the real-time bridge.
                    std::this_thread::sleep_for(std::chrono::duration<double>(double(count)/48000));
                }
                if(lead)samples.erase(samples.begin(),samples.begin()+2*lead);
                return std::pair{delay,std::move(samples)};
            };
            auto [latency,live]=capture(engine,false);
            if(scope==Scope::Range) {
                const auto first=std::size_t(std::llround(TempoMap(score).secondsAt(score.loopStart.value())*48000));
                // A transport jump resets voices and effects. Check it against a fresh
                // engine at the same position before checking continuous playback.
                app.stop();
                auto fresh=std::make_unique<AudioEngine>();
                fresh->setLoop(false);
                fresh->prepare(score,base,48000,false,app.pluginWorkerExecutable(),512);
                fresh->seek(first,app.audioSettings_.bufferFrames);
                const auto [offset,expected]=capture(*fresh,true);
                fresh->stopProcessing();
                fresh.reset();
                double peak=0,error=0;
                for(std::size_t i=0;i<frames*2;++i) {
                    const double x=live[2*latency+i],y=expected[2*offset+i];
                    require(std::isfinite(x) && std::isfinite(y),"Non-finite audio after seek");
                    peak=std::max(peak,std::abs(x));
                    error=std::max(error,std::abs(x-y));
                }
                require(peak>=1.e-6 && error<=1.e-6,"Range seek differs from a fresh transport");
                // A range export retains pre-range phase, tails and dynamics. Capture
                // the same history on the transport and trim it at the sample boundary.
                app.seekBeat_=0;
                app.play();
                require(app.playing_,"Continuous transport failed to start");
                if(plugins)app.tick();
                auto aligned=capture(engine,false,first);
                latency=aligned.first;
                live=std::move(aligned.second);
            }
            const auto startPreview=[&] {
                app.playScorePreview(0);
                waitPreview(app);
                require(app.scorePreviewPlaying_ && app.scorePreviewAudio_,"Score preview did not start");
            };
            if(edit==Edit::DuringPlayback) {
                openPreview();
                require((pat?app.auditioning_:app.playing_) && !app.scorePreviewAudio_,
                        "Opening preview interrupted playback or accessed a running plugin");
                startPreview();
                require(!app.playing_ && !app.auditioning_,"Preview did not take over playback");
                app.pauseScorePreview();
            } else app.stop();
            // Let stopped plugins publish pending port/latency changes as on the UI thread.
            app.tick();
            const auto checkEffectSnapshot=[&](const Document &snapshot,double expectedGain) {
                const auto gain=[&](std::size_t slot) {
                    const auto &effect=snapshot.mixer.at(0).effects.at(slot);
                    auto restored=makePlugin(std::filesystem::absolute(fixture),48000,effect.index,effect.state);
                    return restored->parameters().at(0).value;
                };
                require(std::abs(gain(0)-expectedGain)<1.e-6,expectedGain==effectPreset ?
                        "Effect automation overwrote the preset gain" : "Inactive automation overwrote the stopped gain");
                require(std::abs(gain(1)-manualGain)<1.e-6,"Effect snapshot lost the manual insert edit");
            };
            if(automatedEffect) {
                // The first process call immediately applies the curve, masking
                // a stale initial gain in TestClap's otherwise identical PCM.
                const auto captureSnapshot=[&](bool mixerAutomation) {
                    const auto before=app.document_;
                    auto snapshot=std::make_shared<Document>();
                    app.startProjectAudioExport([snapshot](Document input) {
                        *snapshot=std::move(input);
                        return std::string{};
                    },mixerAutomation?std::string{}:before.patterns.at(0).id);
                    const auto deadline=std::chrono::steady_clock::now()+std::chrono::seconds(30);
                    while(app.exportCapture_ && std::chrono::steady_clock::now()<deadline) {
                        app.pluginMainTasks_.pump();
                        app.pollExportCapture();
                        std::this_thread::sleep_for(std::chrono::milliseconds(1));
                    }
                    require(!app.exportCapture_,"Effect export snapshot timed out");
                    if(auto error=app.exportFuture_.get();!error.empty())throw std::runtime_error(error);
                    require(app.document_==before,"Effect export snapshot changed the project");
                    return std::move(*snapshot);
                };
                checkEffectSnapshot(captureSnapshot(true),effectPreset);
                // The stopped SONG plan still has the lane. PAT and a SONG
                // with Read disabled must keep the actual stopped setting.
                const auto stoppedState=captureSuspendedProjectPluginState(*engine.effect(0,0));
                const auto stoppedGain=makePlugin(std::filesystem::absolute(fixture),48000,0,stoppedState)->parameters().at(0).value;
                require(std::abs(stoppedGain-effectPreset)>1.e-6,"Fixture did not retain the played gain");
                checkEffectSnapshot(captureSnapshot(false),stoppedGain);
                app.document_.automation.at(0).enabled=false;
                checkEffectSnapshot(captureSnapshot(true),stoppedGain);
                app.document_.automation.at(0).enabled=true;
            }
            const auto path=dir/(name+(format==Output::Flac?".flac":".wav"));
            if(format==Output::Flac)app.exportFormatIndex_=int(AppShell::ExportFormat::Flac);
            if(format==Output::Pcm16)app.exportEncodingIndex_=int(WavEncoding::Pcm16);
            if(format==Output::Pcm24)app.exportEncodingIndex_=int(WavEncoding::Pcm24);
            if(format==Output::Mono)app.exportAudioChannelIndex_=1;
            app.exportScopeIndex_=int(scope);
            require(app.exportTailIndex_==int(AppShell::ExportTail::Trim),"Audio export must default to trimming at the end");
            if(format==Output::Tail) {
                app.exportTailIndex_=int(AppShell::ExportTail::Fixed);
                app.exportTailSeconds_=1.;
            }
            // Cancel between staging the worker commands and consuming replies.
            // The real exports below reuse the same live instances immediately.
            if(name=="playing-plugin" || name=="changed-insert"){
                const auto before=app.document_;
                auto *owner=app.engine_.instrument(0);
                auto *insert=app.engine_.effect(1,0);
                for(const bool video:{false,true}){
                    const auto cancelled=dir/(name+(video?"-cancel.mp4":"-cancel.wav"));
                    auto temp=cancelled;
                    temp+=".tmp";
                    if(video)app.startScorePreviewExport(cancelled);
                    else app.startExport(cancelled);
                    require(app.audioExportActive() && app.exportCapture_ && app.exportFuture_.valid(),
                            "Project export did not stage plugin capture");
                    app.pollExport();
                    require(app.exportCapture_ && app.audioExportActive(),"Export bypassed its stopped graph");
                    app.exportCancel_=true;
                    const auto deadline=std::chrono::steady_clock::now()+std::chrono::seconds(10);
                    while(app.exportFuture_.valid() && std::chrono::steady_clock::now()<deadline){
                        app.pluginMainTasks_.pump();
                        app.pollExport();
                        std::this_thread::sleep_for(std::chrono::milliseconds(1));
                    }
                    require(!app.exportFuture_.valid() && !app.audioExportActive() && !app.exportCapture_ &&
                            app.status_=="Export cancelled" && app.completedExport_.empty() &&
                            !std::filesystem::exists(cancelled) && !std::filesystem::exists(temp) &&
                            app.document_==before && app.engine_.instrument(0)==owner && app.engine_.effect(1,0)==insert,
                            "Snapshot cancellation wrote a file, left a pending job or changed live plugin ownership");
                }
            }
            render(app,path);
            const auto wav=SampleAsset::load(path);
            require(wav.sampleRate==48000 && wav.frames()==frames,"Missing frames or wrong sample rate");
            const auto compare=[&](bool preview,std::size_t delay,std::span<const float> samples) {
                samples=samples.subspan(2*delay);
                // Keep aligned signals for independent checks of third-party instruments.
                if(plugins && !fixture.empty()) {
                    std::ofstream out(dir/(name+(preview?".preview.f32":".live.f32")),std::ios::binary);
                    out.write(reinterpret_cast<const char *>(samples.data()),std::streamsize(samples.size_bytes()));
                    out.close();
                    require(bool(out),"Cannot write audio capture");
                }
                double peak=0,filePeak=0,error=0,squares=0;
                for(std::size_t i=0;i<frames*2;++i) {
                    const double x=format==Output::Mono?.5*(samples[i]+samples[i^1]):samples[i];
                    const double y=wav.stereo[i];
                    require(std::isfinite(x) && std::isfinite(y),"Non-finite audio");
                    peak=std::max(peak,std::abs(x));
                    filePeak=std::max(filePeak,std::abs(y));
                    error=std::max(error,std::abs(x-y));
                    squares+=(x-y)*(x-y);
                }
                report<<name<<(preview?"-preview":"")<<','<<block<<','<<frames<<','<<delay<<','<<peak<<','<<filePeak<<','
                      <<error<<','<<std::sqrt(squares/(2*frames))<<std::endl;
                const double tolerance=format==Output::Pcm16?1./32768:
                    format==Output::Pcm24 || format==Output::Flac?1./8388608:1.e-6;
                if(peak<1.e-6 || error>tolerance)passed=false;
            };
            compare(false,latency,live);
            if(!compareScore)return;
            if(edit==Edit::None)openPreview();
            const auto prepared=app.scorePreviewProject_;
            startPreview();
            if(automatedEffect) {
                require(bool(app.scorePreviewProject_),"Missing effect preview snapshot");
                checkEffectSnapshot(*app.scorePreviewProject_,effectPreset);
            }
            if(edit==Edit::DuringPlayback || (edit==Edit::None && !plugins))
                require(prepared==app.scorePreviewProject_,"Unchanged preview needlessly rebuilt its input");
            const auto [delay,samples]=capture(app.scorePreviewAudio_->engine,true);
            app.pauseScorePreview();
            compare(true,delay,samples);
            // A .cwv fixture may include multiple inserts, sends and master effects.
            // Exercise the actual MP4 bounce in both playback modes as well as
            // capturing the preview. A successful preview alone does not test muxing.
            if(edit!=Edit::None || name=="expression" || name=="quiet-aac" || name=="hot-aac" || name=="instrument" || name=="insert" ||
               fixture.extension()==".cwv") {
                auto &look=app.scorePreviewSettings_;
                look.width=480;look.height=270;look.fps=12;
                render(app,dir/(name+".mp4"));
                if(name=="quiet-aac" || name=="hot-aac") {
                    // Both ends of the floating-point range would be lost
                    // to a direct PCM16 conversion. Decode to float, too.
                    const auto decoded=dir/(name+"-decoded.wav");
                    const auto decode=runProcess(findExecutable("ffmpeg"),{"-nostdin","-v","error","-n",
                        "-i",pathToUtf8(dir/(name+".mp4")),"-map","0:a:0","-c:a","pcm_f32le",pathToUtf8(decoded)},30000);
                    require(decode.started && !decode.timedOut && decode.exitCode==0,"Cannot decode video mix");
                    const auto aac=SampleAsset::load(decoded);
                    require(aac.sampleRate==wav.sampleRate && aac.frames()>=frames,"Incomplete video mix");
                    double peak=0,decodedPeak=0,power=0,decodedPower=0,cross=0;
                    for(std::size_t i=0;i<frames*2;++i){
                        const double x=wav.stereo[i],y=aac.stereo[i];
                        peak=std::max(peak,std::abs(x));
                        decodedPeak=std::max(decodedPeak,std::abs(y));
                        power+=x*x;decodedPower+=y*y;cross+=x*y;
                    }
                    if(name=="quiet-aac")
                        require(peak>1.e-6 && peak<.5/32767,"Quiet fixture does not exercise the PCM16 threshold");
                    else
                        require(peak>2 && decodedPeak>1.5,"Loud video mix was clipped at the PCM16 input");
                    require(decodedPower>.95*power && decodedPower<1.05*power &&
                            cross>.985*std::sqrt(power*decodedPower),"AAC lost the mix or changed its gain");
                }
                if(name=="expression") {
                    // Check the actual presentation defaults as well as the dry comparison.
                    const ScorePreviewSettings defaults;
                    look.intro=defaults.intro;
                    look.outroFade=defaults.outroFade;
                    app.scorePreviewAudio_->seek(0);
                    startPreview();
                    const auto [offset,faded]=capture(app.scorePreviewAudio_->engine,true);
                    app.pauseScorePreview();
                    const auto content=app.scorePreviewScene_->contentSeconds(look.offset);
                    const auto fade=look.outroFadeLength(content);
                    for(std::size_t i=0;i<frames;++i) {
                        const auto gain=fade>0?std::clamp((content-double(i)/48000.)/fade,0.,1.):1.;
                        for(unsigned ch=0;ch<2;++ch)
                            require(std::abs(faded[2*(offset+i)+ch]-wav.stereo[2*i+ch]*gain)<1.e-6,
                                    "Score presentation changed more than the requested outro fade");
                    }
                    render(app,dir/"presentation.mp4");
                    // Seven frames at 30 fps are exactly 11200 audio samples,
                    // but not a whole number of milliseconds. Check the actual
                    // AAC edit length in movie ticks, not the encoded padding.
                    look.intro=0;
                    look.fps=30;
                    look.range={.125,.35};
                    const auto cut=dir/"fractional-cut.mp4";
                    render(app,cut);
                    std::ifstream stream(cut,std::ios::binary);
                    const std::string bytes(std::istreambuf_iterator<char>{stream},{});
                    const auto field=[&](std::string_view atom,std::size_t offset){
                        const auto pos=bytes.rfind(atom);
                        require(pos!=std::string::npos && bytes.size()-pos>=offset+4 &&
                                bytes[pos+4]==0,"Missing version-zero movie header or edit list");
                        std::uint64_t result=0;
                        for(unsigned i=0;i<4;++i)result=result*256+static_cast<unsigned char>(bytes[pos+offset+i]);
                        return result;
                    };
                    const auto scale=field("mvhd",16);
                    require(scale && field("elst",12)*30==7*scale,"AAC edit list truncated the last video frame");
                }
            }
        } catch(const std::exception &e) {
            report<<name<<",ERROR,"<<e.what()<<std::endl;
            passed=false;
        }
    };
    Document dry;
    dry.masterGain=.2;
    dry.clips[0].length=Beat(4);
    dry.channels[0].asset="resources/soundfonts/UprightPianoKW-small.sf2";
    dry.patterns[0].notes={{newId(),Beat(1,4),Beat(1,2),Pitch{},.75,"piano"}};
    auto express=dry;
    auto &notes=express.patterns[0].notes;
    notes[0].velocity=.29;
    notes[0].pan=-.64;
    notes[0].pitch=Pitch::relative(17.2);
    notes[0].pitchCurve={{Beat{},0},{Beat(1,3),86}};
    notes[0].volumeCurve={{Beat{},.4},{Beat(1,4),.88}};
    notes.push_back({newId(),Beat(7,8),Beat(5,4),{PitchBinding::AbsoluteHz,326.72,{}},.91,"piano"});
    notes[1].pan=.38;
    notes[1].glideCents=76;
    const auto ramp=[](std::string target,std::string control,double start,double finish) {
        return AutomationLane{newId(),target,control,true,false,{{newId(),Beat{},start},{newId(),Beat(2),finish}}};
    };
    if(fixture.empty()) {
        check("dry",dry);
        check("expression",express);
        {
            ScorePreviewSettings look;
            look.intro=.125;
            look.offset=0.;
            const auto natural=makeScorePreview(express,{},look);
            require(natural->audioExportEndBeat(look)==-1.,"A normal video must keep the release tail");
            auto longMix=express;
            longMix.automation.push_back(ramp("piano","gainDb",0,-8));
            longMix.automation.back().points.back().at=Beat(258);
            const auto bounded=makeScorePreview(longMix,{},look);
            const auto checkCutoff=[&]{
                const auto seconds=bounded->tempo.secondsAt(bounded->audioExportEndBeat(look));
                const auto guard=(seconds+look.intro-bounded->exportRange(look).end)*48000.;
                require(std::abs(guard-1.)<.001,"Video mix skipped the tail or rendered beyond its last sample");
            };
            checkCutoff();
            look.range={.25,look.intro+bounded->duration+.25};
            checkCutoff();
            look.range={.25,.825};
            checkCutoff();
        }
        auto changedBank=express;
        changedBank.channels[0].asset="resources/soundfonts/MuseScore_General.sf2";
        changedBank.channels[0].preset=40;
        check("changed-bank",changedBank,Scope::Song,512,false,Output::Float,Edit::ReplaceSource);
        changedBank.channels[0].sf2Tone.values={300,75,1.2,-325,0,0,0,-175,0,12,7};
        check("sf2-wet",changedBank);
        check("sf2-wet-pat",changedBank,Scope::Pattern);
        check("expression-pat",express,Scope::Pattern);
        check("pcm16",express,Scope::Song,512,false,Output::Pcm16);
        check("pcm24",express,Scope::Song,512,false,Output::Pcm24);
        check("mono",express,Scope::Song,512,false,Output::Mono);
        if(!findExecutable("ffmpeg").empty()){
            check("flac",express,Scope::Song,512,false,Output::Flac);
            auto quiet=express;
            quiet.masterGain=.00001;
            check("quiet-aac",quiet);
            auto hot=express;
            hot.masterGain=3;
            check("hot-aac",hot);
        }
        auto mix=express;
        mix.channels[0].pan=.36;
        mix.channels[0].gain=.6;
        mix.mixer[1].pan=-.43;
        mix.mixer[1].gain=.72;
        mix.mixer[0].gain=.85;
        mix.mixer[0].pan=.17;
        check("mixer",mix);
        mix.automation={ramp("piano","pan",-.5,.6),ramp("piano","gainDb",-8,1),
                        ramp("","gainDb",-3,-9),ramp("","fader:1:pan",.4,-.5),ramp("","fader:1:db",-8,0),
                        ramp("","referenceHz",432,448)};
        check("automation",mix);
        check("automation-128",mix,Scope::Song,128);
        mix.mixer[1].eqEnabled=mix.mixer[1].compressorEnabled=mix.mixer[1].delayEnabled=true;
        mix.mixer[1].eq[1].gainDb=5;
        mix.mixer[0].reverbEnabled=mix.mixer[0].limiterEnabled=true;
        check("effects",mix);
        check("effects-256",mix,Scope::Song,256);
        check("effects-tail",mix,Scope::Song,512,false,Output::Tail);
        auto routed=mix;
        routed.channels.push_back(dry.channels.front());
        routed.channels.back().id="key";
        routed.channels.back().mixer=2;
        auto keyNote=dry.patterns[0].notes[0];
        keyNote.id=newId();
        keyNote.channelId="key";
        keyNote.start=Beat(1);
        routed.patterns[0].notes.push_back(keyNote);
        routed.mixer[1].sidechain=2;
        routed.mixer[1].thresholdDb=-42;
        check("sidechain",routed);
        routed.mixer[1].sidechain=-1;
        routed.mixer[2].solo=true;
        check("solo",routed);
        routed.mixer[2].solo=false;
        routed.mixer[2].muted=true;
        check("mute",routed);
        auto range=express;
        range.loopRange=true;
        range.loopStart=Beat(1);
        range.loopEnd=Beat(3);
        check("range",range,Scope::Range);
        range.mixer=mix.mixer;
        range.automation=mix.automation;
        check("range-effects",range,Scope::Range);
        check("pat-mixer",mix,Scope::Pattern);
        auto tempo=express;
        tempo.tempo={{newId(),Beat{},90,true},{newId(),Beat(3),120}};
        check("tempo",tempo);
        auto midi=express;
        midi.patterns[0].midiControls={{newId(),Beat{},"piano",0,7,84},{newId(),Beat(1),"piano",0,10,112},
                                     {newId(),Beat(3,2),"piano",0,11,76}};
        check("cc-volume-pan-expression",midi);
        check("cc-volume-pan-expression-pat",midi,Scope::Pattern);
        for(const auto &pedal:pianoPedals) {
            auto d=dry;
            const auto down=pedal.key=="pedal:soft"?Beat{}:Beat(1,2);
            d.automation={{newId(),"piano",std::string(pedal.key),true,true,{{newId(),down,1},{newId(),Beat(3),0}}}};
            const auto label=std::string(pedal.key).substr(6);
            check("song-"+label,d);
            check("pat-"+label,d,Scope::Pattern);
        }
        auto sample=express;
        sample.channels[0].kind="sampler";
        sample.channels[0].asset=pathToUtf8(dir/"expression.wav");
        sample.channels[0].sampler.resamplingQuality=1;
        check("sampler",sample);
        sample.channels[0].sampler.tempoSync=true;
        sample.channels[0].sampler.sourceBpm=100;
        check("tempo-sampler",sample);
        sample.channels[0].sampler.tempoSync=false;
        sample.patterns[0].notes={{newId(),Beat{},Beat(4),Pitch{},1,"piano"}};
        auto &part=sample.clips[0];
        part.channelId="piano";
        part.channelScoped=part.audioSource=true;
        part.sourceOffset=Beat(1,8);
        check("audio-clip",sample);
        auto fading=sample;
        auto &faded=fading.patterns[0].notes[0];
        faded.volumeCurve={{Beat{},1.},{Beat(3),0.}};
        faded.pitchCurve={{Beat{},0.},{Beat(2),100.}};
        fading.loopRange=true;
        fading.loopStart=Beat(1);
        fading.loopEnd=Beat(3);
        check("fade-pitch",fading);
        check("fade-pitch-seek",fading,Scope::Range);
        fading.mixer[0].limiterEnabled=true;
        fading.mixer[0].limiterLookaheadMs=7.25;
        check("fade-pitch-lookahead",fading,Scope::Range);
        if(!findExecutable("ffmpeg").empty())
            check("fade-pitch-flac",fading,Scope::Range,512,false,Output::Flac);
        sample.clips[0].repeat=true;
        sample.clips[0].loopLength=Beat(3,2);
        check("looped-clip",sample);
        sample.channels[0].sampler.reverse=true;
        sample.channels[0].sampler.playbackRate=1.25;
        sample.channels[0].sampler.fineCents=-19;
        sample.automation={ramp("piano","pan",-.45,.7),ramp("","fader:1:db",-6,0)};
        sample.mixer=mix.mixer;
        check("reversed-clip-mix",sample);
        if(!findExecutable("ffmpeg").empty()) {
            for(const auto &[format,extension]:std::array{
                    std::pair{AppShell::ExportFormat::Ogg,".ogg"},
                    std::pair{AppShell::ExportFormat::Mp3,".mp3"},
                    std::pair{AppShell::ExportFormat::M4a,".m4a"}}) {
                auto shell=std::make_unique<AppShell>(base,dir/extension,false);
                shell->document_=express;
                shell->exportFormatIndex_=int(format);
                const auto path=dir/("expression"+std::string(extension));
                render(*shell,path);
                require(std::filesystem::file_size(path)>0,"Encoding failed");
            }
            auto browser=std::make_unique<AppShell>(base,dir/"aac-preview",false);
            browser->headlessAudio_=true;
            browser->metronome_=browser->loop_=false;
            browser->document_.clips.clear();
            browser->document_.patterns[0].notes.clear();
            const auto encoded=dir/"expression.m4a";
            browser->previewAsset(encoded);
            require(bool(browser->assetPreview_),"M4A browser preview failed");
            std::vector<float> preview(96000*2),imported(preview.size());
            browser->assetPreview_->engine.process(preview.data(),96000);
            browser->importAudioClip(encoded,0,0);
            require(!browser->assetPreview_ && browser->document_.clips.size()==1 &&
                    browser->document_.clips[0].audioSource,"M4A import failed or preview kept playing");
            browser->play();
            require(browser->playing_,"M4A clip failed to start");
            browser->engine_.process(imported.data(),96000);
            require(std::ranges::equal(preview,imported,[](float a,float b){return std::abs(a-b)<1.e-6f;}),
                    "M4A preview differs from imported clip");
            browser->stop();
            check("aac-reimport",browser->document_);
        }
    } else if(fixture.extension()==".cwv") {
        const auto score=loadProject(fixture);
        check("extension-score",score);
        if(hasPlugins(score))check("extension-score-isolated",score,Scope::Song,512,true);
    } else {
        const auto asset=pathToUtf8(std::filesystem::absolute(fixture));
        if(fixture.stem().string().starts_with("Oiko ")) {
            auto fx=express;
            fx.mixer[1].effects.push_back({newId(),asset});
            check("insert",fx);
            check("insert-isolated",fx,Scope::Song,512,true);
            check("insert-pat",fx,Scope::Pattern);
            fx.mixer[0].effects=std::move(fx.mixer[1].effects);
            check("master",fx);
        } else {
            auto plugin=express;
            plugin.channels[0].kind=fixture.extension()==".clap"?"clap":fixture.extension()==".vst3"?"vst3":"vst2";
            plugin.channels[0].asset=asset;
            if(fixture.filename()=="Centweave-midi-cc.vst3") {
                plugin.patterns[0].midiControls={{newId(),Beat{},"piano",0,7,100},
                                               {newId(),Beat(1),"piano",0,7,42}};
            }
            if(fixture.filename()=="CentweaveMultiBusSynth.clap") {
                auto &channel=plugin.channels[0];
                for(unsigned i=0;i<32;++i)channel.pluginOutputIds.push_back(100+i);
                channel.pluginOutputRoutes.assign(32,-1);
                channel.pluginOutputRoutes[0]=1;
                channel.pluginOutputRoutes[1]=2;
                plugin.mixer[1].pan=-.6;
                plugin.mixer[2].pan=.4;
                plugin.mixer[2].gain=.5;
            }
#ifdef _WIN32
            const auto host=currentExecutable();
            if(plugin.channels[0].kind=="vst2" && pluginWorkerExecutableFor(host,fixture)!=host) {
                // A 1024-frame callback needs two service periods plus a packet.
                // The plugin's own latency must be independent of bridge sizing.
                const auto latencyAt=[&](unsigned bridge) {
                    auto live=std::make_unique<AudioEngine>();
                    live->prepare(plugin,base,48000,false,{},bridge);
                    return live->latencyFrames();
                };
                const auto baselineLatency=latencyAt(512);
                require(latencyAt(2304)==baselineLatency+(2304-512),"Automatic VST2 bridge ignored device timing");
            }
#endif
            check("instrument",plugin);
            check("instrument-pat",plugin,Scope::Pattern);
            check("instrument-isolated",plugin,Scope::Song,512,true);
            check("instrument-pat-isolated",plugin,Scope::Pattern,512,true);
            // Non-block-aligned latency must not shift plugin processing boundaries.
            auto limited=plugin;
            limited.mixer[0].limiterEnabled=true;
            check("instrument-limiter",limited);
            check("instrument-limiter-mono",limited,Scope::Song,512,false,Output::Mono);
            if(fixture.filename()=="CentweaveTestSynth.clap") {
                check("changed-plugin",plugin,Scope::Song,512,false,Output::Float,Edit::Instrument);
                check("playing-plugin",plugin,Scope::Song,512,true,Output::Float,Edit::DuringPlayback);
                check("playing-pat",plugin,Scope::Pattern,512,false,Output::Float,Edit::DuringPlayback);
                plugin.automation={ramp("piano","plugin:0",.2,.8)};
                check("plugin-automation",plugin);
                check("plugin-automation-isolated",plugin,Scope::Song,512,true);
                auto selected=plugin;
                selected.loopRange=true;
                selected.loopStart=Beat(1);
                selected.loopEnd=Beat(3);
                selected.mixer[0].limiterEnabled=true;
                check("plugin-automation-range",selected,Scope::Range);
                check("plugin-automation-range-isolated",selected,Scope::Range,512,true);
                auto fx=express;
                fx.mixer[1].effects.push_back({newId(),asset});
                check("insert",fx);
                check("changed-insert",fx,Scope::Song,512,false,Output::Float,Edit::Insert);
                fx.mixer[0].effects=std::move(fx.mixer[1].effects);
                check("master",fx);
                auto seed=makePlugin(std::filesystem::absolute(fixture),48000,0,{});
                seed->setParameter(0,effectPreset);
                fx.mixer[0].effects[0].state=capturePluginState(*seed);
                seed.reset();
                fx.mixer[0].effects.push_back({newId(),asset});
                fx.automation={ramp(fx.mixer[0].effects[0].id,"plugin:0",.21,.81)};
                check("effect-automation",fx);
                check("effect-automation-isolated",fx,Scope::Song,512,true);
            }
        }
    }
    require(passed,"Audio export differs from playback, see parity.csv");
    return 0;
}
