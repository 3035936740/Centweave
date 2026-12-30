// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include <cstddef>
#include <numeric>
#include <utility>
#include <vector>

namespace cw {
// Connectivity is shared, edge eligibility differs for sound and spelling.
struct LinkComponents {
    std::vector<std::size_t> parent,size;
    explicit LinkComponents(std::size_t n):parent(n),size(n,1) {std::iota(parent.begin(),parent.end(),0);}
    std::size_t root(std::size_t i) {
        while(parent[i]!=i){parent[i]=parent[parent[i]];i=parent[i];}
        return i;
    }
    bool join(std::size_t a,std::size_t b) {
        a=root(a);b=root(b);
        if(a==b)return false;
        if(size[a]<size[b])std::swap(a,b);
        parent[b]=a;size[a]+=size[b];
        return true;
    }
};
}
