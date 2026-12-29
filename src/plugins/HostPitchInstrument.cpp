// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "plugins/HostPitch.h"
#include "plugins/DirectPluginReceiver.h"
#include "plugins/HostPitchDsp.h"
#include "plugins/PluginHost.h"
#include "plugins/PluginPitchAdjustment.h"
#include <atomic>
#include <limits>
#include <tuple>

namespace cw {
namespace {
constexpr unsigned quantum=HostPitchDsp::block;
using Block=std::array<float,2*quantum>;

struct Part {
    std::unique_ptr<IInstrument> source;
    std::unique_ptr<HostPitchDsp> dsp;
    std::uint64_t id=0,serial=0,tailAge=0,quiet=0;
    unsigned channel=0,fade=0;
    bool down=false,captured=false,releasing=false,pending=false;
    std::uint64_t appliedRevision=0;
    double base=0,target=0;
    float level=0;
    bool active() const {return id || fade;}
};

struct Transport {
    double bpm=120,beat=0,loopStart=0,loopEnd=0,increment=0;
    int numerator=4,denominator=4;
    bool playing=false,loop=false;
    std::int64_t frame=-1;
    std::optional<std::int64_t> position;
    std::uint64_t loopOffset=0;
    void apply(IInstrument &source,double projectOffset,double ratio,double rate) const {
        const auto offset=std::int64_t(std::llround(projectOffset));
        source.setEventProjectFrame(frame<0?frame:frame+offset);
        source.setTransportSamplePosition(position?std::optional(*position+offset):std::nullopt);
        source.setTransportLoopOffset(loopOffset);
        const double q=beat+(bpm+increment*.5*projectOffset)*projectOffset/(60.*rate);
        source.setTransport(bpm+increment*projectOffset,q,numerator,denominator,playing,loop,loopStart,loopEnd);
        source.setTempoIncrement(increment/ratio);
    }
};

class HostPitchInstrument : public IInstrument, public PluginPitchReceiver {
    const double rate_;
    const unsigned fadeFrames_;
    HostPitchFactory factory_;
    std::vector<Part> parts_;
    std::vector<Block> mix_;
    std::vector<PluginOutputBus> buses_;
    std::optional<MpeOutputConfig> originalMpe_;
    std::optional<std::uint32_t> tail_;
    unsigned nativeLatency_=0,latency_=0,rendered_=0;
    Block scratch_{},port_{};
    Transport transport_;
    std::array<bool,16> damper_{},sostenuto_{};
    std::uint64_t serial_=0;
    std::atomic<std::uint64_t> starts_{0},stolen_{0},rejected_{0},faults_{0};
    std::atomic<unsigned> peak_{0},capacity_{0};
    std::atomic<bool> error_{false},syncPending_{false};
    // User gestures remain intact in the primary's event stream. Only the
    // current value of each writable control is needed to align the private
    // copies before their next block. The feedback thread owns neither the
    // controller (CLAP/VST3) nor, for a local GUI, the audio input queues.
    struct Mirror {
        std::uint32_t id;
        bool controller;
        std::atomic<std::uint64_t> revision{0},cancelledThrough{0};
        std::atomic<double> pending{-1.}; // Normalised values are in [0,1].
        // Audio owner only. All private voices see the same block snapshot.
        std::uint64_t blockRevision=0;
        double blockValue=-1.;
    };
    std::vector<Mirror> mirrors_;
    std::atomic<std::uint64_t> mirrorRevision_{0};
    std::uint64_t blockRevision_=0;
    std::atomic<bool> pendingController_{false};
    bool offline_=false;
    std::optional<unsigned> origin_;
    bool allDialects_=false;

