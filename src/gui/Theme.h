// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include "gui/Canvas.h"
#include <array>
namespace cw::gui {
enum class SkinSurface {Desktop, Panel, TitleBar, Toolbar, Arrangement, PianoRoll, Button, GlassDecoration, ScorePreview, Count};
struct SkinTexture {
    std::shared_ptr<const Texture> image;
    float opacity = .3f;
    bool cover = false;
};
// Palette in the spirit of classic hardware-styled DAWs: slate panels, recessed
// LCD fields, orange selection and green status lights.
struct Theme {
    bool dark = true;
    int fontSize = 12, smallFont = 11, titleFont = 12;
    float fontGamma = .82f;
    struct WindowGlass {
        float blur = 0;
        float tintOpacity = .60f;
        float riseSpeed = 0;
    } windowGlass;
    Rgba desktop, desktopLine;                 // workspace behind floating windows
    Rgba toolbarTop, toolbarBottom, toolbarLine;
    Rgba panel, panelAlt, panelDark, panelLight, panelInset;
    Rgba titleTop, titleBottom, titleActiveTop, titleActiveBottom, titleText;
    Rgba border, borderLight, shadow;
    Rgba windowFrame = 0; // Opts into a themed frame for the main and floating windows.
    Rgba text, textDim, textBright, textDisabled, textOnAccent;
    Rgba accent, accentDim, green, greenDim, red, redDim, yellow, blue;
    Rgba dangerButton, dangerDisabled, textOnDanger, textOnDangerDisabled;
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
    std::array<Rgba, 32> clipColors{};
    std::array<SkinTexture, std::size_t(SkinSurface::Count)> skin{};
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
    t.dangerButton = t.redDim;t.dangerDisabled = rgba(74, 58, 60);
    t.textOnDanger = rgba(255, 245, 243);t.textOnDangerDisabled = rgba(218, 200, 201);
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
                    rgba(92, 186, 168), rgba(212, 120, 104), rgba(186, 186, 96), rgba(116, 140, 196), rgba(170, 134, 104),
                    rgba(83, 174, 218), rgba(160, 185, 95), rgba(225, 135, 81), rgba(174, 109, 194), rgba(99, 161, 143),
                    rgba(220, 111, 133), rgba(122, 177, 228), rgba(190, 150, 78), rgba(142, 192, 166), rgba(186, 136, 215),
                    rgba(214, 155, 160), rgba(96, 154, 183), rgba(200, 174, 121), rgba(104, 158, 109), rgba(231, 164, 133),
                    rgba(153, 147, 182), rgba(118, 192, 192), rgba(181, 118, 127), rgba(181, 194, 139), rgba(134, 155, 216),
                    rgba(195, 159, 191), rgba(192, 153, 115)};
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
    t.dangerButton = rgba(250, 193, 192);t.dangerDisabled = rgba(248, 232, 231);
    t.textOnDanger = rgba(69, 22, 25);t.textOnDangerDisabled = rgba(91, 62, 66);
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
inline Theme porcelainTheme() {
    Theme t = lightTheme();
    t.desktop = rgba(184, 215, 237); t.desktopLine = rgba(176, 207, 231);
    t.toolbarTop = rgba(225, 244, 255); t.toolbarBottom = rgba(179, 217, 243); t.toolbarLine = rgba(112, 159, 192);
    t.panel = rgba(221, 240, 252); t.panelAlt = rgba(208, 232, 249); t.panelDark = rgba(193, 222, 245);
    t.panelLight = rgba(243, 250, 255); t.panelInset = rgba(183, 215, 239);
    t.titleTop = rgba(222, 240, 253); t.titleBottom = rgba(188, 218, 239);
    t.titleActiveTop = rgba(239, 249, 255); t.titleActiveBottom = rgba(166, 210, 243);
    t.border = rgba(120, 161, 192); t.borderLight = rgba(248, 252, 255);
    t.text = rgba(31, 65, 93); t.textDim = rgba(64, 100, 128); t.titleText = t.text;
    t.accent = rgba(39, 112, 176); t.accentDim = rgba(132, 188, 228); t.textOnAccent = rgba(247, 252, 255);
    t.buttonTop = rgba(247, 252, 255); t.buttonBottom = rgba(197, 225, 245); t.buttonBorder = t.border;
    t.buttonHoverTop = rgba(255, 255, 255); t.buttonHoverBottom = rgba(181, 218, 246);
    t.buttonDownTop = rgba(170, 209, 239); t.buttonDownBottom = rgba(209, 234, 251);
    t.field = rgba(245, 251, 255); t.fieldBorder = t.border; t.fieldFocus = t.accent;
    t.menu = rgba(238, 248, 255); t.menuHover = t.accent; t.menuText = t.text;
    t.separator = rgba(181, 213, 235); t.selection = withAlpha(t.accent, .22f); t.selectionBorder = t.accent;
    t.gridBg = rgba(206, 229, 248); t.gridRowWhite = rgba(226, 241, 253); t.gridRowBlack = rgba(208, 229, 247);
    t.gridBar = rgba(119, 164, 199); t.gridBeat = rgba(175, 206, 229); t.gridStep = rgba(190, 215, 239);
    t.gridOctave = rgba(138, 178, 208);
    t.rulerTop = rgba(225, 243, 255); t.rulerBottom = rgba(191, 222, 244); t.rulerText = t.text;
    t.knobBody = rgba(218, 239, 251); t.knobRim = t.border; t.knobValue = t.accent;
    t.scrollTrack = rgba(191, 220, 241); t.scrollThumb = rgba(121, 173, 210); t.scrollThumbHover = t.accentDim;
    t.playhead = rgba(27, 109, 184); t.loopRange = withAlpha(t.playhead, .20f);
    return t;
}
inline Theme wisteriaTheme() {
    Theme t = lightTheme();
    const auto gray = [](int value) { return rgba(value, value, value); };
    const auto periwinkle = rgba(161, 161, 255);
    t.windowFrame = periwinkle;
    t.titleTop = t.titleBottom = t.titleActiveTop = t.titleActiveBottom = periwinkle;
    t.titleText = gray(26);

    t.desktop = gray(161);
    t.desktopLine = gray(156);
    t.toolbarTop = gray(251);
    t.toolbarBottom = gray(241);
    t.toolbarLine = gray(177);
    t.panel = gray(251);
    t.panelAlt = gray(237);
    t.panelDark = gray(237);
    t.panelLight = gray(255);
    t.panelInset = gray(225);
    t.border = gray(169);
    t.borderLight = gray(255);
    t.text = gray(34);
    t.textBright = gray(19);
    t.textDim = gray(92);
    t.textDisabled = gray(136);
    t.hintText = t.textDim;

    t.accent = rgba(75, 75, 88);
    t.accentDim = rgba(143, 143, 157);
    t.textOnAccent = gray(255);
    t.buttonTop = gray(255);
    t.buttonBottom = gray(235);
    t.buttonHoverTop = gray(251);
    t.buttonHoverBottom = gray(225);
    t.buttonDownTop = gray(213);
    t.buttonDownBottom = gray(236);
    t.buttonBorder = gray(164);
    t.field = gray(255);
    t.fieldBorder = gray(172);
    t.fieldFocus = t.accent;
    t.fieldText = t.textBright;
    t.lcd = gray(241);
    t.lcdText = gray(41);
    t.lcdGhost = gray(216);
    t.lcdLabel = t.textDim;
    t.knobBody = gray(237);
    t.knobRim = t.buttonBorder;
    t.knobTrack = gray(196);
    t.knobValue = t.accent;
    t.knobPointer = t.text;
    t.menu = gray(251);
    t.menuHover = t.accent;
    t.menuText = t.text;
    t.menuShortcut = t.textDim;
    t.separator = gray(206);
    t.selection = withAlpha(t.accent, .17f);
    t.selectionBorder = t.accent;
    t.hover = withAlpha(gray(0), .08f);
    t.tooltip = gray(251);
    t.tooltipText = t.textBright;
    t.scrollTrack = gray(229);
    t.scrollThumb = gray(168);
    t.scrollThumbHover = gray(145);

    t.gridBg = t.desktop;
    t.gridRowWhite = gray(225);
    t.gridRowBlack = gray(209);
    t.gridBar = gray(145);
    t.gridBeat = gray(178);
    t.gridStep = gray(196);
    t.gridOctave = gray(159);
    t.gridTuning = withAlpha(t.accent, .16f);
    t.rulerTop = gray(248);
    t.rulerBottom = gray(231);
    t.rulerText = t.text;
    t.keyWhite = gray(250);
    t.keyBlack = gray(57);
    t.keyWhiteDown = gray(201);
    t.keyBlackDown = t.accent;
    t.keyEdge = gray(169);
    t.playhead = rgba(209, 122, 51);
    t.marker = t.accent;
    t.loopRange = withAlpha(t.playhead, .16f);
    return t;
}
inline void drawSkinTexture(DrawList &draw, Rect r, const SkinTexture &texture) {
    if (r.empty() || !texture.image) return;
    if (!texture.cover) {draw.texture(r, texture.image, texture.opacity);return;}
    const auto &image = *texture.image;
    const float scale = std::max(r.w / image.width, r.h / image.height);
    draw.pushClip(r);
    draw.texture(r.centered(image.width * scale, image.height * scale), texture.image, texture.opacity);
    draw.popClip();
}
inline void drawSkin(DrawList &draw, Rect r, const Theme &theme, SkinSurface surface) {
    drawSkinTexture(draw, r, theme.skin[std::size_t(surface)]);
}
} // namespace cw::gui
