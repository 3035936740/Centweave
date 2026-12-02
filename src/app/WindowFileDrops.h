// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include "gui/Gui.h"
#include <SDL3/SDL_events.h>
#include <SDL3/SDL_init.h>
#include <array>
#include <utility>

#ifdef _WIN32
extern "C" bool CW_WindowsOleDropAlt(SDL_WindowID, bool *);
#endif

namespace cw {
class WindowDropModifiers {
public:
    WindowDropModifiers(SDL_WindowID window, bool (*fallbackAlt)())
        :window_(window),fallbackAlt_(fallbackAlt),watching_(SDL_AddEventWatch(observe,this)){}
    ~WindowDropModifiers(){if(watching_)SDL_RemoveEventWatch(observe,this);}
    WindowDropModifiers(const WindowDropModifiers &)=delete;
    WindowDropModifiers &operator=(const WindowDropModifiers &)=delete;

    std::optional<bool> take(Uint64 timestamp) {
        while(read_!=write_ && drops_[read_%drops_.size()].timestamp<timestamp)++read_;
        if(read_==write_ || drops_[read_%drops_.size()].timestamp!=timestamp)return {};
        const auto alt=drops_[read_%drops_.size()].alt;
        ++read_;
        return alt;
    }

private:
    static bool SDLCALL observe(void *userdata, SDL_Event *event) {
        auto &self=*static_cast<WindowDropModifiers *>(userdata);
        if(event->type!=SDL_EVENT_DROP_COMPLETE || event->drop.windowID!=self.window_ || !SDL_IsMainThread())
            return true;
        bool alt=false;
#ifdef _WIN32
        if(!CW_WindowsOleDropAlt(self.window_,&alt))
#endif
            alt=self.fallbackAlt_();

        if(self.write_-self.read_==self.drops_.size())++self.read_;
        self.drops_[self.write_%self.drops_.size()]={event->drop.timestamp,alt};
        ++self.write_;
        return true;
    }
    struct Drop {Uint64 timestamp;bool alt;};
    SDL_WindowID window_;
    bool (*fallbackAlt_)();
    bool watching_;
    std::array<Drop,256> drops_{};
    std::size_t read_=0,write_=0;
};

// SDL can deliver a single drag over several event batches.
class WindowFileDrops {
    SDL_WindowID window_;
    std::vector<gui::FileDrop> pending_,ready_;
    std::uint64_t serial_=0, active_=0;
public:
    explicit WindowFileDrops(SDL_WindowID window):window_(window){}
    static bool hasUsableGeometry(int width,int height,int pixelWidth,int pixelHeight) noexcept {
        return width>0 && height>0 && pixelWidth>0 && pixelHeight>0;
    }
    std::vector<gui::FileDrop> take(int width,int height,int pixelWidth,int pixelHeight){
        if(!hasUsableGeometry(width,height,pixelWidth,pixelHeight))return {};
        return std::exchange(ready_,{});
    }
    void receive(const SDL_DropEvent &event,std::optional<bool> alt={}){
        if(event.windowID!=window_)return;
        switch(event.type){
        case SDL_EVENT_DROP_BEGIN:
            pending_.clear();
            active_=++serial_;
            break;
        case SDL_EVENT_DROP_FILE:
            if(event.data){
                auto &target=active_?pending_:ready_;
                target.push_back({event.data,{event.x,event.y},active_});
            }
            break;
        case SDL_EVENT_DROP_COMPLETE:
            for(auto &drop:pending_){
                drop.altAtDrop=alt;
                ready_.push_back(std::move(drop));
            }
            pending_.clear();
            active_=0;
            break;
        default:break;
        }
    }
};
} // namespace cw
