// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include "core/Model.h"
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
};

inline PatternPitchGrid customMarkerScaleGrid(const CustomMarkerScale &preset) {
    if(preset.name.size() > 256 || preset.notes.size() > 1024*1024 || preset.rootClass < 0 || preset.rootClass > 11 ||
       !std::isfinite(preset.rootOffsetCents) || std::abs(preset.rootOffsetCents) > 100)
        throw std::invalid_argument("Invalid custom scale settings");

    std::string notes = preset.notes;
    std::replace(notes.begin(), notes.end(), ',', ' ');
    std::istringstream tokens(notes);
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
    scale.rootCents = (preset.rootClass - 9) * 100. + preset.rootOffsetCents + degrees.front();
    for(auto it = std::next(degrees.begin()); it != degrees.end(); ++it) {
        std::ostringstream cents;
        cents.imbue(std::locale::classic());
        cents << std::showpoint << std::setprecision(std::numeric_limits<double>::max_digits10) << (*it - degrees.front());
        scale.intervals.push_back(cents.str());
    }
    scale.intervals.push_back("1200.0");
    return {std::move(scale), 12};
}

inline CustomMarkerScale loadCustomMarkerScale(const std::filesystem::path &path) {
    std::ifstream file(path, std::ios::binary | std::ios::ate);
    const auto size = file.tellg();
    if(size <= 0 || size > 32768)throw std::runtime_error("Cannot read custom scale preset.");
    std::string data(static_cast<std::size_t>(size), '\0');
    file.seekg(0);
    if(!file.read(data.data(), std::streamsize(data.size())))throw std::runtime_error("Cannot read custom scale preset.");
    const auto value = nlohmann::json::parse(data, nullptr, false);
    if(!value.is_object() || !value.contains("format") || value.at("format") != "centweave-scale" ||
       !value.contains("version") || value.at("version") != 1 || !value.contains("name") ||
       !value.at("name").is_string() || !value.contains("notes") || !value.at("notes").is_string() ||
       !value.contains("root") || !value.at("root").is_number_integer() || value.at("root") < 0 || value.at("root") > 11 ||
       !value.contains("rootOffsetCents") || !value.at("rootOffsetCents").is_number())
        throw std::runtime_error("Cannot read custom scale preset.");
    CustomMarkerScale preset{value.at("name"), value.at("notes"), value.at("root"), value.at("rootOffsetCents")};
    customMarkerScaleGrid(preset);
    return preset;
}

inline void saveCustomMarkerScale(const std::filesystem::path &path, const CustomMarkerScale &preset) {
    customMarkerScaleGrid(preset);
    auto temporary = path;
    temporary += "." + newId() + ".tmp";
    try {
        const nlohmann::json data{{"format", "centweave-scale"}, {"version", 1}, {"name", preset.name},
                                  {"notes", preset.notes}, {"root", preset.rootClass}, {"rootOffsetCents", preset.rootOffsetCents}};
        std::ofstream file(temporary, std::ios::binary | std::ios::trunc);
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
