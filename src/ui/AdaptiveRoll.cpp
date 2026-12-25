// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "ui/AppShell.h"
#include "core/NotePitchCurve.h"
#include "core/PedalAutomation.h"
#include "core/PluginFormat.h"
#include "ui/RollMarkerTimeline.h"
#include <cstdio>

namespace cw {
namespace {
using gui::Rect;
using gui::Vec2;
using gui::Align;
using gui::ButtonStyle;
std::string number(double x,const char *format) {
    char text[64];
    std::snprintf(text,sizeof text,format,x);
    return text;
}
std::string shiftText(double value) {
    return std::abs(value)<.00005?"0.000":number(value,"%+.4f");
}
std::string cents(double offset) {return shiftText(offset)+" ¢";}
std::string ratio(const PitchLinkInterval &r) {
    return r.factors.empty()?"—":pitchLinkLabel(r,false);
}
void dashed(gui::DrawList &draw,Vec2 a,Vec2 b,Rect rect,gui::Rgba color) {
    const auto dx=b.x-a.x,dy=b.y-a.y;
    const auto length=std::hypot(dx,dy);
    if(!std::isfinite(length) || length<1)return;
    // Clip the parameter range before subdividing a long, off-screen link.
    float lo=0,hi=1;
    const auto clip=[&](float p,float d,float first,float last) {
        if(std::abs(d)<1.e-5f)return p>=first && p<=last;
        const auto l=(first-p)/d,r=(last-p)/d;
        lo=std::max(lo,std::min(l,r));
        hi=std::min(hi,std::max(l,r));
        return hi>lo;
    };
    if(!clip(a.x,dx,rect.x,rect.right()) || !clip(a.y,dy,rect.y,rect.bottom()))return;
    auto point=[&](float d){return Vec2{std::lerp(a.x,b.x,d/length),std::lerp(a.y,b.y,d/length)};};
    const auto count=std::min(2048,int(std::ceil((hi-lo)*length/8)));
    for(int i=0;i<count;++i) {
        const float start=lo*length+8*i;
        draw.line(point(start),point(std::min(start+4.f,hi*length)),color,1.4f);
    }
}
} // namespace

void AppShell::invalidateAdaptive(bool reset) {
    auto &a=adaptive_;
    a.stop.request_stop();
    a.reset|=reset;
    a.dirty=true;
    a.applied=false;
    a.dismissed=false;
    a.flashes.clear();
    a.error.clear();
}

void AppShell::adaptiveDrawing(const Pattern &pattern,std::string_view channel,Rect grid,
                              std::span<const std::size_t> visible,
                              const std::function<Vec2(const Note &,bool)> &point,
                              const std::function<const Note *(std::string_view)> &findNote) {
    auto &a=adaptive_;
    auto &ui=g();
    auto &dl=ui.dl();
    const auto &theme=ui.theme();
    const auto &view=linkSnap_.settings.adaptive;
    const bool preview=!a.dirty && !a.dismissed && !a.applied && !a.task.valid() &&
        a.channel==channel && a.pattern==pattern.id && a.result.applicable() && !selecting_;
    const auto elapsed=(ui.time()-a.flashAt)/.5;
    const float pulse=view.pulse && elapsed>=0 && elapsed<1?float(4*elapsed*(1.-elapsed)):0.f;
    if(pulse>0)ui.requestRedraw();
    const float half=std::clamp(grid.h/std::max(1.f,highMidi_-lowMidi_)*.47f,4.f,10.f);
    dl.pushClip(grid);
    for(const auto i:visible) {
        const auto &n=pattern.notes[i];
        if(n.channelId!=channel)continue;
        const auto it=preview?a.result.layers.find(n.id):a.result.layers.end();
        const auto &layer=it!=a.result.layers.end()?it->second:n.adaptive;
        if(!layer || !layer->enabled)continue;
        const auto left=point(n,false),right=point(n,true);
        if(pulse>0 && a.flashes.contains(n.id)) {
            const auto glow=Rect{left.x,left.y-half,std::max(3.f,right.x-left.x),half*2}.grow(4*pulse);
            dl.fill(glow,gui::withAlpha(theme.accent,pulse*.28f));
            dl.stroke(glow,gui::withAlpha(theme.textBright,pulse));
        }
        float previous=-1.e9f;
        for(const auto &r:layer->relations) {
            const Vec2 to{left.x+float(r.at.value()*beatWidth_)+4,left.y};
            if(to.x>grid.right())break;
            if(view.links && !r.source.empty() && !(r.sources&LinkExistingPath)) {
                if(const auto *source=findNote(r.source)) {
                    const auto &s=*source;
                    auto start=point(s,false);
                    start.x+=float(std::clamp(n.start.value()+r.at.value()-s.start.value(),0.,s.duration.value())*beatWidth_);
                    dashed(dl,start,to,grid,gui::withAlpha(theme.green,.88f));
                    if(!r.interval.factors.empty()) {
                        const auto text=ratio(r.interval);
                        const float w=std::min(180.f,ui.font().measure(text,theme.smallFont)+10);
                        const float x=(start.x+to.x)*.5f,y=(start.y+to.y)*.5f;
                        const bool vertical=std::abs(start.x-to.x)<w+8;
                        Rect box{x-w*.5f,y-9,w,18};
                        if(vertical) {
                            // Stacked notes share the same onset. Put each ratio
                            // beside its destination, clear of the note and shift.
                            box.x=std::min(start.x,to.x)-w-7;
                            box.y=to.y-9;
                            if(box.x<grid.x+1) {
                                box.x=std::max(start.x,to.x)+7;
                                box.y=y-9;
                            }
                        }
                        if(!vertical && std::abs(start.y-to.y)<2*half+20)
                            box.y=std::max(start.y,to.y)+half+2;
                        if(box.bottom()>grid.bottom())box.y=std::min(start.y,to.y)-half-20;
                        if(box.overlaps(grid)) {
                            dl.fill(box,gui::withAlpha(theme.panelInset,.94f));
                            dl.textIn(ui.font(),box.shrink(4,0),text,theme.green,theme.smallFont);
                        }
                    }
                }
            }
            if(view.anchors && r.anchor) {
                dl.circle(to,4,theme.panelInset);
                dl.circle(to,2.5f,theme.green);
            }
            if(to.x<grid.x || to.x<previous)continue;
            std::string label;
            const auto add=[&](const std::string &s) {if(!label.empty())label+=" · ";label+=s;};
            if(r.unresolved && view.conflicts)add("!");
            if(view.commas && !r.comma.factors.empty())add(ratio(r.comma));
            if(view.accumulated && !r.accumulated.factors.empty() &&
               (!view.commas || r.comma!=r.accumulated))add("Σ "+ratio(r.accumulated));
            if(view.offsets && !layer->offsets.empty()) {
                // A held segment can have several harmony events before its
                // next knot. Label the sounding offset, not the future one.
                const auto value=noteCurveValueAt(layer->offsets,r.at.value(),0.,
                    [](const auto &p){return p.cents;});
                add(std::abs(value)<.00005?"0.000¢":number(value,std::abs(value)<.005?"%+.4f¢":"%+.2f¢"));
            }
            if(label.empty())continue;
            const auto width=std::min(194.f,ui.font().measure(label,theme.smallFont)+10.f);
            const Rect tag{to.x-3,to.y-half-17,width,16};
            dl.fill(tag,gui::withAlpha(theme.panelInset,.94f));
            dl.textIn(ui.font(),tag.shrink(4,0),label,r.unresolved?theme.yellow:theme.textBright,theme.smallFont);
            previous=tag.right();
        }
    }
    dl.popClip();
}

void AppShell::adaptivePanel() {
    auto &a=adaptive_;
    auto &ui=g();
    const auto &t=ui.theme();
    const auto &channel=document_.channels[channelIndex_];
    auto &pattern=document_.patterns[patternIndex_];
    const bool teaching=guide_.open && guide_.wanted=="adaptive-preview" && !guide_.observed;
    // Editing a link in the preceding exercise leaves one note selected.
    // Keep the roll accessible until the learner has made a group.
    const bool choosing=guide_.open && guide_.lesson=="link-adaptive" && !guide_.observed && noteSelection_.size()<2;
    if(!rollWin_.open || !adaptiveMode() || pattern.audioClip || selecting_ || dragging_ || choosing ||
       (noteSelection_.empty() && selected_.empty())) {
        if(!a.selection.empty()) {
            invalidateAdaptive();
            a.input.reset();
            a.result={};
            a.selection.clear();
            a.reported.clear();
        }
        return;
    }
    const bool sameSelection=noteSelection_.empty()?a.selection.size()==1 && a.selection.contains(selected_):
                                                     noteSelection_==a.selection;
    if(!sameSelection || a.pattern!=pattern.id || a.channel!=channel.id) {
        if(teaching)guide_.armed=false;
        invalidateAdaptive();
        a.selection=effectiveNoteSelection();
        a.pattern=pattern.id;
        a.channel=channel.id;
        a.raise=true;
        a.reported.clear();
    }
    if(a.dismissed)return;
    if(a.reset) {
        a.reset=false;
        a.row=a.rangeStart=0;
        a.selectedRows={0};
        a.scroll=0;
        a.accepted.clear();
        a.locked.clear();
        a.ignored.clear();
        a.manual.clear();
        a.restore.reset();
        for(const auto &n:pattern.notes)if(a.selection.contains(n.id) && n.adaptive) {
            if(n.adaptive->manualReference && linkSnap_.settings.adaptive.anchor==AdaptiveAnchor::Manual)
                a.manual=n.id;
            if(n.adaptive->locked)a.locked.insert(n.id);
            for(const auto &other:n.adaptive->ignored)a.ignored.emplace(n.id,other);
        }
    }
    // No queue of obsolete selections. One immutable request can be in
    // flight. Cancellation and stale-result rejection never join a busy job.
    if(a.task.valid()) {
        ui.requestRedraw();
        if(a.task.wait_for(std::chrono::seconds{0})==std::future_status::ready) {
            auto result=a.task.get();
            if(!a.dirty && !a.stop.stop_requested()) {
                a.result=std::move(result);
                a.flashes.clear();
                std::set<std::string> detected;
                for(const auto &r:a.result.rows)if(!r.relation.comma.factors.empty()) {
                    const auto key=r.id+"|"+r.source+"|"+std::to_string(r.beat.numerator)+"/"+
                        std::to_string(r.beat.denominator)+"|"+linkInput(r.relation.comma);
                    if(!a.reported.contains(key)) {
                        a.flashes.insert(r.id);
                        a.flashes.insert(r.source);
                    }
                    detected.insert(key);
                }
                a.reported=std::move(detected);
                if(!a.flashes.empty())a.flashAt=ui.time();
            }
        }
    }
    if(a.dirty && !a.task.valid()) {
        a.dirty=false;
        a.result={};
        auto input=std::make_shared<AdaptivePreview::Input>();
        input->pattern=pattern;
        auto &ctx=input->context;
        ctx.referenceHz=document_.referenceHz;
        ctx.locked=a.locked;
        ctx.ignored=a.ignored;
        ctx.accepted=a.accepted;
        for(std::size_t i=0;i<pattern.notes.size();++i) {
            const auto &n=pattern.notes[i];
            input->positions.emplace(n.id,i);
            if(n.channelId==channel.id && a.selection.contains(n.id) && !n.muted && n.velocity>0)
                ctx.selected.push_back(n.id);
        }
        if(const auto *grid=patternTuningGrid(document_,pattern))ctx.grid=*grid;
        else ctx.grid={document_.tuning,document_.edo};
        const auto appearances=std::ranges::count_if(document_.clips,[&](const auto &clip) {
            return clip.patternId==pattern.id && clip.includesChannel(channel.id);
        });
        const auto *clip=rollArrangementClip(document_,pattern.id,channel.id,clipSelection_,playbackBeat());
        a.shared=appearances>1 || (clip && clip->repeat);
        if(a.shared) {
            // Do not project one occurrence's absolute markers or tempo
            // automation into all other occurrences of the same pattern.
            Document local;
            local.bpm=document_.bpm;
            local.clips.clear();
            for(const auto &m:document_.markers)if(m.patternId==pattern.id)local.markers.push_back(m);
            ctx.markers=rollPitchSnapMarkers(local,pattern,channel.id,{},0.);
            ctx.tempo=TempoMap(local);
        }else {
            ctx.markers=rollPitchSnapMarkers(document_,pattern,channel.id,clipSelection_,playbackBeat());
            ctx.tempo=TempoMap(document_);
            const auto occurrence=rollArrangementWindow(clip,playbackBeat());
            ctx.tempoOrigin=occurrence.origin-occurrence.local;
            if(clip)for(const auto &lane:document_.automation) {
                if(!lane.enabled || lane.outsideArrangement || lane.points.empty() || lane.channelId!=channel.id)continue;
                if(const auto *target=pedalAutomationTarget(lane.parameter);target && target->controller!=67)
                    ctx.pedals.push_back(lane);
            }
        }
        a.input=input;
        try {
            if(a.restore)input->settings=readLinkRecipe(*a.restore,&input->recent);
            else {input->settings=linkSnap_.settings;input->recent=recentLinks_;}
            if(!a.manual.empty())input->settings.adaptive.anchor=AdaptiveAnchor::Manual;
            ctx.manual=a.manual;
            a.stop=std::stop_source{};
            a.task=std::async(std::launch::async,[input,token=a.stop.get_token()] {
                try {
                    return analyzeAdaptive(input->pattern,input->context,buildLinkSnap(input->settings),input->recent,token);
                }catch(const std::exception &e) {return AdaptiveResult{.error=e.what()};}
            });
            ui.requestRedraw();
        }catch(const std::exception &error){a.error=error.what();}
    }
    if(!a.input)return;
    const auto &input=*a.input;
    const auto &ctx=input.context;
    const auto &rules=input.settings.adaptive;
    const auto &rows=a.result.rows;
    const bool busy=a.task.valid() || a.dirty;
    if(a.rect.w==0) {
        a.rect=ui.screen().centered(std::min(685.f,ui.screen().w-18),std::min(532.f,ui.screen().h-18));
        a.rect.x=std::max(a.rect.x,ui.screen().right()-a.rect.w-24);
    }
    const auto dismiss=[&] {
        if(teaching) {
            guide_.observed=guide_.armed;
            guide_.unchanged=!a.applied;
            guide_.armed=false;
        }
        a.stop.request_stop();
        a.dismissed=true;
        a.input.reset();
        a.flashes.clear();
        a.result={};
    };
    bool open=true;
    constexpr auto key="adaptive-ji";
    if(!ui.beginWindow(key,L("Adaptive Just Intonation"),a.rect,&open,0,gui::Icon::Expression,{564,446})) {
        ui.endWindow();
        if(!open)dismiss();
        return;
    }
    if(a.raise){ui.bringToFront(key);a.raise=false;}
    if(teaching)guide_.avoid=ui.windowContent();
    const auto content=ui.windowContent().shrink(11,9);
    const auto header=content.takeTop(27);
    const auto footer=content.takeBottom(26);
    const auto controls=footer.cutLeft(0);
    const auto status=content.cutBottom(33).takeBottom(23);
    const bool hasComma=!busy && std::ranges::any_of(rows,[](const AdaptiveRow &r) {
        return r.offer || !r.relation.comma.factors.empty() || !r.relation.accumulated.factors.empty();
    });
    const float detailHeight=hasComma?164.f:120.f;
    const auto detail=content.cutBottom(62).takeBottom(detailHeight);
    const auto table=content.cutTop(36).cutBottom(detailHeight+70);
    const auto message=[&](Rect rect,const std::string &text,gui::Rgba ink) {
        ui.label(rect,text,ink,t.smallFont);
        if(ui.hoverable(rect) && ui.font().measure(text,t.smallFont)>rect.w)ui.tooltip(text);
    };
    const auto index=[&](const std::string &id) {
        const auto it=input.positions.find(id);
        return it==input.positions.end()?std::string("—"):"#"+std::to_string(it->second+1);
    };
    const auto recalc=[&] {invalidateAdaptive(false);ui.requestRedraw();};
    const auto selectedNotes=ctx.selected.size();
    auto summary=std::string(a.applied?L("Applied"):L("Tuning preview"))+"    ·    "+
        std::to_string(selectedNotes)+" "+L("Notes")+"    ·    "+
        std::to_string(a.result.unresolved)+" "+L("Unresolved notes");
    if(a.selectedRows.size()>1) {
        char count[96];
        std::snprintf(count,sizeof count,L("%d selected"),int(a.selectedRows.size()));
        summary+="    ·    "+std::string(count);
    }
    message(header.cutRight(314),summary,a.result.unresolved?t.yellow:t.accent);
    const auto reference=header.takeRight(309);
    const char *strategy=rules.anchor==AdaptiveAnchor::First?"First low note":
                         rules.anchor==AdaptiveAnchor::Bass?"Follow the bass":
                         rules.anchor==AdaptiveAnchor::Common?"Preserve common tones":"Manual reference";
    ui.label(reference.takeLeft(95),L("Reference"),t.textDim,t.smallFont);
    const std::string label=a.manual.empty()?L(strategy):index(a.manual)+"  ·  "+L("Manual reference");
    if(ui.beginCombo("adaptive-reference",reference.cutLeft(99),label,240,!busy)) {
        if(ui.selectable(L("Use settings"),ui.menuRow(24),a.manual.empty())) {
            a.manual.clear();
            recalc();
            ui.closePopup();
        }
        for(const auto &id:ctx.selected) {
            const auto &n=input.pattern.notes[input.positions.at(id)];
            const auto option=index(id)+"    "+number(n.start.value(),"%.3f")+"    "+
                number(n.pitch.hz(ctx.referenceHz),"%.4f Hz");
            if(ui.selectable(option,ui.menuRow(24),a.manual==id)) {
                a.manual=id;
                recalc();
                ui.closePopup();
            }
        }
        ui.endPopup();
    }
    const auto headings=table.takeTop(27);
    const auto list=table.cutTop(27);
    ui.panel(table,t.panelInset,t.border);
    ui.dl().fill(headings.shrink(1),gui::mix(t.menu,t.panelInset,.4f));
    const auto cell=[](Rect r,float start,float width) {
        return r.cutLeft(start*r.w).takeLeft(width*r.w).shrink(5,0);
    };
    const auto cells=[&](Rect r,std::string beat,std::string id,std::string source,std::string interval,
                         std::string target,std::string delta,std::string comma,gui::Rgba ink,bool heading) {
        r=r.cutLeft(4).cutRight(14);
        message(cell(r,0,.112f),beat,ink);
        message(cell(r,.112f,.095f),id,ink);
        message(cell(r,.207f,.135f),source,ink);
        message(cell(r,.342f,.168f),interval,heading || interval=="—"?ink:t.green);
        ui.label(cell(r,.51f,.17f),target,ink,t.smallFont,Align::Right);
        ui.label(cell(r,.68f,.154f),delta,ink,t.smallFont,Align::Right);
        message(cell(r,.844f,.156f),comma,heading || comma=="—"?ink:t.accent);
    };
    cells(headings,L("Beat"),L("Note"),L("From"),L("Frequency ratio"),L("Target (Hz)"),L("Tuning shift (¢)"),"Comma",t.textDim,true);
    if(busy || rows.empty()) {
        const auto text=busy?L("Analyzing in background..."):L(a.result.error.c_str());
        ui.textWrapped(list.shrink(15,10),text,busy?t.textDim:t.yellow,t.fontSize);
    }else {
        const float height=26.f;
        if(a.row>=rows.size() || a.rangeStart>=rows.size() ||
           (!a.selectedRows.empty() && *a.selectedRows.rbegin()>=rows.size())) {
            a.row=a.rangeStart=0;
            a.selectedRows={0};
        }
        const auto origin=ui.beginScroll("adaptive-rows",list,rows.size()*height,a.scroll);
        const auto first=std::size_t(std::max(0.f,a.scroll)/height);
        for(auto i=first;i<std::min(rows.size(),first+std::size_t(list.h/height)+2);++i) {
            gui::Gui::Scope scope(ui,i+1);
            const auto &v=rows[i];
            const auto &r=v.relation;
            const Rect line{origin.x,origin.y+height*i,list.w,height};
            if(i%2)ui.dl().fill(line.cutRight(11),gui::withAlpha(t.text,.034f));
            const bool selected=a.selectedRows.contains(i);
            if(teaching && !guide_.armed && a.selection.size()>=2 && !guide_.layer &&
               line.y>=list.y && line.bottom()<=list.bottom() && (i>0 || rows.size()==1)) {
                const auto values=line.cutRight(14);
                guideMark("adaptive-preview",values.cutLeft(values.w*.5f).takeLeft(values.w*.34f));
                guide_.prompt="Click the highlighted row. Compare Target (Hz) and Tuning shift. This only selects a row.";
            }
            if(ui.selectable("##relation",line.cutRight(11),selected)) {
                if(teaching && a.selection.size()>=2)guide_.armed=true;
                if(ui.shift()) {
                    if(!ui.ctrl())a.selectedRows.clear();
                    for(auto j=std::min(i,a.rangeStart);j<=std::max(i,a.rangeStart);++j)a.selectedRows.insert(j);
                }else {
                    a.rangeStart=i;
                    if(!ui.ctrl())a.selectedRows.clear();
                    if(ui.ctrl() && selected)a.selectedRows.erase(i);
                    else a.selectedRows.insert(i);
                }
                a.row=a.selectedRows.empty() || a.selectedRows.contains(i)?i:*a.selectedRows.begin();
                ui.requestRedraw();
            }
            if(selected && i==a.row)ui.dl().fill(line.cutRight(11).takeRight(3).shrink(0,4),t.accent);
            const auto id=(r.unresolved?"! ":"")+index(v.id);
            const auto from=r.anchor && v.source.empty()?std::string(L("Reference")):index(v.source);
            cells(line,number(v.beat.value(),"%.3f"),id,from,ratio(r.interval),number(v.targetHz,"%.4f"),
                shiftText(v.offset),ratio(r.comma),r.unresolved?t.yellow:t.text,false);
        }
        ui.endScroll();
    }
    std::function<void(Pattern &)> pending;
    std::optional<AdaptiveBaseAction> baseAction;
    bool commitPreview=false;
    const auto mutate=[&](auto fn,bool applied=false) {
        pending=std::move(fn);
        commitPreview=applied;
    };
    const auto commit=[&] {
        try {
            if(a.dirty || (!a.applied && (pattern!=input.pattern || document_.referenceHz!=ctx.referenceHz)))
                throw std::invalid_argument("The selection changed. Recalculate first.");
            auto next=document_;
            pending(next.patterns[patternIndex_]);
            validate(next);
            if(document_!=next) {
                auto before=std::exchange(document_,std::move(next));
                changed(before);
            }
            a.applied=commitPreview;
            if(commitPreview){a.dirty=false;a.reset=false;}
            ui.requestRedraw();
        }catch(const std::exception &e){a.error=e.what();}
    };
    ui.panel(detail,gui::mix(t.panelInset,t.menu,.32f),t.border);
    const auto inner=detail.shrink(9,6);
    std::vector<std::size_t> editRows;
    if(!busy && !rows.empty() && !a.selectedRows.empty()) {
        const auto &v=rows[a.row];
        const auto &r=v.relation;
        const auto compact=inner.takeTop(21);
        std::string reason=L(v.reason.c_str());
        if(v.transition)reason+="  ·  "+std::string(L("Transition target"));
        if(v.uncertain)reason+="  ·  "+std::string(L("Measured pitch"));
        if(!v.marker.empty())reason+="  ·  "+v.marker;
        if(r.sources)reason+="  ·  "+linkSourceNames(r.sources);
        message(compact,reason,r.unresolved?t.yellow:t.textBright);
        const auto edit=a.result.baseEdits.find(v.id);
        const auto baseHz=edit==a.result.baseEdits.end()?v.baseHz:edit->second.hz(ctx.referenceHz);
        const bool exact=v.sourceHz>0. && !r.interval.factors.empty() && r.interval.cents==0. && !r.unresolved;
        std::string pitch;
        if(exact) {
            pitch=index(v.source)+"  "+number(v.sourceHz,"%.7f Hz")+" × "+ratio(r.interval)+
                "  =  "+index(v.id)+"  "+number(v.targetHz,"%.7f Hz")+"    ·    "+cents(pitchLinkCents(r.interval));
        }else {
            pitch=index(v.id)+"    "+number(baseHz,"%.5f Hz")+"  →  "+
                number(v.targetHz,"%.5f Hz")+"    "+cents(v.offset);
        }
        message(inner.cutTop(21).takeTop(22),pitch,t.text);
        std::string comma;
        if(!r.comma.factors.empty()) {
            const auto size=pitchLinkCents(r.comma);
            comma=std::string(L(commaSizeLabel(size,!v.commaName.empty())))+"  "+ratio(r.comma)+"  "+commaCents(size);
            if(!v.commaName.empty())comma+="  ·  "+std::string(v.commaName);
        }
        if(!r.accumulated.factors.empty())
            comma+="    Σ "+ratio(r.accumulated)+"  "+commaCents(pitchLinkCents(r.accumulated));
        message(inner.cutTop(43).takeTop(21),comma,t.accent);
        const auto alternative=inner.cutTop(65).takeTop(22);
        if(v.offer) {
            const auto &path=*v.offer;
            const auto basis=path.sources&LinkExistingPath?"Existing link path":"Confirmed return";
            const auto formula=std::string(L(basis))+"    "+ratio(path.product)+" = "+ratio(path.result)+"   "+commaCents(path.cents)+
                "   ·   "+L("Residual")+" "+ratio(path.residual);
            message(alternative.cutRight(152),formula,t.accent);
            if(rules.comma==AdaptiveComma::Offer) {
                bool take=a.accepted.contains(v.decision);
                if(ui.checkbox(L("Use this path"),alternative.takeRight(146),take,!v.blocked)) {
                    if(take)a.accepted.insert(v.decision);else a.accepted.erase(v.decision);
                    recalc();
                }
            }
        }
        const auto baseLine=inner.cutBottom(31).takeBottom(26);
        const auto &layer=a.result.layers.at(v.id);
        std::string readout=std::string(L("Base pitch"))+"  "+number(baseHz,"%.5f Hz");
        if(exact) {
            const auto ideal=pitchLinkedFrequency(v.sourceHz,r.interval);
            const auto error=hzToCents(v.targetHz,ideal);
            readout+="    ·    "+std::string(L("Ratio error"))+"  "+cents(error);
        }
        const auto actions=inner.takeBottom(25);
        const float width=std::min(148.f,std::floor((actions.w-130.f)/3.f));
        const auto buttons=actions.takeRight(width*3+12);
        const auto canIgnore=[&](auto i){return !rows[i].source.empty() && !(rows[i].relation.sources&LinkExistingPath);};
        const bool showIgnore=std::ranges::any_of(a.selectedRows,canIgnore);
        const auto stats=baseLine.cutRight((showIgnore?114.f:0.f)+(a.ignored.empty()?0.f:116.f));
        message(stats,readout,t.textBright);
        if(exact && ui.hoverable(stats))
            ui.tooltip(readout+"\n"+L("Ratio error compares the tuning target with the source frequency times the ratio, before expression and instrument playback."));
        const auto editBase=[&](Rect box,AdaptiveBaseAction action,const char *title,const char *tip) {
            const auto eligible=[&](std::size_t i) {
                const auto &entry=rows[i];
                return !adaptiveBaseBlock(entry,a.result.layers.at(entry.id),action);
            };
            const auto *blocked=adaptiveBaseBlock(v,layer,action);
            if(blocked && std::ranges::any_of(a.selectedRows,eligible))blocked=nullptr;
            if(ui.button(L(title),box,ButtonStyle::Normal,!blocked)) {
                baseAction=action;
                for(auto i:a.selectedRows)if(eligible(i))editRows.push_back(i);
            }
            if(ui.hoverable(box)) {
                std::string help=L(blocked?blocked:tip);
                if(!blocked && a.selectedRows.size()==1 && action==AdaptiveBaseAction::Restore) {
                    const auto hz=layer->originalPitch?layer->originalPitch->hz(ctx.referenceHz):v.baseHz;
                    help+="\n"+number(hz,"%.6f Hz");
                }
                ui.tooltip(help);
            }
        };
        editBase(buttons.takeLeft(width),AdaptiveBaseAction::WriteRatio,"Write ratio to base",
                 "Write the exact target as the base pitch and zero its tuning offset. Click Apply to save.");
        editBase(buttons.cutLeft(width+6).takeLeft(width),AdaptiveBaseAction::Restore,"Restore original pitch",
                 "Restore this note's original base pitch without adaptive tuning. Click Apply to save.");
        bool locked=std::ranges::all_of(a.selectedRows,[&](auto i){return a.locked.contains(rows[i].id);});
        if(ui.checkbox(L("Lock pitch"),actions.cutRight(buttons.w+6),locked)) {
            for(auto i:a.selectedRows) {
                if(locked)a.locked.insert(rows[i].id);else a.locked.erase(rows[i].id);
            }
            recalc();
        }
        if(showIgnore) {
            if(ui.button(L("Ignore link"),baseLine.cutRight(a.ignored.empty()?0.f:116.f).takeRight(108),ButtonStyle::Flat)) {
                for(auto i:a.selectedRows)if(canIgnore(i))a.ignored.emplace(rows[i].id,rows[i].source);
                recalc();
            }
        }
        if(!a.ignored.empty() && ui.button(L("Restore links"),baseLine.takeRight(110),ButtonStyle::Flat)) {
            a.ignored.clear();
            recalc();
        }
        if(ui.button(L("Make manual link"),buttons.takeRight(width),ButtonStyle::Normal,
           a.selectedRows.size()==1 && a.applied && !r.unresolved && !(r.sources&LinkExistingPath) && !v.source.empty() && !v.transition))
            mutate([&](Pattern &p){convertAdaptive(p,rows[a.row],ctx.referenceHz);});
    }else if(!busy && !rows.empty()) {
        ui.label(inner,L("Select notes to preview adaptive tuning."),t.textDim,t.smallFont);
    }else if(!busy) {
        ui.textWrapped(inner,L("Choose a reference or change the interval space in settings. No pitches have been changed."),t.textDim,t.fontSize);
    }
    std::string info;
    if(a.shared)info=L("Shared pattern. Only pattern markers are used. Changes affect every occurrence.");
    if(isPluginKind(channel.kind) || isPercussion(channel)) {
        if(!info.empty())info+="  ·  ";
        // Inspect only a ready, matching receiver. Never initialize a plugin
        // or send a test note as a side effect of opening the preview.
        const auto *plugin=isPluginKind(channel.kind) && pitchTestReady(channelIndex_)?
            engine_.instrument(channelIndex_):nullptr;
        if(isPercussion(channel))
            info+=L("Drum keys select sounds. Their pitches may not follow the tuning.");
        else if(plugin && plugin->usesGlobalPitchBendOnly())
            info+=L("Ordinary MIDI notes available in 12-tone equal temperament. Pitch bend is disabled for this plugin build.");
        else if(plugin && plugin->usesSharedMidiPitchBend())
            info+=L("A held note keeps its last playable pitch when its bend conflicts with another voice or exceeds the range.");
        else if(plugin && !plugin->supportsLivePitch())
            info+=L("This plugin cannot retune held notes. Use Hold.");
        else
            info+=L("Some plugins cannot tune overlapping notes independently. Check the plugin pitch test.");
    }
    const bool warning=!info.empty();
    if(!a.applied && !a.result.baseEdits.empty()) {
        if(!info.empty())info+="  ·  ";
        info+=L("Base pitch edits are pending. Click Apply to save or Cancel to discard.");
    }
    if(info.empty())info=L("Ctrl: toggle rows. Shift: select a range. Batch edits skip ineligible notes.");
    message(status,a.error.empty()?info:L(a.error.c_str()),!a.error.empty()?t.red:warning?t.yellow:t.textDim);
    bool any=false,enabled=false;
    std::shared_ptr<const std::string> saved;
    for(const auto &n:pattern.notes)if(n.adaptive && a.selection.contains(n.id) && n.channelId==channel.id) {
        any=true;
        enabled|=n.adaptive->enabled;
        if(!saved)saved=n.adaptive->recipe;
    }
    if(ui.button(L("Recalculate"),controls.takeLeft(103),ButtonStyle::Normal,!busy))recalc();
    if(any) {
        if(ui.button(L(enabled?"Disable":"Enable"),controls.cutLeft(109).takeLeft(79),ButtonStyle::Normal,!busy))
            mutate([&](Pattern &p){changeAdaptive(p,ctx.selected,enabled?AdaptiveAction::Disable:AdaptiveAction::Enable,ctx.referenceHz);});
        if(ui.button(L("Clear"),controls.cutLeft(194).takeLeft(65),ButtonStyle::Normal,!busy))
            mutate([&](Pattern &p){changeAdaptive(p,ctx.selected,AdaptiveAction::Clear,ctx.referenceHz);});
        if(saved && ui.button(L(a.restore?"Current settings":"Saved settings"),controls.cutLeft(264).takeLeft(105),
                             ButtonStyle::Flat,!busy)) {
            a.restore=a.restore?nullptr:saved;
            a.manual.clear();
            if(a.restore || linkSnap_.settings.adaptive.anchor==AdaptiveAnchor::Manual)
                for(const auto &n:pattern.notes)if(n.adaptive && n.adaptive->manualReference &&
                    a.selection.contains(n.id) && n.channelId==channel.id)a.manual=n.id;
            recalc();
        }
    }
    if(ui.button(L("Apply"),controls.takeRight(87),ButtonStyle::Accent,!busy && !a.applied && a.result.applicable()))
        mutate([&](Pattern &p){applyAdaptive(p,a.result,ctx.referenceHz);},true);
    const auto cancelBox=controls.cutRight(92).takeRight(75);
    if(teaching && !guide_.layer && !busy) {
        guideMark("adaptive-preview",cancelBox);
        guide_.prompt=a.applied?"Click Close to return to the piano roll.":
            guide_.armed?"Click Cancel to leave the notes unchanged. Only Apply writes the preview to your project.":
            "Click Cancel, then select two notes in the current channel and try again.";
    }
    const auto cancel=ui.button(L(a.applied?"Close":"Cancel"),cancelBox) ||
        (ui.isWindowFront(key) && !ui.popupOpen() && ui.key(gui::Key::Escape));
    ui.endWindow();
    if(cancel || !open)dismiss();
    else if(baseAction) {
        try {
            if(a.dirty || (!a.applied && pattern!=input.pattern) || document_.referenceHz!=ctx.referenceHz)
                throw std::invalid_argument("The selection changed. Recalculate first.");
            // A write after Apply starts a fresh draft against the committed
            // document. No new analysis is needed to preserve the chosen ratio.
            if(a.applied) {
                auto savedInput=std::make_shared<AdaptivePreview::Input>(input);
                savedInput->pattern=pattern;
                for(auto &row:a.result.rows)
                    row.baseHz=pattern.notes.at(savedInput->positions.at(row.id)).pitch.hz(document_.referenceHz);
                a.result.baseEdits.clear();
                a.input=std::move(savedInput);
            }
            stageAdaptiveBases(pattern,a.result,editRows,*baseAction,document_.referenceHz);
            a.applied=false;
            a.error.clear();
            ui.requestRedraw();
        }catch(const std::exception &e){a.error=e.what();}
    }
    else if(pending)commit();
}
} // namespace cw
