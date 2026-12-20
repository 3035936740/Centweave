// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include "core/MarkerScales.h"
#include "gui/Gui.h"
#include <algorithm>
#include <functional>
#include <string_view>
namespace cw {
// Keep the selected occurrence while editing. During SONG playback follow
// another sounding instance of the pattern when the cursor reaches it.
inline const Clip *rollArrangementClip(const Document &document, std::string_view pattern,
                                      std::string_view channel, std::string_view selectedClip, double cursor, bool playing=false) {
    const Clip *first=nullptr,*underCursor=nullptr,*selected=nullptr;
    for(const auto &clip:document.clips){
        if(clip.patternId!=pattern || !clip.includesChannel(channel))continue;
        const bool inside=cursor>=clip.start.value() && cursor<clip.start.value()+clip.length.value();
        const bool active=inside && (!playing || (!clip.muted && arrangementRowAudible(document,clip.row)));
        if(clip.id==selectedClip){
            if(!playing || active)return &clip;
            selected=&clip;
        }
        if(!first || clip.start.value()<first->start.value())first=&clip;
        if(!underCursor && active)underCursor=&clip;
    }
    return underCursor?underCursor:selected?selected:first;
}

struct RollArrangementWindow { double origin=0, local=0, limit=1e6; };
inline RollArrangementWindow rollArrangementWindow(const Clip *clip, double cursor) {
    if(!clip)return {};
    const auto start=clip->start.value(), length=clip->length.value();
    const auto phase=clip->repeatPhase.value();
    double offset=0;
    if(clip->repeat && cursor>=start && cursor<start+length){
        const auto period=clip->loopLength.value();
        if(period>0)offset=std::max(0.,std::floor((cursor-start+phase)/period)*period-phase);
    }
    const auto openingPhase=offset==0?phase:0.;
    const auto origin=start+offset;
    const auto local=clip->sourceOffset.value()+openingPhase;
    const auto duration=clip->repeat?std::min(length-offset,clip->loopLength.value()-openingPhase):length;
    return {origin,local,origin+duration};
}

inline std::vector<Marker> rollMarkers(const Document &document, std::string_view pattern,
                                        std::string_view channel, std::string_view selectedClip, double cursor, bool pitchSnapOnly = false,
                                        const std::function<bool(const Marker &)> &acceptPitchGrid = {}) {
    const auto *chosen=rollArrangementClip(document,pattern,channel,selectedClip,cursor);
    const auto [origin,local,limit]=rollArrangementWindow(chosen,cursor);
    std::vector<Marker> global,result;
    for(const auto &mark:document.markers){
        if (mark.patternId.empty()) {
            if (!mark.channelId.empty() && mark.channelId != channel) continue;
        } else if (mark.patternId != pattern || mark.channelId != channel) {
            continue;
        }
        auto &target = mark.patternId.empty() ? global : result;
        if (!pitchSnapOnly) {
            target.push_back(mark);
        } else if (auto grid = markerPitchSnapGrid(mark)) {
            Marker candidate=mark;
            candidate.scaleGrid=std::move(grid);
            if(!acceptPitchGrid || acceptPitchGrid(candidate))target.push_back(std::move(candidate));
        }
    }
    std::stable_sort(global.begin(),global.end(),[](const Marker &a,const Marker &b){
        if(a.at.value()!=b.at.value())return a.at.value()<b.at.value();
        return a.channelId.empty() && !b.channelId.empty();
    });
    const auto localOverrides=[&](std::string_view type,double beat){
        return std::ranges::any_of(result,[&](const Marker &marker){
            return !marker.patternId.empty() && marker.type==type &&
                (type=="section"?std::abs(marker.at.value()-beat)<1e-8:marker.at.value()<=beat);
        });
    };
    const auto appendGlobal=[&](const Marker &source,double at){
        if(at<0 || at>1e6 || localOverrides(source.type,at))return;
        Marker mark=source;
        mark.at=Beat::fromDouble(at);
        result.push_back(std::move(mark));
    };
    if(chosen){
        if(!pitchSnapOnly && !localOverrides("meter",local)){
            // Preserve the global beat phase at the clip's source offset.
            const auto meter=meterAt(std::span<const Marker>{global},origin);
            Marker baseline;
            baseline.type="meter";
            baseline.numerator=meter.numerator;
            baseline.denominator=meter.denominator;
            // A clip can begin in the middle of its first measure. Keep the
            // projected bar's real origin even when it precedes pattern beat 0.
            const double projected=local+meter.barStart-origin;
            baseline.at=Beat::fromDouble(projected);
            result.push_back(std::move(baseline));
        }
        const Marker *initialScale=nullptr;
        for(const auto &mark:global)if(mark.at.value()<origin && mark.type=="scale")initialScale=&mark;
        if(initialScale)appendGlobal(*initialScale,local);
    }
    for(const auto &mark:global){
        const auto at=mark.at.value();
        if(at<origin || at>=limit)continue;
        appendGlobal(mark,local+at-origin);
    }
    std::stable_sort(result.begin(),result.end(),[](const Marker &a,const Marker &b){return a.at.value()<b.at.value();});
    return result;
}
inline std::vector<Marker> rollPitchSnapMarkers(const Document &document, const Pattern &pattern,
                                                 std::string_view channel, std::string_view selectedClip,
                                                 double cursor) {
    return rollMarkers(document, pattern.id, channel, selectedClip, cursor, true);
}

inline const Marker *rollPitchSnapMarkerAt(std::span<const Marker> markers, double beat) {
    const auto next = std::upper_bound(markers.begin(), markers.end(), beat + 1e-8,
        [](double at, const Marker &marker) {return at < marker.at.value();});
    return next == markers.begin() ? nullptr : &*std::prev(next);
}

inline std::string timelineMarkerLabel(const Marker &mark){
    if(mark.type=="meter")return std::to_string(mark.numerator)+"/"+std::to_string(mark.denominator);
    return mark.label;
}
inline gui::Rgba timelineMarkerColor(const gui::Theme &theme,const Marker &mark){
    return mark.type=="meter"?theme.yellow:mark.type=="scale"?theme.accent:theme.marker;
}
template<class ToX>
std::string drawTimelineMarkers(gui::Gui &g,gui::Rect ruler,std::span<const Marker> markers,
                                ToX xOf,bool roll,std::string_view movingId,const std::optional<Beat> &target,
                                std::string_view arrangementLabel){
    const auto &t=g.theme();
    const auto mouse=g.mouse();
    struct Badge {
        const Marker *mark;
        float anchor;
        bool moving, inherited, overlap = false;
        gui::Rect rect{};
        std::string text{};
    };
    std::vector<Badge> badges;
    for(const auto &mark : markers) {
        if(mark.id.empty() || (!roll && !mark.patternId.empty()))continue;
        const bool moving = target && mark.id == movingId;
        const float x = xOf(moving ? target->value() : mark.at.value());
        // The flag can still be visible after its anchor scrolls off the left.
        if(x < ruler.x - 232.f || x >= ruler.right())continue;
        auto text = timelineMarkerLabel(mark);
        if(text.empty())continue;
        const bool inherited = roll && mark.patternId.empty();
        if(inherited)text = std::string(arrangementLabel) + " / " + text;
        badges.push_back({&mark, x, moving, inherited, false, {}, std::move(text)});
    }
    std::ranges::stable_sort(badges, {}, &Badge::anchor);
    float sameBeatOffset = 0, anchor = -10000;
    for(auto &badge : badges) {
        if(std::abs(badge.anchor - anchor) > 1) {
            anchor = badge.anchor;
            sameBeatOffset = 0;
        }
        const float width = std::clamp(g.font().measure(badge.text, t.smallFont) + 12.f, 24.f, badge.inherited ? 230.f : 180.f);
        badge.rect = {badge.anchor + 2 + sameBeatOffset, ruler.bottom() - 18, width, 16};
        sameBeatOffset += width - 10;
    }
    std::erase_if(badges,[&](const Badge &badge){return badge.rect.right()<=ruler.x;});
    std::ranges::stable_sort(badges, {}, [](const Badge &badge) {return badge.rect.x;});
    Badge *furthest = nullptr;
    for(auto &badge : badges) {
        if(furthest && badge.rect.x < furthest->rect.right()) {
            furthest->overlap = badge.overlap = true;
        }
        if(!furthest || badge.rect.right() > furthest->rect.right())furthest = &badge;
    }
    std::string hit;
    for(const auto &badge : badges) {
        const auto color = timelineMarkerColor(t, *badge.mark);
        g.dl().vline(badge.anchor, ruler.y + 16, ruler.bottom(), gui::withAlpha(color, badge.inherited ? .55f : .9f));
        const auto fill = gui::mix(t.panelDark, color, badge.inherited ? .15f : .28f);
        g.dl().roundFill(badge.rect, 3, gui::withAlpha(fill, badge.overlap ? .63f : 1.f));
        g.dl().roundStroke(badge.rect, 3, badge.moving ? t.textBright : gui::withAlpha(color, badge.inherited ? .4f : .85f));
        g.label(badge.rect.shrink(5, 0), badge.text, t.text, t.smallFont);
        const bool over = badge.rect.contains(mouse) && ruler.contains(mouse);
        if(over && g.hoverable(badge.rect.intersect(ruler)))g.tooltip(badge.text);
        if(!badge.inherited && over)hit = badge.mark->id;
    }
    return hit;
}
} // namespace cw
