// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
// Development-only SDK fault injection; never linked into the application.
#pragma once
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <cstdint>
namespace editor_fixture {
inline unsigned fault=0,created=0,destroyed=0,visibleAtAttach=0,unclearedFrames=0;
inline HWND parent=nullptr;
inline unsigned resizeMode=0,sizeCalls=0,scaleCalls=0,acceptedScale=0;
inline std::uintptr_t nestedResize=0;
inline bool resizeRejected=false,scaleRejected=false,dpiSent=false;
inline std::uintptr_t (*requestSize)(unsigned)=nullptr;
inline std::uintptr_t (*viewSize)()=nullptr;
inline const void *clapPlugin=nullptr;
inline std::uintptr_t (*clapAction)(unsigned,unsigned)=nullptr;
inline unsigned clapMode=0,clapSetCalls=0,clapScaleCalls=0,clapAcceptedScale=0,clapDestroyAccept=0,clapWrongThread=0;
inline bool clapSetRejected=false,clapScaleRejected=false,clapReentrySent=false;
inline unsigned inputMode=0,keyDowns=0,keyUps=0,lastCode=0,lastModifiers=0,wheels=0;
inline unsigned nativeDowns=0,nativeUps=0,nativeChars=0,nativeImeChars=0,nativeWheels=0,focusGains=0,focusLosses=0,lastCharacter=0;
inline int wheelMilli=0;
inline HWND inputChild=nullptr;
inline WNDPROC childProc=nullptr;
}
extern "C" __declspec(dllexport) std::uintptr_t cw_test_editor(unsigned action,unsigned value){
    using namespace editor_fixture;
    switch(action){case 0:fault=value;return 0;case 1:return created;case 2:return destroyed;
        case 3:return visibleAtAttach;case 4:return reinterpret_cast<std::uintptr_t>(parent);
        case 5:return unclearedFrames;case 6:return requestSize?requestSize(value):std::uintptr_t(-1);
        case 7:return sizeCalls;case 8:resizeMode=value;resizeRejected=scaleRejected=dpiSent=false;return 0;
        case 9:return nestedResize;case 10:return scaleCalls;case 11:return acceptedScale;case 12:return viewSize?viewSize():0;
        case 50:inputMode=value;keyDowns=keyUps=lastCode=lastModifiers=wheels=nativeDowns=nativeUps=nativeChars=nativeImeChars=nativeWheels=focusGains=focusLosses=lastCharacter=0;wheelMilli=0;return 0;
        case 51:return keyDowns;case 52:return keyUps;case 53:return lastCode;case 54:return lastModifiers;case 55:return wheels;case 56:return std::uintptr_t(wheelMilli);
        case 57:return nativeDowns;case 58:return nativeUps;case 59:return nativeChars;case 60:return nativeWheels;case 61:return focusGains;case 62:return focusLosses;case 63:return reinterpret_cast<std::uintptr_t>(inputChild);case 64:return lastCharacter;case 65:return nativeImeChars;
        default:return clapAction?clapAction(action,value):0;}
}
#ifdef CW_EDITOR_VST3_TEST
#include <pluginterfaces/gui/iplugview.h>
#include <pluginterfaces/gui/iplugviewcontentscalesupport.h>
#include <algorithm>
#include <cmath>
namespace editor_fixture {
class View;
inline View *activeView=nullptr;
class View final : public Steinberg::IPlugView, public Steinberg::IPlugViewContentScaleSupport {
    Steinberg::uint32 refs_=1;
    Steinberg::IPlugFrame *frame_=nullptr;
    HWND child_=nullptr;
    Steinberg::ViewRect size_{0,0,640,320};
public:
    void *gestureOwner=nullptr;void (*gesture)(void *,unsigned,double)=nullptr;
    View(){++created;activeView=this;requestSize=[](unsigned packed){return activeView?activeView->request(packed):std::uintptr_t(-1);};viewSize=[]()->std::uintptr_t{return activeView?unsigned(activeView->size_.getWidth())|(unsigned(activeView->size_.getHeight())<<16):0u;};}
    ~View(){if(activeView==this){activeView=nullptr;requestSize=nullptr;viewSize=nullptr;}if(frame_)++unclearedFrames;if(child_ && IsWindow(child_))DestroyWindow(child_);++destroyed;}
    std::uintptr_t request(unsigned packed){if(!frame_)return std::uintptr_t(-1);Steinberg::ViewRect rect{0,0,Steinberg::int32(packed&65535),Steinberg::int32(packed>>16)};if(resizeMode&1)size_=rect;return std::uintptr_t(frame_->resizeView(this,&rect));}
    Steinberg::tresult PLUGIN_API queryInterface(const Steinberg::TUID id,void **out) override {
        if(!out)return Steinberg::kInvalidArgument;*out=nullptr;
        if(!std::memcmp(id,Steinberg::IPlugViewContentScaleSupport_iid,16)){*out=static_cast<Steinberg::IPlugViewContentScaleSupport *>(this);addRef();return Steinberg::kResultOk;}
        if(std::memcmp(id,Steinberg::IPlugView_iid,16) && std::memcmp(id,Steinberg::FUnknown_iid,16))return Steinberg::kNoInterface;
        *out=static_cast<Steinberg::IPlugView*>(this);addRef();return Steinberg::kResultOk;
    }
    Steinberg::uint32 PLUGIN_API addRef() override{return ++refs_;}
    Steinberg::uint32 PLUGIN_API release() override{const auto n=--refs_;if(!n)delete this;return n;}
    Steinberg::tresult PLUGIN_API isPlatformTypeSupported(Steinberg::FIDString type) override {
        return type && !std::strcmp(type,Steinberg::kPlatformTypeHWND)?Steinberg::kResultOk:Steinberg::kResultFalse;
    }
    Steinberg::tresult PLUGIN_API attached(void *native,Steinberg::FIDString) override {
        parent=static_cast<HWND>(native);if(IsWindowVisible(parent))++visibleAtAttach;
        if(fault==3)return Steinberg::kResultFalse;
        child_=CreateWindowExW(0,L"STATIC",L"Editor lifecycle fixture",WS_CHILD|WS_VISIBLE,0,0,640,320,parent,nullptr,GetModuleHandleW(nullptr),nullptr);
        if(child_){SetWindowLongPtrW(child_,GWLP_USERDATA,reinterpret_cast<LONG_PTR>(this));if(gesture)SetWindowTextW(child_,L"Centweave native gesture fixture");inputChild=child_;childProc=reinterpret_cast<WNDPROC>(SetWindowLongPtrW(child_,GWLP_WNDPROC,reinterpret_cast<LONG_PTR>(+[](HWND window,UINT message,WPARAM w,LPARAM l)->LRESULT{
            if(message==WM_LBUTTONDOWN){auto *view=reinterpret_cast<View *>(GetWindowLongPtrW(window,GWLP_USERDATA));if(view && view->gesture){const auto x=unsigned(LOWORD(l));view->gesture(view->gestureOwner,x<100?1u:x<200?2u:3u,x>=100 && x<200?double(x-100)/100:0);return 0;}}
            if(message==WM_KEYDOWN || message==WM_SYSKEYDOWN)++nativeDowns;
            if(message==WM_KEYUP || message==WM_SYSKEYUP)++nativeUps;
            if(message==WM_CHAR || message==WM_SYSCHAR){++nativeChars;lastCharacter=unsigned(w);}
            if(message==WM_IME_CHAR){++nativeImeChars;lastCharacter=unsigned(w);}
            if(message==WM_MOUSEWHEEL)++nativeWheels;
            return CallWindowProcW(childProc,window,message,w,l);
        })));}
        return child_?Steinberg::kResultOk:Steinberg::kResultFalse;
    }
    Steinberg::tresult PLUGIN_API removed() override {if(child_ && IsWindow(child_))DestroyWindow(child_);child_=nullptr;return Steinberg::kResultOk;}
    Steinberg::tresult PLUGIN_API onWheel(float distance) override{++wheels;wheelMilli=int(std::lround(distance*1000));return inputMode&4?Steinberg::kResultTrue:Steinberg::kResultFalse;}
    Steinberg::tresult PLUGIN_API onKeyDown(Steinberg::char16,Steinberg::int16 code,Steinberg::int16 modifiers) override{++keyDowns;lastCode=unsigned(code);lastModifiers=unsigned(modifiers);return inputMode&1?Steinberg::kResultTrue:Steinberg::kResultFalse;}
    Steinberg::tresult PLUGIN_API onKeyUp(Steinberg::char16,Steinberg::int16 code,Steinberg::int16 modifiers) override{++keyUps;lastCode=unsigned(code);lastModifiers=unsigned(modifiers);return inputMode&2?Steinberg::kResultTrue:Steinberg::kResultFalse;}
    Steinberg::tresult PLUGIN_API getSize(Steinberg::ViewRect *size) override {if(!size)return Steinberg::kInvalidArgument;*size=size_;return Steinberg::kResultOk;}
    Steinberg::tresult PLUGIN_API onSize(Steinberg::ViewRect *size) override {
        if(!size)return Steinberg::kInvalidArgument;++sizeCalls;size_=*size;
        if((resizeMode&2) && !resizeRejected){resizeRejected=true;return Steinberg::kResultFalse;}
        if(frame_ && (resizeMode&12)){auto nested=*size;if(resizeMode&8)++nested.right;nestedResize=std::uintptr_t(frame_->resizeView(this,&nested));}
        if((resizeMode&16) && !dpiSent){dpiSent=true;RECT outer{};GetWindowRect(parent,&outer);SendMessageW(parent,WM_DPICHANGED,MAKELONG(144,144),reinterpret_cast<LPARAM>(&outer));}
        if(child_)SetWindowPos(child_,nullptr,0,0,size_.getWidth(),size_.getHeight(),SWP_NOZORDER|SWP_NOACTIVATE);
        return Steinberg::kResultOk;
    }
    Steinberg::tresult PLUGIN_API setContentScaleFactor(ScaleFactor factor) override {++scaleCalls;if((resizeMode&64) && !scaleRejected){scaleRejected=true;return Steinberg::kResultFalse;}acceptedScale=unsigned(factor*1000);return Steinberg::kResultTrue;}
    Steinberg::tresult PLUGIN_API onFocus(Steinberg::TBool focused) override{if(focused)++focusGains;else ++focusLosses;return Steinberg::kResultOk;}
    Steinberg::tresult PLUGIN_API setFrame(Steinberg::IPlugFrame *frame) override {frame_=frame;return frame && fault==2?Steinberg::kResultFalse:Steinberg::kResultOk;}
    Steinberg::tresult PLUGIN_API canResize() override{return (resizeMode&32)?Steinberg::kResultTrue:Steinberg::kResultFalse;}
    Steinberg::tresult PLUGIN_API checkSizeConstraint(Steinberg::ViewRect *size) override {if(!size)return Steinberg::kInvalidArgument;if(resizeMode&32){size->right=size->left+std::clamp((size->getWidth()+7)/8*8,320,1280);size->bottom=size->top+std::clamp((size->getHeight()+3)/4*4,180,960);}else *size=size_;return Steinberg::kResultOk;}
};
}
#endif
