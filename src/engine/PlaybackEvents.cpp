// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "engine/PlaybackEvents.h"
#include <unordered_set>

namespace cw {
void PlaybackEvents::Page::indexChase(){
    // Each pitch point contains the exact cumulative frequency integral.
    // While seeking over a complete page, just the final point per voice is
    // needed. Keep every gate and expression, in the original tie order.
    std::unordered_set<std::uint64_t> seen;
    for(std::size_t i=events.size();i-->0;){
        const auto &event=events[i];
        if(event.pitch && !seen.insert(event.id).second)continue;
        chase.push_back(std::uint16_t(i));
    }
    std::reverse(chase.begin(),chase.end());
}
void PlaybackEvents::Pages::append(std::shared_ptr<const Page> page){
    const auto end=count+page->events.size();
    while(lookup.size()*stride<end)lookup.push_back(list.size());
    list.push_back({count,std::move(page)});
    count=end;
}
std::vector<PlaybackEvent> &PlaybackEvents::edit(){
    if(pages_){
        std::vector<PlaybackEvent> copy;
        copy.reserve(size());
        for(const auto &entry:pages_->list)
            copy.insert(copy.end(),entry.page->events.begin(),entry.page->events.end());
        flat_=std::move(copy);
        pages_.reset();
    }
    return flat_;
}
PlaybackEvents PlaybackEvents::replace(std::size_t first,std::size_t last,const std::vector<PlaybackEvent> &window) const {
    if(!pages_ || first>last || last>size())throw std::out_of_range("Playback page replacement");
    const auto &old=pages_->list;
    auto head=pages_->pageAt(first);
    auto tail=pages_->pageAt(last);
    // Include partial boundary pages and absorb a short neighbor if needed.
    if(tail<old.size() && old[tail].start<last)++tail;
    if(head && old[head-1].page->events.size()<stride)--head;
    const auto offset=[&](std::size_t p){return p==old.size()?size():old[p].start;};
    const auto start=offset(head);
    const auto prefix=first-start;
    const auto n=[&]{return prefix+window.size()+offset(tail)-last;};
    if(tail<old.size() && n() && n()<stride)++tail;
    auto next=std::make_shared<Pages>();
    next->list.reserve(old.size()+window.size()/stride+2);
    for(std::size_t i=0;i<head;++i)next->append(old[i].page);
    next->build(n(),[&](std::size_t i)->const PlaybackEvent &{
        if(i<prefix)return (*this)[start+i];
        if(i-prefix<window.size())return window[i-prefix];
        return (*this)[last+i-prefix-window.size()];
    });
    for(std::size_t i=tail;i<old.size();++i)next->append(old[i].page);
    PlaybackEvents result;
    result.pages_=std::move(next);
    return result;
}
} // namespace cw
