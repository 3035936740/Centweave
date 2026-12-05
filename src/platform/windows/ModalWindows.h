// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include "platform/windows/WindowOwner.h"
#include "platform/windows/PluginModalInput.h"
#include "platform/windows/PluginThreadGuard.h"
#ifdef _WIN32
#include <cstdint>
#include <algorithm>
#include <vector>
#include <stdexcept>
namespace cw {
// GUI thread only. This token is compared, never dereferenced by another process.
class ModalPluginWindows {
public:
    enum class Mode {EstablishOwner,InAppDialog,ObserveProcess};
private:
    struct Entry {HWND window;DWORD process,thread;};
    HWND owner_=nullptr;HANDLE previous_=nullptr;bool active_=false,failed_=false;
    std::vector<Entry> windows_,hiddenWindows_;
    struct Service {Entry target;HANDLE token=nullptr;};
    std::vector<Service> services_;
    bool observeOnly_=false,threadGuard_=false,hideEditors_=false;
    static constexpr UINT visibilityFlags=SWP_NOACTIVATE|SWP_NOZORDER|
        SWP_NOOWNERZORDER|SWP_NOMOVE|SWP_NOSIZE|SWP_NOSENDCHANGING;

    void hideVisibleEditor(Entry entry) {
        const auto window=entry.window;
        if(!IsWindowVisible(window) || IsIconic(window) || GetPropW(window,pluginModalHiddenProperty))return;
        hiddenWindows_.push_back(entry);
        const auto token=reinterpret_cast<HANDLE>(this);
        if(SetPropW(window,pluginModalHiddenProperty,token)){
            if(SetWindowPos(window,nullptr,0,0,0,0,visibilityFlags|SWP_HIDEWINDOW))return;
            RemovePropW(window,pluginModalHiddenProperty);
        }
        hiddenWindows_.pop_back();
    }
    static bool requestService(HWND window,HWND owner,bool begin) noexcept {
        DWORD_PTR result=0;
        return SendMessageTimeoutW(window,pluginModalServiceMessage,begin?1:0,
            reinterpret_cast<LPARAM>(owner),SMTO_ABORTIFHUNG|SMTO_BLOCK,1000,&result) && result==1;
    }
    struct ThreadHooks {DWORD thread;HHOOK messages,activation;};
    std::vector<ThreadHooks> threadHooks_;
    bool watchThread(DWORD thread) noexcept {
        if(std::any_of(threadHooks_.begin(),threadHooks_.end(),[&](const auto &h){return h.thread==thread;}))return true;
        auto messages=SetWindowsHookExW(WH_GETMESSAGE,PluginModalInputFilter::messages,nullptr,thread);
        auto activation=SetWindowsHookExW(WH_CBT,PluginModalInputFilter::activation,nullptr,thread);
        if(messages && activation){
            try{threadHooks_.push_back({thread,messages,activation});return true;}catch(...){}
        }
        if(messages)UnhookWindowsHookEx(messages);
        if(activation)UnhookWindowsHookEx(activation);
        return false;
    }
    bool owns(HWND window) const noexcept {
        // GA_ROOTOWNER follows GetParent semantics, which can omit the owner
        // of an overlapped top-level editor. Walk the explicit owner relation.
        bool plugin=false;
        for(unsigned depth=0;window && depth<64;++depth){
            wchar_t name[64]{};GetClassNameW(window,name,64);
            if(!lstrcmpW(name,L"CentweavePluginEditor"))plugin=true;
            window=GetWindow(window,GW_OWNER);
            // An in-app dialog is painted inside the owner. Owned popups,
            // including transient CLAP GUIs, would otherwise stay above it.
            if(window==owner_)return plugin || hideEditors_;
        }
        return false;
    }
    static BOOL CALLBACK collect(HWND window,LPARAM value) noexcept {
        auto &self=*reinterpret_cast<ModalPluginWindows *>(value);
        if(window==self.owner_ || !self.owns(window))return TRUE;
        DWORD process=0;const auto thread=GetWindowThreadProcessId(window,&process);
        if(self.observeOnly_ && process!=GetCurrentProcessId())return TRUE;
        if(!self.observeOnly_ && process!=GetCurrentProcessId()){
            wchar_t name[64]{};GetClassNameW(window,name,64);
            if(!lstrcmpW(name,L"CentweavePluginEditor")){
                try{self.services_.push_back({{window,process,thread}});}catch(...){self.failed_=true;return FALSE;}
                if(!requestService(window,self.owner_,true)){self.failed_=true;return FALSE;}
                self.services_.back().token=GetPropW(window,pluginModalServiceProperty);
                if(!self.services_.back().token){self.failed_=true;return FALSE;}
                return TRUE;
            }
        }
        if(process==GetCurrentProcessId() && thread!=GetCurrentThreadId() && !self.watchThread(thread)){
            self.failed_=true;return FALSE;
        }
        if(self.hideEditors_){
            try{self.hideVisibleEditor({window,process,thread});}catch(...){self.failed_=true;return FALSE;}
        }
        if(!IsWindowEnabled(window))return TRUE;
        try{self.windows_.push_back({window,process,thread});}catch(...){self.failed_=true;return FALSE;}
        if(!SetPropW(window,pluginModalBlockProperty,reinterpret_cast<HANDLE>(&self))){self.windows_.pop_back();self.failed_=true;return FALSE;}
        if(GetPropW(window,pluginModalBlockProperty)!=reinterpret_cast<HANDLE>(&self))return TRUE;
        EnableWindow(window,FALSE);
        if(IsWindow(window) && IsWindowEnabled(window)){self.failed_=true;return FALSE;}
        return TRUE;
    }
    void restore() noexcept {
        if(active_ && IsWindow(owner_)){
            if(GetPropW(owner_,pluginModalConcealProperty)==reinterpret_cast<HANDLE>(this))
                RemovePropW(owner_,pluginModalConcealProperty);
            if(previous_)SetPropW(owner_,pluginModalDepthProperty,previous_);
            else RemovePropW(owner_,pluginModalDepthProperty);
        }
        active_=false;
        if(threadGuard_){cwEndPluginThreadGuard();threadGuard_=false;}
        for(const auto &hooks:threadHooks_){
            UnhookWindowsHookEx(hooks.messages);UnhookWindowsHookEx(hooks.activation);
        }
        threadHooks_.clear();
        for(auto i=windows_.rbegin();i!=windows_.rend();++i){
            DWORD process=0;const auto thread=GetWindowThreadProcessId(i->window,&process);
            if(thread!=i->thread || process!=i->process || GetPropW(i->window,pluginModalBlockProperty)!=reinterpret_cast<HANDLE>(this))continue;
            RemovePropW(i->window,pluginModalBlockProperty);EnableWindow(i->window,TRUE);
        }
        windows_.clear();
        for(auto i=hiddenWindows_.rbegin();i!=hiddenWindows_.rend();++i){
            DWORD process=0;const auto thread=GetWindowThreadProcessId(i->window,&process);
            if(thread!=i->thread || process!=i->process || GetPropW(i->window,pluginModalHiddenProperty)!=reinterpret_cast<HANDLE>(this))continue;
            RemovePropW(i->window,pluginModalHiddenProperty);
            SetWindowPos(i->window,nullptr,0,0,0,0,visibilityFlags|SWP_SHOWWINDOW);
        }
        hiddenWindows_.clear();
        for(auto i=services_.rbegin();i!=services_.rend();++i){
            DWORD process=0;const auto thread=GetWindowThreadProcessId(i->target.window,&process);
            if(thread!=i->target.thread || process!=i->target.process)continue;
            if(i->token && GetPropW(i->target.window,pluginModalServiceProperty)!=i->token)continue;
            requestService(i->target.window,owner_,false);
        }
        services_.clear();
    }
public:
    explicit ModalPluginWindows(Mode mode=Mode::EstablishOwner){
        observeOnly_=mode==Mode::ObserveProcess;
        owner_=observeOnly_?pluginEditorWindowOwner():applicationWindowOwner();if(!owner_)return;
        hideEditors_=mode==Mode::InAppDialog || (observeOnly_ && GetPropW(owner_,pluginModalConcealProperty));
        windows_.reserve(16);services_.reserve(8);
        if(hideEditors_)hiddenWindows_.reserve(16);
        if(!observeOnly_){
            previous_=GetPropW(owner_,pluginModalDepthProperty);
            const auto depth=reinterpret_cast<std::uintptr_t>(previous_);
            if(depth>=1024 || !SetPropW(owner_,pluginModalDepthProperty,reinterpret_cast<HANDLE>(depth+1)))
                throw std::runtime_error("Cannot establish plugin modal ownership");
            active_=true;
            if(hideEditors_ && !GetPropW(owner_,pluginModalConcealProperty) &&
               !SetPropW(owner_,pluginModalConcealProperty,reinterpret_cast<HANDLE>(this))){
                restore();throw std::runtime_error("Cannot establish plugin modal visibility");
            }
        }
        if(!cwBeginPluginThreadGuard()){restore();throw std::runtime_error("Cannot watch new plugin GUI threads for dialog");}
        threadGuard_=true;
        if(!EnumWindows(collect,reinterpret_cast<LPARAM>(this)) || failed_){restore();throw std::runtime_error("Cannot suspend plugin windows for dialog");}
    }
    ~ModalPluginWindows(){restore();}
    ModalPluginWindows(const ModalPluginWindows &)=delete;
    ModalPluginWindows &operator=(const ModalPluginWindows &)=delete;
};
}
#endif
