#include "core/NotePitchCurve.h"
#include "plugins/RemoteInstrument.h"
#include "plugins/MainThreadTasks.h"
// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "engine/AudioEngine.h"
#include "instruments/BuiltinFactory.h"
#include "core/EffectAutomationTarget.h"
#include <chrono>
#include "core/PluginAutomationTarget.h"
#include "core/Paths.h"
#include "instruments/raster/RasterInstrument.h"
#include "instruments/sampler/SamplerInstrument.h"
#include "instruments/sf2/Sf2Instrument.h"
#include "plugins/PluginHost.h"
#include <algorithm>
#include <array>
#include <limits>
#include <sndfile.h>
#include <unordered_map>
#include <unordered_set>
#include <thread>
namespace cw {
static void dispatchExpression(IInstrument &instrument,const PlaybackEvent &event){
    if(event.expression==1 && instrument.supportsPressure())instrument.setPressure(event.id,event.expressionValue);
    if(event.expression==2 && instrument.supportsBrightness())instrument.setBrightness(event.id,event.expressionValue);
}
static void restoreExpressions(IInstrument &instrument,const PlaybackEvent &event){
    if(event.pressure>=0 && instrument.supportsPressure())instrument.setPressure(event.id,event.pressure);
    if(event.brightness>=0 && instrument.supportsBrightness())instrument.setBrightness(event.id,event.brightness);
}
static void updateHeldPitch(PlaybackEvent &held,const PlaybackEvent &pitch){
    held.hz=pitch.hz;held.hasPitchHistory=pitch.hasPitchHistory;
    held.pitchOriginFrame=pitch.pitchOriginFrame;held.pitchAnchorFrame=pitch.pitchAnchorFrame;held.frequencySeconds=pitch.frequencySeconds;
}
static bool restorePlaybackNote(IInstrument &instrument,const PlaybackEvent &event,std::uint64_t at,double rate){
    const auto history=event.historyAt(at,rate);
    if(history.seconds==0 && history.frequencySeconds==0)return instrument.noteOn(event.id,event.hz,event.velocity);
    return instrument.seekNoteWithHistory(event.id,event.hz,event.velocity,history);
}
namespace {
struct CompiledPitchHistory {
    struct Point {std::int64_t frame;double hz,integral=0;};
    std::int64_t origin=0;std::vector<Point> points;
    Point at(std::int64_t frame,double rate) const {
        const auto next=std::upper_bound(points.begin(),points.end(),frame,[](auto at,const auto &point){return at<point.frame;});
        auto point=next==points.begin()?points.front():*(next-1);
        if(frame!=point.frame)point.integral+=point.hz*double(frame-point.frame)/rate;point.frame=frame;return point;
    }
    void assign(PlaybackEvent &event,double rate) const {
        const auto point=at(static_cast<std::int64_t>(event.frame),rate);event.hz=point.hz;event.frequencySeconds=point.integral;
        event.hasPitchHistory=true;event.pitchOriginFrame=origin;event.pitchAnchorFrame=event.frame;
    }
};
CompiledPitchHistory compilePitchHistory(const Note &note,const TempoMap &tempo,double reference,double rate,double originBeat,std::uint64_t start,std::uint64_t end,double elapsed,std::uint64_t &work,const PlaybackCancellation &cancel){
    auto frame=[&](double beat){const double value=tempo.secondsAt(beat)*rate;
        if(!std::isfinite(value) || std::abs(value)>double(INT64_MAX/2))throw std::runtime_error("Playback pitch history timeline exceeds supported limits");
        return std::int64_t(std::llround(value));};
    auto pitch=[&](double elapsed){return note.pitch.hz(reference)*std::exp2((note.glideCents*std::min(1.,elapsed/note.glideBeats)+notePitchCurveAt(note,elapsed))/1200);};
    CompiledPitchHistory history;history.origin=frame(originBeat);
    auto add=[&](std::int64_t at,double elapsed){cancel.check();if(++work>1000000)throw std::runtime_error("Playback pitch history limit exceeded");history.points.push_back({at,pitch(std::max(0.,elapsed)),0});};
    add(history.origin,0);
    const auto changing=std::max(note.glideCents!=0?note.glideBeats:0.,note.pitchCurve.empty()?0.:note.pitchCurve.back().at.value());
    if(changing>0){
        const auto changeEnd=frame(originBeat+changing),last=std::min(std::int64_t(end-1),changeEnd);
        // Sampling is anchored to the original note, including cropped history.
        // Crop/seek must not create a different 64-frame pitch-update grid.
        for(auto at=history.origin+64;at<last;at+=64)add(at,tempo.beatAt(double(at)/rate)-originBeat);
        if(last>history.origin)add(last,last==changeEnd?changing:tempo.beatAt(double(last)/rate)-originBeat);
        for(const auto &point:note.pitchCurve){const auto at=frame(originBeat+point.at.value());if(at>=history.origin && at<std::int64_t(end))add(at,point.at.value());}
    }
    // A crop is a new audible boundary: retain its exact musical pitch, including
    // the interval until the next original-grid update in subsequent history.
    add(std::int64_t(start),elapsed);
    std::uint64_t comparisons=0;std::stable_sort(history.points.begin(),history.points.end(),[&](const auto &a,const auto &b){if(!(++comparisons%4096))cancel.check();return a.frame<b.frame;});
    std::size_t kept=0;for(const auto &point:history.points){if(kept && history.points[kept-1].frame==point.frame)history.points[kept-1]=point;else history.points[kept++]=point;}history.points.resize(kept);
    for(std::size_t i=1;i<history.points.size();++i){auto &point=history.points[i];const auto &previous=history.points[i-1];point.integral=previous.integral+previous.hz*double(point.frame-previous.frame)/rate;}
    return history;
}
}

// Non-real-time: musical curve positions stay unchanged; only scheduling boundaries include PDC.
static void rebuildPluginAutomationFrames(RenderPlan &plan){
    plan.pluginAutomationFrames.clear();
    for(const auto &lane:plan.pluginAutomation)for(const auto &point:lane.curve.points)
        plan.pluginAutomationFrames.push_back(std::uint64_t(std::ceil(point.frame))+lane.latencyOffset);
    for(const auto &lane:plan.eqAutomation)for(const auto &point:lane.curve.points)
        plan.pluginAutomationFrames.push_back(std::uint64_t(std::ceil(point.frame))+lane.latencyOffset);
    std::sort(plan.pluginAutomationFrames.begin(),plan.pluginAutomationFrames.end());
    plan.pluginAutomationFrames.erase(std::unique(plan.pluginAutomationFrames.begin(),plan.pluginAutomationFrames.end()),plan.pluginAutomationFrames.end());
}
double CompiledAutomation::valueAt(double frame, double fallback) const noexcept {
    if (points.empty())
        return fallback;
    if (frame <= points.front().frame)
        return points.front().value;
    auto next = std::upper_bound(points.begin(), points.end(), frame,
                                 [](double f, const Point &p) { return f < p.frame; });
    if (next == points.end())
        return points.back().value;
    auto &previous = *(next - 1);
    if (step)
        return previous.value;
    if(musicalSampleRate>0){
        const auto at=musicalTempo.beatAt(frame/musicalSampleRate),a=musicalTempo.beatAt(previous.frame/musicalSampleRate),b=musicalTempo.beatAt(next->frame/musicalSampleRate);
        return previous.value+(next->value-previous.value)*(at-a)/(b-a);
    }
    return previous.value + (next->value - previous.value) * (frame - previous.frame) /
                                (next->frame - previous.frame);
}
RenderPlan compilePlayback(const Document &d,double sr,const PlaybackCancellation &cancel) {
    cancel.check();validate(d);cancel.check();
    if (!std::isfinite(sr) || sr < 8000 || sr > 384000)
        throw std::invalid_argument("Invalid sample rate");
    if (d.channels.size() > 32)
        throw std::runtime_error("Playback supports at most 32 instrument channels");
    RenderPlan p;
    p.gain = d.masterGain;
    p.bpm = d.bpm;
    p.tempo = TempoMap(d);
    for (auto &marker : d.markers)
        if (marker.type == "meter")
            p.meters.push_back(marker);
    std::sort(p.meters.begin(), p.meters.end(),
              [](auto &a, auto &b) { return a.at.value() < b.at.value(); });
    bool solo = std::any_of(d.channels.begin(), d.channels.end(), [](auto &c) { return c.solo; });
    for (auto &c : d.channels)
        p.channels.emplace_back(c.muted || (solo && !c.solo) ? 0 : c.gain, c.pan);
    auto frame = [&](double beat) {
        return static_cast<std::uint64_t>(std::llround(p.tempo.secondsAt(beat) * sr));
    };
    for (auto &point : d.tempo)
        p.tempoFrames.push_back(frame(point.at.value()));
    for (auto &lane : d.automation) {
        cancel.check();
        if (!lane.enabled)
            continue;
        auto channel = std::find_if(d.channels.begin(), d.channels.end(),
                                    [&](auto &c) { return c.id == lane.channelId; }) -
                       d.channels.begin();
        CompiledAutomation *target=nullptr;
        if(const auto eq=eqAutomationTarget(lane.parameter)){
            p.eqAutomation.push_back({*eq,{}});target=&p.eqAutomation.back().curve;
        }else if(auto param=pluginAutomationId(lane.parameter)){
            if(const auto effect=effectLocation(d,lane.channelId))p.pluginAutomation.push_back({SIZE_MAX,*param,{},effect->bus,effect->slot});
            else p.pluginAutomation.push_back({std::size_t(channel),*param,{}});
            target=&p.pluginAutomation.back().curve;
        } else target=lane.channelId.empty() ? &p.masterAutomation : &p.automation[channel][lane.parameter == "pan" ? 1 : 0];
        auto &curve=*target;
        curve.step = lane.step;
        if(std::any_of(d.tempo.begin(),d.tempo.end(),[](const auto &p){return p.linearToNext;})){curve.musicalSampleRate=sr;curve.musicalTempo=p.tempo;}
        for (std::size_t i = 0; i < lane.points.size(); ++i) {
            auto &point = lane.points[i];
            if (i && !lane.step) {
                auto &previous = lane.points[i - 1];
                for (auto &change : d.tempo)
                    if (change.at.value() > previous.at.value() &&
                        change.at.value() < point.at.value()) {
                        double fraction = (change.at.value() - previous.at.value()) /
                                          (point.at.value() - previous.at.value());
                        curve.points.push_back(
                            {p.tempo.secondsAt(change.at.value()) * sr,
                             previous.value + fraction * (point.value - previous.value)});
                    }
            }
            curve.points.push_back({p.tempo.secondsAt(point.at.value()) * sr, point.value});
            p.length = std::max(p.length, frame(point.at.value()));
        }
    }
    rebuildPluginAutomationFrames(p);
    std::unordered_set<std::uint64_t> runtimeIds;
    auto runtimeId=[&](const Clip &clip,const ClipNote &occurrence){
        // Explicit lengths prevent ambiguous concatenation; scheduled IDs reserve the low 62 bits.
        std::uint64_t hash=14695981039346656037ull;
        auto byte=[&](unsigned char value){hash^=value;hash*=1099511628211ull;};
        auto number=[&](std::uint64_t value){for(unsigned i=0;i<8;++i){byte(value&255);value>>=8;}};
        auto text=[&](const std::string &value){number(value.size());for(unsigned char c:value)byte(c);};
        text(clip.id);text(occurrence.note->id);number(occurrence.repeatIndex);
        const auto id=1+(hash%((std::uint64_t(1)<<62)-1));
        if(!runtimeIds.insert(id).second)throw std::runtime_error("Runtime note identity collision");
        return id;
    };
    std::uint64_t pitchHistoryWork=0;
    for (auto &clip : d.clips) {
        cancel.check();
        p.length = std::max(p.length, frame(clip.start.value() + clip.length.value()));
        if (clip.muted)
            continue;
        for (auto &pattern : d.patterns)
            if (pattern.id == clip.patternId)
                for (auto &occurrence : clipNotes(clip, pattern)) {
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
                    const auto originBeat=clip.start.value()+occurrence.start-occurrence.elapsed;
                    const auto history=compilePitchHistory(n,p.tempo,d.referenceHz,sr,originBeat,start,end,occurrence.elapsed,pitchHistoryWork,cancel);
                    PlaybackEvent onset{start,id,0,n.velocity,true,std::size_t(channel),false,
                        p.tempo.secondsAt(clip.start.value()+occurrence.start)-p.tempo.secondsAt(originBeat)};
                    history.assign(onset,sr);const auto hz=onset.hz;p.events.push_back(onset);
                    PlaybackEvent off{end,id,hz,n.velocity,false,std::size_t(channel)};history.assign(off,sr);p.events.push_back(off);
                    auto compileExpression=[&](const auto &curve,unsigned type,double fallback){
                        if(curve.empty())return;
                        auto emit=[&](std::uint64_t at,double elapsed){cancel.check();if(p.events.size()>=1000000)throw std::runtime_error("Playback event limit exceeded");PlaybackEvent event{at,id,hz,n.velocity,false,std::size_t(channel)};event.expression=type;event.expressionValue=noteExpressionCurveAt(curve,elapsed,fallback);p.events.push_back(event);};
                        emit(start,occurrence.elapsed);
                        const auto remaining=curve.back().at.value()-occurrence.elapsed;
                        if(remaining>0){const auto target=std::min(end-1,frame(clip.start.value()+occurrence.start+remaining));
                            for(auto at=start+64;at<target;at+=64)emit(at,occurrence.elapsed+p.tempo.beatAt(double(at)/sr)-(clip.start.value()+occurrence.start));
                            if(target>start)emit(target,occurrence.elapsed+p.tempo.beatAt(double(target)/sr)-(clip.start.value()+occurrence.start));}
                        for(const auto &point:curve){const auto beat=clip.start.value()+occurrence.start+point.at.value()-occurrence.elapsed;if(beat<0)continue;const auto at=frame(beat);if(at>start && at<end)emit(at,point.at.value());}
                    };
                    compileExpression(n.pressureCurve,1,0);compileExpression(n.brightnessCurve,2,64./127);
                    for(const auto &point:history.points){
                        if(point.frame<=std::int64_t(start) || point.frame>=std::int64_t(end))continue;
                        PlaybackEvent event{std::uint64_t(point.frame),id,point.hz,n.velocity,false,std::size_t(channel),true};history.assign(event,sr);p.events.push_back(event);
                    }
                    if (p.events.size() >= 1000000)
                        throw std::runtime_error("Playback event limit exceeded");
                }
    }

    if (!p.length)
        p.length = frame(8);
    std::uint64_t comparisons=0;
    std::stable_sort(p.events.begin(), p.events.end(), [&](auto &a, auto &b) {
        if(!(++comparisons%4096))cancel.check();
        auto order=[](const auto &e){return e.expression?3:e.pitch?2:e.on?1:0;};return a.frame<b.frame || (a.frame==b.frame && order(a)<order(b));
    });
    p.loopStart = d.loopRange ? frame(d.loopStart.value()) : 0;
    p.loopEnd = d.loopRange ? frame(d.loopEnd.value()) : p.length;
    p.loopEvent =
        std::lower_bound(p.events.begin(), p.events.end(), p.loopStart,
                         [](auto &event, auto position) { return event.frame < position; }) -
        p.events.begin();
    std::unordered_map<std::uint64_t, PlaybackEvent> held;
    for (std::size_t i = 0; i < p.loopEvent; ++i) {
        if(!(i%256))cancel.check();
        auto &e = p.events[i];
        if(e.expression){if(auto it=held.find(e.id);it!=held.end()){if(e.expression==1)it->second.pressure=e.expressionValue;else it->second.brightness=e.expressionValue;}}
        else if (e.pitch) {
            if (auto it = held.find(e.id); it != held.end())
                updateHeldPitch(it->second,e);
        } else if (e.on)
            held[e.id] = e;
        else
            held.erase(e.id);
    }
    for (auto &[id, e] : held) {
        p.loopHeld.push_back(e);
    }
    std::sort(p.loopHeld.begin(), p.loopHeld.end(), [](auto &a, auto &b) { return a.id < b.id; });
    cancel.check();return p;
}
AudioEngine::~AudioEngine() {
    clearPlanUpdates();
}
void AudioEngine::stopProcessing() {
    for(auto &plugin:audioSources())plugin->stopProcessing();
    if(sourceTransition_)for(auto &source:sourceTransition_->sources)source.previous->stopProcessing();
    for(auto &bus:effects_)for(auto &plugin:bus)if(plugin)plugin->stopProcessing();
}
void AudioEngine::reclaimPlaybackUpdate(PlanUpdate *update) noexcept {
    if(!update)return;
    if(update->sourcesAdopted)for(auto &source:update->sources){
        if(preparedChannels_[source.channel].kind=="clap" || preparedChannels_[source.channel].kind=="vst3"){
            try{
                RetiredSourceState state{preparedChannels_[source.channel],source.descriptor};
                try{state.state=capturePluginState(*instruments_[source.channel]);}catch(const std::exception &e){state.error=e.what();}
                retiredSourceStates_.push_back(std::move(state));
            }catch(...){retirementStateLost_=true;} // Reclamation must still finish during shutdown.

        }
        if(source.native)source.native->detach(source.instrument.get());
        std::swap(instruments_[source.channel],source.instrument);
        std::swap(preparedChannels_[source.channel],source.descriptor);
    }
    if(update->sourcesAdopted)sourceTransitionMask_.store(0,std::memory_order_release);
    delete update;
}
void AudioEngine::clearPlanUpdates() noexcept {
    reclaimPlaybackUpdate(pendingPlan_.exchange(nullptr));
    reclaimPlaybackUpdate(retiredPlan_.exchange(nullptr));
    reclaimPlaybackUpdate(sourceTransition_);sourceTransition_=nullptr;sourceFadeCursor_=0;sourceWaitFrames_=0;
    planRejected_.store(false);
    planUpdateBusy_.store(false);
}
static bool compatibleGraph(const Document &before,const Document &after,bool sources,bool native=false){
    // Atomic mix controls can change while a worker holds the last published note snapshot.
    if(before.channels.size()!=after.channels.size() || before.mixer.size()!=after.mixer.size() ||
       before.bpm!=after.bpm || before.tempo!=after.tempo || before.markers!=after.markers ||
       before.automation!=after.automation || before.loopRange!=after.loopRange || before.loopStart!=after.loopStart || before.loopEnd!=after.loopEnd)return false;
    for(std::size_t i=0;i<before.channels.size();++i){const auto &a=before.channels[i],&b=after.channels[i];
        if(a.id!=b.id)return false;
        const bool changed=!sameInstrumentSource(a,b);
        auto known=[](const Channel &c){return isBuiltinInstrument(c) || c.kind=="clap" || c.kind=="vst3";};
        if(changed){if(!sources || !(native?(known(a) && known(b)):(isBuiltinInstrument(a) && isBuiltinInstrument(b) && a.pluginState.empty() && b.pluginState.empty())))return false;}
        else if(a.pluginOutputRoutes!=b.pluginOutputRoutes || a.pluginOutputIds!=b.pluginOutputIds)return false;
    }
    for(std::size_t i=0;i<before.mixer.size();++i){const auto &a=before.mixer[i],&b=after.mixer[i];
        if(a.effects!=b.effects || a.limiterEnabled!=b.limiterEnabled || a.limiterLookaheadMs!=b.limiterLookaheadMs)return false;
    }
    return true;
}
bool compatiblePlaybackDocuments(const Document &a,const Document &b){return compatibleGraph(a,b,false);}
bool compatiblePlaybackUpdate(const Document &a,const Document &b,bool native){return compatibleGraph(a,b,true,native);}
std::unique_ptr<PlaybackPlanUpdate> compilePlaybackChange(const Document &before,const Document &after,const PlaybackCompileContext &context,bool loopBoundary,const PlaybackCancellation &cancel){
    cancel.check();
    if(!compatiblePlaybackUpdate(before,after,context.allowNative) || !context.bindings)return {};
    auto old=loopBoundary?RenderPlan{}:compilePlayback(before,context.rate,cancel);
    auto next=compilePlayback(after,context.rate,cancel);
    const auto &binding=*context.bindings;
    if(next.eqAutomation.size()!=binding.eq.size() || next.pluginAutomation.size()!=binding.plugins.size())return {};
    for(std::size_t i=0;i<next.eqAutomation.size();++i){if(next.eqAutomation[i].target!=binding.eq[i].target)return {};next.eqAutomation[i].latencyOffset=binding.eq[i].latency;}
    for(std::size_t i=0;i<next.pluginAutomation.size();++i){auto &curve=next.pluginAutomation[i];const auto &saved=binding.plugins[i];
        if(curve.channel!=saved.channel || curve.bus!=saved.bus || curve.slot!=saved.slot || curve.parameter!=saved.parameter)return {};
        curve.latencyOffset=saved.latency;
    }
    rebuildPluginAutomationFrames(next);cancel.check();
    std::unordered_map<std::uint64_t, std::vector<PlaybackEvent>> previous, replacement;
    if(!loopBoundary){ // Boundary adoption needs no musical-prefix diff or event-ID grouping.
        for (const auto &e : old.events)previous[e.id].push_back(e);
        for (const auto &e : next.events)replacement[e.id].push_back(e);
    }
    auto update=std::make_unique<PlaybackPlanUpdate>();
    update->loopBoundary=loopBoundary;update->bindings=context.bindings;
    update->sourceWarmFrames=context.sourceLatencyBudget;
    for(std::size_t i=0;i<after.channels.size();++i)if(!sameInstrumentSource(before.channels[i],after.channels[i])){
        cancel.check();if(loopBoundary)return {};
        const auto &channel=after.channels[i];std::unique_ptr<IInstrument> instrument;std::shared_ptr<PreparedPluginSource> native;
        std::vector<PluginOutputBus> ports;std::uint32_t latency=0;
        if(isBuiltinInstrument(channel)){
            auto overrideFile=channel.asset==context.overrideAsset && channel.kind==context.overrideKind?context.sourceOverride:std::filesystem::path{};
            instrument=makeBuiltinInstrument(channel,context.sourceRoot,context.rate,context.offline,overrideFile);
            latency=instrument->latencyFrames();ports={{0,"Main",2,true,false}};
        }else{
            native=context.nativeSources[i];
            if(!native || native->descriptor.id!=channel.id || !sameInstrumentSource(native->descriptor,channel))throw std::runtime_error("Native source must be staged on its GUI owner");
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
        if(latency>context.sourceLatencyBudget)throw std::runtime_error("Replacement source exceeds the current latency budget; stop and play to rebuild");
        update->sources.emplace_back(i,channel,std::move(instrument),std::move(native));auto &source=update->sources.back();
        if(!channel.pluginOutputIds.empty()){
            source.routes.assign(ports.size(),-1);std::unordered_set<std::uint32_t> ids;
            for(std::size_t j=0;j<ports.size();++j){if(!ports[j].stableId || !ids.insert(ports[j].id).second)throw std::runtime_error("Replacement source lacks unique stable output IDs");
                const auto found=std::find(channel.pluginOutputIds.begin(),channel.pluginOutputIds.end(),ports[j].id);
                if(found!=channel.pluginOutputIds.end())source.routes[j]=channel.pluginOutputRoutes[found-channel.pluginOutputIds.begin()];}
        }else{
            source.routes=channel.pluginOutputRoutes;
            if(!source.routes.empty() && source.routes.size()!=ports.size())throw std::runtime_error("Replacement output count differs from index-based routes; use stable output IDs");
        }
        for(std::size_t j=0;j<std::max(std::size_t(1),source.routes.size());++j)(*source.delays)[j].prepare(context.sourceLatencyBudget-latency);
        update->sourceMask|=std::uint32_t(1)<<i;cancel.check();
    }
    if(update->sourceMask)for(std::size_t i=0;i<old.events.size();++i){if(!(i%256))cancel.check();if(update->sourceMask&(std::uint32_t(1)<<old.events[i].channel))update->previousSourceEvents.push_back({old.events[i],i});}
    auto voice=[](const std::vector<PlaybackEvent> &events){
        PlaybackPlanUpdate::Voice v;
        for(const auto &e:events){
            if(e.pitch)v.values[0].push_back(e);
            else if(e.expression)v.values[e.expression].push_back(e);
            else if(e.on)v.on=e;
            else v.end=e.frame;
        }
        return v;
    };
    auto include=[&](std::uint64_t id,const auto *a,const auto *b){
        cancel.check();PlaybackPlanUpdate::Delta delta{id,{},{}};
        if(a)delta.before=voice(*a);if(b)delta.after=voice(*b);
        if(a)update->safeUntil=std::min(update->safeUntil,delta.before.on.frame);
        if(b)update->safeUntil=std::min(update->safeUntil,delta.after.on.frame);
        update->deltas.push_back(std::move(delta));
    };
    for(const auto &[id,events]:previous){
        cancel.check();const auto found=replacement.find(id);
        if(found==replacement.end())include(id,&events,static_cast<const std::vector<PlaybackEvent> *>(nullptr));
        else if(found->second!=events || (update->sourceMask&(std::uint32_t(1)<<events.front().channel)) || (update->sourceMask&(std::uint32_t(1)<<found->second.front().channel)))include(id,&events,&found->second);
    }
    for(const auto &[id,events]:replacement)if(!previous.contains(id))include(id,static_cast<const std::vector<PlaybackEvent> *>(nullptr),&events);
    std::sort(update->deltas.begin(),update->deltas.end(),[](const auto &a,const auto &b){return a.id<b.id;});
    auto find=[&](std::uint64_t id){return std::lower_bound(update->deltas.begin(),update->deltas.end(),id,[](const auto &v,auto id){return v.id<id;});};
    for(std::size_t i=0;i<old.events.size();++i){
        if(!(i%256))cancel.check();const auto &e=old.events[i];if(e.pitch || e.expression)continue;
        const auto d=find(e.id);if(d==update->deltas.end() || d->id!=e.id)continue;
        if(e.on)d->before.onIndex=i;else d->before.offIndex=i;
    }
    for(std::size_t i=0;i<update->deltas.size();++i){
        cancel.check();const auto &d=update->deltas[i];
        // Include an unconsumed old Note Off exactly at the callback cursor.
        if(d.before.on.id)update->intervals.push_back({d.before.on.frame,d.before.end+1,0,i});
        if(d.after.on.id)update->intervals.push_back({d.after.on.frame,d.after.end,0,i});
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
    cancel.check();update->plan=std::move(next);return update;
}
PlaybackQueueResult AudioEngine::queueCompiledPlayback(std::unique_ptr<PlaybackPlanUpdate> &update,std::uint64_t generation){
    if(generation!=playbackGeneration() || !update || update->bindings!=playbackBindings_)return PlaybackQueueResult::Stale;
    if(update->loopBoundary && (!loop_.load(std::memory_order_relaxed) || !midiLoopRecording_.load(std::memory_order_relaxed)))return PlaybackQueueResult::Unsafe;
    if(auto *retired=retiredPlan_.exchange(nullptr,std::memory_order_acq_rel)){reclaimPlaybackUpdate(retired);planUpdateBusy_.store(false,std::memory_order_release);}
    if(planRejected_.load(std::memory_order_acquire))return PlaybackQueueResult::Unsafe;
    if(planUpdateBusy_.load(std::memory_order_acquire))return PlaybackQueueResult::Busy;
    for(auto &source:update->sources)if(source.native && !source.instrument){
        if(source.native->owner!=std::this_thread::get_id() || source.native->phase.load(std::memory_order_acquire)!=PreparedPluginSource::Phase::Ready || source.native->claimed || !source.native->owned)throw std::runtime_error("Native source no longer available for publication");
    }
    for(auto &source:update->sources)if(source.native && !source.instrument)source.instrument=source.native->claim();
    PlanUpdate *empty=nullptr;planUpdateBusy_.store(true,std::memory_order_release);
    if(!pendingPlan_.compare_exchange_strong(empty,update.get(),std::memory_order_release,std::memory_order_relaxed)){
        planUpdateBusy_.store(false,std::memory_order_release);return PlaybackQueueResult::Busy;
    }
    update.release();return PlaybackQueueResult::Queued;
}
bool AudioEngine::queuePlaybackUpdate(const Document &before,const Document &after,bool loopBoundary){
    const auto context=playbackCompileContext();auto update=compilePlaybackChange(before,after,context,loopBoundary);
    if(!update || queueCompiledPlayback(update,context.generation)!=PlaybackQueueResult::Queued)return false;
    updateMix(after);return true;
}
void AudioEngine::prepare(const Document &d, const std::filesystem::path &asset,
                          double sampleRate, bool offline, const std::filesystem::path &workerExecutable,std::uint32_t bridgeFrames) {
    midiClock_.clear();captureClock_->clear();clearPlanUpdates();
    auto createPlugin=[&](const std::filesystem::path &path,int index,const std::string &state){return workerExecutable.empty()?makePlugin(path,sampleRate,index,state):makeRemotePlugin(workerExecutable,path,sampleRate,index,state,bridgeFrames);};
    auto plan = compilePlayback(d, sampleRate);sourceWorkerExecutable_=workerExecutable;sourceBridgeFrames_=bridgeFrames;
    std::vector<std::unique_ptr<IInstrument>> instruments;
    bool overrideFile = !std::filesystem::is_directory(asset);
    if (overrideFile && d.channels.size() != 1)
        throw std::runtime_error("Multiple channels require an asset root directory");
    for (auto &channel : d.channels) {
        auto path = overrideFile ? asset : cw::pathFromUtf8(channel.asset);
        if (!overrideFile && path.is_relative())
            path = asset / path;
        if(channel.kind=="clap" || channel.kind=="vst3")instruments.push_back(createPlugin(path,channel.preset,channel.pluginState));
        else instruments.push_back(makeBuiltinInstrument(channel,std::filesystem::is_directory(asset)?asset:asset.parent_path(),sampleRate,offline,overrideFile?std::filesystem::absolute(asset):std::filesystem::path{}));
    }

    std::array<std::vector<std::unique_ptr<IInstrument>>, 33> effects;
    for (std::size_t bus = 0; bus < d.mixer.size(); ++bus)
        for (auto &fx : d.mixer[bus].effects) {
            auto path = cw::pathFromUtf8(fx.asset);
            if (path.is_relative())
                path = asset / path;
            effects[bus].push_back(fx.enabled ? createPlugin(path, fx.index, fx.state)
                                              : nullptr);
        }
    for(const auto &curve:plan.pluginAutomation){
        auto *plugin=curve.isEffect()?effects[curve.bus][curve.slot].get():instruments[curve.channel].get();
        if(plugin && !plugin->supportsParameterAutomation(curve.parameter))throw std::runtime_error("Plugin automation parameter unavailable or not automatable");
    }
    if (offline) {
        for (auto &source : instruments) source->setOfflineRender(true);
        for (auto &bus : effects) for (auto &fx : bus) if (fx) fx->setOfflineRender(true);
    }
    const bool streaming=std::any_of(instruments.begin(),instruments.end(),[](const auto &source){return source->usesStreaming();});
    if(streaming){
        for(const auto &e:plan.events){if(e.frame>std::uint64_t(sampleRate*.05))break;if(e.on && !e.pitch && !e.expression)instruments[e.channel]->prefetchNoteWithHistory(e.hz,e.historyAt(e.frame,sampleRate),true);}
        for(const auto &e:plan.loopHeld)instruments[e.channel]->prefetchNoteWithHistory(e.hz,e.historyAt(plan.loopStart,sampleRate),true);
    }
    effects_ = std::move(effects);
    preparedEffects_.clear();
    for (auto &m : d.mixer)
        preparedEffects_.push_back(m.effects);
    preparedChannels_ = d.channels;
    auto reads = std::make_unique<std::atomic<bool>[]>(plan.pluginAutomation.size());
    for(std::size_t i=0;i<plan.pluginAutomation.size();++i)reads[i].store(true,std::memory_order_relaxed);
    for(auto &guard:nativeTouchReads_)guard.store(false,std::memory_order_relaxed);
    for(auto &bus:effectTouchReads_)for(auto &guard:bus)guard.store(false,std::memory_order_relaxed);
    pluginAutomationReads_ = std::move(reads);
    plan_ = std::move(plan);
    clickTrack_.prepare(d, sampleRate);
    endFrame_ = plan_.length + std::uint64_t(sampleRate * 3);
    instruments_ = std::move(instruments);
    audioInstruments_.fill(nullptr);for(std::size_t i=0;i<instruments_.size();++i)audioInstruments_[i]=instruments_[i].get();
    sourceRoot_=std::filesystem::absolute(overrideFile?(asset.parent_path().empty()?std::filesystem::current_path():asset.parent_path()):asset);
    sourceOverride_=overrideFile?std::filesystem::absolute(asset):std::filesystem::path{};offline_=offline;overrideKind_=d.channels.front().kind;overrideAsset_=d.channels.front().asset;
    streamingSources_=streaming;prefetchEvent_=0;
    for(std::size_t bus=0;bus<busEffects_.size();++bus)busEffects_[bus].prepare(sampleRate,bus<d.mixer.size()?d.mixer[bus]:MixerStrip{});
    std::uint32_t insertLookahead=0;
    for(std::size_t bus=1;bus<d.mixer.size();++bus)insertLookahead=std::max(insertLookahead,busEffects_[bus].latencyFrames());
    masterLimiterLatency_=busEffects_[0].latencyFrames();
    std::uint32_t sourceLatency = 0, insertLatency = 0;
    std::array<std::uint32_t, 33> chainLatency{};
    for (auto &instrument : instruments_)
        sourceLatency = std::max(sourceLatency, instrument->latencyFrames());
    for (std::size_t bus = 0; bus < d.mixer.size(); ++bus) {
        std::uint64_t sum = 0;
        for (auto &effect : effects_[bus])
            if (effect)
                sum += effect->latencyFrames();
        if (sum > 480000)
            throw std::runtime_error("Effect chain latency exceeds limit");
        chainLatency[bus] = std::uint32_t(sum);
        if (bus)
            insertLatency = std::max(insertLatency, chainLatency[bus]);
    }
    sourceLatencyBudget_=sourceLatency;
    for (std::size_t i = 0; i < instruments_.size(); ++i) {
        auto &routes=preparedChannels_[i].pluginOutputRoutes;
        const auto &ids=d.channels[i].pluginOutputIds;
        if(!ids.empty()){
            const auto ports=instruments_[i]->outputBusInfo();
            std::vector<int> resolved(ports.size(),-1);
            for(std::size_t port=0;port<ports.size();++port){
                if(!ports[port].stableId)throw std::runtime_error("Plugin no longer supplies stable output IDs");
                auto found=std::find(ids.begin(),ids.end(),ports[port].id);
                if(found!=ids.end())resolved[port]=d.channels[i].pluginOutputRoutes[std::size_t(found-ids.begin())];
            }
            routes=std::move(resolved);
        }
        if(!routes.empty() && routes.size()!=instruments_[i]->outputBusCount())throw std::runtime_error("Plugin output routes do not match current bus layout");
        audioRoutes_[i]=routes;
        for(std::size_t bus=0;bus<std::max(std::size_t(1),routes.size());++bus)
            sourceDelays_[i][bus].prepare(sourceLatency-instruments_[i]->latencyFrames());
    }
    for (std::size_t bus = 0; bus < d.mixer.size(); ++bus)
        {busDelays_[bus].prepare(bus ? insertLatency-chainLatency[bus] : insertLatency+insertLookahead);limiterDelays_[bus].prepare(bus?insertLookahead-busEffects_[bus].latencyFrames():0);}
    auto total = std::uint64_t(sourceLatency) + insertLatency + insertLookahead + chainLatency[0] + masterLimiterLatency_;
    if (total > 480000)
        throw std::runtime_error("Total plugin latency exceeds limit");
    for(auto &bus:effectInputLatency_)bus.fill(0);
    for(std::size_t bus=0;bus<d.mixer.size();++bus){
        auto upstream=sourceLatency+(bus?0:insertLatency+insertLookahead);
        for(std::size_t slot=0;slot<effects_[bus].size();++slot){
            effectInputLatency_[bus][slot]=upstream;
            if(effects_[bus][slot])upstream+=effects_[bus][slot]->latencyFrames();
        }
    }
    for(auto &curve:plan_.pluginAutomation)if(curve.isEffect())curve.latencyOffset=effectInputLatency_[curve.bus][curve.slot];
    eqInputLatency_.fill(0);
    for(std::size_t bus=0;bus<d.mixer.size();++bus)eqInputLatency_[bus]=bus?sourceLatency+insertLatency:std::uint32_t(total)-masterLimiterLatency_;
    for(auto &bus:eqAutomationReads_)for(auto &read:bus)read.store(true,std::memory_order_relaxed);
    for(auto &curve:plan_.eqAutomation)curve.latencyOffset=eqInputLatency_[curve.target.bus];
    rebuildPluginAutomationFrames(plan_);
    auto bindings=std::make_shared<PlaybackBindings>();
    for(const auto &curve:plan_.pluginAutomation)bindings->plugins.push_back({curve.channel,curve.bus,curve.slot,curve.parameter,curve.latencyOffset});
    for(const auto &curve:plan_.eqAutomation)bindings->eq.push_back({curve.target,curve.latencyOffset});
    playbackBindings_=std::move(bindings);
    latency_ = std::uint32_t(total);
    inputDelay_.prepare(sourceLatency);
    automationLatency_ = sourceLatency;
    endFrame_ = plan_.length+builtinTailFrames_.load(std::memory_order_relaxed)+latency_;
    busCount_ = d.mixer.size();
    sampleRate_ = sampleRate;
    updateMix(d);
    reset();
}
bool AudioEngine::setNativeTouchReadGuard(std::size_t channel,bool enabled){
    if(channel>=instruments_.size())return false;
    nativeTouchReads_[channel].store(enabled,std::memory_order_relaxed);return true;
}
bool AudioEngine::setEqAutomationRead(EqAutomationTarget target,bool enabled) noexcept {
    if(target.bus>=busCount_ || target.band>=3 || std::size_t(target.parameter)>2)return false;
    eqAutomationReads_[target.bus][target.band*3+std::size_t(target.parameter)].store(enabled,std::memory_order_relaxed);return true;
}
bool AudioEngine::setEqLiveParameter(EqAutomationTarget target,double value) noexcept {
    return target.bus<busCount_ && busEffects_[target.bus].setEqManualParameter(target.band,target.parameter,value);
}
bool AudioEngine::setEffectNativeTouchReadGuard(std::size_t bus,std::size_t slot,bool enabled){
    if(bus>=effectTouchReads_.size() || slot>=8 || !effect(bus,slot))return false;
    effectTouchReads_[bus][slot].store(enabled,std::memory_order_relaxed);return true;
}
bool AudioEngine::setEffectParameterAutomationRead(std::size_t bus,std::size_t slot,std::uint32_t parameter,bool enabled){
    auto *plugin=effect(bus,slot);if(!plugin || !plugin->supportsParameterAutomation(parameter))return false;
    for(std::size_t i=0;i<plan_.pluginAutomation.size();++i){const auto &curve=plan_.pluginAutomation[i];
        if(curve.isEffect() && curve.bus==bus && curve.slot==slot && curve.parameter==parameter)pluginAutomationReads_[i].store(enabled,std::memory_order_relaxed);
    }
    return true;
}
bool AudioEngine::setParameterAutomationRead(std::size_t channel,std::uint32_t parameter,bool enabled) {
    if(channel>=instruments_.size() || !instruments_[channel]->supportsParameterAutomation(parameter))return false;
    for(std::size_t i=0;i<plan_.pluginAutomation.size();++i){
        const auto &curve=plan_.pluginAutomation[i];
        if(!curve.isEffect() && curve.channel==channel && curve.parameter==parameter)pluginAutomationReads_[i].store(enabled,std::memory_order_relaxed);
    }
    return true;
}
void AudioEngine::mainThreadTick() {
    if (auto *retired = retiredPlan_.exchange(nullptr, std::memory_order_acq_rel)) {
        reclaimPlaybackUpdate(retired);
        planUpdateBusy_.store(false, std::memory_order_release);
    }
    for (auto &source : instruments_)
        source->mainThreadTick();
    for (auto &bus : effects_)
        for (auto &fx : bus)
            if (fx)
                fx->mainThreadTick();
}
bool AudioEngine::takePluginStateDirty() {
    bool dirty = false;
    for (auto &source : instruments_) dirty = source->takeStateDirty() || dirty;
    for (auto &bus : effects_) for (auto &fx : bus) if (fx) dirty = fx->takeStateDirty() || dirty;
    return dirty;
}
bool AudioEngine::takePluginProcessingError() {
    bool failed = sourceProcessingError_.exchange(false);
    if(failed)processingErrorReason_="Plugin processing failed during source transition. Playback stopped.";
    const bool automationFailed=automationError_.exchange(false);
    const auto transition=sourceTransitionMask_.load(std::memory_order_acquire);
    for(std::size_t i=0;i<instruments_.size();++i)if(!(transition&(std::uint32_t(1)<<i)) && instruments_[i]->takeProcessingError()){if(!failed)processingErrorReason_=instruments_[i]->processingErrorReason();failed=true;}
    for(auto &bus:effects_)for(auto &fx:bus)if(fx && fx->takeProcessingError()){if(!failed)processingErrorReason_=fx->processingErrorReason();failed=true;}
    if(automationFailed && !failed){processingErrorReason_="Audio automation failed. Playback stopped.";failed=true;}
    return failed;
}
bool AudioEngine::takePluginRestartRequest() {
    bool requested = false;
    const auto transition=sourceTransitionMask_.load(std::memory_order_acquire);
    for(std::size_t i=0;i<instruments_.size();++i)if(!(transition&(std::uint32_t(1)<<i)))requested=instruments_[i]->takeRestartRequest() || requested;
    for (auto &bus : effects_)
        for (auto &fx : bus) if (fx) requested = fx->takeRestartRequest() || requested;
    return requested;
}
bool AudioEngine::sourceMatches(std::size_t index,const Channel &channel) const {
    return index<preparedChannels_.size() && preparedChannels_[index].id==channel.id && sameInstrumentSource(preparedChannels_[index],channel);
}
void AudioEngine::preserveRetiredSourceStates(History &history,Document &document,std::string &error){
    if(retirementStateLost_){error="Outgoing plugin state could not be retained for Undo.";retirementStateLost_=false;}
    for(const auto &source:retiredSourceStates_){
        if(!source.error.empty()){error=source.error;continue;}
        history.preserveSourceBoundary(document,source.before,source.after,source.state);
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
        if(source.kind!="clap" && source.kind!="vst3")continue;
        auto *current=channel(document,source);const auto *before=channel(baseline,source);
        if(current && before && current->pluginState==before->pluginState)states.push_back({&current->pluginState,capturePluginState(*instruments_[i])});
    }
    for(std::size_t bus=0;bus<preparedEffects_.size();++bus)for(std::size_t slot=0;slot<preparedEffects_[bus].size();++slot){
        if(!effects_[bus][slot])continue;const auto &source=preparedEffects_[bus][slot];
        auto *current=effect(document,source);const auto *before=effect(baseline,source);
        if(current && before && current->state==before->state)states.push_back({&current->state,capturePluginState(*effects_[bus][slot])});
    }
    // Capture every required state before changing the document; failure leaves all targets intact.
    for(auto &state:states)*state.target=std::move(state.value);
}
void AudioEngine::captureStates(Document &d) {
    auto next = d;
    std::vector<std::pair<std::size_t,std::string>> capturedSources;
    for (std::size_t i = 0; i < preparedChannels_.size(); ++i) {
        auto &original = preparedChannels_[i];
        if (original.kind != "clap" && original.kind != "vst3")
            continue;
        for (auto &current : next.channels)
            if (current.id == original.id && sameInstrumentSource(current,original)){
                current.pluginState = capturePluginState(*instruments_[i]);
                capturedSources.emplace_back(i,current.pluginState);
            }
    }
    for (std::size_t bus = 0; bus < std::min(next.mixer.size(), preparedEffects_.size()); ++bus)
        for (std::size_t slot = 0; slot < preparedEffects_[bus].size(); ++slot)
            if (effects_[bus][slot])
                for (auto &current : next.mixer[bus].effects)
                    if (current.id == preparedEffects_[bus][slot].id &&
                        current.asset == preparedEffects_[bus][slot].asset)
                        current.state = capturePluginState(*effects_[bus][slot]);
    d = std::move(next);
    for(auto &[index,state]:capturedSources)preparedChannels_[index].pluginState.swap(state);
}
void AudioEngine::seek(std::uint64_t frame) {
    midiClock_.clear();captureClock_->clear();
    reset();
    position_ = std::min(frame,loop_.load(std::memory_order_relaxed)?std::max(plan_.length,plan_.loopEnd):plan_.length);capturePosition_=position_;
    std::unordered_map<std::uint64_t, PlaybackEvent> held;
    while (event_ < plan_.events.size() && plan_.events[event_].frame <= position_) {
        auto e = plan_.events[event_++];
        if(e.expression){if(auto it=held.find(e.id);it!=held.end()){if(e.expression==1)it->second.pressure=e.expressionValue;else it->second.brightness=e.expressionValue;}}
        else if (e.pitch) {
            if (held.contains(e.id))
                updateHeldPitch(held[e.id],e);
        } else if (e.on)
            held[e.id] = e;
        else
            held.erase(e.id);
    }
    for (auto &[id, e] : held){
        instruments_[e.channel]->prefetchNoteWithHistory(e.hz,e.historyAt(position_,sampleRate_),true);
        restorePlaybackNote(*instruments_[e.channel],e,position_,sampleRate_);
        restoreExpressions(*instruments_[e.channel],e);
    }
    displayedPosition_.store(position_, std::memory_order_relaxed);
    prefetchEvent_=event_;
}
void AudioEngine::reset() {
    playbackGeneration_.fetch_add(1,std::memory_order_relaxed);
    // Device stopped: retire the previous playback epoch before any UI editor callback.
    for(auto &plugin:instruments_)plugin->publishUiEventClock(-1,0,sampleRate_,0);
    for(auto &chain:effects_)for(auto &plugin:chain)if(plugin)plugin->publishUiEventClock(-1,0,sampleRate_,0);
    clearPlanUpdates();
    postroll_=false;
    countIn_.reset();
    countInRemaining_.store(0, std::memory_order_relaxed);
    for (auto &chain : sourceDelays_)
        for(auto &delay:chain)delay.reset();
    inputDelay_.reset();
    inputOnly_=false;
    for (auto &delay : busDelays_)delay.reset();
    for (auto &delay : limiterDelays_)delay.reset();
    for (auto &effect : busEffects_)effect.reset();
    for (auto &instrument : instruments_)
        instrument->silence();
    livePreview_->fill({});renderedFrames_=0;
    previewRead_ = 0;
    previewWrite_ = 0;
    previewPanic_ = false;
    auditionOnly_ = false;
    event_ = 0;prefetchEvent_=0;
    position_ = 0;loopOffset_=0;capturePosition_=0;midiLoopRecording_=false;
    displayedPosition_ = 0;
    finished_ = false;
    peak_ = 0;
    for (auto &peak : busPeaks_)
        peak.store(0, std::memory_order_relaxed);
}
void AudioEngine::releasePrepared() {
    reset();
    instruments_.clear();audioInstruments_.fill(nullptr);for(auto &routes:audioRoutes_)routes.clear();
    for(auto &chain:effects_)chain.clear();
    preparedChannels_.clear();preparedEffects_.clear();
    playbackBindings_.reset();
    plan_=RenderPlan{};pluginAutomationReads_.reset();streamingSources_=false;
    busCount_=0;latency_=automationLatency_=0;endFrame_=0;
    automationError_.store(false);planRejected_.store(false);
}
void AudioEngine::updateMix(const Document &d) {
    if (d.channels.size() != instruments_.size() || d.mixer.size() != busCount_)
        return;
    double knownTail=0;
    for(const auto &bus:d.mixer){
        if(bus.reverbEnabled && bus.reverbMix>0)knownTail+=bus.reverbPreDelayMs*.001+bus.reverbRoomMs*.008+bus.reverbRt60*2;
        if(bus.delayEnabled && bus.delayMix>0)knownTail+=bus.delayMs*.001*(bus.delayFeedback>0?1+std::log(1e-6)/std::log(bus.delayFeedback):1);
    }
    builtinTailFrames_.store(std::uint64_t(std::ceil(sampleRate_*std::clamp(knownTail,3.,120.))),std::memory_order_relaxed);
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
        update(busMix_[i], m.gain, m.pan, m.muted, m.solo);
        busEffects_[i].update(m);
    }
}
void AudioEngine::dispatchPreviousSource(const PlaybackEvent &event){
    if(!sourceTransition_ || !sourceHadAudio_)return;
    const auto found=std::find_if(sourceTransition_->sources.begin(),sourceTransition_->sources.end(),[&](const auto &s){return s.channel==event.channel;});
    if(found==sourceTransition_->sources.end() || found->previousFailed)return;
    auto &instrument=*found->previous;
    if(event.expression)dispatchExpression(instrument,event);
    else if(event.pitch)instrument.setPitch(event.id,event.hz);
    else if(!event.on)instrument.noteOff(event.id);
    else restorePlaybackNote(instrument,event,event.frame,sampleRate_);
}
void AudioEngine::renderSegment(float *output, int frames) {
    const bool timeline=!auditionOnly_.load(std::memory_order_relaxed) && !inputOnly_.load(std::memory_order_relaxed) && !countInRender_;
    std::fill_n(output, std::size_t(frames) * 2, 0.f);
    std::array<std::array<float, 512>, 33> buses{};
    std::array<float, 512> scratch{},previousSource{};
    std::array<std::array<float, 256>, 33> detector{};
    std::array<float, 33> peaks{};
    bool channelSolo = false, busSolo = false;
    for (std::size_t i = 0; i < instruments_.size(); ++i)
        channelSolo |= channelMix_[i].solo.load(std::memory_order_relaxed);
    for (std::size_t i = 1; i < busCount_; ++i)
        busSolo |= busMix_[i].solo.load(std::memory_order_relaxed);
    auto control = [&](AtomicStrip &m, bool solo, float automatedGain = -1,
                       float automatedPan = 2) {
        auto gain = automatedGain < 0 ? m.gain.load(std::memory_order_relaxed) : automatedGain,
             pan = automatedPan > 1 ? m.pan.load(std::memory_order_relaxed) : automatedPan;
        if (m.muted.load(std::memory_order_relaxed) ||
            (solo && !m.solo.load(std::memory_order_relaxed)))
            gain = 0;
        return std::pair{gain * (pan > 0 ? 1 - pan : 1), gain * (pan < 0 ? 1 + pan : 1)};
    };
    const bool hasParameterCurves=!plan_.pluginAutomation.empty() || !plan_.eqAutomation.empty();
    const int quantum=hasParameterCurves?32:256;
    for (int offset = 0; offset < frames;) {
        int count = std::min(!hasParameterCurves?256:quantum-int((position_+offset)%quantum), frames-offset);
        const auto frame=position_+offset;
        if(timeline && !postroll_ && sourceTransition_ && sourceHadAudio_){const auto &events=sourceTransition_->previousSourceEvents;
            while(sourceOldEvent_<events.size() && events[sourceOldEvent_].event.frame<=frame)dispatchPreviousSource(events[sourceOldEvent_++].event);
            if(sourceOldEvent_<events.size())count=int(std::min(std::uint64_t(count),events[sourceOldEvent_].event.frame-frame));
        }
        const auto boundary=std::upper_bound(plan_.pluginAutomationFrames.begin(),plan_.pluginAutomationFrames.end(),frame);
        auto controlFrame=(frame/32)*32;
        if(boundary!=plan_.pluginAutomationFrames.begin())controlFrame=std::max(controlFrame,*std::prev(boundary));
        if(boundary!=plan_.pluginAutomationFrames.end())count=int(std::min(std::uint64_t(count),*boundary-frame));
        double beat = plan_.tempo.beatAt(double(position_ + offset) / sampleRate_);
        int num = 4, den = 4;
        for (auto &meter : plan_.meters) {
            if (meter.at.value() > beat)
                break;
            num = meter.numerator;
            den = meter.denominator;
        }
        auto transport = [&](IInstrument &plugin) {
            plugin.setEventProjectFrame(!timeline?-1:std::int64_t(position_+offset));
            plugin.setTransport(plan_.tempo.bpmAt(beat), beat, num, den,
                                timeline && !postroll_,
                                loop_.load(std::memory_order_relaxed),
                                plan_.tempo.beatAt(double(plan_.loopStart) / sampleRate_),
                                plan_.tempo.beatAt(double(plan_.loopEnd) / sampleRate_));
            // Match BPM at first/last sample; avoid interpolating a step at the next block boundary.
            const double lastBeat=plan_.tempo.beatAt(double(frame+count-1)/sampleRate_);
            plugin.setTempoIncrement(count>1?(plan_.tempo.bpmAt(lastBeat)-plan_.tempo.bpmAt(beat))/(count-1):0);

        };
        for (std::size_t channel=0;channel<instruments_.size();++channel){
            audioInstruments_[channel]->setParameterTouchGuard(nativeTouchReads_[channel].load(std::memory_order_relaxed));transport(*audioInstruments_[channel]);
        }
        for (std::size_t bus=0;bus<effects_.size();++bus)
            for (std::size_t slot=0;slot<effects_[bus].size();++slot)
                if (effects_[bus][slot]){
                    effects_[bus][slot]->setParameterTouchGuard(effectTouchReads_[bus][slot].load(std::memory_order_relaxed));transport(*effects_[bus][slot]);
                }
        for (std::size_t bus = 0; bus < busCount_; ++bus)
            std::fill_n(buses[bus].data(), std::size_t(count) * 2, 0.f);
        if(timeline)for(std::size_t curveIndex=0;curveIndex<plan_.pluginAutomation.size();++curveIndex){
            const auto &curve=plan_.pluginAutomation[curveIndex];
            auto *plugin=curve.isEffect()?effects_[curve.bus][curve.slot].get():audioInstruments_[curve.channel];
            if(plugin && pluginAutomationReads_[curveIndex].load(std::memory_order_relaxed) && !((curve.isEffect()?effectTouchReads_[curve.bus][curve.slot].load(std::memory_order_relaxed):nativeTouchReads_[curve.channel].load(std::memory_order_relaxed)) && plugin->parameterGestureActive(curve.parameter)) && !curve.curve.points.empty() && !plugin->setAutomationParameter(curve.parameter,curve.curve.valueAt(double(controlFrame)-curve.latencyOffset,0)))
                automationError_.store(true);
        }
        for(std::size_t bus=0;bus<busCount_;++bus)busEffects_[bus].clearEqAutomation();
        if(timeline)for(const auto &curve:plan_.eqAutomation)
            if(eqAutomationReads_[curve.target.bus][curve.target.band*3+std::size_t(curve.target.parameter)].load(std::memory_order_relaxed) && !curve.curve.points.empty() && !busEffects_[curve.target.bus].setEqAutomation(curve.target.band,curve.target.parameter,curve.curve.valueAt(double(controlFrame)-curve.latencyOffset,0)))automationError_.store(true);
        if(!inputOnly_.load(std::memory_order_relaxed) && !countInRender_)for(std::size_t channel=0;channel<instruments_.size();++channel){
            auto &instrument=*audioInstruments_[channel];
            auto old=sourceTransition_?std::find_if(sourceTransition_->sources.begin(),sourceTransition_->sources.end(),[&](const auto &s){return s.channel==channel;}):std::vector<PlanUpdate::Source>::iterator{};
            const bool changing=sourceTransition_ && old!=sourceTransition_->sources.end();
            instrument.render(scratch.data(),count);
            if(changing && (instrument.takeProcessingError() || (old->native && old->native->phase.load(std::memory_order_acquire)!=PreparedPluginSource::Phase::Ready)))sourceProcessingError_.store(true,std::memory_order_release);
            auto mixSource=[&](IInstrument &source,const auto &routes,auto &delays,const float *aggregate,bool previous,bool failed){
                for(std::size_t output=0;output<std::max(std::size_t(1),routes.size());++output){
                    if(failed)std::fill_n(previousSource.data(),count*2,0.f);
                    else if(routes.empty())std::copy_n(aggregate,count*2,previousSource.data());
                    else if(!source.copyOutputBus(output,previousSource.data(),count)){
                        std::fill_n(previousSource.data(),count*2,0.f);
                        if(previous)previousSourceError_.store(true,std::memory_order_release);else if(changing)sourceProcessingError_.store(true,std::memory_order_release);else automationError_.store(true);
                    }
                    delays[output].process(previousSource.data(),count);
                    const int route=routes.empty()?channelMix_[channel].route.load(std::memory_order_relaxed):routes[output];
                    if(route<0 || std::size_t(route)>=busCount_ || (route==0 && busSolo))continue;
                    for(int i=0;i<count;++i){auto [left,right]=control(channelMix_[channel],channelSolo);
                        auto &curves=plan_.automation[channel];
                        if(timeline && (!curves[0].points.empty() || !curves[1].points.empty())){
                            const auto musicalFrame=std::max(0.,double(position_+offset+i)-automationLatency_);
                            const auto gain=curves[0].points.empty()?-1.f:float(std::pow(10.,curves[0].valueAt(musicalFrame,0)/20));
                            const auto pan=curves[1].points.empty()?2.f:float(curves[1].valueAt(musicalFrame,0));
                            std::tie(left,right)=control(channelMix_[channel],channelSolo,gain,pan);
                        }
                        if(changing){const auto at=sourceFadeCursor_+unsigned(i)+1;const auto warm=sourceTransition_->sourceWarmFrames;
                            const auto blend=at<=warm?0.f:!sourceHadAudio_?1.f:std::min(1.f,float(at-warm)/256.f);
                            const auto weight=previous?1-blend:blend;left*=weight;right*=weight;
                        }
                        buses[route][2*i]+=previousSource[2*i]*left;buses[route][2*i+1]+=previousSource[2*i+1]*right;
                    }
                }
            };
            mixSource(instrument,audioRoutes_[channel],sourceDelays_[channel],scratch.data(),false,false);
            if(changing && sourceHadAudio_){
                auto &previous=*old->previous;transport(previous);previous.setParameterTouchGuard(nativeTouchReads_[channel].load(std::memory_order_relaxed));
                if(timeline)for(std::size_t index=0;index<sourceTransition_->plan.pluginAutomation.size();++index){const auto &curve=sourceTransition_->plan.pluginAutomation[index];
                    if(!curve.isEffect() && curve.channel==channel && pluginAutomationReads_[index].load(std::memory_order_relaxed) && !(nativeTouchReads_[channel].load(std::memory_order_relaxed) && previous.parameterGestureActive(curve.parameter)) && !curve.curve.points.empty() && !previous.setAutomationParameter(curve.parameter,curve.curve.valueAt(double(controlFrame)-curve.latencyOffset,0))){old->previousFailed=true;previousSourceError_.store(true,std::memory_order_release);}
                }
                if(!old->previousFailed)previous.render(scratch.data(),count);
                if(previous.takeProcessingError()){old->previousFailed=true;previousSourceError_.store(true,std::memory_order_release);}
                mixSource(previous,old->routes,*old->delays,scratch.data(),true,old->previousFailed);
            }
        }
        // Always advance the input compensation line, including disabled monitoring.
        const bool monitor=monitorEnabled_.load(std::memory_order_relaxed);
        const int inputRoute=monitorRoute_.load(std::memory_order_relaxed);
        const float inputGain=monitorGain_.load(std::memory_order_relaxed);
        for(int i=0;i<count;++i){
            const auto index=std::size_t(callbackInputCursor_+offset+i)*callbackInputChannels_;
            float l=callbackInput_?callbackInput_[index]:0.f;
            float r=callbackInput_?callbackInput_[index+(callbackInputChannels_==2?1:0)]:0.f;
            scratch[2*i]=monitor && std::isfinite(l)?l*inputGain:0.f;
            scratch[2*i+1]=monitor && std::isfinite(r)?r*inputGain:0.f;
        }
        inputDelay_.process(scratch.data(),count);
        if(monitor && inputRoute>=0 && std::size_t(inputRoute)<busCount_ && !(inputRoute==0 && busSolo))
            for(int i=0;i<count*2;++i)buses[inputRoute][i]+=scratch[i];
        for (std::size_t bus = 1; bus < busCount_; ++bus) {
            for (auto &fx : effects_[bus])
                if (fx) {
                    fx->setAudioInput(buses[bus].data());
                    fx->render(scratch.data(), count);
                    std::copy_n(scratch.data(), count * 2, buses[bus].data());
                }
            busDelays_[bus].process(buses[bus].data(), count);
            busEffects_[bus].eq(buses[bus].data(), count);
        }
        busDelays_[0].process(buses[0].data(), count);
        for (std::size_t bus = 0; bus < busCount_; ++bus)
            for (int i = 0; i < count; ++i)
                detector[bus][i] =
                    std::max(std::abs(buses[bus][2 * i]), std::abs(buses[bus][2 * i + 1]));
        for (std::size_t bus = 1; bus < busCount_; ++bus) {
            int source = busEffects_[bus].sidechain();
            busEffects_[bus].processCompression(
                buses[bus].data(), count,
                source >= 1 && source < int(busCount_) ? detector[source].data() : nullptr);
            busEffects_[bus].delay(buses[bus].data(), count);
            busEffects_[bus].reverb(buses[bus].data(), count);
        }
        for (std::size_t bus = 1; bus < busCount_; ++bus) {
            auto [left, right] = control(busMix_[bus], busSolo);
            for (int i = 0; i < count; ++i) {
                buses[bus][2*i]*=left;buses[bus][2*i+1]*=right;
            }
            busEffects_[bus].limit(buses[bus].data(),count);
            limiterDelays_[bus].process(buses[bus].data(),count);
            for(int i=0;i<count;++i){const auto l=buses[bus][2*i],r=buses[bus][2*i+1];
                peaks[bus]=std::max({peaks[bus],std::abs(l),std::abs(r)});
                buses[0][2*i]+=l;buses[0][2*i+1]+=r;
            }
        }
        for (auto &fx : effects_[0])
            if (fx) {
                fx->setAudioInput(buses[0].data());
                fx->render(scratch.data(), count);
                std::copy_n(scratch.data(), count * 2, buses[0].data());
            }
        busEffects_[0].eq(buses[0].data(), count);
        int source = busEffects_[0].sidechain();
        busEffects_[0].processCompression(
            buses[0].data(), count,
            source >= 1 && source < int(busCount_) ? detector[source].data() : nullptr);
        busEffects_[0].delay(buses[0].data(), count);
        busEffects_[0].reverb(buses[0].data(), count);
        auto [left, right] = control(busMix_[0], false);
        auto master = masterGain_.load(std::memory_order_relaxed);
        for (int i = 0; i < count; ++i) {
            auto gain = master;
            if (timeline && !plan_.masterAutomation.points.empty()) {
                const double frame = std::max(0., double(position_ + offset + i) - (latency_-masterLimiterLatency_));
                gain = float(std::pow(10., plan_.masterAutomation.valueAt(frame, 0) / 20));
            }
            auto l = buses[0][2 * i] * left * gain, r = buses[0][2 * i + 1] * right * gain;
            if (metronome_.load(std::memory_order_relaxed) &&
                timeline && !postroll_) {
                const auto clock=position_+offset+i;const auto upstream=latency_-masterLimiterLatency_;
                const auto click = clock>=upstream?clickTrack_.sample(clock-upstream):0.f;
                l += click;
                r += click;
            }
            if(countInRender_){const auto click=countIn_.sample();l+=click;r+=click;}
            buses[0][2*i]=l;buses[0][2*i+1]=r;
        }
        busEffects_[0].limit(buses[0].data(),count);
        std::copy_n(buses[0].data(),count*2,output+offset*2);
        for(int i=0;i<count;++i)peaks[0]=std::max({peaks[0],std::abs(buses[0][2*i]),std::abs(buses[0][2*i+1])});
        if(!inputOnly_.load(std::memory_order_relaxed) && !countInRender_){
            renderedFrames_+=unsigned(count);
            if(sourceTransition_){sourceFadeCursor_+=unsigned(count);if(sourceFadeCursor_>=sourceTransition_->sourceWarmFrames+(sourceHadAudio_?256u:0u))finishSourceTransition();}
        }
        offset += count;
    }
    callbackInputCursor_+=std::uint32_t(frames);
    for (std::size_t i = 0; i < busCount_; ++i)
        busPeaks_[i].store(peaks[i], std::memory_order_relaxed);
}
bool AudioEngine::previewNote(std::uint64_t id, std::size_t channel, double hz, double velocity,
                              bool on) noexcept {
    auto write = previewWrite_.load(std::memory_order_relaxed), next = (write + 1) % 256;
    if (next == previewRead_.load(std::memory_order_acquire)) {
        if (!on)
            previewPanic_.store(true, std::memory_order_release);
        return false;
    }
    previewQueue_[write] = {id, hz, velocity, channel, on};
    previewWrite_.store(next, std::memory_order_release);
    return true;
}
bool AudioEngine::previewPitch(std::uint64_t id,std::size_t channel,double hz) noexcept {
    if(!id || !std::isfinite(hz) || hz<=0 || hz>=sampleRate_*.5)return false;
    const auto write=previewWrite_.load(std::memory_order_relaxed),next=(write+1)%256;
    if(next==previewRead_.load(std::memory_order_acquire))return false;
    previewQueue_[write]={id,hz,0,channel,false,3};previewWrite_.store(next,std::memory_order_release);return true;
}
bool AudioEngine::previewExpression(std::uint64_t id,std::size_t channel,double value,bool brightness) noexcept {
    if(!id || !std::isfinite(value) || value<0 || value>1)return false;
    const auto write=previewWrite_.load(std::memory_order_relaxed),next=(write+1)%256;
    if(next==previewRead_.load(std::memory_order_acquire))return false;
    previewQueue_[write]={id,0,value,channel,false,brightness?2u:1u};
    previewWrite_.store(next,std::memory_order_release);return true;
}
void AudioEngine::drainPreview() noexcept {
    if(postroll_){
        previewPanic_.store(false,std::memory_order_relaxed);
        previewRead_.store(previewWrite_.load(std::memory_order_acquire),std::memory_order_release);
        return;
    }
    if (previewPanic_.exchange(false, std::memory_order_acq_rel)) {
        livePreview_->fill({});
        if(sourceTransition_)for(auto &source:sourceTransition_->sources)source.previous->silence();
        for (auto &instrument : audioSources())
            instrument->silence();
        previewRead_.store(previewWrite_.load(std::memory_order_acquire),
                           std::memory_order_release);
        return;
    }
    auto read = previewRead_.load(std::memory_order_relaxed),
         write = previewWrite_.load(std::memory_order_acquire);
    while (read != write) {
        auto &e = previewQueue_[read];
        if (e.channel < instruments_.size()) {
            auto held=std::find_if(livePreview_->begin(),livePreview_->end(),[&](const auto &v){return v.id==e.id && v.channel==e.channel;});
            if(e.expression){if(held!=livePreview_->end()){if(e.expression==3){held->frequencySeconds+=held->hz*double(renderedFrames_-held->pitchFrame)/sampleRate_;held->pitchFrame=renderedFrames_;held->hz=e.hz;}else if(e.expression==1)held->pressure=e.velocity;else held->brightness=e.velocity;}}
            else if(e.on){
                if(held==livePreview_->end())held=std::find_if(livePreview_->begin(),livePreview_->end(),[](const auto &v){return !v.id;});
                if(held==livePreview_->end()){previewPanic_.store(true,std::memory_order_release);planRejected_.store(true,std::memory_order_release);}
                else {*held={e.id,renderedFrames_,e.hz,e.velocity,-1,-1,e.channel};held->pitchFrame=renderedFrames_;}
            }else if(held!=livePreview_->end())*held={};
            auto dispatch=[&](IInstrument &instrument,bool start){
                if(e.expression==3)instrument.setPitch(e.id,e.hz);
                else if(e.expression==1){if(instrument.supportsPressure())instrument.setPressure(e.id,e.velocity);}
                else if(e.expression==2){if(instrument.supportsBrightness())instrument.setBrightness(e.id,e.velocity);}
                else if(e.on){if(start)instrument.noteOn(e.id,e.hz,e.velocity);}
                else instrument.noteOff(e.id);
            };
            dispatch(*audioInstruments_[e.channel],true);
            if(sourceTransition_ && (sourceTransition_->sourceMask&(std::uint32_t(1)<<e.channel))){
                const auto source=std::find_if(sourceTransition_->sources.begin(),sourceTransition_->sources.end(),[&](const auto &v){return v.channel==e.channel;});
                dispatch(*source->previous,false); // Release/expression also reaches the fading held key.
            }
        }
        read = (read + 1) % 256;
    }
    previewRead_.store(read, std::memory_order_release);
}
void AudioEngine::beginCountIn(int bars, int numerator, int denominator) {
    const auto bpm = plan_.tempo.bpmAt(plan_.tempo.beatAt(double(position_) / sampleRate_));
    countIn_.prepare(sampleRate_, bars, bpm, numerator, denominator);
    countInRemaining_.store(countIn_.remaining(), std::memory_order_relaxed);
}
void AudioEngine::prefetchSources(){
    if(!streamingSources_)return;
    const auto looping=loop_.load(std::memory_order_relaxed);
    const auto horizon=looping?std::min(position_+std::uint64_t(sampleRate_),plan_.loopEnd):position_+std::uint64_t(sampleRate_);
    while(prefetchEvent_<plan_.events.size() && plan_.events[prefetchEvent_].frame<=horizon){
        const auto &e=plan_.events[prefetchEvent_++];if(e.on && !e.pitch && !e.expression)audioInstruments_[e.channel]->prefetchNoteWithHistory(e.hz,e.historyAt(e.frame,sampleRate_));
    }
    if(looping && position_+std::uint64_t(sampleRate_)>=plan_.loopEnd){
        for(const auto &e:plan_.loopHeld)audioInstruments_[e.channel]->prefetchNoteWithHistory(e.hz,e.historyAt(plan_.loopStart,sampleRate_));
        for(auto i=plan_.loopEvent;i<plan_.events.size() && plan_.events[i].frame<=plan_.loopStart+std::uint64_t(sampleRate_);++i){const auto &e=plan_.events[i];if(e.on && !e.pitch && !e.expression)audioInstruments_[e.channel]->prefetchNoteWithHistory(e.hz,e.historyAt(e.frame,sampleRate_));}
    }
}
void AudioEngine::beginPostroll() noexcept {
    if(postroll_)return;
    postroll_=true;livePreview_->fill({});
    if(sourceTransition_)for(auto &source:sourceTransition_->sources)source.previous->releaseAllNotes();
    loop_.store(false,std::memory_order_relaxed);
    countIn_.reset();countInRemaining_.store(0,std::memory_order_relaxed);
    for(auto &instrument:audioSources())instrument->releaseAllNotes();
}
void AudioEngine::setInputMonitor(bool enabled,int route,double gainDb) noexcept {
    if(!std::isfinite(gainDb))gainDb=-12;
    monitorRoute_.store(route>=0 && route<33?route:0,std::memory_order_relaxed);
    monitorGain_.store(float(std::pow(10.,std::clamp(gainDb,-60.,12.)/20.)),std::memory_order_relaxed);
    monitorEnabled_.store(enabled,std::memory_order_relaxed);
}
void AudioEngine::processInputAt(const float *input,unsigned channels,float *output,std::uint32_t frames,std::uint64_t ns) noexcept {
    callbackInput_=(channels==1 || channels==2)?input:nullptr;
    callbackInputChannels_=channels==2?2:1;callbackInputCursor_=0;
    processAt(output,frames,ns);
    callbackInput_=nullptr;callbackInputChannels_=0;callbackInputCursor_=0;
}
double PlaybackPlanUpdate::Voice::valueAt(unsigned lane,std::uint64_t frame,double fallback) const noexcept {
    const auto &points=values[lane];
    const auto next=std::upper_bound(points.begin(),points.end(),frame,[](auto f,const auto &e){return f<e.frame;});
    if(next==points.begin())return fallback;
    return lane==0?(next-1)->hz:(next-1)->expressionValue;
}
NotePlaybackHistory PlaybackPlanUpdate::Voice::historyAt(std::uint64_t frame,double rate) const noexcept {
    const auto &points=values[0];const auto next=std::upper_bound(points.begin(),points.end(),frame,[](auto f,const auto &e){return f<e.frame;});
    if(next==points.begin())return on.historyAt(frame,rate);
    return (next-1)->historyAt(frame,rate);
}
void AudioEngine::dispatchPlaybackEvent(const PlaybackEvent &e){
    auto &instrument=*audioInstruments_[e.channel];
    if(e.expression)dispatchExpression(instrument,e);
    else if(e.pitch)instrument.setPitch(e.id,e.hz);
    else if(!e.on)instrument.noteOff(e.id);
    else restorePlaybackNote(instrument,e,e.frame,sampleRate_);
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
bool AudioEngine::reconcilePlayback(const PlanUpdate &update) noexcept {
    std::size_t count=0;if(!collectPlaybackDeltas(update,count))return false;auto &hits=*liveEditScratch_;
    auto changed=[&](std::uint64_t id){
        const auto d=std::lower_bound(update.deltas.begin(),update.deltas.end(),id,[](const auto &d,auto id){return d.id<id;});
        return d!=update.deltas.end() && d->id==id;
    };
    // A normal block has not consumed events at its cursor; seek() already has.
    if(event_<plan_.events.size() && plan_.events[event_].frame==position_){
        auto at=std::lower_bound(update.plan.events.begin(),update.plan.events.end(),position_,[](const auto &e,auto frame){return e.frame<frame;});
        for(;at!=update.plan.events.end() && at->frame==position_;++at)if(!changed(at->id))dispatchPlaybackEvent(*at);
    }
    for(std::size_t i=0;i<count;++i){
        const auto &d=update.deltas[hits[i]];const auto &a=d.before,&b=d.after;
        const bool was=a.on.id && a.onIndex<event_ && a.offIndex>=event_;
        const bool now=b.on.id && b.on.frame<=position_ && position_<b.end;
        if(!was && !now)continue;
        const auto hz=now?b.valueAt(0,position_,b.on.hz):0.;
        const bool playable=now && std::isfinite(hz) && hz>0 && hz<sampleRate_*.5;
        const bool same=was && playable && !(update.sourceMask&(std::uint32_t(1)<<b.on.channel)) && a.on.channel==b.on.channel &&
                        a.on.frame==b.on.frame && a.on.elapsedSeconds==b.on.elapsedSeconds;
        const bool live=same && audioInstruments_[b.on.channel]->supportsLivePitch() && audioInstruments_[b.on.channel]->isNoteHeld(d.id);
        const auto oldHz=was && audioInstruments_[a.on.channel]->supportsLivePitch()?a.valueAt(0,position_,a.on.hz):a.on.hz;
        const bool preserve=same && (live || hz==oldHz);
        if(was && !preserve && !(update.sourceMask&(std::uint32_t(1)<<a.on.channel)))audioInstruments_[a.on.channel]->noteOff(d.id);
        if(!playable)continue;
        auto &instrument=*audioInstruments_[b.on.channel];
        if(preserve){if(live)instrument.setPitch(d.id,hz);}
        else instrument.seekNoteWithHistory(d.id,hz,b.on.velocity,b.historyAt(position_,sampleRate_));
        if(!a.values[1].empty() || !b.values[1].empty()){
            if(instrument.supportsPressure())instrument.setPressure(d.id,b.valueAt(1,position_,0));
        }
        if(!a.values[2].empty() || !b.values[2].empty()){
            if(instrument.supportsBrightness())instrument.setBrightness(d.id,b.valueAt(2,position_,64./127));
        }
    }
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
        for(std::size_t i=0;i<count;++i){const auto &v=update.deltas[(*liveEditScratch_)[i]].after;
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
void AudioEngine::installSources(PlanUpdate &update) noexcept {
    sourceOldEvent_=std::lower_bound(update.previousSourceEvents.begin(),update.previousSourceEvents.end(),event_,[](const auto &e,auto i){return e.index<i;})-update.previousSourceEvents.begin();
    sourceHadAudio_=renderedFrames_!=0 || position_!=0;sourceTransitionMask_.store(update.sourceMask,std::memory_order_release);
    for(auto &source:update.sources){
        source.previous=audioInstruments_[source.channel];audioInstruments_[source.channel]=source.instrument.get();
        audioRoutes_[source.channel].swap(source.routes);
        for(std::size_t output=0;output<32;++output)std::swap(sourceDelays_[source.channel][output],(*source.delays)[output]);
    }
    update.sourcesAdopted=true;
    streamingSources_=std::any_of(audioSources().begin(),audioSources().end(),[](const auto *source){return source->usesStreaming();});
}
void AudioEngine::finishSourceTransition() noexcept {
    auto *update=sourceTransition_;sourceTransition_=nullptr;
    for(auto &source:update->sources)source.previous->stopProcessing();
    retiredPlan_.store(update,std::memory_order_release); // Nothing below this store may touch update.
}
void AudioEngine::process(float *output, std::uint32_t frames) noexcept {
    const auto ns=std::uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch()).count());
    callbackInputCursor_=0;
    processAt(output,frames,ns);
    callbackInputCursor_=0;
}
void AudioEngine::processAt(float *output,std::uint32_t frames,std::uint64_t clockNs) noexcept {
    if(!frames)return;
    endFrame_=plan_.length+builtinTailFrames_.load(std::memory_order_relaxed)+latency_;
    if (instruments_.empty()) {
        std::fill_n(output, size_t(frames) * 2, 0.f);
        return;
    }
    // A single producer publishes fully compiled storage. Old storage is reclaimed
    // by the main thread; the callback only swaps vectors and updates its cursor.
    auto *pending=pendingPlan_.load(std::memory_order_acquire);
    if (!countIn_.remaining() && !postroll_ && !auditionOnly_.load(std::memory_order_relaxed) && !inputOnly_.load(std::memory_order_relaxed) &&
        !sourceTransition_ && !retiredPlan_.load(std::memory_order_acquire) && (!pending || !pending->loopBoundary)) {
        auto readiness=NoteReadiness::Ready;
        if(pending && !pending->sources.empty())readiness=sourcesReady(*pending);
        if(readiness==NoteReadiness::Pending){
            sourceWaitFrames_+=frames;if(sourceWaitFrames_>=std::uint64_t(sampleRate_*10))readiness=NoteReadiness::Failed;
        }
        if(readiness!=NoteReadiness::Pending)if(auto *update=pendingPlan_.exchange(nullptr,std::memory_order_acq_rel)){
            sourceWaitFrames_=0;
            if(readiness==NoteReadiness::Ready){
                if(!update->sources.empty())installSources(*update);
                if(position_<update->safeUntil || reconcilePlayback(*update)){
                    const bool prefix=position_<update->safeUntil;std::swap(plan_,update->plan);
                    if(!prefix)event_=std::upper_bound(plan_.events.begin(),plan_.events.end(),position_,[](auto frame,const auto &e){return frame<e.frame;})-plan_.events.begin();
                    prefetchEvent_=event_;endFrame_=plan_.length+builtinTailFrames_.load(std::memory_order_relaxed)+latency_;finished_.store(false,std::memory_order_relaxed);
                    if(!update->sources.empty()){
                        for(auto &source:update->sources)for(const auto &live:*livePreview_)if(live.id && live.channel==source.channel){
                            auto &instrument=*source.instrument;
                            instrument.seekNoteWithHistory(live.id,live.hz,live.velocity,live.historyAt(renderedFrames_,sampleRate_));
                            if(live.pressure>=0 && instrument.supportsPressure())instrument.setPressure(live.id,live.pressure);
                            if(live.brightness>=0 && instrument.supportsBrightness())instrument.setBrightness(live.id,live.brightness);
                        }
                        sourceTransition_=update;sourceFadeCursor_=0;update=nullptr;
                    }
                }else{
                    for(auto &source:update->sources)audioInstruments_[source.channel]=source.previous;
                    update->sourcesAdopted=false;planRejected_.store(true,std::memory_order_release);
                }
            }else planRejected_.store(true,std::memory_order_release);
            if(update)retiredPlan_.store(update,std::memory_order_release);
        }
    }
    if (!postroll_ && countIn_.remaining() && !inputOnly_.load(std::memory_order_relaxed)) {
        const auto count = std::uint32_t(std::min<std::uint64_t>(frames, countIn_.remaining()));
        midiClock_.publish(-1,count,sampleRate_,clockNs);captureClock_->publish(-1,count,sampleRate_,clockNs);
        for(auto &plugin:audioSources())plugin->publishUiEventClock(-1,count,sampleRate_,clockNs);
        for(auto &chain:effects_)for(auto &plugin:chain)if(plugin)plugin->publishUiEventClock(-1,count,sampleRate_,clockNs);
        countInRender_=true;
        renderSegment(output,int(count));
        countInRender_=false;
        float peak=0;
        for(std::size_t i=0;i<std::size_t(count)*2;++i)peak=std::max(peak,std::abs(output[i]));
        countInRemaining_.store(countIn_.remaining(), std::memory_order_relaxed);
        peak_.store(peak, std::memory_order_relaxed);
        if (count < frames) {
            processAt(output + 2 * count, frames - count,clockNs+std::uint64_t(double(count)*1e9/sampleRate_));
            peak_.store(std::max(peak, peak_.load(std::memory_order_relaxed)),
                        std::memory_order_relaxed);
        }
        return;
    }
    const auto clockFrame=postroll_ || auditionOnly_.load(std::memory_order_relaxed) || inputOnly_.load(std::memory_order_relaxed) || loop_.load(std::memory_order_relaxed)?-1:std::int64_t(position_);
    const auto recordingFrame=postroll_ || auditionOnly_.load(std::memory_order_relaxed) || inputOnly_.load(std::memory_order_relaxed)?-1:std::int64_t(position_+loopOffset_);
    midiClock_.publish(clockFrame,frames,sampleRate_,clockNs);
    captureClock_->publish(recordingFrame,frames,sampleRate_,clockNs);
    for(auto &plugin:audioSources())plugin->publishUiEventClock(clockFrame,frames,sampleRate_,clockNs);
    for(auto &chain:effects_)for(auto &plugin:chain)if(plugin)plugin->publishUiEventClock(clockFrame,frames,sampleRate_,clockNs);
    drainPreview();
    if (auditionOnly_.load(std::memory_order_relaxed) || inputOnly_.load(std::memory_order_relaxed)) {
        renderSegment(output, int(frames));
        float peak = 0;
        for (std::size_t i = 0; i < std::size_t(frames) * 2; ++i)
            peak = std::max(peak, std::abs(output[i]));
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
    prefetchSources();
    while (offset < frames) {
        if (loop_.load(std::memory_order_relaxed) && position_ >= plan_.loopEnd) {
            const bool recording=midiLoopRecording_.load(std::memory_order_relaxed);
            if(!recording)livePreview_->fill({});
            for (auto &instrument : audioSources()){
                if(recording)instrument->releaseAllNotes((std::uint64_t(1)<<62)-1);
                else instrument->silence();
            }
            if(sourceTransition_ && sourceHadAudio_){
                for(auto &source:sourceTransition_->sources){if(recording)source.previous->releaseAllNotes((std::uint64_t(1)<<62)-1);else source.previous->silence();}
                const auto &events=sourceTransition_->previousSourceEvents;
                sourceOldEvent_=std::lower_bound(events.begin(),events.end(),plan_.loopStart,[](const auto &e,auto frame){return e.event.frame<frame;})-events.begin();
                for(auto event:sourceTransition_->plan.loopHeld){
                    event.on=true;event.elapsedSeconds+=double(plan_.loopStart-event.frame)/sampleRate_;event.frame=plan_.loopStart;
                    dispatchPreviousSource(event);
                    const auto source=std::find_if(sourceTransition_->sources.begin(),sourceTransition_->sources.end(),[&](const auto &s){return s.channel==event.channel;});
                    if(source!=sourceTransition_->sources.end())restoreExpressions(*source->previous,event);
                }
            }
            loopOffset_+=position_-plan_.loopStart;
            if(recording && !retiredPlan_.load(std::memory_order_acquire)){
                const auto *ready=pendingPlan_.load(std::memory_order_acquire);
                if(ready && ready->loopBoundary){
                    auto *update=pendingPlan_.exchange(nullptr,std::memory_order_acq_rel);
                    std::swap(plan_,update->plan);retiredPlan_.store(update,std::memory_order_release);
                }
            }
            position_ = plan_.loopStart;
            event_ = plan_.loopEvent;
            prefetchEvent_=event_;prefetchSources();
            for (auto &e : plan_.loopHeld){
                restorePlaybackNote(*audioInstruments_[e.channel],e,plan_.loopStart,sampleRate_);
                restoreExpressions(*audioInstruments_[e.channel],e);
            }
        }
        while (event_ < plan_.events.size() && plan_.events[event_].frame <= position_) {
            auto &e = plan_.events[event_++];
            dispatchPlaybackEvent(e);
        }
        auto count = std::uint64_t(frames - offset);
        if (event_ < plan_.events.size())
            count = std::min(count, plan_.events[event_].frame - position_);
        auto nextTempo =
            std::upper_bound(plan_.tempoFrames.begin(), plan_.tempoFrames.end(), position_);
        if (nextTempo != plan_.tempoFrames.end())
            count = std::min(count, *nextTempo - position_);
        if (loop_.load(std::memory_order_relaxed))
            count = std::min(count, plan_.loopEnd - position_);
        if (!count)
            continue;
        renderSegment(output + 2 * offset, int(count));
        offset += std::uint32_t(count);
        position_ += count;
    }
    float peak = 0;
    for (size_t i = 0; i < size_t(frames) * 2; ++i)
        peak = std::max(peak, std::abs(output[i]));
    peak_.store(peak, std::memory_order_relaxed);
    displayedPosition_.store(position_, std::memory_order_relaxed);
    capturePosition_.store(position_+loopOffset_,std::memory_order_relaxed);
    if (!loop_.load(std::memory_order_relaxed) && event_ == plan_.events.size() &&
        position_ > endFrame_)
        finished_.store(true, std::memory_order_relaxed);
}
bool exportWav(const Document &d, const std::filesystem::path &sf2,
               const std::filesystem::path &path, double sr, const std::atomic<bool> *cancel,
               double tailSeconds, WavEncoding encoding, bool automaticTail, double silenceThresholdDb, double silenceWindowSeconds, MainThreadTasks *mainThreadTasks, const std::filesystem::path &workerExecutable) {
    if (!std::isfinite(sr) || sr < 8000 || sr > 384000 || std::floor(sr) != sr ||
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
    auto mainCall=[&](auto &&call){
        if(mainThreadTasks)mainThreadTasks->invoke(std::forward<decltype(call)>(call));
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
        prepared->prepare(d,sf2,sr,true,workerExecutable);
        owned.reset(prepared.release());
    });
    auto &e=*owned;
    SF_INFO info{};
    info.channels = 2;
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
    auto plan = compilePlayback(d, sr);
    auto minimumEnd=plan.length+std::uint64_t(std::llround(sr*tailSeconds));
    auto remaining = plan.length + std::uint64_t(std::llround(sr * (automaticTail ? 120. : tailSeconds)));
    double silenceSeconds=silenceWindowSeconds;
    const double silenceThreshold=std::pow(10.,silenceThresholdDb/20.);
    if(automaticTail){
        for(const auto &bus:d.mixer){
            if(bus.delayEnabled)silenceSeconds=std::max(silenceSeconds,bus.delayMs/1000.+.05);
            if(std::any_of(bus.effects.begin(),bus.effects.end(),[](const auto &effect){return effect.enabled;}))silenceSeconds=std::max(silenceSeconds,3.);
        }
        for(const auto &channel:d.channels)if(channel.kind=="vst3" || channel.kind=="clap")silenceSeconds=std::max(silenceSeconds,3.);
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
        for(const auto &bus:d.mixer)if(bus.reverbEnabled && bus.reverbMix>0)declared=std::min(cap,declared+std::uint64_t(std::ceil(sr*(bus.reverbRt60*2+bus.reverbPreDelayMs*.001+bus.reverbRoomMs*.008))));
        for(std::size_t i=0;i<d.channels.size();++i)add(e.instrument(i));
        for(std::size_t bus=0;bus<d.mixer.size();++bus)
            for(std::size_t slot=0;slot<d.mixer[bus].effects.size();++slot)add(e.effect(bus,slot));
        minimumEnd=std::max(minimumEnd,plan.length+declared);
    };
    mainCall(refreshDeclaredTail);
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
    auto prime = std::uint64_t(e.latencyFrames());
    while (prime) {
        if (cancel && cancel->load())
            throw std::runtime_error("Export cancelled");
        auto n = std::uint32_t(std::min<std::uint64_t>(256, prime));
        e.process(block.data(), n);
        checkPluginRequests();
        prime -= n;
    }
    while (remaining) {
        if (cancel && cancel->load())
            throw std::runtime_error("Export cancelled");
        auto frames = std::uint32_t(std::min<std::uint64_t>(256, remaining));
        e.process(block.data(), frames);
        checkPluginRequests();
        if (sf_writef_float(file, block.data(), frames) != frames)
            throw std::runtime_error("WAV write failed; check available disk space");
        if(automaticTail){
            for(std::uint32_t frame=0;frame<frames;++frame){
                const auto left=block[frame*2],right=block[frame*2+1];
                if(!std::isfinite(left) || !std::isfinite(right))throw std::runtime_error("Nonfinite export audio");
                if(written+frame>=plan.length && std::max(std::abs(left),std::abs(right))<silenceThreshold)++quiet;else quiet=0;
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
    if (std::filesystem::exists(path))
        throw std::runtime_error("WAV exists; choose another name (new render is in .tmp)");
    std::filesystem::rename(tmp, path);
    return automaticTail && !tailDetected; // True means the safety limit truncated a possible tail.
}
} // namespace cw
