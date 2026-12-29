// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "ui/AppShell.h"
#include "gui/Png.h"
#include "gui/ParallelRenderer.h"
#include "gui/Font.h"
#include "plugins/PluginHost.h"
#include "plugins/RemoteInstrument.h"
#include "plugins/PluginPitchAdjustment.h"
#include "plugins/HostPitch.h"
#include "platform/Process.h"
#include "core/PluginFormat.h"
#include "core/Paths.h"
#include "instruments/sampler/SampleAsset.h"
#include "project/ProjectIO.h"
#include <array>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <iostream>
#include <thread>

namespace cw {
int runAutoPitchUiTest(const std::filesystem::path &base,const std::filesystem::path &output,
                       Language language,const std::filesystem::path &fixture){
    using Clock=std::chrono::steady_clock;
    using namespace std::chrono_literals;
    const auto require=[](bool ok,const char *reason){if(!ok)throw std::runtime_error(reason);};
    require(std::filesystem::exists(fixture),"Auto pitch fixture missing");
    const auto user=output/("auto-pitch-"+newId());
    std::filesystem::create_directories(user);
    gui::Font font;
    font.load(base/"resources/fonts"/(language.external()?"CentweaveSansJP-Regular.ttf":"CentweaveSansSC-Regular.ttf"));
    gui::Gui gui(font);
    gui::Surface surface;
    gui::ParallelRenderer renderer;
    auto owner=std::make_unique<AppShell>(base,user,false);
    auto &app=*owner;
    app.configureUi(language,false,false);
    if(language.external())app.setUiLanguage("ja",false);
    app.headlessAudio_=true;
    const auto kind=pluginFileKind(fixture);
    const bool fixturePlugin=pathToUtf8(fixture.stem()).starts_with("centweave_pitch");
    const bool native=kind=="clap";
    const bool directImport=std::getenv("CW_TEST_TRANSPORT_DIRECT")!=nullptr;
    const bool silentPatch=fixturePlugin && kind=="vst2" && !directImport && !language.external();
    const bool enablePatch=silentPatch && !std::getenv("CENTWEAVE_TEST_VST2_PATCH");
#ifdef _WIN32
    if(enablePatch)require(_putenv_s("CENTWEAVE_TEST_VST2_PATCH","1")==0,"Cannot configure VST2 patch fixture");
    struct ResetPatch {bool reset;~ResetPatch(){if(reset)_putenv_s("CENTWEAVE_TEST_VST2_PATCH","");}} resetPatch{enablePatch};
#else
    if(enablePatch)require(setenv("CENTWEAVE_TEST_VST2_PATCH","1",1)==0,"Cannot configure VST2 patch fixture");
    struct ResetPatch {bool reset;~ResetPatch(){if(reset)unsetenv("CENTWEAVE_TEST_VST2_PATCH");}} resetPatch{enablePatch};
#endif
    const char *budget=std::getenv("CW_TEST_AUTO_PITCH_MAX_UI_MS");
    const double maxUiMs=budget?std::stod(budget):0.;
    require(!budget || (std::isfinite(maxUiMs) && maxUiMs>0),"Invalid automatic tuning frame budget");
    app.isolatePlugins_=app.isolatePluginsDraft_=!directImport && (language!=Language::Chinese || !fixturePlugin);
    // The default CI fixture needs no audio endpoint. The manual direct run
    // takes the same rack and graph path as a user importing an installed synth.
    if(directImport){
        app.audioSettings_={"",48000,256};
        if(const char *match=std::getenv("CW_TEST_TRANSPORT_ENDPOINT");match && *match){
            for(const auto &device:MiniaudioBackend::outputs()){
                if(device.name.find(match)==std::string::npos)continue;
                require(app.audioSettings_.outputId.empty(),"Ambiguous test output");
                app.audioSettings_.outputId=device.id;
            }
            require(!app.audioSettings_.outputId.empty(),"Test output unavailable");
        }
        app.device_=std::make_unique<MiniaudioBackend>(app.engine_,app.audioSettings_);
        std::cout<<"direct import "<<app.device_->name()<<" "<<app.device_->sampleRate()<<" Hz"<<std::endl;
    }
    bool expectOwner=false,expectBridge=false;
#ifdef _WIN64
    const auto executable=currentExecutable();
    expectOwner=!app.isolatePlugins_ && pluginWorkerExecutableFor(executable,fixture)==executable;
    expectBridge=directImport && kind=="vst2" && !expectOwner;
#endif
    const auto checkOwner=[&](IInstrument *live){
        require(live,"Missing live instrument");
#ifdef _WIN64
        if(expectOwner)require(directPluginOwner(*live),"Automatic tuning left the instrument on the UI thread");
        if(expectBridge)require(isolatedSchedulingFlags(*live).has_value(),"Missing x86 VST2 bridge");
#endif
    };
    double elapsed=0.,worst=0.;
    const auto frame=[&](gui::Input input={}){
        const auto begin=Clock::now();
        gui.beginFrame(input,1440,900,elapsed+=1./60);
        app.draw(gui);
        gui.endFrame();
        if(directImport)app.pendingPluginEditorId_.clear();
        worst=std::max(worst,std::chrono::duration<double,std::milli>(Clock::now()-begin).count());
    };
    const auto shot=[&](const std::string &name){
        surface.resize(1440,900);
        renderer.render(surface,gui.drawOrder(),1,gui.theme().desktop);
        gui::writePng(surface,output/(name+".png"));
    };
    const auto point=[&](const std::string &label){
        for(const auto *list:gui.drawOrder())for(const auto &cmd:list->commands())
            if(cmd.type==gui::DrawCmd::Text && std::string_view(list->textData()).substr(cmd.offset,cmd.count)==label)
                return gui::Vec2{cmd.rect.cx(),cmd.rect.cy()};
        throw std::runtime_error("Missing UI label "+label);
    };
    const auto toggle=[&]{
        gui::Input input;
        input.mouse=point(app.L("Automatically correct pitch when loading plugins"));
        frame(input);frame(input);
        input.buttons[0]=true;input.presses[0]=1;input.clickCount[0]=1;frame(input);
        input.buttons[0]=false;input.presses[0]=0;input.releases[0]=1;frame(input);frame();
    };
    bool measuredProgress=false;
    unsigned preparingFrames=0,restoringFrames=0;
    auto wait=[&](auto done,const char *reason){
        const auto start=Clock::now();
        std::string previous;
        int lastPercent=-1;
        while(!done()){
            if(Clock::now()-start>(fixturePlugin?105s:195s))throw std::runtime_error(reason);
            frame();
            auto status=app.autoPitchStatus();
            if(status.starts_with(app.L("Preparing verified plugin tuning..."))){
                if(expectOwner && !preparingFrames)point(status);
                ++preparingFrames;
            }
            if(status.starts_with(app.L("Restoring cached plugin tuning..."))){
                if(expectOwner && !restoringFrames)point(status);
                ++restoringFrames;
            }
            if(!status.empty() && status!=previous){
                const auto measureStatus=std::string(app.L("Calibrating plugin pitch in the background..."))+" ";
                if(status.starts_with(measureStatus)){
                    const auto end=status.find('%',measureStatus.size());
                    require(end!=std::string::npos && end>measureStatus.size(),"Missing automatic pitch percentage");
                    const auto percent=std::stoi(status.substr(measureStatus.size(),end-measureStatus.size()));
                    require(percent>=lastPercent && percent<100,"Automatic pitch percentage invalid");
                    lastPercent=percent;
                    if(!measuredProgress && percent>=(fixturePlugin?30:57)){
                        point(status);
                        shot("auto-pitch-progress");
                        measuredProgress=true;
                    }
                }else lastPercent=-1;
                std::cout<<std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now()-start).count()
                         <<"ms "<<status<<std::endl;
                previous=std::move(status);
            }
            std::this_thread::sleep_for(10ms);
        }
    };
    const auto shown=[&](const char *key){return app.autoPitchStatus().starts_with(app.L(key));};
    frame();app.openBasicSettings();frame();frame();frame();
    require(app.autoPluginPitch_,"Automatic tuning must default to on");
    shot("auto-pitch-settings");
    toggle();
    require(!app.autoPluginPitch_,"Checkbox did not disable automatic tuning");
    {
        auto reopened=std::make_unique<AppShell>(base,user,false);
        require(!reopened->autoPluginPitch_,"Preference was not persisted");
    }
    toggle();
    require(app.autoPluginPitch_,"Checkbox did not enable automatic tuning");
    app.basicSettingsOpen_=false;
    frame();frame();
    // Use the real rack import with editorless test modules. For an optional
    // installed synth do not show its native window on the test desktop.
    const auto load=[&]{
        const auto n=app.document_.channels.size();
        const auto file=std::filesystem::absolute(fixture);
        if(fixturePlugin || directImport){
            app.addPluginFromPath(file);
            wait([&]{return app.pluginImports_.empty() && !app.audioGraphEdit_ &&
                            !app.projectAudioLoad_ && !app.addedAudioPending_;},"Import timeout");
        }else{
            const auto id=app.insertScannedPlugin({file,AppShell::PluginDestination::Instrument,{}});
            app.ensurePluginPreview({},false);
            app.trackPluginPitch(id);
        }
        if(app.document_.channels.size()!=n+1)throw std::runtime_error("Insertion failed "+app.status_);
        if(directImport)checkOwner(app.engine_.instrument(n));
        frame();
    };
    const auto &channels=app.document_.channels;
    const auto isHost=[&]{return hasHostPitch(channels.back().pluginState);};
    const auto changePitch=[&](std::size_t index,std::optional<HostPitchConfig> target,bool cancel=false){
        const auto *phase=cancel?"cancel":target?"apply":"restore";
        require(app.pitchTestReady(index),"Manual pitch control unavailable");
        if(target)app.openPitchTestSession(index);
        auto *prior=app.engine_.instrument(index);
        checkOwner(prior);
        const auto original=activeHostPitch(*prior);
        bool entered=false,queued=false;
        worst=0.;
        const auto start=Clock::now();
        app.withPitchSnapshot(index,[&]{
            entered=true;
            auto state=pluginStateWithHostPitch(channels.at(index).pluginState,target);
            app.requestManualPitchRoute(index,std::move(state),target?AppShell::ManualPitch::Apply:AppShell::ManualPitch::Restore);
#ifdef _WIN64
            queued=app.manualPitchPending() && !app.pitchTestReady(index) && app.engine_.instrument(index)==prior &&
                   pluginHostPitch(channels.at(index).pluginState)==original;
            if(cancel)app.pluginPitchSession_.reset();
#else
            queued=true;
#endif
        });
        const auto requestMs=std::chrono::duration<double,std::milli>(Clock::now()-start).count();
#ifdef _WIN64
        require(app.audioGraphEdit_ && !entered && !app.manualPitchPending(),"Manual pitch snapshot ran synchronously");
#else
        require(entered,"Manual pitch snapshot did not run");
#endif
        unsigned snapshotFrames=0,frames=0;
        wait([&]{
            if(app.audioGraphEdit_){
                if(app.audioGraphEdit_->presented)++snapshotFrames;
            }else if(app.manualPitchPending())++frames;
            return !app.audioGraphEdit_ && !app.manualPitchPending();
        },"Manual pitch snapshot or preparation timed out");
        worst=std::max(worst,requestMs);
        std::cout<<"manual_pitch="<<phase<<" request_ms="<<requestMs
                 <<" total_ms="<<std::chrono::duration<double,std::milli>(Clock::now()-start).count()
                 <<" frames="<<frames<<" max_frame_ms="<<worst<<" snapshot_frames="<<snapshotFrames<<std::endl;
        // The graph edit reports exceptions through status_. A failed snapshot
        // must not count as a successful cancellation of the replacement.
        if(!queued)throw std::runtime_error(std::string("Manual pitch preparation did not start: ")+app.status_);
#ifdef _WIN64
        require(snapshotFrames && frames,"No UI progress during manual pitch snapshot or replacement");
#endif
        auto *receiver=app.engine_.instrument(index);
        checkOwner(receiver);
        const auto &expected=cancel?original:target;
        if((receiver==prior)!=cancel || pluginHostPitch(channels.at(index).pluginState)!=expected ||
           activeHostPitch(*receiver)!=expected)
            throw std::runtime_error(std::string("Manual pitch ")+phase+" failed: "+app.status_);
        require(app.pitchTestReady(index),"Manual pitch control did not recover");
        require(!budget || worst<=maxUiMs,"Manual tuning exceeded the requested UI budget");
        if(target && !cancel)app.pluginPitchSession_.reset();
    };
    if(const auto *manual=std::getenv("CW_TEST_MANUAL_PITCH");manual && std::string_view(manual)=="1"){
        require(directImport && (expectOwner || expectBridge),
                "Manual pitch probe requires CW_TEST_TRANSPORT_DIRECT with a direct plugin or a bridged x86 VST2");
        // Test replacement separately from measurement. The generated settings
        // live only in host metadata. Never edit the installed synth's controls.
        app.setAutoPluginPitch(false);
        load();
        const auto index=channels.size()-1;
        checkOwner(app.engine_.instrument(index));
        require(!isHost() && !activeHostPitch(*app.engine_.instrument(index)),"Expected a native receiver");
        HostPitchConfig generated;
        generated.voices=2;
        generated.centre=3.25;
        generated.keyOffsets[69]=-1.5;
        changePitch(index,generated,true);
        changePitch(index,generated);
        changePitch(index,{});
        return 0;
    }
    const auto applied=[&]{
        if(!fixturePlugin){
            require(!shown("Pitch not verified. Original sound kept. Try Pitch accuracy test."),
                    "No reliable tuning route for this patch");
            return shown("Pitch verified. Using plugin tuning.") || shown("Pitch calibrated. Using corrected plugin tuning.") ||
                   shown("Pitch calibrated. Using low-latency host tuning.");
        }
        return native?shown("Pitch verified. Using plugin tuning."):isHost();
    };
    worst=0.;
    const auto before=Clock::now();
    // Same module and patch, distinct rack IDs. Editing a sibling must
    // neither cancel this measurement nor erase its progress indicator.
    const char *peer=std::getenv("CW_TEST_PITCH_PEER");
    const bool twins=fixturePlugin && language.external() && !directImport;
    if(peer){
        require(!fixturePlugin && !directImport,"Peer probe expects two installed isolated instruments");
        app.insertScannedPlugin({std::filesystem::absolute(pathFromUtf8(peer)),AppShell::PluginDestination::Instrument,{}});
    }else if(twins){
        load();
        app.cancelAutoPitch(channels.back().id);
    }
    load();
    const auto ready=Clock::now();
    const auto loadWorst=worst;
    worst=0.;
    require(channels.back().autoPluginPitch && !isHost(),"Instrument unavailable before measurement");
    wait([&]{return shown("Calibrating plugin pitch in the background...") || applied();},"No automatic probe");
    shot("auto-pitch-status");
    point(app.autoPitchStatus());
    const bool replaceProbe=std::getenv("CW_TEST_PITCH_EDIT_BURST")!=nullptr;
    if(replaceProbe || twins || peer){
        const auto measuring=[&]{return shown("Calibrating plugin pitch in the background...");};
        wait([&]{
            if(!measuring())return applied();
            const auto s=app.autoPitchStatus();
            const auto at=s.find('%');
            return at!=s.npos && std::stoi(s.substr(s.rfind(' ',at)+1))>=57;
        },"No in-flight measurement to replace");
        require(measuring(),"Probe finished before the edit burst");
        const auto progress=app.autoPitchStatus();
        if(twins || peer){
            const auto &sibling=channels[channels.size()-2];
            app.trackPluginPitch(sibling.id);
            app.pluginPitchEdited(channels.size()-2);
            app.cancelAutoPitch(sibling.id);
            require(app.autoPitchStatus()==progress,"A sibling erased active progress");
            app.pluginPitchEdited(channels.size()-2);
        }
        std::cout<<"superseded="<<progress<<std::endl;
        for(int i=0;i<3;++i){
            app.pluginPitchEdited(channels.size()-1);
            frame();
            require(app.autoPitchStatus().empty(),"Superseded progress survived an edit");
        }
        measuredProgress=false;
        if(twins){
            wait([&]{return hasHostPitch(channels[channels.size()-2].pluginState);},
                 "Editing the active instrument dropped the sibling request");
            require(!isHost(),"Old pitch result crossed into a different channel");
        }
        if(peer){
            const auto &sibling=channels[channels.size()-2];
            wait([&]{return measuring() && app.autoPitchStatus().ends_with(sibling.name);},
                 "Another instrument lost its turn");
            const auto other=app.autoPitchStatus();
            for(int i=0;i<3;++i)app.pluginPitchEdited(channels.size()-1);
            require(app.autoPitchStatus()==other,"Editing the first instrument interrupted the second");
            wait([&]{return applied() && app.autoPitchStatus().ends_with(sibling.name);},
                 "Other instrument did not finish independently");
            measuredProgress=false;
            wait([&]{return measuring() && app.autoPitchStatus().ends_with(channels.back().name);},
                 "Latest edit did not run after the peer");
        }
    }
    std::uint32_t parameterId=0;
    if(fixturePlugin){
        // Edit the active instance after a job has started, not the
        // document snapshot. Only the final patch may be installed.
        auto *live=app.engine_.instrument(channels.size()-1);
        require(live!=nullptr,"No live imported instrument");
        parameterId=live->parameters().at(0).id;
        for(int n=0;n<20;++n){
            live->setParameter(parameterId,.2+n*.01);
            app.pluginPitchEdited(channels.size()-1);
            frame();
            require(!shown("Calibrating plugin pitch in the background..."),"A cancelled measurement still reported progress");
        }
        require(!isHost(),"Stale result applied during continuous edits");
#ifdef _WIN64
        if(language==Language::English && !directImport){
            wait([&]{return (app.audioGraphEdit_ && app.audioGraphEdit_->pitchRead) || applied();},
                 "Missing guarded pitch read");
            require(app.audioGraphEdit_ && app.audioGraphEdit_->pitchRead,"Expected isolated pitch read");
            // A cancelled callback for a prior read must not pop a newer
            // request for the same live instrument.
            app.audioGraphEdit_->pitchRead->cancel=true;
            app.pluginPitchEdited(channels.size()-1);
        }
#endif
    }
    wait(applied,"Automatic decision was not applied");
    require(measuredProgress && app.autoPitchStatus().find(" 100%  ")!=std::string::npos,
            "No intermediate or final automatic pitch progress");
    const auto first=Clock::now();
    const auto selected=pluginHostPitch(channels.back().pluginState);
    const auto adjustment=pluginPitchAdjustment(channels.back().pluginState);
    auto *live=app.engine_.instrument(channels.size()-1);
    const bool replacesDirect=expectOwner && (selected || adjustment!=PluginPitchAdjustment{});
    if(replacesDirect)require(preparingFrames>0,"No UI frame while preparing the direct tuning receiver");
    if(replacesDirect || directImport)checkOwner(live);
    require(live && activeHostPitch(*live)==selected,"Playing receiver has the wrong tuning");
    if(fixturePlugin)require(std::abs(live->parameters().at(0).value-.39)<1e-5,"Patch overwritten by old job");
    shot("auto-pitch-complete");
    std::cout<<"load_ms="<<std::chrono::duration<double,std::milli>(ready-before).count()
             <<" diagnostic_ms="<<std::chrono::duration<double,std::milli>(first-ready).count()
             <<" max_frame_ms="<<std::max(loadWorst,worst)<<" diagnostic_max_frame_ms="<<worst
             <<" preparing_frames="<<preparingFrames<<std::endl;
    require(!budget || worst<=maxUiMs,"Automatic tuning blocked the UI beyond the requested frame budget");
    const auto path=user/"automatic.cwv";
    app.saveTo(path);
    const auto recovered=loadProject(path);
    require(recovered.channels.back().autoPluginPitch &&
            pluginHostPitch(recovered.channels.back().pluginState)==selected &&
            pluginPitchAdjustment(recovered.channels.back().pluginState)==adjustment,
            "Tuning not saved with project");
    if((!fixturePlugin && (directImport || fixture.stem()=="Serum" || adjustment.hasKeyTrim())) ||
       (fixturePlugin && expectOwner && selected)){
        // Fresh instances of the same patch must not miss the cache
        // because of volatile bytes in the VST2 state.
        load();
        if(fixturePlugin){
            // A fresh dry receiver forces the cache hit to rebuild the pool.
            // Rechecking an already tuned channel could skip that step.
            const auto index=channels.size()-1;
            auto *dry=app.engine_.instrument(index);
            require(dry && !activeHostPitch(*dry),"Repeat did not start with the dry patch");
            dry->setParameter(parameterId,.39);
            app.pluginPitchEdited(index);
        }
        restoringFrames=0;
        worst=0.;
        // The previous channel's completion stays visible until the new
        // channel leaves its debounce period. Don't count it as a cache miss.
        if(!fixturePlugin)wait([&]{return !applied();},"Repeat never started");
        wait([&]{return shown("Plugin tuning restored from cache.") || applied();},"Repeat did not complete");
        require(shown("Plugin tuning restored from cache."),"Reopening the same sound did not use the cache");
        auto *restored=app.engine_.instrument(channels.size()-1);
        checkOwner(restored);
        require(activeHostPitch(*restored)==selected && pluginHostPitch(channels.back().pluginState)==selected &&
                pluginPitchAdjustment(channels.back().pluginState)==adjustment,"Different tuning on cache hit");
        if(fixturePlugin)require(std::abs(restored->parameters().at(0).value-.39)<1e-5,"Cache hit changed the patch");
        if(replacesDirect)require(restoringFrames>0,"No UI frame while restoring the direct tuning receiver");
        std::cout<<"cache_max_frame_ms="<<worst<<" restoring_frames="<<restoringFrames<<std::endl;
        require(!budget || worst<=maxUiMs,"Cached tuning blocked the UI beyond the requested frame budget");
    }
    if(fixturePlugin){
        const auto idx=channels.size()-1;
        auto *unchanged=app.engine_.instrument(idx);
        app.trackPluginPitch(channels.back().id,&channels.back().pluginState);
        if(silentPatch)app.pluginPitchEdited(idx,true);
        wait([&]{return shown("Plugin tuning restored from cache.") ||
                        shown("Pitch calibrated. Using low-latency host tuning.");},"Repeat did not complete");
        require(shown("Plugin tuning restored from cache."),"Repeat did not use the cache");
        require(app.autoPitchStatus().find(" 100%  ")==std::string::npos,"Cache hit showed stale progress");
        if(silentPatch){
            require(unchanged && unchanged==app.engine_.instrument(idx) && selected &&
                    activeHostPitch(*unchanged)==selected,"Unchanged editor check replaced the tuned receiver");
            require(!app.device_ || !app.device_->running(),"Device active during silent patch test");
            require(unchanged->saveState()==std::vector<std::uint8_t>{0},"Unexpected initial VST2 patch");
            // Start from idle. The editor changes only its native chunk. An
            // identical tuning decision still needs fresh private voices.
            app.pluginPitchEdited(idx,true);
            const auto gain=unchanged->applyProjectParameter(parameterId,.8125);
            require(gain && std::abs(*gain-.39)<1e-5 && unchanged->saveState()==std::vector<std::uint8_t>{1},
                    "Silent preset command did not change only the native patch");
            const auto edited=capturePluginState(*unchanged);
            wait([&]{return shown("Plugin tuning restored from cache.") ||
                            shown("Pitch calibrated. Using low-latency host tuning.") ||
                            shown("Pitch not verified. Original sound kept. Try Pitch accuracy test.");},
                 "Silent native preset recheck did not complete");
            require(!shown("Pitch not verified. Original sound kept. Try Pitch accuracy test."),
                    "Silent native preset was not verified");
            auto *rebuilt=app.engine_.instrument(idx);
            checkOwner(rebuilt);
            require(rebuilt!=unchanged,"Silent native preset retained stale host pitch voices");
            require(activeHostPitch(*rebuilt)==selected && channels.back().autoPluginPitch &&
                    channels.back().pluginState==edited,"Recheck changed tuning or lost the native preset");
            require(std::abs(rebuilt->parameters().at(0).value-.39)<1e-5 &&
                    rebuilt->saveState()==std::vector<std::uint8_t>{1},"Replacement did not restore the silent preset");

            // Both attacks start at zero phase. A stale second copy cancels
            // the inverted primary. Two correct copies peak at 2 * .1 * .39.
            rebuilt->setOfflineRender(true);
            require(rebuilt->noteOn(1,440.,1.) && rebuilt->noteOn(2,440.,1.),"Unison probe rejected");
            std::array<float,512> block{};
            float peak=0;
            for(unsigned i=0;i<rebuilt->latencyFrames()+1024;i+=256){
                rebuilt->render(block.data(),256);
                require(!rebuilt->takeProcessingError(),"Unison probe render failed");
                for(float sample:block)peak=std::max(peak,std::abs(sample));
            }
            rebuilt->silence();
            rebuilt->stopProcessing();
            rebuilt->setOfflineRender(false);
            require(peak>.06f,"Host pitch voices did not share the new native preset");
            const auto saved=user/"silent-preset.cwv";
            app.saveTo(saved);
            require(loadProject(saved).channels.back().pluginState==edited,"Saved project lost the silent preset");
        }
        if(language==Language::Chinese) {
            // The editor can load a different patch without sending edits.
            // Exercise this even when the first result is a same-route cache hit.
            app.trackPluginPitch(channels.back().id,&channels.back().pluginState);
            app.pluginPitchEdited(idx,true);
            app.engine_.instrument(idx)->setParameter(parameterId,.57);
            wait([&]{return shown("Sound changed. Rechecking tuning...") ||
                            shown("Pitch not verified. Original sound kept. Try Pitch accuracy test.");},
                 "Silent preset change did not invalidate the in-flight result");
            require(shown("Sound changed. Rechecking tuning..."),"Unexpected silent preset failure");
            wait([&]{return shown("Plugin tuning restored from cache.") || shown("Pitch verified. Using plugin tuning.") ||
                            shown("Pitch calibrated. Using low-latency host tuning.");},
                 "Changed preset was not verified");
            require(isHost()==bool(selected) && std::abs(app.engine_.instrument(idx)->parameters().at(0).value-.57)<1e-5,
                    "Recheck reverted a silent preset edit");
        }
        if(language==Language::English) {
            // An isolated frequency probe, not a song. Exercise the actual
            // SONG receiver, audio export and video export with a nonzero cut.
            // Only this test's software loop may process the engine below.
            require(!app.device_ || !app.device_->running(),"Device still active before offline comparison");
            auto device=std::move(app.device_);
            auto &score=app.document_;
            score.bpm=120;
            score.loopRange=true;
            score.loopStart=Beat(1,2);score.loopEnd=Beat(7,2);
            score.clips.front().length=Beat(4);
            score.patterns.front().notes={{newId(),Beat(1),Beat(2),{PitchBinding::AbsoluteHz,445.5,{}},.75,channels.back().id}};
            app.loop_=app.metronome_=false;
            app.seekBeat_=score.loopStart.value();
            app.play();
            require(app.playing_,"Playback did not start");
            const auto latency=app.engine_.latencyFrames();
            constexpr unsigned frames=72000;
            std::vector<float> samples(2*(frames+latency));
            for(unsigned pos=0;pos<frames+latency;){
                const auto count=std::min<unsigned>(512,frames+latency-pos);
                app.engine_.processInputAt(nullptr,0,samples.data()+2*pos,count,1'000'000'000ull+pos*1'000'000'000ull/48000);
                if(app.engine_.takePluginProcessingError())throw std::runtime_error(app.engine_.processingErrorReason());
                app.tick();
                pos+=count;
                std::this_thread::sleep_for(std::chrono::duration<double>(double(count)/48000));
            }
            app.stop();app.tick();
            const auto render=[&](const std::filesystem::path &file){
                if(file.extension()==".mp4") app.startScorePreviewExport(file);
                else app.startExport(file);
                const auto deadline=Clock::now()+30s;
                while(app.exportFuture_.valid() && Clock::now()<deadline){
                    app.pluginMainTasks_.pump();
                    app.pollExport();
                    std::this_thread::sleep_for(2ms);
                }
                if(app.completedExport_!=file)throw std::runtime_error("Export failed "+app.status_+" "+app.scorePreviewError_);
            };
            const auto wave=user/"calibration.wav";
            app.exportScopeIndex_=int(AppShell::ExportScope::Range);
            render(wave);
            const auto audio=SampleAsset::load(wave);
            require(audio.sampleRate==48000 && audio.frames()==frames,"Incorrect WAV range");
            double firstCross=-1,lastCross=-1,worstDiff=0;
            int count=0;
            for(unsigned i=0;i<frames;++i){
                const double v=audio.stereo[i*2];
                worstDiff=std::max(worstDiff,std::abs(v-samples[2*(i+latency)]));
                if(i<15500 || i>56499)continue;
                const auto previous=audio.stereo[(i-1)*2];
                if(v>0 && previous<=0){
                    lastCross=i-v/(v-previous);
                    if(!count++)firstCross=lastCross;
                }
            }
            require(count>300,"No usable calibration signal");
            const double hz=48000.*(count-1)/(lastCross-firstCross);
            std::cout<<"live_wav_max_error="<<worstDiff<<" hz="<<hz<<" delay="<<latency<<std::endl;
            require(std::abs(hz-445.5)<.01,"Pitch correction missing from WAV");
            require(worstDiff<.00001,"Live and exported pitch probe differ");
            app.g_=&gui;
            app.scorePreviewOpen_=true;
            auto &look=app.scorePreviewSettings_;
            look.intro=0;look.outroFade=false;look.width=480;look.height=270;look.fps=12;
            app.refreshScorePreview(true);
            const auto deadline=Clock::now()+30s;
            while(app.scorePreviewLoad_ && Clock::now()<deadline){
                app.pollScorePreviewLoad();
                app.pluginMainTasks_.pump();
                std::this_thread::sleep_for(2ms);
            }
            require(app.scorePreviewScene_ && !app.scorePreviewLoad_,"Cannot load score preview");
            look.range={.25,1.75};
            render(user/"calibration.mp4");
            app.scorePreviewOpen_=false;
            app.device_=std::move(device);
        }
        changePitch(idx,{});
        app.pluginPitchEdited(idx);
        require(!channels.back().autoPluginPitch && !isHost(),"Manual opt-out was not retained");
        app.setAutoPluginPitch(false);
        load();
        require(!channels.back().autoPluginPitch && !isHost(),"Disabled preference applied a cached tuning");
    }
    return 0;
}
} // namespace cw
