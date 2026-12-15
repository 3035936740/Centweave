// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include "core/PitchLinks.h"

namespace cw {
std::optional<PitchLinkInterval> parseLinkInput(std::string_view);
PitchLinkInterval reducedLink(const PitchLinkInterval &);
std::string linkInput(const PitchLinkInterval &);
PitchLinkInterval directedLink(PitchLinkInterval,bool down);
std::span<const TuningRatio> pitchLinkSeeds();

struct LinkPower {
    std::string ratio="3/2",first="-12",last="12",step="1";
    bool operator==(const LinkPower &) const=default;
};
struct LinkSnapSettings {
    bool prompt=false,off=false,ratios=true,cents=false,markers=false,only=false;
    bool primeEnabled=false,oddEnabled=false,subgroupEnabled=false,powersEnabled=false;
    bool recentEnabled=false;
    std::string custom,step="50",distance="0",hysteresis="0";
    std::string prime="5",odd="9",subgroup="2.3.7";
    std::string minExponent="-12",maxExponent="12",height="12",numerator,denominator,range;
    std::string reduction="none";
    bool keepOriginal=false;
    std::vector<LinkPower> generators{{}};
    bool operator==(const LinkSnapSettings &) const=default;
};
enum LinkSource : unsigned {
    LinkPreset=1, LinkCustom=2, LinkPrime=4, LinkOdd=8, LinkSubgroup=16,
    LinkPowers=32, LinkCentGrid=64, LinkScaleMarker=128, LinkRecent=256
};
struct LinkCandidate {
    double cents;
    PitchLinkInterval interval;
    unsigned sources=0, foldedSources=0;
};
struct LinkSnapCache {
    LinkSnapSettings settings;
    double step=50,distance=0,hysteresis=0;
    std::vector<LinkCandidate> choices;
    // Only current-period mode needs the precomputed space across marker changes.
    std::vector<LinkCandidate> fixed, unprojected;
    std::string periodKey;
    bool missingPeriod=false;
};
LinkSnapCache buildLinkSnap(const LinkSnapSettings &);
void selectLinkPeriod(LinkSnapCache &,const TuningScale &);
std::string linkMonzoText(TuningRatio);
struct LinkMarkerGrid {
    PatternPitchGrid grid;
    TuningSnapGrid snap;
    std::vector<double> degrees;
    double reference;
    LinkMarkerGrid(const Document &,const PatternPitchGrid &);
    LinkCandidate nearest(double source,double desired) const;
};
struct LinkSnapResult {
    PitchLinkInterval interval;
    bool snapped=false,missingMarker=false;
    unsigned sources=0;
};
LinkSnapResult snapLink(const LinkSnapCache &,double source,double desired,const LinkMarkerGrid *,
                        bool bypass,const PitchLinkInterval *previous=nullptr,
                        std::span<const LinkCandidate> recent={});
std::vector<LinkCandidate> linkPreview(const LinkSnapCache &,double sourceHz,const LinkMarkerGrid *,
                                       std::span<const LinkCandidate> recent={});
void saveLinkSnap(const std::filesystem::path &,const LinkSnapSettings &);
LinkSnapCache loadLinkSnap(const std::filesystem::path &);
}
