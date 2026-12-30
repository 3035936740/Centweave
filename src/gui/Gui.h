// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
// Immediate-mode interface context for Centweave. Panels describe their controls
// every frame with explicit rectangles; the context routes input to the topmost
// layer (workspace, floating windows, modal dialogs, popups) and records drawing
// into per-layer DrawLists that are composited in z-order.
#include "gui/Canvas.h"
#include "gui/Font.h"
#include "gui/Icons.h"
#include "gui/Theme.h"
#include <array>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>
namespace cw::gui {
using Id = std::uint64_t;
enum class Key : std::uint8_t {
    None, Enter, Escape, Tab, Backspace, Delete, Insert, Left, Right, Up, Down, Home, End, PageUp, PageDown, Space,
    A, B, C, D, E, F, G, H, I, J, K, L, M, N, O, P, Q, R, S, T, U, V, W, X, Y, Z,
    Num0, Num1, Num2, Num3, Num4, Num5, Num6, Num7, Num8, Num9,
    F1, F2, F3, F4, F5, F6, F7, F8, F9, F10, F11, F12, Plus, Minus, Count
};
enum Mod : unsigned {ModNone = 0, ModShift = 1, ModCtrl = 2, ModAlt = 4, ModSuper = 8, ModRightAlt = 16, ModRightShift = 32};
enum class Cursor : std::uint8_t {Arrow, Hand, Text, ResizeH, ResizeV, ResizeDiagonal, ResizeDiagonalReverse, Move, Crosshair, NotAllowed};
struct KeyEvent {
    Key key = Key::None;
    unsigned mods = 0;
    bool repeat = false;
};
struct FileDrop {
    std::string path;
    Vec2 point;
    std::uint64_t batch = 0;
    std::optional<bool> altAtDrop;
};
struct Input {
    Vec2 mouse{-1e6f, -1e6f};
    std::array<bool, 3> buttons{}; // left, right, middle held at the end of the event batch
    std::array<int, 3> presses{};  // press transitions in this batch
    std::array<int, 3> releases{};
    std::array<int, 3> clickCount{}; // platform click count of the last press (2 = double click)
    Vec2 wheel{};
    unsigned mods = 0;
    std::optional<unsigned> leftPressMods;
    std::optional<Vec2> leftPressPosition;
    std::string text;
    std::string composition;
    int compositionStart=-1, compositionLength=0;
    Id textOwner = 0;
    std::vector<KeyEvent> keys;
    std::array<bool, std::size_t(Key::Count)> heldKeys{};
    std::vector<FileDrop> drops;
    bool focusLost = false;
    bool compositionHandled = false; // An IME owned the keyboard during this event batch.
};
enum WindowFlags : unsigned {
    WindowNone = 0, WindowNoResize = 1, WindowNoClose = 2, WindowNoMove = 4, WindowNoTitle = 8, WindowCanMaximize = 16,
    WindowFloatingTool = 32 // above editors, without taking over their shortcuts
};
struct WindowTitleButton {
    Icon icon;
    std::string_view hint;
    Rect bounds{};
    bool clicked = false;
};
enum class Side : std::uint8_t {Below, Above, Right, Left, Cursor, Floating};
enum class ButtonStyle : std::uint8_t {Normal, Accent, Flat, Danger, Tool, Tab};
enum class KnobStyle : std::uint8_t {Unipolar, Bipolar};
struct ControlMenu {
    std::optional<double> defaultValue{};
    bool *createAutomation = nullptr;
    bool beginTyping = false;
    std::span<const int> allowedValues{};
    // Draw a drag locally, but report a single edit when the pointer is released.
    // Useful for stopped receivers without an audio thread draining their queue.
    bool commitDragOnRelease = false;
    // Live sliders keep reporting while held and include a final pointer move.
    bool sampleDragEnd = false;
    // Signed offsets with a separate numeric readout use a zero-centred track.
    bool bipolarTrack = false;
};

// Row/column helpers for explicit layouts.
struct Column {
    Rect area;
    float y = 0, gap = 6;
    explicit Column(Rect r, float gapPx = 6) : area(r), y(r.y), gap(gapPx) {}
    Rect next(float h) {Rect r{area.x, y, area.w, h};y += h + gap;return r;}
    void space(float h) {y += h;}
    Rect rest() const {return {area.x, y, area.w, std::max(0.f, area.bottom() - y)};}
    float used() const {return y - area.y;}
};
struct Row {
    Rect area;
    float x = 0, gap = 6;
    explicit Row(Rect r, float gapPx = 6) : area(r), x(r.x), gap(gapPx) {}
    Rect next(float w) {Rect r{x, area.y, w, area.h};x += w + gap;return r;}
    Rect fromRight(float w) {Rect r{area.right() - w, area.y, w, area.h};area.w = std::max(0.f, area.w - w - gap);return r;}
    Rect rest() const {return {x, area.y, std::max(0.f, area.right() - x), area.h};}
    float remaining() const {return std::max(0.f, area.right() - x);}
};

class Gui {
  public:
    explicit Gui(Font &font);
    ~Gui();
    Gui(const Gui &) = delete;
    Gui &operator=(const Gui &) = delete;

