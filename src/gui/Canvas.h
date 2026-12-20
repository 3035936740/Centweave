// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
// Software 2D rendering for the Centweave interface. Drawing calls are recorded
// into DrawLists so popups and floating windows can be composited in z-order
// independent of call order; Renderer rasterizes them into a 32-bit surface.
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <vector>
namespace cw::gui {
using Rgba = std::uint32_t; // 0xAARRGGBB, straight alpha
constexpr Rgba rgba(int r, int g, int b, int a = 255) {
    return (Rgba(a & 255) << 24) | (Rgba(r & 255) << 16) | (Rgba(g & 255) << 8) | Rgba(b & 255);
}
constexpr int red(Rgba c) {return int(c >> 16 & 255);}
constexpr int green(Rgba c) {return int(c >> 8 & 255);}
constexpr int blue(Rgba c) {return int(c & 255);}
constexpr int alpha(Rgba c) {return int(c >> 24);}
Rgba withAlpha(Rgba c, float a);
Rgba mix(Rgba a, Rgba b, float t);
Rgba lighten(Rgba c, float amount);
Rgba darken(Rgba c, float amount);
Rgba hsv(float hue, float saturation, float value, int a = 255);

struct Vec2 {
    float x = 0, y = 0;
};
struct Rect {
    float x = 0, y = 0, w = 0, h = 0;
    float right() const {return x + w;}
    float bottom() const {return y + h;}
    float cx() const {return x + w * .5f;}
    float cy() const {return y + h * .5f;}
    bool contains(float px, float py) const {return px >= x && py >= y && px < x + w && py < y + h;}
    bool contains(Vec2 p) const {return contains(p.x, p.y);}
    bool empty() const {return w <= 0 || h <= 0;}
    Rect shrink(float d) const {return {x + d, y + d, w - 2 * d, h - 2 * d};}
    Rect shrink(float dx, float dy) const {return {x + dx, y + dy, w - 2 * dx, h - 2 * dy};}
    Rect grow(float d) const {return shrink(-d);}
    Rect intersect(const Rect &o) const;
    bool overlaps(const Rect &o) const {return x < o.right() && o.x < right() && y < o.bottom() && o.y < bottom();}
    Rect takeLeft(float a) const {return {x, y, std::min(a, w), h};}
    Rect takeRight(float a) const {return {right() - std::min(a, w), y, std::min(a, w), h};}
    Rect takeTop(float a) const {return {x, y, w, std::min(a, h)};}
    Rect takeBottom(float a) const {return {x, bottom() - std::min(a, h), w, std::min(a, h)};}
    Rect cutLeft(float a) const {return {x + a, y, std::max(0.f, w - a), h};}
    Rect cutRight(float a) const {return {x, y, std::max(0.f, w - a), h};}
    Rect cutTop(float a) const {return {x, y + a, w, std::max(0.f, h - a)};}
    Rect cutBottom(float a) const {return {x, y, w, std::max(0.f, h - a)};}
    Rect centered(float cw, float ch) const {return {std::floor(cx() - cw * .5f), std::floor(cy() - ch * .5f), cw, ch};}
    bool operator==(const Rect &) const = default;
};
enum class Align : std::uint8_t {Left, Center, Right};

class Font;
struct Glyph;
struct PreparedText;
struct PreparedGeometry;
struct Texture {
    Texture(int width, int height, std::vector<std::uint32_t> pixels);
    int width, height;
    std::vector<std::uint32_t> pixels;
    std::uint64_t fingerprint;
};
struct DrawCmd {
    enum Type : std::uint8_t {Fill, Gradient, RoundFill, RoundGradient, RoundStroke, Line, Polyline, Circle, Ring, Arc, Triangle, Text, Mask, Image, TextureImage};
    Type type = Fill;
    std::uint8_t align = 0;
    std::uint16_t fontSize = 12;
    Rect clip, rect;
    float p0 = 0, p1 = 0, p2 = 0, p3 = 0, p4 = 0, p5 = 0;
    Rgba c0 = 0, c1 = 0;
    std::uint32_t offset = 0, count = 0; // text bytes, polyline points or mask pixels
};
DrawCmd scaleDrawCommand(DrawCmd,float);
bool canFuseRoundCommands(const DrawCmd &,const DrawCmd &);
enum class LineCap { Round, Flat, Horizontal };
struct BackdropBlur {
    Rect area;
    float radius = 0;
    explicit operator bool() const {return radius > 0 && !area.empty();}
};

// Commands for one compositing layer.
class DrawList {
  public:
    void clear();
    bool empty() const {return cmds_.empty();}
    void pushClip(Rect r);
    void popClip();
    Rect clip() const {return clips_.empty() ? Rect{-1e9f, -1e9f, 2e9f, 2e9f} : clips_.back();}
    bool visible(const Rect &r) const {return clip().overlaps(r);}

