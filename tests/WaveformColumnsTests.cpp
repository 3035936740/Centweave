// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "ui/WaveformColumns.h"
#include "instruments/sampler/SampleAsset.h"
#include <filesystem>
#include <iostream>
#include <stdexcept>
#include <vector>

int main(int argc,char **argv) try {
    if(argc!=2)throw std::invalid_argument("Expected a waveform fixture");
    const auto peaks=cw::SampleAsset::waveform(std::filesystem::path(argv[1]),1024);
    if(peaks.size()!=1024)throw std::runtime_error("No waveform");
    int checked=0;
    for(const double width:{3.75,42.3,234.,869.87,1000.55,1057.125,3000.,24115.})
        for(const bool reverse:{false,true})
            for(const double skip:{0.,width*.153}){
                const auto length=skip ? width*.71 : width;
                struct Column {double x,width;float peak;};
                std::vector<Column> reference;
                cw::waveformColumns(peaks,skip,length,skip,width,0,width,reverse,
                    [&](double x,double w,float p){reference.push_back({x,w,p});});
                if(reference.empty())throw std::runtime_error("No columns");
                if(!skip){
                    auto max=std::max_element(reference.begin(),reference.end(),[](auto a,auto b){return a.peak<b.peak;});
                    if(max->peak!=*std::max_element(peaks.begin(),peaks.end()))
                        throw std::runtime_error("A transient disappeared while zoomed out");
                }
                for(int frame=0;frame<127;++frame){
                    const double offset=frame*width/139.+.131;
                    const auto origin=73.-offset;
                    std::size_t cursor=0;
                    cw::waveformColumns(peaks,origin+skip,length,skip,width,73,583,reverse,
                        [&](double x,double w,float p){
                            while(cursor<reference.size() && reference[cursor].x<x-origin-1e-7)++cursor;
                            if(cursor==reference.size() || std::abs(reference[cursor].x+origin-x)>1e-7 ||
                               std::abs(reference[cursor].width-w)>1e-7 || p!=reference[cursor].peak)
                                throw std::runtime_error("Waveform moved relative to the sample");
                            ++checked;++cursor;
                        });
                }
            }
    if(checked<10000)throw std::runtime_error("Too few visible columns");
    std::cout<<"Stable columns "<<checked<<" at 8 zoom levels, forwards and reversed, trimmed and full\n";
    return 0;
}catch(const std::exception &e){std::cerr<<e.what()<<'\n';return 1;}
