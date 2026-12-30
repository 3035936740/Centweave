// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include "core/IntervalTypes.h"
#include <span>
#include <string_view>

namespace cw {
// Use an octave as G1. Rows are expressed in the displayed generators,
// not in the primes used as generators in some of the wiki matrices.
// Each mapping is checked against its commas and generator unit vectors.
struct ReferenceGenerator {const char *ratio;double cents;};
struct ReferenceTemperament {
    const char *id,*name,*wikiPage;
    std::vector<ReferenceGenerator> generators;
    std::vector<int> basis;
    std::vector<std::vector<int>> matrix;
    std::vector<TuningRatio> commas;
};
inline std::span<const ReferenceTemperament> referenceTemperaments() {
    // CWE reference tunings at the precision published for this subgroup.
    // Use the overview value where the family table lists only other tunings.
    static const ReferenceTemperament entries[]{
        // https://en.xen.wiki/w/Meantone_family#Meantone
        {"meantone","Meantone (5-limit)","Meantone_family#Meantone",{{"3/2",696.6512}},
         {2,3,5},{{1,1,0},{0,1,4}},{{81,80}}},
        // https://en.xen.wiki/w/Marvel_family#Undecimal_marvel
        {"undecimal-marvel","Undecimal Marvel","Marvel_family#Undecimal_marvel",{{"3/2",700.6048},{"5/4",383.4538}},
         {2,3,5,7,11},{{1,1,2,1,5},{0,1,0,2,-1},{0,0,1,2,-3}},{{225,224},{385,384}}},
        // https://en.xen.wiki/w/Porcupine
        {"porcupine","Porcupine","Porcupine",{{"10/9",163.}},
         {2,3,5,7,11},{{1,2,3,2,4},{0,-3,-5,6,-4}},{{250,243},{55,54},{64,63},{100,99}}},
        // https://en.xen.wiki/w/Magic_family#Septimal_magic
        {"magic","Magic","Magic_family#Septimal_magic",{{"5/4",380.4576}},
         {2,3,5,7},{{1,0,2,-1},{0,5,1,12}},{{3125,3072},{225,224},{245,243}}},
        // https://en.xen.wiki/w/Sensipent_family#Sensi — 2.3.5.7.13 (Sensation), not the 11-limit Sensor.
        {"sensi","Sensi","Sensipent_family#Sensi",{{"9/7",443.3581}},
         {2,3,5,7,13},{{1,-1,-1,-2,0},{0,7,9,13,10}},{{126,125},{245,243},{91,90},{169,168}}},
        // https://en.xen.wiki/w/Orwell
        {"orwell","Orwell","Orwell",{{"7/6",271.5}},
         {2,3,5,7,11},{{1,0,3,1,3},{0,7,-3,8,2}},{{225,224},{1728,1715},{99,98},{121,120},{176,175}}}
    };
    return entries;
}
inline const ReferenceTemperament *referenceTemperament(std::string_view id) {
    for(const auto &p:referenceTemperaments())if(id==p.id)return &p;
    return nullptr;
}
inline const char *temperamentWikiPage(std::string_view id) {
    if(const auto *ref=referenceTemperament(id))return ref->wikiPage;
    if(id=="marvel")return "Marvel_family#Marvel";
    if(id=="septimal-meantone")return "Meantone_family#Septimal_meantone";
    if(id=="quarter-comma")return "Quarter-comma_meantone";
    if(id=="third-comma")return "1/3-comma_meantone";
    if(id=="two-sevenths-comma")return "2/7-comma_meantone";
    return "Meantone_family#Meantone";
}
} // namespace cw
