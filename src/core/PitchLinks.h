// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include "core/Model.h"
#include <cmath>
#include <functional>
#include <span>

namespace cw {
bool hasPitchLinks(const Pattern &);
std::vector<std::size_t> pitchLinkComponents(const Pattern &);
bool isPitchLinked(const Pattern &,std::string_view note);
double pitchLinkCents(const PitchLinkInterval &);
double pitchLinkedFrequency(double sourceHz,const PitchLinkInterval &);
TuningRatio nearestPitchLinkRatio(double cents);
std::optional<TuningRatio> parsePitchLinkRatio(std::string_view text,bool inverse);
std::string pitchLinkLabel(const PitchLinkInterval &,bool arrows=true);
// A path between two endpoints is independent of the reference used for display.
struct PitchLinkPath {
    PitchLinkInterval interval;
    bool includesCents=false;
};
struct PitchLinkClosure {
    PitchLinkInterval residual;
    bool measured=false, consistent=false;
};
PitchLinkClosure pitchLinkClosure(const PitchLinkPath &,const PitchLinkInterval &candidate);

// Owned input for a background analysis. No audio, expression curves, MIDI
// events or references into the editable document cross the thread boundary.
struct PitchLinkSnapshot {
    struct Node {
        std::string id;
        Beat start;
        Pitch pitch;
        std::vector<PitchLink> pitchLinks;
    };
    std::vector<Node> notes;
    explicit PitchLinkSnapshot(const Pattern &);
    bool matches(const Pattern &) const;
};

// An unrepresentable prefix has neither a fraction nor cached prime powers.
struct PitchLinkPrefix {
    TuningRatio ratio{1,1};
    std::vector<std::pair<int,int>> powers;
    bool stored() const {return ratio.numerator || !powers.empty();}
    bool operator==(const PitchLinkPrefix &) const=default;
};
// One immutable, source-rooted index per gesture. No note pointers survive an edit.
class PitchLinkPaths {
    struct Step {
        std::size_t parent;
        PitchLinkPrefix prefix;
        double offset=0.;
        std::size_t first=0,last=0;
        bool includesCents=false;
    };
    std::vector<Step> steps_;
    std::vector<TuningRatio> suffixFactors_;
public:
    std::size_t source, reference;
    PitchLinkInterval fromReference;
    PitchLinkPaths(const Pattern &,std::size_t source,double referenceHz,
                   std::optional<std::size_t> replacing={},std::string_view referenceNote={});
    PitchLinkPaths(const PitchLinkSnapshot &,std::size_t source,double referenceHz,
                   std::optional<std::size_t> replacing={},std::string_view referenceNote={});
    bool contains(std::size_t target) const;
    std::optional<PitchLinkPath> to(std::size_t target) const;
    std::vector<std::size_t> route(std::size_t target) const;
};

inline PitchLinkInterval resolvedInterval(const PitchLink &link) {
    return link.nominal?PitchLinkInterval{{},link.nominal->mappedCents+link.interval.cents}:link.interval;
}
void setPitchLink(Pattern &,std::string_view source,std::string_view target,
                  PitchLinkInterval,double referenceHz,PitchLinkEndpoints = {},std::optional<NominalLink> = {},
                  bool keepTarget=false);
void solveNominalComponents(Pattern &,double referenceHz,const Pattern *before=nullptr);
void removePitchLink(Pattern &,std::string_view source,std::string_view target);
void selectPitchLinkAnchors(Pattern &);
inline bool canRestoreLinkedPitch(const PitchLink &link) {
    return !link.interval.factors.empty() && std::abs(link.interval.cents)>0.00001;
}
bool restoreLinkedPitch(Pattern &,std::string_view target,std::string_view source,double referenceHz);
void remapPitchLinks(Note &,const std::function<std::string(std::string_view)> &);
void reconcilePitchLinks(Pattern &,const Pattern &before,double referenceHz);
void validatePitchLinks(const Pattern &,double referenceHz);
bool transposePitchSelection(Pattern &,std::span<const std::string_view> selection,
                             const PitchLinkInterval &,double referenceHz);
// Applies an absolute gesture from its starting snapshot. Beat delta is exact.
bool movePitchLinkedSelection(Pattern &,const Pattern &before,std::span<const std::string_view> selection,
                              Beat delta,double frequencyRatio,double referenceHz);
bool movePitchLinkedNote(Pattern &,const Pattern &before,std::string_view note,
                         Beat delta,double frequencyRatio,double referenceHz);
}
