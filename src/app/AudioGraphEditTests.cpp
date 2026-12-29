// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "ui/AppShell.h"
#include "core/Paths.h"
#include "core/PluginFormat.h"
#include "plugins/PluginHost.h"
#include "plugins/RemoteInstrument.h"
#ifdef _WIN64
#include "project/ProjectIO.h"
#include <nlohmann/json.hpp>
#endif
#include "gui/Font.h"
#include "gui/ParallelRenderer.h"
#include "gui/Png.h"
#include <algorithm>
#include <array>
#include <charconv>
#include <fstream>
#include <chrono>
#include <cstdlib>
#include <iostream>
#include <thread>
#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace cw {
// Explicit device test. Observe the actual mixer output and silence just the
// endpoint buffer so a regression run cannot unexpectedly sound a user patch.
namespace {
AudioDeviceSettings transportTestOutput(){
    AudioDeviceSettings setting{"",48000,256};
    if(const char *match=std::getenv("CW_TEST_TRANSPORT_ENDPOINT");match && *match){
        for(const auto &device:MiniaudioBackend::outputs()){
            std::cout<<"output="<<device.name<<" default="<<device.isDefault<<'\n';
            if(device.name.find(match)==std::string::npos)continue;
            if(!setting.outputId.empty())throw std::runtime_error("Ambiguous test output");
            setting.outputId=device.id;
        }
        if(setting.outputId.empty())throw std::runtime_error("Test output unavailable");
    }
    return setting;
}
struct EditEndpoint:AudioCallbackObserver {
    std::atomic<unsigned> audible{0},silent{0},nonfinite{0};
    void enter() noexcept override{}
    void leave(float *pcm,std::uint32_t frames) noexcept override{
        bool signal=false;
        for(std::size_t i=0;i<2*frames;++i){
            if(!std::isfinite(pcm[i]))++nonfinite;
            signal|=std::abs(pcm[i])>1.e-6f;
            pcm[i]=0;
        }
        if(signal)++audible;
        else ++silent;
    }
};
// An insert can still be playing the previous key when the destination
// note was lost. Check the instrument independently of the mixer and its
// release tails. No extra DSP call, logging or allocation in the callback.
struct SweepEndpoint final:EditEndpoint {
    AudioEngine *engine=nullptr;
    unsigned holdFrames=0;
    std::atomic<std::uint64_t> target{0},held{0},heard{0},unreadable{0};
    std::atomic<float> peak{0};
    std::uint64_t tracking=0,elapsed=0;
    unsigned previousFrames=0;
    std::array<float,512> pcm{};
    void enter() noexcept override {
        // The previous callback may have delivered PCM before all DSP
        // completed. The backend joins that work before the next enter().
        const auto key=target.load(std::memory_order_acquire);
        if(!key || !previousFrames || heard.load(std::memory_order_relaxed)==key)return;
        if(key!=tracking){
            tracking=key;
            elapsed=0;
            unreadable.store(0,std::memory_order_relaxed);
            peak.store(0,std::memory_order_relaxed);
        }
        auto *source=engine->instrument(0);
        if(!source || !source->isNoteHeld(key))return;
        held.store(key,std::memory_order_relaxed);
        elapsed+=previousFrames;
        const auto first=std::uint64_t(source->latencyFrames())+holdFrames;
        if(elapsed<=first)return;
        const auto frames=std::min(256u,previousFrames);
        const auto count=std::min<std::uint64_t>(frames,elapsed-first);
        float level=0;
        if(!source->copyOutputBus(0,pcm.data(),int(frames))){
            unreadable.store(key,std::memory_order_release);
            return;
        }
        for(auto i=2*(frames-count);i<2*frames;++i){
            if(!std::isfinite(pcm[i]))++nonfinite;
            level=std::max(level,std::abs(pcm[i]));
        }
        if(level>peak.load(std::memory_order_relaxed))peak.store(level,std::memory_order_relaxed);
        if(level>1.e-6f)heard.store(key,std::memory_order_release);
    }
    void leave(float *out,std::uint32_t frames) noexcept override {
        previousFrames=frames;
        EditEndpoint::leave(out,frames);
    }
};
}
int runAudioGraphEditTest(const std::filesystem::path &base,const std::filesystem::path &output,
                          Language language,const std::filesystem::path &fixture) {
    using namespace std::chrono_literals;
    using Clock=std::chrono::steady_clock;
    using Edit=AppShell::AudioGraphEdit;
    using Dest=AppShell::PluginDestination;
    const auto factory=base/"resources/preset-plugins/windows-x64";
    const auto module=fixture.empty()?factory/"ChiptuneSynth.clap":fixture;
    auto check=[](bool ok,const std::string &error){if(!ok)throw std::runtime_error(error);};
    gui::Font font;
    font.load(base/"resources/fonts"/(language.external()?"CentweaveSansJP-Regular.ttf":"CentweaveSansSC-Regular.ttf"));
    for(bool isolated:{true,false}){
        const std::string mode=isolated?"isolated":"direct";
        const auto user=output/(mode+"-"+newId());
        std::filesystem::create_directories(user);
        gui::Gui gui(font);
        EditEndpoint song,pat;
        auto owner=std::make_unique<AppShell>(base,user,false);
        auto &app=*owner;
        app.configureUi(language,false,false);
        if(language.external())app.setUiLanguage("ja",false);
        app.autoPluginPitch_=false;
        app.isolatePlugins_=app.isolatePluginsDraft_=isolated;
        auto &d=app.document_;
        d.channels[0].kind="sampler";
        d.channels[0].asset="resources/samples/Drum-Loops/120-crossed.wav";
        d.channels[0].name="120-crossed";
        d.channels[0].mixer=1;
        d.channels[0].sampler.loop=true;
        d.patterns[0].notes={{newId(),Beat{},Beat(32),{PitchBinding::AbsoluteHz,440,{}},.75,d.channels[0].id}};
        d.clips[0].length=Beat(32);
        d.loopRange=true;
        d.loopStart=Beat(2);
        d.loopEnd=Beat(29);
        app.loop_=true;
        app.seekBeat_=3.25;
        app.audioSettings_=transportTestOutput();
        app.device_=std::make_unique<MiniaudioBackend>(app.engine_,app.audioSettings_);
        app.device_->attachObserver(&song,MiniaudioBackend::ObserverScope::PcmOnly);
        std::cout<<mode<<" "<<app.device_->name()<<" "<<app.device_->sampleRate()<<" Hz "<<app.device_->period()
                 <<" frames; "<<pathToUtf8(module.filename())<<std::endl;
        double elapsed=0;
        const auto frame=[&](gui::Input input={}){
            const auto start=Clock::now();
            gui.beginFrame(input,1280,800,elapsed+=.008);
            app.draw(gui);
            gui.endFrame();
            app.pendingPluginEditorId_.clear();
            return std::chrono::duration<double,std::milli>(Clock::now()-start).count();
        };
        const auto audible=[&](EditEndpoint &endpoint){
            const auto initial=endpoint.audible.load();
            const auto limit=Clock::now()+3s;
            while(endpoint.audible.load()==initial && Clock::now()<limit){
                frame();
                std::this_thread::sleep_for(4ms);
            }
            check(endpoint.audible.load()>initial && !endpoint.nonfinite.load(),"Silent/invalid output after graph edit: "+app.status_);
        };
        frame();frame();
        app.play();
        audible(song);
        auto settle=[&](const char *label,bool screenshot=false){
            const auto start=Clock::now();
            const bool pattern=bool(app.rollPreview_);
            const bool running=pattern?app.auditioning_:app.playing_;
            const bool paused=app.paused_;
            auto &engine=pattern?app.auditionEngine_:app.engine_;
            const auto was=engine.position();
            const auto anchor=app.playbackAnchor_;
            std::optional<std::uint64_t> held;
            double worst=0;
            int worstStage=-1,frames=0;
            bool shown=false,finished=false;
            do{
                const auto stage=app.audioGraphEdit_?int(app.audioGraphEdit_->stage):-1;
                const auto ms=frame();
                ++frames;
                if(ms>worst){worst=ms;worstStage=stage;}
                if(app.audioGraphEdit_ && app.audioGraphEdit_->presented){
                    finished|=app.audioGraphEdit_->stage==Edit::Stage::Resume;
                    if(!shown && screenshot){
                        gui::Surface surface;
                        gui::ParallelRenderer renderer;
                        surface.resize(1280,800);
                        renderer.render(surface,gui.drawOrder(),1,gui.theme().desktop);
                        gui::writePng(surface,output/(mode+"-"+label+".png"));
                    }
                    shown=true;
                    if(app.audioGraphEdit_->stage!=Edit::Stage::Pause){
                        check(!app.playing_ && !app.auditioning_,"Audio restarted before the edit finished");
                        if(!held)held=app.audioGraphEdit_->frame;
                        check(*held==app.audioGraphEdit_->frame,"Saved transport moved during graph edit");
                    }
                }
                if(Clock::now()-start>40s)throw std::runtime_error(std::string("Timeout ")+label+" "+app.status_);
                if(app.audioGraphEdit_)std::this_thread::sleep_for(4ms);
            }while(app.audioGraphEdit_ || !app.pluginImports_.empty() || app.projectAudioLoad_ || app.addedAudioPending_);
            const auto now=engine.position();
            std::cout<<mode<<" "<<label<<" frames="<<frames<<" total_ms="
                     <<std::chrono::duration<double,std::milli>(Clock::now()-start).count()
                     <<" max_ui_ms="<<worst<<" stage="<<worstStage<<" from="<<was<<" to="<<now<<" "<<app.status_<<std::endl;
            check(shown,"Missing progress");
            check(finished || std::string_view(label)=="rejected-import" ||
                  std::string_view(label)=="undo-missing-plugin","Missing completion frame");
            check(bool(app.rollPreview_)==pattern && (pattern?app.auditioning_:app.playing_)==running &&
                  app.paused_==paused,"Wrong transport after edit");
            const auto &device=pattern?app.auditionDevice_:app.device_;
            const auto saved=held.value_or(was);
            check(running?(saved>=was && now>=saved && now<=saved+device->playbackServiceFrames()+2*device->period()):
                  now==was,"Wrong resume position");
            if(!pattern && (running || paused)){
                check(app.playbackAnchor_==anchor && app.loop_ && app.engine_.loopEnabled() && d.loopRange &&
                      d.loopStart==Beat(2) && d.loopEnd==Beat(29),"SONG anchor or loop changed");
            }
            check(!PluginWorkerAudioClient::GraphExitScope::pending(),"Uncollected exit");
            if(running)audible(pattern?pat:song);
        };
        app.addMixerInsert();
        settle("add-bus");
        check(d.mixer.size()==10,"Insert not added");
        app.queuePluginImport({module,Dest::Instrument});
        settle("add-instrument",true);
        check(d.channels.size()==2 && app.engine_.instrument(1),"Instrument not added");
        auto *first=app.engine_.instrument(1);
        app.queuePluginImport({factory/"ChiptuneSynth.clap",Dest::Instrument});
        settle("add-another");
        check(d.channels.size()==3 && app.engine_.instrument(1)==first,"Lost the first instance on append");
#ifdef _WIN64
        if(!isolated){
            // A stopped seek has to read CLAP values on the owner thread.
            // It must not queue behind a previous instrument or the FX rack.
            auto *second=app.engine_.instrument(2);
            auto *owner=second?directPluginOwner(*second):nullptr;
            check(owner && owner!=directPluginOwner(*first) && owner!=&app.directPlugins_,
                  "Appended CLAP instrument shares a busy SDK thread");
        }
#endif
        // Both the removed instrument and the survivor must be playing real
        // held notes when the user edits the mixer.
        app.stop();
        auto before=d;
        for(int i=1;i<=2;++i){
            d.patterns[0].notes.push_back({newId(),Beat{},Beat(32),
                {PitchBinding::AbsoluteHz,i==1?432.1:325.5,{}},.35,d.channels[i].id});
        }
        app.changed(std::move(before));
        app.seekBeat_=4.125;
        app.play();
        audible(song);
        auto *last=app.engine_.instrument(2);
        app.queuePluginImport({factory/"Oiko Wow.clap",Dest::Effect,{},1});
        settle("add-wow");
        app.queuePluginImport({factory/"Oiko Weft.vst3",Dest::Effect,{},1});
        settle("add-weft");
        auto *weft=app.engine_.effect(1,1);
        check(weft && app.engine_.effect(1,0),"Missing mixer effects");
        app.stop();
        app.saveTo(user/"saved-inserts.cwv");
        check(app.preparedDocument_ && app.preparedDocument_->mixer.at(1).effects==d.mixer.at(1).effects,
              "Saving did not synchronize the mixer snapshot");
        app.play();
        audible(song);
        check(app.engine_.effect(1,1)==weft && app.engine_.instrument(1)==first && app.engine_.instrument(2)==last,
              "Saving and playing again recreated the unchanged project graph");
        // Exercise the actual trash button and capture the frozen workspace
        // from its click frame, including the two mixer slots.
        app.mixerSelection_=1;
        app.mixerWin_.open=true;
        app.mixerWin_.rect={100,85,1150,670};
        app.mixerDetails_=true;
        gui.bringToFront("mixer");
        frame();frame();
        gui::Rect title;
        for(auto *list:gui.drawOrder())for(const auto &cmd:list->commands())
            if(cmd.type==gui::DrawCmd::Text && std::string_view(list->textData()).substr(cmd.offset,cmd.count)=="Oiko Wow")
                title=cmd.clip;
        check(!title.empty(),"Could not locate Oiko Wow in mixer");
        gui::Input mouse;
        mouse.mouse={title.right()+70,title.cy()};
        frame(mouse);
        mouse.buttons[0]=true;mouse.presses[0]=1;mouse.clickCount[0]=1;frame(mouse);
        mouse.buttons[0]=false;mouse.presses[0]=0;mouse.releases[0]=1;frame(mouse);
        check(app.audioGraphEdit_ && !app.audioGraphEdit_->backdrop.empty(),"Mixer delete did not display progress");
        settle("remove-wow",true);
        check(!app.history_.undoSnapshots().back().mixer.at(1).effects.at(0).state.empty(),
              "Undo lost removed mixer preset");
        check(d.mixer[1].effects.size()==1 && app.engine_.effect(1,0)==weft,"Effect reloaded after slot shift");
        app.deleteInstrumentTrack(1);
        settle("remove-instrument");
        check(!app.history_.undoSnapshots().back().channels.at(1).pluginState.empty(),
              "Undo lost removed instrument preset");
        check(d.channels.size()==2 && app.engine_.instrument(1)==last && app.engine_.effect(1,0)==weft,
              "An unrelated instrument or effect was reloaded");
        app.toggleToolbarPlayback();
        check(app.paused_,"Could not pause SONG");
        // Compare first-time isolated scanning with a normal repeat load.
        // The second instance must retain both the paused cursor and
        // unrelated graph owners, including a shifted mixer effect.
        if(!isolated && std::getenv("CW_TEST_GRAPH_WARM")){
            app.queuePluginImport({module,Dest::Instrument});
            settle("warm-add-instrument",true);
            check(app.paused_ && d.channels.size()==3 && app.engine_.instrument(2) &&
                  app.engine_.instrument(1)==last && app.engine_.effect(1,0)==weft,
                  "Repeat load replaced a survivor or restarted playback");
            app.deleteInstrumentTrack(2);
            settle("warm-remove-instrument");
            check(app.paused_ && d.channels.size()==2 && app.engine_.instrument(1)==last &&
                  app.engine_.effect(1,0)==weft,"Repeat removal changed the paused graph");
        }
        app.queuePluginImport({factory/"Oiko Wow.clap",Dest::Effect,{},3});
        settle("paused-add");
        auto *wow=app.engine_.effect(3,0);
        app.deleteMixerInsert(2);
        settle("paused-remove-bus");
        check(wow && app.engine_.effect(2,0)==wow && d.mixer.size()==9,"Insert remap lost an effect");
        app.queuePluginImport({factory/"Oiko Weft.vst3",Dest::Effect,{},2});
        settle("paused-add-weft");
        check(app.engine_.effect(2,1) && app.engine_.effect(2,0)==wow,"Missing second effect on insert");
        app.toggleToolbarPlayback();
        audible(song);
        app.deleteMixerInsert(2);
        settle("remove-loaded-bus");
        const auto &removed=app.history_.undoSnapshots().back().mixer.at(2).effects;
        check(removed.size()==2 && !removed[0].state.empty() && !removed[1].state.empty(),
              "Undo lost effects when deleting an entire mixer insert");
        app.queuePluginImport({output/"absent.clap",Dest::Instrument});
        settle("rejected-import");
        check(d.channels.size()==2,"Invalid import committed");
        app.stop();
        app.channelIndex_=0;
        app.patternTransport_=true;
        app.auditionDevice_=std::make_unique<MiniaudioBackend>(app.auditionEngine_,app.audioSettings_);
        app.auditionDevice_->attachObserver(&pat,MiniaudioBackend::ObserverScope::PcmOnly);
        const auto coldPat=Clock::now();
        app.playCurrentPattern();
        double longestPat=std::chrono::duration<double,std::milli>(Clock::now()-coldPat).count();
        if(app.pendingPatternStart_){
            app.toggleToolbarPlayback();
            check(!app.pendingPatternStart_ && !app.auditioning_,"Space did not cancel a pending PAT");
            app.playCurrentPattern();
            while(app.pendingPatternStart_ && Clock::now()-coldPat<30s){
                longestPat=std::max(longestPat,frame());
                std::this_thread::sleep_for(4ms);
            }
        }
        std::cout<<mode<<" cold_pattern_ms="<<std::chrono::duration<double,std::milli>(Clock::now()-coldPat).count()
                 <<" worst_frame_ms="<<longestPat<<std::endl;
        audible(pat);
        check(app.rollPreview_ && app.auditioning_,"PAT did not start");
        app.removeMixerEffect(1,0);
        settle("pattern-remove-weft");
        app.toggleToolbarPlayback();
        check(app.rollPreview_ && !app.auditioning_,"Could not pause PAT");
        // A failed mixer operation can still need a separate PAT preload.
        // Complete that preload on the next poll, after the exception.
        check(app.beginAudioGraphEdit("PAT rollback",{},[&]{
            std::promise<std::vector<AppShell::PreparedProjectPlugin>> ready;
            auto cache=app.preparedRollPlugins_?std::move(*app.preparedRollPlugins_):
                AppShell::PreparedRollPlugins{std::make_shared<const Document>(d),{},app.pluginWorkerExecutable(),
                                             app.auditionDevice_->sampleRate(),app.auditionDevice_->pluginBridgeFrames()};
            app.preparedRollPlugins_.reset();
            app.patternWarmups_.push_back({std::move(cache),std::make_shared<std::atomic<bool>>(false),ready.get_future()});
            ready.set_value({});
            throw std::runtime_error("Rejected PAT edit");
        }),"Cannot start PAT rollback check");
        settle("pattern-paused-reject");
        check(app.status_=="Rejected PAT edit" && !app.pendingPatternStart_,"Lost deferred rollback result");
        app.deleteInstrumentTrack(1);
        settle("pattern-paused-remove");
        check(d.channels.size()==1,"PAT instrument not removed");
        app.toggleToolbarPlayback();
        audible(pat);
        app.stop();
        app.addMixerInsert();
        settle("stopped-add");
        check(!app.playing_ && !app.auditioning_ && !app.paused_,"A stopped project started");
        app.queuePluginImport({factory/"ChiptuneSynth.clap",Dest::Instrument});
        settle("stopped-first");
        app.queuePluginImport({factory/"ChiptuneSynth.clap",Dest::Instrument});
        settle("stopped-second");
        const std::array remove{d.channels.at(1).id,d.channels.at(2).id};
        app.deleteInstrumentTracks(remove);
        settle("stopped-remove-pair");
        check(d.channels.size()==1 && app.history_.undoSnapshots().back().channels.size()==3,
              "Multi-select removal must have one undo step");
#ifdef _WIN64
        if(!isolated){
            app.setPatternTransport(false);
            const auto historyStep=[&](const char *label,bool redo=false){
                const auto count=app.history_.undoSnapshots().size();
                gui::Input key;
                key.mods=gui::ModCtrl|(redo?gui::ModShift:gui::ModNone);
                key.keys.push_back({gui::Key::Z,key.mods,false});
                frame(key);
                check(app.audioGraphEdit_ && !app.playing_ && !app.paused_ && !app.auditioning_,
                      std::string(label)+" did not stop and schedule a graph rebuild");
                settle(label);
                check(app.history_.undoSnapshots().size()==(redo?count+1:count-1) &&
                      (redo || app.history_.canRedo()),"History rebuild added or lost an undo step");
            };
            // Start with a single native instrument. Undo has no surviving
            // project graph to borrow from and must finish loading before Play.
            app.deleteInstrumentTrack(0);
            app.queuePluginImport({factory/"ChiptuneSynth.clap",Dest::Instrument});
            settle("history-instrument");
            check(d.channels.size()==1,"Expected one native instrument");
            auto previous=d;
            d.patterns[0].notes.push_back({newId(),Beat{},Beat(32),
                {PitchBinding::AbsoluteHz,440,{}},.5,d.channels[0].id});
            app.changed(std::move(previous));
            app.deleteInstrumentTrack(0);
            settle("history-remove-last");
            const auto original=app.history_.undoSnapshots().back().channels.front();
            check(!app.preparedDocument_ && !original.pluginState.empty(),"Last instrument was not captured");
            historyStep("undo-remove-last");
            auto *restored=app.engine_.instrument(0);
            check(restored && directPluginOwner(*restored) && app.engine_.sourceMatches(0,original) &&
                  d.channels.at(0)==original,"Undo did not restore the native instrument and its patch");
            app.play();
            audible(song);
            check(app.engine_.instrument(0)==restored,"Play reloaded the restored instrument");
            historyStep("redo-remove-last",true);
            check(d.channels.empty() && !app.engine_.instrument(0),"Redo kept the deleted instrument");
            historyStep("undo-remove-last-again");
            app.queuePluginImport({factory/"Oiko Wow.clap",Dest::Effect,{},1});
            settle("history-effect");
            app.play();
            audible(song);
            app.removeMixerEffect(1,0);
            settle("history-remove-effect");
            const auto saved=app.history_.undoSnapshots().back().mixer.at(1).effects.at(0);
            auto *survivor=app.engine_.instrument(0);
            historyStep("undo-remove-effect");
            auto *effect=app.engine_.effect(1,0);
            check(effect && directPluginOwner(*effect) && !saved.state.empty() &&
                  app.engine_.effectMatches(1,0,saved,true) && app.engine_.instrument(0)==survivor,
                  "Undo lost the effect patch or reloaded the surviving instrument");
            historyStep("redo-remove-effect",true);
            check(!app.engine_.effect(1,0) && app.engine_.instrument(0)==survivor,
                  "Redo retired the wrong plugin");
            // Simulate an older revision pointing at a module that was moved
            // since the edit. Track ID and count are deliberately identical.
            const auto working=d;
            auto unavailable=d;
            unavailable.channels[0].asset=pathToUtf8(output/("missing-"+newId()+".clap"));
            app.history_.commit(unavailable,d);
            historyStep("undo-missing-plugin");
            check(d==unavailable && !app.preparedDocument_ && !app.engine_.instrument(0),
                  "A failed history load retained the wrong plugin");
            historyStep("redo-after-failed-load",true);
            auto *recovered=app.engine_.instrument(0);
            check(d==working && recovered && directPluginOwner(*recovered) &&
                  app.engine_.sourceMatches(0,working.channels.front()),
                  "A failed history load prevented recovery through Redo");

            // Apply must finish rebuilding the stopped song at the new clock.
            // The first Space should only seek and start these receivers.
            app.queuePluginImport({factory/"Oiko Weft.vst3",Dest::Effect,{},1});
            settle("settings-insert");
            constexpr double cursor=3.25;
            app.setPlaybackCursor(cursor);
            const bool previousHeadless=app.headlessAudio_;
            app.headlessAudio_=false; // Apply must open a real replacement endpoint.
            app.openAudioSettings();
            app.audioDraft_.sampleRate=44100;
            frame();
            app.dialogScroll_["settings-audio"]=app.dialogContent_.at("settings-audio");
            frame();
            gui::Rect apply;
            for(auto *list:gui.drawOrder())for(const auto &cmd:list->commands())
                if(cmd.type==gui::DrawCmd::Text && cmd.clip.contains({cmd.rect.cx(),cmd.rect.cy()}) &&
                   std::string_view(list->textData()).substr(cmd.offset,cmd.count)==app.L("Apply"))
                    apply=cmd.rect;
            check(!apply.empty(),"Could not locate Apply in audio settings");
            mouse={};
            mouse.mouse={apply.cx(),apply.cy()};
            frame(mouse);
            mouse.buttons[0]=true;mouse.presses[0]=1;mouse.clickCount[0]=1;frame(mouse);
            mouse.buttons[0]=false;mouse.presses[0]=0;mouse.releases[0]=1;frame(mouse);
            check(app.audioGraphEdit_.has_value(),"Apply did not schedule a graph rebuild: "+app.audioError_);
            settle("settings-apply");
            app.headlessAudio_=previousHeadless;
            app.basicSettingsOpen_=false;
            frame();
            check(app.device_ && app.audioSettings_.sampleRate==44100 && app.device_->sampleRate()==44100 &&
                  app.engine_.playbackTimingMatches(44100,app.device_->pluginBridgeFrames()),
                  "Apply left the graph at the old device timing");
            check(!app.playing_ && !app.paused_ && !app.auditioning_ && !app.device_->running() &&
                  app.playbackBeat()==cursor,"Apply started the transport or moved the stopped cursor");
            app.device_->attachObserver(&song,MiniaudioBackend::ObserverScope::PcmOnly);
            const auto prepared=app.preparedDocument_;
            auto *synth=app.engine_.instrument(0);
            auto *insert=app.engine_.effect(1,0);
            check(prepared && *prepared==d && synth && directPluginOwner(*synth) &&
                  insert && directPluginOwner(*insert) && d.mixer.at(1).effects.at(0).enabled,
                  "Apply did not prepare both direct plugins before Space");
            gui::Input space;
            space.keys.push_back({gui::Key::Space,gui::ModNone,false});
            frame(space);
            check(app.playing_ && app.preparedDocument_==prepared && app.engine_.instrument(0)==synth &&
                  app.engine_.effect(1,0)==insert,"Space rebuilt the graph after Apply");
            audible(song);
            frame(space);
            check(!app.playing_ && !app.paused_ && !app.device_->running() && app.playbackBeat()==cursor,
                  "Space did not stop at the original cursor after Apply");
        }
#endif
        std::cout<<"PASS "<<mode<<" song="<<song.audible.load()<<" PAT="<<pat.audible.load()<<std::endl;
    }
    return 0;
}

