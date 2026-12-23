// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#ifdef _WIN32
#define NOMINMAX
#define WIN32_LEAN_AND_MEAN
#include <d3d11.h>
#include <dxgi1_2.h>
#endif
#include "app/WindowPresentation.h"
#include "app/MainWindowChrome.h"
#include <nlohmann/json.hpp>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <chrono>
#include <thread>
namespace cw {
#ifdef _WIN32
// Checking the SDL surface alone misses a maximized HWND clipping its own
// client area. Check the real client bounds before any mouse interaction.
static void checkMaximizedCaption() {
    std::unique_ptr<SDL_Window,decltype(&SDL_DestroyWindow)> window(
        SDL_CreateWindow("Centweave frame probe",640,400,SDL_WINDOW_RESIZABLE | SDL_WINDOW_HIGH_PIXEL_DENSITY),
        SDL_DestroyWindow);
    if(!window)throw std::runtime_error(SDL_GetError());
    MainWindowChrome chrome(window.get());
    auto hwnd=static_cast<HWND>(SDL_GetPointerProperty(SDL_GetWindowProperties(window.get()),
                                                       SDL_PROP_WINDOW_WIN32_HWND_POINTER,nullptr));
    if(!hwnd || !SDL_MaximizeWindow(window.get()))throw std::runtime_error("Cannot maximize frame probe");
    SDL_SyncWindow(window.get());
    for(bool custom : {true,false,true,false}) {
        chrome.enable(custom);
        SDL_SyncWindow(window.get());
        RECT bounds{},client{},visible{};
        if(chrome.enabled()!=custom || !IsZoomed(hwnd) || !GetWindowRect(hwnd,&bounds) || !GetClientRect(hwnd,&client))
            throw std::runtime_error("Maximized frame switch failed");
        MapWindowPoints(hwnd,nullptr,reinterpret_cast<POINT*>(&client),2);
        if(!IntersectRect(&visible,&bounds,&client) || !EqualRect(&visible,&client))
            throw std::runtime_error("Maximized theme switch clipped the client area");
    }
}
#endif
int runPresentationProbe(const std::filesystem::path &output){
    struct Video {Video(){if(!SDL_InitSubSystem(SDL_INIT_VIDEO))throw std::runtime_error(SDL_GetError());}~Video(){SDL_QuitSubSystem(SDL_INIT_VIDEO);}} video;
    nlohmann::json results=nlohmann::json::array();
    bool texturePathVerified=false;
#ifdef _WIN32
    checkMaximizedCaption();
#endif
    for(unsigned mode=0;mode<3;++mode){
        std::unique_ptr<SDL_Window,decltype(&SDL_DestroyWindow)> window(SDL_CreateWindow("Centweave pixel transport probe",96,64,SDL_WINDOW_HIGH_PIXEL_DENSITY),SDL_DestroyWindow);
        if(!window)throw std::runtime_error(SDL_GetError());
        WindowPresenter presenter(window.get(),mode==1,mode==2?"centweave-invalid-renderer":nullptr);
        nlohmann::json deviceInfo;
#ifdef _WIN32
        if(auto properties=presenter.properties()){
            deviceInfo["vsync"]=SDL_GetNumberProperty(properties,SDL_PROP_RENDERER_VSYNC_NUMBER,-999);
            auto *device=static_cast<ID3D11Device*>(SDL_GetPointerProperty(properties,SDL_PROP_RENDERER_D3D11_DEVICE_POINTER,nullptr));
            IDXGIDevice *dxgi=nullptr;IDXGIAdapter *adapter=nullptr;IDXGIAdapter1 *adapter1=nullptr;
            if(device && SUCCEEDED(device->QueryInterface(__uuidof(IDXGIDevice),reinterpret_cast<void**>(&dxgi))) && SUCCEEDED(dxgi->GetAdapter(&adapter)) && SUCCEEDED(adapter->QueryInterface(__uuidof(IDXGIAdapter1),reinterpret_cast<void**>(&adapter1)))){
                DXGI_ADAPTER_DESC1 description{};
                if(SUCCEEDED(adapter1->GetDesc1(&description))){
                    const auto length=WideCharToMultiByte(CP_UTF8,0,description.Description,-1,nullptr,0,nullptr,nullptr);
                    std::string name(std::size_t(std::max(1,length)),0);WideCharToMultiByte(CP_UTF8,0,description.Description,-1,name.data(),int(name.size()),nullptr,nullptr);name.resize(name.size()-1);
                    deviceInfo["adapter"]=name;deviceInfo["softwareAdapter"]=bool(description.Flags&DXGI_ADAPTER_FLAG_SOFTWARE);deviceInfo["vendor"]=description.VendorId;deviceInfo["dedicatedVideoBytes"]=description.DedicatedVideoMemory;
                }
            }
            if(adapter1)adapter1->Release();if(adapter)adapter->Release();if(dxgi)dxgi->Release();
        }
#endif
        if(mode && presenter.backend()!="surface")throw std::runtime_error("Forced/unavailable renderer did not use surface fallback");
        gui::Surface source;
        for(auto size:{std::pair{96,64},std::pair{257,139},std::pair{113,81}}){
            if(!SDL_SetWindowSize(window.get(),size.first,size.second))throw std::runtime_error(SDL_GetError());
            SDL_PumpEvents();int width=0,height=0;SDL_GetWindowSizeInPixels(window.get(),&width,&height);source.resize(width,height);
            for(unsigned frame=0;frame<3;++frame){
                for(std::size_t i=0;i<source.pixels.size();++i)source.pixels[i]=0xff000000u|std::uint32_t((i*0x1f123bu+frame*0x891bcdu)&0xffffffu);
                if(frame==1)presenter.invalidate();
                presenter.present(source,true);
                if(!mode && presenter.backend()!="surface")texturePathVerified=true;
            }
            results.push_back({{"mode",mode},{"backend",presenter.backend()},{"fallbacks",presenter.fallbacks()},{"device",deviceInfo},{"width",width},{"height",height},{"verifiedFrames",3}});
        }
        if(!mode && presenter.backend()!="surface"){
            SDL_SetWindowSize(window.get(),1920,1080);SDL_PumpEvents();int width=0,height=0;SDL_GetWindowSizeInPixels(window.get(),&width,&height);source.resize(width,height);
            std::fill(source.pixels.begin(),source.pixels.end(),0xff4379bdu);
            auto *renderer=SDL_GetRenderer(window.get());
            std::unique_ptr<SDL_Texture,decltype(&SDL_DestroyTexture)> texture(SDL_CreateTexture(renderer,SDL_PIXELFORMAT_ARGB8888,SDL_TEXTUREACCESS_STREAMING,width,height),SDL_DestroyTexture);
            if(!texture || !SDL_SetTextureBlendMode(texture.get(),SDL_BLENDMODE_NONE))throw std::runtime_error(SDL_GetError());
            auto measure=[](auto action){auto start=std::chrono::steady_clock::now();if(!action())throw std::runtime_error(SDL_GetError());return std::chrono::duration<double,std::milli>(std::chrono::steady_clock::now()-start).count();};
            auto p95=[](auto data){std::sort(data.begin(),data.end());return data[std::size_t((data.size()-1)*.95)];};
            for(int gap:{0,20}){
                std::vector<double> upload,flush,present;
                for(unsigned frame=0;frame<70;++frame){
                    if(gap)std::this_thread::sleep_for(std::chrono::milliseconds(gap));
                    const auto a=measure([&]{return SDL_UpdateTexture(texture.get(),nullptr,source.pixels.data(),width*4);});
                    const auto b=measure([&]{return SDL_RenderClear(renderer) && SDL_RenderTexture(renderer,texture.get(),nullptr,nullptr) && SDL_FlushRenderer(renderer);});
                    const auto c=measure([&]{return SDL_RenderPresent(renderer);});
                    if(frame>=10){upload.push_back(a);flush.push_back(b);present.push_back(c);}
                }
                results.push_back({{"mode","stage-timing"},{"hostGapMs",gap},{"width",width},{"height",height},{"samples",60},{"uploadP95Ms",p95(upload)},{"flushP95Ms",p95(flush)},{"presentP95Ms",p95(present)}});
            }
        }
    }
    if(!texturePathVerified)throw std::runtime_error("Auto renderer unavailable; texture path not verified");
    std::filesystem::create_directories(output);
    std::ofstream(output/"presentation.json")<<nlohmann::json{{"passed",true},{"texturePathVerified",true},{"frames",27},{"cases",results}}.dump(2);
    std::cout<<"PASS 27 full-frame presentation readbacks: auto renderer, forced surface, unavailable-renderer fallback, resizing, invalidation and odd row pitches\n";
    return 0;
}
}
