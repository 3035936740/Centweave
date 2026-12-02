// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "plugins/LivePluginProgramInput.h"
#include "plugins/PluginInputContinuation.h"
#include "plugins/PluginHost.h"
#include "plugins/PreparedProgramInstrument.h"
#include "plugins/RemoteInstrument.h"
#include "../tools/RealtimeAllocationTrace.h"
#include <array>
#include <algorithm>
#include <cmath>
#include <chrono>
#include <iostream>
#include <thread>
using namespace cw;
static void check(bool value,const char *message){if(!value)throw std::runtime_error(message);}
static void verifyPreparedTail(const std::filesystem::path &path,const std::filesystem::path &worker,bool offline){
    const bool isolated=!worker.empty();
    const MidiControlAddress address{9,2};
    const auto makeReceiver=[&]{
        auto plugin=isolated?makeRemotePlugin(worker,path,48000,0,{},512):makePlugin(path,48000,0,{});
        plugin->setOfflineRender(offline);
        return plugin;
    };
    constexpr unsigned presetAt=512,releaseAt=1024,end=3072,block=64,tailFrames=704;
    std::vector<PreparedProgramInstrument::Receiver> receivers;
    receivers.push_back({1,address,std::nullopt,presetAt,makeReceiver()});
    receivers.push_back({2,address,7,UINT64_MAX,makeReceiver()});
    PreparedProgramInstrument instrument(std::move(receivers),48000,true);
    const auto latency=instrument.latencyFrames();
    std::vector<float> pcm(end*2);
    std::exception_ptr failure;
    probe::Allocations allocations;
    std::thread audio([&]{
        try{
            for(unsigned at=0;at<end;at+=block){
                probe::enter(&allocations);
                {
                    struct Leave {~Leave(){probe::leave();}} leave;
                    instrument.setEventProjectFrame(at);
                    if(at==0){
                        check(instrument.restoreMidiProgramReceiverState(address,{},1) &&
                              instrument.controlChange(address,7,127) &&
                              instrument.controlChange(address,64,127) &&
                              instrument.controlChange(address,66,0) &&
                              instrument.startMidiNoteInProgramReceiver(1,71,431,1,{},address),
                              "Could not start sustained timeline note");
                    }else if(at==256){
                        check(instrument.controlChange(address,1,107) && instrument.controlChange(address,1,108),
                              "Could not arm timeline tail change");
                    }else if(at==presetAt){
                        check(instrument.selectMidiProgramReceiver(address,2,7),"Could not change timeline preset");
                        instrument.noteOff(71);
                    }else if(at==releaseAt){
                        check(instrument.controlChange(address,64,0),"Could not release retired timeline receiver");
                    }
                    instrument.render(pcm.data()+2*at,block);
                    check(!instrument.takeProcessingError(),"Dynamic tail interrupted the timeline receiver");
                }
                if(isolated && !offline)std::this_thread::sleep_for(std::chrono::milliseconds(2));
            }
        }catch(...){failure=std::current_exception();}
        instrument.stopProcessing();
    });
    audio.join();
    if(failure)std::rethrow_exception(failure);
    check(!instrument.takeRestartRequest() && !instrument.logicalVoices() &&
          !instrument.releaseTailFrames(end),"Timeline tail update lost conservative transport bounds");
    check(!allocations.allocations && !allocations.deallocations,"Timeline tail update allocated or freed host objects");
    constexpr double pi=3.14159265358979323846;
    const auto amplitude=offline?.04:.02;
    double error=0;
    for(unsigned at=latency;at<end;++at){
        const auto source=at-latency;
        const auto envelope=source<releaseAt?1.:source-releaseAt<tailFrames?
            double(tailFrames-(source-releaseAt))/tailFrames:0.;
        const auto expected=amplitude*std::sin(2*pi*431*source/48000.)*envelope;
        for(unsigned side=0;side<2;++side)error=std::max(error,std::abs(double(pcm[2*at+side])-expected));
    }
    if(error>=4e-6)std::cerr<<"TIMELINE_TAIL_DETAIL isolated="<<isolated<<" offline="<<offline<<" error="<<error<<'\n';
    check(error<4e-6,"Timeline program change truncated the dynamically extended release");
    std::cout<<"PASS timeline dynamic release tail isolated="<<isolated<<" offline="<<offline
             <<" latency="<<latency<<" frames="<<tailFrames<<" maxError="<<error<<" hotNewDelete=0\n";
}
int main(int argc,char **argv){try{
    check(argc==4,"Application, metadata INFO CLAP and program-rescan VST3 required");
    for(unsigned kind=0;kind<2;++kind)for(bool isolated:{false,true})for(bool offline:{false,true}){
        const bool clap=kind==0;const auto path=std::filesystem::absolute(argv[kind+2]),worker=isolated?std::filesystem::absolute(argv[1]):std::filesystem::path{};
        auto budget=isolated?makeRemotePlugin(worker,path,48000,0):makePlugin(path,48000,0,{});budget->setOfflineRender(offline);
        const auto origin=capturePluginState(*budget);
        LivePluginProgramInput input({path,worker,48000,0,origin,512,0,offline},std::move(budget));
        PluginInputContinuation snapshot;snapshot.origin=origin;
        snapshot.controls=clap?std::vector<PluginPresetControl>{MidiCCMessage{2,7,127},MidiCCMessage{2,64,127},PluginPresetParameter{0,.4}}:
            std::vector<PluginPresetControl>{MidiCCMessage{2,7,51},MidiProgramMessage{2,7},MidiCCMessage{11,7,60},MidiProgramMessage{2,3}};
        input.prime(snapshot,0);std::uint64_t frame=0;probe::Allocations trace;
        const auto advance=[&](unsigned count,unsigned action){
            check(count && count%64==0,"Invalid test block count");std::vector<float> output(count*2);std::exception_ptr failure;
            std::thread audio([&]{try{
                probe::enter(&trace);{struct Leave{~Leave(){probe::leave();}}leave;
                    if(action==1)check(input.noteOn(71,2,431,1,frame),"Preserved receiver rejected Note On");
                    if(action==2)check(input.noteOff(71,frame),"Preserved receiver rejected Note Off");
                    if(action==3)check(input.controller(2,64,0,frame),"Preserved receiver rejected pedal release");
                    if(action==4)check(input.controller(2,1,103,frame),"Live presentation rescan request rejected");
                }
                for(unsigned at=0;at<count;at+=64){
                    probe::enter(&trace);{struct Leave{~Leave(){probe::leave();}}leave;
                        input.process(frame);check(input.render(output.data()+at*2,64),"Preserved live receiver render failed");frame+=64;
                    }
                    // Pace the asynchronous realtime bridge; this is not a hardware latency benchmark.
                    if(isolated && !offline)std::this_thread::sleep_for(std::chrono::milliseconds(2));
                }input.stopProcessing();
            }catch(...){failure=std::current_exception();}});audio.join();if(failure)std::rethrow_exception(failure);input.pump();check(!input.status().failed,"Preserved live input failed after metadata refresh");return output;
        };
        const auto latency=input.latencyFrames();const auto warmCount=unsigned((latency+512+63)/64*64);const auto warm=advance(warmCount,0);
        for(unsigned at=0;at<latency;++at)check(std::abs(warm[at*2])<1e-8 && std::abs(warm[at*2+1])<1e-8,"Prepared DSP output leaked during initial admission latency");
        const auto on=advance(4096,1),off=advance(4096,2);double maximum=0;
        const double base=2*(.1*51/127.+.2*60/127.)+.003,factor=offline?2:1;
        for(unsigned at=latency+64;at<4096;++at){
            const double expected=clap?.008*std::sin(2*3.14159265358979323846*.6+2*3.14159265358979323846*431*(at-latency)/48000.):base+.01*51/127.;
            const double held=clap?.008*std::sin(2*3.14159265358979323846*.6+2*3.14159265358979323846*431*(4096+at-latency)/48000.):base;
            for(unsigned ch=0;ch<2;++ch){maximum=std::max(maximum,std::abs(double(on[at*2+ch])-factor*expected));maximum=std::max(maximum,std::abs(double(off[at*2+ch])-factor*held));}
        }
        if(clap){
            const auto presentation=advance(4096,4);
            for(unsigned at=latency+64;at<4096;++at){const auto expected=factor*.008*std::sin(2*3.14159265358979323846*.6+2*3.14159265358979323846*431*(8192+at-latency)/48000.);
                for(unsigned ch=0;ch<2;++ch)maximum=std::max(maximum,std::abs(double(presentation[at*2+ch])-expected));}
            const auto retained=input.captureContinuation();check(!retained.failed && std::any_of(retained.controls.begin(),retained.controls.end(),[](const auto &event){const auto *cc=std::get_if<MidiCCMessage>(&event);return cc && cc->channel==2 && cc->controller==1 && cc->value==103;}),"Presentation-only notification quarantined or discarded live MIDI history");
        }
        if(maximum>=4e-6)std::cerr<<"PRESERVED_DSP_DETAIL kind="<<kind<<" isolated="<<isolated<<" offline="<<offline<<" error="<<maximum<<" latency="<<latency<<'\n';
        check(maximum<4e-6,"Live handoff reloaded DSP, lost sustain, replayed a Program or changed the independent waveform");
        if(clap){const auto released=advance(unsigned((latency+1024+63)/64*64),3);for(unsigned at=released.size()/2-256;at<released.size()/2;++at)for(unsigned ch=0;ch<2;++ch)check(std::abs(released[at*2+ch])<1e-7,"Pedal-up left the preserved DSP sounding");}
        check(!trace.allocations && !trace.deallocations,"Live preserved DSP path allocated or destroyed host objects during audio");
        std::cout<<"LIVE_PRESERVED_DSP kind="<<kind<<" isolated="<<isolated<<" offline="<<offline<<" latency="<<latency<<" startupSilent=1 maxError="<<maximum<<" sustainPreserved="<<clap<<" hotNewDelete=0\n";
    }
    for(bool isolated:{false,true})for(bool offline:{false,true}){
        const auto path=std::filesystem::absolute(argv[2]);
        const auto worker=isolated?std::filesystem::absolute(argv[1]):std::filesystem::path{};
        auto budget=isolated?makeRemotePlugin(worker,path,48000,0):makePlugin(path,48000,0,{});
        budget->setOfflineRender(offline);
        const auto origin=capturePluginState(*budget);
        LivePluginProgramInput input({path,worker,48000,0,origin,512,0,offline},std::move(budget));
        PluginInputContinuation initial;
        initial.origin=origin;
        initial.controls={MidiCCMessage{2,7,127},MidiCCMessage{2,64,127},MidiProgramMessage{2,0}};
        input.prime(initial,0);
        const auto latency=input.latencyFrames();
        std::uint64_t frame=0;
        probe::Allocations allocations;
        const auto advance=[&](unsigned frames,auto events){
            std::vector<float> pcm(frames*2);
            std::exception_ptr failure;
            std::thread audio([&]{
                try{
                    probe::enter(&allocations);
                    const bool admitted=events();
                    probe::leave();
                    check(admitted,"Could not queue live tail test input");
                    for(unsigned at=0;at<frames;at+=64){
                        probe::enter(&allocations);
                        input.process(frame);
                        const bool rendered=input.render(pcm.data()+2*at,64);
                        probe::leave();
                        check(rendered,"Dynamic tail broke live receiver rendering");
                        frame+=64;
                        if(isolated && !offline)std::this_thread::sleep_for(std::chrono::milliseconds(2));
                    }
                }catch(...){failure=std::current_exception();}
                input.stopProcessing();
            });
            audio.join();
            if(failure)std::rethrow_exception(failure);
            input.pump();
            check(input.accepting() && !input.status().failed,"Tail-only notification closed live MIDI input");
            return pcm;
        };
        const auto idle=[] {return true;};
        (void)advance(1024,idle);
        const auto noteAt=frame;
        (void)advance(1024,[&]{return input.noteOn(471,2,431,1,frame);});
        const auto changedAt=frame;
        const auto changed=advance(1024,[&]{return input.controller(2,1,107,frame) &&
                                                  input.controller(2,1,108,frame);});
        constexpr double pi=3.14159265358979323846;
        const double amplitude=offline?.04:.02;
        double maximum=0;
        const auto compare=[&](const auto &samples,std::uint64_t first,std::uint64_t released){
            for(std::size_t i=0;i<samples.size()/2;++i){
                const auto at=first+i-latency;
                const auto envelope=at<released?1.:at-released<704?double(704-(at-released))/704:0.;
                const auto expected=amplitude*std::sin(2*pi*431*double(at-noteAt)/48000.)*envelope;
                for(unsigned ch=0;ch<2;++ch)maximum=std::max(maximum,std::abs(double(samples[2*i+ch])-expected));
            }
        };
        compare(changed,changedAt,UINT64_MAX); // Tail metadata can change while a voice is held.
        const auto oldKey=input.status().readyRequestKey;
        (void)advance(64,[&]{return input.program(2,7,frame);});
        const auto deadline=std::chrono::steady_clock::now()+std::chrono::seconds(8);
        while(input.status().readyRequestKey<=oldKey){
            check(std::chrono::steady_clock::now()<deadline,"Replacement Program did not admit");
            (void)advance(64,idle);
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        (void)advance(1024,[&]{return input.noteOff(471,frame);});
        const auto releaseAt=frame;
        const auto tail=advance(2048,[&]{return input.controller(2,64,0,frame);});
        compare(tail,releaseAt,releaseAt);
        (void)advance(64,idle);
        check(input.status().active==2 && !input.captureContinuation().failed,
              "Finished tail was not retired or its valid MIDI history was quarantined");
        if(maximum>=4e-6)std::cerr<<"LIVE_TAIL_DETAIL isolated="<<isolated<<" offline="<<offline<<" error="<<maximum<<'\n';
        check(maximum<4e-6,"Live tail update truncated the release or changed its waveform");
        check(!allocations.allocations && !allocations.deallocations,"Live tail update allocated or freed host objects on audio");
        std::cout<<"PASS live dynamic release tail isolated="<<isolated<<" offline="<<offline
                 <<" latency="<<latency<<" frames=704 maxError="<<maximum<<" hotNewDelete=0\n";
    }
    for(bool isolated:{false,true})for(bool offline:{false,true})
        verifyPreparedTail(std::filesystem::absolute(argv[2]),
                           isolated?std::filesystem::absolute(argv[1]):std::filesystem::path{},offline);
    std::cout<<"PASS live input DSP ownership, supported metadata refresh, nonserialized sustain and preparation-audio mask\n";return 0;
}catch(const std::exception &e){std::cerr<<e.what()<<'\n';return 1;}}
