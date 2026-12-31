// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
// One continuous session. Open chapters from the public menu, follow the actual
// displayed targets, and check the editor's results before accepting Next.
// Ordinary walkthroughs use an in-process callback. The explicitly requested
// playback-editing-device case runs only on a real playback endpoint.
#include "ui/AppShell.h"
#include "ui/ExampleProjects.h"
#include "ui/PlayheadClock.h"
#include "ui/NominalControls.h"
#include "ui/RttEditor.h"
#include "core/Paths.h"
#include "core/RasterSettings.h"
#include "project/Export.h"
#include "project/MidiImport.h"
#include "project/MidiTuningBundle.h"
#include "project/ProjectIO.h"
#include "app/WindowFileDrops.h"
#include "gui/Font.h"
#include "gui/Png.h"
#include "gui/ParallelRenderer.h"
#include <SDL3/SDL_stdinc.h>
#include <SDL3/SDL_timer.h>
#include <algorithm>
#include <chrono>
#include <cmath>
#include <fstream>
#include <stdexcept>
#include <thread>

namespace cw {
namespace fs=std::filesystem;
using namespace std::chrono_literals;
struct GuideWalkthrough {
    using Vec=gui::Vec2;
    using Rect=gui::Rect;
    using Key=gui::Key;
    using RollCue=AppShell::RollCue;
    fs::path base,out,session;
#include "../../tests/PlaybackDeviceUiCase.h"
    AppShell app;
    gui::Font font;
    gui::Gui ui;
    gui::ParallelRenderer renderer;
    gui::Surface surface;
    float displayScale=1;
    std::ofstream log;
    double time=0;
    Vec mouse{};
    int chapter=-1,index=-1,completed=0,missingPointers=0;
    std::string id;
    float peak=0;
    static constexpr int width=1440,height=900;
    struct PracticePart { unsigned program, count, pad; };
    static constexpr PracticePart practiceParts[]={{0,1616,0},{0,1885,0},{0,898,0},{0,124,0},
                                                  {16,274,36},{16,112,38},{17,15,40},{24,252,42},{24,506,44}};

