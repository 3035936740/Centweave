// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include "core/Model.h"
#include "core/BeatMath.h"
#include <algorithm>
#include <iterator>
#include <limits>
#include <numeric>
namespace cw {
// A shape section belongs to two adjacent endpoints. Reusing it with
// another neighbour can replay a Pulse even when both levels are equal.
inline void clearIncomingAutomationSection(AutomationLane &lane, std::vector<AutomationPoint>::iterator point) {
    if (point != lane.points.begin()) std::prev(point)->section.reset();
}
inline void setAutomationPointValue(AutomationLane &lane, std::vector<AutomationPoint>::iterator point, double value) {
    if (point->value == value) return;
    clearIncomingAutomationSection(lane, point);
    point->section.reset();
    point->value = value;
}
inline void eraseAutomationPoint(AutomationLane &lane, std::vector<AutomationPoint>::iterator point) {
    clearIncomingAutomationSection(lane, point);
    lane.points.erase(point);
}
inline auto insertAutomationPoint(AutomationLane &lane, Beat at, double value) {
    const auto next = std::ranges::lower_bound(lane.points, at.value(), {}, [](const auto &p) { return p.at.value(); });
    if (next != lane.points.end() && next->at.value() == at.value()) return next;
    const auto point = lane.points.insert(next, {newId(), at, value});
    clearIncomingAutomationSection(lane, point);
    return point;
}

inline void eraseAutomationClipContent(Document &document, std::string_view id) {
    if (id.empty()) {
        document.tempo.clear();
        document.tempoAutomationEnabled = true;
        document.tempoOutsideArrangement = false;
        document.tempoAutomationName.clear();
        document.tempoAutomationColor.reset();
        document.tempoAutomationRow.reset();
    } else {
        std::erase_if(document.automation, [id](const AutomationLane &lane) {return lane.id == id;});
    }
    std::erase(document.automationClipOrder, id);
}

inline Beat combineAutomationBeat(const Beat &a,const Beat &b,int sign) {
    if(sign!=1 && sign!=-1) throw std::invalid_argument("Invalid automation time operation");
    try { return combineBeat(a,b,sign); }
    catch(const std::invalid_argument &) { throw std::invalid_argument("Automation time offset exceeds precision limits"); }
}
// Copies an independent curve, replacing only the explicitly selected target.
inline void pasteAutomation(Document &document, const AutomationLane &source,
                            const std::string &channelId, const std::string &parameter,
                            std::optional<Beat> startAt = std::nullopt) {
    if(source.parameter != parameter) throw std::invalid_argument("Automation parameter mismatch");
    if(startAt && (source.points.empty() || startAt->value()<0 || startAt->value()>1000000))
        throw std::invalid_argument("Invalid automation paste position");
    auto candidate=document;
    auto target=std::find_if(candidate.automation.begin(),candidate.automation.end(),
        [&](const auto &lane){return lane.channelId==channelId && lane.parameter==parameter;});
    auto copy=source;copy.channelId=channelId;copy.parameter=parameter;
    copy.id=target==candidate.automation.end() ? newId() : target->id;
    copy.anchorPatternId=target==candidate.automation.end()?std::string{}:target->anchorPatternId;
    copy.anchorClipId=target==candidate.automation.end()?std::string{}:target->anchorClipId;
    copy.clipColor=target==candidate.automation.end()?std::nullopt:target->clipColor;
    if(target!=candidate.automation.end())copy.name=target->name;
    copy.outsideArrangement=target!=candidate.automation.end() && target->outsideArrangement;
    copy.arrangementRow=target==candidate.automation.end()?std::nullopt:target->arrangementRow;
    for(auto &point:copy.points) {
        point.id=newId();
        if(startAt) point.at=combineAutomationBeat(combineAutomationBeat(point.at,source.points.front().at,-1),*startAt,1);
    }
    if(target==candidate.automation.end()) candidate.automation.push_back(std::move(copy));
    else *target=std::move(copy);
    validate(candidate);document=std::move(candidate);
}
inline Beat scaleAutomationBeat(const Beat &time,const Beat &factor) {
    try {return scaleBeat(time,factor);}
    catch(const std::invalid_argument &) {throw std::invalid_argument("Invalid automation time scale");}
}
inline void transformAutomation(Document &document,const std::string &laneId,const Beat &startAt,const Beat &factor) {
    if(startAt.value()<0 || startAt.value()>1000000 || factor.numerator<=0 || factor.numerator>1024 || factor.denominator>1024)
        throw std::invalid_argument("Invalid automation time scale");
    auto candidate=document;
    auto lane=std::find_if(candidate.automation.begin(),candidate.automation.end(),[&](const auto &v){return v.id==laneId;});
    if(lane==candidate.automation.end() || lane->points.empty()) throw std::invalid_argument("Invalid automation transform target");
    const auto origin=lane->points.front().at;
    for(auto &point:lane->points)
        point.at=combineAutomationBeat(startAt,scaleAutomationBeat(combineAutomationBeat(point.at,origin,-1),factor),1);
    validate(candidate);document=std::move(candidate);
}

}
