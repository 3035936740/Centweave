// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "core/AdaptiveJI.h"
#include "core/NoteSlice.h"
#include "core/BeatMath.h"
#include <unordered_map>
#include <unordered_set>

namespace cw {
namespace {
using Index=std::unordered_map<std::string_view,const Note *>;
Index indexNotes(const Pattern &p) {
    Index index;
    index.reserve(p.notes.size());
    for(const auto &n:p.notes)index.emplace(n.id,&n);
    return index;
}
void checkRatio(const PitchLinkInterval &ratio) {
    if(ratio.cents!=0. || ratio.factors.size()>4096 || ratio.downAtUnison ||
       std::ranges::any_of(ratio.factors,[](TuningRatio r){return !r.numerator || !r.denominator;}))
        throw std::invalid_argument("Invalid adaptive interval.");
}
void checkLayer(const Note &note,const Index &index,double hz) {
    const auto &data=*note.adaptive.data;
    if(data.offsets.size()>4096 || data.relations.size()>4096 || data.ignored.size()>4096 ||
       (data.recipe && data.recipe->size()>131072))
        throw std::invalid_argument("Adaptive tuning exceeds project limits.");
    double last=-1.;
    for(const auto &p:data.offsets) {
        const auto tuned=hz*std::exp2(p.cents/1200.);
        if(!std::isfinite(p.cents) || std::abs(p.cents)>12000. || p.at.numerator<0 ||
           p.at.value()<=last || p.at.value()>1000000 || (last<0 && p.at!=Beat{}) ||
           tuned<1.e-6 || tuned>1.e9)
            throw std::invalid_argument("Invalid adaptive pitch curve.");
        last=p.at.value();
    }
    last=-1.;
    for(const auto &r:data.relations) {
        if(r.at.numerator<0 || r.at.value()<=last || r.at.value()>1000000 ||
           (!r.source.empty() && (!index.contains(r.source) || r.source==note.id)))
            throw std::invalid_argument("Invalid adaptive relation.");
        checkRatio(r.interval);checkRatio(r.comma);checkRatio(r.accumulated);
        last=r.at.value();
    }
    for(const auto &id:data.ignored)if(!index.contains(id) || id==note.id)
        throw std::invalid_argument("Invalid adaptive relation.");
}
void commit(Pattern &pattern,Pattern &&next,double reference) {
    validatePitchLinks(next,reference);
    validateAdaptive(next,reference);
    pattern=std::move(next);
}
} // namespace

void validateAdaptive(const Pattern &p,double reference) {
    if(std::ranges::none_of(p.notes,[](const Note &n){return bool(n.adaptive);}))return;
    const auto index=indexNotes(p);
    for(const auto &note:p.notes) {
        if(note.adaptive) {
            checkLayer(note,index,note.pitch.hz(reference));
            if(const auto &prior=note.adaptive->originalPitch) {
                const double hz=prior->hz(reference);
                if(hz<1.e-6 || hz>1.e9)throw std::invalid_argument("Invalid frequency");
            }
        }
        for(const auto &edge:note.pitchLinks) {
            const auto it=index.find(edge.source);
            if(it==index.end())throw std::invalid_argument("Invalid pitch link endpoints.");
            const auto &source=*it->second;
            const auto a=adaptiveOffset(source,edge.endpoints.sourceTail?source.duration.value():0.);
            const auto b=adaptiveOffset(note,edge.endpoints.targetTail?note.duration.value():0.);
            if(std::abs(a-b)>1.e-7)
                throw std::invalid_argument("This operation would change a manual pitch link. Select the entire linked group.");
        }
    }
}

void remapAdaptive(Note &note,const std::function<std::string(std::string_view)> &lookup) {
    if(!note.adaptive)return;
    auto data=std::make_shared<AdaptiveTuning>(*note.adaptive.data);
    for(auto &r:data->relations)if(!r.source.empty()) {
        r.source=lookup(r.source);
        if(r.source.empty())r=AdaptiveRelation{.at=r.at,.unresolved=true};
    }
    for(auto &id:data->ignored)id=lookup(id);
    std::erase(data->ignored,std::string{});
    note.adaptive.data=std::move(data);
}
void trimAdaptiveReferences(Pattern &pattern) {
    if(std::ranges::none_of(pattern.notes,[](const Note &n){return bool(n.adaptive);}))return;
    const auto ids=indexNotes(pattern);
    for(auto &n:pattern.notes)if(n.adaptive)remapAdaptive(n,[&](auto id) {
        return ids.contains(id)?std::string(id):std::string{};
    });
}
void splitAdaptive(Note &left,Note &right) {
    const auto original=left.adaptive.data;
    const auto &input=*original;
    for(auto *n:{&left,&right}) {
        const bool tail=n==&right;
        auto data=std::make_shared<AdaptiveTuning>(input);
        data->offsets=sliceCurve(input.offsets,left.duration,tail,0.,[](const auto &p){return p.cents;});
        data->relations.clear();
        for(auto r:input.relations) {
            if(tail!=(r.at.value()>=left.duration.value()))continue;
            if(tail)r.at=combineBeat(r.at,left.duration,-1);
            data->relations.push_back(std::move(r));
        }
        if(tail)data->manualReference=false;
        n->adaptive.data=std::move(data);
    }
}
void reconcileAdaptive(Pattern &pattern,const Pattern &before,double reference) {
    if(std::ranges::none_of(pattern.notes,[](const Note &n){return bool(n.adaptive);}))return;
    const auto previous=indexNotes(before),now=indexNotes(pattern);
    // Offsets remain local, including after an intentional transpose. Invalidate
    // historic explanatory edges when the corresponding event has changed.
    const auto changed=[&](const Note &n) {
        const auto old=previous.find(n.id);
        return old!=previous.end() && (old->second->pitch!=n.pitch || old->second->start!=n.start ||
            old->second->duration!=n.duration || old->second->pitchLinks!=n.pitchLinks);
    };
    for(auto &n:pattern.notes)if(n.adaptive) {
        const auto it=previous.find(n.id);
        if(it==previous.end())continue;
        const bool edited=changed(n);
        const auto stale=[&](const AdaptiveRelation &r) {
            if(r.source.empty())return false;
            const auto src=now.find(r.source);
            if(src==now.end())return true;
            if(!edited && !changed(*src->second))return false;
            const auto old=previous.find(r.source);
            if(old==previous.end())return true;
            const auto &a=*old->second,&b=*src->second;
            if(std::abs((n.start.value()-b.start.value())-(it->second->start.value()-a.start.value()))>1.e-8 ||
               b.duration!=a.duration || it->second->duration!=n.duration)return true;
            const auto span=hzToCents(n.pitch.hz(reference),b.pitch.hz(reference));
            if(std::abs(span-hzToCents(it->second->pitch.hz(reference),a.pitch.hz(reference)))<=1.e-7)return false;
            // Writing a static AJI shift into the base pitch changes the raw
            // interval. Keep an edge only if its tuned pitches still agree.
            if((n.adaptive->originalPitch || (b.adaptive && b.adaptive->originalPitch)) &&
               !r.interval.factors.empty() && !r.interval.cents) {
                const auto from=n.start.value()+r.at.value()-b.start.value();
                const auto tuned=span+adaptiveOffset(n,r.at.value())-adaptiveOffset(b,from);
                if(std::abs(tuned-pitchLinkCents(r.interval))<=1.e-7)return false;
            }
            return true;
        };
        if(std::ranges::any_of(n.adaptive->relations,stale) ||
           std::ranges::any_of(n.adaptive->ignored,[&](const auto &id){return !now.contains(id);})) {
            auto data=std::make_shared<AdaptiveTuning>(*n.adaptive.data);
            for(auto &r:data->relations)if(stale(r))r=AdaptiveRelation{.at=r.at,.unresolved=true};
            std::erase_if(data->ignored,[&](const auto &id){return !now.contains(id);});
            n.adaptive.data=std::move(data);
        }
    }
    validateAdaptive(pattern,reference);
}

const char *adaptiveBaseBlock(const AdaptiveRow &row,const AdaptiveLayer &layer,AdaptiveBaseAction action) {
    if(!layer)return "Reanalyze to select a ratio.";
    if(layer->locked || layer->manualReference)return "Unlock this note or change the reference first.";
    if(row.manualGroup)return "A single pitch cannot be written across a manual link.";
    if(action==AdaptiveBaseAction::Restore)
        return layer->originalPitch || row.offset!=0.?nullptr:"This note already has its original pitch.";
    if(row.source.empty() || !(row.sourceHz>0.) || row.relation.interval.factors.empty() ||
       row.relation.interval.cents!=0. || row.relation.unresolved || (row.relation.sources&LinkExistingPath))
        return "Choose a resolved automatic ratio.";
    if(row.transition || layer->offsets.size()!=1)return "A changing tuning cannot be written as one base pitch.";
    if(row.offset==0.)return "The tuning offset is already zero.";
    return nullptr;
}

void stageAdaptiveBase(const Pattern &pattern,AdaptiveResult &preview,std::size_t index,
                       AdaptiveBaseAction action,double reference) {
    stageAdaptiveBases(pattern,preview,std::span{&index,1},action,reference);
}

void stageAdaptiveBases(const Pattern &pattern,AdaptiveResult &preview,std::span<const std::size_t> indices,
                        AdaptiveBaseAction action,double reference) {
    if(!preview.applicable() || indices.empty())throw std::invalid_argument("No adaptive tuning to apply.");
    const auto notes=indexNotes(pattern);
    std::unordered_set<std::string_view> linked;
    for(const auto &n:pattern.notes)for(const auto &edge:n.pitchLinks) {
        linked.insert(n.id);
        linked.insert(edge.source);
    }
    // Validate every edit against the same unmodified preview, including chains.
    const bool restore=action==AdaptiveBaseAction::Restore;
    auto next=preview;
    std::unordered_set<std::string_view> edited;
    for(const auto index:indices) {
        const auto &row=preview.rows.at(index);
        const auto &layer=preview.layers.at(row.id);
        if(const auto *error=adaptiveBaseBlock(row,layer,action))throw std::invalid_argument(error);
        if(!edited.insert(row.id).second)continue;
        const auto it=notes.find(row.id);
        if(it==notes.end() || it->second->pitch.hz(reference)!=row.baseHz || linked.contains(row.id))
            throw std::invalid_argument("The selection changed. Recalculate first.");
        const auto *target=it->second;
        Pitch pitch=layer->originalPitch.value_or(target->pitch);
        if(restore) {
            next.layers.at(row.id)={};
        }else {
            // Re-evaluate the actual ratio, not the rounded Hz/cents in the preview.
            const auto hz=pitchLinkedFrequency(row.sourceHz,row.relation.interval);
            if(!std::isfinite(hz) || hz<1.e-6 || hz>1.e9 ||
               std::abs(hzToCents(hz,row.targetHz))>1.e-7)
                throw std::invalid_argument("The selection changed. Recalculate first.");
            auto data=std::make_shared<AdaptiveTuning>(*layer.data);
            data->originalPitch=pitch;
            data->offsets.front().cents=0.;
            next.layers.at(row.id).data=std::move(data);
            pitch=target->pitch;
            pitch.value=pitch.binding==PitchBinding::AbsoluteHz?hz:std::log2(hz/reference);
            pitch.exactRatio.reset(); // The exact interval is relative to its source, not project A4.
        }
        next.baseEdits[row.id]=pitch;
    }
    std::unordered_set<std::string_view> children;
    for(auto &other:next.rows) {
        if(edited.contains(other.id)) {
            other.offset=0.;
            other.targetHz=next.baseEdits.at(other.id).hz(reference);
            if(!restore)continue;
        }else if(!restore || !edited.contains(other.source))continue;
        // Removing an anchor's correction never moves its children. A former
        // edge can no longer promise a ratio to the restored pitch.
        const bool child=!edited.contains(other.id);
        auto &r=other.relation;
        r=AdaptiveRelation{.at=r.at,.unresolved=child};
        other.source.clear();
        other.sourceHz=0.;
        other.commaName={};
        other.offer.reset();
        other.decision.clear();
        other.reason=child?"Source pitch restored. Reanalyze this relationship.":"Original pitch restored";
        if(!child)other.transition=false;
        else children.insert(other.id);
    }
    for(auto id:children) {
        auto &out=next.layers.find(id)->second;
        auto data=std::make_shared<AdaptiveTuning>(*out.data);
        for(auto &edge:data->relations)if(edited.contains(edge.source))edge=AdaptiveRelation{.at=edge.at,.unresolved=true};
        out.data=std::move(data);
    }
    next.unresolved=std::ranges::count_if(next.rows,[](const auto &r){return r.relation.unresolved;});
    preview=std::move(next);
}

void applyAdaptive(Pattern &pattern,const AdaptiveResult &result,double reference) {
    if(!result.applicable())throw std::invalid_argument("No adaptive tuning to apply.");
    const auto notes=indexNotes(pattern);
    for(const auto &r:result.rows) {
        const auto it=notes.find(r.id);
        if(it==notes.end() || it->second->duration!=r.duration ||
           it->second->pitch.hz(reference)!=r.baseHz || it->second->muted || it->second->velocity<=0 ||
           combineBeat(it->second->start,r.relation.at,1)!=r.beat)
            throw std::invalid_argument("The selection changed. Recalculate first.");
    }
    auto next=pattern;
    std::size_t count=0;
    for(auto &n:next.notes)if(auto it=result.layers.find(n.id);it!=result.layers.end()) {
        if(const auto pitch=result.baseEdits.find(n.id);pitch!=result.baseEdits.end())
            n.pitch=pitch->second;
        n.adaptive=it->second;
        ++count;
    }
    if(count!=result.layers.size())throw std::invalid_argument("The selection changed. Recalculate first.");
    commit(pattern,std::move(next),reference);
}
void changeAdaptive(Pattern &pattern,std::span<const std::string> selection,AdaptiveAction action,double reference) {
    const std::unordered_set<std::string_view> ids(selection.begin(),selection.end());
    auto next=pattern;
    for(auto &n:next.notes)if(n.adaptive && ids.contains(n.id)) {
        if(action==AdaptiveAction::Clear) {
            if(n.adaptive->originalPitch)n.pitch=*n.adaptive->originalPitch;
            n.adaptive={};
        }else {
            auto data=std::make_shared<AdaptiveTuning>(*n.adaptive.data);
            data->enabled=action==AdaptiveAction::Enable;
            n.adaptive.data=std::move(data);
        }
    }
    commit(pattern,std::move(next),reference);
}
void convertAdaptive(Pattern &pattern,const AdaptiveRow &row,double reference) {
    auto next=pattern;
    if(row.source.empty() || row.relation.interval.factors.empty() || row.relation.unresolved || row.transition)
        throw std::invalid_argument("Only static exact relationships can become manual links.");
    for(auto &n:next.notes)if(n.id==row.id || n.id==row.source) {
        if(isPitchLinked(pattern,n.id) || (n.adaptive && (n.adaptive->locked ||
           n.adaptive->offsets.size()>1 || n.adaptive->relations.size()>1)))
            throw std::invalid_argument("Only static exact relationships can become manual links.");
        const double offset=adaptiveOffset(n,0.);
        if(offset!=0.) {
            if(n.pitch.binding==PitchBinding::AbsoluteHz)n.pitch.value*=std::exp2(offset/1200.);
            else n.pitch.value+=offset/1200.;
            n.pitch.exactRatio.reset();
        }
        n.adaptive={};
    }
    const auto ids=indexNotes(next);
    if(!ids.contains(row.source) || !ids.contains(row.id) ||
       std::abs(hzToCents(ids.at(row.id)->pitch.hz(reference),ids.at(row.source)->pitch.hz(reference))-
                pitchLinkCents(row.relation.interval))>1e-6)
        throw std::invalid_argument("Apply this tuning before converting a relationship.");
    setPitchLink(next,row.source,row.id,row.relation.interval,reference);
    commit(pattern,std::move(next),reference);
}
} // namespace cw
