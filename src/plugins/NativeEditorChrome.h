// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include "core/Paths.h"
#include "gui/PresetMenu.h"
#include "gui/WindowTitleLayout.h"
#include "instruments/PluginEditorChrome.h"
#include "platform/windows/WindowOwner.h"
#include <dwmapi.h>
#include <windowsx.h>
#include <algorithm>
#include <atomic>
#include <optional>
#include <utility>

namespace cw {
// The SDK still owns the complete Win32 client area. Only Centweave's
// top-level non-client frame and its preset popup are drawn here.
class NativeEditorChrome {
    static constexpr UINT_PTR showMenuMessage = WM_APP + 0x327;
    static constexpr UINT_PTR repaintCaptionMessage = WM_APP + 0x328;
    static constexpr int commands = int(std::size(gui::presetMenuEntries));
    HWND menu_ = nullptr;
    PluginEditorAppearance appearance_;
    // Only the intent crosses from the native window loop to the host GUI.
    std::atomic<PluginPresetAction> action_{PluginPresetAction::None};
    int hover_ = HTNOWHERE, pressed_ = HTNOWHERE, selection_ = -1, menuPress_ = -1;
    bool active_ = false, captionRepaintPending_ = false;
    gui::Surface captionPixels_, menuPixels_;

    struct Caption {
        RECT outer{}, client{}, bar{}, presets{}, close{}, title{};
        POINT origin{};
        UINT dpi = 96;
    };
    static int px(int value, UINT dpi) {return MulDiv(value, dpi ? dpi : 96, 96);}
    static COLORREF color(std::uint32_t rgb) {return RGB(rgb >> 16, rgb >> 8, rgb);}
    static void fill(HDC dc, const RECT &rect, std::uint32_t rgb) {
        SetDCBrushColor(dc, color(rgb));
        FillRect(dc, &rect, static_cast<HBRUSH>(GetStockObject(DC_BRUSH)));
    }
    static gui::Rgba opaque(std::uint32_t rgb) {return rgb | 0xff000000u;}
    static std::string_view bytes(const auto &array) {
        return {array.data(), std::size_t(std::find(array.begin(), array.end(), '\0') - array.begin())};
    }
    static gui::Rect logical(const RECT &rect, float scale) {
        return {rect.left / scale, rect.top / scale, (rect.right - rect.left) / scale,
                (rect.bottom - rect.top) / scale};
    }
    gui::Font &interfaceFont() const {
        struct Cache {
            gui::Font font;
            std::array<char, 1024> base{}, preferred{};
            int face = 0;
            float gamma = 0;
            bool initialized = false;
        };
        thread_local Cache cache;
        if (!cache.initialized || appearance_.fontPath != cache.base) {
            cache.base = appearance_.fontPath;
            cache.preferred = {};
            cache.face = 0;
            cache.initialized = true;
            try {
                auto file = pathFromUtf8(bytes(cache.base));
                if (file.empty()) {
                    wchar_t executable[1024]{};
                    const auto count = GetModuleFileNameW(nullptr, executable, 1024);
                    if (count > 0 && count < 1024)
                        file = std::filesystem::path(executable).parent_path() / "resources/fonts/CentweaveSansSC-Regular.ttf";
                }
                if (!file.empty()) cache.font.load(file);
            } catch (const std::exception &) {}
        }
        if (appearance_.preferredPath != cache.preferred || appearance_.preferredFace != cache.face) {
            cache.preferred = appearance_.preferredPath;
            cache.face = appearance_.preferredFace;
            try {cache.font.setPreferredFace(pathFromUtf8(bytes(cache.preferred)), cache.face);}
            catch (const std::exception &) {cache.font.setPreferredFace({});}
        }
        if (appearance_.fontGamma != cache.gamma) {
            cache.gamma = appearance_.fontGamma;
            cache.font.setGamma(cache.gamma);
        }
        return cache.font;
    }
    static void blit(HDC dc, const gui::Surface &surface) {
        BITMAPINFO info{};
        info.bmiHeader.biSize = sizeof(info.bmiHeader);
        info.bmiHeader.biWidth = surface.width;
        info.bmiHeader.biHeight = -surface.height;
        info.bmiHeader.biPlanes = 1;
        info.bmiHeader.biBitCount = 32;
        info.bmiHeader.biCompression = BI_RGB;
        SetDIBitsToDevice(dc, 0, 0, surface.width, surface.height, 0, 0, 0, surface.height,
                         surface.pixels.data(), &info, DIB_RGB_COLORS);
    }
    static void render(HDC dc, gui::Surface &surface, int width, int height, const gui::DrawList &draw,
                       float scale, gui::Rgba background) {
        if (width <= 0 || height <= 0) return;
        if (width != surface.width || height != surface.height) surface.resize(width, height);
        gui::Renderer renderer(surface);
        renderer.clear(background);
        renderer.render(draw, scale);
        blit(dc, surface);
    }
    void repaintCaption(HWND window) {
        if (!captionRepaintPending_) captionRepaintPending_ = PostMessageW(window, repaintCaptionMessage, 0, 0) != FALSE;
    }
    static Caption boxes(HWND window) {
        Caption area;
        RECT bounds{};
        POINT clientOrigin{};
        if (!GetWindowRect(window, &bounds) || !GetClientRect(window, &area.client) ||
            !ClientToScreen(window, &clientOrigin)) return area;
        const auto dpi = GetDpiForWindow(window);
        if (dpi) area.dpi = dpi;
        area.origin = {bounds.left, bounds.top};
        area.outer = {0, 0, bounds.right - bounds.left, bounds.bottom - bounds.top};
        OffsetRect(&area.client, clientOrigin.x - bounds.left, clientOrigin.y - bounds.top);
        using namespace gui::windowTitle;
        const auto n = [&](int value) {return px(value, area.dpi);};
        area.bar = {area.client.left, std::max(0L, area.client.top - n(height)), area.client.right, area.client.top};
        const LONG closeRightEdge = area.bar.right - n(closeRight);
        area.close = {std::max(area.bar.left, closeRightEdge - n(closeSize)), area.bar.top + n(closeY),
                      closeRightEdge, area.bar.top + n(closeY + closeSize)};
        area.title = {area.bar.left + n(textInset), area.bar.top, area.bar.right - n(textRight), area.bar.bottom};
        if (pluginEditorWindowOwner()) {
            area.presets = {area.bar.left + n(menuX), area.bar.top + n(menuY),
                            std::min(area.close.left, area.bar.left + n(menuX + menuWidth)), area.bar.top + n(menuY + menuHeight)};
            area.title.left = area.bar.left + n(buttonTextInset);
        }
        return area;
    }
    static int hit(const Caption &area, POINT point) {
        point.x -= area.origin.x;
        point.y -= area.origin.y;
        if (!PtInRect(&area.bar, point)) return HTNOWHERE;
        if (PtInRect(&area.presets, point)) return HTMENU;
        if (PtInRect(&area.close, point)) return HTCLOSE;
        return HTCAPTION;
    }
    static bool control(int target) {return target == HTMENU || target == HTCLOSE;}
    static int frameHit(HWND window, const Caption &area, POINT point) {
        const int title = hit(area, point);
        if (title != HTNOWHERE) return title;
        point.x -= area.origin.x;
        point.y -= area.origin.y;
        if (PtInRect(&area.client, point)) return HTCLIENT;
        if (IsZoomed(window) || !(GetWindowLongW(window, GWL_STYLE) & WS_THICKFRAME)) return HTBORDER;
        const auto corner = px(10, area.dpi);
        const bool atLeft = point.x < area.bar.left;
        const bool atRight = point.x >= area.bar.right;
        if (point.y < area.bar.top) {
            if (point.x < corner) return HTTOPLEFT;
            if (point.x >= area.outer.right - corner) return HTTOPRIGHT;
            return HTTOP;
        }
        if (point.y >= area.client.bottom) {
            if (point.x < corner) return HTBOTTOMLEFT;
            if (point.x >= area.outer.right - corner) return HTBOTTOMRIGHT;
            return HTBOTTOM;
        }
        if (atLeft) return HTLEFT;
        if (atRight) return HTRIGHT;
        return HTBORDER;
    }
    void paintCaption(HWND window) {
        if (IsIconic(window)) return;
        const auto area = boxes(window);
        const auto dc = GetWindowDC(window);
        if (!dc) return;
        const auto clip = SaveDC(dc);
        if (!clip) {ReleaseDC(window, dc); return;}
        ExcludeClipRect(dc, area.client.left, area.client.top, area.client.right, area.client.bottom);
        fill(dc, {0, area.client.top, area.client.left, area.client.bottom}, appearance_.border);
        fill(dc, {area.client.right, area.client.top, area.outer.right, area.client.bottom}, appearance_.border);
        fill(dc, {0, area.client.bottom, area.outer.right, area.outer.bottom}, appearance_.border);
        try {
            const float scale = area.dpi / 96.f;
            gui::DrawList draw;
            const auto bar = logical(area.bar, scale);
            const bool front = active_ || menu_;
            const auto top = opaque(front ? appearance_.activeTop : appearance_.top);
            const auto bottom = opaque(front ? appearance_.activeBottom : appearance_.bottom);
            draw.gradient(bar, top, bottom);
            draw.hline(bar.x, bar.right(), bar.y, gui::withAlpha(opaque(appearance_.borderLight), front ? .45f : .25f));
            draw.hline(bar.x, bar.right(), bar.bottom() - 1, opaque(appearance_.border));
            const auto ink = opaque(front ? appearance_.text : appearance_.muted);
            if (!IsRectEmpty(&area.presets)) {
                const auto button = logical(area.presets, scale);
                if (hover_ == HTMENU || pressed_ == HTMENU || menu_)
                    draw.roundFill(button, 2, opaque(appearance_.highlight));
                gui::drawIcon(draw, gui::Icon::MoreVertical, button.shrink(2), ink);
            }
            const auto close = logical(area.close, scale);
            const bool hot = hover_ == HTCLOSE || pressed_ == HTCLOSE;
            if (hot) draw.roundFill(close, 2, gui::withAlpha(opaque(appearance_.close), .85f));
            gui::drawIcon(draw, gui::Icon::Close, close.shrink(4), opaque(hot ? appearance_.textBright : appearance_.text));
            wchar_t name[512]{};
            const auto length = GetWindowTextW(window, name, 512);
            char utf8[2048]{};
            const auto count = WideCharToMultiByte(CP_UTF8, 0, name, length, utf8, sizeof(utf8), nullptr, nullptr);
            std::string title(utf8, count);
            if (appearance_.showPresetName && !bytes(appearance_.presetName).empty()) {
                title += " · ";
                title += bytes(appearance_.presetName);
            }
            draw.textIn(interfaceFont(), logical(area.title, scale), title, ink, appearance_.titleFont);
            render(dc, captionPixels_, area.outer.right, area.bar.bottom, draw, scale, opaque(appearance_.border));
        } catch (const std::exception &) {
            fill(dc, {0, 0, area.outer.right, area.bar.bottom}, appearance_.bottom);
        }
        RestoreDC(dc, clip);
        ReleaseDC(window, dc);
    }
    float labelHeight() const {
        return appearance_.showPresetName && !bytes(appearance_.presetName).empty() ? gui::menuLabelHeight : 0.f;
    }
    int menuRowAt(HWND popup, LPARAM coordinates) const {
        RECT area{};
        GetClientRect(popup, &area);
        if (!PtInRect(&area, {GET_X_LPARAM(coordinates), GET_Y_LPARAM(coordinates)})) return -1;
        const auto scale = GetDpiForWindow(popup) / 96.f;
        if (scale <= 0) return -1;
        const float x = GET_X_LPARAM(coordinates) / scale;
        if (x < 1 + gui::menuPadding || x >= area.right / scale - 1 - gui::menuPadding) return -1;
        const float y = GET_Y_LPARAM(coordinates) / scale - 1 - gui::menuPadding - labelHeight();
        return y >= 0 && y < commands * gui::menuItemHeight ? int(y / gui::menuItemHeight) : -1;
    }
    void paintMenu(HWND popup) {
        PAINTSTRUCT paint{};
        const auto dc = BeginPaint(popup, &paint);
        RECT area{};
        GetClientRect(popup, &area);
        if (dc) try {
            const float scale = std::max(1u, GetDpiForWindow(popup)) / 96.f;
            gui::Theme theme = gui::darkTheme();
            theme.menu = opaque(appearance_.menu);
            theme.menuHover = opaque(appearance_.menuHover);
            theme.menuText = opaque(appearance_.menuText);
            theme.textOnAccent = opaque(appearance_.menuOnAccent);
            theme.textDisabled = opaque(appearance_.menuDisabled);
            theme.textDim = opaque(appearance_.muted);
            theme.accent = opaque(appearance_.accent);
            theme.fontSize = appearance_.menuFont;
            theme.smallFont = appearance_.smallFont;
            auto &font = interfaceFont();
            gui::DrawList draw;
            const auto body = logical(area, scale).shrink(1);
            draw.fill(body, theme.menu);
            float y = body.y + gui::menuPadding;
            const auto row = [&](float height) {
                const gui::Rect bounds{body.x + gui::menuPadding, y, body.w - 2 * gui::menuPadding, height};
                y += height;
                return bounds;
            };
            if (labelHeight()) gui::drawMenuLabel(draw, font, theme, row(labelHeight()), bytes(appearance_.presetName));
            for (int i = 0; i < commands; ++i) {
                const auto &entry = gui::presetMenuEntries[i];
                const auto label = bytes(appearance_.actions[i]);
                const bool showName = entry.action == PluginPresetAction::ShowName;
                const bool enabled = appearance_.presetsEnabled || showName;
                gui::drawMenuItem(draw, font, theme, row(gui::menuItemHeight), label.empty() ? entry.label : label,
                                  {}, showName && appearance_.showPresetName, enabled, enabled && selection_ == i, entry.icon);
            }
            render(dc, menuPixels_, area.right, area.bottom, draw, scale, opaque(appearance_.border));
        } catch (const std::exception &) {
            fill(dc, area, appearance_.menu);
        }
        EndPaint(popup, &paint);
    }
    void selectMenuRow(HWND popup, int row) {
        if (selection_ == row) return;
        selection_ = row;
        InvalidateRect(popup, nullptr, FALSE);
    }
    void choose() {
        if (selection_ < 0 || selection_ >= commands || (!appearance_.presetsEnabled && selection_ != commands - 1)) return;
        const auto command = gui::presetMenuEntries[selection_].action;
        closeMenu();
        if (command != PluginPresetAction::ShowName)
            if (const auto owner = pluginEditorWindowOwner()) SetForegroundWindow(owner);
        action_.store(command, std::memory_order_release);
    }
    static LRESULT CALLBACK popupProc(HWND popup, UINT message, WPARAM w, LPARAM l) {
        auto *self = reinterpret_cast<NativeEditorChrome *>(GetWindowLongPtrW(popup, GWLP_USERDATA));
        if (message == WM_NCCREATE) {
            self = static_cast<NativeEditorChrome *>(reinterpret_cast<CREATESTRUCTW *>(l)->lpCreateParams);
            SetWindowLongPtrW(popup, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
        }
        if (!self) return DefWindowProcW(popup, message, w, l);
        switch (message) {
        case WM_PAINT: self->paintMenu(popup); return 0;
        case WM_ERASEBKGND: return 1;
        case WM_MOUSEACTIVATE: return MA_NOACTIVATE;
        case WM_MOUSEMOVE:
        case WM_LBUTTONDOWN:
        case WM_LBUTTONUP: {
            TRACKMOUSEEVENT tracking{sizeof(tracking), TME_LEAVE, popup, 0};
            TrackMouseEvent(&tracking);
            const auto row = self->menuRowAt(popup, l);
            self->selectMenuRow(popup, row);
            if (message == WM_LBUTTONDOWN) {
                RECT client{};
                GetClientRect(popup, &client);
                if (!PtInRect(&client, {GET_X_LPARAM(l), GET_Y_LPARAM(l)})) self->closeMenu();
                else self->menuPress_ = row;
            } else if (message == WM_LBUTTONUP && std::exchange(self->menuPress_, -1) == row && row >= 0) {
                self->choose();
            }
            return 0;
        }
        case WM_MOUSELEAVE: self->selectMenuRow(popup, -1); return 0;
        case WM_RBUTTONDOWN:
        case WM_CANCELMODE:
        case WM_CAPTURECHANGED:
        case WM_CLOSE:
            if (self->menu_ == popup) self->closeMenu();
            return 0;
        case WM_NCDESTROY:
            if (self->menu_ == popup) self->menu_ = nullptr;
            if (const auto owner = GetWindow(popup, GW_OWNER)) self->repaintCaption(owner);
            SetWindowLongPtrW(popup, GWLP_USERDATA, 0);
            break;
        }
        return DefWindowProcW(popup, message, w, l);
    }
    void openMenu(HWND window) {
        if (menu_) {closeMenu(); return;}
        const auto area = boxes(window);
        if (IsRectEmpty(&area.presets) || pluginEditorModalBlocked() || !IsWindowEnabled(window)) return;
        WNDCLASSW cls{};
        cls.lpfnWndProc = popupProc;
        cls.hInstance = GetModuleHandleW(nullptr);
        cls.lpszClassName = L"CentweavePluginPresetMenu";
        cls.hCursor = LoadCursor(nullptr, IDC_ARROW);
        RegisterClassW(&cls);
        const int width = px(gui::presetMenuWidth + 2, area.dpi);
        const int height = px(int(commands * gui::menuItemHeight + 2 * gui::menuPadding + 2 + labelHeight()), area.dpi);
        POINT anchor{area.origin.x + area.bar.left - px(gui::windowTitle::frame, area.dpi), area.origin.y + area.bar.bottom};
        MONITORINFO monitor{};
        monitor.cbSize = sizeof(monitor);
        if (GetMonitorInfoW(MonitorFromPoint(anchor, MONITOR_DEFAULTTONEAREST), &monitor)) {
            const auto work = monitor.rcWork;
            anchor.x = std::clamp(anchor.x, work.left, std::max(work.left, work.right - width));
            if (anchor.y + height > work.bottom)
                anchor.y = std::max(work.top, area.origin.y + area.bar.top - height);
        }
        selection_ = -1;
        menuPress_ = -1;
        menu_ = CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE, cls.lpszClassName, L"", WS_POPUP,
                               anchor.x, anchor.y, width, height, window, nullptr, cls.hInstance, this);
        if (menu_) {
            ShowWindow(menu_, SW_SHOWNOACTIVATE);
            SetCapture(menu_);
            UpdateWindow(menu_);
            repaintCaption(window);
        }
    }
public:
    // Keep SDK-reported client sizes independent of the themed frame. The
    // maximized window still needs the system's off-screen sizing margins.
    static RECT frameInsets(UINT dpi, HWND window = nullptr) {
        const auto edge = std::max(1, px(gui::windowTitle::frame, dpi));
        const auto title = px(gui::windowTitle::height, dpi);
        if (window && IsZoomed(window)) {
            RECT margins{};
            if (AdjustWindowRectExForDpi(&margins, GetWindowLongW(window, GWL_STYLE), FALSE,
                                        GetWindowLongW(window, GWL_EXSTYLE), dpi ? dpi : 96)) {
                return {-margins.left, title - margins.top, margins.right, margins.bottom};
            }
        }
        return {edge, edge + title, edge, edge};
    }
    static RECT draggableCaption(HWND window) {
        const auto area = boxes(window);
        RECT drag{std::max(area.bar.left, area.presets.right), area.bar.top, area.close.left, area.bar.bottom};
        OffsetRect(&drag, area.origin.x, area.origin.y);
        return drag;
    }
    void install(HWND window) {
        const DWMNCRENDERINGPOLICY policy = DWMNCRP_DISABLED;
        DwmSetWindowAttribute(window, DWMWA_NCRENDERING_POLICY, &policy, sizeof(policy));
        repaintCaption(window);
    }
    void setAppearance(HWND window, const PluginEditorAppearance &appearance) noexcept {
        if (appearance == appearance_) return;
        const auto oldLabelHeight = labelHeight();
        appearance_ = appearance;
        if (window && IsWindowVisible(window)) repaintCaption(window);
        if (menu_ && labelHeight() != oldLabelHeight) closeMenu();
        if (menu_) InvalidateRect(menu_, nullptr, FALSE);
    }
    PluginPresetAction takeAction() noexcept {
        if (action_.load(std::memory_order_acquire) == PluginPresetAction::None) return PluginPresetAction::None;
        return action_.exchange(PluginPresetAction::None, std::memory_order_acq_rel);
    }
    void closeMenu() {
        const auto popup = std::exchange(menu_, nullptr);
        if (!popup) return;
        if (GetCapture() == popup) ReleaseCapture();
        const auto owner = GetWindow(popup, GW_OWNER);
        DestroyWindow(popup);
        if (owner) repaintCaption(owner);
    }
    bool menuKey(WPARAM key, bool pressed) {
        if (!menu_ || (key != VK_ESCAPE && key != VK_RETURN && key != VK_SPACE && key != VK_UP && key != VK_DOWN))
            return false;
        if (!pressed) return true;
        if (key == VK_ESCAPE) closeMenu();
        else if (key == VK_RETURN || key == VK_SPACE) choose();
        else {
            const int step = key == VK_DOWN ? 1 : -1;
            const int start = selection_ >= 0 ? selection_ : step > 0 ? -1 : 0;
            selectMenuRow(menu_, appearance_.presetsEnabled ? (start + step + commands) % commands : commands - 1);
        }
        return true;
    }
    std::optional<LRESULT> handle(HWND window, UINT message, WPARAM w, LPARAM l) {
        switch (message) {
        case WM_STYLECHANGING:
            if (static_cast<int>(w) == GWL_STYLE && l)
                reinterpret_cast<STYLESTRUCT *>(l)->styleNew &= ~DWORD(WS_CAPTION);
            break;
        case WM_NCCALCSIZE:
            if (l && !IsIconic(window)) {
                auto &client = w ? reinterpret_cast<NCCALCSIZE_PARAMS *>(l)->rgrc[0] : *reinterpret_cast<RECT *>(l);
                const auto margins = frameInsets(GetDpiForWindow(window), window);
                client.left = std::min(client.right, client.left + margins.left);
                client.top = std::min(client.bottom, client.top + margins.top);
                client.right = std::max(client.left, client.right - margins.right);
                client.bottom = std::max(client.top, client.bottom - margins.bottom);
                return 0;
            }
            break;
        case WM_NCPAINT:
            if (!IsIconic(window)) {captionRepaintPending_ = false; paintCaption(window); return 0;}
            break;
        case WM_NCACTIVATE: {
            active_ = w != 0;
            if (!active_) closeMenu();
            repaintCaption(window);
            return TRUE;
        }
        case WM_NCHITTEST:
            if (!IsIconic(window)) return frameHit(window, boxes(window), {GET_X_LPARAM(l), GET_Y_LPARAM(l)});
            break;
        case WM_NCMOUSEMOVE:
            if (control(int(w))) {
                TRACKMOUSEEVENT tracking{sizeof(tracking), TME_LEAVE | TME_NONCLIENT, window, 0};
                TrackMouseEvent(&tracking);
            }
            if (hover_ != int(w)) {hover_ = int(w); repaintCaption(window);}
            return 0;
        case WM_NCMOUSELEAVE: hover_ = HTNOWHERE; repaintCaption(window); return 0;
        case WM_NCLBUTTONDOWN:
        case WM_NCLBUTTONDBLCLK:
            if (control(int(w))) {
                if (!pluginEditorModalBlocked() && IsWindowEnabled(window)) {
                    pressed_ = int(w);
                    SetCapture(window);
                    repaintCaption(window);
                }
                return 0;
            }
            break;
        case WM_LBUTTONUP:
        case WM_NCLBUTTONUP:
            if (pressed_ != HTNOWHERE) {
                POINT point{};
                GetCursorPos(&point);
                const int button = std::exchange(pressed_, HTNOWHERE);
                if (GetCapture() == window) ReleaseCapture();
                repaintCaption(window);
                if (hit(boxes(window), point) != button || pluginEditorModalBlocked()) return 0;
                if (button == HTMENU) PostMessageW(window, showMenuMessage, 0, 0);
                else PostMessageW(window, WM_SYSCOMMAND, SC_CLOSE, 0);
                return 0;
            }
            break;
        case WM_CANCELMODE:
        case WM_CAPTURECHANGED:
            if (std::exchange(pressed_, HTNOWHERE) != HTNOWHERE) repaintCaption(window);
            break;
        case WM_SHOWWINDOW: if (!w) closeMenu(); break;
        case WM_NCDESTROY: closeMenu(); hover_ = pressed_ = HTNOWHERE; active_ = captionRepaintPending_ = false; break;
        case showMenuMessage: if (IsWindowVisible(window)) openMenu(window); return 0;
        case repaintCaptionMessage:
            if (std::exchange(captionRepaintPending_, false) && IsWindowVisible(window)) paintCaption(window);
            return 0;
        }
        return std::nullopt;
    }
};
} // namespace cw
