// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#if defined(_WIN32) && defined(_M_X64) && !defined(_M_ARM64EC)
#define CW_WIN64_PLUGIN_CONTEXT 1
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <xmmintrin.h>
#include <atomic>
#include <cerrno>
#include <exception>

namespace cw {
// Two verified plug-ins depend on CRT state shared by calls on a thread.
// Give those calls private fiber-local storage while keeping the SDK thread,
// editor message loop and synchronous call order. The receiver has one owner
// at a time. No plug-in call remains on the fiber when control returns.
class PluginLocalContext {
    struct Call {
        void *caller;
        void (*invoke)(void *);
        void *argument;
        unsigned mxcsr;
        std::exception_ptr failure;
    };
    void *fiber_=nullptr;
    Call *pending_=nullptr;
    bool forAudio_=false;
    inline static std::atomic<unsigned> preparedAudio_{0};
    inline static thread_local void *deviceFiber_=nullptr;
    inline static thread_local bool deviceRunning_=false;

    static void WINAPI dispatch(void *context) noexcept {
        auto &self=*static_cast<PluginLocalContext *>(context);
        for(;;){
            auto *call=self.pending_;
            // The audio device may use a different denormal policy from the
            // control thread that allocated this stack.
            _mm_setcsr(call->mxcsr);
            try {call->invoke(call->argument);}
            catch(...){call->failure=std::current_exception();}
            self.pending_=nullptr;
            SwitchToFiber(call->caller);
        }
    }
public:
    // A worker already has a private process and audio thread.
    inline static thread_local bool workerOwner=false;
    PluginLocalContext() noexcept {
        fiber_=CreateFiberEx(64*1024,8*1024*1024,FIBER_FLAG_FLOAT_SWITCH,dispatch,this);
    }
    PluginLocalContext(const PluginLocalContext &)=delete;
    PluginLocalContext &operator=(const PluginLocalContext &)=delete;
    ~PluginLocalContext(){
        if(fiber_){
            if(forAudio_)--preparedAudio_;
            DeleteFiber(fiber_);
        }
    }
    // WASAPI delivers start and stop on its audio thread, outside the data
    // callback. A persistent thread can take a different graph without a
    // second start notification. Prepare its caller fiber even if the first
    // graph has no private context. Leave an existing fiber scheduler alone.
    static void deviceStarted(bool persistent=false) noexcept {
        deviceRunning_=true;
        if((persistent || preparedAudio_.load()) && !IsThreadAFiber())
            deviceFiber_=ConvertThreadToFiberEx(nullptr,FIBER_FLAG_FLOAT_SWITCH);
    }
    static void deviceStopped() noexcept {
        deviceRunning_=false;
        if(deviceFiber_ && IsThreadAFiber() && GetCurrentFiber()==deviceFiber_)
            ConvertFiberToThread();
        deviceFiber_=nullptr;
    }
    template<class Action> void run(Action action) {
        if(!fiber_ || pending_){action();return;}
        const bool convert=!IsThreadAFiber();
        // Direct offline callers and initialization may enter temporarily.
        // A synth added mid-stream can wait until the next device start for
        // private state. Never allocate a caller fiber in the device callback.
        if(convert && (deviceRunning_ || !ConvertThreadToFiberEx(nullptr,FIBER_FLAG_FLOAT_SWITCH))){
            action();
            return;
        }
        Call call{GetCurrentFiber(),[](void *p){(*static_cast<Action *>(p))();},&action,_mm_getcsr(),{}};
        pending_=&call;
        SwitchToFiber(fiber_);
        if(convert)ConvertFiberToThread();
        if(call.failure)std::rethrow_exception(call.failure);
    }
    void prime() {
        // Touch this fiber's CRT storage before the first real-time call.
        if(!fiber_ || forAudio_)return;
        run([]{(void)_errno();});
        forAudio_=true;
        ++preparedAudio_;
    }
};
}
#endif
