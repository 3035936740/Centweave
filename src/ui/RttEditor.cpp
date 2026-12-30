// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "ui/AppShell.h"
#include "ui/BeginnerGuide.h"
#include "ui/NominalControls.h"
#include "ui/RttEditor.h"
#include <cmath>
#include <set>

namespace cw {
namespace {
using namespace gui;
std::vector<std::string> controls(const IntervalMapping &m) {
    std::vector<std::string> result;
    std::set<rtt::Row> seen;
    const auto add=[&](const std::string &s) {
        if(seen.insert(rtt::interval(m.basis,s)).second)result.push_back(s);
    };
    for(int p:m.basis)add(rtt::axis(p));
    if(std::ranges::binary_search(m.basis,3) && std::ranges::binary_search(m.basis,5))add("6/5");
    for(const auto &w:m.constraints->watches)add(w);
    for(const auto &l:m.constraints->locks)add(l.interval);
    return result;
}
std::string axesSummary(const IntervalMapping &m) {
    std::string text;
    for(auto prime:{2,3,5,7})if(std::ranges::binary_search(m.basis,prime)) {
        const auto token=rtt::axis(prime);
        if(!text.empty())text+="     ";
        text+=token+"  "+mappingCents(rtt::value(m,rtt::interval(m.basis,token)),false,4);
    }
    return text;
}
std::string ratioLabel(const IntervalMapping &m,const std::string &text) {
    auto monzo=rtt::interval(m.basis,text);
    PrimeMonzo powers;
    for(std::size_t i=0;i<monzo.size();++i)if(monzo[i])powers[m.basis[i]]=monzo[i];
    if(auto r=monzoRatio(powers))return nominalRatio(*r);
    return text;
}
}
void AppShell::rttEditor(MarkerDraft &marker) {
    auto &page=*marker.mappingPage;
    auto &e=*page.rtt;
    e.historyLimit=editHistoryLimit_>0?std::size_t(editHistoryLimit_):128;
    auto &ui=g();
    const auto &theme=ui.theme();
    bool open=true,accept=false;
    const auto explain=[&](const char *message){return mappingDiagnostic(message,language_);};
    const auto attempt=[&](auto operation) {
        try {operation();}
        catch(const std::exception &ex) {e.error=explain(ex.what());}
        ui.requestRedraw();
    };
    // Use a fixed, audible reference for A/B irrespective of the marker's
    // display octave. A monitor pair is never added to the score.
    const auto listen=[&](const IntervalMapping &m,IntervalSource source=IntervalSource::Draft) {
        const auto cents=rtt::value(m,rtt::interval(m.basis,e.selected));
        const auto base=document_.referenceHz*.5;
        auditionInterval(base,base*std::exp2(cents/1200.),source);
    };
    const auto updated=[&] {
        if(e.listen)listen(e.draft);
        else releaseIntervalAudition();
        ui.requestRedraw();
    };
    const auto store=[&](IntervalMapping next) {
        e.store(std::move(next));updated();
    };
    // Size the scroll area to the last measured rows. Leave room for the
    // title, summary and fixed audition/actions even when there are no locks.
    const bool teaching=guide_.open && guide_.markerLesson==MarkerLesson::Constraints && !guide_.observed;
    const float banner=teaching?70.f:0.f;
    const auto dialogHeight=std::clamp(e.height+206.f,480.f,646.f)+banner;
    if(ui.beginModal("timeline-marker",L("RTT · Build from constraints"),844,dialogHeight,&open)) {
        const bool editing=ui.keyboardCaptured();
        if(!editing && !ui.popupOpen() && ui.key(Key::Escape,ModNone,false)) {
            if(e.gesture) {e.endDrag(true);ui.clearActive();updated();}
            else if(e.precise)e.precise=false;
            else open=false;
        }
        const auto bounds=ui.windowContent().shrink(12);
        const auto content=bounds.cutTop(banner);
        if(teaching)guideMarkerHeader(bounds.takeTop(banner),false);
        const auto snapshot=e.draft;
        const auto &basis=snapshot.basis;
        const auto &rules=*snapshot.constraints;
        const auto status=rtt::inspect(snapshot);
        const auto rows=controls(snapshot);
        const bool busy=e.gesture.has_value();
        auto &draw=ui.dl();
        const auto top=content.takeTop(42);
        draw.fill(top,theme.panelDark);
        draw.stroke(top,theme.border);
        Row header(top.shrink(9,8));
        const auto active=ButtonStyle::Accent,plain=ButtonStyle::Normal,flat=ButtonStyle::Flat;
        const auto redoBox=header.fromRight(62),undoBox=header.fromRight(62);
        const auto divider=header.fromRight(11);
        draw.vline(divider.cx(),divider.y+3,divider.bottom()-3,theme.separator);
        const auto copyBox=header.fromRight(132),pureBox=header.fromRight(108);
        const auto stats=header.rest();
        Row metrics(stats,10);
        ui.label(metrics.next(65),"Rank "+std::to_string(status.rank),theme.accent,17);
        const auto split=metrics.next(1);
        draw.vline(split.x,split.y+4,split.bottom()-4,theme.separator);
        const auto freeText=std::string(L("Free parameters"))+"  "+std::to_string(status.free);
        ui.label(metrics.next(ui.font().measure(freeText,theme.fontSize)+6),freeText,theme.textBright);
        const auto satisfied=metrics.rest();
        if(satisfied.w>60) {
            draw.fill(satisfied.takeLeft(7).centered(7,7),theme.green);
            ui.label(satisfied.cutLeft(13),L("Satisfied"),theme.textDim);
        }
        if(ui.button(L("From pure JI"),pureBox,plain,!busy))attempt([&] {
            e.store(rtt::pure());e.select("3/2");e.scroll=0.;updated();
            if(teaching)guide_.unchanged=true;
        });
        if(teaching && !guide_.unchanged && !guide_.armed)
            guideMarkerCue(pureBox,"Start from pure JI. The draft is separate from the current mapping.");
        if(ui.button(L("Copy current RTT"),copyBox,plain,!busy && bool(e.copy),e.readOnly))attempt([&] {
            store(*e.copy);e.scroll=0.;
        });
        if(e.original && e.original->kind==MappingKind::Edo && ui.hoverable(copyBox))
            ui.tooltip(L("Copying a Val keeps its rank of one. Start from JI to tune the fifth independently."));
        const bool back=ui.button(L("Undo"),undoBox,plain,!busy && !e.undo.empty()) ||
            (!editing && !busy && ui.key(Key::Z,ModCtrl,false));
        const bool redo=ui.button(L("Redo"),redoBox,plain,!busy && !e.redo.empty()) ||
            (!editing && !busy && (ui.key(Key::Y,ModCtrl,false) || ui.key(Key::Z,ModCtrl|ModShift,false)));
        if(back || redo){e.recall(redo);updated();}
        const auto help=L("Use arrows for 0.01 cents. Click a value for exact input. Removing a lock or comma preserves the current tuning.");
        const auto messageHeight=std::clamp(ui.wrappedHeight(content.w,!e.error.empty()?e.error:
            !e.notice.empty()?e.notice:help,theme.smallFont)+8.f,26.f,64.f);
        const auto view=content.cutTop(50).cutBottom(78.f+messageHeight);
        auto area=view;
        area.y=ui.beginScroll("rtt-fields",view,e.height,e.scroll).y;
        if(e.height>view.h+.5f)area.w-=14.f;
        Form form(ui,area,130.f);
        {
            Row line(form.row(25));
            ui.label(line.next(87),L("Prime basis"),theme.textDim);
            const auto resetBox=line.fromRight(133),octaveBox=line.fromRight(123),updateBox=line.fromRight(110);
            ui.textField("rtt-basis",line.rest(),e.basis,"2.3.5",!busy);
            if(ui.button(L("Update basis"),updateBox,plain,!busy))attempt([&] {
                auto c=rules;
                auto primes=parseMappingNumbers(e.basis);
                if(!std::ranges::binary_search(primes,3) && c.preserve=="3/2")c.preserve.clear();
                store(rtt::solve(snapshot,c,{},std::move(primes)));
            });
            if(ui.button(L("Reset tuning to JI"),resetBox,plain,!busy))attempt([&] {
                auto m=rtt::pure(basis);
                m.constraints->watches=rules.watches;
                store(std::move(m));
            });
            const bool canLockOctave=std::ranges::none_of(rules.locks,[&](const auto &l){
                return rtt::interval(basis,l.interval)==rtt::interval(basis,"2/1");
            });
            if(teaching && !guide_.armed && canLockOctave) {
                if(octaveBox.y<view.y && !ui.down()){e.scroll=0.f;ui.requestRedraw();}
                guideMarkerCue(octaveBox,"Click Lock octave. The octave stays at 1200 cents and the number of free parameters drops by one.");
            }
            if(ui.button(L("Lock octave"),octaveBox,plain,!busy && canLockOctave))attempt([&] {
                auto c=rules;c.locks.push_back({"2/1",RttLockKind::Pure,1200.,{}});
                store(rtt::solve(snapshot,c));
            });
        }
        if(!e.readOnly.empty())form.wrapped(std::string(L("Read-only source. Separate draft."))+"  "+explain(e.readOnly.c_str()),theme.yellow);
        if(page.settings.use!=MappingUse::Links)form.wrapped(L("Labels only. Existing pitches will not follow this draft."),theme.yellow);
        else if(page.settings.snap.gridOnly)form.wrapped(L("Strict grid is on. Off-grid targets will need review."),theme.yellow);
        form.spacing(3);
        const auto columns=[&](Rect box) {
            Row row(box.shrink(8,0),10);
            const auto state=row.fromRight(94),delta=row.fromRight(96),cents=row.fromRight(126),name=row.next(78);
            return std::array{ name,row.rest(),cents,delta,state };
        };
        constexpr float lineHeight=31;
        const auto table=form.row(26+lineHeight*float(rows.size()));
        draw.fill(table,theme.panelAlt);
        draw.fill(table.takeTop(26),theme.panelDark);
        {
            const auto [name,slider,cents,delta,state]=columns(table.takeTop(26));
            ui.label(name,L("Interval"),theme.textDim,0,Align::Center);
            ui.label(slider,L("Offset from JI"),theme.textDim);
            ui.label(cents,L("Actual cents"),theme.textDim,0,Align::Center);
            ui.label(delta,L("Deviation"),theme.textDim,0,Align::Right);
            ui.label(state,L("State"),theme.textDim,0,Align::Center);
        }
        auto directions=status;
        auto classified=rules;
        Column body(table.cutTop(26),0);
        for(const auto &token:rows) {
            const auto m=rtt::interval(basis,token);
            const auto cents=rtt::value(snapshot,m),ji=rtt::just(basis,m);
            const auto selected=e.selected==token;
            const bool available=rtt::movable(status,m),independent=rtt::movable(directions,m);
            if(independent) {
                classified.locks.push_back({token,RttLockKind::Current,cents,{}});
                auto tagged=snapshot;
                tagged.constraints=classified;
                try {directions=rtt::inspect(tagged);}
                catch(const std::exception &) {directions.directions.clear();}
            }
            const auto lock=std::ranges::find_if(rules.locks,[&](const RttLock &l){return rtt::interval(basis,l.interval)==m;});
            const auto line=body.next(lineHeight);
            if(selected) {
                draw.fill(line,mix(theme.panelAlt,theme.accent,.14f));
                draw.fill(line.takeLeft(3),theme.accent);
            }
            draw.hline(line.x,line.right(),line.y,theme.separator);
            const auto [name,slider,number,delta,state]=columns(line.shrink(0,4));
            ui.pushId(token);
            if(ui.button(ratioLabel(snapshot,token),name,selected?active:flat,!busy,token)) {
                if(!selected)releaseIntervalAudition();
                e.select(token);e.precise=false;ui.requestRedraw();
            }
            // The range includes both 700c and a pure fifth with a 21.506c
            // sharp major third. Do not move the range during a gesture.
            const auto &initial=e.gesture?*e.gesture:snapshot;
            const auto offset=rtt::value(initial,m)-ji;
            const auto range=std::max(32.,std::ceil(std::abs(offset)/16.)*16.+8.);
            double deviation=std::abs(cents-ji)<1.e-10?0.:cents-ji;
            const bool adjusted=ui.slider("tuning",slider,deviation,-range,range,"%+.5f",available,false,
                                          {.sampleDragEnd=true,.bipolarTrack=true});
            if(ui.activated("tuning") && available && !e.gesture)e.startDrag(token);
            if(adjusted)attempt([&] {
                if(!e.gesture) {
                    e.select(token);
                    store(rtt::solve(snapshot,rules,rtt::Adjustment{token,ji+deviation}));
                } else if(e.dragging==token) {e.drag(ji+deviation);updated();}
            });
            if(e.dragging==token && (!ui.down() || ui.deactivated("tuning")))e.endDrag(false);
            if(ui.button(mappingCents(cents,false,6),number,flat,!busy,L("Edit cents or enter an EDO step"))) {
                if(!selected)releaseIntervalAudition();
                e.select(token);e.precise=true;e.focus=true;ui.requestRedraw();
            }
            ui.label(delta,mappingCents(deviation,true,5),std::abs(deviation)<1.e-7?theme.textDim:theme.textBright,0,Align::Right);
            const bool locked=lock!=rules.locks.end();
            const char *stateText=locked?"Locked":independent?"Adjustable":available?"Coupled":"Fixed";
            if(ui.button(L(stateText),state,locked?plain:flat,!busy && (locked || available),L(locked?"Unlock":"Lock current value")))attempt([&]{
                auto c=rules;
                if(locked)c.locks.erase(c.locks.begin()+(lock-rules.locks.begin()));
                else c.locks.push_back({token,RttLockKind::Current,cents,{}});
                store(rtt::solve(snapshot,c));
            });
            ui.popId();
        }
        draw.stroke(table,theme.border);
        if(e.gesture && !ui.down())e.endDrag(false);
        const bool hasFifth=std::ranges::binary_search(basis,3);
        const auto inspector=form.row(hasFifth?70.f:52.f);
        draw.fill(inspector,theme.panelDark);
        draw.stroke(inspector,theme.border);
        const auto readout=inspector.takeLeft(136);
        draw.fill(readout.shrink(1),mix(theme.panelDark,theme.accent,.09f));
        draw.fill(readout.takeLeft(3),theme.accent);
        const auto editArea=inspector.cutLeft(readout.w+9).cutRight(9);
        const auto editFields=[&](Rect r,const char *label) {
            ui.label(r.takeLeft(89),L(label),theme.textDim);
            return Row(r.cutLeft(94));
        };
        if(e.draft.basis==basis) {
            const auto m=rtt::interval(basis,e.selected);
            const auto actual=e.current(e.selected),just=rtt::just(basis,m);
            const bool tune=rtt::movable(status,m) && !busy;
            if(!editing && tune && !ui.popupOpen()) {
                const int steps=int(ui.key(Key::Right))-int(ui.key(Key::Left));
                if(steps)attempt([&]{store(rtt::solve(snapshot,rules,rtt::Adjustment{e.selected,actual+steps*.01}));});
                if(ui.key(Key::Enter,ModNone,false)) {e.precise=true;e.focus=true;}
            }
            const auto name=ratioLabel(snapshot,e.selected);
            const auto ratioBox=readout.centered(122,44).takeTop(24);
            ui.label(ratioBox,name,theme.accent,ui.font().measure(name,18)>ratioBox.w?theme.fontSize:18,Align::Center);
            if(ui.hoverable(readout))ui.tooltip(name);
            auto row=editFields(hasFifth?editArea.cutTop(7).takeTop(25):editArea.centered(editArea.w,25),"Actual cents");
            const auto lockPure=row.fromRight(107),lockValue=row.fromRight(121),set=row.fromRight(67);
            const auto field=row.rest();
            if(e.focus) {ui.focusSelectAll(ui.id("precise-cents"));e.focus=false;}
            const bool input=ui.textField("precise-cents",field,e.value,"700c / 18\\31",!busy,true);
            const auto typed=[&]{return rtt::parseCents(e.value);};
            if(ui.button(L("Set"),set,plain,tune) || (input && tune && !ui.pressed() && !ui.released()))attempt([&]{
                store(rtt::solve(snapshot,rules,rtt::Adjustment{e.selected,typed()}));
            });
            const auto newLock=[&](RttLockKind kind) {
                auto c=rules;
                std::erase_if(c.locks,[&](const auto &l){return rtt::interval(basis,l.interval)==m;});
                c.locks.push_back({e.selected,kind,kind==RttLockKind::Pure?just:typed(),
                                   kind==RttLockKind::Entered?e.value:""});
                store(rtt::solve(snapshot,c));
            };
            if(ui.button(L("Lock entered"),lockValue,plain,!busy))attempt([&]{newLock(RttLockKind::Entered);});
            if(ui.button(L("Lock pure"),lockPure,plain,!busy))attempt([&]{newLock(RttLockKind::Pure);});
            const auto parsed=readout.centered(122,44).takeBottom(19);
            try {ui.label(parsed,mappingCents(typed(),false,6),theme.textBright,theme.smallFont,Align::Center);}
            catch(const std::invalid_argument &) {ui.label(parsed,L("Invalid value"),theme.red,theme.smallFont,Align::Center);}
        }

        if(hasFifth) {
            auto presets=editFields(editArea.cutBottom(7).takeBottom(25),"Fifth presets");
            const auto fifth=rtt::interval(basis,"3/2");
            const bool tune=!busy && rtt::movable(status,fifth);
            const auto option=[&](Rect area,const char *name,double cents) {
                if(ui.button(name,area,plain,tune,mappingCents(cents,false,8)))attempt([&] {
                    e.selected="3/2";
                    store(rtt::solve(snapshot,rules,rtt::Adjustment{"3/2",cents}));
                });
            };
            const auto width=std::floor((presets.remaining()-18.f)/4.f);
            option(presets.next(width),"700¢",700.);
            option(presets.next(width),"18\\31",1200.*18./31.);
            option(presets.next(width),L("Quarter-comma"),300.*std::log2(5.));
            option(presets.rest(),L("Pure fifth"),1200.*std::log2(1.5));
        }
        form.spacing(3);
        const auto composer=form.row(70);
        draw.fill(composer,theme.panelAlt);
        draw.stroke(composer,theme.border);
        {
            const auto inner=composer.shrink(9,8);
            Row entry(inner.takeTop(25));
            ui.label(entry.next(121),L("Temper a comma"),theme.accent);
            const auto extra=entry.fromRight(107),add=entry.fromRight(121);
            const auto intervalWidth=std::floor((entry.remaining()-92)*.53f);
            ui.textField("comma",entry.next(intervalWidth),e.interval,"81/80   [−4 4 −1]",!busy);
            if(ui.button(L("Add slider"),extra,plain,!busy))attempt([&] {
                const auto monzo=rtt::interval(basis,e.interval);
                auto c=rules;
                for(const auto &s:rows)if(rtt::interval(basis,s)==monzo) {e.select(s);return;}
                c.watches.push_back(e.interval);
                auto next=snapshot;next.constraints=std::move(c);
                rtt::validate(next);e.selected=e.interval;store(std::move(next));
            });
            ui.label(entry.next(74),L("Preserve"),theme.textDim,0,Align::Center);
            std::vector<std::string> keep{L("Balanced")};
            keep.insert(keep.end(),rows.begin(),rows.end());
            int index=0;
            if(!rules.preserve.empty()) {
                const auto it=std::ranges::find(keep,rules.preserve);
                if(it==keep.end())keep.push_back(rules.preserve);
                index=int(std::ranges::find(keep,rules.preserve)-keep.begin());
            }
            if(ui.combo("preserve",entry.rest(),index,keep,!busy)) {
                auto next=snapshot;
                next.constraints->preserve=index==0?"":keep.at(index);
                store(std::move(next));
            }
            const auto tempered=[&](const std::string &preserve) {
                auto c=rules;
                c.commas.push_back(e.interval);c.preserve=preserve;
                std::optional<rtt::Adjustment> hold;
                if(!preserve.empty())hold=rtt::Adjustment{preserve,rtt::value(snapshot,rtt::interval(basis,preserve))};
                return rtt::solve(snapshot,c,hold);
            };
            if(ui.button(L("Temper"),add,plain,!busy))attempt([&] {
                auto next=tempered(rules.preserve);
                const bool redundant=next.matrix.size()==snapshot.matrix.size();
                store(std::move(next));
                if(redundant)e.notice=L("Redundant constraint. Rank is unchanged.");
            });
            // The preserve choice sets the initial point, never a hidden lock.
            const auto summary=inner.takeBottom(23);
            draw.hline(inner.x,inner.right(),summary.y-4,theme.separator);
            ui.checkbox(L("Show integer matrix"),summary.takeRight(171),e.showMatrix);
            const auto preview=summary.cutRight(177);
            const auto describe=[&](const std::string &text,Rgba color) {
                ui.label(preview,text,color,theme.smallFont);
                if(ui.hoverable(preview) && ui.font().measure(text,theme.smallFont)>preview.w)ui.tooltip(text);
            };
            if(!busy && !e.interval.empty())try {
                const auto key=rtt::interval(basis,e.interval);
                const auto size=rtt::value(snapshot,key);
                if(std::abs(size)>ratioEqualityCents || std::ranges::any_of(snapshot.matrix,[&](const auto &row){return mapMonzo(row,key).value()!=0;})) {
                    auto sample=tempered(rules.preserve);
                    describe(std::string(L("Preview"))+"   "+axesSummary(sample),theme.textDim);
                } else describe(L("Redundant constraint. Rank is unchanged."),theme.textDim);
            } catch(const std::exception &ex) {describe(explain(ex.what()),theme.yellow);}
        }
        if(e.showMatrix) {
            form.valueRow(L("Prime basis"),mappingNumbers(basis,"."));
            for(std::size_t j=0;j<snapshot.matrix.size();++j)
                form.valueRow("G"+std::to_string(j+1)+"   "+mappingCents(snapshot.generators[j],false,6),
                              "<"+mappingNumbers(snapshot.matrix[j])+"]");
        }
        if(!rules.commas.empty() || !rules.locks.empty() || !rules.watches.empty()) {
            form.heading(L("Active constraints"));
            const auto action=[&](std::string title,std::string text,const char *label,auto remove) {
                Row r(form.row(23));
                ui.label(r.next(152),title,theme.textDim);
                if(ui.button(L(label),r.fromRight(136),plain,!busy))attempt([&] {
                    auto c=rules;remove(c);
                    store(rtt::solve(snapshot,c));
                });
                ui.label(r.rest(),text,theme.text);
                if(ui.hoverable(r.rest()))ui.tooltip(text);
            };
            for(std::size_t i=0;i<rules.commas.size();++i) {
                ui.pushId(1000+i);
                action(L("Tempered"),rules.commas[i]+"   =   0¢"+(status.redundantCommas[i]?"   ·   "+std::string(L("Redundant")):""),
                    "Untemper",[&](RttConstraints &c){c.commas.erase(c.commas.begin()+i);});
                ui.popId();
            }
            for(std::size_t i=0;i<rules.locks.size();++i) {
                const auto &l=rules.locks[i];
                ui.pushId(2000+i);
                action(L(l.kind==RttLockKind::Pure?"Pure lock":l.kind==RttLockKind::Current?"Current lock":"Entered lock"),
                    l.interval+"   =   "+mappingCents(l.cents,false,7)+(l.expression.empty()?"":"    "+l.expression)+
                    (status.redundantLocks[i]?"   ·   "+std::string(L("Redundant")):""),
                    "Unlock",[&](RttConstraints &c){c.locks.erase(c.locks.begin()+i);});
                ui.popId();
            }
            for(std::size_t i=0;i<rules.watches.size();++i) {
                ui.pushId(3000+i);
                action(L("Extra slider"),rules.watches[i],"Remove",[&](RttConstraints &c){c.watches.erase(c.watches.begin()+i);});
                ui.popId();
            }
        }
        std::optional<float> reviewTop;
        if(e.impact) {
            const auto &impact=*e.impact;
            if(e.jumpToImpact) {
                e.jumpToImpact=false;
                reviewTop=form.used();
            }
            form.heading(std::string(L("Affected pitches"))+"   "+std::to_string(impact.pitches.size())+
                         "     ·     "+L("Frozen")+"   "+std::to_string(impact.frozen));
            for(const auto &msg:impact.issues)form.wrapped(explain(msg.c_str()),theme.red);
            for(const auto &c:impact.changes) {
                form.valueRow(c.interval,mappingCents(c.before,false,5)+"   →   "+mappingCents(c.after,false,5)+"    "+c.pattern);
                form.dim(std::string(L(c.binding==NominalBinding::SourceOnset?"Source onset":
                    c.binding==NominalBinding::Scheme?"Project mapping":"Target onset"))+"   ·   "+c.description);
                for(const auto &where:c.instances)form.dim(where);
            }
            for(const auto &c:impact.pitches) {
                form.valueRow(c.pattern,std::to_string(c.beforeHz)+" Hz    →    "+std::to_string(c.afterHz)+" Hz");
                form.dim(c.description);
                for(const auto &where:c.instances)form.dim(where);
            }
            if(impact.changes.empty() && impact.pitches.empty() && !impact.conflicts)form.dim(L("No remaining pitch changes."));
            for(const auto &msg:impact.closures)form.wrapped(msg,theme.green);
        }
        ui.endScroll(true);
        if(std::abs(e.height-form.used())>.5f){e.height=form.used();ui.requestRedraw();}
        // endScroll still clamps to the old extent on the first frame.
        if(reviewTop) {e.scroll=*reviewTop;ui.requestRedraw();}
        auto bottom=content.takeBottom(70+messageHeight);
        ui.dl().hline(bottom.x,bottom.right(),bottom.y,theme.separator);
        const auto message=bottom.takeTop(messageHeight).shrink(0,4);
        const std::string_view text=!e.error.empty()?std::string_view(e.error):
            !e.notice.empty()?std::string_view(e.notice):std::string_view(help);
        draw.pushClip(message);
        ui.textWrapped(message,text,!e.error.empty()?theme.red:!e.notice.empty()?theme.yellow:theme.textDim,theme.smallFont);
        draw.popClip();
        if(ui.hoverable(message) && ui.wrappedHeight(message.w,text,theme.smallFont)>message.h)ui.tooltip(text);
        const auto transport=bottom.cutTop(messageHeight).takeTop(38);
        draw.fill(transport,theme.panelDark);
        draw.stroke(transport,theme.border);
        Row monitor(transport.shrink(7,7));
        const auto &original=e.original && !e.original->table()?*e.original:snapshot;
        bool canCompare=false;
        if(e.original && !e.original->table())try {
            (void)rtt::interval(original.basis,e.selected);canCompare=true;
        } catch(const std::invalid_argument &) {}
        ui.label(monitor.next(123),std::to_string(int(std::round(document_.referenceHz*.5)))+" Hz  ·  "+e.selected,theme.textBright,0,Align::Center);
        if(intervalButton(monitor.next(92),IntervalSource::Original,canCompare))attempt([&]{listen(original,IntervalSource::Original);});
        const auto draftBox=monitor.next(115);
        if(intervalButton(draftBox,IntervalSource::Draft))attempt([&]{
            listen(e.draft);
            if(teaching && !guide_.markerPrompt)guide_.armed=true;
        });
        if(teaching && !guide_.armed)guideMarkerCue(draftBox,"Click Audition draft to hear the selected interval. Click again to stop.");
        const auto review=monitor.fromRight(175);
        if(ui.checkbox(L("Listen while dragging"),monitor.rest().cutLeft(5),e.listen) && !e.listen)releaseIntervalAudition();
        if(ui.button(L("Review affected links"),review,plain,!busy))attempt([&] {
            useRttDraft(marker,true);
            e.jumpToImpact=true;
            e.notice=std::string(L("Affected pitches"))+"   "+std::to_string(e.impact->pitches.size())+"    ·    "+
                L("Conflicts")+"   "+std::to_string(e.impact->conflicts);
        });
        Row buttons(bottom.takeBottom(25));
        const auto cancelBox=buttons.fromRight(98);
        if(ui.button(L("Cancel"),cancelBox))open=false;
        accept=ui.button(L("Use tuning"),buttons.fromRight(143),active,open && !busy);
        ui.label(buttons.rest(),L("Applies to this marker. The scale and keyboard grid stay unchanged."),theme.textDim,theme.smallFont);
        // The pointer for Cancel extends over the adjacent button.
        if(teaching) {
            if(guide_.armed)guideMarkerCue(cancelBox,"Compare the actual cents and deviation from JI. Click Cancel to discard this draft.");
            if(!guide_.cue.empty())markerGuideArrow(ui,guide_.cue);
            if(guide_.markerPrompt)ui.textWrapped(bounds.takeTop(banner).cutTop(27).cutBottom(5),
                L(guide_.markerPrompt),theme.text,theme.smallFont);
        }
    }
    ui.endModal();
    if(accept)try {
        useRttDraft(marker,false);
        releaseIntervalAudition();
        return;
    }catch(const std::exception &error){e.error=explain(error.what());ui.requestRedraw();}
    if(!open) {releaseIntervalAudition();page.rtt.reset();ui.requestRedraw();}
}
} // namespace cw