// Manual test with an actual device. The fixture is an instrument, the
// inserts are the two shipped effects on parallel strips and the master.
int runPluginTransportTest(const std::filesystem::path &base,const std::filesystem::path &output,
                           const std::filesystem::path &fixture){
    using namespace std::chrono_literals;
    using Clock=std::chrono::steady_clock;
    const auto ms=[](auto start){return std::chrono::duration<double,std::milli>(Clock::now()-start).count();};
    const auto check=[](bool good,const std::string &message){if(!good)throw std::runtime_error(message);};
    const auto folder=base/"resources/preset-plugins/windows-x64";
    const auto module=fixture.empty()?folder/"ChiptuneSynth.clap":std::filesystem::absolute(fixture);
    auto secondary=folder/"ChiptuneSynth.clap";
#ifdef _WIN32
    if(const auto *path=_wgetenv(L"CW_TEST_TRANSPORT_SECONDARY");path && *path)
#else
    if(const auto *path=std::getenv("CW_TEST_TRANSPORT_SECONDARY");path && *path)
#endif
        secondary=std::filesystem::absolute(path);
    check(isPluginKind(pluginFileKind(secondary)),"Unknown secondary test instrument format");
    // Optional five-minute run per mode on the physical endpoint. Leave
    // ordinary repros short, including the exported segment in both cases.
    const bool soak=std::getenv("CW_TEST_TRANSPORT_SOAK")!=nullptr;
    const bool monitor=std::getenv("CW_TEST_TRANSPORT_MONITOR")!=nullptr;
    const bool directOnly=std::getenv("CW_TEST_TRANSPORT_DIRECT")!=nullptr;
    const bool isolatedOnly=std::getenv("CW_TEST_TRANSPORT_ISOLATED")!=nullptr;
    check(!directOnly || !isolatedOnly,"Select only one transport test mode");
    const auto setting=[](const char *name,unsigned fallback,unsigned maximum){
        auto text=std::getenv(name);
        if(!text)return fallback;
        unsigned value=0;
        auto end=text+std::char_traits<char>::length(text);
        const auto result=std::from_chars(text,end,value);
        if(result.ec!=std::errc{} || result.ptr!=end || !value || value>maximum)
            throw std::runtime_error(std::string("Invalid test setting: ")+name);
        return value;
    };
    const auto playMs=soak?setting("CW_TEST_TRANSPORT_SOAK_MS",300000,300000):4200;
    const auto sweeps=setting("CW_TEST_TRANSPORT_SWEEPS",1,32);
    std::optional<PluginParameter> modulation,insertGain;
    if(std::getenv("CW_TEST_TRANSPORT_AUTOMATION")){
        // Inspect the bundled test effects only. Never use an arbitrary
        // instrument parameter as a target or edit the user's preset.
        auto probe=makeClap(folder/"Oiko Wow.clap",48000,0);
        for(const auto &p:probe->parameters()){
            if(p.programSelector || p.hidden || p.readOnly || !probe->supportsParameterAutomation(p.id))continue;
            if(!modulation)modulation=p;
            if(p.name=="Amount"){modulation=p;break;}
        }
        check(modulation.has_value(),"No writable modulation parameter in Oiko Wow");
        auto insert=makePlugin(std::filesystem::absolute(folder/"Oiko Weft.vst3"),48000,0,{});
        for(const auto &p:insert->parameters()){
            if(p.name=="Output" && !p.programSelector && !p.hidden && !p.readOnly && insert->supportsParameterAutomation(p.id)){
                insertGain=p;
                break;
            }
        }
        check(insertGain.has_value(),"No writable Output parameter in Oiko Weft");
        std::cout<<"mixer_automation=1 wow_parameter="<<modulation->name<<" id="<<modulation->id
                 <<" weft_parameter="<<insertGain->name<<" id="<<insertGain->id<<std::endl;
    }
#ifdef _WIN32
    // Some SDKs opt into short timer periods, others leave Sleep(3) at
    // ~16 ms. Exercise the same rapid inputs in both hosting modes.
    struct KeyTimer {
        HANDLE timer=CreateWaitableTimerExW(nullptr,nullptr,CREATE_WAITABLE_TIMER_HIGH_RESOLUTION,
                                            TIMER_MODIFY_STATE|SYNCHRONIZE);
        ~KeyTimer(){if(timer)CloseHandle(timer);}
    } delay;
#endif
    auto keyInterval=[&]{
#ifdef _WIN32
        LARGE_INTEGER ticks{};
        ticks.QuadPart=-40000;
        if(delay.timer && SetWaitableTimer(delay.timer,&ticks,0,nullptr,nullptr,FALSE)){
            check(WaitForSingleObject(delay.timer,1000)==WAIT_OBJECT_0,"Keyboard timer timeout");
            return;
        }
#endif
        std::this_thread::sleep_for(4ms);
    };
    gui::Font font;
    font.load(base/"resources/fonts/CentweaveSansSC-Regular.ttf");
    for(bool isolated:{true,false}){
        if(isolated?directOnly:isolatedOnly)continue;
        const std::string mode=isolated?"isolated":"direct";
        const auto user=output/(mode+"-"+newId());
        std::filesystem::create_directories(user);
        gui::Gui gui(font);
        // Trace only the monitor test. Do not synchronously log from the
        // real-time thread or include driver startup in note-on latency.
        struct MonitorProbe final:EditEndpoint {
            struct Sample {unsigned frames;double ms;bool audible;};
            // A synth can have more than 32 blocks of intentional delay.
            std::vector<Sample> first;
            std::vector<std::array<float,512>> pcm;
            std::atomic<unsigned> captured{0};
            Clock::time_point started;
            void enter() noexcept override {started=Clock::now();}
            void leave(float *out,std::uint32_t frames) noexcept override {
                const auto i=captured.load(std::memory_order_relaxed);
                if(i<pcm.size() && frames<=256)std::copy_n(out,2*frames,pcm[i].data());
                const auto before=audible.load(std::memory_order_relaxed);
                EditEndpoint::leave(out,frames);
                if(i<first.size()){
                    first[i]={frames,std::chrono::duration<double,std::milli>(Clock::now()-started).count(),
                              audible.load(std::memory_order_relaxed)!=before};
                    captured.store(i+1,std::memory_order_release);
                }
            }
        } probe;
        if(monitor){
            probe.first.resize(768); // Include the last channel of a cold chord and its tail.
            probe.pcm.resize(probe.first.size());
        }
        SweepEndpoint standard;
        EditEndpoint patternEndpoint;
        EditEndpoint &endpoint=monitor?static_cast<EditEndpoint &>(probe):standard;
        struct ReplacementEndpoint final:EditEndpoint {
#if defined(_WIN32) && defined(_M_X64) && !defined(_M_ARM64EC)
            std::atomic<bool> missingFiber{false};
            void enter() noexcept override {
                if(!IsThreadAFiber())missingFiber.store(true,std::memory_order_relaxed);
            }
#endif
        } replacement;
        auto owner=std::make_unique<AppShell>(base,user,false);
        auto &app=*owner;
        app.configureUi(Language::English,false,false);
        app.isolatePlugins_=app.isolatePluginsDraft_=isolated;
        auto &score=app.document_;
        score.channels[0].kind=pluginFileKind(module);
        score.channels[0].asset=pathToUtf8(module);
        score.channels[0].name=pathToUtf8(module.stem());
        score.channels[0].gain=.4;
        std::cout<<mode<<" secondary="<<pathToUtf8(secondary.filename())<<std::endl;
        score.channels.push_back({.id=newId(),.name=pathToUtf8(secondary.stem()),
            .kind=std::string(pluginFileKind(secondary)),.asset=pathToUtf8(secondary),.mixer=2,.gain=.12});
        auto &notes=score.patterns[0].notes;
        notes.clear();
        for(int beat=0;beat<16;++beat)for(int channel:{0,1}){
            const double hz=(channel?220.:440.)*std::exp2((beat%5)/31.);
            notes.push_back({newId(),Beat(beat),Beat(1),{PitchBinding::AbsoluteHz,hz,{}},.5,score.channels[channel].id});
        }
        score.clips[0].length=Beat(16);
        if(soak){
            for(int beat=0;beat<16;++beat)for(int slot=1;slot<6;++slot){
                const auto hz=440.*std::exp2((beat%5-5*slot)/31.);
                notes.push_back({newId(),Beat(beat),Beat(1),{PitchBinding::AbsoluteHz,hz,{}},.3,score.channels[0].id});
            }
            auto &clip=score.clips[0];
            clip.repeat=true;
            clip.loopLength=Beat(16);
            clip.length=Beat(624);
        }
        for(int bus:{1,2,0})score.mixer[bus].effects.push_back({newId(),pathToUtf8(folder/(bus==2?"Oiko Weft.vst3":"Oiko Wow.clap"))});
        const bool stacked=std::getenv("CW_TEST_TRANSPORT_STACK")!=nullptr;
        if(stacked){
            // Keep both inserts. Repeat each format in series on the master,
            // with separate IDs and values even for identical plug-in classes.
            auto &master=score.mixer[0];
            for(const auto *name:{"Oiko Wow.clap","Oiko Weft.vst3","Oiko Weft.vst3"})
                master.effects.push_back({newId(),pathToUtf8(folder/name)});
            std::cout<<mode<<" master_effects="<<master.effects.size()<<std::endl;
        }
        if(modulation){
            auto &strip=score.mixer[2];
            strip.delayEnabled=strip.compressorEnabled=true;
            strip.delayMs=37;
            strip.sidechain=1;
            score.mixer[0].eqEnabled=true;
            const auto lane=[&](std::string key,double a,double b,std::string target={}){
                score.automation.push_back({newId(),std::move(target),std::move(key),true,false,
                    {{newId(),Beat{},a},{newId(),Beat(5,11),b},{newId(),Beat(3),a},{newId(),Beat(7),b}}});
                if(soak){
                    // Keep the original eight-beat export comparable. Alternate
                    // the sweep through the entire run instead of holding the
                    // last value for all but the first few seconds.
                    auto &points=score.automation.back().points;
                    for(int beat=8;beat<score.clips[0].length.value();beat+=8){
                        std::swap(a,b);
                        points.push_back({newId(),Beat(beat),a});
                        points.push_back({newId(),Beat(11*beat+5,11),b});
                        points.push_back({newId(),Beat(beat+3),a});
                        points.push_back({newId(),Beat(beat+7),b});
                    }
                }
            };
            lane("eq:0:1:db",-2,2);
            lane("builtin-fx:2:compressor-threshold",-40,-16);
            lane("builtin-fx:2:delay-wet",4,25);
            lane("plugin:"+std::to_string(modulation->id),.12,.55,score.mixer[1].effects[0].id);
            // Interleave both native formats with built-ins and use off-grid knots.
            lane("plugin:"+std::to_string(insertGain->id),.36,.52,score.mixer[2].effects[0].id);
            lane("eq:0:1:q",.7,1.3);
            lane("builtin-fx:2:compressor-ratio",2,4);
            if(stacked){
                const auto &slots=score.mixer[0].effects;
                const auto amount="plugin:"+std::to_string(modulation->id);
                const auto gain="plugin:"+std::to_string(insertGain->id);
                lane(amount,.23,.40,slots[0].id);
                lane(amount,.37,.08,slots[1].id);
                lane(gain,.41,.52,slots[2].id);
                lane(gain,.55,.45,slots[3].id);
                std::cout<<mode<<" automation_lanes="<<score.automation.size()<<std::endl;
            }
            const auto &points=score.automation.back().points;
            std::cout<<mode<<" automation_points_per_lane="<<points.size()
                     <<" last_beat="<<points.back().at.value()<<std::endl;
        }
        app.audioSettings_=transportTestOutput();
        app.device_=std::make_unique<MiniaudioBackend>(app.engine_,app.audioSettings_);
        standard.engine=&app.engine_;
        standard.holdFrames=unsigned(app.device_->sampleRate()*setting("CW_TEST_TRANSPORT_KEY_HOLD_MS",0,500)/1000.);
        app.device_->attachObserver(&endpoint,MiniaudioBackend::ObserverScope::PcmOnly);
        app.device_->enableTiming(true);
        double elapsed=0;
        auto frame=[&](gui::Input in={}){
            const auto start=Clock::now();
            gui.beginFrame(in,1280,800,elapsed+=.008);
            app.draw(gui);
            gui.endFrame();
            return ms(start);
        };
        frame();frame();
        if(monitor){
            // Leave the first four seconds free of arrangement notes. Sound
            // in this interval must come from the monitored MIDI input.
            std::erase_if(score.patterns[0].notes,[](const auto &note){return note.start.value()<8;});
            app.auditionDevice_=std::make_unique<MiniaudioBackend>(app.auditionEngine_,app.audioSettings_);
            app.auditionDevice_->attachObserver(&patternEndpoint,MiniaudioBackend::ObserverScope::PcmOnly);
            app.midiInput_=MidiInputPort::createLoopback();
            app.midiMonitor_=AppShell::MidiMonitor::Explicit;
        }
#ifdef _WIN64
        // Hold the dedicated endpoint queue until SONG is ready. A slow
        // driver must not block the GUI or waste a successfully opened device.
        const bool latePreview=!monitor && std::getenv("CW_TEST_TRANSPORT_LATE_PREVIEW") &&
            (isolated || score.channels[0].kind=="vst2");
        std::promise<void> releasePreview;
        if(latePreview){
            app.previewDeviceOwner_.start();
            app.previewDeviceOwner_.submit([gate=releasePreview.get_future()]{
                if(gate.wait_for(30s)!=std::future_status::ready)throw std::runtime_error("Preview release timed out");
            });
        }
#endif
        const auto begin=Clock::now();
        app.beginProjectAudioLoad();
        double worst=ms(begin);
        std::string worstStage="begin";
        while(app.projectAudioLoad_){
            const auto &load=*app.projectAudioLoad_;
            const auto stage=load.loaded.size()<load.sources.size()?
                std::to_string(load.loaded.size())+"/"+std::to_string(load.sources.size()):
                std::string("graph-")+std::to_string(int(load.stage));
            if(const auto duration=frame();duration>worst){worst=duration;worstStage=stage;}
            check(ms(begin)<60000,"Project loading stalled");
            std::this_thread::sleep_for(4ms);
        }
        check(app.engine_.instrument(0) && app.engine_.effect(1,0) && app.engine_.effect(2,0) &&
              app.engine_.effect(0,0),"Failed to load mixer: "+app.status_);
        std::cout<<mode<<" "<<app.device_->name()<<" rate="<<app.device_->sampleRate()<<" period="<<app.device_->period()
                 <<" load_ms="<<ms(begin)<<" worst_frame_ms="<<worst<<" at="<<worstStage<<std::endl;
#ifdef _WIN64
        if(latePreview){
            check(!app.auditionDevice_ && app.previewOpen_.task.valid(),"Slow preview blocked SONG or was discarded");
            const auto previousFrames=app.audioSettings_.bufferFrames;
            app.audioSettings_.bufferFrames=previousFrames==256?512:256;
            check(!app.waitingForPreviewDevice() && app.previewOpen_.task.valid(),"Stale preview blocked the new settings");
            app.audioSettings_.bufferFrames=previousFrames;
            app.playCurrentPattern();
            check(app.pendingPatternStart_ && !app.auditionDevice_,"PAT reopened a pending endpoint");
            app.toggleToolbarPlayback();
            check(!app.pendingPatternStart_ && !app.auditioning_,"Space did not cancel the late-device PAT");
            // The test wires up the real device explicitly after constructing
            // the GUI. Exercise the interactive (device-backed) key path.
            const bool previousHeadless=app.headlessAudio_;
            app.headlessAudio_=false;
            app.paused_=true;
            app.keyboardOn(440,.4,true);
            check(!app.previewOpen_.heldChannel.empty() && !app.auditionDevice_,"Paused preview reopened a pending endpoint");
            app.keyboardOff();
            check(app.previewOpen_.heldChannel.empty() && !app.keyboardId_,"Late device retained a released key");
            // Deliver the mouse release in the very frame that adopts the
            // device. A spurious note-on would also start the preview stream.
            app.keyboardOn(440,.4,true);
            check(!app.previewOpen_.heldChannel.empty(),"Second preview key did not wait for the device");
            releasePreview.set_value();
            const auto released=Clock::now();
            check(app.previewOpen_.task.wait_for(5s)==std::future_status::ready,"Late preview was not ready");
            gui::Input up;
            up.releases[0]=1;
            frame(up);
            check(app.auditionDevice_ && !app.previewOpen_.task.valid(),"Late preview was not adopted");
            check(!app.auditioning_ && !app.auditionDevice_->running() && !app.keyboardId_ &&
                  app.previewOpen_.heldChannel.empty(),"Same-frame release started a late preview");
            app.paused_=false;
            app.headlessAudio_=previousHeadless;
            std::cout<<mode<<" late_preview_ms="<<ms(released)<<std::endl;
        }
#endif
        // A failed device tick releases the graph, so read the latched
        // queue and round-trip times before asking the UI to handle it.
        auto reportBridges=[&](bool all){
            const auto report=[&](IInstrument *receiver,int bus,std::size_t index){
                if(!receiver)return;
                const auto state=isolatedDiagnostics(*receiver);
                if(!state || (!all && !state->failureLatched))return;
                std::cout<<mode<<" bridge_bus="<<bus<<" index="<<index
                         <<" frames="<<state->bridgeFrames<<" scheduling="<<isolatedSchedulingFlags(*receiver).value_or(0)
                         <<" submitted="<<state->submitted<<" completed="<<state->completed
                         <<" max_queue_ms="<<state->maxQueueNs/1e6<<" max_rpc_ms="<<state->maxRoundTripNs/1e6
                         <<" failure="<<state->failure<<" frame="<<state->failureClock
                         <<" due="<<state->failureDue<<" queued="<<state->failureQueued
                         <<" in_flight_ms="<<state->failureRoundTripNs/1e6<<std::endl;
            };
            for(std::size_t i=0;i<score.channels.size();++i)report(app.engine_.instrument(i),-1,i);
            for(std::size_t bus=0;bus<score.mixer.size();++bus)
                for(std::size_t i=0;i<score.mixer[bus].effects.size();++i)report(app.engine_.effect(bus,i),int(bus),i);
        };
        double monitorUiMs=0;
        const auto signal=[&](EditEndpoint *alternate=nullptr){
            auto &observed=alternate?*alternate:endpoint;
            const auto start=Clock::now();
            const auto target=observed.audible.load()+(monitor?setting("CW_TEST_TRANSPORT_MONITOR_HOLD",12,300):12);
            const auto key=standard.target.load(std::memory_order_relaxed);
            const auto ready=[&]{return observed.audible.load()>=target &&
                (!key || standard.heard.load(std::memory_order_acquire)==key);};
            while(!ready() && ms(start)<4000){
                if(alternate==&patternEndpoint){
                    if(const auto requests=app.auditionEngine_.observePluginRestartRequests();requests){
                        std::cout<<mode<<" PAT restart sources="<<requests.sources<<" shared="<<app.patternSourceMask_;
                        for(std::size_t i=0;i<requests.effects.size();++i)
                            if(requests.effects[i])std::cout<<" bus="<<i<<" slots="<<requests.effects[i];
                        std::cout<<std::endl;
                    }
                }
                reportBridges(false);
                monitorUiMs=std::max(monitorUiMs,frame());
                std::this_thread::sleep_for(4ms);
            }
            if(monitor && observed.audible.load()<target){
                const auto timing=app.engine_.midiInputTiming();
                if(auto live=app.engine_.liveProgramInputStatus())
                    std::cout<<mode<<" active="<<live->active<<" preparing="<<live->preparing
                             <<" failed="<<live->failed<<" detail="<<live->reason<<std::endl;
                std::cout<<mode<<" midi_mask="<<app.engine_.instrument(0)->midiNoteChannelMask()
                         <<" received="<<timing.received<<" dispatched="<<timing.dispatched
                         <<" rejected="<<timing.rejectedNotes<<" quarantined="<<app.midiHistoryQuarantined_
                         <<" error="<<app.midiError_<<std::endl;
            }
            if(!ready() || observed.nonfinite || app.pluginFailure_){
                reportBridges(true);
                const auto input=app.engine_.midiInputTiming();
                std::cout<<mode<<" signal_failure target="<<target<<" audible="<<observed.audible
                         <<" silent="<<observed.silent<<" nonfinite="<<observed.nonfinite
                         <<" destination="<<key<<" held="<<standard.held<<" heard="<<standard.heard<<" source_peak="<<standard.peak
                         <<" unreadable="<<standard.unreadable
                         <<" key="<<app.keyboardId_<<" song="<<app.keyboardMain_<<" preview="<<app.enginePreviewing_
                         <<" audition="<<app.auditioning_<<" plugin_failure="<<app.pluginFailure_
                         <<" dropped="<<app.engine_.droppedPreviewEvents()<<" rejected="<<input.rejectedNotes
                         <<" dispatched="<<input.dispatched;
                if(app.device_)std::cout<<" running="<<app.device_->running()
                    <<" max_ms="<<app.device_->callbackTiming().maxNs/1e6;
                std::cout<<" audio_error="<<app.engine_.processingErrorReason()<<" status="<<app.status_<<std::endl;
            }
            check(!key || standard.heard.load(std::memory_order_acquire)==key,
                  "No instrument signal at the end of the keyboard sweep: "+app.status_);
            check(observed.audible.load()>=target && !observed.nonfinite && !app.pluginFailure_,
                  "No valid audio after transport: "+app.status_);
        };
        if(monitor){
            check(app.engine_.pluginInputPrimed(0),"The selected instrument was not primed: "+app.midiError_);
            const auto loaded=app.device_->callbackTiming();
            const auto initialWork=app.device_->mixTiming();
            const auto start=Clock::now();
            app.play();
            const auto monitorPlayMs=ms(start);
            check(app.playing_ && app.midiAudioEngine_==&app.engine_,"MIDI was not attached to the playing graph: "+app.midiError_);
            const auto send=[&](unsigned packet,bool pump=true){
                const auto ns=std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now().time_since_epoch()).count();
                check(app.midiInput_ && app.midiInput_->inject({packet,0,std::uint64_t(ns)}),"MIDI input rejected a note");
                if(pump)monitorUiMs=std::max(monitorUiMs,frame());
            };
            const auto channel=setting("CW_TEST_TRANSPORT_MIDI_CHANNEL",1,16)-1;
            const auto members=setting("CW_TEST_TRANSPORT_MIDI_COUNT",1,16-channel);
            const auto beforeKey=app.device_->callbackTiming();
            if(std::getenv("CW_TEST_TRANSPORT_REJECT_CHANNEL")){
                check(app.engine_.instrument(0)->midiNoteChannelMask()==1 && channel==0,
                      "Rejection fixture requires a single-channel receiver");
                send(145|(71<<8)|(78<<16));
                send(129|(71<<8));
            }
            const auto inputStart=Clock::now();
            for(unsigned i=0;i<members;++i)
                send(144|(channel+i)|((69-i)<<8)|(78<<16),i+1==members);
            double admissionMs=0;
            if(members>1){
                // Admit the whole chord before measuring post-load continuity.
                // A single sounding key must not hide a stuck private channel.
                for(;;){
                    const auto live=app.engine_.liveProgramInputStatus();
                    const auto timing=app.engine_.midiInputTiming();
                    check(live && !live->failed && !timing.rejectedNotes && ms(inputStart)<3500,
                          "Could not admit all monitored MIDI channels: "+app.midiError_);
                    if(timing.dispatched>=members && !live->preparing && live->active>=members+(channel!=0))break;
                    monitorUiMs=std::max(monitorUiMs,frame());
                    std::this_thread::sleep_for(4ms);
                }
                admissionMs=ms(inputStart);
            }
            signal();
            if(std::getenv("CW_TEST_TRANSPORT_REJECT_CHANNEL")){
                const auto live=app.engine_.liveProgramInputStatus();
                check(app.engine_.midiInputTiming().rejectedNotes==1 && live && !live->failed,
                      "Rejected channel broke the valid MIDI receiver");
            }
            for(unsigned i=0;i<members;++i)send(128|(channel+i)|((69-i)<<8),i+1==members);
            check(app.engine_.position()<app.device_->sampleRate()*4 && !app.midiHistoryQuarantined_,
                  "No isolated MIDI signal before the arrangement entered");
            const auto played=app.device_->callbackTiming();
            const auto traces=probe.captured.load(std::memory_order_acquire);
            std::cout<<mode<<" monitor=ok play_ms="<<monitorPlayMs<<" audible="<<endpoint.audible.load()
                     <<" over_budget="<<played.overBudget<<" max_ms="<<played.maxNs/1e6
                     <<" load_callbacks="<<loaded.callbacks<<" load_over="<<loaded.overBudget
                     <<" pre_key_callbacks="<<beforeKey.callbacks<<" pre_key_over="<<beforeKey.overBudget
                     <<" callbacks="<<played.callbacks<<" monitor_ui_ms="<<monitorUiMs<<" channel="<<channel+1
                     <<" channels="<<members<<" admission_ms="<<admissionMs<<std::endl;
            const auto stopBegin=Clock::now();
            app.stop();
            const auto work=app.device_->mixTiming();
            std::cout<<mode<<" monitor_stop_ms="<<ms(stopBegin)
                     <<" full_mix_blocks="<<work.blocks-initialWork.blocks
                     <<" early_mix_blocks="<<work.early-initialWork.early
                     <<" full_mix_over_budget="<<work.fullWorkOverBudget-initialWork.fullWorkOverBudget
                     <<" session_max_mix_ms="<<work.maxFullWorkNs/1e6<<std::endl;
            std::ofstream captured(user/"monitor.f32",std::ios::binary);
            for(unsigned i=0;i<traces;++i){
                const auto &sample=probe.first[i];
                check(sample.frames<=256,"Unexpected monitor block size");
                captured.write(reinterpret_cast<const char *>(probe.pcm[i].data()),2*sample.frames*sizeof(float));
                std::cout<<mode<<" monitor_block="<<i<<" frames="<<sample.frames
                         <<" render_ms="<<sample.ms<<" signal="<<sample.audible<<'\n';
            }
            captured.close();
            check(bool(captured) && traces>0,"Could not capture monitor output");
            continue;
        }
        std::array<std::vector<double>,4> times;
        auto toggle=[&](int index){
            const auto start=Clock::now();
            if(index==1 || index==2)app.toggleToolbarPlayback();
            else{
                gui::Input in;
                in.keys.push_back({gui::Key::Space,gui::ModNone,false});
                frame(std::move(in));
            }
            times[index].push_back(ms(start));
        };
#ifdef _WIN64
        if(std::getenv("CW_TEST_TRANSPORT_POLICY")){
            // Switch between the normal endpoint and a local compensated
            // insert without rebuilding the project or discarding its clock.
            check(!isolated && !stacked,"Use direct 64-bit instruments with the default transport test rack");
            toggle(0);signal();
            const auto initial=app.device_->mixTiming();
            check(initial.blocks && initial.deviceUsesBasePriority,"Need a shared WASAPI endpoint and a compensated local insert");
            bool previous=true;
            for(bool enabled:{true,false,false,true,true}){
                if(previous!=enabled){
                    const auto before=score;
                    for(unsigned bus:{1u,2u})score.mixer.at(bus).effects.at(0).enabled=enabled;
                    app.changed(before);
                    const auto changedAt=Clock::now();
                    while((!app.preparedDocument_ || *app.preparedDocument_!=score) && ms(changedAt)<1500){
                        frame();
                        std::this_thread::sleep_for(4ms);
                    }
                    check(app.playing_ && app.preparedDocument_ && *app.preparedDocument_==score,
                          "Live bypass failed to reach the prepared graph: "+app.status_);
                    signal();
                }
                toggle(1);
                const auto at=app.engine_.position();
                const auto starts=app.device_->deviceEvents().started;
                const auto mix=app.device_->mixTiming();
                check(app.paused_ && !app.device_->running() && app.engine_.hasCompensatedDeviceWork()==enabled,
                      "Unexpected scheduling class after bypass");
                frame();
                check(app.engine_.position()==at,"Paused position advanced during bypass");
                toggle(2);signal();
                const auto active=app.device_->mixTiming();
                const auto events=app.device_->deviceEvents();
                std::cout<<mode<<" compensated="<<enabled<<" previous="<<previous
                         <<" restarts="<<events.started-starts<<" device_base_priority="<<active.deviceUsesBasePriority
                         <<" deadline_thread_limit="<<active.deadlineThreadLimit
                         <<" mix_blocks="<<active.blocks-mix.blocks<<" resume_ms="<<times[2].back()<<std::endl;
                check(app.playing_ && app.engine_.position()>at && !events.unexpectedStops && !events.streamDisrupted(),
                      "Changing the insert lost the playhead or interrupted the endpoint");
                check(active.deviceUsesBasePriority==enabled && (enabled || !active.deadlineThreadLimit) &&
                      (active.blocks>mix.blocks)==enabled,"Stale endpoint scheduling after resume");
                check(events.started==starts+unsigned(previous!=enabled),
                      "Expected a device restart only when the scheduling class changes");
                previous=enabled;
            }
            toggle(3);
            continue;
        }
        if(std::getenv("CW_TEST_TRANSPORT_PRESETS")){
            // Save the live patch, change only the host gain/bypass in the
            // scratch preset, then load through the actual preset menu path.
            // Keep the endpoint observer attached across the graph change.
            using Target=AppShell::PresetTarget;
            using Action=AppShell::PresetAction;
            const auto patterns=score.patterns;
            const auto automation=score.automation;
            toggle(0);
            signal();
            for(std::size_t bus:{0,1,2}){
                if(bus==1)toggle(1);
                const bool paused=bus==1;
                const auto id=bus?score.mixer[bus].effects[0].id:score.channels[0].id;
                const Target target{bus?Target::Kind::PluginEffect:Target::Kind::Channel,id};
                const auto file=user/("patch-"+std::to_string(bus)+".cwpreset");
                app.fileChooser_=[file,check](FileDialogKind kind){
                    check(kind==FileDialogKind::PresetSave || kind==FileDialogKind::PresetOpen,"Unexpected file dialog");
                    return std::optional<std::filesystem::path>(file);
                };
                const auto exercise=[&](Action action,bool reenable=false){
                    const auto at=app.engine_.position();
                    const auto clicked=Clock::now();
                    app.runPresetAction(target,action);
                    const auto dispatch=ms(clicked);
                    double longest=dispatch;
                    const char *phase="dispatch";
                    unsigned updates=0,validated=0,writes=0,duplicateLoads=0;
                    while(app.audioGraphEdit_ && ms(clicked)<90000){
                        if(app.audioGraphEdit_->pollValidation)++validated;
                        if(app.audioGraphEdit_->writingPreset)++writes;
                        if(const auto &graph=app.projectAudioLoad_;graph && graph->loaded.size()<graph->sources.size()){
                            const auto [channel,effect]=graph->sources[graph->loaded.size()];
                            if((channel?channel->id:effect->id)==id &&
                               (graph->sourceTask.valid() || graph->needsVst2Bridge.valid() || !graph->isolated.empty()))
                                ++duplicateLoads;
                        }
                        const auto &edit=*app.audioGraphEdit_;
                        using Stage=AppShell::AudioGraphEdit::Stage;
                        const auto phaseAtStart=[&]{
                            switch(edit.stage){
                            case Stage::Pause:return "pause";
                            case Stage::Apply:return edit.writingPreset?"write":edit.pollValidation?"validate":"capture";
                            case Stage::Rebuild:return "rebuild";
                            case Stage::Load:return "load";
                            case Stage::Retire:return "retire";
                            case Stage::Resume:return "resume";
                            }
                            return "other";
                        }();
                        const auto elapsedMs=frame();
                        if(elapsedMs>longest){longest=elapsedMs;phase=phaseAtStart;}
                        ++updates;
                        std::this_thread::sleep_for(4ms);
                    }
                    check(!app.audioGraphEdit_ && updates && (action==Action::Save || validated) &&
                          app.paused_==paused && app.playing_==!paused && !app.pluginFailure_,
                          "Preset operation interrupted the transport: "+app.status_);
                    check((action!=Action::Save || writes) && !duplicateLoads,
                          "Preset write missed the worker or the validated receiver was loaded twice");
                    check(score.patterns==patterns && score.automation==automation,
                          "Changing a plugin preset changed the score or automation");
                    const auto duration=ms(clicked);
                    if(paused)check(app.engine_.position()==at && !app.device_->running(),"Preset moved paused playhead");
                    else{
                        signal();
                        check(app.engine_.position()>at,"Preset did not resume the transport");
                    }
                    std::cout<<mode<<" preset_target="<<bus<<" action="<<(action==Action::Save?"save":"open")
                             <<" paused="<<paused<<" frames="<<updates<<" validating="<<validated
                             <<" reenable="<<reenable<<" writing="<<writes<<" duplicate_loads="<<duplicateLoads
                             <<" total_ms="<<duration<<" worst_frame_ms="<<longest
                             <<" dispatch_ms="<<dispatch<<" worst_phase="<<phase<<std::endl;
                };
                exercise(Action::Save);
                auto data=loadPresetData(file);
                auto preset=parseProjectData(std::move(data["project"]));
                if(bus)preset.mixer[0].effects.at(0).enabled=false;
                else preset.channels.at(0).gain=.3125;
                data["project"]=projectData(preset,false);
                savePresetData(data,file);
                exercise(Action::Browse);
                check(bus ? !score.mixer[bus].effects[0].enabled : score.channels[0].gain==.3125,
                      "Saved plugin preset was not applied: "+app.status_);
                if(bus){
                    preset.mixer[0].effects.at(0).enabled=true;
                    data["project"]=projectData(preset,false);
                    savePresetData(data,file);
                    exercise(Action::Browse,true);
                    check(score.mixer[bus].effects[0].enabled && app.engine_.effect(bus,0),
                          "Re-enabled insert missing after reading the original preset");
                }
                if(paused){toggle(2);signal();}
            }
            app.fileChooser_={};
            toggle(3);
            reportBridges(true);
            continue;
        }
#endif
        // Fail at the first affected key. The next press can construct a
        // separate audition graph and overwrite the original failure reason.
        const auto verifyKey=[&](int edo,int step,const char *stage){
            const auto target=standard.target.load(std::memory_order_relaxed);
            if(app.keyboardMain_ && app.keyboardId_ && app.enginePreviewing_ && !app.pluginFailure_ &&
               (!target || app.keyboardId_==target))return;
            reportBridges(true);
            std::cout<<mode<<" sweep_failure="<<edo<<" step="<<step<<" stage="<<stage<<" target="<<target
                     <<" key="<<app.keyboardId_<<" song="<<app.keyboardMain_<<" preview="<<app.enginePreviewing_
                     <<" audition="<<app.auditioning_<<" prepared="<<bool(app.preparedDocument_)
                     <<" plugin_failure="<<app.pluginFailure_<<" dropped="<<app.engine_.droppedPreviewEvents();
            if(app.device_){
                const auto timing=app.device_->callbackTiming();
                std::cout<<" callbacks="<<timing.callbacks<<" max_ms="<<timing.maxNs/1e6
                         <<" over_budget="<<timing.overBudget;
            }
            std::cout<<" audio_error="<<app.engine_.processingErrorReason()<<" status="<<app.status_<<std::endl;
            throw std::runtime_error(!app.keyboardId_?"Glissando lost the held key":
                !app.keyboardMain_?"Glissando selected a separate audition graph":"Glissando stopped the selected instrument");
        };
        // Use the real preview queue with the selected instrument and its
        // effects. A fast sweep crosses both Nyquist and MIDI's upper edge.
        for(unsigned repetition=0;repetition<sweeps;++repetition)for(int edo:{31,22}){
            const auto sweep=Clock::now();
            const auto before=app.device_->callbackTiming();
            const auto mixBefore=app.device_->mixTiming();
            double worstKey=0;
            for(int step=6*edo;step>=0;--step){
                if(!step)standard.target.store(AudioEngine::keyboardPreviewBit|app.previewCounter_,std::memory_order_release);
                const auto key=Clock::now();
                app.keyboardOn(440.*std::exp2(double(step)/edo),.35,true);
                worstKey=std::max(worstKey,ms(key));
                verifyKey(edo,step,"press");
                if((step%4)==0){
                    reportBridges(false);
                    if(const auto requests=app.engine_.observePluginRestartRequests();requests){
                        std::cout<<mode<<" sweep_restart="<<edo<<" step="<<step<<" sources="<<requests.sources
                                 <<" replay="<<requests.replaySources;
                        for(std::size_t bus=0;bus<requests.effects.size();++bus)
                            if(requests.effects[bus])std::cout<<" bus="<<bus<<" slots="<<requests.effects[bus];
                        std::cout<<std::endl;
                    }
                    frame();
                    verifyKey(edo,step,"frame");
                }
                keyInterval();
            }
            check(app.keyboardMain_ && app.keyboardId_,"Glissando lost the selected instrument");
            signal();
            verifyKey(edo,0,"signal");
            standard.target.store(0,std::memory_order_release);
            check(!app.engine_.droppedPreviewEvents(),"Preview queue overflow during sweep");
            app.keyboardOff();
            app.stopAtPlaybackAnchor();
            const auto after=app.device_->callbackTiming();
            const auto mixAfter=app.device_->mixTiming();
            std::cout<<mode<<" sweep="<<edo<<" worst_key_ms="<<worstKey<<" sweep_ms="<<ms(sweep)
                     <<" source_peak="<<standard.peak<<" source_hold_frames="<<standard.holdFrames
                     <<" over_budget="<<after.overBudget-before.overBudget<<"/"<<after.callbacks-before.callbacks
                     <<" session_max_callback_ms="<<after.maxNs/1e6
                     <<" early="<<mixAfter.early-mixBefore.early<<"/"<<mixAfter.blocks-mixBefore.blocks
                     <<" full_over="<<mixAfter.fullWorkOverBudget-mixBefore.fullWorkOverBudget
                     <<" session_max_mix_ms="<<mixAfter.maxFullWorkNs/1e6<<std::endl;
        }
        if(std::getenv("CW_TEST_TRANSPORT_SWEEP_ONLY")){
            reportBridges(true);
            std::cout<<mode<<" sweeps_passed="<<2*sweeps<<std::endl;
            continue;
        }
        const auto beforeCycles=app.device_->callbackTiming();
        for(int cycle=0;cycle<8;++cycle){
            toggle(0);signal();
            toggle(1);
            const auto at=app.engine_.position();
            check(app.paused_ && !app.playing_ && !app.device_->running(),"Pause failed");
            frame();
            std::this_thread::sleep_for(15ms);
            check(app.engine_.position()==at,"Paused position advanced");
            toggle(2);signal();
            check(app.playing_ && app.engine_.position()>at,"Resume lost the playhead");
            toggle(3);
            check(!app.playing_ && !app.paused_ && !app.engine_.position() && !app.device_->running(),
                  "Space did not reset the transport");
        }
        const auto timing=app.device_->callbackTiming();
        std::cout<<mode<<" callbacks="<<timing.callbacks<<" over_budget="<<timing.overBudget
                 <<" transport_over_budget="<<timing.overBudget-beforeCycles.overBudget
                 <<" starts="<<app.device_->deviceEvents().started<<" p99_load="<<timing.percentile(.99);
        for(int i=0;i<4;++i){
            std::ranges::sort(times[i]);
            std::cout<<" "<<std::array{"start","pause","resume","stop"}[i]<<"_ms(median/max)="
                     <<times[i][times[i].size()/2]<<"/"<<times[i].back();
        }
        std::cout<<std::endl;
        // Stop handed back the graph even when the WASAPI stream stays open.
        // Change both controls before resuming. Both taps mute the endpoint.
        const auto oldBlocks=endpoint.audible.load()+endpoint.silent.load();
        app.device_->attachObserver(&replacement,MiniaudioBackend::ObserverScope::PcmOnly);
        app.device_->enableTiming(false);
        app.toggleTransport();
        signal(&replacement);
        app.toggleTransport();
        check(!app.device_->running() && endpoint.audible.load()+endpoint.silent.load()==oldBlocks &&
              app.device_->callbackTiming().callbacks==timing.callbacks,"Stopped observer or timing remained active");
#if defined(_WIN32) && defined(_M_X64) && !defined(_M_ARM64EC)
        check(!replacement.missingFiber.load(),"Reusable output thread lacks a caller fiber");
#endif
        app.device_->attachObserver(&endpoint,MiniaudioBackend::ObserverScope::PcmOnly);
        app.device_->enableTiming(true);
        // A parked stream must release the endpoint after a longer idle and
        // be able to reopen with the graph and observer intact.
        std::this_thread::sleep_for(1050ms);
        frame();
        check(!app.device_->running() && app.engine_.position()==0,"Idle transport advanced");
        const auto starts=app.device_->deviceEvents().started;
        toggle(0);signal();
        check(app.device_->deviceEvents().started>starts,"The idle endpoint did not reopen");
        const auto empty=endpoint.silent.load();
        const auto heard=endpoint.audible.load();
        const auto continuous=app.device_->callbackTiming();
        const auto workStart=app.device_->mixTiming();
        const auto opened=Clock::now();
        while(ms(opened)<playMs){
            reportBridges(false);
            frame();
            check(app.playing_ && !app.pluginFailure_,"Plugin failed during continuous playback: "+app.status_);
            std::this_thread::sleep_for(8ms);
        }
        const auto last=app.device_->callbackTiming();
        const auto gaps=endpoint.silent.load()-empty;
        auto sustained=last;
        sustained.callbacks-=continuous.callbacks;
        for(std::size_t i=0;i<sustained.histogram.size();++i)sustained.histogram[i]-=continuous.histogram[i];
        std::cout<<mode<<" continuous audible="<<endpoint.audible.load()-heard<<" silent="<<gaps
                 <<" over_budget="<<last.overBudget-continuous.overBudget<<" p99_load="<<sustained.percentile(.99)
                 <<" duration_ms="<<ms(opened)<<" session_max_callback_ms="<<last.maxNs/1e6
                 <<" continuous_timed_callbacks="<<sustained.callbacks<<std::endl;
        reportBridges(true);
        check(!gaps && endpoint.audible.load()>heard,"Unexpected silence after idle resume");
        toggle(3);
        check(app.device_->callbackTiming().callbacks>timing.callbacks,"Timing did not resume after idle");
        const auto work=app.device_->mixTiming();
        if(auto *source=app.engine_.instrument(0);source && remoteBridgeLatency(*source)){
            // Only a local receiver can have deferred compensation writes.
            auto *other=app.engine_.instrument(1);
            if(!other || remoteBridgeLatency(*other))
                check(work.early==workStart.early,"Bridge-only graph handed off an unfinished mix");
        }
        if(work.blocks>workStart.blocks)
            std::cout<<mode<<" full_mix_blocks="<<work.blocks-workStart.blocks
                     <<" early_mix_blocks="<<work.early-workStart.early
                     <<" device_base_priority="<<work.deviceUsesBasePriority
                     <<" deadline_thread_limit="<<work.deadlineThreadLimit
                     <<" full_mix_over_budget="<<work.fullWorkOverBudget-workStart.fullWorkOverBudget
                     <<" session_max_mix_ms="<<work.maxFullWorkNs/1e6<<std::endl;
        check(!app.device_->deviceEvents().unexpectedStops && !endpoint.nonfinite,"Unexpected device stop or invalid audio");
        if(!isolated && std::getenv("CW_TEST_TRANSPORT_UI")){
            // Exercise a cold PAT while the large instrument, second source
            // and both inserts are still present. Capture from a muted live
            // endpoint just as for SONG, then use both real UI exporters.
            app.stop();
            app.patternTransport_=true;
            app.channelIndex_=0;
            if(!app.auditionDevice_)app.auditionDevice_=std::make_unique<MiniaudioBackend>(
                app.auditionEngine_,app.audioSettings_);
            app.auditionDevice_->attachObserver(&patternEndpoint,MiniaudioBackend::ObserverScope::PcmOnly);
            for(int pass=0;pass<2;++pass){
                const auto pressed=Clock::now();
                app.playCurrentPattern();
                double longest=ms(pressed);
                unsigned ticks=0;
                while(app.pendingPatternStart_ && ms(pressed)<60000){
                    longest=std::max(longest,frame());
                    ++ticks;
                    std::this_thread::sleep_for(4ms);
                }
                check(app.rollPreview_ && app.auditioning_,"Could not play the full PAT: "+app.status_);
                std::cout<<mode<<" PAT="<<pass<<" total_ms="<<ms(pressed)<<" ticks="<<ticks
                         <<" worst_frame_ms="<<longest<<std::endl;
                signal(&patternEndpoint);
                app.stop();
            }
            app.patternTransport_=false;
            score.loopRange=true;
            score.loopStart=Beat{};
            score.loopEnd=Beat(8);
            app.exportScopeIndex_=int(AppShell::ExportScope::Range);
            app.exportEncodingIndex_=int(WavEncoding::Float32);
            auto &look=app.scorePreviewSettings_;
            look.width=640;look.height=360;look.fps=30;look.intro=0;look.outroFade=false;
            look.keyboard=true;look.style=2;look.range={0.,4.};
            app.scorePreviewScene_=makeScorePreview(score,{},look);
            for(bool video:{false,true}){
                const auto path=user/(video?"mix.mp4":"mix.wav");
                const auto clicked=Clock::now();
                if(video)app.startScorePreviewExport(path);
                else app.startExport(path);
                check(app.exportCapture_ && app.exportFuture_.valid(),"Could not start UI render: "+app.status_);
                double longest=ms(clicked);
                unsigned captured=0;
                while(app.exportFuture_.valid() && ms(clicked)<90000){
                    if(app.exportCapture_)++captured;
                    longest=std::max(longest,frame());
                    std::this_thread::sleep_for(4ms);
                }
                check(app.completedExport_==path && std::filesystem::file_size(path)>1000,
                      "Incomplete UI export: "+app.status_);
                std::cout<<mode<<" ui_export="<<(video?"mp4":"wav")<<" total_ms="<<ms(clicked)
                         <<" snapshot_frames="<<captured<<" worst_frame_ms="<<longest<<std::endl;
            }
        }
        if(!isolated)continue;
        const auto worker=app.offlinePluginWorkerExecutable();
        if(!worker.empty()){
            const auto path=user/"cancelled.wav";
            MainThreadTasks tasks;
            ExportOptions options;
            options.mainThreadTasks=&tasks;
            options.workerExecutable=worker;
            std::atomic<bool> cancel=false;
            auto job=std::async(std::launch::async,[&]{
                try{exportProject(score,base,path,&cancel,options);}
                catch(const std::exception &){return cancel.load();}
                return false;
            });
            std::this_thread::sleep_for(80ms);
            cancel=true;
            while(job.wait_for(5ms)!=std::future_status::ready)tasks.pump();
            check(job.get() && !std::filesystem::exists(path) && !std::filesystem::exists(user/"cancelled.wav.tmp"),
                  "Cancellation during plugin startup failed");
        }
        for(bool video:{false,true}){
            const auto path=user/(video?"mix.mp4":"mix.wav");
            std::atomic<bool> cancel=false;
            std::atomic<float> progress=0;
            MainThreadTasks tasks;
            ExportOptions options;
            options.mainThreadTasks=&tasks;
            options.workerExecutable=worker;
            options.tailSeconds=0;
            options.toBeat=8;
            const auto start=Clock::now();
            auto render=std::async(std::launch::async,[&]{
                if(!video)exportProject(score,base,path,&cancel,options);
                else{
                    ScorePreviewSettings look;
                    look.width=640;look.height=360;look.fps=30;look.intro=0;look.outroFade=false;
                    look.keyboard=true;look.style=2;look.range={0.,4.};
                    ScorePreviewExportPlayback playback;
                    auto scene=makeScorePreview(score,{},look);
                    exportScorePreview(*scene,look,base,path,cancel,progress,playback,options);
                }
            });
            std::size_t calls=0;
            double longest=0;
            while(render.wait_for(8ms)!=std::future_status::ready){
                const auto tick=Clock::now();
                calls+=tasks.pump();
                longest=std::max(longest,ms(tick));
                if(ms(start)>90000)cancel=true;
            }
            render.get();
            check(worker.empty() || calls<=1,"Isolated export queued work beyond its final cancellation check");
            check(std::filesystem::file_size(path)>1024,"Empty mixer export");
            std::cout<<pathToUtf8(path)<<" export_ms="<<ms(start)<<" ui_calls="<<calls<<" longest_ms="<<longest<<std::endl;
        }
        // A bad module can finish while another process is still in startup.
        // Holding the second future until after poll returns catches an
        // accidental blocking future destructor without relying on SDK speed.
        app.beginProjectAudioLoad();
        auto &load=*app.projectAudioLoad_;
        load.presented=true;
        std::promise<AppShell::PreparedProjectPlugin> rejected;
        load.isolated.push_back(rejected.get_future());
        rejected.set_exception(std::make_exception_ptr(std::runtime_error("test startup failure")));
        std::promise<void> resume;
        auto timedOut=std::make_shared<std::atomic<bool>>(false);
        load.isolated.push_back(std::async(std::launch::async,[gate=resume.get_future(),timedOut]{
            timedOut->store(gate.wait_for(2s)!=std::future_status::ready);
            return AppShell::PreparedProjectPlugin{};
        }));
        const auto failedStart=Clock::now();
        app.pollProjectAudioLoad();
        resume.set_value();
        std::cout<<"failed_start_ui_ms="<<ms(failedStart)<<std::endl;
        const bool failed=!app.projectAudioLoad_ && app.status_.find("test startup failure")!=std::string::npos;
        while((!app.cancelledPluginLoads_.empty() || !app.cancelledProjectScores_.empty()) && ms(failedStart)<3000){
            frame();std::this_thread::sleep_for(2ms);
        }
        check(failed && !timedOut->load() && app.cancelledPluginLoads_.empty() && app.cancelledProjectScores_.empty(),
              "Failed load waited on another worker or left it pending");
    }
    return 0;
}
} // namespace cw