    // ----- frame
    void beginFrame(const Input &input, float width, float height, double seconds);
    void cancelPointerCapture() noexcept;
    void endFrame();
    float width() const {return width_;}
    float height() const {return height_;}
    Rect screen() const {return {0, 0, width_, height_};}
    double time() const {return time_;}
    std::uint64_t frameIndex() const {return frame_;}
    Font &font() {return font_;}
    const Theme &theme() const {return theme_;}
    void setTheme(const Theme &theme);
    void drawDesktopBubbles(Rect area);
    int fontSize() const {return theme_.fontSize;}
    // Layers in compositing order.
    std::vector<const DrawList *> drawOrder() const;
    // Preserve the last complete workspace behind a short, blocking overlay.
    // Only snapshot on request. Never run live panel callbacks on a partial graph.
    std::vector<DrawList> snapshotWorkspace() const;
    void drawBackdrop(std::span<const DrawList> lists) {backdropLists_=lists;}
    DrawList &dl();
    std::uint64_t contentHash() const;

    // ----- identifiers
    Id id(std::string_view key) const;
    Id id(std::uint64_t key) const;
    void pushId(std::string_view key);
    void pushId(std::uint64_t key);
    void popId();
    struct Scope {
        Gui &gui;
        Scope(Gui &g, std::string_view key) : gui(g) {g.pushId(key);}
        Scope(Gui &g, std::uint64_t key) : gui(g) {g.pushId(key);}
        ~Scope() {gui.popId();}
    };

