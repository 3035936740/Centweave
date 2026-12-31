#include "core/MidiSysExProject.h"
#include "core/ChannelSolo.h"
#include "core/ClipSourceWindow.h"
#include "engine/Sf2PreparedRestore.h"
#include "engine/Sf2PreparedChord.h"
#include "engine/Sf2RestorePreparation.h"
#include "core/NotePitchCurve.h"
#include "plugins/RemoteInstrument.h"
#include "plugins/DirectPluginThread.h"
#include "plugins/PluginLoadBatch.h"
#include "plugins/MainThreadTasks.h"
// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "engine/AudioEngine.h"
#include "engine/DirectSourceRender.h"
#include "engine/MasterInsertSchedule.h"
#include "engine/PatternSourceSlot.h"
#include <ranges>
#include "mixer/LatencyLayout.h"
#include "mixer/PluginBypass.h"
#include "engine/MidiPlayback.h"
#include "engine/PlaybackNotePatch.h"
#include "engine/PlaybackSweep.h"
#include "engine/PlaybackNoteDispatch.h"
#include "engine/PianoPitchReserve.h"
#include "engine/SamplerTempoPreparation.h"
#ifdef CW_TEMPO_STAGE_TRACE
#include "engine/TempoStageTrace.h"
#endif
#include "engine/PlaybackCurves.h"
#include "engine/MidiGateTimeline.h"
#include "engine/MidiProgramTimeline.h"
#include "engine/PluginProgramSchedule.h"
#include "engine/CompiledPluginSysEx.h"
#include "engine/PluginProgramDispatch.h"
#include "engine/EngineProgramSources.h"
#include "engine/ProgramClipReplayPlan.h"
#include "engine/PluginProgramPosition.h"
#include "instruments/BuiltinFactory.h"
#include "core/EffectAutomationTarget.h"
#include <chrono>
#include <exception>
#include "core/PluginAutomationTarget.h"
#include "core/PedalAutomation.h"
#include "core/Paths.h"
#include "instruments/rastertone/RasterInstrument.h"
#include "instruments/sampler/SamplerInstrument.h"
#include "instruments/sampler/SamplerTempo.h"
#include "instruments/sf2/Sf2Instrument.h"
#include "plugins/PluginHost.h"
#include "plugins/PluginAutomationOrigin.h"
#include "plugins/HostPitch.h"
#include "plugins/PluginStopPolicy.h"
#include "plugins/PluginRenderPipeline.h"
#include "plugins/MidiParameterState.h"
#include "plugins/PluginInputContinuation.h"
#include "plugins/OutputRouting.h"
#include <algorithm>
#include <bit>
#include <cctype>
#include <cfenv>
#include <map>
#include <tuple>
#include <array>
#include <limits>
#include <sndfile.h>
#include <unordered_map>
#include <unordered_set>
#include <thread>
#include <set>
namespace cw {
static bool adoptionFollowsClock(const PlaybackPlanUpdate::AdoptionTime &time,
                                 std::uint64_t epoch,std::uint64_t iteration,std::uint64_t frame) noexcept {
    const auto &anchor=time.anchor;
    if(iteration==anchor.transportIteration)
        return epoch==anchor.epoch && frame>=anchor.frame;
    if(!time.restartTransportFrame || !anchor.loop || anchor.loopEnd<=anchor.loopStart ||
       iteration<anchor.transportIteration || epoch<anchor.epoch)return false;
    const auto span=anchor.loopEnd-anchor.loopStart;
    const auto advanced=iteration-anchor.transportIteration;
    // Only an ordinary wrap advances both of these fields. Seek and
    // structural discontinuities invalidate the prepared PCM.
    return advanced%span==0 && epoch-anchor.epoch==advanced/span && frame>=anchor.loopStart;
}
static bool samePrimedSourceClock(const PlaybackPlanUpdate::AdoptionTime &time,
                                  const PlaybackCursorSnapshot &current) noexcept {
    const auto &anchor=time.anchor;
    return current.mode==PlaybackCursorMode::Playing &&
        current.generation==anchor.generation && current.planRevision==anchor.planRevision &&
        current.sampleRate==anchor.sampleRate && current.loop==anchor.loop &&
        current.loopStart==anchor.loopStart && current.loopEnd==anchor.loopEnd &&
        adoptionFollowsClock(time,current.epoch,current.transportIteration,current.frame);
}
// A prepared SDK output can follow the channel's mixer assignment or use an explicit destination.
static constexpr int followChannelMixer=-2;
static std::optional<PlaybackPlanUpdate::LiveProgramRouting> prepareLiveProgramRouting(
    std::span<const PluginOutputBus> playback,std::span<const PluginOutputBus> audition,
    const Channel &track,std::uint64_t epoch){
    PlaybackPlanUpdate::LiveProgramRouting result;
    result.epoch=epoch;
    result.outputOrder.fill(missingPluginPort);
    result.auditionRoutes.fill(-1);
    if(!mapPluginPortOrder(playback,audition,result.outputOrder,true))return {};
    for(std::size_t port=0;port<audition.size();++port)
        if(std::find(result.outputOrder.begin(),result.outputOrder.end(),port)==result.outputOrder.end())
            result.auditionOnlyOutputs|=std::uint32_t(1)<<port;
    if(!result.auditionOnlyOutputs)return result;

    // Auxiliaries missing from the new arrangement receiver may still have
    // active audition audio. Resolve their saved destinations in bank order.
    if(track.pluginOutputRoutes.empty())result.auditionRoutes.fill(followChannelMixer);
    else if(!track.vst3OutputIdentities.empty()){
        const auto routes=resolveVst3OutputRoutes(track,audition);
        std::copy(routes.begin(),routes.end(),result.auditionRoutes.begin());
    }else if(!track.pluginOutputIds.empty()){
        if(track.pluginOutputIds.size()!=track.pluginOutputRoutes.size())return {};
        for(std::size_t port=0;port<audition.size();++port){
            const auto id=std::find(track.pluginOutputIds.begin(),track.pluginOutputIds.end(),audition[port].id);
            if(audition[port].stableId && id!=track.pluginOutputIds.end())
                result.auditionRoutes[port]=track.pluginOutputRoutes[std::size_t(id-track.pluginOutputIds.begin())];
        }
    }else return {};
    return result;
}
static constexpr unsigned restartSourceFadeFrames=64;
static bool effectParameterNeedsDry(const PluginParameter &parameter) noexcept {
    return parameter.name=="Oversampling" || parameter.name=="OS Quality";
}
// A short switch can start and end inside the lookahead. Sampling just
// its final value misses both edges, so the bypass is still wet at the
// write and the plugin never receives the new quality. This is only for
// latency-changing controls, never for ordinary automation.
static bool latencySwitchIn(const CompiledAutomation &curve,double start,double end,double current) noexcept {
    const auto &points=curve.points;
    if(start>=end || points.size()<2 || points.back().frame<=start)return false;
    auto next=std::ranges::upper_bound(points,start,{},&CompiledAutomation::Point::frame);
    if(next==points.begin())++next;
    while(next!=points.end() && next->frame<=end){
        const auto &prev=*std::prev(next);
        const auto tick=std::ceil(next->frame);
        const bool held=prev.shape==AutomationShape::Hold || (prev.shape==AutomationShape::Inherit && curve.step);
        // A recorded punch also has guard points immediately before/after it.
        if((held || tick-std::ceil(prev.frame)<=1.) && curve.valueAt(tick,0)!=current)return true;
        // Coincident knots are one control event. Bound the walk by the
        // lookahead in frames even for a very dense imported curve.
        ++next;
        if(next!=points.end() && next->frame<=tick)
            next=std::upper_bound(next,points.end(),tick,[](double t,const auto &point){return t<point.frame;});
    }
    return false;
}
static std::uint64_t finiteTail(const IInstrument *source){
    const auto frames=source?source->tailFrames():std::nullopt;
    return frames && *frames!=UINT32_MAX?*frames:0;
}
void InitialGraphPlugin::stageControls(IInstrument *receiver,bool effect) {
#ifdef _WIN64
    if(!receiver)return;
    if(auto *owner=dynamic_cast<DirectPluginOwner *>(receiver)){
        // A priority synchronous delete may run before queued metadata.
        // Both run on the same SDK thread, so no delete can interrupt this read.
        controls=owner->controlThread().submit([receiver,effect,life=owner->lifetime()]{
            ControlSnapshot result;
            if(life.expired() || receiver->processingSuspendedForRestart())return result;
            if(effect){
                result.parameters=receiver->parameterSnapshot();
                for(const auto &parameter:result.parameters)
                    if(effectParameterNeedsDry(parameter) && receiver->supportsParameterAutomation(parameter.id))
                        receiver->deferEditorParameter(parameter.id);
            }
            result.tail=finiteTail(receiver);
            if(!receiver->processingSuspendedForRestart())result.receiver=receiver;
            return result;
        });
    }
#else
    (void)receiver;(void)effect;
#endif
}
bool InitialGraphPlugin::controlsReady() const {
    return !controls.valid() || controls.wait_for(std::chrono::seconds(0))==std::future_status::ready;
}
struct AudioEngine::PreparedEffectBypasses {
    MasterInsertSchedule masterSchedule;
    bool wholeBlockMix=false;
    // Direct sources can expose several stereo pairs. Size the temporary
    // storage with the graph on the control thread, never during a split.
    std::array<std::vector<std::array<float,512>>,32> pairedOutputs;
    // Time spent upstream in host buffers, not in the musical signal.
    std::array<std::array<std::uint32_t,8>,33> bridgeLead{};
    std::vector<std::uint32_t> leadBoundaries;
    std::uint64_t postrollStart=0;
    // Control owner only. Serial slots on parallel strips feed the master.
    std::array<std::array<std::uint64_t,8>,33> tails{};
    std::uint64_t totalTail=0;
    void refreshTail(){
        std::uint64_t master=0,longest=0;
        for(std::size_t bus=0;bus<tails.size();++bus){
            std::uint64_t chain=0;
            for(auto frames:tails[bus])chain+=frames;
            if(bus==0)master=chain;
            else longest=std::max(longest,chain);
        }
        totalTail=master+longest;
    }
    std::array<std::array<PluginBypass,8>,33> slots;
    std::array<std::array<std::uint64_t,8>,33> automationDryUntil{};
};
struct AudioEngine::EffectReplacement {
    std::size_t bus,slot;
    PluginSlot descriptor;
    std::unique_ptr<IInstrument> plugin;
    std::vector<PreparedAuxInput> routes;
    std::unique_ptr<PreparedAuxiliaryInputs> auxiliary;
    LatencyDelay wetPadding;
    bool inputsChanged=false;
    std::uint32_t budget=0,shift=0,donorPadding=0,totalGrowth=0;
    std::size_t lastAffected=SIZE_MAX,donor=SIZE_MAX;
    std::vector<std::uint64_t> automationFrames;
    std::array<std::uint32_t,33> busPadding{};
    std::uint64_t retargetedBuses=0;
    std::uint64_t confirmedControlEdit=0;
    std::shared_ptr<const PlaybackBindings> bindings;
};
struct AudioEngine::ProgramOriginReplacement {
    std::size_t channel=0;
    std::unique_ptr<IInstrument> instrument;
    std::shared_ptr<PreparedProgramPosition> mirror;
    std::string state;
    PreparedProgramOrigin playback;
    std::vector<std::uint64_t> automationFrames;
    std::shared_ptr<const PlaybackBindings> growthBindings;
    std::uint32_t growth=0;
    bool adopted=false;
};
struct AudioEngine::SourceHistoryGrowth {
    struct Line { LatencyDelay *active; LatencyDelay standby; };
    std::vector<Line> lines;
    std::array<std::array<LatencyDelay *,32>,32> sources{};
    std::array<LatencyDelay *,32> audition{};
    LatencyDelay *input=nullptr;
    PrimaryLatencyHistory storage;
    std::size_t restartChannel=SIZE_MAX;
    bool adopted=false;
};
struct AudioEngine::RestartStandby {
    PluginWorkerAudioClient::Standby worker;
    PluginRenderStandby render;
    explicit RestartStandby(const std::filesystem::path &executable,bool waitUntilReady):worker(executable,waitUntilReady){}
    static std::unique_ptr<RestartStandby> open(const std::filesystem::path &executable,bool waitUntilReady=false) {
        try{return std::make_unique<RestartStandby>(executable,waitUntilReady);}
        catch(const std::exception &){return {};} // A cold restart remains available.
    }
};
struct AudioEngine::DirectVst3Shadow {
    std::unique_ptr<OrdinaryVst3RestartOpening> opening;
    const IInstrument *origin=nullptr;
    std::uint64_t planRevision=0,generation=0,readRevision=0,editRevision=0;
    std::uint64_t loopToken=0;
    std::uint64_t through=0,verifyFrom=0;
    std::uint32_t referenceLatency=0,boundLatency=0,historyFrames=0;
    bool rebindAllowed=false;
    unsigned matchedAudibleFrames=0;
    bool valid=true;
    std::optional<std::uint64_t> sampleFrame(std::uint64_t frame) const noexcept {
        // Equal musical time in two native outputs with different latency.
        if(frame>UINT64_MAX-referenceLatency || frame+referenceLatency<boundLatency)return {};
        return frame+referenceLatency-boundLatency;
    }
    void invalidate() noexcept {
        valid=false;
        opening->abandon();
    }
};
struct AudioEngine::RestartSourceCandidate {
    IInstrument *origin=nullptr;
    bool latencyNotification=false;
    Channel requested;
    std::string state;
    std::shared_ptr<PreparedPluginSource> source;
    std::unique_ptr<RestartStandby> standby;
    std::optional<std::uint32_t> loadingLatency;
    std::chrono::steady_clock::time_point loadStarted{};
    std::uint32_t preloadConsidered=0;
    SourceRestartTiming timing;
};
std::unique_ptr<AudioEngine::RestartStandby> AudioEngine::takeRestartStandby(){
    collectRestartStandby();
    auto standby=std::move(restartStandby_);
    // With only one reserve, a second restart can arrive before a refill
    // launched at publication has finished. Overlap the empty process launch
    // with this plugin's initialization and the handoff. Do not expand the
    // pool or compete with an already primed multi-source restart.
    if(standby && !reserveSecondRestartWorker_)replenishRestartStandby();
    return standby;
}

void AudioEngine::collectRestartStandby(){
    using namespace std::chrono_literals;
    if(!restartStandby_)restartStandby_=std::move(spareRestartStandby_);
    const auto surgeSlot=std::ranges::find_if(surgeRestartStandbys_,[](const auto &slot){return !slot;});
    const bool canPrimeSurge=restartStandbyPrimeTarget_>2 && surgeSlot!=surgeRestartStandbys_.end();
    if((!spareRestartStandby_ || canPrimeSurge) && restartStandbyBuild_.valid() &&
       restartStandbyBuild_.wait_for(0s)==std::future_status::ready){
        auto built=restartStandbyBuild_.get();
        if(!built){
            restartStandbyPrimeTarget_=0;
            if(restartStandby_ && !spareRestartStandby_)reserveSecondRestartWorker_=false;
        }else if(!restartStandby_)restartStandby_=std::move(built);
        else if(!spareRestartStandby_)spareRestartStandby_=std::move(built);
        else *surgeSlot=std::move(built);
    }
    // Consume the empty workers reserved while the device was stopped
    // before starting a new process during a multi-track recovery.
    for(auto &reserve:surgeRestartStandbys_)if(reserve && !spareRestartStandby_){
        if(!restartStandby_)restartStandby_=std::move(reserve);
        else spareRestartStandby_=std::move(reserve);
    }
}
void AudioEngine::replenishRestartStandby(bool includeSpare){
    collectRestartStandby();
    if(!restartStandby_)restartStandby_=std::move(spareRestartStandby_);
    const auto available=std::size_t(bool(restartStandby_))+std::size_t(bool(spareRestartStandby_))+
        std::ranges::count_if(surgeRestartStandbys_,[](const auto &slot){return bool(slot);});
    if(available>=restartStandbyPrimeTarget_)restartStandbyPrimeTarget_=0;
    if(offline_ || sourceWorkerExecutable_.empty() || restartStandbyBuild_.valid() ||
       (!restartStandbyPrimeTarget_ && restartStandby_ &&
        (!includeSpare || !reserveSecondRestartWorker_ || spareRestartStandby_)))return;
    try{
        // Only create the empty worker and its buffers here. The control
        // owner still loads the plugin. A busy refill never holds up a restart.
        restartStandbyBuild_=std::async(std::launch::async,[executable=sourceWorkerExecutable_]{
            return RestartStandby::open(executable,true);
        });
        restartStandbyDeadline_=std::chrono::steady_clock::now()+std::chrono::milliseconds(40);
    }catch(const std::exception &){
        restartStandbyPrimeTarget_=0; // A cold restart remains available.
    }
}

AudioEngine::AudioEngine()=default;
static void updateHeldPitch(PlaybackEvent &held,const PlaybackEvent &pitch){
    held.hz=pitch.hz;held.hasPitchHistory=pitch.hasPitchHistory;
    held.pitchOriginFrame=pitch.pitchOriginFrame;held.pitchAnchorFrame=pitch.pitchAnchorFrame;held.frequencySeconds=pitch.frequencySeconds;
}

static void chaseNoteEvent(std::unordered_map<std::uint64_t,PlaybackEvent> &held,const PlaybackEvent &e){
    if(e.expression || e.pitch){
        const auto it=held.find(e.id);
        if(it==held.end())return;
        auto &voice=it->second;
        if(e.expression==1){voice.pressure=e.expressionValue;voice.pressureFrame=e.expressionFrame;}
        else if(e.expression==2){voice.brightness=e.expressionValue;voice.brightnessFrame=e.expressionFrame;}
        else if(e.expression==3)voice.volume=e.expressionValue;
        else if(e.pitch)updateHeldPitch(voice,e);
    }else if(e.on)held[e.id]=e;
    else held.erase(e.id);
}

static void setLoopFrames(RenderPlan &p,const Document &d,double rate){
    const auto frame=[&](Beat beat){return std::uint64_t(std::llround(p.tempo.secondsAt(beat.value())*rate));};
    p.explicitLoopRange=d.loopRange;
    p.loopStart=d.loopRange?frame(d.loopStart):0;
    // Even a musical range that rounds to one sample must advance the clock.
    p.loopEnd=d.loopRange?std::max(p.loopStart+1,frame(d.loopEnd)):p.length;
}

// A loop chases events strictly before its start. Events on that sample
// are dispatched normally on each pass, after the held voices are restored.
static void indexLoopNotes(RenderPlan &plan,const PlaybackCancellation &cancel){
    plan.loopEvent=std::ranges::lower_bound(plan.events,plan.loopStart,{},&PlaybackEvent::frame)-plan.events.begin();
    std::unordered_map<std::uint64_t,PlaybackEvent> held;
    std::size_t checked=0;
    plan.events.chasePrefix(plan.loopEvent,[&](const PlaybackEvent &e){
        if(!(checked++%256))cancel.check();
        chaseNoteEvent(held,e);
    });
    plan.loopHeld.clear();
    for(const auto &[id,e]:held)plan.loopHeld.push_back(e);
    std::ranges::sort(plan.loopHeld,{},&PlaybackEvent::id);
}
static void finishNotePatch(const PlaybackNotePatch &patch,const RenderPlan &prior,RenderPlan &next,
                            const Document &document,double rate,const PlaybackCancellation &cancel={}){
    patch.splice(prior,next,rate,cancel);
    indexLoopNotes(next,cancel);
    PlaybackNotePatch::remember(next,document,rate);
}

// A local 32-frame control tick belongs to a single processor. Link its
// lanes in document order at compile time, without sorting the vectors
// used by bindings, read masks, program replay and the transition path.
struct RenderPlan::MixerLanes {
    template<std::size_t Destinations> struct Index {
        std::array<std::size_t,Destinations> first;
        std::vector<std::size_t> next;
        Index(const auto &curves,auto destination):next(curves.size()){
            first.fill(curves.size());
            for(auto i=curves.size();i>0;--i){
                const auto target=destination(curves[i-1]);
                next[i-1]=std::exchange(first.at(target),i-1);
            }
        }
    };
    Index<33> eq,builtin;
    // One shared chain preserves the dispatch order across instruments.
    static constexpr std::size_t sourceGroup=33*8;
    Index<sourceGroup+1> plugins;
    std::uint64_t eqBuses=0,builtinBuses=0;
    explicit MixerLanes(const RenderPlan &p)
        :eq(p.eqAutomation,[](const auto &a){return a.target.bus;}),
         builtin(p.builtinEffectAutomation,[](const auto &a){return a.target.bus;}),
         plugins(p.pluginAutomation,[](const auto &a){return a.isEffect()?a.bus*8+a.slot:sourceGroup;}){
        for(const auto &a:p.eqAutomation)eqBuses|=std::uint64_t{1}<<a.target.bus;
        for(const auto &a:p.builtinEffectAutomation)builtinBuses|=std::uint64_t{1}<<a.target.bus;
    }
};
// Non-real-time: musical curve positions stay unchanged; only scheduling boundaries include PDC.
static void rebuildPluginAutomationFrames(RenderPlan &plan){
    plan.pluginAutomationFrames.clear();
    for(const auto &lane:plan.pluginAutomation)for(const auto &point:lane.curve.points)
        plan.pluginAutomationFrames.push_back(std::uint64_t(std::ceil(point.frame))+lane.latencyOffset);
    for(const auto &lane:plan.eqAutomation)for(const auto &point:lane.curve.points)
        plan.pluginAutomationFrames.push_back(std::uint64_t(std::ceil(point.frame))+lane.latencyOffset);
    for(const auto &lane:plan.builtinEffectAutomation)for(const auto &point:lane.curve.points)
        plan.pluginAutomationFrames.push_back(std::uint64_t(std::ceil(point.frame))+lane.latencyOffset);
    std::sort(plan.pluginAutomationFrames.begin(),plan.pluginAutomationFrames.end());
    plan.pluginAutomationFrames.erase(std::unique(plan.pluginAutomationFrames.begin(),plan.pluginAutomationFrames.end()),plan.pluginAutomationFrames.end());
}
static void addSourceLatencyToAutomation(RenderPlan &plan,std::uint32_t growth)noexcept{
    for(auto &curve:plan.pluginAutomation)if(curve.isEffect())curve.latencyOffset+=growth;
    for(auto &curve:plan.eqAutomation)curve.latencyOffset+=growth;
    for(auto &curve:plan.builtinEffectAutomation)curve.latencyOffset+=growth;
}
static std::shared_ptr<const PlaybackBindings> sourceLatencyBindings(const PlaybackBindings &current,std::uint32_t growth){
    auto bindings=std::make_shared<PlaybackBindings>(current);
    for(auto &entry:bindings->plugins)if(entry.bus!=SIZE_MAX)entry.latency+=growth;
    for(auto &entry:bindings->availableEffects)entry.latency+=growth;
    for(auto &entry:bindings->eq)entry.latency+=growth;
    for(auto &latency:bindings->builtinEffectLatency)latency+=growth;
    return bindings;
}
// Block boundaries are shared by all lanes. A knot on another bus may
// split a block, but only this lane's own knots advance its control grid.
double CompiledAutomation::controlFrameAt(std::uint64_t frame,std::uint32_t latency) const noexcept {
    if(frame<=latency)return 0.;
    const auto input=frame-latency;
    if(input%32==0)return double(input);
    const auto next=std::ranges::upper_bound(points,double(input),{},&Point::frame);
    const auto grid=double(input-input%32);
    return next==points.begin()?grid:std::max(grid,std::ceil(std::prev(next)->frame));
}
namespace {
// One segment, one common latency for all parallel mixer strips. At each
// offset every strip selects the same (possibly outgoing) tempo map. Cache
// only that exact beat, never a linear interpolation across a tempo change.
struct StripBeats {
    std::array<double,256> beats;
    std::array<std::uint64_t,4> present{};
    double at(const CompiledAutomation &curve, double frame, unsigned i) noexcept {
        auto &word = present[i / 64];
        const auto bit = std::uint64_t{1} << (i % 64);
        if (!(word & bit)) {
            beats[i] = curve.musicalTempo->beatAt((frame-curve.musicalFrameOffset)/curve.musicalSampleRate);
            word |= bit;
        }
        return beats[i];
    }
};

// Keep the index local to this pass. A seek, a repeated output port or a
// tempo handover may change both the frame and the lane under the cursor.
struct AutomationCursor {
    std::size_t upper = 0;
    double read(const CompiledAutomation &curve, double frame, double fallback,
                StripBeats *clock = nullptr, unsigned i = 0) noexcept {
        const auto &points = curve.points;
        if (points.empty()) return fallback;
        if (frame <= points.front().frame) return points.front().value;
        if (frame >= points.back().frame) return points.back().value;
        if (!upper || upper >= points.size() || !(points[upper-1].frame <= frame && frame < points[upper].frame)) {
            const auto next = std::ranges::upper_bound(points,frame,{},&CompiledAutomation::Point::frame);
            if (next == points.end()) return points.back().value;
            upper = std::size_t(next - points.begin());
        }
        const auto &previous = points[upper-1];
        const auto &next = points[upper];
        const auto shape = previous.shape == AutomationShape::Inherit
            ? (curve.step ? AutomationShape::Hold : AutomationShape::Linear) : previous.shape;
        if (shape == AutomationShape::Hold) return previous.value;
        double fraction;
        if (curve.musicalSampleRate > 0 && next.beat > previous.beat) {
            const auto beat = clock ? clock->at(curve,frame,i)
                : curve.musicalTempo->beatAt((frame-curve.musicalFrameOffset)/curve.musicalSampleRate);
            fraction = automationBeatFraction(shape,beat,previous.beat,next.beat,
                                              previous.section ? &curve.sections[previous.section-1] : nullptr);
        } else {
            fraction = (frame - previous.frame) / (next.frame - previous.frame);
        }
        if (previous.section) return curve.sections[previous.section-1].valueAt(shape,fraction);
        return std::lerp(previous.value, next.value, automationShapeFraction(shape,fraction));
    }
};
struct GainCursor {
    AutomationCursor cursor;
    double lastDb = std::numeric_limits<double>::infinity();
    float gain = 0;
    float read(const CompiledAutomation &curve, double frame, StripBeats *clock = nullptr, unsigned i = 0) noexcept {
        const double db = cursor.read(curve,frame,0,clock,i);
        if (db != lastDb) {
            lastDb = db;
            gain = float(std::pow(10.,db/20));
        }
        return gain;
    }
};
}
double CompiledAutomation::valueAt(double frame, double fallback) const noexcept {
    return AutomationCursor{}.read(*this,frame,fallback);
}
// Many instruments return only a mixed stereo bus. Compile the common note
// controls on the score clock so seek, bridge latency and WAV export agree.
// At overlaps share the mean setting. Hold the last value through the release.
static void compilePluginNoteMix(RenderPlan &plan,const Document &doc,std::uint32_t mask,const PlaybackCancellation &cancel){
    if(!mask)return;
    struct Level { double volume=1.,pan=0.; };
    struct Chord {
        std::unordered_map<std::uint64_t,Level> held;
        double volume=0.,pan=0.;
    };
    std::array<Chord,32> chords;
    // CLAP note dialect support doesn't guarantee the synth handles pan.
    // Use bus balance unless overlapping voices need independent positions.
    for(std::size_t i=0;i<doc.channels.size();++i)
        if((mask&(1u<<i)) && doc.channels[i].kind=="clap")plan.sharedNotePanMask|=1u<<i;
    auto write=[](CompiledAutomation &curve,double frame,double value,double initial){
        if(curve.points.empty()){
            if(value==initial)return;
            curve.step=true;
            if(frame>0)curve.points.push_back({0,initial});
        }else if(curve.points.back().value==value)return;
        curve.points.push_back({frame,value});
    };
    for(std::size_t i=0;i<plan.events.size();){
        const auto frame=plan.events[i].frame;
        std::uint32_t changed=0;
        do{
            const auto &event=plan.events[i++];
            if(!(mask&(1u<<event.channel)) || event.pitch || (event.expression && event.expression!=3))continue;
            cancel.check();
            auto &chord=chords[event.channel];
            if(event.expression==3){
                auto it=chord.held.find(event.id);
                if(it==chord.held.end())continue;
                chord.volume+=event.expressionValue-it->second.volume;
                it->second.volume=event.expressionValue;
            }else if(event.on){
                if(!chord.held.empty() && event.pan!=chord.held.begin()->second.pan)
                    plan.sharedNotePanMask&=~(1u<<event.channel);
                chord.held.emplace(event.id,Level{1.,event.pan});
                chord.volume+=1.;
                chord.pan+=event.pan;
            }else if(auto it=chord.held.find(event.id);it!=chord.held.end()){
                chord.volume-=it->second.volume;
                chord.pan-=it->second.pan;
                chord.held.erase(it);
                if(chord.held.empty())chord.volume=chord.pan=0.;
            }
            changed|=1u<<event.channel;
        }while(i<plan.events.size() && plan.events[i].frame==frame);
        for(std::size_t ch=0;changed;++ch,changed>>=1){
            const auto &chord=chords[ch];
            if(!(changed&1u) || chord.held.empty())continue;
            const auto count=double(chord.held.size());
            write(plan.automation[ch][3],double(frame),std::clamp(chord.volume/count,0.,1.),1.);
            write(plan.automation[ch][4],double(frame),std::clamp(chord.pan/count,-1.,1.),0.);
        }
    }
    // Avoid sending a second balance or gain to the instrument.
    if(plan.sharedNotePanMask)
        for(auto &event:plan.events.edit())
            if(plan.sharedNotePanMask&(1u<<event.channel))event.pan=0.;
    std::erase_if(plan.events.edit(),[mask](const PlaybackEvent &e){return e.expression==3 && (mask&(1u<<e.channel));});
}
static RenderPlan compilePlaybackImpl(const Document &d,double sr,const PlaybackCancellation &cancel,const std::set<std::string> &independent,std::shared_ptr<const CompiledPluginSysEx> sysEx={},PlaybackNotePatch *patch=nullptr) {
    cancel.check();validate(d);cancel.check();
    std::uint32_t pluginNoteMix=0;
    if (!std::isfinite(sr) || sr < 8000 || sr > 384000)
        throw std::invalid_argument("Invalid sample rate");
    if (d.channels.size() > 32)
        throw std::runtime_error("Playback supports at most 32 instrument channels");
    RenderPlan p;
    p.pluginSysEx=std::move(sysEx);
    p.gain = d.masterGain;
    p.bpm = d.bpm;
    p.tempo = TempoMap(d);
    for (auto &marker : d.markers)
        if (marker.type == "meter" && marker.arrangementGlobal())
            p.meters.push_back(marker);
    std::stable_sort(p.meters.begin(), p.meters.end(),
                     [](const auto &a, const auto &b) { return a.at.value() < b.at.value(); });
    bool solo = std::any_of(d.channels.begin(), d.channels.end(), [](auto &c) { return c.solo; });
    for (auto &c : d.channels)
        p.channels.emplace_back(channelMutedByMix(c.muted, c.solo, solo) ? 0 : c.gain, c.pan);
    auto frame = [&](double beat) {
        return static_cast<std::uint64_t>(std::llround(p.tempo.secondsAt(beat) * sr));
    };
    const auto automationFrame=[&](double beat){
        const auto sample=p.tempo.secondsAt(beat)*sr;
        const auto integer=std::round(sample);
        // An exact sample can straddle ceil() after beat/tempo conversion.
        // Keep actual fractional points for interpolation and scheduling.
        const auto tolerance=8*std::numeric_limits<double>::epsilon()*std::max(1.,std::abs(sample));
        return std::abs(sample-integer)<=tolerance?integer:sample;
    };
    const auto tempoPoints = playbackTempoPoints(d);
    if (!tempoPoints.empty()) {
        std::vector<double> changeBeats;
        p.tempo.appendChangeBeats(changeBeats);
        for (const double beat : changeBeats)
            if (beat != 0 || tempoPoints.front().at.value() == 0) p.tempoFrames.push_back(frame(beat));
    }
    p.tempoFrames.erase(std::unique(p.tempoFrames.begin(),p.tempoFrames.end()),p.tempoFrames.end());
    const bool curvedTempo=std::ranges::any_of(tempoPoints,[](const auto &point){return tempoPointShape(point)!=AutomationShape::Hold;});
    const auto *referenceCurve = referenceAutomation(d);
    std::shared_ptr<const TempoMap> musicalTempo;
    for (auto &lane : d.automation) {
        cancel.check();
        if (&lane == referenceCurve) continue;
        if (!lane.enabled || lane.outsideArrangement)
            continue;
        if(pedalAutomationTarget(lane.parameter)) {
            if(!lane.points.empty())p.length=std::max(p.length,frame(lane.points.back().at.value()));
            continue;
        }
        auto channel = std::find_if(d.channels.begin(), d.channels.end(),
                                    [&](auto &c) { return c.id == lane.channelId; }) -
                       d.channels.begin();
        CompiledAutomation *target=nullptr;
        if(const auto eq=eqAutomationTarget(lane.parameter)){
            p.eqAutomation.push_back({*eq,{}});target=&p.eqAutomation.back().curve;
        } else if (const auto builtin = builtinEffectTarget(lane.parameter)) {
            if(lane.points.empty())continue;
            p.builtinEffectAutomation.push_back({*builtin,{}});
            target=&p.builtinEffectAutomation.back().curve;
        } else if (const auto fader = mixerFaderTarget(lane.parameter)) {
            target = &p.mixerAutomation[fader->bus][fader->pan ? 1 : 0];
        }else if(auto param=pluginAutomationId(lane.parameter)){
            if(const auto effect=effectLocation(d,lane.channelId)){
                if(lane.points.empty())continue;
                p.pluginAutomation.push_back({SIZE_MAX,*param,{},effect->bus,effect->slot});
            }
            else p.pluginAutomation.push_back({std::size_t(channel),*param,{}});
            target=&p.pluginAutomation.back().curve;
        } else target=lane.channelId.empty() ? &p.masterAutomation : &p.automation[channel][lane.parameter == "pan" ? 1 : 0];
        auto &curve=*target;
        curve.step = lane.step;
        const bool shaped = std::ranges::any_of(lane.points, [](const auto &point) { return point.shape != AutomationShape::Inherit; });
        if (shaped || (!lane.step && curvedTempo)) {
            if(!musicalTempo)musicalTempo=std::make_shared<const TempoMap>(p.tempo);
            curve.musicalSampleRate=sr;
            curve.musicalTempo=musicalTempo;
        }
        for (std::size_t i = 0; i < lane.points.size(); ++i) {
            auto &point = lane.points[i];
            if (i && !lane.step && !shaped) {
                auto &previous = lane.points[i - 1];
                for (const auto &change : tempoPoints)
                    if (change.at.value() > previous.at.value() &&
                        change.at.value() < point.at.value()) {
                        double fraction = (change.at.value() - previous.at.value()) /
                                          (point.at.value() - previous.at.value());
                        curve.points.push_back(
                            {automationFrame(change.at.value()),
                             previous.value + fraction * (point.value - previous.value),change.at.value()});
                    }
            }
            curve.points.push_back({automationFrame(point.at.value()),point.value,point.at.value(),point.shape});
            if(i+1<lane.points.size())if(const auto *section=point.sectionTo(lane.points[i+1])){
                curve.sections.push_back(*section);
                curve.points.back().section=std::uint32_t(curve.sections.size());
            }
            p.length = std::max(p.length, frame(point.at.value()));
        }
    }
    // Keep the linear scan for sparse plans and instrument-only automation.
    if(p.pluginAutomation.size()+p.eqAutomation.size()+p.builtinEffectAutomation.size()>=6 &&
       (!p.eqAutomation.empty() || !p.builtinEffectAutomation.empty() ||
        std::ranges::any_of(p.pluginAutomation,&RenderPlan::PluginCurve::isEffect)))
        p.mixerLanes=std::make_shared<const RenderPlan::MixerLanes>(p);
    rebuildPluginAutomationFrames(p);
    std::unordered_set<std::uint64_t> runtimeIds;
    auto runtimeId=[&](const Clip &clip,const ClipNote &occurrence){
        const auto id=midiRuntimeId(clip,occurrence);
        if(!runtimeIds.insert(id).second)throw std::runtime_error("Runtime note identity collision");
        return id;
    };
    auto programChannels=pluginProgramChannels(d,cancel);programChannels.insert(independent.begin(),independent.end());
    // Fixed-pitch allocation is specific to native VST3 pitch wheel leases.
    // Avoid inspecting a large plugin state for every note in the score.
    std::array<bool,32> nativeVst3{};
    for(std::size_t i=0;i<d.channels.size();++i)
        nativeVst3[i]=d.channels[i].kind=="vst3" && !hasHostPitch(d.channels[i].pluginState);
    const auto pitchBudget=playbackPitchBudget(sr);
    std::uint64_t pitchHistoryWork=0;
    std::size_t pitchCount=0;
    const bool deferSweep=!patch && referenceCurve && referenceCurve->points.size()>1 &&
        !p.pluginSysEx && independent.empty() && programChannels.empty() && PlaybackNotePatch::simple(d) &&
        frame(referenceCurve->points.back().at.value())>=65536;
    std::vector<SweepVoice> sweep;
    for (auto &clip : d.clips) {
        cancel.check();
        p.length = std::max(p.length, frame(clip.start.value() + clip.length.value()));
        if (clip.muted)
            continue;
        for (auto &pattern : d.patterns)
            if (pattern.id == clip.patternId){
                std::set<std::pair<std::string,unsigned>> controlled;
                const auto sourceWindow=clipSourceWindow(clip);
                for(const auto &event:pattern.midiControls)
                    if(clip.includesChannel(event.channelId) && !event.consumed && beatDifferenceLess(beatDifference(event.at,clip.sourceOffset),sourceWindow))
                        controlled.emplace(clip.channelId.empty()?event.channelId:clip.channelId,event.midiChannel);
                for(const auto &event:pattern.masterExpression)if(clip.includesChannel(event.channelId))controlled.emplace(clip.channelId.empty()?event.channelId:clip.channelId,event.midiChannel);
                const MidiProgramTimeline programTimeline(d,pattern,clip);
                const MasterPitchTimeline masterTimeline(pattern,clip);
                std::array<std::uint64_t,32> firstOnset;
                firstOnset.fill(UINT64_MAX);
                for (auto &occurrence : midiClipNotes(clip, pattern,cancel)) {
                    cancel.check();
                    auto &n = *occurrence.note;
                    const auto id=runtimeId(clip,occurrence);
                    auto start = frame(clip.start.value() + occurrence.start);
                    auto end = frame(clip.start.value() + occurrence.end);
                    if (end <= start)
                        continue;
                    auto channel =
                        std::find_if(d.channels.begin(), d.channels.end(),
                                     [&](auto &c) {
                                         return c.id == (clip.channelId.empty() ? n.channelId
                                                                                : clip.channelId);
                                     }) -
                        d.channels.begin();
                    firstOnset[channel]=std::min(firstOnset[channel],start);
                    if(patch && patch->retain(id,runtimeIds.size()))continue;
                    const auto originBeat=clip.start.value()+occurrence.start-occurrence.elapsed;
                    // Fixed-Hz Pattern notes use their stored pitch as the base for A4 automation.
                    // Audio clips retain their source pitch unless their note follows project tuning.
                    const auto *noteReferenceCurve = (clip.audioSource || pattern.audioClip) &&
                        n.pitch.binding == PitchBinding::AbsoluteHz ? nullptr : referenceCurve;
                    auto history = deferSweep ? CompiledPitchHistory{} : compilePitchHistory(n, p.tempo, d.referenceHz, sr, originBeat, start, end,
                        occurrence.elapsed, pitchHistoryWork, cancel,
                        masterTimeline.at(d.channels[channel].id, n.midiChannel), noteReferenceCurve);
                    PlaybackEvent onset{start,id,0,n.velocity,true,std::size_t(channel),false,
                        p.tempo.secondsAt(clip.start.value()+occurrence.start)-p.tempo.secondsAt(originBeat)};
                    onset.pan = n.pan;
                    onset.sampleOffsetSeconds=d.channels[channel].kind=="sampler"?n.sampleOffsetSeconds:0;
                    // A mapped VST3 controller may be added while this note sounds.
                    // Keep its clip ownership stable even before the first CC exists.
                    onset.midi={(d.channels[channel].kind=="vst3" || controlled.contains({d.channels[channel].id,n.midiChannel}) ||
                        programChannels.contains(d.channels[channel].id))?midiClipContext(clip.id,occurrence.repeatIndex):UINT64_MAX,n.midiChannel};
                    onset.mpeMember=n.mpeMember;
                    onset.fixedPitch=nativeVst3[channel] && !n.midiChannel &&
                        !n.mpeMember && !occurrence.elapsed && history.points.size()==1;
                    onset.midiReleased=occurrence.midiReleased;onset.midiSostenuto=occurrence.midiSostenuto;
                    onset.midiProgram=programTimeline.at(d.channels[channel].id,n);
                    if(programChannels.contains(d.channels[channel].id)){
                        const auto masters=masterTimeline.at(d.channels[channel].id,n.midiChannel);
                        if(!masters.empty()){
                            const auto next=std::upper_bound(masters.begin(),masters.end(),start,[&](auto at,const auto *e){return at<frame(originBeat+e->at.value()-n.start.value());});
                            onset.inputMasterCents=next==masters.begin()?0:(*(next-1))->cents;
                        }
                        const auto *program=programTimeline.eventAt(d.channels[channel].id,n);
                        onset.pluginProgramReceiver=pluginProgramReceiverKey(d.channels[channel].id,onset.midi,program?std::string_view(program->id):std::string_view{});
                    }
                    // A cropped wire onset needs the original capture anchor
                    // to compare it with same-beat pre-trim Program changes.
                    if(n.midiOrder && n.midiOrderAt==n.start &&
                       (occurrence.elapsed==0 || (p.pluginSysEx && p.pluginSysEx->wireExport)) &&
                       !pattern.midiCaptureId.empty() && n.midiCaptureId==pattern.midiCaptureId)onset.captureOrder=n.midiOrder;
                    onset.playback={midiClipContext(clip.id,occurrence.repeatIndex),0,history.origin,n.start.value(),true};
                    const auto onsetIndex=std::uint32_t(p.events.size());
                    if(!deferSweep)history.assign(onset,sr);
                    const auto hz=onset.hz;p.events.push_back(onset);
                    PlaybackEvent off{end,id,hz,n.velocity,false,std::size_t(channel)};off.sampleOffsetSeconds=onset.sampleOffsetSeconds;off.pluginProgramReceiver=onset.pluginProgramReceiver;if(off.pluginProgramReceiver)off.midi=onset.midi;
                    if(!deferSweep)history.assign(off,sr);
                    const auto period=clip.repeat?clip.loopLength.value():clip.length.value();
                    const auto originalEnd=double(occurrence.repeatIndex)*period+(n.start.value()-clip.sourceOffset.value()+n.duration.value());
                    if(n.midiOffOrder && n.midiCaptureId==pattern.midiCaptureId && !pattern.midiCaptureId.empty() &&
                       midiNoteEndAnchorMatches(n,n.midiOffOrderAt) && occurrence.end==originalEnd && end==frame(clip.start.value()+originalEnd)){
                        off.captureOrder=n.midiOffOrder;off.playback.sourceBeat=n.midiOffOrderAt.value();
                    }else if(p.pluginSysEx){
                        // Preserve a musical position even without a capture
                        // anchor. A clipped release belongs to the source seam.
                        if(occurrence.end==originalEnd){
                            off.playback.sourceBeat=n.start.value()+n.duration.value();
                            try{off.playback.sourceBeat=combineBeat(n.start,n.duration,1).value();}
                            catch(const std::invalid_argument &){ /* A derived beat may exceed the document's fraction limits. */ }
                        }else{
                            off.playback.sourceBeat=clip.sourceOffset.value()+(occurrence.end-double(occurrence.repeatIndex)*period);
                            if(const auto boundary=exactClipSourceEnd(clip,occurrence.repeatIndex))
                                off.playback.sourceBeat=boundary->value();
                        }
                    }
                    p.events.push_back(off);
                    appendNoteExpressions(p.events.edit(),n.pressureCurve,1,0,onset,end,p.tempo,sr,clip.start.value()+occurrence.start,occurrence.elapsed,cancel);
                    appendNoteExpressions(p.events.edit(),n.brightnessCurve,2,64./127,onset,end,p.tempo,sr,clip.start.value()+occurrence.start,occurrence.elapsed,cancel);
                    const auto &track=d.channels[channel];
                    const double noteGain=track.kind=="sampler" && !clip.audioSource && !pattern.audioClip?
                        Note::velocityPlaybackGain:1.;
                    if(isPluginKind(track.kind) && (n.pan!=0. || !n.volumeCurve.empty()))pluginNoteMix|=1u<<channel;
                    if(isBuiltinInstrument(track) || isPluginKind(track.kind))
                        appendNoteExpressions(p.events.edit(),n.volumeCurve,3,1.,onset,end,p.tempo,sr,clip.start.value()+occurrence.start,occurrence.elapsed,cancel,0,false,noteGain);
                    if(deferSweep){
                        sweep.push_back({&n,noteReferenceCurve,originBeat,occurrence.elapsed,onsetIndex,p.events.size(),{}});
                    }else if(history.points.size()>1 && history.points.back().frame>std::int64_t(start)){
                        auto &voice=sweep.emplace_back(SweepVoice{&n,noteReferenceCurve,originBeat,occurrence.elapsed,
                                                                  onsetIndex,p.events.size(),std::move(history)});
                        voice.trim(onset,end,track);
                        pitchCount+=voice.emitted();
                    }
                    if (p.events.size() >= playbackEventLimit || p.events.size()+pitchCount >= pitchBudget)
                        throw std::runtime_error("Playback event limit exceeded");
                }
                for(std::size_t i=0;i<d.channels.size();++i)
                    if(firstOnset[i]!=UINT64_MAX)p.rowStarts[i].emplace_back(firstOnset[i],clip.row);
            }
    }
    if(deferSweep){
        compileSweepVoices(sweep,p,d,sr,cancel);
        for(const auto &job:sweep)pitchCount+=job.emitted();
        if(p.events.size()+pitchCount>=pitchBudget)
            throw std::runtime_error("Playback event limit exceeded");
    }
    for(auto &rows:p.rowStarts){
        std::ranges::sort(rows);
        const auto redundant=std::ranges::unique(rows,{},&RenderPlan::RowStart::second);
        rows.erase(redundant.begin(),redundant.end());
    }

    if (!p.length)
        p.length = frame(8);
    std::uint64_t comparisons=0;
    const auto priority=[](const PlaybackEvent &e){return e.expression?3:e.pitch?2:e.on?1:0;};
    if(!pitchCount){
        std::stable_sort(p.events.edit().begin(), p.events.edit().end(), [&](const auto &a,const auto &b) {
            if(!(++comparisons%4096))cancel.check();
            return a.frame<b.frame || (a.frame==b.frame && priority(a)<priority(b));
        });
    }else{
        const auto count=p.events.size()+pitchCount;
        const bool paged=!patch && referenceCurve && count>=8192 && !p.pluginSysEx &&
            (deferSweep || PlaybackNotePatch::simple(d));
        mergePitchEvents(p.events,sweep,count,paged,cancel);
    }
    setLoopFrames(p,d,sr);
    compileMidiPlayback(d,p,sr,cancel,programChannels);
    // A restored pre-trim note was already down before the window. A CC120 at
    // that window's first sample must clear it, while a fresh same-frame onset
    // follows the controller and remains playable.
    std::set<std::tuple<std::uint64_t,std::size_t,std::uint64_t,unsigned>> kills;
    for(const auto &e:p.midiEvents)if(e.kind==0 && e.messageKind==MidiControlKind::Controller && e.controller==120)kills.emplace(e.frame,e.channel,e.address.context,e.address.channel);
    if(!kills.empty()){
        std::unordered_set<std::uint64_t> omitted;
        for(const auto &e:p.events){
            cancel.check();
            // A note can predate the trim even if both times round to one sample.
            if(e.on && !e.pitch && !e.expression && e.elapsedSeconds>0 &&
               kills.contains({e.frame,e.channel,e.midi.context,e.midi.channel}))omitted.insert(e.id);
        }
        std::erase_if(p.events.edit(),[&](const auto &e){return omitted.contains(e.id);});
    }

    compilePluginNoteMix(p,d,pluginNoteMix,cancel);
    if(!patch)indexLoopNotes(p,cancel);
    if(!p.pluginSysEx || !p.pluginSysEx->wireExport)compilePluginProgramSchedule(d,p,cancel,programChannels);
    PlaybackNotePatch::remember(p,d,sr);
    cancel.check();return p;
}
RenderPlan compilePlayback(const Document &d,double sr,const PlaybackCancellation &cancel){
    cancel.check();
    if(auto projected=projectClipPlayback(d))return compilePlayback(*projected,sr,cancel);
    return hasScheduledSysEx(d)?compilePluginSysExPlayback(d,sr,{},cancel):compilePlaybackImpl(d,sr,cancel,{});
}
RenderPlan compileMidiWirePlayback(const Document &d,double sr,const PlaybackCancellation &cancel){
    if(auto projected=projectClipPlayback(d))return compileMidiWirePlayback(*projected,sr,cancel);
    for(const auto &p:d.patterns)if(!p.pluginInputStates.empty())throw std::runtime_error("MIDI wire playback cannot preserve native plugin initial history");
    cancel.check();auto data=std::make_shared<CompiledPluginSysEx>();data->wireExport=true;data->wireSampleRate=sr;
    data->timeline=compileSysExTimeline(d,sr,[&]{cancel.check();});
    data->document=std::make_shared<const Document>(d);std::set<std::string> channels;
    for(const auto &c:d.channels)channels.insert(c.id);
    for(const auto &ctx:data->timeline.contexts){cancel.check();
        const auto c=std::find_if(d.channels.begin(),d.channels.end(),[&](const auto &v){return v.id==ctx.channelId;});
        if(c==d.channels.end())throw std::runtime_error("MIDI export context channel missing");
        data->bindings.push_back({std::size_t(c-d.channels.begin()),midiClipContext(ctx.clipId,ctx.cycle)});
    }
    auto p=compilePlaybackImpl(d,sr,cancel,channels,std::move(data));
    const bool solo=std::any_of(d.channels.begin(),d.channels.end(),[](const auto &c){return c.solo;});
    auto muted=[&](const auto &e){const auto &channel=d.channels[e.channel];return channelMutedByMix(channel.muted,channel.solo,solo);};
    std::erase_if(p.events.edit(),muted);std::erase_if(p.midiEvents,muted);
    if(p.events.size()+p.midiEvents.size()>3000000)throw std::runtime_error("MIDI export schedule capacity exceeded");
    for(std::size_t i=0;i<p.midiEvents.size();++i){cancel.check();p.pluginDispatch.push_back({p.midiEvents[i].frame,i,true});}
    for(std::size_t i=0;i<p.events.size();++i){cancel.check();p.pluginDispatch.push_back({p.events[i].frame,i});}
    appendPluginSysExDispatch(p,cancel);
    std::stable_sort(p.pluginDispatch.begin(),p.pluginDispatch.end(),[](const auto &a,const auto &b){return a.frame<b.frame;});
    orderPluginSysExDispatch(p,cancel);return p;
}
RenderPlan compilePluginSysExPlayback(const Document &d,double sr,const std::set<std::string> &independent,const PlaybackCancellation &cancel){
    if(auto projected=projectClipPlayback(d))return compilePluginSysExPlayback(*projected,sr,independent,cancel);
    cancel.check();auto data=std::make_shared<CompiledPluginSysEx>();
    data->timeline=compileSysExTimeline(d,sr,[&]{cancel.check();});
    auto channels=independent;
    for(const auto &id:independent){const auto c=std::find_if(d.channels.begin(),d.channels.end(),[&](const auto &v){return v.id==id;});
        if(c==d.channels.end() || (!isPluginKind(c->kind)))throw std::runtime_error("Invalid independent plugin replay channel");}
    if(data->timeline.contexts.empty())return compilePlaybackImpl(d,sr,cancel,channels);
    for(const auto &ctx:data->timeline.contexts){
        cancel.check();const auto c=std::find_if(d.channels.begin(),d.channels.end(),[&](const auto &c){return c.id==ctx.channelId;});
        if(c==d.channels.end() || (!isPluginKind(c->kind)))throw std::runtime_error("Instrument does not support project SysEx playback");
        channels.insert(c->id);data->bindings.push_back({std::size_t(c-d.channels.begin()),midiClipContext(ctx.clipId,ctx.cycle)});
    }
    data->document=std::make_shared<const Document>(d);
    auto plan=compilePlaybackImpl(d,sr,cancel,channels,std::move(data));
    validateMappedSysExOrder(d,plan,cancel);return plan;
}
RenderPlan compilePluginReplay(const Document &d,double sr,const std::set<std::string> &independent,const PlaybackCancellation &cancel){
    if(auto projected=projectClipPlayback(d))return compilePluginReplay(*projected,sr,independent,cancel);
    for(const auto &id:independent){cancel.check();const auto c=std::find_if(d.channels.begin(),d.channels.end(),[&](const auto &c){return c.id==id;});
        if(c==d.channels.end() || (!isPluginKind(c->kind)))throw std::runtime_error("Invalid independent plugin replay channel");}
    return hasScheduledSysEx(d)?compilePluginSysExPlayback(d,sr,independent,cancel):compilePlaybackImpl(d,sr,cancel,independent);
}
AudioEngine::~AudioEngine() {
    ++renderEpoch_;publishRenderCursor(0,false);
    clearPlanUpdates();
}
void AudioEngine::stopProcessing() {
    if(directVst3ShadowEnabled_)for(auto &shadow:directVst3Shadows_)if(shadow)shadow->invalidate();
    reclaimSourceHistoryGrowth(true);
    if(livePrograms_)livePrograms_->stopProcessing();
    ++renderEpoch_;publishRenderCursor(0,false);
    for(auto &plugin:audioSources())plugin->stopProcessing();
    if(programSources_)programSources_->stopProcessing();
    finishProgramOriginReplacement(true);
    if(sourceTransition_)for(auto &source:sourceTransition_->sources)if(source.previous && !source.previousQuiesced)source.previous->stopProcessing();
    for(std::size_t bus=0;bus<audioEffects_.size();++bus)
        for(std::size_t slot=0;slot<8;++slot)
            if(auto *plugin=audioEffects_[bus][slot];plugin && !effectQuiesced(bus,slot))plugin->stopProcessing();
}
PlaybackPlanUpdate::~PlaybackPlanUpdate(){if(loopPublication)loopPublication->reject();if(programLoop)programLoop->reject();}
std::uint32_t AudioEngine::programSourceMask()const noexcept{return programSources_?programSources_->mask():0;}
bool AudioEngine::supportsPluginLoopPublication(std::size_t channel)const noexcept{return programSources_ && channel<preparedChannels_.size() && (isPluginKind(preparedChannels_[channel].kind));}
void AudioEngine::adoptPlaybackPlan(PlanUpdate &update,std::optional<PlanCursors> replayCursors) noexcept {
    if(update.sf2Restore && update.sf2Restore->state()==Sf2PreparedRestore::State::Complete){
        // Imported tails have new native instances. Publish their current
        // identities before another edit can prepare donors in the same pass.
        const auto generation=playbackGeneration_.load(std::memory_order_relaxed);
        for(auto pending=update.sf2Restore->appliedHistoricalTails_;pending;pending&=pending-1){
            const auto channel=std::countr_zero(pending);
            publishSf2TailSnapshot(channel,*static_cast<Sf2Instrument *>(audioInstruments_[channel]),generation);
        }
    }
    const bool recorded=recordSf2LoopPlanChange(update,replayCursors);
    if(activePlanHasCompletedSf2Loop_ || recorded)
        update.retiredSf2LoopPlanRevision=playbackPlanRevision_;
    activePlanHasCompletedSf2Loop_=false;
    if(update.retimedClick){
        // The clock history still describes the outgoing score until renderSegment.
        if(update.retimeAtPlayhead && latency_==masterLimiterLatency_)
            update.retimedClick->continuePulse(clickTrack_,automationClock_.delayed(renderedFrames_,0).frame,position_);
        if(update.loopBoundary || update.retimeAtPlayhead)std::swap(clickTrack_,*update.retimedClick);
        else clickTrack_.retime(*update.retimedClick);
    }
    // Bindings and lane-indexed Read state must become visible in the same
    // callback. Retain the old arrays until the control owner reclaims them.
    if(update.replacementBindings){
        pluginAutomationReads_.swap(update.replacementAutomationReads);
        update.automationBindingsAdopted=true;
    }
    std::swap(plan_,update.plan);
    ++playbackPlanRevision_;
    // A source-only latency restart keeps the score, including the old PCM
    // needed while a cold replacement fills its latency.
    if(update.preserveDirectShadows)for(std::size_t track=0;track<directVst3Shadows_.size();++track){
        auto &shadow=directVst3Shadows_[track];
        const bool replaced=update.sourceMask&(std::uint32_t(1)<<track);
        if(!shadow || shadow->planRevision+1!=playbackPlanRevision_)continue;
        const bool carry=shadow->rebindAllowed && replaced &&
            std::ranges::any_of(update.sources,[track](const auto &source){
                return source.channel==track && source.directShadowBinding.has_value();
            });
        if(!replaced || !update.primedSourceRestart || carry)
            shadow->planRevision=playbackPlanRevision_;
    }
}
void AudioEngine::applyPlaybackRoutes(PlanUpdate &update) noexcept {
    std::uint32_t routingFades=0;
    const auto growth=update.sourceLatencyGrowth;
    // The render owner has already retargeted source delays for this update.
    const auto handoffLatency=automationLatency_;
    for(auto &routes:update.outputRoutes){
        auto &current=audioRoutes_[routes.channel];
        // Keep queued audio on the old destinations until the audible
        // splice. If the whole graph moves, all changed routes wait together.
        const bool replaced=update.programSourceReplacementMask&(std::uint32_t(1)<<routes.channel);
        const auto delay=replaced || growth?handoffLatency:0;
        for(std::size_t port=0;port<routes.resolved.size();++port){
            const int previous=port<current.size()?current[port]:-1;
            if(previous!=routes.resolved[port]){
                outputRouteFades_[routes.channel][port]={previous,64,delay};
                routingFades|=std::uint32_t(1)<<routes.channel;
            }
        }
        for(std::size_t i=0;i<routes.additionalDelays.size();++i){
            const auto port=current.size()+i;
            std::swap(sourceDelays_[routes.channel][port],routes.additionalDelays[i]);
            // This slot may have carried another physical port
            // before a source replacement. Only new ports start cold.
            sourceRestartFades_[routes.channel].last[port]={};
        }
        audioAdditionalOutputPorts_[routes.channel].swap(routes.audioAdditionalPorts);
        current.swap(routes.resolved);
    }
    const auto auxiliaryWait=update.programSourceReplacementMask || growth?handoffLatency:0;
    for(const auto &patch:update.auxiliarySources)for(const auto &target:patch.targets){
        auto &routes=auxiliaryInputs_->routes[patch.bus][patch.slot];
        auto found=std::find_if(routes.begin(),routes.end(),[&](const auto &route){return route.input==target.input;});
        if(found->source!=target.source){
            found->previousSource=found->source;
            found->source=target.source;
            // These histories are tapped after source compensation. Prior
            // inserts add their existing relative delay at the effect input.
            found->waitRemaining=auxiliaryWait+found->delay.delayFrames();
            found->fadeRemaining=64;
            ++auxiliaryRouteFadeCount_;
        }
    }
    if(!update.auxiliarySources.empty())update.auxiliaryAdopted=true;
    if(auxiliaryRouteFadeCount_)auxiliaryRouteFading_.store(true,std::memory_order_release);
    if(!update.outputRoutes.empty())update.routesAdopted=true;
    if(routingFades)outputRouteFadeMask_.fetch_or(routingFades,std::memory_order_release);
}
void AudioEngine::retireRestartWorker(std::unique_ptr<IInstrument> &source) noexcept {
    if(!source || offline_ || sourceWorkerExecutable_.empty() || source->requiresIdleEventProcessing())return;
    for(auto &retirement:retiringRestartWorkers_){
        if(retirement.valid() && retirement.wait_for(std::chrono::seconds(0))!=std::future_status::ready)continue;
        // The bridge and editable state are already detached. A slow worker
        // exit must not postpone publishing the next source handoff.
        try{retirement=std::async(std::launch::async,[old=std::move(source)]() mutable {old.reset();});}
        catch(...){ /* If launching fails, the captured worker is destroyed here. */ }
        return;
    }
}

std::size_t AudioEngine::nativeRestartRetirementDepth() const noexcept {
    return std::size_t(std::ranges::count_if(deferredNativeRestartRetirements_,[](const auto &held){return bool(held);}));
}
bool AudioEngine::nativeRestartRetirementHasRoom() const noexcept {
    // Only one transaction may publish. Keep slots for its entire cohort.
    return nativeRestartRetirementCapacity()-nativeRestartRetirementDepth()>=maxSourceRestartCohort;
}

bool AudioEngine::waitingForNativeRestartRetirement(std::size_t channel) const noexcept {
    return !offline_ && sourceWorkerExecutable_.empty() && channel<preparedChannels_.size() &&
        preparedChannels_[channel].kind=="vst3" && !hasPreparedProgramSource(channel) &&
        !nativeRestartRetirementHasRoom();
}

// Control owner only, after the callback has relinquished this schedule.
// A long reference curve can leave hundreds of MB of pages and per-voice
// pitch values to free. Transfer only those value arrays, never a plugin,
// instrument, editor, or live plan. Bound cleanup to one job per engine.
void AudioEngine::retirePitchEvents(RenderPlan &old,std::vector<PlanUpdate::Delta> *changes) noexcept {
    if(offline_ || !old.events.paged() || old.events.size()<32768 ||
       (retiringPitchEvents_.valid() &&
        retiringPitchEvents_.wait_for(std::chrono::seconds(0))!=std::future_status::ready))return;
    old.noteSnapshot.reset(); // Keep the pages alive via old.events until handoff.
    std::vector<PlanUpdate::Delta> deltas;
    if(changes)deltas.swap(*changes);
    try{
        retiringPitchEvents_=std::async(std::launch::async,
            [events=std::move(old.events),deltas=std::move(deltas)]() mutable {
                // Free on the worker even if its future retains the callable.
                events=PlaybackEvents{};
                std::vector<PlanUpdate::Delta>{}.swap(deltas);
            });
    }catch(...){ /* The control thread reclaims the arrays on launch failure. */ }
}
void AudioEngine::reclaimPlaybackUpdate(PlanUpdate *update,bool duringPlayback) noexcept {
    if(!update)return;
    if(update->retiredSf2LoopPlanRevision)try{
        // The outgoing plan is now exclusively control-owned. Preserve only
        // the timeline data the SF2 replay uses and move its vectors.
        auto sources=std::make_shared<const std::vector<Channel>>(preparedChannels_);
        std::shared_ptr<const std::vector<Sf2LoopHistory::PitchRetarget>> pitch;
        if(update->sf2LoopPitchCount)
            pitch=std::make_shared<const std::vector<Sf2LoopHistory::PitchRetarget>>(
                update->sf2LoopPitchRetargets.begin(),update->sf2LoopPitchRetargets.begin()+update->sf2LoopPitchCount);
        std::shared_ptr<const Sf2LoopDirectEdits> direct;
        if(update->sf2LoopDirectEdits && !update->sf2LoopDirectEdits->empty()){
            update->sf2LoopDirectEdits->retainState();
            direct=std::move(update->sf2LoopDirectEdits);
        }
        auto replay=std::make_shared<RenderPlan>();
        replay->channels=std::move(update->plan.channels);
        replay->events=std::move(update->plan.events);
        replay->midiEvents=std::move(update->plan.midiEvents);
        replay->midiInitial=std::move(update->plan.midiInitial);
        replay->loopMidi=std::move(update->plan.loopMidi);
        replay->loopHeld=std::move(update->plan.loopHeld);
        replay->loopStart=update->plan.loopStart;
        replay->loopEnd=update->plan.loopEnd;
        auto &slot=retiredSf2LoopPlans_[nextRetiredSf2LoopPlan_++%retiredSf2LoopPlans_.size()];
        slot={update->retiredSf2LoopPlanRevision,std::move(replay),std::move(sources),std::move(pitch),std::move(direct)};
    }catch(const std::bad_alloc &){
        // Playback is already adopted. Missing replay data makes that pass
        // ineligible for restoration without affecting the running plan.
    }
    if(update->programNotes)update->programNotes->reject();
    if(update->sf2Restore && update->sf2Restore->state()==Sf2PreparedRestore::State::Queued)update->sf2Restore->reject(Sf2PreparedRestore::Error::Clock);
    if(update->replacementBindings){
        if(update->automationBindingsAdopted)playbackBindings_=update->replacementBindings;
        automationBindingTransition_.store(false,std::memory_order_release);
    }
    if(update->midiAdopted)setPlaybackMidi(update->replacementMidi);
    if(update->routesAdopted)for(auto &routes:update->outputRoutes){
        if(!update->sourcesAdopted || !(update->sourceMask&(std::uint32_t(1)<<routes.channel))){
            preparedChannels_[routes.channel].pluginOutputRoutes.swap(routes.document);
            preparedChannels_[routes.channel].pluginOutputIds.swap(routes.documentIds);
            preparedChannels_[routes.channel].vst3OutputIdentities.swap(routes.documentVst3Identities);
        }
        additionalOutputPorts_[routes.channel].swap(routes.additionalPorts);
        primaryHistory_.replaceSource(routes.channel,primaryHistory_.sourceBytes[routes.channel]+routes.addedHistoryBytes);
    }
    if(update->auxiliaryAdopted)for(auto &routes:update->auxiliarySources)
        preparedEffects_[routes.bus][routes.slot].inputRoutes.swap(routes.document);
    if(update->sourcesAdopted)for(auto &source:update->sources){
        auto *restartEdits=source.previousQuiesced && source.native && source.native->restartProjectEdits?
            &*source.native->restartProjectEdits:nullptr;
        if(restartEdits && source.previous)clearDirectVst3RestartEditRoute(*source.previous,*restartEdits);
        if(isPluginKind(preparedChannels_[source.channel].kind)){
            try{
                RetiredSourceState state{preparedChannels_[source.channel],source.descriptor};
                // Restart has already captured the old instance at the
                // quiescence boundary. Only an ordinary source swap still
                // needs to read the outgoing plugin after its fade.
                try{
                    state.state=source.capturedRestartState && !source.descriptor.pluginState.empty()?
                        source.descriptor.pluginState:capturePluginState(*instruments_[source.channel]);
                }catch(const std::exception &e){state.error=e.what();}
                if(restartEdits){
                    try{
                        if(!source.previous || !source.instrument || source.previous!=instruments_[source.channel].get() ||
                           !forwardDirectVst3RestartEdits(*source.previous,*source.instrument,
                                                        restartEdits->forwardedThrough))
                            throw std::runtime_error("Replacement VST3 rejected a pending project parameter edit.");
                    }catch(const std::exception &e){state.error=e.what();}
                }
                retiredSourceStates_.push_back(std::move(state));
            }catch(...){retirementStateLost_=true;} // Reclamation must still finish during shutdown.

        }
        if(source.native)source.native->detach(source.instrument.get());
        if(update->crossfadeSourceMask()&(std::uint32_t(1)<<source.channel))
            additionalOutputPorts_[source.channel].clear();
        if(update->crossfadeSourceMask()&(std::uint32_t(1)<<source.channel))
            primaryHistory_.replaceSource(source.channel,source.delayHistoryBytes);
        std::swap(instruments_[source.channel],source.instrument);
        const auto bit=std::uint32_t(1)<<source.channel;
        pendingPluginRestarts_.sources&=~bit;
        if(duringPlayback)replacedRestartOwners_|=bit;
        if(duringPlayback && source.previousQuiesced){
            retireRestartWorker(source.instrument);
            if(source.capturedRestartState && source.instrument && directVst3CanDeferRestartRetirement(*source.instrument)){
                const auto slot=std::ranges::find_if(deferredNativeRestartRetirements_,[](const auto &held){return !held;});
                if(slot!=deferredNativeRestartRetirements_.end()){
                    *slot=std::move(source.instrument);
                    nativeRestartRetirementPeak_=std::max(nativeRestartRetirementPeak_,nativeRestartRetirementDepth());
                }
            }
        }
        liveProgramOrigins_[source.channel].reset();
        std::swap(preparedChannels_[source.channel],source.descriptor);
    }
    if(update->sourcesAdopted){
        if(update->sourceLatencyGrowth)
            commitSourceLatencyGrowth(update->sourceLatencyGrowth,std::move(update->sourceGrowthBindings));
        sourceTransitionMask_.store(0,std::memory_order_release);
    }
    retirePitchEvents(update->plan,&update->deltas);
    delete update;
}
void AudioEngine::clearPlanUpdates() noexcept {
    reclaimSourceHistoryGrowth(true);
    // A stopped seek discards the outgoing PCM. The adopted source must
    // still use its new tap when the empty delay rings resume.
    advanceProgramDelayChanges(UINT32_MAX);
    reclaimPlaybackUpdate(pendingPlan_.exchange(nullptr));
    reclaimPlaybackUpdate(retiredPlan_.exchange(nullptr));
    reclaimPlaybackUpdate(missedPrimedSourceRestart_.exchange(nullptr));
    // A tempo-synced source swap can drain both its old automation and PCM.
    // They share one plan, reclaimed only after the last reader releases it.
    if(automationTransition_!=sourceTransition_)reclaimPlaybackUpdate(automationTransition_);
    automationTransition_=nullptr;
    reclaimPlaybackUpdate(sourceTransition_);sourceTransition_=nullptr;sourceFadeCursor_=0;sourceWaitFrames_=0;
    deferredNativeRestartRetirements_={};
    planRejected_.store(false);
    replacedRestartOwners_=0;
    planUpdateBusy_.store(false);automationBindingTransition_.store(false,std::memory_order_release);
}
static bool supportsSourceReplay(const Channel &a,const Channel &b) noexcept {
    const auto playable=[](const Channel &source){
        return source.kind=="sf2" || (source.kind=="sampler" && !source.asset.empty());
    };
    return playable(a) && playable(b);
}
static bool supportsSourceReplay(const IInstrument *source) noexcept {
    if(dynamic_cast<const Sf2Instrument *>(source))return true;
    const auto *sampler=dynamic_cast<const SamplerInstrument *>(source);
    return sampler!=nullptr;
}
static bool nativeControlChanges(const Document &before,const Document &after,const Pattern &a,const Pattern &b,
                                 bool loopBoundary=false,bool allowSourceReplacement=false,bool allowPluginReplacement=false){
    auto editable=[&](const MidiControlEvent &e){const auto x=std::find_if(before.channels.begin(),before.channels.end(),[&](const auto &v){return v.id==e.channelId;});const auto y=std::find_if(after.channels.begin(),after.channels.end(),[&](const auto &v){return v.id==e.channelId;});
        if(x==before.channels.end() || y==after.channels.end())return false;
        if(!sameInstrumentSource(*x,*y)){
            if(allowSourceReplacement && supportsSourceReplay(*x,*y))return true;
            return allowPluginReplacement && (isPluginKind(x->kind)) &&
                (isPluginKind(y->kind));
        }
        return x->kind=="sampler" || x->kind=="sf2" ||
            ((isPluginKind(x->kind)) && (e.kind==MidiControlKind::Controller || loopBoundary));
    };
    std::vector<MidiControlEvent> x,y;for(const auto &e:a.midiControls)if(!editable(e))x.push_back(e);for(const auto &e:b.midiControls)if(!editable(e))y.push_back(e);return x==y;
}
static bool sameEffectRoutingGraph(const PluginSlot &a,const PluginSlot &b){
    if(a==b)return true;
    // A prepared effect still consumes its auxiliary inputs while bypassed.
    return a.id==b.id && a.asset==b.asset && a.state==b.state && a.index==b.index &&
        (a.enabled==b.enabled || a.inputRoutes==b.inputRoutes);
}
// Native instruments can rebuild receiver histories at a loop boundary.
// EQ and effect targets use metadata prepared with the running graph.
// Faders are evaluated by the mixer. Existing parameter lanes can exchange
// curves without changing the order of the installed plug-in bindings.
static bool reusableAutomation(const Document &a,const Document &b,bool rebuildPitch=false,bool rebuildPedals=false,
                               bool allowNewTargets=false){
    if(a.automation==b.automation)return true;
    if(builtinEffectPreparation(a)!=builtinEffectPreparation(b))return false;
    // Point drags keep lane identifiers in order. Avoid scanning the old
    // document once per plug-in or EQ lane on each interactive update.
    if(allowNewTargets && std::ranges::equal(a.automation,b.automation,{},
                                           &AutomationLane::id,&AutomationLane::id))
        allowNewTargets=false;
    const auto bound=[rebuildPitch,rebuildPedals](const AutomationLane &lane){
        // A4 is compiled into pitch events and pedal lanes into MIDI CCs.
        if(rebuildPitch && lane.parameter==Document::referenceAutomationKey)return false;
        if(rebuildPedals && pedalAutomationTarget(lane.parameter))return false;
        // Built-in controls read the current plan over a per-bus latency
        // table. They have no receiver to rebind, and the preparation mask
        // above still protects rack allocation and lookahead changes.
        if(builtinEffectTarget(lane.parameter))return false;
        return lane.parameter!="gainDb" && lane.parameter!="pan" && !mixerFaderTarget(lane.parameter);
    };
    // Creating an automation clip appends a lane. Only add pre-existing DSP
    // targets; removing or redirecting a binding needs a separate restore.
    auto existing=[&](const AutomationLane &lane){
        if(!bound(lane))return false;
        if(!allowNewTargets || (!pluginAutomationId(lane.parameter) && !eqAutomationTarget(lane.parameter)))return true;
        return std::ranges::find(a.automation,lane.id,&AutomationLane::id)!=a.automation.end();
    };
    return std::ranges::equal(a.automation|std::views::filter(bound),b.automation|std::views::filter(existing),
        [](const AutomationLane &x,const AutomationLane &y){
            if(x==y)return true;
            if(x.parameter!=y.parameter || x.channelId!=y.channelId)return false;
            if(pluginAutomationId(x.parameter))
                return x.enabled==y.enabled && x.outsideArrangement==y.outsideArrangement &&
                    x.points.empty()==y.points.empty();
            return bool(eqAutomationTarget(x.parameter));
        });
}
static std::optional<std::uint32_t> loopAutomationChangeMask(const Document &before,const Document &after,std::uint64_t *eqMask=nullptr,std::array<std::uint8_t,33> *effectSlots=nullptr){
    std::uint32_t mask=0;
    const bool builtinPrepared=builtinEffectPreparation(before)==builtinEffectPreparation(after);
    auto changed=[&](const AutomationLane &lane,const AutomationLane *counterpart){
        if(const auto builtin=builtinEffectTarget(lane.parameter)){
            if(!builtinPrepared)return false;
            if(eqMask)*eqMask|=std::uint64_t(1)<<builtin->bus;
            return true;
        }
        if(const auto eq=eqAutomationTarget(lane.parameter)){
            if(eq->bus>=before.mixer.size() || eq->bus>=after.mixer.size() ||
                !before.mixer[eq->bus].eqEnabled || !after.mixer[eq->bus].eqEnabled)return false;
            if(eqMask)*eqMask|=std::uint64_t(1)<<eq->bus;
            return true;
        }
        if(!pluginAutomationId(lane.parameter))return false;
        if(const auto effect=effectLocation(before,lane.channelId)){
            const auto next=effectLocation(after,lane.channelId);
            if(!next || next->bus!=effect->bus || next->slot!=effect->slot || effect->bus>=33 || effect->slot>=8)return false;
            if(counterpart && (counterpart->channelId!=lane.channelId || counterpart->parameter!=lane.parameter))return false;
            if(effectSlots)(*effectSlots)[effect->bus]|=std::uint8_t(1u<<effect->slot);
            return true;
        }
        const auto source=std::find_if(before.channels.begin(),before.channels.end(),[&](const auto &c){return c.id==lane.channelId;});
        if(source==before.channels.end() || (!isPluginKind(source->kind)))return false;
        const auto channel=std::size_t(source-before.channels.begin());if(channel>=32)return false;
        mask|=std::uint32_t(1)<<channel;return true;
    };
    for(const auto *document:{&before,&after})for(const auto &lane:document->automation){
        const auto &other=document==&before?after:before;
        const auto found=std::find_if(other.automation.begin(),other.automation.end(),[&](const auto &a){return a.id==lane.id;});
        if((found==other.automation.end() || *found!=lane) && !changed(lane,found==other.automation.end()?nullptr:&*found))return {};
    }return mask;
}
struct ControlClipDeadline {
    std::optional<double> start,exclusiveEnd;
    std::uint32_t sf2RepeatMask=0;
    std::vector<std::uint64_t> oldRepeatScopes;
};
static bool samePlaybackMeters(const Document &a, const Document &b) {
    const auto arrangementMeter = [](const Marker &m) { return m.type == "meter" && m.arrangementGlobal(); };
    return std::ranges::equal(a.markers | std::views::filter(arrangementMeter),
                              b.markers | std::views::filter(arrangementMeter),
                              [](const Marker &left, const Marker &right) {
                                  return left.at == right.at && left.numerator == right.numerator &&
                                         left.denominator == right.denominator && left.grouping == right.grouping;
                              });
}
// The MIDI editor can move a packet, delete it, or undo that deletion.
// Never treat a change of receiver or of an opaque payload as a timing edit.
static bool compatibleSysExEdit(const Pattern &a,const Pattern &b) {
    if(a.midiSysEx==b.midiSysEx)return true;
    if(a.midiSysEx.empty() || b.midiSysEx.empty())return false;
    std::unordered_map<std::string_view,const Pattern::SysExEvent *> previous;
    for(const auto &packet:a.midiSysEx)previous.emplace(packet.id,&packet);
    for(const auto &packet:b.midiSysEx) {
        const auto it=previous.find(packet.id);
        if(it==previous.end())continue;
        if(it->second->channelId!=packet.channelId || it->second->bytes!=packet.bytes)return false;
    }
    return true;
}
static bool compatibleGraph(const Document &before,const Document &after,bool sources,bool native=false,bool loopBoundary=false,
                            ControlClipDeadline *changedControlClip=nullptr,double playbackBeat=-1,
                            std::vector<const Clip *> *removedControlClips=nullptr,std::uint32_t preparedPrograms=0,std::uint32_t restartingSource=0){
    const bool opaque=hasScheduledSysEx(before) || hasScheduledSysEx(after);
    if(opaque){
        if(before.clips!=after.clips || before.patterns.size()!=after.patterns.size())return false;
        for(std::size_t i=0;i<before.patterns.size();++i){const auto &a=before.patterns[i],&b=after.patterns[i];
            if(a.id!=b.id || a.name!=b.name || a.midiCaptureId!=b.midiCaptureId ||
               (a.midiControls!=b.midiControls && !nativeControlChanges(before,after,a,b)) ||
               (loopBoundary ? a.midiSysEx!=b.midiSysEx : !compatibleSysExEdit(a,b)) ||
               a.pluginInputStates!=b.pluginInputStates)return false;
        }
    }
    // Preserve controlled Clip structure and unsupported receiver histories. Native
    // histories use separately compiled snapshots and per-note gate reconciliation.
    auto controlled=[](const Pattern &p){return !p.masterExpression.empty() || std::any_of(p.midiControls.begin(),p.midiControls.end(),[](const auto &e){return !e.consumed;});};
    std::unordered_set<std::string> controlledSources,opaqueSources;
    for(const auto *document:{&before,&after})for(const auto &pattern:document->patterns){
        std::unordered_set<std::string> origins;
        for(const auto &event:pattern.midiControls)if(!event.consumed)origins.insert(event.channelId);
        for(const auto &event:pattern.masterExpression)origins.insert(event.channelId);
        for(const auto &event:pattern.midiSysEx)origins.insert(event.channelId);
        for(const auto &state:pattern.pluginInputStates){origins.insert(state.channelId);opaqueSources.insert(state.channelId);}
        for(const auto &event:pattern.midiSysEx)opaqueSources.insert(event.channelId);
        if(!pattern.pluginInputStates.empty())for(const auto &clip:document->clips)
            if(clip.patternId==pattern.id && !clip.channelScoped && !clip.channelId.empty())opaqueSources.insert(clip.channelId);
        controlledSources.insert(origins.begin(),origins.end());
        // Clip overrides redirect the pattern's controls as well as its notes.
        if(!origins.empty())for(const auto &clip:document->clips)
            if(clip.patternId==pattern.id && !clip.channelScoped && !clip.channelId.empty())controlledSources.insert(clip.channelId);
    }
    auto limitControlClipEdit=[&](double beat,bool exclusiveEnd=false){
        if(loopBoundary || opaque)return false;
        if(changedControlClip){
            auto &earliest=exclusiveEnd?changedControlClip->exclusiveEnd:changedControlClip->start;
            if(!earliest || beat<*earliest)earliest=beat;
        }
        return true;
    };
    for(const auto *document:{&before,&after})for(const auto &pattern:document->patterns)if(controlled(pattern)){
        const auto &other=document==&before?after:before;
        const auto found=std::find_if(other.patterns.begin(),other.patterns.end(),[&](const auto &p){return p.id==pattern.id;});
        // Newly recorded native-control clips are prepared in isolation and
        // adopted only at the transport boundary, never mid-note.
        auto nativeLoopClip=[&](const Clip &clip,const Pattern &part,bool requirePrepared=false){
            if(!loopBoundary || (!requirePrepared && document!=&after) || !part.midiSysEx.empty())return false;
            auto nativeTarget=[&](const auto &event){
                if(!clip.includesChannel(event.channelId))return true;
                const auto &id=clip.channelId.empty()?event.channelId:clip.channelId;
                const auto channel=std::find_if(after.channels.begin(),after.channels.end(),[&](const auto &c){return c.id==id;});
                if(channel==after.channels.end())return false;
                if(channel->kind=="sampler" || channel->kind=="sf2")
                    return part.pluginInputStates.empty();
                if(!isPluginKind(channel->kind))return false;
                const auto index=std::size_t(channel-after.channels.begin());
                return !requirePrepared || (index<32 && (preparedPrograms&(std::uint32_t(1)<<index)));
            };
            return (!requirePrepared || std::all_of(part.notes.begin(),part.notes.end(),nativeTarget)) &&
                   std::all_of(part.masterExpression.begin(),part.masterExpression.end(),nativeTarget) &&
                   std::all_of(part.masterPitch.begin(),part.masterPitch.end(),nativeTarget) &&
                   std::all_of(part.pluginInputStates.begin(),part.pluginInputStates.end(),nativeTarget) &&
                   std::all_of(part.midiControls.begin(),part.midiControls.end(),[&](const auto &event){return event.consumed || nativeTarget(event);});
        };
        if(found==other.patterns.end()){
            for(const auto &clip:document->clips)if(clip.patternId==pattern.id &&
                !(loopBoundary?(nativeLoopClip(clip,pattern) || nativeLoopClip(clip,pattern,true)):limitControlClipEdit(clip.start.value())))return false;
            continue;
        }
        if(found->midiControls!=pattern.midiControls &&
           !nativeControlChanges(before,after,pattern,*found,loopBoundary,sources && !loopBoundary && !opaque,
               sources && native && !opaque))return false;
        for(const auto &clip:document->clips)if(clip.patternId==pattern.id){
            const auto c=std::find_if(other.clips.begin(),other.clips.end(),[&](const auto &v){return v.id==clip.id;});
            const bool missing=c==other.clips.end();
            if(missing && (nativeLoopClip(clip,pattern) || nativeLoopClip(clip,pattern,true)))continue;
            if(loopBoundary && !missing){
                const auto otherPart=c->patternId==pattern.id?found:
                    std::find_if(other.patterns.begin(),other.patterns.end(),[&](const auto &p){return p.id==c->patternId;});
                if(otherPart!=other.patterns.end() && nativeLoopClip(clip,pattern,true) &&
                    nativeLoopClip(*c,*otherPart,true))continue;
            }
            const bool visibilityChange=missing?!clip.muted:
                c->patternId==clip.patternId && clip.muted!=c->muted;
            const auto &audible=missing || !clip.muted?clip:*c;
            const bool restoring=missing?document==&after:(document==&before?clip.muted:c->muted);
            auto isPlaying=[&](const Clip &part){
                return part.start.value()<=playbackBeat && playbackBeat<part.start.value()+part.length.value();
            };
            const bool bothAudible=!missing && !clip.muted && !c->muted;
            const auto *prior=bothAudible?(document==&before?&clip:&*c):nullptr;
            const auto *next=bothAudible?(document==&after?&clip:&*c):nullptr;
            const bool moveOut=prior && isPlaying(*prior) && next->start.value()>playbackBeat;
            const bool moveIn=next && isPlaying(*next) && prior->start.value()>playbackBeat;
            const bool samePart=bothAudible && c->patternId==clip.patternId && c->channelId==clip.channelId && c->channelScoped==clip.channelScoped;
            const bool movesPlayingPart=samePart && c->repeat==clip.repeat && c->loopLength==clip.loopLength &&
                (c->start!=clip.start || c->sourceOffset!=clip.sourceOffset) &&
                (moveOut || moveIn || (isPlaying(clip) && isPlaying(*c)));
            if(!loopBoundary && !opaque && samePart && c->start==clip.start && c->sourceOffset==clip.sourceOffset &&
                c->length==clip.length && (c->repeat!=clip.repeat || (clip.repeat && c->loopLength!=clip.loopLength))){
                // Before either source window ends, both schedules share the
                // same first iteration. Keep the already playing voices.
                auto firstEnd=[](const Clip &part){
                    return part.repeat?std::min(part.length.value(),part.loopLength.value()):part.length.value();
                };
                const auto seam=clip.start.value()+std::min(firstEnd(clip),firstEnd(*c));
                if(playbackBeat<seam){
                    if(!limitControlClipEdit(seam))return false;
                    continue;
                }
                std::uint32_t sf2RepeatMask=0;
                auto sf2Target=[&](const auto &event){
                    if(!clip.includesChannel(event.channelId))return true;
                    const auto &id=clip.channelId.empty()?event.channelId:clip.channelId;
                    const auto ch=std::find_if(after.channels.begin(),after.channels.end(),[&](const auto &value){return value.id==id;});
                    const auto index=std::size_t(ch-after.channels.begin());
                    if(ch==after.channels.end() || index>=32 || ch->kind!="sf2")return false;
                    sf2RepeatMask|=std::uint32_t(1)<<index;
                    return true;
                };
                if(isPlaying(clip) && pattern.pluginInputStates.empty() && found->pluginInputStates.empty() &&
                   std::all_of(pattern.notes.begin(),pattern.notes.end(),sf2Target) &&
                   std::all_of(pattern.midiControls.begin(),pattern.midiControls.end(),sf2Target) &&
                   std::all_of(pattern.masterExpression.begin(),pattern.masterExpression.end(),sf2Target) &&
                   std::all_of(pattern.masterPitch.begin(),pattern.masterPitch.end(),sf2Target)){
                    if(changedControlClip){
                        changedControlClip->sf2RepeatMask|=sf2RepeatMask;
                        if(document==&before){
                            const auto count=clipCycleCount(clip);
                            for(unsigned cycle=0;cycle<count;++cycle)changedControlClip->oldRepeatScopes.push_back(midiClipContext(clip.id,cycle));
                        }
                    }
                    continue;
                }
                if(!limitControlClipEdit(seam))return false;
                continue;
            }
            if(!loopBoundary && !opaque && ((visibilityChange && isPlaying(audible)) || movesPlayingPart) &&
                found->notes==pattern.notes && found->midiControls==pattern.midiControls &&
                found->masterExpression==pattern.masterExpression && found->masterPitch==pattern.masterPitch &&
                pattern.pluginInputStates.empty() && found->pluginInputStates.empty()){
                auto nativeGateTarget=[&](const auto &event){
                    if(!audible.includesChannel(event.channelId))return true;
                    const auto &id=audible.channelId.empty()?event.channelId:audible.channelId;
                    const auto channel=std::find_if(before.channels.begin(),before.channels.end(),[&](const auto &v){return v.id==id;});
                    return channel!=before.channels.end() &&
                        (channel->kind=="sf2" || (channel->kind=="sampler" && !channel->sampler.tempoSync));
                };
                if(std::all_of(pattern.notes.begin(),pattern.notes.end(),nativeGateTarget) &&
                    std::all_of(pattern.midiControls.begin(),pattern.midiControls.end(),nativeGateTarget) &&
                    std::all_of(pattern.masterExpression.begin(),pattern.masterExpression.end(),nativeGateTarget) &&
                    std::all_of(pattern.masterPitch.begin(),pattern.masterPitch.end(),nativeGateTarget)){
                    // A move into the future ends the live scope now and
                    // must be adopted before the replacement onset is due.
                    if(moveOut && !limitControlClipEdit(next->start.value()))return false;
                    if((moveOut || (visibilityChange && !restoring)) && removedControlClips && document==&before)
                        removedControlClips->push_back(&clip);
                    continue;
                }
            }
            const bool samePlacement=!missing && c->patternId==clip.patternId && c->channelId==clip.channelId && c->channelScoped==clip.channelScoped && c->muted==clip.muted &&
                c->start==clip.start && c->sourceOffset==clip.sourceOffset && c->repeat==clip.repeat && c->loopLength==clip.loopLength;
            if(!samePlacement){
                const auto start=missing?clip.start.value():std::min(c->start.value(),clip.start.value());
                if(!limitControlClipEdit(start))return false;
            }else if(c->length!=clip.length &&
                !limitControlClipEdit(clip.start.value()+std::min(c->length.value(),clip.length.value()),true))return false;
        }
    }
    // Atomic mix controls can change while a worker holds the last published note snapshot.
    const bool changingLanes=sources && native && !loopBoundary && before.automation!=after.automation;
    const auto nativeLane=[](const Channel &c){
        return c.kind=="sf2" || (c.kind=="sampler" && !c.sampler.tempoSync);
    };
    const bool nativeLanes=changingLanes && std::ranges::all_of(after.channels,nativeLane);
    // A4 changes only the per-note targets. The host pitch pool can retune
    // held keys, but does not implement native pedal history replacement.
    const bool pitchLanes=nativeLanes || (changingLanes && std::ranges::all_of(after.channels,[&](const Channel &c){
        return nativeLane(c) || (isPluginKind(c.kind) && hasHostPitch(c.pluginState));
    }));
    if(before.channels.size()!=after.channels.size() || before.mixer.size()!=after.mixer.size() ||
       before.bpm!=after.bpm || before.tempo!=after.tempo || before.tempoAutomationEnabled!=after.tempoAutomationEnabled || before.tempoOutsideArrangement!=after.tempoOutsideArrangement || !samePlaybackMeters(before,after) ||
       (loopBoundary ? before.automation!=after.automation && !loopAutomationChangeMask(before,after)
                     : !reusableAutomation(before,after,pitchLanes,nativeLanes,sources && native)) ||
       before.loopRange!=after.loopRange || before.loopStart!=after.loopStart || before.loopEnd!=after.loopEnd)return false;
    for(std::size_t i=0;i<before.channels.size();++i){const auto &a=before.channels[i],&b=after.channels[i];
        if(a.id!=b.id)return false;
        const bool changed=(restartingSource&(std::uint32_t(1)<<i)) || !sameInstrumentSource(a,b);
        auto known=[](const Channel &c){return isBuiltinInstrument(c) || isPluginKind(c.kind);};
        if(changed){
            const bool pluginReplay=native && !isBuiltinInstrument(a) && !isBuiltinInstrument(b);
            const bool sourceReplay=(supportsSourceReplay(a,b) || pluginReplay) && !opaque && !opaqueSources.contains(a.id);
            if((controlledSources.contains(a.id) && !sourceReplay) || !sources || !(native?(known(a) && known(b)):(isBuiltinInstrument(a) && isBuiltinInstrument(b) && a.pluginState.empty() && b.pluginState.empty())))return false;
        }
        else if(!a.pluginOutputRoutes.empty() && !b.pluginOutputRoutes.empty() &&
                (a.pluginOutputIds!=b.pluginOutputIds || a.pluginOutputRoutes.size()!=b.pluginOutputRoutes.size()) &&
                                (a.kind!="clap" || a.pluginOutputIds.empty() || b.pluginOutputIds.empty()) &&
                (a.kind!="vst3" || (a.vst3OutputIdentities.empty() && b.vst3OutputIdentities.empty())))return false;
        // A stable CLAP map can also add or forget IDs without changing
        // the prepared output topology or PDC graph.
    }
    for(std::size_t i=0;i<before.mixer.size();++i){const auto &a=before.mixer[i],&b=after.mixer[i];
        if(a.effects.size()!=b.effects.size())return false;
        for(std::size_t slot=0;slot<a.effects.size();++slot)if(!sameEffectRoutingGraph(a.effects[slot],b.effects[slot]))return false;
    }
    return true;
}
bool compatiblePlaybackDocuments(const Document &a,const Document &b){return compatibleGraph(a,b,false);}
static auto timelineScore(const Document &d){
    return std::tie(d.referenceHz,d.masterGain,d.edo,d.tuning,d.timeSnap,d.pitchSnap,
        d.channels,d.patterns,d.clips,d.automation,d.audioComps,d.mixer,d.spectralMasks);
}
bool onlyTempoMapChanged(const Document &a,const Document &b){
    return (a.bpm!=b.bpm || a.tempo!=b.tempo || a.tempoAutomationEnabled!=b.tempoAutomationEnabled || a.tempoOutsideArrangement!=b.tempoOutsideArrangement) &&
           std::tie(a.loopRange,a.loopStart,a.loopEnd)==std::tie(b.loopRange,b.loopStart,b.loopEnd) &&
           timelineScore(a)==timelineScore(b) && samePlaybackMeters(a,b);
}
static bool compatibleLiveLoopRange(const Document &a,const Document &b,bool native){
    const auto supported=[native](const Channel &channel){
        return isBuiltinInstrument(channel) || (native && (isPluginKind(channel.kind)));
    };
    if(std::tie(a.loopRange,a.loopStart,a.loopEnd)==std::tie(b.loopRange,b.loopStart,b.loopEnd) ||
       !std::all_of(a.channels.begin(),a.channels.end(),supported))return false;
    return a.bpm==b.bpm && a.tempo==b.tempo && a.tempoAutomationEnabled==b.tempoAutomationEnabled && a.tempoOutsideArrangement==b.tempoOutsideArrangement && timelineScore(a)==timelineScore(b) && samePlaybackMeters(a,b);
}
bool compatiblePlaybackUpdate(const Document &a,const Document &b,bool native){
    return compatibleGraph(a,b,true,native) || compatibleLiveLoopRange(a,b,native) || onlyTempoMapChanged(a,b);
}
static bool sameArrangementExceptClipNoteAndControlEdits(const Document &a,const Document &b){
    if(a.automation!=b.automation || a.patterns.size()!=b.patterns.size())return false;
    const auto content=[](const Pattern &p){
        return std::tie(p.id,p.name,p.midiCaptureId,p.midiSysEx,p.pluginInputStates,p.masterPitch,p.masterExpression);
    };
    return std::equal(a.patterns.begin(),a.patterns.end(),b.patterns.begin(),
        [&](const auto &left,const auto &right){return content(left)==content(right);});
}
// Temporary grouping during a live edit. Pin immutable event pages rather
// than making a full copy per voice (and another for each delta). Flat
// timelines can still be rewritten by MIDI preparation, so keep their own
// values. No references into these groups escape the compiler.
namespace {
struct VoiceEventGroup {
    std::vector<const PlaybackEvent *> pinned;
    std::vector<PlaybackEvent> owned;
    std::size_t pitches=0;
    void append(const PlaybackEvent &e,bool immutable=false){
        if(immutable)pinned.push_back(&e);
        else owned.push_back(e);
        pitches+=e.pitch;
    }
    // A late gate reconciliation, if present, always appends owned events
    // after the original group. Compare values in the original order.
    const PlaybackEvent &at(std::size_t i) const {
        return i<pinned.size()?*pinned[i]:owned[i-pinned.size()];
    }
    const PlaybackEvent &front() const {return at(0);}
    auto sequence() const {
        return std::views::iota(std::size_t{},pinned.size()+owned.size()) |
               std::views::transform([this](std::size_t i)->const PlaybackEvent &{return at(i);});
    }
    bool operator==(const VoiceEventGroup &other) const {
        return std::ranges::equal(sequence(),other.sequence());
    }
};
}
static std::uint32_t changedNoteChannels(const RenderPlan &before,const RenderPlan &after,const PlaybackCancellation &cancel,
    std::array<std::uint64_t,32> *firstChanges=nullptr,std::uint64_t fromFrame=0,bool onsetsOnly=false,
    const PlaybackNotePatch *patch=nullptr){
    const auto included=[&](const PlaybackEvent &event){return event.frame>=fromFrame &&
        (!onsetsOnly || (event.on && !event.pitch && !event.expression));};
    std::array<std::vector<const PlaybackEvent *>,32> events;
    PlaybackNotePatch::visitEvents(before,patch,[&](const PlaybackEvent &event,std::size_t){
        cancel.check();if(included(event))events[event.channel].push_back(&event);
    });
    std::array<std::size_t,32> cursor{};
    std::uint32_t changed=0;
    auto mark=[&](std::size_t ch,std::uint64_t frame){
        const auto bit=std::uint32_t(1)<<ch;
        changed|=bit;
        if(firstChanges)(*firstChanges)[ch]=std::min((*firstChanges)[ch],frame);
    };
    PlaybackNotePatch::visitEvents(after,patch,[&](const PlaybackEvent &event,std::size_t){
        cancel.check();
        const auto bit=std::uint32_t(1)<<event.channel;
        if(!included(event) || (changed&bit))return;
        auto &at=cursor[event.channel];
        const auto &previous=events[event.channel];
        if(at==previous.size() || *previous[at]!=event)
            mark(event.channel,at==previous.size()?event.frame:std::min(event.frame,previous[at]->frame));
        else ++at;
    });
    for(std::size_t ch=0;ch<events.size();++ch)
        if(cursor[ch]!=events[ch].size())mark(ch,events[ch][cursor[ch]]->frame);
    return changed;
}
// The score retains the lane and its duration. Only the bound mixer plan
// omits slots with no receiver, before binding controls and scheduling knots.
// A live bypass keeps its receiver and must continue to follow automation.
static void omitColdEffectCurves(RenderPlan &plan,const PlaybackBindings &bindings){
    const auto removed=std::erase_if(plan.pluginAutomation,[&](const auto &curve){
        return curve.isEffect() && (bindings.coldEffects[curve.bus]&(1u<<curve.slot));
    });
    if(removed && plan.mixerLanes)plan.mixerLanes=std::make_shared<const RenderPlan::MixerLanes>(plan);
}
static bool bindTimelineAutomation(RenderPlan &plan,const PlaybackBindings &bindings){
    omitColdEffectCurves(plan,bindings);
    if(plan.pluginAutomation.size()!=bindings.plugins.size())return false;
    for(std::size_t i=0;i<plan.pluginAutomation.size();++i){
        auto &curve=plan.pluginAutomation[i];
        const auto &binding=bindings.plugins[i];
        if(std::tie(curve.channel,curve.bus,curve.slot,curve.parameter)!=
           std::tie(binding.channel,binding.bus,binding.slot,binding.parameter))return false;
        curve.latencyOffset=binding.latency;
    }
    for(auto &curve:plan.eqAutomation){
        const auto binding=std::find_if(bindings.eq.begin(),bindings.eq.end(),
            [&](const auto &entry){return entry.target==curve.target;});
        if(binding==bindings.eq.end())return false;
        curve.latencyOffset=binding->latency;
    }
    for(auto &curve:plan.builtinEffectAutomation)
        curve.latencyOffset=bindings.builtinEffectLatency[curve.target.bus];
    rebuildPluginAutomationFrames(plan);
    return true;
}
static std::unique_ptr<PlaybackPlanUpdate> compileLiveTimeline(const Document &before,const Document &document,
    const PlaybackCompileContext &context,const PlaybackCancellation &cancel,bool retime){
    if(!context.bindings || !context.midi || context.restartingSource)return {};
    const auto *previousTempo=retime?&before:nullptr;
    const auto *saved=PlaybackNoteSnapshot::find(before,context);
    auto update=std::make_unique<PlaybackPlanUpdate>();
    update->bindings=context.bindings;
    update->midi=context.midi;
    update->loopRangeEdit=!previousTempo;
    update->futureTempoEdit=previousTempo!=nullptr;
    update->requiresUnchangedPrefix=true;
    auto &plan=update->plan;
    if(saved && !retime){
        // Only the loop range changed. Keep the full-resolution pitch pages
        // and reconstruct the voices held at the new entrance.
        cancel.check();
        validate(document);
        plan=*saved;
        setLoopFrames(plan,document,context.rate);
        indexLoopNotes(plan,cancel);
        PlaybackNotePatch::remember(plan,document,context.rate);
    }else plan=compilePlayback(document,context.rate,cancel);
    applyPedalPlaybackFallback(plan,context.pedalPlaybackFallback,cancel);
    attachGlobalAutomationReceivers(document,plan,context.programMask,cancel);
    std::uint32_t independent=0;
    for(const auto &receiver:plan.pluginProgramReceivers)independent|=std::uint32_t(1)<<receiver.channel;
    if(independent!=context.programMask)return {};
    const auto tempoCursor=previousTempo && context.renderCursor?context.renderCursor->read():std::nullopt;
    if(previousTempo && independent && !tempoCursor)return {};
    if(independent){
        // Rebuild the receivers against the new project clock. Their replay
        // plan owns its automation before the host mixer binds its delays.
        const auto replay=compileProgramClipReplayPlan(document,plan,context.rate,cancel);
        if(!replay.plan)return {};
        update->programReplay=replay.plan;
        update->programReplayPrefix=replay.prefixFrames;
        update->rebuiltLoopProgramMask=independent;
        update->linearProgramReplacement=previousTempo && !tempoCursor->loop;
        update->loopBoundary=!update->linearProgramReplacement;
    }
    if(!bindTimelineAutomation(plan,*context.bindings))return {};
    bool linearRewarp=false;
    RenderPlan priorScore;
    if(previousTempo){
        const bool rewarp=std::any_of(document.channels.begin(),document.channels.end(),[&](const auto &channel){
            return channel.kind=="sampler" && channel.sampler.tempoSync &&
                (!channel.asset.empty() || (channel.asset==context.overrideAsset && channel.kind==context.overrideKind &&
                                            !context.sourceOverride.empty()));
        });
        if(rewarp && !tempoCursor)return {};
        linearRewarp=rewarp && !tempoCursor->loop;
        priorScore=saved?*saved:compilePlayback(*previousTempo,context.rate,cancel);
        applyPedalPlaybackFallback(priorScore,context.pedalPlaybackFallback,cancel);
        attachGlobalAutomationReceivers(*previousTempo,priorScore,context.programMask,cancel);
        const auto oldReplay=update->linearProgramReplacement?
            compileProgramClipReplayPlan(*previousTempo,priorScore,context.rate,cancel):ProgramClipReplayPlan{};
        if(!bindTimelineAutomation(priorScore,*context.bindings))return {};
        const auto &prior=priorScore;
        if(prior.midiEvents!=context.midi->events || prior.midiInitial!=plan.midiInitial ||
           prior.midiInitial.size()!=context.midi->initial.size())return {};

        // Match note gates, not the pitch/expression samples between them.
        // The latter are emitted on a frame grid and vary in count with BPM.
        const auto matchGates=[&]{
            std::size_t next=0;
            const auto skipCurves=[&]{
                while(next<plan.events.size() && (plan.events[next].pitch || plan.events[next].expression)){
                    cancel.check();
                    ++next;
                }
            };
            for(std::size_t i=0;i<prior.events.size();++i){
                cancel.check();
                const auto &a=prior.events[i];
                if(a.pitch || a.expression)continue;
                skipCurves();
                if(next==plan.events.size())return false;
                const auto &b=plan.events[next];
                if(std::tie(a.channel,a.id,a.on,a.midi)!=std::tie(b.channel,b.id,b.on,b.midi))return false;
                update->retimedGates.push_back({i,next++});
            }
            skipCurves();
            return next==plan.events.size();
        };
        update->retimeAtPlayhead=context.followPlayheadTempo && !independent &&
            !prior.pluginSysEx && !plan.pluginSysEx &&
            matchGates() && std::ranges::equal(prior.midiEvents,plan.midiEvents,[&](const auto &a,const auto &b){
                cancel.check();
                return std::tie(a.channel,a.address,a.kind,a.messageKind,a.controller,a.value,a.masterCents,a.masterValue)==
                       std::tie(b.channel,b.address,b.kind,b.messageKind,b.controller,b.value,b.masterCents,b.masterValue);
            });

        if(rewarp && update->retimeAtPlayhead)linearRewarp=true;
        // Without playhead retiming, adopt only while both scores describe the same rendered prefix.
        // Curves inside notes can move earlier than the first tempo divergence.
        auto deadline=std::min(prior.length,plan.length);
        if(const auto beat=prior.tempo.firstDifferentBeat(plan.tempo)){
            const auto frame=std::uint64_t(std::floor(prior.tempo.secondsAt(*beat)*context.rate));
            deadline=std::min(deadline,frame);
        }
        const auto checkSchedule=[&](const auto &old,const auto &next,auto frameOf){
            const auto [a,b]=std::mismatch(old.begin(),old.end(),next.begin(),next.end(),
                [&](const auto &left,const auto &right){cancel.check();return left==right;});
            if(a!=old.end())deadline=std::min(deadline,frameOf(*a));
            if(b!=next.end())deadline=std::min(deadline,frameOf(*b));
        };
        const auto eventFrame=[](const auto &event){return event.frame;};
        const auto boundaryFrame=[](auto frame){return frame;};
        checkSchedule(prior.events,plan.events,eventFrame);
        checkSchedule(prior.midiEvents,plan.midiEvents,eventFrame);
        const auto checkSysEx=[&](const RenderPlan &a,const RenderPlan &b,auto frameOf){
            if(bool(a.pluginSysEx)!=bool(b.pluginSysEx))return false;
            if(!a.pluginSysEx)return true;
            const auto &left=*a.pluginSysEx,&right=*b.pluginSysEx;
            if(left.wireExport || right.wireExport || left.bindings!=right.bindings ||
               left.timeline.sources!=right.timeline.sources || left.timeline.contexts!=right.timeline.contexts)
                return false;
            checkSchedule(left.timeline.events,right.timeline.events,frameOf);
            return true;
        };
        if(!checkSysEx(prior,plan,eventFrame))return {};

        // Lane points agree in beats, but extra tempo or control boundaries
        // can still change the native parameter update cadence.
        checkSchedule(prior.tempoFrames,plan.tempoFrames,boundaryFrame);
        checkSchedule(prior.pluginAutomationFrames,plan.pluginAutomationFrames,boundaryFrame);
        if(update->linearProgramReplacement){
            update->previousLinearEnd=prior.length;
            if(!oldReplay.plan || oldReplay.prefixFrames!=update->programReplayPrefix)return {};
            const auto &a=*oldReplay.plan,&b=*update->programReplay;
            const auto prefix=oldReplay.prefixFrames;
            const auto projectFrame=[prefix](std::uint64_t frame){return frame-std::min(frame,prefix);};
            const auto replayEvent=[&](const auto &event){return projectFrame(event.frame);};
            // Trimmed clips also have a private replay timeline. Nothing the
            // incoming receiver has already processed may change at adoption.
            checkSchedule(a.events,b.events,replayEvent);
            checkSchedule(a.midiEvents,b.midiEvents,replayEvent);
            if(!checkSysEx(a,b,replayEvent))return {};
            checkSchedule(a.pluginAutomationFrames,b.pluginAutomationFrames,projectFrame);
            if(a.pluginProgramReceivers.size()!=b.pluginProgramReceivers.size())return {};
            for(std::size_t i=0;i<a.pluginProgramReceivers.size();++i){
                cancel.check();
                const auto &old=a.pluginProgramReceivers[i],&next=b.pluginProgramReceivers[i];
                if(old.key!=next.key || old.channel!=next.channel || old.address!=next.address)return {};
                if(old.selectedAt!=next.selectedAt)deadline=std::min(deadline,projectFrame(std::min(old.selectedAt,next.selectedAt)));
                if(old.audibleAt!=next.audibleAt)deadline=std::min(deadline,projectFrame(std::min(old.audibleAt,next.audibleAt)));
                if(old.retireAt!=next.retireAt)deadline=std::min(deadline,projectFrame(std::min(old.retireAt,next.retireAt)));
            }
        }
        // A compensated effect or instrument can have consumed automation
        // beyond the current score cursor already.
        auto lead=context.sourceLatencyBudget;
        for(const auto &binding:context.bindings->plugins)lead=std::max(lead,binding.latency);
        for(const auto &binding:context.bindings->eq)lead=std::max(lead,binding.latency);
        for(const auto &curve:plan.builtinEffectAutomation)
            lead=std::max(lead,curve.latencyOffset);
        update->safeUntil=deadline>lead?deadline-lead:0;
        for(const auto &curve:plan.pluginAutomation)if(curve.isEffect())
            update->automationTailFrames=std::max(update->automationTailFrames,curve.latencyOffset);
        for(const auto &curve:plan.eqAutomation)
            update->automationTailFrames=std::max(update->automationTailFrames,curve.latencyOffset);
        for(const auto &curve:plan.builtinEffectAutomation)
            update->automationTailFrames=std::max(update->automationTailFrames,curve.latencyOffset);
        if(linearRewarp){
            // Reserve the outgoing clock through the fade. For an active
            // retime the worker checks the incoming beat on its own clock.
            update->sourceWarmFrames=context.sourceLatencyBudget;
            const auto fade=std::uint64_t(update->sourceWarmFrames)+256;
            if(update->retimeAtPlayhead)update->safeUntil=prior.length;
            update->safeUntil-=std::min(update->safeUntil,fade);
            if(context.frame>=update->safeUntil){
                if(update->retimeAtPlayhead && tempoCursor->loop && tempoCursor->loopEnd>tempoCursor->loopStart+fade+257)
                    throw SourceLoopWindowMiss{*tempoCursor};
                return {};
            }
        }
        update->retimedClick.emplace().prepare(document,context.rate);
        update->loopPublication=std::make_shared<LoopPlaybackPublication>();
    }else if(plan.midiEvents!=context.midi->events)return {};
    plan.midiInitial=context.midi->initial;
    // A tempo-only edit with the same ordered controller stream and no
    // pre-loop history cannot change the initial receiver state. In particular,
    // avoid opening every SoundFont again just to validate the same pedals.
    const bool sameInitialMidi=update->retimeAtPlayhead && !plan.loopStart && !priorScore.loopStart && context.midi->loop.empty();
    if(sameInitialMidi && !linearRewarp){
        auto midi=std::make_shared<PreparedMidiPlayback>(*context.midi);
        midi->events=plan.midiEvents;
        update->replacementMidi=std::move(midi);
        return update;
    }
    std::uint32_t deferred=0;
    std::vector<std::unique_ptr<IInstrument>> sources(document.channels.size());
    for(std::size_t i=0;i<document.channels.size();++i){
        cancel.check();
        const auto &channel=document.channels[i];
        if(!isBuiltinInstrument(channel)){
            deferred|=std::uint32_t(1)<<i;
            continue;
        }
        if((sameInitialMidi || plan.midiEvents.empty()) && !(channel.kind=="sampler" && channel.sampler.tempoSync))continue;
        const auto file=channel.asset==context.overrideAsset && channel.kind==context.overrideKind?
            context.sourceOverride:std::filesystem::path{};
        const bool rewarp=previousTempo && channel.kind=="sampler" && channel.sampler.tempoSync;
        sources[i]=makeBuiltinInstrument(channel,context.sourceRoot,context.rate,
            !rewarp || linearRewarp || context.offline,file,&document);
    }
    if(!sameInitialMidi && !plan.midiEvents.empty())prepareMidiPlaybackWithDeferredSources(plan,sources,deferred);
    const auto clock=context.renderCursor?context.renderCursor->read():std::nullopt;
    const auto opening=std::max(256u,clock?unsigned(clock->callbackFrames):0u);
    auto history=context.primaryHistory;
    for(std::size_t i=0;i<sources.size();++i){
        cancel.check();
        auto *sampler=dynamic_cast<SamplerInstrument *>(sources[i].get());
        if(!sampler || !sampler->tempoPreparationCapacity())continue;
        prepareSamplerLoopEntrance(*sampler,plan,i,context.rate,opening,&cancel);
        if(linearRewarp){
            const auto &channel=document.channels[i];
            const auto latency=sampler->latencyFrames();
            if(latency>context.sourceLatencyBudget || channel.pluginOutputRoutes.size()>1)return {};
            update->sources.emplace_back(i,channel,std::move(sources[i]));
            auto &source=update->sources.back();
            source.routes=channel.pluginOutputRoutes;
            source.delayFrames=context.sourceLatencyBudget-latency;
            const auto capacity=latencyHistoryCapacity(source.delayFrames,primaryHistoryReserveFrames);
            source.delayHistoryBytes=std::uint64_t(capacity)*2*sizeof(float);
            history.replaceSource(i,source.delayHistoryBytes);
            if(history.bytes>primaryHistoryByteBudget)return {};
            (*source.delays)[0].prepare(source.delayFrames,capacity);
            update->sourceMask|=std::uint32_t(1)<<i;
        }else{
            prepareSamplerLoopOnsets(*sampler,plan,i,context.rate,cancel,opening);
            update->loopRangeTempo.push_back({i,std::move(sources[i])});
        }
    }
    if((update->loopBoundary || previousTempo) && !update->loopRangeTempo.empty())
        update->tempoLoopOpeningFrames=opening;
    auto midi=std::make_shared<PreparedMidiPlayback>(*context.midi);
    if(previousTempo)midi->events=plan.midiEvents;
    if(linearRewarp){
        update->replaySourceMask=update->sourceMask;
        update->tempoPreparationChanges&=~update->replaySourceMask;
        const auto collect=[&](const auto &events,auto &outgoing){
            for(std::size_t i=0;i<events.size();++i){
                cancel.check();
                if(update->sourceMask&(std::uint32_t(1)<<events[i].channel))outgoing.push_back({events[i],i});
            }
        };
        collect(priorScore.events,update->previousSourceEvents);
        collect(priorScore.midiEvents,update->previousSourceMidi);
    }
    midi->initial=plan.midiInitial;
    midi->loop=plan.loopMidi;
    update->replacementMidi=std::move(midi);
    return update;
}
// Rows can reuse an instrument in different sections. Overlapping owners
// and captured controller state still need per-clip event projection.
bool AudioEngine::canMixArrangementRows(const Document &d){
    if(d.channels.size()>32)return false;
    std::vector<const Clip *> clips;
    for(const auto &clip:d.clips)if(!clip.muted)clips.push_back(&clip);
    std::ranges::sort(clips,{},[](const Clip *c){return c->start.value();});
    std::array<int,32> owners;
    owners.fill(-1);
    std::array<double,32> ends{};
    std::unordered_map<std::string_view,const Pattern *> patterns;
    for(const auto &p:d.patterns)patterns.emplace(p.id,&p);
    for(const auto *clip:clips){
        const auto found=patterns.find(clip->patternId);
        if(found==patterns.end())return false;
        const auto *p=found->second;
        if(!p->midiControls.empty() || !p->midiSysEx.empty() || !p->masterPitch.empty() ||
           !p->masterExpression.empty() || !p->pluginInputStates.empty())return false;
        const auto start=clip->start.value(),end=start+clip->length.value();
        const auto assign=[&](const std::string &id){
            const auto channel=std::ranges::find(d.channels,id,&Channel::id);
            if(channel==d.channels.end())return false;
            const auto i=std::size_t(channel-d.channels.begin());
            if(owners[i]!=clip->row && ends[i]>start+1e-9)return false;
            owners[i]=clip->row;
            ends[i]=std::max(ends[i],end);
            return true;
        };
        if(!clip->channelId.empty()){
            if(!assign(clip->channelId))return false;
        }else for(const auto &note:p->notes)if(clip->includesChannel(note.channelId) && !assign(note.channelId))return false;
    }
    return true;
}
std::optional<Document> AudioEngine::liveArrangementScore(const Document &d){
    if(d.arrangementSoloRows.empty() && std::ranges::none_of(d.arrangementTracks,[](const auto &t){return t.style.muted;}))return {};
    if(!canMixArrangementRows(d))return {};
    auto score=d;
    score.arrangementSoloRows.clear();
    for(auto &entry:score.arrangementTracks)entry.style.muted=false;
    return score;
}
static std::unique_ptr<PlaybackPlanUpdate> compilePlaybackChangeImpl(const Document &before,const Document &after,
        const PlaybackCompileContext &context,bool loopBoundary,const PlaybackCancellation &cancel,
        const RenderPlan *preparedRestartScore){
    cancel.check();
    if(context.liveArrangementMix){
        const auto a=AudioEngine::liveArrangementScore(before),b=AudioEngine::liveArrangementScore(after);
        if(a || b){
            auto projectedContext=context;
            projectedContext.liveArrangementMix=false;
            return compilePlaybackChangeImpl(a?*a:before,b?*b:after,projectedContext,loopBoundary,cancel,preparedRestartScore);
        }
    }
    const auto projectedBefore=projectClipPlayback(before),projectedAfter=projectClipPlayback(after);
    if(projectedBefore || projectedAfter)
        return compilePlaybackChangeImpl(projectedBefore?*projectedBefore:before,projectedAfter?*projectedAfter:after,
                                         context,loopBoundary,cancel,preparedRestartScore);
    if(!loopBoundary && onlyTempoMapChanged(before,after))return compileLiveTimeline(before,after,context,cancel,true);
    if(!loopBoundary && (compatibleLiveLoopRange(before,after,context.allowNative) ||
       (context.prepareLoopActivation && context.programMask && before==after)))return compileLiveTimeline(before,after,context,cancel,false);
    std::uint32_t programSourceReplacementMask=0;
    bool linearProgramReplacement=false;
    if(!loopBoundary && context.allowNative && before.channels.size()==after.channels.size()){
        for(std::size_t i=0;i<after.channels.size() && i<32;++i)
            if((context.programMask&(std::uint32_t(1)<<i)) && !sameInstrumentSource(before.channels[i],after.channels[i]))
                programSourceReplacementMask|=std::uint32_t(1)<<i;
        if(programSourceReplacementMask){
            for(std::size_t i=0;i<after.channels.size() && i<32;++i){
                if(!(programSourceReplacementMask&(std::uint32_t(1)<<i)))continue;
                const auto &old=before.channels[i],&next=after.channels[i];
                if(old.kind==next.kind && old.asset==next.asset && old.preset==next.preset)continue;
                if(std::any_of(after.automation.begin(),after.automation.end(),[&](const auto &lane){
                    return lane.channelId==next.id && pluginAutomationId(lane.parameter).has_value();
                }))throw std::runtime_error("Reassign the track's plugin automation before replacing the module");
            }
            const auto clock=context.renderCursor?context.renderCursor->read():std::nullopt;
            if(!clock)throw PlaybackCompileStale{};
            linearProgramReplacement=!clock->loop;
            if(linearProgramReplacement && !sameArrangementExceptClipNoteAndControlEdits(before,after))
                throw std::runtime_error("Finish the linear source replacement before editing the arrangement.");
            if(hasScheduledSysEx(before) || hasScheduledSysEx(after))return {};
            loopBoundary=true;
        }
    }
    if(loopBoundary && (before.bpm!=after.bpm || before.tempo!=after.tempo || before.tempoAutomationEnabled!=after.tempoAutomationEnabled || before.tempoOutsideArrangement!=after.tempoOutsideArrangement || before.loopRange!=after.loopRange || before.loopStart!=after.loopStart || before.loopEnd!=after.loopEnd))return {};
    ControlClipDeadline changedControlClip;
    const TempoMap transportTempo(before);
    const auto playbackBeat=transportTempo.beatAt(double(context.frame)/context.rate);
    std::vector<const Clip *> removedControlClips;
    auto loopProgramTargets=context.programMask;
    if(loopBoundary){
        // Structural edits may introduce a plugin's first private receiver.
        // Only admit targets whose new clip history requires a replay pool.
        const auto incoming=pluginProgramChannels(after,cancel);
        for(std::size_t channel=0;channel<after.channels.size() && channel<32;++channel)
            if(incoming.contains(after.channels[channel].id))loopProgramTargets|=std::uint32_t(1)<<channel;
    }
    if(!compatibleGraph(before,after,true,context.allowNative,loopBoundary,&changedControlClip,playbackBeat,&removedControlClips,loopProgramTargets,context.restartingSource) || !context.bindings)return {};
    auto frameAtBeat=[&](double beat){
        return std::uint64_t(std::llround(transportTempo.secondsAt(beat)*context.rate));
    };
    auto clipDeadline=changedControlClip.start?frameAtBeat(*changedControlClip.start):UINT64_MAX;
    if(changedControlClip.exclusiveEnd){
        const auto edge=frameAtBeat(*changedControlClip.exclusiveEnd);
        // Compare rounded samples. An in-range CC may be clamped to endFrame - 1
        // even when an earlier musical start rounds to the same endFrame.
        clipDeadline=std::min(clipDeadline,edge?edge-1:0);
    }
    if(clipDeadline!=UINT64_MAX && (!context.midi || context.frame>=clipDeadline))return {};
    auto compileCurrent=[&](const Document &document,std::uint32_t retained,PlaybackNotePatch *patch=nullptr){
        auto plan=patch?compilePlaybackImpl(document,context.rate,cancel,{},{},patch)
                       :compilePlayback(document,context.rate,cancel);
        auto unsupported=context.pedalPlaybackFallback;
        for(auto &mask:unsupported)mask&=~retained;
        applyPedalPlaybackFallback(plan,unsupported,cancel);
        attachGlobalAutomationReceivers(document,plan,retained,cancel);
        return plan;
    };
    const bool linearClipEdit=linearProgramReplacement && before.clips!=after.clips;
    const auto tempoSampler=[](const Channel &source){
        return source.kind=="sampler" && source.sampler.tempoSync;
    };
    const bool linearScoreEdit=linearClipEdit || (linearProgramReplacement &&
        (before.referenceHz!=after.referenceHz || std::any_of(after.channels.begin(),after.channels.end(),tempoSampler) ||
         !std::equal(before.patterns.begin(),before.patterns.end(),
            after.patterns.begin(),[](const auto &a,const auto &b){return a.notes==b.notes;})));
    // Read the installed score during the synchronous restart visit.
    // Only the candidate needs private storage for the later handoff.
    RenderPlan compiledOld;
    if(!preparedRestartScore && (!loopBoundary || linearScoreEdit)){
        if(const auto *saved=loopBoundary?nullptr:PlaybackNoteSnapshot::find(before,context))
            compiledOld=*saved;
        else compiledOld=compileCurrent(before,context.programMask);
    }
    if(loopBoundary && context.midi){
        if(preparedRestartScore)return {};
        compiledOld.midiEvents=context.midi->events;
        compiledOld.midiInitial=context.midi->initial;
    }
    const auto &old=preparedRestartScore?*preparedRestartScore:compiledOld;
    if(!loopBoundary && context.midi){
        bool same=context.midi->events==old.midiEvents && context.midi->initial.size()==old.midiInitial.size();
        if(same)for(std::size_t i=0;i<old.midiInitial.size();++i){const auto &a=context.midi->initial[i],&b=old.midiInitial[i];if(a.channel!=b.channel || a.midiChannel!=b.midiChannel || a.prefix!=b.prefix || a.prefixKillBeat!=b.prefixKillBeat){same=false;break;}}
        if(!same)throw PlaybackCompileStale{};
    }
    std::uint64_t changedEqBuses=0;
    std::array<std::uint8_t,33> changedEffectSlots{};
    const auto changedAutomation=loopBoundary?*loopAutomationChangeMask(before,after,&changedEqBuses,&changedEffectSlots):0u;
    // Live restart only replaces the plugin state and its output routing.
    // An opaque SysEx plan also owns the document used for replay.
    const bool restartReusesScore=context.restartingSource && !old.pluginSysEx;
    // Unchanged pages are immutable for both the renderer and worker.
    PlaybackNotePatch notePatch;
    bool incremental=false;
    if(!loopBoundary && !preparedRestartScore && !context.restartingSource && !context.programMask &&
       old.events.size()>=8192 && referenceAutomation(after) && before.channels==after.channels &&
       before.mixer==after.mixer && AudioEngine::sameStoppedPlaybackGraph(before,after)){
        validate(after);
        incremental=notePatch.prepare(before,after,old,context.rate,cancel);
    }
    auto next=restartReusesScore?old:
        compileCurrent(after,context.programMask|changedAutomation,incremental?&notePatch:nullptr);
    if(incremental)finishNotePatch(notePatch,old,next,after,context.rate,cancel);
    std::uint32_t firstProgramCreation=0;
    std::uint64_t firstNewControl=UINT64_MAX;
    // Both paths inspect the same edits. Normalizing routes copies the score.
    const bool midiEventsAndRoutesOnly=!loopBoundary && context.midi && !hasScheduledSysEx(after) &&
        onlyMidiEventsAndPluginRoutesChanged(before,after);
    if(midiEventsAndRoutesOnly && !next.pluginProgramReceivers.empty()){
        for(const auto &receiver:next.pluginProgramReceivers)
            firstProgramCreation|=(std::uint32_t(1)<<receiver.channel)&~context.programMask;
        if(firstProgramCreation){
            const auto clock=context.renderCursor?context.renderCursor->read():std::nullopt;
            if(!clock)return {};
            for(std::size_t channel=0;channel<after.channels.size();++channel){
                if(firstProgramCreation&(std::uint32_t(1)<<channel)){
                    if(after.channels[channel].kind!="clap")return {};
                }else if(!sameMidiChannel(old,next,channel,true))return {};
            }
            for(const auto &initial:next.midiInitial)
                if((firstProgramCreation&(std::uint32_t(1)<<initial.channel)) && !initial.prefix.empty())return {};
            for(const auto &event:next.midiEvents)if(!event.kind && (firstProgramCreation&(std::uint32_t(1)<<event.channel))){
                cancel.check();
                if(event.messageKind!=MidiControlKind::Controller)return {};
                firstNewControl=std::min(firstNewControl,event.frame);
            }
            if(firstNewControl==UINT64_MAX)return {};
            if(clock->loop)firstNewControl=UINT64_MAX; // The next complete pass gets the edited controls.
            else if(firstNewControl<=clock->frame)return {};
            linearProgramReplacement=!clock->loop;
            loopBoundary=true;
        }
    }
    std::uint32_t mappedControlAtLoop=0;
    if(!loopBoundary && midiEventsAndRoutesOnly){
        const auto clock=context.renderCursor?context.renderCursor->read():std::nullopt;
        if(clock && clock->loop){
            bool passedChange=false,compatible=true;
            for(std::size_t channel=0;channel<after.channels.size();++channel){
                cancel.check();
                const auto change=firstMidiChannelChange(old,next,channel,true);
                if(change==UINT64_MAX)continue;
                const auto bit=std::uint32_t(1)<<channel;
                if((context.programMask&bit) || after.channels[channel].kind!="vst3" ||
                   !sameMidiChannelExceptPerformanceControls(old,next,channel)){
                    compatible=false;
                    break;
                }
                mappedControlAtLoop|=bit;
                passedChange|=change<=clock->frame || change<next.loopStart;
            }
            if(compatible && passedChange)loopBoundary=true;
            else mappedControlAtLoop=0;
        }
    }
    std::uint32_t linearNoteMask=0,linearTempoHistoryMask=0;
    std::uint64_t linearNoteDeadline=UINT64_MAX;
    std::uint32_t changedTempoSchedules=0,futureTempoSchedules=0,futureNativeVoiceSchedules=0;
    std::array<std::uint64_t,32> futureNativeNoteDeadlines;
    const auto noteChanges=[&](std::array<std::uint64_t,32> *first,std::uint64_t from=0,bool onsetsOnly=false){
        return changedNoteChannels(old,next,cancel,first,from,onsetsOnly,incremental?&notePatch:nullptr);
    };
    const auto a4Lane=[](const AutomationLane &lane){return lane.parameter==Document::referenceAutomationKey;};
    const bool scoreNotesChanged=!loopBoundary && !restartReusesScore &&
        (before.clips!=after.clips || before.referenceHz!=after.referenceHz ||
        !std::ranges::equal(before.automation|std::views::filter(a4Lane),after.automation|std::views::filter(a4Lane)) ||
        !std::equal(before.patterns.begin(),before.patterns.end(),after.patterns.begin(),after.patterns.end(),
            [](const auto &a,const auto &b){return a.notes==b.notes;}));
    if(!(restartReusesScore && !loopBoundary) &&
       (linearScoreEdit || scoreNotesChanged || (!loopBoundary && std::any_of(after.channels.begin(),after.channels.end(),tempoSampler)))){
        std::array<std::uint64_t,32> firstChanges;firstChanges.fill(UINT64_MAX);
        const auto changed=noteChanges(&firstChanges);
        for(std::size_t channel=0;channel<after.channels.size();++channel){
            const auto bit=std::uint32_t(1)<<channel;
            if((changed&~context.programMask)&bit){
                const auto &source=after.channels[channel];
                if(linearScoreEdit && !isBuiltinInstrument(source))return {};
                if(tempoSampler(source))changedTempoSchedules|=bit;
                if(tempoSampler(source) && firstChanges[channel]<context.frame)
                    linearTempoHistoryMask|=bit;
                else if(tempoSampler(source) || linearScoreEdit){
                    if(tempoSampler(source))futureTempoSchedules|=bit;
                    linearNoteDeadline=std::min(linearNoteDeadline,firstChanges[channel]);
                }
                if(!loopBoundary && firstChanges[channel]>=context.frame && !tempoSampler(source) &&
                   (source.kind=="sampler" || source.kind=="sf2") && sameInstrumentSource(before.channels[channel],source))
                    futureNativeVoiceSchedules|=bit;
            }
        }
        if(futureNativeVoiceSchedules){
            // With no MIDI state to rebuild, a future onset edit can use the
            // same guarded prefix as a future release. If playback catches up
            // first, the existing deadline check rejects the stale packet.
            if(!incremental || !context.midi)
                futureNativeVoiceSchedules&=~noteChanges(nullptr,0,true);
            futureNativeNoteDeadlines=firstChanges;
        }
        if(linearTempoHistoryMask){
            firstChanges.fill(UINT64_MAX);
            noteChanges(&firstChanges,context.frame);
            for(std::size_t channel=0;channel<after.channels.size();++channel)
                if(linearTempoHistoryMask&(std::uint32_t(1)<<channel))
                    linearNoteDeadline=std::min(linearNoteDeadline,firstChanges[channel]);
        }
        linearNoteMask=changed&context.programMask;
    }
    ProgramClipReplayPlan programReplay;
    if(!next.pluginProgramReceivers.empty())programReplay=compileProgramClipReplayPlan(after,next,context.rate,cancel);
    const bool commandEdit=!loopBoundary && (old.pluginSysEx || next.pluginSysEx) &&
        (!old.pluginSysEx || !next.pluginSysEx || !old.pluginSysEx->sameCommands(*next.pluginSysEx));
    if(commandEdit && (!old.pluginSysEx || !next.pluginSysEx || !programReplay.plan || !context.midi ||
                      !context.programMask || context.restartingSource))return {};
    const auto &binding=*context.bindings;
    omitColdEffectCurves(next,binding);
    // An ordinary restart can borrow the installed score. Its compiled
    // boundaries remain valid while these bindings keep every PDC offset.
    bool automationFramesCurrent=preparedRestartScore && restartReusesScore && !loopBoundary;
    for(auto &curve:next.eqAutomation){
        const auto saved=std::find_if(binding.eq.begin(),binding.eq.end(),[&](const auto &entry){return entry.target==curve.target;});
        if(saved==binding.eq.end())return {};
        automationFramesCurrent&=curve.latencyOffset==saved->latency;
        curve.latencyOffset=saved->latency;
    }
    for(auto &curve:next.builtinEffectAutomation) {
        const auto latency=binding.builtinEffectLatency[curve.target.bus];
        automationFramesCurrent&=curve.latencyOffset==latency;
        curve.latencyOffset=latency;
    }
    auto newBindings=std::make_shared<PlaybackBindings>();newBindings->eq=binding.eq;
    newBindings->builtinEffectLatency=binding.builtinEffectLatency;
    newBindings->availableEffects=binding.availableEffects;
    newBindings->coldEffects=binding.coldEffects;
    bool changedEffectBindings=false;
    bool bindingChanged=next.pluginAutomation.size()!=binding.plugins.size();
    auto sameBinding=[](const auto &a,const auto &b){return a.channel==b.channel && a.bus==b.bus && a.slot==b.slot && a.parameter==b.parameter;};
    for(std::size_t i=0;i<next.pluginAutomation.size();++i){auto &curve=next.pluginAutomation[i];
        const auto saved=std::find_if(binding.plugins.begin(),binding.plugins.end(),[&](const auto &p){return sameBinding(curve,p);});
        if(saved!=binding.plugins.end()){
            automationFramesCurrent&=curve.latencyOffset==saved->latency;
            curve.latencyOffset=saved->latency;
        }else if(curve.isEffect()){
            const auto prepared=std::find_if(binding.availableEffects.begin(),binding.availableEffects.end(),[&](const auto &p){return sameBinding(curve,p);});
            if(prepared==binding.availableEffects.end())return {};
            curve.latencyOffset=prepared->latency;
            changedEffectBindings=true;
        }
        else if(curve.channel>=32 || curve.channel>=after.channels.size() ||
                (loopBoundary ? !changedAutomation || !((context.programMask|changedAutomation)&(std::uint32_t(1)<<curve.channel))
                              : !context.allowNative || !isPluginKind(after.channels[curve.channel].kind) ||
                                (context.programMask&(std::uint32_t(1)<<curve.channel))))return {};
        else curve.latencyOffset=0; // Instrument parameters are applied at source input.
        bindingChanged|=i>=binding.plugins.size() || !sameBinding(curve,binding.plugins[i]);
        newBindings->plugins.push_back({curve.channel,curve.bus,curve.slot,curve.parameter,curve.latencyOffset});
    }
    std::vector<PlaybackPlanUpdate::EffectRestore> effectRestores;
    if(loopBoundary)for(const auto &previous:binding.plugins){
        if(previous.channel!=SIZE_MAX || std::any_of(newBindings->plugins.begin(),newBindings->plugins.end(),
            [&](const auto &p){return sameBinding(previous,p);}))continue;
        effectRestores.push_back({previous});
        changedEffectBindings=true;
    }
    if(bindingChanged){
        if(loopBoundary){
            if(!changedAutomation && !changedEffectBindings)return {};
        }else if(!context.allowNative || context.restartingSource ||
                 newBindings->plugins.size()<=binding.plugins.size() ||
                 !std::equal(binding.plugins.begin(),binding.plugins.end(),newBindings->plugins.begin(),sameBinding))return {};
    }
    if(!automationFramesCurrent)rebuildPluginAutomationFrames(next);
    cancel.check();
    PlaybackEvents pinnedBefore,pinnedAfter;
    std::unordered_map<std::uint64_t,VoiceEventGroup> previous,replacement;
    const bool sharedRestartVoiceIndex=restartReusesScore && !loopBoundary;
    if(!loopBoundary){ // Boundary adoption needs no musical-prefix diff or event-ID grouping.
        const auto tracks=sharedRestartVoiceIndex?context.restartingSource:UINT32_MAX;
        const auto indexVoices=[&](const RenderPlan &plan,auto &voices,PlaybackEvents &pin){
            if(plan.events.paged())pin=plan.events;
            std::size_t checked=0;
            PlaybackNotePatch::visitEvents(plan,incremental?&notePatch:nullptr,[&](const auto &e,std::size_t){
                if(!(checked++%4096))cancel.check();
                if((tracks&(std::uint32_t(1)<<e.channel)) && !(incremental && notePatch.unchanged(e.id)))
                    voices[e.id].append(e,pin.paged());
            });
        };
        indexVoices(old,previous,pinnedBefore);
        if(!sharedRestartVoiceIndex)indexVoices(next,replacement,pinnedAfter);
    }
    auto update=std::make_unique<PlaybackPlanUpdate>();
    update->futureMidiMask=mappedControlAtLoop;
    update->programSourceReplacementMask=programSourceReplacementMask;
    update->linearProgramReplacement=linearProgramReplacement;
    update->replaySourceMask=linearTempoHistoryMask;
    if(!loopBoundary)update->tempoPreparationChanges=changedTempoSchedules;
    if(linearProgramReplacement && changedTempoSchedules)for(std::size_t channel=0;channel<after.channels.size();++channel)
        if(tempoSampler(after.channels[channel]))update->tempoLoopOnsets.push_back({channel,{}});
    update->safeUntil=std::min(linearNoteDeadline,firstNewControl);
    if(linearClipEdit)update->previousLinearEnd=old.length;
    std::sort(changedControlClip.oldRepeatScopes.begin(),changedControlClip.oldRepeatScopes.end());
    for(const auto *clip:removedControlClips){
        cancel.check();
        const auto count=clipCycleCount(*clip);
        for(unsigned cycle=0;cycle<count;++cycle)update->removedControlScopes.push_back(midiClipContext(clip->id,cycle));
    }
    std::sort(update->removedControlScopes.begin(),update->removedControlScopes.end());
    if(clipDeadline!=UINT64_MAX){
        // Adopt before the first affected sample, preserving the already
        // rendered prefix, held voices and pre-existing controls.
        update->safeUntil=std::min(update->safeUntil,clipDeadline);
        update->requiresUnchangedPrefix=true;
        update->midi=context.midi;
    }
    update->changedEffectBindings=changedEffectBindings;
    update->effectRestores=std::move(effectRestores);
    for(const auto &restore:update->effectRestores)
        update->automationTailFrames=std::max(update->automationTailFrames,restore.binding.latency+1);
    for(const auto &eq:binding.eq)
        if(changedEqBuses&(std::uint64_t(1)<<eq.target.bus))update->automationTailFrames=std::max(update->automationTailFrames,eq.latency);
    for(const auto &effect:binding.availableEffects)
        if(effect.bus<changedEffectSlots.size() && effect.slot<8 && (changedEffectSlots[effect.bus]&(1u<<effect.slot)))
            update->automationTailFrames=std::max(update->automationTailFrames,effect.latency);
    for(std::size_t bus=0;bus<after.mixer.size();++bus)for(std::size_t slot=0;slot<after.mixer[bus].effects.size();++slot)
        if(after.mixer[bus].effects[slot].enabled){if(bus>=33 || slot>=8)return {};update->requiredEffects[bus]|=std::uint8_t(1u<<slot);}
    for(std::size_t bus=0;bus<after.mixer.size();++bus)if(after.mixer[bus].limiterEnabled)update->requiredLimiterMask|=std::uint64_t(1)<<bus;
    for(std::size_t bus=0;bus<after.mixer.size();++bus)if(before.mixer[bus].limiterLookaheadMs!=after.mixer[bus].limiterLookaheadMs){update->lookaheadChangeMask|=std::uint64_t(1)<<bus;update->requestedLookahead[bus]=after.mixer[bus].limiterLookaheadMs;}
    update->programReplay=programReplay.plan;update->programReplayPrefix=programReplay.prefixFrames;
    update->loopBoundary=loopBoundary && !linearProgramReplacement;update->bindings=context.bindings;if(bindingChanged)update->replacementBindings=std::move(newBindings);
    for(std::size_t channel=0;channel<after.channels.size();++channel){
        const auto &a=before.channels[channel],&b=after.channels[channel];
        const auto bit=std::uint32_t(1)<<channel;
        if((context.restartingSource&bit) || (!(programSourceReplacementMask&bit) && !sameInstrumentSource(a,b)) ||
           (a.pluginOutputRoutes==b.pluginOutputRoutes && a.pluginOutputIds==b.pluginOutputIds &&
            a.vst3OutputIdentities==b.vst3OutputIdentities))continue;
        const auto &ports=context.sourceOutputs[channel];
        if(ports.empty() || ports.size()>32)throw std::runtime_error("Plugin output layout unavailable for live routing");
        PlaybackPlanUpdate::OutputRoutes patch{channel,{},b.pluginOutputRoutes,b.pluginOutputIds,b.vst3OutputIdentities};
        if(b.pluginOutputRoutes.empty()){
            patch.resolved.assign(ports.size(),followChannelMixer);
        }else if(!b.vst3OutputIdentities.empty()){
            patch.resolved=resolveVst3OutputRoutes(b,ports);
        }else if(b.pluginOutputIds.empty()){
            if(b.pluginOutputRoutes.size()!=ports.size())throw std::runtime_error("Live output routes do not match the prepared ports");
            patch.resolved=b.pluginOutputRoutes;
        }else{
            if(b.pluginOutputIds.size()!=b.pluginOutputRoutes.size())throw std::runtime_error("Live output IDs do not match routes");
            patch.resolved.assign(ports.size(),-1);
            std::unordered_set<std::uint32_t> seen;
            for(std::size_t port=0;port<ports.size();++port){
                if(!ports[port].stableId || ports[port].id==UINT32_MAX || !seen.insert(ports[port].id).second)
                    throw std::runtime_error("Live routing requires unique stable output IDs");
                const auto found=std::find(b.pluginOutputIds.begin(),b.pluginOutputIds.end(),ports[port].id);
                if(found!=b.pluginOutputIds.end())patch.resolved[port]=b.pluginOutputRoutes[std::size_t(found-b.pluginOutputIds.begin())];
            }
        }
        for(const auto route:patch.document)if(route< -1 || route>=int(after.mixer.size()))throw std::runtime_error("Invalid live plugin output destination");
        update->outputRoutes.push_back(std::move(patch));
    }
    for(std::size_t bus=0;bus<after.mixer.size();++bus)for(std::size_t slot=0;slot<after.mixer[bus].effects.size();++slot){
        const auto &a=before.mixer[bus].effects[slot],&b=after.mixer[bus].effects[slot];
        if(a.inputRoutes==b.inputRoutes)continue;
        PlaybackPlanUpdate::AuxiliarySources patch{bus,slot,{},b.inputRoutes};
        const auto &ports=context.effectInputs[bus][slot];
        if(ports.empty() && !b.enabled)return {}; // A cold bypass has no prepared routes.
        if(ports.empty())throw std::runtime_error("Effect input layout unavailable for live routing");
        auto resolve=[&](const std::vector<PluginInputRoute> &saved){
            std::vector<int> sources(ports.size(),0);std::vector<bool> used(ports.size(),false);
            for(const auto &route:saved){
                if(route.source<1 || route.source>=int(after.mixer.size()))throw std::runtime_error("Invalid live auxiliary source");
                std::size_t input=route.input;
                if(route.stableId){const auto found=std::find_if(ports.begin(),ports.end(),[&](const auto &port){return port.stableId && port.id==route.input;});input=std::size_t(found-ports.begin());}
                if(!isPluginAuxiliaryInput(ports,input))continue; // Keep unavailable sends in the document.
                if(used[input])throw std::runtime_error("Duplicate plugin auxiliary input route");
                used[input]=true;sources[input]=route.source;
            }
            return sources;
        };
        const auto prior=resolve(a.inputRoutes),next=resolve(b.inputRoutes);
        for(std::size_t input=1;input<ports.size();++input)if(prior[input]!=next[input])patch.targets.push_back({input,next[input]});
        update->auxiliarySources.push_back(std::move(patch));
    }
    std::uint32_t preparedMask=0;
    if(programReplay.plan){
        const auto previousReplay=loopBoundary && !linearScoreEdit?
            compileProgramClipReplayPlan(before,compileCurrent(before,context.programMask),context.rate,cancel):
            compileProgramClipReplayPlan(before,old,context.rate,cancel);
        if(linearScoreEdit){
            if(!previousReplay.plan)return {};
            if(previousReplay.prefixFrames!=programReplay.prefixFrames)linearNoteMask|=context.programMask;
            else linearNoteMask|=changedNoteChannels(*previousReplay.plan,*programReplay.plan,cancel)&context.programMask;
        }
        if(!loopBoundary && (!previousReplay.plan || previousReplay.prefixFrames!=programReplay.prefixFrames))return {};
        for(const auto &r:next.pluginProgramReceivers)preparedMask|=std::uint32_t(1)<<r.channel;
        if(loopBoundary && (context.programMask&~preparedMask))return {}; // Removing a live pool requires a separate graph handoff.
        if(loopBoundary)update->createdLoopProgramMask=preparedMask&~context.programMask;
        bool rebuild=loopBoundary && !mappedControlAtLoop && (programSourceReplacementMask || changedAutomation || update->createdLoopProgramMask || !previousReplay.plan || previousReplay.prefixFrames!=programReplay.prefixFrames ||
            previousReplay.plan->pluginProgramHistories!=programReplay.plan->pluginProgramHistories ||
            previousReplay.plan->pluginProgramReceivers!=programReplay.plan->pluginProgramReceivers ||
            previousReplay.plan->midiEvents!=programReplay.plan->midiEvents);
        for(std::size_t channel=0;channel<after.channels.size();++channel)if(preparedMask&(std::uint32_t(1)<<channel)){
            cancel.check();if(!previousReplay.plan){rebuild=true;continue;}
            if(programSourceReplacementMask&(std::uint32_t(1)<<channel))continue;
            const auto patch=preparePluginProgramPlanPatch(*previousReplay.plan,programReplay.plan,channel,&after.channels[channel],context.rate,context.sourceRoot);
            if(linearClipEdit && !sameMidiChannel(*previousReplay.plan,*programReplay.plan,channel,true))
                linearNoteMask|=std::uint32_t(1)<<channel;
            if(loopBoundary){rebuild|=!patch || patch->safeUntil!=UINT64_MAX;continue;}
            // Recording and replay callers require the full old prefix. Only
            // the interactive editor opts into prospective native changes.
            if(!patch || (patch->automationChanged && !context.allowNative))return {};
            if(commandEdit && patch->safeUntil!=UINT64_MAX)update->futureMidiMask|=std::uint32_t(1)<<channel;
            if(patch->safeUntil!=UINT64_MAX)update->safeUntil=std::min(update->safeUntil,patch->safeUntil<=programReplay.prefixFrames?0:patch->safeUntil-programReplay.prefixFrames);
        }
        if(rebuild){
            if(hasScheduledSysEx(before) || hasScheduledSysEx(after))return {};
            update->rebuiltLoopProgramMask=preparedMask;
            const auto untouched=preparedMask&~programSourceReplacementMask;
            if(programSourceReplacementMask && !linearProgramReplacement && untouched && !update->createdLoopProgramMask){
                auto withoutNewStates=after;
                for(std::size_t i=0;i<after.channels.size();++i)if(programSourceReplacementMask&(std::uint32_t(1)<<i))
                    withoutNewStates.channels[i].pluginState=before.channels[i].pluginState;
                if(withoutNewStates==before){
                    // No other receiver's score, source descriptor, or routes changed.
                    update->rebuiltLoopProgramMask=programSourceReplacementMask;
                    update->unchangedLoopProgramMask=untouched;
                }
            }
        }
    }
    // Reconstructing an SF2 onset/gate also needs a prepared controller
    // timeline when the CC messages themselves did not change. Keep pure
    // pitch edits on their existing phase-preserving fast path. Expression
    // histories can affect DSP and need replay even with unchanged gates.
    // Raw velocity edits also need this gate path; the SF2 receiver recognizes
    // equal MIDI velocity bins and the replay preparer avoids a DSP donor.
    std::uint32_t sf2HistoryMask=0;
    std::uint32_t channelsWithMidi=0;
    for(const auto *plan:std::array<const RenderPlan *,2>{&old,&next})for(const auto &event:plan->midiEvents){
        cancel.check();
        channelsWithMidi|=std::uint32_t(1)<<event.channel;
    }
    for(std::size_t channel=0;channel<after.channels.size();++channel){
        const auto &outgoing=before.channels[channel],&incoming=after.channels[channel];
        const auto bit=std::uint32_t(1)<<channel;
        if(((channelsWithMidi&bit) || tempoSampler(outgoing) || tempoSampler(incoming)) &&
           supportsSourceReplay(outgoing,incoming) && !sameInstrumentSource(outgoing,incoming))
            update->replaySourceMask|=bit;
    }
    auto sf2HistoryChanged=[&](const auto *a,const auto *b){
        auto gate=[](const VoiceEventGroup *events,bool on)->const PlaybackEvent *{
            if(events)for(const auto &event:events->sequence())if(!event.pitch && !event.expression && event.on==on)return &event;
            return nullptr;
        };
        const auto *x=gate(a,true),*y=gate(b,true),*offX=gate(a,false),*offY=gate(b,false);
        bool changed=!x || !y || !offX || !offY;
        if(!changed)changed=x->frame!=y->frame || x->elapsedSeconds!=y->elapsedSeconds || x->sampleOffsetSeconds!=y->sampleOffsetSeconds || x->midiProgram!=y->midiProgram || x->velocity!=y->velocity || offX->frame!=offY->frame;
        if(!changed){
            changed=x->pressure!=y->pressure || x->brightness!=y->brightness;
            const auto expression=std::views::filter([](const auto &event){return event.expression!=0;});
            if(!changed)changed=!std::ranges::equal(a->sequence()|expression,b->sequence()|expression,
                [&](const auto &left,const auto &right){cancel.check();return left==right;});
        }
        if(!changed)return;
        for(const auto *event:{x,y})if(event && event->channel<after.channels.size() && after.channels[event->channel].kind=="sf2" && context.midi && (context.midi->controlRetargetMask&(std::uint32_t(1)<<event->channel)))sf2HistoryMask|=std::uint32_t(1)<<event->channel;
    };
    for(const auto &[id,events]:previous){cancel.check();const auto found=replacement.find(id);sf2HistoryChanged(&events,found==replacement.end()?static_cast<const VoiceEventGroup *>(nullptr):&found->second);}
    for(const auto &[id,events]:replacement)if(!previous.contains(id)){cancel.check();sf2HistoryChanged(static_cast<const VoiceEventGroup *>(nullptr),&events);}
    // An identical private replay can keep its existing loop receiver pool.
    // A changed SDK history still needs a separately prepared boundary handoff.
    if(loopBoundary && preparedMask){
        if(!context.midi)return {};
        if(!update->rebuiltLoopProgramMask)update->unchangedLoopProgramMask=preparedMask;
        update->requiresUnchangedPrefix=true;update->midi=context.midi;
    }
    std::uint32_t linearNativeHistoryMask=0,linearNativeGateMask=0;
    std::uint32_t jointNativeReplayMask=0,sf2NoteOnlyHistoryMask=0,tempoMixHistoryMask=0;
    {
        // Resolve replay lanes before classifying independent future controls.
        // The result must be the same in either track order.
        bool inPlaceTempoMix=!linearProgramReplacement && !context.restartingSource &&
            std::ranges::any_of(after.channels,tempoSampler) && old.events==next.events && std::equal(before.channels.begin(),before.channels.end(),
                after.channels.begin(),sameInstrumentSource);
        if(!loopBoundary)for(std::size_t channel=0;channel<after.channels.size();++channel){
            const auto &source=after.channels[channel];
            const bool tempo=tempoSampler(source) && sameInstrumentSource(before.channels[channel],source);
            if(!tempo && !inPlaceTempoMix)continue;
            if(firstMidiChannelChange(old,next,channel,true)>=context.frame)continue;
            const auto bit=std::uint32_t(1)<<channel;
            if(inPlaceTempoMix && tempo && firstMidiChannelChange(old,next,channel,true,true)==UINT64_MAX)
                tempoMixHistoryMask|=bit;
            else{
                inPlaceTempoMix=false;
                if(tempo)update->replaySourceMask|=bit;
            }
        }
        if(!inPlaceTempoMix){
            update->replaySourceMask|=tempoMixHistoryMask;
            tempoMixHistoryMask=0;
        }
        std::uint32_t samplerCandidates=0,sf2Candidates=0;
        if(!loopBoundary && !update->replaySourceMask)for(std::size_t channel=0;channel<after.channels.size();++channel){
            const auto &source=after.channels[channel];
            if(!sameInstrumentSource(before.channels[channel],source) || !supportsSourceReplay(source,source))continue;
            const auto bit=std::uint32_t(1)<<channel;
            if(source.kind=="sf2")sf2Candidates|=bit;
            else if(!tempoSampler(source))samplerCandidates|=bit;
        }
        // An ordinary builtin swap can adopt at the same prepared time as
        // an independent SF2 history replay, with each source fading once.
        bool hasSourceSwap=false,allSwapsBuiltin=!context.restartingSource;
        for(std::size_t channel=0;channel<after.channels.size();++channel){
            const auto &a=before.channels[channel],&b=after.channels[channel];
            if(sameInstrumentSource(a,b))continue;
            // A new receiver restores the incoming voices during the swap.
            // A change in sampler gain is not an edit to a retained SF2 voice.
            sf2HistoryMask&=~(std::uint32_t(1)<<channel);
            hasSourceSwap=true;
            allSwapsBuiltin&=isBuiltinInstrument(a) && isBuiltinInstrument(b);
        }
        const bool sf2BesideBuiltinSwap=hasSourceSwap && allSwapsBuiltin && sf2Candidates;
        std::array<std::uint64_t,32> firstNoteChanges;firstNoteChanges.fill(UINT64_MAX);
        const bool multipleSf2=(sf2Candidates&(sf2Candidates-1))!=0;
        if(!loopBoundary && (update->replaySourceMask || (samplerCandidates && sf2Candidates) || multipleSf2))
            noteChanges(&firstNoteChanges);
        if((samplerCandidates && sf2Candidates) || multipleSf2 || sf2BesideBuiltinSwap){
            std::uint32_t sf2NoteHistory=0,sf2ControlHistory=0,samplerHistory=0;
            for(std::size_t channel=0;channel<after.channels.size();++channel){
                const auto bit=std::uint32_t(1)<<channel;
                if(sf2Candidates&bit){
                    if(firstNoteChanges[channel]<context.frame)sf2NoteHistory|=bit;
                    if((multipleSf2 || sf2BesideBuiltinSwap) && firstMidiChannelChange(old,next,channel,true)<context.frame)
                        sf2ControlHistory|=bit;
                }
                if((samplerCandidates&bit) && (firstNoteChanges[channel]<context.frame ||
                   firstMidiChannelChange(old,next,channel,true)<context.frame))samplerHistory|=bit;
            }
            const bool multipleSf2ControlEdits=(sf2ControlHistory&(sf2ControlHistory-1))!=0;
            const auto swapHistory=sf2BesideBuiltinSwap?sf2Candidates&(sf2HistoryMask|sf2ControlHistory):0u;
            if(sf2NoteHistory || multipleSf2ControlEdits || swapHistory){
                const auto cursor=context.renderCursor?context.renderCursor->read():std::nullopt;
                auto mask=swapHistory|(sf2NoteHistory && samplerHistory?sf2NoteHistory|samplerHistory:0u);
                if(cursor && multipleSf2){
                    const auto sf2History=sf2NoteHistory|sf2ControlHistory;
                    unsigned firstPhase=64;
                    bool different=false,valid=true;
                    for(std::size_t channel=0;channel<after.channels.size();++channel)if(sf2History&(std::uint32_t(1)<<channel)){
                        const auto phase=cursor->cachedFrames[channel];
                        if(phase>=64){valid=false;break;}
                        different|=firstPhase<64 && phase!=firstPhase;
                        firstPhase=phase;
                    }
                    if(valid && different)mask|=sf2History;
                }
                // A voice-only restore requires one shared FluidSynth block
                // boundary. Whole-source replay retains each receiver's phase.
                if(mask && cursor && cursor->generation==context.generation && (cursor->replayMask&mask)==mask &&
                   !(context.sourcePreviewControlMask&mask)){
                    jointNativeReplayMask=mask;
                    update->replaySourceMask|=mask;
                }
            }
        }
        sf2HistoryMask&=~update->replaySourceMask;
        for(std::size_t channel=0;channel<after.channels.size();++channel){
            const auto bit=std::uint32_t(1)<<channel;
            const auto &source=after.channels[channel];
            const bool sameNativeSource=(source.kind=="sampler" || source.kind=="sf2") &&
                sameInstrumentSource(before.channels[channel],source);
            const bool standaloneTempo=!loopBoundary && sameNativeSource && tempoSampler(source);
            if(tempoMixHistoryMask&bit){
                // Gains take effect on already sounding score voices. Keep
                // their onset, stretch phase and independent audition scope.
                update->midiControlMask|=bit;
                update->safeUntil=std::min(update->safeUntil,firstMidiChannelChange(old,next,channel,true,false,context.frame));
                continue;
            }
            if(!linearProgramReplacement && (update->replaySourceMask&bit)){
                if(standaloneTempo || (jointNativeReplayMask&bit))
                    update->safeUntil=std::min(update->safeUntil,firstMidiChannelChange(old,next,channel,true,false,context.frame));
                continue;
            }
            // A CC on another lane can renumber this lane's pattern rows. Its
            // ordered audio events, rather than those row indices, set the deadline.
            const auto change=firstMidiChannelChange(old,next,channel,(!loopBoundary && sameNativeSource) ||
                update->replaySourceMask!=0 || linearProgramReplacement);
            if(futureNativeVoiceSchedules&bit){
                if(change<context.frame)futureNativeVoiceSchedules&=~bit;
                else sf2HistoryMask&=~bit;
            }
            const bool nativePartner=update->replaySourceMask && sameNativeSource;
            const bool notesInHistory=firstNoteChanges[channel]<context.frame;
            if(!loopBoundary && nativePartner && (notesInHistory || (change<context.frame && !(sf2HistoryMask&bit)))){
                jointNativeReplayMask|=bit;
                update->replaySourceMask|=bit;
                sf2HistoryMask&=~bit;
                update->safeUntil=std::min(update->safeUntil,firstMidiChannelChange(old,next,channel,true,false,context.frame));
                continue;
            }
            if(change==UINT64_MAX && !(sf2HistoryMask&bit))continue;
            if(mappedControlAtLoop&bit)continue; // Restore the revised controller state at the next seam.
            if((preparedMask&bit) && context.midi && (!loopBoundary || update->rebuiltLoopProgramMask)){update->futureMidiMask|=bit;continue;}
            // Keep the original plugin and cached start/loop state when only
            // future performance controllers affect its scheduled MIDI.
            if(!loopBoundary && !(context.programMask&bit) && context.midi &&
               (isPluginKind(source.kind)) && sameInstrumentSource(before.channels[channel],source)){
                const auto deadline=firstMidiChannelChange(old,next,channel,true);
                if(deadline>=context.frame && deadline>=next.loopStart &&
                   sameMidiChannelExceptPerformanceControls(old,next,channel)){
                    update->futureMidiMask|=bit;
                    update->safeUntil=std::min(update->safeUntil,deadline);
                    continue;
                }
            }
            // The future-only publication deadline is exclusive. At the cursor
            // an ordinary sampler can restore its gates and controls in place.
            const bool samplerAtCursor=source.kind=="sampler" && !standaloneTempo && change==context.frame;
            if(!loopBoundary && sameNativeSource && !(sf2HistoryMask&bit) && !samplerAtCursor && change>=context.frame){
                update->futureNativeControlMask|=bit;
                update->safeUntil=std::min(update->safeUntil,change);
                continue;
            }
            const bool tempoBoundary=loopBoundary && tempoSampler(source);
            if(!context.midi || (!tempoBoundary && !(context.midi->controlRetargetMask&(std::uint32_t(1)<<channel))) ||
               (source.kind!="sampler" && source.kind!="sf2"))return {};
            if(linearProgramReplacement){
                if(change<context.frame){
                    if(tempoSampler(source)){
                        if((update->replaySourceMask&bit) || firstMidiChannelChange(old,next,channel,true,true)<context.frame)
                            update->replaySourceMask|=bit;
                        else linearNativeHistoryMask|=bit;
                        update->safeUntil=std::min(update->safeUntil,firstMidiChannelChange(old,next,channel,true,false,context.frame));
                    }else{
                        linearNativeHistoryMask|=bit;
                        linearNativeGateMask|=bit;
                    }
                }
                else update->safeUntil=std::min(update->safeUntil,change);
            }
            update->midiControlMask|=bit;
            if(!loopBoundary && sameNativeSource && source.kind=="sf2"){
                if((sf2HistoryMask&bit) || change<context.frame)
                    update->sf2CurrentIterationMask|=bit;
                if(change<context.frame)update->sf2ControlHistoryMask|=bit;
                if(!linearProgramReplacement && change>=context.frame && (sf2HistoryMask&bit)){
                    // A timed donor can repair the notes before a future CC
                    // change. It must never replay that changed control early.
                    update->safeUntil=std::min(update->safeUntil,change);
                    sf2NoteOnlyHistoryMask|=bit;
                }
            }
        }
    }
    for(std::size_t channel=0;channel<after.channels.size();++channel)
        if(futureNativeVoiceSchedules&(std::uint32_t(1)<<channel))
            update->safeUntil=std::min(update->safeUntil,futureNativeNoteDeadlines[channel]);
    if(jointNativeReplayMask){
        std::array<std::uint64_t,32> firstChanges;firstChanges.fill(UINT64_MAX);
        noteChanges(&firstChanges,context.frame);
        for(std::size_t channel=0;channel<after.channels.size();++channel)
            if(jointNativeReplayMask&(std::uint32_t(1)<<channel))
                update->safeUntil=std::min(update->safeUntil,firstChanges[channel]);
    }
    if(linearProgramReplacement)update->midiControlMask|=update->replaySourceMask;
    auto makeControlCompilers=[&](std::uint32_t mask,auto &compilers,auto &receivers){
        for(std::size_t ch=0;ch<after.channels.size();++ch)if((mask&(std::uint32_t(1)<<ch)) && after.channels[ch].kind=="sf2"){
            cancel.check();const auto &channel=after.channels[ch];const auto file=channel.asset==context.overrideAsset && channel.kind==context.overrideKind?context.sourceOverride:std::filesystem::path{};
            compilers[ch]=makeBuiltinInstrument(channel,context.sourceRoot,context.rate,true,file,&after);receivers[ch]=compilers[ch].get();
        }
    };
    const auto controlSnapshotMask=update->midiControlMask|
        (update->replaySourceMask?0:update->futureNativeControlMask);
    if(controlSnapshotMask){
        if(!context.midi)return {};
        if(linearNativeHistoryMask && !linearScoreEdit){
            if(preparedRestartScore)return {};
            compiledOld.events=compileCurrent(before,context.programMask).events;
        }
        std::array<std::unique_ptr<IInstrument>,32> compilers;std::array<IInstrument *,32> receivers{};
        // With an unchanged preset and no authored MIDI messages, the
        // controller state is exactly the receiver's initial state. Loading
        // another full SoundFont for this state can stall the worker.
        auto compileMask=controlSnapshotMask;
        std::span<const std::vector<std::uint8_t>> defaults;
        if(incremental && old.midiEvents.empty() && next.midiEvents.empty() &&
           PlaybackNoteSnapshot::find(before,context)){
            defaults=context.sf2Defaults;
            for(std::size_t ch=0;ch<defaults.size() && ch<after.channels.size();++ch)
                if(!defaults[ch].empty() && after.channels[ch].kind=="sf2")
                    compileMask&=~(std::uint32_t(1)<<ch);
        }
        makeControlCompilers(compileMask,compilers,receivers);
        update->controlTimelines=compileNativeControlTimelines(old,next,controlSnapshotMask,cancel,receivers,defaults);
        prepareRetargetedMidiPlan(next,*context.midi,controlSnapshotMask,update->controlTimelines,cancel,
            linearProgramReplacement?preparedMask:0);
        if(linearProgramReplacement){
            // Future-only tracks need saved snapshots but no live edit. Keep
            // the interval tree intact when only some tracks need reconciliation.
            update->midiControlMask=linearNativeHistoryMask;
            if(linearNativeGateMask){
                for(const auto &e:old.events){cancel.check();if(linearNativeGateMask&(std::uint32_t(1)<<e.channel))previous[e.id].append(e);}
                for(const auto &e:next.events){cancel.check();if(linearNativeGateMask&(std::uint32_t(1)<<e.channel))replacement[e.id].append(e);}
            }
        }
        if(!update->midiControlMask)update->controlTimelines.clear();
        update->controlLookup.resize(update->controlTimelines.size());
        for(std::size_t i=0;i<update->controlLookup.size();++i)update->controlLookup[i]=i;
        std::sort(update->controlLookup.begin(),update->controlLookup.end(),[&](auto a,auto b){const auto &x=update->controlTimelines[a],&y=update->controlTimelines[b];return std::tuple{x.channel,x.address.context,x.address.channel}<std::tuple{y.channel,y.address.context,y.address.channel};});
        auto replacement=std::make_shared<PreparedMidiPlayback>(*context.midi);replacement->events=next.midiEvents;replacement->initial=next.midiInitial;replacement->loop=next.loopMidi;update->replacementMidi=std::move(replacement);
        update->requiresUnchangedPrefix=true;update->midi=context.midi;
    }else if(update->rebuiltLoopProgramMask){
        if(!context.midi)return {};
        if(linearProgramReplacement || firstProgramCreation || mappedControlAtLoop){
            // Only the prepared plugin receivers are replayed. Retain the encoded
            // controller snapshots of the existing native/effect graph.
            for(auto &initial:next.midiInitial)if(!initial.lazyControlScope && !(preparedMask&(std::uint32_t(1)<<initial.channel))){
                const auto found=std::find_if(context.midi->initial.begin(),context.midi->initial.end(),[&](const auto &saved){
                    return saved.channel==initial.channel && saved.midiChannel==initial.midiChannel &&
                        saved.prefix==initial.prefix && saved.prefixKillBeat==initial.prefixKillBeat;
                });
                if(found==context.midi->initial.end())return {};
                initial.state=found->state;
            }
            auto chase=chaseMidiPlayback(next,next.loopStart,false);
            next.loopHeld=std::move(chase.notes);
            next.loopMidi=context.midi->loop;
        }
        auto replacement=std::make_shared<PreparedMidiPlayback>(*context.midi);replacement->events=next.midiEvents;replacement->initial=next.midiInitial;replacement->loop=next.loopMidi;update->replacementMidi=std::move(replacement);
        update->requiresUnchangedPrefix=true;update->midi=context.midi;
    }else if(!update->replaySourceMask &&
             (!next.midiEvents.empty() || update->futureMidiMask || (loopBoundary && context.midi && !context.midi->events.empty()))){
        // Lazy VST3 scopes start from the receiver's own baseline. All other
        // initial states must match snapshots encoded against the running graph.
        if(!context.midi || (!update->futureMidiMask && context.midi->events!=next.midiEvents))return {};
        const auto encoded=[](const auto &initial){return !initial.lazyControlScope;};
        auto previous=context.midi->initial | std::views::filter(encoded);
        auto following=next.midiInitial | std::views::filter(encoded);
        auto saved=previous.begin();
        for(auto &initial:following){
            if(saved==previous.end() || saved->channel!=initial.channel || saved->midiChannel!=initial.midiChannel ||
               saved->prefix!=initial.prefix || saved->prefixKillBeat!=initial.prefixKillBeat)return {};
            initial.state=saved->state;
            ++saved;
        }
        if(saved!=previous.end())return {};
        next.loopMidi=context.midi->loop;next.loopHeld=chaseMidiPlayback(next,next.loopStart,false).notes;
        update->requiresUnchangedPrefix=true;update->midi=context.midi;
        if(update->futureMidiMask){auto replacement=std::make_shared<PreparedMidiPlayback>(*context.midi);replacement->events=next.midiEvents;replacement->initial=next.midiInitial;replacement->loop=next.loopMidi;update->replacementMidi=std::move(replacement);}
    }
    if(mappedControlAtLoop){
        auto chase=chaseMidiPlayback(next,next.loopStart,false);
        next.loopHeld=std::move(chase.notes);
        std::erase_if(next.loopMidi,[&](const auto &snapshot){
            return mappedControlAtLoop&(std::uint32_t(1)<<snapshot.channel);
        });
        for(auto &snapshot:chase.contexts)if(mappedControlAtLoop&(std::uint32_t(1)<<snapshot.channel))
            next.loopMidi.push_back(std::move(snapshot));
        auto replacement=std::make_shared<PreparedMidiPlayback>(*update->replacementMidi);
        replacement->loop=next.loopMidi;
        update->replacementMidi=std::move(replacement);
    }
    const auto loopClock=loopBoundary && !linearProgramReplacement && !context.offline && context.renderCursor?
        context.renderCursor->read():std::nullopt;
    const auto observedLoopFrames=loopClock?loopClock->callbackFrames:0u;
    const auto loopOpeningFrames=context.offline?0u:(observedLoopFrames?observedLoopFrames:256u);
    if(loopBoundary && !linearProgramReplacement)for(std::size_t channel=0;channel<after.channels.size();++channel){
        const auto &source=after.channels[channel];
        if(source.kind!="sampler" || !source.sampler.tempoSync)continue;
        const auto active=[&](const auto &e){return e.channel==channel && e.on && !e.pitch && !e.expression;};
        if(std::none_of(next.loopHeld.begin(),next.loopHeld.end(),active) &&
           std::none_of(next.events.begin()+next.loopEvent,next.events.end(),[&](const auto &e){return e.frame<next.loopEnd && active(e);}))continue;
        cancel.check();
        const auto file=source.asset==context.overrideAsset && source.kind==context.overrideKind?context.sourceOverride:std::filesystem::path{};
        auto staging=makeBuiltinInstrument(source,context.sourceRoot,context.rate,true,file,&after);
        auto &sampler=dynamic_cast<SamplerInstrument &>(*staging);
        prepareSamplerLoopOnsets(sampler,next,channel,context.rate,cancel,loopOpeningFrames);
        update->tempoLoopOpeningFrames=loopOpeningFrames;
        auto batch=std::make_shared<TempoOnsetBatch>();
        sampler.swapTempoOnsets(*batch,0);
        update->tempoLoopOnsets.push_back({channel,std::move(batch)});
    }
    update->sourceWarmFrames=context.sourceLatencyBudget;
    auto replacementBudget=context.sourceLatencyBudget;
    auto replacementHistory=context.primaryHistory;
    std::uint32_t presetControllerMask=0;
    for(std::size_t i=0;i<after.channels.size();++i){
        const auto bit=std::uint32_t(1)<<i;
        const bool replaySameSource=(update->replaySourceMask&bit) &&
            supportsSourceReplay(before.channels[i],after.channels[i]) && sameInstrumentSource(before.channels[i],after.channels[i]);
        if(!(context.restartingSource&bit) && !replaySameSource && sameInstrumentSource(before.channels[i],after.channels[i]))continue;
        cancel.check();
        if(loopBoundary && !replaySameSource && (!(programSourceReplacementMask&bit) ||
           !(preparedMask&(std::uint32_t(1)<<i)) || isBuiltinInstrument(after.channels[i])))return {};
        const auto &channel=after.channels[i];std::unique_ptr<IInstrument> instrument;std::shared_ptr<PreparedPluginSource> native;
        std::vector<PluginOutputBus> ports;std::uint32_t latency=0;
        if(isBuiltinInstrument(channel)){
            auto overrideFile=channel.asset==context.overrideAsset && channel.kind==context.overrideKind?context.sourceOverride:std::filesystem::path{};
            const bool privateStreamReplay=channel.kind=="sampler" && (update->replaySourceMask&(std::uint32_t(1)<<i));
            instrument=makeBuiltinInstrument(channel,context.sourceRoot,context.rate,context.offline || privateStreamReplay,overrideFile,&after);
            if(!privateStreamReplay)prepareSamplerTempoPlayback(*instrument,next,i,context.rate,context.frame,&cancel);
            latency=instrument->latencyFrames();ports={{0,"Main",2,true,false}};
        }else{
            native=context.nativeSources[i];
            if(!native || native->descriptor.id!=channel.id || !sameInstrumentSource(native->descriptor,channel))throw std::runtime_error("Native source must be staged on its GUI owner");
            if(native->root!=context.sourceRoot)throw std::runtime_error("Native source preparation resource root does not match the playback graph");
            if(native->worker!=context.workerExecutable || native->bridgeFrames!=context.bridgeFrames || native->rate!=context.rate || native->offline!=context.offline)throw std::runtime_error("Native source preparation timing does not match the playback graph");
            const auto deadline=std::chrono::steady_clock::now()+std::chrono::seconds(30);
            for(;;){cancel.check();const auto phase=native->phase.load(std::memory_order_acquire);if(phase==PreparedPluginSource::Phase::Ready)break;
                if(phase==PreparedPluginSource::Phase::Failed)throw std::runtime_error(native->error);
                if(phase==PreparedPluginSource::Phase::Canceled)throw PlaybackCompileCancelled{};
                if(std::chrono::steady_clock::now()>=deadline)throw std::runtime_error("Native source preparation timed out on its GUI owner");
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }
            latency=native->latency;ports=native->outputs;
            for(const auto &curve:next.pluginAutomation)if(!curve.isEffect() && curve.channel==i && !std::binary_search(native->automation.begin(),native->automation.end(),curve.parameter))throw std::runtime_error("Replacement plugin does not support an existing automation parameter");
        }
        if(latency>context.sourceLatencyBudget && !(programSourceReplacementMask&bit))
            throw std::runtime_error("Replacement source exceeds the current latency budget; stop and play to rebuild");
        replacementBudget=std::max(replacementBudget,latency);
        update->sources.emplace_back(i,channel,std::move(instrument),std::move(native));auto &source=update->sources.back();
        const auto &origin=before.channels[i];
        if(context.midi && source.native && context.workerExecutable.empty() &&
           !(bit&(context.restartingSource|programSourceReplacementMask)) &&
           channel.kind=="vst3" && origin.kind==channel.kind &&
           origin.asset==channel.asset && origin.preset==channel.preset &&
           origin.pluginState!=channel.pluginState &&
           std::ranges::any_of(next.midiEvents,[i](const auto &event){return event.channel==i;})){
            source.preparePresetControllers=true;
            presetControllerMask|=bit;
        }
        if(!channel.vst3OutputIdentities.empty()){
            source.routes=resolveVst3OutputRoutes(channel,ports);
        }else if(!channel.pluginOutputIds.empty()){
            source.routes.assign(ports.size(),-1);std::unordered_set<std::uint32_t> ids;
            for(std::size_t j=0;j<ports.size();++j){if(!ports[j].stableId || !ids.insert(ports[j].id).second)throw std::runtime_error("Replacement source lacks unique stable output IDs");
                const auto found=std::find(channel.pluginOutputIds.begin(),channel.pluginOutputIds.end(),ports[j].id);
                if(found!=channel.pluginOutputIds.end())source.routes[j]=channel.pluginOutputRoutes[found-channel.pluginOutputIds.begin()];}
        }else{
            source.routes=channel.pluginOutputRoutes;
            if(!source.routes.empty() && source.routes.size()!=ports.size())throw std::runtime_error("Replacement output count differs from index-based routes; use stable output IDs");
            if(source.routes.empty() && !isBuiltinInstrument(channel))source.routes.assign(ports.size(),followChannelMixer);
        }
        if(!(programSourceReplacementMask&bit)){
            const auto outputs=std::max(std::size_t(1),source.routes.size());
            if(outputs>source.delays->size())throw std::runtime_error("Replacement source exceeds supported output count");
            source.delayFrames=context.sourceLatencyBudget-latency;
            const auto capacity=latencyHistoryCapacity(source.delayFrames,primaryHistoryReserveFrames);
            source.delayHistoryBytes=std::uint64_t(capacity)*2*sizeof(float)*outputs;
            replacementHistory.replaceSource(i,source.delayHistoryBytes);
        }
        update->sourceMask|=std::uint32_t(1)<<i;cancel.check();
    }
    if(replacementHistory.bytes>primaryHistoryByteBudget)
        throw std::runtime_error("Replacement source history exceeds memory budget; stop and play to rebuild");
    for(auto &source:update->sources)if(update->crossfadeSourceMask()&(std::uint32_t(1)<<source.channel)){
        cancel.check();
        const auto capacity=latencyHistoryCapacity(source.delayFrames,primaryHistoryReserveFrames);
        for(std::size_t j=0;j<std::max(std::size_t(1),source.routes.size());++j)(*source.delays)[j].prepare(source.delayFrames,capacity);
    }
    if(!loopBoundary)update->tempoPreparationChanges|=update->sourceMask;
    if(update->replaySourceMask && !linearProgramReplacement){
        if(!context.midi || loopBoundary || update->midiControlMask)return {};
        update->tempoPreparationChanges&=~update->replaySourceMask;
        std::array<std::unique_ptr<IInstrument>,32> compilers;std::array<IInstrument *,32> receivers{};
        makeControlCompilers(update->futureNativeControlMask,compilers,receivers);
        for(auto &source:update->sources)if(update->replaySourceMask&(std::uint32_t(1)<<source.channel)){
            if(!supportsSourceReplay(source.instrument.get()))
                throw std::runtime_error("Source history replacement requires a supported instrument");
            receivers[source.channel]=source.instrument.get();
        }
        const auto snapshotMask=update->replaySourceMask|update->futureNativeControlMask;
        auto timelines=compileNativeControlTimelines(old,next,snapshotMask,cancel,receivers);
        prepareRetargetedMidiPlan(next,*context.midi,snapshotMask,timelines,cancel);
        for(auto *receiver:receivers)if(receiver)receiver->clearMidiControls();
        auto midi=std::make_shared<PreparedMidiPlayback>(update->replacementMidi?*update->replacementMidi:*context.midi);
        midi->events=next.midiEvents;midi->initial=next.midiInitial;midi->loop=next.loopMidi;
        update->replacementMidi=std::move(midi);
        update->requiresUnchangedPrefix=true;update->midi=context.midi;
    }
    if(update->sourceMask && context.midi){
        const auto &installedMidi=*context.midi;
        const auto retargetMask=installedMidi.pitchRetargetMask|installedMidi.gateEditMask|
            installedMidi.velocityEditMask|installedMidi.reconstructMask|installedMidi.controlRetargetMask;
        const bool unchangedDirectMidi=preparedRestartScore && sharedRestartVoiceIndex && !update->replacementMidi &&
            context.workerExecutable.empty() && !(retargetMask&update->sourceMask) &&
            std::ranges::all_of(update->sources,[](const auto &source){
                return source.native && !source.instrument && source.descriptor.kind=="vst3";
            });
        if(unchangedDirectMidi){
            // Capabilities and score are unchanged. Controller checkpoint updates
            // can still make a private copy after the new receiver is ready.
            update->replacementMidi=context.midi;
        }else{
            // Source capability changes extend the newly compiled controller
            // cache, which may already contain edits on independent plugin lanes.
            auto midi=std::make_shared<PreparedMidiPlayback>(update->replacementMidi?*update->replacementMidi:installedMidi);
            for(const auto &source:update->sources){const auto bit=std::uint32_t(1)<<source.channel;
                midi->pitchRetargetMask&=~bit;midi->gateEditMask&=~bit;midi->velocityEditMask&=~bit;midi->reconstructMask&=~bit;midi->controlRetargetMask&=~bit;
                // SDK sources remain GUI/audio owned; these native-retarget features
                // are absent unless the privately prepared builtin declares them.
                if(source.instrument){if(source.instrument->supportsMidiPitchRetarget())midi->pitchRetargetMask|=bit;const auto caps=source.instrument->midiVoiceEditCapabilities();if(caps&1)midi->gateEditMask|=bit;if(caps&2)midi->velocityEditMask|=bit;if(caps&4)midi->reconstructMask|=bit;if(source.instrument->supportsMidiControlRetarget())midi->controlRetargetMask|=bit;}
            }
            update->replacementMidi=std::move(midi);
        }
    }
    if(linearProgramReplacement){
        if((update->createdLoopProgramMask && update->createdLoopProgramMask!=firstProgramCreation) ||
           update->changedEffectBindings || update->replacementBindings)return {};
        update->rebuiltLoopProgramMask=programSourceReplacementMask|update->futureMidiMask|linearNoteMask;
    }
    if(presetControllerMask){
        // Controller checkpoints use the installed plan's consumed-event index.
        // Match that ordering before replaying the same score on a new preset.
        if(old.midiEvents!=next.midiEvents)return {};
        update->requiresUnchangedPrefix=true;
        update->midi=context.midi;
    }
    const auto fadingControllerMask=update->replaySourceMask|presetControllerMask;
    if(fadingControllerMask)for(std::size_t i=0;i<old.midiEvents.size();++i){
        if(!(i%256))cancel.check();
        if(fadingControllerMask&(std::uint32_t(1)<<old.midiEvents[i].channel))
            update->previousSourceMidi.push_back({old.midiEvents[i],i});
    }
    if(update->crossfadeSourceMask())for(std::size_t i=0;i<old.events.size();++i){if(!(i%256))cancel.check();if(update->crossfadeSourceMask()&(std::uint32_t(1)<<old.events[i].channel))update->previousSourceEvents.push_back({old.events[i],i});}
    auto voice=[&](const VoiceEventGroup &events){
        PlaybackPlanUpdate::Voice v;
        v.pitches.reserve(events.pitches);
        std::size_t visited=0;
        for(const auto &e:events.sequence()){
            if(!(visited++%4096))cancel.check();
            if(e.pitch)v.pitches.push_back(e.pitchPoint());
            else if(e.expression)v.expressions[e.expression-1].push_back(e);
            else if(e.on)v.on=e;
            else v.end=e.frame;
        }
        return v;
    };
    bool tempoOnsetsUnchanged=changedTempoSchedules && changedTempoSchedules==futureTempoSchedules;
    const auto otherDeadline=update->safeUntil;
    auto sourceOnsetDeadline=UINT64_MAX;
    bool onlyScheduledPartnerNotes=update->requiresUnchangedPrefix && update->sourceMask &&
        !loopBoundary && !context.restartingSource && !update->programNotes &&
        !update->futureNativeControlMask && !update->futureMidiMask;
    auto include=[&](std::uint64_t id,const auto *a,const auto *b){
        cancel.check();PlaybackPlanUpdate::Delta delta{id,{},{}};
        if(a)delta.before=voice(*a);if(b)delta.after=voice(*b);
        const auto &prior=delta.before,&nextVoice=delta.after;
        // Only changes on tempo tracks can invalidate their prepared onsets.
        // Check both sides so moving a note into or out of such a track counts.
        const auto changedTempoOnset=[&](const auto &v){
            return v.on.id && (changedTempoSchedules&(std::uint32_t(1)<<v.on.channel));
        };
        if(tempoOnsetsUnchanged && (changedTempoOnset(prior) || changedTempoOnset(nextVoice)))
            tempoOnsetsUnchanged=prior.on.id && prior.on==nextVoice.on;
        const bool preparedSource=delta.before.on.pluginProgramReceiver || delta.after.on.pluginProgramReceiver;
        const bool replacingSource=(a && (update->sourceMask&(std::uint32_t(1)<<delta.before.on.channel))) ||
                                   (b && (update->sourceMask&(std::uint32_t(1)<<delta.after.on.channel)));
        const auto futureNativeVoice=[&](const auto &v){return v.on.id && (futureNativeVoiceSchedules&(std::uint32_t(1)<<v.on.channel));};
        const bool futureNativeOnly=(!a || futureNativeVoice(delta.before)) && (!b || futureNativeVoice(delta.after));
        const auto pitchBit=nextVoice.on.channel<32?std::uint32_t(1)<<nextVoice.on.channel:0;
        const bool independentPitch=!(update->midiControlMask&pitchBit) ||
            ((sf2NoteOnlyHistoryMask&pitchBit) && a && b && *a!=*b);
        const auto pendingOnset=[&](const auto &voice){
            return voice.on.id && voice.on.frame>=context.frame;
        };
        const bool scheduledWithSource=update->sourceMask && !update->replaySourceMask &&
            !replacingSource && !update->midiControlMask &&
            (!a || pendingOnset(prior)) && (!b || pendingOnset(nextVoice));
        if(onlyScheduledPartnerNotes && !replacingSource){
            const auto fresh=[&](const auto &v){
                return pendingOnset(v) && v.on.elapsedSeconds==0 && !v.on.midiReleased && !v.on.midiSostenuto &&
                    !(changedTempoSchedules&(std::uint32_t(1)<<v.on.channel));
            };
            const bool canDispatch=scheduledWithSource && !preparedSource &&
                (!a || fresh(prior)) && (!b || fresh(nextVoice));
            onlyScheduledPartnerNotes&=canDispatch;
            if(canDispatch){
                if(a)sourceOnsetDeadline=std::min(sourceOnsetDeadline,prior.on.frame);
                if(b)sourceOnsetDeadline=std::min(sourceOnsetDeadline,nextVoice.on.frame);
            }
        }
        if(!preparedSource && !replacingSource && !futureNativeOnly && !scheduledWithSource && update->requiresUnchangedPrefix &&
           independentPitch && a && b && prior.on.id && nextVoice.on.id && (context.midi->pitchRetargetMask&pitchBit)){
            auto x=delta.before.on,y=delta.after.on;
            x.hz=y.hz;x.hasPitchHistory=y.hasPitchHistory;x.pitchOriginFrame=y.pitchOriginFrame;x.pitchAnchorFrame=y.pitchAnchorFrame;x.frequencySeconds=y.frequencySeconds;
            auto playable=[&](const auto &voice){if(!std::isfinite(voice.on.hz) || voice.on.hz<=0 || voice.on.hz>=context.rate*.5)return false;for(const auto &point:voice.pitches)if(!std::isfinite(point.hz) || point.hz<=0 || point.hz>=context.rate*.5)return false;return true;};
            // Expression events copy the onset frequency, but only pitch events apply it.
            const auto sameExpression=[](PlaybackEvent lhs, const PlaybackEvent &rhs) {
                lhs.hz=rhs.hz;
                return lhs==rhs;
            };
            delta.midiPitchOnly=x==y && delta.before.end==delta.after.end &&
                std::ranges::equal(prior.expression(1),nextVoice.expression(1),sameExpression) &&
                std::ranges::equal(prior.expression(2),nextVoice.expression(2),sameExpression) &&
                std::ranges::equal(prior.expression(3),nextVoice.expression(3),sameExpression) &&
                playable(prior) && playable(nextVoice);
            update->hasMidiPitchRetarget|=delta.midiPitchOnly;
        }
        bool forward=false;
        if(!preparedSource && !replacingSource && !futureNativeOnly && !scheduledWithSource && update->requiresUnchangedPrefix && !delta.midiPitchOnly){
            const auto &x=delta.before,&y=delta.after;const auto channel=a?x.on.channel:y.on.channel;
            const bool gate=channel<32 && (context.midi->gateEditMask&(std::uint32_t(1)<<channel));
            const bool sameChannel=!a || !b || x.on.channel==y.on.channel;
            const bool sameBasis=a && b && sameChannel && x.on.frame==y.on.frame && x.on.elapsedSeconds==y.on.elapsedSeconds && x.on.sampleOffsetSeconds==y.on.sampleOffsetSeconds && (x.on.midi==y.on.midi || (update->midiControlMask&(std::uint32_t(1)<<channel))) && x.on.mpeMember==y.on.mpeMember && x.on.midiProgram==y.on.midiProgram && x.on.pluginProgramReceiver==y.on.pluginProgramReceiver && x.on.captureOrder==y.on.captureOrder;
            const bool sf2Replay=after.channels[channel].kind=="sf2" && (update->midiControlMask&(std::uint32_t(1)<<channel));
            const bool velocity=!a || !b || x.on.velocity==y.on.velocity || (context.midi->velocityEditMask&(std::uint32_t(1)<<channel)) || sf2Replay;
            const bool expressions=(!a || !b || (x.expression(1)==y.expression(1) && x.expression(2)==y.expression(2)));
            const bool reconstruct=(context.midi->reconstructMask&(std::uint32_t(1)<<channel)) || sf2Replay;
            forward=a && b && sameChannel && y.on.frame>x.on.frame;
            // Ordinary sampler notes have a volume event even without a drawn curve.
            // Their gate edits restore the current gain alongside pitch and pan.
            const bool volumeSupported=after.channels[channel].kind=="sampler" ||
                (x.expression(3).empty() && y.expression(3).empty());
            if(gate && sameChannel && volumeSupported && (expressions || sf2Replay) && (!b || forward || (velocity && (sameBasis || reconstruct)))){
                delta.midiGateEdit=true;update->hasMidiGateEdits=true;
                if(forward && !reconstruct)update->safeUntil=std::min(update->safeUntil,y.on.frame);
            }
        }
        // For a proven unchanged tempo-track prefix, use its first changed
        // event (which can be Note Off) instead of the voice's old Note On.
        const auto futureTempoVoice=[&](const auto &v){return v.on.id && (futureTempoSchedules&(std::uint32_t(1)<<v.on.channel));};
        const bool futureTempoOnly=(!a || futureTempoVoice(delta.before)) && (!b || futureTempoVoice(delta.after));
        if(!preparedSource && !replacingSource && !delta.midiPitchOnly && !delta.midiGateEdit && !futureTempoOnly && !futureNativeOnly){
            if(a)update->safeUntil=std::min(update->safeUntil,delta.before.on.frame);
            if(b)update->safeUntil=std::min(update->safeUntil,delta.after.on.frame);
        }
        delta.retireSf2Voice=a && std::binary_search(changedControlClip.oldRepeatScopes.begin(),
            changedControlClip.oldRepeatScopes.end(),delta.before.on.playback.scope);
        update->deltas.push_back(std::move(delta));
    };
    // A runtime restart does not alter the selected tracks' note events.
    const auto &incomingVoices=sharedRestartVoiceIndex?previous:replacement;
    struct TrimmedKill {std::uint64_t frame,end;std::size_t channel;};
    std::unordered_map<std::uint64_t,TrimmedKill> trimmedKills;
    const auto gateControlMask=linearProgramReplacement?linearNativeGateMask:update->midiControlMask&~tempoMixHistoryMask;
    if(gateControlMask)for(const auto &clip:after.clips){
        cancel.check();if(clip.muted || clip.sourceOffset.value()<=0)continue;
        const auto p=std::find_if(after.patterns.begin(),after.patterns.end(),[&](const auto &v){return v.id==clip.patternId;});std::vector<ClipNote> killed;
        midiClipNotes(clip,*p,cancel,&killed);
        for(const auto &occurrence:killed){cancel.check();const auto &channelId=clip.channelId.empty()?occurrence.note->channelId:clip.channelId;
            const auto ch=std::find_if(after.channels.begin(),after.channels.end(),[&](const auto &v){return v.id==channelId;})-after.channels.begin();if(!(gateControlMask&(std::uint32_t(1)<<ch)))continue;
            const auto id=midiRuntimeId(clip,occurrence);if(incomingVoices.contains(id) || !trimmedKills.emplace(id,TrimmedKill{std::uint64_t(std::llround(next.tempo.secondsAt(clip.start.value()+occurrence.start)*context.rate)),std::uint64_t(std::llround(next.tempo.secondsAt(clip.start.value()+occurrence.end)*context.rate)),std::size_t(ch)}).second)throw std::runtime_error("Runtime killed-note identity collision");
        }
    }
    for(const auto &[id,events]:previous){
        cancel.check();const auto found=incomingVoices.find(id);
        if(found==incomingVoices.end())include(id,&events,static_cast<const VoiceEventGroup *>(nullptr));
        else if(found->second!=events || ((update->midiControlMask&~tempoMixHistoryMask)&(std::uint32_t(1)<<events.front().channel)) || (update->sourceMask&(std::uint32_t(1)<<events.front().channel)) || (update->sourceMask&(std::uint32_t(1)<<found->second.front().channel)))include(id,&events,&found->second);
    }
    if(!sharedRestartVoiceIndex)
        for(const auto &[id,events]:replacement)if(!previous.contains(id))include(id,static_cast<const VoiceEventGroup *>(nullptr),&events);
    for(const auto &[id,kill]:trimmedKills)if(!previous.contains(id) && !incomingVoices.contains(id)){
        // A prior hot release can still be audible although this score already
        // omits its onset. Retain the ID so CC120 also clears that physical tail.
        PlaybackPlanUpdate::Delta d{id,{},{}};d.before.on={kill.frame,id,0,1,true,kill.channel};d.before.end=kill.end;d.midiGateEdit=true;update->hasMidiGateEdits=true;update->deltas.push_back(std::move(d));
    }
    update->sourceOnsetBoundary=onlyScheduledPartnerNotes && sourceOnsetDeadline<otherDeadline &&
        sourceOnsetDeadline==update->safeUntil;
    if(update->sourceMask && !linearProgramReplacement &&
       (update->hasMidiGateEdits || update->midiControlMask || update->hasMidiPitchRetarget)){
        // The ordinary swap and native receiver edits must be disjoint.
        // A mixed SF2 edit requires a timed packet before it can be queued.
        if(update->replaySourceMask || context.restartingSource || (update->sourceMask&update->midiControlMask))return {};
        for(auto bits=update->midiControlMask;bits;bits&=bits-1){
            const auto &kind=after.channels[std::countr_zero(bits)].kind;
            if(kind!="sampler" && kind!="sf2")return {};
        }
        const auto outsideSwap=[&](const auto &voice){
            return voice.on.id && !(update->sourceMask&(std::uint32_t(1)<<voice.on.channel));
        };
        for(const auto &d:update->deltas){
            cancel.check();
            if(d.midiGateEdit){
                const auto &voice=d.after.on.id?d.after:d.before;
                const auto &kind=after.channels[voice.on.channel].kind;
                if(!outsideSwap(voice) || (kind!="sampler" &&
                   !(kind=="sf2" && (update->midiControlMask&(std::uint32_t(1)<<voice.on.channel)))))return {};
            }else if(!d.midiPitchOnly && (outsideSwap(d.before) || outsideSwap(d.after)))return {};
        }
    }
    std::sort(update->deltas.begin(),update->deltas.end(),[](const auto &a,const auto &b){return a.id<b.id;});
    auto find=[&](std::uint64_t id){return std::lower_bound(update->deltas.begin(),update->deltas.end(),id,[](const auto &v,auto id){return v.id<id;});};
    PlaybackNotePatch::visitEvents(old,incremental?&notePatch:nullptr,[&](const auto &e,std::size_t i){
        if(!(i%256))cancel.check();
        if(e.pitch || e.expression)return;
        const auto d=find(e.id);
        if(d==update->deltas.end() || d->id!=e.id)return;
        if(e.on)d->before.onIndex=i;else d->before.offIndex=i;
    });
    if(update->hasMidiGateEdits){
        std::vector<std::uint64_t> ids;for(const auto &d:update->deltas)if(d.midiGateEdit)ids.push_back(d.id);
        auto previousGates=compileMidiGateTimelines(old,ids,cancel),nextGates=compileMidiGateTimelines(next,ids,cancel);
        for(const auto &[id,kill]:trimmedKills)nextGates[id]={{kill.frame,{false,false,false,true}}};
        for(auto &d:update->deltas)if(d.midiGateEdit){d.before.gates=std::move(previousGates[d.id]);d.after.gates=std::move(nextGates[d.id]);}
    }
    std::map<std::tuple<std::size_t,std::uint64_t,unsigned>,std::uint64_t> controlEnds;
    if(update->hasMidiPitchRetarget)for(const auto &e:next.midiEvents){cancel.check();if(e.kind==2)controlEnds.emplace(std::tuple{e.channel,e.address.context,e.address.channel},e.frame);}
    for(std::size_t i=0;i<update->deltas.size();++i){
        cancel.check();const auto &d=update->deltas[i];
        if(d.midiGateEdit){
            auto start=UINT64_MAX,end=std::uint64_t(0);
            for(const auto *v:{&d.before,&d.after})if(v->on.id){start=std::min(start,v->on.frame);end=std::max(end,v->gates.empty()?v->end:v->gates.back().frame);}
            const auto channel=d.before.on.id?d.before.on.channel:d.after.on.channel;
            if(after.channels[channel].kind=="sf2")end=UINT64_MAX-1; // SF2 release lengths come from zones/modulators, not sampler settings.
            else if(update->midiControlMask&(std::uint32_t(1)<<channel))end+=std::uint64_t(std::ceil(after.channels[channel].sampler.release*context.rate));
            update->intervals.push_back({start,end+1,0,i});continue;
        }
        if(d.midiPitchOnly){
            // Note Off is not necessarily the end of a pedal-held voice. Query
            // conservatively through its unchanged receiver context; the backend
            // checks whether that exact voice still exists, without reviving it.
            auto end=d.after.end;const auto &on=d.after.on;
            const auto found=controlEnds.find({on.channel,on.midi.context,on.midi.channel});if(found!=controlEnds.end())end=std::max(end,found->second);
            update->intervals.push_back({on.frame,end+1,0,i});continue;
        }
        // Include an unconsumed old Note Off exactly at the callback cursor.
        if(d.before.on.id)update->intervals.push_back({d.before.on.frame,d.before.end+1,0,i});
        if(d.after.on.id)update->intervals.push_back({d.after.on.frame,d.after.end,0,i});
    }
    if(context.restartingSource){
        const auto sustain=[](const auto &event){return event.messageKind==MidiControlKind::Controller && event.controller==64;};
        std::uint32_t sustainTracks=0;
        for(const auto &event:next.midiEvents)if(event.kind==0 && sustain(event))sustainTracks|=std::uint32_t(1)<<event.channel;
        for(const auto &initial:next.midiInitial)
            if(std::any_of(initial.prefix.begin(),initial.prefix.end(),[](const auto &message){
                return message.kind==MidiControlKind::Controller && message.controller==64;
            }))sustainTracks|=std::uint32_t(1)<<initial.channel;
        const auto restoreTracks=context.restartingSource&sustainTracks;
        if(restoreTracks){
            std::vector<std::uint64_t> ids;
            for(const auto &delta:update->deltas)if(delta.after.on.id &&
                (restoreTracks&(std::uint32_t(1)<<delta.after.on.channel)))ids.push_back(delta.id);
            auto gates=compileMidiGateTimelines(next,ids,cancel);
            for(std::size_t i=0;i<update->deltas.size();++i){
                auto &voice=update->deltas[i].after;
                const auto line=gates.find(update->deltas[i].id);
                if(line==gates.end()){
                    // A cropped, already released key may never become active
                    // (for example when pedal-up rounds to its onset frame).
                    // Keep that distinct from a voice without a gate index.
                    if(voice.on.id && voice.on.midiReleased && (restoreTracks&(std::uint32_t(1)<<voice.on.channel)))
                        voice.gates.push_back({voice.on.frame,{}});
                    continue;
                }
                voice.gates=std::move(line->second);
                if(voice.gates.back().frame>voice.end)
                    update->intervals.push_back({voice.end,voice.gates.back().frame,0,i});
            }
        }
    }
    auto &intervals=update->intervals;
    std::sort(intervals.begin(),intervals.end(),[](const auto &a,const auto &b){return a.start<b.start;});
    auto tree=[&](auto &&self,std::size_t first,std::size_t last)->std::uint64_t{
        if(first==last)return 0;cancel.check();const auto mid=first+(last-first)/2;
        return intervals[mid].maxEnd=std::max({intervals[mid].end,self(self,first,mid),self(self,mid+1,last)});
    };
    tree(tree,0,intervals.size());
    for(auto &source:update->sources){
        if(!source.instrument)continue; // Native SDK objects are exclusively GUI-owned until publication.
        for(const auto &delta:update->deltas){cancel.check();const auto &v=delta.after;
            if(v.on.id && v.on.channel==source.channel && v.on.frame<=context.frame && context.frame<v.end){
                const auto hz=v.valueAt(0,context.frame,v.on.hz);
                if(std::isfinite(hz) && hz>0 && hz<context.rate*.5)source.instrument->prefetchNoteWithHistory(hz,v.historyAt(context.frame,context.rate),true);
            }
        }
    }
    update->requiredSf2RepeatRestore=changedControlClip.sf2RepeatMask&update->midiControlMask;
    if(!loopBoundary && (tempoOnsetsUnchanged || futureNativeVoiceSchedules) && context.midi && !update->sourceMask && !update->midiControlMask &&
       !update->hasMidiGateEdits && !update->hasMidiPitchRetarget){
        update->futureNativeVoiceEvents=true;
        if(tempoOnsetsUnchanged)update->tempoPreparationChanges=0;
        update->requiresUnchangedPrefix=true;
        update->midi=context.midi;
    }
    // Stage nearby revised onsets without waiting for the realtime refill worker.
    if(!loopBoundary && changedTempoSchedules && !(tempoOnsetsUnchanged && update->futureNativeVoiceEvents) && !update->sourceMask && !update->midiControlMask &&
       !update->hasMidiGateEdits && !update->hasMidiPitchRetarget && update->safeUntil>context.frame &&
       update->safeUntil-context.frame<=std::uint64_t(std::ceil(context.rate*.1)))
        for(std::size_t channel=0;channel<after.channels.size();++channel)
            if(changedTempoSchedules&(std::uint32_t(1)<<channel))update->tempoLoopOnsets.push_back({channel,{}});
    if(!loopBoundary && (update->midiControlMask || update->hasMidiGateEdits) &&
       std::any_of(after.channels.begin(),after.channels.end(),[](const auto &channel){return channel.kind=="sf2";}))
        update->sf2LoopDirectEdits=std::make_unique<Sf2LoopDirectEdits>();
    if(const auto growth=replacementBudget-context.sourceLatencyBudget){
        // Existing graph histories can grow together during a prepared handoff.
        // Edits that replace those histories or bindings require their own transition.
        if(update->crossfadeSourceMask() || update->replacementBindings || update->changedEffectBindings ||
           update->lookaheadChangeMask || update->automationTailFrames)
            return {};
        update->sourceLatencyGrowth=growth;
        update->sourceGrowthBindings=sourceLatencyBindings(*context.bindings,growth);
        addSourceLatencyToAutomation(next,growth);
        rebuildPluginAutomationFrames(next);
    }
    cancel.check();update->plan=std::move(next);return update;
}
std::unique_ptr<PlaybackPlanUpdate> compilePlaybackChange(const Document &before,const Document &after,
        const PlaybackCompileContext &context,bool loopBoundary,const PlaybackCancellation &cancel){
    return compilePlaybackChangeImpl(before,after,context,loopBoundary,cancel,nullptr);
}
static bool prepareMappedLoopState(RenderPlan &plan,std::size_t channel,const IInstrument &instrument){
    const auto mapping=instrument.midiParameterMap();
    if(!mapping)return false;
    MidiParameterState state;
    state.configure(*mapping);
    const auto discard=[](std::span<const MidiParameterValue>){return true;};
    for(const auto &event:plan.midiEvents){
        if(event.frame>=plan.loopStart)break;
        if(event.channel!=channel)continue;
        if(event.kind==1){
            const auto &initial=plan.midiInitial[event.value];
            const bool ready=initial.lazyControlScope?state.begin(event.address):
                state.restore(event.address,initial.state,discard);
            if(!ready)return false;
        }else if(event.kind==2){
            if(!state.end(event.address,discard))return false;
        }else if(event.kind!=0 || event.messageKind!=MidiControlKind::Controller ||
                 event.controller>=120 || !state.change(event.address,event.controller,event.value,discard)){
            return false;
        }
    }
    for(auto &snapshot:plan.loopMidi)if(snapshot.channel==channel){
        if(!state.active(snapshot.address))return false;
        snapshot.state=state.capture(snapshot.address);
    }
    return true;
}
static bool prepareSourceControllerCheckpoints(PlaybackPlanUpdate::Source &source,RenderPlan &plan,IInstrument &plugin){
    // Encode snapshots against the incoming plugin's mapping and baseline.
    // The audio owner chooses by the actual consumed MIDI cursor at handoff.
    plugin.setMidiControlPreparation(true);
    struct FinishPreparation {
        IInstrument &plugin;
        ~FinishPreparation(){plugin.clearMidiControls();plugin.setMidiControlPreparation(false);}
    } finish{plugin};
    for(auto &initial:plan.midiInitial){
        if(initial.channel!=source.channel || initial.lazyControlScope)continue;
        const MidiControlAddress scratch{UINT64_MAX,initial.midiChannel};
        if(!plugin.beginMidiControls(scratch))return false;
        for(const auto &message:initial.prefix)
            if(!plugin.controlChange(scratch,message.controller,message.value))return false;
        initial.state=plugin.midiControlState(scratch);
        plugin.endMidiControls(scratch);
    }
    const auto loopCursor=std::lower_bound(plan.midiEvents.begin(),plan.midiEvents.end(),plan.loopStart,
        [](const auto &event,auto frame){return event.frame<frame;});
    auto checkpoints=decltype(source.restartControllers){};
    for(auto at=plan.midiEvents.begin();; ++at){
        if(at==loopCursor)for(auto &snapshot:plan.loopMidi)
            if(snapshot.channel==source.channel)snapshot.state=plugin.midiControlState(snapshot.address);
        if(at==plan.midiEvents.end())break;
        if(at->channel!=source.channel)continue;
        if(!dispatchMidiPlayback(plugin,plan,*at) || plugin.takeProcessingError())return false;
        auto state=at->kind==2?std::vector<std::uint8_t>{}:plugin.midiControlState(at->address);
        checkpoints[at->address.channel].push_back({std::size_t(at-plan.midiEvents.begin())+1,at->address,std::move(state)});
    }
    source.restartControllers=std::move(checkpoints);
    return true;
}
PlaybackQueueResult AudioEngine::queueCompiledPlayback(std::unique_ptr<PlaybackPlanUpdate> &update,std::uint64_t generation){
    if(pendingSourceHistoryGrowth_.load(std::memory_order_acquire))return PlaybackQueueResult::Busy;
    reclaimSourceHistoryGrowth();
    if(effectReplacementPending() || programOriginRestartPending() ||
       programDelayChangeMask_.load(std::memory_order_acquire))return PlaybackQueueResult::Busy;
    const auto restart=sourceRestartRequest_.load(std::memory_order_acquire);
    if(restart>=0 && hasPreparedProgramSource(std::size_t(restart)))return PlaybackQueueResult::Busy;
    if(auto *retired=retiredPlan_.exchange(nullptr,std::memory_order_acq_rel)){reclaimPlaybackUpdate(retired,true);planUpdateBusy_.store(false,std::memory_order_release);}
    if(generation!=playbackGeneration() || !update || update->bindings!=playbackBindings_)return PlaybackQueueResult::Stale;
    if(update->sourceMask&restartNeedsNativeStopMask_.load(std::memory_order_acquire))return PlaybackQueueResult::Busy;
    if(update->loopRangeEdit && (!update->loopPublication || programSourceMask()!=update->rebuiltLoopProgramMask ||
       midiLoopRecording_.load(std::memory_order_relaxed)))return PlaybackQueueResult::Unsafe;
    if(update->futureTempoEdit){
        const auto programs=programSourceMask();
        update->loopBoundary=loopEnabled() && !update->retimeAtPlayhead;
        if(!update->loopPublication || programs!=update->rebuiltLoopProgramMask ||
           (programs && update->loopBoundary==update->linearProgramReplacement) ||
           midiLoopRecording_.load(std::memory_order_relaxed))
            return PlaybackQueueResult::Unsafe;
        if(update->loopBoundary || update->retimeAtPlayhead)
            update->automationTailFrames=std::max(update->automationTailFrames,latency_-masterLimiterLatency_);
        if(!update->loopBoundary && !update->loopRangeTempo.empty())return PlaybackQueueResult::Unsafe;
        if(update->linearProgramReplacement && linearPlaybackRestartPending()){
            if(!update->programLoop)return PlaybackQueueResult::Busy;
            update->programLoop->reject();
            return PlaybackQueueResult::Stale;
        }
        for(const auto &entry:update->loopRangeTempo){
            const auto *sampler=entry.channel<instruments_.size()?
                dynamic_cast<const SamplerInstrument *>(instruments_[entry.channel].get()):nullptr;
            if(!sampler || !sampler->canAdoptTempoTimeline(static_cast<const SamplerInstrument &>(*entry.preparation)))
                return PlaybackQueueResult::Unsafe;
        }
    }
    if(update->requiredSf2RepeatRestore && (!update->sf2Restore ||
       (update->requiredSf2RepeatRestore&~update->sf2Restore->mask())))return PlaybackQueueResult::Unsafe;
    for(std::size_t bus=0;bus<update->requiredEffects.size();++bus)for(unsigned slot=0;slot<8;++slot)
        if((update->requiredEffects[bus]&(1u<<slot)) && !effect(bus,slot))return PlaybackQueueResult::Unsafe;
    std::uint64_t preparedLimiters=0;for(std::size_t bus=0;bus<busCount_;++bus)if(busEffects_[bus].hasPreparedLimiter())preparedLimiters|=std::uint64_t(1)<<bus;
    if(update->lookaheadChangeMask>>busCount_)return PlaybackQueueResult::Unsafe;
    for(std::size_t bus=0;bus<33;++bus)if((update->lookaheadChangeMask&(std::uint64_t(1)<<bus)) && !canUpdateLimiterLookahead(bus,update->requestedLookahead[bus]))return PlaybackQueueResult::Unsafe;
    if(update->requiredLimiterMask&~preparedLimiters)return PlaybackQueueResult::Unsafe;
    std::uint32_t sourceMask=0;
    auto replacementHistory=primaryHistory_;
    for(const auto &source:update->sources){
        if(source.channel>=32 || source.channel>=preparedChannels_.size())return PlaybackQueueResult::Unsafe;
        const auto bit=std::uint32_t(1)<<source.channel;
        if(sourceMask&bit)return PlaybackQueueResult::Unsafe;
        sourceMask|=bit;
        if(update->crossfadeSourceMask()&bit)
            replacementHistory.replaceSource(source.channel,source.delayHistoryBytes);
    }
    if(replacementHistory.bytes>primaryHistoryByteBudget)return PlaybackQueueResult::Unsafe;
    if(sourceMask!=update->sourceMask || (update->replaySourceMask&~sourceMask))return PlaybackQueueResult::Unsafe;
    const auto loopReplacement=update->programSourceReplacementMask;
    const bool linearReplacement=update->linearProgramReplacement;
    if(linearReplacement && ((!loopReplacement && !update->createdLoopProgramMask && !update->futureTempoEdit) ||
       !update->loopPublication))
        return PlaybackQueueResult::Unsafe;
    if(loopReplacement && ((!update->loopBoundary && !linearReplacement) || !update->loopPublication ||
       sourceMask!=(loopReplacement|(linearReplacement?update->replaySourceMask:0)) ||
       (loopReplacement&~update->rebuiltLoopProgramMask)))return PlaybackQueueResult::Unsafe;
    if(update->replaySourceMask){
        if(!update->adoptionTime || update->loopBoundary || !update->replacementMidi)return PlaybackQueueResult::Unsafe;
        for(const auto &source:update->sources)if(update->replaySourceMask&(std::uint32_t(1)<<source.channel)){
            if(!supportsSourceReplay(preparedChannels_[source.channel],source.descriptor) ||
               !supportsSourceReplay(source.instrument.get()) || source.native ||
               !source.replayFrame || (!update->retimeAtPlayhead && *source.replayFrame!=update->adoptionTime->frame))
                return PlaybackQueueResult::Unsafe;
            const auto *sampler=dynamic_cast<const SamplerInstrument *>(source.instrument.get());
            if(linearReplacement && (!sampler || !sampler->tempoPreparationCapacity()))return PlaybackQueueResult::Unsafe;
            if(update->futureTempoEdit){
                const auto *previous=dynamic_cast<const SamplerInstrument *>(instruments_[source.channel].get());
                if(!previous || !sampler || !previous->canAdoptTempoTimeline(*sampler))return PlaybackQueueResult::Unsafe;
            }
            if(!offline_ && sampler && !sampler->realtimeStreamingReady())return PlaybackQueueResult::Unsafe;
        }
    }
    if(planUpdateBusy_.load(std::memory_order_acquire) || outputRouteFadeMask_.load(std::memory_order_acquire) ||
       auxiliaryRouteFading_.load(std::memory_order_acquire))return PlaybackQueueResult::Busy;
    std::uint32_t routeMask=0;
    for(auto &routes:update->outputRoutes){
        if(!routes.audioAdditionalPorts.empty()){
            routes.resolved.resize(routes.resolved.size()-routes.audioAdditionalPorts.size());
            routes.audioAdditionalPorts.clear();
        }
        routes.additionalDelays.clear();
        routes.addedHistoryBytes=0;
        if(routes.channel>=preparedChannels_.size() || routes.channel>=32 || routes.resolved.empty() || routes.resolved.size()>32)return PlaybackQueueResult::Unsafe;
        const auto bit=std::uint32_t(1)<<routes.channel;
        if((routeMask|(sourceMask&~loopReplacement))&bit)return PlaybackQueueResult::Unsafe;
        routeMask|=bit;
        const auto *source=renderInstrument(routes.channel);
        if(!source || routes.resolved.size()!=source->outputBusCount())return PlaybackQueueResult::Unsafe;
        const auto baseCount=routes.resolved.size();
        routes.additionalPorts=additionalOutputPorts_[routes.channel];
        const auto oldAdditionalCount=routes.additionalPorts.size();
        if(!routes.documentVst3Identities.empty() && source->usesPreparedProgramReceivers()){
            for(const auto &port:source->unassignedOutputBusInfo()){
                const auto identity=vst3OutputIdentity(port);
                if(std::find(routes.documentVst3Identities.begin(),routes.documentVst3Identities.end(),identity)==routes.documentVst3Identities.end() ||
                   std::find(routes.additionalPorts.begin(),routes.additionalPorts.end(),identity)!=routes.additionalPorts.end())continue;
                if(baseCount+routes.additionalPorts.size()>=32)return PlaybackQueueResult::Unsafe;
                routes.additionalPorts.push_back(identity);
            }
        }
        const auto added=routes.additionalPorts.size()-oldAdditionalCount;
        if(added){
            if(loopReplacement&bit)return PlaybackQueueResult::Unsafe;
            if(source->latencyFrames()>sourceLatencyBudget_)return PlaybackQueueResult::Unsafe;
            const auto delay=sourceLatencyBudget_-source->latencyFrames()+update->sourceLatencyGrowth;
            const auto capacity=latencyHistoryCapacity(delay,primaryHistoryReserveFrames);
            routes.addedHistoryBytes=std::uint64_t(capacity)*2*sizeof(float)*added;
            replacementHistory.replaceSource(routes.channel,replacementHistory.sourceBytes[routes.channel]+routes.addedHistoryBytes);
            if(replacementHistory.bytes>primaryHistoryByteBudget)return PlaybackQueueResult::Unsafe;
            routes.additionalDelays.resize(added);
            for(auto &line:routes.additionalDelays)line.prepare(delay,capacity);
        }
        for(const auto &identity:routes.additionalPorts){
            const auto found=std::find(routes.documentVst3Identities.begin(),routes.documentVst3Identities.end(),identity);
            routes.resolved.push_back(found==routes.documentVst3Identities.end()?-1:
                routes.document[std::size_t(found-routes.documentVst3Identities.begin())]);
        }
        routes.audioAdditionalPorts=routes.additionalPorts;
        for(const auto target:routes.resolved)if(target<followChannelMixer || target>=int(busCount_))return PlaybackQueueResult::Unsafe;
    }
    std::array<std::uint32_t,33> auxiliarySlots{};
    for(const auto &patch:update->auxiliarySources){
        if(patch.bus>=busCount_ || patch.slot>=effects_[patch.bus].size() || patch.slot>=8 || !effects_[patch.bus][patch.slot])return PlaybackQueueResult::Unsafe;
        if(auxiliarySlots[patch.bus]&(1u<<patch.slot))return PlaybackQueueResult::Unsafe;
        auxiliarySlots[patch.bus]|=1u<<patch.slot;
        for(const auto &target:patch.targets){
            if(!auxiliaryInputs_ || target.source<0 || target.source>=int(busCount_))return PlaybackQueueResult::Unsafe;
            const auto &routes=auxiliaryInputs_->routes[patch.bus][patch.slot];
            if(std::none_of(routes.begin(),routes.end(),[&](const auto &route){return route.input==target.input;}))return PlaybackQueueResult::Unsafe;
        }
    }
    if(livePrograms_ && (update->sourceMask&(std::uint32_t(1)<<liveProgramsChannel_)) &&
       (!update->liveProgramRouting ||
        update->liveProgramRouting->epoch!=inputParameterEpoch_.load(std::memory_order_acquire)))return PlaybackQueueResult::Unsafe;
    if(update->requiresUnchangedPrefix && update->midi!=playbackMidi_)return PlaybackQueueResult::Stale;
    const bool tempoAtLoop=update->futureTempoEdit && update->loopBoundary;
    if(const auto at=position();update->requiresUnchangedPrefix && !tempoAtLoop && !update->retimeAtPlayhead &&
       (at>update->safeUntil || (at==update->safeUntil && !update->sourceOnsetBoundary)))
        return PlaybackQueueResult::Unsafe;
    if(update->loopPublication && ((!update->loopBoundary && !linearReplacement && !update->hasGuardedNativeUpdate() && !update->futureMidiPublication) ||
       update->loopPublication->phase()!=LoopPlaybackPublication::Phase::Queued))return PlaybackQueueResult::Unsafe;
    if(update->hasTimedTempoOnsets()){
        if(!update->adoptionTime || update->adoptionTime->frame>=update->safeUntil)return PlaybackQueueResult::Unsafe;
        for(const auto &entry:update->tempoLoopOnsets)
            if(!entry.batch || entry.channel>=preparedChannels_.size() ||
               preparedChannels_[entry.channel].kind!="sampler" || !preparedChannels_[entry.channel].sampler.tempoSync)
                return PlaybackQueueResult::Unsafe;
    }
    const bool armPreparedLoop=update->activatesPreparedLoop();
    if(armPreparedLoop && *update->loopActivationToken!=loopModeToken())return PlaybackQueueResult::Unsafe;
    if(update->loopBoundary && ((!loopEnabled() && !armPreparedLoop) ||
        (!update->loopPublication && !midiLoopRecording_.load(std::memory_order_relaxed))))return PlaybackQueueResult::Unsafe;
    if(planRejected_.load(std::memory_order_acquire))return PlaybackQueueResult::Unsafe;
    if(planUpdateBusy_.load(std::memory_order_acquire) || outputRouteFadeMask_.load(std::memory_order_acquire) || auxiliaryRouteFading_.load(std::memory_order_acquire))return PlaybackQueueResult::Busy;
    if(programSources_ && programSources_->loopUpdateDraining())return PlaybackQueueResult::Busy;
    if(loopReplacement && !canGrowSourceLatency(update->sourceLatencyGrowth))
        return prepareSourceHistoryGrowth(update->sourceLatencyGrowth)?PlaybackQueueResult::Busy:PlaybackQueueResult::Unsafe;
    const auto programMask=programSources_?programSources_->mask():0;
    if(update->replacementBindings && !update->loopBoundary){
        // The control owner validates newly bound parameters against live
        // metadata. Never probe a plug-in or grow a Read array in render().
        if(sourceMask || update->rebuiltLoopProgramMask || update->replacementBindings->plugins.size()<=playbackBindings_->plugins.size())
            return PlaybackQueueResult::Unsafe;
        for(std::size_t i=playbackBindings_->plugins.size();i<update->replacementBindings->plugins.size();++i){
            const auto &binding=update->replacementBindings->plugins[i];
            if(binding.channel==SIZE_MAX){
                if(!effectAutomationParameter(binding.bus,binding.slot,binding.parameter))return PlaybackQueueResult::Unsafe;
            }else if(binding.channel>=instruments_.size() || binding.channel>=32 ||
                     (programMask&(std::uint32_t(1)<<binding.channel)) ||
                     !instruments_[binding.channel]->supportsParameterAutomation(binding.parameter))return PlaybackQueueResult::Unsafe;
        }
    }
    if(update->loopRangeEdit || update->futureTempoEdit){
        std::uint32_t mapped=0;
        for(const auto &snapshot:update->plan.loopMidi)if(snapshot.state.empty() &&
            !(programMask&(std::uint32_t(1)<<snapshot.channel))){
            if(snapshot.channel>=preparedChannels_.size() || preparedChannels_[snapshot.channel].kind!="vst3")
                return PlaybackQueueResult::Unsafe;
            mapped|=std::uint32_t(1)<<snapshot.channel;
        }
        if(mapped){
            for(auto remaining=mapped;remaining;remaining&=remaining-1){
                const auto channel=std::countr_zero(remaining);
                if(!prepareMappedLoopState(update->plan,channel,*instruments_[channel]))return PlaybackQueueResult::Unsafe;
            }
            auto midi=std::make_shared<PreparedMidiPlayback>(*update->replacementMidi);
            midi->loop=update->plan.loopMidi;
            update->replacementMidi=std::move(midi);
        }
    }
    const auto ordinaryFutureMidiMask=update->futureMidiMask&~programMask;
    if(ordinaryFutureMidiMask){
        const auto firstFrame=update->loopBoundary?update->plan.loopStart:update->safeUntil;
        std::array<MidiCCCapabilities,32> capabilities{};
        for(std::size_t i=0;i<instruments_.size();++i)
            if(ordinaryFutureMidiMask&(std::uint32_t(1)<<i))capabilities[i]=instruments_[i]->midiCCCapabilities();
        for(const auto &event:update->plan.midiEvents)
            if((ordinaryFutureMidiMask&(std::uint32_t(1)<<event.channel)) &&
               event.frame>=firstFrame && event.kind==0 && event.messageKind==MidiControlKind::Controller &&
               isLivePluginPerformanceController(event.controller) &&
               !capabilities[event.channel].supports(event.address.channel,event.controller))return PlaybackQueueResult::Unsafe;
    }
    if(update->loopBoundary && update->futureMidiPublication){
        std::uint32_t encode=0;
        for(const auto &snapshot:update->plan.loopMidi)if(snapshot.state.empty())
            encode|=(std::uint32_t(1)<<snapshot.channel)&ordinaryFutureMidiMask&~update->createdLoopProgramMask;
        if(encode){
            for(std::size_t i=0;i<instruments_.size();++i)if((encode&(std::uint32_t(1)<<i)) &&
                !prepareMappedLoopState(update->plan,i,*instruments_[i]))return PlaybackQueueResult::Unsafe;
            auto replacement=std::make_shared<PreparedMidiPlayback>(*update->replacementMidi);
            replacement->loop=update->plan.loopMidi;
            update->replacementMidi=std::move(replacement);
        }
    }
    if(update->loopBoundary){const auto target=update->unchangedLoopProgramMask|update->rebuiltLoopProgramMask;
        if((programMask&~target) || update->createdLoopProgramMask!=(target&~programMask))return PlaybackQueueResult::Unsafe;
    }
    if(programMask && (!update->programReplay || !update->requiresUnchangedPrefix ||
       (((update->sourceMask&~loopReplacement)|update->midiControlMask)&programMask)))return PlaybackQueueResult::Unsafe;
    if(loopReplacement&~programMask)return PlaybackQueueResult::Unsafe;
    auto claimSources=[&]{
        for(auto &source:update->sources)if(source.native && !source.instrument){
            if(source.native->owner!=std::this_thread::get_id() ||
               source.native->phase.load(std::memory_order_acquire)!=PreparedPluginSource::Phase::Ready ||
               source.native->claimed || !source.native->owned)
                throw std::runtime_error("Native source no longer available for publication");
        }
        for(auto &source:update->sources)if(source.native && !source.instrument)source.instrument=source.native->claim();
        for(auto &source:update->sources)if(!source.manualMirror && (isPluginKind(source.descriptor.kind)))
            source.manualMirror=PreparedProgramPosition::manualMirror(source.channel,*source.instrument,sampleRate_);
    };
    // A newly created replay pool needs the same Read policy as the
    // bindings published with it, even if lanes moved or were added.
    const auto automationReadFor=[this](const auto &next){
        for(std::size_t j=0;j<playbackBindings_->plugins.size();++j){
            const auto &old=playbackBindings_->plugins[j];
            if(next.channel==old.channel && next.bus==old.bus && next.slot==old.slot && next.parameter==old.parameter)
                return pluginAutomationReads_[j].load(std::memory_order_relaxed);
        }
        return true;
    };
    if(update->rebuiltLoopProgramMask){
        const auto rebuilt=update->rebuiltLoopProgramMask,unchanged=update->unchangedLoopProgramMask;
        if((!update->loopBoundary && !linearReplacement) || !programSources_ ||
           (unchanged && (linearReplacement || rebuilt!=loopReplacement || (unchanged&(~programMask|rebuilt)))) ||
           (linearReplacement?((rebuilt&~programMask)!=update->createdLoopProgramMask):
               (programMask&~(rebuilt|unchanged))))
            return PlaybackQueueResult::Unsafe;
        const auto clock=renderCursor_->read();
        if(!clock || (armPreparedLoop && clock->loop))return armPreparedLoop?PlaybackQueueResult::Busy:PlaybackQueueResult::Unsafe;
        if(clock->loop==(linearReplacement || armPreparedLoop) || (!linearReplacement &&
           (clock->loopEnd<=clock->loopStart || update->plan.loopEnd<=update->plan.loopStart ||
            (!(update->loopRangeEdit || update->futureTempoEdit) &&
             (clock->loopStart!=update->plan.loopStart || clock->loopEnd!=update->plan.loopEnd)))))
            return PlaybackQueueResult::Unsafe;
        const auto linearEnd=std::min(update->plan.length,update->previousLinearEnd);
        if(linearReplacement){
            for(const auto &entry:update->tempoLoopOnsets)
                if(!entry.batch || entry.channel>=preparedChannels_.size() ||
                   !preparedChannels_[entry.channel].sampler.tempoSync || preparedChannels_[entry.channel].kind!="sampler")
                    return PlaybackQueueResult::Unsafe;
            const auto deadline=std::min(linearEnd,update->safeUntil);
            if(!clock->accepting || clock->mode!=PlaybackCursorMode::Playing)return PlaybackQueueResult::Busy;
            if(!update->adoptionTime){
                const auto period=std::max<std::uint64_t>(clock->callbackFrames,64);
                const auto lead=update->createdLoopProgramMask?4*period:linearProgramPreparationLead(*clock);
                if(clock->frame>=deadline || lead>=deadline-clock->frame)return PlaybackQueueResult::Unsafe;
                const auto frame=update->createdLoopProgramMask?((deadline-1)/period)*period:clock->frame+lead;
                if(frame<=clock->frame || frame-clock->frame<lead)return PlaybackQueueResult::Unsafe;
                update->adoptionTime=PlaybackPlanUpdate::AdoptionTime{*clock,frame};
            }else if(clock->epoch!=update->adoptionTime->anchor.epoch || clock->frame>=update->adoptionTime->frame)
                return PlaybackQueueResult::Stale;
            if(update->adoptionTime->frame>=deadline)return PlaybackQueueResult::Unsafe;
        }
        // Every outgoing plugin must drain before this loop wraps again.
        const auto span=linearReplacement?linearEnd-update->adoptionTime->frame:update->plan.loopEnd-update->plan.loopStart;
        for(std::size_t i=0;i<instruments_.size() && i<32;++i)if(update->rebuiltLoopProgramMask&(std::uint32_t(1)<<i)){
            const auto *source=programSources_->source(i);
            if(!source)source=instruments_[i].get();
            if(source->latencyFrames()>span)return PlaybackQueueResult::Unsafe;
        }
        for(const auto &source:update->sources)if(loopReplacement&(std::uint32_t(1)<<source.channel)){
            if(!source.instrument && !source.native)return PlaybackQueueResult::Unsafe;
            if((source.instrument?source.instrument->latencyFrames():source.native->latency)>span)
                return PlaybackQueueResult::Unsafe;
        }
        if(!update->programLoop){std::array<IInstrument *,32> origins{};for(std::size_t i=0;i<instruments_.size();++i)origins[i]=instruments_[i].get();
            std::array<std::vector<std::pair<std::uint32_t,bool>>,32> reads;
            for(std::size_t i=0;i<update->plan.pluginAutomation.size();++i){
                const auto &curve=update->plan.pluginAutomation[i];
                if(!curve.isEffect() && (update->createdLoopProgramMask&(std::uint32_t(1)<<curve.channel))){
                    reads[curve.channel].emplace_back(curve.parameter,automationReadFor(curve));
                }
            }
            if(loopReplacement){
                claimSources();
                auto descriptors=preparedChannels_;
                for(const auto &source:update->sources)if(loopReplacement&(std::uint32_t(1)<<source.channel)){
                    descriptors[source.channel]=source.descriptor;
                    origins[source.channel]=source.instrument.get();
                }
                update->programLoop=programSources_->prepareLoopUpdate(update->programReplay,update->programReplayPrefix,
                    descriptors,origins,reads,loopReplacement,linearReplacement?
                        std::optional{update->adoptionTime->frame}:std::nullopt,
                    update->rebuiltLoopProgramMask,sourceLatencyBudget_+update->sourceLatencyGrowth);
            }else update->programLoop=programSources_->prepareLoopUpdate(
                update->programReplay,update->programReplayPrefix,preparedChannels_,origins,reads,0,
                linearReplacement?std::optional{update->adoptionTime->frame}:std::nullopt,
                update->rebuiltLoopProgramMask,sourceLatencyBudget_,armPreparedLoop,linearReplacement && update->futureTempoEdit);
        }
        if(!update->programLoop)return loopReplacement?PlaybackQueueResult::Unsafe:PlaybackQueueResult::Busy;
        if(update->programLoop->rejected())return PlaybackQueueResult::Unsafe;
        if(loopReplacement && !linearReplacement && mixerBusObserver_){
            if(const auto slots=update->programLoop->unstartedLastPosition(); slots &&
               mixerBusObserver_->deferLastLoopSourcePosition(loopReplacement,slots->first,slots->second))
                return PlaybackQueueResult::Busy;
        }
        const bool ready=programSources_->pumpLoopUpdate(*update->programLoop);
        if(update->futureTempoEdit && linearReplacement && programSources_->tempoReplayOutdated(*update->programLoop)){
            update->programLoop->reject();
            return PlaybackQueueResult::Stale;
        }
        if(!ready)return PlaybackQueueResult::Busy;
        for(std::size_t i=0;i<instruments_.size();++i)if(update->createdLoopProgramMask&(std::uint32_t(1)<<i)){
            auto *source=programSources_->stagedLoopSource(*update->programLoop,i);
            if(!source || source->latencyFrames()!=instruments_[i]->latencyFrames())return PlaybackQueueResult::Unsafe;
        }
    }
    if(update->adoptionTime){
        const auto &time=*update->adoptionTime;const auto &anchor=time.anchor;
        const auto current=renderCursor_->read();
        if(time.preparedTempoOnsetsThrough && (!current || !retargetPreparedTempoOnsets(*update,*current)))
            return PlaybackQueueResult::Stale;
        const auto target=time.restartTransportFrame?time.restartTransportFrame:time.frame;
        if(!current || !anchor.accepting || anchor.mode!=PlaybackCursorMode::Playing ||
            current->mode!=PlaybackCursorMode::Playing ||
            !adoptionFollowsClock(time,current->epoch,current->transportIteration,current->frame) ||
            current->generation!=generation || anchor.generation!=generation ||
            current->sampleRate!=anchor.sampleRate ||
            current->loop!=anchor.loop || loopEnabled()!=anchor.loop ||
            current->loopStart!=anchor.loopStart || current->loopEnd!=anchor.loopEnd ||
            (update->sf2Restore && !update->sf2Restore->replayAvailable(*current)) ||
            ((current->replayMask&update->replaySourceMask)!=update->replaySourceMask) ||
            update->conflictsWithLiveControls(sourcePreviewControlMask_.load(std::memory_order_acquire),
                untrackedAuditionMask_.load(std::memory_order_acquire)) ||
            current->frame+(time.restartTransportFrame?current->transportIteration:0)>target ||
            (!time.restartTransportFrame && time.frame==anchor.frame && current->consumed!=anchor.consumed))
            return PlaybackQueueResult::Stale;
        if(update->loopBoundary || (!time.restartTransportFrame && time.frame<anchor.frame) ||
            (anchor.loop && time.frame>=anchor.loopEnd))return PlaybackQueueResult::Unsafe;
    }
    // Changing SF2 velocity may select a different sample layer. A gate
    // edit alone cannot recreate an onset the transport has already passed.
    if(update->hasMidiGateEdits && update->midiControlMask){
        const auto at=update->adoptionTime?update->adoptionTime->frame:position();
        const auto restored=update->sf2Restore?update->sf2Restore->mask():0u;
        for(const auto &delta:update->deltas){
            const auto &on=delta.before.on;
            if(delta.midiGateEdit && on.id && delta.after.on.id && on.frame<at &&
               on.velocity!=delta.after.on.velocity && on.channel<32 &&
               ((update->midiControlMask&~restored)&(std::uint32_t(1)<<on.channel)) &&
               preparedChannels_[on.channel].kind=="sf2")return PlaybackQueueResult::Unsafe;
        }
    }
    const bool jointSf2Swap=!linearReplacement && sourceMask && update->midiControlMask;
    if(linearReplacement || jointSf2Swap)for(std::size_t i=0;i<preparedChannels_.size();++i)
        if((update->midiControlMask&(std::uint32_t(1)<<i)) && preparedChannels_[i].kind=="sf2" &&
           !update->sf2Restore)return PlaybackQueueResult::Unsafe;
    if(update->sf2Restore){
        const auto mask=update->sf2Restore->mask();
        if(!mask || !update->adoptionTime || !update->sf2Restore->matches(*update->adoptionTime) || !update->sf2Restore->compatible(*update) ||
           update->loopBoundary || (jointSf2Swap && ((sourceMask&mask) || update->replaySourceMask ||
               std::any_of(update->sources.begin(),update->sources.end(),[](const auto &source){return bool(source.native);}))) ||
           update->adoptionTime->frame>=update->safeUntil ||
           (!linearReplacement && update->safeUntil-update->adoptionTime->frame<Sf2PreparedRestore::fadeFrames) ||
           !update->requiresUnchangedPrefix || (mask&~update->midiControlMask))
            return PlaybackQueueResult::Unsafe;
        for(const auto &delta:update->deltas)if(!delta.midiGateEdit){
            if(jointSf2Swap && !delta.midiPitchOnly && belongsToSourceSwap(*update,delta))continue;
            const auto channel=delta.after.on.channel;
            if(!delta.midiPitchOnly || channel>=32 || delta.before.on.channel!=channel)return PlaybackQueueResult::Unsafe;
            const auto bit=std::uint32_t(1)<<channel;
            if((mask&bit) && (linearReplacement || (update->sf2ControlHistoryMask&bit)))return PlaybackQueueResult::Unsafe;
        }
        for(std::size_t i=0;i<preparedChannels_.size();++i){const auto bit=std::uint32_t(1)<<i;
            if((mask&bit) && preparedChannels_[i].kind!="sf2")return PlaybackQueueResult::Unsafe;
            if((update->midiControlMask&bit) && preparedChannels_[i].kind=="sf2" && !(mask&bit))return PlaybackQueueResult::Unsafe;
        }
        if(preparedChannels_.size()<32 && (std::uint64_t(mask)>>preparedChannels_.size()))return PlaybackQueueResult::Unsafe;
    }
    bool preparedPresetControllers=false;
    for(auto &source:update->sources)if(source.preparePresetControllers){
        auto *incoming=source.instrument?source.instrument.get():source.native->owned.get();
        if(!incoming || !prepareSourceControllerCheckpoints(source,update->plan,*incoming))
            throw std::runtime_error("Replacement VST3 preset cannot restore the arrangement's MIDI controls");
        source.preparePresetControllers=false;
        preparedPresetControllers=true;
    }
    if(preparedPresetControllers){
        auto midi=std::make_shared<PreparedMidiPlayback>(*update->replacementMidi);
        midi->initial=update->plan.midiInitial;
        midi->loop=update->plan.loopMidi;
        update->replacementMidi=std::move(midi);
    }
    claimSources();
    if(programMask && !update->loopBoundary && !linearReplacement){
        update->programNotes=programSources_->prepareNoteUpdate(update->programReplay,update->programReplayPrefix);
        if(!update->programNotes)return PlaybackQueueResult::Unsafe;
        if(position()>=update->safeUntil){update->programNotes->reject();return PlaybackQueueResult::Unsafe;}
    }
    if(update->sf2Restore && !update->sf2Restore->markQueued()){if(update->programNotes)update->programNotes->reject();return PlaybackQueueResult::Unsafe;}
    if(update->replacementBindings){
        if(update->loopBoundary && !update->rebuiltLoopProgramMask && !update->changedEffectBindings)return PlaybackQueueResult::Unsafe;
        update->replacementAutomationReads=std::make_unique<std::atomic<bool>[]>(update->replacementBindings->plugins.size());
        for(std::size_t i=0;i<update->replacementBindings->plugins.size();++i)
            update->replacementAutomationReads[i].store(automationReadFor(update->replacementBindings->plugins[i]),std::memory_order_relaxed);
        automationBindingTransition_.store(true,std::memory_order_release);
    }
    if(loopReplacement && update->loopBoundary){
        const auto cursor=renderCursor_->read();
        if(cursor && cursor->loop)update->loopSourcePublicationIteration=cursor->transportIteration;
    }
    PlanUpdate *empty=nullptr;planUpdateBusy_.store(true,std::memory_order_release);
    if(!pendingPlan_.compare_exchange_strong(empty,update.get(),std::memory_order_release,std::memory_order_relaxed)){
        if(update->sf2Restore)update->sf2Restore->unqueue();
        if(update->programNotes)update->programNotes->reject();
        automationBindingTransition_.store(false,std::memory_order_release);planUpdateBusy_.store(false,std::memory_order_release);return PlaybackQueueResult::Busy;
    }
    update.release();return PlaybackQueueResult::Queued;
}
bool AudioEngine::queuePlaybackUpdate(const Document &before,const Document &after,bool loopBoundary){
    const auto context=playbackCompileContext();auto update=compilePlaybackChange(before,after,context,loopBoundary);
    if(update && update->hasTimedTempoOnsets())try{prepareLinearTempoOnsets(*update,after,context,{});}
    catch(const PlaybackCompileStale &){return false;}
    catch(const SourceLoopWindowMiss &){return false;}
    if(!update || queueCompiledPlayback(update,context.generation)!=PlaybackQueueResult::Queued)return false;
    updateMix(after);return true;
}
static std::shared_ptr<const PreparedMidiPlayback> stoppedMidiPlayback(
    const RenderPlan &plan,const std::vector<std::unique_ptr<IInstrument>> &instruments){
    auto midi=std::make_shared<PreparedMidiPlayback>();
    midi->events=plan.midiEvents;
    midi->initial=plan.midiInitial;
    midi->loop=plan.loopMidi;
    for(std::size_t i=0;i<instruments.size();++i){
        const auto bit=std::uint32_t(1)<<i;
        if(instruments[i]->supportsMidiPitchRetarget())midi->pitchRetargetMask|=bit;
        if(instruments[i]->supportsMidiControlRetarget())midi->controlRetargetMask|=bit;
        const auto caps=instruments[i]->midiVoiceEditCapabilities();
        if(caps&1)midi->gateEditMask|=bit;
        if(caps&2)midi->velocityEditMask|=bit;
        if(caps&4)midi->reconstructMask|=bit;
    }
    return midi;
}
static auto playbackTempoKey(const Document &d){
    return std::tie(d.bpm,d.tempo,d.tempoAutomationEnabled,d.tempoOutsideArrangement);
}
static bool stoppedReceiversMatch(const Document &a,const Document &b,bool allowRefresh,bool retime){
    // updateMix owns the scalar strip controls and the main channel route.
    // Native output assignments, effect wiring and latency still require preparation.
    return std::ranges::equal(a.channels,b.channels,[=](const Channel &x,const Channel &y){
        // A stretched sampler owns its original tempo map and prepared onsets.
        if(retime && x.kind=="sampler" && x.sampler.tempoSync)return false;
        const bool settingsOnly=allowRefresh && x.kind=="sampler" && !x.sampler.tempoSync &&
            !y.sampler.tempoSync && !x.asset.empty() && x.sampler!=y.sampler;
        const auto matches=[&]{
            const bool toneOnly=allowRefresh && x.kind=="sf2" && x.sf2Tone!=y.sf2Tone;
            if(!settingsOnly && !toneOnly)return sameInstrumentSource(x,y);
            auto prior=y;
            if(toneOnly)prior.sf2Tone=x.sf2Tone;
            else prior.sampler=x.sampler;
            return sameInstrumentSource(x,prior);
        };
        return x.id==y.id && matches() && x.pluginOutputRoutes==y.pluginOutputRoutes &&
            x.pluginOutputIds==y.pluginOutputIds && x.vst3OutputIdentities==y.vst3OutputIdentities &&
            x.recordedTakes==y.recordedTakes;
    }) && std::ranges::equal(a.mixer,b.mixer,[](const MixerStrip &x,const MixerStrip &y){
        return x.effects==y.effects && x.sidechain==y.sidechain && x.reverbEnabled==y.reverbEnabled &&
            x.limiterEnabled==y.limiterEnabled && x.limiterLookaheadMs==y.limiterLookaheadMs;
    });
}
static bool stoppedGraphMatches(const Document &a,const Document &b,bool allowRefresh){
    const bool retime=playbackTempoKey(a)!=playbackTempoKey(b);
    return (!retime || allowRefresh) && reusableAutomation(a,b,true,allowRefresh) &&
           stoppedReceiversMatch(a,b,allowRefresh,retime);
}
bool AudioEngine::canExtendStoppedAutomation(const Document &a,const Document &b){
    if(a.automation.size()>b.automation.size() || playbackTempoKey(a)!=playbackTempoKey(b))return false;
    bool changed=false;
    for(std::size_t i=0;i<b.automation.size();++i){
        const auto &lane=b.automation[i];
        if(i<a.automation.size()){
            const auto &old=a.automation[i];
            if(old==lane)continue;
            if(old.id!=lane.id || old.channelId!=lane.channelId || old.parameter!=lane.parameter)return false;
        }
        // Removing, disabling or redirecting a control needs its old baseline
        // restored first. Only admit active targets on unchanged receivers.
        if(!lane.enabled || lane.outsideArrangement || lane.points.empty() ||
           (!pluginAutomationId(lane.parameter) && !eqAutomationTarget(lane.parameter)))return false;
        changed=true;
    }
    return changed && stoppedReceiversMatch(a,b,false,false);
}
bool AudioEngine::sameStoppedPlaybackGraph(const Document &a,const Document &b){
    return stoppedGraphMatches(a,b,false);
}
bool AudioEngine::canRefreshStoppedPlayback(const Document &a,const Document &b){
    return stoppedGraphMatches(a,b,true);
}
static bool reuseStoppedMidiCheckpoints(const RenderPlan &previous,RenderPlan &next,std::span<const Channel> channels){
    if(next.loopStart!=previous.loopStart || next.midiEvents!=previous.midiEvents ||
       !std::ranges::all_of(next.midiEvents,[&](const auto &event){return isBuiltinInstrument(channels[event.channel]);}))return false;
    const auto authored=[](const auto &initial){
        return std::tie(initial.channel,initial.midiChannel,initial.prefix,initial.prefixKillBeat,initial.lazyControlScope);
    };
    if(!std::ranges::equal(next.midiInitial,previous.midiInitial,std::ranges::equal_to{},authored,authored))return false;
    next.midiInitial=previous.midiInitial;
    next.loopMidi=previous.loopMidi;
    next.loopHeld=chaseMidiPlayback(next,next.loopStart,false).notes;
    return true;
}
PlaybackCompileContext AudioEngine::playbackCompileContext() const {
    PlaybackCompileContext result{sampleRate_,playbackGeneration_.load(std::memory_order_relaxed),playbackBindings_,
        sourceRoot_,sourceOverride_,offline_,position(),overrideKind_,overrideAsset_,sourceLatencyBudget_,sourceWorkerExecutable_};
    result.liveArrangementMix=liveArrangementMix_ && !offline_;
    result.bridgeFrames=sourceBridgeFrames_;
    result.primaryHistory=primaryHistory_;
    result.programMask=programSourceMask();
    result.sourcePreviewControlMask=sourcePreviewControlMask_.load(std::memory_order_acquire);
    result.untrackedAuditionMask=untrackedAuditionMask_.load(std::memory_order_acquire);
    result.midi=playbackMidi_;
    // Only the control owner can enqueue a swap. Once the previous one is
    // retired the shared snapshot is stable for this worker submission.
    if(!playbackUpdatePending())result.noteSnapshot=plan_.noteSnapshot;
    result.renderCursor=renderCursor_;
    result.retiredSf2LoopPlans=retiredSf2LoopPlans_;
    for(std::size_t i=0;i<instruments_.size();++i)if(auto *source=renderInstrument(i)) {
        if(result.noteSnapshot && i<result.noteSnapshot->source.channels.size() &&
           sourceMatches(i,result.noteSnapshot->source.channels[i])){
            if(const auto *sf2=dynamic_cast<const Sf2Instrument *>(source)){
                if(result.sf2Defaults.empty())result.sf2Defaults.resize(instruments_.size());
                result.sf2Defaults[i]=sf2->defaultMidiState();
            }
        }
        result.sourceOutputs[i]=source->outputBusInfo();
        if(result.sourceOutputs[i].empty() && source->outputBusCount()==1)
            result.sourceOutputs[i].push_back({0,"Main",2,true,false});
        if(!(result.programMask&(std::uint32_t(1)<<i)))
            checkPedalPlaybackCapabilities(result.pedalPlaybackFallback,*source,i);
    }
    for(std::size_t bus=0;bus<effects_.size();++bus)for(std::size_t slot=0;slot<effects_[bus].size();++slot)
        if(effects_[bus][slot])result.effectInputs[bus][slot]=effects_[bus][slot]->inputBusInfo();
    return result;
}
bool AudioEngine::movableStoppedSource(std::size_t channel,bool sameSlot) const {
    return !offline_ && sourceOverride_.empty() && !playbackUpdatePending() && !pendingPluginRestarts_ &&
        channel<instruments_.size() && channel<preparedChannels_.size() && channel<audioInstruments_.size() &&
        instruments_[channel] && audioInstruments_[channel]==instruments_[channel].get() &&
        !hasPreparedProgramSource(channel) && !plan_.pluginSysEx && !livePrograms_ &&
        (sameSlot ? (!nativeTouchReads_[channel].load() && programSources_ && programSources_->manualMirrorEpoch(channel))
                  : std::ranges::none_of(plan_.pluginAutomation,[channel](const auto &lane){
                        return !lane.isEffect() && lane.channel==channel;
                    }));
}
static bool samePluginRoute(const Channel &a,const Channel &b) {
    return std::tie(a.id,a.kind,a.asset,a.bank,a.preset,a.pluginOutputRoutes,a.pluginOutputIds,a.vst3OutputIdentities)==
           std::tie(b.id,b.kind,b.asset,b.bank,b.preset,b.pluginOutputRoutes,b.pluginOutputIds,b.vst3OutputIdentities);
}
static bool interchangeableReceivers(const IInstrument &a,const IInstrument &b,bool allowPatternSlot=false) {
    // A local receiver can only trade places with an inert PAT layout.
    // Never adopt a second SDK object or transfer it to another control owner.
    const bool slot=allowPatternSlot && isPatternSourceSlot(&b);
    if(slot){
        if(!isolatedSchedulingFlags(a) && !canShareDirectVst2Transport(a) &&
           !canShareDirectVst3Transport(a))return false;
    }else if(!isolatedSchedulingFlags(a) || !isolatedSchedulingFlags(b))return false;
    return a.latencyFrames()==b.latencyFrames() && a.mpeOutputConfiguration()==b.mpeOutputConfiguration() &&
        a.outputBusCount()==b.outputBusCount() &&
        std::ranges::equal(a.outputBusInfo(),b.outputBusInfo(),[](const auto &x,const auto &y){
            return std::tie(x.id,x.name,x.channels,x.main,x.stableId)==std::tie(y.id,y.name,y.channels,y.main,y.stableId);
        });
}
bool AudioEngine::canExchangeStoppedSource(const AudioEngine &other, std::size_t channel) const {
    // A save can change pluginState while the parked receiver retains its old
    // snapshot. The caller selects which receiver owns the current preset.
    return movableStoppedSource(channel) && other.movableStoppedSource(channel) &&
        playbackTimingMatches(other.sampleRate_,other.sourceBridgeFrames_) &&
        sourceWorkerExecutable_==other.sourceWorkerExecutable_ && sourceRoot_==other.sourceRoot_ &&
        samePluginRoute(preparedChannels_[channel],other.preparedChannels_[channel]) &&
        (preparedChannels_[channel].kind=="sf2"
            ? isPatternSourceSlot(other.instruments_[channel].get()) &&
              dynamic_cast<Sf2Instrument *>(instruments_[channel].get()) &&
              sameInstrumentSource(preparedChannels_[channel],other.preparedChannels_[channel])
            : isPluginKind(preparedChannels_[channel].kind) &&
              interchangeableReceivers(*instruments_[channel],*other.instruments_[channel],true));
}
IInstrument *AudioEngine::retainedInsertSource(const Document &d,const std::string &id,
        const std::filesystem::path &root,const std::filesystem::path &worker,bool allowMoved) const {
    return retainedSource(d,id,root,worker,allowMoved?RetainMode::AllowMove:RetainMode::Fixed);
}
IInstrument *AudioEngine::retainedSource(const Document &d,const std::string &id,
        const std::filesystem::path &root,const std::filesystem::path &worker,RetainMode mode) const {
    const bool allowMoved=mode==RetainMode::AllowMove;
    const bool exact=mode==RetainMode::PitchSibling;
    if(exact && (!playbackBindings_ || position_ || renderedFrames_ || !programSources_ ||
                 programSourceMask() || livePrograms_ || plan_.pluginSysEx || sourceTransition_ ||
                 automationTransition_ || effectControlToken_.load() || automationBindingTransition_.load()))return nullptr;
    if(offline_ || !sourceOverride_.empty() || worker!=sourceWorkerExecutable_ ||
       playbackUpdatePending() || pendingPluginRestarts_ || sourceRoot_!=std::filesystem::absolute(root))return nullptr;
    for(std::size_t index=0;index<d.channels.size();++index){
        const auto &channel=d.channels[index];
        if(channel.id!=id)continue;
        // Deleting an earlier row changes the index but not the receiver.
        // Check the *old* slot for automation, program and restart ownership.
        const auto i=allowMoved?std::size_t(std::ranges::find(preparedChannels_,id,&Channel::id)-preparedChannels_.begin()):index;
        // An unchanged SoundFont is also independent of the score timeline.
        // Samplers can hold a document-specific streaming plan and stay excluded.
        if((!isPluginKind(channel.kind) && channel.kind!="sf2") || !movableStoppedSource(i,exact) ||
           !sourceMatches(i,channel) || !samePluginRoute(preparedChannels_[i],channel) ||
           instruments_[i]->processingSuspendedForRestart())return nullptr;
        return instruments_[i].get();
    }
    for(std::size_t bus=0;bus<d.mixer.size();++bus){
        const auto &chain=d.mixer[bus].effects;
        for(std::size_t slot=0;slot<chain.size();++slot){
            if(chain[slot].id!=id)continue;
            std::size_t b=bus,s=slot;
            if(allowMoved){
                for(b=0;b<preparedEffects_.size();++b){
                    const auto &old=preparedEffects_[b];
                    const auto it=std::ranges::find(old,id,&PluginSlot::id);
                    if(it!=old.end()){s=std::size_t(it-old.begin());break;}
                }
            }
            if(b>=preparedEffects_.size() || s>=preparedEffects_[b].size())return nullptr;
            auto *fx=s<effects_[b].size()?effects_[b][s].get():nullptr;
            if(!fx || !chain[slot].enabled || chain[slot]!=preparedEffects_[b][s] ||
               audioEffects_[b][s]!=fx || fx->processingSuspendedForRestart())return nullptr;
            if(exact){
                if(effectTouchReads_[b][s].load())return nullptr;
                const auto &reads=effectAutomationReads_[b][s];
                for(std::size_t i=0;i<reads.parameters.size();++i)
                    if(reads.values[i].temporaryLatencyApplied || reads.values[i].appliedLive.load()>=0)return nullptr;
            }else if(std::ranges::any_of(plan_.pluginAutomation,[&](const auto &lane){
                return lane.isEffect() && lane.bus==b && lane.slot==s;
            }))return nullptr;
            return fx;
        }
    }
    return nullptr;
}
bool AudioEngine::reuseStoppedPatternEffect(const Document &before,std::size_t bus,std::size_t slot,
        const PluginSlot &next,const std::filesystem::path &root,const std::filesystem::path &worker) {
    if(!next.enabled || bus>=before.mixer.size() || slot>=before.mixer[bus].effects.size())
        return false;
    const auto &previous=before.mixer[bus].effects[slot];
    if(previous.id!=next.id || previous.asset!=next.asset || previous.index!=next.index ||
       previous.inputRoutes!=next.inputRoutes)return false;
    auto *fx=retainedInsertSource(before,next.id,root,worker);
    if(!fx || fx!=effect(bus,slot))return false;
    if(previous.state==next.state)return true;
    if(worker.empty() || !isolatedSchedulingFlags(*fx))return false;
    if(next.state.empty())return false;
    // Only the parked copy is writable. Disqualify a partial restore from
    // reuse even if the subsequent rebuild fails. prepare() rebinds the
    // timeline, sidechains and latency before this receiver can run again.
    auto &descriptor=preparedEffects_[bus][slot];
    descriptor.id.clear();
    try{
        restorePluginState(*fx,next.state);
        if(fx->processingSuspendedForRestart())return false;
        descriptor.state=next.state;
        descriptor.id=next.id;
        return true;
    }catch(const std::exception &){return false;}
}
bool AudioEngine::keepStoppedSourceForInsert(std::size_t i,const Channel &channel,InitialGraphPlugin &prepared,
                                             const std::filesystem::path &root,const std::filesystem::path &worker) {
    if(!prepared.source || prepared.id!=channel.id || !movableStoppedSource(i) || !sourceMatches(i,channel) ||
       !samePluginRoute(preparedChannels_[i],channel) || sourceWorkerExecutable_!=worker ||
       sourceRoot_!=std::filesystem::absolute(root) || !interchangeableReceivers(*instruments_[i],*prepared.source))
        return false;
    // The fresh preload stays in the outgoing graph. Both graphs have a
    // valid receiver even if preparation of a later channel fails.
    instruments_[i].swap(prepared.source);
    if(liveProgramOrigins_[i])liveProgramOrigins_[i].swap(prepared.inputOrigin);
    audioInstruments_[i]=instruments_[i].get();
    return true;
}
void AudioEngine::exchangeStoppedSources(AudioEngine &other, std::uint32_t mask) noexcept {
    // Ownership and the audio-thread view move together. No shared DSP, and
    // handing the receivers back must work even after a failed device start.
    for(std::size_t i=0;mask;++i,mask>>=1){
        if(!(mask&1u))continue;
        if(i>=instruments_.size() || i>=other.instruments_.size())break;
        instruments_[i].swap(other.instruments_[i]);
        std::swap(audioInstruments_[i],other.audioInstruments_[i]);
        liveProgramOrigins_[i].swap(other.liveProgramOrigins_[i]);
        // PAT can change the tone while borrowing a SONG receiver. Each
        // graph retains its own descriptor, including when undoing the edit.
        if(preparedChannels_[i].kind=="sf2" && preparedChannels_[i].sf2Tone!=other.preparedChannels_[i].sf2Tone){
            if(auto *sf=dynamic_cast<Sf2Instrument *>(instruments_[i].get()))sf->requestTone(preparedChannels_[i].sf2Tone);
            if(auto *sf=dynamic_cast<Sf2Instrument *>(other.instruments_[i].get()))sf->requestTone(other.preparedChannels_[i].sf2Tone);
        }
    }
}
static void preparePitchReserve(const RenderPlan &plan,const std::vector<std::unique_ptr<IInstrument>> &instruments){
    // The live receiver owns the calibration, including edits made after loading.
    if(plan.midiEvents.empty() || plan.events.size()<=16)return;
    for(std::size_t i=0;i<instruments.size();++i){
        if(!instruments[i] || !instruments[i]->supportsPedalPitchReserve())continue;
        const auto *receiver=dynamic_cast<const PluginPitchReceiver *>(instruments[i].get());
        if(receiver && needsPedalPitchReserve(plan,i,receiver->pitchAdjustment()))
            instruments[i]->preparePedalPitchReserve();
    }
}
// Offline must never borrow the realtime victim policy. Estimate the maximum
// number of independent SDK receivers from pedal-aware gate ends, including
// processor lookahead and the draining release. Unknown tails may outlast the
// reserve. The receiver will then report an error instead of dropping a note.
static void prepareOfflinePitchPools(const RenderPlan &plan,const Document &document,
                                   const std::vector<std::unique_ptr<IInstrument>> &instruments,double rate){
    struct Pool {
        std::vector<std::uint64_t> ends;
        std::uint64_t guard=0;
        unsigned peak=0;
    };
    std::vector<Pool> pools;
    for(std::size_t i=0;i<instruments.size();++i)if(activeHostPitch(*instruments[i])){
        if(pools.empty())pools.resize(instruments.size());
        const auto &source=*instruments[i];
        const auto tail=source.tailFrames();
        const auto release=tail && *tail!=UINT32_MAX ? std::min<std::uint64_t>(*tail,std::uint64_t(rate*8)):
            std::uint64_t(rate)+source.latencyFrames();
        pools[i].guard=std::max<std::uint64_t>(release,source.latencyFrames())+
                       std::uint64_t(rate*.025)+256;
    }
    if(pools.empty())return;
    const auto onset=[&](const PlaybackEvent &e){return e.on && !e.pitch && !e.expression && pools[e.channel].guard;};
    std::vector<std::uint64_t> ids;
    for(const auto &e:plan.events)if(onset(e))ids.push_back(e.id);
    const auto gates=compileMidiGateTimelines(plan,ids);
    for(const auto &e:plan.events)if(onset(e)){
        auto &pool=pools[e.channel];
        std::erase_if(pool.ends,[&](auto end){return end<=e.frame;});
        std::uint64_t end=UINT64_MAX;
        if(auto it=gates.find(e.id);it!=gates.end()){
            for(const auto &point:it->second)if(point.frame>=e.frame && !point.state.active){
                end=point.frame+std::min(UINT64_MAX-point.frame,pool.guard);
                break;
            }
        }
        pool.ends.push_back(end);
        pool.peak=std::max(pool.peak,unsigned(pool.ends.size()));
        if(pool.peak>HostPitchConfig::maxOfflineVoices)
            throw std::runtime_error("Offline host pitch voice limit exceeded on "+document.channels[e.channel].name+
                                     " at frame "+std::to_string(e.frame));
    }
    for(std::size_t i=0;i<instruments.size();++i)if(pools[i].peak)
        try{prepareHostPitchOffline(*instruments[i],pools[i].peak);}
        catch(const std::exception &e){
            throw std::runtime_error("Offline host pitch on "+document.channels[i].name+": "+e.what());
        }
}
static bool failedHostPitchStart(const IInstrument &instrument){
    auto *receiver=dynamic_cast<const PluginPitchReceiver *>(&instrument);
    return receiver && receiver->hostPitchConfig().has_value();
}
bool AudioEngine::updateSoundFontTone(std::size_t i,const Channel &before,const Channel &after){
    if(before.kind!="sf2" || !movableStoppedSource(i) || !sourceMatches(i,before))return false;
    auto expected=before;
    expected.sf2Tone=after.sf2Tone;
    if(expected!=after)return false;
    auto *synth=dynamic_cast<Sf2Instrument *>(instruments_[i].get());
    if(!synth)return false;
    validateSf2Tone(after.sf2Tone);
    synth->requestTone(after.sf2Tone);
    preparedChannels_[i].sf2Tone=after.sf2Tone;
    return true;
}
bool AudioEngine::needsStoppedPitchRebuild(const Document &before,const Document &after) const {
    // The GUI calls this only after the device has released the renderer.
    // Ordinary note edits can splice a handful of pages immediately. A clock
    // or tuning sweep edit invalidates every 64-frame sample in the plan.
    if(offline_ || !liveArrangementMix_ || !playbackBindings_ || position_ || renderedFrames_ ||
       playbackUpdatePending() || !plan_.events.paged() || plan_.events.size()<32768 ||
       programSourceMask() || after.channels.empty())return false;
    const auto *old=referenceAutomation(before),*next=referenceAutomation(after);
    return old && next &&
        (playbackTempoKey(before)!=playbackTempoKey(after) || before.referenceHz!=after.referenceHz || *old!=*next) &&
        std::ranges::all_of(after.channels,[](const Channel &c){return c.kind=="sf2";}) &&
        PlaybackNotePatch::simple(after) && canRefreshStoppedPlayback(before,after);
}
void AudioEngine::prepareSf2Opening() noexcept {
    if(!offline_ && plan_.midiEvents.empty() && plan_.loopHeld.empty() &&
       plan_.loopMidi.empty() && plan_.events.size()>=64){
        const auto &events=plan_.events;
        // Check the first chord and the loop entrance without walking a
        // potentially multi-million-event score on every small edit.
        for(const auto frame:{events.front().frame,plan_.loopStart}){
            auto i=std::size_t(std::ranges::lower_bound(events,frame,{},&PlaybackEvent::frame)-events.begin());
            while(i<events.size() && events[i].frame==frame){
                const auto first=i;
                const auto channel=events[i].channel;
                while(i<events.size() && events[i].frame==frame && events[i].channel==channel)++i;
                if(i-first<64)continue;
                auto *sf=dynamic_cast<Sf2Instrument *>(audioInstruments_[channel]);
                if(!sf)continue;
                try{
                    auto file=sourceOverride_.empty()?sourceRoot_/pathFromUtf8(preparedChannels_[channel].asset):sourceOverride_;
                    Sf2PreparedChord::prepare(sf2Opening_,events,first,*sf,file);
                    if(sf2Opening_)return;
                }catch(...){ /* Preparation is optional. A normal onset is always available. */ }
            }
        }
    }
    sf2Opening_.reset();
}
bool AudioEngine::refreshStoppedPlayback(const Document &before,const Document &after,RenderPlan *staged){
    if(!playbackBindings_ || position_ || renderedFrames_ || playbackUpdatePending())return false;
    const bool newLanes=!canRefreshStoppedPlayback(before,after);
    if(newLanes && !canExtendStoppedAutomation(before,after))return false;
    const bool retime=playbackTempoKey(before)!=playbackTempoKey(after);
    // Keep the installed receivers until every changed region and the new score are valid.
    std::vector<std::pair<std::size_t,std::unique_ptr<IInstrument>>> samplers;
    std::vector<std::pair<std::size_t,Sf2Instrument *>> tones;
    for(std::size_t i=0;i<after.channels.size();++i){
        const auto &channel=after.channels[i];
        if(channel.kind=="sf2" && channel.sf2Tone!=before.channels[i].sf2Tone){
            if(!movableStoppedSource(i) || !sourceMatches(i,before.channels[i]))return false;
            auto *synth=dynamic_cast<Sf2Instrument *>(instruments_[i].get());
            if(!synth && !isPatternSourceSlot(instruments_[i].get()))return false;
            tones.emplace_back(i,synth);
        }
        if(channel.sampler==before.channels[i].sampler)continue;
        if(!movableStoppedSource(i) || !sourceMatches(i,before.channels[i]) || programSourceMask())return false;
        const auto *source=dynamic_cast<const SamplerInstrument *>(instruments_[i].get());
        if(!source)return false;
        std::unique_ptr<IInstrument> next=source->withStoppedSettings(channel.sampler);
        if(!next)next=makeBuiltinInstrument(channel,sourceRoot_,sampleRate_,false,{},&after);
        samplers.emplace_back(i,std::move(next));
    }
    const auto applySettings=[&]{
        for(auto [i,synth]:tones){
            if(synth)synth->requestTone(after.channels[i].sf2Tone);
            preparedChannels_[i].sf2Tone=after.channels[i].sf2Tone;
        }
        if(samplers.empty())return;
        for(auto &[i,source]:samplers){
            instruments_[i].swap(source);
            audioInstruments_[i]=instruments_[i].get();
            preparedChannels_[i].sampler=after.channels[i].sampler;
        }
        streamingSources_=std::ranges::any_of(audioSources(),[](auto *s){return s->usesStreaming();});
        resetPrefetchCursor(0);
    };
    // A fader gesture does not change any scheduled events, even for sources
    // with private MIDI program receivers or SysEx. Keep their prepared state.
    const auto score=[](const Document &d){
        return std::tie(d.referenceHz,d.tuning,d.edo,d.patterns,d.clips,d.audioComps,d.automation,
                        d.markers,d.spectralMasks,d.loopRange,d.loopStart,d.loopEnd,d.arrangementTracks,d.arrangementSoloRows);
    };
    if(!retime && plan_.channels.size()==after.channels.size() && score(before)==score(after)){
        validate(after);
        applySettings();
        updateMix(after);
        plan_.gain=after.masterGain;
        const bool solo=std::ranges::any_of(after.channels,&Channel::solo);
        for(std::size_t i=0;i<after.channels.size();++i){
            const auto &c=after.channels[i];
            plan_.channels[i]={channelMutedByMix(c.muted,c.solo,solo)?0.:c.gain,c.pan};
        }
        return true;
    }
    if(programSourceMask() || plan_.pluginSysEx || hasScheduledSysEx(after))return false;
    const auto live=liveArrangementMix_ && !offline_?liveArrangementScore(after):std::nullopt;
    const auto &scoreAfter=live?*live:after;
    PlaybackNotePatch patch;
    bool incremental=false;
    // A job can finish after another edit, a sample-rate change or a row
    // mute. Never play its notes unless the exact projected score matches.
    const bool reuse=staged && staged->noteSnapshot && staged->noteSnapshot->rate==sampleRate_ &&
                     staged->noteSnapshot->source==scoreAfter;
    if(!reuse && !retime && plan_.events.size()>=8192 && referenceAutomation(scoreAfter)) {
        validate(scoreAfter);
        incremental=patch.prepare(before,scoreAfter,plan_,sampleRate_);
    }
    auto next=reuse ? std::move(*staged) :
        incremental ? compilePlaybackImpl(scoreAfter,sampleRate_,{},{},{},&patch)
                          : compilePlayback(scoreAfter,sampleRate_);
    if(!next.pluginProgramReceivers.empty())return false;
    // Publishing a first take must not reload a native instrument/insert from
    // an older saved preset. Stage both the latency bindings and Read switches
    // off the audio thread, then publish them with the successfully built plan.
    std::shared_ptr<PlaybackBindings> extended;
    std::unique_ptr<std::atomic<bool>[]> reads;
    if(newLanes){
        omitColdEffectCurves(next,*playbackBindings_);
        const auto &old=playbackBindings_->plugins;
        if(next.pluginAutomation.size()<old.size())return false;
        extended=std::make_shared<PlaybackBindings>(*playbackBindings_);
        extended->plugins.clear();
        reads=std::make_unique<std::atomic<bool>[]>(next.pluginAutomation.size());
        std::size_t previous=0;
        for(const auto &curve:next.pluginAutomation){
            const auto matches=[&](const PlaybackBindings::Plugin &p){
                return p.channel==curve.channel && p.bus==curve.bus && p.slot==curve.slot && p.parameter==curve.parameter;
            };
            bool read=true;
            PlaybackBindings::Plugin binding{curve.channel,curve.bus,curve.slot,curve.parameter,0};
            if(previous<old.size() && matches(old[previous])){
                read=pluginAutomationReads_[previous].load(std::memory_order_relaxed);
                binding=old[previous++];
            }else if(curve.isEffect()){
                const auto found=std::ranges::find_if(extended->availableEffects,matches);
                if(found==extended->availableEffects.end())return false;
                binding=*found;
            }else{
                if(curve.channel>=instruments_.size() || !instruments_[curve.channel] ||
                   !isPluginKind(after.channels[curve.channel].kind))return false;
                auto &source=*instruments_[curve.channel];
                source.prepareAutomationParameter(curve.parameter);
                if(!source.supportsParameterAutomation(curve.parameter))return false;
            }
            reads[extended->plugins.size()].store(read,std::memory_order_relaxed);
            extended->plugins.push_back(binding);
        }
        if(previous!=old.size())return false;
    }
    if(!bindTimelineAutomation(next,extended?*extended:*playbackBindings_))return false;
    std::optional<ClickTrack> click;
    if(retime || !samePlaybackMeters(before,after))click.emplace().prepare(after,sampleRate_);
    std::shared_ptr<const PreparedMidiPlayback> midi;
    try{
        if(!next.midiEvents.empty() && !reuseStoppedMidiCheckpoints(plan_,next,preparedChannels_)){
            preparePitchReserve(next,instruments_);
            prepareMidiPlayback(next,instruments_);
        }
        midi=stoppedMidiPlayback(next,instruments_);
    }catch(...){
        // A controller validation failure may have left scratch scopes open.
        reset();
        throw;
    }
    if(incremental)finishNotePatch(patch,plan_,next,scoreAfter,sampleRate_);
    applySettings();
    if(click)clickTrack_=std::move(*click);
    updateMix(after);
    if(extended){
        pluginAutomationReads_=std::move(reads);
        playbackBindings_=std::move(extended);
    }
    retirePitchEvents(plan_);
    plan_=std::move(next);
    ++playbackPlanRevision_;
    setPlaybackMidi(std::move(midi));
    invalidateTempoPreparation();
    resetPrefetchCursor(0);
    publishRenderCursor(0,false);
    prepareSf2Opening();
    return true;
}
namespace {
// Each worker owns its SDK objects and main loop. Only load the isolated
// children concurrently. Bind proxies and assemble the graph on the export owner.
std::vector<InitialGraphPlugin> prepareOfflineWorkers(const Document &d,const std::filesystem::path &root,
        bool overrideFile,const std::filesystem::path &worker,double rate,std::uint32_t bridge,
        const std::atomic<bool> *cancel){
    using Standby=PluginWorkerAudioClient::Standby;
    struct Job {
        const std::string &id;
        std::filesystem::path path;
        int index;
        const std::string &state;
        std::unique_ptr<Standby> ready;
    };
    std::vector<Job> jobs;
    for(const auto &channel:d.channels)if(isPluginKind(channel.kind))
        jobs.push_back({channel.id,overrideFile?root:root/pathFromUtf8(channel.asset),channel.preset,channel.pluginState,{}});
    for(const auto &bus:d.mixer)for(const auto &fx:bus.effects)if(fx.enabled)
        jobs.push_back({fx.id,root/pathFromUtf8(fx.asset),fx.index,fx.state,{}});
    loadIsolatedBatch(jobs.size(),cancel,[&](std::size_t i,const PluginLoadStop &stop){
        auto &job=jobs[i];
        auto child=std::make_unique<Standby>(pluginWorkerExecutableFor(worker,job.path));
        child->loadPlugin(job.path,rate,job.index,job.state,stop);
        job.ready=std::move(child);
    });
    std::vector<InitialGraphPlugin> sources;
    sources.reserve(jobs.size());
    for(auto &job:jobs){
        if(!job.ready || (cancel && cancel->load()))throw std::runtime_error("Export cancelled");
        sources.push_back({job.id,makeRemotePlugin(worker,job.path,rate,job.index,job.state,bridge,job.ready.get()),{}});
    }
    return sources;
}
// Only the stopped UI-owned graph requests deferred destruction. Isolated
// receivers send Quit immediately, so their SDK teardown can run in parallel.
void retireLocalPlugins(RetiringPlugins &owners,RetiringPlugins &retiring,const std::vector<Channel> *channels=nullptr){
    for(std::size_t i=0;i<owners.size();++i){
        auto &source=owners[i];
        if(!source || (channels && (i>=channels->size() || !isPluginKind((*channels)[i].kind))))continue;
        if(!isPatternSourceSlot(source.get()) && !isolatedSchedulingFlags(*source))
            retiring.push_back(std::move(source));
    }
}
}
static RenderPlan compileOpeningScore(const Document &project,double rate,bool liveMix,const std::atomic<bool> *cancel){
    const PlaybackCancellation stop{nullptr,0,cancel};
    stop.check();
    const auto live=liveMix?AudioEngine::liveArrangementScore(project):std::nullopt;
    auto result=compilePlayback(live?*live:project,rate,stop);
    stop.check();
    return result;
}
void InitialGraphScore::start(std::shared_ptr<const Document> project,double rate,
                              const std::shared_ptr<std::atomic<bool>> &cancel){
    task_=std::async(std::launch::async,[project,rate,cancel]{
        return compileOpeningScore(*project,rate,true,cancel.get());
    });
    project_=std::move(project);
    rate_=rate;
}
bool InitialGraphScore::ready() const {
    return !task_.valid() || task_.wait_for(std::chrono::seconds(0))==std::future_status::ready;
}
void AudioEngine::prepare(const Document &d, const std::filesystem::path &asset,
                          double sampleRate,bool offline,const std::filesystem::path &workerExecutable,
                          std::uint32_t bridgeFrames,bool protectDirectVst3Playback,
                          std::uint32_t directVst3ProtectionFrames,bool deferDirectVst3RestartOpening,
                          std::unique_ptr<IInstrument> preloadedSf2, InitialGraphPlugin initialPlugin,
                          std::span<InitialGraphPlugin> projectSources,RetiringPlugins *retiring,
                          const std::atomic<bool> *offlineCancel,InitialGraphScore *initialScore) {
    if (preloadedSf2 && (d.channels.size() != 1 || d.channels.front().kind != "sf2"))
        throw std::invalid_argument("Preloaded SoundFont requires one SF2 channel");
    // Consume one-shot snapshots only for the exact stopped instances.
    // Loading a replacement, a restart or an offline export must never
    // borrow metadata from a previous receiver with the same project id.
    std::unordered_map<const IInstrument *,InitialGraphPlugin::ControlSnapshot> controls;
    for(auto &entry:projectSources)if(entry.controls.valid()){
        if(!entry.controlsReady())throw std::logic_error("Plugin graph controls are still loading");
        auto snapshot=entry.controls.get();
        auto *receiver=snapshot.receiver;
        if(!offline && receiver && !receiver->processingSuspendedForRestart())
            controls.emplace(receiver,std::move(snapshot));
    }
    // Only a stopped, matching graph may lend receivers. Keep the old graph
    // intact until all replacements and automation bindings have validated.
    struct Loan {std::unique_ptr<IInstrument> *source;bool rendered=false;};
    std::unordered_map<std::string_view,Loan> retained;
    std::uint32_t heldChannels=0;
    std::array<std::uint8_t,33> heldEffects{};
    const bool exactLoans=std::ranges::any_of(projectSources,[](const auto &entry){return entry.pitchSibling!=nullptr;});
    const bool canBorrow=!offline && !projectSources.empty() && playbackTimingMatches(sampleRate,bridgeFrames);
    if(exactLoans && !canBorrow)throw std::logic_error("Pitch receiver clock changed");
    if(canBorrow){
        for(auto &entry:projectSources)if(!entry.source && !entry.id.empty()){
            auto *receiver=retainedSource(d,entry.id,asset,workerExecutable,
                                         entry.pitchSibling?RetainMode::PitchSibling:RetainMode::AllowMove);
            if(entry.pitchSibling && entry.pitchSibling!=receiver)
                throw std::logic_error("Stopped pitch receiver changed");
            if(!receiver)continue;
            for(std::size_t i=0;i<instruments_.size();++i)if(instruments_[i].get()==receiver){
                retained.emplace(entry.id,Loan{&instruments_[i]});
                if(entry.pitchSibling)heldChannels|=1u<<i;
                entry.inputOrigin=liveProgramOrigins_[i];
                break;
            }
            if(retained.contains(entry.id))continue;
            for(std::size_t bus=0;bus<effects_.size();++bus){
                auto &chain=effects_[bus];
                for(std::size_t slot=0;slot<chain.size();++slot)if(chain[slot].get()==receiver){
                    retained.emplace(entry.id,Loan{&chain[slot],
                        effectBypasses_ && effectBypasses_->slots[bus][slot].rendered()});
                    if(entry.pitchSibling)heldEffects[bus]|=std::uint8_t(1u<<slot);
                }
            }
        }
    }
    directVst3ShadowGraphEligible_=directVst3ShadowPristine_=false;
    reclaimProgramOriginReplacement(true);
    reclaimEffectReplacement(true);
    ++renderEpoch_;publishRenderCursor(0,false);
    midiClock_.clear();captureClock_->clear();clearPlanUpdates();auxiliaryInputError_.store(false,std::memory_order_relaxed);
    auto takePreloaded = [&](const std::string &id) -> std::unique_ptr<IInstrument> {
        if (initialPlugin.source && initialPlugin.id == id) return std::move(initialPlugin.source);
        const auto found=std::ranges::find(projectSources,id,&InitialGraphPlugin::id);
        return found==projectSources.end()?nullptr:std::move(found->source);
    };
    auto createPlugin = [&](const std::string &id, const std::filesystem::path &path, int index, const std::string &state) {
        auto plugin=takePreloaded(id);
        if(!plugin) {
            if(!workerExecutable.empty())
                return makeRemotePlugin(workerExecutable, path, sampleRate, index, state, bridgeFrames);
            plugin=makePlaybackPlugin(path,sampleRate,index,state,bridgeFrames,offlineCancel);
        }
        // The worker settles CLAP startup requests before publishing the receiver.
        // Do the same for direct instances before choosing render mode and computing latency.
        if(workerExecutable.empty() && plugin->processingSuspendedForRestart() &&
           pluginFileKind(path)=="clap" && !plugin->refreshStoppedMetadata(false))
            throw std::runtime_error("CLAP startup could not stabilize audio ports or latency");
        return plugin;
    };
    followingRestarts_={};
    directVst3RestartReserve_.reset();
    const bool primeAfterInsert=(initialPlugin.source || !projectSources.empty()) && !offline && !workerExecutable.empty();
    restartStandbyPrimeTarget_=0;
    if(!primeAfterInsert || workerExecutable!=sourceWorkerExecutable_){
        restartStandbyBuild_={};
        surgeRestartStandbys_={};
        restartStandby_.reset();
        spareRestartStandby_.reset();
        reserveSecondRestartWorker_=false;
    }else if(restartStandby_ && !restartStandby_->worker.available()){
        restartStandby_.reset();
    }
    std::unique_ptr<RestartStandby> standby,spare;
    decltype(surgeRestartStandbys_) surge;
    std::size_t primeTarget=0;
    if(!offline && !workerExecutable.empty()){
        const auto pluginInstruments=std::count_if(d.channels.begin(),d.channels.end(),
            [](const auto &channel){return isPluginKind(channel.kind);});
        const bool hasInsert=std::any_of(d.mixer.begin(),d.mixer.end(),[](const auto &bus){
            return std::any_of(bus.effects.begin(),bus.effects.end(),[](const auto &effect){return effect.enabled;});
        });
        // Warm the empty processes while the graph is prepared. A worker
        // created after the first handoff may still be starting at the second.
        if(primeAfterInsert){
            primeTarget=std::min(std::max(std::size_t(pluginInstruments),std::size_t(hasInsert)),2+surge.size());
        }else{
            if(pluginInstruments || hasInsert)standby=RestartStandby::open(workerExecutable);
            if(standby && pluginInstruments>=2)spare=RestartStandby::open(workerExecutable);
            if(spare)for(std::size_t i=0;i<surge.size() && std::size_t(pluginInstruments)>i+2;++i)
                surge[i]=RestartStandby::open(workerExecutable);
        }
    }
    const bool liveMix=liveArrangementMix_ && !offline;
    // An opening task is single-use. Do not poll a worker from a renderer,
    // or carry a stale plan into another device, document or offline export.
    const bool staged=liveMix && initialScore && initialScore->task_.valid() &&
        initialScore->rate_==sampleRate && initialScore->ready() && *initialScore->project_==d;
    auto plan=staged?initialScore->task_.get():compileOpeningScore(d,sampleRate,liveMix,offlineCancel);
    sourceWorkerExecutable_=workerExecutable;sourceBridgeFrames_=bridgeFrames;
    std::vector<std::unique_ptr<IInstrument>> instruments;
    bool overrideFile = !std::filesystem::is_directory(asset);
    if (overrideFile && d.channels.size() != 1)
        throw std::runtime_error("Multiple channels require an asset root directory");
    std::vector<InitialGraphPlugin> offlineSources;
    if(offline && !workerExecutable.empty() && !initialPlugin.source && projectSources.empty()){
        offlineSources=prepareOfflineWorkers(d,asset,overrideFile,workerExecutable,sampleRate,bridgeFrames,offlineCancel);
        projectSources=offlineSources;
    }
    decltype(effects_) effects;
    instruments.reserve(d.channels.size());
    struct InsertRollback {
        using Owner=std::unique_ptr<IInstrument>;
        std::vector<std::pair<Owner *,Owner *>> moves;
        void retain(Owner &from,std::vector<Owner> &dest) {
            dest.emplace_back();
            moves.emplace_back(&from,&dest.back());
            dest.back()=std::move(from);
        }
        ~InsertRollback(){for(auto [from,to]:moves)*from=std::move(*to);}
    } rollback, effectRollback;
    for (auto &channel : d.channels) {
        if(auto it=retained.find(channel.id);it!=retained.end() && *it->second.source){
            rollback.retain(*it->second.source,instruments);
            continue;
        }
        auto path = overrideFile ? asset : cw::pathFromUtf8(channel.asset);
        if (!overrideFile && path.is_relative())
            path = asset / path;
        if(isPluginKind(channel.kind))instruments.push_back(createPlugin(channel.id,path,channel.preset,channel.pluginState));
        else if (preloadedSf2) instruments.push_back(std::move(preloadedSf2));
        else if(auto prepared=takePreloaded(channel.id))instruments.push_back(std::move(prepared));
        else instruments.push_back(makeBuiltinInstrument(channel,std::filesystem::is_directory(asset)?asset:asset.parent_path(),sampleRate,offline,overrideFile?std::filesystem::absolute(asset):std::filesystem::path{},&d));
    }

    // Dormant lanes are absent from the compiled plan. Resolve only their
    // declared VST2 IDs while stopped, before a live edit can enable them.
    for(const auto &lane:d.automation)if(!lane.enabled || lane.outsideArrangement){
        const auto id=pluginAutomationId(lane.parameter);
        if(!id)continue;
        const auto channel=std::ranges::find(d.channels,lane.channelId,&Channel::id);
        if(channel!=d.channels.end() && channel->kind=="vst2")
            instruments[std::size_t(channel-d.channels.begin())]->prepareAutomationParameter(*id);
    }
    preparePitchReserve(plan,instruments);
    if(offline){
        for(auto &source:instruments)source->setOfflineRender(true);
        prepareOfflinePitchPools(plan,d,instruments,sampleRate);
    }
    std::shared_ptr<EngineProgramSources> programs;
    const bool directVst3=!offline && workerExecutable.empty() &&
        std::ranges::any_of(d.channels,[](const auto &channel){return channel.kind=="vst3";});
    if(directVst3)warmVst3ParameterFlushThread();
    const bool useProtection=protectDirectVst3Playback && directVst3;
    if(useProtection && directVst3ProtectionFrames!=directVst3PlaybackProtectionFrames &&
       directVst3ProtectionFrames!=directVst3PlaybackProtectionShortFrames)
        throw std::invalid_argument("Invalid direct VST3 protection buffer");
    const auto protection=useProtection?directVst3ProtectionFrames:0u;
    programs=std::make_shared<EngineProgramSources>(d,plan,instruments,asset,sampleRate,offline,loopMode_,
                                                   workerExecutable,bridgeFrames,protection,heldChannels);
    std::array<IInstrument *,32> independent{};if(programs)for(std::size_t i=0;i<instruments.size();++i)independent[i]=programs->source(i);
    prepareMidiPlayback(plan,instruments,std::span<IInstrument *const>(independent.data(),instruments.size()));
    // MIDI chase finalizes loopHeld, including physically released notes
    // retained by the pedals. Stage those onsets before the first callback.
    const auto openingLoopEnd=loopEnabled() && plan.loopEnd>plan.loopStart?
        plan.loopEnd:UINT64_MAX;
    for(std::size_t i=0;i<instruments.size();++i)
        prepareSamplerTempoPlayback(*instruments[i],plan,i,sampleRate,0,nullptr,offline?0u:256u,openingLoopEnd);
    for (std::size_t bus = 0; bus < d.mixer.size(); ++bus) {
        effects[bus].reserve(d.mixer[bus].effects.size());
        for (auto &fx : d.mixer[bus].effects) {
            if(auto it=retained.find(fx.id);it!=retained.end() && *it->second.source){
                effectRollback.retain(*it->second.source,effects[bus]);
                continue;
            }
            auto path = cw::pathFromUtf8(fx.asset);
            if (path.is_relative())
                path = asset / path;
            effects[bus].push_back(fx.enabled ? createPlugin(fx.id, path, fx.index, fx.state)
                                              : nullptr);
        }
    }
    auto bindings=std::make_shared<PlaybackBindings>();
    for(std::size_t bus=0;bus<d.mixer.size();++bus)
        for(std::size_t slot=0;slot<effects[bus].size();++slot)
            if(!effects[bus][slot])bindings->coldEffects[bus]|=std::uint8_t(1u<<slot);
    omitColdEffectCurves(plan,*bindings);
    // Compare target identity, not input delay. A new pitch route can change
    // compensation, so effect timetables must still be rebuilt below.
    if(exactLoans && (plan.pluginSysEx || !plan.pluginProgramReceivers.empty() ||
       !std::ranges::equal(plan_.pluginAutomation,plan.pluginAutomation,[](const auto &a,const auto &b){
           return std::tie(a.channel,a.bus,a.slot,a.parameter)==std::tie(b.channel,b.bus,b.slot,b.parameter);
       })))throw std::logic_error("Pitch automation bindings changed");
    for(const auto &curve:plan.pluginAutomation){
        auto *plugin=curve.isEffect()?effects[curve.bus][curve.slot].get():instruments[curve.channel].get();
        if(plugin)plugin->prepareAutomationParameter(curve.parameter);
        if(plugin && !plugin->supportsParameterAutomation(curve.parameter))throw std::runtime_error("Plugin automation parameter unavailable or not automatable");
    }
    if (offline) {
        for (auto &bus : effects) for (auto &fx : bus) if (fx) fx->setOfflineRender(true);
    }
    const bool streaming=std::any_of(instruments.begin(),instruments.end(),[](const auto &source){return source->usesStreaming();});
    if(streaming){
        for(const auto &e:plan.events){if(e.frame>std::uint64_t(sampleRate*.05))break;if(e.on && !e.pitch && !e.expression)instruments[e.channel]->prefetchNoteWithHistory(e.hz,e.historyAt(e.frame,sampleRate),true);}
        for(const auto &e:plan.loopHeld)instruments[e.channel]->prefetchNoteWithHistory(e.hz,e.historyAt(plan.loopStart,sampleRate),true);
    }
    // Resolve routing, delay budgets and parameter metadata before retiring
    // a single receiver. Rejected pitch routes must leave the old graph usable.
    const auto builtinPreparation=builtinEffectPreparation(d);
    std::vector<std::uint32_t> sourceLatencies;sourceLatencies.reserve(instruments.size());
    bool hasOrdinaryVst3=false;
    for(std::size_t i=0;i<instruments.size();++i){
        const auto *prepared=programs->source(i);
        sourceLatencies.push_back(prepared?prepared->latencyFrames():instruments[i]->latencyFrames());
        hasOrdinaryVst3 |= !prepared && d.channels[i].kind=="vst3";
    }
    std::vector<LatencyBus> latencyBuses(d.mixer.size());
    for(std::size_t bus=0;bus<d.mixer.size();++bus){
        latencyBuses[bus].lookahead=BusEffects::plannedLatency(sampleRate,d.mixer[bus],builtinPreparation[bus]);
        for(const auto &effect:effects[bus])latencyBuses[bus].effects.push_back(effect?effect->latencyFrames():0);
    }
    // Ordinary VST3 tracks need mixer delay even alongside a short prepared loop.
    auto latencyLayout=planLatency(sourceLatencies,latencyBuses,hasOrdinaryVst3?protection:0u);
    // Real-time isolation already has a nonblocking bridge. Offline
    // clients wait for each reply, so independent requests can overlap.
    // Keep one owner per receiver and never add export latency.
    const auto directLimit=offline || workerExecutable.empty()?
        std::min(maxDirectWorkers,std::thread::hardware_concurrency()/2):0u;
    unsigned insertStrips=0;
    std::uint32_t directSources=0;
    if(directLimit){
        for(std::size_t i=0;i<d.channels.size();++i)
            if(isPluginKind(d.channels[i].kind) && !independent[i] && (offline || !remoteBridgeLatency(*instruments[i])))
                directSources|=std::uint32_t{1}<<i;
        for(std::size_t bus=1;bus<effects.size();++bus){
            // Cold bypass leaves holes. Schedule the entire remaining strip
            // only when it contains work and every receiver is local.
            bool active=false;
            for(std::size_t slot=0;slot<effects[bus].size();++slot){
                auto *fx=effects[bus][slot].get();
                if(!fx)continue;
                if(!offline && remoteBridgeLatency(*fx)){active=false;break;}
                active=true;
            }
            if(active)++insertStrips;
        }
        const auto lead=DirectSourceRender::overlapFrames(std::popcount(directSources),insertStrips,
            latencyLayout.sourceBudget,latencyLayout.insertBudget,latencyLayout.total);
        // Account for the exact lead in the existing PDC, automation and
        // effect start boundaries. Do not advance a free-running LFO through
        // extra silence or change any processor's reported latency.
        if(lead && !offline)latencyLayout=planLatency(sourceLatencies,latencyBuses,latencyLayout.sourceBudget+lead);
    }
    // Fold the post-chain compensation into the last active Insert. No
    // downstream Insert or sidechain tap sees a timing change, and both the
    // dry path and the output of this bus retain a fixed total delay.
    std::array<std::array<std::uint32_t,8>,33> insertBudgets{}, insertCapacities{};
    for(std::size_t bus=0;bus<d.mixer.size();++bus){
        const auto &chain=effects[bus];
        for(std::size_t slot=0;slot<chain.size();++slot)
            insertCapacities[bus][slot]=insertBudgets[bus][slot]=latencyBuses[bus].effects[slot];
        if(bus && latencyLayout.busDelays[bus]){
            const auto last=std::find_if(chain.rbegin(),chain.rend(),[](const auto &effect){return bool(effect);});
            if(last!=chain.rend()){
                const auto slot=std::size_t(std::prev(last.base())-chain.begin());
                for(std::size_t i=0;i<=slot;++i)if(chain[i])insertCapacities[bus][i]+=latencyLayout.busDelays[bus];
                insertBudgets[bus][slot]+=latencyLayout.busDelays[bus];
                latencyLayout.busDelays[bus]=0;
            }
        }
    }
    // A later Insert can also donate compensation created when its own
    // reported latency falls. Reserve that history for earlier slots.
    for(std::size_t bus=0;bus<d.mixer.size();++bus){
        const auto &chain=effects[bus];
        const auto last=std::find_if(chain.rbegin(),chain.rend(),[](const auto &effect){return bool(effect);});
        if(last==chain.rend())continue;
        const auto donor=std::size_t(std::prev(last.base())-chain.begin());
        const auto reserve=latencyBuses[bus].effects[donor];
        for(std::size_t i=0;i<donor;++i)if(chain[i])insertCapacities[bus][i]+=reserve;
    }
    for(std::size_t bus=0;bus<d.mixer.size();++bus)
        for(std::size_t slot=0;slot<effects[bus].size();++slot)if(effects[bus][slot])
            insertCapacities[bus][slot]=latencyHistoryCapacity(insertCapacities[bus][slot],primaryHistoryReserveFrames);
    std::uint64_t bypassBytes=0;bool hasEffects=false;
    for(std::size_t bus=0;bus<effects.size();++bus)for(std::size_t slot=0;slot<effects[bus].size();++slot)if(effects[bus][slot]){
        const auto frames=2ull*insertCapacities[bus][slot]-latencyBuses[bus].effects[slot];
        const auto bytes=frames*2*sizeof(float);
        if(bytes>128ull*1024*1024-bypassBytes)throw std::runtime_error("Plugin bypass history exceeds memory budget");
        bypassBytes+=bytes;hasEffects=true;
    }
    auto bypasses=hasEffects?std::make_unique<PreparedEffectBypasses>():nullptr;
    if(bypasses){
        // An isolated insert receives real input later than an in-process
        // insert. Running its LFO through that extra silence changes the
        // sound even after PDC trims the final output. Compare the two path
        // budgets (including parallel strips) and retain all native latency.
        auto nativeSources=sourceLatencies;
        auto nativeBuses=latencyBuses;
        // A scheduled program receiver uses the same bridge as its
        // editable source. Subtract it once from that receiver's budget.
        for(std::size_t i=0;i<nativeSources.size();++i)
            if(instruments[i])
                nativeSources[i]-=std::min(nativeSources[i],remoteBridgeLatency(*instruments[i]));
        for(std::size_t bus=0;bus<nativeBuses.size();++bus)
            for(std::size_t slot=0;slot<effects[bus].size();++slot)
                if(auto &fx=effects[bus][slot])nativeBuses[bus].effects[slot]-=remoteBridgeLatency(*fx);
        const auto native=planLatency(nativeSources,nativeBuses);
        auto &boundaries=bypasses->leadBoundaries;
        for(std::size_t bus=0;bus<nativeBuses.size();++bus)
            for(std::size_t slot=0;slot<effects[bus].size();++slot)if(effects[bus][slot]){
                const auto lead=latencyLayout.effectInputs[bus][slot]-native.effectInputs[bus][slot];
                bypasses->bridgeLead[bus][slot]=lead;
                if(lead)boundaries.push_back(lead);
            }
        std::sort(boundaries.begin(),boundaries.end());
        boundaries.erase(std::unique(boundaries.begin(),boundaries.end()),boundaries.end());
    }
    decltype(audioRoutes_) routesForPlayback;
    for (std::size_t i = 0; i < instruments.size(); ++i) {
        auto &playback=programs && programs->source(i)?*programs->source(i):*instruments[i];
        const auto &routes=d.channels[i].pluginOutputRoutes;
        const auto &ids=d.channels[i].pluginOutputIds;
        if(d.channels[i].vst3OutputIdentities.empty() && !ids.empty() && ids.size()!=routes.size())
            throw std::runtime_error("Plugin output IDs do not match output routes");
        if(!d.channels[i].vst3OutputIdentities.empty()){
            routesForPlayback[i]=resolveVst3OutputRoutes(d.channels[i],playback.outputBusInfo());
        }else if(!ids.empty()){
            const auto ports=playback.outputBusInfo();
            std::vector<int> resolved(ports.size(),-1);
            for(std::size_t port=0;port<ports.size();++port){
                if(!ports[port].stableId)throw std::runtime_error("Plugin no longer supplies stable output IDs");
                auto found=std::find(ids.begin(),ids.end(),ports[port].id);
                if(found!=ids.end())resolved[port]=d.channels[i].pluginOutputRoutes[std::size_t(found-ids.begin())];
            }
            routesForPlayback[i]=std::move(resolved);
        }else{
            if(!routes.empty() && routes.size()!=playback.outputBusCount())throw std::runtime_error("Plugin output routes do not match current bus layout");
            routesForPlayback[i]=routes;
            if(routes.empty() && !isBuiltinInstrument(d.channels[i]))
                routesForPlayback[i].assign(playback.outputBusCount(),followChannelMixer);
        }
    }
    // Budget every primary ring before allocating any of their audio storage.
    // A small bounded reserve also records history on initially zero-delay paths.
    std::vector<std::uint32_t> outputCounts;outputCounts.reserve(instruments.size());
    for(std::size_t i=0;i<instruments.size();++i)outputCounts.push_back(std::uint32_t(std::max(std::size_t(1),routesForPlayback[i].size())));
    const auto latencyStorage=planLatencyStorage(latencyLayout,outputCounts,primaryHistoryReserveFrames,primaryHistoryByteBudget);
    auto auxiliary=prepareAuxiliaryInputs(d,latencyLayout,effects);
    decltype(effectAutomationReads_) nextEffectReads;
    for(std::size_t bus=0;bus<effects.size();++bus){
        for(std::size_t slot=0;slot<effects[bus].size() && slot<8;++slot){
            auto *effect=effects[bus][slot].get();
            if(!effect)continue;
            if(heldEffects[bus]&(1u<<slot)){
                for(auto id:effectAutomationReads_[bus][slot].parameters)
                    bindings->availableEffects.push_back({SIZE_MAX,bus,slot,id,latencyLayout.effectInputs[bus][slot]});
                continue;
            }
            auto &reads=nextEffectReads[bus][slot];
            const auto prepared=controls.find(effect);
            auto parameters=prepared==controls.end()?effect->parameterSnapshot():std::move(prepared->second.parameters);
            std::sort(parameters.begin(),parameters.end(),[](const auto &a,const auto &b){return a.id<b.id;});
            reads.values=std::make_unique<EffectAutomationParameter[]>(parameters.size());
            for(const auto &parameter:parameters){
                if(!effect->supportsParameterAutomation(parameter.id) ||
                   (!reads.parameters.empty() && reads.parameters.back()==parameter.id))continue;
                auto &state=reads.values[reads.parameters.size()];
                state.manual.store(parameter.value,std::memory_order_relaxed);
                state.latencyControl=effectParameterNeedsDry(parameter);
                if(state.latencyControl && !offline && prepared==controls.end())effect->deferEditorParameter(parameter.id);
                state.automationValue=parameter.value;
                reads.parameters.push_back(parameter.id);
                bindings->availableEffects.push_back({SIZE_MAX,bus,slot,parameter.id,latencyLayout.effectInputs[bus][slot]});
            }
        }
    }
    auto reads = std::make_unique<std::atomic<bool>[]>(plan.pluginAutomation.size());
    for(std::size_t i=0;i<plan.pluginAutomation.size();++i){
        const auto &lane=plan.pluginAutomation[i];
        const bool keep=!lane.isEffect() && (heldChannels&(1u<<lane.channel));
        reads[i].store(!keep || pluginAutomationReads_[i].load(std::memory_order_relaxed),std::memory_order_relaxed);
    }

    if(retiring){
        std::size_t count=instruments_.size();
        for(const auto &chain:effects_)count+=chain.size();
        retiring->reserve(retiring->size()+count);
        for(auto &chain:effects_)retireLocalPlugins(chain,*retiring);
    }
    effectRollback.moves.clear();
    effects_ = std::move(effects);
    for(std::size_t bus=0;bus<effects_.size();++bus)
        for(std::size_t slot=0;slot<8;++slot)
            audioEffects_[bus][slot]=slot<effects_[bus].size()?effects_[bus][slot].get():nullptr;
    preparedEffects_.clear();
    for (auto &m : d.mixer)
        preparedEffects_.push_back(m.effects);
    for(auto &guard:nativeTouchReads_)guard.store(false,std::memory_order_relaxed);
    for(auto &bus:effectTouchReads_)for(auto &guard:bus)guard.store(false,std::memory_order_relaxed);
    pluginAutomationReads_ = std::move(reads);
    plan_ = std::move(plan);++playbackPlanRevision_;invalidateTempoPreparation();
    clickTrack_.prepare(d, sampleRate);
    for(auto &input:tempoAudition_){if(input)input->cancel(renderedFrames_);input.reset();}
    rollback.moves.clear();
    if(retiring)retireLocalPlugins(instruments_,*retiring,&preparedChannels_);
    instruments_ = std::move(instruments);
    preparedChannels_ = d.channels;
    for(auto &ports:additionalOutputPorts_)ports.clear();
    for(auto &ports:audioAdditionalOutputPorts_)ports.clear();
    if(!offline)for(std::size_t i=0;i<instruments_.size();++i)
        tempoAudition_[i]=std::make_unique<TempoAuditionInput>(dynamic_cast<SamplerInstrument *>(instruments_[i].get()),sampleRate,tempoAuditionScope(i));
    liveProgramOrigins_.fill(std::nullopt);
    for(std::size_t i=0;i<d.channels.size();++i){
        const auto found=std::ranges::find(projectSources,d.channels[i].id,&InitialGraphPlugin::id);
        if(found!=projectSources.end())liveProgramOrigins_[i]=std::move(found->inputOrigin);
        else if(initialPlugin.id==d.channels[i].id)liveProgramOrigins_[i]=std::move(initialPlugin.inputOrigin);
    }
    audioInstruments_.fill(nullptr);for(std::size_t i=0;i<instruments_.size();++i)audioInstruments_[i]=instruments_[i].get();
    sourceRoot_=std::filesystem::absolute(overrideFile?(asset.parent_path().empty()?std::filesystem::current_path():asset.parent_path()):asset);
    sourceOverride_=overrideFile?std::filesystem::absolute(asset):std::filesystem::path{};offline_=offline;overrideKind_=d.channels.empty()?std::string{}:d.channels.front().kind;overrideAsset_=d.channels.empty()?std::string{}:d.channels.front().asset;
    streamingSources_=streaming;resetPrefetchCursor(0);
    for(std::size_t bus=0;bus<busEffects_.size();++bus){
        if(bus<d.mixer.size())busEffects_[bus].prepare(sampleRate,d.mixer[bus],builtinPreparation[bus]);
        else busEffects_[bus].releasePrepared();
    }
    for(std::size_t bus=0;bus<effectEnabled_.size();++bus)for(unsigned slot=0;slot<8;++slot){
        const bool prepared=slot<effects_[bus].size() && effects_[bus][slot];
        effectEnabled_[bus][slot].store(prepared,std::memory_order_relaxed);
        if(prepared){
            const auto loan=retained.find(d.mixer[bus].effects[slot].id);
            bypasses->slots[bus][slot].prepare(latencyBuses[bus].effects[slot],insertBudgets[bus][slot],
                insertCapacities[bus][slot],loan!=retained.end() && loan->second.rendered);
        }
    }
    // One uncompensated source stays on the audio owner. Other sources
    // can overlap it, or the insert chain if their PDC taps permit it.
    directWorkerCount_=0;
    for(auto &worker:directWorkers_)worker.reset();
    if(directLimit){
        unsigned buffered=0,immediate=0;
        for(auto mask=directSources;mask;mask&=mask-1){
            if(latencyLayout.sourceDelays[std::countr_zero(mask)]>=64)++buffered;
            else ++immediate;
        }
        // Immediate renders and insert renders use the same workers in
        // different stages. A buffered render may span both stages.
        auto wanted=buffered+std::max({1u,immediate,insertStrips})-1;
        // A cold arrangement and its private monitor may both run while
        // another strip consumes the existing compensation padding.
        if(!offline && insertStrips && latencyLayout.total>=256 &&
           std::ranges::any_of(instruments_,[](const auto &source){return source && needsDirectVst3ControlGrid(*source);}))
            wanted=std::max(2u,wanted);
        // An insert can already be using one lane for a delayed source.
        // Reuse the remaining lanes after the strips have been summed.
        const bool largeMix=insertStrips && latencyLayout.total>=512;
        if(!offline && effects_[0].size()>=4){
            unsigned mask=0;
            for(const auto &curve:plan_.pluginAutomation)
                if(curve.isEffect() && !curve.bus && curve.slot<effects_[0].size())mask|=1u<<curve.slot;
            // Reserve an extra lane even when a later slot is fixed.
            if((mask&3u)==3u &&
               std::ranges::all_of(effects_[0],[](const auto &fx){return fx && !remoteBridgeLatency(*fx);})){
                wanted=std::max(2u,wanted);
                // A bridged instrument can feed several native strips and a
                // parallel master. Schedule their DSP together, away from the
                // endpoint thread. The bridge still owns its original clock.
                if(largeMix && insertStrips>=2 && directLimit>=2 && latencyLayout.sourceBudget && bypasses)
                    bypasses->wholeBlockMix=std::ranges::any_of(instruments_,[](const auto &source){
                        return source && remoteBridgeLatency(*source);
                    });
            }
        }
        const bool parallelMix=largeMix && (!latencyLayout.sourceBudget || (bypasses && bypasses->wholeBlockMix));
        while(directWorkerCount_<std::min(directLimit,wanted)){
            try{directWorkers_[directWorkerCount_]=std::make_unique<DirectSourceRender>(!offline,parallelMix);}
            catch(const std::system_error &){break;} // Keep the remaining sources on the audio owner.
            ++directWorkerCount_;
        }
    }
    effectBypasses_=std::move(bypasses);
    const auto sourceLatency=latencyLayout.sourceBudget,total=latencyLayout.total;
    masterLimiterLatency_=latencyLayout.masterLookahead;
    sourceLatencyBudget_=sourceLatency;
    audioRoutes_=std::move(routesForPlayback);
    if(effectBypasses_ && directWorkerCount_ && !offline_ && !sourceLatency)
        for(std::size_t i=0;i<instruments_.size();++i)if(audioRoutes_[i].size()>1)
            effectBypasses_->pairedOutputs[i].resize(audioRoutes_[i].size());
    primaryHistory_={};primaryHistory_.bytes=latencyStorage.bytes;
    for(std::size_t i=0;i<sourceDelays_.size();++i){
        const auto count=i<outputCounts.size()?outputCounts[i]:0;
        for(std::size_t output=0;output<sourceDelays_[i].size();++output)
            if(output<count)sourceDelays_[i][output].prepare(latencyLayout.sourceDelays[i],latencyStorage.sourceCapacity[i]);
            else sourceDelays_[i][output]=LatencyDelay{};
        if(count)primaryHistory_.sourceBytes[i]=std::uint64_t(latencyStorage.sourceCapacity[i])*2*sizeof(float)*count;
    }
    for(std::size_t bus=0;bus<busDelays_.size();++bus){
        if(bus<d.mixer.size()){
            busDelays_[bus].prepare(latencyLayout.busDelays[bus],latencyStorage.busCapacity[bus]);
            limiterDelays_[bus].prepare(latencyLayout.limiterDelays[bus],latencyStorage.limiterCapacity[bus]);
        }else{busDelays_[bus]=LatencyDelay{};limiterDelays_[bus]=LatencyDelay{};}
    }
    for(auto &bus:effectInputLatency_)bus.fill(0);
    for(std::size_t bus=0;bus<d.mixer.size();++bus){
        std::copy(latencyLayout.effectInputs[bus].begin(),latencyLayout.effectInputs[bus].end(),effectInputLatency_[bus].begin());
    }
    auxiliaryInputs_=std::move(auxiliary);
    for(auto &curve:plan_.pluginAutomation)if(curve.isEffect())curve.latencyOffset=effectInputLatency_[curve.bus][curve.slot];
    eqInputLatency_.fill(0);
    std::copy(latencyLayout.eqInputs.begin(),latencyLayout.eqInputs.end(),eqInputLatency_.begin());
    for(auto &bus:eqAutomationReads_)for(auto &read:bus)read.store(true,std::memory_order_relaxed);
    for(auto &curve:plan_.eqAutomation)curve.latencyOffset=eqInputLatency_[curve.target.bus];
    for(auto &curve:plan_.builtinEffectAutomation)curve.latencyOffset=eqInputLatency_[curve.target.bus];
    rebuildPluginAutomationFrames(plan_);
    for(std::size_t bus=0;bus<effectAutomationReads_.size();++bus)
        for(std::size_t slot=0;slot<8;++slot)
            if(!(heldEffects[bus]&(1u<<slot)))
                effectAutomationReads_[bus][slot]=std::move(nextEffectReads[bus][slot]);
    for(const auto &curve:plan_.pluginAutomation)bindings->plugins.push_back({curve.channel,curve.bus,curve.slot,curve.parameter,curve.latencyOffset});
    // EQ read switches are indexed by physical band and parameter. Prepare
    // every target so a loop can add or remove lanes without rebinding DSP.
    for(std::size_t bus=0;bus<d.mixer.size();++bus)
        for(std::size_t band=0;band<maxEqBands;++band)
            for(std::size_t parameter=0;parameter<3;++parameter)
                bindings->eq.push_back({{bus,band,static_cast<EqParameter>(parameter)},eqInputLatency_[bus]});
    bindings->builtinEffectLatency=eqInputLatency_;
    playbackBindings_=std::move(bindings);
    setPlaybackMidi(stoppedMidiPlayback(plan_,instruments_));
    latency_ = std::uint32_t(total);
    inputDelay_.prepare(sourceLatency,latencyStorage.inputCapacity);
    automationLatency_ = sourceLatency;
    parallelInsertLatency_ = latencyLayout.insertBudget;
    busCount_ = d.mixer.size();
    sampleRate_ = sampleRate;
    // Control-thread high water marks. A shorter declaration cannot cancel
    // a release already in flight. Never poll plugin metadata on fader edits.
    preparedTailFrames_=0;
    if(!offline){
        const auto graphTail=[&](const IInstrument *receiver){
            const auto prepared=controls.find(receiver);
            return prepared==controls.end()?finiteTail(receiver):prepared->second.tail;
        };
        for(std::size_t i=0;i<instruments_.size();++i)
            preparedTailFrames_=std::max(preparedTailFrames_,graphTail(independent[i]?independent[i]:instruments_[i].get()));
        if(effectBypasses_){
            for(std::size_t bus=0;bus<effects_.size();++bus)
                for(std::size_t slot=0;slot<effects_[bus].size();++slot)
                    effectBypasses_->tails[bus][slot]=graphTail(effects_[bus][slot].get());
            effectBypasses_->refreshTail();
        }
    }
    updateMix(d);
    reset();
    prepareSf2Opening();
    // Only after rollback is no longer possible. reset() advances the old
    // mirrors' epoch and drops transient gestures without losing manual values.
    for(std::size_t i=0;i<instruments_.size();++i)if(heldChannels&(1u<<i)){
        std::shared_ptr<PreparedProgramPosition> mirror;
        programSources_->swapManualMirror(i,mirror);
        programs->swapManualMirror(i,mirror);
    }
    programSources_=std::move(programs);if(programSources_)programSources_->syncLoopTransport();
    pendingPluginRestarts_={};
    if(primeAfterInsert){
        restartStandbyPrimeTarget_=primeTarget;
        reserveSecondRestartWorker_=primeTarget>=2;
        if(primeTarget)replenishRestartStandby(true);
    }else{
        restartStandby_=std::move(standby);
        spareRestartStandby_=std::move(spare);
        reserveSecondRestartWorker_=bool(spareRestartStandby_);
        surgeRestartStandbys_=std::move(surge);
    }
    directVst3ShadowGraphEligible_=directVst3 && !useProtection && !overrideFile;
    directVst3ShadowPristine_=directVst3ShadowGraphEligible_;
    if(!deferDirectVst3RestartOpening)prepareDirectVst3RestartOpening(0);
    if(directVst3RestartReserveEnabled_ && directVst3 && !useProtection && !overrideFile){
        for(std::size_t i=0;i<preparedChannels_.size();++i){
            const auto &channel=preparedChannels_[i];
            if(channel.kind!="vst3" || hasPreparedProgramSource(i) ||
               instruments_[i]->latencyFrames()!=sourceLatencyBudget_)continue;
            try{
                const auto path=sourceRoot_/pathFromUtf8(channel.asset);
                auto receiver=invokePluginControl(*instruments_[i],[&]{
                    return makeInactiveDirectVst3RestartReceiver(path,sampleRate_,channel.preset);
                });
                reserveInactiveDirectVst3RestartParameters(*receiver,*instruments_[i]);
                directVst3RestartReserve_.emplace(DirectVst3RestartReserve{path,channel.preset,std::move(receiver)});
            }catch(const std::exception &){
                // An unavailable reserve must not prevent the ordinary graph from starting.
            }
            break;
        }
    }
    renderFailure_.store(RenderFailure::None,std::memory_order_relaxed);
}
void AudioEngine::setLoop(bool enabled){
    auto current=loopModeToken();
    while(!loopMode_.compare_exchange_weak(current,((current+2)&~std::uint64_t{1})|std::uint64_t(enabled),
        std::memory_order_relaxed)){}
    if(programSources_)programSources_->syncLoopTransport();
}
namespace {
// The device and renderer must agree on which paths can be separated
// without changing summation order. Snapshot each channel route once.
struct InsertRoutes {
    std::array<int,32> channel;
    std::array<std::uint64_t,32> outputs;
    std::uint64_t shared=0;
    void snapshot(std::size_t count,std::size_t buses,const auto &strips,const auto &routes) noexcept {
        std::uint64_t used=0;
        for(std::size_t i=0;i<count;++i){
            outputs[i]=0;
            const int route=channel[i]=strips[i].route.load(std::memory_order_relaxed);
            const auto add=[&](int output){
                const int bus=output==followChannelMixer?route:output;
                if(bus>=0 && std::size_t(bus)<buses)outputs[i]|=std::uint64_t{1}<<bus;
            };
            if(routes[i].empty())add(route);
            else for(const auto output:routes[i])add(output);
            shared|=used&outputs[i];
            used|=outputs[i];
        }
    }
    std::size_t exclusive(std::size_t i) const noexcept {
        const auto mask=outputs[i];
        return std::has_single_bit(mask) && !(mask&(shared|1u))?std::size_t(std::countr_zero(mask)):0;
    }
};
}
bool AudioEngine::hasMixerOrPluginAutomation() const noexcept {
    return !plan_.pluginAutomation.empty() || !plan_.eqAutomation.empty() || !plan_.builtinEffectAutomation.empty();
}
// Both the stopped device and the render owner use the prepared bindings.
// The device handoff requires a free source clock. The render owner can
// keep instrument ticks while processing shifted mixer ticks downstream.
bool AudioEngine::collectLocalMixerSlots(std::array<std::uint8_t,33> &slots,bool *sourceGrid) const noexcept {
    for(const auto &curve:plan_.pluginAutomation){
        if(!curve.isEffect()){
            if(!sourceGrid)return false;
            *sourceGrid=true;
            continue;
        }
        if(!effectBypasses_)return false;
        const auto index=effectAutomationParameterIndex(curve.bus,curve.slot,curve.parameter);
        if(index==SIZE_MAX || effectAutomationReads_[curve.bus][curve.slot].values[index].latencyControl)return false;
        slots[curve.bus]|=std::uint8_t(1u<<curve.slot);
    }
    return true;
}
bool AudioEngine::hasCompensatedDeviceWork() const noexcept {
    if(offline_ || !sourceWorkerExecutable_.empty() || !directWorkerCount_ ||
       !effectBypasses_ || auxiliaryInputs_ || latency_<512)return false;
    if(livePrograms_ || sourceTransition_ || inputOnly_.load(std::memory_order_relaxed))return false;
    // A bridge qualifies a heavy graph for a dedicated mixer, never for
    // release by itself. Only the audio owner knows which taps are ready.
    if(sourceLatencyBudget_)return effectBypasses_->wholeBlockMix && directWorkerCount_>=2;
    // Otherwise require a full wet block behind a local insert. The stricter
    // per-block checks in renderSegment remain decisive.
    // Audition uses the live controls. The frozen arrangement contributes
    // neither parameter ticks nor automated insert slots to this callback.
    std::array<std::uint8_t,33> localSlots{};
    if(auditionOnly_.load(std::memory_order_relaxed)){
        if(hasPreparedProgramSources())return false;
    }else if(!collectLocalMixerSlots(localSlots))return false;
    InsertRoutes routes;
    routes.snapshot(instruments_.size(),busCount_,channelMix_,audioRoutes_);
    for(std::size_t ch=0;ch<instruments_.size();++ch){
        const auto bus=routes.exclusive(ch);
        if(!bus || !isPluginKind(preparedChannels_[ch].kind) ||
           (programSources_ && programSources_->source(ch)) || !audioInstruments_[ch] ||
           remoteBridgeLatency(*audioInstruments_[ch]) || effects_[bus].size()!=1 ||
           !effectEnabled_[bus][0].load(std::memory_order_relaxed))continue;
        const auto *fx=audioEffects_[bus][0];
        if(fx && !remoteBridgeLatency(*fx) &&
           effectBypasses_->slots[bus][0].latencyBudget()>=fx->latencyFrames()+256u)return true;
    }
    return false;
}
bool AudioEngine::needsPlaybackPrefill() const noexcept {
    // Filling the endpoint advances the entire mix. Keep other plug-ins, live
    // inputs, recording and offline renders on their usual start path.
    if(offline_ || !sourceWorkerExecutable_.empty() || livePrograms_ || mixerBusObserver_)return false;
    if(std::ranges::any_of(preparedEffects_,[](const auto &slots){return !slots.empty();}))return false;
    bool pending=false;
    for(std::size_t i=0;i<preparedChannels_.size();++i){
        const auto &kind=preparedChannels_[i].kind;
        if(!isPluginKind(kind))continue;
        const auto *source=renderInstrument(i);
        if(kind!="vst3" || !source || !canShareDirectVst3Transport(*source))return false;
        // A previously played instance must not hide a newly added one.
        pending=pending || needsDirectVst3Prefill(*source);
    }
    return pending;
}
IInstrument *AudioEngine::renderInstrument(std::size_t i)const noexcept{return programSources_ && programSources_->source(i)?programSources_->source(i):i<instruments_.size()?instruments_[i].get():nullptr;}
static std::uint32_t nativeReadGuard(bool enabled,bool latch) noexcept {
    if(!enabled || !latch)return enabled?1u:0u;
    // A receiver may move to another engine between takes.
    static std::atomic<std::uint32_t> next{0};
    return latchGuardBit|next.fetch_add(1,std::memory_order_relaxed);
}
bool AudioEngine::setNativeTouchReadGuard(std::size_t channel,bool enabled,bool latch){
    if(channel>=instruments_.size())return false;
    auto &guard=nativeTouchReads_[channel];
    const auto token=nativeReadGuard(enabled,latch);
    if(guard.load(std::memory_order_relaxed)!=token){
        // Invalidate cached PCM before the audio owner can use the new policy.
        sourceReadRevisions_[channel].fetch_add(1,std::memory_order_release);
        if(auto *plugin=instrument(channel))plugin->setEditorReadGuard(token);
        guard.store(token,std::memory_order_release);
    }
    return true;
}
bool AudioEngine::setEqAutomationRead(EqAutomationTarget target,bool enabled) noexcept {
    if(target.bus>=busCount_ || target.band>=maxEqBands || std::size_t(target.parameter)>2)return false;
    eqAutomationReads_[target.bus][target.band*3+std::size_t(target.parameter)].store(enabled,std::memory_order_relaxed);return true;
}
bool AudioEngine::setEqLiveParameter(EqAutomationTarget target,double value) noexcept {
    return target.bus<busCount_ && busEffects_[target.bus].setEqManualParameter(target.band,target.parameter,value);
}
bool AudioEngine::setEffectNativeTouchReadGuard(std::size_t bus,std::size_t slot,bool enabled,bool latch){
    if(bus>=effectTouchReads_.size() || slot>=8 || !effect(bus,slot))return false;
    const auto token=nativeReadGuard(enabled,latch);
    effect(bus,slot)->setEditorReadGuard(token);
    effectTouchReads_[bus][slot].store(token,std::memory_order_release);return true;
}
std::size_t AudioEngine::effectAutomationParameterIndex(std::size_t bus,std::size_t slot,std::uint32_t parameter) const noexcept {
    if(bus>=effectAutomationReads_.size() || slot>=8)return SIZE_MAX;
    const auto &reads=effectAutomationReads_[bus][slot];
    const auto found=std::lower_bound(reads.parameters.begin(),reads.parameters.end(),parameter);
    if(found==reads.parameters.end() || *found!=parameter)return SIZE_MAX;
    return std::size_t(found-reads.parameters.begin());
}
AudioEngine::EffectAutomationParameter *AudioEngine::effectAutomationParameter(std::size_t bus,std::size_t slot,std::uint32_t parameter) noexcept {
    const auto index=effectAutomationParameterIndex(bus,slot,parameter);
    return index==SIZE_MAX?nullptr:&effectAutomationReads_[bus][slot].values[index];
}
bool AudioEngine::setEffectParameterAutomationRead(std::size_t bus,std::size_t slot,std::uint32_t parameter,bool enabled){
    if(!effect(bus,slot))return false;
    auto *state=effectAutomationParameter(bus,slot,parameter);
    if(!state)return false;
    state->read.store(enabled,std::memory_order_relaxed);
    return true;
}
void AudioEngine::clearEffectControlEdit() noexcept {
    queuedEffectEdits_.clear();
    effectControlToken_.store(0,std::memory_order_release);
    effectControlEdit_={};
}
void AudioEngine::advanceEffectControlEdit() noexcept {
    if(queuedEffectEdits_.empty()){
        clearEffectControlEdit();
        return;
    }
    effectControlEdit_=queuedEffectEdits_.front();
    queuedEffectEdits_.erase(queuedEffectEdits_.begin());
    effectControlToken_.store(effectControlEdit_.token,std::memory_order_release);
}
bool AudioEngine::editLiveEffectParameter(std::size_t bus,std::size_t slot,const PluginParameter &parameter,double value,bool temporary) {
    auto *plugin=effect(bus,slot);
    if(!plugin || slot>=8 || parameter.readOnly || !std::isfinite(value) || value<0 || value>1 ||
       !plugin->supportsLiveParameter(parameter.id))return false;
    if(!effectParameterNeedsDry(parameter)){
        if(!plugin->setLiveParameter(parameter.id,value))return false;
        if(!temporary)rememberEffectManualParameter(bus,slot,parameter.id,value);
        return true;
    }
    return stageEffectControlEdit(bus,slot,parameter.id,value,temporary);
}
bool AudioEngine::queueEffectEditorParameter(std::size_t bus,std::size_t slot,std::uint32_t parameter,double value,bool deviceStopped,bool temporary){
    auto *state=effectAutomationParameter(bus,slot,parameter);
    auto *plugin=effect(bus,slot);
    if(!state || !state->latencyControl || !plugin || !plugin->supportsLiveParameter(parameter) ||
       !std::isfinite(value) || value<0 || value>1)return false;
    if(!stageEffectControlEdit(bus,slot,parameter,value,temporary))return false;
    return !deviceStopped || settleEffectControlEdit(true);
}
bool AudioEngine::stageEffectControlEdit(std::size_t bus,std::size_t slot,std::uint32_t parameter,double value,bool temporary){
    auto &edit=effectControlEdit_;
    const auto matches=[&](const EffectControlEdit &e){return e.bus==bus && e.slot==slot && e.parameter==parameter;};
    // Keep a pending manual edit ahead of a take so cancelling the take
    // cannot discard the user's last manual setting. A newer manual edit wins.
    if(!temporary)std::erase_if(queuedEffectEdits_,[&](const auto &e){return e.temporary && matches(e);});
    const auto coalesce=[&](EffectControlEdit &e){
        if(!matches(e) || (temporary && e.pending && !e.temporary))return false;
        e.value=value;e.pending=true;e.temporary=temporary;
        return true;
    };
    for(auto &next:queuedEffectEdits_)if(coalesce(next))return true;
    if(edit.token && coalesce(edit))return true;
    if(queuedEffectEdits_.size()>=128)return false;
    const auto token=(++effectControlSerial_<<9) | (bus*8+slot+1);
    if(edit.token){
        queuedEffectEdits_.push_back({bus,slot,parameter,value,token,0,true,temporary});
        return true;
    }
    edit={bus,slot,parameter,value,token,0,true,temporary};
    effectControlToken_.store(token,std::memory_order_release);
    return true;
}
void AudioEngine::cancelEffectTakeEdits(std::size_t bus,std::size_t slot,std::uint32_t parameter) noexcept {
    const auto belongs=[&](const auto &e){return e.temporary && e.bus==bus && e.slot==slot &&
        (parameter==UINT32_MAX || e.parameter==parameter);};
    std::erase_if(queuedEffectEdits_,belongs);
    auto &edit=effectControlEdit_;
    if(edit.pending && belongs(edit)){
        // A previous value can already be in the bridge. Keep its dry
        // interval even if the next coalesced value has been withdrawn.
        if(edit.settleFrame)edit.pending=false;
        else advanceEffectControlEdit();
    }
}
bool AudioEngine::releaseEffectTakeParameter(std::size_t bus,std::size_t slot,std::uint32_t parameter,bool automated,bool deviceStopped){
    // A quick release can precede the dry acknowledgement. Withdraw only
    // this gesture, leaving other held controls and earlier manual edits alone.
    cancelEffectTakeEdits(bus,slot,parameter);
    auto *state=effectAutomationParameter(bus,slot,parameter);
    if(!state)return false;
    if(!automated && (!state->latencyControl || state->temporaryLatencyApplied) &&
       !restoreEffectManualLive(bus,slot,parameter,deviceStopped))return false;
    state->temporaryLatencyApplied=false;
    return true;
}
bool AudioEngine::settleEffectControlEdit(bool deviceStopped) {
    bool ok=true;
    do {
        if(!settleOneEffectControlEdit(deviceStopped))ok=false;
    } while(deviceStopped && effectControlEdit_.token);
    return ok;
}
bool AudioEngine::settleOneEffectControlEdit(bool deviceStopped) {
    auto &edit=effectControlEdit_;
    if(!edit.token)return true;
    // Stop can land after the audio owner has installed a replacement and
    // before the next control tick has reclaimed its ownership.
    auto *plugin=deviceStopped?audioEffects_[edit.bus][edit.slot]:effect(edit.bus,edit.slot);
    if(!deviceStopped && (effectControlDry_.load(std::memory_order_acquire)!=edit.token ||
       effectReplacementPending() || (plugin && plugin->processingSuspendedForRestart())))return true;
    if(edit.pending){
        bool accepted=false;
        try{
            if(plugin){
                const auto before=directVst3ProjectEditSerial(*plugin,edit.parameter);
                accepted=plugin->setLiveParameter(edit.parameter,edit.value);
                const auto after=directVst3ProjectEditSerial(*plugin,edit.parameter);
                edit.projectEditSerial=before!=after?after:0;
                edit.projectEditOwner=edit.projectEditSerial?plugin:nullptr;
            }
        }
        catch(...){advanceEffectControlEdit();return false;}
        if(!accepted){
            advanceEffectControlEdit();
            return false;
        }
        if(edit.temporary){
            if(auto *state=effectAutomationParameter(edit.bus,edit.slot,edit.parameter)){
                state->temporaryLatencyApplied=true;
                state->appliedLive.store(edit.value,std::memory_order_release);
            }
        }else rememberEffectManualParameter(edit.bus,edit.slot,edit.parameter,edit.value);
        edit.pending=false;
        // Some quality edits keep the same latency. Leave enough processed
        // audio for the bridge and its latency notification before fading back.
        const auto bridge=sourceWorkerExecutable_.empty()?0u:sourceBridgeFrames_;
        edit.settleFrame=capturePosition()+std::max<std::uint64_t>(2048,std::uint64_t(bridge)+512);
    }
    if(deviceStopped || capturePosition()>=edit.settleFrame)advanceEffectControlEdit();
    return true;
}
void AudioEngine::rememberEffectManualParameter(std::size_t bus,std::size_t slot,std::uint32_t parameter,double value) noexcept {
    if(!std::isfinite(value) || value<0 || value>1)return;
    if(auto *state=effectAutomationParameter(bus,slot,parameter)){
        state->manual.store(value,std::memory_order_relaxed);
        if(state->latencyControl){
            state->temporaryLatencyApplied=false;
            state->appliedLive.store(value,std::memory_order_release);
        }
    }
}
bool AudioEngine::restoreEffectManualLive(std::size_t bus,std::size_t slot,std::uint32_t parameter,bool deviceStopped) {
    auto *state=effectAutomationParameter(bus,slot,parameter);
    auto *plugin=effect(bus,slot);
    if(!state || !plugin)return false;
    const auto manual=state->manual.load(std::memory_order_relaxed);
    if(!state->latencyControl)return plugin->setLiveParameter(parameter,manual);
    const auto pendingManual=[&](const auto &e){
        return e.pending && !e.temporary && e.bus==bus && e.slot==slot && e.parameter==parameter;
    };
    if(pendingManual(effectControlEdit_) || std::ranges::any_of(queuedEffectEdits_,pendingManual))
        return !deviceStopped || settleEffectControlEdit(true);
    return queueEffectEditorParameter(bus,slot,parameter,manual,deviceStopped);
}
// A soft MIDI remap can invalidate parameter IDs while the direct DSP is
// still running. Keep the restart for the control owner. Offline rendering
// retains its stricter error handling for any rejected events.
static bool rejectedDuringRestart(const IInstrument &plugin,bool offline) noexcept {
    return offline?plugin.processingSuspendedForRestart():plugin.restartInvalidatedEvents();
}
void AudioEngine::restoreEffectAutomationParameter(PlaybackPlanUpdate::EffectRestore &restore) noexcept {
    const auto &target=restore.binding;
    auto *state=effectAutomationParameter(target.bus,target.slot,target.parameter);
    auto *plugin=audioEffects_[target.bus][target.slot];
    if(!state || !plugin)automationError_.store(true,std::memory_order_relaxed);
    else if(!effectQuiesced(target.bus,target.slot) && !plugin->processingSuspendedForRestart()){
        const auto value=state->manual.load(std::memory_order_relaxed);
        if(plugin->setAutomationParameter(target.parameter,value)){
            if(state->latencyControl)state->appliedLive.store(value,std::memory_order_release);
        }else if(!rejectedDuringRestart(*plugin,offline_))automationError_.store(true,std::memory_order_relaxed);
    }
    restore.pending=false;
}
bool AudioEngine::setParameterAutomationRead(std::size_t channel,std::uint32_t parameter,bool enabled) {
    if(automationBindingTransition_.load(std::memory_order_acquire))return false;
    if(programSources_ && programSources_->loopUpdateBlocksReads(channel))return false;
    if(programSources_ && programSources_->source(channel))return programSources_->setAutomationRead(channel,parameter,enabled);
    if(channel>=instruments_.size() || !instruments_[channel]->supportsParameterAutomation(parameter))return false;
    bool changed=false;
    for(std::size_t i=0;i<plan_.pluginAutomation.size();++i){
        const auto &curve=plan_.pluginAutomation[i];
        if(curve.isEffect() || curve.channel!=channel || curve.parameter!=parameter)continue;
        auto &read=pluginAutomationReads_[i];
        if(read.load(std::memory_order_relaxed)==enabled)continue;
        if(!changed){
            sourceReadRevisions_[channel].fetch_add(1,std::memory_order_release);
            changed=true;
        }
        read.store(enabled,std::memory_order_release);
    }
    return true;
}
static bool nativeAuditionMix(const IInstrument *source) noexcept {
    if(dynamic_cast<const Sf2Instrument *>(source))return true;
    const auto *sampler=dynamic_cast<const SamplerInstrument *>(source);
    return sampler && sampler->supportsMidiControlRetarget();
}
static bool isAuditionStateController(unsigned cc) noexcept {
    return cc==7 || cc==10 || cc==11 || cc==64 || cc==66;
}
static bool canRestoreAuditionControl(const IInstrument *source,unsigned cc,unsigned value) noexcept {
    if(dynamic_cast<const SamplerInstrument *>(source))return source->supportsMidiController(cc);
    // AWE32 NRPN 127 can change synth-wide effects, outside the SF2
    // audition channel snapshot. SoundFont and standard parameter state is local.
    const bool parameter=cc==6 || cc==38 || (cc>=96 && cc<=101 && !(cc==99 && value==127));
    // Sound controllers and effect sends only modulate voices in this context.
    const bool modulation=(cc>=70 && cc<=79) || cc==91 || cc==93;
    return isAuditionStateController(cc) || parameter || modulation || cc==0 || cc==1 || cc==32 || cc==33 ||
        cc==120 || cc==121 || cc==123;
}
static bool restartPassiveController(unsigned cc) noexcept {
    return cc<96 && cc!=0 && cc!=32 && cc!=6 && cc!=38 && cc!=66;
}
void AudioEngine::RestartPreviewControls::remember(MidiCCMessage cc) noexcept {
    if(cc.controller==64)damper[cc.channel]=cc.value>=64;
    const auto end=values.begin()+count;
    const auto existing=std::find_if(values.begin(),end,[&](const auto &value){
        return value.channel==cc.channel && value.controller==cc.controller;
    });
    // Keep the final value of each CC, ordered by its last delivery so a
    // plugin mapping two controllers to one parameter keeps their precedence.
    if(existing!=end){std::move(existing+1,end,existing);--count;}
    if(count==values.size()){overflow=true;return;}
    values[count++]=cc;
}
void AudioEngine::RestartPreviewControls::forget(unsigned midiChannel) noexcept {
    damper[midiChannel]=sostenuto[midiChannel]=false;
    const auto end=std::remove_if(values.begin(),values.begin()+count,[&](const auto &cc){return cc.channel==midiChannel;});
    count=std::size_t(end-values.begin());
}
void AudioEngine::setRestartPreviewSostenuto(std::size_t track,unsigned midiChannel,bool down)noexcept{
    auto &controls=restartPreviewControls_[track];
    auto &pedal=controls.sostenuto[midiChannel];
    if(pedal==down)return;
    pedal=down;
    for(auto &key:*livePreview_)if(key.id && key.channel==track && key.midiChannel==midiChannel){
        if(down)key.sostenutoCaptured=!key.released;
        else if(key.sostenutoCaptured){
            key.sostenutoCaptured=false;
            if(key.released){
                if(!audioSourceQuiesced(track))audioInstruments_[track]->noteOff(key.id);
                if(!controls.damper[midiChannel])key={};
            }
        }
    }
}
void AudioEngine::rememberRestartPreviewControl(std::size_t track,unsigned midiChannel,unsigned cc,
        unsigned value,bool program)noexcept{
    auto &controls=restartPreviewControls_[track];
    const bool vst3=preparedChannels_[track].kind=="vst3";
    if(nativeAuditionMix(audioInstruments_[track])){
        if(program)return;
        const bool down=value>=64;
        const bool capture=cc==66 && down && !controls.sostenuto[midiChannel];
        if(isAuditionStateController(cc))controls.remember({midiChannel,cc,value});
        if(cc==66)controls.sostenuto[midiChannel]=down;
        if(cc==121){
            // Reset Controllers keeps volume and pan but clears expression and both pedals.
            controls.damper[midiChannel]=controls.sostenuto[midiChannel]=false;
            const auto end=std::remove_if(controls.values.begin(),controls.values.begin()+controls.count,
                [&](const auto &item){
                    return item.channel==midiChannel &&
                        (item.controller==11 || item.controller==64 || item.controller==66);
                });
            controls.count=std::size_t(end-controls.values.begin());
        }
        if(cc!=64 && cc!=66 && cc!=74 && cc!=120 && cc!=121 && cc!=123)return;
        // Keep the gates and expression of voices that can still be restored.
        // SF2 channel brightness supersedes any earlier per-note value.
        for(auto &key:*livePreview_)if(key.id && key.channel==track && key.midiChannel==midiChannel){
            if(cc==120){key={};continue;}
            if(cc==74){key.brightness=-1;continue;}
            if(capture)key.sostenutoCaptured=!key.released;
            if(cc==66 && !down)key.sostenutoCaptured=false;
            if(cc==121){key.sostenutoCaptured=false;key.pressure=key.brightness=-1;}
            if(cc==123)key.released=true;
            if(key.released && !key.sostenutoCaptured && !controls.damper[midiChannel])key={};
        }
        return;
    }
    if(vst3 && !program && cc==120){
        // All Sound Off ends existing audition voices. Do not resurrect
        // them when a suspended source is replaced, or replay the channel
        // command against arrangement notes on the new receiver.
        for(auto &key:*livePreview_)if(key.id && key.channel==track && key.midiChannel==midiChannel)key={};
        return;
    }
    const bool reset=program || cc==121;
    if(reset){
        if(vst3){
            controls.damper[midiChannel]=false;
            setRestartPreviewSostenuto(track,midiChannel,false);
        }
        controls.forget(midiChannel);
    }else if(restartPassiveController(cc))controls.remember({midiChannel,cc,value});
    if(!vst3)return;
    if(reset || cc==123 || (cc==64 && !controls.damper[midiChannel])){
        for(auto &key:*livePreview_)if(key.id && key.channel==track && key.midiChannel==midiChannel){
            if(cc==123 && !program){
                if(!key.released && !key.sostenutoCaptured && controls.sostenuto[midiChannel] &&
                   !audioSourceQuiesced(track))audioInstruments_[track]->noteOff(key.id);
                if(key.sostenutoCaptured || controls.damper[midiChannel])key.released=true;
                else key={};
            }else if(key.released && !key.sostenutoCaptured)key={};
        }
    }
}
void AudioEngine::setPlaybackMidi(std::shared_ptr<const PreparedMidiPlayback> midi) noexcept {
    if(playbackMidi_==midi)return;
    playbackMidi_=std::move(midi);
    std::uint32_t unsupported=0,eventTracks=0;
    if(!playbackMidi_){
        restartMidiCompatibility_.store(UINT32_MAX,std::memory_order_release);
        return;
    }
    std::array<unsigned,32> eventCounts{};
    for(const auto &event:playbackMidi_->events){
        if(event.channel>=eventCounts.size())continue;
        const auto bit=std::uint32_t(1)<<event.channel;
        eventTracks|=bit;
        if(unsupported&bit)continue;
        if(++eventCounts[event.channel]>16384 || event.address.channel>=16 ||
           (event.kind!=1 && event.kind!=2 && (event.kind!=0 ||
            event.messageKind!=MidiControlKind::Controller || !restartPassiveController(event.controller))))
            unsupported|=bit;
    }
    for(const auto &initial:playbackMidi_->initial){
        if(initial.channel>=eventCounts.size())continue;
        if(std::any_of(initial.prefix.begin(),initial.prefix.end(),[](const auto &message){
            return message.kind!=MidiControlKind::Controller || !restartPassiveController(message.controller);
        }))unsupported|=std::uint32_t(1)<<initial.channel;
    }
    restartMidiCompatibility_.store(unsupported|(std::uint64_t(eventTracks)<<32),std::memory_order_release);
}
bool AudioEngine::canQuiesceOrdinarySource(std::size_t channel) const noexcept {
    const auto masks=restartMidiCompatibility_.load(std::memory_order_acquire);
    const auto bit=std::uint64_t(1)<<channel;
    return !(masks&bit) && (!(masks&(bit<<32)) || preparedChannels_[channel].kind=="vst3");
}
bool AudioEngine::canCarryLiveProgramInput(std::size_t channel) const noexcept {
    return livePrograms_ && liveProgramsChannel_==channel && livePrograms_->accepting() &&
        !liveProgramsPrimed_ && !hasPreparedProgramSource(channel);
}
bool AudioEngine::stopReleasedNativeRestartSource(std::size_t channel) noexcept {
    const auto bit=std::uint32_t(1)<<channel;
    if(!(restartNeedsNativeStopMask_.load(std::memory_order_acquire)&bit))return true;
    // The render owner published this bit after its last access to the DSP.
    // VST3 permits setProcessing(false) on the UI or processing thread.
    try{
        auto &source=*instruments_[channel];
        source.stopProcessing();
        if(!source.takeProcessingError()){
            restartNeedsNativeStopMask_.fetch_and(~bit,std::memory_order_release);
            return true;
        }
    }catch(...){ /* Fall through to normal processing failure recovery. */ }
    sourceProcessingError_.store(true,std::memory_order_release);
    return false;
}
bool AudioEngine::requestSourceQuiescence(std::size_t channel){
    if(channel>=instruments_.size() || !playbackMidi_ || playbackUpdatePending() || effectReplacementPending() ||
       !sourceOverride_.empty() || programOriginRestartPending() || pluginInputPrimed(channel) ||
       !instruments_[channel]->processingSuspendedForRestart())return false;
    if(hasPreparedProgramSource(channel)){
        const auto &kind=preparedChannels_[channel].kind;
        if(!isPluginKind(kind))return false;
    }else if(!canQuiesceOrdinarySource(channel))return false;
    int idle=-1;
    const auto requestedFrame=capturePosition();
    // The audio owner can claim the same ordinary source before this tick.
    if(!sourceRestartRequest_.compare_exchange_strong(idle,int(channel),std::memory_order_acq_rel) &&
       idle!=int(channel))return false;
    sourceRestartRequestedFrame_=requestedFrame;
    return stopReleasedNativeRestartSource(channel);
}
bool AudioEngine::sourceReadyForRestartCapture(std::size_t channel)const noexcept{
    return channel<audioInstruments_.size() && sourceRestartAck_.load(std::memory_order_acquire)==int(channel) &&
        !(restartNeedsNativeStopMask_.load(std::memory_order_acquire)&(std::uint32_t(1)<<channel));
}
bool AudioEngine::waitingForSourceRestartStandby(std::size_t channel){
    if(waitingForNativeRestartRetirement(channel) || sourceRestartHistoryPending(channel))return true;
    if(waitingForFollowingRestart(channel))return true;
    if(hasPreparedProgramSource(channel) || followingRestarts_[channel])return false;
    collectRestartStandby();
    // A burst can consume both reserves while the next empty process is
    // launching. Allow it a bounded head start instead of launching a
    // duplicate on the control owner and competing for the same CPU time.
    return !restartStandby_ && !spareRestartStandby_ && restartStandbyBuild_.valid() &&
           std::chrono::steady_clock::now()<restartStandbyDeadline_;
}
bool AudioEngine::canGrowSourceLatency(std::uint32_t growth)const noexcept{
    if(!growth)return true;
    if(programDelayChangeMask_.load(std::memory_order_acquire) ||
       (programSources_ && !programSources_->canExtendOriginPreviewLatency(growth)))return false;
    const auto fits=[growth](const LatencyDelay &delay){
        return std::uint64_t(delay.delayFrames())+growth<=delay.capacityFrames();
    };
    if(std::uint64_t(latencyFrames())+growth>480000 || !fits(inputDelay_) ||
       !std::all_of(liveProgramDelays_.begin(),liveProgramDelays_.end(),fits))return false;
    // Published source and effect updates hold exclusive access to these
    // offsets until adoption.
    for(std::size_t track=0;track<instruments_.size();++track)
        for(std::size_t port=0;port<std::max(std::size_t(1),audioRoutes_[track].size());++port)
            if(!fits(sourceDelays_[track][port]))return false;
    return true;
}
bool AudioEngine::sourceRestartHistoryPending(std::size_t channel)const noexcept{
    return sourceHistoryGrowth_ && sourceHistoryGrowth_->restartChannel==channel;
}

bool AudioEngine::prepareSourceHistoryGrowth(std::uint32_t growth,std::size_t restartChannel){
    if(!growth || sourceHistoryGrowth_ || std::uint64_t(latencyFrames())+growth>480000 ||
       (programSources_ && !programSources_->canExtendOriginPreviewLatency(growth)))return false;
    const auto clock=renderCursor_->read();
    if(!clock || !clock->accepting)return false;

    auto request=std::make_unique<SourceHistoryGrowth>();
    request->storage=primaryHistory_;
    request->restartChannel=restartChannel;
    auto bytes=primaryHistory_.bytes;
    std::size_t count=1+liveProgramDelays_.size();
    for(const auto &delay:liveProgramDelays_)bytes+=std::uint64_t(delay.capacityFrames())*2*sizeof(float);
    for(std::size_t ch=0;ch<instruments_.size();++ch)count+=std::max(std::size_t(1),audioRoutes_[ch].size());
    request->lines.reserve(count);

    const auto stage=[&](LatencyDelay &active,LatencyDelay *&mirror,std::uint64_t &added){
        const auto target=active.delayFrames()+growth;
        if(target<=active.capacityFrames())return true;
        const auto capacity=latencyHistoryCapacity(target,primaryHistoryReserveFrames);
        const auto required=std::uint64_t(capacity)*2*sizeof(float);
        if(bytes+required>primaryHistoryByteBudget)return false;
        bytes+=required; // Old and new rings coexist throughout the warmup.
        added+=required-std::uint64_t(active.capacityFrames())*2*sizeof(float);
        auto &line=request->lines.emplace_back(SourceHistoryGrowth::Line{&active,{}});
        line.standby.prepare(target,capacity);
        mirror=&line.standby;
        return true;
    };
    std::uint64_t added=0;
    if(!stage(inputDelay_,request->input,added))return false;
    request->storage.bytes+=added;
    for(std::size_t port=0;port<liveProgramDelays_.size();++port)
        if(!stage(liveProgramDelays_[port],request->audition[port],added))return false;
    for(std::size_t ch=0;ch<instruments_.size();++ch){
        added=0;
        for(std::size_t port=0;port<std::max(std::size_t(1),audioRoutes_[ch].size());++port)
            if(!stage(sourceDelays_[ch][port],request->sources[ch][port],added))return false;
        request->storage.replaceSource(ch,request->storage.sourceBytes[ch]+added);
    }
    if(request->lines.empty())return false;
    sourceHistoryGrowth_=std::move(request);
    pendingSourceHistoryGrowth_.store(sourceHistoryGrowth_.get(),std::memory_order_release);
    return true;
}
void AudioEngine::finishSourceHistoryGrowth() noexcept {
    auto *request=pendingSourceHistoryGrowth_.load(std::memory_order_acquire);
    if(!request || !std::ranges::all_of(request->lines,[](const auto &line){return line.standby.hasPreparedHistory();}))return;
    for(auto &line:request->lines)line.active->swapHistory(line.standby);
    request->adopted=true;
    const bool notifyRestart=request->restartChannel!=SIZE_MAX;
    // The control owner reclaims the old rings after all audio accesses.
    pendingSourceHistoryGrowth_.store(nullptr,std::memory_order_release);
    if(notifyRestart)notifyPluginRestartOwner();
}
void AudioEngine::reclaimSourceHistoryGrowth(bool stopped) noexcept {
    if(!sourceHistoryGrowth_)return;
    if(stopped)pendingSourceHistoryGrowth_.store(nullptr,std::memory_order_relaxed);
    else if(pendingSourceHistoryGrowth_.load(std::memory_order_acquire))return;
    if(sourceHistoryGrowth_->adopted)primaryHistory_=sourceHistoryGrowth_->storage;
    sourceHistoryGrowth_.reset();
}
bool AudioEngine::waitingForFollowingRestart(std::size_t channel){
    auto &candidate=followingRestarts_[channel];
    if(!candidate || !candidate->loadingLatency)return false;
    auto &standby=*candidate->standby;
    const auto result=standby.worker.pollVst3Load();
    if(result==PluginWorkerAudioClient::Result::Pending)return true;
    if(result==PluginWorkerAudioClient::Result::Ready){
        try{
            const auto &target=candidate->requested;
            auto &source=*candidate->source;
            source.owned=makeRemotePlugin(sourceWorkerExecutable_,sourceRoot_/pathFromUtf8(target.asset),
                sampleRate_,target.preset,candidate->state,sourceBridgeFrames_,&standby.worker,&standby.render);
            source.latency=source.owned->latencyFrames();
            if(source.latency==*candidate->loadingLatency && !source.owned->processingSuspendedForRestart()){
                candidate->loadingLatency.reset();
                auto &timing=candidate->timing;
                if(timing.channel!=SIZE_MAX){
                    timing.instanceMs=std::chrono::duration<double,std::milli>(
                        std::chrono::steady_clock::now()-candidate->loadStarted).count();
                    timing.worker=isolatedStartupTiming(*source.owned);
                }
                return false;
            }
        }catch(const std::exception &){ /* The normal restart path retries with the current state. */ }
    }
    retireRestartWorker(candidate->source->owned);
    candidate.reset();
    return false;
}
AudioEngine::RestartSourceSnapshot AudioEngine::captureSourceRestartSnapshot(IInstrument &source,bool activateLatency){
    const auto watermark=directVst3ProjectEditWatermark(source);
    auto state=captureRestartingPluginState(source,true,activateLatency);
    if(watermark!=directVst3ProjectEditWatermark(source))
        throw std::runtime_error("VST3 parameter edits changed during restart state capture.");
    return {std::move(state),watermark};
}

std::unique_ptr<AudioEngine::RestartSourceCandidate> AudioEngine::stageRestartSource(
        const Channel &target,std::size_t channel,bool originOnly,bool measure,bool latencyOnly,
        std::optional<RestartSourceSnapshot> capturedState,std::optional<std::uint64_t> quietFrame,RestartWorkerLoad workerLoad){
    using Clock=std::chrono::steady_clock;
    const auto elapsed=[](auto begin,auto end){return std::chrono::duration<double,std::milli>(end-begin).count();};
    const auto started=measure?Clock::now():Clock::time_point{};
    auto result=std::make_unique<RestartSourceCandidate>();
    result->requested=target;
    auto &timing=result->timing;
    if(measure){
        timing.channel=channel;
        timing.quiescedFrame=quietFrame.value_or(sourceRestartQuiescedFrame_.load(std::memory_order_relaxed));
        // A callback-owned request and its acknowledgement share a frame.
        timing.requestFrame=std::min(sourceRestartRequestedFrame_,timing.quiescedFrame);
        timing.prepareStartFrame=capturePosition();
    }
    auto *old=instruments_.at(channel).get();
    result->origin=old;
    if(!stopReleasedNativeRestartSource(channel))return {};
    auto snapshot=capturedState?std::move(*capturedState):captureSourceRestartSnapshot(*old);
    result->state=std::move(snapshot.state);
    const auto announced=target.kind=="vst3"?old->announcedRestartLatency():std::nullopt;
    result->latencyNotification=announced.has_value();
    // The VST3 origin may be quiesced independently for a pure latency
    // request. Other VST3 invalidations still need ordinary graph recovery.
    if(((originOnly && target.kind=="vst3") || latencyOnly) && !announced)return {};
    const auto oldLatency=old->latencyFrames();
    RestartSourceSnapshot activated;
    std::optional<std::uint32_t> activatedLatency;
    const auto captureActivation=[&]{
        activated=captureSourceRestartSnapshot(*old,true);
        activatedLatency=old->announcedRestartLatency();
    };
    std::exception_ptr activationFailure;
    if(announced==oldLatency){
        // Some VST3 processors serialize their new latency only after
        // activation. Obtain that state before initializing a replacement.
        // Keep the original snapshot for plugins that can restore directly.
        try{captureActivation();}
        catch(const std::runtime_error &){activationFailure=std::current_exception();}
    }
    const auto captured=measure?Clock::now():Clock::time_point{};
    if(measure)timing.captureMs=elapsed(started,captured);
    const auto path=sourceRoot_/pathFromUtf8(target.asset);
    auto staged=std::make_shared<PreparedPluginSource>();
    const bool useActivated=activatedLatency && *activatedLatency!=oldLatency;
    const auto expectedLatency=useActivated?activatedLatency:announced;
    const bool canPreload=workerLoad!=RestartWorkerLoad::Synchronous && expectedLatency && *expectedLatency!=oldLatency;
    if(workerLoad==RestartWorkerLoad::AsyncOnly && !canPreload)return {};
    auto standby=takeRestartStandby();
    if(canPreload && standby &&
       standby->worker.beginVst3Load(path,sampleRate_,target.preset,useActivated?activated.state:result->state)){
        if(useActivated)result->state=std::move(activated.state);
        timing.preloadedWorker=true;
        timing.initializedFromActivatedState=useActivated;
        result->loadingLatency=expectedLatency;
        result->loadStarted=Clock::now();
        result->source=std::move(staged);
        result->standby=std::move(standby);
        return result;
    }
    if(workerLoad==RestartWorkerLoad::AsyncOnly){
        // No load was sent. Keep the empty reserve for the ordinary path.
        if(standby)restartStandby_=std::move(standby);
        return {};
    }
    const auto instantiate=[&](const std::string &state){
        timing.preloadedDirectVst3=false;
        if(!originOnly && !offline_ && announced && directVst3RestartReserve_ &&
           directVst3RestartReserve_->path==path && directVst3RestartReserve_->index==target.preset
#ifdef _WIN64
           && directPluginOwner(*directVst3RestartReserve_->instrument)==directPluginOwner(*old)
#endif
        ){
            auto receiver=std::move(directVst3RestartReserve_->instrument);
            directVst3RestartReserve_.reset();
            try{
                restoreInactiveDirectVst3RestartReceiver(*receiver,state,measure?&timing.directVst3:nullptr);
                timing.preloadedDirectVst3=true;
                return receiver;
            }catch(const std::exception &){
                // A failed restore leaves a partially initialized receiver. Use the existing cold path.
            }
        }
        // A VST3 restart transfers edits from the previous controller. Both
        // snapshots and the replacement must share the same SDK owner.
        auto plugin=sourceWorkerExecutable_.empty()?invokePluginControl(*old,[&]{
                return announced && !offline_?
                    makeVst3ForLatencyRestart(path,sampleRate_,target.preset,state,measure?&timing.directVst3:nullptr):
                    makePlaybackPlugin(path,sampleRate_,target.preset,state,sourceBridgeFrames_);
            })
            :makeRemotePlugin(sourceWorkerExecutable_,path,sampleRate_,target.preset,state,sourceBridgeFrames_,
                              standby?&standby->worker:nullptr,standby?&standby->render:nullptr);
        if(offline_)plugin->setOfflineRender(true);
        return plugin;
    };
    const auto keepsPorts=[&](const IInstrument &candidate){
        return samePluginPortLayout(old->outputBusInfo(),candidate.outputBusInfo()) &&
               samePluginPortLayout(old->inputBusInfo(),candidate.inputBusInfo());
    };
    if(activatedLatency && *activatedLatency!=oldLatency){
        try{
            auto candidate=instantiate(activated.state);
            // An independent origin must keep its existing ports. Ordinary
            // sources reconcile the replacement's port identities below.
            if(candidate->latencyFrames()==*activatedLatency && !candidate->processingSuspendedForRestart() &&
               (!originOnly || keepsPorts(*candidate))){
                result->state=std::move(activated.state);
                snapshot.projectEditWatermark=activated.projectEditWatermark;
                staged->owned=std::move(candidate);
                timing.initializedFromActivatedState=true;
            }
        }catch(const std::runtime_error &){ /* Retry through the original snapshot below. */ }
    }
    if(!staged->owned){
        staged->owned=instantiate(result->state);
        if(announced && staged->owned->latencyFrames()==oldLatency && keepsPorts(*staged->owned)){
            if(activationFailure)std::rethrow_exception(activationFailure);
            if(activated.state.empty())captureActivation();
            if(!activatedLatency)return {};
            if(timing.directVst3.constructionAttempts)
                restoreVst3RestartState(*staged->owned,activated.state,timing.directVst3);
            else restorePluginState(*staged->owned,activated.state);
            if(staged->owned->latencyFrames()!=*activatedLatency)return {};
            result->state=std::move(activated.state);
            snapshot.projectEditWatermark=activated.projectEditWatermark;
        }
    }
    if(measure){
        timing.instanceMs=elapsed(captured,Clock::now());
        timing.worker=isolatedStartupTiming(*staged->owned);
    }
    staged->latency=staged->owned->latencyFrames();
    if(latencyOnly && (staged->latency==oldLatency || !keepsPorts(*staged->owned)))return {};
    if(staged->owned->processingSuspendedForRestart())return {};
    if(!originOnly && !offline_ && snapshot.projectEditWatermark && announced && staged->latency!=oldLatency && keepsPorts(*staged->owned))
        staged->restartProjectEdits=Vst3RestartEditRoute{nullptr,*snapshot.projectEditWatermark};
    result->source=std::move(staged);
    result->standby=std::move(standby);
    return result;
}

bool AudioEngine::prepareNativeRestartGroup(const Document &document,std::size_t primary,
                                            std::uint32_t requested,bool measure){
    if(offline_ || !sourceWorkerExecutable_.empty() || livePrograms_ ||
       document.channels[primary].kind!="vst3" || hasPreparedProgramSource(primary))return false;
    const auto ready=restartPreflightMask_.load(std::memory_order_acquire)&requested&
        ~restartNeedsNativeStopMask_.load(std::memory_order_acquire);
    auto &first=followingRestarts_[primary];
    // Acknowledging the primary can wake the control thread before the
    // companion mask is published. Give a known burst one visit to pair an
    // unbuffered source with a companion that can cover a full replay.
    if(!ready && (first || std::popcount(requested)<2 ||
                  instruments_[primary]->latencyFrames()<sourceLatencyBudget_))return false;
    try{
        if(!first){
            first=stageRestartSource(document.channels[primary],primary,false,measure);
            // Give another suspended source its own control tick. Never
            // delay a layout rebuild to look for a latency-only cohort.
            return first && first->latencyNotification &&
                samePluginPortLayout(first->origin->outputBusInfo(),first->source->owned->outputBusInfo()) &&
                samePluginPortLayout(first->origin->inputBusInfo(),first->source->owned->inputBusInfo());
        }
        if(!first->latencyNotification ||
           !samePluginPortLayout(first->origin->outputBusInfo(),first->source->owned->outputBusInfo()) ||
           !samePluginPortLayout(first->origin->inputBusInfo(),first->source->owned->inputBusInfo()))return false;
        for(auto bits=ready;bits;bits&=bits-1){
            const auto track=std::size_t(std::countr_zero(bits));
            const auto &target=document.channels[track];
            if(target.kind!="vst3" || hasPreparedProgramSource(track))continue;
            if(followingRestarts_[track])return false;
            auto candidate=stageRestartSource(target,track,false,measure,false,{},restartPreflightFrames_[track]);
            if(candidate)followingRestarts_[track]=std::move(candidate);
            // Only one new SDK instance may be loaded in this tick. The
            // primary already has a snapshot and can publish on this visit.
            return false;
        }
    }catch(const std::exception &){ /* Use the normal single-source path. */ }
    return false;
}
void AudioEngine::preloadIsolatedRestartGroup(const Document &document,std::size_t primary,
                                              std::uint32_t requested,bool measure){
    if(offline_ || sourceWorkerExecutable_.empty() || livePrograms_ ||
       document.channels[primary].kind!="vst3" || hasPreparedProgramSource(primary) ||
       !sourceReadyForRestartCapture(primary))return;
    const auto parked=restartPreflightMask_.load(std::memory_order_acquire)&requested;
    // The render owner may acknowledge the primary just before it publishes
    // its companion mask. Do not serialize a known burst on that window.
    if(!parked && std::popcount(requested)<2)return;
    auto &first=followingRestarts_[primary];
    try{
        if(!first){
            collectRestartStandby();
            if(!restartStandby_)return;
            first=stageRestartSource(document.channels[primary],primary,false,measure,false,{},{},
                                     RestartWorkerLoad::AsyncOnly);
        }
        if(!first || !first->loadingLatency)return;
        // Begin loads while the primary worker is initializing. Capture only
        // already parked VST3 receivers, with the same four-track transaction
        // bound as publication. Pending companions never block a ready primary.
        for(auto bits=parked&~first->preloadConsidered;bits && std::popcount(first->preloadConsidered)<3;bits&=bits-1){
            const auto track=std::size_t(std::countr_zero(bits));
            if(followingRestarts_[track] || document.channels[track].kind!="vst3" || hasPreparedProgramSource(track))continue;
            collectRestartStandby();
            if(!restartStandby_)break;
            first->preloadConsidered|=std::uint32_t(1)<<track;
            followingRestarts_[track]=stageRestartSource(document.channels[track],track,false,measure,false,{},
                restartPreflightFrames_[track],RestartWorkerLoad::AsyncOnly);
        }
    }catch(const std::exception &){ /* The ordinary restart path handles failed loads. */ }
}
void AudioEngine::stageFollowingSourceRestart(const Document &document,std::uint32_t requested,bool measure,
                                                     std::size_t justQueued){
    if(offline_ || !playbackUpdatePending() || effectReplacementPending() || programOriginRestartPending())return;
    auto excluded=sourceTransitionMask_.load(std::memory_order_acquire);
    if(justQueued<32)excluded|=std::uint32_t(1)<<justQueued;
    bool awaitingAdoption=false;
    if(!excluded && sourceWorkerExecutable_.empty() && !livePrograms_){
        // The callback may take this plan, but only this control owner reclaims
        // it. Read the published identities, not callback-owned adoption state.
        const auto *queued=pendingPlan_.load(std::memory_order_acquire);
        if(queued && !queued->loopBoundary && queued->sourceMask && !queued->programSourceReplacementMask &&
           std::ranges::all_of(queued->sources,[](const auto &source){
               return source.capturedRestartState && source.descriptor.kind=="vst3";
           })){
            excluded=queued->sourceMask;
            awaitingAdoption=true;
        }
    }
    if(!excluded)return;
    collectRestartStandby();
    if(!sourceWorkerExecutable_.empty() && !restartStandby_ && !spareRestartStandby_)return;
    const auto preflight=restartPreflightMask_.load(std::memory_order_acquire);
    const auto acknowledged=sourceRestartAck_.load(std::memory_order_acquire);
    const auto active=acknowledged>=0?std::uint32_t(1)<<acknowledged:0u;
    const auto candidates=requested&~excluded&(awaitingAdoption?preflight:(preflight|active));
    for(auto pending=candidates;pending;pending&=pending-1){
        const auto index=std::size_t(std::countr_zero(pending));
        if(index>=document.channels.size() || followingRestarts_[index] || hasPreparedProgramSource(index))continue;
        if(awaitingAdoption && (document.channels[index].kind!="vst3" || !canQuiesceOrdinarySource(index) ||
           !instruments_[index]->processingSuspendedForRestart() || pluginInputPrimed(index)))continue;
        try{
            const auto quietFrame=(preflight&(std::uint32_t(1)<<index))?
                std::optional{restartPreflightFrames_[index]}:std::nullopt;
            auto candidate=stageRestartSource(document.channels[index],index,false,measure,awaitingAdoption,{},quietFrame,
                sourceWorkerExecutable_.empty()?RestartWorkerLoad::Synchronous:RestartWorkerLoad::PreferAsync);
            if(candidate){
                candidate->timing.preparedDuringPreviousHandoff=true;
                followingRestarts_[index]=std::move(candidate);
            }
        }catch(const std::exception &){ /* The regular restart path still handles failure. */ }
        // Keep each control tick bounded to a single early SDK initialization.
        return;
    }
}

static std::optional<PlaybackPlanUpdate::Source::DirectShadowBinding> makeDirectShadowBinding(
        const PlaybackPlanUpdate::Source &source,const Channel &installed,const IInstrument &retiring,
        const IInstrument &incoming,std::uint32_t budget) {
    const auto &replacement=source.descriptor;
    if(!source.capturedRestartState || !source.native || source.native->owner!=std::this_thread::get_id() ||
       !source.native->worker.empty() || source.native->offline || &retiring==&incoming ||
       installed.kind!="vst3" || replacement.kind!=installed.kind || replacement.id!=installed.id ||
       replacement.asset!=installed.asset || replacement.preset!=installed.preset ||
       replacement.mixer!=installed.mixer || replacement.pluginOutputRoutes!=installed.pluginOutputRoutes ||
       replacement.pluginOutputIds!=installed.pluginOutputIds ||
       replacement.vst3OutputIdentities!=installed.vst3OutputIdentities)return {};
    const auto oldLatency=retiring.latencyFrames(),newLatency=incoming.latencyFrames();
    const auto &outputs=source.native->outputs;
    if(oldLatency==newLatency || oldLatency>budget || newLatency>budget || newLatency!=source.native->latency ||
       source.delayFrames!=budget-newLatency || outputs.empty() || outputs.size()>8 ||
       source.routes.size()>outputs.size() || retiring.outputBusCount()!=outputs.size() ||
       incoming.outputBusCount()!=outputs.size() || retiring.inputBusCount()!=source.restartInputs.size() ||
       incoming.inputBusCount()!=source.restartInputs.size())return {};
    try{
        // The certificate pairs these exact old and new native processors.
        // Supplying them in reverse cannot satisfy the restart-state check.
        if(!directVst3ProjectEditWatermark(retiring) || !directVst3ProjectEditWatermark(incoming) ||
           !samePluginPortLayout(retiring.outputBusInfo(),outputs) ||
           !samePluginPortLayout(incoming.outputBusInfo(),outputs) ||
           !samePluginPortLayout(retiring.inputBusInfo(),source.restartInputs) ||
           !samePluginPortLayout(incoming.inputBusInfo(),source.restartInputs))return {};
        const auto oldState=directVst3ShadowState(retiring),newState=directVst3ShadowState(incoming);
        if(!oldState || !oldState->latencyRestart || !newState || newState->latencyRestart ||
           incoming.processingSuspendedForRestart())return {};
        return PlaybackPlanUpdate::Source::DirectShadowBinding{
            &retiring,&incoming,oldLatency,newLatency,oldState->editRevision,newState->editRevision};
    }catch(const std::exception &){return {};} // A shadow never gates restart publication.
}

bool AudioEngine::resetPrimedSourceRestart(PlanUpdate &update){
    for(auto &source:update.sources){
        auto &native=*source.native;
        auto &candidate=source.instrument?source.instrument:native.owned;
        auto valid=[&](const IInstrument &instrument){
            return !instrument.processingSuspendedForRestart() && instrument.latencyFrames()==native.latency &&
                samePluginPortLayout(instrument.outputBusInfo(),native.outputs) &&
                instrument.inputBusCount()==source.restartInputs.size() &&
                samePluginPortLayout(instrument.inputBusInfo(),source.restartInputs);
        };
        // Preset state and reactivation need not clear a VST3's voices or
        // other DSP history. A discarded preroll requires a clean instance.
        const auto path=sourceRoot_/pathFromUtf8(source.descriptor.asset);
        auto fresh=sourceWorkerExecutable_.empty()?invokePluginControl(*candidate,[&]{
                return makeVst3ForLatencyRestart(path,sampleRate_,source.descriptor.preset,source.descriptor.pluginState);
            }):
            makeRemotePlugin(sourceWorkerExecutable_,path,sampleRate_,source.descriptor.preset,
                             source.descriptor.pluginState,sourceBridgeFrames_);
        if(!valid(*fresh))return false;
        native.detach(candidate.get());
        retireRestartWorker(candidate);
        candidate=std::move(fresh);
        if(const auto binding=source.directShadowBinding){
            const auto *retiring=instruments_[source.channel].get();
            source.directShadowBinding.reset();
            if(retiring==binding->retiring){
                const auto refreshed=makeDirectShadowBinding(source,preparedChannels_[source.channel],
                                                             *retiring,*candidate,sourceLatencyBudget_);
                if(refreshed && refreshed->retiringEditRevision==binding->retiringEditRevision)
                    source.directShadowBinding=refreshed;
            }
        }
        source.manualMirror.reset();
        for(auto &delay:*source.delays)delay.reset();
    }
    update.adoptionTime.reset();
    update.primedSourceRestart=false;
    return true;
}

bool AudioEngine::sourceRestartReadsUnchanged(const PlanUpdate &update) const noexcept {
    for(const auto &source:update.sources)if(nativeTouchReads_[source.channel].load(std::memory_order_acquire) ||
       (programSources_ && programSources_->ordinaryHasManualHistory(source.channel)))return false;
    for(std::size_t i=0;i<update.plan.pluginAutomation.size();++i){
        const auto &curve=update.plan.pluginAutomation[i];
        if(!curve.isEffect() && (update.sourceMask&(std::uint32_t(1)<<curve.channel)) &&
           !pluginAutomationReads_[i].load(std::memory_order_acquire))return false;
    }
    // A control change can invalidate already rendered history even if the
    // UI has put Read back in its original state before adoption.
    return std::ranges::all_of(update.sources,[&](const auto &source){
        return source.primedReadRevision==sourceReadRevisions_[source.channel].load(std::memory_order_acquire);
    });
}

static bool longSingleRestartAtAnchor(const PlaybackPlanUpdate &update,const PlaybackPlanUpdate::AdoptionTime &cut) noexcept {
    return update.sources.size()==1 && update.sourceWarmFrames>std::max<std::uint64_t>(cut.anchor.callbackFrames,256) &&
        cut.restartTransportFrame==cut.anchor.frame+cut.anchor.transportIteration;
}

bool AudioEngine::primeSourceRestart(PlanUpdate &update,const PlanUpdate::AdoptionTime *resume){
    const bool isolated=!sourceWorkerExecutable_.empty();
    // Initial preparation may decline and leave a cold handoff available.
    // A queued retry must keep its warmed state aligned or report failure.
    if(offline_ || livePrograms_ || programSourceMask() ||
       !update.sourceWarmFrames || update.sourceWarmFrames>16384)return !resume;
    if(!resume)for(auto &source:update.sources)
        source.primedReadRevision=sourceReadRevisions_[source.channel].load(std::memory_order_acquire);
    auto anchor=renderCursor_->read();
    if(!anchor || anchor->mode!=PlaybackCursorMode::Playing || playbackUpdatePending() ||
       planRejected_.load(std::memory_order_acquire) || sourceProcessingError_.load(std::memory_order_acquire) ||
       !sourceRestartReadsUnchanged(update))return !resume;
    // Audio may have published Playing before the control owner reclaimed
    // the prior handoff. Its clock is valid once that transaction is reclaimed.
    anchor->accepting=true;
    if(resume && !samePrimedSourceClock(*resume,*anchor))return false;
    const auto instrumentFor=[](PlanUpdate::Source &source) -> IInstrument & {
        return source.instrument?*source.instrument:*source.native->owned;
    };
    const auto selected=[&](std::size_t channel){return update.sourceMask&(std::uint32_t(1)<<channel);};
    // Program selection, parameter-number sequences and destructive CCs
    // cannot be recreated from the ordinary controller checkpoints.
    const auto supported=[](const auto &e){return e.messageKind==MidiControlKind::Controller && restartPassiveController(e.controller);};
    if(std::ranges::any_of(update.plan.midiEvents,[&](const auto &e){
           return selected(e.channel) && (e.kind>2 || (e.kind==0 && !supported(e)));
       }) || std::ranges::any_of(update.plan.midiInitial,[&](const auto &initial){
           return selected(initial.channel) && std::ranges::any_of(initial.prefix,[](const auto &command){
               return command.kind!=MidiControlKind::Controller || !restartPassiveController(command.controller);
           });
       }))return !resume;
    const auto iteration=anchor->transportIteration;
    const auto now=iteration+anchor->frame;
    const auto period=std::max<std::uint64_t>(anchor->callbackFrames,256);
    const bool longDirectReplay=!isolated && update.sourceWarmFrames>period;
    auto deadline=UINT64_MAX;
    bool unbufferedDirectSource=false;
    std::array<std::uint64_t,32> oldAudioEnds{};
    for(auto &source:update.sources){
        if(source.descriptor.kind!="vst3" || !source.native || (!source.instrument && !source.native->owned))return !resume;
        const auto &old=*instruments_[source.channel];
        const auto &candidate=instrumentFor(source);
        // The replay fills the established mixer budget. A latency decrease
        // transfers more of that delay from the processor into the host.
        if(!old.announcedRestartLatency() || source.native->latency==old.latencyFrames() ||
           !samePluginPortLayout(old.outputBusInfo(),source.native->outputs) ||
           !samePluginPortLayout(old.inputBusInfo(),source.restartInputs) ||
           !samePluginPortLayout(candidate.inputBusInfo(),source.restartInputs))return !resume;
        const auto cut=isolated?isolatedRestartTransportCut(old):directVst3RestartTransportCut(old);
        const auto oldLatency=old.latencyFrames();
        const auto padding=isolated?sourceBridgeFrames_:
            oldLatency<sourceLatencyBudget_?sourceLatencyBudget_-oldLatency:0u;
        // A direct source has no worker bridge. Only count compensation
        // already in the graph, and reserve valid old audio for the fade.
        const auto overlap=isolated?0u:restartSourceFadeFrames;
        if(!cut || *cut>now || (isolated && !padding) || *cut>=UINT64_MAX-padding)return !resume;
        oldAudioEnds[source.channel]=*cut+padding;
        unbufferedDirectSource|=!isolated && padding==0;
        const auto sourceDeadline=*cut+(padding>overlap?padding-overlap:0);
        // A source with no full overlap left must not consume a companion's
        // valid PCM window. It uses its own remaining fade at adoption.
        if(!longDirectReplay || sourceDeadline>now)
            deadline=std::min(deadline,sourceDeadline);
    }
    if(deadline==UINT64_MAX)deadline=now;
    const bool remainingAudio=deadline>now;
    const bool directWithoutCover=!isolated && !remainingAudio;
    // A single full-budget receiver has no PCM to drain. Prepare its new
    // compensation before adopting so it can sound on the adoption frame.
    constexpr unsigned maxSingleReplayFrames=4096;
    const bool singleLongReplay=longDirectReplay && directWithoutCover && unbufferedDirectSource &&
        update.sources.size()==1 && update.sourceWarmFrames<=maxSingleReplayFrames;
    if(longDirectReplay && (update.sourceLatencyGrowth || (directWithoutCover && !singleLongReplay)))return !resume;
    // Give an uncovered source the current boundary on its first retry if
    // its warmed cut has already been rendered. Subsequent retries use the usual lead.
    const bool retryAtBoundary=resume && update.primedSourceRestartRetries==1 &&
        now>resume->restartTransportFrame && longSingleRestartAtAnchor(update,*resume);
    const bool singleAtBoundary=singleLongReplay && (!resume || retryAtBoundary) &&
        (!anchor->loop || !iteration || anchor->frame!=anchor->loopStart);
    const bool atBoundary=directWithoutCover && now>=update.sourceWarmFrames &&
        (!singleLongReplay || singleAtBoundary);
    // For a mixed batch, give a silent direct source the first available
    // block while the buffered companions still cover the replay. A retry
    // keeps the regular lead so it has time to catch a moving cursor.
    const std::uint64_t lead=singleLongReplay?period:
        atBoundary?0:directWithoutCover?restartSourceFadeFrames:(isolated?3:2)*period;
    const auto initialLead=longDirectReplay && unbufferedDirectSource && !resume?period:lead;
    auto through=atBoundary?now:!remainingAudio?now+lead:isolated?deadline:now+std::min(deadline-now,initialLead);
    std::uint64_t loopSpan=0;
    if(anchor->loop){
        if(anchor->loopEnd<=anchor->loopStart || anchor->frame>=anchor->loopEnd)return !resume;
        loopSpan=anchor->loopEnd-anchor->loopStart;
        if(iteration%loopSpan)return !resume;
        // Prefer the current pass if there is room to rebuild the whole delay
        // there. A shorter loop lets the old bridge play to its deadline,
        // which can be several passes after the old DSP stopped.
        if(remainingAudio && loopSpan>=update.sourceWarmFrames)
            through=std::min(through,iteration+anchor->loopEnd-1);
        if(through>=anchor->loopEnd && (through-anchor->loopEnd)%loopSpan==0)--through;
    }
    if(through<now || (!atBoundary && through==now) || through<update.sourceWarmFrames)return !resume;
    const auto loopOffsetAt=[&](std::uint64_t frame){
        return loopSpan && frame>=anchor->loopEnd?((frame-anchor->loopEnd)/loopSpan+1)*loopSpan:std::uint64_t(0);
    };
    const auto finish=through-loopOffsetAt(through);
    if(finish>=update.plan.length)return !resume;
    const auto warmStart=resume?resume->restartTransportFrame:through-update.sourceWarmFrames;
    // A small plugin delay does not bound how long the control owner
    // takes to observe a missed device boundary. Give a direct receiver
    // without buffered old audio enough room to catch up across callbacks.
    const auto delayReplayLimit=4ull*update.sourceWarmFrames;
    const auto directReplayLimit=std::min(4ull*period,4096ull);
    const auto maxRetryFrames=singleLongReplay?directReplayLimit:
        directWithoutCover?std::max(delayReplayLimit,directReplayLimit):delayReplayLimit;
    if(warmStart>=through || (resume && through-warmStart>maxRetryFrames))return !resume;
    const auto maxExtendedReplay=resume?maxRetryFrames:
        singleLongReplay?update.sourceWarmFrames+directReplayLimit:UINT64_MAX;
    const auto warmOffset=loopOffsetAt(warmStart);
    const auto begin=warmStart-warmOffset;
    auto adoption=PlanUpdate::AdoptionTime{*anchor,finish,0,through};
    const auto &plan=update.plan;
    const auto tempoBeat=[&](std::uint64_t frame){return plan.tempo.beatAt(double(frame)/sampleRate_);};
    using NoteCursor=PlaybackEvents::const_iterator;
    const auto noteAt=[&](std::uint64_t frame){return std::lower_bound(plan.events.begin(),plan.events.end(),frame,
        [](const auto &event,auto at){return event.frame<at;});};
    const auto endNote=noteAt(loopSpan?anchor->loopEnd:update.plan.length);
    const auto midiAt=[&](std::uint64_t frame){return std::lower_bound(plan.midiEvents.begin(),plan.midiEvents.end(),frame,
        [](const auto &event,auto at){return event.frame<at;});};
    const auto firstMidi=midiAt(begin),endMidi=midiAt(loopSpan?anchor->loopEnd:update.plan.length);
    const auto consumed=std::size_t(firstMidi-plan.midiEvents.begin());
    using MidiCursor=std::vector<RenderPlan::MidiEvent>::const_iterator;
    struct Priming {std::uint64_t clock,loopOffset;NoteCursor note;MidiCursor midi;};
    std::array<Priming,32> progress;
    auto initialize=[&](PlanUpdate::Source &source){
        auto &instrument=instrumentFor(source);
        instrument.setPlaybackPreparation(true,{},true);
        progress[source.channel]={warmStart,warmOffset,noteAt(begin),firstMidi};
        if(resume)return true;
        for(const auto &checkpoints:source.restartControllers){
            const auto next=std::upper_bound(checkpoints.begin(),checkpoints.end(),consumed,
                [](auto index,const auto &checkpoint){return index<checkpoint.consumed;});
            if(next==checkpoints.begin())continue;
            const auto &state=*std::prev(next);
            if(!state.state.empty() && !instrument.restoreMidiControlState(state.address,state.state))return false;
        }
        for(const auto &delta:update.deltas){
            const auto &voice=delta.after;
            const auto &note=voice.on;
            if(!note.id || note.channel!=source.channel || note.frame>=begin)continue;
            const auto gate=voice.gates.empty()?MidiGateState{voice.end>=begin,note.midiReleased,note.midiSostenuto}:
                midiGateAt(voice.gates,begin,false);
            if(!gate.active)continue;
            if(!instrument.seekNoteWithMidi(note.id,voice.valueAt(0,begin,note.hz),note.velocity,
                    voice.historyAt(begin,sampleRate_),{note.midi.context,mpeInputNoteChannel(instrument,note.midi.channel,note.mpeMember)}))return false;
            auto identity=note.playback;identity.iteration=warmOffset;
            instrument.bindPlaybackVoice(note.id,identity);
            const auto pressure=voice.valueAt(1,begin,note.pressure);
            const auto brightness=voice.valueAt(2,begin,note.brightness);
            if(pressure>=0 && instrument.supportsPressure())instrument.setPressure(note.id,pressure);
            if(brightness>=0 && instrument.supportsBrightness())instrument.setBrightness(note.id,brightness);
            if((gate.released || gate.sostenuto) && !instrument.restoreMidiNoteState(note.id,gate.released,gate.sostenuto))return false;
        }
        return true;
    };
    const auto loopNote=noteAt(anchor->loopStart);
    const auto loopMidi=midiAt(anchor->loopStart);
    auto prime=[&](PlanUpdate::Source &source,std::uint64_t limit){
        auto &instrument=instrumentFor(source);
        auto &[clock,offset,next,midi]=progress[source.channel];
        std::array<float,512> pcm{};
        const auto advance=[&]{while(next!=endNote && next->channel!=source.channel)++next;};
        const auto advanceMidi=[&]{while(midi!=endMidi && midi->channel!=source.channel)++midi;};
        const auto applyAutomation=[&](std::uint64_t controlFrame){
            for(const auto &curve:plan.pluginAutomation)if(!curve.isEffect() && curve.channel==source.channel && !curve.curve.points.empty()){
                if(!instrument.setAutomationParameter(curve.parameter,curve.controlValueAt(controlFrame,offset?anchor->loopStart:0)))return false;
            }
            return true;
        };
        advance();
        advanceMidi();
        while(clock<limit){
            const bool wrap=loopSpan && clock-offset==anchor->loopEnd;
            if(wrap){
                // Reset only the playback voices and controls. The isolated
                // bridge still owns the outgoing pass's deferred audio.
                instrument.silence();
                instrument.clearMidiControls(true);
                for(const auto &state:plan.loopMidi)if(state.channel==source.channel){
                    if(state.sostenuto>=64 || !instrument.restoreMidiControlState(state.address,state.state))return false;
                    instrument.setMidiExpressionResets(state.address,state.pressureReset,state.brightnessReset);
                }
                offset+=loopSpan;
                next=loopNote;midi=loopMidi;
                advance();advanceMidi();
            }
            const auto frame=clock-offset;
            const auto boundary=std::upper_bound(plan.pluginAutomationFrames.begin(),plan.pluginAutomationFrames.end(),frame);
            auto controlFrame=(frame/32)*32;
            if(boundary!=plan.pluginAutomationFrames.begin())controlFrame=std::max(controlFrame,*std::prev(boundary));
            // Match the live scheduler: event-boundary controls before MIDI
            // and notes, then the segment's read values before rendering.
            if(((wrap && !plan.loopHeld.empty()) || (midi!=endMidi && midi->frame==frame) ||
                (next!=endNote && next->frame==frame)) && !applyAutomation(controlFrame))return false;
            if(wrap){
                for(const auto &note:plan.loopHeld)if(note.channel==source.channel){
                    if(note.midiSostenuto || !restorePlaybackNote(instrument,note,anchor->loopStart,sampleRate_,offset))return false;
                    restoreExpressions(instrument,note);
                }
                for(const auto &note:plan.loopHeld)if(note.channel==source.channel && note.midiReleased)instrument.noteOff(note.id);
            }
            while(midi!=endMidi && midi->frame==frame){
                if(!dispatchMidiPlayback(instrument,plan,*midi++))return false;
                advanceMidi();
            }
            while(next!=endNote && next->frame==frame){
                const auto &event=*next++;
                if(event.expression)dispatchExpression(instrument,event);
                else if(event.pitch)dispatchSamplerTempoPitch(instrument,event,sampleRate_,offset);
                else if(!event.on)instrument.noteOff(event.id);
                else if(!restorePlaybackNote(instrument,event,frame,sampleRate_,offset) ||
                    ((event.midiReleased || event.midiSostenuto) && !instrument.restoreMidiNoteState(event.id,event.midiReleased,event.midiSostenuto)))return false;
                advance();
            }
            if(!applyAutomation(controlFrame))return false;
            auto stop=std::min(limit-offset,frame+256);
            if(loopSpan)stop=std::min(stop,anchor->loopEnd);
            if(!plan.pluginAutomation.empty() || !plan.eqAutomation.empty())stop=std::min(stop,(frame/32+1)*32);
            if(boundary!=plan.pluginAutomationFrames.end())stop=std::min(stop,*boundary);
            const auto nextTempo=std::upper_bound(plan.tempoFrames.begin(),plan.tempoFrames.end(),frame);
            if(nextTempo!=plan.tempoFrames.end())stop=std::min(stop,*nextTempo);
            if(next!=endNote)stop=std::min(stop,next->frame);
            if(midi!=endMidi)stop=std::min(stop,midi->frame);
            const auto count=int(stop-frame);
            const auto beat=tempoBeat(frame);
            int numerator=4,denominator=4;
            for(const auto &meter:plan.meters){
                if(meter.at.value()>beat)break;
                numerator=meter.numerator;denominator=meter.denominator;
            }
            const auto bpm=plan.tempo.bpmAt(beat);
            instrument.setEventProjectFrame(std::int64_t(frame));
            instrument.setTransportSamplePosition(std::int64_t(frame));
            instrument.setTransportLoopOffset(offset);
            instrument.setTransport(bpm,beat,numerator,denominator,true,anchor->loop,tempoBeat(plan.loopStart),tempoBeat(plan.loopEnd));
            instrument.setTempoIncrement(count>1?(plan.tempo.bpmAt(tempoBeat(stop-1))-bpm)/(count-1):0.);
            instrument.render(pcm.data(),count);
            if(instrument.takeProcessingError() || instrument.processingSuspendedForRestart())return false;
            for(std::size_t port=0;port<source.routes.size();++port){
                if(!instrument.copyOutputBus(port,pcm.data(),count))return false;
                (*source.delays)[port].process(pcm.data(),count);
            }
            clock=stop+offset;
        }
        return true;
    };
    bool ready=false;
    try{
        // Submit the prefix to every independent worker before waiting on any
        // due output. Each bridge can process that prefix in parallel.
        const auto prefix=std::min(through,warmStart+sourceBridgeFrames_);
        ready=std::ranges::all_of(update.sources,initialize) &&
            std::ranges::all_of(update.sources,[&](auto &source){return prime(source,prefix);}) &&
            std::ranges::all_of(update.sources,[&](auto &source){return prime(source,through);});
        if(ready)for(auto &source:update.sources)instrumentFor(source).setPlaybackPreparation(false);
    }
    catch(const std::exception &){ready=false;}
    auto current=renderCursor_->read();
    const auto continuous=[&]{
        return current && samePrimedSourceClock(adoption,*current);
    };
    if(ready && continuous()){
        const auto at=current->frame+current->transportIteration;
        const bool recovering=directWithoutCover || (isolated && at>=deadline);
        const auto remaining=at<deadline?deadline-at:0;
        const auto available=recovering?lead:isolated?0:std::min(remaining,lead);
        if(atBoundary?at>through:available && at+std::min(available,initialLead/2)>=through){
            // Extend the same warmed instances once if the device advanced
            // during replay. Keep a buffered handoff within its valid old audio.
            auto later=at+available;
            if(loopSpan && later>=anchor->loopEnd && (later-anchor->loopEnd)%loopSpan==0){
                if(atBoundary)later+=restartSourceFadeFrames;
                else --later;
            }
            const auto folded=later-loopOffsetAt(later);
            if(later>through && folded<plan.length && later-warmStart<=maxExtendedReplay){
                try{
                    if(isolated)for(auto &source:update.sources)instrumentFor(source).setPlaybackPreparation(true,{},true);
                    ready=std::ranges::all_of(update.sources,[&](auto &source){return prime(source,later);});
                    if(ready && isolated)for(auto &source:update.sources)instrumentFor(source).setPlaybackPreparation(false);
                }catch(const std::exception &){ready=false;}
                through=later;
                adoption={*anchor,folded,0,later};
                current=renderCursor_->read();
            }
        }
    }
    if(!ready || !continuous() || current->frame+current->transportIteration>through ||
       (!atBoundary && current->frame+current->transportIteration==through) ||
       !sourceRestartReadsUnchanged(update))
        return !resume && resetPrimedSourceRestart(update);
    for(auto &source:update.sources){
        const auto end=oldAudioEnds[source.channel];
        source.primedFadeFrames=end>through?unsigned(std::min<std::uint64_t>(end-through,restartSourceFadeFrames)):0;
    }
    update.adoptionTime=adoption;
    update.primedSourceRestart=true;
    return true;
}

bool AudioEngine::queueSourceRestart(const Document &before,Document &after,std::size_t channel,
                                     SourceRestartTiming *timing,bool requireConfigurationChange,bool anotherPluginWaiting,
                                     bool latencyOnly,std::uint32_t followingSources,std::uint32_t *publishedSources,
                                     std::span<SourceRestartTiming> timings,bool usePreparedScore){
    if(!sourceReadyForRestartCapture(channel) || playbackUpdatePending() || effectReplacementPending() ||
       programOriginRestartPending() || planRejected_.load(std::memory_order_acquire) || before!=after ||
       waitingForNativeRestartRetirement(channel))return false;
    reclaimSourceHistoryGrowth();
    if(sourceHistoryGrowth_)return false;
    if(waitingForFollowingRestart(channel))return false;
    const bool originOnly=hasPreparedProgramSource(channel);
    using Clock=std::chrono::steady_clock;
    const auto elapsed=[](auto begin,auto end){return std::chrono::duration<double,std::milli>(end-begin).count();};
    auto &target=after.channels.at(channel);
    auto *old=instruments_.at(channel).get();
    auto ready=std::move(followingRestarts_[channel]);
    std::optional<RestartSourceSnapshot> currentState;
    if(ready && !latencyOnly && !originOnly && ready->origin==old && ready->requested==target){
        // Native GUI edits may change the suspended receiver before the
        // document records them. Refresh its state while audio still owns
        // only the outgoing bridge, then reuse the early load if it matches.
        currentState=captureSourceRestartSnapshot(*old);
        if(currentState->state!=ready->state){
            retireRestartWorker(ready->source->owned);
            ready.reset();
        }
    }else ready.reset();
    const bool wasPrepared=bool(ready);
    if(!ready)ready=stageRestartSource(target,channel,originOnly,timing!=nullptr,latencyOnly,std::move(currentState));
    if(!ready)return false;
    auto budget=std::max(sourceLatencyBudget_,ready->source->latency);
    const auto requiredGrowth=budget-sourceLatencyBudget_;
    if(!canGrowSourceLatency(requiredGrowth)){
        // Keep the staged plugin private while the audio owner fills the
        // larger history rings. The retry checks its snapshot again.
        if(!originOnly && !latencyOnly && ready->latencyNotification &&
           samePluginPortLayout(old->inputBusInfo(),ready->source->owned->inputBusInfo()) &&
           samePluginPortLayout(old->outputBusInfo(),ready->source->owned->outputBusInfo()) &&
           prepareSourceHistoryGrowth(requiredGrowth,channel)){
            followingRestarts_[channel]=std::move(ready);
        }
        return false;
    }
    if(timing)*timing=ready->timing;
    const bool latencyNotification=ready->latencyNotification;
    target.pluginState=std::move(ready->state);
    auto staged=std::move(ready->source);
    auto standby=std::move(ready->standby);
    const auto instantiated=timing?Clock::now():Clock::time_point{};
    if(originOnly){
        const auto growth=budget-sourceLatencyBudget_;
        auto update=std::make_unique<ProgramOriginReplacement>();
        update->channel=channel;
        auto &candidate=*staged->owned;
        if(requireConfigurationChange && staged->latency==old->latencyFrames() &&
           samePluginPortLayout(old->outputBusInfo(),candidate.outputBusInfo()) &&
           samePluginPortLayout(old->inputBusInfo(),candidate.inputBusInfo()))return false;
        if(!programSources_->prepareOriginReplacement(channel,candidate,budget,
                                                       inputDelay_.capacityFrames(),update->playback))
            return false;
        if(growth){
            RenderPlan boundaries;
            boundaries.pluginAutomation=plan_.pluginAutomation;
            boundaries.eqAutomation=plan_.eqAutomation;
            boundaries.builtinEffectAutomation=plan_.builtinEffectAutomation;
            addSourceLatencyToAutomation(boundaries,growth);
            rebuildPluginAutomationFrames(boundaries);
            update->automationFrames.swap(boundaries.pluginAutomationFrames);
            update->growthBindings=sourceLatencyBindings(*playbackBindings_,growth);
            update->growth=growth;
        }
        update->mirror=PreparedProgramPosition::manualMirror(channel,candidate,sampleRate_);
        update->state=target.pluginState;
        update->instrument=std::move(staged->owned);
        programOriginReplacement_=std::move(update);
        pendingProgramOrigin_.store(programOriginReplacement_.get(),std::memory_order_release);
        if(timing){
            timing->prepareMs=elapsed(instantiated,Clock::now());
            timing->publishFrame=timing->queueFrame=capturePosition();
        }
        if(publishedSources)*publishedSources=std::uint32_t(1)<<channel;
        // The audio owner can adopt this origin while the control owner
        // starts the next standby. Keep a spare for the independent receiver's
        // next control visit without putting its launch on the handoff path.
        if(standby && standby->worker.available())
            restartStandby_=std::move(standby);
        else if(!sourceWorkerExecutable_.empty())replenishRestartStandby();
        return true;
    }
    staged->outputs=staged->owned->outputBusInfo();
    if(staged->outputs.empty() || staged->outputs.size()>32 ||
       staged->outputs.size()!=staged->owned->outputBusCount())return false;
    const bool carryingInput=livePrograms_ && liveProgramsChannel_==channel;
    if(carryingInput && !canCarryLiveProgramInput(channel))return false;
    if(requireConfigurationChange && staged->latency==old->latencyFrames() &&
       samePluginPortLayout(old->outputBusInfo(),staged->outputs) &&
       samePluginPortLayout(old->inputBusInfo(),staged->owned->inputBusInfo()))return false;
    if(!target.pluginOutputRoutes.empty()){
        const auto oldPorts=old->outputBusInfo();
        if(target.kind=="vst3"){
            if(carryingInput && target.vst3OutputIdentities.empty()){
                std::array<std::uint8_t,32> order;
                if(!mapPluginPortOrder(staged->outputs,oldPorts,order)){
                    if(oldPorts.size()!=target.pluginOutputRoutes.size() ||
                       !mapPluginPortOrder(staged->outputs,oldPorts,order,true))return false;
                    // Save the missing output's route by name so it survives
                    // removal, reopening and later return at a new ordinal.
                    for(const auto &port:oldPorts){
                        auto identity=vst3OutputIdentity(port);
                        if(identity.name.empty() || std::ranges::find(target.vst3OutputIdentities,identity)!=
                           target.vst3OutputIdentities.end())return false;
                        target.vst3OutputIdentities.push_back(std::move(identity));
                    }
                }
            }
            if(target.vst3OutputIdentities.empty())
                target.pluginOutputRoutes=reconcileVst3OrdinalOutputs(target.pluginOutputRoutes,oldPorts,staged->outputs);
            else (void)resolveVst3OutputRoutes(target,staged->outputs);
        }else{
            if(target.pluginOutputIds.empty()){
                if(oldPorts.size()!=target.pluginOutputRoutes.size())return false;
                for(const auto &port:oldPorts){
                    if(!port.stableId || port.id==UINT32_MAX ||
                       std::find(target.pluginOutputIds.begin(),target.pluginOutputIds.end(),port.id)!=target.pluginOutputIds.end())return false;
                    target.pluginOutputIds.push_back(port.id);
                }
            }
            target=reconcileOutputPorts(target,staged->outputs);
        }
    }
    std::optional<PlanUpdate::LiveProgramRouting> auditionRouting;
    if(carryingInput){
        auditionRouting=prepareLiveProgramRouting(staged->outputs,livePrograms_->outputBusInfo(),target,
                                                   inputParameterEpoch_.load(std::memory_order_acquire));
        if(!auditionRouting)return false;
    }
    const auto readySource=[&](const std::shared_ptr<PreparedPluginSource> &source,const Channel &descriptor,
                               SourceRestartTiming *measured){
        const auto start=measured?Clock::now():Clock::time_point{};
        const auto cached=directVst3RestartAutomationIds(*source->owned);
        if(cached){
            source->automation.assign(cached->begin(),cached->end());
        }else{
            // A restored worker already published its complete parameter table.
            for(const auto &p:source->owned->parameterSnapshot())
                if(source->owned->supportsParameterAutomation(p.id))source->automation.push_back(p.id);
            std::sort(source->automation.begin(),source->automation.end());
        }
        if(measured){
            measured->cachedDirectVst3Automation=cached.has_value();
            measured->automationMetadataMs=elapsed(start,Clock::now());
        }
        source->descriptor=descriptor;
        source->root=sourceRoot_;source->worker=sourceWorkerExecutable_;
        source->rate=sampleRate_;source->offline=offline_;source->bridgeFrames=sourceBridgeFrames_;
        source->phase.store(PreparedPluginSource::Phase::Ready,std::memory_order_release);
    };
    auto context=playbackCompileContext();
    context.allowNative=true;
    auto selected=std::uint32_t(1)<<channel;
    // Only combine already prepared, ordinary latency changes. Metadata or
    // port changes can still take their existing individual recovery path.
    const bool canGroup=publishedSources && wasPrepared && latencyNotification && !carryingInput &&
        !offline_ && samePluginPortLayout(old->outputBusInfo(),staged->outputs) &&
        samePluginPortLayout(old->inputBusInfo(),staged->owned->inputBusInfo());
    const auto parked=restartPreflightMask_.load(std::memory_order_acquire);
    // Validate a bounded group before committing any companion. Isolated
    // receivers serialize their own state, but independent workers can do
    // it concurrently while the control owner retains the same snapshot check.
    constexpr auto maxCompanions=maxSourceRestartCohort-1;
    std::array<RestartStateCapture,maxCompanions> captures;
    std::array<std::size_t,maxCompanions> tracks{};
    std::size_t captureCount=0;
    if(canGroup)for(auto pending=followingSources&parked&~selected;
                    pending && captureCount<captures.size();pending&=pending-1){
        const auto track=std::size_t(std::countr_zero(pending));
        if(waitingForFollowingRestart(track))continue;
        auto &next=followingRestarts_[track];
        auto &nextTarget=after.channels[track];
        auto &previous=*instruments_[track];
        if(!next || !next->latencyNotification || next->origin!=&previous || next->requested!=nextTarget ||
           next->source->latency==previous.latencyFrames() || hasPreparedProgramSource(track))continue;
        auto &replacement=next->source;
        replacement->outputs=replacement->owned->outputBusInfo();
        if(replacement->outputs.empty() || replacement->outputs.size()!=replacement->owned->outputBusCount() ||
           !samePluginPortLayout(previous.outputBusInfo(),replacement->outputs) ||
           !samePluginPortLayout(previous.inputBusInfo(),replacement->owned->inputBusInfo()))continue;
        if(!canGrowSourceLatency(std::max(budget,replacement->latency)-sourceLatencyBudget_))continue;
        captures[captureCount].source=&previous;
        tracks[captureCount++]=track;
    }
    if(captureCount)captureRestartingPluginStates(std::span(captures).first(captureCount));
    for(std::size_t i=0;i<captureCount;++i){
        const auto track=tracks[i];
        auto &next=followingRestarts_[track];
        auto &nextTarget=after.channels[track];
        auto &replacement=next->source;
        if(captures[i].state!=next->state)continue;
        budget=std::max(budget,replacement->latency);
        nextTarget.pluginState=next->state;
        readySource(replacement,nextTarget,track<timings.size()?&next->timing:nullptr);
        context.nativeSources[track]=std::move(replacement);
        if(track<timings.size())timings[track]=next->timing;
        next.reset();
        selected|=std::uint32_t(1)<<track;
    }
    readySource(staged,target,timing);
    context.restartingSource=selected;
    context.sourceLatencyBudget=budget;
    context.nativeSources[channel]=std::move(staged);
    // The application confirms that before is the installed document. The
    // transition guards above ensure that audio may only read plan_ while
    // this control tick copies it. No compiler worker borrows the live plan.
    const auto *score=usePreparedScore && !context.programMask && !plan_.pluginSysEx &&
        plan_.pluginProgramReceivers.empty() && !hasScheduledSysEx(before)?&plan_:nullptr;
    auto update=compilePlaybackChangeImpl(before,after,context,false,{},score);
    if(!update || update->sourceMask!=selected)return false;
    // This update owns plugin state and output routing only. The unchanged
    // sampler tracks still need the onsets already prepared for this pass.
    update->tempoPreparationChanges=0;
    update->liveProgramRouting=auditionRouting;
    auto &plan=update->plan;
    const auto growth=budget-sourceLatencyBudget_;
    update->preserveDirectShadows=directVst3ShadowEnabled_ && score && latencyNotification &&
        !growth && !carryingInput && sourceWorkerExecutable_.empty();
    if(growth){
        addSourceLatencyToAutomation(plan,growth);
        rebuildPluginAutomationFrames(plan);
        update->sourceLatencyGrowth=growth;
        update->sourceGrowthBindings=sourceLatencyBindings(*context.bindings,growth);
    }
    bool rebuildMidi=false;
    for(auto &source:update->sources){
        const auto track=source.channel;
        if(!source.native || !source.native->owned)return false;
        source.capturedRestartState=true;
        source.restartInputs=source.native->owned->inputBusInfo();
        if(source.restartInputs.size()!=source.native->owned->inputBusCount())return false;
        if(std::none_of(plan.midiEvents.begin(),plan.midiEvents.end(),[&](const auto &event){return event.channel==track;}))continue;
        rebuildMidi=true;
        if(!prepareSourceControllerCheckpoints(source,plan,*source.native->owned))return false;
    }
    if(rebuildMidi){
        if(!update->replacementMidi)return false;
        auto midi=std::make_shared<PreparedMidiPlayback>(*update->replacementMidi);
        midi->initial=plan.midiInitial;
        midi->loop=plan.loopMidi;
        update->replacementMidi=std::move(midi);
    }
    if(usePreparedScore && !latencyOnly && !primeSourceRestart(*update))return false;
    if(update->preserveDirectShadows && !offline_ && !livePrograms_){
        for(auto &source:update->sources){
            const auto track=source.channel;
            const auto *incoming=source.instrument?source.instrument.get():source.native->owned.get();
            if(incoming && additionalOutputPorts_[track].empty())
                source.directShadowBinding=makeDirectShadowBinding(source,preparedChannels_[track],
                    *instruments_[track],*incoming,sourceLatencyBudget_);
        }
    }
    auto primedFrame=update->primedSourceRestart?
        std::optional{update->adoptionTime->restartTransportFrame}:std::nullopt;
    const auto publish=(timing || !timings.empty())?capturePosition():0;
    if(primedFrame && mixerBusObserver_)mixerBusObserver_->beforePrimedSourceRestartPublication(*primedFrame);
    auto result=queueCompiledPlayback(update,context.generation);
    if(result==PlaybackQueueResult::Stale && primedFrame){
        const auto firstMiss=*update->adoptionTime;
        auto missed=firstMiss;
        // If the device also passes the immediate retry, keep the warmed
        // receiver and allow the regular lead before rebuilding anything.
        while(advancePrimedSourceRestart(*update,missed)){
            primedFrame=update->adoptionTime->restartTransportFrame;
            result=queueCompiledPlayback(update,context.generation);
            if(result!=PlaybackQueueResult::Stale || !sourceWorkerExecutable_.empty() ||
               !longSingleRestartAtAnchor(*update,*update->adoptionTime))break;
            missed=*update->adoptionTime;
        }
        if(result==PlaybackQueueResult::Stale){
            const auto current=renderCursor_->read();
            if(current && samePrimedSourceClock(firstMiss,*current) &&
               !sourceProcessingError_.load(std::memory_order_acquire) &&
               !planRejected_.load(std::memory_order_acquire) && resetPrimedSourceRestart(*update)){
                primedFrame.reset();
                result=queueCompiledPlayback(update,context.generation);
            }
        }
    }
    const bool queued=result==PlaybackQueueResult::Queued;
    const auto prepareMs=timing?elapsed(instantiated,Clock::now()):0.;
    const auto queuedAt=(timing || !timings.empty())?capturePosition():0;
    const auto finishTiming=[&](SourceRestartTiming &phase){
        phase.publishFrame=publish;
        phase.prepareMs=prepareMs;
        phase.queueFrame=queuedAt;
        phase.primedFrame=queued?primedFrame:std::nullopt;
    };
    if(timing)finishTiming(*timing);
    if(queued){
        if(publishedSources)*publishedSources=selected;
        for(auto bits=selected;bits;bits&=bits-1){
            const auto track=std::size_t(std::countr_zero(bits));
            if(track>=timings.size())continue;
            if(track==channel && timing)timings[track]=*timing;
            else finishTiming(timings[track]);
        }
    }
    // Cover a cold start or a failed refill, and keep a burst of requests fed.
    // A warm single-worker handoff already started its refill at acquisition.
    if(queued && !restartStandby_ && (anotherPluginWaiting || !reserveSecondRestartWorker_) &&
       !offline_ && !sourceWorkerExecutable_.empty()){
        const bool needsSpare=anotherPluginWaiting && std::ranges::count_if(instruments_,[old](const auto &source){
            return source.get()!=old && source->processingSuspendedForRestart();
        })>1;
        replenishRestartStandby(needsSpare);
    }
    // Reuse the remainder of this tick only when it did not already load an SDK instance.
    if(queued && wasPrepared && (followingSources&~selected) && !sourceWorkerExecutable_.empty())
        stageFollowingSourceRestart(after,followingSources&~selected,timing!=nullptr,channel);
    return queued;
}
bool AudioEngine::requestEffectQuiescence(std::size_t bus,std::size_t slot){
    auto *plugin=effect(bus,slot);
    if(!plugin || !plugin->processingSuspendedForRestart() || effectReplacement_ ||
       programOriginRestartPending() || playbackUpdatePending())return false;
    int idle=-1;
    return requestedEffectQuiescence_.compare_exchange_strong(idle,int(bus*8+slot),std::memory_order_release);
}
bool AudioEngine::effectReadyForRestartCapture(std::size_t bus,std::size_t slot)const noexcept{
    return acknowledgedEffectQuiescence_.load(std::memory_order_acquire)==int(bus*8+slot);
}
bool AudioEngine::effectRestartAudioDrained(std::size_t bus,std::size_t slot)const noexcept{
    return drainedEffectQuiescence_.load(std::memory_order_acquire)==int(bus*8+slot);
}
bool AudioEngine::queueEffectReplacement(std::size_t bus,std::size_t slot,PluginSlot &replacement,
                                         PluginSlot *mirror,bool requireConfigurationChange,
                                         bool stateFromQuiescedEffect){
    reclaimEffectReplacement();
    auto *old=effect(bus,slot);
    if(effectReplacement_ || programOriginRestartPending() || !old ||
       !old->processingSuspendedForRestart() || playbackUpdatePending())return false;
    if(requestedEffectQuiescence_.load(std::memory_order_acquire)>=0 &&
       !effectReadyForRestartCapture(bus,slot))return false;
    const auto &before=preparedEffects_[bus][slot];
    if(before.id!=replacement.id || before.asset!=replacement.asset || before.index!=replacement.index ||
       before.inputRoutes!=replacement.inputRoutes)return false;
    const auto announced=effectReadyForRestartCapture(bus,slot)?old->announcedRestartLatency():std::nullopt;
    const auto previousLatency=old->latencyFrames();
    const auto &edit=effectControlEdit_;
    const auto confirmedControlEdit=announced && edit.token && !edit.pending && edit.bus==bus && edit.slot==slot &&
        edit.projectEditOwner==old &&
        directVst3ProcessedProjectEdit(*old,edit.parameter,edit.projectEditSerial)?edit.token:0;
    const auto previousOutputs=old->outputBusInfo(),previousPorts=old->inputBusInfo();
    const auto samePorts=[](const auto &a,const auto &b){
        return std::equal(a.begin(),a.end(),b.begin(),b.end(),samePluginPortAtIndex);
    };
    // The stopped instance owns a pure latency change even when its new
    // value is only published after activation. A snapshot captured from
    // that instance does not need to be probed by loading a second plugin.
    bool retain=announced && (*announced!=previousLatency || stateFromQuiescedEffect);
    std::string refreshedState;
    if(retain){
        // Keep compensated dry until the old wet audio has drained. A
        // metadata mismatch leaves the old source quiesced for replacement.
        if(!effectRestartAudioDrained(bus,slot))return false;
        retain=old->refreshStoppedMetadata(true);
        if(!retain){
            if(!stateFromQuiescedEffect)return false;
            // A port change may become visible only after activation. The
            // caller's earlier snapshot can still encode the old latency.
            refreshedState=captureRestartingPluginState(*old,true);
        }
    }
    std::unique_ptr<IInstrument> fresh;
    if(!retain){
        const auto path=sourceRoot_/cw::pathFromUtf8(replacement.asset);
        auto standby=takeRestartStandby();
        const auto &state=refreshedState.empty()?replacement.state:refreshedState;
        fresh=sourceWorkerExecutable_.empty()?invokePluginControl(*old,[&]{
                return makePlaybackPlugin(path,sampleRate_,replacement.index,state,sourceBridgeFrames_);
            })
            :makeRemotePlugin(sourceWorkerExecutable_,path,sampleRate_,replacement.index,state,sourceBridgeFrames_,
                              standby?&standby->worker:nullptr,standby?&standby->render:nullptr);
        if(offline_)fresh->setOfflineRender(true);
        else{
            const auto &reads=effectAutomationReads_[bus][slot];
            for(std::size_t i=0;i<reads.parameters.size();++i)
                if(reads.values[i].latencyControl)fresh->deferEditorParameter(reads.parameters[i]);
        }
    }
    auto *plugin=retain?old:fresh.get();
    const auto budget=effectBypasses_->slots[bus][slot].latencyBudget();
    const auto pluginLatency=plugin->latencyFrames();
    if(plugin->processingSuspendedForRestart())return false;
    const auto outputs=plugin->outputBusInfo(),ports=plugin->inputBusInfo();
    const bool sameOutputs=samePorts(previousOutputs,outputs),sameInputs=samePorts(previousPorts,ports);
    if(retain && (!sameInputs || !sameOutputs))return false;
    if(requireConfigurationChange && pluginLatency==previousLatency && sameOutputs && sameInputs)return false;
    if(!sameOutputs){
        // Inserts consume the plugin's aggregate output, with no per-output
        // sends. Auxiliary port changes can retain the same mixer/PDC path.
        const auto main=[](const auto &port){return port.main;};
        if(outputs.size()>32 || std::count_if(previousOutputs.begin(),previousOutputs.end(),main)!=1 ||
           std::count_if(outputs.begin(),outputs.end(),main)!=1)return false;
        const auto &beforeMain=*std::find_if(previousOutputs.begin(),previousOutputs.end(),main);
        const auto &afterMain=*std::find_if(outputs.begin(),outputs.end(),main);
        if(beforeMain.channels!=afterMain.channels || beforeMain.stableId!=afterMain.stableId ||
           (beforeMain.stableId?beforeMain.id!=afterMain.id:beforeMain.name!=afterMain.name))return false;
    }
    for(const auto id:effectAutomationReads_[bus][slot].parameters)
        if(!plugin->supportsParameterAutomation(id))return false;

    auto descriptor=replacement;
    if(!refreshedState.empty())descriptor.state=std::move(refreshedState);
    auto update=std::make_unique<EffectReplacement>();
    if(retain && pluginLatency!=previousLatency)update->confirmedControlEdit=confirmedControlEdit;
    update->budget=std::max(budget,pluginLatency);
    if(pluginLatency>budget){
        if(pluginLatency>effectBypasses_->slots[bus][slot].latencyCapacity())return false;
        const auto &chain=effects_[bus];
        const auto last=std::find_if(chain.rbegin(),chain.rend(),[](const auto &effect){return bool(effect);});
        const auto donor=std::size_t(std::prev(last.base())-chain.begin());
        const auto shift=pluginLatency-budget;
        update->shift=shift;
        update->lastAffected=donor;
        const auto donorBudget=effectBypasses_->slots[bus][donor].latencyBudget();
        const auto donorLatency=chain[donor]->latencyFrames();
        if(donor>slot && !chain[donor]->processingSuspendedForRestart() &&
           donorLatency<donorBudget){
            update->donor=donor;
            update->donorPadding=std::min(shift,donorBudget-donorLatency);
        }
        auto growth=shift-update->donorPadding;
        if(bus && growth){
            // Earlier restarts on parallel buses can add post-Insert delay
            // even when the original graph folded it into the last Insert.
            const auto padding=busDelays_[bus].delayFrames();
            const auto borrowed=std::min(growth,padding);
            if(borrowed){
                update->busPadding[bus]=padding-borrowed;
                update->retargetedBuses|=std::uint64_t(1)<<bus;
                growth-=borrowed;
            }
        }
        if(growth>480000-latencyFrames())return false;
        update->totalGrowth=growth;
        const auto parallelGrowth=bus?growth:0u;
        if(parallelGrowth)for(std::size_t other=0;other<busCount_;++other){
            if(other==bus)continue;
            const auto frames=busDelays_[other].delayFrames()+parallelGrowth;
            if(frames>busDelays_[other].capacityFrames())return false;
            update->busPadding[other]=frames;
            update->retargetedBuses|=std::uint64_t(1)<<other;
        }
        if(auxiliaryInputs_)for(std::size_t i=slot+1;i<=donor;++i){
            const auto delay=effectInputLatency_[bus][i]-sourceLatencyBudget_+shift;
            if(!auxiliaryInputs_->routes[bus][i].empty() && delay>auxiliaryInputs_->historyFrames-256)return false;
        }
        if(parallelGrowth && auxiliaryInputs_)
            for(std::size_t i=0;i<effects_[0].size();++i)
                if(!auxiliaryInputs_->routes[0][i].empty() &&
                   effectInputLatency_[0][i]-sourceLatencyBudget_+parallelGrowth>auxiliaryInputs_->historyFrames-256)return false;
        auto bindings=std::make_shared<PlaybackBindings>(*playbackBindings_);
        const auto inputGrowth=[&](const auto &entry){
            if(entry.bus==bus && entry.slot>slot && entry.slot<=donor)return shift;
            return entry.bus==0?parallelGrowth:0u;
        };
        for(auto &entry:bindings->plugins)entry.latency+=inputGrowth(entry);
        for(auto &entry:bindings->availableEffects)entry.latency+=inputGrowth(entry);
        for(auto &entry:bindings->eq)entry.latency+=entry.target.bus==0?growth:parallelGrowth;
        for(std::size_t i=0;i<busCount_;++i)
            bindings->builtinEffectLatency[i]+=i==0?growth:parallelGrowth;
        RenderPlan boundaries;
        boundaries.pluginAutomation=plan_.pluginAutomation;
        boundaries.eqAutomation=plan_.eqAutomation;
        for(auto &curve:boundaries.eqAutomation)curve.latencyOffset+=curve.target.bus==0?growth:parallelGrowth;
        boundaries.builtinEffectAutomation=plan_.builtinEffectAutomation;
        for(auto &curve:boundaries.builtinEffectAutomation)curve.latencyOffset+=curve.target.bus==0?growth:parallelGrowth;
        for(auto &curve:boundaries.pluginAutomation)curve.latencyOffset+=inputGrowth(curve);
        rebuildPluginAutomationFrames(boundaries);
        update->automationFrames.swap(boundaries.pluginAutomationFrames);
        update->bindings=std::move(bindings);
    }
    if(!sameInputs){
        update->inputsChanged=true;
        // Input zero carries the main signal. Additional inputs use the
        // shared bus history and can change independently of the main path.
        if(previousPorts.empty() || ports.empty() || ports.size()>32 ||
           !previousPorts.front().main || !ports.front().main ||
           previousPorts.front().channels!=ports.front().channels)return false;
        const auto delay=effectInputLatency_[bus][slot]-sourceLatencyBudget_;
        std::vector<int> previous(previousPorts.size(),-1);
        std::vector<int> sources(ports.size(),0);
        for(std::size_t i=0;i<descriptor.inputRoutes.size();++i){
            auto &send=descriptor.inputRoutes[i];
            if(send.source<1 || send.source>=int(busCount_))return false;
            if(send.stableId){
                const auto matches=[&](const auto &port){return port.stableId && port.id==send.input;};
                const auto from=std::find_if(previousPorts.begin(),previousPorts.end(),matches);
                const auto to=std::find_if(ports.begin(),ports.end(),matches);
                if(std::count_if(previousPorts.begin(),previousPorts.end(),matches)!=1 ||
                   std::count_if(ports.begin(),ports.end(),matches)!=1 ||
                   !isPluginAuxiliaryInput(previousPorts,std::size_t(from-previousPorts.begin())) ||
                   !isPluginAuxiliaryInput(ports,std::size_t(to-ports.begin())) ||
                   from->channels!=to->channels || sources[to-ports.begin()])return false;
                sources[to-ports.begin()]=send.source;
            }else{
                if(!isPluginAuxiliaryInput(previousPorts,send.input) || previous[send.input]>=0)return false;
                previous[send.input]=int(i);
            }
        }
        if(std::any_of(previous.begin(),previous.end(),[](int i){return i>=0;})){
            const auto mapped=reconcileVst3OrdinalOutputs(previous,previousPorts,ports,
                "Plugin restart changed the sidechain layout. Check sidechain routes before resuming.");
            for(std::size_t input=0;input<mapped.size();++input){
                if(mapped[input]<0)continue;
                if(!isPluginAuxiliaryInput(ports,input) || sources[input])return false;
                auto &send=descriptor.inputRoutes[std::size_t(mapped[input])];
                send.input=std::uint32_t(input);
                sources[input]=send.source;
            }
        }
        for(std::size_t input=1;input<ports.size();++input){
            if(!isPluginAuxiliaryInput(ports,input))continue;
            if(auxiliaryInputs_ && delay>auxiliaryInputs_->historyFrames-256)return false;
            PreparedAuxInput route;
            route.input=input;
            route.source=sources[input];
            route.delay.prepare(delay);
            update->routes.push_back(std::move(route));
        }
        if(!auxiliaryInputs_ && !update->routes.empty()){
            update->auxiliary=std::make_unique<PreparedAuxiliaryInputs>();
            initializeAuxiliaryHistory(*update->auxiliary,delay,busCount_);
        }
        // Invalidate plans compiled against the old port indices.
        if(!update->bindings)update->bindings=std::make_shared<PlaybackBindings>(*playbackBindings_);
    }
    update->bus=bus;
    update->slot=slot;
    // A retained VST3 may commit its new configuration only on activation.
    // Publish the settled state with the matching latency and routing.
    if(retain)descriptor.state=captureSuspendedProjectPluginState(*plugin);
    update->descriptor=descriptor;
    update->wetPadding.prepare(update->budget-pluginLatency);
    if(!retain)update->plugin=std::move(fresh);
    replacement=descriptor;
    if(mirror)*mirror=std::move(descriptor);
    effectReplacement_=std::move(update);
    pendingEffectReplacement_.store(effectReplacement_.get(),std::memory_order_release);
    return true;
}
void AudioEngine::adoptEffectReplacement() noexcept {
    const auto request=requestedEffectQuiescence_.load(std::memory_order_acquire);
    if(request>=0 && audioQuiescedEffect_!=request){
        audioEffects_[request/8][request%8]->stopProcessing();
        audioQuiescedEffect_=request;
        // The control owner can capture settled RPC state while the audio
        // owner still drains the completed bridge and compensation buffers.
        acknowledgedEffectQuiescence_.store(request,std::memory_order_release);
    }
    if(request>=0){
        const bool drained=effectBypasses_->slots[request/8][request%8].restartAudioDrained();
        if(drained)drainedEffectQuiescence_.store(request,std::memory_order_release);
        else if(!sourceWorkerExecutable_.empty())return;
    }
    auto *update=pendingEffectReplacement_.exchange(nullptr,std::memory_order_acq_rel);
    if(!update)return;
    auto &active=audioEffects_[update->bus][update->slot];
    if(effectQuiesced(update->bus,update->slot)){
        audioQuiescedEffect_=-1;
        requestedEffectQuiescence_.store(-1,std::memory_order_release);
        acknowledgedEffectQuiescence_.store(-1,std::memory_order_release);
        drainedEffectQuiescence_.store(-1,std::memory_order_release);
    }else active->stopProcessing();
    if(update->auxiliary)auxiliaryInputs_.swap(update->auxiliary);
    if(update->inputsChanged && auxiliaryInputs_)auxiliaryInputs_->routes[update->bus][update->slot].swap(update->routes);
    if(update->plugin)active=update->plugin.get();
    auto &bypasses=effectBypasses_->slots[update->bus];
    bypasses[update->slot].resumeWithFreshEffect(update->wetPadding,update->budget,bool(update->plugin));
    if(update->shift){
        if(update->donor!=SIZE_MAX)
            bypasses[update->donor].reduceLatencyPadding(update->donorPadding);
        const auto last=update->lastAffected;
        const auto parallelGrowth=update->bus?update->totalGrowth:0u;
        if(auxiliaryInputs_)for(std::size_t i=update->slot+1;i<=last;++i)
            for(auto &route:auxiliaryInputs_->routes[update->bus][i])
                route.delay.retargetPrepared(route.delay.delayFrames()+update->shift);
        for(std::size_t bus=0;bus<busCount_;++bus)if(update->retargetedBuses&(std::uint64_t(1)<<bus))
            busDelays_[bus].retargetPrepared(update->busPadding[bus],64);
        if(parallelGrowth && auxiliaryInputs_)for(std::size_t slot=0;slot<effects_[0].size();++slot)
            for(auto &route:auxiliaryInputs_->routes[0][slot])
                route.delay.retargetPrepared(route.delay.delayFrames()+parallelGrowth);
        for(auto &curve:plan_.pluginAutomation)
            if(curve.bus==update->bus && curve.slot>update->slot && curve.slot<=last)
                curve.latencyOffset+=update->shift;
            else if(curve.bus==0)curve.latencyOffset+=parallelGrowth;
        if(update->totalGrowth){
            parallelInsertLatency_+=parallelGrowth;
            for(auto &curve:plan_.eqAutomation)curve.latencyOffset+=curve.target.bus==0?update->totalGrowth:parallelGrowth;
            for(auto &curve:plan_.builtinEffectAutomation)curve.latencyOffset+=curve.target.bus==0?update->totalGrowth:parallelGrowth;
            latency_.fetch_add(update->totalGrowth,std::memory_order_release);
        }
        plan_.pluginAutomationFrames.swap(update->automationFrames);
    }
    adoptedEffectReplacement_.store(update,std::memory_order_release);
}
void AudioEngine::reclaimEffectReplacement(bool stopped){
    if(auto *update=adoptedEffectReplacement_.exchange(nullptr,std::memory_order_acq_rel)){
        if(update->plugin){
            effects_[update->bus][update->slot].swap(update->plugin);
            if(effectControlEdit_.projectEditOwner==update->plugin.get()){
                effectControlEdit_.projectEditOwner=nullptr;
                effectControlEdit_.projectEditSerial=0;
            }
        }
        auto &descriptor=preparedEffects_[update->bus][update->slot];
        descriptor.state.swap(update->descriptor.state);
        descriptor.inputRoutes.swap(update->descriptor.inputRoutes);
        if(update->shift)for(std::size_t i=update->slot+1;i<=update->lastAffected;++i)
            effectInputLatency_[update->bus][i]+=update->shift;
        if(update->bus && update->totalGrowth){
            for(std::size_t i=0;i<effects_[0].size();++i)effectInputLatency_[0][i]+=update->totalGrowth;
            for(std::size_t bus=1;bus<busCount_;++bus)eqInputLatency_[bus]+=update->totalGrowth;
        }
        eqInputLatency_[0]+=update->totalGrowth;
        if(update->bindings)playbackBindings_=std::move(update->bindings);
        // The adopted effect now owns the warm-up and wet fade. A newer
        // slider value still needs the dry guard before it can reach DSP.
        if(update->confirmedControlEdit && effectControlEdit_.token==update->confirmedControlEdit &&
           !effectControlEdit_.pending)advanceEffectControlEdit();
        effectReplacement_.reset();
        if(!stopped && !restartStandby_ && !offline_ && !sourceWorkerExecutable_.empty())
            replenishRestartStandby();
    }
    if(stopped){
        clearEffectControlEdit();
        audioQuiescedEffect_=-1;
        requestedEffectQuiescence_.store(-1,std::memory_order_relaxed);
        acknowledgedEffectQuiescence_.store(-1,std::memory_order_relaxed);
        drainedEffectQuiescence_.store(-1,std::memory_order_relaxed);
        pendingEffectReplacement_.store(nullptr,std::memory_order_relaxed);
        effectReplacement_.reset();
    }
}
void AudioEngine::commitSourceLatencyGrowth(std::uint32_t growth,std::shared_ptr<const PlaybackBindings> bindings)noexcept{
    sourceLatencyBudget_+=growth;
    for(std::size_t bus=0;bus<busCount_;++bus){
        for(auto &offset:effectInputLatency_[bus])offset+=growth;
        eqInputLatency_[bus]+=growth;
    }
    playbackBindings_=std::move(bindings);
}
void AudioEngine::reclaimProgramOriginReplacement(bool stopped){
    if(stopped)finishProgramOriginReplacement(true);
    if(auto *update=completedProgramOrigin_.exchange(nullptr,std::memory_order_acq_rel)){
        if(update->adopted){
            instruments_[update->channel].swap(update->instrument);
            preparedChannels_[update->channel].pluginState.swap(update->state);
            liveProgramOrigins_[update->channel].reset();
            if(update->growth)commitSourceLatencyGrowth(update->growth,std::move(update->growthBindings));
        }else if(!stopped)pendingPluginRestarts_.sources|=std::uint32_t(1)<<update->channel;
        programOriginReplacement_.reset();
    }
    if(stopped){
        pendingProgramOrigin_.store(nullptr,std::memory_order_relaxed);
        programOriginReplacement_.reset();
    }
}
bool AudioEngine::advancePrimedSourceRestart(PlanUpdate &update,const PlanUpdate::AdoptionTime &missed){
    const bool retryWithLead=update.primedSourceRestartRetries==1 && longSingleRestartAtAnchor(update,missed);
    const auto retries=sourceWorkerExecutable_.empty() && !retryWithLead?1u:2u;
    if(update.primedSourceRestartRetries>=retries)return false;
    ++update.primedSourceRestartRetries;
    return primeSourceRestart(update,&missed);
}
void AudioEngine::retryPrimedSourceRestart(){
    std::unique_ptr<PlanUpdate> update(missedPrimedSourceRestart_.exchange(nullptr,std::memory_order_acq_rel));
    if(!update)return;
    const auto previous=*update->adoptionTime;
    planUpdateBusy_.store(false,std::memory_order_release);
    try{
        auto missed=previous;
        while(!update->primedSourceReadChanged && advancePrimedSourceRestart(*update,missed)){
            const auto queued=queueCompiledPlayback(update,previous.anchor.generation);
            if(queued==PlaybackQueueResult::Queued)return;
            if(queued!=PlaybackQueueResult::Stale || !sourceWorkerExecutable_.empty() ||
               !longSingleRestartAtAnchor(*update,*update->adoptionTime))break;
            missed=*update->adoptionTime;
        }
        // When the replay window expires or Read changes after priming,
        // rebuild from the private snapshot and adopt with the current controls.
        const auto cursor=renderCursor_->read();
        if(cursor && samePrimedSourceClock(previous,*cursor) &&
           !sourceProcessingError_.load(std::memory_order_acquire) &&
           resetPrimedSourceRestart(*update) &&
           queueCompiledPlayback(update,previous.anchor.generation)==PlaybackQueueResult::Queued)return;
    }catch(const std::exception &){ /* The graph still owns the old source. */ }
    reclaimPlaybackUpdate(update.release(),true);
    planRejected_.store(true,std::memory_order_release);
}

void AudioEngine::mainThreadTick() {
    if(directVst3ShadowExtended_)for(const auto &shadow:directVst3Shadows_)
        if(shadow)shadow->opening->reclaimFinished();
    reclaimSourceHistoryGrowth();
    retryPrimedSourceRestart();
    collectRestartStandby();
    reclaimProgramOriginReplacement();
    reclaimEffectReplacement();
    for(auto &bus:busEffects_)bus.reclaimLimiterUpdates();
    if(livePrograms_)livePrograms_->pump();
    if(programSources_){
        if(!restartStandby_)restartStandby_=std::move(spareRestartStandby_);
        auto *standby=restartStandby_?&restartStandby_->worker:nullptr;
        const auto *pending=pendingPlan_.load(std::memory_order_acquire);
        const PlanUpdate *loopReplacement=nullptr;
        if(pending && pending->loopSourcePublicationIteration && loopEnabled(std::memory_order_acquire)){
            const auto cursor=renderCursor_->read();
            if(cursor && cursor->loop && cursor->transportIteration==*pending->loopSourcePublicationIteration)
                loopReplacement=pending;
        }
        programSources_->mainThreadTick(standby,loopReplacement);
        // Spare launch can block the control owner. Finish the active
        // replay and publish its adoption frame before replenishing it.
        if(standby && !standby->available() && !programSources_->linearRestartNeedsService()){
            restartStandby_.reset();
            replenishRestartStandby();
        }
    }
    if (auto *retired = retiredPlan_.exchange(nullptr, std::memory_order_acq_rel)) {
        const auto next=sourceRestartAck_.load(std::memory_order_acquire);
        const bool nextPrepared=next>=0 && followingRestarts_[std::size_t(next)];
        const bool replaceStandby=!nextPrepared && !restartStandby_ && !offline_ && !sourceWorkerExecutable_.empty() &&
            retired->sourcesAdopted && std::any_of(retired->sources.begin(),retired->sources.end(),
                [](const auto &source){return source.previousQuiesced;});
        reclaimPlaybackUpdate(retired,true);
        planUpdateBusy_.store(false, std::memory_order_release);
        // This GUI tick runs after audio has fully adopted the replacement.
        if(replaceStandby)replenishRestartStandby();
    }
    // Only query the notifying instance. Program receivers and the offline
    // renderer own their notifications and must consume them independently.
    const auto oldTail=preparedTailFrames_+(effectBypasses_?effectBypasses_->totalTail:0);
    for(std::size_t i=0;i<instruments_.size();++i){
        auto &source=instruments_[i];
        source->mainThreadTick();
        if(!offline_ && !(programSources_ && programSources_->source(i)) && source->takeTailChange())
            preparedTailFrames_=std::max(preparedTailFrames_,finiteTail(source.get()));
    }
    bool insertsChanged=false;
    for(std::size_t bus=0;bus<effects_.size();++bus)
        for(std::size_t slot=0;slot<effects_[bus].size();++slot){
            auto &fx=effects_[bus][slot];
            if(!fx)continue;
            fx->mainThreadTick();
            if(!offline_ && effectBypasses_ && fx->takeTailChange()){
                auto &tail=effectBypasses_->tails[bus][slot];
                tail=std::max(tail,finiteTail(fx.get()));
                insertsChanged=true;
            }
        }
    if(insertsChanged)effectBypasses_->refreshTail();
    const auto newTail=preparedTailFrames_+(effectBypasses_?effectBypasses_->totalTail:0);
    if(newTail>oldTail){
        const auto frames=builtinTailFrames_.load(std::memory_order_relaxed)+(newTail-oldTail);
        builtinTailFrames_.store(std::min(frames,std::uint64_t(sampleRate_*120)),std::memory_order_relaxed);
    }
    // Refill the second slot only when no restart is waiting on the owner.
    if((restartStandbyPrimeTarget_ || (reserveSecondRestartWorker_ && restartStandby_ && !spareRestartStandby_)) &&
       !playbackUpdatePending() && !effectReplacementPending() && !programOriginRestartPending() &&
       sourceRestartRequest_.load(std::memory_order_acquire)<0 && !pluginRestartNeedsService()){
        replenishRestartStandby(true);
    }
    if(!playbackUpdatePending() && deferredNativeRestartRetirementPending() &&
       (!livePluginRestartNeedsService() || !nativeRestartRetirementHasRoom())){
        // Finish new work first unless releasing a slot is required for it.
        // A vendor's teardown can block its owner, so service one per tick.
        const auto slot=std::ranges::find_if(deferredNativeRestartRetirements_,[](const auto &held){return bool(held);});
        slot->reset();
        ++nativeRestartRetirementsServiced_;
    }
}
std::unique_ptr<AudioEngine::PreparedAuxiliaryInputs> AudioEngine::prepareAuxiliaryInputs(
        const Document &document,const LatencyLayout &layout,const decltype(effects_) &effects){
    if(layout.auxiliaryDelays.size()!=document.mixer.size())throw std::logic_error("Auxiliary latency graph dimensions do not match");
    std::unique_ptr<PreparedAuxiliaryInputs> prepared;std::uint32_t maxDelay=0;
    for(std::size_t bus=0;bus<document.mixer.size();++bus){
        if(layout.auxiliaryDelays[bus].size()!=document.mixer[bus].effects.size())throw std::logic_error("Auxiliary latency slots do not match");
        for(std::size_t slot=0;slot<document.mixer[bus].effects.size();++slot){
            if(!effects[bus][slot])continue;
            const auto ports=effects[bus][slot]->inputBusInfo();
            if(ports.size()>32)throw std::runtime_error("Invalid plugin auxiliary input layout");
            if(ports.size()<2)continue;
            std::vector<int> sources(ports.size(),0);std::vector<bool> used(ports.size(),false);
            for(const auto &route:document.mixer[bus].effects[slot].inputRoutes){
                std::size_t input=route.input;
                if(route.stableId){const auto found=std::find_if(ports.begin(),ports.end(),[&](const auto &port){return port.stableId && port.id==route.input;});input=std::size_t(found-ports.begin());}
                if(!isPluginAuxiliaryInput(ports,input))continue;
                if(used[input])throw std::runtime_error("Duplicate plugin auxiliary input route");
                if(route.source<1 || route.source>=int(document.mixer.size()))throw std::runtime_error("Invalid live auxiliary source");
                used[input]=true;sources[input]=route.source;
            }
            if(!prepared)prepared=std::make_unique<PreparedAuxiliaryInputs>();
            const auto delay=layout.auxiliaryDelays[bus][slot];maxDelay=std::max(maxDelay,delay);
            auto &routes=prepared->routes[bus][slot];routes.reserve(ports.size()-1);
            // All already-active SDK auxiliary ports have bounded stable storage,
            // including disconnected ports. Editing a send never activates SDK buses.
            for(std::size_t input=1;input<ports.size();++input)if(isPluginAuxiliaryInput(ports,input)){PreparedAuxInput send;send.input=input;send.source=sources[input];send.delay.prepare(delay);routes.push_back(std::move(send));}
        }
    }
    if(prepared)initializeAuxiliaryHistory(*prepared,maxDelay,document.mixer.size());
    return prepared;
}
void AudioEngine::initializeAuxiliaryHistory(PreparedAuxiliaryInputs &prepared,std::uint32_t maxDelay,std::size_t buses){
    // Reserve a full render quantum of read/write separation.
    const auto storage=planAuxiliaryHistoryStorage(maxDelay,2048,256,std::uint32_t(buses-1),128ull*1024*1024);
    prepared.historyFrames=storage.historyFrames;
    prepared.historyWindow.prepare(storage.delayCapacity);
    for(std::size_t source=1;source<buses;++source)prepared.history[source].assign(prepared.historyFrames*2,0.f);
}
bool AudioEngine::takePluginStateDirty() {
    bool dirty = false;
    for (auto &source : instruments_) dirty = source->takeStateDirty() || dirty;
    for (auto &bus : effects_) for (auto &fx : bus) if (fx) dirty = fx->takeStateDirty() || dirty;
    return dirty;
}
bool AudioEngine::takePreviousSourceError(){
    const bool ordinary=previousSourceError_.exchange(false);
    return (programSources_ && programSources_->takeOutgoingError()) || ordinary;
}
bool AudioEngine::takePluginProcessingError() {
    bool failed = sourceProcessingError_.exchange(false),detailed=false;
    if(programSources_ && programSources_->takeProcessingError()){failed=true;detailed=true;processingErrorReason_=programSources_->processingErrorReason();}
    if(failed && !detailed)processingErrorReason_="Plugin processing failed during source transition. Playback stopped.";
    const bool automationFailed=automationError_.exchange(false);
    const auto transition=sourceTransitionMask_.load(std::memory_order_acquire);
    for(std::size_t i=0;i<instruments_.size();++i)if(!(transition&(std::uint32_t(1)<<i)) && instruments_[i]->takeProcessingError()){if(!detailed){processingErrorReason_=instruments_[i]->processingErrorReason();detailed=true;}failed=true;}
    for(auto &bus:effects_)for(auto &fx:bus)if(fx && fx->takeProcessingError()){if(!detailed){processingErrorReason_=fx->processingErrorReason();detailed=true;}failed=true;}
    if(auxiliaryInputError_.exchange(false) && !failed){processingErrorReason_="Plugin auxiliary input unavailable. Playback stopped.";failed=true;}
    if(automationFailed && !failed){processingErrorReason_="Audio automation failed. Playback stopped.";failed=true;}
    if(renderFailure_.load(std::memory_order_acquire)==RenderFailure::Pending){
        if(!failed)processingErrorReason_="Plugin processing failed. Playback stopped.";
        renderFailure_.store(RenderFailure::Reported,std::memory_order_relaxed);
        failed=true;
    }
    return failed;
}
PluginRestartRequests AudioEngine::observePluginRestartRequests(){
    const auto transition=sourceTransitionMask_.load(std::memory_order_acquire);
    for(std::size_t i=0;i<instruments_.size();++i){
        const auto bit=std::uint32_t(1)<<i;
        if(!(transition&bit) && (!programOriginReplacement_ || programOriginReplacement_->channel!=i) &&
           instruments_[i]->takeRestartRequest())pendingPluginRestarts_.sources|=bit;
        if(programSources_)if(auto *replay=programSources_->source(i);replay && replay->takeRestartRequest())
            pendingPluginRestarts_.replaySources|=bit;
    }
    for(std::size_t bus=0;bus<effects_.size();++bus)for(std::size_t slot=0;slot<effects_[bus].size();++slot){
        auto &fx=effects_[bus][slot];
        if(fx && fx->takeRestartRequest())pendingPluginRestarts_.effects[bus]|=std::uint32_t(1)<<slot;
    }
    return pendingPluginRestarts_;
}
PluginRestartRequests AudioEngine::takePluginRestartRequests(){
    const auto requested=observePluginRestartRequests();
    pendingPluginRestarts_={};
    return requested;
}
bool AudioEngine::sourceMatches(std::size_t index,const Channel &channel) const {
    return index<preparedChannels_.size() && preparedChannels_[index].id==channel.id && sameInstrumentSource(preparedChannels_[index],channel);
}
void AudioEngine::preserveRetiredSourceStates(History &history,Document &document,std::string &error){
    if(retirementStateLost_){error="Outgoing plugin state could not be retained for Undo.";retirementStateLost_=false;}
    for(const auto &source:retiredSourceStates_){
        if(!source.error.empty())error=source.error;
        if(!source.state.empty())history.preserveSourceBoundary(document,source.before,source.after,source.state);
    }
    retiredSourceStates_.clear();
}
void AudioEngine::captureUnchangedStates(Document &document,const Document &baseline){
    struct State {std::string *target;std::string value;};std::vector<State> states;
    auto channel=[](auto &d,const Channel &source)->decltype(&d.channels.front()){
        for(auto &c:d.channels)if(c.id==source.id && c.kind==source.kind && c.asset==source.asset && c.preset==source.preset)return &c;
        return nullptr;
    };
    auto effect=[](auto &d,const PluginSlot &source)->decltype(&d.mixer.front().effects.front()){
        for(auto &bus:d.mixer)for(auto &slot:bus.effects)if(slot.id==source.id && slot.asset==source.asset && slot.index==source.index)return &slot;
        return nullptr;
    };
    for(std::size_t i=0;i<preparedChannels_.size();++i){const auto &source=preparedChannels_[i];
        if(!isPluginKind(source.kind))continue;
        auto *current=channel(document,source);const auto *before=channel(baseline,source);
        if(current && before && current->pluginState==before->pluginState){
            if(!stopReleasedNativeRestartSource(i))throw std::runtime_error("VST3 could not stop for state capture");
            states.push_back({&current->pluginState,capturePluginState(*instruments_[i])});
        }
    }
    for(std::size_t bus=0;bus<preparedEffects_.size();++bus)for(std::size_t slot=0;slot<preparedEffects_[bus].size();++slot){
        if(!effects_[bus][slot])continue;const auto &source=preparedEffects_[bus][slot];
        auto *current=effect(document,source);const auto *before=effect(baseline,source);
        if(current && before && current->state==before->state)states.push_back({&current->state,capturePluginState(*effects_[bus][slot])});
    }
    // Capture every required state before changing the document; failure leaves all targets intact.
    for(auto &state:states)*state.target=std::move(state.value);
}
void AudioEngine::beginStoppedGraphCapture(const Document &d,StoppedGraphCapture &staged){
    if(observePluginRestartRequests())
        throw std::runtime_error("Plugin ports or latency are being rebuilt. Retry saving after the restart.");
    for(std::size_t i=0;i<preparedChannels_.size();++i){
        const auto &original=preparedChannels_[i];
        if(!isPluginKind(original.kind) || isPatternSourceSlot(instruments_[i].get()))continue;
        const auto current=std::ranges::find(d.channels,original.id,&Channel::id);
        if(current==d.channels.end() || !sameInstrumentSource(*current,original))continue;
        if(!stopReleasedNativeRestartSource(i))throw std::runtime_error("VST3 could not stop for state capture");
        staged.add(*instruments_[i]);
    }
    for(std::size_t bus=0;bus<std::min(d.mixer.size(),preparedEffects_.size());++bus){
        const auto &chain=d.mixer[bus].effects;
        for(std::size_t slot=0;slot<preparedEffects_[bus].size();++slot){
            if(!effects_[bus][slot])continue;
            const auto &original=preparedEffects_[bus][slot];
            const auto current=std::ranges::find(chain,original.id,&PluginSlot::id);
            if(current!=chain.end() && current->asset==original.asset && current->index==original.index)
                staged.add(*effects_[bus][slot]);
        }
    }
}
void AudioEngine::captureStates(Document &d,bool preserveRestartRoutes,const PluginRestartRequests *requests,
                                bool requireStableGraph,std::uint32_t *changedLayouts,StoppedGraphCapture *staged,bool *capturedDirty) {
    captureStatesImpl(d,preserveRestartRoutes,requests,requireStableGraph,changedLayouts,true,staged,capturedDirty);
}
void AudioEngine::captureExportStates(Document &snapshot,StoppedGraphCapture *staged) {
    captureStatesImpl(snapshot,false,nullptr,true,nullptr,false,staged);
}
void AudioEngine::captureStatesImpl(Document &d,bool preserveRestartRoutes,const PluginRestartRequests *requests,
                                    bool requireStableGraph,std::uint32_t *changedLayouts,bool updatePrepared,StoppedGraphCapture *staged,
                                    bool *capturedDirty) {
    std::uint32_t changed=0;
    const auto checkStableGraph=[&] {
        if(requireStableGraph && observePluginRestartRequests())
            throw std::runtime_error("Plugin ports or latency are being rebuilt. Retry saving after the restart.");
    };
    checkStableGraph();
    auto next = d;
    auto stablePorts=[](const std::vector<PluginOutputBus> &ports){
        std::unordered_set<std::uint32_t> ids;
        return !ports.empty() && std::all_of(ports.begin(),ports.end(),[&](const auto &port){
            return port.stableId && port.id!=UINT32_MAX && ids.insert(port.id).second;
        });
    };
    auto restoreReceiver=[&](const std::filesystem::path &path,int index,const std::string &state){
        return sourceWorkerExecutable_.empty()?makePlaybackPlugin(path,sampleRate_,index,state,sourceBridgeFrames_)
            :makeRemotePlugin(sourceWorkerExecutable_,path,sampleRate_,index,state,sourceBridgeFrames_);
    };
    std::vector<std::pair<std::size_t,std::string>> capturedSources;
    std::vector<std::pair<PluginSlot *,std::string>> capturedEffects;
    // Edits made while stopped need not have rebuilt plan_ yet. A lane must
    // be active in the actual bounce as well as in the last playback plan.
    std::unordered_map<std::string_view,std::unordered_set<std::uint32_t>> bounceParameters;
    if(!updatePrepared && !plan_.pluginAutomation.empty())
        for(const auto &lane:d.automation)
            if(lane.enabled && !lane.outsideArrangement && !lane.points.empty())
                if(const auto id=pluginAutomationId(lane.parameter))bounceParameters[lane.channelId].insert(*id);
    for (std::size_t i = 0; i < preparedChannels_.size(); ++i) {
        auto &original = preparedChannels_[i];
        // The inactive transport can describe a borrowed plugin's layout,
        // but must never overwrite the preset saved by the actual owner.
        if (!isPluginKind(original.kind) || isPatternSourceSlot(instruments_[i].get()))
            continue;
        for (auto &current : next.channels)
            if (current.id == original.id && sameInstrumentSource(current,original)){
                const bool restarting=preserveRestartRoutes && requests && (requests->sources&(std::uint32_t(1)<<i));
                if(!stopReleasedNativeRestartSource(i))throw std::runtime_error("VST3 could not stop for state capture");
                auto &source=*instruments_[i];
                auto state=staged?staged->take(source):restarting?captureRestartingPluginState(source):
                    requireStableGraph?captureSuspendedProjectPluginState(source,capturedDirty):capturePluginState(source);
                const bool checkRoutes=preserveRestartRoutes &&
                    (!requests || restarting || state!=current.pluginState);
                current.pluginState=std::move(state);
                const bool inspectLayout=changedLayouts && restarting && current.kind=="clap";
                const bool remap=checkRoutes && !current.pluginOutputRoutes.empty();
                if(remap || inspectLayout){
                    constexpr auto layoutError="Plugin restart changed the output layout. Check separate output routes before resuming.";
                    const auto oldPorts=renderInstrument(i)->outputBusInfo();
                    if(remap && current.kind=="clap" && current.pluginOutputIds.empty()){
                        // A destination edit does not change the port at that
                        // ordinal. The stopped legacy table must still describe
                        // the same set of ordinals before we bind them to IDs.
                        if(!original.pluginOutputIds.empty() ||
                           oldPorts.size()!=original.pluginOutputRoutes.size() ||
                           oldPorts.size()!=current.pluginOutputRoutes.size() ||
                           !stablePorts(oldPorts))throw std::runtime_error(layoutError);
                        for(const auto &port:oldPorts)current.pluginOutputIds.push_back(port.id);
                    }
                    const auto path=sourceOverride_.empty()?sourceRoot_/cw::pathFromUtf8(current.asset):sourceOverride_;
                    const auto candidate=restoreReceiver(path,current.preset,current.pluginState);
                    const auto ports=candidate->outputBusInfo();
                    if(inspectLayout){
                        if(!samePluginPortLayout(oldPorts,ports) ||
                           !samePluginPortLayout(source.inputBusInfo(),candidate->inputBusInfo()))
                            changed|=std::uint32_t(1)<<i;
                    }
                    if(remap){
                        if(current.kind=="clap")current=reconcileOutputPorts(current,ports);
                        else if(current.vst3OutputIdentities.empty())
                            current.pluginOutputRoutes=reconcileVst3OrdinalOutputs(current.pluginOutputRoutes,oldPorts,ports,layoutError);
                        else (void)resolveVst3OutputRoutes(current,ports);
                    }
                }
                if(updatePrepared)capturedSources.emplace_back(i,current.pluginState);
            }
    }
    for (std::size_t bus = 0; bus < std::min(next.mixer.size(), preparedEffects_.size()); ++bus)
        for (std::size_t slot = 0; slot < preparedEffects_[bus].size(); ++slot)
            if (effects_[bus][slot])
                for (auto &current : next.mixer[bus].effects)
                    if (current.id == preparedEffects_[bus][slot].id &&
                        current.asset == preparedEffects_[bus][slot].asset &&
                        current.index == preparedEffects_[bus][slot].index){
                        const bool restarting=preserveRestartRoutes && requests && (requests->effects[bus]&(std::uint32_t(1)<<slot));
                        auto &effect=*effects_[bus][slot];
                        auto state=staged?staged->take(effect):restarting?captureRestartingPluginState(effect):
                            requireStableGraph?captureSuspendedProjectPluginState(effect,capturedDirty):capturePluginState(effect);
                        if(const auto active=bounceParameters.find(current.id);active!=bounceParameters.end()){
                            // A stopped receiver can still report the last value
                            // played by a lane. Only the private bounce needs an
                            // origin. Never touch the live mixer or change a save.
                            std::vector<PluginAutomationOrigin> origins;
                            for(const auto &curve:plan_.pluginAutomation){
                                if(!curve.isEffect() || curve.bus!=bus || curve.slot!=slot || curve.curve.points.empty())continue;
                                if(!active->second.contains(curve.parameter))continue;
                                const auto *control=effectAutomationParameter(bus,slot,curve.parameter);
                                if(control && control->read.load(std::memory_order_relaxed))
                                    origins.emplace_back(curve.parameter,control->manual.load(std::memory_order_relaxed));
                            }
                            attachPluginAutomationOrigins(state,origins);
                        }
                        const bool checkRoutes=preserveRestartRoutes &&
                            (!requests || restarting || state!=current.state);
                        if(updatePrepared && !restarting && current==preparedEffects_[bus][slot])
                            capturedEffects.emplace_back(&preparedEffects_[bus][slot],state);
                        current.state=std::move(state);
                        if(checkRoutes && std::any_of(current.inputRoutes.begin(),current.inputRoutes.end(),
                                [](const auto &route){return !route.stableId;})){
                            const auto path=sourceRoot_/cw::pathFromUtf8(current.asset);
                            auto extension=path.extension().string();
                            std::transform(extension.begin(),extension.end(),extension.begin(),
                                [](unsigned char c){return char(std::tolower(c));});
                            const auto before=effects_[bus][slot]->inputBusInfo();
                            if(extension==".clap"){
                                // Bind legacy indices against the stopped graph even when
                                // the document has a staged change to the send source.
                                if(!stablePorts(before))throw std::runtime_error("Resolve unavailable sidechain input routes before restarting the plugin.");
                                std::unordered_set<std::uint32_t> ids;
                                for(auto &route:current.inputRoutes){
                                    if(!route.stableId){
                                        if(!isPluginAuxiliaryInput(before,route.input))
                                            throw std::runtime_error("Resolve unavailable sidechain input routes before restarting the plugin.");
                                        route.input=before[route.input].id;route.stableId=true;
                                    }
                                    if(!ids.insert(route.input).second)
                                        throw std::runtime_error("Resolve duplicate sidechain input routes before restarting the plugin.");
                                }
                            }else if(extension==".vst3"){
                                constexpr auto error="Plugin restart changed the sidechain layout. Check sidechain routes before resuming.";
                                std::vector<int> routesByPort(before.size(),-1);
                                for(std::size_t i=0;i<current.inputRoutes.size();++i){
                                    const auto &route=current.inputRoutes[i];
                                    if(route.stableId || !isPluginAuxiliaryInput(before,route.input) ||
                                       routesByPort[route.input]>=0)throw std::runtime_error(error);
                                    routesByPort[route.input]=int(i);
                                }
                                const auto candidate=restoreReceiver(path,current.index,current.state);
                                const auto mapped=reconcileVst3OrdinalOutputs(routesByPort,before,candidate->inputBusInfo(),error);
                                if(mapped.front()>=0)throw std::runtime_error(error);
                                for(std::size_t port=1;port<mapped.size();++port)
                                    if(mapped[port]>=0)current.inputRoutes[std::size_t(mapped[port])].input=std::uint32_t(port);
                            }
                        }
                    }
    // An isolated plugin can report its restart while replying to the state read.
    checkStableGraph();
    d = std::move(next);
    for(auto &[index,state]:capturedSources)preparedChannels_[index].pluginState.swap(state);
    for(auto &[effect,state]:capturedEffects)effect->state.swap(state);
    if(changedLayouts)*changedLayouts=changed;
}
void AudioEngine::prepareDirectVst3RestartOpening(std::uint64_t startFrame) {
    if(!directVst3ShadowGraphEligible_ || !directVst3ShadowEnabled_)return;
    const bool reused=!directVst3ShadowPristine_;
    if(reused && !directVst3ShadowExtended_)return;
    const auto openingLoopToken=loopModeToken();
    std::shared_ptr<const RenderPlan> openingPlan;
    unsigned prepared=0;
    for(std::size_t i=0;i<preparedChannels_.size() && prepared<4;++i){
        const auto &channel=preparedChannels_[i];
        auto &source=*instruments_[i];
        if(channel.kind!="vst3" || hasPreparedProgramSource(i) ||
           source.latencyFrames()>sourceLatencyBudget_)continue;
        if(reused){
            if(nativeTouchReads_[i].load(std::memory_order_acquire))continue;
            bool allRead=true;
            for(std::size_t j=0;j<plan_.pluginAutomation.size();++j){
                const auto &curve=plan_.pluginAutomation[j];
                if(!curve.isEffect() && curve.channel==i &&
                   !pluginAutomationReads_[j].load(std::memory_order_acquire)){allRead=false;break;}
            }
            if(!allRead)continue;
        }
        try{
            // The stopped device has acknowledged its last block. Deliver its
            // controller feedback before taking a snapshot that does not mutate DSP.
            if(reused)source.mainThreadTick();
            const auto before=directVst3ShadowState(source);
            if(!before || before->latencyRestart)continue;
            std::optional<Channel> stoppedChannel;
            if(reused){
                auto state=captureStoppedDirectVst3ShadowState(source);
                if(!state)continue;
                stoppedChannel=channel;
                stoppedChannel->pluginState=std::move(*state);
            }
            if(!openingPlan)openingPlan=std::make_shared<const RenderPlan>(plan_);
            if(auto opening=prepareOrdinaryVst3RestartOpeningAudio(stoppedChannel?*stoppedChannel:channel,
                                        openingPlan,i,source,sourceRoot_,sampleRate_,
                                        openingLoopToken&1u,startFrame,directVst3ShadowExtended_)){
                if(const auto state=directVst3ShadowState(source);before && state &&
                   !state->latencyRestart && before->editRevision==state->editRevision){
                    const auto nativeLatency=source.latencyFrames();
                    const bool canRebind=directVst3ShadowExtended_ &&
                        std::uint64_t(sourceLatencyBudget_)+256u<opening->capacity();
                    const auto history=canRebind?sourceLatencyBudget_-nativeLatency:0u;
                    directVst3Shadows_[i]=std::make_unique<DirectVst3Shadow>(DirectVst3Shadow{
                        std::move(opening),&source,playbackPlanRevision_,playbackGeneration(),
                        sourceReadRevisions_[i].load(std::memory_order_acquire),state->editRevision,
                        openingLoopToken,startFrame,startFrame+(reused?nativeLatency:0u),
                        nativeLatency,nativeLatency,history,canRebind});
                    ++prepared;
                }
            }
        }catch(const std::exception &){ /* Playback keeps its normal restart path. */ }
    }
}
void AudioEngine::prepareInputOrigins() {
    // Capture before chase queues any events on the receiver.
    for(std::size_t i=0;i<instruments_.size();++i)
        if((isPluginKind(preparedChannels_[i].kind)) && !liveProgramOrigins_[i])
            liveProgramOrigins_[i]=capturePluginState(*instruments_[i]);
}
std::future<InitialGraphPlugin> AudioEngine::stageDirectInputSeed(
        std::size_t channel,const std::shared_ptr<std::atomic<bool>> &cancel) const {
#ifdef _WIN64
    if(offline_ || !sourceWorkerExecutable_.empty() || channel>=instruments_.size() ||
       !instruments_[channel] || channel>=liveProgramOrigins_.size() || !liveProgramOrigins_[channel])return {};
    auto *owner=directPluginOwner(*instruments_[channel]);
    if(!owner)return {};
    const auto &descriptor=preparedChannels_[channel];
    auto path=sourceOverride_.empty()?pathFromUtf8(descriptor.asset):sourceOverride_;
    if(path.is_relative())path=sourceRoot_/path;
    // Capture the actual received state. Neither the engine nor any borrowed
    // receiver is touched by the background constructor.
    auto built=owner->submit([id=descriptor.id,path=std::move(path),rate=sampleRate_,preset=descriptor.preset,
                              origin=*liveProgramOrigins_[channel],bridge=sourceBridgeFrames_,cancel]()->InitialGraphPlugin{
        if(cancel->load(std::memory_order_acquire))return {};
        auto source=makePlaybackPlugin(path,rate,preset,origin,bridge,cancel.get());
        if(cancel->load(std::memory_order_acquire))return {};
        return {id,std::move(source)};
    });
    // Some plug-ins post expensive initialization messages as the preset
    // opens. Publish on the next SDK dispatch, after that message pass and
    // cleanup, so the UI's first MIDI binding does not wait behind them.
    // Tasks on this owner run in FIFO order. Retire a cancelled seed here.
    return owner->submit([built=std::move(built),cancel]() mutable ->InitialGraphPlugin{
        auto seed=built.get();
        if(cancel->load(std::memory_order_acquire))return {};
        return seed;
    });
#else
    (void)channel;(void)cancel;
    return {};
#endif
}
void AudioEngine::seek(std::uint64_t frame,unsigned openingFrames,SeekState state) {
    decltype(directVst3Shadows_) unrenderedOpening;
    const auto openingLoopToken=loopModeToken();
    if(state==SeekState::Reset && frame==0 && directVst3ShadowPristine_)
        for(std::size_t track=0;track<directVst3Shadows_.size();++track){
            auto &shadow=directVst3Shadows_[track];
            if(shadow && shadow->valid && !shadow->through &&
               (shadow->loopToken&1u)==(openingLoopToken&1u))
                unrenderedOpening[track]=std::move(shadow);
        }
    if (state == SeekState::Reset) reset();
    // A restart can arrive before the last opening has been fully re-armed.
    if(sf2Opening_ && (frame==0 || frame==plan_.loopStart))sf2Opening_->prime(128);
    for(std::size_t track=0;track<unrenderedOpening.size();++track){
        auto &shadow=unrenderedOpening[track];
        if(!shadow)continue;
        shadow->generation=playbackGeneration();
        shadow->planRevision=playbackPlanRevision_;
        shadow->loopToken=openingLoopToken;
        directVst3Shadows_[track]=std::move(shadow);
    }
    // Capture the input-session origin before chase queues arrangement notes.
    // Saving a remote receiver with pending note-ons otherwise runs its first
    // DSP block during input preparation, outside the playback failure/restart path.
    prepareInputOrigins();
    position_ = std::min(frame,loopEnabled()?std::max(plan_.length,plan_.loopEnd):plan_.length);capturePosition_=position_;
    if(directVst3ShadowGraphEligible_ && directVst3ShadowEnabled_ &&
       std::ranges::none_of(directVst3Shadows_,[](const auto &shadow){return bool(shadow);}))
        prepareDirectVst3RestartOpening(position_);
    // Public seek requires a stopped device. Refill the bounded onset batch
    // here, never from the audio-owned loop restart path.
    const auto loopEnd=loopEnabled() && plan_.loopEnd>plan_.loopStart?
        plan_.loopEnd:UINT64_MAX;
    for(std::size_t i=0;i<instruments_.size();++i)
        prepareSamplerTempoPlayback(*instruments_[i],plan_,i,sampleRate_,position_,nullptr,offline_?0u:openingFrames,loopEnd);
    if(programSources_){programSources_->refreshManualMirrors(preparedChannels_,instruments_);programSources_->seek(position_);}
    sf2ReplayFrame_=position_;sf2ReplayOrigin_=Sf2ReplayOrigin::Seek;
    const auto finishSeek=[&]{
        displayedPosition_.store(position_,std::memory_order_relaxed);
        resetPrefetchCursor(event_);
        // The stopped control owner can submit work before the device takes
        // over. The opening batch still covers starts due in the first block.
        if(!offline_)prefetchSources(openingFrames);
        publishRenderCursor(0,false);
    };
    if(!plan_.midiEvents.empty()){
        auto chase=chaseMidiPlayback(plan_,position_,true);
        while(midiEvent_<plan_.midiEvents.size() && plan_.midiEvents[midiEvent_].frame<=position_){
            const auto &event=plan_.midiEvents[midiEvent_++];
            if((!programSources_ || !programSources_->source(event.channel)) && !dispatchMidiPlayback(*instruments_[event.channel],plan_,event))throw std::runtime_error("MIDI controller chase failed");
        }
        for(const auto &event:chase.notes)
            instruments_[event.channel]->prefetchNoteWithHistory(event.hz,event.historyAt(position_,sampleRate_),true);
        restoreMidiNotes(chase.notes,chase.contexts,position_);
        event_=std::upper_bound(plan_.events.begin(),plan_.events.end(),position_,[](auto at,const auto &e){return at<e.frame;})-plan_.events.begin();
        finishSeek();
        return;
    }
    std::unordered_map<std::uint64_t, PlaybackEvent> held;
    event_=std::ranges::upper_bound(plan_.events,position_,{},&PlaybackEvent::frame)-plan_.events.begin();
    plan_.events.chasePrefix(event_,[&](const PlaybackEvent &e){chaseNoteEvent(held,e);});
    consumeChasedNotes(plan_,position_,held,[&](const PlaybackEvent &e){
        instruments_[e.channel]->prefetchNoteWithHistory(e.hz,e.historyAt(position_,sampleRate_),true);
        if(!restorePlaybackNote(*instruments_[e.channel],e,position_,sampleRate_,loopOffset_) &&
           offline_ && failedHostPitchStart(*instruments_[e.channel]))sourceProcessingError_=true;
        restoreExpressions(*instruments_[e.channel],e);
    });
    finishSeek();
}
std::vector<ProgramRestartEdits> AudioEngine::captureProgramRestartEdits() const {
    std::vector<ProgramRestartEdits> saved;
    if(programSources_)for(std::size_t i=0;i<preparedChannels_.size();++i){
        const auto &channel=preparedChannels_[i];
        if(channel.kind!="vst3")continue;
        ProgramRestartEdits track{channel.id,channel.asset,channel.preset,{},{}};
        programSources_->captureRestartEdits(i,position(),track);
        if(!track.overrides.empty() || !track.edits.empty())saved.push_back(std::move(track));
    }
    return saved;
}
void AudioEngine::restoreProgramRestartEdits(std::span<const ProgramRestartEdits> saved) {
    for(const auto &track:saved){
        const auto found=std::find_if(preparedChannels_.begin(),preparedChannels_.end(),[&](const auto &channel){
            return channel.id==track.channelId && channel.asset==track.asset &&
                   channel.kind=="vst3" && channel.preset==track.pluginIndex;
        });
        const auto index=std::size_t(found-preparedChannels_.begin());
        if(!hasPreparedProgramSource(index))throw std::runtime_error("Plugin restart could not restore manual edit target.");
        if(!programSources_->restoreRestartEdits(index,track))
            throw std::runtime_error("Plugin restart could not restore a manual parameter edit.");
    }
}
std::uint64_t AudioEngine::directVst3ShadowFrames() const noexcept {
    std::uint64_t frames=0;
    for(const auto &track:directVst3ShadowFrames_)frames+=track.load(std::memory_order_relaxed);
    return frames;
}
std::uint64_t AudioEngine::directVst3ShadowFrames(std::size_t channel) const noexcept {
    return channel<directVst3ShadowFrames_.size()?directVst3ShadowFrames_[channel].load(std::memory_order_relaxed):0;
}
void AudioEngine::beginPausedInputMonitoring() {
    const auto pausedFrame=position_;
    // The monitor keeps processing while the timeline is frozen. Retire the
    // old voices and buffered output before that callback resumes.
    reset();
    position_=capturePosition_=pausedFrame;
    displayedPosition_.store(pausedFrame,std::memory_order_relaxed);
    publishRenderCursor(0,false);
    inputOnly_.store(true,std::memory_order_relaxed);
}
void AudioEngine::resumePausedPlayback(unsigned openingFrames) {
    if(!inputOnly_.load(std::memory_order_relaxed))return;
    seek(position_,openingFrames);
    // The input-only callback used a different clock. Settle the old
    // packets and deliver the chased notes while the device is still stopped.
    for(auto &instrument:instruments_)settleStoppedRemoteAudio(*instrument);
    for(auto &chain:effects_)for(auto &effect:chain)if(effect)settleStoppedRemoteAudio(*effect);
}
void AudioEngine::resetForMidiReplay(std::size_t channel,std::uint64_t deviceSession,const std::string *cachedOrigin){
    // Only the stopped control owner can detach the input bank. Always reset
    // the song, preview queues, transport, delay lines and MIDI clock normally.
    if(!livePrograms_ || channel>=liveProgramOrigins_.size() || liveProgramsChannel_!=channel ||
       !liveProgramOrigins_[channel] || (cachedOrigin && *cachedOrigin!=*liveProgramOrigins_[channel]) ||
       realtimeMidi_->failed || realtimeMidi_->blocked || !liveHistoryAccepted_.empty() ||
       !livePrograms_->rewindUnused(deviceSession,*liveProgramOrigins_[channel])){
        reset();
        return;
    }
    auto unused=std::move(livePrograms_);
    reset();
    const auto budget=unused->latencyFrames();
    adoptPluginInput(std::move(unused),channel,budget);
}
void AudioEngine::reset() {
    processingTracks_.store(0,std::memory_order_relaxed);
    for(auto &peak:channelPeaks_)peak.store(0,std::memory_order_relaxed);
    directVst3Shadows_={};
    for(auto &frames:directVst3ShadowFrames_)frames.store(0,std::memory_order_relaxed);
    midiClock_.clear();
    captureClock_->clear();
    followingRestarts_={};
    sourceRestartDrainRemaining_.fill(0);
    restartPreflightMask_.store(0,std::memory_order_relaxed);
    restartNeedsNativeStopMask_.store(0,std::memory_order_relaxed);
    audioQuiescedSource_=-1;
    for(auto &controls:restartPreviewControls_)controls.clear();
    sourceRestartRequest_.store(-1,std::memory_order_relaxed);
    sourceRestartAck_.store(-1,std::memory_order_relaxed);
    reclaimProgramOriginReplacement(true);
    reclaimEffectReplacement(true);
    sourcePreviewControlMask_.store(0,std::memory_order_release);
    untrackedAuditionMask_.store(0,std::memory_order_release);
    for(auto &input:tempoAudition_)if(input)input->cancel(renderedFrames_);
    inputParameterEpoch_.fetch_add(2,std::memory_order_acq_rel);
    inputParameterEpoch_.fetch_and(~std::uint64_t(1),std::memory_order_acq_rel);
    livePrograms_.reset();liveProgramDelays_.clear();
    liveProgramsChannel_=SIZE_MAX;liveProgramsPrimed_=false;liveHistoryAccepted_.clear();
    if(programSources_)programSources_->reset();
    playbackGeneration_.fetch_add(1,std::memory_order_relaxed);
    invalidateTempoPreparation();++tempoAuditionRevision_;
    ++renderEpoch_;publishRenderCursor(0,false);
    // Device stopped: retire the previous playback epoch before any UI editor callback.
    for(auto &plugin:instruments_)plugin->publishUiEventClock(-1,0,sampleRate_,0);
    for(auto &chain:effects_)for(auto &plugin:chain)if(plugin)plugin->publishUiEventClock(-1,0,sampleRate_,0);
    // Seeking discards the delayed audio, so apply any adopted restore immediately.
    if(automationTransition_)for(auto &restore:automationTransition_->effectRestores)
        if(restore.pending)restoreEffectAutomationParameter(restore);
    clearPlanUpdates();
    postroll_=false;
    countIn_.reset();
    countInRemaining_.store(0, std::memory_order_relaxed);
    for (auto &chain : sourceDelays_)
        for(auto &delay:chain)delay.reset();
    inputDelay_.reset();
    sourceRestartFades_={};
    for(auto &channel:outputRouteFades_)for(auto &fade:channel)fade={};
    outputRouteFadeMask_.store(0,std::memory_order_release);
    inputOnly_=false;
    for (auto &delay : busDelays_)delay.reset();
    for (auto &delay : limiterDelays_)delay.reset();
    if(effectBypasses_){
        effectBypasses_->automationDryUntil={};
        for(std::size_t bus=0;bus<effects_.size();++bus)for(std::size_t slot=0;slot<effects_[bus].size();++slot)
            if(auto &effect=effects_[bus][slot]){
                const bool nativeReset=!offline_ && resetStoppedClapInsert(*effect);
                effectBypasses_->slots[bus][slot].reset(effectEnabled_[bus][slot].load(std::memory_order_relaxed),
                    !offline_ && !nativeReset && effect->inputBusCount());
            }
    }
    if(auxiliaryInputs_){
        auxiliaryInputs_->writeFrame=0;
        auxiliaryInputs_->historyWindow.reset();
        for(auto &history:auxiliaryInputs_->history)std::fill(history.begin(),history.end(),0.f);
        for(auto &bus:auxiliaryInputs_->routes)for(auto &slot:bus)for(auto &route:slot){route.fadeRemaining=route.waitRemaining=0;route.delay.reset();}
    }
    auxiliaryRouteFadeCount_=0;auxiliaryRouteFading_.store(false,std::memory_order_release);
    for (auto &effect : busEffects_)effect.reset();
    for (auto &instrument : instruments_){
        instrument->silence();instrument->clearMidiControls();
        discardStoppedRemoteAudio(*instrument);
        discardStoppedVst2Audio(*instrument);
        discardStoppedVst3Audio(*instrument);
    }
    for(auto &chain:effects_)for(auto &effect:chain)if(effect)discardStoppedRemoteAudio(*effect);
    sf2ReplayFrame_=0;sf2ReplayOrigin_=Sf2ReplayOrigin::Linear;historyReplayMask_=sf2NoteReplayMask_=0;
    for(std::size_t i=0;i<instruments_.size();++i){
        if(supportsSourceReplay(instruments_[i].get()))historyReplayMask_|=std::uint32_t(1)<<i;
        if(dynamic_cast<Sf2Instrument *>(instruments_[i].get()))sf2NoteReplayMask_|=std::uint32_t(1)<<i;
    }
    midiEvent_=0;
    livePreview_->fill({});renderedFrames_=0;automationClock_.reset();clickTrack_.reset();
    timelineParameterBatchBusy_.store(false,std::memory_order_release);
    previewRead_ = 0;
    slideHistory_={};
    previewWrite_ = 0;
    previewPanic_ = false;
    cancelRealtimeMidi();realtimeMidi_->cancel=false;realtimeMidi_->failed=false;realtimeMidi_->blocked=false;realtimeMidi_->clearTiming();
    pendingPreviewFirst_=pendingPreviewCount_=0;latePreviewEvents_=0;droppedPreviewEvents_=0;
    auditionOnly_ = false;
    rollPreviewHeadroom_ = false;
    event_ = 0;resetPrefetchCursor(0);
    position_ = 0;loopOffset_=0;capturePosition_=0;midiLoopRecording_=false;
    sf2RecordingLoopStart_.reset();renderCursor_->clearCompletedSf2Loops();
    activePlanHasCompletedSf2Loop_=false;
    retiredSf2LoopPlans_.fill({});
    nextRetiredSf2LoopPlan_=0;
    displayedPosition_ = 0;
    finished_ = false;
    peak_ = 0;
    for (auto &peak : busPeaks_)
        peak.store(0, std::memory_order_relaxed);
    publishRenderCursor(0,false);
}
void AudioEngine::releasePrepared(RetiringPlugins *retiring) {
    directVst3ShadowGraphEligible_=directVst3ShadowPristine_=false;
    directVst3RestartReserve_.reset();
    restartStandbyBuild_={};
    surgeRestartStandbys_={};
    restartStandby_.reset();
    spareRestartStandby_.reset();
    reserveSecondRestartWorker_=false;
    restartStandbyPrimeTarget_=0;
    // Ordinary reset preserves the prepared limiter and rebuilds the reverb.
    // Drop their storage first when the whole graph is going away.
    for(auto &bus:busEffects_)bus.releasePrepared();
    reset();
    pendingPluginRestarts_={};
    // reset() cancelled the auditions while their borrowed samplers were alive.
    tempoAudition_={};
    if(retiring){
        retireLocalPlugins(instruments_,*retiring,&preparedChannels_);
        for(auto &chain:effects_)retireLocalPlugins(chain,*retiring);
    }
    instruments_.clear();audioInstruments_.fill(nullptr);for(auto &routes:audioRoutes_)routes.clear();
    historyReplayMask_=sf2NoteReplayMask_=0;
    liveProgramOrigins_.fill(std::nullopt);
    for(auto &ports:additionalOutputPorts_)ports.clear();
    for(auto &ports:audioAdditionalOutputPorts_)ports.clear();
    programSources_.reset();
    for(auto &chain:effects_)chain.clear();
    for(auto &chain:audioEffects_)chain.fill(nullptr);
    for(auto &bus:effectAutomationReads_)for(auto &slot:bus)slot={};
    auxiliaryInputs_.reset();auxiliaryInputError_.store(false,std::memory_order_relaxed);
    preparedChannels_.clear();preparedEffects_.clear();effectBypasses_.reset();
    directWorkerCount_=0;
    for(auto &worker:directWorkers_)worker.reset();
    playbackBindings_.reset();setPlaybackMidi({});
    for(auto &source:sourceDelays_)for(auto &delay:source)delay=LatencyDelay{};
    for(auto &delay:busDelays_)delay=LatencyDelay{};
    for(auto &delay:limiterDelays_)delay=LatencyDelay{};
    inputDelay_=LatencyDelay{};primaryHistory_={};sourceRestartFades_={};
    plan_=RenderPlan{};pluginAutomationReads_.reset();streamingSources_=false;
    busCount_=0;latency_=automationLatency_=parallelInsertLatency_=masterLimiterLatency_=sourceLatencyBudget_=0;preparedTailFrames_=0;
    automationError_.store(false);planRejected_.store(false);
    renderFailure_.store(RenderFailure::None,std::memory_order_relaxed);
    publishRenderCursor(0,false);
}
static double builtinTailSeconds(const Document &document) {
    std::array<MixerStrip,33> limits{};
    for(std::size_t bus = 0; bus < document.mixer.size(); ++bus) {
        const auto &strip = document.mixer[bus];
        auto &limit = limits[bus];
        copyBuiltinEffects(strip, limit);
        limit.delayEnabled = strip.delayEnabled;
        limit.delayMs = strip.delayMs;
        limit.delayFeedback = strip.delayFeedback;
        limit.delayMix = strip.delayMix;
    }
    for(const auto &lane : document.automation) {
        if(!lane.enabled || lane.outsideArrangement || lane.points.empty())continue;
        const auto target = builtinEffectTarget(lane.parameter);
        if(!target || (!isReverbParameter(target->parameter) && target->parameter < BuiltinEffectParameter::DelayEnabled))continue;
        const auto &control = builtinEffectControl(target->parameter);
        auto &strip = limits[target->bus];
        const auto peak = std::ranges::max_element(lane.points, {}, &AutomationPoint::value)->value;
        control.set(strip, std::max(control.value(strip), peak));
    }
    double seconds = 0;
    for(std::size_t bus = 0; bus < document.mixer.size(); ++bus) {
        const auto &strip = limits[bus];
        if(strip.reverbEnabled && strip.reverbMix > 0)
            seconds += strip.reverbPreDelayMs*.001 + strip.reverbRoomMs*.008 + strip.reverbRt60*2;
        if(strip.delayEnabled && strip.delayMix > 0)
            seconds += strip.delayMs * .001 * (strip.delayFeedback > 0 ? 1 + std::log(1e-6) / std::log(strip.delayFeedback) : 1);
    }
    return seconds;
}
void AudioEngine::updateMix(const Document &d) {
    if (d.channels.size() != instruments_.size() || d.mixer.size() != busCount_)
        return;
    if(liveArrangementMix_){
        static_assert(Clip::maxRow==127);
        std::array<std::uint64_t,2> mask{};
        if(!offline_ && (!d.arrangementSoloRows.empty() || std::ranges::any_of(d.arrangementTracks,
                [](const auto &row){return row.style.muted;})) && canMixArrangementRows(d)){
            for(int row=0;row<=Clip::maxRow;++row)
                if(!arrangementRowAudible(d,row))mask[row/64]|=std::uint64_t(1)<<(row%64);
        }
        for(unsigned i=0;i<mask.size();++i)mutedRows_[i].store(mask[i],std::memory_order_relaxed);
    }
    // Apply the three-second playback floor only at the stop check so a
    // notification extending a short tail does not add to that floor.
    const auto pluginTail=preparedTailFrames_+(effectBypasses_?effectBypasses_->totalTail:0);
    const auto builtins=std::uint64_t(std::ceil(sampleRate_*std::clamp(builtinTailSeconds(d),0.,120.)));
    builtinTailFrames_.store(std::min(builtins+pluginTail,std::uint64_t(sampleRate_*120)),std::memory_order_relaxed);
    masterGain_.store(float(d.masterGain), std::memory_order_relaxed);
    auto update = [](AtomicStrip &target, double gain, double pan, bool muted, bool solo) {
        target.gain.store(float(gain), std::memory_order_relaxed);
        target.pan.store(float(pan), std::memory_order_relaxed);
        target.muted.store(muted, std::memory_order_relaxed);
        target.solo.store(solo, std::memory_order_relaxed);
    };
    for (std::size_t i = 0; i < d.channels.size(); ++i) {
        auto &c = d.channels[i];
        update(channelMix_[i], c.gain, c.pan, c.muted, c.solo);
        channelMix_[i].route.store(c.mixer, std::memory_order_relaxed);
    }
    for (std::size_t i = 0; i < d.mixer.size(); ++i) {
        auto &m = d.mixer[i];
        // Solo temporarily overrides a stored insert mute, including taps and automation.
        update(busMix_[i], m.gain, m.pan, m.muted && !(i && m.solo), m.solo);
        busEffects_[i].update(m, &eqAutomationReads_[i]);
        for(std::size_t slot=0;slot<std::min(m.effects.size(),effects_[i].size());++slot){
            const auto &current=m.effects[slot],&prepared=preparedEffects_[i][slot];
            if(effects_[i][slot] && current.id==prepared.id && current.asset==prepared.asset && current.index==prepared.index)
                effectEnabled_[i][slot].store(current.enabled,std::memory_order_relaxed);
        }
    }
}
void AudioEngine::applyPreviousSourceAutomation(PlanUpdate::Source &source,std::uint64_t frame,std::uint64_t quantumFloor){
    auto &previous=*source.previous;
    const auto &curves=sourceTransition_->plan.pluginAutomation;
    for(std::size_t index=0;index<curves.size();++index){
        const auto &curve=curves[index];
        if(curve.isEffect() || curve.channel!=source.channel || curve.curve.points.empty() ||
           !pluginAutomationReads_[index].load(std::memory_order_relaxed) ||
           previous.automationReadHeld(curve.parameter,nativeTouchReads_[source.channel].load(std::memory_order_relaxed)))continue;
        if(!previous.setAutomationParameter(curve.parameter,curve.controlValueAt(frame,quantumFloor))){
            source.previousFailed=true;
            previousSourceError_.store(true,std::memory_order_release);
        }
    }
}
void AudioEngine::dispatchPreviousSource(const PlaybackEvent &event){
    if(!sourceTransition_ || !sourceHadAudio_)return;
    const auto found=std::find_if(sourceTransition_->sources.begin(),sourceTransition_->sources.end(),[&](const auto &s){return s.channel==event.channel;});
    if(found==sourceTransition_->sources.end() || !found->previous || found->previousQuiesced || found->previousFailed)return;
    auto &instrument=*found->previous;
    if(event.expression)dispatchExpression(instrument,event);
    else if(event.pitch)dispatchSamplerTempoPitch(instrument,event,sampleRate_,loopOffset_);
    else if(!event.on)instrument.noteOff(event.id);
    else restorePlaybackNote(instrument,event,event.frame,sampleRate_,loopOffset_);
}
void AudioEngine::renderSegment(float *output, int frames, std::uint32_t stagedAutomationSources) {
    auto *historyGrowth=pendingSourceHistoryGrowth_.load(std::memory_order_acquire);
    const bool audition=auditionOnly_.load(std::memory_order_relaxed);
    const bool renderSources=!inputOnly_.load(std::memory_order_relaxed) && !countInRender_;
    const bool timeline=!audition && renderSources;
    std::fill_n(output, std::size_t(frames) * 2, 0.f);
    std::array<std::array<float, 512>, 33> buses;
    std::array<float, 512> scratch{},previousSource{};
    std::array<std::array<float, 256>, 33> detector;
    std::array<float, 33> peaks{};
    std::array<std::uint64_t,2> mutedRows{};
    if(timeline && liveArrangementMix_)for(unsigned i=0;i<mutedRows.size();++i)
        mutedRows[i]=mutedRows_[i].load(std::memory_order_relaxed);
    bool channelSolo = false, busSolo = false;
    bool anyPreviewDamper=false;
    for (std::size_t i = 0; i < instruments_.size(); ++i){
        channelSolo |= channelMix_[i].solo.load(std::memory_order_relaxed);
        if(timeline && programSources_ && programSources_->source(i) && !anyPreviewDamper)
            anyPreviewDamper=std::ranges::any_of(restartPreviewControls_[i].damper,[](bool down){return down;});
    }
    std::uint32_t damperHeldPreviews=0;
    if(anyPreviewDamper)for(const auto &key:*livePreview_)
        if(key.id && key.released && restartPreviewControls_[key.channel].damper[key.midiChannel])
            damperHeldPreviews|=std::uint32_t(1)<<key.channel;
    for (std::size_t i = 1; i < busCount_; ++i)
        busSolo |= busMix_[i].solo.load(std::memory_order_relaxed);
    auto stereoGain=[](float gain,float pan){
        return std::pair{gain * (pan > 0 ? 1 - pan : 1), gain * (pan < 0 ? 1 + pan : 1)};
    };
    auto control = [&](AtomicStrip &m, bool solo) {
        auto gain=m.gain.load(std::memory_order_relaxed);
        const auto pan=m.pan.load(std::memory_order_relaxed);
        if (m.muted.load(std::memory_order_relaxed) ||
            (solo && !m.solo.load(std::memory_order_relaxed)))
            gain = 0;
        return stereoGain(gain,pan);
    };
    // Splitting upstream instruments at every 32-frame mixer tick can
    // trigger CPU protection even offline. Only the affected stages
    // need the fine grid. Keep every musical event and automation knot
    // as a processing boundary. A mixer-only knot can stay inside one
    // device job, provided each processor still sees both sub-blocks.
    // Transitions and latency-changing parameters need the shared clock.
    const bool hasMixerOrPluginCurves=timeline && (hasMixerOrPluginAutomation() ||
        (automationTransition_ && !automationTransition_->plan.builtinEffectAutomation.empty()));
    std::array<std::uint8_t,33> localSlots{};
    // A compensated insert may be just one sample out of phase with the
    // monitor. Sending the resulting 1+31 blocks through every live receiver
    // can trip an instrument's overload guard. Keep these ticks at the insert.
    // Dated MIDI input still bounds the source block below.
    const bool localMonitor=hasMixerOrPluginCurves && livePrograms_ && !offline_ && sourceWorkerExecutable_.empty() &&
        liveProgramsChannel_<instruments_.size() && audioInstruments_[liveProgramsChannel_] &&
        !remoteBridgeLatency(*audioInstruments_[liveProgramsChannel_]);
    bool sourceGrid=false;
    const bool localMixer=hasMixerOrPluginCurves && !sourceTransition_ &&
        !automationTransition_ && (!livePrograms_ || localMonitor) && !callbackInput_ &&
        (effectBypasses_ || std::ranges::any_of(preparedChannels_,[](const auto &source){return isPluginKind(source.kind);})) &&
        collectLocalMixerSlots(localSlots,&sourceGrid);
    std::uint64_t localEqBuses=0,localBuiltinBuses=0;
    if(localMixer && plan_.mixerLanes){
        localEqBuses=plan_.mixerLanes->eqBuses;
        localBuiltinBuses=plan_.mixerLanes->builtinBuses;
    }else if(localMixer){
        for(const auto &curve:plan_.eqAutomation)localEqBuses|=std::uint64_t{1}<<curve.target.bus;
        for(const auto &curve:plan_.builtinEffectAutomation)localBuiltinBuses|=std::uint64_t{1}<<curve.target.bus;
    }
    const bool fixedMonitorGrid=localMixer && localMonitor &&
        needsDirectVst3ControlGrid(*audioInstruments_[liveProgramsChannel_]);
    // Some shared-wheel receivers advance one random stream for the parent
    // and all pitch parts. Preserve their call boundaries, without forcing
    // every other instrument and effect through the same small calls.
    const bool localGrid=fixedMonitorGrid && audioRoutes_[liveProgramsChannel_].size()==1 &&
        liveProgramDelays_.size()==1 && audioAdditionalOutputPorts_[liveProgramsChannel_].empty() &&
        !(programSources_ && programSources_->source(liveProgramsChannel_));
    const bool hasParameterCurves=hasMixerOrPluginCurves && (sourceGrid || !localMixer || (fixedMonitorGrid && !localGrid));
    const int quantum=hasParameterCurves?32:256;
    // A mixer tick may split one cold callback into eight short segments.
    // Keep pairing only the original cold instance with its private monitor,
    // without changing either receiver's block boundaries or transport.
    const IInstrument *coldMonitor=nullptr;
    for (int offset = 0; offset < frames;) {
        int count = std::min(!hasParameterCurves?256:quantum-int((position_+offset)%quantum), frames-offset);
        for(auto pending=programDelayChangeMask_.load(std::memory_order_relaxed);pending;pending&=pending-1)
            count=std::min(count,int(programDelayChanges_[std::countr_zero(pending)].remaining));
        if(programSources_){programSources_->advanceManualClock(renderedFrames_);count=int(programSources_->ordinaryReleaseFrames(unsigned(count)));}
        for(std::size_t channel=0;channel<tempoAudition_.size();++channel)if(auto &input=tempoAudition_[channel]){
            if(sourceTransition_ && input->waiting() && std::ranges::any_of(sourceTransition_->sources,
                [channel](const auto &source){
                    return source.channel==channel && source.tempoAuditionPrepared && !source.tempoAuditionCarry;
                })){
                // This phrase has no matching outgoing voice to fade against.
                // Start it once the new receiver can deliver its full level.
                const auto end=sourceTransition_->sourceWarmFrames+(sourceHadAudio_?256u:0u);
                if(sourceFadeCursor_<end){
                    count=int(std::min(unsigned(count),end-sourceFadeCursor_));
                    continue;
                }
            }
            input->process(renderedFrames_);
            if(const auto rejected=input->takeRejectedNotes())realtimeMidi_->rejectedNotes.fetch_add(rejected,std::memory_order_relaxed);
            if(auto next=input->nextFrame();next && *next>renderedFrames_)count=int(std::min<std::uint64_t>(count,*next-renderedFrames_));
        }
        if(livePrograms_){
            livePrograms_->process(renderedFrames_);
            if(const auto rejected=livePrograms_->takeRejectedNotes())
                realtimeMidi_->rejectedNotes.fetch_add(rejected,std::memory_order_relaxed);
            if(auto next=livePrograms_->nextFrame();next && *next>renderedFrames_)
                count=int(std::min<std::uint64_t>(count,*next-renderedFrames_));
        }
        const auto frame=position_+offset;
        if(timeline && programSources_)count=int(programSources_->restartBoundary(frame,unsigned(count)));
        if(timeline && !postroll_ && sourceTransition_ && sourceHadAudio_){
            // A clock change can move the playhead in either direction. Feed
            // the fading receiver only events on its original frame axis.
            const auto oldFrame=sourceTransition_->retimeAtPlayhead && sourceTransition_->adoptionTime?
                sourceTransition_->adoptionTime->frame+sourceFadeCursor_:frame;
            const auto &controls=sourceTransition_->previousSourceMidi;
            while(sourceOldMidiEvent_<controls.size() && controls[sourceOldMidiEvent_].event.frame<=oldFrame){
                const auto &event=controls[sourceOldMidiEvent_++].event;
                auto source=std::find_if(sourceTransition_->sources.begin(),sourceTransition_->sources.end(),
                    [&](const auto &s){return s.channel==event.channel;});
                if(source!=sourceTransition_->sources.end() && source->previous && !source->previousQuiesced && !source->previousFailed &&
                   !dispatchMidiPlayback(*source->previous,sourceTransition_->plan,event))source->previousFailed=true;
            }
            if(sourceOldMidiEvent_<controls.size())count=int(std::min(std::uint64_t(count),controls[sourceOldMidiEvent_].event.frame-oldFrame));
            const auto &events=sourceTransition_->previousSourceEvents;
            while(sourceOldEvent_<events.size() && events[sourceOldEvent_].event.frame<=oldFrame)dispatchPreviousSource(events[sourceOldEvent_++].event);
            if(sourceOldEvent_<events.size())count=int(std::min(std::uint64_t(count),events[sourceOldEvent_].event.frame-oldFrame));
        }
        auto controlFrame=(frame/32)*32;
        // With the transport held, the same knots would split every callback.
        // Live event and program boundaries above still use renderedFrames_.
        int mixerCut=0;
        if(timeline){
            const auto boundary=std::upper_bound(plan_.pluginAutomationFrames.begin(),plan_.pluginAutomationFrames.end(),frame);
            if(boundary!=plan_.pluginAutomationFrames.begin())controlFrame=std::max(controlFrame,*std::prev(boundary));
            if(boundary!=plan_.pluginAutomationFrames.end() && *boundary-frame<unsigned(count)){
                // An insert knot still divides every receiver's calls, but a
                // queued wet strip need not join halfway through a device block.
                // Only combine independent local jobs with a single such cut.
                const auto canPair=[&]{
                    if(!deviceMixReady_ || count<160 || output+2*(offset+count)!=deviceBlockEnd_ ||
                       !localMixer || hasParameterCurves || livePrograms_ || postroll_ ||
                       !directWorkerCount_ || !effectBypasses_ || automationLatency_ || offline_ ||
                       auxiliaryInputs_ || mixerBusObserver_ || historyGrowth || hasPreparedProgramSources() ||
                       programDelayChangeMask_.load(std::memory_order_relaxed) ||
                       outputRouteFadeMask_.load(std::memory_order_relaxed) ||
                       effectControlToken_.load(std::memory_order_acquire) ||
                       (std::next(boundary)!=plan_.pluginAutomationFrames.end() &&
                        *std::next(boundary)-frame<unsigned(count)))return false;
                    for(std::size_t ch=0;ch<instruments_.size();++ch){
                        const auto ports=audioRoutes_[ch].size();
                        if(!isPluginKind(preparedChannels_[ch].kind) || audioSourceQuiesced(ch) ||
                           !audioAdditionalOutputPorts_[ch].empty() ||
                           (ports>1 && effectBypasses_->pairedOutputs[ch].size()!=ports) ||
                           nativeTouchReads_[ch].load(std::memory_order_relaxed) ||
                           sourceRestartFades_[ch].incomingWarm || sourceRestartFades_[ch].incomingFade ||
                           (directVst3Shadows_[ch] && directVst3Shadows_[ch]->valid) ||
                           audioInstruments_[ch]->processingSuspendedForRestart() ||
                           remoteBridgeLatency(*audioInstruments_[ch]))return false;
                    }
                    for(std::size_t bus=0;bus<busCount_;++bus){
                        for(std::size_t slot=0;slot<effects_[bus].size();++slot){
                            auto *fx=audioEffects_[bus][slot];
                            if(!fx || effectQuiesced(bus,slot) || remoteBridgeLatency(*fx) ||
                               fx->processingSuspendedForRestart() ||
                               effectTouchReads_[bus][slot].load(std::memory_order_relaxed))return false;
                        }
                    }
                    return true;
                };
                if(canPair())mixerCut=int(*boundary-frame);
                else count=int(*boundary-frame);
            }
        }
        for(std::size_t bus=0;bus<busCount_;++bus) {
            busEffects_[bus].clearEqAutomation();
            busEffects_[bus].clearBuiltinAutomation();
        }
        const bool looping=loopEnabled();
        const auto *outgoingTempo=automationTransition_ && automationTransition_->futureTempoEdit?
            &automationTransition_->plan:nullptr;
        const auto quantumFloor=timeline?automationClock_.observe(renderedFrames_,frame,
            looping?plan_.loopStart:0,looping?plan_.loopEnd:0):0;
        // Even an ordinary wrap changes the phase of audio already in PDC.
        const bool delayedScoreClock=automationClock_.retimed() || loopOffset_!=0;
        // A strip follows audio already in source PDC. Determine the mute
        // masks by spans; only varying strips consult the per-frame table.
        // Row edges must not fragment unrelated instrument or insert calls.
        std::uint32_t rowGates=0,varyingRows=0;
        std::array<std::uint32_t,256> rowGatesAt;
        if(mutedRows[0] || mutedRows[1]){
            for(int at=0;at<count;){
                const auto rendered=renderedFrames_+unsigned(at);
                auto rowFrame=frame+at;
                auto span=std::uint64_t(count-at);
                const auto *score=&plan_;
                if(automationLatency_){
                    const auto cursor=automationClock_.delayed(rendered,automationLatency_);
                    rowFrame=cursor.frame;
                    span=std::min(span,cursor.untilDiscontinuity);
                    if(outgoingTempo && rendered-automationTransitionStart_<automationLatency_){
                        score=outgoingTempo;
                        span=std::min(span,automationLatency_-(rendered-automationTransitionStart_));
                    }
                }
                std::uint32_t mask=0;
                for(std::size_t channel=0;channel<instruments_.size();++channel){
                    const auto &rows=score->rowStarts[channel];
                    if(rows.empty())continue;
                    const auto next=std::ranges::upper_bound(rows,rowFrame,{},&RenderPlan::RowStart::first);
                    if(next!=rows.begin()){
                        const auto row=std::prev(next)->second;
                        if(mutedRows[row/64]&(std::uint64_t(1)<<(row%64)))mask|=std::uint32_t(1)<<channel;
                    }
                    // During prefill the delayed clock may sit at frame 0.
                    // No delayed note can arrive before the first valid span.
                    if(automationLatency_ && rendered>=automationLatency_ && next!=rows.end())
                        span=std::min(span,next->first-rowFrame);
                }
                if(!at)rowGates=mask;
                else if(mask!=rowGates && !varyingRows)std::fill_n(rowGatesAt.begin(),at,rowGates);
                varyingRows|=mask^rowGates;
                if(varyingRows)std::fill_n(rowGatesAt.begin()+at,span,mask);
                at+=int(span);
            }
        }
        if(timeline && effectBypasses_){
            const auto &leads=effectBypasses_->leadBoundaries;
            const auto limitToBoundary=[&](std::uint64_t elapsed){
                if(leads.empty() || elapsed>=leads.back())return;
                const auto first=std::upper_bound(leads.begin(),leads.end(),elapsed);
                count=int(std::min<std::uint64_t>(count,*first-elapsed));
            };
            limitToBoundary(renderedFrames_);
            if(postroll_)limitToBoundary(renderedFrames_-effectBypasses_->postrollStart);
            if(delayedScoreClock)for(auto lead:leads){
                if(renderedFrames_<lead)break;
                const auto cursor=automationClock_.delayed(renderedFrames_,lead);
                count=int(std::min<std::uint64_t>(count,cursor.untilDiscontinuity));
            }
        }
        // PDC priming and loop discontinuities can shorten the interval.
        if(mixerCut && output+2*(offset+count)!=deviceBlockEnd_){
            count=std::min(count,mixerCut);
            mixerCut=0;
        }
        auto automationAt=[&](const CompiledAutomation &curve,std::uint32_t latency,int at,int &limit){
            // After a wrap, audio already in the delay line still belongs
            // to that pass even if the user just disabled or moved the loop.
            if(delayedScoreClock && latency){
                const auto cursor=automationClock_.delayed(renderedFrames_+at,latency);
                const auto input=cursor.frame;
                auto sample=std::max(input-input%32,cursor.quantumFloor);
                const auto next=std::upper_bound(curve.points.begin(),curve.points.end(),double(input),
                    [](double position,const auto &point){return position<point.frame;});
                if(next!=curve.points.begin())sample=std::max(sample,std::uint64_t(std::ceil(std::prev(next)->frame)));
                if(next!=curve.points.end())limit=int(std::min<std::uint64_t>(limit,std::uint64_t(std::ceil(next->frame))-input));
                limit=int(std::min<std::uint64_t>(limit,std::min(32-input%32,cursor.untilDiscontinuity)));
                return double(sample);
            }
            const auto now=frame+at;
            const auto floorFrame=mixerCut && at>=mixerCut?frame+mixerCut:controlFrame;
            // A delay that is not an integer number of quanta shifts
            // the next tick, including on the very first loop pass.
            if(latency%32){
                if(now<latency){
                    limit=int(std::min<std::uint64_t>(limit,latency-now));
                    return 0.;
                }
                const auto phase=(now-latency)%32;
                limit=std::min(limit,int(32-phase));
                return curve.controlFrameAt(std::max(floorFrame,now-phase),latency);
            }
            const auto sample=curve.controlFrameAt(std::max(floorFrame,now-now%32),latency);
            // A new loop pass starts a control quantum even when no
            // curve has a knot at its (possibly off-grid) first frame.
            return std::max(double(quantumFloor),sample);
        };
        auto fromOutgoingPlan=[&](std::uint32_t latency){
            if(!automationTransition_)return false;
            const auto elapsed=renderedFrames_-automationTransitionStart_;
            if(elapsed>=latency)return false;
            count=int(std::min<std::uint64_t>(count,latency-elapsed));
            return true;
        };
        auto applyEqBands=[&](const RenderPlan &plan,bool outgoing,int at,int &limit,std::size_t bus=SIZE_MAX){
            const auto *index=bus!=SIZE_MAX && plan.mixerLanes?&plan.mixerLanes->eq:nullptr;
            for(std::size_t i=index?index->first[bus]:0;i<plan.eqAutomation.size();i=index?index->next[i]:i+1){
                const auto &curve=plan.eqAutomation[i];
                const auto &target=curve.target;
                if(bus!=SIZE_MAX && bus!=target.bus)continue;
                if(curve.curve.points.empty() || !eqAutomationReads_[target.bus][target.band*3+std::size_t(target.parameter)].load(std::memory_order_relaxed))continue;
                if(fromOutgoingPlan(curve.latencyOffset)!=outgoing)continue;
                const auto eqFrame=automationAt(curve.curve,curve.latencyOffset,at,limit);
                if(!busEffects_[target.bus].setEqAutomation(target.band,target.parameter,curve.curve.valueAt(eqFrame,0)))automationError_.store(true);
            }
        };
        const auto applyBuiltin=[&](const RenderPlan &plan,bool outgoing,int at,int &limit,std::size_t bus=SIZE_MAX){
            const auto *index=bus!=SIZE_MAX && plan.mixerLanes?&plan.mixerLanes->builtin:nullptr;
            for(std::size_t i=index?index->first[bus]:0;i<plan.builtinEffectAutomation.size();i=index?index->next[i]:i+1){
                const auto &curve=plan.builtinEffectAutomation[i];
                if(bus!=SIZE_MAX && curve.target.bus!=bus)continue;
                if(fromOutgoingPlan(curve.latencyOffset)!=outgoing)continue;
                const auto input=automationAt(curve.curve,curve.latencyOffset,at,limit);
                busEffects_[curve.target.bus].setBuiltinAutomation(curve.target.parameter,curve.curve.valueAt(input,0));
            }
        };
        auto applyEq=[&](const RenderPlan &plan,bool outgoing){
            applyEqBands(plan,outgoing,0,count);
            applyBuiltin(plan,outgoing,0,count);
        };
        std::array<std::uint8_t,33> effectAutomationDry{};
        // Removing an oversampling/latency lane changes the same DSP control
        // as a step on the lane. Restore only after the aligned dry fade.
        auto setLatencyControl=[&](std::size_t bus,std::size_t slot,std::uint32_t parameter,
                                   EffectAutomationParameter &state,IInstrument &effect,double value,bool approaching){
            if(state.appliedLive.load(std::memory_order_relaxed)>=0)
                state.automationValue=state.appliedLive.exchange(-1,std::memory_order_acquire);
            if(value!=state.automationValue || approaching)effectAutomationDry[bus]|=std::uint8_t(1u<<slot);
            if(value==state.automationValue)return true;
            if(!effectBypasses_->slots[bus][slot].fullyDry())return false;
            if(effect.setAutomationParameter(parameter,value)){
                state.automationValue=value;
                // Keep dry audio audible while the DSP and isolation bridge
                // finish their latency change.
                const auto bridge=sourceWorkerExecutable_.empty()?0u:sourceBridgeFrames_;
                effectBypasses_->automationDryUntil[bus][slot]=renderedFrames_+
                    std::max<std::uint64_t>(2048,std::uint64_t(bridge)+512);
            }else if(!rejectedDuringRestart(effect,offline_))automationError_.store(true);
            return true;
        };
        auto applyEffects=[&](const RenderPlan &plan,bool outgoing,int at,int &limit,
                              std::size_t bus=SIZE_MAX,std::size_t slot=SIZE_MAX){
            const auto *index=bus!=SIZE_MAX && plan.mixerLanes?&plan.mixerLanes->plugins:nullptr;
            for(std::size_t i=index?index->first[bus*8+slot]:0;i<plan.pluginAutomation.size();i=index?index->next[i]:i+1){
                const auto &curve=plan.pluginAutomation[i];
                if(!curve.isEffect() || curve.curve.points.empty())continue;
                if(bus!=SIZE_MAX && (curve.bus!=bus || curve.slot!=slot))continue;
                auto *state=effectAutomationParameter(curve.bus,curve.slot,curve.parameter);
                if(!state || !state->read.load(std::memory_order_relaxed))continue;
                auto *effect=audioEffects_[curve.bus][curve.slot];
                if(!effect || effectQuiesced(curve.bus,curve.slot) || effect->processingSuspendedForRestart() ||
                   effect->automationReadHeld(curve.parameter,effectTouchReads_[curve.bus][curve.slot].load(std::memory_order_relaxed)))continue;
                if(fromOutgoingPlan(curve.latencyOffset)!=outgoing)continue;
                const auto input=automationAt(curve.curve,curve.latencyOffset,at,limit);
                const auto value=curve.curve.valueAt(input,0);
                if(state->latencyControl && !offline_){
                    auto ahead=input+96.; // 64-frame fade and one automation quantum.
                    if(delayedScoreClock && curve.latencyOffset)
                        ahead=double(automationClock_.delayed(renderedFrames_+96,curve.latencyOffset).frame);
                    else if(loopEnabled() && plan.loopEnd>plan.loopStart && ahead>=double(plan.loopEnd))
                        ahead=double(plan.loopStart)+std::fmod(ahead-double(plan.loopEnd),double(plan.loopEnd-plan.loopStart));
                    bool approaching=curve.curve.step && curve.curve.valueAt(ahead,0)!=value;
                    if(!approaching){
                        if(ahead>=input)approaching=latencySwitchIn(curve.curve,input,ahead,value);
                        else if(loopEnabled() && plan.loopEnd>plan.loopStart){
                            const auto start=double(plan.loopStart);
                            approaching=latencySwitchIn(curve.curve,input,double(plan.loopEnd-1),value) ||
                                curve.curve.valueAt(start,0)!=value || latencySwitchIn(curve.curve,start,ahead,value);
                        }
                    }
                    setLatencyControl(curve.bus,curve.slot,curve.parameter,*state,*effect,value,approaching);
                    continue;
                }
                // During bridge pre-roll the insert has no render call to
                // consume events. Its first real block starts exactly at the
                // lead boundary, including any native warm-up frames.
                if(renderedFrames_+at<effectBypasses_->bridgeLead[curve.bus][curve.slot])continue;
                if(!effect->setAutomationParameter(curve.parameter,value) &&
                   !rejectedDuringRestart(*effect,offline_))automationError_.store(true);
            }
        };
        if(timeline && !localMixer){
            if(automationTransition_){
                applyEq(automationTransition_->plan,true);
                applyEffects(automationTransition_->plan,true,0,count);
                for(auto &restore:automationTransition_->effectRestores){
                    const auto &target=restore.binding;
                    if(!restore.pending || fromOutgoingPlan(target.latency))continue;
                    auto *state=effectAutomationParameter(target.bus,target.slot,target.parameter);
                    auto *effect=audioEffects_[target.bus][target.slot];
                    if(!offline_ && state && state->latencyControl && effect && !effectQuiesced(target.bus,target.slot) &&
                       !effect->processingSuspendedForRestart()){
                        restore.pending=!setLatencyControl(target.bus,target.slot,target.parameter,*state,*effect,
                                                          state->manual.load(std::memory_order_relaxed),false);
                    }else restoreEffectAutomationParameter(restore);
                }
            }
            applyEq(plan_,false);
            applyEffects(plan_,false,0,count);
        }
        struct PluginClock {
            double bpm,beat,increment;
            int numerator=4,denominator=4;
        };
        const auto clockAt=[&](std::uint64_t at,int size){
            const auto beat=plan_.tempo.beatAt(double(at)/sampleRate_);
            const auto bpm=plan_.tempo.bpmAt(beat);
            // Match BPM at the first and last sample of this quantum.
            const auto last=size>1?plan_.tempo.beatAt(double(at+size-1)/sampleRate_):beat;
            PluginClock clock{bpm,beat,size>1?(plan_.tempo.bpmAt(last)-bpm)/(size-1):0.};
            const auto next=std::upper_bound(plan_.meters.begin(),plan_.meters.end(),beat,
                [](double b,const auto &meter){return b<meter.at.value();});
            if(next!=plan_.meters.begin()){
                clock.numerator=std::prev(next)->numerator;
                clock.denominator=std::prev(next)->denominator;
            }
            return clock;
        };
        const auto current=clockAt(frame,mixerCut?mixerCut:count);
        const auto loopStartBeat=plan_.tempo.beatAt(double(plan_.loopStart)/sampleRate_);
        const auto loopEndBeat=plan_.tempo.beatAt(double(plan_.loopEnd)/sampleRate_);
        const bool transportPlaying=timeline && !postroll_;
        const auto transportLoopToken=loopModeToken();
        const bool transportLooping=transportLoopToken&1u;
        std::uint64_t delayedFrame=frame;
        auto delayed=current;
        const auto transport=[&](IInstrument &plugin,std::uint32_t lead=0,int start=0,int size=0){
            if(renderedFrames_+start<lead)return;
            // Feedback stays on the recording clock. Musical transport,
            // including the transition to tails, follows the input audio.
            auto at=frame+start,offsetAt=loopOffset_;
            bool playing=transportPlaying;
            if(lead){
                at=automationClock_.delayed(renderedFrames_+start,lead).frame;
                const auto folded=frame+start+loopOffset_;
                offsetAt=folded>=lead && folded-lead>=at?folded-lead-at:0;
                if(postroll_)playing=renderedFrames_+start-effectBypasses_->postrollStart<lead;
                // Only the owner updates this cache. A parallel insert
                // computes its own sub-block clock without reading it.
                if(!size && at!=delayedFrame){delayedFrame=at;delayed=clockAt(at,count);}
            }
            const auto clock=size?clockAt(at,size):(lead?delayed:current);
            plugin.setEventProjectFrame(timeline?std::int64_t(frame+start):-1);
            plugin.setTransportSamplePosition(std::int64_t(at));
            plugin.setTransportLoopOffset(offsetAt);
            plugin.setTransport(clock.bpm,clock.beat,clock.numerator,clock.denominator,playing,transportLooping,loopStartBeat,loopEndBeat);
            plugin.setTempoIncrement(clock.increment);
        };
        for (std::size_t channel=0;channel<instruments_.size();++channel){
            if(audioSourceQuiesced(channel))continue;
            audioInstruments_[channel]->setParameterTouchGuard(nativeTouchReads_[channel].load(std::memory_order_relaxed));
            if(localGrid && channel==liveProgramsChannel_)
                transport(*audioInstruments_[channel],0,0,std::min(count,32-int(frame%32)));
            else transport(*audioInstruments_[channel]);
            // CLAP feedback is emitted on this audio owner and has an exact
            // block offset. Carry unfolded capture time through its editor
            // receiver; musical transport and prepared playback stay folded.
            if(timeline && transportLooping && preparedChannels_[channel].kind=="clap")
                audioInstruments_[channel]->setEventProjectFrame(std::int64_t(frame+loopOffset_));
        }
        if(livePrograms_)livePrograms_->setTransport(current.bpm,current.beat,current.numerator,current.denominator,
            transportPlaying,transportLooping,loopStartBeat,loopEndBeat,0,std::int64_t(frame));
        for (std::size_t bus=0;bus<effects_.size();++bus)
            for (std::size_t slot=0;slot<effects_[bus].size();++slot)
                if (audioEffects_[bus][slot] && !effectQuiesced(bus,slot)){
                    if(mixerCut || (localMixer && (localSlots[bus]&(1u<<slot))))continue;
                    auto &effect=*audioEffects_[bus][slot];
                    effect.setParameterTouchGuard(effectTouchReads_[bus][slot].load(std::memory_order_relaxed));
                    transport(effect,timeline?effectBypasses_->bridgeLead[bus][slot]:0u);
                    if(timeline && transportLooping)
                        effect.setEventProjectFrame(std::int64_t(frame+loopOffset_));
                }
        const auto mixBusCount=std::max(std::size_t{1},busCount_);
        for (std::size_t bus = 0; bus < mixBusCount; ++bus)
            std::fill_n(buses[bus].data(), std::size_t(count) * 2, 0.f);
        const auto *pluginLanes=timeline && plan_.mixerLanes?&plan_.mixerLanes->plugins:nullptr;
        if(timeline)for(std::size_t curveIndex=pluginLanes?pluginLanes->first[RenderPlan::MixerLanes::sourceGroup]:0;
                        curveIndex<plan_.pluginAutomation.size();curveIndex=pluginLanes?pluginLanes->next[curveIndex]:curveIndex+1){
            const auto &curve=plan_.pluginAutomation[curveIndex];
            if(curve.isEffect() || audioSourceQuiesced(curve.channel) ||
               (!offset && (stagedAutomationSources&(std::uint32_t(1)<<curve.channel))) ||
               (programSources_ && programSources_->source(curve.channel)))continue;
            auto *plugin=audioInstruments_[curve.channel];
            if(plugin && !plugin->processingSuspendedForRestart() && (!programSources_ || !programSources_->ordinaryManualActive(curve.channel,curve.parameter)) && pluginAutomationReads_[curveIndex].load(std::memory_order_relaxed) &&
               !plugin->automationReadHeld(curve.parameter,nativeTouchReads_[curve.channel].load(std::memory_order_relaxed)) && !curve.curve.points.empty()){
                const auto value=curve.controlValueAt(controlFrame,quantumFloor);
                if(!plugin->setAutomationParameter(curve.parameter,value)){
                    if(!rejectedDuringRestart(*plugin,offline_))automationError_.store(true);
                }
                else if(programSources_)programSources_->observeManualParameter(curve.channel,curve.parameter,value);
            }
        }
        // A source owns both pieces. Stamp the second exactly as on the
        // next outer iteration and keep any valid audio preceding a restart.
        std::array<unsigned,32> slicedPrefix{};
        auto renderPair=[&](std::size_t channel,std::array<float,512> &audio){
            auto &source=*audioInstruments_[channel];
            auto part=[&](int first,int length){
                source.render(audio.data()+2*first,length);
                const bool suspended=source.processingSuspendedForRestart();
                const auto valid=!suspended || source.completedAudioBeforeRestart()?unsigned(length):
                    std::min(unsigned(length),source.restartRenderPrefix());
                // Multi-output adapters only retain their most recent call.
                // Save each bus before asking for the next slice.
                if(valid && audioRoutes_[channel].size()>1){
                    auto &outputs=effectBypasses_->pairedOutputs[channel];
                    for(std::size_t i=0;i<outputs.size();++i)
                        if(!source.copyOutputBus(i,outputs[i].data()+2*first,int(valid))){
                            std::fill_n(outputs[i].data()+2*first,2*valid,0.f);
                            if(!suspended)automationError_.store(true);
                        }
                }
                slicedPrefix[channel]=unsigned(first)+valid;
                return !suspended;
            };
            const bool active=part(0,mixerCut);
            source.setParameterTouchGuard(nativeTouchReads_[channel].load(std::memory_order_relaxed));
            transport(source,0,mixerCut,count-mixerCut);
            if(transportLooping && preparedChannels_[channel].kind=="clap")
                source.setEventProjectFrame(std::int64_t(frame+mixerCut+loopOffset_));
            if(active && !source.processingSuspendedForRestart())part(mixerCut,count-mixerCut);
            const auto used=slicedPrefix[channel];
            if(used<unsigned(count))std::fill_n(audio.data()+2*used,2*(unsigned(count)-used),0.f);
        };
        auto beginSource=[&](DirectSourceRender::Block &block,DirectSourceRender &worker,std::size_t channel){
            if(mixerCut)block.beginTask(worker,renderPair,channel,count);
            else block.begin(worker,*audioInstruments_[channel],count);
        };
        // All musical events for this segment have now been issued.
        // Keep the original channel order for summation.
        struct PendingSource { DirectSourceRender::Block block; std::size_t channel; };
        std::array<PendingSource,maxDirectWorkers> pending;
        unsigned pendingCount=0;
        // Keep short tails of a split block parallel on busy buffered
        // graphs. Very short calls and light graphs stay on the owner.
        const int minParallel=directWorkerCount_>=3 && automationLatency_>=256?16:64;
        // The standalone keyboard also feeds the full mixer. After dispatch,
        // ordinary sources and independent inserts can use the same prepared
        // workers as SONG without advancing automation or the project clock.
        const auto workers=renderSources && !sourceTransition_ && !livePrograms_ &&
            (timeline || !hasPreparedProgramSources())?directWorkerCount_:0u;
        auto lanes=count>=minParallel?workers:0u;
        // A dated event can leave only one control tick at the device boundary.
        // An exclusive compensated strip can still deliver the final PCM now.
        // Don't fan out the other short sources or alter the event split.
        const bool shortTail=workers && !lanes && count>=32 && deviceMixReady_ &&
                             output+2*(offset+count)==deviceBlockEnd_;
        const auto eligible=[&](std::size_t channel){
            return isPluginKind(preparedChannels_[channel].kind) &&
                !sourceRestartFades_[channel].incomingWarm && !sourceRestartFades_[channel].incomingFade &&
                !(outputRouteFadeMask_.load(std::memory_order_relaxed)&(1u<<channel)) &&
                (offline_ || !remoteBridgeLatency(*audioInstruments_[channel]));
        };
        const auto buffered=[&](std::size_t channel){
            const auto outputs=std::max(std::size_t(1),audioRoutes_[channel].size());
            const auto &delays=sourceDelays_[channel];
            return outputs<=delays.size() && std::all_of(delays.begin(),delays.begin()+outputs,
                [&](const LatencyDelay &delay){return delay.canReadAhead(count);});
        };
        // A shorter parallel strip may already hold the output due now,
        // behind its final insert. Borrow that history instead of adding a
        // block of source latency. Keep the new input and all FX processing
        // in this callback, after the master has consumed the old output.
        const bool monitor=monitorEnabled_.load(std::memory_order_relaxed);
        const int inputRoute=monitorRoute_.load(std::memory_order_relaxed);
        InsertRoutes routesAtStart;
        struct StripSnapshot {float gain,pan;bool muted,solo;};
        const auto readStrip=[](const auto &s){
            return StripSnapshot{s.gain.load(std::memory_order_relaxed),s.pan.load(std::memory_order_relaxed),
                                 s.muted.load(std::memory_order_relaxed),s.solo.load(std::memory_order_relaxed)};
        };
        StripSnapshot lateStrip{};
        std::size_t lateBus=0,lateChannel=instruments_.size();
        std::array<float,512> liveBus{};
        // The outer clock still stops at dated notes and score knots. Stamp
        // each inner call on the same grid as the unsplit signal path.
        auto renderOnGrid=[&](std::size_t input,std::array<float,512> &audio){
            if(!input){
                auto &instrument=*audioInstruments_[liveProgramsChannel_];
                slicedPrefix[liveProgramsChannel_]=DirectSourceRender::renderControlGrid(instrument,audio,frame,count,
                    [&](int start,int length){transport(instrument,0,start,length);});
                return;
            }
            for(int start=0;start<count;){
                const int length=std::min(count-start,32-int((frame+start)%32));
                auto *out=audio.data()+2*start;
                if(start){
                    const auto tick=clockAt(frame+start,length);
                    livePrograms_->setTransport(tick.bpm,tick.beat,tick.numerator,tick.denominator,
                        transportPlaying,transportLooping,loopStartBeat,loopEndBeat,0,std::int64_t(frame+start));
                }
                if(!livePrograms_->render(out,length) || !livePrograms_->copyOutputBus(0,out,length)){
                    std::fill_n(out,2*length,0.f);
                    realtimeMidi_->failed=true;
                }
                start+=length;
            }
        };
        DirectSourceRender::Block lateSource;
        const auto independentInsert=[&](std::size_t bus){
            if(effects_[bus].size()!=1 || effectAutomationDry[bus] || effectQuiesced(bus,0) ||
               !effectEnabled_[bus][0].load(std::memory_order_relaxed) ||
               (localSlots[bus] && effectTouchReads_[bus][0].load(std::memory_order_relaxed)) ||
               (effectControlToken_.load(std::memory_order_acquire)&effectControlSlotMask)==bus*8+1 ||
               renderedFrames_<effectBypasses_->automationDryUntil[bus][0] ||
               (timeline && renderedFrames_<effectBypasses_->bridgeLead[bus][0]))return false;
            auto *fx=audioEffects_[bus][0];
            return fx && !remoteBridgeLatency(*fx) && !fx->processingSuspendedForRestart();
        };
        // Local insert automation still renders every sub-block, using its
        // original control and transport clock. A fully queued wet block
        // cannot depend on those new values. Global/latency automation stays
        // on the ordinary path, as do live edits guarded by the editor.
        if((lanes || shortTail) && !offline_ && !auxiliaryInputs_ && effectBypasses_ && !automationLatency_ &&
           !hasParameterCurves && !outputRouteFadeMask_.load(std::memory_order_relaxed) && latency_>=unsigned(count)){
            // Snapshot routing once for this segment. Never move a summand
            // across another one or skip a second, uncompensated output.
            routesAtStart.snapshot(instruments_.size(),busCount_,channelMix_,audioRoutes_);
            for(std::size_t ch=0;ch<instruments_.size();++ch){
                const auto bus=routesAtStart.exclusive(ch);
                if(!bus)continue;
                if((monitor && inputRoute==int(bus)) || !independentInsert(bus) ||
                   !effectBypasses_->slots[bus][0].canReadAhead(count))continue;
                if((programSources_ && programSources_->source(ch)) || audioSourceQuiesced(ch) ||
                   !eligible(ch) || audioInstruments_[ch]->processingSuspendedForRestart())continue;
                lateBus=bus;
                lateChannel=ch;
                lateStrip=readStrip(channelMix_[ch]);
                if(lanes)--lanes;
                beginSource(lateSource,*directWorkers_[lanes],ch);
                break;
            }
        }
        // Only the first call is expensive. Both taps of this exclusive
        // insert are still reset padding. Join and commit its real input
        // within this callback, including when a restart was requested.
        DirectSourceRender::Block startupInput;
        if(localGrid && count>=minParallel && !offset && directWorkerCount_>=2 &&
           !lanes && !auxiliaryInputs_ && effectBypasses_ && !automationLatency_ &&
           !outputRouteFadeMask_.load(std::memory_order_relaxed) && !mixerBusObserver_ &&
           needsDirectVst3Prefill(*audioInstruments_[liveProgramsChannel_])){
            const auto ch=liveProgramsChannel_;
            routesAtStart.snapshot(instruments_.size(),busCount_,channelMix_,audioRoutes_);
            const auto bus=routesAtStart.exclusive(ch);
            if(bus && !(monitor && inputRoute==int(bus)) && independentInsert(bus) &&
               effectBypasses_->slots[bus][0].startsWithPadding(count) && !audioSourceQuiesced(ch) &&
               eligible(ch) && !audioInstruments_[ch]->processingSuspendedForRestart()){
                lateBus=bus;
                lateChannel=ch;
                lateStrip=readStrip(channelMix_[ch]);
                lateSource.beginTask(*directWorkers_[0],renderOnGrid,0,count);
                startupInput.beginTask(*directWorkers_[1],renderOnGrid,1,count);
            }
        }
        const auto dispatch=[&](std::size_t channel){
            auto &job=pending[pendingCount];
            job.channel=channel;
            beginSource(job.block,*directWorkers_[pendingCount],channel);
            ++pendingCount;
        };
        enum class SourcePass { Normal, Rendered, CommitDelay };
        const auto renderChannel=[&](std::size_t channel,SourcePass pass){
            const bool collecting=pass==SourcePass::CommitDelay;
            auto &instrument=timeline && programSources_ && programSources_->source(channel)?*programSources_->source(channel):*audioInstruments_[channel];
            if(timeline && programSources_ && programSources_->source(channel)){
                instrument.setEventProjectFrame(std::int64_t(frame));
                programSources_->setAdditionalOutputRoutes(channel,audioAdditionalOutputPorts_[channel]);
                programSources_->setPreviewDamperHeld(channel,(damperHeldPreviews&(std::uint32_t(1)<<channel))!=0);
            }
            auto old=sourceTransition_?std::find_if(sourceTransition_->sources.begin(),sourceTransition_->sources.end(),[&](const auto &s){return s.channel==channel;}):std::vector<PlanUpdate::Source>::iterator{};
            const bool changing=sourceTransition_ && old!=sourceTransition_->sources.end() && old->previous;
            const bool ordinary=&instrument==audioInstruments_[channel];
            const bool quiesced=ordinary && audioSourceQuiesced(channel);
            const bool restarting=pass==SourcePass::Normal && (quiesced || (ordinary && instrument.processingSuspendedForRestart()));
            if(!restarting)renderingTracks_|=std::uint32_t(1)<<channel;
            auto &channelPeak=callbackChannelPeaks_[channel];
            const auto addToBus=[&](float *destination,int sample,float left,float right){
                destination[2*sample]+=left;
                destination[2*sample+1]+=right;
                channelPeak=std::max(channelPeak,std::max(std::abs(left),std::abs(right)));
            };
            const auto &strip=channelMix_[channel];
            const auto levels=channel==lateChannel?lateStrip:readStrip(strip);
            const auto stripGain=levels.gain;
            const auto stripPan=levels.pan;
            const auto channelBit=std::uint32_t(1)<<channel;
            const bool varyingGate=(varyingRows&channelBit)!=0;
            const bool rowMuted=!varyingGate && (rowGates&channelBit)!=0;
            const bool stripMuted=rowMuted || channelMutedByMix(levels.muted,levels.solo,channelSolo);
            const auto fixedGains=stereoGain(stripMuted?0.f:stripGain,stripPan);
            const auto channelRoute=lateBus?routesAtStart.channel[channel]:strip.route.load(std::memory_order_relaxed);
            const auto &curves=plan_.automation[channel];
            const auto hasCurve=[](const auto &set) {
                return std::ranges::any_of(set,[](const auto &curve){return !curve.points.empty();});
            };
            const bool hasAutomation=timeline && (hasCurve(curves) ||
                (outgoingTempo && hasCurve(outgoingTempo->automation[channel])));
            const bool automated=hasAutomation || varyingGate;
            const bool hasNotePan=hasAutomation && (!curves[4].points.empty() ||
                (outgoingTempo && !outgoingTempo->automation[channel][4].points.empty()));
            const bool nativePan=hasNotePan && instrument.supportsNotePan();
            GainCursor channelDb;
            AutomationCursor channelPan, softPedal, channelVolume, notePan;
            const auto gainAt=[&](int i){
                if(varyingGate && (rowGatesAt[i]&channelBit))return std::pair{0.f,0.f};
                if(!hasAutomation)return fixedGains;
                const auto rendered=renderedFrames_+unsigned(i);
                const auto musicalFrame=delayedScoreClock && automationLatency_?
                    double(automationClock_.delayed(rendered,automationLatency_).frame):
                    std::max(0.,double(frame+i)-automationLatency_);
                const auto &score=outgoingTempo && rendered-automationTransitionStart_<automationLatency_?
                    *outgoingTempo:plan_;
                const auto &audioCurves=score.automation[channel];
                const auto gain=audioCurves[0].points.empty()?stripGain:
                    channelDb.read(audioCurves[0],musicalFrame);
                const auto pan=audioCurves[1].points.empty()?stripPan:float(channelPan.read(audioCurves[1],musicalFrame,0));
                const auto soft=float(softPedal.read(audioCurves[2],musicalFrame,1.));
                const auto volume=float(channelVolume.read(audioCurves[3],musicalFrame,1.));
                auto gains=stereoGain(stripMuted?0.f:gain*soft*volume,pan>1?stripPan:pan);
                if(hasNotePan && (!nativePan || (score.sharedNotePanMask&(1u<<channel)))){
                    const auto balance=stereoGain(1.f,float(notePan.read(audioCurves[4],musicalFrame,0.)));
                    gains.first*=balance.first;
                    gains.second*=balance.second;
                }
                return gains;
            };
            const auto destinationFor=[channelRoute](int route){return route==followChannelMixer?channelRoute:route;};
            const auto audible=[&](int target){return target>=0 && std::size_t(target)<busCount_ && !(target==0 && busSolo);};
            const auto mixSteady=[&](int route,float instrumentGain){
                auto &destination=buses[route];
                const float left=fixedGains.first*instrumentGain,right=fixedGains.second*instrumentGain;
                for(int i=0;i<count;++i)
                    addToBus(destination.data(),i,previousSource[2*i]*left,previousSource[2*i+1]*right);
            };
            if(pendingCount<lanes && pass==SourcePass::Normal && ordinary && !restarting &&
               eligible(channel) && buffered(channel)){
                // The entire current output is already in the delay rings.
                // Only commit the newly rendered input after the inserts.
                const auto &routes=audioRoutes_[channel];
                const auto outputs=std::max(std::size_t(1),routes.size());
                const auto &delays=sourceDelays_[channel];
                dispatch(channel);
                for(std::size_t output=0;output<outputs;++output){
                    const int route=destinationFor(routes.empty()?followChannelMixer:routes[output]);
                    if(!audible(route))continue;
                    delays[output].readAhead(previousSource.data(),count);
                    const auto gain=float(Note::velocityPlaybackGain);
                    if(!automated)mixSteady(route,gain);
                    else for(int i=0;i<count;++i){
                        auto [left,right]=gainAt(i);
                        addToBus(buses[route].data(),i,previousSource[2*i]*(left*gain),previousSource[2*i+1]*(right*gain));
                    }
                }
                return;
            }
            const bool live=livePrograms_ && channel==liveProgramsChannel_;
            const auto renderLive=[&]{
                if(localGrid){
                    if(pass==SourcePass::Normal)renderOnGrid(1,liveBus);
                }else if(!livePrograms_->render(liveBus.data(),count))realtimeMidi_->failed=true;
            };
            // The monitor has its own receiver bank. Neither first block can
            // be discarded for warmup. Overlap just those two cold renders
            // on a prepared worker. No other sources are dispatched for live input.
            const bool coldPair=live && ordinary && !restarting && !sourceTransition_ &&
                !offline_ && !lanes && directWorkerCount_ && pass==SourcePass::Normal &&
                sourceWorkerExecutable_.empty() && ((coldMonitor==&instrument && offset<256) ||
                                                     needsDirectVst3Prefill(instrument));
            const bool carryAudition=changing && old->tempoAuditionCarry && ordinary && !restarting;
            std::array<float,512> carriedAudition;
            const auto addCarriedAudition=[&]{
                for(int i=0;i<count*2;++i)scratch[i]+=carriedAudition[i];
            };
            if(carryAudition){
                static_cast<SamplerInstrument &>(instrument).renderTempoBuses(
                    scratch.data(),carriedAudition.data(),count,tempoAudition_[channel]->scope());
                addCarriedAudition();
            }else if(coldPair){
                coldMonitor=&instrument;
                assert(!lanes && !pendingCount);
                DirectSourceRender::Block first;
                if(localGrid)first.beginTask(*directWorkers_[0],renderOnGrid,0,count);
                else first.begin(*directWorkers_[0],instrument,count);
                renderLive();
                first.collect(scratch.data());
            }else if(!restarting && pass==SourcePass::Normal){
                if(live && localGrid)renderOnGrid(0,scratch);
                else if(mixerCut)renderPair(channel,scratch);
                else instrument.render(scratch.data(),count);
            }
            const bool suspended=restarting || (ordinary && instrument.processingSuspendedForRestart());
            if(timeline && !offline_ && audioQuiescedSource_!=int(channel)){
                if(ordinary && suspended)suspendedOrdinarySources_|=std::uint32_t(1)<<channel;
                else if(!ordinary && audioInstruments_[channel]->processingSuspendedForRestart())
                    suspendedOriginSources_|=std::uint32_t(1)<<channel;
            }
            auto &restartFade=sourceRestartFades_[channel];
            const OrdinaryVst3RestartOpening *shadowPcm=nullptr;
            auto *shadow=directVst3Shadows_[channel].get();
            const auto shadowFrame=frame+loopOffset_;
            auto shadowSampleFrame=shadowFrame;
            const bool shadowFromOutgoing=changing && old->previousQuiesced &&
                sourceTransition_->preserveDirectShadows && !old->previousFailed &&
                old->routes==audioRoutes_[channel] && (!sourceTransition_->primedSourceRestart ||
                    (shadow && shadow->rebindAllowed && old->directShadowBinding));
            unsigned verifiedPrefix=0;
            if(shadow && shadow->valid){
                const auto &pcm=*shadow->opening;
                const auto *owner=shadowFromOutgoing?old->previous:&instrument;
                const auto state=directVst3ShadowState(*owner);
                const auto bit=std::uint32_t(1)<<channel;
                const auto &routes=shadowFromOutgoing?old->routes:audioRoutes_[channel];
                const auto &additional=shadowFromOutgoing?old->previousAdditionalOutputs:audioAdditionalOutputPorts_[channel];
                const bool samePlayback=timeline && ordinary && (!changing || shadowFromOutgoing) && !postroll_ &&
                    !callbackInput_ && !livePrograms_ && shadow->origin==owner &&
                    shadow->loopToken==transportLoopToken &&
                    shadow->planRevision==playbackPlanRevision_ && shadow->generation==playbackGeneration() &&
                    shadow->readRevision==sourceReadRevisions_[channel].load(std::memory_order_acquire) &&
                    !((sourcePreviewControlMask_.load(std::memory_order_acquire) |
                       untrackedAuditionMask_.load(std::memory_order_acquire))&bit) &&
                    additional.empty() && routes.size()<=pcm.buses();
                const bool needCover=shadowFromOutgoing || suspended;
                const auto mapped=shadow->sampleFrame(shadowFrame);
                shadow->valid=samePlayback && state && state->editRevision==shadow->editRevision &&
                    shadow->through==shadowFrame && mapped && pcm.covers(*mapped,unsigned(count)) &&
                    (!needCover || state->latencyRestart);
                if(shadow->valid){
                    shadowSampleFrame=*mapped;
                    verifiedPrefix=!needCover?unsigned(count):shadowFromOutgoing || restarting?0u:
                        instrument.completedAudioBeforeRestart()?unsigned(count):
                        std::min(unsigned(count),instrument.restartRenderPrefix());
                    // A reused receiver can still contain its old native delay.
                    // Matching begins once the new pass has replaced that history.
                    const auto skip=shadowFrame<shadow->verifyFrom?
                        unsigned(std::min<std::uint64_t>(verifiedPrefix,shadow->verifyFrom-shadowFrame)):0u;
                    std::array<bool,256> audibleFrames{};
                    std::array<float,512> expected;
                    for(unsigned port=0;port<pcm.buses() && skip<verifiedPrefix && shadow->valid;++port){
                        if(!instrument.copyOutputBus(port,previousSource.data(),int(verifiedPrefix))){
                            shadow->valid=false;
                            break;
                        }
                        pcm.copy(port+1,shadowSampleFrame+skip,expected.data()+2*skip,verifiedPrefix-skip);
                        for(unsigned i=2*skip;i<2*verifiedPrefix;++i){
                            const auto actual=previousSource[i];
                            if(!std::isfinite(actual) || !std::isfinite(expected[i]) ||
                               std::abs(actual-expected[i])>1e-6f){
                                shadow->valid=false;
                                break;
                            }
                            audibleFrames[i/2]|=std::abs(actual)>1e-5f;
                        }
                    }
                    for(unsigned i=skip;i<verifiedPrefix && shadow->valid;++i)
                        shadow->matchedAudibleFrames=audibleFrames[i]?
                            std::min(256u,shadow->matchedAudibleFrames+1):0u;
                    if(shadow->valid && needCover){
                        if(shadow->matchedAudibleFrames<256)shadow->valid=false;
                        else if(verifiedPrefix<unsigned(count) &&
                                (!shadowFromOutgoing || !sourceTransition_->primedSourceRestart))shadowPcm=&pcm;
                    }
                    if(shadow->valid)shadow->through=shadowFrame+unsigned(count);
                }
                if(!shadow->valid)shadow->invalidate();
            }
            if(live && !coldPair)renderLive();
            const auto readAudition=[&](std::size_t port){
                if(!localGrid && !livePrograms_->copyOutputBus(port,liveBus.data(),count)){
                    std::fill_n(liveBus.data(),count*2,0.f);
                    realtimeMidi_->failed=true;
                }
                if(historyGrowth)if(auto *mirror=historyGrowth->audition[port])mirror->remember(liveBus.data(),count);
                liveProgramDelays_[port].process(liveBus.data(),count);
            };
            if(changing && (instrument.takeProcessingError() || (old->native && old->native->phase.load(std::memory_order_acquire)!=PreparedPluginSource::Phase::Ready)))sourceProcessingError_.store(true,std::memory_order_release);
            auto mixSource=[&](IInstrument &source,const auto &routes,auto &delays,const float *aggregate,bool previous,bool failed){
                // Sampler note gain is applied per voice so waveform clips
                // sharing the same source keep their own playback level.
                const float instrumentGain=dynamic_cast<const SamplerInstrument *>(&source)?1.f:float(Note::velocityPlaybackGain);
                const bool outgoingRestart=previous && old->previousQuiesced;
                const bool fadeOut=outgoingRestart || (!previous && !changing && suspended);
                const bool remember=!previous && !fadeOut && !suspended &&
                    (!changing || !old->previousQuiesced);
                std::array<float,512> queued{};
                // Control capture only accesses the settled worker RPC. The
                // callback still owns the queued audio and its delay line.
                const bool ownsBridge=fadeOut && (!previous || outgoingRestart);
                auto &remainingDrain=outgoingRestart?old->previousRestartDrain:sourceRestartDrainRemaining_[channel];
                const auto drainLimit=(quiesced || outgoingRestart)?
                    std::min(unsigned(count),remainingDrain):unsigned(count);
                // The callback that raised the restart can still own valid PCM.
                // Consume that interval before attempting to drain the bridge.
                const bool renderedBeforeSuspend=fadeOut && !previous && !restarting;
                const bool sliced=mixerCut || (localGrid && live);
                const auto drained=renderedBeforeSuspend ?
                    (sliced?slicedPrefix[channel]:source.completedAudioBeforeRestart()?unsigned(count):
                         std::min(unsigned(count),source.restartRenderPrefix())):
                    ownsBridge && !restartFade.suspended && drainLimit ? source.takeRestartAudio(queued.data(),drainLimit) : 0u;
                const bool usingShadow=shadowPcm && fadeOut && previous==shadowFromOutgoing &&
                    drained==verifiedPrefix;
                if(fadeOut && drained<unsigned(count) && !restartFade.suspended && !usingShadow){
                    restartFade.remaining=64;
                    restartFade.suspended=true;
                }
                if(remember)restartFade.suspended=false;
                const auto fadeOutFrames=fadeOut && !usingShadow?
                    std::min(restartFade.remaining,unsigned(count)-drained):0u;
                const bool fadeIn=!previous && !changing && (restartFade.incomingWarm || restartFade.incomingFade);
                if(outgoingRestart && (usingShadow || drained || fadeOutFrames || !sourceFadeCursor_)){
                    // Track both the last valid old frame and its PDC tap, so
                    // freeing the old binding cannot cut off queued output.
                    for(std::size_t output=0;output<std::max(std::size_t(1),routes.size());++output)
                        old->previousRestartPadding=std::max(old->previousRestartPadding,
                            usingShadow?unsigned(count)+std::max(1u,delays[output].delayFrames()):
                                drained+fadeOutFrames+delays[output].delayFrames());
                }
                const auto additionalPrefix=!previous && !fadeOut && !failed &&
                    !audioAdditionalOutputPorts_[channel].empty()?source.additionalOutputRestartPrefix(count):std::nullopt;
                const bool mixedAdditional=additionalPrefix && source.hasMixedAdditionalRestartOutput();
                if(!previous){
                    if(!additionalPrefix || *additionalPrefix==unsigned(count)){
                        restartFade.additionalGap=false;
                        restartFade.additionalRemaining=0;
                    }else if(*additionalPrefix<unsigned(count) && !restartFade.additionalGap){
                        restartFade.additionalGap=true;
                        restartFade.additionalRemaining=64;
                    }
                }
                for(std::size_t output=0;output<std::max(std::size_t(1),routes.size());++output){
                    const auto &additional=audioAdditionalOutputPorts_[channel];
                    const auto additionalStart=routes.size()-(previous?0:additional.size());
                    const bool extra=!previous && output>=additionalStart && !additional.empty();
                    if(!fadeOut){
                        if(failed)std::fill_n(previousSource.data(),count*2,0.f);
                        else if(extra)source.copyAdditionalVst3Output(additional[output-additionalStart],previousSource.data(),count);
                        else if(routes.size()<=1)std::copy_n(aggregate,count*2,previousSource.data());
                        else if(mixerCut)std::copy_n(effectBypasses_->pairedOutputs[channel][output].data(),count*2,previousSource.data());
                        else if(!source.copyOutputBus(output,previousSource.data(),count)){
                            std::fill_n(previousSource.data(),count*2,0.f);
                            if(previous)previousSourceError_.store(true,std::memory_order_release);else if(changing)sourceProcessingError_.store(true,std::memory_order_release);else automationError_.store(true);
                        }
                    }
                    if(fadeOut){
                        // A suspended plugin cannot render a release. Taper its
                        // last audible sample over a short, bounded interval.
                        auto &last=restartFade.last[output];
                        if(drained){
                            if(routes.size()<=1)std::copy_n(renderedBeforeSuspend?aggregate:queued.data(),2*drained,previousSource.data());
                            else if(mixerCut)std::copy_n(effectBypasses_->pairedOutputs[channel][output].data(),2*drained,previousSource.data());
                            else if(!source.copyOutputBus(output,previousSource.data(),int(drained)))
                                std::fill_n(previousSource.data(),2*drained,0.f);
                            last={previousSource[2*drained-2],previousSource[2*drained-1]};
                        }
                        if(usingShadow){
                            const auto plane=routes.size()<=1?0u:unsigned(output+1);
                            shadowPcm->copy(plane,shadowSampleFrame+drained,previousSource.data()+2*drained,
                                            unsigned(count)-drained);
                            last={previousSource[2*count-2],previousSource[2*count-1]};
                        }else{
                            for(unsigned i=0;i<fadeOutFrames;++i){
                                const float gain=float(restartFade.remaining-i-1)/64.f;
                                const auto index=2*(drained+i);
                                previousSource[index]=last[0]*gain;
                                previousSource[index+1]=last[1]*gain;
                            }
                            // Keep the old sign of zero for each stereo channel.
                            const float leftZero=last[0]*0.f,rightZero=last[1]*0.f;
                            for(unsigned i=drained+fadeOutFrames;i<unsigned(count);++i){
                                previousSource[2*i]=leftZero;
                                previousSource[2*i+1]=rightZero;
                            }
                        }
                    }else if(extra && additionalPrefix && !mixedAdditional){
                        auto &last=restartFade.last[output];
                        if(*additionalPrefix)last={previousSource[2*(*additionalPrefix)-2],previousSource[2*(*additionalPrefix)-1]};
                        const auto fade=std::min(restartFade.additionalRemaining,unsigned(count)-*additionalPrefix);
                        for(unsigned i=0;i<fade;++i){
                            const float gain=float(restartFade.additionalRemaining-i-1)/64.f;
                            const auto at=2*(*additionalPrefix+i);
                            previousSource[at]=last[0]*gain;
                            previousSource[at+1]=last[1]*gain;
                        }
                        // A full valid prefix can be followed by a gap in the
                        // next block. Retain its last sample for that taper.
                        if(*additionalPrefix<unsigned(count) && fade==restartFade.additionalRemaining)last={};
                    }else if(remember){
                        restartFade.last[output]={previousSource[2*count-2],previousSource[2*count-1]};
                    }
                    // Match the graph latency independently of the arrangement
                    // receiver. Its restart fade must not attenuate audition.
                    if(historyGrowth && !previous)
                        if(auto *mirror=historyGrowth->sources[channel][output])mirror->remember(previousSource.data(),count);
                    if(collecting){
                        // The old tap was already mixed. Preserve this receiver's
                        // fresh output, including its normal restart envelope.
                        delays[output].remember(previousSource.data(),count);
                        continue;
                    }
                    delays[output].process(previousSource.data(),count);
                    if(!ordinary && !previous && !extra && !failed){
                        const auto preview=programSources_->compensatedOriginPreview(channel,output,count);
                        for(std::size_t n=0;n<preview.size();++n)previousSource[n]+=preview[n];
                    }
                    const auto &order=liveProgramRouting_.outputOrder;
                    const auto auditionPort=output<order.size()?order[output]:missingPluginPort;
                    const bool auditionOutput=live && !previous && !extra && auditionPort<liveProgramDelays_.size();
                    const bool separateAudition=auditionOutput && (changing || fadeIn);
                    if(auditionOutput){
                        readAudition(auditionPort);
                        if(!separateAudition)
                            for(int n=0;n<count*2;++n)previousSource[n]+=liveBus[n];
                    }
                    const int configured=routes.empty()?followChannelMixer:routes[output];
                    const int route=destinationFor(configured);
                    auto &routeFade=outputRouteFades_[channel][output];
                    const bool fading=!previous && !changing && routeFade.remaining;
                    const bool routeAudible=audible(route);
                    if(!fading && !routeAudible)continue;
                    if(!automated && !changing && !fading && !fadeIn){
                        mixSteady(route,instrumentGain);
                        continue;
                    }
                    const int oldRoute=destinationFor(routeFade.previous);
                    const bool oldRouteAudible=fading && audible(oldRoute);
                    for(int i=0;i<count;++i){
                        auto [left,right]=gainAt(i);
                        left*=instrumentGain;
                        right*=instrumentGain;
                        const float liveLeft=separateAudition?liveBus[2*i]*left:0.f;
                        const float liveRight=separateAudition?liveBus[2*i+1]*right:0.f;
                        if(changing && (sourceTransition_->primedSourceRestart || usingShadow || !(previous && old->previousQuiesced))){
                            const auto at=sourceFadeCursor_+unsigned(i)+1;
                            const auto warm=sourceTransition_->primedSourceRestart?0u:sourceTransition_->sourceWarmFrames;
                            // Blend a primed source only with valid old PCM.
                            // A synthetic old taper would attenuate the aligned new signal.
                            const auto fade=sourceTransition_->primedSourceRestart?old->primedFadeFrames:
                                old->previousQuiesced?restartSourceFadeFrames:256u;
                            const auto blend=at<=warm?0.f:(!sourceHadAudio_ || !fade)?1.f:
                                std::min(1.f,float(at-warm)/float(fade));
                            const auto weight=previous?1-blend:blend;left*=weight;right*=weight;
                        }else if(fadeIn){
                            const auto at=unsigned(i)+1;
                            const auto gain=at<=restartFade.incomingWarm?0.f:!restartFade.incomingFade?1.f:
                                std::min(1.f,float(at-restartFade.incomingWarm+restartSourceFadeFrames-restartFade.incomingFade)
                                    /float(restartSourceFadeFrames));
                            left*=gain;right*=gain;
                        }
                        float l=previousSource[2*i]*left,r=previousSource[2*i+1]*right;
                        if(separateAudition){l+=liveLeft;r+=liveRight;}
                        if(fading && routeFade.remaining){
                            const float blend=routeFade.waitRemaining?0.f:float(65-routeFade.remaining)/64.f;
                            if(oldRouteAudible)addToBus(buses[oldRoute].data(),i,l*(1-blend),r*(1-blend));
                            if(routeAudible)addToBus(buses[route].data(),i,l*blend,r*blend);
                            if(routeFade.waitRemaining)--routeFade.waitRemaining;
                            else --routeFade.remaining;
                        }else if(routeAudible)addToBus(buses[route].data(),i,l,r);
                    }
                }
                if(usingShadow)directVst3ShadowFrames_[channel].fetch_add(unsigned(count)-drained,std::memory_order_relaxed);
                if(additionalPrefix)restartFade.additionalRemaining-=
                    std::min(restartFade.additionalRemaining,unsigned(count)-*additionalPrefix);
                if(fadeOut)restartFade.remaining-=fadeOutFrames;
                if(fadeIn){
                    const auto warm=std::min(restartFade.incomingWarm,unsigned(count));
                    restartFade.incomingWarm-=warm;
                    restartFade.incomingFade-=std::min(restartFade.incomingFade,unsigned(count)-warm);
                }
                if(outgoingRestart)old->previousRestartPadding-=std::min(old->previousRestartPadding,unsigned(count));
                if(outgoingRestart || (quiesced && !previous)){
                    remainingDrain-=std::min(remainingDrain,unsigned(count));
                    if(restartFade.suspended)remainingDrain=0;
                }
            };
            mixSource(instrument,audioRoutes_[channel],sourceDelays_[channel],scratch.data(),false,suspended);
            if(live)for(auto ports=liveProgramRouting_.auditionOnlyOutputs;ports;ports&=ports-1){
                const auto port=std::countr_zero(ports);
                readAudition(port); // Keep its PDC history current even when unassigned.
                const auto route=destinationFor(liveProgramRouting_.auditionRoutes[port]);
                if(!audible(route))continue;
                auto &destination=buses[route];
                for(int i=0;i<count;++i){
                    const auto [left,right]=gainAt(i);
                    const float instrumentGain=float(Note::velocityPlaybackGain);
                    addToBus(destination.data(),i,liveBus[2*i]*left*instrumentGain,liveBus[2*i+1]*right*instrumentGain);
                }
            }
            if(changing && sourceHadAudio_ && old->previousQuiesced)
                mixSource(*old->previous,old->routes,*old->delays,nullptr,true,true);
            else if(changing && sourceHadAudio_){
                auto &previous=*old->previous;transport(previous);previous.setParameterTouchGuard(nativeTouchReads_[channel].load(std::memory_order_relaxed));
                if(timeline)applyPreviousSourceAutomation(*old,controlFrame,quantumFloor);
                if(!old->previousFailed){
                    previous.render(scratch.data(),count);
                    if(carryAudition)addCarriedAudition();
                }
                if(previous.takeProcessingError()){old->previousFailed=true;previousSourceError_.store(true,std::memory_order_release);}
                mixSource(previous,old->routes,*old->delays,scratch.data(),true,old->previousFailed);
            }
            // Keep the look-behind needed by any later latency increase.
            // Both mixes have finished reading before we release this interval.
            if(shadow && shadow->valid && shadow->through>=shadow->historyFrames)
                shadow->opening->consumeThrough(shadow->through-shadow->historyFrames);
        };
        if(renderSources && lanes){
            // For short/zero delays we must join before reading the current
            // output. Launch later channels first, leaving the first one to
            // overlap them on this thread without adding latency.
            bool inlineSource=false;
            for(std::size_t ch=0;ch<instruments_.size() && pendingCount<lanes;++ch){
                if(ch==lateChannel)continue;
                if((programSources_ && programSources_->source(ch)) || audioSourceQuiesced(ch) ||
                   !eligible(ch) || buffered(ch) || audioInstruments_[ch]->processingSuspendedForRestart())continue;
                if(!inlineSource){inlineSource=true;continue;}
                dispatch(ch);
            }
        }
        const auto immediate=pendingCount;
        if(renderSources){
            unsigned next=0;
            for(std::size_t channel=0;channel<instruments_.size();++channel){
                if(channel==lateChannel)continue;
                if(next<immediate && pending[next].channel==channel){
                    pending[next++].block.collect(scratch.data());
                    renderChannel(channel,SourcePass::Rendered);
                }else renderChannel(channel,SourcePass::Normal);
            }
        }
        if(auto mask=outputRouteFadeMask_.load(std::memory_order_relaxed)){
            for(std::size_t channel=0;channel<instruments_.size();++channel)if(mask&(std::uint32_t(1)<<channel)){
                const auto &fades=outputRouteFades_[channel];
                if(std::none_of(fades.begin(),fades.end(),[](const auto &fade){return fade.remaining!=0;}))mask&=~(std::uint32_t(1)<<channel);
            }
            outputRouteFadeMask_.store(mask,std::memory_order_release);
        }
#ifdef CW_TEMPO_STAGE_TRACE
        tempoTrace::StageScope busMixTimer(tempoTrace::Stage::BusMix);
#endif
        // Always advance the input compensation line, including disabled monitoring.
        const float inputGain=monitorGain_.load(std::memory_order_relaxed);
        for(int i=0;i<count;++i){
            const auto index=std::size_t(callbackInputCursor_+offset+i)*callbackInputChannels_;
            float l=callbackInput_?callbackInput_[index]:0.f;
            float r=callbackInput_?callbackInput_[index+(callbackInputChannels_==2?1:0)]:0.f;
            scratch[2*i]=monitor && std::isfinite(l)?l*inputGain:0.f;
            scratch[2*i+1]=monitor && std::isfinite(r)?r*inputGain:0.f;
        }
        if(historyGrowth && historyGrowth->input)historyGrowth->input->remember(scratch.data(),count);
        inputDelay_.process(scratch.data(),count);
        if(monitor && inputRoute>=0 && std::size_t(inputRoute)<busCount_ && !(inputRoute==0 && busSolo))
            for(int i=0;i<count*2;++i)buses[inputRoute][i]+=scratch[i];
        if(auxiliaryInputs_){
            auto &aux=*auxiliaryInputs_;
            for(std::size_t bus=1;bus<busCount_;++bus){
                auto &tap=aux.taps[bus];
                if(busMix_[bus].muted.load(std::memory_order_relaxed) || (busSolo && !busMix_[bus].solo.load(std::memory_order_relaxed)))std::fill_n(tap.begin(),count*2,0.f);
                else std::copy_n(buses[bus].begin(),count*2,tap.begin());
                auto write=aux.writeFrame;
                for(int i=0;i<count;++i){aux.history[bus][2*write]=tap[2*i];aux.history[bus][2*write+1]=tap[2*i+1];if(++write==aux.historyFrames)write=0;}
            }
            aux.writeFrame=(aux.writeFrame+std::size_t(count))%aux.historyFrames;
            aux.historyWindow.advance(std::uint32_t(count));
        }
        std::size_t monitorInsert=0;
        std::array<float,512> monitorInput;
        auto renderEffectPart=[&](std::size_t bus,std::size_t slot,std::array<float,512> &wet,int start,int length){
            auto *audio=(monitorInsert && bus==monitorInsert?monitorInput:buses[bus]).data()+2*start;
            auto *fx=audioEffects_[bus][slot];if(!fx)return;
            if(timeline && renderedFrames_+start<effectBypasses_->bridgeLead[bus][slot]){
                std::fill_n(audio,length*2,0.f);
                return;
            }
            std::array<float,512> dry;std::copy_n(audio,length*2,dry.begin());
            auto &bypass=effectBypasses_->slots[bus][slot];
            const bool suspended=effectQuiesced(bus,slot) || fx->processingSuspendedForRestart();
            if(!suspended)fx->setAudioInput(audio);
            bool valid=true;
            if(auxiliaryInputs_)for(auto &route:auxiliaryInputs_->routes[bus][slot]){
                const auto &aux=*auxiliaryInputs_;
                // Input taps have advanced by the entire enclosing block.
                // Read this slice at the same offset as the main input.
                const auto first=aux.writeFrame+aux.historyFrames-std::size_t(count-start);
                auto read=(first-route.delay.delayFrames())%aux.historyFrames;
                auto oldRead=route.delay.transitioning()?(first-route.delay.previousFrames())%aux.historyFrames:read;
                const float *next=route.source?aux.history[route.source].data():nullptr;
                const float *prior=route.previousSource?aux.history[route.previousSource].data():nullptr;
                for(int frame=0;frame<length;++frame){
                    const float blend=route.waitRemaining?0.f:route.fadeRemaining?float(65-route.fadeRemaining)/64.f:1.f;
                    for(unsigned side=0;side<2;++side){const auto at=2*read+side;
                        auto sample=[&](const float *source){if(!source)return 0.f;const float value=source[at];return route.delay.transitioning()?source[2*oldRead+side]+(value-source[2*oldRead+side])*route.delay.mix():value;};
                        route.audio[2*frame+side]=blend>=1.f?sample(next):blend<=0.f?sample(prior):sample(prior)*(1-blend)+sample(next)*blend;
                    }
                    route.delay.advance();
                    if(route.waitRemaining)--route.waitRemaining;
                    else if(route.fadeRemaining && !--route.fadeRemaining){
                        if(auxiliaryRouteFadeCount_)--auxiliaryRouteFadeCount_;
                        if(!auxiliaryRouteFadeCount_)auxiliaryRouteFading_.store(false,std::memory_order_release);
                    }
                    if(++read==aux.historyFrames)read=0;
                    if(++oldRead==aux.historyFrames)oldRead=0;
                }
                if(!suspended && !fx->setAudioInputBus(route.input,route.audio.data()))valid=false;
            }
            const auto control=effectControlToken_.load(std::memory_order_acquire);
            const bool controlDry=(control&effectControlSlotMask)==bus*8+slot+1;
            const bool automationDry=(effectAutomationDry[bus]&(1u<<slot)) ||
                renderedFrames_+start<effectBypasses_->automationDryUntil[bus][slot];
            // The delayed strip was read at unity above. A simultaneous
            // bypass request starts its fade on the following segment.
            const bool enabled=(bus && (bus==lateBus || bus==monitorInsert)) ||
                (!controlDry && !automationDry && effectEnabled_[bus][slot].load(std::memory_order_relaxed));
            auto acknowledgeDry=[&]{
                if(controlDry && bypass.fullyDry() && effectControlDry_.load(std::memory_order_relaxed)!=control)
                    effectControlDry_.store(control,std::memory_order_release);
            };
            if(suspended){
                const bool ownsBridge=!sourceWorkerExecutable_.empty() && !bypass.restartBridgeExhausted();
                const auto prefix=ownsBridge?fx->takeRestartAudio(audio,unsigned(length)):0u;
                // A restart can be acknowledged during the very first
                // resumed block. The rest of that reply is still wet PCM.
                if(prefix)bypass.renderedWet(audio,prefix);
                bypass.renderRestart(dry.data(),audio,length,prefix,enabled);
                acknowledgeDry();
                return;
            }
            if(!valid){
                auxiliaryInputError_.store(true,std::memory_order_release);
                std::fill_n(wet.begin(),length*2,0.f);
            }else{
                fx->render(wet.data(),length);
                bypass.renderedWet(wet.data(),unsigned(length));
            }
            if(fx->processingSuspendedForRestart()){
                const auto prefix=valid?std::min(unsigned(length),fx->restartRenderPrefix()):0u;
                const auto completed=valid && fx->completedAudioBeforeRestart();
                bypass.renderRestart(dry.data(),wet.data(),length,completed?unsigned(length):prefix,enabled);
            }else bypass.process(dry.data(),wet.data(),length,enabled);
            std::copy_n(wet.begin(),length*2,audio);
            acknowledgeDry();
        };
        auto renderEffectSlices=[&](std::size_t bus,std::size_t slot,std::array<float,512> &wet,int start,int end){
            const bool automated=(localSlots[bus]&(1u<<slot))!=0;
            while(start<end){
                // A plain insert receives the two original calls at the knot.
                // Only a slot with its own lanes also needs the control grid.
                int length=(start<mixerCut?std::min(mixerCut,end):end)-start;
                if(automated){
                    length=std::min(length,32-int((frame+start)%32));
                    // PDC can put each slot on a different side of a loop.
                    applyEffects(plan_,false,start,length,bus,slot);
                }
                if(auto *fx=audioEffects_[bus][slot];fx && !effectQuiesced(bus,slot)){
                    fx->setParameterTouchGuard(effectTouchReads_[bus][slot].load(std::memory_order_relaxed));
                    transport(*fx,effectBypasses_->bridgeLead[bus][slot],start,length);
                    if(transportLooping)fx->setEventProjectFrame(std::int64_t(frame+start+loopOffset_));
                }
                renderEffectPart(bus,slot,wet,start,length);
                start+=length;
            }
        };
        const auto renderEq=[&](std::size_t bus){
            auto &processor=busEffects_[bus];
            auto *audio=buses[bus].data();
            if(!(localEqBuses&(std::uint64_t{1}<<bus))){
                if(mixerCut)processor.eq(audio,mixerCut);
                processor.eq(audio+2*mixerCut,count-mixerCut);
                return;
            }
            // Match LatencyLayout::eqInputs on the render owner. Only shifted
            // ticks or a delayed score discontinuity can further split this
            // local grid. Keep polling bypass at every original boundary.
            const auto latency=bus?automationLatency_+parallelInsertLatency_:
                latency_.load(std::memory_order_relaxed)-masterLimiterLatency_;
            const bool shifted=latency && (delayedScoreClock || latency%32);
            for(int at=0;at<count;){
                int block=std::min(count-at,32-int((frame+at)%32));
                if(at<mixerCut)block=std::min(block,mixerCut-at);
                if(at)processor.clearEqAutomation();
                const bool enabled=processor.beginEq();
                if(enabled || shifted)applyEqBands(plan_,false,at,block,bus);
                if(enabled)processor.processEnabledEq(audio+at*2,block);
                at+=block;
            }
        };
        const auto tap = mixerTap_.source();
        const auto captureMixerTap = [&](MixerTapPoint point, std::size_t bus, int first, int length) {
            if (tap.bus == bus && tap.point == point) mixerTap_.write(tap, buses[bus].data()+2*first, length);
        };
        // Every strip now has its final input. Parallelize only independent
        // direct chains, keeping the order inside each chain, sidechain
        // processing, metering and summation unchanged.
        auto renderSlot=[&](std::size_t bus,std::size_t slot,std::array<float,512> &wet){
            if(mixerCut || (localMixer && (localSlots[bus]&(1u<<slot))))renderEffectSlices(bus,slot,wet,0,count);
            else renderEffectPart(bus,slot,wet,0,count);
        };
        auto renderInserts=[&](std::size_t bus,std::array<float,512> &wet){
            for(std::size_t slot=0;slot<effects_[bus].size();++slot)renderSlot(bus,slot,wet);
        };
        // Live MIDI must observe the current block and cannot render ahead.
        // Once all its input has been mixed, reuse the source worker for a
        // compensated strip. Feed the master from the existing delay taps and
        // process the real strip input exactly once in a private buffer.
        DirectSourceRender::Block monitorWork;
        // A shared control clock can still force 32-frame ticks. Overlap a
        // full tick only; leave tiny event fragments on the callback owner.
        if(livePrograms_ && !lateBus && !offline_ && directWorkerCount_ &&
           (count>=minParallel || (hasParameterCurves && count>=quantum)) &&
           !sourceTransition_ && sourceWorkerExecutable_.empty() && effectBypasses_ && !auxiliaryInputs_){
            assert(!lanes && !pendingCount && !lateBus);
            for(std::size_t bus=1;bus<busCount_;++bus){
                if(!independentInsert(bus))continue;
                const auto &tap=effectBypasses_->slots[bus][0];
                if(!tap.canReadAhead(count) && !tap.startsWithPadding(count))continue;
                monitorInsert=bus;
                std::copy_n(buses[bus].begin(),2*count,monitorInput.begin());
                tap.readAhead(buses[bus].data(),scratch.data(),count);
                monitorWork.beginTask(*directWorkers_[0],renderInserts,bus);
                break;
            }
        }
        struct PendingInsert { DirectSourceRender::Block block; std::size_t bus; };
        std::array<PendingInsert,maxDirectWorkers> inserts;
        unsigned insertCount=0;
        // All pre-insert side-chain taps are now immutable for this block.
        // Workers own separate slot buffers and delay cursors. A route fade
        // also updates the shared completion count, so finish those serially.
        const bool stableRoutes=auxiliaryRouteFadeCount_==0;
        if(lanes && effectBypasses_ && stableRoutes){
            unsigned lane=0;
            bool inlineInsert=false;
            for(std::size_t bus=1;bus<busCount_;++bus){
                if(lane==immediate)lane=pendingCount; // skip unfinished delay writes
                if(lane==lanes)break;
                if(bus==lateBus)continue;
                bool independent=false;
                for(std::size_t slot=0;slot<effects_[bus].size();++slot){
                    auto *fx=audioEffects_[bus][slot];
                    if(!fx)continue;
                    if(effectQuiesced(bus,slot) || (!offline_ && remoteBridgeLatency(*fx)) ||
                       fx->processingSuspendedForRestart()){
                        independent=false;
                        break;
                    }
                    independent=true;
                }
                if(!independent)continue;
                if(!inlineInsert){inlineInsert=true;continue;}
                auto &job=inserts[insertCount++];
                job.bus=bus;
                job.block.beginTask(*directWorkers_[lane++],renderInserts,bus);
            }
        }
        unsigned nextInsert=0;
        for (std::size_t bus = 1; bus < busCount_; ++bus) {
            if(bus==lateBus)effectBypasses_->slots[bus][0].readAhead(buses[bus].data(),scratch.data(),count);
            else if(nextInsert<insertCount && inserts[nextInsert].bus==bus)inserts[nextInsert++].block.collect();
            else if(bus!=monitorInsert)renderInserts(bus,scratch);
            busDelays_[bus].process(buses[bus].data(), count);
            renderEq(bus);
            captureMixerTap(MixerTapPoint::Eq, bus, 0, count);
        }
        busDelays_[0].process(buses[0].data(), count);
        // Capture every requested detector before any insert compressor
        // changes its source, including self-routes and shared sources.
        std::array<int,33> detectorSource;
        std::uint64_t detectorMask=0;
        for(std::size_t bus=0;bus<mixBusCount;++bus){
            const auto source=busEffects_[bus].sidechain();
            detectorSource[bus]=source>=1 && source<int(busCount_)?source:-1;
            if(detectorSource[bus]>=0)detectorMask|=std::uint64_t{1}<<source;
        }
        for (std::size_t bus = 1; bus < busCount_; ++bus) {
            if(!(detectorMask&(std::uint64_t{1}<<bus)))continue;
            for (int i = 0; i < count; ++i)
                detector[bus][i] =
                    std::max(std::abs(buses[bus][2 * i]), std::abs(buses[bus][2 * i + 1]));
        }
        // Detector taps are now immutable. Keep the compressor, delay,
        // reverb, fader and limiter on one clock per strip. A control on
        // one bus must not force every upstream instrument into 32-frame
        // calls. Pass the same slice to its sidechain and metering tap.
        const auto processStrip=[&](std::size_t bus,const auto &fader){
            auto &processor=busEffects_[bus];
            const auto source=detectorSource[bus];
            const bool local=localBuiltinBuses&(std::uint64_t{1}<<bus);
            for(int at=0;at<count;){
                int length=(at<mixerCut?mixerCut:count)-at;
                if(local){
                    length=std::min(length,32-int((frame+at)%32));
                    if(at)processor.clearBuiltinAutomation();
                    applyBuiltin(plan_,false,at,length,bus);
                }
                auto *audio=buses[bus].data()+2*at;
                processor.processCompression(audio,length,source>=0?detector[source].data()+at:nullptr);
                captureMixerTap(MixerTapPoint::Compressor,bus,at,length);
                processor.delay(audio,length);
                captureMixerTap(MixerTapPoint::Delay,bus,at,length);
                processor.reverb(audio,length);
                captureMixerTap(MixerTapPoint::Reverb,bus,at,length);
                fader(at,at+length);
                processor.limit(audio,length);
                at+=length;
            }
        };
        StripBeats stripBeats;
        GainCursor faderDb;
        AutomationCursor faderPan;
        auto busControl = [&](std::size_t bus, bool solo, std::uint32_t latency, int sample) {
            const auto &mix = busMix_[bus];
            if (mix.muted.load(std::memory_order_relaxed) || (solo && !mix.solo.load(std::memory_order_relaxed)))
                return std::pair{0.f, 0.f};
            float gain = mix.gain.load(std::memory_order_relaxed), pan = mix.pan.load(std::memory_order_relaxed);
            const auto rendered = renderedFrames_ + unsigned(sample);
            const auto &curves = outgoingTempo && rendered - automationTransitionStart_ < latency ?
                outgoingTempo->mixerAutomation[bus] : plan_.mixerAutomation[bus];
            if (timeline && (!curves[0].points.empty() || !curves[1].points.empty())) {
                const double score = delayedScoreClock && latency ? double(automationClock_.delayed(rendered, latency).frame)
                    : std::max(0., double(frame + sample) - latency);
                auto *clock = bus ? &stripBeats : nullptr;
                if (!curves[0].points.empty()) gain = faderDb.read(curves[0],score,clock,sample);
                if (!curves[1].points.empty()) pan = float(faderPan.read(curves[1],score,pan,clock,sample));
            }
            return stereoGain(gain, pan);
        };
        const auto stripLatency=automationLatency_+parallelInsertLatency_;
        for (std::size_t bus = 1; bus < busCount_; ++bus) {
            const auto &curves = plan_.mixerAutomation[bus];
            const bool automated = timeline && (outgoingTempo || !curves[0].points.empty() || !curves[1].points.empty());
            const auto fixed = control(busMix_[bus], busSolo);
            faderDb = {};
            faderPan = {};
            // A validated dB lane yields positive gain. At normal rounding even
            // hard pan and mute preserve both signs of zero. A manual gain can
            // be -0, so leave pan-only strips on the ordinary path.
            const bool skipSilentPrefix = automated && !outgoingTempo && !curves[0].points.empty();
            processStrip(bus,[&](int first,int end){
                // Inspect the actual post-reverb samples. Test bits so DAZ
                // cannot hide a subnormal. Both cursors seek on the next read.
                if (skipSilentPrefix) {
                    const int from = first;
                    for (; first < end; ++first) {
                        const auto left = std::bit_cast<std::uint32_t>(buses[bus][2*first]);
                        const auto right = std::bit_cast<std::uint32_t>(buses[bus][2*first+1]);
                        if ((left | right) & 0x7fffffffu) break;
                        if (first == from && std::fegetround() != FE_TONEAREST) break;
                        if (curves[1].points.empty() &&
                            !(std::abs(busMix_[bus].pan.load(std::memory_order_relaxed)) <= 1.f)) break;
                    }
                }
                for (int i = first; i < end; ++i) {
                    auto [left, right] = automated ? busControl(bus, busSolo, stripLatency, i) : fixed;
                    buses[bus][2*i]*=left;buses[bus][2*i+1]*=right;
                }
            });
            limiterDelays_[bus].process(buses[bus].data(),count);
            for(int i=0;i<count;++i){const auto l=buses[bus][2*i],r=buses[bus][2*i+1];
                peaks[bus]=std::max({peaks[bus],std::abs(l),std::abs(r)});
                buses[0][2*i]+=l;buses[0][2*i+1]+=r;
            }
        }
        // Immediate sources and inserts have rejoined. Pending writes own
        // [immediate,pendingCount), and a late source owns a lane beyond lanes.
        const unsigned masterLane=immediate?0:pendingCount;
        const auto masterSlots=effects_[0].size();
        // A fixed-parameter slot must keep its original full-block call.
        // Only contiguous leading slots with their own automation ticks
        // can stream finished prefixes to the next stage.
        const auto stagedSlots=std::min(masterSlots,std::size_t(std::countr_one(unsigned(localSlots[0]))));
        const bool canSplit=masterLane<lanes && masterSlots>=4 && stagedSlots>=2 &&
            effectBypasses_ && effectBypasses_->masterSchedule.canStage(stagedSlots,count);
        // A fixed chain has no local mixer ticks, even with fader or pan
        // curves. Its whole slots can overlap an already buffered strip.
        const bool fixedMasterOverlap=lateBus && !hasMixerOrPluginCurves && !automationTransition_ &&
            !sourceTransition_ && !livePrograms_ && !callbackInput_;
        const bool shareMaster=[&]{
            const auto slots=masterSlots;
            if((!lateBus && !canSplit) || offline_ || !timeline || (!localMixer && !fixedMasterOverlap) || count<64 || slots<4 ||
               !stableRoutes || effectControlToken_.load(std::memory_order_acquire) || effectAutomationDry[0])return false;
            for(std::size_t i=0;i<slots;++i){
                auto *fx=audioEffects_[0][i];
                if(!fx || effectQuiesced(0,i) || remoteBridgeLatency(*fx) || fx->processingSuspendedForRestart() ||
                   !effectEnabled_[0][i].load(std::memory_order_relaxed) ||
                   effectTouchReads_[0][i].load(std::memory_order_relaxed))return false;
            }
            return true;
        }();
        const bool splitMaster=shareMaster && canSplit;
        // The strip's current wet output is already in the sum. Once its
        // source has finished, the same worker can process the new input
        // while the owner runs the master chain. Don't change an observer's
        // post-fader buffer or wait for an unfinished source here.
        const auto prepareLateInput=[&]{
            lateSource.collect(scratch.data());
            if(startupInput)startupInput.collect(liveBus.data());
            std::fill_n(buses[lateBus].begin(),2*count,0.f);
            renderChannel(lateChannel,SourcePass::Rendered);
        };
        DirectSourceRender::Block lateInsert;
        // A serial master can still overlap the delayed strip on its
        // reserved lane, even when one master slot needs the full block.
        const bool canOverlap=shareMaster && lateBus && !startupInput && !mixerBusObserver_ && immediate==pendingCount;
        const auto advanceInsert=[&]{
            if(!canOverlap || !lateSource.ready())return;
            prepareLateInput();
            lateInsert.beginTask(*directWorkers_[lanes],renderInserts,lateBus);
        };
        advanceInsert();
        if(splitMaster){
            renderMasterStages(*directWorkers_[masterLane],effectBypasses_->masterSchedule,
                               stagedSlots,frame,count,scratch,renderEffectSlices,advanceInsert);
            // The source can finish while the last suffix is joining. Let
            // its insert overlap the remaining master work as well.
            advanceInsert();
        }
        for(auto slot=splitMaster?stagedSlots:std::size_t{};slot<masterSlots;++slot){
            renderSlot(0,slot,scratch);
            if(!fixedMasterOverlap || slot+1<masterSlots)advanceInsert();
        }
        if(monitorWork)monitorWork.collect();
        renderEq(0);
        captureMixerTap(MixerTapPoint::Eq, 0, 0, count);
        const auto fixedMaster = control(busMix_[0], false);
        faderDb = {};
        faderPan = {};
        const bool automatedMasterPan = timeline && (outgoingTempo || !plan_.mixerAutomation[0][1].points.empty());
        auto master = masterGain_.load(std::memory_order_relaxed);
        const auto upstream=latency_-masterLimiterLatency_;
        const bool clickEnabled=timeline && !postroll_ && metronome_.load(std::memory_order_relaxed);
        processStrip(0,[&](int first,int end){
            for (int i = first; i < end; ++i) {
                auto gain = master;
                const auto rendered=renderedFrames_+unsigned(i);
                if(timeline && !plan_.masterAutomation.points.empty()){
                    const auto delayedFrame=delayedScoreClock && upstream?
                        double(automationClock_.delayed(rendered,upstream).frame):
                        std::max(0.,double(frame+i)-upstream);
                    const auto &curve=outgoingTempo && rendered-automationTransitionStart_<upstream?
                        outgoingTempo->masterAutomation:plan_.masterAutomation;
                    gain=faderDb.read(curve,delayedFrame);
                }
                auto [left, right] = automatedMasterPan ? busControl(0, false, upstream, i) : fixedMaster;
                auto l = buses[0][2 * i] * left * gain, r = buses[0][2 * i + 1] * right * gain;
                if(clickEnabled && rendered>=upstream){
                    const auto clock=upstream?automationClock_.delayed(rendered,upstream).frame:frame+i;
                    auto &track=automationTransition_ && automationTransition_->retimedClick &&
                        rendered-automationTransitionStart_<upstream?*automationTransition_->retimedClick:clickTrack_;
                    const float click=track.sample(clock);
                    // Transfer after the final delayed sample. The old plan can
                    // retire at this block boundary before the next sample runs.
                    if(&track!=&clickTrack_ && automationTransition_->retimeAtPlayhead &&
                       rendered-automationTransitionStart_+1==upstream &&
                       (!looping || clock+1<automationTransition_->plan.loopEnd))
                        clickTrack_.continuePulse(track,clock+1,automationClock_.delayed(rendered+1,upstream).frame);
                    l+=click;r+=click;
                }
                if(countInRender_){const auto click=countIn_.sample();l+=click;r+=click;}
                buses[0][2*i]=l;buses[0][2*i+1]=r;
            }
        });
        const bool mutedOutput = auditionOutputMuted_.load(std::memory_order_relaxed);
        const auto fadeEnd = auditionFadeEnd_.load(std::memory_order_relaxed);
        const auto fadeInFrames = auditionFadeIn_.load(std::memory_order_relaxed);
        const auto fadeOutFrames = auditionFadeOut_.load(std::memory_order_relaxed);
        // A selected score-preview range must stop at its exact sample even
        // if the UI misses the last refresh or the outro fade is disabled.
        const auto cut=auditionCut_.load(std::memory_order_relaxed);
        if (mutedOutput || fadeInFrames || fadeOutFrames || cut) {
            for (int i = 0; i < count; ++i) {
                const double sample = std::max(0., double(frame + i) - latency_);
                const double fadeInGain = fadeInFrames ? sample / fadeInFrames : 1.;
                const double fadeOutGain = fadeOutFrames ? (double(fadeEnd) - sample) / fadeOutFrames : 1.;
                const float gain = mutedOutput || (cut && sample>=cut) ? 0.f :
                    float(std::clamp(fadeInGain, 0., 1.) * std::clamp(fadeOutGain, 0., 1.));
                output[2 * (offset + i)] = buses[0][2 * i] * gain;
                output[2 * (offset + i) + 1] = buses[0][2 * i + 1] * gain;
            }
        } else std::copy_n(buses[0].data(),count*2,output+offset*2);
        if(mixerBusObserver_ && timeline)
            mixerBusObserver_->capture(position_+loopOffset_+offset,unsigned(count),std::span(buses).first(busCount_));
        for(int i=0;i<count;++i)peaks[0]=std::max({peaks[0],std::abs(buses[0][2*i]),std::abs(buses[0][2*i+1])});
        // The complete device buffer is immutable here. A pending local
        // source in [immediate,pendingCount) has already contributed every
        // output from its delay taps. CommitDelay only fills future history.
        // Never borrow from a bridge, an immediate job or a partial block.
        const bool delayedInput=immediate<pendingCount && automationLatency_ && !callbackInput_ &&
            !auxiliaryInputs_ && !mixerBusObserver_ && !historyGrowth && !automationTransition_;
        const bool publish=deviceMixReady_ && !startupInput && (lateBus || delayedInput) &&
            output+2*(offset+count)==deviceBlockEnd_;
        if(publish){
            deviceMixReady_->store(true,std::memory_order_release);
            deviceMixReady_->notify_one();
        }
        try{
            for(unsigned i=immediate;i<pendingCount;++i){
                pending[i].block.collect(scratch.data());
                renderChannel(pending[i].channel,SourcePass::CommitDelay);
            }
            if(lateInsert)lateInsert.collect();
            else if(lateBus){
                prepareLateInput();
                renderInserts(lateBus,scratch);
            }
        }catch(...){
            // The device already owns the complete block. The render clock
            // lacks only this slice, but the caller hasn't advanced the
            // current segment yet (which can start after a loop wrap).
            if(publish){
                renderedFrames_+=unsigned(count);
                if(timeline){
                    position_+=unsigned(frames);
                    if(!postroll_){
                        displayedPosition_.store(position_,std::memory_order_relaxed);
                        capturePosition_.store(position_+loopOffset_,std::memory_order_relaxed);
                    }
                }
            }
            throw;
        }
#ifdef CW_TEMPO_STAGE_TRACE
        busMixTimer.finish();
#endif
        if(!inputOnly_.load(std::memory_order_relaxed) && !countInRender_){
            advanceProgramDelayChanges(unsigned(count));
            renderedFrames_+=unsigned(count);
            if(timeline && automationTransition_ && renderedFrames_-automationTransitionStart_>=automationTransition_->automationTailFrames &&
               std::ranges::none_of(automationTransition_->effectRestores,&PlaybackPlanUpdate::EffectRestore::pending)){
                auto *drained=automationTransition_;automationTransition_=nullptr;
                if(drained!=sourceTransition_)retiredPlan_.store(drained,std::memory_order_release);
            }
            if(sourceTransition_){
                sourceFadeCursor_+=unsigned(count);
                const auto &sources=sourceTransition_->sources;
                const bool restarting=std::ranges::all_of(sources,[](const auto &source){return source.previousQuiesced;});
                const auto fade=restarting?restartSourceFadeFrames:256u;
                const auto warm=sourceTransition_->primedSourceRestart?0u:sourceTransition_->sourceWarmFrames;
                const auto end=warm+(sourceHadAudio_?fade:0u);
                const auto waitingSources=suspendedOrdinarySources_|(audioQuiescedSource_>=0?
                    std::uint32_t(1)<<audioQuiescedSource_:0u);
                const auto transitionEndFrame=position_+loopOffset_+offset+unsigned(count);
                if(sourceFadeCursor_>=end){
                    finishSourceTransition(transitionEndFrame);
                }else if(restarting && (waitingSources&~sourceTransition_->sourceMask)){
                    const bool drained=std::ranges::all_of(sources,[&](const auto &source){
                        return !source.previousRestartDrain && !source.previousRestartPadding &&
                            !sourceRestartFades_[source.channel].remaining;
                    });
                    if(drained){
                        // Cold sources still need their incoming envelope
                        // after the shared graph becomes available. Primed
                        // sources can continue at full level once old PCM ends.
                        if(!sourceTransition_->primedSourceRestart)for(const auto &source:sources){
                            auto &envelope=sourceRestartFades_[source.channel];
                            envelope.incomingWarm=warm-std::min(warm,sourceFadeCursor_);
                            envelope.incomingFade=end-sourceFadeCursor_-envelope.incomingWarm;
                        }
                        finishSourceTransition(transitionEndFrame);
                    }
                }
            }
        }
        offset += count;
    }
    callbackInputCursor_+=std::uint32_t(frames);
    for (std::size_t i = 0; i < busCount_; ++i)
        busPeaks_[i].store(peaks[i], std::memory_order_relaxed);
}
bool AudioEngine::previewNote(std::uint64_t id, std::size_t channel, double hz, double velocity,
                              bool on,unsigned midiChannel,std::uint64_t timestampNs,bool mpeMember) noexcept {
    if(midiChannel>15)return false;
    auto write = previewWrite_.load(std::memory_order_relaxed), next = (write + 1) % 256;
    if (next == previewRead_.load(std::memory_order_acquire)) {
        droppedPreviewEvents_.fetch_add(1,std::memory_order_relaxed);
        previewPanic_.store(true, std::memory_order_release);
        return false;
    }
    (*previewQueue_)[write] = {id, hz, velocity, channel, on};
    (*previewQueue_)[write].midiChannel=midiChannel;
    (*previewQueue_)[write].mpeMember=mpeMember;
    (*previewQueue_)[write].timestampNs=timestampNs;

    previewWrite_.store(next, std::memory_order_release);
    return true;
}
bool AudioEngine::previewKeyboardSlide(std::uint64_t previous,std::uint64_t id,std::size_t channel,double hz,
                                       double velocity,double loadPercent) noexcept {
    const auto off=previewWrite_.load(std::memory_order_relaxed),on=(off+1)%256,next=(on+1)%256;
    const auto read=previewRead_.load(std::memory_order_acquire);
    if(on==read || next==read){
        droppedPreviewEvents_.fetch_add(2,std::memory_order_relaxed);
        previewPanic_.store(true,std::memory_order_release);
        return false;
    }
    (*previewQueue_)[off]={previous,440,.8,channel,false};
    (*previewQueue_)[on]={id,hz,velocity,channel,true};
    (*previewQueue_)[on].slide=loadPercent>=60.?PreviewEvent::Slide::PressureKey:
        loadPercent>=40.?PreviewEvent::Slide::BusyKey:PreviewEvent::Slide::Key;
    previewWrite_.store(next,std::memory_order_release);
    return true;
}
bool AudioEngine::previewControlChange(std::size_t channel,unsigned midiChannel,unsigned controller,unsigned value,std::uint64_t timestampNs,std::uint64_t inputOrder) noexcept {
    if(channel>=instruments_.size() || midiChannel>15 || controller>127 || value>127)return false;
    const auto write=previewWrite_.load(std::memory_order_relaxed),next=(write+1)%256;
    if(next==previewRead_.load(std::memory_order_acquire)){droppedPreviewEvents_.fetch_add(1,std::memory_order_relaxed);previewPanic_=true;return false;}
    (*previewQueue_)[write]={inputOrder,0,double(value),channel,false,4,midiChannel,controller};(*previewQueue_)[write].timestampNs=timestampNs;previewWrite_.store(next,std::memory_order_release);return true;
}
bool AudioEngine::previewProgramChange(std::size_t channel,unsigned midiChannel,unsigned program,std::uint64_t timestampNs,std::uint64_t inputOrder) noexcept {
    if(channel>=instruments_.size() || midiChannel>15 || program>127)return false;
    const auto write=previewWrite_.load(std::memory_order_relaxed),next=(write+1)%256;
    if(next==previewRead_.load(std::memory_order_acquire)){droppedPreviewEvents_.fetch_add(1,std::memory_order_relaxed);previewPanic_=true;return false;}
    (*previewQueue_)[write]={inputOrder,0,0,channel,false,5,midiChannel,program};(*previewQueue_)[write].timestampNs=timestampNs;previewWrite_.store(next,std::memory_order_release);return true;
}
bool AudioEngine::invalidatePluginInputHistory(std::size_t channel,const char *reason){
    if(!livePrograms_ || liveProgramsChannel_!=channel)return false;
    livePrograms_->invalidateHistory(reason);
    inputParameterEpoch_.fetch_and(~std::uint64_t(1),std::memory_order_acq_rel);
    realtimeMidi_->failed.store(true,std::memory_order_release);
    realtimeMidi_->cancel.store(true,std::memory_order_release);return true;
}
std::uint64_t AudioEngine::pluginInputParameterEpoch(std::size_t channel)const noexcept{
    const auto epoch=inputParameterEpoch_.load(std::memory_order_acquire);
    return (epoch&1) && livePrograms_ && channel==liveProgramsChannel_ && !realtimeMidi_->cancel.load(std::memory_order_acquire) ? epoch : 0;
}
bool AudioEngine::journalsLiveControllerInput(std::size_t track,unsigned channel,unsigned cc) const noexcept{
    if(!livePrograms_ || track!=liveProgramsChannel_)return false;
    // An unmapped Bank Select still belongs to the following Program Change.
    return cc==0 || cc==32 || livePrograms_->supportsController(channel,cc);
}
bool AudioEngine::supportsLiveParameterInput(std::size_t channel,std::uint32_t id)const noexcept{
    return pluginInputParameterEpoch(channel) && livePrograms_->supportsParameter(id);
}
std::uint32_t AudioEngine::takeReplacedRestartOwners() noexcept {
    return std::exchange(replacedRestartOwners_,0u);
}
bool AudioEngine::deferredNativeRestartRetirementPending() const noexcept {
    return std::ranges::any_of(deferredNativeRestartRetirements_,[](const auto &held){return bool(held);});
}
bool AudioEngine::pluginRestartNeedsService()const noexcept{
    return livePluginRestartNeedsService() || deferredNativeRestartRetirementPending();
}
bool AudioEngine::livePluginRestartNeedsService() const noexcept {
    if(pendingPluginRestarts_)return true;
    const auto transition=sourceTransitionMask_.load(std::memory_order_acquire);
    for(std::size_t i=0;i<instruments_.size();++i)
        if(!(transition&(std::uint32_t(1)<<i)) && instruments_[i]->processingSuspendedForRestart())return true;
    for(const auto &bus:effects_)
        for(const auto &effect:bus)
            if(effect && effect->processingSuspendedForRestart())return true;
    return linearRestartNeedsService();
}
bool AudioEngine::linearPlaybackRestartPending()const noexcept{
    return programSources_ && programSources_->linearRestartInFlight();
}
bool AudioEngine::linearRestartNeedsService()const noexcept{
    return programSources_ && programSources_->linearRestartNeedsService();
}
bool AudioEngine::hasPreparedProgramSource(std::size_t channel)const noexcept{return programSources_ && programSources_->source(channel);}
bool AudioEngine::previewTimelineParameter(std::size_t channel,std::uint32_t id,double value,bool hold,std::uint64_t timestampNs)noexcept{
    if(!programSources_ || (!hasPreparedProgramSource(channel) && !programSources_->manualMirrorEpoch(channel)))return true;
    if(channel>=instruments_.size() || id==UINT32_MAX || !std::isfinite(value) || value<0 || value>1)return false;
    if(!instruments_[channel]->supportsParameterAutomation(id))return true; // Preset selectors keep their existing source-edit semantics.
    const auto write=previewWrite_.load(std::memory_order_relaxed),next=(write+1)%256;
    if(next==previewRead_.load(std::memory_order_acquire)){droppedPreviewEvents_.fetch_add(1,std::memory_order_relaxed);previewPanic_=true;return false;}
    (*previewQueue_)[write]={programSources_->manualMirrorEpoch(channel),0,value,channel,hold,14,0,id,timestampNs,playbackGeneration_.load(std::memory_order_acquire)};previewWrite_.store(next,std::memory_order_release);return true;
}
bool AudioEngine::previewTimelineParameters(std::size_t channel,std::span<const std::pair<std::uint32_t,double>> values)noexcept{
    if(!programSources_ || (!hasPreparedProgramSource(channel) && !programSources_->manualMirrorEpoch(channel)))return true;
    if(values.empty() || values.size()>512 || channel>=instruments_.size())return false;
    for(const auto &[id,value]:values)if(id==UINT32_MAX || !std::isfinite(value) || value<0 || value>1 || !instruments_[channel]->supportsParameterAutomation(id))return false;
    const auto write=previewWrite_.load(std::memory_order_relaxed),next=(write+1)%256;
    if(next==previewRead_.load(std::memory_order_acquire))return false;
    bool expected=false;if(!timelineParameterBatchBusy_.compare_exchange_strong(expected,true,std::memory_order_acq_rel))return false;
    auto &batch=*timelineParameterBatch_;batch.count=values.size();std::copy(values.begin(),values.end(),batch.values.begin());
    (*previewQueue_)[write]={programSources_->manualMirrorEpoch(channel),0,0,channel,true,16,0,0,0,playbackGeneration_.load(std::memory_order_acquire)};
    previewWrite_.store(next,std::memory_order_release);return true;
}
bool AudioEngine::previewTimelineRead(std::size_t channel,std::uint32_t id,bool enabled,std::uint64_t timestampNs)noexcept{
    if(!programSources_ || (!hasPreparedProgramSource(channel) && !programSources_->manualMirrorEpoch(channel)))return true;
    // A busy control visit cannot distinguish an unsupported parameter from a
    // temporarily unavailable cache. Check on dispatch so Touch End is never lost.
    const auto write=previewWrite_.load(std::memory_order_relaxed),next=(write+1)%256;
    if(next==previewRead_.load(std::memory_order_acquire)){droppedPreviewEvents_.fetch_add(1,std::memory_order_relaxed);previewPanic_=true;return false;}
    (*previewQueue_)[write]={programSources_->manualMirrorEpoch(channel),0,0,channel,enabled,15,0,id,timestampNs,playbackGeneration_.load(std::memory_order_acquire)};previewWrite_.store(next,std::memory_order_release);return true;
}
bool AudioEngine::previewPluginInputParameter(std::size_t channel,std::uint32_t id,double value,std::uint64_t epoch,std::uint64_t timestampNs)noexcept{
    if(!epoch || epoch!=pluginInputParameterEpoch(channel) || (timestampNs && timestampNs<inputParameterSinceNs_) || !std::isfinite(value) || value<0 || value>1 || !supportsLiveParameterInput(channel,id))return false;
    const auto write=previewWrite_.load(std::memory_order_relaxed),next=(write+1)%256;
    if(next==previewRead_.load(std::memory_order_acquire)){droppedPreviewEvents_.fetch_add(1,std::memory_order_relaxed);previewPanic_=true;return false;}
    (*previewQueue_)[write]={0,0,value,channel,false,7,0,id,timestampNs,epoch};previewWrite_.store(next,std::memory_order_release);return true;
}
bool AudioEngine::previewPitch(std::uint64_t id,std::size_t channel,double hz,std::uint64_t timestampNs) noexcept {
    if(!id || !std::isfinite(hz) || hz<=0 || hz>=sampleRate_*.5)return false;
    const auto write=previewWrite_.load(std::memory_order_relaxed),next=(write+1)%256;
    if(next==previewRead_.load(std::memory_order_acquire)){droppedPreviewEvents_.fetch_add(1,std::memory_order_relaxed);previewPanic_=true;return false;}
    (*previewQueue_)[write]={id,hz,0,channel,false,3};(*previewQueue_)[write].timestampNs=timestampNs;previewWrite_.store(next,std::memory_order_release);return true;
}
bool AudioEngine::previewMpeMasterExpression(std::size_t channel,unsigned source,double value,bool brightness)noexcept{
    if(source>15 || !std::isfinite(value) || value<0 || value>1)return false;
    if(!livePrograms_ || channel!=liveProgramsChannel_)return true;
    const auto write=previewWrite_.load(std::memory_order_relaxed),next=(write+1)%256;
    if(next==previewRead_.load(std::memory_order_acquire)){droppedPreviewEvents_.fetch_add(1,std::memory_order_relaxed);previewPanic_=true;return false;}
    (*previewQueue_)[write]={0,0,value,channel,false,brightness?12u:11u,source,0,0,inputParameterEpoch_.load(std::memory_order_acquire)};previewWrite_.store(next,std::memory_order_release);return true;
}
bool AudioEngine::previewMpeMasterPitch(std::size_t channel,unsigned source,double cents)noexcept{
    if(source>15 || !std::isfinite(cents) || cents < -12800 || cents > 12800)return false;
    if(!livePrograms_ || channel!=liveProgramsChannel_)return true;
    const auto write=previewWrite_.load(std::memory_order_relaxed),next=(write+1)%256;
    if(next==previewRead_.load(std::memory_order_acquire)){droppedPreviewEvents_.fetch_add(1,std::memory_order_relaxed);previewPanic_=true;return false;}
    (*previewQueue_)[write]={0,0,cents,channel,false,8,source,0,0,inputParameterEpoch_.load(std::memory_order_acquire)};previewWrite_.store(next,std::memory_order_release);return true;
}
bool AudioEngine::previewMidiPhysicalRelease(std::uint64_t id,std::size_t channel)noexcept{
    if(!id)return false;if(!livePrograms_ || channel!=liveProgramsChannel_)return true;
    const auto write=previewWrite_.load(std::memory_order_relaxed),next=(write+1)%256;
    if(next==previewRead_.load(std::memory_order_acquire)){droppedPreviewEvents_.fetch_add(1,std::memory_order_relaxed);previewPanic_=true;return false;}
    (*previewQueue_)[write]={id,0,0,channel,false,9,0,0,0,inputParameterEpoch_.load(std::memory_order_acquire)};previewWrite_.store(next,std::memory_order_release);return true;
}
bool AudioEngine::previewMidiPedal(std::size_t channel,unsigned source,unsigned cc,unsigned value)noexcept{
    if(source>15 || (cc!=64 && cc!=66) || value>127)return false;
    if(!livePrograms_ || channel!=liveProgramsChannel_)return true;
    const auto write=previewWrite_.load(std::memory_order_relaxed),next=(write+1)%256;
    if(next==previewRead_.load(std::memory_order_acquire)){droppedPreviewEvents_.fetch_add(1,std::memory_order_relaxed);previewPanic_=true;return false;}
    (*previewQueue_)[write]={0,0,double(value),channel,false,10,source,cc,0,inputParameterEpoch_.load(std::memory_order_acquire)};previewWrite_.store(next,std::memory_order_release);return true;
}
bool AudioEngine::previewExpression(std::uint64_t id,std::size_t channel,double value,bool brightness,std::uint64_t timestampNs,double memberValue) noexcept {
    if(!id || !std::isfinite(value) || value<0 || value>1 || !std::isfinite(memberValue) || (memberValue!=-1 && (memberValue<0 || memberValue>1)))return false;
    const auto write=previewWrite_.load(std::memory_order_relaxed),next=(write+1)%256;
    if(next==previewRead_.load(std::memory_order_acquire)){droppedPreviewEvents_.fetch_add(1,std::memory_order_relaxed);previewPanic_=true;return false;}
    (*previewQueue_)[write]={id,0,value,channel,false,brightness?2u:1u};
    (*previewQueue_)[write].timestampNs=timestampNs;
    (*previewQueue_)[write].memberValue=memberValue;
    previewWrite_.store(next,std::memory_order_release);return true;
}
std::uint32_t AudioEngine::nextPreviewFrames(std::uint32_t limit) const noexcept {
    return pendingPreviewCount_?framesUntilPreview((*pendingPreview_)[pendingPreviewFirst_].timestampNs,limit):limit;
}
std::uint32_t AudioEngine::framesUntilPreview(std::uint64_t ns,std::uint32_t limit) const noexcept {
    if(ns<=previewBlockNs_)return 0;
    const auto delta=ns-previewBlockNs_;
    // Round to the nearest sample, without converting untrusted large timestamps to integers.
    const auto target=previewDeviceFrameNs_>0?
        PluginEventClock::nearestDeviceOffset(delta,previewDeviceFrameNs_,previewDevicePhaseNs_):
        std::floor(static_cast<long double>(delta)*previewBlockRate_/1e9L+.5L);
    const auto elapsed=renderedFrames_-previewBlockFrame_;
    const auto remaining=target-static_cast<long double>(elapsed);
    if(remaining<=0)return 0;
    return remaining>=limit?limit:static_cast<std::uint32_t>(remaining);
}
void AudioEngine::insertPreview(PreviewEvent e) noexcept {
    if(pendingPreviewCount_==pendingPreview_->size()){
        releaseTimelineBatch(e);
        droppedPreviewEvents_.fetch_add(1,std::memory_order_relaxed);
        previewPanic_.store(true,std::memory_order_release);
        if(e.expression==6){realtimeMidi_->failed=true;realtimeMidi_->blocked=true;realtimeMidi_->cancel=true;}
        return;
    }
    if(pendingPreviewFirst_+pendingPreviewCount_==pendingPreview_->size()){
        auto events=pendingPreviewEvents();
        std::move(events.begin(),events.end(),pendingPreview_->begin());
        pendingPreviewFirst_=0;
    }
    auto *first=pendingPreview_->data()+pendingPreviewFirst_;
    auto *end=first+pendingPreviewCount_;
    // Keep equal timestamps in ingress order. Most incoming events append.
    auto *position=end;
    if(first!=end && (end-1)->timestampNs>e.timestampNs){
        position=std::upper_bound(first,end,e.timestampNs,
            [](std::uint64_t ns,const PreviewEvent &event){return ns<event.timestampNs;});
        std::move_backward(position,end,end+1);
    }
    *position=e;
    ++pendingPreviewCount_;
}
void AudioEngine::clearPendingPreview() noexcept {
    for(const auto &event:pendingPreviewEvents())releaseTimelineBatch(event);
    pendingPreviewFirst_=pendingPreviewCount_=0;
}
std::uint32_t AudioEngine::liveProgramLatencyBudget(std::size_t channel,const IInstrument &seed)const{
    // The independent playback receiver keeps its own fixed budget. MIDI
    // audition joins the mixer after that path's compensation, so it can use
    // any latency already available at the graph's source stage.
    const auto budget=std::max(seed.latencyFrames(),renderInstrument(channel)->latencyFrames());
    if(budget>automationLatency_)throw std::runtime_error("MIDI input latency exceeds the current source budget");
    return budget;
}
void AudioEngine::prepareLiveProgramDelays(std::size_t channel,const LivePluginProgramInput &session){
    const auto latency=session.latencyFrames();
    if(latency>automationLatency_)throw std::runtime_error("MIDI input latency exceeds the current source budget");
    const auto &auditionPorts=session.outputBusInfo();
    const auto *playback=hasPreparedProgramSource(channel)?renderInstrument(channel):audioInstruments_[channel];
    auto playbackPorts=playback->outputBusInfo();
    if(playbackPorts.empty() && playback->outputBusCount()==1)playbackPorts.push_back({0,"Main",2,true,false});
    const auto routing=prepareLiveProgramRouting(playbackPorts,auditionPorts,preparedChannels_[channel],0);
    if(!routing)throw std::runtime_error("MIDI audition output layout differs from the current track");
    const auto ports=auditionPorts.size();
    const auto delay=automationLatency_-latency;
    const auto capacity=latencyHistoryCapacity(delay,primaryHistoryReserveFrames);
    if(std::uint64_t(capacity)*ports*2*sizeof(float)>primaryHistoryByteBudget)
        throw std::runtime_error("MIDI input delay history exceeds the memory budget");
    std::vector<LatencyDelay> prepared(ports);
    for(auto &line:prepared)line.prepare(delay,capacity);
    liveProgramDelays_.swap(prepared);
    liveProgramRouting_=*routing;
}
void AudioEngine::configureMidiInput(std::size_t channel,const std::array<double,128> &keyHz,const MidiPerformance &performance,unsigned leadFrames){
    if(channel>=instruments_.size())throw std::invalid_argument("Invalid MIDI input track");
    reclaimSourceHistoryGrowth(true); // The audio device is stopped before changing MIDI receivers.
    const bool primed=pluginInputPrimed(channel);
    cancelRealtimeMidi(primed);
    if(!primed)inputParameterSinceNs_=std::uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch()).count());
    if(!primed){livePrograms_.reset();liveProgramDelays_.clear();liveProgramsChannel_=SIZE_MAX;}
    liveProgramsPrimed_=false;
    const auto &descriptor=preparedChannels_[channel];
    const auto programs=instruments_[channel]->midiProgramCapabilities();
    const auto controls=instruments_[channel]->midiCCCapabilities();
    const bool rawControllers=std::any_of(controls.channels.begin(),controls.channels.end(),[](const auto &bits){return bits[0] || bits[1];});
    const bool plugin=isPluginKind(descriptor.kind);
    if(plugin && !liveProgramOrigins_[channel])liveProgramOrigins_[channel]=capturePluginState(*instruments_[channel]);
    if(!primed && plugin && (rawControllers || std::any_of(programs.counts.begin(),programs.counts.end(),[](auto count){return count!=0;}))){
        auto path=sourceOverride_.empty()?cw::pathFromUtf8(descriptor.asset):sourceOverride_;if(path.is_relative())path=sourceRoot_/path;
        const auto &origin=*liveProgramOrigins_[channel];
        auto seed=sourceWorkerExecutable_.empty()?makePlaybackPlugin(path,sampleRate_,descriptor.preset,origin,sourceBridgeFrames_):makeRemotePlugin(sourceWorkerExecutable_,path,sampleRate_,descriptor.preset,origin,sourceBridgeFrames_);
        if(offline_)seed->setOfflineRender(true);
        const auto budget=liveProgramLatencyBudget(channel,*seed);
        auto session=std::make_unique<LivePluginProgramInput>(PluginProgramInputEpoch::Config{path,sourceWorkerExecutable_,sampleRate_,descriptor.preset,origin,sourceBridgeFrames_,0,offline_},std::move(seed),budget);session->prime(renderedFrames_);
        prepareLiveProgramDelays(channel,*session);
        livePrograms_=std::move(session);liveProgramsChannel_=channel;
    }
    auto &m=*realtimeMidi_;m.channel=channel;m.keyHz=keyHz;m.performance.copyIdleState(performance);
    if(tempoAudition_[channel])tempoAudition_[channel]->cancel(renderedFrames_);
    if(livePrograms_ && channel==liveProgramsChannel_)for(unsigned source=0;source<16;++source){
        if(!livePrograms_->masterPitch(source,m.performance.masterPitchCents(source),renderedFrames_))throw std::runtime_error("MPE input manager pitch exceeds the current output range");
        for(bool brightness:{false,true})if(!livePrograms_->masterExpression(source,m.performance.masterExpression(source,brightness),brightness,renderedFrames_))throw std::runtime_error("Input receiver rejected initial manager expression");
        for(unsigned cc:{64u,66u})if(const auto state=m.performance.pedalState(source,cc==66))
            if(!livePrograms_->controller(source,cc,*state?127:0,renderedFrames_,0,false))throw std::runtime_error("Input receiver rejected held pedal state");
    }
    m.leadNs=std::uint64_t(std::llround(double(leadFrames)*1e9/sampleRate_));
    m.cancel=false;m.failed=false;m.blocked=false;m.queue.takeFailure();m.clearTiming();
    // Odd epochs accept GUI input; cancellation clears this bit until explicit reconfiguration.
    inputParameterEpoch_.fetch_or(1,std::memory_order_release);
}
std::size_t AudioEngine::primePluginInputHistory(std::size_t channel,std::span<const PluginPresetControl> history,bool preserveHistory){
    return primePluginInputHistoryImpl(channel,history,preserveHistory,{},0);
}
std::size_t AudioEngine::primePluginInputDeviceHistory(std::size_t channel,std::span<const PluginInputDeviceControl> history,std::uint64_t deviceSession,std::unique_ptr<IInstrument> prepared,DirectPluginPool *pool){
    PluginInputContinuation empty;empty.deviceSession=deviceSession;
    const auto identified=mergePluginInputDeviceHistory(empty,deviceSession,history); // Reject ambiguous identities before touching SDKs.
    return primePluginInputHistoryImpl(channel,identified.controls,true,identified.inputOrders,deviceSession,std::move(prepared),pool);
}
std::size_t AudioEngine::primePluginInputHistoryImpl(std::size_t channel,std::span<const PluginPresetControl> history,bool preserveHistory,std::span<const std::uint64_t> inputOrders,std::uint64_t deviceSession,std::unique_ptr<IInstrument> seed,[[maybe_unused]] DirectPluginPool *pool){
    if(channel>=instruments_.size() || (!isPluginKind(preparedChannels_[channel].kind)))throw std::invalid_argument("Plugin input history requires a plugin track");
    if(!liveProgramOrigins_[channel])liveProgramOrigins_[channel]=capturePluginState(*instruments_[channel]);
    if(history.empty() && !preserveHistory){liveHistoryAccepted_.clear();return 0;}
    const auto &descriptor=preparedChannels_[channel];auto path=sourceOverride_.empty()?cw::pathFromUtf8(descriptor.asset):sourceOverride_;if(path.is_relative())path=sourceRoot_/path;
    PluginInputHistoryRestore restored;
    if(!history.empty())
        restored=restorePluginInputHistory(path,sampleRate_,descriptor.preset,*liveProgramOrigins_[channel],history,
                                           sourceWorkerExecutable_,sourceBridgeFrames_);
    const auto &origin=preserveHistory?*liveProgramOrigins_[channel]:restored.preset.state;
    PluginProgramInputEpoch::Config config{path,sourceWorkerExecutable_,sampleRate_,descriptor.preset,origin,sourceBridgeFrames_,0,offline_};
#ifdef _WIN64
    // A staged direct receiver has already validated this exact origin and
    // restored its zone on the SDK owner. Avoid parsing a multi-MiB native
    // snapshot again on the UI just to bind MIDI channel zero. A history
    // replay can have a different origin, so keep its full restoration.
    if(seed && deviceSession && preserveHistory && history.empty() && !offline_ &&
       descriptor.kind=="vst2" && sourceWorkerExecutable_.empty() && directPluginOwner(*seed)){
        if(const auto zone=seed->mpeOutputConfiguration();zone && zone->valid() && zone->useMidiMpe)
            config.preparedMpe=zone;
    }
#endif
    if(!seed || !history.empty())seed=sourceWorkerExecutable_.empty()?makePlaybackPlugin(path,sampleRate_,descriptor.preset,origin,sourceBridgeFrames_):makeRemotePlugin(sourceWorkerExecutable_,path,sampleRate_,descriptor.preset,origin,sourceBridgeFrames_);
    if(offline_)seed->setOfflineRender(true);
#ifdef _WIN64
    if(pool && deviceSession && preserveHistory && history.empty() && !offline_ &&
       sourceWorkerExecutable_.empty() && !isolatedSchedulingFlags(*seed)){
        config.directPool=pool;
        if(descriptor.kind=="vst2")config.legacyOwner=directPluginOwner(*instruments_[channel]);
    }
#endif
    const auto budget=liveProgramLatencyBudget(channel,*seed);
    auto session=std::make_unique<LivePluginProgramInput>(std::move(config),std::move(seed),budget);
    PluginInputContinuation initial{origin,{},false,{},0,!preserveHistory};
    initial.deviceSession=deviceSession;
    if(preserveHistory){
        if(restored.accepted.size()!=history.size())throw std::runtime_error("Plugin input acceptance mask does not match its original history");
        for(std::size_t i=0;i<history.size();++i){
            if(restored.accepted[i]){initial.controls.push_back(history[i]);if(deviceSession)initial.inputOrders.push_back(inputOrders[i]);}
            else if(deviceSession)initial.rejectedDeviceControls.push_back({inputOrders[i],history[i]});
        }
    }
    session->prime(initial,renderedFrames_);
    adoptPluginInput(std::move(session),channel,budget);liveHistoryAccepted_=std::move(restored.accepted);return restored.skipped;
}
PluginInputContinuation AudioEngine::capturePluginInputContinuation(std::size_t channel,bool flushQueued){
    if(!livePrograms_ || liveProgramsChannel_!=channel)throw std::invalid_argument("No plugin input session on this track");
    if(flushQueued && (postroll_ || previewPanic_.load(std::memory_order_acquire) || realtimeMidi_->cancel.load(std::memory_order_acquire) || realtimeMidi_->failed.load(std::memory_order_acquire) || realtimeMidi_->blocked.load(std::memory_order_acquire)))
        throw std::runtime_error("Plugin input capture requires an active, healthy session");
    // The control owner has joined the callback and detached its MIDI producer.
    // Preserve the normal timestamp ordering, including future scheduling lead,
    // but do not render/advance the arrangement merely to save an input prefix.
    if(flushQueued)drainPreview(true,true);
    return livePrograms_->captureContinuation();
}
std::optional<PluginProgramInputEpoch::Config> AudioEngine::automaticInputConfig(std::size_t channel)const{
    if(offline_ || sourceWorkerExecutable_.empty() || !sourceOverride_.empty() ||
       channel>=instruments_.size() || channel>=preparedChannels_.size() ||
       channel>=liveProgramOrigins_.size() || !liveProgramOrigins_[channel] || !instruments_[channel] ||
       !isolatedSchedulingFlags(*instruments_[channel]) || hasPreparedProgramSource(channel))return {};
    const auto &descriptor=preparedChannels_[channel];
    if(!isPluginKind(descriptor.kind))return {};
    auto path=cw::pathFromUtf8(descriptor.asset);
    if(path.is_relative())path=sourceRoot_/path;
    return PluginProgramInputEpoch::Config{path,sourceWorkerExecutable_,sampleRate_,descriptor.preset,
                                           *liveProgramOrigins_[channel],sourceBridgeFrames_};
}
bool AudioEngine::startAutomaticPluginInput(std::size_t channel,std::uint64_t deviceSession,
                                             std::unique_ptr<PluginProgramInputEpoch::Preload> preload,bool captureEditor){
    auto config=automaticInputConfig(channel);
    if(!deviceSession || !config)return false;
    auto &source=*instruments_[channel];
    // The first driver event can follow an unreported native preset edit.
    // Both audio callbacks are stopped here. Never read back the editor for
    // mouse preview or a transport change just because an input port exists.
    if(captureEditor)config->origin=captureSuspendedProjectPluginState(source);
    const auto budget=liveProgramLatencyBudget(channel,source);
    PluginInputContinuation initial;
    initial.origin=config->origin;
    initial.deviceSession=deviceSession;
    auto session=std::make_unique<LivePluginProgramInput>(std::move(*config),source,budget);
    session->prime(initial,renderedFrames_,std::move(preload));
    session->pump();
    adoptPluginInput(std::move(session),channel,budget);
    liveProgramOrigins_[channel]=std::move(initial.origin);
    return true;
}
void AudioEngine::primePluginInputContinuation(std::size_t channel,const PluginInputContinuation &snapshot,[[maybe_unused]] DirectPluginPool *pool){
    if(channel>=instruments_.size() || (!isPluginKind(preparedChannels_[channel].kind)))throw std::invalid_argument("Plugin input continuation requires a plugin track");
    (void)planPluginInputContinuation(snapshot);
    const auto &descriptor=preparedChannels_[channel];auto path=sourceOverride_.empty()?cw::pathFromUtf8(descriptor.asset):sourceOverride_;if(path.is_relative())path=sourceRoot_/path;
    auto seed=sourceWorkerExecutable_.empty()?makePlaybackPlugin(path,sampleRate_,descriptor.preset,snapshot.origin,sourceBridgeFrames_):makeRemotePlugin(sourceWorkerExecutable_,path,sampleRate_,descriptor.preset,snapshot.origin,sourceBridgeFrames_);
    if(offline_)seed->setOfflineRender(true);
    const auto budget=liveProgramLatencyBudget(channel,*seed);
    std::optional<std::string> origin{snapshot.origin};
    PluginProgramInputEpoch::Config config{path,sourceWorkerExecutable_,sampleRate_,descriptor.preset,snapshot.origin,sourceBridgeFrames_,0,offline_};
#ifdef _WIN64
    if(pool && snapshot.deviceSession && snapshot.pristine() && !offline_ &&
       sourceWorkerExecutable_.empty() && !isolatedSchedulingFlags(*seed)){
        config.directPool=pool;
        if(descriptor.kind=="vst2")config.legacyOwner=directPluginOwner(*instruments_[channel]);
    }
#endif
    auto session=std::make_unique<LivePluginProgramInput>(std::move(config),std::move(seed),budget);
    session->prime(snapshot,renderedFrames_);
    adoptPluginInput(std::move(session),channel,budget);liveProgramOrigins_[channel].swap(origin);
}
void AudioEngine::adoptPluginInput(std::unique_ptr<LivePluginProgramInput> session,std::size_t channel,std::uint32_t budget){
    // Complete allocations and validation before touching the previous session.
    if(session->latencyFrames()!=budget)throw std::runtime_error("Restored input does not match the prepared track latency budget");
    prepareLiveProgramDelays(channel,*session);
    cancelRealtimeMidi();
    // Device and driver are detached. Old GUI-fallback events for this input
    // track must not replay after its history has already been restored.
    for(auto &held:*livePreview_)if(held.id && held.channel==channel){audioInstruments_[channel]->noteOff(held.id);held={};}
    const auto read=previewRead_.load(std::memory_order_relaxed),write=previewWrite_.load(std::memory_order_relaxed);auto keep=read;
    for(auto at=read;at!=write;at=(at+1)%256)if((*previewQueue_)[at].channel!=channel){(*previewQueue_)[keep]=(*previewQueue_)[at];keep=(keep+1)%256;}else releaseTimelineBatch((*previewQueue_)[at]);
    previewWrite_.store(keep,std::memory_order_release);
    unsigned count=0;
    for(const auto &event:pendingPreviewEvents()){
        if(event.channel!=channel)(*pendingPreview_)[count++]=event;
        else releaseTimelineBatch(event);
    }
    pendingPreviewFirst_=0;
    pendingPreviewCount_=count;
    realtimeMidi_->cancel.store(false,std::memory_order_release);
    realtimeMidi_->failed.store(false,std::memory_order_release);realtimeMidi_->blocked.store(false,std::memory_order_release);realtimeMidi_->queue.takeFailure();
    livePrograms_=std::move(session);liveProgramsChannel_=channel;liveProgramsPrimed_=true;liveHistoryAccepted_.clear();
    inputParameterSinceNs_=std::uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch()).count());
    inputParameterEpoch_.fetch_or(1,std::memory_order_release); // Virtual-keyboard input also accepts host edits without a device port.
}
bool AudioEngine::enqueueMidiInput(const MidiStampedMessage &message) noexcept {
    // The driver uses an empty message to cancel audio after input loss.
    // Ordinary system bytes do not participate in the audition clock.
    const bool driverFailure=!message.packed && !message.timestampNs;
    auto &m=*realtimeMidi_;
    if(!driverFailure){
        const auto decoded=decodeMidi(message.packed);
        if(!decoded || (decoded->isExpressionController() &&
                        !m.receiveExpression.load(std::memory_order_relaxed)))return true;
    }
    if(m.blocked.load(std::memory_order_acquire) || !message.timestampNs || message.timestampNs>UINT64_MAX-m.leadNs){m.failed=true;m.blocked=true;m.cancel=true;return false;}
    auto next=message;next.timestampNs+=m.leadNs;
    if(!m.queue.pushStamped(next)){m.failed=true;m.blocked=true;m.cancel=true;return false;}
    m.received.fetch_add(1,std::memory_order_relaxed);
    return true;
}
void AudioEngine::cancelRealtimeMidi(bool preservePrograms) noexcept {
    if(!preservePrograms){
        inputParameterEpoch_.fetch_add(2,std::memory_order_acq_rel);
        inputParameterEpoch_.fetch_and(~std::uint64_t(1),std::memory_order_acq_rel);
    }
    for(unsigned i=0;i<255 && realtimeMidi_->queue.popStamped();++i){}
    realtimeMidi_->lastGateNs.fill(0);
    realtimeMidi_->lastChannelControlNs.fill(0);
    realtimeMidi_->lastChannelGateNs.fill(0);
    auto events=pendingPreviewEvents();
    const auto end=std::remove_if(events.begin(),events.end(),[](const PreviewEvent &event){return event.expression==6;});
    pendingPreviewCount_=static_cast<unsigned>(end-events.begin());
    if(!pendingPreviewCount_)pendingPreviewFirst_=0;
    realtimeMidi_->performance.releaseNotes([this](MidiAction a){dispatchPreview({a.id|(1ULL<<61),440,0,realtimeMidi_->channel,false});});
    if(livePrograms_ && !preservePrograms)livePrograms_->cancel();
    if(!preservePrograms && realtimeMidi_->channel<tempoAudition_.size() && tempoAudition_[realtimeMidi_->channel])
        tempoAudition_[realtimeMidi_->channel]->cancel(renderedFrames_);
}
void AudioEngine::dispatchRealtimeMidi(std::uint32_t packed,std::uint64_t inputOrder) noexcept {
    auto &m=*realtimeMidi_;const auto decoded=decodeMidi(packed);if(!decoded)return;const auto message=*decoded;
    if(m.performance.ignoresMessage(message))return;
    const auto type=message.status&240;
    if(type>=160 && type<=224 && m.channel<32){
        const auto bit=std::uint32_t(1)<<m.channel;
        const auto *source=audioInstruments_[m.channel];
        if(nativeAuditionMix(source)){
            // MidiPerformance resolves bends and pressure into the live notes
            // below, so the audition snapshot already has their effective values.
            const bool expression=type==160 || type==208 || type==224;
            const bool restorable=expression || (type==192?source->supportsMidiProgramChange():
                type==176 && canRestoreAuditionControl(source,message.key,message.value));
            if(!restorable)untrackedAuditionMask_.fetch_or(bit,std::memory_order_release);
        }
        sourcePreviewControlMask_.fetch_or(bit,std::memory_order_release);
    }
    if((type==176 || type==192) && !m.performance.translatesController(message)){
        const auto targets=m.performance.controllerTargets(message.status&15);
        for(unsigned source=0;source<16;++source)if(targets&(1u<<source)){
            auto *instrument=audioInstruments_[m.channel];
            const bool quiesced=audioSourceQuiesced(m.channel);
            const bool privateInput=livePrograms_ && liveProgramsChannel_==m.channel;
            const bool supported=type==192?
                supportsLiveProgramInput(m.channel) || (!quiesced && instrument->supportsMidiProgramChange()):
                journalsLiveControllerInput(m.channel,source,message.key) ||
                    (quiesced?!privateInput:instrument->supportsMidiController(message.key));
            if(supported)dispatchPreview({inputOrder,0,double(message.value),m.channel,false,type==192?5u:4u,source,message.key});
        }
    }
    m.performance.dispatch(message,[this](MidiAction a){
        const auto hz=realtimeMidi_->keyHz[a.key]*std::exp2(a.pitchCents/1200);
        if(a.on && (!std::isfinite(hz) || hz<=0 || hz>=sampleRate_*.5)){
            realtimeMidi_->rejectedNotes.fetch_add(1,std::memory_order_relaxed);
            return;
        }
        PreviewEvent event{a.id|(1ULL<<61),hz,a.velocity,realtimeMidi_->channel,a.on,0,a.sourceChannel};
        event.mpeMember=realtimeMidi_->performance.isMpeMember(a.sourceChannel);
        dispatchPreview(event);
    },[this](MidiExpression e){
        const auto hz=realtimeMidi_->keyHz[e.key]*std::exp2(e.pitchCents/1200);
        if(e.pitch && (!std::isfinite(hz) || hz<=0 || hz>=sampleRate_*.5))return;
        PreviewEvent event{e.id|(1ULL<<61),hz,e.value,realtimeMidi_->channel,false,e.pitch?3u:(e.brightness?2u:1u)};event.memberValue=e.memberValue;dispatchPreview(event);
    },[this](MidiAction a){
        const bool member=realtimeMidi_->performance.isMpeMember(a.sourceChannel);
        if(member && livePrograms_ && realtimeMidi_->channel==liveProgramsChannel_ && livePrograms_->owns(a.id|(1ULL<<61)))
            if(!livePrograms_->physicalRelease(a.id|(1ULL<<61),renderedFrames_))realtimeMidi_->failed=true;
    },[this](unsigned source,double cents){
        if(livePrograms_ && realtimeMidi_->channel==liveProgramsChannel_)
            if(!livePrograms_->masterPitch(source,cents,renderedFrames_))realtimeMidi_->failed=true;
    },[this](unsigned source,double value,bool brightness){
        if(livePrograms_ && realtimeMidi_->channel==liveProgramsChannel_)
            if(!livePrograms_->masterExpression(source,value,brightness,renderedFrames_))realtimeMidi_->failed=true;
    },[this](unsigned source,unsigned controller,unsigned value){
        if(livePrograms_ && realtimeMidi_->channel==liveProgramsChannel_)
            if(!livePrograms_->controller(source,controller,value,renderedFrames_,0,false))realtimeMidi_->failed=true;
    });
}
void AudioEngine::drainPreview(bool collect,bool flushStopped,unsigned blockFrames) noexcept {
    const auto last=collect?std::exchange(slideHistory_,{}):SlideHistory{};
    if(programSources_)programSources_->advanceManualClock(renderedFrames_);
    if(postroll_){
        cancelRealtimeMidi();
        clearPendingPreview();
        previewPanic_.store(false,std::memory_order_relaxed);
        const auto write=previewWrite_.load(std::memory_order_acquire);
        for(auto at=previewRead_.load(std::memory_order_relaxed);at!=write;at=(at+1)%256)releaseTimelineBatch((*previewQueue_)[at]);
        previewRead_.store(write,std::memory_order_release);
        return;
    }
    if (previewPanic_.exchange(false, std::memory_order_acq_rel)) {
        if(directVst3ShadowEnabled_)for(auto &shadow:directVst3Shadows_)if(shadow)shadow->invalidate();
        if(programSources_)programSources_->panic();
        historyReplayMask_=sf2NoteReplayMask_=0;++renderEpoch_;
        cancelRealtimeMidi();
        clearPendingPreview();
        livePreview_->fill({});
        for(auto &input:tempoAudition_)if(input)input->cancel(renderedFrames_);
        if(sourceTransition_)for(auto &source:sourceTransition_->sources)if(source.previous && !source.previousQuiesced)source.previous->silence();
        for(std::size_t channel=0;channel<instruments_.size();++channel)
            if(!audioSourceQuiesced(channel))audioInstruments_[channel]->silence();
        const auto write=previewWrite_.load(std::memory_order_acquire);
        for(auto at=previewRead_.load(std::memory_order_relaxed);at!=write;at=(at+1)%256)releaseTimelineBatch((*previewQueue_)[at]);
        previewRead_.store(write,std::memory_order_release);
        return;
    }
    if(collect){
        auto read=previewRead_.load(std::memory_order_relaxed);
        auto write=previewWrite_.load(std::memory_order_acquire);
        slideHistory_.retriggerFrames=last.retriggerFrames-std::min(last.retriggerFrames,blockFrames);
        // Only coalesce an uninterrupted pointer glide. A stationary key
        // starts next block, and a release, new click or controller breaks
        // out immediately. Leave ample room for the producer in the ring.
        if(last.sounding && read!=write && (write+256-read)%256<=128 &&
           !flushStopped && blockFrames && blockFrames<=sampleRate_*.012 &&
           !pendingPreviewCount_ && !livePrograms_ && auditionOnly_.load(std::memory_order_relaxed)){
            auto prior=last.sounding;
            auto pressure=last.pressureFrames-std::min(last.pressureFrames,blockFrames);
            bool busy=true;
            const auto channel=(*previewQueue_)[read].channel;
            for(auto i=read;i!=write;){
                const auto &off=(*previewQueue_)[i];
                i=(i+1)%256;
                if(i==write || off.id!=prior || off.on || off.expression || off.timestampNs || off.channel!=channel)break;
                const auto &on=(*previewQueue_)[i];
                if(on.slide==PreviewEvent::Slide::None || on.channel!=channel)break;
                if(on.slide==PreviewEvent::Slide::Key)busy=false;
                if(on.slide==PreviewEvent::Slide::PressureKey)pressure=static_cast<unsigned>(sampleRate_*.120);
                prior=on.id;
                i=(i+1)%256;
                if(i==write){
                    // A brief pressure hold avoids oscillating between rapid
                    // retriggers and overload as old release tails decay.
                    slideHistory_.pressureFrames=pressure;
                    if(prior!=last.pending && (pressure ? last.heldFrames+blockFrames<=sampleRate_*.016
                                                       : busy && !last.heldFrames && blockFrames<=sampleRate_*.008)){
                        slideHistory_.sounding=last.sounding;
                        slideHistory_.pending=prior;
                        slideHistory_.heldFrames=last.heldFrames+blockFrames;
                        write=read;
                    }
                    break;
                }
            }
        }
        while(read!=write){
            const auto e=(*previewQueue_)[read];read=(read+1)%256;
            insertPreview(e);
        }
        previewRead_.store(read,std::memory_order_release);
        for(unsigned i=0;i<255;++i){
            const auto message=realtimeMidi_->queue.popStamped();
            if(!message)break;
            PreviewEvent event{message->inputOrder,0,0,realtimeMidi_->channel,false,6,0,message->packed,message->timestampNs};
            event.midiIngressSequence=++realtimeMidi_->ingressSequence;
            event.midiTargetNs=message->timestampNs;
            const auto type=message->packed&0xf0u;
            const auto channel=message->packed&0x0fu;
            auto &lastControl=realtimeMidi_->lastChannelControlNs[channel];
            auto &lastGate=realtimeMidi_->lastChannelGateNs[channel];
            if(type==0x80u || type==0x90u || type==0xa0u){
                const auto key=(message->packed>>8)&0x7fu;
                auto &previous=realtimeMidi_->lastGateNs[channel*128+key];
                event.timestampNs=previous=std::max({event.timestampNs,previous,lastControl});
                lastGate=std::max(lastGate,event.timestampNs);
            }else{
                // Keep bends, resets and other channel state changes in wire
                // order across frames, including their order relative to keys.
                event.timestampNs=lastControl=std::max({event.timestampNs,lastControl,lastGate});
            }
            insertPreview(event);
        }
        if(realtimeMidi_->queue.takeFailure()){realtimeMidi_->failed=true;realtimeMidi_->blocked=true;realtimeMidi_->cancel=true;}
        if(realtimeMidi_->cancel.exchange(false,std::memory_order_acq_rel))cancelRealtimeMidi();
        if(previewPanic_.load(std::memory_order_acquire)){drainPreview();return;}
    }
    if(!pendingPreviewCount_ || (!flushStopped && nextPreviewFrames(UINT32_MAX)))return;
    const auto pending=pendingPreviewEvents();
    std::size_t due=0,midiCount=0;
    std::array<unsigned,PendingPreviewStorage{}.size()> midiOrder;
    while(due<pending.size() && (flushStopped || !framesUntilPreview(pending[due].timestampNs,UINT32_MAX))){
        if(!flushStopped && pending[due].midiIngressSequence)midiOrder[midiCount++]=static_cast<unsigned>(due);
        ++due;
    }
    // Events clamped or rounded to the same sample must keep the device's
    // wire order. Preserve the existing positions of UI and host events.
    std::sort(midiOrder.begin(),midiOrder.begin()+midiCount,[pending](unsigned a,unsigned b){
        return pending[a].midiIngressSequence<pending[b].midiIngressSequence;
    });
    std::size_t midiIndex=0;
    for(std::size_t i=0;i<due;++i){
        const auto &e=pending[midiCount && pending[i].midiIngressSequence?midiOrder[midiIndex++]:i];
        // Start the new gesture even if its first key is replaced before
        // rendering a sample. It must not inherit a previous drag's density.
        if(blockFrames && (e.id&keyboardPreviewBit) && e.on && !e.expression && e.slide==PreviewEvent::Slide::None)
            slideHistory_.retriggerFrames=0;
        // A fast keyboard glide can cross more than one key before a single
        // sample is rendered. Avoid starting a release tail for a superseded,
        // zero-frame key. Keep single clicks, held releases, repeated keys,
        // timestamped MIDI, controllers and the playback timeline intact.
        if((e.id&keyboardPreviewBit) && e.on && !e.expression && !e.timestampNs &&
           !e.midiIngressSequence && !flushStopped && i+2<due && auditionOnly_.load(std::memory_order_relaxed) &&
           e.channel<preparedChannels_.size() && isPluginKind(preparedChannels_[e.channel].kind)){
            const auto &up=pending[i+1],&next=pending[i+2];
            if(!up.on && !up.expression && !up.timestampNs && !up.midiIngressSequence && up.id==e.id &&
               next.on && !next.expression && !next.timestampNs && !next.midiIngressSequence &&
               next.slide!=PreviewEvent::Slide::None && next.id!=e.id && next.hz!=e.hz &&
               up.channel==e.channel && next.channel==e.channel){
                ++i;
                continue;
            }
        }
        // Count at execution, including previously queued events that became
        // overdue during a delayed callback. Never count the same event twice.
        const auto target=e.midiIngressSequence?e.midiTargetNs:e.timestampNs;
        const auto lateness=!flushStopped && target && target<previewBlockNs_?previewBlockNs_-target:0;
        const bool late=previewDeviceFrameNs_>0?
            static_cast<long double>(lateness)+previewDevicePhaseNs_>previewDeviceFrameNs_*.5L:
            static_cast<long double>(lateness)*previewBlockRate_>5e8L;
        if(late)latePreviewEvents_.fetch_add(1,std::memory_order_relaxed);
        if(e.expression==6){
            auto &m=*realtimeMidi_;m.dispatched.fetch_add(1,std::memory_order_relaxed);
            if(late){m.late.fetch_add(1,std::memory_order_relaxed);m.maxLatenessNs.store(std::max(m.maxLatenessNs.load(std::memory_order_relaxed),lateness),std::memory_order_relaxed);}
        }
        dispatchPreview(e);
        if(e.slide!=PreviewEvent::Slide::None && blockFrames){
            // Queue admission alone is insufficient, especially when a
            // sweep starts above the plugin's playable range.
            if(std::ranges::none_of(*livePreview_,[&](const LivePreview &v){
                return v.id==e.id && v.channel==e.channel && !v.released;
            }))continue;
            slideHistory_.sounding=e.id;
            // A bridged synth can accumulate release tails faster than it
            // renders them while device CPU still looks idle. Count only
            // pointer attacks that survived same-sample coalescing. Four
            // excess attacks at a 16 ms cadence arm the existing short hold.
            auto &burst=slideHistory_.retriggerFrames;
            burst=std::min(static_cast<unsigned>(sampleRate_*.128),burst+static_cast<unsigned>(sampleRate_*.016));
            if(e.slide==PreviewEvent::Slide::PressureKey || burst>=sampleRate_*.064)
                slideHistory_.pressureFrames=static_cast<unsigned>(sampleRate_*.120);
        }
    }
    pendingPreviewFirst_+=static_cast<unsigned>(due);
    pendingPreviewCount_-=static_cast<unsigned>(due);
    if(!pendingPreviewCount_)pendingPreviewFirst_=0;
}
void AudioEngine::dispatchPreview(const PreviewEvent &e) noexcept {
    if(e.channel<directVst3Shadows_.size())
        if(auto &shadow=directVst3Shadows_[e.channel])shadow->invalidate();
    if(e.expression==16){
        if(e.parameterEpoch==playbackGeneration_.load(std::memory_order_acquire) && programSources_ && e.id==programSources_->manualMirrorEpoch(e.channel)){
            const auto &batch=*timelineParameterBatch_;
            for(std::size_t i=0;i<batch.count;++i)if(!programSources_->setManualParameter(e.channel,batch.values[i].first,batch.values[i].second,true)){sourceProcessingError_.store(true,std::memory_order_release);break;}
        }
        releaseTimelineBatch(e);return;
    }
    if(e.expression==14 || e.expression==15){
        if(e.parameterEpoch!=playbackGeneration_.load(std::memory_order_acquire) || !programSources_ || e.id!=programSources_->manualMirrorEpoch(e.channel))return;
        const bool okay=e.expression==14?programSources_->setManualParameter(e.channel,e.controller,e.velocity,e.on):programSources_->setManualRead(e.channel,e.controller,e.on);
        if(!okay)sourceProcessingError_.store(true,std::memory_order_release);return;
    }
    if(e.expression==8 || e.expression==9 || e.expression==10 || e.expression==11 || e.expression==12){
        if(e.parameterEpoch!=inputParameterEpoch_.load(std::memory_order_acquire) || !livePrograms_ || e.channel!=liveProgramsChannel_)return;
        const bool okay=e.expression==11 || e.expression==12?livePrograms_->masterExpression(e.midiChannel,e.velocity,e.expression==12,renderedFrames_):e.expression==8?livePrograms_->masterPitch(e.midiChannel,e.velocity,renderedFrames_):e.expression==10?livePrograms_->controller(e.midiChannel,e.controller,unsigned(e.velocity),renderedFrames_,0,false):!livePrograms_->owns(e.id) || livePrograms_->physicalRelease(e.id,renderedFrames_);
        if(!okay)realtimeMidi_->failed=true;return;
    }
    if(e.expression==7){
        if(e.parameterEpoch!=inputParameterEpoch_.load(std::memory_order_acquire) || !livePrograms_ || e.channel!=liveProgramsChannel_ || realtimeMidi_->cancel.load(std::memory_order_acquire)){
            staleInputParameters_.fetch_add(1,std::memory_order_relaxed);return;
        }
        if(!livePrograms_->parameter(e.controller,e.velocity,renderedFrames_))realtimeMidi_->failed=true;
        return;
    }
    if(e.expression==6){dispatchRealtimeMidi(e.controller,e.id);return;}
    const auto findHeld=[&]{
        return std::find_if(livePreview_->begin(),livePreview_->end(),[&](const auto &v){return v.id && v.id==e.id && v.channel==e.channel;});
    };
    const auto reserveKey=[&](auto held){
        if(held==livePreview_->end())held=std::find_if(livePreview_->begin(),livePreview_->end(),[](const auto &v){return !v.id;});
        if(held==livePreview_->end()){
            realtimeMidi_->rejectedNotes.fetch_add(1,std::memory_order_relaxed);
            previewPanic_.store(true,std::memory_order_release);
            planRejected_.store(true,std::memory_order_release);
        }
        return held;
    };
    const auto rememberKey=[&](LivePreview &key){
        key={e.id,renderedFrames_,e.hz,e.velocity,-1,-1,e.channel};
        key.pitchFrame=renderedFrames_;key.midiChannel=e.midiChannel;key.mpeMember=e.mpeMember;
    };
    bool deferNoteOff=false;
    const auto updateHeld=[&](LivePreview &key){
        if(e.expression==3){
            key.frequencySeconds+=key.hz*double(renderedFrames_-key.pitchFrame)/sampleRate_;
            key.pitchFrame=renderedFrames_;key.hz=e.hz;
        }else if(e.expression==1)key.pressure=e.velocity;
        else if(e.expression==2)key.brightness=e.velocity;
        else if(!e.on){
            const auto &controls=restartPreviewControls_[key.channel];
            const bool native=nativeAuditionMix(audioInstruments_[key.channel]);
            deferNoteOff=key.sostenutoCaptured && !native;
            if(key.sostenutoCaptured || ((native || preparedChannels_[key.channel].kind=="vst3") &&
                                        controls.damper[key.midiChannel]))key.released=true;
            else key={};
        }
    };
    if(livePrograms_ && e.channel==liveProgramsChannel_){
        // A failed request has no selected receiver. Never let its next
        // key fall through to the editable project's original preset.
        if(e.on && !e.expression && livePrograms_->failed()){realtimeMidi_->failed=true;return;}
        if(e.expression==5){if(!livePrograms_->program(e.midiChannel,e.controller,renderedFrames_,e.id))realtimeMidi_->failed=true;return;}
        if(e.expression==4){if(!livePrograms_->controller(e.midiChannel,e.controller,unsigned(e.velocity),renderedFrames_,e.id))realtimeMidi_->failed=true;return;}
        else if(e.on && !e.expression && livePrograms_->selected(e.midiChannel)){
            // Until the first MIDI gesture the roll can audition the original
            // instrument without consuming the receiver prepared for playback.
            const bool rollPreview=(e.id&keyboardPreviewBit) && auditionOnly_.load(std::memory_order_relaxed) &&
                livePrograms_->canAuditionOnOrigin();
            if(!rollPreview){
                if(!livePrograms_->noteOn(e.id,e.midiChannel,e.hz,e.velocity,renderedFrames_,e.mpeMember))
                    realtimeMidi_->failed=true;
                return;
            }
        }
        else if(livePrograms_->owns(e.id)){
            const bool okay=e.expression?livePrograms_->expression(e.id,e.expression==3?0:e.expression,e.expression==3?e.hz:e.velocity,renderedFrames_,e.memberValue):livePrograms_->noteOff(e.id,renderedFrames_);
            if(!okay)realtimeMidi_->failed=true;return;
        }
    }
    if(e.expression==4 && e.channel<instruments_.size() &&
       (e.controller==66 || (e.controller==123 && restartPreviewControls_[e.channel].sostenuto[e.midiChannel])) &&
       preparedChannels_[e.channel].kind=="vst3"){
        sourcePreviewControlMask_.fetch_or(std::uint32_t(1)<<e.channel,std::memory_order_release);
        if(programSources_ && !audioSourceQuiesced(e.channel))programSources_->preview(e.channel);
        // Own the captured gates here. Sending the pedal to a new VST3
        // cannot identify which note-ons belonged to the original capture.
        if(e.controller==66)setRestartPreviewSostenuto(e.channel,e.midiChannel,e.velocity>=64);
        else rememberRestartPreviewControl(e.channel,e.midiChannel,e.controller,unsigned(e.velocity),false);
        return;
    }
    if(audioSourceQuiesced(e.channel)){
        const bool vst3AuditionChannelMode=preparedChannels_[e.channel].kind=="vst3" &&
            (e.controller==120 || e.controller==121 || e.controller==123);
        if(e.expression==4 && (restartPassiveController(e.controller) ||
                               vst3AuditionChannelMode)){
            rememberRestartPreviewControl(e.channel,e.midiChannel,e.controller,unsigned(e.velocity),false);
            return;
        }
        // The GUI owns the suspended plugin. Track pressed keys and released
        // keys still held by audition pedals until handoff.
        if(e.expression>3 || !e.id)return;
        auto held=findHeld();
        if(e.on && !e.expression){
            if(!std::isfinite(e.hz) || e.hz<=0 || e.hz>=sampleRate_*.5 ||
               !std::isfinite(e.velocity) || e.velocity<=0 || e.velocity>1){
                realtimeMidi_->rejectedNotes.fetch_add(1,std::memory_order_relaxed);
                return;
            }
            held=reserveKey(held);
            if(held!=livePreview_->end())rememberKey(*held);
        }else if(held!=livePreview_->end())updateHeld(*held);
        return;
    }
        if (e.channel < instruments_.size()) {
            if(programSources_ && (e.on || e.expression==4 || e.expression==5))programSources_->preview(e.channel);
            if(e.expression==4 || e.expression==5){
                const auto bit=std::uint32_t(1)<<e.channel;
                const auto *source=audioInstruments_[e.channel];
                if(e.expression==4 && nativeAuditionMix(source) &&
                   !canRestoreAuditionControl(source,e.controller,unsigned(e.velocity)))
                    untrackedAuditionMask_.fetch_or(bit,std::memory_order_release);
                sourcePreviewControlMask_.fetch_or(bit,std::memory_order_release);
                if(tempoAudition_[e.channel] && tempoAudition_[e.channel]->enabled()){
                    if(e.expression==5 || !tempoAudition_[e.channel]->controller(e.midiChannel,e.controller,unsigned(e.velocity),renderedFrames_))
                        realtimeMidi_->rejectedNotes.fetch_add(1,std::memory_order_relaxed);
                    return;
                }
                const bool ok=e.expression==5?audioInstruments_[e.channel]->programChange({0,e.midiChannel},e.controller):audioInstruments_[e.channel]->controlChange({0,e.midiChannel},e.controller,unsigned(e.velocity));
                if(!ok)sourceProcessingError_=true;
                else if(nativeAuditionMix(audioInstruments_[e.channel]) ||
                        preparedChannels_[e.channel].kind=="vst3" || hasPreparedProgramSource(e.channel)){
                    rememberRestartPreviewControl(e.channel,e.midiChannel,e.controller,unsigned(e.velocity),e.expression==5);
                    if(e.expression==4 && sourceTransition_ && nativeAuditionMix(source)){
                        const auto &sources=sourceTransition_->sources;
                        const auto fading=std::ranges::find(sources,e.channel,&PlanUpdate::Source::channel);
                        if(fading!=sources.end() && fading->previous && !fading->previousQuiesced &&
                           nativeAuditionMix(fading->previous)){
                            const bool fullControls=fading->sf2AuditionControlsCarried || (sourceTransition_->auditionReplayMask&bit);
                            const bool forward=isAuditionStateController(e.controller) || e.controller==120 ||
                                e.controller==121 || e.controller==123 ||
                                (fullControls && canRestoreAuditionControl(source,e.controller,unsigned(e.velocity)));
                            if(forward && !fading->previous->controlChange({0,e.midiChannel},e.controller,unsigned(e.velocity)))
                                sourceProcessingError_=true;
                        }
                    }
                }
                return;
            }
            if(tempoAudition_[e.channel] && tempoAudition_[e.channel]->enabled()){
                auto &input=*tempoAudition_[e.channel];
                const bool okay=e.expression?input.expression(e.id,e.expression,e.expression==3?e.hz:e.velocity,renderedFrames_):
                    e.on?(position_<=std::uint64_t(INT64_MAX) && input.noteOn(e.id,e.midiChannel,e.hz,e.velocity,renderedFrames_,std::int64_t(position_))):input.noteOff(e.id,renderedFrames_);
                if(!okay)realtimeMidi_->rejectedNotes.fetch_add(1,std::memory_order_relaxed);
                return;
            }
            auto held=findHeld();
            if(e.on && !e.expression){
                held=reserveKey(held);
                if(held==livePreview_->end())return;
            }else if(held!=livePreview_->end())updateHeld(*held);
            auto dispatch=[&](IInstrument &instrument,bool start){
                if(e.expression==3)instrument.setPitch(e.id,e.hz);
                else if(e.expression==1){if(instrument.supportsPressure())instrument.setPressure(e.id,e.velocity);}
                else if(e.expression==2){if(instrument.supportsBrightness())instrument.setBrightness(e.id,e.velocity);}
                else if(e.on){if(start){
                    prepareSamplerPlaybackContext(instrument,e.id,{},std::int64_t(position_),{});
                    const auto output=mpeInputNoteChannel(instrument,e.midiChannel,e.mpeMember);
                    if(!instrument.noteOnWithMidi(e.id,e.hz,e.velocity,{0,output})){
                        // Queue admission is not successful sounding. Keep any
                        // previous same-ID preview intact when a retrigger is
                        // rejected; do not create a phantom held-note entry.
                        realtimeMidi_->rejectedNotes.fetch_add(1,std::memory_order_relaxed);return;
                    }
                    rememberKey(*held);
                }}
                else if(!deferNoteOff)instrument.noteOff(e.id);
            };
            dispatch(*audioInstruments_[e.channel],true);
            if(sourceTransition_ && (sourceTransition_->crossfadeSourceMask()&(std::uint32_t(1)<<e.channel))){
                const auto source=std::find_if(sourceTransition_->sources.begin(),sourceTransition_->sources.end(),[&](const auto &v){return v.channel==e.channel;});
                if(!source->previousQuiesced)dispatch(*source->previous,false); // Only a running old source has a fading key.
            }
        }

}
void AudioEngine::beginCountIn(int bars, int numerator, int denominator) {
    const auto bpm = plan_.tempo.bpmAt(plan_.tempo.beatAt(double(position_) / sampleRate_));
    countIn_.prepare(sampleRate_, bars, bpm, numerator, denominator);
    countInRemaining_.store(countIn_.remaining(), std::memory_order_relaxed);
}
void AudioEngine::prefetchSources(unsigned callbackFrames){
    if(!streamingSources_)return;
    std::array<SamplerInstrument *,32> tempoSources{};
    struct PublishScoreOnsets {
        const std::array<SamplerInstrument *,32> &sources;
        ~PublishScoreOnsets(){for(auto *source:sources)if(source)source->flushScoreTempoOnsets();}
    } publish{tempoSources};
    std::uint32_t streamPrefetchMask=0;
    const auto looping=loopEnabled();
    if(!looping)for(auto &round:loopTempoPrefetch_)round.key.reset();
    const auto loopEnd=looping?plan_.loopEnd:UINT64_MAX;
    if(loopEnd<prefetchLoopEnd_ && prefetchEvent_>event_ &&
       plan_.events[prefetchEvent_-1].frame>=loopEnd){
        // Enabling the loop invalidates linearly queued score onsets past its
        // end. Revisit that suffix when linear playback becomes reachable.
        const auto end=plan_.events.begin()+prefetchEvent_;
        const auto first=std::lower_bound(plan_.events.begin()+event_,end,loopEnd,
            [](const PlaybackEvent &event,auto frame){return event.frame<frame;});
        prefetchEvent_=std::size_t(first-plan_.events.begin());
        for(auto &pending:pendingTempoPrefetch_)
            if(pending && *pending>=prefetchEvent_)pending.reset();
    }
    prefetchLoopEnd_=loopEnd;
    const auto horizon=position_+std::uint64_t(sampleRate_);
    const auto inWindow=[&](const PlaybackEvent &event){
        return event.frame<=horizon && (!looping || event.frame<plan_.loopEnd);
    };
    const auto isOnset=[](const PlaybackEvent &event){return event.on && !event.pitch && !event.expression;};
    for(std::size_t channel=0;channel<instruments_.size();++channel){
        auto *sampler=advanceSamplerTempoPlayback(*audioInstruments_[channel],loopOffset_,std::int64_t(position_),
            tempoTrackRevisions_[channel],tempoAuditionRevision_,looping,loopEnd);
        tempoSources[channel]=sampler;
        if(!sampler && audioInstruments_[channel]->usesStreaming())streamPrefetchMask|=std::uint32_t(1)<<channel;
        auto &pending=pendingTempoPrefetch_[channel];
        if(!pending)continue;

        // Retry the first rejected onset before submitting later onsets on
        // this source. Other sources and disk prefetch keep their own progress.
        const auto first=std::max(*pending,event_);
        pending.reset();
        if(!sampler)continue;
        for(auto i=first;i<prefetchEvent_;++i){
            const auto &event=plan_.events[i];
            if(event.channel!=channel || !isSamplerTempoPreparationEvent(event))continue;
            if(!inWindow(event) || requestSamplerTempoPlayback(*sampler,event,event.frame,sampleRate_,loopOffset_)==TempoOnsetRequest::Full){
                pending=i;
                break;
            }
        }
    }
    while(prefetchEvent_<plan_.events.size() && inWindow(plan_.events[prefetchEvent_])){
        const auto index=prefetchEvent_++;
        const auto &event=plan_.events[index];
        if(!isSamplerTempoPreparationEvent(event))continue;
        if(isOnset(event) && (streamPrefetchMask&(std::uint32_t(1)<<event.channel)))
            audioInstruments_[event.channel]->prefetchNoteWithHistory(event.hz,event.historyAt(event.frame,sampleRate_));
        auto &pending=pendingTempoPrefetch_[event.channel];
        auto *sampler=tempoSources[event.channel];
        if(sampler && !pending &&
           requestSamplerTempoPlayback(*sampler,event,event.frame,sampleRate_,loopOffset_)==TempoOnsetRequest::Full)
            pending=index;
    }
    const bool streamPrefetch=streamPrefetchMask!=0;
    if(looping && plan_.loopEnd>plan_.loopStart && horizon>=plan_.loopEnd){
        // A seek past the loop end wraps from the actual cursor, including
        // the overshoot, just as the audio owner's restart does.
        const auto wrapFrame=std::max(position_,plan_.loopEnd);
        const auto firstCycle=loopOffset_+(wrapFrame-plan_.loopStart);
        std::uint32_t tempoTrackMask=0;
        for(std::size_t ch=0;ch<instruments_.size();++ch){
            if(!tempoSources[ch])continue;
            const auto pending=pendingTempoPrefetch_[ch];
            if(pending && inWindow(plan_.events[*pending]))continue;
            tempoTrackMask|=std::uint32_t(1)<<ch;
        }
        if(!tempoTrackMask && !streamPrefetch)return;
        // Each cycle's held notes precede its timeline events. The
        // exclusive loop end keeps unrelated work out of the preparation pool.
        const auto held=plan_.loopHeld.size();
        const auto length=plan_.loopEnd-plan_.loopStart;
        const auto lastFrame=plan_.loopStart+std::min(length-1,std::uint64_t(sampleRate_));
        const auto begin=plan_.events.begin()+plan_.loopEvent;
        const auto end=std::upper_bound(begin,plan_.events.end(),lastFrame,
            [](auto frame,const PlaybackEvent &event){return frame<event.frame;});
        const auto count=held+std::size_t(end-begin);
        // A wider callback can cross several seams before the worker gets
        // another turn. Look ahead two blocks, with bounded cycle cursors.
        const auto shortLoopLookaheadFrames=std::min(std::uint64_t(sampleRate_),
            std::max<std::uint64_t>(512,2ull*callbackFrames));
        for(std::size_t round=0;round<loopTempoPrefetch_.size();++round){
            const auto elapsed=wrapFrame-position_+round*length;
            if(round && (!tempoTrackMask || elapsed>=shortLoopLookaheadFrames))break;
            const auto iteration=firstCycle+round*length;
            auto &cursor=loopTempoPrefetch_[(iteration/length)%loopTempoPrefetch_.size()];
            const auto key=std::pair{renderEpoch_,iteration};
            if(cursor.key!=key){cursor.key=key;cursor.offsets.fill(0);}
            const bool prefetchSamples=round==0 && streamPrefetch;
            const auto localHorizon=plan_.loopStart+std::min(length-1,
                round?shortLoopLookaheadFrames-elapsed-1:horizon-wrapFrame);
            const auto tempoEnd=std::upper_bound(begin,end,localHorizon,
                [](auto frame,const PlaybackEvent &event){return frame<event.frame;});
            const auto tempoCount=held+std::size_t(tempoEnd-begin);
            auto first=prefetchSamples?std::size_t(0):SIZE_MAX;
            auto remaining=tempoTrackMask;
            for(std::size_t ch=0;ch<instruments_.size();++ch){
                const auto bit=std::uint32_t(1)<<ch;
                if(!(remaining&bit))continue;
                if(cursor.offsets[ch]>=tempoCount){remaining&=~bit;continue;}
                first=std::min(first,cursor.offsets[ch]);
            }
            const auto scanCount=prefetchSamples?count:tempoCount;
            for(auto i=first;i<scanCount && (remaining || prefetchSamples);++i){
                const auto &event=i<held?plan_.loopHeld[i]:begin[i-held];
                if(i>=held && !isSamplerTempoPreparationEvent(event))continue;
                const auto at=i<held?plan_.loopStart:event.frame;
                if(auto *sampler=tempoSources[event.channel]){
                    const auto bit=std::uint32_t(1)<<event.channel;
                    if(!(remaining&bit) || i<cursor.offsets[event.channel] || i>=tempoCount)continue;
                    if(requestSamplerTempoPlayback(*sampler,event,at,sampleRate_,iteration)==TempoOnsetRequest::Full){
                        cursor.offsets[event.channel]=i;
                        remaining&=~bit;
                        tempoTrackMask&=~bit;
                    }
                }else if(prefetchSamples && isOnset(event) && (streamPrefetchMask&(std::uint32_t(1)<<event.channel))){
                    audioInstruments_[event.channel]->prefetchNoteWithHistory(event.hz,event.historyAt(at,sampleRate_));
                }
            }
            for(std::size_t ch=0;remaining;++ch){
                const auto bit=std::uint32_t(1)<<ch;
                if(remaining&bit){cursor.offsets[ch]=tempoCount==count?SIZE_MAX:tempoCount;remaining&=~bit;}
            }
        }
    }
}
void AudioEngine::beginPostroll() noexcept {
    if(postroll_)return;
    postroll_=true;livePreview_->fill({});
    if(effectBypasses_)effectBypasses_->postrollStart=renderedFrames_;
    if(programSources_)programSources_->postroll();
    if(sourceTransition_)for(auto &source:sourceTransition_->sources)if(source.previous && !source.previousQuiesced)source.previous->releaseAllNotes();
    loopMode_.fetch_and(~std::uint64_t{1},std::memory_order_relaxed);
    countIn_.reset();countInRemaining_.store(0,std::memory_order_relaxed);
    for(std::size_t channel=0;channel<instruments_.size();++channel)
        if(!audioSourceQuiesced(channel))audioInstruments_[channel]->releaseAllNotes();
    ++renderEpoch_;publishRenderCursor(0,cursorRunning_);
}
void AudioEngine::setInputMonitor(bool enabled,int route,double gainDb) noexcept {
    if(!std::isfinite(gainDb))gainDb=-12;
    monitorRoute_.store(route>=0 && route<33?route:0,std::memory_order_relaxed);
    monitorGain_.store(float(std::pow(10.,std::clamp(gainDb,-60.,12.)/20.)),std::memory_order_relaxed);
    monitorEnabled_.store(enabled,std::memory_order_relaxed);
}
void AudioEngine::publishChannelPeaks(std::uint32_t frames) noexcept {
    const float decay=float(std::exp(-double(frames)/(.08*sampleRate_)));
    for(std::size_t i=0;i<channelPeaks_.size();++i){
        const float tail=channelPeaks_[i].load(std::memory_order_relaxed)*decay;
        const float value=std::max(callbackChannelPeaks_[i],tail);
        channelPeaks_[i].store(value>=.0001f?value:0.f,std::memory_order_relaxed);
    }
}
void AudioEngine::processInputAt(const float *input,unsigned channels,float *output,std::uint32_t frames,
                                   std::uint64_t ns,PreviewClockBlock previewClock,
                                   std::atomic<bool> *deviceMixReady,bool shortPeriodSources) noexcept {
    // Keep entire small device requests serial. A short final fragment
    // of a larger request can still use the compensated output.
    deviceMixReady_=frames>=64 && !offline_?deviceMixReady:nullptr;
    deviceBlockEnd_=deviceMixReady_?output+2*frames:nullptr;
    callbackInput_=(channels==1 || channels==2)?input:nullptr;
    callbackInputChannels_=channels==2?2:1;callbackInputCursor_=0;
    renderingTracks_=0;
    callbackChannelPeaks_.fill(0);
#ifdef CW_WIN64_PLUGIN_CONTEXT
    const auto lanes=shortPeriodSources && deviceMixReady_ && !callbackInput_?
        std::min(2u,directWorkerCount_):0u;
    for(unsigned i=0;i<lanes;++i)directWorkers_[i]->shortPeriod(true);
#else
    (void)shortPeriodSources;
#endif
    processAt(output,frames,ns,previewClock);
#ifdef CW_WIN64_PLUGIN_CONTEXT
    for(unsigned i=0;i<lanes;++i)directWorkers_[i]->shortPeriod(false);
#endif
    deviceMixReady_=nullptr;
    deviceBlockEnd_=nullptr;
    publishChannelPeaks(frames);
    processingTracks_.store(std::popcount(renderingTracks_),std::memory_order_relaxed);
    callbackInput_=nullptr;callbackInputChannels_=0;callbackInputCursor_=0;
}
double PlaybackPlanUpdate::Voice::valueAt(unsigned lane,std::uint64_t frame,double fallback) const noexcept {
    const auto lookup=[frame,fallback](const auto &points,auto field){
        const auto next=std::upper_bound(points.begin(),points.end(),frame,[](auto f,const auto &e){return f<e.frame;});
        return next==points.begin()?fallback:(*(next-1)).*field;
    };
    return lane==0?lookup(pitches,&PlaybackPitchPoint::hz):lookup(expression(lane),&PlaybackEvent::expressionValue);
}
static std::int64_t expressionStampAt(const PlaybackPlanUpdate::Voice &voice,unsigned lane,std::uint64_t frame) noexcept {
    const auto &points=voice.expression(lane);const auto next=std::upper_bound(points.begin(),points.end(),frame,[](auto f,const auto &e){return f<e.frame;});if(next==points.begin())return std::int64_t(voice.on.frame);const auto &e=*(next-1);return e.expressionFrame==INT64_MIN?std::int64_t(e.frame):e.expressionFrame;
}
NotePlaybackHistory PlaybackPlanUpdate::Voice::historyAt(std::uint64_t frame,double rate) const noexcept {
    const auto &points=pitches;const auto next=std::upper_bound(points.begin(),points.end(),frame,[](auto f,const auto &e){return f<e.frame;});
    if(next==points.begin())return on.historyAt(frame,rate);
    return (next-1)->historyAt(frame,rate);
}
void AudioEngine::dispatchPlaybackEvent(const PlaybackEvent &e){
    if(programSources_ && programSources_->source(e.channel))return;
    auto &instrument=*audioInstruments_[e.channel];
    if(audioSourceQuiesced(e.channel) || instrument.processingSuspendedForRestart())return;
    if(e.expression)dispatchExpression(instrument,e);
    else if(e.pitch)dispatchSamplerTempoPitch(instrument,e,sampleRate_,loopOffset_);
    else if(!e.on)instrument.noteOff(e.id);
    else {const bool started=restorePlaybackNote(instrument,e,e.frame,sampleRate_,loopOffset_);
        if(!started && offline_ && failedHostPitchStart(instrument))sourceProcessingError_=true;
        // A one-shot may have naturally finished before the source trim. There
        // is no newly created voice to hold; instrument processing errors remain
        // reported through takeProcessingError(), as for ordinary Note On.
        if(started && (e.midiReleased || e.midiSostenuto) && !instrument.restoreMidiNoteState(e.id,e.midiReleased,e.midiSostenuto))sourceProcessingError_=true;
    }
}
void AudioEngine::dispatchMidiEvent(const RenderPlan::MidiEvent &event){
    // Controller checkpoints will replay this event on the replacement.
    // Once quiescence is acknowledged the GUI owner can capture the old DSP.
    if(audioSourceQuiesced(event.channel) || (programSources_ && programSources_->source(event.channel)))return;
    auto &instrument=*audioInstruments_[event.channel];
    if(!instrument.processingSuspendedForRestart() && !dispatchMidiPlayback(instrument,plan_,event) &&
       !rejectedDuringRestart(instrument,offline_))sourceProcessingError_.store(true,std::memory_order_release);
}
void AudioEngine::restoreMidiNotes(const std::vector<PlaybackEvent> &notes,const std::vector<RenderPlan::MidiSnapshot> &contexts,std::uint64_t at){
    auto skip=[&](std::size_t c){return audioSourceQuiesced(c) ||
        (programSources_ && programSources_->source(c)) ||
        audioInstruments_[c]->processingSuspendedForRestart();};
    // Sostenuto captures only notes already down when pressed. Restore that subset
    // first; then press the pedal and restore notes played after the original press.
    for(const auto &context:contexts)if(!skip(context.channel) && context.sostenuto>=64)audioInstruments_[context.channel]->controlChange(context.address,66,0);
    auto start=[&](const PlaybackEvent &event){if(skip(event.channel))return;auto &instrument=*audioInstruments_[event.channel];
        if(!restorePlaybackNote(instrument,event,at,sampleRate_,loopOffset_) &&
           offline_ && failedHostPitchStart(instrument))sourceProcessingError_=true;
        restoreExpressions(instrument,event);
    };
    for(const auto &event:notes)if(event.midiSostenuto)start(event);
    for(const auto &context:contexts)if(!skip(context.channel) && context.sostenuto>=64)audioInstruments_[context.channel]->controlChange(context.address,66,context.sostenuto);
    for(const auto &event:notes)if(!event.midiSostenuto)start(event);
    for(const auto &event:notes)if(!skip(event.channel) && event.midiReleased)audioInstruments_[event.channel]->noteOff(event.id);
}
bool AudioEngine::collectPlaybackDeltas(const PlanUpdate &update,std::size_t &count) noexcept {
    // Query only changed intervals touching this cursor; all storage was built by the worker.
    auto &hits=*liveEditScratch_;count=0;
    const auto &nodes=update.intervals;
    auto query=[&](auto &&self,std::size_t first,std::size_t last)->bool{
        if(first==last)return true;
        const auto mid=first+(last-first)/2;const auto &node=nodes[mid];
        if(node.maxEnd<=position_)return true;
        if(!self(self,first,mid))return false;
        if(node.start>position_)return true;
        if(node.end>position_){if(count==hits.size())return false;hits[count++]=node.delta;}
        return self(self,mid+1,last);
    };
    if(!query(query,0,nodes.size()))return false;
    std::sort(hits.begin(),hits.begin()+count);
    count=std::unique(hits.begin(),hits.begin()+count)-hits.begin();
    if(count>4096)return false; // Reject before sending any event; never partially apply a batch.
    return true;
}
bool AudioEngine::cursorConsumed() const noexcept {
    if(loopEnabled() && plan_.loopEnd>plan_.loopStart && position_>=plan_.loopEnd)return false;
    return event_==std::upper_bound(plan_.events.begin(),plan_.events.end(),position_,[](auto at,const auto &e){return at<e.frame;})-plan_.events.begin() && midiEvent_==std::upper_bound(plan_.midiEvents.begin(),plan_.midiEvents.end(),position_,[](auto at,const auto &e){return at<e.frame;})-plan_.midiEvents.begin();
}
bool AudioEngine::prepareMidiControlBatch(const PlanUpdate &update) noexcept {
    std::size_t count=0;const auto &lines=update.controlTimelines;auto &set=*controlIndexSet_;set.fill(SIZE_MAX);
    auto insert=[&](std::size_t index){if(index==SIZE_MAX)return true;auto slot=(index*std::size_t(11400714819323198485ull))&8191;for(;;){if(set[slot]==index)return true;if(set[slot]==SIZE_MAX){if(count==4096)return false;set[slot]=index;(*liveEditScratch_)[count++]=index;return true;}slot=(slot+1)&8191;}};
    auto find=[&](std::size_t channel,MidiControlAddress address){const auto key=std::tuple{channel,address.context,address.channel};const auto it=std::lower_bound(update.controlLookup.begin(),update.controlLookup.end(),key,[&](auto i,const auto &key){const auto &v=lines[i];return std::tuple{v.channel,v.address.context,v.address.channel}<key;});if(it==update.controlLookup.end())return SIZE_MAX;const auto i=*it;const auto &v=lines[i];return std::tuple{v.channel,v.address.context,v.address.channel}==key?i:SIZE_MAX;};
    auto query=[&](auto &&self,std::size_t first,std::size_t last)->bool{
        if(first==last)return true;const auto mid=first+(last-first)/2;const auto &v=lines[mid];if(v.maxEnd<=position_)return true;
        if(!self(self,first,mid))return false;if(v.start>position_)return true;
        if(position_<v.end && (update.midiControlMask&(std::uint32_t(1)<<v.channel)) && !insert(mid))return false;
        return self(self,mid+1,last);
    };if(!query(query,0,lines.size()))return false;
    // Released notes in this pass may no longer appear in the score interval
    // tree. Look up their immutable musical scope directly. Older SF2 tails
    // own the actual previous pass's controls, not the newly compiled plan.
    for(std::size_t channel=0;channel<instruments_.size();++channel)if(update.midiControlMask&(std::uint32_t(1)<<channel)){
        const auto n=audioInstruments_[channel]->playbackVoices(*playbackVoiceScratch_);if(n>playbackVoiceScratch_->size())return false;
        const bool sf2=dynamic_cast<Sf2Instrument *>(audioInstruments_[channel])!=nullptr;
        for(std::size_t i=0;i<n;++i){
            const auto &v=(*playbackVoiceScratch_)[i];
            if(sf2 && v.playback.iteration<loopOffset_)continue;
            if(!insert(find(channel,{v.playback.scope,v.address.channel})) || !insert(find(channel,v.address)) ||
               !insert(find(channel,{UINT64_MAX,v.address.channel})))return false;
        }
    }
    midiControlEditOffsets_.fill(0);for(std::size_t i=0;i<count;++i)++midiControlEditOffsets_[lines[(*liveEditScratch_)[i]].channel+1];
    for(unsigned i=1;i<33;++i)midiControlEditOffsets_[i]+=midiControlEditOffsets_[i-1];auto next=midiControlEditOffsets_;
    const bool inclusive=!update.linearProgramReplacement && cursorConsumed();
    for(std::size_t i=0;i<count;++i){const auto &v=lines[(*liveEditScratch_)[i]];const auto snapshot=v.snapshot(position_,inclusive);(*midiControlEdits_)[next[v.channel]++]={v.address,snapshot.state,snapshot.pressureReset,snapshot.brightnessReset};}
    for(std::size_t channel=0;channel<instruments_.size();++channel){const auto first=midiControlEditOffsets_[channel],last=midiControlEditOffsets_[channel+1];if(first!=last && !(update.sf2Restore && (update.sf2Restore->mask()&(std::uint32_t(1)<<channel))) && !audioInstruments_[channel]->prepareMidiControlEdits(std::span<const MidiControlEdit>(midiControlEdits_->data()+first,last-first)))return false;}
    playbackTailOffsets_.fill(0);std::size_t tailCount=0;
    for(std::size_t channel=0;channel<instruments_.size();++channel){playbackTailOffsets_[channel]=tailCount;if(update.midiControlMask&(std::uint32_t(1)<<channel)){
        const auto n=audioInstruments_[channel]->playbackVoices(*playbackVoiceScratch_);if(n>playbackVoiceScratch_->size())return false;
        const bool sf2=dynamic_cast<Sf2Instrument *>(audioInstruments_[channel])!=nullptr;
        for(std::size_t i=0;i<n;++i){
            const auto &v=(*playbackVoiceScratch_)[i];
            const bool previous=v.playback.iteration<loopOffset_;
            // An explicitly prepared historical donor replaces its exact
            // receiver instance in the native transaction, independently of
            // ordinary snapshots for the current pass.
            if(previous && sf2)continue;
            // A deleted scope has no new controller state. Its release uses
            // cached gain/expression, exactly as when a clip ends normally.
            if(std::binary_search(update.removedControlScopes.begin(),update.removedControlScopes.end(),v.playback.scope))continue;
            if(tailCount==4096)return false;
            if(update.sf2Restore && (update.requiredSf2RepeatRestore&(std::uint32_t(1)<<channel)) &&
               v.playback.iteration==loopOffset_){
                const auto delta=std::lower_bound(update.deltas.begin(),update.deltas.end(),v.id,
                    [](const auto &d,auto id){return d.id<id;});
                if(delta!=update.deltas.end() && delta->id==v.id && delta->retireSf2Voice &&
                   delta->before.on.playback.scope==v.playback.scope &&
                   (!delta->after.on.id || delta->after.on.frame>position_ ||
                    (delta->after.on.frame==position_ && !inclusive))){
                    auto &tail=(*playbackTailEdits_)[tailCount++];
                    tail={};tail.id=v.id;tail.instance=v.instance;tail.address=v.address;tail.fadeOut=true;
                    continue;
                }
            }
            const auto at=previous?plan_.loopEnd:position_;
            const bool consumed=!previous && inclusive;
            const auto scoped=find(channel,{v.playback.scope,v.address.channel});MidiControlSnapshot s;if(scoped!=SIZE_MAX)s=lines[scoped].snapshot(at,consumed);const bool killed=v.playback.originFrame<s.killFrame || v.playback.sourceBeat<s.prefixKillBeat;
            MidiControlAddress address{v.playback.scope,v.address.channel};if(s.tail.empty()){address.context=UINT64_MAX;const auto unscoped=find(channel,address);s=unscoped==SIZE_MAX?MidiControlSnapshot{}:lines[unscoped].snapshot(at,consumed);}
            (*playbackTailEdits_)[tailCount++]={v.id,v.instance,address,s.tail,!previous && !s.state.empty(),killed,s.pressureReset,s.brightnessReset};
        }
        const auto first=playbackTailOffsets_[channel];if(!(update.sf2Restore && (update.sf2Restore->mask()&(std::uint32_t(1)<<channel))) && !audioInstruments_[channel]->preparePlaybackTailEdits(std::span<const PlaybackTailEdit>(playbackTailEdits_->data()+first,tailCount-first)))return false;
    }}playbackTailOffsets_[instruments_.size()]=tailCount;return true;
}
void AudioEngine::applyPlaybackTailBatch(std::uint32_t skipMask) noexcept {
    for(std::size_t channel=0;channel<instruments_.size();++channel){if(skipMask&(std::uint32_t(1)<<channel))continue;const auto first=playbackTailOffsets_[channel],last=playbackTailOffsets_[channel+1];if(first!=last)audioInstruments_[channel]->applyPlaybackTailEdits(std::span<const PlaybackTailEdit>(playbackTailEdits_->data()+first,last-first));}
}

void AudioEngine::applyMidiControlBatch(std::uint32_t skipMask) noexcept {
    for(std::size_t channel=0;channel<instruments_.size();++channel){if(skipMask&(std::uint32_t(1)<<channel))continue;const auto first=midiControlEditOffsets_[channel],last=midiControlEditOffsets_[channel+1];if(first!=last)audioInstruments_[channel]->applyMidiControlEdits(std::span<const MidiControlEdit>(midiControlEdits_->data()+first,last-first));}
}
NoteReadiness AudioEngine::prepareMidiVoiceBatch(const PlanUpdate &update) noexcept {
    std::size_t count=0;if(!collectPlaybackDeltas(update,count))return NoteReadiness::Failed;
    midiVoiceEditOffsets_.fill(0);
    for(std::size_t i=0;i<count;++i){const auto &d=update.deltas[(*liveEditScratch_)[i]];if(!d.midiGateEdit)continue;const auto channel=d.after.on.id?d.after.on.channel:d.before.on.channel;++midiVoiceEditOffsets_[channel+1];}
    for(unsigned i=1;i<33;++i)midiVoiceEditOffsets_[i]+=midiVoiceEditOffsets_[i-1];auto next=midiVoiceEditOffsets_;
    const bool inclusive=!update.linearProgramReplacement && cursorConsumed();
    for(std::size_t i=0;i<count;++i){const auto &d=update.deltas[(*liveEditScratch_)[i]];if(!d.midiGateEdit)continue;const auto &a=d.before,&b=d.after;const auto channel=b.on.id?b.on.channel:a.on.channel;auto &e=(*midiVoiceEdits_)[next[channel]++];e={};e.id=d.id;e.before=midiGateAt(a.gates,position_,inclusive);e.after=midiGateAt(b.gates,position_,inclusive);
        e.preserve=a.on.id && b.on.id && a.on.channel==b.on.channel && a.on.frame==b.on.frame && a.on.elapsedSeconds==b.on.elapsedSeconds && a.on.sampleOffsetSeconds==b.on.sampleOffsetSeconds && (a.on.midi==b.on.midi || (update.midiControlMask&(std::uint32_t(1)<<channel))) && a.on.mpeMember==b.on.mpeMember && a.on.midiProgram==b.on.midiProgram && a.on.pluginProgramReceiver==b.on.pluginProgramReceiver && a.on.captureOrder==b.on.captureOrder;
        if(b.on.id){e.playback=b.on.playback;e.playback.iteration=loopOffset_;e.address={b.on.midi.context,mpeInputNoteChannel(*audioInstruments_[channel],b.on.midi.channel,b.on.mpeMember)};e.velocity=b.on.velocity;e.velocityChanged=!a.on.id || a.on.velocity!=b.on.velocity;e.pan=b.on.pan;e.pitch=true;if(e.after.active){
            // The prepared SF2 state leaves an unconsumed bend for normal event dispatch.
            const bool usePreparedPrefix=update.sf2Restore &&
                (update.sf2Restore->mask()&(std::uint32_t(1)<<channel)) && !inclusive;
            const auto pitchFrame=usePreparedPrefix && position_?position_-1:position_;
            e.hz=b.valueAt(0,pitchFrame,b.on.hz);
            e.volume=b.valueAt(3,position_,1.);
            e.history=b.historyAt(position_,sampleRate_);
            if(pitchFrame!=position_){
                const auto boundary=[&](const auto &voice,MidiVoiceEdit::Boundary &target){
                    const auto hz=voice.valueAt(0,position_,voice.on.hz);
                    if(hz!=voice.valueAt(0,pitchFrame,voice.on.hz))target.hz=hz;
                    for(unsigned lane=1;lane<=2;++lane){
                        const auto &points=voice.expression(lane);
                        const auto end=std::upper_bound(points.begin(),points.end(),position_,
                            [](auto at,const auto &event){return at<event.frame;});
                        if(end==points.begin() || (end-1)->frame!=position_)continue;
                        const auto &event=*(end-1);
                        target.expression[lane-1]=int(std::lround(event.expressionValue*127));
                        target.stamp[lane-1]=event.expressionFrame==INT64_MIN?std::int64_t(position_):event.expressionFrame;
                    }
                };
                boundary(b,e.newBoundary);
                if(e.before.active)boundary(a,e.oldBoundary);
            }
        }}
    }
    bool ready=true;for(std::size_t channel=0;channel<instruments_.size();++channel){const auto first=midiVoiceEditOffsets_[channel],last=midiVoiceEditOffsets_[channel+1];if(first==last || (update.sf2Restore && (update.sf2Restore->mask()&(std::uint32_t(1)<<channel))))continue;const auto status=audioInstruments_[channel]->prepareMidiVoiceEdits(std::span<const MidiVoiceEdit>(midiVoiceEdits_->data()+first,last-first));if(status==NoteReadiness::Failed)return status;ready&=status!=NoteReadiness::Pending;}
    return ready?NoteReadiness::Ready:NoteReadiness::Pending;
}
void AudioEngine::applyMidiVoiceBatch(std::uint32_t skipMask) noexcept {
    for(std::size_t channel=0;channel<instruments_.size();++channel){if(skipMask&(std::uint32_t(1)<<channel))continue;const auto first=midiVoiceEditOffsets_[channel],last=midiVoiceEditOffsets_[channel+1];if(first!=last)audioInstruments_[channel]->applyMidiVoiceEdits(std::span<const MidiVoiceEdit>(midiVoiceEdits_->data()+first,last-first));}
}
NoteReadiness AudioEngine::midiPitchReadiness(const PlanUpdate &update) noexcept {
    std::size_t count=0;if(!collectPlaybackDeltas(update,count))return NoteReadiness::Failed;
    bool ready=true;
    for(std::size_t i=0;i<count;++i){const auto &d=update.deltas[(*liveEditScratch_)[i]];if(!d.midiPitchOnly)continue;
        const auto status=audioInstruments_[d.after.on.channel]->midiPitchRetargetReadiness(d.id,d.after.valueAt(0,position_,d.after.on.hz));
        if(status==PitchRetargetReadiness::Unsupported)return NoteReadiness::Failed;
        ready&=status!=PitchRetargetReadiness::Pending;
    }
    return ready?NoteReadiness::Ready:NoteReadiness::Pending;
}
bool AudioEngine::retargetMidiPlayback(PlanUpdate &update) noexcept {
    std::size_t count=0;if(!collectPlaybackDeltas(update,count))return false;
    std::array<bool,4096> active{};
    // Validate the whole batch before changing any voice. No voice is started,
    // stopped, reassigned or given a new envelope on this path.
    for(std::size_t i=0;i<count;++i){const auto &d=update.deltas[(*liveEditScratch_)[i]];if(!d.midiPitchOnly)continue;
        auto &source=*audioInstruments_[d.after.on.channel];const auto hz=d.after.valueAt(0,position_,d.after.on.hz);
        const auto status=source.midiPitchRetargetReadiness(d.id,hz);
        if(status==PitchRetargetReadiness::Unsupported || status==PitchRetargetReadiness::Pending)return false;
        active[i]=status==PitchRetargetReadiness::Ready;
    }
    for(std::size_t i=0;i<count;++i){const auto &d=update.deltas[(*liveEditScratch_)[i]];if(!d.midiPitchOnly || !active[i])continue;
        const auto channel=d.after.on.channel;
        auto &source=*audioInstruments_[channel];const auto hz=d.after.valueAt(0,position_,d.after.on.hz);
        source.setPitch(d.id,hz);
        if(sf2RecordingLoopStart_ && sf2RecordingLoopStart_->opening.transportIteration==loopOffset_ &&
           (sf2RecordingLoopStart_->opening.noteReplayMask&(std::uint32_t(1)<<channel))){
            if(update.sf2LoopPitchCount<update.sf2LoopPitchRetargets.size())
                update.sf2LoopPitchRetargets[update.sf2LoopPitchCount++]={d.id,hz,channel};
            else update.sf2LoopPitchOverflow|=std::uint32_t(1)<<channel;
        }
    }
    return true;
}
static bool dispatchSourceOnsetAtBoundary(const PlaybackPlanUpdate &update,const PlaybackPlanUpdate::Delta &delta,
                                         std::uint64_t frame) noexcept {
    const auto &on=delta.after.on;
    return update.sourceOnsetBoundary && update.safeUntil==frame && on.id && on.frame==frame &&
        on.elapsedSeconds==0 && !on.midiReleased && !on.midiSostenuto;
}
bool AudioEngine::reconcilePlayback(PlanUpdate &update, std::uint32_t restartingSources, bool deferUnchangedBoundary) noexcept {
    std::size_t count=0;if(!collectPlaybackDeltas(update,count))return false;auto &hits=*liveEditScratch_;
    auto changed=[&](std::uint64_t id){
        const auto d=std::lower_bound(update.deltas.begin(),update.deltas.end(),id,[](const auto &d,auto id){return d.id<id;});
        return d!=update.deltas.end() && d->id==id;
    };
    // A normal block has not consumed events at its cursor; seek() already has.
    auto dispatchUnchangedBoundary=[&]{
        if(event_>=plan_.events.size() || plan_.events[event_].frame!=position_)return;
        auto at=std::lower_bound(update.plan.events.begin(),update.plan.events.end(),position_,[](const auto &e,auto frame){return e.frame<frame;});
        for(;at!=update.plan.events.end() && at->frame==position_;++at)if(!changed(at->id))dispatchPlaybackEvent(*at);
    };
    std::array<IInstrument *,32> replacements{};
    if(restartingSources){
        for(auto &source:update.sources)if(restartingSources&(std::uint32_t(1)<<source.channel))
            replacements[source.channel]=source.instrument.get();
    }else if(!deferUnchangedBoundary)dispatchUnchangedBoundary();
    for(std::size_t i=0;i<count;++i){
        const auto &d=update.deltas[hits[i]];const auto &a=d.before,&b=d.after;
        // These deltas are committed by their dedicated native batches, not
        // by restarting a voice while an unrelated source is being replaced.
        if(d.midiGateEdit || d.midiPitchOnly)continue;
        const bool was=a.on.id && !(update.replaySourceMask&(std::uint32_t(1)<<a.on.channel)) &&
            a.onIndex<event_ && a.offIndex>=event_;
        const auto gate=b.gates.empty()?
            MidiGateState{b.on.frame<=position_ && position_<b.end,b.on.midiReleased,b.on.midiSostenuto}:
            midiGateAt(b.gates,position_,true);
        const bool now=b.on.id && !(update.replaySourceMask&(std::uint32_t(1)<<b.on.channel)) && gate.active &&
            !(deferUnchangedBoundary && dispatchSourceOnsetAtBoundary(update,d,position_));
        if(!was && !now)continue;
        const auto hz=now?b.valueAt(0,position_,b.on.hz):0.;
        const bool playable=now && std::isfinite(hz) && hz>0 && hz<sampleRate_*.5;
        const bool same=was && playable && !(update.sourceMask&(std::uint32_t(1)<<b.on.channel)) && a.on.channel==b.on.channel &&
                        a.on.frame==b.on.frame && a.on.elapsedSeconds==b.on.elapsedSeconds && a.on.sampleOffsetSeconds==b.on.sampleOffsetSeconds && a.on.midi==b.on.midi && a.on.mpeMember==b.on.mpeMember;
        const bool live=same && audioInstruments_[b.on.channel]->supportsLivePitch() && audioInstruments_[b.on.channel]->isNoteHeld(d.id);
        const auto oldHz=same && audioInstruments_[a.on.channel]->supportsLivePitch()?a.valueAt(0,position_,a.on.hz):a.on.hz;
        const bool preserve=same && (live || hz==oldHz);
        if(was && !preserve && !(update.sourceMask&(std::uint32_t(1)<<a.on.channel)))audioInstruments_[a.on.channel]->noteOff(d.id);
        if(!playable)continue;
        auto *replacement=replacements[b.on.channel];
        if(replacement && update.primedSourceRestart)continue; // The DSP already owns the replayed voices.
        if(!replacement && audioSourceQuiesced(b.on.channel))continue;
        auto &instrument=replacement?*replacement:*audioInstruments_[b.on.channel];
        bool started=preserve;if(preserve){if(live)instrument.setPitch(d.id,hz);}
        else {const auto history=b.historyAt(position_,sampleRate_);prepareSamplerPlaybackContext(instrument,d.id,b.on.playback,std::int64_t(position_),history);started=instrument.seekNoteWithMidi(d.id,hz,b.on.velocity,history,{b.on.midi.context,mpeInputNoteChannel(instrument,b.on.midi.channel,b.on.mpeMember)});}
        if(!started && replacement)return false;
        if(started){auto identity=b.on.playback;identity.iteration=loopOffset_;instrument.bindPlaybackVoice(d.id,identity);}
        if(!a.expression(1).empty() || !b.expression(1).empty()){
            if(instrument.supportsPressure())instrument.setPlaybackExpression(d.id,1,b.valueAt(1,position_,0),expressionStampAt(b,1,position_));
        }
        if(!a.expression(2).empty() || !b.expression(2).empty()){
            if(instrument.supportsBrightness())instrument.setPlaybackExpression(d.id,2,b.valueAt(2,position_,64./127),expressionStampAt(b,2,position_));
        }
        if(started && (!a.expression(3).empty() || !b.expression(3).empty()))instrument.setNoteVolume(d.id,b.valueAt(3,position_,1.));
        if(started && (preserve ? a.on.pan != b.on.pan : b.on.pan != 0.))instrument.setNotePan(d.id,b.on.pan);
        if(started && !preserve && (gate.released || gate.sostenuto) &&
           !instrument.restoreMidiNoteState(d.id,gate.released,gate.sostenuto))return false;
    }
    // Prepare every fresh instance before swapping any active pointer.
    for(auto pending=restartingSources;pending;pending&=pending-1){
        const auto track=std::size_t(std::countr_zero(pending));
        auto *replacement=replacements[track];
        if(!replacement)return false;
        const auto capabilities=replacement->midiCCCapabilities();
        for(const auto &live:*livePreview_)if(live.id && live.channel==track){
            if(!replacement->seekNoteWithMidi(live.id,live.hz,live.velocity,live.historyAt(renderedFrames_,sampleRate_),{0,mpeInputNoteChannel(*replacement,live.midiChannel,live.mpeMember)}))return false;
            if(live.pressure>=0 && replacement->supportsPressure())replacement->setPressure(live.id,live.pressure);
            if(live.brightness>=0 && replacement->supportsBrightness())replacement->setBrightness(live.id,live.brightness);
            if(live.released && !live.sostenutoCaptured &&
               (!capabilities.supports(live.midiChannel,64) ||
                !replacement->restoreMidiNoteState(live.id,true,false)))return false;
        }
        if(replacement->takeProcessingError())return false;
    }
    if(restartingSources)installSources(update);
    return true;
}
NoteReadiness AudioEngine::sourcesReady(PlanUpdate &update) noexcept {
    std::size_t count=0;if(!collectPlaybackDeltas(update,count))return NoteReadiness::Failed;
    bool ready=true;
    auto check=[&](IInstrument &instrument,double hz,const NotePlaybackHistory &history){
        if(!std::isfinite(hz) || hz<=0 || hz>=sampleRate_*.5)return NoteReadiness::Ready;
        instrument.prefetchNoteWithHistory(hz,history,false);return instrument.noteReadinessWithHistory(hz,history);
    };
    for(auto &source:update.sources){
        if(source.native && source.native->phase.load(std::memory_order_acquire)!=PreparedPluginSource::Phase::Ready)return NoteReadiness::Failed;
        const bool replayed=(update.replaySourceMask&(std::uint32_t(1)<<source.channel))!=0;
        if(replayed){
            const auto *sampler=dynamic_cast<const SamplerInstrument *>(source.instrument.get());
            const auto *previous=dynamic_cast<const SamplerInstrument *>(audioInstruments_[source.channel]);
            const bool tempoTransition=(sampler && sampler->tempoPreparationCapacity()) ||
                (previous && previous->tempoPreparationCapacity());
            const bool stagesTempoControls=(update.auditionReplayMask&(std::uint32_t(1)<<source.channel)) &&
                sampler && sampler->tempoPreparationCapacity();
            if(tempoTransition &&
               ((!stagesTempoControls && tempoAudition_[source.channel] && tempoAudition_[source.channel]->active()) ||
                std::any_of(livePreview_->begin(),livePreview_->end(),[&](const auto &live){
                    return live.id && live.channel==source.channel;
                })))return NoteReadiness::Failed;
            if(sampler){
                const auto status=sampler->replayVoiceReadiness();
                if(status==NoteReadiness::Failed)return status;
                ready=ready && status==NoteReadiness::Ready;
            }
        }
        for(std::size_t i=0;!replayed && i<count;++i){const auto &v=update.deltas[(*liveEditScratch_)[i]].after;
            if(!v.on.id || v.on.channel!=source.channel || position_<v.on.frame || position_>=v.end)continue;
            const auto status=check(*source.instrument,v.valueAt(0,position_,v.on.hz),v.historyAt(position_,sampleRate_));
            if(status==NoteReadiness::Failed)return status;ready=ready && status==NoteReadiness::Ready;
        }
        for(const auto &live:*livePreview_)if(live.id && live.channel==source.channel){
            const auto status=check(*source.instrument,live.hz,live.historyAt(renderedFrames_,sampleRate_));
            if(status==NoteReadiness::Failed)return status;ready=ready && status==NoteReadiness::Ready;
        }
    }
    return ready?NoteReadiness::Ready:NoteReadiness::Pending;
}
bool AudioEngine::stageSourceReplayAudition(PlanUpdate::Source &source,std::uint64_t incomingLoopEnd) noexcept {
    auto &incoming=*source.instrument;
    const auto *previous=audioInstruments_[source.channel];
    const auto belongs=[&](const auto &voice){return voice.id && voice.channel==source.channel;};
    const auto notes=std::size_t(std::ranges::count_if(*livePreview_,belongs));
    auto *sf2=dynamic_cast<Sf2Instrument *>(&incoming);
    const auto *previousSf2=dynamic_cast<const Sf2Instrument *>(previous);
    if(sf2 && previousSf2){
        if(!sf2->canStageAuditionNotes(notes) || !sf2->inheritAuditionControls(*previousSf2))return false;
    }else {
        auto *sampler=dynamic_cast<SamplerInstrument *>(&incoming);
        const auto *previousSampler=dynamic_cast<const SamplerInstrument *>(previous);
        if(!sampler || !previousSampler)return false;
        if(sampler->tempoPreparationCapacity()){
            const auto &audition=tempoAudition_[source.channel];
            if(notes || !audition)return false;
            const auto looping=loopEnabled();
            sampler->advanceTempoOnsets(loopOffset_,std::int64_t(source.replayFrame.value_or(position_)),tempoTrackRevisions_[source.channel],
                tempoAuditionRevision_,looping,looping?incomingLoopEnd:UINT64_MAX);
            const auto *workspaces=dynamic_cast<const SamplerInstrument *>(source.outgoingTempoWorkspaces.get());
            const auto rebind=audition->prepareRebind(*sampler,workspaces);
            source.tempoAuditionPrepared=rebind!=TempoAuditionInput::Rebind::Rejected;
            source.tempoAuditionCarry=rebind==TempoAuditionInput::Rebind::CarryVoices;
            return source.tempoAuditionPrepared;
        }
        if(!sampler->canStageAuditionNotes(notes) || !sampler->inheritAuditionControls(*previousSampler))return false;
    }
    for(const auto &live:*livePreview_){
        if(!belongs(live))continue;
        const MidiControlAddress address{0,live.midiChannel};
        const bool started=sf2?
            sf2->restoreAuditionNote(*previousSf2,live.id,live.hz,live.velocity,address):
            incoming.seekNoteWithMidi(live.id,live.hz,live.velocity,
                live.historyAt(renderedFrames_,sampleRate_),address);
        if(!started)return false;
        if(live.pressure>=0 && !incoming.setPressure(live.id,live.pressure))return false;
        if(live.brightness>=0 && !incoming.setBrightness(live.id,live.brightness))return false;
        if((live.released || live.sostenutoCaptured) &&
           !incoming.restoreMidiNoteState(live.id,live.released,live.sostenutoCaptured))return false;
    }
    return !incoming.takeProcessingError();
}
void AudioEngine::installSources(PlanUpdate &update) noexcept {
    const auto mask=update.crossfadeSourceMask();
    const auto previousLiveControls=sourcePreviewControlMask_.fetch_and(~mask,std::memory_order_acq_rel);
    historyReplayMask_=(historyReplayMask_&~mask)|update.replaySourceMask;
    sf2NoteReplayMask_&=~mask;
    for(const auto &source:update.sources)
        if((update.replaySourceMask&(std::uint32_t(1)<<source.channel)) && source.descriptor.kind=="sf2")
            sf2NoteReplayMask_|=std::uint32_t(1)<<source.channel;
    sourceOldEvent_=std::lower_bound(update.previousSourceEvents.begin(),update.previousSourceEvents.end(),event_,[](const auto &e,auto i){return e.index<i;})-update.previousSourceEvents.begin();
    sourceOldMidiEvent_=std::lower_bound(update.previousSourceMidi.begin(),update.previousSourceMidi.end(),midiEvent_,[](const auto &e,auto i){return e.index<i;})-update.previousSourceMidi.begin();
    sourceHadAudio_=renderedFrames_!=0 || position_!=0;sourceTransitionMask_.store(update.sourceMask,std::memory_order_release);
    for(auto &source:update.sources)if(mask&(std::uint32_t(1)<<source.channel)){
        source.previous=audioInstruments_[source.channel];
        source.previousQuiesced=audioSourceQuiesced(source.channel);
        auto &envelope=sourceRestartFades_[source.channel];
        envelope.incomingWarm=envelope.incomingFade=0;
        if(source.previousQuiesced){
            if(restartPreviewControls_[source.channel].count)
                sourcePreviewControlMask_.fetch_or(std::uint32_t(1)<<source.channel,std::memory_order_release);
            // The fresh DSP can start while the old bridge still has due PCM.
            source.previousRestartDrain=std::exchange(sourceRestartDrainRemaining_[source.channel],0);
            if(audioQuiescedSource_==int(source.channel)){
                audioQuiescedSource_=-1;
                sourceRestartRequest_.store(-1,std::memory_order_release);
                sourceRestartAck_.store(-1,std::memory_order_release);
            }else restartPreflightMask_.fetch_and(~(std::uint32_t(1)<<source.channel),std::memory_order_release);
        }else if(source.tempoAuditionPrepared || source.sf2AuditionControlsCarried){
            sourcePreviewControlMask_.fetch_or(previousLiveControls&(std::uint32_t(1)<<source.channel),std::memory_order_release);
        }else if(nativeAuditionMix(source.previous) && nativeAuditionMix(source.instrument.get())){
            const auto bit=std::uint32_t(1)<<source.channel;
            const auto &old=preparedChannels_[source.channel];
            const bool keepsSf2Program=dynamic_cast<const Sf2Instrument *>(source.previous) &&
                dynamic_cast<const Sf2Instrument *>(source.instrument.get()) &&
                old.bank==source.descriptor.bank && old.preset==source.descriptor.preset;
            if(restartPreviewControls_[source.channel].count ||
               ((keepsSf2Program || (update.auditionReplayMask&bit)) && (previousLiveControls&bit)))
                sourcePreviewControlMask_.fetch_or(bit,std::memory_order_release);
        }else restartPreviewControls_[source.channel].clear();
        if(programSources_)programSources_->swapManualMirror(source.channel,source.manualMirror);
        if(auto &audition=tempoAudition_[source.channel]){
            auto *sampler=dynamic_cast<SamplerInstrument *>(source.instrument.get());
            if(source.tempoAuditionPrepared)audition->bindPrepared(*sampler);
            else audition->bind(sampler,renderedFrames_);
        }
        audioInstruments_[source.channel]=source.instrument.get();
        if(update.liveProgramRouting && livePrograms_ && liveProgramsChannel_==source.channel)
            liveProgramRouting_=*update.liveProgramRouting;
        audioAdditionalOutputPorts_[source.channel].swap(source.previousAdditionalOutputs);
        audioRoutes_[source.channel].swap(source.routes);
        for(std::size_t output=0;output<32;++output)std::swap(sourceDelays_[source.channel][output],(*source.delays)[output]);
    }
    update.sourcesAdopted=true;
    streamingSources_=std::any_of(audioSources().begin(),audioSources().end(),[](const auto *source){return source->usesStreaming();});
}
void AudioEngine::advanceProgramDelayChanges(std::uint32_t frames) noexcept {
    const auto active=programDelayChangeMask_.load(std::memory_order_relaxed);
    auto remaining=active;
    for(auto pending=active;pending;pending&=pending-1){
        const auto channel=std::countr_zero(pending);
        auto &change=programDelayChanges_[channel];
        change.remaining-=std::min(frames,change.remaining);
        if(change.remaining)continue;
        const auto outputs=std::max(std::size_t(1),audioRoutes_[channel].size());
        for(std::size_t i=0;i<outputs;++i)sourceDelays_[channel][i].retargetPrepared(change.target);
        remaining&=~(std::uint32_t(1)<<channel);
    }
    if(remaining!=active)programDelayChangeMask_.store(remaining,std::memory_order_release);
}
void AudioEngine::installProgramSourceReplacement(PlanUpdate &update) noexcept {
    sourceTransitionMask_.store(update.sourceMask,std::memory_order_release);
    const auto growth=update.sourceLatencyGrowth;
    const auto budget=automationLatency_+growth;
    if(growth){
        // During the crossfade the original tap can only read outgoing audio
        // for the duration of the original budget.
        retargetSourceLatency(growth,0,std::min(64u,automationLatency_));
        latency_.fetch_add(growth,std::memory_order_release);
    }
    // Drain the outgoing audio at the expanded tap. Then the shorter tap
    // reads the matching first frame from the new receiver.
    for(auto &source:update.sources)if(update.programSourceReplacementMask&(std::uint32_t(1)<<source.channel)){
        const auto channel=source.channel;
        const auto next=budget-programSources_->source(channel)->latencyFrames();
        if(next!=sourceDelays_[channel][0].delayFrames()){
            programDelayChanges_[channel]={budget,next};
            programDelayChangeMask_.fetch_or(std::uint32_t(1)<<channel,std::memory_order_release);
        }
        audioInstruments_[channel]=source.instrument.get();
        programSources_->swapManualMirror(channel,source.manualMirror);
    }
    update.sourcesAdopted=true;
}
void AudioEngine::retargetSourceLatency(std::uint32_t growth,std::uint32_t replacedSources,std::uint32_t fade)noexcept{
    auto extend=[growth,fade](LatencyDelay &delay){
        // Preflight reserved every tap. At startup the unwritten portion is
        // already zeroed; it still needs the same fade as the other paths.
        delay.retargetPrepared(delay.delayFrames()+growth,fade);
    };
    extend(inputDelay_);
    for(auto &delay:liveProgramDelays_)extend(delay);
    if(programSources_)programSources_->extendOriginPreviewLatency(growth,fade);
    for(std::size_t track=0;track<instruments_.size();++track){
        if(replacedSources&(std::uint32_t(1)<<track))continue;
        auto &envelope=sourceRestartFades_[track];
        if(envelope.incomingWarm)envelope.incomingWarm+=growth;
        for(std::size_t port=0;port<std::max(std::size_t(1),audioRoutes_[track].size());++port)
            extend(sourceDelays_[track][port]);
    }
    // Auxiliary tap offsets are relative to the source stage, so both sides
    // of each tap advance by the same amount.
    automationLatency_+=growth;
}
void AudioEngine::adoptSourceLatencyGrowth(PlanUpdate &update) noexcept {
    const auto growth=update.sourceLatencyGrowth;
    if(!growth)return;
    retargetSourceLatency(growth,update.sourceMask);
    // Replaced sources arrived with the new budget. Retarget their outgoing
    // delay lines as well while the old audio drains.
    for(auto &source:update.sources)
        for(std::size_t port=0;port<std::max(std::size_t(1),source.routes.size());++port){
            auto &delay=(*source.delays)[port];
            delay.retargetPrepared(delay.delayFrames()+growth,64);
        }
    latency_.fetch_add(growth,std::memory_order_release);
}
void AudioEngine::finishSourceTransition(std::uint64_t frame) noexcept {
    auto *update=sourceTransition_;sourceTransition_=nullptr;
    for(auto &source:update->sources){
        if(source.previous && !source.previousQuiesced)source.previous->stopProcessing();
        auto *shadow=directVst3Shadows_[source.channel].get();
        if(!shadow || !shadow->valid || shadow->origin!=source.previous)continue;
        const auto &binding=source.directShadowBinding;
        const auto *incoming=audioInstruments_[source.channel];
        const auto state=incoming?directVst3ShadowState(*incoming):std::nullopt;
        if(!shadow->rebindAllowed || !binding || !source.previousQuiesced || source.previousFailed ||
           binding->retiring!=shadow->origin || binding->incoming!=incoming ||
           binding->retiringLatency!=shadow->boundLatency || binding->retiringEditRevision!=shadow->editRevision ||
           shadow->planRevision!=playbackPlanRevision_ || shadow->generation!=playbackGeneration() ||
           shadow->loopToken!=loopModeToken() || shadow->through!=frame ||
           shadow->readRevision!=sourceReadRevisions_[source.channel].load(std::memory_order_acquire) ||
           !state || state->latencyRestart || state->editRevision!=binding->incomingEditRevision){
            shadow->invalidate();
            continue;
        }
        shadow->origin=incoming;
        shadow->editRevision=state->editRevision;
        shadow->boundLatency=binding->incomingLatency;
        shadow->matchedAudibleFrames=0;
        const auto pending=sourceRestartFades_[source.channel].incomingWarm;
        shadow->verifyFrom=frame+pending;
    }
    const bool ordinaryRestart=std::ranges::all_of(update->sources,[](const auto &source){return source.previousQuiesced;});
    if(ordinaryRestart){
        // The first source no longer needs the shared transition. Reserve the
        // next one before ownership goes back to the GUI. Its acknowledgement
        // still waits until this callback has finished using all DSP objects.
        if(mixerBusObserver_)for(const auto &source:update->sources)mixerBusObserver_->sourceRestart(source.channel,
            MixerBusObserver::SourceRestartStage::OutgoingReleased,frame);
        claimObservedSourceQuiescence(update->sourceMask);
    }
    const bool nextAlreadyAcknowledged=ordinaryRestart && audioQuiescedSource_>=0;
    if(update!=automationTransition_)retiredPlan_.store(update,std::memory_order_release); // Nothing below this store may touch update.
    // The second source's snapshot may already be ready. Its earlier
    // acknowledgement only allowed preparation, not another publication.
    if(nextAlreadyAcknowledged)notifyPluginRestartOwner();
}
void AudioEngine::process(float *output, std::uint32_t frames) noexcept {
    const auto ns=std::uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch()).count());
    callbackInputCursor_=0;
    renderingTracks_=0;
    callbackChannelPeaks_.fill(0);
    processAt(output,frames,ns);
    publishChannelPeaks(frames);
    processingTracks_.store(std::popcount(renderingTracks_),std::memory_order_relaxed);
    callbackInputCursor_=0;
}
void AudioEngine::adoptProgramOriginReplacement()noexcept{
    if(audioQuiescedSource_>=0 && programSources_ &&
       !programSources_->canAdoptOriginReplacement(std::size_t(audioQuiescedSource_)))return;
    auto *update=pendingProgramOrigin_.exchange(nullptr,std::memory_order_acq_rel);
    if(!update)return;
    const auto channel=update->channel;
    auto &instrument=*update->instrument;
    const auto &controls=restartPreviewControls_[channel];
    bool audition=false;
    const auto restoreAudition=[&]{
        if(controls.overflow)return false;
        const auto capabilities=instrument.midiCCCapabilities();
        for(std::size_t i=0;i<controls.count;++i){
            const auto &cc=controls.values[i];
            const MidiControlAddress address{0,cc.channel};
            if(capabilities.supports(cc.channel,cc.controller) && instrument.canAcceptMidiContext(address) &&
               !instrument.controlChange(address,cc.controller,cc.value))return false;
        }
        for(const auto &live:*livePreview_)if(live.id && live.channel==channel){
            if(!instrument.seekNoteWithMidi(live.id,live.hz,live.velocity,live.historyAt(renderedFrames_,sampleRate_),
                                          {0,mpeInputNoteChannel(instrument,live.midiChannel,live.mpeMember)}))return false;
            if(live.pressure>=0 && instrument.supportsPressure())instrument.setPressure(live.id,live.pressure);
            if(live.brightness>=0 && instrument.supportsBrightness())instrument.setBrightness(live.id,live.brightness);
            if(live.released && !live.sostenutoCaptured &&
               (!capabilities.supports(live.midiChannel,64) || !instrument.restoreMidiNoteState(live.id,true,false)))return false;
            audition=true;
        }
        return !instrument.takeProcessingError();
    };
    if(audioQuiescedSource_==int(channel) && programSources_ && programSources_->source(channel) && restoreAudition()){
        if(update->growth){
            // The audition was prepared at the new graph latency. Retarget
            // the running arrangement and outgoing preview before the swap.
            retargetSourceLatency(update->growth,0);
            addSourceLatencyToAutomation(plan_,update->growth);
            plan_.pluginAutomationFrames.swap(update->automationFrames);
        }
        programSources_->adoptOriginReplacement(channel,instrument,update->playback,audition);
        if(update->growth)latency_.fetch_add(update->growth,std::memory_order_release);
        programSources_->swapManualMirror(channel,update->mirror);
        audioInstruments_[channel]=&instrument;
        audioQuiescedSource_=-1;
        sourceRestartRequest_.store(-1,std::memory_order_release);
        sourceRestartAck_.store(-1,std::memory_order_release);
        sourceRestartAdoptedFrame_.store(position_+loopOffset_,std::memory_order_release);
        update->adopted=true;
        if(programSources_->retiringOriginBridge(channel)){
            drainingProgramOrigin_=update;
            return;
        }
    }
    completedProgramOrigin_.store(update,std::memory_order_release);
    notifyPluginRestartOwner();
}
void AudioEngine::finishProgramOriginReplacement(bool stopped)noexcept{
    auto *update=drainingProgramOrigin_;
    if(!update)return;
    if(programSources_){
        if(stopped)programSources_->discardRetiringOriginBridge(update->channel);
        else if(programSources_->retiringOriginBridge(update->channel))return;
    }
    drainingProgramOrigin_=nullptr;
    completedProgramOrigin_.store(update,std::memory_order_release);
    notifyPluginRestartOwner();
}
void AudioEngine::claimObservedSourceQuiescence(std::uint32_t retiringRestartMask) noexcept {
    if(audioQuiescedSource_>=0 || !sourceOverride_.empty() ||
       pendingSourceHistoryGrowth_.load(std::memory_order_acquire) ||
       (!retiringRestartMask && planUpdateBusy_.load(std::memory_order_acquire)) ||
       outputRouteFadeMask_.load(std::memory_order_acquire) || auxiliaryRouteFading_.load(std::memory_order_acquire) ||
       requestedEffectQuiescence_.load(std::memory_order_acquire)>=0 ||
       pendingEffectReplacement_.load(std::memory_order_acquire) ||
       pendingProgramOrigin_.load(std::memory_order_acquire) || drainingProgramOrigin_)return;
    // During or before retiring a restart, only an independent ordinary source
    // can be captured. Program origins keep their own barrier.
    const auto ordinary=suspendedOrdinarySources_&~retiringRestartMask;
    const auto observed=ordinary || retiringRestartMask?ordinary:suspendedOriginSources_;
    for(auto pending=observed;pending;pending&=pending-1){
        const auto channel=std::countr_zero(pending);
        const auto bit=std::uint32_t(1)<<channel;
        const auto originOnly=hasPreparedProgramSource(channel);
        // A receiver adopted in this block can change what this track renders.
        if(originOnly!=bool(suspendedOriginSources_&bit) || pluginInputPrimed(channel) ||
           !audioInstruments_[channel]->processingSuspendedForRestart())continue;
        if(originOnly ? programSources_->drainingOrdinarySource(channel)
                      : !canQuiesceOrdinarySource(channel))continue;
        // Acknowledgement permits private preparation. The graph can still
        // adopt only one update at a time.
        int idle=-1;
        sourceRestartRequest_.compare_exchange_strong(idle,channel,std::memory_order_release);
        return;
    }
}
bool AudioEngine::beginRequestedSourceQuiescence() noexcept {
    const auto sourceRestart=sourceRestartRequest_.load(std::memory_order_acquire);
    if(sourceRestart>=0 && audioQuiescedSource_!=sourceRestart){
        const auto channel=std::size_t(sourceRestart);
        const bool originOnly=hasPreparedProgramSource(channel);
        if(originOnly){
            if(programSources_->drainingOrdinarySource(channel))return false;
            programSources_->quiesceOrigin(channel);
        }
        auto &source=*audioInstruments_[channel];
        const auto bit=std::uint32_t(1)<<channel;
        const bool preflight=(restartPreflightMask_.load(std::memory_order_relaxed)&bit)!=0;
        audioQuiescedSource_=sourceRestart;
        if(preflight){
            restartPreflightMask_.fetch_and(~bit,std::memory_order_release);
        }else{
            source.stopProcessing();
            const bool isolated=!sourceWorkerExecutable_.empty();
            sourceRestartDrainRemaining_[channel]=isolated && !originOnly?source.latencyFrames():0u;
        }
        // The render owner can still drain completed IPC audio, including
        // any frames queued before the first acknowledgement.
        sourceRestartQuiescedFrame_.store(preflight?restartPreflightFrames_[channel]:position_+loopOffset_,
                                         std::memory_order_relaxed);
        sourceRestartAck_.store(sourceRestart,std::memory_order_release);
        // Wake the owner when capture is safe, even if its last tick arrived before this boundary.
        notifyPluginRestartOwner();
        return !preflight;
    }
    return false;
}
void AudioEngine::allowRestartPreflight(bool nativeStopAvailable) noexcept {
    const bool isolated=!sourceWorkerExecutable_.empty();
    if(offline_ || audioQuiescedSource_<0 || livePrograms_ ||
       hasPreparedProgramSource(std::size_t(audioQuiescedSource_)) || inputOnly_.load(std::memory_order_relaxed))return;
    if(!isolated && preparedChannels_[std::size_t(audioQuiescedSource_)].kind!="vst3")return;
    const auto active=std::uint32_t(1)<<audioQuiescedSource_;
    const auto existing=restartPreflightMask_.load(std::memory_order_relaxed);
    const auto stopped=existing&~restartNeedsNativeStopMask_.load(std::memory_order_acquire);
    const auto *published=pendingPlan_.load(std::memory_order_acquire);
    const auto publishedSources=published?published->sourceMask:0u;
    const auto sources=suspendedOrdinarySources_&~(active|publishedSources|sourceTransitionMask_.load(std::memory_order_relaxed));
    // Keep the first companion's existing stop and admission timing. Later
    // companions can transfer ownership now without any SDK work in audio.
    if(!stopped && std::popcount(sources)<2)return;
    bool reserveFirstNative=!isolated && !nativeStopAvailable && !stopped;
    std::uint32_t ready=0,needsNativeStop=0;
    for(auto candidates=sources&~existing;candidates;candidates&=candidates-1){
        const auto track=std::size_t(std::countr_zero(candidates));
        if(hasPreparedProgramSource(track) || pluginInputPrimed(track) ||
           !canQuiesceOrdinarySource(track) || !audioInstruments_[track]->processingSuspendedForRestart())continue;
        auto &source=*audioInstruments_[track];
        const auto bit=std::uint32_t(1)<<track;
        if(!isolated){
            if(preparedChannels_[track].kind!="vst3")continue;
            if(std::exchange(reserveFirstNative,false))continue;
            if(std::exchange(nativeStopAvailable,false))source.stopProcessing();
            else needsNativeStop|=bit;
        }
        restartPreflightFrames_[track]=position_+loopOffset_;
        sourceRestartDrainRemaining_[track]=isolated?source.latencyFrames():0u;
        ready|=bit;
    }
    if(!ready)return;
    // Publish the deferred stop before the handover becomes visible. Future
    // callbacks skip these sources and the UI cannot capture before stopping.
    if(needsNativeStop)restartNeedsNativeStopMask_.fetch_or(needsNativeStop,std::memory_order_release);
    restartPreflightMask_.fetch_or(ready,std::memory_order_release);
    notifyPluginRestartOwner();
}
void AudioEngine::processAt(float *output,std::uint32_t frames,std::uint64_t clockNs,
                            PreviewClockBlock previewClock) noexcept {
    if(!frames)return;
    if(renderFailure_.load(std::memory_order_relaxed)==RenderFailure::None){
        try{
            renderBlockAt(output,frames,clockNs,previewClock);
            return;
        }catch(...){
            // All worker guards have rejoined. Abort the entire callback,
            // including any remaining timed update or count-in suffix.
            countInRender_=false;
            renderFailure_.store(RenderFailure::Pending,std::memory_order_release);
        }
    }
    // A delayed processor can fail after the device started copying this
    // complete block. Its input affects only future output, now muted.
    if(!deviceMixReady_ || !deviceMixReady_->load(std::memory_order_relaxed))
        std::fill_n(output,std::size_t(frames)*2,0.f);
    peak_.store(0,std::memory_order_relaxed);
}
void AudioEngine::renderBlockAt(float *output,std::uint32_t frames,std::uint64_t clockNs,
                                PreviewClockBlock previewClock,bool deferTimedUpdate) {
    if(sf2Opening_)sf2Opening_->prime(std::clamp(frames/64u,1u,4u));
    directVst3ShadowPristine_=false;
    suspendedOrdinarySources_=suspendedOriginSources_=0;
    const bool stoppedAtStart=beginRequestedSourceQuiescence();
    adoptProgramOriginReplacement();
    adoptEffectReplacement();
    struct CursorPublication {
        AudioEngine *engine;
        std::uint32_t frames;
        bool stoppedAtStart;
        ~CursorPublication(){
            // Nested timed splits unwind through the same guards. Never
            // advertise a failed graph as accepting another plan.
            const bool running=std::uncaught_exceptions()==0;
            engine->publishRenderCursor(running?frames:0,running);
            engine->finishSourceHistoryGrowth();
            engine->finishProgramOriginReplacement();
            // Claim a suspended source after the last DSP access, even
            // before the control owner has polled its restart notification.
            // Completed isolation PCM stays with the audio owner.
            const auto *handoff=engine->sourceTransition_;
            const auto overlappingRestart=handoff && (!engine->offline_ || !engine->sourceWorkerExecutable_.empty()) &&
                std::ranges::all_of(handoff->sources,[](const auto &source){return source.previousQuiesced;}) ?
                    handoff->sourceMask : 0u;
            engine->claimObservedSourceQuiescence(overlappingRestart);
            const bool stoppedAtEnd=engine->beginRequestedSourceQuiescence();
            engine->allowRestartPreflight(!stoppedAtStart && !stoppedAtEnd);
            if(engine->audioQuiescedSource_>=0 && engine->inputOnly_.load(std::memory_order_relaxed))
                engine->sourceRestartDrainRemaining_[std::size_t(engine->audioQuiescedSource_)]=0;
        }
    } cursorPublication{this,frames,stoppedAtStart};
    if (instruments_.empty()) {
        std::fill_n(output, size_t(frames) * 2, 0.f);
        return;
    }
    // A single producer publishes fully compiled storage. Old storage is reclaimed
    // by the main thread; the callback only swaps vectors and updates its cursor.
    auto *pending=pendingPlan_.load(std::memory_order_acquire);
    std::uint32_t restoredBoundaryControllers=0;
    std::uint32_t restoredBoundarySources=0;
    std::uint32_t restoredBoundaryAutomation=0;
    bool deferredSourceBoundary=false;
    const auto restartBoundary=position_;
    if(pending && pending->loopBoundary && !retiredPlan_.load(std::memory_order_acquire)){
        auto *receipt=pending->loopPublication.get();
        const bool cancelled=receipt && receipt->phase()==LoopPlaybackPublication::Phase::Cancelled;
        const bool canReachBoundary=pending->activatesPreparedLoop()?
            *pending->loopActivationToken==loopModeToken() && !midiLoopRecording_.load(std::memory_order_relaxed):
            loopEnabled();
        // Keep an Undo receipt reachable only while a certified old cover
        // is actually supplying audio. Further edits can revoke that cover
        // before the boundary, and the cancelled plan itself never adopts.
        const auto replacements=pending->programSourceReplacementMask;
        const bool keepCancelledOutgoing=cancelled && canReachBoundary && receipt->keepsOutgoingPlayback() &&
            programSources_ && std::has_single_bit(replacements) &&
            programSources_->canKeepCancelledOutgoing(std::countr_zero(replacements),*receipt,position_);
        if((cancelled && !keepCancelledOutgoing) || !canReachBoundary){
            // A cancelled plan has no work at the boundary. A disabled
            // loop no longer has a boundary on which to retire its plan.
            pendingPlan_.exchange(nullptr,std::memory_order_acq_rel);
            if(receipt){
                if(cancelled)receipt->cancel();
                receipt->reject();
            }
            retiredPlan_.store(pending,std::memory_order_release);
            pending=nullptr;
        }
    }
    if(!deferTimedUpdate && pending && pending->primedSourceRestart && mixerBusObserver_){
        const auto target=pending->adoptionTime->restartTransportFrame;
        deferTimedUpdate=position_+loopOffset_<=target &&
            mixerBusObserver_->deferPrimedSourceRestart(target,pending->primedSourceRestartRetries);
    }
    if(pending && pending->adoptionTime && !deferTimedUpdate){
        const auto &time=*pending->adoptionTime;const auto &anchor=time.anchor;
        const auto current=time.restartTransportFrame?position_+loopOffset_:position_;
        const auto target=time.restartTransportFrame?time.restartTransportFrame:time.frame;
        const bool valid=adoptionFollowsClock(time,renderEpoch_,loopOffset_,position_) &&
            anchor.generation==playbackGeneration_.load(std::memory_order_relaxed) && anchor.sampleRate==sampleRate_ &&
            anchor.loop==loopEnabled() && anchor.loopStart==plan_.loopStart && anchor.loopEnd==plan_.loopEnd &&
            !postroll_ && !countIn_.remaining() &&
            !auditionOnly_.load(std::memory_order_relaxed) && !inputOnly_.load(std::memory_order_relaxed) &&
            !sourceTransition_ && !finished_.load(std::memory_order_relaxed) &&
            !sourceProcessingError_.load(std::memory_order_acquire) && !planRejected_.load(std::memory_order_acquire) &&
            (time.restartTransportFrame || time.frame!=anchor.frame || cursorConsumed()==anchor.consumed) &&
            (!pending->sf2Restore || pending->sf2Restore->replayAvailable(historyReplayMask_,sf2NoteReplayMask_)) &&
            ((historyReplayMask_&pending->replaySourceMask)==pending->replaySourceMask) &&
            !pending->conflictsWithLiveControls(sourcePreviewControlMask_.load(std::memory_order_acquire),
                untrackedAuditionMask_.load(std::memory_order_acquire)) &&
            (!pending->loopPublication || pending->loopPublication->phase()==LoopPlaybackPublication::Phase::Queued);
        const bool readChanged=valid && pending->primedSourceRestart && !sourceRestartReadsUnchanged(*pending);
        const bool tempoReplayOutdated=valid && pending->futureTempoEdit && pending->linearProgramReplacement &&
            (linearPlaybackRestartPending() || programSources_->tempoReplayOutdated(*pending->programLoop));
        if(!valid || readChanged || tempoReplayOutdated || current>target){
            if(auto *rejected=pendingPlan_.exchange(nullptr,std::memory_order_acq_rel)){
                if(valid && rejected->primedSourceRestart){
                    // The plan and snapshot are still valid. The control
                    // owner can reuse the candidate, but a changed Read must
                    // discard the old automation's prepared audio.
                    rejected->primedSourceReadChanged=readChanged;
                    missedPrimedSourceRestart_.store(rejected,std::memory_order_release);
                    notifyPluginRestartOwner();
                }else{
                    if(rejected->sf2Restore)rejected->sf2Restore->reject(Sf2PreparedRestore::Error::Clock);
                    if(auto &receipt=rejected->loopPublication){
                        if(tempoReplayOutdated)receipt->obsoleteHistory();
                        else receipt->reject();
                    }
                    if(!rejected->linearProgramReplacement && !rejected->hasGuardedNativeUpdate() && !rejected->futureMidiPublication)
                        planRejected_.store(true,std::memory_order_release);
                    retiredPlan_.store(rejected,std::memory_order_release);
                }
            }
            pending=nullptr;
        }else if(current<target){
            for(const auto &source:pending->sources){
                if(!(pending->replaySourceMask&(std::uint32_t(1)<<source.channel)) ||
                   !source.instrument->usesStreaming())continue;
                const auto renderedAt=renderedFrames_+(target-current);
                for(const auto &live:*livePreview_)if(live.id && live.channel==source.channel)
                    source.instrument->prefetchNoteWithHistory(live.hz,live.historyAt(renderedAt,sampleRate_));
            }
            // At most one split per pending update. The prefix runs the old
            // plan without adopting the timed result; the suffix revalidates
            // the actual audio-owner state at the exact requested frame.
            const auto prefix=std::uint32_t(std::min<std::uint64_t>(frames,target-current));
            renderBlockAt(output,prefix,clockNs,previewClock,true);const auto prefixPeak=peak_.load(std::memory_order_relaxed);
            if(prefix<frames){
                renderBlockAt(output+2*prefix,frames-prefix,clockNs+std::uint64_t(double(prefix)*1e9/sampleRate_),
                          previewClock.advanced(prefix));
                peak_.store(std::max(prefixPeak,peak_.load(std::memory_order_relaxed)),std::memory_order_relaxed);
            }
            return;
        }
    }
    if(pending && pending->linearProgramReplacement && !deferTimedUpdate){
        auto *update=pendingPlan_.exchange(nullptr,std::memory_order_acq_rel);
        auto &receipt=*update->loopPublication;
        const bool ready=!(update->sourceMask&restartNeedsNativeStopMask_.load(std::memory_order_acquire)) &&
            std::all_of(update->sources.begin(),update->sources.end(),[](const auto &source){
                return !source.native || source.native->phase.load(std::memory_order_acquire)==PreparedPluginSource::Phase::Ready;
            });
        const bool replayReady=!update->replaySourceMask || std::all_of(update->sources.begin(),update->sources.end(),[&](const auto &source){
            const auto channel=source.channel;
            if(!(update->replaySourceMask&(std::uint32_t(1)<<channel)))return true;
            return (!tempoAudition_[channel] || !tempoAudition_[channel]->active()) &&
                std::none_of(livePreview_->begin(),livePreview_->end(),[&](const auto &live){return live.id && live.channel==channel;}) &&
                static_cast<const SamplerInstrument &>(*source.instrument).replayVoiceReadiness()==NoteReadiness::Ready;
        });
        const bool auditionActive=update->createdLoopProgramMask && std::any_of(livePreview_->begin(),livePreview_->end(),[&](const auto &voice){
            return voice.id && (update->createdLoopProgramMask&(std::uint32_t(1)<<voice.channel));
        });
        const bool tempoAllowed=!update->futureTempoEdit || !midiLoopRecording_.load(std::memory_order_relaxed);
        const bool nativeReady=ready && replayReady && !auditionActive && tempoAllowed && (!update->hasMidiGateEdits ||
            prepareMidiVoiceBatch(*update)==NoteReadiness::Ready) &&
            (!update->midiControlMask || prepareMidiControlBatch(*update));
        const bool restoreReady=nativeReady && (!update->sf2Restore || stageSf2Restore(*update));
        if(restoreReady && receipt.claim() && programSources_->tryAdoptLoopUpdate(*update->programLoop,false)){
            const auto restored=update->sf2Restore?update->sf2Restore->mask():0;
            if(update->sf2Restore)update->sf2Restore->commit();
            if(update->midiControlMask)applyMidiControlBatch(restored);
            if(update->hasMidiGateEdits)applyMidiVoiceBatch(restored);
            if(update->midiControlMask)applyPlaybackTailBatch(restored);
            if(update->replaySourceMask)installSources(*update);
            if(update->programSourceReplacementMask)installProgramSourceReplacement(*update);
            for(auto &entry:update->tempoLoopOnsets)
                static_cast<SamplerInstrument &>(*audioInstruments_[entry.channel]).swapTempoOnsets(*entry.batch,loopOffset_);
            adoptPlaybackPlan(*update);
            applyPlaybackRoutes(*update);
            ++renderEpoch_;
            if(update->futureTempoEdit || !update->tempoLoopOnsets.empty())
                invalidateTempoPreparation(update->futureTempoEdit?update->tempoPreparationChanges:UINT32_MAX);
            event_=std::lower_bound(plan_.events.begin(),plan_.events.end(),position_,
                [](const auto &event,auto frame){return event.frame<frame;})-plan_.events.begin();
            midiEvent_=std::lower_bound(plan_.midiEvents.begin(),plan_.midiEvents.end(),position_,
                [](const auto &event,auto frame){return event.frame<frame;})-plan_.midiEvents.begin();
            resetPrefetchCursor(event_);
            update->midiAdopted=bool(update->replacementMidi);
            receipt.finish(true);
            if(update->replaySourceMask){sourceTransition_=update;sourceFadeCursor_=0;update=nullptr;}
        }else{
            if(update->sf2Restore && update->sf2Restore->state()!=Sf2PreparedRestore::State::Rejected)
                update->sf2Restore->rollback();
            receipt.reject();
        }
        if(update)retiredPlan_.store(update,std::memory_order_release);
        pending=nullptr;
    }
    // Binding the new receiver in installSources is reversible. Only move
    // held audition voices once the entire update has been accepted.
    const auto commitTempoAuditions=[this](const PlanUpdate &update) noexcept {
        for(const auto &source:update.sources)if(source.tempoAuditionPrepared)
            tempoAudition_[source.channel]->commitPreparedRebind(
                static_cast<SamplerInstrument &>(*source.previous),source.tempoAuditionCarry,
                static_cast<SamplerInstrument *>(source.outgoingTempoWorkspaces.get()));
    };
    if(pending && pending->retimeAtPlayhead && !(deferTimedUpdate && pending->adoptionTime) &&
       !countIn_.remaining() && !postroll_ &&
       !auditionOnly_.load(std::memory_order_relaxed) && !inputOnly_.load(std::memory_order_relaxed) &&
       !sourceTransition_ && !retiredPlan_.load(std::memory_order_acquire)){
        auto *update=pendingPlan_.exchange(nullptr,std::memory_order_acq_rel);
        auto &receipt=*update->loopPublication;
        // Use the actual callback boundary, never the cursor sampled by the editor.
        const auto mapFrame=[&](std::uint64_t old) {
            const auto beat=plan_.tempo.beatAt(double(old)/sampleRate_);
            return std::uint64_t(std::llround(update->plan.tempo.secondsAt(beat)*sampleRate_));
        };
        const auto target=mapFrame(position_);
        const bool ready=!update->sourceMask || (update->sourceMask==update->replaySourceMask &&
            !(update->sourceMask&restartNeedsNativeStopMask_.load(std::memory_order_acquire)) &&
            sourcesReady(*update)==NoteReadiness::Ready &&
            std::ranges::all_of(update->sources,[&](auto &source){
                return source.replayFrame==target && !audioSourceQuiesced(source.channel) &&
                    stageSourceReplayAudition(source,update->plan.loopEnd);
            }));
        if(ready && !midiLoopRecording_.load(std::memory_order_relaxed) && !programSourceMask() && receipt.claim()){
            // Follow the new sample grid but never lose or retrigger a gate at
            // a rounded frame boundary, including a partially dispatched seek.
            const auto &gates=update->retimedGates;
            const auto gate=std::ranges::lower_bound(gates,event_,{},&PlanUpdate::GateCursor::before);
            const auto &events=update->plan.events;
            const std::size_t cursor=std::ranges::lower_bound(events,target,{},&PlaybackEvent::frame)-events.begin();
            const auto nextEvent=std::clamp(cursor,gate==gates.begin()?0:(gate-1)->after+1,
                                             gate==gates.end()?events.size():gate->after);
            if(update->replaySourceMask)installSources(*update);
            if(target==position_){
                // An edit ahead of the cursor has no discontinuity. Preserve
                // the in-flight click, including its delayed limiter tail.
                update->retimeAtPlayhead=false;
                update->automationTailFrames=0;
            }else{
                // loopOffset_ identifies the pass that owns the held voices.
                // Moving the time origin is not a wrap.
                position_=target;
                automationClock_.markRetime();
                // Tails played under the previous clock cannot be replayed
                // exactly from a single score until the next fresh pass.
                historyReplayMask_=update->replaySourceMask;
                sf2NoteReplayMask_=0;
                if(historyReplayMask_)sf2ReplayFrame_=mapFrame(sf2ReplayFrame_);
            }
            adoptPlaybackPlan(*update,PlanCursors{nextEvent,midiEvent_});
            event_=nextEvent;
            ++renderEpoch_;
            if(update->sourceMask)invalidateTempoPreparation(update->tempoPreparationChanges);
            resetPrefetchCursor(event_);
            update->midiAdopted=true;
            receipt.finish(true);
            if(update->sourcesAdopted){
                commitTempoAuditions(*update);
                sourceTransition_=update;
                sourceFadeCursor_=0;
            }
            if(update->automationTailFrames){
                automationTransition_=update;
                automationTransitionStart_=renderedFrames_;
            }
            if(update->sourcesAdopted || update->automationTailFrames)update=nullptr;
        }else receipt.reject();
        if(update)retiredPlan_.store(update,std::memory_order_release);
        pending=nullptr;
    }
    if(pending && pending->loopRangeEdit && !pending->loopBoundary && !countIn_.remaining() && !postroll_ &&
       !auditionOnly_.load(std::memory_order_relaxed) && !inputOnly_.load(std::memory_order_relaxed) &&
       !sourceTransition_ && !retiredPlan_.load(std::memory_order_acquire)){
        auto *update=pendingPlan_.exchange(nullptr,std::memory_order_acq_rel);
        auto &receipt=*update->loopPublication;
        if(!midiLoopRecording_.load(std::memory_order_relaxed) && receipt.claim()){
            for(auto &entry:update->loopRangeTempo)
                static_cast<SamplerInstrument &>(*audioInstruments_[entry.channel]).swapLoopRangePreparation(
                    static_cast<SamplerInstrument &>(*entry.preparation));
            // The linear score and its cursors are unchanged. The next wrap
            // reads the new entrance state and keeps the audition clock.
            automationClock_.markRetime();
            adoptPlaybackPlan(*update,PlanCursors{event_,midiEvent_});
            if(update->loopActivationToken){
                auto token=*update->loopActivationToken;
                loopMode_.compare_exchange_strong(token,token|1,std::memory_order_relaxed);
            }
            ++renderEpoch_;
            invalidateTempoPreparation();
            resetPrefetchCursor(event_);
            update->midiAdopted=true;
            receipt.finish(true);
        }else receipt.reject();
        retiredPlan_.store(update,std::memory_order_release);
        pending=nullptr;
    }
    // A source can read before renderSegment (restart, held note or scored onset).
    // Observe the same transport at the same rendered frame, including a loop toggle.
    const auto sourceQuantumFloor=[&]{
        if(!loopOffset_ && !automationClock_.retimed())return std::uint64_t{0};
        const bool looping=loopEnabled();
        return automationClock_.observe(renderedFrames_,position_,looping?plan_.loopStart:0,looping?plan_.loopEnd:0);
    };
    // A source restart restores MIDI from the current cursor. At the loop
    // end that cursor still belongs to the outgoing pass. Let the loop wrap
    // before applying any controller or note state to the replacement.
    const bool restartAtLoopEnd=pending && audioQuiescedSource_>=0 &&
        (pending->sourceMask&(std::uint32_t(1)<<audioQuiescedSource_)) &&
        loopEnabled() && position_>=plan_.loopEnd;
    if (!restartAtLoopEnd && !countIn_.remaining() && !postroll_ && !auditionOnly_.load(std::memory_order_relaxed) && !inputOnly_.load(std::memory_order_relaxed) &&
        !sourceTransition_ && !retiredPlan_.load(std::memory_order_acquire) && (!pending || (!pending->loopBoundary && !pending->loopRangeEdit && !(deferTimedUpdate && pending->adoptionTime)))) {
        auto readiness=NoteReadiness::Ready;
        if(pending && livePrograms_ && (pending->sourceMask&(std::uint32_t(1)<<liveProgramsChannel_)) &&
           (!pending->liveProgramRouting ||
            pending->liveProgramRouting->epoch!=inputParameterEpoch_.load(std::memory_order_acquire)))readiness=NoteReadiness::Failed;
        else if(pending && pending->futureTempoEdit &&
                (loopEnabled() || programSourceMask() || midiLoopRecording_.load(std::memory_order_relaxed)))
            readiness=NoteReadiness::Failed;
        else if(pending && pending->requiresUnchangedPrefix && position_>=pending->safeUntil &&
                !(position_==pending->safeUntil && pending->sourceOnsetBoundary &&
                  (!loopEnabled() || position_<plan_.loopEnd) && !cursorConsumed()))
            readiness=NoteReadiness::Failed;
        else if(pending && (pending->hasMidiPitchRetarget || pending->hasMidiGateEdits || pending->midiControlMask)){
            const auto gates=pending->hasMidiGateEdits?prepareMidiVoiceBatch(*pending):NoteReadiness::Ready;
            const auto pitches=pending->hasMidiPitchRetarget?midiPitchReadiness(*pending):NoteReadiness::Ready;
            const bool controls=!pending->midiControlMask || prepareMidiControlBatch(*pending);
            readiness=!controls || gates==NoteReadiness::Failed || pitches==NoteReadiness::Failed?NoteReadiness::Failed:gates==NoteReadiness::Pending || pitches==NoteReadiness::Pending?NoteReadiness::Pending:NoteReadiness::Ready;
        }
        if(pending && (pending->sourceMask&restartNeedsNativeStopMask_.load(std::memory_order_acquire)))
            readiness=NoteReadiness::Failed;
        if(pending && !pending->sources.empty() && readiness!=NoteReadiness::Failed){
            const auto sourceReadiness=sourcesReady(*pending);
            readiness=sourceReadiness==NoteReadiness::Failed?NoteReadiness::Failed:
                sourceReadiness==NoteReadiness::Pending || readiness==NoteReadiness::Pending?NoteReadiness::Pending:NoteReadiness::Ready;
        }
        if(pending && readiness==NoteReadiness::Ready && pending->sf2Restore && !stageSf2Restore(*pending))readiness=NoteReadiness::Failed;
        // A prepared exact-frame state may not be applied on a later callback.
        if(pending && pending->adoptionTime && readiness==NoteReadiness::Pending)readiness=NoteReadiness::Failed;
        if(readiness==NoteReadiness::Pending){
            sourceWaitFrames_+=frames;if(sourceWaitFrames_>=std::uint64_t(sampleRate_*10))readiness=NoteReadiness::Failed;
        }
        // Only take the request observed and checked above. A producer may
        // publish after an empty load; that request waits for the next check.
        if(pending && readiness!=NoteReadiness::Pending)if(auto *update=pendingPlan_.exchange(nullptr,std::memory_order_acq_rel)){
            sourceWaitFrames_=0;
            if(readiness==NoteReadiness::Ready && (!update->loopPublication || update->loopPublication->claim())){
                const auto previousReplayMask=historyReplayMask_,previousNoteReplayMask=sf2NoteReplayMask_;
                const bool programReady=!update->programNotes || (programSources_ && position_<update->safeUntil && programSources_->canAdoptNoteUpdate(*update->programNotes));
                // A program-plan checkpoint can expire while queued. Check it
                // before publishing any new source pointer or route.
                bool controlsReady=true;
                std::uint32_t stagedBoundaryControllers=0;
                if(programReady)for(auto &source:update->sources){
                    if(!update->primedSourceRestart)for(const auto &checkpoints:source.restartControllers){
                        const auto next=std::upper_bound(checkpoints.begin(),checkpoints.end(),midiEvent_,
                            [](auto consumed,const auto &checkpoint){return consumed<checkpoint.consumed;});
                        if(next==checkpoints.begin())continue;
                        const auto &checkpoint=*std::prev(next);
                        if(!checkpoint.state.empty() && !source.instrument->restoreMidiControlState(checkpoint.address,checkpoint.state))
                            controlsReady=false;
                    }
                    if(!controlsReady)continue;
                    if(!audioSourceQuiesced(source.channel)){
                        if(update->auditionReplayMask&(std::uint32_t(1)<<source.channel)){
                            controlsReady=stageSourceReplayAudition(source,update->plan.loopEnd);
                            continue;
                        }
                        const auto *previous=dynamic_cast<const Sf2Instrument *>(audioInstruments_[source.channel]);
                        auto *incoming=dynamic_cast<Sf2Instrument *>(source.instrument.get());
                        if(previous && incoming){
                            const auto bit=std::uint32_t(1)<<source.channel;
                            if(!(untrackedAuditionMask_.load(std::memory_order_acquire)&bit)){
                                controlsReady=incoming->inheritAuditionControls(*previous);
                                source.sf2AuditionControlsCarried=controlsReady;
                                continue;
                            }
                            if(!incoming->inheritAuditionPrograms(*previous)){
                                controlsReady=false;
                                continue;
                            }
                        }
                        if(nativeAuditionMix(audioInstruments_[source.channel]) && nativeAuditionMix(source.instrument.get())){
                            const auto &mix=restartPreviewControls_[source.channel];
                            for(std::size_t i=0;controlsReady && i<mix.count;++i){
                                const auto &cc=mix.values[i];
                                if(isAuditionStateController(cc.controller))
                                    controlsReady=source.instrument->controlChange({0,cc.channel},cc.controller,cc.value);
                            }

                        }
                        continue;
                    }
                    const bool restoringMirror=programSources_ && source.manualMirror &&
                        source.descriptor.kind=="vst3";
                    if(restoringMirror && !programSources_->inheritOrdinaryRestartMirror(source.channel,
                        *source.manualMirror,*source.instrument,update->plan,renderedFrames_)){
                        controlsReady=false;
                        continue;
                    }
                    // Apply the current automation after the MIDI checkpoint
                    // and before this frame's CC and notes, as in playback.
                    const auto quantumFloor=sourceQuantumFloor();
                    const auto &automationFrames=update->plan.pluginAutomationFrames;
                    const auto boundary=std::upper_bound(automationFrames.begin(),automationFrames.end(),position_);
                    auto controlFrame=(position_/32)*32;
                    if(boundary!=automationFrames.begin())controlFrame=std::max(controlFrame,*std::prev(boundary));
                    for(std::size_t i=0;i<update->plan.pluginAutomation.size();++i){
                        const auto &curve=update->plan.pluginAutomation[i];
                        if(curve.isEffect() || curve.channel!=source.channel || curve.curve.points.empty() ||
                           !pluginAutomationReads_[i].load(std::memory_order_relaxed))continue;
                        const bool held=restoringMirror?source.manualMirror->mirroredManualActive(curve.parameter):
                            programSources_ && programSources_->ordinaryManualActive(curve.channel,curve.parameter);
                        if(held)continue;
                        const auto value=curve.controlValueAt(controlFrame,quantumFloor);
                        if(!source.instrument->setAutomationParameter(curve.parameter,value)){controlsReady=false;break;}
                    }
                    if(!controlsReady)continue;
                    for(auto i=midiEvent_;i<update->plan.midiEvents.size() &&
                            update->plan.midiEvents[i].frame==position_;++i){
                        const auto &event=update->plan.midiEvents[i];
                        if(event.channel!=source.channel)continue;
                        if(!dispatchMidiPlayback(*source.instrument,update->plan,event)){
                            controlsReady=false;
                            break;
                        }
                        stagedBoundaryControllers|=std::uint32_t(1)<<source.channel;
                    }
                    // The arrangement can acquire a MIDI context on this
                    // very frame. Do not let audition CC claim it first or
                    // overwrite a parameter leased through an alias.
                    const auto &previewControls=restartPreviewControls_[source.channel];
                    if(previewControls.overflow)controlsReady=false;
                    const auto capabilities=source.instrument->midiCCCapabilities();
                    for(std::size_t i=0;controlsReady && i<previewControls.count;++i){
                        const auto &cc=previewControls.values[i];
                        const MidiControlAddress address{0,cc.channel};
                        if(capabilities.supports(cc.channel,cc.controller) &&
                           source.instrument->canAcceptMidiContext(address) &&
                           !source.instrument->controlChange(address,cc.controller,cc.value))controlsReady=false;
                    }
                }
                const auto primaryRestart=audioQuiescedSource_;
                const auto preflightBefore=restartPreflightMask_.load(std::memory_order_relaxed);
                const auto activeSource=primaryRestart>=0?std::uint32_t(1)<<primaryRestart:0u;
                const auto restartingSources=update->sourceMask&(activeSource|preflightBefore);
                // Let pending controllers reach the tracks before their same-frame notes.
                const bool onsetDeadline=update->sourceOnsetBoundary && position_==update->safeUntil;
                const bool nativeEdits=update->hasMidiGateEdits || update->midiControlMask || update->hasMidiPitchRetarget;
                // A restart requested after compilation can invalidate the ordinary-swap contract.
                if(nativeEdits && restartingSources && !update->linearProgramReplacement)controlsReady=false;
                const bool deferUnchangedBoundary=!update->sources.empty() && !restartingSources &&
                    (nativeEdits?(!update->linearProgramReplacement && !update->replaySourceMask && !cursorConsumed()):
                        (onsetDeadline || (event_<plan_.events.size() && plan_.events[event_].frame==position_)));
                if(programReady && controlsReady && !update->sources.empty() && !restartingSources)installSources(*update);
                if(programReady && controlsReady &&
                   ((position_<update->safeUntil && !update->sourceMask) || reconcilePlayback(*update,restartingSources,deferUnchangedBoundary)) &&
                   (!update->hasMidiPitchRetarget || retargetMidiPlayback(*update))){
                    // After commit, editor changes still enter the outgoing controller until reclamation.
                    for(auto &source:update->sources)
                        if(source.previousQuiesced && source.previous && source.instrument &&
                           source.native && source.native->restartProjectEdits)
                            publishDirectVst3RestartEditRoute(*source.previous,*source.instrument,
                                                            *source.native->restartProjectEdits);
                    if(restartingSources){
                        const auto frame=position_+loopOffset_;
                        sourceRestartAdoptedFrame_.store(frame,std::memory_order_release);
                        if(mixerBusObserver_)for(auto bits=restartingSources;bits;bits&=bits-1)
                            mixerBusObserver_->sourceRestart(std::size_t(std::countr_zero(bits)),
                                MixerBusObserver::SourceRestartStage::Adopted,frame);
                    }
                    if(update->programNotes)programSources_->adoptNoteUpdate(*update->programNotes);
                    const bool prefix=position_<update->safeUntil;
                    const bool gatesConsumed=cursorConsumed();const auto sf2Mask=update->sf2Restore?update->sf2Restore->mask():0;
                    if(update->sf2Restore)update->sf2Restore->commit();
                    if(update->midiControlMask)applyMidiControlBatch(sf2Mask);if(update->hasMidiGateEdits)applyMidiVoiceBatch(sf2Mask);if(update->midiControlMask)applyPlaybackTailBatch(sf2Mask);
                    const bool consumed=event_==std::upper_bound(plan_.events.begin(),plan_.events.end(),position_,[](auto frame,const auto &e){return frame<e.frame;})-plan_.events.begin();
                    std::uint32_t preparedTempoTracks=0;
                    for(auto &entry:update->tempoLoopOnsets){
                        static_cast<SamplerInstrument &>(*audioInstruments_[entry.channel]).swapTempoOnsets(*entry.batch);
                        preparedTempoTracks|=std::uint32_t(1)<<entry.channel;
                    }
                    adoptSourceLatencyGrowth(*update);
                    restoredBoundaryControllers=stagedBoundaryControllers;
                    const auto cursorIn=[&](const auto &events,bool afterBoundary){
                        return std::size_t(afterBoundary?
                            std::upper_bound(events.begin(),events.end(),position_,[](auto frame,const auto &e){return frame<e.frame;})-events.begin():
                            std::lower_bound(events.begin(),events.end(),position_,[](const auto &e,auto frame){return e.frame<frame;})-events.begin());
                    };
                    PlanCursors next{event_,midiEvent_};
                    const bool resetMidi=update->midiControlMask || update->futureMidiMask || update->replaySourceMask || update->futureNativeControlMask;
                    if(resetMidi)next.midi=cursorIn(update->plan.midiEvents,gatesConsumed);
                    if(deferUnchangedBoundary){
                        next.note=cursorIn(update->plan.events,false);
                        deferredSourceBoundary=true;
                    }else if(update->hasMidiGateEdits || update->midiControlMask)next.note=cursorIn(update->plan.events,gatesConsumed);
                    else if(update->hasMidiPitchRetarget || restartingSources)next.note=cursorIn(update->plan.events,consumed);
                    else if(!prefix || update->sourceMask)next.note=cursorIn(update->plan.events,true);
                    adoptPlaybackPlan(*update,prefix && !update->sourceMask?std::optional{next}:std::nullopt);
                    ++renderEpoch_;
                    if(update->hasTimedTempoOnsets())invalidateTempoPreparation(preparedTempoTracks);
                    else if(update->tempoPreparationChanges)invalidateTempoPreparation(update->tempoPreparationChanges);
                    if(update->replacementMidi || resetMidi)update->midiAdopted=true;
                    if(!update->hasMidiGateEdits && !update->midiControlMask && !update->hasMidiPitchRetarget && restartingSources){
                        // The replacement already reconciled its boundary notes.
                        // Other tracks still need normal controller-before-note dispatch.
                        if(!update->primedSourceRestart)restoredBoundarySources=restartingSources;
                        restoredBoundaryAutomation=restartingSources;
                    }
                    event_=next.note;
                    midiEvent_=next.midi;
                    resetPrefetchCursor(event_);finished_.store(false,std::memory_order_relaxed);
                    applyPlaybackRoutes(*update);
                    if(update->loopPublication)update->loopPublication->finish(true);
                    if(!update->sources.empty()){
                        commitTempoAuditions(*update);
                        for(const auto &source:update->sources)
                            if(!source.previousAdditionalOutputs.empty()){
                                auto &fade=sourceRestartFades_[source.channel];
                                fade.additionalGap=false;
                                fade.additionalRemaining=0;
                            }

                        for(auto &source:update->sources)if(!source.previousQuiesced &&
                            !(update->auditionReplayMask&(std::uint32_t(1)<<source.channel))){
                            const bool previousNative=nativeAuditionMix(source.previous);
                            const bool restoreGates=previousNative && nativeAuditionMix(source.instrument.get());
                            const auto *previousSf2=dynamic_cast<const Sf2Instrument *>(source.previous);
                            auto *incomingSf2=dynamic_cast<Sf2Instrument *>(source.instrument.get());
                            for(auto &live:*livePreview_)if(live.id && live.channel==source.channel){
                                if(previousNative && !restoreGates){
                                    // The replacement cannot take ownership of this native pedal gate.
                                    if(live.released){live={};continue;}
                                    live.sostenutoCaptured=false;
                                }
                                auto &instrument=*source.instrument;
                                const MidiControlAddress address{0,mpeInputNoteChannel(instrument,live.midiChannel,live.mpeMember)};
                                const bool started=previousSf2 && incomingSf2?
                                    incomingSf2->restoreAuditionNote(*previousSf2,live.id,live.hz,live.velocity,address):
                                    instrument.seekNoteWithMidi(live.id,live.hz,live.velocity,
                                        live.historyAt(renderedFrames_,sampleRate_),address);
                                if(!started)continue;
                                if(live.pressure>=0 && instrument.supportsPressure())instrument.setPressure(live.id,live.pressure);
                                if(live.brightness>=0 && instrument.supportsBrightness())instrument.setBrightness(live.id,live.brightness);
                                if(restoreGates && (live.released || live.sostenutoCaptured) &&
                                   !instrument.restoreMidiNoteState(live.id,live.released,live.sostenutoCaptured))
                                    sourceProcessingError_=true;
                            }
                        }
                        sourceTransition_=update;sourceFadeCursor_=0;update=nullptr;
                    }
                }else{
                    if(update->sf2Restore)update->sf2Restore->rollback();
                    if(update->sourcesAdopted){
                        for(auto &source:update->sources){
                            if(auto &audition=tempoAudition_[source.channel]){
                                auto *sampler=dynamic_cast<SamplerInstrument *>(source.previous);
                                if(source.tempoAuditionPrepared)audition->bindPrepared(*sampler);
                                else audition->bind(sampler,renderedFrames_);
                            }
                            audioInstruments_[source.channel]=source.previous;
                            if(source.previousQuiesced)
                                sourceRestartDrainRemaining_[source.channel]=source.previousRestartDrain;
                            if(programSources_)programSources_->swapManualMirror(source.channel,source.manualMirror);
                            audioAdditionalOutputPorts_[source.channel].swap(source.previousAdditionalOutputs);
                            audioRoutes_[source.channel].swap(source.routes);
                            for(std::size_t output=0;output<32;++output)std::swap(sourceDelays_[source.channel][output],(*source.delays)[output]);
                        }
                        audioQuiescedSource_=primaryRestart;
                        if(primaryRestart>=0 && (update->sourceMask&activeSource)){
                            sourceRestartRequest_.store(primaryRestart,std::memory_order_release);
                            sourceRestartAck_.store(primaryRestart,std::memory_order_release);
                        }
                        restartPreflightMask_.store(preflightBefore,std::memory_order_release);
                        historyReplayMask_=previousReplayMask;sf2NoteReplayMask_=previousNoteReplayMask;
                        sourceTransitionMask_.store(0,std::memory_order_release);
                        streamingSources_=std::any_of(audioSources().begin(),audioSources().end(),[](const auto *source){return source->usesStreaming();});
                    }
                    update->sourcesAdopted=false;
                    if(!update->hasGuardedNativeUpdate() && !update->futureMidiPublication)planRejected_.store(true,std::memory_order_release);
                }
            }else {
                if(update->sf2Restore && update->sf2Restore->state()!=Sf2PreparedRestore::State::Rejected)update->sf2Restore->reject(Sf2PreparedRestore::Error::Import);
                if(!update->hasGuardedNativeUpdate() && !update->futureMidiPublication)planRejected_.store(true,std::memory_order_release);
            }
            if(update){
                if(update->loopPublication)update->loopPublication->reject();
                retiredPlan_.store(update,std::memory_order_release);
            }
        }
    }
    const bool hasDeviceClock=previewClock.nsPerFrame>0;
    const auto midiNs=hasDeviceClock?previewClock.ns:clockNs;
    const auto midiClockRate=hasDeviceClock?1e9/previewClock.nsPerFrame:sampleRate_;
    const auto deviceFrameNs=hasDeviceClock?previewClock.nsPerFrame:0.;
    const auto devicePhaseNs=hasDeviceClock?previewClock.roundingRemainder:0.;
    const auto publishMidiClocks=[&](std::int64_t frame,std::int64_t captureFrame,std::uint32_t count){
        const auto spanNs=hasDeviceClock?previewClock.advanced(count).ns-midiNs:0;
        midiClock_.publish(frame,count,midiClockRate,midiNs,spanNs,deviceFrameNs,devicePhaseNs);
        captureClock_->publish(captureFrame,count,midiClockRate,midiNs,spanNs,deviceFrameNs,devicePhaseNs);
    };
    if (!postroll_ && countIn_.remaining() && !inputOnly_.load(std::memory_order_relaxed)) {
        // The project cursor is parked, but workers can fill its lookahead
        // before the first musical callback consumes the prepared onsets.
        if(!auditionOnly_.load(std::memory_order_relaxed))prefetchSources(frames);
        const auto count = std::uint32_t(std::min<std::uint64_t>(frames, countIn_.remaining()));
        publishMidiClocks(-1,-1,count);
        for(std::size_t channel=0;channel<instruments_.size();++channel)
            if(!audioSourceQuiesced(channel))audioInstruments_[channel]->publishUiEventClock(-1,count,sampleRate_,clockNs);
        for(std::size_t bus=0;bus<audioEffects_.size();++bus)for(std::size_t slot=0;slot<8;++slot)
            if(auto *plugin=audioEffects_[bus][slot];plugin && !effectQuiesced(bus,slot))plugin->publishUiEventClock(-1,count,sampleRate_,clockNs);
        countInRender_=true;
        renderSegment(output,int(count));
        countInRender_=false;
        float peak=0;
        for(std::size_t i=0;i<std::size_t(count)*2;++i)peak=std::max(peak,std::abs(output[i]));
        countInRemaining_.store(countIn_.remaining(), std::memory_order_relaxed);
        peak_.store(peak, std::memory_order_relaxed);
        if (count < frames) {
            renderBlockAt(output + 2 * count, frames - count,clockNs+std::uint64_t(double(count)*1e9/sampleRate_),
                      previewClock.advanced(count));
            peak_.store(std::max(peak, peak_.load(std::memory_order_relaxed)),
                        std::memory_order_relaxed);
        }
        return;
    }
    const auto clockFrame=postroll_ || auditionOnly_.load(std::memory_order_relaxed) || inputOnly_.load(std::memory_order_relaxed) || loopEnabled()?-1:std::int64_t(position_);
    const auto recordingFrame=postroll_ || auditionOnly_.load(std::memory_order_relaxed) || inputOnly_.load(std::memory_order_relaxed)?-1:std::int64_t(position_+loopOffset_);
    publishMidiClocks(clockFrame,recordingFrame,frames);
    for(std::size_t channel=0;channel<instruments_.size();++channel)
        if(!audioSourceQuiesced(channel))audioInstruments_[channel]->publishUiEventClock(clockFrame,frames,sampleRate_,clockNs);
    for(std::size_t bus=0;bus<audioEffects_.size();++bus)for(std::size_t slot=0;slot<8;++slot)
        if(auto *plugin=audioEffects_[bus][slot];plugin && !effectQuiesced(bus,slot))plugin->publishUiEventClock(clockFrame,frames,sampleRate_,clockNs);
    previewBlockNs_=midiNs;
    previewBlockRate_=midiClockRate;
    previewDeviceFrameNs_=deviceFrameNs;
    previewDevicePhaseNs_=devicePhaseNs;
    previewBlockFrame_=renderedFrames_;
    drainPreview(true,false,frames);
    if (auditionOnly_.load(std::memory_order_relaxed) || inputOnly_.load(std::memory_order_relaxed)) {
        std::uint32_t offset=0;
        while(offset<frames){
            drainPreview();
            const auto count=nextPreviewFrames(frames-offset);
            if(!count)continue;
            renderSegment(output+2*offset,int(count));offset+=count;
        }
        float peak = 0;
        for (std::size_t i = 0; i < std::size_t(frames) * 2; ++i)
            peak = std::max(peak, std::abs(output[i]));
        // Reserve 12 dB for overlapping plugin releases on the standalone
        // keyboard monitor. Keep velocity, pitch and the insert chain intact.
        if(rollPreviewHeadroom_.load(std::memory_order_relaxed) && auditionOnly_.load(std::memory_order_relaxed)) {
            const float gain=peak>3.8f?.95f/peak:.25f;
            for(std::size_t i=0;i<std::size_t(frames)*2;++i)output[i]*=gain;
            peak*=gain;
        }
        peak_.store(peak, std::memory_order_relaxed);
        return;
    }
    if(postroll_){
        renderSegment(output,int(frames));
        position_+=frames; // Automation/PDC keep their timeline; the visible cut position is held.
        float peak=0;for(std::size_t i=0;i<std::size_t(frames)*2;++i)peak=std::max(peak,std::abs(output[i]));
        peak_.store(peak,std::memory_order_relaxed);
        return;
    }
    std::uint32_t offset = 0;
    prefetchSources(frames);
    bool deferredLoopActivation=false;
    while (offset < frames) {
        PlanUpdate *boundaryUpdate=nullptr;
        bool poolAdopted=false,publicationAllowed=false;
        std::optional<std::uint64_t> activationBoundary;
        if(!deferredLoopActivation && !loopEnabled() && !postroll_ &&
           !midiLoopRecording_.load(std::memory_order_relaxed) && !retiredPlan_.load(std::memory_order_acquire)){
            auto *ready=pendingPlan_.load(std::memory_order_acquire);
            if(ready && ready->activatesPreparedLoop() && *ready->loopActivationToken==loopModeToken()){
                auto &receipt=*ready->loopPublication;
                if(receipt.phase()==LoopPlaybackPublication::Phase::Queued){
                    activationBoundary=std::min(ready->plan.loopEnd,plan_.length);
                    if(position_>=*activationBoundary && receipt.claim()){
                        deferredLoopActivation=true;
                        programSources_->advanceManualClock(renderedFrames_);
                        const EngineProgramSources::LoopActivation request{*ready->loopActivationToken,position_};
                        if(programSources_->tryAdoptLoopUpdate(*ready->programLoop,false,request)){
                            boundaryUpdate=pendingPlan_.exchange(nullptr,std::memory_order_acq_rel);
                            poolAdopted=publicationAllowed=true;
                        }else if(ready->programLoop->rejected() || request.token!=loopModeToken()){
                            auto *rejected=pendingPlan_.exchange(nullptr,std::memory_order_acq_rel);
                            receipt.finish(false);
                            retiredPlan_.store(rejected,std::memory_order_release);
                        }else receipt.retry();
                    }
                }
            }
        }
        const bool wrappedLoop=poolAdopted || (loopEnabled() && position_>=plan_.loopEnd);
        bool recordOpening=false;
        if(wrappedLoop){
            if(programSources_)programSources_->advanceManualClock(renderedFrames_);
            const bool recording=midiLoopRecording_.load(std::memory_order_relaxed);
            if(recording)recordSf2LoopCompletion();
            else sf2RecordingLoopStart_.reset();
            if(!poolAdopted && !retiredPlan_.load(std::memory_order_acquire)){
                auto *ready=pendingPlan_.load(std::memory_order_acquire);
                if(ready && ready->loopBoundary && !ready->activatesPreparedLoop() &&
                   (recording || ready->loopPublication)){
                    publicationAllowed=(!recording || midiLoopPublicationAllowed_.load(std::memory_order_acquire)) &&
                        (!recording || !(ready->loopRangeEdit || ready->futureTempoEdit));
                    auto *receipt=ready->loopPublication.get();
                    if(ready->futureMidiPublication){
                        const auto targets=ready->createdLoopProgramMask|(ready->futureMidiMask&~programSourceMask());
                        publicationAllowed=!recording && !(sourcePreviewControlMask_.load(std::memory_order_acquire)&targets) &&
                            std::none_of(livePreview_->begin(),livePreview_->end(),[&](const auto &voice){
                                return voice.id && (targets&(std::uint32_t(1)<<voice.channel));
                            });
                    }
                    if(ready->programSourceReplacementMask){
                        const auto changedLiveControls=sourcePreviewControlMask_.load(std::memory_order_acquire);
                        publicationAllowed=publicationAllowed && !recording &&
                            !(changedLiveControls&ready->programSourceReplacementMask) &&
                            std::all_of(ready->sources.begin(),ready->sources.end(),[](const auto &source){
                                return source.native && source.native->phase.load(std::memory_order_acquire)==PreparedPluginSource::Phase::Ready;
                            });
                    }
                    if(!publicationAllowed || (receipt && receipt->phase()==LoopPlaybackPublication::Phase::Cancelled)){
                        boundaryUpdate=pendingPlan_.exchange(nullptr,std::memory_order_acq_rel);publicationAllowed=false;
                        if(receipt)receipt->reject();
                    // Keep the current plan at seams that leave more of
                    // this callback than the replacement has prepared.
                    }else if((!ready->tempoLoopOpeningFrames || frames-offset<=ready->tempoLoopOpeningFrames) &&
                             (!receipt || receipt->claim())){
                        if(!ready->programLoop){boundaryUpdate=pendingPlan_.exchange(nullptr,std::memory_order_acq_rel);}
                        // Automation capture shares the recording loop clock,
                        // but replacing only its curves still has the audio
                        // seam of an ordinary wrap. Only MIDI takes layer an
                        // outgoing release past the latency drain.
                        else if(programSources_ && (ready->loopRangeEdit || ready->futureTempoEdit ||
                                (ready->plan.loopStart==plan_.loopStart && ready->plan.loopEnd==plan_.loopEnd)) &&
                                programSources_->tryAdoptLoopUpdate(*ready->programLoop,recording && !ready->automationOnlyLoop)){
                            boundaryUpdate=pendingPlan_.exchange(nullptr,std::memory_order_acq_rel);poolAdopted=true;
                        }else if(ready->programLoop->rejected()){
                            boundaryUpdate=pendingPlan_.exchange(nullptr,std::memory_order_acq_rel);publicationAllowed=false;
                            if(receipt)receipt->finish(false);
                        }else if(receipt)receipt->retry();
                    }
                }
            }
            if(poolAdopted && boundaryUpdate->programSourceReplacementMask){
                installProgramSourceReplacement(*boundaryUpdate);
            }
            const auto wrapSources=poolAdopted?boundaryUpdate->unchangedLoopProgramMask:UINT32_MAX;
            if(programSources_ && wrapSources && !programSources_->loop(wrapSources)){
                if(boundaryUpdate){if(boundaryUpdate->loopPublication)boundaryUpdate->loopPublication->finish(false,true);retiredPlan_.store(boundaryUpdate,std::memory_order_release);}
                sourceProcessingError_=true;finished_=true;std::fill_n(output+offset*2,(frames-offset)*2,0.f);break;
            }
            ++renderEpoch_;
            // Independent playback loops its private receiver. The editable
            // receiver still owns any live audition keys on that track.
            const auto independentSources=programSourceMask();
            if(!recording)for(auto &voice:*livePreview_)
                if(voice.id && !(independentSources&(std::uint32_t(1)<<voice.channel)))voice={};
            std::uint32_t carriedTempoAuditions=0;
            for (std::size_t channel=0;channel<instruments_.size();++channel){
                auto *instrument=audioInstruments_[channel];
                if(audioSourceQuiesced(channel) || instrument->processingSuspendedForRestart())continue;
                const auto bit=std::uint32_t(1)<<channel;
                if(!recording && (independentSources&bit))continue;
                if(const auto &audition=tempoAudition_[channel]){
                    if(audition->retainsLoopState()){
                        // Live audition keeps a monotonic render clock across a score wrap.
                        static_cast<SamplerInstrument &>(*instrument).rewindTempoScore(audition->scope(),recording);
                        carriedTempoAuditions|=bit;
                        continue;
                    }
                    if(!recording)audition->cancel(renderedFrames_);
                }
                if(recording)instrument->releaseAllNotes((std::uint64_t(1)<<62)-1);
                // A newly adopted program pool still needs the ordinary
                // receiver's queued latency samples. Its keys were released
                // at adoption; a hard reset here would erase that audio.
                else if(!programSources_ || !programSources_->drainingOrdinarySource(channel))instrument->silence();
            }
            if(sourceTransition_ && sourceTransition_->replaySourceMask)finishSourceTransition(position_+loopOffset_);
            if(sourceTransition_ && sourceHadAudio_){
                for(auto &source:sourceTransition_->sources)if(source.previous && !source.previousQuiesced){if(recording)source.previous->releaseAllNotes((std::uint64_t(1)<<62)-1);else source.previous->silence();}
                const auto &events=sourceTransition_->previousSourceEvents;
                sourceOldEvent_=std::lower_bound(events.begin(),events.end(),plan_.loopStart,[](const auto &e,auto frame){return e.event.frame<frame;})-events.begin();
                // The fading receiver also attacks held notes before its next render.
                for(auto &source:sourceTransition_->sources)
                    if(source.previous && !source.previousQuiesced && !source.previousFailed)
                        applyPreviousSourceAutomation(source,plan_.loopStart,plan_.loopStart);
                for(auto event:sourceTransition_->plan.loopHeld){
                    event.on=true;event.elapsedSeconds+=double(plan_.loopStart-event.frame)/sampleRate_;event.frame=plan_.loopStart;
                    dispatchPreviousSource(event);
                    const auto source=std::find_if(sourceTransition_->sources.begin(),sourceTransition_->sources.end(),[&](const auto &s){return s.channel==event.channel;});
                    if(source!=sourceTransition_->sources.end() && source->previous && !source->previousQuiesced)restoreExpressions(*source->previous,event);
                }
            }
            if(boundaryUpdate && publicationAllowed && (boundaryUpdate->loopRangeEdit || boundaryUpdate->futureTempoEdit)){
                automationClock_.markRetime();
                const auto unfolded=position_+loopOffset_;
                const auto start=boundaryUpdate->plan.loopStart;
                // A forward jump can land beyond the unfolded cursor. In
                // that case advance the transport clock along with the jump.
                loopOffset_=unfolded>=start?unfolded-start:0;
                for(auto &entry:boundaryUpdate->loopRangeTempo){
                    auto &sampler=static_cast<SamplerInstrument &>(*audioInstruments_[entry.channel]);
                    auto &prepared=static_cast<SamplerInstrument &>(*entry.preparation);
                    if(boundaryUpdate->futureTempoEdit)sampler.adoptTempoTimeline(prepared);
                    else sampler.swapLoopRangePreparation(prepared);
                }
            }else loopOffset_+=position_-plan_.loopStart;
            for(std::size_t i=0;i<instruments_.size();++i)
                if(auto *sampler=dynamic_cast<SamplerInstrument *>(audioInstruments_[i]))sampler->beginPreparedRangeLoop(loopOffset_);
            if(boundaryUpdate){
                if(publicationAllowed){
                    for(auto &entry:boundaryUpdate->tempoLoopOnsets)
                        static_cast<SamplerInstrument &>(*audioInstruments_[entry.channel]).swapTempoOnsets(*entry.batch,loopOffset_);
                    adoptPlaybackPlan(*boundaryUpdate);
                    applyPlaybackRoutes(*boundaryUpdate);
                    boundaryUpdate->midiAdopted=bool(boundaryUpdate->replacementMidi);
                    invalidateTempoPreparation();
                }
                if(boundaryUpdate->loopPublication)boundaryUpdate->loopPublication->finish(publicationAllowed);
                if(publicationAllowed && boundaryUpdate->automationTailFrames){
                    automationTransition_=boundaryUpdate;
                    automationTransitionStart_=renderedFrames_;
                }else retiredPlan_.store(boundaryUpdate,std::memory_order_release);
            }
            position_ = plan_.loopStart;
            sf2ReplayFrame_=position_;sf2ReplayOrigin_=Sf2ReplayOrigin::Loop;historyReplayMask_=sf2NoteReplayMask_=0;
            for(std::size_t i=0;i<instruments_.size();++i){
                if(!recording && supportsSourceReplay(audioInstruments_[i]))historyReplayMask_|=std::uint32_t(1)<<i;
                if(dynamic_cast<Sf2Instrument *>(audioInstruments_[i]))sf2NoteReplayMask_|=std::uint32_t(1)<<i;
            }
            event_ = plan_.loopEvent;
            midiEvent_=std::lower_bound(plan_.midiEvents.begin(),plan_.midiEvents.end(),position_,[](const auto &e,auto at){return e.frame<at;})-plan_.midiEvents.begin();
            for(std::size_t channel=0;channel<instruments_.size();++channel){
                auto *instrument=audioInstruments_[channel];
                if(audioSourceQuiesced(channel) || instrument->processingSuspendedForRestart())continue;
                if(!(carriedTempoAuditions&(std::uint32_t(1)<<channel)))instrument->clearMidiControls(true);
                if(recording)if(auto *sf2=dynamic_cast<Sf2Instrument *>(instrument))
                    sf2->beginRecordingLoopIteration();
            }
            for(const auto &context:plan_.loopMidi){
                if(audioSourceQuiesced(context.channel) ||
                   (programSources_ && programSources_->source(context.channel)))continue;
                auto &instrument=*audioInstruments_[context.channel];
                if(instrument.processingSuspendedForRestart())continue;
                if(!instrument.restoreMidiControlState(context.address,context.state) &&
                   !rejectedDuringRestart(instrument,offline_))sourceProcessingError_.store(true,std::memory_order_release);
                if(!instrument.processingSuspendedForRestart())
                    instrument.setMidiExpressionResets(context.address,context.pressureReset,context.brightnessReset);
            }
            resetPrefetchCursor(event_);prefetchSources(frames);
            recordOpening=recording && sf2NoteReplayMask_;
        }
        if(programSources_)programSources_->advanceManualClock(renderedFrames_);
        // A same-sample Note On must see its automation value, including the
        // first sample after a loop. Prepared histories already use this order.
        // Preview/manual events follow this block and keep their precedence.
        if((wrappedLoop && !plan_.loopHeld.empty()) ||
           (event_<plan_.events.size() && plan_.events[event_].frame<=position_) ||
           (midiEvent_<plan_.midiEvents.size() && plan_.midiEvents[midiEvent_].frame<=position_)){
            const auto quantumFloor=sourceQuantumFloor();
            const auto next=std::upper_bound(plan_.pluginAutomationFrames.begin(),plan_.pluginAutomationFrames.end(),position_);
            auto controlFrame=(position_/32)*32;if(next!=plan_.pluginAutomationFrames.begin())controlFrame=std::max(controlFrame,*std::prev(next));
            const auto *pluginLanes=plan_.mixerLanes?&plan_.mixerLanes->plugins:nullptr;
            for(std::size_t i=pluginLanes?pluginLanes->first[RenderPlan::MixerLanes::sourceGroup]:0;
                i<plan_.pluginAutomation.size();i=pluginLanes?pluginLanes->next[i]:i+1){
                const auto &curve=plan_.pluginAutomation[i];
                if(curve.isEffect() || audioSourceQuiesced(curve.channel) ||
                   (position_==restartBoundary && (restoredBoundaryAutomation&(std::uint32_t(1)<<curve.channel))) ||
                   (programSources_ && programSources_->source(curve.channel)))continue;
                auto *plugin=audioInstruments_[curve.channel];
                if(plugin && !plugin->processingSuspendedForRestart() && (!programSources_ || !programSources_->ordinaryManualActive(curve.channel,curve.parameter)) && pluginAutomationReads_[i].load(std::memory_order_relaxed) &&
                   !plugin->automationReadHeld(curve.parameter,nativeTouchReads_[curve.channel].load(std::memory_order_relaxed)) &&
                   !curve.curve.points.empty()){
                    const auto value=curve.controlValueAt(controlFrame,quantumFloor);
                    if(!plugin->setAutomationParameter(curve.parameter,value)){
                        if(!rejectedDuringRestart(*plugin,offline_))automationError_.store(true);
                    }
                    else if(programSources_)programSources_->observeManualParameter(curve.channel,curve.parameter,value);
                }
            }
        }
        // Held notes are real attacks for many plug-ins. Submit the loop's
        // Read value before restoring them, even without a scored onset here.
        if(wrappedLoop){
            restoreMidiNotes(plan_.loopHeld,plan_.loopMidi,plan_.loopStart);
            if(recordOpening)recordSf2LoopOpening();
        }
        drainPreview();
        while(midiEvent_<plan_.midiEvents.size() && plan_.midiEvents[midiEvent_].frame<=position_){
            const auto &event=plan_.midiEvents[midiEvent_++];
            if(event.frame!=restartBoundary ||
               !(restoredBoundaryControllers&(std::uint32_t(1)<<event.channel)))
                dispatchMidiEvent(event);
        }
        restoredBoundaryControllers=0;
        while (event_ < plan_.events.size() && plan_.events[event_].frame <= position_) {
            const auto &e = plan_.events[event_++];
            if(e.frame==restartBoundary){
                if(restoredBoundarySources&(std::uint32_t(1)<<e.channel))continue;
                // The source fade keeps the accepted update alive until rendering.
                if(deferredSourceBoundary && sourceTransition_){
                    const auto &deltas=sourceTransition_->deltas;
                    const auto delta=std::ranges::lower_bound(deltas,e.id,{},&PlanUpdate::Delta::id);
                    if(delta!=deltas.end() && delta->id==e.id && !delta->midiPitchOnly && !delta->midiGateEdit &&
                       !dispatchSourceOnsetAtBoundary(*sourceTransition_,*delta,position_))continue;
                }
            }
            if(sf2Opening_ && e.on && e.frame==position_ && !sourceTransition_ &&
               !midiLoopRecording_.load(std::memory_order_relaxed) && !audioSourceQuiesced(e.channel) &&
               (!programSources_ || !programSources_->source(e.channel))){
                const auto started=sf2Opening_->take(*audioInstruments_[e.channel],plan_.events,event_-1,loopOffset_);
                if(started){event_+=started-1;continue;}
            }
            dispatchPlaybackEvent(e);
        }
        deferredSourceBoundary=false;
        auto count = std::uint64_t(nextPreviewFrames(frames-offset));
        if (event_ < plan_.events.size())
            count = std::min(count, plan_.events[event_].frame - position_);
        if(midiEvent_<plan_.midiEvents.size())count=std::min(count,plan_.midiEvents[midiEvent_].frame-position_);
        auto nextTempo =
            std::upper_bound(plan_.tempoFrames.begin(), plan_.tempoFrames.end(), position_);
        if (nextTempo != plan_.tempoFrames.end())
            count = std::min(count, *nextTempo - position_);
        if (loopEnabled())
            count = std::min(count, plan_.loopEnd - position_);
        else if(activationBoundary && !deferredLoopActivation && position_<*activationBoundary)
            count=std::min(count,*activationBoundary-position_);
        if (!count)
            continue;
        renderSegment(output + 2 * offset, int(count), position_==restartBoundary?restoredBoundaryAutomation:0);
        restoredBoundarySources=0;
        restoredBoundaryAutomation=0;
        offset += std::uint32_t(count);
        position_ += count;
    }
    float peak = 0;
    for (size_t i = 0; i < size_t(frames) * 2; ++i)
        peak = std::max(peak, std::abs(output[i]));
    peak_.store(peak, std::memory_order_relaxed);
    displayedPosition_.store(position_, std::memory_order_relaxed);
    capturePosition_.store(position_+loopOffset_,std::memory_order_relaxed);
    if (!loopEnabled() && event_ == plan_.events.size() &&
        position_ > plan_.length + std::max(std::uint64_t(sampleRate_*3),builtinTailFrames_.load(std::memory_order_relaxed)) + latency_)
        finished_.store(true, std::memory_order_relaxed);
}
std::pair<std::uint64_t,std::uint64_t> AudioEngine::exportFrameRange(double fromBeat,double toBeat) const {
    const auto frameAt=[&](double beat){return std::uint64_t(std::llround(plan_.tempo.secondsAt(beat)*sampleRate_));};
    const auto first=frameAt(fromBeat),last=toBeat==-1?plan_.length:frameAt(toBeat);
    if(first>=last || first>=plan_.length)throw std::invalid_argument("Export beat range is outside arrangement");
    return {first,last};
}
bool exportWav(const Document &d, const std::filesystem::path &sf2,
               const std::filesystem::path &path, double sr, const std::atomic<bool> *cancel,
               double tailSeconds, WavEncoding encoding, bool automaticTail, double silenceThresholdDb, double silenceWindowSeconds, MainThreadTasks *mainThreadTasks, const std::filesystem::path &workerExecutable,double fromBeat,double toBeat,
               unsigned outputChannels, std::atomic<float> *progress) {
    if(!std::isfinite(fromBeat) || fromBeat<0 || fromBeat>1e9 || !std::isfinite(toBeat) || (toBeat!=-1 && (toBeat<=fromBeat || toBeat>1e9)))throw std::invalid_argument("Invalid export beat range");
    if(toBeat!=-1 && (automaticTail || tailSeconds!=0))throw std::invalid_argument("Fixed export ranges do not include release tails");
    if ((outputChannels != 1 && outputChannels != 2) ||
        !std::isfinite(sr) || sr < 8000 || sr > 384000 || std::floor(sr) != sr ||
        !std::isfinite(tailSeconds) || tailSeconds < 0 || tailSeconds > 120 ||
        !std::isfinite(silenceThresholdDb) || silenceThresholdDb < -144 || silenceThresholdDb > -20 ||
        !std::isfinite(silenceWindowSeconds) || silenceWindowSeconds < .05 || silenceWindowSeconds > 120)
        throw std::invalid_argument("Invalid export sample rate or tail length");
    int subtype;
    switch (encoding) {
    case WavEncoding::Float32: subtype = SF_FORMAT_FLOAT; break;
    case WavEncoding::Pcm16: subtype = SF_FORMAT_PCM_16; break;
    case WavEncoding::Pcm24: subtype = SF_FORMAT_PCM_24; break;
    default: throw std::invalid_argument("Invalid WAV encoding");
    }
    if (std::filesystem::exists(path))
        throw std::runtime_error("Output exists; choose a new filename");
    auto temporary = path;
    temporary += ".tmp";
    if (std::filesystem::exists(temporary))
        throw std::runtime_error("Temporary output exists; choose a new filename");
    struct Cleanup {
        std::filesystem::path file;
        ~Cleanup() {
            std::error_code ec;
            std::filesystem::remove(file, ec);
        }
    } cleanup{temporary};
    // A headless worker has its own plugin main thread. Keep its entire proxy
    // lifetime on the export thread, including ticks, tail queries and teardown.
    const bool needsUI=mainThreadTasks && workerExecutable.empty() &&
        (std::ranges::any_of(d.channels,[](const auto &ch){return isPluginKind(ch.kind);}) ||
         std::ranges::any_of(d.mixer,[](const auto &bus){
             return std::ranges::any_of(bus.effects,[](const auto &fx){return fx.enabled;});
         }));
    auto mainCall=[&](auto &&call){
        if(needsUI)mainThreadTasks->invoke(std::forward<decltype(call)>(call));
        else call();
    };
    auto destroy=[&](AudioEngine *engine){
        // Finish audio-thread work before handing lifecycle cleanup to the owner.
        engine->stopProcessing();
        mainCall([&]{delete engine;});
    };
    std::unique_ptr<AudioEngine,decltype(destroy)> owned(nullptr,destroy);
    mainCall([&]{
        if(cancel && cancel->load())throw std::runtime_error("Export cancelled");
        auto prepared=std::make_unique<AudioEngine>();
        try{
            prepared->prepare(d,sf2,sr,true,workerExecutable,512,false,directVst3PlaybackProtectionFrames,
                              false,{},{},{},nullptr,cancel);
        }catch(const std::exception &){
            // Compilation and plugin startup both observe the export flag.
            if(cancel && cancel->load())throw std::runtime_error("Export cancelled");
            throw;
        }
        owned.reset(prepared.release());
    });
    auto &e=*owned;
    SF_INFO info{};
    info.channels = int(outputChannels);
    info.samplerate = int(sr);
    info.format = SF_FORMAT_WAV | subtype;
    auto tmp = path;
    tmp += ".tmp";
#ifdef _WIN32
    auto *file = sf_wchar_open(tmp.c_str(), SFM_WRITE, &info);
#else
    auto *file = sf_open(tmp.c_str(), SFM_WRITE, &info);
#endif
    if (!file)
        throw std::runtime_error("Cannot create WAV output");
    struct Close {
        SNDFILE *f;
        ~Close() {
            if (f)
                sf_close(f);
        }
    } close{file};
    if (encoding != WavEncoding::Float32)
        sf_command(file, SFC_SET_CLIPPING, nullptr, SF_TRUE);
    const auto [first,last]=e.exportFrameRange(fromBeat,toBeat);
    const auto bodyFrames=last-first;
    auto minimumEnd=bodyFrames+std::uint64_t(std::llround(sr*tailSeconds));
    auto remaining = bodyFrames + std::uint64_t(std::llround(sr * (automaticTail ? 120. : tailSeconds)));
    double silenceSeconds=silenceWindowSeconds;
    const double silenceThreshold=std::pow(10.,silenceThresholdDb/20.);
    if(automaticTail){
        for(const auto &bus:d.mixer){
            if(bus.delayEnabled)silenceSeconds=std::max(silenceSeconds,bus.delayMs/1000.+.05);
            if(std::any_of(bus.effects.begin(),bus.effects.end(),[](const auto &effect){return effect.enabled;}))silenceSeconds=std::max(silenceSeconds,3.);
        }
        for(const auto &channel:d.channels)if(isPluginKind(channel.kind))silenceSeconds=std::max(silenceSeconds,3.);
    }
    // Conservatively sum declarations: serial effect tails can accumulate. This
    // also overestimates parallel branches, but never shortens a declared tail.
    auto refreshDeclaredTail = [&] {
        if(!automaticTail)return;
        std::uint64_t declared=0;
        const auto cap=std::uint64_t(std::llround(sr*120.));
        auto add=[&](const auto &plugin){
            if(!plugin)return;
            plugin->takeTailChange(); // Consume CLAP notification; polling also covers VST3.
            if(auto tail=plugin->tailFrames())declared=std::min(cap,declared+std::uint64_t(*tail));
        };
        declared=std::min(cap,std::uint64_t(std::ceil(sr*builtinTailSeconds(d))));
        for(std::size_t i=0;i<d.channels.size();++i)add(e.renderInstrument(i));
        for(std::size_t bus=0;bus<d.mixer.size();++bus)
            for(std::size_t slot=0;slot<d.mixer[bus].effects.size();++slot)add(e.effect(bus,slot));
        minimumEnd=std::max(minimumEnd,bodyFrames+declared);
    };
    const auto silenceFrames=std::uint64_t(std::ceil(sr*silenceSeconds));
    std::uint64_t written=0,quiet=0;bool tailDetected=false;
    std::array<float, 512> block{};
    unsigned maintenanceBlocks=0;
    auto checkPluginRequests = [&](bool force=false) {
        if(!mainThreadTasks || force || ++maintenanceBlocks>=32){
            mainCall([&]{e.mainThreadTick();refreshDeclaredTail();});
            maintenanceBlocks=0;
        }
        if (e.takePluginProcessingError()) throw std::runtime_error(e.processingErrorReason());
        if (e.takePluginRestartRequest())
            throw std::runtime_error("Plugin requested restart during offline export; render aborted");
    };
    checkPluginRequests(true);
    // A seek can chase notes but cannot reconstruct LFOs, delay lines or
    // compressor history. Process the same blocks as a full bounce, discarding
    // the prefix and PDC at the output so the cut does not shift block boundaries.
    const auto preroll = first + std::uint64_t(e.latencyFrames());
    auto discard = preroll;
    while (remaining) {
        if (cancel && cancel->load())
            throw std::runtime_error("Export cancelled");
        const auto count = std::uint32_t(std::min<std::uint64_t>(block.size()/2, remaining + discard));
        e.process(block.data(), count);
        checkPluginRequests();
        const auto skip = std::uint32_t(std::min<std::uint64_t>(count, discard));
        discard -= skip;
        const auto frames = count - skip;
        if (progress) {
            const auto planned = automaticTail ? std::max(minimumEnd, bodyFrames + silenceFrames) : written + remaining;
            const auto done = preroll - discard + std::min(written + frames, planned);
            const auto fraction = .85f * float(done) / float(preroll + planned);
            progress->store(std::max(progress->load(std::memory_order_relaxed), fraction), std::memory_order_relaxed);
        }
        if (!frames) continue;
        auto *samples = block.data() + 2 * skip;
        if (outputChannels == 1)
            for (std::uint32_t frame = 0; frame < frames; ++frame)
                samples[frame] = .5f * samples[frame * 2] + .5f * samples[frame * 2 + 1];
        if (sf_writef_float(file, samples, frames) != frames)
            throw std::runtime_error("WAV write failed; check available disk space");
        if(automaticTail){
            for(std::uint32_t frame=0;frame<frames;++frame){
                const auto left=samples[frame*outputChannels],right=samples[frame*outputChannels+outputChannels-1];
                if(!std::isfinite(left) || !std::isfinite(right))throw std::runtime_error("Nonfinite export audio");
                if(written+frame>=bodyFrames && std::max(std::abs(left),std::abs(right))<silenceThreshold)++quiet;else quiet=0;
            }
        }
        written+=frames;remaining-=frames;
        if(automaticTail && remaining>0 && written>=minimumEnd && quiet>=silenceFrames){
            // Re-query before committing the endpoint, even inside a maintenance batch.
            checkPluginRequests(true);
            if(written>=minimumEnd){tailDetected=true;break;}
        }
    }
    checkPluginRequests(true);
    if (sf_close(file) != 0) {
        close.f = nullptr;
        throw std::runtime_error("WAV close failed");
    }
    close.f = nullptr;
    // Final plugin maintenance and closing the WAV may both wait after the last block.
    // Let the owner consume the last progress update and any pending Cancel
    // before publishing the file. Never send DSP or worker teardown with it.
    if(!needsUI && mainThreadTasks && cancel && progress && !cancel->load())
        mainThreadTasks->invoke([]{});
    if (cancel && cancel->load()) throw std::runtime_error("Export cancelled");
    if (std::filesystem::exists(path))
        throw std::runtime_error("Output exists; choose a new filename");
    std::filesystem::rename(tmp, path);
    return automaticTail && !tailDetected; // True means the safety limit truncated a possible tail.
}
} // namespace cw
