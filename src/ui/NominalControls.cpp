// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "ui/SubgroupFields.h"
#include "core/WartNotation.h"
#include "ui/AppShell.h"
#include "ui/BeginnerGuide.h"
#include "ui/NominalControls.h"
#include "ui/RttEditor.h"
#include "core/ScaleBuilder.h"
#include "core/PitchLinks.h"
#include "core/RankMapping.h"
#include "core/ReferenceTemperaments.h"
#include <SDL3/SDL_misc.h>
#include <cstdio>
#include <stdexcept>

namespace cw {
std::string mappingDiagnostic(const char *message,const Language &language) {
    const auto tr=[&](const char *key){return localized(key,language);};
    const std::string_view text(message);
    constexpr std::string_view conflict="Conflicting RTT constraint: ",missing="Missing prime ",in=" in mapping basis ";
    for(const auto *key:{"Dependent subgroup basis","Unsupported prime in subgroup","Interval outside subgroup"}) {
        const std::string prefix=std::string(key)+": ";
        if(text.starts_with(prefix))return std::string(tr(key))+"  "+std::string(text.substr(prefix.size()));
    }
    if(text.starts_with(conflict))
        return std::string(tr("Conflicting RTT constraint"))+"  "+std::string(text.substr(conflict.size()));
    const auto pos=text.find(in);
    if(text.starts_with(missing) && pos!=text.npos) {
        auto basis=text.substr(pos+in.size());
        if(basis.ends_with('.'))basis.remove_suffix(1);
        return std::string(tr("Missing prime"))+" "+std::string(text.substr(missing.size(),pos-missing.size()))+
            "   ·   "+tr("Mapping basis")+"  "+std::string(basis);
    }
    return tr(message);
}
std::string mappingCents(double cents,bool sign,int decimals) {
    if(std::abs(cents)<.5*std::pow(10.,-decimals))cents=0.;
    char value[96];
    std::snprintf(value,sizeof value,sign && cents!=0.?"%+.*f¢":"%.*f¢",decimals,cents);
    return value;
}
std::string nominalRatio(TuningRatio r) {return std::to_string(r.numerator)+"/"+std::to_string(r.denominator);}
std::string displayedRatio(TuningRatio ratio,double actual,bool confirmed) {
    const auto pure=1200.*std::log2(ratio.value());
    return (std::abs(actual-pure)<=ratioEqualityCents?"":confirmed?"~":"≈")+nominalRatio(ratio);
}
namespace {
std::string heightText(TuningRatio ratio) {
    char value[48];
    std::snprintf(value,sizeof value,"%.2f",tenneyHeight(ratio));
    return value;
}
enum Mode {Auto,Patent,Explicit,Wart,Subgroup,Odd,Table,Generators,Matrix,RTT};
int modeOf(const IntervalMapping &m) {
    if(!m.rankRatios.empty())return m.table()?Generators:Matrix;
    if(m.kind==MappingKind::Edo)return !m.wart.empty()?Wart:
        m.name.ends_with("Patent Val")?Patent:Explicit;
    if(m.kind==MappingKind::Subgroup)return Subgroup;
    if(m.kind==MappingKind::OddLimit)return Odd;
    if(m.kind==MappingKind::Table)return Table;
    int i=RTT;
    for(const auto &r:regular::presets()) {
        if(m.preset==r.id)return i;
        ++i;
    }
    for(const auto &r:referenceTemperaments()) {
        if(m.preset==r.id)return i;
        ++i;
    }
    return i;
}
const ScaleBuildSource *regularSource(const Marker &marker) {
    const auto &built=marker.scaleBuildSource;
    if(built && built->method=="Regular temperament" && built->inputs.size()==regular::FieldCount &&
       regular::findPreset(built->inputs[regular::PresetId]))return &*built;
    return nullptr;
}
bool generated(const NominalMarkerDraft &page) {
    return page.method==Generators || (page.method==Auto && page.rank);
}
bool oddMatch(const NominalMarkerDraft &page) {
    return page.method==Odd || (generated(page) && page.oddFallback);
}
bool subgroupMatch(const NominalMarkerDraft &page) {
    return page.method==Subgroup || (generated(page) && !page.oddFallback);
}
std::vector<std::string> ratioFields(const rankScale::Identities &ratios) {
    std::vector<std::string> fields;
    for(const auto &r:ratios)fields.push_back(r?nominalRatio(*r):"");
    return fields;
}
void setMatrix(NominalMarkerDraft &page,const IntervalMapping &m) {
    page.rankBasis=basisText(m);
    page.rttIdentities=ratioFields(m.rankRatios);
    page.matrix.clear();
    for(const auto &row:m.matrix)page.matrix.push_back(mappingNumbers(row));
    if(!page.primeEdited)page.settings.snap.primeLimit=m.basis.back();
}
void initRankEditor(NominalMarkerDraft &page) {
    if(!page.rank)return;
    const auto n=page.rank->axes.size();
    if(page.identities.empty())page.identities.resize(n);
    if(page.method!=Matrix || !page.rttIdentities.empty())return;
    if(page.identities.size()==n)page.rttIdentities=page.identities;
    else page.rttIdentities.resize(n);
    page.matrix.resize(n);
    try {
        setMatrix(page,rankScale::independentMapping(*page.rank,rankScale::parseIdentities(page.rttIdentities)));
    } catch(const std::invalid_argument &) {
        // The user can specify a rectangular matrix when axes do not uniquely determine it.
        page.rankBasis=mappingNumbers(std::span(tuningPrimes()).first(n),".");
    }
}
std::vector<int> candidatePrimes(const NominalMarkerDraft &page) {
    if(page.primeSubset.find_first_not_of(" \t")==std::string::npos)return {};
    return RationalBasis::parse(page.primeSubset)->primes;
}
std::shared_ptr<const RationalBasis> expandedBasis(const NominalMarkerDraft &page) {
    auto text=page.basis;
    if(trimBasis(text).empty()) {
        std::size_t width=4;
        if(page.method==Explicit && !page.val.empty())width=parseMappingNumbers(page.val).size();
        else {
            const auto limit=std::max(7,page.settings.snap.primeLimit);
            width=std::min<std::size_t>(128,std::ranges::upper_bound(tuningPrimes(),limit)-tuningPrimes().begin());
            if(page.method==Wart)if(const auto w=parseWart(page.wart))width=std::max(width,w->steps.size());
        }
        text=defaultSubgroup(width);
    }
    auto b=RationalBasis::parse(text);
    // Only an implicit basis may grow to cover a candidate filter. In
    // particular, a request for 2.3.7 must never acquire a column for 5.
    if(page.method!=Explicit && page.method!=Wart && trimBasis(page.basis).empty()) {
        auto primes=b->primes;
        for(int p:candidatePrimes(page)) {
            auto at=std::ranges::lower_bound(primes,p);
            if(at==primes.end() || *at!=p)primes.insert(at,p);
        }
        if(primes!=b->primes)b=RationalBasis::parse(mappingNumbers(primes,"."));
    }
    return b;
}
IntervalMapping mappingFor(const Marker &marker,const NominalMarkerDraft &page) {
    const int n=mappingEdo(page.grid);
    const auto *built=regularSource(marker);
    if(page.method==Auto && built)return regularMapping(built->inputs[regular::PresetId],built->inputs);
    if(page.method==Matrix || generated(page)) {
        if(!page.rank)throw std::invalid_argument("The Rank-N recipe no longer matches the grid.");
        if(page.method==Matrix) {
            if(page.matrix.empty())throw std::invalid_argument("Invalid temperament matrix or generators.");
            std::vector<std::vector<int>> rows;
            for(const auto &row:page.matrix)rows.push_back(parseMappingNumbers(row));
            const auto b=RationalBasis::parse(trimBasis(page.rankBasis).empty()?defaultSubgroup(rows.at(0).size()):page.rankBasis);
            return rankScale::temperament(*page.rank,rankScale::parseIdentities(page.rttIdentities),
                                          b->primes,std::move(rows),subgroupKey(*b));
        }
        auto labels=page.method==Auto?rankScale::Identities(page.rank->axes.size()):
                     rankScale::parseIdentities(page.identities);
        const auto b=oddMatch(page)?nullptr:expandedBasis(page);
        return rankScale::generatorMapping(*page.rank,std::move(labels),
            b?b->primes:mappingPrimes(511),oddMatch(page),b?subgroupKey(*b):std::string{});
    }
    if(page.method>=RTT) {
        const auto index=std::size_t(page.method-RTT);
        const auto presets=regular::presets();
        const auto refs=referenceTemperaments();
        if(index>=presets.size()+refs.size()) {
            if(page.constrained)return *page.constrained;
            if(page.original && page.original->kind==MappingKind::Regular)return *page.original;
            throw std::invalid_argument("Unknown regular temperament preset.");
        }
        const std::string_view id=index<presets.size()?presets[index].id:refs[index-presets.size()].id;
        auto m=regularMapping(id);
        if(page.settings.followRankGenerator) {
            if(!page.rank)throw std::invalid_argument("The Rank-N recipe no longer matches the grid.");
            rankScale::followPreset(m,*page.rank);
        } else if(!page.generators.empty()) {
            m.generators=page.generators;
            validateMapping(m);
        }
        return m;
    }
    // The prime and odd ceilings are search filters. Reducing a ceiling
    // must not remove an existing manual spelling from the mapping basis.
    if(page.method==Odd)return tableMapping(MappingKind::OddLimit,mappingPrimes(511));
    const auto b=expandedBasis(page);
    if(subgroupMatch(page) || page.method==Table || (page.method==Auto && !n)) {
        IntervalMapping m;
        m.kind=subgroupMatch(page)?MappingKind::Subgroup:MappingKind::Table;
        m.name=subgroupMatch(page)?"JI subgroup":"Degree table";
        m.basis=b->primes;m.subgroup=subgroupKey(*b);
        validateMapping(m);
        return m;
    }
    if(page.method==Explicit)return subgroupEdo(n,*b,{},parseMappingNumbers(page.val));
    if(page.method==Wart) {
        if(page.wart.empty())throw std::invalid_argument("Enter a Wart for this EDO.");
        return subgroupEdo(n,*b,page.wart,{},page.basisWarts);
    }
    return subgroupEdo(n,*b);
}
} // namespace

namespace {
std::span<const LinkCandidate> extraChoices(const LinkSnapCache &snap) {
    return snap.unprojected.empty()?std::span<const LinkCandidate>(snap.choices):std::span<const LinkCandidate>(snap.unprojected);
}
void setMatchDefaults(NominalMarkerDraft &page);
void selectMethod(NominalMarkerDraft &page,const IntervalMapping &m,bool automatic) {
    page.method=automatic?Auto:modeOf(m);
    if(m.constraints)page.constrained=m;
    page.snapEdited=true;
    page.primeEdited=true;
    if(!m.rankRatios.empty()) {
        if(m.table()) {
            page.identities=ratioFields(m.rankRatios);
            page.oddFallback=m.kind==MappingKind::OddLimit;
        } else setMatrix(page,m);
    }
    if(!automatic && m.kind==MappingKind::Regular && !page.settings.followRankGenerator)
        page.generators=m.generators;
    page.basis=m.kind==MappingKind::OddLimit?"2.3.5.7":basisText(m);
    page.val=mappingNumbers(m.val);
    page.wart=m.wart;page.basisWarts=m.basisWarts;
    page.primeSubset=page.settings.snap.subgroupSubset.empty()?mappingNumbers(page.settings.snap.primeSubset,"."):
                     page.settings.snap.subgroupSubset;
    page.subset.clear();
    for(auto ratio:page.settings.snap.ratioSubset) {
        if(!page.subset.empty())page.subset+=" ";
        page.subset+=nominalRatio(ratio);
    }
    page.original=m;
}
IntervalMapping prepareMapping(const Marker &marker,const NominalMarkerDraft &page,MarkerMapping &s) {
    auto m=mappingFor(marker,page);
    if(s.scheme.empty())s.scheme=newId();
    s.automatic=page.method==Auto;
    if(page.method==Matrix)s.followRankGenerator=true;
    s.snap.primeSubset=candidatePrimes(page);
    s.snap.subgroupSubset=s.snap.primeSubset.empty()?"":subgroupKey(*RationalBasis::parse(page.primeSubset));
    s.snap.ratioSubset=parseRatioSubset(page.subset);
    m.id=s.scheme;
    reconcileSpellings(s,page.grid);
    if(page.original && (m.basis!=page.original->basis || m.subgroup!=page.original->subgroup || m.searchBasis()!=page.original->searchBasis() ||
                         m.val!=page.original->val || m.kind!=page.original->kind)) {
        s.snap.preferredByStep.clear();s.snap.preferredByRow.clear();
        for(auto &row:s.spellings) {
            const auto outside=[&](TuningRatio r) {
                const auto v=tuningMonzo(r);
                return !v || !mappingCoordinates(m,*v);
            };
            if(outside(row.primary) || std::ranges::any_of(row.aliases,outside))row.pending=true;
        }
    }
    if(s.use!=MappingUse::Links)s.snap.gridOnly=false;
    if(!s.snap.gridOnly)s.snap.requireRatio=false;
    validateMappingSettings(s,page.grid,m);
    return m;
}
bool referencedScheme(const Document &d,std::string_view scheme,std::string_view exceptMarker) {
    for(const auto &other:d.markers)if(other.id!=exceptMarker && other.mapping.get().scheme==scheme)return true;
    for(const auto &pat:d.patterns)for(const auto &n:pat.notes)for(const auto &edge:n.pitchLinks)
        if(edge.nominal && edge.nominal->binding==NominalBinding::Scheme && edge.nominal->scheme==scheme)return true;
    return false;
}
}
void AppShell::openMappingPage(MarkerDraft &draft,PatternPitchGrid grid) {
    auto &page=*(draft.mappingPage=std::make_shared<NominalMarkerDraft>());
    page.grid=std::move(grid);
    page.rank=rankScale::verifiedRecipe(draft.value);
    page.settings=draft.value.mapping.get();
    const auto *current=draft.proposedMapping?&*draft.proposedMapping:findMapping(document_,page.settings.scheme);
    if(current)selectMethod(page,*current,page.settings.automatic);
    else {
        page.settings.automatic=true;
        page.settings.snap.maxDeviationCents.reset();
        if(page.rank)setMatchDefaults(page);
        else if(mappingEdo(page.grid))page.basis.clear();
    }
    if(page.method==Matrix || page.method==Generators)initRankEditor(page);
    if(page.settings.active())reconcileSpellings(page.settings,page.grid);
    page.limitDeviation=page.settings.snap.maxDeviationCents.has_value();
    page.deviation=page.settings.snap.maxDeviationCents.value_or(15.);
    g().requestRedraw();
}
void AppShell::finishMarkerMapping(Document &next,Marker &marker,const MarkerDraft &draft) {
    if(!marker.mapping.get().active())return;
    NominalMarkerDraft page;
    page.grid=intervalPitchGrid(marker);
    page.rank=rankScale::verifiedRecipe(marker);
    auto &s=page.settings;
    s=marker.mapping.get();
    const auto *source=draft.proposedMapping?&*draft.proposedMapping:findMapping(next,s.scheme);
    if(!source)throw std::invalid_argument("Missing interval mapping.");
    selectMethod(page,*source,s.automatic);
    auto m=prepareMapping(marker,page,s);
    // Editing one copy of a marker must not rewrite another marker or
    // links pinned to an explicit project resource.
    const auto old=std::ranges::find(next.intervalMappings,m.id,&IntervalMapping::id);
    if(old==next.intervalMappings.end())next.intervalMappings.push_back(m);
    else if(*old!=m) {
        if(referencedScheme(next,m.id,marker.id)) {
            m.id=s.scheme=newId();
            next.intervalMappings.push_back(m);
        } else *old=m;
    }
    marker.mapping.set(std::move(s));
}
std::string NominalGridCache::fixedLinkLabel(double source,double target,bool arrows) {
    if(!candidates || !std::isfinite(source) || !std::isfinite(target))return {};
    const auto key=std::pair{source,target};
    auto it=linkLabels.find(key);
    if(it==linkLabels.end()) {
        if(linkLabels.size()>=2048)linkLabels.clear();
        it=linkLabels.try_emplace(key).first;
        if(candidates->grid().contains(target)) {
            auto hit=candidates->identify(source,target);
            if(!hit.choices.empty())it->second=std::move(hit.choices.front());
        }
    }
    if(!it->second)return {};
    const auto &c=*it->second;
    const auto prefix=c.matchesJust()?"":c.named()?"~":"≈";
    return prefix+pitchLinkLabel(PitchLinkInterval{{c.ratio}},arrows);
}

const NominalCandidates *AppShell::markerCandidates(const Marker *marker) {
    if(!marker || !marker->scaleGrid || !marker->mapping.get().active())return nullptr;
    const auto *resource=findMapping(document_,marker->mapping.get().scheme);
    if(!resource)return nullptr;
    const auto &options=linkSnap_.settings;
    auto &cache=nominalGridCache_;
    // Several neighboring markers can be visible in a frame. Keep a small
    // MRU so that drawing a second column never evicts the drop target.
    int count=0;
    for(auto *slot=&cache;*slot;slot=&(*slot)->older) {
        const auto &item=**slot;
        if(item.marker==marker->id) {
            auto found=std::move(*slot);
            *slot=std::move(found->older);
            if(item.reference==document_.referenceHz && item.settings==marker->mapping &&
               item.sourceGrid==marker->scaleGrid && item.scaleSnap==marker->scaleSnap && item.scaleFold==marker->scaleFold &&
               item.mapping==*resource && item.recipe==marker->scaleBuildSource && item.options==options &&
               (!options.recentEnabled || std::ranges::equal(item.recent,recentLinks_,{},std::identity{},&LinkCandidate::interval))) {
                found->older=std::move(cache);cache=std::move(found);
                return cache->candidates.get();
            }
            break;
        }
        if(++count>=12){slot->reset();break;}
    }
    auto old=std::move(cache);
    cache=std::make_shared<NominalGridCache>();
    cache->older=std::move(old);
    cache->marker=marker->id;
    cache->reference=document_.referenceHz;
    cache->settings=marker->mapping;
    cache->sourceGrid=marker->scaleGrid;
    cache->scaleSnap=marker->scaleSnap;
    cache->scaleFold=marker->scaleFold;
    cache->mapping=*resource;
    cache->recipe=marker->scaleBuildSource;
    cache->options=options;
    if(options.recentEnabled)for(const auto &c:recentLinks_)cache->recent.push_back(c.interval);
    try {
        const auto recipe=resource->rankRatios.empty()?std::nullopt:rankScale::verifiedRecipe(*marker);
        cache->candidates=std::make_shared<NominalCandidates>(intervalPitchGrid(*marker),document_.referenceHz,*resource,
            marker->mapping.get(),extraChoices(linkSnap_),
            options.recentEnabled?std::span<const LinkCandidate>(recentLinks_):std::span<const LinkCandidate>{},
            recipe && recipe->axes.size()==resource->rankRatios.size()?&*recipe:nullptr);
    } catch(const std::exception &e) {cache->error=L(e.what());}
    return cache->candidates.get();
}

namespace {
int matchFamily(const NominalMarkerDraft &page,int method) {
    if(method==Generators || (method==Auto && page.rank))return page.oddFallback?2:1;
    return method==Subgroup?1:method==Odd?2:0;
}
void setMatchDefaults(NominalMarkerDraft &page) {
    auto &s=page.settings.snap;
    const bool odd=oddMatch(page);
    // Subgroups and odd limits answer different questions. The latter
    // should not accidentally retain the previous subgroup's prime ceiling.
    if(!odd)page.basis="2.3.5.7.11";
    page.primeEdited=false;
    s.primeLimit=odd?511:11;
    s.oddLimit=odd?11:15;
    s.recognitionCents=suggestedMatchTolerance(page.grid);
}
void switchMethod(NominalMarkerDraft &page,int previous) {
    page.error.clear();page.generators.clear();
    page.settings.followRankGenerator=page.method==Matrix;
    if(page.method==Generators || page.method==Matrix)initRankEditor(page);
    page.row=page.page=0;page.ratio.clear();
    auto &s=page.settings.snap;
    if(page.method==Matrix && page.settings.use==MappingUse::Links && !page.snapEdited)s.gridOnly=true;
    const int old=matchFamily(page,previous),next=matchFamily(page,page.method);
    if(old==next)return;
    page.matches[old]=NominalMarkerDraft::MatchOptions{page.basis,s.primeLimit,s.oddLimit,s.recognitionCents,page.primeEdited};
    if(const auto &saved=page.matches[next]) {
        page.basis=saved->basis;page.primeEdited=saved->primeEdited;
        s.primeLimit=saved->primeLimit;s.oddLimit=saved->oddLimit;
        s.recognitionCents=saved->tolerance;
    } else if(next) {
        setMatchDefaults(page);
        if(page.settings.use==MappingUse::Links && !page.snapEdited)s.gridOnly=true;
    } else {
        const GridSnap plain;
        page.primeEdited=false;
        page.basis=mappingEdo(page.grid)?"":"2.3.5.7";
        s.primeLimit=plain.primeLimit;s.oddLimit=plain.oddLimit;
        s.recognitionCents=plain.recognitionCents;
    }
}
void rankInputs(Form &form,NominalMarkerDraft &page,Language lang) {
    if(!page.rank)return;
    const auto L=[&](const char *key){return localized(key,lang);};
    const auto &r=*page.rank;
    auto &ui=form.gui();
    const bool matrix=page.method==Matrix;
    auto &fields=matrix?page.rttIdentities:page.identities;
    const auto n=r.axes.size();
    if(fields.size()!=n || (matrix && page.matrix.size()!=n)) {
        form.warning(L("Generator count changed. Review the Rank-N mapping."));
        if(form.button(L("Reset axes"))) {
            page.identities.clear();page.rttIdentities.clear();page.matrix.clear();initRankEditor(page);
        }
        return;
    }
    if(matrix) {
        if(subgroupField(form,L("Subgroup"),page.rankBasis,page.boundRank,0,nullptr,nullptr,&page.matrix) && !page.primeEdited)try {
            const auto basis=RationalBasis::parse(page.rankBasis)->primes;
            if(basis.back()>=2 && basis.back()<=maxRatioPresetPrime)page.settings.snap.primeLimit=basis.back();
        } catch(const std::invalid_argument &) {}
        form.wrapped(L("Columns follow the subgroup basis. Each row counts steps along P or one generator."));
    } else form.wrapped(L("Blank uses the original ratio. Enter a ratio or Monzo to name a cents axis without retuning it."));
    const auto cells=[&](gui::Rect row) {
        const auto control=row.cutLeft(form.labelWidth());
        const float width=matrix?std::min(188.f,control.w*.42f):control.w;
        return std::array{row.takeLeft(44),row.cutLeft(46).takeLeft(form.labelWidth()-52),
            control.takeLeft(width),control.cutLeft(width+8)};
    };
    const auto header=cells(form.row(18));
    auto &theme=ui.theme();
    ui.label(header[0],L("Axis"),theme.textDim,theme.smallFont);
    ui.label(header[1],L("Actual cents"),theme.textDim,theme.smallFont);
    ui.label(header[2],L("Ratio / Monzo"),theme.textDim,theme.smallFont);
    if(matrix)ui.label(header[3],L("Mapping matrix"),theme.textDim,theme.smallFont);
    for(std::size_t i=0;i<n;++i) {
        gui::Gui::Scope scope(ui,std::uint64_t(i)+3);
        const auto row=cells(form.row(23));
        ui.label(row[0],i?"G"+std::to_string(i):"P",theme.accent);
        ui.label(row[1],mappingCents(r.axes[i].cents,false,5),theme.text);
        const auto original=r.axes[i].ratio?nominalRatio(*r.axes[i].ratio):L(matrix?"Required":"Tolerance");
        if(ui.textField("generator-ratio",row[2],fields[i],original))page.error.clear();
        if(matrix && ui.textField("matrix-row",row[3],page.matrix[i],"< … ]"))page.error.clear();
    }
    if(!matrix)return;
    if(form.button(L("Derive from axes")))try {
        setMatrix(page,rankScale::independentMapping(r,rankScale::parseIdentities(fields),page.rankBasis));
        page.error.clear();
    } catch(const std::invalid_argument &e) {page.error=L(e.what());}
    form.sameLine();
    if(form.button(L("Reset axes"))) {
        page.rttIdentities.clear();page.matrix.clear();initRankEditor(page);page.error.clear();
    }
}
void rankFallback(Form &form,NominalMarkerDraft &page,Language lang) {
    auto L=[&](const char *key){return localized(key,lang);};
    int selected=page.oddFallback?1:0;
    if(form.combo(L("Unknown intervals"),selected,{L("JI subgroup · tolerance"),L("Odd limit · tolerance")},0)) {
        auto &s=page.settings.snap;
        page.matches[page.oddFallback?2:1]=NominalMarkerDraft::MatchOptions{
            page.basis,s.primeLimit,s.oddLimit,s.recognitionCents,page.primeEdited};
        page.oddFallback=selected!=0;
        if(const auto &saved=page.matches[selected+1]) {
            page.basis=saved->basis;page.primeEdited=saved->primeEdited;
            s.primeLimit=saved->primeLimit;s.oddLimit=saved->oddLimit;s.recognitionCents=saved->tolerance;
        } else setMatchDefaults(page);
    }
}
void mappingOptions(Form &form,NominalMarkerDraft &page,const Marker &marker,Language lang,const auto &cue) {
    auto L=[&](const char *s){return localized(s,lang);};
    auto &s=page.settings;
    auto &snap=s.snap;
    std::vector<std::string> methods{L("Automatic"),L("Patent Val"),L("Explicit Val"),L("Wart notation"),
        L("JI subgroup · tolerance"),L("Odd limit · tolerance"),L("Degree table · manual")};
    // Only show the two recipe-specific choices for a Rank-N scale.
    const bool showRank=page.rank || page.method==Generators || page.method==Matrix;
    if(showRank) {
        methods.push_back(L("Rank-N · generator ratios"));
        methods.push_back(L("Rank-N · RTT matrix"));
    }
    for(const auto &p:regular::presets())methods.push_back("RTT  ·  "+std::string(L(std::string(p.name).c_str())));
    for(const auto &p:referenceTemperaments())methods.push_back("RTT  ·  "+std::string(p.name));
    int chosen=page.method-(!showRank && page.method>=RTT?2:0);
    if(page.constrained)methods.push_back(page.constrained->name);
    else if(chosen>=int(methods.size()) && page.original)methods.push_back("RTT  ·  "+page.original->name);
    const int previous=page.method;
    // The last entry opens a draft. It never becomes a mapping method.
    const auto builder=int(methods.size());
    methods.emplace_back(L("Build from constraints..."));
    // Capture the actual row after scrolling. The index depends on the
    // marker's recipe, saved mapping and the number of available presets.
    auto &ui=form.gui();
    const auto mappingsLabel=L("Common mappings");
    const auto field=form.numberRow(mappingsLabel);
    bool changed=ui.controlResetMenu(mappingsLabel,field,form.enabled());
    if(changed)chosen=0;
    else if(ui.beginCombo(mappingsLabel,field,chosen>=0 && chosen<int(methods.size())?methods[chosen]:"",0,form.enabled())) {
        for(int i=0;i<int(methods.size());++i) {
            gui::Gui::Scope scope(ui,std::uint64_t(i));
            const auto option=ui.menuRow(22);
            if(ui.selectable(methods[i],option,i==chosen)) {chosen=i;changed=true;ui.closePopup();}
            if(i==builder)cue(option,true);
        }
        ui.endCombo();
    } else cue(field,false);
    if(changed && chosen==builder) {
        std::optional<IntervalMapping> seed;
        try {seed=mappingFor(marker,page);} catch(const std::exception &) {}
        page.rtt=std::make_shared<RttEditor>(std::move(seed));
        if(page.original)page.rtt->original=page.original;
        form.gui().requestRedraw();
    } else if(changed) {
        page.method=chosen+(!showRank && chosen>=Generators?2:0);
        switchMethod(page,previous);
        page.scroll=0.f;
        if(!page.primeEdited && !matchFamily(page,page.method))try {
            const auto rule=mappingFor(marker,page);
            snap.primeLimit=rule.basis.back();
        } catch(const std::invalid_argument &) {} // An incomplete Val is handled below.
        if(page.method==Explicit && page.val.empty())try {
            page.val=mappingNumbers(expandedBasis(page)->val(mappingEdo(page.grid)));
        } catch(const std::invalid_argument &) {}
        if(page.method==Wart && page.wart.empty())page.wart=std::to_string(mappingEdo(page.grid));
    }
    if(page.rank) {
        const auto &r=*page.rank;
        auto label="Rank-"+std::to_string(r.rank)+"   ·   P "+mappingCents(r.periodCents,false,5);
        if(r.periods>1)label+=" × "+std::to_string(r.periods);
        if(r.rank==2)label+="   ·   G "+mappingCents(r.firstGenerator,false,5);
        form.valueRow(L("Scale builder"),label);
        if(page.method==Auto)form.wrapped(L("Use generator ratios and Monzos first. Only unresolved intervals use tolerance matching."));
        if(page.method==Generators || page.method==Matrix)rankInputs(form,page,lang);
        if(generated(page))rankFallback(form,page,lang);
    }
    if(page.method<RTT && page.method!=Matrix && !oddMatch(page) && !(page.method==Auto && regularSource(marker))) {
        if(subgroupField(form,L("Subgroup"),page.basis,page.boundBasis,mappingEdo(page.grid),
                         &page.basisWarts,&page.val) && !page.primeEdited) {
            try {
                const auto primes=expandedBasis(page)->primes;
                if(!primes.empty() && primes.back()>=2 && primes.back()<=maxRatioPresetPrime)
                    snap.primeLimit=primes.back();
            } catch(const std::invalid_argument &) {} // The live preview explains incomplete input.
        }
    }
    if(subgroupMatch(page) || oddMatch(page)) {
        form.integer(L("Odd limit"),snap.oddLimit,1,511,oddMatch(page)?11:15);
        form.number(L("Match tolerance"),snap.recognitionCents,0.,600.,.1,"%.3f","¢",suggestedMatchTolerance(page.grid));
        if(form.button(L("Reset matching defaults")))setMatchDefaults(page);
        if(page.primeSubset.empty() && oddMatch(page) && snap.primeLimit<std::min(snap.oddLimit,511)) {
            form.sameLine();
            if(form.button(L("Use all primes within the odd limit")))snap.primeLimit=511;
        }
    }
    if(page.method==Explicit)form.textField("Val",page.val,"<31 49 72 87]");
    if(page.method==Wart)form.textField("Wart",page.wart,"12d");
    try {
        if(page.method==Wart)wartFields(form,page.basis,page.basisWarts);
        const auto m=mappingFor(marker,page);
        form.heading(L("Active mapping"));
        std::string detail=std::string(m.constraints?"RTT":L(m.name.c_str()))+"    ·    ";
        if(oddMatch(page))detail+=std::string(L("Odd parts up to"))+" "+std::to_string(snap.oddLimit);
        else detail+=basisText(m);
        if(m.kind==MappingKind::Regular)detail+="    ·    Rank-"+std::to_string(m.generators.size());
        const auto grid=MappingGrid(page.grid,440.);
        if(m.constraints) {
            if(mappingCoordinates(m,{{2,1}}))detail+="    ·    2/1 = "+mappingCents(rankScale::mappedOctave(m),false,6);
        }
        else if(grid.period>0.)detail+="    ·    "+mappingCents(grid.period);
        form.wrapped(detail);
        if(!m.subgroup.empty() && !m.val.empty())valErrors(form,*RationalBasis::parse(m.subgroup),m.divisions,m.val);
        if(page.primeSubset.empty() && !oddMatch(page) && snap.primeLimit<m.searchBasis().back()) {
            form.dim(std::string(L("Candidate prime limit"))+"   "+std::to_string(snap.primeLimit));
            if(form.button(L("Use the full basis"))) {
                snap.primeLimit=m.searchBasis().back();page.primeEdited=false;
            }
        }
        if(m.kind==MappingKind::Edo) {
            form.wrapped("Val   <"+mappingNumbers(m.val)+"]     ·     "+mappingCents(1200./m.divisions,false,6)+" / "+L("Step"));
        } else if(m.kind==MappingKind::Regular) {
            const auto *spec=regular::findPreset(m.preset);
            const auto *ref=referenceTemperament(m.preset);
            const bool preset=ref || spec;
            if(spec)form.valueRow(L("Tempered commas"),spec->commas);
            if(ref) {
                std::string commas;
                for(const auto &r:ref->commas) {
                    if(!commas.empty())commas+="   ";
                    commas+=nominalRatio(r);
                }
                form.valueRow(L("Tempered commas"),commas);
            }
            const bool automatic=page.method==Auto;
            if(preset && !automatic) {
                auto defaults=regularMapping(m.preset).generators;
                auto values=m.generators;
                std::string sizes;
                if(page.rank && page.rank->fitsPreset(values.size())) {
                    std::string follow=L(values.size()==2?"Follow the Rank-2 generator":"Follow Rank-N generators");
                    rankScale::Identities identities{TuningRatio{2,1}};
                    for(std::size_t i=1;i<values.size();++i) {
                        const auto label=ref?ref->generators.at(i-1).ratio:i==1?"3/2":"5/4";
                        identities.push_back(parseTuningRatio(label));
                        follow+="    G"+std::to_string(i)+" "+displayedRatio(identities.back().value(),page.rank->axes[i].cents,true);
                    }
                    if(form.checkbox(follow,s.followRankGenerator,false))page.generators.clear();
                    if(form.button(L("Edit as Rank-N matrix"))) {
                        auto copy=m;copy.rankRatios=std::move(identities);
                        setMatrix(page,copy);page.method=Matrix;s.followRankGenerator=true;
                        page.scroll=0;page.error.clear();
                    }
                }
                form.gui().pushId(m.preset);
                form.pushDisabled(s.followRankGenerator);
                for(std::size_t i=1;i<values.size();++i) {
                    const char *ratio=ref?ref->generators.at(i-1).ratio:i==1?"3/2":"5/4";
                    const auto label="G"+std::to_string(i+(page.rank?0:1))+"  "+
                        displayedRatio(parseTuningRatio(ratio).value(),values[i],true);
                    if(form.number(label,values[i],.000001,1199.999999,.01,"%.6f","¢",defaults[i]))
                        page.generators=values;
                    if(i>1)sizes+="    ·    ";
                    sizes+=mappingCents(defaults[i],false,6);
                }
                form.popDisabled();
                form.gui().popId();
                auto row=form.row(24);
                const bool custom=s.followRankGenerator || values!=defaults;
                const auto origin=spec && spec->commaFraction!=0.?L("Preset generators"):L("XenWiki · CWE");
                form.gui().label(row.cutRight(140),std::string(origin)+"   "+sizes,form.gui().theme().textDim,form.gui().theme().smallFont);
                if(form.gui().button(L("Reset generators"),row.takeRight(134),gui::ButtonStyle::Normal,custom)) {
                    page.generators.clear();s.followRankGenerator=false;
                }
            } else if(automatic) {
                form.dim(L("Following the scale builder's generators."));
                if(form.button(L("Customize generators"))) {
                    page.method=modeOf(m);
                    page.generators=m.generators;
                }
            }
            if(page.method==Matrix)form.dim(L("Verified integer matrix · follows the scale generators"));
            else for(std::size_t i=0;i<m.matrix.size();++i) {
                auto label=page.rank && !m.constraints?(i?"G"+std::to_string(i):"P"):"G"+std::to_string(i+1);
                if(!i || automatic || !preset)label+="    "+mappingCents(m.generators[i],false,5);
                form.valueRow(label,"<"+mappingNumbers(m.matrix[i])+"]");
            }
        } else {
            if(generated(page))form.dim(L("Generator identities take priority over candidate limits."));
            else {
                if(subgroupMatch(page) || oddMatch(page))form.dim(L("No automatic match beyond the marker grid."));
                form.wrapped(L("Confirm a pair of scale degrees to bind a link. Suggestions do not retune notes."));
            }
        }
    } catch(const std::exception &e) {
        form.warning(L(e.what()));
        if(s.followRankGenerator && page.method!=Matrix)
            form.checkbox(L("Follow Rank-N generators"),s.followRankGenerator,false);
    }
    if(s.use==MappingUse::Links) {
        form.heading(L("Pitch Linking"));
        if(form.checkbox(L("Snap only to this marker grid"),snap.gridOnly,false))page.snapEdited=true;
        form.pushDisabled(!snap.gridOnly);
        form.checkbox(L("Require a ratio to snap"),snap.requireRatio,false);
        form.popDisabled();
        if(!snap.gridOnly)snap.requireRatio=false;
    }
    form.checkbox(L("Label approximate ratios automatically"),snap.autoLabel,true);
    if(s.use==MappingUse::Links) {
        form.sameLine();form.checkbox(L("Show alternatives"),snap.showAlternatives,true);
    } else form.wrapped(L("Show ratios on grid rows and fixed-cent links. Changing this marker will not retune those links."));
}
void mappingSearch(Form &form,NominalMarkerDraft &page,Language lang) {
    auto L=[&](const char *s){return localized(s,lang);};
    auto &s=page.settings.snap;
    form.heading(L("Candidate limits"));
    const bool odd=oddMatch(page),subgroup=subgroupMatch(page);
    form.textField(L("Subgroup filter"),page.primeSubset,"2.3.25.7.13/11");
    form.wrapped(L("Replaces the prime limit. Enter independent ratios in order or leave blank to use the limit."));
    const bool subset=page.primeSubset.find_first_not_of(" \t")!=std::string::npos;
    form.pushDisabled(subset);
    if(odd) {
        bool cap=s.primeLimit<511;
        if(form.checkbox(L("Also limit prime factors"),cap,false))s.primeLimit=cap?11:511;
        if(cap)form.integer(L("Prime limit"),s.primeLimit,2,511,11);
    } else if(form.integer(L("Prime limit"),s.primeLimit,2,maxRatioPresetPrime,subgroup?11:7))
        page.primeEdited=true;
    form.popDisabled();
    form.integer(L("Odd limit"),s.oddLimit,1,511,odd?11:subgroup?15:31);
    form.number(L("Tenney height"),s.maxTenneyHeight,0.,128.,.25,"%.3f",{},12.);
    form.number(L("Match tolerance"),s.recognitionCents,0.,600.,.1,"%.3f","¢",odd || subgroup?suggestedMatchTolerance(page.grid):2.5);
    form.checkbox(L("Limit absolute tuning error"),page.limitDeviation,false);
    form.pushDisabled(!page.limitDeviation);
    form.number(L("Maximum deviation"),page.deviation,0.,1200.,.5,"%.3f","¢",15.);
    form.popDisabled();
    s.maxDeviationCents=page.limitDeviation?std::optional<double>{page.deviation}:std::nullopt;
    form.textField(L("Ratio subset"),page.subset,"5/4 3/2 7/4");
    form.dim(L("Optional. Octaves share a class. Leave empty to allow all ratios."));
    form.checkbox(L("Include enabled pitch link sources"),s.includeSources,true);
    form.wrapped(L(generated(page) || page.method==Matrix?"Generator identities take priority over candidate limits.":
                   "Limits apply to all suggestions. Manual spellings and existing links are preserved."));
    if(mappingEdo(page.grid)==31 && form.button(L("31 EDO example · 7-limit"))) {
        const auto previous=page.method;page.method=Patent;switchMethod(page,previous);
        page.basis="2.3.5.7";page.subset.clear();page.primeSubset.clear();
        page.settings.use=MappingUse::Links;
        s=GridSnap{};s.gridOnly=true;s.includeSources=false;
        s.maxDeviationCents=page.deviation=15.;page.limitDeviation=true;page.tab=2;
        page.error.clear();
    }
    if(!s.preferredByRow.empty() || !s.preferredByStep.empty()) {
        if(form.button(L("Clear remembered choices"))) {
            s.preferredByStep.clear();s.preferredByRow.clear();
        }
    }
}
std::string sourceText(const NominalCandidate &choice,Language lang) {
    const auto flags=choice.sources;
    return localized(flags&LinkGenerator?"Generator":choice.confirmed?"Confirmed":flags&LinkRecent?"Recent":flags&LinkCustom?"Custom":
                     flags&LinkPreset?"Preset":flags&LinkOdd?"Odd limit":flags&LinkSubgroup?"JI subgroup":"Prime limit",lang);
}
void rememberDegree(NominalMarkerDraft &page,int degree,TuningRatio ratio,bool alias=false) {
    auto &rows=page.settings.spellings;
    auto item=std::ranges::find_if(rows,[&](const auto &r){return !r.pending && r.degree==degree;});
    if(degree==0 && ratio!=TuningRatio{1,1} && !alias)throw std::invalid_argument("The root must be 1/1.");
    const auto monzo=tuningMonzo(ratio);
    if(!monzo || !page.preview || !mappingCoordinates(page.preview->mapping(),*monzo))
        throw std::invalid_argument("Degree spelling outside the selected subgroup.");
    if(item!=rows.end() && !confirmedDegree(page.preview->settings(),degree)) {
        item->pending=true;
        item=rows.end();
    }
    if(item==rows.end()) {
        if(alias)throw std::invalid_argument("Choose a primary spelling first.");
        rows.push_back({degree,degreeToken(page.grid,degree),ratio});
    } else if(alias) {
        if(item->primary!=ratio && std::ranges::find(item->aliases,ratio)==item->aliases.end()) {
            if(item->aliases.size()>=128)throw std::invalid_argument("Too many degree spellings.");
            item->aliases.push_back(ratio);
        }
    } else {
        std::erase(item->aliases,ratio);
        item->primary=ratio;
    }
    page.previewDirty=true;
    page.error.clear();
}

void degreeTable(Form &form,NominalMarkerDraft &page,Language lang) {
    auto L=[&](const char *s){return localized(s,lang);};
    auto &ui=form.gui();
    auto &s=page.settings;
    auto &rows=page.rows;
    const auto &grid=page.preview->grid();
    const auto &display=page.preview->settings();
    std::vector<int> visible;
    int matched=0;
    for(int j=0;j<int(rows.size());++j) {
        matched+=!rows[j].choices.empty();
        if(!page.ambiguous || rows[j].choices.size()>1)visible.push_back(j);
    }
    constexpr int perPage=7;
    const int pages=std::max(1,(int(visible.size())+perPage-1)/perPage);
    const auto &theme=ui.theme();
    gui::Row tools(form.row(23));
    ui.label(tools.next(170),std::to_string(matched)+" / "+std::to_string(rows.size())+"  "+L("from root"),theme.accent);
    if(ui.checkbox(L("Ambiguous only"),tools.next(144),page.ambiguous))page.page=0;
    page.page=std::clamp(page.page,0,pages-1);
    if(ui.button(">",tools.fromRight(32),gui::ButtonStyle::Normal,page.page+1<pages))++page.page;
    ui.label(tools.fromRight(82),std::to_string(page.page+1)+" / "+std::to_string(pages),theme.text,0,gui::Align::Center);
    if(ui.button("<",tools.fromRight(32),gui::ButtonStyle::Normal,page.page>0))--page.page;
    const int start=page.page*perPage,end=std::min(int(visible.size()),start+perPage);
    if(start!=end && std::find(visible.begin()+start,visible.begin()+end,page.row)==visible.begin()+end) {
        page.row=visible[start];page.ratio.clear();
    }
    gui::Row head(form.row(17));
    const float size=std::max(30.f,(form.width()-32.f)/6.f);
    for(auto title:{"Degree","Scale value","Nominal spelling","Just value","Deviation","Candidate source"})
        ui.label(head.next(size),L(title),theme.textDim,theme.smallFont);
    for(int slot=start;slot<end;++slot) {
        const auto index=visible[slot];
        const auto &r=rows[index];
        const auto degree=grid.rows[index].degree;
        const auto *manual=confirmedDegree(display,degree);
        const auto *best=r.choices.empty()?nullptr:&r.choices.front();
        const auto ratio=manual?manual->primary:best?best->ratio:TuningRatio{1,1};
        const double ji=1200.*std::log2(ratio.value());
        const auto bounds=form.row(22);
        gui::Gui::Scope scope(ui,std::uint64_t(index));
        if(ui.selectable("##degree",bounds,index==page.row)) {
            page.row=index;page.ratio.clear();page.error.clear();
        }
        gui::Row line(bounds);
        ui.label(line.next(size).cutLeft(6),std::to_string(degree),theme.text);
        ui.label(line.next(size),mappingCents(r.delta),theme.text);
        const bool root=degree==0 && std::abs(r.delta)<mappingPrecision;
        ui.label(line.next(size),root?"1/1":manual || best?displayedRatio(ratio,r.delta,manual || best->named()):"—",
                 manual || root?theme.green:best?theme.textBright:theme.textDim);
        ui.label(line.next(size),manual || best?mappingCents(ji):"—",theme.textDim);
        ui.label(line.next(size),manual || best?mappingCents(r.delta-ji,true):"—",theme.textDim);
        ui.label(line.rest(),root?L("Root"):manual?L("Confirmed"):best?r.choices.size()>1?std::to_string(r.choices.size())+" "+L("choices"):
                 sourceText(*best,lang):"—",theme.text,theme.smallFont);
    }
    if(start!=end) {
        const auto &r=rows[page.row];
        const int degree=grid.rows[page.row].degree;
        const auto *manual=confirmedDegree(display,degree);
        const auto original=manual?std::optional<DegreeSpelling>(*manual):std::nullopt;
        const auto &choices=r.choices;
        form.separator();
        form.valueRow(L("Selected degree"),std::to_string(degree)+"    ·    "+degreeToken(page.grid,degree)+"    ·    "+mappingCents(r.delta,false,6));
        if(!choices.empty() && form.beginCombo(L("Suggestions"),displayedRatio(choices.front().ratio,r.delta,choices.front().confirmed)+
             "    ·    "+std::to_string(choices.size())+" "+L("choices"),540)) {
            for(const auto &c:choices) {
                const auto label=nominalRatio(c.ratio)+"    "+linkMonzoText(c.ratio)+"    "+mappingCents(c.deviation(),true)+
                    "    H "+heightText(c.ratio)+
                    "    ·    "+sourceText(c,lang);
                if(form.option(label,original && original->primary==c.ratio))page.ratio=nominalRatio(c.ratio);
            }
            form.endCombo();
        }
        gui::Row edit(form.numberRow(L("Ratio or Monzo")));
        const auto clear=edit.fromRight(68),alias=edit.fromRight(92),confirm=edit.fromRight(85);
        const auto fallback=!choices.empty()?nominalRatio(choices.front().ratio):std::string{};
        ui.textField("degree-ratio",edit.rest(),page.ratio,fallback.empty()?"5/4":fallback);
        const bool set=ui.button(L("Confirm"),confirm,gui::ButtonStyle::Accent,!page.ratio.empty() || !fallback.empty());
        const bool add=ui.button(L("Add alias"),alias,gui::ButtonStyle::Normal,original.has_value() && !page.ratio.empty());
        if(ui.button(L("Clear"),clear,gui::ButtonStyle::Normal,original.has_value())) {
            std::erase_if(s.spellings,[&](const auto &d){return !d.pending && d.degree==degree;});
            page.ratio.clear();page.error.clear();page.previewDirty=true;
        }
        if(set || add)try {
            const auto text=page.ratio.empty()?fallback:page.ratio;
            const auto interval=parseLinkInput(text);
            if(!interval || interval->cents || interval->factors.empty())throw std::invalid_argument("Enter a ratio or Monzo.");
            const auto reduced=reducedLink(*interval);
            if(reduced.factors.size()!=1)throw std::invalid_argument("Enter one reduced ratio.");
            rememberDegree(page,degree,reduced.factors.front(),add);
            page.ratio.clear();
        } catch(const std::exception &e){page.error=L(e.what());}
        if(original && !original->aliases.empty()) {
            std::string names;
            for(auto a:original->aliases)names+="   "+nominalRatio(a);
            form.valueRow(L("Aliases"),names);
        }
    }
    if(const auto it=std::ranges::find(display.spellings,true,&DegreeSpelling::pending);it!=display.spellings.end()) {
        gui::Row pending(form.row(24));
        const auto discard=pending.fromRight(120);
        ui.label(pending.rest(),std::string(L("Pending review"))+"   "+it->token+"   ~"+nominalRatio(it->primary),theme.yellow);
        if(ui.button(L("Discard"),discard) && !page.previewDirty) {
            s.spellings.erase(s.spellings.begin()+(it-display.spellings.begin()));
            page.previewDirty=true;
        }
    }
}
} // namespace
void AppShell::useRttDraft(MarkerDraft &draft,bool review) {
    auto page=*draft.mappingPage;
    auto &editor=*page.rtt;
    auto &s=page.settings;
    page.method=modeOf(editor.draft);
    page.constrained=editor.draft;
    page.basis=basisText(editor.draft);
    s.automatic=false;s.followRankGenerator=false;
    s.snap.preferredByRow.clear();s.snap.preferredByStep.clear();
    if(!page.primeEdited)s.snap.primeLimit=editor.draft.basis.back();
    page.previewDirty=true;page.preview.reset();page.scroll=0.;page.error.clear();
    auto proposed=prepareMapping(draft.value,page,s);
    if(review) {
        auto next=document_;
        auto marker=draft.value;
        marker.scaleGrid=page.grid;
        marker.mapping.set(s);
        auto trial=draft;trial.proposedMapping=std::move(proposed);
        if(!trial.editing)marker.id=newId();
        finishMarkerMapping(next,marker,trial);
        auto existing=std::ranges::find(next.markers,marker.id,&Marker::id);
        if(existing==next.markers.end())next.markers.push_back(std::move(marker));
        else *existing=std::move(marker);
        auto &impact=editor.impact.emplace();
        checkNominalChanges(next,document_,impact);
    } else {
        page.rtt.reset();
        *draft.mappingPage=std::move(page);
    }
    g().requestRedraw();
}
void AppShell::mappingPage(MarkerDraft &draft) {
    auto &page=*draft.mappingPage;
    if(page.rtt){rttEditor(draft);return;}
    auto &s=page.settings;
    auto &ui=g();
    bool open=true,apply=false;
    if(page.showAbout) {
        if(ui.beginModal("timeline-marker",L("About interval mapping"),700,510,&open)) {
            const auto content=ui.windowContent().shrink(12);
            const auto view=content.cutBottom(36);
            auto area=view;
            area.y=ui.beginScroll("mapping-about",view,page.aboutHeight,page.aboutScroll).y;
            area.w-=14.f;
            Form form(ui,area);
            form.wrapped(L("Off disables mapping here. Inherit uses the preceding mapping on this grid. Labels only shows ratios. Nominal links also let you confirm a ratio for a link."));
            form.wrapped(L("In 12 EDO, a major third spans 400 cents. A pure 5/4 spans 386.314 cents. ≈5/4 is a suggestion and ~5/4 is a confirmed spelling. Both keep the grid interval at 400 cents."));
            form.heading(L("Choosing a mapping"));
            form.wrapped(L("RTT constraints change nominal links. Tempering removes an interval from the mapping. Locks fix the tuning without changing rank. The keyboard grid stays as written."));
            form.wrapped(L("A Monzo lists prime exponents. A Val maps those primes to steps. For multiple generators, an RTT matrix maps each prime to generator counts."));
            form.wrapped(L("Rank-N Auto uses generator ratios or Monzos first. For missing identities, tolerance limits the error in cents. A JI subgroup allows integer products of its basis ratios and their inverses. Odd limit bounds the odd parts of the reduced numerator and denominator."));
            form.wrapped(L("Preview candidates, then check degree spellings before applying. Several ratios can map to the same step."));
            form.heading("XenWiki");
            gui::Row links(form.row(26));
            const auto link=[&](const char *title,const char *slug,float width) {
                const auto url=std::string("https://en.xen.wiki/w/")+slug;
                if(ui.button(title,links.next(width),gui::ButtonStyle::Normal,true,url) && !SDL_OpenURL(url.c_str()))
                    ui.setClipboard(url);
            };
            link("Regular temperament","Regular_temperament",180);
            link("Val","Val",76);
            link("Monzo","Monzo",98);
            link("Odd limit","Odd_limit",110);
            link("Just intonation","Just_intonation",132);
            gui::Row rttLinks(form.row(26));
            links=rttLinks;
            link("Comma basis","Comma_basis",138);
            link("Meantone","Meantone",120);
            link("Quarter-comma meantone","Quarter-comma_meantone",196);
            link("Tuning map","Tuning_map",134);
            ui.endScroll(true);
            if(page.aboutHeight!=form.used()){page.aboutHeight=form.used();ui.requestRedraw();}
            gui::Row footer(content.takeBottom(24));
            if(ui.button(L("Back"),footer.fromRight(110)) || ui.key(gui::Key::Escape))open=false;
        }
        ui.endModal();
        if(!open){page.showAbout=false;ui.requestRedraw();}
        return;
    }
    const bool teaching=guide_.open && guide_.markerLesson==MarkerLesson::Constraints && !guide_.observed;
    const float banner=teaching?70.f:0.f;
    const auto height=banner+(s.active()?std::clamp(page.height+168.f+(page.error.empty()?0.f:28.f),page.tab==0?338.f:410.f,610.f):206.f);
    if(ui.beginModal("timeline-marker",L("Interval mapping"),700,height,&open)) {
        if(ui.key(gui::Key::Escape))open=false;
        const auto bounds=ui.windowContent().shrink(12);
        const auto content=bounds.cutTop(banner);
        if(teaching)guideMarkerHeader(bounds.takeTop(banner),false);
        const std::string_view modes[]{L("Off"),L("Inherit"),L("Labels only"),L("Use for nominal links")};
        const auto priorUse=s.use;
        s.use=MappingUse(ui.segmented("mapping-use",content.takeTop(26),modes,int(s.use)));
        if(teaching && !guide_.armed && s.use!=MappingUse::Labels)
            guideMarkerCue(content.takeTop(26).cutLeft(content.w*.5f).takeLeft(content.w*.25f),
                           "Choose Labels only to explore ratios without retuning the notes.");
        if(s.use!=priorUse)page.previewDirty=true;
        if(s.use!=priorUse && s.use==MappingUse::Links && !page.snapEdited &&
           (subgroupMatch(page) || oddMatch(page) || page.method==Matrix))s.snap.gridOnly=true;
        auto view=content.cutTop(36).cutBottom(page.error.empty()?42.f:70.f);
        if(!s.active()) {
            ui.textWrapped(view,L(s.use==MappingUse::Inherit?
                "Use the preceding mapping on this marker's pitch grid. Local choices are not inherited.":
                "Disable interval mapping here. Existing exact pitch links are unchanged."),ui.theme().textDim);
        } else {
            const std::string_view tabs[]{L("Mapping"),L("Candidate limits"),L("Degree spellings")};
            const int tab=ui.segmented("mapping-tabs",view.takeTop(24),tabs,page.tab);
            if(teaching && !guide_.armed && tab!=0)
                guideMarkerCue(view.takeTop(24).takeLeft(view.w/3),"Choose Mapping to see the preset list.");
            if(page.tab!=tab) {page.tab=tab;page.scroll=0.;page.error.clear();page.previewDirty=true;}
            view=view.cutTop(35);
            const auto origin=ui.beginScroll("mapping-fields",view,page.height,page.scroll,0,nullptr,false);
            auto area=view;area.y=origin.y;
            if(page.height>view.h+.5f)area.w-=12.f;
            Form form(ui,area,158);
            form.stretchNumericFields();
            ui.pushId(std::uint64_t(page.tab));
            if(page.tab==0)mappingOptions(form,page,draft.value,language_,[&](gui::Rect box,bool menu){
                if(!teaching || guide_.armed || s.use!=MappingUse::Labels)return;
                if(!menu && box.y<view.y && !ui.down()){page.scroll=0;ui.requestRedraw();}
                guideMarkerCue(box,menu?"Choose Build from constraints at the very bottom. This opens a separate draft.":
                                        "Open Common mappings. The last entry opens the RTT editor.",menu);
            });
            else if(page.tab==1)mappingSearch(form,page,language_);
            else try {
                // Previewing a different basis must not discard an earlier choice.
                // Validate a copy, and keep the result stable until an edit.
                if(page.previewDirty || !page.preview) {
                    auto display=s;
                    const auto m=prepareMapping(draft.value,page,display);
                    page.preview=std::make_shared<NominalCandidates>(page.grid,document_.referenceHz,m,display,
                        extraChoices(linkSnap_),linkSnap_.settings.recentEnabled?std::span<const LinkCandidate>(recentLinks_):
                        std::span<const LinkCandidate>{},page.rank?&*page.rank:nullptr);
                    page.rows=page.preview->degrees();page.previewDirty=false;
                }
                degreeTable(form,page,language_);
            } catch(const std::exception &e){form.warning(L(e.what()));}
            ui.popId();
            ui.endScroll(true);
            if(std::abs(page.height-form.used())>.5f){page.height=form.used();ui.requestRedraw();}
        }
        auto footer=content.takeBottom(36);
        if(!page.error.empty())ui.label(content.takeBottom(66).takeTop(26),page.error,ui.theme().red);
        ui.dl().hline(footer.x,footer.right(),footer.y,ui.theme().separator);
        gui::Row buttons(footer.takeBottom(24));
        const auto cancelBox=buttons.fromRight(90);
        if(ui.button(L("Cancel"),cancelBox))open=false;
        apply=ui.button(L("Use mapping"),buttons.fromRight(137),gui::ButtonStyle::Accent,open);
        if(s.active() && page.tab!=2 && ui.button(L("Preview candidates"),buttons.next(170))) {
            page.error.clear();page.tab=2;page.scroll=0.f;page.previewDirty=true;
        }
        if(ui.button(L("About"),buttons.next(124),gui::ButtonStyle::Flat)) {
            page.showAbout=true;page.aboutScroll=0.f;ui.requestRedraw();
        }
        if(s.active() && page.tab==0) {
            const char *topic=page.method==Matrix?"Temperament_mapping_matrix":"Val";
            try {
                const auto m=mappingFor(draft.value,page);
                if(m.kind==MappingKind::Regular)topic=m.preset.empty()?"Temperament_mapping_matrix":temperamentWikiPage(m.preset);
                else if(m.kind==MappingKind::OddLimit)topic="Odd_limit";
                else if(generated(page))topic="Generator";
                else if(m.kind==MappingKind::Subgroup || !m.subgroup.empty())topic="Just_intonation_subgroup";
                else if(m.table())topic="Just_intonation";
            }catch(const std::exception &) {}
            const auto url=std::string("https://en.xen.wiki/w/")+topic;
            if(ui.button("XenWiki",buttons.next(92),gui::ButtonStyle::Flat,true,url) && !SDL_OpenURL(url.c_str()))
                ui.setClipboard(url);
        }
        if(s.active() && page.tab==2)ui.label(buttons.rest(),L("≈ suggestion    ~ confirmed"),ui.theme().textDim);
        if(teaching) {
            if(guide_.armed)guideMarkerCue(cancelBox,"Click Cancel to leave Interval mapping without applying the practice settings.");
            if(!guide_.popupCue && !guide_.cue.empty())markerGuideArrow(ui,guide_.cue);
            if(guide_.markerPrompt)ui.textWrapped(bounds.takeTop(banner).cutTop(27).cutBottom(5),
                L(guide_.markerPrompt),ui.theme().text,ui.theme().smallFont);
        }
    }
    ui.endModal();
    if(apply)try {
        if(s.active()) {
            auto committed=s;
            draft.proposedMapping=prepareMapping(draft.value,page,committed);
            s=std::move(committed);
        }
        else {s=MarkerMapping{.use=s.use};draft.proposedMapping.reset();}
        draft.value.mapping.set(s);draft.error.clear();open=false;
    } catch(const std::exception &e){page.error=L(e.what());}
    if(!open){draft.mappingPage.reset();ui.requestRedraw();}
}

bool AppShell::reviewMappingChange(Document &next,MarkerDraft &draft,bool direct,bool preview) {
    const auto previous=std::ranges::find(document_.markers,draft.value.id,&Marker::id);
    if(previous!=document_.markers.end()) {
        const auto &id=previous->mapping.get().scheme;
        if(!id.empty() && !referencedScheme(next,id,{}))
            std::erase_if(next.intervalMappings,[&](const auto &item){return item.id==id;});
    }
    if(!preview && !std::ranges::any_of(next.patterns,hasNominalLinks))return false;
    NominalImpact impact;
    checkNominalChanges(next,document_,impact);
    if(!preview && !impact.conflicts && impact.changes.empty() && impact.pitches.empty())return false;
    draft.review=std::make_shared<NominalChangeReview>(NominalChangeReview{document_,std::move(next),std::move(impact),direct});
    g().requestRedraw();
    return true;
}
void AppShell::mappingReview(MarkerDraft &draft) {
    auto &review=*draft.review;
    auto &impact=review.impact;
    auto &ui=g();
    bool open=true,apply=false,freeze=false,split=false;
    if(ui.beginModal("timeline-marker",L("Review pitch link changes"),724,460,&open)) {
        if(ui.key(gui::Key::Escape))open=false;
        const auto content=ui.windowContent().shrink(12);
        ui.label(content.takeTop(26),std::string(L("Following"))+"  "+std::to_string(impact.followed)+"      "+
            L("Changed")+"  "+std::to_string(impact.changes.size())+"      "+L("Frozen")+"  "+std::to_string(impact.frozen)+
            "      "+L("Conflicts")+"  "+std::to_string(impact.conflicts),impact.conflicts?ui.theme().yellow:ui.theme().accent);
        const auto area=content.cutTop(30).cutBottom(42);
        const auto view=ui.beginScroll("mapping-changes",area,review.height,review.scroll);
        auto inside=area.cutRight(14);inside.y=view.y;
        Form form(ui,inside);
        for(const auto &error:impact.issues)form.wrapped(error,ui.theme().red);
        for(const auto &detail:impact.closures)form.wrapped(detail,ui.theme().green);
        for(const auto &change:impact.changes) {
            form.separator();
            form.valueRow(change.pattern,mappingCents(change.before,false,6)+"    →    "+mappingCents(change.after,false,6));
            const auto binding=change.binding==NominalBinding::SourceOnset?"Source onset":
                change.binding==NominalBinding::Scheme?"Project mapping":"Target onset";
            form.dim(change.interval+"    ·    "+L(binding)+"    ·    "+change.description);
            for(const auto &where:change.instances)form.dim(where);
        }
        if(!impact.pitches.empty())form.heading(std::string(L("Affected pitches"))+"  ·  "+std::to_string(impact.pitches.size()));
        for(const auto &change:impact.pitches) {
            form.valueRow(change.pattern,std::to_string(change.beforeHz)+" Hz    →    "+std::to_string(change.afterHz)+" Hz");
            form.dim(change.description);
            for(const auto &where:change.instances)form.dim(where);
        }
        if(!impact.conflicts && impact.changes.empty() && impact.pitches.empty())form.dim(L("No remaining pitch changes."));
        ui.endScroll();
        if(review.height!=form.used()){review.height=form.used();ui.requestRedraw();}
        gui::Row actions(content.takeBottom(25));
        if(ui.button(L("Cancel"),actions.fromRight(88)))open=false;
        apply=ui.button(L("Apply"),actions.fromRight(112),gui::ButtonStyle::Accent,open && !impact.conflicts);
        freeze=ui.button(L("Freeze affected links"),actions.next(178),gui::ButtonStyle::Normal,
                         !impact.changes.empty() || impact.conflicts>0);
        if(!impact.sharedPatterns.empty())split=ui.button(L("Split shared patterns"),actions.next(178));
    }
    ui.endModal();
    try {
        if(freeze || split) {
            auto next=review.next;
            if(freeze)freezeNominalLinks(next,review.original,true);
            if(split)for(const auto &id:impact.sharedPatterns)splitNominalPlacements(next,id);
            checkNominalChanges(next,review.original,impact);
            review.next=std::move(next);review.scroll=0.f;ui.requestRedraw();
        }
        if(apply) {
            if(review.original!=document_)throw std::invalid_argument("The project changed. Reopen the marker.");
            validate(review.next);
            if(document_!=review.next) {
                auto before=std::move(document_);
                document_=std::move(review.next);
                changed(before);
            }
            markerDraft_.reset();ui.requestRedraw();return;
        }
    } catch(const std::exception &e) {
        impact.issues.push_back(L(e.what()));++impact.conflicts;ui.requestRedraw();
    }
    if(!open) {
        if(review.direct)markerDraft_.reset();
        else draft.review.reset();
        ui.requestRedraw();
    }
}
} // namespace cw