    void fill(Rect r, Rgba c);
    void gradient(Rect r, Rgba top, Rgba bottom);
    void roundFill(Rect r, float radius, Rgba c);
    void roundGradient(Rect r, float radius, Rgba top, Rgba bottom, float upperLeftCut = 0);
    void roundStroke(Rect r, float radius, Rgba c, float width = 1, float upperLeftCut = 0);
    void stroke(Rect r, Rgba c, float width = 1); // crisp, inside the rect
    void hline(float x0, float x1, float y, Rgba c, float width = 1);
    void vline(float x, float y0, float y1, Rgba c, float width = 1);
    void line(Vec2 a, Vec2 b, Rgba c, float width = 1, LineCap cap = LineCap::Round);
    void polyline(const Vec2 *points, std::size_t n, Rgba c, float width = 1, LineCap cap = LineCap::Round);
    void circle(Vec2 center, float radius, Rgba c);
    void ring(Vec2 center, float radius, Rgba c, float width = 1);
    void arc(Vec2 center, float radius, float from, float to, Rgba c, float width = 1);
    void triangle(Vec2 a, Vec2 b, Vec2 c, Rgba color);
    // Text is anchored at the top of the line box; height is Font::lineHeight(size).
    void text(Font &font, float x, float y, std::string_view utf8, Rgba c, int size, float maxWidth = -1);
    void textIn(Font &font, Rect r, std::string_view utf8, Rgba c, int size, Align align = Align::Left);
    // 8-bit coverage mask (row-major, width*height) tinted with c.
    void mask(Rect r, const std::uint8_t *coverage, int width, int height, Rgba c);
    // Opaque 32-bit pixels (0xAARRGGBB) scaled with nearest sampling.
    void image(Rect r, const std::uint32_t *pixels, int width, int height);
    void blurBehind(Rect r, float radius) {backdrop_ = {r.intersect(clip()), radius};}
    const BackdropBlur &backdrop() const {return backdrop_;}
    void texture(Rect r, const std::shared_ptr<const Texture> &, float opacity = 1);
    const Texture &textureAt(std::size_t index) const {return *textures_[index];}

    const std::vector<DrawCmd> &commands() const {return cmds_;}
    const std::string &textData() const {return text_;}
    const std::vector<Vec2> &points() const {return points_;}
    const std::vector<std::uint8_t> &bytes() const {return bytes_;}
    const std::vector<std::uint32_t> &pixels() const {return pixels_;}
    std::uint64_t hash() const;
    Rect bounds() const {return bounds_;}
    std::size_t mark() const {return cmds_.size();}
    // Insert the commands from 'first' to the end before 'at', retaining order.
    void moveTailBefore(std::size_t first, std::size_t at);
    void insertAt(std::size_t mark, const DrawCmd &cmd);
    Font *font = nullptr;

