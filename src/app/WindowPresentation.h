// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include "app/SoftwarePresentation.h"
#include <cstring>
#include <memory>
#include <string>
namespace cw {
// GUI-owner transport for the existing CPU raster. Texture/renderer failures
// release GPU resources before returning to the original window-surface path.
class WindowPresenter {
    SDL_Window *window_;
    std::unique_ptr<SDL_Renderer,decltype(&SDL_DestroyRenderer)> renderer_{nullptr,SDL_DestroyRenderer};
    std::unique_ptr<SDL_Texture,decltype(&SDL_DestroyTexture)> texture_{nullptr,SDL_DestroyTexture};
    int width_=0,height_=0;
    unsigned fallbacks_=0;
    std::string backend_="surface";
    void prepareLegacySurface(){
        if(SDL_WindowHasSurface(window_))return;
        // SDL may otherwise implement GetWindowSurface through another GPU
        // renderer. Keep a genuine compatibility path after a device failure.
        // Only the GUI owner creates windows; restore the process hint before
        // returning to event/plugin handling.
        const auto *hint=SDL_GetHint(SDL_HINT_FRAMEBUFFER_ACCELERATION);
        const bool hadHint=hint!=nullptr;const std::string previous=hint?hint:"";
        SDL_SetHintWithPriority(SDL_HINT_FRAMEBUFFER_ACCELERATION,"0",SDL_HINT_OVERRIDE);
        SDL_GetWindowSurface(window_);
        if(hadHint)SDL_SetHintWithPriority(SDL_HINT_FRAMEBUFFER_ACCELERATION,previous.c_str(),SDL_HINT_OVERRIDE);
        else SDL_ResetHint(SDL_HINT_FRAMEBUFFER_ACCELERATION);
    }
    bool submit(gui::Surface &surface){
        if(!texture_ || width_!=surface.width || height_!=surface.height){
            std::unique_ptr<SDL_Texture,decltype(&SDL_DestroyTexture)> next(SDL_CreateTexture(renderer_.get(),SDL_PIXELFORMAT_ARGB8888,SDL_TEXTUREACCESS_STREAMING,surface.width,surface.height),SDL_DestroyTexture);
            if(!next || !SDL_SetTextureBlendMode(next.get(),SDL_BLENDMODE_NONE) || !SDL_SetTextureScaleMode(next.get(),SDL_SCALEMODE_NEAREST))return false;
            texture_=std::move(next);width_=surface.width;height_=surface.height;
        }
        return SDL_UpdateTexture(texture_.get(),nullptr,surface.pixels.data(),surface.width*4) &&
            SDL_SetRenderDrawColor(renderer_.get(),0,0,0,255) && SDL_RenderClear(renderer_.get()) && SDL_RenderTexture(renderer_.get(),texture_.get(),nullptr,nullptr);
    }
    void verifyPixels(const gui::Surface &source){
        std::unique_ptr<SDL_Surface,decltype(&SDL_DestroySurface)> read(renderer_?SDL_RenderReadPixels(renderer_.get(),nullptr):nullptr,SDL_DestroySurface);
        auto *image=renderer_?read.get():SDL_GetWindowSurface(window_);
        if(!image)throw std::runtime_error(SDL_GetError());
        std::unique_ptr<SDL_Surface,decltype(&SDL_DestroySurface)> converted(SDL_ConvertSurface(image,SDL_PIXELFORMAT_ARGB8888),SDL_DestroySurface);
        if(!converted || converted->w!=source.width || converted->h!=source.height)throw std::runtime_error("Presentation readback dimensions differ");
        if(!SDL_LockSurface(converted.get()))throw std::runtime_error(SDL_GetError());
        bool equal=true;
        for(int row=0;row<source.height && equal;++row)equal=std::memcmp(static_cast<const char*>(converted->pixels)+std::size_t(row)*converted->pitch,source.pixels.data()+std::size_t(row)*source.width,std::size_t(source.width)*4)==0;
        SDL_UnlockSurface(converted.get());
        if(!equal)throw std::runtime_error("Presentation readback differs from CPU pixels");
    }
public:
    explicit WindowPresenter(SDL_Window *window,bool softwareOnly=true,const char *rendererName=nullptr):window_(window){
        if(!softwareOnly){
            if(SDL_WindowHasSurface(window_))SDL_DestroyWindowSurface(window_);
            renderer_.reset(SDL_CreateRenderer(window_,rendererName));
            if(renderer_){
                const auto *name=SDL_GetRendererName(renderer_.get());
                if(name && std::strcmp(name,"software")==0){renderer_.reset();++fallbacks_;}
                else{backend_=name?name:"renderer";SDL_SetRenderVSync(renderer_.get(),0);}
            }
            else ++fallbacks_;
        }
    }
    void invalidate(){texture_.reset();width_=height_=0;}
    const std::string &backend()const{return backend_;}
    unsigned fallbacks()const{return fallbacks_;}
    SDL_PropertiesID properties()const{return renderer_?SDL_GetRendererProperties(renderer_.get()):0;}
    void present(gui::Surface &surface,bool verify=false){
        if(renderer_){
            if(submit(surface)){
                if(verify)verifyPixels(surface); // Never hide a readback mismatch by falling back.
                if(SDL_RenderPresent(renderer_.get()))return;
            }
            invalidate();renderer_.reset();backend_="surface";++fallbacks_;
        }
        prepareLegacySurface();presentSoftwareFrame(window_,surface);
        if(verify)verifyPixels(surface);
    }
};
}
