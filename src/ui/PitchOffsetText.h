// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include "core/PitchLinkSnap.h"
#include <charconv>

namespace cw {
// The interval fields all use the same three tab indices. A bare number means
// cents in the first tab, and a power of two in the dedicated Monzo tab.
inline std::optional<TuningRatio> offsetRatio(int mode,std::string_view text) {
    if(mode==1)return parsePitchLinkRatio(text,false);
    if(mode==2)return parseMonzoRatio(text);
    return {};
}
inline std::string offsetSpelling(int mode,TuningRatio ratio) {
    return mode==1?linkInput({{ratio}}):monzoInput(ratio);
}

// Conversion memory for editors whose value is itself a string (e.g. the
// Tonnetz origin). Only a generated, unedited number can recover its source
// fraction. Never infer an exact spelling by rounding a user-entered offset.
struct PitchOffsetText {
    std::optional<TuningRatio> source;
    std::string generated;

    void switchTo(int &mode,std::string &value,int next) {
        if(next==mode)return;
        if(mode)source=offsetRatio(mode,value);
        else if(value!=generated || !source){
            generated=value;
            source.reset();
            if(const auto parsed=parseLinkInput(value);
               parsed && parsed->factors.empty() && parsed->cents==0.)source=TuningRatio{1,1};
        }
        if(!next && source){
            const auto cents=pitchLinkCents({{*source}});
            char buffer[64];
            const auto end=std::to_chars(buffer,buffer+sizeof(buffer),cents,std::chars_format::fixed,12);
            generated.assign(buffer,end.ptr);
            value=generated;
        }else if(!next)value=generated;
        else value=source?offsetSpelling(next,*source):std::string{};
        mode=next;
    }
};
} // namespace cw
