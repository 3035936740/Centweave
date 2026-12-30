// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "core/PitchLinkSnap.h"
#include "core/Fjs.h"
#include "core/LinkComponents.h"
#include "core/PitchRatioInput.h"
#include "core/BeatMath.h"
#include "core/TuningMonzo.h"
#include <array>
#include <cstdio>
#include <limits>
#include <numbers>
#include <numeric>
#include <tuple>
#include <unordered_map>
#include <unordered_set>

namespace cw {
namespace {
constexpr auto none=std::numeric_limits<std::size_t>::max();
constexpr double tolerance=.00001; // cents
constexpr double minHz=.000001, maxHz=1e9;
struct Edge {std::size_t source,target,index; const PitchLinkInterval *interval=nullptr;};
struct Arc {std::size_t other,edge; bool inverse;};

struct Graph {
    // IDs and intervals borrow from the pattern or snapshot for this traversal.
    std::unordered_map<std::string_view,std::size_t> ids;
    std::vector<Edge> edges;
    std::vector<PitchLinkInterval> mapped;
    std::vector<std::vector<Arc>> neighbors;
    bool hasOffsets=false;
    template<class Score>
    explicit Graph(const Score &p) : neighbors(p.notes.size()) {
        ids.reserve(p.notes.size());
        std::size_t count=0;
        for(std::size_t i=0;i<p.notes.size();++i) {
            ids.emplace(p.notes[i].id,i);
            count+=p.notes[i].pitchLinks.size();
        }
        edges.reserve(count);
        for(std::size_t i=0;i<p.notes.size();++i)for(std::size_t j=0;j<p.notes[i].pitchLinks.size();++j) {
            const auto found=ids.find(p.notes[i].pitchLinks[j].source);
            if(found==ids.end() || found->second==i)throw std::invalid_argument("Invalid pitch link endpoints.");
            const auto &link=p.notes[i].pitchLinks[j];
            const auto *interval=&link.interval;
            if(link.nominal) {
                if(mapped.empty())mapped.reserve(count);
                interval=&mapped.emplace_back(resolvedInterval(link));
            }
            hasOffsets|=interval->cents!=0. || interval->factors.empty();
            const auto edge=edges.size();
            edges.push_back({found->second,i,j,interval});
            neighbors[found->second].push_back({i,edge,false});
            neighbors[i].push_back({found->second,edge,true});
        }
    }
    const PitchLinkInterval &interval(std::size_t index) const {
        return *edges[index].interval;
    }
    bool measured(std::size_t index) const {
        const auto &i=interval(index);
        return i.cents!=0. || i.factors.empty();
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
    struct Prefix {std::size_t origin; PitchLinkPrefix product;};
    std::vector<Prefix> prefixes;
    bool prepared=false;
    void prepareRatios(const Graph &);
    explicit Tree(const Graph &g)
        : parent(g.neighbors.size(),none),path(g.neighbors.size()),cents(g.neighbors.size()) {}
    Tree(const Graph &g,std::size_t root):Tree(g){reset(g,root);}
    void reset(const Graph &g,std::size_t root,std::size_t skip=none,bool preferExact=false) {
        prepared=false;
        for(const auto node:nodes)parent[node]=none;
        nodes.assign(1,root);
        parent[root]=root;
        cents[root]=0.;
        const bool exactFirst=preferExact && g.hasOffsets;
        const auto attach=[&](std::size_t node,Arc arc) {
            parent[arc.other]=node;
            path[arc.other]=arc;
            cents[arc.other]=cents[node]+pitchLinkCents(g.interval(arc.edge))*(arc.inverse?-1.:1.);
            nodes.push_back(arc.other);
        };
        // Finish each exact component before crossing another measured edge.
        // Otherwise a shorter path in cents can mask a conflicting ratio cycle.
        const auto visit=[&](std::size_t start) {
            for(auto i=start;i<nodes.size();++i)
                for(const auto arc:g.neighbors[nodes[i]])
                    if(arc.edge!=skip && parent[arc.other]==none && (!exactFirst || !g.measured(arc.edge)))
                        attach(nodes[i],arc);
        };
        visit(0);
        if(exactFirst)for(std::size_t i=0;i<nodes.size();++i)
            for(const auto arc:g.neighbors[nodes[i]])if(arc.edge!=skip && parent[arc.other]==none) {
                const auto start=nodes.size();
                attach(nodes[i],arc);
                visit(start);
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
// A single fraction covers most paths. For wide products cache only a
// bounded number of prime coordinates per node. Unusual bases and denser
// products fall back to the exact factor chain, never to a cent estimate.
PitchLinkPrefix extendRatio(const PitchLinkPrefix &prior,const PitchLinkInterval &edge,
                            bool inverse,PitchLinkInterval &work) {
    constexpr std::size_t cachedPrimes=32;
    const PitchLinkPrefix uncached{{0,0}};
    if(!prior.stored())return uncached;
    if(edge.factors.empty())return prior;
    if(prior.ratio.numerator) {
        work.factors.clear();
        work.cents=0.;
        if(prior.ratio!=TuningRatio{1,1})work.factors.push_back(prior.ratio);
        append(work,edge,inverse);
        if(work.factors.empty())return {};
        if(work.factors.size()==1)return {work.factors.front()};
    }
    auto powers=prior.ratio.numerator?tuningMonzo(prior.ratio):
        std::optional<PrimeMonzo>(std::in_place,prior.powers.begin(),prior.powers.end());
    if(!powers)return uncached;
    for(const auto factor:edge.factors) {
        const auto part=tuningMonzo(factor);
        if(!part)return uncached;
        powers=combineMonzos(std::move(*powers),*part,inverse);
        if(!powers || powers->size()>cachedPrimes)return uncached;
    }
    if(const auto small=monzoRatio(*powers))return {*small};
    return {{0,0},{powers->begin(),powers->end()}};
}

void Tree::prepareRatios(const Graph &g) {
    if(prepared)return;
    prefixes.resize(parent.size());
    PitchLinkInterval work;
    for(const auto node:nodes) {
        const auto arc=path[node];
        if(node==parent[node] || g.measured(arc.edge)) {
            prefixes[node]={node,{}};
        } else {
            const auto &prior=prefixes[parent[node]];
            prefixes[node]={prior.origin,extendRatio(prior.product,g.interval(arc.edge),arc.inverse,work)};
        }
    }
    prepared=true;
}

template<class Powers>
void appendPowers(PitchLinkInterval &result,const Powers &powers) {
    constexpr auto max=std::numeric_limits<std::uint64_t>::max();
    const auto start=result.factors.size();
    for(const bool down:{false,true}) {
        auto index=start;
        for(auto [prime,exponent]:powers)if((exponent<0)==down) {
            auto remaining=std::abs(std::int64_t(exponent));
            while(remaining>0) {
                if(index==result.factors.size())result.factors.push_back({1,1});
                auto &r=result.factors[index];
                auto &part=down?r.denominator:r.numerator;
                if(part>max/prime) {++index;continue;}
                part*=prime;
                --remaining;
            }
        }
    }
}

// A long chain can have very large intermediate numerators even in a narrow
// register. Cancel prime exponents before packing the result into 64-bit factors.
// Factors outside the JI prime table still use the exact GCD implementation.
PitchLinkInterval pathProduct(const PitchLinkInterval &input) {
    if(input.factors.size()<=32)return reducedLink(input);
    PrimeMonzo powers;
    PitchLinkInterval other;
    for(const auto ratio:input.factors) {
        const auto monzo=tuningMonzo(ratio);
        if(!monzo) {
            other.factors.push_back(ratio);
            continue;
        }
        for(auto [p,e]:*monzo) {
            const auto sum=std::int64_t(powers[p])+e;
            if(sum<std::numeric_limits<int>::min() || sum>std::numeric_limits<int>::max())
                throw std::invalid_argument("Invalid pitch link interval.");
            powers[p]=int(sum);
        }
    }
    PitchLinkInterval result{{},input.cents};
    appendPowers(result,powers);
    append(result,other,false);
    return result;
}

PitchLinkInterval shiftedInterval(const PitchLinkInterval &original,const PitchLinkInterval &shift,bool inverse) {
    auto result=original;
    append(result,shift,inverse);
    result.downAtUnison=false;
    return result;
}

PitchLinkInterval between(const Graph &graph,const Tree &tree,std::size_t from,std::size_t to,bool *includesCents=nullptr) {
    std::unordered_set<std::size_t> ancestors;
    if(tree.parent[to]!=to)for(auto i=from;;i=tree.parent[i]){
        ancestors.insert(i);
        if(i==tree.parent[i])break;
    }
    auto common=to;
    PitchLinkInterval result;
    const auto appendArc=[&](Arc arc,bool inverse) {
        const auto &interval=graph.interval(arc.edge);
        if(includesCents && graph.measured(arc.edge))*includesCents=true;
        result.cents+=inverse?-interval.cents:interval.cents;
        for(auto factor:interval.factors) {
            if(inverse)std::swap(factor.numerator,factor.denominator);
            result.factors.push_back(factor);
        }
    };
    while(common!=tree.parent[common] && !ancestors.contains(common)) {
        const auto arc=tree.path[common];
        appendArc(arc,arc.inverse);
        common=tree.parent[common];
    }
    for(;from!=common;from=tree.parent[from]) {
        const auto arc=tree.path[from];
        appendArc(arc,!arc.inverse);
    }
    return pathProduct(result);
}

void checkInterval(const PitchLinkInterval &interval) {
    if(!std::isfinite(interval.cents) || interval.factors.size()>100000 ||
       std::ranges::any_of(interval.factors,[](auto f){return !f.numerator || !f.denominator;}))
        throw std::invalid_argument("Invalid pitch link interval.");
}
void checkClosure(const Graph &graph,const Tree &tree,const Edge &edge,const PitchLinkInterval &interval) {
    const double error=pitchLinkCents(interval)-(tree.cents[edge.target]-tree.cents[edge.source]);
    if(std::abs(error)<=tolerance) {
        if(interval.cents!=0. || interval.factors.empty())return;
        PitchLinkPath expected;
        if(tree.prepared) {
            const auto &a=tree.prefixes[edge.source],&b=tree.prefixes[edge.target];
            // Different origins mean the tree path crosses a measured offset.
            if(a.origin!=b.origin)return;
            const auto &left=a.product,&right=b.product;
            if(left.ratio.numerator && right.ratio.numerator)
                expected.interval.factors={{left.ratio.denominator,left.ratio.numerator},right.ratio};
            else if(left.stored() && right.stored()) {
                // Compare large products directly in prime coordinates. Only a
                // mismatch needs the full path for conflict diagnostics.
                PitchLinkInterval work;
                if(extendRatio(left,interval,false,work)==right)return;
            }
        }
        if(expected.interval.factors.empty())
            expected.interval=between(graph,tree,edge.source,edge.target,&expected.includesCents);
        if(pitchLinkClosure(expected,interval).consistent)return;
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
    return std::abs(cents-pitchLinkCents(*edge.interval))<=tolerance;
}

using Components=LinkComponents;
// A table link depends on its source row. Any independent return path
// makes that input cyclic. Contract other edges first, then test all table
// edges in one pass, including reverse constraints between the same notes.
void checkTableCycles(const Pattern &pattern,const Graph &graph) {
    if(graph.mapped.empty())return;
    const auto table=[&](const Edge &e) {
        const auto &rule=pattern.notes[e.target].pitchLinks[e.index].nominal;
        return rule && rule->table.has_value();
    };
    if(!std::ranges::any_of(graph.edges,table))return;
    Components components(pattern.notes.size());
    for(const auto &e:graph.edges)if(!table(e))components.join(e.source,e.target);
    for(const auto &e:graph.edges)if(table(e) && !components.join(e.source,e.target))
        throw std::invalid_argument("Freeze a table edge before closing a cycle.");
}
}

std::vector<std::size_t> pitchLinkComponents(const Pattern &pattern) {
    const Graph graph(pattern);
    Components components(pattern.notes.size());
    for(const auto edge:graph.edges)components.join(edge.source,edge.target);
    std::vector<std::size_t> roots(pattern.notes.size());
    for(std::size_t i=0;i<roots.size();++i)roots[i]=components.root(i);
    return roots;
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
PitchLinkClosure pitchLinkClosure(const PitchLinkPath &path,const PitchLinkInterval &candidate) {
    checkInterval(path.interval);
    checkInterval(candidate);
    if(path.includesCents || path.interval.cents!=0. || candidate.cents!=0.) {
        const auto error=pitchLinkCents(path.interval)-pitchLinkCents(candidate);
        if(!std::isfinite(error))throw std::invalid_argument("Invalid pitch link interval.");
        return {{{},error},true,std::abs(error)<=tolerance};
    }
    auto difference=path.interval;
    for(auto factor:candidate.factors)
        difference.factors.push_back({factor.denominator,factor.numerator});
    auto residual=pathProduct(difference);
    const bool closed=residual.factors.empty();
    if(closed)residual.factors.push_back({1,1});
    return {std::move(residual),false,closed};
}

PitchLinkSnapshot::PitchLinkSnapshot(const Pattern &pattern) {
    notes.reserve(pattern.notes.size());
    for(const auto &note:pattern.notes)
        notes.push_back({note.id,note.start,note.pitch,note.pitchLinks});
}

bool PitchLinkSnapshot::matches(const Pattern &pattern) const {
    return std::ranges::equal(notes,pattern.notes,[](const Node &node,const Note &note) {
        return node.id==note.id && node.start==note.start && node.pitch==note.pitch &&
               node.pitchLinks==note.pitchLinks;
    });
}

PitchLinkPaths::PitchLinkPaths(const Pattern &pattern,std::size_t from,double referenceHz,
                               std::optional<std::size_t> replacing,std::string_view referenceNote)
    :PitchLinkPaths(PitchLinkSnapshot(pattern),from,referenceHz,replacing,referenceNote) {}

PitchLinkPaths::PitchLinkPaths(const PitchLinkSnapshot &pattern,std::size_t from,double referenceHz,
                               std::optional<std::size_t> replacing,std::string_view referenceNote)
    :steps_(pattern.notes.size(),Step{none}),source(from),reference(from) {
    const Graph graph(pattern);
    if(from>=steps_.size())throw std::invalid_argument("Missing pitch link source.");
    Tree tree(graph);
    tree.reset(graph,from,none,true);
    const auto requested=graph.ids.find(referenceNote);
    if(requested!=graph.ids.end() && tree.parent[requested->second]!=none)reference=requested->second;
    else {
        const auto order=[&](std::size_t i) {
            const auto &n=pattern.notes[i];
            return std::tuple{n.start.value(),n.pitch.hz(referenceHz),std::string_view(n.id)};
        };
        reference=*std::ranges::min_element(tree.nodes,{},order);
    }
    if(reference!=source)fromReference=between(graph,tree,reference,source);
    if(fromReference.factors.empty() && !fromReference.cents)fromReference.factors.push_back({1,1});

    // Only the edge being replaced is omitted. A reverse link is an independent constraint.
    if(replacing)for(const auto arc:graph.neighbors[from])if(!arc.inverse && arc.other==*replacing) {
        tree.reset(graph,from,arc.edge,true);
        break;
    }
    steps_[from].parent=from;
    PitchLinkInterval work;
    for(const auto node:tree.nodes)if(node!=from) {
        auto &step=steps_[node];
        step.parent=tree.parent[node];
        const auto &prior=steps_[step.parent];
        const auto arc=tree.path[node];
        const auto &edge=graph.interval(arc.edge);
        step.includesCents=prior.includesCents || graph.measured(arc.edge);
        step.offset=prior.offset+(arc.inverse?-edge.cents:edge.cents);
        step.prefix=extendRatio(prior.prefix,edge,arc.inverse,work);
        if(step.prefix.stored())continue;
        // Store only the edge beyond the compact prefix. Copying all preceding
        // factors into each successive node would require quadratic storage.
        step.first=suffixFactors_.size();
        for(auto factor:edge.factors) {
            if(arc.inverse)std::swap(factor.numerator,factor.denominator);
            suffixFactors_.push_back(factor);
        }
        step.last=suffixFactors_.size();
    }
}

bool PitchLinkPaths::contains(std::size_t target) const {
    return target<steps_.size() && steps_[target].parent!=none;
}

std::optional<PitchLinkPath> PitchLinkPaths::to(std::size_t target) const {
    if(!contains(target))return {};
    PitchLinkPath result{{},steps_[target].includesCents};
    auto &v=result.interval;
    const auto *step=&steps_[target];
    v.cents=step->offset;
    while(!step->prefix.stored()) {
        v.factors.insert(v.factors.end(),suffixFactors_.begin()+step->first,suffixFactors_.begin()+step->last);
        step=&steps_[step->parent];
    }
    if(!step->prefix.powers.empty())appendPowers(v,step->prefix.powers);
    else if(step->prefix.ratio!=TuningRatio{1,1})v.factors.push_back(step->prefix.ratio);
    if(step!=&steps_[target])v=pathProduct(v);
    if(v.factors.empty() && !v.cents && !result.includesCents)v.factors.push_back({1,1});
    return result;
}

std::vector<std::size_t> PitchLinkPaths::route(std::size_t target) const {
    std::vector<std::size_t> nodes;
    if(!contains(target))return nodes;
    for(auto i=target;;i=steps_[i].parent) {
        nodes.push_back(i);
        if(i==source)break;
    }
    std::ranges::reverse(nodes);
    return nodes;
}

namespace {
// A residual can be the quotient of two enormous, nearly equal products.
// Keep a binary scale and the low part of each rounded multiplication.
// This is used only for tiny differences. Exact closure still uses the
// integer ratios above, including when a difference is below audio precision.
struct ScaledProduct {
    double high=1.,low=0.;
    int exponent=0;
    void multiply(std::uint64_t n) {
        if(n==1)return;
        const double value=double(n);
        // Recover the bits lost converting a 64-bit integer to double.
        const double remainder=(double(n>>32)*4294967296.-value)+double(std::uint32_t(n));
        const double rounded=high*value;
        const double error=std::fma(high,value,-rounded)+(high*remainder+low*value);
        const double sum=rounded+error;
        int shift;
        high=std::frexp(sum,&shift);
        low=std::ldexp(error-(sum-rounded),-shift);
        exponent+=shift;
    }
};
double smallRatioCents(const PitchLinkInterval &interval) {
    double distance;
    if(interval.factors.size()==1) {
        const auto [n,d]=interval.factors.front();
        distance=(n>=d?double(n-d):-double(d-n))/double(d);
    }else {
        ScaledProduct numerator,denominator;
        for(const auto &factor:interval.factors) {
            numerator.multiply(factor.numerator);
            denominator.multiply(factor.denominator);
        }
        const int shift=numerator.exponent-denominator.exponent;
        const double difference=(std::ldexp(numerator.high,shift)-denominator.high)+
                                (std::ldexp(numerator.low,shift)-denominator.low);
        distance=difference/denominator.high;
    }
    return 1200.*std::log1p(distance)/std::numbers::ln2;
}
} // namespace

double pitchLinkCents(const PitchLinkInterval &interval) {
    if(interval.factors.empty())return interval.cents;
    long double cents=0.;
    for(auto factor:interval.factors)
        cents+=1200.L*(std::log2(static_cast<long double>(factor.numerator))-
                       std::log2(static_cast<long double>(factor.denominator)));
    if(std::abs(cents)<1.)return interval.cents+smallRatioCents(interval);
    return double(cents+interval.cents);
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
static std::optional<TuningRatio> ratioFactor(std::string_view text) {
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
    return ratio;
}
std::optional<TuningRatio> parsePitchLinkRatio(std::string_view text,bool inverse) {
    auto sign=ratioProductSign(text);
    if(sign.empty()) {
        auto ratio=ratioFactor(text);
        if(ratio && inverse)std::swap(ratio->numerator,ratio->denominator);
        return ratio;
    }
    PitchLinkInterval product;
    for(;;) {
        // Bound the work for pasted input, which is parsed during live preview.
        if(product.factors.size()>=256)return {};
        const auto length=sign.empty()?text.size():std::size_t(sign.data()-text.data());
        const auto factor=ratioFactor(text.substr(0,length));
        if(!factor)return {};
        product.factors.push_back(*factor);
        if(sign.empty())break;
        text.remove_prefix(length+sign.size());
        sign=ratioProductSign(text);
    }
    // Cancel across factors before multiplying, including late cancellations
    // that bring a wide intermediate product back into a single fraction.
    PitchLinkInterval reduced;
    append(reduced,product,inverse);
    if(reduced.factors.empty())return TuningRatio{1,1};
    if(reduced.factors.size()>1)reduced=reducedLink(reduced);
    if(reduced.factors.size()!=1)return {};
    return reduced.factors.front();
}
std::string pitchLinkLabel(const PitchLinkInterval &interval,bool arrows) {
    std::string label;
    for(auto factor:interval.factors) {
        if(!label.empty())label+=" × ";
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
    std::vector<bool> nominal(pattern.notes.size());
    for(const auto &edge:graph.edges)if(pattern.notes[edge.target].pitchLinks[edge.index].nominal)
        nominal[components.root(edge.source)]=true;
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
            return std::tuple{nominal[components.root(index)] && note.pitchLinkAnchor,
                              nominal[components.root(index)] && note.pitchLinks.empty(),degree[index],note.pitchLinkAnchor};
        };
        if(candidate==none || priority(i)>priority(candidate) ||
           (priority(i)==priority(candidate) && pattern.notes[i].id<pattern.notes[candidate].id))
            candidate=i;
    }
    for(std::size_t i=0;i<pattern.notes.size();++i)pattern.notes[i].pitchLinkAnchor=best[components.root(i)]==i;
}

void setPitchLink(Pattern &pattern,std::string_view source,std::string_view target,
                  PitchLinkInterval interval,double reference,PitchLinkEndpoints endpoints,std::optional<NominalLink> nominal,
                  bool keepTarget) {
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
    Tree sourceTree(graph);
    const auto effective=nominal?PitchLinkInterval{{},nominal->mappedCents+interval.cents}:interval;
    sourceTree.reset(graph,from,none,!nominal && interval.cents==0.);
    if(sourceTree.parent[to]!=none) {
        if(nominal && nominal->table)throw std::invalid_argument("Freeze a table edge before closing a cycle.");
        checkClosure(graph,sourceTree,{from,to,0},effective);
    } else {
        const Tree targetTree(graph,to);
        const auto &fixed=keepTarget?targetTree:sourceTree;
        const auto &moving=keepTarget?sourceTree:targetTree;
        if(nominal || keepTarget) {
            for(auto node:moving.nodes)next.notes[node].pitchLinkAnchor=false;
            if(!std::ranges::any_of(fixed.nodes,[&](auto n){return next.notes[n].pitchLinkAnchor;}))
                next.notes[keepTarget?to:from].pitchLinkAnchor=true;
        }
        // The edge itself stays directed from source to target (including
        // target-onset mapping). Only the side translated by the solve changes.
        const double base=keepTarget?next.notes[to].pitch.hz(reference)/pitchLinkedFrequency(1.,effective):
            pitchLinkedFrequency(next.notes[from].pitch.hz(reference),effective);
        for(const auto node:moving.nodes)
            setHz(next.notes[node],base*std::exp2(moving.cents[node]/1200.));
        if(keepTarget)for(const auto node:fixed.nodes)if(next.notes[node].pitch.binding!=PitchBinding::AbsoluteHz)
            setHz(next.notes[node],next.notes[node].pitch.hz(reference));
    }
    // Linked notes carry an absolute base pitch for the existing playback engine.
    for(const auto node:sourceTree.nodes)if(next.notes[node].pitch.binding!=PitchBinding::AbsoluteHz)
        setHz(next.notes[node],next.notes[node].pitch.hz(reference));
    incoming.push_back({std::string(source),std::move(interval),endpoints,color,std::move(nominal)});
    if(sourceTree.parent[to]!=none && !graph.mapped.empty())checkTableCycles(next,Graph(next));
    selectPitchLinkAnchors(next);
    if(std::ranges::any_of(pattern.notes,[](const Note &n){return bool(n.fjsOrigin);})) {
        const FjsIndex prior(pattern);
        const auto *fixed=prior.find(pattern.notes[keepTarget?to:from].id);
        reconcileFjsOrigins(next.notes,pattern,fixed?fixed->origin:std::string{});
    }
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
    checkTableCycles(pattern,graph);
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
        tree.reset(graph,i,none,true);
        for(const auto node:tree.nodes) {
            visited[node]=true;
            for(const auto arc:graph.neighbors[node])
                if(!arc.inverse && (node==i || tree.path[node].edge!=arc.edge) &&
                   (arc.other==i || tree.path[arc.other].edge!=arc.edge)) {
                    // Only components with cycles need prefixes for repeated closure checks.
                    tree.prepareRatios(graph);
                    checkClosure(graph,tree,graph.edges[arc.edge],graph.interval(arc.edge));
                }
        }
    }
    auto anchors=pattern;
    selectPitchLinkAnchors(anchors);
    for(std::size_t i=0;i<anchors.notes.size();++i)
        if(pattern.notes[i].pitchLinkAnchor!=anchors.notes[i].pitchLinkAnchor)
            throw std::invalid_argument("Invalid pitch link anchor.");
}

// Retune only components containing nominal edges. A direct pitch edit can
// translate such a component without replacing the authored interval by a residual.
void solveNominalComponents(Pattern &pattern,double reference,const Pattern *before) {
    const Graph graph(pattern);
    if(graph.mapped.empty())return;
    std::unordered_map<std::string_view,const Note *> old;
    if(before)for(const auto &n:before->notes)old.emplace(n.id,&n);
    std::vector<bool> visited(pattern.notes.size());
    Tree tree(graph);
    for(const auto &edge:graph.edges) {
        if(visited[edge.target] || !pattern.notes[edge.target].pitchLinks[edge.index].nominal)continue;
        tree.reset(graph,edge.source,none,true);
        std::size_t root=edge.source;
        std::optional<std::size_t> moved;
        for(auto i:tree.nodes) {
            visited[i]=true;
            const auto &n=pattern.notes[i];
            if(n.pitchLinkAnchor)root=i;
            if(auto prior=old.find(n.id);prior!=old.end() && prior->second->pitch!=n.pitch &&
               (!moved || n.pitchLinkAnchor))moved=i;
        }
        if(moved)root=*moved;
        const auto anchor=pattern.notes[root].pitch.hz(reference);
        for(auto i:tree.nodes) {
            for(const auto arc:graph.neighbors[i])if(!arc.inverse &&
                (tree.parent[i]==i || tree.path[i].edge!=arc.edge) &&
                (tree.parent[arc.other]==arc.other || tree.path[arc.other].edge!=arc.edge)) {
                tree.prepareRatios(graph);
                checkClosure(graph,tree,graph.edges[arc.edge],graph.interval(arc.edge));
            }
            if(i==root)continue;
            const auto delta=tree.cents[i]-tree.cents[root];
            const auto hz=anchor*std::exp2(delta/1200.);
            auto &note=pattern.notes[i];
            if(std::abs(1200.*std::log2(note.pitch.hz(reference)/hz))>1.e-9)setHz(note,hz);
        }
    }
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
                if(connected.join(remaining.at(source),found->second)) {
                    bool measured=false;
                    auto interval=between(old,tree,*first,node,&measured);
                    // A cancelled exact product is still 1/1. Conversely two
                    // cancelling cent offsets must not invent a rational path.
                    if(!measured && interval.factors.empty())interval.factors.push_back({1,1});
                    if(measured && !interval.cents && !interval.factors.empty())
                        interval=PitchLinkInterval{{},pitchLinkCents(interval)};
                    pattern.notes[found->second].pitchLinks.push_back({source,std::move(interval)});
                }
            }
        }
    }
    selectPitchLinkAnchors(pattern);
    const Graph graph(pattern);
    // Property edits can change several pitches at once. Keep every edited
    // pitch and record the residual on each affected edge, including cycles.
    for(const auto edge:graph.edges) {
        if(pattern.notes[edge.target].pitchLinks[edge.index].nominal || matches(pattern,edge,reference))continue;
        const auto from=pattern.notes[edge.source].pitch.hz(reference);
        const auto to=pattern.notes[edge.target].pitch.hz(reference);
        if(!supportedFrequency(from) || !supportedFrequency(to))
            throw std::invalid_argument("A linked pitch is outside the supported frequency range.");
        auto &interval=pattern.notes[edge.target].pitchLinks[edge.index].interval;
        interval.cents+=1200.*std::log2(to/from)-pitchLinkCents(interval);
        interval.downAtUnison=false;
    }
    reconcileFjsOrigins(pattern.notes,before);
}

bool restoreLinkedPitch(Pattern &pattern,std::string_view target,std::string_view source,double reference) {
    const Graph graph(pattern);
    const auto to=graph.id(target);
    auto &incoming=pattern.notes[to].pitchLinks;
    auto link=std::ranges::find(incoming,source,&PitchLink::source);
    if(link==incoming.end() || !canRestoreLinkedPitch(*link))return false;
    auto exact=resolvedInterval(*link);
    exact.cents=link->nominal?link->nominal->mappedCents:0.;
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
        if(!link.nominal)link.interval=shiftedInterval(link.interval,shift,moved.selected[edge.source]);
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
        if(before.notes[edge.target].pitchLinks[edge.index].nominal)continue;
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
