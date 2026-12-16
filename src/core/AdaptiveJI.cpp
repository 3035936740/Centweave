// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "core/AdaptiveJI.h"
#include "core/ClipSourceWindow.h"
#include "core/NotePitchCurve.h"
#include "core/PedalAutomation.h"
#include <algorithm>
#include <cmath>
#include <deque>
#include <numeric>
#include <unordered_map>
#include <unordered_set>

namespace cw {
namespace {
constexpr auto none=std::size_t(-1);
constexpr double tolerance=1.e-7; // Only for Hz/curve comparisons. Exact cycles use pitchLinkClosure.
using Interval=PitchLinkInterval;
const Interval one{{{1,1}}};
bool exact(const Interval &r) {return !r.cents && !r.factors.empty();}
Interval divide(const Interval &a,const Interval &b) {
    return pitchLinkClosure({a},b).residual;
}
Interval inverse(Interval b) {
    for(auto &r:b.factors)std::swap(r.numerator,r.denominator);
    b.cents=-b.cents;
    return b;
}
Interval multiply(const Interval &a,const Interval &b) {
    auto out=divide(a,inverse(b));
    if(out.factors.size()>256)throw std::invalid_argument("Adaptive search budget exhausted.");
    return out;
}
bool lessBeat(const Beat &a,const Beat &b) {return beatDifference(a,b).whole<0;}
struct Event {
    std::vector<std::size_t> on,off;
    const Marker *marker=nullptr;
};
using Events=std::map<Beat,Event,decltype(&lessBeat)>;

// Consumed MIDI pedals already contribute to the visible duration. For
// unconsumed events, index pedal transitions per source once. A held key
// can be captured on CC66 down. Keys played after that edge cannot.
class Pedals {
    struct Position {
        Beat beat;
        std::uint64_t order=0;
        bool operator<(const Position &other) const {
            return beat==other.beat?order<other.order:lessBeat(beat,other.beat);
        }
    };
    struct Change {
        Position at;
        unsigned controller;
        bool down;
    };
    using Key=std::pair<std::string_view,unsigned>;
    struct Gate {
        std::vector<std::pair<Position,Position>> spans;
        bool held=false;
        void set(Position at,bool down,Beat limit) {
            if(held==down)return;
            held=down;
            if(down)spans.push_back({at,{limit}});
            else spans.back().second=at;
        }
        Position release(Position off,const Position *played=nullptr) const {
            const auto next=std::upper_bound(spans.begin(),spans.end(),off,
                [](const auto &time,const auto &span){return time<span.first;});
            if(next==spans.begin())return off;
            const auto &[begin,end]=*std::prev(next);
            return off<end && (!played || *played<begin)?end:off;
        }
    };
    struct Lane {
        Gate sustain,sostenuto;
        std::vector<Position> stops;
    };
    std::map<Key,Lane> lanes;
    std::string_view capture;
public:
    template<class Charge>
    Pedals(const Pattern &pattern,const AdaptiveContext &ctx,Beat limit,Charge charge):capture(pattern.midiCaptureId) {
        std::map<Key,std::vector<Change>> events;
        for(const auto &cc:pattern.midiControls) {
            charge();
            if(cc.consumed || cc.kind!=MidiControlKind::Controller ||
               (cc.controller!=64 && cc.controller!=66 && cc.controller!=121 && cc.controller!=120))continue;
            const auto order=!capture.empty() && cc.at==cc.orderAt?cc.order:0;
            events[{cc.channelId,cc.midiChannel}].push_back({{cc.at,order},cc.controller,cc.value>=64});
        }
        for(const auto &lane:ctx.pedals) {
            const auto *pedal=pedalAutomationTarget(lane.parameter);
            if(!pedal || pedal->controller==67 || !lane.enabled || lane.outsideArrangement || lane.points.empty())continue;
            std::set<unsigned> channels;
            for(const auto &n:pattern.notes)if(n.channelId==lane.channelId)channels.insert(n.midiChannel);
            bool down=false;
            const auto edge=[&](double beat,double value) {
                const bool next=value>=.5;
                if(next==down)return;
                down=next;
                const auto at=Beat::fromDouble(std::max(0.,beat-ctx.tempoOrigin));
                for(auto ch:channels) {
                    charge();
                    events[{lane.channelId,ch}].push_back({{at},pedal->controller,down});
                }
            };
            edge(ctx.tempoOrigin,lane.points.front().value);
            visitPedalCurve(lane,edge,charge);
        }
        for(auto &[key,controls]:events) {
            auto &lane=lanes[key];
            std::stable_sort(controls.begin(),controls.end(),[](auto a,auto b){return a.at<b.at;});
            for(const auto &[at,cc,down]:controls) {
                charge();
                if(cc==64 || cc==121)lane.sustain.set(at,cc==64 && down,limit);
                if(cc==66 || cc==121)lane.sostenuto.set(at,cc==66 && down,limit);
                if(cc==120)lane.stops.push_back(at);
            }
        }
    }
    Beat end(const Note &n) const {
        const auto off=combineBeat(n.start,n.duration,1);
        const auto track=lanes.find({n.channelId,n.midiChannel});
        if(track==lanes.end())return off;
        const auto &lane=track->second;
        // Match chased MIDI order where it survived editing. Otherwise
        // controllers at the same beat precede releases and then new keys.
        const bool ordered=!capture.empty() && capture==n.midiCaptureId;
        const Position on{n.start,ordered && n.midiOrder && n.midiOrderAt==n.start?n.midiOrder:UINT64_MAX};
        const Position up{off,ordered && n.midiOffOrder && n.midiOffOrderAt==off?n.midiOffOrder:UINT64_MAX};
        const auto release=lane.sustain.release(lane.sostenuto.release(up,&on));
        const auto stop=std::upper_bound(lane.stops.begin(),lane.stops.end(),on);
        return stop!=lane.stops.end() && *stop<release?stop->beat:release.beat;
    }
};

struct Voice {
    std::size_t index=none,origin=none;
    double hz=0.,offset=0.;
    Interval product; // relative to this voice's established origin
    Interval inherited; // a comparison already reported on this exact path
};
struct Choice {
    Voice voice;
    AdaptiveRow row;
    double cost=0.;
};
struct Beam {
    std::vector<Choice> choices;
    double cost=0.;
};
struct Stop {};
struct Degree {
    double hz;
    std::int64_t cycle;
    bool onGrid;
};
struct Memory {
    Voice first,last;
    std::int64_t firstCycle=0,lastCycle=0;
    Beat until;
};
struct History {
    std::map<double,Memory> sameDegree;
    std::map<std::size_t,Voice> active;
    std::optional<Voice> lastAnchor,initial;
    Beat lastEnd;
};
struct Bound {
    std::size_t size=0;
    std::optional<double> fixed;
    std::optional<Voice> first;
    bool keepCurves=false;
};
struct Option {
    Interval ratio;
    unsigned sources;
    double height;
};
double complexity(const Interval &interval) {
    double bits=0.;
    for(const auto factor:interval.factors)bits+=tenneyHeight(factor);
    return bits;
}

// Each search works on one immutable pattern snapshot. All costs are in
// cents-equivalent units. Candidate and beam limits bound polyphonic branching.
class Analysis {
    const Pattern &pattern;
    const AdaptiveContext &ctx;
    LinkSnapCache space;
    const AdaptiveSettings &settings;
    std::span<const LinkCandidate> recent;
    std::stop_token stop;
    AdaptiveResult result;
    std::shared_ptr<const std::string> recipe;
    std::vector<double> base;
    std::vector<Beat> end;
    std::vector<std::size_t> component;
    std::map<std::size_t,Bound> bounds;
    std::map<std::size_t,AdaptiveTuning> layers;
    std::vector<bool> selected;
    std::size_t manual=none;
    bool hasCandidates=false;
    std::optional<LinkMarkerGrid> grid;
    const Marker *marker=nullptr;
    double period=0.;
    std::optional<TuningRatio> periodRatio;
    // Hold a single rooted path index. Charge rebuilding against the work limit.
    std::optional<PitchLinkPaths> manualPaths;
    const Note &note(std::size_t i) const {return pattern.notes[i];}
    const std::string &id(std::size_t i) const {return note(i).id;}
    void charge(std::size_t n=1) {
        if(stop.stop_requested())throw Stop{};
        if(n>ctx.budget-result.work)throw std::invalid_argument("Adaptive search budget exhausted.");
        result.work+=n;
    }
    bool lower(std::size_t a,std::size_t b) const {
        return base[a]!=base[b]?base[a]<base[b]:id(a)<id(b);
    }
    void setGrid(const Marker *m) {
        charge();
        marker=m;
        const auto &g=m && m->scaleGrid?*m->scaleGrid:ctx.grid;
        selectLinkPeriod(space,g.scale);
        Document document;
        document.referenceHz=ctx.referenceHz;
        grid.emplace(document,g);
        if(g.scale.periodic() && !g.scale.keyboardMapping) {
            const auto p=scalePeriod(g.scale);
            period=p.cents;
            periodRatio=parseTuningPeriod(p.token);
        }else{
            period=0.;
            periodRatio.reset();
        }
        hasCandidates|=std::ranges::any_of(space.choices,[](const auto &c){return exact(c.interval);}) ||
            (space.settings.recentEnabled && !space.settings.only &&
             std::ranges::any_of(recent,[](const auto &c){return exact(c.interval);}));
    }
    bool useMarker() const {return marker && !space.settings.only && space.settings.markers;}
    Degree degree(std::size_t i) const {
        const auto hz=base[i];
        const auto target=grid->snap.nearest(hz);
        if(!(target>0) || std::abs(hzToCents(target,hz))>tolerance)return {hz,0,false};
        if(!periodRatio || period<=0.)return {target,0,true};
        // No pitch-class folding unless the original, unadjusted pitch is
        // actually on the active grid and the period is exactly representable.
        const double d=hzToCents(target,ctx.referenceHz)-grid->grid.scale.rootCents;
        const double n=std::floor((d+1.e-8)/period);
        if(std::abs(n)>1000000.)return {target,0,true};
        return {target*std::exp2(-n*period/1200.),std::int64_t(n),true};
    }
    auto memory(History &h,const Degree &d) const {
        auto &bank=h.sameDegree;
        auto it=bank.lower_bound(d.hz*(d.onGrid?1.-1.e-11:1.));
        if(it!=bank.end() && (d.hz==it->first ||
           (d.onGrid && std::abs(hzToCents(it->first,d.hz))<=1.e-8)))return it;
        return bank.end();
    }
    std::optional<Interval> comparable(const Voice &v,const Voice &old,std::int64_t cycles) const {
        if(v.origin!=old.origin || !exact(v.product) || !exact(old.product) ||
           std::abs(cycles)>128 || (cycles && !periodRatio))return {};
        if(!cycles)return old.product;
        auto r=*periodRatio;
        if(cycles<0)std::swap(r.numerator,r.denominator);
        Interval span;
        span.factors.assign(std::size_t(std::abs(cycles)),r);
        return multiply(old.product,span);
    }
    bool pinned(std::size_t i) const {
        return !selected[i] || ctx.locked.contains(id(i)) ||
            (settings.anchor==AdaptiveAnchor::Manual && id(i)==ctx.manual);
    }
    void pinEndpoints() {
        // Manual edges constrain the connected heads/tails. Using a locked
        // note's attack for its tail would give a different answer from
        // validateAdaptive() on a note with an existing moving curve.
        std::unordered_map<std::string_view,std::size_t> positions;
        for(std::size_t i=0;i<base.size();++i)if(bounds.at(component[i]).size>1)
            positions.emplace(id(i),i);
        const auto pin=[&](std::size_t i,bool tail) {
            if(!pinned(i))return;
            auto &group=bounds.at(component[i]);
            const auto &n=note(i);
            const double offset=adaptiveOffset(n,tail?n.duration.value():0.);
            if(group.fixed && std::abs(*group.fixed-offset)>tolerance)group.keepCurves=true;
            if(const auto *curve=adaptiveCurve(n);selected[i] && curve &&
                std::ranges::any_of(*curve,[&](const auto &p){return std::abs(p.cents-offset)>tolerance;}))
                group.keepCurves=true;
            if(std::abs(offset)>settings.maxShift+tolerance)group.keepCurves=true;
            group.fixed=offset;
        };
        for(std::size_t i=0;i<base.size();++i)for(const auto &edge:note(i).pitchLinks) {
            charge();
            const auto j=positions.at(edge.source);
            if(!selected[i] && !selected[j])continue;
            pin(j,edge.endpoints.sourceTail);
            pin(i,edge.endpoints.targetTail);
        }
    }
    void prepare() {
        validateAdaptiveSettings(settings);
        charge(pattern.notes.size());
        validatePitchLinks(pattern,ctx.referenceHz);
        validateAdaptive(pattern,ctx.referenceHz);
        component=pitchLinkComponents(pattern);
        const std::unordered_set<std::string_view> ids(ctx.selected.begin(),ctx.selected.end());
        Beat limit;
        for(std::size_t i=0;i<base.size();++i) {
            charge();
            const auto &n=note(i);
            const double f=base[i]=n.pitch.hz(ctx.referenceHz);
            if(!std::isfinite(f) || f<1e-6 || f>1e9)throw std::invalid_argument("Invalid frequency");
            selected[i]=ids.contains(n.id) && !n.muted && n.velocity>0;
            auto &group=bounds[component[i]];
            ++group.size;
            if(!selected[i])continue;
            const auto off=combineBeat(n.start,n.duration,1);
            if(lessBeat(limit,off))limit=off;
            if(n.id==ctx.manual)manual=i;
            auto &data=layers[i];
            if(n.adaptive)data.originalPitch=n.adaptive->originalPitch;
            data.locked=ctx.locked.contains(n.id);
            data.manualReference=settings.anchor==AdaptiveAnchor::Manual && i==manual;
            data.recipe=recipe;
            for(auto it=ctx.ignored.lower_bound({n.id,{}});it!=ctx.ignored.end() && it->first==n.id;++it)
                data.ignored.push_back(it->second);
        }
        if(layers.empty())throw std::invalid_argument("Select sounding notes to analyze.");
        const Pedals pedals(pattern,ctx,limit,[&] {charge();});
        for(const auto &[i,unused]:layers)end[i]=pedals.end(note(i));
        std::erase_if(layers,[&](const auto &entry) {
            const auto i=entry.first;
            selected[i]=lessBeat(note(i).start,end[i]);
            return !selected[i];
        });
        if(layers.empty())throw std::invalid_argument("Select sounding notes to analyze.");
        if(settings.anchor==AdaptiveAnchor::Manual && !layers.contains(manual))
            throw std::invalid_argument("Choose a reference note in the selection.");
        if(hasPitchLinks(pattern))pinEndpoints();
    }

