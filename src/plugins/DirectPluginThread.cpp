// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "plugins/DirectPluginThread.h"
#ifdef _WIN64
#include "platform/windows/WindowOwner.h"
#include "core/PluginFormat.h"
#include <ole2.h>
#include <algorithm>
#include <deque>
#include <mutex>
#include <optional>
#include <thread>
namespace cw {
thread_local DirectPluginThread *DirectPluginThread::current_=nullptr;
namespace {
struct Signal {
    HANDLE event=CreateEventW(nullptr,FALSE,FALSE,nullptr);
    Signal(){if(!event)throw std::runtime_error("Cannot create plug-in thread event");}
    ~Signal(){CloseHandle(event);}
    Signal(const Signal &)=delete;
};
void waitForControl(HANDLE handle) noexcept {
    // A native editor can send a synchronous message to its parent while
    // showing or closing. Dispatch sent messages only, never new UI commands.
    for(;;){
        const auto result=MsgWaitForMultipleObjectsEx(1,&handle,INFINITE,QS_SENDMESSAGE,MWMO_INPUTAVAILABLE);
        if(result==WAIT_OBJECT_0)return;
        if(result!=WAIT_OBJECT_0+1)std::terminate();
        MSG message{};
        PeekMessageW(&message,nullptr,0,0,PM_NOREMOVE|PM_QS_SENDMESSAGE);
    }
}
}
struct DirectPluginThread::Loop {
    struct Call {
        void (*run)(void *) noexcept;
        void *argument;
        HANDLE ready;
        Call *next=nullptr;
        std::uint64_t feedbackThrough=0;
    };
    Signal wake,finished,pollReady;
    std::mutex mutex;
    Call *first=nullptr,*last=nullptr;
    struct Job {
        std::function<void()> run;
        std::uint64_t feedbackThrough;
    };
    std::deque<Job> jobs;
    std::deque<std::function<void()>> feedback;
    std::uint64_t feedbackTaken=0;
    bool pumping=false;
    bool closing=false,busy=false;
    bool polling=false,deferPoll=false;
    std::thread thread;
    explicit Loop(DirectPluginThread &owner)
        :thread([this,&owner,window=applicationWindowOwner()]{
            const auto com=OleInitialize(nullptr);
            current_=&owner;
            directEditorOwner()={window,GetCurrentProcessId()};
            run();
            directEditorOwner()={};
            current_=nullptr;
            if(SUCCEEDED(com))OleUninitialize();
            SetEvent(finished.event);
        }){}
    ~Loop(){
        {std::lock_guard lock(mutex);closing=true;}
        SetEvent(wake.event);
        waitForControl(finished.event);
        thread.join();
    }
    // Caller holds mutex. Do not enqueue another page behind a modal
    // probe, bulk operation or a failed poll in the same GUI frame.
    bool canPoll() const noexcept {
        return !DirectEditorFrame::current_->deferred_ && !polling && !deferPoll &&
               !busy && !first && jobs.empty();
    }
    void run(){
        for(;;){
            dispatchMessages();
            Call *sync=nullptr;
            std::function<void()> job;
            {
                std::lock_guard lock(mutex);
                deferPoll=false;
                // A snapshot, seek or edit cannot read the controller before
                // a preceding poll, or wait for later polls. Keep the ordinary
                // job queue (e.g. bulk preset preparation) out of this fence.
                if(first && first->feedbackThrough==feedbackTaken){
                    busy=true;
                    sync=first;
                    first=first->next;
                    if(!first)last=nullptr;
                }else if(!first && !jobs.empty() && jobs.front().feedbackThrough<=feedbackTaken){
                    // Once older feedback is complete, an editor open must
                    // run even if other slots keep posting new values. A
                    // synchronous request may already have drained past it.
                    busy=true;
                    job=std::move(jobs.front().run);
                    jobs.pop_front();
                }else if(!feedback.empty()){
                    pumping=true;
                    ++feedbackTaken;
                    job=std::move(feedback.front());
                    feedback.pop_front();
                }else if(closing)return;
            }
            if(sync){
                sync->run(sync->argument);
                {
                    std::lock_guard lock(mutex);
                    busy=false;
                }
                SetEvent(sync->ready);
            }else if(job){
                job();
                job={};
                std::lock_guard lock(mutex);
                busy=pumping=false;
            }
            else MsgWaitForMultipleObjectsEx(1,&wake.event,INFINITE,QS_ALLINPUT,MWMO_INPUTAVAILABLE);
        }
    }
};
DirectPluginThread::DirectPluginThread()=default;
DirectPluginThread::~DirectPluginThread()=default;
void DirectPluginThread::start(){
    if(!loop_)loop_=std::make_unique<Loop>(*this);
}
bool DirectPluginThread::idle() const {
    if(!loop_)return true;
    std::lock_guard lock(loop_->mutex);
    return !loop_->busy && !loop_->pumping && loop_->feedback.empty() &&
           loop_->jobs.empty() && !loop_->first && !instances_.load();
}
void DirectPluginThread::dispatchMessages(){
    if(!current_)return;
    MSG message{};
    for(int n=0;n<64 && PeekMessageW(&message,nullptr,0,0,PM_REMOVE);++n){
        TranslateMessage(&message);
        DispatchMessageW(&message);
    }
}
void DirectPluginThread::dispatchSentMessages() noexcept {
    MSG message{};
    PeekMessageW(&message,nullptr,0,0,PM_NOREMOVE|PM_QS_SENDMESSAGE);
}
void DirectPluginPool::drainMidiTasks() const noexcept {
    if(previousMidiTask_.valid())DirectPluginThread::waitForSnapshot(previousMidiTask_);
}
DirectPluginThread &DirectPluginPool::available(){
    for(const auto &thread:threads_)if(thread->idle())return *thread;
    auto thread=std::make_unique<DirectPluginThread>();
    thread->start();
    return *threads_.emplace_back(std::move(thread));
}
std::shared_ptr<DirectPluginThread> DirectPluginPool::legacyOwner(const std::filesystem::path &path){
    if(pluginFileKind(path)!="vst2")return {};
    // Unlike VST3, VST2 has no separate module-enter/module-exit pair.
    // A DLL can acquire thread-local resources in the first effOpen and
    // release them only on the last effClose, in either track order.
    const auto binary=std::filesystem::absolute(path).lexically_normal();
    for(auto &slot:legacy_)
        if(CompareStringOrdinal(binary.c_str(),-1,slot.binary.c_str(),-1,TRUE)==CSTR_EQUAL)
            return slot.owner;
    for(auto &slot:legacy_)if(slot.owner.use_count()==1 && slot.owner->idle()){
        slot.binary=binary;
        return slot.owner;
    }
    auto thread=std::make_shared<DirectPluginThread>();
    thread->start();
    legacy_.push_back({binary,thread});
    return thread;
}
DirectPluginThread &DirectPluginPool::forLoad(const std::filesystem::path &path,DirectPluginThread *fallback){
    if(auto legacy=legacyOwner(path))return *legacy;
    if(!fallback)return available();
    // A preset can be the first operation on the shared insert thread,
    // e.g. after loading a project with only bypassed effects.
    fallback->start();
    return *fallback;
}
void DirectPluginThread::postFeedback(std::function<void()> task){
    {
        std::lock_guard lock(loop_->mutex);
        loop_->feedback.push_back(std::move(task));
    }
    SetEvent(loop_->wake.event);
}
void DirectPluginThread::post(std::function<void()> task){
    if(!loop_)throw std::logic_error("Plug-in thread is not started");
    {
        std::lock_guard lock(loop_->mutex);
        loop_->jobs.push_back({std::move(task),loop_->feedbackTaken+loop_->feedback.size()});
    }
    SetEvent(loop_->wake.event);
}
bool DirectPluginThread::tryPostDisplay(std::function<void()> task){
    {
        std::unique_lock lock(loop_->mutex,std::try_to_lock);
        if(!lock || !loop_->canPoll())return false;
        loop_->jobs.push_back({std::move(task),loop_->feedbackTaken+loop_->feedback.size()});
    }
    SetEvent(loop_->wake.event);
    return true;
}
void DirectPluginThread::call(void (*run)(void *) noexcept,void *arg,bool poll) const noexcept {
    // UI polling has at most one outstanding call per loop. A nested
    // synchronous request (e.g. from SendMessage) owns a separate event.
    std::optional<Signal> ready;
    if(!poll)ready.emplace();
    Loop::Call call{run,arg,poll?loop_->pollReady.event:ready->event};
    {
        std::lock_guard lock(loop_->mutex);
        if(poll){
            if(!loop_->canPoll())return;
            loop_->polling=true;
        }
        // A visible editor can poll behind headless receivers on the same
        // thread. The still-unclaimed stack call remains withdrawable.
        call.feedbackThrough=loop_->feedbackTaken+loop_->feedback.size();
        if(loop_->last)loop_->last->next=&call;
        else loop_->first=&call;
        loop_->last=&call;
    }
    SetEvent(loop_->wake.event);
    if(!poll){waitForControl(call.ready);return;}
    // A plug-in window can stay inside a native move, menu or modal
    // message loop for seconds. Withdraw only an unclaimed stack task.
    // Once the SDK owns it, maintain the synchronous completion boundary.
    if(WaitForSingleObject(call.ready,2)!=WAIT_OBJECT_0){
        {
            std::lock_guard lock(loop_->mutex);
            if(loop_->first==&call){
                loop_->first=call.next;
                if(!loop_->first)loop_->last=nullptr;
                loop_->polling=false;
                loop_->deferPoll=true; // Don't spend another timeout per receiver.
                DirectEditorFrame::current_->deferred_=true;
                return;
            }
        }
        waitForControl(call.ready);
    }
    std::lock_guard lock(loop_->mutex);
    loop_->polling=false;
}
DirectPluginThread *directPluginOwner(const IInstrument &source) noexcept {
    const auto *owned=dynamic_cast<const DirectPluginOwner *>(&source);
    return owned?&owned->controlThread():nullptr;
}
bool DirectPluginOwner::readDisplay(IInstrument &plugin,bool live,const KeepHiddenPluginParameter &keep,
                                    std::vector<PluginParameter> &result) {
    const auto query=[&](const KeepHiddenPluginParameter &filter){
        return thread_.pollEditor([&]{result=plugin.displayParameters(live,filter);});
    };
    std::vector<std::uint32_t> hidden;
    // Only UI refresh requests can outlive their frame. A plug-in can
    // spend tens of milliseconds naming a large bank on the first call.
    // The SDK owner only receives stable IDs and its own lifetime token.
    if(DirectPluginThread::routineEditorFrame()){
        using namespace std::chrono_literals;
        if(!displayQuery_.valid()){
            if(!keep)displayKeep_.clear();
            // A stack dispatch to post another job would require waiting
            // for the owner twice. Either claim this task on the owner or
            // cancel it before it can enter the SDK after a modal dialog.
            struct Request {
                std::atomic_flag claimed{};
                std::promise<DisplayResult> completion;
            };
            auto request=std::make_shared<Request>();
            auto future=request->completion.get_future();
            if(!thread_.tryPostDisplay([request,life=lifetime(),source=&plugin,live,wanted=displayKeep_]{
                if(request->claimed.test_and_set(std::memory_order_relaxed) || life.expired())return;
                try {
                    DisplayResult page;
                    page.live=live;
                    page.values=source->displayParameters(live,[&](std::uint32_t id){
                        page.hidden.push_back(id);
                        return std::find(wanted.begin(),wanted.end(),id)!=wanted.end();
                    });
                    page.finished=std::chrono::steady_clock::now();
                    request->completion.set_value(std::move(page));
                }catch(...){request->completion.set_exception(std::current_exception());}
            }))return false;
            if(future.wait_for(1ms)!=std::future_status::ready){
                if(request->claimed.test_and_set(std::memory_order_relaxed))
                    displayQuery_=std::move(future);
                return false;
            }
            displayQuery_=std::move(future);
        }else{
            // A new modal loop may have opened since this page was read.
            // A stale page cannot be used to initiate synchronous edits.
            if(displayQuery_.wait_for(0s)!=std::future_status::ready || !thread_.pollEditor([]{}))return false;
        }
        auto page=displayQuery_.get();
        if(page.live!=live || std::chrono::steady_clock::now()-page.finished>250ms)return false;
        result=std::move(page.values);
        // Only the GUI may ask which hidden controls still have focus.
        // Discover a newly hidden control in one frame and fetch its value
        // asynchronously on the next, including a pending slider release.
        displayKeep_.clear();
        if(keep)for(auto id:page.hidden)
            if(keep(id))displayKeep_.push_back(id);
        if(!page.hidden.empty()){
            std::erase_if(result,[&](const auto &p){
                return p.hidden && std::find(displayKeep_.begin(),displayKeep_.end(),p.id)==displayKeep_.end();
            });
            for(auto id:displayKeep_)
                if(std::ranges::find(result,id,&PluginParameter::id)==result.end())return false;
        }
        return true;
    }
    if(!keep)return query({});
    if(!query([&](std::uint32_t id){hidden.push_back(id);return false;}))return false;
    std::erase_if(hidden,[&](std::uint32_t id){return !keep(id);});
    if(hidden.empty())return true;
    return query([&](std::uint32_t id){return std::find(hidden.begin(),hidden.end(),id)!=hidden.end();});
}
}
#endif
