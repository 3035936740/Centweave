// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include "instruments/IInstrument.h"
#include <atomic>
#include <chrono>
#include <filesystem>
#include <functional>
#include <future>
#include <memory>
#include <type_traits>
#include <utility>
#include <vector>
namespace cw {
// Only a routine UI frame may defer an editor tick. Share the missed
// dispatch budget across both audio graphs and the preset menu.
class DirectEditorFrame {
#ifdef _WIN64
    friend class DirectPluginThread;
    inline static thread_local DirectEditorFrame *current_=nullptr;
    bool deferred_=false;
#endif
public:
    template<class F> void poll(F work) {
#ifdef _WIN64
        struct Restore {
            DirectEditorFrame *previous;
            ~Restore(){current_=previous;}
        } restore{std::exchange(current_,this)};
#endif
        work();
    }
};
#ifdef _WIN64
// A Windows SDK message loop for in-process plug-ins. Only control work
// may be submitted here. The engine calls the native DSP directly.
class DirectPluginThread {
    friend class DirectPluginOwner;
    struct Loop;
    std::atomic<unsigned> instances_{0};
    std::unique_ptr<Loop> loop_;
    static thread_local DirectPluginThread *current_;
    static void dispatchSentMessages() noexcept;
    void post(std::function<void()> task);
    void postFeedback(std::function<void()> task);
    bool tryPostDisplay(std::function<void()> task);
    void call(void (*run)(void *) noexcept,void *argument,bool poll) const noexcept;
public:
    DirectPluginThread();
    ~DirectPluginThread();
    DirectPluginThread(const DirectPluginThread &)=delete;
    DirectPluginThread &operator=(const DirectPluginThread &)=delete;
    void start(); // GUI thread, before the first scan. Lazy for isolated hosts.
    bool idle() const;
    static void dispatchMessages(); // SDK owner only, including private preset setup.
    // Teardown must finish pending work before the graph is released. Let
    // a native editor send messages to its parent without pumping new input.
    static void waitForSnapshot(const auto &future) noexcept {
        while(future.wait_for(std::chrono::milliseconds(1))!=std::future_status::ready)
            dispatchSentMessages();
    }
    static DirectPluginThread *current() noexcept {return current_;}
    static bool routineEditorFrame() noexcept {
        return !current_ && DirectEditorFrame::current_;
    }
    template<class F> auto submit(F work) {
        using R=std::invoke_result_t<F>;
        struct Job {F work;std::promise<R> completion;};
        auto job=std::make_shared<Job>(Job{std::move(work),{}});
        auto result=job->completion.get_future();
        post([job]{
            try{
                if constexpr(std::is_void_v<R>){job->work();job->completion.set_value();}
                else job->completion.set_value(job->work());
            }catch(...){job->completion.set_exception(std::current_exception());}
        });
        return result;
    }
    template<class F> auto invoke(F &&work) const -> std::invoke_result_t<F> {
        return dispatch(std::forward<F>(work),false);
    }
    template<class F> bool pollEditor(F &&work) const {
        // A skipped dispatch leaves the result false. No callback is
        // retained past the end of this frame.
        return dispatch([&]{work();return true;},DirectEditorFrame::current_!=nullptr);
    }
private:
    template<class F> auto dispatch(F &&work,bool poll) const -> std::invoke_result_t<F> {
        using R=std::invoke_result_t<F>;
        if(current_==this)return work();
        // Synchronous control calls use a stack task. No queue allocations
        // on each editor tick. Exceptions are rethrown on the calling thread.
        using Value=std::conditional_t<std::is_void_v<R>,bool,R>;
        struct Call {
            F &work;
            Value value{};
            std::exception_ptr error;
        } item{work,{},{}};
        call([](void *arg) noexcept {
            auto &job=*static_cast<Call *>(arg);
            try{
                if constexpr(std::is_void_v<R>)job.work();
                else job.value=job.work();
            }catch(...){job.error=std::current_exception();}
        },&item,poll);
        if(item.error)std::rethrow_exception(item.error);
        if constexpr(!std::is_void_v<R>)return std::move(item.value);
    }
};
class DirectPluginOwner {
    friend class PluginParameterDisplay;
    std::vector<PluginParameter> lastDisplay_;
    struct DisplayResult {
        std::vector<PluginParameter> values;
        std::vector<std::uint32_t> hidden;
        bool live=false;
        std::chrono::steady_clock::time_point finished{};
    };
    std::future<DisplayResult> displayQuery_;
    std::vector<std::uint32_t> displayKeep_;
    // Initial graph work may be pending when a close request synchronously
    // retires the receiver. Both execute on this owner, in priority order.
    std::shared_ptr<const void> lifetime_=std::make_shared<unsigned char>();
public:
    DirectPluginThread &controlThread() const noexcept {return thread_;}
    std::weak_ptr<const void> lifetime() const noexcept {return lifetime_;}
    std::future<void> hideForTransition(IInstrument &plugin){
        // Cancel an unclaimed open. An open already running on this owner
        // finishes before the queued hide, just as for a synchronous close.
        opening_.reset();
        return thread_.submit([life=lifetime(),source=&plugin]{
            if(!life.expired())source->hideEditor();
        });
    }
protected:
    struct EditorRequest {
        explicit EditorRequest(IInstrument &plugin):plugin(plugin){}
        IInstrument &plugin;
        std::atomic<PluginEditorOpenResult> result{PluginEditorOpenResult::Pending};
    };
    // Only the application GUI owns the request. The queued task locks a
    // weak reference on the SDK thread, which also runs the native destructor.
    std::shared_ptr<EditorRequest> opening_;
    DirectPluginThread &thread_;
    // At most one editor or feedback pass per receiver, ordered before subsequent
    // control requests on its owner. A local job can still retire the receiver.
    std::atomic<bool> feedbackQueued_{false};
    std::exception_ptr feedbackError_;
    void checkFeedback() {
        if(!feedbackQueued_.load(std::memory_order_acquire) && feedbackError_)
            std::rethrow_exception(std::exchange(feedbackError_,{}));
    }
    template<class F> void queueFeedback(F work) {
        if(feedbackQueued_.exchange(true,std::memory_order_acq_rel))return;
        try {
            thread_.postFeedback([this,life=lifetime(),work]{
                if(life.expired())return;
                try{work();}
                catch(...){feedbackError_=std::current_exception();}
                feedbackQueued_.store(false,std::memory_order_release);
            });
        }catch(...){
            feedbackQueued_.store(false,std::memory_order_release);
            throw;
        }
    }
    bool readDisplay(IInstrument &,bool,const KeepHiddenPluginParameter &,std::vector<PluginParameter> &);
    explicit DirectPluginOwner(DirectPluginThread &owner):thread_(owner){++thread_.instances_;}
    ~DirectPluginOwner(){--thread_.instances_;}
};
DirectPluginThread *directPluginOwner(const IInstrument &) noexcept;

// A replacement may be opening while the old plug-in is still playing and
// needs editor ticks. Don't queue the constructor in front of those ticks.
// Reuse the loop when the previous instance and all its tasks are gone.
class DirectPluginPool {
    struct LegacySlot {
        std::filesystem::path binary;
        std::shared_ptr<DirectPluginThread> owner;
    };
    // Pattern jobs on the general loops can still hold a private DLL
    // reservation. Drain those jobs before destroying their SDK owners.
    std::vector<LegacySlot> legacy_;
    std::vector<std::unique_ptr<DirectPluginThread>> threads_;
    std::shared_future<void> previousMidiTask_;
public:
    ~DirectPluginPool(){drainMidiTasks();}
    DirectPluginThread &available();
    // Select on the GUI thread, then submit immediately. A batch preparing
    // multiple paths holds reservations until it has posted the SDK calls.
    std::shared_ptr<DirectPluginThread> legacyOwner(const std::filesystem::path &path);
    DirectPluginThread &forLoad(const std::filesystem::path &path,DirectPluginThread *fallback=nullptr);
    // The primary SDK loop can own windows shared by other instances.
    // Keep it alive until all posted private receivers have actually closed.
    void drainMidiTasks() const noexcept;
    // Order private VST2 activation and teardown of detached MIDI receivers.
    // A cancelled or failed launch must wait its turn too. If it never
    // signals, destroying its promise still makes the next wait ready.
    // The SDK owners advance the chain even during a synchronous UI drain.
    template<class F> auto submitMidiTask(DirectPluginThread &owner,bool ordered,F work){
        if(!ordered)return owner.submit([work=std::move(work)]() mutable {return work(nullptr);});
        std::promise<void> opened;
        auto next=opened.get_future().share();
        auto task=owner.submit([previous=previousMidiTask_,opened=std::move(opened),work=std::move(work)]() mutable {
            if(previous.valid())
                while(previous.wait_for(std::chrono::milliseconds(1))!=std::future_status::ready)
                    DirectPluginThread::dispatchMessages();
            return work(&opened);
        });
        previousMidiTask_=std::move(next);
        return task;
    }
};

// Synchronous GUI loads (paused preview, MIDI seeds) share the DLL's
// existing SDK loop. Only the GUI thread may select from its pool.
class GuiVst2Scope {
    inline static thread_local DirectPluginPool *current_=nullptr;
    DirectPluginPool *previous_=current_;
    bool enabled_;
public:
    GuiVst2Scope(DirectPluginPool &pool,bool enabled) noexcept :enabled_(enabled) {
        if(enabled_)current_=&pool;
    }
    ~GuiVst2Scope(){if(enabled_)current_=previous_;}
    GuiVst2Scope(const GuiVst2Scope &)=delete;
    GuiVst2Scope &operator=(const GuiVst2Scope &)=delete;
    static std::shared_ptr<DirectPluginThread> legacyOwner(const std::filesystem::path &path){
        if(!current_ || DirectPluginThread::current())return {};
        return current_->legacyOwner(path);
    }
};
#endif
// One panel draw. Cache only UI values, never project/state snapshots.
class PluginParameterDisplay {
    std::vector<PluginParameter> local_;
public:
    std::span<const PluginParameter> values;
    bool fresh=true;
    PluginParameterDisplay(IInstrument &source,bool live,const KeepHiddenPluginParameter &keep,[[maybe_unused]] bool hold=false){
#ifdef _WIN64
        if(auto *owner=dynamic_cast<DirectPluginOwner *>(&source)){
            if(hold){
                values=owner->lastDisplay_;
                fresh=false;
                return;
            }
            DirectEditorFrame frame;
            frame.poll([&]{fresh=owner->readDisplay(source,live,keep,local_);});
            if(fresh)owner->lastDisplay_=std::move(local_);
            values=owner->lastDisplay_;
            return;
        }
#endif
        local_=source.displayParameters(live,keep);
        values=local_;
    }
    PluginParameterDisplay(const PluginParameterDisplay &)=delete;
};
template<class F> auto invokePluginControl(const IInstrument &plugin,F &&work) -> std::invoke_result_t<F> {
#ifdef _WIN64
    if(auto *thread=directPluginOwner(plugin))return thread->invoke(std::forward<F>(work));
#else
    (void)plugin;
#endif
    return work();
}
}
