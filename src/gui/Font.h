// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <string>
#include <string_view>
#include <vector>
namespace cw::gui {
struct Glyph {
    std::int16_t x0 = 0, y0 = 0; // bitmap offset from pen position on the baseline
    std::uint16_t w = 0, h = 0;
    float advance = 0;
    std::uint32_t offset = 0;
};
// TrueType text via stb_truetype with an on-demand glyph cache. Sizes are pixels per em.
class Font {
  public:
    Font();
    ~Font();
    Font(const Font &) = delete;
    Font &operator=(const Font &) = delete;
    void load(const std::filesystem::path &path);
    bool loaded() const;
    bool hasPitchSymbols() const;
    std::string_view sourcePath() const;
    std::string_view preferredPath() const;
    int preferredFaceIndex() const;
    std::uint64_t revision() const;
    void setPreferredFace(const std::filesystem::path &path, int face = 0);
    // Subpixel bucket 0..3 selects a quarter-pixel horizontal phase.
    const Glyph &glyph(std::uint32_t codepoint, int size, int subpixel = 0);
    // Main-thread preparation brackets immutable raster reads. The caller must
    // join all readers before ending the pass or changing this font.
    void beginRasterPass();
    void endRasterPass();
    const Glyph *cachedGlyph(std::uint32_t codepoint,int size,int subpixel=0) const;
    const std::uint8_t *bitmap(const Glyph &glyph) const;
    float advance(std::uint32_t codepoint, int size);
    float measure(std::string_view utf8, int size);
    int ascent(int size) const;   // pixels above the baseline
    int descent(int size) const;  // pixels below the baseline (positive)
    // Conservative lower bound on every glyph bitmap's left bearing, including
    // all quarter-pixel phases. TrueType advances are unsigned/nonnegative.
    int minimumRasterBearing(int size) const;
    int lineHeight(int size) const {return ascent(size) + descent(size);}
    // Offset from a box's vertical centre to the baseline that visually centres
    // mixed Latin and CJK text.
    int centerBaseline(int size) const {return int(std::lround(size * .36f));}
    // Byte length of the longest prefix whose width fits.
    std::size_t fit(std::string_view utf8, int size, float width);
    std::string ellipsize(std::string_view utf8, int size, float width);
    // Word wrap at spaces, or between CJK characters; hard breaks on '\n'.
    std::vector<std::string_view> wrap(std::string_view utf8, int size, float width);
    // Coverage curve applied when rasterizing; <1 thickens strokes.
    void setGamma(float gamma);
    std::size_t cacheBytes() const;

  private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
} // namespace cw::gui
