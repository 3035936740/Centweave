// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include "gui/Canvas.h"
#include <array>
#include <map>
#include <optional>

namespace cw {
class KeyboardRows;
struct ScorePianoEffects;

namespace piano {
// The conventional piano has seven equal white keys per octave. Use a
// continuous piecewise projection for the falling notes and the keys alike.
class KeySpacing {
    std::array<float,13> centers_{};
    int first_=0;
    float whites_=0,period_=0;
    double center(double key) const;
public:
    void prepare(KeyboardRows &rows,int first,int last);
    bool physical() const {return whites_>0;}
    double fraction(double key) const {return center(key)/whites_;}
    int keyAtOrBelow(double fraction) const;
    float whiteWidth(float span) const {return span/whites_;}
};

// Lighting follows the actual painted primitives. The note's width, timing,
// gaps and color source stay independent of the keyboard and its lighting.
class NoteRelief {
    gui::DrawList &dl;
    gui::Rgba light_,shade_;
    float strength_,unit_;
    bool horizontal_;
public:
    NoteRelief(gui::DrawList &,gui::Rgba ink,float amount,float unit,bool horizontal);
    void face(gui::Rect,float radius=0,float stroke=0,bool start=true,bool end=true) const;
    void line(gui::Vec2 a,gui::Vec2 b,float width) const;
    void dot(gui::Vec2 center,float radius) const;
    void ribbon(gui::Vec2 a,gui::Vec2 b,gui::Vec2 c,gui::Vec2 d) const;
};

struct Press {
    gui::Rgba color=0;
    float travel=0, light=0, pitch=0;
};
// Work in (pitch, time) coordinates. A horizontal roll transposes the two
// axes. In the top and left layouts the keys extend towards decreasing time.
class Keyboard {
    struct Stamp {
        std::optional<gui::DrawCmd> saved;
        void paint(gui::DrawList &dl,gui::Rect rect,const std::uint8_t *data,int w,int h,gui::Rgba color);
    };
    gui::DrawList &dl;
    Stamp glowTop_,glowMiddle_,glowBottom_,ramp_;
    struct Emitter {
        float center, velocity;
        double age, duration;
        gui::Rgba color;
        std::uint32_t seed;
    };
    std::map<int,Press> presses_;
    std::vector<Emitter> emitters_;
    // Only depressed full-length keys interrupt the common front bevel.
    struct PressedEdge {float start, end, travel;};
    std::vector<PressedEdge> pressedEdges_;
    const ScorePianoEffects &fx_;
    bool horizontal_,reverse_;
    gui::Rect bed_;
    float strike_,unit_,opacity_;
    gui::Rgba tint(gui::Rgba color) const;
    gui::Rect project(gui::Rect r) const {
        return horizontal_?gui::Rect{r.y,r.x,r.h,r.w}:r;
    }
    // Sample a strip measured from the back of a key towards the player.
    gui::Rect strip(gui::Rect key,float start,float end) const;
    void reflection(gui::Rect area,gui::Rgba color,float opacity);
    void bevel(gui::Rect face,bool black,float travel,float relief,bool overWhite);
public:
    Keyboard(gui::DrawList &list,const ScorePianoEffects &fx,gui::Rect keyboard,bool track,
             bool rising,float strike,float unit,float opacity)
        :dl(list),fx_(fx),horizontal_(track),reverse_(track || rising),
         bed_(project(keyboard)),strike_(strike),unit_(unit),opacity_(opacity){}
    gui::Rect face(float a,float b,float length) const;
    double tail() const;
    void strike(int key,float x,gui::Rgba color,double velocity,double age,double duration,std::uint32_t seed);
    Press press(int key) const;
    void shoulder(gui::Rect face,gui::Rgba color);
    gui::Rgba key(gui::Rect face,gui::Rgba idle,bool black,Press press,gui::Rgba layer,bool overWhite);
    void divide(float at,float width,gui::Rgba color) const;
    void front();
    void particles(gui::Rect plot) const;
    void seam(bool playhead,gui::Rgba accent) const;
    void vignette(gui::Rect box) const;
    void noteGlow(gui::Rect bar,float radius,gui::Rgba color,bool active,bool bloom);
};
}
}
