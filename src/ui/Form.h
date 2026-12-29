// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
// Vertical form layout for dialogs: label column on the left, controls on the
// right, optional inline rows. Used by settings, recording and analysis dialogs.
#include "gui/Gui.h"
#include <string>
#include <string_view>
#include <vector>
namespace cw {
class Form {
  public:
    Form(gui::Gui &g, gui::Rect area, float labelWidth = 150);
    gui::Gui &gui() {return g_;}
    // ----- layout
    void sameLine();
    void spacing(float h = 6);
    void separator();
    void indent(float px);
    gui::Rect row(float height);            // full-width custom row
    gui::Rect controlRow(float height = 24); // aligned with labeled controls
    gui::Rect numberRow(std::string_view label); // same value bounds as number()
    gui::Rect inlineItem(float width, float height = 24);
    void stretchNumericFields() noexcept {stretchNumericFields_=true;}
    // A final inline button/checkbox row has not passed through flushInline().
    // Include it when auto-sizing dialogs and scroll extents.
    float used() const {return y_ - area_.y + (inline_ ? rowHeight_ + 5.f : 0.f);}
    float width() const {return area_.w;}
    float labelWidth() const noexcept {return labelWidth_;}
    gui::Rect area() const {return area_;}
    // ----- disabled scope
    void pushDisabled(bool disabled);
    void popDisabled();
    bool enabled() const {return disabled_ == 0;}
    // ----- passive
    void heading(std::string_view text);
    void text(std::string_view text, gui::Rgba color = 0);
    void dim(std::string_view text);
    void wrapped(std::string_view text, gui::Rgba color = 0);
    void warning(std::string_view text);
    void valueRow(std::string_view label, std::string_view value);
    void progress(float fraction, std::string_view text = {});
    // ----- controls (return true when edited or clicked)
    bool button(std::string_view label, gui::ButtonStyle style = gui::ButtonStyle::Normal, float width = 0, std::string_view hint = {});
    bool smallButton(std::string_view label);
    bool checkbox(std::string_view label, bool &value, std::optional<bool> defaultValue = {});
    bool number(std::string_view label, double &value, double lo, double hi, double step, const char *format = "%.3f", std::string_view suffix = {}, std::optional<double> defaultValue = {});
    bool integer(std::string_view label, int &value, int lo, int hi, std::optional<int> defaultValue = {},
                 std::span<const int> allowedValues = {});
    bool slider(std::string_view label, double &value, double lo, double hi, const char *format = "%.2f",
                std::optional<double> defaultValue = {}, bool logarithmic = false);
    bool slider(std::string_view label, float &value, float lo, float hi, const char *format = "%.2f", std::optional<double> defaultValue = {});
    bool combo(std::string_view label, int &index, const std::vector<std::string> &items, std::optional<int> defaultIndex = {});
    bool beginCombo(std::string_view label, std::string_view preview, float popupWidth = 0);
    bool option(std::string_view label, bool selected); // item inside beginCombo
    void endCombo();
    bool textField(std::string_view label, std::string &text, std::string_view placeholder = {}, bool commitOnEnter = false, std::optional<std::string_view> defaultText = {});
    bool textArea(std::string &text, float height);
    bool selectable(std::string_view label, bool selected, gui::Icon icon = gui::Icon::None);
    gui::Rect lastRect() const {return last_;}

  private:
    gui::Rect labeledRow(std::string_view label,float controlHeight,gui::Rgba color);
    void flushInline();
    gui::Gui &g_;
    gui::Rect area_;
    float labelWidth_, y_, rowHeight_ = 0, inlineX_ = 0;
    bool inline_ = false, continueLine_ = false;
    bool stretchNumericFields_ = false;
    int disabled_ = 0;
    std::vector<bool> disabledStack_;
    gui::Rect last_{};
};
} // namespace cw
