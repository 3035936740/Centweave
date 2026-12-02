// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "platform/windows/PluginThreadGuard.h"
#include "platform/windows/PluginModalInput.h"
#include <atomic>
namespace {
SRWLOCK lifecycle=SRWLOCK_INIT;
std::atomic<unsigned> users{0};
thread_local HWINEVENTHOOK events=nullptr;
thread_local unsigned observations=0;
HMODULE module=nullptr;
// Trivial TLS: Windows removes thread hooks when the thread exits. Do not run
// User32 cleanup from DLL_THREAD_DETACH/loader lock. The module is pinned before
// registration; callbacks on surviving GUI threads cannot reference unloaded code.
thread_local HHOOK messageHook=nullptr,activationHook=nullptr;
thread_local bool installing=false;
LRESULT CALLBACK messages(int code,WPARAM removed,LPARAM data){
    if(users.load(std::memory_order_acquire))return cw::PluginModalInputFilter::messages(code,removed,data);
    return CallNextHookEx(nullptr,code,removed,data);
}
LRESULT CALLBACK activation(int code,WPARAM window,LPARAM data){
    if(users.load(std::memory_order_acquire))return cw::PluginModalInputFilter::activation(code,window,data);
    return CallNextHookEx(nullptr,code,window,data);
}
void CALLBACK windowCreated(HWINEVENTHOOK,DWORD event,HWND window,LONG object,LONG child,DWORD,DWORD){
    if((event!=EVENT_OBJECT_CREATE && event!=EVENT_OBJECT_SHOW) || object!=OBJID_WINDOW || child!=CHILDID_SELF ||
       !users.load(std::memory_order_acquire) || installing || !window)return;
    DWORD process=0;const auto thread=GetWindowThreadProcessId(window,&process);
    if(process!=GetCurrentProcessId() || thread!=GetCurrentThreadId() || !cw::PluginModalInputFilter::blocked(window))return;
    installing=true;
    if(!messageHook)messageHook=SetWindowsHookExW(WH_GETMESSAGE,messages,module,thread);
    if(!activationHook)activationHook=SetWindowsHookExW(WH_CBT,activation,module,thread);
    installing=false;
}
}
extern "C" bool cwBeginPluginThreadGuard() noexcept {
    AcquireSRWLockExclusive(&lifecycle);
    bool result=false;
    const auto count=users.load(std::memory_order_relaxed);
    if(count<4096 && observations){++observations;users.store(count+1,std::memory_order_release);result=true;}
    else if(count<4096){
        // INCONTEXT requires an actual DLL callback, not an EXE callback with
        // asynchronous fallback. Only this process is observed; no global hook.
        if(module || GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS|GET_MODULE_HANDLE_EX_FLAG_PIN,
            reinterpret_cast<LPCWSTR>(&windowCreated),&module)){
            users.store(count+1,std::memory_order_release);
            events=SetWinEventHook(EVENT_OBJECT_CREATE,EVENT_OBJECT_SHOW,module,windowCreated,
                GetCurrentProcessId(),0,WINEVENT_INCONTEXT);
            if(events){observations=1;result=true;}else users.store(count,std::memory_order_release);
        }
    }
    ReleaseSRWLockExclusive(&lifecycle);return result;
}
extern "C" void cwEndPluginThreadGuard() noexcept {
    AcquireSRWLockExclusive(&lifecycle);
    const auto count=users.load(std::memory_order_relaxed);
    // WinEvent registrations must be removed on their registering GUI thread.
    // Separate local registrations allow overlapping observations on different
    // editor threads without asking one thread to unhook another's observer.
    if(count && observations){users.store(count-1,std::memory_order_release);if(!--observations){UnhookWinEvent(events);events=nullptr;}}
    ReleaseSRWLockExclusive(&lifecycle);
}
