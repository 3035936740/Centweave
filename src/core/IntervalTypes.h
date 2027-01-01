// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include "core/TuningRatio.h"
#include <map>
#include <memory>
#include <string>
#include <vector>

namespace cw {
// Schemes are project resources. The marker owns its spelling choices and
// snap preferences, never a generated list of candidate approximations.
enum class MappingKind { Edo, Regular, Table, Subgroup, OddLimit };
enum class RttLockKind { Current, Pure, Entered };
struct RttLock {
    std::string interval;
    RttLockKind kind=RttLockKind::Current;
    double cents=0.;
    std::string expression; // Entered value, including EDO fractions.
    bool operator==(const RttLock &) const=default;
};
struct RttConstraints {
    // Keep each authored equation, including dependent equations, for removal.
    std::vector<std::string> commas;
    std::vector<RttLock> locks;
    std::vector<std::string> watches;
    std::string preserve="3/2";
    bool operator==(const RttConstraints &) const=default;
};
struct IntervalMapping {
    std::string id, name;
    MappingKind kind=MappingKind::Edo;
    std::vector<int> basis{2,3,5,7};
    int divisions=0;
    std::vector<int> val;
    std::string wart, preset;
    // Ordered rational columns replace prime coordinates. basis then indexes support only.
    std::string subgroup;
    std::vector<int> basisWarts;
    std::vector<std::vector<int>> matrix;
    std::vector<double> generators;
    // In a Rank-N table, a blank entry uses the scale axis as written.
    // In a custom RTT these are the preimages of P, G1, ... in row order.
    std::vector<std::optional<TuningRatio>> rankRatios;
    // The mapping basis can contain extra primes needed by an authored
    // generator. Only search the subgroup the user actually selected.
    std::vector<int> rankSearchBasis;
    std::optional<RttConstraints> constraints;
    const std::vector<int> &searchBasis() const {return rankSearchBasis.empty()?basis:rankSearchBasis;}
    bool table() const {return kind!=MappingKind::Edo && kind!=MappingKind::Regular;}
    bool operator==(const IntervalMapping &) const=default;
};
struct DegreeSpelling {
    int degree=0;
    std::string token;
    TuningRatio primary{1,1};
    std::vector<TuningRatio> aliases;
    bool pending=false;
    bool operator==(const DegreeSpelling &) const=default;
};
struct GridSnap {
    bool gridOnly=false,autoLabel=true,requireRatio=false,showAlternatives=true;
    int primeLimit=7,oddLimit=31;
    double maxTenneyHeight=12;
    std::optional<double> maxDeviationCents;
    double recognitionCents=2.5;
    bool includeSources=true;
    // Optional intersection with a user-selected set of octave classes.
    // Empty means unrestricted. This never changes an authored identity.
    std::vector<int> primeSubset;
    std::string subgroupSubset;
    std::vector<TuningRatio> ratioSubset;
    std::map<int,TuningRatio> preferredByStep;
    // A table choice is contextual. From, to and period displacement
    // distinguish rows with identical pitches from different spellings.
    std::map<std::string,TuningRatio> preferredByRow;
    bool operator==(const GridSnap &) const=default;
};
enum class MappingUse { Off, Inherit, Labels, Links };
struct MarkerMapping {
    MappingUse use=MappingUse::Off;
    std::string scheme;
    bool automatic=false;
    // Follow the builder's period and all generator sizes, preserving the mapping.
    bool followRankGenerator=false;
    GridSnap snap;
    std::vector<DegreeSpelling> spellings;
    std::string fingerprint,period;
    bool active() const {return use==MappingUse::Labels || use==MappingUse::Links;}
    bool operator==(const MarkerMapping &) const=default;
};
// Marker copies are frequent (projected ruler, history, preview). Immutable
// values keep the grid/table out of that hot path and out of legacy markers.
class StoredMarkerMapping {
    std::shared_ptr<const MarkerMapping> data_;
public:
    const MarkerMapping &get() const {
        static const MarkerMapping empty;
        return data_?*data_:empty;
    }
    explicit operator bool() const noexcept {return bool(data_);}
    void set(MarkerMapping m) {
        data_=m==MarkerMapping{}?nullptr:std::make_shared<const MarkerMapping>(std::move(m));
    }
    bool operator==(const StoredMarkerMapping &o) const {return data_==o.data_ || get()==o.get();}
};
enum class NominalBinding { TargetOnset, SourceOnset, Scheme, Fixed };
struct TableBinding {
    std::string fingerprint;
    int from=0,to=0,periods=0;
    // For a generator-derived link, keep the signed route even when
    // multiple paths currently sound alike. An ordinary table leaves it empty.
    std::vector<int> rankSteps;
    bool operator==(const TableBinding &) const=default;
};
struct NominalLink {
    NominalBinding binding=NominalBinding::TargetOnset;
    std::string scheme; // explicit project mapping, or source description when fixed
    std::optional<TableBinding> table;
    bool gridBound=false,primary=false;
    // Runtime result before the user's explicit cents correction. Dynamic
    // mappings are rebuilt on load. Only frozen links persist this value.
    double mappedCents=0.;
    bool operator==(const NominalLink &) const=default;
};
} // namespace cw
