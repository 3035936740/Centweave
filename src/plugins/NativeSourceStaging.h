// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include "core/Model.h"
#include "plugins/PluginHost.h"
#include <atomic>
#include <filesystem>
#include <future>
#include <memory>
#include <optional>
#include <thread>
namespace cw {
class DirectPluginPool;
struct PreparedPluginSource {
    enum class Phase {Pending,Ready,Failed,Canceled};
    const std::thread::id owner=std::this_thread::get_id();
    Channel descriptor;
    std::filesystem::path root,worker;
    double rate=48000;bool offline=false,claimed=false;
    std::uint64_t afterPump=0;
    std::atomic<Phase> phase{Phase::Pending};
    std::uint32_t latency=0;
    std::uint32_t bridgeFrames=512;
    std::optional<Vst3RestartEditRoute> restartProjectEdits; // Compatible ordinary direct VST3.
    std::vector<PluginOutputBus> outputs;
    std::vector<std::uint32_t> automation;
    std::string error;
    std::unique_ptr<IInstrument> owned; // GUI only; workers read immutable metadata after Ready.
    IInstrument *active=nullptr; // GUI only, cleared before its owning object is released.
    std::unique_ptr<IInstrument> claim();
    void detach(IInstrument *) noexcept;
};
class NativeSourceStaging {
    const std::thread::id owner_=std::this_thread::get_id();
    std::uint64_t pumps_=0;
    std::vector<std::shared_ptr<PreparedPluginSource>> sources_;
    std::unique_ptr<IInstrument> openSource(const std::shared_ptr<PreparedPluginSource> &);
#ifdef _WIN64
    struct Opening;
    DirectPluginPool *threads_=nullptr;
    std::shared_ptr<Opening> opening_;
    std::future<void> loading_;
    void discardOpening() noexcept;
#endif
public:
    NativeSourceStaging()=default;
#ifdef _WIN64
    explicit NativeSourceStaging(DirectPluginPool *threads):threads_(threads){}
#endif
    NativeSourceStaging(const NativeSourceStaging &)=delete;
    NativeSourceStaging &operator=(const NativeSourceStaging &)=delete;
    ~NativeSourceStaging();
    std::shared_ptr<PreparedPluginSource> request(const Channel &,const std::filesystem::path &root,double rate,bool offline,const std::filesystem::path &worker,std::uint32_t bridgeFrames=512);
    void pump(); // GUI owner. One staged creation at a time, independent of audio.
    void cancelUnclaimed();
    // GUI only. Release an unclaimed receiver on its SDK owner without
    // waiting for the native destructor. Never pass a live graph receiver.
    void retire(std::unique_ptr<IInstrument>) noexcept;
    void close(); // GUI owner; compiler/engine must stop using claimed objects first.
};
}
