// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include "core/PitchLinks.h"

namespace cw {
std::optional<PitchLinkInterval> parseLinkInput(std::string_view);
// In a dedicated Monzo field a single integer is the exponent of 2.
// In mixed interval fields bare numbers keep their usual meaning in cents.
std::optional<TuningRatio> parseMonzoRatio(std::string_view);
std::string monzoInput(TuningRatio);
PitchLinkInterval reducedLink(const PitchLinkInterval &);
std::string linkInput(const PitchLinkInterval &);
PitchLinkInterval directedLink(PitchLinkInterval,bool down);
std::span<const TuningRatio> pitchLinkSeeds();

struct LinkPower {
    std::string ratio="3/2",first="-12",last="12",step="1";
    bool operator==(const LinkPower &) const=default;
};
enum class AdaptiveAnchor { First, Common, Bass, Manual };
enum class AdaptiveComma { Preserve, Offer, Auto, Limit };
enum class AdaptiveSustain { Hold, Instant, Smooth };
struct AdaptiveSettings {
    AdaptiveAnchor anchor=AdaptiveAnchor::Common;
    AdaptiveComma comma=AdaptiveComma::Preserve;
    AdaptiveSustain sustain=AdaptiveSustain::Hold;
    double maxShift=50.,heightWeight=2.,pitchWeight=1.,stability=1.,memoryBeats=4.,smoothMs=60.,maxDrift=30.;
    bool transfer=true,resetDisconnected=false;
    bool links=true,anchors=true,commas=true,accumulated=true,offsets=true,pulse=true,conflicts=true;
    bool operator==(const AdaptiveSettings &) const=default;
};
void validateAdaptiveSettings(const AdaptiveSettings &);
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
    bool offerComma=false,highlightComma=false;
    std::string maxComma="0";
    bool adaptiveMode=false;
    AdaptiveSettings adaptive;
    bool operator==(const LinkSnapSettings &) const=default;
};
enum LinkSource : unsigned {
    LinkPreset=1, LinkCustom=2, LinkPrime=4, LinkOdd=8, LinkSubgroup=16,
    LinkPowers=32, LinkCentGrid=64, LinkScaleMarker=128, LinkRecent=256,
    LinkExistingPath=512, LinkExpectedRatio=1024, LinkPeriodReturn=2048, LinkEarlierReturn=4096, LinkGenerator=8192
};
struct LinkCandidate {
    double cents;
    PitchLinkInterval interval;
    unsigned sources=0, foldedSources=0;
};
struct LinkSnapCache {
    LinkSnapSettings settings;
    double step=50,distance=0,hysteresis=0,maxComma=0;
    std::vector<LinkCandidate> choices;
    // Only current-period mode needs the precomputed space across marker changes.
    std::vector<LinkCandidate> fixed, unprojected;
    std::string periodKey;
    bool missingPeriod=false;
    // Derived from the exact candidates. Never serialized as another setting.
    std::vector<int> correctionPrimes;
};
std::vector<int> linkCorrectionPrimes(const LinkSnapCache &,std::span<const LinkCandidate> recent={});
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
    // A source can be off-grid yet exactly linked to a degree on the active grid.
    PitchLinkInterval viaReference(double source,const PitchLinkInterval &measured,
                                   const PitchLinkPath &toReference) const;
};
struct LinkSnapResult {
    PitchLinkInterval interval;
    bool snapped=false,missingMarker=false;
    unsigned sources=0;
    std::optional<PitchLinkInterval> markerTarget;
};
// Temporary alternatives for one ordinary snap. These never enter LinkSnapCache::choices.
struct LinkCompensation {
    PitchLinkInterval correction, result, product, residual;
    double cents=0.;
    unsigned sources=0;
    bool measured=false, outsideSpace=false;
    std::string_view name;
    bool operator==(const LinkCompensation &) const=default;
};
// A display label only, never a source of candidate intervals.
std::string_view commaName(const PitchLinkInterval &);
const char *commaSizeLabel(double cents,bool named);
std::string commaCents(double cents);
struct LinkCompensations {
    bool conflict=false;
    std::vector<LinkCompensation> choices;
    void markSpace(const LinkSnapCache &);
};
// All math inputs are values. Only the final space annotation needs the live
// candidate table, which can change as the pointer crosses a period marker.
struct LinkCompensationQuery {
    PitchLinkInterval candidate;
    std::optional<PitchLinkInterval> marker,expected;
    double maximum=0.;
    std::string returnToken;
    double returnCents=0.,returnRadius=0.;
    bool operator==(const LinkCompensationQuery &) const=default;
    LinkCompensations continuePath(const PitchLinkPaths &,const PitchLinkSnapshot &,double referenceHz) const;
    LinkCompensations calculate(const PitchLinkPath *path,const PitchLinkPath *toReference=nullptr) const;
};
LinkCompensations linkCompensations(const LinkSnapCache &,const PitchLinkInterval &candidate,
                                   const PitchLinkPath *path,const PitchLinkInterval *marker,
                                   const PitchLinkInterval *expected,bool bypass=false);
LinkSnapResult snapLink(const LinkSnapCache &,double source,double desired,const LinkMarkerGrid *,
                        bool bypass,const PitchLinkInterval *previous=nullptr,
                        std::span<const LinkCandidate> recent={});
std::vector<LinkCandidate> linkPreview(const LinkSnapCache &,double sourceHz,const LinkMarkerGrid *,
                                       std::span<const LinkCandidate> recent={},std::optional<double> cycleCentre={});
std::string linkRecipe(const LinkSnapSettings &,std::span<const LinkCandidate> recent={});
LinkSnapSettings readLinkRecipe(std::string_view,std::vector<LinkCandidate> *recent=nullptr);
void saveLinkSnap(const std::filesystem::path &,const LinkSnapSettings &);
LinkSnapCache loadLinkSnap(const std::filesystem::path &);
}
