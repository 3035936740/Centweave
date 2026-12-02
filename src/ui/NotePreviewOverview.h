// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include "gui/Canvas.h"
#include <span>
namespace cw {
// Dense, noneditable rack thumbnails use one logical-pixel occupancy map.
// This deliberately snaps subpixel coverage to cells, rather than reproducing
// the old order-dependent accumulation of thousands of antialiased marks.
// Notes, Piano Roll coordinates, selection and playback are never modified.
inline bool buildPreviewOverview(std::span<const gui::Rect> rectangles,gui::Rect clip,std::vector<gui::Rect> &runs){
    runs.clear();if(rectangles.empty() || clip.empty())return true;
    float x0=1e9f,y0=1e9f,x1=-1e9f,y1=-1e9f;
    for(const auto &rectangle:rectangles){const auto r=rectangle.intersect(clip);if(r.empty())continue;
        if(!std::isfinite(r.x) || !std::isfinite(r.y) || !std::isfinite(r.right()) || !std::isfinite(r.bottom()) || std::abs(r.x)>1e6f || std::abs(r.y)>1e6f || std::abs(r.right())>1e6f || std::abs(r.bottom())>1e6f)return false;
        x0=std::min(x0,std::floor(r.x));y0=std::min(y0,std::floor(r.y));x1=std::max(x1,std::ceil(r.right()));y1=std::max(y1,std::ceil(r.bottom()));
    }
    if(x0>=x1 || y0>=y1)return true;
    const int width=int(x1-x0),height=int(y1-y0);
    if(width>16384 || height>256)return false; // Bounded derived data; keep original geometry otherwise.
    std::vector<std::uint8_t> cells(std::size_t(width)*height);
    for(const auto &rectangle:rectangles){const auto r=rectangle.intersect(clip);if(r.empty())continue;
        const int left=int(std::floor(r.x)-x0),right=int(std::ceil(r.right())-x0),top=int(std::floor(r.y)-y0),bottom=int(std::ceil(r.bottom())-y0);
        for(int y=top;y<bottom;++y)std::fill(cells.begin()+std::ptrdiff_t(std::size_t(y)*width+left),cells.begin()+std::ptrdiff_t(std::size_t(y)*width+right),1);
    }
    for(int y=0;y<height;++y)for(int x=0;x<width;){
        if(!cells[std::size_t(y)*width+x]){++x;continue;}
        const int first=x;while(x<width && cells[std::size_t(y)*width+x])++x;
        runs.push_back({x0+first,y0+y,float(x-first),1});
    }
    return true;
}
}
