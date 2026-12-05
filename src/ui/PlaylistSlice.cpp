// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "ui/AppShell.h"
#include "core/ClipSourceWindow.h"
#include <algorithm>
#include <cmath>
namespace cw {
void AppShell::playlistSlice(gui::Rect grid,float rowHeight,int firstRow,int rowCount,bool enabled){
    const auto press=g().behavior(g().id("playlist-slice-gesture"),grid,enabled);
    if(!enabled || grid.empty() || rowCount<=firstRow || g().focusLost() || g().modalOpen()){
        playlistSliceStart_.reset();
        return;
    }
    if(press.hovered || playlistSliceStart_)g().setCursor(gui::Cursor::Crosshair);
    if(press.pressed && grid.contains(g().leftPressPosition()))playlistSliceStart_=g().leftPressPosition();
    if(!playlistSliceStart_)return;
    if(!press.held && !press.released){playlistSliceStart_.reset();return;}
    const auto mouse=g().mouse();
    const auto end=gui::Vec2{std::clamp(mouse.x,grid.x,grid.right()),std::clamp(mouse.y,grid.y,grid.bottom())};
    const auto start=*playlistSliceStart_;
    if(press.released)playlistSliceStart_.reset();
    const float top=std::min(start.y,end.y),bottom=std::max(start.y,end.y);
    const bool horizontal=std::abs(end.y-start.y)<.001f;
    const int first=std::max(firstRow,firstRow+int(std::floor((top-grid.y)/rowHeight)));
    const int last=std::min(rowCount-1,firstRow+int(std::floor((std::nextafter(bottom,top)-grid.y)/rowHeight)));
    std::vector<Beat> rowBeats;
    for(int row=first;row<=last;++row){
        // A partial endpoint row uses the closest point on the gesture to its centre.
        const float center=std::clamp(grid.y+(float(row-firstRow)+.5f)*rowHeight,top,bottom);
        const float x=horizontal?end.x:std::lerp(start.x,end.x,(center-start.y)/(end.y-start.y));
        rowBeats.push_back(Beat::fromDouble(std::clamp(playlistBeatAt(x),0.,1000000.)));
    }
    auto &draw=g().dl();
    const auto &theme=g().theme();
    const auto xAt=[&](double beat){return grid.x+float(beat-playlistFirstBeat_)*playlistBeatWidth_;};
    std::vector<std::pair<std::size_t,Beat>> cuts;
    draw.pushClip(grid);
    for(std::size_t i=0;i<document_.clips.size();++i){
        const auto &clip=document_.clips[i];
        const auto row=clip.row;
        if(row<first || row>last)continue;
        const auto at=rowBeats[std::size_t(row-first)];
        const auto offset=beatDifference(at,clip.start);
        if(offset.whole<0 || (!offset.whole && !offset.numerator) ||
           !beatDifferenceLess(offset,beatDifference(clip.length,Beat{})))continue;
        cuts.emplace_back(i,at);
        const float y=grid.y+float(row-firstRow)*rowHeight+2;
        const float left=xAt(clip.start.value()),right=xAt(clip.start.value()+clip.length.value());
        draw.roundStroke({left,y,right-left,rowHeight-5},2,gui::withAlpha(theme.yellow,.7f));
        draw.vline(xAt(at.value()),y,y+rowHeight-5,theme.yellow,2);
    }
    draw.line(start,end,theme.playhead,2);
    draw.circle(start,3,theme.playhead);
    draw.circle(end,3,theme.playhead);
    draw.popClip();
    if(!press.released || cuts.empty())return;
    try{
        auto next=document_;
        std::vector<Clip> replacement;
        replacement.reserve(next.clips.size()+cuts.size());
        auto cut=cuts.begin();
        for(std::size_t i=0;i<next.clips.size();++i){
            if(cut==cuts.end() || cut->first!=i){replacement.push_back(std::move(next.clips[i]));continue;}
            auto [left,right]=sliceClip(next.clips[i],cut->second);
            replacement.push_back(std::move(left));
            replacement.push_back(std::move(right));
            ++cut;
        }
        next.clips=std::move(replacement);
        validate(next);
        auto before=std::exchange(document_,std::move(next));
        changed(std::move(before));
    }catch(const std::exception &error){status_=L(error.what());}
    g().requestRedraw();
}
} // namespace cw
