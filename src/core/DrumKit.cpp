// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "core/DrumKit.h"
#include <nlohmann/json.hpp>
#include <algorithm>
#include <cmath>
#include <stdexcept>

namespace cw {
namespace {
using Json=nlohmann::json;
constexpr std::size_t stateLimit=2*1024*1024;
bool inRange(double v,double lo,double hi) {return std::isfinite(v) && v>=lo && v<=hi;}
int integer(const Json &value,int lo,int hi) {
    if(!value.is_number_integer() || value<lo || value>hi)
        throw std::invalid_argument("Invalid drum kit integer");
    return value.get<int>();
}
double number(const Json &value) {
    if(!value.is_number())throw std::invalid_argument("Invalid drum pad setting");
    return value.get<double>();
}
bool validText(const std::string &s,std::size_t size) {
    return s.size()<=size && s.find_first_of("\r\n\0",0,3)==std::string::npos;
}
}
DrumKit::DrumKit() {
    constexpr int notes[padCount]={36,38,39,42, 46,41,43,45, 48,50,49,51, 37,40,44,53,
                                  35,47,52,54, 55,56,57,58, 59,60,61,62, 63,64,65,66};
    for(int i=0;i<padCount;++i)pads[i].key=notes[i];
}
DrumKit exampleDrumKit() {
    DrumKit kit;
    constexpr const char *names[]={"Kick","Snare","Clap","Closed Hat","Open Hat"};
    constexpr const char *files[]={"Kick1","Snare1","Clap1","Hihat1","Hihat2"};
    for(int i=0;i<5;++i){
        auto &pad=kit.pads[i];
        pad.name=names[i];
        pad.layers[0].asset=std::string("resources/samples/One-Shots/")+files[i]+".wav";
        if(i>=3)pad.choke=1;
    }
    return kit;
}
bool DrumPad::assigned() const noexcept {
    return std::any_of(layers.begin(),layers.end(),[](const DrumLayer &l){return !l.asset.empty();});
}
int DrumPad::layerFor(int velocity) const noexcept {
    int first=-1, best=-1;
    for(int i=0;i<int(layers.size());++i){
        const auto &l=layers[i];
        if(l.asset.empty())continue;
        if(first<0 || l.firstVelocity<layers[first].firstVelocity)first=i;
        if(l.firstVelocity<=velocity && (best<0 || l.firstVelocity>layers[best].firstVelocity))best=i;
    }
    return best<0?first:best;
}
int DrumKit::padFor(int key) const noexcept {
    for(int i=0;i<padCount;++i)if(pads[i].key==key)return i;
    return -1;
}
void DrumKit::map(int pad,int key) {
    if(pad<0 || pad>=padCount || key<0 || key>127)throw std::invalid_argument("Invalid drum pad key");
    const int other=padFor(key);
    if(other>=0)pads[other].key=pads[pad].key;
    pads[pad].key=key;
}
void validateDrumKit(const DrumKit &kit) {
    if(!validText(kit.name,256))throw std::invalid_argument("Invalid drum kit name");
    std::array<bool,128> used{};
    for(const auto &p:kit.pads){
        if(p.key<0 || p.key>127 || used[p.key] || !validText(p.name,256) || p.choke<0 || p.choke>16 ||
           !inRange(p.gain,0,4) || !inRange(p.pan,-1,1) || !inRange(p.cents,-4800,4800) ||
           !inRange(p.attack,0,30) || !inRange(p.decay,0,30) || !inRange(p.sustain,0,1) || !inRange(p.release,0,30))
            throw std::invalid_argument("Invalid drum pad settings");
        used[p.key]=true;
        int previous=0;
        for(const auto &l:p.layers){
            if(!validText(l.asset,8192) || l.firstVelocity<=previous || l.firstVelocity>127)
                throw std::invalid_argument("Invalid drum pad layer");
            previous=l.firstVelocity;
        }
    }
}
DrumKit readDrumKit(const std::string &state) {
    if(state.empty())return exampleDrumKit();
    if(state.size()>stateLimit)throw std::invalid_argument("Drum kit is too large");
    const auto j=Json::parse(state);
    if(j.at("type")!="centweave-drum-kit" || integer(j.at("version"),1,1)!=1 ||
       !j.at("pads").is_array() || j.at("pads").size()!=DrumKit::padCount)
        throw std::invalid_argument("Unsupported drum kit");
    DrumKit kit;
    kit.name=j.at("name").get<std::string>();
    int index=0;
    for(const auto &v:j.at("pads")){
        auto &p=kit.pads[index++];
        p.key=integer(v.at("key"),0,127);p.name=v.at("name").get<std::string>();
        p.gain=number(v.at("gain"));p.pan=number(v.at("pan"));p.cents=number(v.at("cents"));
        p.attack=number(v.at("attack"));p.decay=number(v.at("decay"));
        p.sustain=number(v.at("sustain"));p.release=number(v.at("release"));
        p.choke=integer(v.at("choke"),0,16);p.muted=v.at("muted").get<bool>();
        p.solo=v.at("solo").get<bool>();p.oneShot=v.at("oneShot").get<bool>();
        const auto &layers=v.at("layers");
        if(!layers.is_array() || layers.size()!=p.layers.size())throw std::invalid_argument("Invalid drum pad layers");
        int n=0;
        for(const auto &layer:layers)p.layers[n++]={layer.at("asset").get<std::string>(),integer(layer.at("velocity"),1,127)};
    }
    validateDrumKit(kit);return kit;
}
std::string writeDrumKit(const DrumKit &kit) {
    validateDrumKit(kit);
    auto pads=Json::array();
    for(const auto &p:kit.pads){
        auto layers=Json::array();
        for(const auto &l:p.layers)layers.push_back({{"asset",l.asset},{"velocity",l.firstVelocity}});
        pads.push_back({{"key",p.key},{"name",p.name},{"gain",p.gain},{"pan",p.pan},{"cents",p.cents},
            {"attack",p.attack},{"decay",p.decay},{"sustain",p.sustain},{"release",p.release},
            {"choke",p.choke},{"muted",p.muted},{"solo",p.solo},{"oneShot",p.oneShot},{"layers",std::move(layers)}});
    }
    auto state=Json{{"type","centweave-drum-kit"},{"version",1},{"name",kit.name},{"pads",std::move(pads)}}.dump();
    if(state.size()>stateLimit)throw std::invalid_argument("Drum kit is too large");
    return state;
}
const DrumKit &drumKitView(const std::string &state) {
    struct Cache {std::string state; DrumKit kit=exampleDrumKit();};
    thread_local Cache cache;
    if(cache.state!=state){
        auto next=readDrumKit(state);
        cache.state=state;
        cache.kit=std::move(next);
    }
    return cache.kit;
}
}
