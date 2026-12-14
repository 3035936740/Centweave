// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include "core/Model.h"
#include <cmath>
#include <functional>
#include <span>

namespace cw {
bool hasPitchLinks(const Pattern &);
bool isPitchLinked(const Pattern &,std::string_view note);
double pitchLinkCents(const PitchLinkInterval &);
double pitchLinkedFrequency(double sourceHz,const PitchLinkInterval &);
TuningRatio nearestPitchLinkRatio(double cents);
std::optional<TuningRatio> parsePitchLinkRatio(std::string_view text,bool inverse);
std::string pitchLinkLabel(const PitchLinkInterval &,bool arrows=true);
void setPitchLink(Pattern &,std::string_view source,std::string_view target,
                  PitchLinkInterval,double referenceHz,PitchLinkEndpoints = {});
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
