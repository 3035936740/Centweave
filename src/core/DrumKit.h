// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include <array>
#include <string>

namespace cw {
struct DrumLayer {
    std::string asset;
    int firstVelocity = 1;
    bool operator==(const DrumLayer &) const = default;
};
struct DrumPad {
    int key = 36;
    std::string name;
    std::array<DrumLayer,4> layers{{{{},1},{{},33},{{},65},{{},97}}};
    double gain=1, pan=0, cents=0;
    double attack=0, decay=0, sustain=1, release=.04;
    int choke=0;
    bool muted=false, solo=false, oneShot=true;
    bool operator==(const DrumPad &) const = default;
    bool assigned() const noexcept;
    int layerFor(int velocity) const noexcept;
};
struct DrumKit {
    static constexpr int bankSize=16, padCount=32;
    std::string name="Example";
    std::array<DrumPad,padCount> pads;
    DrumKit();
    int padFor(int key) const noexcept;
    // Swapping rather than unbinding keeps both pads accessible.
    void map(int pad,int key);
    bool operator==(const DrumKit &) const = default;
};
DrumKit exampleDrumKit();
void validateDrumKit(const DrumKit &);
DrumKit readDrumKit(const std::string &state);
std::string writeDrumKit(const DrumKit &);
// Cached on the calling thread until the next look-up. Never called by render().
const DrumKit &drumKitView(const std::string &state);

template<class Visit> void forEachDrumAsset(std::string &state,Visit visit) {
    auto kit=readDrumKit(state);
    for(auto &pad:kit.pads)for(auto &layer:pad.layers)
        if(!layer.asset.empty())visit(layer.asset);
    state=writeDrumKit(kit);
}
}
