// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include "gui/Canvas.h"
#include <array>
namespace cw::gui {
// Palette in the spirit of classic hardware-styled DAWs: slate panels, recessed
// LCD fields, orange selection and green status lights.
struct Theme {
    bool dark = true;
    int fontSize = 12, smallFont = 11, titleFont = 12;
    float fontGamma = .82f;
    Rgba desktop, desktopLine;                 // workspace behind floating windows
    Rgba toolbarTop, toolbarBottom, toolbarLine;
    Rgba panel, panelAlt, panelDark, panelLight, panelInset;
    Rgba titleTop, titleBottom, titleActiveTop, titleActiveBottom, titleText;
    Rgba border, borderLight, shadow;
    Rgba text, textDim, textBright, textDisabled, textOnAccent;
    Rgba accent, accentDim, green, greenDim, red, redDim, yellow, blue;
    Rgba buttonTop, buttonBottom, buttonHoverTop, buttonHoverBottom, buttonDownTop, buttonDownBottom, buttonBorder;
    Rgba field, fieldBorder, fieldFocus, fieldText, placeholder;
    Rgba lcd, lcdText, lcdGhost, lcdLabel;
    Rgba knobBody, knobRim, knobTrack, knobValue, knobPointer;
    Rgba menu, menuHover, menuText, menuShortcut, separator;
    Rgba selection, selectionBorder, hover;
    Rgba tooltip, tooltipText, hintText;
    Rgba scrollTrack, scrollThumb, scrollThumbHover;
    // Editors
    Rgba gridBg, gridRowWhite, gridRowBlack, gridBar, gridBeat, gridStep, gridOctave, gridTuning;
    Rgba keyWhite, keyBlack, keyWhiteDown, keyBlackDown, keyLabel, keyEdge;
    Rgba note, noteTop, noteBorder, noteText, noteSelected, noteSelectedTop, noteSelectedBorder, noteGhost;
    Rgba playhead, rulerTop, rulerBottom, rulerText, loopRange, marker;
    Rgba meterLow, meterMid, meterHigh, meterBack;
    std::array<Rgba, 10> clipColors{};
};
inline Theme darkTheme() {
    Theme t;
    t.dark = true;t.fontGamma = .80f;
    t.desktop = rgba(38, 47, 53);t.desktopLine = rgba(44, 54, 61);
    t.toolbarTop = rgba(55, 64, 70);t.toolbarBottom = rgba(40, 47, 52);t.toolbarLine = rgba(22, 27, 30);
    t.panel = rgba(58, 69, 76);t.panelAlt = rgba(52, 62, 69);t.panelDark = rgba(41, 49, 55);t.panelLight = rgba(72, 84, 92);t.panelInset = rgba(31, 37, 42);
    t.titleTop = rgba(70, 80, 87);t.titleBottom = rgba(57, 66, 72);t.titleActiveTop = rgba(86, 98, 106);t.titleActiveBottom = rgba(68, 79, 86);t.titleText = rgba(214, 222, 226);
    t.border = rgba(24, 29, 33);t.borderLight = rgba(92, 105, 113);t.shadow = rgba(0, 0, 0, 90);
    t.text = rgba(201, 211, 216);t.textDim = rgba(140, 153, 160);t.textBright = rgba(240, 244, 246);t.textDisabled = rgba(104, 115, 121);t.textOnAccent = rgba(34, 26, 16);
    t.accent = rgba(247, 160, 60);t.accentDim = rgba(155, 104, 48);t.green = rgba(142, 226, 88);t.greenDim = rgba(46, 66, 44);t.red = rgba(240, 84, 76);t.redDim = rgba(92, 44, 44);
    t.yellow = rgba(240, 214, 92);t.blue = rgba(104, 178, 240);
    t.buttonTop = rgba(83, 95, 103);t.buttonBottom = rgba(66, 77, 84);t.buttonHoverTop = rgba(98, 111, 120);t.buttonHoverBottom = rgba(78, 90, 98);
    t.buttonDownTop = rgba(44, 52, 57);t.buttonDownBottom = rgba(54, 63, 69);t.buttonBorder = rgba(27, 32, 36);
    t.field = rgba(30, 36, 40);t.fieldBorder = rgba(20, 24, 27);t.fieldFocus = rgba(247, 160, 60);t.fieldText = rgba(214, 224, 228);t.placeholder = rgba(98, 110, 117);
    t.lcd = rgba(20, 26, 29);t.lcdText = rgba(156, 232, 110);t.lcdGhost = rgba(32, 46, 34);t.lcdLabel = rgba(104, 126, 110);
    t.knobBody = rgba(70, 81, 88);t.knobRim = rgba(30, 36, 40);t.knobTrack = rgba(32, 38, 42);t.knobValue = rgba(247, 160, 60);t.knobPointer = rgba(236, 240, 242);
    t.menu = rgba(45, 53, 58);t.menuHover = rgba(247, 160, 60);t.menuText = rgba(206, 215, 220);t.menuShortcut = rgba(128, 141, 148);t.separator = rgba(30, 36, 40);
    t.selection = rgba(247, 160, 60, 52);t.selectionBorder = rgba(247, 160, 60);t.hover = rgba(255, 255, 255, 18);
    t.tooltip = rgba(232, 236, 214);t.tooltipText = rgba(30, 32, 26);t.hintText = rgba(186, 198, 204);
    t.scrollTrack = rgba(34, 41, 45);t.scrollThumb = rgba(84, 97, 105);t.scrollThumbHover = rgba(110, 125, 134);
    t.gridBg = rgba(40, 49, 55);t.gridRowWhite = rgba(52, 62, 69);t.gridRowBlack = rgba(43, 52, 58);t.gridBar = rgba(23, 28, 32);t.gridBeat = rgba(33, 40, 45);
    t.gridStep = rgba(47, 56, 62);t.gridOctave = rgba(28, 34, 38);t.gridTuning = rgba(110, 168, 220, 70);
    t.keyWhite = rgba(222, 226, 228);t.keyBlack = rgba(36, 40, 44);t.keyWhiteDown = rgba(247, 176, 92);t.keyBlackDown = rgba(196, 122, 44);t.keyLabel = rgba(96, 104, 110);t.keyEdge = rgba(150, 158, 163);
    t.note = rgba(118, 206, 132);t.noteTop = rgba(152, 226, 162);t.noteBorder = rgba(34, 78, 44);t.noteText = rgba(20, 52, 28);
    t.noteSelected = rgba(242, 130, 124);t.noteSelectedTop = rgba(250, 168, 160);t.noteSelectedBorder = rgba(110, 36, 36);t.noteGhost = rgba(170, 186, 194, 70);
    t.playhead = rgba(247, 160, 60);t.rulerTop = rgba(60, 70, 77);t.rulerBottom = rgba(46, 55, 61);t.rulerText = rgba(196, 206, 211);t.loopRange = rgba(247, 160, 60, 46);t.marker = rgba(132, 196, 240);
    t.meterLow = rgba(118, 214, 86);t.meterMid = rgba(236, 210, 76);t.meterHigh = rgba(240, 84, 64);t.meterBack = rgba(22, 27, 30);
    t.clipColors = {rgba(110, 170, 204), rgba(134, 196, 112), rgba(214, 160, 92), rgba(196, 118, 164), rgba(140, 132, 210),
                    rgba(92, 186, 168), rgba(212, 120, 104), rgba(186, 186, 96), rgba(116, 140, 196), rgba(170, 134, 104)};
    return t;
}
inline Theme lightTheme() {
    Theme t = darkTheme();
    t.dark = false;t.fontGamma = 1.f;
    t.desktop = rgba(176, 186, 192);t.desktopLine = rgba(168, 178, 185);
    t.toolbarTop = rgba(226, 231, 234);t.toolbarBottom = rgba(204, 211, 215);t.toolbarLine = rgba(150, 160, 166);
    t.panel = rgba(222, 227, 230);t.panelAlt = rgba(210, 216, 220);t.panelDark = rgba(196, 203, 208);t.panelLight = rgba(238, 241, 243);t.panelInset = rgba(184, 192, 197);
    t.titleTop = rgba(200, 208, 213);t.titleBottom = rgba(184, 193, 199);t.titleActiveTop = rgba(214, 222, 227);t.titleActiveBottom = rgba(196, 205, 211);t.titleText = rgba(36, 44, 50);
    t.border = rgba(132, 143, 150);t.borderLight = rgba(246, 248, 249);t.shadow = rgba(30, 40, 46, 60);
    t.text = rgba(38, 46, 52);t.textDim = rgba(92, 104, 112);t.textBright = rgba(14, 20, 24);t.textDisabled = rgba(140, 150, 156);
    t.buttonTop = rgba(244, 246, 247);t.buttonBottom = rgba(219, 225, 229);t.buttonHoverTop = rgba(252, 253, 253);t.buttonHoverBottom = rgba(232, 237, 240);
    t.buttonDownTop = rgba(196, 204, 209);t.buttonDownBottom = rgba(210, 217, 221);t.buttonBorder = rgba(140, 150, 157);
    t.field = rgba(250, 251, 252);t.fieldBorder = rgba(146, 156, 163);t.fieldText = rgba(26, 34, 40);t.placeholder = rgba(150, 160, 166);
    t.lcd = rgba(38, 46, 50);t.lcdText = rgba(156, 232, 110);t.lcdGhost = rgba(50, 64, 54);t.lcdLabel = rgba(140, 160, 146);
    t.knobBody = rgba(232, 236, 238);t.knobRim = rgba(118, 129, 136);t.knobTrack = rgba(186, 194, 199);t.knobPointer = rgba(40, 48, 54);
    t.menu = rgba(242, 244, 246);t.menuText = rgba(32, 40, 46);t.menuShortcut = rgba(112, 122, 129);t.separator = rgba(196, 203, 208);
    t.hover = rgba(0, 0, 0, 16);t.hintText = rgba(54, 64, 70);
    t.scrollTrack = rgba(204, 210, 214);t.scrollThumb = rgba(160, 170, 177);t.scrollThumbHover = rgba(134, 145, 152);
    t.gridBg = rgba(214, 220, 224);t.gridRowWhite = rgba(232, 236, 239);t.gridRowBlack = rgba(214, 220, 224);t.gridBar = rgba(140, 150, 157);t.gridBeat = rgba(184, 192, 198);
    t.gridStep = rgba(206, 213, 217);t.gridOctave = rgba(160, 170, 177);t.gridTuning = rgba(54, 120, 190, 70);
    t.keyBlack = rgba(52, 58, 64);t.keyLabel = rgba(110, 118, 124);
    t.noteBorder = rgba(46, 104, 60);t.noteSelectedBorder = rgba(140, 50, 50);t.noteGhost = rgba(80, 96, 104, 60);
    t.rulerTop = rgba(214, 221, 225);t.rulerBottom = rgba(196, 204, 209);t.rulerText = rgba(40, 48, 54);t.marker = rgba(40, 120, 190);
    t.meterBack = rgba(60, 68, 74);
    return t;
}
} // namespace cw::gui
