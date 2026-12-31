// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "plugins/HostPitch.h"
#include "app/PluginPitchCalibration.h"
#include "app/AutoPluginPitch.h"
#include "plugins/HostPitchDsp.h"
#include "plugins/PluginHost.h"
#include "plugins/DirectPluginThread.h"
#include "plugins/RemoteInstrument.h"
#include "plugins/MainThreadTasks.h"
#include "plugins/PluginPitchAdjustment.h"
#include "platform/Process.h"
#include "../reuse/openmpt_vst2/VstDefinitions.h"
#include "project/ProjectIO.h"
#include "engine/AudioEngine.h"
#include "engine/PlaybackCompiler.h"
#include "instruments/sampler/SampleAsset.h"
#include "core/Paths.h"
#include "core/PitchLinks.h"
#include <fstream>
#include "core/PluginFormat.h"
#include <nlohmann/json.hpp>
#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <functional>
#include <future>
#include <iostream>
#include <numbers>
#include <stdexcept>
#include <vector>
#ifdef CW_HOST_PITCH_TRACE
#include "../tools/RealtimeAllocationTrace.h"
#include "HostPitchDevice.h"
#endif

namespace {
using namespace cw;
void require(bool pass,const char *what){if(!pass)throw std::runtime_error(what);}
template<class F> void mustFail(F f){
    try{f();}catch(const std::exception &){return;}
    throw std::runtime_error("Invalid host pitch configuration accepted");
}

struct Audit {
    unsigned instances=0,on=0,off=0,bends=0,writes=0;
    double detune=0;
    bool reject=false,touching=false;
};
// A deliberately pitch-deaf, monophonic instrument. No pitch reference
// reaches its output except a 12-EDO key. Separate L/R for two *identical*
// onsets, so a frequency check can distinguish the voices even at unison.
struct Reference : IInstrument {
    double rate,hz=0,phase=0;
    unsigned side=0;
    std::uint64_t held=0;
    Audit &log;
    Reference(double r,Audit &a):rate(r),log(a){++log.instances;}
    bool noteOn(std::uint64_t id,double f,double v) override {
        if(log.reject || held)return false;
        auto k=std::round(12*std::log2(f/440.));
        require(std::abs(f-440*std::exp2(k/12))<1.e-8,"Voice received a pre-bent key");
        held=id;phase=0;side=v>.5;hz=f*std::exp2(log.detune/1200);
        ++log.on;return true;
    }
    void setPitch(std::uint64_t,double) override {++log.bends;}
    void setParameter(std::uint32_t,double) override {++log.writes;}
    bool parameterGestureActive(std::uint32_t id) const override {return id==5 && log.touching;}
    bool setAutomationParameter(std::uint32_t,double) override {++log.writes;return true;}
    void noteOff(std::uint64_t id) override {if(held==id){++log.off;held=0;}}
    MidiCCCapabilities midiCCCapabilities() const override {
        MidiCCCapabilities caps;
        caps.enable(0,123);
        return caps;
    }
    bool sendMidiCCBatch(std::span<const MidiCCMessage> batch) override {
        for(auto m:batch)if(m.controller==123)noteOff(held);
        return true;
    }
    void releaseAllNotes(std::uint64_t) override {held=0;}
    void silence() override {held=0;}
    std::optional<std::uint32_t> tailFrames() const override {return 0;}
    std::size_t logicalVoices() const override {return held?1:0;}
    void render(float *out,int n) override {
        require(n>0 && n<=256,"SDK frame bound");
        std::fill_n(out,2*n,0.f);
        if(held)for(int i=0;i<n;++i){
            out[i*2+side]=float(.2*std::sin(phase*2*std::numbers::pi));
            phase+=hz/rate;phase-=std::floor(phase);
        }
    }
};
using Audio=std::vector<float>;
std::unique_ptr<IInstrument> pool(HostPitchConfig c,double r,Audit &log){
    return makeHostPitchInstrument(r,c,[r,&log]{return std::make_unique<Reference>(r,log);});
}
void render(IInstrument &s,Audio &a,unsigned count,unsigned block=256){
    a.resize(count*2);
    for(unsigned i=0;i<count;i+=block)s.render(a.data()+2*i,int(std::min(block,count-i)));
    require(!s.takeProcessingError(),"Processor fault");
    require(std::ranges::all_of(a,[](float v){return std::isfinite(v);}),"Non-finite samples");
}
double frequency(const Audio &a,unsigned ch,double rate){
    // Estimate the slope by regression across rising zero-crossings. Do not
    // consult the pitch requested by the host or its FFT pitch detector.
    double sx=0,sy=0,sxx=0,sxy=0,n=0;
    for(std::size_t i=2+ch;i<a.size();i+=2)if(a[i-2]<=0 && a[i]>0){
        const double at=double(i/2)-a[i]/(a[i]-a[i-2]);
        sx+=n;sy+=at;sxx+=n*n;sxy+=n*at;++n;
    }
    require(n>10,"No stable reference signal");
    return rate*(n*sxx-sx*sx)/(n*sxy-sx*sy);
}
double cents(double measured,double target){return 1200*std::log2(measured/target);}
double verify(const Audio &a,unsigned ch,double r,double target){
    const auto measured=frequency(a,ch,r);
    const auto error=cents(measured,target);
    if(!(std::abs(error)<.5))std::cerr<<"target "<<target<<" Hz measured "<<measured<<" error "<<error<<" cents\n";
    require(std::abs(error)<.5,"Absolute pitch");
    return measured;
}
void independent(HostPitchMode mode,double r,unsigned block) {
    Audit audit;HostPitchConfig cfg{mode,2};cfg.centre=audit.detune=11.25;
    auto s=pool(cfg,r,audit);
    Audio a;
    const double a4=442;
    require(s->noteOn(71,a4,.4) && s->noteOn(99,a4,.8),"Overlapping onsets");
    render(*s,a,unsigned(r*.22),block);render(*s,a,unsigned(r*.6),block);
    const auto before=verify(a,0,r,a4);verify(a,1,r,a4);
    double worst=0;
    for(double offset:{50.,-50.,177.,-201.,0.}){
        for(int i=1;i<=64;++i){
            s->setPitch(99,a4*std::exp2(i/64.*offset/1200));
            render(*s,a,73,block);
        }
        render(*s,a,unsigned(r*.24),block);render(*s,a,unsigned(r*.65),block);
        const auto after=verify(a,0,r,a4);
        const auto target=a4*std::exp2(offset/1200);
        worst=std::max(worst,std::abs(cents(verify(a,1,r,target),target)));
        require(std::abs(cents(after,before))<.5,"Neighbour was bent");
    }
    s->noteOff(71);
    render(*s,a,unsigned(r*.25),block);render(*s,a,unsigned(r*.4),block);
    for(unsigned i=0;i<a.size();i+=2)require(std::abs(a[i])<1.e-5,"Released note still sounding");
    verify(a,1,r,a4);
    s->noteOff(99);
    require(audit.on==2 && audit.off==2 && !audit.writes && !audit.bends,"Retrigger, lost note-off, or plugin mutation");
    require(s->setAutomationParameter(5,.23) && audit.writes==audit.instances,"Automation did not reach all parts");
    audit.touching=true; // Begin only. No native value has been submitted.
    constexpr auto latch=latchGuardBit|1u;
    s->setEditorReadGuard(latch);
    s->setParameterTouchGuard(latch);
    require(s->automationReadHeld(5,1) && !s->automationReadHeld(5,latch) &&
            s->setAutomationParameter(5,.5) && audit.writes==2*audit.instances,
            "Host pitch suppressed Latch automation before the first edit");
    s->setEditorReadGuard(0);
    s->setParameterTouchGuard(0);
    require(s->setAutomationParameter(5,.75) && audit.writes==3*audit.instances,
            "Host pitch suppressed ordinary playback during a gesture");
    std::cout<<s->pitchSupport()<<" "<<r<<" Hz block "<<block<<" latency "<<s->latencyFrames()
             <<" max stable error "<<worst<<" cents\n";
}
void voiceEdits(HostPitchMode mode,bool automatable){
    struct Patch final : Reference {
        using Reference::Reference;
        double value=0;
        bool automate=false,edited=false;
        std::optional<double> manual;
        std::function<void()> afterRender;
        std::vector<PluginParameter> parameters() override {return {{0,"Gain",value}};}
        bool supportsParameterAutomation(std::uint32_t id) const override {return id==0 && automate;}
        void setParameter(std::uint32_t id,double v) override {if(!id)value=v;}
        bool setManualAutomationParameter(std::uint32_t id,double v) override {
            if(!supportsParameterAutomation(id))return false;
            manual=v;return true;
        }
        bool popPluginEdit(PluginEditEvent &e) override {
            if(!edited)return false;
            edited=false;e={PluginEditKind::Value,0,value};return true;
        }
        void loadState(const std::vector<std::uint8_t> &v) override {value=v.at(0)/10.;manual.reset();}
        // Native processors can discard unconsumed performance events on reset.
        void silence() override {Reference::silence();manual.reset();}
        void render(float *out,int n) override {
            if(manual){value=*manual;manual.reset();}
            Reference::render(out,n);
            if(afterRender)afterRender();
        }
    };
    Audit audit;
    std::vector<Patch *> parts;
    auto s=makeHostPitchInstrument(48000,{mode,2},[&]{
        auto p=std::make_unique<Patch>(48000,audit);
        p->automate=automatable;parts.push_back(p.get());return p;
    });
    require(parts.size()==3,"Missing host pitch voice or spare");
    auto nativeEdit=[&](double value=.8){
        parts.front()->value=value;parts.front()->edited=true;
        PluginEditEvent e;
        require(s->popPluginEdit(e) && e.kind==PluginEditKind::Value && !e.parameter && e.value==value,
                "Host pitch lost the primary editor event");
    };
    Audio a;
    auto check=[&](double expected,const char *what){
        s->mainThreadTick();render(*s,a,256);
        for(auto *p:parts)require(p->value==expected,what);
    };
    nativeEdit();
    check(.8,"Native editor missed an idle pitch copy");
    nativeEdit();
    require(s->setLiveParameter(0,.2),"Host pitch rejected a live edit");
    check(.2,"Pending native edit overrode a later live edit");
    s->stopProcessing();
    nativeEdit();
    s->loadState({4});
    check(.4,"Pending native edit overrode the restored patch");
    if(!automatable)return;
    // Simulate the UI draining another editor event during the primary
    // render, then between the two private copies. No timing or threads needed.
    for(unsigned during:{0u,1u}){
        nativeEdit(.8);
        parts[during]->afterRender=[&]{nativeEdit(.6);};
        render(*s,a,256);
        parts[during]->afterRender={};
        require(parts[0]->value==.6 && parts[1]->value==.8 && parts[2]->value==.8,
                "A mid-block native edit changed the current pitch copy snapshot");
        require(s->requiresIdleEventProcessing(),"Mid-block native edit lost the next idle flush");
        check(.6,"Mid-block native edit missed the next pitch copy render");
        for(bool editAgain:{false,true}){
            nativeEdit(.8);
            parts[during]->afterRender=[&]{
                require(s->setLiveParameter(0,.3),"Mid-block manual override failed");
                if(editAgain)nativeEdit(.7);
            };
            render(*s,a,256);
            parts[during]->afterRender={};
            require(parts[1]->value==.3 && parts[2]->value==.3,
                    "Stale native snapshot overwrote a newer host edit");
            check(editAgain?.7:.3,"Wrong pitch copy value after a manual override");
        }
    }
    nativeEdit();
    require(s->noteOn(1,440.,.5) && s->noteOn(2,442.,.5) &&
            s->sendMidiCC({0,120,0}) && !s->logicalVoices() &&
            s->noteOn(3,440.,.5) && s->noteOn(4,442.,.5),"Pitch voice reuse after All Sound Off");
    check(.8,"All Sound Off lost the patch on a reused pitch voice");
    if(mode!=HostPitchMode::Resample)return;
    s->silence();
    require(s->noteOn(5,440.,.5) && s->noteOn(6,429.6875,.5),"Resampled pitch voice pair");
    // At 125/128 speed both 42 and 43 output frames need 42 source frames.
    render(*s,a,42);
    const auto phase=parts[1]->phase;
    nativeEdit(.6);
    render(*s,a,1);
    require(parts[1]->held && phase>0 && parts[1]->phase==phase && parts[1]->value==.8,
            "Expected an active pitch copy with no source frames on the edit");
    require(s->sendMidiCC({0,120,0}) && !s->logicalVoices() &&
            s->noteOn(7,440.,.5) && s->noteOn(8,429.6875,.5) && parts[1]->held,
            "Resampled pitch copy was not reused after All Sound Off");
    check(.6,"All Sound Off lost a native edit made on a zero-source-frame slice");
    s->silence();
    require(s->noteOn(9,440.,.5) && s->noteOn(10,429.6875,.5),"Resampled pitch pair for live edit");
    render(*s,a,42);
    nativeEdit(.7);
    render(*s,a,1);
    require(parts[1]->value==.6 && parts[2]->value==.7,"Expected a deferred pitch copy edit");
    require(s->setLiveParameter(0,.3),"Live edit while a pitch copy had no source frames");
    check(.3,"A deferred pitch copy snapshot overrode a later live edit");
}
void origins(HostPitchMode mode) {
    Audit audit;
    auto s=pool({mode,2},48000,audit);
    Audio a;
    for(double f:{415.,442.,440.*std::exp2(2./19),440.*std::exp2(3./22),440.*std::exp2(-3./24),440.*5/4,440.*3/2}){
        require(s->noteOn(1,f,.25),"Tuning onset");
        render(*s,a,12000,97);render(*s,a,32000,127);verify(a,0,48000,f);
        s->silence();
    }
    require(audit.bends==0 && audit.writes==0,"Host wrote into a pitch-deaf plugin");
}
void verifyDirectCentre(HostPitchMode mode) {
    Audit audit;
    audit.detune=11.25;
    HostPitchConfig cfg{mode,mode==HostPitchMode::Resample?1u:2u};
    cfg.centre=-5.; // A stale result must not be applied a second time.
    auto direct=pool(cfg,pitchTest::sampleRate,audit);
    require(!setOfflineHostPitchCentre(*direct,10.),"Live centre was mutable");
    pitchTest::prepareMeasurementReceiver(*direct);
    require(hostPitchStats(*direct).capacity>=pitchTest::tonic.size() &&
            activeHostPitch(*direct)==cfg,"Test capacity changed the live voice setting");
    require(direct->noteOn(1,440.,.75) && !setOfflineHostPitchCentre(*direct,1.),"Active probe was mutable");
    direct->silence();
    auto baseline=pitchTest::makeTest(442.,TuningScale{},12);
    pitchTest::Progress progress;
    pitchTest::Calibration c;
    // Simulate a native receiver that already compensated its own tuning.
    // Both keys report nominal frequencies. Only the dry route reveals it.
    c.current.kind=pitchTest::ResponseKind::Unresponsive;
    for(std::size_t i=0;i<pitchTest::probeKeys.size();++i)
        c.current.probes[i].centreHz=standardHz(pitchTest::probeKeys[i]);
    baseline.summary.valid=baseline.readings.size();
    const auto state=encodePluginState({1,2,3});
    pitchTest::checkHostPitch(c,baseline,progress,{},{},0,state,cfg,direct.get());
    require(c.hostProposal && std::abs(c.hostProposal->centre-audit.detune)<.1 &&
            c.comparison && c.comparison->summary.valid==baseline.readings.size() &&
            std::abs(c.comparison->summary.worst)<.5,"Offline calibration did not correct the raw centre");
    require(pluginStateWithHostPitch(c.proposal,{})==state,"Calibration changed legacy native chunk");
    // Switching patches can detune every key without affecting a single
    // interval. The normal test (no mode switch) must be able to fix that.
    audit.detune=-7.;
    pitchTest::Calibration changed;
    pitchTest::Progress another;
    const auto stale=pitchTest::calibrate(pitchTest::makeTest(440,TuningScale{},12),changed,another,
        {},{},0,c.proposal,{},{},false,direct.get());
    require(stale.summary.p95>17 && changed.current.matched() && changed.hostProposal &&
            changed.hostProposal->mode==mode && changed.hostProposal->voices==cfg.voices &&
            std::abs(changed.hostProposal->centre-audit.detune)<.1 &&
            changed.comparison && std::abs(changed.comparison->summary.worst)<.5,
            "A retest kept the old patch's pitch or reset the channel mode");
    require(pluginStateWithHostPitch(changed.proposal,{})==state,"Retest changed native data");
    require(!audit.bends && !audit.writes,"Calibration changed native tuning");
    direct->setOfflineRender(false);
    require(hostPitchStats(*direct).capacity==cfg.voices,"Test capacity leaked into playback");
}
void stress(HostPitchMode mode) {
    Audit audit;
    auto s=pool({mode,2},48000,audit);
    Audio a;render(*s,a,256);
    require(s->noteOn(1,440.,.25) && s->sendMidiCC({0,66,127}),"Sostenuto");
    s->noteOff(1);
    require(s->isNoteHeld(1) && s->noteOn(2,440.,.7),"Sostenuto held note");
    s->noteOff(2);
    require(!s->isNoteHeld(2),"Sostenuto accidentally captured a later key");
    require(s->noteOn(3,442.,.75) && s->isNoteHeld(1),"Stole a held voice before a tail");
    require(s->sendMidiCC({0,64,127}) && s->sendMidiCC({0,66,0}) && s->isNoteHeld(1),"Pedal handoff");
    require(s->sendMidiCC({0,64,0}) && !s->isNoteHeld(1) && s->isNoteHeld(3),"Pedal release");
    const auto releases=audit.off;
    require(s->controlChange({0,0},64,127) && s->controlChange({0,0},123,0) &&
            s->isNoteHeld(3) && audit.off==releases,"All Notes Off killed a sustained voice");
    require(s->controlChange({0,0},121,0) && !s->isNoteHeld(3) && audit.off==releases+1,
            "Controller reset left a sustained voice hanging");
    s->silence();
#ifdef CW_HOST_PITCH_TRACE
    cw::probe::Allocations trace;cw::probe::enter(&trace);
#endif
    bool ok=true;
    for(unsigned id=4;id<132;++id){
        ok=s->noteOn(id,441.,.8) && ok;
        if(id>5){s->noteOff(id-2);s->setPitch(id-2,330.);}
        if((id&7)==0)s->render(a.data(),256);
    }
    for(int i=0;i<72;++i)s->render(a.data(),256);
#ifdef CW_HOST_PITCH_TRACE
    cw::probe::leave();
    std::cout<<"audio allocations "<<trace.allocations.load()<<" deallocations "<<trace.deallocations.load()<<"\n";
    require(!trace.allocations && !trace.deallocations,"Heap traffic on audio thread");
#endif
    const auto stats=hostPitchStats(*s);
    require(ok && stats.starts==131 && stats.stolen==127 && !stats.faults && !stats.rejected &&
            audit.instances==3 && s->logicalVoices()==2 && s->isNoteHeld(131),"Voice pressure policy");
    require(s->sendMidiCC({0,120,0}) && !s->logicalVoices(),"All sound off");
}
// One bus starts dual mono. Force the reference bus down the full stereo
// path from sample zero with a signed zero. The patch then starts panning
// mid-hop, including after a long silent passage, and the voice is reused.
void stereoTransition() {
    HostPitchDsp dsp(48000,HostPitchMode::KeepTime,2,0);
    HostPitchDsp single(48000,HostPitchMode::KeepTime,1,0);
    HostPitchDsp full(48000,HostPitchMode::KeepTime,1,0);
    std::array<float,512> in{},candidate{},reference{};
    for(unsigned firstStereo:{9137u,4183u,1537u}){
        dsp.reset();
        single.reset();
        full.reset();
        dsp.setVoiceLane(firstStereo%8);
        single.setVoiceLane(firstStereo%8);
        full.setVoiceLane(firstStereo%8);
        double worst=0,mono=0,stereo=0;
        for(unsigned offset=0;offset<27000;){
            unsigned frames=offset%3?173:124;
            const auto ratio=std::exp2((offset<15000?31.:-22.)/1200.);
            require(dsp.begin(frames,ratio)==int(frames) && single.begin(frames,ratio)==int(frames) &&
                    full.begin(frames,ratio)==int(frames),"Stereo frame count");
            for(unsigned i=0;i<frames;++i){
                unsigned t=offset+i;
                const bool silence=firstStereo==9137 && t>3500 && t<firstStereo;
                in[2*i]=silence?0.f:.4f*std::sin(t*.0345f);
                in[2*i+1]=t<firstStereo?in[2*i]:.3f*std::sin((t-firstStereo)*.061f);
            }
            dsp.input(0,0,in.data(),frames);
            single.input(0,0,in.data(),frames);
            if(!offset)in[1]=-0.f;
            dsp.input(1,0,in.data(),frames);
            full.input(0,0,in.data(),frames);
            dsp.output(0,candidate.data());
            dsp.output(1,reference.data());
            for(unsigned i=0;i<frames*2;++i)
                require(std::abs(candidate[i]-reference[i])<.0001f,"Linked output ports diverged");
            single.output(0,candidate.data());
            full.output(0,reference.data());
            for(unsigned i=0;i<frames;++i){
                auto &error=offset+i<firstStereo?mono:stereo;
                error=std::max(error,std::abs(double(candidate[2*i])-candidate[2*i+1]));
                for(unsigned c=0;c<2;++c)
                    worst=std::max(worst,std::abs(double(candidate[2*i+c])-reference[2*i+c]));
            }
            offset+=frames;
        }
        std::cout<<"stereo after "<<firstStereo<<" peak difference "<<worst<<" mono "<<mono<<" stereo "<<stereo<<"\n";
        // Use full stereo analysis as the reference. The transform itself
        // can generate a small side signal even on the reference bus.
        require(worst<.0001 && stereo>.15,"Stereo transition changed output");
    }
}
// Compare against full analysis of the exact same signal. A single -0
// sample disables bitwise sharing in the reference without adding energy.
void linkedPortTransition() {
    HostPitchDsp shared(48000,HostPitchMode::KeepTime,3,0);
    HostPitchDsp full(48000,HostPitchMode::KeepTime,3,0);
    for(unsigned wake:{9137u,4183u,1536u}){
        shared.reset();
        full.reset();
        shared.setVoiceLane(wake%8);
        full.setVoiceLane(wake%8);
        const unsigned quiet=wake%3;
        double worst=0,send=0,side=0;
        for(unsigned offset=0;offset<27000;){
            unsigned frames=offset%3?173:124;
            const auto ratio=std::exp2((offset<15000?31.:-22.)/1200.);
            require(shared.begin(frames,ratio)==int(frames) && full.begin(frames,ratio)==int(frames),
                    "Port transition frame count");
            std::array<float,512> input{},out{},reference{};
            for(unsigned b=0;b<3;++b){
                for(unsigned i=0;i<frames;++i){
                    const unsigned t=offset+i;
                    const float l=b==quiet && t<wake?0.f:.33f*std::sin(t*(.0345f+.017f*b));
                    input[2*i]=l;
                    input[2*i+1]=t<wake+397*b?l:.26f*std::sin(float(t-wake)*(.035f+.009f*b));
                }
                shared.input(b,0,input.data(),frames);
                if(!offset)input[1]=-0.f;
                full.input(b,0,input.data(),frames);
            }
            for(unsigned b=0;b<3;++b){
                shared.output(b,out.data());
                full.output(b,reference.data());
                for(unsigned i=0;i<2*frames;++i){
                    const auto t=offset+i/2;
                    require(std::isfinite(out[i]) && std::isfinite(reference[i]),"Non-finite port output");
                    worst=std::max(worst,std::abs(double(out[i])-reference[i]));
                    if(b!=quiet)continue;
                    if(t<wake)require(out[i]==0.f,"Leak into silent output");
                    if(t>wake+5000){
                        send=std::max(send,std::abs(double(out[i])));
                        side=std::max(side,std::abs(double(out[i])-out[i^1]));
                    }
                }
            }
            offset+=frames;
        }
        std::cout<<"port "<<quiet<<" resumes after "<<wake<<" difference "<<worst
                 <<" send "<<send<<" stereo "<<side<<"\n";
        require(worst<.0001 && send>.1 && side>.1,"Port sharing changed output history");
    }
}
void pitchMotion(HostPitchMode mode){
    constexpr unsigned rate=48000;
    constexpr double start=453.; // A known, non-integer key offset.
    Audit audit;
    auto s=pool({mode,2},rate,audit);
    const auto delay=s->latencyFrames();
    Audio pcm;
    auto emit=[&](unsigned n){
        Audio a;
        render(*s,a,n,93);
        pcm.insert(pcm.end(),a.begin(),a.end());
    };
    auto read=[&](unsigned at,unsigned n){
        require(at+n+delay<=pcm.size()/2,"Short measurement window");
        const auto p=pcm.begin()+2*(at+delay);
        return frequency(Audio(p,p+2*n),0,rate);
    };
    // Ensure a note shorter than the preserve-duration pipeline is not
    // consumed during its preroll. The test signal is a gated sine.
    require(s->noteOn(1,start,.25),"Short note rejected");
    emit(1536); // 32 ms
    s->noteOff(1);
    emit(delay+9600);
    double peak=0,tail=0;
    unsigned first=unsigned(pcm.size()/2);
    for(unsigned i=0;i<pcm.size()/2;++i){
        const double level=std::abs(pcm[2*i]);
        if(level>.02)first=std::min(first,i);
        if(i>=delay+256 && i<delay+1280)peak=std::max(peak,level);
        if(i>=delay+7200)tail=std::max(tail,level);
    }
    std::cout<<"Short attack: "<<s->pitchSupport()<<" first over -20 dB relative "<<first
             <<" delay "<<delay<<" peak "<<peak<<" tail "<<tail<<std::endl;
    require(peak>.05 && tail<1.e-5,"Lost or stuck short note");
    pcm.clear();s->silence();
    require(s->noteOn(2,start,.25),"Slide attack rejected");
    constexpr unsigned hold=9600,step=48,steps=250;
    emit(hold);
    for(unsigned i=1;i<=steps;++i){
        const double value=100.*i/steps;
        s->setPitch(2,start*std::exp2(value/1200.));
        emit(step);
    }
    emit(delay+hold);
    const auto attack=cents(read(128,1920),start);
    const auto settled=cents(read(4800,3840),start);
    const auto after=cents(read(hold+steps*step+4800,3840),start)-100.;
    double worst=0;
    for(unsigned i=25;i<=225;i+=25){
        // Forty-millisecond windows centred on the ramp. Half a
        // control tick accounts for the stepped midpoint.
        const auto measured=cents(read(hold+i*step-960,1920),start);
        const auto target=100.*(i+.5)/steps;
        worst=std::max(worst,std::abs(measured-target));
    }
    s->noteOff(2);
    std::cout<<"First 40 ms "<<attack<<" cents, stable "<<settled<<" / "<<after
             <<" cents, maximum tracking error "<<worst<<" cents"<<std::endl;
    require(std::abs(settled)<.5 && std::abs(after)<.5,"Unstable endpoints");
    require(worst<6.,"Pitch ramp not tracked");
    require(audit.on==2 && audit.off==2 && !audit.bends && !audit.writes,"Ramp changed key or patch");
}
void pitchBuses(const char *workerPath,const char *modulePath){
    namespace fs=std::filesystem;
    const auto exe=fs::absolute(workerPath),path=fs::absolute(modulePath);
    const bool clap=pluginFileKind(path)=="clap";
    const auto state=std::string{};
    // Both test modules produce a signed copy of the main signal at
    // the auxiliary port. CLAP uses different gains for L and R.
    for(auto mode:{HostPitchMode::Resample,HostPitchMode::KeepTime}){
        Audio direct;
        for(bool remote:{false,true}){
            const auto settings=pluginStateWithHostPitch(state,HostPitchConfig{mode,3});
            auto s=remote?makeRemotePlugin(exe,path,48000,0,settings):
                          makePlaybackPlugin(path,48000,0,settings,512);
            s->setOfflineRender(true);
            require(s->outputBusCount()==2,"Lost plugin auxiliary output");
            const auto delay=s->latencyFrames();
            const unsigned length=24576;
            Audio outputs(4*length),signal(2*length);
            require(s->sendMidiCC({0,7,127}),"Multibus channel volume rejected");
            require(s->noteOn(9,445.5,.68),"Multibus note rejected");
            std::array<float,512> main{},aux{},out{};
            double peak=0,error=0,mix=0;
            for(unsigned at=0;at<length+delay;){
                const auto n=std::min(256u,length+delay-at);
                s->setTransport(120,at/24000.,4,4,true,false,0.,2.);
                s->render(out.data(),int(n));
                require(!s->takeProcessingError() && s->copyOutputBus(0,main.data(),n) &&
                        s->copyOutputBus(1,aux.data(),n),"Missing multibus render");
                for(unsigned i=0;i<n*2;++i){
                    if(at+i/2<delay)continue;
                    const auto pos=2*(at+i/2-delay)+i%2;
                    const double multiplier=clap && i%2==0?.5:-.25;
                    require(std::isfinite(main[i]) && std::isfinite(aux[i]) && std::isfinite(out[i]),"Bus overflow");
                    peak=std::max(peak,std::abs(double(main[i])));
                    error=std::max(error,std::abs(aux[i]-multiplier*main[i]));
                    mix=std::max(mix,std::abs(double(out[i])-main[i]-aux[i]));
                    outputs[2*pos]=signal[pos]=main[i];
                    outputs[2*pos+1]=aux[i];
                }
                at+=n;
            }
            s->noteOff(9);
            s->stopProcessing();
            std::cout<<path.extension().string()<<" mode "<<int(mode)<<" isolated "<<remote
                     <<" peak "<<peak<<" aux error "<<error<<" mix error "<<mix<<std::endl;
            require(peak>1.e-5 && error<2.e-5 && mix<2.e-5,"Auxiliary gain, sign or timing changed");
            if(clap)verify(Audio(signal.begin()+16384,signal.end()),0,48000,445.5);
            if(remote){
                for(unsigned i=0;i<outputs.size();++i)
                    require(std::abs(direct[i]-outputs[i])<2.e-5,"Multibus worker delay differs");
            }else direct=std::move(outputs);
        }
    }
}
void clockTest(HostPitchMode mode) {
    pitchMotion(mode);
    if(mode==HostPitchMode::KeepTime){stereoTransition();linkedPortTransition();}
    for(double c:{0.,50.,-50.}){
        const auto ratio=std::exp2(c/1200.);
        HostPitchDsp dsp(48000,mode,2,32);
        std::array<float,2048> in{};
        std::array<float,512> main{},aux{};
        unsigned at=0;
        double peak[2]{},stereoError=0,busError=0;unsigned where[2]{},rightAt=0;float rightPeak=0;
        while(at<66000){
            if(!at)dsp.setVoiceLane(0);
            const auto length=(at%7==0)?71u:256u;
            const auto source=dsp.sourceFrames();const int count=dsp.begin(length,ratio);
            require(count>=0 && count<=1024,"Bad source count");
            for(int i=0;i<count;i++){
                const auto t=source+i;
                in[2*i]=in[2*i+1]=(t==32+4800 || t==32+52800)?1.f:0.f;
            }
            dsp.input(0,0,in.data(),count);dsp.input(1,0,in.data(),count);
            dsp.output(0,main.data());dsp.output(1,aux.data());
            for(unsigned i=0;i<length;i++){
                busError=std::max(busError,std::abs(double(main[2*i])-aux[2*i]));
                stereoError=std::max(stereoError,std::abs(double(main[2*i])-main[2*i+1]));
                if(at+i<30000 && std::abs(main[2*i+1])>rightPeak){rightPeak=std::abs(main[2*i+1]);rightAt=at+i;}
                auto sample=std::abs(main[i*2]);
                unsigned k=at+i>30000;
                if(sample>peak[k]){peak[k]=sample;where[k]=at+i;}
            }
            at+=length;
        }
        double speed=mode==HostPitchMode::Resample?ratio:1;
        const auto delta=where[1]-where[0];
        std::cout<<c<<" c, delay "<<dsp.latency()<<" frames, first "<<where[0]<<" right "<<rightAt
                 <<", echo "<<delta/48.<<" ms, stereo "<<stereoError<<" bus "<<busError<<"\n";
        // Independent channel FFTs may differ below -80 dBFS. Require both
        // peaks on exactly the same frame and identical independent buses.
        require(rightAt==where[0] && busError<1.e-5 && stereoError<1.e-4,"Stereo/bus skew");
        require(std::abs(dsp.sourceFrames()-at*speed)<=1,"Cumulative fractional clock drift");
        require(peak[0]>.01 && peak[1]>.01,"Lost transient");
        const auto tolerance=c!=0 && mode==HostPitchMode::KeepTime?240.:1.;
        require(std::abs(where[0]-4800./speed-dsp.latency())<=tolerance &&
                std::abs(delta-48000./speed)<=tolerance,"Impulse PDC or echo spacing");
        dsp.reset();
        require(dsp.sourceFrames()==0 && dsp.begin(5,0)<0 && dsp.begin(257,1)<0,"DSP input guards");
    }
}
void cancelPoolCreation() {
    Audit audit;
    std::atomic<bool> cancel{false};
    bool cancelled=false;
    try{
        makeHostPitchInstrument(48000,{HostPitchMode::Resample,8},[&]{
            auto voice=std::make_unique<Reference>(48000,audit);
            if(audit.instances==2)cancel.store(true);
            return voice;
        },{},&cancel);
    }catch(const std::runtime_error &){cancelled=true;}
    require(cancelled && audit.instances==2,"Host pitch cancellation did not stop at the second clone");
}
void persistence() {
    const auto state=pluginStateWithAudioConfiguration(encodePluginState({0,255,121}),7);
    HostPitchConfig a,b{HostPitchMode::KeepTime,4};a.centre=-8.;b.keyOffsets[33]=.12;
    Audit audit;
    Reference blank(48000,audit);
    const auto emptySnapshot=capturePluginState(blank);
    for(const auto &original:{std::string{},emptySnapshot,encodePluginState({1,0,2})}){
        auto enabled=pluginStateWithHostPitch(original,a);
        require(pluginStateWithHostPitch(pluginStateWithHostPitch(enabled,b),{})==original,
                "Mode change lost legacy or empty snapshot identity");
    }
    auto doc=demoDocument();
    auto &channel=doc.channels.front();
    channel.kind="clap";channel.asset="reference.clap";channel.pluginState=state;
    const auto version=projectData(doc,false).at("formatVersion").get<int>();
    require(version<97,"Raised legacy format");
    channel.pluginState=pluginStateWithHostPitch(state,a);
    auto second=channel;second.id="second";second.pluginState=pluginStateWithHostPitch(state,b);
    doc.channels.push_back(second);
    auto data=projectData(doc,false);
    require(data.at("formatVersion")==97,"New format not advertised");
    auto loaded=parseProjectData(data);
    require(pluginHostPitch(loaded.channels.front().pluginState)==a &&
            pluginHostPitch(loaded.channels.back().pluginState)==b,"Per-channel state round trip");
    require(pluginStateWithHostPitch(loaded.channels.front().pluginState,{})==state,"Native state changed on opt-out");
    data["formatVersion"]=version;mustFail([&]{parseProjectData(data);});
    a.voices=0;mustFail([&]{pluginStateWithHostPitch(state,a);});
    a.voices=3;a.centre=NAN;mustFail([&]{pluginStateWithHostPitch(state,a);});
    require(pluginFileKind("test.vst")=="vst2" && pluginFileKind("test.vst3")=="vst3" &&
            pluginFileKind("test.clap")=="clap","Plugin suffix");
#ifdef _WIN32
    require(pluginFileKind("test.dll")=="vst2","VST2 DLL suffix");
#endif
}
void offline(HostPitchMode mode) {
    Audit audit;
    auto p=pool({mode,1},48000,audit);
    p->setOfflineRender(true);prepareHostPitchOffline(*p,5);
    require(hostPitchStats(*p).capacity>=5,"Offline capacity");
    for(unsigned i=1;i<=5;++i)require(p->noteOn(i,440.,.4),"Offline voice lost");
    require(!p->noteOn(6,440.,.4) && p->takeProcessingError() && !hostPitchStats(*p).stolen,"Silent offline voice stealing");
    p->silence();audit.reject=true;
    require(!p->noteOn(9,440.,.4) && p->takeProcessingError(),"Native rejection hidden");
    mustFail([&]{prepareHostPitchOffline(*p,HostPitchConfig::maxOfflineVoices+1);});
}
void keyboardSweep(const std::filesystem::path &worker,const std::filesystem::path &path,int edo){
    auto instrument=makeRemotePlugin(worker,path,48000,0);
    instrument->setPlaybackPreparation(true,{},false);
    std::array<float,512> block{};
    double peak=0;
    auto process=[&](){
        block.fill(0);
        instrument->render(block.data(),256);
        if(instrument->takeProcessingError())throw std::runtime_error(instrument->processingErrorReason());
        for(float x:block){
            require(std::isfinite(x),"Nonfinite output during keyboard sweep");
            peak=std::max(peak,std::abs(double(x)));
        }
    };
    unsigned played=0,skipped=0;
    if(pluginFileKind(path)=="vst3"){
        const auto hz=[](double key){return 440.*std::exp2((key-69.)/12.);};
        require(!instrument->noteOn(900,hz(127.51),.55) &&
                !instrument->noteOnMidiChannel(900,hz(-.51),.55,0) && !instrument->logicalVoices(),
                "Out-of-range keys reserved a VST3 voice");
        require(instrument->noteOn(900,hz(127.5),.55),"Lost the valid upper half-step tie");
        process();
        instrument->noteOff(900);
        process();
    }
    // Include pitches above MIDI key 127 but below Nyquist, then return to A4.
    for(int step=6*edo;step>=0;--step){
        const double hz=440.*std::exp2(double(step)/edo);
        const auto id=1+played+skipped;
        if(instrument->noteOn(id,hz,.4))++played;
        else ++skipped;
        process();
        instrument->noteOff(id);
    }
    require(instrument->noteOn(1024,440.,.55),"A4 rejected after keyboard sweep");
    peak=0;
    for(int i=0;i<64;++i)process();
    instrument->noteOff(1024);
    for(int i=0;i<8;++i)process();
    instrument->setPlaybackPreparation(false,{},false);
    instrument->stopProcessing();
    std::cout<<path.filename().string()<<" "<<edo<<" EDO played "<<played<<" skipped "<<skipped<<" A4 peak "<<peak<<std::endl;
    require(peak>1e-6,"Silent after keyboard sweep");
}

void vst2MemberReuse(IInstrument &plugin){
    // Distinct 64-bit note IDs with identical low words, all on the same key.
    constexpr auto id=[](unsigned i){return (std::uint64_t(i)<<32)|7;};
    const auto exercise=[&]{
        for(unsigned pass=0;pass<4;++pass){
            for(unsigned i=0;i<15;++i)
                if(!plugin.noteOn(id(i),440.+i*.1,.75))return false;
            if(plugin.noteOn(id(15),440.,.75) || plugin.logicalVoices()!=15 ||
               !plugin.sendMidiCC({0,64,127}))return false;
            plugin.noteOff(id(0));
            // The note ID is free, but the damper still holds member 1.
            if(plugin.isNoteHeld(id(0)) || plugin.noteOn(id(0),442.,.5) ||
               !plugin.sendMidiCC({0,64,0}) || plugin.noteOn(id(1),442.,.5) ||
               !plugin.noteOn(id(0),442.,.5))return false;
            plugin.setPitch(id(0),439.);
            if(!plugin.setMpeMasterPitch(25.) || !plugin.sendMidiCC({1,123,0}) ||
               plugin.isNoteHeld(id(0)) || !plugin.noteOn(id(0),440.,.6))return false;
            plugin.releaseAllNotes(id(7));
            if(plugin.logicalVoices()!=7 || plugin.isNoteHeld(id(7)) || !plugin.isNoteHeld(id(8)))return false;
            if(pass%2 && (!plugin.sendMidiCC({0,120,0}) || plugin.logicalVoices()))return false;
            plugin.silence();
        }
        return !plugin.logicalVoices();
    };
#ifdef CW_HOST_PITCH_TRACE
    cw::probe::Allocations trace;cw::probe::enter(&trace);
#endif
    const bool ok=exercise();
#ifdef CW_HOST_PITCH_TRACE
    cw::probe::leave();
    require(!trace.allocations && !trace.deallocations,"Heap traffic in VST2 member note handling");
#endif
    require(ok,"VST2 member capacity, pedal reservation or note identity changed on reuse");
}

void vst2WheelAutomation(const std::filesystem::path &path,const std::filesystem::path &worker){
#ifdef _WIN32
    require(_putenv_s("CENTWEAVE_TEST_VST2_WHEELS","1")==0,"Cannot configure VST2 wheel fixture");
    struct Reset {~Reset(){_putenv_s("CENTWEAVE_TEST_VST2_WHEELS","");}} reset;
#else
    require(setenv("CENTWEAVE_TEST_VST2_WHEELS","1",1)==0,"Cannot configure VST2 wheel fixture");
    struct Reset {~Reset(){unsetenv("CENTWEAVE_TEST_VST2_WHEELS");}} reset;
#endif
    SharedLibrary module(path);
    auto stats=reinterpret_cast<unsigned(*)(bool)>(module.symbol("cw_test_vst2_wheel_stats"));
    auto edit=reinterpret_cast<intptr_t(*)(Vst::VstOpcodeToHost,Vst::int32,float)>(module.symbol("cw_test_vst2_edit"));
    require(stats && edit,"Missing VST2 wheel fixture");
    const auto writes=stats(true);
    {
        // Neither lane is compiled at load. A later Read toggle or placement
        // must not require opening a parameter panel to protect the wheels.
        Document d;
        auto &channel=d.channels.front();
        channel.kind=pluginFileKind(path);channel.asset=pathToUtf8(path);
        d.automation={{newId(),channel.id,"plugin:2",false,false,{{newId(),Beat{},.125}}},
                      {newId(),channel.id,"plugin:3",true,false,{{newId(),Beat{},.875}}}};
        d.automation.back().outsideArrangement=true;
        auto engine=std::make_unique<AudioEngine>();
        engine->prepare(d,path.parent_path(),48000);
        auto *plugin=engine->instrument(0);
        require(plugin && plugin->isAutomationMirror(2) && plugin->isAutomationMirror(3) &&
                plugin->setAutomationParameter(2,.125) && plugin->setAutomationParameter(3,.875) &&
                stats(true)==writes,"Dormant VST2 lanes lost their read-only metadata at load");
    }
#ifdef _WIN64
    {
        DirectPluginThread owner;
        owner.start();
        auto plugin=owner.submit([&]{return makeVst2(path,48000,0);}).get();
        const auto titles=stats(false);
        // Simulate an SDK thread inside a modal window. A synchronous query
        // in popPluginEdit times out this fixture instead of hanging the test.
        std::promise<void> entered,release;
        auto ready=entered.get_future();
        auto stall=owner.submit([started=std::move(entered),resume=release.get_future()]()mutable{
            started.set_value();
            return resume.wait_for(std::chrono::seconds(2))==std::future_status::ready;
        });
        require(ready.wait_for(std::chrono::seconds(2))==std::future_status::ready,"VST2 SDK thread did not start");
        edit(Vst::audioMasterAutomate,2,.125f);
        edit(Vst::audioMasterBeginEdit,1,0);
        edit(Vst::audioMasterAutomate,1,.75f);
        edit(Vst::audioMasterEndEdit,1,0);
        PluginEditEvent event;
        const bool early=plugin->popPluginEdit(event);
        release.set_value();
        require(stall.get() && !early && stats(false)==titles,"VST2 feedback waited for a modal SDK window");
        plugin->mainThreadTick();
        require(!plugin->popPluginEdit(event) && plugin->isAutomationMirror(2),"VST2 wheel passed the deferred editor queue");
        plugin->mainThreadTick();
        for(auto kind:{PluginEditKind::Begin,PluginEditKind::Value,PluginEditKind::End})
            require(plugin->popPluginEdit(event) && event.kind==kind && event.parameter==1 &&
                    (kind!=PluginEditKind::Value || event.value==.75),"VST2 deferred gesture changed order or value");
        require(!plugin->popPluginEdit(event) && stats(false)==titles+2,"VST2 deferred editor repeated a query or event");
    }
#endif
    for(bool pitched:{false,true}){
        const auto titles=stats(false);
        auto plugin=pitched?makeHostPitchInstrument(48000,HostPitchConfig{HostPitchMode::Resample,2},
            [&]{return makeVst2(path,48000,0);}):makeVst2(path,48000,0);
        require(plugin->playbackParameterIds().size()==4 && plugin->playbackParameterValues().size()==4 &&
                stats(false)==titles,"VST2 preparation enumerated wheel titles");
        // No snapshot or editor. An old lane must resolve only its own ID.
        plugin->prepareAutomationParameter(2);
        plugin->prepareAutomationParameter(2);
        require(plugin->supportsParameterAutomation(2) && plugin->isAutomationMirror(2) &&
                plugin->setAutomationParameter(2,.875) && plugin->setManualAutomationParameter(2,.125) &&
                !plugin->applyProjectParameter(2,.25) && !plugin->setLiveParameter(2,.25) &&
                stats(true)==writes && stats(false)==titles+1,"A cold VST2 curve wrote a member wheel or queried extra titles");
        const auto params=plugin->parameterSnapshot();
        require(!params.at(0).readOnly && !params.at(1).readOnly && params.at(2).readOnly && params.at(3).readOnly,
                "VST2 member or master wheel classification");
        plugin->setParameter(3,.125);
        require(plugin->setAutomationParameter(3,.75) && plugin->setAutomationParameter(1,.75) &&
                plugin->playbackParameterValues().at(1).value==.75 && stats(true)==writes,
                "VST2 member wheel reached a voice or the master wheel was disabled");
        if(!pitched){
            vst2MemberReuse(*plugin);
            const auto guard=latchGuardBit|17u;
            plugin->setEditorReadGuard(guard);
            edit(Vst::audioMasterBeginEdit,2,0);
            edit(Vst::audioMasterAutomate,2,.75f);
            edit(Vst::audioMasterEndEdit,2,0);
            PluginEditEvent event;
            require(!plugin->popPluginEdit(event) && !plugin->parameterLatched(2,guard) &&
                    !plugin->takeStateDirty(),"VST2 member wheel leaked into an automation take");
        }
    }
    if(!worker.empty()){
        auto plugin=makeRemotePlugin(worker,path,48000,0);
        plugin->setOfflineRender(true);
        require(plugin->parameterSnapshot().at(2).readOnly && plugin->setAutomationParameter(2,.875) &&
                plugin->setAutomationParameter(1,.75),"Remote VST2 lost wheel metadata or rejected a legacy lane");
        std::array<float,128> block{};
        plugin->render(block.data(),64);
        plugin->stopProcessing();
        const auto params=plugin->parameters();
        require(!plugin->takeProcessingError() && params.at(2).value==.5 && params.at(1).value==.75,
                "Remote VST2 member or master wheel mismatch");
    }
}

void vst2Automation(const std::filesystem::path &path,const std::filesystem::path &worker={}){
    vst2WheelAutomation(path,worker);
    SharedLibrary module(path);
    auto edit=reinterpret_cast<intptr_t(*)(Vst::VstOpcodeToHost,Vst::int32,float)>(module.symbol("cw_test_vst2_edit"));
    auto concurrentEdit=reinterpret_cast<bool(*)(float)>(module.symbol("cw_test_vst2_edit_in_setter"));
    require(edit && concurrentEdit,"Missing VST2 automation fixture");
#ifdef _WIN64
    {
        auto reentry=reinterpret_cast<intptr_t(*)(bool)>(module.symbol("cw_test_vst2_reentry"));
        DirectPluginPool pool;
        pool.forLoad(path).invoke([&]{
            auto first=makeVst2(path,96000,0);
            require(reentry && reentry(true),"Cannot arm same-DLL VST2 callbacks");
            auto second=makeVst2(path,44100,0);
            require(reentry(false)==44100,"VST2 entry read a stale host pointer or lost its sample rate");
            PluginEditEvent event;
            const auto edited=[&](double value){
                return first->popPluginEdit(event) && event.kind==PluginEditKind::Value &&
                       !event.parameter && event.value==value;
            };
            require(edited(.25),"VST2 entry captured a sibling editor callback");
            require(edited(.75),"VST2 effOpen retained entry context or lost a sibling edit");
            require(!first->popPluginEdit(event) && first->takeStateDirty() &&
                    !second->popPluginEdit(event) && !second->takeStateDirty(),"VST2 edit leaked across instances");
            first.reset(); // Retire the older receiver first.
        });
    }
#endif
    alignas(std::atomic_ref<std::uint32_t>::required_alignment) std::uint32_t sharedGuard=latchGuardBit|3u;
    auto p=makeVst2(path,48000,0);
    auto stats=reinterpret_cast<unsigned(*)(bool)>(module.symbol("cw_test_vst2_wheel_stats"));
    require(stats,"Missing VST2 title counter");
    const auto titles=stats(false);
    p->prepareAutomationParameter(0);
    require(stats(false)==titles,"Ordinary VST2 lane added a title request");
    {
        const auto first=p->displayParameters(false,{});
        const auto fetched=stats(false);
        require(first.size()==1 && first.front().name=="Gain" && fetched==titles+1,"Missing VST2 parameter label");
        p->setParameter(0,.25);
        const auto live=p->displayParameters(true,{});
        p->setParameter(0,first.front().value);
        require(stats(false)==fetched && live.size()==1 && live[0].value==.25 &&
                live[0].name==first.front().name,"VST2 display cached a control value or re-read a stable title");
        edit(Vst::audioMasterUpdateDisplay,0,0);
        require(p->displayParameters(true,{}).size()==1 && stats(false)==fetched+1,
                "VST2 display ignored the plugin's request to refresh its titles");
    }
    constexpr auto first=latchGuardBit|1u,second=latchGuardBit|2u;
    const auto stamp=std::uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count());
    p->publishUiEventClock(1000,48000,48000,stamp);
    require(p->uiEventFrameAt(stamp+1000000)==1048,"VST2 editor clock mapping");
    p->setEditorReadGuard(first);
    p->setParameterTouchGuard(1); // A previous audio block must not disarm the editor.
    require(edit(Vst::audioMasterBeginEdit,0,0)==1 && p->parameterGestureActive(0) &&
            !p->parameterLatched(0,first),"VST2 Begin latched without a value");
    edit(Vst::audioMasterAutomate,0,.75f);
    edit(Vst::audioMasterEndEdit,0,0);
    require(!p->parameterGestureActive(0) && p->parameterLatched(0,first) &&
            !p->parameterLatched(0,second) && !p->parameterLatched(0,1) &&
            !p->parameterLatched(0,0),"VST2 short gesture lost its take before UI polling");
    PluginEditEvent event;
    for(auto kind:{PluginEditKind::Begin,PluginEditKind::Value,PluginEditKind::End}){
        require(p->popPluginEdit(event) && event.kind==kind && !event.parameter &&
                event.timestampNs>=stamp && event.projectFrame>=1000 &&
                event.projectFrame==p->uiEventFrameAt(event.timestampNs),"VST2 untimed or missing edit");
        if(kind==PluginEditKind::Value)require(event.value==.75,"VST2 edit value");
    }
    require(p->takeStateDirty(),"VST2 editor change was not saved");
    p->setEditorReadGuard(second);
    p->setParameterTouchGuard(second);
    edit(Vst::audioMasterBeginEdit,1,0);
    edit(Vst::audioMasterAutomate,1,.5f);
    edit(Vst::audioMasterAutomate,0,-1.f);
    require(!p->parameterGestureActive(1) && !p->parameterLatched(1,second) &&
            !p->parameterLatched(0,second) && !p->popPluginEdit(event),"VST2 invalid parameter edit");
    std::array<float,128> block{};
    require(p->setAutomationParameter(0,.25),"VST2 host automation rejected");
    p->render(block.data(),64);
    require(p->sendMidiCC({0,7,64}),"VST2 MIDI control rejected");
    p->render(block.data(),64);
    require(!p->popPluginEdit(event) && !p->parameterLatched(0,second) &&
            !p->parameterGestureActive(0) && !p->takePluginEditOverflow(),"VST2 host input echoed as an editor move");
    edit(Vst::audioMasterAutomate,0,.5f);
    require(p->parameterLatched(0,second) && !p->parameterGestureActive(0) &&
            p->popPluginEdit(event) && event.kind==PluginEditKind::Value && event.value==.5,
            "VST2 ungrouped edit did not latch");
    // Simulate a curve whose engine-side read check preceded the editor callback.
    require(p->setAutomationParameter(0,.25) && p->parameters().at(0).value==.5,
            "An in-flight VST2 curve overwrote the latched value");
    require(p->setManualAutomationParameter(0,.75) && p->parameters().at(0).value==.75,
            "VST2 Latch swallowed a manual edit");
    p->setEditorReadGuard(0);
    require(p->setAutomationParameter(0,.25) && p->parameters().at(0).value==.25,
            "VST2 failed to resume the curve after Latch");
    p->render(block.data(),64);
    require(!p->popPluginEdit(event),"VST2 manual or resumed automation echoed as an editor move");
    // The shared editor is already armed when an older packet enters the
    // setter. Its synchronous echoes must not replace the concurrent edit.
    p->bindEditorReadGuard(&sharedGuard);
    p->setParameterTouchGuard(0);
    require(concurrentEdit(.625f),"Cannot arm the concurrent VST2 editor");
    const bool accepted=p->setAutomationParameter(0,.125);
    require(concurrentEdit(-1),"VST2 editor callback blocked inside the setter");
    p->render(block.data(),64);
    require(accepted && p->parameterLatched(0,latchGuardBit|3u) && p->parameters().at(0).value==.625 &&
            p->popPluginEdit(event) && event.kind==PluginEditKind::Value && event.value==.625 &&
            !p->popPluginEdit(event),"VST2 lost or echoed an edit during the setter");
    require(p->setManualAutomationParameter(0,.875) && p->setAutomationParameter(0,.125) &&
            p->parameters().at(0).value==.875,"VST2 replayed a latch over a later manual change");
    std::atomic_ref(sharedGuard).store(1,std::memory_order_release);
    require(p->setAutomationParameter(0,.125) && p->parameters().at(0).value==.125,
            "VST2 failed to resume the curve on switching to Touch");
    p->stopProcessing();
}

