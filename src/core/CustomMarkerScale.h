// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include "core/Model.h"
#include "core/DisabledDegrees.h"
#include "core/TuningPresets.h"
#include <algorithm>
#include <charconv>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iterator>
#include <limits>
#include <locale>
#include <nlohmann/json.hpp>
#include <sstream>

namespace cw {
struct CustomMarkerScale {
    std::string name, notes;
    int rootClass = 0;
    double rootOffsetCents = 0;
    int rootOctave = 4;
    int primeLimit = 0;
    std::string period;
    std::vector<int> disabledDegrees;
};

inline PatternPitchGrid customMarkerScaleGrid(const CustomMarkerScale &preset) {
    if(preset.name.size() > 256 || preset.notes.size() > 1024*1024 || preset.rootClass < 0 || preset.rootClass > 11 ||
       preset.rootOctave < -96 || preset.rootOctave > 104 || !std::isfinite(preset.rootOffsetCents) || std::abs(preset.rootOffsetCents) > 100)
        throw std::invalid_argument("Invalid custom scale settings");

    std::string notes = preset.notes;
    std::replace(notes.begin(), notes.end(), ',', ' ');
    std::istringstream tokens(notes);
    if (notes.find('/')!=std::string::npos) {
        const auto period=parseScalePeriod(preset.period.empty()?"2/1":preset.period);
        const auto boundary=parseTuningRatio(period.token);
        std::vector<TuningRatio> ratios;
        for (std::string token;tokens>>token;) {
            const auto ratio=parseTuningRatio(token);
            if (!ratio || ratio->numerator<ratio->denominator)
                throw std::invalid_argument("Degrees must increase strictly from 0 and stay below the period.");
            if (ratio->numerator==ratio->denominator || ratio==boundary) continue;
            if (1200.*std::log2(ratio->value())>=period.cents)
                throw std::invalid_argument("Degrees must increase strictly from 0 and stay below the period.");
            ratios.push_back(*ratio);
        }
        std::ranges::sort(ratios,{},&TuningRatio::value);
        ratios.erase(std::unique(ratios.begin(),ratios.end()),ratios.end());
        if (ratios.size()>=maxTuningDegrees) throw std::invalid_argument("Scale must contain 1 to 8192 intervals");
        TuningScale scale{"just",preset.name.empty()?"Custom scale":preset.name,{}};
        scale.rootCents=(preset.rootClass-9)*100.+(preset.rootOctave-4)*1200.+preset.rootOffsetCents;
        for (const auto &[n,d] : ratios) scale.intervals.push_back(std::to_string(n)+"/"+std::to_string(d));
        scale.intervals.push_back(period.token);
        if (preset.primeLimit) {
            const auto original=editableRatioLimit(scale);
            if (!original) throw std::invalid_argument("Enter a prime number from 2 to 8191.");
            scale=ratioPresetAtLimit(*original,preset.primeLimit);
        }
        return {std::move(scale),12};
    }
    std::vector<double> degrees;
    constexpr std::string_view letters = "CDEFGAB";
    constexpr int semitones[] = {0, 2, 4, 5, 7, 9, 11};
    for(std::string token; tokens >> token;) {
        const auto invalid = [&] {return std::invalid_argument("Invalid scale note: " + token);};
        std::string_view input = token;
        const bool prefixFlat = (input.starts_with('b') && input.size() > 1 && letters.find(input[1]) != std::string_view::npos) ||
            input.starts_with("♭");
        if(prefixFlat)input.remove_prefix(input.front() == 'b' ? 1 : std::string_view("♭").size());
        if(input.empty())throw invalid();
        const char letter = input.front() >= 'a' && input.front() <= 'g' ? char(input.front() - 'a' + 'A') : input.front();
        const auto degree = letters.find(letter);
        if(degree == std::string_view::npos)throw invalid();
        input.remove_prefix(1);

        int accidental = prefixFlat ? -1 : 0;
        if(!prefixFlat && (input.starts_with('#') || input.starts_with('b') ||
                          input.starts_with("♯") || input.starts_with("♭"))) {
            accidental = input.starts_with('#') || input.starts_with("♯") ? 1 : -1;
            input.remove_prefix(input.front() == '#' || input.front() == 'b' ? 1 : std::string_view("♭").size());
        }
        double offset = 0;
        if(!input.empty()) {
            if(input.front() != '+' && input.front() != '-')throw invalid();
            const bool positive = input.front() == '+';
            if(positive) {
                input.remove_prefix(1);
                if(input.starts_with('-'))throw invalid();
            }
            if(input.ends_with("cents"))input.remove_suffix(5);
            else if(input.ends_with("cent"))input.remove_suffix(4);
            else if(input.ends_with('c'))input.remove_suffix(1);
            else if(input.ends_with("¢"))input.remove_suffix(std::string_view("¢").size());
            if(input.empty())throw invalid();
            const auto parsed = std::from_chars(input.data(), input.data() + input.size(), offset);
            if(parsed.ec != std::errc{} || parsed.ptr != input.data() + input.size() || !std::isfinite(offset) || std::abs(offset) > 1200)
                throw invalid();
        }

        // Rotate the written pitch classes around the chosen tonic. No extra degree is inserted.
        auto cents = std::fmod(100. * (semitones[degree] + accidental - preset.rootClass) + offset, 1200.);
        if(cents < 0)cents += 1200.;
        degrees.push_back(cents);
    }
    if(degrees.empty())throw std::invalid_argument("Enter at least one scale note.");
    std::ranges::sort(degrees);
    degrees.erase(std::unique(degrees.begin(), degrees.end()), degrees.end());

    TuningScale scale;
    scale.mode = "scala";
    scale.name = preset.name.empty() ? "Custom scale" : preset.name;
    scale.rootCents = (preset.rootClass - 9) * 100. + (preset.rootOctave-4)*1200. + preset.rootOffsetCents + degrees.front();
    for(auto it = std::next(degrees.begin()); it != degrees.end(); ++it) {
        std::ostringstream cents;
        cents.imbue(std::locale::classic());
        cents << std::showpoint << std::setprecision(std::numeric_limits<double>::max_digits10) << (*it - degrees.front());
        scale.intervals.push_back(cents.str());
    }
    scale.intervals.push_back("1200.0");
    if (!preset.period.empty()) scale=withScalePeriod(scale,preset.period);
    return {std::move(scale), 12};
}

inline CustomMarkerScale loadCustomMarkerScale(const std::filesystem::path &path) {
    std::ifstream file(path, std::ios::binary | std::ios::ate);
    const auto size = file.tellg();
    if(size <= 0 || size > 8*1024*1024)throw std::runtime_error("Cannot read custom scale preset.");
    std::string data(static_cast<std::size_t>(size), '\0');
    file.seekg(0);
    if(!file.read(data.data(), std::streamsize(data.size())))throw std::runtime_error("Cannot read custom scale preset.");
    const auto value = nlohmann::json::parse(data, nullptr, false);
    if(!value.is_object() || !value.contains("format") || value.at("format") != "centweave-scale" ||
       !value.contains("version") || value.at("version") != 1 || !value.contains("name") ||
       !value.at("name").is_string() || !value.contains("notes") || !value.at("notes").is_string() ||
       !value.contains("root") || !value.at("root").is_number_integer() || value.at("root") < 0 || value.at("root") > 11 ||
       !value.contains("rootOffsetCents") || !value.at("rootOffsetCents").is_number() ||
       (value.contains("rootOctave") && (!value.at("rootOctave").is_number_integer() ||
           value.at("rootOctave") < -96 || value.at("rootOctave") > 104)))
        throw std::runtime_error("Cannot read custom scale preset.");
    CustomMarkerScale preset{value.at("name"), value.at("notes"), value.at("root"), value.at("rootOffsetCents"), value.value("rootOctave",4)};
    preset.primeLimit=value.value("primeLimit",0);
    preset.period=value.value("period",std::string{});
    const auto grid=customMarkerScaleGrid(preset);
    preset.disabledDegrees=readDisabledDegrees(value,&grid);
    return preset;
}

inline void saveCustomMarkerScale(const std::filesystem::path &path, const CustomMarkerScale &preset) {
    const auto grid=customMarkerScaleGrid(preset);
    auto temporary = path;
    temporary += "." + newId() + ".tmp";
    try {
        nlohmann::json data{{"format", "centweave-scale"}, {"version", 1}, {"name", preset.name},
                                  {"notes", preset.notes}, {"root", preset.rootClass}, {"rootOffsetCents", preset.rootOffsetCents}, {"rootOctave",preset.rootOctave}};
        if(!preset.disabledDegrees.empty()) {
            data["disabledDegrees"]=preset.disabledDegrees;
            readDisabledDegrees(data,&grid);
        }
        std::ofstream file(temporary, std::ios::binary | std::ios::trunc);
        if (preset.primeLimit) data["primeLimit"]=preset.primeLimit;
        if (!preset.period.empty()) data["period"]=preset.period;
        file << data.dump(2) << '\n';
        file.close();
        if(!file)throw std::runtime_error("Cannot write custom scale preset.");
        std::filesystem::rename(temporary, path);
    } catch(...) {
        std::error_code error;
        std::filesystem::remove(temporary, error);
        throw;
    }
}
} // namespace cw
