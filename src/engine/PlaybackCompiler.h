// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include "engine/AudioEngine.h"
#include <thread>
namespace cw {
// One GUI producer, one worker. Immutable snapshots and private builtin preparation; no native plugin access.
class PlaybackCompiler {
    struct Impl;
    std::unique_ptr<Impl> impl_;
    std::uint64_t enqueue(std::shared_ptr<const Document> before,std::shared_ptr<const Document> after,
                          PlaybackCompileContext,bool loopBoundary);
public:
    struct Result {
        std::uint64_t ticket=0,generation=0;
        bool loopBoundary=false,sourceChange=false,retryMidi=false,midiEventsOnly=false;
        std::optional<PlaybackCursorSnapshot> retryAfterLoop;
        std::shared_ptr<const Document> after;
        std::unique_ptr<PlaybackPlanUpdate> update;
        std::unique_ptr<RenderPlan> stoppedScore;
        std::string error;
        std::thread::id compilerThread;
        double milliseconds=0;
    };
    PlaybackCompiler();
    ~PlaybackCompiler();
    PlaybackCompiler(const PlaybackCompiler &)=delete;
    PlaybackCompiler &operator=(const PlaybackCompiler &)=delete;
    std::uint64_t submit(std::shared_ptr<const Document> before,std::shared_ptr<const Document> after,PlaybackCompileContext,bool loopBoundary=false);
    // Same single cancellable worker, no receiver history or live deltas.
    std::uint64_t submitStopped(std::shared_ptr<const Document>,double rate);
    void cancel(); // Never waits for compilation; destructor joins the cancellable worker.
    std::unique_ptr<Result> take(); // Non-blocking GUI poll.
    std::uint64_t runningTicket() const noexcept;
    std::uint64_t cancelledJobs() const noexcept;
};
// One control owner; owns this preview's compiler/mailbox while capture keeps
// editing a separate take. Does not mutate Document, History or UI read guards.
// Caller keeps loop recording/publication enabled and stops audio before reset.
class LoopPlaybackPreview {
public:
    enum class Kind { Arrangement, Automation, LiveEdit };
private:
    AudioEngine &engine_;
    const Kind kind_;
    PlaybackCompiler compiler_;
    std::shared_ptr<const Document> actual_,desired_,queuedAfter_;
    std::shared_ptr<LoopPlaybackPublication> queued_;
    std::unique_ptr<PlaybackCompiler::Result> ready_;
    std::uint64_t generation_=0,ticket_=0,adoptions_=0;
    bool restoring_=false,boundaryFallback_=false,queuedLive_=false;
    std::string error_;
    void fail(std::string);
public:
    LoopPlaybackPreview(AudioEngine &,std::shared_ptr<const Document> actual,Kind kind=Kind::Arrangement);
    ~LoopPlaybackPreview();
    LoopPlaybackPreview(const LoopPlaybackPreview &)=delete;
    LoopPlaybackPreview &operator=(const LoopPlaybackPreview &)=delete;
    void request(std::shared_ptr<const Document>,bool cancelUnapplied=false);
    void restore(std::shared_ptr<const Document>); // Cancel unapplied work; restore if adopted.
    void retry(); // Explicit retry after an error, retaining desired data.
    void pump(); // Nonblocking poll; cold SDK preparation is pumped on this owner.
    void resetStopped(); // Device quiescent: discard transient preview lifecycle.
    std::shared_ptr<const Document> actual()const noexcept{return actual_;}
    const std::string &error()const noexcept{return error_;}
    bool settled()const{return !ticket_ && !ready_ && !queued_ && error_.empty() && *actual_==*desired_;}
    bool restoring()const noexcept{return restoring_;}
    std::uint64_t adoptions()const noexcept{return adoptions_;}
};
}
