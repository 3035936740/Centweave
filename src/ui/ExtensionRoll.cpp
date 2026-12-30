// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "ui/AppShell.h"
#include "ui/RollMarkerTimeline.h"
#include "ui/TimelineRuler.h"
#include "core/NotePaste.h"
#include "core/Fjs.h"
#include "extensions/WorkspaceExtensions.h"
#include <algorithm>
#include <cmath>

namespace cw {
using gui::Rect;
using gui::Vec2;
namespace { constexpr double minBeat=1./192., maxBeat=1e6; }
bool AppShell::rollEditorActive() const {
    return !rollEditorId_.empty() && extensions_ && extensions_->hasRollEditor(rollEditorId_);
}

bool &AppShell::rollPitchSnap() {
    if(rollEditorPitchSnap_.has_value() && rollEditorActive()) return *rollEditorPitchSnap_;
    return document_.pitchSnap;
}

void AppShell::extensionRollAction(std::string_view action,const extensions::Json &data) {
    if(!rollEditorActive() || data.at("pattern")!=document_.patterns.at(patternIndex_).id ||
       data.at("channel")!=document_.channels.at(channelIndex_).id)return;
    auto &pattern=document_.patterns[patternIndex_];
    auto &notes=pattern.notes;
    const auto &channel=document_.channels[channelIndex_].id;
    const auto lookup=[&](const std::string &id){
        auto it=std::ranges::find(notes,id,&Note::id);
        if(it==notes.end() || it->channelId!=channel)throw std::runtime_error("Note selection changed.");
        return it;
    };
    if(action=="roll.pan") {
        const double low=data.at("low"),high=data.at("high"),first=data.at("first");
        if(!std::isfinite(low+high+first) || high<=low || high-low>145 || std::abs(low)>1024)return;
        lowMidi_=float(low);highMidi_=float(high);firstBeat_=float(std::clamp(first,0.,maxBeat-1));return;
    }
    if(action=="roll.select") {
        const auto id=data.at("id").get<std::string>();lookup(id);
        if(data.value("toggle",false)) {
            if(!noteSelection_.erase(id))noteSelection_.insert(id);
            selected_=noteSelection_.contains(id)?id:noteSelection_.empty()?std::string{}:*noteSelection_.begin();
        } else {
            if(!noteSelection_.contains(id))noteSelection_={id};
            selected_=id;
        }
        return;
    }
    if(action=="roll.preview") {
        const auto hz=data.at("hz").get<double>();
        if(!playing_ && !rollPreview_ && hz>0 && hz<=40000) {
            keyboardOn(hz);rollEditorAuditionUntil_=g().time()+.24;g().requestRedraw(.24);
        }
        return;
    }
    if(action=="roll.copy" || action=="roll.audition") {
        std::vector<Note> group;
        std::unordered_set<std::string> ids;
        double start=maxBeat,end=0.;
        for(const auto &id:data.at("ids")) {
            const auto &note=*lookup(id.get<std::string>());
            group.push_back(note);ids.insert(note.id);
            start=std::min(start,note.start.value());end=std::max(end,note.start.value()+note.duration.value());
        }
        if(action=="roll.copy") {
            reconcileFjsOrigins(group,pattern);
            noteClipboard_=std::move(group);
        }
        else if(!ids.empty()){keyboardOff();rollEditorAuditionUntil_=0;playRollRange({pattern.id,start,end},false,&ids);}
        return;
    }
    if(pattern.audioClip)throw std::runtime_error("Cannot edit notes on an audio clip.");
    auto before=document_;
    auto candidate=pattern;
    if(action=="roll.paste") {
        auto copies=noteClipboard_;
        for(auto &n:copies){n.midiOrder=n.midiOffOrder=0;n.midiKeyRelease.reset();n.midiCaptureId.clear();}
        pasteNotes(candidate,copies,channel,Beat::fromDouble(data.at("at").get<double>()));
    } else if(action=="roll.edit") {
        if(const auto remove=data.find("remove");remove!=data.end()) {
            std::unordered_set<std::string> ids;
            for(const auto &id:*remove)ids.insert(lookup(id.get<std::string>())->id);
            std::erase_if(candidate.notes,[&](const Note &n){return ids.contains(n.id);});
            for(auto &n:candidate.notes)if(n.slide && ids.contains(n.slide->target))n.slide.reset();
        }
        if(const auto changes=data.find("changes");changes!=data.end())for(const auto &item:*changes){
            const auto id=item.at("id").get<std::string>();
            auto at=std::ranges::find(candidate.notes,id,&Note::id);
            if(item.value("create",false)) {
                if(at!=candidate.notes.end() || candidate.notes.size()>=100000)throw std::runtime_error("Invalid new note.");
                candidate.notes.emplace_back();at=std::prev(candidate.notes.end());at->id=id;at->channelId=channel;
                at->noteColor=rollNoteColor_;
            }
            if(at==candidate.notes.end() || at->channelId!=channel)throw std::runtime_error("Note selection changed.");
            if(item.contains("hz")) {
                const double hz=item.at("hz");if(hz<=0 || !std::isfinite(hz))throw std::runtime_error("Invalid note frequency.");
                at->pitch.value=at->pitch.binding==PitchBinding::AbsoluteHz?hz:std::log2(hz/document_.referenceHz);
                at->pitch.exactRatio.reset();
            }
            if(item.contains("start"))at->start=Beat::fromDouble(item.at("start").get<double>());
            if(item.contains("duration"))at->duration=Beat::fromDouble(item.at("duration").get<double>());
            if(item.contains("velocity"))at->velocity=item.at("velocity").get<double>();
            if(item.contains("colorIndex")) {
                const auto &color=item.at("colorIndex");
                if(!color.is_number_integer() || color<0 || color>Note::colorCount)throw std::runtime_error("Invalid note color");
                at->noteColor=color.get<unsigned>();
            }
            if(item.contains("muted"))at->muted=item.at("muted").get<bool>();
            if(item.contains("parent"))at->diagramParent=item.at("parent").get<std::string>();
            if(item.contains("ratio"))
                at->diagramRatio=item.at("ratio").is_null()?std::string{}:item.at("ratio").get<std::string>();
            if(item.contains("interval")) {
                if(item.at("interval").is_null())at->diagramInterval.reset();
                else {const int index=item.at("interval");if(index < -7 || index > 7)throw std::runtime_error("Invalid interval.");at->diagramInterval=index;}
            }
        }
    } else throw std::runtime_error("Unknown roll action.");
    if(candidate.notes==notes)return;
    notes.swap(candidate.notes);
    try {validate(document_);} catch(...){notes.swap(candidate.notes);throw;}
    if(data.contains("remove")){selected_.clear();noteSelection_.clear();}
    syncRollArrangement(before);changed(before);
}
std::optional<AppShell::RollTimeRange> AppShell::editorSongRange(const Pattern &pattern) const {
    if(!document_.loopRange)return {};
    const auto beat=playbackBeat();
    const auto *clip=rollArrangementClip(document_,pattern.id,document_.channels[channelIndex_].id,clipSelection_,beat);
    if(!clip)return {};
    const auto window=rollArrangementWindow(clip,beat);
    const double start=document_.loopStart.value(),end=document_.loopEnd.value();
    if(start<window.origin || end>window.limit || end<=start)return {};
    return RollTimeRange{pattern.id,start-window.origin+window.local,end-window.origin+window.local};
}

void AppShell::extensionRollEditor(Rect area) {
    auto &ui=g();
    const auto &theme=ui.theme();
    auto &pattern=document_.patterns[patternIndex_];
    const auto &channel=document_.channels[channelIndex_];
    auto &notes=pattern.notes;
    const auto reference=document_.referenceHz;
    const auto projectBeat=playheadBeat();
    const auto *clip=rollArrangementClip(document_,pattern.id,channel.id,clipSelection_,projectBeat,playing_);
    const auto timeline=rollArrangementWindow(clip,projectBeat);
    const double projectToRoll=timeline.local-timeline.origin;
    const bool patternCursorHere=patternTransport_ && !pattern.arrangementOnly;
    const bool previewHere=rollPreview_ && rollPreview_->patternId==pattern.id;
    const bool running=playing_ || (previewHere && auditioning_);
    const double patternAnchor=patternPlaybackCursor_ && patternPlaybackCursor_->patternId==pattern.id
        ? patternPlaybackCursor_->beat : 0.;
    const double cursor=previewHere && auditionGraph_
        ? TempoMap(*auditionGraph_->score).beatAt(double(auditionEngine_.position())/
            (auditionDevice_?auditionDevice_->sampleRate():48000.))
        : patternCursorHere?patternAnchor:playbackBeat()+projectToRoll;
    const double visualBeat=previewHere?previewPlayhead_.value_or(cursor)
        : patternCursorHere?patternAnchor:projectBeat+projectToRoll;
    const bool rangeHere=rollTimeRange_ && rollTimeRange_->patternId==pattern.id;
    const auto songRange=editorSongRange(pattern);
    if(!songRange || rangeHere || ui.focusLost() ||
       (rollEditorLoopDraft_ && rollEditorLoopDraft_->patternId!=pattern.id))rollEditorLoopDraft_.reset();
    const auto displayedRange=rangeHere?rollTimeRange_:rollEditorLoopDraft_?rollEditorLoopDraft_:songRange;
    const double anchorBeat=rangeHere && !(previewHere && rollPreview_->wholePattern)
        ? rollTimeRange_->start
        : patternCursorHere?patternAnchor:playbackAnchor_.value_or(projectBeat)+projectToRoll;
    const auto mouse=ui.mouse();
    const Rect controls=area.takeTop(29).shrink(5,2);
    const Rect ruler=area.cutTop(29).takeTop(34);
    const Rect grid=area.cutTop(63);
    rollDropRect_=rollGridRect_=grid;
    if(grid.w<10 || grid.h<10)return;

    if(rollEditorAuditionUntil_>0. && (ui.time()>=rollEditorAuditionUntil_ || ui.focusLost())) {
        keyboardOff();rollEditorAuditionUntil_=0.;
    }
    ui.dl().fill(area,theme.panel);
    extensions::Json state={{"pattern",pattern.id},{"channel",channel.id},{"first",firstBeat_},{"width",beatWidth_},
        {"low",lowMidi_},{"high",highMidi_},{"reference",reference},
        {"tonic",std::exp2(document_.tuning.rootCents/1200.)*reference}};
    const auto it=std::ranges::find(document_.extensionSettings,rollEditorId_,&std::pair<std::string,std::string>::first);
    if(it!=document_.extensionSettings.end())
        state["editorSettings"]=it->second;
    extensions_->drawRollSurface(rollEditorId_,"roll.editor.toolbar",ui,controls,state);
    ui.dl().fill(ruler,theme.panelDark);
    constexpr float minimumPitchSpan=.5f;
    if(highMidi_<=lowMidi_+minimumPitchSpan)highMidi_=lowMidi_+minimumPitchSpan;
    const bool overGrid=ui.hoverable(grid),overRuler=ui.hoverable(ruler);
    const bool viewInput=!ui.popupOpen() && !ui.modalOpen();
    const auto arrowPan=updateRollViewDrag(grid,overGrid || overRuler,false,overRuler,minimumPitchSpan,viewInput);
    rollDragScrollTime_=ui.time();
    if(rollViewDrag_)ui.setCursor(rollViewDrag_->cursor());
    if(viewInput && (overGrid || overRuler))scrollRollView(grid,minimumPitchSpan);
    std::optional<float> lockedX;
    if(running && !ui.down() && rollRangeButton_<0 && !rollViewDrag_ &&
       rollPanSpeed_.x==0.f && rollPanSpeed_.y==0.f && !arrowPan.x && !arrowPan.y &&
       !ui.pressed(2) && !ui.released(2))
        lockedX=followPlaybackCursor(firstBeat_,grid,beatWidth_,visualBeat,rollScrollAnchor_);
    const auto beatAt=[&](float x){return firstBeat_+double(x-grid.x)/beatWidth_;};
    const auto xOf=[&](double beat){return grid.x+float((beat-firstBeat_)*beatWidth_);};
    const auto snapTime=[&](double beat) {
        beat=std::clamp(beat,0.,maxBeat-minBeat);
        const auto meter=meterAt(document_,beat+timeline.origin-timeline.local);
        const auto step=timeGridStep(meter);
        if(step<=0. || !document_.timeSnap || ui.alt())return beat;
        const double anchor=meter.barStart-timeline.origin+timeline.local;
        return std::clamp(anchor+std::round((beat-anchor)/step)*step,0.,maxBeat-minBeat);
    };
    const bool notePointerActive=overGrid && viewInput && !rollViewDrag_ && !ui.down(2);
    state["first"]=firstBeat_;state["width"]=beatWidth_;state["low"]=lowMidi_;state["high"]=highMidi_;
    state["editable"]=!recordingOwnsTimeline() && !recorder_ && !midiTake_ && !pluginTake_ && !pattern.audioClip;
    state["lost"]=ui.focusLost();state["down"]=ui.down();
    state["right"]=notePointerActive && ui.pressed(1) && !ui.down(0) && !ui.anyActive();
    state["shift"]=(ui.leftPressMods() & gui::ModShift)!=0;
    state["mouseActive"]=notePointerActive;
    state["pitchSnap"]=rollPitchSnap() && !ui.alt();
    state["flatNames"]=flatNames_;
    state["notes"]=extensions::Json::array();
    for(const auto &n:notes) {
        const bool own=n.channelId==channel.id;
        if(!own && !rollCrossTrackNotes_)continue;
        auto item=extensions::Json{{"id",n.id},{"start",n.start.value()},{"duration",n.duration.value()},
            {"hz",n.pitch.hz(reference)},{"velocity",n.velocity},{"own",own},{"muted",n.muted},
            {"selected",own && (n.id==selected_ || noteSelection_.contains(n.id))}};
        if(!n.diagramParent.empty())item["parent"]=n.diagramParent;
        if(n.diagramInterval)item["interval"]=*n.diagramInterval;
        if(!n.diagramRatio.empty())item["ratio"]=n.diagramRatio;
        if(n.noteColor){item["colorIndex"]=n.noteColor;item["color"]=noteColor(n.noteColor,theme);}
        state["notes"].push_back(std::move(item));
    }
    const double endBeat=beatAt(grid.right());
    const int beatStride=std::max(1,int(std::ceil(26.f/beatWidth_)));
    state["beats"]=extensions::Json::array();
    for(int beat=int(firstBeat_)/beatStride*beatStride;beat<=endBeat;beat+=beatStride){
        const auto meter=meterAt(document_,beat+timeline.origin-timeline.local);
        state["beats"].push_back({beat,std::abs(beat+timeline.origin-timeline.local-meter.barStart)<.001});
    }
    extensions_->drawRollSurface(rollEditorId_,"roll.editor.canvas",ui,grid,state);
    ui.dl().pushClip(grid);
    const float cursorX=lockedX.value_or(xOf(visualBeat));
    const float anchorX=rangeHere || patternCursorHere || playbackAnchor_ ? xOf(anchorBeat) : cursorX;
    if(std::abs(anchorX-cursorX)>1.f)
        drawPlayheadLine(ui.dl(),grid,anchorX,gui::withAlpha(theme.playhead,.55f));
    drawPlayheadLine(ui.dl(),grid,cursorX,running?theme.playhead:gui::withAlpha(theme.playhead,.65f),running?2.f:1.f);
    ui.dl().popClip();

    ui.dl().pushClip(ruler);
    if(displayedRange)ui.dl().fill({xOf(displayedRange->start),ruler.y,
                                  xOf(displayedRange->end)-xOf(displayedRange->start),ruler.h},theme.loopRange);
    for(int beat=int(firstBeat_)/beatStride*beatStride;beat<=endBeat;beat+=beatStride)
        ui.label({xOf(beat)+4,ruler.y,40,12},std::to_string(beat+1),theme.rulerText,theme.smallFont);
    bool loopHandleCaptured=false;
    if(displayedRange && rollRangeButton_<0) {
        const auto handle=[&](bool startHandle) {
            const auto &range=*displayedRange;
            const float x=xOf(startHandle?range.start:range.end);
            const Rect handleRect{x-6.f,ruler.y+13.f,12.f,13.f};
            const auto state=ui.behavior(ui.id(startHandle?"editor-loop-start":"editor-loop-end"),
                                         handleRect,!rollViewDrag_ && !recordingOwnsTimeline() && !recordingOpen_);
            if(state.hovered || state.held) {
                ui.setCursor(gui::Cursor::ResizeH);
                ui.hint(L(startHandle?"Drag loop start":"Drag loop end"));
            }
            if(state.held && !state.pressed && ui.mouseDelta().x!=0) {
                const double target=snapTime(beatAt(std::clamp(mouse.x,ruler.x,ruler.right())));
                const double bound=startHandle?std::min(target,std::max(0.,range.end-minBeat)):
                    std::max(target,range.start+minBeat);
                const auto edge=startHandle?range.start:range.end;
                if(edge!=bound) {
                    if(rollPreview_ && !rollPreview_->wholePattern)stop();
                    if(!rangeHere && !rollEditorLoopDraft_)rollEditorLoopDraft_=range;
                    auto &targetRange=rangeHere?*rollTimeRange_:*rollEditorLoopDraft_;
                    (startHandle?targetRange.start:targetRange.end)=bound;
                }
            }
            if(state.released && rollEditorLoopDraft_) {
                const auto offset=timeline.origin-timeline.local;
                commitPlaylistLoopRange({Beat::fromDouble(rollEditorLoopDraft_->start+offset),
                                         Beat::fromDouble(rollEditorLoopDraft_->end+offset)});
                rollEditorLoopDraft_.reset();
            }
            const auto color=(state.hovered || state.held)?theme.textBright:theme.rulerText;
            const auto point=Vec2{x+(startHandle?2.5f:-2.5f),handleRect.cy()};
            const float tail=x+(startHandle?-3.f:3.f);
            const float cy=handleRect.cy();
            const auto flag=gui::withAlpha(startHandle?theme.accent:theme.textBright,.72f);
            ui.dl().triangle({x-6.f,cy},{x,cy-6.f},{x+6.f,cy},flag);
            ui.dl().triangle({x-6.f,cy},{x+6.f,cy},{x,cy+6.f},flag);
            ui.dl().triangle(point,{tail,point.y-3.f},{tail,point.y+3.f},color);
            return state.pressed || state.held || state.released;
        };
        loopHandleCaptured=handle(true);
        loopHandleCaptured=handle(false) || loopHandleCaptured;
    }
    if(!ui.down())rollEditorLoopDraft_.reset();
    const auto visibleMarkers=rollMarkers(document_,pattern.id,channel.id,clip?clip->id:clipSelection_,projectBeat);
    const auto [markerHit,markerCaptured]=rulerMarkers(ruler,visibleMarkers,true,firstBeat_,beatWidth_,snapTime);
    ui.dl().triangle({anchorX-6,ruler.bottom()-9},{anchorX+6,ruler.bottom()-9},{anchorX,ruler.bottom()-1},theme.playhead);
    ui.dl().popClip();

    const bool canSeek=!markerCaptured && !loopHandleCaptured && !rollViewDrag_ &&
        !recordingOwnsTimeline() && !recordingOpen_;
    const auto rulerPress=ui.behavior(ui.id("extension-roll-ruler"),ruler,canSeek);
    const bool rangeModifier=ui.shift() || ui.ctrl();
    const auto at=snapTime(beatAt(std::clamp(mouse.x,ruler.x,ruler.right())));
    if(rulerPress.hovered)
        ui.hint(L("Click to seek. Right-drag or Ctrl+drag selects a roll loop."));
    const bool clearedRange=canSeek && rangeHere && !rangeModifier && rulerPress.doubleClicked;
    if(clearedRange) {
        if(rollPreview_ && !rollPreview_->wholePattern)stop();
        rollTimeRange_.reset();
        rollRangeButton_=-1;
    }
    if(!clearedRange && canSeek && rulerPress.hovered && (ui.pressed(1) || (rulerPress.pressed && rangeModifier))) {
        rollRangeButton_=ui.pressed(1)?1:0;
        rollRangeAnchor_=at;
        rollRangePress_=mouse;
        rollRangeMoved_=false;
    }
    bool openMarkerMenu=false;
    if(rollRangeButton_>=0) {
        if(canSeek && !rollRangeMoved_ && std::abs(mouse.x-rollRangePress_.x)>=4.f) {
            if(rollPreview_ && !rollPreview_->wholePattern)stop();
            rollRangeMoved_=true;
        }
        if(canSeek && rollRangeMoved_ && at!=rollRangeAnchor_)
            rollTimeRange_=RollTimeRange{pattern.id,std::min(at,rollRangeAnchor_),std::max(at,rollRangeAnchor_)};
        if(!canSeek || !ui.down(rollRangeButton_)) {
            openMarkerMenu=canSeek && rollRangeButton_==1 && !rollRangeMoved_ && ruler.contains(mouse) && ui.released(1);
            rollRangeButton_=-1;
        }
    } else if(!clearedRange && canSeek && !rangeModifier &&
              (rulerPress.pressed || (rulerPress.held && ui.mouseDelta().x!=0))) {
        const double target=rulerPress.pressed?snapTime(beatAt(ui.leftPressPosition().x)):at;
        const double songBeat=std::clamp(target-projectToRoll,0.,playbackCursorLimit());
        if(rulerPress.pressed || (patternCursorHere?target!=patternAnchor:songBeat!=playbackAnchor_.value_or(seekBeat_))) {
            try {seekRollPlayback(target,songBeat);}
            catch(const std::exception &error) {status_=error.what();}
        }
    }
    rulerMarkerMenu(ruler,Beat::fromDouble(openMarkerMenu?rollRangeAnchor_:at),true,markerHit,openMarkerMenu);

    if(ui.isWindowFront("roll") && !ui.popupOpen() && !ui.modalOpen() && !ui.keyboardCaptured() &&
       !ui.down() && !rollViewDrag_ && !rulerPress.held && !markerCaptured && rollRangeButton_<0) {
        if(ui.key(gui::Key::Space,gui::ModNone,false)) {
            if(rollEditorAuditionUntil_>0.) {
                keyboardOff();
                rollEditorAuditionUntil_=0.;
            }
            try {toggleToolbarPlayback();}
            catch(const std::exception &error) {status_=error.what();}
        }
        rollNavigationShortcuts(grid.w);
        if(state.at("editable").get<bool>()) {
            if(ui.key(gui::Key::D,gui::ModCtrl,false))duplicateSelectedNotes();
            pianoToolsShortcuts();
            rollSelectionShortcuts(snapTime(beatAt(mouse.x)),cursor);
        }
    }
}
} // namespace cw