void testModule(const char *workerPath,const char *modulePath){
    const auto worker=std::filesystem::absolute(workerPath),path=std::filesystem::absolute(modulePath);
    if(pluginFileKind(path)=="vst2" && pluginWorkerExecutableFor(worker,path)==worker)vst2Automation(path,worker);
    keyboardSweep(worker,path,31);
    constexpr int rate=48000;
    if(pluginFileKind(path)=="vst3"){
        // VST3 can address key zero with negative note tuning, but MTS
        // requires a non-negative absolute pitch after key compensation.
        PluginPitchAdjustment trim;
        trim.mts=true;
        trim.keyCents[0]=-2.;
        const auto preset=capturePluginState(*makeRemotePlugin(worker,path,rate,0));
        auto s=makeRemotePlugin(worker,path,rate,0,pluginStateWithPitchAdjustment(preset,trim));
        s->setOfflineRender(true);
        const auto hz=[](double key){return 440.*std::exp2((key-69.)/12.);};
        require(!s->noteOn(1,hz(-.25),.5) && !s->noteOnMidiChannel(2,hz(.01),.5,0) &&
                !s->logicalVoices(),"An unencodable MTS pitch reached the worker");
        require(s->noteOn(1,hz(.1),.5) && s->noteOnMidiChannel(2,hz(.01),.5,0),
                "The overlapping MTS note should use the next free key without trim");
        std::array<float,512> block{};
        s->render(block.data(),256);
        require(!s->takeProcessingError(),"MTS onset rejected by the worker");
        s->noteOff(1);
        require(!s->noteOn(3,hz(.01),.5),"MTS key was not released for reuse");
        s->noteOff(2);
        s->render(block.data(),256);
        require(!s->takeProcessingError() && !s->logicalVoices(),"MTS overlap left a held note");
    }
    for(auto mode:{HostPitchMode::Resample,HostPitchMode::KeepTime}){
        HostPitchConfig cfg{mode,3};
        Audio reference;
        for(int pass=0;pass<3;++pass){
            const bool isolated=pass==2,offline=pass!=0;
            auto state=pluginStateWithHostPitch({},cfg);
            auto s=isolated?makeRemotePlugin(worker,path,rate,0,state):makePlaybackPlugin(path,rate,0,state,512);
            require(activeHostPitch(*s)==cfg,"Host mode lost in module loader");
            if(isolated)
                require(!s->noteOn(1,1.,.5) && !s->noteOnMidiChannel(2,440.,0.,0) &&
                        !s->logicalVoices(),"An out-of-range host attack reached the worker");
            const bool bridged=bool(isolatedDiagnostics(*s));
            // A 32-bit module always crosses a bridge, even when requested
            // from the direct factory. Drive bridge timing in offline mode.
            s->setOfflineRender(offline || bridged);
            const auto guiValues=s->parameterSnapshot();
            const auto liveIds=s->playbackParameterIds();
            const auto seekValues=s->playbackParameterValues();
            require(liveIds.size()==seekValues.size(),"Monitor lost playback parameters");
            require(guiValues.size()==seekValues.size(),"Seek snapshot changed parameter count");
            for(std::size_t i=0;i<seekValues.size();++i){
                const auto &a=guiValues[i];const auto &b=seekValues[i];
                require(liveIds[i]==b.id,"Monitor remapped a playback parameter");
                require(a.id==b.id && a.value==b.value && a.programSelector==b.programSelector,
                        "Seek snapshot changed the playback parameter mapping");
            }
            const auto snapshot=capturePluginState(*s);
            require(pluginHostPitch(snapshot)==cfg,"Host setting lost on capture");
            // Cross multiple worker control batches, including a partial last batch.
            constexpr unsigned offlineVoices=21;
            if(offline)prepareHostPitchOffline(*s,offlineVoices);
            const auto delay=s->latencyFrames();
            std::cout<<path.filename().string()<<" "<<s->pitchSupport()<<" "<<pass<<" delay "<<delay<<std::endl;
            s->setTransport(120,0,4,4,true,false,0,0);
            Audio audio;
            constexpr double target=443.75;
            require(s->noteOn(1,target,.6),"Initial note rejected");
            render(*s,audio,delay+29952);
            Audio aligned(audio.begin()+2*delay,audio.end());
            if(offline)require(hostPitchStats(*s).capacity==offlineVoices,"Incomplete offline voice reserve");
            if(!pass)reference=aligned;
            else{
                double diff=0;
                for(std::size_t n=0;n<reference.size();++n)
                    diff=std::max(diff,std::abs(double(reference[n])-aligned[n]));
                if(diff>2.e-5)std::cerr<<"Latency-aligned difference "<<diff<<"\n";
                require(diff<=2.e-5,"Direct and bridged output differ");
            }
            aligned.erase(aligned.begin(),aligned.begin()+16384);
            verify(aligned,0,rate,target);
            require(s->noteOn(2,target,.6),"Same-key note rejected");
            render(*s,audio,11776);
            s->setPitch(2,410.75);
            s->noteOff(1);
            render(*s,audio,16384);render(*s,audio,24064);
            verify(audio,0,rate,410.75);
            require(s->sendMidiCC({0,64,127}),"Host sustain rejected");
            if(isolated)require(s->controlChange({0,0},123,0),"All Notes Off rejected under sustain");
            else s->noteOff(2);
            render(*s,audio,16128);
            require(s->isNoteHeld(2) && s->supportsMidiPitchRetarget() &&
                    s->midiPitchRetargetReadiness(2,415)==PitchRetargetReadiness::Ready,
                    "Lost ownership of a pedal-held note");
            verify(audio,0,rate,410.75);
            require(isolated?s->controlChange({0,0},121,0):s->sendMidiCC({0,64,0}),"Host sustain release rejected");
            render(*s,audio,24064);render(*s,audio,4096);
            require(std::ranges::all_of(audio,[](float f){return std::abs(f)<1e-5f;}),"Stuck note after pedal release");
            require(s->noteOn(3,target,.75),"Retrigger after pedal release");
            render(*s,audio,12288);
            s->silence();
            render(*s,audio,12288);render(*s,audio,2048);
            require(std::ranges::all_of(audio,[](float f){return std::abs(f)<1e-5f;}),"Stuck note after panic");
            auto stats=hostPitchStats(*s);
            require(stats.starts==3 && stats.peak==2 && !stats.faults && !stats.rejected && !stats.stolen,
                    "Unexpected module voice counters");
            require(s->sendMidiCC({0,66,127}) && s->noteOn(4,440,.7) &&
                    s->restoreMidiNoteState(4,true,true),"Seek into sostenuto");
            render(*s,audio,16384);
            require(s->isNoteHeld(4),"Seek dropped captured key");
            s->setPitch(4,444.5);
            render(*s,audio,16384);render(*s,audio,24064);
            verify(audio,0,rate,444.5);
            require(s->sendMidiCC({0,66,0}),"Sostenuto up");
            render(*s,audio,16384);
            require(!s->isNoteHeld(4),"Stuck after restored sostenuto");
            if(offline || bridged){
                s->stopProcessing();
                s->setOfflineRender(false);
            }
            s->silence();
            // Keep the live voice limit with deterministic waits on the test thread.
            s->setPlaybackPreparation(true,{},false);
            for(unsigned id=5;id<=132;++id)
                require(s->noteOn(id,440,.5),"Simultaneous attack was dropped");
            render(*s,audio,16384);
            require(!s->isNoteHeld(5) && s->isNoteHeld(132) && s->logicalVoices()==3 &&
                    hostPitchStats(*s).stolen==125,"Worker voice ownership after overload");
            s->noteOff(5);s->setPitch(5,270.);
            s->noteOff(130);s->noteOff(131);s->setPitch(132,445.);
            render(*s,audio,16384);render(*s,audio,24576);
            verify(audio,0,rate,445.);
            s->silence();
            require(s->noteOn(132,440.,.4),"Reused ID after panic");
            render(*s,audio,8192);
            require(s->isNoteHeld(132),"Delayed worker acknowledgement erased a fresh attack");
            s->silence();render(*s,audio,8192);
            s->setPlaybackPreparation(false,{},false);
            s->stopProcessing();
            if(!pass && bridged && mode==HostPitchMode::Resample){
                // VST2 x86 has no direct mode. An event on a different track can
                // split the host quantum, but must not split this plug-in's DSP.
                s->setOfflineRender(true);
                const auto before=isolatedDiagnostics(*s)->submitted;
                std::array<float,512> scratch{};
                unsigned frame=0;
                for(auto count:{73,38,129,16}){
                    s->setTransport(120,2.*frame/rate,4,4,true,false,0,0);
                    s->setEventProjectFrame(frame);
                    s->setTransportSamplePosition(frame);
                    s->render(scratch.data(),count);
                    frame+=count;
                    const auto status=*isolatedDiagnostics(*s);
                    require(!status.failure && status.submitted==before+frame/256 &&
                        status.completed==status.submitted,"Offline x86 DSP blocks differ from playback");
                }
                s->stopProcessing();
            }
        }
    }
}
void autoPitchProbe(const char *exe,const char *module,const char *decision,const char *dir){
    namespace fs=std::filesystem;
    const auto worker=fs::absolute(exe),path=fs::absolute(module),root=fs::absolute(dir)/newId();
    auto live=makePlaybackPlugin(path,48000,0,{},512);
    const auto state=capturePluginState(*live);
    const auto check=[&](const std::string &s,double rate,const fs::path &program){
        pitchTest::AutoProgress progress;
        const auto start=std::chrono::steady_clock::now();
        auto result=pitchTest::automaticPitch(program,root,path,0,s,rate,progress);
        if(result.cached)require(!progress.percent,"Cache hit launched another calibration");
        else if(result.route!=pitchTest::AutoRoute::Unknown)
            require(progress.percent && progress.percent->load()==97,"Worker did not publish measured progress");
        std::cout<<"pitch="<<int(result.route)<<" cached="<<result.cached<<" ms="
                 <<std::chrono::duration<double,std::milli>(std::chrono::steady_clock::now()-start).count()
                 <<" stateBytes="<<s.size()<<std::endl;
        return result;
    };
    const auto first=check(state,48000,worker);
    const auto adjusted=std::string_view(decision)=="adjusted";
    const auto expected=adjusted?pitchTest::AutoRoute::Adjusted:
        std::string_view(decision)=="native"?pitchTest::AutoRoute::Native:pitchTest::AutoRoute::Host;
    require(first.route==expected && !first.cached,"First detection selected the wrong route");
    const auto patch=adjusted?pluginStateWithoutPitchAdjustment(first.state):pluginStateWithHostPitch(first.state,{});
    require(patch==state,"Autotune changed the patch");
    const auto missing=root/"nonexistent-worker";
    const auto warm=check(first.state,48000,missing);
    require(warm.cached && warm.state==first.state && warm.route==first.route,"Warm detection ran a probe");
    auto next=makePlaybackPlugin(path,48000,0,{},512);
    const auto nextState=capturePluginState(*next);
    const auto again=check(nextState,48000,missing);
    require(again.cached==(nextState==state || first.serumPadding),"Incorrect cross-instance patch match");
    require(first.samePatch(state,nextState)==again.cached,"Live patch check disagrees with cache");
    require(!check(state,44100,missing).cached,"Cache survived a rate change");
    if(std::string_view(decision)=="fixture" || adjusted){
        live->setParameter(0,.23);
        const auto changed=capturePluginState(*live);
        require(changed!=state && !first.samePatch(state,changed) && !check(changed,48000,missing).cached,
                "Changed parameter used stale tuning");
    }
    const auto folder=root/"pitch-auto-v1";
    const auto file=fs::directory_iterator(folder)->path();
    std::ofstream(file,std::ios::binary|std::ios::trunc)<<"bad record";
    require(check(state,48000,missing).route==pitchTest::AutoRoute::Unknown,"Corrupt cache was trusted");
    fs::remove(file);fs::remove(folder);fs::remove(root);
}
// Opt-in probe, using the same non-destructive test as Channel settings.
// Arguments are the worker executable, plugin path, and requested route.
void calibratePlugin(const char *exe,const char *module,const std::string &requested) {
    const auto route=requested=="direct-load"?std::string("load"):requested;
    const auto worker=std::filesystem::absolute(exe),path=std::filesystem::absolute(module);
    auto source=makeRemotePlugin(worker,path,pitchTest::sampleRate,0);
    const auto state=capturePluginState(*source);
    const auto controls=source->parameters();
    require(!state.empty(),"Missing native snapshot");
    const auto test=pitchTest::makeTest(440,TuningScale{},12);
    pitchTest::Progress progress;
    pitchTest::Calibration c;
    HostPitchConfig cfg{route=="time"?HostPitchMode::KeepTime:HostPitchMode::Resample,4};
    auto original=test;
    if(route=="keys"){
        // Match the automatic probe's receiver, then validate the full
        // per-key correction on independently opened copies.
        auto receiver=makeRemotePlugin(worker,path,pitchTest::sampleRate,0,state);
        pitchTest::prepareMeasurementReceiver(*receiver);
        pitchTest::run(*receiver,original,progress);
        c.previous=pluginPitchAdjustment(state);
        c.current=pitchTest::probeResponse(*receiver,progress);
        c.controls=pitchTest::probeControls(*receiver,progress);
        c.shared=receiver->usesSharedMidiPitchBend() || receiver->usesGlobalPitchBendOnly();
        c.dynamicConflict=!pitchTest::independentHeld(*receiver,progress);
        receiver->stopProcessing();
        receiver.reset();
        auto corrected=pitchTest::measureKeyTrim(c,original,progress,worker,path,0,state);
        if(corrected.summary.valid)c.comparison=std::move(corrected);
        std::cout<<"key count="<<std::ranges::count_if(c.proposed.keyCents,[](double v){return v!=0;})
                 <<" progress="<<progress.completed.load()<<" shared="<<c.shared<<"\n";
    }else{
        // Channel retest ("auto") and the first-load policy ("load") differ
        // in whether a verified per-key correction can be tried automatically.
        original=pitchTest::calibrate(test,c,progress,worker,path,0,state,{},cfg,
                                      route!="auto" && route!="load",nullptr,nullptr,route=="load");
    }
    const auto printTest=[](const char *label,const auto &t){
        std::vector<double> absolute;
        unsigned modulated=0;
        for(const auto &reading:t.readings){
            if(reading.status!=pitchTest::Reading::Status::Measured || !std::isfinite(reading.cents()))continue;
            absolute.push_back(std::abs(reading.cents()));
            if(reading.modulated)++modulated;
        }
        std::sort(absolute.begin(),absolute.end());
        std::cout<<label<<" valid="<<t.summary.valid<<"/"<<t.summary.total<<" modulated="<<modulated;
        if(!absolute.empty())std::cout<<" median="<<.5*(absolute[absolute.size()/2]+absolute[(absolute.size()-1)/2]);
        std::cout<<" rms="<<t.summary.rms<<" p95="<<t.summary.p95<<" max="<<std::abs(t.summary.worst)
            <<" chords="<<pitchTest::verifiedChords(t)<<"\n";
        if(const auto response=pitchTest::maximumCadenceResponseError(t))
            std::cout<<"max_interval_response_error="<<*response<<" cents\n";
    };
    printTest("native",original);
    std::cout<<"response="<<int(c.current.kind)<<" order="<<c.orderSensitive<<" heldConflict="<<c.dynamicConflict
             <<" fallback="<<c.hostAttempted<<" repair="<<int(c.repair)<<" latency="<<c.latency<<" error="<<c.hostError<<"\n";
    if(c.comparison)printTest("verified",*c.comparison);
    const auto after=source->parameters();
    require(controls.size()==after.size(),"Parameter count changed on live instrument");
    for(std::size_t n=0;n<after.size();++n)
        require(controls[n].id==after[n].id && controls[n].value==after[n].value,"Original parameter changed");
    if(c.hostProposal){
        require(pluginStateWithHostPitch(c.proposal,{})==state,"Modified native state");
        require(c.hostProposal->mode==cfg.mode && c.hostProposal->voices==cfg.voices,"Wrong fallback route");
        auto loaded=makeRemotePlugin(worker,path,pitchTest::sampleRate,0,c.proposal);
        require(activeHostPitch(*loaded)==c.hostProposal && pluginHostPitch(capturePluginState(*loaded))==c.hostProposal,
                "Applied state did not survive reload");
    }else if(route=="keys" || c.repair==pitchTest::Repair::PerKey){
        require(c.comparison && c.repair==pitchTest::Repair::PerKey,"No verified key table");
        require(pluginStateWithoutPitchAdjustment(c.proposal)==pluginStateWithoutPitchAdjustment(state),
                "The key sweep changed the original plugin state");
    }else require(route=="auto" || route=="load","Requested route was not verified");
    if(route=="load"){
        const auto &checked=c.comparison?*c.comparison:original;
        require(checked.summary.valid==checked.readings.size() && checked.summary.p95<=1.75 &&
                std::abs(checked.summary.worst)<=3.,"First-load accuracy requirements failed");
        if(requested=="direct-load"){
#ifdef _WIN64
            // Use the same route as a direct import, including automatic
            // x86 bridging. Render from another thread, as during playback.
            DirectPluginThread owner;
            owner.start();
            const bool bridged=pluginFileKind(path)=="vst2" && pluginWorkerExecutableFor(worker,path)!=worker;
            auto open=[&]{
                auto p=makePlaybackPlugin(path,pitchTest::sampleRate,0,c.comparison?c.proposal:state,512);
                if(bridged)require(!directPluginOwner(*p) && remoteBridgeLatency(*p),"Missing x86 bridge");
                else require(directPluginOwner(*p)==&owner,"Direct import did not use the SDK owner");
                pitchTest::prepareMeasurementReceiver(*p);
                return p;
            };
            // The x86 SDK lives in a worker. Its client, like the one handed
            // off by the import dialog, belongs to the control thread.
            auto direct=bridged ? open() : owner.submit(open).get();
            // Exercise the monitor's ID-only lookup through the actual owner
            // and worker paths, including any controls hidden from the GUI.
            const auto ids=direct->playbackParameterIds();
            const auto values=direct->playbackParameterValues();
            require(ids.size()==values.size(),"Direct monitor lost playback parameters");
            for(std::size_t i=0;i<values.size();++i)
                require(ids[i]==values[i].id,"Direct monitor remapped a playback parameter");
            auto loaded=test;
            for(int edo:{22,31}){
                loaded.beginGroup(std::to_string(edo)+" EDO at A443");
                for(int i=0;i<edo;++i)
                    loaded.add(std::to_string(i),443.*std::exp2(double(i)/edo-.75));
            }
            pitchTest::Progress directProgress;
            pitchTest::run(*direct,loaded,directProgress);
            printTest(bridged?"direct-x86":"direct",loaded);
            require(loaded.summary.valid==loaded.readings.size() && loaded.summary.p95<=1.75 &&
                    std::abs(loaded.summary.worst)<=3. && pitchTest::verifiedChords(loaded),
                    "Direct import accuracy requirements failed");
#else
            throw std::runtime_error("Direct load probe requires a Win64 host");
#endif
        }
    }
    require(c.comparison ? c.verified.matched() && pitchTest::verifiedChords(*c.comparison)
        : (c.current.matched() && !c.orderSensitive && !c.dynamicConflict && pitchTest::verifiedChords(original)),
        "No verified route");
}
} // namespace
namespace {
// Compare a normal release with a hard reset on the same init patch.
// This is opt-in; release effects can make other presets unsuitable for it.
void probeReset(const char *modulePath) {
    auto path=std::filesystem::absolute(modulePath);
    auto plugin=makePlaybackPlugin(path,48000,0,{},512);
    plugin->setOfflineRender(true);
    auto rms=[](const Audio &a){
        double sum=0;
        for(auto v:a)sum+=v*v;
        return std::sqrt(sum/a.size());
    };
    Audio a;
    for(int i=1;i<=3;++i){
        require(plugin->noteOn(i,440.,.6),"Reset probe could not start");
        a.resize(24064*2);
        struct BusCheck { float peak=0,stereo=0,difference=0; };
        std::vector<BusCheck> check(plugin->outputBusCount());
        for(unsigned t=0;t<24064;t+=256){
            plugin->render(a.data()+2*t,256);
            if(i!=1)continue;
            std::array<float,512> main{};
            for(std::size_t bus=0;bus<plugin->outputBusCount();++bus){
                std::array<float,512> samples{};
                if(!plugin->copyOutputBus(bus,samples.data(),256))continue;
                if(!bus)main=samples;
                auto &b=check[bus];
                for(unsigned j=0;j<samples.size();++j){
                    b.stereo=std::max(b.stereo,std::abs(samples[j]-samples[j^1]));
                    b.peak=std::max(b.peak,std::abs(samples[j]));
                    b.difference=std::max(b.difference,std::abs(samples[j]-main[j]));
                }
            }
        }
        require(!plugin->takeProcessingError() && std::ranges::all_of(a,[](float v){return std::isfinite(v);}),"Reset probe error");
        if(i==1)for(std::size_t bus=0;bus<check.size();++bus){
            const auto &b=check[bus];
            std::cout<<"bus "<<bus<<" peak="<<b.peak<<" stereoDifference="<<b.stereo<<" mainDifference="<<b.difference<<"\n";
        }
        const double level=rms(a);
        if(i==1)plugin->noteOff(i);
        else if(i==2)plugin->silence();
        else {plugin->noteOff(i);plugin->silence();plugin->silence();}
        render(*plugin,a,48000);render(*plugin,a,8192);
        const auto tail=rms(a);
        std::cout<<"reset test "<<i<<" level "<<level<<" remaining "<<tail<<std::endl;
        require(level>1.e-5 && tail<level*.001,"Unexpected sound after reset");
    }
    plugin->stopProcessing();
}

Audio pitchRender(AudioEngine &engine,unsigned count){
    Audio pcm(2*count);
    for(unsigned pos=0;pos<count;pos+=256){
        engine.process(pcm.data()+2*pos,std::min(256u,count-pos));
        if(engine.takePluginProcessingError())throw std::runtime_error(engine.processingErrorReason());
    }
    require(std::ranges::all_of(pcm,[](float v){return std::isfinite(v);}),"Bad engine PCM");
    return pcm;
}
void pitchWindow(const Audio &pcm,unsigned start,unsigned length,double hz){
    require((start+length)*2<=pcm.size(),"Short engine PCM");
    verify(Audio(pcm.begin()+2*start,pcm.begin()+2*(start+length)),0,48000,hz);
}
void pitchTransport(const char *workerPath,const char *modulePath){
    namespace fs=std::filesystem;
    const auto exe=fs::absolute(workerPath),path=fs::absolute(modulePath);
    for(auto mode:{HostPitchMode::Resample,HostPitchMode::KeepTime})for(bool remote:{false,true}){
        const auto worker=remote?exe:fs::path{};
        std::cout<<"transport "<<int(mode)<<" isolated "<<remote<<std::endl;
        Document d;
        auto &channel=d.channels.front();
        channel.kind=pluginFileKind(path);channel.asset=pathToUtf8(path);
        channel.pluginState=pluginStateWithHostPitch({},HostPitchConfig{mode,3});
        d.patterns[0].notes={{newId(),Beat{},Beat(8),Pitch::relative(0),.7,d.channels.front().id}};
        d.clips[0].length=Beat(8);
        validate(d);
        auto engine=std::make_unique<AudioEngine>();
        if(!remote && mode==HostPitchMode::Resample){
            // Identical plugin input, including a non-12-EDO pitch. The monitor
            // margin must be a stereo level change only, after host tuning.
            const auto monitor=[&](bool protect) {
                auto synth=std::make_unique<AudioEngine>();
                synth->prepare(d,path.parent_path(),48000,false,worker);
                synth->setAuditionOnly(true);
                synth->setRollPreviewHeadroom(protect);
                require(synth->previewNote(AudioEngine::keyboardPreviewBit|1,0,442.5,.75,true),
                        "Microtonal keyboard preview rejected");
                auto audio=pitchRender(*synth,24000);
                synth->stopProcessing();
                return audio;
            };
            const auto normal=monitor(false),protectedPcm=monitor(true);
            pitchWindow(protectedPcm,6000,18000,442.5);
            for(std::size_t i=0;i<normal.size();++i)
                require(protectedPcm[i]==normal[i]*.25f,"Monitor altered the plugin waveform");
            engine->prepare(d,path.parent_path(),48000,false,worker);
            engine->setAuditionOnly(true);
            const auto key=AudioEngine::keyboardPreviewBit;
            const auto block=[&](unsigned expected){
                pitchRender(*engine,256);
                require(hostPitchStats(*engine->instrument(0)).starts==expected,
                        "Wrong attack count during piano-roll pointer slide");
            };
            const auto slide=[&](unsigned i,double load=40.){
                require(engine->previewKeyboardSlide(key+i-1,key+i,0,440.+i*11,.7,load),"Slide queue full");
            };
            require(engine->previewNote(key,0,440,.65,true),"Key down rejected");
            block(1);
            slide(1,0.);block(2);
            slide(2);block(2); // Under load the previous attack lasts one extra block.
            slide(3);block(3); // Key 2 was superseded before its first sample.
            slide(4);block(3);
            block(4); // Without another move, key 4 still starts on the next block.
            slide(5);
            require(engine->previewNote(key+5,0,495,0,false),"Pointer release rejected");
            block(5); // A release is never held back.
            require(engine->previewNote(key+6,0,440,.5,true) && engine->previewNote(key+6,0,440,0,false) &&
                    engine->previewNote(key+7,0,550,.5,true),"Independent click rejected");
            block(7);
            slide(8,75.);block(8);
            slide(9,60.);block(8);
            slide(10,10.);block(8); // Avoid retriggering on a single lighter block.
            slide(11);block(8);
            slide(12,92.);block(9); // At 48 kHz, three deferred blocks are the 16 ms limit.
            slide(13,90.);block(9);
            block(10); // No further movement, play the destination now.
            slide(14,90.);block(10);
            require(engine->previewNote(key+14,0,594,0,false),"Final release rejected");
            block(11);
            pitchRender(*engine,8192);
            require(!engine->instrument(0)->logicalVoices() && !engine->droppedPreviewEvents(),"Stuck preview key");
            // The sound card can be almost idle while an isolated instrument
            // accumulates release tails. Only a sustained drag gets the guard.
            require(engine->previewNote(key+15,0,440,.65,true),"New pointer gesture rejected");
            block(12);
            for(unsigned i=16;i<=21;++i){slide(i,0.);block(i-3);}
            slide(22,0.);block(18);
            slide(23,0.);block(18);
            slide(24,0.);block(18);
            slide(25,0.);block(19);
            slide(26,0.);block(19);
            block(20); // Stationary destination, no additional movement required.
            require(engine->instrument(0)->isNoteHeld(key+26),"Fast pointer missed its destination");
            require(engine->previewNote(key+26,0,726,0,false) &&
                    engine->previewNote(key+27,0,440,.65,true),"Following click rejected");
            slide(28,0.);block(21); // Click 27 and the first movement arrive together.
            slide(29,0.);
            pitchRender(*engine,256);
            const bool fresh=engine->instrument(0)->isNoteHeld(key+29);
            require(engine->previewNote(key+29,0,759,0,false),"Following release rejected");
            pitchRender(*engine,8192);
            // A drag can start above both MIDI and Nyquist. Rejected
            // attacks must not hold back the first playable destination.
            require(engine->previewNote(key+30,0,28000,.7,true),"High click not queued");
            pitchRender(*engine,256);
            for(unsigned i=31;i<=36;++i){
                require(engine->previewKeyboardSlide(key+i-1,key+i,0,27000.-(i-31)*100.,.7,0.),"High slide not queued");
                pitchRender(*engine,256);
            }
            require(engine->previewKeyboardSlide(key+36,key+37,0,440.,.7,0.),"Valid destination not queued");
            pitchRender(*engine,256);
            const bool valid=engine->instrument(0)->isNoteHeld(key+37);
            std::cout<<"Fast pointer: fresh="<<fresh<<" first playable="<<valid<<std::endl;
            require(fresh && valid,"A new pointer gesture or out-of-range slide delayed a valid note");
            require(engine->previewNote(key+37,0,440.,0,false),"Destination release rejected");
            pitchRender(*engine,8192);
            require(!engine->instrument(0)->logicalVoices() && !engine->droppedPreviewEvents(),"Dense drag left notes");
            engine->stopProcessing();
            engine=std::make_unique<AudioEngine>();
        }
        engine->prepare(d,path.parent_path(),48000,true,worker);
        const auto delay=engine->latencyFrames();
        const auto first=delay+6500;
        auto *initial=engine->instrument(0);
        pitchWindow(pitchRender(*engine,first+12300),first,12000,440.);
        auto edit=[&](Document modified,double result){
            std::cout<<"  retarget held voice to "<<result<<" Hz"<<std::endl;
            validate(modified);
            auto context=engine->playbackCompileContext();
            context.allowNative=true;
            auto delta=compilePlaybackChange(d,modified,context);
            require(bool(delta),"No playback plan for active pitch change");
            require(engine->queueCompiledPlayback(delta,context.generation)==PlaybackQueueResult::Queued,
                    "Pitch change blocked in queue");
            auto pcm=pitchRender(*engine,first+18300);
            engine->mainThreadTick(); // Reclaim the previous plan on the owner thread.
            require(!engine->takePlanRejection(),"Pitch change rejected");
            require(!engine->playbackUpdatePending(),"Pitch change not retired");
            pitchWindow(pcm,first,18000,result);
            require(initial==engine->instrument(0) && hostPitchStats(*initial).starts==1,
                    "Pitch edit replaced instrument or retriggered held key");
            d=std::move(modified);
        };
        auto next=d;
        next.patterns.front().notes[0].pitch=Pitch::relative(21);
        edit(next,440.*std::exp2(21./1200));
        next.referenceHz=438;
        edit(next,438.*std::exp2(21./1200));
        next.automation.push_back({newId(),"","referenceHz",true,false,{{newId(),Beat{},446},{newId(),Beat(8),446}}});
        edit(next,446.*std::exp2(21./1200));
        auto tuning=std::make_shared<AdaptiveTuning>();
        tuning->offsets={{Beat{},-13.686},{Beat(8),-13.686}};
        next.patterns.front().notes[0].adaptive.data=tuning;
        const auto target=446.*std::exp2((21.-13.686)/1200);
        edit(next,target);
        engine->beginPausedInputMonitoring();
        pitchRender(*engine,first+300);
        engine->resumePausedPlayback(256);
        pitchWindow(pitchRender(*engine,first+18500),first,18000,target);
        engine->stopProcessing();
        engine.reset();

        // Resolve the actual link in the score. The anchor has finished
        // before we measure the target, so it cannot hide the latter.
        auto linked=d;
        linked.automation.clear();
        linked.patterns[0].notes={
            {"base",Beat{},Beat(1),{PitchBinding::AbsoluteHz,291.25},.5,d.channels.front().id},
            {"linked",Beat(1),Beat(2),{PitchBinding::AbsoluteHz,440},.6,d.channels.front().id}};
        setPitchLink(linked.patterns[0],"base","linked",{{{3,2}},0.},linked.referenceHz);
        linked.clips.front().length=Beat(4);
        linked.loopRange=true;linked.loopStart=Beat(0);linked.loopEnd=Beat(4);
        validate(linked);
        engine=std::make_unique<AudioEngine>();
        engine->prepare(linked,path.parent_path(),48000,true,worker);
        engine->setLoop(true);
        auto pcm=pitchRender(*engine,2*96000+delay);
        for(unsigned start:{0u,96000u}){
            pitchWindow(pcm,start+first,13000,291.25);
            pitchWindow(pcm,start+first+24000,25000,291.25*1.5);
        }
        engine->stopProcessing();
    }
}

void pitchWorkerFailure(const char *workerPath,const char *modulePath,const char *output){
    namespace fs=std::filesystem;
    const auto exe=fs::absolute(workerPath),path=fs::absolute(modulePath);
    require(fs::is_regular_file(exe) && fs::is_regular_file(path),"Worker test files missing");
    const auto folder=fs::absolute(output)/newId();
    fs::create_directories(folder);
    auto d=demoDocument();
    auto &channel=d.channels.front();
    channel.kind=pluginFileKind(path);
    channel.asset=pathToUtf8(path);
    for(auto mode:{HostPitchMode::Resample,HostPitchMode::KeepTime}){
        channel.pluginState=pluginStateWithHostPitch({},HostPitchConfig{mode,3});
        validate(d);
        bool failed=false;
        try{
            // The fixture exits on its first process call, in the worker only.
            exportWav(d,path.parent_path(),folder/"failed.wav",48000,nullptr,0,WavEncoding::Float32,
                      false,-100,.5,nullptr,exe);
        }catch(const std::exception &e){
            const std::string_view reason=e.what();
            std::cout<<"Isolated export stopped: "<<reason<<std::endl;
            if(reason.find("worker")==reason.npos && reason.find("Worker")==reason.npos &&
               reason.find("Isolated")==reason.npos && reason.find("isolated")==reason.npos)throw;
            failed=true;
        }
        require(failed && fs::is_empty(folder),"Worker failure left incomplete output");
    }
    fs::remove(folder);
}
void pitchEngineTest(const char *workerPath,const char *modulePath,const char *output){
    namespace fs=std::filesystem;
    const auto exe=fs::absolute(workerPath),path=fs::absolute(modulePath);
    const auto folder=fs::absolute(output)/newId();
    fs::create_directories(folder);
    Document d;
    d.bpm=120;d.referenceHz=442.5;
    auto &channel=d.channels.front();
    channel.kind=pluginFileKind(path);channel.asset=pathToUtf8(path);
    auto &notes=d.patterns.front().notes;
    notes={{newId(),Beat(0),Beat(3),Pitch::relative(0),.6,channel.id}};
    notes[0].pitchCurve={{Beat(0),0,false},{Beat(1),0,false},{Beat(3,2),35,false}};
    d.clips[0].length=Beat(4);
    const double shifted=d.referenceHz*std::exp2(35./1200);
    for(auto mode:{HostPitchMode::Resample,HostPitchMode::KeepTime}){
        channel.pluginState=pluginStateWithHostPitch({},HostPitchConfig{mode,2});
        validate(d);
        Audio direct;
        for(bool remote:{false,true}){
            const auto worker=remote?exe:fs::path{};
            std::cout<<channel.kind<<" "<<int(mode)<<" isolated "<<remote<<std::endl;
            auto engine=std::make_unique<AudioEngine>();
            engine->prepare(d,path.parent_path(),48000,true,worker);
            const auto delay=engine->latencyFrames();
            auto pcm=pitchRender(*engine,delay+96000);
            pcm.erase(pcm.begin(),pcm.begin()+2*delay);
            pitchWindow(pcm,5500,16000,442.5);
            pitchWindow(pcm,49500,18000,shifted);
            require(hostPitchStats(*engine->instrument(0)).starts==1,"Slide retriggered a host voice");
            require(std::ranges::all_of(pcm.begin()+2*90000,pcm.end(),[](float f){return std::abs(f)<1.e-5f;}),
                    "Note continued after its release");
            // Seek into a held bend, then restart at the original base.
            engine->seek(48000);
            pitchWindow(pitchRender(*engine,delay+22000),delay+6000,15200,shifted);
            engine->seek(0);
            pitchWindow(pitchRender(*engine,delay+22000),delay+6000,15200,442.5);
            engine->stopProcessing();
            engine.reset();
            const auto file=folder/"export.wav";
            // An isolated offline graph owns all plugin lifecycle calls,
            // even when the UI is unavailable for the entire render.
            MainThreadTasks ui;
            if(remote)ui.close();
            exportWav(d,path.parent_path(),file,48000,nullptr,0,WavEncoding::Float32,
                      false,-100,.5,&ui,worker,0,4);
            auto exported=SampleAsset::load(file);
            fs::remove(file);
            require(exported.frames()==96000,"Export length differs from arrangement");
            auto compare=[&](const Audio &a,const Audio &b){
                require(a.size()==b.size(),"Mismatched export size");
                double delta=0;
                for(std::size_t i=0;i<a.size();++i)delta=std::max(delta,std::abs(double(a[i])-b[i]));
                std::cout<<"aligned peak difference "<<delta<<std::endl;
                require(delta<2.e-5,"Offline/direct alignment");
            };
            compare(pcm,exported.stereo);
            if(!remote)direct=std::move(pcm);
            else compare(direct,pcm);

            auto layered=d;
            auto &batch=layered.patterns.front().notes;
            auto layer=[&]{
                auto n=batch[0];n.id=newId();n.pitchCurve.clear();n.velocity=.1;
                batch.push_back(n);
            };
            while(batch.size()<6)layer();
            validate(layered);
            engine=std::make_unique<AudioEngine>();
            engine->prepare(layered,path.parent_path(),48000,true,worker);
            pitchRender(*engine,12288);
            const auto stats=hostPitchStats(*engine->instrument(0));
            require(stats.capacity>=6 && stats.peak==6 && !stats.stolen && !stats.rejected,
                    "Offline rendering lost voices above the live cap");
            engine->stopProcessing();engine.reset();
            if(!remote)continue;
            auto attempt=[&](const std::atomic<bool> *cancel,std::string_view expected){
                try{
                    exportWav(layered,path.parent_path(),file,48000,cancel,0,WavEncoding::Float32,
                              false,-100,.5,nullptr,worker);
                }catch(const std::exception &e){
                    if(std::string_view(e.what()).find(expected)==std::string_view::npos)throw;
                    return;
                }
                throw std::runtime_error("Incomplete render accepted");
            };
            const std::atomic<bool> cancel{true};
            attempt(&cancel,"cancel");
            while(batch.size()<=HostPitchConfig::maxOfflineVoices)layer();
            validate(layered);
            attempt(nullptr,"voice limit");
            require(fs::is_empty(folder),"Unexpected partial export");
            {std::ofstream old(file,std::ios::binary);old<<"existing";}
            attempt(nullptr,"exists");
            {std::ifstream old(file,std::ios::binary);std::string s;old>>s;require(s=="existing","Overwrote previous audio");}
            fs::remove(file);
        }
    }
    fs::remove(folder);
}
} // namespace

