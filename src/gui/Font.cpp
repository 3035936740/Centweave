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
    struct Face {
        std::vector<unsigned char> data;
        std::string path;
        int index = 0;
        stbtt_fontinfo info{};
        int ascent = 0, descent = 0, minimumX = 0;
        float scale(int size) const {return stbtt_ScaleForMappingEmToPixels(&info, float(size));}
    };
    std::unique_ptr<Face> base, preferred, pitchSymbols;
    const Face *metrics() const {return preferred ? preferred.get() : base.get();}
    const Face &forCodepoint(std::uint32_t cp, int &index) const {
        if (pitchSymbols && ((cp>=0xe260 && cp<=0xe266) || cp==0xee60 || cp==0xee61) &&
            (index=stbtt_FindGlyphIndex(&pitchSymbols->info,int(cp))))return *pitchSymbols;
        if (preferred && (index = stbtt_FindGlyphIndex(&preferred->info, int(cp)))) return *preferred;
        index = stbtt_FindGlyphIndex(&base->info, int(cp));
        return *base;
    }
    struct GlyphSource {
        const Face *face;
        int index;
        float baselineShift = 0.f;
        float scale(int size) const {return face->scale(size) * (baselineShift ? .68f : 1.f);}
    };
    GlyphSource glyphSource(std::uint32_t cp) const {
        int index = 0;
        const auto *face = &forCodepoint(cp,index);
        if (!index && ((cp >= 0x2080 && cp <= 0x2089) || cp == 0x208b)) {
            // The bundled SC and JP faces lack Unicode subscripts. Prefer native glyphs when available.
            const auto baselineChar = cp == 0x208b ? '-' : '0' + (cp-0x2080);
            face = &forCodepoint(baselineChar,index);
            if (index) return {face,index,.14f};
        }
        // Fill only missing superscript digits. Unicode places 1, 2 and 3
        // in Latin-1, outside the superscript block.
        if (!index && (cp==0x2070 || (cp>=0x2074 && cp<=0x2079) || cp==0xb9 || cp==0xb2 || cp==0xb3)) {
            const auto digit=cp==0xb9?1u:cp==0xb2?2u:cp==0xb3?3u:cp-0x2070;
            face=&forCodepoint('0'+digit,index);
            if (index) return {face,index,-.37f};
        }
        // Keep Monzo/Val text intact when a bundled face lacks mathematical angle brackets.
        if (!index && (cp == 0x27e8 || cp == 0x27e9)) {
            face = &forCodepoint(cp == 0x27e8 ? 0x3008 : 0x3009,index);
            if (!index) face = &forCodepoint(cp == 0x27e8 ? '<' : '>',index);
        }
        if (!index && cp != ' ') index = stbtt_FindGlyphIndex(&face->info,0x25a1);
        return {face,index};
    }
    void clearCache() {glyphs.clear();advances.clear();bitmaps.clear();++revision;}
    static std::unique_ptr<Face> loadFace(const std::filesystem::path &, int);
    std::unordered_map<std::uint64_t, Glyph> glyphs;
    std::unordered_map<std::uint64_t, float> advances;
    std::vector<std::uint8_t> bitmaps;
    std::array<std::uint8_t, 256> curve{};
    Glyph missing{};
    unsigned rasterPins=0;
    std::uint64_t revision = 0;
};
Font::Font() : impl_(std::make_unique<Impl>()) {
    setGamma(1);
}
Font::~Font() = default;
std::unique_ptr<Font::Impl::Face> Font::Impl::loadFace(const std::filesystem::path &path, int index) {
    std::ifstream file(path, std::ios::binary);
    if(!file)throw std::runtime_error("Interface font missing: " + path.string());
    file.seekg(0, std::ios::end);
    const auto size = std::streamoff(file.tellg());
    if(size <= 0 || size > 64 * 1024 * 1024)throw std::runtime_error("Interface font has an invalid size");
    file.seekg(0);
    auto face = std::make_unique<Face>();
    const auto utf8 = path.u8string();
    face->path.assign(reinterpret_cast<const char *>(utf8.data()), utf8.size());
    face->index = index;
    face->data.resize(std::size_t(size));
    if (face->data.size() < 16 || !file.read(reinterpret_cast<char *>(face->data.data()), size))
        throw std::runtime_error("Interface font cannot be parsed");
    const int offset = stbtt_GetFontOffsetForIndex(face->data.data(), index);
    if (offset < 0 || std::size_t(offset) > face->data.size() - 16 ||
        !stbtt_InitFont(&face->info, face->data.data(), offset))
        throw std::runtime_error("Interface font cannot be parsed");
    int gap = 0, y0 = 0, x1 = 0, y1 = 0;
    stbtt_GetFontVMetrics(&face->info, &face->ascent, &face->descent, &gap);
    stbtt_GetFontBoundingBox(&face->info, &face->minimumX, &y0, &x1, &y1);
    return face;
}
void Font::load(const std::filesystem::path &path) {
    if(impl_->rasterPins)throw std::runtime_error("Cannot replace font during raster pass");
    auto base=Impl::loadFace(path,0);
    std::unique_ptr<Impl::Face> symbols;
    // An older installation may have just the text font. Keep its ordinary note spelling.
    const auto symbolPath=path.parent_path()/"CentweaveAccidentals-Regular.ttf";
    std::error_code ec;
    if(std::filesystem::is_regular_file(symbolPath,ec)) {
        try {
            symbols=Impl::loadFace(symbolPath,0);
            for(int cp:{0xe260,0xe261,0xe262,0xe263,0xe264,0xe265,0xe266,0xee60,0xee61})
                if(!stbtt_FindGlyphIndex(&symbols->info,cp)){symbols.reset();break;}
        } catch(const std::runtime_error &) {
            // Optional face. Do not prevent startup if the resource is damaged.
        }
    }
    impl_->base=std::move(base);
    impl_->pitchSymbols=std::move(symbols);
    impl_->preferred.reset();
    impl_->clearCache();
}
void Font::setPreferredFace(const std::filesystem::path &path, int face) {
    if(impl_->rasterPins)throw std::runtime_error("Cannot replace font during raster pass");
    if (path.empty() && !impl_->preferred) return;
    impl_->preferred = path.empty() ? nullptr : Impl::loadFace(path, face);
    impl_->clearCache();
}
bool Font::loaded() const {return bool(impl_->base);}
bool Font::hasPitchSymbols() const {return bool(impl_->pitchSymbols);}
std::string_view Font::sourcePath() const {return impl_->base ? std::string_view(impl_->base->path) : std::string_view{};}
std::string_view Font::preferredPath() const {return impl_->preferred ? std::string_view(impl_->preferred->path) : std::string_view{};}
int Font::preferredFaceIndex() const {return impl_->preferred ? impl_->preferred->index : 0;}
std::uint64_t Font::revision() const {return impl_->revision;}
void Font::setGamma(float gamma) {
    if(impl_->rasterPins)throw std::runtime_error("Cannot change font during raster pass");
    for(int i = 0; i < 256; ++i)impl_->curve[i] = std::uint8_t(std::lround(255 * std::pow(i / 255.f, gamma)));
    impl_->clearCache();
}
std::size_t Font::cacheBytes() const {return impl_->bitmaps.size() + impl_->glyphs.size() * sizeof(Glyph);}
const Glyph &Font::glyph(std::uint32_t cp, int size, int subpixel) {
    auto &d = *impl_;
    if(!d.base)return d.missing;
    const std::uint64_t key = std::uint64_t(cp) | std::uint64_t(size & 0xfff) << 32 | std::uint64_t(subpixel & 3) << 44;
    if(auto found = d.glyphs.find(key); found != d.glyphs.end())return found->second;
    // Bounded cache: a long session with many sizes rebuilds instead of growing forever.
    if(!d.rasterPins && d.bitmaps.size() > 8 * 1024 * 1024) {d.glyphs.clear();d.bitmaps.clear();}
    const auto source = d.glyphSource(cp);
    const auto &face = *source.face;
    const auto index = source.index;
    const float s = source.scale(size), shift = (subpixel & 3) * .25f;
    int advance = 0, bearing = 0;
    stbtt_GetGlyphHMetrics(&face.info, index, &advance, &bearing);
    Glyph g;
    g.advance = advance * s;
    int x0 = 0, y0 = 0, x1 = 0, y1 = 0;
    stbtt_GetGlyphBitmapBoxSubpixel(&face.info, index, s, s, shift, 0, &x0, &y0, &x1, &y1);
    if(x1 > x0 && y1 > y0 && cp != ' ') {
        g.x0 = std::int16_t(x0);g.y0 = std::int16_t(y0 + std::lround(size * source.baselineShift));
        g.w = std::uint16_t(x1 - x0);g.h = std::uint16_t(y1 - y0);
        g.offset = std::uint32_t(d.bitmaps.size());
        d.bitmaps.resize(d.bitmaps.size() + std::size_t(g.w) * g.h);
        auto *out = d.bitmaps.data() + g.offset;
        stbtt_MakeGlyphBitmapSubpixel(&face.info, out, g.w, g.h, g.w, s, s, shift, 0, index);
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
    const auto &d=*impl_;if(!d.base)return &d.missing;
    const auto key=std::uint64_t(cp)|std::uint64_t(size&0xfff)<<32|std::uint64_t(subpixel&3)<<44;
    const auto found=d.glyphs.find(key);return found==d.glyphs.end()?nullptr:&found->second;
}
float Font::advance(std::uint32_t cp, int size) {
    auto &d = *impl_;
    if(!d.base)return size * .5f;
    const std::uint64_t key = std::uint64_t(cp) | std::uint64_t(size & 0xfff) << 32;
    if(auto found = d.advances.find(key); found != d.advances.end())return found->second;
    const auto source = d.glyphSource(cp);
    int adv = 0, bearing = 0;
    stbtt_GetGlyphHMetrics(&source.face->info, source.index, &adv, &bearing);
    const float value = adv * source.scale(size);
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
    const auto *face = impl_->metrics();
    return face ? int(std::ceil(face->ascent * face->scale(size))) : size;
}
int Font::descent(int size) const {
    const auto *face = impl_->metrics();
    return face ? int(std::ceil(-face->descent * face->scale(size))) : size / 4;
}
int Font::minimumRasterBearing(int size) const {
    const auto bearing = [size](const Impl::Face *face) {
        return face ? int(std::floor(face->minimumX * face->scale(size))) : 0;
    };
    return std::min(bearing(impl_->pitchSymbols.get()),
                    std::min(bearing(impl_->base.get()),bearing(impl_->preferred.get())));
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
    return cp == ' ' || cp == '/' || cp == '-' || (cp >= 0x2e80 && cp < 0xa000) || (cp >= 0xff00 && cp < 0xffef) || (cp >= 0x3000 && cp < 0x3100);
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
