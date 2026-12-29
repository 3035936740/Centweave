// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "ui/Form.h"
namespace cw {
using gui::Rect;
namespace {
constexpr float gap = 5;
std::string_view shown(std::string_view label) {
    const auto at = label.find("##");
    return at == std::string_view::npos ? label : label.substr(0, at);
}
} // namespace
Form::Form(gui::Gui &g, Rect area, float labelWidth)
    : g_(g), area_(area), labelWidth_(std::min(labelWidth, area.w * .55f)), y_(area.y) {}
void Form::flushInline() {
    if(inline_) {y_ += rowHeight_ + gap;inline_ = false;rowHeight_ = 0;}
}
void Form::sameLine() {continueLine_ = true;}
void Form::spacing(float h) {flushInline();y_ += h;}
void Form::indent(float px) {flushInline();area_.x += px;area_.w -= px;}
Rect Form::row(float h) {
    flushInline();
    continueLine_ = false;
    last_ = {area_.x, y_, area_.w, h};
    y_ += h + gap;
    return last_;
}
Rect Form::inlineItem(float w, float h) {
    w = std::min(w, area_.w);
    if(continueLine_ && inline_ && inlineX_ + w <= area_.right() + .5f) {
        last_ = {inlineX_, y_, w, h};
        inlineX_ += w + 6;
        rowHeight_ = std::max(rowHeight_, h);
        continueLine_ = false;
        return last_;
    }
    flushInline();
    inline_ = true;rowHeight_ = h;continueLine_ = false;
    last_ = {area_.x, y_, w, h};
    inlineX_ = area_.x + w + 6;
    return last_;
}
Rect Form::controlRow(float h) {
    return row(h).cutLeft(labelWidth_);
}
void Form::pushDisabled(bool disabled) {
    disabledStack_.push_back(disabled);
    if(disabled)++disabled_;
}
void Form::popDisabled() {
    if(disabledStack_.empty())return;
    if(disabledStack_.back())--disabled_;
    disabledStack_.pop_back();
}
void Form::heading(std::string_view s) {
    const Rect r = row(20);
    g_.label(r, s, g_.theme().accent, g_.theme().fontSize);
    g_.dl().hline(r.x, r.right(), r.bottom() - 1, g_.theme().separator);
}
void Form::text(std::string_view s, gui::Rgba color) {
    const Rect r = row(float(g_.font().lineHeight(g_.fontSize())) + 2);
    g_.label(r, s, color ? color : enabled() ? g_.theme().text : g_.theme().textDisabled);
}
void Form::dim(std::string_view s) {wrapped(s, g_.theme().textDim);}
void Form::wrapped(std::string_view s, gui::Rgba color) {
    if(s.empty())return;
    const float h = g_.wrappedHeight(area_.w, s);
    const Rect r = row(h);
    g_.textWrapped(r, s, color ? color : enabled() ? g_.theme().text : g_.theme().textDisabled);
}
void Form::warning(std::string_view s) {
    if(s.empty())return;
    const float h = g_.wrappedHeight(area_.w - 22, s);
    const Rect r = row(std::max(18.f, h));
    g_.icon({r.x, r.y + 1, 16, 16}, gui::Icon::Warning, g_.theme().accent);
    g_.textWrapped({r.x + 22, r.y, r.w - 22, h}, s, g_.theme().accent);
}
void Form::valueRow(std::string_view label, std::string_view value) {
    const Rect r=labeledRow(label,20,g_.theme().textDim);
    g_.label(r,value,g_.theme().text);
}
Rect Form::labeledRow(std::string_view label,float controlHeight,gui::Rgba color){
    label=shown(label);const float width=std::max(1.f,labelWidth_-8);
    const bool wrap=g_.font().measure(label,g_.fontSize())>width+.5f;
    const float textHeight=wrap?g_.wrappedHeight(width,label):controlHeight;
    const Rect r=row(std::max(controlHeight,textHeight));
    if(wrap)g_.textWrapped({r.x,r.y,width,r.h},label,color);
    else g_.label({r.x,r.y,width,r.h},label,color);
    const Rect field=r.cutLeft(labelWidth_);
    return {field.x,r.cy()-controlHeight*.5f,field.w,controlHeight};
}
void Form::separator() {g_.separator(row(6));}
void Form::progress(float fraction, std::string_view s) {g_.progress(row(18), fraction, s);}
bool Form::button(std::string_view label, gui::ButtonStyle style, float width, std::string_view hint) {
    const float w = width > 0 ? width : std::max(64.f, g_.font().measure(shown(label), g_.fontSize()) + 24);
    return g_.button(label, inlineItem(w, 24), style, enabled(), hint);
}
bool Form::smallButton(std::string_view label) {
    const float w = g_.font().measure(shown(label), g_.fontSize()) + 14;
    return g_.button(label, inlineItem(w, 20), gui::ButtonStyle::Normal, enabled());
}
bool Form::checkbox(std::string_view label, bool &value, std::optional<bool> defaultValue) {
    const float w = g_.font().measure(shown(label), g_.fontSize()) + 26;
    return g_.checkbox(label, inlineItem(w, 22), value, enabled(), {}, {defaultValue});
}
Rect Form::numberRow(std::string_view label) {
    const auto field=labeledRow(label,22,enabled()?g_.theme().text:g_.theme().textDisabled);
    return stretchNumericFields_ ? field : field.takeLeft(180);
}
bool Form::number(std::string_view label, double &value, double lo, double hi, double step, const char *format, std::string_view suffix, std::optional<double> defaultValue) {
    return g_.number(label,numberRow(label),value,lo,hi,step,format,enabled(),suffix,{defaultValue});
}
bool Form::integer(std::string_view label, int &value, int lo, int hi, std::optional<int> defaultValue,
                   std::span<const int> allowedValues) {
    const Rect r=labeledRow(label,22,enabled()?g_.theme().text:g_.theme().textDisabled);
    return g_.integer(label,stretchNumericFields_ ? r : r.takeLeft(120),value,lo,hi,enabled(),{},
                      {defaultValue,nullptr,false,allowedValues});
}
bool Form::slider(std::string_view label, double &value, double lo, double hi, const char *format,
                  std::optional<double> defaultValue, bool logarithmic) {
    const Rect r=labeledRow(label,20,enabled()?g_.theme().text:g_.theme().textDisabled);
    return g_.slider(label,r,value,lo,hi,format,enabled(),logarithmic,{defaultValue});
}
bool Form::slider(std::string_view label, float &value, float lo, float hi, const char *format, std::optional<double> defaultValue) {
    double v = value;
    const bool changed = slider(label, v, lo, hi, format, defaultValue);
    value = float(v);
    return changed;
}
bool Form::combo(std::string_view label, int &index, const std::vector<std::string> &items, std::optional<int> defaultIndex) {
    const Rect r=labeledRow(label,22,enabled()?g_.theme().text:g_.theme().textDisabled);
    return g_.combo(label,r,index,std::span<const std::string>(items),enabled(),{},defaultIndex);
}
bool Form::beginCombo(std::string_view label, std::string_view preview, float popupWidth) {
    const Rect r=labeledRow(label,22,enabled()?g_.theme().text:g_.theme().textDisabled);
    return g_.beginCombo(label,r,preview,popupWidth,enabled());
}
bool Form::option(std::string_view label, bool selected) {
    if(g_.selectable(label, g_.menuRow(22), selected)) {g_.closePopup();return true;}
    return false;
}
void Form::endCombo() {g_.endCombo();}
bool Form::textField(std::string_view label, std::string &text, std::string_view placeholder, bool commitOnEnter, std::optional<std::string_view> defaultText) {
    const auto visible = shown(label);
    if(visible.empty())return g_.textField(label, row(24), text, placeholder, enabled(), commitOnEnter, defaultText);
    const Rect r=labeledRow(label,24,enabled()?g_.theme().text:g_.theme().textDisabled);
    return g_.textField(label,r,text,placeholder,enabled(),commitOnEnter,defaultText);
}
bool Form::textArea(std::string &text, float height) {return g_.textArea("##area", row(height), text, enabled());}
bool Form::selectable(std::string_view label, bool selected, gui::Icon icon) {return g_.selectable(label, row(22), selected, enabled(), icon);}
} // namespace cw
