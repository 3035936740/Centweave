// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "ui/AppShell.h"
#include "ui/ManagedPackFile.h"
#include <algorithm>

namespace cw {
namespace {
auto findTheme(const std::vector<ThemePack> &packs, std::string_view id) {
    return std::ranges::find(packs, id, &ThemePack::id);
}

void themeMiniature(gui::DrawList &draw, gui::Rect preview, const gui::Theme &theme) {
    draw.roundFill(preview, 2, theme.desktop);
    const auto inside = preview.shrink(3);
    const auto bar = inside.takeTop(10);
    if (theme.windowFrame) {
        draw.stroke(preview.shrink(1), theme.windowFrame, 2);
        draw.gradient(bar, theme.titleActiveTop, theme.titleActiveBottom);
    } else draw.gradient(bar, theme.toolbarTop, theme.toolbarBottom);
    const auto lane = inside.cutTop(13);
    draw.fill(lane, theme.gridRowWhite);
    draw.fill(lane.cutTop(lane.h / 3).takeTop(lane.h / 3), theme.gridRowBlack);
    draw.fill(lane.takeLeft(13), theme.panel);
    draw.vline(lane.x + 13, lane.y, lane.bottom(), theme.border);
    draw.hline(lane.x + 13, lane.right(), lane.cy(), theme.gridStep);
    draw.roundFill({lane.x + 19, lane.y + 8, lane.w * .34f, 8}, 2, theme.note);
    draw.roundFill({lane.x + 20 + lane.w * .36f, lane.y + 25, lane.w * .31f, 8}, 2, theme.noteSelected);
    draw.vline(lane.x + 16 + lane.w * .36f, lane.y, lane.bottom(), theme.playhead);
}
}

void AppShell::loadThemePacks() {
    themePacks_.clear();
    const auto installed = user_ / "theme-packs";
    const auto readDirectory = [&](const std::filesystem::path &directory, bool bundled) {
        std::error_code error;
        for (std::filesystem::directory_iterator it(directory, error), end; !error && it != end; it.increment(error)) {
            const auto path = it->path();
            std::error_code detail;
            if (path.extension() != ".cwt" || it->is_symlink(detail) || !it->is_regular_file(detail)) continue;
            try {
                auto pack = readThemePack(path, false);
                if (path.stem() != pack.id || (bundled && std::filesystem::exists(installed / (pack.id + ".disabled")))) continue;
                pack.bundled = bundled;
                if (const auto existing = findTheme(themePacks_, pack.id); existing != themePacks_.cend())
                    themePacks_.erase(existing);
                themePacks_.push_back(std::move(pack));
            } catch (const std::exception &) {
                // A removed or damaged package cannot block startup.
            }
        }
    };
    readDirectory(base_ / "resources/theme-packs", true);
    readDirectory(installed, false);
    std::ranges::sort(themePacks_, {}, &ThemePack::id);
}

void AppShell::setUiTheme(std::string_view requested, bool persist) {
    std::string id(requested);
    gui::Theme theme;
    if (id == "light") theme = gui::lightTheme();
    else if (id == "porcelain") theme = gui::porcelainTheme();
    else if (id == "wisteria") theme = gui::wisteriaTheme();
    else if (const auto pack = findTheme(themePacks_, id); pack != themePacks_.cend())
        theme = readThemePack(pack->source, true).theme;
    else {id = "dark";theme = gui::darkTheme();}
    uiThemeChoice_ = std::move(id);
    currentTheme_ = std::move(theme);
    light_ = !currentTheme_.dark;
    themeDirty_ = true;
    if (persist) savePreferences();
    if (g_) g().requestRedraw();
}

void AppShell::installThemePack(const std::filesystem::path &source) {
    std::string bytes;
    auto pack = readThemePack(source, true, &bytes);
    const auto filename = pack.id + ".cwt";
    installManagedPack(source, base_ / "resources/theme-packs" / filename,
                       user_ / "theme-packs" / filename, bytes, "Could not save the theme pack.");
    loadThemePacks();
    setUiTheme(pack.id);
    status_ = "Theme pack installed.";
}

void AppShell::removeThemePack(std::string_view id) {
    const auto found = findTheme(themePacks_, id);
    if (found == themePacks_.end()) return;
    const auto removing = found->id;
    const auto installed = user_ / "theme-packs";
    const auto filename = removing + ".cwt";
    if (std::filesystem::exists(base_ / "resources/theme-packs" / filename))
        writeManagedPack(installed / (removing + ".disabled"), "disabled\n", "Could not remove the theme pack.");
    std::filesystem::remove(installed / filename);
    loadThemePacks();
    if (uiThemeChoice_ == removing) setUiTheme("dark");
    status_ = "Theme pack removed.";
}

void AppShell::drawThemeSettings(Form &form) {
    const auto &t = g().theme();
    auto &draw = g().dl();
    const int columns = form.width() >= 500 ? 3 : 2;
    const float gap = 8;
    gui::Row row({}, gap);
    int index = 0;
    const auto render = [&](std::string_view id, std::string_view title, const gui::Theme &swatch,
                            const ThemePack *pack) {
        if (index++ % columns == 0) row = gui::Row(form.row(120), gap);
        const auto card = row.next((form.width() - gap * (columns - 1)) / columns);
        const auto select = g().behavior(g().id(id), card);
        const bool selected = uiThemeChoice_ == id;
        draw.roundFill(card, 4, select.hovered ? t.panelLight : t.panelAlt);
        draw.roundStroke(card, 4, selected ? t.accent : t.border);
        const auto preview = card.shrink(7).takeTop(72);
        if (!pack) themeMiniature(draw, preview, swatch);
        else if (pack->cover) gui::drawSkinTexture(draw, preview, {pack->cover, 1.f, true});
        else {
            draw.roundFill(preview, 3, swatch.panel);
            const auto stripe = preview.takeBottom(5);
            draw.fill(stripe, swatch.accent);
            g().label(preview, L("No cover provided"), swatch.textDim, swatch.smallFont, gui::Align::Center);
        }
        const auto cardText = card.shrink(7, 0).cutTop(82);
        const bool official = pack && pack->bundled;
        const auto caption = official ? cardText.takeTop(18) : cardText;
        if (official)
            g().label(cardText.cutTop(18).takeTop(15), L("Official add-on"), t.textDim, t.smallFont);
        g().label(caption.cutRight(22), title, t.text);
        if (selected) g().icon(caption.takeRight(18).centered(16, 16), gui::Icon::Check, t.accent);
        if (select.clicked && !selected) {
            try {setUiTheme(id);}
            catch (const std::exception &error) {status_ = error.what();}
        }
    };

    render("dark", L("Dark theme"), gui::darkTheme(), nullptr);
    render("light", L("Light theme"), gui::lightTheme(), nullptr);
    render("porcelain", L("Porcelain theme"), gui::porcelainTheme(), nullptr);
    render("wisteria", L("Wisteria theme"), gui::wisteriaTheme(), nullptr);
    for (const auto &pack : themePacks_) render(pack.id, pack.title(activeLocale_), pack.theme, &pack);
    if (form.button(L("Import theme pack...")))
        requestFile(FileDialogKind::ThemePack, [this](const std::filesystem::path &path) {installThemePack(path);});
    form.sameLine();
    if (findTheme(themePacks_, uiThemeChoice_) != themePacks_.end() &&
        form.button(L("Remove selected theme...")))
        removeThemeId_ = uiThemeChoice_;

    if (removeThemeId_.empty()) return;
    bool open = true, remove = false;
    if (g().beginModal("remove-theme-pack", L("Remove theme pack?"), 410, 140, &open)) {
        Form modal(g(), g().windowContent().shrink(12));
        if (const auto pack = findTheme(themePacks_, removeThemeId_); pack != themePacks_.end())
            modal.text(pack->title(activeLocale_));
        modal.wrapped(L("The original theme pack file is kept."));
        remove = modal.button(L("Remove theme pack"), gui::ButtonStyle::Danger);
        modal.sameLine();
        if (modal.button(L("Cancel"))) open = false;
    }
    g().endModal();
    if (remove) {
        try {removeThemePack(removeThemeId_);}
        catch (const std::exception &error) {status_ = error.what();}
    }
    if (remove || !open) removeThemeId_.clear();
}
}
