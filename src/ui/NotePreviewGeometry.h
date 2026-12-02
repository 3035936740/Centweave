// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include "core/NotePreviewIndex.h"
#include "gui/Canvas.h"
#include "ui/NotePreviewOverview.h"
#include <optional>
namespace cw {
// GUI-owned geometry only. Clear when the authoritative NotePreviewIndex changes;
// projection/clip/occlusion are exact keys, while colors are applied each frame.
class NotePreviewGeometry {
    struct Key {
        gui::Rect preview,clip;std::optional<gui::Rect> cover;double beats;float low,high;
        bool operator==(const Key &) const=default;
    };
    struct Slot {Key key{};bool valid=false;std::vector<gui::Rect> rectangles,overview;bool overviewReady=false,overviewUsable=false;};
    std::unordered_map<std::string,Slot> slots_;
    std::uint64_t builds_=0,hits_=0,overviewBuilds_=0,overviewHits_=0;
public:
    void clear(){slots_.clear();}
    std::uint64_t overviewBuilds() const{return overviewBuilds_;}
    std::uint64_t overviewHits() const{return overviewHits_;}
    std::uint64_t builds() const{return builds_;}
    std::uint64_t hits() const{return hits_;}
    const std::vector<gui::Rect> &query(const std::string &channel,const NotePreviewIndex::Channel &source,gui::Rect preview,double beats,gui::Rect clip,std::optional<gui::Rect> cover){
        if(!std::isfinite(beats) || beats<=0)throw std::invalid_argument("Invalid preview length");
        const Key key{preview,clip,cover,beats,source.low,source.high};auto &slot=slots_[channel];
        if(slot.valid && slot.key==key){++hits_;return slot.rectangles;}
        std::vector<gui::Rect> rectangles;rectangles.reserve(source.notes.size());
        float low=source.low,high=source.high;
        if(low<=high){
            if(high-low<12){const float mid=(low+high)*.5f;low=mid-6;high=mid+6;}
            for(const auto &note:source.notes){
                const float left=preview.x+float(note.start/beats)*preview.w,right=preview.x+float(note.end/beats)*preview.w;
                const float y=preview.y+3+(1-(note.key-low)/(high-low))*(preview.h-8);
                if(left>preview.right())continue;
                const gui::Rect r{left,std::round(y),std::max(2.f,std::min(right,preview.right())-left),2};
                if(cover && r.x>=cover->x && r.y>=cover->y && r.right()<=cover->right() && r.bottom()<=cover->bottom())continue;
                if(!clip.empty() && clip.overlaps(r))rectangles.push_back(r);
            }
        }
        slot.rectangles.swap(rectangles);slot.overviewReady=false;slot.key=key;slot.valid=true;++builds_;return slot.rectangles;
    }
    const std::vector<gui::Rect> &queryForDisplay(const std::string &channel,const NotePreviewIndex::Channel &source,gui::Rect preview,double beats,gui::Rect clip,std::optional<gui::Rect> cover,bool opaque){
        const auto &rectangles=query(channel,source,preview,beats,clip,cover);
        if(!opaque || rectangles.size()<4096)return rectangles;
        auto &slot=slots_.at(channel);
        if(!slot.overviewReady){slot.overviewUsable=buildPreviewOverview(rectangles,clip,slot.overview);slot.overviewReady=true;++overviewBuilds_;}else ++overviewHits_;
        return slot.overviewUsable?slot.overview:slot.rectangles;
    }

};
}
