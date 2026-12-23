// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "ui/AppShell.h"
#include <algorithm>
#include <charconv>
#include <cmath>
#include <cstdio>

namespace cw {
namespace {
std::string hexColor(std::uint32_t rgb) {
    char text[8];
    std::snprintf(text,sizeof(text),"#%06X",unsigned(rgb & 0xffffffu));
    return text;
}

std::optional<std::uint32_t> readHexColor(std::string_view text) {
    if(text.starts_with('#'))text.remove_prefix(1);
    if(text.size()!=3 && text.size()!=6)return {};
    std::uint32_t value=0;
    const auto result=std::from_chars(text.data(),text.data()+text.size(),value,16);
    if(result.ec!=std::errc{} || result.ptr!=text.data()+text.size())return {};
    if(text.size()==3)value=((value >> 8) * 17u << 16) | (((value >> 4) & 15u) * 17u << 8) | ((value & 15u) * 17u);
    return value;
}

void colorPositions(gui::Rgba color, float &hue, float &saturation, float &value) {
    const float r=gui::red(color)/255.f, g=gui::green(color)/255.f, b=gui::blue(color)/255.f;
    value=std::max({r,g,b});
    const float range=value-std::min({r,g,b});
    saturation=value==0?0:range/value;
    if(range==0)return;
    const float sector=value==r ? (g-b)/range : value==g ? (b-r)/range+2 : (r-g)/range+4;
    hue=sector/6;
    hue-=std::floor(hue);
}
} // namespace

void AppShell::setArrangementTrack(int row, ArrangementTrack track) {
    if(arrangementTrack(document_,row)==track)return;
    const auto before=document_;
    if(track==ArrangementTrack{})eraseArrangementTrack(document_,row);
    else storeArrangementTrack(document_,row,std::move(track));
    changed(before);
    g().requestRedraw();
}

void AppShell::toggleArrangementSolo(int row) {
    const auto before=document_;
    auto &solos=document_.arrangementSoloRows;
    const auto at=std::ranges::lower_bound(solos,row);
    if(at!=solos.end() && *at==row)solos.erase(at);
    else solos.insert(at,row);
    changed(before);
    g().requestRedraw();
}

void AppShell::setArrangementColor(const ArrangementColorTarget &target, std::optional<std::uint32_t> color) {
    if (!target.trackRows.empty()) {
        auto before = document_;
        for (const int row : target.trackRows) {
            auto track = arrangementTrack(document_, row);
            track.color = color;
            track.automaticColor = !color;
            if (track == ArrangementTrack{}) eraseArrangementTrack(document_, row);
            else storeArrangementTrack(document_, row, std::move(track));
        }
        changed(std::move(before));
        g().requestRedraw();
        return;
    }
    if(target.row>=0) {
        auto track=arrangementTrack(document_,target.row);
        track.color=color;
        track.automaticColor=!color;
        setArrangementTrack(target.row,std::move(track));
        return;
    }
    if (!target.pickerIds.empty()) {
        auto before = document_;
        for (const auto &id : target.pickerIds) {
            if (target.automationId) {
                if (id.empty()) {
                    if (!document_.tempo.empty()) document_.tempoAutomationColor = color;
                } else if (const auto lane = std::ranges::find(document_.automation, id, &AutomationLane::id);
                           lane != document_.automation.end()) {
                    lane->clipColor = color;
                }
            } else if (const auto pattern = std::ranges::find(document_.patterns, id, &Pattern::id);
                       pattern != document_.patterns.end()) {
                pattern->clipColor = color;
            }
        }
        changed(std::move(before));
        g().requestRedraw();
        return;
    }
    if(target.automationId) {
        auto *slot = &document_.tempoAutomationColor;
        if(!target.automationId->empty()) {
            const auto lane = std::ranges::find(document_.automation, *target.automationId, &AutomationLane::id);
            if(lane == document_.automation.end())return;
            slot = &lane->clipColor;
        } else if(document_.tempo.empty())return;
        if(*slot == color)return;
        auto before = document_;
        *slot = color;
        changed(std::move(before));
        g().requestRedraw();
        return;
    }
    const auto pattern=std::ranges::find(document_.patterns,target.patternId,&Pattern::id);
    if(pattern==document_.patterns.end() || pattern->clipColor==color)return;
    const auto before=document_;
    pattern->clipColor=color;
    changed(before);
    g().requestRedraw();
}

void AppShell::arrangementColorMenu(const ArrangementColorTarget &target, gui::Rgba preview,
                                    std::optional<std::uint32_t> overrideColor, bool editable) {
    if(!g().beginMenu(L(target.row >= 0 ? "Track color" : target.automationId ? "Automation color" : target.audio ? "Audio clip color" : "Pattern color"),editable,224))return;
    const auto &theme=g().theme();
    if(g().menuItem(L(target.row>=0?"Automatic track color":target.automationId?"Automatic clip color":"Follow track color"),{},!overrideColor) && (overrideColor || !target.pickerIds.empty() || !target.trackRows.empty()))
        setArrangementColor(target,std::nullopt);
    constexpr std::size_t columns=8;
    for(std::size_t first=0;first<theme.clipColors.size();first+=columns) {
        const auto row=g().menuRow(25);
        const float width=row.w/float(columns);
        for(std::size_t i=0;i<columns && first+i<theme.clipColors.size();++i) {
            const gui::Rect cell{row.x+float(i)*width+2,row.y+2,width-4,row.h-4};
            const auto choice=theme.clipColors[first+i];
            const auto rgb=choice & 0xffffffu;
            const auto input=g().behavior(g().id(std::uint64_t(first+i+1)),cell,editable);
            g().dl().roundFill(cell,2,input.hovered?gui::lighten(choice,.16f):choice);
            if(overrideColor==rgb || input.hovered)g().dl().roundStroke(cell,2,theme.textBright);
            if(input.hovered)g().tooltip(hexColor(rgb));
            if(input.clicked) {
                setArrangementColor(target,rgb);
                g().closeAllPopups();
            }
        }
    }
    if(g().menuItem(L("Custom color..."),{},false,editable)) {
        ArrangementColorDraft draft{target,hexColor(preview),0,0,0};
        colorPositions(preview,draft.hue,draft.saturation,draft.value);
        arrangementColorDraft_=std::move(draft);
    }
    g().endMenu();
}

void AppShell::arrangementEditPanels() {
    if((!playlistWin_.open && !rackWin_.open) || pendingProjectPopup_ || recordingOwnsTimeline() || exportFuture_.valid()) {
        arrangementColorDraft_.reset();
        arrangementRenameDraft_.reset();
        arrangementDeleteRow_.reset();
        return;
    }
    if(arrangementColorDraft_) {
        auto &draft=*arrangementColorDraft_;
        bool open=true, apply=false;
        auto color=readHexColor(draft.hex);
        if(g().beginModal("arrangement-color",L(draft.target.row>=0?"Track color":"Pattern color"),370,303,&open)) {
            const auto content=g().windowContent().shrink(12);
            const auto square=content.takeTop(156);
            const auto spectrum=content.cutTop(164).takeTop(18);
            const auto mouse=g().mouse();
            auto &dl=g().dl();
            constexpr int columns=48;
            const float width=square.w/columns;
            for(int i=0;i<columns;++i) {
                const float fraction=float(i)/(columns-1);
                dl.gradient({square.x+i*width,square.y,width+1,square.h},gui::hsv(draft.hue,fraction,1.f),gui::rgba(0,0,0));
                dl.fill({spectrum.x+i*width,spectrum.y,width+1,spectrum.h},gui::hsv(fraction,1.f,1.f));
            }
            const auto sv=g().behavior(g().id("saturation-value"),square);
            const auto hue=g().behavior(g().id("hue"),spectrum);
            if(sv.pressed || sv.held || hue.pressed || hue.held) {
                if(sv.pressed || sv.held) {
                    draft.saturation=std::clamp((mouse.x-square.x)/square.w,0.f,1.f);
                    draft.value=1.f-std::clamp((mouse.y-square.y)/square.h,0.f,1.f);
                } else draft.hue=std::clamp((mouse.x-spectrum.x)/spectrum.w,0.f,1.f);
                draft.hex=hexColor(gui::hsv(draft.hue,draft.saturation,draft.value));
                color=readHexColor(draft.hex);
            }
            const gui::Vec2 cross{square.x+draft.saturation*square.w,square.y+(1-draft.value)*square.h};
            dl.ring(cross,5,gui::rgba(0,0,0),3);
            dl.ring(cross,5,gui::rgba(255,255,255),1);
            const float hueX=spectrum.x+draft.hue*spectrum.w;
            dl.stroke({hueX-2,spectrum.y,4,spectrum.h},gui::rgba(255,255,255),1);
            gui::Row field(content.cutTop(192).takeTop(24),8);
            g().label(field.next(82),L("Hex color"));
            if(g().textField("hex",field.next(130),draft.hex,"#RRGGBB")) {
                color=readHexColor(draft.hex);
                if(color)colorPositions(*color,draft.hue,draft.saturation,draft.value);
            }
            if(color)dl.roundFill(field.rest(),3,0xff000000u|*color);
            gui::Row buttons(content.takeBottom(25));
            if(g().button(L("Cancel"),buttons.fromRight(84),gui::ButtonStyle::Normal,open))open=false;
            apply=open && color.has_value() &&
                (g().button(L("Apply"),buttons.fromRight(92),gui::ButtonStyle::Accent) ||
                 (g().keyDownAny(gui::Key::Enter) && !g().ctrl() && !g().alt()));
        }
        g().endModal();
        if(apply)setArrangementColor(draft.target,color);
        if(apply || !open)arrangementColorDraft_.reset();
    }
    if(arrangementRenameDraft_) {
        auto &draft=*arrangementRenameDraft_;
        bool open=true, apply=false;
        if(g().beginModal("arrangement-rename",L("Rename arrangement track"),380,113,&open)) {
            const auto content=g().windowContent().shrink(12);
            gui::Row row(content.takeTop(24));
            g().label(row.next(62),L("Name"));
            if(draft.focus){g().focus(g().id("track-name"));draft.focus=false;}
            if(g().keyDownAny(gui::Key::Escape))open=false;
            g().textField("track-name",row.rest(),draft.text,{},open);
            gui::Row buttons(content.takeBottom(25));
            if(g().button(L("Cancel"),buttons.fromRight(84),gui::ButtonStyle::Normal,open))open=false;
            apply=open && draft.text.size()<=256 &&
                (g().button(L("Rename"),buttons.fromRight(92),gui::ButtonStyle::Accent) ||
                 (g().keyDownAny(gui::Key::Enter) && !g().ctrl() && !g().alt()));
        }
        g().endModal();
        if(apply) {
            auto track=arrangementTrack(document_,draft.row);
            track.name=draft.text;
            setArrangementTrack(draft.row,std::move(track));
        }
        if(apply || !open)arrangementRenameDraft_.reset();
    }
    if(arrangementDeleteRow_) {
        bool open=true, remove=false;
        if(g().beginModal("arrangement-delete-row",L("Delete arrangement track?"),440,127,&open)) {
            const auto content=g().windowContent().shrink(12);
            g().textWrapped(content.takeTop(42),L("This removes clips on this track. Ctrl+Z restores them."));
            gui::Row buttons(content.takeBottom(25));
            if(g().button(L("Cancel"),buttons.fromRight(84),gui::ButtonStyle::Normal,open))open=false;
            remove=open && g().button(L("Delete"),buttons.fromRight(92),gui::ButtonStyle::Danger);
        }
        g().endModal();
        if(remove)removeArrangementRow(*arrangementDeleteRow_);
        if(remove || !open)arrangementDeleteRow_.reset();
    }
}
} // namespace cw
