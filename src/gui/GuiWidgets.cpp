// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "gui/Gui.h"
#include "gui/FaderGeometry.h"
#include "gui/MenuAppearance.h"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <numbers>
namespace cw::gui {
namespace {
constexpr float pi = std::numbers::pi_v<float>;
constexpr float knobFrom = .75f * pi, knobTo = 2.25f * pi;
// "Label##key": text before ## is shown, the whole string identifies the control.
std::string_view visible(std::string_view label) {
    const auto at = label.find("##");
    return at == std::string_view::npos ? label : label.substr(0, at);
}
Rgba pick(Rgba c, Rgba fallback) {return c ? c : fallback;}
std::string format(const char *fmt, double value) {
    char buffer[64];
    std::snprintf(buffer, sizeof(buffer), fmt ? fmt : "%.2f", value);
    return buffer;
}
} // namespace

// ---------------------------------------------------------------- passive
void Gui::panel(Rect r, Rgba fill, Rgba border, float radius) {
    if(radius > 0) {dl().roundFill(r, radius, fill);if(border)dl().roundStroke(r, radius, border);}
    else {dl().fill(r, fill);if(border)dl().stroke(r, border);}
}
void Gui::inset(Rect r) {
    dl().fill(r, theme_.field);
    dl().stroke(r, theme_.fieldBorder);
    dl().hline(r.x + 1, r.right() - 1, r.y + 1, withAlpha(0, theme_.dark ? .35f : .08f));
}
void Gui::label(Rect r, std::string_view s, Rgba color, int size, Align align) {
    dl().textIn(font_, r, s, pick(color, theme_.text), size ? size : theme_.fontSize, align);
}
void Gui::text(float x, float y, std::string_view s, Rgba color, int size) {
    dl().text(font_, x, y, s, pick(color, theme_.text), size ? size : theme_.fontSize);
}
float Gui::wrappedHeight(float width, std::string_view s, int size) {
    size = size ? size : theme_.fontSize;
    return float(font_.wrap(s, size, width).size() * std::size_t(font_.lineHeight(size)));
}
float Gui::textWrapped(Rect r, std::string_view s, Rgba color, int size) {
    size = size ? size : theme_.fontSize;
    const float lh = float(font_.lineHeight(size));
    float y = r.y;
    for(auto line : font_.wrap(s, size, r.w)) {
        if(r.h > 0 && y + lh > r.bottom() + 1)break;
        dl().text(font_, r.x, y, line, pick(color, theme_.text), size);
        y += lh;
    }
    return y - r.y;
}
void Gui::separator(Rect r, bool vertical) {
    if(vertical) {
        dl().vline(std::floor(r.cx()), r.y, r.bottom(), theme_.separator);
        dl().vline(std::floor(r.cx()) + 1, r.y, r.bottom(), withAlpha(theme_.borderLight, .18f));
    } else {
        dl().hline(r.x, r.right(), std::floor(r.cy()), theme_.separator);
        dl().hline(r.x, r.right(), std::floor(r.cy()) + 1, withAlpha(theme_.borderLight, .18f));
    }
}
void Gui::icon(Rect r, Icon i, Rgba color) {drawIcon(dl(), i, r, pick(color, theme_.text));}

// ---------------------------------------------------------------- buttons
bool Gui::button(std::string_view labelText, Rect r, ButtonStyle style, bool enabled, std::string_view hintText,
                 float flatRadius) {
    if (!placeControl(labelText, r)) return false;
    const auto p = behavior(id(labelText), r, enabled);
    const auto &t = theme_;
    const bool down = p.held && p.hovered;
    Rgba text = enabled ? t.text : t.textDisabled;
    switch(style) {
    case ButtonStyle::Accent:
        dl().roundGradient(r, 2, down ? t.accentDim : lighten(t.accent, p.hovered ? .12f : 0), down ? t.accentDim : darken(t.accent, .12f));
        dl().roundStroke(r, 2, darken(t.accent, .45f));
        text = enabled ? t.textOnAccent : withAlpha(t.textOnAccent, .5f);
        break;
    case ButtonStyle::Flat:
    case ButtonStyle::Tool:
        if(p.hovered || down)dl().roundFill(r, flatRadius, down ? t.panelInset : t.hover);
        break;
    case ButtonStyle::Danger: {
        const auto base=enabled ? t.dangerButton : t.dangerDisabled;
        const auto top=down ? darken(base, .18f) : p.hovered ? lighten(base, .16f) : base;
        dl().roundGradient(r, 2, top, darken(base, down ? .10f : .15f));
        dl().roundStroke(r, 2, t.buttonBorder);
        text = enabled ? t.textOnDanger : t.textOnDangerDisabled;
        break;
    }
    default:
        dl().roundGradient(r, 2, down ? t.buttonDownTop : p.hovered ? t.buttonHoverTop : t.buttonTop,
                           down ? t.buttonDownBottom : p.hovered ? t.buttonHoverBottom : t.buttonBottom);
        dl().roundStroke(r, 2, t.buttonBorder);
        if(!down)dl().hline(r.x + 2, r.right() - 2, r.y + 1, withAlpha(0xffffffu, t.dark ? .08f : .5f));
        break;
    }
    if (style == ButtonStyle::Normal && enabled) drawSkin(dl(), r.shrink(2), t, SkinSurface::Button);
    dl().textIn(font_, r.shrink(4, 0), visible(labelText), text, t.fontSize, Align::Center);
    if(p.hovered)hint(hintText);
    return buttonEnter(id(labelText), r, enabled) || (p.clicked && enabled);
}
bool Gui::iconButton(std::string_view key, Icon ic, Rect r, bool on, std::string_view hintText, bool enabled, Rgba onColor) {
    if (!placeControl(key, r)) return false;
    const auto p = behavior(id(key), r, enabled);
    const auto &t = theme_;
    if(on)dl().roundFill(r, 2, t.panelInset);
    if(p.hovered)dl().roundFill(r, 2, p.held ? t.panelInset : t.hover);
    if(on)dl().roundStroke(r, 2, withAlpha(t.border, .9f));
    const Rgba color = !enabled ? t.textDisabled : on ? pick(onColor, t.accent) : p.hovered ? t.textBright : t.text;
    const float pad = std::max(3.f, std::min(r.w, r.h) * .2f);
    drawIcon(dl(), ic, r.shrink(pad), color);
    if(p.hovered)hint(hintText);
    return buttonEnter(id(key), r, enabled) || (p.clicked && enabled);
}
bool Gui::toggle(std::string_view labelText, Rect r, bool &value, bool enabled, std::string_view hintText) {
    if (!placeControl(labelText, r)) return false;
    const auto p = behavior(id(labelText), r, enabled);
    const auto &t = theme_;
    dl().roundGradient(r, 2, value ? t.buttonDownTop : p.hovered ? t.buttonHoverTop : t.buttonTop, value ? t.buttonDownBottom : p.hovered ? t.buttonHoverBottom : t.buttonBottom);
    dl().roundStroke(r, 2, t.buttonBorder);
    const Rect lamp{r.x + 6, r.cy() - 3, 6, 6};
    dl().roundFill(lamp, 1, value ? t.green : t.greenDim);
    if(value)dl().roundFill(lamp.grow(2), 3, withAlpha(t.green, .18f));
    dl().textIn(font_, {r.x + 16, r.y, r.w - 20, r.h}, visible(labelText), enabled ? (value ? t.textBright : t.text) : t.textDisabled, t.fontSize, Align::Center);
    if(p.hovered)hint(hintText);
    if(p.clicked && enabled) {value = !value;return true;}
    return false;
}
bool Gui::checkbox(std::string_view labelText, Rect r, bool &value, bool enabled, std::string_view hintText, ControlMenu menu) {
    if (!placeControl(labelText, r)) return false;
    const auto p = behavior(id(labelText), r, enabled);
    const auto &t = theme_;
    const Rect box{r.x + 1, std::floor(r.cy() - 6), 12, 12};
    dl().fill(box, t.field);
    dl().stroke(box, p.hovered ? t.accent : t.fieldBorder);
    if(value) {
        dl().fill(box.shrink(2), enabled ? t.green : t.textDisabled);
        dl().fill({box.x + 2, box.y + 2, box.w - 4, 3}, withAlpha(0xffffffu, .25f));
    }
    const auto shown = visible(labelText);
    if(!shown.empty())dl().textIn(font_, {box.right() + 6, r.y, r.right() - box.right() - 6, r.h}, shown, enabled ? t.text : t.textDisabled, t.fontSize);
    if(p.hovered)hint(hintText);
    if(p.clicked && enabled) {value = !value;return true;}
    if (menu.defaultValue && controlResetMenu(id(labelText), r, enabled, nullptr)) {
        value = *menu.defaultValue != 0;
        return true;
    }
    return false;
}
bool Gui::led(std::string_view key, Rect r, bool &on, std::string_view hintText, Rgba color, ControlMenu menu) {
    if (!placeControl(key, r)) return false;
    const auto p = behavior(id(key), r);
    const Rgba lit = pick(color, theme_.green);
    const float radius = std::min(r.w, r.h) * .32f;
    const Vec2 c{r.cx(), r.cy()};
    dl().circle(c, radius + 1.2f, theme_.border);
    dl().circle(c, radius, on ? lit : mix(lit, theme_.panelInset, .78f));
    if(on) {dl().circle({c.x - radius * .3f, c.y - radius * .35f}, radius * .35f, withAlpha(0xffffffu, .45f));dl().circle(c, radius + 3, withAlpha(lit, .12f));}
    if(p.hovered) {hint(hintText);dl().ring(c, radius + 2.5f, withAlpha(theme_.textBright, .25f), 1);}
    if(p.clicked) {on = !on;return true;}
    if (menu.defaultValue && controlResetMenu(id(key), r, true, nullptr)) {
        on = *menu.defaultValue != 0;
        return true;
    }
    return false;
}
bool Gui::radio(std::string_view labelText, Rect r, bool selected, bool enabled) {
    if (!placeControl(labelText, r)) return false;
    const auto p = behavior(id(labelText), r, enabled);
    const Vec2 c{r.x + 7, r.cy()};
    dl().circle(c, 6, theme_.fieldBorder);
    dl().circle(c, 5, theme_.field);
    if(selected)dl().circle(c, 3, enabled ? theme_.accent : theme_.textDisabled);
    dl().textIn(font_, {r.x + 18, r.y, r.w - 18, r.h}, visible(labelText), enabled ? theme_.text : theme_.textDisabled, theme_.fontSize);
    return p.clicked && enabled;
}
bool Gui::selectable(std::string_view labelText, Rect r, bool selected, bool enabled, Icon ic) {
    if (!placeControl(labelText, r)) return false;
    const auto p = behavior(id(labelText), r, enabled);
    const auto &t = theme_;
    if(selected) {dl().fill(r, t.selection);dl().fill({r.x, r.y, 2, r.h}, t.accent);}
    else if(p.hovered)dl().fill(r, t.hover);
    float x = r.x + 6;
    if(ic != Icon::None) {drawIcon(dl(), ic, {x, r.cy() - 7, 14, 14}, selected ? t.accent : t.textDim);x += 19;}
    dl().textIn(font_, {x, r.y, r.right() - x - 4, r.h}, visible(labelText), !enabled ? t.textDisabled : selected ? t.textBright : t.text, t.fontSize);
    return p.clicked && enabled;
}
int Gui::segmented(std::string_view key, Rect r, std::span<const std::string_view> labels, int current, bool enabled) {
    if (!placeControl(key, r)) return current;
    if(labels.empty())return current;
    Scope scope(*this, key);
    const auto &t = theme_;
    dl().roundFill(r, 2, t.panelInset);
    dl().roundStroke(r, 2, t.border);
    const float w = r.w / float(labels.size());
    int result = current;
    for(std::size_t i = 0; i < labels.size(); ++i) {
        const Rect cell{std::round(r.x + w * float(i)), r.y, std::round(w), r.h};
        const auto p = behavior(id(std::uint64_t(i)), cell, enabled);
        const bool on = int(i) == current;
        if(on)dl().roundGradient(cell.shrink(2), 2, t.buttonTop, t.buttonBottom);
        else if(p.hovered)dl().fill(cell.shrink(2), t.hover);
        if(i)dl().vline(cell.x, r.y + 4, r.bottom() - 4, t.border);
        dl().textIn(font_, cell.shrink(3, 0), labels[i], !enabled ? t.textDisabled : on ? t.accent : t.text, t.fontSize, Align::Center);
        if(p.clicked && enabled)result = int(i);
    }
    return result;
}

bool Gui::controlResetMenu(Id control, Rect r, bool canReset, bool *automation) {
    if ((!canReset && !automation) || r.empty()) return false;
    Scope scope(*this, control);
    constexpr auto key = "parameter-context";
    if (pressed(1) && !anyActive() && hoverable(r)) openPopup(key);
    if (!beginPopup(key, r, 210, 0, Side::Below)) return false;
    const bool reset = menuItem(resetControlLabel_, {}, false, canReset);
    if (automation && menuItem(automateControlLabel_, {}, false, true, Icon::Automation)) *automation = true;
    endPopup();
    return reset;
}

// ---------------------------------------------------------------- continuous controls
bool Gui::dragValue(Id cid, Rect r, double &value, double lo, double hi, double unitsPerPixel, double defaultValue, bool enabled) {
    const auto p = behavior(cid, r, enabled);
    const double before = value;
    if(p.pressed) {dragStartValue_ = value;dragStartMouse_ = input_.mouse;}
    // The last motion may share the mouse-up frame. Only sample an
    // actual release from this control, never a cancelled or stationary drag.
    const bool finalMove=p.released && released(0) && !p.pressed && mouseDelta().y!=0;
    if(p.doubleClicked && enabled)dragStartValue_ = value = defaultValue;
    else if(enabled && ((isActive(cid) && p.held) || finalMove)) {
        const double fine = shift() ? .1 : 1;
        value = std::clamp(dragStartValue_ + double(dragStartMouse_.y - input_.mouse.y) * unitsPerPixel * fine, lo, hi);
        setCursor(Cursor::ResizeV);
    }
    if(p.hovered && enabled && wheel().y != 0 && !ctrl()) {
        value = std::clamp(value + double(wheel().y) * unitsPerPixel * (shift() ? 1 : 8), lo, hi);
        consumeWheel();
    }
    return value != before;
}
bool Gui::knob(std::string_view key, Rect r, double &value, double lo, double hi, double defaultValue, std::string_view hintText, KnobStyle style, const char *fmt, bool enabled, bool *createAutomation) {
    if (!placeControl(key, r)) return false;
    const Id kid = id(key);
    bool changed = dragValue(kid, r, value, lo, hi, (hi - lo) / 180, defaultValue, enabled);
    if (controlResetMenu(kid, r, enabled, createAutomation)) {value = std::clamp(defaultValue, lo, hi);changed = true;}
    const auto &t = theme_;
    const float side = std::min(r.w, r.h);
    const Vec2 c{r.cx(), r.cy()};
    const float outer = side * .5f - 1.5f, body = side * .5f - 4.5f;
    const float norm = hi > lo ? float((value - lo) / (hi - lo)) : 0;
    const float angle = knobFrom + (knobTo - knobFrom) * std::clamp(norm, 0.f, 1.f);
    dl().arc(c, outer, knobFrom, knobTo, t.knobTrack, 2.5f);
    const Rgba valueColor = enabled ? t.knobValue : t.textDisabled;
    if(style == KnobStyle::Bipolar) {
        const float mid = (knobFrom + knobTo) * .5f;
        if(std::abs(angle - mid) > .02f)dl().arc(c, outer, std::min(mid, angle), std::max(mid, angle), valueColor, 2.5f);
    } else if(norm > .005f)dl().arc(c, outer, knobFrom, angle, valueColor, 2.5f);
    dl().circle(c, body + 1, t.knobRim);
    dl().circle(c, body, t.knobBody);
    dl().circle({c.x, c.y - body * .25f}, body * .72f, withAlpha(0xffffffu, t.dark ? .05f : .3f));
    const Vec2 tip{c.x + std::cos(angle) * body * .82f, c.y + std::sin(angle) * body * .82f};
    const Vec2 base{c.x + std::cos(angle) * body * .25f, c.y + std::sin(angle) * body * .25f};
    dl().line(base, tip, enabled ? t.knobPointer : t.textDisabled, std::max(1.6f, side * .07f));
    const bool hovered = hot_ == kid || isActive(kid);
    if(hovered && enabled) {
        std::string text(hintText);
        if(fmt && *fmt) {
            if(!text.empty())text += ": ";
            text += format(fmt, value);
        }
        hint(text);
    }
    return changed;
}
bool Gui::slider(std::string_view key, Rect r, double &value, double lo, double hi, const char *fmt, bool enabled, bool logarithmic, ControlMenu menu, double dragStep) {
    if (!placeControl(key, r)) return false;
    const Id sid = id(key);
    auto editing = typedNumbers_.find(sid);
    if(editing != typedNumbers_.end()) {
        bool changed = false;
        if(editText(sid, r, editing->second, false, true, {}, true)) {
            char *end = nullptr;
            const double parsed = std::strtod(editing->second.c_str(), &end);
            if(end != editing->second.c_str() && std::isfinite(parsed)) {value = std::clamp(parsed, lo, hi);changed = true;}
        }
        if(focused_ != sid)typedNumbers_.erase(sid);
        return changed;
    }
    const auto p = behavior(sid, r, enabled);
    const double before = value;
    const bool useLog = logarithmic && lo > 0 && hi > lo;
    auto toNorm = [&](double v) {return useLog ? std::log(v / lo) / std::log(hi / lo) : (v - lo) / (hi - lo);};
    auto fromNorm = [&](double n) {n = std::clamp(n, 0., 1.);return useLog ? lo * std::pow(hi / lo, n) : lo + (hi - lo) * n;};
    if(p.doubleClicked && enabled) {typedNumbers_[sid] = format(fmt, value);focus(sid);edit_.selectAllOnFocus = true;return false;}
    const float trackWidth=std::max(1.f,r.w-4);
    if(dragStep>0){
        if(p.pressed){dragStartValue_=value;dragStartMouse_=pressPosition();}
        if(enabled && (p.held || (p.released && released(0)))){
            const double delta=(hi-lo)*double(input_.mouse.x-dragStartMouse_.x)/trackWidth;
            // Quantize the change so an entered fraction survives a drag.
            value=std::clamp(dragStartValue_+std::trunc(delta/dragStep)*dragStep,lo,hi);
        }
    }else if(enabled && ((isActive(sid) && p.held) ||
                        ((menu.commitDragOnRelease || menu.sampleDragEnd) && p.released && released(0)))){
        value=fromNorm(double((input_.mouse.x-r.x-2)/trackWidth));
    }
    if(p.hovered && enabled && wheel().y != 0 && !ctrl()) {value = fromNorm(toNorm(value) + wheel().y * (shift() ? .002 : .02));consumeWheel();}
    if ((menu.defaultValue || menu.createAutomation) &&
        controlResetMenu(sid, r, enabled && menu.defaultValue.has_value(), menu.createAutomation))
        value = std::clamp(*menu.defaultValue, lo, hi);
    const auto &t = theme_;
    const float n = float(std::clamp(toNorm(value), 0., 1.));
    if(menu.bipolarTrack && lo<0. && hi>0. && r.w>=12) {
        const float cy=std::round(r.cy());
        const Rect track{r.x+2,cy-3,trackWidth,6};
        const float zero=std::round(track.x+trackWidth*float(toNorm(0.)));
        const float x=std::round(track.x+trackWidth*n);
        dl().fill(track,t.field);
        dl().stroke(track,t.fieldBorder);
        for(const float f:{.25f,.75f})dl().vline(std::round(track.x+trackWidth*f),cy-4,cy+4,t.borderLight);
        if(zero!=x)dl().fill({std::min(x,zero),cy-2,std::abs(x-zero),4},enabled?t.accent:t.textDisabled);
        dl().vline(zero,cy-8,cy+8,t.textDim);
        const Rect thumb{std::clamp(x-4,r.x,r.right()-8),cy-8,8,16};
        dl().gradient(thumb,enabled?t.buttonHoverTop:t.panelLight,enabled?t.buttonBottom:t.panelDark);
        dl().stroke(thumb,enabled && (p.hovered || p.held)?t.accent:t.fieldBorder);
        dl().vline(x,cy-5,cy+5,enabled?t.accent:t.textDisabled);
    } else {
        dl().fill(r, t.field);
        const Rect fill{r.x + 1, r.y + 1, std::round((r.w - 2) * n), r.h - 2};
        dl().gradient(fill, enabled ? mix(t.accentDim, t.panelLight, .35f) : t.panelDark, enabled ? t.accentDim : t.panelDark);
        dl().fill({fill.right() - 2, r.y + 1, 2, r.h - 2}, enabled ? t.accent : t.textDisabled);
        dl().stroke(r, p.hovered ? t.borderLight : t.fieldBorder);
        dl().textIn(font_, r.shrink(4, 0), format(fmt, value), enabled ? t.textBright : t.textDisabled, t.smallFont, Align::Center);
    }
    const bool preview=menu.commitDragOnRelease && p.held && !p.released && isActive(sid);
    return !preview && value != before;
}
bool Gui::slider(std::string_view key, Rect r, float &value, float lo, float hi, const char *fmt, bool enabled, ControlMenu menu) {
    double v = value;
    const bool changed = slider(key, r, v, lo, hi, fmt, enabled, false, menu);
    value = float(v);
    return changed;
}
bool Gui::sliderInt(std::string_view key, Rect r, int &value, int lo, int hi, bool enabled, ControlMenu menu) {
    double v = value;
    const bool changed = slider(key, r, v, lo, hi, "%.0f", enabled, false, menu);
    value = int(std::lround(v));
    return changed;
}
bool Gui::fader(std::string_view key, Rect r, double &value, double lo, double hi, double defaultValue, std::string_view hintText, bool *createAutomation) {
    if (!placeControl(key, r)) return false;
    const Id fid = id(key);
    const float capH = faderCapHeight;
    bool changed = dragValue(fid, r, value, lo, hi, (hi - lo) / std::max(20.f, r.h - capH), defaultValue, true);
    if (controlResetMenu(fid, r, true, createAutomation)) {value = std::clamp(defaultValue, lo, hi);changed = true;}
    const auto &t = theme_;
    const float travel = r.h - capH;
    const Rect groove{std::round(r.cx() - 2), r.y + capH * .5f, 4, travel};
    dl().fill(groove, t.panelInset);
    dl().stroke(groove.grow(1), t.border);
    for(int k = 0; k <= 10; ++k) {
        const float ty = std::round(r.y + capH * .5f + travel * k / 10.f);
        dl().hline(r.x + 2, groove.x - 3, ty, withAlpha(t.textDim, k % 5 ? .35f : .7f));
        dl().hline(groove.right() + 3, r.right() - 2, ty, withAlpha(t.textDim, k % 5 ? .35f : .7f));
    }
    const auto cap=faderCap(r,value,lo,hi);
    dl().fill({cap.x + 2, cap.y + 2, cap.w, cap.h}, t.shadow);
    dl().roundGradient(cap, 2, t.dark ? rgba(170, 180, 186) : rgba(250, 251, 252), t.dark ? rgba(112, 122, 128) : rgba(206, 212, 216));
    dl().roundStroke(cap, 2, t.border);
    dl().hline(cap.x + 2, cap.right() - 2, cap.cy(), rgba(30, 34, 38));
    if(hot_ == fid || isActive(fid)) {
        std::string text(hintText);
        if(!text.empty())text += ": ";
        hint(text + format("%.2f", value));
    }
    return changed;
}
bool Gui::number(std::string_view key, Rect r, double &value, double lo, double hi, double step, const char *fmt, bool enabled, std::string_view suffix, ControlMenu menu) {
    if (!placeControl(key, r)) return false;
    const Id nid = id(key);
    const auto choices=menu.allowedValues;
    const auto nearestChoice=[choices](double v) {
        const auto right=std::lower_bound(choices.begin(),choices.end(),v);
        if (right==choices.begin()) return 0;
        if (right==choices.end() || v-*(right-1)<=*right-v) return int(right-choices.begin())-1;
        return int(right-choices.begin());
    };
    const auto moved=[&](double start,double units) -> double {
        if (choices.empty()) return std::clamp(start+units,lo,hi);
        const int index=std::clamp(nearestChoice(start)+int(std::lround(units)),0,int(choices.size())-1);
        return choices[index];
    };
    auto editing = typedNumbers_.find(nid);
    if(editing != typedNumbers_.end()) {
        bool changed = false;
        if(editText(nid, r, editing->second, false, true, {}, true)) {
            char *end = nullptr;
            const double parsed = std::strtod(editing->second.c_str(), &end);
            if(end != editing->second.c_str() && std::isfinite(parsed)) {
                value=choices.empty()?std::clamp(parsed,lo,hi):choices[nearestChoice(parsed)];
                changed=true;
            }
        }
        if(focused_ != nid)typedNumbers_.erase(nid);
        return changed;
    }
    const double before = value;
    const auto p = behavior(nid, r, enabled);
    if(p.pressed) {dragStartValue_ = value;dragStartMouse_ = input_.mouse;}
    if((p.doubleClicked || menu.beginTyping) && enabled) {
        typedNumbers_[nid] = format(fmt, value);
        while(!typedNumbers_[nid].empty() && typedNumbers_[nid].back() == ' ')typedNumbers_[nid].pop_back();
        focus(nid);edit_.selectAllOnFocus = true;
        return false;
    }
    const bool finalMove=p.released && released(0) && !p.pressed && mouseDelta().y!=0;
    if(enabled && ((isActive(nid) && p.held) || finalMove)) {
        const double pixels = double(dragStartMouse_.y - input_.mouse.y);
        const double units = std::trunc(pixels / 4) * step * (shift() ? .1 : 1);
        value = moved(dragStartValue_,units);
        setCursor(Cursor::ResizeV);
    }
    if(p.hovered && enabled && wheel().y != 0 && !ctrl()) {
        value=moved(value,(wheel().y>0 ? step : -step)*(shift() && choices.empty() ? .1 : 1));
        consumeWheel();
    }
    const auto &t = theme_;
    if ((menu.defaultValue || menu.createAutomation) &&
        controlResetMenu(nid, r, enabled && menu.defaultValue.has_value(), menu.createAutomation))
        value = std::clamp(*menu.defaultValue, lo, hi);
    dl().fill(r, t.lcd);
    dl().stroke(r, p.hovered ? t.borderLight : t.fieldBorder);
    std::string shown = format(fmt, value);
    if(!suffix.empty()) {shown += ' ';shown.append(suffix);}
    dl().textIn(font_, r.shrink(5, 0), shown, enabled ? t.lcdText : t.textDisabled, t.fontSize, Align::Right);
    if(p.hovered)hint("Drag up/down, scroll, or double-click to type");
    return value != before;
}
bool Gui::integer(std::string_view key, Rect r, int &value, int lo, int hi, bool enabled, std::string_view suffix, ControlMenu menu) {
    double v = value;
    const bool changed = number(key, r, v, lo, hi, 1, "%.0f", enabled, suffix, menu);
    value = int(std::lround(v));
    return changed;
}
float Gui::LcdLayout::advance(char c) const noexcept {
    return (c == ':' || c == '.') ? digitWidth * .45f : digitWidth * 1.35f;
}
float Gui::LcdLayout::xAt(std::string_view text, std::size_t index) const noexcept {
    float result = x;
    for (char c : text.substr(0, index)) result += advance(c);
    return result;
}
Gui::LcdLayout Gui::lcdLayout(Rect r, std::string_view digits, bool caption) {
    float digitCount = 0, separatorCount = 0;
    for(char c : digits)(c == ':' || c == '.' ? separatorCount : digitCount) += 1;
    float h = std::max(8.f, r.h - (caption ? 13.f : 8.f));
    const float fitWidth = (r.w - 12) / std::max(1.f, digitCount * 1.35f + separatorCount * .45f);
    h = std::min(h, fitWidth / .52f);
    const float cw = h * .52f;
    LcdLayout layout{0, std::round(r.y + (r.h - (caption ? 9.f : 0.f) - h) * .5f), h, cw};
    layout.x = std::round(r.right() - 6 - layout.xAt(digits, digits.size()));
    return layout;
}
void Gui::lcd(Rect r, std::string_view digits, Rgba color, std::string_view caption) {
    drawLcd(r, digits, {color, caption});
}
void Gui::drawLcd(Rect r, std::string_view digits, LcdStyle style, std::size_t anchor,
                  std::size_t caret, bool editing, bool blink) {
    const auto &t = theme_;
    dl().fill(r, t.lcd);
    dl().stroke(r, editing ? t.accent : t.fieldBorder);
    dl().hline(r.x + 1, r.right() - 1, r.y + 1, withAlpha(0, .4f));
    const auto layout = lcdLayout(r, digits, !style.caption.empty());
    const auto [left, y, h, cw] = layout;
    const float th = std::max(1.5f, h * .12f);
    const Rgba lit = pick(style.color, t.lcdText);
    if (editing && anchor != caret) {
        const float lo = layout.xAt(digits, std::min(anchor, caret));
        const float hi = layout.xAt(digits, std::max(anchor, caret));
        dl().roundFill({lo - 2, y - 2, hi - lo + 1, h + 4}, 2, withAlpha(lit, .24f));
    }
    // Segment bits: a b c d e f g
    auto segments = [](char c) -> unsigned {
        switch(c) {
        case '0': return 0x3f;case '1': return 0x06;case '2': return 0x5b;case '3': return 0x4f;case '4': return 0x66;
        case '5': return 0x6d;case '6': return 0x7d;case '7': return 0x07;case '8': return 0x7f;case '9': return 0x6f;
        case '-': return 0x40;case 'E': return 0x79;case 'r': return 0x50;case 'o': return 0x5c;default: return 0;
        }
    };
    float x = left;
    for(char c : digits) {
        if(c == ':' || c == '.') {
            const float dot = th * 1.1f;
            if(c == ':')dl().fill({x + cw * .12f, y + h * .28f, dot, dot}, lit);
            dl().fill({x + cw * .12f, y + h * (c == ':' ? .68f : .9f), dot, dot}, lit);
            x += cw * .45f;
            continue;
        }
        const unsigned bits = segments(c);
        auto seg = [&](int index, Rect s) {
            const bool on = bits & (1u << index);
            dl().roundFill(s, th * .4f, on ? lit : t.lcdGhost);
        };
        const float half = h * .5f;
        if(c != ' ' || true) {
            seg(0, {x + th * .6f, y, cw - th * 1.2f, th});
            seg(1, {x + cw - th, y + th * .6f, th, half - th * .9f});
            seg(2, {x + cw - th, y + half + th * .3f, th, half - th * .9f});
            seg(3, {x + th * .6f, y + h - th, cw - th * 1.2f, th});
            seg(4, {x, y + half + th * .3f, th, half - th * .9f});
            seg(5, {x, y + th * .6f, th, half - th * .9f});
            seg(6, {x + th * .6f, y + half - th * .5f, cw - th * 1.2f, th});
        }
        x += layout.advance(c);
    }
    if (editing && blink) {
        const float cx = std::round(layout.xAt(digits, caret)) - 1;
        dl().fill({cx, y - 1, 1, h + 2}, lit);
    }
    if (!style.caption.empty())
        dl().textIn(font_, {r.x + 5, r.bottom() - 13, r.w - 10, 11}, style.caption, t.lcdLabel, 9, Align::Left);
}
bool Gui::textField(std::string_view key, Rect r, std::string &text, std::string_view placeholder, bool enabled,
                    bool commitOnEnter, std::optional<std::string_view> defaultText) {
    if (!placeControl(key, r)) return false;
    const bool changed = editText(id(key), r, text, false, enabled, placeholder, commitOnEnter);
    if (defaultText && controlResetMenu(key, r, enabled)) {
        if (focused() == id(key)) unfocus();
        text.assign(*defaultText);
        return true;
    }
    return changed;
}
bool Gui::textArea(std::string_view key, Rect r, std::string &text, bool enabled) {
    if (!placeControl(key, r)) return false;
    return editText(id(key), r, text, true, enabled, {}, false);
}

// ---------------------------------------------------------------- drop-downs
bool Gui::beginCombo(std::string_view key, Rect r, std::string_view preview, float popupWidth, bool enabled, std::string_view hintText) {
    if (!placeControl(key, r)) return false;
    const Id cid = id(key);
    const auto p = behavior(cid, r, enabled);
    const auto &t = theme_;
    const bool open = isPopupOpen(key);
    dl().gradient(r, open ? t.buttonDownTop : p.hovered ? t.buttonHoverTop : t.panelDark, open ? t.buttonDownBottom : p.hovered ? t.buttonHoverBottom : t.panelInset);
    dl().stroke(r, t.border);
    dl().textIn(font_, {r.x + 6, r.y, r.w - 24, r.h}, preview, enabled ? t.text : t.textDisabled, t.fontSize);
    drawIcon(dl(), Icon::ChevronDown, {r.right() - 17, r.cy() - 6, 12, 12}, enabled ? (open ? t.accent : t.textDim) : t.textDisabled);
    if(p.hovered)hint(hintText);
    if(p.pressed && enabled)togglePopup(key);
    return beginPopup(key, r, std::max(popupWidth, r.w));
}
static bool comboList(Gui &g, std::string_view key, Rect r, int &index, std::size_t n, const std::function<std::string_view(std::size_t)> &item, bool enabled, std::string_view hintText) {
    const std::string_view preview = index >= 0 && std::size_t(index) < n ? item(std::size_t(index)) : std::string_view{};
    bool changed = false;
    if(g.beginCombo(key, r, preview, 0, enabled, hintText)) {
        for(std::size_t i = 0; i < n; ++i) {
            Gui::Scope scope(g, std::uint64_t(i));
            if(g.selectable(item(i), g.menuRow(22), int(i) == index)) {index = int(i);changed = true;g.closePopup();}
        }
        g.endCombo();
    }
    return changed;
}
bool Gui::combo(std::string_view key, Rect r, int &index, std::span<const std::string> items, bool enabled, std::string_view hintText, std::optional<int> defaultIndex) {
    if (defaultIndex && *defaultIndex >= 0 && std::size_t(*defaultIndex) < items.size() && controlResetMenu(key, r, enabled)) {
        index = *defaultIndex;
        return true;
    }
    return comboList(*this, key, r, index, items.size(), [&](std::size_t i) {return std::string_view(items[i]);}, enabled, hintText);
}
bool Gui::combo(std::string_view key, Rect r, int &index, std::span<const std::string_view> items, bool enabled, std::string_view hintText, std::optional<int> defaultIndex) {
    if (defaultIndex && *defaultIndex >= 0 && std::size_t(*defaultIndex) < items.size() && controlResetMenu(key, r, enabled)) {
        index = *defaultIndex;
        return true;
    }
    return comboList(*this, key, r, index, items.size(), [&](std::size_t i) {return items[i];}, enabled, hintText);
}

// ---------------------------------------------------------------- feedback
void Gui::progress(Rect r, float fraction, std::string_view s) {
    const auto &t = theme_;
    dl().fill(r, t.field);
    dl().fill({r.x + 1, r.y + 1, std::round((r.w - 2) * std::clamp(fraction, 0.f, 1.f)), r.h - 2}, t.accentDim);
    dl().stroke(r, t.fieldBorder);
    if(!s.empty())dl().textIn(font_, r, s, t.textBright, t.smallFont, Align::Center);
}
void Gui::meter(Rect r, float left, float right, bool vertical) {
    const auto &t = theme_;
    dl().fill(r, t.meterBack);
    auto level = [](float v) {
        if(!(v > 0))return 0.f;
        return std::clamp((20 * std::log10(v) + 60) / 66.f, 0.f, 1.f);
    };
    const float values[2]{level(left), level(right)};
    for(int ch = 0; ch < 2; ++ch) {
        Rect lane = vertical ? Rect{r.x + 1 + ch * (r.w - 2) * .5f, r.y + 1, (r.w - 2) * .5f - 1, r.h - 2}
                             : Rect{r.x + 1, r.y + 1 + ch * (r.h - 2) * .5f, r.w - 2, (r.h - 2) * .5f - 1};
        const float extent = (vertical ? lane.h : lane.w) * values[ch];
        const float total = vertical ? lane.h : lane.w;
        // Green to -6 dB, yellow to 0 dB, red above.
        const float y6 = total * (54.f / 66.f), y0 = total * (60.f / 66.f);
        auto band = [&](float from, float to, Rgba c) {
            const float a = std::min(from, extent), b = std::min(to, extent);
            if(b <= a)return;
            if(vertical)dl().fill({lane.x, lane.bottom() - b, lane.w, b - a}, c);
            else dl().fill({lane.x + a, lane.y, b - a, lane.h}, c);
        };
        band(0, y6, t.meterLow);band(y6, y0, t.meterMid);band(y0, total, t.meterHigh);
    }
}
void Gui::scrollbar(std::string_view key, Rect r, float &offset, float content, float view, bool vertical) {
    const auto &t = theme_;
    dl().fill(r, t.scrollTrack);
    if(content <= view + .5f) {offset = 0;return;}
    const float track = vertical ? r.h : r.w;
    const float thumb = std::max(18.f, track * view / content);
    const float maxOffset = content - view;
    offset = std::clamp(offset, 0.f, maxOffset);
    const float pos = (track - thumb) * offset / maxOffset;
    const Rect thumbRect = vertical ? Rect{r.x + 2, r.y + pos, r.w - 4, thumb} : Rect{r.x + pos, r.y + 2, thumb, r.h - 4};
    const Id sid = id(key);
    const auto p = behavior(sid, r);
    if(p.pressed) {
        dragStartMouse_ = input_.mouse;
        const bool onThumb = thumbRect.contains(input_.mouse);
        if(!onThumb) {
            const float at = vertical ? input_.mouse.y - r.y : input_.mouse.x - r.x;
            offset = std::clamp((at - thumb * .5f) / (track - thumb) * maxOffset, 0.f, maxOffset);
        }
        dragStartValue_ = offset;
    }
    if(isActive(sid) && p.held) {
        const float delta = vertical ? input_.mouse.y - dragStartMouse_.y : input_.mouse.x - dragStartMouse_.x;
        offset = std::clamp(float(dragStartValue_) + delta / std::max(1.f, track - thumb) * maxOffset, 0.f, maxOffset);
    }
    dl().roundFill(thumbRect, 2, p.hovered || isActive(sid) ? t.scrollThumbHover : t.scrollThumb);
}
Vec2 Gui::beginScroll(std::string_view key, Rect view, float contentHeight, float &scroll, float contentWidth, float *scrollX, bool handleWheel) {
    const Id sid = id(key);
    const bool needV = contentHeight > view.h + .5f;
    const bool needH = scrollX && contentWidth > view.w - (needV ? 10 : 0) + .5f;
    if(handleWheel && hoverable(view) && !ctrl() && !alt()) {
        const auto w = wheel();
        if(needV && w.y != 0 && !shift()) {scroll -= w.y * 48;consumeWheel();}
        else if(needH && (w.x != 0 || (shift() && w.y != 0))) {*scrollX -= (w.x != 0 ? -w.x : w.y) * 48;consumeWheel();}
    }
    Rect inner = view;
    if(needV)inner.w -= 10;
    if(needH)inner.h -= 10;
    scroll = std::clamp(scroll, 0.f, std::max(0.f, contentHeight - inner.h));
    if(scrollX)*scrollX = std::clamp(*scrollX, 0.f, std::max(0.f, contentWidth - inner.w));
    pushClip(inner);
    scrolls_.push_back({sid, view, &scroll, contentHeight, scrollX, contentWidth});
    return {std::round(inner.x - (scrollX ? *scrollX : 0)), std::round(inner.y - scroll)};
}
void Gui::endScroll(bool handleRemainingWheel) {
    if(scrolls_.empty())return;
    const auto s = scrolls_.back();
    scrolls_.pop_back();
    popClip();
    const bool needV = s.content > s.view.h + .5f;
    const bool needH = s.scrollX && s.contentWidth > s.view.w - (needV ? 10 : 0) + .5f;
    if (handleRemainingWheel && needV && hoverable(s.view) && !ctrl() && !alt() && !shift() && wheel().y != 0) {
        const float next = std::clamp(*s.scroll - wheel().y * 48, 0.f, s.content - s.view.h);
        consumeWheel();
        if (next != *s.scroll) { *s.scroll = next;requestRedraw(0); }
    }
    Scope scope(*this, s.id);
    if(needV)scrollbar("v", {s.view.right() - 10, s.view.y, 10, s.view.h - (needH ? 10 : 0)}, *s.scroll, s.content, s.view.h - (needH ? 10 : 0), true);
    if(needH)scrollbar("h", {s.view.x, s.view.bottom() - 10, s.view.w - (needV ? 10 : 0), 10}, *s.scrollX, s.contentWidth, s.view.w - (needV ? 10 : 0), false);
}

// ---------------------------------------------------------------- menus
bool Gui::menuBarItem(std::string_view key, std::string_view labelText, Rect r) {
    const Id mid = id(key);
    menuBarIds_.push_back(mid);
    const auto p = behavior(mid, r);
    const bool open = isPopupOpen(key);
    if(p.pressed)togglePopup(key);
    else if(p.hovered && !open && !openPopups_.empty() &&
            std::find(previousMenuBarIds_.begin(), previousMenuBarIds_.end(), openPopups_.front()) != previousMenuBarIds_.end())
        openPopup(key);
    const bool nowOpen = isPopupOpen(key);
    const auto &t = theme_;
    if(nowOpen)dl().fill(r, t.menu);
    else if(p.hovered)dl().fill(r, t.hover);
    dl().textIn(font_, r, labelText, nowOpen ? t.accent : t.text, t.smallFont, Align::Center);
    return nowOpen;
}
bool Gui::menuItem(std::string_view labelText, std::string_view shortcut, bool checked, bool enabled, Icon ic) {
    const Rect r = menuRow(menuItemHeight);
    const Id mid = id(labelText);
    const auto p = behavior(mid, r, enabled);
    if(p.hovered) {
        // Hovering an item of this menu closes submenus opened from it.
        const auto self = std::find(openPopups_.begin(), openPopups_.end(), popupStack_.empty() ? 0 : popupStack_.back());
        if(self != openPopups_.end() && self + 1 != openPopups_.end())openPopups_.erase(self + 1, openPopups_.end());
    }
    drawMenuItem(dl(), font_, theme_, r, visible(labelText), shortcut, checked, enabled, p.hovered, ic);
    if(p.clicked && enabled) {closeAllPopups();return true;}
    return false;
}
bool Gui::beginMenu(std::string_view labelText, bool enabled, float width) {
    const Rect r = menuRow(22);
    const Id mid = id(labelText);
    const auto p = behavior(mid, r, enabled);
    const auto &t = theme_;
    const bool open = isPopupOpen(labelText);
    if((p.hovered || p.pressed) && enabled && !open)openPopup(labelText);
    const bool nowOpen = isPopupOpen(labelText);
    if(p.hovered || nowOpen)dl().fill(r, nowOpen ? withAlpha(t.menuHover, .75f) : t.menuHover);
    const Rgba text = !enabled ? t.textDisabled : (p.hovered || nowOpen) ? t.textOnAccent : t.menuText;
    dl().textIn(font_, {r.x + 24, r.y, r.w - 44, r.h}, visible(labelText), text, t.fontSize);
    drawIcon(dl(), Icon::ChevronRight, {r.right() - 16, r.cy() - 5, 10, 10}, text);
    return beginPopup(labelText, r, width, 0, Side::Right);
}
void Gui::endMenu() {endPopup();}
void Gui::menuSeparator() {
    const Rect r = menuRow(7);
    dl().hline(r.x + 4, r.right() - 4, r.y + 3, theme_.separator);
}
void Gui::menuLabel(std::string_view s) {
    drawMenuLabel(dl(), font_, theme_, menuRow(menuLabelHeight), s);
}
} // namespace cw::gui
