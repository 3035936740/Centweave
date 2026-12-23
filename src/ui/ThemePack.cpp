// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "ui/ThemePack.h"
#include "core/LanguagePack.h"
#include <SDL3/SDL.h>
#include <nlohmann/json.hpp>
#include <miniz.h>
#include <algorithm>
#include <charconv>
#include <cmath>
#include <cstring>
#include <fstream>
#include <map>
#include <stdexcept>

namespace cw {
namespace {
using nlohmann::json;
using gui::Rgba;
using gui::SkinSurface;
constexpr std::size_t packLimit = 20 * 1024 * 1024;
constexpr auto surfaces = std::to_array<std::pair<std::string_view, SkinSurface>>({
    {"desktop", SkinSurface::Desktop}, {"panel", SkinSurface::Panel}, {"titleBar", SkinSurface::TitleBar},
    {"toolbar", SkinSurface::Toolbar}, {"arrangement", SkinSurface::Arrangement},
    {"pianoRoll", SkinSurface::PianoRoll}, {"button", SkinSurface::Button},
    {"glassDecoration", SkinSurface::GlassDecoration}, {"scorePreview", SkinSurface::ScorePreview}
});
using ThemeColorMember = decltype(&gui::Theme::desktop);
constexpr auto palette = std::to_array<std::pair<std::string_view, ThemeColorMember>>({
#define COLOR(name) {#name, &gui::Theme::name}
    COLOR(desktop),
    COLOR(desktopLine),
    COLOR(toolbarTop),
    COLOR(toolbarBottom),
    COLOR(toolbarLine),
    COLOR(panel),
    COLOR(panelAlt),
    COLOR(panelDark),
    COLOR(panelLight),
    COLOR(panelInset),
    COLOR(titleTop),
    COLOR(titleBottom),
    COLOR(titleActiveTop),
    COLOR(titleActiveBottom),
    COLOR(titleText),
    COLOR(border),
    COLOR(borderLight),
    COLOR(shadow),
    COLOR(text),
    COLOR(textDim),
    COLOR(textBright),
    COLOR(textDisabled),
    COLOR(textOnAccent),
    COLOR(accent),
    COLOR(accentDim),
    COLOR(green),
    COLOR(greenDim),
    COLOR(red),
    COLOR(redDim),
    COLOR(yellow),
    COLOR(blue),
    COLOR(dangerButton),
    COLOR(dangerDisabled),
    COLOR(textOnDanger),
    COLOR(textOnDangerDisabled),
    COLOR(buttonTop),
    COLOR(buttonBottom),
    COLOR(buttonHoverTop),
    COLOR(buttonHoverBottom),
    COLOR(buttonDownTop),
    COLOR(buttonDownBottom),
    COLOR(buttonBorder),
    COLOR(field),
    COLOR(fieldBorder),
    COLOR(fieldFocus),
    COLOR(fieldText),
    COLOR(placeholder),
    COLOR(lcd),
    COLOR(lcdText),
    COLOR(lcdGhost),
    COLOR(lcdLabel),
    COLOR(knobBody),
    COLOR(knobRim),
    COLOR(knobTrack),
    COLOR(knobValue),
    COLOR(knobPointer),
    COLOR(menu),
    COLOR(menuHover),
    COLOR(menuText),
    COLOR(menuShortcut),
    COLOR(separator),
    COLOR(selection),
    COLOR(selectionBorder),
    COLOR(hover),
    COLOR(tooltip),
    COLOR(tooltipText),
    COLOR(hintText),
    COLOR(scrollTrack),
    COLOR(scrollThumb),
    COLOR(scrollThumbHover),
    COLOR(gridBg),
    COLOR(gridRowWhite),
    COLOR(gridRowBlack),
    COLOR(gridBar),
    COLOR(gridBeat),
    COLOR(gridStep),
    COLOR(gridOctave),
    COLOR(gridTuning),
    COLOR(keyWhite),
    COLOR(keyBlack),
    COLOR(keyWhiteDown),
    COLOR(keyBlackDown),
    COLOR(keyLabel),
    COLOR(keyEdge),
    COLOR(note),
    COLOR(noteTop),
    COLOR(noteBorder),
    COLOR(noteText),
    COLOR(noteSelected),
    COLOR(noteSelectedTop),
    COLOR(noteSelectedBorder),
    COLOR(noteGhost),
    COLOR(playhead),
    COLOR(rulerTop),
    COLOR(rulerBottom),
    COLOR(rulerText),
    COLOR(loopRange),
    COLOR(marker),
    COLOR(meterLow),
    COLOR(meterMid),
    COLOR(meterHigh),
    COLOR(meterBack)
#undef COLOR
});

[[noreturn]] void invalid() {throw std::runtime_error("Invalid theme pack.");}
bool idCharacter(char c) {return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-';}
bool assetPath(std::string_view name) {
    if (!name.starts_with("assets/") || name.size() > 170 || name.find("//") != name.npos ||
        name.find("/.") != name.npos || !name.ends_with(".png")) return false;
    return std::ranges::all_of(name, [](char c) {
        return idCharacter(c) || (c >= 'A' && c <= 'Z') || c == '.' || c == '_' || c == '/';
    });
}
Rgba parseColor(const json &item) {
    const auto &value = item.get_ref<const std::string &>();
    if ((value.size() != 7 && value.size() != 9) || value.front() != '#') invalid();
    unsigned color = 0;
    const auto end = value.data() + value.size();
    const auto result = std::from_chars(value.data() + 1, end, color, 16);
    if (result.ec != std::errc() || result.ptr != end) invalid();
    return value.size() == 7 ? color | 0xff000000u : (color >> 8) | ((color & 255u) << 24);
}
std::string extract(mz_zip_archive &zip, unsigned index, std::size_t size) {
    std::string contents(size, '\0');
    if (!mz_zip_reader_extract_to_mem(&zip, index, contents.data(), contents.size(), 0)) invalid();
    return contents;
}

std::shared_ptr<const gui::Texture> parsePng(std::string_view png, std::size_t &pixelsLeft, bool cover) {
    if (png.size() < 33 || png.substr(0, 8) != "\x89PNG\r\n\x1a\n" || png.substr(12, 4) != "IHDR")
        throw std::runtime_error("Theme textures must be PNG images.");
    const auto word = [&](int offset) {
        unsigned value = 0;
        for (int i = 0; i < 4; ++i) value = (value << 8) | static_cast<unsigned char>(png[offset + i]);
        return value;
    };
    const auto w = word(16), h = word(20);
    if (word(8) != 13 || !w || !h || w > 2048 || h > 2048 || std::size_t(w) * h > pixelsLeft)
        throw std::runtime_error("Theme texture exceeds the image size limit.");
    pixelsLeft -= std::size_t(w) * h;
    auto *stream = SDL_IOFromConstMem(png.data(), png.size());
    if (!stream) invalid();
    using Surface = std::unique_ptr<SDL_Surface, decltype(&SDL_DestroySurface)>;
    const Surface loaded(SDL_LoadPNG_IO(stream, true), SDL_DestroySurface);
    if (!loaded || loaded->w != int(w) || loaded->h != int(h)) invalid();
    const Surface surface(SDL_ConvertSurface(loaded.get(), SDL_PIXELFORMAT_ARGB8888), SDL_DestroySurface);
    if (!surface) invalid();
    const unsigned divisor = cover ? std::max(1u, (std::max(w, h) + 383) / 384) : 1u;
    const auto width = std::max(1u, w / divisor), height = std::max(1u, h / divisor);
    std::vector<std::uint32_t> pixels(std::size_t(width) * height);
    for (unsigned y = 0; y < height; ++y) {
        const auto *row = static_cast<const char *>(surface->pixels) + std::size_t(y * divisor) * surface->pitch;
        if (divisor == 1) std::memcpy(pixels.data() + std::size_t(y) * width, row, width * 4);
        else for (unsigned x = 0; x < width; ++x)
            std::memcpy(&pixels[std::size_t(y) * width + x], row + x * divisor * 4, 4);
    }
    return std::make_shared<const gui::Texture>(int(width), int(height), std::move(pixels));
}
}

std::shared_ptr<const gui::Texture> readPackTexture(std::string_view png, std::size_t &pixelsLeft) {
    return parsePng(png, pixelsLeft, false);
}

std::string_view ThemePack::title(std::string_view locale) const {
    if (const auto exact = names.find(locale); exact != names.end()) return exact->second;
    if (const auto base = names.find(locale.substr(0, locale.find('-'))); base != names.end()) return base->second;
    if (const auto english = names.find("en"); english != names.end()) return english->second;
    return names.empty() ? std::string_view(id) : std::string_view(names.begin()->second);
}

ThemePack readThemePack(const std::filesystem::path &path, bool loadTextures, std::string *validatedBytes) {
    std::ifstream file(path, std::ios::binary | std::ios::ate);
    const auto bytes = file.tellg();
    if (bytes <= 0 || bytes > std::streamoff(packLimit)) throw std::runtime_error("Cannot read theme pack (20 MiB limit).");
    std::string archive(std::size_t(bytes), '\0');
    file.seekg(0);
    if (!file.read(archive.data(), std::streamsize(archive.size()))) invalid();
    mz_zip_archive zip{};
    if (!mz_zip_reader_init_mem(&zip, archive.data(), archive.size(), 0)) invalid();
    const auto close = [](mz_zip_archive *reader) {mz_zip_reader_end(reader);};
    const std::unique_ptr<mz_zip_archive, decltype(close)> guard(&zip, close);
    if (mz_zip_reader_get_num_files(&zip) > 72) invalid();
    std::map<std::string, std::pair<unsigned, std::size_t>, std::less<>> files;
    std::size_t total = 0;
    for (unsigned i = 0; i < mz_zip_reader_get_num_files(&zip); ++i) {
        if (mz_zip_reader_is_file_a_directory(&zip, i)) continue;
        char name[200]{};
        const auto length = mz_zip_reader_get_filename(&zip, i, name, sizeof(name));
        mz_zip_archive_file_stat stat{};
        if (!length || length >= sizeof(name) || std::strlen(name) + 1 != length ||
            !mz_zip_reader_file_stat(&zip, i, &stat) || stat.m_is_encrypted) invalid();
        const std::string_view filename(name);
        const bool metadata = filename == "manifest.json" || filename == "LICENSE.txt";
        if (!metadata && !assetPath(filename)) invalid();
        const std::size_t limit = metadata ? 128 * 1024 : 8 * 1024 * 1024;
        if (!stat.m_uncomp_size || stat.m_uncomp_size > limit || stat.m_uncomp_size > packLimit - total) invalid();
        total += std::size_t(stat.m_uncomp_size);
        if (!files.emplace(filename, std::pair{i, std::size_t(stat.m_uncomp_size)}).second) invalid();
    }
    const auto contents = [&](std::string_view name) {
        const auto entry = files.find(name);
        if (entry == files.end()) invalid();
        return extract(zip, entry->second.first, entry->second.second);
    };
    try {
        const auto manifest = json::parse(contents("manifest.json"));
        const auto &version = manifest.at("formatVersion");
        if (!version.is_number_integer() || version != 1) throw std::runtime_error("Unsupported theme pack format.");
        ThemePack pack;
        pack.source = path;
        pack.id = manifest.at("id").get<std::string>();
        if (pack.id.size() < 3 || pack.id.size() > 48 || !idCharacter(pack.id.front()) ||
            pack.id.front() == '-' || !std::ranges::all_of(pack.id, idCharacter) ||
            pack.id == "dark" || pack.id == "light" || pack.id == "porcelain" || pack.id == "wisteria") invalid();
        const auto setName = [&](std::string_view tag, const json &entry) {
            auto locale = normalizedLocale(tag);
            const auto &name = entry.get_ref<const std::string &>();
            if (locale.empty() || name.empty() || name.size() > 128 ||
                std::ranges::any_of(name, [](unsigned char c) {return c < 32;})) invalid();
            pack.names.emplace(std::move(locale), name);
        };
        const auto &names = manifest.at("name");
        if (names.is_string()) setName("en", names);
        else {
            if (!names.is_object() || names.empty() || names.size() > 32) invalid();
            for (const auto &[tag, name] : names.items()) setName(tag, name);
        }
        const auto base = manifest.value("base", std::string("dark"));
        if (base == "dark") pack.theme = gui::darkTheme();
        else if (base == "light") pack.theme = gui::lightTheme();
        else if (base == "porcelain") pack.theme = gui::porcelainTheme();
        else invalid();
        if (const auto colors = manifest.find("colors"); colors != manifest.end()) {
            if (!colors->is_object()) invalid();
            for (const auto &[key, value] : colors->items()) {
                if (key == "clipColors") {
                    if (!value.is_array() || value.empty() || value.size() > pack.theme.clipColors.size()) invalid();
                    for (std::size_t i = 0; i < value.size(); ++i) pack.theme.clipColors[i] = parseColor(value[i]);
                    continue;
                }
                const auto color = std::ranges::find_if(palette, [&](const auto &item) {return item.first == key;});
                if (color == palette.end()) throw std::runtime_error("Unknown theme palette key: " + key);
                pack.theme.*(color->second) = parseColor(value);
            }
        }
        if (const auto glass = manifest.find("windowGlass"); glass != manifest.end()) {
            if (!glass->is_object()) invalid();
            auto &effect = pack.theme.windowGlass;
            effect.blur = glass->value("blur", 16.f);
            effect.tintOpacity = glass->value("tintOpacity", .60f);
            effect.riseSpeed = glass->value("riseSpeed", 0.f);
            if (!std::isfinite(effect.blur) || effect.blur < 0 || effect.blur > 32 ||
                !std::isfinite(effect.tintOpacity) || effect.tintOpacity < 0 || effect.tintOpacity > 1 ||
                !std::isfinite(effect.riseSpeed) || effect.riseSpeed < 0 || effect.riseSpeed > 120)
                invalid();
        }
        std::size_t pixelsLeft = 8 * 1024 * 1024;
        if (const auto cover = manifest.find("cover"); cover != manifest.end()) {
            const auto &name = cover->get_ref<const std::string &>();
            if (!assetPath(name)) invalid();
            pack.cover = parsePng(contents(name), pixelsLeft, true);
        }
        if (const auto textures = manifest.find("textures"); textures != manifest.end()) {
            if (!textures->is_object()) invalid();
            for (const auto &[key, entry] : textures->items()) {
                const auto surface = std::ranges::find_if(surfaces, [&](const auto &item) {return item.first == key;});
                if (surface == surfaces.end()) throw std::runtime_error("Unknown theme texture surface: " + key);
                const auto &name = entry.at("file").get_ref<const std::string &>();
                const float opacity = entry.value("opacity", .3f);
                const auto fit = entry.value("fit", std::string("stretch"));
                if (!assetPath(name) || !files.contains(name) || !std::isfinite(opacity) || opacity < 0 ||
                    opacity > 1 || (fit != "stretch" && fit != "cover")) invalid();
                if (loadTextures) pack.theme.skin[std::size_t(surface->second)] =
                    {parsePng(contents(name), pixelsLeft, false), opacity, fit == "cover"};
            }
        }
        if (validatedBytes) *validatedBytes = std::move(archive);
        return pack;
    } catch (const json::exception &) {
        throw std::runtime_error("Invalid theme manifest JSON.");
    }
}
}