    // ----- raw input
    Vec2 mouse() const {return input_.mouse;}
    Vec2 mouseDelta() const {return {input_.mouse.x - previousMouse_.x, input_.mouse.y - previousMouse_.y};}
    bool down(int button = 0) const {return input_.buttons[std::size_t(button)];}
    bool pressed(int button = 0) const {return input_.presses[std::size_t(button)] > 0;}
    unsigned leftPressMods() const {return input_.leftPressMods.value_or(input_.mods);}
    Vec2 leftPressPosition() const {return input_.leftPressPosition.value_or(input_.mouse);}
    bool released(int button = 0) const {return input_.releases[std::size_t(button)] > 0;}
    bool focusLost() const noexcept {return input_.focusLost;}
    bool doubleClicked(int button = 0) const {return pressed(button) && input_.clickCount[std::size_t(button)] >= 2;}
    Vec2 pressPosition(int button = 0) const {return pressPosition_[std::size_t(button)];}
    Vec2 wheel() const {return wheelConsumed_ ? Vec2{} : input_.wheel;}
    void consumeWheel() {wheelConsumed_ = true;}
    unsigned mods() const {return input_.mods;}
    bool ctrl() const {return input_.mods & ModCtrl;}
    bool shift() const {return input_.mods & ModShift;}
    bool alt() const {return input_.mods & ModAlt;}
    bool rightAlt() const {return input_.mods & ModRightAlt;}
    bool keyHeld(Key key) const {return input_.heldKeys[std::size_t(key)];}
    // A key press whose Ctrl/Shift/Alt state matches exactly; consumed when taken.
    bool key(Key key, unsigned mods = ModNone, bool allowRepeat = true);
    bool keyDownAny(Key key) const;
    const std::string &typed() const {return input_.text;}
    const std::vector<FileDrop> &drops() const {return input_.drops;}
    std::optional<Id> fileDropLayerAt(Vec2 point) const;
    bool keyboardCaptured() const {return focused_ != 0;}
    bool wheelOnlyInput() const {
        if((input_.wheel.x==0 && input_.wheel.y==0) || active_ || focused_ || dragActive_ || !openPopups_.empty() ||
           input_.focusLost || !input_.keys.empty() || !input_.text.empty() || !input_.drops.empty())return false;
        for(int i=0;i<3;++i)if(input_.buttons[i] || input_.presses[i] || input_.releases[i])return false;
        return true;
    }
    bool hasKeyInput() const {return !input_.keys.empty();}
    // Any pointer, wheel, key or text activity in this frame.
    bool hasInput() const {
        for(int b = 0; b < 3; ++b)if(input_.buttons[std::size_t(b)] || input_.presses[std::size_t(b)] || input_.releases[std::size_t(b)])return true;
        return !input_.keys.empty() || !input_.text.empty() || input_.wheel.x != 0 || input_.wheel.y != 0;
    }
    // Widget transitions for gesture capture (call after drawing the widget).
    bool activated(std::string_view key) const {const Id i = id(key);return active_ == i && previousActive_ != i;}
    bool deactivated(std::string_view key) const {const Id i = id(key);return previousActive_ == i && active_ != i;}

    // ----- interaction
    // True when the mouse is over r (inside the current clip) on the hovered layer.
    bool hoverable(const Rect &r) const;
    bool layerHovered() const;
    Id hot() const {return hot_;}
    Id active() const {return active_;}
    bool isActive(Id id) const {return active_ == id;}
    bool anyActive() const {return active_ != 0;}
    bool hadActive() const {return previousActive_ != 0;}
    bool wasActive(Id id) const {return previousActive_ == id;}
    void setActive(Id id);
    void clearActive();
    struct Press {
        bool hovered = false, held = false, pressed = false, clicked = false, doubleClicked = false;
        bool rightClicked = false, released = false, middlePressed = false;
    };
    // Standard press/hold/click behaviour; clicks fire on release over the item.
    Press behavior(Id id, const Rect &r, bool enabled = true);
    // Keyboard focus for text entry.
    Id focused() const {return focused_;}
    // A focus request made after drawing (e.g. a double-clicked number) must
    // survive endFrame so its text editor can initialize on the next frame.
    void focus(Id id) {focused_ = id;focusSeen_ = true;}
    void focusSelectAll(Id id) {focus(id);edit_.selectAllOnFocus = true;}
    void unfocus() {focused_ = 0;}
    bool textEntryActive() const {return focused_ != 0;}
    Id textEntryOwner() const {return focused_;}
    Rect textEntryRect() const {return textEntryRect_;}
    float textEntryCursor() const {return textEntryCursor_;}

    // ----- hints, tooltips, cursor
    void hint(std::string_view text);
    const std::string &hintText() const {return hint_;}
    // Lower priority than hovered controls, independent of the previous frame.
    void fallbackHint(std::string_view text) {if(nextHint_.empty())hint(text);}
    void tooltip(std::string_view text);
    void setCursor(Cursor cursor) {cursor_ = cursor;}
    Cursor cursor() const {return cursor_;}

    // ----- clipping
    void pushClip(Rect r);
    void popClip();
    Rect clip() const;

