// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include <array>
#include <atomic>
#include <bit>
#include <cstdint>
#include <optional>
#include <vector>
namespace cw {
// Audio-owner history for automation applied downstream of plugin delay.
class PlaybackAutomationClock {
    struct Segment {
        std::uint64_t renderStart=0, firstFrame=0, loopStart=0, loopEnd=0, quantumFloor=0;
    };
    static constexpr std::size_t capacity=512;
    std::array<Segment,capacity> history_{};
    std::size_t first_=0,count_=0;
    bool retimed_=false;
public:
    struct Position {
        std::uint64_t frame=0, untilDiscontinuity=UINT64_MAX, quantumFloor=0;
    };
    // Return the same control floor as delayed(rendered,0), without a history lookup.
    std::uint64_t observe(std::uint64_t rendered,std::uint64_t frame,std::uint64_t loopStart,std::uint64_t loopEnd) noexcept;
    Position delayed(std::uint64_t rendered,std::uint64_t delay) const noexcept;
    void markRetime() noexcept {retimed_=true;}
    bool retimed() const noexcept {return retimed_;}
    void reset() noexcept {first_=count_=0;retimed_=false;}
private:
    static Position locate(const Segment &,std::uint64_t elapsed) noexcept;
};
enum class PlaybackCursorMode : std::uint8_t {Unprepared,Stopped,Playing,CountIn,Audition,InputOnly,Postroll,SourceTransition,Finished};
enum class Sf2ReplayOrigin : std::uint8_t {Linear,Seek,Loop};
struct PlaybackCursorSnapshot {
    static constexpr std::uint8_t unavailable=255;
    std::uint64_t epoch=0,generation=0,frame=0,transportIteration=0,loopStart=0,loopEnd=0;
    std::uint64_t planRevision=0;
    double sampleRate=0;
    std::uint32_t callbackFrames=0;
    std::uint64_t replayFrame=0;
    std::uint32_t replayMask=0,noteReplayMask=0; // Current-iteration notes can be known while older tails are not replayable.
    Sf2ReplayOrigin replayOrigin=Sf2ReplayOrigin::Linear;
    std::uint8_t channels=0;
    PlaybackCursorMode mode=PlaybackCursorMode::Unprepared;
    bool accepting=false,consumed=false,loop=false;
    std::array<std::uint8_t,32> cachedFrames=[] {std::array<std::uint8_t,32> a{};a.fill(unavailable);return a;}();
};
struct Sf2LoopHistory {
    static constexpr std::size_t maxChanges=8;
    struct EventCut {
        static constexpr std::uint32_t all=UINT32_MAX;
        std::uint32_t notes=0,midi=0;
    };
    struct PlanChange {
        std::uint64_t frame=0,revision=0;
        EventCut outgoing,incoming;
        bool donorConsumesBoundary=false;
    };
    struct PitchRetarget {std::uint64_t id;double hz;std::size_t channel;};
    PlaybackCursorSnapshot opening;
    std::array<PlanChange,maxChanges> changes{};
    std::size_t count=0;
};
// One publisher (audio owner, or stopped-device owner), arbitrary readers.
// Every payload word is atomic: no C++ data race hidden behind a sequence lock.
// Sequential consistency makes the version/payload ordering explicit. Readers
// retry at most twice, never wait for a callback or retain engine pointers.
class PlaybackCursorMailbox {
    static_assert(std::atomic<std::uint64_t>::is_always_lock_free);
    std::atomic<std::uint64_t> sequence_{0},epoch_{0},generation_{0},frame_{0},iteration_{0},
        loopStart_{0},loopEnd_{0},rate_{0},flags_{0},replayFrame_{0},replayMask_{0},noteReplayMask_{0};
    std::array<std::atomic<std::uint64_t>,4> cache_{};
    std::atomic<std::uint64_t> planRevision_{0};
    struct CompletedSlot {
        std::atomic<std::uint64_t> sequence{0},generation{0},revision{0},iteration{0},first{0},last{0},mask{0},count{0};
        struct PlanChange {
            std::atomic<std::uint64_t> frame{0},revision{0},outgoing{0},incoming{0};
            std::atomic<bool> donorConsumesBoundary{false};
        };
        std::array<PlanChange,Sf2LoopHistory::maxChanges> changes{};
        std::array<std::atomic<std::uint64_t>,4> cache{};
    };
    std::array<CompletedSlot,16> completed_{};
    std::size_t nextCompleted_=0; // Audio owner or stopped owner.
public:
    struct Sf2Tail {
        std::uint64_t id=0,instance=0,scope=0,iteration=0;
    };
private:
    struct TailSlot {
        std::atomic<std::uint64_t> sequence{0},generation{0},iteration{0},count{0};
        struct Voice {
            std::atomic<std::uint64_t> id{0},instance{0},scope{0},iteration{0};
        };
        std::array<Voice,128> voices{};
    };
    std::array<TailSlot,32> tails_{};
public:
    void publishSf2Tails(std::size_t channel,std::uint64_t generation,std::uint64_t iteration,
        const Sf2Tail *tails,std::size_t count) noexcept;
    std::vector<Sf2Tail> sf2Tails(std::size_t channel,std::uint64_t generation,std::uint64_t iteration) const;
    void publishCompletedSf2Loop(const Sf2LoopHistory &,std::uint64_t end) noexcept;
    void clearCompletedSf2Loops() noexcept;
    std::optional<Sf2LoopHistory> completedSf2History(std::uint64_t generation,std::uint64_t iteration) const noexcept;
    // Single-revision view for clients that need the original plan as a whole.
    std::optional<PlaybackCursorSnapshot> completedSf2Loop(std::uint64_t generation,std::uint64_t iteration) const noexcept;
    void publish(const PlaybackCursorSnapshot &s) noexcept {
        sequence_.fetch_add(1);
        planRevision_.store(s.planRevision);
        epoch_.store(s.epoch);generation_.store(s.generation);frame_.store(s.frame);iteration_.store(s.transportIteration);
        loopStart_.store(s.loopStart);loopEnd_.store(s.loopEnd);rate_.store(std::bit_cast<std::uint64_t>(s.sampleRate));
        replayFrame_.store(s.replayFrame);replayMask_.store(s.replayMask);noteReplayMask_.store(s.noteReplayMask);
        const auto flags=std::uint64_t(s.callbackFrames)|(std::uint64_t(s.channels)<<32)|
            (std::uint64_t(s.mode)<<40)|(std::uint64_t(s.accepting)<<48)|
            (std::uint64_t(s.consumed)<<49)|(std::uint64_t(s.loop)<<50)|(std::uint64_t(s.replayOrigin)<<51);
        flags_.store(flags);
        for(unsigned word=0;word<4;++word){std::uint64_t packed=0;for(unsigned i=0;i<8;++i)packed|=std::uint64_t(s.cachedFrames[word*8+i])<<(i*8);cache_[word].store(packed);}
        sequence_.fetch_add(1);
    }
    std::optional<PlaybackCursorSnapshot> read() const noexcept {
        for(unsigned attempt=0;attempt<2;++attempt){
            const auto before=sequence_.load();if(!before || (before&1))continue;
            PlaybackCursorSnapshot s;s.epoch=epoch_.load();s.generation=generation_.load();s.frame=frame_.load();s.transportIteration=iteration_.load();
            s.planRevision=planRevision_.load();
            s.loopStart=loopStart_.load();s.loopEnd=loopEnd_.load();s.sampleRate=std::bit_cast<double>(rate_.load());
            s.replayFrame=replayFrame_.load();s.replayMask=std::uint32_t(replayMask_.load());s.noteReplayMask=std::uint32_t(noteReplayMask_.load());
            const auto flags=flags_.load();s.callbackFrames=std::uint32_t(flags);s.channels=std::uint8_t(flags>>32);
            s.mode=PlaybackCursorMode(std::uint8_t(flags>>40));s.accepting=bool((flags>>48)&1);s.consumed=bool((flags>>49)&1);s.loop=bool((flags>>50)&1);
            s.replayOrigin=Sf2ReplayOrigin((flags>>51)&3);
            for(unsigned word=0;word<4;++word){const auto packed=cache_[word].load();for(unsigned i=0;i<8;++i)s.cachedFrames[word*8+i]=std::uint8_t(packed>>(i*8));}
            if(sequence_.load()==before)return s;
        }
        return {};
    }
};
}
