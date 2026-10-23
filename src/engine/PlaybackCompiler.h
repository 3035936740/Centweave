// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include "engine/AudioEngine.h"
#include <thread>
namespace cw {
// One GUI producer, one worker. Immutable snapshots and private builtin preparation; no native plugin access.
class PlaybackCompiler {
    struct Impl;
    std::unique_ptr<Impl> impl_;
public:
    struct Result {
        std::uint64_t ticket=0,generation=0;
        bool loopBoundary=false,sourceChange=false;
        std::shared_ptr<const Document> after;
        std::unique_ptr<PlaybackPlanUpdate> update;
        std::string error;
        std::thread::id compilerThread;
        double milliseconds=0;
    };
    PlaybackCompiler();
    ~PlaybackCompiler();
    PlaybackCompiler(const PlaybackCompiler &)=delete;
    PlaybackCompiler &operator=(const PlaybackCompiler &)=delete;
    std::uint64_t submit(std::shared_ptr<const Document> before,std::shared_ptr<const Document> after,PlaybackCompileContext,bool loopBoundary=false);
    void cancel(); // Never waits for compilation; destructor joins the cancellable worker.
    std::unique_ptr<Result> take(); // Non-blocking GUI poll.
    std::uint64_t runningTicket() const noexcept;
    std::uint64_t cancelledJobs() const noexcept;
};
}
