// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
namespace cw {
class NativeEditor {
    HWND window_=nullptr;
    bool resizing_=false;
    static LRESULT CALLBACK proc(HWND window,UINT message,WPARAM w,LPARAM l){
        auto *self=reinterpret_cast<NativeEditor *>(GetWindowLongPtrW(window,GWLP_USERDATA));
        if(message==WM_NCCREATE){
            self=static_cast<NativeEditor *>(reinterpret_cast<CREATESTRUCTW *>(l)->lpCreateParams);
            SetWindowLongPtrW(window,GWLP_USERDATA,reinterpret_cast<LONG_PTR>(self));
        }
        if(message==WM_CLOSE){if(self && self->closed)self->closed(self->context);ShowWindow(window,SW_HIDE);return 0;}
        if(self && message==WM_SIZING && self->constrain){
            auto *outer=reinterpret_cast<RECT *>(l);RECT border{0,0,0,0};
            AdjustWindowRectEx(&border,GetWindowLongW(window,GWL_STYLE),FALSE,GetWindowLongW(window,GWL_EXSTYLE));
            const int bw=border.right-border.left,bh=border.bottom-border.top;
            int width=outer->right-outer->left-bw,height=outer->bottom-outer->top-bh;
            if(self->constrain(self->context,width,height)){
                if(w==WMSZ_LEFT || w==WMSZ_TOPLEFT || w==WMSZ_BOTTOMLEFT) outer->left=outer->right-width-bw;
                else outer->right=outer->left+width+bw;
                if(w==WMSZ_TOP || w==WMSZ_TOPLEFT || w==WMSZ_TOPRIGHT) outer->top=outer->bottom-height-bh;
                else outer->bottom=outer->top+height+bh;
                return TRUE;
            }
        }
        if(self && message==WM_SIZE && w!=SIZE_MINIMIZED && !self->resizing_ && self->resized){
            self->resized(self->context,LOWORD(l),HIWORD(l));
        }
        return DefWindowProcW(window,message,w,l);
    }
public:
    void *context=nullptr;
    void (*closed)(void *)=nullptr;
    bool (*constrain)(void *,int &,int &)=nullptr;
    void (*resized)(void *,int,int)=nullptr;
    ~NativeEditor(){context=nullptr;closed=nullptr;constrain=nullptr;resized=nullptr;if(window_)DestroyWindow(window_);}
    HWND create(int width,int height,bool visible=true){
        if(!window_){WNDCLASSW cls{};cls.lpfnWndProc=proc;cls.hInstance=GetModuleHandleW(nullptr);cls.lpszClassName=L"CentweavePluginEditor";cls.hCursor=LoadCursor(nullptr,IDC_ARROW);RegisterClassW(&cls);
        RECT rect{0,0,width,height};AdjustWindowRect(&rect,WS_OVERLAPPEDWINDOW,FALSE);
        window_=CreateWindowExW(0,cls.lpszClassName,L"Centweave - Plugin",WS_OVERLAPPEDWINDOW|(visible?WS_VISIBLE:0),CW_USEDEFAULT,CW_USEDEFAULT,rect.right-rect.left,rect.bottom-rect.top,nullptr,nullptr,cls.hInstance,this);}
        if(visible) ShowWindow(window_,SW_SHOW);return window_;
    }
    bool resizeClient(int width,int height){
        if(!window_ || width<=0 || height<=0 || width>16384 || height>16384) return false;
        RECT rect{0,0,width,height};
        if(!AdjustWindowRectEx(&rect,GetWindowLongW(window_,GWL_STYLE),FALSE,GetWindowLongW(window_,GWL_EXSTYLE))) return false;
        const bool previous=resizing_;resizing_=true;
        const bool result=SetWindowPos(window_,nullptr,0,0,rect.right-rect.left,rect.bottom-rect.top,SWP_NOMOVE|SWP_NOZORDER|SWP_NOACTIVATE)!=0;
        resizing_=previous;return result;
    }
    void setUserResizable(bool enabled){
        if(!window_)return;
        RECT client{};GetClientRect(window_,&client);
        auto style=GetWindowLongW(window_,GWL_STYLE);
        if(enabled)style|=WS_THICKFRAME|WS_MAXIMIZEBOX;else style&=~(WS_THICKFRAME|WS_MAXIMIZEBOX);
        SetWindowLongW(window_,GWL_STYLE,style);
        const bool previous=resizing_;resizing_=true;
        SetWindowPos(window_,nullptr,0,0,0,0,SWP_FRAMECHANGED|SWP_NOSIZE|SWP_NOMOVE|SWP_NOZORDER|SWP_NOACTIVATE);
        resizeClient(client.right,client.bottom);resizing_=previous;
    }
    bool clientSize(int &width,int &height) const {RECT rect{};if(!window_ || !GetClientRect(window_,&rect))return false;width=rect.right-rect.left;height=rect.bottom-rect.top;return true;}
    void hide(){if(window_)ShowWindow(window_,SW_HIDE);}
    void show(){if(window_)ShowWindow(window_,SW_SHOW);}
};
}