  private:
    DrawCmd base(DrawCmd::Type type, Rect r) const;
    void push(const DrawCmd &cmd);
    std::vector<DrawCmd> cmds_;
    std::vector<Rect> clips_;
    std::string text_;
    std::vector<Vec2> points_;
    std::vector<std::uint8_t> bytes_;
    std::vector<std::uint32_t> pixels_;
    std::vector<std::shared_ptr<const Texture>> textures_;
    Rect bounds_{};
    BackdropBlur backdrop_;
};

struct Surface {
    int width = 0, height = 0;
    std::vector<std::uint32_t> pixels;
    void resize(int w, int h) {
        width = w;height = h;pixels.assign(std::size_t(std::max(0, w)) * std::max(0, h), 0xff000000u);
    }
};
class Renderer {
  public:
    // false retains the original kernels for pixel and paired timing checks.
    explicit Renderer(Surface &surface, bool optimized = true,int firstRow=0,int lastRow=2147483647,bool readOnlyGlyphs=false,int rowStep=1)
        : s_(surface), optimized_(optimized), firstRow_(firstRow), lastRow_(lastRow), readOnlyGlyphs_(readOnlyGlyphs), rowStep_(std::max(1,rowStep)) {}
    void clear(Rgba c);
    void render(const DrawList &list, float scale = 1,const PreparedText *layout=nullptr,const PreparedGeometry *geometry=nullptr);
    void blurBackdrop(const BackdropBlur &, float scale);
    // Direct primitives; coordinates in pixels, clip in surface space.
    void fillRect(Rect r, Rgba c, const Rect &clip);
    void fillGradient(Rect r, Rgba top, Rgba bottom, const Rect &clip);
    void fillRound(Rect r, float radius, Rgba top, Rgba bottom, const Rect &clip);
    void strokeRound(Rect r, float radius, float width, Rgba c, const Rect &clip);
    void line(Vec2 a, Vec2 b, float width, Rgba c, const Rect &clip,
              bool flatStart, bool flatEnd);
    bool horizontalStroke(const Vec2 *points, std::size_t count, float scale, float width, Rgba c, const Rect &clip);
    void disc(Vec2 center, float radius, float width, Rgba c, const Rect &clip); // width<=0 fills
    void arc(Vec2 center, float radius, float from, float to, float width, Rgba c, const Rect &clip);
    void triangle(Vec2 a, Vec2 b, Vec2 c, Rgba color, const Rect &clip);
    void text(Font &font, float x, float y, std::string_view utf8, Rgba c, int size, float maxWidth, const Rect &clip);
    void mask(Rect r, const std::uint8_t *coverage, int w, int h, Rgba c, const Rect &clip);
    void image(Rect r, const std::uint32_t *pixels, int w, int h, const Rect &clip, float opacity = 1);

  private:
    struct Box {int x0, y0, x1, y1;};
    void paintGlyph(const Font &,const Glyph &,int x,int y,Rgba,const Box &);
    void textLayout(const Font &,const PreparedText &,std::size_t command,Rgba,const Rect &);
    Box bounds(const Rect &r, const Rect &clip) const;
    void blendPixel(int x, int y, Rgba c, float coverage);
    void fillStrokeRound(Rect r, float radius, float width, Rgba top, Rgba bottom, Rgba border,
                         const Rect &clip, float upperLeftCut);
    Surface &s_;
    bool optimized_;
    int firstRow_,lastRow_;
    bool readOnlyGlyphs_;
    int rowStep_;
    std::vector<Rgba> blurPixels_, blurScratch_;
    int firstOwnedRow(int y) const {const int offset=(y-firstRow_)%rowStep_;return offset?y+rowStep_-offset:y;}
};
// Decodes one UTF-8 code point and advances `i`; invalid bytes yield U+FFFD.
std::uint32_t decodeUtf8(std::string_view text, std::size_t &i);
void appendUtf8(std::string &out, std::uint32_t codepoint);
} // namespace cw::gui
