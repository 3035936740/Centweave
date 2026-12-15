// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "ui/AppShell.h"
#include "ui/AppearanceColorField.h"
#include "ui/RollMarkerTimeline.h"
#include "core/BeatMath.h"
#include "core/TuningRatio.h"
#include "core/PitchLinks.h"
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

void AppShell::rememberLink(const PitchLinkInterval &interval) {
    if(interval.factors.size()>1 || (!interval.factors.empty() && interval.cents))return;
    auto value=interval;
    value.downAtUnison=false;
    std::erase_if(recentLinks_,[&](const auto &c){return c.interval==value;});
    const auto cents=value.factors.empty()?value.cents:1200.*std::log2(value.factors.front().value());
    recentLinks_.insert(recentLinks_.begin(),LinkCandidate{cents,std::move(value),LinkRecent});
    if(recentLinks_.size()>8)recentLinks_.pop_back();
}

void AppShell::linkGeneratorPanel(gui::Rect area) {
    auto &ui=g();
    const auto &t=ui.theme();
    auto &state=linkPreview_;
    auto &s=linkDraft_;
    using gui::Align;
    using gui::Icon;
    using gui::Rect;
    const auto left=area.takeLeft(std::min(446.f,std::round(area.w*.46f)));
    const auto preview=area.cutLeft(left.w+14);
    const auto panel=gui::mix(t.menu,t.panelInset,.20f);
    ui.panel(left,panel,t.border);
    ui.panel(preview,panel,t.border);
    const auto form=left.shrink(2,6);
    const auto origin=ui.beginScroll("link-form",form,state.formHeight,state.formScroll);
    float y=origin.y;
    const auto row=[&](float height=33.f){
        Rect r{origin.x+12,y,form.w-30,height};
        y+=height;
        return r.shrink(0,4);
    };
    const auto column=[](Rect r,int i,int count=2){
        const float gap=12.f;
        const float w=(r.w+gap)/count;
        return r.cutLeft(i*w).takeLeft(w-gap);
    };
    const auto section=[&](Icon icon,const char *name){
        if(y>origin.y)y+=10;
        const auto r=row(32);
        ui.icon(r.takeLeft(16).centered(16,16),icon,t.accent);
        const float textWidth=ui.font().measure(L(name),t.fontSize);
        ui.label(r.cutLeft(23),L(name),t.textBright);
        if(textWidth+36<r.w)ui.dl().hline(r.x+textWidth+36,r.right(),r.cy(),t.border);
    };
    const auto field=[&](Rect r,const char *key,std::string &value,const char *hint=""){
        ui.label(r.takeTop(18),L(key),t.textDim,t.smallFont);
        ui.textField(key,r.cutTop(20),value,hint);
    };
    const bool enabled=!s.off && !s.only;
    section(Icon::Magnet,"Combine interval sources");
    if(!enabled)ui.textWrapped(row(52),L("Turn off Free pitch and Custom only to combine rules."),t.yellow,t.smallFont);
    if(enabled) {
        const auto library=row();
        ui.checkbox(L("Common ratios"),column(library,0),s.ratios);
        ui.checkbox(L("Recent intervals"),column(library,1),s.recentEnabled);
        const auto limit=[&](Rect r,const char *name,bool &on,std::string &value,std::initializer_list<int> options) {
            const auto input=r.takeRight(std::min(88.f,r.w*.45f));
            ui.checkbox(L(name),r.cutRight(input.w+4),on);
            gui::Gui::Scope scope(ui,name);
            ui.textField("limit",input.cutRight(25),value,"",on);
            if(ui.beginCombo("values",input.takeRight(25),"",100,on,L("Choose..."))){
                for(const auto n:options) {
                    const auto token=std::to_string(n);
                    if(ui.selectable(token,ui.menuRow(24),value==token)){
                        value=token;
                        ui.closePopup();
                    }
                }
                ui.endPopup();
            }
        };
        const auto limits=row();
        limit(column(limits,0),"Prime limit",s.primeEnabled,s.prime,{3,5,7,11,13,17,19,23,29,31});
        limit(column(limits,1),"Odd limit",s.oddEnabled,s.odd,{3,5,7,9,11,13,15,17,19,21,23});
        const auto group=row();
        ui.checkbox(L("Prime subgroup"),column(group,0),s.subgroupEnabled);
        ui.textField("basis",column(group,1),s.subgroup,"2.3.7",s.subgroupEnabled);
        const auto axes=row();
        const auto powers=column(axes,0).takeLeft(ui.font().measure(L("Generator powers"),t.fontSize)+24);
        ui.checkbox(L("Generator powers"),powers,s.powersEnabled);
        if(s.powersEnabled){
            if(s.generators.empty())s.generators.emplace_back();
            const auto add=column(axes,1).takeRight(134);
            const auto help=axes.cutLeft(powers.w).takeLeft(23);
            if(add.x>help.right()){
                ui.icon(help.centered(15,15),Icon::Info,t.textDim);
                if(ui.hoverable(help))ui.tooltip(L("Multiply the powers. For (3/2)^±12 use height ≥ 32."));
            }
            if(ui.button(L("Add generator"),add,gui::ButtonStyle::Normal,s.generators.size()<12))
                s.generators.emplace_back();
            const auto columns=[](Rect r,int i) {
                const float w=(r.w-24)/5.f;
                return i==0?r.takeLeft(2*w-6):r.cutLeft((i+1)*w).takeLeft(w-6);
            };
            const auto header=row(24);
            const char *titles[]={"Frequency ratio","Min","Max","Step"};
            for(int i=0;i<4;++i)ui.label(columns(header,i),L(titles[i]),t.textDim,t.smallFont);
            for(std::size_t n=0;n<s.generators.size();++n) {
                gui::Gui::Scope scope(ui,n+1);
                auto &axis=s.generators[n];
                const auto r=row();
                ui.textField("ratio",columns(r,0),axis.ratio,"3/2");
                ui.textField("first",columns(r,1),axis.first);
                ui.textField("last",columns(r,2),axis.last);
                ui.textField("stride",columns(r,3),axis.step);
                if(ui.iconButton("remove",Icon::Trash,r.takeRight(24),false,L("Remove generator"))){
                    s.generators.erase(s.generators.begin()+n);
                    if(s.generators.empty())s.powersEnabled=false;
                    break;
                }
            }
        }
        if(s.primeEnabled || s.subgroupEnabled || s.oddEnabled || s.powersEnabled){
            section(Icon::Tuning,"Generated ratios only");
            const auto bounds=row(54);
            const auto monzo=column(bounds,0);
            ui.label(monzo.takeTop(18),L("Monzo min / max"),t.textDim,t.smallFont);
            const auto pair=monzo.cutTop(20);
            ui.textField("min-monzo",column(pair,0),s.minExponent);
            ui.textField("max-monzo",column(pair,1),s.maxExponent);
            field(column(bounds,1),"Max Tenney height",s.height);
            const auto maximum=row(54);
            field(column(maximum,0,3),"Max numerator",s.numerator,L("Unlimited"));
            field(column(maximum,1,3),"Max denominator",s.denominator,L("Unlimited"));
            field(column(maximum,2,3),"Max interval (±¢)",s.range,L("Unlimited"));
            const auto periodRow=row(56);
            ui.label(periodRow.takeTop(18),L("Period reduction"),t.textDim,t.smallFont);
            const std::array<std::string_view,3> choices{L("No reduction"),L("Octave (2/1)"),L("Active period")};
            const int mode=ui.segmented("projection",periodRow.cutTop(20),choices,s.reduction=="octave"?1:s.reduction=="period"?2:0);
            s.reduction=mode==1?"octave":mode==2?"period":"none";
            if(mode)ui.checkbox(L("Also keep original intervals"),row(),s.keepOriginal);
        }
        section(Icon::PianoRoll,"Snap options");
        const auto grids=row();
        ui.checkbox(L("Cent snap"),column(grids,0),s.cents);
        ui.checkbox(L("Snap to scale markers"),column(grids,1),s.markers);
        if(s.cents){
            const auto step=row();
            ui.label(column(step,0),L("Relative step (cents)"),t.textDim,t.smallFont);
            ui.textField("cent-step",column(step,1),s.step);
        }
    }
    if(!s.off){
        const auto sensitivity=row(54);
        field(column(sensitivity,0),"Snap radius (¢, 0 = unlimited)",s.distance);
        field(column(sensitivity,1),"Switch hysteresis (¢)",s.hysteresis);
    }
    state.formHeight=y-origin.y;
    ui.endScroll();

    constexpr float rowHeight=28.f;
    // Preview the selected source at its onset. A real drag resolves the grid
    // again at the destination beat, even if the marker source is turned off.
    const auto &pattern=document_.patterns[patternIndex_];
    const auto &channel=document_.channels[channelIndex_].id;
    const auto note=std::ranges::find(pattern.notes,selected_,&Note::id);
    const bool selected=note!=pattern.notes.end() && note->channelId==channel;
    const double beat=selected?note->start.value():firstBeat_;
    const bool usePeriod=enabled && s.reduction=="period" &&
                         (s.primeEnabled || s.oddEnabled || s.subgroupEnabled || s.powersEnabled);
    const auto markers=(usePeriod || (enabled && s.markers))?
        rollPitchSnapMarkers(document_,pattern,channel,clipSelection_,playbackBeat()):std::vector<Marker>{};
    const auto *mark=rollPitchSnapMarkerAt(markers,beat);
    const auto *grid=mark && mark->scaleGrid?&*mark->scaleGrid:patternTuningGrid(document_,pattern);
    const auto &scale=grid?grid->scale:document_.tuning;
    const auto period=usePeriod && scale.periodic()?scalePeriod(scale).token:std::string{};
    const double hz=selected?note->pitch.hz(document_.referenceHz):document_.referenceHz;
    const bool newMarker=mark?mark->scaleGrid!=state.marker:state.marker.has_value();
    if(!state.inputs || *state.inputs!=s || newMarker || state.period!=period || state.hz!=hz){
        state.inputs=s;
        state.period=period;
        state.hz=hz;
        state.marker=mark?mark->scaleGrid:std::nullopt;
        state.error.clear();
        state.rows.clear();
        linkSettingsError_.clear();
        try {
            auto cache=buildLinkSnap(s);
            selectLinkPeriod(cache,scale);
            std::optional<LinkMarkerGrid> axis;
            if(s.markers && state.marker)axis.emplace(document_,*state.marker);
            state.rows=linkPreview(cache,hz,axis?&*axis:nullptr,recentLinks_);
            if(!s.off && state.rows.empty() && !cache.missingPeriod && !s.markers)
                state.error=s.recentEnabled && recentLinks_.empty()?"No recent intervals.":"No candidates match these limits.";
            const auto first=std::ranges::lower_bound(state.rows,0.,{},&LinkCandidate::cents);
            state.selected=std::clamp(int(first-state.rows.begin()),0,std::max(0,int(state.rows.size())-1));
            state.scroll=std::max(0.f,rowHeight*(state.selected-3));
        } catch(const std::exception &e){state.error=e.what();}
    }
    const auto sourceNames=[&](unsigned mask,bool compact=false) {
        std::string result;
        int count=0;
        const auto add=[&](unsigned flag,const char *name){
            if(!(mask&flag))return;
            if(++count>1 && compact)return;
            if(!result.empty())result+=" · ";
            result+=L(name);
        };
        add(LinkPrime,"Prime limit");
        add(LinkOdd,"Odd limit");
        add(LinkSubgroup,"Prime subgroup");
        add(LinkPowers,"Generator powers");
        add(LinkCustom,"Custom");
        add(LinkPreset,"Common ratios");
        add(LinkRecent,"Recent intervals");
        add(LinkCentGrid,"Cent snap");
        add(LinkScaleMarker,"Scale marker");
        if(compact && count>1)result+=" +"+std::to_string(count-1);
        return result;
    };
    const auto number=[](double x,int precision=4){
        char buf[64];
        std::snprintf(buf,sizeof(buf),"%.*f",precision,x);
        return std::string(buf);
    };
    const auto title=preview.takeTop(43).shrink(14,0);
    ui.icon(title.takeLeft(16).centered(16,16),Icon::Keyboard,t.accent);
    ui.label(title.cutLeft(23).takeLeft(title.w*.52f),
             std::string(L("Candidate preview"))+"  ·  "+std::to_string(state.rows.size()),t.textBright);
    ui.label(title.takeRight(title.w*.42f),std::string(L("Reference pitch"))+"  "+number(hz,2)+" Hz",
             t.textDim,t.smallFont,Align::Right);
    auto body=preview.shrink(1).cutTop(42);
    if(!state.error.empty() || !enabled || s.markers || s.cents || usePeriod) {
        std::string info;
        if(!state.error.empty())info=L(state.error.c_str());
        else if(s.off)info=L("Off (free pitch)");
        else if(s.only)info=L("Custom only");
        else {
            if(usePeriod)info=period.empty()?L("No period on this non-repeating grid."):
                std::string(L("Active period"))+"  "+period;
            if(!info.empty() && (s.cents || s.markers))info+="   ·   ";
            if(s.markers && !state.marker)info+=L("No active scale marker at the target beat.");
            else if(s.cents || s.markers)info+=L("Live grids show ±24 steps.");
        }
        const bool warning=enabled && ((s.markers && !state.marker) || (usePeriod && period.empty()));
        const auto ink=!state.error.empty()?t.red:warning?t.yellow:t.textDim;
        const float height=ui.wrappedHeight(body.w-45,info,t.smallFont)+14;
        const auto banner=body.takeTop(height);
        ui.dl().fill(banner,gui::withAlpha(ink,.08f));
        ui.icon(banner.cutLeft(12).takeLeft(15).centered(14,14),warning?Icon::Warning:Icon::Info,ink);
        ui.textWrapped(banner.cutLeft(34).cutRight(10).shrink(0,7),info,ink,t.smallFont);
        body=body.cutTop(height);
    }
    const auto cells=[&](Rect r,std::string_view ratio,std::string_view cents,std::string_view sources,
                         std::string_view folded,bool heading=false){
        const auto ink=heading?t.textDim:t.text;
        const float gap=std::min(22.f,r.w*.05f);
        ui.label(r.takeLeft(r.w*.27f),ratio,heading?ink:t.textBright,heading?t.smallFont:t.fontSize);
        ui.label(r.cutLeft(r.w*.28f).takeLeft(r.w*.20f),cents,ink,t.smallFont,Align::Right);
        ui.label(r.cutLeft(r.w*.48f+gap).cutRight(r.w*.125f),sources,ink,t.smallFont);
        ui.label(r.takeRight(r.w*.12f),folded,heading || folded=="—"?t.textDim:t.accent,t.smallFont,Align::Right);
    };
    const auto header=body.takeTop(30);
    ui.dl().fill(header,gui::mix(t.panelInset,t.menu,.35f));
    ui.dl().hline(header.x,header.right(),header.bottom()-1,t.border);
    cells(header.shrink(13,0).cutRight(10),L("Frequency ratio"),L("Cents"),L("Sources"),L("Folded"),true);
    const float detailHeight=state.rows.empty()?0.f:std::min(148.f,body.h*.52f);
    const auto list=body.cutTop(header.h).cutBottom(detailHeight);
    ui.dl().fill(list,gui::mix(t.menu,t.panelInset,.65f));
    const auto start=ui.beginScroll("link-preview",list,rowHeight*state.rows.size(),state.scroll);
    const int first=std::max(0,int(state.scroll/rowHeight));
    for(int i=first;i<std::min(int(state.rows.size()),first+int(list.h/rowHeight)+2);++i) {
        gui::Gui::Scope scope(ui,i+1);
        const auto &c=state.rows[i];
        const Rect r{start.x,start.y+i*rowHeight,list.w-(rowHeight*state.rows.size()>list.h?10.f:0.f),rowHeight};
        if(i%2)ui.dl().fill(r,gui::withAlpha(t.text,.034f));
        if(ui.selectable("##candidate",r,i==state.selected))state.selected=i;
        cells(Rect{r.x,r.y,list.w-10,r.h}.shrink(13,0),c.interval.factors.empty()?"—":linkInput(c.interval),
              number(c.cents),sourceNames(c.sources,true),c.foldedSources?L("Yes"):"—");
    }
    ui.endScroll();
    if(!state.rows.empty()){
        const auto &c=state.rows[state.selected];
        const auto &v=c.interval;
        const bool exact=v.factors.size()==1 && v.cents==0;
        const auto detail=body.takeBottom(detailHeight);
        ui.pushClip(detail);
        ui.dl().hline(detail.x,detail.right(),detail.y,t.border);
        const auto metrics=detail.shrink(14,8);
        const auto stat=[&](int pos,const char *name,const std::string &value) {
            const auto r=column(metrics.takeTop(46),pos,3);
            ui.label(r.takeTop(18),L(name),t.textDim,t.smallFont);
            ui.label(r.cutTop(18),value,pos==0?t.accent:t.textBright,15);
            if(ui.hoverable(r))ui.tooltip(value);
        };
        stat(0,"Frequency ratio",v.factors.empty()?"—":linkInput(v));
        stat(1,"Cents",number(c.cents)+" ¢");
        stat(2,"Tenney height",exact?number(tenneyHeight(v.factors.front())):"—");
        const auto monzo=exact?linkMonzoText(v.factors.front()):"—";
        const auto details=[&](float top,const char *key,const std::string &value){
            const auto r=metrics.cutTop(top).takeTop(23);
            const float labelWidth=std::min(76.f,r.w*.26f);
            ui.label(r.takeLeft(labelWidth),L(key),t.textDim,t.smallFont);
            ui.label(r.cutLeft(labelWidth),value,t.text,t.smallFont);
            if(ui.hoverable(r))ui.tooltip(value);
        };
        ui.dl().hline(metrics.x,metrics.right(),metrics.y+51,t.border);
        details(58,"Monzo",monzo);
        details(81,"Sources",sourceNames(c.sources));
        details(104,"Folded",c.foldedSources?sourceNames(c.foldedSources):"—");
        ui.popClip();
    }
}

