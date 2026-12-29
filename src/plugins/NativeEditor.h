// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <shellapi.h>
#include "platform/windows/WindowOwner.h"
#include "platform/windows/ModalWindows.h"
#include "plugins/NativeEditorChrome.h"
#include "plugins/PluginStopPolicy.h"
#include <memory>
#include <array>
#include <algorithm>
#include <cstdint>
#include <filesystem>
#include <climits>
#include <string>
#include <string_view>
namespace cw {
class NativeEditor {
    HWND window_=nullptr;
    std::filesystem::path iconModule_;
    std::wstring windowTitle_=L"Centweave - Plugin";
    HICON pluginIconLarge_=nullptr, pluginIconSmall_=nullptr;
    NativeEditorChrome chrome_;
    bool checkedModuleIcon_=false;

    void applyIcon() {
        if (!checkedModuleIcon_) {
            checkedModuleIcon_ = true;
            if (!iconModule_.empty())
                ExtractIconExW(iconModule_.c_str(), 0, &pluginIconLarge_, &pluginIconSmall_, 1);
        }
        const auto appIcon = LoadIconW(GetModuleHandleW(nullptr), MAKEINTRESOURCEW(1));
        const auto fallback = appIcon ? appIcon : LoadIcon(nullptr, IDI_APPLICATION);
        SendMessageW(window_, WM_SETICON, ICON_BIG,
                     reinterpret_cast<LPARAM>(pluginIconLarge_ ? pluginIconLarge_ : fallback));
        SendMessageW(window_, WM_SETICON, ICON_SMALL,
                     reinterpret_cast<LPARAM>(pluginIconSmall_ ? pluginIconSmall_ :
                                              pluginIconLarge_ ? pluginIconLarge_ : fallback));
    }
    struct Placement {POINT topLeft{};UINT dpi=0;};
    Placement normalPlacement_{};
    SIZE lastClient_{};
    SIZE minimizedClientRequest_{};
    bool resizing_=false,recoverNormalPlacement_=false;
    std::uint64_t dpiChangeSerial_=0;
    bool focused_=false,hooked_=false;
    std::unique_ptr<ModalPluginWindows> modalObservation_;
    unsigned modalObservationUsers_=0;
    HWND modalObservationOwner_=nullptr;
    static constexpr UINT_PTR modalObservationTimer_=0x43574d53;
    void releaseModalObservation(){
        KillTimer(window_,modalObservationTimer_);
        RemovePropW(window_,pluginModalServiceProperty);
        modalObservationUsers_=0;modalObservationOwner_=nullptr;
        modalObservation_.reset();
    }
    bool observeModalOwner(bool begin,HWND owner){
        if(!owner || owner!=pluginEditorWindowOwner())return false;
        if(!begin){
            if(modalObservationUsers_ && !--modalObservationUsers_){
                releaseModalObservation();
            }
            return true;
        }
        if(!GetPropW(owner,pluginModalDepthProperty) || modalObservationUsers_>=1024)return false;
        if(!modalObservation_){
            auto observation=std::make_unique<ModalPluginWindows>(ModalPluginWindows::Mode::ObserveProcess);
            if(!SetPropW(window_,pluginModalServiceProperty,reinterpret_cast<HANDLE>(observation.get())))return false;
            if(!SetTimer(window_,modalObservationTimer_,100,nullptr)){
                RemovePropW(window_,pluginModalServiceProperty);return false;
            }
            modalObservationOwner_=owner;
            modalObservation_=std::move(observation);
        }
        ++modalObservationUsers_;return true;
    }
    std::array<bool,256> consumedKeys_{};
    inline static thread_local HHOOK messageHook_=nullptr;
    inline static thread_local HHOOK activationHook_=nullptr;
    inline static thread_local unsigned hookUsers_=0;
    static LONG reachablePosition(LONG value,LONG first,LONG last,LONG size){
        return std::clamp(value,first,std::max(first,last-size));
    }
    struct CaptionVisibility {
        RECT draggable;
        LONG minimumWidth, minimumHeight;
        bool reachable=false;
    };
    static BOOL CALLBACK checkCaptionOnMonitor(HMONITOR monitor,HDC,LPRECT,LPARAM context){
        auto &caption=*reinterpret_cast<CaptionVisibility *>(context);
        MONITORINFO info{};info.cbSize=sizeof(info);
        RECT visible{};
        if(GetMonitorInfoW(monitor,&info) && IntersectRect(&visible,&caption.draggable,&info.rcWork) &&
           visible.right-visible.left>=caption.minimumWidth && visible.bottom-visible.top>=caption.minimumHeight){
            caption.reachable=true;
            return FALSE;
        }
        return TRUE;
    }
    bool hasReachableCaption() const {
        const auto dpi=GetDpiForWindow(window_);
        if(!dpi)return false;
        auto draggable=NativeEditorChrome::draggableCaption(window_);
        const auto captionHeight=draggable.bottom-draggable.top;
        if(draggable.right<=draggable.left || captionHeight<=0)return false;
        // A partially visible editor can stay where the user or OS placed it
        // as long as there is enough title bar left to drag it back.
        CaptionVisibility caption{draggable,std::min(draggable.right-draggable.left,LONG(dpi)),
                                  (captionHeight+1)/2};
        EnumDisplayMonitors(nullptr,&draggable,checkCaptionOnMonitor,reinterpret_cast<LPARAM>(&caption));
        return caption.reachable;
    }
    void keepTitleBarReachable(){
        if(!window_ || IsIconic(window_) || IsZoomed(window_))return;
        RECT rect{};if(!GetWindowRect(window_,&rect))return;
        if(hasReachableCaption())return;
        const auto monitor=MonitorFromRect(&rect,MONITOR_DEFAULTTONEAREST);
        MONITORINFO info{};info.cbSize=sizeof(info);if(!GetMonitorInfoW(monitor,&info))return;
        const auto x=reachablePosition(rect.left,info.rcWork.left,info.rcWork.right,rect.right-rect.left);
        const auto y=reachablePosition(rect.top,info.rcWork.top,info.rcWork.bottom,rect.bottom-rect.top);
        if(x!=rect.left || y!=rect.top)SetWindowPos(window_,nullptr,x,y,0,0,SWP_NOSIZE|SWP_NOZORDER|SWP_NOACTIVATE);
    }
    void rememberPlacement(){
        if(!window_ || IsIconic(window_))return;
        RECT client{};
        if(GetClientRect(window_,&client) && client.right>0 && client.bottom>0)
            lastClient_={client.right,client.bottom};
        if(IsZoomed(window_))return;
        RECT bounds{};
        if(!GetWindowRect(window_,&bounds))return;
        if(const auto dpi=GetDpiForWindow(window_))
            normalPlacement_={{bounds.left,bounds.top},dpi};
    }
    bool clientOuterRect(int width,int height,UINT dpi,RECT &outer) const {
        if(!window_ || !dpi || width<=0 || height<=0 || width>16384 || height>16384)return false;
        const auto margins=NativeEditorChrome::frameInsets(dpi,window_);
        outer={-margins.left,-margins.top,width+margins.right,height+margins.bottom};
        return true;
    }
    bool positionClient(int width,int height,const RECT *position=nullptr){
        if(!window_)return false;
        RECT outer{};
        if(!clientOuterRect(width,height,GetDpiForWindow(window_),outer))return false;
        if(IsIconic(window_)){
            // The native client is empty while iconic. Retain the SDK's
            // physical viewport and apply it to the restored window.
            minimizedClientRequest_={width,height};
            return true;
        }
        const auto previous=resizing_;resizing_=true;
        const bool result=SetWindowPos(window_,nullptr,position?position->left:0,position?position->top:0,
            outer.right-outer.left,outer.bottom-outer.top,SWP_NOZORDER|SWP_NOACTIVATE|(position?0:SWP_NOMOVE))!=0;
        if(result)keepTitleBarReachable();
        resizing_=previous;return result;
    }
    void notifyFocus(bool focused){
        if(focused_==focused)return;
        focused_=focused;if(!focused)consumedKeys_.fill(false);
        if(focusChanged)focusChanged(context,focused);
    }
    void releaseHook(){
        if(!hooked_)return;hooked_=false;
        if(!--hookUsers_){UnhookWindowsHookEx(messageHook_);UnhookWindowsHookEx(activationHook_);messageHook_=activationHook_=nullptr;}
    }
    static NativeEditor *messageOwner(HWND window){
        if(!window)return nullptr;
        auto root=GetAncestor(window,GA_ROOT);
        for(unsigned depth=0;root && depth<64;++depth){
            if(GetWindowThreadProcessId(root,nullptr)!=GetCurrentThreadId())return nullptr;
            wchar_t name[64]{};GetClassNameW(root,name,64);
            if(!lstrcmpW(name,L"CentweavePluginEditor"))return reinterpret_cast<NativeEditor *>(GetWindowLongPtrW(root,GWLP_USERDATA));
            root=GetWindow(root,GW_OWNER);
        }
        return nullptr;
    }
    static LRESULT CALLBACK activationProc(int code,WPARAM window,LPARAM data){
        // A plugin may create a new owned popup after the modal snapshot.
        // Refuse only its activation/focus; never cancel creation or destruction.
        if(code==HCBT_ACTIVATE || code==HCBT_SETFOCUS)
            if(auto *self=messageOwner(reinterpret_cast<HWND>(window)))
                if(!IsWindowEnabled(self->window_) || pluginEditorModalBlocked())return 1;
        return CallNextHookEx(activationHook_,code,window,data);
    }
    static LRESULT CALLBACK messageProc(int code,WPARAM removed,LPARAM data){
        if(code==HC_ACTION && removed==PM_REMOVE && data){
            auto &message=*reinterpret_cast<MSG *>(data);
            const bool down=message.message==WM_KEYDOWN || message.message==WM_SYSKEYDOWN;
            const bool up=message.message==WM_KEYUP || message.message==WM_SYSKEYUP;
            const bool wheel=message.message==WM_MOUSEWHEEL;
            const bool pointer=PluginModalInputFilter::pointerInput(message.message);
            if(down || up || pointer || PluginModalInputFilter::textInput(message))if(auto *self=messageOwner(message.hwnd)){
                    // Don't start a new edit on the outgoing instance. Allow
                    // releases to finish keys and captures that predate the
                    // snapshot, and leave owned plugin dialogs interactive.
                    const bool release=up || message.message==WM_LBUTTONUP || message.message==WM_RBUTTONUP ||
                        message.message==WM_MBUTTONUP || message.message==WM_XBUTTONUP ||
                        message.message==WM_POINTERUP || message.message==WM_NCPOINTERUP;
                    if(!IsWindowEnabled(self->window_) || pluginEditorModalBlocked() ||
                       (!release && GetAncestor(message.hwnd,GA_ROOT)==self->window_ && pluginGraphInputBlocked())){
                        message.message=WM_NULL;message.wParam=0;message.lParam=0;
                    }else if((down || up) && self->chrome_.menuKey(message.wParam,down)){
                        message.message=WM_NULL;message.wParam=0;message.lParam=0;
                    }else{
                        // Native editor keyboards can start a voice without a host
                        // Note On, even when the VST3 view consumes the key here.
                        if(self->instrumentSound && (message.message==WM_LBUTTONDOWN ||
                           message.message==WM_LBUTTONDBLCLK || message.message==WM_KEYDOWN))
                            self->instrumentSound->play();
                        if(GetAncestor(message.hwnd,GA_ROOT)==self->window_ && (down || up) && self->keyEvent && message.wParam<256 && message.wParam!=VK_PROCESSKEY && message.wParam!=VK_PACKET){
                            const auto key=unsigned(message.wParam);const bool prior=self->consumedKeys_[key];
                            bool handled=false;
                            try{handled=self->keyEvent(self->context,key,unsigned((std::uintptr_t(message.lParam)>>16)&0xffff),down);}catch(...){handled=false;}
                            self->consumedKeys_[key]=down && (handled || prior);
                            if(handled || prior){message.message=WM_NULL;message.wParam=0;message.lParam=0;}
                        }else if(GetAncestor(message.hwnd,GA_ROOT)==self->window_ && wheel && self->wheelEvent){
                            const float distance=float(static_cast<short>(HIWORD(message.wParam)))/float(WHEEL_DELTA);
                            bool handled=false;
                            try{handled=self->wheelEvent(self->context,distance);}catch(...){handled=false;}
                            if(handled){message.message=WM_NULL;message.wParam=0;message.lParam=0;}
                        }
                    }
            }
        }
        return CallNextHookEx(messageHook_,code,removed,data);
    }
    bool refreshOwner(){
        const auto owner=pluginEditorWindowOwner();
        if(GetWindow(window_,GW_OWNER)==owner)return true;
        SetLastError(0);
        const auto previous=SetWindowLongPtrW(window_,GWLP_HWNDPARENT,reinterpret_cast<LONG_PTR>(owner));
        if(!previous && GetLastError()!=0)return false;
        const auto wasResizing=resizing_;resizing_=true;
        const bool applied=SetWindowPos(window_,nullptr,0,0,0,0,SWP_NOMOVE|SWP_NOSIZE|SWP_NOZORDER|SWP_NOACTIVATE|SWP_FRAMECHANGED)!=0;
        resizing_=wasResizing;return applied;
    }
    static LRESULT CALLBACK proc(HWND window,UINT message,WPARAM w,LPARAM l){
        auto *self=reinterpret_cast<NativeEditor *>(GetWindowLongPtrW(window,GWLP_USERDATA));
        if(message==WM_NCCREATE){
            self=static_cast<NativeEditor *>(reinterpret_cast<CREATESTRUCTW *>(l)->lpCreateParams);
            SetWindowLongPtrW(window,GWLP_USERDATA,reinterpret_cast<LONG_PTR>(self));
        }
        if(self && message==pluginModalServiceMessage){
            if(w>1)return 0;
            try{return self->observeModalOwner(w!=0,reinterpret_cast<HWND>(l))?1:0;}catch(...){return 0;}
        }
        if(self)if(const auto result=self->chrome_.handle(window,message,w,l))return *result;
        if(self && message==WM_TIMER && w==modalObservationTimer_){
            // A timed-out IPC request is not cancelled by Windows. Recover on
            // the worker GUI thread even if its matching release never arrives.
            if(self->modalObservation_ && (!IsWindow(self->modalObservationOwner_) ||
               !GetPropW(self->modalObservationOwner_,pluginModalDepthProperty)))
                self->releaseModalObservation();
            return 0;
        }
        if(self && message==WM_NCDESTROY){
            self->releaseModalObservation();
            self->notifyFocus(false);self->releaseHook();
            RemovePropW(window,pluginModalBlockProperty);
            // The parent can disappear independently of the instrument. Do not
            // retain an HWND that Windows may reuse for an unrelated window.
            self->lastClient_={};self->minimizedClientRequest_={};
            self->recoverNormalPlacement_=false;
            self->window_=nullptr;
            SetWindowLongPtrW(window,GWLP_USERDATA,0);
        }
        if(message==WM_CLOSE){
            RemovePropW(window,pluginModalHiddenProperty);
            if(self && self->closed)self->closed(self->context);
            ShowWindow(window,SW_HIDE);return 0;
        }
        if(self && message==WM_ACTIVATE)self->notifyFocus(LOWORD(w)!=WA_INACTIVE);
        if(self && message==WM_ENABLE && !w)self->notifyFocus(false);
        if(self && message==WM_WINDOWPOSCHANGED && self->window_==window)
            self->rememberPlacement(); // Keep default WM_SIZE and WM_MOVE delivery.
        if(self && (message==WM_DISPLAYCHANGE || (message==WM_SETTINGCHANGE && w==SPI_SETWORKAREA))){
            // A minimized/maximized shell still has a saved normal position.
            // Recover that position when Windows restores the editor.
            self->recoverNormalPlacement_=IsIconic(window) || IsZoomed(window);
            if(!self->recoverNormalPlacement_)self->keepTitleBarReachable();
        }
        if(self && message==WM_GETDPISCALEDSIZE && l && !IsIconic(window) && !IsZoomed(window)){
            // Tell Windows the SDK's client stays in physical pixels. Its
            // next suggested position can then use the actual new frame size.
            int width=0,height=0;
            RECT outer{};
            if(self->clientSize(width,height) && self->clientOuterRect(width,height,UINT(w),outer)){
                *reinterpret_cast<SIZE *>(l)={outer.right-outer.left,outer.bottom-outer.top};
                return TRUE;
            }
        }
        if(self && message==WM_DPICHANGED){
            const auto dpi=HIWORD(w);
            if(!dpi)return 0;
            const auto serial=++self->dpiChangeSerial_;
            // Move and resize the shell as one operation. Client pixels remain
            // under SDK control, so only the suggested position is adopted.
            int width=0,height=0;
            if(!IsIconic(window) && !IsZoomed(window) && self->clientSize(width,height))
                self->positionClient(width,height,reinterpret_cast<const RECT *>(l));
            // SetWindowPos can synchronously cross another DPI boundary. Its
            // newer notification supersedes this scale, including on retries.
            if(self->window_==window && self->dpiChangeSerial_==serial && self->scaleChanged)
                self->scaleChanged(self->context,float(dpi)/96.f);
            return 0;
        }
        if(self && message==WM_SIZING && self->constrain){
            auto *outer=reinterpret_cast<RECT *>(l);if(!outer)return FALSE;
            const auto margins=NativeEditorChrome::frameInsets(GetDpiForWindow(window),window);
            const int bw=margins.right+margins.left,bh=margins.bottom+margins.top;
            const auto proposedWidth=LONGLONG(outer->right)-outer->left-bw,proposedHeight=LONGLONG(outer->bottom)-outer->top-bh;
            int width=proposedWidth>0 && proposedWidth<=16384?int(proposedWidth):0;
            int height=proposedHeight>0 && proposedHeight<=16384?int(proposedHeight):0;
            if(width && height && self->constrain(self->context,width,height) && width>0 && height>0 && width<=16384 && height<=16384){
                if(w==WMSZ_LEFT || w==WMSZ_TOPLEFT || w==WMSZ_BOTTOMLEFT) outer->left=outer->right-width-bw;
                else outer->right=outer->left+width+bw;
                if(w==WMSZ_TOP || w==WMSZ_TOPLEFT || w==WMSZ_TOPRIGHT) outer->top=outer->bottom-height-bh;
                else outer->bottom=outer->top+height+bh;
                return TRUE;
            }
            // A refused or malformed constraint must not fall through to an
            // unconstrained OS resize. Retain the last actual window bounds.
            GetWindowRect(window,outer);return TRUE;
        }
        if(self && message==WM_SIZE && (w==SIZE_RESTORED || w==SIZE_MAXIMIZED) && !IsIconic(window)){
            const auto requested=self->minimizedClientRequest_;
            self->minimizedClientRequest_={};
            // Windows may restore an iconic editor to its previous maximized
            // state. Preserve the SDK's accepted viewport in that case too.
            const auto width=LOWORD(l),height=HIWORD(l);
            const bool applied=requested.cx && ((requested.cx==width && requested.cy==height) ||
                self->restoreClientSize(requested.cx,requested.cy));
            if(!applied && !self->resizing_ && self->resized)self->resized(self->context,width,height);
            if(self->window_==window && self->recoverNormalPlacement_ && !IsZoomed(window)){
                self->recoverNormalPlacement_=false;
                self->keepTitleBarReachable();
            }
            if(applied)return 0;
        }
        return DefWindowProcW(window,message,w,l);
    }
public:
    PluginTransportSound *instrumentSound=nullptr;
    void *context=nullptr;
    void (*closed)(void *)=nullptr;
    bool (*constrain)(void *,int &,int &)=nullptr;
    void (*resized)(void *,int,int)=nullptr;
    void (*scaleChanged)(void *,float)=nullptr;
    void (*focusChanged)(void *,bool)=nullptr;
    bool (*keyEvent)(void *,unsigned,unsigned,bool)=nullptr;
    bool (*wheelEvent)(void *,float)=nullptr;
    void syncFocus(){focused_=window_ && GetActiveWindow()==window_;if(focusChanged)focusChanged(context,focused_);}
    void releaseFocus(){notifyFocus(false);}
    float scale() const {
        const auto dpi=window_?GetDpiForWindow(window_):normalPlacement_.dpi;
        if(dpi)return float(dpi)/96.f;
        const auto owner=pluginEditorWindowOwner();
        const auto ownerDpi=owner?GetDpiForWindow(owner):96u;
        return float(ownerDpi?ownerDpi:96u)/96.f;
    }
    void setIconModule(const std::filesystem::path &path) { iconModule_ = path; }
    bool setPluginTitle(std::string_view title) {
        if(title.find_first_not_of(" \t\r\n")==std::string_view::npos || title.size()>INT_MAX)return false;
        const int length=static_cast<int>(title.size());
        const int count=MultiByteToWideChar(CP_UTF8,MB_ERR_INVALID_CHARS,title.data(),length,nullptr,0);
        if(count<=0)return false;
        std::wstring wide(count,L'\0');
        if(MultiByteToWideChar(CP_UTF8,MB_ERR_INVALID_CHARS,title.data(),length,wide.data(),count)!=count)
            return false;
        windowTitle_.swap(wide);
        return true;
    }
    void setPluginTitle(std::wstring_view title) {
        if(title.find_first_not_of(L" \t\r\n")!=std::wstring_view::npos)
            windowTitle_.assign(title);
    }
    void clearCallbacks() noexcept {
        instrumentSound=nullptr;
        context=nullptr;closed=nullptr;constrain=nullptr;resized=nullptr;scaleChanged=nullptr;focusChanged=nullptr;keyEvent=nullptr;wheelEvent=nullptr;
    }
    void destroy() {
        clearCallbacks();
        if(window_)DestroyWindow(window_);
    }
    ~NativeEditor(){
        destroy();
        if(pluginIconLarge_)DestroyIcon(pluginIconLarge_);
        if(pluginIconSmall_ && pluginIconSmall_ != pluginIconLarge_)DestroyIcon(pluginIconSmall_);
    }
    void setAppearance(const PluginEditorAppearance &appearance) noexcept {chrome_.setAppearance(window_,appearance);}
    PluginPresetAction takePresetMenuRequest() noexcept {return chrome_.takeAction();}
    HWND create(int width,int height,bool visible=true){
        if(width<=0 || height<=0 || width>16384 || height>16384)return nullptr;
        if(!window_){WNDCLASSW cls{};cls.lpfnWndProc=proc;cls.hInstance=GetModuleHandleW(nullptr);cls.lpszClassName=L"CentweavePluginEditor";cls.hCursor=LoadCursor(nullptr,IDC_ARROW);RegisterClassW(&cls);
        const auto owner=pluginEditorWindowOwner();
        const auto dpi=normalPlacement_.dpi?normalPlacement_.dpi:owner?GetDpiForWindow(owner):96u;
        const auto margins=NativeEditorChrome::frameInsets(dpi);
        const auto outerWidth=width+margins.left+margins.right,outerHeight=height+margins.top+margins.bottom;
        int x=0,y=0;
        if(normalPlacement_.dpi){
            x=normalPlacement_.topLeft.x;y=normalPlacement_.topLeft.y;
        }else{
            RECT parent{};MONITORINFO info{};info.cbSize=sizeof(info);
            const auto monitor=owner?MonitorFromWindow(owner,MONITOR_DEFAULTTONEAREST):
                                     MonitorFromPoint({0,0},MONITOR_DEFAULTTOPRIMARY);
            if(GetMonitorInfoW(monitor,&info)){
                if(!owner || !GetWindowRect(owner,&parent))parent=info.rcWork;
                x=int(reachablePosition(parent.left+(parent.right-parent.left-outerWidth)/2,info.rcWork.left,info.rcWork.right,outerWidth));
                y=int(reachablePosition(parent.top+(parent.bottom-parent.top-outerHeight)/2,info.rcWork.top,info.rcWork.bottom,outerHeight));
            }
        }
        // The host draws its own caption. Keep the sizing and system commands
        // without granting Windows a second caption to paint on activation.
        constexpr DWORD editorStyle=WS_POPUP|WS_THICKFRAME|WS_SYSMENU|WS_MINIMIZEBOX|WS_MAXIMIZEBOX|WS_CLIPCHILDREN;
        window_=CreateWindowExW(0,cls.lpszClassName,windowTitle_.c_str(),editorStyle,x,y,outerWidth,outerHeight,owner,nullptr,cls.hInstance,this);
        if(window_){applyIcon();chrome_.install(window_);}
        }
        if(window_ && !hooked_){
            if(!messageHook_)messageHook_=SetWindowsHookExW(WH_GETMESSAGE,messageProc,nullptr,GetCurrentThreadId());
            if(!activationHook_)activationHook_=SetWindowsHookExW(WH_CBT,activationProc,nullptr,GetCurrentThreadId());
            if(!messageHook_ || !activationHook_){
                if(!hookUsers_){if(messageHook_)UnhookWindowsHookEx(messageHook_);if(activationHook_)UnhookWindowsHookEx(activationHook_);messageHook_=activationHook_=nullptr;}
                DestroyWindow(window_);return nullptr;
            }
            ++hookUsers_;hooked_=true;
        }
        // Failed attachment can leave a reusable hidden parent. A new SDK view
        // may request different dimensions on retry; honor those as on create.
        if(window_ && (!refreshOwner() || !resizeClient(width,height)))return nullptr;
        rememberPlacement();
        if(visible && !show())return nullptr;return window_;
    }
    bool resizeClient(int width,int height){return positionClient(width,height);}
    bool restoreClientSize(int width,int height){
        if(!window_ || width<=0 || height<=0 || width>16384 || height>16384)return false;
        const bool previous=resizing_;resizing_=true;
        if(IsZoomed(window_))ShowWindow(window_,SW_SHOWNOACTIVATE);
        const auto result=resizeClient(width,height);resizing_=previous;return result;
    }
    void setUserResizable(bool enabled,bool allowMaximize=true){
        if(!window_)return;
        RECT client{};GetClientRect(window_,&client);
        auto style=GetWindowLongW(window_,GWL_STYLE);
        if(enabled)style|=WS_THICKFRAME;else style&=~WS_THICKFRAME;
        if(enabled && allowMaximize)style|=WS_MAXIMIZEBOX;else style&=~WS_MAXIMIZEBOX;
        SetWindowLongW(window_,GWL_STYLE,style);
        const bool previous=resizing_;resizing_=true;
        SetWindowPos(window_,nullptr,0,0,0,0,SWP_FRAMECHANGED|SWP_NOSIZE|SWP_NOMOVE|SWP_NOZORDER|SWP_NOACTIVATE);
        resizeClient(client.right,client.bottom);resizing_=previous;
    }
    bool clientSize(int &width,int &height) const {
        if(!window_)return false;
        if(IsIconic(window_)){
            const auto client=minimizedClientRequest_.cx?minimizedClientRequest_:lastClient_;
            if(client.cx>0 && client.cy>0){width=client.cx;height=client.cy;return true;}
        }
        RECT rect{};
        if(!GetClientRect(window_,&rect))return false;
        width=rect.right-rect.left;height=rect.bottom-rect.top;
        return true;
    }
    bool visible() const noexcept {return window_ && IsWindowVisible(window_);}
    bool hasVisibleEmbeddedChild() const noexcept {
        if(!window_ || !IsWindowVisible(window_))return false;
        for(auto child=GetWindow(window_,GW_CHILD);child;child=GetWindow(child,GW_HWNDNEXT)){
            RECT client{};
            if(IsWindowVisible(child) && GetClientRect(child,&client) && client.right>client.left && client.bottom>client.top)
                return true;
        }
        return false;
    }
    void hide(){
        notifyFocus(false);
        chrome_.closeMenu();
        if(window_){
            RemovePropW(window_,pluginModalHiddenProperty);
            ShowWindow(window_,SW_HIDE);
        }
    }
    bool show(){
        if(!window_ || pluginEditorModalBlocked() || !refreshOwner())return false;
        keepTitleBarReachable();ShowWindow(window_,IsIconic(window_)?SW_RESTORE:SW_SHOW);keepTitleBarReachable();return true;
    }
};
}
#else
#include "instruments/PluginEditorChrome.h"
namespace cw {
// Native plugin editor windows are implemented for Win32 only. Elsewhere the
// editor cannot be created and hosts fall back to parameter controls.
class NativeEditor {
public:
    void *context=nullptr;
    void (*closed)(void *)=nullptr;
    bool (*constrain)(void *,int &,int &)=nullptr;
    void (*resized)(void *,int,int)=nullptr;
    void (*scaleChanged)(void *,float)=nullptr;
    void (*focusChanged)(void *,bool)=nullptr;
    bool (*keyEvent)(void *,unsigned,unsigned,bool)=nullptr;
    bool (*wheelEvent)(void *,float)=nullptr;
    void clearCallbacks() noexcept {}
    void destroy(){}
    void syncFocus(){}
    void releaseFocus(){}
    float scale() const {return 1;}
    void *create(int,int,bool=true){return nullptr;}
    bool resizeClient(int,int){return false;}
    bool restoreClientSize(int,int){return false;}
    void setUserResizable(bool,bool=true){}
    bool clientSize(int &,int &) const {return false;}
    void hide(){}
    bool show(){return false;}
    bool visible() const noexcept {return false;}
    void setAppearance(const PluginEditorAppearance &) noexcept {}
    PluginPresetAction takePresetMenuRequest() noexcept{return PluginPresetAction::None;}
};
}
#endif
