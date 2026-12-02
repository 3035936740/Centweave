// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "engine/PlaybackCursor.h"
#include "../tools/RealtimeAllocationTrace.h"
#include <barrier>
#include <future>
#include <iostream>
#include <stdexcept>
#include <vector>
using namespace cw;
void check(bool v,const char *s){if(!v)throw std::runtime_error(s);}
PlaybackCursorSnapshot sample(std::uint64_t n){
    PlaybackCursorSnapshot s;s.epoch=n;s.planRevision=n*3;s.generation=n^0x12345678;s.frame=n*257;s.transportIteration=n*17;
    s.loopStart=n+3;s.loopEnd=n+1000;s.sampleRate=48000.25+double(n%3);s.callbackFrames=unsigned(n%8192);
    s.replayFrame=n*13;s.replayMask=std::uint32_t(n*31);s.noteReplayMask=std::uint32_t(n^0xa53177u);s.replayOrigin=Sf2ReplayOrigin(n%3);
    s.channels=32;s.mode=n%2?PlaybackCursorMode::Playing:PlaybackCursorMode::Stopped;s.accepting=bool(n%2);s.consumed=bool(n%3);s.loop=bool(n%5);
    for(unsigned i=0;i<32;++i)s.cachedFrames[i]=std::uint8_t((n+i)%64);return s;
}
bool consistent(const PlaybackCursorSnapshot &s){
    const auto expected=sample(s.epoch);
    return s.generation==expected.generation && s.planRevision==expected.planRevision && s.frame==expected.frame && s.transportIteration==expected.transportIteration &&
        s.loopStart==expected.loopStart && s.loopEnd==expected.loopEnd && s.sampleRate==expected.sampleRate &&
        s.callbackFrames==expected.callbackFrames && s.channels==expected.channels && s.mode==expected.mode &&
        s.accepting==expected.accepting && s.consumed==expected.consumed && s.loop==expected.loop && s.cachedFrames==expected.cachedFrames &&
        s.replayFrame==expected.replayFrame && s.replayMask==expected.replayMask && s.noteReplayMask==expected.noteReplayMask && s.replayOrigin==expected.replayOrigin;
}
int main(){try{
    PlaybackCursorMailbox mailbox;check(!mailbox.read(),"Unpublished clock returned fabricated data");
    auto s=sample(1);probe::Allocations allocations;probe::enter(&allocations);mailbox.publish(s);const auto initial=mailbox.read();probe::leave();
    check(initial && consistent(*initial),"Clock fields did not round trip");check(!allocations.allocations && !allocations.deallocations,"Clock publication/read allocated");
    std::barrier start(4);std::atomic<bool> done=false;std::vector<std::future<std::uint64_t>> readers;
    for(unsigned i=0;i<3;++i)readers.push_back(std::async(std::launch::async,[&]{
        std::uint64_t count=0;const auto first=mailbox.read();check(first && consistent(*first),"Initial reader data torn");start.arrive_and_wait();
        do{if(auto current=mailbox.read()){check(consistent(*current),"Reader observed mixed callback fields");++count;}}while(!done.load());
        const auto final=mailbox.read();check(final && final->epoch==50000 && consistent(*final),"Final published clock lost");return count;
    }));
    start.arrive_and_wait();for(std::uint64_t n=2;n<=50000;++n)mailbox.publish(sample(n));done=true;
    std::uint64_t reads=0;for(auto &reader:readers)reads+=reader.get();check(reads>=3,"Clock readers never ran");
    std::cout<<"PASS playback cursor mailbox: 50000 publications, three concurrent readers, correlated epoch/frame/rate/loop/cache/full-note-replay fields, bounded snapshots and zero host C++ publish/read allocations; reads="<<reads<<'\n';return 0;
}catch(const std::exception &e){std::cerr<<e.what()<<'\n';return 1;}}
