// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "core/SpectralMask.h"
#include <algorithm>
#include <cmath>
#include <bit>
#include <iomanip>
#include <sstream>
#include <stdexcept>
namespace cw {
std::string spectralSourceFingerprint(int rate,std::span<const float> stereo){
    if(rate<8000 || rate>384000 || stereo.size()%2)throw std::invalid_argument("Invalid spectral source identity");
    std::uint64_t hash=14695981039346656037ull;auto byte=[&](unsigned value){hash^=value&255;hash*=1099511628211ull;};
    for(unsigned n=0;n<4;++n)byte(unsigned(rate)>>(n*8));
    for(auto sample:stereo){const auto bits=std::bit_cast<std::uint32_t>(sample);for(unsigned n=0;n<4;++n)byte(bits>>(n*8));}
    std::ostringstream out;out<<std::hex<<std::setfill('0')<<std::setw(16)<<hash;return out.str();
}
void validateSpectralMask(const SpectralMaskGrid &m){
    if(m.width<2 || m.height<2 || m.width>1024 || m.height>512 || std::uint64_t(m.width)*m.height>131072 || m.gain.size()!=std::size_t(m.width)*m.height || !std::isfinite(m.durationSeconds) || m.durationSeconds<=0 || m.durationSeconds>600 || !std::isfinite(m.minimumHz) || !std::isfinite(m.maximumHz) || m.minimumHz<=0 || m.maximumHz<=m.minimumHz || m.maximumHz>384000 || !std::isfinite(m.maximumHz/m.minimumHz) || m.maximumHz/m.minimumHz<1.000001)throw std::invalid_argument("Invalid spectral mask geometry");
    for(auto value:m.gain)if(value< -12000 || value>2400)throw std::invalid_argument("Invalid spectral mask gain");
}
void validateSpectralMaskEdit(const SpectralMaskEdit &m){
    validateSpectralMask(m.grid);
    if(m.id.empty() || m.asset.empty() || m.asset.size()>32768 || m.fingerprint.size()!=16 || m.fingerprint.find_first_not_of("0123456789abcdef")!=std::string::npos || m.sourceRate<8000 || m.sourceRate>384000 || m.sourceFrames<2 || m.sourceFrames>33554432 || m.fftSize<256 || m.fftSize>65536 || (m.fftSize&(m.fftSize-1)) || !std::isfinite(m.startSeconds) || m.startSeconds<0 || m.startSeconds>=double(m.sourceFrames)/m.sourceRate || m.grid.durationSeconds*m.sourceRate<2-1e-9 || m.grid.durationSeconds>double(m.sourceFrames)/m.sourceRate-m.startSeconds+1./m.sourceRate)throw std::invalid_argument("Invalid spectral mask source");
}
static void valueRange(int value){if(value< -12000 || value>2400)throw std::invalid_argument("Spectral mask gain must be -120 to +24 dB");}
void paintSpectralMask(SpectralMaskGrid &m,double x0,double y0,double x1,double y1,double rx,double ry,int value){
    validateSpectralMask(m);valueRange(value);
    for(auto coordinate:{x0,y0,x1,y1})if(!std::isfinite(coordinate) || coordinate<0 || coordinate>1)throw std::invalid_argument("Invalid spectral mask brush position");
    if(!std::isfinite(rx) || !std::isfinite(ry) || rx<=0 || ry<=0 || rx>64 || ry>64)throw std::invalid_argument("Invalid spectral mask brush radius");
    x0*=m.width-1;x1*=m.width-1;y0*=m.height-1;y1*=m.height-1;
    const auto steps=std::max(1u,unsigned(std::ceil(2*std::max(std::abs(x1-x0),std::abs(y1-y0)))));
    for(unsigned step=0;step<=steps;++step){const auto t=double(step)/steps,x=x0+(x1-x0)*t,y=y0+(y1-y0)*t;
        const auto left=std::max(0,int(std::floor(x-rx))),right=std::min(int(m.width)-1,int(std::ceil(x+rx))),bottom=std::max(0,int(std::floor(y-ry))),top=std::min(int(m.height)-1,int(std::ceil(y+ry)));
        for(int row=bottom;row<=top;++row)for(int col=left;col<=right;++col)if(std::pow((col-x)/rx,2)+std::pow((row-y)/ry,2)<=1)m.gain[std::size_t(row)*m.width+col]=std::int16_t(value);
    }
}
static void rectangle(const SpectralMaskGrid &m,unsigned x0,unsigned y0,unsigned x1,unsigned y1){if(x0>=x1 || y0>=y1 || x1>m.width || y1>m.height)throw std::invalid_argument("Invalid spectral mask selection");}
void fillSpectralMask(SpectralMaskGrid &m,unsigned x0,unsigned y0,unsigned x1,unsigned y1,int value){validateSpectralMask(m);valueRange(value);rectangle(m,x0,y0,x1,y1);for(auto y=y0;y<y1;++y)for(auto x=x0;x<x1;++x)m.gain[std::size_t(y)*m.width+x]=std::int16_t(value);}
void moveSpectralMask(SpectralMaskGrid &m,unsigned x0,unsigned y0,unsigned x1,unsigned y1,int dx,int dy){
    validateSpectralMask(m);rectangle(m,x0,y0,x1,y1);
    if(std::int64_t(x0)+dx<0 || std::int64_t(y0)+dy<0 || std::int64_t(x1)+dx>m.width || std::int64_t(y1)+dy>m.height)throw std::invalid_argument("Moved spectral selection is outside mask");
    auto before=m.gain;fillSpectralMask(m,x0,y0,x1,y1,0);
    for(auto y=y0;y<y1;++y)for(auto x=x0;x<x1;++x)m.gain[std::size_t(int(y)+dy)*m.width+unsigned(int(x)+dx)]=before[std::size_t(y)*m.width+x];
}
double spectralMaskGainDb(const SpectralMaskGrid &m,double seconds,double hz){
    if(!std::isfinite(seconds) || !std::isfinite(hz) || seconds<0 || seconds>=m.durationSeconds || hz<m.minimumHz || hz>m.maximumHz)return 0;
    const auto x=std::clamp(seconds/m.durationSeconds*m.width-.5,0.,double(m.width-1));
    const auto y=std::clamp(std::log(hz/m.minimumHz)/std::log(m.maximumHz/m.minimumHz)*m.height-.5,0.,double(m.height-1));
    const auto left=unsigned(x),bottom=unsigned(y),right=std::min(left+1,m.width-1),top=std::min(bottom+1,m.height-1);
    const auto a=m.gain[std::size_t(bottom)*m.width+left]*(1-(x-left))+m.gain[std::size_t(bottom)*m.width+right]*(x-left);
    const auto b=m.gain[std::size_t(top)*m.width+left]*(1-(x-left))+m.gain[std::size_t(top)*m.width+right]*(x-left);
    return (a*(1-(y-bottom))+b*(y-bottom))*.01;
}
}