    GuideWalkthrough(const fs::path &root,const fs::path &output,Language language,bool hardware=false):
        base(root),out(output),session(out/("run-"+newId())),app(base,session,hardware,hardware),ui(font),log(out/"actions.tsv"){
        fs::create_directories(session);
        if(!hardware)app.headlessOutput_=std::make_unique<OutputAudioTap>();
        app.configureUi(language,false,false);
        app.setUiLanguage(language.external()?"ja":language==Language::Chinese?"zh":"en",false);
        font.load(base/"resources/fonts"/(language.external()?"CentweaveSansJP-Regular.ttf":"CentweaveSansSC-Regular.ttf"));
        surface.resize(width,height);
        log<<"step\tinput\tx\ty\ttarget\tprompt\n";
    }
    auto &guide(){return app.guide_;}
    void resizeView(int w,int h) {
        surface.resize(int(std::lround(w*displayScale)),int(std::lround(h*displayScale)));
    }
    void picture(const std::string &name) {
        renderer.render(surface,ui.drawOrder(),displayScale,ui.theme().desktop);
        gui::writePng(surface,out/(name+".png"));
    }
    void trace(std::string_view input,Vec p={}) {
        auto &g=guide();
        log<<id<<'\t'<<input<<'\t'<<p.x<<'\t'<<p.y<<'\t'<<g.wanted<<'\t'
           <<(g.markerPrompt?g.markerPrompt:g.prompt?g.prompt:"")<<std::endl;
    }
    void check(bool ok,std::string_view reason) {
        if(!ok) {
            picture("blocked");
            trace("BLOCKED",mouse);
            throw std::runtime_error(id+" / "+std::string(guide().wanted)+" / "+std::string(reason)+
                " / "+app.status_+" / "+app.fileError_);
        }
    }
    void audio(int blocks) {
        float pcm[512]{},input[512]{};
        for(int k=0;k<blocks;k++){
            if(app.headlessInput_)app.headlessInput_->process(input,pcm,256);
            else if(app.playing_)app.engine_.process(pcm,256);
            if(app.playing_)for(float v:pcm)peak=std::max(peak,std::abs(v));
            // Mirror the device callback without touching scope state.
            const auto source=app.headlessOutput_->source();
            if(source.bus==0)app.headlessOutput_->write(source,pcm,256);
            if(app.auditioning_){
                app.auditionEngine_.process(pcm,256);
                if(app.rollPreview_)for(float v:pcm)peak=std::max(peak,std::abs(v));
            }
            if(app.assetPreview_)app.assetPreview_->engine.process(pcm,256);
            if(app.scorePreviewPlaying_ && app.scorePreviewAudio_)app.scorePreviewAudio_->engine.process(pcm,256);
        }
    }
    void frame(gui::Input in) {
        mouse=in.mouse;
        if(!app.headlessAudio_){deviceFrame(in);return;}
        audio(3);
        app.tick();
        ui.beginFrame(in,surface.width/displayScale,surface.height/displayScale,time+=1./60.);
        app.draw(ui);
        ui.endFrame();
    }
    void idle(int n=2) {gui::Input in;in.mouse=mouse;for(int k=0;k<n;k++)frame(in);}
    template<class F>void waitFor(F ready,std::string_view reason,int seconds=30) {
        auto end=std::chrono::steady_clock::now()+std::chrono::seconds(seconds);
        while(!ready() && std::chrono::steady_clock::now()<end) {
            idle(1);std::this_thread::sleep_for(5ms);
        }
        check(ready(),reason);
        idle();
    }
    Rect label(const char *key) {
        auto layers=ui.drawOrder();
        std::ranges::reverse(layers);
        for(const auto *layer:layers)for(const auto &cmd:layer->commands()) {
            if(cmd.type!=gui::DrawCmd::Text || std::string_view(layer->textData()).substr(cmd.offset,cmd.count)!=app.L(key))continue;
            const auto box=cmd.rect.intersect(cmd.clip).intersect(ui.screen());
            if(!box.empty())return box;
        }
        return {};
    }
    static Vec center(Rect r){return {r.cx(),r.cy()};}
    // A working hit region alone is not enough. Look at the actual drawn
    // triangles, including the compact pointers inside menus and modal forms.
    bool pointerAt(Rect r) {
        const auto near=[](float x,float y){return std::abs(x-y)<=1.f;};
        // A later window or menu item can cover an otherwise correct pointer.
        // Check the composited pixels inside its tip, away from antialiased edges.
        bool rendered=false;
        auto visible=[&](const Vec *p,gui::Rgba ink) {
            if(!rendered) {
                renderer.render(surface,ui.drawOrder(),displayScale,ui.theme().desktop);
                rendered=true;
            }
            const int x=int((p[0].x+p[1].x+p[2].x)*displayScale/3);
            const int y=int((p[0].y+p[1].y+p[2].y)*displayScale/3);
            if(x<0 || y<0 || x>=surface.width || y>=surface.height)return false;
            const auto pixel=surface.pixels[std::size_t(y)*surface.width+x];
            return std::abs(gui::red(pixel)-gui::red(ink))<=8 &&
                   std::abs(gui::green(pixel)-gui::green(ink))<=8 &&
                   std::abs(gui::blue(pixel)-gui::blue(ink))<=8;
        };
        for(const auto *layer:ui.drawOrder())for(const auto &cmd:layer->commands()) {
            if(cmd.type!=gui::DrawCmd::Triangle || !cmd.rect.overlaps(r.grow(28)) ||
               !cmd.clip.contains(cmd.rect.cx(),cmd.rect.cy()))continue;
            const auto *p=layer->points().data()+cmd.offset;
            const auto tip=p[0];
            if(cmd.c0==gui::rgba(255,188,72) && cmd.clip.contains(tip)) {
                const bool horizontal=near(tip.y,r.cy()) && near(p[1].x,p[2].x) &&
                    ((tip.x<r.x && r.x-tip.x<=12) || (tip.x>r.right() && tip.x-r.right()<=12));
                const bool vertical=near(tip.x,r.cx()) && near(p[1].y,p[2].y) &&
                    ((tip.y<r.y && r.y-tip.y<=12) || (tip.y>r.bottom() && tip.y-r.bottom()<=12));
                if((horizontal || vertical) && visible(p,cmd.c0))return true;
            }
            if((guide().menuCue || guide().rollCue==RollCue::Quantizer) && near(p[2].y,r.cy()) &&
               std::abs(tip.x-r.x)<6 && near(std::abs(tip.y-p[1].y),12) && visible(p,cmd.c0))return true;
            if(guide().embedded || ui.popupOpen() || guide().popupCue) {
                if(near(tip.y,r.cy()) && near(std::abs(p[1].y-p[2].y),12) &&
                   (std::abs(tip.x-r.x)<8 || std::abs(tip.x-r.right())<8) && visible(p,cmd.c0))return true;
                if(near(p[2].y,r.cy()) && near(std::abs(tip.y-p[1].y),10) && std::abs(tip.x-r.right())<8 &&
                   visible(p,cmd.c0))return true;
                if(cmd.c0==gui::rgba(255,196,66) && near(tip.x,r.cx()) && r.contains(tip) && visible(p,cmd.c0))return true;
            }
        }
        return false;
    }
    Vec aim() {
        const auto r=guide().cue;
        check(!r.empty() && ui.screen().contains(r.cx(),r.cy()),"missing or clipped arrow");
        if(!pointerAt(r)){
            const auto error="pointer-"+std::to_string(++missingPointers);
            trace(error,center(r));
            picture(error);
        }
        return center(r);
    }
    bool at(const char *key){return !label(key).empty() && guide().cue.contains(center(label(key)));}
    bool done(){return !ui.popupOpen() && !guide().embedded && (at("Next step") || at("Finish lesson"));}
    void hover(Vec p) {trace("hover",p);gui::Input in;in.mouse=p;frame(in);frame(in);}
    void click(Vec p,int button=0,int count=1,int mods=0,int hold=0) {
        trace(button==1?"right":count==2?"double":mods==gui::ModShift?"shift-click":hold?"hold":"click",p);
        gui::Input in;in.mouse=p;in.mods=mods;frame(in);
        if(ui.popupOpen() && (guide().menuCue || guide().popupCue || guide().rollCue==RollCue::Quantizer) &&
           guide().cue.contains(p) && !pointerAt(guide().cue)) {
            const auto error="pointer-hover-"+std::to_string(++missingPointers);
            trace(error,p);
            picture(error);
        }
        in.clickCount[button]=count;in.buttons[button]=true;in.presses[button]=1;frame(in);
        in.presses[button]=0;
        for(int k=0;k<hold;k++)frame(in);
        in.buttons[button]=false;in.releases[button]=1;frame(in);idle();
    }
    void hit(){click(aim());}
    void right(){click(aim(),1);}
    void twice(){click(aim(),0,2);}
    void named(const char *text) {
        const auto r=label(text);
        check(!r.empty(),std::string("missing ")+text);
        click(center(r));
    }
    void key(Key k,unsigned mods=0) {
        const char *name=k==Key::Enter?"Enter":k==Key::Escape?"Esc":k==Key::Tab?"Tab":k==Key::Space?"Space":
            k==Key::A?"A":k==Key::N?"N":k==Key::P?"P":k==Key::C?"C":k==Key::Z?"Z":"?";
        trace(std::string("key ")+(mods==gui::ModCtrl?"Ctrl+":mods==gui::ModShift?"Shift+":"")+name,mouse);
        gui::Input in;in.mouse=mouse;in.mods=mods;in.keys.push_back({k,mods,false});frame(in);idle();
    }
    void text(std::string value,bool enter=true) {
        trace("type "+value,mouse);
        key(Key::A,gui::ModCtrl);
        gui::Input in;in.mouse=mouse;in.text=std::move(value);frame(in);idle();
        if(enter)key(Key::Enter);
    }
    void scroll(float y,unsigned mods=0){
        gui::Input in;in.mouse=aim();in.mods=mods;in.wheel.y=y;trace(mods==gui::ModCtrl?"ctrl-wheel":mods==gui::ModShift?"shift-wheel":"wheel",in.mouse);frame(in);idle(3);
    }
    void drag(Vec a,Vec b,bool follow=false,unsigned mods=0,int button=0) {
        trace(button==2?"middle-drag":mods==gui::ModShift?"shift-drag":"drag",a);
        gui::Input in;in.mouse=a;in.mods=mods;frame(in);
        in.presses[button]=1;in.buttons[button]=true;frame(in);in.presses[button]=0;frame(in);
        if(follow)b=aim();
        trace("drop",b);
        for(int k=1;k<=8;k++) {
            in.mouse={std::lerp(a.x,b.x,k/8.f),std::lerp(a.y,b.y,k/8.f)};frame(in);
        }
        in.buttons[button]=false;in.releases[button]=1;frame(in);idle(3);
    }
    void follow(unsigned mods=0){drag(aim(),{},true,mods);}
    void adjust(float x,float y){auto p=aim();drag(p,{p.x+x,p.y+y});}
    void cleanPrompt(){
        // These are copies in a throwaway session, never the user's editor.
        if(app.pendingProjectAction_!=AppShell::ProjectAction::None && !label("Discard changes").empty())named("Discard changes");
        waitFor([&]{return !app.projectAudioLoad_ && !app.addedAudioPending_;},"project audio still loading");
    }
    void sample(){
        if(at("Open example")){hit();cleanPrompt();}
    }
    void reveal(){
        if(!guide().launcher.empty() && guide().cue==guide().launcher)hit();
    }
    void begin(int section,const char *title) {
        chapter=section;index=-1;id="chapter-"+std::to_string(section+1);
        named("Beginner guide");named(title);
        check(guide().open && guide().section==section && guide().step==0,"chapter did not open from the menu");
    }
    void step(const char *name) {
        ++index;
        id=std::to_string(chapter+1)+"-"+std::to_string(index+1)+"-"+name;
        check(guide().open && guide().section==chapter && guide().step==index && guide().lesson==name,"wrong step");
        trace("start");
        idle();
        picture(id);
    }
    void next(bool finish=false) {
        check(at(finish?"Finish lesson":"Next step"),"operation not detected by guide");
        trace("accepted");
        hit();
        check(finish?!guide().open:(guide().step==index+1 && guide().section==chapter),"navigation failed");
        ++completed;
    }
    void playSome() {
        peak=0;
        waitFor([&]{return app.playing_ || (app.rollPreview_ && app.auditioning_);},"not playing",4);
        // A user can leave a pickup rest at the beginning of a pattern.
        for(int k=0;k<30 && peak<=.0001f;k++){audio(35);idle();}
        check(peak>.0001f,"no audio in playback");
    }
    void chooseFile(){
        check(app.fileRequest_ && guide().embedded,"practice picker not guided");
        for(int k=0;k<4 && app.fileRequest_;++k)hit();
        check(!app.fileRequest_,"practice picker did not close");
        cleanPrompt();
    }
    void writeFile(const char *extension) {
        check(app.fileRequest_ && guide().embedded,"save picker not guided");
        const auto file=session/(id+extension);
        hit();text(pathToUtf8(file),false);
        check(at("Save"),"save confirmation not indicated");
        hit();
        waitFor([&]{return !app.exportFuture_.valid() && !app.exportRenderActive_;},"writer did not complete",100);
        check(fs::exists(file) && fs::file_size(file)>64,"empty export or wrong path");
    }
    void exportAs(const char *extension) {
        for(int k=0;k<9 && !app.fileRequest_;k++){
            if(guide().wanted=="export-options" && guide().target.empty() && !guide().avoid.empty())
                scroll(guide().cue.cy()>guide().avoid.cy()?-5:5);
            else hit();
        }
        writeFile(extension);
    }
    void firstSession(){
        begin(0,"First session");
        step("mode");sample();if(app.patternTransport_)hit();
        check(!app.patternTransport_ && app.document_.channels.size()>=2,"SONG is not ready");next();
        step("play");hit();playSome();next();
        step("stop");hit();check(!app.playing_,"stop ignored");next();
        step("list-open-clip");reveal();if(guide().wanted=="list-pencil")hit();
        twice();check(app.rollWin_.open,"no piano roll");next();
        step("roll-keys");click(aim(),0,1,0,8);next(true);
    }
    void firstLoop(){
        begin(1,"Make your first loop");
        step("file");hit();cleanPrompt();check(app.document_.patterns.front().notes.empty(),"project not empty");next();
        step("rack-name");reveal();hit();next();
        step("roll-keys");reveal();click(aim(),0,1,0,8);next();
        step("roll-first");reveal();
        for(int k=0;k<10 && !done();k++)hit();
        check(app.document_.patterns.front().notes.size()==4,"expected four notes");next();
        step("roll-loop");follow(gui::ModShift);
        check(app.rollTimeRange_ && app.rollTimeRange_->start==0 && app.rollTimeRange_->end==4,"wrong first bar");
        key(Key::Space);playSome();key(Key::Space);next();
        step("roll-unloop");click(aim(),0,1,gui::ModShift);check(!app.rollTimeRange_,"roll range remains");next();
        step("list-repeat");reveal();
        if(app.document_.clips.front().length!=Beat(4))follow();
        if(!done())hit();
        check(app.document_.clips.size()==2 && app.document_.clips.back().start==Beat(4),"second clip placement");next();
        step("save-copy");hit();writeFile(".cwv");next();
        step("export-loop");exportAs(".wav");next(true);
    }
    void transport(){
        begin(2,"Transport and navigation");
        step("mode");hit();key(Key::Space);playSome();key(Key::Space);next();
        step("list-midway");sample();if(app.patternTransport_)hit();reveal();
        if(guide().prompt)scroll(-6,gui::ModCtrl);
        hit();key(Key::Space);playSome();key(Key::Space);next();
        step("list-loop");sample();if(app.patternTransport_)hit();reveal();
        check(app.document_.loopRange && guide().wanted=="list-bgm-clear" && !done(),"saved range bypassed loop practice");
        click(aim(),0,1,gui::ModShift);
        check(!app.document_.loopRange && guide().wanted=="list-bgm","saved range not cleared");
        reveal();
        if(guide().prompt)scroll(-6,gui::ModCtrl);
        picture("bgm-start");
        auto start=aim();
        drag(start,{start.x+60,start.y},false,gui::ModShift);
        check(!done() && guide().wanted=="list-bgm-clear","wrong range accepted");
        click(aim(),0,1,gui::ModShift);
        follow(gui::ModShift);
        check(app.document_.loopRange && app.document_.loopStart==Beat(34) && app.document_.loopEnd==Beat(258) && app.loop_,"wrong BGM range");
        picture("bgm-selected");
        app.setPlaybackCursor(257.);
        key(Key::Space);playSome();audio(110);idle(3);
        check(app.playbackBeat()>=34 && app.playbackBeat()<45,"BGM did not loop back to bar 10");
        key(Key::Space);next();
        step("list-unloop");click(aim(),0,1,gui::ModShift);
        if(!done())hit();
        check(!app.document_.loopRange && !app.loop_,"loop remains");next();
        step("tempo");twice();text("100");check(app.document_.bpm==100,"BPM did not change");next();
        step("click");hit();check(app.metronome_,"metronome not on");hit();check(!app.metronome_,"metronome not off");next(true);
    }
    void rack(){
        begin(3,"Channel rack and instruments");
        step("rack-name");reveal();hit();next();
        step("rack-preview");reveal();hit();check(app.rollWin_.open,"channel preview did not open the roll");next();
        step("rack-sound");sample();reveal();
        // In False Testament the guided General SoundFont is on a drum
        // channel, after the Release Cut piano channels.
        const auto lane=guide().laneId;
        const auto sound=[&]{
            const auto voice=std::ranges::find(app.document_.channels,lane,&Channel::id);
            check(voice!=app.document_.channels.end(),"missing guided channel");
            return std::pair{voice->bank,voice->preset};
        };
        const auto preset=sound();
        twice();hit();click(aim(),0,1,0,8);hit();
        check(sound()!=preset,"no preset change");next();
        step("rack-light");reveal();key(Key::Space);playSome();right();right();key(Key::Space);next();
        step("rack-dark");right();hit();hit();right();next();
        auto rows=app.document_.channels.size();
        step("rack-add");hit();hit();cleanPrompt();
        check(app.document_.channels.size()==++rows,"synth not added");next();
        step("rack-file");reveal();hit();hit();chooseFile();
        check(app.document_.channels.size()==++rows,"sampler not added");next();
        step("add");hit();
        const bool presetMenu=at("Preset plugins");
        if(presetMenu){hover(aim());idle(3);}
        hit();
        waitFor([&]{return app.pluginImports_.empty() && !app.addedAudioPending_;},"instrument import");
        check(app.document_.channels.size()==++rows && (!presetMenu || app.document_.channels.back().kind=="clap"),"plug-in not added");next();
        step("rack-copy");reveal();if(guide().wanted=="rack-name")hit();right();hit();cleanPrompt();
        check(app.document_.channels.size()==++rows,"clone not created");next(true);
    }
    void patterns(){
        begin(4,"Patterns and piano roll");
        const auto clips=app.document_.clips;
        step("list-new-pattern");reveal();
        for(int k=0;k<3 && !app.rackPatternNameDraft_;k++)hit();
        check(app.rackPatternNameDraft_.has_value(),"no new pattern editor");
        text("Practice",false);hit();check(app.document_.patterns[app.patternIndex_].name=="Practice","pattern not named");next();
        step("roll-selectors");if(guide().wanted=="mode")hit();reveal();
        hover(aim());idle(5);check(app.patternTransport_ && app.rollWin_.open,"PAT mode");next();
        step("roll-grid-size");for(int k=0;k<3 && !done();k++)hit();
        check(app.document_.timeSnap && app.snapDivision_==16,"wrong grid");next();
        step("roll-place");for(int k=0;k<10 && !done();k++)hit();
        const auto &notes=app.document_.patterns[app.patternIndex_].notes;
        check(notes.size()==3 && clips==app.document_.clips,"pattern edits leaked into arrangement");
        key(Key::Space);playSome();key(Key::Space);next();
        step("roll-move");adjust(0,-20);adjust(36,0);next();
        step("roll-erase");right();check(app.document_.patterns[app.patternIndex_].notes.size()==2,"note not erased");key(Key::Z,gui::ModCtrl);
        check(app.document_.patterns[app.patternIndex_].notes.size()==3,"erase not undone");next();
        step("roll-grid");auto p=aim();drag(p,{p.x+16,p.y+18},false,0,2);next();
        step("roll-properties");twice();twice();text("2");
        check(app.selectedNote() && app.selectedNote()->duration==Beat{2},"duration not changed");hit();next();
        step("roll-lane");adjust(0,18);next();
        step("roll-group");if(guide().rollCue==RollCue::Select)hit();
        const auto r=guide().cue.shrink(1);
        drag({r.x,r.y},{r.right(),r.bottom()});check(app.noteSelection_.size()>=2,"no group");next();
        step("roll-quantize");hit();hit();picture("quantizer");check(app.quantizePopupOpen_,"quantizer not open");
        if(guide().target.empty())scroll(-4);
        check(!guide().target.empty(),"quantizer buttons out of reach");
        hit();next();
        step("roll-color");hit();picture("palette");const auto color=guide().suggestedColor;hit();
        check(std::ranges::count_if(app.document_.patterns[app.patternIndex_].notes,
            [&](const Note &n){return n.noteColor==color;})>=2,"group not recolored");
        key(Key::C,gui::ModShift);next(true);
    }
    void playlist(){
        begin(5,"Arrangement and playlist");
        step("list-picker");reveal();for(int k=0;k<3 && !done();++k)hit();next();
        step("list-place");const auto count=app.document_.clips.size();
        for(int k=0;k<5 && !done();k++)hit();
        check(app.document_.clips.size()==count+1,"clip not placed");next();
        step("list-move");adjust(0,app.playlistRowHeight_);next();
        step("list-cut");if(guide().wanted=="list-scissors")hit();
        const auto r=guide().cue;drag({r.cx(),r.y+1},{r.cx(),r.bottom()-1});
        check(app.document_.clips.size()==count+2,"clip not sliced");key(Key::Z,gui::ModCtrl);key(Key::P);next();
        step("list-light");right();check(app.document_.arrangementSoloRows.size()==1,"solo failed");
        right();check(app.document_.arrangementSoloRows.empty(),"solo not cleared");next();
        step("list-section");const auto markers=app.document_.markers.size();
        right();hit();hit();text("Intro",false);hit();
        check(app.document_.markers.size()==markers+1,"marker not added");next(true);
    }
    void advanced(){
        check(guide().step==index+1 && guide().section==chapter,"expected an inline transition");
        trace("accepted");
        ++completed;
    }
    std::string_view prompt() {
        return guide().markerPrompt?guide().markerPrompt:guide().prompt?guide().prompt:"";
    }
    void ruler(){
        reveal();
        for(int k=0;k<6 && !prompt().empty();k++){
            if(prompt().starts_with("Hold Ctrl"))scroll(-4,gui::ModCtrl);
            else if(prompt().starts_with("Hold Shift"))scroll(5,gui::ModShift);
            else break;
        }
        right();hit();
        check(app.markerDraft_ && guide().embedded,"ruler marker dialog not guided");
    }
    void marker(std::string_view prefix){
        if(prompt().starts_with("Scroll the menu"))scroll(-100);
        check(prompt().starts_with(prefix),std::string("expected marker prompt ")+std::string(prefix));
        hit();
    }
    void markers(){
        begin(6,"Microtonal · Markers and keys");
        step("project-tuning");sample();
        check(app.document_.edo==22 && app.document_.referenceHz==440,"wrong tuning example");
        check(guide().wanted=="reference-field","A4 not indicated");hover(aim());hit();hit();
        check(app.tuningOpen_,"tuning dialog did not open");hover(aim());hit();
        check(!app.tuningOpen_,"tuning dialog left open");next();
        step("roll-ruler");ruler();advanced();
        step("marker-options");if(app.markerDraft_->value.scaleRoot!=0){hit();hit();}
        if(app.markerDraft_->value.scaleRootOctave!=4){twice();text("4");}
        twice();text("50");hit();
        check(!app.markerDraft_ && app.document_.markers.back().scaleRootOffsetCents==50,"no +50 marker");next();
        step("roll-snap");
        const auto count=app.document_.patterns[app.patternIndex_].notes.size();
        for(int k=0;k<6 && !done();k++)hit();
        const auto &notes=app.document_.patterns[app.patternIndex_].notes;
        check(notes.size()==count+2 && notes.back().pitch!=notes[count].pitch,"snap did not span the marker");next();
        step("list-ruler");ruler();hit();check(!app.markerDraft_,"playlist scale not applied");next();
        // Reopen a populated keyboard dialog as a returning learner. Extra
        // fifth-chain rows move both Key pattern and the preview down.
        const auto savedKeyboard=app.rollKeyboard_;
        const auto savedNotation=app.rollNotation_;
        if(displayScale>1){
            app.keyboardConfigPage_=3;
            app.rollKeyboard_.tuning=false;
            app.rollKeyboard_.fifthChain=true;
            app.rollKeyboard_.arrowBases=FifthRange{};
            app.rollNotation_=AppShell::RollNotation::Kud;
        }
        step("roll-menu");reveal();for(int k=0;k<6 && !done();k++)hit();
        check(app.keyboardConfigOpen_ && app.rollKeyboard_.tuning,"tuning keyboard not enabled");next();
        step("keyboard");
        for(int k=0;k<4 && app.rollKeyboard_.pattern!=KeyPattern::WhiteDegrees;k++)hit();
        if(displayScale>1)picture("keyboard-expanded");
        hover(aim());
        if(app.rollKeyboard_.pattern!=guide().previousKeys){hit();hit();}
        hit();check(!app.keyboardConfigOpen_ && app.rollKeyboard_.pattern==KeyPattern::Natural,"keyboard preview left open or global layout changed");next();
        if(displayScale>1){
            app.rollKeyboard_.fifthChain=savedKeyboard.fifthChain;
            app.rollKeyboard_.arrowBases=savedKeyboard.arrowBases;
            app.rollNotation_=savedNotation;
            idle();
        }
        step("marker-keys");ruler();if(!at("Apply")){marker("Open Microtonal keyboard");marker("Click All white keys");}
        marker("Click Apply");next(true);
    }
    void scales(){
        begin(7,"Microtonal · Build a scale");
        step("marker-build");sample();
        check(app.document_.edo==22,"wrong scale builder example");ruler();
        const auto root=app.markerDraft_->value.scaleRootOctave;
        const auto offset=app.markerDraft_->value.scaleRootOffsetCents;
        marker("Click Preset scales");marker("Click Build scale");advanced();
        step("marker-edt");
        if(prompt().starts_with("Open Scale source")){marker("Open Scale source");marker("Click Equal temperament");}
        if(prompt().starts_with("Click Divisions")){hit();text("12");}
        marker("Divisions is 12");picture("edt-period");marker("Click Period / Equave");text("3/1");
        marker("Check 12 divisions");marker("12 EDT is ready");
        const auto &edt=app.document_.markers.back();
        check(edt.scaleGrid && edt.scaleGrid->edo==12 && scalePeriod(edt.scaleGrid->scale).token=="3/1" &&
            edt.scaleRootOctave==root && edt.scaleRootOffsetCents==offset,"wrong EDT period or root");
        const auto beat=edt.at;next();
        step("marker-meantone");ruler();marker("Click Preset scales");marker("Click Build scale");
        marker("Open Scale source");marker("Click Historical temperament");marker("Check 3/2");marker("The meantone scale");
        const auto &last=app.document_.markers.back();
        check(last.at!=beat && last.scaleBuildSource && last.scaleBuildSource->method=="Historical temperament","wrong temperament or marker");next();
        step("marker-scala");ruler();marker("Click Import tuning file");chooseFile();
        check(app.markerDraft_->value.scaleGrid && app.markerDraft_->value.scaleGrid->scale.intervals.front()=="9/8","missing Scala intervals");
        marker("Check the imported rows");next();
        step("marker-disable");const auto beforeDisable=app.document_;
        ruler();picture("disable-degree");marker("Tick Disable");
        check(app.markerDraft_ && app.markerDraft_->value.disabledDegrees.size()==1,"degree checkbox missed");
        marker("Apply hides");check(app.document_==beforeDisable,"degree practice changed the marker");next();
        step("marker-rtt");const auto original=app.document_;
        ruler();marker("Click the value beside Interval mapping");
        if(prompt().starts_with("Choose Labels"))marker("Choose Labels");
        marker("Open Common mappings");
        if(prompt().starts_with("Scroll the menu"))scroll(-100);
        picture("constraints-menu");
        marker("Choose Build from constraints");
        check(app.markerDraft_->mappingPage->rtt!=nullptr,"constraints item did not open editor");
        marker("Start from pure JI");marker("Click Lock octave");
        const auto &locks=app.markerDraft_->mappingPage->rtt->draft.constraints->locks;
        check(locks.size()==1 && locks.front().interval=="2/1","octave lock missed");
        picture("constraints-audition");marker("Click Audition draft");
        marker("Compare the actual cents");marker("Click Cancel to leave");marker("Click Cancel to close");
        check(!app.markerDraft_ && app.document_==original,"RTT exercise changed the project");next(true);
    }
    void snapSettings() {
        reveal();
        for(int k=0;k<24 && !done() && guide().wanted=="link-advanced";k++){
            const auto hint=prompt();
            if(hint.starts_with("Type 5/4")){hit();text("5/4, 4/5, 23.46c",false);}
            else if(hint.starts_with("Type 3/2")){hit();text("3/2",false);}
            else if(hint.starts_with("Set Min")){hit();text("-2",false);}
            else if(hint.starts_with("Set Max")){hit();text("2",false);}
            else if(hint.starts_with("Set Step")){hit();text("1",false);}
            else hit();
        }
    }
    void checkChainLabels(){
        const auto grid=app.rollGridRect_;
        int fifths=0,fourths=0,offsets=0;
        for(const auto *layer:ui.drawOrder())for(const auto &cmd:layer->commands()){
            if(cmd.type!=gui::DrawCmd::Text || !grid.contains(cmd.rect.cx(),cmd.rect.cy()))continue;
            const auto t=std::string_view(layer->textData()).substr(cmd.offset,cmd.count);
            if(t.ends_with("3/2"))++fifths;
            if(t.ends_with("4/3"))++fourths;
            if(t.find('+')!=t.npos && t.find('.')!=t.npos){
                check(cmd.rect.right()-2<=cmd.clip.right()+1,"truncated pitch offset");
                ++offsets;
            }
        }
        check(fifths==7 && fourths==6 && offsets==13,"missing fifths, fourths or cent values");
    }
    void links(){
        const auto snap=app.linkSnap_.settings;
        begin(8,"Microtonal · Links and slides");
        step("roll-link");sample();reveal();
        for(int k=0;k<4 && !done();k++)hit();
        check(app.manualLinkMode() && app.document_.patterns.front().notes.size()==14,"missing chain");
        picture("chain");checkChainLabels();key(Key::Space);playSome();key(Key::Space);next();
        step("roll-port");
        for(int k=0;k<5 && guide().wanted!="roll-port";k++)hit();
        check(app.patternTransport_ && app.document_.patterns[app.patternIndex_].id==examples::practiceId,"not in Practice");
        const auto links=[&]{
            std::size_t n=0;
            for(const auto &note:app.document_.patterns[app.patternIndex_].notes)n+=note.pitchLinks.size();
            return n;
        };
        follow();if(ui.popupOpen())hit();
        check(links()==2,"link missing");next();
        step("roll-create-link");follow();if(ui.popupOpen())hit();
        check(links()==3 && app.document_.patterns[app.patternIndex_].notes.size()==5,"no linked note");next();
        step("roll-linked");twice();hit();text("5/4",false);hit();next();
        step("roll-link-cents");const auto before=app.document_;twice();hit();text("100c",false);hit();
        check(app.document_==before,"cents preview changed the project");next();
        step("link-custom");snapSettings();next();
        step("link-prime");snapSettings();check(guide().comparedThree,"prime comparison skipped");next();
        step("link-generator");snapSettings();next();
        step("link-comma");snapSettings();next();
        step("link-fjs");
        const auto beforeFjs=app.document_.patterns[app.patternIndex_].notes;
        reveal();hit();picture("fjs-mode");
        check(prompt().starts_with("Choose FJS"),"FJS segment not marked");hit();
        check(prompt()=="Click Interval space.","missing FJS interval space cue");picture("fjs-interval-space");hit();
        check(app.linkAdvanced_ && prompt().starts_with("FJS uses"),"missing shared source cue");hit();hit();
        const auto &practice=app.document_.patterns[app.patternIndex_];
        check(practice.fjs.enabled && !practice.fjs.expandExpressions && practice.notes==beforeFjs,
              "setting FJS changed notes or enabled expression expansion");next();
        step("roll-fjs");const auto beforeCycle=app.document_;
        hit();hover(aim());key(Key::Tab);
        check(guide().armed && app.rollPitchLinkGesture_.tabDraft,"Tab cue missed the empty row");
        check(!label("Tab / Esc").empty(),"Tab preview still prompts for a mouse click");
        picture("fjs-cycle");key(Key::Escape);follow();
        check(prompt().starts_with("Choose a letter"),"manual FJS field not marked");
        picture("fjs-manual");hit();text("11",false);
        check(prompt().starts_with("Check the spelling"),"manual correction did not resolve");
        picture("fjs-manual-result");hit();
        check(!app.fjsDraft_ && app.document_==beforeCycle,"FJS practice changed notes");next();
        step("link-adaptive");snapSettings();
        if(guide().wanted=="roll-group"){
            for(int k=0;k<4 && guide().rollCue!=RollCue::Marquee;k++)hit();
            check(guide().rollCue==RollCue::Marquee,"group selection not guided");
            const auto range=guide().cue.shrink(1);
            drag({range.x,range.y},{range.right(),range.bottom()});
        }
        for(int k=0;k<2 && guide().wanted=="roll-adaptive";k++)hit();
        check(guide().wanted=="adaptive-preview","selection did not open adaptive preview");
        waitFor([&]{return !app.adaptive_.task.valid() && !app.adaptive_.dirty;},"adaptive analysis not finished");
        check(guide().wanted=="adaptive-preview","no adaptive preview");hit();hit();next();
        step("roll-slide");for(int k=0;k<6 && !done();k++)hit();
        check(std::ranges::any_of(app.document_.patterns[app.patternIndex_].notes,[](const Note &n){
            return n.slide && !n.slide->target.empty();
        }),"no slide");next(true);
        check(!fs::exists(session/"pitch-link-snap.json"),"practice changed saved link preferences");
        // Reopen the same example after enabling Adaptive JI, as a returning
        // learner would from the File menu. Then leave the exercise.
        auto reopen=[&](const char *name){
            named("FILE");hover(center(label("Example songs")));idle(3);
            named(name);cleanPrompt();
        };
        const auto previousWidth=surface.width,previousHeight=surface.height;
        resizeView(1280,800);idle();
        reopen("Pitch-Links.cwv");
        picture("chain-compact");checkChainLabels();
        resizeView(1920,1080);idle();
        reopen("Pitch-Links.cwv");
        picture("chain-wide");checkChainLabels();
        check(app.manualLinkMode() && app.currentLabelArrows(),"chain hidden when returning to the example");
        surface.resize(previousWidth,previousHeight);idle();
        reopen("example.cwv");
        check(!app.fifthsPresentation_ && app.linkSnap_.settings==snap,"saved link preferences not restored");
    }
    void automation(){
        begin(9,"Automation and tempo");
        step("auto-watch");sample();if(guide().wanted=="mode")hit();
        check(guide().wanted=="play","not directed to play");hit();playSome();reveal();
        check(guide().wanted=="list-pedal" && !guide().cue.empty() && guide().cue.h<100,"pedal not highlighted");
        picture("pedal");key(Key::Space);next();
        step("auto-gain");reveal();right();hit();next();
        step("auto-fade");reveal();if(!guide().curvePoint)hit();
        check(guide().curvePoint,"no volume point");adjust(3,30);next();
        step("auto-shape");right();hit();next();
        step("auto-tempo");hit();hit();twice();text("4");twice();text("96");hit();
        check(std::ranges::any_of(app.document_.tempo,[](const auto &t){return t.at==Beat{4} && t.bpm==96;}),"tempo point missing");
        next(true);
    }
    void mixer(){
        begin(10,"Mixer and effects");
        step("rack-route");sample();reveal();
        if(guide().unchanged)hit();else adjust(0,5);next();
        step("mix-level");reveal();
        if(guide().prompt)hit();
        const auto gain=app.document_.mixer.at(1).gain;
        adjust(0,10);check(app.document_.mixer.at(1).gain!=gain,"fader not changed");next();
        step("mix-pan");const auto pan=app.document_.mixer.at(1).pan;
        adjust(0,-8);check(app.document_.mixer.at(1).pan!=pan,"pan not changed");next();
        step("mix-mute");right();check(app.document_.mixer.at(1).solo,"insert not soloed");
        right();check(!app.document_.mixer.at(1).solo,"mix not restored");next();
        step("mix-strip");const auto reverb=app.document_.mixer.at(1).reverbEnabled;
        for(int k=0;k<6 && !done();k++)hit();
        check(app.document_.mixer.at(1).reverbEnabled==reverb,"reverb not restored");next(true);
    }
    void samples(){
        begin(11,"Browser, clips and sampler");
        step("browser-preview");
        const auto localFolder=app.browserDirectory_;
        for(int k=0;k<8 && !done();k++)hit();
        check(app.browserDirectory_==localFolder,"audition replaced the local folder");
        check(app.selectedAsset_==base/examples::practiceWave && !app.assetPreview_,"preview did not play and stop");next();
        step("import-wave");const auto n=app.document_.clips.size();
        hit();hit();chooseFile();check(app.document_.clips.size()==n+1 && app.document_.channels.back().asset==examples::practiceWave,"WAV missing");next();
        step("audio-speed");sample();reveal();
        if(guide().wanted=="rack-filter"){hit();hit();}
        twice();check(guide().wanted=="sample-speed","sampler not opened");twice();text("0.9");
        check(std::ranges::any_of(app.document_.channels,[](const auto &ch){
            return ch.kind=="sampler" && std::abs(ch.sampler.playbackRate-.9)<1e-6;
        }),"wrong playback speed");next();
        step("audio-fade");reveal();
        for(int k=0;k<6 && !done();k++)hit();
        check(app.partPropertiesOpen_ && !app.document_.automation.empty(),"fade not created");next(true);
    }
    void recording(){
        // Record into a clean, short project so the exported practice video
        // contains the guided MIDI and take, not an entire previous lesson.
        key(Key::N,gui::ModCtrl);cleanPrompt();
        begin(12,"Recording and MIDI input");
        step("settings-audio");hit();hit();
        for(int k=0;k<2;k++){
            hit();check(ui.popupOpen(),"missing device list");key(Key::Escape);
        }
        hit();check(!app.basicSettingsOpen_ && !app.recorder_,"settings did not close");next();
        step("record-take");hit();hit();
        check(app.recordingOpen_ && guide().wanted=="record-start" && app.headlessAudio_,"recording not in test mode");
        const auto n=app.document_.clips.size();
        if(guide().target.empty())scroll(-5);
        hit();check(app.recorder_ && app.headlessInput_,"recording did not start");
        audio(390);idle();check(guide().wanted=="record-stop","no stop arrow");
        if(guide().target.empty())scroll(-5);
        hit();
        waitFor([&]{return !app.recordingFuture_.valid() && !app.addedAudioPending_;},"recording finalization");
        check(app.document_.clips.size()>n,"take not added");picture("record-close");hit();
        check(!app.recordingOpen_ && !app.recorder_,"recording still blocks transport");next();
        step("settings-midi");hit();hit();hit();
        check(app.basicSettingsOpen_,"settings not open");picture("midi-devices");
        if(guide().settings==AppShell::SettingsCue::MidiDevice){
            hit();check(ui.popupOpen(),"input selector did not open");key(Key::Escape);
        }
        check(guide().settings==AppShell::SettingsCue::Close,"missing file-only route");
        hit();check(!app.basicSettingsOpen_ && !app.midiInput_,"settings still block MIDI import");next();
        step("midi-import");const auto before=app.document_;hit();
        check(app.midiImportDraft_ && ui.modalOpen(),"no MIDI import dialog");hit();cleanPrompt();
        check(!app.midiImportDraft_ && app.document_!=before,"MIDI not imported");
        reveal();picture("midi-imported");
        const auto &part=app.document_.patterns.at(app.patternIndex_);
        std::size_t expectedNotes=0;
        for(const auto &track:practiceParts)expectedNotes+=track.count;
        check(part.notes.size()==expectedNotes && app.document_.channels.size()==before.channels.size()+std::size(practiceParts),
              "practice MIDI track or note count changed");
        const auto &pickup=part.notes.front();
        const double keyNumber=69.+12.*std::log2(pickup.pitch.hz(app.document_.referenceHz)/440.);
        check(app.rollWin_.open && part.id==app.document_.clips.back().patternId &&
              pickup.channelId==app.document_.channels.at(app.channelIndex_).id && pickup.start==Beat(1) &&
              app.lowMidi_<keyNumber && app.highMidi_>keyNumber && app.beatWidth_>=24 && app.firstBeat_==0 &&
              pickup.start.value()*app.beatWidth_<app.rollGridRect_.w,
              "imported piano pickup not visible in piano roll");next(true);
    }
    void previewReady(){
        waitFor([&]{return !app.scorePreviewLoad_ && !app.scorePreviewSeek_.valid();},"preview load");
        check(app.scorePreviewError_.empty(),app.scorePreviewError_);
    }
    void score(){
        begin(13,"Music visualization and video");
        step("score-source-project");reveal();previewReady();
        if(!done()){hit();previewReady();}
        check(app.scorePreviewScene_ && !app.scorePreviewMidi_,"current project not displayed");next();
        step("score-pattern");const auto exclusions=app.scorePreviewExcluded_;
        for(int k=0;k<3 && guide().drawingPattern.empty();++k){hit();previewReady();}
        check(app.scorePreviewExcluded_!=exclusions,"no pattern hidden");hit();previewReady();
        check(app.scorePreviewExcluded_==exclusions,"pattern not restored");next();
        step("score-source-midi");const auto doc=app.document_;
        hit();chooseFile();previewReady();
        check(app.scorePreviewMidi_ && app.document_==doc,"preview altered the project");
        hit();previewReady();check(!app.scorePreviewMidi_,"did not return to current project");next();
        step("score-transport");hit();previewReady();
        audio(140);idle();
        check(app.scorePreviewPlaying_ && app.scorePreviewPosition_>0,"preview did not play");hit();previewReady();
        check(!app.scorePreviewPlaying_ && app.scorePreviewPosition_==0,"preview did not stop");next();
        step("score-tabs");
        for(int k=0;k<6 && !guide().armed;k++)hit();
        twice();text("31");check(app.scorePreviewSettings_.keyboardEdo==31 && app.scorePreviewSettings_.customKeyboardEdo,"EDO not changed");next();
        const auto compare=[&](const char *name,const bool &value){
            step(name);
            const bool previous=value;
            for(int k=0;k<6 && value==previous;++k)hit();
            check(value!=previous && !guide().observed,"switch did not change");
            picture(std::string(name)+"-changed");
            hit();check(value==previous,"switch not restored");next();
        };
        compare("score-key-names",app.scorePreviewSettings_.showKeyNames);
        const auto original=app.document_;
        compare("score-tonnetz",app.scorePreviewSettings_.tonnetz.enabled);
        check(original==app.document_,"Tonnetz preview changed the project");
        compare("score-piano",app.scorePreviewSettings_.piano.enabled);
        step("score-effects");const auto lens=app.scorePreviewSettings_.fisheye;
        for(int k=0;k<4 && app.scorePreviewSettings_.fisheye==lens;k++)hit();
        check(app.scorePreviewSettings_.fisheye!=lens,"fisheye not toggled");hit();
        check(app.scorePreviewSettings_.fisheye==lens,"fisheye not restored");next();
        step("score-export");for(int k=0;k<3 && app.scorePreviewTab_!=2;k++)hit();
        // Exercise the public resolution selector and keep the fixture small.
        named("1080p");named("480p");
        check(app.scorePreviewSettings_.height==480,"wrong video size");
        hit();writeFile(".mp4");next(true);
    }
    void analysis(){
        begin(14,"Pitch testing and analysis");
        step("rack-test");sample();if(guide().wanted=="stop")hit();reveal();
        if(guide().wanted=="rack-filter"){hit();hit();}
        twice();check(guide().wanted=="run-pitch","pitch panel not found");hit();
        waitFor([&]{return done() || !app.pluginPitchSession_;},"pitch report",40);next();
        step("scope");hit();hit();
        check(app.oscilloscopeOpen_ && app.scopeDisplay_,"scope not open");
        if(guide().wanted=="play"){hit();playSome();}
        waitFor([&]{const auto &view=*app.scopeDisplay_;
            return view.frames>1024 && std::ranges::any_of(view.samples.begin(),view.samples.begin()+2*view.frames,
                [](float v){return std::abs(v)>.0001f;});},"scope did not receive samples",5);
        hit();check(app.scopeDisplay_->frozen,"trace not frozen");picture("frozen");hit();
        check(!app.scopeDisplay_->frozen,"still frozen");key(Key::Space);next();
        step("spectrum");hit();hit();hit();chooseFile();hit();
        waitFor([&]{return !app.spectrumFuture_.valid();},"spectrum timeout");
        check(app.spectrumResult_ && !app.spectrumResult_->peaks.empty(),"no spectral peaks");next(true);
    }
    void files(){
        begin(15,"Save, export and recover");
        step("save-copy");for(int k=0;k<2 && !app.fileRequest_;k++)hit();
        writeFile(".cwv");check(!app.hasUnsavedChanges(),"copy still dirty");next();
        step("export-audio");exportAs(".wav");next();
        step("export-midi");exportAs(".mid");next();
        step("browser-history");
        const auto doc=app.document_;
        auto historyAction=[&]{
            for(int k=0;k<5;k++){
                const auto p=aim();
                const auto layer=ui.fileDropLayerAt(p);
                if(layer==gui::Id{0}){click(p);return;}
                bool close=false;
                for(const auto *key:{"score-preview","oscilloscope","spectrum","pitch-test"})
                    if(layer==ui.id(key) && app.dialogRects_.contains(key) && guide().avoid==app.dialogRects_.at(key))close=true;
                check(close,"history arrow points through a window");
                click(p);
                check(ui.fileDropLayerAt(p)!=layer,"highlighted window did not close");
            }
            check(false,"history is still covered");
        };
        for(int k=0;k<4 && !guide().armed;k++)historyAction();
        check(app.document_!=doc && app.history_.canRedo(),"no edit undone");
        historyAction();check(app.document_==doc,"redo did not restore project");next();
        step("settings-workspace");for(int k=0;k<6 && !done();k++)hit();
        check(!app.basicSettingsOpen_,"preferences still open");next(true);
    }
    int soundFontDrop(const fs::path &fixture) {
        id="sf3-drop";
        check(fs::is_regular_file(fixture),"missing SF3 fixture");
        for(auto kind:{FileDialogKind::SoundFontFile,FileDialogKind::AudioFile,FileDialogKind::InstrumentFile}) {
            const auto spec=fileDialogSpec(kind);
            for(auto ext:{".sf2",".sf3"})
                check(std::ranges::find(spec.extensions,ext)!=spec.extensions.end(),"missing SoundFont filter");
        }
        const auto path=session/"Bank.SF3";
        fs::copy_file(fixture,path);
        app.browserWidth_=260;
        app.browserResourcesOpen_=false;
        app.openBrowserDirectory(session);idle(3);
        ui.bringToFront("rack");idle(4);
        const auto source=label("Bank.SF3");
        check(!source.empty() && !app.trackDropRects_.empty() && !app.trackDropRects_.front().empty(),"missing drag target");
        const auto before=app.document_;
        drag(center(source),center(app.trackDropRects_.front()));
        const auto &after=app.document_;
        check(after.channels.size()==before.channels.size() && after.channels.front().kind=="sf2" &&
              fs::equivalent(pathFromUtf8(after.channels.front().asset),path) &&
              after.patterns==before.patterns && after.clips==before.clips,"SF3 did not replace the channel in place");
        const auto afterDrop=after.channels.front();
        key(Key::Z,gui::ModCtrl);
        check(after==before,"SF3 replacement did not undo");
        auto &score=app.document_;
        score=Document{};
        score.channels[0]=afterDrop;
        score.clips[0].length=Beat(96);
        score.patterns[0].notes={{newId(),Beat(0),Beat(96),{PitchBinding::AbsoluteHz,441.5},.75,score.channels[0].id}};
        app.channelIndex_=app.patternIndex_=0;
        app.seekBeat_=0;app.loop_=false;
        using Clock=std::chrono::steady_clock;
        auto start=Clock::now();
        const auto ms=[&]{return std::chrono::duration<double,std::milli>(Clock::now()-start).count();};
        const auto edit=[&](int i,double value){
            auto previous=score;
            score.channels[0].sf2Tone.values[i]=value;
            app.changed(std::move(previous));
        };
        app.play();
        log<<"coldMs\t"<<ms()<<std::endl;
        check(app.playing_,"cold start failed");
        auto *receiver=app.engine_.instrument(0);
        audio(30);app.stop();
        for(int i:{7,3,9,10,0,8}){
            start=Clock::now();edit(i,i==7?-2400:2);
            const auto editMs=ms();
            start=Clock::now();app.play();
            log<<"tone "<<i<<" editMs\t"<<editMs<<"\tplayMs\t"<<ms()<<"\treused\t"<<(receiver==app.engine_.instrument(0))<<std::endl;
            check(app.playing_ && receiver==app.engine_.instrument(0) && app.engine_.sourceMatches(0,score.channels[0]),"tone edit reloaded the SoundFont or left stale controls");
            audio(30);
            if(i!=8)app.stop();
        }
        for(int n=0;n<4;++n){
            start=Clock::now();edit(7,n%2?-1600:-4300);
            const auto editMs=ms();
            const auto frame=app.engine_.position();
            peak=0;audio(1);
            const auto elapsed=ms();
            log<<"live editMs\t"<<editMs<<"\tfirstBlockMs\t"<<elapsed<<"\tpeak\t"<<peak<<std::endl;
            check(app.playing_ && app.engine_.position()==frame+256 && receiver==app.engine_.instrument(0) &&
                  !app.playbackCompileTicket_ && *app.preparedDocument_==score &&
                  app.engine_.sourceMatches(0,score.channels[0]),"live tone edit interrupted SONG or queued a rebuild");
        }
        // Use an actual knob gesture, including returning to the initial
        // value before mouse-up. Neither preview should add an undo step.
        app.openChannelSettings(0);
        auto &settings=app.channelSettingsWindows_.at(score.channels.front().id);
        settings.soundFontPage=1;
        idle(4);
        const auto attack=label("Attack");
        check(!attack.empty(),"no SoundFont attack knob");
        const auto startTone=score.channels[0].sf2Tone;
        gui::Input in;
        in.mouse={attack.cx(),attack.cy()-27};
        frame(in);
        in.buttons[0]=true;in.presses[0]=1;frame(in);
        in.presses[0]=0;in.mouse.y-=15;frame(in);
        std::this_thread::sleep_for(35ms);frame(in);
        check(score.channels[0].sf2Tone!=startTone && app.playing_ &&
              app.engine_.sourceMatches(0,score.channels[0]),"knob missed live preview");
        in.mouse.y+=15;frame(in);
        in.buttons[0]=false;in.releases[0]=1;frame(in);idle();
        check(app.playing_ && app.engine_.sourceMatches(0,score.channels[0]),"stale tone after mouse-up");
        settings.open=false;
        app.stop();
        app.playRollRange({score.patterns.front().id,0.,8.},true);
        audio(30);
        const auto frame=app.auditionEngine_.position();
        const auto *patReceiver=app.auditionEngine_.instrument(0);
        start=Clock::now();edit(7,-900);audio(1);
        check(app.rollPreview_ && app.auditionEngine_.position()==frame+256 &&
              patReceiver==app.auditionEngine_.instrument(0) && app.auditionEngine_.sourceMatches(0,score.channels[0]),
              "live tone edit interrupted PAT");
        log<<"PAT live\t"<<bool(app.rollPreview_)<<"\teditMs\t"<<ms()<<std::endl;
        app.stop();
        app.play();audio(1);
        check(app.playing_ && receiver==app.engine_.instrument(0) && app.engine_.sourceMatches(0,score.channels[0]),
              "returning to SONG lost PAT tone edit");
        app.stop();
        return 0;
    }
    int midiDrops(const fs::path &fixture){
        const auto path=fixture.empty()?base/"example"/examples::practiceMidi:fixture;
        id="playlist-file-drop";
        check(fs::is_regular_file(path),"missing MIDI fixture");
        // Use the same frame input as a completed OS drop, including the
        // coordinates and modifiers captured before the mouse moved away.
        const auto drop=[&](const fs::path &file,Vec at,bool alt=false,const fs::path &second={},const fs::path &third={}){
            gui::Input in;in.mouse={1,1};
            WindowFileDrops files(1);
            SDL_DropEvent event{};
            event.windowID=1;
            event.type=SDL_EVENT_DROP_BEGIN;files.receive(event);
            const auto text=pathToUtf8(file);
            event.type=SDL_EVENT_DROP_FILE;event.x=at.x;event.y=at.y;event.data=text.c_str();files.receive(event);
            for(const auto &other:{second,third})if(!other.empty()){
                const auto extra=pathToUtf8(other);
                event.data=extra.c_str();
                files.receive(event);
            }
            event.type=SDL_EVENT_DROP_COMPLETE;files.receive(event,alt);
            in.drops=files.take(width,height,width,height);
            trace("file-drop",at);
            frame(in);idle(3);
            check(app.midiImportDraft_ && ui.modalOpen(),"MIDI file drop was ignored");
        };
        app.browserWidth_=260;
        app.browserResourcesOpen_=false;
        app.showPlaylist();idle(4);
        const auto original=app.document_;
        const auto gridPoint=[&](float beats){
            auto r=app.playlistDropRect_;
            return Vec{r.x+(beats-app.playlistFirstBeat_)*app.playlistBeatWidth_,
                       r.y+(2.5f-app.trackOffset_)*app.playlistRowHeight_};
        };
        const auto target=gridPoint(4);
        drop(path,target);
        check(app.midiImportDraft_->playlistRow==2 && app.midiImportDraft_->playlistStart==Beat(4) &&
            !app.midiImportDraft_->tempo && app.document_==original,"bad drop target or premature edit");
        picture("midi-confirm");
        named("Select none");
        key(Key::Enter);
        check(app.midiImportDraft_ && std::ranges::none_of(app.midiImportDraft_->channels,[](bool on){return on;}),
              "empty MIDI channel selection must not import");
        named("Select all");
        check(std::ranges::all_of(app.midiImportDraft_->channels,[](bool on){return on;}),"select all missed a MIDI channel");
        key(Key::Escape);
        check(!app.midiImportDraft_ && app.document_==original,"cancel modified the project");
        drop(path,gridPoint(4.125f),true);
        check(app.midiImportDraft_->playlistStart==Beat(33,8),"Alt lost on MIDI drop");
        key(Key::Escape);
        drop(path,target);
        key(Key::Enter);
        check(!app.midiImportDraft_,app.midiImportDraft_?app.midiImportDraft_->error:"import failed");
        const auto &doc=app.document_;
        check(doc.clips.size()==original.clips.size()+1 && doc.clips.back().row==2 &&
              doc.clips.back().start==Beat(4) && doc.bpm==original.bpm && doc.tempo==original.tempo &&
              !doc.patterns.back().notes.empty(),"placed MIDI clip, timing or notes wrong");
        log<<id<<"\timported\t"<<doc.patterns.back().notes.size()<<" notes\t"
           <<doc.channels.size()-original.channels.size()<<" channels\n";
        const auto checkSounds=[&](const Document &song,std::size_t offset,bool practiceMidi) {
            // Piano pitch bend is folded into the notes on MIDI import and into
            // the project's reference in the CWV. Drum pads must stay unbent.
            const auto &parts=practiceParts;
            check(song.channels.size()==offset+std::size(parts),"wrong practice track count");
            for(std::size_t k=0;k<std::size(parts);++k){
                const auto &channel=song.channels[k+offset];
                const auto expected=parts[k];
                check(channel.asset==(expected.pad?"resources/soundfonts/MuseScore_General.sf2":
                    "resources/soundfonts/Release_Cut_VCSL.sf2"),"missing practice bank");
                check(channel.bank==(expected.pad?128:0),"wrong percussion bank");
                unsigned program=channel.preset;
                std::size_t notes=0;
                bool leadPickup=false,lowPickup=false,highPickup=false,firstPhrase=false;
                for(const auto &part:song.patterns){
                    const bool opening=k<2 && (practiceMidi ||
                        std::any_of(song.clips.begin(),song.clips.end(),[&](const auto &clip){
                            return clip.patternId==part.id && clip.start==Beat{} && clip.length==Beat(34);
                        }));
                    for(const auto &event:part.midiControls)
                        if(event.channelId==channel.id && event.kind==MidiControlKind::ProgramChange)
                            program=event.controller;
                    for(const auto &n:part.notes)if(n.channelId==channel.id){
                        const double key=69.+12.*std::log2(n.pitch.hz(song.referenceHz)/440.);
                        if(expected.pad)
                            check(std::abs(key-expected.pad)<1e-5,"wrong drum key or unexpected pitch bend");
                        else {
                            const double original=key-12.*907./8192.;
                            check(std::abs(original-std::round(original))<1e-5,"missing or doubled FL bend");
                            // The CWV pickup was hand-edited. Its notes can be stored after the main phrase.
                            if(opening && k==0 && n.start==Beat(2) && std::abs(original-64)<1e-5)
                                firstPhrase=true;
                            if(opening && n.start==Beat(1)){
                                check(n.duration==Beat(1),"wrong pickup duration");
                                if(k==0 && std::abs(original-67)<1e-5)
                                    leadPickup=std::lround(n.velocity*127)==(practiceMidi?92:114);
                                if(k==1 && std::abs(original-43)<1e-5)lowPickup=true;
                                if(k==1 && std::abs(original-55)<1e-5)highPickup=true;
                            }
                        }
                        ++notes;
                    }
                }
                check(program==expected.program,"practice program change missing");
                if(k==0)check(leadPickup && (practiceMidi || firstPhrase),"wrong lead pickup or opening phrase");
                if(k==1)check(lowPickup==!practiceMidi && highPickup==!practiceMidi,"wrong accompaniment pickup");
                // The bundled CWV has a revised lead and two extra pickup
                // notes in the chords. The practice MIDI is unchanged.
                const unsigned extra=practiceMidi?0u:k==0?44u:k==1?2u:0u;
                check(notes==expected.count+extra,"wrong False Testament part or missing stacked notes");
            }
        };
        if(fixture.empty()){
            checkSounds(doc,original.channels.size(),true);
            checkSounds(readScorePreviewMidi(path),0,true);
        }
        picture("midi-placed");key(Key::Z,gui::ModCtrl);
        check(app.document_==original,"one undo did not revert import");

        id="browser-midi-drop";
        const auto copy=session/"Drag.MIDI";
        fs::copy_file(path,copy);
        app.openBrowserDirectory(session);idle(4);
        const auto source=label("Drag.MIDI");
        check(!source.empty(),"browser MIDI file missing");
        drag(center(source),gridPoint(4));
        check(app.midiImportDraft_ && app.midiImportDraft_->playlistRow==2 &&
              app.midiImportDraft_->playlistStart==Beat(4),"browser to playlist drag failed");
        if(fixture.empty()){
            named("Import tempo");named("Import time signatures");
            key(Key::Enter);
            check(!app.midiImportDraft_ && doc.tempo.size()==2 && doc.tempo.back().at==Beat(4) &&
                  std::abs(doc.tempo.back().bpm-180.)<.001 && doc.bpm==original.bpm &&
                  std::ranges::any_of(doc.markers,[](const Marker &m){return m.type=="meter" && m.at==Beat(4) && m.numerator==2 && m.denominator==4;}) &&
                  std::ranges::any_of(doc.markers,[](const Marker &m){return m.type=="meter" && m.at==Beat(6) && m.numerator==4 && m.denominator==4;}),
                  "conductor events did not follow the drop position");
            key(Key::Z,gui::ModCtrl);
        }else key(Key::Escape);
        id="rack-midi-drop";
        ui.bringToFront("rack");idle(3);
        check(!app.rackMidiRows_.empty(),"rack has no drop target");
        drop(path,center(app.rackMidiRows_.front()));
        check(app.midiImportDraft_->channelId==original.channels.front().id &&
              !app.midiImportDraft_->playlistRow,"rack destination lost");
        key(Key::Escape);
        id="roll-midi-drop";
        app.showPianoRoll();idle(4);
        drop(path,center(app.rollGridRect_));
        check(app.midiImportDraft_->channelId==original.channels.front().id &&
              !app.midiImportDraft_->patternId.empty(),"piano roll destination lost");
        named("Import tuning file...");
        check(app.fileRequest_ && app.fileRequest_->kind==FileDialogKind::ScaleFile,"wrong MIDI scale picker");
        key(Key::Escape);
        check(!app.fileRequest_ && app.midiImportDraft_,"cancelling the scale picker cancelled MIDI");
        const auto scaleFile=session/"17 equal divisions of 2_1.scl";
        if(fixture.empty()){
            std::ofstream outScale(scaleFile);
            outScale.precision(15);
            outScale<<"17 equal divisions of 2/1\n17\n";
            for(int i=1;i<17;++i)outScale<<1200.*i/17<<'\n';
            outScale<<"2/1\n";
        }else{
            const auto supplied=fixture.parent_path()/scaleFile.filename();
            if(fs::is_regular_file(supplied))fs::copy_file(supplied,scaleFile);
        }
        if(fs::exists(scaleFile)){
            id="roll-midi-tuning";
            const auto scale=parseScala(AppShell::readScalaFile(scaleFile));
            key(Key::Escape);
            app.beginMidiImport(path,std::nullopt);
            app.setMidiImportTuning(scaleFile);
            idle(3);picture("midi-tuning-song");
            const auto offset=label("Offset"),unit=label("Cents"),anchor=label("Anchor key"),shortcut=label("Use first note");
            check(!offset.empty() && !unit.empty() && !anchor.empty() && !shortcut.empty() &&
                  std::abs(offset.cy()-unit.cy())<2 && std::abs(offset.cy()-anchor.cy())<2 &&
                  std::abs(offset.cy()-shortcut.cy())<2,"misaligned MIDI offset or anchor controls");
            if(std::ranges::find(app.themePacks_,"skeuomorphism",&ThemePack::id)!=app.themePacks_.end()){
                const auto saved=app.uiThemeChoice_;
                app.setUiTheme("skeuomorphism",false);
                idle(3);picture("midi-tuning-wood");
                app.setUiTheme(saved,false);
                idle(3);
            }
            if(!fixture.empty()){
                key(Key::Enter);
                check(!app.midiImportDraft_ && doc.patterns.size()==original.patterns.size()+1,
                      "paired arrangement import failed");
                saveProject(doc,session/"tuned-song.cwv",base);
                log<<id<<"\tarrangement tempo\t"<<doc.bpm<<std::endl;
                key(Key::Z,gui::ModCtrl);
                check(doc==original,"arrangement import undo failed");
            }else key(Key::Escape);
            // A small logical viewport can occur on high-DPI screens. The
            // confirmation buttons must stay accessible while the form scrolls.
            resizeView(800,420);
            app.beginMidiImport(path,std::nullopt);
            app.setMidiImportTuning(scaleFile);
            idle(3);
            const auto submit=label("Import MIDI");
            gui::Input scroll;
            scroll.mouse={110,195};
            scroll.wheel.y=-4;
            frame(scroll);idle(2);
            const auto lastControl=label("Use first note");
            check(app.midiImportDraft_ && app.midiImportDraft_->scroll>0 && !lastControl.empty() &&
                  !submit.empty() && submit==label("Import MIDI") && lastControl.bottom()<submit.y,
                  "short MIDI dialog hides the last mapping control or scrolls the submit button");
            picture("midi-tuning-compact");
            named("Cancel");
            resizeView(width,height);idle(3);
            drop(path,center(app.rollGridRect_));
            const auto kbm=session/"alternate.KBM";
            std::ofstream(kbm)<<"! Deliberately different reference and middle keys\n0\n0\n127\n64\n69\n432\n17\n";
            app.fileChooser_=[&](FileDialogKind kind)->std::optional<fs::path>{
                check(kind==FileDialogKind::ScaleFile,"MIDI did not use the tuning file picker");
                return scaleFile;
            };
            named("Import tuning file...");
            app.fileChooser_={};
            check(app.midiImportDraft_ && app.midiImportDraft_->tuning==scale && doc==original,"picker changed score or lost scale");
            picture("midi-tuning-picker");
            app.fileChooser_=[&](FileDialogKind kind)->std::optional<fs::path>{
                check(kind==FileDialogKind::KeyboardMappingFile,"wrong KBM picker");
                return kbm;
            };
            named("Import mapping file...");
            app.fileChooser_={};
            check(app.midiImportDraft_->mapping && app.midiImportDraft_->mapping->referenceHz==432.,"mapping not loaded");
            app.setMidiImportMapping({});
            idle(2);
            named("Clear");
            check(app.midiImportDraft_ && !app.midiImportDraft_->tuning && app.midiImportDraft_->tuningFile.empty(),"clear failed");
            key(Key::Escape);
            const auto broken=session/"bad.scl";
            std::ofstream(broken)<<"not a scale";
            drop(path,center(app.rollGridRect_),false,broken);
            key(Key::Enter);
            check(app.midiImportDraft_ && !app.midiImportDraft_->error.empty() && doc==original,"invalid tuning imported silently");
            key(Key::Escape);
            drop(scaleFile,center(app.rollGridRect_),false,path);
            check(app.midiImportDraft_->tuning==scale && doc==original,"scale-first drop was not atomic");
            const auto midi=app.midiImportDraft_->midi;
            const auto patternId=app.midiImportDraft_->patternId;
            const auto lanes=midi_import::lanes(*midi,0,app.midiImportDraft_->channels,false,true);
            const auto degrees=scaleCents(scale);
            check(degrees.size()==18,"wrong scale size");
            picture("midi-tuning-pair");
            key(Key::Enter);
            check(!app.midiImportDraft_,app.midiImportDraft_?app.midiImportDraft_->error:"paired MIDI import failed");
            const auto part=std::ranges::find(doc.patterns,patternId,&Pattern::id);
            check(part!=doc.patterns.end() && doc.tuning==original.tuning && !part->midiTuning,"wrong tuning scope");
            std::size_t count=0;
            double worst=0.;
            for(std::size_t i=0;i<lanes.size();++i){
                const auto &target=doc.channels.at(i?original.channels.size()+i-1:0).id;
                check(std::ranges::count_if(doc.markers,[&](const Marker &m){
                    return m.type=="scale" && m.patternId==patternId && m.channelId==target &&
                        m.at==Beat{} && m.scaleGrid && m.scaleGrid->scale==scale &&
                        m.scaleGrid->edo==17 && m.label.starts_with("17 EDO · C4");
                })==1,"missing or duplicate instrument scale at zero");
                std::vector<double> expected,actual;
                for(const auto *n:lanes[i].notes){
                    const auto dry=importedMidiNote(*n,midi->division,target,app.foldMidiInitialBend_);
                    const double bend=dry.pitch.value*1200.-100.*(int(n->key)-69);
                    expected.push_back(-900.+(int(n->key)-60)*1200./17.+bend);
                }
                for(const auto &n:part->notes)if(n.channelId==target && n.midiOrder)actual.push_back(n.pitch.value*1200.);
                std::ranges::sort(expected);std::ranges::sort(actual);
                check(actual.size()==expected.size(),"MIDI part lost notes");
                for(std::size_t j=0;j<actual.size();++j)worst=std::max(worst,std::abs(actual[j]-expected[j]));
                count+=actual.size();
            }
            const auto &previous=original.patterns.front().notes;
            check(worst<.000001 && count+previous.size()==part->notes.size(),"wrong 17 EDO key mapping");
            for(const auto &note:previous)check(std::ranges::find(part->notes,note)!=part->notes.end(),"merge retuned an existing note");
            log<<id<<"\t"<<lanes.size()<<" instruments\t"<<count<<" notes\tmax cents "<<worst<<std::endl;
            const auto saved=session/"tuned.cwv";
            saveProject(doc,saved,base);
            const auto loaded=loadProject(saved);
            check(loaded.markers==doc.markers && loaded.patterns==doc.patterns,"tuning roundtrip changed markers or notes");
            if(!fixture.empty()){
                auto song=loaded;
                std::erase_if(song.patterns.front().notes,[](const Note &n){return !n.midiOrder;});
                MidiExportReport report;
                exportMidiBundle(song,session/"tuned.zip",{},{},&report);
                check(report.completed && report.notes==count,"archive lost imported MIDI notes");
                log<<id<<"\tZIP exported\t"<<report.notes<<" notes\t"<<report.ports<<" ports"<<std::endl;
            }
            idle(3);picture("midi-tuned-roll");
            key(Key::Z,gui::ModCtrl);
            check(doc==original,"combined import did not undo in one step");
            drop(path,center(app.rollGridRect_),false,scaleFile);
            if(app.midiImportDraft_->multipleParts)named("Create instruments for additional MIDI parts");
            app.midiImportDraft_->rootNote=2;
            app.midiImportDraft_->rootOctave=app.midiImportDraft_->anchorOctave=3;
            app.midiImportDraft_->anchorKey=50;
            idle(2);
            picture("midi-tuning-origin");
            key(Key::Enter);
            check(!app.midiImportDraft_ && doc.channels.size()==original.channels.size() &&
                  std::ranges::count(doc.markers,std::string("scale"),&Marker::type)==1,"combined MIDI destination was split");
            const auto origin=std::ranges::find(doc.markers,std::string("scale"),&Marker::type);
            check(origin->scaleRoot==2 && origin->scaleRootOctave==3 && origin->scaleGrid->scale.rootCents==-1900.,
                  "D3 starting note did not update the marker");
            key(Key::Z,gui::ModCtrl);
            check(doc==original,"combined destination undo failed");
            // A large root interval changes frequency, never the anchor key.
            drop(path,center(app.rollGridRect_),false,scaleFile);
            named("Cents");
            picture("midi-unit-menu");
            named("Frequency ratio");
            const auto setRoot=[&](std::string token){
                const auto field=label("Offset");
                check(!field.empty(),"missing tuning offset editor");
                click({field.x+112,field.cy()});
                text(std::move(token));
                check(app.midiImportDraft_.has_value(),"editing an offset submitted the import");
            };
            setRoot("3/0");
            named("Import MIDI");
            check(app.midiImportDraft_ && app.midiImportDraft_->offsetInput.invalid && doc==original,
                  "invalid ratio imported an old offset");
            setRoot("3/2");
            named("Frequency ratio");
            named("Monzo");
            const double fifth=1200.*std::log2(1.5);
            check(app.midiImportDraft_->offsetInput.text=="-1, 1, 0" &&
                  std::abs(app.midiImportDraft_->rootOffset-fifth)<1e-8,"ratio to Monzo lost the fifth");
            picture("midi-tuning-monzo");
            setRoot("0, 1, 0");
            named("Monzo");
            named("Frequency ratio");
            check(app.midiImportDraft_->offsetInput.text=="3/1","Monzo to ratio conversion failed");
            named("Frequency ratio");
            named("Cents");
            check(std::abs(app.midiImportDraft_->rootOffset-(1200.+fifth))<1e-8,"ratio to cents was clamped");
            named("Import MIDI");
            check(!app.midiImportDraft_,"cannot import a 3/1 offset");
            std::size_t shifted=0;
            for(const auto &m:doc.markers)if(m.type=="scale"){
                check(m.scaleRoot==7 && m.scaleRootOctave==5 && m.midiUnisonKey==60 &&
                      std::abs(m.scaleRootOffsetCents-(fifth-700.))<1e-7 &&
                      std::abs(m.scaleGrid->scale.rootCents-(300.+fifth))<1e-7,"root carry changed the MIDI mapping");
                ++shifted;
            }
            check(shifted==lanes.size(),"not all channels received the exact offset");
            key(Key::Z,gui::ModCtrl);
            check(doc==original,"offset import undo failed");
            log<<id<<"\tratio, Monzo and octave carry\t"<<shifted<<" instruments"<<std::endl;
            drop(kbm,center(app.rollGridRect_),false,path,scaleFile);
            check(app.midiImportDraft_->mapping && app.midiImportDraft_->mapping->middleKey==64 &&
                  app.midiImportDraft_->tuning==scale && doc==original,"KBM-first drop ignored a file");
            picture("midi-tuning-kbm");
            key(Key::Enter);
            check(!app.midiImportDraft_,app.midiImportDraft_?app.midiImportDraft_->error:"KBM import failed");
            const auto &mapped=doc.patterns.front();
            check(std::ranges::count_if(doc.markers,[&](const Marker &m){
                return m.patternId==mapped.id && m.at==Beat{} && m.scaleGrid &&
                    m.scaleGrid->scale.keyboardMapping && m.scaleGrid->scale.keyboardMapping->referenceHz==432.;
            })==std::ptrdiff_t(lanes.size()),"KBM absent from instrument markers");
            double kbmWorst=0.;
            std::vector<double> expectedHz,actualHz;
            for(const auto &lane:lanes)for(const auto *n:lane.notes){
                const auto dry=importedMidiNote(*n,midi->division,"piano",app.foldMidiInitialBend_);
                const auto bend=dry.pitch.value-(int(n->key)-69)/12.;
                expectedHz.push_back(432.*std::exp2((int(n->key)-69)/17.+bend));
            }
            for(const auto &n:mapped.notes)if(n.midiOrder)actualHz.push_back(n.pitch.hz(443.));
            std::ranges::sort(expectedHz);std::ranges::sort(actualHz);
            check(actualHz.size()==expectedHz.size(),"KBM lost notes");
            for(std::size_t j=0;j<actualHz.size();++j)
                kbmWorst=std::max(kbmWorst,std::abs(1200.*std::log2(actualHz[j]/expectedHz[j])));
            check(kbmWorst<.000002,"KBM reference or absolute frequency lost");
            log<<id<<"\tKBM\t"<<actualHz.size()<<" notes\tmax cents "<<kbmWorst<<std::endl;
            const auto savedMap=session/"mapped.cwv";
            saveProject(doc,savedMap,base);
            const auto reopened=loadProject(savedMap);
            check(reopened.markers==doc.markers && reopened.patterns==doc.patterns,"KBM lost on reopen");
            key(Key::Z,gui::ModCtrl);
            check(doc==original,"KBM import undo failed");
            const auto ratios=session/"four.scl",single=session/"one.mid";
            std::ofstream(ratios)<<"Four degrees\n4\n15/16\n5/4\n7/4\n2/1\n";
            auto example=original;
            example.patterns.front().notes={{newId(),Beat{},Beat(1),Pitch::relative(-900.),.7,example.channels.front().id}};
            exportProject(example,base,single);
            drop(single,center(app.rollGridRect_),false,ratios);
            auto &draft=*app.midiImportDraft_;
            check(draft.degreeLabels==std::vector<std::string>{"1/1","15/16","5/4","7/4"},"wrong selectable degree order");
            draft.anchorDegree=1;draft.anchorOctave=5;draft.rootNote=1;draft.rootOffset=36.77;
            idle(2);named("Use first note");idle(2);picture("midi-15-16");named("Import MIDI");
            check(!app.midiImportDraft_,app.midiImportDraft_?app.midiImportDraft_->error:"custom anchor rejected");
            const auto rootMarker=std::ranges::find(doc.markers,std::string("scale"),&Marker::type);
            check(rootMarker!=doc.markers.end() && rootMarker->scaleRoot==1 && rootMarker->scaleRootOctave==4 &&
                  rootMarker->scaleRootOffsetCents==36.77 && rootMarker->midiUnisonKey==55,"wrong 1/1 note");
            saveProject(doc,session/"custom.cwv",base);
            check(loadProject(session/"custom.cwv").markers==doc.markers,"MIDI origin lost on save");
            const auto &custom=doc.patterns.front().notes;
            const auto note=std::ranges::find_if(custom,[](const auto &n){return n.midiOrder!=0;});
            check(note!=custom.end() && std::abs(note->pitch.hz(doc.referenceHz)-
                  doc.referenceHz*std::exp2((-800.+36.77)/1200.)*2.*15./16.)<.000001,"wrong degree or octave");
            key(Key::Z,gui::ModCtrl);
            check(doc==original,"custom origin undo failed");
            for(const auto &alternate:{session/"self.tun",session/"self.swi"}){
                if(alternate.extension()==".tun")std::ofstream(alternate)<<"[Functional Tuning]\nInitEqual = (69, 442)\n";
                else std::ofstream(alternate)<<"\"Test\"\n1 = [1 8>@Hz.2\n[1>\n";
                drop(single,center(app.rollGridRect_),false,alternate,kbm);
                check(app.midiImportDraft_->tuning && app.midiImportDraft_->tuning->keyboardMapping &&
                      app.midiImportDraft_->mapping && app.midiImportDraft_->mapping->referenceHz==432.,
                      "three-file drop failed to override embedded tuning");
                app.setMidiImportMapping({});
                check(!app.midiImportDraft_->mapping && app.midiImportDraft_->tuning->keyboardMapping->referenceHz!=432.,
                      "clearing external mapping lost embedded mapping");
                key(Key::Escape);
            }
        }else key(Key::Escape);
        id="playlist-midi2-drop";
        auto score=original;
        score.patterns.front().notes={{newId(),Beat(1,2),Beat(1),Pitch::relative(25.),.7,score.channels.front().id}};
        const auto clipPath=session/"Drag.midi2";
        exportProject(score,base,clipPath);
        app.showPlaylist();idle(3);
        drop(clipPath,gridPoint(4));key(Key::Enter);
        const auto &notes=app.document_.patterns.back().notes;
        check(!app.midiImportDraft_ && notes.size()==1 && notes.front().start==Beat(1,2) &&
              std::abs(notes.front().pitch.value*1200.-25.)<.1,"MIDI 2.0 drop lost pitch or timing");
        if(fixture.empty()){
            key(Key::Z,gui::ModCtrl);
            id="testament-example";
            named("FILE");hover(center(label("Example songs")));idle(3);
            const auto first=label(examples::demo),second=label(examples::testament);
            const auto third=label(examples::overclocked),fourth=label(examples::bach);
            check(!first.empty() && !second.empty() && first.y<second.y && second.y-first.y<32,
                  "False Testament missing below example.cwv");
            check(!third.empty() && !fourth.empty() && second.y<third.y && third.y-second.y<32 && third.y<fourth.y,
                  "Overclocked Reason missing directly below False Testament");
            picture("examples-menu");
            named(examples::testament);cleanPrompt();
            checkSounds(doc,0,false);
            check(doc.bpm==180 && doc.clips.size()==53 && doc.loopStart==Beat(34) && doc.loopEnd==Beat(258),
                  "missing FL arrangement or loop points");
            app.showPlaylist();idle(3);picture("testament-open");
            key(Key::Space);playSome();key(Key::Space);
            id="overclocked-example";
            named("FILE");hover(center(label("Example songs")));idle(3);
            named(examples::overclocked);cleanPrompt();
            check(!app.patternTransport_ && doc.channels.size()==20 && doc.bpm==170 &&
                  doc.loopRange && app.loop_ && doc.loopStart==Beat(32) && doc.loopEnd==Beat(464),
                  "wrong Overclocked Reason arrangement or loop points");
            for(const auto &channel:doc.channels){
                check(channel.kind=="raster" && channel.asset.empty(),"Overclocked Reason needs an external instrument");
                const auto settings=readRasterSettings(channel.pluginState);
                check(settings.internalRate==22050 && settings.bits==16,"wrong Overclocked Reason RasterTone format");
            }
            std::size_t totalNotes=0,fades=0;
            for(const auto &p:doc.patterns)for(const auto &note:p.notes){
                ++totalNotes;
                if(!note.volumeCurve.empty() && note.volumeCurve.front().value==1. &&
                   note.volumeCurve.back().value==0. && note.volumeCurve.back().at==note.duration)++fades;
            }
            check(totalNotes==13235 && fades==7,"Overclocked Reason lost MIDI notes or ending fades");
            idle(3);picture("overclocked-open");
            key(Key::Space);playSome();
            check(app.engine_.loopEnabled() && app.playbackBeat()<doc.loopStart.value(),
                  "Overclocked Reason skipped the intro or disabled looping");
            key(Key::Space);
        }
        return 0;
    }
    int playbackEditing(){
        using Clock=std::chrono::steady_clock;
        std::ofstream times(out/"timings.tsv");
        idle(3);
        const auto open=[&](const char *file){
            named("FILE");hover(center(label("Example songs")));idle(3);named(file);cleanPrompt();
            app.showPlaylist();idle(3);
        };
        auto &doc=app.document_;
        auto &engine=app.engine_;
        const auto state=[&](const char *stage){
            times<<stage<<'\t'<<app.playbackBeat()<<'\t'<<app.playing_<<'\t'<<app.loop_<<'\t'<<engine.loopEnabled()
                 <<'\t'<<doc.loopRange<<'\t'<<doc.loopStart.value()<<'\t'<<doc.loopEnd.value()<<'\t'<<app.status_<<std::endl;
        };
        id="bgm-editing";
        open(examples::testament);
        check(doc.loopRange && doc.loopStart==Beat(34) && doc.loopEnd==Beat(258),"missing BGM loop");
        state("open");
        app.setPlaybackCursor(257);
        key(Key::Space);audio(105);idle();
        state("opening wrap");
        check(app.playing_ && app.loop_ && engine.loopEnabled() && app.playbackBeat()>=34 && app.playbackBeat()<37,
              "saved BGM loop inactive on open");
        if(app.playing_)key(Key::Space);
        app.setPlaybackCursor(251);
        key(Key::Space);playSome();
        state("play");
        named("Piano Lead 09");
        state("picker");
        key(Key::F7);idle(3);
        check(app.rollWin_.open,"did not enter pattern");
        state("roll");
        key(Key::F5);idle(3);
        const auto grid=app.playlistDropRect_;
        const auto clip=Vec{grid.x+(240.f-app.playlistFirstBeat_)*app.playlistBeatWidth_,grid.y+app.playlistRowHeight_*1.5f};
        click(clip);click(clip,0,2);
        state("clip");
        check(app.rollWin_.open && app.channelIndex_==1,"did not open second track");
        key(Key::F5);idle(3);
        peak=0;audio(460);idle();
        state("editing wrap");
        check(app.playing_ && app.playbackBeat()>=34 && app.playbackBeat()<41 && app.loop_ && engine.loopEnabled() && peak>.0001f,
              "browsing patterns broke the BGM loop");
        app.setPlaybackCursor(251);idle(2);
        const Vec top{grid.x+(251.f-app.playlistFirstBeat_)*app.playlistBeatWidth_,grid.y+4};
        click(top);click(top,0,2);
        state("header double");
        check(app.playing_ && app.loop_ && doc.loopRange && engine.loopEnabled() &&
              app.rollWin_.open && app.channelIndex_==0,"opening the first clip cancelled the loop");
        key(Key::F5);idle(3);audio(460);idle();
        check(app.playing_ && app.playbackBeat()>=34 && app.playbackBeat()<41,"first track failed to loop");
        key(Key::Space);
        app.toggleLoop();
        named("Piano Lead 09");
        check(!app.loop_ && !engine.loopEnabled() && doc.loopRange,"pattern picker overrode explicit loop disable");
        app.toggleLoop();
        const Vec ruler{grid.x+(251.f-app.playlistFirstBeat_)*app.playlistBeatWidth_,grid.y-25};
        click(ruler);click(ruler,0,2);
        check(!doc.loopRange && !app.loop_ && !engine.loopEnabled(),"ruler double click no longer clears the loop");
        app.commitPlaylistLoopRange({Beat(34),Beat(258)});
        check(engine.loopEnabled(),"selecting a range did not restore looping");
        id="edit-restart";
        open(examples::demo);
        state("example");
        check(!app.loop_ && !engine.loopEnabled() && !doc.loopRange,"previous project's loop switch leaked");
        app.setPlaybackCursor(8);
        key(Key::Space);playSome();
        app.showPianoRoll();idle(4);
        std::vector<const IInstrument *> owners;
        for(std::size_t i=0;i<doc.channels.size();++i)owners.push_back(engine.instrument(i));
        const auto checkRestart=[&]{
            check(app.playing_ && app.preparedDocument_ && app.preparedDocument_->patterns==doc.patterns,
                  "restart missed a note edit");
            check(engine.loopEnabled()==doc.loopRange,"restart lost loop state");
            for(std::size_t i=0;i<owners.size();++i)
                check(owners[i] && owners[i]==engine.instrument(i),"restart reloaded a SoundFont receiver");
            check(bool(engine.playbackCompileContext().noteSnapshot),"missing reusable reference automation events");
        };
        auto timed=[&](auto action){
            const auto start=Clock::now();
            action();
            return std::chrono::duration<double,std::milli>(Clock::now()-start).count();
        };
        constexpr const char *modes[]={"playing","live","paused","stopped","late seek","loop","live past"};
        constexpr const char *edits[]={"add","move","delete"};
        times<<"mode\tedit\teditMs\tliveMs\tstopMs\tplayMs"<<std::endl;
        for(std::size_t scenario=0;scenario<std::size(modes);++scenario){
            if(scenario==4 || scenario==6)app.setPlaybackCursor(94);
            if(scenario==5){
                // Release the range while playing. Interrupt the worker first,
                // then a queued but not yet adopted range. Both restarts must
                // use the requested range without loading the banks again.
                app.commitPlaylistLoopRange({Beat(12),Beat(124)});
                check(bool(app.loopRangeActivation_),"range was not armed");
                app.stop();
                check(app.loop_ && engine.loopEnabled(),"stop cancelled the pending range");
                app.play();audio(8);idle();checkRestart();
                app.toggleLoop();
                app.commitPlaylistLoopRange({Beat(10),Beat(122)});
                const auto until=Clock::now()+5s;
                while(!engine.hasUnappliedPlaybackUpdate() && Clock::now()<until){
                    app.pollPlaybackCompilation();
                    std::this_thread::sleep_for(1ms);
                }
                check(engine.hasUnappliedPlaybackUpdate() && app.pendingSourceReplay_,"missing queued range");
                app.toggleToolbarPlayback();
                app.toggleTransport();
                check(app.preparedDocument_ && app.loop_ && engine.loopEnabled(),"pause discarded a queued loop");
                app.play();audio(8);idle();checkRestart();
                const auto editTime=timed([&]{
                    app.commitPlaylistLoopRange({Beat(8),Beat(120)});
                    waitFor([&]{return !app.playbackCompileTicket_ && !engine.playbackUpdatePending() &&
                        !app.pendingSourceReplay_;},"live loop edit pending",10);
                });
                times<<"live range ms\t"<<editTime<<std::endl;
                check(app.preparedDocument_ && app.preparedDocument_->loopStart==Beat(8) &&
                    app.preparedDocument_->loopEnd==Beat(120),"wrong loop after a live edit");
                checkRestart();
            }
            for(int verb=0;verb<3;++verb){
                if(scenario==2)app.toggleToolbarPlayback();
                if(scenario==3)app.toggleTransport();
                auto before=doc;
                auto &part=doc.patterns.front();
                if(!verb)part.notes.push_back({newId(),Beat(18),Beat(1),{PitchBinding::AbsoluteHz,445.25},.72,doc.channels.front().id});
                else if(verb==1)part.notes.back().start=Beat(20);
                else part.notes.pop_back();
                const double edit=timed([&]{app.changed(std::move(before),true);});
                double live=0;
                if(scenario==1 || scenario==6){
                    live=timed([&]{waitFor([&]{return !app.playbackCompileTicket_ && !engine.playbackUpdatePending() &&
                        !app.pendingSourceReplay_;},"live edit pending",10);});
                    checkRestart();
                }
                if(scenario==0 || scenario>=4)idle(1);
                const auto stop=timed([&]{if(app.playing_ || (app.paused_ && app.toolbarPaused_))app.toggleTransport();});
                const auto gen=engine.playbackGeneration();
                const auto play=timed([&]{app.toggleTransport();});
                times<<modes[scenario]<<'\t'<<edits[verb]<<'\t'<<edit<<'\t'<<live<<'\t'<<stop<<'\t'<<play<<std::endl;
                check(engine.playbackGeneration()==gen,"restart rebuilt a prepared engine");
                checkRestart();
                audio(8);idle();
            }
        }
        // Hold back the audio callback. Stop can arrive after a worker
        // publishes a future edit but before that first callback (or just
        // after adoption and before the next UI tick).
        app.setPlaybackCursor(8);
        for(int timing=0;timing<3;++timing){
            auto before=doc;
            auto &notes=doc.patterns.front().notes;
            if(timing==0)notes.push_back({newId(),Beat(32),Beat(1),Pitch::relative(37.),.6,doc.channels.front().id});
            if(timing==1)notes.back().start=Beat(34);
            if(timing==2)notes.pop_back();
            app.changed(std::move(before),true);
            const auto until=Clock::now()+5s;
            while(!engine.hasUnappliedPlaybackUpdate() && Clock::now()<until){
                app.pollPlaybackCompilation();
                std::this_thread::sleep_for(1ms);
            }
            check(engine.hasUnappliedPlaybackUpdate() && app.pendingSourceReplay_,"missing queued note edit");
            if(timing==1)audio(1);
            if(timing==2)app.toggleToolbarPlayback();
            app.toggleTransport();
            check(!app.playing_ && app.preparedDocument_,"cancelled edit discarded loaded instruments");
            check((app.preparedDocument_->patterns==doc.patterns)==(timing==1),"stop used the wrong side of a queued edit");
            const auto timeMs=timed([&]{app.toggleTransport();});
            times<<"queued edit "<<timing<<" playMs\t"<<timeMs<<std::endl;
            checkRestart();
            audio(8);idle();
        }
        app.stop();
        app.setPlaybackCursor(16);
        app.rollTool_=AppShell::RollTool::Draw;
        app.rollPitchLinkMode_=app.rollSlideMode_=false;
        app.beatWidth_=100;
        app.firstBeat_=16;idle(4);
        const auto piano=app.rollGridRect_;
        const auto start=Vec{piano.x+225,piano.y+12};
        const auto dest=Vec{start.x+100,start.y+24};
        const auto count=doc.patterns.front().notes.size();
        key(Key::Space);playSome();
        const auto space=[&](const char *verb){
            if(app.playing_)key(Key::Space);
            const auto delay=timed([&]{key(Key::Space);});
            times<<verb<<" spaceMs\t"<<delay<<std::endl;
            checkRestart();
        };
        click(start);check(doc.patterns.front().notes.size()==count+1,"roll did not add note");
        space("add");
        app.toggleToolbarPlayback();
        const auto beforeDrag=doc.patterns.front().notes;
        drag(start,dest);
        check(doc.patterns.front().notes.size()==count+1 && doc.patterns.front().notes!=beforeDrag,"roll did not move note");
        space("move");
        click({dest.x+32,dest.y+32},1);check(doc.patterns.front().notes.size()==count,"roll did not delete note");
        space("delete");
        app.setPlaybackCursor(119.5);idle();
        for(int edit=0;edit<4;++edit){
            auto before=doc;
            auto &notes=doc.patterns.front().notes;
            if(edit==0)notes.push_back({newId(),Beat(18),Beat(1),Pitch::relative(95.),.6,doc.channels.front().id});
            if(edit==1)notes.back().start=Beat(103);
            if(edit==2)notes.back().pitch=Pitch::relative(127.5);
            if(edit==3)notes.push_back({newId(),Beat(9),Beat(1,2),Pitch::relative(25.),.4,doc.channels.front().id});
            app.changed(std::move(before),true);
        }
        space("rapid edits");
        peak=0;audio(90);idle();
        state("rapid edits wrap");
        check(app.playing_ && engine.loopEnabled() && app.playbackBeat()>=8 && app.playbackBeat()<12 && peak>.0001f,
              "rapid edits broke playback at the loop boundary");

        // Mixer controls must not rebuild the A4 sweep. A note transaction
        // touching the same fader must still be published and heard.
        auto levelEdit=doc;
        doc.mixer.at(1).gain*=.83;
        doc.mixer.at(1).pan=.24;
        doc.channels.at(1).muted=true;
        app.changed(std::move(levelEdit),true);
        check(app.playing_ && !app.playbackCompileTicket_ && !engine.playbackUpdatePending() &&
              app.preparedDocument_ && *app.preparedDocument_==doc,"pure mix edit rescheduled the song");
        auto mixedEdit=doc;
        doc.channels.at(1).muted=false;
        doc.mixer.at(1).pan=-.1;
        doc.patterns.front().notes.push_back({newId(),Beat(19),Beat(1),Pitch::relative(55.),.6,doc.channels.front().id});
        app.changed(std::move(mixedEdit),true);
        check(app.playbackCompileTicket_ && app.preparedDocument_ && app.preparedDocument_->patterns!=doc.patterns,
              "mix edit swallowed a simultaneous note change");
        waitFor([&]{return !app.playbackCompileTicket_ && !engine.playbackUpdatePending() &&
            !app.pendingSourceReplay_;},"combined mix and note edit pending",10);
        checkRestart();
        app.stop();
        return 0;
    }
    int timelineZoom(){
        idle(3);
        id="playhead-clock";
        for(unsigned block:{480u,1024u}){
            MidiRecordingClock clock;
            PlaybackCursorSnapshot cursor;
            cursor.mode=PlaybackCursorMode::Playing;
            cursor.sampleRate=48000;
            cursor.callbackFrames=block;
            constexpr std::uint64_t start=1000000000;
            // Submit two buffers in a burst. The UI must follow the sample
            // window under the paint timestamp, including the earlier block.
            for(unsigned i=0;i<2;++i){
                const auto at=start+std::uint64_t(i)*block*1000000000/48000;
                clock.publish(i*block,block,48000,at,block*1000000000ull/48000,1e9/48000);
            }
            cursor.frame=block*2;
            for(unsigned sample=0;sample<cursor.frame;sample+=37)
                check(playheadFrame(cursor,clock.frameAt(start+sample*1000000000ull/48000))==sample,
                      "playhead skipped or repeated a device time");
            check(playheadFrame(cursor,-1)==cursor.frame && playheadFrame(cursor,cursor.frame+16)==cursor.frame,
                  "playhead ran into a gap or past rendered audio");
            cursor.loop=true;cursor.loopStart=1000;cursor.loopEnd=2000;
            cursor.transportIteration=1000;cursor.frame=1030;
            check(playheadFrame(cursor,1999)==1999 && playheadFrame(cursor,2000)==1000 &&
                  playheadFrame(cursor,2011)==1011,"playhead jumped early at a loop");
            cursor.mode=PlaybackCursorMode::Stopped;
            check(playheadFrame(cursor,1999)==1030,"stopped cursor drifted");
        }
        id="installed-examples";
        for(const auto file:examples::songs){
            const auto project=loadProject(base/"example"/file);
            for(const auto &channel:project.channels)if(!channel.asset.empty()){
                const auto asset=pathFromUtf8(channel.asset);
                check(asset.is_relative() && fs::exists(base/asset),"missing or absolute example instrument");
            }
        }
        named("FILE");hover(center(label("Example songs")));idle(3);
        const auto liszt=label(examples::liszt),bee=label(examples::bumblebee);
        check(!liszt.empty() && !bee.empty() && bee.y>liszt.y && bee.y-liszt.y<32,"expected Bumblebee right below Liszt");
        picture("example-order");
        named(examples::liszt);cleanPrompt();
        app.showPlaylist();idle(3);
        const auto checkPlayhead=[&](bool roll) {
            id=roll?"roll-playhead":"playlist-playhead";
            auto &scale=roll?app.beatWidth_:app.playlistBeatWidth_;
            auto &first=roll?app.firstBeat_:app.playlistFirstBeat_;
            const auto savedScale=scale,savedFirst=first;
            app.setPlaybackCursor(12);
            scale=36;
            // Pan a bar across a pixel. The triangle tip, ruler tick and
            // idle line must share its center even at fractional offsets.
            for(float offset:{216.f,216.25f,216.5f,216.875f}){
                first=12.f-offset/scale;
                idle();
                const auto grid=roll?app.rollGridRect_:app.playlistDropRect_;
                const float centerX=std::floor(grid.x+(12.f-first)*scale)+.5f;
                bool tick=false,tip=false,line=false;
                for(const auto *layer:ui.drawOrder())for(const auto &cmd:layer->commands()){
                    if(cmd.type==gui::DrawCmd::Triangle && cmd.c0==ui.theme().playhead){
                        const auto p=layer->points()[cmd.offset+2];
                        if(std::abs(p.y-grid.y+2)<.01f && p.x==centerX)tip=true;
                    }
                    if(cmd.type!=gui::DrawCmd::Fill || cmd.rect.w!=1.f || cmd.rect.cx()!=centerX)continue;
                    if(cmd.c0==ui.theme().rulerText && std::abs(cmd.rect.bottom()-grid.y)<.01f)tick=true;
                    if(cmd.c0==(roll?gui::withAlpha(ui.theme().playhead,.55f):ui.theme().playhead) &&
                       cmd.rect.y==grid.y && cmd.rect.h==grid.h)line=true;
                }
                check(tick && tip && line,"playhead triangle, ruler and vertical line are not centered");
            }
            picture(id);
            const auto mode=app.playbackScroll_;
            app.playbackScroll_=AppShell::PlaybackScroll::Continuous;
            const auto grid=roll?app.rollGridRect_:app.playlistDropRect_;
            const float anchor=104.f/grid.w;
            for(int i=0;i<120;++i) {
                const auto x=app.followPlaybackCursor(first,grid,437.3f,61.47+i*.03141,anchor);
                check(x && *x==grid.x+104.f,"continuous follow moved the on-screen pointer");
            }
            app.playbackScroll_=mode;
            scale=savedScale;first=savedFirst;
            app.setPlaybackCursor(0);idle();
        };
        checkPlayhead(false);
        // Pan the actual Liszt tempo labels past both edges. Several points
        // have the same BPM, so identify the draw command by its origin too.
        const auto checkRulerEdges=[&](bool roll,int beat,const char *text,float zoom,bool tempo) {
            auto &scale=roll?app.beatWidth_:app.playlistBeatWidth_;
            auto &first=roll?app.firstBeat_:app.playlistFirstBeat_;
            scale=zoom;idle();
            const auto grid=roll?app.rollGridRect_:app.playlistDropRect_;
            const auto scroll=[&](float offset)->Rect {
                first=beat+(4.f-offset)/scale;
                idle();
                for(const auto *layer:ui.drawOrder())for(const auto &cmd:layer->commands()) {
                    if(cmd.type!=gui::DrawCmd::Text || cmd.c0!=(tempo?ui.theme().marker:ui.theme().rulerText) ||
                       std::abs(cmd.rect.x-grid.x-offset)>.1f ||
                       std::string_view(layer->textData()).substr(cmd.offset,cmd.count)!=text)continue;
                    return cmd.rect.intersect(cmd.clip);
                }
                return {};
            };
            const auto full=scroll(8);
            check(full.w>6,"missing reference ruler number");
            for(float offset:{1.f,0.f,-1.f,-full.w*.5f,2-full.w,-full.w-1,-3.f,1.f,
                              grid.w-full.w,grid.w-4,grid.w-1,grid.w+1,grid.w-3}){
                const auto expected=Rect{grid.x+offset,full.y,full.w,full.h}.intersect({grid.x,full.y,grid.w,full.h});
                const auto visible=scroll(offset);
                check(expected.empty()?visible.empty():!visible.empty() &&
                      std::abs(visible.x-expected.x)<.1f && std::abs(visible.w-expected.w)<.1f,
                      "ruler number vanished, shifted or escaped its clip");
            }
            scroll(-3);
            picture(id);
        };
        id="tempo-left-edge";
        checkRulerEdges(false,13,"45",96,true);
        id="tempo-left-edge-late";
        checkRulerEdges(false,151,"43",36,true);
        id="tempo-dense-edge";
        checkRulerEdges(false,144,"36",6,true);
        id="arrangement-bar-left-edge";
        checkRulerEdges(false,160,"81",6,false);
        // Approach the same right edge in both directions, including the
        // closely spaced Strepitoso / Arpeggiando flags in the Liszt example.
        const auto rightEdge=[&](std::string scenario,const std::string &text,float beat,bool roll,
                                 std::string_view hitId={},float pixelsPerBeat=32){
            id=std::move(scenario);
            auto &zoom=roll?app.beatWidth_:app.playlistBeatWidth_;
            auto &first=roll?app.firstBeat_:app.playlistFirstBeat_;
            zoom=pixelsPerBeat;idle();
            const auto grid=roll?app.rollGridRect_:app.playlistDropRect_;
            const auto scroll=[&](int inset){
                first=beat-(grid.w-inset)/zoom;
                idle();
                return label(text.c_str());
            };
            // Leave room for the localized scope and a shifted adjacent flag.
            constexpr int referenceInset=360;
            const auto full=scroll(referenceInset);
            check(full.w>48 && full.right()<grid.right(),"missing reference label");
            for(int inset:{-4,1,5,12,26,46,88,164,238,300,334,238,96,36,16,4,0,-2}){
                const auto visible=scroll(inset);
                const float left=full.x+referenceInset-inset;
                const float expected=std::clamp(grid.right()-left,0.f,full.w);
                check(std::abs(visible.w-expected)<1.f &&
                      (visible.empty() || (std::abs(visible.x-left)<1.f && visible.right()<=grid.right())),
                      "right edge moved or revealed an entire flag");
            }
            const auto partial=scroll(int(std::round(referenceInset+full.x-grid.right()+32)));
            check(std::abs(partial.w-32)<1.f,"missing partially visible marker");
            picture(id);
            if(!hitId.empty()){
                click(center(partial),1);
                check(ui.popupOpen() && app.rulerMarkerMenuTarget_ && app.rulerMarkerMenuTarget_->hitId==hitId,
                      "right click missed the visible part of the marker");
                key(Key::Escape);hover({0,0});
            }
        };
        const auto section=std::ranges::find(app.document_.markers,Beat(56),&Marker::at);
        check(section!=app.document_.markers.end(),"missing Liszt section");
        const auto mark=section->label;
        rightEdge("arrangement-right-edge",mark,56,false,section->id,15);
        const auto saved=app.document_.markers;
        auto &clip=app.document_.clips.front();
        app.document_.markers.push_back({.id=newId(),.type="meter",.at=Beat(68),.numerator=2,.denominator=4,
                                         .patternId=clip.patternId,.channelId=app.document_.channels.front().id});
        app.document_.markers.push_back({.id=newId(),.type="section",.label="Local phrase",.at=Beat(68),
                                         .patternId=clip.patternId,.channelId=app.document_.channels.front().id});
        rightEdge("clip-right-edge","Local phrase",68,false);
        const auto originalClip=clip;
        clip.repeat=true;clip.loopLength=Beat(72);
        rightEdge("repeat-right-edge","Local phrase",140,false);
        clip=originalClip;
        // Keep the identically named clip flag out of the draw lists behind the roll.
        app.playlistFirstBeat_=0;
        app.showPianoRoll();idle(3);
        checkPlayhead(true);
        id="pattern-bar-left-edge";
        checkRulerEdges(true,160,"81",6,false);
        rightEdge("pattern-right-edge","Local phrase",68,true,app.document_.markers.back().id);
        rightEdge("inherited-right-edge",std::string(app.L("Arrangement"))+" / "+mark,56,true);
        app.document_.markers=saved;
        app.rollWin_.open=false;
        named("FILE");hover(center(label("Example songs")));idle(3);
        named(examples::bumblebee);cleanPrompt();
        check(app.document_.edo==22 && app.document_.patterns.front().notes.size()==1320,"wrong 22 EDO project");
        key(Key::Space);playSome();key(Key::Space);

        const auto wheel=[&](Vec p,float amount){
            hover(p);
            gui::Input in;in.mouse=p;in.mods=gui::ModCtrl;in.wheel.y=amount;
            trace(amount>0?"zoom-in":"zoom-out",p);frame(in);idle(2);
        };
        const auto limits=[&](std::string target,Vec p,auto get,float lo,float hi){
            id=target;
            wheel(p,-100);check(get()==lo,"minimum time zoom");
            picture(id+"-overview");
            wheel(p,100);check(get()==hi,"maximum time zoom");
            wheel(p,-100);check(get()==lo,"minimum after maximum");
        };
        const auto before=app.document_;
        app.showPianoRoll();idle(3);
        const auto low=app.lowMidi_,high=app.highMidi_;
        limits("piano",center(app.rollGridRect_),[&]{return app.beatWidth_;},1.5f,3200);
        check(low==app.lowMidi_ && high==app.highMidi_ && before==app.document_,"roll zoom changed pitches or notes");
        id="roll-marker-edge";
        app.document_.markers={{.id=newId(),.type="meter",.at=Beat{},.numerator=2,.denominator=4},
                               {.id=newId(),.type="section",.label="Andante quasi Allegretto",.at=Beat{}}};
        app.beatWidth_=96;app.firstBeat_=0;idle();
        const auto inherited=std::string(app.L("Arrangement"))+" / Andante quasi Allegretto";
        const auto full=label(inherited.c_str());
        check(!full.empty(),"missing inherited marker");
        for(int pixels:{12,38,86,120,150}){
            app.firstBeat_=float(pixels)/app.beatWidth_;
            idle();
            const auto tail=label(inherited.c_str());
            check(!tail.empty() && tail.x>=app.rollGridRect_.x &&
                  std::abs(tail.right()-full.right()+pixels)<1.1f,"inherited marker stuck or disappeared");
        }
        picture("roll-marker-left-edge");
        app.document_.markers=before.markers;
        app.rollWin_.open=false;
        named("FILE");hover(center(label("Example songs")));idle(3);named(examples::testament);cleanPrompt();
        app.showPlaylist();idle(3);
        const auto trackHeight=app.playlistRowHeight_;
        const auto timeWidth=[&]{return app.playlistBeatWidth_;};
        const auto at=center(app.playlistDropRect_);
        limits("playlist",at,timeWidth,1,1440);
        check(trackHeight==app.playlistRowHeight_,"horizontal zoom changed track heights");
        app.playlistBeatWidth_=4;app.playlistFirstBeat_=0;idle();picture("playlist-four");
        app.document_.tempo={{newId(),Beat{},120,true},{newId(),Beat{8},144,false}};
        app.document_.automation.push_back({newId(),app.document_.channels.front().id,"gainDb",true,false,
                                            {{newId(),Beat{},0.},{newId(),Beat{4},-12.}}});
        const auto withCurves=app.document_;
        const auto dock=[&](int parameter){
            app.openAutomationEditor(parameter);idle(3);
            const auto grid=app.playlistDropRect_;
            return Vec{grid.cx(),grid.bottom()+110};
        };
        limits("volume",dock(0),timeWidth,1,1440);
        limits("tempo",dock(6),timeWidth,1,1440);
        app.tempoOpen_=true;ui.bringToFront("tempo");idle(3);
        limits("floating-tempo",center(app.dialogRect("tempo",660,370)),
               [&]{return app.floatingTempoGraphView_.beatWidth.value_or(0.f);},1,1440);
        check(timeWidth()==1 && app.document_==withCurves,"tempo zoom changed arrangement or automation");
        app.tempoOpen_=false;idle();
        id="preview";
        app.scorePreviewSettings_.style=1;
        app.openScorePreview();previewReady();
        for(int k=0;k<5;++k)wheel({width*.5f,height*.5f},-8);
        check(app.scorePreviewSettings_.spanSeconds==192,"preview overview");
        for(int k=0;k<8;++k)wheel({width*.5f,height*.5f},8);
        check(app.scorePreviewSettings_.spanSeconds==.125,"preview detail");
        app.scorePreviewOpen_=false;idle();
        id="short-bars";
        Marker fast;
        fast.type="meter";fast.id=newId();fast.numerator=1;fast.denominator=64;
        auto normal=fast;normal.id=newId();normal.at=Beat(400);normal.numerator=4;normal.denominator=4;
        app.document_.markers={fast,normal};
        app.playlistFirstBeat_=0;app.automationVisible_=false;
        app.showPlaylist();idle(3);
        picture("short-bars");
        check(!label("6401").empty(),"ruler stopped early or skipped the meter change");
        id="tap-tempo";
        if(std::ranges::find(app.themePacks_,"skeuomorphism",&ThemePack::id)!=app.themePacks_.end())
            app.setUiTheme("skeuomorphism",false);
        app.tapTempoMeter_=5; // 6/8
        app.showPanel("tap-tempo",app.tapTempoOpen_);idle(3);
        const auto tap=label("Tap beat");
        check(!tap.empty(),"missing tap tempo target");
        const auto pad=[&] {
            for(const auto *list:ui.drawOrder())for(const auto &cmd:list->commands())
                if(cmd.type==gui::DrawCmd::Gradient && cmd.rect.h==124 && cmd.rect.contains(center(tap)))
                    return cmd.rect;
            return Rect{};
        };
        const auto background=pad();
        check(!background.empty(),"tap pad must have a square background");
        gui::Input press;press.mouse=center(tap);
        frame(press);
        check(pad()==background,"tap tempo hover changed the pad");
        press.buttons[0]=true;press.presses[0]=1;frame(press);
        check(pad()==background,"tap tempo press changed the pad");
        picture("tap-tempo-pressed");
        gui::Input release;release.mouse=center(tap);release.releases[0]=1;frame(release);
        check(pad()==background,"tap tempo release changed the pad");
        for(int i=0;i<2;++i) {
            idle(13);frame(press);frame(release);
        }
        frame({});
        check(pad()==background && app.tempoTaps_.size()==3 && std::abs(app.tappedBpm_-120.)<.001,
              "tap tempo geometry or 6/8 timing changed");
        picture("tap-tempo-released");
        return 0;
    }
    // Opt-in hardware regression. Observe and silence only this test's output,
    // never the user's system audio. Drive the real buttons across GUI ticks.
    int intervalAuditionDevice(){
        cleanPrompt();
        check(app.device_ && !app.device_->duplex() && !app.device_->running(),"idle playback device required");
        auto &device=*app.device_;
        const auto rate=unsigned(device.sampleRate());
        deviceProbe=std::make_unique<DeviceProbe>(deviceStart,app.engine_,rate);
        deviceProbe->mute=true;
        device.attachObserver(deviceProbe.get(),MiniaudioBackend::ObserverScope::PcmOnly);
        auto &marker=app.markerDraft_.emplace();
        marker.value.type="scale";
        marker.value.scaleGrid=PatternPitchGrid{.edo=12};
        app.openMappingPage(marker,*marker.value.scaleGrid);
        marker.mappingPage->rtt=std::make_shared<RttEditor>(rtt::pure());
        idle(4);
        const auto hold=[&](int ms){
            const auto end=DeviceClock::now()+std::chrono::milliseconds(ms);
            do {idle(1);} while(DeviceClock::now()<end);
        };
        named("Audition draft");
        hold(1500);
        check(device.running() && !label("Stop preview").empty(),"idle tempo panel cut off the draft");
        waitFor([&]{return !device.running();},"interval device not released",5);
        const auto &capture=*deviceProbe;
        std::ofstream report(out/"audition.tsv");
        report<<"rate\t"<<rate<<'\n';
        const auto verifyDuration=[&](const char *name,std::size_t start) {
            // Read samples only after the playback callback has stopped.
            check(!device.running() && !capture.overflow,"invalid interval capture");
            std::size_t first=capture.filled,last=0,previous=0;
            for(auto i=start;i<capture.filled;i+=2)if(std::abs(capture.samples[i])>.001f) {
                if(previous)check(i-previous<rate*.1,"silence in the middle of an interval");
                first=std::min(first,i);
                previous=last=i;
            }
            check(last>first,"silent interval preview");
            const auto duration=double(last-first)/(2*rate);
            report<<name<<"\t"<<duration<<'\n';
            check(duration>3.97 && duration<4.04,"truncated preview on device");
        };
        verifyDuration("RTT",0);
        named("Audition draft");hold(170);named("Original");hold(170);
        check(device.running() && app.intervalSource_==AppShell::IntervalSource::Original,"A/B switch stopped device");
        named("Stop preview");hold(150);
        check(!device.running(),"stop preview left output running");
        named("Audition draft");named("Cancel");hold(150);
        check(!device.running() && !marker.mappingPage->rtt,"cancel left a draft sounding");
        app.markerDraft_.reset();idle(3);
        {
            auto &pattern=app.document_.patterns.at(app.patternIndex_);
            auto &channel=app.document_.channels.at(app.channelIndex_);
            Note root{.id=newId(),.pitch={PitchBinding::AbsoluteHz,220.,{}},.channelId=channel.id};
            pattern.notes.push_back(root);
            pattern.fjs.enabled=true;
            const auto original=app.document_;
            Note cell{.start=Beat(1),.pitch={PitchBinding::AbsoluteHz,330.,{}},.channelId=channel.id};
            app.beginFjsLink(pattern,root.id,cell,true,{});idle(3);
            key(Key::Down);
            check(!device.running(),"moving through compact FJS choices sounded a note");
            named("Advanced");idle(3);key(Key::Down);
            check(!device.running(),"moving through advanced FJS choices sounded a note");
            const auto start=capture.filled;
            named("Audition draft");hold(1500);
            check(device.running() && !label("Stop preview").empty(),"FJS draft stopped prematurely");
            waitFor([&]{return !device.running();},"FJS preview device not released",5);
            verifyDuration("FJS",start);
            named("Audition draft");key(Key::Escape);hold(150);
            check(!device.running() && !app.fjsDraft_ && app.document_==original,"FJS cancel changed the pattern or kept sounding");
            pattern.notes.pop_back();pattern.fjs.enabled=false;
        }
        app.play();hold(150);
        check(app.playing_ && device.running(),"transport failed to start");
        const auto position=app.engine_.position();
        app.auditionInterval(220.,330.);hold(180);app.releaseIntervalAudition();hold(160);
        check(device.running() && app.playing_ && app.engine_.position()>position,"releasing preview stopped transport");
        app.stop();
        return 0;
    }
    int run(){
        if(const char *profile=SDL_getenv("CENTWEAVE_TEST_GUIDE_VIEW")){
            const std::string_view view(profile);
            if(view=="compact"){displayScale=1.5f;surface.resize(1920,1080);}
            else if(view=="hidpi"){displayScale=2.5f;surface.resize(3840,2160);}
            else if(view=="laptop"){displayScale=1.25f;surface.resize(1366,768);}
            else if(view=="minimum")surface.resize(800,500);
            else if(!view.empty())throw std::runtime_error("Unknown guide test viewport");
        }
        idle(3);
        firstSession();
        firstLoop();
        transport();
        rack();
        patterns();
        playlist();
        markers();
        scales();
        links();
        automation();
        mixer();
        samples();
        recording();
        score();
        analysis();
        files();
        check(completed==110,"incomplete traversal");
        check(!missingPointers,std::to_string(missingPointers)+" missing or misaligned guide arrows, see actions.tsv");
        return 0;
    }
};
int runIntervalAuditionDevice(const fs::path &base,const fs::path &output,Language language) {
    fs::create_directories(output);
    return std::make_unique<GuideWalkthrough>(base,fs::absolute(output),language,true)->intervalAuditionDevice();
}
int runDevicePlaybackEditing(const fs::path &base,const fs::path &output,Language language) {
    fs::create_directories(output);
    return std::make_unique<GuideWalkthrough>(base,fs::absolute(output),language,true)->devicePlaybackEditing();
}
int runPlaybackEditing(const fs::path &base,const fs::path &output,Language language) {
    fs::create_directories(output);
    return std::make_unique<GuideWalkthrough>(base,fs::absolute(output),language)->playbackEditing();
}
int runTimelineZoom(const fs::path &base,const fs::path &output,Language language) {
    fs::create_directories(output);
    return std::make_unique<GuideWalkthrough>(base,fs::absolute(output),language)->timelineZoom();
}
int runSoundFontDrop(const fs::path &base,const fs::path &output,Language language,const fs::path &fixture) {
    fs::create_directories(output);
    return std::make_unique<GuideWalkthrough>(base,fs::absolute(output),language)->soundFontDrop(fixture);
}
int runMidiDrops(const fs::path &base,const fs::path &output,Language language,const fs::path &fixture) {
    fs::create_directories(output);
    return std::make_unique<GuideWalkthrough>(base,fs::absolute(output),language)->midiDrops(fixture);
}
int runGuideWalkthrough(const fs::path &base,const fs::path &output,Language language) {
    fs::create_directories(output);
    return std::make_unique<GuideWalkthrough>(base,fs::absolute(output),language)->run();
}
} // namespace cw