    // ----- windows and popups
    // Floating window. rect is updated by dragging and resizing; returns false
    // when the window is closed (endWindow must still be called).
    bool beginWindow(std::string_view key, std::string_view title, Rect &rect, bool *open = nullptr, unsigned flags = 0, Icon icon = Icon::None,Vec2 resizeMinimum={220,120}, WindowTitleButton *titleButton = nullptr);
    void endWindow();
    Rect windowContent() const;
    void bringToFront(std::string_view key);
    bool isWindowFront(std::string_view key) const;
    void openPopup(std::string_view key);
    void togglePopup(std::string_view key);
    bool isPopupOpen(std::string_view key) const;
    bool popupOpen() const {return !openPopups_.empty();}
    // height 0 sizes the popup to its menu items.
    // A cursor popup may opt into a draggable title at the top left of its content.
    bool beginPopup(std::string_view key, Rect anchor, float width, float height = 0, Side side = Side::Below,
                    Vec2 dragArea = {});
    void endPopup();
    void closePopup();
    void closeAllPopups();
    Rect popupContent() const;
    // Suppress input from the rest of the frame until this modal is drawn.
    void deferInputToModal(std::string_view key);
    bool beginModal(std::string_view key, std::string_view title, float width, float height, bool *open = nullptr,
                    float backdropOpacity = 1.f);
    void endModal();
    bool modalOpen() const;

    // ----- platform services
    std::function<std::string()> clipboardGet;
    std::function<void(const std::string &)> clipboardSet;
    // Host contributions draw in the same layer, clipping and input scope as native UI.
    std::function<bool(std::string_view, Rect, bool replace)> surfaceHook;
    std::function<void(std::string_view)> menuHook;
    std::function<bool(std::string_view, std::string_view, Rect &)> controlLayoutHook;
    std::string_view baseSurface;
    bool drawingExtension = false;
    std::string clipboard() const;
    void setClipboard(const std::string &text);
    void requestRedraw(double afterSeconds = 0);
    double redrawDelay() const {return redrawDelay_;}

    // ----- internal drag and drop
    void startDrag(std::string_view type, std::string payload, std::string label);
    bool dragging(std::string_view type = {}) const;
    const std::string &dragPayload() const {return dragPayload_;}
    // Highlights r while a matching drag hovers; true on release over r.
    // A target that already owns the drag may finish it beyond its hit rectangle.
    bool dropTarget(const Rect &r, std::string_view type, std::string *payload = nullptr, bool captured = false);

