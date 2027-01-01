// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include "core/IntervalTypes.h"
#include "core/TuningMonzo.h"

namespace cw::rtt {
using Row=std::vector<int>;
using Matrix=std::vector<Row>;
struct Status {
    int rank=0,free=0;
    std::vector<bool> redundantCommas,redundantLocks;
    Matrix directions; // Integer directions left after all permanent constraints.
};
struct Adjustment {std::string interval;double cents;};
// These rows are coordinates in the ordered mapping basis. The text
// parser always interprets a literal Monzo in standard prime order.
Row coordinates(const IntervalMapping &,std::string_view);
double mapped(const IntervalMapping &,const Row &);
double pureCents(const IntervalMapping &,const Row &);
std::vector<std::string> axes(const IntervalMapping &);
std::string ratioLabel(const IntervalMapping &,std::string_view);
IntervalMapping pureSubgroup(std::string_view);
IntervalMapping rebase(const IntervalMapping &,std::string_view);
Row interval(const Row &basis,std::string_view ratioOrMonzo);
double parseCents(std::string_view value);
double just(const Row &basis,const Row &monzo);
double value(const IntervalMapping &m,const Row &monzo);
bool movable(const Status &,const Row &monzo);
std::string axis(int prime);
IntervalMapping pure(Row basis={2,3,5});
IntervalMapping adopt(const IntervalMapping &source);
IntervalMapping solve(const IntervalMapping &start,const RttConstraints &constraints,
                      std::optional<Adjustment> drag={},Row basis={});
Status inspect(const IntervalMapping &);
void validate(const IntervalMapping &);
}
