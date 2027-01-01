// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include "core/IntervalMapping.h"
#include "core/Localization.h"
#include "core/RankScale.h"

namespace cw {
struct RttEditor;
// Separate UI drafts from the persisted scheme and from the active snap
// cache. Cancelling a dialog must never modify the project's spelling table.
struct NominalMarkerDraft {
    PatternPitchGrid grid;
    MarkerMapping settings;
    std::optional<IntervalMapping> original;
    std::shared_ptr<RttEditor> rtt;
    std::optional<IntervalMapping> constrained;
    std::optional<rankScale::Recipe> rank;
    int method=0,tab=0,row=0,page=0;
    std::string basis="2.3.5.7",val,wart,ratio,error,subset,primeSubset;
    // Only explicit RTT choices own an override. Automatic follows the builder.
    std::vector<double> generators;
    std::vector<std::string> identities,rttIdentities,matrix;
    std::string rankBasis,boundBasis,boundRank;
    std::vector<int> basisWarts;
    bool oddFallback=false;
    bool showAbout=false;
    float aboutScroll=0.f,aboutHeight=450.f;
    struct MatchOptions {
        std::string basis;
        int primeLimit,oddLimit;
        double tolerance;
        bool primeEdited;
    };
    std::optional<MatchOptions> matches[3]; // Val/RTT, subgroup, odd limit
    bool snapEdited=false,previewDirty=true,primeEdited=false;
    bool ambiguous=false,limitDeviation=false;
    double deviation=15.;
    float height=470.f,scroll=0.f;
    std::shared_ptr<const NominalCandidates> preview;
    std::vector<NominalSnapResult> rows;
};
struct NominalChangeReview {
    Document original,next;
    NominalImpact impact;
    bool direct=false;
    float height=200.f,scroll=0.f;
};
struct NominalLinkDraft {
    bool enabled=false,primary=false,gridBound=false,remember=false,confirmed=false;
    bool choosing=false,gridCents=false,requireRatio=false,expanded=false;
    bool edited=false;
    int binding=0,freezeFrom=0,tableIndex=0,choice=-1;
    std::string scheme,markerId,error;
    bool showAlternatives=true;
    std::optional<double> displayedCents;
    std::optional<NominalLink> original;
    std::optional<TableBinding> table;
    std::optional<NominalSnapResult> snap;
    // Reuse the marker's finite grid and route index while editing a ratio.
    struct Targets {
        std::shared_ptr<const NominalCandidates> candidates;
        double source=0.;
        PitchLinkInterval input;
        std::vector<TableBinding> rows;
    };
    std::optional<Targets> targets;
    double correction=0.;
};
struct NominalGridCache {
    std::string marker;
    double reference=0.;
    StoredMarkerMapping settings;
    std::optional<PatternPitchGrid> sourceGrid;
    bool scaleSnap=false,scaleFold=false;
    std::optional<ScaleBuildSource> recipe;
    IntervalMapping mapping;
    LinkSnapSettings options;
    std::vector<PitchLinkInterval> recent;
    std::shared_ptr<const NominalCandidates> candidates;
    std::vector<NominalSnapResult> labels;
    // Cache directed intervals, not just target degrees. The same target
    // can have different labels depending on the source note and octave.
    std::map<std::pair<double,double>,std::optional<NominalCandidate>> linkLabels;
    std::string fixedLinkLabel(double source,double target,bool arrows);
    std::shared_ptr<NominalGridCache> older;
    std::string error;
};
std::string mappingCents(double,bool sign=false,int decimals=3);
std::string mappingDiagnostic(const char *message,const Language &);
std::string nominalRatio(TuningRatio);
std::string displayedRatio(TuningRatio,double actualCents,bool confirmed);
} // namespace cw
