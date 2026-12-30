// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "ui/ScorePiano.h"
#include "ui/ScorePreview.h"
#include "core/KeyboardRows.h"

namespace cw::piano {
using namespace gui;
namespace {
// A small smooth coverage mask allows arbitrary note colors without a
// full-screen blur pass or a separate texture for each pitch.
void halo(auto &brush,DrawList &dl,float x,float y,float rx,float ry,Rgba color,float power) {
    if(power<.004f)return;
    constexpr int side=49;
    static const auto mask=[]{
        std::array<std::uint8_t,side*side> data{};
        for(int i=0;i<side*side;++i) {
            const float u=(i%side-24)/24.f,v=(i/side-24)/24.f;
            const float f=std::max(0.f,1.f-u*u-v*v);
            data[i]=std::uint8_t(255.f*f*f*f+.5f);
        }
        return data;
    }();
    brush.paint(dl,{x-rx,y-ry,rx*2,ry*2},mask.data(),side,side,withAlpha(color,power));
}

float noise(std::uint32_t seed) {
    seed=(seed^(seed>>16))*0x7feb352du;
    seed=(seed^(seed>>15))*0x846ca68bu;
    return float((seed^(seed>>16))&65535u)/65536.f;
}
}

void Keyboard::Stamp::paint(DrawList &list,Rect rect,const std::uint8_t *data,int w,int h,Rgba color) {
    if(rect.empty() || list.clip().empty() || !list.visible(rect) || !alpha(color))return;
    if(!saved) {
        list.mask(rect,data,w,h,color);
        saved=list.commands().back();
        return;
    }
    auto cmd=*saved;
    cmd.clip=list.clip();
    cmd.rect=rect;
    cmd.c0=color;
    list.insertAt(list.mark(),cmd);
}

void KeySpacing::prepare(KeyboardRows &rows,int first,int last) {
    if(last<=first)return;
    first_=first;
    // Store one octave and the first center of the next. Extrapolating
    // the last pair of keys would lose the E-F and B-C spacings.
    float count=0;
    for(int i=0;i<13;++i) {
        const bool black=rows.row(first+i).face==KeyFace::Black;
        if(black && !i)count=.5f;
        centers_[i]=count+(black?0.f:.5f);
        if(!black)count+=1;
    }
    period_=centers_.back()-centers_.front();
    if(period_>0)whites_=float(center(last)+.5);
}

double KeySpacing::center(double key) const {
    const double k=key-first_;
    const double octave=std::floor(k/12.);
    const double degree=k-12.*octave;
    const int i=std::clamp(int(degree),0,11);
    return octave*period_+std::lerp(double(centers_[i]),double(centers_[i+1]),degree-i);
}

int KeySpacing::keyAtOrBelow(double fraction) const {
    const double x=fraction*whites_;
    const double octave=std::floor((x-centers_.front())/period_);
    const auto end=std::upper_bound(centers_.begin(),centers_.end(),x-octave*period_);
    return first_+int(octave)*12+int(end-centers_.begin())-1;
}

NoteRelief::NoteRelief(DrawList &list,Rgba ink,float amount,float unit,bool horizontal)
    :dl(list),light_(lighten(ink,.88f)),shade_(darken(ink,.74f)),
     strength_(amount*float(alpha(ink))/255.f),unit_(unit),horizontal_(horizontal) {}

void NoteRelief::face(Rect r,float radius,float stroke,bool start,bool end) const {
    if(strength_<=0 || r.empty() || !dl.visible(r))return;
    const float span=std::min(r.w,r.h);
    // Fade away detail on subpixel bars instead of outlining the pitches
    // on either side. At normal sizes leave a broad, unshaded center.
    const float power=strength_*std::clamp((span-.7f)*.38f,0.f,1.f);
    if(power<.003f)return;
    const float width=std::min(span*.21f,std::max(1.5f,unit_*1.9f));
    const auto lit=withAlpha(light_,power*.73f);
    const auto side=withAlpha(shade_,power*.72f);
    if(radius>0 || stroke>0) {
        // Reuse the stroke's own contour, including the transparent center
        // of an outline. A rectangular overlay would fill its corners.
        const float rim=stroke>0?std::min(width,stroke):width;
        const auto half=horizontal_?r.h*.5f:r.w*.5f;
        dl.pushClip(horizontal_?r.takeTop(half):r.takeLeft(half));
        dl.roundStroke(r,radius,lit,rim*.74f);
        dl.popClip();
        dl.pushClip(horizontal_?r.cutTop(half):r.cutLeft(half));
        dl.roundStroke(r,radius,side,rim);
        dl.popClip();
        return;
    }
    // Square facets, lit from the upper left in all three layouts. End
    // faces belong to the real endpoints, never to the viewport's cut.
    const bool left=!horizontal_ || start,right=!horizontal_ || end;
    const bool top=horizontal_ || start,bottom=horizontal_ || end;
    const float glint=std::min(width*.68f,std::max(.96f,unit_*1.04f));
    const auto body=r.cutTop(top?glint:0).cutBottom(bottom?width:0);
    if(top)dl.fill(r.takeTop(glint),lit);
    if(left)dl.fill(body.takeLeft(glint),lit);
    if(right)dl.fill(body.takeRight(width),side);
    if(bottom)dl.gradient(r.takeBottom(width),side,withAlpha(shade_,power*.92f));
    // Blend the narrow reflection into the face as a tiny note enters
    // the view or changes width, without a sudden pop at a pixel cutoff.
    const float detail=power*std::clamp((span-3.5f)/3.f,0.f,1.f);
    if(detail>.005f) {
        const float seam=std::min(width*.47f,std::max(.58f,unit_*.82f));
        const auto sheen=withAlpha(light_,detail*.45f);
        if(left)dl.fill(body.cutLeft(glint).takeLeft(width*.75f),withAlpha(light_,detail*.16f));
        if(right)dl.fill(body.cutRight(width).takeRight(seam),sheen);
        if(bottom)dl.fill(r.cutBottom(width).takeBottom(seam),sheen);
    }
}

void NoteRelief::line(Vec2 a,Vec2 b,float width) const {
    if(strength_<=0 || width<1.f)return;
    const float lift=std::min(width*.18f,unit_*1.4f);
    const float power=strength_*std::min(1.f,width*.4f);
    const auto offset=[](Vec2 p,float v){return Vec2{p.x+v,p.y+v};};
    dl.line(offset(a,lift),offset(b,lift),withAlpha(shade_,power*.58f),width*.45f);
    dl.line(offset(a,-lift),offset(b,-lift),withAlpha(light_,power*.67f),width*.42f);
}

void NoteRelief::dot(Vec2 center,float radius) const {
    if(strength_<=0 || radius<.7f)return;
    const float d=radius*.32f;
    dl.arc(center,radius*.77f,-.35f,1.95f,withAlpha(shade_,strength_*.70f),radius*.40f);
    dl.circle({center.x-d,center.y-d},radius*.36f,withAlpha(light_,strength_*.78f));
}

void NoteRelief::ribbon(Vec2 a,Vec2 b,Vec2 c,Vec2 d) const {
    if(strength_<=0)return;
    // The bright and dark strips follow the two irregular brush edges.
    // The same construction closes to a point on a tapered note.
    const auto inset=[](Vec2 p,Vec2 q) {
        return Vec2{std::lerp(p.x,q.x,.18f),std::lerp(p.y,q.y,.18f)};
    };
    const auto edge=[&](Vec2 p,Vec2 q,Vec2 r,Vec2 s,Rgba color) {
        const auto u=inset(p,s),v=inset(q,r);
        dl.triangle(p,q,v,color);
        dl.triangle(p,v,u,color);
    };
    edge(a,b,c,d,withAlpha(light_,strength_*.62f));
    edge(d,c,b,a,withAlpha(shade_,strength_*.69f));
}

Rgba Keyboard::tint(Rgba color) const {
    return fx_.color>0 && fx_.color<int(scorePreviewBloomColors.size())?
        scorePreviewBloomColors[fx_.color].second:color;
}

double Keyboard::tail() const {
    return fx_.sparks?std::max(.26,fx_.lifetime):.26;
}

void Keyboard::strike(int key,float x,Rgba color,double velocity,double age,double duration,std::uint32_t seed) {
    if(age<0 || age>=duration+tail() || x<bed_.x-60*unit_ || x>bed_.right()+60*unit_)return;
    const float v=float(std::clamp(velocity,0.,1.));
    color=tint(color);
    // Let a short tap produce a visible impulse, then release independently
    // of the time the note spends on screen. Never accumulate per frame.
    const float after=float(std::max(0.,age-duration));
    if(after<.26f) {
        const float attack=float(std::min(age,std::max(.025,duration)));
        const float depth=(1-std::exp(-attack*(45+70*v)))*(.52f+.48f*v)*
                          std::exp(-after*after*185.f);
        const float energy=(.48f+.52f*v)*(.62f+.38f*std::exp(-float(age)*10.f))*std::exp(-after*16.f);
        auto &p=presses_[key];
        p.travel=std::max(p.travel,depth*float(fx_.travel*.01)*opacity_);
        if(energy>p.light){p.light=energy;p.color=color;p.pitch=x;}
    }
    if(fx_.sparks && age<duration+fx_.lifetime && emitters_.size()<256)
        emitters_.push_back({x,v,age,duration,color,seed});
}

Press Keyboard::press(int key) const {
    const auto it=presses_.find(key);
    return it==presses_.end()?Press{}:it->second;
}

Rect Keyboard::strip(Rect key,float start,float end) const {
    return project({key.x,reverse_?key.bottom()-end:key.y+start,key.w,end-start});
}

Rect Keyboard::face(float a,float b,float length) const {
    return strip({std::min(a,b),bed_.y,std::abs(b-a),bed_.h},0,bed_.h*length);
}

void Keyboard::reflection(Rect area,Rgba color,float opacity) {
    if(opacity<=0 || area.empty())return;
    const auto bright=withAlpha(color,opacity),clear=withAlpha(color,0);
    if(horizontal_) {
        static const auto ramp=[]{
            std::array<std::uint8_t,128> values{};
            for(int i=0;i<128;++i)values[i]=std::uint8_t(i*255/127);
            return values;
        }();
        ramp_.paint(dl,area,ramp.data(),int(ramp.size()),1,bright);
    } else dl.gradient(area,reverse_?clear:bright,reverse_?bright:clear);
}

// A short key has a top, a narrow front wall, and a contact shadow on
// the key below it. On dense EDO layouts keep all three inside one lane.
// Only conventional black keys are allowed to cast onto neighbouring whites.
void Keyboard::bevel(Rect face,bool black,float travel,float relief,bool overWhite) {
    const float clarity=std::clamp((face.w-1.f)/3.f,0.f,1.f);
    const float amount=relief*(black?1.f:.33f)*(.32f+.68f*clarity);
    const float lift=1.f-.70f*travel;
    const float depth=face.h;
    const float wall=std::min(depth*.15f,7.f*unit_)*(.55f+.45f*relief)*lift*(black?1.f:.56f);
    const float top=depth-wall;
    const float edge=std::min({face.w*.115f,1.15f*unit_,depth*.055f});
    const float shadow=std::min(std::max(0.f,bed_.h-depth),wall);
    constexpr auto shade=0xff0a1429u,gloss=0xffcedfffu;
    if(shadow>0)
        reflection(strip(face,depth,depth+shadow),shade,.39f*amount*lift);
    if(overWhite && clarity>0.f) {
        const float offset=std::min(face.w*.22f,2.45f*unit_)*lift;
        dl.fill(project({face.right(),face.y,offset,depth}),withAlpha(shade,.13f*amount));
        dl.fill(project({face.right(),face.y,offset*.45f,depth}),withAlpha(shade,.20f*amount));
    }
    // Keep the two facets distinguishable without putting a bright frame
    // around each key. At a distance only the transverse glint remains.
    if(black)reflection(strip(face,0,top*.80f),gloss,.17f*amount);
    if(clarity>0.f) {
        dl.fill(strip(face.takeLeft(edge),0,top),withAlpha(gloss,.29f*amount*clarity));
        dl.fill(strip(face.takeRight(edge),0,top),withAlpha(0xff00020au,.50f*amount*clarity));
    }
    dl.fill(strip(face,top,depth),withAlpha(0xff020617,amount*.83f));
    if(wall>1.25f)reflection(strip(face,top,depth),0xff70829du,.34f*amount);
    const float glint=std::min({1.15f*unit_,depth*.05f,wall*.58f});
    dl.fill(strip(face,top-glint,top),withAlpha(gloss,.51f*amount));
}

void Keyboard::shoulder(Rect rect,Rgba color) {
    dl.fill(rect,color);
    const auto face=project(rect);
    // The grey half-accidental extends under the shorter black keys.
    // Its front catches the same light along the entire group.
    if(fx_.enabled && fx_.relief>0 && face.w>=1.f && face.h<bed_.h-.01f)
        bevel(face,false,0,float(fx_.relief*.01),false);
}

Rgba Keyboard::key(Rect rect,Rgba idle,bool black,Press p,Rgba layer,bool overWhite) {
    auto face=project(rect);
    const bool full=std::abs(face.h-bed_.h)<.01f;
    const float relief=float(fx_.relief*.01);
    const float strength=std::clamp(p.light*opacity_*float(fx_.light*.0125),0.f,1.f);
    const float width=face.w,depth=face.h;
    if(!full) {
        const float travel=std::min(2.4f*unit_,depth*.052f)*p.travel;
        if(reverse_)face.y-=travel;
        face.h+=travel;
    }
    const float dye=std::min(1.f,strength*(black?1.56f:1.28f));
    const auto material=mix(idle,p.color,dye);
    dl.fill(project(face),material);
    // Generated EDO groups keep their contrast at the back only.
    if(layer)reflection(strip(face,0,depth*.86f),layer,1.f-strength);
    if(black && width>=4.f && depth>=16.f)
        reflection(strip(face,0,face.h*.69f),0xffa1b4da,.085f*(1-strength));
    if(!full && width>=3.5f && depth>=14.f) {
        const float tip=std::min(1.4f*unit_,depth*.037f)*(1.f-.62f*p.travel);
        dl.fill(strip(face,face.h-tip,face.h),withAlpha(0xff96a6c3,(black?.21f:.12f)*(1-relief)));
    }
    if(relief>0) {
        if(full) {
            // Shade only the hinge and the narrow sides. Leave the white
            // playing surface bright even at the maximum relief setting.
            reflection(strip(face,0,depth*.22f),0xff162440,.21f*relief);
            if(width>=4.f) {
                const float side=std::min(width*.14f,1.8f*unit_);
                dl.fill(project(face.takeLeft(side)),withAlpha(0xffffffff,.82f*relief));
                dl.fill(project(face.takeRight(side)),withAlpha(0xff33425c,(.16f+.20f*p.travel)*relief));
            }
            if(p.travel>0)pressedEdges_.push_back({face.x,face.right(),p.travel});
        } else bevel(face,black,p.travel,relief,overWhite);
    }
    if(strength>0) {
        reflection(strip(face,0,face.h*.86f),p.color,std::min(1.f,strength*1.38f));
        reflection(strip(face,0,face.h*.36f),lighten(p.color,.85f),strength);
    }
    if(full && p.travel>0) {
        const float press=std::min(depth*.07f,3.5f*unit_)*p.travel;
        dl.fill(strip(face,depth-press,depth),withAlpha(0xff0c1836,p.travel*.32f*(1-relief)));
        dl.fill(strip(face,depth-press-std::min(1.f,unit_),depth-press),
                withAlpha(0xffffffff,.52f*p.travel*(1-relief)));
    }
    return material;
}

void Keyboard::divide(float at,float width,Rgba color) const {
    // One fine seam for a pair of neighbours. At compact sizes the line
    // narrows with the key instead of leaving a dark double edge.
    const float gap=std::min(width*.13f,std::max(.52f,.84f*unit_));
    dl.fill(project({at-gap,bed_.y,gap,bed_.h}),color);
}

void Keyboard::front() {
    // Draw a continuous white-key edge, including under the short keys.
    // Travel moves the ridge towards the player, never the outer baseline.
    const float relief=float(fx_.relief*.01);
    const float flat=std::min(bed_.h*.036f,2.f*unit_);
    const float tall=std::min(bed_.h*.102f,7.f*unit_);
    const float height=std::lerp(flat,tall,relief);
    const auto wall=[&](float from,float to,float travel) {
        if(to<=from)return;
        const Rect part{from,bed_.y,to-from,bed_.h};
        const float h=height*(1-.74f*relief*travel);
        const float ridge=bed_.h-h;
        const auto front=strip(part,ridge,bed_.h);
        dl.fill(front,withAlpha(0xff44536c,.24f+.39f*relief));
        if(relief>0) {
            reflection(front,0xffe5ecfa,.51f*relief);
            const float edge=std::min(1.15f*unit_,h*.4f);
            dl.fill(strip(part,bed_.h-edge,bed_.h),withAlpha(0xff111d34,.54f*relief));
        }
        if(h>1.f)
            dl.fill(strip(part,ridge-unit_*(.56f+.58f*relief),ridge),
                    withAlpha(0xffffffff,.58f+.32f*relief));
    };
    std::sort(pressedEdges_.begin(),pressedEdges_.end(),[](auto a,auto b){return a.start<b.start;});
    float cursor=bed_.x;
    for(const auto &key:pressedEdges_) {
        wall(cursor,key.start,0);
        wall(std::max(cursor,key.start),key.end,key.travel);
        cursor=std::max(cursor,key.end);
    }
    wall(cursor,bed_.right(),0);
}

void Keyboard::noteGlow(Rect screenBar,float radius,Rgba color,bool active,bool bloom) {
    const auto bar=project(screenBar);
    const float blur=std::min(11.f*unit_,bar.w*.75f+2*unit_)*(bloom?1.6f:1.f);
    if(!dl.visible(screenBar.grow(blur)))return;
    // Use three slices so a long note has the same falloff as a short one.
    // Pack the transverse version in rows as well, for horizontal playback.
    constexpr int w=49,h=24;
    static const auto masks=[]{
        std::array<std::array<std::uint8_t,w*(2*h+1)>,2> data{};
        for(int row=0;row<2*h+1;++row)for(int col=0;col<w;++col) {
            const float x=float(col-24)/24.f, y=float(row-h)/24.f;
            const float d=std::max(0.f,std::abs(x)-.28f);
            const auto alpha=std::uint8_t(255.f*std::exp(-7*d*d-4*y*y)+.5f);
            data[0][row*w+col]=alpha;
            const int offset=row<h?col*h+row:row==h?h*w+col:(h+1)*w+col*h+row-h-1;
            data[1][offset]=alpha;
        }
        return data;
    }();
    const auto *mask=masks[horizontal_].data();
    const float cap=std::min(bar.h*.5f,radius);
    const float x=bar.x-blur, width=bar.w+2*blur;
    const auto glow=withAlpha(color,(active?.27f:.15f)*(bloom?2.25f:1.f)*opacity_);
    const float y0=std::round(bar.y+cap),y1=std::round(bar.bottom()-cap);
    const auto slice=[&](Stamp &stamp,float y,float length,int offset,int rows) {
        stamp.paint(dl,project({x,y,width,length}),mask+offset,horizontal_?rows:w,horizontal_?w:rows,glow);
    };
    slice(glowTop_,y0-blur-cap,blur+cap,0,h);
    if(y1>y0)slice(glowMiddle_,y0,y1-y0,h*w,1);
    slice(glowBottom_,y1,blur+cap,(h+1)*w,h);
}

void Keyboard::particles(Rect plot) const {
    if(emitters_.empty())return;
    const float reach=project(plot).h*float(fx_.height*.01);
    // A deterministic birth index per note works after seeks, with a looped
    // preview, and when the exporter renders a subrange at another frame rate.
    const int budget=std::min(256,4096/int(emitters_.size()));
    for(const auto &e:emitters_) {
        const double rate=fx_.density*(.45+.75*e.velocity);
        const int burst=std::max(1,int(std::round(rate*.16)));
        const int first=e.age<=fx_.lifetime+.036?0:int(std::floor((e.age-fx_.lifetime)*rate))+burst;
        const int last=int(std::floor(std::min(e.age,e.duration)*rate))+burst;
        for(int i=last;i>=first && i>last-budget;--i) {
            const auto seed=e.seed*0x9e3779b9u+std::uint32_t(i)*0x85ebca6bu;
            const auto random=[&](std::uint32_t stream){return noise(seed+stream);};
            // A very short tap still emits at its attack, even at low density.
            const double born=i==0?0.:i<burst?std::min(.036,e.duration)*random(1):(i-burst+.8*random(2))/rate;
            if(born>e.age || born>=e.duration)continue;
            const float t=float((e.age-born)/fx_.lifetime)/(.48f+.52f*random(3));
            if(t>=1.f)continue;
            const float fade=1.f-t;
            const float lift=reach*(.36f+.64f*e.velocity)*(.24f+.76f*random(4))*(1.f-fade*fade);
            const float drift=(random(5)-.5f)*(.09f+.60f*t)+
                              .035f*t*std::sin(10*t+6.28f*random(6));
            const Vec2 p{e.center+drift*reach,strike_+(reverse_?lift:-lift)};
            const float r=std::max(.52f,unit_*float(fx_.size)*(.48f+.88f*random(7))*(1-.5f*t));
            const float alpha=opacity_*std::sqrt(fade)*(.64f+.36f*random(8));
            const auto ink=lighten(e.color,.16f+.65f*fade*random(9));
            const float width=std::max(1.f,r*1.15f);
            const float height=std::max(1.f,r*(1.2f+1.9f*fade*random(10)));
            const auto spark=project({p.x-width*.5f,p.y-height*.5f,width,height});
            if(r>.85f)dl.fill(spark.grow(r),withAlpha(e.color,.14f*alpha));
            dl.fill(spark,withAlpha(ink,alpha));
        }
    }
}

void Keyboard::seam(bool playhead,Rgba accent) const {
    const float edge=reverse_?bed_.bottom():bed_.y;
    const float u=unit_;
    const bool railOn=playhead && fx_.rail;
    if(railOn) {
        // The divider is straight, including during attacks. Only the local
        // light around an active key changes. No moving wave across idle keys.
        const auto color=mix(0xffd8e7ff,tint(accent),.24f);
        const float width=std::max(1.f,u*.88f);
        const auto rule=project({bed_.x,strike_-width*.5f,bed_.w,width});
        dl.fill(rule,withAlpha(color,(fx_.rail==1?.72f:.42f)*opacity_));
    }
    Stamp spot;
    const auto flare=[&](float tone,float time,float spread,float depth,Rgba ink,float amount) {
        const auto r=project({tone-spread*u,time-depth*u,spread*2*u,depth*2*u});
        halo(spot,dl,r.cx(),r.cy(),r.w*.5f,r.h*.5f,ink,amount);
    };
    for(const auto &[key,p]:presses_) {
        const float strength=p.light*opacity_;
        const float power=strength*float(fx_.light*.01);
        flare(p.pitch,edge,28,32,p.color,power*.46f);
        flare(p.pitch,edge,12,17,lighten(p.color,.5f),power);
        if(railOn && fx_.rail==2) {
            flare(p.pitch,strike_,26,7,p.color,strength*.92f);
            flare(p.pitch,strike_,14,2.1f,0xffffffff,strength*1.14f);
        }
    }
}

void Keyboard::vignette(Rect box) const {
    if(fx_.vignette<=0)return;
    constexpr int w=320,h=200;
    static const auto mask=[]{
        std::array<std::uint8_t,w*h> data{};
        for(int i=0;i<w*h;++i) {
            const float x=2.f*(i%w+.5f)/w-1.f,y=2.f*(i/w+.5f)/h-1.f;
            const float d=.5f*(x*x+y*y);
            data[i]=std::uint8_t(255.f*d*d+.5f);
        }
        return data;
    }();
    dl.mask(box,mask.data(),w,h,withAlpha(0xff02030a,float(fx_.vignette*.01)));
}
} // namespace cw::piano