void AppShell::linkSnapSettings(gui::Rect anchor) {
    auto &ui=g();
    constexpr auto popup="link-snap-options";
    if(ui.iconButton("link-settings",gui::Icon::Gear,anchor,ui.isPopupOpen(popup),L("Pitch linking settings"))) {
        linkDraft_=linkSnap_.settings;
        linkAdvanced_=false;
        linkPreview_={};
        ui.togglePopup(popup);
        rollPitchLinkGesture_={};
    }
    const bool expanded=linkAdvanced_;
    const float width=expanded?std::min(996.f,ui.screen().w-16):390.f;
    const float height=expanded?std::min(712.f,ui.screen().h-16):0.f;
    if(expanded){
        const auto center=ui.screen().centered(width,height);
        anchor={center.x,center.y-1,0,0};
    }
    if(!ui.beginPopup(popup,anchor,width,height))return;
    auto &s=linkDraft_;
    const auto &theme=ui.theme();
    const auto row=[&]{return ui.menuRow(25).shrink(3,1);};
    const auto field=[&](const char *key,std::string &value,const char *hint=""){
        const auto area=row();
        ui.label(area.takeLeft(196),L(key),theme.text);
        ui.textField(key,area.cutLeft(198),value,hint);
    };
    const auto content=ui.popupContent().shrink(10,0);
    const auto heading=content.takeTop(44);
    const auto footer=content.takeBottom(48);
    if(!expanded){
        ui.menuLabel(L("Pitch linking settings"));
        ui.checkbox(L("Open editor when linking"),row(),s.prompt);
        ui.checkbox(L("Off (free pitch)"),row(),s.off);
        const bool sources=!s.off && !s.only;
        const auto options=row();
        const auto sourceOption=[&](const char *name,gui::Rect r,bool &enabled){
            bool selected=sources && enabled;
            if(ui.checkbox(L(name),r,selected,sources))enabled=selected;
        };
        sourceOption("Common ratios",options.takeLeft(180),s.ratios);
        sourceOption("Cent snap",options.cutLeft(186),s.cents);
        if(sources && s.cents)field("Relative step (cents)",s.step);
        sourceOption("Snap to scale markers",row(),s.markers);
        ui.menuSeparator();
        ui.label(row(),L("Custom intervals (comma separated)"),theme.text);
        ui.textField("custom-intervals",row(),s.custom,"5/4, 4/5, 100cent, 19/11, 23.46c",!s.off);
        const std::array<std::string_view,2> modes{L("Append intervals"),L("Custom only")};
        if(!s.off)s.only=ui.segmented("custom-mode",row(),modes,s.only?1:0)==1;
        const auto lists=row();
        if(!s.off) {
            const auto recent=lists.cutRight(157);
            if(ui.beginCombo("recent-links",recent,L("Add recent interval"),recent.w,!recentLinks_.empty())) {
                for(const auto &item:recentLinks_)if(auto token=linkInput(item.interval);ui.button(token,row())) {
                    if(!s.custom.empty())s.custom+=", ";
                    s.custom+=token;
                    ui.closePopup();
                }
                ui.endPopup();
            }
        }
        if(ui.button(L("Clear custom list"),lists.takeRight(151))){s.custom.clear();s.only=false;}
        ui.checkbox(L("Advanced"),row(),linkAdvanced_);
        ui.label(row(),L("Alt temporarily bypasses interval snapping."),theme.textDim,theme.smallFont);
    }else{
        const auto back=heading.takeLeft(80).shrink(0,7);
        if(ui.button("##back",back,gui::ButtonStyle::Flat))linkAdvanced_=false;
        ui.icon(back.takeLeft(21).centered(13,13),gui::Icon::ChevronLeft,theme.textDim);
        ui.label(back.cutLeft(23),L("Back"),theme.text);
        ui.separator(heading.cutLeft(81).takeLeft(1).shrink(0,12),true);
        ui.label(heading.cutLeft(98).takeLeft(heading.w*.35f),L("Interval space"),theme.textBright,16);
        linkGeneratorPanel(content.cutTop(heading.h+2).cutBottom(footer.h+2));
    }
    const auto files=expanded?heading.takeRight(std::min(320.f,heading.w*.46f)).shrink(0,8):row();
    const auto presetButton=[&](const char *name,gui::Icon icon,gui::Rect box){
        if(!expanded)return ui.button(L(name),box);
        const bool pressed=ui.button(std::string("##")+name,box,gui::ButtonStyle::Flat);
        ui.icon(box.cutLeft(6).takeLeft(17).centered(15,15),icon,theme.textDim);
        ui.label(box.cutLeft(30),L(name),theme.text);
        return pressed;
    };
    const auto applySettings=[this](LinkSnapCache next){
        saveLinkSnap(user_/"pitch-link-snap.json",next.settings);
        linkSnap_=std::move(next);
        linkSettingsError_.clear();
        rollPitchLinkGesture_={};
    };
    if(presetButton("Import snap preset...",gui::Icon::FolderOpen,files.takeLeft(files.w*.49f))){
        ui.closePopup();
        requestFile(FileDialogKind::LinkSnapOpen,[this,applySettings](const auto &path){
            applySettings(loadLinkSnap(path));
            status_=L("Snap preset applied.");
        });
    }
    if(presetButton("Export snap preset...",gui::Icon::Export,files.takeRight(files.w*.49f))){
        try{
            auto preset=buildLinkSnap(s).settings;
            ui.closePopup();
            requestFile(FileDialogKind::LinkSnapSave,[preset](const auto &path){saveLinkSnap(path,preset);});
        }catch(const std::exception &e){linkSettingsError_=e.what();}
    }
    if(!linkSettingsError_.empty()){
        const auto msg=L(linkSettingsError_.c_str());
        const auto error=expanded?footer.cutLeft(110).cutRight(250).shrink(4,6):
            ui.menuRow(ui.wrappedHeight(ui.popupContent().w,msg,theme.smallFont)+6);
        ui.textWrapped(error,msg,theme.red,theme.smallFont);
    }else if(expanded){
        ui.label(footer.cutLeft(110).cutRight(250),L("Alt temporarily bypasses interval snapping."),theme.textDim,theme.smallFont);
    }
    const auto actions=expanded?footer.shrink(0,9):row();
    const auto cancel=expanded?actions.cutRight(125).takeRight(105):actions.cutLeft(127).takeLeft(100);
    if(ui.button(L("Reset"),actions.takeLeft(100),expanded?gui::ButtonStyle::Flat:gui::ButtonStyle::Normal)){
        s={};linkSettingsError_.clear();
    }
    if(ui.button(L("Cancel"),cancel)){linkSettingsError_.clear();ui.closePopup();}
    if(ui.button(L("Apply"),actions.takeRight(115),gui::ButtonStyle::Accent)){
        try{
            applySettings(buildLinkSnap(s));
            ui.closePopup();
        }catch(const std::exception &e){linkSettingsError_=e.what();}
    }
    ui.endPopup();
}

