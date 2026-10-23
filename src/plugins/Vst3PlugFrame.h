// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include "plugins/NativeEditor.h"
#include <atomic>
#include <cstring>
#include <pluginterfaces/gui/iplugview.h>
namespace cw {
class Vst3PlugFrame final : public Steinberg::IPlugFrame {
public:
    std::atomic<Steinberg::uint32> refs{1};
    Steinberg::tresult PLUGIN_API queryInterface(const Steinberg::TUID id,void **out) override {
        if(!out) return Steinberg::kInvalidArgument;
        *out=nullptr;
        if(std::memcmp(id,Steinberg::IPlugFrame_iid,16) && std::memcmp(id,Steinberg::FUnknown_iid,16)) return Steinberg::kNoInterface;
        *out=static_cast<Steinberg::IPlugFrame *>(this);addRef();return Steinberg::kResultOk;
    }
    Steinberg::uint32 PLUGIN_API addRef() override {return ++refs;}
    Steinberg::uint32 PLUGIN_API release() override {return --refs;}
    Steinberg::IPlugView *view=nullptr;
    NativeEditor *editor=nullptr;
    DWORD thread=GetCurrentThreadId();
    bool constrainUserSize(int &width,int &height) {
        if(GetCurrentThreadId()!=thread || !view)return false;
        Steinberg::ViewRect rect{0,0,width,height};
        if(view->canResize()!=Steinberg::kResultOk) {
            if(view->getSize(&rect)!=Steinberg::kResultOk)return false;
        } else if(view->checkSizeConstraint(&rect)!=Steinberg::kResultOk) return false;
        const auto w=Steinberg::int64(rect.right)-rect.left,h=Steinberg::int64(rect.bottom)-rect.top;
        if(w<=0 || h<=0 || w>16384 || h>16384)return false;
        width=int(w);height=int(h);return true;
    }
    void bindUserResize() {
        if(!editor || !view)return;
        editor->setUserResizable(view->canResize()==Steinberg::kResultOk);
        editor->context=this;
        editor->constrain=[](void *owner,int &w,int &h){return static_cast<Vst3PlugFrame *>(owner)->constrainUserSize(w,h);};
        editor->resized=[](void *owner,int w,int h){
            auto &frame=*static_cast<Vst3PlugFrame *>(owner);
            if(!frame.constrainUserSize(w,h)) {
                Steinberg::ViewRect old{};
                if(frame.view && frame.view->getSize(&old)==Steinberg::kResultOk)
                    frame.editor->resizeClient(old.getWidth(),old.getHeight());
                return;
            }
            Steinberg::ViewRect rect{0,0,w,h};frame.resizeView(frame.view,&rect);
        };
    }
    void unbindUserResize() {
        if(editor){editor->context=nullptr;editor->constrain=nullptr;editor->resized=nullptr;}
    }
    Steinberg::tresult PLUGIN_API resizeView(Steinberg::IPlugView *requested,Steinberg::ViewRect *rect) override {
        if(GetCurrentThreadId()!=thread || !requested || requested!=view || !rect || !editor)
            return Steinberg::kInvalidArgument;
        const auto width=Steinberg::int64(rect->right)-rect->left, height=Steinberg::int64(rect->bottom)-rect->top;
        if(width<=0 || height<=0 || width>16384 || height>16384) return Steinberg::kInvalidArgument;
        Steinberg::ViewRect old{};
        if(view->getSize(&old)!=Steinberg::kResultOk) return Steinberg::kResultFalse;
        if(!editor->resizeClient(int(width),int(height))) return Steinberg::kResultFalse;
        if(old.right-old.left==width && old.bottom-old.top==height) return Steinberg::kResultOk;
        const auto result=view->onSize(rect);
        if(result!=Steinberg::kResultOk) {
            editor->resizeClient(old.right-old.left,old.bottom-old.top);
            view->onSize(&old);
        }
        return result;
    }
};
}
