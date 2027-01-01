// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "project/IntervalMappingIO.h"
#include "core/IntervalMapping.h"
#include "core/Fjs.h"
#include "core/RttConstraints.h"
#include <nlohmann/json.hpp>
namespace cw {
using nlohmann::json;
namespace {
constexpr std::array kinds{"edo","regular","table","subgroup","oddLimit"};
constexpr std::array uses{"off","inherit","labels","links"};
constexpr std::array bindings{"targetOnset","sourceOnset","scheme","fixed"};
constexpr std::array lockKinds{"current","pure","entered"};
std::string ratioText(TuningRatio r){return std::to_string(r.numerator)+"/"+std::to_string(r.denominator);}
}
void saveIntervalMappings(json &j,const Document &d) {
    if(d.tonnetz.spelling)j["tonnetz"]["positionSource"]="spelling";
    if(d.intervalMappings.empty())return;
    auto &list=j["intervalMappings"]=json::array();
    for(const auto &m:d.intervalMappings) {
        json item={{"id",m.id},{"name",m.name},{"kind",kinds.at(std::size_t(m.kind))},{"basis",m.basis}};
        if(!m.subgroup.empty())item["subgroup"]=m.subgroup;
        if(!m.basisWarts.empty())item["basisWarts"]=m.basisWarts;
        if(m.kind==MappingKind::Edo) {
            item["divisions"]=m.divisions;item["equave"]="2/1";item["val"]=m.val;
            if(!m.wart.empty())item["wart"]=m.wart;
        } else if(m.kind==MappingKind::Regular) {
            item["preset"]=m.preset;item["matrix"]=m.matrix;item["generators"]=m.generators;
            if(m.constraints) {
                const auto &c=*m.constraints;
                auto &out=item["constraints"]={{"preserve",c.preserve},{"watches",c.watches},
                    {"commas",json::array()},{"locks",json::array()}};
                for(const auto &raw:c.commas)
                    out["commas"].push_back({{"interval",raw},{"coordinates",rtt::coordinates(m,raw)}});
                for(const auto &lock:c.locks)
                    out["locks"].push_back({{"interval",lock.interval},{"coordinates",rtt::coordinates(m,lock.interval)},
                        {"kind",lockKinds.at(std::size_t(lock.kind))},{"cents",lock.cents},{"expression",lock.expression}});
            }
        }
        if(!m.rankSearchBasis.empty())item["rankSearchBasis"]=m.rankSearchBasis;
        for(const auto &axis:m.rankRatios)
            item["rankRatios"].push_back(axis?json(ratioText(*axis)):json(nullptr));
        list.push_back(std::move(item));
    }
}
void saveMarkerMapping(json &j,const MarkerMapping &s) {
    j["mappingUse"]=uses.at(std::size_t(s.use));
    if(!s.active())return;
    j["mappingRef"]=s.scheme;j["mappingAuto"]=s.automatic;
    if(s.followRankGenerator)j["followRankGenerator"]=true;
    j["scaleFingerprint"]=s.fingerprint;j["mappingPeriod"]=s.period;
    for(const auto &row:s.spellings) {
        json v={{"degree",row.degree},{"token",row.token},{"primary",ratioText(row.primary)},{"confirmed",!row.pending}};
        for(auto a:row.aliases)v["aliases"].push_back(ratioText(a));
        j["degreeSpellings"].push_back(std::move(v));
    }
    const auto &x=s.snap;
    auto &snap=j["gridSnap"]={{"gridOnly",x.gridOnly},{"autoLabel",x.autoLabel},{"requireRatio",x.requireRatio},
        {"showAlternatives",x.showAlternatives},{"includeSources",x.includeSources},{"primeLimit",x.primeLimit},
        {"oddLimit",x.oddLimit},{"maxTenneyHeight",x.maxTenneyHeight},{"recognitionCents",x.recognitionCents}};
    if(x.maxDeviationCents)snap["maxDeviationCents"]=*x.maxDeviationCents;
    if(!x.subgroupSubset.empty())snap["subgroupSubset"]=x.subgroupSubset;
    if(!x.primeSubset.empty())snap["primeSubset"]=x.primeSubset;
    for(auto r:x.ratioSubset)snap["ratioSubset"].push_back(ratioText(r));
    for(auto [k,r]:x.preferredByStep)snap["preferredByStep"][std::to_string(k)]=ratioText(r);
    for(const auto &[k,r]:x.preferredByRow)snap["preferredByRow"][k]=ratioText(r);
}
void saveNominalLink(json &j,const NominalLink &r) {
    j["interpretation"]="nominal";j["binding"]=bindings.at(std::size_t(r.binding));
    if(r.primary)j["primarySpelling"]=true;
    if(r.gridBound)j["gridBound"]=true;
    if(r.binding==NominalBinding::Fixed) {
        j["frozenCents"]=r.mappedCents;j["frozenFrom"]=r.scheme;
    } else if(r.binding==NominalBinding::Scheme)j["mappingRef"]=r.scheme;
    if(const auto &t=r.table)
        j["degreeBinding"]={{"scaleFingerprint",t->fingerprint},{"from",t->from},{"to",t->to},{"periods",t->periods}};
    if(r.table && !r.table->rankSteps.empty())j["degreeBinding"]["rankSteps"]=r.table->rankSteps;
}
} // namespace cw

