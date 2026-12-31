// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "core/Fjs.h"
#include "core/IntervalMapping.h"
#include "core/LinkComponents.h"
#include "core/PitchLinks.h"
#include <algorithm>
#include <array>
#include <charconv>
#include <climits>
#include <cmath>
#include <deque>
#include <queue>
#include <stdexcept>
#include <tuple>

namespace cw {
namespace {
constexpr int fifths[]{0,2,4,-1,1,3,5}, twos[]{0,-3,-6,2,-1,-4,-7};
constexpr int maxPower=100000;
[[noreturn]] void badName() {throw std::invalid_argument("Invalid Standard FJS name or modifier.");}
void checkName(const FjsName &name) {
    if(name.letter<0 || name.letter>6 || std::abs(std::int64_t(name.accidental))>maxPower ||
       std::abs(std::int64_t(name.octave))>maxPower)badName();
}
std::string_view trim(std::string_view text) {
    const auto first=text.find_first_not_of(" \t");
    return first==text.npos?std::string_view{}:text.substr(first,text.find_last_not_of(" \t")-first+1);
}
std::uint64_t positive(std::string_view text) {
    text=trim(text);
    if(text.empty())badName();
    std::uint64_t n{};
    const auto [end,ec]=std::from_chars(text.data(),text.data()+text.size(),n);
    if(ec!=std::errc{} || end!=text.data()+text.size() || !n)badName();
    return n;
}
void modifier(PrimeMonzo &primes,std::string_view input,int sign) {
    if(input.size()>4096)badName();
    auto text=trim(input);
    if(text.empty())return;
    // Validate each raw side before cancellation (10/2 must not turn into 5).
    for(;;) {
        const auto sep=text.find_first_of("*,");
        const auto token=text.substr(0,sep);
        const auto caret=token.find('^');
        const auto n=positive(token.substr(0,caret));
        const auto power=caret==token.npos?1:positive(token.substr(caret+1));
        if(power>maxPower || n%2==0 || n%3==0 ||
           !visitTuningFactors(n,[&](int p,int e){
               const auto next=std::int64_t(primes[p])+std::int64_t(e)*sign*int(power);
               if(std::abs(next)>maxPower)return false;
               if(next)primes[p]=int(next);
               else primes.erase(p);
               return true;
           }))badName();
        if(sep==text.npos)break;
        text.remove_prefix(sep+1);
    }
}
int exponent(const PrimeMonzo &m,int p) {
    const auto it=m.find(p);
    return it==m.end()?0:it->second;
}
std::string product(const PrimeMonzo &m,int sign) {
    PrimeMonzo positivePowers;
    for(auto [p,e]:m)if(p>3 && e*sign>0)positivePowers.emplace(p,e*sign);
    if(positivePowers.empty())return {};
    if(auto r=monzoRatio(positivePowers))return std::to_string(r->numerator);
    std::string text;
    for(auto [p,e]:positivePowers) {
        if(!text.empty())text+='*';
        text+=std::to_string(p);
        if(e!=1)text+="^"+std::to_string(e);
    }
    if(text.size()>4096)badName();
    return text;
}
// Standard FJS radius 65/63. Only the choice of comma uses logarithms.
// Thereafter both directions, including multiple octaves, use integers.
struct Comma {int a=0,b=0;};
Comma commaFor(int prime) {
    static const auto table=[] {
        std::array<Comma,maxRatioPresetPrime+1> cache{};
        const auto radius=std::log2(65./63.);
        for(int p:tuningPrimes())if(p>3) {
            for(int i=0;i<256;++i) {
                const int k=(i%2?1:-1)*((i+1)/2);
                const double d=std::log2(double(p))-k*std::log2(3.);
                const int a=-int(std::round(d));
                if(std::abs(a+d)<radius) {cache[p]={a,-k};break;}
            }
        }
        return cache;
    }();
    if(prime<=3 || prime>maxRatioPresetPrime || (!table[prime].a && !table[prime].b))badName();
    return table[prime];
}
void addCommas(const PrimeMonzo &identity,std::int64_t &a,std::int64_t &b,int sign) {
    for(auto [p,e]:identity) {
        if(p<2 || std::abs(std::int64_t(e))>maxPower*16LL)badName();
        if(p<=3 || !e)continue;
        if(std::abs(std::int64_t(e))>maxPower)badName();
        const auto c=commaFor(p);
        a+=std::int64_t(e)*sign*c.a;
        b+=std::int64_t(e)*sign*c.b;
    }
}
bool carriesName(const PitchLink &edge) {
    return !edge.interval.factors.empty();
}
bool offsetRatio(const PitchLink &edge) {
    return !edge.nominal && edge.interval.cents!=0. && carriesName(edge);
}
// Saving a pattern, moving an origin or checking a split needs component
// membership, not the spelling and alternate paths for every note.
template<class N>LinkComponents spellingGroups(std::span<const N> notes) {
    LinkComponents groups(notes.size());
    std::vector<std::pair<std::size_t,std::size_t>> offsets;
    std::unordered_map<std::string_view,std::size_t> ids;
    ids.reserve(notes.size());
    for(std::size_t i=0;i<notes.size();++i)ids.emplace(notes[i].id,i);
    for(std::size_t i=0;i<notes.size();++i)for(const auto &edge:notes[i].pitchLinks) {
        if(!carriesName(edge))continue;
        const auto source=ids.find(edge.source);
        if(source==ids.end())continue;
        // Unsupported rational factors are spelling boundaries here too.
        try {(void)linkMonzo(edge.interval);}
        catch(const std::invalid_argument &) {continue;}
        if(offsetRatio(edge))offsets.emplace_back(i,source->second);
        else groups.join(i,source->second);
    }
    // Dragging a note changes the residual, not its written ratio. Older
    // projects can already have separate named roots on either side of
    // such edges. Never merge those names or depend on note ordering.
    if(!offsets.empty()) {
        auto connected=groups;
        for(auto [a,b]:offsets)connected.join(a,b);
        std::vector<unsigned> roots(notes.size());
        for(std::size_t i=0;i<notes.size();++i)
            if(notes[i].fjsOrigin)++roots[connected.root(i)];
        for(auto [a,b]:offsets)if(roots[connected.root(a)]<=1)groups.join(a,b);
    }
    return groups;
}
}
PrimeMonzo fjsComma(int prime) {
    const auto c=commaFor(prime);
    PrimeMonzo result{{prime,1}};
    if(c.a)result[2]=c.a;
    if(c.b)result[3]=c.b;
    return result;
}
PrimeMonzo fjsIdentity(const FjsName &name) {
    checkName(name);
    PrimeMonzo m;
    modifier(m,name.upper,1);
    modifier(m,name.lower,-1);
    std::int64_t a=twos[name.letter]+name.octave-4-11*name.accidental;
    std::int64_t b=fifths[name.letter]+7*name.accidental;
    addCommas(m,a,b,1);
    if(std::abs(a)>maxPower*16LL || std::abs(b)>maxPower*16LL)badName();
    if(a)m[2]=int(a);
    if(b)m[3]=int(b);
    return m;
}
FjsName fjsSpelling(const PrimeMonzo &identity) {
    std::int64_t a=exponent(identity,2),b=exponent(identity,3);
    addCommas(identity,a,b,-1);
    const int letter=int(((4*b)%7+7)%7);
    const auto accidental=(b-fifths[letter])/7;
    const auto octave=4+a-twos[letter]+11*accidental;
    if(std::abs(accidental)>maxPower || std::abs(octave)>maxPower)badName();
    return {letter,int(accidental),int(octave),product(identity,1),product(identity,-1)};
}
std::string fjsLetter(const FjsName &name) {
    checkName(name);
    std::string result(1,"CDEFGAB"[name.letter]);
    const int n=std::abs(name.accidental);
    if(n>6)result+=(name.accidental>0?"#x":"bx")+std::to_string(n);
    else result.append(n,name.accidental>0?'#':'b');
    return result;
}
std::string fjsText(const FjsName &name,bool octave) {
    std::string result=fjsLetter(name);
    if(!name.upper.empty())result+="^"+name.upper;
    if(!name.lower.empty())result+="_"+name.lower;
    if(octave)result+=" ["+std::to_string(name.octave)+"]";
    return result;
}
PitchLinkInterval fjsInterval(const PrimeMonzo &source,const PrimeMonzo &target) {
    const auto delta=combineMonzos(target,source,true);
    if(!delta)badName();
    if(auto simple=monzoRatio(*delta))return {{*simple}};
    PitchLinkInterval interval;
    for(auto [p,e]:*delta) {
        if(p<2 || p>maxRatioPresetPrime || !isTuningPrime(p) || std::abs(std::int64_t(e))>maxPower)badName();
        for(int n=std::abs(e);n;) {
            std::uint64_t part=1;
            while(n && part<=UINT64_MAX/p) {part*=p;--n;}
            if(interval.factors.size()>=100000)badName();
            interval.factors.push_back(e<0?TuningRatio{1,part}:TuningRatio{part,1});
        }
    }
    return interval;
}
std::string fjsExpression(const PitchLinkInterval &interval,bool arrows) {
    if(interval.factors.empty() || interval.cents!=0.)return {};
    try {
        // The edge is the target divided by the source. Its Monzo already
        // cancels shared modifiers, including on nominal (tempered) links.
        const auto delta=linkMonzo(interval);
        if(delta.empty() || delta.rbegin()->first<=3)return {};
        std::int64_t a=exponent(delta,2),b=exponent(delta,3);
        addCommas(delta,a,b,-1);
        if(std::abs(a)>63 || std::abs(b)>40)return {};
        const auto base=monzoRatio({{2,int(a)},{3,int(b)}});
        if(!base)return {};
        PitchLinkInterval product;
        if(base->numerator!=base->denominator)product.factors.push_back(*base);
        for(const auto &[prime,power]:delta) {
            if(prime<=3 || !power)continue;
            // Keep labels bounded for imported chains with large exponents.
            const auto count=std::abs(power);
            if(product.factors.size()+count>12)return {};
            auto comma=monzoRatio(fjsComma(prime));
            if(!comma)return {};
            if(power<0)std::swap(comma->numerator,comma->denominator);
            product.factors.insert(product.factors.end(),count,*comma);
        }
        if(product.factors.size()<2)return {};
        if(arrows)return pitchLinkLabel(product,true);
        std::string label;
        for(const auto &ratio:product.factors) {
            if(!label.empty())label+='*';
            label+=std::to_string(ratio.numerator)+"/"+std::to_string(ratio.denominator);
        }
        return label;
    } catch(const std::invalid_argument &) {
        return {}; // Preserve the authored ratio outside the FJS prime table.
    }
}
bool hasFjs(const Pattern &p) {
    return p.fjs!=FjsSettings{} || std::ranges::any_of(p.notes,[](const Note &n){return bool(n.fjsOrigin);});
}
bool fjsMetadataOnly(const Document &before,const Document &after) {
    if(before.patterns.size()!=after.patterns.size())return false;
    std::optional<Document> adjusted;
    for(std::size_t i=0;i<before.patterns.size();++i) {
        const auto &a=before.patterns[i],&b=after.patterns[i];
        if(a.id!=b.id || a.notes.size()!=b.notes.size())return false;
        if(a.fjs!=b.fjs) {
            if(!adjusted)adjusted=before;
            adjusted->patterns[i].fjs=b.fjs;
        }
        for(std::size_t j=0;j<a.notes.size();++j)if(a.notes[j].fjsOrigin!=b.notes[j].fjsOrigin) {
            if(!adjusted)adjusted=before;
            adjusted->patterns[i].notes[j].fjsOrigin=b.notes[j].fjsOrigin;
        }
    }
    return adjusted && *adjusted==after;
}
const FjsPitch *FjsIndex::find(const std::string &id) const {
    const auto it=values_.find(id);
    return it==values_.end()?nullptr:&it->second;
}

std::vector<FjsNode> fjsSnapshot(const Pattern &p) {
    std::vector<FjsNode> result;
    result.reserve(p.notes.size());
    for(const auto &n:p.notes)result.push_back({n.id,n.fjsOrigin,n.pitchLinks});
    return result;
}
FjsIndex::FjsIndex(std::span<const Note> notes) {build(notes);}
FjsIndex::FjsIndex(std::span<const FjsNode> notes) {build(notes);}
template<class N>void FjsIndex::build(std::span<const N> notes) {
    struct Arc {
        std::size_t to,edge;
        bool reverse,nominal,secondary;
    };
    std::vector<std::vector<Arc>> graph(notes.size());
    std::vector<PrimeMonzo> ratios;
    std::unordered_map<std::string_view,std::size_t> ids;
    std::vector<FjsPitch*> nodes;
    ids.reserve(notes.size());
    values_.reserve(notes.size());
    for(std::size_t i=0;i<notes.size();++i) {
        ids.emplace(notes[i].id,i);
        nodes.push_back(&values_[notes[i].id]);
    }
    std::optional<LinkComponents> groups;
    for(std::size_t i=0;i<notes.size();++i) {
        const auto &note=notes[i];
        const auto primary=std::ranges::find_if(note.pitchLinks,[](const PitchLink &l){return l.nominal && l.nominal->primary;});
        for(const auto &link:note.pitchLinks) {
            const auto it=ids.find(link.source);
            if(it==ids.end() || !carriesName(link))continue;
            const auto j=it->second;
            if(offsetRatio(link)) {
                if(!groups)groups=spellingGroups(notes);
                if(groups->root(i)!=groups->root(j))continue;
            }
            const auto slot=ratios.size();
            try {ratios.push_back(linkMonzo(link.interval));}
            catch(const std::invalid_argument &) {nodes[i]->unsupported=true;continue;}
            const bool other=primary!=note.pitchLinks.end() && &link!=&*primary;
            if(!other && primary!=note.pitchLinks.end())nodes[i]->primary=true;
            graph[j].push_back({i,slot,false,bool(link.nominal),other});
            graph[i].push_back({j,slot,true,bool(link.nominal),other});
        }
    }
    // Group membership uses only edges carrying an explicit identity. Search
    // from the named root in both directions. Prefer the selected incoming
    // spelling, then forward paths, then shortest paths; break ties by ID.
    using Cost=std::tuple<int,int,int>;
    using Entry=std::tuple<Cost,std::string_view,std::size_t>;
    constexpr Cost unreachable{INT_MAX,INT_MAX,INT_MAX};
    std::vector<Cost> distance(notes.size(),unreachable);
    std::vector<bool> seen(notes.size());
    std::vector<std::size_t> members;
    for(std::size_t first=0;first<notes.size();++first) {
        if(seen[first])continue;
        seen[first]=true;
        members.assign(1,first);
        std::size_t root=notes.size();
        for(std::size_t pos=0;pos<members.size();++pos) {
            const auto i=members[pos];
            nodes[i]->group=first;
            if(notes[i].fjsOrigin && (root==notes.size() || notes[i].id<notes[root].id))root=i;
            for(const auto &edge:graph[i])if(!seen[edge.to]) {
                seen[edge.to]=true;
                members.push_back(edge.to);
            }
        }
        if(root==notes.size())continue;
        auto &start=*nodes[root];
        start.identity=fjsIdentity(*notes[root].fjsOrigin.name);
        distance[root]={0,0,0};
        std::priority_queue<Entry,std::vector<Entry>,std::greater<>> todo;
        todo.emplace(distance[root],notes[root].id,root);
        while(!todo.empty()) {
            const auto [cost,id,i]=todo.top();todo.pop();
            if(cost!=distance[i])continue;
            auto &here=*nodes[i];
            here.origin=notes[root].id;
            for(const auto &arc:graph[i]) {
                const auto [secondary,reverse,length]=cost;
                const Cost next{secondary+arc.secondary,reverse+arc.reverse,length+1};
                if(next>=distance[arc.to])continue;
                auto value=combineMonzos(*here.identity,ratios[arc.edge],arc.reverse);
                if(!value) {nodes[arc.to]->unsupported=true;continue;}
                distance[arc.to]=next;
                auto &dest=*nodes[arc.to];
                dest.identity=std::move(value);
                dest.distance=here.distance+1;
                dest.nominal=here.nominal || arc.nominal;
                todo.emplace(next,notes[arc.to].id,arc.to);
            }
        }
        // Propagate a second identity forward only. Never infer a new name
        // for the origin by walking back out along a competing incoming edge.
        std::deque<std::size_t> work;
        const auto propagate=[&](std::size_t from,const PrimeMonzo &m,bool alternative) {
            for(const auto &arc:graph[from]) {
                if(arc.reverse || arc.to==root)continue;
                auto &dest=*nodes[arc.to];
                if(dest.alternate || (alternative && dest.primary))continue;
                auto value=combineMonzos(m,ratios[arc.edge]);
                if(!value || value==dest.identity)continue;
                dest.alternate=std::move(value);
                if(!dest.primary)work.push_back(arc.to);
            }
        };
        std::ranges::sort(members,[&](auto a,auto b){return notes[a].id<notes[b].id;});
        for(auto i:members)if(nodes[i]->identity)propagate(i,*nodes[i]->identity,false);
        while(!work.empty()) {
            const auto i=work.front();work.pop_front();
            propagate(i,*nodes[i]->alternate,true);
        }
        for(auto i:members) {
            auto &pitch=*nodes[i];
            try {
                if(pitch.identity)pitch.spelling=fjsSpelling(*pitch.identity);
                if(pitch.alternate)pitch.other=fjsSpelling(*pitch.alternate);
            } catch(const std::invalid_argument &) {pitch.unsupported=true;}
        }
    }
}
FjsOrigin FjsIndex::detached(const Note &note,int octaves) const {
    const auto *pitch=find(note.id);
    if(!pitch || !pitch->spelling || pitch->ambiguous())return {};
    if(note.fjsOrigin && !octaves)return note.fjsOrigin;
    auto name=note.fjsOrigin?*note.fjsOrigin.name:*pitch->spelling;
    name.octave+=octaves;
    checkName(name);
    return {std::make_shared<const FjsName>(std::move(name))};
}
void validateFjs(const Pattern &pattern) {
    const auto &primes=pattern.fjs.primes;
    int previous=3;
    for(int p:primes) {
        if(p<=previous || p>maxRatioPresetPrime || !isTuningPrime(p))
            throw std::invalid_argument("Invalid FJS correction prime list.");
        previous=p;
    }
    // A single origin cannot conflict with another one. In this common
    // case validation never needs to derive any spelling.
    std::size_t roots=0;
    for(const auto &n:pattern.notes)if(n.fjsOrigin) {
        (void)fjsIdentity(*n.fjsOrigin.name);
        ++roots;
    }
    if(roots<2)return;
    auto groups=spellingGroups(std::span<const Note>(pattern.notes));
    std::vector<bool> named(pattern.notes.size());
    for(std::size_t i=0;i<pattern.notes.size();++i)if(pattern.notes[i].fjsOrigin) {
        const auto root=groups.root(i);
        if(named[root])throw std::invalid_argument("Duplicate FJS origin in a spelling group.");
        named[root]=true;
    }
}
void setFjsOrigin(Pattern &pattern,const std::string &id,const FjsName &name) {
    const auto valid=fjsIdentity(name);
    (void)valid;
    const auto item=std::ranges::find(pattern.notes,id,&Note::id);
    if(item==pattern.notes.end())throw std::invalid_argument("The FJS origin note is missing.");
    auto groups=spellingGroups(std::span<const Note>(pattern.notes));
    const auto origin=groups.root(std::size_t(item-pattern.notes.begin()));
    const auto value=std::make_shared<const FjsName>(name);
    for(std::size_t i=0;i<pattern.notes.size();++i)if(groups.root(i)==origin)
        pattern.notes[i].fjsOrigin.name=pattern.notes[i].id==id?value:nullptr;
}
void reconcileFjsOrigins(std::span<Note> notes,const Pattern &before,std::string_view preferred) {
    if(notes.empty() || (!std::ranges::any_of(before.notes,[](const Note &n){return bool(n.fjsOrigin);}) &&
                         !std::ranges::any_of(notes,[](const Note &n){return bool(n.fjsOrigin);})))return;
    // A velocity, time or expression edit cannot split a spelling group.
    if(notes.size()==before.notes.size() && std::ranges::equal(notes,before.notes,[](const Note &a,const Note &b) {
        return a.id==b.id && a.fjsOrigin==b.fjsOrigin && a.pitchLinks==b.pitchLinks;
    }))return;
    auto groups=spellingGroups(std::span<const Note>(notes));
    std::optional<FjsIndex> previous;
    std::unordered_map<std::size_t,Note*> roots,seeds;
    for(std::size_t i=0;i<notes.size();++i)if(notes[i].fjsOrigin) {
        auto &note=notes[i];
        auto &root=roots[groups.root(i)];
        if(!root || note.id==preferred || (root->id!=preferred && note.id<root->id)) {
            if(root)root->fjsOrigin={};
            root=&note;
        } else note.fjsOrigin={};
    }
    for(std::size_t i=0;i<notes.size();++i) {
        auto &note=notes[i];
        const auto group=groups.root(i);
        if(roots.contains(group))continue;
        if(!previous)previous.emplace(before);
        const auto *prior=previous->find(note.id);
        if(!prior || !prior->spelling || prior->ambiguous())continue;
        auto &seed=seeds[group];
        if(!seed || std::tie(prior->distance,note.id)<std::tie(previous->find(seed->id)->distance,seed->id))seed=&note;
    }
    for(const auto &[group,seed]:seeds)
        seed->fjsOrigin.name=std::make_shared<const FjsName>(*previous->find(seed->id)->spelling);
}
}
