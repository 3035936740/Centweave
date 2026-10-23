// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include "core/Model.h"
#include <iomanip>
#include <locale>
#include <sstream>
namespace cw {
inline std::string serializeKeyboardMapping(const KeyboardMapping &m) {
    validateKeyboardMapping(m);
    std::ostringstream text;text.imbue(std::locale::classic());
    text<<"! Centweave keyboard mapping; use with its matching SCL scale.\n";
    text<<m.size<<"\n"<<m.firstKey<<"\n"<<m.lastKey<<"\n"<<m.middleKey<<"\n"<<m.referenceKey<<"\n";
    text<<std::fixed<<std::setprecision(17)<<m.referenceHz<<"\n"<<m.formalOctave<<"\n";
    for(auto degree:m.degrees) {if(degree) text<<*degree;else text<<"x";text<<"\n";}
    return text.str();
}
} // namespace cw
