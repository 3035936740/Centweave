// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "gui/Font.h"
#include "gui/Canvas.h"
#include <array>
#include <fstream>
#include <stdexcept>
#include <unordered_map>
#if defined(__clang__) || defined(__GNUC__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-function"
#pragma GCC diagnostic ignored "-Wsign-compare"
#pragma GCC diagnostic ignored "-Wunused-parameter"
#endif
#define STB_TRUETYPE_IMPLEMENTATION
#define STBTT_STATIC
#include <stb_truetype.h>
#if defined(__clang__) || defined(__GNUC__)
#pragma GCC diagnostic pop
#endif
namespace cw::gui {
struct Font::Impl {
    std::vector<unsigned char> data;
    stbtt_fontinfo info{};
    bool ok = false;
    int ascent = 0, descent = 0, gap = 0;
    int minimumX = 0;
    std::unordered_map<std::uint64_t, Glyph> glyphs;
    std::unordered_map<std::uint64_t, float> advances;
    std::vector<std::uint8_t> bitmaps;
    std::array<std::uint8_t, 256> curve{};
    Glyph missing{};
    unsigned rasterPins=0;
    float scale(int size) const {return stbtt_ScaleForMappingEmToPixels(&info, float(size));}
};
Font::Font() : impl_(std::make_unique<Impl>()) {
    setGamma(1);
}
Font::~Font() = default;
void Font::load(const std::filesystem::path &path) {
    if(impl_->rasterPins)throw std::runtime_error("Cannot replace font during raster pass");
    std::ifstream file(path, std::ios::binary);
    if(!file)throw std::runtime_error("Interface font missing: " + path.string());
    file.seekg(0, std::ios::end);
    const auto size = std::streamoff(file.tellg());
    if(size <= 0 || size > 64 * 1024 * 1024)throw std::runtime_error("Interface font has an invalid size");
    file.seekg(0);
    impl_->data.resize(std::size_t(size));
    file.read(reinterpret_cast<char *>(impl_->data.data()), size);
    const int offset = stbtt_GetFontOffsetForIndex(impl_->data.data(), 0);
    if(offset < 0 || !stbtt_InitFont(&impl_->info, impl_->data.data(), offset))throw std::runtime_error("Interface font cannot be parsed");
    stbtt_GetFontVMetrics(&impl_->info, &impl_->ascent, &impl_->descent, &impl_->gap);
    int y0=0,x1=0,y1=0;
    stbtt_GetFontBoundingBox(&impl_->info,&impl_->minimumX,&y0,&x1,&y1);
    impl_->ok = true;
    impl_->glyphs.clear();impl_->bitmaps.clear();impl_->advances.clear();
}
bool Font::loaded() const {return impl_->ok;}
void Font::setGamma(float gamma) {
    if(impl_->rasterPins)throw std::runtime_error("Cannot change font during raster pass");
    for(int i = 0; i < 256; ++i)impl_->curve[i] = std::uint8_t(std::lround(255 * std::pow(i / 255.f, gamma)));
    impl_->glyphs.clear();impl_->bitmaps.clear();
}
std::size_t Font::cacheBytes() const {return impl_->bitmaps.size() + impl_->glyphs.size() * sizeof(Glyph);}
const Glyph &Font::glyph(std::uint32_t cp, int size, int subpixel) {
    auto &d = *impl_;
    if(!d.ok)return d.missing;
    const std::uint64_t key = std::uint64_t(cp) | std::uint64_t(size & 0xfff) << 32 | std::uint64_t(subpixel & 3) << 44;
    if(auto found = d.glyphs.find(key); found != d.glyphs.end())return found->second;
    // Bounded cache: a long session with many sizes rebuilds instead of growing forever.
    if(!d.rasterPins && d.bitmaps.size() > 8 * 1024 * 1024) {d.glyphs.clear();d.bitmaps.clear();}
    int index = stbtt_FindGlyphIndex(&d.info, int(cp));
    if(!index && cp != ' ')index = stbtt_FindGlyphIndex(&d.info, 0x25a1); // white square for missing glyphs
    const float s = d.scale(size), shift = (subpixel & 3) * .25f;
    int advance = 0, bearing = 0;
    stbtt_GetGlyphHMetrics(&d.info, index, &advance, &bearing);
    Glyph g;
    g.advance = advance * s;
    int x0 = 0, y0 = 0, x1 = 0, y1 = 0;
    stbtt_GetGlyphBitmapBoxSubpixel(&d.info, index, s, s, shift, 0, &x0, &y0, &x1, &y1);
    if(x1 > x0 && y1 > y0 && cp != ' ') {
        g.x0 = std::int16_t(x0);g.y0 = std::int16_t(y0);g.w = std::uint16_t(x1 - x0);g.h = std::uint16_t(y1 - y0);
        g.offset = std::uint32_t(d.bitmaps.size());
        d.bitmaps.resize(d.bitmaps.size() + std::size_t(g.w) * g.h);
        auto *out = d.bitmaps.data() + g.offset;
        stbtt_MakeGlyphBitmapSubpixel(&d.info, out, g.w, g.h, g.w, s, s, shift, 0, index);
        for(std::size_t i = 0, n = std::size_t(g.w) * g.h; i < n; ++i)out[i] = d.curve[out[i]];
    }
    return d.glyphs.emplace(key, g).first->second;
}
const std::uint8_t *Font::bitmap(const Glyph &g) const {
    return impl_->bitmaps.data() + g.offset;
}
void Font::beginRasterPass(){auto &d=*impl_;if(!d.rasterPins && d.bitmaps.size()>8*1024*1024){d.glyphs.clear();d.bitmaps.clear();}++d.rasterPins;}
void Font::endRasterPass(){if(!impl_->rasterPins)throw std::runtime_error("Unbalanced font raster pass");--impl_->rasterPins;}
const Glyph *Font::cachedGlyph(std::uint32_t cp,int size,int subpixel) const {
    const auto &d=*impl_;if(!d.ok)return &d.missing;
    const auto key=std::uint64_t(cp)|std::uint64_t(size&0xfff)<<32|std::uint64_t(subpixel&3)<<44;
    const auto found=d.glyphs.find(key);return found==d.glyphs.end()?nullptr:&found->second;
}
float Font::advance(std::uint32_t cp, int size) {
    auto &d = *impl_;
    if(!d.ok)return size * .5f;
    const std::uint64_t key = std::uint64_t(cp) | std::uint64_t(size & 0xfff) << 32;
    if(auto found = d.advances.find(key); found != d.advances.end())return found->second;
    int index = stbtt_FindGlyphIndex(&d.info, int(cp));
    if(!index && cp != ' ')index = stbtt_FindGlyphIndex(&d.info, 0x25a1);
    int adv = 0, bearing = 0;
    stbtt_GetGlyphHMetrics(&d.info, index, &adv, &bearing);
    const float value = adv * d.scale(size);
    if(d.advances.size() > 65536)d.advances.clear();
    d.advances.emplace(key, value);
    return value;
}
float Font::measure(std::string_view s, int size) {
    float width = 0, best = 0;
    for(std::size_t i = 0; i < s.size();) {
        const auto cp = decodeUtf8(s, i);
        if(cp == '\n') {best = std::max(best, width);width = 0;continue;}
        width += advance(cp, size);
    }
    return std::max(best, width);
}
int Font::ascent(int size) const {
    return impl_->ok ? int(std::ceil(impl_->ascent * impl_->scale(size))) : size;
}
int Font::descent(int size) const {
    return impl_->ok ? int(std::ceil(-impl_->descent * impl_->scale(size))) : size / 4;
}
int Font::minimumRasterBearing(int size) const {
    return impl_->ok ? int(std::floor(impl_->minimumX * impl_->scale(size))) : 0;
}
std::size_t Font::fit(std::string_view s, int size, float width) {
    float pen = 0;
    for(std::size_t i = 0; i < s.size();) {
        const std::size_t start = i;
        const auto cp = decodeUtf8(s, i);
        pen += advance(cp, size);
        if(pen > width + .5f)return start;
    }
    return s.size();
}
std::string Font::ellipsize(std::string_view s, int size, float width) {
    if(measure(s, size) <= width + .5f)return std::string(s);
    const char *dots = "\xe2\x80\xa6";
    const float dotsWidth = measure(dots, size);
    if(dotsWidth > width)return {};
    return std::string(s.substr(0, fit(s, size, width - dotsWidth))) + dots;
}
static bool breakableAfter(std::uint32_t cp) {
    return cp == ' ' || cp == '/' || cp == '-' || (cp >= 0x2e80 && cp < 0xa000) || (cp >= 0xff00 && cp < 0xffef) || (cp >= 0x3000 && cp < 0x3040);
}
std::vector<std::string_view> Font::wrap(std::string_view s, int size, float width) {
    std::vector<std::string_view> lines;
    std::size_t lineStart = 0;
    while(lineStart <= s.size()) {
        float pen = 0;
        std::size_t i = lineStart, lastBreak = std::string_view::npos, end = s.size();
        bool hard = false;
        while(i < s.size()) {
            const std::size_t start = i;
            const auto cp = decodeUtf8(s, i);
            if(cp == '\n') {end = start;hard = true;break;}
            pen += advance(cp, size);
            if(pen > width && start > lineStart) {
                end = lastBreak != std::string_view::npos ? lastBreak : start;
                break;
            }
            if(breakableAfter(cp))lastBreak = i;
        }
        if(i >= s.size() && !hard)end = s.size();
        auto line = s.substr(lineStart, end - lineStart);
        while(!line.empty() && line.back() == ' ')line.remove_suffix(1);
        lines.push_back(line);
        if(end >= s.size())break;
        lineStart = hard ? end + 1 : end;
        while(!hard && lineStart < s.size() && s[lineStart] == ' ')++lineStart;
    }
    return lines;
}
} // namespace cw::gui
