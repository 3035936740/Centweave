// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "ui/AppShell.h"
#include "core/NoteCurveEdit.h"
#include "core/NotePitchCurve.h"
#include <algorithm>
#include <cmath>
#include <cstdio>
namespace cw {
using gui::Rect;
using gui::Vec2;
void AppShell::finishExpressionEdit(){if(expressionBefore_){auto before=std::move(*expressionBefore_);expressionBefore_.reset();changed(std::move(before));}}
void AppShell::expressionEditorPanel(){
    if(!expressionEditorOpen_){finishExpressionEdit();return;}
    auto f=dialog("expression",L("Note expression curves"),expressionEditorOpen_,640,600);
    if(f){
        const auto &t=g().theme();
        auto *note=selectedNote();
        if(!note){finishExpressionEdit();f->dim(L("Select a note."));}
        else{
        if(expressionNoteId_!=note->id){finishExpressionEdit();expressionNoteId_=note->id;expressionPoint_=-1;expressionBeat_=0;expressionValue_=0;}
        const bool blocked=bool(recorder_) || bool(midiTake_) || bool(pluginTake_) || exportFuture_.valid();
        f->pushDisabled(blocked);
        f->pushDisabled(bool(expressionBefore_));
        if(f->combo(L("Expression"),expressionType_,{L("Pitch curve"),L("Pressure curve"),L("Brightness curve"),L("Note volume curve")})){expressionPoint_=-1;expressionBeat_=0;expressionValue_=expressionType_==3?1.:expressionType_==2?64./127:0;}
        f->popDisabled();
        const auto type=static_cast<NoteCurveType>(expressionType_);
        auto prepareCurveEdit=[&]{
            const auto source=std::find_if(document_.channels.begin(),document_.channels.end(),[&](const auto &channel){return channel.id==note->channelId;});
            if(type==NoteCurveType::Volume || source==document_.channels.end() || source->kind!="sf2")stop();
        };
        if(type==NoteCurveType::Pitch)f->number(L("Pitch display range / cents"),expressionPitchRange_,1,25600,100,"%.1f");
        f->dim(L("Click to draw, drag points, right click to delete."));
        visitNoteCurve(*note,type,[&](auto &curve){
            const double span=expressionBefore_?expressionDragSpan_:std::max(.25,std::max(note->duration.value(),curve.empty()?0.:curve.back().at.value()));
            const double low=type==NoteCurveType::Pitch?-expressionPitchRange_:0,high=type==NoteCurveType::Pitch?expressionPitchRange_:1;
            const Rect canvas=f->row(240);
            const Rect plot{canvas.x+48,canvas.y+12,canvas.w-56,canvas.h-36};
            auto &dl=g().dl();
            dl.fill(canvas,t.lcd);
            dl.stroke(canvas,t.border);
            auto screen=[&](double at,double value){return Vec2{plot.x+float(at/span)*plot.w,plot.bottom()-float((value-low)/(high-low))*plot.h};};
            for(int i=0;i<=4;++i){
                const float y=plot.y+plot.h*float(i)/4;
                dl.hline(plot.x,plot.right(),std::floor(y),t.lcdGhost);
                char label[32];std::snprintf(label,sizeof(label),"%.2f",high-(high-low)*i/4);
                dl.text(g().font(),canvas.x+4,y-7,label,t.lcdLabel,t.smallFont);
            }
            for(int i=0;i<=8;++i)dl.vline(std::floor(plot.x+plot.w*float(i)/8),plot.y,plot.bottom(),t.lcdGhost);
            auto curveAt=[&](double at){return noteCurveValueAt(curve,at,type==NoteCurveType::Volume?1.:type==NoteCurveType::Brightness?64./127:0.,[](const auto &p){return curvePointValue(p);});};
            dl.pushClip(plot.grow(6));
            Vec2 previous=screen(0,curveAt(0));
            bool previousStep=false;
            for(const auto &point:curve){
                const auto pos=screen(point.at.value(),curvePointValue(point));
                if(previousStep){const Vec2 corner{pos.x,previous.y};dl.line(previous,corner,t.lcdText,2);dl.line(corner,pos,t.lcdText,2);}
                else dl.line(previous,pos,t.lcdText,2);
                previous=pos;previousStep=point.stepToNext;
            }
            dl.line(previous,screen(span,curveAt(span)),t.lcdText,2);
            for(std::size_t i=0;i<curve.size();++i){
                const auto p=screen(curve[i].at.value(),curvePointValue(curve[i]));
                const bool on=int(i)==expressionPoint_;
                dl.circle(p,on?6.f:4.f,on?t.accent:t.lcdText);
            }
            dl.popClip();
            char extent[64];std::snprintf(extent,sizeof(extent),"0 - %.3f",span);
            dl.text(g().font(),plot.x,plot.bottom()+6,extent,t.lcdLabel,t.smallFont);
            const auto mouse=g().mouse();
            auto nearest=[&]{int found=-1;float distance=100;for(std::size_t i=0;i<curve.size();++i){const auto point=screen(curve[i].at.value(),curvePointValue(curve[i]));const auto d=(point.x-mouse.x)*(point.x-mouse.x)+(point.y-mouse.y)*(point.y-mouse.y);if(d<distance){distance=d;found=int(i);}}return found;};
            auto fromMouse=[&]{return std::pair{std::clamp(double((mouse.x-plot.x)/plot.w)*span,0.,span),std::clamp(low+double((plot.bottom()-mouse.y)/plot.h)*(high-low),low,high)};};
            auto details=[&]{if(expressionPoint_>=0 && std::size_t(expressionPoint_)<curve.size()){expressionBeat_=curve[std::size_t(expressionPoint_)].at.value();expressionValue_=curvePointValue(curve[std::size_t(expressionPoint_)]);}};
            const auto press=g().behavior(g().id("expression-canvas"),canvas,!blocked);
            if(press.hovered)g().setCursor(gui::Cursor::Crosshair);
            if(press.pressed){
                prepareCurveEdit();expressionBefore_=document_;expressionDragSpan_=span;expressionPoint_=nearest();
                if(expressionPoint_<0){auto [at,value]=fromMouse();const auto beat=Beat::fromDouble(at);if(insertNoteCurvePoint(*note,type,beat,value)){const auto found=std::lower_bound(curve.begin(),curve.end(),beat.value(),[](const auto &p,double v){return p.at.value()<v;});expressionPoint_=int(found-curve.begin());}else status_="Invalid curve point or curve capacity reached.";}
                details();
            }
            if(expressionBefore_ && press.held && expressionPoint_>=0 && std::size_t(expressionPoint_)<curve.size()){
                auto [at,value]=fromMouse();const auto index=std::size_t(expressionPoint_);const auto first=index?curve[index-1].at.value()+1e-6:0.;const auto last=index+1<curve.size()?curve[index+1].at.value()-1e-6:span;
                if(first<=last)setNoteCurvePoint(*note,type,index,Beat::fromDouble(std::clamp(at,first,last)),value);
                details();editCommitted_=true;
            }
            if(expressionBefore_ && !g().down(0))finishExpressionEdit();
            if(press.rightClicked && !blocked){const auto index=nearest();if(index>=0){prepareCurveEdit();auto before=document_;eraseNoteCurvePoint(*note,type,std::size_t(index));expressionPoint_=-1;changed(std::move(before));}}
            f->pushDisabled(bool(expressionBefore_));
            f->number(L("Relative beat"),expressionBeat_,0,1000000,.25,"%.6f");
            bool invalidPitch=false;
            if(type==NoteCurveType::Pitch)
                pitchOffsetField(*f,"Value",expressionValue_,-1e6,1e6,1,"%.6f","¢",0.,&invalidPitch);
            else f->number(L("Value / normalized"),expressionValue_,-1e6,1e6,.01,"%.6f");
            auto commit=[&](auto command){prepareCurveEdit();auto before=document_;if(command())changed(std::move(before));else status_="Invalid curve point or curve capacity reached.";};
            f->pushDisabled(invalidPitch);
            if(f->button(L("Add point")))commit([&]{const auto ok=insertNoteCurvePoint(*note,type,Beat::fromDouble(expressionBeat_),expressionValue_);if(ok)expressionPoint_=-1;return ok;});
            f->popDisabled();
            f->sameLine();
            f->pushDisabled(invalidPitch || expressionPoint_<0);
            if(f->button(L("Apply point")))commit([&]{return setNoteCurvePoint(*note,type,std::size_t(expressionPoint_),Beat::fromDouble(expressionBeat_),expressionValue_);});
            f->popDisabled();
            f->sameLine();
            f->pushDisabled(expressionPoint_<0);
            if(f->button(L("Remove point")))commit([&]{const auto ok=eraseNoteCurvePoint(*note,type,std::size_t(expressionPoint_));expressionPoint_=-1;return ok;});
            f->popDisabled();
            f->sameLine();
            if(f->button(L("Clear curve")))commit([&]{curve.clear();expressionPoint_=-1;return true;});
            if(expressionPoint_>=0 && std::size_t(expressionPoint_)<curve.size()){bool step=curve[std::size_t(expressionPoint_)].stepToNext;if(f->checkbox(L("Hold value until next point"),step)){prepareCurveEdit();auto before=document_;curve[std::size_t(expressionPoint_)].stepToNext=step;changed(std::move(before));}}
            f->number(L("Scale curve time"),expressionScale_,.001,1000,.1,"%.3f");
            if(f->button(L("Apply time scale")))commit([&]{const auto ok=scaleNoteCurveTime(*note,type,expressionScale_);if(ok)details();return ok;});
            for(std::size_t i=0;i<curve.size() && i<200;++i){
                gui::Gui::Scope scope(g(),std::uint64_t(i));
                char label[96];std::snprintf(label,sizeof(label),"%zu    %.6f    %.6f##point",i+1,curve[i].at.value(),curvePointValue(curve[i]));
                if(f->selectable(label,expressionPoint_==int(i))){expressionPoint_=int(i);details();}
            }
            f->popDisabled();
            return true;
        });
        f->popDisabled();
        }
    }
    endDialog("expression",f,600);
    if(!expressionEditorOpen_)finishExpressionEdit();
}
}
