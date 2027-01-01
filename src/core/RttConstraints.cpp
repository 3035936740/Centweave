// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "core/RttConstraints.h"
#include "core/IntervalMapping.h"
#include <bit>
#include <charconv>
#include <cmath>
#include <numeric>
#include <stdexcept>

namespace cw::rtt {
namespace {
using Integer=std::int64_t;
using Point=std::vector<double>;
constexpr int limit=1000000;
constexpr double tolerance=ratioEqualityCents;
[[noreturn]] void fail(const std::string &message) {throw std::invalid_argument(message);}
void checkBasis(const Row &basis) {
    if(basis.empty() || basis.size()>16 || basis.front()!=2)
        fail("Use 1 to 16 primes starting with 2.");
    int prior=1;
    for(int p:basis) {
        if(p<=prior || p>maxRatioPresetPrime || !isTuningPrime(p))
            fail("Use increasing, distinct prime numbers for the basis.");
        prior=p;
    }
}
std::string_view trimmed(std::string_view s) {
    const auto start=s.find_first_not_of(" \t");
    return start==s.npos?std::string_view{}:s.substr(start,s.find_last_not_of(" \t")-start+1);
}
int shift(int p) {return p==2?0:std::bit_width(unsigned(p))-1;}
using Basis=RationalBasis;
std::shared_ptr<const Basis> domain(const IntervalMapping &m) {
    auto b=Basis::parse(basisText(m));
    if(b->columns.size()>16)fail("Use 1 to 16 independent subgroup elements.");
    return b;
}
Row inBasis(const Basis &b,std::string_view text);
double pureValue(const Basis &b,const Row &row) {
    const auto m=b.expand(row);
    if(!m)fail("Invalid interval coordinates.");
    double value=0.;
    for(const auto &[p,e]:*m)value+=e*std::log2(double(p));
    return 1200.*value;
}
// Keep the traditional musical control axes (O, 3/2, 5/4, ...) when
// 2 is an explicit column. Otherwise use the actual ratios as coordinates.
struct Frame {
    std::size_t octave;
    Row shifts;
    explicit Frame(const Basis &b):octave(std::ranges::find(b.names,"2")-b.names.begin()),shifts(b.names.size()) {
        if(octave==shifts.size())return;
        for(std::size_t i=0;i<shifts.size();++i)if(i!=octave) {
            const auto r=b.ratios[i];
            // Compare integers to avoid crossing a power of two when
            // a large numerator or denominator rounds to double.
            int k=int(std::bit_width(r.numerator))-int(std::bit_width(r.denominator));
            if(k>=0 ? r.numerator<(r.denominator<<k) : (r.numerator<<-k)<r.denominator)--k;
            if(shiftRatio(r,-k))shifts[i]=k;
        }
    }
    Row axis(std::size_t j) const {
        Row row(shifts.size());row[j]=1;
        if(octave<row.size())row[octave]-=shifts[j];
        return row;
    }
};
Matrix identity(std::size_t n) {
    Matrix result(n,Row(n));
    for(std::size_t i=0;i<n;++i)result[i][i]=1;
    return result;
}
Integer dot(const Row &a,const Row &b) {
    const auto result=mapMonzo(a,b);
    if(!result)fail("Invalid RTT equation dimensions or coefficients.");
    return *result;
}
double dot(const Point &a,const Point &b) {
    return std::inner_product(a.begin(),a.end(),b.begin(),0.);
}
Integer bezout(Integer a,Integer b,Integer &x,Integer &y) {
    if(!b) {x=a<0?-1:1;y=0;return std::abs(a);}
    const auto gcd=bezout(b,a%b,y,x);
    y-=a/b*x;
    return gcd;
}
int checked(Integer n) {
    if(std::abs(n)>limit)fail("RTT integer coefficients exceed the supported range.");
    return int(n);
}
Row combine(const Row &u,const Row &v,Integer a,Integer b) {
    Row next(u.size());
    // Both rows are bounded by 10^6. Check multipliers before multiplication.
    constexpr auto maxMultiplier=std::numeric_limits<Integer>::max()/(2LL*limit);
    if(std::abs(a)>maxMultiplier || std::abs(b)>maxMultiplier)
        fail("RTT integer coefficients exceed the supported range.");
    for(std::size_t i=0;i<u.size();++i)next[i]=checked(a*u[i]+b*v[i]);
    return next;
}
// Each cut changes basis by unimodular row operations until exactly one
// coordinate of M*k is nonzero. Dropping it leaves the entire saturated
// integer kernel, even if k is non-primitive. Track the dual preimages so
// generator sizes are re-expressed in the new basis, never copied by index.
struct Lattice {
    Matrix rows,dual;
    explicit Lattice(std::size_t n):rows(identity(n)),dual(identity(n)){}
    explicit Lattice(const Frame &f):Lattice(f.shifts.size()) {
        for(std::size_t j=0;j<f.shifts.size();++j)if(f.shifts[j]) {
            rows[f.octave][j]=f.shifts[j];
            dual[j][f.octave]=-f.shifts[j];
        }
    }
    bool cut(const Row &k) {
        std::size_t pivot=rows.size();
        Integer b=0;
        for(std::size_t i=0;i<rows.size();++i) {
            const auto a=dot(rows[i],k);
            if(a && (!b || std::abs(a)<=std::abs(b))) {pivot=i;b=a;}
        }
        if(!b)return false;
        for(std::size_t i=0;i<rows.size();++i)if(i!=pivot) {
            const auto a=dot(rows[i],k);
            if(!a)continue;
            if(a%b==0) {
                rows[i]=combine(rows[i],rows[pivot],1,-a/b);
                dual[pivot]=combine(dual[pivot],dual[i],1,a/b);
                continue;
            }
            Integer x=0,y=0;
            const auto g=bezout(a,b,x,y);
            const auto sign=b<0?-1:1;
            auto r=combine(rows[i],rows[pivot],sign*b/g,-sign*a/g);
            auto p=combine(rows[i],rows[pivot],x,y);
            auto d=combine(dual[i],dual[pivot],sign*y,-sign*x);
            auto q=combine(dual[i],dual[pivot],a/g,b/g);
            rows[i]=std::move(r);rows[pivot]=std::move(p);
            dual[i]=std::move(d);dual[pivot]=std::move(q);
            b=g;
        }
        rows.erase(rows.begin()+pivot);dual.erase(dual.begin()+pivot);
        return true;
    }
};
void checkSize(const RttConstraints &c) {
    if(c.commas.size()>128 || c.locks.size()>128 || c.watches.size()>32 || c.preserve.size()>4096)
        fail("Too many RTT equations or interval rows.");
}
double lockTarget(const Basis &basis,const Row &m,const RttLock &l) {
    if(l.expression.size()>128 || !std::isfinite(l.cents) || std::abs(l.cents)>120000.)
        fail("Invalid RTT lock value.");
    if(l.kind==RttLockKind::Pure)return pureValue(basis,m);
    if(l.kind==RttLockKind::Entered)return parseCents(l.expression);
    if(l.kind!=RttLockKind::Current)fail("Invalid RTT lock type.");
    return l.cents;
}
struct System {
    Lattice lattice;
    Status status;
    Matrix kernels,locks;
    Point targets;
    System(const Basis &basis,const RttConstraints &c):lattice(Frame(basis)) {
        checkSize(c);
        if(!c.preserve.empty())inBasis(basis,c.preserve);
        for(const auto &w:c.watches)inBasis(basis,w);
        for(const auto &item:c.commas) {
            kernels.push_back(inBasis(basis,item));
            status.redundantCommas.push_back(!lattice.cut(kernels.back()));
        }
        const auto octave=basis.coordinates({{2,1}});
        if(octave && std::ranges::none_of(lattice.rows,[&](const auto &row){return dot(row,*octave)!=0;}))
            fail("These commas would collapse the octave.");
        if(lattice.rows.empty())fail("These commas would collapse the subgroup.");
        status.rank=int(lattice.rows.size());
        Lattice remaining=lattice;
        for(const auto &l:c.locks) {
            const auto &m=locks.emplace_back(inBasis(basis,l.interval));
            const auto target=lockTarget(basis,m,l);
            if(std::abs(target-l.cents)>tolerance)fail("RTT lock and expression disagree.");
            if(std::abs(target)>tolerance && std::ranges::none_of(lattice.rows,[&](const auto &r){return dot(r,m)!=0;}))
                fail("An interval tempered to zero cannot be locked to a nonzero value.");
            targets.push_back(target);
            status.redundantLocks.push_back(!remaining.cut(m));
        }
        status.directions=std::move(remaining.rows);
        status.free=int(status.directions.size());
    }
};
// Always optimize in the same musical coordinates (O, 3/2, 5/4, 7/4, ...).
// Scrolling, hidden rows, equivalent watches and generator changes have no
// effect on the objective. A gesture passes its press-time point as start.
struct Projection {
    Frame frame;
    Lattice available;
    Point x;
    std::vector<Point> normals;
    explicit Projection(const Basis &b,const IntervalMapping &start):
        frame(b),available(frame),x(b.columns.size()) {
        for(std::size_t j=0;j<x.size();++j) {
            const auto row=frame.axis(j);
            const auto monzo=b.expand(row);
            if(!monzo)fail("Invalid interval coordinates.");
            // Rebase by interval identity. An absent prime may still be
            // part of a mapped composite, e.g. 25/16 in 2.3.25.
            const auto old=start.table()?std::nullopt:mappingCoordinates(start,*monzo);
            if(old)x[j]=mapped(start,*old);
            else {
                // If the new basis adds an octave, retain any unshifted
                // column already present in the old, octaveless subgroup.
                const auto raw=start.table()?std::nullopt:mappingCoordinates(start,b.columns[j]);
                x[j]=raw?mapped(start,*raw)-1200.*frame.shifts[j]:pureValue(b,row);
            }
        }
    }
    double at(const Row &m) const {
        double result=0.;
        const double octave=frame.octave<x.size()?x[frame.octave]:0.;
        for(std::size_t j=0;j<x.size();++j)result+=m[j]*(x[j]+frame.shifts[j]*octave);
        return result;
    }
    void impose(const Row &m,double target,const std::string &label) {
        if(!std::isfinite(target) || std::abs(target)>120000.)fail("Invalid RTT target in cents.");
        const double residual=target-at(m);
        if(!available.cut(m)) {
            if(std::abs(residual)>tolerance)
                fail("Conflicting RTT constraint: "+label+" ("+std::to_string(-residual)+" cents).");
            return;
        }
        Point normal(m.begin(),m.end());
        if(frame.octave<m.size())normal[frame.octave]+=double(dot(m,frame.shifts));
        // Reorthogonalized Gram-Schmidt. Rank above was decided with integers.
        for(int pass=0;pass<2;++pass)for(const auto &u:normals) {
            const double amount=dot(u,normal);
            for(std::size_t j=0;j<u.size();++j)normal[j]-=amount*u[j];
        }
        const double norm=std::sqrt(dot(normal,normal));
        if(!(norm>1.e-10))fail("The RTT system is ill-conditioned.");
        for(std::size_t j=0;j<m.size();++j) {
            normal[j]/=norm;
            x[j]+=normal[j]*(residual/norm);
        }
        normals.push_back(std::move(normal));
    }
};
void verify(const IntervalMapping &m,const System &system) {
    if(m.matrix!=system.lattice.rows || m.generators.size()!=m.matrix.size())
        fail("RTT equations and the stored mapping disagree.");
    for(double g:m.generators)if(!std::isfinite(g) || std::abs(g)>120000.)
        fail("Invalid RTT generator size.");
    if(const auto coords=domain(m)->coordinates({{2,1}})) {
        const double octave=mapped(m,*coords);
        if(!(octave>=1. && octave<=120000.))fail("The mapped octave must be positive and in range.");
    }
    for(const auto &k:system.kernels)
        for(const auto &row:m.matrix)if(dot(row,k)!=0)fail("The RTT mapping does not temper the comma.");
    for(std::size_t i=0;i<system.locks.size();++i)
        if(std::abs(mapped(m,system.locks[i])-system.targets[i])>tolerance)
            fail("RTT tuning does not satisfy a saved lock.");
}
std::string formatKernel(const Basis &basis,const Row &row) {
    const auto full=basis.expand(row);
    if(!full)fail("Invalid interval coordinates.");
    const auto &exponents=*full;
    if(auto r=monzoRatio(exponents))return std::to_string(r->numerator)+"/"+std::to_string(r->denominator);
    Row expanded;
    for(int prime:tuningPrimes()) {
        if(prime>basis.primes.back())break;
        expanded.push_back(exponents.contains(prime)?exponents.at(prime):0);
    }
    return "["+mappingNumbers(expanded)+"]";
}
} // namespace

std::string axis(int p) {
    if(p<2 || p>maxRatioPresetPrime)fail("Invalid prime.");
    return std::to_string(p)+"/"+std::to_string(1<<shift(p));
}
namespace {
Row inBasis(const Basis &b,std::string_view input) {
    const auto &basis=b.primes;
    const auto raw=trimmed(input);
    if(raw.empty() || input.size()>4096)fail("Enter a positive ratio or a Monzo.");
    PrimeMonzo exponents;
    if(raw.starts_with('[') || raw.find(',')!=raw.npos || raw.find("，")!=raw.npos ||
       (raw.find_first_of(" \t")!=raw.npos && raw.find('/')==raw.npos && raw.find('*')==raw.npos)) {
        auto text=raw;
        if(text.starts_with('[')) {
            text.remove_prefix(1);
            if(text.ends_with(']') || text.ends_with('>'))text.remove_suffix(1);
            else if(text.ends_with("⟩") || text.ends_with("〉"))text.remove_suffix(3);
            else fail("Close the Monzo with ].");
            text=trimmed(text);
        }
        std::size_t column=0;
        // Same conventional 2,3,5,7,11,... order as the rest of Centweave.
        // Missing subgroup columns may only have zero exponents.
        for(;;) {
            if(text.empty() || column>=tuningPrimes().size())fail("Invalid Monzo.");
            const bool minus=text.starts_with('-') || text.starts_with("−");
            if(text.starts_with("−"))text.remove_prefix(3);
            else if(minus || text.starts_with('+'))text.remove_prefix(1);
            unsigned power=0;
            const auto [end,error]=std::from_chars(text.data(),text.data()+text.size(),power);
            if(error!=std::errc{} || power>limit)fail("Invalid Monzo exponent.");
            if(power)exponents[tuningPrimes()[column]]=minus?-int(power):int(power);
            ++column;
            text.remove_prefix(end-text.data());
            if(text.empty())break;
            const auto rest=trimmed(text);
            const bool spaced=rest.size()<text.size();
            text=rest;
            if(text.starts_with(','))text.remove_prefix(1);
            else if(text.starts_with("，"))text.remove_prefix(3);
            else if(!spaced)fail("Invalid Monzo.");
            text=trimmed(text);
        }
    } else {
        const auto link=parseLinkInput(raw);
        if(!link || link->factors.empty() || link->cents!=0.)fail("Enter a positive ratio or a Monzo.");
        exponents=linkMonzo(*link);
    }
    for(auto [p,e]:exponents)if(e && !std::ranges::binary_search(basis,p))
        fail("Missing prime "+std::to_string(p)+" in mapping basis "+mappingNumbers(basis,".")+".");
    auto x=b.coordinates(exponents);
    if(!x)fail("Interval outside subgroup: "+b.text);
    for(int e:*x)checked(e);
    return *x;
}
}
Row interval(const Row &basis,std::string_view input) {
    checkBasis(basis);
    return inBasis(*Basis::parse(mappingNumbers(basis,".")),input);
}
Row coordinates(const IntervalMapping &m,std::string_view input) {
    return inBasis(*domain(m),input);
}
double pureCents(const IntervalMapping &m,const Row &row) {
    return pureValue(*domain(m),row);
}
std::vector<std::string> axes(const IntervalMapping &m) {
    const auto b=domain(m);
    Frame f(*b);
    std::vector<std::string> result;
    for(std::size_t i=0;i<b->names.size();++i)result.push_back(formatKernel(*b,f.axis(i)));
    return result;
}
std::string ratioLabel(const IntervalMapping &m,std::string_view text) {
    const auto b=domain(m);
    return formatKernel(*b,inBasis(*b,text));
}
double parseCents(std::string_view input) {
    auto text=trimmed(input);
    if(text.size()>128 || text.empty())fail("Enter cents or an EDO step such as 18\\31.");
    bool negative=text.starts_with("−") || text.starts_with('-');
    if(text.starts_with("−"))text.remove_prefix(3);
    else if(negative || text.starts_with('+'))text.remove_prefix(1);
    const auto slash=text.find('\\');
    double value=0.;
    if(slash!=text.npos) {
        unsigned steps=0,edo=0;
        auto [end,err]=std::from_chars(text.data(),text.data()+slash,steps);
        auto [tail,ec]=std::from_chars(text.data()+slash+1,text.data()+text.size(),edo);
        if(err!=std::errc{} || ec!=std::errc{} || end!=text.data()+slash || tail!=text.data()+text.size() || !edo)
            fail("Invalid EDO step.");
        value=1200.*steps/edo;
    } else {
        if(text.ends_with("¢"))text.remove_suffix(2);
        else if(text.ends_with('c'))text.remove_suffix(1);
        text=trimmed(text);
        if(text.empty() || text.front()=='-')fail("Invalid RTT value in cents.");
        const auto [end,ec]=std::from_chars(text.data(),text.data()+text.size(),value);
        if(ec!=std::errc{} || end!=text.data()+text.size())fail("Invalid RTT value in cents.");
    }
    if(!std::isfinite(value) || std::abs(value)>120000.)fail("Invalid RTT value in cents.");
    return negative?-value:value;
}
double just(const Row &basis,const Row &m) {
    if(basis.size()!=m.size())fail("Invalid interval coordinates.");
    double cents=0.;
    for(std::size_t i=0;i<m.size();++i)cents+=m[i]*std::log2(double(basis[i]));
    return 1200.*cents;
}
double value(const IntervalMapping &m,const Row &row) {
    if(!m.subgroup.empty()) {
        if(row.size()!=m.basis.size())fail("Invalid number of subgroup columns.");
        PrimeMonzo monzo;
        for(std::size_t i=0;i<row.size();++i)if(row[i])monzo[m.basis[i]]=row[i];
        return mapInterval(m,monzo).cents;
    }
    return mapped(m,row);
}
double mapped(const IntervalMapping &m,const Row &row) {
    if(m.kind==MappingKind::Edo && m.divisions>0)return 1200.*double(dot(m.val,row))/m.divisions;
    if(m.kind!=MappingKind::Regular || m.generators.size()!=m.matrix.size())
        fail("This is not a linear RTT mapping.");
    double sum=0.;
    for(std::size_t i=0;i<m.matrix.size();++i)sum+=m.generators[i]*double(dot(m.matrix[i],row));
    if(!std::isfinite(sum))fail("Invalid RTT tuning.");
    return sum;
}
bool movable(const Status &status,const Row &row) {
    return std::ranges::any_of(status.directions,[&](const Row &r){return dot(r,row)!=0;});
}
namespace {
IntervalMapping solveOn(const IntervalMapping &start,const RttConstraints &c,std::optional<Adjustment> drag,
                        const Basis &basis,bool ordered) {
    if(basis.columns.size()>16)fail("Use 1 to 16 independent subgroup elements.");
    const System system(basis,c);
    Projection project(basis,start);
    for(std::size_t i=0;i<c.locks.size();++i)project.impose(system.locks[i],system.targets[i],c.locks[i].interval);
    for(std::size_t i=0;i<c.commas.size();++i)project.impose(system.kernels[i],0.,c.commas[i]);
    if(drag)project.impose(inBasis(basis,drag->interval),drag->cents,drag->interval);
    IntervalMapping result;
    result.id=start.id;
    result.kind=MappingKind::Regular;
    result.name="RTT · "+basis.text+" · Rank-"+std::to_string(system.status.rank);
    result.basis=basis.primes;
    if(ordered || !basis.standard || basis.primes.front()!=2)result.subgroup=basis.text;
    result.constraints=c;
    result.matrix=system.lattice.rows;
    for(const auto &d:system.lattice.dual)result.generators.push_back(project.at(d));
    verify(result,system);
    // Recheck the floating solution against the authored rows, independently
    // of the integer changes of basis. Do not commit an ill-conditioned fit.
    for(std::size_t j=0;j<basis.columns.size();++j) {
        Row e(basis.columns.size());e[j]=1;
        if(std::abs(mapped(result,e)-project.at(e))>tolerance)fail("The RTT system is ill-conditioned.");
    }
    if(drag && std::abs(mapped(result,inBasis(basis,drag->interval))-drag->cents)>tolerance)
        fail("The RTT system is ill-conditioned.");
    return result;
}
void checkPreserve(RttConstraints &c,const Basis &b) {
    if(c.preserve=="3/2" && !b.coordinates({{2,-1},{3,1}}))c.preserve.clear();
}
}
IntervalMapping pureSubgroup(std::string_view text) {
    const auto b=Basis::parse(trimBasis(text).empty()?"2.3.5":text);
    IntervalMapping start;
    start.kind=MappingKind::Table;
    RttConstraints settings;
    checkPreserve(settings,*b);
    return solveOn(start,settings,{},*b,false);
}
IntervalMapping pure(Row basis) {
    checkBasis(basis);
    return pureSubgroup(mappingNumbers(basis,"."));
}
IntervalMapping solve(const IntervalMapping &start,const RttConstraints &c,std::optional<Adjustment> drag,Row basis) {
    if(basis.empty())return solveOn(start,c,drag,*domain(start),!start.subgroup.empty());
    checkBasis(basis);
    return solveOn(start,c,drag,*Basis::parse(mappingNumbers(basis,".")),false);
}
IntervalMapping rebase(const IntervalMapping &start,std::string_view text) {
    if(!start.constraints)fail("Missing RTT constraints.");
    const auto b=Basis::parse(trimBasis(text).empty()?"2.3.5":text);
    auto settings=*start.constraints;
    checkPreserve(settings,*b);
    return solveOn(start,settings,{},*b,false);
}
IntervalMapping adopt(const IntervalMapping &source) {
    validateMapping(source);
    if(source.constraints)return source;
    if(source.table())fail("A degree table has no linear RTT kernel. Start a separate JI draft.");
    const auto basis=domain(source);
    Lattice kernel(basis->columns.size());
    const bool edo=source.kind==MappingKind::Edo;
    if(edo)kernel.cut(source.val);
    else for(const auto &row:source.matrix)if(!kernel.cut(row))
        fail("Cannot losslessly edit a rank-deficient mapping.");
    RttConstraints settings;
    checkPreserve(settings,*basis);
    for(const auto &row:kernel.rows)settings.commas.push_back(formatKernel(*basis,row));
    if(const auto oct=basis->coordinates({{2,1}});oct && (edo || source.rankRatios.empty())) {
        const double cents=mapped(source,*oct);
        if(std::abs(cents-1200.)<=tolerance)settings.locks.push_back({"2/1",RttLockKind::Pure,1200.,{}});
        else settings.locks.push_back({"2/1",RttLockKind::Current,cents,{}});
    }
    auto draft=solve(source,settings);
    for(std::size_t i=0;i<basis->columns.size();++i) {
        Row row(basis->columns.size());row[i]=1;
        if(std::abs(mapped(draft,row)-mapped(source,row))>tolerance)
            fail("Cannot transfer this mapping without changing its tuning.");
    }
    return draft;
}
Status inspect(const IntervalMapping &m) {
    if(!m.constraints)fail("Missing RTT constraints.");
    return System(*domain(m),*m.constraints).status;
}
void validate(const IntervalMapping &m) {
    if(!m.constraints || m.kind!=MappingKind::Regular || !m.preset.empty() || !m.rankRatios.empty() ||
       !m.rankSearchBasis.empty() || m.divisions || !m.wart.empty() || !m.val.empty())
        fail("Invalid RTT constraint mapping.");
    if(m.subgroup.empty())checkBasis(m.basis);
    const auto b=domain(m);
    if(b->primes!=m.basis || (!m.subgroup.empty() && b->text!=m.subgroup))fail("Invalid subgroup mapping.");
    verify(m,System(*b,*m.constraints));
}
}
