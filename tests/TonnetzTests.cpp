// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "ui/TonnetzMapping.h"
#include <iostream>
#include <limits>
#include <stdexcept>
#include <tuple>

using namespace cw;
namespace {
void check(bool condition,const char *message) {
    if(!condition)throw std::runtime_error(message);
}
void independentVals() {
    using Point=TonnetzGrid::Point;
    TonnetzView v;
    const auto axes=[&](int n){return TonnetzSources::independentAxes(v,n);};
    v.valMode=TonnetzValMode::Patent;
    check(axes(17)==Point{10,5},"17 patent");
    v.valBasis="2.3.25";
    check(axes(17)==Point{10,11},"Independent subgroup Patent Val");
    v.valMode=TonnetzValMode::Wart;
    v.valBasis="2.3.5^2";v.valText="17";
    check(axes(17)==Point{10,11},"25/16 axis must use 79 minus four octaves");
    v.basisWarts={0,0,1};
    check(axes(17)==Point{10,10} && TonnetzGrid(17,*axes(17)).cycle(0)==1,"Mixed Wart unison axis");
    v.basisWarts.clear();v.valText="17c";
    check(!axes(17),"c cannot bind to 25");
    v.valMode=TonnetzValMode::Custom;v.valText="17 27 79";
    check(axes(17)==Point{10,11},"Custom subgroup");
    v.valBasis="2.3.13/11";v.valText="12 18 28";
    check(axes(12)==Point{6,28} && TonnetzGrid(12,*axes(12)).layers==2,"Subgroup layers");
    v.valMode=TonnetzValMode::Wart;v.valBasis.clear();
    v.valText="17c";
    check(axes(17)==Point{10,6} && !axes(12),"17c octave guard");
    v.valText="17cc";
    check(axes(17)==Point{10,4},"repeated Wart");
    for(auto bad:{"17a","17c?","0","-12","9999999999",""}){
        v.valText=bad;
        check(!axes(17),"Invalid wart accepted");
    }
    v.valMode=TonnetzValMode::Custom;
    v.valText=" ⟨17 27 40] ";
    check(axes(17)==Point{10,6} && !axes(12),"Bracketed Val");
    for(auto bad:{"17 27","17 27 ?","17 27 -2147483648","17 27 1000001"}){
        v.valText=bad;check(!axes(17),"Invalid Val accepted");
    }
    for(auto [text,n,a,b,layers]:std::array{
        std::tuple{"17,27,40",17,10,6,1},std::tuple{"12 18 28",12,6,4,2},
        std::tuple{"24 38 55",24,14,7,1},std::tuple{"12 8 24",12,-4,0,4},
        std::tuple{"12 12 24",12,0,0,12}}) {
        v.valText=text;
        check(axes(n)==Point{a,b},"Custom Val axes");
        TonnetzGrid g(n,*axes(n));
        check(g.layers==layers,"Custom Val layers");
        for(int stride:{a,b,a-b}){
            int k=1;
            while(k*stride%n)++k;
            check(g.cycle(stride)==k,"Custom Val cycle");
        }
        for(int i=0;i<n;++i){
            const auto &node=g.nodes[i];
            check(node.layer==i%layers && g.degree(node.layer,node.p.i,node.p.j)==i,"Wrong coset");
            check(g.degree(node.layer,node.p.i+1,node.p.j-1)==(i+a-b+n)%n,"Wrong diagonal");
        }
    }
}
void cycles() {
    // Independent of the renderer. Count distinct classes by walking both
    // generators, rather than using a gcd to "verify" another gcd.
    for(int n=1;n<=maxTuningDegrees;++n){
        const TonnetzGrid g(n);
        const int a=int(std::lround(n*std::log2(1.5)));
        const int b=int(std::lround(n*std::log2(1.25)));
        check(g.a==a && g.b==b && g.nodes.size()==std::size_t(n),"Patent val");
        const auto walk=[n](int stride){
            int k=1;
            for(int j=stride%n;j;j=(j+stride)%n)++k;
            return k;
        };
        check(g.cycle(a)==walk(a) && g.cycle(b)==walk(b) && g.cycle(a-b)==walk(a-b),"Axis order");
        std::vector<int> layer(n,-1),pending;
        int count=0;
        for(int start=0;start<n;++start){
            if(layer[start]!=-1)continue;
            layer[start]=count;
            pending.assign(1,start);
            for(std::size_t k=0;k<pending.size();++k)for(int step:{a,b}){
                const int next=(pending[k]+step)%n;
                if(layer[next]!=-1)continue;
                layer[next]=count;
                pending.push_back(next);
            }
            check(int(pending.size())*g.layers==n,"Unequal cosets");
            ++count;
        }
        check(g.layers==count,"Disconnected components");
        for(int u=0;u<n;++u){
            const auto &[p,l,label,c]=g.nodes[u];
            check(l==layer[u] && g.degree(l,p.i,p.j)==u,"Missing or misplaced representative");
            if(n<=72 || n==maxTuningDegrees){
                check(g.degree(l,p.i-walk(a),p.j+walk(b))==u,"Negative periodic copy");
                check(g.degree(l,p.i+1,p.j-1)==(u+a-b)%n,"Diagonal must follow A-B");
                check(g.locate(1200.*(u-n)/n,0).node==u,"Negative octave wrap");
                check(g.locate(1200.*(u+3*n)/n,0).node==u,"Positive octave wrap");
            }
        }
        check(g.locate(-600./n,100.).ambiguous,"Midpoint across octave seam");
    }
    for(auto [n,a,b,ca,cb,layers,comma]:std::array<std::array<int,7>,9>{{
        {12,7,4,12,3,1,0},{17,10,5,17,17,1,1},{24,14,8,12,3,2,0},
        {31,18,10,31,31,1,0},{34,20,11,17,34,1,1},{36,21,12,12,3,3,0},
        {53,31,17,53,53,1,1},{72,42,23,12,72,1,1},{76,44,24,19,19,4,0}}}){
        const TonnetzGrid g(n);
        check(g.a==a && g.b==b && g.cycle(a)==ca && g.cycle(b)==cb && g.layers==layers,"EDO example");
        check(g.degree(0,4,-1)==comma,"81/80 mapping");
    }
    const TonnetzGrid g(72);
    check(g.degree(0,6,0)==36 && g.degree(0,-6,0)==36,"72edo half octave");
    check(g.locate(std::numeric_limits<double>::infinity(),2.5).node<0,"Nonfinite pitch");
}
void recognition(){
    TuningScale s;
    check(tonnetzDivisions(ChordTuning(s,17,440))==17,"Native EDO");
    s.equalPeriod="3/1";
    check(!tonnetzDivisions(ChordTuning(s,13,440)),"EDT called EDO");
    s.equalPeriod="1200.001";
    check(!tonnetzDivisions(ChordTuning(s,12,440)),"Stretched octave called EDO");
    s=TuningScale{"scala","not a tuning name",{"400.000000","800.000000","2/1"}};
    check(tonnetzDivisions(ChordTuning(s,12,440))==3,"SCL divisions lost");
    s.intervals[0]="400.005000";
    check(!tonnetzDivisions(ChordTuning(s,12,440)),"Nonuniform SCL called EDO");
}
void pure(){
    const TonnetzGrid g(0);
    check(g.nodes.size()==61,"Numerical domain");
    for(const auto &v:g.nodes){
        const auto ratio=parseTuningRatio(v.label);
        check(ratio && ratio->value()>=1 && ratio->value()<2,"Octave-normalized fraction");
        const auto m=g.locate(1200.*std::log2(ratio->value())-2400.,0.);
        check(m.node>=0 && g.nodes[m.node].p==v.p,"Ratio/coordinate disagreement");
    }
    using P=TonnetzPosition;
    using Cell=TonnetzGrid::Point;
    const TuningScale scale{"just","Example",{"11/9","5/4","21/16","3/2","7/4","243/128","2/1"}};
    const ChordTuning tuning(scale,12,440);
    Document doc;
    TonnetzView view;
    view.edo=0;
    const auto project=[&](const ChordTuning &t,double cents,double bend=0.){
        const TonnetzSources index(doc,view);
        const ChordVoice v{cents+bend+19.,cents,&t,1,19.};
        return tonnetzPosition(g,&index,v,Note{},index.origin,view.tolerance);
    };
    check(project(tuning,tuning.at(1)).kind==P::HigherPrime,"11/9 mislabelled as 625/512");
    view.tolerance=100.;
    check(project(tuning,tuning.at(-2)).kind==P::HigherPrime,"7/4 collapsed to a five-limit point");
    const auto outer=project(tuning,tuning.at(6));
    check(outer.kind==P::Exact && outer.cell==Cell{5,0},"243/128 must not alias 256/135");
    check(TonnetzGrid::ratioLabel(outer.cell)=="243/128","Wrong outer label");
    check(project(tuning,tuning.at(-1)).cell==outer.cell,"Negative degree cycle");
    view.tolerance=2.5;
    const auto bent=project(tuning,tuning.at(2),1.);
    check(bent.kind==P::Pitch && std::abs(bent.error-1.)<1e-8,"Bend used stale spelling");
    const auto moved=project(tuning,tuning.at(5),tuning.at(4)-tuning.at(5));
    check(moved.kind==P::Pitch && moved.cell==Cell{1,0},"Bend did not follow actual pitch");
    view.notation=1;
    view.offset="7/4";
    const auto cancelled=project(tuning,tuning.at(3));
    check(cancelled.kind==P::Exact && cancelled.cell==Cell{1,0},"Common prime 7 did not cancel");
    view.notation=2;
    view.offset="-2, 0, 0, 1";
    check(project(tuning,tuning.at(3)).cell==cancelled.cell,"Monzo origin disagrees with ratio");
    view={};
    view.edo=0;
    auto bounded=scale;
    bounded.structure=ScaleStructure::Finite;
    bounded.intervals={"11/9","243/128"};
    bounded.pitchIds={0,1,2};
    const ChordTuning set(bounded,12,440);
    check(project(set,set.at(2)).cell==outer.cell,"Last finite pitch used as period");
    check(project(set,set.at(1)).kind==P::HigherPrime,"Unbounded approximation in a finite set");
    const ChordTuning triple(TuningScale{"scala","3:1",{"5/4","3/1"}},12,440);
    const auto tri=project(triple,triple.at(-1));
    check(tri.kind==P::Exact && tri.cell==Cell{-1,1},"Non-octave period folded to 2/1");
    const ChordTuning tiny(TuningScale{"scala","Small period",{"1025/1024"}},12,440);
    check(project(tiny,tiny.at(1025)).kind==P::HigherPrime,"Prime 41 lost after repeated periods");
    const ChordTuning comma(TuningScale{"scala","Small period",{"32805/32768"}},12,440);
    check(project(comma,comma.at(-1025)).cell==Cell{-8200,-1025},"5-limit period coordinates lost");
    auto &notes=doc.patterns.front().notes;
    notes.resize(3);
    for(int i=0;i<3;++i)notes[i].id=std::to_string(i);
    notes[0].pitch=Pitch::relative(-900.);
    notes[1].pitch=Pitch::relative(-900.+1200.*std::log2(7./4));
    notes[1].pitchLinks.push_back({"0",{{{7,4}}}});
    notes[2].pitch=Pitch::relative(-900.+1200.*std::log2(3./2));
    notes[2].pitchLinks.push_back({"1",{{{3,7},{2,1}}}});
    const TonnetzSources links(doc,view);
    const auto hit=[&](int i){
        const auto c=1200.*notes[i].pitch.value;
        return tonnetzPosition(g,&links,{c,c,nullptr,1},notes[i],links.origin,100.);
    };
    check(hit(1).kind==P::HigherPrime && hit(2).kind==P::Exact && hit(2).cell==Cell{1,0},"Link product");
    const auto y=1200.*std::log2(11./9);
    view.note=9;
    const TonnetzSources a4(doc,view);
    Note stored;
    stored.pitch.exactRatio=Ratio{"11","9"};
    check(tonnetzPosition(g,&a4,{y,y,nullptr,1},stored,0.,100.).kind==P::HigherPrime,"A4 exact ratio ignored");
    check(tonnetzPosition(g,&a4,{0,0,nullptr,1},stored,0.,2.5).kind==P::Pitch,"Stale ratio trusted");
    check(tonnetzPosition(g,&a4,{y,y,nullptr,1},Note{},0.,2.5).kind==P::Pitch,"Unknown Hz declared exact");
}
}
int main() {
    try {
        recognition();
        independentVals();
        pure();
        cycles();
        std::cout<<"Tonnetz: EDO 1..8192, axis periods, components, JI provenance and bends passed\n";
    }catch(const std::exception &error){
        std::cerr<<error.what()<<'\n';
        return 1;
    }
}