bool AppShell::editRollPitchLinks(RollPitchRange range,Pattern &pattern,std::string_view channel,gui::Rect grid,
                                 std::span<const std::size_t> visible,
                                 const std::function<gui::Vec2(const Note &,bool)> &point,
                                 const std::function<std::pair<Note,float>(gui::Vec2)> &draftAt,
                                 std::span<const Marker> snapMarkers,const Note *hit,bool left,bool right,
                                 bool editable,bool followPointer,bool &handleHovered,
                                 std::optional<gui::Rect> linkBox,bool clickLink) {
    if(!rollPitchLinkMode_ && !hasPitchLinks(pattern))return false;
    auto &gui=g();
    auto &draw=gui.dl();
    const auto &theme=gui.theme();
    const auto mouse=gui.mouse();
    const auto probe=left?gui.leftPressPosition():mouse;
    const bool pick=rollPitchLinkMode_ && (editable || clickLink) && !gui.popupOpen() && !gui.modalOpen() &&
                    grid.contains(probe) && gui.layerHovered();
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
            if(rollPitchLinkMode_ && linkBox && (rollLinkCrosses(*linkBox,a,bend) ||
               rollLinkCrosses(*linkBox,bend,b) || caption.overlaps(*linkBox)))
                rollLinks_.selected[note.id].insert(source->id);
            const bool marked=rollPitchLinkMode_ && rollLinks_.contains(source->id,note.id);
            const bool selected=marked || selected_==note.id || selected_==source->id;
            const auto rgb=editing?appearanceColor(savedEditor.arrowColor):link.arrowColor;
            const auto color=editing && !savedEditor.error.empty()?theme.red:
                rgb?gui::Rgba{0xff000000u|*rgb}:hover || editing?theme.accent:normalInk;
            const auto ink=gui::withAlpha(color,hover || editing || selected?1.f:rollPitchLinkMode_?.84f:.58f);
            if(marked) {
                draw.line(a,bend,theme.textBright,4.f);
                draw.line(bend,b,theme.textBright,4.f);
            }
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
                if(marked)draw.stroke(caption,theme.textBright);
                draw.text(gui.font(),caption.x+5,caption.y+2,label,theme.textBright,theme.smallFont);
            }
        }
    }
    if(edgeHit) {
        gui.hint(L("Ctrl+drag to select links. Ctrl+click to toggle a link. Delete unlinks without deleting notes."));
        if(clickLink)rollLinks_.click(edgeHit->source,edgeTarget->id);
    }
    const auto *pending=findNote(gesture.source);
    // A locked draft follows time only. Passing over an unrelated grip must
    // not redirect the drop or edit an existing note at the pointer's Y.
    const bool horizontalOnly=pending && (gui.shift() || (left && (gui.leftPressMods() & gui::ModShift)));
    const auto *destination=pick && !horizontalOnly?(portNote?portNote:hit):nullptr;
    std::optional<std::pair<Note,float>> cursorCell;
    bool snappedToCandidate=false;
    std::string snapWarning;
    std::optional<PitchLinkInterval> suggestion;
    const auto snapAt=[&](double sourceHz,double desiredHz,double targetBeat){
        const double reference=document_.referenceHz;
        const auto &options=linkSnap_.settings;
        const bool byPeriod=options.reduction=="period" && !linkSnap_.unprojected.empty();
        const auto *active=(options.markers || byPeriod) && !options.only && !options.off && !gui.alt() ?
            rollPitchSnapMarkerAt(snapMarkers,targetBeat):nullptr;
        if(byPeriod && !gui.alt()){
            const auto *grid=active && active->scaleGrid?&*active->scaleGrid:patternTuningGrid(document_,pattern);
            selectLinkPeriod(linkSnap_,grid?grid->scale:document_.tuning);
            if(linkSnap_.missingPeriod)snapWarning=L("No period on this non-repeating grid.");
        }
        if(active && active->scaleGrid){
            if(!gesture.marker || gesture.marker->grid!=*active->scaleGrid || gesture.marker->reference!=reference){
                gesture.marker.emplace(document_,*active->scaleGrid);
                gesture.previous.reset();
            }
        }else if(gesture.marker){
            gesture.marker.reset();
            gesture.previous.reset();
        }
        auto result=snapLink(linkSnap_,sourceHz,desiredHz,gesture.marker?&*gesture.marker:nullptr,
                        gui.alt(),gesture.previousSnapped && gesture.previous?&*gesture.previous:nullptr,recentLinks_);
        if(!options.off && !options.only && !gui.alt() && linkSnap_.choices.empty() && !options.cents &&
           !options.markers && snapWarning.empty() && (!options.recentEnabled || recentLinks_.empty()))
            snapWarning=options.recentEnabled?L("No recent intervals."):L("No candidates match these limits.");
        if(result.missingMarker)snapWarning=L("No active scale marker at the target beat.");
        return result;
    };
    // Keep previewing across the ruler, keys and control lane. The drop
    // still requires a real hit inside the grid.
    const bool heldAtSource=gesture.press && gui.down(0) && destination==pending;
    if(pending && (pick || followPointer) && (destination!=pending || heldAtSource)) {
        const gui::Vec2 at{std::clamp(probe.x,grid.x,grid.right()),std::clamp(probe.y,grid.y,grid.bottom())};
        cursorCell=draftAt(at);
        auto &cursorNote=cursorCell->first;
        const double reference=document_.referenceHz;
        const double sourceHz=pending->pitch.hz(reference);
        if(horizontalOnly) {
            if(gesture.previous)suggestion=gesture.previous;
            else suggestion=PitchLinkInterval{{{1,1}}};
            snappedToCandidate=gesture.previousSnapped;
            snapWarning=gesture.previousWarning;
        } else {
            const double desiredHz=destination?destination->pitch.hz(reference):cursorNote.pitch.hz(reference);
            auto snapped=snapAt(sourceHz,desiredHz,destination?destination->start.value():cursorNote.start.value());
            snappedToCandidate=snapped.snapped;
            suggestion=std::move(snapped.interval);
            if(!heldAtSource) {
                gesture.previous=suggestion;
                gesture.previousSnapped=snappedToCandidate;
                gesture.previousWarning=snapWarning;
            }
        }
        const double suggestedHz=pitchLinkedFrequency(sourceHz,*suggestion);
        const bool outside=!range.contains(suggestedHz);
        // Pin only the preview. The exact interval remains the input to the editor and commit.
        cursorNote.pitch.value=std::clamp(suggestedHz,range.low,range.high);
        const auto end=destination?grip(*destination,heldAtSource?gesture.tail:portTail):grip(cursorNote);
        draw.line(grip(*pending,gesture.tail),end,gui::withAlpha(outside?theme.red:theme.accent,.83f),1.5f);
        const auto cell=point(cursorNote,false);
        const float y=destination?end.y:cell.y;
        const float half=std::clamp(grid.h/std::max(1.f,highMidi_-lowMidi_)*.47f,4.f,10.f);
        const gui::Rect tile{cell.x,y-half,std::max(5.f,cursorCell->second),half*2.f};
        const auto gray=theme.dark?gui::rgba(196,196,196):gui::rgba(91,91,91);
        if(horizontalOnly)drawDraftOutline(draw,tile,grid,theme.accent);
        else if(grid.overlaps(tile)) {
            draw.fill(tile,gui::withAlpha(gray,.24f));
            draw.stroke(tile,gui::withAlpha(gray,.72f));
        }
        // A snapped beat or pitch may already be beyond the last visible
        // cell. Pin the readout, leaving the actual target coordinates intact.
        const auto label=pitchLinkLabel(*suggestion,rollPitchLinkLabelArrows_);
        const float width=std::min(gui.font().measure(label,theme.smallFont)+10.f,grid.w);
        const float captionY=tile.y-18.f>=grid.y?tile.y-18.f:tile.bottom()+2.f;
        const gui::Rect caption{std::clamp(tile.x,grid.x,std::max(grid.x,grid.right()-width)),
                                std::clamp(captionY,grid.y,std::max(grid.y,grid.bottom()-16.f)),width,16.f};
        draw.roundFill(caption,2.f,gui::withAlpha(theme.panelDark,.94f));
        draw.text(gui.font(),caption.x+5.f,caption.y+2.f,label,theme.textBright,theme.smallFont,caption.w-10.f);
        if(outside)gui.tooltip(L("Pitch outside the piano roll. Choose a smaller interval."));
        else if(!snapWarning.empty())gui.tooltip(snapWarning);
        else gui.hint(L("Hold Shift to lock pitch. Choose a note or click empty space to add a linked note."));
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
        if(interval){
            editor.original=*interval;
            editor.kind=interval->factors.empty()?1:0;
            editor.direction=interval->downAtUnison || (interval->factors.size()==1 && !interval->cents ?
                interval->factors.front().numerator<interval->factors.front().denominator : pitchLinkCents(*interval)<0);
            editor.value=linkInput(*interval);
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
    // Both a direct drop and an editor confirmation are one undoable change.
    // Copy IDs before growing the note vector. A color-only edit skips the graph solver.
    const auto commitLink=[&](std::string sourceId,std::string targetId,const Note *draft,
                              PitchLinkEndpoints endpoints,const PitchLinkInterval *interval,
                              std::optional<std::uint32_t> color) {
        if(interval) {
            const auto *source=findNote(sourceId);
            if(!source)throw std::invalid_argument("Missing pitch link source.");
            range.check(pitchLinkedFrequency(source->pitch.hz(document_.referenceHz),*interval));
        }
        auto before=document_;
        if(draft) {
            if(notes.size()>=100000)throw std::invalid_argument(L("Note repeat exceeds note limit"));
            auto note=*draft;
            note.id=targetId=newId();
            pattern.notes.push_back(std::move(note));
        }
        try {
            if(interval) {
                setPitchLink(pattern,sourceId,targetId,*interval,document_.referenceHz,endpoints);
                // Changing an existing edge can move its whole branch, including notes off screen.
                const auto &original=before.patterns[patternIndex_].notes;
                for(std::size_t i=0;i<original.size();++i)
                    if(original[i].pitch!=notes[i].pitch)
                        range.check(notes[i].pitch.hz(document_.referenceHz));
            }
        } catch(...) {
            auto &original=before.patterns[patternIndex_].notes;
            std::move(original.begin(),original.end(),pattern.notes.begin());
            if(draft)pattern.notes.pop_back();
            throw;
        }
        auto &links=std::ranges::find(pattern.notes,targetId,&Note::id)->pitchLinks;
        std::ranges::find(links,sourceId,&PitchLink::source)->arrowColor=color;
        if(draft)syncRollArrangement(before);
        if(interval) {
            rememberLink(*interval);
            rollRevealPitch_=targetId;
        }
        selected_=targetId;
        noteSelection_={targetId};
        gesture={};
        changed(std::move(before),true);
    };
    const bool releasedGrip=gesture.press && gui.released(0);
    const bool dropped=releasedGrip && gesture.dragging;
    if(releasedGrip || !gui.down(0)) {
        gesture.press.reset();
        gesture.dragging=false;
    }
    bool consumed=false;
    // Both ends can be shared. Store IDs across frames, never note pointers.
    const bool doublePort=pick && left && portNote && !horizontalOnly && gui.doubleClicked() && (!pending || pending==portNote);
    if(doublePort){
        gesture={};
        linkChoices_.clear();
        for(const auto &target:notes)for(const auto &link:target.pitchLinks){
            if((target.id==portNote->id && link.endpoints.targetTail==portTail) ||
               (link.source==portNote->id && link.endpoints.sourceTail==portTail))
                linkChoices_.emplace_back(link.source,target.id);
        }
        if(linkChoices_.size()>1)gui.openPopup("link-choices");
        else if(linkChoices_.empty()) {
            // An unused handle has no drop point. Start a chord at the head
            // or a following note at the tail, and preview the editor's fifth.
            auto draft=draftAt(probe).first;
            draft.start=portNote->start;
            draft.duration=portNote->duration;
            if(portTail) {
                try {
                    draft.start=combineBeat(portNote->start,portNote->duration,1);
                } catch(const std::invalid_argument &) {
                    draft.start=Beat::fromDouble(portNote->start.value()+portNote->duration.value());
                }
                if(draft.start.value()>999999.9375)draft.start=Beat::fromDouble(999999.9375);
                if(draft.start.value()+draft.duration.value()>1000000.)
                    draft.duration=Beat::fromDouble(1000000.-draft.start.value());
            }
            const double hz=portNote->pitch.hz(document_.referenceHz);
            const auto snapped=snapAt(hz,hz*1.5,draft.start.value());
            draft.pitch.value=std::clamp(pitchLinkedFrequency(hz,snapped.interval),range.low,range.high);
            startEditor(draft,*portNote,{portTail,false},true,&snapped.interval);
            if(!snapWarning.empty())rollPitchLinkEditor_.error=snapWarning;
        }
        consumed=true;
    }
    std::optional<std::pair<std::string,std::string>> chosen;
    if(doublePort && linkChoices_.size()==1)chosen=linkChoices_.front();
    if(gui.beginPopup("link-choices",grid,310,0,gui::Side::Cursor)){
        gui.menuLabel(L("Choose a pitch link"));
        for(const auto &[from,to]:linkChoices_){
            const auto *a=findNote(from),*b=findNote(to);
            if(!a || !b)continue;
            if(auto *edge=existingEdge(*b,from)){
                auto label="#"+std::to_string(a-notes.data()+1)+" → #"+std::to_string(b-notes.data()+1)+
                    "   "+pitchLinkLabel(edge->interval,rollPitchLinkLabelArrows_);
                if(gui.menuItem(label))chosen.emplace(from,to);
            }
        }
        gui.endPopup();
        consumed=true;
    }
    if(chosen){
        const auto *a=findNote(chosen->first),*b=findNote(chosen->second);
        if(a && b)if(auto *edge=existingEdge(*b,a->id))startEditor(*b,*a,edge->endpoints,false);
        consumed=true;
    }
    if(!consumed && pending && ((pick && (left || right)) || dropped)) {
        if(pick && !right && suggestion && (destination || notes.size()<100000)){
            const auto &target=destination?*destination:cursorCell->first;
            const PitchLinkEndpoints endpoints{gesture.tail,destination && portTail};
            const auto *existing=destination?existingEdge(target,pending->id):nullptr;
            if(!snapWarning.empty())status_=snapWarning;
            if(linkSnap_.settings.prompt || existing || (!snapWarning.empty() && !snappedToCandidate)){
                startEditor(target,*pending,existing?existing->endpoints:endpoints,!destination,&*suggestion);
                if(!snapWarning.empty())rollPitchLinkEditor_.error=snapWarning;
            }else{
                const auto from=pending->id;
                try {
                    commitLink(from,target.id,destination?nullptr:&target,endpoints,&*suggestion,{});
                } catch(const std::invalid_argument &error) {
                    const auto &source=*std::ranges::find(pattern.notes,from,&Note::id);
                    startEditor(target,source,endpoints,!destination,&*suggestion);
                    rollPitchLinkEditor_.error=L(error.what());
                }
                gui.requestRedraw();
                return true;
            }
        }else gesture={};
        consumed=true;
    } else if(!consumed && pick && edgeHit && (left || right)) {
        if(const auto *source=findNote(edgeHit->source))
            startEditor(*edgeTarget,*source,edgeHit->endpoints,false);
        consumed=true;
    } else if(!consumed && pick && left && portNote) {
        gesture={portNote->id,portTail,false,gui.down(0)?std::optional{probe}:std::nullopt};
        rollSlideSource_.clear();
        consumed=true;
    }
    if(consumed && !gui.isPopupOpen("link-choices"))gui.requestRedraw();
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
        if(editor.original && editor.value==editor.initialValue && editor.kind==editor.initialKind) {
            if(editor.direction==editor.initialDirection)return *editor.original;
            return directedLink(*editor.original,editor.direction!=0);
        }
        const auto parsed=parseLinkInput(editor.value);
        if(!parsed)throw std::invalid_argument(L("Enter cents or a positive integer ratio."));
        return directedLink(*parsed,editor.direction!=0);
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
    const int direction=gui.segmented("direction",choices.takeRight(choices.w*.48f),directions,editor.direction);
    if(direction!=editor.direction) {
        editor.direction=direction;
        editor.error.clear();
    }
    if(gui.textField("interval",gui.menuRow(28).shrink(0,2),editor.value,"5/4, 100c")){
        editor.error.clear();
        if(auto value=parseLinkInput(editor.value)){
            editor.kind=value->factors.empty()?1:0;
            editor.direction=editor.kind?value->cents<0:
                value->factors.front().numerator<value->factors.front().denominator;
        }
    }
    try{targetHz=pitchLinkedFrequency(sourceHz,intervalFromEditor());}
    catch(const std::invalid_argument &){}
    const auto colorRow=gui.menuRow(28).shrink(0,2);
    gui.label(colorRow.takeLeft(115),L("Arrow color"),theme.text);
    appearanceColorField(gui,colorRow.cutLeft(115),"link-color",editor.arrowColor,language_);
    const auto rgb=appearanceColor(editor.arrowColor);
    const bool validColor=editor.arrowColor.empty() || rgb.has_value();
    const bool styleOnly=old && editor.value==editor.initialValue && editor.kind==editor.initialKind &&
        editor.direction==editor.initialDirection && editor.endpoints==old->endpoints;
    if(!validColor)gui.label(gui.menuRow(22),L("Enter a color as #RRGGBB."),theme.red);
    const bool outside=!styleOnly && !range.contains(targetHz);
    if(editor.draft) {
        auto preview=*editor.draft;
        preview.pitch.value=std::clamp(targetHz,range.low,range.high);
        const auto a=point(preview,false),b=point(preview,true);
        const float half=std::clamp(grid.h/std::max(1.f,highMidi_-lowMidi_)*.43f,3.5f,9.f);
        const gui::Rect box{a.x,a.y-half,std::max(3.f,b.x-a.x-1.f),half*2};
        const auto ink=outside || !editor.error.empty()?theme.red:rgb?gui::Rgba{0xff000000u|*rgb}:theme.accent;
        draw.pushClip(grid);
        draw.line(grip(*source,editor.endpoints.sourceTail),grip(preview),gui::withAlpha(ink,.8f),1.5f);
        if(grid.overlaps(box))drawDraftOutline(draw,box,grid,ink);
        draw.popClip();
    }
    char pair[96];
    std::snprintf(pair,sizeof pair,"%.5g Hz   →   %.5g Hz",sourceHz,targetHz);
    gui.label(frequencyRow,pair,theme.textDim);
    const std::string_view message=outside?L("Pitch outside the piano roll. Choose a smaller interval."):std::string_view(editor.error);
    if(!message.empty()) {
        const auto width=gui.popupContent().w;
        gui.textWrapped(gui.menuRow(gui.wrappedHeight(width,message,theme.smallFont)+6),
                        message,theme.red,theme.smallFont);
    }
    const auto controls=gui.menuRow(29).shrink(0,2);
    if(restore) {
        try {
            auto before=document_;
            restoreRollPitch(range,pattern,*target,*old);
            changed(std::move(before),true);
            gui.closePopup();
        } catch(const std::exception &error) {
            editor.error=L(error.what());
            gui.requestRedraw();
        }
    } else if(gui.button(L("Apply"),controls.takeRight(100),gui::ButtonStyle::Accent,validColor && !outside && (styleOnly || !editor.value.empty()))) {
        try {
            auto interval=styleOnly?PitchLinkInterval{}:intervalFromEditor();
            commitLink(editor.source,editor.target,editor.draft?&*editor.draft:nullptr,
                       editor.endpoints,styleOnly?nullptr:&interval,rgb);
            editor.draft.reset();
            gui.closePopup();
        } catch(const std::exception &error) {
            editor.error=L(error.what());
            gui.requestRedraw();
        }
    } else if(gui.button(L("Cancel"),old?controls.cutLeft(114).takeLeft(100):controls.takeLeft(100))) {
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
