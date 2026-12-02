// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "core/AdditiveSettings.h"
#include <nlohmann/json.hpp>
#include <cmath>
#include <stdexcept>
namespace cw {
void validateAdditiveSettings(const AdditiveSettings &s){
    auto range=[](double x,double lo,double hi){return std::isfinite(x) && x>=lo && x<=hi;};
    if(!range(s.gain,0,1) || s.partials.empty() || s.partials.size()>32)throw std::invalid_argument("Invalid additive gain or partial count");
    for(const auto &p:s.partials)if(!range(p.ratio,.001,1024) || !range(p.cents,-9600,9600) || !range(p.amplitude,0,1) || !range(p.phase,0,1) || !range(p.attack,0,60) || !range(p.decay,0,60) || !range(p.sustain,0,1) || !range(p.release,0,60))throw std::invalid_argument("Invalid additive partial");
}
AdditiveSettings readAdditiveSettings(const std::string &state){
    if(state.empty())return {};
    if(state.size()>65536)throw std::invalid_argument("Additive state too large");
    const auto j=nlohmann::json::parse(state);
    if(j.at("type")!="centweave-additive" || !j.at("version").is_number_integer() || j.at("version")!=1)throw std::invalid_argument("Unsupported additive state");
    AdditiveSettings s;s.gain=j.at("gain");const auto &a=j.at("partials");
    if(!a.is_array() || a.empty() || a.size()>32)throw std::invalid_argument("Invalid additive partial count");
    s.partials.clear();for(const auto &v:a)s.partials.push_back({v.at("ratio"),v.at("cents"),v.at("amplitude"),v.at("phase"),v.at("attack"),v.at("decay"),v.at("sustain"),v.at("release")});
    validateAdditiveSettings(s);return s;
}
std::string writeAdditiveSettings(const AdditiveSettings &s){
    validateAdditiveSettings(s);auto a=nlohmann::json::array();
    for(const auto &p:s.partials)a.push_back({{"ratio",p.ratio},{"cents",p.cents},{"amplitude",p.amplitude},{"phase",p.phase},{"attack",p.attack},{"decay",p.decay},{"sustain",p.sustain},{"release",p.release}});
    return nlohmann::json{{"type","centweave-additive"},{"version",1},{"gain",s.gain},{"partials",a}}.dump();
}
}
