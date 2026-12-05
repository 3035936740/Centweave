// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include "gui/Icons.h"
#include "gui/Theme.h"
#include "gui/Viewport.h"
#include <SDL3/SDL.h>
#include <array>
#include <cstring>

namespace cw {
class MainWindowChrome {
public:
    struct Layout {
        int edge = 0, top = 0, width = 0, height = 0;
        float scale = 1;

        gui::Vec2 local(gui::Vec2 p) const {
            return {p.x - edge / scale, p.y - top / scale};
        }
        gui::Rect outer(gui::Rect r) const {
            r.x += edge / scale;
            r.y += top / scale;
            return r;
        }
        gui::Rect client() const { return outer({0, 0, width / scale, height / scale}); }
        gui::Rect title() const {
            const auto body = client();
            return {body.x, body.x, body.w, body.y - body.x};
        }
        std::array<gui::Rect, 3> buttons() const {
            const auto bar = title();
            const float right = bar.right() - 4;
            const float y = bar.y + (bar.h - 18) * .5f;
            return {{{right - 70, y, 22, 18}, {right - 46, y, 22, 18}, {right - 22, y, 22, 18}}};
        }
        int buttonAt(gui::Vec2 point) const {
            const auto controls = buttons();
            for (std::size_t i = 0; i < controls.size(); ++i)
                if (controls[i].contains(point)) return int(i);
            return -1;
        }
    };

    explicit MainWindowChrome(SDL_Window *window) : window_(window) {}
    ~MainWindowChrome() { if (enabled_) SDL_SetWindowHitTest(window_, nullptr, nullptr); }
    MainWindowChrome(const MainWindowChrome &) = delete;
    MainWindowChrome &operator=(const MainWindowChrome &) = delete;

    void enable(bool requested) {
        if (requested_ == requested) return;
        requested_ = requested;
        cancelCapture();
        if (requested) {
            if (enabled_ || !SDL_SetWindowHitTest(window_, &hitTest, this)) return;
            enabled_ = true;
            if (!SDL_SetWindowBordered(window_, false)) {
                enabled_ = false;
                SDL_SetWindowHitTest(window_, nullptr, nullptr);
            }
        } else if (enabled_ && SDL_SetWindowBordered(window_, true)) {
            enabled_ = false;
            SDL_SetWindowHitTest(window_, nullptr, nullptr);
        }
    }
    bool enabled() const { return enabled_; }
    void cancelCapture() { captured_ = false; pressed_ = -1; }

    Layout layout(const gui::Viewport &viewport) const {
        if (!enabled_)
            return {0, 0, viewport.pixelsWide, viewport.pixelsHigh, viewport.scale};
        const int edge = std::min({int(std::round(4 * viewport.scale)),
            std::max(0, (viewport.pixelsWide - 1) / 2), std::max(0, (viewport.pixelsHigh - 1) / 2)});
        const int top = std::min(int(std::round(28 * viewport.scale)), viewport.pixelsHigh - edge - 1);
        return {edge, top, viewport.pixelsWide - 2 * edge, viewport.pixelsHigh - edge - top, viewport.scale};
    }

    // SDL hit testing performs native move and resize. Consume caption clicks
    // here while allowing a drag that began in the workspace to end over it.
    bool mouseButton(const SDL_MouseButtonEvent &event, bool workspacePressed, bool &closeRequested) {
        if (!enabled_) return false;
        const auto viewport = windowViewport();
        if (viewport.pixelsWide < 1 || viewport.pixelsHigh < 1) return false;
        const auto frame = layout(viewport);
        const auto point = viewport.fromWindow({event.x, event.y});
        if (event.button != SDL_BUTTON_LEFT)
            return !workspacePressed && !frame.client().contains(point);
        if (event.type == SDL_EVENT_MOUSE_BUTTON_DOWN) {
            if (frame.client().contains(point)) return false;
            captured_ = true;
            pressed_ = frame.buttonAt(point);
            return true;
        }
        if (!captured_) return !workspacePressed && !frame.client().contains(point);
        const int clicked = frame.buttonAt(point) == pressed_ ? pressed_ : -1;
        cancelCapture();
        switch (clicked) {
        case 0: SDL_MinimizeWindow(window_); break;
        case 1:
            if (SDL_GetWindowFlags(window_) & SDL_WINDOW_MAXIMIZED) SDL_RestoreWindow(window_);
            else SDL_MaximizeWindow(window_);
            break;
        case 2: closeRequested = true; break;
        default: break;
        }
        return true;
    }

