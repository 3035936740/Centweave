// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "gui/Canvas.h"
#include "gui/PreparedGeometry.h"
#include "gui/Font.h"
#include "gui/PreparedText.h"
#include <cstring>
#include <numbers>
#include <bit>
#include <array>
#include <memory>
#include <stdexcept>
namespace cw::gui {
namespace {
constexpr float pi = std::numbers::pi_v<float>;
inline float clamp01(float v) {return v < 0 ? 0 : v > 1 ? 1 : v;}
// a: 0..256 weight of the source colour.
inline std::uint32_t blend(std::uint32_t d, std::uint32_t s, std::uint32_t a) {
    const std::uint32_t ia = 256 - a;
    const std::uint32_t rb = (((s & 0xff00ffu) * a + (d & 0xff00ffu) * ia) >> 8) & 0xff00ffu;
    const std::uint32_t g = (((s & 0x00ff00u) * a + (d & 0x00ff00u) * ia) >> 8) & 0x00ff00u;
    return 0xff000000u | rb | g;
}
inline std::uint32_t weight(Rgba c, float coverage) {
    return std::uint32_t(alpha(c) * clamp01(coverage) * (256.f / 255.f) + .5f);
}
// 8-bit coverage times colour alpha, mapped to 0..256 so full coverage is opaque.
inline std::uint32_t coverageWeight(std::uint8_t v, Rgba c) {
    const std::uint32_t w = (std::uint32_t(v) * std::uint32_t(alpha(c)) * 257u + 0x8000u) >> 16;
    return w + (w >> 7);
}
inline void plot(std::uint32_t &d, Rgba c, std::uint32_t a) {
    if(a >= 256)d = 0xff000000u | c;
    else if(a)d = blend(d, c, a);
}
inline void span(std::uint32_t *row, int x0, int x1, Rgba c, std::uint32_t a) {
    if(x1 <= x0 || !a)return;
    if(a >= 256)std::fill(row + x0, row + x1, 0xff000000u | c);
    else for(int x = x0; x < x1; ++x)row[x] = blend(row[x], c, a);
}
inline float overlap(float a0, float a1, float b0, float b1) {
    return std::max(0.f, std::min(a1, b1) - std::max(a0, b0));
}
// Signed distance to a rounded rectangle (negative inside).
inline float roundDistance(float px, float py, const Rect &r, float radius) {
    const float hx = r.w * .5f - radius, hy = r.h * .5f - radius;
    const float qx = std::abs(px - r.cx()) - hx, qy = std::abs(py - r.cy()) - hy;
    const float ox = std::max(qx, 0.f), oy = std::max(qy, 0.f);
    return std::sqrt(ox * ox + oy * oy) + std::min(std::max(qx, qy), 0.f) - radius;
}
inline void hashBytes(std::uint64_t &h, const void *data, std::size_t n) {
    // Frame change detection, not a persistent or cryptographic digest.
    // Process unaligned words via memcpy; never hash DrawCmd padding. Length
    // delimiters keep differently segmented payloads distinguishable.
    const auto *p = static_cast<const unsigned char *>(data);
    auto word=[&](std::uint64_t v){h=std::rotl(h ^ v,27)*0x9e3779b185ebca87ull;};
    word(n);
    while(n>=8){std::uint64_t v;std::memcpy(&v,p,8);word(v);p+=8;n-=8;}
    if(n>=4){std::uint32_t v;std::memcpy(&v,p,4);word(v);p+=4;n-=4;}
    if(n>=2){std::uint16_t v;std::memcpy(&v,p,2);word(v);p+=2;n-=2;}
    if(n)word(*p);
}
template <class T> inline void hashValue(std::uint64_t &h, const T &v) {hashBytes(h, &v, sizeof(v));}
} // namespace

Rgba withAlpha(Rgba c, float a) {
    return (c & 0xffffffu) | (Rgba(std::lround(clamp01(a) * 255)) << 24);
}
Rgba mix(Rgba a, Rgba b, float t) {
    t = clamp01(t);
    // The interpolated byte is nonnegative. Promote the already-rounded float
    // before adding .5: float addition can incorrectly round a value just
    // below a half-integer upwards. This preserves lround's result without
    // calling the runtime rounding function for every channel of every row.
    auto lerp = [&](int x, int y) {const float value=x+(y-x)*t;return int(double(value)+.5);};
    return rgba(lerp(red(a), red(b)), lerp(green(a), green(b)), lerp(blue(a), blue(b)), lerp(alpha(a), alpha(b)));
}
Rgba lighten(Rgba c, float amount) {return (mix(c, 0xffffffffu, amount) & 0xffffffu) | (c & 0xff000000u);}
Rgba darken(Rgba c, float amount) {return (mix(c, 0xff000000u, amount) & 0xffffffu) | (c & 0xff000000u);}
Rgba hsv(float hue, float s, float v, int a) {
    hue = hue - std::floor(hue);
    const float h = hue * 6, f = h - std::floor(h);
    const float p = v * (1 - s), q = v * (1 - s * f), t = v * (1 - s * (1 - f));
    float r = v, g = t, b = p;
    switch(int(h) % 6) {
    case 1: r = q;g = v;b = p;break;
    case 2: r = p;g = v;b = t;break;
    case 3: r = p;g = q;b = v;break;
    case 4: r = t;g = p;b = v;break;
    case 5: r = v;g = p;b = q;break;
    default: break;
    }
    return rgba(int(r * 255 + .5f), int(g * 255 + .5f), int(b * 255 + .5f), a);
}
Rect Rect::intersect(const Rect &o) const {
    const float x0 = std::max(x, o.x), y0 = std::max(y, o.y);
    const float x1 = std::min(right(), o.right()), y1 = std::min(bottom(), o.bottom());
    return {x0, y0, std::max(0.f, x1 - x0), std::max(0.f, y1 - y0)};
}

std::uint32_t decodeUtf8(std::string_view s, std::size_t &i) {
    const auto c = static_cast<unsigned char>(s[i++]);
    if(c < 0x80)return c;
    int extra = c >= 0xf0 && c < 0xf8 ? 3 : c >= 0xe0 ? 2 : c >= 0xc0 ? 1 : -1;
    if(extra < 0)return 0xfffd;
    std::uint32_t cp = c & (0x3f >> extra);
    for(int k = 0; k < extra; ++k) {
        if(i >= s.size() || (static_cast<unsigned char>(s[i]) & 0xc0) != 0x80)return 0xfffd;
        cp = cp << 6 | (static_cast<unsigned char>(s[i++]) & 0x3f);
    }
    return cp > 0x10ffff ? 0xfffd : cp;
}
void appendUtf8(std::string &out, std::uint32_t cp) {
    if(cp < 0x80)out += char(cp);
    else if(cp < 0x800) {out += char(0xc0 | cp >> 6);out += char(0x80 | (cp & 0x3f));}
    else if(cp < 0x10000) {out += char(0xe0 | cp >> 12);out += char(0x80 | (cp >> 6 & 0x3f));out += char(0x80 | (cp & 0x3f));}
    else {out += char(0xf0 | cp >> 18);out += char(0x80 | (cp >> 12 & 0x3f));out += char(0x80 | (cp >> 6 & 0x3f));out += char(0x80 | (cp & 0x3f));}
}

// ---------------------------------------------------------------- DrawList
void DrawList::clear() {
    textures_.clear();
    backdrop_ = {};
    cmds_.clear();clips_.clear();text_.clear();points_.clear();bytes_.clear();pixels_.clear();
}
void DrawList::pushClip(Rect r) {
    clips_.push_back(clips_.empty() ? r : clips_.back().intersect(r));
}
void DrawList::popClip() {
    if(!clips_.empty())clips_.pop_back();
}
DrawCmd DrawList::base(DrawCmd::Type type, Rect r) const {
    DrawCmd cmd;cmd.type = type;cmd.rect = r;cmd.clip = clip();
    return cmd;
}
void DrawList::push(const DrawCmd &cmd) {
    if(cmd.clip.empty() || !cmd.clip.overlaps(cmd.rect))return;
    cmds_.push_back(cmd);
}
void DrawList::moveTailBefore(std::size_t first, std::size_t at) {
    if(at<first && first<cmds_.size())
        std::rotate(cmds_.begin()+std::ptrdiff_t(at),cmds_.begin()+std::ptrdiff_t(first),cmds_.end());
}
void DrawList::insertAt(std::size_t at, const DrawCmd &cmd) {
    cmds_.insert(cmds_.begin() + std::ptrdiff_t(std::min(at, cmds_.size())), cmd);
}
void DrawList::fill(Rect r, Rgba c) {
    if(alpha(c) && !r.empty()) {auto cmd = base(DrawCmd::Fill, r);cmd.c0 = c;push(cmd);}
}
void DrawList::gradient(Rect r, Rgba top, Rgba bottom) {
    if(r.empty())return;
    auto cmd = base(DrawCmd::Gradient, r);cmd.c0 = top;cmd.c1 = bottom;push(cmd);
}
void DrawList::roundFill(Rect r, float radius, Rgba c) {
    if(!alpha(c) || r.empty())return;
    auto cmd = base(DrawCmd::RoundFill, r);cmd.p0 = radius;cmd.c0 = c;push(cmd);
}
void DrawList::roundGradient(Rect r, float radius, Rgba top, Rgba bottom, float upperLeftCut) {
    if(r.empty())return;
    auto cmd = base(DrawCmd::RoundGradient, r);cmd.p0 = radius;cmd.p2 = upperLeftCut;cmd.c0 = top;cmd.c1 = bottom;push(cmd);
}
void DrawList::roundStroke(Rect r, float radius, Rgba c, float width, float upperLeftCut) {
    if(!alpha(c) || r.empty())return;
    auto cmd = base(DrawCmd::RoundStroke, r);cmd.p0 = radius;cmd.p1 = width;cmd.p2 = upperLeftCut;cmd.c0 = c;push(cmd);
}
void DrawList::stroke(Rect r, Rgba c, float width) {
    fill({r.x, r.y, r.w, width}, c);
    fill({r.x, r.bottom() - width, r.w, width}, c);
    fill({r.x, r.y + width, width, r.h - 2 * width}, c);
    fill({r.right() - width, r.y + width, width, r.h - 2 * width}, c);
}
void DrawList::hline(float x0, float x1, float y, Rgba c, float width) {
    fill({std::min(x0, x1), y, std::abs(x1 - x0), width}, c);
}
void DrawList::vline(float x, float y0, float y1, Rgba c, float width) {
    fill({x, std::min(y0, y1), width, std::abs(y1 - y0)}, c);
}
void DrawList::line(Vec2 a, Vec2 b, Rgba c, float width, LineCap cap) {
    if(!alpha(c))return;
    const float m = width * .5f + 1;
    auto cmd = base(DrawCmd::Line, {std::min(a.x, b.x) - m, std::min(a.y, b.y) - m, std::abs(b.x - a.x) + 2 * m, std::abs(b.y - a.y) + 2 * m});
    cmd.p0 = a.x;cmd.p1 = a.y;cmd.p2 = b.x;cmd.p3 = b.y;cmd.p4 = width;cmd.p5 = float(cap);cmd.c0 = c;push(cmd);
}
void DrawList::polyline(const Vec2 *p, std::size_t n, Rgba c, float width, LineCap cap) {
    if(n < 2 || !alpha(c))return;
    float x0 = p[0].x, y0 = p[0].y, x1 = x0, y1 = y0;
    for(std::size_t i = 1; i < n; ++i) {x0 = std::min(x0, p[i].x);y0 = std::min(y0, p[i].y);x1 = std::max(x1, p[i].x);y1 = std::max(y1, p[i].y);}
    const float m = width * .5f + 1;
    auto cmd = base(DrawCmd::Polyline, {x0 - m, y0 - m, x1 - x0 + 2 * m, y1 - y0 + 2 * m});
    if(cmd.clip.empty() || !cmd.clip.overlaps(cmd.rect))return;
    cmd.offset = std::uint32_t(points_.size());cmd.count = std::uint32_t(n);cmd.p4 = width;cmd.p5 = float(cap);cmd.c0 = c;
    points_.insert(points_.end(), p, p + n);
    cmds_.push_back(cmd);
}
void DrawList::circle(Vec2 center, float radius, Rgba c) {
    if(!alpha(c))return;
    auto cmd = base(DrawCmd::Circle, {center.x - radius - 1, center.y - radius - 1, 2 * radius + 2, 2 * radius + 2});
    cmd.p0 = center.x;cmd.p1 = center.y;cmd.p2 = radius;cmd.c0 = c;push(cmd);
}
void DrawList::ring(Vec2 center, float radius, Rgba c, float width) {
    if(!alpha(c))return;
    const float m = radius + width * .5f + 1;
    auto cmd = base(DrawCmd::Ring, {center.x - m, center.y - m, 2 * m, 2 * m});
    cmd.p0 = center.x;cmd.p1 = center.y;cmd.p2 = radius;cmd.p4 = width;cmd.c0 = c;push(cmd);
}
void DrawList::arc(Vec2 center, float radius, float from, float to, Rgba c, float width) {
    if(!alpha(c) || to <= from)return;
    const float m = radius + width * .5f + 1;
    auto cmd = base(DrawCmd::Arc, {center.x - m, center.y - m, 2 * m, 2 * m});
    cmd.p0 = center.x;cmd.p1 = center.y;cmd.p2 = radius;cmd.p3 = from;cmd.p5 = to;cmd.p4 = width;cmd.c0 = c;push(cmd);
}
void DrawList::triangle(Vec2 a, Vec2 b, Vec2 c, Rgba color) {
    if(!alpha(color))return;
    const float x0 = std::min({a.x, b.x, c.x}), y0 = std::min({a.y, b.y, c.y});
    const float x1 = std::max({a.x, b.x, c.x}), y1 = std::max({a.y, b.y, c.y});
    auto cmd = base(DrawCmd::Triangle, {x0 - 1, y0 - 1, x1 - x0 + 2, y1 - y0 + 2});
    if(cmd.clip.empty() || !cmd.clip.overlaps(cmd.rect))return;
    cmd.offset = std::uint32_t(points_.size());cmd.count = 3;cmd.c0 = color;
    points_.push_back(a);points_.push_back(b);points_.push_back(c);
    cmds_.push_back(cmd);
}
void DrawList::text(Font &f, float x, float y, std::string_view s, Rgba c, int size, float maxWidth) {
    if(s.empty() || !alpha(c))return;
    font = &f;
    const float width = maxWidth >= 0 ? maxWidth : f.measure(s, size);
    auto cmd = base(DrawCmd::Text, {x, y, width + 2, float(f.lineHeight(size))});
    if(cmd.clip.empty() || !cmd.clip.overlaps(cmd.rect))return;
    cmd.offset = std::uint32_t(text_.size());cmd.count = std::uint32_t(s.size());
    cmd.p0 = x;cmd.p1 = y + float(f.ascent(size));cmd.p2 = maxWidth;cmd.fontSize = std::uint16_t(size);cmd.c0 = c;
    text_.append(s);
    cmds_.push_back(cmd);
}
void DrawList::textIn(Font &f, Rect r, std::string_view s, Rgba c, int size, Align align) {
    if(s.empty())return;
    std::string fitted;
    float width = f.measure(s, size);
    if(width > r.w + .5f) {fitted = f.ellipsize(s, size, r.w);s = fitted;width = f.measure(s, size);}
    float x = r.x;
    if(align == Align::Center)x = std::floor(r.cx() - width * .5f);
    else if(align == Align::Right)x = std::floor(r.right() - width);
    const float baseline = std::floor(r.cy()) + float(f.centerBaseline(size));
    pushClip(r.grow(1));
    text(f, x, baseline - float(f.ascent(size)), s, c, size);
    popClip();
}
void DrawList::mask(Rect r, const std::uint8_t *coverage, int w, int h, Rgba c) {
    if(w <= 0 || h <= 0)return;
    auto cmd = base(DrawCmd::Mask, r);
    if(cmd.clip.empty() || !cmd.clip.overlaps(cmd.rect))return;
    cmd.offset = std::uint32_t(bytes_.size());cmd.count = std::uint32_t(w * h);cmd.p0 = float(w);cmd.p1 = float(h);cmd.c0 = c;
    bytes_.insert(bytes_.end(), coverage, coverage + std::size_t(w) * h);
    cmds_.push_back(cmd);
}
void DrawList::image(Rect r, const std::uint32_t *px, int w, int h) {
    if(w <= 0 || h <= 0)return;
    auto cmd = base(DrawCmd::Image, r);
    if(cmd.clip.empty() || !cmd.clip.overlaps(cmd.rect))return;
    cmd.offset = std::uint32_t(pixels_.size());cmd.count = std::uint32_t(w * h);cmd.p0 = float(w);cmd.p1 = float(h);
    pixels_.insert(pixels_.end(), px, px + std::size_t(w) * h);
    cmds_.push_back(cmd);
}
Texture::Texture(int width, int height, std::vector<std::uint32_t> pixels)
    : width(width), height(height), pixels(std::move(pixels)), fingerprint(1469598103934665603ull) {
    hashValue(fingerprint, width);
    hashValue(fingerprint, height);
    hashBytes(fingerprint, this->pixels.data(), this->pixels.size() * sizeof(std::uint32_t));
}
void DrawList::texture(Rect r, const std::shared_ptr<const Texture> &value, float opacity) {
    if (!value || opacity <= 0) return;
    auto cmd = base(DrawCmd::TextureImage, r);
    if (cmd.clip.empty() || !cmd.clip.overlaps(cmd.rect)) return;
    cmd.offset = std::uint32_t(textures_.size());
    cmd.p2 = opacity;
    textures_.push_back(value);
    cmds_.push_back(cmd);
}
std::uint64_t DrawList::hash() const {
    std::uint64_t h = 1469598103934665603ull;
    const auto bits=[](float value){return std::bit_cast<std::uint32_t>(value);};
    for(const auto &c : cmds_) {
        // Explicit words contain all fields, never object padding. This is a
        // volatile dirty-frame hash, not a persisted/wire format. One length
        // delimiter per command replaces per-scalar delimiters and mixes.
        const std::array<std::uint32_t,19> words{
            std::uint32_t(c.type)|(std::uint32_t(c.align)<<8)|(std::uint32_t(c.fontSize)<<16),
            bits(c.clip.x),bits(c.clip.y),bits(c.clip.w),bits(c.clip.h),
            bits(c.rect.x),bits(c.rect.y),bits(c.rect.w),bits(c.rect.h),
            bits(c.p0),bits(c.p1),bits(c.p2),bits(c.p3),bits(c.p4),bits(c.p5),
            c.c0,c.c1,c.offset,c.count};
        hashBytes(h,words.data(),words.size()*sizeof(words[0]));
    }
    hashBytes(h, text_.data(), text_.size());
    if (!text_.empty() && font) hashValue(h, font->revision());
    for(const auto &p : points_) {hashValue(h, p.x);hashValue(h, p.y);}
    hashBytes(h, bytes_.data(), bytes_.size());
    hashBytes(h, pixels_.data(), pixels_.size() * sizeof(std::uint32_t));
    for (const auto &texture : textures_) hashValue(h, texture->fingerprint);
    if (backdrop_) {
        const auto &r = backdrop_.area;
        const std::array<float, 5> values{r.x, r.y, r.w, r.h, backdrop_.radius};
        hashBytes(h, values.data(), sizeof(values));
    }
    return h;
}

// ---------------------------------------------------------------- Renderer
Renderer::Box Renderer::bounds(const Rect &r, const Rect &clip) const {
    Box b;
    if(optimized_){
        // Only raw clip conversion is shared on this raster thread. Surface
        // dimensions and row ownership can differ between Renderer instances.
        struct ClipCache {Rect rect{};Box box{};bool valid=false;};
        static thread_local ClipCache cached;
        if(!cached.valid || cached.rect!=clip){
            cached.box={int(std::lround(clip.x)),int(std::lround(clip.y)),int(std::lround(clip.right())),int(std::lround(clip.bottom()))};
            cached.rect=clip;cached.valid=true;
        }
        b.x0=std::max({0,int(std::floor(r.x)),cached.box.x0});
        b.y0=std::max({0,firstRow_,int(std::floor(r.y)),cached.box.y0});
        b.x1=std::min({s_.width,int(std::ceil(r.right())),cached.box.x1});
        b.y1=std::min({s_.height,lastRow_,int(std::ceil(r.bottom())),cached.box.y1});
    }else{
        b.x0 = std::max({0, int(std::floor(r.x)), int(std::lround(clip.x))});
        b.y0 = std::max({0, firstRow_, int(std::floor(r.y)), int(std::lround(clip.y))});
        b.x1 = std::min({s_.width, int(std::ceil(r.right())), int(std::lround(clip.right()))});
        b.y1 = std::min({s_.height, lastRow_, int(std::ceil(r.bottom())), int(std::lround(clip.bottom()))});
    }
    b.y0=firstOwnedRow(b.y0);
    return b;
}
void Renderer::blendPixel(int x, int y, Rgba c, float coverage) {
    plot(s_.pixels[std::size_t(y) * s_.width + x], c, weight(c, coverage));
}
void Renderer::clear(Rgba c) {
    std::fill(s_.pixels.begin(), s_.pixels.end(), 0xff000000u | c);
}
void Renderer::fillRect(Rect r, Rgba c, const Rect &clip) {
    fillGradient(r, c, c, clip);
}
void Renderer::fillGradient(Rect r, Rgba top, Rgba bottom, const Rect &clip) {
    const auto b = bounds(r, clip);
    if(b.x0 >= b.x1 || b.y0 >= b.y1)return;
    const bool flat = top == bottom;
    const float left = overlap(float(b.x0), float(b.x0 + 1), r.x, r.right());
    const float right = overlap(float(b.x1 - 1), float(b.x1), r.x, r.right());
    if(optimized_ && flat){
        const auto solid=weight(top,1),leftWeight=weight(top,left),rightWeight=weight(top,right),single=weight(top,std::min(left,right));
        const int fullFirst=int(std::ceil(r.y)),fullLast=int(std::floor(r.bottom()));
        for(int y=b.y0;y<b.y1;y+=rowStep_){
            auto *row=s_.pixels.data()+std::size_t(y)*s_.width;
            if(y>=fullFirst && y<fullLast){
                if(b.x1-b.x0==1)plot(row[b.x0],top,single);
                else {plot(row[b.x0],top,leftWeight);span(row,b.x0+1,b.x1-1,top,solid);plot(row[b.x1-1],top,rightWeight);}
            }else{
                const float coverage=overlap(float(y),float(y+1),r.y,r.bottom());
                if(b.x1-b.x0==1)plot(row[b.x0],top,weight(top,coverage*std::min(left,right)));
                else {plot(row[b.x0],top,weight(top,coverage*left));span(row,b.x0+1,b.x1-1,top,weight(top,coverage));plot(row[b.x1-1],top,weight(top,coverage*right));}
            }
        }
        return;
    }
    for(int y = b.y0; y < b.y1; y+=rowStep_) {
        const float rowCov = overlap(float(y), float(y + 1), r.y, r.bottom());
        const Rgba c = flat ? top : mix(top, bottom, r.h > 1 ? (y + .5f - r.y) / r.h : 0);
        auto *row = s_.pixels.data() + std::size_t(y) * s_.width;
        if(b.x1 - b.x0 == 1) {plot(row[b.x0], c, weight(c, rowCov * std::min(left, right)));continue;}
        plot(row[b.x0], c, weight(c, rowCov * left));
        span(row, b.x0 + 1, b.x1 - 1, c, weight(c, rowCov));
        plot(row[b.x1 - 1], c, weight(c, rowCov * right));
    }
}
void Renderer::fillRound(Rect r, float radius, Rgba top, Rgba bottom, const Rect &clip) {
    radius = std::clamp(radius, 0.f, std::min(r.w, r.h) * .5f);
    if(radius < .5f) {fillGradient(r, top, bottom, clip);return;}
    const auto b = bounds(r, clip);
    const bool flat = top == bottom;
    for(int y = b.y0; y < b.y1; y+=rowStep_) {
        const float py = y + .5f;
        const Rgba c = flat ? top : mix(top, bottom, (py - r.y) / r.h);
        auto *row = s_.pixels.data() + std::size_t(y) * s_.width;
        auto exact = [&](int x0, int x1) {
            for(int x = std::max(x0, b.x0); x < std::min(x1, b.x1); ++x)
                plot(row[x], c, weight(c, .5f - roundDistance(x + .5f, py, r, radius)));
        };
        if(py < r.y + 1 || py > r.bottom() - 1) {exact(b.x0, b.x1);continue;}
        float inset = 0;
        const float dt = (r.y + radius) - py, db = py - (r.bottom() - radius);
        const float d = std::max(dt, db);
        if(d > 0)inset = radius - std::sqrt(std::max(0.f, radius * radius - d * d));
        const int el = int(std::floor(r.x + inset)) + 1, er = int(std::ceil(r.right() - inset)) - 1;
        if(er <= el) {exact(b.x0, b.x1);continue;}
        exact(b.x0, el);
        span(row, std::max(el, b.x0), std::min(er, b.x1), c, weight(c, 1));
        exact(std::max(er, el), b.x1);
    }
}
void Renderer::strokeRound(Rect r, float radius, float width, Rgba c, const Rect &clip) {
    radius = std::clamp(radius, 0.f, std::min(r.w, r.h) * .5f);
    const auto b = bounds(r, clip);
    const float band = std::max(radius, width) + 1;
    for(int y = b.y0; y < b.y1; y+=rowStep_) {
        const float py = y + .5f;
        auto *row = s_.pixels.data() + std::size_t(y) * s_.width;
        auto ringAt = [&](int x0, int x1) {
            for(int x=std::max(x0,b.x0);x<std::min(x1,b.x1);++x) {
                const float d = roundDistance(x + .5f, py, r, radius);
                plot(row[x], c, weight(c, clamp01(.5f - d) - clamp01(.5f - d - width)));
            }
        };
        if(py < r.y + band || py > r.bottom() - band) {
            if(b.x1<=b.x0)continue;
            const float qy=std::abs(py-r.cy())-(r.h*.5f-radius);
            const float half=std::max(0.f,r.w*.5f-radius+std::min(qy,0.f));
            const int first=std::clamp(int(std::ceil(r.cx()-half))+1,b.x0,b.x1);
            const int last=std::clamp(int(std::floor(r.cx()+half))-1,first,b.x1);
            ringAt(b.x0,first);
            if(last>first){const float d=roundDistance(r.cx(),py,r,radius);span(row,first,last,c,weight(c,clamp01(.5f-d)-clamp01(.5f-d-width)));}
            ringAt(last,b.x1);continue;
        }
        const int l1 = int(std::ceil(r.x + width)) + 1, r0 = int(std::floor(r.right() - width)) - 1;
        if(r0 <= l1) {ringAt(b.x0, b.x1);continue;}
        ringAt(b.x0, l1);
        ringAt(r0, b.x1);
    }
}
void Renderer::fillStrokeRound(Rect r,float radius,float width,Rgba top,Rgba bottom,Rgba border,
                               const Rect &clip,float upperLeftCut) {
    radius=std::clamp(radius,0.f,std::min(r.w,r.h)*.5f);
    const float cut=std::clamp(upperLeftCut,0.f,std::min(r.w,r.h));
    if(radius<.5f && cut==0){fillGradient(r,top,bottom,clip);strokeRound(r,radius,width,border,clip);return;}
    const auto b=bounds(r,clip);if(b.x0>=b.x1 || b.y0>=b.y1)return;
    // Piano-roll notes have integer Y/height/radius/stroke. Their exact
    // coverage repeats across pitch rows; retain X to preserve float rounding.
    // Other geometry retains the reference kernel. Bounded GUI-thread cache.
    if(optimized_ && cut==0 && std::abs(r.x)<100000 && std::abs(r.y)<100000 && r.w<=128 && r.h<=64 &&
       r.y==std::floor(r.y) && r.h==std::floor(r.h) && radius==std::floor(radius) && width==std::floor(width)){
        const int x0=int(std::floor(r.x)),y0=int(r.y),w=int(std::ceil(r.right()))-x0,h=int(r.h);
        if(w>0 && h>0 && w*h<=1024){
            struct Key {float x,w,h,radius,width;Rgba top,bottom,border;bool operator==(const Key &) const=default;};
            struct Paint {Rgba color;std::uint16_t fill,edge;};
            struct Cached {Key key;std::vector<Paint> pixels;};
            // Four ways retain colliding paints without increasing capacity.
            struct Bucket {std::array<std::unique_ptr<Cached>,4> ways;unsigned next=0;};
            static thread_local std::array<Bucket,256> cache;
            const Key key{r.x,r.w,r.h,radius,width,top,bottom,border};std::uint32_t hash=2166136261u;
            for(const auto word:{std::bit_cast<std::uint32_t>(r.x),std::bit_cast<std::uint32_t>(r.w),std::bit_cast<std::uint32_t>(r.h),std::bit_cast<std::uint32_t>(radius),std::bit_cast<std::uint32_t>(width),top,bottom,border}){hash=(hash^word)*16777619u;hash^=hash>>16;}
            auto &bucket=cache[hash%cache.size()];std::unique_ptr<Cached> *chosen=nullptr;
            for(auto &way:bucket.ways)if(way && way->key==key){chosen=&way;break;}
            if(!chosen)for(auto &way:bucket.ways)if(!way){chosen=&way;break;}
            if(!chosen)chosen=&bucket.ways[bucket.next++%4];
            auto &slot=*chosen;
            if(!slot || !(slot->key==key)){
                auto next=std::make_unique<Cached>();next->key=key;next->pixels.resize(std::size_t(w)*h);
                for(int row=0;row<h;++row){const float py=y0+row+.5f;const auto color=top==bottom?top:mix(top,bottom,(py-r.y)/r.h);
                    int fillFirst=x0+w,fillLast=x0+w,edgeFirst=x0+w,edgeLast=x0+w;std::uint32_t constantEdge=0;
                    if(py>=r.y+1 && py<=r.bottom()-1){const float d=std::max(r.y+radius-py,py-(r.bottom()-radius));const float inset=d>0?radius-std::sqrt(std::max(0.f,radius*radius-d*d)):0;const int left=int(std::floor(r.x+inset))+1,right=int(std::ceil(r.right()-inset))-1;if(right>left){fillFirst=std::clamp(left,x0,x0+w);fillLast=std::clamp(right,x0,x0+w);}}
                    const float band=std::max(radius,width)+1;
                    if(py<r.y+band || py>r.bottom()-band){const float qy=std::abs(py-r.cy())-(r.h*.5f-radius),half=std::max(0.f,r.w*.5f-radius+std::min(qy,0.f));edgeFirst=std::clamp(int(std::ceil(r.cx()-half))+1,x0,x0+w);edgeLast=std::clamp(int(std::floor(r.cx()+half))-1,edgeFirst,x0+w);const float d=roundDistance(r.cx(),py,r,radius);constantEdge=weight(border,clamp01(.5f-d)-clamp01(.5f-d-width));}
                    else{const int left=int(std::ceil(r.x+width))+1,right=int(std::floor(r.right()-width))-1;if(right>left){edgeFirst=std::clamp(left,x0,x0+w);edgeLast=std::clamp(right,x0,x0+w);}}
                    for(int column=0;column<w;++column){
                        const int x=x0+column;const float d=roundDistance(x+.5f,py,r,radius),coverage=clamp01(.5f-d);
                        auto &paint=next->pixels[std::size_t(row)*w+column];
                        paint={color,std::uint16_t(weight(color,x>=fillFirst && x<fillLast?1.f:coverage)),std::uint16_t(x>=edgeFirst && x<edgeLast?constantEdge:weight(border,coverage-clamp01(.5f-d-width)))};
                        // Full fill or full border removes all dependence on
                        // the destination. Precompose only those pixels using
                        // exactly the original integer blend order. Partial
                        // coverage retains both blends and their rounding.
                        if(paint.edge>=256){paint.color=border;paint.fill=256;paint.edge=0;}
                        else if(paint.fill>=256){paint.color|=0xff000000u;plot(paint.color,border,paint.edge);paint.edge=0;}
                    }
                }
                slot=std::move(next);
            }
            for(int y=b.y0;y<b.y1;y+=rowStep_){auto *row=s_.pixels.data()+std::size_t(y)*s_.width;const auto *paint=slot->pixels.data()+std::size_t(y-y0)*w;for(int x=b.x0;x<b.x1;++x){const auto &v=paint[x-x0];if(v.fill>=256)row[x]=0xff000000u|v.color;else{plot(row[x],v.color,v.fill);plot(row[x],border,v.edge);}}}
            return;
        }
    }
    const bool flat=top==bottom;
    for(int y=b.y0;y<b.y1;y+=rowStep_){
        const float py=y+.5f;const auto color=flat?top:mix(top,bottom,(py-r.y)/r.h);
        auto *row=s_.pixels.data()+std::size_t(y)*s_.width;
        // Preserve the original fill kernel's conservative row-span decisions,
        // including its subpixel corner coverage; a new SDF-only fill is not
        // byte-identical at those corners.
        int fillFirst=b.x1,fillLast=b.x1;
        if(py>=r.y+1 && py<=r.bottom()-1){
            const float d=std::max((r.y+radius)-py,py-(r.bottom()-radius));
            const float inset=d>0?radius-std::sqrt(std::max(0.f,radius*radius-d*d)):0;
            const int left=int(std::floor(r.x+inset))+1,right=int(std::ceil(r.right()-inset))-1;
            if(right>left){fillFirst=std::clamp(left,b.x0,b.x1);fillLast=std::clamp(right,b.x0,b.x1);}
        }
        int edgeFirst=b.x1,edgeLast=b.x1;std::uint32_t constantEdge=0;
        const float band=std::max(radius,width)+1;
        if(py<r.y+band || py>r.bottom()-band){
            const float qy=std::abs(py-r.cy())-(r.h*.5f-radius);
            const float half=std::max(0.f,r.w*.5f-radius+std::min(qy,0.f));
            edgeFirst=std::clamp(int(std::ceil(r.cx()-half))+1,b.x0,b.x1);
            edgeLast=std::clamp(int(std::floor(r.cx()+half))-1,edgeFirst,b.x1);
            const float d=roundDistance(r.cx(),py,r,radius);
            constantEdge=weight(border,clamp01(.5f-d)-clamp01(.5f-d-width));
        }else{
            const int left=int(std::ceil(r.x+width))+1,right=int(std::floor(r.right()-width))-1;
            if(right>left){edgeFirst=std::clamp(left,b.x0,b.x1);edgeLast=std::clamp(right,b.x0,b.x1);}
        }
        const float cutEdgeX=r.x+cut-(py-r.y);
        if (cut>0) {
            // Leave the diagonal and its stroke to the exact coverage loop.
            const int safeSpan=int(std::ceil(cutEdgeX + (width + .5f) * 1.41421356f));
            fillFirst=std::max(fillFirst,std::min(safeSpan,b.x1));
            edgeFirst=std::max(edgeFirst,std::min(safeSpan,b.x1));
        }
        const int first=std::max(fillFirst,edgeFirst),last=std::min(fillLast,edgeLast);
        auto exact=[&](int from,int to){for(int x=from;x<to;++x){
            const float px=x+.5f;
            float d=roundDistance(px,py,r,radius);
            if(cut>0)d=std::max(d,(cutEdgeX-px)*.70710678f);
            const float coverage=clamp01(.5f-d);
            const auto edge=x>=edgeFirst && x<edgeLast?constantEdge:weight(border,coverage-clamp01(.5f-d-width));
            if(edge>=256)row[x]=0xff000000u|border;
            else {plot(row[x],color,weight(color,x>=fillFirst && x<fillLast?1.f:coverage));plot(row[x],border,edge);}
        }};
        if(last<=first)exact(b.x0,b.x1);
        else{
            exact(b.x0,first);
            if(constantEdge>=256)span(row,first,last,border,constantEdge);
            else {span(row,first,last,color,weight(color,1));span(row,first,last,border,constantEdge);}
            exact(last,b.x1);
        }
    }
}
bool Renderer::horizontalStroke(const Vec2 *points,std::size_t count,float scale,float width,Rgba c,const Rect &clip) {
    // A pitch connector follows increasing or decreasing pitch without turning back.
    const bool reverse=points[0].y>points[count-1].y;
    const auto point=[&](std::size_t i) {
        const auto p=points[reverse?count-1-i:i];
        return Vec2{p.x*scale,p.y*scale};
    };
    const float top=point(0).y,bottom=point(count-1).y,half=width*.5f,margin=half+1.f;
    float left=point(0).x,right=left,previous=top;
    for(std::size_t i=1;i<count;++i) {
        const auto p=point(i);
        if(p.y<=previous)return false;
        left=std::min(left,p.x);right=std::max(right,p.x);previous=p.y;
    }
    const auto box=bounds({left-margin,top-1,right-left+2*margin,bottom-top+2},clip);
    std::size_t segment=1;
    auto a=point(0),b=point(1);
    for(int y=box.y0;y<box.y1;y+=rowStep_) {
        const float py=y+.5f;
        const float cap=std::min(py-top,bottom-py)+.5f;
        if(cap<=0)continue;
        while(py>b.y && segment+1<count){a=b;b=point(++segment);}
        const float center=std::lerp(a.x,b.x,std::clamp((py-a.y)/(b.y-a.y),0.f,1.f));
        const int first=std::max(box.x0,int(std::floor(center-margin)));
        const int last=std::min(box.x1,int(std::ceil(center+margin)));
        for(int x=first;x<last;++x)
            blendPixel(x,y,c,std::min(cap,half+.5f-std::abs(x+.5f-center)));
    }
    return true;
}
void Renderer::line(Vec2 a, Vec2 b, float width, Rgba c, const Rect &clip,
                    bool flatStart, bool flatEnd) {
    const float hw = width * .5f, dx = b.x - a.x, dy = b.y - a.y, len2 = dx * dx + dy * dy;
    if(len2 < 1e-6f) {
        if(!flatStart && !flatEnd)disc(a, hw, 0, c, clip);
        return;
    }
    const float m = hw + 1;
    const Rect box{std::min(a.x, b.x) - m, std::min(a.y, b.y) - m, std::abs(dx) + 2 * m, std::abs(dy) + 2 * m};
    const auto bb = bounds(box, clip);
    if(bb.x0 >= bb.x1 || bb.y0 >= bb.y1)return;
    const float len = std::sqrt(len2);
    auto coverage = [&](float px, float py) {
        const float along = ((px - a.x) * dx + (py - a.y) * dy) / len2;
        const float t = std::clamp(along, 0.f, 1.f);
        const float ex = px - (a.x + t * dx), ey = py - (a.y + t * dy);
        float ink = hw + .5f - std::sqrt(ex * ex + ey * ey);
        if(flatStart)ink = std::min(ink, .5f + along * len);
        if(flatEnd)ink = std::min(ink, .5f + (1.f - along) * len);
        return ink;
    };
    if(std::abs(dx) >= std::abs(dy)) {
        const float spread = m * len / std::abs(dx) + 1;
        for(int x = bb.x0; x < bb.x1; ++x) {
            const float px = x + .5f, t = std::clamp((px - a.x) / dx, 0.f, 1.f), yc = a.y + t * dy;
            const int y0 = std::max(bb.y0, int(std::floor(yc - spread))), y1 = std::min(bb.y1, int(std::ceil(yc + spread)));
            for(int y = firstOwnedRow(y0); y < y1; y+=rowStep_)blendPixel(x, y, c, coverage(px, y + .5f));
        }
    } else {
        const float spread = m * len / std::abs(dy) + 1;
        for(int y = bb.y0; y < bb.y1; y+=rowStep_) {
            const float py = y + .5f, t = std::clamp((py - a.y) / dy, 0.f, 1.f), xc = a.x + t * dx;
            const int x0 = std::max(bb.x0, int(std::floor(xc - spread))), x1 = std::min(bb.x1, int(std::ceil(xc + spread)));
            for(int x = x0; x < x1; ++x)blendPixel(x, y, c, coverage(x + .5f, py));
        }
    }
}
void Renderer::disc(Vec2 center, float radius, float width, Rgba c, const Rect &clip) {
    const float m = radius + std::max(width, 0.f) * .5f + 1;
    const Rect box{center.x - m, center.y - m, 2 * m, 2 * m};
    const auto b = bounds(box, clip);
    if(b.x0>=b.x1 || b.y0>=b.y1)return;
    if(optimized_ && radius>0 && radius<=7 && m<=16 && std::isfinite(center.x) && std::isfinite(center.y)){
        // Use the exact same float operations as bounds(). At a pixel boundary
        // ceil(center + m) can be one less than ceil((center - m) + 2*m).
        const int x0=int(std::floor(box.x)),y0=int(std::floor(box.y));
        const int x1=int(std::ceil(box.right())),y1=int(std::ceil(box.bottom()));
        const int w=x1-x0,h=y1-y0;
        if(w>0 && h>0 && w*h<=1024 && b.x0>=x0 && b.y0>=y0 && b.x1<=x1 && b.y1<=y1){
            struct Key {float x,y,radius,width;Rgba color;bool operator==(const Key &) const=default;};
            struct Cached {Key key;std::vector<std::uint16_t> weights;};
            // Four ways retain colliding paints without increasing capacity.
            struct Bucket {std::array<std::unique_ptr<Cached>,4> ways;unsigned next=0;};
            static thread_local std::array<Bucket,128> cache;
            const Key key{center.x,center.y,radius,width,c};std::uint32_t hash=2166136261u;
            for(const auto word:{std::bit_cast<std::uint32_t>(center.x),std::bit_cast<std::uint32_t>(center.y),std::bit_cast<std::uint32_t>(radius),std::bit_cast<std::uint32_t>(width),c}){hash=(hash^word)*16777619u;hash^=hash>>16;}
            auto &bucket=cache[hash%cache.size()];std::unique_ptr<Cached> *chosen=nullptr;
            for(auto &way:bucket.ways)if(way && way->key==key){chosen=&way;break;}
            if(!chosen)for(auto &way:bucket.ways)if(!way){chosen=&way;break;}
            if(!chosen)chosen=&bucket.ways[bucket.next++%4];
            auto &slot=*chosen;if(!slot || !(slot->key==key)){
                auto next=std::make_unique<Cached>();next->key=key;next->weights.resize(std::size_t(w)*h);
                for(int y=0;y<h;++y)for(int x=0;x<w;++x){const float d=std::hypot(x0+x+.5f-center.x,y0+y+.5f-center.y);next->weights[std::size_t(y)*w+x]=std::uint16_t(weight(c,width<=0?radius+.5f-d:width*.5f+.5f-std::abs(d-radius)));}slot=std::move(next);
            }
            for(int y=b.y0;y<b.y1;y+=rowStep_){auto *row=s_.pixels.data()+std::size_t(y)*s_.width;const auto *weights=slot->weights.data()+std::size_t(y-y0)*w;for(int x=b.x0;x<b.x1;++x)plot(row[x],c,weights[x-x0]);}return;
        }
    }
    if(optimized_ && width<=0 && radius>1.5f){
        const double inner=double(radius)-.5;const auto solid=weight(c,1);
        for(int y=b.y0;y<b.y1;y+=rowStep_){
            auto *row=s_.pixels.data()+std::size_t(y)*s_.width;const double dy=(y+.5f)-center.y;
            int first=b.x1,last=b.x1;
            if(std::abs(dy)<inner){
                const double half=std::sqrt(inner*inner-dy*dy);
                // Retain a full pixel of margin: only definitely fully covered
                // pixels enter the span, with the old hypot kernel at the rim.
                first=std::clamp(int(std::ceil(center.x-half))+1,b.x0,b.x1);
                last=std::clamp(int(std::floor(center.x+half))-1,first,b.x1);
            }
            auto rim=[&](int from,int to){for(int x=from;x<to;++x){const float d=std::hypot(x+.5f-center.x,y+.5f-center.y);plot(row[x],c,weight(c,radius+.5f-d));}};
            rim(b.x0,first);span(row,first,last,c,solid);rim(last,b.x1);
        }
        return;
    }
    for(int y = b.y0; y < b.y1; y+=rowStep_)
        for(int x = b.x0; x < b.x1; ++x) {
            const float d = std::hypot(x + .5f - center.x, y + .5f - center.y);
            blendPixel(x, y, c, width <= 0 ? radius + .5f - d : width * .5f + .5f - std::abs(d - radius));
        }
}
void Renderer::arc(Vec2 center, float radius, float from, float to, float width, Rgba c, const Rect &clip) {
    const float m = radius + width * .5f + 1, hw = width * .5f;
    const auto b = bounds({center.x - m, center.y - m, 2 * m, 2 * m}, clip);
    const float sweep = std::min(to - from, 2 * pi);
    const Vec2 p0{center.x + radius * std::cos(from), center.y + radius * std::sin(from)};
    const Vec2 p1{center.x + radius * std::cos(from + sweep), center.y + radius * std::sin(from + sweep)};
    for(int y = b.y0; y < b.y1; y+=rowStep_)
        for(int x = b.x0; x < b.x1; ++x) {
            const float px = x + .5f - center.x, py = y + .5f - center.y;
            float rel = std::atan2(py, px) - from;
            rel -= 2 * pi * std::floor(rel / (2 * pi));
            float d;
            if(rel <= sweep)d = std::abs(std::hypot(px, py) - radius);
            else d = std::min(std::hypot(x + .5f - p0.x, y + .5f - p0.y), std::hypot(x + .5f - p1.x, y + .5f - p1.y));
            blendPixel(x, y, c, hw + .5f - d);
        }
}
void Renderer::triangle(Vec2 a, Vec2 b, Vec2 c, Rgba color, const Rect &clip) {
    const float area = (b.x - a.x) * (c.y - a.y) - (b.y - a.y) * (c.x - a.x);
    if(std::abs(area) < 1e-4f)return;
    if(area < 0)std::swap(b, c);
    struct Edge {float nx, ny, d;};
    auto edge = [](Vec2 p, Vec2 q) {
        const float ex = q.x - p.x, ey = q.y - p.y, len = std::sqrt(ex * ex + ey * ey);
        Edge e{-ey / len, ex / len, 0};e.d = -(e.nx * p.x + e.ny * p.y);return e;
    };
    const Edge e0 = edge(a, b), e1 = edge(b, c), e2 = edge(c, a);
    const Rect box{std::min({a.x, b.x, c.x}) - 1, std::min({a.y, b.y, c.y}) - 1, 0, 0};
    const Rect full{box.x, box.y, std::max({a.x, b.x, c.x}) + 1 - box.x, std::max({a.y, b.y, c.y}) + 1 - box.y};
    const auto bb = bounds(full, clip);
    for(int y = bb.y0; y < bb.y1; y+=rowStep_)
        for(int x = bb.x0; x < bb.x1; ++x) {
            const float px = x + .5f, py = y + .5f;
            const float d = std::min({e0.nx * px + e0.ny * py + e0.d, e1.nx * px + e1.ny * py + e1.d, e2.nx * px + e2.ny * py + e2.d});
            if(d > -.5f)blendPixel(x, y, color, d + .5f);
        }
}
void Renderer::paintGlyph(const Font &font,const Glyph &g,int gx,int gy,Rgba c,const Box &b){
    const auto *bits=font.bitmap(g);
    const int x0=std::max(gx,b.x0),x1=std::min(gx+int(g.w),b.x1);
    const int y0=std::max(gy,b.y0),y1=std::min(gy+int(g.h),b.y1);
    for(int y=firstOwnedRow(y0);y<y1;y+=rowStep_){
        auto *row=s_.pixels.data()+std::size_t(y)*s_.width;
        const auto *src=bits+std::size_t(y-gy)*g.w;
        for(int px=x0;px<x1;++px)if(const auto v=src[px-gx])plot(row[px],c,coverageWeight(v,c));
    }
}
void Renderer::textLayout(const Font &font,const PreparedText &layout,std::size_t command,Rgba color,const Rect &clip){
    const auto b=bounds({-1e9f,-1e9f,2e9f,2e9f},clip);
    if(b.x0>=b.x1 || b.y0>=b.y1)return;
    const auto &run=layout.runs.at(command);
    if(run.first>layout.glyphs.size() || run.count>layout.glyphs.size()-run.first)throw std::runtime_error("Invalid prepared text run");
    for(std::size_t i=0;i<run.count;++i){const auto &placed=layout.glyphs[run.first+i];paintGlyph(font,placed.glyph,placed.x,placed.y,color,b);}
}
void Renderer::text(Font &font, float x, float baseline, std::string_view s, Rgba c, int size, float maxWidth, const Rect &clip) {
    const auto b = bounds({-1e9f, -1e9f, 2e9f, 2e9f}, clip);
    if(b.x0>=b.x1 || b.y0>=b.y1)return;
    const auto minimumBearing=font.minimumRasterBearing(size);
    float pen = x;
    const float limit = maxWidth >= 0 ? x + maxWidth : 1e9f;
    const int by = int(std::lround(baseline));
    for(std::size_t i = 0; i < s.size();) {
        // A glyph can overhang left of its pen. Use the font-wide outline
        // bound, not the current glyph or an assumed positive bearing. Once
        // even that bound is past the clip, nonnegative advances make every
        // following glyph invisible. Keep the unoptimized painter as oracle.
        if(optimized_ && std::floor(pen)+minimumBearing>=b.x1)break;
        const auto cp = decodeUtf8(s, i);
        if(cp == '\n')break;
        const float floorPen = std::floor(pen);
        const int sub = int((pen - floorPen) * 4) & 3;
        const auto *prepared=readOnlyGlyphs_?font.cachedGlyph(cp,size,sub):&font.glyph(cp,size,sub);
        if(!prepared)throw std::runtime_error("Raster glyph was not prepared");
        const auto &g = *prepared;
        if(pen + g.advance > limit + .5f)break;
        const int gx = int(floorPen) + g.x0, gy = by + g.y0;
        paintGlyph(font,g,gx,gy,c,b);
        pen += g.advance;
    }
}
void Renderer::mask(Rect r, const std::uint8_t *cov, int w, int h, Rgba c, const Rect &clip) {
    const auto b = bounds(r, clip);
    for(int y = b.y0; y < b.y1; y+=rowStep_) {
        const int sy = std::clamp(int((y + .5f - r.y) * h / r.h), 0, h - 1);
        auto *row = s_.pixels.data() + std::size_t(y) * s_.width;
        for(int x = b.x0; x < b.x1; ++x) {
            const int sx = std::clamp(int((x + .5f - r.x) * w / r.w), 0, w - 1);
            const auto v = cov[std::size_t(sy) * w + sx];
            if(v)plot(row[x], c, coverageWeight(v, c));
        }
    }
}
void Renderer::image(Rect r, const std::uint32_t *px, int w, int h, const Rect &clip, float opacity) {
    const auto b = bounds(r, clip);
    for(int y = b.y0; y < b.y1; y+=rowStep_) {
        const int sy = std::clamp(int((y + .5f - r.y) * h / r.h), 0, h - 1);
        auto *row = s_.pixels.data() + std::size_t(y) * s_.width;
        for(int x = b.x0; x < b.x1; ++x) {
            const int sx = std::clamp(int((x + .5f - r.x) * w / r.w), 0, w - 1);
            const auto v = px[std::size_t(sy) * w + sx];
            plot(row[x], v & 0xffffffu, weight(v, opacity));
        }
    }
}
namespace {
struct BlurSum {
    int r = 0, g = 0, b = 0;
    void add(Rgba c) {r += red(c);g += green(c);b += blue(c);}
    void subtract(Rgba c) {r -= red(c);g -= green(c);b -= blue(c);}
    Rgba average(int count) const {return rgba(r / count, g / count, b / count);}
};

void blurPass(const std::vector<Rgba> &input, std::vector<Rgba> &output, int lines, int length,
              std::size_t lineStep, std::size_t pixelStep, int radius) {
    for (int line = 0; line < lines; ++line) {
        const auto offset = std::size_t(line) * lineStep;
        const auto sample = [&](int p) {
            return input[offset + std::size_t(std::clamp(p, 0, length - 1)) * pixelStep];
        };
        BlurSum sum;
        for (int p = -radius; p <= radius; ++p) sum.add(sample(p));
        for (int p = 0; p < length; ++p) {
            output[offset + std::size_t(p) * pixelStep] = sum.average(radius * 2 + 1);
            sum.subtract(sample(p - radius));
            sum.add(sample(p + radius + 1));
        }
    }
}
}

void Renderer::blurBackdrop(const BackdropBlur &effect, float scale) {
    if (!effect || !std::isfinite(scale) || scale <= 0 || s_.width <= 0 || s_.height <= 0) return;
    const Rect surface{0, 0, float(s_.width), float(s_.height)};
    const auto &r = effect.area;
    const Rect area{r.x * scale, r.y * scale, r.w * scale, r.h * scale};
    const auto clipped = area.intersect(surface);
    if (clipped.empty()) return;
    const auto b = bounds(clipped, surface);
    const int step = int(std::round(std::clamp(3.f * scale, 3.f, 8.f)));
    const int radius = int(std::round(std::clamp(effect.radius * scale / step, 1.f, 20.f)));
    const int padding = step * (radius * 2 + 1);
    const int originX = std::max(0, b.x0 - padding);
    const int originY = std::max(0, b.y0 - padding);
    const int width = (b.x1 + std::min(s_.width - b.x1, padding) - originX) / step + 2;
    const int height = (b.y1 + std::min(s_.height - b.y1, padding) - originY) / step + 2;
    blurPixels_.resize(std::size_t(width) * height);
    blurScratch_.resize(blurPixels_.size());
    // Read all source pixels before writing any glass pixels. Downsampling
    // and the separable blur keep the sampling work local to the panel.
    for (int y = 0; y < height; ++y) {
        const int py = originY + y * step;
        const auto *upper = s_.pixels.data() + std::size_t(std::clamp(py - 1, 0, s_.height - 1)) * s_.width;
        const auto *lower = s_.pixels.data() + std::size_t(std::clamp(py + 1, 0, s_.height - 1)) * s_.width;
        for (int x = 0; x < width; ++x) {
            const int px = originX + x * step;
            const int left = std::clamp(px - 1, 0, s_.width - 1);
            const int right = std::clamp(px + 1, 0, s_.width - 1);
            blurPixels_[std::size_t(y) * width + x] =
                blend(blend(upper[left], upper[right], 128), blend(lower[left], lower[right], 128), 128);
        }
    }
    for (int pass = 0; pass < 2; ++pass) {
        blurPass(blurPixels_, blurScratch_, height, width, std::size_t(width), 1, radius);
        blurPass(blurScratch_, blurPixels_, width, height, 1, std::size_t(width), radius);
    }

    std::array<unsigned, 8> weights{};
    for (int i = 0; i < step; ++i) weights[i] = unsigned(i * 256 / step);
    for (int y = b.y0; y < b.y1; ++y) {
        const int relativeY = y - originY;
        const auto *upper = blurPixels_.data() + std::size_t(relativeY / step) * width;
        const auto *lower = upper + width;
        const auto fy = weights[relativeY % step];
        auto *row = s_.pixels.data() + std::size_t(y) * s_.width;
        int sx = (b.x0 - originX) / step;
        int phase = (b.x0 - originX) % step;
        for (int x = b.x0; x < b.x1; ++x) {
            const auto fx = weights[phase];
            row[x] = blend(blend(upper[sx], upper[sx + 1], fx), blend(lower[sx], lower[sx + 1], fx), fy);
            if (++phase == step) {phase = 0;++sx;}
        }
    }
}

bool canFuseRoundCommands(const DrawCmd &fill,const DrawCmd &edge){
    return (fill.type==DrawCmd::RoundGradient || fill.type==DrawCmd::RoundFill) && edge.type==DrawCmd::RoundStroke &&
        edge.rect==fill.rect && edge.clip==fill.clip && edge.p0==fill.p0 && edge.p2==fill.p2;
}
DrawCmd scaleDrawCommand(DrawCmd cmd,float scale){
    cmd.rect={cmd.rect.x*scale,cmd.rect.y*scale,cmd.rect.w*scale,cmd.rect.h*scale};
    cmd.clip={cmd.clip.x*scale,cmd.clip.y*scale,cmd.clip.w*scale,cmd.clip.h*scale};
    switch(cmd.type){
    case DrawCmd::RoundFill: case DrawCmd::RoundGradient: cmd.p0*=scale;cmd.p2*=scale;break;
    case DrawCmd::RoundStroke: cmd.p0*=scale;cmd.p1*=scale;cmd.p2*=scale;break;
    case DrawCmd::Line: cmd.p0*=scale;cmd.p1*=scale;cmd.p2*=scale;cmd.p3*=scale;cmd.p4*=scale;break;
    case DrawCmd::Polyline: cmd.p4*=scale;break;
    case DrawCmd::Circle: case DrawCmd::Ring: case DrawCmd::Arc: cmd.p0*=scale;cmd.p1*=scale;cmd.p2*=scale;cmd.p4*=scale;break;
    case DrawCmd::Text:
        cmd.p0*=scale;cmd.p1*=scale;if(cmd.p2>=0)cmd.p2*=scale;
        cmd.fontSize=std::uint16_t(std::clamp(std::round(cmd.fontSize*scale),1.f,4095.f));break;
    default:break;
    }
    return cmd;
}
void Renderer::render(const DrawList &list, float scale,const PreparedText *layout,const PreparedGeometry *geometry) {
    if(!std::isfinite(scale) || scale <= 0) return;
    if (rowStep_ == 1 && list.backdrop()) blurBackdrop(list.backdrop(), scale);
    const bool prepared=geometry && geometry->scale==scale && geometry->commands.size()==list.commands().size() && geometry->points.size()==list.points().size();
    auto point = [scale,prepared](Vec2 p) {return prepared?p:Vec2{p.x*scale,p.y*scale};};
    auto rect = [scale](Rect r) {return Rect{r.x*scale,r.y*scale,r.w*scale,r.h*scale};};
    const auto &text = list.textData();
    const auto &points = prepared?geometry->points:list.points();
    const auto &commands=list.commands();
    for(std::size_t index=0;index<commands.size();++index) {
        auto cmd=prepared?geometry->commands[index].draw:commands[index];
        if(optimized_ && index+1<commands.size()){
            const auto &edge=prepared?geometry->commands[index+1].draw:commands[index+1];
            if(prepared?geometry->commands[index].fuseNext:canFuseRoundCommands(cmd,edge)){
                if(prepared)fillStrokeRound(cmd.rect,cmd.p0,edge.p1,cmd.c0,cmd.type==DrawCmd::RoundFill?cmd.c0:cmd.c1,edge.c0,cmd.clip,cmd.p2);
                else fillStrokeRound(rect(cmd.rect),cmd.p0*scale,edge.p1*scale,cmd.c0,cmd.type==DrawCmd::RoundFill?cmd.c0:cmd.c1,edge.c0,rect(cmd.clip),cmd.p2*scale);
                ++index;continue;
            }
        }
        if(!prepared)cmd=scaleDrawCommand(cmd,scale);
        switch(cmd.type) {
        case DrawCmd::Fill: fillGradient(cmd.rect, cmd.c0, cmd.c0, cmd.clip);break;
        case DrawCmd::Gradient: fillGradient(cmd.rect, cmd.c0, cmd.c1, cmd.clip);break;
        case DrawCmd::RoundFill: fillRound(cmd.rect, cmd.p0, cmd.c0, cmd.c0, cmd.clip);break;
        case DrawCmd::RoundGradient:
            if (cmd.p2>0) fillStrokeRound(cmd.rect,cmd.p0,0,cmd.c0,cmd.c1,0,cmd.clip,cmd.p2);
            else fillRound(cmd.rect,cmd.p0,cmd.c0,cmd.c1,cmd.clip);
            break;
        case DrawCmd::RoundStroke:
            if (cmd.p2>0) fillStrokeRound(cmd.rect,cmd.p0,cmd.p1,0,0,cmd.c0,cmd.clip,cmd.p2);
            else strokeRound(cmd.rect,cmd.p0,cmd.p1,cmd.c0,cmd.clip);
            break;
        case DrawCmd::Line: {
            const Vec2 ends[]{{cmd.p0,cmd.p1},{cmd.p2,cmd.p3}};
            if(cmd.p5==float(LineCap::Horizontal) && horizontalStroke(ends,2,1,cmd.p4,cmd.c0,cmd.clip))break;
            line(ends[0],ends[1],cmd.p4,cmd.c0,cmd.clip,cmd.p5!=0,cmd.p5!=0);
            break;
        }
        case DrawCmd::Polyline:
            if(cmd.p5==float(LineCap::Horizontal) &&
               horizontalStroke(points.data()+cmd.offset,cmd.count,prepared?1.f:scale,cmd.p4,cmd.c0,cmd.clip))break;
            for(std::uint32_t i = 1; i < cmd.count; ++i)
                line(point(points[cmd.offset + i - 1]), point(points[cmd.offset + i]), cmd.p4, cmd.c0, cmd.clip,
                    cmd.p5!=0 && i==1, cmd.p5!=0 && i+1==cmd.count);
            break;
        case DrawCmd::Circle: disc({cmd.p0, cmd.p1}, cmd.p2, 0, cmd.c0, cmd.clip);break;
        case DrawCmd::Ring: disc({cmd.p0, cmd.p1}, cmd.p2, cmd.p4, cmd.c0, cmd.clip);break;
        case DrawCmd::Arc: arc({cmd.p0, cmd.p1}, cmd.p2, cmd.p3, cmd.p5, cmd.p4, cmd.c0, cmd.clip);break;
        case DrawCmd::Triangle: triangle(point(points[cmd.offset]), point(points[cmd.offset + 1]), point(points[cmd.offset + 2]), cmd.c0, cmd.clip);break;
        case DrawCmd::Text:
            if(list.font){
                if(layout)textLayout(*list.font,*layout,index,cmd.c0,cmd.clip);
                else this->text(*list.font, cmd.p0, cmd.p1, std::string_view(text).substr(cmd.offset, cmd.count), cmd.c0, cmd.fontSize, cmd.p2, cmd.clip);
            }
            break;
        case DrawCmd::Mask: mask(cmd.rect, list.bytes().data() + cmd.offset, int(cmd.p0), int(cmd.p1), cmd.c0, cmd.clip);break;
        case DrawCmd::Image: image(cmd.rect, list.pixels().data() + cmd.offset, int(cmd.p0), int(cmd.p1), cmd.clip);break;
        case DrawCmd::TextureImage: {
            const auto &texture = list.textureAt(cmd.offset);
            image(cmd.rect, texture.pixels.data(), texture.width, texture.height, cmd.clip, cmd.p2);
            break;
        }
        }
    }
}
} // namespace cw::gui
