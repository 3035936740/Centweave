// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include <algorithm>
#include <array>
#include <cmath>
#include <compare>
#include <cstdint>
#include <numeric>
#include <stdexcept>
#include <string>
#include <vector>

namespace cw {
// Pitch classes and their representatives are independent of zoom, playback
// order and the visible rectangle. The two generators point right and up-right.
struct TonnetzGrid {
    struct Point {
        int i=0,j=0;
        auto operator<=>(const Point &) const = default;
        int radius() const {return std::max({std::abs(i),std::abs(j),std::abs(i+j)});}
    };
    struct Node {Point p; int layer; std::string label; double cents;};
    struct Match {int node=-1; double error=0; bool ambiguous=false;};
    int edo,a=0,b=0,layers=1;
    std::vector<Node> nodes;
    int radius=1;
    static constexpr int pitchSearchRadius=4;
    static constexpr std::array<Point,6> directions{{{1,0},{0,1},{-1,1},{-1,0},{0,-1},{1,-1}}};
    static Point patent(int n) {
        // The 3/2 and 5/4 axes come from one Val. Their difference must
        // not be rounded independently, including for a custom Val.
        return {int(std::lround(n*std::log2(3.)))-n,int(std::lround(n*std::log2(5.)))-2*n};
    }
    explicit TonnetzGrid(int divisions):TonnetzGrid(divisions,patent(divisions)) {}
    TonnetzGrid(int divisions,Point axes):edo(divisions),a(axes.i),b(axes.j) {
        if(edo<0)throw std::invalid_argument("Resolve the Tonnetz tuning first");
        generate();
        for(const auto &v:nodes)radius=std::max(radius,v.p.radius());
    }
    // The EDO pitch class at any tile, including negative and repeated cells.
    // Layer l is the coset l + <a,b>. A single-axis orbit can be much smaller.
    int degree(int layer,int i,int j) const {
        if(!edo || layer<0 || layer>=layers)return -1;
        const int r=int((layer+std::int64_t(i)*a+std::int64_t(j)*b)%edo);
        return r<0?r+edo:r;
    }
    int cycle(int step) const {return edo?edo/std::gcd(edo,step):0;}
    static double classCents(Point p) {
        const double octaves=p.i*std::log2(3.)+p.j*std::log2(5.);
        return 1200.*(octaves-std::floor(octaves));
    }
    static std::string ratioLabel(Point p) {
        // Keep large coordinates exact without overflowing the displayed ratio.
        if(p.radius()>24)return "("+std::to_string(p.i)+","+std::to_string(p.j)+")";
        std::uint64_t n=1,d=1;
        for(int k=0;k<std::abs(p.i);++k)(p.i>0?n:d)*=3;
        for(int k=0;k<std::abs(p.j);++k)(p.j>0?n:d)*=5;
        while(n<d)n*=2;
        while(n>=2*d)d*=2;
        return std::to_string(n)+"/"+std::to_string(d);
    }
private:
    void generate(){
        if(!edo){
            // Five-limit numerical matching has a declared, fixed domain.
            // No larger search for a closer proxy when the user zooms out.
            for(int i=-pitchSearchRadius;i<=pitchSearchRadius;++i)
                for(int j=-pitchSearchRadius;j<=pitchSearchRadius;++j){
                const Point p{i,j};
                if(p.radius()>pitchSearchRadius)continue;
                nodes.push_back({p,0,ratioLabel(p),classCents(p)});
            }
            return;
        }
        layers=std::gcd(edo,std::gcd(a,b));
        // Breadth-first traversal. All parents of a shell are processed
        // before its children so lexicographic ties are settled in time.
        nodes.resize(edo);
        std::vector<int> queue,depth(edo,-1);
        for(int layer=0;layer<layers;++layer){
            queue.push_back(layer);
            depth[layer]=0;
        }
        for(std::size_t k=0;k<queue.size();++k){
            const auto u=queue[k];
            auto &node=nodes[u];
            node.layer=u%layers;
            node.cents=1200.*u/edo;
            node.label=u?std::to_string(u):"1/1";
            for(auto [di,dj]:directions){
                const Point next{node.p.i+di,node.p.j+dj};
                const int v=degree(node.layer,next.i,next.j);
                if(depth[v]<0){
                    nodes[v].p=next;
                    queue.push_back(v);
                    depth[v]=depth[u]+1;
                }else if(depth[v]==depth[u]+1 && next<nodes[v].p)nodes[v].p=next;
            }
        }
    }
public:
    Match locate(double cents,double tolerance) const {
        if(!std::isfinite(cents) || !std::isfinite(tolerance) || tolerance<0.)return {};
        const double folded=std::remainder(cents,1200.);
        if(edo){
            const auto step=int(std::lround(folded*edo/1200.));
            const auto error=folded-1200.*step/edo;
            const bool tie=std::abs(std::abs(error)-600./edo)<1.e-8;
            return {!tie && std::abs(error)<=tolerance+1e-9?(step+edo)%edo:-1,error,tie};
        }
        Match best{-1,1200.,false};
        for(int n=0;n<int(nodes.size());++n){
            const double diff=std::remainder(folded-nodes[n].cents,1200.);
            if(std::abs(diff)<std::abs(best.error)-1e-8)best={n,diff,false};
            else if(std::abs(std::abs(diff)-std::abs(best.error))<=1e-8)best.ambiguous=true;
        }
        if(best.ambiguous || std::abs(best.error)>tolerance+1e-9)best.node=-1;
        return best;
    }
};
} // namespace cw
