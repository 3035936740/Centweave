// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "ui/AppShell.h"
#include "ui/BeginnerGuide.h"
#include "ui/ExampleProjects.h"
#include "ui/FirstBarGuide.h"
#include "ui/MuseScoreGeneral.h"
#include "gui/Font.h"
#include "gui/MenuAppearance.h"
#include "gui/WindowTitleLayout.h"
#include <cstdio>
#include <cmath>
#include <algorithm>
#include <chrono>
#include <random>
#include <span>

namespace cw {
namespace {
using gui::Icon;
using gui::Rect;
enum class Gesture { Left, Right, Double, Drag, Range, Middle, Play, View, Wheel, ClearRange };
struct Step {
    std::string_view target;
    Gesture gesture;
    const char *title, *description;
    std::string_view menuItem{};
};
struct Chapter {
    Icon icon;
    int sample;
    const char *title;
    std::vector<Step> steps;
};
#include "ui/BeginnerGuideData.inc"

using examples::songs;
constexpr std::array gestures{"Left click","Right click","Double left click","Left drag","Shift + left drag",
                              "Middle drag","Left click / Space","Inspect","Mouse wheel","Shift + left click"};
const char *panelFor(std::string_view target) {
    if(target.starts_with("roll-"))return "Piano roll";
    if(target.starts_with("list-"))return "Playlist";
    if(target.starts_with("mix-"))return "Mixer";
    if(target.starts_with("rack-"))return "Channel rack";
    if(target.starts_with("score-"))return "Music Visualization";
    if(target=="link-advanced")return "Piano roll";
    if(target=="keyboard")return "Keyboard configuration...";
    return nullptr;
}
constexpr auto guideKey="beginner-guide";

// Diagram of the physical mouse. Only the relevant button lights up, twice for a double click.
void mouseHint(gui::DrawList &d,Rect r,Gesture gesture,gui::Rgba ink,gui::Rgba accent,float phase) {
    const auto x=r.cx(),y=r.cy();
    const auto key=gui::mix(accent,ink,phase<.18f || (gesture==Gesture::Double && phase>.28f && phase<.46f)?.7f:0.f);
    d.roundStroke({x-8,y-11,16,22},6,ink,1.3f);
    d.hline(x-7,x+7,y-1,ink);
    d.vline(x,y-10,y-1,ink);
    if(gesture==Gesture::Middle || gesture==Gesture::Wheel)
        d.roundFill({x-2,y-9,4,8},2,key);
    else if(gesture!=Gesture::View)
        d.roundFill({x+(gesture==Gesture::Right?1.f:-6.5f),y-9,5.5f,7},1.5f,key);
}

// Use the guide's draw list after its content clip is popped. This keeps the cue above
// editor windows, below popups, and completely outside input/hit testing.
void guideArrow(gui::Gui &ui,gui::DrawList &d,Rect target,Rect guide,Gesture gesture,
                std::string_view caption,bool local,bool done,const gui::DrawList *surface=nullptr) {
    if(target.empty() || ui.popupOpen())return;
    const float phase=float(std::fmod(ui.time(),1.25)/1.25);
    const float pulse=.5f-.5f*std::cos(6.2831853f*phase);
    const auto &theme=ui.theme();
    const auto dark=gui::rgba(22,19,17),white=gui::rgba(255,252,243);
    const auto gold=gui::rgba(255,188,72);
    const auto accent=gui::mix(gold,white,.32f*pulse);
    const Rect focus=target.grow(2);
    // On a very small work area a wide preview may have to extend under the
    // guide. Never draw its pulse on top of the guide's own controls.
    const auto outline=[&] {
        d.roundStroke(focus.grow(1),3,dark,3);
        d.roundStroke(focus,2,accent,2);
        d.roundStroke(focus.grow(1+6*phase),3,gui::withAlpha(gold,.65f*(1-phase)),2);
    };
    if(!local && focus.grow(8).overlaps(guide)) {
        // Subtract exactly the guide rectangle, including when only a
        // corner of the outer pulse reaches it.
        const auto screen=ui.screen();
        const Rect band{0,guide.y,screen.w,guide.h};
        for(auto visible:{screen.takeTop(guide.y),screen.cutTop(guide.bottom()),
                          band.takeLeft(guide.x),band.cutLeft(guide.right())}) {
            if(!visible.overlaps(focus.grow(8)))continue;
            d.pushClip(visible);
            outline();
            d.popClip();
        }
    } else outline();
    // A short pointer for controls within the guide, a labeled one elsewhere.
    const float width=local?0.f:ui.font().measure(caption,theme.fontSize)+44.f;
    const float distance=local?37.f:52.f;
    Rect badge;
    gui::Vec2 tip,dir;
    float best=-1e9f;
    for(const auto v:std::array<gui::Vec2,4>{{{-1,0},{1,0},{0,1},{0,-1}}}) {
        const gui::Vec2 edge{target.cx()+target.w*.5f*v.x,target.cy()+target.h*.5f*v.y};
        if(local && !ui.clip().contains(edge.x+v.x*(distance+4),edge.y+v.y*(distance+4)))continue;
        const float cw=v.x?width*.5f:0.f,ch=v.y?16.f:0.f;
        Rect box{edge.x+v.x*(distance+cw)-width*.5f,edge.y+v.y*(distance+ch)-16,width,32};
        if(!local) {
            if(v.y)box.x=std::clamp(box.x,5.f,std::max(5.f,ui.width()-width-5));
            else box.y=std::clamp(box.y,5.f,std::max(5.f,ui.height()-37));
            if(box.x<4 || box.right()>ui.width()-4 || box.y<4 || box.bottom()>ui.height()-4)continue;
        }
        const Rect shaft{std::min(edge.x,edge.x+v.x*distance)-8,std::min(edge.y,edge.y+v.y*distance)-8,
                        16+std::abs(v.x)*distance,16+std::abs(v.y)*distance};
        if(!local && (box.overlaps(guide) || shaft.overlaps(guide)))continue;
        auto score=(local && v.x==-1?5.f:v.y && target.y<85?3.f:v.x?2.f:1.f) - (box.contains(ui.mouse())?4.f:0.f);
        // Keep form labels and neighbouring actions (especially Record) readable.
        // Use their actual clipped text bounds, which change with locale and DPI.
        if(surface && !local) {
            for(const auto &cmd:surface->commands()) {
                if(cmd.type!=gui::DrawCmd::Text || cmd.rect.overlaps(target))continue;
                const auto text=cmd.rect.intersect(cmd.clip);
                if(!text.empty() && (box.overlaps(text) || shaft.overlaps(text)))score-=8.f;
                if(score<=best)break;
            }
        }
        if(score>best) {best=score;badge=box;tip=edge;dir=v;}
    }
    if(best>-1e8f) {
        const auto point=[&](float along,float side=0.f){
            return gui::Vec2{tip.x+dir.x*along-dir.y*side,tip.y+dir.y*along+dir.x*side};
        };
        const float a=5.f+6.f*pulse,tail=distance-(local?3.f:4.f);
        d.line(point(a+12),point(tail),dark,8);
        d.triangle(point(a-2),point(a+15,-10),point(a+15,10),dark);
        d.line(point(a+11),point(tail),gold,4);
        d.triangle(point(a),point(a+13,-7),point(a+13,7),gold);
        if(!local) {
            d.roundFill(badge,3,dark);
            d.roundStroke(badge,3,gold,1);
            if(gesture==Gesture::View || done)gui::drawIcon(d,done?Icon::Check:Icon::Info,badge.takeLeft(33).centered(16,16),gold);
            else mouseHint(d,badge.takeLeft(33),gesture,white,gold,phase);
            d.textIn(ui.font(),badge.cutLeft(33),caption,white,theme.fontSize);
        }
    }
    ui.requestRedraw(1./30);
}

struct Shortcut {const char *keys,*action;};
Shortcut tipShortcut(const Step &step) {
    const auto target=step.target;
    const std::string_view title=step.title;
    if(title=="Start from scratch")return {"Ctrl+N","New empty"};
    if(title=="Undo and recover")return {"Ctrl+Z","Undo"};
    if(step.menuItem=="Export")return {"Ctrl+R","Export"};
    if(target=="roll-quantize")return {"Alt+Q","Quantizer"};
    if(target=="roll-erase")return {"Ctrl+Z","Undo"};
    if(target=="import-wave")return {"F5","Playlist"};
    if(target=="scope")return {"Space","Play or pause"};
    if(target=="roll-color")return {"Shift+C","Select by color"};
    if(target=="roll-group")return {"E","Select"};
    if(target=="list-unloop" || target=="roll-unloop")return {"Shift + left click","Clear the range"};
    if(step.gesture==Gesture::Range)return {"Shift + left drag","Loop a passage"};
    if(title=="Split a clip")return {"C","Select the slice tool"};
    if(title=="Draw three notes" || title=="Place a pattern")return {"P","Select the pencil to draw"};
    if(target=="play" || target=="mode")return {"Space","Play or pause"};
    if(target=="auto-gain")return {"F6","Channel rack"};
    if(target=="audio-speed" || target=="midi-import")return {"F6","Channel rack"};
    if(target=="audio-fade" || target.starts_with("auto-") || step.menuItem=="Tempo map")return {"F5","Playlist"};
    if(target=="file" || target=="save-copy")return {"Ctrl+Shift+S","Save as..."};
    if(target.starts_with("score-"))return {"Space","Play or pause preview"};
    if(target.starts_with("roll-") || target.starts_with("link-") || target.starts_with("marker-") || target=="keyboard")return {"F7","Piano roll"};
    if(target.starts_with("list-") || target=="patterns")return {"F5","Playlist"};
    if(target.starts_with("mix-"))return {"F9","Mixer"};
    if(target.starts_with("rack-") || target=="add")return {"F6","Channel rack"};
    if(target=="view" || target.starts_with("browser-"))return {"F8","Browser"};
    if(!step.menuItem.empty())return {gestures[int(step.gesture)],step.menuItem.data()};
    return {gestures[int(step.gesture)],step.title};
}
}

void guidePopupArrow(gui::Gui &ui,gui::Rect area) {
    const float phase=float(std::fmod(ui.time(),1.25)/1.25);
    const auto ink=gui::mix(gui::rgba(255,180,50),gui::rgba(255,255,255),.5f-.5f*std::cos(6.2831853f*phase));
    auto &d=ui.dl();
    d.stroke(area,gui::rgba(23,17,13),3);
    d.stroke(area,ink,2);
    const float offset=2.f*std::sin(phase*6.2831853f);
    const float y=area.cy();
    const bool left=area.x-ui.clip().x>=32;
    const bool right=ui.clip().right()-area.right()>=32;
    if(left || right) {
        const float dir=left?-1.f:1.f;
        const float x=(left?area.x:area.right())+dir*(5+offset);
        const auto outline=gui::rgba(20,16,13);
        d.line({x+dir*11,y},{x+dir*22,y},outline,7);
        d.triangle({x-dir*2,y},{x+dir*13,y-9},{x+dir*13,y+9},outline);
        d.line({x+dir*10,y},{x+dir*22,y},ink,3);
        d.triangle({x,y},{x+dir*11,y-6},{x+dir*11,y+6},ink);
    } else {
        // Full-width choices start with their label, sometimes a single digit.
        // Put the pointer in the trailing padding to keep 3 and 5 readable.
        const float x=area.right()-4+offset;
        d.triangle({x,y-5},{x,y+5},{x-6,y},ink);
    }
    ui.requestRedraw(1./30);
}

void guideScrollArrow(gui::DrawList &draw,Rect box,bool down,float phase) {
    const float dir=down?1.f:-1.f;
    const float x=box.cx(),y=box.cy()+dir*(8+2*phase);
    const auto ink=gui::rgba(255,196,66);
    draw.fill(box,gui::rgba(30,23,17));
    // Use the same center for the shaft and the point. A filled rectangle
    // keeps the two edges symmetric even at the moving, subpixel end cap.
    constexpr float shaft=3;
    draw.fill({x-shaft*.5f,std::min(y-dir*16,y-dir*6),shaft,10},ink);
    draw.triangle({x,y},{x-7,y-dir*8},{x+7,y-dir*8},ink);
}

void markerGuideArrow(gui::Gui &ui,Rect target) {
    if(ui.clip().contains(target.cx(),target.cy()))
        guideArrow(ui,ui.dl(),target,{},Gesture::Left,{},true,false);
}

// The guide lives in the modal's own layer and stays above its scrolling form.
void AppShell::guideMarkerHeader(Rect area,bool building) {
    auto &state=guide_;
    const auto &chapter=chapters[state.section];
    const auto lesson=state.markerLesson;
    if(lesson==MarkerLesson::Build && building)guideGo(state.section,state.step+1);
    else if(lesson==MarkerLesson::Origin && state.lesson=="roll-ruler")guideGo(state.section,state.step+1);
    state.embedded=true;
    state.cue={};
    auto &ui=g();
    const auto &t=ui.theme();
    const auto heading=area.takeTop(24);
    const auto &current=chapter.steps[state.step];
    ui.label(heading.cutRight(196),std::string(L("Beginner guide"))+"  /  "+L(current.title),t.accent);
    if(state.markerLesson==MarkerLesson::Edt || state.markerLesson==MarkerLesson::Meantone) {
        const bool edt=state.markerLesson==MarkerLesson::Edt;
        if(ui.button("12 EDT",heading.takeRight(192).takeLeft(84),edt?gui::ButtonStyle::Accent:gui::ButtonStyle::Normal) && !edt)
            guideGo(state.section,state.step-1);
        if(ui.button(L("Meantone"),heading.takeRight(102),!edt?gui::ButtonStyle::Accent:gui::ButtonStyle::Normal) && edt)
            guideGo(state.section,state.step+1);
    }
    ui.dl().hline(area.x,area.right(),area.bottom()-3,t.separator);
}

void AppShell::guideMarkerCue(Rect area,const char *instruction,bool popup) {
    auto &state=guide_;
    if(!state.embedded || state.popupCue || (state.markerPrompt && !popup))return;
    state.markerPrompt=instruction;
    state.cue=area;
    state.popupCue=popup;
    if(!popup)return;
    auto &ui=g();
    const auto list=ui.popupContent();
    if(area.cy()<list.y || area.cy()>list.bottom()) {
        // Mark the scroll direction instead of outlining a hidden row
        // (which would appear to point at a different control underneath).
        const bool down=area.cy()>list.bottom();
        state.markerPrompt=down?"Scroll the menu down until the outlined option appears.":
                                "Scroll the menu up until the outlined option appears.";
        const auto edge=down?list.takeBottom(29):list.takeTop(29);
        const auto box=edge.cutRight(16).takeRight(26);
        state.cue=box;
        guideScrollArrow(ui.dl(),box,down,float(std::sin(ui.time()*5)));
        ui.requestRedraw(1./30);
    } else guidePopupArrow(ui,area);
}

void AppShell::guideGo(int section,int step) {
    auto &state=guide_;
    const auto &chapter=chapters[section];
    if(!state.open || state.section!=section)state.sample=std::max(0,chapter.sample);
    state.section=section;
    state.step=step;
    state.wanted=chapter.steps[step].target;
    const auto target=state.wanted;
    state.lesson=target;
    state.settings=target=="settings-workspace"?SettingsCue::Theme:
        target=="settings-midi"?SettingsCue::RefreshMidi:SettingsCue::Output;
    if(target=="keyboard")state.previousKeys=rollKeyboard_.pattern;
    state.comparedThree=false;
    state.laneId.clear();
    state.drawingPattern.clear();
    state.drawingChannel.clear();
    state.editNote.clear();
    state.notesAtStart=state.notesAdded=0;
    state.markerLesson=target=="marker-build"?MarkerLesson::Build:
        target=="marker-edt"?MarkerLesson::Edt:target=="marker-meantone"?MarkerLesson::Meantone:
        target=="marker-keys"?MarkerLesson::Keys:target=="marker-scala"?MarkerLesson::Scala:
        target=="marker-disable"?MarkerLesson::Disable:target=="marker-rtt"?MarkerLesson::Constraints:
        target=="marker-options" || target=="roll-ruler"?MarkerLesson::Origin:
        target=="list-ruler" && chapter.steps[step].menuItem=="scale"?MarkerLesson::Across:MarkerLesson::None;
    if(target.starts_with("marker-") && target!="marker-options")state.wanted="roll-ruler";
    state.lastMarkerPrompt=nullptr;
    state.beforeRecording={};
    state.armed=state.observed=false;
    state.unchanged=false;
    state.rollCue=RollCue::None;
    state.position=true;
    state.layer=nullptr;
    state.scroll=0;
    state.open=true;
    g().requestRedraw();
}

void AppShell::guidePrepare() {
    auto &s=guide_;
    s.prompt=nullptr;
    s.needsLinkExample=false;
    s.curvePoint=s.menuCue=false;
    s.avoid={};
    if(!s.beforeRecording.empty()) {
        s.wanted=s.beforeRecording;
        s.beforeRecording={};
    }
    if(s.lesson=="marker-options")s.wanted=markerDraft_?"marker-options":"roll-ruler";
    if(s.lesson=="list-section")s.wanted="list-ruler";
    if(s.lesson=="roll-menu"){
        s.wanted=keyboardConfigOpen_?"keyboard":"roll-menu";
        s.observed=keyboardConfigOpen_ && keyboardConfigPage_<2 && rollKeyboard_.tuning;
    }
    if(s.lesson=="keyboard" && s.armed && !keyboardConfigOpen_ && rollKeyboard_.pattern==s.previousKeys)s.observed=true;
    if(s.lesson=="list-open-clip")s.wanted=playlistTool_==RollTool::Draw || playlistTool_==RollTool::Select?
        "list-open-clip":"list-pencil";
    if(s.lesson=="project-tuning" && !s.observed){
        if(tuningOpen_) {
            if(s.wanted!="tuning-close")s.wanted="tuning-details";
        } else if(s.wanted=="tuning-close")s.observed=true;
        else if(!s.armed && projectPath_==pathToUtf8(base_/"example"/songs[s.sample]))s.wanted="reference-field";
        else s.wanted="tools";
    }
    if(s.lesson=="rack-copy")s.wanted=rackChannelSelection_.size()>1?"rack-name":"rack-copy";
    if(s.lesson=="save-copy")s.wanted="file";
    if(s.lesson.starts_with("settings-")){
        if(!basicSettingsOpen_ && s.settings==SettingsCue::Close)s.observed=true;
        s.wanted=basicSettingsOpen_ && g().isWindowFront("basic-settings")?"settings-panel":"options";
    }
    if(s.lesson.starts_with("browser-"))s.wanted=browserVisible_?s.lesson:"browser-show";
    if(s.lesson.starts_with("export-"))
        s.wanted=exportSettingsOpen_ && g().isWindowFront("export")?"export-options":"file";
    if(s.lesson=="roll-selectors")s.wanted=patternTransport_?"roll-selectors":"mode";
    if(s.lesson=="list-midway" || s.lesson=="list-loop")s.wanted=patternTransport_?"mode":s.lesson;
    if(s.wanted=="list-loop" && songs[s.sample]==examples::testament &&
       projectPath_==pathToUtf8(base_/"example"/examples::testament)) {
        // A saved range is the demonstration, not a completed exercise.
        if(!document_.loopRange || document_.loopStart!=Beat{examples::testamentLoopStart} ||
           document_.loopEnd!=Beat{examples::testamentLoopEnd})s.observed=false;
        s.wanted=document_.loopRange && !s.observed?"list-bgm-clear":"list-bgm";
    }
    // The completed chain is the song. Guide edits belong to the separate,
    // unplaced practice pattern. Point to the real selector without switching it.
    if(s.wanted=="roll-practice" || s.wanted=="roll-fifths" || (s.wanted=="mode" && s.lesson=="roll-port"))
        s.wanted=s.lesson;
    if(!s.observed && (s.wanted=="roll-link" || s.linkGestureLesson() || s.wanted=="roll-slide") &&
       patternIndex_<document_.patterns.size() && projectPath_==pathToUtf8(base_/"example"/examples::links)){
        const bool inspect=s.lesson=="roll-link";
        const auto id=inspect?examples::chainId:examples::practiceId;
        if(document_.patterns[patternIndex_].id!=id && std::ranges::find(document_.patterns,id,&Pattern::id)!=document_.patterns.end())
            s.wanted=inspect?"roll-fifths":"roll-practice";
        else if(s.lesson=="roll-port" && document_.patterns[patternIndex_].id==examples::practiceId && !patternTransport_)
            s.wanted="mode";
    }
    if(s.lesson=="roll-erase" && !s.editNote.empty() && !s.observed) {
        const auto part=std::ranges::find(document_.patterns,s.drawingPattern,&Pattern::id);
        if(part!=document_.patterns.end() && std::ranges::find(part->notes,s.editNote,&Note::id)!=part->notes.end()){
            s.observed=true;
            s.wanted=s.lesson;
        }else s.wanted="note-undo";
    }
    if(s.lesson=="roll-properties"){
        if(noteInspectorOpen_ && selectedNote())s.wanted=s.armed?"note-close":"note-length";
        else {
            s.wanted=s.lesson;
            if(s.armed)s.observed=true;
        }
    }
    if(s.lesson=="rack-light" || s.lesson=="rack-dark" || s.lesson=="mix-mute" || s.lesson=="list-light"){
        const bool pair=s.lesson=="rack-dark";
        const bool rack=s.lesson.starts_with("rack-");
        const auto solos=rack?std::size_t(std::ranges::count(document_.channels,true,&Channel::solo)):
            s.lesson=="list-light"?document_.arrangementSoloRows.size():
            std::size_t(std::ranges::count(std::span(document_.mixer).subspan(1),true,&MixerStrip::solo));
        s.wanted=s.lesson;
        if(!solos && s.armed)s.observed=true;
        else if(!s.observed) {
            if(solos==(pair?2u:1u))s.armed=true;
            if(pair){
                if(!solos)s.wanted="rack-light";
                else if(solos==1)s.wanted=s.armed?"rack-restore":"rack-dark";
                else s.wanted="rack-remove";
            }
            if(s.wanted=="rack-dark")s.prompt="Left-click the dark light. This adds a second instrument without muting the first one.";
            else if(s.wanted=="rack-remove")s.prompt="Two or more lights are on. Left-click one lit light to remove just that instrument.";
            else if(solos==1)s.prompt="Right-click the only lit light again to leave solo. Left-clicking it would mute everything.";
            else s.prompt="Right-click the highlighted light once. Only this row will play. Keep the other lights off for now.";
            if(rack && rackFilter_ && document_.channels.size()>1)s.wanted="rack-filter";
        }
    }
    if(s.lesson=="list-place" || s.lesson=="list-move" || s.lesson=="list-cut"){
        s.rollCue=RollCue::None;
        const bool cut=s.lesson=="list-cut";
        s.wanted=s.lesson;
        if(!s.observed) {
            if(s.lesson=="list-place" && playlistPickerTab_!=PlaylistPickerTab::Patterns)s.wanted="list-picker";
            else if(cut && playlistTool_!=RollTool::Slice)s.wanted="list-scissors";
            else if(!cut && playlistTool_!=RollTool::Draw)s.wanted="list-pencil";
        }
    }
    if(s.lesson=="record-take") {
        if(recordingOpen_) {
            if(recorder_ || recordingFuture_.valid())s.unchanged=true;
            s.wanted=recorder_?"record-stop":s.unchanged?"record-close":"record-start";
            s.armed=true;
        } else {
            if(s.armed)s.observed=true;
            s.wanted="tools";
        }
    }
    if(s.lesson=="midi-import")s.wanted=s.observed?"roll-note":"midi-import";
    if(s.lesson=="import-wave")s.wanted="add";
    if(s.lesson=="spectrum")s.wanted=spectrumOpen_?"spectrum":"tools";
    if(s.lesson=="scope"){
        s.wanted=!oscilloscopeOpen_?"tools":playing_ || (rollPreview_ && auditioning_) ||
            (scopeDisplay_ && scopeDisplay_->frames)?"scope":"play";
    }
    if(s.lesson=="rack-sound" && !s.observed) {
        const auto voice=std::ranges::find_if(document_.channels,[&](const Channel &c){return general::matches(c,base_);});
        if(voice==document_.channels.end()) {
            s.laneId.clear();
            s.wanted="rack-sound";
        } else {
            if(s.laneId!=voice->id)s.wanted="rack-sound";
            s.laneId=voice->id;
            const auto window=channelSettingsWindows_.find(s.laneId);
            if(window!=channelSettingsWindows_.end() && window->second.open) {
                if(!s.wanted.starts_with("sound-"))s.wanted="sound-select";
            } else if(s.wanted=="sound-close")s.observed=true;
            else s.wanted=rackFilter_ && voice->rackGroup!=*rackFilter_?"rack-filter":"rack-sound";
        }
    }
    if(s.lesson=="rack-test"){
        // Use a SoundFont for the guided test. No third-party instrument
        // or plug-in calibration is required to follow the exercise.
        const auto voice=std::ranges::find(document_.channels,"sf2",&Channel::kind);
        s.laneId=voice==document_.channels.end()?std::string{}:voice->id;
        const auto window=channelSettingsWindows_.find(s.laneId);
        s.wanted=(playing_ || paused_ || rollPreview_)?"stop":
            window!=channelSettingsWindows_.end() && window->second.open?"run-pitch":
            rackFilter_ && voice!=document_.channels.end() && voice->rackGroup!=*rackFilter_?"rack-filter":"rack-test";
    }
    if(s.lesson=="mix-strip")s.wanted=builtinEffectsOpen_?"fx-reverb":
        mixerSelection_==1 || document_.mixer.size()<2?"mix-effect":"mix-strip";
    if(s.lesson.starts_with("audio-")) {
        const Clip *clip=nullptr;
        for(const auto &c:document_.clips) {
            if(!c.audioSource)continue;
            if(!clip || c.id==clipSelection_)clip=&c;
        }
        s.laneId=clip?clip->channelId:std::string{};
        if(s.lesson=="audio-speed") {
            const auto editor=channelSettingsWindows_.find(s.laneId);
            s.wanted=editor!=channelSettingsWindows_.end() && editor->second.open?"sample-speed":"rack-sampler";
            if(s.wanted=="rack-sampler" && rackFilter_ && clip &&
               std::ranges::none_of(document_.channels,[&](const Channel &c){
                   return c.id==s.laneId && c.rackGroup==*rackFilter_;
               }))s.wanted="rack-filter";
        } else if(clip && clipSelection_==clip->id)
            s.wanted=partPropertiesOpen_?"part-fade":"list-properties";
        else s.wanted=(playlistTool_==RollTool::Draw || playlistTool_==RollTool::Select)?"list-wave":"list-pencil";
    }
    if(s.lesson.starts_with("link-")){
        s.wanted="link-advanced";
        if(s.lesson=="link-adaptive" && linkSnap_.settings.adaptiveMode && !s.observed) {
            s.rollCue=RollCue::None;
            const bool roll=rollWin_.open && !document_.patterns[patternIndex_].audioClip;
            if(roll && adaptiveMode() && noteSelection_.size()>=2 &&
               !adaptive_.dismissed && !selecting_)s.wanted="adaptive-preview";
            else if(!roll || noteSelection_.size()<2 || selecting_)s.wanted="roll-group";
            else s.wanted="roll-adaptive";
        }
    }
    if(!s.lesson.starts_with("auto-"))return;
    if(s.lesson=="auto-tempo") {
        s.wanted=tempoOpen_?"tempo-edit":"view";
        return;
    }
    const bool watch=s.lesson=="auto-watch";
    const AutomationLane *best=nullptr;
    int rank=0;
    for(const auto &lane:document_.automation) {
        if(lane.points.empty())continue;
        const bool shown=automationVisible_ && (!automationLaneId_.empty()?automationLaneId_==lane.id:
            automationParameter_==0 && channelIndex_<document_.channels.size() &&
            lane.channelId==document_.channels[channelIndex_].id && lane.parameter=="gainDb");
        const int r=watch ? (lane.parameter=="pedal:sustain"?6:lane.parameter=="pedal:soft"?5:
            lane.parameter==Document::referenceAutomationKey?4:0) :
            lane.parameter=="gainDb" && !lane.channelId.empty() ? (shown?3:lane.id==s.laneId?2:1) : 0;
        if(r>rank){best=&lane;rank=r;}
    }
    s.laneId=best?best->id:std::string{};
    if(watch) {
        if(!best || patternTransport_)s.armed=s.observed=false;
        else if(s.armed && !playing_)s.observed=true;
        s.wanted=!best?"list-pedal":patternTransport_?"mode":!playing_?"play":"list-pedal";
        if(s.wanted=="mode")s.prompt="Click the PAT / SONG switch once. SONG plays all the blocks in the playlist together.";
        if(s.wanted=="play")s.prompt="Click Play or press Space. Watch the line as it crosses the automation clip.";
    } else if(!best || s.lesson=="auto-gain") {
        if(rank==3)s.observed=true;
        s.wanted="rack-gain";
        s.prompt="Right-click the second knob under a channel name. Choose Create automation clip to edit its volume.";
    } else if(rank==3)s.wanted="list-curve";
    else if(playlistTool_==RollTool::Delete || playlistTool_==RollTool::Mute || playlistTool_==RollTool::Slice) {
        s.wanted="list-pencil";
        s.prompt="Click the pencil first so the next click opens the clip safely.";
    } else {
        s.wanted="list-volume";
        s.prompt="Click the channel volume clip in the playlist. Check its name above the curve. Leave BPM and the pedal lanes alone.";
    }
}

void AppShell::guideCloseButton(Rect window) {
    namespace wt=gui::windowTitle;
    guide_.avoid=window;
    guide_.target={window.right()-wt::frame-wt::closeRight-wt::closeSize,window.y+wt::frame+wt::closeY,
                   wt::closeSize,wt::closeSize};
    guide_.layer=&g().dl();
}

void AppShell::guidePopupCue(Rect area,const char *instruction,bool nested) {
    auto &s=guide_;
    if(!s.open || s.observed || (s.popupCue && !nested))return;
    s.popupCue=true;
    s.target=area.intersect(g().clip());
    s.layer=&g().dl();
    s.prompt=instruction;
    guidePopupArrow(g(),area);
}

void AppShell::guideMenuChoice(const char *instruction,bool nested) {
    auto &s=guide_;
    if(!s.open || s.observed || (s.popupCue && !nested))return;
    auto &ui=g();
    auto row=ui.popupContent().takeTop(gui::menuItemHeight);
    row.y=ui.menuCursor();
    s.menuCue=s.popupCue=true;
    s.target=row.intersect(ui.clip());
    s.layer=&ui.dl();
    s.prompt=instruction;
}

void AppShell::guideMenu() {
    for(int i=0;i<int(std::size(chapters));++i) {
        if(i==2 || i==6 || i==9)g().menuSeparator();
        const auto &chapter=chapters[i];
        if(g().menuItem(L(chapter.title),{},guide_.open && guide_.section==i,true,chapter.icon))
            guideGo(i,0);
    }
}

void AppShell::guideTip() {
    // Reuse real exercises as tips, with a direct route to the corresponding step.
    static const auto tips=[] {
        std::vector<std::pair<int,int>> result;
        for(int i=0;i<int(std::size(chapters));++i)
            for(int j=0;j<int(chapters[i].steps.size());++j)
                if(chapters[i].steps[j].gesture!=Gesture::View)result.emplace_back(i,j);
        return result;
    }();
    auto &ui=g();
    if(!guide_.helpOpen || guide_.tip<0) {
        static std::mt19937 random{unsigned(std::chrono::steady_clock::now().time_since_epoch().count())};
        const int last=guide_.tip;
        guide_.tip=std::uniform_int_distribution<int>(0,int(tips.size())-1-(last>=0))(random);
        if(last>=0 && guide_.tip>=last)++guide_.tip;
    }
    const auto [section,index]=tips[guide_.tip];
    const auto &step=chapters[section].steps[index];
    const auto &t=ui.theme();
    const auto text=L(step.description);
    const float height=ui.wrappedHeight(ui.popupContent().w-24,text,t.smallFont);
    constexpr std::array<Shortcut,4> pan{{
        {"Middle drag","Pan the editor view"},{"Ctrl+wheel","Zoom the time axis at the pointer"},
        {"Alt+wheel","Change the vertical zoom"},{"Shift+wheel","Scroll horizontally in time"}}};
    constexpr std::array<Shortcut,3> quantize{{
        {"Alt+Q","Open the Quantizer and preview changes"},{"Ctrl+Q","Quick quantize using the current grid"},
        {"Shift+Q","Quantize note starts only"}}};
    const Shortcut single=tipShortcut(step);
    const auto hints=step.gesture==Gesture::Middle?std::span<const Shortcut>(pan):
        step.target=="roll-quantize"?std::span<const Shortcut>(quantize):std::span<const Shortcut>(&single,1);
    const auto row=ui.menuRow(height+81+26*float(hints.size()-1));
    const auto action=ui.behavior(ui.id("daily-tip"),row);
    if(action.hovered)ui.dl().fill(row,t.panelLight);
    const auto box=row.shrink(10,4);
    ui.label(box.takeTop(20),std::string(L("Random tip"))+"  /  "+L(step.title),t.accent);
    ui.textWrapped(box.cutTop(21).takeTop(height),text,t.text,t.smallFont);
    float keyWidth=46;
    for(const auto &hint:hints)keyWidth=std::max(keyWidth,ui.font().measure(L(hint.keys),t.smallFont)+18);
    auto line=box.cutTop(height+25).takeTop(23);
    for(const auto &hint:hints) {
        const auto key=line.takeLeft(keyWidth);
        ui.panel(key,t.panelInset,t.border);
        ui.label(key,L(hint.keys),t.accent,t.smallFont,gui::Align::Center);
        ui.label(line.cutLeft(keyWidth+9),L(hint.action),t.text,t.smallFont);
        line.y+=26;
    }
    ui.label(box.takeBottom(18),L("Practice this step"),t.textDim,t.smallFont,gui::Align::Right);
    if(action.clicked) {
        ui.closeAllPopups();
        guideGo(section,index);
    }
}

void AppShell::guideClearRange(Rect ruler,float start,float end) {
    // Shift-click is valid anywhere in the ruler. Prefer the shaded part,
    // above the marker labels, even when the start is scrolled out of view.
    if(ruler.w<32)return;
    const float x=std::clamp((std::max(ruler.x,start)+std::min(ruler.right(),end))*.5f,
                              ruler.x+16,ruler.right()-16);
    guideMark(guide_.wanted,{x-14,ruler.y+2,28,std::min(16.f,ruler.h-2)});
}

void AppShell::guideRollCue(RollCue cue,Rect area) {
    auto &ui=g();
    guide_.rollCue=cue;
    if(cue==RollCue::Quantizer){
        area=ui.popupContent().takeTop(gui::menuItemHeight);
        area.y=ui.menuCursor();
    }
    guide_.target=area.intersect(ui.clip()).intersect(ui.screen());
    if((cue==RollCue::Apply || cue==RollCue::NoChanges || cue==RollCue::CancelEmpty) &&
       guide_.target.h<area.h-1)guide_.target={};
    guide_.layer=&ui.dl();
    if(cue==RollCue::Swatch)guidePopupArrow(ui,area);
}

// Called at the real control, in its own layer and clipping context. No duplicate
// widgets or simulated input. A gesture is feedback, never proof of a project edit.
void AppShell::guideMark(std::string_view name, Rect area) {
    auto &state=guide_;
    if(!state.open)return;
    auto &ui=g();
    if(name.starts_with("menu/")) {
        const auto &step=chapters[state.section].steps[state.step];
        const auto item=state.lesson=="marker-options" ? "scale" : step.menuItem;
        const bool addFirst=(item=="Edit marker" && !state.menuCue && name=="menu/scale");
        if((item!=name.substr(5) && !addFirst) || ui.modalOpen())return;
        // Use the menu's current cursor so translated and scrolled menus stay aligned.
        auto row=ui.popupContent().takeTop(gui::menuItemHeight);
        row.y=ui.menuCursor();
        state.menuCue=true;
        state.target=row.intersect(ui.clip());
        state.layer=&ui.dl();
        if(ui.released(0) && ui.hoverable(row) && row.contains(ui.pressPosition(0)) &&
           state.markerLesson==MarkerLesson::None && state.lesson!="record-take" &&
           state.lesson!="import-wave" && state.lesson!="auto-tempo" && state.lesson!="scope" && state.lesson!="spectrum" &&
           state.lesson!="save-copy" && state.lesson!="list-section" && state.lesson!="project-tuning" &&
           state.lesson!="roll-menu" && !state.lesson.starts_with("export-") &&
           !state.lesson.starts_with("settings-"))
            state.observed=true;
        return;
    }
    if(state.wanted!=name || state.layer)return;
    if(name=="export-options" && area.intersect(ui.clip()).h<area.h-1)return;
    area=area.intersect(ui.clip()).intersect(ui.screen());
    if(area.w<2 || area.h<2)return;
    state.target=area;
    state.layer=&ui.dl();
    if(name.starts_with("record-") || name=="part-fade" || name=="sample-speed" || name=="tempo-edit" || name=="keyboard")
        state.avoid=ui.windowContent();
    if(name=="list-bgm" || name=="list-bgm-clear")return;
    if(state.observed || ui.modalOpen() || ui.focusLost() || !chapters[state.section].steps[state.step].menuItem.empty() ||
       name.starts_with("record-") || name=="link-advanced" || state.lesson=="link-adaptive" || state.lesson.starts_with("auto-") ||
       state.lesson=="rack-test" || state.lesson=="rack-sound" || state.lesson=="scope" || state.lesson=="spectrum" ||
       name=="list-new-pattern" || name=="list-picker" || name=="list-pencil" || state.lesson=="roll-selectors" ||
       (name=="mode" && state.lesson!="mode") ||
       state.lesson=="mix-strip" || name=="mix-level" || name=="mix-pan" || name=="rack-route" ||
       name=="rack-add" || name=="rack-file" || name=="rack-preview" || state.lesson=="rack-copy" ||
       state.linkGestureLesson() || name=="roll-link" || name=="roll-slide" || name=="roll-snap" ||
       name=="roll-practice" || name=="roll-fifths" || (name=="mode" && state.lesson=="roll-port") ||
       state.lesson=="roll-grid-size" || state.lesson=="roll-properties" || name=="note-undo" ||
       state.lesson=="rack-light" || state.lesson=="rack-dark" || name=="list-light" || name=="mix-mute" ||
       state.lesson=="list-place" || state.lesson=="list-move" || state.lesson=="list-cut" ||
       name.starts_with("score-") || name.starts_with("browser-") || name=="tempo" || name=="click" ||
       state.lesson.starts_with("audio-") || state.lesson=="record-take" ||
       state.markerLesson!=MarkerLesson::None)return;
    const auto gesture=chapters[state.section].steps[state.step].gesture;
    const bool over=ui.hoverable(area);
    if(gesture==Gesture::View)return;
    if(gesture==Gesture::Play && !ui.keyboardCaptured() && !ui.popupOpen() && ui.keyDownAny(gui::Key::Space))
        state.observed=true;
    if(gesture==Gesture::Wheel) {
        state.observed=over && ui.wheel().y!=0;
    } else if(gesture==Gesture::Double) {
        state.observed=over && ui.doubleClicked();
    } else {
        const int button=gesture==Gesture::Right?1:gesture==Gesture::Middle?2:0;
        if(ui.pressed(button))state.armed=over && (gesture!=Gesture::Range || ui.shift());
        if(state.armed && ui.released(button)) {
            const auto start=ui.pressPosition(button);
            const bool drag=gesture==Gesture::Drag || gesture==Gesture::Middle || gesture==Gesture::Range;
            state.observed=drag?std::abs(start.x-ui.mouse().x)+std::abs(start.y-ui.mouse().y)>4:area.contains(ui.mouse());
            state.armed=false;
        }
    }
    if(state.observed)ui.requestRedraw();
}

void AppShell::guidePanel() {
    auto &state=guide_;
    if(!state.open || state.embedded || fileRequest_)return;
    auto &ui=g();
    const auto &t=ui.theme();
    // Menu targets are registered before menuItem paints its hover background,
    // icon and shortcut. Finish the cue on that same layer, in the left gutter.
    if(state.layer && ui.popupOpen() && (state.menuCue || state.rollCue==RollCue::Quantizer) &&
       state.target.h>=12) {
        auto &draw=*state.layer;
        const auto row=state.target;
        const auto glow=.5f+.5f*std::sin(float(std::fmod(ui.time(),1.25))*5.02655f);
        const auto ink=gui::mix(t.accent,gui::rgba(255,252,243),glow*.45f);
        draw.fill(row,gui::withAlpha(t.accent,.08f+.09f*glow));
        draw.stroke(row,ink,1);
        const float x=row.x-1,y=row.cy();
        draw.triangle({x-1,y-8},{x-1,y+8},{x+7,y},gui::rgba(22,19,17));
        draw.triangle({x,y-6},{x,y+6},{x+6,y},ink);
        ui.requestRedraw(1./30);
    }
    const auto &chapter=chapters[state.section];
    const auto &step=chapter.steps[state.step];
    const auto target=state.wanted;
    const auto *panel=panelFor(target);
    const bool scratch=chapter.sample<0;
    const bool busy=recorder_ || midiTake_ || pluginTake_ || exportFuture_.valid() || projectAudioLoad_ || addedAudioPending_;
    const bool playing=playing_ || (rollPreview_ && auditioning_);
    const bool practice=state.practiceProject==midiInputProject_;
    const bool firstBar=target=="roll-first";
    const bool quantizing=target=="roll-quantize" && quantizePopupOpen_;
    const bool loopSwitch=target=="list-unloop" && !document_.loopRange && (loop_ || loopRangeActivation_);
    const bool popupHint=state.menuCue || state.popupCue || state.rollCue==RollCue::Quantizer || state.rollCue==RollCue::Swatch;
    const bool intro=chapter.icon==Icon::Play;
    const auto bar=firstBar && practice ? firstBarGuide(document_,patternIndex_,channelIndex_) : FirstBarGuide{};
    const auto *window=loopSwitch?nullptr:target=="keyboard"?"roll-keyboard-config":target=="part-fade"?"part-properties":
        target=="note-length" || target=="note-close"?"note-inspector":target=="fx-reverb"?"builtin-effects":
        target=="adaptive-preview"?"adaptive-ji":
        quantizing?"quantize":target.starts_with("list-")?"playlist":target.starts_with("rack-")?"rack":
        target.starts_with("roll-") || target=="link-advanced"?"roll":target.starts_with("mix-")?"mixer":
        target.starts_with("score-")?"score-preview":nullptr;
    // Resolve the actual exposed control before drawing the floating guide. A covered
    // editor needs its toolbar button first, even when its open flag is already true.
    const bool front=window && ui.isWindowFront(window);
    Rect spot=state.target;
    if(window && !front && state.layer && !popupHint) {
        const auto wanted=ui.id(window);
        if(ui.fileDropLayerAt({spot.cx(),spot.cy()})!=wanted)spot={};
    }
    enum class Cue { Control, Launcher, Panel, Project, Previous, Next, Restart, None };
    auto cue=Cue::Control;
    auto gesture=step.gesture;
    std::string message=L(step.description);
    std::string status=L("Follow the arrow");
    std::string caption;
    // Match the scrollbar in Gui::endScroll. A wheel gesture on the bar
    // can't accidentally change a hidden field or a control under the cue.
    auto scrollCue=[&](bool down) {
        const auto track=state.avoid.shrink(1).takeRight(9);
        spot=down?track.takeBottom(36):track.takeTop(36);
        gesture=Gesture::Wheel;
        caption.clear();
    };
    auto success=[&](const char *reason){
        cue=Cue::Next;
        if(reason)message=L(reason);
        status=L("Done");
    };
    const bool watch=state.lesson=="auto-watch";
    const bool audio=state.lesson.starts_with("audio-");
    const bool midi=state.lesson=="midi-import";
    const bool browseSample=state.lesson=="browser-preview";
    const bool linkExample=(state.linkGestureLesson() || target=="roll-slide") && !state.observed && state.needsLinkExample;
    const bool pitchExample=state.lesson=="rack-test" && state.laneId.empty();
    const bool soundExample=state.lesson=="rack-sound" && state.laneId.empty();
    // The preceding exercise exports just two bars. Starting at bar 5 of
    // that project would make an otherwise correct lesson entirely silent.
    const bool shortSong=state.lesson=="list-midway" &&
        std::ranges::none_of(document_.clips,[](const auto &clip){return clip.start.value()+clip.length.value()>=32;});
    const bool bgmExample=state.lesson=="list-loop" && songs[state.sample]==examples::testament;
    const bool useSample=bgmExample || shortSong || soundExample || pitchExample || (state.step==0 && (intro || chapter.icon==Icon::Tuning || state.lesson=="marker-build" || target=="roll-link")) || (watch && state.laneId.empty()) ||
        (audio && state.laneId.empty());
    if(recordingOpen_) {
        gesture=Gesture::Left;
        message=L(recorder_?"Click Stop and add take when you are finished. Close the recording window before playing the result.":
            recordingFuture_.valid()?"Finishing recording...":
            target=="record-start"?"Check the input and click Start recording. To skip recording, click Close. Play and PAT / SONG work again after you close this window.":
            target=="record-close" && state.prompt?state.prompt:
            "Click Close at the bottom of Record audio. Play, Space and PAT / SONG are disabled until this window closes.");
        if(spot.empty() && state.prompt && !state.avoid.empty() && (target=="record-start" || target=="record-stop")) {
            scrollCue(true);
            message=L(state.prompt);
        } else if(spot.empty()){cue=Cue::None;status=L("Record audio");}
    } else if(state.lesson=="add"){
        if(state.observed)success("The new instrument has its own channel. Double-click the name to open its settings.");
        else if(!pluginImports_.empty() || busy){
            cue=Cue::None;
            message=L("Wait for the instruments to load. You do not need to click again.");
        } else if(state.popupCue && state.prompt)message=L(state.prompt);
    } else if(state.menuCue && !state.popupCue && ui.popupOpen()) {
        gesture=Gesture::Left;
        status=L("Follow the arrow");
        if(state.lesson=="project-tuning")message=L("Click Tuning to open the project grid.");
        else if(state.lesson=="list-section")message=L("Click Add text marker. A box opens for the section name.");
        else if(state.markerLesson!=MarkerLesson::None)
            message=L((step.menuItem=="Edit marker" && rulerMarkerMenuTarget_ && !rulerMarkerMenuTarget_->hitId.empty())?
                      "Click Edit marker to open the highlighted scale.":"Click Scale and tuning in the menu.");
    } else if(state.lesson=="list-section" && state.observed)
        success("Look for your label on the ruler. Drag the label to move it or right-click to edit or delete it.");
    else if(state.markerLesson==MarkerLesson::Constraints && state.observed)
        success("Draft closed. Use tuning returns a result to Interval mapping. To save it, choose Use mapping and then Apply on the marker.");
    else if(state.markerLesson==MarkerLesson::Disable && state.observed)
        success("Hidden degrees keep their original positions in the tuning. Existing notes keep their pitch. Save the selection with the project or an appearance preset.");
    else if(state.markerLesson==MarkerLesson::Scala && state.observed)
        success("Your scale is on the ruler. Right-click it to edit. Export the pitches as Scala and save colors separately with Export preset.");
    else if(state.markerLesson!=MarkerLesson::None && state.observed)
        success("The marker is on the ruler. Right-click its label to edit it again.");
    else if(state.lesson=="marker-options" && !markerDraft_) {
        gesture=Gesture::Right;
        message=L("Right-click the highlighted ruler position, then choose Scale and tuning.");
    } else if(state.markerLesson!=MarkerLesson::None && state.prompt)message=L(state.prompt);
    else if(midi) {
        if(!state.observed) {
            cue=Cue::Project;
            if(busy)message=L("Wait for the instruments to load. You do not need to click again.");
        } else if(rollWin_.open && front)success("Check the notes in the piano roll. Ctrl+Z undoes the import. With a scale file, each imported instrument gets a marker at beat zero. Without a KBM, check the root and starting key before importing.");
        else message=L("MIDI imported. Click the piano roll button or press F7 to check the notes.");
    } else if(target=="roll-practice" || target=="roll-fifths") {
        gesture=Gesture::Left;
        message=L(state.prompt?state.prompt:target=="roll-practice"?
            "Click the pattern name above the notes. Choose Practice to edit a separate pair without changing the fifths in SONG.":
            "Click the pattern name above the notes. Choose Pythagorean Fifths to see the full chain.");
    } else if(linkExample && !projectAudioLoad_) {
        cue=Cue::Project;
        message=L(target=="roll-slide"?"Open Pitch-Links.cwv and choose Practice, or zoom in until the small triangles are visible.":
            target=="roll-port"?
            "You need two free notes. Zoom out or open Pitch-Links.cwv and choose Practice. Its last two notes are unlinked.":
            "Open Pitch-Links.cwv below for a connected pair, or scroll to a suitable note in your own project.");
    } else if(useSample && (audio || watch || pitchExample || soundExample || projectPath_!=pathToUtf8(base_/"example"/songs[state.sample])) && !projectAudioLoad_) {
        cue=Cue::Project;
        message=L(bgmExample?"Open False-Testament.cwv below to practice looping a BGM. Save your changes first if prompted.":
            shortSong?"This exercise needs bars 5 to 9. Save your changes, then click Open example below for a longer song.":
            soundExample?"Open example.cwv below to try the built-in sounds. Save any changes to your project first.":
            pitchExample?"This exercise uses a SoundFont. Open the Bach example below to test its harpsichord.":
            audio?"This project has no placed audio clips. Open Audio-Clips.cwv below to practice with a real waveform.":
            songs[state.sample]==examples::bumblebee?"Open Flight of the Bumblebee below to practice with 22 EDO. Save your changes first if prompted.":
            watch?step.description:"Click Open example below. If asked to save your work, save it first. Colored blocks will appear in the playlist.");
    } else if((useSample || linkExample) && projectAudioLoad_) {
        cue=Cue::None;
        status=L("Preparing audio");
        message=L("Wait for the instruments to load. You do not need to click again.");
    } else if(state.lesson=="project-tuning") {
        if(state.observed)success("Next you can add a tuning change at a particular bar.");
        else if(target=="tools")message=L("Click Tools at the top. Look for Tuning in the menu.");
        else if(target=="reference-field"){
            gesture=Gesture::View;
            caption=L("A4 Hz");
            message=L("Hover over A4 beside the time signature without dragging. Flight of the Bumblebee uses 440 Hz.");
        }else if(state.prompt) {
            message=L(state.prompt);
            if(target=="tuning-details" && !tuningPatternScope_ && !state.popupCue) {
                gesture=Gesture::View;
                caption=L("Project pitch grid");
            }
        }
    } else if(target=="rack-filter") {
        gesture=Gesture::Left;
        message=L(state.popupCue?"Choose All channels at the top of the list.":
                  "A filter is hiding some instruments. Click the group name at the top of the channel rack.");
    } else if(state.lesson=="rack-sound"){
        if(state.observed)success("The instrument changed. Your notes stayed in place. Ctrl+Z restores the previous sound.");
        else if(target=="rack-sound")message=L("Double-click the highlighted name in the channel rack to open MuseScore General.");
        else {
            gesture=Gesture::Left;
            if(state.prompt)message=L(state.prompt);
            else if(spot.empty()){
                gesture=Gesture::Wheel;
                message=L("Scroll until the highlighted control is visible.");
            }
        }
    } else if(state.lesson=="rack-test"){
        if(state.observed)success("The report is ready. Check the measured pitch and deviation for each note. Close the test window after reading.");
        else if(target=="stop"){
            gesture=Gesture::Left;
            message=L("Click Stop before the pitch test. Pausing alone keeps the instrument busy.");
        }else if(target=="run-pitch"){
            gesture=Gesture::Left;
            message=L(state.prompt?state.prompt:"Bring Channel settings to the front and scroll to Pitch accuracy test.");
            if(spot.empty()){cue=Cue::None;status=L("Pitch accuracy test");}
        }else message=L("Double-click this SoundFont channel name to open its settings.");
    } else if(state.lesson=="spectrum"){
        if(state.observed)success("The spectrum is ready. Scroll down to the peak list and read the frequency and level for each row.");
        else if(target=="spectrum"){
            if(spectrumFuture_.valid()){cue=Cue::None;status=L("Analyzing in background...");}
            message=L(state.prompt?state.prompt:"Scroll up in Spectrum analysis to choose an audio file.");
        }
    } else if(state.lesson=="scope"){
        if(state.observed)success("The live waveform is moving again. Press Space to pause, then close the oscilloscope.");
        else if(target=="play")message=L("Click Play or press Space. Wait for a waveform in the oscilloscope.");
        else if(target=="scope")message=L(state.prompt?state.prompt:"Wait for sound. If the display stays empty, check the selected pattern and audio output.");
    } else if(audio) {
        if(state.observed)success(state.lesson=="audio-speed"?"Playback speed changed. Set it back to 1.00 or press Ctrl+Z before the next exercise.":
            "A volume curve was created for the audio clip. Press Space to listen or Ctrl+Z to undo.");
        else {
            gesture=target=="rack-sampler" || target=="sample-speed"?Gesture::Double:Gesture::Left;
            message=L(target=="rack-sampler"?"Double-click the sampler name in the channel rack to open its settings.":
                target=="sample-speed"?"Double-click Playback speed, type 0.9 and press Enter. Listen to the clip and check its length.":
                target=="list-pencil"?"Click the pencil first so the next click opens the clip safely.":
                target=="list-properties"?"Click the gear in the playlist toolbar to open Part properties.":
                target=="part-fade"?"Set Fade length in beats, then click Create fade in. You can also use Create fade out.":
                "Left-click the waveform once to select the audio clip. Right-click can erase it.");
            if(spot.empty() && (front || target=="sample-speed"))message+=std::string(" ")+L("Scroll until the highlighted control is visible.");
        }
    } else if(state.lesson=="record-take" && state.observed)success("Recording window closed. Press Space to listen in SONG mode.");
    else if(state.lesson=="auto-tempo") {
        if(state.observed)success("The tempo point is in place. Close Tempo map and play in SONG. Ctrl+Z undoes this change.");
        else if(state.prompt) {
            message=L(state.prompt);
            gesture=state.armed?Gesture::Left:Gesture::Double;
        }
    } else if(state.lesson.starts_with("auto-")) {
        if(watch && state.observed)success("Playback paused. The line stopped on the curve. Click Next step to make a volume curve.");
        else if(state.observed)success(state.lesson=="auto-gain"?"The channel volume curve is open. Keep this lane selected.":
            state.lesson=="auto-fade"?"The volume now rises between the points. Play across the segment.":"The curve shape changed. Press Ctrl+Z to restore it.");
        else {
            if(state.prompt)message=L(state.prompt);
            gesture=popupHint?Gesture::Left:target=="rack-gain"?Gesture::Right:
                target=="list-curve" && state.curvePoint?step.gesture:target=="play"?Gesture::Play:Gesture::Left;
            if(target=="list-pedal" && !spot.empty()) {
                state.armed=true;
                gesture=Gesture::View;
                caption=L("Watch the curve");
                message=L("Follow the moving line across the highlighted lane. The height shows the current value. Press Space to pause.");
            } else if(front && spot.empty() && !popupHint)
                message=L("Scroll the playlist to the automation clip. Use Ctrl+wheel to zoom out until the curve is visible.");
        }
    } else if(target=="mix-pan" || target=="mix-level"){
        if(state.observed)success(target=="mix-level"?
            "The level changed. Ctrl+Z restores the previous gain. The green light mutes the insert without moving the fader.":
            "The stereo position changed. Press Ctrl+Z to restore the previous pan.");
        else if(state.prompt){gesture=Gesture::Left;message=L(state.prompt);}
        else if(front && spot.empty())message=L("Scroll until the highlighted control is visible.");
        else if(document_.mixer.size()>1){
            const auto &bus=document_.mixer[1];
            char value[48];
            if(target=="mix-level"){
                std::snprintf(value,sizeof(value),"%+.1f dB",bus.gain>0?20.*std::log10(bus.gain):-96.);
                message=L("Hold the left button on the silver fader and drag down a little. Watch the dB value above this text. Release to keep the change.");
            }else std::snprintf(value,sizeof(value),"%+.2f",bus.pan);
            status=std::string(L("Insert"))+" 1   "+value;
        }
    } else if(target=="rack-route"){
        if(state.observed)success("This channel is routed to Insert 1. Press F9 to see its fader and meter.");
        else if(state.unchanged){
            gesture=Gesture::Left;
            message=L("This number is already 1. Click it once without dragging. It sends this instrument to Insert 1 in the mixer.");
        }
        else if(state.prompt)message=L(state.prompt);
    } else if(state.lesson=="rack-copy" && target=="rack-name"){
        gesture=Gesture::Left;
        message=L("Left-click one name without Ctrl. Only one row should be selected before you clone it.");
    } else if(target=="rack-copy"){
        if(state.observed)success("The new row uses the same sound. The notes stayed on the original channel. Ctrl+Z removes the copy.");
        else if(state.prompt){message=L(state.prompt);gesture=Gesture::Left;}
    } else if(target=="rack-preview" && state.observed){
        success("The piano roll is open. Check the channel name in its title. Pale outlines belong to other channels.");
    } else if(state.lesson=="mix-strip"){
        if(state.observed)success("The original reverb setting is back. Close Built-in effects when you are finished.");
        else if(state.prompt)message=L(state.prompt);
        else if(target=="mix-strip")message=L("Click the name Insert 1, next to Master.");
        else if(front && spot.empty()){
            gesture=Gesture::Wheel;
            message=L(target=="mix-effect"?"Scroll down in the routing panel until Built-in effects is visible.":
                      "Scroll to the top of Built-in effects to find the Reverb tab.");
        }else message=L("Click Built-in effects under the routing controls.");
    } else if(state.lesson.starts_with("settings-")){
        if(state.observed)success(state.lesson=="settings-audio"?
            "The settings window is closed. Use Tools → Record audio to make a take. Close Record audio before playback.":
            state.lesson=="settings-midi"?(midiConnectedName_.empty()?
                "No keyboard connected. In the next step you can import the included MIDI file.":
                "Press a key and check the channel meter. After recording, press F7 to see the notes."):
            "Use View → Reset window layout if a window is missing.");
        else if(target=="settings-panel"){
            if(state.prompt)message=L(state.prompt);
            if(ui.popupOpen()){
                cue=Cue::None;
                message=L(state.lesson=="settings-midi"?
                    "Select your keyboard, or press Esc to continue with the practice file without connecting a device.":
                    "Check the device names. Choose yours or press Esc to keep the current setting.");
            }else if(spot.empty()){
                cue=Cue::None;
                gesture=Gesture::Wheel;
                if(!state.prompt)message=L(state.settings==SettingsCue::Input || state.settings==SettingsCue::ApplyAudio?
                    "Scroll down inside Audio settings to find the next control.":
                    "Scroll to the top of the settings page to find the device selector.");
            }
        }
    } else if(state.lesson.starts_with("browser-")){
        // The previous chapters can leave several floating analysis windows
        // over the sidebar. Only point to the topmost one blocking this step.
        const auto covering=ui.fileDropLayerAt({spot.cx(),spot.cy()});
        const char *blockingPanel=nullptr;
        if(!spot.empty())for(const auto *key:{"score-preview","oscilloscope","spectrum","pitch-test"}) {
            if(covering==ui.id(key) && dialogRects_.contains(key)){blockingPanel=key;break;}
        }
        if(state.observed)success(browseSample?
            "Preview stopped. The project is unchanged. Next, import a waveform into the playlist.":
            "The latest edit is at the bottom. Older edits drop off as you reach your history limit. Last reset still returns to the opening state.");
        else if(target=="browser-show")message=L("Click the folder in the top toolbar or press F8 to show the sidebar.");
        else if(blockingPanel) {
            guideCloseButton(dialogRects_.at(blockingPanel));
            spot=state.target;
            // The close button itself may be behind another window.
            if(!ui.down() && !ui.popupOpen() && ui.fileDropLayerAt({spot.cx(),spot.cy()})!=covering) {
                ui.bringToFront(blockingPanel);
                ui.requestRedraw();
            }
            gesture=Gesture::Left;
            caption.clear();
            message=L("Click the highlighted X to reveal the browser on the left.");
        }
        else if(target=="browser-samples"){
            gesture=Gesture::Left;
            message=L("Click Samples to show the sample folders.");
        }
        else if(target=="browser-melodic"){
            gesture=Gesture::Left;
            message=L("Click Melodic loops once to show the instrument loops.");
        }
        else if(browseSample && browserTab_==BrowserTab::Files && spot.empty()){
            cue=Cue::Project;
            message=L("No audio file is visible. Click Show practice WAV below. This opens the sample folder in the browser without importing it.");
        }else if(state.prompt)message=L(state.prompt);
        else if(!browseSample && browserTab_==BrowserTab::History) {
            cue=Cue::None;
            message=L("No edit to undo yet. Add a note or move a clip, then return to History. Last reset is the state at project open.");
        }else message=L(browseSample?"Click Browser on the left to see the files in the current folder.":
                                    "Click the History tab at the top left. It shows changes to the current project.");
    } else if(state.lesson=="import-wave"){
        if(state.observed)success("The waveform is now on the playlist. Switch to SONG and press Space to hear it. Ctrl+Z undoes the import.");
        else message=L("Click Add and choose Import audio clip. In the file window you can use the practice WAV or choose your own.");
    } else if(target=="rack-add" || target=="rack-file"){
        if(state.observed)success(target=="rack-add"?
            "A new row appeared in the channel rack. Press F7 to write notes for this sound.":
            "The sampler is ready to play from the piano roll. To put the waveform on a track, use Add → Import audio clip.");
        else if(state.prompt)message=L(state.prompt);
        else if(document_.channels.size()>=32 || busy){
            cue=Cue::None;
            message=L("Adding a channel needs a free slot. Finish recording or exporting first, or practice in a new project.");
        }else message=L("Click the + box at the bottom of the channel rack. Scroll down if it is hidden.");
    } else if(target.starts_with("mix-") && mixerDetails_ && mixerWin_.rect.w<604 && state.prompt) {
        gesture=Gesture::Left;
        message=L(state.prompt);
    } else if(state.lesson=="rack-light" || state.lesson=="rack-dark" || target=="mix-mute" || target=="list-light") {
        if(target.starts_with("rack-") && document_.channels.size()<2) {
            cue=Cue::Project;
            message=L("This exercise needs two instruments. Choose example.cwv below and click Open example. Save your work if asked.");
        }else if(state.observed)success("Solo is off. Play again to hear the other unmuted tracks.");
        else {
            gesture=target=="rack-dark" || target=="rack-remove"?Gesture::Left:Gesture::Right;
            if(state.prompt)message=L(state.prompt);
            if(front && spot.empty())message=L("Scroll until the highlighted control is visible.");
        }
    } else if(state.lesson=="list-place" || state.lesson=="list-move" || state.lesson=="list-cut") {
        if(state.observed)success(state.lesson=="list-place"?
            "The new clip uses the selected pattern. Editing the pattern updates every copy.":
            state.lesson=="list-move"?"The clip moved. Its notes stayed together. Ctrl+Z puts it back.":
            "The clip now has two pieces. Press P to move them separately, or Ctrl+Z to undo the cut.");
        else if(target=="list-scissors" || target=="list-pencil" || target=="list-picker"){
            gesture=Gesture::Left;
            message=L(target=="list-scissors"?"Click the scissors or press C to cut a clip.":
                      target=="list-pencil"?"Click the pencil or press P. This lets you place and move clips.":
                      !playlistPickerOpen_?"Click the folder at the left end of the ruler to show the clip list.":
                      "Click Pattern at the top of the list. This switches away from audio and automation.");
        }else if(state.prompt){
            gesture=state.rollCue==RollCue::Pan?Gesture::Wheel:step.gesture;
            message=L(state.prompt);
        }else if(front && spot.empty()){
            message=L("Place a pattern in the playlist first. Scroll to a clip with enough room around it.");
        }
    } else if(target=="list-new-pattern" || target=="list-picker") {
        if(state.observed)success(target=="list-new-pattern"?
            "The new pattern is selected. It stays in the list until you place it on the playlist.":
            "The highlighted pattern is ready. Choose the pencil and click an empty row to place it.");
        else if(!playlistPickerOpen_)message=L("Click the folder at the left end of the ruler to show the clip list.");
        else if(playlistPickerTab_!=PlaylistPickerTab::Patterns)message=L("Click Pattern at the top of the list. This switches away from audio and automation.");
        else if(target=="list-new-pattern")message=L("Click + at the bottom of the Pattern list. A window will ask you to name the pattern.");
        else message=L("Left-click a pattern name. Its row lights up. You can place it more than once.");
    } else if(target=="mode" && (state.lesson=="list-midway" || state.lesson=="list-loop")){
        gesture=Gesture::Left;
        message=L("Click the PAT / SONG switch once to play the arrangement in SONG.");
    } else if(state.lesson=="roll-selectors" || (target=="mode" && state.lesson=="roll-port")) {
        if(target=="mode") {
            gesture=Gesture::Left;
            message=L("Click the PAT / SONG switch once. PAT lets you audition the selected pattern before placing it.");
        } else {
            if(state.observed)success("The left box selects a pattern, the right one selects an instrument. Keep these selections to draw your notes.");
            else {
                caption=L("Pattern");
                message=L(state.prompt?state.prompt:"Move the pointer over the highlighted boxes above the grid. Read the pattern and instrument names without changing them.");
            }
        }
    } else if(target.starts_with("score-") && (scorePreviewLoad_ || scorePreviewSeek_.valid()) && front) {
        gesture=Gesture::View;
        caption=L("Music Visualization");
        status=L("Preparing audio");
        message=L("Wait until the preview loads. Then you can refresh the notes in the current project.");
        if(target!="score-source-project")cue=Cue::None;
    } else if(target=="score-tabs" && state.observed) {
        success("The preview now shows 31 keys per octave. Clear Custom keyboard EDO to follow the project again.");
    } else if(target.starts_with("score-") && state.observed) {
        success(target=="score-pattern"?"The pattern is back to its original setting. Its notes in the project were never edited.":
                target=="score-key-names"?"Key names are back to their original setting. The keyboard layout determines the spellings.":
                target=="score-tonnetz"?"The original Tonnetz setting is restored. Switching views keeps the pitches unchanged.":
                target=="score-piano"?"Piano effects restored. Try Key travel for the press depth and Strike particles for the impact.":
                target=="score-effects"?"The fisheye setting is restored. The effect changes only the picture.":
                target=="score-transport"?"The preview is back at the start. Use the small speaker to mute just the preview.":
                target=="score-source-midi"?"Current project is back. Use Open MIDI again to preview a different file.":
                target=="score-export"?"MP4 saved. Open the file and check that the notes match the sound.":
                "The project is loaded. Compare the pattern names on the left with the playlist.");
    } else if(target.starts_with("score-") && state.prompt) {
        message=L(state.prompt);
        gesture=target=="score-tabs" && state.armed?Gesture::Double:Gesture::Left;
    } else if(state.lesson=="roll-menu" && state.observed) {
        success("Tuning keyboard is selected. Leave this window open. Next you can change the key pattern.");
    } else if(state.lesson=="keyboard" && state.observed) {
        success("Your original key pattern is back. Next, change the keyboard for just one marker.");
    } else if(target=="keyboard" && state.prompt) {
        message=L(state.prompt);
        if(state.lesson=="keyboard" && rollKeyboard_.pattern==KeyPattern::WhiteDegrees && !state.popupCue && keyboardConfigPage_<2 && !state.armed) {
            gesture=Gesture::View;
            caption=L("Keyboard preview");
        } else gesture=Gesture::Left;
    } else if(state.lesson=="link-fjs" && state.observed) {
        success("Drag a dot to a key row. Choose a spelling with the arrow keys, then press Enter. Esc discards the provisional origin. Later links keep the first origin.");
    } else if(state.lesson.starts_with("link-") && !state.observed) {
        if(state.prompt)message=L(state.prompt);
        else message=L("Click the gear beside Pitch Linking to open its settings.");
    } else if(target=="tempo") {
        if(tempoTextEdit_){
            gesture=Gesture::View;
            caption=L("Enter 100");
            status=L("Press Enter");
            message=L("Type 100 and press Enter. Esc cancels the edit. If you see the old number, use Ctrl+A before typing.");
        }else if(document_.bpm==100)
            success(document_.tempo.empty()?"The project tempo is 100 BPM. Ctrl+Z undoes a change.":
                    "The base tempo is 100 BPM. During playback the tempo curve can override it.");
    } else if(target=="click") {
        if(metronome_){
            state.armed=true;
            message=L("The metronome is on. Press Space if stopped. Listen for the clicks, then click the metronome again.");
        }else if(state.armed)success("The metronome is off. If music is still playing, press Space to pause.");
    } else if(intro && target=="mode") {
        if(patternTransport_)message=L("Click the PAT / SONG switch once. SONG plays all the blocks in the playlist together.");
        else success("The song is ready. SONG is already lit. Click Next step to find the Play button.");
    } else if(intro && target=="play" && playing)success("The playhead is moving across the blocks. Listen for a few seconds, then click Next step.");
    else if(intro && target=="stop" && !playing)success("Playback has stopped. Next, look inside one of the colored blocks.");
    else if(state.lesson=="list-open-clip" && target=="list-pencil") {
        gesture=Gesture::Left;
        message=L("Click the pencil first so the next click opens the clip safely.");
    } else if(target=="list-open-clip" && rollWin_.open && ui.isWindowFront("roll") && state.observed)
        success("The piano roll is open. Each horizontal bar is a note. Click Next step to try a key.");
    else if(scratch && state.step==0) {
        if(practice)success("Look for Pattern 1 and FM Electric Piano. Click Next step to try the instrument.");
        else cue=Cue::Project;
    } else if(scratch && !practice && (firstBar || target=="list-repeat")) {
        cue=Cue::Restart;
        message=L("Return to the first step of this lesson and start a blank practice project. This protects your own notes.");
    } else if(state.lesson.starts_with("export-")) {
        if(state.observed)success(state.lesson=="export-midi"?
            "Check ports and tuning error in Last MIDI export. In a MIDI 1.0 tuning ZIP, mapped keys carry the scale. Drawn bends and slides remain. See timing.txt for tuning changes.":
            "Your WAV is ready. Check Exported file and play it back. Keep the .cwv file to edit the song later.");
        else if(exportRenderActive_){
            cue=Cue::None;
            status=L("Export");
            message=L("Keep the project open while the file is being written. Wait for the output filename.");
        }else if(target=="file")
            message=L("Click File and choose Export, or press Ctrl+R. The export window opens before you choose a file.");
        else if(spot.empty() && !state.avoid.empty()){
            // Format and range are at the top, Choose output at the bottom.
            scrollCue(!state.prompt);
            message=L(state.prompt?state.prompt:"Scroll down in Export to find Choose output.");
        }else if(state.prompt)message=L(state.prompt);
    } else if(state.lesson=="save-copy") {
        if(state.observed && savedDocument_ && !hasUnsavedChanges())success("Your copy is saved. Check its name in the title bar. Ctrl+S now saves changes to that copy.");
        else if(scratch)cue=Cue::Project;
    } else if(firstBar) {
        if(!bar.supported) {
            cue=Cue::Restart;
            message=L("Return to the first step of this lesson and start a blank practice project. This protects your own notes.");
        } else if(bar.count==4 && !bar.extra)success("All four notes are in place. Next, listen to the bar you wrote.");
        else {
            const auto setup=firstBarSetup(rollTool_==RollTool::Draw,document_.timeSnap,rollPitchSnap(),
                                           rollSlideMode_,rollPitchLinkMode_,timeGridStep(MeterPosition{}));
            if(setup!=FirstBarSetup::Ready) {
                constexpr std::array prompts{"","Click the pencil to draw notes.","Click the magnet to line notes up with the beat.","Open the grid menu and choose 1/16.","Turn on Pitch snap. This helps you land on a key.","Turn off Slide mode for this exercise.","Turn off Pitch Linking for this exercise."};
                message=L(prompts[int(setup)]);
            } else if(bar.extra) {
                gesture=Gesture::Right;
                message=L("Right-click the marked practice note once to erase it. The arrow will return to the next empty beat.");
            } else {
                caption=std::to_string(bar.next+1)+" / 4    "+bar.name;
                status=caption;
            }
        }
    } else if(target=="list-repeat" && !document_.clips.empty()) {
        const auto &first=document_.clips.front();
        if(first.length==Beat{4}) {
            if(std::ranges::any_of(document_.clips,[&](const Clip &c) {
                return c.patternId==first.patternId && c.row==first.row && c.start==Beat{4};
            }))success("The two blocks now touch. Choose SONG and play from the start to hear the bar twice.");
            else {
                gesture=Gesture::Left;
                message=L("Click the box at the start of bar 2. A second copy of Pattern 1 should touch the first.");
            }
        }
    } else if(target=="roll-loop" && rollTimeRange_ && !ui.down() &&
              rollTimeRange_->patternId==document_.patterns[patternIndex_].id &&
              rollTimeRange_->start==0 && rollTimeRange_->end==4)
        success("Press Space to hear the bar. Press Space again to pause. Next you will clear the loop.");
    else if(target=="roll-unloop" && (!rollTimeRange_ || rollTimeRange_->patternId!=document_.patterns[patternIndex_].id))
        success("The piano roll range is clear. Your notes have not moved.");
    else if(target=="list-bgm-clear") {
        gesture=Gesture::ClearRange;
        message=L(document_.loopStart==Beat{examples::testamentLoopStart} && document_.loopEnd==Beat{examples::testamentLoopEnd}?
            "False Testament plays the intro once, then repeats bars 10 through 65. Hold Shift and left-click the shaded ruler once without dragging. You will redraw the range next.":
            "The range is different. Shift-click the shaded ruler to clear it, then try again from bar 10 to the start of bar 66.");
    } else if(target=="list-bgm") {
        if(state.observed && !ui.down())success("Loop set. Click the ruler just before the last clip ends without Shift. Press Space to hear it return to bar 10. Press Space again to pause, then go to the next step to turn looping off.");
        else if(state.prompt) {
            gesture=Gesture::Wheel;
            message=L(state.prompt);
        } else {
            caption=std::string(L(gestures[int(Gesture::Range)]))+(playlistRangeButton_==0?" · 66":" · 10");
            message=L(playlistRangeButton_==0?"Drag to the right edge of the last clip at bar 66. Release the left button, then Shift.":
                "Hold Shift and press the left mouse button at the arrow on bar 10. Drag to the start of bar 66, just past the last clip. Release the mouse first. The arrows help snap both ends.");
        }
    } else if(target=="list-loop" && document_.loopRange && !ui.down())
        success("The shaded range is set. Press Space in SONG to listen. Click Next step to turn off looping.");
    else if(target=="list-unloop" && !document_.loopRange) {
        if(loopSwitch) {
            gesture=Gesture::Left;
            caption=L("Loop");
            message=L("Only whole-song looping is on. Click the circular arrow next to Record once to turn it off.");
        } else success("Looping is off. SONG will play through to the end.");
    } else if(state.prompt && (target=="list-midway" || target=="list-loop" || target=="list-ruler")) {
        gesture=Gesture::Wheel;
        message=L(state.prompt);
    } else if(target=="list-loop")message=L("Hold Shift and drag the left mouse button on the playlist ruler from 5 to 9. Release the mouse first. The shaded passage will repeat in SONG.");
    else if(target=="roll-grid-size"){
        if(state.popupCue)message=L("Click 1/16 in this list. A checkmark shows the current grid.");
        else if(front && document_.timeSnap && timeGridMode_==TimeGridMode::Fraction && snapDivision_==16 && snapNumerator_==1)
            success("The magnet is on and the grid is 1/16. It snaps note starts. Note length is remembered separately.");
        else if(!document_.timeSnap)message=L("Click the magnet to line notes up with the beat.");
    } else if(target=="note-undo"){
        gesture=Gesture::Left;
        caption="Ctrl+Z";
        message=L("The note disappeared. Click Undo on the top toolbar or press Ctrl+Z once to restore it.");
    } else if(target=="note-length"){
        gesture=Gesture::Double;
        message=L("Double-click Length / beats. Enter 2, or 1 if it already says 2, then press Enter.");
        if(spot.empty())message+=std::string(" ")+L("Scroll until the highlighted control is visible.");
    } else if(target=="note-close"){
        gesture=Gesture::Left;
        message=L("The length changed. Close Note properties with the X in its title bar.");
    } else if(state.lesson=="link-adaptive" && state.observed)
        success(state.unchanged?"The preview is closed. No pitches were written. To keep a result next time, click Apply.":
            "Adaptive tuning was applied. Ctrl+Z restores the previous pitches.");
    else if(target=="adaptive-preview"){
        gesture=Gesture::Left;
        message=L(state.prompt?state.prompt:"Analyzing in background...");
    } else if(target=="roll-adaptive"){
        message=L(adaptiveMode()?"Turn off Adaptive JI once, then turn it back on to reopen the preview.":
            "Click Adaptive JI beside the gear. The selected notes will appear in a preview.");
    } else if(target=="link-advanced" && !state.observed){
        if(state.prompt)message=L(state.prompt);
        else if(state.lesson=="link-adaptive")message=L("Click the gear beside Pitch Linking. You will preview the selected notes without retuning them.");
    } else if(target=="roll-snap" && state.observed)
        success("Both notes are in place. Compare their labels or double-click each note to check its Hz. Hold Alt to bypass snapping.");
    else if(target=="roll-snap" && state.rollCue==RollCue::None) {
        if(!rollPitchSnap())message=L("Click Pitch snap once. You will draw one note on each side of the scale marker.");
        else if(front){
            cue=Cue::Previous;
            message=L("There is no scale change after the start. Click Previous step and add a scale marker at bar 2 in a melodic channel.");
        }
    } else if(state.noteExercise() || target=="roll-snap") {
        gesture=Gesture::Left;
        if(state.observed) {
            if(target=="roll-place")success("Three new notes are in place. Press Space to hear them, then Space again to pause.");
            else if(target=="roll-move")success("The note moved and its length changed. You can undo these edits separately.");
            else if(target=="roll-erase")success("The deleted note is back. Ctrl+Shift+Z would repeat the deletion.");
            else if(target=="roll-properties")success("The bar now shows the new length. Ctrl+Z restores the previous length.");
            else if(target=="roll-lane")success("Velocity changed. Play the notes to hear the difference. Ctrl+Z restores the old value.");
            else if(target=="roll-group")success("The outlined notes are selected. Keep them selected for the next step.");
            else if(target=="roll-color")success("The selected notes changed color. Press Shift+C to select matching notes in this channel.");
            else success(state.unchanged?"No timing changes were needed. You can move on to color marking.":
                         "Quantization applied. Ctrl+Z restores the previous timing.");
        } else switch(state.rollCue) {
        case RollCue::PickPattern:
            message=L("This is an audio clip. Choose a note pattern in the highlighted box.");
            break;
        case RollCue::Draw:
            message=L("Click the pencil to draw notes.");
            break;
        case RollCue::Move:
            gesture=Gesture::Drag;
            message=L("Hold the left button in the box and drag the note up one row. Release to see where to change its length.");
            break;
        case RollCue::Resize:
            gesture=Gesture::Drag;
            message=L("Drag the highlighted right edge horizontally by at least one grid cell. Only the length changes.");
            break;
        case RollCue::Erase:
            gesture=Gesture::Right;
            message=L("Right-click the highlighted note once without dragging. The next arrow will show how to undo.");
            break;
        case RollCue::Inspect:
            gesture=Gesture::Double;
            message=L("Double-click the middle of the highlighted note to open Note properties.");
            break;
        case RollCue::VelocityLane:
            message=L("Click the list below the keys and choose Velocity.");
            break;
        case RollCue::Velocity:
            gesture=Gesture::Drag;
            message=L("Drag the highlighted dot straight up or down. The note stays in place. This changes how hard the key is struck.");
            break;
        case RollCue::Place:
            if(target=="roll-snap"){
                status=guide_.armed?"2 / 2":"1 / 2";
                message=L(guide_.armed?"Click the box after the marker at the same height. Release Alt so Pitch snap stays on.":
                    "Click the box to the left of the marker. Do not hold Alt. Your first note will use the earlier pitch grid.");
                if(spot.empty() && front)message=L("Use Ctrl + wheel to zoom out until you see both sides of the scale marker. Scroll vertically to find an empty row.");
            }else if(target=="roll-place"){
                caption=std::to_string(std::min<std::size_t>(3,state.notesAdded+1))+" / 3";
                status=std::to_string(std::min<std::size_t>(3,state.notesAdded))+" / 3";
                message=L("Left-click the empty box once. A solid note will appear. Follow the next box until you have added three notes.");
            }else message=L("Click inside the small box to draw a note. Only solid notes in the current channel can be selected.");
            break;
        case RollCue::LinkOff:
            message=L(adaptiveMode()?"Turn off Adaptive JI so you can select two notes first.":
                "Turn off Pitch Linking for this exercise.");
            break;
        case RollCue::SlideOff:message=L("Turn off Slide mode for this exercise.");break;
        case RollCue::Select:
            caption=L("Select (E)");
            message=L("Click the selection arrow at the top left of the piano roll, or press E. Then select the notes to edit.");
            break;
        case RollCue::Marquee:
            gesture=Gesture::Drag;
            message=L("Drag from the upper left of the gold box to its lower right, then release. Selected notes get a bright outline.");
            break;
        case RollCue::More:
            caption=L("More");
            message=L("Click More at the top right of the piano roll, then choose Quantizer. Alt+Q opens the same preview.");
            break;
        case RollCue::Quantizer:
            message=L("Click Quantizer (Alt+Q) in the menu. Quick quantize (Ctrl+Q) skips the preview.");
            break;
        case RollCue::Apply:
            caption=L("Apply quantize");
            message=L("Compare the start times before and after the arrow. Click Apply quantize to keep the new timing, or Cancel to go back.");
            break;
        case RollCue::NoChanges:
            caption=L("Cancel");
            message=L("Notes changed is zero. The current grid would not move these notes. Click Cancel to continue.");
            break;
        case RollCue::CancelEmpty:
            caption=L("Cancel");
            message=L("No notes are selected. Click Cancel first so you do not quantize the entire channel.");
            break;
        case RollCue::Palette:
            message=L("Click the colored square just left of the three-line menu in the piano roll. It opens a palette of numbered colors.");
            caption=L("Note color");
            break;
        case RollCue::Swatch:
            message=std::string(L("Left-click the outlined color or another number to recolor the selected notes."))+"   #"+std::to_string(state.suggestedColor);
            break;
        default:break;
        }
    }
    else if(state.linkGestureLesson() && state.observed){
        if(target=="roll-port")success("The number on the link is its interval. Hold Ctrl to select notes or Ctrl+Alt to select links. Click to toggle one item or drag a box around several.");
        else if(target=="roll-fjs")success("Tab uses Interval space. Manual and compound corrections can use other primes. Turn off Pitch Linking to see the marker names again.");
        else if(target=="roll-create-link")success("A new note and its line appeared together. Ctrl+Z removes both.");
        else if(target=="roll-linked")success("The arrow now reads 5/4. Play the pair, or use Ctrl+Z to restore its previous interval.");
        else success("The preview is closed. Cancel keeps the old interval. Unlink removes just the line.");
    } else if((state.linkGestureLesson() || target=="roll-link") && state.prompt) {
        message=L(state.prompt);
        if(state.popupCue || !manualLinkMode())gesture=Gesture::Left;
        else if(target=="roll-fjs" && rollPitchLinkGesture_.tabDraft) {
            gesture=Gesture::View;
            caption="Tab / Esc";
        } else if(target=="roll-fjs" && !state.armed) {
            if(rollPitchLinkGesture_.source.empty())gesture=Gesture::Left;
            else {gesture=Gesture::View;caption="Tab";}
        } else if(!rollPitchLinkGesture_.source.empty()){
            caption=L(ui.down()?"Release here":"Click here");
            if(!ui.down())gesture=Gesture::Left;
        }
    } else if((state.linkGestureLesson() || target=="roll-link") && !manualLinkMode()) {
        gesture=Gesture::Left;
        message=L(linkSnap_.settings.adaptiveMode?"Click the gear to change Adaptive JI to Pitch Linking.":
                  "Click Pitch Linking. A small dot appears at each end of a note.");
    } else if(target=="roll-slide"){
        if(state.observed)success("A slide now connects the notes. Right-click the curve to change its shape. Ctrl+Z removes the connection.");
        else if(state.prompt)message=L(state.prompt);
        else message=L("Click Slide mode. Look for the small triangles near the right ends of the notes.");
    } else if(target=="roll-link" && manualLinkMode() && front)
        success(patternIndex_<document_.patterns.size() && document_.patterns[patternIndex_].id==examples::chainId?
            "Press Space. Follow ↑ 3/2 and ↓ 4/3 from C5 to G6. The Answer pattern adds turns.":nullptr);
    else if(!step.menuItem.empty() && ui.popupOpen()) {
        // Keep pointing at the menu item until the menu is dismissed.
        cue=Cue::None;
        gesture=Gesture::Left;
    } else if(state.observed && !intro && target!="roll-keys" && target!="roll-loop") {
        // Signal a detected gesture without claiming the whole exercise was completed.
        cue=Cue::Next;
        status=L("Gesture detected");
    } else if(target=="roll-keys" && state.observed)
        success("You tried a key. Auditioning does not add a note. Click in the grid to write one.");
    else if(target=="roll-keys" && state.prompt)message=L(state.prompt);

    // A narrow playlist hides the picker even when its toggle is on. Use
    // the guide's panel button to expand it only on an explicit click.
    const bool fitPicker=(target=="list-new-pattern" || target=="list-picker") && state.prompt;
    const bool fitLoop=target=="list-bgm" && state.prompt &&
        playlistDropRect_.w<=(examples::testamentLoopEnd-examples::testamentLoopStart+2)*playlistMinBeatWidth;
    if(cue==Cue::Control && (fitPicker || fitLoop)) {
        cue=Cue::Panel;
        message=L(fitPicker?state.prompt:"Click Playlist below to show both ends of the loop.");
    } else if(cue==Cue::Control && spot.empty()) {
        if(quantizing && front && !state.avoid.empty()) {
            // Point at the scrollable body, never the invisible Apply button.
            // The next frame picks up the actual button once it scrolls in.
            scrollCue(true);
            message=L("Scroll to the bottom of the Quantizer window to see the preview and buttons.");
        } else if(target=="keyboard" && front) {
            cue=Cue::None;
            gesture=Gesture::Wheel;
            message=L("Scroll until the highlighted control is visible.");
        } else if(window && !front && !state.launcher.empty() &&
                  ui.fileDropLayerAt({state.launcher.cx(),state.launcher.cy()})==gui::Id{0}) {
            cue=Cue::Launcher;
            spot=state.launcher;
            caption=L(panel);
            gesture=Gesture::Left;
            if(target.starts_with("score-"))message=L("Click the small monitor in the top toolbar. A window will open with a piano keyboard and playback controls.");
            else message=std::string(L("Click the highlighted toolbar button to open this window. You can also press"))+" "+
                (target.starts_with("roll-") || target=="link-advanced"?"F7":target.starts_with("list-")?"F5":
                 target.starts_with("rack-")?"F6":"F9");
            status=L("Left click to open");
        } else if(front && (firstBar || target=="roll-keys" || target=="list-repeat" || target=="list-open-clip")) {
            cue=Cue::None;
            status=L("Follow the instructions");
            message=L(target=="list-repeat"?"Choose the pencil in the playlist and scroll back to bar 1. Select Pattern 1 in the left list.":
                      target=="list-open-clip"?"Open a song or place a pattern in the playlist. Choose the pencil so you can open a clip.":"Scroll to C4 on the left keyboard. Make sure the first bar is visible and release Alt.");
        } else if(state.lesson.starts_with("auto-")) {
            cue=Cue::None;
            status=L("Follow the instructions");
            if(window && !front) {
                gesture=Gesture::View;
                message=L(target.starts_with("rack-")?"Press F6 to bring the channel rack to the front.":
                          "Press F5 to bring the playlist to the front.");
            }
        } else if(panel && !front) {
            cue=Cue::Panel;
            message=L("Click the highlighted button below to open this panel.");
        } else {
            cue=Cue::None;
            status=L("Follow the instructions");
            if(target=="roll-note" || state.linkGestureLesson())
                message=L("Scroll to a note first. For pitch links, turn on Pitch Linking and find a note with a visible connection.");
            if(state.noteExercise())message=L(state.rollCue==RollCue::Place?
                "Hold Shift and scroll to an empty part of the grid. Leave space for three notes.":
                "Scroll to a solid note in the current channel. Faint outlines are notes from other tracks.");
            if(target=="list-midway" || target=="list-loop" || target=="roll-loop" || target=="roll-ruler")
                message=L("Scroll or zoom out until the numbered bars in this step are visible.")+std::string(" ")+message;
        }
    }
    if(cue==Cue::Project || cue==Cue::Panel || cue==Cue::Restart || cue==Cue::Previous || cue==Cue::Next) {
        gesture=Gesture::Left;
        caption.clear();
        spot={};
    }
    if(cue==Cue::None || (cue==Cue::Project && busy))spot={};
    const bool done=cue==Cue::Next;
    const bool local=cue==Cue::Project || cue==Cue::Panel || cue==Cue::Restart || cue==Cue::Previous || done;
    const bool audition=target=="roll-keys" || (target=="sound-listen" && !spot.empty());
    const char *verb=audition && cue==Cue::Control?"Hold left button":gestures[int(gesture)];
    if(caption.empty())caption=L(verb);
    // Leave the notes visible while listening or checking a MIDI import. Remember the regular
    // editing panel's size and position separately from this shorter view.
    const bool overview=done && (midi || (target=="roll-link" && patternIndex_<document_.patterns.size() &&
                        document_.patterns[patternIndex_].id==examples::chainId));
    const float defaultWidth=std::clamp(ui.width()*.5f-22,378.f,438.f);
    auto &regular=dialogRect(guideKey,defaultWidth,336);
    // A selection starts at the top-left corner, not at the centre. On a
    // small display use the shorter instructions if no corner can fit the
    // full panel without swallowing part of the drag.
    const auto clearance=spot.grow(5);
    const bool compactDrag=!local && state.rollCue==RollCue::Marquee && !spot.empty() &&
        std::max(clearance.x,ui.width()-clearance.right())<regular.w &&
        std::max(clearance.y,ui.height()-clearance.bottom())<regular.h;
    const bool brief=overview || compactDrag;
    auto &win=brief?dialogRect("guide-fifths",defaultWidth,240):regular;
    const auto avoid=overview?rollGridRect_:state.avoid;
    const bool obstructs=(!local || overview) && !avoid.empty() && win.overlaps(avoid);
    // Keep related settings and preview values visible as well as the actual
    // button. A single step can open several different panels.
    // A marquee starts in a corner. Keep the entire gesture outside the
    // floating window, including its draggable resize border.
    const bool coversTarget=!local && !spot.empty() && win.overlaps(clearance);
    // A drag has two distinct cues. Avoid the destination too, even while the
    // mouse is held by the ruler or clip, but never fight a drag of this panel.
    const bool draggingTarget=ui.down(0) && coversTarget && !win.contains(ui.pressPosition(0));
    if((!ui.down() || draggingTarget) && !ui.popupOpen() && (state.position || obstructs || coversTarget)) {
        if((state.position && state.step==0) || coversTarget || obstructs) {
            auto cost=[&](gui::Rect r) {
                const auto overlap=r.intersect(avoid);
                return (spot.empty() || !r.overlaps(clearance)?0.f:r.contains(spot.cx(),spot.cy())?2e8f:1e8f) +
                    (overlap.empty()?0.f:overlap.w*overlap.h);
            };
            const float right=std::max(0.f,ui.width()-win.w-12);
            const float bottom=std::max(0.f,ui.height()-win.h-28);
            const float top=std::min(88.f,bottom);
            auto best=win;
            best.x=spot.cx()>ui.width()*.5f ? 12.f:right;
            best.y=spot.cy()>ui.height()*.5f ? top:bottom;
            for(float x:{12.f,right})for(float y:{top,bottom}) {
                gui::Rect candidate{x,y,win.w,win.h};
                if(cost(candidate)<cost(best))best=candidate;
            }
            // A wide keyboard or waveform can leave no room on either side.
            // Use the full height only when the normal margins hide the cue.
            if((!spot.empty() && best.overlaps(clearance)) || (overview && best.overlaps(avoid))) {
                for(float x:{0.f,std::max(0.f,ui.width()-win.w)}) {
                    for(float y:{top,bottom,0.f,std::max(0.f,ui.height()-win.h)}) {
                        gui::Rect candidate{x,y,win.w,win.h};
                        if(cost(candidate)<cost(best))best=candidate;
                    }
                }
            }
            if(state.position || cost(best)<cost(win))win=best;
        }
        state.position=false;
    }
    win.x=std::clamp(win.x,0.f,std::max(0.f,ui.width()-win.w));
    win.y=std::clamp(win.y,0.f,std::max(0.f,ui.height()-win.h));
    if(!ui.beginWindow(guideKey,L("Beginner guide"),win,&state.open,gui::WindowFloatingTool,Icon::Info,{378,brief?230.f:294.f})) {
        ui.endWindow();
        return;
    }
    auto area=ui.windowContent().shrink(10,8);
    std::vector<std::string_view> sections,steps;
    for(const auto &entry:chapters)sections.push_back(L(entry.title));
    for(const auto &entry:chapter.steps)steps.push_back(L(entry.title));
    int section=state.section,index=state.step;
    auto heading=area.takeTop(26);
    ui.icon(heading.takeLeft(22).centered(16,16),chapter.icon,t.accent);
    ui.combo("section",heading.cutLeft(27),section,sections);
    auto title=area.cutTop(32).takeTop(25);
    ui.label(title.takeLeft(52),std::to_string(index+1)+" / "+std::to_string(steps.size()),t.accent);
    ui.combo("step",title.cutLeft(52),index,steps);
    const auto progress=area.cutTop(64).takeTop(2);
    ui.dl().fill(progress,t.border);
    ui.dl().fill(progress.takeLeft(progress.w*float(state.step+1)/float(steps.size())),t.accent);
    const auto body=area.cutTop(74).cutBottom(72);
    const auto last=state.step+1==int(steps.size());
    const auto nextLabel=L(last?"Finish lesson":"Next step");
    const auto projectLabel=L(browseSample?"Show practice WAV":midi?"Import practice MIDI":scratch?(state.step==0?"New empty":"Save as..."):"Open example");
    if(!brief) {
        const auto info=body.takeTop(32);
        ui.dl().roundFill(info,2,gui::withAlpha(t.panelInset,.84f));
        if(done || gesture==Gesture::View || cue==Cue::None)
            ui.icon(info.takeLeft(36).centered(17,17),done?Icon::Check:Icon::Info,t.accent);
        else mouseHint(ui.dl(),info.takeLeft(36),gesture,t.textBright,t.accent,float(std::fmod(ui.time(),1.25)/1.25));
        const auto instruction=done?std::string(nextLabel)+"  →":gesture==Gesture::View?caption:std::string(L(verb));
        ui.label(info.cutLeft(37).takeLeft(info.w*.55f),instruction,t.textBright,t.fontSize+1);
        ui.label(info.takeRight(info.w*.45f-9).cutRight(7),status,t.accent,t.fontSize,gui::Align::Right);
    }
    const auto view=brief?body:body.cutTop(40);
    const auto size=t.fontSize+1;
    const auto height=ui.wrappedHeight(view.w-12,message,size)+6;
    const auto origin=ui.beginScroll("instructions",view,height,state.scroll);
    ui.textWrapped({origin.x,origin.y,view.w-12,height},message,t.textBright,size);
    ui.endScroll();

    const auto bottom=area.takeBottom(65);
    const auto sample=bottom.takeTop(27);
    const auto openWidth=std::clamp(std::ceil(ui.font().measure(projectLabel,t.fontSize))+20.f,86.f,128.f);
    const auto source=sample.cutRight(openWidth+(cue==Cue::Project?43.f:8.f));
    if(browseSample)ui.label(source,pathToUtf8(std::filesystem::path(examples::practiceWave).filename()),t.textDim,t.smallFont);
    else if(midi || audio || linkExample || pitchExample || soundExample)
        ui.label(source,midi?examples::practiceMidi:audio?examples::audio:pitchExample?examples::bach:
            soundExample?examples::demo:examples::links,t.textDim,t.smallFont);
    else if(scratch)ui.label(source,state.step==0?"Pattern 1   /   FM Electric Piano":"Ctrl+Z    /    Ctrl+Shift+S",t.textDim,t.smallFont);
    else if(watch) {
        constexpr std::array<std::string_view,2> alternatives{examples::liszt,examples::demo};
        int choice=state.sample==examples::indexOf(examples::demo)?1:0;
        ui.combo("song",source,choice,alternatives);
        state.sample=choice?examples::indexOf(examples::demo):examples::indexOf(examples::liszt);
    } else {
        ui.combo("song",source,state.sample,songs);
        if(ui.hoverable(source) && ui.font().measure(songs[state.sample],t.fontSize)>source.w-28)
            ui.tooltip(songs[state.sample]);
    }
    const auto openBox=sample.takeRight(openWidth);
    const bool open=ui.button(projectLabel,openBox,cue==Cue::Project?gui::ButtonStyle::Accent:gui::ButtonStyle::Normal,!busy && !recordingOpen_);
    const auto nav=bottom.takeBottom(29);
    const auto previousBox=nav.takeLeft(89);
    const bool previous=ui.button(L("Previous step"),previousBox,cue==Cue::Previous?gui::ButtonStyle::Accent:gui::ButtonStyle::Normal,state.step>0);
    const auto center=nav.cutLeft(cue==Cue::Panel || cue==Cue::Restart?132.f:96.f).cutRight(done?145.f:110.f);
    const bool restart=cue==Cue::Restart;
    const bool offerPanel=panel && !state.lesson.starts_with("auto-");
    const bool show=(offerPanel || restart) && ui.button(restart?L("Restart lesson"):L(panel),center,
        cue==Cue::Panel || restart?gui::ButtonStyle::Accent:gui::ButtonStyle::Normal,
        !busy && (step.target!="keyboard" || !document_.channels.empty()));
    if(!offerPanel && !restart)ui.label(center,L("Drag title to move"),t.textDim,t.smallFont,gui::Align::Center);
    const auto nextBox=nav.takeRight(102);
    const bool next=ui.button(nextLabel,nextBox,done || cue==Cue::None?gui::ButtonStyle::Accent:gui::ButtonStyle::Normal);
    auto &overlay=ui.dl();
    ui.endWindow();
    if(cue==Cue::Project && !busy)spot=openBox;
    if(cue==Cue::Previous)spot=previousBox;
    if((cue==Cue::Panel || restart) && !busy)spot=center;
    if(cue==Cue::Panel)state.launcher=spot;
    if(done)spot=nextBox;
    state.cue=spot;
    if(!local && !ui.popupOpen() && win.contains(spot.cx(),spot.cy()) && !spot.empty()) {
        // The window is movable. Don't point through it at an obscured control.
        if(!ui.down())state.position=true;
    } else if(!ui.modalOpen()) {
        if(target=="list-cut" && cue==Cue::Control && !spot.empty() && !ui.popupOpen() && !ui.down()){
            const auto u=std::clamp(float(std::fmod(ui.time(),1.50)/1.15),0.f,1.f);
            const auto y=spot.y+u*spot.h;
            const auto ink=gui::rgba(255,234,181);
            overlay.line({spot.cx(),spot.y},{spot.cx(),y},ink,2,gui::LineCap::Flat);
            overlay.circle({spot.cx(),y},3,ink);
        }
        if((state.rollCue==RollCue::Velocity || state.rollCue==RollCue::Move || state.rollCue==RollCue::Resize) &&
           cue==Cue::Control && !spot.empty() && !ui.popupOpen() && !ui.down()){
            const auto u=std::clamp(float(std::fmod(ui.time(),1.5)/1.1),0.f,1.f);
            const bool resize=state.rollCue==RollCue::Resize;
            const auto x=spot.cx()+(resize?28.f*u:0.f),y=spot.cy()-(resize?0.f:18.f*u);
            const auto ink=gui::rgba(255,234,181);
            overlay.line({spot.cx(),spot.cy()},{x,y},ink,2);
            overlay.circle({x,y},3,ink);
        }
        if(state.rollCue==RollCue::Marquee && !local && !spot.empty() && !ui.popupOpen() && !ui.down()){
            const auto u=std::clamp(float(std::fmod(ui.time(),1.65)/1.20),0.f,1.f);
            const auto stroke=gui::rgba(255,234,181);
            const Rect box{spot.x,spot.y,spot.w*u,spot.h*u};
            overlay.stroke(box,stroke,1);
            overlay.circle({box.right(),box.bottom()},3,stroke);
        }
        // The moving drag demo can cross the pointer, particularly on short
        // notes. Keep the tip on top throughout the animation.
        guideArrow(ui,overlay,spot,win,gesture,caption,local,done,spot==state.target?state.layer:nullptr);
    }
    if(next && done && state.lesson.starts_with("export-") && ui.isWindowFront("export"))
        exportSettingsOpen_=false;
    if(section!=state.section)guideGo(section,0);
    else if(index!=state.step)guideGo(section,index);
    else if(previous)guideGo(section,index-1);
    else if(next && last)state.open=false;
    else if(next)guideGo(section,index+1);
    else if(open && scratch) {
        if(state.step==0)requestProjectAction(ProjectAction::New);
        else saveProjectAs();
    } else if(open && browseSample)showResourceLibrary(true);
    else if(open && midi)beginMidiImport(base_/"example"/examples::practiceMidi,std::nullopt);
    else if(open) {
        const std::string_view example=audio?examples::audio:linkExample?examples::links:
            pitchExample?examples::bach:soundExample?examples::demo:songs[state.sample];
        requestProjectAction(ProjectAction::Open,base_/"example"/example);
    }
    else if(show && restart)guideGo(section,0);
    else if(show) {
        if(target.starts_with("roll-") || target=="link-advanced")showPianoRoll();
        else if(target.starts_with("rack-"))showPanel("rack",rackWin_.open);
        else if(step.target.starts_with("mix-"))showPanel("mixer",mixerWin_.open);
        else if(target.starts_with("list-")) {
            if(fitPicker || fitLoop) {
                auto &r=playlistWin_.rect;
                r.w=std::max(r.w,std::min(ui.width()-8,620.f));
                r.h=std::max(r.h,std::min(ui.height()-8,320.f));
                r.x=std::clamp(r.x,0.f,std::max(0.f,ui.width()-r.w-4));
                r.y=std::clamp(r.y,0.f,std::max(0.f,ui.height()-r.h-4));
            }
            showPlaylist();
        }
        else if(step.target=="keyboard")showPanel("roll-keyboard-config",keyboardConfigOpen_);
        else if(step.target.starts_with("score-"))openScorePreview();
        state.position=true;
    }
}
} // namespace cw