    std::uint64_t record(const gui::Viewport &viewport, const Layout &frame, gui::Font &font,
                         const gui::Theme &theme, std::string_view title, gui::Vec2 mouse) {
        if (!enabled_) return 0;
        const auto flags = SDL_GetWindowFlags(window_);
        const bool focused = (flags & SDL_WINDOW_INPUT_FOCUS) != 0;
        const auto frameInk = theme.windowFrame ? theme.windowFrame : theme.border;
        const auto frameColor = focused ? frameInk : gui::mix(frameInk, theme.border, .45f);
        const auto bar = frame.title();
        const auto body = frame.client();
        const gui::Rect screen{0, 0, viewport.width(), viewport.height()};
        draw_.clear();
        draw_.pushClip(screen);
        draw_.fill(screen.takeTop(body.y), frameColor);
        draw_.fill(screen.takeBottom(screen.h - body.bottom()), frameColor);
        draw_.fill({0, body.y, body.x, body.h}, frameColor);
        draw_.fill({body.right(), body.y, screen.w - body.right(), body.h}, frameColor);
        draw_.gradient(bar, focused ? theme.titleActiveTop : theme.titleTop,
                       focused ? theme.titleActiveBottom : theme.titleBottom);
        draw_.hline(bar.x, bar.right(), bar.y, gui::withAlpha(theme.borderLight, .48f));
        const gui::Rect emblem{bar.x + 5, bar.cy() - 8, 16, 16};
        draw_.roundFill(emblem, 3, theme.accent);
        gui::drawIcon(draw_, gui::Icon::Wave, emblem.shrink(2), theme.textOnAccent);
        const auto controls = frame.buttons();
        draw_.textIn(font, {bar.x + 27, bar.y, controls.front().x - bar.x - 33, bar.h},
                     title, theme.titleText, theme.titleFont);
        const std::array icons{gui::Icon::Minus,
            flags & SDL_WINDOW_MAXIMIZED ? gui::Icon::Restore : gui::Icon::Maximize, gui::Icon::Close};
        for (std::size_t i = 0; i < controls.size(); ++i) {
            const auto button = controls[i];
            const bool hover = (flags & SDL_WINDOW_MOUSE_FOCUS) && button.contains(mouse);
            const bool down = hover && pressed_ == int(i);
            const bool closeHover = i == 2 && hover;
            const auto fill = closeHover ? theme.redDim
                : down ? theme.buttonDownBottom : hover ? theme.buttonHoverTop : theme.buttonBottom;
            draw_.roundFill(button, 3, fill);
            draw_.roundStroke(button, 3, theme.buttonBorder);
            gui::drawIcon(draw_, icons[i], button.centered(10, 10),
                          closeHover ? theme.textOnAccent : theme.titleText);
        }
        draw_.popClip();
        return draw_.hash();
    }

    gui::Surface &compose(const gui::Surface &client, const gui::Viewport &viewport, const Layout &frame) {
        if (framed_.width != viewport.pixelsWide || framed_.height != viewport.pixelsHigh)
            framed_.resize(viewport.pixelsWide, viewport.pixelsHigh);
        gui::Renderer(framed_).render(draw_, viewport.scale);
        for (int y = 0; y < client.height; ++y)
            std::memcpy(framed_.pixels.data() + std::size_t(y + frame.top) * framed_.width + frame.edge,
                        client.pixels.data() + std::size_t(y) * client.width,
                        std::size_t(client.width) * sizeof(std::uint32_t));
        return framed_;
    }

private:
    gui::Viewport windowViewport() const {
        int width = 0, height = 0, pixelsWide = 0, pixelsHigh = 0;
        SDL_GetWindowSize(window_, &width, &height);
        SDL_GetWindowSizeInPixels(window_, &pixelsWide, &pixelsHigh);
        return {pixelsWide, pixelsHigh, float(width), float(height), SDL_GetWindowDisplayScale(window_)};
    }
    static SDL_HitTestResult SDLCALL hitTest(SDL_Window *window, const SDL_Point *position, void *data) {
        const auto &chrome = *static_cast<MainWindowChrome *>(data);
        if (!chrome.enabled_) return SDL_HITTEST_NORMAL;
        const auto viewport = chrome.windowViewport();
        if (viewport.pixelsWide < 1 || viewport.pixelsHigh < 1) return SDL_HITTEST_NORMAL;
        const auto frame = chrome.layout(viewport);
        const auto point = viewport.fromWindow({float(position->x), float(position->y)});
        const auto body = frame.client();
        if (!(SDL_GetWindowFlags(window) & SDL_WINDOW_MAXIMIZED)) {
            const bool left = point.x < body.x, right = point.x >= body.right();
            if (point.y < body.x)
                return left ? SDL_HITTEST_RESIZE_TOPLEFT : right ? SDL_HITTEST_RESIZE_TOPRIGHT : SDL_HITTEST_RESIZE_TOP;
            if (point.y >= body.bottom())
                return left ? SDL_HITTEST_RESIZE_BOTTOMLEFT : right ? SDL_HITTEST_RESIZE_BOTTOMRIGHT : SDL_HITTEST_RESIZE_BOTTOM;
            if (left) return SDL_HITTEST_RESIZE_LEFT;
            if (right) return SDL_HITTEST_RESIZE_RIGHT;
        }
        return frame.title().contains(point) && frame.buttonAt(point) < 0 ? SDL_HITTEST_DRAGGABLE : SDL_HITTEST_NORMAL;
    }

    SDL_Window *window_;
    bool requested_ = false, enabled_ = false, captured_ = false;
    int pressed_ = -1;
    gui::DrawList draw_;
    gui::Surface framed_;
};
} // namespace cw

