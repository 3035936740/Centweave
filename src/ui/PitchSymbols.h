// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include "core/KeyboardRows.h"
#include "gui/Font.h"

namespace cw {
// Only translate the generated accidental run. Never reinterpret ordinary text,
// octave labels, stored names or the signs in a trailing cent offset.
inline std::string pitchSymbols(std::string_view spelling) {
    std::string out;
    const auto arrows=[&] {
        while(spelling.starts_with('^') || spelling.starts_with('v')) {
            out+=spelling.front()=='^'?"\uEE60":"\uEE61";
            spelling.remove_prefix(1);
        }
    };
    arrows(); // Lambda writes its arrows before the letter.
    if(spelling.empty() || std::string_view("CDEFGHJAB").find(spelling.front())==spelling.npos)
        return out+std::string(spelling);
    out+=spelling.front();
    spelling.remove_prefix(1);
    constexpr std::pair<std::string_view,std::string_view> signs[]{
        {"♯♯♯","\uE265"},{"♭♭♭","\uE266"},{"♯♯","\uE263"},{"♭♭","\uE264"},
        {"x","\uE263"},{"♯","\uE262"},{"♭","\uE260"},{"♮","\uE261"}
    };
    std::string_view accidental;
    for(auto [plain,symbol]:signs)if(spelling.starts_with(plain)) {
        accidental=symbol;
        spelling.remove_prefix(plain.size());
        break;
    }
    arrows(); // Ups and Downs compounds have the arrow to the left of the accidental.
    out+=accidental;
    out+=spelling;
    return out;
}

inline std::string displayPitch(const gui::Font &font,const PitchRowDescriptor &row,std::string text) {
    if(!font.hasPitchSymbols() || row.aliases.empty())return text;
    // Use the original aliases to delimit the spelling, including when the
    // octave has been replaced by a custom string.
    std::size_t start=0;
    for(const auto &alias:row.aliases) {
        const auto prefix=std::string_view(alias).substr(0,alias.find_first_of("-0123456789@"));
        if(!std::string_view(text).substr(start).starts_with(prefix))break;
        if(prefix.size()>1)text.replace(start,prefix.size(),pitchSymbols(prefix));
        const auto next=text.find(" / ",start);
        if(next==text.npos)break;
        start=next+3;
    }
    return text;
}

inline std::string displayPitch(const gui::Font &font,KeyboardRows &rows,double hz) {
    return displayPitch(font,rows.at(hz),rows.label(hz));
}
}