    // ================================================================ widgets
    void panel(Rect r, Rgba fill, Rgba border = 0, float radius = 0);
    void inset(Rect r); // recessed field background
    void label(Rect r, std::string_view text, Rgba color = 0, int size = 0, Align align = Align::Left);
    void text(float x, float y, std::string_view text, Rgba color = 0, int size = 0);
    float textWrapped(Rect r, std::string_view text, Rgba color = 0, int size = 0); // returns height used
    float wrappedHeight(float width, std::string_view text, int size = 0);
    void separator(Rect r, bool vertical = false);
    void icon(Rect r, Icon icon, Rgba color = 0);
    bool button(std::string_view label, Rect r, ButtonStyle style = ButtonStyle::Normal, bool enabled = true,
                std::string_view hint = {}, float flatRadius = 2.f);
    bool iconButton(std::string_view key, Icon icon, Rect r, bool on = false, std::string_view hint = {}, bool enabled = true, Rgba onColor = 0);
    bool toggle(std::string_view label, Rect r, bool &value, bool enabled = true, std::string_view hint = {});
    bool checkbox(std::string_view label, Rect r, bool &value, bool enabled = true, std::string_view hint = {}, ControlMenu menu = {});
    bool led(std::string_view key, Rect r, bool &on, std::string_view hint = {}, Rgba color = 0, ControlMenu menu = {});
    bool radio(std::string_view label, Rect r, bool selected, bool enabled = true);
    bool selectable(std::string_view label, Rect r, bool selected, bool enabled = true, Icon icon = Icon::None);
    int segmented(std::string_view key, Rect r, std::span<const std::string_view> labels, int current, bool enabled = true);
    bool knob(std::string_view key, Rect r, double &value, double lo, double hi, double defaultValue,
              std::string_view hint = {}, KnobStyle style = KnobStyle::Unipolar, const char *format = "%.2f", bool enabled = true, bool *createAutomation = nullptr);
    bool slider(std::string_view key, Rect r, double &value, double lo, double hi, const char *format = "%.2f", bool enabled = true, bool logarithmic = false, ControlMenu menu = {}, double dragStep = 0.);
    bool slider(std::string_view key, Rect r, float &value, float lo, float hi, const char *format = "%.2f", bool enabled = true, ControlMenu menu = {});
    bool sliderInt(std::string_view key, Rect r, int &value, int lo, int hi, bool enabled = true, ControlMenu menu = {});
    // Invisible vertical-drag value control over r (double-click restores the default).
    bool dragNumber(std::string_view key, Rect r, double &value, double lo, double hi, double unitsPerPixel, double defaultValue) {
        return dragValue(id(key), r, value, lo, hi, unitsPerPixel, defaultValue, true);
    }
    bool fader(std::string_view key, Rect r, double &value, double lo, double hi, double defaultValue, std::string_view hint = {}, bool *createAutomation = nullptr);
    // Value box: drag vertically, wheel, or double-click to type.
    bool number(std::string_view key, Rect r, double &value, double lo, double hi, double step, const char *format = "%.2f", bool enabled = true, std::string_view suffix = {}, ControlMenu menu = {});
    bool integer(std::string_view key, Rect r, int &value, int lo, int hi, bool enabled = true, std::string_view suffix = {}, ControlMenu menu = {});
    // Seven-segment readout and its inline numeric editor.
    void lcd(Rect r, std::string_view digits, Rgba color = 0, std::string_view caption = {});
    bool lcdTextField(std::string_view key, Rect r, std::string &text, Rgba color, std::string_view caption);
    bool textField(std::string_view key, Rect r, std::string &text, std::string_view placeholder = {}, bool enabled = true, bool commitOnEnter = false, std::optional<std::string_view> defaultText = {});
    bool textArea(std::string_view key, Rect r, std::string &text, bool enabled = true);
    bool combo(std::string_view key, Rect r, int &index, std::span<const std::string> items, bool enabled = true, std::string_view hint = {}, std::optional<int> defaultIndex = {});
    bool combo(std::string_view key, Rect r, int &index, std::span<const std::string_view> items, bool enabled = true, std::string_view hint = {}, std::optional<int> defaultIndex = {});
    void setControlMenuLabels(std::string_view reset, std::string_view automation) {
        resetControlLabel_ = reset;
        automateControlLabel_ = automation;
    }
    bool controlResetMenu(std::string_view key, Rect r, bool enabled = true, bool *automation = nullptr) {
        return controlResetMenu(id(key), r, enabled, automation);
    }
    // Custom drop-down: draws the closed box and opens a popup of `popupWidth`.
    bool beginCombo(std::string_view key, Rect r, std::string_view preview, float popupWidth = 0, bool enabled = true, std::string_view hint = {});
    void endCombo() {endPopup();}
    void progress(Rect r, float fraction, std::string_view text = {});
    void meter(Rect r, float left, float right, bool vertical = true);
    void scrollbar(std::string_view key, Rect r, float &offset, float content, float view, bool vertical = true);
    // Scroll region: returns the content origin after scrolling; handles the wheel.
    Vec2 beginScroll(std::string_view key, Rect view, float contentHeight, float &scroll, float contentWidth = 0, float *scrollX = nullptr, bool handleWheel = true);
    void endScroll(bool handleRemainingWheel = false);
    // ----- menus (inside popups or menu bars)
    bool menuBarItem(std::string_view key, std::string_view label, Rect r);
    bool menuItem(std::string_view label, std::string_view shortcut = {}, bool checked = false, bool enabled = true, Icon icon = Icon::None);
    bool beginMenu(std::string_view label, bool enabled = true, float width = 220);
    void endMenu();
    void menuSeparator();
    void menuLabel(std::string_view text);
    float menuCursor() const;
    Rect menuRow(float height); // reserves a custom row inside a menu popup

