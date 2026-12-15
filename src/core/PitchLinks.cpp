// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "core/PitchLinkSnap.h"
#include "core/BeatMath.h"
#include <array>
#include <cstdio>
#include <limits>
#include <numeric>
#include <tuple>
#include <unordered_map>
#include <unordered_set>

namespace cw {
namespace {
constexpr auto none=std::numeric_limits<std::size_t>::max();
constexpr double tolerance=.00001; // cents
constexpr double minHz=.000001, maxHz=1e9;
struct Edge {std::size_t source,target,index;};
struct Arc {std::size_t other,edge; bool inverse;};

struct Graph {
    const Pattern &pattern;
    std::unordered_map<std::string_view,std::size_t> ids;
    std::vector<Edge> edges;
    std::vector<std::vector<Arc>> neighbors;
    explicit Graph(const Pattern &p) : pattern(p),neighbors(p.notes.size()) {
        for(std::size_t i=0;i<p.notes.size();++i)ids.emplace(p.notes[i].id,i);
        for(std::size_t i=0;i<p.notes.size();++i)for(std::size_t j=0;j<p.notes[i].pitchLinks.size();++j) {
            const auto found=ids.find(p.notes[i].pitchLinks[j].source);
            if(found==ids.end() || found->second==i)throw std::invalid_argument("Invalid pitch link endpoints.");
            const auto edge=edges.size();
            edges.push_back({found->second,i,j});
            neighbors[found->second].push_back({i,edge,false});
            neighbors[i].push_back({found->second,edge,true});
        }
    }
    const PitchLinkInterval &interval(std::size_t index) const {
        const auto &edge=edges[index];
        return pattern.notes[edge.target].pitchLinks[edge.index].interval;
    }
    std::size_t id(std::string_view name) const {
        const auto it=ids.find(name);
        if(it==ids.end())throw std::invalid_argument("Pitch link note no longer exists.");
        return it->second;
    }
};

struct Tree {
    std::vector<std::size_t> nodes,parent;
    std::vector<Arc> path;
    std::vector<double> cents;
    explicit Tree(const Graph &g)
        : parent(g.neighbors.size(),none),path(g.neighbors.size()),cents(g.neighbors.size()) {}
    Tree(const Graph &g,std::size_t root):Tree(g){reset(g,root);}
    void reset(const Graph &g,std::size_t root) {
        for(const auto node:nodes)parent[node]=none;
        nodes.assign(1,root);
        parent[root]=root;
        cents[root]=0.;
        for(std::size_t i=0;i<nodes.size();++i)
            for(const auto arc:g.neighbors[nodes[i]])if(parent[arc.other]==none) {
                parent[arc.other]=nodes[i];
                path[arc.other]=arc;
                cents[arc.other]=cents[nodes[i]]+pitchLinkCents(g.interval(arc.edge))*(arc.inverse?-1.:1.);
                nodes.push_back(arc.other);
            }
    }
};

struct SelectedPitchMovement {
    std::vector<bool> selected;
    bool linked=false;
    SelectedPitchMovement(const Graph &graph,std::span<const std::string_view> selection)
        :selected(graph.neighbors.size()) {
        // The serialized graph root is not part of the user's selection.
        for(const auto id:selection) {
            const auto node=graph.id(id);
            selected[node]=true;
            linked |= !graph.neighbors[node].empty();
        }
    }
    bool crosses(const Edge &edge)const {return selected[edge.source]!=selected[edge.target];}
};

void append(PitchLinkInterval &result,const PitchLinkInterval &interval,bool inverse) {
    result.cents+=inverse?-interval.cents:interval.cents;
    for(auto factor:interval.factors) {
        if(inverse)std::swap(factor.numerator,factor.denominator);
        // Cancel across the full product before attempting to multiply integers.
        const auto own=std::gcd(factor.numerator,factor.denominator);
        factor.numerator/=own;factor.denominator/=own;
        for(auto &part:result.factors) {
            auto common=std::gcd(factor.numerator,part.denominator);
            factor.numerator/=common;part.denominator/=common;
            common=std::gcd(factor.denominator,part.numerator);
            factor.denominator/=common;part.numerator/=common;
        }
        std::erase(result.factors,TuningRatio{1,1});
        if(factor==TuningRatio{1,1})continue;
        constexpr auto max=std::numeric_limits<std::uint64_t>::max();
        if(!result.factors.empty() && result.factors.back().numerator<=max/factor.numerator &&
           result.factors.back().denominator<=max/factor.denominator) {
            result.factors.back().numerator*=factor.numerator;
            result.factors.back().denominator*=factor.denominator;
        } else result.factors.push_back(factor);
    }
}
PitchLinkInterval shiftedInterval(const PitchLinkInterval &original,const PitchLinkInterval &shift,bool inverse) {
    auto result=original;
    append(result,shift,inverse);
    result.downAtUnison=false;
    return result;
}

PitchLinkInterval between(const Graph &graph,const Tree &tree,std::size_t from,std::size_t to,bool *includesCents=nullptr) {
    std::unordered_set<std::size_t> ancestors;
    for(auto i=from;;i=tree.parent[i]){
        ancestors.insert(i);
        if(i==tree.parent[i])break;
    }
    auto common=to;
    PitchLinkInterval result;
    const auto appendArc=[&](Arc arc,bool inverse) {
        const auto &interval=graph.interval(arc.edge);
        if(includesCents && interval.cents!=0.)*includesCents=true;
        append(result,interval,inverse);
    };
    while(!ancestors.contains(common)) {
        const auto arc=tree.path[common];
        appendArc(arc,arc.inverse);
        common=tree.parent[common];
    }
    for(;from!=common;from=tree.parent[from]) {
        const auto arc=tree.path[from];
        appendArc(arc,!arc.inverse);
    }
    return result;
}

void checkInterval(const PitchLinkInterval &interval) {
    if(!std::isfinite(interval.cents) || interval.factors.size()>100000 ||
       std::ranges::any_of(interval.factors,[](auto f){return !f.numerator || !f.denominator;}))
        throw std::invalid_argument("Invalid pitch link interval.");
}
void checkClosure(const Graph &graph,const Tree &tree,const Edge &edge,const PitchLinkInterval &interval) {
    const double error=pitchLinkCents(interval)-(tree.cents[edge.target]-tree.cents[edge.source]);
    if(std::abs(error)<=tolerance) {
        bool includesCents=interval.cents!=0.;
        auto difference=between(graph,tree,edge.source,edge.target,&includesCents);
        append(difference,interval,true);
        if(includesCents || difference.factors.empty())return;
    }
    char detail[150];
    std::snprintf(detail,sizeof detail,"Pitch link conflict: existing path differs by %+.6f cents (%s).",
                  -error, std::abs(error)<=tolerance?"ratios are not exactly equal":"incompatible intervals");
    std::string message=detail;
    std::vector<std::size_t> path;
    for(auto node=edge.target;path.size()<16;node=tree.parent[node]) {
        path.push_back(node);
        if(tree.parent[node]==node)break;
    }
    if(path.back()==edge.source) {
        message+=" ";
        for(auto it=path.rbegin();it!=path.rend();++it) {
            if(it!=path.rbegin())message+=" → ";
            message+="#"+std::to_string(*it+1);
        }
        auto difference=between(graph,tree,edge.source,edge.target);
        append(difference,interval,true);
        if(!difference.cents && !difference.factors.empty() && difference.factors.size()<=4)
            message+=" ("+linkInput(difference)+")";
    }
    throw std::invalid_argument(message);
}
bool supportedFrequency(double hz) {
    return std::isfinite(hz) && hz>=minHz && hz<=maxHz;
}
void setHz(Note &note,double hz) {
    if(!supportedFrequency(hz))
        throw std::invalid_argument("A linked pitch is outside the supported frequency range.");
    note.pitch={PitchBinding::AbsoluteHz,hz,{}};
}
void storeTransposedPitch(Pitch &pitch,double frequency,double reference) {
    pitch.value=pitch.binding==PitchBinding::AbsoluteHz?frequency:std::log2(frequency/reference);
    pitch.exactRatio.reset();
}

bool matches(const Pattern &pattern,const Edge &edge,double reference) {
    const auto &source=pattern.notes[edge.source],&target=pattern.notes[edge.target];
    const double cents=1200.*(std::log2(target.pitch.hz(reference))-std::log2(source.pitch.hz(reference)));
    return std::abs(cents-pitchLinkCents(target.pitchLinks[edge.index].interval))<=tolerance;
}

struct Components {
    std::vector<std::size_t> parent,size;
    explicit Components(std::size_t n):parent(n),size(n,1) {std::iota(parent.begin(),parent.end(),0);}
    std::size_t root(std::size_t i) {
        while(parent[i]!=i){parent[i]=parent[parent[i]];i=parent[i];}
        return i;
    }
    bool join(std::size_t a,std::size_t b) {
        a=root(a);b=root(b);
        if(a==b)return false;
        if(size[a]<size[b])std::swap(a,b);
        parent[b]=a;size[a]+=size[b];
        return true;
    }
};
}

bool hasPitchLinks(const Pattern &pattern) {
    return std::ranges::any_of(pattern.notes,[](const Note &note){return !note.pitchLinks.empty()||note.pitchLinkAnchor;});
}
bool isPitchLinked(const Pattern &pattern,std::string_view id) {
    return std::ranges::any_of(pattern.notes,[&](const Note &note) {
        return (note.id==id && !note.pitchLinks.empty()) ||
            std::ranges::any_of(note.pitchLinks,[&](const PitchLink &link){return link.source==id;});
    });
}
PitchLinkInterval reducedLink(const PitchLinkInterval &interval) {
    PitchLinkInterval reduced;
    append(reduced,interval,false);
    return reduced;
}
double pitchLinkCents(const PitchLinkInterval &interval) {
    long double cents=interval.cents;
    for(auto factor:interval.factors)
        cents+=1200.L*(std::log2(static_cast<long double>(factor.numerator))-
                       std::log2(static_cast<long double>(factor.denominator)));
    return double(cents);
}
double pitchLinkedFrequency(double frequency,const PitchLinkInterval &interval) {
    if(interval.factors.size()>1)return frequency*std::exp2(pitchLinkCents(interval)/1200.);
    long double hz=frequency;
    for(const auto factor:interval.factors)
        hz=hz*factor.numerator/factor.denominator;
    return double(hz*std::exp2(static_cast<long double>(interval.cents)/1200.L));
}
std::span<const TuningRatio> pitchLinkSeeds() {
    // Octave-reduced choices. The 17- and 19-limit additions are from
    // https://en.xen.wiki/w/Gallery_of_Just_Intervals .
    static constexpr TuningRatio ratios[]={
        {1,1},{2,1},
        {9,8},{4,3},{3,2},
        {10,9},{6,5},{5,4},{8,5},{5,3},{9,5},
        {8,7},{7,6},{9,7},{7,5},{10,7},{7,4},
        {12,11},{11,10},{11,9},{14,11},{11,8},{16,11},{11,7},{18,11},{20,11},{11,6},
        {14,13},{13,12},{13,11},{16,13},{13,10},{18,13},{13,9},{20,13},{13,8},{22,13},{24,13},{13,7},
        {18,17},{17,16},{17,14},{24,17},{17,12},{27,17},{28,17},{17,10},{32,17},{17,9},
        {20,19},{19,18},{19,16},{38,27},{27,19},{19,13},{19,12},{32,19},{19,11},{36,19},{19,10}
    };
    return ratios;
}
TuningRatio nearestPitchLinkRatio(double cents) {
    static const auto ratios=pitchLinkSeeds();
    static const auto centsByRatio=[] {
        std::vector<double> values(ratios.size());
        for(std::size_t i=0;i<values.size();++i)values[i]=1200.*std::log2(ratios[i].value());
        return values;
    }();
    if(!std::isfinite(cents))throw std::invalid_argument("Invalid pitch link interval.");
    // The largest seed numerator is 38. Below the clamped octave the
    // greatest shift is 58, which leaves room for six numerator bits.
    constexpr auto maxOctaves=std::numeric_limits<std::uint64_t>::digits-5;
    const auto magnitude=std::min(std::abs(cents),1200.*maxOctaves);
    const auto octaves=static_cast<unsigned>(magnitude/1200.);
    const double degree=magnitude-1200.*octaves;
    const auto nearest=std::ranges::min_element(centsByRatio,{},[&](double value){return std::abs(value-degree);});
    auto ratio=ratios[nearest-centsByRatio.begin()];
    ratio.numerator<<=octaves;
    const auto common=std::gcd(ratio.numerator,ratio.denominator);
    ratio.numerator/=common;ratio.denominator/=common;
    if(cents<0.)std::swap(ratio.numerator,ratio.denominator);
    return ratio;
}
std::optional<TuningRatio> parsePitchLinkRatio(std::string_view text,bool inverse) {
    const auto first=text.find_first_not_of(" \t");
    if(first==text.npos)return {};
    text=text.substr(first,text.find_last_not_of(" \t")-first+1);
    if(text.starts_with('+'))text.remove_prefix(1);
    std::optional<TuningRatio> ratio;
    const auto dot=text.find('.');
    if(dot==text.npos)ratio=parseTuningRatio(text);
    else {
        auto fraction=text.substr(dot+1);
        const auto last=fraction.find_last_not_of('0');
        fraction=fraction.substr(0,last==fraction.npos?0:last+1);
        if(fraction.size()>19)return {};
        std::string rational(text.substr(0,dot));
        rational+=fraction;
        rational+="/1";
        rational.append(fraction.size(),'0');
        ratio=parseTuningRatio(rational);
    }
    if(ratio && inverse)std::swap(ratio->numerator,ratio->denominator);
    return ratio;
}
std::string pitchLinkLabel(const PitchLinkInterval &interval,bool arrows) {
    std::string label;
    for(auto factor:interval.factors) {
        if(!label.empty())label+=" ";
        if(arrows) {
            const bool down=factor.numerator<factor.denominator ||
                (factor.numerator==factor.denominator && interval.downAtUnison);
            label+=down?"↓ ":"↑ ";
            if(factor.numerator<factor.denominator)std::swap(factor.numerator,factor.denominator);
        }
        label+=std::to_string(factor.numerator)+"/"+std::to_string(factor.denominator);
    }
    if(label.empty() || interval.cents!=0.) {
        char value[48];
        std::snprintf(value,sizeof value,"%.6g¢",std::abs(interval.cents));
        if(!label.empty())label+=" ";
        const bool down=interval.cents<0. || (interval.cents==0. && interval.downAtUnison);
        label+=arrows?(down?"↓ ":"↑ "):(down?"-":"+");
        label+=value;
    }
    return label;
}

void selectPitchLinkAnchors(Pattern &pattern) {
    const Graph graph(pattern);
    Components components(pattern.notes.size());
    for(const auto edge:graph.edges)components.join(edge.source,edge.target);
    std::vector<std::size_t> best(pattern.notes.size(),none);
    std::vector<std::size_t> degree(pattern.notes.size());
    for(std::size_t i=0;i<graph.neighbors.size();++i) {
        if(graph.neighbors[i].empty())continue;
        std::unordered_set<std::size_t> adjacent;
        for(const auto arc:graph.neighbors[i])adjacent.insert(arc.other);
        degree[i]=adjacent.size();
        auto &candidate=best[components.root(i)];
        const auto priority=[&](std::size_t index) {
            const auto &note=pattern.notes[index];
            return std::tuple{degree[index],note.pitchLinkAnchor};
        };
        if(candidate==none || priority(i)>priority(candidate) ||
           (priority(i)==priority(candidate) && pattern.notes[i].id<pattern.notes[candidate].id))
            candidate=i;
    }
    for(std::size_t i=0;i<pattern.notes.size();++i)pattern.notes[i].pitchLinkAnchor=best[components.root(i)]==i;
}

void setPitchLink(Pattern &pattern,std::string_view source,std::string_view target,
                  PitchLinkInterval interval,double reference,PitchLinkEndpoints endpoints) {
    checkInterval(interval);
    for(auto &factor:interval.factors) {
        const auto common=std::gcd(factor.numerator,factor.denominator);
        factor.numerator/=common;
        factor.denominator/=common;
    }
    if(source==target)throw std::invalid_argument("Choose two different notes to link.");
    auto next=pattern;
    const auto to=Graph(next).id(target);
    auto &incoming=next.notes[to].pitchLinks;
    const auto existing=std::ranges::find(incoming,source,&PitchLink::source);
    const auto color=existing==incoming.end()?std::nullopt:existing->arrowColor;
    if(existing!=incoming.end())incoming.erase(existing);
    const Graph graph(next);
    const auto from=graph.id(source);
    const Tree sourceTree(graph,from);
    if(sourceTree.parent[to]!=none) {
        checkClosure(graph,sourceTree,{from,to,0},interval);
    } else {
        const Tree targetTree(graph,to);
        const double base=pitchLinkedFrequency(next.notes[from].pitch.hz(reference),interval);
        for(const auto node:targetTree.nodes)
            setHz(next.notes[node],base*std::exp2(targetTree.cents[node]/1200.));
    }
    // Linked notes carry an absolute base pitch for the existing playback engine.
    for(const auto node:sourceTree.nodes)if(next.notes[node].pitch.binding!=PitchBinding::AbsoluteHz)
        setHz(next.notes[node],next.notes[node].pitch.hz(reference));
    incoming.push_back({std::string(source),std::move(interval),endpoints,color});
    selectPitchLinkAnchors(next);
    // Keep note storage stable for editor references to the active pattern.
    for(std::size_t i=0;i<next.notes.size();++i)pattern.notes[i]=std::move(next.notes[i]);
}

void removePitchLink(Pattern &pattern,std::string_view source,std::string_view target) {
    const auto to=Graph(pattern).id(target);
    std::erase_if(pattern.notes[to].pitchLinks,[&](const PitchLink &link){return link.source==source;});
    selectPitchLinkAnchors(pattern);
}

void remapPitchLinks(Note &note,const std::function<std::string(std::string_view)> &map) {
    for(auto &link:note.pitchLinks)link.source=map(link.source);
    std::erase_if(note.pitchLinks,[](const PitchLink &link){return link.source.empty();});
}

void validatePitchLinks(const Pattern &pattern,double reference) {
    if(!hasPitchLinks(pattern))return;
    const Graph graph(pattern);
    std::vector<bool> visited(pattern.notes.size());
    std::unordered_set<std::string_view> sources;
    for(const auto &note:pattern.notes) {
        sources.clear();
        for(const auto &link:note.pitchLinks) {
            checkInterval(link.interval);
            if(!sources.insert(link.source).second)throw std::invalid_argument("Duplicate pitch link.");
        }
    }
    for(const auto edge:graph.edges)if(!matches(pattern,edge,reference))
        throw std::invalid_argument("A saved pitch link does not match its note pitches.");
    Tree tree(graph);
    for(std::size_t i=0;i<graph.neighbors.size();++i)if(!visited[i] && !graph.neighbors[i].empty()) {
        tree.reset(graph,i);
        for(const auto node:tree.nodes) {
            visited[node]=true;
            for(const auto arc:graph.neighbors[node])
                if(!arc.inverse && (node==i || tree.path[node].edge!=arc.edge) &&
                   (arc.other==i || tree.path[arc.other].edge!=arc.edge))
                    checkClosure(graph,tree,graph.edges[arc.edge],graph.interval(arc.edge));
        }
    }
    auto anchors=pattern;
    selectPitchLinkAnchors(anchors);
    for(std::size_t i=0;i<anchors.notes.size();++i)
        if(pattern.notes[i].pitchLinkAnchor!=anchors.notes[i].pitchLinkAnchor)
            throw std::invalid_argument("Invalid pitch link anchor.");
}

void reconcilePitchLinks(Pattern &pattern,const Pattern &before,double reference) {
    if(!hasPitchLinks(pattern) && !hasPitchLinks(before))return;
    if(pattern.notes==before.notes)return;
    std::unordered_map<std::string_view,std::size_t> remaining;
    for(std::size_t i=0;i<pattern.notes.size();++i)remaining.emplace(pattern.notes[i].id,i);
    // Replacing a note can remove an ID without changing the note count.
    const auto missingId = [&remaining](std::string_view id) { return !remaining.contains(id); };
    const bool deletion = std::ranges::any_of(before.notes, missingId, &Note::id);
    for (auto &note : pattern.notes)
        std::erase_if(note.pitchLinks, [&missingId](const PitchLink &link) {
            return missingId(link.source);
        });
    if(deletion && hasPitchLinks(before)) {
        const Graph old(before),current(pattern);
        Components connected(pattern.notes.size());
        for(const auto edge:current.edges)connected.join(edge.source,edge.target);
        std::vector<bool> visited(before.notes.size());
        Tree tree(old);
        for(std::size_t i=0;i<old.neighbors.size();++i)if(!visited[i] && !old.neighbors[i].empty()) {
            tree.reset(old,i);
            std::optional<std::size_t> first;
            bool groupDeleted=false;
            for(const auto node:tree.nodes) {
                visited[node]=true;
                groupDeleted |= missingId(before.notes[node].id);
            }
            if(!groupDeleted)continue;
            for(const auto node:tree.nodes) {
                const auto found=remaining.find(before.notes[node].id);
                if(found==remaining.end())continue;
                if(!first){first=node;continue;}
                const auto &source=before.notes[*first].id;
                if(connected.join(remaining.at(source),found->second))
                    pattern.notes[found->second].pitchLinks.push_back({source,between(old,tree,*first,node)});
            }
        }
    }
    selectPitchLinkAnchors(pattern);
    const Graph graph(pattern);
    // Property edits can change several pitches at once. Keep every edited
    // pitch and record the residual on each affected edge, including cycles.
    for(const auto edge:graph.edges) {
        if(matches(pattern,edge,reference))continue;
        const auto from=pattern.notes[edge.source].pitch.hz(reference);
        const auto to=pattern.notes[edge.target].pitch.hz(reference);
        if(!supportedFrequency(from) || !supportedFrequency(to))
            throw std::invalid_argument("A linked pitch is outside the supported frequency range.");
        auto &interval=pattern.notes[edge.target].pitchLinks[edge.index].interval;
        interval.cents+=1200.*std::log2(to/from)-pitchLinkCents(interval);
        interval.downAtUnison=false;
    }
}

bool restoreLinkedPitch(Pattern &pattern,std::string_view target,std::string_view source,double reference) {
    const Graph graph(pattern);
    const auto to=graph.id(target);
    auto &incoming=pattern.notes[to].pitchLinks;
    auto link=std::ranges::find(incoming,source,&PitchLink::source);
    if(link==incoming.end() || !canRestoreLinkedPitch(*link))return false;
    auto exact=link->interval;
    exact.cents=0.;
    const double hz=pitchLinkedFrequency(pattern.notes[graph.id(source)].pitch.hz(reference),exact);
    if(!supportedFrequency(hz))
        throw std::invalid_argument("A linked pitch is outside the supported frequency range.");
    // Only the receiver moves. Compensate the other incident links so their
    // opposite endpoints stay put even inside a closed graph.
    const double delta=-link->interval.cents;
    for(const auto arc:graph.neighbors[to]) {
        const auto &edge=graph.edges[arc.edge];
        auto &interval=pattern.notes[edge.target].pitchLinks[edge.index].interval;
        interval.cents+=edge.target==to?delta:-delta;
        interval.downAtUnison=false;
    }
    storeTransposedPitch(pattern.notes[to].pitch,hz,reference);
    return true;
}

bool transposePitchSelection(Pattern &pattern,std::span<const std::string_view> selection,
                             const PitchLinkInterval &shift,double reference) {
    checkInterval(shift);
    if(selection.empty() || (shift.cents==0. && std::ranges::all_of(shift.factors,[](auto factor) {
        return factor.numerator==factor.denominator;
    })))return false;
    const Graph graph(pattern);
    const SelectedPitchMovement moved(graph,selection);
    auto next=pattern;
    for(std::size_t i=0;i<next.notes.size();++i) {
        if(!moved.selected[i])continue;
        auto &pitch=next.notes[i].pitch;
        const double frequency=pitchLinkedFrequency(pitch.hz(reference),shift);
        if(!supportedFrequency(frequency))
            throw std::invalid_argument("The transposition exceeds the supported frequency range.");
        storeTransposedPitch(pitch,frequency,reference);
    }
    for(const auto edge:graph.edges) {
        if(!moved.crosses(edge))continue;
        auto &link=next.notes[edge.target].pitchLinks[edge.index];
        link.interval=shiftedInterval(link.interval,shift,moved.selected[edge.source]);
    }
    pattern=std::move(next);
    return true;
}

bool movePitchLinkedSelection(Pattern &pattern,const Pattern &before,std::span<const std::string_view> selection,
                              Beat delta,double ratio,double reference) {
    if(!hasPitchLinks(before))return false;
    const Graph graph(before);
    const SelectedPitchMovement moved(graph,selection);
    if(!moved.linked)return false;
    if(!std::isfinite(ratio) || ratio<=0.)throw std::invalid_argument("Invalid linked pitch movement.");
    if(ratio!=1.) {
        double low=0.,high=std::numeric_limits<double>::infinity();
        for(std::size_t i=0;i<before.notes.size();++i)if(moved.selected[i]) {
            const double hz=before.notes[i].pitch.hz(reference);
            low=std::max(low,std::min(1.,minHz/hz));
            high=std::min(high,std::max(1.,maxHz/hz));
        }
        ratio=std::clamp(ratio,low,high);
    }
    for(std::size_t i=0;i<before.notes.size();++i)if(moved.selected[i]) {
        const auto &original=before.notes[i];
        if(delta.value() < -original.start.value())delta=combineBeat(Beat{},original.start,-1);
        const double maximum=std::max(0.,1000000.-original.start.value()-original.duration.value());
        if(delta.value()>maximum)
            delta=Beat::fromDouble(std::floor(maximum*1000000.)/1000000.);
    }
    std::vector<std::pair<std::size_t,Beat>> positions;
    for(std::size_t i=0;i<before.notes.size();++i)if(moved.selected[i])
        positions.emplace_back(i,combineBeat(before.notes[i].start,delta,1));
    for(std::size_t i=0;i<before.notes.size();++i)if(moved.selected[i]) {
        auto &note=pattern.notes[i];
        note.start=before.notes[i].start;
        note.pitch=before.notes[i].pitch;
        if(ratio!=1.)storeTransposedPitch(note.pitch,note.pitch.hz(reference)*ratio,reference);
    }
    for(const auto &[index,start]:positions)pattern.notes[index].start=start;
    const PitchLinkInterval shift{{},1200.*std::log2(ratio)};
    for(const auto edge:graph.edges)if(moved.crosses(edge)) {
        const auto &original=before.notes[edge.target].pitchLinks[edge.index].interval;
        pattern.notes[edge.target].pitchLinks[edge.index].interval=ratio==1.?original:
            shiftedInterval(original,shift,moved.selected[edge.source]);
    }
    return true;
}

bool movePitchLinkedNote(Pattern &pattern,const Pattern &before,std::string_view id,Beat delta,
                         double ratio,double reference) {
    return movePitchLinkedSelection(pattern,before,std::span{&id,1},delta,ratio,reference);
}
}
