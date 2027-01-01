// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include "core/IntervalMapping.h"
#include "core/RankScale.h"

namespace cw::rankScale {
using Identities=std::vector<std::optional<TuningRatio>>;
Identities parseIdentities(std::span<const std::string> fields);
Identities resolveAxes(const Recipe &,const Identities &overrides);
IntervalMapping generatorMapping(const Recipe &,Identities overrides,std::vector<int> basis,bool odd,std::string subgroup={});
IntervalMapping temperament(const Recipe &,Identities labels,std::vector<int> basis,
                            std::vector<std::vector<int>> rows,std::string subgroup={});
void followPreset(IntervalMapping &,const Recipe &);
void validateAxes(const IntervalMapping &);
void validateRecipe(const IntervalMapping &,const Recipe &,bool follow);
// Suggest a matrix only for a complete and invertible JI basis.
// With extra prime columns the user must supply a mapping or choose a preset.
IntervalMapping independentMapping(const Recipe &,const Identities &labels,std::string_view subgroup={});
double mappedOctave(const IntervalMapping &);

struct Identity {
    TuningRatio ratio;
    std::vector<int> steps;
};
class Paths {
    struct Path {
        std::vector<int> steps;
        PrimeMonzo monzo;
    };
    // Index unlabelled exponents so that they can cancel between two notes.
    using Row=std::map<std::vector<int>,std::vector<Path>>;
    std::vector<Row> rows_;
    std::vector<std::optional<PrimeMonzo>> axes_;
    std::vector<double> sizes_;
    int periods_;
public:
    Paths(const Recipe &,const PatternPitchGrid &,const IntervalMapping &);
    // These are actual finite scale rows, not the whole infinite lattice.
    // A known route can exceed the numeric range of a TuningRatio.
    std::vector<Identity> between(int from,int to,int periods,bool *knownRoute=nullptr) const;
    double evaluate(std::span<const int> steps,const PrimeMonzo &expected) const;
};
} // namespace cw::rankScale
