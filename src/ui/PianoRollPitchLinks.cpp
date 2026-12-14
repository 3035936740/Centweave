// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "ui/AppShell.h"
#include "ui/AppearanceColorField.h"
#include "core/PitchLinks.h"
#include <charconv>
#include <cstdio>

namespace cw {
namespace {
float segmentDistance(gui::Vec2 at,gui::Vec2 a,gui::Vec2 b) {
    const float dx=b.x-a.x,dy=b.y-a.y;
    const float length=dx*dx+dy*dy;
    const float part=length>0.f?std::clamp(((at.x-a.x)*dx+(at.y-a.y)*dy)/length,0.f,1.f):0.f;
    return std::hypot(at.x-a.x-part*dx,at.y-a.y-part*dy);
}
void drawDraftOutline(gui::DrawList &draw,gui::Rect rect,gui::Rect grid,gui::Rgba ink) {
    constexpr float dash=4.f, gap=3.f;
    draw.fill(rect,gui::withAlpha(ink,.09f));
    for(float x=std::max(rect.x,grid.x);x<std::min(rect.right(),grid.right());x+=dash+gap) {
        const float end=std::min(x+dash,rect.right());
        draw.hline(x,end,rect.y,ink);
        draw.hline(x,end,rect.bottom()-1.f,ink);
    }
    for(float y=std::max(rect.y,grid.y);y<std::min(rect.bottom(),grid.bottom());y+=dash+gap) {
        const float end=std::min(y+dash,rect.bottom());
        draw.vline(rect.x,y,end,ink);
        draw.vline(rect.right()-1.f,y,end,ink);
    }
}
}

bool AppShell::editRollPitchLinks(Pattern &pattern,std::string_view channel,gui::Rect grid,
                                 std::span<const std::size_t> visible,
                                 const std::function<gui::Vec2(const Note &,bool)> &point,
                                 const std::function<std::pair<Note,float>(gui::Vec2)> &draftAt,
                                 const Note *hit,bool left,bool right,bool editable,bool &handleHovered) {
    if(!rollPitchLinkMode_ && !hasPitchLinks(pattern))return false;
    auto &gui=g();
    auto &draw=gui.dl();
    const auto &theme=gui.theme();
    const auto mouse=gui.mouse();
    const auto probe=left?gui.leftPressPosition():mouse;
    const bool pick=rollPitchLinkMode_ && editable && !gui.popupOpen() && grid.contains(probe) && gui.layerHovered();
    const auto &notes=pattern.notes;
    std::unordered_map<std::string_view,const Note *> byId;
    byId.reserve(notes.size());
    for(const auto &note:notes)if(note.channelId==channel)byId.emplace(note.id,&note);
    const auto findNote=[&](std::string_view id)->const Note * {
        const auto found=byId.find(id);
        return found==byId.end()?nullptr:found->second;
    };
    auto &gesture=rollPitchLinkGesture_;
    if(!editable || !rollPitchLinkMode_ || !findNote(gesture.source) || gui.focusLost() ||
       (!gesture.source.empty() && gui.isWindowFront("roll") && gui.key(gui::Key::Escape)))
        gesture={};
    const auto grip=[&](const Note &note,bool tail=false) {
        auto at=point(note,tail);
        const float width=float(note.duration.value()*beatWidth_);
        const float inset=std::min(width*.24f,9.f);
        at.x+=tail?-inset:inset;
        return at;
    };
    const auto radius=[&](const Note &note) {
        return std::clamp(float(note.duration.value()*beatWidth_)*.13f,1.f,3.6f);
    };
    const Note *portNote=nullptr;
    bool portTail=false;
    float portDistance=7.f;
    if(pick)for(const auto index:visible) {
        const auto &note=notes[index];
        if(note.channelId!=channel)continue;
        for(const bool tail:{false,true}) {
            const auto at=grip(note,tail);
            const float distance=std::hypot(probe.x-at.x,probe.y-at.y);
            if(grid.contains(at) && distance<=radius(note)+2.f && distance<portDistance) {
                portNote=&note;portTail=tail;portDistance=distance;
            }
        }
    }
    handleHovered=portNote!=nullptr;
    if(handleHovered)gui.setCursor(gui::Cursor::Hand);
    if(gesture.press && (gui.down(0) || gui.released(0))) {
        const auto from=*gesture.press;
        gesture.dragging|=std::hypot(mouse.x-from.x,mouse.y-from.y)>=4.f;
    }
    const Note *edgeTarget=nullptr;
    const PitchLink *edgeHit=nullptr;
    float closest=6.f;
    const auto normalInk=gui::mix(theme.textBright,theme.accent,.32f);
    const auto &savedEditor=rollPitchLinkEditor_;
    const bool editorOpen=gui.isPopupOpen("pitch-link-editor");
    draw.pushClip(grid);
    for(const auto &note:notes) {
        if(note.channelId!=channel)continue;
        for(const auto &link:note.pitchLinks) {
            const auto *source=findNote(link.source);
            if(!source)continue;
            const auto a=grip(*source,link.endpoints.sourceTail),b=grip(note,link.endpoints.targetTail);
            if(std::max(a.x,b.x)<grid.x-18.f || std::min(a.x,b.x)>grid.right()+18.f ||
               std::max(a.y,b.y)<grid.y-18.f || std::min(a.y,b.y)>grid.bottom()+18.f)continue;
            const float dx=b.x-a.x,dy=b.y-a.y,length=std::hypot(dx,dy);
            const gui::Vec2 bend{(a.x+b.x)*.5f+(length<8.f?14.f:0.f),
                                 (a.y+b.y)*.5f-(length<8.f?16.f:0.f)};
            const auto label=rollPitchLinkMode_?pitchLinkLabel(link.interval,rollPitchLinkLabelArrows_):std::string{};
            const gui::Rect caption{bend.x+4,bend.y-18,gui.font().measure(label,theme.smallFont)+10,17};
            const float distance=caption.contains(mouse)?0.f:
                std::min(segmentDistance(mouse,a,bend),segmentDistance(mouse,bend,b));
            const bool hover=pick && !hit && !portNote && distance<6.f;
            if(hover && distance<closest) {
                closest=distance;
                edgeTarget=&note;
                edgeHit=&link;
            }
            const bool editing=editorOpen && savedEditor.source==source->id && savedEditor.target==note.id;
            const bool selected=selected_==note.id || selected_==source->id;
            const auto rgb=editing?appearanceColor(savedEditor.arrowColor):link.arrowColor;
            const auto color=editing && !savedEditor.error.empty()?theme.red:
                rgb?gui::Rgba{0xff000000u|*rgb}:hover || editing?theme.accent:normalInk;
            const auto ink=gui::withAlpha(color,hover || editing || selected?1.f:rollPitchLinkMode_?.84f:.58f);
            draw.line(a,bend,ink,hover || editing?2.5f:1.5f);
            draw.line(bend,b,ink,hover || editing?2.5f:1.5f);
            if(!rollPitchLinkMode_)draw.circle(a,2.f,ink);
            const float lastLength=std::hypot(b.x-bend.x,b.y-bend.y);
            if(rollPitchLinkMode_ && lastLength>0.f) {
                const float ux=(b.x-bend.x)/lastLength,uy=(b.y-bend.y)/lastLength;
                const float size=std::min(8.f,lastLength);
                const float clearance=radius(note)+2.f;
                if(lastLength>clearance+2.f) {
                    const gui::Vec2 tip{b.x-ux*clearance,b.y-uy*clearance};
                    const gui::Vec2 base{tip.x-ux*size,tip.y-uy*size};
                    draw.triangle(tip,{base.x-uy*3.5f,base.y+ux*3.5f},{base.x+uy*3.5f,base.y-ux*3.5f},ink);
                }
            }
            if(rollPitchLinkMode_) {
                draw.roundFill(caption,2.f,gui::withAlpha(theme.panelDark,.94f));
                draw.text(gui.font(),caption.x+5,caption.y+2,label,theme.textBright,theme.smallFont);
            }
        }
    }
    const auto *pending=findNote(gesture.source);
    const auto *destination=portNote?portNote:hit;
    std::optional<std::pair<Note,float>> cursorCell;
    std::optional<PitchLinkInterval> suggestion;
    if(pending && pick && destination!=pending) {
        cursorCell=draftAt(probe);
        auto &cursorNote=cursorCell->first;
        const double reference=document_.referenceHz;
        const double sourceHz=pending->pitch.hz(reference);
        const double desiredHz=destination?destination->pitch.hz(reference):cursorNote.pitch.hz(reference);
        const double cents=1200.*(std::log2(desiredHz)-std::log2(sourceHz));
        const auto ratio=nearestPitchLinkRatio(cents);
        suggestion=PitchLinkInterval{{ratio},0.,ratio.numerator==ratio.denominator && cents<0.};
        cursorNote.pitch.value=pitchLinkedFrequency(sourceHz,*suggestion);
        const auto end=destination?grip(*destination,portTail):grip(cursorNote);
        draw.line(grip(*pending,gesture.tail),end,gui::withAlpha(theme.accent,.83f),1.5f);
        const auto cell=point(cursorNote,false);
        const float y=destination?end.y:cell.y;
        const float half=std::clamp(grid.h/std::max(1.f,highMidi_-lowMidi_)*.47f,4.f,10.f);
        const gui::Rect tile{cell.x,y-half,std::max(5.f,cursorCell->second),half*2.f};
        const auto gray=theme.dark?gui::rgba(196,196,196):gui::rgba(91,91,91);
        if(grid.overlaps(tile)) {
            draw.fill(tile,gui::withAlpha(gray,.24f));
            draw.stroke(tile,gui::withAlpha(gray,.72f));
            const auto label=pitchLinkLabel(*suggestion,rollPitchLinkLabelArrows_);
            const float width=std::min(gui.font().measure(label,theme.smallFont)+10.f,grid.w);
            const gui::Rect caption{std::clamp(tile.x,grid.x,grid.right()-width),
                                    std::max(grid.y,tile.y-18.f),width,16.f};
            draw.roundFill(caption,2.f,gui::withAlpha(theme.panelDark,.94f));
            draw.text(gui.font(),caption.x+5.f,caption.y+2.f,label,theme.textBright,theme.smallFont,caption.w-10.f);
        }
        gui.hint(L("Choose a note or click empty space to add a linked note."));
    }
    if(rollPitchLinkMode_)for(const auto index:visible) {
        const auto &note=notes[index];
        if(note.channelId!=channel)continue;
        const float r=radius(note);
        for(const bool tail:{false,true}) {
            const auto at=grip(note,tail);
            if(!grid.grow(r+1.f).contains(at))continue;
            const bool active=(pending==&note && gesture.tail==tail) || (portNote==&note && portTail==tail);
            draw.circle(at,r+.55f,theme.panelDark);
            draw.ring(at,r,active?theme.accent:theme.textBright,r>=2.f?1.12f:.75f);
        }
    }
    if(editorOpen && !savedEditor.error.empty()) {
        const auto *from=findNote(savedEditor.source),*to=findNote(savedEditor.target);
        if(from && to)draw.line(grip(*from,savedEditor.endpoints.sourceTail),grip(*to,savedEditor.endpoints.targetTail),
                               gui::withAlpha(theme.red,.84f),2.f);
    }
    draw.popClip();

    const auto existingEdge=[&](const Note &target,std::string_view source)->const PitchLink * {
        const auto found=std::ranges::find(target.pitchLinks,source,&PitchLink::source);
        return found==target.pitchLinks.end()?nullptr:&*found;
    };
    const auto startEditor=[&](const Note &target,const Note &source,PitchLinkEndpoints endpoints,
                               bool newNote,const PitchLinkInterval *suggested=nullptr) {
        auto &editor=rollPitchLinkEditor_;
        editor={.source=source.id,.target=target.id,.value="3/2",.endpoints=endpoints};
        if(newNote)editor.draft=target;
        const auto *edge=newNote?nullptr:existingEdge(target,source.id);
        const auto *interval=edge?&edge->interval:suggested;
        if(interval && interval->factors.size()==1 && interval->cents==0.) {
            auto [n,d]=interval->factors.front();
            editor.direction=n<d || interval->downAtUnison;
            editor.value=std::to_string(std::max(n,d))+"/"+std::to_string(std::min(n,d));
        } else if(edge && edge->interval.factors.empty()) {
            editor.kind=1;
            editor.direction=edge->interval.cents<0. || edge->interval.downAtUnison;
            char cents[64];
            std::snprintf(cents,sizeof cents,"%.17g",std::abs(edge->interval.cents));
            editor.value=cents;
        } else if(edge) {
            editor.value.clear();
        } else {
            editor.direction=target.pitch.hz(document_.referenceHz)<source.pitch.hz(document_.referenceHz);
        }
        if(edge && edge->arrowColor){
            char hex[8];
            std::snprintf(hex,sizeof(hex),"#%06X",unsigned(*edge->arrowColor));
            editor.arrowColor=hex;
        }
        editor.initialValue=editor.value;
        editor.initialKind=editor.kind;
        editor.initialDirection=editor.direction;
        gesture={};
        gui.openPopup("pitch-link-editor");
    };
    const bool releasedGrip=gesture.press && gui.released(0);
    const bool dropped=releasedGrip && gesture.dragging;
    if(releasedGrip || !gui.down(0)) {
        gesture.press.reset();
        gesture.dragging=false;
    }
    bool consumed=false;
    if(pending && ((pick && (left || right)) || dropped)) {
        if(pick && !right && destination && destination!=pending)
            startEditor(*destination,*pending,{gesture.tail,portTail},false,&*suggestion);
        else if(pick && !right && !destination && notes.size()<100000)
            startEditor(cursorCell->first,*pending,{gesture.tail,false},true,&*suggestion);
        else gesture={};
        consumed=true;
    } else if(pick && edgeHit && (left || right)) {
        if(const auto *source=findNote(edgeHit->source))
            startEditor(*edgeTarget,*source,edgeHit->endpoints,false);
        consumed=true;
    } else if(pick && left && portNote) {
        gesture={portNote->id,portTail,false,gui.down(0)?std::optional{probe}:std::nullopt};
        rollSlideSource_.clear();
        consumed=true;
    }
    if(consumed)gui.requestRedraw();
    constexpr float popupWidth=347.f;
    auto popupAnchor=grid;
    auto popupSide=gui::Side::Cursor;
    if(savedEditor.draft) {
        const auto begin=point(*savedEditor.draft,false),end=point(*savedEditor.draft,true);
        const bool openRight=gui.screen().right()-end.x>=popupWidth+12.f;
        popupAnchor={openRight?end.x+10.f:begin.x-10.f,begin.y,0.f,0.f};
        popupSide=openRight?gui::Side::Right:gui::Side::Left;
    }
    if(!gui.beginPopup("pitch-link-editor",popupAnchor,popupWidth,0,popupSide)) {
        rollPitchLinkEditor_.draft.reset();
        return consumed || gesture.dragging;
    }
    auto &editor=rollPitchLinkEditor_;
    const auto *source=findNote(editor.source);
    const auto *target=editor.draft?&*editor.draft:findNote(editor.target);
    if(!source || !target || !rollPitchLinkMode_) {
        gui.closePopup();
        gui.endPopup();
        editor.draft.reset();
        return true;
    }
    const auto *old=editor.draft?nullptr:existingEdge(*target,editor.source);
    const auto intervalFromEditor=[&] {
        PitchLinkInterval interval;
        if(editor.kind==0) {
            const auto ratio=parsePitchLinkRatio(editor.value,editor.direction!=0);
            if(!ratio)throw std::invalid_argument(L("Enter a positive frequency ratio."));
            interval.factors.push_back(*ratio);
            interval.downAtUnison=editor.direction && ratio->numerator==ratio->denominator;
        } else {
            const auto [end,error]=std::from_chars(editor.value.data(),editor.value.data()+editor.value.size(),interval.cents);
            if(error!=std::errc{} || end!=editor.value.data()+editor.value.size() ||
               !std::isfinite(interval.cents) || interval.cents<0.)
                throw std::invalid_argument(L("Enter a finite, nonnegative cent value."));
            if(editor.direction && interval.cents!=0.)interval.cents=-interval.cents;
            else if(editor.direction)interval.downAtUnison=true;
        }
        return interval;
    };
    const std::array<std::string_view,2> kinds{L("Frequency ratio"),L("Cent interval")},directions{L("↑ Up"),L("↓ Down")};
    gui.label(gui.menuRow(23),L("Pitch Linking"),theme.textBright);
    const auto frequencyRow=gui.menuRow(21);
    const double sourceHz=source->pitch.hz(document_.referenceHz);
    double targetHz=target->pitch.hz(document_.referenceHz);
    bool restore=false;
    if(old) {
        const auto row=gui.menuRow(25);
        gui.label(row,pitchLinkLabel(old->interval,rollPitchLinkLabelArrows_),theme.accent);
        if(canRestoreLinkedPitch(*old))
            restore=gui.button(L("Restore linked pitch"),row.takeRight(142).takeTop(22));
    }
    const auto choices=gui.menuRow(28).shrink(0,2);
    const int kind=gui.segmented("kind",choices.takeLeft(choices.w*.48f),kinds,editor.kind);
    if(kind!=editor.kind) {
        editor.kind=kind;
        editor.value=kind==0?"3/2":"100";
        editor.error.clear();
    }
    editor.direction=gui.segmented("direction",choices.takeRight(choices.w*.48f),directions,editor.direction);
    gui.textField("interval",gui.menuRow(28).shrink(0,2),editor.value,editor.kind==0?"3/2":"1200");
    const auto colorRow=gui.menuRow(28).shrink(0,2);
    gui.label(colorRow.takeLeft(115),L("Arrow color"),theme.text);
    appearanceColorField(gui,colorRow.cutLeft(115),"link-color",editor.arrowColor,language_);
    const auto rgb=appearanceColor(editor.arrowColor);
    const bool validColor=editor.arrowColor.empty() || rgb.has_value();
    const bool styleOnly=old && editor.value==editor.initialValue && editor.kind==editor.initialKind &&
        editor.direction==editor.initialDirection && editor.endpoints==old->endpoints;
    if(!validColor)gui.label(gui.menuRow(22),L("Enter a color as #RRGGBB."),theme.red);
    if(editor.draft) {
        auto preview=*editor.draft;
        try {
            const double hz=pitchLinkedFrequency(sourceHz,intervalFromEditor());
            if(std::isfinite(hz) && hz>0.)targetHz=preview.pitch.value=hz;
        } catch(const std::invalid_argument &) {}
        const auto a=point(preview,false),b=point(preview,true);
        const float half=std::clamp(grid.h/std::max(1.f,highMidi_-lowMidi_)*.43f,3.5f,9.f);
        const gui::Rect box{a.x,a.y-half,std::max(3.f,b.x-a.x-1.f),half*2};
        const auto ink=!editor.error.empty()?theme.red:rgb?gui::Rgba{0xff000000u|*rgb}:theme.accent;
        draw.pushClip(grid);
        draw.line(grip(*source,editor.endpoints.sourceTail),grip(preview),gui::withAlpha(ink,.8f),1.5f);
        if(grid.overlaps(box))drawDraftOutline(draw,box,grid,ink);
        draw.popClip();
    }
    char pair[96];
    std::snprintf(pair,sizeof pair,"%.5g Hz   →   %.5g Hz",sourceHz,targetHz);
    gui.label(frequencyRow,pair,theme.textDim);
    if(!editor.error.empty()) {
        const auto width=gui.popupContent().w;
        gui.textWrapped(gui.menuRow(gui.wrappedHeight(width,editor.error,theme.smallFont)+6),
                        editor.error,theme.red,theme.smallFont);
    }
    const auto controls=gui.menuRow(29).shrink(0,2);
    if(restore) {
        try {
            auto before=document_;
            restoreLinkedPitch(pattern,editor.target,editor.source,document_.referenceHz);
            changed(std::move(before),true);
            gui.closePopup();
        } catch(const std::exception &error) {
            editor.error=error.what();
            gui.requestRedraw();
        }
    } else if(gui.button(L("Apply"),controls.takeRight(100),gui::ButtonStyle::Accent,validColor && (styleOnly || !editor.value.empty()))) {
        try {
            auto interval=styleOnly?PitchLinkInterval{}:intervalFromEditor();
            auto before=document_;
            auto targetId=editor.target;
            if(editor.draft) {
                if(notes.size()>=100000)throw std::invalid_argument(L("Note repeat exceeds note limit"));
                auto note=*editor.draft;
                note.id=targetId=newId();
                pattern.notes.push_back(std::move(note));
            }
            try {
                // Recoloring a composite or manually offset interval must not retune its notes.
                if(!styleOnly)setPitchLink(pattern,editor.source,targetId,std::move(interval),document_.referenceHz,editor.endpoints);
                auto &links=std::ranges::find(pattern.notes,targetId,&Note::id)->pitchLinks;
                std::ranges::find(links,editor.source,&PitchLink::source)->arrowColor=rgb;
            } catch(...) {
                if(editor.draft)pattern.notes.pop_back();
                throw;
            }
            if(editor.draft)syncRollArrangement(before);
            editor.draft.reset();
            selected_=targetId;
            noteSelection_={selected_};
            changed(std::move(before),true);
            gui.closePopup();
        } catch(const std::exception &error) {
            editor.error=error.what();
            gui.requestRedraw();
        }
    } else if(editor.draft && gui.button(L("Cancel"),controls.takeLeft(100))) {
        editor.draft.reset();
        gui.closePopup();
    } else if(old && gui.button(L("Unlink"),controls.takeLeft(100))) {
        auto before=document_;
        removePitchLink(pattern,editor.source,editor.target);
        changed(std::move(before),true);
        gui.closePopup();
    }
    gui.endPopup();
    return true;
}
}
