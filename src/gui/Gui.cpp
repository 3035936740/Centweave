// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "gui/Gui.h"
#include "gui/MenuAppearance.h"
#include "gui/WindowTitleLayout.h"
#include <algorithm>
#include <cstring>
namespace cw::gui {
namespace {
constexpr Id noLayer = ~Id(0);
constexpr float titleHeight = windowTitle::height, popupPadding = menuPadding, popupMaxHeight = 440;
constexpr int zModal = 1000000, zPopup = 2000000, zOverlay = 3000000, zTool = zModal - 1;
struct BubbleMotion {float x, size, speed, phase;};

void drawRisingBubbles(DrawList &d, Rect area, const SkinTexture &texture, std::span<const BubbleMotion> bubbles,
                       double time, float riseSpeed, float sizeUnit, float phaseOffset = 0) {
    if (!texture.image || area.empty()) return;
    const double animationTime = riseSpeed > 0 ? std::floor(time * 24) / 24 : 0.;
    d.pushClip(area);
    for (const auto &bubble : bubbles) {
        const float size = sizeUnit * bubble.size;
        const double distance = area.h + size;
        const double phase = bubble.phase + phaseOffset;
        const float progress = float(std::fmod(animationTime * riseSpeed * bubble.speed / distance + phase, 1.0));
        const float drift = size * .14f * float(std::sin(animationTime * .64 + phase * 11));
        const float x = area.x + bubble.x * area.w + drift - size * .5f;
        const float y = area.bottom() - progress * (area.h + size);
        const float fade = std::min({1.f, progress * 10, (1 - progress) * 10});
        d.texture({x, y, size, size}, texture.image, texture.opacity * fade);
    }
    d.popClip();
}

Id mixId(Id seed, const void *data, std::size_t n) {
    std::uint64_t h = seed ^ 0x9e3779b97f4a7c15ull;
    const auto *p = static_cast<const unsigned char *>(data);
    for(std::size_t i = 0; i < n; ++i) {h ^= p[i];h *= 1099511628211ull;}
    return h ? h : 1;
}
} // namespace
struct Gui::Layer {
    enum Kind {Base, Window, Modal, Popup, Overlay};
    Id id = 0;
    int kind = Base;
    DrawList list;
    Rect rect, hit;
    int z = 0;
    std::uint64_t frame = 0;
    bool visibleLastFrame = false;
    // A snapshot carries window order only. Keep frame and hit testing live-only.
    std::uint64_t backdropFrame = 0;
    bool inPreviousWorkspace(std::uint64_t now) const {
        return visibleLastFrame || (backdropFrame && backdropFrame + 1 == now);
    }
    Rect content;
    Vec2 grab{};
    Rect startRect{}, modalRect{};
    bool clipPushed = false;
    std::string surfaceKey;
};
struct Gui::PopupState {
    Id id = 0;
    Rect anchor, rect;
    float width = 200, height = 0, measured = 0, cursor = 0, scroll = 0;
    Side side = Side::Below;
    std::uint64_t frame = 0;
    std::size_t mark = 0;
    Id openChild = 0;
    Vec2 cursorAt{};
    std::optional<Vec2> movedTo;
    std::string menuKey;
};
Gui::Gui(Font &font) : font_(font) {
    setTheme(darkTheme());
    consumedKeys_.reserve(16);
}
Gui::~Gui() = default;
void Gui::setTheme(const Theme &theme) {
    const bool gammaChanged = theme.fontGamma != theme_.fontGamma;
    theme_ = theme;
    if(gammaChanged)font_.setGamma(theme.fontGamma);
}
Gui::Layer &Gui::layer(Id id, int kind) {
    for(auto &l : layers_)if(l->id == id && l->kind == kind)return *l;
    auto l = std::make_unique<Layer>();
    l->id = id;l->kind = kind;l->list.font = &font_;
    if(kind == Layer::Window)l->z = ++zCounter_;
    layers_.push_back(std::move(l));
    return *layers_.back();
}
Gui::Layer &Gui::current() const {return *stack_.back();}
bool Gui::placeControl(std::string_view key, Rect &rect) const {
    if (!controlLayoutHook || drawingExtension) return true;
    const auto &layer = current();
    const std::string_view surface = layer.kind == Layer::Base ? baseSurface : std::string_view(layer.surfaceKey);
    if (surface.empty() || surface == "basic-settings" || layer.kind == Layer::Modal) return true;
    return controlLayoutHook(surface, key, rect);
}
DrawList &Gui::dl() {return current().list;}

void Gui::drawDesktopBubbles(Rect area) {
    const auto &glass = theme_.windowGlass;
    const auto &texture = theme_.skin[std::size_t(SkinSurface::GlassDecoration)];
    if (glass.riseSpeed <= 0 || !texture.image || texture.opacity <= 0 || area.empty()) return;
    constexpr BubbleMotion bubbles[]{
        {.07f, .65f, .87f, .25f}, {.17f, 1.f, .78f, .69f}, {.27f, .43f, 1.2f, .17f},
        {.39f, .92f, .81f, .85f}, {.52f, .64f, 1.f, .44f}, {.64f, 1.2f, .74f, .36f},
        {.80f, .72f, 1.1f, .57f}, {.92f, 1.05f, .94f, .20f}, {.97f, .46f, 1.3f, .78f},
    };
    const float size = std::clamp(std::min(area.w, area.h) * .16f, 36.f, 150.f);
    drawRisingBubbles(dl(), area, texture, bubbles, time_, glass.riseSpeed, size);
    requestRedraw(1. / 24);
}

void Gui::cancelPointerCapture() noexcept {
    active_=0;
    dragActive_=false;
}

// ---------------------------------------------------------------- frame
void Gui::beginFrame(const Input &input, float width, float height, double seconds) {
    previousMouse_ = input_.mouse;
    if(previousMouse_.x < -1e5f)previousMouse_ = input.mouse;
    input_ = input;
    deferredModalInput_.reset();
    deferredInputModal_ = 0;
    // SDL may queue the key before the composition update or after the
    // commit. Treat the whole batch as IME input before routing shortcuts.
    if(input_.textOwner && input_.textOwner==focused_ &&
       (input_.compositionHandled || !input_.composition.empty()))
        input_.keys.clear();
    if(input_.focusLost){
        // Do not execute a queued shortcut or start another drag after focus
        // moved to a native editor/dialog. Keep committed text and drop/release
        // events so the original field and existing gestures can finish.
        input_.keys.clear();input_.presses={};input_.buttons={};input_.wheel={};
        cancelPointerCapture();
    }
    backdropLists_={};
    width_ = width;height_ = height;time_ = seconds;++frame_;
    wheelConsumed_ = false;
    consumedKeys_.assign(input_.keys.size(), false);
    for(int b = 0; b < 3; ++b)if(input_.presses[std::size_t(b)])pressPosition_[std::size_t(b)] = input_.mouse;
    // Hover is resolved against last frame's layer geometry, topmost first.
    std::vector<Layer *> visible;
    for(auto &l : layers_) {
        l->visibleLastFrame = l->frame + 1 == frame_;
        l->hit = l->visibleLastFrame ? l->rect : Rect{};
        if(l->visibleLastFrame)visible.push_back(l.get());
    }
    std::sort(visible.begin(), visible.end(), [](const Layer *a, const Layer *b) {return a->z > b->z;});
    int modalZ = -1;
    for(auto *l : visible)if(l->kind == Layer::Modal)modalZ = std::max(modalZ, l->z);
    hoveredLayer_ = noLayer;
    for(auto *l : visible) {
        if(l->kind == Layer::Overlay)continue;
        if(l->hit.contains(input_.mouse)) {hoveredLayer_ = l->z >= modalZ ? l->id : noLayer;break;}
    }
    enterButton_ = 0;
    for(auto button = enterButtons_.rbegin(); button != enterButtons_.rend(); ++button) {
        if(button->layer == hoveredLayer_ && button->hit.contains(input_.mouse)) {
            if(key(Key::Enter, ModNone, false))enterButton_ = button->control;
            break;
        }
    }
    enterButtons_.clear();
    // A press outside the open popup chain closes the popups above the press.
    closedByPress_ = 0;
    if(!openPopups_.empty() && (pressed(0) || pressed(1) || pressed(2))) {
        std::size_t keep = 0;
        for(std::size_t i = 0; i < openPopups_.size(); ++i)if(openPopups_[i] == hoveredLayer_)keep = i + 1;
        if(keep < openPopups_.size()) {closedByPress_ = openPopups_[keep];openPopups_.resize(keep);}
    }
    if(!openPopups_.empty())
        for(std::size_t i = 0; i < input_.keys.size(); ++i)
            if(input_.keys[i].key == Key::Escape) {consumedKeys_[i] = true;openPopups_.pop_back();break;}
    for(auto &l : layers_)l->list.clear();
    stack_.clear();
    auto &base = layer(0, Layer::Base);
    base.rect = screen();base.frame = frame_;base.z = 0;base.content = screen();
    stack_.push_back(&base);
    idStack_.assign(1, 0x51ed270b2700ull);
    hot_ = 0;activeSeen_ = false;nextHint_.clear();nextTooltip_.clear();
    cursor_ = Cursor::Arrow;
    redrawDelay_ = 1e9;
    popupStack_.clear();modalStack_.clear();scrolls_.clear();
    dragDropped_ = false;
}
void Gui::endFrame() {
    // Extend only windows in the snapshot, and only over consecutive backdrop frames.
    if(!backdropLists_.empty())for(auto &l : layers_)
        if(l->backdropFrame && l->backdropFrame + 1 == frame_)l->backdropFrame = frame_;
    // Controls that disappeared while held or focused release their capture.
    if(active_ && !activeSeen_)active_ = 0;
    if(focused_ && !focusSeen_)focused_ = 0;
    focusSeen_ = false;
    if(released(0) && dragActive_) {dragActive_ = false;dragType_.clear();}
    if(dragActive_ && !dragLabel_.empty()) {
        auto &overlay = layer(0xd4a6, Layer::Overlay);
        overlay.frame = frame_;overlay.z = zOverlay + 1;overlay.rect = {};
        const float w = font_.measure(dragLabel_, theme_.smallFont) + 16;
        const Rect r{input_.mouse.x + 14, input_.mouse.y + 10, w, 20};
        overlay.list.roundFill(r.grow(1), 3, theme_.shadow);
        overlay.list.roundFill(r, 3, theme_.menu);
        overlay.list.roundStroke(r, 3, theme_.accent);
        overlay.list.textIn(font_, r.shrink(8, 0), dragLabel_, theme_.menuText, theme_.smallFont);
    }
    if(dragActive_)requestRedraw(0);
    // Popups whose owner stopped drawing them are closed.
    openPopups_.erase(std::remove_if(openPopups_.begin(), openPopups_.end(), [&](Id id) {
        auto found = popups_.find(id);
        return found == popups_.end() || found->second->frame + 1 < frame_;
    }), openPopups_.end());
    for(std::size_t i = 0; i < openPopups_.size(); ++i) {
        for(auto &l : layers_)if(l->id == openPopups_[i] && l->kind == Layer::Popup)l->z = zPopup + int(i);
    }
    hint_ = nextHint_;
    previousMenuBarIds_.swap(menuBarIds_);menuBarIds_.clear();
    drawTooltip();
    previousActive_ = active_;
}
void Gui::drawTooltip() {
    if(nextTooltip_.empty()) {tooltip_.clear();tooltipOwner_ = 0;return;}
    if(nextTooltip_ != tooltip_) {tooltip_ = nextTooltip_;tooltipSince_ = time_;}
    const double wait = .55;
    if(time_ - tooltipSince_ < wait || active_) {requestRedraw(wait - (time_ - tooltipSince_) + .01);return;}
    auto &overlay = layer(0x7007, Layer::Overlay);
    overlay.frame = frame_;overlay.z = zOverlay;overlay.rect = {};
    const int size = theme_.smallFont;
    const float maxWidth = 360;
    const auto lines = font_.wrap(tooltip_, size, maxWidth);
    float w = 0;
    for(auto line : lines)w = std::max(w, font_.measure(line, size));
    const float lh = float(font_.lineHeight(size));
    Rect r{input_.mouse.x + 12, input_.mouse.y + 18, w + 12, lh * float(lines.size()) + 8};
    if(r.right() > width_ - 4)r.x = width_ - 4 - r.w;
    if(r.bottom() > height_ - 4)r.y = input_.mouse.y - r.h - 6;
    overlay.list.fill(r.grow(1), theme_.border);
    overlay.list.fill(r, theme_.tooltip);
    float y = r.y + 4;
    for(auto line : lines) {overlay.list.text(font_, r.x + 6, y, line, theme_.tooltipText, size);y += lh;}
}
std::vector<DrawList> Gui::snapshotWorkspace() const {
    std::vector<const Layer *> layers;
    for(const auto &l:layers_)if(l->frame==frame_ && (l->kind==Layer::Base || l->kind==Layer::Window)) {
        if(l->kind==Layer::Window)l->backdropFrame=frame_;
        layers.push_back(l.get());
    }
    std::stable_sort(layers.begin(),layers.end(),[](auto *a,auto *b){return a->z<b->z;});
    std::vector<DrawList> result;
    result.reserve(layers.size());
    for(const auto *l:layers)result.push_back(l->list);
    return result;
}
std::vector<const DrawList *> Gui::drawOrder() const {
    std::vector<const Layer *> used;
    for(auto &l : layers_)if(l->frame == frame_)used.push_back(l.get());
    std::stable_sort(used.begin(), used.end(), [](const Layer *a, const Layer *b) {return a->z < b->z;});
    std::vector<const DrawList *> lists;
    for(const auto &list:backdropLists_)lists.push_back(&list);
    for(auto *l : used)lists.push_back(&l->list);
    return lists;
}
std::uint64_t Gui::contentHash() const {
    std::uint64_t h = 1469598103934665603ull;
    for(const auto *list : drawOrder()) {h ^= list->hash();h *= 1099511628211ull;}
    return h;
}

// ---------------------------------------------------------------- ids
Id Gui::id(std::string_view key) const {return mixId(idStack_.back(), key.data(), key.size());}
Id Gui::id(std::uint64_t key) const {return mixId(idStack_.back() ^ 0x5bd1e995, &key, sizeof(key));}
void Gui::pushId(std::string_view key) {idStack_.push_back(id(key));}
void Gui::pushId(std::uint64_t key) {idStack_.push_back(id(key));}
void Gui::popId() {if(idStack_.size() > 1)idStack_.pop_back();}

// ---------------------------------------------------------------- input
bool Gui::key(Key k, unsigned mods, bool allowRepeat) {
    constexpr unsigned mask = ModCtrl | ModShift | ModAlt;
    for(std::size_t i = 0; i < input_.keys.size(); ++i) {
        const auto &e = input_.keys[i];
        if(consumedKeys_[i] || e.key != k || (e.mods & mask) != (mods & mask) || (e.repeat && !allowRepeat))continue;
        consumedKeys_[i] = true;
        return true;
    }
    return false;
}
bool Gui::keyDownAny(Key k) const {
    for(const auto &e : input_.keys)if(e.key == k && !(k == Key::Enter && enterButton_ && !(e.mods & (ModCtrl | ModAlt | ModShift))))return true;
    return false;
}
bool Gui::buttonEnter(Id control, Rect rect, bool enabled) {
    if(!enabled)return false;
    const auto hit = rect.intersect(clip());
    if(!hit.empty())enterButtons_.push_back({control, current().id, hit});
    return enterButton_ == control && hoverable(hit);
}
bool Gui::layerHovered() const {return current().id == hoveredLayer_ && hoveredLayer_ != noLayer;}
bool Gui::hoverable(const Rect &r) const {
    if(!layerHovered())return false;
    return r.intersect(clip()).contains(input_.mouse);
}
void Gui::setActive(Id id) {active_ = id;activeSeen_ = true;}
void Gui::clearActive() {active_ = 0;}
Gui::Press Gui::behavior(Id id, const Rect &r, bool enabled) {
    Press p;
    const bool over = enabled && hoverable(r);
    if(over && (active_ == 0 || active_ == id)) {hot_ = id;p.hovered = true;}
    if(p.hovered && pressed(0) && active_ == 0) {
        active_ = id;p.pressed = true;p.doubleClicked = doubleClicked(0);
        if(focused_ && focused_ != id)focused_ = 0;
    }
    if(active_ == id) {
        activeSeen_ = true;
        p.held = down(0);
        if(released(0) || !down(0)) {
            p.released = true;
            p.clicked = over && r.intersect(clip()).contains(input_.mouse);
            active_ = 0;
        }
    }
    if(p.hovered && pressed(1)) {p.rightClicked = true;if(focused_ && focused_ != id)focused_ = 0;}
    if(p.hovered && pressed(2))p.middlePressed = true;
    return p;
}

// ---------------------------------------------------------------- hints / clip / services
void Gui::hint(std::string_view text) {if(!text.empty())nextHint_.assign(text);}
void Gui::tooltip(std::string_view text) {if(!text.empty())nextTooltip_.assign(text);}
void Gui::pushClip(Rect r) {current().list.pushClip(r);}
void Gui::popClip() {current().list.popClip();}
Rect Gui::clip() const {return current().list.clip();}
std::string Gui::clipboard() const {return clipboardGet ? clipboardGet() : internalClipboard_;}
void Gui::setClipboard(const std::string &text) {
    if(clipboardSet)clipboardSet(text);
    internalClipboard_ = text;
}
void Gui::requestRedraw(double after) {redrawDelay_ = std::min(redrawDelay_, std::max(0., after));}
void Gui::startDrag(std::string_view type, std::string payload, std::string label) {
    dragType_.assign(type);dragPayload_ = std::move(payload);dragLabel_ = std::move(label);dragActive_ = true;
}
bool Gui::dragging(std::string_view type) const {return dragActive_ && (type.empty() || type == dragType_);}
bool Gui::dropTarget(const Rect &r, std::string_view type, std::string *payload, bool captured) {
    if(!dragActive_ || type != dragType_ || (!captured && !hoverable(r)))return false;
    dl().roundStroke(r.shrink(1), 2, theme_.accent, 2);
    if(!released(0))return false;
    if(payload)*payload = dragPayload_;
    dragActive_ = false;dragDropped_ = true;
    return true;
}

// ---------------------------------------------------------------- windows
void Gui::drawWindowFrame(Layer &l, std::string_view title, unsigned flags, bool *open, Rect &rect, Icon icon,
                          WindowTitleButton *titleButton) {
    auto &d = l.list;
    const auto &t = theme_;
    const bool front = [&] {
        int best = -1;Id bestId = 0;
        for(auto &other : layers_)if(other->kind == Layer::Window && other->inPreviousWorkspace(frame_) && other->z != zTool && other->z > best) {best = other->z;bestId = other->id;}
        return bestId == l.id || l.kind == Layer::Modal;
    }();
    const auto pane = rect.shrink(1);
    const auto &glass = t.windowGlass;
    if (glass.blur > 0) {
        d.blurBehind(pane, glass.blur);
        d.fill({rect.right(), rect.y + 4, 4, rect.h - 4}, t.shadow);
        d.fill({rect.x + 4, rect.bottom(), rect.w, 4}, t.shadow);
        d.gradient(pane, withAlpha(t.panel, glass.tintOpacity), withAlpha(t.panel, glass.tintOpacity + .11f));
        drawSkin(d, pane, t, SkinSurface::Panel);

        const auto &decoration = t.skin[std::size_t(SkinSurface::GlassDecoration)];
        if (decoration.image && decoration.opacity > 0) {
            const float size = std::clamp(std::min(pane.w, pane.h) * .32f, 22.f, 128.f);
            constexpr BubbleMotion bubbles[]{
                {.92f, 1.f, .76f, .23f}, {.79f, .53f, 1.08f, .70f},
            };
            const float phase = float(l.id % 47) / 47.f;
            const Rect content = flags & WindowNoTitle ? pane : pane.cutTop(titleHeight);
            drawRisingBubbles(d, content, decoration, bubbles, time_, glass.riseSpeed, size, phase);
        }

        d.stroke(rect, t.border);
        d.stroke(pane, withAlpha(t.borderLight, front ? .70f : .38f));
    } else {
        d.fill({rect.x + 4, rect.y + 4, rect.w, rect.h}, t.shadow);
        d.fill(rect, t.panel);
        drawSkin(d, pane, t, SkinSurface::Panel);
        if (t.windowFrame) {
            d.stroke(rect, front ? t.windowFrame : mix(t.windowFrame, t.border, .48f), 2);
            d.stroke(pane.shrink(1), withAlpha(t.borderLight, .48f));
        } else d.stroke(rect, t.border);
    }
    if(flags & WindowNoTitle) {l.content = rect.shrink(1);return;}
    const Rect bar{rect.x + windowTitle::frame, rect.y + windowTitle::frame,
                   rect.w - 2 * windowTitle::frame, titleHeight};
    const auto titleTop = front ? t.titleActiveTop : t.titleTop;
    const auto titleBottom = front ? t.titleActiveBottom : t.titleBottom;
    d.gradient(bar, glass.blur > 0 ? withAlpha(titleTop, .78f) : titleTop,
               glass.blur > 0 ? withAlpha(titleBottom, .83f) : titleBottom);
    drawSkin(d, bar, t, SkinSurface::TitleBar);
    d.hline(bar.x, bar.right(), bar.bottom() - 1, t.border);
    d.hline(bar.x, bar.right(), bar.y, withAlpha(t.borderLight, front ? .45f : .25f));
    float textX = bar.x + windowTitle::textInset;
    if (titleButton) {
        titleButton->bounds = {bar.x + windowTitle::menuX, bar.y + windowTitle::menuY,
                               windowTitle::menuWidth, windowTitle::menuHeight};
        const auto hit = behavior(id("title-button"), titleButton->bounds);
        if (hit.hovered || hit.held) d.roundFill(titleButton->bounds, 2, t.panelLight);
        drawIcon(d, titleButton->icon, titleButton->bounds.shrink(2), front ? t.titleText : t.textDim);
        if (hit.hovered) hint(titleButton->hint);
        titleButton->clicked = hit.clicked;
        textX = bar.x + windowTitle::buttonTextInset;
    }
    if(icon != Icon::None) {drawIcon(d, icon, {textX - 2, bar.y + 4, 14, 14}, front ? t.accent : t.textDim);textX += 18;}
    float buttonsRight = bar.right() - 2;
    if(open && !(flags & WindowNoClose)) {
        const Rect close{bar.right() - windowTitle::closeRight - windowTitle::closeSize,
                         bar.y + windowTitle::closeY, windowTitle::closeSize, windowTitle::closeSize};
        buttonsRight = bar.right() - windowTitle::textRight + 4;
        const auto p = behavior(mixId(l.id, "close", 5), close);
        if(p.hovered)d.roundFill(close, 2, withAlpha(t.red, .85f));
        drawIcon(d, Icon::Close, close.shrink(4), p.hovered ? t.textBright : t.titleText);
        if(p.clicked)*open = false;
    }
    d.textIn(font_, {textX, bar.y, buttonsRight - textX - 4, bar.h}, title, front ? t.titleText : t.textDim, t.titleFont);
    l.content = {rect.x + 1, bar.bottom(), rect.w - 2, rect.bottom() - bar.bottom() - 1};
    (void)flags;
}
bool Gui::beginWindow(std::string_view key, std::string_view title, Rect &rect, bool *open, unsigned flags, Icon icon,Vec2 resizeMinimum,
                      WindowTitleButton *titleButton) {
    const Id wid = id(key);
    auto &l = layer(wid, Layer::Window);
    stack_.push_back(&l);
    idStack_.push_back(wid);
    if(open && !*open)return false;
    // A window that reappears (dialog opened, panel toggled on) comes to the front.
    if(l.frame + 1 < frame_ && !l.inPreviousWorkspace(frame_))l.z = ++zCounter_;
    l.frame = frame_;
    const bool hovered = hoveredLayer_ == wid;
    if(hovered && (pressed(0) || pressed(1)))l.z = ++zCounter_;
    if(flags & WindowFloatingTool)l.z = zTool;
    // Keep the title bar reachable when the workspace shrinks.
    rect.w = std::min(rect.w, std::max(160.f, width_));
    rect.h = std::min(rect.h, std::max(80.f, height_));
    rect.x = std::clamp(rect.x, -rect.w + 80, std::max(0.f, width_ - 80));
    rect.y = std::clamp(rect.y, 0.f, std::max(0.f, height_ - titleHeight));
    const Id moveId = mixId(wid, "move", 4);
    if (!(flags & WindowNoResize)) {
        constexpr float edge = 5, corner = 13;
        struct Handle { Rect area; int horizontal, vertical; };
        const Handle handles[]{
            {{rect.x, rect.y, corner, edge}, -1, -1},
            {{rect.right() - corner, rect.y, corner, edge}, 1, -1},
            {{rect.x, rect.bottom() - corner, corner, corner}, -1, 1},
            {{rect.right() - corner, rect.bottom() - corner, corner, corner}, 1, 1},
            {{rect.x + corner, rect.y, rect.w - 2 * corner, edge}, 0, -1},
            {{rect.x + corner, rect.bottom() - edge, rect.w - 2 * corner, edge}, 0, 1},
            {{rect.x, rect.y + edge, edge, rect.h - corner - edge}, -1, 0},
            {{rect.right() - edge, rect.y + 23, edge, std::max(0.f, rect.h - corner - 23)}, 1, 0}
        };
        for (std::size_t i = 0; i < std::size(handles); ++i) {
            const auto &handle = handles[i];
            const auto resizeId = id(std::uint64_t(0x74e51e + i));
            const auto p = behavior(resizeId, handle.area);
            if (p.pressed) { l.grab = input_.mouse; l.startRect = rect; }
            if (p.hovered || p.held) {
                const auto cursor = handle.horizontal && handle.vertical
                    ? (handle.horizontal == handle.vertical ? Cursor::ResizeDiagonal : Cursor::ResizeDiagonalReverse)
                    : handle.horizontal ? Cursor::ResizeH : Cursor::ResizeV;
                setCursor(cursor);
            }
            if (!p.held) continue;
            const auto start = l.startRect;
            if (handle.horizontal) {
                const float delta = float(handle.horizontal) * (input_.mouse.x - l.grab.x);
                rect.w = std::round(std::clamp(start.w + delta, resizeMinimum.x, std::max(resizeMinimum.x, width_)));
                if (handle.horizontal < 0) rect.x = start.right() - rect.w;
            }
            if (handle.vertical) {
                const float delta = float(handle.vertical) * (input_.mouse.y - l.grab.y);
                const float maxHeight = handle.vertical < 0 ? start.bottom() : height_ - start.y;
                rect.h = std::round(std::clamp(start.h + delta, resizeMinimum.y, std::max(resizeMinimum.y, maxHeight)));
                if (handle.vertical < 0) rect.y = start.bottom() - rect.h;
            }
        }
    }
    if (!(flags & WindowNoMove) && !(flags & WindowNoTitle)) {
        const float left = titleButton ? 24.f : 0.f;
        const Rect grab{rect.x + left, rect.y, rect.w - left - (open ? 24.f : 0.f), titleHeight + 1};
        const auto p = behavior(moveId, grab);
        if(p.pressed) {l.grab = input_.mouse;l.startRect = rect;}
        if(active_ == moveId) {
            rect.x = std::round(l.startRect.x + input_.mouse.x - l.grab.x);
            rect.y = std::round(std::clamp(l.startRect.y + input_.mouse.y - l.grab.y, 0.f, std::max(0.f, height_ - titleHeight)));
            setCursor(Cursor::Move);
        }
    }
    l.rect = rect;
    l.clipPushed = false;
    drawWindowFrame(l, title, flags, open, rect, icon, titleButton);
    if(!(flags & WindowNoResize)) {
        for(int k = 0; k < 3; ++k) {
            const float o = 4.f + k * 3.5f;
            l.list.line({rect.right() - o, rect.bottom() - 2}, {rect.right() - 2, rect.bottom() - o}, theme_.textDim, 1);
        }
    }
    if(open && !*open)return false;
    l.list.pushClip(l.content);
    l.clipPushed = true;
    if (surfaceHook) {
        l.surfaceKey = key;
        if (surfaceHook(key, l.content, true)) return false;
    }
    return true;
}
void Gui::endWindow() {
    auto &l = current();
    if (l.clipPushed && surfaceHook) surfaceHook(l.surfaceKey, l.content, false);
    if(l.clipPushed) {l.list.popClip();l.clipPushed = false;}
    if(stack_.size() > 1)stack_.pop_back();
    popId();
}
Rect Gui::windowContent() const {return current().content;}
void Gui::bringToFront(std::string_view key) {
    auto &l = layer(mixId(idStack_.front(), key.data(), key.size()), Layer::Window);
    l.z = ++zCounter_;
}
bool Gui::isWindowFront(std::string_view key) const {
    const Id wid = mixId(idStack_.front(), key.data(), key.size());
    int best = -1;Id bestId = 0;
    for(auto &l : layers_)if(l->kind == Layer::Window && (l->frame == frame_ || l->inPreviousWorkspace(frame_)) && l->z != zTool && l->z > best) {best = l->z;bestId = l->id;}
    return bestId == wid;
}

std::optional<Id> Gui::fileDropLayerAt(Vec2 point) const {
    if (modalOpen()) return std::nullopt;
    const Layer *top = nullptr;
    for (const auto &layer : layers_) {
        if (layer->frame != frame_ || layer->kind == Layer::Overlay || !layer->rect.contains(point)) continue;
        if (!top || layer->z > top->z) top = layer.get();
    }
    if (!top || top->kind == Layer::Popup) return std::nullopt;
    return top->id;
}

// ---------------------------------------------------------------- popups
void Gui::openPopup(std::string_view key) {
    const Id pid = id(key);
    if(pid == closedByPress_)return;
    if(std::find(openPopups_.begin(), openPopups_.end(), pid) != openPopups_.end())return;
    if(popupStack_.empty())openPopups_.clear();
    else {
        const auto parent = std::find(openPopups_.begin(), openPopups_.end(), popupStack_.back());
        if(parent != openPopups_.end())openPopups_.erase(parent + 1, openPopups_.end());
    }
    openPopups_.push_back(pid);
    auto &state = popups_[pid];
    if(!state)state = std::make_unique<PopupState>();
    state->id = pid;state->frame = frame_;state->cursorAt = input_.mouse;state->movedTo.reset();
    requestRedraw(0);
}
void Gui::togglePopup(std::string_view key) {
    const Id pid = id(key);
    const auto found = std::find(openPopups_.begin(), openPopups_.end(), pid);
    if(found != openPopups_.end())openPopups_.erase(found, openPopups_.end());
    else openPopup(key);
}
bool Gui::isPopupOpen(std::string_view key) const {
    const Id pid = id(key);
    return std::find(openPopups_.begin(), openPopups_.end(), pid) != openPopups_.end();
}
void Gui::layoutPopup(PopupState &p) {
    const float h = p.height > 0 ? p.height : std::min(std::max(8.f,p.measured),std::min(popupMaxHeight,std::max(8.f,height_-4)));
    Rect r{p.anchor.x, p.anchor.bottom() + 1, p.width, h};
    switch(p.side) {
    case Side::Above: r.y = p.anchor.y - h - 1;break;
    case Side::Right: r.x = p.anchor.right() - 2;r.y = p.anchor.y - popupPadding;break;
    case Side::Left: r.x = p.anchor.x - p.width + 2;r.y = p.anchor.y - popupPadding;break;
    case Side::Floating:
        r.x = p.movedTo ? p.movedTo->x : (width_-p.width)*.5f;
        r.y = p.movedTo ? p.movedTo->y : (height_-h)*.5f;
        r.y = std::max(2.f, r.y);
        break;
    case Side::Cursor: {
        const auto at=p.movedTo.value_or(p.cursorAt);
        r.x=at.x;r.y=std::max(2.f,at.y);
        break;
    }
    case Side::Below: break;
    }
    if(r.bottom() > height_ - 2) {
        if(p.side == Side::Below && p.anchor.y - h - 1 >= 2)r.y = p.anchor.y - h - 1;
        else r.y = std::max(2.f, height_ - 2 - h);
    }
    if(r.right() > width_ - 2) {
        if(p.side == Side::Right)r.x = p.anchor.x - p.width + 2;
        if(r.right() > width_ - 2)r.x = std::max(2.f, width_ - 2 - p.width);
    }
    r.x = std::max(2.f, r.x);
    p.rect = {std::round(r.x), std::round(r.y), std::round(r.w), std::round(r.h)};
}
bool Gui::beginPopup(std::string_view key, Rect anchor, float width, float height, Side side, Vec2 dragArea) {
    const Id pid = id(key);
    const auto at = std::find(openPopups_.begin(), openPopups_.end(), pid);
    if(at == openPopups_.end())return false;
    auto &state = popups_[pid];
    if(!state) {state = std::make_unique<PopupState>();state->id = pid;}
    auto &p = *state;
    if (menuHook) p.menuKey = key;
    p.anchor = anchor;p.width = width;p.height = height;p.side = side;p.frame = frame_;
    layoutPopup(p);
    auto &l = layer(pid, Layer::Popup);
    l.frame = frame_;l.z = zPopup + int(at - openPopups_.begin());l.rect = p.rect;
    stack_.push_back(&l);
    popupStack_.push_back(pid);
    idStack_.push_back(pid);
    if(side==Side::Floating || (side==Side::Cursor && dragArea.x>0 && dragArea.y>0)) {
        const auto title=side==Side::Floating ? p.rect.takeTop(23.f+popupPadding) :
            p.rect.takeTop(std::max(0.f,popupPadding+dragArea.y-p.scroll)).takeLeft(popupPadding+dragArea.x);
        const auto drag=behavior(id("floating-title"),title);
        if(drag.pressed) {l.grab=input_.mouse;l.startRect=p.rect;}
        if(drag.hovered || drag.held)setCursor(Cursor::Move);
        if(drag.held || drag.released) {
            p.movedTo=Vec2{l.startRect.x+input_.mouse.x-l.grab.x,l.startRect.y+input_.mouse.y-l.grab.y};
            layoutPopup(p);
            l.rect=p.rect;
        }
    }
    p.mark = l.list.mark();
    const bool scrolling=p.height<=0 && p.measured>p.rect.h;
    p.scroll=scrolling?std::clamp(p.scroll,0.f,p.measured-p.rect.h):0;
    if(scrolling && hoveredLayer_==pid && p.rect.contains(input_.mouse) && wheel().y!=0){p.scroll=std::clamp(p.scroll-wheel().y*44,0.f,p.measured-p.rect.h);consumeWheel();}
    p.cursor = p.rect.y + popupPadding-p.scroll;
    l.content = p.rect.shrink(popupPadding);
    l.list.pushClip(p.rect);
    return true;
}
void Gui::endPopup() {
    if(popupStack_.empty())return;
    auto &p = *popups_[popupStack_.back()];
    auto &l = current();
    if (menuHook && p.height <= 0) menuHook(p.menuKey);
    if(p.height <= 0) {
        const float measured=p.cursor-p.rect.y+popupPadding+p.scroll;
        if((p.side==Side::Floating || p.side==Side::Cursor) && p.measured!=measured)requestRedraw(0);
        p.measured=measured;
        p.rect.h = std::min(p.measured,std::min(popupMaxHeight,std::max(8.f,height_-4)));
        if(p.rect.bottom() > height_ - 2)p.rect.y = std::max(2.f, height_ - 2 - p.rect.h);
        if(p.measured>p.rect.h)scrollbar("popup-scrollbar",{p.rect.right()-11,p.rect.y+popupPadding,8,p.rect.h-2*popupPadding},p.scroll,p.measured-2*popupPadding,p.rect.h-2*popupPadding);
    }
    l.list.popClip();
    l.rect = p.rect;
    DrawCmd shadow;shadow.type = DrawCmd::Fill;shadow.rect = {p.rect.x + 3, p.rect.y + 3, p.rect.w, p.rect.h};shadow.clip = screen();shadow.c0 = theme_.shadow;
    DrawCmd border = shadow;border.rect = p.rect.grow(1);border.c0 = theme_.border;
    DrawCmd body = shadow;body.rect = p.rect;body.c0 = theme_.menu;
    l.list.insertAt(p.mark, body);
    l.list.insertAt(p.mark, border);
    l.list.insertAt(p.mark, shadow);
    popupStack_.pop_back();
    if(stack_.size() > 1)stack_.pop_back();
    popId();
}
void Gui::closePopup() {
    if(popupStack_.empty())return;
    const auto found = std::find(openPopups_.begin(), openPopups_.end(), popupStack_.back());
    if(found != openPopups_.end())openPopups_.erase(found, openPopups_.end());
}
void Gui::closeAllPopups() {openPopups_.clear();}
Rect Gui::popupContent() const {return current().content;}
float Gui::menuCursor() const {
    if(popupStack_.empty())return 0;
    return popups_.at(popupStack_.back())->cursor;
}
Rect Gui::menuRow(float h) {
    if(popupStack_.empty())return {};
    auto &p = *popups_[popupStack_.back()];
    const Rect r{p.rect.x + popupPadding, p.cursor, p.rect.w - 2 * popupPadding-(p.height<=0 && p.measured>p.rect.h?10:0), h};
    p.cursor += h;
    return r;
}

// ---------------------------------------------------------------- modal dialogs
void Gui::deferInputToModal(std::string_view key) {
    if (deferredModalInput_) return;
    deferredInputModal_ = id(key);
    if (!layer(deferredInputModal_, Layer::Modal).visibleLastFrame) {
        cancelPointerCapture();
        unfocus();
        enterButton_ = 0;
    }
    deferredModalInput_.emplace(std::move(input_));
    input_ = {};
    input_.mouse = deferredModalInput_->mouse;
    hoveredLayer_ = noLayer;
}

bool Gui::beginModal(std::string_view key, std::string_view title, float w, float h, bool *open, float backdropOpacity) {
    const Id mid = id(key);
    auto &l = layer(mid, Layer::Modal);
    stack_.push_back(&l);
    idStack_.push_back(mid);
    if(open && !*open)return false;
    if (deferredInputModal_ == mid && deferredModalInput_) {
        input_ = std::move(*deferredModalInput_);
        deferredModalInput_.reset();
        hoveredLayer_ = mid;
        if (l.visibleLastFrame) {
            // Keep pointer input on an open combo inside the prioritized modal.
            for (auto it = openPopups_.rbegin(); it != openPopups_.rend(); ++it) {
                const auto &popup = layer(*it, Layer::Popup);
                if (popup.visibleLastFrame && popup.hit.contains(input_.mouse)) {
                    hoveredLayer_ = popup.id;
                    break;
                }
            }
        }
    }
    const bool opening = !l.visibleLastFrame && l.frame != frame_;
    if (opening) {
        closeAllPopups();
        // A popup may already have drawn before the modal opened this frame.
        for (auto &layer : layers_)
            if (layer->kind == Layer::Popup && layer->frame == frame_) layer->frame = 0;
        nextTooltip_.clear();
        if (focused_ && textFocusModal_ != mid) unfocus();
    }
    l.frame = frame_;
    l.z = deferredInputModal_ == mid ? zPopup - 1 : zModal + int(modalStack_.size());
    modalStack_.push_back(mid);
    w = std::min(w, std::max(1.f, width_ - 16));
    h = std::min(h, std::max(1.f, height_ - 16));
    auto &rect = l.modalRect;
    if(opening)rect = {std::round((width_ - w) * .5f), std::round((height_ - h) * .5f), w, h};
    if(h > rect.h)rect.y = std::min(rect.y, std::max(0.f, height_ - h));
    rect.w = w;
    rect.h = h;
    const Rect handle{rect.x, rect.y, std::max(0.f, rect.w - (open ? 24.f : 0.f)), titleHeight};
    const auto drag = behavior(id("modal-title"), handle);
    if(drag.pressed) {
        l.grab = input_.mouse;
        l.startRect = rect;
    }
    if(drag.held || drag.released) {
        rect.x = std::round(l.startRect.x + input_.mouse.x - l.grab.x);
        rect.y = std::round(l.startRect.y + input_.mouse.y - l.grab.y);
        setCursor(Cursor::Move);
    }
    rect.x = std::clamp(rect.x, 0.f, std::max(0.f, width_ - rect.w));
    rect.y = std::clamp(rect.y, 0.f, std::max(0.f, height_ - titleHeight));
    l.rect = screen();
    const auto shade = withAlpha(0, (theme_.dark ? .45f : .3f) * std::clamp(backdropOpacity, 0.f, 1.f));
    if (theme_.windowGlass.blur > 0) {
        // Dim the workspace around a modal, leaving the glass sample at its normal brightness.
        const Rect view = screen();
        l.list.fill(view.takeTop(rect.y), shade);
        l.list.fill(view.cutTop(rect.bottom()), shade);
        l.list.fill({view.x, rect.y, rect.x, rect.h}, shade);
        l.list.fill({rect.right(), rect.y, view.right() - rect.right(), rect.h}, shade);
    } else {
        l.list.fill(screen(), shade);
    }
    if(open && modalStack_.size() == 1 && openPopups_.empty() && focused_ == 0 && this->key(Key::Escape))*open = false;
    drawWindowFrame(l, title, WindowNoResize, open, rect, Icon::None);
    l.list.pushClip(l.content);
    l.clipPushed = true;
    if (surfaceHook) l.surfaceKey = key;
    return true;
}
void Gui::endModal() {
    auto &l = current();
    if (l.clipPushed && surfaceHook) surfaceHook(l.surfaceKey, l.content, false);
    if(l.clipPushed) {l.list.popClip();l.clipPushed = false;if(!modalStack_.empty())modalStack_.pop_back();}
    if(stack_.size() > 1)stack_.pop_back();
    popId();
}
bool Gui::modalOpen() const {
    for(auto &l : layers_)if(l->kind == Layer::Modal && (l->frame == frame_ || l->visibleLastFrame))return true;
    return false;
}
bool Gui::textInputAllowed() const {
    const Layer *topModal=nullptr;
    for(const auto &l:layers_){
        if(l->kind!=Layer::Modal || (l->frame!=frame_ && !l->visibleLastFrame))continue;
        if(!topModal || l->z>topModal->z || (l->z==topModal->z && l->frame>topModal->frame))
            topModal=l.get();
    }
    return !topModal || (!modalStack_.empty() && modalStack_.back()==topModal->id);
}
} // namespace cw::gui
