// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include "core/Fjs.h"
#include "core/IntervalMapping.h"
#include <algorithm>
#include <future>
#include <map>
#include <tuple>

namespace cw {
namespace gui {class Font;}
std::string displayFjsName(const gui::Font &,const FjsName &,bool octave=true);
// A visual landing key only. Exact FJS spelling is chosen separately.
int fjsKey(double hz,double reference);
FjsName fjsKeyName(int key,bool flats);
struct FjsUi {
    const Note *data=nullptr;
    std::size_t size=0;
    std::string pattern;
    bool named=false;
    std::shared_ptr<const FjsIndex> index;
    // Cache by the written ratio, never the sounding frequency. Include the
    // mapping result so a retune can change the approximation mark.
    using LabelKey=std::tuple<std::uint64_t,std::uint64_t,bool,std::optional<double>,bool>;
    std::map<LabelKey,std::string> expressions;
    std::string expandedLabel(const PitchLink &,bool arrows);
    std::unordered_map<std::string,TuningRatio> originRatios;
    std::string originLabel(const Note &,const PitchLink &,const Note &root,double reference,bool arrows,bool expand);
    explicit FjsUi(const Pattern &p):data(p.notes.data()),size(p.notes.size()),pattern(p.id),
        named(std::ranges::any_of(p.notes,[](const Note &n){return bool(n.fjsOrigin);})){}
};
struct FjsJob {
    std::weak_ptr<FjsUi> owner;
    std::future<std::shared_ptr<const FjsIndex>> result;
};
struct FjsChoice {
    FjsName name;
    PitchLinkInterval edge;
    std::optional<NominalLink> rule;
    std::string error;
    double sourceHz=0.,targetHz=0.,offset=0.;
};
struct FjsDraft {
    std::string pattern,source,origin,error;
    std::vector<int> primes;
    std::vector<std::pair<std::string,std::string>> corrections;
    FjsName name,base;
    bool link=false,create=false,needOrigin=false,confirmOrigin=false;
    bool follow=false,strict=false,keepTarget=false,compound=false,quick=false;
    bool sort=false,dirty=true,fastCommit=false,fromLinkSettings=false;
    bool compact=false,pickerOpened=false,allSpellings=false,unison=false;
    bool followAvailable=false,ambiguous=false,prefer=false;
    double largest=0.,dropHz=0.;
    std::string channel;
    bool manualTarget=false;
    int exponentPage=0,bank=0,page=0,route=0;
    float scroll=0.f,height=300.f;
    std::vector<FjsName> spellings;
    std::vector<int> exponents;
    std::vector<FjsChoice> options;
    std::optional<FjsName> selected;
    std::optional<FjsChoice> candidate;
    std::vector<TableBinding> routes;
    std::vector<std::string> changes;
    std::size_t pitchChanges=0,labelChanges=0,bindings=0,placements=0;
    Note target;
    PitchLinkEndpoints endpoints;
    std::optional<Marker> marker;
    int edo=12;
    std::string targetOrigin,advice,finalName;
    std::optional<PrimeMonzo> sourceIdentity;
    // The preview uses the connected audio graph, not just the visible
    // channel or the (potentially smaller) subset with exact names.
    std::shared_ptr<const FjsUi> view;
    std::shared_ptr<const FjsIndex> original;
    std::optional<FjsName> previewedOrigin;
    Pattern group;
    std::vector<std::size_t> rows;
    std::optional<Pattern> result;
};
}
