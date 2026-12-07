// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "gui/Icons.h"
#include <array>
#include <cmath>
#include <numbers>
namespace cw::gui {
namespace {
constexpr float pi = std::numbers::pi_v<float>;
struct Pen {
    DrawList &dl;
    Rect box;
    Rgba c;
    float s;
    Vec2 p(float x, float y) const {return {box.x + x * s, box.y + y * s};}
    void line(float x0, float y0, float x1, float y1, float w = 1.5f) const {dl.line(p(x0, y0), p(x1, y1), c, w * s);}
    void tri(float x0, float y0, float x1, float y1, float x2, float y2) const {dl.triangle(p(x0, y0), p(x1, y1), p(x2, y2), c);}
    void rect(float x, float y, float w, float h) const {dl.fill({box.x + x * s, box.y + y * s, w * s, h * s}, c);}
    void round(float x, float y, float w, float h, float r) const {dl.roundFill({box.x + x * s, box.y + y * s, w * s, h * s}, r * s, c);}
    void frame(float x, float y, float w, float h, float r, float width = 1.3f) const {dl.roundStroke({box.x + x * s, box.y + y * s, w * s, h * s}, r * s, c, width * s);}
    void disc(float x, float y, float r) const {dl.circle(p(x, y), r * s, c);}
    void ring(float x, float y, float r, float w = 1.4f) const {dl.ring(p(x, y), r * s, c, w * s);}
    void arc(float x, float y, float r, float from, float to, float w = 1.5f) const {dl.arc(p(x, y), r * s, from, to, c, w * s);}
    void poly(std::initializer_list<Vec2> points, float w = 1.5f) const {
        Vec2 buffer[32];std::size_t n = 0;
        for(auto q : points)if(n < 32)buffer[n++] = p(q.x, q.y);
        dl.polyline(buffer, n, c, w * s);
    }
};
} // namespace
void drawIcon(DrawList &dl, Icon icon, Rect box, Rgba color) {
    const float side = std::min(box.w, box.h);
    const Rect square{std::round(box.cx() - side * .5f), std::round(box.cy() - side * .5f), side, side};
    const Pen g{dl, square, color, side / 16.f};
    switch(icon) {
    case Icon::None: break;
    case Icon::Play: g.tri(4, 2.5f, 13.5f, 8, 4, 13.5f);break;
    case Icon::AutoScroll:
        g.line(2.5f, 8, 12, 8, 1.6f);g.poly({{9, 4}, {13, 8}, {9, 12}}, 1.6f);break;
    case Icon::Pause: g.round(3.5f, 2.5f, 3.2f, 11, .6f);g.round(9.3f, 2.5f, 3.2f, 11, .6f);break;
    case Icon::Stop: g.round(3, 3, 10, 10, 1);break;
    case Icon::Record: g.disc(8, 8, 5.2f);break;
    case Icon::Loop:
        g.arc(8, 8, 5, pi * .15f, pi * 1.05f);g.arc(8, 8, 5, pi * 1.15f, pi * 2.05f);
        g.tri(12.6f, 3.2f, 13.9f, 7.4f, 9.8f, 6.6f);g.tri(3.4f, 12.8f, 2.1f, 8.6f, 6.2f, 9.4f);break;
    case Icon::Metronome:
        g.poly({{4, 14}, {6.2f, 2}, {9.8f, 2}, {12, 14}, {4, 14}}, 1.4f);g.line(8, 11, 12.5f, 4, 1.4f);g.disc(11.5f, 5.5f, 1.2f);break;
    case Icon::CountIn:
        g.ring(8, 8, 5.5f);g.line(8, 4.5f, 8, 8.5f);g.line(8, 8.5f, 10.5f, 10);break;
    case Icon::Playlist:
        g.rect(2, 3, 12, 1.6f);g.rect(2, 7.2f, 12, 1.6f);g.rect(2, 11.4f, 12, 1.6f);
        g.round(4, 2.2f, 4, 3.2f, .6f);g.round(8, 6.4f, 5, 3.2f, .6f);g.round(3, 10.6f, 3.5f, 3.2f, .6f);break;
    case Icon::PianoRoll:
        g.frame(2, 2.5f, 12, 11, 1);g.rect(4, 2.5f, 1.2f, 6.5f);g.rect(7.4f, 2.5f, 1.2f, 6.5f);g.rect(10.8f, 2.5f, 1.2f, 6.5f);
        g.line(4.6f, 9, 4.6f, 13.5f, 1);g.line(8, 9, 8, 13.5f, 1);g.line(11.4f, 9, 11.4f, 13.5f, 1);break;
    case Icon::ChannelRack:
        for(int r = 0; r < 3; ++r) {g.disc(3, 3.5f + r * 4.5f, 1.2f);for(int k = 0; k < 4; ++k)g.round(5.5f + k * 2.4f, 2.5f + r * 4.5f, 1.8f, 2.2f, .4f);}
        break;
    case Icon::Mixer:
        for(int k = 0; k < 3; ++k) {const float x = 3.5f + k * 4.5f;g.line(x, 2, x, 14, 1.2f);g.round(x - 1.8f, k == 1 ? 4 : k == 0 ? 8 : 6, 3.6f, 2.4f, .5f);}
        break;
    case Icon::Browser:
        g.round(2, 3, 5, 2, .5f);g.frame(2, 4.5f, 12, 9, 1);g.line(4.5f, 8, 11.5f, 8, 1.2f);g.line(4.5f, 10.8f, 9.5f, 10.8f, 1.2f);break;
    case Icon::Plugin:
        g.frame(3, 5, 10, 8, 1.2f);g.line(6, 2, 6, 5);g.line(10, 2, 10, 5);g.line(8, 13, 8, 15);break;
    case Icon::Pencil:
        g.line(3.5f, 12.5f, 11.5f, 4.5f, 2.6f);g.tri(2, 14, 2.6f, 11.2f, 4.8f, 13.4f);g.line(11.5f, 4.5f, 12.8f, 3.2f, 2.6f);break;
    case Icon::Brush:
        g.line(9, 7, 13.5f, 2.5f, 1.8f);g.round(4.5f, 7.5f, 5, 4, 1.5f);g.tri(4.5f, 10.5f, 9.5f, 10.5f, 3, 14);break;
    case Icon::Eraser:
        g.poly({{2.5f, 10.5f}, {8.5f, 4.5f}, {13.5f, 9.5f}, {9.5f, 13.5f}, {5.5f, 13.5f}, {2.5f, 10.5f}}, 1.4f);g.line(5.5f, 7.5f, 10.5f, 12.5f, 1.4f);break;
    case Icon::Slice:
        g.ring(4, 12, 2, 1.3f);g.ring(11.5f, 12, 2, 1.3f);
        g.line(5.3f, 10.6f, 12.6f, 2.4f, 1.4f);g.line(10.2f, 10.6f, 3, 2.4f, 1.4f);break;
    case Icon::Select:
        g.tri(4, 2, 4, 13, 7.2f, 10);g.tri(4, 2, 11.5f, 9.5f, 7.2f, 10);g.line(7.5f, 10, 10, 14, 1.8f);break;
    case Icon::Zoom: g.ring(7, 7, 4.2f, 1.6f);g.line(10, 10, 14, 14, 2);break;
    case Icon::Mute:
        g.tri(2, 6, 7, 2.5f, 7, 13.5f);g.rect(2, 5.5f, 3, 5);g.line(9.5f, 5.5f, 14, 10.5f, 1.4f);g.line(14, 5.5f, 9.5f, 10.5f, 1.4f);break;
    case Icon::Magnet:
        g.arc(8, 8, 4.5f, 0, pi, 2.6f);g.line(3.5f, 8, 3.5f, 3, 2.6f);g.line(12.5f, 8, 12.5f, 3, 2.6f);
        break;
    case Icon::Undo: g.arc(8.5f, 9, 4.5f, pi * 1.1f, pi * 2.4f);g.tri(1.5f, 7.5f, 6.5f, 5, 5.5f, 10);break;
    case Icon::Redo: g.arc(7.5f, 9, 4.5f, pi * .6f, pi * 1.9f);g.tri(14.5f, 7.5f, 9.5f, 5, 10.5f, 10);break;
    case Icon::Save:
        g.frame(2.5f, 2.5f, 11, 11, 1.2f);g.round(5, 2.5f, 6, 4, .4f);g.round(4.5f, 9, 7, 4.5f, .6f);break;
    case Icon::Open:
        g.poly({{2, 13}, {2, 3.5f}, {6, 3.5f}, {7.5f, 5}, {12.5f, 5}, {12.5f, 7}}, 1.3f);g.poly({{2, 13}, {4.5f, 7.5f}, {14.5f, 7.5f}, {12, 13}, {2, 13}}, 1.3f);break;
    case Icon::New: g.poly({{4, 2}, {9.5f, 2}, {12.5f, 5}, {12.5f, 14}, {4, 14}, {4, 2}}, 1.3f);g.line(8.25f, 6.5f, 8.25f, 11.5f, 1.3f);g.line(5.75f, 9, 10.75f, 9, 1.3f);break;
    case Icon::Export: g.frame(2.5f, 7, 11, 7, 1);g.line(8, 2, 8, 10, 1.6f);g.tri(4.8f, 5, 11.2f, 5, 8, 1.4f);break;
    case Icon::Gear:
        g.ring(8, 8, 3.8f, 2.2f);
        for(int k = 0; k < 8; ++k) {const float a = k * pi / 4;g.line(8 + std::cos(a) * 4.6f, 8 + std::sin(a) * 4.6f, 8 + std::cos(a) * 6.6f, 8 + std::sin(a) * 6.6f, 2.2f);}
        break;
    case Icon::Plus: g.line(8, 3, 8, 13, 1.8f);g.line(3, 8, 13, 8, 1.8f);break;
    case Icon::Minus: g.line(3, 8, 13, 8, 1.8f);break;
    case Icon::Close: g.line(4, 4, 12, 12, 1.7f);g.line(12, 4, 4, 12, 1.7f);break;
    case Icon::ChevronDown: g.tri(3.5f, 6, 12.5f, 6, 8, 11);break;
    case Icon::ChevronUp: g.tri(3.5f, 10.5f, 12.5f, 10.5f, 8, 5.5f);break;
    case Icon::ChevronRight: g.tri(6, 3.5f, 11, 8, 6, 12.5f);break;
    case Icon::ChevronLeft: g.tri(10, 3.5f, 5, 8, 10, 12.5f);break;
    case Icon::Folder: g.round(1.5f, 3.5f, 6, 3, .8f);g.round(1.5f, 5, 13, 8.5f, 1);break;
    case Icon::FolderOpen: g.round(1.5f, 3.5f, 6, 3, .8f);g.poly({{1.8f, 13}, {4, 7}, {14.5f, 7}, {12.5f, 13}, {1.8f, 13}}, 1.4f);g.line(1.8f, 5, 1.8f, 13, 1.4f);break;
    case Icon::File: g.poly({{3.5f, 1.5f}, {9.5f, 1.5f}, {12.5f, 4.5f}, {12.5f, 14.5f}, {3.5f, 14.5f}, {3.5f, 1.5f}}, 1.3f);break;
    case Icon::AudioFile:
        g.poly({{3.5f, 1.5f}, {9.5f, 1.5f}, {12.5f, 4.5f}, {12.5f, 14.5f}, {3.5f, 14.5f}, {3.5f, 1.5f}}, 1.2f);
        g.poly({{5, 9}, {6, 7}, {7, 11}, {8, 6}, {9, 12}, {10, 8}, {11, 9}}, 1.1f);break;
    case Icon::SoundFont:
        g.frame(2, 3.5f, 12, 9, 1);g.rect(4.4f, 3.5f, 1.4f, 5);g.rect(7.3f, 3.5f, 1.4f, 5);g.rect(10.2f, 3.5f, 1.4f, 5);break;
    case Icon::Synth: g.poly({{1.5f, 8}, {3.5f, 4}, {5.5f, 8}, {7.5f, 12}, {9.5f, 8}, {11.5f, 4}, {13.5f, 8}, {14.5f, 10}}, 1.5f);break;
    case Icon::Spectrum:
        for(int k = 0; k < 6; ++k) {const float h = std::array<float, 6>{4, 8, 11, 7, 9, 5}[std::size_t(k)];g.rect(2 + k * 2.2f, 14 - h, 1.6f, h);}
        break;
    case Icon::Microphone: g.round(5.5f, 1.5f, 5, 8, 2.5f);g.arc(8, 7.5f, 4.5f, 0, pi, 1.3f);g.line(8, 12, 8, 14.5f, 1.3f);g.line(5, 14.5f, 11, 14.5f, 1.3f);break;
    case Icon::Midi:
        g.ring(8, 8, 6, 1.3f);for(int k = 0; k < 5; ++k) {const float a = pi * (.15f + k * .175f) + pi;g.disc(8 + std::cos(a) * 3.4f, 8 - std::sin(a) * 3.4f, .9f);}
        break;
    case Icon::Keyboard:
        g.frame(1.5f, 4, 13, 8.5f, 1);for(int k = 0; k < 4; ++k)g.rect(3.6f + k * 2.8f, 4, 1.4f, 4.8f);break;
    case Icon::Tempo: g.ring(8, 8, 6, 1.3f);g.line(8, 8, 8, 4, 1.4f);g.line(8, 8, 11, 9.5f, 1.4f);break;
    case Icon::Tuning: g.line(8, 7, 8, 15, 1.6f);g.line(5, 1.5f, 5, 7, 1.5f);g.line(11, 1.5f, 11, 7, 1.5f);g.arc(8, 7, 3, 0, pi, 1.5f);break;
    case Icon::Automation: g.poly({{1.5f, 12}, {5, 12}, {8.5f, 4}, {14.5f, 4}}, 1.5f);g.disc(5, 12, 1.5f);g.disc(8.5f, 4, 1.5f);break;
    case Icon::Search: g.ring(6.5f, 6.5f, 4.2f, 1.6f);g.line(9.5f, 9.5f, 14, 14, 2);break;
    case Icon::Info: g.ring(8, 8, 6.2f, 1.3f);g.disc(8, 5, 1.1f);g.line(8, 7.5f, 8, 11.5f, 1.8f);break;
    case Icon::Warning: g.poly({{8, 2}, {14.5f, 13.5f}, {1.5f, 13.5f}, {8, 2}}, 1.4f);g.line(8, 6, 8, 9.5f, 1.6f);g.disc(8, 11.6f, 1);break;
    case Icon::Check: g.poly({{3, 8.5f}, {6.5f, 12}, {13, 4.5f}}, 2);break;
    case Icon::Headphones: g.arc(8, 9, 5.5f, pi, 2 * pi, 1.5f);g.round(2, 9, 3, 5, 1);g.round(11, 9, 3, 5, 1);break;
    case Icon::Speaker: g.tri(2, 6, 8, 2, 8, 14);g.rect(2, 5.5f, 3, 5);g.arc(8, 8, 3.5f, -pi * .3f, pi * .3f, 1.3f);g.arc(8, 8, 6, -pi * .3f, pi * .3f, 1.3f);break;
    case Icon::Trash: g.line(2.5f, 4, 13.5f, 4, 1.4f);g.round(6, 2, 4, 2, .5f);g.poly({{4, 4.5f}, {5, 14}, {11, 14}, {12, 4.5f}}, 1.4f);break;
    case Icon::Duplicate: g.frame(2, 5, 9, 9, 1);g.frame(5, 2, 9, 9, 1);break;
    case Icon::Quantize:
        g.line(2, 3, 2, 13, 1);g.line(6, 3, 6, 13, 1);g.line(10, 3, 10, 13, 1);g.line(14, 3, 14, 13, 1);g.round(6, 6.5f, 6, 3, .6f);break;
    case Icon::Transpose: g.line(8, 2, 8, 14, 1.4f);g.tri(4.5f, 5.5f, 11.5f, 5.5f, 8, 1.5f);g.tri(4.5f, 10.5f, 11.5f, 10.5f, 8, 14.5f);break;
    case Icon::Velocity: for(int k = 0; k < 4; ++k) {const float h = 3 + k * 3;g.line(3 + k * 3.3f, 14, 3 + k * 3.3f, 14 - h, 1.4f);g.disc(3 + k * 3.3f, 14 - h, 1.3f);}break;
    case Icon::TimeStretch: g.line(1.5f, 8, 14.5f, 8, 1.4f);g.tri(1, 8, 4.5f, 5, 4.5f, 11);g.tri(15, 8, 11.5f, 5, 11.5f, 11);g.line(8, 3, 8, 13, 1);break;
    case Icon::Expression: g.poly({{1.5f, 11}, {4, 6}, {6.5f, 9}, {9, 3.5f}, {11.5f, 8}, {14.5f, 6}}, 1.5f);break;
    case Icon::Cpu: g.frame(4, 4, 8, 8, 1);for(int k = 0; k < 3; ++k) {const float o = 5.5f + k * 2.5f;g.line(o, 1.5f, o, 4);g.line(o, 12, o, 14.5f);g.line(1.5f, o, 4, o);g.line(12, o, 14.5f, o);}break;
    case Icon::Monitor: g.frame(1.5f, 2.5f, 13, 9, 1);g.line(8, 11.5f, 8, 14, 1.4f);g.line(5, 14, 11, 14, 1.4f);break;
    case Icon::Wave: g.poly({{1, 8}, {2.5f, 4}, {4, 12}, {5.5f, 2}, {7, 14}, {8.5f, 5}, {10, 11}, {11.5f, 6}, {13, 10}, {15, 8}}, 1.2f);break;
    case Icon::ConvertTuning:
        g.round(1, 12, 5.5f, 2.8f, .6f);
        g.round(9.5f, 1, 5.5f, 2.8f, .6f);
        g.line(3.5f, 8, 12.5f, 8, 1.5f);
        g.poly({{9.5f, 5.5f}, {12.5f, 8}, {9.5f, 10.5f}}, 1.5f);
        break;
    case Icon::Frequency: g.line(2, 14, 2, 2, 1.2f);g.line(2, 14, 14, 14, 1.2f);g.poly({{3, 12}, {6, 11}, {8, 6}, {9.5f, 3}, {11, 7}, {13, 12}}, 1.4f);break;
    case Icon::Maximize: g.frame(2.5f, 2.5f, 11, 11, .5f, 1.4f);g.rect(2.5f, 2.5f, 11, 2.4f);break;
    case Icon::Restore: g.frame(2, 5, 9, 9, .5f, 1.3f);g.poly({{5, 5}, {5, 2}, {14, 2}, {14, 11}, {11, 11}}, 1.3f);break;
    case Icon::Menu: g.rect(2, 3, 12, 1.8f);g.rect(2, 7.1f, 12, 1.8f);g.rect(2, 11.2f, 12, 1.8f);break;
    case Icon::MoreVertical: g.disc(8, 3.5f, 1.5f);g.disc(8, 8, 1.5f);g.disc(8, 12.5f, 1.5f);break;
    case Icon::Home: g.poly({{2, 8}, {8, 2.5f}, {14, 8}}, 1.5f);g.poly({{4, 7}, {4, 14}, {12, 14}, {12, 7}}, 1.5f);break;
    case Icon::Up: g.line(8, 14, 8, 3, 1.6f);g.tri(3.5f, 7, 12.5f, 7, 8, 1.8f);break;
    case Icon::Note: g.disc(5.5f, 12, 2.6f);g.line(7.8f, 12, 7.8f, 2.5f, 1.4f);g.poly({{7.8f, 2.5f}, {12, 4.5f}, {12, 7}}, 1.4f);break;
    case Icon::Marker: g.poly({{4, 14}, {4, 2}, {12.5f, 5}, {4, 8}}, 1.4f);break;
    case Icon::Eq: g.poly({{1.5f, 10}, {4.5f, 10}, {7, 4}, {9.5f, 12}, {12, 8}, {14.5f, 8}}, 1.5f);break;
    case Icon::Effects: g.ring(8, 8, 5.5f, 1.3f);g.poly({{5, 10.5f}, {7, 5.5f}, {9, 10.5f}, {11, 5.5f}}, 1.3f);break;
    case Icon::Recovery: g.arc(8, 8, 5, pi * .4f, pi * 1.9f, 1.5f);g.tri(12.6f, 3.4f, 14.2f, 8, 9.8f, 6.8f);g.line(8, 5, 8, 8.5f, 1.3f);g.line(8, 8.5f, 10, 10, 1.3f);break;
    case Icon::Link: g.frame(1.5f, 6, 7.5f, 4.5f, 2.2f, 1.4f);g.frame(7, 5.5f, 7.5f, 4.5f, 2.2f, 1.4f);break;
    case Icon::Star:
    case Icon::StarFilled: {
        constexpr std::array<Vec2,10> points{{{8,1},{10.1f,5.6f},{15.2f,6.2f},{11.4f,9.7f},{12.4f,14.8f},
            {8,12.3f},{3.6f,14.8f},{4.6f,9.7f},{.8f,6.2f},{5.9f,5.6f}}};
        for(std::size_t i=0;i<points.size();++i){
            const auto a=points[i],b=points[(i+1)%points.size()];
            if(icon==Icon::StarFilled)g.tri(8,8,a.x,a.y,b.x,b.y);
            else g.line(a.x,a.y,b.x,b.y,1.25f);
        }
        break;
    }
    }
}
} // namespace cw::gui
