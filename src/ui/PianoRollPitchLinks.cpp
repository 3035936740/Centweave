// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "ui/AppShell.h"
#include "ui/FjsControls.h"
#include "ui/BeginnerGuide.h"
#include "gui/MenuAppearance.h"
#include "ui/AppearanceColorField.h"
#include "ui/MonzoPreview.h"
#include "ui/NominalPitchEditor.h"
#include "core/PitchRatioInput.h"
#include "core/PluginFormat.h"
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

std::string intervalText(const PitchLinkInterval &interval) {
    return interval.factors.empty()?commaCents(interval.cents):pitchLinkLabel(interval,false);
}
bool descending(const PitchLinkInterval &interval) {
    if(interval.downAtUnison)return true;
    if(interval.factors.size()==1 && !interval.cents)
        return interval.factors.front().numerator<interval.factors.front().denominator;
    return pitchLinkCents(interval)<0;
}
std::optional<TuningRatio> exactRatio(const PitchLinkInterval &interval) {
    if(interval.factors.empty() || interval.cents)return {};
    if(interval.factors.size()==1)return interval.factors.front();
    const auto reduced=reducedLink(interval);
    if(reduced.factors.size()>1)return {};
    return reduced.factors.empty()?TuningRatio{1,1}:reduced.factors.front();
}
std::string intervalFieldText(const PitchLinkInterval &interval,int kind) {
    if(kind==1)return linkInput({{},pitchLinkCents(interval)});
    // Only exact factors can supply a ratio or a Monzo. Never infer one
    // from cents, even if the value happens to be close to a simple ratio.
    if(kind==0 && !interval.factors.empty())return linkInput(interval);
    if(auto ratio=exactRatio(interval))return monzoInput(*ratio);
    return {};
}
std::string commaEquation(const PitchLinkInterval &original,const LinkCompensation &item) {
    const auto delta=item.measured?"  "+commaCents(item.cents):" × "+pitchLinkLabel(item.correction,false);
    return intervalText(original)+delta+"  =  "+intervalText(item.result);
}
std::string commaBasis(const LinkCompensation &item,const Language &language) {
    std::string result;
    const auto add=[&](unsigned source,const char *label) {
        if(!(item.sources&source))return;
        if(!result.empty())result+=" · ";
        result+=localized(label,language);
    };
    add(LinkExistingPath,"Existing link path");
    add(LinkExpectedRatio,"Expected ratio");
    add(LinkPeriodReturn,"Return to reference degree");
    add(LinkEarlierReturn,"Earlier uncompensated return");
    add(LinkScaleMarker,"Scale marker");
    if(!item.name.empty())result+="  ·  "+std::string(item.name);
    if(item.outsideSpace)result+="  ·  "+std::string(localized("Factor outside current space",language));
    return result;
}
std::string commaDetails(const LinkCompensation &item,const Language &language) {
    const char *label=item.measured?"Cent correction":commaSizeLabel(item.cents,!item.name.empty());
    const auto kind=localized(label,language);
    return std::string(kind)+"  "+commaCents(item.cents)+"     "+localized("Residual",language)+
           "  "+intervalText(item.residual);
}
std::string linkRouteText(std::span<const std::size_t> route) {
    std::string result;
    for(std::size_t i=0;i<route.size();++i) {
        if(i)result+=" → ";
        if(i==3 && route.size()>7) {
            result+="…";
            i=route.size()-4;
        } else result+="#"+std::to_string(route[i]+1);
    }
    return result;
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

bool AppShell::LinkAnalysisInput::sameTree(const LinkAnalysisInput &other) const {
    return snapshot==other.snapshot && source==other.source && omitted==other.omitted &&
           referenceHz==other.referenceHz && preferred==other.preferred;
}

const LinkCompensations &AppShell::analyzeLink(const Pattern &pattern,std::size_t source,
                                               std::optional<std::size_t> target,const PitchLinkInterval &input,
                                               const std::optional<PitchLinkInterval> &marker,
                                               const std::optional<PitchLinkInterval> &expected,const Marker *active,bool refresh) {
    auto &state=linkAnalysis_;
    auto &current=state.current;
    const auto &notes=pattern.notes;
    const auto &id=notes[source].id;
    std::optional<std::size_t> omitted;
    if(target && std::ranges::find(notes[*target].pitchLinks,id,&PitchLink::source)!=notes[*target].pitchLinks.end())
        omitted=target;

    // Edits and history changes invalidate the snapshot. Recheck even edits
    // made outside the regular change notifications before applying a choice.
    auto score=current.input.snapshot;
    if(refresh && (!score || !score->matches(pattern))) {
        state={};
        throw std::invalid_argument("Path changed. Review again.");
    }
    if(!score || state.pattern!=pattern.id || score->notes.size()!=notes.size() || score->notes[source].id!=id) {
        state={};
        state.pattern=pattern.id;
        score=std::make_shared<const PitchLinkSnapshot>(pattern);
    }
    LinkAnalysisInput request{score,source,omitted,target,document_.referenceHz,linkReference_,
                              {input,marker,expected,linkSnap_.maxComma}};
    if(marker && marker->factors.empty() && active && active->scaleGrid) {
        const auto &grid=current.input.markerGrid;
        request.markerGrid=grid && *grid==*active->scaleGrid?grid:
            std::make_shared<const PatternPitchGrid>(*active->scaleGrid);
    }
    // A new draft can continue the chain, as can an edit of its final edge.
    // A separate existing note has its own identity. Proximity to a period of
    // the last analysis reference alone doesn't establish an expected pitch.
    if((!target || omitted) && !marker && !expected && !input.cents && !input.factors.empty()) {
        const auto *grid=active && active->scaleGrid?&*active->scaleGrid:patternTuningGrid(document_,pattern);
        const auto &scale=grid?grid->scale:document_.tuning;
        if(scale.periodic() && !scale.keyboardMapping) {
            const auto period=scalePeriod(scale);
            request.query.returnToken=period.token;
            request.query.returnCents=period.cents;
            request.query.returnRadius=std::min(50.,minimumTuningStepCents(scale,grid?grid->edo:document_.edo)*.5);
        }
    }
    if(request!=current.input) {
        const bool sameTree=request.sameTree(current.input);
        state.knownTarget=state.knownTarget && sameTree && target==current.input.target;
        // Changing only the analysis reference can enable the return search
        // but must not repeat the pulse on the same closed path.
        state.pulse=request.target!=current.input.target || request.source!=current.input.source ||
                    request.query.candidate!=current.input.query.candidate ||
                    request.query.marker!=current.input.query.marker ||
                    request.query.expected!=current.input.query.expected ||
                    (request.preferred==current.input.preferred && request.query!=current.input.query);
        if(!sameTree)current.paths.reset();
        if(!state.knownTarget) {
            current.path.reset();
            current.route.clear();
        }
        current.input=std::move(request);
        current.offers={};
        current.failed=false;
        state.pending=true;
    }
    if(!state.pending) {
        if(state.period!=linkSnap_.periodKey) {
            state.period=linkSnap_.periodKey;
            current.offers.markSpace(linkSnap_);
        }
        return current.offers;
    }

    // Never queue pointer positions. While busy the ordinary snap is still
    // available. A stale result can contribute its immutable index only.
    g().requestRedraw();
    if(linkAnalysisTask_.valid()) {
        if(linkAnalysisTask_.wait_for(std::chrono::seconds(0))!=std::future_status::ready)return current.offers;
        auto done=linkAnalysisTask_.get();
        if(done.input==current.input) {
            current=std::move(done);
            state.pending=false;
            state.knownTarget=!current.failed;
            state.period=linkSnap_.periodKey;
            current.offers.markSpace(linkSnap_);
            if(state.pulse && linkSnap_.settings.highlightComma &&
               std::ranges::any_of(current.offers.choices,[](const auto &offer){return !offer.measured;})) {
                state.flashAt=g().time();
                state.lit.assign(notes.size(),false);
                state.lit[source]=true;
                if(target)state.lit[*target]=true;
                for(auto i:current.route)state.lit[i]=true;
            }
            return current.offers;
        }
        if(!done.failed && done.input.sameTree(current.input))current.paths=std::move(done.paths);
    }
    try {
        linkAnalysisTask_=std::async(std::launch::async,[job=LinkAnalysisResult{current.input,current.paths}]() mutable {
            const auto &request=job.input;
            try {
                if(!job.paths)job.paths=std::make_shared<const PitchLinkPaths>(*request.snapshot,request.source,
                                            request.referenceHz,request.omitted,request.preferred);
                if(request.target) {
                    job.path=job.paths->to(*request.target);
                    if(job.path)job.route=job.paths->route(*request.target);
                }
                auto query=request.query;
                if(request.markerGrid && query.marker && job.paths->reference!=request.source) {
                    if(const auto back=job.paths->to(job.paths->reference)) {
                        Document context;
                        context.referenceHz=request.referenceHz;
                        const LinkMarkerGrid grid(context,*request.markerGrid);
                        const auto hz=request.snapshot->notes[request.source].pitch.hz(request.referenceHz);
                        query.marker=grid.viaReference(hz,*query.marker,*back);
                    }
                }
                job.offers=job.path?query.calculate(&*job.path):
                    query.continuePath(*job.paths,*request.snapshot,request.referenceHz);
                if(!job.path && !job.offers.choices.empty() &&
                   (job.offers.choices.front().sources&(LinkEarlierReturn|LinkPeriodReturn)))
                    job.route=job.paths->route(job.paths->reference);
            } catch(const std::exception &) {
                job.failed=true;
            }
            return std::move(job);
        });
    } catch(const std::system_error &) {
        state.pending=false;
        current.failed=true;
    }
    return current.offers;
}

std::string AppShell::linkSourceNames(unsigned mask,bool compact) const {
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
    add(LinkSubgroup,"Subgroup");
    add(LinkPowers,"Generator powers");
    add(LinkCustom,"Custom");
    add(LinkPreset,"Common ratios");
    add(LinkRecent,"Recent intervals");
    add(LinkCentGrid,"Cent snap");
    add(LinkScaleMarker,"Scale marker");
    add(LinkExistingPath,"Existing link path");
    if(compact && count>1)result+=" +"+std::to_string(count-1);
    return result;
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
    const bool teaching=guide_.open && guide_.wanted=="link-advanced" && !guide_.observed;
    const bool prime=teaching && guide_.lesson=="link-prime";
    const bool generator=teaching && guide_.lesson=="link-generator";
    const auto hint=[&](Rect r,const char *text){
        if(guide_.popupCue)return;
        if(!form.contains(r.cx(),r.cy()) && !ui.down()) {
            state.formScroll=std::max(0.f,state.formScroll+r.cy()-form.cy());
            ui.requestRedraw();
        }
        guidePopupCue(r,text);
    };
    section(Icon::Magnet,"Combine interval sources");
    if(!enabled)ui.textWrapped(row(52),L("Turn off Free pitch and Custom only to combine rules."),t.yellow,t.smallFont);
    if(enabled) {
        const auto library=row();
        ui.checkbox(L("Common ratios"),column(library,0),s.ratios);
        ui.checkbox(L("Recent intervals"),column(library,1),s.recentEnabled);
        if(generator && s.ratios)hint(column(library,0),"Clear Common ratios so you can see the generator alone.");
        if(generator && s.recentEnabled)hint(column(library,1),"Clear Recent intervals.");
        const auto limit=[&](Rect r,const char *name,bool &on,std::string &value,std::initializer_list<int> options) {
            const auto input=r.takeRight(std::min(88.f,r.w*.45f));
            ui.checkbox(L(name),r.cutRight(input.w+4),on);
            const bool primeBox=&on==&s.primeEnabled;
            if(generator && on)hint(r.cutRight(input.w+4),"Clear this limit before trying the generator.");
            if(prime && primeBox && !on)hint(r.cutRight(input.w+4),"Click the Prime limit checkbox to enable the number beside it.");
            if(prime && primeBox && on && value=="3")guide_.comparedThree=true;
            const auto wanted=guide_.comparedThree?"5":"3";
            if(prime && primeBox && on && value!=wanted)
                hint(input.takeRight(25),guide_.comparedThree?
                    "Note the candidate count on the right. Open the arrow and choose 5 to compare.":"Click this arrow and choose 3.");
            gui::Gui::Scope scope(ui,name);
            ui.textField("limit",input.cutRight(25),value,"",on);
            if(ui.beginCombo("values",input.takeRight(25),"",100,on,L("Choose..."))){
                for(const auto n:options) {
                    const auto token=std::to_string(n);
                    const auto item=ui.menuRow(24);
                    if(ui.selectable(token,item,value==token)){
                        value=token;
                        ui.closePopup();
                    }
                    if(prime && primeBox && token==wanted)guidePopupCue(item,
                        guide_.comparedThree?"Click 5 to compare the candidate list.":"Click 3 to see its candidate list.",true);
                }
                ui.endPopup();
            }
        };
        const auto limits=row();
        limit(column(limits,0),"Prime limit",s.primeEnabled,s.prime,{3,5,7,11,13,17,19,23,29,31});
        limit(column(limits,1),"Odd limit",s.oddEnabled,s.odd,{3,5,7,9,11,13,15,17,19,21,23});
        const auto group=row();
        ui.checkbox(L("Subgroup"),column(group,0),s.subgroupEnabled);
        if(generator && s.subgroupEnabled)hint(column(group,0),"Clear Subgroup.");
        ui.textField("basis",column(group,1),s.subgroup,"2.3.25.7.13/11",s.subgroupEnabled);
        const auto axes=row();
        const auto powers=column(axes,0).takeLeft(ui.font().measure(L("Generator powers"),t.fontSize)+24);
        ui.checkbox(L("Generator powers"),powers,s.powersEnabled);
        if(generator && !s.powersEnabled)hint(powers,"Click Generator powers. The four fields appear below.");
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
                if(generator && n==0) {
                    if(axis.ratio!="3/2")hint(columns(r,0),"Type 3/2 in Frequency ratio.");
                    if(axis.first!="-2")hint(columns(r,1),"Set Min to -2.");
                    if(axis.last!="2")hint(columns(r,2),"Set Max to 2.");
                    if(axis.step!="1")hint(columns(r,3),"Set Step to 1.");
                }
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
    }
    if(!s.off && (!s.adaptiveMode || enabled || s.adaptive.comma!=AdaptiveComma::Preserve))
        section(Icon::PianoRoll,"Snap options");
    if(enabled){
        const auto grids=row();
        if(!s.adaptiveMode)ui.checkbox(L("Cent snap"),column(grids,0),s.cents);
        ui.checkbox(L("Snap to scale markers"),s.adaptiveMode?grids:column(grids,1),s.markers);
        if(!s.adaptiveMode && s.cents){
            const auto step=row();
            ui.label(column(step,0),L("Relative step (cents)"),t.textDim,t.smallFont);
            ui.textField("cent-step",column(step,1),s.step);
        }
    }
    if(!s.off){
        if(!s.adaptiveMode) {
            const auto sensitivity=row(54);
            field(column(sensitivity,0),"Snap radius (¢, 0 = unlimited)",s.distance);
            field(column(sensitivity,1),"Switch hysteresis (¢)",s.hysteresis);
            const auto offer=row();
            ui.checkbox(L("Offer comma compensation paths"),offer,s.offerComma);
            if(teaching && guide_.lesson=="link-comma" && !s.offerComma)
                hint(offer,"Tick Offer comma compensation paths. It adds suggestions only while linking.");
        }
        if(s.adaptiveMode?s.adaptive.comma!=AdaptiveComma::Preserve:s.offerComma) {
            const auto amount=row();
            const auto input=amount.takeRight(std::min(90.f,amount.w*.28f));
            ui.label(amount.cutRight(input.w+6),L("Max comma (¢, 0 = unlimited)"),t.textDim,t.smallFont);
            if(ui.textField("max-comma",input,s.maxComma,"0"))linkSettingsError_.clear();
            if(!s.adaptiveMode) {
                ui.checkbox(L("Highlight new comma paths"),row(),s.highlightComma);
                ui.textWrapped(row(43),L("Only shown while linking. Choose a path to apply it."),t.textDim,t.smallFont);
            }
        }
    }
    if(s.adaptiveMode) {
        auto &a=s.adaptive;
        section(Icon::Expression,"Adaptive search");
        const auto weight=[&](const char *name,double &value,double cap,double step) {
            const auto r=row();
            ui.label(r.cutRight(110),L(name),t.textDim,t.smallFont);
            ui.number(name,r.takeRight(104),value,0.,cap,step,"%.4g");
        };
        weight("Max adjustment per note (¢)",a.maxShift,12000.,1.);
        weight("Simplicity (¢ per bit)",a.heightWeight,1000.,.1);
        weight("Original pitch weight",a.pitchWeight,1000.,.1);
        weight("Sustain stability weight",a.stability,1000.,.1);
        weight("Memory (beats)",a.memoryBeats,1000000.,.25);
        ui.checkbox(L("Transfer without a common tone"),row(),a.transfer);
        ui.checkbox(L("Reset between manual link groups"),row(),a.resetDisconnected);
        section(Icon::PianoRoll,"Adaptive display");
        auto r=row();
        ui.checkbox(L("Automatic links"),column(r,0),a.links);
        ui.checkbox(L("References"),column(r,1),a.anchors);
        r=row();
        ui.checkbox(L("Comma ratios"),column(r,0),a.commas);
        ui.checkbox(L("Accumulated commas"),column(r,1),a.accumulated);
        r=row();
        ui.checkbox(L("Cent offsets"),column(r,0),a.offsets);
        ui.checkbox(L("Conflicts"),column(r,1),a.conflicts);
        ui.checkbox(L("Highlight new comma paths"),row(),a.pulse);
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
    std::shared_ptr<const NominalCandidates> mapping;
    MappingView view;
    if(mark && enabled && s.markers && !s.only && !document_.intervalMappings.empty()) {
        const auto play=playheadBeat();
        const auto *clip=rollArrangementClip(document_,pattern.id,channel,clipSelection_,play,playing_ && !rollReferenceFocus_);
        const auto window=rollArrangementWindow(clip,play);
        const auto *active=view.at(document_,pattern.id,channel,beat,window.origin+beat-window.local);
        if(active && active->mapping.get().snap.autoLabel && markerCandidates(active))
            mapping=nominalGridCache_->candidates;
    }
    // Dynamic paths are not part of the generated space or its cache key.
    auto previewSettings=s;
    previewSettings.offerComma=previewSettings.highlightComma=false;
    previewSettings.maxComma="0";
    if(s.adaptiveMode)previewSettings.cents=false;
    previewSettings.adaptiveMode=false;
    previewSettings.adaptive={};
    if(!state.inputs || *state.inputs!=previewSettings || newMarker || state.mapping!=mapping || state.period!=period || state.hz!=hz){
        state.inputs=std::move(previewSettings);
        state.period=period;
        state.hz=hz;
        state.marker=mark?mark->scaleGrid:std::nullopt;
        state.error.clear();
        state.rows.clear();
        state.spellings.clear();state.mapping=mapping;
        linkSettingsError_.clear();
        try {
            auto cache=buildLinkSnap(*state.inputs);
            selectLinkPeriod(cache,scale);
            std::optional<LinkMarkerGrid> axis;
            if(s.markers && state.marker)axis.emplace(document_,*state.marker);
            state.rows=linkPreview(cache,hz,axis?&*axis:nullptr,recentLinks_);
            // Decorate only marker hits. Keep the sounding cents and the
            // original snapping candidate independent of its nominal label.
            if(mapping) {
                const double base=hzToCents(hz,document_.referenceHz);
                for(int i=0;i<int(state.rows.size());++i) {
                    const auto &row=state.rows[i];
                    if(!(row.sources&LinkScaleMarker) || !row.interval.factors.empty() ||
                       !mapping->grid().contains(base+row.cents))continue;
                    const auto hit=mapping->identify(base,base+row.cents);
                    if(hit.choices.empty())continue;
                    const auto &choice=hit.choices[hit.automatic().value_or(0)];
                    const auto ratio=choice.ratio;
                    std::string label=displayedRatio(ratio,hit.delta,choice.named());
                    if(hit.choices.size()>1)label+=" (+"+std::to_string(hit.choices.size()-1)+")";
                    state.spellings.emplace(i,LinkPreviewState::Spelling{ratio,std::move(label)});
                }
            }
            if(!s.off && state.rows.empty() && !cache.missingPeriod && !s.markers)
                state.error=s.recentEnabled && recentLinks_.empty()?"No recent intervals.":"No candidates match these limits.";
            const auto first=std::ranges::lower_bound(state.rows,0.,{},&LinkCandidate::cents);
            state.selected=std::clamp(int(first-state.rows.begin()),0,std::max(0,int(state.rows.size())-1));
            state.scroll=std::max(0.f,rowHeight*(state.selected-3));
        } catch(const std::exception &e){state.error=e.what();}
    }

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
        if(!state.error.empty())info=mappingDiagnostic(state.error.c_str(),language_);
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
        const auto spelling=state.spellings.find(i);
        cells(Rect{r.x,r.y,list.w-10,r.h}.shrink(13,0),spelling!=state.spellings.end()?spelling->second.label:
              c.interval.factors.empty()?"—":linkInput(c.interval),
              number(c.cents),linkSourceNames(c.sources,true),c.foldedSources?L("Yes"):"—");
    }
    ui.endScroll();
    if(!state.rows.empty()){
        const auto &c=state.rows[state.selected];
        const auto &v=c.interval;
        const auto spelling=state.spellings.find(state.selected);
        const bool mapped=spelling!=state.spellings.end();
        const bool exact=mapped || (v.factors.size()==1 && v.cents==0);
        const auto ratio=mapped?spelling->second.ratio:exact?v.factors.front():TuningRatio{1,1};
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
        stat(0,"Frequency ratio",mapped?spelling->second.label:v.factors.empty()?"—":linkInput(v));
        stat(1,"Cents",number(c.cents)+" ¢");
        stat(2,"Tenney height",exact?number(tenneyHeight(ratio)):"—");
        const auto monzo=exact?linkMonzoText(ratio):"—";
        const auto details=[&](float top,const char *key,const std::string &value){
            const auto r=metrics.cutTop(top).takeTop(23);
            const float labelWidth=std::min(76.f,r.w*.26f);
            ui.label(r.takeLeft(labelWidth),L(key),t.textDim,t.smallFont);
            ui.label(r.cutLeft(labelWidth),value,t.text,t.smallFont);
            if(ui.hoverable(r))ui.tooltip(value);
        };
        ui.dl().hline(metrics.x,metrics.right(),metrics.y+51,t.border);
        details(58,"Monzo",monzo);
        details(81,"Sources",linkSourceNames(c.sources));
        details(104,"Folded",c.foldedSources?linkSourceNames(c.foldedSources):"—");
        ui.popClip();
    }
}

void AppShell::linkSnapSettings(gui::Rect anchor) {
    auto &ui=g();
    constexpr auto popup="link-snap-options";
    if(linkFjsResume_) {
        linkFjsResume_=false;
        ui.openPopup(popup);
    }
    if(!ui.isPopupOpen(popup))guideMark("link-advanced",anchor);
    if(ui.iconButton("link-settings",gui::Icon::Gear,anchor,ui.isPopupOpen(popup),L("Pitch linking settings"))) {
        linkDraft_=linkSnap_.settings;
        linkFjsDraft_=document_.patterns[patternIndex_].fjs;
        linkFjsPending_.reset();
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
    if(!ui.beginPopup(popup,anchor,width,height)) {
        if(!fjsDraft_)linkFjsPending_.reset();
        return;
    }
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
    const bool teaching=guide_.open && guide_.wanted=="link-advanced" && !guide_.observed;
    const bool adaptive=guide_.lesson=="link-adaptive";
    const bool manualLesson=guide_.open && !guide_.observed && (guide_.linkGestureLesson() || guide_.wanted=="roll-link");
    const bool custom=guide_.lesson=="link-custom";
    const bool teachFjs=teaching && guide_.lesson=="link-fjs";
    const bool advanced=teaching && !adaptive && !custom && !teachFjs;
    const bool inlineGuide=expanded && teaching;
    const float guideHeight=inlineGuide?44.f:0.f;
    if(!expanded){
        ui.menuLabel(L("Pitch linking settings"));
        const std::array<std::string_view,2> tools{L("Pitch Linking"),L("Adaptive JI")};
        const auto toolRow=row();
        s.adaptiveMode=ui.segmented("link-tool",toolRow,tools,s.adaptiveMode?1:0)==1;
        if((teaching || manualLesson) && s.adaptiveMode!=adaptive)
            guidePopupCue(adaptive?toolRow.takeRight(toolRow.w*.5f):toolRow.takeLeft(toolRow.w*.5f),
                          adaptive?"Choose Adaptive JI.":"Choose Pitch Linking.");
        ui.menuSeparator();
        if(s.adaptiveMode) {
            auto &a=s.adaptive;
            const auto combo=[&](const char *label,auto &mode,const auto &items) {
                const auto line=row();
                ui.label(line.takeLeft(127),L(label),theme.textDim);
                int selected=int(mode);
                if(ui.combo(label,line.cutLeft(130),selected,std::span<const std::string_view>(items)))
                    mode=static_cast<std::remove_reference_t<decltype(mode)>>(selected);
            };
            combo("Reference",a.anchor,std::array<std::string_view,4>{
                L("First low note"),L("Preserve common tones"),L("Follow the bass"),L("Manual reference")});
            combo("Comma handling",a.comma,std::array<std::string_view,4>{
                L("Keep commas"),L("Offer corrections"),L("Auto-compensate"),L("Limit drift")});
            if(a.comma==AdaptiveComma::Limit) {
                const auto line=row();
                ui.label(line.takeLeft(180),L("Max drift (¢)"),theme.textDim);
                ui.number("max-drift",line.cutLeft(185),a.maxDrift,0.,12000.,1.);
            }
            combo("Sustained notes",a.sustain,std::array<std::string_view,3>{
                L("Keep pitch"),L("Retune immediately"),L("Smooth transition")});
            if(a.sustain==AdaptiveSustain::Smooth) {
                const auto line=row();
                ui.label(line.takeLeft(180),L("Transition (ms)"),theme.textDim);
                ui.number("smooth-time",line.cutLeft(185),a.smoothMs,1.,60000.,1.);
            }
            ui.menuSeparator();
        }else {
            const std::array<std::string_view,2> views{L("Standard names"),"FJS"};
            const auto view=row();
            ui.label(view.takeLeft(130),L("Note spelling"),theme.textDim);
            auto &fjs=linkFjsDraft_;
            fjs.enabled=ui.segmented("link-fjs",view.cutLeft(130),views,fjs.enabled?1:0)==1;
            const auto editor=row();
            ui.checkbox(L("Open editor when linking"),fjs.enabled?editor.takeLeft(180):editor,s.prompt);
            if(fjs.enabled){
                const auto box=editor.cutLeft(186);
                ui.checkbox(L("Expand expressions"),box,fjs.expandExpressions);
                if(ui.hoverable(box))ui.tooltip(L("Ratios are relative to the FJS origin. Expand only to see how the Pythagorean interval and FJS corrections combine, e.g. 40/27 = 3/2 * 80/81. Pitch stays unchanged."));
            }
            if(teachFjs && !fjs.enabled)guidePopupCue(view.cutLeft(130).cutLeft((view.w-130)*.5f),
                "Choose FJS under Note spelling. The controls below change with this choice.");
        }
        const auto freePitch=row();
        ui.checkbox(L("Off (free pitch)"),freePitch,s.off);
        if(teaching && s.off)guidePopupCue(freePitch,"Clear Off (free pitch) to enable snapping.");
        const bool sources=!s.off && !s.only;
        const auto options=row();
        const auto sourceOption=[&](const char *name,gui::Rect r,bool &enabled){
            bool selected=sources && enabled;
            if(ui.checkbox(L(name),r,selected,sources))enabled=selected;
        };
        sourceOption("Common ratios",options.takeLeft(180),s.ratios);
        if(!s.adaptiveMode) {
            sourceOption("Cent snap",options.cutLeft(186),s.cents);
            if(sources && s.cents)field("Relative step (cents)",s.step);
        }
        sourceOption("Snap to scale markers",s.adaptiveMode?options.cutLeft(186):row(),s.markers);
        ui.menuSeparator();
        ui.label(row(),L("Custom intervals (comma separated)"),theme.text);
        const auto customBox=row();
        ui.textField("custom-intervals",customBox,s.custom,"5/4, 4/5, 100cent, 19/11, 23.46c",!s.off);
        if(teaching && custom && (s.custom.find("5/4")==std::string::npos || s.custom.find("4/5")==std::string::npos ||
           s.custom.find("23.46c")==std::string::npos))guidePopupCue(customBox,"Type 5/4, 4/5, 23.46c in Custom intervals.");
        const std::array<std::string_view,2> modes{L("Append intervals"),L("Custom only")};
        if(!s.off) {
            const auto modesRow=row();
            s.only=ui.segmented("custom-mode",modesRow,modes,s.only?1:0)==1;
            if(teaching && custom && !s.only)guidePopupCue(modesRow.takeRight(modesRow.w*.5f),"Choose Custom only.");
            if((advanced || teachFjs) && s.only)guidePopupCue(modesRow.takeLeft(modesRow.w*.5f),"Click Append intervals to unlock the other sources.");
        }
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
        const auto advancedRow=row();
        if(!s.adaptiveMode && linkFjsDraft_.enabled) {
            const auto half=(advancedRow.w-6)*.5f;
            if(advanced || (teachFjs && !guide_.armed))guidePopupCue(advancedRow.takeLeft(half),"Click Interval space.");
            if(ui.button(L("Interval space"),advancedRow.takeLeft(half)))linkAdvanced_=true;
            auto &pattern=document_.patterns[patternIndex_];
            const auto &source=noteSelection_.size()==1?*noteSelection_.begin():selected_;
            const auto it=source.empty() || noteSelection_.size()>1?pattern.notes.end():
                std::ranges::find(pattern.notes,source,&Note::id);
            const bool canName=it!=pattern.notes.end() &&
                it->channelId==document_.channels[channelIndex_].id && !rollEditorActive() && !fjsDraft_;
            if(ui.button(L("Edit FJS origin"),advancedRow.takeRight(half),gui::ButtonStyle::Normal,
                         canName,L("Select a note to set a spelling origin. Alt keeps ordinary linking."))) {
                beginFjsEdit(pattern,source);
                fjsDraft_->fromLinkSettings=true;
                if(linkFjsPending_ && linkFjsPending_->source==source)fjsDraft_->name=linkFjsPending_->name;
                ui.closePopup();
            }
            ui.label(row(),L("Interval space limits suggestions and Tab only."),theme.textDim,theme.smallFont);
        } else {
            if(advanced)guidePopupCue(advancedRow.takeLeft(140),"Click Advanced to open Interval space.");
            ui.checkbox(L("Advanced"),advancedRow,linkAdvanced_);
            ui.label(row(),s.adaptiveMode?L("Select notes to preview adaptive tuning."):
                      L("Alt temporarily bypasses interval snapping."),theme.textDim,theme.smallFont);
        }
    }else{
        const auto back=heading.takeLeft(80).shrink(0,7);
        if(teachFjs)guidePopupCue(back,"FJS uses the same ratio sources. For example, subgroup 2.3.7.11 offers 7 and 11 as modifiers. Click Back.");
        else if(teaching && (!advanced || s.adaptiveMode || s.off || s.only))
            guidePopupCue(back,"Click Back to return to the main pitch settings.");
        if(ui.button("##back",back,gui::ButtonStyle::Flat)){
            linkAdvanced_=false;
            if(teachFjs)guide_.armed=true;
        }
        ui.icon(back.takeLeft(21).centered(13,13),gui::Icon::ChevronLeft,theme.textDim);
        ui.label(back.cutLeft(23),L("Back"),theme.text);
        ui.separator(heading.cutLeft(81).takeLeft(1).shrink(0,12),true);
        ui.label(heading.cutLeft(98).takeLeft(heading.w*.35f),L("Interval space"),theme.textBright,16);
        linkGeneratorPanel(content.cutTop(heading.h+2+guideHeight).cutBottom(footer.h+2));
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
        if(fifthsPresentation_ && guide_.open) {
            if(!fifthsPresentation_->previousSnap)fifthsPresentation_->previousSnap=std::move(linkSnap_);
        } else {
            saveLinkSnap(user_/"pitch-link-snap.json",next.settings);
            if(fifthsPresentation_)fifthsPresentation_->previousSnap.reset();
        }
        linkSnap_=std::move(next);
        invalidateAdaptive();
        rollLinks_={};
        rollPitchLinkEditor_={};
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
        const auto msg=mappingDiagnostic(linkSettingsError_.c_str(),language_);
        const auto error=expanded?footer.cutLeft(110).cutRight(250).shrink(4,6):
            ui.menuRow(ui.wrappedHeight(ui.popupContent().w,msg,theme.smallFont)+6);
        ui.textWrapped(error,msg,theme.red,theme.smallFont);
    }else if(expanded){
        ui.label(footer.cutLeft(110).cutRight(250),s.adaptiveMode?L("Select notes to preview adaptive tuning."):
                      L("Alt temporarily bypasses interval snapping."),theme.textDim,theme.smallFont);
    }
    const auto actions=expanded?footer.shrink(0,9):row();
    const auto cancel=expanded?actions.cutRight(125).takeRight(105):actions.cutLeft(127).takeLeft(100);
    if(ui.button(L("Reset"),actions.takeLeft(100),expanded?gui::ButtonStyle::Flat:gui::ButtonStyle::Normal)){
        s={};linkFjsDraft_.enabled=false;linkFjsDraft_.expandExpressions=false;
        linkFjsPending_.reset();linkSettingsError_.clear();
    }
    if(ui.button(L("Cancel"),cancel)){linkSettingsError_.clear();ui.closePopup();}
    const bool ready=teaching && !guide_.popupCue && (!advanced || expanded);
    if(ui.button(L("Apply"),actions.takeRight(115),gui::ButtonStyle::Accent)){
        try{
            applySettings(buildLinkSnap(s));
            auto &pattern=document_.patterns[patternIndex_];
            if(!s.adaptiveMode)applyFjsSettings(pattern,linkFjsDraft_,linkFjsPending_.get());
            if(ready && !adaptive)guide_.observed=true;
            ui.closePopup();
        }catch(const std::exception &e){linkSettingsError_=e.what();}
    }
    // The value field next to a checkbox and the apply button both paint
    // after the checkbox. Place the pointer on top of the final popup layer.
    if(ready)guidePopupCue(actions.takeRight(115),adaptive?
        "Click Apply to switch tools. The pitches of your notes have not changed.":
        teachFjs?"Click Apply. FJS uses the original link origin, even when you continue from a modified note.":
        "Check the preview, then click Apply to keep these settings.");
    else if(manualLesson && !s.adaptiveMode)guidePopupCue(actions.takeRight(115),"Click Apply, then turn on Pitch Linking.");
    else if(teaching && guide_.popupCue && guide_.layer==&ui.dl() && !guide_.target.empty())
        guidePopupArrow(ui,guide_.target);
    if(inlineGuide && guide_.prompt){
        // The settings popup consumes mouse input. Put the current action
        // above both columns and hide the inaccessible floating guide.
        guide_.embedded=true;
        guide_.cue=guide_.target;
        const auto banner=content.cutTop(heading.h).takeTop(guideHeight).shrink(0,2);
        ui.panel(banner,theme.panelInset,theme.border);
        ui.icon(banner.takeLeft(32).centered(16,16),gui::Icon::Info,theme.accent);
        ui.label(banner.cutLeft(33).takeLeft(102),L("Beginner guide"),theme.accent);
        const auto instruction=banner.cutLeft(142).cutRight(8);
        const auto text=L(guide_.prompt);
        const auto textHeight=ui.wrappedHeight(instruction.w,text,theme.fontSize);
        ui.textWrapped(instruction.cutTop(std::max(0.f,(instruction.h-textHeight)*.5f)),text,theme.textBright,theme.fontSize);
    }
    ui.endPopup();
}

bool AppShell::editRollPitchLinks(RollPitchRange range,Pattern &pattern,std::string_view channel,gui::Rect grid,
                                 std::size_t noteLayer,const std::unordered_set<std::string_view> &linkedNotes,
                                 std::span<const std::size_t> visible,
                                 const std::function<gui::Vec2(const Note &,bool)> &point,
                                 const std::function<std::pair<Note,float>(gui::Vec2)> &draftAt,
                                 std::span<const Marker> snapMarkers,const Note *hit,bool left,bool right,
                                 bool editable,bool followPointer,bool &handleHovered,
                                 std::optional<gui::Rect> linkBox,bool clickLink) {
    if(fjsDraft_)return true;
    const bool manual=manualLinkMode() || hasPitchLinks(pattern);
    if(!manual && !adaptiveMode())return false;
    auto &gui=g();
    auto &draw=gui.dl();
    const auto &theme=gui.theme();
    const auto mouse=gui.mouse();
    const auto probe=left?gui.leftPressPosition():mouse;
    const bool pick=manualLinkMode() && (editable || clickLink) && !gui.popupOpen() && !gui.modalOpen() &&
                    grid.contains(probe) && gui.layerHovered();
    const auto &notes=pattern.notes;
    std::unordered_map<std::string_view,const Note *> byId;
    const auto findNote=[&](std::string_view id)->const Note * {
        if(id.empty())return nullptr;
        // The preview already indexed its snapshot. Check the ID if the
        // user is moving notes, then fall back to a single shared lookup.
        if(adaptiveMode() && adaptive_.input && !adaptive_.dirty && adaptive_.pattern==pattern.id) {
            const auto &positions=adaptive_.input->positions;
            if(const auto pos=positions.find(id);pos!=positions.end() && pos->second<notes.size()) {
                const auto &n=notes[pos->second];
                if(n.id==id && n.channelId==channel)return &n;
            }
        }
        if(byId.empty()) {
            byId.reserve(notes.size());
            for(const auto &note:notes)if(note.channelId==channel)byId.emplace(note.id,&note);
        }
        const auto found=byId.find(id);
        return found==byId.end()?nullptr:found->second;
    };
    if(adaptiveMode())adaptiveDrawing(pattern,channel,grid,visible,point,findNote);
    if(!manual)return false;
    auto &gesture=rollPitchLinkGesture_;
    if(!editable || !manualLinkMode() || !findNote(gesture.source) || gui.focusLost() ||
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
    const bool practice=guide_.linkGestureLesson() && !guide_.observed && manualLinkMode();
    const bool joinPair=practice && guide_.wanted=="roll-port";
    const bool teachCycle=practice && guide_.wanted=="roll-fjs";
    const bool createNote=practice && (guide_.wanted=="roll-create-link" || teachCycle);
    const bool centsPractice=practice && guide_.wanted=="roll-link-cents";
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
    const auto *pending=findNote(gesture.source);
    // Shift locks the draft to horizontal movement, even over another grip.
    const bool horizontalOnly=pending && (gui.shift() || (left && (gui.leftPressMods() & gui::ModShift)));
    const auto *destination=pick && !horizontalOnly?(portNote?portNote:hit):nullptr;
    const bool endLocked=gui.ctrl() || (left && (gui.leftPressMods() & gui::ModCtrl));
    if(!endLocked && pending && destination && destination!=pending){
        const float middle=(point(*destination,false).x+point(*destination,true).x)*.5f;
        gesture.targetTail=portNote==destination?portTail:probe.x>middle;
    }
    const Note *moveTarget=nullptr;
    const PitchLink *moving=nullptr;
    PitchLinkEndpoints moved{};
    if(pending && destination && destination!=pending){
        const auto check=[&](const Note *from,const Note *to,PitchLinkEndpoints ends){
            const auto it=std::ranges::find(to->pitchLinks,from->id,&PitchLink::source);
            if(it==to->pitchLinks.end())return false;
            if(it->endpoints!=ends){
                moving=&*it;
                moveTarget=to;
                moved=ends;
            }
            return true;
        };
        if(!check(pending,destination,{gesture.tail,gesture.targetTail}) && portNote)
            check(destination,pending,{gesture.targetTail,gesture.tail});
    }
    // Use musical positions, including just beyond the viewport, so scrolling
    // doesn't change the route of a connection already on screen.
    std::vector<double> destinations;
    const bool classicPitchLinks_=currentLinkView()==LinkView::Classic;
    if(currentLinkView()==LinkView::Adaptive)for(const auto &n:notes)if(n.channelId==channel)
        for(const auto &link:n.pitchLinks)
            destinations.push_back(n.start.value()+(link.endpoints.targetTail?n.duration.value():0.));
    if(!std::ranges::is_sorted(destinations))std::ranges::sort(destinations);
    struct Route {gui::Vec2 top,bend;bool dense;};
    const auto linkRoute=[&](gui::Vec2 a,gui::Vec2 b,const Note *from=nullptr,const Note *to=nullptr){
        if(classicPitchLinks_){
            const bool shortLink=std::hypot(b.x-a.x,b.y-a.y)<8.f;
            const gui::Vec2 mid{(a.x+b.x)*.5f+(shortLink?14.f:0.f),(a.y+b.y)*.5f-(shortLink?16.f:0.f)};
            return Route{mid,mid,false};
        }
        const auto beat=firstBeat_+(b.x-grid.x)/beatWidth_;
        const auto first=std::ranges::lower_bound(destinations,beat-100.01/beatWidth_);
        const bool forced=currentLinkView()==LinkView::Elbows;
        const bool dense=forced || (destinations.end()-first>=5 && first[4]<=beat+100.01/beatWidth_);
        if(std::hypot(b.x-a.x,b.y-a.y)<8.f){
            const gui::Vec2 tip{a.x+14,a.y-16};
            return Route{tip,tip,false};
        }
        // A level link has no elbow. Keep its full span for labels and hit testing.
        if(!dense || a.y==b.y)return Route{a,a,dense};
        float x=a.x+std::clamp((b.x-a.x)*.25f,-10.f,10.f);
        if(forced){
            // When the last leg would be hidden under the destination (e.g.
            // tail to tail), arrive vertically at the selected grip instead.
            const float inset=to?std::abs(b.x-point(*to,b.x<x).x):0.f;
            if(std::abs(b.x-a.x)<16.f || std::abs(b.x-x)<inset+10.f)x=b.x;
            return Route{{x,a.y},{x,b.y},true};
        }
        // An elbow inside a note would split its name or hide the arrow.
        // Prefer a direct diagonal when the two grips leave no clear lane.
        if(from && to){
            const bool forward=b.x>a.x;
            const float exit=point(*from,forward).x,entry=point(*to,!forward).x;
            const float direction=forward?1.f:-1.f;
            if((exit-x)*direction>4 || (entry-exit)*direction<6 || (entry-x)*direction<3)
                return Route{a,a,false};
            if((x-exit)*direction<1)x=exit+direction;
        }
        return Route{{x,a.y},{x,b.y},true};
    };
    const auto connection=[&](gui::Vec2 a,gui::Vec2 b,gui::Rgba ink,float width,const Route *resolved=nullptr){
        const auto path=resolved?*resolved:linkRoute(a,b);
        if(!path.dense){
            if(a.x!=path.top.x || a.y!=path.top.y)draw.line(a,path.top,ink,width);
            draw.line(path.bend,b,ink,width);
            return;
        }
        const float x=path.top.x;
        if(a.y!=b.y){
            if(a.x!=x)draw.line(a,{x,a.y},ink,width);
            draw.line({x,a.y},{x,b.y},ink,width);
        }
        const float start=a.y==b.y?a.x:x;
        const float left=std::min(start,b.x),right=std::min(grid.right(),std::max(start,b.x));
        // Keep dash phase tied to the notes while clipping long links.
        const float first=left+std::max(0.f,std::floor((grid.x-left)/8.f))*8.f;
        for(float px=first;px<right;px+=8.f)
            draw.line({px,b.y},{std::min(px+5.f,right),b.y},ink,width);
    };
    struct LinkCaption {gui::Rect rect;std::string label;gui::Vec2 pin;gui::Rgba ink;bool marked;};
    std::vector<LinkCaption> captions;
    std::vector<std::vector<gui::Rect>> occupied(std::size_t(std::max(0.f,grid.h)/20)+1);
    const auto band=[&](float y){return std::clamp(int((y-grid.y)/20),0,int(occupied.size())-1);};
    const auto reserve=[&](gui::Rect r){
        for(int i=band(r.y);i<=band(r.bottom());++i)occupied[i].push_back(r);
    };
    if(manualLinkMode() && !classicPitchLinks_)for(auto index:visible){
        const auto &n=notes[index];
        if(n.channelId!=channel)continue;
        const auto pos=point(n,false);
        reserve({pos.x-2,pos.y-9,float(n.duration.value()*beatWidth_)+4,18});
    }
    std::optional<RollArrangementWindow> occurrence;
    MappingView mappings;
    const auto mappingMarker=[&](double local)->const Marker * {
        if(document_.intervalMappings.empty())return nullptr;
        if(!occurrence) {
            const auto beat=playheadBeat();
            const auto *clip=rollArrangementClip(document_,pattern.id,channel,clipSelection_,beat,playing_ && !rollReferenceFocus_);
            occurrence=rollArrangementWindow(clip,beat);
        }
        return mappings.at(document_,pattern.id,channel,local,occurrence->origin+local-occurrence->local);
    };
    // Labels-only markers annotate existing fixed-cent edges as well as
    // the drag preview. Never reinterpret a typed ratio or retune an edge.
    const Marker *captionMarker=nullptr;
    std::shared_ptr<NominalGridCache> captionCache;
    const auto linkCaption=[&](const PitchLink &edge,const Note &from,const Note &to) {
        const bool arrows=currentLabelArrows();
        if(!edge.nominal && edge.interval.factors.empty()) {
            const auto *mark=mappingMarker(to.start.value());
            if(mark && mark->mapping.get().use==MappingUse::Labels && mark->mapping.get().snap.autoLabel) {
                if(captionMarker!=mark) {
                    captionMarker=mark;
                    captionCache=markerCandidates(mark)?nominalGridCache_:nullptr;
                }
                if(captionCache) {
                    const double ref=document_.referenceHz;
                    const auto origin=hzToCents(from.pitch.hz(ref),ref);
                    auto label=captionCache->fixedLinkLabel(origin,origin+edge.interval.cents,arrows);
                    if(!label.empty())return label;
                }
            }
        }
        const bool expand=pattern.fjs.enabled && pattern.fjs.expandExpressions;
        if(expand && fjsUi_)return fjsUi_->expandedLabel(edge,arrows);
        return nominalLabel(edge,arrows,expand);
    };
    // Resolve collisions before clipping, so entering the viewport cannot
    // move a label to the opposite side of its leader.
    const auto layout=grid.grow(128.f);
    draw.pushClip(grid);
    const auto lineLayer=draw.mark();
    for(const auto &note:notes) {
        if(note.channelId!=channel)continue;
        for(const auto &link:note.pitchLinks) {
            const auto *source=findNote(link.source);
            if(!source)continue;
            const auto ends=&link==moving?moved:link.endpoints;
            const auto a=grip(*source,ends.sourceTail),b=grip(note,ends.targetTail);
            const bool clipped=std::max(a.x,b.x)<layout.x || std::min(a.x,b.x)>layout.right() ||
                std::max(a.y,b.y)<grid.y-18.f || std::min(a.y,b.y)>grid.bottom()+18.f;
            if(clipped && !linkBox)continue;
            const auto path=linkRoute(a,b,source,&note);
            const auto [top,bend,dense]=path;
            if(manualLinkMode() && linkBox && (rollLinkCrosses(*linkBox,a,top) || rollLinkCrosses(*linkBox,top,bend) ||
                           rollLinkCrosses(*linkBox,bend,b)))
                rollLinks_.selected[note.id].insert(source->id);
            if(clipped)continue;
            // Only the canvas describes the target relative to the spelling
            // origin. The editor and edge picker still identify the actual link.
            std::string label;
            if(manualLinkMode()){
                if(pattern.fjs.enabled && fjsUi_ && fjsUi_->index) {
                    const auto *pitch=fjsUi_->index->find(note.id);
                    if(const auto *root=pitch?findNote(pitch->origin):nullptr)
                        label=fjsUi_->originLabel(note,link,*root,document_.referenceHz,currentLabelArrows(),pattern.fjs.expandExpressions);
                }
                if(label.empty())label=linkCaption(link,*source,note);
            }
            const float w=gui.font().measure(label,theme.smallFont)+8;
            float centerX=(bend.x+b.x)*.5f;
            if(a.y==b.y && top.x==a.x){
                const auto sourceStart=point(*source,false).x,sourceEnd=point(*source,true).x;
                const auto start=point(note,false).x,end=point(note,true).x;
                if(sourceEnd<=start)centerX=(sourceEnd+start)*.5f;
                else if(end<=sourceStart)centerX=(end+sourceStart)*.5f;
            }
            const float midX=centerX-w*.5f,midY=(a.y+b.y-17)*.5f;
            gui::Vec2 pin{};
            gui::Rect caption{};
            const auto place=[&](float x,float y,gui::Vec2 at){
                if(caption.w || !manualLinkMode())return;
                gui::Rect r{x,y,w,17};
                if(!layout.overlaps(r))return;
                for(int i=band(y);i<=band(r.bottom());++i)
                    for(const auto &other:occupied[i])if(other.overlaps(r))return;
                caption=r;pin=at;
            };
            const gui::Vec2 mid{midX+w*.5f,dense?b.y:midY+8.5f};
            if(classicPitchLinks_ && manualLinkMode()){
                caption={bend.x+4,bend.y-18,w+2,17};
                pin={caption.cx(),caption.cy()};
            }
            if(std::abs(b.x-bend.x)>w+18)place(midX,mid.y-8.5f,mid);
            if(a.y==b.y){
                place(midX,mid.y-28,mid);
                place(midX,mid.y+11,mid);
            }
            for(float f:{.5f,.3f,.7f}){
                const gui::Vec2 p{dense?bend.x:std::lerp(a.x,b.x,f),std::lerp(a.y,b.y,f)};
                place(p.x+5,p.y-8.5f,p);place(p.x-w-5,p.y-8.5f,p);
            }
            place(midX,mid.y-28,mid);place(midX,mid.y+11,mid);
            const float distance=caption.contains(mouse)?-1.f:
                std::min({segmentDistance(mouse,a,top),segmentDistance(mouse,top,bend),segmentDistance(mouse,bend,b)});
            const bool hover=pick && !hit && !portNote && distance<6.f;
            if(hover && distance<closest) {
                closest=distance;
                edgeTarget=&note;
                edgeHit=&link;
            }
            const bool editing=editorOpen && savedEditor.source==source->id && savedEditor.target==note.id;
            if(manualLinkMode() && linkBox && caption.w && caption.overlaps(*linkBox))
                rollLinks_.selected[note.id].insert(source->id);
            const bool marked=manualLinkMode() && rollLinks_.contains(source->id,note.id);
            const bool selected=marked || selected_==note.id || selected_==source->id;
            const auto rgb=editing?appearanceColor(savedEditor.arrowColor):link.arrowColor;
            const auto color=editing && !savedEditor.error.empty()?theme.red:
                rgb?gui::Rgba{0xff000000u|*rgb}:hover || editing || &link==moving?theme.accent:normalInk;
            const auto ink=gui::withAlpha(color,hover || editing || selected?1.f:manualLinkMode()?.84f:.58f);
            if(marked)connection(a,b,theme.textBright,4.f,&path);
            connection(a,b,ink,hover || editing?2.5f:1.5f,&path);
            if(!manualLinkMode())draw.circle(a,2.f,ink);
            const auto from=std::abs(b.x-bend.x)<8.f?top:bend;
            const float lastLength=std::hypot(b.x-from.x,b.y-from.y);
            if(manualLinkMode() && lastLength>0.f) {
                const float ux=(b.x-from.x)/lastLength,uy=(b.y-from.y)/lastLength;
                // Stop at the outside edge of the key, not at the centre of
                // the inset grip. The stroke itself runs underneath the key.
                const float dx=std::abs(b.x-point(note,ux<0).x);
                const float dy=std::clamp(grid.h/(highMidi_-lowMidi_)*.45f,4.f,10.f);
                const float edge=std::min(dx/std::max(.0001f,std::abs(ux)),dy/std::max(.0001f,std::abs(uy)));
                const float clearance=classicPitchLinks_?radius(note)+2.f:std::max(radius(note)+2.f,edge+1.f);
                const float size=classicPitchLinks_?std::min(8.f,lastLength):std::min(7.f,lastLength-clearance);
                if(lastLength>clearance+2.f) {
                    const gui::Vec2 tip{b.x-ux*clearance,b.y-uy*clearance};
                    const gui::Vec2 base{tip.x-ux*size,tip.y-uy*size};
                    draw.triangle(tip,{base.x-uy*3.5f,base.y+ux*3.5f},{base.x+uy*3.5f,base.y-ux*3.5f},ink);
                }
            }
            if(manualLinkMode()) {
                if(!caption.w && (hover || marked || editing)){
                    pin=mid;
                    caption={std::clamp(midX,grid.x,std::max(grid.x,grid.right()-w)),mid.y-20,w,17};
                }
                if(caption.w){
                    reserve(caption);
                    if(!grid.overlaps(caption))continue;
                    captions.push_back({caption,label,pin,ink,marked || hover || editing});
                }
            }
        }
    }
    for(const auto &c:captions){
        if(!c.rect.contains(c.pin))
            draw.line(c.pin,{std::clamp(c.pin.x,c.rect.x,c.rect.right()),std::clamp(c.pin.y,c.rect.y,c.rect.bottom())},c.ink,1.5f);
    }
    if(!classicPitchLinks_)draw.moveTailBefore(lineLayer,noteLayer);
    for(const auto &c:captions){
        draw.fill(c.rect,gui::withAlpha(theme.panelDark,.96f));
        if(c.marked)draw.stroke(c.rect,c.ink);
        draw.textIn(gui.font(),c.rect,c.label,c.marked?theme.textBright:gui::mix(theme.textBright,c.ink,.32f),
                    theme.smallFont,gui::Align::Center);
    }
    if(edgeHit) {
        gui.hint(L("Ctrl selects notes. Ctrl+Alt selects links. Click to toggle or drag to select a group."));
        if(clickLink)rollLinks_.click(edgeHit->source,edgeTarget->id);
    }
    const auto &options=linkSnap_.settings;
    const bool dynamicLinks=options.offerComma && !options.off;
    const bool offerPaths=dynamicLinks && !gui.alt();
    if(!dynamicLinks || (!pending && !editorOpen)) {
        if(linkAnalysis_.current.input.snapshot)linkAnalysis_={};
        // A future from a cancelled gesture may still be finishing. Destroy
        // only a ready future here, never join the worker on a mouse event.
        if(linkAnalysisTask_.valid()) {
            if(linkAnalysisTask_.wait_for(std::chrono::seconds(0))==std::future_status::ready)linkAnalysisTask_={};
            else gui.requestRedraw();
        }
    }
    const auto indexOf=[&](const Note *note)->std::optional<std::size_t>{
        if(!note)return {};
        return std::size_t(note-notes.data());
    };
    std::optional<std::pair<Note,float>> cursorCell;
    bool snappedToCandidate=false;
    std::string snapWarning;
    std::optional<PitchLinkInterval> suggestion;
    const auto snapAt=[&](double sourceHz,double desiredHz,double targetBeat,
                          std::optional<LinkMarkerGrid> &axis){
        const double reference=document_.referenceHz;
        const bool byPeriod=options.reduction=="period" && !linkSnap_.unprojected.empty();
        const auto *active=(options.markers || byPeriod) && !options.only && !options.off && !gui.alt() ?
            rollPitchSnapMarkerAt(snapMarkers,targetBeat):nullptr;
        if(byPeriod && !gui.alt()){
            const auto *grid=active && active->scaleGrid?&*active->scaleGrid:patternTuningGrid(document_,pattern);
            selectLinkPeriod(linkSnap_,grid?grid->scale:document_.tuning);
            if(linkSnap_.missingPeriod)snapWarning=L("No period on this non-repeating grid.");
        }
        if(active && active->scaleGrid){
            if(!axis || axis->grid!=*active->scaleGrid || axis->reference!=reference){
                axis.emplace(document_,*active->scaleGrid);
                gesture.previous.reset();
            }
        }else if(axis){
            axis.reset();
            gesture.previous.reset();
        }
        const auto &prior=gesture.cycledInterval?gesture.cycleAnchor:gesture.previous;
        auto result=snapLink(linkSnap_,sourceHz,desiredHz,axis?&*axis:nullptr,
                        gui.alt(),gesture.previousSnapped && prior?&*prior:nullptr,recentLinks_);
        if(!options.off && !options.only && !gui.alt() && linkSnap_.choices.empty() && !options.cents &&
           !options.markers && snapWarning.empty() && (!options.recentEnabled || recentLinks_.empty()))
            snapWarning=options.recentEnabled?L("No recent intervals."):L("No candidates match these limits.");
        if(result.missingMarker)snapWarning=L("No active scale marker at the target beat.");
        return result;
    };
    const Marker *dropMarker=nullptr;
    std::optional<NominalSnapResult> gridDrop;
    bool invalidGrid=false;
    std::string nominalHint;
    const auto gridSnap=[&](double sourceHz,double desired,double beat) {
        dropMarker=mappingMarker(beat);
        const bool strict=dropMarker && dropMarker->mapping.get().use==MappingUse::Links && dropMarker->mapping.get().snap.gridOnly;
        if(gui.alt()) {
            if(strict)nominalHint=L("Grid bypassed");
            gesture.gridTarget.reset();return false;
        }
        if(!strict) {
            if(!dropMarker && !gesture.gridMarker.empty()) {
                invalidGrid=true;nominalHint=L("No active scale marker at the target beat.");
            } else if(!gesture.gridMarker.empty()) {
                gesture.gridMarker.clear();gesture.gridTarget.reset();gesture.previous.reset();
            }
            return false;
        }
        if(gesture.gridMarker!=dropMarker->id) {
            gesture.gridMarker=dropMarker->id;gesture.gridTarget.reset();gesture.previousSnapped=false;
        }
        const double ref=document_.referenceHz;
        const auto source=hzToCents(sourceHz,ref);
        const auto pointer=hzToCents(desired,ref);
        const auto *cache=markerCandidates(dropMarker);
        if(cache)gridDrop=cache->nearest(source,pointer,linkSnap_.distance,linkSnap_.hysteresis,gesture.gridTarget);
        invalidGrid=!gridDrop || !gridDrop->snapped;
        if(invalidGrid) {
            nominalHint=!cache && nominalGridCache_ && !nominalGridCache_->error.empty()?nominalGridCache_->error:L("No eligible marker degree.");
            suggestion=PitchLinkInterval{{},pointer-source};
            gesture.gridTarget.reset();return true;
        }
        nominalHint=nominal_ui::spellingSuggestion(*gridDrop,cache->mapping().divisions,language_);
        suggestion=PitchLinkInterval{{},gridDrop->delta};
        gesture.gridTarget=gridDrop->target;snappedToCandidate=true;
        gesture.previous=suggestion;gesture.previousSnapped=true;gesture.previousWarning.clear();
        return true;
    };
    // Keep previewing across the ruler, keys and control lane. The drop
    // still requires a real hit inside the grid.
    std::optional<gui::Rect> pulseDraft;
    const LinkCompensation *dropAlternative=nullptr;
    const LinkCompensations *alternatives=nullptr;
    double desiredHz=0;
    // Free pitch and custom-only links keep the ordinary snap semantics.
    // A spelling must never replace an explicitly requested cents interval.
    const bool fjsPicker=pattern.fjs.enabled && !gui.alt() && (horizontalOnly || (!options.off && !options.only));
    const bool canCycle=pending && !moving && !destination && !horizontalOnly && pick &&
                        gui.isWindowFront("roll") && !gui.textEntryActive();
    int presses=0;
    if(canCycle && !gui.ctrl() && !gui.alt()) {
        while(gui.key(gui::Key::Tab,gui::ModNone,false))++presses;
        if(gui.keyHeld(gui::Key::Tab)) {
            // Ignore OS repeat speed. Advance at most one held step per frame.
            constexpr double delay=.48, ramp=1.6, slow=.16, fast=.065;
            if(presses) {
                gesture.tabPressedAt=gui.time();
                gesture.tabRepeatAt=gui.time()+delay;
            } else if(gesture.tabRepeatAt>0. && gui.time()>=gesture.tabRepeatAt) {
                const auto progress=std::clamp((gui.time()-gesture.tabPressedAt-delay)/ramp,0.,1.);
                gesture.tabRepeatAt=gui.time()+std::lerp(slow,fast,progress);
                presses=1;
            }
            if(gesture.tabRepeatAt>gui.time())gui.requestRedraw(gesture.tabRepeatAt-gui.time());
        } else gesture.tabRepeatAt=0.;
    } else gesture.tabRepeatAt=0.;
    std::optional<FjsName> directName;
    bool directReady=false;
    bool validTone=true;
    std::string tabHint;
    const bool heldAtSource=gesture.press && gui.down(0) && destination==pending;
    if(!moving && pending && (pick || followPointer) && (destination!=pending || heldAtSource)) {
        const gui::Vec2 at{std::clamp(probe.x,grid.x,grid.right()),std::clamp(probe.y,grid.y,grid.bottom())};
        cursorCell=draftAt(at);
        auto &cursorNote=cursorCell->first;
        const double reference=document_.referenceHz;
        const double sourceHz=pending->pitch.hz(reference);
        desiredHz=destination?destination->pitch.hz(reference):cursorNote.pitch.hz(reference);
        const double targetBeat=destination?destination->start.value():cursorNote.start.value();
        std::optional<PitchLinkInterval> markerGoal;
        const auto heldHz=horizontalOnly && gesture.previous?pitchLinkedFrequency(sourceHz,*gesture.previous):desiredHz;
        const bool fjsDrop=fjsPicker &&
            (!destination || std::ranges::find(destination->pitchLinks,pending->id,&PitchLink::source)==destination->pitchLinks.end());
        const bool strict=!fjsDrop && gridSnap(sourceHz,heldHz,targetBeat);
        bool markerHit=horizontalOnly && gesture.previousMarker;
        if(fjsDrop && horizontalOnly) {
            // Shift repeats the source, even after hovering over a different
            // key. A tempered key number cannot recover its FJS modifiers.
            desiredHz=sourceHz;
            suggestion=PitchLinkInterval{{{1,1}}};
            auto name=fjsKeyName(fjsKey(sourceHz,reference),flatNames_);
            if(fjsUi_ && fjsUi_->index) {
                if(const auto *source=fjsUi_->index->find(pending->id);source && source->spelling)
                    name=*source->spelling;
            } else if(pending->fjsOrigin)name=*pending->fjsOrigin.name;
            nominalHint=displayFjsName(gui.font(),name);
        } else if(fjsDrop) {
            desiredHz=heldHz;
            const int key=fjsKey(desiredHz,reference);
            const auto hz=destination?desiredHz:reference*std::exp2((key-69)/12.);
            suggestion=PitchLinkInterval{.cents=hzToCents(hz,sourceHz)};
            nominalHint=displayFjsName(gui.font(),fjsKeyName(key,flatNames_));
            if(canCycle) {
                cycleFjs(pattern,*pending,cursorNote,presses);
                validTone=false;
                if(const auto &draft=gesture.tabDraft;draft && draft->selected) {
                    nominalHint=displayFjsName(gui.font(),*draft->selected);
                    const auto count=draft->spellings.size()*(1+2*draft->corrections.size());
                    if(draft->candidate && draft->error.empty()) {
                        suggestion=PitchLinkInterval{.cents=hzToCents(draft->candidate->targetHz,sourceHz)};
                        validTone=true;
                        if(gesture.direct) {
                            directName=draft->selected;
                            directReady=draft->routes.size()<=1;
                        }
                    }
                    if(gesture.direct) {
                        tabHint=std::to_string(gesture.tabIndex+1)+"/"+std::to_string(count);
                        if(teachCycle)guide_.armed=true;
                        if(!directReady)tabHint=std::string(L("Review on drop"))+"  "+tabHint;
                    } else tabHint=L("Tab to cycle");
                } else tabHint=L("Tab to cycle");
            }
            if(destination && fjsUi_ && fjsUi_->index) {
                if(const auto *target=fjsUi_->index->find(destination->id);target && target->spelling)
                    nominalHint=displayFjsName(gui.font(),*target->spelling);
            }
            if(!heldAtSource) {
                gesture.previous=suggestion;
                gesture.previousMarker=gesture.previousSnapped=false;
                gesture.previousWarning.clear();
            }
        } else if(!strict && horizontalOnly) {
            if(gesture.previous)suggestion=gesture.previous;
            else suggestion=PitchLinkInterval{{{1,1}}};
            snappedToCandidate=gesture.previousSnapped;
            snapWarning=gesture.previousWarning;
        } else if(!strict) {
            auto snapped=snapAt(sourceHz,desiredHz,targetBeat,gesture.marker);
            // Keep ordinary cycling local to this snap. A new location
            // always resumes the normal nearest-candidate search.
            if(!canCycle || !snapped.snapped || gesture.cycleBeat!=targetBeat ||
               gesture.cycleAnchor!=snapped.interval || (gesture.cycledInterval && linkSnap_.distance>0. &&
               std::abs(gesture.cycledInterval->cents-hzToCents(desiredHz,sourceHz))>linkSnap_.distance))
                gesture.cycledInterval.reset();
            if(canCycle && snapped.snapped && presses) {
                const double centre=pitchLinkCents(snapped.interval);
                const double pointer=hzToCents(desiredHz,sourceHz);
                auto choices=linkPreview(linkSnap_,sourceHz,gesture.marker?&*gesture.marker:nullptr,recentLinks_,centre);
                std::erase_if(choices,[&](const auto &choice) {
                    return std::abs(choice.cents-centre)>50. ||
                        (linkSnap_.distance>0. && std::abs(choice.cents-pointer)>linkSnap_.distance) ||
                        !range.contains(pitchLinkedFrequency(sourceHz,choice.interval));
                });
                if(!choices.empty()) {
                    const auto current=gesture.cycledInterval?gesture.cycledInterval->cents:centre;
                    const auto next=std::ranges::upper_bound(choices,current+1.e-8,{},&LinkCandidate::cents);
                    gesture.cycledInterval=choices[(next-choices.begin()+presses-1)%choices.size()];
                    gesture.cycleBeat=targetBeat;
                    gesture.cycleAnchor=snapped.interval;
                }
            }
            if(gesture.cycledInterval) {
                snapped.interval=gesture.cycledInterval->interval;
                snapped.sources=gesture.cycledInterval->sources;
            }
            markerGoal=std::move(snapped.markerTarget);
            snappedToCandidate=snapped.snapped;
            markerHit=(snapped.sources&LinkScaleMarker) &&
                (snapped.sources==LinkScaleMarker || snapped.interval.factors.empty());
            if(snapped.snapped && !snapped.sources && gesture.previousSnapped)markerHit=gesture.previousMarker;
            suggestion=std::move(snapped.interval);
            if(!heldAtSource) {
                gesture.previous=suggestion;
                gesture.previousSnapped=snappedToCandidate;
                gesture.previousMarker=markerHit;
                gesture.previousWarning=snapWarning;
            }
        }
        const double suggestedHz=pitchLinkedFrequency(sourceHz,*suggestion);
        if(!fjsDrop && !strict && !gui.alt() && !invalidGrid && dropMarker && dropMarker->mapping.get().active() &&
           dropMarker->mapping.get().snap.autoLabel) {
            const auto targetCents=hzToCents(suggestedHz,reference);
            if(const auto *cache=markerCandidates(dropMarker);cache && cache->grid().contains(targetCents)) {
                auto identified=cache->identify(hzToCents(sourceHz,reference),targetCents);
                if(!identified.choices.empty()) {
                    nominalHint=nominal_ui::spellingSuggestion(identified,cache->mapping().divisions,language_);
                    // A regular marker snap used to preview the ratio here but
                    // discard it before both direct commit and editor creation.
                    if(markerHit && snappedToCandidate && options.markers && !options.off && !options.only &&
                       dropMarker->mapping.get().use==MappingUse::Links)
                        gridDrop=std::move(identified);
                }
            }
        }
        if(horizontalOnly && !strict && !fjsDrop) {
            desiredHz=suggestedHz;
            if(offerPaths && options.markers)
                markerGoal=snapAt(sourceHz,desiredHz,targetBeat,gesture.marker).markerTarget;
        }
        if(!fjsDrop && !strict && offerPaths && !heldAtSource && (destination || markerGoal || gesture.linked || !linkReference_.empty())) {
            alternatives=&analyzeLink(pattern,*indexOf(pending),indexOf(destination),*suggestion,markerGoal,{},rollPitchSnapMarkerAt(snapMarkers,targetBeat));
        }
        const bool outside=invalidGrid || !range.contains(suggestedHz);
        if(pick && gui.isWindowFront("roll") && !gui.textEntryActive() && !heldAtSource &&
           !outside && validTone && !gui.focusLost()) {
            gesture.previewVisible=true;
            if((presses || gesture.previewHz!=suggestedHz) && (!keyboardId_ || keyboardId_==linkPreviewId_)) {
                gesture.previewHz=suggestedHz;
                if(device_ || headlessAudio_) {
                    // Bound mouse glissandi without dropping the final target.
                    // Explicit Tab steps always get their own attack.
                    const bool plugin=channelIndex_<document_.channels.size() &&
                                      isPluginKind(document_.channels[channelIndex_].kind);
                    if(plugin && !presses && linkPreviewId_ && gui.time()<nextLinkAttack_) {
                        gesture.previewHz=keyboardHz_;
                        gui.requestRedraw(nextLinkAttack_-gui.time());
                    } else {
                        keyboardOn(suggestedHz,pending->velocity>0.?pending->velocity:.75,true);
                        linkPreviewId_=keyboardId_;
                        linkPreviewUntil_=0.;
                        // A direct synth renders its release tails inside the
                        // device deadline. Leave more room there, and ease
                        // back to the held-Tab cadence under callback pressure.
                        const auto *output=keyboardMain_?device_.get():auditionDevice_.get();
                        const double load=output?output->callbackLoadPercent():0.;
                        const double gap=isolatePlugins_?.032:.050;
                        nextLinkAttack_=gui.time()+std::lerp(gap,.065,std::clamp((load-6.)/16.,0.,1.));
                    }
                }
            }
        }
        // Pin only the preview. The exact interval remains the input to the editor and commit.
        cursorNote.pitch.value=std::clamp(suggestedHz,range.low,range.high);
        if(!destination && !endLocked){
            // The draft starts at the snapped pointer, so the pointer itself
            // cannot cross its midpoint. Compare the actual musical endpoints,
            // not their inset grip pixels, including exact half overlap.
            const double sourceBeat=pending->start.value()+(gesture.tail?pending->duration.value():0.);
            const double middle=cursorNote.start.value()+cursorNote.duration.value()*.5;
            gesture.targetTail=sourceBeat>=middle;
        }
        const auto end=grip(destination?*destination:cursorNote,heldAtSource?gesture.tail:gesture.targetTail);
        connection(grip(*pending,gesture.tail),end,gui::withAlpha(outside?theme.red:theme.accent,.83f),1.5f);
        const auto cell=point(cursorNote,false);
        const float y=destination?end.y:cell.y;
        const float half=std::clamp(grid.h/std::max(1.f,highMidi_-lowMidi_)*.47f,4.f,10.f);
        const gui::Rect tile{destination?end.x:cell.x,y-half,cursorCell->second,half*2.f};
        const auto gray=theme.dark?gui::rgba(196,196,196):gui::rgba(91,91,91);
        if(horizontalOnly)drawDraftOutline(draw,tile,grid,theme.accent);
        else if(!destination && grid.overlaps(tile)) {
            draw.fill(tile,gui::withAlpha(gray,.24f));
            draw.stroke(tile,gui::withAlpha(gray,.72f));
        }
        if(!destination)draw.circle(end,2.6f,outside?theme.red:theme.accent);
        // A snapped beat or pitch may already be beyond the last visible
        // cell. Pin the readout, leaving the actual target coordinates intact.
        const auto label=nominalHint.empty()?pitchLinkLabel(*suggestion,currentLabelArrows()):nominalHint;
        const float nameWidth=gui.font().measure(label,theme.smallFont)+10.f;
        const float width=std::min(nameWidth+(tabHint.empty()?0.f:gui.font().measure(tabHint,theme.smallFont)+10.f),grid.w);
        const float captionY=tile.y-18.f>=grid.y?tile.y-18.f:tile.bottom()+2.f;
        const gui::Rect caption{std::clamp(tile.x,grid.x,std::max(grid.x,grid.right()-width)),
                                std::clamp(captionY,grid.y,std::max(grid.y,grid.bottom()-16.f)),width,16.f};
        if(!tabHint.empty() && width>nameWidth) {
            draw.fill(caption,gui::withAlpha(theme.panelDark,.96f));
            draw.textIn(gui.font(),caption.takeLeft(nameWidth),label,theme.textBright,theme.smallFont,gui::Align::Center);
            const auto counter=caption.cutLeft(nameWidth);
            draw.circle({counter.x,counter.cy()},1.f,theme.textDim);
            draw.textIn(gui.font(),counter,tabHint,gesture.direct?theme.accent:theme.textDim,theme.smallFont,gui::Align::Center);
            if(directReady)draw.stroke(tile,theme.accent);
        } else {
            draw.roundFill(caption,2.f,gui::withAlpha(theme.panelDark,.94f));
            draw.text(gui.font(),caption.x+5.f,caption.y+2.f,label,invalidGrid?theme.red:theme.textBright,theme.smallFont,caption.w-10.f);
        }
        if(alternatives && (!alternatives->choices.empty() || alternatives->conflict)) {
            if(!destination && !alternatives->choices.empty()) {
                pulseDraft=tile;
                const auto &choice=alternatives->choices.front();
                const double corrected=pitchLinkedFrequency(sourceHz,choice.product);
                if(range.contains(corrected)) {
                    auto alternative=cursorNote;
                    alternative.pitch.value=corrected;
                    const float lineY=point(alternative,false).y;
                    const bool closer=!horizontalOnly && std::abs(probe.y-lineY)+.5f<std::abs(probe.y-y);
                    // Keep both destinations visible even at a fraction of a row.
                    const auto tint=closer?theme.green:theme.accent;
                    draw.line({tile.x,lineY},{tile.right(),lineY},tint,closer?2.f:1.f);
                    if(closer) {
                        // Merely releasing a normally snapped link keeps its
                        // original ratio. Only an explicit hit on the extra line
                        // preselects it, and Apply is still required.
                        if(std::abs(probe.y-lineY)<=2.f && std::abs(lineY-y)>=4.f)
                            dropAlternative=&choice;
                        pulseDraft->y=lineY-half;
                        drawDraftOutline(draw,*pulseDraft,grid,tint);
                    }
                }
            }
            // Keep the regular snap on the pointer. The second route is read-only
            // until the user explicitly selects it in the editor.
            const auto widthHint=std::min(394.f,grid.w-12.f);
            const auto height=alternatives->choices.empty()?29.f:74.f;
            const gui::Rect card{probe.x>grid.cx()?grid.x+6.f:grid.right()-widthHint-6.f,
                                 probe.y>grid.cy()?grid.y+6.f:grid.bottom()-height-6.f,widthHint,height};
            if(widthHint>0 && card.h<grid.h) {
                draw.fill(card,gui::withAlpha(theme.panelDark,.97f));
                draw.stroke(card,theme.accent);
                const auto info=card.shrink(9,4);
                if(alternatives->choices.empty())
                    draw.textIn(gui.font(),info,L("The original interval conflicts with an existing path."),theme.red,theme.smallFont);
                else {
                    const auto &item=alternatives->choices.front();
                    draw.textIn(gui.font(),info.takeTop(22),commaEquation(*suggestion,item),theme.textBright,theme.fontSize);
                    draw.textIn(gui.font(),info.cutTop(22).takeTop(21),commaDetails(item,language_),theme.accent,theme.smallFont);
                    draw.textIn(gui.font(),info.takeBottom(21),commaBasis(item,language_),theme.textDim,theme.smallFont);
                }
            }
        }
        if(outside)gui.tooltip(L("Pitch outside the piano roll. Choose a smaller interval."));
        else if(!pulseDraft && !snapWarning.empty())gui.tooltip(snapWarning);
        else if(directReady)gui.hint(L("Direct drop"));
        else gui.hint(L("Hold Shift to lock pitch. Choose a note or click empty space to add a linked note."));
    }
    if(offerPaths && linkAnalysis_.flashAt>=0.) {
        constexpr double duration=.42;
        const double phase=(gui.time()-linkAnalysis_.flashAt)/duration;
        if(phase>=0 && phase<1.) {
            const float scale=float(4.*phase*(1.-phase));
            const float half=std::clamp(grid.h/std::max(1.f,highMidi_-lowMidi_)*.47f,4.f,10.f);
            if(pulseDraft)draw.stroke(pulseDraft->grow(4.f*scale),gui::withAlpha(theme.textBright,scale));
            for(const auto i:visible)if(i<linkAnalysis_.lit.size() && linkAnalysis_.lit[i]) {
                const auto &n=notes[i];
                if(n.channelId!=channel)continue;
                const auto a=point(n,false),b=point(n,true);
                const gui::Rect body{a.x,a.y-half,std::max(3.f,b.x-a.x-1.f),2.f*half};
                const auto glow=body.grow(4.f*scale);
                draw.fill(glow,gui::withAlpha(theme.accent,.30f*scale));
                draw.stroke(glow,gui::withAlpha(theme.textBright,scale));
            }
            gui.requestRedraw();
        }
    }
    if(manualLinkMode())for(const auto index:visible) {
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
    if(practice && !gui.popupOpen() && !gui.modalOpen() && gui.isWindowFront("roll")){
        // Use the same endpoints as hit testing, including zoomed and very short notes.
        // A second note must be outside the existing graph. Bach's opening chord
        // is already connected and cannot be used as a blank practice pair.
        const auto available=grid.shrink(6);
        const auto mark=[&](gui::Vec2 at){
            guideMark(guide_.wanted,{at.x-5,at.y-5,10,10});
        };
        if(!joinPair && !createNote) {
            for(const auto index:visible){
                const auto &note=notes[index];
                if(note.channelId!=channel || note.pitchLinks.empty())continue;
                const auto &link=note.pitchLinks.front();
                if(guide_.wanted=="roll-linked" && linkInput(link.interval)=="5/4")continue;
                const auto at=grip(note,link.endpoints.targetTail);
                if(!available.contains(at))continue;
                mark(at);
                guide_.prompt="Double-click this connected dot to open the interval editor.";
                break;
            }
        }else{
            const Note *first=pending;
            std::optional<gui::Vec2> goal;
            for(const auto index:visible){
                const auto &note=notes[index];
                if(note.channelId!=channel || &note==first || (joinPair && linkedNotes.contains(note.id)))continue;
                if(!first && available.contains(grip(note,true)))first=&note;
                else if(first && available.contains(grip(note,false))){
                    goal=grip(note,false);
                    break;
                }
                if(first && createNote)break;
            }
            if(first){
                const auto from=grip(*first,pending?gesture.tail:true);
                if(createNote){
                    goal.reset();
                    // Keep the drop clear of both the note bodies and the 7 px port hit area.
                    for(float offset:{-52.f,52.f,-88.f,88.f,-27.f,27.f}){
                        const gui::Vec2 test{from.x,from.y+offset};
                        if(!available.contains(test))continue;
                        const bool occupied=std::ranges::any_of(visible,[&](std::size_t i){
                            const auto &note=notes[i];
                            const auto at=point(note,false);
                            return note.channelId==channel && std::abs(at.y-test.y)<16 &&
                                   test.x>=at.x-9 && test.x<=point(note,true).x+9;
                        });
                        if(!occupied){goal=test;break;}
                    }
                }
                if(goal && available.contains(from)){
                    mark(pending?*goal:from);
                    guide_.avoid=gui::Rect{std::min(from.x,goal->x),std::min(from.y,goal->y),
                                          std::abs(from.x-goal->x),std::abs(from.y-goal->y)}.grow(14);
                    guide_.prompt=pending?
                        (gui.down()?"Keep holding the left button. Move to the outlined circle and release there. Esc cancels.":
                                    "You picked the first dot. Click the highlighted destination once. Esc cancels."):
                        (joinPair?"Hold the left button on the boxed dot. Drag to the circled dot and release.":
                                  "Drag this dot to the empty circle. The outline previews the new note before you release.");
                    if(teachCycle) {
                        if(!pattern.fjs.enabled || options.off || options.only)
                            guide_.prompt="Return to the previous step. Enable FJS, turn off free pitch and choose Append intervals.";
                        else if(gesture.direct)
                            guide_.prompt="Tap Tab to advance. Hold it to speed up, then release Tab to stop. Press Esc to try manual entry.";
                        else if(!guide_.armed)
                            guide_.prompt=pending?"Move to the circle without placing the note. Press Tab once to see the first spelling and its number.":
                                "Click the dot once. Move to the circle without clicking again.";
                        else guide_.prompt="Drag the dot to the empty circle and release without Tab to open the spelling picker.";
                    }
                    if(!pending){
                        const auto u=std::clamp(float(std::fmod(gui.time(),1.7)/1.25),0.f,1.f);
                        const auto ink=gui::rgba(255,223,153);
                        draw.ring(*goal,8.f,ink,1.5f);
                        draw.circle({std::lerp(from.x,goal->x,u),std::lerp(from.y,goal->y,u)},3.f,ink);
                    }
                }
            }
        }
        guide_.needsLinkExample=!guide_.layer && !pending;
    }
    if(editorOpen && !savedEditor.error.empty()) {
        const auto *from=findNote(savedEditor.source),*to=findNote(savedEditor.target);
        if(from && to)connection(grip(*from,savedEditor.endpoints.sourceTail),grip(*to,savedEditor.endpoints.targetTail),
                               gui::withAlpha(theme.red,.84f),2.f);
    }
    draw.popClip();

    const auto existingEdge=[&](const Note &target,std::string_view source)->const PitchLink * {
        const auto found=std::ranges::find(target.pitchLinks,source,&PitchLink::source);
        return found==target.pitchLinks.end()?nullptr:&*found;
    };
    // Keep the interval underlying each generated field until the user edits
    // it. Switching through cents must not discard exact factors or offsets.
    const auto showInterval=[](PitchLinkEditor &editor,int kind,std::optional<PitchLinkInterval> interval) {
        editor.original=std::move(interval);
        editor.kind=editor.initialKind=kind;
        editor.initialDirection=editor.original && descending(*editor.original);
        editor.value=editor.initialValue=editor.original?intervalFieldText(*editor.original,kind):std::string{};
    };
    const auto startEditor=[&](const Note &target,const Note &source,PitchLinkEndpoints endpoints,
                               bool newNote,const PitchLinkInterval &suggested) {
        auto &editor=rollPitchLinkEditor_;
        editor={.source=source.id,.target=target.id,.endpoints=endpoints};
        if(newNote)editor.draft=target;
        editor.bypass=gui.alt();
        editor.desiredHz=desiredHz>0?desiredHz:target.pitch.hz(document_.referenceHz);
        const auto *edge=newNote?nullptr:existingEdge(target,source.id);
        auto interval=edge?edge->interval:suggested;
        auto &edit=*(editor.nominal=std::make_shared<NominalLinkDraft>());
        const auto *active=mappingMarker(target.start.value());
        if(active && active->mapping.get().use==MappingUse::Links && !editor.bypass && !edge) {
            edit.gridBound=active->mapping.get().snap.gridOnly;
            // A disabled auto-label still filters the drop. The authored
            // result stays in fixed cents even with the editor prompt on.
            edit.requireRatio=active->mapping.get().snap.requireRatio && active->mapping.get().snap.autoLabel;
        }
        if(edge && edge->nominal) {
            const auto &old=*edge->nominal;
            edit.enabled=true;edit.original=old;
            edit.primary=old.primary;edit.binding=int(old.binding);edit.table=old.table;
            edit.scheme=old.scheme;edit.gridBound=old.gridBound;
            edit.correction=interval.cents;interval.cents=0.;
            edit.displayedCents=old.mappedCents+edit.correction;
        } else if(!edge && gridDrop && gridDrop->snapped && dropMarker && active==dropMarker &&
                  active->mapping.get().snap.autoLabel && !gridDrop->choices.empty()) {
            auto *m=findMapping(document_,active->mapping.get().scheme);
            if(m && (!m->table() || gridDrop->table)) {
                // Inheritance is read-only. Never write a row preference to
                // the parent marker or to an unbound local marker.
                const auto owner=std::ranges::find(document_.markers,active->id,&Marker::id);
                if(owner!=document_.markers.end() && owner->mapping.get().active())edit.markerId=active->id;
                edit.snap=gridDrop;edit.choosing=true;
                edit.showAlternatives=active->mapping.get().snap.showAlternatives;
                if(auto choice=gridDrop->automatic())interval=*nominal_ui::choose(edit,int(*choice));
            }
        }
        showInterval(editor,interval.factors.empty()?1:0,interval);
        editor.direction=editor.initialDirection;
        if(edge && edge->arrowColor){
            char hex[8];
            std::snprintf(hex,sizeof(hex),"#%06X",unsigned(*edge->arrowColor));
            editor.arrowColor=hex;
        }
        gesture={};
        gui.openPopup("pitch-link-editor");
    };
    // Both a direct drop and an editor confirmation are one undoable change.
    // Copy IDs before growing the note vector. A color-only edit skips the graph solver.
    const auto commitLink=[&](std::string sourceId,std::string targetId,const Note *draft,
                              PitchLinkEndpoints endpoints,const PitchLinkInterval *interval,
                              std::optional<std::uint32_t> color,bool compensated=false,
                              std::optional<NominalLink> nominal={},const NominalLinkDraft *preference=nullptr) {
        if(interval && !nominal) {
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
            byId.clear();
        }
        try {
            if(interval) {
                if(nominal) {
                    setNominalLink(document_,pattern,sourceId,targetId,*interval,*nominal,endpoints);
                    const auto &placed=*std::ranges::find(pattern.notes,targetId,&Note::id);
                    range.check(placed.pitch.hz(document_.referenceHz));
                } else setPitchLink(pattern,sourceId,targetId,*interval,document_.referenceHz,endpoints);
                if(dynamicLinks)validatePitchLinks(pattern,document_.referenceHz);
                // Changing an existing edge can move its whole branch, including notes off screen.
                const auto &original=before.patterns[patternIndex_].notes;
                for(std::size_t i=0;i<original.size();++i)
                    if(original[i].pitch!=notes[i].pitch)
                        range.check(notes[i].pitch.hz(document_.referenceHz));
                // Manual entry or a selected compensation can change the
                // previewed row. Re-check the actual endpoints on commit.
                if(preference && preference->gridBound && !preference->original) {
                    const auto &from=*std::ranges::find(pattern.notes,sourceId,&Note::id);
                    const auto &to=*std::ranges::find(pattern.notes,targetId,&Note::id);
                    const auto *active=mappingMarker(to.start.value());
                    const auto *cache=markerCandidates(active);
                    const double x=hzToCents(to.pitch.hz(document_.referenceHz),document_.referenceHz);
                    if(!cache || !cache->grid().contains(x))
                        throw std::invalid_argument("Outside the target grid. Hold Alt when placing for free pitch.");
                    if(cache->settings().snap.requireRatio) {
                        const double src=hzToCents(from.pitch.hz(document_.referenceHz),document_.referenceHz);
                        const auto hit=cache->identify(src,x);
                        if(hit.choices.empty() || (cache->mapping().table() && !hit.table))
                            throw std::invalid_argument("Only eligible grid rows can be used here.");
                    }
                }
                if(nominal && preference)nominal_ui::storePreference(document_,*preference);
            }
        } catch(...) {
            auto &original=before.patterns[patternIndex_].notes;
            std::move(original.begin(),original.end(),pattern.notes.begin());
            if(draft)pattern.notes.pop_back();
            throw;
        }
        auto &links=std::ranges::find(pattern.notes,targetId,&Note::id)->pitchLinks;
        auto &saved=*std::ranges::find(links,sourceId,&PitchLink::source);
        if(practice && interval){
            const auto &beforeNotes=before.patterns[patternIndex_].notes;
            const auto prior=std::ranges::find(beforeNotes,targetId,&Note::id);
            const auto *previous=prior==beforeNotes.end()?nullptr:existingEdge(*prior,sourceId);
            if(joinPair && !draft && !previous)guide_.observed=true;
            if(createNote && draft)guide_.observed=true;
            if(guide_.wanted=="roll-linked" && previous && linkInput(saved.interval)=="5/4" &&
               previous->interval!=saved.interval)guide_.observed=true;
        }
        saved.arrowColor=color;
        if(!interval)saved.endpoints=endpoints;
        if(draft)syncRollArrangement(before);
        if(interval) {
            if(!compensated && !nominal)rememberLink(*interval);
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
            desiredHz=hz*1.5;
            const bool strict=gridSnap(hz,desiredHz,draft.start.value());
            const auto value=strict?*suggestion:snapAt(hz,desiredHz,draft.start.value(),gesture.marker).interval;
            draft.pitch.value=std::clamp(pitchLinkedFrequency(hz,value),range.low,range.high);
            startEditor(draft,*portNote,{portTail,false},true,value);
            if(invalidGrid)rollPitchLinkEditor_.error=nominalHint;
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
                    "   "+linkCaption(*edge,*a,*b);
                auto item=gui.popupContent().takeTop(gui::menuItemHeight);
                item.y=gui.menuCursor();
                if(gui.menuItem(label))chosen.emplace(from,to);
                if(practice)guidePopupCue(item,"Several lines share this dot. Click one interval to edit it.");
            }
        }
        gui.endPopup();
        consumed=true;
    }
    if(chosen){
        const auto *a=findNote(chosen->first),*b=findNote(chosen->second);
        if(a && b)if(auto *edge=existingEdge(*b,a->id))startEditor(*b,*a,edge->endpoints,false,edge->interval);
        consumed=true;
    }
    if(!consumed && pending && ((pick && (left || right)) || dropped)) {
        if(pick && !right && moving){
            commitLink(moving->source,moveTarget->id,nullptr,moved,nullptr,moving->arrowColor);
            gui.requestRedraw();
            return true;
        }
        if(pick && !right && suggestion && (destination || notes.size()<100000)){
            const auto &target=destination?*destination:cursorCell->first;
            const PitchLinkEndpoints endpoints{gesture.tail,gesture.targetTail};
            const auto *existing=destination?existingEdge(target,pending->id):nullptr;
            if(fjsPicker && !existing) {
                // Let an RTT marker distinguish pitches within the same
                // visual semitone. Free drops snap inside beginFjsLink.
                if(!destination)cursorCell->first.pitch.value=desiredHz;
                beginFjsLink(pattern,pending->id,target,!destination,endpoints,horizontalOnly,directName);
                gesture={};
                gui.requestRedraw();
                return true;
            }
            if(invalidGrid) {
                status_=nominalHint;gesture={};gui.requestRedraw();return true;
            }
            bool chooseSpelling=false;
            auto value=*suggestion;
            std::optional<NominalLink> nominal;
            if(gridDrop && gridDrop->snapped && dropMarker && !existing && dropMarker->mapping.get().snap.autoLabel) {
                const auto *m=findMapping(document_,dropMarker->mapping.get().scheme);
                if(!gridDrop->choices.empty() && m && (!m->table() || gridDrop->table)) {
                    if(const auto index=gridDrop->automatic()) {
                        nominal=nominal_ui::gridRule(*gridDrop,*index,dropMarker->mapping.get().snap.gridOnly);
                        value=PitchLinkInterval{{gridDrop->choices[*index].ratio}};
                    } else chooseSpelling=true;
                }
            }
            if(!snapWarning.empty())status_=snapWarning;
            // Pending work never delays a normal drop or opens a speculative
            // editor. A hard conflict still fails the live check in commitLink.
            if(chooseSpelling || options.prompt || existing || (alternatives && (alternatives->conflict || !alternatives->choices.empty())) ||
               (!snapWarning.empty() && !snappedToCandidate)){
                startEditor(target,*pending,existing?existing->endpoints:endpoints,!destination,*suggestion);
                if(dropAlternative && !existing)rollPitchLinkEditor_.chosen=*dropAlternative;
                if(!pulseDraft && !snapWarning.empty())rollPitchLinkEditor_.error=snapWarning;
            }else{
                const auto from=pending->id;
                try {
                    commitLink(from,target.id,destination?nullptr:&target,endpoints,&value,{},false,nominal);
                    if(gridDrop && !nominal)status_=L("Fixed grid interval. It will not follow tuning changes.");
                } catch(const std::invalid_argument &error) {
                    const auto &source=*std::ranges::find(pattern.notes,from,&Note::id);
                    startEditor(target,source,endpoints,!destination,*suggestion);
                    rollPitchLinkEditor_.error=L(error.what());
                }
                gui.requestRedraw();
                return true;
            }
        }else gesture={};
        consumed=true;
    } else if(!consumed && pick && edgeHit && (left || right)) {
        if(const auto *source=findNote(edgeHit->source))
            startEditor(*edgeTarget,*source,edgeHit->endpoints,false,edgeHit->interval);
        consumed=true;
    } else if(!consumed && pick && left && portNote) {
        gesture={portNote->id,portTail,false,gui.down(0)?std::optional{probe}:std::nullopt};
        // Notes only store incoming arrows. Check the other direction once
        // per gesture, never by scanning the entire pattern on every move.
        gesture.linked=dynamicLinks && (!portNote->pitchLinks.empty() || isPitchLinked(pattern,portNote->id));
        rollSlideSource_.clear();
        consumed=true;
    }
    if(consumed && !gui.isPopupOpen("link-choices"))gui.requestRedraw();
    const float popupWidth=std::min(dynamicLinks && !savedEditor.bypass?458.f:432.f,gui.screen().w-8.f);
    if(!gui.beginPopup("pitch-link-editor",{},popupWidth,0,gui::Side::Floating)) {
        rollPitchLinkEditor_.draft.reset();
        // While linking, Ctrl owns the endpoint lock, not the roll's selection cursor.
        return consumed || gesture.dragging || (pending && endLocked);
    }
    auto &editor=rollPitchLinkEditor_;
    const auto *source=findNote(editor.source);
    const auto *target=editor.draft?&*editor.draft:findNote(editor.target);
    if(!source || !target || !manualLinkMode()) {
        gui.closePopup();
        gui.endPopup();
        editor.draft.reset();
        return true;
    }
    const auto *old=editor.draft?nullptr:existingEdge(*target,editor.source);
    if(!editor.nominal)editor.nominal=std::make_shared<NominalLinkDraft>();
    auto &nominalEdit=*editor.nominal;
    const auto ratioText=[&] {
        return editor.value.find('/')!=std::string::npos || !ratioProductSign(editor.value).empty();
    };
    const auto parseEditorInput=[&]()->std::optional<PitchLinkInterval>{
        auto text=std::string_view(editor.value);
        if(text.starts_with("~"))text.remove_prefix(1);
        if(text.starts_with("≈"))return {};
        if(editor.kind!=2 || ratioText() ||
           text.find('c')!=std::string::npos || text.ends_with("¢"))
            return parseLinkInput(text);
        if(auto ratio=parseMonzoRatio(text))return PitchLinkInterval{{*ratio}};
        return {};
    };
    const auto unchangedField=[&] {
        return editor.original && editor.value==editor.initialValue && editor.kind==editor.initialKind;
    };
    const auto intervalFromEditor=[&]()->std::optional<PitchLinkInterval> {
        if(unchangedField()) {
            if(editor.direction==editor.initialDirection)return *editor.original;
            return directedLink(*editor.original,editor.direction!=0);
        }
        if(auto parsed=parseEditorInput())return directedLink(std::move(*parsed),editor.direction!=0);
        return {};
    };
    const std::array<std::string_view,3> kinds{L("Frequency ratio"),L("Cent interval"),"Monzo"};
    const std::array<std::string_view,2> directions{L("↑ Up"),L("↓ Down")};
    const auto title=gui.menuRow(23);
    gui.dl().fill(title,theme.panelInset);
    gui.label(title.cutLeft(6),L("Pitch Linking"),theme.textBright);
    for(int i=0;i<3;++i)gui.dl().fill({title.right()-21,title.cy()-4+i*4.f,14,1},theme.textDim);
    const auto frequencyRow=gui.menuRow(21);
    const double sourceHz=source->pitch.hz(document_.referenceHz);
    double targetHz=target->pitch.hz(document_.referenceHz);
    bool restore=false;
    if(old) {
        const auto row=gui.menuRow(25);
        gui.label(row,linkCaption(*old,*source,*target),theme.accent);
        if(canRestoreLinkedPitch(*old))
            restore=gui.button(L("Restore linked pitch"),row.takeRight(142).takeTop(22));
    }
    if(const auto value=nominal_ui::choiceFields(gui,nominalEdit,language_)) {
        showInterval(editor,value->factors.empty()?1:0,*value);
        editor.direction=editor.initialDirection;editor.error.clear();editor.chosen.reset();
    }
    const auto choices=gui.menuRow(28).shrink(0,2);
    const float labelWidth=std::max(gui.font().measure(kinds[0],theme.fontSize),gui.font().measure(kinds[1],theme.fontSize));
    const float directionWidth=std::clamp(choices.w-10.f-3.f*(std::ceil(labelWidth)+9.f),108.f,143.f);
    const int kind=gui.segmented("kind",choices.cutRight(directionWidth+10),kinds,editor.kind);
    if(kind!=editor.kind) {
        if(kind==1 && nominalEdit.enabled) {
            const auto cents=nominalEdit.displayedCents;
            nominal_ui::invalidateChoice(nominalEdit);
            nominalEdit.enabled=false;
            showInterval(editor,kind,cents?std::optional<PitchLinkInterval>({{},*cents}):std::nullopt);
            editor.direction=editor.initialDirection;
        } else showInterval(editor,kind,intervalFromEditor());
        if(editor.value.empty())editor.chosen.reset();
        editor.error.clear();
    }
    const int direction=gui.segmented("direction",choices.takeRight(directionWidth),directions,editor.direction);
    if(direction!=editor.direction) {
        editor.direction=direction;
        nominal_ui::invalidateChoice(nominalEdit);
        editor.chosen.reset();
        editor.error.clear();
    }
    const auto intervalField=gui.menuRow(28).shrink(0,2);
    const auto hint=editor.value.empty() && unchangedField()?
        L("No exact conversion. Enter a new interval or switch back."):
        editor.kind==2?"-1, 1, 0":editor.kind==1?"100c":"5/4";
    if(gui.textField("interval",intervalField,editor.value,hint)){
        nominal_ui::invalidateChoice(nominalEdit);
        if(editor.value.starts_with("~")) {
            nominalEdit.enabled=true;
            editor.value.erase(0,1);
        }
        editor.original.reset();
        editor.error.clear();
        editor.chosen.reset();
        if(auto value=parseEditorInput()){
            editor.kind=value->factors.empty()?1:ratioText()?0:2;
            editor.direction=descending(*value);
        }
    }
    const auto destinationIndex=editor.draft?std::optional<std::size_t>{}:indexOf(target);
    const auto sourceIndex=*indexOf(source);
    const bool showMapping=nominalEdit.enabled || (!document_.intervalMappings.empty() && editor.kind!=1 && !editor.bypass);
    const bool wasNominal=nominalEdit.enabled;
    if(showMapping)nominal_ui::modeFields(gui,nominalEdit,language_);
    if(wasNominal!=nominalEdit.enabled){editor.chosen.reset();editor.error.clear();}
    const bool usingPaths=offerPaths && !editor.bypass && (!nominalEdit.choosing || nominalEdit.confirmed);
    bool pathConflict=false,invalidGoal=false,staleChoice=false;
    // An unavailable representation keeps its source for switching back,
    // but the empty field cannot preview or apply that hidden interval.
    auto input=editor.value.empty()?std::nullopt:intervalFromEditor();
    if(input && nominalEdit.enabled)input->cents+=nominalEdit.correction;
    const auto resolved=nominal_ui::preview(gui,document_,pattern,*source,*target,
        mappingMarker(source->start.value()),mappingMarker(target->start.value()),nominalEdit,input,editor.bypass,language_,
        [&](const Marker *mark)->std::shared_ptr<const NominalCandidates> {
            return markerCandidates(mark)?nominalGridCache_->candidates:nullptr;
        });
    const auto &actual=resolved.actual;
    if(actual)targetHz=pitchLinkedFrequency(sourceHz,*actual);
    if(editor.kind==2 && !editor.value.empty()){
        monzoPreview(gui,gui.menuRow(20),input?exactRatio(*input):std::nullopt,L("Enter integer exponents, e.g. -1, 1, 0."));
    } else if(input && !ratioProductSign(editor.value).empty()) {
        if(const auto ratio=exactRatio(*input))
            gui.label(gui.menuRow(20),"= "+linkInput({{*ratio}})+"   ·   "+commaCents(pitchLinkCents(*input)),theme.accent);
    }
    const auto manualGoal=[&]()->std::optional<PitchLinkInterval> {
        const auto parsed=parseLinkInput(editor.expected);
        if(!parsed || parsed->factors.empty())return {};
        return parsed;
    };
    const auto alternativesFor=[&](const PitchLinkInterval &value,bool refresh=false)->const LinkCompensations & {
        std::optional<PitchLinkInterval> marked;
        if(options.markers || options.reduction=="period") {
            const double hz=editor.draft?editor.desiredHz:target->pitch.hz(document_.referenceHz);
            marked=snapAt(sourceHz,hz,target->start.value(),editor.marker).markerTarget;
        }
        return analyzeLink(pattern,sourceIndex,destinationIndex,value,marked,manualGoal(),rollPitchSnapMarkerAt(snapMarkers,target->start.value()),refresh);
    };
    if(usingPaths && actual) {
        auto &state=linkAnalysis_;
        const auto &offers=alternativesFor(*actual);
        const auto &current=state.current;
        if(state.knownTarget && current.paths) {
            const auto &paths=*current.paths;
            const auto referenceRow=gui.menuRow(30).shrink(0,3);
            gui.label(referenceRow.takeLeft(116),L("Analysis reference"),theme.textDim,theme.smallFont);
            const auto automatic=linkReference_!=notes[paths.reference].id;
            const auto label=std::string(automatic?L("Automatic"):L("Manual"))+"  ·  #"+
                std::to_string(paths.reference+1)+" → #"+std::to_string(sourceIndex+1)+"    "+intervalText(paths.fromReference);
            if(gui.beginCombo("analysis-reference",referenceRow.cutLeft(116),label,315.f,true,label)) {
                const auto pickReference=[&](const char *name,std::optional<std::size_t> index) {
                    const auto id=index?notes[*index].id:std::string{};
                    const auto ordinal=index?"#"+std::to_string(*index+1):std::string{};
                    const auto option=gui.menuRow(25);
                    const bool picked=gui.selectable(L(name),option,index?linkReference_==id:automatic);
                    gui.label(option.takeRight(56).cutRight(8),ordinal,theme.textDim,theme.smallFont,gui::Align::Right);
                    if(picked) {
                        linkReference_=id;
                        gui.closePopup();
                        gui.requestRedraw();
                    }
                };
                pickReference("Earliest note, then lowest",std::nullopt);
                pickReference("Use source note",sourceIndex);
                if(destinationIndex && (current.path || old))pickReference("Use target note",destinationIndex);
                if(const auto other=findNote(selected_);other && other!=source && other!=target && paths.contains(*indexOf(other)))
                    pickReference("Use selected note",indexOf(other));
                gui.endPopup();
            }
            const auto goalRow=gui.menuRow(29).shrink(0,3);
            if(current.path) {
                const auto route=linkRouteText(current.route)+"    ·    "+intervalText(current.path->interval);
                gui.label(goalRow.takeLeft(116),L("Existing link path"),theme.textDim,theme.smallFont);
                gui.label(goalRow.cutLeft(116),route,theme.textBright,theme.smallFont);
                if(gui.hoverable(goalRow))gui.tooltip(route);
            } else {
                gui.label(goalRow.takeLeft(116),L("Expected ratio"),theme.textDim,theme.smallFont);
                if(gui.textField("expected-ratio",goalRow.cutLeft(116),editor.expected,L("Optional, e.g. 81/64 or -6, 4, 0"))) {
                    editor.chosen.reset();
                    editor.error.clear();
                    alternativesFor(*actual);
                }
                invalidGoal=!editor.expected.empty() && !manualGoal();
                if(invalidGoal)gui.label(gui.menuRow(22),L("Enter a positive ratio or Monzo, or leave blank."),theme.red,theme.smallFont);
            }
        }
        if(state.pending) {
            if(!state.knownTarget)gui.menuRow(59); // Reserve the reference and target rows while the index is built.
            gui.label(frequencyRow.takeRight(211),L("Analyzing in background..."),theme.textDim,theme.smallFont,gui::Align::Right);
        }
        if(current.failed)gui.label(gui.menuRow(23),L("Unable to analyze the compensation path."),theme.red,theme.smallFont);
        if(offers.conflict) {
            const bool resolved=editor.chosen && std::ranges::find(offers.choices,*editor.chosen)!=offers.choices.end();
            gui.label(gui.menuRow(23),resolved?L("Selected path closes the interval."):
                      L("The original interval conflicts with an existing path."),resolved?theme.green:theme.red,theme.smallFont);
        }
        for(std::size_t i=0;i<offers.choices.size();++i) {
            gui::Gui::Scope scope(gui,i+1);
            const auto &item=offers.choices[i];
            bool selected=editor.chosen==item;
            const auto box=gui.menuRow(86).shrink(0,3);
            gui.panel(box,selected?theme.selection:theme.panelInset,selected?theme.accent:theme.border);
            const auto inner=box.shrink(9,5);
            const auto first=inner.takeTop(24);
            const auto formula=commaEquation(*actual,item);
            gui.label(first.cutRight(138),formula,theme.textBright);
            if(gui.hoverable(first.cutRight(138)))gui.tooltip(formula);
            if(gui.checkbox(L("Use this path"),first.takeRight(132),selected)) {
                if(selected)editor.chosen=item;
                else editor.chosen.reset();
                editor.error.clear();
                gui.requestRedraw();
            }
            gui.label(inner.cutTop(24).takeTop(22),commaDetails(item,language_),theme.accent,theme.smallFont);
            const auto reason=commaBasis(item,language_);
            gui.label(inner.takeBottom(22),reason,theme.textDim,theme.smallFont);
            if(gui.hoverable(inner.takeBottom(22)))gui.tooltip(reason);
        }
        pathConflict=offers.conflict && !editor.chosen;
        staleChoice=editor.chosen && std::ranges::find(offers.choices,*editor.chosen)==offers.choices.end();
        if(staleChoice && !state.pending) {
            if(gui.button(L("Path changed. Review again."),gui.menuRow(26)))editor.chosen.reset();
        } else if(editor.chosen && !staleChoice)targetHz=pitchLinkedFrequency(sourceHz,editor.chosen->product);
    }
    const auto colorRow=gui.menuRow(28).shrink(0,2);
    gui.label(colorRow.takeLeft(115),L("Arrow color"),theme.text);
    appearanceColorField(gui,colorRow.cutLeft(115),"link-color",editor.arrowColor,language_);
    const auto rgb=appearanceColor(editor.arrowColor);
    const bool validColor=editor.arrowColor.empty() || rgb.has_value();
    const bool styleOnly=old && !editor.chosen && input==old->interval && resolved.rule==old->nominal && editor.endpoints==old->endpoints;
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
        connection(grip(*source,editor.endpoints.sourceTail),grip(preview,editor.endpoints.targetTail),gui::withAlpha(ink,.8f),1.5f);
        if(grid.overlaps(box))drawDraftOutline(draw,box,grid,ink);
        draw.popClip();
    }
    char pair[96];
    std::snprintf(pair,sizeof pair,"%.5g Hz   →   %.5g Hz",sourceHz,targetHz);
    gui.label(frequencyRow,pair,theme.textDim);
    const std::string_view message=!resolved.error.empty()?std::string_view(resolved.error):
        outside?L("Pitch outside the piano roll. Choose a smaller interval."):std::string_view(editor.error);
    if(!message.empty()) {
        const auto width=gui.popupContent().w;
        gui.textWrapped(gui.menuRow(gui.wrappedHeight(width,message,theme.smallFont)+6),
                        message,theme.red,theme.smallFont);
    }
    const bool canApply=resolved.error.empty() && validColor && !outside && !invalidGoal && !staleChoice && !pathConflict &&
                        (!editor.chosen || usingPaths) && (styleOnly || (editor.kind==2?input.has_value():!editor.value.empty()));
    const auto controls=gui.menuRow(29).shrink(0,2);
    const auto cancelButton=old?controls.cutLeft(114).takeLeft(100):controls.takeLeft(100);
    const bool previewCents=centsPractice && old && editor.kind==1 && editor.value=="100c";
    const bool ratioPractice=practice && guide_.wanted=="roll-linked";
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
    } else if(gui.button(L("Apply"),controls.takeRight(100),gui::ButtonStyle::Accent,canApply)) {
        try {
            if(!input)throw std::invalid_argument(L("Enter cents, a positive ratio or a Monzo."));
            auto interval=*input;
            if(editor.chosen) {
                if(!actual)throw std::invalid_argument("Path changed. Review again.");
                const auto &live=alternativesFor(*actual,true);
                const auto match=std::ranges::find(live.choices,*editor.chosen);
                if(match==live.choices.end())throw std::invalid_argument("Path changed. Review again.");
                if(resolved.rule)interval.cents=pitchLinkCents(match->product)-resolved.rule->mappedCents;
                else interval=match->product;
            }
            commitLink(editor.source,editor.target,editor.draft?&*editor.draft:nullptr,
                       editor.endpoints,styleOnly?nullptr:&interval,rgb,editor.chosen.has_value(),resolved.rule,&nominalEdit);
            editor.draft.reset();
            gui.closePopup();
        } catch(const std::exception &error) {
            editor.error=L(error.what());
            gui.requestRedraw();
        }
    } else if(gui.button(L("Cancel"),cancelButton)) {
        if(previewCents)guide_.observed=true;
        editor.draft.reset();
        gui.closePopup();
    } else if(old && gui.button(L("Unlink"),controls.takeLeft(100))) {
        auto before=document_;
        removePitchLink(pattern,editor.source,editor.target);
        if(centsPractice)guide_.observed=true;
        changed(std::move(before),true);
        gui.closePopup();
    }
    // beginPopup has already entered the editor's ID scope here.
    if(practice && gui.popupOpen() && !guide_.observed){
        if(previewCents)guidePopupCue(cancelButton,"The mode changed to cents. Click Cancel to leave both notes as they were.");
        else if(centsPractice && old)guidePopupCue(intervalField,"Click the interval. Press Ctrl+A and type 100c. Look for Cent interval above.");
        else if(ratioPractice && old && editor.value!="5/4")guidePopupCue(intervalField,
            "Click this field. Press Ctrl+A, type 5/4 and check the target frequency above.");
        else if((joinPair && !editor.draft && !old) || (createNote && editor.draft) || (ratioPractice && old && !styleOnly)){
            if(canApply)guidePopupCue(controls.takeRight(100),"Check the displayed pitches and click Apply to confirm the link.");
            else guidePopupCue(cancelButton,"This link cannot be applied. Click Cancel and try another pair of notes.");
        }else guidePopupCue(cancelButton,"Click Cancel and follow the highlighted dots to try again.");
    }
    gui.endPopup();
    return true;
}
}