namespace cw {
namespace {
void expect(bool ok){if(!ok)throw std::runtime_error("Invalid interval mapping or FJS data (CWV 101-103).");}
void checkVersion(int version){expect(version>=intervalMappingVersion);}
int number(const json &v) {
    expect(v.is_number_integer() && v>=-1000000 && v<=1000000);
    return v.get<int>();
}
auto ints(const json &v) {
    expect(v.is_array() && v.size()<=128);
    std::vector<int> out;
    for(const auto &x:v)out.push_back(number(x));
    return out;
}
template<class E,std::size_t N>
E enumValue(const json &v,const std::array<const char *,N> &values) {
    const auto name=v.get<std::string>();
    const auto it=std::ranges::find_if(values,[&](const auto *s){return name==s;});
    expect(it!=values.end());
    return E(it-values.begin());
}
TuningRatio readRatio(const json &v) {
    const auto ratio=parseTuningRatio(v.get<std::string>());
    expect(bool(ratio));
    return *ratio;
}
}
void saveFjs(json &j,const Pattern &p) {
    if(!hasFjs(p))return;
    validateFjs(p);
    auto &s=j["fjs"]={{"notation","standard-v1"},{"enabled",p.fjs.enabled},{"primes",p.fjs.primes},
                      {"expandExpressions",p.fjs.expandExpressions},
                      {"origins",json::object()}};
    for(const auto &n:p.notes)if(n.fjsOrigin) {
        const auto &a=*n.fjsOrigin.name;
        s["origins"][n.id]={{"letter",a.letter},{"accidental",a.accidental},{"octave",a.octave},
            {"upper",a.upper},{"lower",a.lower}};
    }
}
void readFjs(const json &j,Pattern &p,int version) {
    const auto f=j.find("fjs");
    if(f==j.end())return;
    expect(version>=notationVersion && f->at("notation")=="standard-v1");
    p.fjs.enabled=f->at("enabled").get<bool>();
    p.fjs.expandExpressions=f->value("expandExpressions",false);
    const auto &primes=f->at("primes");
    expect(primes.is_array() && primes.size()<=tuningPrimes().size());
    p.fjs.primes.clear();
    for(const auto &v:primes)p.fjs.primes.push_back(number(v));
    const auto &origins=f->at("origins");
    expect(origins.is_object() && origins.size()<=p.notes.size());
    std::size_t found=0;
    for(auto &n:p.notes)if(auto a=origins.find(n.id);a!=origins.end()) {
        n.fjsOrigin.name=std::make_shared<const FjsName>(FjsName{number(a->at("letter")),number(a->at("accidental")),
            number(a->at("octave")),a->at("upper").get<std::string>(),a->at("lower").get<std::string>()});
        ++found;
    }
    expect(found==origins.size());
    validateFjs(p);
}
void readIntervalMappings(const json &j,Document &d,int version) {
    if(auto it=j.find("tonnetz");it!=j.end() && it->contains("positionSource")) {
        checkVersion(version);
        const auto &src=it->at("positionSource");
        expect(src=="spelling" || src=="pitch");d.tonnetz.spelling=src=="spelling";
    }
    const auto list=j.find("intervalMappings");
    if(list==j.end())return;
    checkVersion(version);expect(list->is_array() && list->size()<=4096);
    for(const auto &v:*list) {
        IntervalMapping m;
        m.id=v.at("id");m.name=v.value("name",m.id);
        m.kind=enumValue<MappingKind>(v.at("kind"),kinds);m.basis=ints(v.at("basis"));
        if(v.contains("subgroup") || v.contains("basisWarts")) {
            expect(version>=subgroupVersion);
            m.subgroup=v.at("subgroup");
            if(v.contains("basisWarts"))m.basisWarts=ints(v.at("basisWarts"));
        }
        if(v.contains("divisions"))m.divisions=number(v.at("divisions"));
        if(m.kind==MappingKind::Edo)expect(v.at("equave")=="2/1");
        if(v.contains("val"))m.val=ints(v.at("val"));
        m.wart=v.value("wart","");m.preset=v.value("preset","");
        if(auto a=v.find("matrix");a!=v.end()) {
            expect(a->is_array() && a->size()<=128);
            for(const auto &r:*a)m.matrix.push_back(ints(r));
        }
        if(auto a=v.find("generators");a!=v.end()) {
            expect(a->is_array() && a->size()<=128);m.generators=a->get<std::vector<double>>();
        }
        if(const auto a=v.find("constraints");a!=v.end()) {
            expect(version>=notationVersion && m.kind==MappingKind::Regular);
            RttConstraints c;
            c.preserve=a->at("preserve");
            const auto &w=a->at("watches");
            expect(w.is_array() && w.size()<=32);
            c.watches=w.get<std::vector<std::string>>();
            for(const auto key:{"commas","locks"}) {
                const auto &rows=a->at(key);
                expect(rows.is_array() && rows.size()<=128);
                for(const auto &row:rows) {
                    const std::string raw=row.at("interval");
                    expect(rtt::coordinates(m,raw)==ints(row.at("coordinates")));
                    if(std::string_view(key)=="commas")c.commas.push_back(raw);
                    else c.locks.push_back({raw,enumValue<RttLockKind>(row.at("kind"),lockKinds),
                        row.at("cents").get<double>(),row.at("expression").get<std::string>()});
                }
            }
            m.constraints=std::move(c);
        }
        if(auto a=v.find("rankSearchBasis");a!=v.end()) {
            expect(version>=rankMappingVersion && a->is_array() && !a->empty());
            m.rankSearchBasis=ints(*a);
        }
        if(auto a=v.find("rankRatios");a!=v.end()) {
            expect(version>=rankMappingVersion && a->is_array() && a->size()>=2 && a->size()<=33);
            for(const auto &id:*a)m.rankRatios.push_back(id.is_null()?std::nullopt:std::optional{readRatio(id)});
        }
        validateMapping(m);d.intervalMappings.push_back(std::move(m));
    }
}
void readMarkerMapping(const json &j,Marker &marker,int version) {
    if(!j.contains("mappingRef") && !j.contains("mappingUse") && !j.contains("degreeSpellings") &&
       !j.contains("gridSnap") && !j.contains("scaleFingerprint") && !j.contains("mappingAuto") &&
       !j.contains("mappingPeriod") && !j.contains("followRankGenerator"))return;
    checkVersion(version);expect(marker.type=="scale" && marker.scaleGrid.has_value());
    MarkerMapping s;
    s.use=j.contains("mappingUse")?enumValue<MappingUse>(j.at("mappingUse"),uses):MappingUse::Links;
    if(!s.active()) {
        expect(!j.contains("mappingRef") && !j.contains("degreeSpellings") && !j.contains("gridSnap") &&
               !j.contains("followRankGenerator"));
        marker.mapping.set(std::move(s));return;
    }
    s.scheme=j.at("mappingRef");s.automatic=j.value("mappingAuto",false);
    s.followRankGenerator=j.value("followRankGenerator",false);
    s.fingerprint=j.at("scaleFingerprint");s.period=j.at("mappingPeriod");
    if(auto list=j.find("degreeSpellings");list!=j.end()) {
        expect(list->is_array() && list->size()<=2*maxTuningDegrees);
        for(const auto &v:*list) {
            DegreeSpelling row;
            row.degree=number(v.at("degree"));row.token=v.at("token");row.primary=readRatio(v.at("primary"));
            row.pending=!v.at("confirmed").get<bool>();
            if(auto a=v.find("aliases");a!=v.end()) {
                expect(a->is_array() && a->size()<=128);
                for(const auto &entry:*a)row.aliases.push_back(readRatio(entry));
            }
            s.spellings.push_back(std::move(row));
        }
    }
    if(auto it=j.find("gridSnap");it!=j.end()) {
        auto &snap=s.snap;
        const auto &x=*it;
        expect(x.is_object());
        snap.gridOnly=x.value("gridOnly",false);snap.autoLabel=x.value("autoLabel",true);
        snap.requireRatio=x.value("requireRatio",false);snap.showAlternatives=x.value("showAlternatives",true);
        snap.includeSources=x.value("includeSources",true);
        if(x.contains("subgroupSubset")) {
            expect(version>=subgroupVersion);
            snap.subgroupSubset=x.at("subgroupSubset");
        }
        if(auto primes=x.find("primeSubset");primes!=x.end()) {
            if(!primes->is_array() || primes->size()>128)throw std::invalid_argument("Invalid prime subset.");
            for(const auto &p:*primes)snap.primeSubset.push_back(number(p));
        }
        if(auto ratios=x.find("ratioSubset");ratios!=x.end()) {
            expect(ratios->is_array() && ratios->size()<=512);
            for(const auto &r:*ratios)snap.ratioSubset.push_back(readRatio(r));
        }
        if(x.contains("primeLimit"))snap.primeLimit=number(x.at("primeLimit"));
        if(x.contains("oddLimit"))snap.oddLimit=number(x.at("oddLimit"));
        snap.maxTenneyHeight=x.value("maxTenneyHeight",12.);snap.recognitionCents=x.value("recognitionCents",2.5);
        if(x.contains("maxDeviationCents"))snap.maxDeviationCents=x.at("maxDeviationCents").get<double>();
        for(auto key:{"preferredByStep","preferredByRow"})if(auto a=x.find(key);a!=x.end()) {
            expect(a->is_object() && a->size()<=maxTuningDegrees);
            for(auto &[k,v]:a->items()) {
                if(std::string_view(key)=="preferredByRow")snap.preferredByRow.emplace(k,readRatio(v));
                else {
                    int i=0;
                    const auto [p,error]=std::from_chars(k.data(),k.data()+k.size(),i);
                    expect(error==std::errc{} && p==k.data()+k.size() && std::to_string(i)==k);
                    snap.preferredByStep.emplace(i,readRatio(v));
                }
            }
        }
    }
    marker.mapping.set(std::move(s));
}
void readNominalLink(const json &j,PitchLink &link,int version) {
    if(!j.contains("interpretation") && !j.contains("binding") && !j.contains("degreeBinding") &&
       !j.contains("mappingRef") && !j.contains("frozenCents") && !j.contains("gridBound") &&
       !j.contains("frozenFrom") && !j.contains("primarySpelling"))return;
    checkVersion(version);expect(j.at("interpretation")=="nominal" && !link.interval.factors.empty());
    auto &r=link.nominal.emplace();
    r.binding=enumValue<NominalBinding>(j.at("binding"),bindings);
    r.gridBound=j.value("gridBound",false);r.primary=j.value("primarySpelling",false);
    expect(j.contains("mappingRef")==(r.binding==NominalBinding::Scheme));
    expect(j.contains("frozenCents")==(r.binding==NominalBinding::Fixed) &&
           j.contains("frozenFrom")==(r.binding==NominalBinding::Fixed));
    if(r.binding==NominalBinding::Scheme)r.scheme=j.at("mappingRef");
    if(r.binding==NominalBinding::Fixed){r.scheme=j.at("frozenFrom");r.mappedCents=j.at("frozenCents");}
    if(auto row=j.find("degreeBinding");row!=j.end()) {
        r.table=TableBinding{row->at("scaleFingerprint").get<std::string>(),number(row->at("from")),
                             number(row->at("to")),number(row->at("periods"))};
        expect(r.table->fingerprint.size()<=256);
        if(auto steps=row->find("rankSteps");steps!=row->end()) {
            expect(version>=rankMappingVersion && steps->is_array() && steps->size()>=2 && steps->size()<=33);
            for(const auto &step:*steps) {
                expect(step.is_number_integer() && step>=-2100000000 && step<=2100000000);
                r.table->rankSteps.push_back(step.get<int>());
            }
        }
    }
}
} // namespace cw
