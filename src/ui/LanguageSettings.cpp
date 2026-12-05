// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "ui/AppShell.h"
#include "ui/ManagedPackFile.h"
#include <algorithm>
#include <fstream>
#include <stdexcept>
#ifdef _WIN32
#include <windows.h>
#endif

namespace cw {
namespace {
namespace fs = std::filesystem;

fs::path trustedFontFile(const fs::path &root, const fs::path &candidate) {
    std::error_code error;
    if (!fs::is_regular_file(candidate, error)) return {};
    const auto relative = fs::relative(candidate, root, error);
    if (error || relative.empty() || relative.is_absolute() || *relative.begin() == "..") return {};
    return candidate;
}

fs::path languageFontFile(const fs::path &bundled, const std::string &name) {
    if (const auto path = trustedFontFile(bundled, bundled / name); !path.empty()) return path;
#ifdef _WIN32
    wchar_t windowsDirectory[1024]{};
    const auto count = GetWindowsDirectoryW(windowsDirectory, 1024);
    if (!count || count >= 1024) return {};
    const auto fonts = fs::path(windowsDirectory) / "Fonts";
    return trustedFontFile(fonts, fonts / name);
#else
#ifdef __APPLE__
    const fs::path roots[]{"/System/Library/Fonts", "/Library/Fonts"};
#else
    const fs::path roots[]{"/usr/share/fonts", "/usr/local/share/fonts"};
#endif
    for (const auto &root : roots) {
        std::error_code error;
        for (fs::recursive_directory_iterator it(root, fs::directory_options::skip_permission_denied, error), end;
             !error && it != end; it.increment(error)) {
            if (it->path().filename() != name) continue;
            if (const auto path = trustedFontFile(root, it->path()); !path.empty()) return path;
        }
    }
    return {};
#endif
}

auto findPack(const std::vector<LanguagePack> &packs, std::string_view locale) {
    return std::ranges::find(packs, locale, &LanguagePack::locale);
}
}

void AppShell::loadLanguagePacks() {
    languagePacks_.clear();
    const auto installed = user_ / "language-packs";
    const auto readDirectory = [&](const fs::path &directory, bool bundled) {
        std::error_code error;
        for (fs::directory_iterator it(directory, error), end; !error && it != end; it.increment(error)) {
            const auto path = it->path();
            std::error_code detail;
            if (it->is_symlink(detail) || !it->is_regular_file(detail) || path.extension() != ".json") continue;
            try {
                auto pack = readLanguagePack(path);
                if (path.stem() != pack.locale || (bundled && fs::exists(installed / (pack.locale + ".disabled")))) continue;
                pack.bundled = bundled;
                const auto existing = findPack(languagePacks_, pack.locale);
                if (existing != languagePacks_.cend()) languagePacks_.erase(existing);
                languagePacks_.push_back(std::move(pack));
            } catch (const std::exception &) {
                // One bad pack must not prevent the application or other packs from opening.
            }
        }
    };
    readDirectory(base_ / "resources/language-packs", true);
    readDirectory(installed, false);
    std::ranges::sort(languagePacks_, {}, &LanguagePack::locale);
    if (uiLanguageChoice_ != "auto" && uiLanguageChoice_ != "en" && uiLanguageChoice_ != "zh" &&
        findPack(languagePacks_, uiLanguageChoice_) == languagePacks_.cend())
        uiLanguageChoice_ = "auto";
    languageDirty_ = true;
}

void AppShell::setUiLanguage(std::string_view requested, bool persist) {
    auto choice = normalizedLocale(requested);
    if (choice != "auto" && choice != "en" && choice != "zh" && findPack(languagePacks_,choice) == languagePacks_.cend())
        choice = "auto";
    if (uiLanguageChoice_ != choice) {
        uiLanguageChoice_ = std::move(choice);
        languageDirty_ = true;
    }
    if (persist) savePreferences();
    if (g_) g().requestRedraw();
}

void AppShell::setSystemLocale(std::string_view locale) {
    auto tag = normalizedLocale(locale);
    if (systemLocale_ == tag) return;
    systemLocale_ = std::move(tag);
    if (uiLanguageChoice_ == "auto") languageDirty_ = true;
}

void AppShell::applyUiLanguage() {
    if (!languageDirty_) return;
    languageDirty_ = false;
    auto candidate = uiLanguageChoice_ == "auto" ? systemLocale_ : uiLanguageChoice_;
    auto pack = languagePacks_.cend();
    for (;;) {
        if (candidate == "en" || candidate == "zh") break;
        pack = findPack(languagePacks_, candidate);
        if (pack != languagePacks_.cend()) break;
        const auto separator = candidate.rfind('-');
        if (separator == candidate.npos) {candidate = "en";break;}
        candidate.resize(separator);
    }
    const Language language = pack != languagePacks_.cend() ? Language(pack->translations)
        : Language(candidate == "zh" ? Language::Chinese : Language::English);
    if (activeLocale_ == candidate && language_ == language) return;
    activeLocale_ = candidate;
    language_ = language;
    g().font().setPreferredFace({});
    if (pack != languagePacks_.cend()) for (const auto &font : pack->fonts) {
        const auto path = languageFontFile(base_ / "resources/fonts", font.file);
        if (path.empty()) continue;
        try {
            g().font().setPreferredFace(path, font.face);
            break;
        } catch (const std::exception &) {
            // Try the next installed candidate and keep the bundled base loaded.
        }
    }
}

std::string AppShell::languageTitle(std::string_view locale) const {
    if (locale == "zh") return "中文";
    if (locale == "en") return "English";
    const auto pack = findPack(languagePacks_, locale);
    return pack != languagePacks_.cend() ? pack->title : std::string(locale);
}

void AppShell::installLanguagePack(const fs::path &source) {
    std::string bytes;
    const auto pack = readLanguagePack(source, &bytes);
    const auto filename = pack.locale + ".json";
    installManagedPack(source, base_ / "resources/language-packs" / filename,
                       user_ / "language-packs" / filename, bytes, "Could not save the language pack.");
    loadLanguagePacks();
    setUiLanguage(pack.locale);
    status_ = "Language pack installed.";
}

void AppShell::removeLanguagePack(std::string_view locale) {
    const auto pack = findPack(languagePacks_, locale);
    if (pack == languagePacks_.cend()) return;
    const auto filename = pack->locale + ".json";
    const auto installed = user_ / "language-packs";
    if (fs::exists(base_ / "resources/language-packs" / filename))
        writeManagedPack(installed / (pack->locale + ".disabled"), "disabled\n", "Could not remove the language pack.");
    fs::remove(installed / filename);
    loadLanguagePacks();
    savePreferences();
    status_ = "Language pack removed.";
}

void AppShell::drawLanguageSettings(Form &form) {
    const auto automatic = std::string(L("Automatic (system language)")) + " · " + languageTitle(activeLocale_);
    const auto preview = uiLanguageChoice_ == "auto" ? automatic : languageTitle(uiLanguageChoice_);
    bool importing = false;
    if (form.beginCombo(L("Language"), preview)) {
        if (form.option(L("Automatic (system language)"), uiLanguageChoice_ == "auto")) setUiLanguage("auto");
        if (form.option("中文", uiLanguageChoice_ == "zh")) setUiLanguage("zh");
        if (form.option("English", uiLanguageChoice_ == "en")) setUiLanguage("en");
        for (const auto &pack : languagePacks_) {
            gui::Gui::Scope scope(g(), pack.locale);
            auto label = pack.title + " (" + pack.locale + ")";
            if (pack.bundled) label += std::string(" · ") + L("Official add-on");
            if (form.option(label, uiLanguageChoice_ == pack.locale)) setUiLanguage(pack.locale);
        }
        g().menuSeparator();
        importing = form.option(L("Import language pack..."), false);
        form.endCombo();
    }
    if (importing)
        requestFile(FileDialogKind::LanguagePack, [this](const fs::path &path) {installLanguagePack(path);});
    if (findPack(languagePacks_, activeLocale_) != languagePacks_.cend() &&
        form.button(L("Remove selected language pack...")))
        removeLanguageLocale_ = activeLocale_;
    if (removeLanguageLocale_.empty()) return;
    bool open = true;
    bool remove = false;
    if (g().beginModal("remove-language-pack", L("Remove language pack?"), 410, 140, &open)) {
        Form modal(g(), g().windowContent().shrink(12));
        modal.text(languageTitle(removeLanguageLocale_));
        modal.wrapped(L("The original language pack file is kept."));
        remove = modal.button(L("Remove language pack"), gui::ButtonStyle::Danger);
        modal.sameLine();
        if (modal.button(L("Cancel"))) open = false;
    }
    g().endModal();
    if (remove) {
        try {removeLanguagePack(removeLanguageLocale_);}
        catch (const std::exception &error) {status_ = error.what();}
    }
    if (remove || !open) removeLanguageLocale_.clear();
}
}
