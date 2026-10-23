// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "ui/AppShell.h"
#include "core/NoteCurveEdit.h"
#include "core/NotePitchCurve.h"
#include <imgui.h>
#include <algorithm>
#include <cmath>
#include <cstdio>
namespace cw {
void AppShell::finishExpressionEdit(){if(expressionBefore_){auto before=std::move(*expressionBefore_);expressionBefore_.reset();changed(std::move(before));}}
void AppShell::expressionEditorPanel(){
    if(!expressionEditorOpen_){finishExpressionEdit();return;}
    ImGui::SetNextWindowSize(ImVec2(720,580),ImGuiCond_FirstUseEver);
    if(!ImGui::Begin(L("Note expression curves"),&expressionEditorOpen_)){ImGui::End();if(!expressionEditorOpen_)finishExpressionEdit();return;}
    auto *note=selectedNote();
    if(!note){finishExpressionEdit();ImGui::TextUnformatted(L("Select a note."));ImGui::End();return;}
    if(expressionNoteId_!=note->id){finishExpressionEdit();expressionNoteId_=note->id;expressionPoint_=-1;expressionBeat_=0;expressionValue_=0;}
    const bool blocked=bool(recorder_) || bool(midiTake_) || bool(pluginTake_) || exportFuture_.valid();
    ImGui::BeginDisabled(blocked);
    const char *types[]{L("Pitch curve"),L("Pressure curve"),L("Brightness curve")};
    ImGui::BeginDisabled(bool(expressionBefore_));
    if(ImGui::Combo(L("Expression"),&expressionType_,types,3)){expressionPoint_=-1;expressionBeat_=0;expressionValue_=expressionType_==2?64./127:0;}
    ImGui::EndDisabled();
    const auto type=static_cast<NoteCurveType>(expressionType_);
    if(type==NoteCurveType::Pitch){ImGui::InputDouble(L("Pitch display range / cents"),&expressionPitchRange_,100,1200,"%.1f");expressionPitchRange_=std::isfinite(expressionPitchRange_)?std::clamp(expressionPitchRange_,1.,12800.):1200;}
    ImGui::TextDisabled("%s",L("Click to draw, drag points, right click to delete."));
    visitNoteCurve(*note,type,[&](auto &curve){
        const double span=expressionBefore_?expressionDragSpan_:std::max(.25,std::max(note->duration.value(),curve.empty()?0.:curve.back().at.value()));
        const double low=type==NoteCurveType::Pitch?-expressionPitchRange_:0,high=type==NoteCurveType::Pitch?expressionPitchRange_:1;
        ImGui::InvisibleButton("##expression-canvas",ImVec2(std::max(240.f,ImGui::GetContentRegionAvail().x),240),ImGuiButtonFlags_MouseButtonLeft|ImGuiButtonFlags_MouseButtonRight);
        const auto min=ImGui::GetItemRectMin(),max=ImGui::GetItemRectMax();const ImVec2 a(min.x+44,min.y+12),b(max.x-8,max.y-24);
        expressionCanvasBox_={a.x,a.y,b.x,b.y};
        auto screen=[&](double at,double value){return ImVec2(a.x+float(at/span)*(b.x-a.x),b.y-float((value-low)/(high-low))*(b.y-a.y));};
        auto *draw=ImGui::GetWindowDrawList();draw->AddRectFilled(min,max,ImGui::GetColorU32(ImGuiCol_FrameBg),4);
        for(int i=0;i<=4;++i){const auto y=a.y+(b.y-a.y)*i/4;draw->AddLine(ImVec2(a.x,y),ImVec2(b.x,y),ImGui::GetColorU32(ImGuiCol_Border));char label[32];std::snprintf(label,sizeof(label),"%.2f",high-(high-low)*i/4);draw->AddText(ImVec2(min.x+3,y-6),ImGui::GetColorU32(ImGuiCol_TextDisabled),label);}
        for(int i=0;i<=8;++i){const auto x=a.x+(b.x-a.x)*i/8;draw->AddLine(ImVec2(x,a.y),ImVec2(x,b.y),ImGui::GetColorU32(ImGuiCol_Border));}
        auto curveAt=[&](double at){return noteCurveValueAt(curve,at,type==NoteCurveType::Brightness?64./127:0.,[](const auto &p){return curvePointValue(p);});};
        auto previous=screen(0,curveAt(0));draw->PushClipRect(a,b,true);
        bool previousStep=false;for(const auto &point:curve){const auto pos=screen(point.at.value(),curvePointValue(point));if(previousStep){const ImVec2 corner(pos.x,previous.y);draw->AddLine(previous,corner,ImGui::GetColorU32(ImGuiCol_CheckMark),2);draw->AddLine(corner,pos,ImGui::GetColorU32(ImGuiCol_CheckMark),2);}else draw->AddLine(previous,pos,ImGui::GetColorU32(ImGuiCol_CheckMark),2);previous=pos;previousStep=point.stepToNext;}
        draw->AddLine(previous,screen(span,curveAt(span)),ImGui::GetColorU32(ImGuiCol_CheckMark),2);
        for(std::size_t i=0;i<curve.size();++i)draw->AddCircleFilled(screen(curve[i].at.value(),curvePointValue(curve[i])),int(i)==expressionPoint_?6.f:4.f,ImGui::GetColorU32(ImGuiCol_CheckMark));
        draw->PopClipRect();char extent[64];std::snprintf(extent,sizeof(extent),"0 - %.3f",span);draw->AddText(ImVec2(a.x,b.y+6),ImGui::GetColorU32(ImGuiCol_TextDisabled),extent);
        const auto mouse=ImGui::GetIO().MousePos;
        auto nearest=[&]{int found=-1;float distance=100;for(std::size_t i=0;i<curve.size();++i){const auto point=screen(curve[i].at.value(),curvePointValue(curve[i]));const auto d=(point.x-mouse.x)*(point.x-mouse.x)+(point.y-mouse.y)*(point.y-mouse.y);if(d<distance){distance=d;found=int(i);}}return found;};
        auto fromMouse=[&]{return std::pair{std::clamp(double((mouse.x-a.x)/(b.x-a.x))*span,0.,span),std::clamp(low+double((b.y-mouse.y)/(b.y-a.y))*(high-low),low,high)};};
        auto details=[&]{if(expressionPoint_>=0 && std::size_t(expressionPoint_)<curve.size()){expressionBeat_=curve[expressionPoint_].at.value();expressionValue_=curvePointValue(curve[expressionPoint_]);}};
        if(!blocked && ImGui::IsItemHovered() && ImGui::IsMouseClicked(0)){
            stop();expressionBefore_=document_;expressionDragSpan_=span;expressionPoint_=nearest();
            if(expressionPoint_<0){auto [at,value]=fromMouse();const auto beat=Beat::fromDouble(at);if(insertNoteCurvePoint(*note,type,beat,value)){const auto found=std::lower_bound(curve.begin(),curve.end(),beat.value(),[](const auto &p,double t){return p.at.value()<t;});expressionPoint_=int(found-curve.begin());}else status_="Invalid curve point or curve capacity reached.";}
            details();
        }
        if(!blocked && expressionBefore_ && ImGui::IsItemActive() && ImGui::IsMouseDown(0) && expressionPoint_>=0 && std::size_t(expressionPoint_)<curve.size()){
            auto [at,value]=fromMouse();const auto index=std::size_t(expressionPoint_);const auto first=index?curve[index-1].at.value()+1e-6:0.;const auto last=index+1<curve.size()?curve[index+1].at.value()-1e-6:span;
            if(first<=last)setNoteCurvePoint(*note,type,index,Beat::fromDouble(std::clamp(at,first,last)),value);details();editCommitted_=true;
        }
        if(expressionBefore_ && ImGui::IsMouseReleased(0))finishExpressionEdit();
        if(!blocked && ImGui::IsItemHovered() && ImGui::IsMouseClicked(1)){const auto index=nearest();if(index>=0){stop();auto before=document_;eraseNoteCurvePoint(*note,type,std::size_t(index));expressionPoint_=-1;changed(std::move(before));}}
        ImGui::BeginDisabled(bool(expressionBefore_));
        ImGui::SetNextItemWidth(150);ImGui::InputDouble(L("Relative beat"),&expressionBeat_,.25,1,"%.6f");ImGui::SameLine();ImGui::SetNextItemWidth(150);ImGui::InputDouble(L(type==NoteCurveType::Pitch?"Value / cents":"Value / normalized"),&expressionValue_,0,0,"%.6f");
        auto commit=[&](auto command){if(!std::isfinite(expressionBeat_) || expressionBeat_<0 || expressionBeat_>1000000){status_="Invalid curve point or curve capacity reached.";return;}stop();auto before=document_;if(command())changed(std::move(before));else status_="Invalid curve point or curve capacity reached.";};
        if(ImGui::Button(L("Add point")))commit([&]{const auto ok=insertNoteCurvePoint(*note,type,Beat::fromDouble(expressionBeat_),expressionValue_);if(ok)expressionPoint_=-1;return ok;});
        ImGui::SameLine();ImGui::BeginDisabled(expressionPoint_<0);
        if(ImGui::Button(L("Apply point")))commit([&]{return setNoteCurvePoint(*note,type,std::size_t(expressionPoint_),Beat::fromDouble(expressionBeat_),expressionValue_);});
        {const auto x=ImGui::GetItemRectMin(),y=ImGui::GetItemRectMax();expressionApplyBox_={x.x,x.y,y.x,y.y};}
        ImGui::SameLine();if(ImGui::Button(L("Remove point")))commit([&]{const auto ok=eraseNoteCurvePoint(*note,type,std::size_t(expressionPoint_));expressionPoint_=-1;return ok;});ImGui::EndDisabled();
        ImGui::SameLine();if(ImGui::Button(L("Clear curve")))commit([&]{curve.clear();expressionPoint_=-1;return true;});
        if(expressionPoint_>=0 && std::size_t(expressionPoint_)<curve.size()){bool step=curve[expressionPoint_].stepToNext;if(ImGui::Checkbox(L("Hold value until next point"),&step)){stop();auto before=document_;curve[expressionPoint_].stepToNext=step;changed(std::move(before));}}
        ImGui::SetNextItemWidth(150);ImGui::InputDouble(L("Scale curve time"),&expressionScale_,.1,1,"%.3f");ImGui::SameLine();
        if(ImGui::Button(L("Apply time scale")))commit([&]{const auto ok=scaleNoteCurveTime(*note,type,expressionScale_);if(ok)details();return ok;});
        {const auto x=ImGui::GetItemRectMin(),y=ImGui::GetItemRectMax();expressionScaleBox_={x.x,x.y,y.x,y.y};}
        if(ImGui::BeginTable("##expression-points",3,ImGuiTableFlags_Borders|ImGuiTableFlags_RowBg|ImGuiTableFlags_ScrollY,ImVec2(0,130))){ImGui::TableSetupColumn("#");ImGui::TableSetupColumn(L("Relative beat"));ImGui::TableSetupColumn(L("Value"));ImGui::TableHeadersRow();ImGuiListClipper clipper;clipper.Begin(int(curve.size()));while(clipper.Step())for(int i=clipper.DisplayStart;i<clipper.DisplayEnd;++i){ImGui::PushID(i);ImGui::TableNextRow();ImGui::TableNextColumn();const auto label=std::to_string(i+1);if(ImGui::Selectable(label.c_str(),expressionPoint_==i,ImGuiSelectableFlags_SpanAllColumns)){expressionPoint_=i;details();}ImGui::TableNextColumn();ImGui::Text("%.6f",curve[i].at.value());ImGui::TableNextColumn();ImGui::Text("%.6f",curvePointValue(curve[i]));ImGui::PopID();}ImGui::EndTable();}
        ImGui::EndDisabled();return true;
    });
    ImGui::EndDisabled();ImGui::End();if(!expressionEditorOpen_)finishExpressionEdit();
}
}
