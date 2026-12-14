// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "engine/PluginProgramPreparation.h"
#include "core/Paths.h"
#include "plugins/PreparedProgramInstrument.h"
#include "plugins/PluginHost.h"
#include "plugins/RemoteInstrument.h"
#include "engine/CompiledPluginSysEx.h"
#include "engine/PluginControlHistory.h"
#include "engine/PluginProgramPresetCache.h"
#include "plugins/PluginInputState.h"
#include "plugins/OutputRouting.h"
#include <algorithm>
#include <chrono>
#include <cmath>
#include <unordered_set>
#include <thread>
namespace cw {
bool retainsPluginProgramControls(std::string_view kind,const RenderPlan::PluginProgramHistory &history,bool hasProgram){
    return kind=="clap" || kind=="vst2" || bool(history.input) ||
        std::any_of(history.events.begin(),history.events.end(),[hasProgram](const auto &event){
            return event.kind==MidiControlKind::Controller && (hasProgram || pluginControllerNeedsHistory(event.controller));
        });
}

std::unique_ptr<IInstrument> prepareForwardPluginProgramInstrument(const RenderPlan &plan,std::size_t channel,
        const Channel &source,const std::filesystem::path &root,double rate,const std::filesystem::path &worker,
        std::uint32_t bridgeFrames,bool offline,std::stop_token cancel,PluginProgramPresetCache *cache,PluginWorkerAudioClient::Standby *standby,
        std::optional<std::uint32_t> fixedLatency,std::uint32_t initialLatencyFloor){
    auto check=[&]{if(cancel.stop_requested())throw PluginPresetPreparationCancelled{};};check();
    if(plan.pluginSysEx)for(std::size_t i=0;i<plan.pluginSysEx->bindings.size();++i)
        if(plan.pluginSysEx->bindings[i].channel==channel && plan.pluginSysEx->timeline.contexts[i].sourceOffset>0)
            throw std::runtime_error("SysEx source requires full pre-trim replay");
    const auto count=std::count_if(plan.pluginProgramReceivers.begin(),plan.pluginProgramReceivers.end(),[&](const auto &r){return r.channel==channel;});
    if(!count || count>PluginProgramVoices::maxReceivers)throw std::runtime_error("Forward program receiver capacity exceeded");
    for(const auto &e:plan.events)if(e.channel==channel && e.on && !e.pitch && !e.expression && !e.pluginProgramReceiver)
        throw std::runtime_error("Forward program source contains an unbound note scope");
    std::unordered_set<std::uint64_t> sharedPrograms;
    for(const auto &receiver:plan.pluginProgramReceivers)
        if(receiver.channel==channel && receiver.modePrograms)sharedPrograms.insert(receiver.key);
    if(!sharedPrograms.empty())for(const auto &event:plan.midiEvents){
        check();
        if(event.kind!=1 || !sharedPrograms.contains(event.pluginProgramReceiver))continue;
        const auto &prefix=plan.midiInitial[event.value].prefix;
        if(std::any_of(prefix.begin(),prefix.end(),[](const auto &message){return message.kind==MidiControlKind::ProgramChange;}))
            throw std::runtime_error("Shared Program source requires full pre-trim replay");
    }
    std::vector<PreparedProgramInstrument::Receiver> receivers;receivers.reserve(count);
    for(std::size_t i=0;i<plan.pluginProgramReceivers.size();++i){const auto &r=plan.pluginProgramReceivers[i];if(r.channel!=channel)continue;check();
        const auto job=compilePluginProgramPreparation(plan,i,source,root,rate,worker,bridgeFrames);
        std::unique_ptr<IInstrument> instrument;
        const auto &history=plan.pluginProgramHistories[r.history];
        const bool input=bool(history.input);
        const bool retainControls=retainsPluginProgramControls(source.kind,history,r.event!=SIZE_MAX);
        const bool retainProgramMapping=retainControls && r.event!=SIZE_MAX &&
            !retainsPluginProgramControls(source.kind,history,false);
        if(r.globalNotes){
            instrument=worker.empty()?makePlaybackPlugin(job.plugin,rate,job.index,job.origin,bridgeFrames):makeRemotePlugin(worker,job.plugin,rate,job.index,job.origin,bridgeFrames,standby);
            instrument->setOfflineRender(offline);
        }else if(retainControls){
            // A Program can change the live MIDI assignment without storing
            // it in its native state. Keep the receiver whose mapping was
            // refreshed, along with any gates and incremental CC side effects.
            // This also preserves CLAP's supported stopped-rescan state.
            const auto midiSource=r.modeChannels?std::nullopt:std::optional<unsigned>(job.midiSourceChannel);
            const auto mode=retainProgramMapping?PluginPresetPreparationJob::ReceiverMode::PreserveProgramMapping:
                PluginPresetPreparationJob::ReceiverMode::PreserveControls;
            const auto created=std::chrono::steady_clock::now();
            auto preparePreserved=[&]() -> PreparedPluginProgram {
                PluginPresetPreparationJob preparing(job.plugin,rate,job.index,job.origin,job.controls,0,worker,bridgeFrames,cancel,
                    PluginPresetPreparationJob::UnavailablePolicy::Fail,mode,offline,midiSource,false,standby);
                for(;;){
                    check();
                    preparing.pump();
                    const auto status=preparing.status();
                    if(status.phase==PluginPresetPreparationJob::Phase::Ready){
                        if(auto ready=preparing.takeReceiver(0)){
                            instrument=std::move(ready->instrument);
                            return std::move(ready->preset);
                        }
                    }else if(status.phase==PluginPresetPreparationJob::Phase::Cancelled)throw PluginPresetPreparationCancelled{};
                    else if(status.phase==PluginPresetPreparationJob::Phase::Failed)throw std::runtime_error(status.error);
                    if(status.settlingMs)std::this_thread::sleep_for(std::chrono::milliseconds(1));
                    else std::this_thread::yield();
                }
            };
            // Sustain, other live controls and opaque SysEx require the
            // original processed DSP. Only verified Program/volume history
            // can use a fresh receiver restored from its selected state.
            const bool snapshotHistory=cache && source.kind=="vst3" && !r.modeChannels &&
                std::any_of(job.controls.begin(),job.controls.end(),[](const auto &event){
                    return std::holds_alternative<MidiProgramMessage>(event);
                }) && std::all_of(job.controls.begin(),job.controls.end(),[](const auto &event){
                    const auto *cc=std::get_if<MidiCCMessage>(&event);
                    return std::holds_alternative<MidiProgramMessage>(event) || (cc && cc->controller==7);
                });
            if(snapshotHistory){
                const auto snapshot=cache->get(job,cancel,[&]{
                    auto prepared=preparePreserved();
                    // The native processor owns the selected patch. Replaying a
                    // saved controller parameter list can reselect a stale Program.
                    if(prepared.programs.restorableProgramSnapshot)
                        prepared.state=captureVst3ProgramComponentState(*instrument);
                    return prepared;
                });
                if(!instrument){
                    check();
                    auto restored=worker.empty()?makePlaybackPlugin(job.plugin,rate,job.index,snapshot->state,bridgeFrames):
                        makeRemotePlugin(worker,job.plugin,rate,job.index,snapshot->state,bridgeFrames,standby);
                    const auto programs=restored->midiProgramCapabilities();
                    if(programs.restorableProgramSnapshot && programs.counts==snapshot->programs.counts &&
                       restored->latencyFrames()==snapshot->latency &&
                       samePluginPortLayout(restored->inputBusInfo(),snapshot->inputs) &&
                       samePluginPortLayout(restored->outputBusInfo(),snapshot->outputs)){
                        restored->setOfflineRender(offline);
                        instrument=std::move(restored);
                    }
                }
            }
            if(!instrument)(void)preparePreserved();
            if(r.modePrograms){
                const auto programs=instrument->midiProgramCapabilities();
                if(!programs.valid() || !programs.supports(r.address.channel,0))
                    throw std::runtime_error("Shared CLAP receiver has no MIDI Program port");
                // Honor the same vendor settling window used by a separately
                // prepared Program. The audio thread never sleeps for it.
                const auto deadline=created+std::chrono::milliseconds(programs.restoreSettleMs);
                while(std::chrono::steady_clock::now()<deadline){
                    check();
                    instrument->mainThreadTick();
                    if(instrument->takeRestartRequest())
                        throw std::runtime_error("Shared CLAP Program metadata changed before playback");
                    std::this_thread::sleep_for(std::chrono::milliseconds(2));
                }
            }
        }else{
            const auto prepared=cache?cache->get(job,cancel):std::make_shared<const PreparedPluginProgram>(job.prepare(cancel));check();
            instrument=worker.empty()?makePlaybackPlugin(job.plugin,rate,job.index,prepared->state,bridgeFrames):makeRemotePlugin(worker,job.plugin,rate,job.index,prepared->state,bridgeFrames,standby);
            instrument->setOfflineRender(offline);
        }
        // Preserved receivers already use their final mode. Re-applying it can
        // reject hard-realtime plugins or reset a remote pipeline at handoff.
        check();
        if(r.modeChannels && (instrument->midiNoteChannelMask()&r.modeChannels)!=r.modeChannels)
            throw std::runtime_error("Plugin note dialect cannot share MIDI channel modes");
        std::optional<unsigned> program;if(r.event!=SIZE_MAX)program=plan.pluginProgramHistories[r.history].events[r.event].controller;
        const bool opaque=plan.pluginSysEx && std::any_of(plan.pluginSysEx->bindings.begin(),plan.pluginSysEx->bindings.end(),[&](const auto &b){return b.channel==channel && b.context==r.address.context;});
        // An opaque history can leave autonomous audio in a preserved DSP's
        // delay line just like a captured input prefix. Do not expose it before
        // this epoch is selected and its declared latency has elapsed.
        const auto audible=(input || opaque) && r.selectedAt!=UINT64_MAX?std::max(r.audibleAt,r.selectedAt):r.audibleAt;
        unsigned requestedHostPedals=0;
        if(source.kind=="vst3" && !input && !opaque && !r.globalNotes && !r.modeChannels){
            for(const auto &event:history.events)if(event.kind==MidiControlKind::Controller){
                if(event.controller==64)requestedHostPedals|=1;
                if(event.controller==66)requestedHostPedals|=2;
            }
        }
        receivers.push_back({r.key,r.address,program,r.retireAt,std::move(instrument),audible,opaque,input,r.globalNotes,r.modeChannels,
            retainProgramMapping,requestedHostPedals});
    }
    if(!fixedLatency && initialLatencyFloor){
        // A Program can change the receiver's native latency. Keep any
        // already required latency even when it exceeds the graph's floor.
        for(const auto &receiver:receivers)
            initialLatencyFloor=std::max(initialLatencyFloor,receiver.instrument->latencyFrames());
        fixedLatency=initialLatencyFloor;
    }
    check();auto result=std::make_unique<PreparedProgramInstrument>(std::move(receivers),rate,source.kind=="clap",fixedLatency);
    for(const auto &event:plan.midiEvents)if(event.channel==channel && (event.kind==4 || event.kind==5)){
        check();if(!result->supportsPlaybackMasterExpression(event.address,event.kind==5))throw std::runtime_error("Instrument cannot preserve independent manager expression; original events are retained");
    }
    return result;
}
bool PluginProgramPreparation::samePresetInput(const PluginProgramPreparation &b)const{
    if(channelId!=b.channelId || kind!=b.kind || origin!=b.origin || plugin!=b.plugin || worker!=b.worker ||
       index!=b.index || rate!=b.rate || bridgeFrames!=b.bridgeFrames || midiSourceChannel!=b.midiSourceChannel || controls.size()!=b.controls.size())return false;
    for(std::size_t i=0;i<controls.size();++i){
        if(controls[i].index()!=b.controls[i].index())return false;
        const bool equal=std::visit([&](const auto &m){
            using T=std::decay_t<decltype(m)>;const auto &other=std::get<T>(b.controls[i]);
            if constexpr(std::is_same_v<T,PluginPresetSysEx>)return m.bytes==other.bytes;
            else if constexpr(std::is_same_v<T,PluginPresetParameter>)return m==other;
            else return m.packed()==other.packed();
        },controls[i]);
        if(!equal)return false;
    }
    return true;
}
PreparedPluginProgram PluginProgramPreparation::prepare(std::stop_token cancel)const{
    return preparePluginProgramHistory(plugin,rate,index,origin,controls,worker,bridgeFrames,cancel,midiSourceChannel);
}
PluginProgramPreparation compilePluginProgramPreparation(const RenderPlan &plan,std::size_t receiver,
        const Channel &source,const std::filesystem::path &root,double rate,const std::filesystem::path &worker,std::uint32_t bridgeFrames){
    if(receiver>=plan.pluginProgramReceivers.size() || source.id.empty() ||
       (!isPluginKind(source.kind)) || source.preset<0 || !std::isfinite(rate) || rate<=0 || rate>768000)
        throw std::runtime_error("Invalid plugin program preparation source");
    const auto &r=plan.pluginProgramReceivers[receiver];
    if(r.history>=plan.pluginProgramHistories.size())throw std::runtime_error("Program preparation history missing");
    const auto &h=plan.pluginProgramHistories[r.history];
    if(r.channel!=h.channel || r.address.channel!=h.midiChannel || h.midiChannel>15 ||
       (r.event!=SIZE_MAX && (r.event>=h.events.size() || h.events[r.event].kind!=MidiControlKind::ProgramChange)))
        throw std::runtime_error("Program preparation binding mismatch");
    const auto event=r.event==SIZE_MAX?std::string_view{}:std::string_view(h.events[r.event].id);
    if(pluginProgramReceiverKey(source.id,r.address,event)!=r.key)throw std::runtime_error("Program preparation source identity changed");
    PluginProgramPreparation result;result.key=r.key;result.channelId=source.id;result.kind=source.kind;result.midiSourceChannel=r.address.channel;
    result.origin=source.pluginState;result.index=source.preset;result.rate=rate;result.worker=worker;result.bridgeFrames=bridgeFrames;
    result.plugin=pathFromUtf8(source.asset);if(result.plugin.is_relative())result.plugin=root/result.plugin;
    result.plugin=result.plugin.lexically_normal();
    if(h.input){
        auto initial=loadPluginInputState(source,h.input->state);result.origin=initial.origin;
        if(r.event==SIZE_MAX){
            if(r.modeChannels){
                // The original take has one ordered journal. In shared mode,
                // replay all Bank and Program selections on their original
                // channels, with the exact controllers that surrounded them.
                result.controls=std::move(initial.controls);
                return result;
            }
            for(const auto &group:planPluginInputContinuation(initial))if(group.channels&(1u<<h.midiChannel)){
                result.controls=pluginInputReceiverHistory(initial,group);return result;
            }
            throw std::runtime_error("Initial plugin input source has no receiver");
        }
        // A later Program starts from the entire causal prefix, not merely
        // the controls seen by the currently selected source-channel receiver.
        result.controls=initial.controls;
    }
    // Without a stored take prefix, baseline remains the editable full preset.
    if(r.event==SIZE_MAX)return result;
    if(plan.pluginSysEx && std::any_of(plan.pluginSysEx->bindings.begin(),plan.pluginSysEx->bindings.end(),[&](const auto &b){return b.channel==r.channel && b.context==r.address.context;})){
        if(!plan.pluginSysEx->document || r.clipId.empty())throw std::runtime_error("SysEx preparation source snapshot missing");
        auto history=compilePluginControlHistory(*plan.pluginSysEx->document,r.clipId,r.cycle,source.id,
            {h.events[r.event].at,true,h.events[r.event].id},root,rate,worker,bridgeFrames);
        if(history.patternId!=h.patternId || history.preset.controls.empty())throw std::runtime_error("SysEx program history binding mismatch");
        const auto *program=std::get_if<MidiProgramMessage>(&history.preset.controls.back());
        if(!program || program->channel!=h.midiChannel || program->program!=h.events[r.event].controller)throw std::runtime_error("SysEx program history target differs from source snapshot");
        result.origin=std::move(history.preset.origin);result.controls=std::move(history.preset.controls);return result;
    }
    const auto isProgramControl=[](const MidiControlEvent &e){return e.kind==MidiControlKind::ProgramChange || e.controller==0 || e.controller==32;};
    const auto &sourceEvents=h.input?h.input->events:h.events;
    std::vector<const MidiControlEvent*> events;std::unordered_set<std::string> ids;
    for(const auto &e:sourceEvents){
        if(e.consumed || e.midiChannel>15 || (!h.input && e.midiChannel!=h.midiChannel) || e.id.empty() || !ids.insert(e.id).second ||
           e.controller>127 || e.value>127 || (e.kind==MidiControlKind::ProgramChange && e.value!=0) ||
           (e.kind!=MidiControlKind::Controller && e.kind!=MidiControlKind::ProgramChange))
            throw std::runtime_error("Invalid program preparation history");
        events.push_back(&e);
    }
    std::stable_sort(events.begin(),events.end(),[&](const auto *a,const auto *b){
        return a->at.value()<b->at.value();
    });
    // Capture sequence resolves simultaneous events, never different beats.
    // A moved future CC with an invalidated anchor cannot poison an earlier
    // Program prefix. Ambiguous same-beat selectors still fail closed.
    for(auto begin=events.begin();begin!=events.end();){
        auto end=std::find_if(begin,events.end(),[&](const auto *e){return e->at!=(*begin)->at;});
        if(!h.captureId.empty()){
            std::unordered_set<std::uint64_t> orders;
            const bool valid=std::all_of(begin,end,[&](const auto *e){return e->order && e->orderAt==e->at && orders.insert(e->order).second;});
            const bool selector=std::any_of(begin,end,[&](const auto *e){return isProgramControl(*e) && e->order && e->orderAt==e->at;});
            if(selector && !valid)throw std::runtime_error("Ambiguous captured plugin control order");
            if(valid)std::stable_sort(begin,end,[](const auto *a,const auto *b){return a->order<b->order;});
        }
        begin=end;
    }
    for(const auto *e:events){
        if(result.controls.size()>=4096)throw std::runtime_error("Program preparation history exceeds limit");
        if(e->kind==MidiControlKind::ProgramChange)result.controls.emplace_back(MidiProgramMessage{e->midiChannel,e->controller});
        else result.controls.emplace_back(MidiCCMessage{e->midiChannel,e->controller,e->value});
        if(e->id==h.events[r.event].id){
            if(*e!=h.events[r.event])throw std::runtime_error("Initial plugin input target differs from receiver history");
            return result;
        }
    }
    throw std::runtime_error("Program preparation target missing");
}
}
