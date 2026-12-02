// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "plugins/PluginHost.h"
#include "plugins/RemoteInstrument.h"
#include "plugins/PluginWorker.h"
#include "plugins/PluginRenderPipeline.h"
#include "engine/SysExDispatch.h"
#include "../tools/RealtimeAllocationTrace.h"
#include <iostream>
#include <thread>
#include <chrono>
using namespace cw;
namespace {
void check(bool value,const char *why){if(!value)throw std::runtime_error(why);}
void near(float value,double expected){if(std::abs(value-expected)>1e-7)throw std::runtime_error("SysEx audio payload/order/offset mismatch");}
struct Oracle {
    unsigned history=0;
    double push(std::span<const std::uint8_t> bytes){unsigned sum=0;for(unsigned i=1;i+1<bytes.size();++i)sum=(33*sum+bytes[i])%16384;history=(history*17+sum)%16384;return history/16384.*.05;}
};
std::vector<std::uint8_t> message(unsigned count,unsigned seed){
    std::vector<std::uint8_t> b(count);b.front()=0xf0;b[1]=0x7d;b.back()=0xf7;
    for(unsigned i=2;i+1<count;++i)b[i]=std::uint8_t((i*17+seed)%128);return b;
}
void await(PluginWorkerAudioClient &client,std::array<float,512> &audio){
    std::uint32_t voices=0;
    for(;;){const auto result=client.wait(audio.data(),voices,10);if(result==PluginWorkerAudioClient::Result::Ready)return;check(result!=PluginWorkerAudioClient::Result::Failed,"SysEx worker failed");}
}
void localAndRemote(const std::filesystem::path &app,const std::filesystem::path &path){
    for(bool isolated:{false,true}){
        auto instrument=isolated?makeRemotePlugin(app,path,48000,0):makePlugin(path,48000,0,{});
        instrument->setOfflineRender(true);check(instrument->midiSysExTransportSupported(),"SysEx transport not advertised");
        std::array<float,512> audio{};
        auto settle=[&](double expected){for(unsigned i=0;i<4;++i){instrument->render(audio.data(),256);check(!instrument->takeProcessingError(),"SysEx render failed");}for(auto x:audio)near(x,expected);};
        settle(0);
        Oracle oracle;
        auto first=message(27,3);const double expected=oracle.push(first);MidiSysExView view{first};
        probe::Allocations trace;probe::enter(&trace);
        const bool accepted=instrument->sendMidiSysExBatch({&view,1});
        std::fill(first.begin(),first.end(),0); // Caller storage may disappear before process.
        instrument->render(audio.data(),256);instrument->render(audio.data(),256);
        probe::leave();
        check(accepted && !trace.allocations && !trace.deallocations,"SysEx queue/render ownership allocated or freed");settle(expected);
        auto valid=message(9,21),bad=valid;bad.back()=0x90;
        const std::array<MidiSysExView,2> invalid{{{valid},{bad}}};
        check(!instrument->sendMidiSysExBatch(invalid),"Malformed batch prefix was accepted");settle(expected);
        std::vector<MidiSysExView> tooMany(65,MidiSysExView{valid});
        check(!instrument->sendMidiSysExBatch(tooMany),"Oversized SysEx count accepted");settle(expected);
        auto longest=message(16384,19);const std::array<MidiSysExView,4> full{{{longest},{longest},{longest},{longest}}};
        const std::array<MidiSysExView,5> overBytes{{{longest},{longest},{longest},{longest},{longest}}};
        check(!instrument->sendMidiSysExBatch(overBytes),"Over-64-KiB batch accepted a partial prefix");settle(expected);
        check(instrument->sendMidiSysExBatch(full),"Exact 64 KiB SysEx batch rejected");
        const MidiSysExView extra{valid};
        check(!instrument->sendMidiSysExBatch({&extra,1}),"Full payload arena accepted another message");
        // Rejection must not consume other event space or damage neighbouring CCs.
        check(instrument->sendMidiCC({2,7,64}),"Payload capacity consumed independent CC event slots");
        double current=0;for(unsigned i=0;i<4;++i)current=oracle.push(longest);
        settle(current+64./127*.1);
        std::vector<MidiSysExView> countLimit(64,MidiSysExView{valid});
        check(instrument->sendMidiSysExBatch(countLimit),"Exact 64-message limit rejected");
        const MidiSysExView single{valid};check(!instrument->sendMidiSysExBatch({&single,1}),"SysEx message limit not enforced");
        for(unsigned i=0;i<64;++i)current=oracle.push(valid);
        settle(current+64./127*.1);
        auto tooLong=message(16385,5);const MidiSysExView over{tooLong};
        check(!instrument->sendMidiSysExBatch({&over,1}),"Oversized single SysEx accepted");
        check(instrument->sendMidiSysExBatch({}),"Empty SysEx batch rejected");
        // Failed native state restores revoke stale capabilities; retry re-scans.
        instrument->stopProcessing();const auto state=instrument->saveState();bool failed=false;
        try{instrument->loadState({1,2,3});}catch(const std::exception &){failed=true;}
        check(failed && !instrument->midiSysExTransportSupported() && !instrument->sendMidiSysExBatch({&single,1}),"Failed state restore retained SysEx transport");
        instrument->loadState(state);check(instrument->midiSysExTransportSupported() && instrument->sendMidiSysExBatch({&single,1}),"Valid state retry did not restore SysEx transport");
        settle(oracle.push(valid)+64./127*.1);
        if(isolated || path.extension()==".clap"){
            std::vector<MidiCCMessage> ccFill(1023,{2,7,64});
            check(instrument->sendMidiCCBatch(ccFill),"Could not fill shared event queue");
            const std::array<MidiSysExView,2> pair{{{valid},{valid}}};
            check(!instrument->sendMidiSysExBatch(pair),"SysEx batch partially filled event queue");
            check(instrument->sendMidiSysExBatch({&single,1}),"Rejected event batch consumed SysEx storage/capacity");
            settle(oracle.push(valid)+64./127*.1);
        }
    }
}
void packets(const std::filesystem::path &app,const std::filesystem::path &path,unsigned pluginDelay){
    PluginWorkerAudioClient client(app,path);check(client.midiSysExTransportSupported(),"Worker SysEx metadata missing");
    auto w=std::make_unique<worker::Wire>();w->frames=256;auto a=message(31,4),b=message(4097,7);
    Oracle oracle;const auto aValue=oracle.push(a),bValue=oracle.push(b);
    check(worker::appendSysEx(*w,{a},31) && worker::appendSysEx(*w,{b},117),"Wire SysEx append failed");
    // Whole-packet validation happens before submission and leaves the client usable.
    auto old=w->events[1].id;w->events[1].id=UINT64_MAX;
    check(!client.submit(*w),"Invalid wire payload range submitted");w->events[1].id=old;
    w->sysex.data[w->sysex.size-1]=0x90;check(!client.submit(*w),"Invalid wire SysEx terminator submitted");w->sysex.data[w->sysex.size-1]=0xf7;
    check(client.submit(*w),"Valid wire SysEx rejected after malformed packets");
    // Shared request takes a byte copy before returning to the producer.
    std::fill(w->sysex.data.begin(),w->sysex.data.end(),0);
    std::array<float,512> audio{};await(client,audio);
    for(unsigned f=0;f<256;++f){const int source=int(f)-int(pluginDelay);near(audio[2*f],source<31?0:source<117?aValue:bValue);near(audio[2*f+1],audio[2*f]);}
}
void fragmented(const std::filesystem::path &app,const std::filesystem::path &path,unsigned pluginDelay){
    PluginWorkerAudioClient client(app,path);PluginRenderPipeline bridge(client,512);
    auto w=std::make_unique<worker::Wire>();w->rate=48000;w->bpm=120;w->tempoIncrement=0;w->looping=0;
    const std::array<unsigned,8> lengths{17,39,200,9,128,64,255,32};
    auto maximum=message(16384,19),shorter=message(31,1);
    Oracle oracle;
    std::vector<std::pair<unsigned,double>> changes;std::array<float,512> audio{};unsigned frame=0;
    for(unsigned block=0;block<40;++block){
        w->frames=lengths[block%lengths.size()];w->projectFrame=frame;w->beat=frame*120./(60*48000);
        w->eventCount=0;w->sysex.clear();
        if(block<2){for(unsigned i=0;i<4;++i){check(worker::appendSysEx(*w,{maximum},0),"Fragment full payload failed");changes.emplace_back(frame,oracle.push(maximum));}}
        else if(block==2 || block==4 || block==7){
            for(unsigned i=0;i<3;++i){const auto offset=i?std::min(i*5,w->frames-1):0;check(worker::appendSysEx(*w,{shorter},offset),"Fragment short payload failed");changes.emplace_back(frame+offset,oracle.push(shorter));}
        }
        check(bridge.processPreparing(*w,audio.data()),"Fragmented SysEx bridge failed");
        for(unsigned i=0;i<w->frames;++i){
            const int source=int(frame+i)-512-int(pluginDelay);double expected=0;
            for(const auto &[at,value]:changes)if(source>=int(at))expected=value;
            near(audio[i*2],expected);near(audio[i*2+1],expected);
        }
        // Exercise lifetime beyond the callback, including partially assembled jobs.
        std::fill(w->sysex.data.begin(),w->sysex.data.end(),0);
        frame+=w->frames;
    }
    check(bridge.drainAndReset(5000),"Fragmented SysEx drain failed");
}
}
namespace {
void timelineAudio(const std::filesystem::path &app,const std::filesystem::path &path){
    auto d=demoDocument();d.bpm=120;d.tempo.clear();d.channels.resize(1);d.patterns.resize(1);d.clips.resize(1);
    auto &p=d.patterns[0];p.notes.clear();p.midiControls.clear();p.midiSysEx.clear();p.midiCaptureId="capture";
    auto add=[&](unsigned frame,unsigned seed,std::uint64_t order){const Beat beat(frame,24000);p.midiSysEx.push_back({"sysex-"+std::to_string(order),beat,d.channels[0].id,message(seed==1?16384:31,seed),order,beat});};
    add(31,1,1);add(117,2,3);add(117,3,2);add(512,4,4);add(1024,5,5);
    auto &clip=d.clips[0];clip.start=Beat();clip.sourceOffset=Beat();clip.length=Beat(1536,24000);clip.repeat=false;
    auto other=d.channels[0];other.id="second";d.channels.push_back(other);
    auto overlap=clip;overlap.id="overlap";overlap.channelId=other.id;overlap.start=Beat(19,24000);d.clips.push_back(overlap);
    auto plan=compileSysExTimeline(d,48000);check(plan.contexts.size()==2 && plan.events.size()==10,"SysEx timeline audio fixture lost contexts");
    // Compilation must own the payload even if the editable project is replaced.
    d=Document{};
    for(bool isolated:{false,true}){
        std::vector<std::unique_ptr<IInstrument>> owned;std::vector<IInstrument *> sources;
        std::vector<std::vector<std::pair<unsigned,double>>> changes(plan.contexts.size());
        std::vector<Oracle> oracles(plan.contexts.size());
        for(const auto &e:plan.events)changes[e.context].push_back({unsigned(e.frame),oracles[e.context].push(plan.sources[e.source].bytes)});
        for(unsigned i=0;i<plan.contexts.size();++i){
            auto source=isolated?makeRemotePlugin(app,path,48000,0):makePlugin(path,48000,0,{});
            source->setOfflineRender(true);check(source->midiSysExTransportSupported(),"Timeline receiver lacks SysEx transport");
            sources.push_back(source.get());owned.push_back(std::move(source));
        }
        std::array<float,512> audio{};std::size_t cursor=0;unsigned at=0,part=0;probe::Allocations trace;
        constexpr unsigned blockSizes[]{1,73,256,19,97};
        while(at<2304){
            probe::enter(&trace);const bool sent=dispatchSysExFrame(plan,sources,at,cursor);probe::leave();check(sent,"Compiled SysEx frame rejected");
            unsigned count=std::min(2304-at,blockSizes[part++%5]);
            if(cursor<plan.events.size())count=std::min(count,unsigned(plan.events[cursor].frame-at));
            check(count>0,"SysEx dispatcher did not consume same-frame events");
            for(unsigned i=0;i<owned.size();++i){
                auto &source=*owned[i];const auto latency=source.latencyFrames();
                probe::enter(&trace);source.render(audio.data(),count);const auto failed=source.takeProcessingError();probe::leave();
                check(!failed,"Timeline plugin processing failed");
                for(unsigned f=0;f<count;++f){
                    const auto sourceFrame=std::int64_t(at+f)-latency;double expected=0;
                    for(const auto &[when,value]:changes[i])if(sourceFrame>=when)expected=value;
                    near(audio[2*f],expected);near(audio[2*f+1],expected);
                }
            }
            at+=count;
        }
        check(cursor==plan.events.size(),"Timeline left scheduled messages unconsumed");
        check(!trace.allocations && !trace.deallocations,"Timeline dispatch/render allocated or freed host objects");
    }
}
}
int main(int argc,char **argv){try{
    check(argc==5,"Usage: sysex-test app clap vst3 native-notes-only-clap");
    for(unsigned kind=0;kind<2;++kind){const std::filesystem::path path=argv[kind+2];localAndRemote(argv[1],path);packets(argv[1],path,kind?64:0);fragmented(argv[1],path,kind?64:0);timelineAudio(argv[1],path);}
    auto bytes=message(7,1);const MidiSysExView value{bytes};
    for(bool isolated:{false,true}){
        auto unsupported=isolated?makeRemotePlugin(argv[1],argv[4],48000,0):makePlugin(argv[4],48000,0,{});
        check(!unsupported->midiSysExTransportSupported() && !unsupported->sendMidiSysExBatch({&value,1}) && unsupported->sendMidiSysExBatch({}),"Unsupported note port accepted SysEx");
    }
    PluginWorkerAudioClient unsupported(argv[1],argv[4]);auto request=std::make_unique<worker::Wire>();
    check(worker::appendSysEx(*request,value) && !unsupported.submit(*request),"Unsupported worker accepted SysEx payload");
    request->eventCount=0;request->sysex.clear();check(unsupported.submit(*request),"Unsupported SysEx rejection poisoned worker");
    std::array<float,512> audio{};await(unsupported,audio);
    std::cout<<"PASS SysEx CLAP/VST3 native/isolated payload ownership, atomic rejection, 16 KiB/64 KiB/64-message boundaries, state failure/retry, sample offsets, fragmented bridge and owned timeline/context audio; host new=0 delete=0\n";
    return 0;
}catch(const std::exception &e){probe::leave();std::cerr<<e.what()<<'\n';return 1;}}
