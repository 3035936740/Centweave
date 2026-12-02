// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include <string>
#include <vector>
namespace cw {
struct AdditivePartial {
    double ratio=1,cents=0,amplitude=1,phase=0;
    double attack=.005,decay=.1,sustain=.7,release=.1;
    bool operator==(const AdditivePartial &) const=default;
};
struct AdditiveSettings {
    double gain=.15;
    std::vector<AdditivePartial> partials{{}};
    bool operator==(const AdditiveSettings &) const=default;
};
void validateAdditiveSettings(const AdditiveSettings &);
AdditiveSettings readAdditiveSettings(const std::string &);
std::string writeAdditiveSettings(const AdditiveSettings &);
}