    IInstrument &primary() const {return *parts_.front().source;}
    template<class F> bool each(F f) {
        bool ok=true;
        for(auto &part:parts_)ok=f(*part.source) && ok;
        return ok;
    }
    bool fail() {
        ++faults_;
        error_.store(true,std::memory_order_release);
        return false;
    }
    // Rebuild only on the stopped SDK owner. Meters must never fill the
    // fan-out queue, or be sent back to the plugin as parameter changes.
    void prepareMirrors(){
        auto ids=primary().playbackParameterIds();
        // In particular VST2 indices are contiguous. Never force a title
        // query on a cold instrument just to discover writable controls.
        if(std::ranges::any_of(ids,[&](auto id){return !supportsParameterAutomation(id);})){
            auto catalog=primary().parameterSnapshot();
            ids.clear();
            for(const auto &p:catalog)if(!p.readOnly)ids.push_back(p.id);
        }
        std::ranges::sort(ids);
        mirrors_=std::vector<Mirror>(ids.size());
        for(std::size_t i=0;i<ids.size();++i){
            mirrors_[i].id=ids[i];
            mirrors_[i].controller=!supportsParameterAutomation(ids[i]);
        }
        mirrorRevision_=blockRevision_=0;
        for(auto &part:parts_)part.appliedRevision=0;
        pendingController_=false;
    }
    Mirror *mirror(std::uint32_t id){
        auto it=std::ranges::lower_bound(mirrors_,id,{},&Mirror::id);
        return it!=mirrors_.end() && it->id==id?&*it:nullptr;
    }
    void supersede(std::uint32_t id){
        const auto published=mirrorRevision_.load(std::memory_order_acquire);
        if(!published && !pendingController_.load(std::memory_order_acquire))return;
        if(auto *slot=mirror(id)){
            if(slot->controller)slot->pending.store(-1.,std::memory_order_release);
            // A live host edit is already delivered to every copy. Cancel
            // older snapshots, even if another native edit follows this one
            // in the same block and replaces the pending value again.
            else slot->cancelledThrough.store(published,std::memory_order_release);
        }
    }
    void applyControllerMirrors(){
        if(!pendingController_.load(std::memory_order_acquire) || !pendingController_.exchange(false))return;
        for(auto &slot:mirrors_){
            if(!slot.controller || slot.pending.load(std::memory_order_relaxed)<0.)continue;
            const auto value=slot.pending.exchange(-1.);
            if(value<0.)continue;
            for(std::size_t i=1;i<parts_.size();++i)
                if(!parts_[i].source->setLiveParameter(slot.id,value))fail();
            syncPending_=true;
        }
    }
    void snapshotDspMirrors(){
        const auto next=mirrorRevision_.load(std::memory_order_acquire);
        if(next==blockRevision_)return;
        blockRevision_=next;
        for(auto &slot:mirrors_){
            if(slot.controller)continue;
            // The producer tags the slot before publishing its value, then
            // commits the global revision. Reading in reverse order ensures
            // a racing newer value also exposes its newer tag. Never wait.
            slot.blockValue=slot.pending.load(std::memory_order_acquire);
            slot.blockRevision=slot.revision.load(std::memory_order_relaxed);
        }
    }
    // Commit only immediately before a real source render. A tiny output
    // slice may need no resampled frames. A CC120 or voice steal could
    // then discard a queued event before that replica ever consumed it.
    void applyDspMirrors(Part &p){
        if(p.appliedRevision==blockRevision_ || &p==&parts_.front())return;
        for(const auto &slot:mirrors_){
            if(slot.blockRevision<=p.appliedRevision || slot.blockRevision>blockRevision_)continue;
            if(slot.blockRevision<=slot.cancelledThrough.load(std::memory_order_acquire))continue;
            if(slot.blockValue>=0. && !p.source->setManualAutomationParameter(slot.id,slot.blockValue))fail();
        }
        p.appliedRevision=blockRevision_;
    }
    void discardPreviousPatchEdits(){
        // Patch replacement is exclusive. Discard pre-load feedback as well
        // as any values already collected, never events from the new patch.
        PluginEditEvent edit;
        while(primary().popPluginEdit(edit)){}
        for(auto &slot:mirrors_){slot.pending=-1.;slot.blockValue=-1.;}
        pendingController_=syncPending_=false;
    }
    bool reject() {
        ++rejected_;
        if(offline_)fail();
        return false;
    }
    void prepareDsp(Part &part){
        auto &s=*part.source;
        if(s.latencyFrames()!=nativeLatency_ || s.outputBusCount()!=mix_.size())
            throw std::runtime_error("Host pitch copies disagree on latency or outputs");
        const auto buses=s.outputBusInfo();
        if(buses.size()!=buses_.size())throw std::runtime_error("Host pitch output layout changed");
        for(std::size_t i=0;i<buses.size();++i)if(buses[i].channels!=buses_[i].channels ||
            buses[i].main!=buses_[i].main || buses[i].id!=buses_[i].id)
            throw std::runtime_error("Host pitch output identity changed");
        part.dsp=std::make_unique<HostPitchDsp>(rate_,hostPitch_->mode,unsigned(mix_.size()),nativeLatency_);
        latency_=part.dsp->latency();
    }
    static void checkCancelled(const std::atomic<bool> *stop) {
        if(stop && stop->load(std::memory_order_acquire))throw std::runtime_error("Plugin loading cancelled");
    }
    // Borrow the flag only for initial construction. The retained factory
    // and any later offline growth outlive the original loading job.
    void grow(unsigned n,const std::atomic<bool> *stop=nullptr) {
        // Stopped control owner only. The extra realtime slot lets the old
        // voice fade while the replacement attacks without waiting.
        parts_.reserve(n);
        while(parts_.size()<n){
            Part part;
            checkCancelled(stop);
            part.source=factory_();
            checkCancelled(stop);
            if(!part.source)throw std::runtime_error("Cannot create independent plugin voices");
            auto &s=*part.source;
            if(auto *adapter=dynamic_cast<PluginPitchReceiver *>(&s))adapter->useUnbentKeys();
            if(s.processingSuspendedForRestart() && !s.refreshStoppedMetadata(false))
                throw std::runtime_error("Host pitch plugin needs a stopped restart");
            if(origin_ && !s.configureProjectMidiSource(*origin_,allDialects_))
                throw std::runtime_error("Host pitch MIDI source unavailable");
            if(offline_)s.setOfflineRender(true);
            // Plugin processors may defer expensive per-instance DSP setup
            // until their first process call. Do this with no input events
            // while the pool is still owned by the stopped control thread.
            s.render(scratch_.data(),quantum);
            s.stopProcessing();
            checkCancelled(stop);
            if(s.takeProcessingError() || s.processingSuspendedForRestart())
                throw std::runtime_error("Independent plugin voice failed to initialise");
            if(parts_.empty()){
                if(!s.outputBusCount() || s.outputBusCount()>32)
                    throw std::runtime_error("Host pitch requires an instrument with audio outputs");
                buses_=s.outputBusInfo();
                mix_.resize(s.outputBusCount());
                nativeLatency_=s.latencyFrames();
                tail_=s.tailFrames();
            }
            prepareDsp(part);
            parts_.push_back(std::move(part));
        }
        capacity_.store(offline_?unsigned(parts_.size()):hostPitch_->voices);
    }
    Part *find(std::uint64_t id) {
        if(id)for(auto &p:parts_)if(p.id==id && !p.releasing)return &p;
        return nullptr;
    }
    void clear(Part &p){
        p.source->silence();
        p.id=0;p.fade=0;p.down=p.captured=p.releasing=false;
        p.pending=true;
    }
    void release(Part &p){
        if(!p.releasing){
            p.source->noteOff(p.serial);
            p.releasing=true;p.tailAge=p.quiet=0;
        }
        p.down=p.captured=false;
    }
    void keyUp(Part &p){
        p.down=false;
        if(!damper_[p.channel] && !p.captured)release(p);
    }
    Part *acquire() {
        Part *available=nullptr,*retiring=nullptr,*victim=nullptr;
        unsigned count=0;
        auto rank=[](const Part &p){return std::tuple{!p.releasing,p.level,p.serial};};
        for(auto &p:parts_){
            if(!p.active()){if(!available)available=&p;continue;}
            if(p.fade){
                if(!retiring || p.fade<retiring->fade)retiring=&p;
                continue;
            }
            ++count;
            if(!victim || rank(p)<rank(*victim))victim=&p;
        }
        if(offline_ || count<hostPitch_->voices)return available;
        if(!victim)return nullptr;
        // A burst may fill the spare as well. Retire the oldest hand-off,
        // never retarget a still audible plugin to the incoming pitch.
        if(!available && retiring){clear(*retiring);available=retiring;}
        if(!available)return nullptr;
        if(!victim->releasing)release(*victim);
        victim->id=0;
        victim->fade=fadeFrames_;
        ++stolen_;
        return available;
    }
    bool validTarget(double hz,double base) const {
        return hz>0 && hz<rate_*.5 && hz/base>=HostPitchDsp::minRatio && hz/base<=HostPitchDsp::maxRatio;
    }
    bool start(std::uint64_t id,double hz,double velocity,MidiControlAddress address,const NotePlaybackHistory &history){
        if(!id || address.channel>=16 || !(velocity>0 && velocity<=1) ||
           !(hz>0 && hz<rate_*.5) || find(id))return reject();
        const auto [raw,base]=HostPitchKey(hz,*hostPitch_);
        if(!validTarget(hz,base) || raw>=rate_*.5)return reject();
        auto *p=acquire();
        if(!p)return reject();
        // A simultaneous burst can steal an attack before its first frame.
        // No samples or phase history have entered the DSP in that case.
        if(p->dsp->sourceFrames())p->dsp->reset();
        // Local SDK IDs never alias an old voice, even when the host repeats
        // an event ID on a seek or a subsequent traversal of a loop.
        if(!++serial_)++serial_;
        p->dsp->setVoiceLane(serial_-1);
        auto sourceHistory=history;
        if(hostPitch_->mode==HostPitchMode::Resample && history.frequencySeconds>0){
            sourceHistory.seconds=history.frequencySeconds/base;
            sourceHistory.frequencySeconds=sourceHistory.seconds*raw;
        }
        const bool seek=history.seconds!=0 || history.frequencySeconds!=0 || history.sampleOffsetSeconds!=0;
        const bool ok=seek?p->source->seekNoteWithMidi(serial_,raw,velocity,sourceHistory,address):
                           p->source->noteOnWithMidi(serial_,raw,velocity,address);
        if(!ok)return reject();
        p->id=id;p->serial=serial_;p->channel=address.channel;p->down=true;
        p->releasing=p->captured=false;p->target=hz;p->base=base;
        p->level=float(velocity);p->tailAge=p->quiet=0;
        ++starts_;
        const unsigned n=unsigned(logicalVoices());
        if(n>peak_.load(std::memory_order_relaxed))peak_.store(n,std::memory_order_relaxed);
        return true;
    }
    bool renderPart(Part &p,unsigned frames){
        const double ratio=p.target/p.base;
        const int requested=p.dsp->begin(frames,ratio);
        if(requested<0)return fail();
        auto &s=*p.source;
        const double speed=hostPitch_->mode==HostPitchMode::Resample?ratio:1.;
        if(requested)applyDspMirrors(p);
        for(unsigned offset=0;offset<unsigned(requested);){
            const unsigned n=std::min(quantum,unsigned(requested)-offset);
            transport_.apply(s,offset/speed,speed,rate_);
            s.render(scratch_.data(),int(n));
            if(s.takeProcessingError())return fail();
            p.pending=false;
            for(unsigned b=0;b<mix_.size();++b){
                const float *src=scratch_.data();
                if(mix_.size()>1){
                    if(!s.copyOutputBus(b,port_.data(),int(n)))return fail();
                    src=port_.data();
                }
                p.dsp->input(b,offset,src,n);
            }
            offset+=n;
        }
        float peak=0;
        for(unsigned b=0;b<mix_.size();++b){
            p.dsp->output(b,scratch_.data());
            for(unsigned i=0;i<2*frames;++i){
                const float sample=scratch_[i];
                if(!std::isfinite(sample))return fail();
                peak=std::max(peak,std::abs(sample));
                const float gain=p.fade ? float(std::max(0,int(p.fade)-int(i/2)))/fadeFrames_ : 1.f;
                mix_[b][i]+=sample*gain;
            }
        }
        p.level=std::max(peak,p.level*float(std::exp(-double(frames)/(rate_*.025))));
        if(p.fade){
            if(p.fade<=frames)clear(p);
            else p.fade-=frames;
        }else if(p.releasing){
            p.tailAge+=frames;
            p.quiet=peak<1.e-6f?p.quiet+frames:0;
            // Preserve algorithm latency and native release. A missing tail
            // declaration alone never authorises immediately recycling a part.
            const bool known=tail_ && *tail_!=UINT32_MAX;
            const auto limit=latency_+(known ? std::ceil(*tail_/speed) : rate_);
            // A zero SDK tail is common on synths whose envelopes continue
            // after key-up. Never drop a still-audible release on that hint.
            if(p.tailAge>=limit && p.quiet>=rate_*(known?.015:.5))clear(p);
        }
        return true;
    }
public:
    HostPitchInstrument(double rate,HostPitchConfig config,HostPitchFactory create,const std::string &state,
                        const std::atomic<bool> *stop)
        :rate_(rate),fadeFrames_(unsigned(std::clamp(rate*.003,16.,512.))),factory_(std::move(create)) {
        if(!config.valid() || !(rate>=8000 && rate<=384000) || !factory_)
            throw std::runtime_error("Invalid host pitch preparation");
        hostPitch_=config;
        pitchAdjustment_=pluginPitchAdjustment(state);
        originalMpe_=pluginMpeOutputState(state);
        grow(config.voices+1,stop);
        prepareMirrors();
    }
    HostPitchStats pitchStats() const noexcept override {
        return {starts_.load(),stolen_.load(),rejected_.load(),faults_.load(),capacity_.load(),peak_.load()};
    }
    void collectVoices(HostPitchVoices &v) const noexcept {
        v.count=0;
        for(const auto &p:parts_)
            if(p.id && !p.releasing && v.count<v.held.size())v.held[v.count++]=p.id;
    }
    void preparePitchOffline(unsigned count) override {
        if(!offline_ || count>HostPitchConfig::maxOfflineVoices)
            throw std::runtime_error("Offline host pitch exceeds the independent voice limit");
        if(count>parts_.size())grow(count);
    }
    bool setProbeCentre(double cents) noexcept {
        if(!offline_ || !(std::abs(cents)<=100) ||
           std::ranges::any_of(parts_,[](const Part &p){return p.active();}))return false;
        hostPitch_->centre=cents;
        return true;
    }
    void setOfflineRender(bool value) override {
        if(offline_==value)return;
        for(auto &p:parts_)p.source->setOfflineRender(value);
        offline_=value;
        capacity_.store(offline_?unsigned(parts_.size()):hostPitch_->voices);
        nativeLatency_=primary().latencyFrames();
        tail_=primary().tailFrames();
        for(auto &p:parts_)prepareDsp(p);
    }
    bool noteOn(std::uint64_t id,double hz,double vel) override {return start(id,hz,vel,{0,origin_.value_or(0)},{});}
    bool noteOnMidiChannel(std::uint64_t id,double hz,double vel,unsigned ch) override {return start(id,hz,vel,{0,ch},{});}
    bool noteOnWithMidi(std::uint64_t id,double hz,double vel,MidiControlAddress a) override {return start(id,hz,vel,a,{});}
    bool seekNoteWithMidi(std::uint64_t id,double hz,double vel,const NotePlaybackHistory &h,MidiControlAddress a) override {return start(id,hz,vel,a,h);}
    void setPitch(std::uint64_t id,double hz) override {
        if(auto *p=find(id)){
            if(validTarget(hz,p->base))p->target=hz;
            else reject(); // Keep the last playable pitch live. Abort an incomplete export.
        }
    }
    void noteOff(std::uint64_t id) override {if(auto *p=find(id))keyUp(*p);}
    void releaseAllNotes(std::uint64_t through=UINT64_MAX) override {
        for(auto &p:parts_)if(p.id && p.id<=through && !p.releasing)release(p);
    }
    void silence() override {
        for(auto &p:parts_)clear(p);
        rendered_=0;damper_={};sostenuto_={};
    }
    bool restoreMidiNoteState(std::uint64_t id,bool released,bool captured) override {
        if(auto *p=find(id)){p->captured=captured;if(released)keyUp(*p);return true;}
        return false;
    }
    bool supportsLivePitch() const override {return true;}
    bool supportsMidiPitchRetarget() const override {return true;}
    PitchRetargetReadiness midiPitchRetargetReadiness(std::uint64_t id,double hz) const override {
        for(auto &p:parts_)if(p.id==id && id && !p.releasing)
            return validTarget(hz,p.base)?PitchRetargetReadiness::Ready:PitchRetargetReadiness::Unsupported;
        return PitchRetargetReadiness::Inactive;
    }
    std::size_t logicalVoices() const override {
        return std::count_if(parts_.begin(),parts_.end(),[](const Part &p){return p.id && !p.releasing;});
    }
    bool isNoteHeld(std::uint64_t id) const override {
        return id && std::ranges::any_of(parts_,[&](const Part &p){return p.id==id && !p.releasing;});
    }
    const char *pitchSupport() const override {return hostPitch_->description();}
    const char *processingErrorReason() const override {return "Host pitch could not render an independent voice";}
    std::uint32_t latencyFrames() const override {return latency_;}
    std::optional<std::uint32_t> tailFrames() const override {
        if(!tail_ || *tail_==UINT32_MAX)return tail_;
        const double factor=hostPitch_->mode==HostPitchMode::Resample?1/HostPitchDsp::minRatio:1;
        return std::uint32_t(std::min<double>(UINT32_MAX,*tail_*factor+latency_));
    }
    bool takeProcessingError() override {return error_.exchange(false);}
    void render(float *out,int frames) override {
        rendered_=0;
        if(frames<1)return;
        std::fill_n(out,frames*2,0.f);
        if(frames>int(quantum)){fail();return;}
        for(auto &bus:mix_)std::fill_n(bus.begin(),frames*2,0.f);
        const bool sync=syncPending_.exchange(false);
        snapshotDspMirrors();
        for(auto &p:parts_){
            if(p.active()){
                if(!renderPart(p,unsigned(frames)))return;
            }else if(p.pending || sync || (&p!=&parts_.front() && p.appliedRevision!=blockRevision_) ||
                     (&p==&parts_.front() && p.source->requiresIdleEventProcessing())){
                applyDspMirrors(p);
                // Flush pending edits/CC on idle parts too. Do not advance
                // their note clocks or leak residual audio into the mix.
                transport_.apply(*p.source,0,1.,rate_);
                p.source->render(scratch_.data(),frames);
                if(p.source->takeProcessingError()){fail();return;}
                p.pending=false;
            }
        }
        for(auto &bus:mix_)for(int i=0;i<frames*2;++i)out[i]+=bus[i];
        rendered_=unsigned(frames);
    }
    void stopProcessing() override {for(auto &p:parts_)p.source->stopProcessing();}
    void setPlaybackPreparation(bool flag,std::stop_token stop,bool replay) override {
        for(auto &p:parts_)p.source->setPlaybackPreparation(flag,stop,replay);
    }
    std::size_t outputBusCount() const override {return mix_.size();}
    std::vector<PluginOutputBus> outputBusInfo() const override {return primary().outputBusInfo();}
    bool copyOutputBus(std::size_t b,float *out,int n) const override {
        if(!out || b>=mix_.size() || n<=0 || unsigned(n)>rendered_)return false;
        std::copy_n(mix_[b].begin(),n*2,out);return true;
    }
    std::span<const PluginAudioConfiguration> audioConfigurations() const override {return primary().audioConfigurations();}
    std::optional<std::uint32_t> audioConfiguration() const override {return primary().audioConfiguration();}
    std::uint32_t missingOutputBusMask() const noexcept override {return primary().missingOutputBusMask();}
    std::uint32_t unassignedOutputBusMask() const noexcept override {return primary().unassignedOutputBusMask();}
    std::vector<PluginOutputBus> unassignedOutputBusInfo() const override {return primary().unassignedOutputBusInfo();}
    void setEventProjectFrame(std::int64_t frame) override {transport_.frame=frame;}
    void setTransportSamplePosition(std::optional<std::int64_t> v) override {transport_.position=v;}
    void setTransportLoopOffset(std::uint64_t v) override {transport_.loopOffset=v;}
    void setTempoIncrement(double v) override {transport_.increment=v;}
    void setTransport(double bpm,double beat,int n,int d,bool playing,bool loop,double a,double b) override {
        auto &t=transport_;
        t.bpm=bpm;t.beat=beat;t.numerator=n;t.denominator=d;t.playing=playing;t.loop=loop;t.loopStart=a;t.loopEnd=b;
    }
    void publishUiEventClock(std::int64_t frame,std::uint32_t n,double rate,std::uint64_t stamp) override {
        primary().publishUiEventClock(frame,n,rate,stamp);
    }
    std::int64_t uiEventFrameAt(std::uint64_t stamp) const override {return primary().uiEventFrameAt(stamp);}
    bool supportsPressure() const override {return primary().supportsPressure();}
    bool supportsBrightness() const override {return primary().supportsBrightness();}
    bool supportsNotePan() const override {return primary().supportsNotePan();}
    bool setPressure(std::uint64_t id,double v) override {auto *p=find(id);return !p || p->source->setPressure(p->serial,v);}
    bool setBrightness(std::uint64_t id,double v) override {auto *p=find(id);return !p || p->source->setBrightness(p->serial,v);}
    void setNoteVolume(std::uint64_t id,double v) override {if(auto *p=find(id))p->source->setNoteVolume(p->serial,v);}
    void setNotePan(std::uint64_t id,double v) override {if(auto *p=find(id))p->source->setNotePan(p->serial,v);}
    void setPlaybackExpression(std::uint64_t id,unsigned t,double v,std::int64_t frame) override {
        if(auto *p=find(id))p->source->setPlaybackExpression(p->serial,t,v,frame);
    }
    std::uint32_t midiNoteChannelMask() const override {
        const auto mask=primary().midiNoteChannelMask();
        return mask?mask:1u;
    }
    bool configureProjectMidiSource(unsigned ch,bool all) override {
        if(!each([&](IInstrument &s){return s.configureProjectMidiSource(ch,all);}))return false;
        origin_=ch;allDialects_=all;
        return true;
    }
    std::optional<MpeOutputConfig> mpeOutputConfiguration() const override {return originalMpe_;}
    bool supportsMidiController(unsigned cc) const override {return hostPitchGate(cc) || primary().supportsMidiController(cc);}
    void setMidiControlPreparation(bool v) override {for(auto &p:parts_)p.source->setMidiControlPreparation(v);}
    bool beginMidiControls(MidiControlAddress a) override {return each([&](auto &s){return s.beginMidiControls(a);});}
    bool canAcceptMidiContext(MidiControlAddress a) const override {return primary().canAcceptMidiContext(a);}
    void endMidiControls(MidiControlAddress a) override {for(auto &p:parts_)p.source->endMidiControls(a);}
    void clearMidiControls(bool v) override {
        damper_={};sostenuto_={};
        for(auto &p:parts_)p.source->clearMidiControls(v);
    }
    std::vector<std::uint8_t> midiControlState(MidiControlAddress a) const override {return primary().midiControlState(a);}
    bool restoreMidiControlState(MidiControlAddress a,std::span<const std::uint8_t> v) override {
        return send([&](auto &s){return s.restoreMidiControlState(a,v);});
    }
    std::optional<MidiParameterMap> midiParameterMap() const override {return primary().midiParameterMap();}
    bool supportsMidiParameter(std::uint32_t id) const override {return primary().supportsMidiParameter(id);}
    bool sendMidiParameterBatch(std::span<const MidiParameterValue> v) override {
        return send([&](auto &s){return s.sendMidiParameterBatch(v);});
    }
    template<class F> bool send(F f){
        const bool success=each(f);
        for(auto &p:parts_)p.pending=true;
        return success;
    }
    void gate(unsigned ch,unsigned cc,unsigned value){
        if(ch>=16)return;
        const bool down=value>=64;
        if(cc==64 || cc==121)damper_[ch]=cc==64 && down;
        const bool capture=cc==66 && down && !sostenuto_[ch];
        if(cc==66 || cc==121)sostenuto_[ch]=cc==66 && down;
        if(!hostPitchGate(cc))return;
        for(auto &p:parts_)if(p.active() && p.channel==ch){
            if(cc==120){clear(p);continue;}
            if(p.releasing)continue;
            if(capture && p.down)p.captured=true;
            if(!sostenuto_[ch])p.captured=false;
            if(cc==123 || !p.down)keyUp(p);
        }
    }
    bool controlChange(MidiControlAddress a,unsigned cc,unsigned value) override {
        if(a.channel>=16 || cc>=128 || value>=128)return false;
        if(hostPitchGate(cc) || !primary().supportsMidiController(cc))
            return sendMidiCC({a.channel,cc,value});
        if(!send([&](auto &s){return s.controlChange(a,cc,value);}))return false;
        gate(a.channel,cc,value);
        return true;
    }
    MidiCCCapabilities midiCCCapabilities() const override {
        auto caps=primary().midiCCCapabilities();
        for(unsigned ch=0;ch<16;++ch)for(unsigned cc:{64u,66u,120u,121u,123u})caps.enable(ch,cc);
        return caps;
    }
    bool sendMidiCC(MidiCCMessage message) override {return sendMidiCCBatch({&message,1});}
    bool sendMidiCCBatch(std::span<const MidiCCMessage> messages) override {
        if(messages.size()>maxMidiCCBatch)return false;
        std::array<MidiCCMessage,maxMidiCCBatch> forwarded;
        std::size_t count=0;
        const auto caps=primary().midiCCCapabilities();
        for(auto m:messages){
            if(!m.validForPlayback())return false;
            // Private copies never receive sustain or sostenuto. Translate
            // All Notes Off into key-ups here too, otherwise a plugin will
            // silence even the voices still owned by one of those pedals.
            if(m.controller==64 || m.controller==66 || m.controller==123)continue;
            if(caps.supports(m.channel,m.controller))forwarded[count++]=m;
            else if(m.controller!=120 && m.controller!=121)return false;
        }
        if(count && !send([&](auto &s){return s.sendMidiCCBatch({forwarded.data(),count});}))return false;
        for(auto m:messages)gate(m.channel,m.controller,m.value);
        return true;
    }
    bool takeMidiControlOrderRejection() noexcept override {return primary().takeMidiControlOrderRejection();}
    MidiProgramCapabilities midiProgramCapabilities() const override {return primary().midiProgramCapabilities();}
    bool sendMidiProgramBatch(std::span<const MidiProgramMessage> v) override {
        return send([&](auto &s){return s.sendMidiProgramBatch(v);});
    }
    bool midiSysExTransportSupported() const override {return primary().midiSysExTransportSupported();}
    bool sendMidiSysExBatch(std::span<const MidiSysExView> v) override {
        return send([&](auto &s){return s.sendMidiSysExBatch(v);});
    }
    // Only copy 0 owns the editor and publishes project changes. Automation
    // and user edits fan out, never a stream of pitch-correction parameters.
    std::vector<PluginParameter> parameters() override {return primary().parameters();}
    std::vector<PluginParameter> projectParameters() override {return primary().projectParameters();}
    std::vector<PluginParameter> parameterSnapshot() override {return primary().parameterSnapshot();}
    std::vector<std::uint32_t> playbackParameterIds() override {return primary().playbackParameterIds();}
    std::vector<PlaybackParameterValue> playbackParameterValues() override {return primary().playbackParameterValues();}
    std::vector<PluginParameter> displayParameters(bool processing,const KeepHiddenPluginParameter &keep) override {
        return primary().displayParameters(processing,keep);
    }
    bool takeParameterPresentationChange() override {return primary().takeParameterPresentationChange();}
    bool takeAudioPortNameChange() override {return primary().takeAudioPortNameChange();}
    bool supportsLiveParameter(std::uint32_t id) const override {return primary().supportsLiveParameter(id);}
    // Only the primary instance has editor metadata for a new, unsaved patch.
    // Do not send a wheel receipt to any of the private voices.
    void prepareAutomationParameter(std::uint32_t id) override {primary().prepareAutomationParameter(id);}
    bool isAutomationMirror(std::uint32_t id) const noexcept override {return primary().isAutomationMirror(id);}
    bool supportsParameterAutomation(std::uint32_t id) const override {return primary().supportsParameterAutomation(id);}
    bool parameterGestureActive(std::uint32_t id) const override {return primary().parameterGestureActive(id);}
    bool parameterLatched(std::uint32_t id,std::uint32_t guard) const override {return primary().parameterLatched(id,guard);}
    void setEditorReadGuard(std::uint32_t guard) noexcept override {for(auto &p:parts_)p.source->setEditorReadGuard(guard);}
    void bindEditorReadGuard(std::uint32_t *guard) noexcept override {for(auto &p:parts_)p.source->bindEditorReadGuard(guard);}
    bool finishPluginEditCapture() override {return primary().finishPluginEditCapture();}
    bool setManualAutomationParameter(std::uint32_t id,double value) override {
        if(isAutomationMirror(id))return std::isfinite(value);
        supersede(id);
        return send([&](auto &s){return s.setManualAutomationParameter(id,value);});
    }
    void setParameterTouchGuard(std::uint32_t guard) override {for(auto &p:parts_)p.source->setParameterTouchGuard(guard);}
    void setParameter(std::uint32_t id,double v) override {
        if(isAutomationMirror(id))return;
        supersede(id);
        for(auto &p:parts_)p.source->setParameter(id,v);
    }
    std::optional<double> applyProjectParameter(std::uint32_t id,double v) override {
        supersede(id);
        auto result=primary().applyProjectParameter(id,v);
        if(!result)return {};
        for(std::size_t i=1;i<parts_.size();++i){
            auto r=parts_[i].source->applyProjectParameter(id,*result);
            if(!r || std::abs(*r-*result)>1.e-5)return {};
        }
        return result;
    }
    void flushRestoredParameterEdits() override {for(auto &p:parts_)p.source->flushRestoredParameterEdits();}
    bool setLiveParameter(std::uint32_t id,double v) override {
        if(isAutomationMirror(id))return false;
        supersede(id);
        const bool ok=each([&](auto &s){return s.setLiveParameter(id,v);});
        syncPending_=true;
        return ok;
    }
    bool setAutomationParameter(std::uint32_t id,double v) override {
        if(isAutomationMirror(id))return std::isfinite(v);
        // The engine (or remote packet consumer) already checked this
        // take's mode. A Begin by itself does not suspend Latch or playback.
        supersede(id);
        return send([&](auto &s){return s.setAutomationParameter(id,v);});
    }
    std::vector<std::uint8_t> saveState() override {return primary().saveState();}
    void loadState(const std::vector<std::uint8_t> &v) override {
        discardPreviousPatchEdits();
        for(auto &p:parts_)p.source->loadState(v);
        prepareMirrors();
    }
    void loadStateWithAudioConfiguration(const std::vector<std::uint8_t> &v,std::uint32_t c) override {
        discardPreviousPatchEdits();
        for(auto &p:parts_)p.source->loadStateWithAudioConfiguration(v,c);
        prepareMirrors();
    }
    bool requiresIdleEventProcessing() const noexcept override {return syncPending_ || primary().requiresIdleEventProcessing();}
    PluginEditorOpenResult requestEditorOpen() noexcept override {return primary().requestEditorOpen();}
    PluginEditorOpenResult pollEditorOpen() noexcept override {return primary().pollEditorOpen();}
    void cancelEditorOpen() noexcept override {primary().cancelEditorOpen();}
    bool showEditor() override {return primary().showEditor();}
    bool editorVisible() const noexcept override {return primary().editorVisible();}
    void hideEditor() override {primary().hideEditor();}
    std::string_view editorOpenError() const noexcept override {return primary().editorOpenError();}
    void setEditorAppearance(const PluginEditorAppearance &a) noexcept override {primary().setEditorAppearance(a);}
    PluginPresetAction takePresetMenuRequest() noexcept override {return primary().takePresetMenuRequest();}
    void mainThreadTick() override {
        applyControllerMirrors();
        for(auto &p:parts_)p.source->mainThreadTick();
    }
    void deferEditorParameter(std::uint32_t id) override {primary().deferEditorParameter(id);}
    bool popPluginEdit(PluginEditEvent &event) override {
        if(!primary().popPluginEdit(event))return false;
        if(event.kind==PluginEditKind::Value && event.value>=0. && event.value<=1. && !isAutomationMirror(event.parameter)){
            if(auto *slot=mirror(event.parameter)){
                if(slot->controller){
                    slot->pending.store(event.value,std::memory_order_release);
                    pendingController_.store(true,std::memory_order_release);
                }else {
                    // The primary edit stream has one serialized consumer.
                    const auto next=mirrorRevision_.load(std::memory_order_relaxed)+1;
                    slot->revision.store(next,std::memory_order_relaxed);
                    slot->pending.store(event.value,std::memory_order_release);
                    mirrorRevision_.store(next,std::memory_order_release);
                    syncPending_=true;
                }
            }
        }
        return true;
    }
    bool takePluginEditOverflow() override {return primary().takePluginEditOverflow();}
    bool takeStateDirty() override {return primary().takeStateDirty();}
    bool takeRestartRequest() override {
        bool result=false;
        for(auto &p:parts_)result|=p.source->takeRestartRequest();
        return result;
    }
    bool processingSuspendedForRestart() const noexcept override {
        return std::ranges::any_of(parts_,[](auto &p){return p.source->processingSuspendedForRestart();});
    }
    bool restartInvalidatedEvents() const noexcept override {
        return std::ranges::any_of(parts_,[](auto &p){return p.source->restartInvalidatedEvents();});
    }
    bool refreshStoppedMetadata(bool keep) override {
        for(auto &p:parts_)if(p.source->processingSuspendedForRestart() && !p.source->refreshStoppedMetadata(keep))return false;
        if(primary().outputBusCount()!=mix_.size())return false;
        prepareMirrors();
        nativeLatency_=primary().latencyFrames();tail_=primary().tailFrames();
        for(auto &p:parts_)prepareDsp(p);
        return true;
    }
};
} // namespace

void collectHostPitchVoices(const IInstrument &s,HostPitchVoices &v) noexcept {
    if(const auto *pool=dynamic_cast<const HostPitchInstrument *>(&s))pool->collectVoices(v);
    else v.count=0;
}

bool setOfflineHostPitchCentre(IInstrument &plugin,double cents) noexcept {
    auto *pool=dynamic_cast<HostPitchInstrument *>(&plugin);
    return pool && pool->setProbeCentre(cents);
}

std::unique_ptr<IInstrument> makeHostPitchInstrument(double rate,const HostPitchConfig &config,
        HostPitchFactory create,const std::string &originalState,const std::atomic<bool> *stop){
    return makeNativeReceiver<HostPitchInstrument>(rate,config,std::move(create),originalState,stop);
}
} // namespace cw
