// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include <cmath>
#include <cstddef>
#include <charconv>
#include <optional>
#include <string>
#include <string_view>
namespace cw {
struct MixerFaderTarget {
    std::size_t bus;
    bool pan;
};
inline std::optional<MixerFaderTarget> mixerFaderTarget(std::string_view text) {
    if (!text.starts_with("fader:")) return {};
    text.remove_prefix(6);
    const auto sep = text.find(':');
    if (sep == 0 || sep == std::string_view::npos || (sep > 1 && text.front() == '0')) return {};
    std::size_t bus{};
    const auto result = std::from_chars(text.data(), text.data() + sep, bus);
    if (result.ec != std::errc{} || result.ptr != text.data() + sep || bus > 32) return {};
    const auto parameter = text.substr(sep + 1);
    if (parameter == "pan") return MixerFaderTarget{bus, true};
    if (parameter == "db" && bus != 0) return MixerFaderTarget{bus, false};
    return {};
}
inline std::string mixerFaderKey(MixerFaderTarget target) {
    if (!target.pan && target.bus == 0) return "gainDb";
    return "fader:" + std::to_string(target.bus) + (target.pan ? ":pan" : ":db");
}
inline constexpr unsigned minEqBands = 1, defaultEqBands = 3, maxEqBands = 7;
enum class EqParameter {Frequency,GainDb,Q};
struct EqAutomationTarget {std::size_t bus,band;EqParameter parameter;bool operator==(const EqAutomationTarget &) const=default;};
inline std::optional<EqAutomationTarget> eqAutomationTarget(std::string_view text){
    if(!text.starts_with("eq:"))return {};text.remove_prefix(3);
    auto number=[&](std::size_t &value){auto colon=text.find(':');if(colon==std::string_view::npos)return false;auto part=text.substr(0,colon);if(part.empty() || (part.size()>1 && part.front()=='0'))return false;auto result=std::from_chars(part.data(),part.data()+part.size(),value);if(result.ec!=std::errc{} || result.ptr!=part.data()+part.size())return false;text.remove_prefix(colon+1);return true;};
    EqAutomationTarget result{};if(!number(result.bus) || !number(result.band) || result.bus>32 || result.band>=maxEqBands)return {};
    if(text=="hz")result.parameter=EqParameter::Frequency;else if(text=="db")result.parameter=EqParameter::GainDb;else if(text=="q")result.parameter=EqParameter::Q;else return {};
    return result;
}
inline std::string eqAutomationKey(EqAutomationTarget target){return "eq:"+std::to_string(target.bus)+":"+std::to_string(target.band)+":"+(target.parameter==EqParameter::Frequency?"hz":target.parameter==EqParameter::GainDb?"db":"q");}
inline bool validEqAutomationValue(EqParameter parameter,double value) noexcept {
    if(!std::isfinite(value))return false;
    switch(parameter){
    case EqParameter::Frequency:return value>=20 && value<=20000;
    case EqParameter::GainDb:return value>=-24 && value<=24;
    case EqParameter::Q:return value>=.1 && value<=10;
    }
    return false;
}
}
