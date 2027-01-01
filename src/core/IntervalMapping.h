// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include "core/Subgroup.h"
#include "core/PitchLinkSnap.h"
#include "core/TuningMonzo.h"
#include <cmath>

namespace cw {
namespace rankScale {struct Recipe; class Paths;}
constexpr double mappingPrecision=1.e-5;
// Absorb only floating-point noise. A recognition tolerance is not equality.
constexpr double ratioEqualityCents=1.e-7;
std::vector<int> mappingPrimes(int limit);
std::vector<int> parseMappingNumbers(std::string_view);
std::string mappingNumbers(std::span<const int>,std::string_view separator=" ");
int mappingEdo(const PatternPitchGrid &);
IntervalMapping edoMapping(int divisions,std::vector<int> basis={2,3,5,7},std::string_view wart={},
                           std::vector<int> explicitVal={});
IntervalMapping subgroupEdo(int n,const RationalBasis &,std::string_view wart={},
                            std::vector<int> explicitVal={},std::vector<int> warts={});
std::string basisText(const IntervalMapping &);
std::optional<std::vector<int>> mappingCoordinates(const IntervalMapping &,const PrimeMonzo &);
IntervalMapping regularMapping(std::string_view preset,std::span<const std::string> params={});
IntervalMapping tableMapping(MappingKind,std::vector<int> basis);
PatternPitchGrid intervalPitchGrid(const Marker &);
double suggestedMatchTolerance(const PatternPitchGrid &);
void validateMapping(const IntervalMapping &);
const IntervalMapping *findMapping(const Document &,std::string_view id);
bool hasIntervalMappings(const Document &);
PrimeMonzo linkMonzo(const PitchLinkInterval &);
std::optional<TuningRatio> shiftRatio(TuningRatio,int octaves);
std::vector<TuningRatio> parseRatioSubset(std::string_view);
struct MappingImage {
    std::vector<std::int64_t> coordinates;
    double cents=0.;
    bool zero() const {return std::ranges::all_of(coordinates,[](auto v){return v==0;});}
};
MappingImage mapInterval(const IntervalMapping &,const PrimeMonzo &);
std::string mappingFingerprint(const PatternPitchGrid &);
std::string degreeToken(const PatternPitchGrid &,int degree);
std::optional<PrimeMonzo> periodMonzo(const MarkerMapping &,double periodCents,int cycles);
const DegreeSpelling *confirmedDegree(const MarkerMapping &,int degree);
void reconcileSpellings(MarkerMapping &,const PatternPitchGrid &);
void validateMappingSettings(const MarkerMapping &,const PatternPitchGrid &,const IntervalMapping &);
// Inheritance selects the earlier mapping resource, never its old pitch grid.
struct MappingLocation {
    const Marker *rule=nullptr,*grid=nullptr;
};
MappingLocation mappingLocation(const Document &,std::string_view pattern,std::string_view channel,double localBeat,double songBeat);
// Own combined markers for the duration of one view/export pass. Without
// inheritance the returned marker is the document's own, with no allocation.
class MappingView {
    std::map<std::pair<const Marker *,const Marker *>,Marker> inherited_;
public:
    const Marker *at(const Document &,std::string_view pattern,std::string_view channel,double localBeat,double songBeat);
};
struct MappingPosition {
    int degree=0,period=0;
    double cents=0.;
};
struct MappingGrid {
    // All cents relative to project A4. Keyboard mappings are bounded.
    double root=0.,period=0.;
    bool bounded=false;
    std::vector<MappingPosition> rows;
    // Canonical pitch order also covers tables with descending or compound entries.
    std::vector<MappingPosition> folded;
    std::string fingerprint;
    MappingGrid(const PatternPitchGrid &,double referenceHz);
    std::optional<MappingPosition> match(double cents) const;
    std::vector<MappingPosition> adjacentRows(double cents) const;
    std::optional<MappingPosition> position(int degree,int periods) const;
    bool contains(double cents) const;
};
std::string rowPreference(const TableBinding &);
struct NominalCandidate {
    TuningRatio ratio{1,1};
    unsigned sources=0;
    double just=0.,mapped=0.,residual=0.;
    bool preferred=false,confirmed=false;
    std::vector<int> rankSteps;
    double deviation() const {return mapped-just;}
    bool matchesJust() const {return std::abs(deviation()+residual)<=ratioEqualityCents;}
    bool named() const {return confirmed || preferred;}
};
struct NominalSnapResult {
    bool snapped=false;
    double target=0.,delta=0.,distance=0.;
    std::optional<int> steps;
    std::optional<TableBinding> table;
    std::vector<NominalCandidate> choices;
    std::optional<std::size_t> automatic() const;
    std::optional<TableBinding> binding(std::size_t choice) const;
};
class NominalCandidates {
    IntervalMapping mapping_;
    MarkerMapping settings_;
    MappingGrid grid_;
    std::vector<NominalCandidate> octave_;
    std::shared_ptr<const rankScale::Paths> paths_;
    double octaveCents_=1200.;
public:
    NominalCandidates(const PatternPitchGrid &,double referenceHz,const IntervalMapping &,const MarkerMapping &,
                      std::span<const LinkCandidate> extra={},std::span<const LinkCandidate> recent={},const rankScale::Recipe *recipe=nullptr);
    const auto &grid() const {return grid_;}
    const auto &settings() const {return settings_;}
    const auto &mapping() const {return mapping_;}
    const rankScale::Paths *paths() const {return paths_.get();}
    NominalSnapResult identify(double source,double target) const;
    NominalSnapResult nearest(double source,double desired,double distance=0.,double hysteresis=0.,
                              std::optional<double> previous={}) const;
    std::vector<NominalSnapResult> degrees() const;
};
struct MappingOnset {
    const Marker *marker=nullptr;
    const Clip *clip=nullptr;
    double songBeat=0.;
    unsigned repeat=0;
    const Marker *grid=nullptr;
    const Marker *pitchMarker() const {return grid?grid:marker;}
};
MappingOnset mappingOnset(const Document &,const Pattern &,const Note &,const Clip *,unsigned repeat);
struct LinkResolution {
    MappingImage image;
    std::string name;
    int divisions=0;
    std::optional<TableBinding> table;
    std::vector<std::string> instances;
    bool inGrid=true;
};
LinkResolution resolveNominal(const Document &,const Pattern &,const Note &source,const Note &target,
                               const PitchLinkInterval &,const NominalLink &,const MappingOnset *only=nullptr);
std::vector<TableBinding> tableTargets(const MappingGrid &,const MarkerMapping &,double source,
                                      const PitchLinkInterval &,const rankScale::Paths *paths=nullptr);
struct NominalImpact {
    struct Change {
        std::string pattern,source,target;
        double before=0.,after=0.;
        std::vector<std::string> instances;
        std::string interval;
        NominalBinding binding=NominalBinding::TargetOnset;
        std::string description; // Display only. Never a replacement for either note ID.
    };
    struct PitchChange {
        std::string pattern,channel,id;
        double beforeHz,afterHz;
        std::vector<std::string> instances;
        std::string description;
    };
    std::vector<PitchChange> pitches;
    int frozen=0,followed=0,conflicts=0;
    std::vector<Change> changes;
    std::vector<std::string> issues;
    std::vector<std::string> sharedPatterns;
    std::vector<std::string> closures;
};
bool hasNominalLinks(const Pattern &);
void setNominalLink(Document &,Pattern &,std::string_view source,std::string_view target,
                    PitchLinkInterval,NominalLink,PitchLinkEndpoints={},bool keepTarget=false);
void checkNominalGrid(const Document &,const Pattern &,const Note &target,double targetHz);
void freezeNominalLinks(Document &,const Document &before,bool conflictsOnly=false);
void splitNominalPlacements(Document &draft,std::string_view pattern);
void refreshNominalLinks(Document &,const Document *before=nullptr,NominalImpact *impact=nullptr,bool loading=false);
void validateIntervalMappings(const Document &);
void validateResolvedLinks(const Document &);
bool checkNominalChanges(Document &draft,const Document &before,NominalImpact &);
Document fixedIntervalCopy(const Document &);
std::string nominalLabel(const PitchLink &,bool arrows=true,bool expandFjs=false);
} // namespace cw
