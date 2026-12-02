// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "core/NoteTimeIndex.h"
#include <iostream>
#include <random>
int main() {
    try {
        cw::NoteTimeIndex index;std::vector<cw::Note> notes;
        std::mt19937 random(17921);
        auto verify=[&] {
            index.sync(notes);
            if(index.sync(notes))throw std::runtime_error("Unchanged intervals rebuilt");
            for(int i=0;i<250;++i) {
                const double begin=int(random()%1200)-200,end=begin+(random()%80);
                std::vector<std::size_t> expected;
                for(std::size_t j=0;j<notes.size();++j)if(notes[j].start.value()<=end && notes[j].start.value()+notes[j].duration.value()>=begin)expected.push_back(j);
                if(index.query(begin,end)!=expected)throw std::runtime_error("Query differs from linear reference/order");
                expected.clear();for(std::size_t j=0;j<notes.size();++j)if(notes[j].start.value()>=begin && notes[j].start.value()<=end)expected.push_back(j);
                if(index.queryStarts(begin,end)!=expected)throw std::runtime_error("Start query differs from linear reference/order");
            }
        };
        for(int i=0;i<2000;++i){cw::Note n;n.id=std::to_string(i);n.start=cw::Beat::fromDouble(int(random()%1000)-100);n.duration=cw::Beat::fromDouble(random()%300);notes.push_back(n);}
        // Long sustained note begins outside every normal viewport.
        notes[0].start=cw::Beat::fromDouble(-10000);notes[0].duration=cw::Beat::fromDouble(20000);verify();
        const auto original=notes;
        notes[17].start=cw::Beat::fromDouble(921);notes[17].duration=cw::Beat::fromDouble(0);verify();
        std::reverse(notes.begin(),notes.end());verify();
        notes.erase(notes.begin()+20);verify();
        notes.push_back(original[0]);verify();
        notes=original;verify(); // Undo / project replacement.
        notes[0].pitch.value=431;notes[0].channelId="other";
        if(index.sync(notes))throw std::runtime_error("Non-time edit invalidated time geometry");
        notes.clear();verify();
        if(!index.query(5,4).empty() || !index.query(NAN,1).empty())throw std::runtime_error("Invalid range accepted");
        if(!index.queryStarts(5,4).empty() || !index.queryStarts(NAN,1).empty())throw std::runtime_error("Invalid start range accepted");
        for(unsigned i=0;i<100000;++i){cw::Note n;n.start=cw::Beat(i);n.duration=cw::Beat(200000);notes.push_back(n);}index.sync(notes);
        if(index.queryStarts(50000,50001)!=std::vector<std::size_t>{50000,50001})throw std::runtime_error("Long notes polluted start query");
        unsigned pixelCases=0;
        for(float grid:{37.25f,4096.f,16384.f})for(double first:{0.,50000.,1000000.})for(float width:{8.f,32.f,256.f})for(float offset:{-8.f,-7.9f,0.f,7.9f,8.f}){
            const auto xOf=[&](double beat){return grid+float(beat-first)*width;};const float mouse=xOf(50000)+offset;
            const double beat=first+(double(mouse)-grid)/width,margin=(9+std::abs(double(mouse)-grid)*1e-5)/width;
            std::vector<std::size_t> expected,actual;for(std::size_t i=0;i<notes.size();++i)if(std::abs(xOf(notes[i].start.value())-mouse)<8)expected.push_back(i);
            for(auto i:index.queryStarts(beat-margin,beat+margin))if(std::abs(xOf(notes[i].start.value())-mouse)<8)actual.push_back(i);
            if(actual!=expected)throw std::runtime_error("Velocity pixel boundary differs from full scan");++pixelCases;
        }
        std::cout<<"PASS "<<pixelCases<<" velocity pixel/zoom/scroll boundary cases against 100000-note linear scan\n";
        std::cout<<"PASS interval index matches linear scan after drag, reorder, deletion and undo\n";
        return 0;
    } catch(const std::exception &e){std::cerr<<e.what()<<'\n';return 1;}
}
