// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "analysis/ChordNotation.h"
#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>

namespace cw {
namespace {
constexpr std::array<std::string_view, 10> digits{"₀","₁","₂","₃","₄","₅","₆","₇","₈","₉"};
std::string subscript(std::int64_t index) {
    std::string text;
    for (char c : std::to_string(index)) text += c == '-' ? "₋" : digits[c - '0'];
    return text;
}
void spaces(std::string_view &s) {
    s.remove_prefix(std::min(s.size(), s.find_first_not_of(" \t")));
}
bool take(std::string_view &s, std::string_view token) {
    if (!s.starts_with(token)) return false;
    s.remove_prefix(token.size());
    return true;
}
bool readCents(std::string_view &s, double &out, bool signRequired) {
    const bool negative = take(s, "−") || take(s, "-");
    if (!negative && !take(s, "+") && signRequired) return false;
    spaces(s);
    if (s.empty() || (s.front() != '.' && (s.front() < '0' || s.front() > '9'))) return false;
    double value = 0;
    const auto [end, ec] = std::from_chars(s.data(), s.data()+s.size(), value, std::chars_format::fixed);
    if (ec != std::errc{} || !std::isfinite(value) || value > 1.e9) return false;
    s.remove_prefix(std::size_t(end-s.data()));
    spaces(s);
    if (!take(s,"c")) return false;
    out = negative ? -value : value;
    return true;
}
bool readIndex(std::string_view &s, bool indexed, std::int64_t &out) {
    if (!indexed) {
        const auto [end, ec] = std::from_chars(s.data(), s.data()+s.size(), out);
        if (ec != std::errc{}) return false;
        s.remove_prefix(std::size_t(end-s.data()));
        return true;
    }
    const bool negative = take(s, "₋");
    std::string plain;
    for (;;) {
        const auto digit = std::ranges::find_if(digits, [&](auto d) {return s.starts_with(d);});
        if (digit == digits.end()) break;
        if (plain.size() == 18) return false;
        plain.push_back(char('0' + (digit - digits.begin())));
        s.remove_prefix(digit->size());
    }
    if (plain.empty()) return false;
    std::from_chars(plain.data(), plain.data()+plain.size(), out);
    if (negative) out = -out;
    return true;
}
} // namespace

std::string chordCents(double value, bool signedValue) {
    char buffer[48];
    const auto result = std::to_chars(buffer, buffer+sizeof(buffer), std::abs(value), std::chars_format::fixed, 2);
    std::string out = value <= -.005 ? "−" : signedValue ? "+" : "";
    out.append(buffer, result.ptr);
    return out + 'c';
}
std::string formatNativeChord(const NativeChord &chord) {
    std::string text = chord.root;
    if (std::abs(chord.rootCents) >= .005) text += chordCents(chord.rootCents, true);
    text += '[';
    const bool indexed = !chord.continuous && std::ranges::any_of(chord.voices,
        [](const auto &voice) {return std::abs(voice.cents) >= .005;});
    for (std::size_t i = 0; i < chord.voices.size(); ++i) {
        const auto &v = chord.voices[i];
        if (i) text += indexed || chord.continuous ? ", " : ",";
        if (chord.continuous) text += chordCents(v.cents);
        else if (indexed) {
            text += "I" + subscript(v.degree);
            if (std::abs(v.cents) >= .005) text += chordCents(v.cents, true);
        } else text += std::to_string(v.degree);
    }
    text += ']';
    if (std::abs(chord.globalCents) >= .005) {
        text += chord.globalCents > 0 ? " + " : " − ";
        text += chordCents(std::abs(chord.globalCents));
    }
    return text;
}

std::optional<NativeChord> parseNativeChord(std::string_view s) {
    if (s.size() > 4096) return {};
    NativeChord chord;
    spaces(s);
    if (s.empty() || s.front() < 'A' || s.front() > 'G') return {};
    chord.root = s.front();
    s.remove_prefix(1);
    if (take(s, "#") || take(s, "♯")) chord.root += '#';
    else if (take(s, "b") || take(s, "♭")) chord.root += 'b';
    spaces(s);
    if (!s.starts_with('[') && !readCents(s, chord.rootCents, true)) return {};
    spaces(s);
    if (!take(s,"[")) return {};
    spaces(s);
    const bool indexed = s.starts_with('I');
    const auto firstEnd = s.find_first_of(",]");
    chord.continuous = !indexed && s.substr(0,firstEnd).find('c') != s.npos;
    do {
        spaces(s);
        NativeChordTone tone;
        if (chord.continuous) {
            if (!readCents(s,tone.cents,false)) return {};
        } else {
            if (indexed && !take(s,"I")) return {};
            if (!readIndex(s,indexed,tone.degree)) return {};
            spaces(s);
            if (indexed && !s.starts_with(',') && !s.starts_with(']') && !readCents(s,tone.cents,true)) return {};
        }
        chord.voices.push_back(tone);
        spaces(s);
    } while (take(s,","));
    if (!take(s,"]")) return {};
    spaces(s);
    if (!s.empty() && !readCents(s,chord.globalCents,true)) return {};
    spaces(s);
    if (!s.empty()) return {};
    return chord;
}
}