int main(int argc,char **argv) try {
    if(argc==6 && std::string_view(argv[1])=="--auto-plugin-pitch")
        return cw::pitchTest::automaticPitchChild(cw::pathFromUtf8(argv[2]),argv[3],std::stoull(argv[4]),std::stoi(argv[5]));
    if(argc==6 && std::string_view(argv[1])=="--auto"){
        autoPitchProbe(argv[2],argv[3],argv[4],argv[5]);return 0;
    }
    if(argc==4 && std::string(argv[1])=="--buses"){
        pitchBuses(argv[2],argv[3]);return 0;
    }
    if(argc==5 && std::string(argv[1])=="--worker-failure"){
        pitchWorkerFailure(argv[2],argv[3],argv[4]);return 0;
    }
    if(argc==4 && std::string(argv[1])=="--transport"){
        pitchTransport(argv[2],argv[3]);return 0;
    }
    if(argc==3 && std::string(argv[1])=="--reset"){probeReset(argv[2]);return 0;}
    if((argc==3 || argc==4) && std::string_view(argv[1])=="--vst2-automation"){
        vst2Automation(std::filesystem::absolute(argv[2]),argc==4?std::filesystem::absolute(argv[3]):std::filesystem::path{});return 0;
    }
    if(argc==5 && std::string(argv[1])=="--engine"){
        pitchEngineTest(argv[2],argv[3],argv[4]);return 0;
    }
#ifdef CW_HOST_PITCH_TRACE
    if(argc==9 && (std::string(argv[1])=="--device" || std::string(argv[1])=="--device-triad"))
        return cw::probe::benchPitch(argv[2],argv[3],argv[4],std::stoul(argv[5]),std::stoul(argv[6]),
            std::stoul(argv[7]),std::string_view(argv[8])=="isolated",std::string_view(argv[1])=="--device-triad");
#endif
    if(argc==4 && std::string(argv[1])=="--keyboard-sweep"){
        for(int edo:{31,22,12})keyboardSweep(std::filesystem::absolute(argv[2]),std::filesystem::absolute(argv[3]),edo);
        return 0;
    }
    if(argc==4 && std::string(argv[1])=="--module"){
        testModule(argv[2],argv[3]);return 0;
    }
    if(argc==5 && std::string(argv[1])=="--calibrate"){
        calibratePlugin(argv[2],argv[3],argv[4]);return 0;
    }
    require(argc==2,"Choose a test");
    const std::string test=argv[1];
    if(test=="state"){persistence();cancelPoolCreation();return 0;}
    for(auto mode:{HostPitchMode::Resample,HostPitchMode::KeepTime}){
        if(test=="same_key"){
            independent(mode,48000,256);independent(mode,44100,127);
            voiceEdits(mode,true);voiceEdits(mode,false);
        }
        else if(test=="unresponsive")origins(mode);
        else if(test=="calibration")verifyDirectCentre(mode);
        else if(test=="pressure")stress(mode);
        else if(test=="clock")clockTest(mode);
        else if(test=="offline")offline(mode);
        else throw std::runtime_error("Unknown test");
    }
    return 0;
}catch(const std::exception &e){std::cerr<<e.what()<<"\n";return 1;}
