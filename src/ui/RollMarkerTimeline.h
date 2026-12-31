// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include "core/MarkerScales.h"
#include "gui/Gui.h"
#include <algorithm>
#include <cmath>
#include <functional>
#include <limits>
#include <string_view>
namespace cw {
inline void syncMarkerRoot(Marker &marker) {
    const double cents = marker.scaleGrid->scale.rootCents;
    const int semitones = int(std::lround((cents + 900) / 100));
    marker.scaleRoot = (semitones % 12 + 12) % 12;
    marker.scaleRootOctave = 4 + (semitones-marker.scaleRoot)/12;
    marker.scaleRootOffsetCents = cents - (semitones * 100 - 900);
}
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
        } else if (auto grid = mark.disabledDegrees.empty()?markerPitchSnapGrid(mark):mark.scaleGrid) {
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
    // The keyboard needs the full tuning for spelling. Only the snap list
    // substitutes a reduced grid for the original marker.
    auto markers=rollMarkers(document, pattern.id, channel, selectedClip, cursor, true);
    for(auto &marker:markers)
        if(!marker.disabledDegrees.empty())marker.scaleGrid=marker.rollGrid();
    return markers;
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
// A flag shares one time anchor, but each label keeps its own hit box and id.
// The same packing is used by both rulers and the small flags on pattern clips.
struct TimelineBadge {
    const Marker *mark;
    double beat;
    float anchor;
    std::string text;
    gui::Rect rect{};
    bool inherited=false;
    static constexpr float normalLimit=180.f,compactLimit=140.f;
    float labelLimit=normalLimit;
};
// Neighboring beats can share spare space, but panning must never move a
// label relative to the music. Only a real clip end limits the last flag.
inline constexpr float timelineBadgeShift=64.f;
inline void layoutTimelineBadges(std::vector<TimelineBadge> &badges, gui::Rect strip,
                                 gui::Font &font, int size, bool compact=false,
                                 float clipEnd=std::numeric_limits<float>::max()) {
    if(badges.empty())return;
    if(strip.empty()){badges.clear();return;}
    std::ranges::stable_sort(badges,{},&TimelineBadge::beat);
    const float offset=compact?6.f:2.f;
    struct Group {
        std::size_t first,last;
        float start,preferred,space;
    };
    std::vector<Group> groups;
    for(std::size_t i=0,j;i<badges.size();i=j) {
        j=i+1;
        while(j<badges.size() && badges[j].beat==badges[i].beat)++j;
        const float start=badges[i].anchor+offset;
        const float distance=j==badges.size()?std::max(0.f,clipEnd-start):badges[j].anchor-badges[i].anchor;
        const float gap=j==badges.size()?0.f:std::min(3.f,.12f*distance);
        // Keep one neighbor on each side for spacing, even if its label is clipped.
        if(j<badges.size() && badges[j].anchor+offset+timelineBadgeShift<=strip.x)continue;
        float width=0;
        for(auto k=i;k<j;++k) {
            auto &b=badges[k];
            const float padding=compact?8.f:b.mark->type=="scale"?25.f:12.f;
            b.rect.w=std::clamp(font.measure(b.text,size)+padding,24.f,compact?TimelineBadge::compactLimit:b.labelLimit);
            width+=b.rect.w;
        }
        groups.push_back({i,j,start,width,distance-gap});
        if(badges[i].anchor>=strip.right())break;
    }

    float shift=0;
    std::size_t kept=0;
    for(std::size_t i=0;i<groups.size();++i){
        const auto &group=groups[i];
        if(badges[group.first].anchor>=strip.right())break;
        // Borrow only unused space at the next beat. This preserves short
        // adjoining titles without pushing a whole chain of flags along.
        float borrow=0;
        if(group.preferred>group.space && i+1<groups.size()){
            const auto &next=groups[i+1];
            borrow=std::min({timelineBadgeShift,group.preferred-group.space,std::max(0.f,next.space-next.preferred)});
        }
        float x=group.start+shift;
        const float available=std::max(0.f,group.space+borrow-shift);
        shift=borrow;
        if(x+std::min(group.preferred,available)<=strip.x)continue;
        const auto count=group.last-group.first;
        const float minimum=std::min(24.f,available/count);
        const float reserved=minimum*count;
        const float scale=group.preferred<=available?1.f:std::max(0.f,available-reserved)/std::max(.01f,group.preferred-reserved);
        for(auto k=group.first;k<group.last;++k,++kept){
            auto &b=badges[k];
            b.rect={x,strip.y,minimum+(b.rect.w-minimum)*scale,strip.h};
            x=b.rect.right();
            if(kept!=k)badges[kept]=std::move(b);
        }
    }
    badges.resize(kept);
}

template<class ToX>
std::string drawTimelineMarkers(gui::Gui &g,gui::Rect ruler,std::span<const Marker> markers,
                                ToX xOf,bool roll,std::string_view movingId,const std::optional<Beat> &target,
                                std::string_view arrangementLabel,gui::Rect *scaleLabel=nullptr,bool preferMeantone=false){
    const auto &t=g.theme();
    std::vector<TimelineBadge> badges;
    // A translated scope prefix must not eat into the title's width.
    const auto prefix=roll?std::string(arrangementLabel)+" / ":std::string{};
    const float normalLimit=TimelineBadge::normalLimit;
    const float inheritedLimit=roll?std::max(230.f,normalLimit+g.font().measure(prefix,t.smallFont)):normalLimit;
    const float margin=2.f+inheritedLimit*markers.size()+timelineBadgeShift;
    for(const auto &mark : markers) {
        if(mark.id.empty() || (!roll && !mark.patternId.empty()))continue;
        const auto beat=target && mark.id==movingId ? target->value() : mark.at.value();
        const float x=xOf(beat);
        if(x>=ruler.right()+margin || x+margin<=ruler.x)continue;
        auto text=timelineMarkerLabel(mark);
        if(text.empty())continue;
        const bool inherited=roll && mark.patternId.empty();
        if(inherited)text=prefix+text;
        badges.push_back({&mark,beat,x,std::move(text),{},inherited,inherited?inheritedLimit:normalLimit});
    }
    const auto strip=ruler.takeBottom(18).takeTop(16);
    layoutTimelineBadges(badges,strip,g.font(),t.smallFont);
    auto &d=g.dl();
    d.pushClip(ruler);
    // Stems are behind the entire label strip. A neighboring marker must
    // never draw through the text of a longer flag.
    for(std::size_t i=0;i<badges.size();++i) {
        const auto &b=badges[i];
        if(i && badges[i-1].beat==b.beat)continue;
        const auto color=timelineMarkerColor(t,*b.mark);
        d.vline(b.anchor,ruler.y+16,ruler.bottom(),gui::withAlpha(color,b.inherited?.55f:.9f));
    }
    std::string hit;
    for(std::size_t i=0;i<badges.size();++i) {
        const auto &b=badges[i];
        if(scaleLabel && b.mark->type=="scale" && !b.inherited && b.rect.w>6) {
            // The badge may have moved away from its stem to make room for
            // a meter or section at the same beat. Use its actual hit area.
            const auto visible=b.rect.intersect(ruler);
            // For Scala import reuse the preceding exercise, not the song's original scale.
            const bool practice=preferMeantone ?
                b.mark->scaleBuildSource && b.mark->scaleBuildSource->method=="Historical temperament" :
                b.mark->scaleRoot==0 && b.mark->scaleRootOctave==4 && std::abs(b.mark->scaleRootOffsetCents-50.)<.0001;
            if(visible.w>=6 && (scaleLabel->empty() || practice)) *scaleLabel=visible;
        }
        const auto color=timelineMarkerColor(t,*b.mark);
        const bool over=b.rect.contains(g.mouse()) && ruler.contains(g.mouse());
        const bool hover=over && g.hoverable(b.rect.intersect(ruler));
        const bool active=hover || (target && b.mark->id==movingId);
        const bool joined=i && badges[i-1].beat==b.beat;
        const auto fill=gui::mix(t.panelDark,color,active?.48f:b.inherited?.14f:.25f);
        d.fill(b.rect,gui::withAlpha(fill,1.f));
        if(b.rect.w>=2) {
            const auto ink=active?t.textBright:gui::withAlpha(color,b.inherited?.4f:.85f);
            d.hline(b.rect.x,b.rect.right(),b.rect.y,ink);
            d.vline(b.rect.x,b.rect.y,b.rect.bottom(),joined?t.borderLight:ink);
            if(active)d.stroke(b.rect,ink);
        }
        auto label=b.rect.shrink(5,0);
        if(b.mark->type=="scale" && label.w>=32) {
            g.icon(label.takeLeft(12).centered(11,11),gui::Icon::Note,color);
            label=label.cutLeft(14);
        }
        if(label.w>0)g.label(label,b.text,t.text,t.smallFont);
        if(hover)g.tooltip(b.text);
        if(!b.inherited && over)hit=b.mark->id;
        if(active) {
            const auto x=std::clamp(b.anchor,b.rect.x,b.rect.right());
            d.hline(std::min(x,b.anchor),std::max(x,b.anchor),strip.y-1,color);
            d.triangle({b.anchor-3,strip.y-4},{b.anchor+3,strip.y-4},{b.anchor,strip.y},color);
        }
    }
    d.popClip();
    return hit;
}
} // namespace cw
