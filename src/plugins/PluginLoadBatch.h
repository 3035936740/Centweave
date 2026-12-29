// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include "plugins/PluginWorker.h"
#include <algorithm>
#include <exception>
#include <future>
#include <vector>

namespace cw {
// For a background owner preparing independent worker processes only. Each
// job fills its own, already allocated slot. Never touch a native SDK here.
template<class Load>
void loadIsolatedBatch(std::size_t count,const std::atomic<bool> *cancel,Load load) {
    if(!count)return;
    std::atomic<std::size_t> next{0};
    std::atomic<bool> failed{false};
    const PluginLoadStop stop(failed,cancel);
    std::exception_ptr firstError;
    const auto fail=[&] {
        // Only the first failure records its exception. A waiting child
        // observing the stop below must not mask it as a cancellation.
        if(!failed.exchange(true))firstError=std::current_exception();
    };
    const auto run=[&] {
        try {
            while(!stop.load()){
                const auto index=next.fetch_add(1);
                if(index>=count)break;
                load(index,stop);
            }
        }catch(...){fail();}
    };
    // Futures are joined before any references can expire, even on failure.
    std::vector<std::future<void>> loaders;
    const auto width=std::min<std::size_t>(count,isolatedLoadWidth());
    loaders.reserve(width-1);
    try{
        for(std::size_t i=1;i<width && !stop.load();++i)loaders.push_back(std::async(std::launch::async,run));
        run();
    }catch(...){fail();}
    for(auto &task:loaders)task.get();
    if(firstError)std::rethrow_exception(firstError);
}
}
