// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include "core/Localization.h"
#include "core/ScaleAppearance.h"
#include "gui/Gui.h"
#include <cstdio>

namespace cw {
inline void appearanceColorField(gui::Gui &g,gui::Rect cell,const char *id,std::string &value,
                                 Language language,bool enabled=true,std::optional<std::uint32_t> preset={}) {
    const auto &t=g.theme();
    const auto rgb=value.empty()?preset:appearanceColor(value);
    char hint[8]="#RRGGBB";
    if (preset)std::snprintf(hint,sizeof(hint),"#%06X",unsigned(*preset));
    const auto swatch=cell.takeRight(14);
    const auto popup=std::string(id)+"-palette";
    const auto trigger=g.behavior(g.id(popup),swatch,enabled);
    if (trigger.hovered) {
        g.setCursor(gui::Cursor::Hand);
        g.tooltip(localized("Color palette",language));
    }
    if (trigger.clicked)g.togglePopup(popup);
    const auto chip=swatch.shrink(1,3);
    g.dl().roundFill(chip,2,rgb?gui::Rgba{0xff000000u|*rgb}:t.panelInset);
    g.dl().roundStroke(chip,2,trigger.hovered?t.accent:t.border);
    g.textField(id,cell.cutRight(16),value,hint,enabled);
    if (g.beginPopup(popup,swatch,224)) {
        g.menuLabel(localized("Color palette",language));
        for (int row=0;row<5;++row) {
            const auto palette=g.menuRow(24).shrink(4,2);
            const float w=palette.w/8;
            for (int col=0;col<8;++col) {
                const gui::Gui::Scope sampleScope(g,std::uint64_t(row*8+col));
                const gui::Rect sample{palette.x+col*w,palette.y,w-3,palette.h};
                const auto color=row==4?gui::hsv(0.f,0.f,float(col)/7.f):
                    gui::hsv(float(col)/8.f, row<2?.78f:.42f, row%2==0?.95f:.62f);
                const auto input=g.behavior(g.id("palette-sample"),sample);
                g.dl().roundFill(sample,2,color);
                g.dl().roundStroke(sample,2,input.hovered?t.textBright:t.border);
                if (input.clicked) {
                    char hex[8];
                    std::snprintf(hex,sizeof(hex),"#%06X",unsigned(color&0xffffffu));
                    value=hex;
                    g.closePopup();
                }
            }
        }
        if (g.menuItem(localized("Reset color",language),{},false,!value.empty()))value.clear();
        g.endPopup();
    }
}
} // namespace cw