  private:
    struct Layer;
    struct PopupState;
    Layer &layer(Id id, int kind);
    Layer &current() const;
    bool placeControl(std::string_view key, Rect &rect) const;
    void layoutPopup(PopupState &p);
    bool clickAway(const Layer &layer) const;
    void drawWindowFrame(Layer &l, std::string_view title, unsigned flags, bool *open, Rect &rect, Icon icon,
                         WindowTitleButton *titleButton = nullptr);
    struct LcdStyle { Rgba color; std::string_view caption; };
    struct LcdLayout {
        float x, y, height, digitWidth;
        float advance(char c) const noexcept;
        float xAt(std::string_view text, std::size_t index) const noexcept;
    };
    static LcdLayout lcdLayout(Rect r, std::string_view digits, bool caption);
    void drawLcd(Rect r, std::string_view digits, LcdStyle style, std::size_t anchor = 0,
                 std::size_t caret = 0, bool editing = false, bool blink = false);
    bool editText(Id id, Rect r, std::string &text, bool multiline, bool enabled,
                  std::string_view placeholder, bool commitOnEnter, const LcdStyle *lcdStyle = nullptr);
    bool controlResetMenu(Id control, Rect r, bool canReset, bool *automation);
    std::string_view resetControlLabel_ = "Reset to default", automateControlLabel_ = "Create automation clip";
    bool textInputAllowed() const;
    bool dragValue(Id id, Rect r, double &value, double lo, double hi, double unitsPerPixel, double defaultValue, bool enabled);
    void drawTooltip();

    Font &font_;
    Theme theme_;
    Input input_;
    std::optional<Input> deferredModalInput_;
    Id deferredInputModal_ = 0;
    float width_ = 0, height_ = 0;
    double time_ = 0;
    std::uint64_t frame_ = 0;
    Vec2 previousMouse_{-1e6f, -1e6f};
    std::array<Vec2, 3> pressPosition_{};
    bool wheelConsumed_ = false;
    std::vector<bool> consumedKeys_;
    std::vector<Id> idStack_;
    Id hot_ = 0, active_ = 0, previousActive_ = 0, focused_ = 0, nextHot_ = 0;
    bool activeSeen_ = false, focusSeen_ = false;
    Rect textEntryRect_{};
    float textEntryCursor_ = 0;
    std::string hint_, nextHint_, tooltip_, nextTooltip_;
    Id tooltipOwner_ = 0;
    double tooltipSince_ = 0;
    Cursor cursor_ = Cursor::Arrow;
    double redrawDelay_ = 1e9;
    std::vector<std::unique_ptr<Layer>> layers_;
    std::span<const DrawList> backdropLists_;
    std::vector<Layer *> stack_;
    Id hoveredLayer_ = 0;
    struct EnterButton {Id control, layer; Rect hit;};
    std::vector<EnterButton> enterButtons_;
    Id enterButton_ = 0;
    bool buttonEnter(Id control, Rect rect, bool enabled);
    int zCounter_ = 10;
    std::unordered_map<Id, std::unique_ptr<PopupState>> popups_;
    std::vector<Id> openPopups_;  // open order; last is topmost
    std::vector<Id> popupStack_;  // popups begun in this frame (nesting)
    Id closedByPress_ = 0;
    std::vector<Id> modalStack_;
    std::string dragType_, dragPayload_, dragLabel_;
    bool dragActive_ = false, dragDropped_ = false;
    std::string internalClipboard_;
    // Text editing state for the focused field.
    struct TextEdit {
        std::size_t caret = 0, anchor = 0;
        float scroll = 0, scrollY = 0;
        std::string original;
        double blinkStart = 0;
        bool selectAllOnFocus = false;
    } edit_;
    Id editOwner_ = 0;
    Id textFocusModal_ = 0;
    std::unordered_map<Id, std::string> typedNumbers_;
    double dragStartValue_ = 0;
    Vec2 dragStartMouse_{};
    std::unordered_map<Id, float> scrollStore_;
    std::vector<Id> menuBarIds_, previousMenuBarIds_;
    struct ScrollFrame {Id id;Rect view;float *scroll;float content;float *scrollX;float contentWidth;};
    std::vector<ScrollFrame> scrolls_;
};
} // namespace cw::gui
