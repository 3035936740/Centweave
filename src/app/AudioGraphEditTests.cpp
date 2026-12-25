// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "ui/AppShell.h"
#include "core/Paths.h"
#include "gui/Font.h"
#include "gui/ParallelRenderer.h"
#include "gui/Png.h"
#include <chrono>
#include <iostream>
#include <thread>

namespace cw {
// Explicit device test. Observe the actual mixer output and silence just the
// endpoint buffer so a regression run cannot unexpectedly sound a user patch.
namespace {
struct EditEndpoint:AudioCallbackObserver {
    std::atomic<unsigned> audible{0},nonfinite{0};
    void enter() noexcept override{}
    void leave(float *pcm,std::uint32_t frames) noexcept override{
        bool signal=false;
        for(std::size_t i=0;i<2*frames;++i){
            if(!std::isfinite(pcm[i]))++nonfinite;
            signal|=std::abs(pcm[i])>1.e-6f;
            pcm[i]=0;
        }
        if(signal)++audible;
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
        app.device_=std::make_unique<MiniaudioBackend>(app.engine_,AudioDeviceSettings{"",48000,256});
        app.device_->attachObserver(&song);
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
            check(finished || std::string_view(label)=="rejected-import","Missing completion frame");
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
        app.auditionDevice_=std::make_unique<MiniaudioBackend>(app.auditionEngine_,AudioDeviceSettings{"",48000,256});
        app.auditionDevice_->attachObserver(&pat);
        app.playCurrentPattern();
        audible(pat);
        check(app.rollPreview_ && app.auditioning_,"PAT did not start");
        app.removeMixerEffect(1,0);
        settle("pattern-remove-weft");
        app.toggleToolbarPlayback();
        check(app.rollPreview_ && !app.auditioning_,"Could not pause PAT");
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
        std::cout<<"PASS "<<mode<<" song="<<song.audible.load()<<" PAT="<<pat.audible.load()<<std::endl;
    }
    return 0;
}
} // namespace cw
