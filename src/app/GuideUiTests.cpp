// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
// Test real editor operations and their rendered cues, without opening a device.
#include "ui/AppShell.h"
#include "ui/BeginnerGuide.h"
#include "ui/ExampleProjects.h"
#include "project/BundledAssets.h"
#include "gui/Png.h"
#include "gui/ParallelRenderer.h"
#include "gui/Font.h"
#include "core/ScaleBuilder.h"
#include <algorithm>
#include <chrono>
#include <cmath>
#include <stdexcept>
#include <thread>

namespace cw {
int runBeginnerGuideTest(const std::filesystem::path &base, const std::filesystem::path &output, Language language) {
    using examples::practiceWave;
    const auto require=[](bool condition,const char *message) {
        if(!condition)throw std::runtime_error(message);
    };
    std::filesystem::create_directories(output);
    // Check the actual antialiased pixels. A vertical line with its left edge
    // at the tip looks off-center even when the logical coordinates agree.
    for(float scale:{1.f,1.25f,1.35f,1.5f,1.75f,2.f,2.25f,2.5f,3.f})for(float phase:{-1.f,0.f,1.f}){
        gui::Surface image;
        image.resize(int(76*scale),int(40*scale));
        gui::Renderer renderer(image);
        renderer.clear(gui::rgba(45,52,57));
        for(bool down:{false,true}){
            const gui::Rect box{down?44.f:6.f,5.f,26.f,29.f};
            gui::DrawList draw;
            guideScrollArrow(draw,box,down,phase);
            renderer.render(draw,scale);
            int rows=0;
            for(int y=int((box.y+2)*scale);y<int((box.bottom()-2)*scale);++y) {
                float sum=0,moment=0;
                for(int x=int((box.x+2)*scale);x<int((box.right()-2)*scale);++x) {
                    const auto pixel=image.pixels[std::size_t(y)*image.width+x];
                    const float ink=float((pixel>>16)&255)-30;
                    sum+=ink;
                    moment+=(x+.5f-box.cx()*scale)*ink;
                }
                if(sum<2*225)continue;
                ++rows;
                require(std::abs(moment/sum)<.15f,"The scroll arrow moved off its centerline at display scale");
            }
            require(rows>=11,"Scroll arrow missing or clipped");
        }
        if(scale==1.35f && phase==0)gui::writePng(image,output/"scroll-arrows.png");
    }
    auto owner=std::make_unique<AppShell>(base,output/"user-data",false);
    auto &app=*owner;
    app.configureUi(language,false,false);
    // Applying the gear really writes the test profile. Never depend on
    // whether the output directory was used for a previous lesson run.
    app.linkSnap_=buildLinkSnap({});
    const char *locale=language.external()?"ja":language==Language::Chinese?"zh":"en";
    app.setUiLanguage(locale,false);
    gui::Font font;
    font.load(base/"resources/fonts"/(language.external()?"CentweaveSansJP-Regular.ttf":"CentweaveSansSC-Regular.ttf"));
    gui::Gui ui(font);
    double time=0.;
    auto frame=[&](gui::Input input={}) {
        ui.beginFrame(input,1280,800,time+=1./60.);
        app.draw(ui);
        ui.endFrame();
    };
    auto click=[&](gui::Vec2 p) {
        gui::Input input;
        input.mouse=p; frame(input);
        input.buttons[0]=true;input.presses[0]=1;frame(input);
        input.buttons[0]=false;input.presses[0]=0;input.releases[0]=1;frame(input);
        frame();frame();
    };
    auto point=[&](const char *label) {
        // A random tip can open the very chapter now selected from the
        // menu. Hit the frontmost label, not the obscured chapter selector.
        auto layers=ui.drawOrder();
        if(ui.popupOpen())std::ranges::reverse(layers);
        for(const auto *list:layers)for(const auto &cmd:list->commands())
            if(cmd.type==gui::DrawCmd::Text &&
               std::string_view(list->textData()).substr(cmd.offset,cmd.count)==app.L(label))
                return gui::Vec2{cmd.rect.cx(),cmd.rect.cy()};
        throw std::runtime_error(std::string("Guide control missing: ")+label);
    };
    frame();frame();
    const auto dirty=app.hasUnsavedChanges();
    const auto checkBadge=[&](const char *control) {
        const auto location=point(control);
        for(const auto *layer:ui.drawOrder())for(const auto &cmd:layer->commands()){
            if(cmd.type==gui::DrawCmd::RoundFill && cmd.c0==gui::rgba(22,19,17) && cmd.rect.h==32) {
                require(!cmd.rect.contains(location),"A lesson badge covers a control label");
                return;
            }
        }
        throw std::runtime_error(std::string("No mouse badge for ")+control);
    };
    auto snapshot=[&](const char *name) {
        gui::Surface surface;surface.resize(1280,800);
        gui::ParallelRenderer renderer;
        renderer.render(surface,ui.drawOrder(),1,ui.theme().desktop);
        gui::writePng(surface,output/name);
    };
    click(point("Beginner guide"));
    snapshot("topics.png");
    click(point("First session"));
    snapshot("session.png");
    require(app.guide_.open && app.guide_.cue.contains(point("Open example")),"Guide must point to Open example first");
    const auto firstFrame=ui.contentHash();
    for(int n=0;n<19;++n)frame();
    require(firstFrame!=ui.contentHash() && ui.redrawDelay()<.06,"Guide arrow did not animate");
    snapshot("pulse.png");
    click(point("Next step"));
    require(app.guide_.step==1 && !app.guide_.observed,"Step navigation did not reset input");
    click(point("Beginner guide"));
    click(point("Music visualization and video"));
    require(!app.guide_.launcher.empty() && app.guide_.cue==app.guide_.launcher,"Missing toolbar preview cue");
    snapshot("monitor.png");
    click({app.guide_.cue.cx(),app.guide_.cue.cy()});
    require(app.scorePreviewOpen_ && app.guide_.cue==app.guide_.target && !app.guide_.cue.empty(),
            "Preview cue did not follow the score window");
    snapshot("current-project.png");
    click({app.guide_.launcher.cx(),app.guide_.launcher.cy()});
    click(point("HELP"));
    const auto tip=app.guide_.tip;
    frame();
    require(tip>=0 && tip==app.guide_.tip,"Tip changed within one menu opening");
    snapshot("tip.png");
    click({1200,10});
    click(point("HELP"));
    require(app.guide_.tip!=tip,"Repeated tip on consecutive opens");
    click(point("Practice this step"));
    click(point("Beginner guide"));
    click(point("Microtonal · Markers and keys"));
    require(app.guide_.sample==examples::indexOf(examples::bumblebee) && app.guide_.wanted=="tools","Direct entry into the tuning lesson failed");
    click(point("Next step"));
    click(point("Piano roll"));
    require(app.rollWin_.open && app.guide_.cue.cy()<app.rollGridRect_.y &&
            app.guide_.cue.cx()>app.rollGridRect_.x,"Guide lost the ruler on opening the roll");
    snapshot("markers.png");
    gui::Input marker;
    marker.mouse={app.guide_.cue.cx(),app.guide_.cue.cy()};
    frame(marker);
    marker.buttons[1]=true;marker.presses[1]=1;frame(marker);
    marker.buttons[1]=false;marker.presses[1]=0;marker.releases[1]=1;frame(marker);
    frame();frame();
    require(ui.popupOpen(),"Guided right click did not open the marker menu");
    snapshot("marker-menu.png");
    click(point("Scale and tuning"));
    require(ui.modalOpen() && app.guide_.wanted=="marker-options","Guide did not follow the scale marker dialog");
    snapshot("scale-dialog.png");
    click(point("Cancel"));
    click(point("Previous step"));
    app.setUiLanguage("ja",false);
    frame();frame();
    require(std::string_view(app.L("Beginner guide"))=="初心者ガイド","Missing Japanese guide");
    snapshot("japanese.png");
    app.setUiLanguage(locale,false);
    frame();frame();
    require(dirty==app.hasUnsavedChanges(),"Guide navigation modified the project");
    click(point("Open example"));
    if(dirty) {
        require(app.pendingProjectAction_==AppShell::ProjectAction::Open && ui.modalOpen(),
                "Guide bypassed unsaved changes");
        const auto original=app.document_;
        click(point("Cancel"));
        require(app.document_==original && app.guide_.open && app.pendingProjectAction_==AppShell::ProjectAction::None,
                "Cancelling example lost work or guide progress");
        click(point("Open example"));
        click(point("Discard changes"));
    }
    const auto deadline=std::chrono::steady_clock::now()+std::chrono::seconds(15);
    while(app.projectAudioLoad_ && std::chrono::steady_clock::now()<deadline) {
        app.tick();
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    require(app.guide_.open && app.document_.referenceHz==440 && app.document_.edo==22,"Opening the 22 EDO lesson failed");
    frame();frame();
    require(app.guide_.step==1,"Loading the example must preserve the current marker exercise");
    click(point("Previous step"));
    const auto inspect=[&]{
        gui::Input input;
        input.mouse={app.guide_.cue.cx(),app.guide_.cue.cy()};
        frame(input);frame(input);
    };
    const auto clickCue=[&]{click({app.guide_.cue.cx(),app.guide_.cue.cy()});};
    snapshot("a4-reference.png");
    require(app.guide_.wanted=="reference-field","Project tuning should first point out A4");
    const auto bumblebee=app.document_;
    inspect();
    require(app.guide_.wanted=="tools" && app.guide_.cue.contains(point("TOOLS")),"After A4 prompt for Tools");
    clickCue();
    require(app.guide_.menuCue && app.guide_.cue.contains(point("Tuning")),"Tools menu should lead to Tuning");
    clickCue();
    require(app.tuningOpen_ && app.guide_.wanted=="tuning-details" && !app.guide_.observed,"Inspect divisions before closing");
    snapshot("project-divisions.png");
    inspect();
    require(app.guide_.wanted=="tuning-close","No return from Tuning");
    clickCue();
    require(app.guide_.observed && !app.tuningOpen_ && app.document_==bumblebee,"Inspecting the tuning should leave the example unchanged");
    click(point("Beginner guide"));
    click(point("Make your first loop"));
    click(point("New empty"));
    if(app.pendingProjectAction_==AppShell::ProjectAction::New)click(point("Discard changes"));
    require(app.document_.patterns.size()==1 && app.document_.patterns.front().notes.empty() &&
            app.guide_.open && app.guide_.step==0,"Blank-project exercise did not start");
    click(point("Next step"));
    click(point("Next step"));
    app.showPianoRoll();
    frame();frame();
    click(point("Next step"));
    require(app.guide_.wanted=="roll-first","First bar is missing");
    constexpr int expectedKeys[]{60,64,67,64};
    for(int i=0;i<4;++i) {
        snapshot(("beat-"+std::to_string(i)+".png").c_str());
        const auto cue=app.guide_.cue;
        require(!cue.empty(),"Missing note cue");
        click({cue.cx(),cue.cy()});
        const auto &notes=app.document_.patterns.front().notes;
        require(notes.size()==std::size_t(i+1) && std::ranges::any_of(notes,[&](const Note &note){
            return note.start==Beat{i} && std::abs(note.pitch.hz(app.document_.referenceHz)-standardHz(expectedKeys[i]))<.001;
        }),"Following the guide did not insert the requested note");
    }
    require(app.guide_.cue.contains(point("Next step")),"Missing completion feedback");
    snapshot("first-bar.png");
    click(point("Next step"));
    gui::Input drag;
    drag.mods=gui::ModShift;
    drag.mouse={app.guide_.cue.cx(),app.guide_.cue.cy()};
    frame(drag);
    drag.buttons[0]=true;drag.presses[0]=1;frame(drag);
    drag.presses[0]=0;frame(drag);
    snapshot("range.png");
    drag.mouse={app.guide_.cue.cx(),app.guide_.cue.cy()};
    frame(drag);
    drag.buttons[0]=false;drag.releases[0]=1;frame(drag);frame();frame();
    require(app.rollTimeRange_ && app.rollTimeRange_->start==0 && app.rollTimeRange_->end==4,
            "Guided Shift drag did not select the first bar");
// Follow the guide's own hit rectangles. Every click goes through the editor,
// so a plausible-looking arrow over the wrong control fails this exercise.
    using RollCue=AppShell::RollCue;
    const auto go=[&](int chapter,int step) {
        app.guideGo(chapter,step);
        frame();frame();
    };
    auto aim=[&] {
        const auto box=app.guide_.cue;
        if(box.empty() || !ui.screen().contains(box.cx(),box.cy())) {
            snapshot("missing.png");
            throw std::runtime_error("Missing or offscreen guide cue: "+std::string(app.guide_.wanted));
        }
        return gui::Vec2{box.cx(),box.cy()};
    };
    const auto gesture=[&](gui::Vec2 from,gui::Vec2 to,int button=0,int mods=0) {
        gui::Input input;
        input.mods=mods;input.mouse=from;frame(input);
        input.buttons[button]=true;input.presses[button]=1;frame(input);
        input.presses[button]=0;frame(input);
        input.mouse=to;frame(input);
        input.buttons[button]=false;input.releases[button]=1;frame(input);
        frame();frame();
    };
    const auto keypress=[&](gui::Key key,unsigned mods=0){
        gui::Input input;input.mods=mods;input.keys.push_back({key,mods,false});frame(input);frame();
    };
    const auto type=[&](std::string value){
        gui::Input input;input.text=std::move(value);frame(input);frame();
    };
    const auto doubleClick=[&](gui::Vec2 pos) {
        gui::Input input;input.mouse=pos;frame(input);
        input.clickCount[0]=2;input.buttons[0]=true;input.presses[0]=1;frame(input);
        input.buttons[0]=false;input.presses[0]=0;input.releases[0]=1;frame(input);
        frame();frame();
    };
    const auto replaceField=[&](std::string value){
        keypress(gui::Key::A,gui::ModCtrl);type(std::move(value));keypress(gui::Key::Enter);
        frame();frame();
    };
    click(point("Next step"));
    require(app.guide_.wanted=="roll-unloop","Missing loop cancellation exercise");
    gesture(aim(),aim(),0,gui::ModShift);
    require(!app.rollTimeRange_ && app.guide_.cue.contains(point("Next step")),"Shift click did not clear the roll range");
    click(aim());
    if(app.guide_.cue==app.guide_.launcher)click(aim());
    require(app.guide_.wanted=="list-repeat","Missing repeat exercise");
    if(app.document_.clips.front().length!=Beat{4}){
        gui::Input resize;resize.mouse=aim();frame(resize);
        resize.buttons[0]=true;resize.presses[0]=1;frame(resize);
        resize.presses[0]=0;frame(resize);
        resize.mouse=aim();frame(resize);
        resize.buttons[0]=false;resize.releases[0]=1;frame(resize);frame();frame();
    }
    require(app.document_.clips.front().length==Beat{4},"Repeat exercise did not trim the first clip");
    snapshot("repeat.png");
    click(aim());
    require(app.document_.clips.size()==2 && app.document_.clips.back().start==Beat{4} &&
            app.guide_.cue.contains(point("Next step")),"Could not place the second bar by following the cue");
    click(aim());
    click(aim());
    require(app.fileRequest_ && app.guide_.embedded,"Missing Save As filename cue");
    snapshot("save-copy.png");
    click(point("Cancel"));
    require(!app.guide_.observed && app.guide_.cue.contains(point("Save as...")),"Cancel was mistaken for a save");
    // Supply a private output path without relying on any user directories.
    const auto copyPath=std::filesystem::absolute(output/"Practice.cwv");
    app.fileChooser_=[&](FileDialogKind kind)->std::optional<std::filesystem::path>{
        require(kind==FileDialogKind::ProjectSave,"Practice copy format");
        return copyPath;
    };
    click(aim());
    app.fileChooser_={};
    require(app.guide_.cue.contains(point("Next step")) && std::filesystem::is_regular_file(copyPath) &&
            !app.hasUnsavedChanges(),"Save As did not finish with a written document");
    // Leave a different format and scope selected. Follow the same cues a new
    // user sees, including cancel, retry and actual completion of the writer.
    click(aim());
    app.exportFormatIndex_=int(AppShell::ExportFormat::Midi);
    click(aim());click(aim());
    require(app.exportSettingsOpen_ && !app.guide_.observed,"Opening Export was counted as an output");
    app.exportScopeIndex_=int(AppShell::ExportScope::Pattern);
    frame();frame();
    snapshot("export-start.png");
    click(aim());
    require(app.exportFormatIndex_==int(AppShell::ExportFormat::Wav),"WAV selector");
    click(aim());
    require(app.guide_.popupCue,"Missing export range list");
    snapshot("export-range.png");
    click(aim());
    require(app.exportScopeIndex_==int(AppShell::ExportScope::Song),"Whole song not selected");
    click(aim());
    require(app.fileRequest_ && app.guide_.embedded,"Missing export file prompt");
    click(point("Cancel"));
    require(!app.fileRequest_ && !app.guide_.observed,"Cancelling export advanced the lesson");
    const auto practiceExport=[&](const char *extension) {
        click(aim());
        require(app.fileRequest_ && app.guide_.embedded,"Missing guided output name");
        const auto name="Practice-"+newId();
        app.fileDirectory_=copyPath.parent_path();
        const auto destination=app.fileDirectory_/(name+extension);
        click(aim());type(name);
        require(app.guide_.cue.contains(point("Save")),"Type the output name before pointing to Save");
        click(aim());
        const auto until=std::chrono::steady_clock::now()+std::chrono::seconds(30);
        while(app.exportFuture_.valid() && std::chrono::steady_clock::now()<until){
            app.tick();frame();
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
        frame();frame();
        require(app.guide_.observed && app.completedExport_==destination && std::filesystem::is_regular_file(destination) &&
                std::filesystem::file_size(destination)>64,"The export cue did not produce the indicated file");
        std::filesystem::remove(destination);
    };
    practiceExport(".wav");
    go(15,2);
    click(aim());
    require(app.exportFormatIndex_==int(AppShell::ExportFormat::Midi) && !app.guide_.observed,"Choose MIDI");
    practiceExport(".mid");
    require(app.exportMidiReport_.completed,"No MIDI report");
    app.exportSettingsOpen_=false;
    app.browserVisible_=false;
    app.browserTab_=AppShell::BrowserTab::Files;
    const auto beforeHistory=app.document_;
    go(15,3);
    require(app.guide_.wanted=="browser-show","Hidden sidebar needs its toolbar button");
    click(aim());click(aim());
    require(app.browserVisible_ && app.browserTab_==AppShell::BrowserTab::History && !app.guide_.observed,"History tab");
    click(aim());
    require(app.guide_.armed && !app.guide_.observed && app.document_!=beforeHistory,"No redo cue after Undo");
    snapshot("history-redo.png");
    keypress(gui::Key::Z,gui::ModCtrl|gui::ModShift);
    require(app.guide_.observed && app.document_==beforeHistory,"Redo did not restore the practice document");
    const auto localFolder=app.browserDirectory_;
    app.browserSearch_="cw-no-matching-sample";
    app.autoPreview_=false;
    go(11,0);
    click(aim());
    require(app.guide_.cue.contains(point("Built-in resources")) && !app.guide_.cue.contains(point("Show practice WAV")),
            "Show the built-in samples button in the browser");
    click(aim());
    require(app.guide_.wanted=="browser-samples" && app.guide_.cue.contains(point("Samples")),"Guide skipped the Samples group");
    click(aim());
    snapshot("browser-samples.png");
    require(app.browserDirectory_==localFolder && app.browserSearch_.empty() && app.guide_.wanted=="browser-melodic" &&
            app.guide_.cue.contains(point("Melodic loops")),"Built-in resources did not lead to Melodic loops");
    click(aim());
    snapshot("browser-wave.png");
    click(aim());
    require(app.selectedAsset_==base/practiceWave && !app.assetPreview_ && !app.guide_.observed,
            "The audition cue must choose the packaged guitar without auto preview");
    click(aim());
    require(app.assetPreview_ && !app.guide_.observed,"Did not start preview");
    click(aim());
    require(app.guide_.observed && app.document_==beforeHistory && app.browserDirectory_==localFolder,
            "Audition changed the document or local folder");
    app.autoPreview_=true;
    app.showPianoRoll();
    frame();frame();
    app.selected_.clear();app.noteSelection_.clear();
    app.document_.patterns.front().notes.front().start=Beat(1,20);
    go(4,9);
    require(app.guide_.rollCue==RollCue::Select,"Select tool not highlighted");
    click(aim());
    require(app.guide_.rollCue==RollCue::Marquee,"Group selection missing");
    const auto marquee=app.guide_.cue.shrink(1);
    snapshot("select-group.png");
    gesture({marquee.x,marquee.y},{marquee.right(),marquee.bottom()});
    require(app.noteSelection_.size()>=2 && app.guide_.observed,"Drag did not select the guided notes");
    click(aim());
    require(app.guide_.rollCue==RollCue::More,"Quantizer cue must point to More");
    click(aim());
    snapshot("quantizer-menu.png");
    require(app.guide_.rollCue==RollCue::Quantizer && ui.popupOpen(),"No quantizer menu cue");
    click(aim());
    snapshot("quantizer-apply.png");
    require(app.quantizePopupOpen_ && app.guide_.rollCue==RollCue::Apply,"No Apply cue in timing preview");
    click(aim());
    require(!app.quantizePopupOpen_ && app.guide_.observed &&
            app.document_.patterns.front().notes.front().start==0,"Quantizer did not move the first note to the grid");
    go(4,10);
    click(aim());click(aim());
    require(app.guide_.rollCue==RollCue::NoChanges,"An aligned selection needs Cancel, not disabled Apply");
    click(aim());
    require(app.guide_.observed && app.guide_.unchanged,"Unchanged preview did not advance");
    click(aim());
    require(app.guide_.rollCue==RollCue::Palette,"Missing color palette cue");
    click(aim());
    snapshot("color-palette.png");
    require(app.guide_.rollCue==RollCue::Swatch,"No swatch highlighted");
    const auto color=app.guide_.suggestedColor;
    click(aim());
    require(app.guide_.observed && std::ranges::count_if(app.document_.patterns.front().notes,
        [&](const Note &n){return n.noteColor==color;})>=2,"Following the palette cue did not recolor the group");
    go(8,6);
    click(aim());
    snapshot("advanced.png");
    require(ui.popupOpen() && app.guide_.popupCue && !app.guide_.observed,"Opening the gear completed the lesson");
    click(aim());
    snapshot("prime-limit.png");
    require(app.guide_.embedded && app.guide_.popupCue && !app.guide_.observed,"Missing guidance inside Advanced");
    click(aim());
    require(app.linkDraft_.primeEnabled,"Prime limit was not enabled");
    click(aim());
    snapshot("prime-three.png");
    click(aim());
    require(app.linkDraft_.prime=="3" && app.guide_.comparedThree,"Prime limit 3 was not selected");
    click(aim());click(aim());
    snapshot("prime-five.png");
    require(app.linkDraft_.prime=="5" && app.guide_.popupCue && !app.guide_.observed,
        "Guide did not compare prime limits 3 and 5");
    keypress(gui::Key::Escape);
    const auto previousSnap=app.linkSnap_;
    app.selected_.clear();
    app.noteSelection_.clear();
    const auto beforeAdaptive=app.document_;
    go(8,11);
    click(aim());click(aim());
    require(ui.popupOpen() && app.linkDraft_.adaptiveMode && !app.guide_.observed,
            "Adaptive JI segment did not point to Apply");
    click(aim());
    require(!ui.popupOpen() && app.linkSnap_.settings.adaptiveMode && !app.guide_.observed,
            "Switching to Adaptive JI should not complete the preview");
    if(app.guide_.rollCue==RollCue::Select)click(aim());
    require(app.guide_.rollCue==RollCue::Marquee,"Adaptive JI did not guide selection");
    const auto range=app.guide_.cue.shrink(1);
    gesture({range.x,range.y},{range.right(),range.bottom()});
    require(app.noteSelection_.size()>=2 && app.guide_.wanted=="roll-adaptive" && !app.guide_.observed,
            "Group selection did not lead to Adaptive JI");
    click(aim());
    for(int i=0;i<200 && (app.adaptive_.task.valid() || app.adaptive_.dirty);++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
        frame();
    }
    frame();frame();
    snapshot("adaptive-row.png");
    require(app.adaptiveMode() && !app.adaptive_.result.rows.empty() && !app.guide_.observed,
            "Missing adaptive analysis");
    click(aim());
    snapshot("adaptive-cancel.png");
    require(app.guide_.armed && app.guide_.cue.contains(point("Cancel")) && !app.guide_.observed,
            "Adaptive row did not lead to Cancel");
    click(aim());
    require(app.guide_.observed && app.guide_.unchanged && app.adaptive_.dismissed && app.document_==beforeAdaptive,
            "Preview exercise did not close without changing pitch");
    go(8,6);
    click(aim());
    require(app.linkDraft_.adaptiveMode && app.guide_.cue.contains(point("Pitch Linking")),
            "A saved Adaptive JI setup must lead back to manual pitch linking first");
    click(aim());
    require(!app.linkDraft_.adaptiveMode && app.guide_.cue.contains(point("Advanced")),
            "Returning to manual pitch linking did not highlight Advanced");
    keypress(gui::Key::Escape);
    app.linkSnap_=previousSnap;
    app.rollPitchLinkMode_=false;
    // The tempo editor is also a graph. It must not satisfy an instruction
    // to edit a channel-volume curve.
    app.showPlaylist();
    app.automationVisible_=true;
    app.automationParameter_=6;
    go(9,2);
    require(!app.guide_.observed && app.guide_.wanted=="rack-gain","Wrong kind of automation accepted");
    if(app.guide_.cue==app.guide_.launcher)click(aim());
    snapshot("automation-gain.png");
    gesture(aim(),aim(),1);
    snapshot("automation-menu.png");
    require(ui.popupOpen() && app.guide_.popupCue,"No cue on Create automation clip");
    click(aim());
    snapshot("automation-point.png");
    require(!app.guide_.laneId.empty() && app.guide_.wanted=="list-curve","No volume automation lane");
    const auto gainLane=std::ranges::find(app.document_.automation,app.guide_.laneId,&AutomationLane::id);
    require(gainLane!=app.document_.automation.end() && !gainLane->points.empty(),"Missing channel volume points");
    // Simulate the commonly edited lane with just one point remaining.
    gainLane->points.resize(1);
    frame();frame();
    require(!app.guide_.curvePoint && !app.guide_.observed,"A single point has no segment to shape");
    click(aim());
    snapshot("automation-pair.png");
    require(!app.guide_.observed,"Adding a second point alone must not complete a fade");
    require(app.guide_.curvePoint && !app.guide_.observed,"Volume point cue missing");
    const auto pointOnLane=aim();
    gesture(pointOnLane,{pointOnLane.x+3,pointOnLane.y+30});
    snapshot("automation-fade.png");
    require(app.guide_.observed,"Lowering the first point did not complete the fade");
    click(aim());
    require(app.guide_.curvePoint && !app.guide_.observed,"Shape cue did not target the volume point");
    gesture(aim(),aim(),1);
    snapshot("automation-shape.png");
    require(app.guide_.popupCue && ui.popupOpen(),"Missing curve-shape menu highlight");
    click(aim());
    require(app.guide_.observed,"Shape change not detected");
    click(aim());
    require(app.guide_.lesson=="auto-tempo","Missing tempo exercise");
    click(aim());click(aim());
    snapshot("tempo-beat.png");
    require(app.tempoOpen_ && !app.guide_.observed,"Opening the tempo graph prematurely passed the lesson");
    doubleClick(aim());replaceField("4");
    doubleClick(aim());replaceField("96");
    snapshot("tempo-apply.png");
    click(aim());
    require(app.guide_.observed && std::ranges::any_of(app.document_.tempo,[](const auto &t){
        return t.at==Beat{4} && t.bpm==96;
    }),"Tempo exercise did not set the requested point");
    app.tempoOpen_=false;
    app.showPlaylist();
    app.playlistBeatWidth_=22;
    go(2,2);
    require(app.guide_.sample==examples::indexOf(examples::testament),"Loop tutorial should suggest False Testament");
    // Keep testing the short, generic exercise for a different song.
    app.guide_.sample=examples::indexOf(examples::demo);
    frame();frame();
    if(app.guide_.wanted=="mode")click(aim());
    require(app.guide_.prompt,"Offscreen range should explain how to zoom first");
    gui::Input zoom;zoom.mods=gui::ModCtrl;zoom.mouse=aim();zoom.wheel.y=-4;frame(zoom);frame();frame();
    require(!app.guide_.prompt,"Playlist range guide still missing after zooming out");
    gui::Input passage;
    passage.mouse=aim();passage.mods=gui::ModShift;frame(passage);
    passage.buttons[0]=true;passage.presses[0]=1;frame(passage);
    passage.presses[0]=0;frame(passage);
    passage.mouse=aim();frame(passage);
    passage.buttons[0]=false;passage.releases[0]=1;frame(passage);
    frame();frame();
    require(app.document_.loopRange && app.document_.loopStart==Beat{16} && app.document_.loopEnd==Beat{32},
            "Playlist ruler cues selected the wrong bars");
    click(aim());
    snapshot("playlist-clear.png");
    gesture(aim(),aim(),0,gui::ModShift);
    require(!app.document_.loopRange,"Playlist clear-range cue did not clear the selection");
    if(app.loop_ || app.loopRangeActivation_)click(aim());
    require(!app.loop_ && !app.loopRangeActivation_,"Guide did not turn off whole-song looping");
    app.showPianoRoll();
    const auto beforeSnapMarkers=app.document_.markers.size();
    const auto beforeSnapNotes=app.document_.patterns[app.patternIndex_].notes.size();
    go(6,3);
    if(!app.rollPitchSnap())click(aim());
    if(app.guide_.rollCue==RollCue::Draw)click(aim());
    require(app.guide_.cue.contains(point("Previous step")),"A missing scale change should lead to the marker exercise");
    click(aim());
    gesture(aim(),aim(),1);click(aim());
    require(app.markerDraft_ && app.guide_.markerLesson==AppShell::MarkerLesson::Origin,
            "Previous step did not lead to the scale marker form");
    if(app.markerDraft_->value.scaleRootOctave!=4) {doubleClick(aim());replaceField("4");}
    doubleClick(aim());replaceField("50");
    snapshot("origin-apply.png");
    click(aim());
    require(app.guide_.observed && !app.markerDraft_ && app.document_.markers.size()==beforeSnapMarkers+1,
            "C4 +50 marker was not detected");
    const auto boundary=app.document_.markers.back().at.value();
    click(aim());
    snapshot("snap-before.png");
    require(!app.guide_.observed && app.guide_.rollCue==RollCue::Place && app.rollGridRect_.contains(aim()),
            "Enabling pitch snap should lead to an empty spot before the marker");
    click(aim());
    snapshot("snap-after.png");
    require(app.guide_.armed && !app.guide_.observed && app.document_.patterns[app.patternIndex_].notes.back().start.value()<boundary,
            "Expected a note before the marker");
    click(aim());
    {
        const auto &notes=app.document_.patterns[app.patternIndex_].notes;
        require(app.guide_.observed && notes.size()==beforeSnapNotes+2 && notes.back().start.value()>=boundary &&
                notes.back().pitch!=notes[notes.size()-2].pitch,"The two guided notes did not span the tuning change");
    }
    for(int i=0;i<3;++i)keypress(gui::Key::Z,gui::ModCtrl);
    require(app.document_.markers.size()==beforeSnapMarkers &&
            app.document_.patterns[app.patternIndex_].notes.size()==beforeSnapNotes,"Cannot undo the comparison");
    go(7,0);
    require(app.guide_.sample==examples::indexOf(examples::bumblebee),"Scale builder uses the wrong example");
    click(point("Open example"));
    if(app.pendingProjectAction_==AppShell::ProjectAction::Open)click(point("Discard changes"));
    const auto openUntil=std::chrono::steady_clock::now()+std::chrono::seconds(15);
    while(app.projectAudioLoad_ && std::chrono::steady_clock::now()<openUntil){app.tick();std::this_thread::sleep_for(std::chrono::milliseconds(5));}
    require(app.document_.edo==22 && !app.projectAudioLoad_,"Scale builder did not load Flight of the Bumblebee");
    app.showPianoRoll();frame();frame();
    const auto markerCount=app.document_.markers.size();
    gesture(aim(),aim(),1);
    require(app.guide_.menuCue && ui.popupOpen(),"Scale command is not highlighted");
    click(aim());
    snapshot("builder-start.png");
    require(app.guide_.embedded && app.guide_.markerPrompt && app.markerDraft_,"No lesson inside marker");
    const auto rootBefore=app.markerDraft_->value.scaleRootOctave;
    const auto offsetBefore=app.markerDraft_->value.scaleRootOffsetCents;
    const auto followMarker=[&](std::string_view prefix,const char *image){
        snapshot(image);
        auto hint=app.guide_.markerPrompt?std::string_view(app.guide_.markerPrompt):std::string_view{};
        if(!hint.starts_with(prefix))
            throw std::runtime_error("Guide expected "+std::string(prefix)+" but saw "+std::string(hint));
        click(aim());
    };
    followMarker("Click Preset scales","builder-preset.png");
    snapshot("builder-list.png");
    if(app.guide_.markerPrompt && std::string_view(app.guide_.markerPrompt).starts_with("Scroll the menu")) {
        bool centered=false;
        for(const auto *layer:ui.drawOrder())for(const auto &cmd:layer->commands()) {
            if(cmd.type!=gui::DrawCmd::Fill || cmd.c0!=gui::rgba(255,196,66) || cmd.rect.w!=3)continue;
            centered=cmd.rect.cx()==app.guide_.cue.cx();
        }
        require(centered,"Marker scroll arrow shaft drifted away from its center");
        gui::Input scroll;scroll.mouse=aim();scroll.wheel.y=-100;frame(scroll);frame();frame();
    }
    followMarker("Click Build scale","builder-choice.png");
    require(app.guide_.lesson=="marker-edt","Builder did not enter the EDT exercise");
    // A 22 EDO example already has Equal temperament selected.
    if(app.guide_.markerPrompt && std::string_view(app.guide_.markerPrompt).starts_with("Open Scale source")) {
        followMarker("Open Scale source","edt-source.png");
        followMarker("Click Equal temperament","edt-equal.png");
    }
    if(app.guide_.markerPrompt && std::string_view(app.guide_.markerPrompt).starts_with("Click Divisions")) {
        click(aim());replaceField("12");
    }
    followMarker("Divisions is 12","edt-advanced.png");
    followMarker("Click Period / Equave","edt-period.png");
    replaceField("3/1");
    followMarker("Check 12 divisions","edt-use.png");
    followMarker("12 EDT is ready","edt-apply.png");
    require(!app.markerDraft_ && app.guide_.observed && app.document_.markers.size()==markerCount+1,"No 12 EDT marker created");
    const auto &edt=app.document_.markers.back();
    require(edt.scaleGrid && edt.scaleGrid->edo==12 && scalePeriod(edt.scaleGrid->scale).token=="3/1" &&
            edt.scaleRootOctave==rootBefore && edt.scaleRootOffsetCents==offsetBefore,
            "12 EDT exercise modified the marker origin or failed to set 3/1");
    snapshot("edt-complete.png");
    const auto edtBeat=edt.at;
    click(aim());
    require(app.guide_.lesson=="marker-meantone","Missing second scale exercise");
    gesture(aim(),aim(),1);click(aim());
    followMarker("Click Preset scales","meantone-start.png");
    if(app.guide_.markerPrompt && std::string_view(app.guide_.markerPrompt).starts_with("Scroll the menu")) {
        gui::Input scroll;scroll.mouse=aim();scroll.wheel.y=-100;frame(scroll);frame();frame();
    }
    followMarker("Click Build scale","meantone-builder.png");
    followMarker("Open Scale source","meantone-source.png");
    followMarker("Click Historical temperament","meantone-choice.png");
    followMarker("Check 3/2","meantone-use.png");
    followMarker("The meantone scale","meantone-apply.png");
    const auto &meantone=app.document_.markers.back();
    require(app.guide_.observed && meantone.at!=edtBeat && meantone.scaleBuildSource &&
            meantone.scaleBuildSource->method=="Historical temperament","Meantone marker replaced the 12 EDT exercise");
    click(aim());
    gesture(aim(),aim(),1);
    require(app.guide_.cue.contains(point("Edit marker")),"Editing an existing scale pointed to a blank beat");
    click(aim());
    snapshot("scala.png");
    require(app.markerDraft_ && app.markerDraft_->editing && app.markerDraft_->value.id==meantone.id,
            "Scala cue should edit the practice marker, leaving the original 22 EDO scale intact");
    click(point("Cancel"));
    require(!app.guide_.observed,"Closing a scale editor without applying changes passed the exercise");
    const auto beforeScala=app.document_;
    gesture(aim(),aim(),1);click(aim());
    followMarker("Click Import tuning file","scale-import.png");
    require(app.fileRequest_ && app.fileRequest_->kind==FileDialogKind::ScaleFile,"Import cue did not open the scale picker");
    snapshot("scale-picker.png");
    keypress(gui::Key::Escape);
    require(!app.fileRequest_ && app.markerDraft_ && !app.guide_.armed && !app.guide_.observed,
            "Closing only the file picker should return to the import step");
    click(aim());
    for(int i=0;i<3 && app.fileRequest_;++i)click(aim());
    require(!app.fileRequest_ && app.markerDraft_ && app.guide_.armed && !app.guide_.observed &&
            app.markerDraft_->value.scaleGrid && app.markerDraft_->value.scaleGrid->scale.intervals.size()==7 &&
            app.markerDraft_->value.scaleGrid->scale.intervals.front()=="9/8" && beforeScala==app.document_,
            "No guided Scala file or the import changed the project before Apply");
    followMarker("Check the imported rows","scale-loaded.png");
    require(!app.markerDraft_ && app.guide_.observed && app.document_!=beforeScala &&
            app.document_.markers.size()==beforeScala.markers.size(),"Scala import did not update the existing marker");
    app.rollKeyboard_.tuning=false;
    app.rollKeyboard_.pattern=KeyPattern::Natural;
    go(6,5);
    if(app.guide_.cue==app.guide_.launcher)click(aim());
    click(aim());
    snapshot("keyboard-menu.png");
    require(ui.popupOpen() && app.guide_.cue.contains(point("Keyboard configuration...")),"Keyboard configuration menu item is not visible");
    click(aim());
    require(app.keyboardConfigOpen_ && !app.guide_.observed,"Opening settings alone does not select a tuning keyboard");
    click(aim());
    require(ui.popupOpen() && app.guide_.cue.contains(point("Tuning keyboard")),"No cue for the tuning keyboard option");
    click(aim());
    require(app.rollKeyboard_.tuning && app.guide_.observed,"Keyboard choice was not detected");
    click(aim());
    if(!app.keyboardConfigOpen_)click(aim());
    require(app.keyboardConfigOpen_,"Keyboard lesson did not open the configuration window");
    if(app.rollKeyboard_.pattern!=KeyPattern::WhiteDegrees) {
        click(aim());
        snapshot("keyboard-choice.png");
        require(ui.popupOpen() && app.guide_.cue.contains(point("All white keys (degrees)")),"White-key option not highlighted");
        click(aim());
    }
    require(app.rollKeyboard_.pattern==KeyPattern::WhiteDegrees && app.guide_.cue.h>45,"Missing guided keyboard preview");
    inspect();
    require(app.guide_.armed && !app.guide_.observed,"The keyboard guide should ask to restore the layout");
    click(aim());click(aim());
    require(app.rollKeyboard_.pattern==KeyPattern::Natural,"The keyboard preview left the global pattern in degree mode");
    click(aim());
    require(!app.keyboardConfigOpen_ && app.guide_.observed,"Did not return to the piano roll after preview");
    click(aim());
    require(app.guide_.lesson=="marker-keys","Missing per-marker keyboard lesson");
    gesture(aim(),aim(),1);click(aim());
    require(app.markerDraft_ && app.markerDraft_->editing,"Keyboard exercise did not find a scale marker");
    followMarker("Open Microtonal keyboard","marker-keys.png");
    require(ui.popupOpen() && app.guide_.cue.contains(point("All white keys (degrees)")),"Guide lost the marker's keyboard menu");
    followMarker("Click All white keys","marker-keys-option.png");
    followMarker("Click Apply","marker-keys-apply.png");
    require(!app.markerDraft_ && app.guide_.observed,"Applying the keyboard mode did not complete the exercise");
    app.guide_.open=false;
    frame();frame();
    click(point("HELP"));click(point("Keyboard and mouse shortcuts"));
    require(app.shortcutsOpen_,"Help did not open the shortcut list");
    snapshot("keys-all.png");
    const auto beforeSearch=app.document_;
    click(point("Search keys or actions"));type("ctrl + q");
    snapshot("keys-find.png");
    require(app.shortcutsSearch_=="ctrl + q" && point("Quantize clip start positions").y>0 &&
        point("Quick quantize using the current grid").y>0,"Shortcut filter lost one of the Ctrl+Q contexts");
    keypress(gui::Key::Q,gui::ModCtrl);
    require(app.document_==beforeSearch,"Shortcut search modified the document");
    click(point("Clear"));
    require(app.shortcutsSearch_.empty(),"Clearing shortcut search did not work");
    const auto findShortcut=[&](const char *query,const char *action,const char *file) {
        click(point("Search keys or actions"));type(query);
        require(point(action).y>0,"Missing shortcut action");
        snapshot(file);
        click(point("Clear"));
    };
    findShortcut("Ctrl + Alt","Box-select pitch links, leaving notes out","keys-links.png");
    findShortcut("FJS","Select a candidate without auditioning","keys-fjs.png");
    findShortcut("Hold Tab","Hold Tab","keys-tab.png");
    findShortcut("manual FJS","Left click","keys-manual.png");
    findShortcut("restore a scale degree","Left click","keys-degree.png");
    findShortcut("RTT","Nudge the selected interval by 0.01 cent","keys-rtt.png");
    findShortcut("Tonnetz","Zoom the Tonnetz lattice","keys-tonnetz.png");
    require(app.document_==beforeSearch,"Searching mouse gestures changed the project");
    app.setUiLanguage("ja",false);frame();frame();
    click(point("Search keys or actions"));type("Ctrl+wheel");
    snapshot("keys-ja.png");
    require(point("Zoom the time axis at the pointer").y>0,"Japanese shortcuts missing");
    app.setUiLanguage(locale,false);
    app.shortcutsOpen_=false;frame();frame();
    using SettingsCue=AppShell::SettingsCue;
    go(12,0);
    click(aim());click(aim());
    require(app.basicSettingsOpen_ && app.settingsSection_==AppShell::SettingsSection::Audio &&
            !app.guide_.observed,"Audio lesson should inspect the actual output control");
    snapshot("audio-output.png");
    click(aim());
    require(ui.popupOpen() && app.guide_.settings==SettingsCue::Input,"Missing output device list");
    keypress(gui::Key::Escape);
    snapshot("audio-input.png");
    click(aim());
    require(ui.popupOpen(),"Missing recording input list");
    keypress(gui::Key::Escape);
    frame();frame();
    require(app.guide_.settings==SettingsCue::Close,"Inspecting device lists should not force applying settings");
    click(aim());
    require(!app.basicSettingsOpen_ && app.guide_.observed && !app.recorder_,"Audio inspection should close without recording");
    go(12,1);
    click(aim());click(aim());
    snapshot("record-open.png");
    require(app.recordingOpen_ && !app.guide_.observed && app.guide_.wanted=="record-start",
            "Opening Record audio alone must not count as a take");
    go(12,2);
    snapshot("record-close.png");
    checkBadge("Start recording");
    require(app.guide_.wanted=="record-close" && app.guide_.cue.contains(point("Close")),
            "Guide did not require closing Record audio before playback");
    click(aim());
    require(!app.recordingOpen_ && !app.guide_.wanted.starts_with("record-"),"Record audio cue stayed active after closing");
    click(aim());click(aim());
    require(app.basicSettingsOpen_ && app.settingsSection_==AppShell::SettingsSection::Midi,"MIDI input page");
    if(app.midiConnectedName_.empty()){
        require(app.guide_.cue.contains(point("Refresh devices")),"Missing MIDI device refresh");
        click(aim());
        snapshot("midi-devices.png");
        require(!app.guide_.observed && app.guide_.settings==(app.midiDevices_.empty()?SettingsCue::Close:SettingsCue::MidiDevice),
                "Refresh was counted as connection");
        if(app.midiDevices_.empty())
            require(!app.guide_.cue.empty() && !app.guide_.cue.contains(point("Refresh devices")),"No keyboard attached needs an exit cue");
    }
    go(15,4);
    click(aim());click(aim());
    require(app.settingsSection_==AppShell::SettingsSection::Locations && app.guide_.settings==SettingsCue::Close,
            "Workspace guide tab order");
    click(aim());
    require(!app.basicSettingsOpen_ && app.guide_.observed,"Workspace did not close");
    go(12,3);
    const auto beforeMidi=app.document_;
    click(aim());
    snapshot("practice-midi.png");
    require(app.midiImportDraft_ && ui.modalOpen() && !app.guide_.observed,"The MIDI lesson needs a valid MIDI sample");
    click(point("Cancel"));
    require(app.document_==beforeMidi && !app.guide_.observed,"Cancelling practice MIDI modified the project");
    click(aim());click(aim());
    require(!app.midiImportDraft_ && app.guide_.observed && app.document_!=beforeMidi,
            "Import cue did not apply the MIDI file");
    // Start with the picker hidden and the wrong tab selected. A click on
    // either intermediate control must not finish the creation exercise.
    app.showPlaylist();
    app.playlistPickerOpen_=false;
    app.playlistPickerTab_=AppShell::PlaylistPickerTab::Audio;
    go(4,0);
    const auto beforePattern=app.document_;
    click(aim());
    require(app.playlistPickerOpen_ && !app.guide_.observed,"Picker toggle passed the pattern exercise");
    click(aim());
    require(app.playlistPickerTab_==AppShell::PlaylistPickerTab::Patterns && !app.guide_.observed,
            "Pattern tab alone passed the pattern exercise");
    click(aim());
    require(app.rackPatternNameDraft_ && !app.guide_.observed && app.guide_.cue.contains(point("Create")),
            "Create button is not the modal guide target");
    snapshot("pattern-create.png");
    click(point("Cancel"));
    require(app.document_==beforePattern && !app.guide_.observed,"Cancel created a pattern or advanced the guide");
    click(aim());click(aim());
    require(app.guide_.observed && app.document_.patterns.size()==beforePattern.patterns.size()+1 &&
            app.document_.clips==beforePattern.clips,"Guided pattern creation changed the arrangement");
    click(aim());
    if(app.guide_.wanted=="mode")click(aim());
    if(app.guide_.cue==app.guide_.launcher)click(aim());
    snapshot("pattern-selectors.png");
    require(app.rollWin_.open && app.patternTransport_ && app.guide_.wanted=="roll-selectors" &&
        app.guide_.target.w>=120,"Guide did not locate the current pattern in PAT mode");
    go(4,3);
    for(int i=0;i<4 && app.guide_.rollCue!=RollCue::Place;++i)click(aim());
    for(unsigned i=0;i<3;++i){
        require(!app.guide_.observed && app.guide_.rollCue==RollCue::Place && app.guide_.notesAdded==i,
                "The note exercise counted the wrong number of clicks");
        if(i==1)snapshot("second-note.png");
        click(aim());
    }
    require(app.guide_.observed && app.document_.patterns[app.patternIndex_].notes.size()==3 &&
            app.document_.clips==beforePattern.clips,"The three guided notes did not stay in their new pattern");
    app.snapDivision_=4;app.document_.timeSnap=false;
    go(4,2);
    click(aim());click(aim());
    require(app.document_.timeSnap && ui.popupOpen() && app.guide_.popupCue,"Missing 1/16 grid choice");
    click(aim());
    require(app.snapDivision_==16 && app.guide_.cue.contains(point("Next step")),"Grid did not snap to 1/16");
    go(4,4);
    const auto noteBody=aim();
    click(noteBody);
    require(app.guide_.rollCue==RollCue::Move && !app.guide_.observed,"A click was mistaken for a move");
    gesture(noteBody,{noteBody.x,noteBody.y-20.f});
    require(app.guide_.rollCue==RollCue::Resize && !app.guide_.observed,"Move did not point to the same note's handle");
    const auto edge=aim();
    gesture(edge,{edge.x+30,edge.y});
    require(app.guide_.observed,"Length change was missed");
    go(4,5);
    const auto erase=aim();
    gesture(erase,erase,1);
    require(app.guide_.wanted=="note-undo" && !app.guide_.observed &&
            app.document_.patterns[app.patternIndex_].notes.size()==2,"Erase did not teach undo");
    keypress(gui::Key::Z,gui::ModCtrl);
    require(app.guide_.observed && app.document_.patterns[app.patternIndex_].notes.size()==3,"Missing restored note");
    go(4,7);
    doubleClick(aim());
    require(app.guide_.wanted=="note-length" && !app.guide_.observed,"Inspector opened without teaching the length field");
    snapshot("note-length.png");
    doubleClick(aim());replaceField("2");
    require(app.guide_.wanted=="note-close" && app.selectedNote() && app.selectedNote()->duration==Beat{2},
            "Editing a note did not lead to the close button");
    click(aim());
    require(!app.noteInspectorOpen_ && app.guide_.observed,"Note properties lesson left a panel open");
    go(4,8);
    const auto level=aim();
    gesture(level,{level.x,level.y+18});
    require(app.guide_.observed,"Velocity dot did not edit the intended note");
    app.scorePreviewTab_=1;
    app.scorePreviewShowInspector_=false;
    app.scorePreviewSettings_.keyboard=false;
    app.scorePreviewSettings_.customKeyboardEdo=false;
    app.scorePreviewSettings_.keyboardEdo=12;
    go(13,4);
    if(app.guide_.cue==app.guide_.launcher)click(aim());
    const auto waitPreview=[&]{
        const auto until=std::chrono::steady_clock::now()+std::chrono::seconds(15);
        while((app.scorePreviewLoad_ || app.scorePreviewSeek_.valid()) && std::chrono::steady_clock::now()<until){
            app.tick();frame();
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
        frame();frame();
        require(!app.scorePreviewLoad_ && !app.scorePreviewSeek_.valid() && app.scorePreviewError_.empty(),"Preview did not finish loading");
    };
    waitPreview();
    for(unsigned i=0;i<5 && !app.guide_.armed;++i)click(aim());
    snapshot("preview-edo.png");
    const auto &preview=app.dialogRects_.at("score-preview");
    require(preview.right()<=ui.width() && preview.bottom()<=ui.height(),"Preview controls opened outside the screen");
    require(!app.guide_.observed && app.scorePreviewSettings_.keyboard &&
            app.scorePreviewSettings_.customKeyboardEdo && app.guide_.armed,
            "Custom EDO exercise stopped before the value field");
    doubleClick(aim());replaceField("31");
    require(app.scorePreviewSettings_.keyboardEdo==31 && app.guide_.observed,
            "The preview did not use the guided EDO");
    {
        // Open this step directly on an existing project with Tonnetz saved on.
        const auto saved=app.document_.tonnetz;
        auto &view=app.scorePreviewSettings_.tonnetz;
        app.document_.tonnetz.enabled=true;
        view=app.document_.tonnetz;
        app.tonnetzDraft_=view;
        app.tonnetzDraft_->showStats=!view.showStats;
        const auto draft=app.tonnetzDraft_;
        const auto actions=app.history_.actions().size();
        go(13,6);
        click(aim());
        require(!view.enabled && !app.guide_.observed && app.document_.tonnetz.enabled,
                "Tonnetz comparison saved a temporary change");
        click(aim());
        require(app.guide_.observed && view==app.document_.tonnetz && app.tonnetzDraft_==draft &&
                app.history_.actions().size()==actions,"Tonnetz comparison lost settings or changed history");
        view=app.document_.tonnetz=saved;
        app.tonnetzDraft_.reset();
    }
    const auto originalFisheye=app.scorePreviewSettings_.fisheye;
    go(13,8);
    click(aim());frame();
    snapshot("preview-fx.png");
    require(app.scorePreviewTab_==1 && !app.guide_.observed,"Opening FX must not complete Fisheye");
    click(aim());
    require(!app.guide_.observed && app.scorePreviewSettings_.fisheye!=originalFisheye,"Fisheye switch missed");
    click(aim());
    require(app.guide_.observed && app.scorePreviewSettings_.fisheye==originalFisheye,"Fisheye was not restored");
    go(13,0);
    click(aim());waitPreview();
    require(app.guide_.observed && app.scorePreviewScene_,"Current project did not refresh");
    go(13,1);
    const auto previousExclusions=app.scorePreviewExcluded_;
    for(int i=0;i<2 && app.guide_.drawingPattern.empty();++i){click(aim());waitPreview();}
    require(app.scorePreviewExcluded_!=previousExclusions && !app.guide_.observed,"Hiding a pattern must prompt for restoration");
    click(aim());waitPreview();
    require(app.guide_.observed && app.scorePreviewExcluded_==previousExclusions,"Cannot restore pattern visibility");
    go(13,2);
    const auto scoreBeforeMidi=app.document_;
    click(aim());
    require(app.fileRequest_ && !app.guide_.observed,"Opening the MIDI picker counted as loading a file");
    for(int i=0;i<3 && app.fileRequest_;++i)click(aim());
    waitPreview();
    snapshot("preview-midi.png");
    require(app.scorePreviewMidi_ && !app.guide_.observed && app.document_==scoreBeforeMidi,"Practice MIDI edited the song or missed the return cue");
    click(aim());waitPreview();
    require(!app.scorePreviewMidi_ && app.guide_.observed,"Did not return to the project preview");
    go(13,3);
    click(aim());waitPreview();
    require(app.scorePreviewPlaying_ && !app.guide_.observed,"Preview did not play");
    click(aim());
    require(!app.scorePreviewPlaying_ && app.scorePreviewPosition_==0 && app.guide_.observed,"Preview did not stop");
    go(13,9);
    for(int i=0;i<3 && !app.fileRequest_;++i)click(aim());
    require(app.fileRequest_ && app.scorePreviewTab_==2 && !app.guide_.observed,"Missing video export options");
    click(point("Cancel"));
    require(!app.fileRequest_ && !app.guide_.observed,"Cancel counted as a video export");
    click({app.guide_.launcher.cx(),app.guide_.launcher.cy()});
    // Start inside the wrong picker and with an eraser. The guide must
    // navigate back to a safe insertion slot before asking for a click.
    app.playlistTool_=AppShell::RollTool::Delete;
    app.playlistPickerTab_=AppShell::PlaylistPickerTab::Audio;
    app.trackOffset_=app.playlistFirstBeat_=0;
    app.automationVisible_=false;
    app.showPlaylist();
    go(5,1);
    const auto beforePlace=app.document_.clips.size();
    for(int i=0;i<4 && app.guide_.wanted!="list-place";++i)click(aim());
    require(!app.guide_.observed && app.guide_.wanted=="list-place" && app.guide_.cue.w<=24 &&
        app.document_.clips.size()==beforePlace,"Guide skipped the empty track check");
    snapshot("arrange-place.png");
    click(aim());
    require(app.guide_.observed && app.document_.clips.size()==beforePlace+1,"Placing a pattern did not finish the step");
    click(aim());
    const auto moveFrom=aim();
    click(moveFrom);
    require(!app.guide_.observed && app.guide_.cue.w<30,"Clicking a clip counted as moving it");
    gesture(moveFrom,{moveFrom.x,moveFrom.y+app.playlistRowHeight_});
    require(app.guide_.observed && app.document_.clips.size()==beforePlace+1,"Moving a pattern did not finish the step");
    click(aim());
    require(app.guide_.wanted=="list-scissors","Guide allowed slicing with the pencil");
    click(aim());
    require(!app.guide_.observed && app.guide_.wanted=="list-cut" && app.guide_.cue.w<=12,
            "Guide did not aim at a cut inside the clip");
    snapshot("arrange-slice.png");
    const auto cut=app.guide_.cue;
    gesture({cut.cx(),cut.y+1},{cut.cx(),cut.bottom()-1});
    require(app.guide_.observed && app.document_.clips.size()==beforePlace+2,
            "Slice guide missed or cut multiple tracks");
    app.showPanel("rack",app.rackWin_.open);
    app.rackFilter_=app.document_.channels.back().rackGroup;
    go(3,4);
    require(app.guide_.wanted=="rack-filter","Guide did not reveal channels hidden by MIDI import");
    click(aim());
    snapshot("rack-filter.png");
    require(app.guide_.popupCue && app.guide_.cue.contains(point("All channels")),"All channels menu item is not highlighted");
    click(aim());
    require(app.document_.channels.size()>=2 && app.guide_.wanted=="rack-light","Two-instrument step did not start from the full mix");
    const auto rightClick=[&]{const auto p=aim();gesture(p,p,1);};
    rightClick();
    require(app.guide_.wanted=="rack-dark" && !app.guide_.observed,"No cue for the second instrument");
    click(aim());
    require(app.guide_.wanted=="rack-remove" && !app.guide_.observed,"Second instrument was not added");
    click(aim());
    require(app.guide_.wanted=="rack-restore" && !app.guide_.observed,"Missing solo recovery cue");
    snapshot("rack-restore.png");
    rightClick();
    require(app.guide_.observed && std::ranges::none_of(app.document_.channels,&Channel::solo),"Did not return to the mix");
    app.showPanel("mixer",app.mixerWin_.open);
    go(10,3);
    rightClick();
    require(!app.guide_.observed && app.document_.mixer.at(1).solo,"Mixer guide stopped after enabling solo");
    rightClick();
    require(app.guide_.observed && !app.document_.mixer.at(1).solo,"Mixer guide did not restore the mix");
    app.showPlaylist();
    go(5,4);
    rightClick();
    require(!app.guide_.observed && app.document_.arrangementSoloRows.size()==1,"Playlist solo was not detected");
    rightClick();
    require(app.guide_.observed && app.document_.arrangementSoloRows.empty(),"Playlist solo remained on");
    go(5,5);
    const auto oldMarkers=app.document_.markers.size();
    rightClick();click(aim());
    require(app.markerDraft_ && app.guide_.embedded && !app.guide_.observed,"The section name should have an inline guide");
    snapshot("section-name.png");
    click(point("Cancel"));
    require(!app.guide_.observed && app.document_.markers.size()==oldMarkers,"Cancelling a marker completed the lesson");
    rightClick();click(aim());
    click(aim());type("Intro");
    require(app.guide_.cue.contains(point("Apply")),"Missing Apply after filling in marker name");
    click(aim());
    require(app.guide_.observed && app.document_.markers.size()==oldMarkers+1,"Section marker was not placed");
    const auto loadExample=[&]{
        if(app.pendingProjectAction_==AppShell::ProjectAction::Open)click(point("Discard changes"));
        const auto until=std::chrono::steady_clock::now()+std::chrono::seconds(15);
        while(app.projectAudioLoad_ && std::chrono::steady_clock::now()<until) {
            app.tick();
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
        frame();frame();
    };
    go(11,2);
    app.setPatternTransport(true);
    app.playlistFirstBeat_=128;
    require(app.guide_.cue.contains(point("Open example")),"Missing audio exercise prompt");
    click(aim());loadExample();
    snapshot("audio-clip.png");
    require(!app.patternTransport_ && app.playlistFirstBeat_==0,"Audio exercise opened on a silent pattern or offscreen");
    require(app.document_.channels.size()==4 && app.document_.channels.front().asset==practiceWave &&
            app.document_.bpm==74 && std::ranges::all_of(app.document_.channels,[&](const Channel &channel){
                return channel.kind=="sampler" && channel.asset.starts_with("resources/samples/") &&
                       std::filesystem::is_regular_file(base/pathFromUtf8(channel.asset));
            }),"Audio clip exercise did not load portable factory samples");
    require(!app.guide_.laneId.empty() && !app.guide_.observed,"Audio example has no editable waveform");
    if(app.guide_.cue==app.guide_.launcher)click(aim());
    doubleClick(aim());
    snapshot("audio-speed.png");
    checkBadge("Playback speed");
    require(app.guide_.wanted=="sample-speed" && !app.guide_.observed,"Sampler was not opened");
    doubleClick(aim());replaceField("0.9");
    require(app.guide_.observed && std::abs(app.document_.channels.front().sampler.playbackRate-.9)<1e-6,
            "Following the speed cue did not edit the sample");
    click(aim());
    for(int i=0;i<4 && app.guide_.wanted!="part-fade";++i)click(aim());
    snapshot("audio-fade.png");
    require(app.partPropertiesOpen_ && app.guide_.wanted=="part-fade" && !app.guide_.observed,
            "Clip selection did not lead to fade controls");
    click(aim());
    require(app.guide_.observed && !app.document_.automation.empty(),"Fade cue did not create automation");
    go(9,0);
    require(!app.guide_.observed && app.guide_.cue.contains(point("Open example")),
            "A clip gain fade was mistaken for a pedal lane");
    click(aim());loadExample();
    require(!app.guide_.laneId.empty() && app.document_.channels.front().kind=="sf2","Missing bundled pedal example");
    if(app.guide_.wanted=="mode")click(aim());
    require(app.guide_.wanted=="play","Automatic pedal guide skipped SONG playback");
    // Keep the device closed while checking the moving playhead target.
    app.playing_=true;frame();frame();
    if(app.guide_.cue==app.guide_.launcher)click(aim());
    snapshot("pedal.png");
    require(app.guide_.wanted=="list-pedal" && !app.guide_.cue.empty() &&
            app.guide_.cue==app.guide_.target && app.guide_.cue.h<100,"No visible cue on the pedal strip");
    app.playing_=false;frame();frame();
    require(app.guide_.observed && app.guide_.cue.contains(point("Next step")),"Pausing the pedal lesson restarted its play prompt");
    go(8,0);
    require(app.guide_.cue.contains(point("Open example")),"Link practice needs its own open example button");
    click(aim());loadExample();
    if(app.document_.patterns.size()!=3 || app.document_.patterns.front().notes.size()!=14){
        snapshot("link-load.png");
        throw std::runtime_error("Pitch link practice did not load: "+app.projectPath_+" / "+app.status_);
    }
    const auto chain=app.document_.patterns.front();
    const auto &answer=app.document_.patterns.back();
    require(app.document_.clips.size()==2 && app.document_.clips.front().patternId==chain.id &&
            app.document_.clips.back().patternId==answer.id && app.document_.clips.back().start==Beat(16) &&
            chain.notes.front().pitchLinks.empty(),"Only the chain and its answer belong in SONG");
    for(const Pattern *part:{&chain,&answer})for(std::size_t i=1;i<part->notes.size();++i) {
        const auto &previous=part->notes[i-1],&note=part->notes[i];
        require(note.pitchLinks.size()==1 && note.pitchLinks.front().source==previous.id,
                "A note in the chain is not connected to its predecessor");
        const auto &interval=note.pitchLinks.front().interval;
        require(interval.factors.size()==1 && interval.cents==0,"The chain must use exact ratios");
        const auto ratio=interval.factors.front();
        if(part==&chain)require(ratio==(i%2?TuningRatio{3,2}:TuningRatio{3,4}) &&
                note.start==Beat(int(i)) && note.duration==Beat(1),"Expected an ascending fifth then a descending fourth");
        require(std::abs(note.pitch.value/previous.pitch.value-ratio.value())<1e-12,"Stored pitch disagrees with its link");
    }
    require(std::abs(chain.notes.front().pitch.value-standardHz(72))<1e-8 &&
            std::abs(chain.notes[12].pitch.value/standardHz(84)-531441./524288.)<1e-12 &&
            chain.notes.back().pitch.value==answer.notes.front().pitch.value &&
            chain.notes.front().pitch.value==answer.notes.back().pitch.value,
            "Check the C5 to G6 chain, Pythagorean comma and cadence");
    if(app.guide_.cue==app.guide_.launcher)click(aim());
    if(!app.manualLinkMode())click(aim());
    require(app.manualLinkMode() && app.guide_.cue.contains(point("Next step")),"Could not enable pitch linking");
    snapshot("link-fifths.png");
    require(app.firstBeat_==0 && app.lowMidi_<72 && app.highMidi_>91 &&
            app.beatWidth_*14<=app.rollGridRect_.w+1,"The piano roll clipped the factory fifths chain");
    require(app.currentLinkView()==AppShell::LinkView::Classic && app.currentLabelArrows(),
            "The example must display directed ratios on the straight links");
    require(!app.dialogRects_.at("guide-fifths").overlaps(app.rollGridRect_.shrink(0,30)),
            "The guide hides the end of the fifths chain");
    click(aim());
    require(app.guide_.wanted=="roll-practice" && !app.guide_.observed,"Guide edits would change the song");
    click(aim());
    snapshot("link-pattern.png");
    require(app.guide_.popupCue && app.guide_.cue.contains(point("Practice")),"Missing cue on the practice pattern");
    click(aim());
    require(app.patternIndex_==1 && app.document_.patterns[1].notes.size()==4,"Could not switch to Practice");
    require(!app.patternTransport_ && app.guide_.wanted=="mode","Practice needs a cue for PAT playback");
    click(aim());
    require(app.patternTransport_ && app.guide_.wanted=="roll-port" && !app.guide_.observed,
            "Switching to PAT should lead to the free notes in Practice");
    const auto edges=[&]{
        std::size_t count=0;
        for(const auto &n:app.document_.patterns[app.patternIndex_].notes)count+=n.pitchLinks.size();
        return count;
    };
    const auto linkDrop=[&](bool cancel){
        gui::Input input;input.mouse=aim();frame(input);
        input.buttons[0]=true;input.presses[0]=1;frame(input);
        input.presses[0]=0;frame(input);
        require(!app.rollPitchLinkGesture_.source.empty() && !app.guide_.observed,"Missing source grip");
        const auto end=aim();
        require(std::hypot(end.x-input.mouse.x,end.y-input.mouse.y)>10,"Guide did not move to the destination");
        input.mouse=end;frame(input);
        if(cancel){
            input.keys.push_back({gui::Key::Escape,0,false});frame(input);input.keys.clear();
        }
        input.buttons[0]=false;input.releases[0]=1;frame(input);frame();frame();
        if(!cancel && ui.popupOpen()){
            require(app.guide_.popupCue && !app.guide_.observed,"Link editor must wait for Apply");
            click(aim());
        }
    };
    snapshot("link-start.png");
    linkDrop(true);
    require(!app.guide_.observed && edges()==1,"Cancelling a link was counted as a finished link");
    linkDrop(false);
    require(app.guide_.observed && edges()==2,"Could not connect the two practice notes");
    click(aim());
    snapshot("link-draw.png");
    linkDrop(false);
    require(app.guide_.observed && edges()==3 && app.document_.patterns[app.patternIndex_].notes.size()==5,
            "Drawing into free space failed to insert a linked note");
    click(aim());snapshot("link-editor-aim.png");doubleClick(aim());
    snapshot("link-ratio.png");
    require(ui.popupOpen() && app.guide_.popupCue && !app.guide_.observed,"Missing ratio entry cue");
    click(aim());keypress(gui::Key::A,gui::ModCtrl);type("5/4");frame();
    click(aim());
    require(!ui.popupOpen() && app.guide_.observed,"Applying the new ratio did not complete its lesson");
    click(aim());doubleClick(aim());
    const auto beforePreview=app.document_;
    click(aim());keypress(gui::Key::A,gui::ModCtrl);type("100c");frame();
    snapshot("link-cents.png");
    click(aim());
    require(!ui.popupOpen() && app.guide_.observed && app.document_==beforePreview,
            "Cents preview failed to cancel without changing notes");
    go(8,12);
    for(int i=0;i<2 && (!app.rollSlideMode_ || app.rollTool_!=AppShell::RollTool::Draw);++i)click(aim());
    snapshot("slide-grip.png");
    click(aim());
    require(!app.rollSlideSource_.empty() && !app.guide_.observed,"Missed slide handle");
    keypress(gui::Key::Escape);
    require(app.rollSlideSource_.empty() && !app.guide_.observed,"Escape was counted as a finished slide");
    click(aim());click(aim());
    require(app.guide_.observed && std::ranges::any_of(app.document_.patterns[app.patternIndex_].notes,[](const auto &n){
        return n.slide && !n.slide->target.empty();
    }),"Slide did not connect to the later note");
    require(app.document_.patterns.front()==chain,"Practice edits changed the demonstration chain");
    app.showPanel("rack",app.rackWin_.open);
    app.rackWin_.rect.h=170;
    go(3,5);
    const auto channelsBefore=app.document_.channels.size();
    click(aim());
    require(app.guide_.popupCue && !app.guide_.observed,"No cue for the built-in instrument");
    click(aim());
    require(app.guide_.observed && app.document_.channels.size()==channelsBefore+1 &&
            app.document_.channels.back().kind=="raster","Adding RasterTone was not detected");
    go(3,6);
    click(aim());click(aim());
    snapshot("practice-file.png");
    require(app.fileRequest_ && app.guide_.embedded && !app.guide_.observed,"Missing WAV picker");
    click(point("Cancel"));
    require(!app.fileRequest_ && !app.guide_.observed,"Cancelling file selection must allow retry");
    const auto clipsBefore=app.document_.clips.size();
    const auto importPractice=[&]{
        click(aim());click(aim());
        require(app.fileRequest_ && app.guide_.embedded && !app.guide_.observed,"Cannot start WAV import");
        for(int i=0;i<3 && app.fileRequest_;++i)click(aim());
        require(!app.fileRequest_ && app.guide_.observed,"WAV import did not finish");
    };
    importPractice();
    require(app.document_.channels.size()==channelsBefore+2 && app.document_.channels.back().kind=="sampler" &&
            app.document_.channels.back().asset==practiceWave &&
            app.document_.clips.size()==clipsBefore,"Adding a sampler should not add a playlist clip");
    go(11,1);
    importPractice();
    require(app.document_.clips.size()==clipsBefore+1 && app.document_.channels.back().asset==practiceWave,
            "Audio import did not create a portable playlist waveform");
    auto outside=pathToUtf8(std::filesystem::absolute(output/"other-library"/practiceWave));
    require(!makeBundledAssetRelative(outside,base,true),"Mistook a missing external recording for a factory sample");
    app.showPanel("mixer",app.mixerWin_.open);
    app.mixerSelection_=0;
    app.mixerDetails_=false;
    app.mixerWin_.rect.w=550;
    go(10,4);
    for(int i=0;i<3 && !app.builtinEffectsOpen_;++i)click(aim());
    snapshot("mixer-effects.png");
    require(app.mixerSelection_==1 && app.builtinEffectsOpen_ && !app.guide_.observed,"Cannot reach insert effects");
    if(app.builtinEffectTab_!=3)click(aim());
    require(app.builtinEffectTab_==3,"Missing Reverb tab");
    const auto originalReverb=app.document_.mixer.at(1).reverbEnabled;
    click(aim());
    require(!app.guide_.observed && app.document_.mixer.at(1).reverbEnabled!=originalReverb,"Reverb comparison did not start");
    click(aim());
    require(app.guide_.observed && app.document_.mixer.at(1).reverbEnabled==originalReverb,"Did not restore original reverb");
    app.builtinEffectsOpen_=false;
    go(10,1);
    if(app.mixerDetails_)click(aim());
    frame();
    const auto cap=aim();
    const auto originalLevel=app.document_.mixer.at(1).gain;
    require(app.guide_.cue.h<=18,"Mixer guide should target the fader handle");
    click(cap);
    require(!app.guide_.observed,"Clicking did not change the fader");
    snapshot("mixer-level.png");
    gesture(cap,{cap.x,cap.y+10});
    require(app.guide_.observed && app.document_.mixer.at(1).gain!=originalLevel,"Fader did not change");
    go(10,2);
    const auto knob=aim();
    const auto oldPan=app.document_.mixer.at(1).pan;
    gesture(knob,{knob.x,knob.y-8});
    require(app.guide_.observed && app.document_.mixer.at(1).pan!=oldPan,"Pan did not change");
    app.showPanel("rack",app.rackWin_.open);
    app.rackStepView_=true;
    app.rackScroll_=0;
    go(10,0);
    require(!app.guide_.observed && app.guide_.unchanged,"Already routed channels still need a cue");
    snapshot("rack-route.png");
    click(aim());
    require(app.guide_.observed,"Mixer routing confirmation");
    app.rackScroll_=64;
    go(10,0);
    require(!app.guide_.unchanged && app.document_.channels[1].mixer==2,"Expected the next mixer number");
    click(aim());
    require(!app.guide_.observed,"Clicking an unrelated mixer number completed the exercise");
    const auto route=aim();
    gesture(route,{route.x,route.y+5});
    require(app.guide_.observed && app.document_.channels[1].mixer==1,"Dragging the route to 1 was not detected");
    go(3,1);
    click(aim());
    require(app.rollWin_.open && app.guide_.observed,"The rack step strip did not open the roll");
    app.showPanel("rack",app.rackWin_.open);
    app.rackChannelSelection_={app.document_.channels[0].id,app.document_.channels[1].id};
    go(3,8);
    require(app.guide_.wanted=="rack-name","Clone would act on several channels");
    click(aim());
    require(app.guide_.wanted=="rack-copy" && app.rackChannelSelection_.size()==1,"Clone still targets a group");
    const auto rowsBeforeCopy=app.document_.channels.size();
    rightClick();
    snapshot("rack-copy.png");
    require(app.guide_.popupCue && !app.guide_.observed,"The channel context menu should point to Clone");
    click(aim());
    require(app.document_.channels.size()==rowsBeforeCopy+1 && app.guide_.observed,"Did not clone a channel");
    go(2,4);
    doubleClick(aim());
    require(app.tempoTextEdit_ && !app.guide_.observed,"Opening BPM entry must not count as setting a tempo");
    replaceField("100");
    require(app.document_.bpm==100 && app.guide_.cue.contains(point("Next step")),"Tempo assignment was not detected");
    go(2,5);
    if(!app.metronome_)click(aim());
    require(app.metronome_ && !app.guide_.observed,"Metronome should prompt for switching off");
    click(aim());
    require(!app.metronome_ && app.guide_.cue.contains(point("Finish lesson")),"Metronome did not switch off");
    go(3,2);
    require(app.guide_.cue.contains(point("Open example")),"A project without MuseScore General needs an example");
    click(aim());loadExample();
    if(app.guide_.cue==app.guide_.launcher)click(aim());
    doubleClick(aim());
    const auto firstVoice=app.document_.channels.front().id;
    const auto oldSound=app.document_.channels.front().preset;
    require(app.guide_.wanted=="sound-select" && app.guide_.laneId==firstVoice && !app.guide_.observed,
            "Opening a channel alone does not change the sound");
    app.channelSettingsWindows_.at(firstVoice).open=false;
    frame();frame();
    require(!app.guide_.observed && app.guide_.wanted=="rack-sound","Closing the channel early should allow retry");
    doubleClick(aim());
    snapshot("rack-sound.png");
    click(aim());
    require(app.document_.channels.front().preset!=oldSound && app.guide_.wanted=="sound-listen","No preset change or audition cue");
    snapshot("rack-listen.png");
    click(aim());
    require(app.guide_.wanted=="sound-close" && !app.guide_.observed,"Missing exit from SoundFont preview");
    click(aim());
    require(!app.channelSettingsWindows_.at(firstVoice).open && app.guide_.observed,"Sound guide did not return to rack");
    keypress(gui::Key::Z,gui::ModCtrl);
    require(app.document_.channels.front().preset==oldSound,"Undo should restore the instrument");
    go(0,0);
    if(app.patternTransport_)click(aim());
    require(app.guide_.cue.contains(point("Next step")),"Loaded example should continue in SONG mode");
    click(aim());
    require(app.guide_.wanted=="play" && app.guide_.cue==app.guide_.target,"First session play cue");
    // Test the UI state transitions with no playback device.
    app.playing_=true;frame();frame();
    require(app.guide_.cue.contains(point("Next step")),"Play did not advance the first session");
    click(aim());
    require(app.guide_.wanted=="stop" && app.guide_.cue==app.guide_.target,"First session stop cue");
    app.playing_=false;frame();frame();
    app.playlistTool_=AppShell::RollTool::Delete;
    const auto songClips=app.document_.clips;
    click(aim());
    if(app.guide_.cue==app.guide_.launcher)click(aim());
    require(app.guide_.wanted=="list-pencil","Do not aim at a clip while the eraser is active");
    click(aim());
    require(app.guide_.wanted=="list-open-clip","Safe tool should point to a playable clip");
    snapshot("first-clip.png");
    doubleClick(aim());
    require(app.document_.clips==songClips && app.rollWin_.open && app.guide_.cue.contains(point("Next step")),
            "The first session must open a clip without modifying it");
    click(aim());
    app.lowMidi_=70;app.highMidi_=89;frame();frame();
    require(app.guide_.wanted=="roll-keys" && app.guide_.prompt && app.guide_.target==app.guide_.cue,
            "The guide must point to a playable key even when C4 is outside the viewport");
    snapshot("audition-visible.png");
    click(aim());
    require(app.guide_.observed && app.guide_.cue.contains(point("Finish lesson")),"No feedback after trying a key");
    go(14,0);
    if(app.guide_.cue.contains(point("Open example"))){click(aim());loadExample();}
    if(app.guide_.cue==app.guide_.launcher)click(aim());
    doubleClick(aim());frame();frame();
    snapshot("pitch-test-entry.png");
    require(app.guide_.wanted=="run-pitch" && !app.guide_.observed && !app.guide_.cue.empty(),
            "Opening the SoundFont should point to its pitch test");
    click(aim());
    const auto untilReport=std::chrono::steady_clock::now()+std::chrono::seconds(25);
    while(!app.guide_.observed && app.pluginPitchSession_ && std::chrono::steady_clock::now()<untilReport){
        app.tick();frame();
        std::this_thread::sleep_for(std::chrono::milliseconds(12));
    }
    require(app.guide_.observed,"Guided SoundFont pitch test did not return a report");
    go(14,1);
    click(aim());click(aim());
    require(app.oscilloscopeOpen_ && app.scopeDisplay_ && app.guide_.wanted=="play" && !app.guide_.observed,
            "The scope must ask to play before freezing");
    // Inject a captured buffer into the view. No input or output device is opened.
    app.scopeDisplay_->frames=512;frame();frame();
    click(aim());
    require(app.scopeDisplay_->frozen && !app.guide_.observed,"The guide did not ask to unfreeze the trace");
    click(aim());
    require(!app.scopeDisplay_->frozen && app.guide_.observed,"The scope remained frozen");
    go(14,2);
    click(aim());click(aim());
    require(app.spectrumOpen_ && !app.guide_.observed,"Opening analysis is not a measurement");
    click(aim());
    require(app.fileRequest_ && app.guide_.embedded,"No practice audio offered for spectrum");
    for(int i=0;i<3 && app.fileRequest_;++i)click(aim());
    snapshot("spectrum-start.png");
    require(!app.fileRequest_ && !app.spectrumPath_.empty() && !app.guide_.observed,"File selection was counted as analysis");
    click(aim());
    const auto untilSpectrum=std::chrono::steady_clock::now()+std::chrono::seconds(10);
    while(app.spectrumFuture_.valid() && std::chrono::steady_clock::now()<untilSpectrum){
        frame();std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    frame();frame();
    require(app.guide_.observed && app.spectrumResult_ && !app.spectrumResult_->peaks.empty(),"Spectrum guide missed the result");
    return 0;
}
} // namespace cw
