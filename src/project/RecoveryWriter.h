// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include "project/ProjectIO.h"
#include <condition_variable>
#include <memory>
#include <mutex>
#include <thread>
namespace cw {
class RecoveryWriter {
    struct Job {Document document;std::filesystem::path path;};
    std::mutex mutex_;std::condition_variable wake_,idle_;
    std::unique_ptr<Job> pending_;bool busy_=false,closing_=false;std::string error_;
    std::thread worker_;
    void run(){
        for(;;){
            std::unique_ptr<Job> job;
            {std::unique_lock lock(mutex_);wake_.wait(lock,[&]{return closing_ || bool(pending_);});if(!pending_)return;job=std::move(pending_);busy_=true;}
            std::string error;
            try{saveProject(job->document,job->path);}catch(const std::exception &e){error=e.what();}catch(...){error="Unknown recovery write failure";}
            job.reset();
            {std::lock_guard lock(mutex_);if(!error.empty())error_=std::move(error);busy_=false;if(!pending_)idle_.notify_all();}
        }
    }
public:
    RecoveryWriter(){worker_=std::thread([this]{run();});}
    RecoveryWriter(const RecoveryWriter &)=delete;
    ~RecoveryWriter(){ {std::lock_guard lock(mutex_);closing_=true;}wake_.notify_one();worker_.join();}
    void submit(const Document &document,const std::filesystem::path &path){
        auto job=std::make_unique<Job>(Job{document,path});
        std::unique_ptr<Job> obsolete;
        {std::lock_guard lock(mutex_);if(closing_)throw std::runtime_error("Recovery writer closing");obsolete=std::move(pending_);pending_=std::move(job);}
        wake_.notify_one();
    }
    // Non-audio thread; tests and explicit shutdown barriers only.
    void flush(){std::unique_lock lock(mutex_);idle_.wait(lock,[&]{return !busy_ && !pending_;});}
    std::string takeError(){std::lock_guard lock(mutex_);std::string result;result.swap(error_);return result;}
};
}
