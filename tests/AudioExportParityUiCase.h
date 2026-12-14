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
        app.startExport(path);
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
    bool passed=true;
    const auto check=[&](std::string name,const Document &score,Scope scope=AppShell::ExportScope::Song,
                         unsigned block=512,bool isolated=false,Output format=Output::Float) {
        try {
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
            const auto latency=engine.latencyFrames();
            // Capture one pass at device rate, including the delay the host trims for a file.
            const auto body=scope==Scope::Range?48000:pat?96000:compilePlayback(score,48000).length;
            const auto frames=std::size_t(body)+(format==Output::Tail?48000:0);
            require(frames && frames<=48000*120,"Unexpected test length");
            std::vector<float> live(2*(frames+latency));
            for(std::size_t pos=0;pos<frames+latency;) {
                const auto count=unsigned(std::min<std::size_t>(block,frames+latency-pos));
                engine.processInputAt(nullptr,0,live.data()+2*pos,count,1'000'000'000ull+pos*1'000'000'000ull/48000);
                if(engine.takePluginProcessingError())
                    throw std::runtime_error("Live processing error: "+engine.processingErrorReason());
                pos+=count;
                if(plugins && pos<frames && pos%(2*block)==0)app.tick();
                // Pace plugin playback even for saved projects. A 32-bit VST2
                // uses the real-time bridge regardless of the isolation setting.
                if(plugins)
                    std::this_thread::sleep_for(std::chrono::duration<double>(double(count)/48000));
            }
            app.stop();
            // Let stopped plugins publish pending port/latency changes as on the UI thread.
            app.tick();
            const auto path=dir/(name+(format==Output::Flac?".flac":".wav"));
            if(format==Output::Flac)app.exportFormatIndex_=int(AppShell::ExportFormat::Flac);
            if(format==Output::Pcm16)app.exportEncodingIndex_=int(WavEncoding::Pcm16);
            if(format==Output::Pcm24)app.exportEncodingIndex_=int(WavEncoding::Pcm24);
            if(format==Output::Mono)app.exportAudioChannelIndex_=1;
            app.exportScopeIndex_=int(scope);
            app.exportTailIndex_=int(format==Output::Tail?AppShell::ExportTail::Fixed:AppShell::ExportTail::Trim);
            app.exportTailSeconds_=1.;
            render(app,path);
            // Keep the aligned signal for cross-run comparisons of third-party
            // instruments that vary even between identical offline renders.
            if(plugins && !fixture.empty()) {
                std::ofstream capture(dir/(name+".live.f32"),std::ios::binary);
                capture.write(reinterpret_cast<const char *>(live.data()+2*latency),
                              std::streamsize(2*frames*sizeof(float)));
                capture.close();
                require(bool(capture),"Cannot write playback capture");
            }
            const auto wav=SampleAsset::load(path);
            require(wav.sampleRate==48000 && wav.frames()==frames,"Missing frames or wrong sample rate");
            double livePeak=0,filePeak=0,error=0,squares=0;
            for(std::size_t i=0;i<frames*2;++i) {
                const auto at=2*latency+i;
                const double x=format==Output::Mono?.5*(live[at]+live[at^1]):live[at];
                const double y=wav.stereo[i];
                require(std::isfinite(x) && std::isfinite(y),"Non-finite audio");
                livePeak=std::max(livePeak,std::abs(x));
                filePeak=std::max(filePeak,std::abs(y));
                error=std::max(error,std::abs(x-y));
                squares+=(x-y)*(x-y);
            }
            report<<name<<','<<block<<','<<frames<<','<<latency<<','<<livePeak<<','<<filePeak<<','
                  <<error<<','<<std::sqrt(squares/(2*frames))<<std::endl;
            const double tolerance=format==Output::Pcm16?1./32768:
                format==Output::Pcm24 || format==Output::Flac?1./8388608:1.e-6;
            if(livePeak<1.e-6 || error>tolerance)passed=false;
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
        check("expression-pat",express,Scope::Pattern);
        check("pcm16",express,Scope::Song,512,false,Output::Pcm16);
        check("pcm24",express,Scope::Song,512,false,Output::Pcm24);
        check("mono",express,Scope::Song,512,false,Output::Mono);
        if(!findExecutable("ffmpeg").empty())check("flac",express,Scope::Song,512,false,Output::Flac);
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
                shell->exportTailIndex_=int(AppShell::ExportTail::Trim);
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
                fx.mixer[0].effects=std::move(fx.mixer[1].effects);
                check("master",fx);
                fx.automation={ramp(fx.mixer[0].effects[0].id,"plugin:0",.21,.81)};
                check("effect-automation",fx);
                check("effect-automation-isolated",fx,Scope::Song,512,true);
            }
        }
    }
    require(passed,"Audio export differs from playback, see parity.csv");
    return 0;
}
