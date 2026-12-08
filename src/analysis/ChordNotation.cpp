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
bool readLocalOffset(std::string_view &s, double &out) {
    if (!take(s,"(")) return readCents(s,out,true);
    spaces(s);
    if (!readCents(s,out,true)) return false;
    spaces(s);
    return take(s,")");
}
bool readIndex(std::string_view &s, bool indexed, std::int64_t &out) {
    if (!indexed) {
        const auto [end, ec] = std::from_chars(s.data(), s.data()+s.size(), out);
        if (ec != std::errc{}) return false;
        s.remove_prefix(std::size_t(end-s.data()));
        return true;
    }
    const bool negative = take(s, "₋");
    std::string plain = negative ? "-" : "";
    const auto signLength=plain.size();
    for (;;) {
        const auto digit = std::ranges::find_if(digits, [&](auto d) {return s.starts_with(d);});
        if (digit == digits.end()) break;
        if (plain.size()-signLength == 19) return false;
        plain.push_back(char('0' + (digit - digits.begin())));
        s.remove_prefix(digit->size());
    }
    if (plain.size()==signLength) return false;
    return std::from_chars(plain.data(), plain.data()+plain.size(), out).ec==std::errc{};
}
} // namespace

std::string chordCents(double value, bool signedValue) {
    char buffer[48];
    const auto result = std::to_chars(buffer, buffer+sizeof(buffer), std::abs(value), std::chars_format::fixed, 2);
    std::string out = value <= -.005 ? "−" : signedValue ? "+" : "";
    out.append(buffer, result.ptr);
    return out + 'c';
}
std::string formatChordDegree(std::int64_t degree) { return "I" + subscript(degree); }
std::size_t chordCentGroupLength(std::string_view s) {
    const auto size = s.size();
    double cents = 0;
    if (!take(s,"(") || !readCents(s,cents,false) || !take(s,")")) return 0;
    return size-s.size();
}
std::string formatNativeChord(const NativeChord &chord, bool preservePrecision) {
    auto visible=[&](double value) {return preservePrecision ? value!=0 : std::abs(value)>=.005;};
    auto cents=[&](double value,bool sign=false) {
        if (!preservePrecision) return chordCents(value,sign);
        // A manual annotation can specify finer pitches than the two-decimal analysis display.
        char buffer[512];
        const auto end=std::to_chars(buffer,buffer+sizeof(buffer),std::abs(value),std::chars_format::fixed).ptr;
        std::string number(buffer,end);
        const auto dot=number.find('.');
        if (dot==number.npos) number+=".00";
        else if (dot+2==number.size()) number+='0';
        return (value<0 ? "−" : sign ? "+" : "") + number + 'c';
    };
    std::string text = chord.root;
    if (visible(chord.rootCents)) text += '(' + cents(chord.rootCents, true) + ')';
    text += '[';
    for (std::size_t i = 0; i < chord.voices.size(); ++i) {
        const auto &v = chord.voices[i];
        if (i) text += ", ";
        if (chord.continuous) {
            // These are positions in the measured interval list, starting at the bass.
            text += formatChordDegree(std::int64_t(i)) + '(' + cents(v.cents) + ')';
        } else {
            text += formatChordDegree(v.degree);
            if (visible(v.cents)) text += '(' + cents(v.cents, true) + ')';
        }
    }
    text += ']';
    if (visible(chord.globalCents)) {
        text += chord.globalCents > 0 ? " + " : " − ";
        text += cents(std::abs(chord.globalCents));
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
    if (!s.starts_with('[') && !readLocalOffset(s, chord.rootCents)) return {};
    spaces(s);
    if (!take(s,"[")) return {};
    spaces(s);
    const bool indexed = s.starts_with('I');
    const auto firstEnd = s.find_first_of(",]");
    const auto firstTone = s.substr(0,firstEnd);
    if (indexed) {
        // Measured intervals are unsigned, while offsets from a scale degree require a sign.
        auto first = firstTone;
        const auto paren = first.find('(');
        if (paren != first.npos) {
            first.remove_prefix(paren+1);
            spaces(first);
            chord.continuous = !first.starts_with('+') && !first.starts_with('-') && !first.starts_with("−");
        }
    } else chord.continuous = firstTone.find('c') != s.npos;
    do {
        spaces(s);
        NativeChordTone tone;
        if (chord.continuous) {
            if (indexed) {
                std::int64_t index;
                if (!take(s,"I") || !readIndex(s,true,index) ||
                    index != std::int64_t(chord.voices.size())) return {};
                spaces(s);
                if (!take(s,"(")) return {};
                spaces(s);
            }
            if (!readCents(s,tone.cents,false)) return {};
            if (indexed) {
                spaces(s);
                if (!take(s,")")) return {};
            }
        } else {
            if (indexed && !take(s,"I")) return {};
            if (!readIndex(s,indexed,tone.degree)) return {};
            spaces(s);
            if (indexed && !s.starts_with(',') && !s.starts_with(']') && !readLocalOffset(s,tone.cents)) return {};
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
