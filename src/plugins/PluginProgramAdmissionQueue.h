// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include "plugins/PluginProgramVoices.h"
namespace cw {
// One creating control owner submits/collects, one processing owner consumes.
// The queue must outlive its consumer; stop/detach that consumer, then destroy
// the queue on its creating control owner.
// It transfers prepared instances, never raw input Note/CC or plugin-loading jobs.
class PluginProgramAdmissionQueue {
public:
    static constexpr unsigned capacity=8;
    enum class Outcome {Accepted,Refused,Cancelled,Stale};
    struct Token {std::uint64_t id=0,generation=0;bool operator==(const Token &)const=default;};
    struct Completion {
        Token token;MidiControlAddress address;unsigned program=0;
        std::uint64_t receiverKey=0;std::optional<std::uint64_t> retiredKey;
        Outcome outcome=Outcome::Refused;
    };
    struct Result {Completion completion;std::unique_ptr<PluginProgramVoices::PreparedReceiver> envelope;};
private:
    enum class State {Empty,Queued,Dispatched,Accepted,Refused,Cancelled,Stale};
    struct Slot {
        std::atomic<State> state{State::Empty};std::atomic<bool> cancel{false};
        Completion completion; // Immutable while queued; cancel() may read it.
        Outcome outcome=Outcome::Refused;std::optional<std::uint64_t> retiredKey;
        std::unique_ptr<PluginProgramVoices::PreparedReceiver> envelope;
    };
    std::array<Slot,capacity> slots_;
    const std::thread::id owner_=std::this_thread::get_id();
    std::atomic<std::uint64_t> generation_{1};
    std::uint64_t written_=0,collected_=0; // Control owner only.
    std::uint64_t consumed_=0; // Processing owner only.
    std::optional<Completion> inFlight_; // Processing owner; explicit routing ack.
    static_assert(std::atomic<std::uint64_t>::is_always_lock_free && std::atomic<State>::is_always_lock_free);
    void requireOwner()const;
public:
    PluginProgramAdmissionQueue()=default;
    PluginProgramAdmissionQueue(const PluginProgramAdmissionQueue &)=delete;
    PluginProgramAdmissionQueue &operator=(const PluginProgramAdmissionQueue &)=delete;
    // Full/invalid-owner refusal never consumes the caller's envelope.
    std::optional<Token> submit(std::unique_ptr<PluginProgramVoices::PreparedReceiver> &,MidiControlAddress,unsigned program);
    // True records a cancellation request while still queued, not a guarantee
    // of cancellation: the consumer may already have crossed its commit check.
    // The final completion is authoritative; committed work is not undone.
    bool cancel(Token);
    // Future consumption rejects older generations. Already-consumed outcomes
    // keep their original generation; selection code must check it on receipt.
    std::uint64_t invalidate();
    std::uint64_t generation()const noexcept{return generation_.load(std::memory_order_acquire);}
    // Processing owner, once or a bounded number of times at a block boundary.
    // No SDK calls/allocations/destruction/locks. Returns the selection metadata;
    // accepting an instance alone does not switch the current sounding preset.
    std::optional<Completion> processOne(PluginProgramVoices &)noexcept;
    // Processing owner, after removing any old receiver references from its
    // routing table. Until this succeeds, take() cannot reclaim the envelope.
    bool acknowledge(Token)noexcept;
    // Control owner: acquire only after the caller's explicit routing ack. The
    // returned envelope (including any retired SDK object) is reclaimed here.
    std::optional<Result> take();
    std::size_t outstanding()const;
};
}
