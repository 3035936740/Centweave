// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include "plugins/NativeEditor.h"
#include "plugins/Vst3Keyboard.h"
#include "platform/Process.h"
#include <atomic>
#include <cstring>
#include <cmath>
#include <pluginterfaces/gui/iplugview.h>
#include <pluginterfaces/gui/iplugviewcontentscalesupport.h>
namespace cw {
class Vst3PlugFrame final : public Steinberg::IPlugFrame {
    bool resizing_=false,scaling_=false;
    Steinberg::ViewRect resizingRect_{};
    std::atomic<float> pendingScale_{0};
    float lastScale_=0;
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
    std::uint64_t thread=currentThreadId();
    void updateScale(float factor) {
        if(currentThreadId()!=thread || !view || !editor || !std::isfinite(factor) || !(factor>0))return;
        if(resizing_ || scaling_){pendingScale_=factor;return;}
        pendingScale_=0;if(lastScale_==factor)return;
        scaling_=true;struct Finish {bool &flag;~Finish(){flag=false;}}finish{scaling_};
        void *support=nullptr;
        if(view->queryInterface(Steinberg::IPlugViewContentScaleSupport_iid,&support)!=Steinberg::kResultOk || !support)return;
        auto *scaled=static_cast<Steinberg::IPlugViewContentScaleSupport *>(support);
        const auto accepted=scaled->setContentScaleFactor(factor)==Steinberg::kResultTrue;
        scaled->release();
        // A refused notification must not suppress a later request for the
        // same factor. Cache only the scale actually accepted by the view.
        if(accepted)lastScale_=factor;
    }
    bool scalePending() const noexcept {return pendingScale_.load(std::memory_order_acquire)!=0;}
    void pumpScale(){
        if(currentThreadId()!=thread || resizing_ || scaling_ || !scalePending())return;
        updateScale(pendingScale_.exchange(0));
    }
    bool constrainUserSize(int &width,int &height) {
        if(currentThreadId()!=thread || !view)return false;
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
        pendingScale_=lastScale_=0;
        editor->setUserResizable(view->canResize()==Steinberg::kResultOk);
        editor->context=this;
        editor->focusChanged=[](void *owner,bool focused){auto &frame=*static_cast<Vst3PlugFrame *>(owner);if(frame.view && currentThreadId()==frame.thread)frame.view->onFocus(focused);};
        editor->keyEvent=[](void *owner,unsigned key,unsigned flags,bool down){auto &frame=*static_cast<Vst3PlugFrame *>(owner);return frame.view && currentThreadId()==frame.thread && forwardVst3Key(*frame.view,key,flags,down);};
        editor->wheelEvent=[](void *owner,float distance){auto &frame=*static_cast<Vst3PlugFrame *>(owner);return frame.view && currentThreadId()==frame.thread && frame.view->onWheel(distance)==Steinberg::kResultTrue;};
        editor->syncFocus();
        editor->scaleChanged=[](void *owner,float factor){static_cast<Vst3PlugFrame *>(owner)->updateScale(factor);};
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
        pendingScale_=lastScale_=0;
        if(editor){editor->releaseFocus();editor->focusChanged=nullptr;editor->keyEvent=nullptr;editor->wheelEvent=nullptr;editor->context=nullptr;editor->constrain=nullptr;editor->resized=nullptr;editor->scaleChanged=nullptr;}
    }
    Steinberg::tresult PLUGIN_API resizeView(Steinberg::IPlugView *requested,Steinberg::ViewRect *rect) override {
        if(currentThreadId()!=thread || !requested || requested!=view || !rect || !editor)
            return Steinberg::kInvalidArgument;
        const auto width=Steinberg::int64(rect->right)-rect->left, height=Steinberg::int64(rect->bottom)-rect->top;
        if(width<=0 || height<=0 || width>16384 || height>16384) return Steinberg::kInvalidArgument;
        if(resizing_){
            // An identical recursive request is already being applied. A
            // different rectangle cannot start another synchronous transaction.
            return rect->left==resizingRect_.left && rect->top==resizingRect_.top && rect->right==resizingRect_.right && rect->bottom==resizingRect_.bottom
                ?Steinberg::kResultOk:Steinberg::kResultFalse;
        }
        resizing_=true;resizingRect_=*rect;
        struct Finish {bool &flag;~Finish(){flag=false;}}finish{resizing_};
        Steinberg::ViewRect old{};
        if(view->getSize(&old)!=Steinberg::kResultOk) return Steinberg::kResultFalse;
        const auto oldWidth=Steinberg::int64(old.right)-old.left,oldHeight=Steinberg::int64(old.bottom)-old.top;
        if(oldWidth<=0 || oldHeight<=0 || oldWidth>16384 || oldHeight>16384)return Steinberg::kResultFalse;
        int clientWidth=0,clientHeight=0;
        if(!editor->clientSize(clientWidth,clientHeight) || clientWidth<=0 || clientHeight<=0 || clientWidth>16384 || clientHeight>16384)return Steinberg::kResultFalse;
        // getSize may already expose the plugin's proposed new rectangle.
        // Roll back to the real host viewport, not that uncommitted proposal.
        const Steinberg::ViewRect previousClient{0,0,clientWidth,clientHeight};
        if(!editor->resizeClient(int(width),int(height))) return Steinberg::kResultFalse;
        // SDK requires onSize even when getSize already reports the requested
        // rectangle; a plugin can publish its new layout before asking us.
        const auto result=view->onSize(rect);
        if(result!=Steinberg::kResultOk) {
            auto rollback=previousClient;resizingRect_=rollback;
            editor->resizeClient(clientWidth,clientHeight);
            view->onSize(&rollback);
        }
        return result;
    }
};
}
