// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include "core/TuningMonzo.h"
#include <memory>
#include <array>
#include <string>

namespace cw {
// Ordered independent positive rationals. Only the prime support is sorted.
class RationalBasis {
    using Row=std::map<int,std::int64_t>;
    std::vector<Row> pivots_;
    void reduce(Row &) const;
    explicit RationalBasis(std::string_view);
public:
    std::string text;
    std::vector<std::string> names;
    std::vector<TuningRatio> ratios;
    std::vector<PrimeMonzo> columns;
    std::vector<int> primes;
    bool standard=true;
    static std::shared_ptr<const RationalBasis> parse(std::string_view);
    std::optional<std::vector<int>> coordinates(const PrimeMonzo &) const;
    std::optional<PrimeMonzo> expand(std::span<const int>) const;
    std::vector<int> val(int divisions,std::string_view wart={},std::span<const int> counts={}) const;
    std::vector<int> rebind(const RationalBasis &old,std::span<const int> values,std::vector<int> defaults) const;
};
std::array<int,3> subgroupAxes(const RationalBasis &,std::span<const int> row,std::string *labels=nullptr);
std::string defaultSubgroup(std::size_t width);
std::string_view trimBasis(std::string_view);
}
