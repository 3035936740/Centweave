// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include "gui/Canvas.h"
#include <SDL3/SDL.h>
#include <stdexcept>
namespace cw {
// Shared by the application and opt-in real-window performance probe.
inline void presentSoftwareFrame(SDL_Window *window,gui::Surface &surface){
    auto *target=SDL_GetWindowSurface(window);
    if(!target)throw std::runtime_error(SDL_GetError());
    auto *source=SDL_CreateSurfaceFrom(surface.width,surface.height,SDL_PIXELFORMAT_ARGB8888,surface.pixels.data(),surface.width*4);
    if(!source)throw std::runtime_error(SDL_GetError());
    const bool copied=SDL_BlitSurface(source,nullptr,target,nullptr);
    SDL_DestroySurface(source);
    if(!copied || !SDL_UpdateWindowSurface(window))throw std::runtime_error(SDL_GetError());
}
}
