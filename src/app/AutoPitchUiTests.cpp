// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "ui/AppShell.h"
#include "gui/Png.h"
#include "gui/ParallelRenderer.h"
#include "gui/Font.h"
#include "plugins/PluginHost.h"
#include "plugins/PluginPitchAdjustment.h"
#include "plugins/HostPitch.h"
#include "core/PluginFormat.h"
#include "core/Paths.h"
#include "instruments/sampler/SampleAsset.h"
#include "project/ProjectIO.h"
#include <chrono>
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
    const bool fixturePlugin=fixture.stem().string().starts_with("centweave_pitch");
    const bool native=fixture.extension()==".clap";
    app.isolatePlugins_=app.isolatePluginsDraft_=language!=Language::Chinese || !fixturePlugin;
    double elapsed=0.,worst=0.;
    const auto frame=[&](gui::Input input={}){
        const auto begin=Clock::now();
        gui.beginFrame(input,1440,900,elapsed+=1./60);
        app.draw(gui);
        gui.endFrame();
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
    auto wait=[&](auto done,const char *reason){
        const auto start=Clock::now();
        std::string previous;
        int lastPercent=-1;
        while(!done()){
            if(Clock::now()-start>(fixturePlugin?105s:195s))throw std::runtime_error(reason);
            frame();
            auto status=app.autoPitchStatus();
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
        if(fixturePlugin){
            app.addPluginFromPath(file);
            wait([&]{return app.pluginImports_.empty();},"Import timeout");
        }else{
            const auto id=app.insertScannedPlugin({file,AppShell::PluginDestination::Instrument,{}});
            app.ensurePluginPreview({},false);
            app.trackPluginPitch(id);
        }
        if(app.document_.channels.size()!=n+1)throw std::runtime_error("Insertion failed "+app.status_);
        frame();
    };
    const auto &channels=app.document_.channels;
    const auto isHost=[&]{return hasHostPitch(channels.back().pluginState);};
    const auto applied=[&]{
        if(!fixturePlugin){
            require(!shown("Pitch not verified. Original sound kept. Try Pitch accuracy test."),
                    "No reliable tuning route for this patch");
            return shown("Pitch verified. Using plugin tuning.") || shown("Pitch calibrated. Using corrected plugin tuning.") ||
                   shown("Pitch calibrated. Using low-latency host tuning.");
        }
        return native?shown("Pitch verified. Using plugin tuning."):isHost();
    };
    const auto before=Clock::now();
    load();
    const auto ready=Clock::now();
    require(channels.back().autoPluginPitch && !isHost(),"Instrument unavailable before measurement");
    wait([&]{return shown("Calibrating plugin pitch in the background...") || applied();},"No automatic probe");
    shot("auto-pitch-status");
    point(app.autoPitchStatus());
    if(fixturePlugin){
        // Edit the active instance after a job has started, not the
        // document snapshot. Only the final patch may be installed.
        auto *live=app.engine_.instrument(channels.size()-1);
        require(live!=nullptr,"No live imported instrument");
        for(int n=0;n<20;++n){
            live->setParameter(0,.2+n*.01);
            app.pluginPitchEdited(channels.size()-1);
            frame();
        }
        require(!isHost(),"Stale result applied during continuous edits");
    }
    wait(applied,"Automatic decision was not applied");
    require(measuredProgress && app.autoPitchStatus().find(" 100%  ")!=std::string::npos,
            "No intermediate or final automatic pitch progress");
    const auto first=Clock::now();
    const auto selected=pluginHostPitch(channels.back().pluginState);
    auto *live=app.engine_.instrument(channels.size()-1);
    require(live && activeHostPitch(*live)==selected,"Playing receiver has the wrong tuning");
    if(fixturePlugin)require(std::abs(live->parameters().at(0).value-.39)<1e-5,"Patch overwritten by old job");
    shot("auto-pitch-complete");
    std::cout<<"load_ms="<<std::chrono::duration<double,std::milli>(ready-before).count()
             <<" diagnostic_ms="<<std::chrono::duration<double,std::milli>(first-ready).count()
             <<" max_frame_ms="<<worst<<std::endl;
    const auto path=user/"automatic.cwv";
    app.saveTo(path);
    const auto recovered=loadProject(path);
    require(recovered.channels.back().autoPluginPitch &&
            pluginHostPitch(recovered.channels.back().pluginState)==selected &&
            pluginPitchAdjustment(recovered.channels.back().pluginState)==pluginPitchAdjustment(channels.back().pluginState),
            "Tuning not saved with project");
    if(!fixturePlugin && (fixture.stem()=="Serum" || pluginPitchAdjustment(channels.back().pluginState).hasKeyTrim())){
        const auto originalAdjustment=pluginPitchAdjustment(channels.back().pluginState);
        // Fresh instances of the same patch must not miss the cache
        // because of volatile bytes in the VST2 state.
        load();
        wait([&]{return shown("Plugin tuning restored from cache.") || applied();},"Repeat did not complete");
        require(shown("Plugin tuning restored from cache."),"Reopening the same sound did not use the cache");
        require(pluginHostPitch(channels.back().pluginState)==selected &&
                pluginPitchAdjustment(channels.back().pluginState)==originalAdjustment,"Different tuning on cache hit");
    }
    if(fixturePlugin){
        const auto idx=channels.size()-1;
        app.trackPluginPitch(channels.back().id,&channels.back().pluginState);
        wait([&]{return shown("Plugin tuning restored from cache.") ||
                        shown("Pitch calibrated. Using low-latency host tuning.");},"Repeat did not complete");
        require(shown("Plugin tuning restored from cache."),"Repeat did not use the cache");
        require(app.autoPitchStatus().find(" 100%  ")==std::string::npos,"Cache hit showed stale progress");
        if(language==Language::Chinese) {
            // The editor can load a different patch without sending edits.
            // Exercise this even when the first result is a same-route cache hit.
            app.trackPluginPitch(channels.back().id,&channels.back().pluginState);
            app.pluginPitchEdited(idx,true);
            app.engine_.instrument(idx)->setParameter(0,.57);
            wait([&]{return shown("Sound changed. Rechecking tuning...") ||
                            shown("Pitch not verified. Original sound kept. Try Pitch accuracy test.");},
                 "Silent preset change did not invalidate the in-flight result");
            require(shown("Sound changed. Rechecking tuning..."),"Unexpected silent preset failure");
            wait([&]{return shown("Plugin tuning restored from cache.") ||
                            shown("Pitch calibrated. Using low-latency host tuning.");},
                 "Changed preset was not verified");
            require(isHost() && std::abs(app.engine_.instrument(idx)->parameters().at(0).value-.57)<1e-5,
                    "Recheck reverted a silent preset edit");
        }
        if(language==Language::English) {
            // An isolated frequency probe, not a song. Exercise the actual
            // SONG receiver, audio export and video export with a nonzero cut.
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
        }
        app.stop();
        app.installPitchRoute(idx,pluginStateWithHostPitch(channels.back().pluginState,{}));
        app.pluginPitchEdited(idx);
        require(!channels.back().autoPluginPitch && !isHost(),"Manual opt-out was not retained");
        app.setAutoPluginPitch(false);
        load();
        require(!channels.back().autoPluginPitch && !isHost(),"Disabled preference applied a cached tuning");
    }
    return 0;
}
} // namespace cw
