// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include "gui/Gui.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <string_view>

namespace cw {
// Reserve space for the longest translated unit before laying out the value.
// Changing notation must not move the value or extend the form by a row.
struct IntervalControls {
    std::array<std::string_view,3> names;
    static constexpr float gap=6;
    float tabsWidth, menuWidth;
    IntervalControls(gui::Gui &ui,std::string_view cents,std::string_view ratio)
        :names{cents,ratio,"Monzo"} {
        float longest=0;
        for(const auto name:names)
            longest=std::max(longest,std::ceil(ui.font().measure(name,ui.fontSize())));
        tabsWidth=3*std::max(58.f,longest+14);
        menuWidth=std::max(84.f,longest+30);
    }

    struct Row {gui::Rect value,units;};
    Row split(gui::Rect field) const {
        const float space=std::max(0.f,field.w-gap);
        // In a compressed panel always leave a clickable unit selector.
        const float width=space>=tabsWidth+120 ? tabsWidth :
            std::min(menuWidth,std::max(space-82,std::floor(space*.4f)));
        return {field.cutRight(width+gap),field.takeRight(width)};
    }
    // Keep the normal number column intact if either selector fits beside it.
    // Full-width forms have no spare space, so split the row itself.
    Row besideNumber(gui::Rect number,float right) const {
        const float room=right-number.right()-gap;
        if(room>=menuWidth)
            return {number,{number.right()+gap,number.y,room>=tabsWidth?tabsWidth:menuWidth,number.h}};
        number.w=std::max(0.f,right-number.x);
        return split(number);
    }
    int select(gui::Gui &ui,std::string_view key,gui::Rect area,int current,bool enabled=true) const {
        if(area.w>=tabsWidth)return ui.segmented(key,area,names,current,enabled);
        const bool compact=area.w<menuWidth;
        const auto caption=area.w<44.f ? std::string_view{} : names[current];
        if(ui.beginCombo(key,area,caption,std::max(menuWidth,140.f),enabled,
                         compact?names[current]:std::string_view{})){
            for(int i=0;i<3;++i)if(ui.menuItem(names[i],{},i==current))current=i;
            ui.endCombo();
        }
        return current;
    }
};
} // namespace cw
