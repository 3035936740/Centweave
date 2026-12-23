// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include "instruments/IInstrument.h"
#include <algorithm>
#include <compare>
#include <cstdint>
#include <iterator>
#include <memory>
#include <optional>
#include <stdexcept>
#include <vector>

namespace cw {
// Live deltas only need the frequency and its exact phase history. Keep
// the same sample anchor, signed origin and double precision as the score.
struct PlaybackPitchPoint {
    std::uint64_t frame;
    double hz,elapsedSeconds,sampleOffsetSeconds;
    std::int64_t pitchOriginFrame;
    std::uint64_t pitchAnchorFrame;
    double frequencySeconds;
    bool hasPitchHistory;
    NotePlaybackHistory historyAt(std::uint64_t at,double rate) const noexcept {
        if(!hasPitchHistory){const auto age=elapsedSeconds+double(at-frame)/rate;return {age,hz*age,sampleOffsetSeconds};}
        return {(double(at)-double(pitchOriginFrame))/rate,frequencySeconds+hz*(double(at)-double(pitchAnchorFrame))/rate,sampleOffsetSeconds};
    }
};
struct PlaybackEvent {
    std::uint64_t frame, id;
    double hz, velocity;
    bool on;
    std::size_t channel = 0;
    bool pitch = false;
    double elapsedSeconds = 0;
    unsigned expression=0; // 1 pressure, 2 brightness, 3 volume.
    double expressionValue=0,pressure=-1,brightness=-1; // Negative held values mean absent.
    bool hasPitchHistory=false;
    std::int64_t pitchOriginFrame=0;
    std::uint64_t pitchAnchorFrame=0;
    double frequencySeconds=0;
    MidiControlAddress midi{};
    bool midiReleased=false,midiSostenuto=false; // Chase-only flags; source note data is unchanged.
    std::optional<MidiProgramSelection> midiProgram; // Preset at original source Note On, not at seek time.
    double sampleOffsetSeconds=0;
    PlaybackVoiceIdentity playback;
    std::int64_t expressionFrame=INT64_MIN,pressureFrame=INT64_MIN,brightnessFrame=INT64_MIN;
    std::uint64_t pluginProgramReceiver=0; // Bound source epoch; zero keeps the ordinary instrument path.
    std::uint64_t captureOrder=0; // Valid source Note On anchor, scoped by Clip and MIDI channel.
    std::optional<double> inputMasterCents; // Complete-Hz onset's separate manager component.
    bool mpeMember=false;
    bool tempoPitchFromIdentity=false;
    double volume=-1; // Chase value; -1 leaves the voice at unity gain.
    double pan=0;
    bool fixedPitch=false; // No later pitch events in this compiled note.
    PlaybackPitchPoint pitchPoint() const noexcept {
        return {frame,hz,elapsedSeconds,sampleOffsetSeconds,pitchOriginFrame,pitchAnchorFrame,
                frequencySeconds,hasPitchHistory};
    }
    NotePlaybackHistory historyAt(std::uint64_t at,double rate) const noexcept {
        return pitchPoint().historyAt(at,rate);
    }
    bool operator==(const PlaybackEvent &) const = default;
};
// Most scores are built and read as a flat vector. A dense reference pitch
// sweep uses immutable pages instead, so live and stopped edits can share the
// unchanged prefix/suffix. Reads never detach, allocate or take a lock.
class PlaybackEvents {
    static constexpr std::size_t stride=512;
    struct Page {
        std::vector<PlaybackEvent> events;
        std::vector<std::uint16_t> chase;
        void indexChase();
    };
    struct Pages {
        struct Entry {std::size_t start;std::shared_ptr<const Page> page;};
        std::vector<Entry> list;
        std::vector<std::size_t> lookup;
        std::size_t count=0;
        std::size_t pageAt(std::size_t i) const noexcept {
            if(i==count)return list.size();
            const auto p=lookup[i/stride];
            return p+std::size_t(i>=list[p].start+list[p].page->events.size());
        }
        void append(std::shared_ptr<const Page> page);
        template<class Read> static std::shared_ptr<const Page> makePage(std::size_t first,std::size_t last,Read &read){
            auto page=std::make_shared<Page>();
            page->events.reserve(last-first);
            for(auto i=first;i<last;++i)page->events.push_back(read(i));
            page->indexChase();
            return page;
        }
        template<class Read> void build(std::size_t n,Read read){
            // Each page covers one or two strides, except a short final page.
            // Thus an index lookup crosses at most one page boundary.
            const auto pages=(n+2*stride-1)/(2*stride);
            for(std::size_t p=0;p<pages;++p)
                append(makePage(n*p/pages,n*(p+1)/pages,read));
        }
    };
    std::vector<PlaybackEvent> flat_;
    std::shared_ptr<const Pages> pages_;
public:
    class const_iterator {
        const PlaybackEvents *owner_=nullptr;
        std::ptrdiff_t index_=0;
    public:
        using difference_type=std::ptrdiff_t;
        using value_type=PlaybackEvent;
        using reference=const PlaybackEvent &;
        using pointer=const PlaybackEvent *;
        using iterator_category=std::random_access_iterator_tag;
        const_iterator()=default;
        const_iterator(const PlaybackEvents *owner,difference_type index):owner_(owner),index_(index){}
        reference operator*() const noexcept {return (*owner_)[index_];}
        pointer operator->() const noexcept {return &**this;}
        reference operator[](difference_type n) const noexcept {return (*owner_)[index_+n];}
        auto operator<=>(const const_iterator &) const=default;
        const_iterator &operator++() noexcept {++index_;return *this;}
        const_iterator &operator--() noexcept {--index_;return *this;}
        const_iterator operator++(int) noexcept {auto it=*this;++*this;return it;}
        const_iterator operator--(int) noexcept {auto it=*this;--*this;return it;}
        const_iterator &operator+=(difference_type n) noexcept {index_+=n;return *this;}
        const_iterator &operator-=(difference_type n) noexcept {index_-=n;return *this;}
        friend const_iterator operator+(const_iterator it,difference_type n) noexcept {return it+=n;}
        friend const_iterator operator+(difference_type n,const_iterator it) noexcept {return it+=n;}
        friend const_iterator operator-(const_iterator it,difference_type n) noexcept {return it-=n;}
        friend difference_type operator-(const_iterator a,const_iterator b) noexcept {return a.index_-b.index_;}
    };
    using value_type=PlaybackEvent;
    bool paged() const noexcept {return bool(pages_);}
    std::size_t size() const noexcept {return pages_?pages_->count:flat_.size();}
    bool empty() const noexcept {return !size();}
    const_iterator begin() const noexcept {return {this,0};}
    const_iterator end() const noexcept {return {this,std::ptrdiff_t(size())};}
    auto rbegin() const noexcept {return std::make_reverse_iterator(end());}
    auto rend() const noexcept {return std::make_reverse_iterator(begin());}
    const PlaybackEvent &operator[](std::size_t i) const noexcept {
        if(!pages_)return flat_[i];
        const auto &entry=pages_->list[pages_->pageAt(i)];
        return entry.page->events[i-entry.start];
    }
    const PlaybackEvent &at(std::size_t i) const {
        if(i>=size())throw std::out_of_range("Playback event index");
        return (*this)[i];
    }
    const PlaybackEvent &front() const noexcept {return (*this)[0];}
    const PlaybackEvent &back() const noexcept {return (*this)[size()-1];}
    bool operator==(const PlaybackEvents &b) const {
        if(!pages_ && !b.pages_)return flat_==b.flat_;
        return pages_==b.pages_ || std::ranges::equal(*this,b);
    }
    // Compiler-only mutable access. Never called by the render thread.
    std::vector<PlaybackEvent> &edit();
    void push_back(const PlaybackEvent &e){edit().push_back(e);}
    PlaybackEvents &operator=(std::vector<PlaybackEvent> events){
        flat_=std::move(events);pages_.reset();return *this;
    }
    template<class Read> void buildPages(std::size_t n,Read read){
        auto pages=std::make_shared<Pages>();
        pages->build(n,read);
        pages_=std::move(pages);
        std::vector<PlaybackEvent>().swap(flat_);
    }
    // Independent page storage can be filled concurrently. Only the compiler
    // appends to the ordered lookup table, after all the workers have joined.
    template<class Read,class Ranges> void buildPages(std::size_t n,Read read,Ranges ranges){
        const auto count=(n+2*stride-1)/(2*stride);
        std::vector<std::shared_ptr<const Page>> ready(count);
        ranges(count,[&](std::size_t first,std::size_t last){
            for(auto p=first;p<last;++p)
                ready[p]=Pages::makePage(n*p/count,n*(p+1)/count,read);
        });
        auto pages=std::make_shared<Pages>();
        pages->list.reserve(count);
        pages->lookup.reserve((n+stride-1)/stride);
        for(auto &page:ready)pages->append(std::move(page));
        pages_=std::move(pages);
        std::vector<PlaybackEvent>().swap(flat_);
    }
    PlaybackEvents replace(std::size_t first,std::size_t last,const std::vector<PlaybackEvent> &window) const;
    template<class Visit> void chasePrefix(std::size_t end,Visit visit) const {
        std::size_t at=0;
        if(pages_)for(const auto &[start,page]:pages_->list){
            if(start+page->events.size()>end)break;
            for(const auto index:page->chase)visit(page->events[index]);
            at=start+page->events.size();
        }
        for(;at<end;++at)visit((*this)[at]);
    }
};
} // namespace cw
