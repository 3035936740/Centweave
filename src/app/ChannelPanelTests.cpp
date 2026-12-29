// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "ui/AppShell.h"
#include "gui/Png.h"
#include "gui/ParallelRenderer.h"
#include "gui/Font.h"
#include "core/Paths.h"
#include "project/ProjectIO.h"
#include "core/DrumKit.h"
#include "plugins/PluginHost.h"
#include <chrono>
#include <iostream>
#include <thread>

namespace cw {
struct ChannelPanelTests {
    using Clock=std::chrono::steady_clock;
    // Opt-in only. Inspect the completed bus and zero the endpoint buffer,
    // without changing the application's mix or the system volume.
    struct SilentEndpoint final:AudioCallbackObserver {
        Clock::time_point start{};
        double rate=48000,maximum=0;
        unsigned callbacks=0,late=0,invalid=0;
        float peak=0;
        std::atomic<unsigned> audible{0};
        void enter() noexcept override{start=Clock::now();}
        void leave(float *pcm,std::uint32_t frames) noexcept override{
            const auto us=std::chrono::duration<double,std::micro>(Clock::now()-start).count();
            ++callbacks;
            if(us*rate>frames*1.e6)++late;
            maximum=std::max(maximum,us);
            float level=0;
            for(unsigned i=0;i<2*frames;++i){
                if(!std::isfinite(pcm[i]))++invalid;
                level=std::max(level,std::abs(pcm[i]));
                pcm[i]=0;
            }
            peak=std::max(peak,level);
            if(level>1.e-6f)audible.fetch_add(1,std::memory_order_release);
        }
    };
    static void check(bool ok,const std::string &error){if(!ok)throw std::runtime_error(error);}
    static int run(const std::filesystem::path &base,const std::filesystem::path &output,Language language,std::string_view test) {
        using namespace std::chrono_literals;
        const auto user=output/("panels-"+newId());
        std::filesystem::create_directories(user);
        SilentEndpoint observer;
        auto owner=std::make_unique<AppShell>(base,user,false);
        auto &app=*owner;
        app.configureUi(language,false,false);
        if(language.external())app.setUiLanguage("ja",false);
        app.headlessAudio_=true;
        app.isolatePlugins_=app.isolatePluginsDraft_=!test.ends_with("-direct");
        app.autoPluginPitch_=false;
        gui::Font font;
        font.load(base/"resources/fonts"/(language.external()?"CentweaveSansJP-Regular.ttf":"CentweaveSansSC-Regular.ttf"));
        gui::Gui ui(font);
        gui::Surface surface;
        gui::ParallelRenderer renderer;
        double elapsed=0;
        const auto frame=[&](gui::Input input={}){
            const auto begin=Clock::now();
            ui.beginFrame(input,1440,900,elapsed+=1./60.);
            app.draw(ui);
            ui.endFrame();
            return std::chrono::duration<double,std::milli>(Clock::now()-begin).count();
        };
        const auto idle=[&]{frame();frame();frame();};
        const auto shot=[&](std::string name){
            surface.resize(1440,900);
            renderer.render(surface,ui.drawOrder(),1,ui.theme().desktop);
            gui::writePng(surface,output/(name+".png"));
        };
        const auto find=[&](std::string_view name){
            gui::Rect r{};
            for(auto *list:ui.drawOrder())for(const auto &cmd:list->commands())
                if(cmd.type==gui::DrawCmd::Text && std::string_view(list->textData()).substr(cmd.offset,cmd.count)==name)
                    r=cmd.rect;
            return r;
        };
        const auto point=[&](const char *label){
            const auto text=app.L(label);
            const auto rect=find(text);
            if(rect.empty()){shot("failure");throw std::runtime_error(std::string("Missing control ")+text);}
            return gui::Vec2{rect.cx(),rect.cy()};
        };
        const auto click=[&](gui::Vec2 p){
            gui::Input input;
            input.mouse=p;frame(input);frame(input);
            input.buttons[0]=true;input.presses[0]=1;input.clickCount[0]=1;frame(input);
            input.buttons[0]=false;input.presses[0]=0;input.releases[0]=1;frame(input);idle();
        };
        const auto typeInterval=[&](gui::Vec2 field,std::string value){
            click(field);
            gui::Input select;
            select.mods=gui::ModCtrl;
            select.keys={{gui::Key::A,gui::ModCtrl,false}};
            frame(select);
            gui::Input type;
            type.text=std::move(value);
            frame(type);
            gui::Input enter;
            enter.keys={{gui::Key::Enter,0,false}};
            frame(enter);idle();
        };
        auto &d=app.document_;
        auto &source=d.channels.front();
        const auto module=std::string("resources/preset-plugins/windows-x64/");
        if(test=="channel-panels"){
            idle();
            app.openChannelSettings(0);
            idle();
            const auto tone=d;
            point("Pitch accuracy test");
            shot("soundfont");
            click(point("Sound parameters"));
            check(app.channelSettingsState().soundFontPage==1,"Tone tab unreachable");
            point("Pitch accuracy test");point("Attack");
            shot("soundfont-tone");
            click(point("Sound and preset"));
            check(d==tone,"Switching SoundFont tabs edited the patch");
            click(point("Sound parameters"));
            const auto depth=point("LFO Depth");
            click(depth);
            click(point("Frequency ratio"));
            typeInterval({depth.x,depth.y+19},"81/80");
            auto expected=tone.channels.front().sf2Tone;
            expected.values[5]=1200.*std::log2(81./80.);
            check(std::abs(source.sf2Tone.values[5]-expected.values[5])<1e-8,
                  "SoundFont depth ratio was lost");
            shot("soundfont-ratio");
            click(depth);click(point("Monzo"));
            check(!find("-4, 4, -1").empty(),"SoundFont depth lost the exact interval");
            shot("soundfont-monzo");
            typeInterval({depth.x,depth.y+19},"0, 0, 0");
            check(source.sf2Tone==tone.channels.front().sf2Tone,"Changing depth affected another SoundFont value");
            app.closeChannelSettings(0);
            source.kind="sampler";source.name="120-crossed";source.asset="resources/samples/Drum-Loops/120-crossed.wav";
            app.openChannelSettings(0);
            idle();
            for(int n=0;n<80 && app.playlistWaveforms_.empty();++n){std::this_thread::sleep_for(4ms);frame();}
            point("Playback speed");
            shot("sampler");
            click(point("Sample and region"));point("Start seconds");shot("sampler-region");
            click(point("Processing and envelope"));point("Attack");shot("sampler-adsr");
            click(point("Channel mix"));point("Volume");shot("sampler-mix");
            app.closeChannelSettings(0);
            source.kind="clap";source.name="Chiptune Synth";source.asset=module+"ChiptuneSynth.clap";
            app.ensurePluginPreview({},false);
            app.openChannelSettings(0);
            idle();shot("plugin-programs");
            point("Open plugin");point("Pitch accuracy test");
            click(point("Pitch and MPE"));point("Per-note tuning");point("MPE zone");shot("plugin-tuning");
            click(point("Output routing"));point("Separate plugin outputs");shot("plugin-outputs");
            click(point("Parameters"));point("Plugin parameters");shot("plugin-parameters");
            check(app.channelSettingsState().pluginPage==3,"Parameter tab unreachable");
            return 0;
        }
        if(test=="drum-pads"){
            d.referenceHz=415.;
            idle();
            const auto initial=d.channels.size();
            app.addChannel("drumpad");
            idle();
            check(d.channels.size()==initial+1 && d.channels.back().kind=="drumpad","Missing drum pads channel");
            const auto id=d.channels.back().id;
            check(app.channelSettingsWindows_.at(id).open,"Kit editor did not open");
            auto &w=app.channelSettingsWindows_.at(id);
            for(int i=0;i<30;++i){frame();std::this_thread::sleep_for(5ms);}
            point("Load drum kit");point("Save drum kit");point("Export drum kit");
            check(!w.drumTargets[0].empty(),"Missing first pad");
            const auto hit=[&](int cell){return gui::Vec2{w.drumTargets[cell].cx(),w.drumTargets[cell].cy()};};
            shot("drum-pads");
            const auto first=readDrumKit(d.channels.back().pluginState);
            check(first==exampleDrumKit(),"Did not load the example kit");
            const auto pitch=point("Pitch (cents)");
            click(pitch);click(point("Monzo"));
            typeInterval({pitch.x,pitch.y+61},"-1, 1, 0");
            check(std::abs(readDrumKit(d.channels.back().pluginState).pads[w.drumPad].cents-
                           1200.*std::log2(1.5))<1e-8,"Drum pad lost the Monzo offset");
            shot("drum-pad-monzo");
            typeInterval({pitch.x,pitch.y+61},"0, 0, 0");
            check(readDrumKit(d.channels.back().pluginState)==first,"Monzo changed another pad or parameter");
            const auto press=hit(1);
            gui::Input input;
            input.mouse=press;frame(input);
            input.buttons[0]=true;input.presses[0]=1;input.clickCount[0]=1;frame(input);
            check(w.drumPad==1 && app.keyboardId_ && std::abs(app.keyboardHz_-standardHz(38))<1e-8,
                  "Pad press did not audition the snare: "+app.status_);
            input.buttons[0]=false;input.presses[0]=0;input.releases[0]=1;frame(input);idle();
            check(!app.keyboardId_,"Drum audition stuck on");
            click(point("Piano roll"));
            check(app.rollWin_.open && app.lowMidi_<36 && app.highMidi_>46,
                  "Opening a kit did not bring its assigned keys into view");
            shot("drum-roll-factory");
            app.rollWin_.open=false;
            idle();
            click(point("Pad envelope"));
            check(w.drumPage==1,"Drum envelope tab did not open");
            point("Attack");shot("drum-envelope");
            click(point("Channel mix"));point("Volume");click(point("Pads and samples"));
            click(point("B"));check(w.drumBank==1,"Second bank inaccessible");
            gui::Input files;
            const auto sourcePath=[&](int i){return pathToUtf8(base/pathFromUtf8(first.pads[i].layers[0].asset));};
            const auto receive=hit(4);
            files.mouse=receive;frame(files);
            files.drops={{sourcePath(0),receive,1,{}},{sourcePath(1),receive,1,{}}};
            frame(files);idle();
            auto loaded=readDrumKit(d.channels.back().pluginState);
            check(loaded.pads[20].layers[0]==first.pads[0].layers[0] &&
                  loaded.pads[21].layers[0]==first.pads[1].layers[0],"Bank B multi-file drop failed: "+app.status_);
            const auto before=d;
            files.drops[1].path=pathToUtf8(base/"missing.wav");
            files.drops[0].path=sourcePath(2);
            frame(files);idle();
            check(d==before,"Failed drop left partial changes");
            loaded.map(20,60);
            loaded.pads[20].name="Test hit";
            d.channels.back().pluginState=writeDrumKit(loaded);
            idle();
            click(point("Piano roll"));
            check(app.rollWin_.open && app.channelIndex_==initial,"Piano roll did not open on drum channel");
            app.closeChannelSettings(initial);
            idle();shot("drum-roll");
            const auto row=point("Test hit");
            const auto grid=app.rollGridRect_;
            check(row.y>=grid.y && row.y<grid.bottom(),"Mapped drum row outside the grid");
            click({grid.x+app.beatWidth_*.5f,row.y});
            const auto &hits=d.patterns[app.patternIndex_].notes;
            check(std::ranges::any_of(hits,[&](const Note &note){
                return note.channelId==id && std::abs(note.pitch.hz(d.referenceHz)-standardHz(60))<1e-6;
            }),"Roll drew the wrong pad under a nonstandard A4");
            shot("drum-roll-hit");
            saveProject(d,output/"drums.cwv",base);
            check(loadProject(output/"drums.cwv").channels.back().pluginState==d.channels.back().pluginState,
                  "Kit lost after reopening project");
            std::cout<<"drum pads: click, gate, bank B, drop, roll labels and reopen passed"<<std::endl;
            return 0;
        }
        const bool native=test.starts_with("insert-replay-editor");
        const bool chain=test.starts_with("insert-replay-chain");
        const bool exercise=test.find("-drag")!=std::string_view::npos;
        const bool deviceTest=exercise && test.find("-device")!=std::string_view::npos;
        if(deviceTest){
            app.device_=std::make_unique<MiniaudioBackend>(app.engine_,AudioDeviceSettings{"",48000,256});
            app.device_->attachObserver(&observer);
            observer.rate=app.device_->sampleRate();
            std::cout<<"device="<<app.device_->name()<<" rate="<<observer.rate
                     <<" period="<<app.device_->period()<<" bridge="<<app.device_->pluginBridgeFrames()<<std::endl;
        }
        source.kind="sampler";
        source.asset="resources/samples/Drum-Loops/120-crossed.wav";
        source.name="120-crossed #2";
        source.mixer=1;
        d.patterns.front().notes={{newId(),Beat{},Beat(6),{PitchBinding::AbsoluteHz,440,{}},.75,source.id}};
        d.clips.front().length=Beat(8);
        auto &slots=d.mixer[1].effects;
        for(int i=0;i<(chain?4:1);++i)
            slots.push_back({newId(),module+(i>=2?"Oiko Weft.vst3":"Oiko Wow.clap"),{},0,true});
        app.mixerSelection_=1;
        app.mixerWin_.open=true;app.mixerWin_.rect={225,76,1180,750};
        app.mixerDetails_=true;
        idle(); // Creates the root ID stack and docked mixer before raising the panel.
        ui.bringToFront("mixer");
        std::cout<<"prepare Oiko insert(s)"<<std::endl;
        app.ensurePluginPreview({},false);
        std::cout<<"insert(s) prepared"<<std::endl;
        idle();shot("insert-strip");
        auto *fx=app.engine_.effect(1,0);
        check(fx,"Missing prepared insert");
        const auto values=fx->parameters();
        for(const auto &p:values)std::cout<<"param "<<p.id<<" "<<p.name<<" "<<p.value<<std::endl;
        auto selected=std::ranges::find_if(values,[](const auto &p){return p.name=="Amount" || p.name=="AMOUNT";});
        if(selected==values.end())selected=std::ranges::find_if(values,[](const auto &p){return !p.readOnly && !p.hidden;});
        check(selected!=values.end(),"No editable parameters");
        app.effectsExpanded_.insert(slots[0].id);
        idle();
        if(native){app.pendingPluginEditorId_=slots[0].id;idle();}
        std::uint64_t frameIndex=0;
        double peak=0;
        const auto block=[&]{
            if(deviceTest){
                std::this_thread::sleep_for(5ms);
                check(app.playing_ && app.device_ && app.device_->running(),"Audio stopped during insert edit: "+app.status_);
                return 0.;
            }
            std::array<float,512> audio{};
            const auto begin=Clock::now();
            app.engine_.processInputAt(nullptr,0,audio.data(),256,1'000'000'000ull+frameIndex*1'000'000'000ull/48000);
            for(const float sample:audio){
                if(!std::isfinite(sample))throw std::runtime_error("Nonfinite effect chain output");
                peak=std::max(peak,std::abs(double(sample)));
            }
            frameIndex+=256;
            if(app.engine_.takePluginProcessingError())throw std::runtime_error(app.engine_.processingErrorReason());
            const auto ms=std::chrono::duration<double,std::milli>(Clock::now()-begin).count();
            std::this_thread::sleep_until(begin+5333us);
            return ms;
        };
        auto space=[&]{
            gui::Input in;in.keys.push_back({gui::Key::Space,gui::ModNone,false});
            const auto before=app.playing_;
            const auto begin=Clock::now();
            frame(in);
            while(before==app.playing_ && Clock::now()-begin<3s){std::this_thread::sleep_for(1ms);frame();}
            check(before!=app.playing_,"Space ignored "+app.status_);
            return std::chrono::duration<double,std::milli>(Clock::now()-begin).count();
        };
        const auto readValue=[&](const auto &parameters,const PluginParameter &parameter){
            const auto it=std::ranges::find(parameters,parameter.id,&PluginParameter::id);
            check(it!=parameters.end(),"Insert control disappeared");
            return it->value;
        };
        const auto saveReadback=[&](double value){
            app.stop();
            const auto file=user/"insert-replay.cwv";
            app.saveTo(file);
            const auto score=loadProject(file);
            const auto &slot=score.mixer[1].effects.front();
            auto restored=makePlugin(base/pathFromUtf8(slot.asset),48000,slot.index,slot.state);
            const double observed=readValue(restored->parameters(),*selected);
            std::cout<<"reopened expected="<<value<<" actual="<<observed<<std::endl;
            check(std::abs(observed-value)<2e-5,"Saved insert lost the last edit");
        };
        if(exercise){
            app.stop();
            app.effectsScroll_=183;
            idle();
            shot("insert-controls");
            check(!app.enginePreviewing_,"Drawing controls restarted the stopped audio stream");
            const auto drag=[&](int steps,bool running,bool up=true){
                const auto label=find(selected->name);
                check(!label.empty(),"Mixer parameter not visible");
                gui::Input in;
                in.mouse={label.x+125,label.cy()};
                frame(in);frame(in);
                in.buttons[0]=true;in.presses[0]=1;in.clickCount[0]=1;
                frame(in);
                in.presses[0]=0;
                double slowest=0;
                for(int i=0;i<steps;++i){
                    in.mouse.x=label.x+125+(up?i:steps-i-1)*(148.f/(steps-1));
                    slowest=std::max(slowest,frame(in));
                    if(running && i<steps-1)block();
                }
                in.buttons[0]=false;in.releases[0]=1;
                frame(in);
                auto *current=app.engine_.effect(1,0);
                check(current,"Lost mixer during drag");
                const double desired=readValue(current->displayParameters(running,{}),*selected);
                std::cout<<"drag steps="<<steps<<" running="<<running<<" max_ui="<<slowest
                         <<" value="<<desired<<" status="<<app.status_<<std::endl;
                check(up?desired>.78:desired<.2,"The insert stopped following its slider");
                return desired;
            };
            const auto value=drag(198,false);
            std::cout<<"immediate play="<<space()<<std::endl;
            const int blocks=40+int(app.engine_.latencyFrames()/256);
            for(int i=0;i<blocks;++i){block();frame();}
            const auto replayed=readValue(app.engine_.effect(1,0)->displayParameters(true,{}),*selected);
            std::cout<<"replayed="<<replayed<<" retained_instance="<<(app.engine_.effect(1,0)==fx)<<std::endl;
            check(std::abs(value-replayed)<2e-5,"The value changed on replay");
            app.pause();idle();
            check(app.paused_ && !app.enginePreviewing_,"Expanded insert cancelled Pause");
            const auto cursor=app.engine_.position();
            drag(164,false,false);
            check(app.paused_ && app.engine_.position()==cursor,"Editing an insert cancelled Pause");
            std::optional<PluginParameter> weft;
            if(chain) {
                auto *effect=app.engine_.effect(1,2);
                check(effect,"Missing VST3 insert");
                const auto params=effect->parameters();
                auto control=std::ranges::find_if(params,[](const auto &p){
                    return !p.hidden && !p.readOnly && p.name.find("Bypass")==std::string::npos;
                });
                check(control!=params.end(),"No Weft controls");
                weft=*control;
                // Same controller -> processor path as a VST3 editor's
                // performEdit, without opening a native window on the desktop.
                for(int i=0;i<256;++i) {
                    const auto result=effect->applyProjectParameter(control->id,(i+1)/320.);
                    check(bool(result),"VST3 dropped "+control->name+" at edit "+std::to_string(i+1));
                    weft->value=*result;
                }
                app.pendingPatternSync_.insert(effect);
                app.pluginStateUnsaved_=true;
                app.engine_.rememberEffectManualParameter(1,2,control->id,weft->value);
            }
            space();
            for(int i=0;i<10;++i){block();frame();}
            const auto last=drag(98,true);
            const auto stopMs=space();
            const auto count=observer.audible.load();
            const auto startMs=space();
            for(int i=0;i<blocks;++i){block();frame();}
            space();
            std::cout<<"immediate stop_ms="<<stopMs<<" restart_ms="<<startMs<<std::endl;
            if(deviceTest){
                check(app.device_ && app.device_->stop(),"Device stop failed");
                std::cout<<"callbacks="<<observer.callbacks<<" late="<<observer.late<<" worst_us="<<observer.maximum
                         <<" invalid="<<observer.invalid<<" peak="<<observer.peak<<" active_after_restart="
                         <<observer.audible.load()-count<<std::endl;
                check(observer.audible.load()>count && !observer.invalid,"No valid audio after replay");
            }else check(peak>1e-5,"Silent mixer after dragging");
            saveReadback(last);
            if(weft){
                const auto saved=loadProject(user/"insert-replay.cwv");
                const auto &slot=saved.mixer[1].effects[2];
                auto restored=makePlugin(base/pathFromUtf8(slot.asset),48000,slot.index,slot.state);
                const auto measured=readValue(restored->parameters(),*weft);
                std::cout<<"Weft "<<weft->name<<" expected="<<weft->value<<" actual="<<measured<<std::endl;
                check(std::abs(measured-weft->value)<2e-5,"Weft lost last controller edit");
            }
            return 0;
        }
        double value=0;
        for(int n=0;n<10;++n){
            value=.12+.07*n;
            const auto begin=Clock::now();
            fx=app.engine_.effect(1,0);
            check(fx,"Insert was lost");
            for(int i=0;i<32;++i){
                check(app.engine_.editLiveEffectParameter(1,0,*selected,value*(i+1)/32),"Live parameter rejected");
                app.pendingPatternSync_.insert(fx);
                app.pluginStateUnsaved_=true;
                if(i<31 && app.enginePreviewing_){
                    block();
                    if(i%3==0)frame();
                }
            }
            const auto gestureMs=std::chrono::duration<double,std::milli>(Clock::now()-begin).count();
            const auto startMs=space();
            double worstAudio=0,worstUi=0;
            peak=0;
            const int blocks=40+int(app.engine_.latencyFrames()/256);
            for(int i=0;i<blocks;++i){
                worstAudio=std::max(worstAudio,block());
                if(i%3==0)worstUi=std::max(worstUi,frame());
            }
            if(peak<=1e-5)std::cout<<"latency="<<app.engine_.latencyFrames()<<" blocks="<<blocks
                <<" pos="<<app.engine_.position()<<" voices="<<app.engine_.instrument(0)->logicalVoices()
                <<" bus="<<app.engine_.busPeak(1)<<" status="<<app.status_<<std::endl;
            check(peak>1e-5,"Silent playback after mixer edit");
            const auto stopMs=space();
            auto *current=app.engine_.effect(1,0);
            check(current,"Missing insert after replay");
            const auto observed=readValue(current->displayParameters(true,{}),*selected);
            std::cout<<"n="<<n<<" gesture="<<gestureMs<<" play="<<startMs<<" stop="<<stopMs
                     <<" max_ui="<<worstUi<<" max_audio="<<worstAudio<<" retained="<<(fx==current)
                     <<" value="<<value<<" live="<<observed<<" peak="<<peak<<std::endl;
            check(current==fx && std::abs(observed-value)<2e-5,"Incorrect insert after replay");
            if(n==0)shot("insert-controls");
            idle();
            check(!app.enginePreviewing_,"Insert parameters restarted preview");
        }
        saveReadback(value);
        return 0;
    }
};
int runChannelPanelTest(const std::filesystem::path &base,const std::filesystem::path &output,Language lang,std::string_view test){
    return ChannelPanelTests::run(base,output,lang,test);
}
} // namespace cw
