// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "ui/NotePreviewGeometry.h"
#include <iostream>
#include <stdexcept>
#include <unordered_set>
using namespace cw;
int main(){try{
    std::vector<Note> notes;notes.reserve(100000);double reference=440;NotePreviewIndex index;NotePreviewGeometry cache;
    for(unsigned i=0;i<100000;++i){Note n;n.id=std::to_string(i);n.channelId=i%3?"a":"b";n.start=Beat::fromDouble(i*.02);n.duration=Beat::fromDouble(.08);n.pitch={PitchBinding::AbsoluteHz,440*std::exp2((int(i%29)-12)/12.)};notes.push_back(n);}
    auto expected=[&](const std::string &channel,gui::Rect preview,double beats,gui::Rect clip,std::optional<gui::Rect> cover){
        struct Item {double at,end;float key;};std::vector<Item> items;float low=1e9f,high=-1e9f;
        for(const auto &n:notes)if(n.channelId==channel){const auto hz=std::max(1e-6,n.pitch.hz(reference));const float key=float(69+12*std::log2(hz/reference));low=std::min(low,key);high=std::max(high,key);items.push_back({n.start.value(),n.start.value()+n.duration.value(),key});}
        std::vector<gui::Rect> result;if(items.empty() || clip.empty())return result;
        if(high-low<12){const auto middle=(high+low)*.5f;low=middle-6;high=middle+6;}
        for(const auto &n:items){const float x=preview.x+float(n.at/beats)*preview.w,end=preview.x+float(n.end/beats)*preview.w,y=preview.y+3+(1-(n.key-low)/(high-low))*(preview.h-8);if(x>preview.right())continue;const gui::Rect r{x,std::round(y),std::max(2.f,std::min(end,preview.right())-x),2};if(cover && r.x>=cover->x && r.y>=cover->y && r.right()<=cover->right() && r.bottom()<=cover->bottom())continue;if(clip.overlaps(r))result.push_back(r);}
        return result;
    };
    auto cells=[](const std::vector<gui::Rect> &rectangles,gui::Rect clip){
        std::unordered_set<std::uint64_t> result;
        for(const auto &rectangle:rectangles){const auto r=rectangle.intersect(clip);if(r.empty())continue;for(int y=int(std::floor(r.y));y<int(std::ceil(r.bottom()));++y)for(int x=int(std::floor(r.x));x<int(std::ceil(r.right()));++x)result.insert((std::uint64_t(std::uint32_t(y))<<32)|std::uint32_t(x));}
        return result;
    };
    auto verify=[&]{
        if(index.sync(notes,reference))cache.clear();
        for(const auto channel:{"a","b"})for(const auto preview:{gui::Rect{32.125f,81.5f,560.75f,28},gui::Rect{-2.25f,11,120.5f,24}})for(const auto clip:{gui::Rect{0,0,800,160},gui::Rect{52.5f,12.5f,103,83},gui::Rect{0,0,0,0}})for(bool covered:{false,true}){
            const std::optional<gui::Rect> cover=covered?std::optional<gui::Rect>({100,70,400,70}):std::nullopt;const auto *source=index.channel(channel);if(!source)continue;
            const auto &actual=cache.query(channel,*source,preview,2100,clip,cover);if(actual!=expected(channel,preview,2100,clip,cover))throw std::runtime_error("Cached preview differs from direct note reference/order");
            const auto builds=cache.builds();if(cache.query(channel,*source,preview,2100,clip,cover)!=actual || cache.builds()!=builds)throw std::runtime_error("Stable preview projection rebuilt");
            const auto &display=cache.queryForDisplay(channel,*source,preview,2100,clip,cover,true);
            if(cells(actual,clip)!=cells(display,clip))throw std::runtime_error("Dense rack overview lost/added occupied cells");
            const auto overviewBuilds=cache.overviewBuilds();if(cache.queryForDisplay(channel,*source,preview,2100,clip,cover,true)!=display || cache.overviewBuilds()!=overviewBuilds)throw std::runtime_error("Stable overview rebuilt");
            if(cache.queryForDisplay(channel,*source,preview,2100,clip,cover,false)!=actual)throw std::runtime_error("Translucent preview lost original layering");

        }
    };
    verify();const auto original=notes;notes[17].start=Beat(300);notes[18].duration=Beat(7);notes[19].pitch.value=431;notes[20].channelId="b";verify();
    reference=432;verify();std::reverse(notes.begin(),notes.end());verify();notes=original;reference=440;verify();
    if(!cache.hits())throw std::runtime_error("No preview geometry reused");
    if(!cache.overviewBuilds() || !cache.overviewHits())throw std::runtime_error("Dense overview not exercised/reused");
    {
        NotePreviewIndex::Channel sparse;sparse.low=60;sparse.high=72;sparse.notes.push_back({0,1,60});
        const gui::Rect preview{0,0,320,24},clip{0,0,320,100};const auto &original=cache.query("sparse",sparse,preview,4,clip,{});
        if(cache.queryForDisplay("sparse",sparse,preview,4,clip,{},true)!=original)throw std::runtime_error("Sparse preview changed geometry");
        std::vector<gui::Rect> oversized{{0,0,20000,300}},result;if(buildPreviewOverview(oversized,{0,0,20000,300},result))throw std::runtime_error("Oversized overview allocation not bounded");
    }

    std::cout<<"PASS 100000-note preview geometry: direct-reference order, in-place edits, channel changes, tuning, reorder/Undo, projection/clip/cover changes, dense occupied-cell union, sparse/translucent fallback and stable cache reuse\n";return 0;
}catch(const std::exception &e){std::cerr<<e.what()<<'\n';return 1;}}