    template<class F> void options(const Voice &from,std::size_t to,double target,double radius,F consider) {
        const auto visit=[&](const LinkCandidate &c,bool reverse) {
            charge();
            if(!exact(c.interval) || std::abs((reverse?-c.cents:c.cents)-target)>radius+tolerance)return;
            consider(Option{reverse?inverse(c.interval):c.interval,c.sources,complexity(c.interval)});
        };
        // The inverse describes the same constraint with the edge reversed.
        for(const bool reverse:{false,true}) {
            const double centre=reverse?-target:target;
            auto at=std::ranges::lower_bound(space.choices,centre-radius-tolerance,{},&LinkCandidate::cents);
            for(;at!=space.choices.end() && at->cents<=centre+radius+tolerance;++at)visit(*at,reverse);
            if(!space.settings.only && space.settings.recentEnabled)for(const auto &r:recent)visit(r,reverse);
        }
        if(useMarker()) {
            auto candidate=grid->nearest(from.hz,base[to]);
            if(candidate.interval.factors.empty() && std::isfinite(candidate.cents) &&
               from.origin!=from.index && exact(from.product))
                candidate.interval=grid->viaReference(from.hz,candidate.interval,{inverse(from.product)});
            candidate.sources=LinkScaleMarker;
            if(exact(candidate.interval))hasCandidates=true;
            visit(candidate,false);
        }
    }
    unsigned allowed(const Voice &from,std::size_t i,const Interval &r) {
        unsigned sources=0;
        options(from,i,pitchLinkCents(r),tolerance,[&](const Option &o){
            if(pitchLinkClosure({o.ratio},r).consistent)sources|=o.sources;
        });
        return sources;
    }
    bool ignored(std::size_t i,std::size_t from) const {
        return ctx.ignored.contains({id(i),id(from)});
    }
    Choice plain(std::size_t i,Beat at,double offset,bool anchor) {
        Choice c;
        c.voice={i,i,base[i]*std::exp2(offset/1200.),offset,one};
        c.row.id=id(i);
        c.row.beat=at;
        c.row.duration=note(i).duration;
        c.row.baseHz=base[i];
        c.row.targetHz=c.voice.hz;
        c.row.offset=offset;
        if(marker)c.row.marker=marker->label.empty()?marker->id:marker->label;
        auto &r=c.row.relation;
        r.at=combineBeat(at,note(i).start,-1);
        r.anchor=anchor;
        return c;
    }
    Choice linked(std::size_t i,Beat at,const Voice &source,const Option &o,bool anchor) {
        const auto hz=pitchLinkedFrequency(source.hz,o.ratio);
        auto c=plain(i,at,hzToCents(hz,base[i]),anchor);
        c.voice.origin=source.origin;
        c.voice.product=multiply(source.product,o.ratio);
        c.voice.inherited=source.inherited;
        auto &r=c.row.relation;
        r.source=c.row.source=id(source.index);
        c.row.sourceHz=source.hz;
        r.interval=o.ratio;
        r.sources=o.sources;
        return c;
    }

