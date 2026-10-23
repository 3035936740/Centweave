// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include <deque>
#include <functional>
#include <future>
#include <mutex>
#include <stdexcept>
#include <thread>
#include <type_traits>
namespace cw {
// Non-realtime only. The owner must pump while waiting for any submitting worker.
class MainThreadTasks {
    const std::thread::id owner_=std::this_thread::get_id();
    std::mutex mutex_;
    std::deque<std::function<void()>> pending_;
    bool closed_=false;
public:
    template<class F> auto invoke(F &&function) -> std::invoke_result_t<F> {
        using Result=std::invoke_result_t<F>;
        if(std::this_thread::get_id()==owner_){
            {std::lock_guard lock(mutex_);if(closed_)throw std::runtime_error("Main-thread tasks closed");}
            return std::forward<F>(function)();
        }
        auto task=std::make_shared<std::packaged_task<Result()>>(std::forward<F>(function));
        auto result=task->get_future();
        {
            std::lock_guard lock(mutex_);
            if(closed_)throw std::runtime_error("Main-thread tasks closed");
            if(pending_.size()>=64)throw std::runtime_error("Main-thread tasks queue full");
            pending_.emplace_back([task]{(*task)();});
        }
        task.reset();
        return result.get();
    }
    std::size_t pump(){
        if(std::this_thread::get_id()!=owner_)throw std::logic_error("Main-thread tasks pumped by wrong thread");
        std::deque<std::function<void()>> ready;
        {std::lock_guard lock(mutex_);ready.swap(pending_);}
        for(auto &task:ready)task();
        return ready.size();
    }
    void close(){
        std::deque<std::function<void()>> abandoned;
        {std::lock_guard lock(mutex_);closed_=true;abandoned.swap(pending_);}
        // Destroy outside the lock; waiting callers receive broken_promise.
    }
    ~MainThreadTasks(){close();}
};
}
