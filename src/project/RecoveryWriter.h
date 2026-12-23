// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include "project/ProjectIO.h"
#include <condition_variable>
#include <exception>
#include <memory>
#include <mutex>
#include <new>
#include <thread>
#include <utility>
namespace cw {
class RecoveryWriter {
    struct Job {Document document;std::filesystem::path path;};
    std::mutex mutex_;std::condition_variable wake_,idle_;
    std::unique_ptr<Job> pending_;bool busy_=false,closing_=false;std::exception_ptr error_;
    const std::filesystem::path resourceBase_;
    std::thread worker_;
    static std::string describeError(const std::exception_ptr &error){
        try{std::rethrow_exception(error);}
        catch(const std::exception &e){return e.what();}
        catch(...){return "Unknown recovery write failure";}
    }
    void run(){
        for(;;){
            std::unique_ptr<Job> job;
            {std::unique_lock lock(mutex_);wake_.wait(lock,[&]{return closing_ || bool(pending_);});if(!pending_)return;job=std::move(pending_);busy_=true;}
            // Copying an error string here can itself throw after a failed save.
            std::exception_ptr error;
            try{saveProject(job->document,job->path,resourceBase_);}catch(...){error=std::current_exception();}
            job.reset();
            bool idle;
            {std::lock_guard lock(mutex_);if(error)std::swap(error_,error);busy_=false;idle=!pending_;}
            if(idle)idle_.notify_all();
        }
    }
public:
    explicit RecoveryWriter(std::filesystem::path base = {}) : resourceBase_(std::move(base)),worker_([this]{run();}){}
    RecoveryWriter(const RecoveryWriter &)=delete;
    ~RecoveryWriter(){ {std::lock_guard lock(mutex_);closing_=true;}wake_.notify_one();worker_.join();}
    void submit(const Document &document,const std::filesystem::path &path){
        auto job=std::make_unique<Job>(document,path);
        {std::lock_guard lock(mutex_);if(closing_)throw std::runtime_error("Recovery writer closing");pending_.swap(job);}
        wake_.notify_one();
    }
    // Non-audio thread; tests and explicit shutdown barriers only.
    void flush(){std::unique_lock lock(mutex_);idle_.wait(lock,[&]{return !busy_ && !pending_;});}
    std::string takeError(){
        std::exception_ptr error;
        {std::lock_guard lock(mutex_);std::swap(error,error_);}
        if(!error)return {};
        try{return describeError(error);}
        catch(const std::bad_alloc &){return "Save failed";}
    }
};
}