    double current(std::size_t i,Beat at,const History &h) const {
        if(const auto old=h.active.find(i);old!=h.active.end())return old->second.offset;
        return adaptiveOffset(note(i),combineBeat(at,note(i).start,-1).value());
    }
    std::optional<double> fixed(std::size_t i,Beat at,const History &h,bool common) {
        const auto &group=bounds.at(component[i]);
        // Pedal tails still constrain harmony, but the host might have
        // released that voice's per-note pitch channel at logical Note Off.
        if(!lessBeat(at,combineBeat(note(i).start,note(i).duration,1)))return current(i,at,h);
        if(group.first)return group.first->offset;
        if(group.size==1 && pinned(i))return adaptiveOffset(note(i),combineBeat(at,note(i).start,-1).value());
        if(group.fixed)return group.fixed;
        if(h.active.contains(i) && (settings.sustain==AdaptiveSustain::Hold || common))
            return current(i,at,h);
        return {};
    }
    bool legal(const Voice &v,const std::optional<double> &lock) const {
        return std::isfinite(v.hz) && v.hz>=1e-6 && v.hz<=1.e9 &&
            (!lock || std::abs(*lock-v.offset)<=tolerance) &&
            std::abs(v.offset)<=settings.maxShift+tolerance;
    }
    std::optional<Choice> hard(std::size_t i,Beat at,const Voice &source,bool anchor) {
        if(!manualPaths || manualPaths->source!=source.index) {
            charge(base.size());
            manualPaths.emplace(pattern,source.index,ctx.referenceHz);
        }
        const auto path=manualPaths->to(i);
        if(!path)throw std::invalid_argument("Invalid pitch link endpoints.");
        if(path->includesCents || !exact(path->interval)) {
            auto c=plain(i,at,source.offset,anchor);
            c.row.source=c.row.relation.source=id(source.index);
            c.row.relation.sources=LinkExistingPath;
            c.row.uncertain=true;
            c.row.reason="Manual cent path held";
            return c;
        }
        auto c=linked(i,at,source,{path->interval,LinkExistingPath,0.},anchor);
        c.voice.offset=c.row.offset=source.offset;
        c.voice.hz=c.row.targetHz=base[i]*std::exp2(source.offset/1200.);
        c.row.reason="Manual relationship held";
        if(allowed(source,i,path->interval))return c;
        // A near alternative may disagree with the exact path. Do not impose
        // a new edge or infer that a different manual tuning is a mistake.
        const double target=pitchLinkCents(path->interval);
        double best=std::numeric_limits<double>::infinity();
        std::optional<Interval> requested;
        options(source,i,target,settings.maxShift,[&](const Option &o) {
            const double cost=std::abs(pitchLinkCents(o.ratio)-target)*settings.pitchWeight+
                              o.height*settings.heightWeight;
            if(cost<best) {best=cost;requested=o.ratio;}
        });
        if(!requested)return c;
        LinkCompensationQuery query{*requested};
        query.maximum=space.maxComma;
        auto proposals=query.calculate(&*path);
        if(!proposals.conflict)return c;
        auto &r=c.row.relation;
        r.unresolved=true;
        r.comma=pitchLinkClosure(*path,*requested).residual;
        c.row.reason="Proposed ratio conflicts with the manual path";
        if(!proposals.choices.empty() && settings.comma!=AdaptiveComma::Preserve) {
            proposals.markSpace(space);
            c.row.offer=proposals.choices.front();
            c.row.decision=id(i)+"@"+id(source.index)+"="+linkInput(*requested);
            // A user can acknowledge the existing hard path. It is not a new
            // out-of-space automatic constraint and never changes the notes.
            if(settings.comma==AdaptiveComma::Offer && ctx.accepted.contains(c.row.decision)) {
                r.unresolved=false;
                r.compensated=true;
                c.row.reason="Manual relationship held";
            }else if(settings.comma!=AdaptiveComma::Offer)c.row.blocked=true;
        }
        return c;
    }
    void checkDrift(Choice &c,const Voice &from,const History &h,const Degree &d,
                    const Memory *previous,std::optional<double> lock) {
        if(!previous || !exact(c.row.relation.interval))return;
        const auto &v=c.voice;
        const auto earlier=comparable(v,previous->last,d.cycle-previous->lastCycle);
        const auto origin=comparable(v,previous->first,d.cycle-previous->firstCycle);
        if(!earlier || !origin)return;
        auto &r=c.row.relation;
        const auto step=divide(v.product,*earlier);
        const auto sum=divide(v.product,*origin);
        // A changed center can propagate through an entire chord. Compare
        // products, not cent distances, and report that origin only once.
        const bool propagated=sum!=one && exact(from.inherited) &&
            pitchLinkClosure({from.inherited},sum).consistent;
        const bool newComma=step!=one && !propagated;
        if(newComma)r.comma=step;
        c.voice.inherited=sum==one?Interval{}:sum;
        r.accumulated=c.voice.inherited;
        if(settings.comma==AdaptiveComma::Preserve)return;
        const bool limit=settings.comma==AdaptiveComma::Limit;
        if(limit ? (std::abs(pitchLinkCents(sum))<=settings.maxDrift+tolerance) : !newComma)return;
        // The drift target is the first occurrence of the same degree, while
        // an ordinary return compares with its most recent occurrence.
        const auto expected=divide(limit?*origin:*earlier,from.product);
        LinkCompensationQuery query{r.interval};
        query.expected=expected;
        query.maximum=space.maxComma;
        auto proposals=query.calculate(nullptr);
        if(proposals.choices.empty()) {
            c.row.blocked=true;
            r.unresolved=settings.comma!=AdaptiveComma::Offer;
            c.row.reason="Beyond the comma correction limit";
            return;
        }
        proposals.markSpace(space);
        c.row.offer=proposals.choices.front();
        c.row.decision=id(v.index)+"@"+id(from.index)+"/"+std::to_string(c.row.beat.numerator)+"/"+
            std::to_string(c.row.beat.denominator)+"="+linkInput(r.interval)+"->"+linkInput(expected);
        const auto sources=allowed(from,v.index,expected);
        auto next=linked(v.index,c.row.beat,from,{expected,sources,0.},r.anchor);
        if(!sources || !legal(next.voice,lock) || (h.active.contains(v.index) && r.common)) {
            c.row.blocked=true;
            c.row.reason=!sources?"Correction outside the interval space":"Locked or out of adjustment range";
            if(settings.comma!=AdaptiveComma::Offer)r.unresolved=true;
            return;
        }
        if(settings.comma==AdaptiveComma::Offer && !ctx.accepted.contains(c.row.decision))return;
        r.compensated=true;
        r.interval=c.row.offer->product;
        r.sources=sources;
        c.voice=next.voice;
        c.row.offset=c.voice.offset;
        c.row.targetHz=c.voice.hz;
        const auto adjusted=divide(c.voice.product,*origin);
        r.accumulated=adjusted==one?Interval{}:adjusted;
        c.voice.inherited=r.accumulated;
        c.row.reason="Comma compensated";
    }
    // Penalize missing simultaneous relations. An implied ratio is tested by
    // exact closure, never matched to a nearby fraction by rounding cents.
    double harmony(const Beam &beam,const Voice &v,std::size_t source) {
        double penalty=0.;
        for(const auto &placed:beam.choices) {
            const auto &other=placed.voice;
            if(other.index==source || other.origin!=v.origin || ignored(v.index,other.index))continue;
            charge();
            const auto span=divide(v.product,other.product);
            if(!allowed(other,v.index,span))penalty+=12.;
            else penalty+=.15*settings.heightWeight*complexity(span);
        }
        return penalty/std::max<std::size_t>(1,beam.choices.size());
    }
    std::vector<Choice> extend(const Beam &beam,History &history,std::size_t i,Beat at) {
        const auto &group=bounds.at(component[i]);
        const bool anchor=beam.choices.empty();
        const auto &held=history.active;
        const bool sustaining=held.contains(i);
        const auto d=degree(i);
        auto it=memory(history,d);
        auto *prior=it!=history.sameDegree.end() &&
            at.value()-it->second.until.value()<=settings.memoryBeats ? &it->second:nullptr;
        const bool same=prior && prior->last.index!=i && prior->lastCycle==d.cycle &&
            prior->until==at && base[prior->last.index]==base[i];
        const bool common=settings.anchor==AdaptiveAnchor::Common && (sustaining || same);
        // Keep every compatible common tone. If a previous voice was
        // unresolved it has a different origin and needs a new proof, not
        // just a second onset while both keys happen to remain down.
        const auto compatible=[&](const Voice &v) {
            if(anchor)return true;
            return std::ranges::any_of(beam.choices,[&](const Choice &placed) {
                return !placed.row.relation.unresolved && !ignored(i,placed.voice.index) &&
                    v.origin==placed.voice.origin && exact(v.product) && exact(placed.voice.product);
            });
        };
        auto lock=fixed(i,at,history,common && anchor);
        if(group.keepCurves) {
            // The static component shift cannot represent these hard
            // endpoints. Preserve the entire existing trajectory.
            auto c=plain(i,at,adaptiveOffset(note(i),combineBeat(at,note(i).start,-1).value()),anchor);
            c.row.relation.unresolved=true;
            c.row.reason="Different locked endpoint offsets. Existing curves retained.";
            return {std::move(c)};
        }
        if(group.size>1) {
            if(group.first && group.first->index!=i)return {*hard(i,at,*group.first,anchor)};
            for(const auto &placed:beam.choices)if(component[placed.voice.index]==component[i])
                return {*hard(i,at,placed.voice,anchor)};
        }
        if(sustaining && ((common && compatible(held.at(i))) ||
                          (anchor && (settings.anchor!=AdaptiveAnchor::First || lock))) &&
           (!lock || std::abs(held.at(i).offset-*lock)<=tolerance)) {
            auto c=plain(i,at,held.at(i).offset,anchor);
            c.voice=held.at(i);
            c.row.relation.common=true;
            c.row.reason="Sustained reference";
            c.cost=harmony(beam,c.voice,none);
            return {std::move(c)};
        }
        if(common && same && compatible(prior->last) && !ignored(i,prior->last.index)) {
            auto c=linked(i,at,prior->last,{one,0,0.},anchor);
            if(legal(c.voice,lock)) {
                c.row.relation.common=true;
                c.row.reason="Rearticulated common tone";
                c.cost=harmony(beam,c.voice,c.voice.index);
                return {std::move(c)};
            }
        }
        const auto previous=current(i,at,history);
        std::vector<Choice> best;
        auto trySource=[&](const Voice &source,bool secondary) {
            if(source.index==i || ignored(i,source.index))return;
            const auto target=hzToCents(base[i],source.hz);
            options(source,i,target,settings.maxShift,[&](const Option &opt) {
                const auto offset=pitchLinkCents(opt.ratio)-target;
                if(lock && std::abs(*lock-offset)>tolerance)return;
                auto c=linked(i,at,source,opt,anchor);
                if(!legal(c.voice,lock))return;
                c.row.uncertain=!d.onGrid;
                c.row.relation.common=common && std::abs(c.voice.offset-previous)<=tolerance;
                c.row.reason=anchor?"Reference transfer":secondary?"Through another voice":"From the reference";
                checkDrift(c,source,history,d,prior,lock);
                // Height weight is cents/bit. Other weights multiply cents.
                const double shift=std::abs(c.voice.offset);
                c.cost=settings.pitchWeight*shift+settings.heightWeight*opt.height+
                    (sustaining?settings.stability*std::abs(c.voice.offset-previous):0.)+
                    (anchor?.15*shift:0.)+(secondary?8.:0.);
                if(beam.choices.size()>1)c.cost+=harmony(beam,c.voice,source.index);
                if(c.row.blocked && settings.comma==AdaptiveComma::Limit)c.cost+=settings.maxShift+100.;
                if(prior && !sustaining)c.cost+=.05*std::abs(c.voice.offset-prior->last.offset);
                for(auto &old:best)if(old.voice.origin==c.voice.origin &&
                   std::abs(old.voice.offset-c.voice.offset)<=tolerance &&
                   pitchLinkClosure({old.voice.product},c.voice.product).consistent) {
                    if(c.cost<old.cost)old=std::move(c);
                    else if(c.row.source==old.row.source)old.row.relation.sources|=c.row.relation.sources;
                    return;
                }
                best.push_back(std::move(c));
                if(best.size()>6)best.erase(std::ranges::max_element(best,{},&Choice::cost));
            });
        };
        if(anchor) {
            const bool explicitNote=settings.anchor==AdaptiveAnchor::Manual && manual==i;
            if(!explicitNote) {
                if(settings.anchor==AdaptiveAnchor::First && history.initial)trySource(*history.initial,false);
                else if(settings.anchor==AdaptiveAnchor::Manual && manual!=none &&
                        (!settings.resetDisconnected || component[i]==component[manual])) {
                    const auto reference=plain(manual,note(manual).start,adaptiveOffset(note(manual),0.),true);
                    trySource(reference.voice,false);
                }else if(settings.transfer && history.lastAnchor &&
                         at.value()-history.lastEnd.value()<=settings.memoryBeats)
                    trySource(*history.lastAnchor,false);
            }
            if(best.empty()) {
                auto c=plain(i,at,lock.value_or(sustaining?previous:0.),true);
                c.row.reason=explicitNote?"Manual reference":history.initial?"New reference":"Initial reference";
                c.row.uncertain=!d.onGrid;
                return {std::move(c)};
            }
        }else{
            for(const auto &placed:beam.choices) {
                if(!placed.row.relation.unresolved)trySource(placed.voice,!placed.row.relation.anchor);
            }
        }
        if(best.empty()) {
            auto c=plain(i,at,lock.value_or(previous),anchor);
            c.cost=1.e8;
            c.row.relation.unresolved=true;
            c.row.relation.common=common;
            c.row.reason=lock?"Locked or out of adjustment range":"No compatible ratio in range";
            c.row.uncertain=!d.onGrid;
            return {std::move(c)};
        }
        std::stable_sort(best.begin(),best.end(),[](const auto &a,const auto &b){return a.cost<b.cost;});
        return best;
    }

    void output(History &history,Choice &choice,Beat at) {
        const auto &voice=choice.voice;
        const auto i=voice.index;
        auto &data=layers.at(i);
        auto &group=bounds.at(component[i]);
        if(group.size>1 && !group.first)group.first=voice;
        auto &row=choice.row;
        row.manualGroup=group.size>1;
        const auto &r=row.relation;
        auto &curve=data.offsets;
        const bool locked=pinned(i) || group.keepCurves;
        if(curve.empty() && locked && adaptiveCurve(note(i)))curve=*adaptiveCurve(note(i));
        if(curve.empty())curve.push_back({{},voice.offset,true});
        else if(!locked && std::abs(curve.back().cents-voice.offset)>tolerance) {
            const auto atBeat=r.at.value();
            const auto before=noteCurveValueAt(curve,atBeat,0.,[](const auto &p){return p.cents;});
            // A second change can cut an unfinished ramp in two.
            while(!curve.empty() && !lessBeat(curve.back().at,r.at))curve.pop_back();
            Beat finish=r.at;
            if(settings.sustain==AdaptiveSustain::Smooth) {
                const auto t=ctx.tempoOrigin+at.value();
                const auto target=ctx.tempo.beatAt(ctx.tempo.secondsAt(t)+settings.smoothMs*.001);
                const auto maxLength=combineBeat(end[i],note(i).start,-1);
                finish=Beat::fromDouble(std::min(maxLength.value(),atBeat+target-t));
                if(lessBeat(r.at,finish)) {
                    curve.push_back({r.at,before,false});
                    row.transition=true;
                }else finish=r.at;
            }
            curve.push_back({finish,voice.offset,true});
        }
        if(data.relations.size()>=4096 || curve.size()>4096 || result.rows.size()>=100000)
            throw std::invalid_argument("Adaptive search budget exhausted.");
        if(!r.comma.factors.empty())row.commaName=commaName(r.comma);
        data.relations.push_back(r);
        if(r.unresolved)++result.unresolved;
        result.rows.push_back(std::move(row));
        history.active[i]=voice;
        const auto d=degree(i);
        auto it=memory(history,d);
        if(it==history.sameDegree.end()) {
            history.sameDegree.emplace(d.hz,Memory{voice,voice,d.cycle,d.cycle,end[i]});
        }else {
            auto &slot=it->second;
            if(at.value()-slot.until.value()>settings.memoryBeats || voice.origin!=slot.first.origin) {
                slot.first=voice;
                slot.firstCycle=d.cycle;
            }
            slot.last=voice;
            slot.lastCycle=d.cycle;
            slot.until=end[i];
        }
    }
    void chord(History &h,Beat at,const std::set<std::size_t> &active) {
        // Keep at most twelve compatible partial assignments. Ties retain
        // stable frequency/ID and interval order, independent of storage order.
        charge(active.size());
        std::vector<std::size_t> order(active.begin(),active.end());
        const auto priority=[&](std::size_t i) {
            if(settings.anchor==AdaptiveAnchor::Manual && manual==i)return -1;
            if(settings.anchor==AdaptiveAnchor::Common) {
                if(h.active.contains(i))return ctx.locked.contains(id(i))?0:1;
                const auto m=memory(h,degree(i));
                if(m!=h.sameDegree.end() && m->second.until==at && base[m->second.last.index]==base[i])
                    return ctx.locked.contains(id(i))?2:3;
            }
            return 4;
        };
        std::map<std::size_t,int> rank;
        for(auto i:order)rank[i]=priority(i);
        std::ranges::sort(order,[&](auto a,auto b) {
            return rank.at(a)!=rank.at(b)?rank.at(a)<rank.at(b):lower(a,b);
        });
        std::vector<Beam> beam(1);
        for(const auto i:order) {
            std::vector<Beam> next;
            for(const auto &partial:beam) {
                for(auto &c:extend(partial,h,i,at)) {
                    charge(1+partial.choices.size());
                    auto &b=next.emplace_back(partial);
                    b.cost+=c.cost;
                    b.choices.push_back(std::move(c));
                }
            }
            std::stable_sort(next.begin(),next.end(),[](const auto &a,const auto &b){return a.cost<b.cost;});
            if(next.size()>12)next.resize(12);
            beam=std::move(next);
        }
        auto &winner=beam.front();
        h.lastAnchor=winner.choices.front().voice;
        if(!h.initial)h.initial=h.lastAnchor;
        for(auto &c:winner.choices)output(h,c,at);
    }
    void runPart(Events &events) {
        History history;
        std::set<std::size_t> active;
        setGrid(nullptr);
        for(auto &[at,event]:events) {
            charge();
            for(auto i:event.off) {
                history.active.erase(i);
                active.erase(i);
            }
            if(event.marker) {
                setGrid(event.marker);
                history.sameDegree.clear();
            }
            active.insert(event.on.begin(),event.on.end());
            // Silence starts at the previous sounding event's final release.
            // A new onset or a marker in the gap must not refresh that clock.
            if(!event.off.empty() || !history.active.empty())history.lastEnd=at;
            if(active.empty())continue;
            chord(history,at,active);
        }
    }
public:
    Analysis(const Pattern &p,const AdaptiveContext &context,const LinkSnapCache &cache,
             std::span<const LinkCandidate> history,std::stop_token token)
        :pattern(p),ctx(context),space(cache),settings(space.settings.adaptive),recent(history),stop(token),
         recipe(std::make_shared<const std::string>(linkRecipe(space.settings,history))),
         base(p.notes.size()),end(p.notes.size()),selected(p.notes.size()) {}
    AdaptiveResult run() {
        prepare();
        std::map<std::size_t,Events> parts;
        for(auto &[i,unused]:layers) {
            const auto root=component[i];
            const auto part=settings.resetDisconnected && bounds.at(root).size>1?root:none;
            auto &events=parts.try_emplace(part,lessBeat).first->second;
            events[note(i).start].on.push_back(i);
            events[end[i]].off.push_back(i);
        }
        for(auto &[part,events]:parts) {
            charge(ctx.markers.size());
            for(const auto &m:ctx.markers)events[m.at].marker=&m;
            runPart(events);
        }
        if(!hasCandidates || space.settings.off)
            throw std::invalid_argument("No exact ratios in this interval space. Original pitches retained.");
        for(auto &[i,layer]:layers)
            result.layers[id(i)].data=std::make_shared<const AdaptiveTuning>(std::move(layer));
        std::stable_sort(result.rows.begin(),result.rows.end(),
            [](const auto &a,const auto &b){return lessBeat(a.beat,b.beat);});
        if(stop.stop_requested())throw Stop{};
        return std::move(result);
    }
};
} // namespace

AdaptiveResult analyzeAdaptive(const Pattern &pattern,const AdaptiveContext &ctx,const LinkSnapCache &cache,
                               std::span<const LinkCandidate> recent,std::stop_token stop) {
    try {
        if(stop.stop_requested())throw Stop{};
        return Analysis(pattern,ctx,cache,recent,stop).run();
    }catch(const Stop &) {
        return {.cancelled=true};
    }catch(const std::exception &e) {
        return {.error=e.what()};
    }
}
} // namespace cw
