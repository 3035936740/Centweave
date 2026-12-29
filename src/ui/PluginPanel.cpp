// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
// Plugin section of the channel settings: native editor, output routing,
// automation takes and host-side parameter controls.
#include "app/PluginPitchCalibration.h"
#include "app/AutoPluginPitch.h"
#include "platform/Process.h"
#include "ui/RollMarkerTimeline.h"
#include "plugins/OutputRouting.h"
#include "plugins/PluginProgramPreset.h"
#include "plugins/PluginHost.h"
#include "plugins/RemoteInstrument.h"
#include "core/Paths.h"
#include "project/BundledAssets.h"
#include "core/InstrumentNames.h"
#include "core/EffectAutomationTarget.h"
#include "instruments/BuiltinFactory.h"
#include "instruments/sf2/Sf2Instrument.h"
#include <utility>
#include "ui/AppShell.h"
#include "ui/FactoryPlugins.h"
#include "gui/MenuAppearance.h"
#include <algorithm>
#include <cwctype>
#include <iterator>
namespace cw {
using gui::Rect;
namespace {
bool isBuiltinPitchSynth(const Channel &channel) {
    return channel.kind=="raster" || channel.kind=="additive";
}
// The 1.1.0 VSTs acknowledge the headless OSC selector without switching
// the oscillator. Its saved state does switch it. Limit this to the known
// three-position selector and an idle, manual edit, never live automation.
bool deferredOscillatorChoice(const Channel &channel,const PluginParameter &p,double value) {
    return p.name=="OSC Type" && ((channel.kind=="vst2" && p.id==2) ||
           (channel.kind=="vst3" && p.id==110335)) &&
           pathFromUtf8(channel.asset).stem()=="Magical8bitPlug2" &&
           std::round(2*p.value)!=std::round(2*value);
}
std::string editorOpenFailure(const IInstrument *plugin, Language language) {
    std::string message=localized("The plugin could not open a native editor. Parameter controls are available below.",language);
    if(plugin){
        const std::string detail(plugin->editorOpenError());
        if(!detail.empty()){message+=' ';message+=localized(detail.c_str(),language);}
    }
    return message;
}

// Validate a requested output on private instances. Neither the live receiver
// nor the document crosses into this task. Release the remote client on
// the thread that created it.
std::optional<Channel> preparedClapOutput(Channel target,const std::filesystem::path &path,
        const std::filesystem::path &worker,double rate,std::uint32_t bridge,
        std::variant<std::uint32_t,MpeOutputConfig> choice,Language language){
    const auto create=[&](const std::string &state){
        return worker.empty()?makePlaybackPlugin(path,rate,target.preset,state,bridge):
                              makeRemotePlugin(worker,path,rate,target.preset,state,bridge);
    };
    if(auto *mpe=std::get_if<MpeOutputConfig>(&choice)){
        // An old binding may no longer be supported by the current ports.
        auto candidate=create(pluginStateWithoutMpeOutput(target.pluginState));
        if(!candidate->configureMpeOutput(*mpe))throw std::runtime_error("Plugin rejected MPE output configuration");
        target.autoPluginPitch=false;
        target.pluginState=capturePluginState(*candidate);
        return target;
    }
    const auto configuration=std::get<std::uint32_t>(choice);
    std::vector<PluginOutputBus> initialPorts;
    {
        auto original=create(target.pluginState);
        if(original->audioConfiguration()==configuration)return std::nullopt;
        const auto choices=original->audioConfigurations();
        if(std::none_of(choices.begin(),choices.end(),[&](const auto &option){return option.id==configuration;}))
            throw std::runtime_error(localized("The plugin audio layout is unavailable.",language));
        initialPorts=original->outputBusInfo();
        target.pluginState=pluginStateWithAudioConfiguration(capturePluginState(*original),configuration);
    }
    auto replacement=create(target.pluginState);
    if(replacement->audioConfiguration()!=configuration)
        throw std::runtime_error(localized("The plugin audio layout is unavailable.",language));
    if(!target.pluginOutputRoutes.empty()){
        if(target.pluginOutputIds.empty()){
            if(initialPorts.size()!=target.pluginOutputRoutes.size() ||
               std::any_of(initialPorts.begin(),initialPorts.end(),[](const auto &port){return !port.stableId;}))
                throw std::runtime_error(localized("Refresh plugin output routes before changing the audio layout.",language));
            for(const auto &port:initialPorts)target.pluginOutputIds.push_back(port.id);
        }
        const auto updatedPorts=replacement->outputBusInfo();
        const auto previousMain=std::find_if(initialPorts.begin(),initialPorts.end(),[](const auto &port){return port.main;});
        const auto updatedMain=std::find_if(updatedPorts.begin(),updatedPorts.end(),[](const auto &port){return port.main;});
        const auto mainRoute=[&]()->std::optional<int>{
            if(previousMain==initialPorts.end() || updatedMain==updatedPorts.end() ||
               std::find(target.pluginOutputIds.begin(),target.pluginOutputIds.end(),updatedMain->id)!=target.pluginOutputIds.end())
                return {};
            const auto saved=std::find(target.pluginOutputIds.begin(),target.pluginOutputIds.end(),previousMain->id);
            if(saved==target.pluginOutputIds.end())return {};
            return target.pluginOutputRoutes[std::size_t(saved-target.pluginOutputIds.begin())];
        }();
        target=reconcileOutputPorts(target,updatedPorts);
        if(mainRoute){
            const auto main=std::find(target.pluginOutputIds.begin(),target.pluginOutputIds.end(),updatedMain->id);
            target.pluginOutputRoutes[std::size_t(main-target.pluginOutputIds.begin())]=*mainRoute;
        }
    }
    target.pluginState=capturePluginState(*replacement);
    return target;
}
} // namespace

void AppShell::applyClapOutput(std::variant<std::uint32_t,MpeOutputConfig> choice){
    const auto *mpe=std::get_if<MpeOutputConfig>(&choice);
    if(mpe && !mpe->valid())throw std::invalid_argument("Invalid MPE output configuration");
    if(playing_ || paused_ || auditioning_ || pluginTake_ || recorder_ || midiTake_ ||
       exportFuture_.valid() || pendingProgramSelection_ || latencyProbe_ || playbackCompileTicket_ ||
       engine_.playbackUpdatePending())
        throw std::runtime_error(mpe?"Stop playback before changing MPE output.":
            L("Stop playback before changing the plugin audio layout."));
    const auto index=channelIndex_;
    const auto &channel=document_.channels.at(index);
    if(channel.kind!="clap")throw std::runtime_error(mpe?"MPE output configuration requires a CLAP instrument":
        "Audio layout selection requires a CLAP plugin");
    const auto start=[this,index,choice]{
        // Capture the plugin state first, after the graph has stopped.
        auto path=pathFromUtf8(document_.channels.at(index).asset);
        if(path.is_relative())path=base_/path;
        const auto worker=pluginWorkerExecutable();
        const auto rate=device_?device_->sampleRate():48000.;
        const auto bridge=device_?device_->pluginBridgeFrames():512u;
        auto prepare=[target=document_.channels[index],path,worker,rate,bridge,choice,language=language_]() mutable {
            return preparedClapOutput(std::move(target),path,worker,rate,bridge,choice,language);
        };
        const bool isMpe=std::holds_alternative<MpeOutputConfig>(choice);
#ifdef _WIN64
        auto pending=std::make_shared<AudioGraphEdit::ClapOutput>();
        pending->index=index;
        pending->mpe=isMpe;
        audioGraphEdit_->pollValidation=[this,pending]{return pollClapOutput(*pending);};
        pending->task=worker.empty()?replacementThreads_.forLoad(path).submit(std::move(prepare)):
                                     std::async(std::launch::async,std::move(prepare));
#else
        if(auto next=prepare()){
            if(!isMpe)if(auto *outgoing=engine_.instrument(index))outgoing->hideEditor();
            commitClapOutput(index,isMpe,std::move(*next));
        }
#endif
    };
#ifdef _WIN64
    if(!beginAudioGraphEdit(L(mpe?"MPE output":"Plugin audio layout"),channel.name,start))
        throw std::runtime_error("Plugin is in use");
#else
    stop();
    capturePluginStates();
    start();
#endif
}
void AppShell::commitClapOutput(std::size_t index,bool mpe,Channel next){
    auto &current=document_.channels.at(index);
    if(current.id!=next.id || current.kind!=next.kind || current.asset!=next.asset || current.preset!=next.preset)
        throw std::runtime_error(L("The sound has changed. Test it again before applying."));
    const auto before=document_;
    if(mpe){
        cancelAutoPitch(next.id);
        current.autoPluginPitch=next.autoPluginPitch;
    }else{
        current.pluginOutputIds=std::move(next.pluginOutputIds);
        current.pluginOutputRoutes=std::move(next.pluginOutputRoutes);
    }
    current.pluginState=std::move(next.pluginState);
    changed(before);
    preparedDocument_.reset();
    pluginStateUnsaved_=true;
    status_=mpe?"MPE output saved. Play to prepare the selected zone.":L("Plugin audio layout saved.");
    if(audioGraphEdit_)audioGraphEdit_->appliedStatus=status_;
}
bool AppShell::pollClapOutput(AudioGraphEdit::ClapOutput &change){
    using namespace std::chrono_literals;
    auto &edit=*audioGraphEdit_;
    if(change.task.valid()){
        if(change.task.wait_for(0ms)!=std::future_status::ready)return false;
        change.result=change.task.get();
        if(!change.mpe && change.result && !edit.closeRequested){
            auto *old=engine_.instrument(change.index);
#ifdef _WIN64
            if(auto *owner=dynamic_cast<DirectPluginOwner *>(old))
                change.closing=owner->hideForTransition(*old);
            else
#endif
            if(old && !hideStoppedRemoteEditor(*old))old->hideEditor();
        }
    }
    if(change.closing.valid()){
        if(change.closing.wait_for(0ms)!=std::future_status::ready)return false;
        change.closing.get();
    }
    if(change.result && !edit.closeRequested)commitClapOutput(change.index,change.mpe,std::move(*change.result));
    return true;
}
bool AppShell::canSelectPluginProgramDuringPlayback() const {
    return playing_ && preparedDocument_ && channelIndex_<document_.channels.size() &&
        !engine_.pluginInputPrimed(channelIndex_) &&
        engine_.sourceMatches(channelIndex_,document_.channels[channelIndex_]);
}
void AppShell::applyPluginProgram(unsigned midiChannel,unsigned program,std::optional<std::array<unsigned,2>> bank){
    if(midiChannel>15 || program>127)throw std::invalid_argument("Invalid plugin program request");
    if(bank && ((*bank)[0]>127 || (*bank)[1]>127))throw std::invalid_argument("Invalid plugin bank request");
    if(pendingProgramSelection_)throw std::runtime_error("Plugin program preparation already pending.");
    const bool inLoop=canSelectPluginProgramDuringPlayback();
    if((playing_ && !inLoop) || auditioning_ || pluginTake_ || recorder_ || midiTake_ || exportFuture_.valid() || latencyProbe_ || playbackCompileTicket_ || engine_.playbackUpdatePending())
        throw std::runtime_error("Stop playback and recording before selecting a plugin program.");
    const auto &selected=document_.channels.at(channelIndex_);
    if(!isPluginKind(selected.kind))throw std::runtime_error("Plugin program selection requires an audio plugin");
    if(!inLoop)capturePluginStates(); // Live preparation uses the committed preset without pausing the device.
    auto target=document_.channels[channelIndex_];
    auto path=pathFromUtf8(target.asset);if(path.is_relative())path=base_/path;
    auto pending=std::make_unique<PendingProgramSelection>();
    pending->source=target;pending->base=base_;pending->project=projectPath_;pending->isolated=isolatePlugins_;
    if(inLoop)pending->playbackGeneration=engine_.playbackGeneration();
    std::vector<PluginPresetControl> requests;
    if(bank){
        requests.emplace_back(MidiCCMessage{midiChannel,0,(*bank)[0]});
        requests.emplace_back(MidiCCMessage{midiChannel,32,(*bank)[1]});
    }
    requests.emplace_back(MidiProgramMessage{midiChannel,program});
    pending->job=std::make_unique<PluginPresetPreparationJob>(path,device_?device_->sampleRate():48000,target.preset,target.pluginState,
        std::span<const PluginPresetControl>(requests),1,pluginWorkerExecutable(),device_?device_->pluginBridgeFrames():512);
    pendingProgramSelection_=std::move(pending);
    status_="Preparing plugin program; original preset retained.";
}
void AppShell::pollPluginProgramSelection(){
    if(!pendingProgramSelection_)return;
    auto &pending=*pendingProgramSelection_;
    const bool inLoop=pending.playbackGeneration.has_value();
    const bool staleTransport=inLoop?(!canSelectPluginProgramDuringPlayback() ||
        *pending.playbackGeneration!=engine_.playbackGeneration() || playbackCompileTicket_ || engine_.playbackUpdatePending()):playing_;
    const bool stale=staleTransport || auditioning_ || recorder_ || midiTake_ || pluginTake_ || exportFuture_.valid() ||
        base_!=pending.base || projectPath_!=pending.project || isolatePlugins_!=pending.isolated ||
        channelIndex_>=document_.channels.size() || document_.channels[channelIndex_]!=pending.source;
    if(stale){pending.cancelling=true;pending.job->cancel();}
    pending.job->pump();const auto state=pending.job->status();
    if(state.phase==PluginPresetPreparationJob::Phase::Cancelled || state.phase==PluginPresetPreparationJob::Phase::Failed){
        status_=state.phase==PluginPresetPreparationJob::Phase::Failed?state.error:"Plugin program preparation cancelled; original preset retained.";
        pendingProgramSelection_.reset();return;
    }
    if(state.phase!=PluginPresetPreparationJob::Phase::Ready || pending.cancelling)return;
    try {
    if(!inLoop)capturePluginStates(); // Detect editor changes while the private job prepared.
    if(document_.channels[channelIndex_]!=pending.source){pending.cancelling=true;pending.job->cancel();return;}
    auto result=pending.job->take(1);if(!result)return;
    const auto prepared=std::move(*result);auto target=document_.channels[channelIndex_];
    const bool preparedTimeline=inLoop && engine_.hasPreparedProgramSource(channelIndex_);
    if(target.kind=="clap" && target.pluginOutputIds.empty() && !target.pluginOutputRoutes.empty() &&
       !std::equal(prepared.initialOutputs.begin(),prepared.initialOutputs.end(),
                   prepared.outputs.begin(),prepared.outputs.end(),
                   [](const auto &a,const auto &b){return a.id==b.id;})){
        if(prepared.initialOutputs.size()!=target.pluginOutputRoutes.size())
            throw std::runtime_error("Program output layout changed; disable separate outputs before selecting this program.");
        for(const auto &port:prepared.initialOutputs){
            if(!port.stableId || port.id==UINT32_MAX ||
               std::find(target.pluginOutputIds.begin(),target.pluginOutputIds.end(),port.id)!=target.pluginOutputIds.end())
                throw std::runtime_error("Program output layout changed; disable separate outputs before selecting this program.");
            target.pluginOutputIds.push_back(port.id);
        }
    }
    if(!target.pluginOutputIds.empty())target=reconcileOutputPorts(target,prepared.outputs);
    else if(!target.vst3OutputIdentities.empty()){
        (void)resolveVst3OutputRoutes(target,prepared.outputs);
    }
    else if(target.kind=="vst3" && !target.pluginOutputRoutes.empty()){
        auto routes=reconcileVst3OrdinalOutputs(target.pluginOutputRoutes,prepared.initialOutputs,prepared.outputs);
        if(preparedTimeline && routes!=target.pluginOutputRoutes)
            throw std::runtime_error("Program output layout changed; stop playback before selecting this program.");
        target.pluginOutputRoutes=std::move(routes);
    }
    else if(!target.pluginOutputRoutes.empty() && target.pluginOutputRoutes.size()!=prepared.outputs.size())
        throw std::runtime_error("Program output layout changed; disable separate outputs before selecting this program.");
    target.pluginState=prepared.state;
    if(inLoop){
        const auto context=engine_.playbackCompileContext();
        if(prepared.latency>context.sourceLatencyBudget)
            throw std::runtime_error("Replacement source exceeds the current latency budget; stop and play to rebuild");
        if(preparedTimeline){
            const auto *origin=engine_.instrument(channelIndex_);
            const auto samePorts=[](const auto &before,const auto &after){
                return std::equal(before.begin(),before.end(),after.begin(),after.end(),[](const auto &a,const auto &b){
                    return a.id==b.id && a.channels==b.channels && a.main==b.main && a.stableId==b.stableId;
                });
            };
            if(!origin || prepared.latency!=origin->latencyFrames() ||
               !samePorts(origin->outputBusInfo(),prepared.outputs) ||
               !samePorts(origin->inputBusInfo(),prepared.inputs))
                throw std::runtime_error("Program layout or latency changed; stop playback before selecting this program.");
        }
        auto draft=document_;
        draft.channels[channelIndex_]=target;
        if(!compatiblePlaybackUpdate(*preparedDocument_,draft,true))
            throw std::runtime_error("Program output layout changed; stop playback before selecting this program.");
    }
    const auto before=document_;
    pendingProgramSelection_.reset();
    if(!inLoop){
        stop();
        // This instance retains the previous program until the next preview
        // or Play prepares the replacement. Keep its editor out of the way.
        if(auto *outgoing=engine_.instrument(channelIndex_))outgoing->hideEditor();
    }
    document_.channels[channelIndex_]=std::move(target);changed(before);
    if(!inLoop)preparedDocument_.reset();
    pluginPitchEdited(channelIndex_);
    pluginStateUnsaved_=true;
    status_="Plugin program selected; complete preset state is stored in the project.";
    }catch(const std::exception &error){status_=error.what();if(pendingProgramSelection_){
        if(pendingProgramSelection_->job->status().phase==PluginPresetPreparationJob::Phase::Consumed)pendingProgramSelection_.reset();
        else{pendingProgramSelection_->job->cancel();pendingProgramSelection_->cancelling=true;}
    }}
}
bool AppShell::factoryPluginMenu(bool enabled, std::optional<std::size_t> bus, std::string_view replacement) {
    const bool canReplace=!bus && !replacement.empty();
    std::vector<const FactoryPlugin *> available;
    for(const auto &preset:factoryPlugins) {
        if(factoryPluginPlatform.empty() || preset.effect!=bus.has_value())continue;
        std::error_code error;
        if(std::filesystem::exists(base_/factoryPluginDirectory/preset.file,error))
            available.push_back(&preset);
    }
    if(available.empty() && !canReplace)return false;
    const bool practice=guide_.open && guide_.lesson=="add" && !guide_.observed &&
        !bus && replacement.empty() && enabled;
    if(practice && !g().isPopupOpen(L("Preset plugins")))
        guideMenuChoice("Point to Preset plugins. A second menu opens beside it.");
    if(!bus && !g().beginMenu(L(replacement.empty()?"Preset plugins":"Replace with preset plugin"),enabled,235))return false;
    const bool raster=canReplace && g().menuItem("RasterTone",{},false,enabled,gui::Icon::Synth);
    for(const auto *preset:available) {
        if(practice && preset==available.front())guideMenuChoice("Click the highlighted instrument. Wait for its name to appear in the rack.",true);
        if(g().menuItem(preset->name,{},false,enabled,gui::Icon::Plugin)) {
            try {
                queuePluginImport({base_/factoryPluginDirectory/preset->file,
                    bus?PluginDestination::Effect:(replacement.empty()?PluginDestination::Instrument:PluginDestination::Replacement),
                    std::string(replacement),bus.value_or(0)});
            } catch(const std::exception &e) {status_=e.what();}
        }
    }
    if(bus)g().menuSeparator();
    else g().endMenu();
    return raster;
}

void AppShell::lastTweakedEffectMenu(bool direct) {
    const auto effect=lastEffectTweak_?effectLocation(document_,lastEffectTweak_->id):std::nullopt;
    auto *plugin=effect?matchingEffectPlugin(effect->bus,effect->slot):nullptr;
    const bool editable=plugin && !recordingOwnsTimeline() && !exportFuture_.valid() &&
        plugin->supportsParameterAutomation(lastEffectTweak_->parameter);
    if(!direct) {
        if(!g().beginMenu(L("Last tweaked"),editable,260))return;
        if(!editable) {
            g().menuItem(L("Create automation clip"),{},false,false,gui::Icon::Automation);
            g().endMenu();
            return;
        }
    }
    const auto parameterName=[&]() -> std::optional<std::string> {
        const auto &tweak=*lastEffectTweak_;
        const auto parameters=plugin->parameterSnapshot();
        const auto found=std::ranges::find(parameters,tweak.parameter,&PluginParameter::id);
        if(found==parameters.end() || found->readOnly)return std::nullopt;
        return found->name;
    };
    try {
        if(direct) {
            if(g().menuItem(L("Automation from last tweaked parameter"),{},false,editable,gui::Icon::Automation)) {
                const auto tweak=*lastEffectTweak_;
                if(const auto name=parameterName())selectEffectAutomation(tweak.id,tweak.parameter,tweak.value,*name);
            }
        } else {
            const auto tweak=*lastEffectTweak_;
            const auto name=parameterName();
            const auto &slot=document_.mixer[effect->bus].effects[effect->slot];
            const auto title=pathToUtf8(pathFromUtf8(slot.asset).stem());
            g().menuLabel(!name || name->empty()?title:title+" / "+*name);
            if(g().menuItem(L("Create automation clip"),{},false,name.has_value(),gui::Icon::Automation) && name)
                selectEffectAutomation(tweak.id,tweak.parameter,tweak.value,*name);
        }
    } catch(const std::exception &e) {status_=L(e.what());}
    if(!direct)g().endMenu();
}

void AppShell::queuePluginImport(PluginImport request) {
    if (recordingOwnsTimeline() || recordingOpen_ || exportFuture_.valid())
        throw std::runtime_error(L("Finish recording or export before loading a plugin."));
    request.path = std::filesystem::absolute(request.path).lexically_normal();
    pluginImports_.push_back(std::move(request));
    status_ = L("Loading plugin...");
    if (g_) g().requestRedraw();
}

void AppShell::cancelPluginImports() {
    if(effectImport_)effectImport_->cancel->store(true);
    if (pluginImportTask_.valid()) {
        pluginImportCancel_->store(true);
        pluginImports_.erase(std::next(pluginImports_.begin()), pluginImports_.end());
    } else pluginImports_.clear();
}

std::string AppShell::insertScannedPlugin(const PluginImport &request,std::string initialEffectState) {
    auto asset = pathToUtf8(request.path);
    makeBundledAssetRelative(asset,base_);
    const std::string kind(pluginFileKind(request.path));
    if(kind.empty())throw std::invalid_argument("Unsupported plugin file format");
    const auto name = pathToUtf8(request.path.stem());
    // Appending leaves the current receiver in the graph. Closing a visible
    // legacy editor here also waits for its pending DSP blocks to drain.
    const auto stopForAppend=[&]{
        if(audioGraphEdit_)return;
        // Only inspect control-side state here. The engine validates the
        // actual receiver pointers after both callbacks have stopped.
        const bool retain=isolatePlugins_ && device_ && !patternSourceMask_ &&
            engine_.playbackTimingMatches(device_->sampleRate(),device_->pluginBridgeFrames()) &&
            std::ranges::none_of(document_.channels,[&](const Channel &channel){
                return isPluginKind(channel.kind) && hasPluginInputHistory(channel);
            });
        if(retain)stop(nullptr,StopReason::PlaybackTransition);
        else stop();
    };
    if (request.destination == PluginDestination::Effect) {
        if (request.bus >= document_.mixer.size()) return {};
        if (document_.mixer[request.bus].effects.size() >= 8)
            throw std::runtime_error("Eight effect slots maximum");
        stopForAppend();
        auto before = document_;
        auto id = newId();
        document_.mixer[request.bus].effects.push_back({id, asset, std::move(initialEffectState), 0, true});
        changed(before);
        return id;
    }
    if (request.destination == PluginDestination::Instrument) {
        if (document_.channels.size() >= 32) throw std::runtime_error("32 instrument channel limit");
        Channel channel;
        channel.id = newId();
        channel.name = uniqueInstrumentName(document_.channels, name);
        channel.autoPluginPitch=autoPluginPitch_;
        channel.asset = asset;
        channel.kind = kind;
        channel.mixer = std::min(int(document_.channels.size() + 1), int(document_.mixer.size() - 1));
        stopForAppend();
        const auto before = document_;
        document_.channels.push_back(std::move(channel));
        channelIndex_ = document_.channels.size() - 1;
        const auto id = document_.channels.back().id;
        changed(before);
        return id;
    }
    auto channel = std::ranges::find(document_.channels, request.channelId, &Channel::id);
    if (channel == document_.channels.end()) return {};
    const auto before = document_;
    if (channel->kind != kind || channel->asset != asset) {
        channel->pluginOutputIds.clear();
        channel->vst3OutputIdentities.clear();
        channel->pluginOutputRoutes.clear();
    }
    channel->kind = kind;
    channel->asset = asset;
    channel->recordedTakes.reset();
    channel->sf2Tone = {};
    channel->preset = channel->bank = 0;
    channel->pluginState.clear();
    channel->autoPluginPitch=autoPluginPitch_;
    channel->name = name;
    changed(before);
    return request.channelId;
}

void AppShell::discardEffectImport() {
    if(!effectImport_)return;
    // Release the future through the normal warmup poll. Dropping a running
    // std::async here would block the window on a failed/cancelled insertion.
    effectImport_->cancel->store(true);
    patternWarmups_.push_front({{},effectImport_->cancel,std::move(effectImport_->task)});
    effectImport_.reset();
}

void AppShell::commitPluginImport(const PluginImport &request,InitialGraphPlugin &initial) {
    std::string effectState;
    if(request.destination==PluginDestination::Effect && initial.inputOrigin)
        effectState=std::move(*initial.inputOrigin);
    auto id = insertScannedPlugin(request,std::move(effectState));
    if (!id.empty()) {
        if(request.destination!=PluginDestination::Effect)
            trackPluginPitch(id,initial.inputOrigin ? &*initial.inputOrigin : nullptr);
        const bool practice=guide_.open && guide_.lesson=="add" && !guide_.observed &&
            request.destination==PluginDestination::Instrument;
        if(practice)guide_.observed=true;
        // Keep the guided rack exercise visible. The native editor is
        // still available from the new channel after insertion.
        if(!practice || request.path.parent_path()!=base_/factoryPluginDirectory)
            pendingPluginEditorId_ = id;
        initial.id = std::move(id);
        if (device_ && !playing_ && (addedAudioPending_ || request.destination == PluginDestination::Replacement)) {
            addedAudioPending_ = true;
            if(effectImport_)effectImport_->id=initial.id;
            addedAudioPlugin_ = std::move(initial);
        }
        else pollPluginEditor(std::move(initial));
    }
}

void AppShell::pollPluginImports() {
    if(effectImport_ && !pluginImportTask_.valid() && !addedAudioPending_ && !projectAudioLoad_)
        discardEffectImport();
    if (pluginImports_.empty() || !g_ || (!audioGraphEdit_ && g().modalOpen()) || fileRequest_ ||
        pendingProjectAction_ != ProjectAction::None || closeApproved_) return;
    auto &request = pluginImports_.front();
    const double rate = device_ ? device_->sampleRate() : 48000.;
    // A live replacement uses the existing staged playback handoff.
    const bool allowPreload = !(playing_ && request.destination == PluginDestination::Replacement);
    const bool preload = isolatePlugins_ && allowPreload;
    if (!pluginImportTask_.valid()) {
        if (recordingOwnsTimeline() || recordingOpen_ || latencyProbe_ || exportFuture_.valid() || effectImport_) return;
        if(device_ && !audioGraphEdit_ && request.destination!=PluginDestination::Replacement){
            beginAudioGraphEdit(L(request.destination==PluginDestination::Effect?"Adding mixer effect...":"Adding instrument..."),
                                pathToUtf8(request.path.stem()));
            return;
        }
        try {
            pluginImportIsolated_ = isolatePlugins_;
            pluginImportRate_ = rate;
            pluginImportCancel_ = std::make_shared<std::atomic<bool>>(false);
            pluginImportTask_ = std::async(std::launch::async,
                [path=request.path, cache=storageDirectory(StorageLocation::PluginCache), worker=pluginWorkerExecutable(),
                 allowPreload, rate, cancel=pluginImportCancel_,
                 owner=request.destination==PluginDestination::Effect?0:playbackEditorOwner()]
                () -> std::unique_ptr<PreparedProjectPlugin> {
                    auto host=worker;
#ifdef _WIN32
                    if(host.empty() && allowPreload && pluginFileKind(path)=="vst2"){
                        const auto executable=currentExecutable();
                        if(pluginWorkerExecutableFor(executable,path)!=executable)host=executable;
                    }
#endif
                    if (!allowPreload || host.empty()) { scanPluginIsolated(path, cache, cancel.get()); return {}; }
                    auto plugin = std::make_unique<PreparedProjectPlugin>();
                    plugin->path=path;
                    // Capture the actual default while the worker is already
                    // stopped. A first PAT start must not query an opening UI.
                    plugin->load(host,rate,*cancel,true,false,owner);
                    return plugin;
                });
            if(preload && device_ && request.destination==PluginDestination::Effect){
                // Start the independent pattern effect alongside the primary
                // isolated load. Only the primary controls insertion success.
                try{
                    const auto worker=pluginWorkerExecutable();
                    auto task=std::async(std::launch::async,[path=request.path,worker,rate,cancel=pluginImportCancel_]{
                        std::vector<PreparedProjectPlugin> slots;
                        auto &slot=slots.emplace_back();
                        slot.path=path;
                        slot.load(worker,rate,*cancel,true,false);
                        return slots;
                    });
                    effectImport_.emplace(EffectImport{{},worker,rate,pluginImportCancel_,std::move(task)});
                }catch(const std::exception &){/* The normal PAT warmup can still prepare it. */}
            }
        } catch (const std::exception &error) {
            pluginImports_.pop_front();
            status_ = error.what();
        }
        return;
    }
    if (pluginImportTask_.wait_for(std::chrono::seconds(0)) != std::future_status::ready) return;
    if (!pluginImportCancel_->load() && (recordingOwnsTimeline() || takeRestorePending() || exportFuture_.valid())) return;
    InitialGraphPlugin initial;
    try {
        auto standby = pluginImportTask_.get();
        const bool cancelled=pluginImportCancel_->load();
        const bool changedHost=pluginImportIsolated_!=isolatePlugins_ || (standby && rate!=pluginImportRate_);
        // A live replacement can start playing before its preload completes.
        // Only the unadopted instance belongs to this import.
        if(standby && (cancelled || changedHost || !allowPreload)){
            PluginWorkerAudioClient::GraphExitScope deferWorkerExits;
            nativeSourceStaging_.retire(std::move(standby->native));
            standby.reset(); // Also release any unbound worker in this scope.
        }
        if (!cancelled) {
            // Device or hosting preferences changed while the file was opening.
            if (changedHost) return;
            if (standby && allowPreload) {
                const auto bridge = device_ ? device_->pluginBridgeFrames() : 512u;
                initial = standby->takePlayback(pluginWorkerExecutable(true),rate,bridge);
            }else if(device_ && !isolatePlugins_ && allowPreload){
                // A scan can succeed even if the native instance fails to
                // activate. Keep the previous graph intact until it is ready.
#ifdef _WIN64
                // Keep instrument control calls independent, as on project open.
                // A seek reads fresh per-instrument values and must not queue
                // behind a different plug-in's window or effect preparation.
                const bool insertEffect=audioGraphEdit_ && request.destination==PluginDestination::Effect;
                auto &owner=replacementThreads_.forLoad(request.path,insertEffect?&directPlugins_:nullptr);
                pluginImportTask_=owner.submit([path=request.path,rate,capture=request.destination!=PluginDestination::Effect,
                        bridge=device_->pluginBridgeFrames(),cancel=pluginImportCancel_]{
                    auto plugin=std::make_unique<PreparedProjectPlugin>();
                    plugin->path=path;
                    if(!cancel->load())plugin->loadNative(rate,bridge,capture,cancel.get());
                    return plugin;
                });
                return;
#else
                initial.source=makePlaybackPlugin(request.path,rate,0,{},device_->pluginBridgeFrames());
#endif
            }
            // An automated insert cannot be transferred unchanged. Capture
            // the old graph before committing the edit to Undo or recovery.
            // A live replacement still uses the normal playback handoff.
            // An independent PAT patch invalidates preparedDocument_, but
            // unrelated SONG receivers may still own unsaved editor changes.
            const bool detachedPattern=audioGraphEdit_ && audioGraphEdit_->pattern && !preparedDocument_;
            if(!playing_ && (detachedPattern || (!isolatePlugins_ && initial.source && preparedDocument_ &&
               (request.destination==PluginDestination::Replacement || !canTransferPluginSources())))){
                if(!audioGraphEdit_ && !beginAudioGraphEdit(L("Loading plugin..."),pathToUtf8(request.path.stem())))
                    throw std::runtime_error("Finish recording or export before loading a plugin.");
                audioGraphEdit_->incoming.emplace(AudioGraphEdit::Import{request,std::move(initial)});
            }else commitPluginImport(request,initial);
        }
    } catch (const std::exception &error) {
        if (!pluginImportCancel_->load()) status_ = pathToUtf8(request.path.filename()) + " — " + L(error.what());
    }
    // The destination can disappear or reject insertion after a successful load.
    if(initial.source)nativeSourceStaging_.retire(std::move(initial.source));
    pluginImports_.pop_front();
}

IInstrument *AppShell::patternPluginEditor(const std::string &id) {
    if(!rollPreview_ || !auditionGraph_ || !auditionGraph_->range ||
       auditionGraph_->generation!=auditionEngine_.playbackGeneration())return nullptr;
    const auto &channels=auditionGraph_->score->channels;
    const auto source=std::ranges::find(channels,id,&Channel::id);
    return source==channels.end()?nullptr:auditionEngine_.instrument(std::size_t(source-channels.begin()));
}

bool AppShell::canSharePatternSource(std::size_t i,const Channel &source) {
    return i<32 && preparedDocument_ && !inputSession_ && !midiMonitoring() && !pluginFailure_ &&
        (!device_ || !device_->running()) && (!auditionDevice_ || !auditionDevice_->running()) &&
        engine_.sourceMatches(i,source) && !hasPluginInputHistory(source) &&
        engine_.canExchangeStoppedSource(auditionEngine_,i);
}

void AppShell::adoptPatternPluginEditors(bool keepEditor) {
    // An editor opened for the first time in PAT can itself be the only
    // receiver with the live preset, even if the first stop is for a save.
    for(auto it=patternPluginEditors_.begin();it!=patternPluginEditors_.end();){
        const auto &[id,editor]=*it;
        if(patternPluginEditor(id)!=editor){it=patternPluginEditors_.erase(it);continue;}
        const auto track=std::ranges::find(document_.channels,id,&Channel::id);
        const auto i=std::size_t(track-document_.channels.begin());
        if(track!=document_.channels.end() && !usingProjectSource(i) &&
           !pendingPatternSync_.contains(engine_.instrument(i)) && auditionEngine_.sourceMatches(i,*track) &&
           canSharePatternSource(i,*track)){
            if(!keepEditor && !hideStoppedRemoteEditor(*editor))editor->hideEditor();
            pendingPatternSync_.insert(editor);
            patternSourceMask_|=std::uint32_t(1)<<i;
            pluginStateUnsaved_=true;
            it=patternPluginEditors_.erase(it);
        }else ++it;
    }
}

void AppShell::closePatternPluginEditors(bool commit,bool keepEditor) {
    if(patternPluginEditors_.empty())return;
    if(commit)adoptPatternPluginEditors(keepEditor);
    for(const auto &[id,editor]:patternPluginEditors_)
        if(patternPluginEditor(id)==editor && !hideStoppedRemoteEditor(*editor))editor->hideEditor();
}

void AppShell::returnPatternSources() noexcept {
    engine_.exchangeStoppedSources(auditionEngine_,std::exchange(patternSourceMask_,0u));
}

// With both devices stopped, snapshot only edits that PAT cannot play with
// the same receiver (different layout, program, automation, insert or direct host).
bool AppShell::syncPatternPluginStates(Document &preview, std::uint32_t shared,bool continuing) {
    bool updated=false;
    PatternPluginSync next;
    if(preparedDocument_ && !pendingPatternSync_.empty()){
        const auto needsSnapshot=[&](IInstrument *plugin){
            // Capture once more after close, even without a parameter event.
            if(!plugin->editorVisible())return true;
            next.watched.insert(plugin);
            // A DLL may serialize different bytes on every save. Do not
            // invalidate its just-loaded copy merely because the UI stayed open.
            return !continuing || pendingPatternSync_.dirty.contains(plugin);
        };
        Document edited;
        edited.channels.clear();
        edited.mixer.clear();
        edited.mixer.resize(document_.mixer.size());
        bool changed=false;
        for(std::size_t i=0;i<document_.channels.size();++i){
            const auto &source=document_.channels[i];
            auto *plugin=engine_.instrument(i);
            if(!isPluginKind(source.kind) || !plugin || !pendingPatternSync_.contains(plugin) ||
               !engine_.sourceMatches(i,source))continue;
            if(shared & (std::uint32_t(1)<<i)){
                next.insert(plugin);
                continue;
            }
            if(!needsSnapshot(plugin))continue;
            edited.channels.push_back(source);
            changed=true;
        }
        for(std::size_t bus=0;bus<document_.mixer.size() && bus<preparedDocument_->mixer.size();++bus){
            const auto &slots=document_.mixer[bus].effects;
            const auto &before=preparedDocument_->mixer[bus].effects;
            for(std::size_t slot=0;slot<slots.size() && slot<before.size();++slot){
                auto *plugin=engine_.effect(bus,slot);
                if(!plugin || !pendingPatternSync_.contains(plugin) || slots[slot]!=before[slot] ||
                   !needsSnapshot(plugin))continue;
                edited.mixer[bus].effects.push_back(slots[slot]);
                changed=true;
            }
        }
        if(changed){
            // Reuse the save path's pending parameter and MIDI handling. Do not
            // serialize unrelated plugins or mark uncompiled score edits as ready.
            auto baseline=std::make_shared<Document>(*preparedDocument_);
            engine_.captureStates(edited,false,nullptr,true);
            for(const auto &source:edited.channels){
                auto current=std::ranges::find(document_.channels,source.id,&Channel::id);
                auto origin=std::ranges::find(baseline->channels,source.id,&Channel::id);
                if(current==document_.channels.end() || origin==baseline->channels.end() ||
                   current->pluginState==source.pluginState)continue;
                midiInputHistory_.eraseTrack(source.id);
                current->pluginState=origin->pluginState=source.pluginState;
                updated=pluginStateUnsaved_=true;
            }
            for(std::size_t bus=0;bus<edited.mixer.size();++bus){
                for(const auto &fx:edited.mixer[bus].effects){
                    auto &slots=document_.mixer[bus].effects;
                    auto current=std::ranges::find(slots,fx.id,&PluginSlot::id);
                    if(current==slots.end() || current->state==fx.state)continue;
                    baseline->mixer[bus].effects[current-slots.begin()].state=current->state=fx.state;
                    updated=pluginStateUnsaved_=true;
                }
            }
            preparedDocument_=std::move(baseline);
            // A transport snapshot is not a score edit. The end-of-frame
            // detector must not stop the PAT it has just started.
            editCommitted_=true;
        }
    }
    pendingPatternSync_=std::move(next);
    if(updated)updatePatternPluginSnapshot(preview);
    return updated;
}
void AppShell::updatePatternPluginSnapshot(Document &preview) const {
    // The roll range/tempo preview was constructed before stop(), which can
    // also commit a native edit. Keep the preview's isolated score and pedals.
    for(auto &source:preview.channels){
        if(!isPluginKind(source.kind))continue;
        const auto current=std::ranges::find(document_.channels,source.id,&Channel::id);
        if(current!=document_.channels.end() && current->kind==source.kind &&
           current->asset==source.asset && current->preset==source.preset)
            source.pluginState=current->pluginState;
    }
    for(auto &bus:preview.mixer)for(auto &slot:bus.effects){
        if(const auto ref=effectLocation(document_,slot.id)){
            const auto &current=document_.mixer[ref->bus].effects[ref->slot];
            if(current.asset==slot.asset && current.index==slot.index)slot.state=current.state;
        }
    }
}

void AppShell::capturePatternPluginEditors(bool *capturedDirty,StoppedGraphCapture *staged) {
    if(patternPluginEditors_.empty() || !auditionGraph_)return;
    // Some native editors update DSP immediately without a host edit/dirty
    // notification. Save the actual PAT receiver whenever its editor was used.
    auto before=auditionGraph_->score;
    auto next=std::make_shared<Document>(*before);
    std::vector<std::pair<Channel *,std::string>> states;
    for(const auto &[id,editor]:patternPluginEditors_){
        if(patternPluginEditor(id)!=editor)continue;
        auto original=std::ranges::find(next->channels,id,&Channel::id);
        auto project=std::ranges::find(document_.channels,id,&Channel::id);
        if(original==next->channels.end() || project==document_.channels.end() ||
           !sameInstrumentSource(*original,*project))continue;
        PluginEditEvent event;
        while(editor->popPluginEdit(event)){}
        auto state=staged?staged->take(*editor):captureSuspendedProjectPluginState(*editor,capturedDirty);
        if(state!=project->pluginState) {
            original->pluginState=state;
            states.emplace_back(&*project,std::move(state));
        }
    }
    if(auditionEngine_.observePluginRestartRequests())
        throw std::runtime_error("Plugin ports or latency are being rebuilt. Retry saving after the restart.");
    if(states.empty())return;
    for(auto &[channel,state]:states){
        midiInputHistory_.eraseTrack(channel->id);
        channel->pluginState=std::move(state);
    }
    auditionGraph_->score=std::move(next);
    preparedDocument_.reset();
    setPreparedRollPlugins();
    pluginStateUnsaved_=true;
    editCommitted_=true;
}

void AppShell::pollOpeningPluginEditors() {
    if(openingPluginEditors_.empty())return;
    for (auto it = openingPluginEditors_.begin(); it != openingPluginEditors_.end();) {
        const auto &id = it->first;
        const auto channel = std::ranges::find(document_.channels, id, &Channel::id);
        const auto index=std::size_t(channel-document_.channels.begin());
        IInstrument *current = nullptr;
        if (channel != document_.channels.end()) current = engine_.instrument(index);
        else if (const auto effect = effectLocation(document_, id)) current = engine_.effect(effect->bus, effect->slot);
        const bool projectOwner=current==it->second || (channel!=document_.channels.end() && usingProjectSource(index));
        if(current!=it->second && patternPluginEditor(id)==it->second)current=it->second;
        // A track deletion or graph replacement may have retired the receiver while its editor was opening.
        if (current && current == it->second) {
            const auto reply = current->pollEditorOpen();
            if (reply == PluginEditorOpenResult::Pending) { ++it; continue; }
            // A pending open can outlive the first PAT snapshot.
            if(projectOwner && reply==PluginEditorOpenResult::Opened)
                pendingPatternSync_.insert(current);
            if(channel!=document_.channels.end() && reply==PluginEditorOpenResult::Opened)
                pluginPitchEdited(index,true);
            if (reply == PluginEditorOpenResult::Failed) {
                status_ = editorOpenFailure(current, language_);
                if (channel != document_.channels.end() && pluginEditorIssueChannel_ == id) pluginEditorIssue_ = status_;
            }
        }
        it = openingPluginEditors_.erase(it);
        if (g_) g().requestRedraw();
    }
    // Legacy editors open with idle playback quiesced. A
    // transport change while opening must never restart a stopped preview.
    if(openingPluginEditors_.empty() && enginePreviewing_ && !playing_ && !auditioning_ &&
       device_ && !device_->running()){
        try{device_->start();}
        catch(const std::exception &error){enginePreviewing_=false;status_=error.what();}
    }
}

struct AppShell::PluginPitchSession {
    bool open=false, more=false, rechecking=false, applied=false, measuringKeys=false;
    std::filesystem::path keyWorker;
    int detailGroup=0;
    double reference=0;
    std::string channelId, name, error, preset;
    std::optional<Channel> soundFont,pluginSnapshot;
    pitchTest::Calibration calibration;
    std::string applyError;
    std::unique_ptr<IInstrument> direct,hostCheck;
    bool requestedHost=false;
    std::size_t total=0;
    pitchTest::Progress progress;
    std::future<pitchTest::Test> work;
    std::optional<pitchTest::Test> report;

    ~PluginPitchSession() {
        progress.cancel.store(true);
        if (work.valid()) work.wait();
    }
};

void AppShell::pollPluginEditor(InitialGraphPlugin initial) {
    if (pendingPluginEditorId_.empty() || addedAudioPending_ || projectAudioLoad_ ||
        !g_ || g().modalOpen() || fileRequest_) return;
    if (pluginPitchSession_ && pluginPitchSession_->rechecking &&
        pluginPitchSession_->pluginSnapshot->id==pendingPluginEditorId_) cancelRunningPitchTest();
    const auto id = std::exchange(pendingPluginEditorId_, {});
    const auto channel = std::ranges::find(document_.channels, id, &Channel::id);
    const auto effect = effectLocation(document_, id);
    if (channel == document_.channels.end() && !effect) return;
    const bool isInstrument = channel != document_.channels.end();
    const auto index = std::size_t(channel - document_.channels.begin());
    if (isInstrument && !isPluginKind(channel->kind)) return;
    if (isInstrument) {
        pluginEditorIssueChannel_ = id;
        pluginEditorIssue_.clear();
    }
    try {
        if (isInstrument && playing_ && !engine_.sourceMatches(index, *channel)) {
            if (playbackCompileTicket_ || engine_.playbackUpdatePending()) {
                pendingPluginEditorId_ = id;
                return;
            }
            throw std::runtime_error(L("Stop playback before opening the replacement plugin."));
        }
        const bool legacyVst2 = isInstrument ? channel->kind=="vst2" :
            pluginFileKind(pathFromUtf8(document_.mixer[effect->bus].effects[effect->slot].asset))=="vst2";
        // Do not start idle audio before opening a legacy editor. Live
        // playback keeps its existing device while the editor opens.
        const bool quiesceEditor = legacyVst2 && !playing_ && !auditioning_ && !inputRunning_;
        auto *patternEditor=isInstrument && auditioning_?patternPluginEditor(id):nullptr;
        if(patternEditor){
            if(!usingProjectSource(index))patternPluginEditors_[id]=patternEditor;
        }else if(isInstrument && midiMonitoring() && auditioning_ && !rollPreview_ &&
                 !playing_ && !paused_ && !enginePreviewing_ && auditionChannel_==id){
            // Move the idle MIDI route to the editor's real instrument. The
            // separate keyboard audition graph cannot hear native GUI notes.
            ensurePluginPreview(std::move(initial),!quiesceEditor);
        }else if((paused_ || (rollPreview_ && !auditioning_)) && preparedDocument_ && !initial.source){
            // The edit just restored a paused transport. Starting the editor's
            // idle preview here would throw away that exact resume position.
        }else if(auditioning_ && !playing_ && !enginePreviewing_){
            // PAT and roll audition use a separate graph. Preparing the
            // project editor must not stop that graph's audio device.
            const auto rate=device_?device_->sampleRate():48000.;
            const auto bridge=device_?device_->pluginBridgeFrames():512u;
            if(initial.source)prepareMainAudio(rate,bridge,std::move(initial));
            else prepareStoppedMainAudio(rate,bridge);
        }else ensurePluginPreview(std::move(initial),!quiesceEditor);
        auto *plugin = patternEditor?patternEditor:
            isInstrument ? engine_.instrument(index) : engine_.effect(effect->bus, effect->slot);
        // A sibling may be loading or in a modal loop on the same SDK
        // thread. Let the preset menu retry the caption without delaying open.
        if (plugin) DirectEditorFrame{}.poll([&]{
            const auto kind = isInstrument ? PresetTarget::Kind::Channel : PresetTarget::Kind::PluginEffect;
            plugin->setEditorAppearance(nativeEditorAppearance({kind, id}));
        });
        // A previous keyboard preview may have left this receiver running.
        // Quiesce it here but let the SDK thread open the legacy view.
#ifdef _WIN64
        const bool stopForEditor=plugin && quiesceEditor && device_ && device_->running() && directPluginOwner(*plugin);
#else
        constexpr bool stopForEditor=false;
#endif
        if(stopForEditor && !device_->stop())
            throw std::runtime_error("Audio stop failed; check device connection.");
        const auto reply = plugin ? plugin->requestEditorOpen() : PluginEditorOpenResult::Failed;
        // A rejected submission has no pending reply to resume the preview.
        if(stopForEditor && reply!=PluginEditorOpenResult::Pending && enginePreviewing_)device_->start();
        if (reply == PluginEditorOpenResult::Pending) openingPluginEditors_[id] = plugin;
        else if (reply == PluginEditorOpenResult::Failed ||
                 (reply == PluginEditorOpenResult::Unsupported &&
                  !(patternEditor?plugin->showEditor():openPluginEditor(plugin,quiesceEditor))))
            throw std::runtime_error(editorOpenFailure(plugin, language_));
        // A native preset/wavetable edit need not produce parameter events.
        // Effects still opening have no new edits to read. Leave any older
        // dirty token intact and watch the new editor once it acknowledges.
        if (!patternEditor && (isInstrument || reply!=PluginEditorOpenResult::Pending))
            pendingPatternSync_.insert(plugin);
        if(isInstrument && reply!=PluginEditorOpenResult::Pending)pluginPitchEdited(index,true);
    } catch (const std::exception &e) {
        if(enginePreviewing_ && device_ && !device_->running())enginePreviewing_=false;
        status_ = L(e.what());
        if (isInstrument) pluginEditorIssue_ = status_;
    }
    g().requestRedraw();
}

// A single background owner per application. UI events only invalidate work
// and move the idle deadline. No plugin, filesystem or DSP work in that path.
struct AppShell::AutoPitch {
    using Clock=std::chrono::steady_clock;
    struct Request {
        std::string id,asset;
        std::uint64_t revision=0;
        int preset=0;
        std::string origin;
        Clock::time_point ready{};
        int retries=0;
        bool checkAfterEditor=false;
        bool reportedEdit=false;
        // A native preset can change without touching a parameter. Save the
        // pre-editor patch once, including across debounce and idle retries.
        std::shared_ptr<const std::string> editorOrigin;
    };
    struct Result {
        pitchTest::AutoResult decision;
        std::unique_ptr<PreparedProjectPlugin> receiver;
        bool refreshVoices=false;
    };
    struct Job {
        Request request;
        double rate=0;
        std::uint32_t bridge=0;
        bool isolated=false,retry=false;
        pitchTest::AutoProgress progress;
        std::future<Result> work;
        std::optional<Result> ready;
#ifdef _WIN64
        ManualPitch action=ManualPitch::Restore;
        void prepare(DirectPluginPool &threads,const std::filesystem::path &path,Result result,
                     std::uintptr_t owner){
            auto open=[this,path,result=std::move(result),app=currentExecutable(),owner]() mutable {
                auto &cancel=progress.cancel;
                if(cancel.load())return std::move(result);
                auto &p=*(result.receiver=std::make_unique<PreparedProjectPlugin>());
                p.path=path;
                p.index=request.preset;
                p.state=result.decision.state;
                if(result.decision.route==pitchTest::AutoRoute::Unknown)
                    result.decision.identifyPatchFormat(path);
                // A 32-bit VST2 still needs the x86 bridge in direct mode.
                if(isolated || (pluginFileKind(path)=="vst2" && pluginWorkerExecutableFor(app,path)!=app))
                    p.load(app,rate,cancel,true,false,owner);
                else p.loadNative(rate,bridge,false,&cancel);
                if(cancel.load())result.receiver.reset();
                return std::move(result);
            };
            if(isolated)work=std::async(std::launch::async,std::move(open));
            else work=threads.forLoad(path).submit(std::move(open));
        }
#endif
        ~Job(){
            progress.cancel.store(true);
            if(work.valid()){
#ifdef _WIN64
                DirectPluginThread::waitForSnapshot(work);
#else
                work.wait();
#endif
            }
        }
    };
    std::deque<Request> waiting;
    std::uint64_t revision=0;
    std::unique_ptr<Job> job,manual;
    std::vector<std::unique_ptr<Job>> retiring;
    const char *message=nullptr;
    std::string name,messageId;
    Clock::time_point nextCheck{},until{};
    int percent=-1;
    void show(const char *text,const std::string &channel,int value=-1){
        message=text;
        percent=value;
        name=channel;
        until=Clock::now()+std::chrono::seconds(4);
    }
    void cancelCurrent(std::string_view id){
        if(job && (id.empty() || id==job->request.id)){
            job->retry=false;
            job->progress.cancel.store(true);
        }
        if(id.empty() || messageId==id)message=nullptr;
    }
    void invalidate(std::string_view id){
        cancelCurrent(id);
        std::erase_if(waiting,[&](const Request &r){return id.empty() || r.id==id;});
    }
    // A channel owns one slot, even if another channel uses the same module,
    // preset and display name. Replacing it leaves the other slots in order.
    Request &replace(const Channel &channel,bool edited){
        cancelCurrent(channel.id);
        auto it=std::ranges::find(waiting,channel.id,&Request::id);
        if(it==waiting.end())it=waiting.emplace(waiting.end());
        const auto matches=[&](const Request &r){
            return r.id==channel.id && r.asset==channel.asset && r.preset==channel.preset;
        };
        if(!edited || !matches(*it)){
            *it={};
            it->id=channel.id;
            it->asset=channel.asset;
            it->preset=channel.preset;
            if(edited && job && matches(job->request)){
                it->checkAfterEditor=job->request.checkAfterEditor;
                it->editorOrigin=job->request.editorOrigin;
            }
        }
        it->revision=++revision;
        it->origin.clear();
        it->retries=0;
        return *it;
    }
};
void AppShell::setAutoPluginPitch(bool enabled){
    autoPluginPitch_=enabled;
    if(!enabled){if(autoPitch_)autoPitch_->invalidate({});}
    else for(const auto &ch:document_.channels)
        if(ch.autoPluginPitch && isPluginKind(ch.kind))trackPluginPitch(ch.id);
    savePreferences();
}
void AppShell::cancelAutoPitch(std::string_view id){
    if(!autoPitch_)return;
    autoPitch_->invalidate(id);
    if(auto &pending=autoPitch_->manual;pending && (id.empty() || pending->request.id==id))
        pending->progress.cancel.store(true);
}
bool AppShell::manualPitchPending() const {
    return autoPitch_ && autoPitch_->manual;
}
void AppShell::requestManualPitchRoute(std::size_t index,std::string state,ManualPitch action){
#ifdef _WIN64
    if(manualPitchPending())throw std::runtime_error("Preparing verified plugin tuning...");
    const auto &ch=document_.channels.at(index);
    if(!autoPitch_)autoPitch_=std::make_shared<AutoPitch>();
    auto pending=std::make_unique<AutoPitch::Job>();
    pending->request.id=ch.id;
    pending->request.revision=++autoPitch_->revision;
    pending->request.asset=ch.asset;
    pending->request.preset=ch.preset;
    pending->request.origin=ch.pluginState;
    pending->rate=device_?device_->sampleRate():pitchTest::sampleRate;
    pending->bridge=device_?device_->pluginBridgeFrames():512u;
    pending->isolated=isolatePlugins_;
    pending->action=action;
    AutoPitch::Result result;
    result.decision.state=std::move(state);
    if(auto *live=engine_.instrument(index);live && live->editorVisible())live->hideEditor();
    pending->prepare(replacementThreads_,sf2Path(index),std::move(result),playbackEditorOwner());
    // Keep queued analysis until installation succeeds. Canceling this
    // optional request must leave the current channel's auto policy intact.
    autoPitch_->message=nullptr;
    autoPitch_->manual=std::move(pending);
    if(action!=ManualPitch::Restore)pluginPitchSession_->applyError.clear();
    status_=L("Preparing verified plugin tuning...");
#else
    installPitchRoute(index,state);
    finishManualPitchRoute(index,action);
#endif
}
void AppShell::finishManualPitchRoute(std::size_t index,ManualPitch action){
    if(action!=ManualPitch::Restore && pluginPitchSession_){
        auto &session=*pluginPitchSession_;
        if(action!=ManualPitch::Apply)session.open=false;
        else {
            session.applied=true;
            session.pluginSnapshot=document_.channels.at(index);
            session.applyError.clear();
        }
    }
    status_=L(action==ManualPitch::Restore ? "Plugin tuning restored." :
              action==ManualPitch::ClearKeys ? "Per-key compensation removed." :
              action==ManualPitch::Reset ? "Host pitch correction cleared." : "Pitch correction applied to this channel.");
}
void AppShell::trackPluginPitch(const std::string &id,const std::string *origin){
    if(!autoPluginPitch_)return;
    const auto channel=std::ranges::find(document_.channels,id,&Channel::id);
    if(channel==document_.channels.end() || !channel->autoPluginPitch || !isPluginKind(channel->kind))return;
    if(!autoPitch_)autoPitch_=std::make_shared<AutoPitch>();
    auto &queue=*autoPitch_;
    auto &r=queue.replace(*channel,false);
    if(origin && pluginStateHasParameterSnapshot(*origin))r.origin=*origin;
    r.ready=AutoPitch::Clock::now()+std::chrono::milliseconds(200);
}
void AppShell::pluginPitchEdited(std::size_t channel,bool editorOpened){
    if(!autoPluginPitch_ || channel>=document_.channels.size())return;
    const auto &c=document_.channels[channel];
    if(!c.autoPluginPitch || !isPluginKind(c.kind))return;
    if(!autoPitch_)autoPitch_=std::make_shared<AutoPitch>();
    auto &q=*autoPitch_;
    // Some editors replace the patch without a parameter event. Let a
    // first-load measurement run, but verify its origin after the editor
    // closes even when the measured route needed no correction.
    const auto watch=[&](AutoPitch::Request &r){
        r.checkAfterEditor=true;
        if(!r.editorOrigin){
            auto *live=engine_.instrument(channel);
            if(live && activeHostPitch(*live))
                r.editorOrigin=std::make_shared<const std::string>(c.pluginState);
        }
    };
    if(editorOpened){
        auto found=std::ranges::find(q.waiting,c.id,&AutoPitch::Request::id);
        if(found!=q.waiting.end()){watch(*found);return;}
        if(q.job && q.job->request.id==c.id && !q.job->progress.cancel.load()){watch(q.job->request);return;}
    }
    auto &r=q.replace(c,true);
    r.reportedEdit=!editorOpened;
    if(editorOpened)watch(r);
    r.ready=AutoPitch::Clock::now()+std::chrono::milliseconds(1100);
}
std::string AppShell::autoPitchStatus() const {
    if(!autoPluginPitch_ || !autoPitch_ || !autoPitch_->message || playing_ || paused_ ||
       recordingOwnsTimeline() || scorePreviewPlaying_ || projectAudioLoad_)return {};
    auto status=std::string(L(autoPitch_->message));
    if(autoPitch_->percent>=0)status+=" "+std::to_string(autoPitch_->percent)+"%";
    return status+"  ·  "+autoPitch_->name;
}

// Borrow the live SDK receiver only while the stopped graph is guarded.
// Native state serialization may be far slower than parameter enumeration.
void AppShell::beginPitchRead(std::size_t index,IInstrument *single,
                              std::function<void(std::optional<std::string>,bool)> finish){
    if(!beginAudioGraphEdit(L("Checking plugin tuning..."),document_.channels.at(index).name,[]{}))
        throw std::runtime_error("Plugin is in use");
    auto &edit=*audioGraphEdit_;
    auto &read=edit.pitchRead.emplace();
    read.single=single;
    read.finish=std::move(finish);
    // The diagnostic path has already stopped and validated this receiver.
    if(single)edit.stage=AudioGraphEdit::Stage::Apply;
}
void AppShell::withPitchSnapshot(std::size_t index,std::function<void()> continuation){
#ifdef _WIN64
    if(!playing_ && !paused_ && !rollPreview_){
        beginPitchRead(index,nullptr,[this,session=pluginPitchSession_,resume=std::move(continuation)]
                       (std::optional<std::string> ready,bool cancelled){
            if(ready){
                resume();
            }else if(session && session==pluginPitchSession_){
                if(cancelled){
                    if(!session->report)session->open=false;
                }else if(session->report)session->applyError=status_;
                else session->error=status_;
            }
        });
        return;
    }
#else
    (void)index;
#endif
    stop();
    capturePluginStates();
    continuation();
}

void AppShell::pollAutoPitch(IInstrument *checked,const std::string *snapshotBytes){
    using namespace std::chrono_literals;
    using Clock=AutoPitch::Clock;
    using Route=pitchTest::AutoRoute;
    auto &q=*autoPitch_;
    const auto now=Clock::now();
    const auto bridge=device_?device_->pluginBridgeFrames():512u;
    const auto retire=[&](const std::unique_ptr<AutoPitch::Job> &old){
        // No active SDK call may outlive the job's cancellation flag. Only
        // consume work that has already completed; dispose on its own loop.
        PluginWorkerAudioClient::GraphExitScope deferWorkerExits;
        if(old->work.valid()){
            if(old->work.wait_for(0ms)!=std::future_status::ready)return false;
            try{old->ready=old->work.get();}catch(...){/* Cancelled measurement or SDK load. */}
        }
        if(old->ready && old->ready->receiver)
            nativeSourceStaging_.retire(std::move(old->ready->receiver->native));
        old->ready.reset();
        return true;
    };
    std::erase_if(q.retiring,retire);
    const auto discard=[&]{
        // Retiring jobs have no path back to the queue, UI or live receiver.
        // A slow external plugin shutdown must not hold the measuring slot.
        if(retire(q.job))q.job.reset();
        else q.retiring.push_back(std::move(q.job));
    };
    const bool busy=playing_ || paused_ || rollPreview_ || scorePreviewPlaying_ || assetPreview_ || keyboardId_ ||
        takeRestorePending() || audioGraphEdit_ ||
        recordingOwnsTimeline() || recordingOpen_ || latencyProbe_ || inputRunning_ || auditioning_ ||
        exportFuture_.valid() || audioExportActive() || projectAudioLoad_ || addedAudioPending_ ||
        playbackCompileTicket_ || engine_.playbackUpdatePending() || pendingProgramSelection_ ||
        (pluginPitchSession_ && pluginPitchSession_->work.valid()) || pluginFailure_ || closeApproved_ ||
        pendingProjectAction_!=ProjectAction::None;
    // Once the foreground measurement ends, only its own channel waits
    // for the open report. A successful manual install invalidates it.
    const auto testing=[&](const AutoPitch::Request &r){
        return pluginPitchSession_ && pluginPitchSession_->open && pluginPitchSession_->channelId==r.id;
    };
    if(q.job && (busy || q.manual || testing(q.job->request)) && !q.job->progress.cancel.exchange(true)){
        // Never retry a job already canceled by an edit or removal.
        q.job->retry=true;
        q.message=nullptr;
    }
    if(!q.manual && q.job && q.job->progress.cancel.load()){
        if(q.job->retry && std::ranges::find(q.waiting,q.job->request.id,&AutoPitch::Request::id)==q.waiting.end()){
            // A paused job may still be reading its own request. Wait only
            // for these resumable jobs, never for a superseded revision.
            if(q.job->work.valid() && q.job->work.wait_for(0ms)!=std::future_status::ready)return;
            q.job->request.ready=now+900ms;
            q.waiting.push_front(std::move(q.job->request));
        }
        discard();
    }
    const auto locate=[&](const AutoPitch::Request &r){
        const auto it=std::ranges::find(document_.channels,r.id,&Channel::id);
        if(it==document_.channels.end() || !it->autoPluginPitch || !isPluginKind(it->kind) ||
           it->asset!=r.asset || it->preset!=r.preset)return document_.channels.size();
        return std::size_t(it-document_.channels.begin());
    };
    const auto rate=device_?device_->sampleRate():48000.;
    const auto editorBusy=[](IInstrument *live){return live && live->editorVisible();};
    // Don't take focus from a text field or interrupt an in-progress drag.
    // Keep measuring jobs that already have their patch.
    const bool interaction=!checked && g_ && (g().hasInput() || g().anyActive() ||
        g().textEntryActive() || g().popupOpen() || g().dragging() || !g().drops().empty() || g().focusLost());
    const auto snapshot=[&](std::size_t index,[[maybe_unused]] std::uint64_t revision)->std::optional<std::string>{
        const auto &ch=document_.channels[index];
        if(!engine_.sourceMatches(index,ch))return ch.pluginState;
        if(enginePreviewing_){
            stop(nullptr,StopReason::PlaybackTransition);
            // The guarded read can span frames. Resume any still-visible
            // keyboard after the guard is released, including on cancellation.
            if(!q.manual && device_)pendingMonitor_=PendingMonitor::Editor;
        }
        checkPluginCapture();
        if(device_ && device_->running())throw std::runtime_error("Plugin is in use");
        auto *source=engine_.instrument(index);
        if(!source || !engine_.sourceMatches(index,ch) || source->processingSuspendedForRestart())
            throw std::runtime_error("Plugin is changing");
        if(checked){
            if(source!=checked || !snapshotBytes)throw std::runtime_error("Plugin is changing");
            return *snapshotBytes;
        }
#ifdef _WIN64
        if(directPluginOwner(*source) || isolatedSchedulingFlags(*source)){
            beginPitchRead(index,source,[this,source,revision,owner=std::weak_ptr(autoPitch_)](std::optional<std::string> bytes,bool cancelled){
                if(!autoPitch_ || owner.lock()!=autoPitch_)return;
                // Revalidate immediately, after releasing the graph guard and
                // before another editor or transport command can change it.
                auto &pending=*autoPitch_;
                if(pending.manual){
                    if(pending.manual->request.revision!=revision)return;
                    if(cancelled)pending.manual->progress.cancel.store(true);
                }else{
                    // Reading a stopped worker can itself flush delayed editor
                    // events. Consume them before matching this exact revision.
                    pluginAutomationTick(false,source);
                    if(pending.job){
                        if(pending.job->request.revision!=revision || pending.job->progress.cancel.load())return;
                        if(cancelled)pending.job->progress.cancel.store(true);
                    }else{
                        if(pending.waiting.empty() || pending.waiting.front().revision!=revision)return;
                        if(cancelled)pending.waiting.pop_front();
                    }
                    if(cancelled){pending.message=nullptr;return;}
                }
                pending.nextCheck={};
                pollAutoPitch(source,bytes?&*bytes:nullptr);
            });
            return std::nullopt;
        }
#endif
        return captureSuspendedProjectPluginState(*source);
    };
#ifdef _WIN64
    if(q.manual){
        const bool report=q.manual->action!=ManualPitch::Restore;
        const bool closed=report && (!pluginPitchSession_ || !pluginPitchSession_->open);
        if(busy || closed || !panelCommits_.empty() || !pendingPluginEditorId_.empty() || !openingPluginEditors_.empty() ||
           !pluginImports_.empty() || fileRequest_ || (g_ && g().modalOpen()))
            q.manual->progress.cancel.store(true);
        if(interaction && !q.manual->progress.cancel.load()){
            // The last snapshot must not steal the very click that closes
            // the report, nor suppress Space on the first ready frame.
            if(!g().textEntryActive() && !g().popupOpen() && g().key(gui::Key::Escape,gui::ModNone,false))
                q.manual->progress.cancel.store(true);
            else return;
        }
        if(!q.manual->ready && q.manual->work.wait_for(0ms)!=std::future_status::ready)return;
        // Detach first. Installing a manual route cancels automatic work on this channel.
        PluginWorkerAudioClient::GraphExitScope deferWorkerExits;
        auto pending=std::move(q.manual);
        try{
            if(!pending->ready)pending->ready=pending->work.get();
            const auto &r=pending->request;
            auto &p=pending->ready->receiver;
            const auto it=std::ranges::find(document_.channels,r.id,&Channel::id);
            const auto index=std::size_t(it-document_.channels.begin());
            constexpr auto stale="The sound has changed. Test it again before applying.";
            if(pending->progress.cancel.load() || !p || it==document_.channels.end() ||
               it->asset!=r.asset || it->preset!=r.preset || it->pluginState!=r.origin ||
               pending->rate!=rate || pending->bridge!=bridge || pending->isolated!=isolatePlugins_ ||
               !pitchTestReady(index) || editorBusy(engine_.instrument(index)) || hasPluginInputHistory(*it))
                throw std::runtime_error(stale);
            auto bytes=snapshot(index,r.revision);
            if(!bytes){
                q.manual=std::move(pending);
                return;
            }
            const auto &fresh=*bytes;
            auto &decision=pending->ready->decision;
            if(fresh!=r.origin){
                if(!decision.samePatch(r.origin,fresh))throw std::runtime_error(stale);
                auto current=pitchCandidateForPatch(r.origin,fresh,decision.state);
                if(!current)throw std::runtime_error(stale);
                // The bridge still needs its exact startup state for handoff.
                // Keep the latest native bytes in both sides of the project edit.
                decision.state=std::move(*current);
            }
            auto receiver=p->takePlayback(pluginWorkerExecutable(bool(p->playback)),rate,bridge).source;
            installPitchRoute(index,decision.state,std::move(receiver),nullptr,&fresh);
            finishManualPitchRoute(index,pending->action);
        }catch(const std::exception &error){
            if(pending->ready && pending->ready->receiver)
                nativeSourceStaging_.retire(std::move(pending->ready->receiver->native));
            if(!closed && !pending->progress.cancel.load() &&
               (report || status_==L("Preparing verified plugin tuning..."))){
                status_=L(error.what());
                if(report)pluginPitchSession_->applyError=status_;
            }else if(status_==L("Preparing verified plugin tuning..."))status_.clear();
        }
        return;
    }
#endif
    if(!q.job && q.waiting.empty()){
        if(now>=q.until)q.message=nullptr;
        if(!q.message && q.retiring.empty())autoPitch_.reset();
        return;
    }
    if(busy || now<q.nextCheck || quiescingPluginRestart_ || deferredPluginRestarts_ ||
       liveSourceRestartPending_ || !panelCommits_.empty() || !pendingPluginEditorId_.empty() || !openingPluginEditors_.empty() ||
       !pluginImports_.empty() || fileRequest_ || (g_ && g().modalOpen()))return;
    q.nextCheck=now+100ms;
    constexpr auto unknown="Pitch not verified. Original sound kept. Try Pitch accuracy test.";
    try{
        if(!q.job){
            const auto ready=std::ranges::find_if(q.waiting,[&](const auto &r){return r.ready<=now && !testing(r) && (!r.origin.empty() || !interaction);});
            if(ready==q.waiting.end()){
                if(now>=q.until)q.message=nullptr;
                return;
            }
            auto r=std::move(*ready);
            q.waiting.erase(ready);
            const auto index=locate(r);
            if(index==document_.channels.size())return;
            const auto &ch=document_.channels[index];
            q.messageId=ch.id;
            q.show("Checking plugin tuning...",ch.name);
            if(r.origin.empty()){
                // A reported edit can be measured from a stopped receiver
                // without replacing it or closing its editor. Mere opens
                // still wait for a final snapshot, as do live auditions.
                const bool open=editorBusy(engine_.instrument(index));
                const bool livePreview=device_ && device_->running();
                const bool keepEditor=enginePreviewing_ && preparedDocument_ && !inputSession_ &&
                    (!midiMonitoring() || midiMonitor_==MidiMonitor::Automatic || midiAudioEngine_==&engine_) &&
                    AudioEngine::sameStoppedPlaybackGraph(*preparedDocument_,document_);
                if(open && (!r.reportedEdit || (livePreview && (!keepEditor || engine_.peak()>1e-5f)))){
                    q.show("Close the plugin editor to check the new sound.",ch.name);
                    r.ready=now+400ms;
                    q.waiting.push_back(std::move(r));
                    return;
                }
                r.checkAfterEditor|=open;
                auto bytes=snapshot(index,r.revision);
                if(!bytes){
                    q.waiting.push_front(std::move(r));
                    return;
                }
                r.origin=std::move(*bytes);
            }
            if(!pluginStateHasParameterSnapshot(r.origin)){
                q.show(unknown,ch.name);
                return;
            }
            auto path=pathFromUtf8(ch.asset);
            if(path.is_relative())path=base_/path;
            auto &job=*(q.job=std::make_unique<AutoPitch::Job>());
            job.request=std::move(r);
            job.rate=rate;
            job.bridge=bridge;
            job.isolated=isolatePlugins_;
            job.work=std::async(std::launch::async,
                [&job,path=std::move(path),app=currentExecutable(),cache=storageDirectory(StorageLocation::PluginCache),
                 worker=pluginWorkerExecutable(),owner=playbackEditorOwner(),beforeEditor=job.request.editorOrigin]{
                    AutoPitch::Result result;
                    auto &progress=job.progress;
                    const auto &request=job.request;
                    auto &choice=result.decision;
                    choice=pitchTest::automaticPitch(app,cache,path,request.preset,request.origin,job.rate,progress);
                    // The correction can be identical even though only the
                    // primary received a new native chunk. Recreate all private
                    // voices from the verified snapshot, never stale copies.
                    result.refreshVoices=choice.route==Route::Host && beforeEditor &&
                        !choice.samePatch(*beforeEditor,request.origin);
                    if(!progress.cancel.load() && choice.route!=Route::Unknown &&
                       (choice.state!=request.origin || result.refreshVoices) && !worker.empty()){
                        progress.completed.store(choice.cached?3:2);
                        auto &prepared=*(result.receiver=std::make_unique<PreparedProjectPlugin>());
                        prepared.path=path;
                        prepared.index=request.preset;
                        prepared.state=choice.state;
                        prepared.load(worker,job.rate,progress.cancel,true,false,owner);
                    }
                    return result;
                });
            return;
        }

        auto &job=*q.job;
        const auto index=locate(job.request);
        if(index==document_.channels.size() || job.rate!=rate || job.bridge!=bridge || job.isolated!=isolatePlugins_){
            job.progress.cancel.store(true);
            if(index<document_.channels.size())pluginPitchEdited(index);
            q.message=nullptr;
            return;
        }
        const auto &ch=document_.channels[index];
        if(!job.ready){
            if(job.work.wait_for(0ms)!=std::future_status::ready){
                switch(job.progress.completed.load()){
                case 1:q.show("Calibrating plugin pitch in the background...",ch.name,
                              int(std::min(97u,job.progress.percent->load(std::memory_order_relaxed))));break;
                case 2:q.show("Preparing verified plugin tuning...",ch.name,98);break;
                case 3:q.show("Restoring cached plugin tuning...",ch.name);break;
                }
                return;
            }
            job.ready=job.work.get();
            job.progress.percent.reset();
        }
        auto &decision=job.ready->decision;
        if(decision.route==Route::Unknown){
            q.show(unknown,ch.name);
            q.job.reset();
            return;
        }
        const bool change=decision.state!=job.request.origin || job.ready->refreshVoices;
        if(change || job.request.checkAfterEditor){
            // Never dismiss a native editor, disturb a MIDI session, or
            // apply a measurement after a silent patch change.
            if(editorBusy(engine_.instrument(index)) || hasPluginInputHistory(ch) ||
               engine_.hasPreparedProgramSource(index)){
                q.show("Tuning ready. Close the editor and finish MIDI input to apply.",ch.name,decision.cached?-1:99);
                // Do not occupy the only measuring slot while this editor
                // remains open. The verified route is cached by patch. Read
                // it back only after checking the final live sound.
                if(!q.waiting.empty() && editorBusy(engine_.instrument(index))){
                    auto r=std::move(job.request);
                    r.ready=now+400ms;
                    r.reportedEdit=false;
                    r.origin.clear();
                    q.waiting.push_back(std::move(r));
                    discard();
                    return;
                }
                q.nextCheck=now+400ms;
                return;
            }
#ifdef _WIN64
            // Both measured and cached routes may need a whole host-pitch
            // pool. Build it on its permanent SDK owner, keeping the current
            // receiver live. Revalidate the patch *after* this async step.
            if(change && !job.isolated && !job.ready->receiver){
                const auto path=base_/pathFromUtf8(ch.asset);
                const bool cached=decision.cached;
                job.progress.completed.store(cached?3:2);
                job.prepare(replacementThreads_,path,std::move(*job.ready),playbackEditorOwner());
                job.ready.reset();
                q.show(cached?"Restoring cached plugin tuning...":"Preparing verified plugin tuning...",ch.name,cached?-1:98);
                return;
            }
#endif
            if(interaction)return;
            auto bytes=snapshot(index,job.request.revision);
            if(!bytes)return;
            const auto &fresh=*bytes;
            if(fresh!=job.request.origin && decision.samePatch(job.request.origin,fresh)){
                // The prepared receiver has the same patch. Keep the latest
                // unmodified bytes for the project and its undo snapshot.
                auto current=pitchCandidateForPatch(job.request.origin,fresh,decision.state);
                if(!current)throw std::runtime_error("Changed plugin patch");
                decision.state=std::move(*current);
                job.request.origin=fresh;
            }else if(fresh!=job.request.origin){
                // A preset/program can change without sending a single
                // parameter event. Never install a stale native chunk.
                if(job.request.retries<2 && pluginStateHasParameterSnapshot(fresh)){
                    auto r=std::move(job.request);
                    r.origin=fresh;
                    ++r.retries;
                    r.ready=now+1100ms;
                    q.waiting.push_back(std::move(r));
                    q.show("Sound changed. Rechecking tuning...",ch.name);
                }else q.show(unknown,ch.name);
                discard();
                return;
            }
        }
        if(change){
            std::unique_ptr<IInstrument> receiver;
            if(auto &p=job.ready->receiver)
                receiver=p->takePlayback(pluginWorkerExecutable(bool(p->playback)),rate,bridge).source;
            installPitchRoute(index,decision.state,std::move(receiver),&job.request.origin);
        }
        q.show(decision.cached?"Plugin tuning restored from cache.":
               decision.route==Route::Native?"Pitch verified. Using plugin tuning.":
               decision.route==Route::Host?"Pitch calibrated. Using low-latency host tuning.":
               "Pitch calibrated. Using corrected plugin tuning.",document_.channels[index].name,decision.cached?-1:100);
        q.job.reset();
    }catch(const std::exception &){
        // A failed diagnostic is not an instrument failure.
        q.show(unknown,q.name);
        if(q.job)q.job->progress.cancel.store(true);
    }
}
bool AppShell::pitchTestReady(std::size_t index) {
    if (audioGraphEdit_ || manualPitchPending() || index>=document_.channels.size() || playing_ || paused_ || rollPreview_ ||
        recordingOwnsTimeline() || audioExportActive() || latencyProbe_ || projectAudioLoad_ ||
        pendingProgramSelection_ || playbackCompileTicket_ || engine_.playbackUpdatePending() ||
        (pluginPitchSession_ && pluginPitchSession_->work.valid())) return false;
    const auto &channel=document_.channels[index];
    if (isBuiltinPitchSynth(channel)) return true;
    if (channel.kind=="sf2") {
        // SF2 sources are prepared lazily. An edited envelope or preset can
        // already be committed even when the playback engine still has the old one.
        const auto window=channelSettingsWindows_.find(channel.id);
        if (window==channelSettingsWindows_.end()) return false;
        const auto &settings=window->second;
        if (settings.sf2CatalogPath!=sf2Path(index) ||
            settings.assetDraft!=storeLibraryPath(settings.sf2CatalogPath,base_)) return false;
        return std::ranges::any_of(settings.sf2Catalog,[&](const auto &p) {
            return p.bank==channel.bank && p.program==channel.preset;
        });
    }
    return isPluginKind(channel.kind) && !pluginFailure_ && pendingPluginEditorId_.empty() &&
           openingPluginEditors_.empty() && engine_.sourceMatches(index,channel) &&
           engine_.instrument(index) && !engine_.hasPreparedProgramSource(index);
}
bool AppShell::pitchTestButton(Form &f, std::size_t index) {
    const bool ready=pitchTestReady(index);
    f.pushDisabled(!ready);
    const auto help=ready ? "Measure the current sound against 12 EDO, 24 EDO, 19 EDO, just intonation and the active scale." :
        isBuiltinPitchSynth(document_.channels[index]) ? "Stop playback before testing." :
        document_.channels[index].kind=="sf2" ? "Select a valid SoundFont preset and stop playback before testing." :
        "Load the plugin and stop playback before testing.";
    const bool clicked=f.button(L("Pitch accuracy test"),gui::ButtonStyle::Normal,0,L(help));
    if(guide_.open && guide_.wanted=="run-pitch" && !guide_.observed &&
       document_.channels[index].id==guide_.laneId && g().isWindowFront(channelSettingsKey(guide_.laneId))){
        guide_.avoid=g().windowContent();
        if(ready){
            guideMark("run-pitch",f.lastRect());
            if(guide_.layer)guide_.prompt="Click Pitch accuracy test. Leave the instrument settings unchanged while the test runs.";
        }else guide_.prompt=help;
    }
    f.popDisabled();
    if (clicked) startPitchTest(index);
    return clicked;
}
void AppShell::cancelRunningPitchTest() {
    if (pluginPitchSession_ && pluginPitchSession_->work.valid()) {
        pluginPitchSession_->open=false;
        pluginPitchSession_->progress.cancel.store(true);
    }
}
void AppShell::openPitchTestSession(std::size_t index) {
    pluginPitchSession_=std::make_shared<PluginPitchSession>();
    auto &session=*pluginPitchSession_;
    session.channelId=document_.channels[index].id;
    session.name=document_.channels[index].name;
    session.reference=document_.referenceHz;
    dialogScroll_["pitch-test"]=0;
    showPanel("pitch-test",session.open);
}
void AppShell::startPitchTest(std::size_t index,int hostMode,unsigned voices) {
    if (!pitchTestReady(index)) return;
    openPitchTestSession(index);
    const auto pending=pluginPitchSession_;
    try {
        checkPluginCapture();
        const auto &pattern=document_.patterns[activeUserPatternIndex()];
        const auto cursor=playbackBeat();
        const auto id=document_.channels[index].id;
        const auto markers=rollPitchSnapMarkers(document_,pattern,id,clipSelection_,cursor);
        const auto *clip=rollArrangementClip(document_,pattern.id,id,clipSelection_,cursor);
        const double beat=patternTransport_ ? (patternPlaybackCursor_ && patternPlaybackCursor_->patternId==pattern.id ?
            patternPlaybackCursor_->beat : 0.) : rollArrangementWindow(clip,cursor).local;
        const auto *marker=rollPitchSnapMarkerAt(markers,beat);
        const auto *grid=marker ? &*marker->scaleGrid : patternTuningGrid(document_,pattern);
        auto test=pitchTest::makeTest(pending->reference,grid ? grid->scale : document_.tuning,grid ? grid->edo : document_.edo);
        pending->total=test.readings.size();
#ifdef _WIN64
        // A ranged keyboard preview can lose its editable status on stop.
        // Keep its pre-stop choice of receiver on the single-channel path.
        if (isPluginKind(document_.channels[index].kind) &&
            !(auditionGraph_ && auditionGraph_->range && auditionStateEditable())) {
            withPitchSnapshot(index,[this,index,hostMode,voices,pending,test=std::move(test)]() mutable {
                if (pluginPitchSession_!=pending || !pending->open || pending->progress.cancel.load()) return;
                launchPitchTest(index,hostMode,voices,std::move(test),true);
            });
            return;
        }
#endif
        launchPitchTest(index,hostMode,voices,std::move(test),false);
    } catch (const std::exception &e) {
        pending->error=e.what();
    }
}
void AppShell::launchPitchTest(std::size_t index,int hostMode,unsigned voices,pitchTest::Test test,bool staged) {
    auto &session=*pluginPitchSession_;
    try {
        const auto &id=session.channelId;
        const bool editableAudition=!staged && auditionStateEditable();
        if (!staged) stop();
        const auto &channel=document_.channels.at(index);
        if (channel.id!=id || !pitchTestReady(index)) throw std::runtime_error("The test sound has changed. Try again.");
        if (isBuiltinPitchSynth(channel)) {
            session.work=std::async(std::launch::async,
                [source=channel,base=base_,test=std::move(test),&progress=session.progress]() mutable {
                    auto receiver=makeBuiltinInstrument(source,base,pitchTest::sampleRate,true);
                    pitchTest::run(*receiver,test,progress);
                    return std::move(test);
                });
            return;
        }
        const auto path=sf2Path(index);
        if (channel.kind=="sf2") {
            const auto &catalog=channelSettingsWindows_.at(id).sf2Catalog;
            const auto preset=std::ranges::find_if(catalog,[&](const auto &p) {
                return p.bank==channel.bank && p.program==channel.preset;
            });
            if (preset==catalog.end()) throw std::runtime_error("SoundFont bank/preset unavailable");
            session.soundFont=channel;
            session.preset=std::to_string(channel.bank)+":"+std::to_string(channel.preset)+"  "+preset->name;
            Sf2AssetIdentity loaded;
            if (engine_.sourceMatches(index,channel))
                if (auto *sf=dynamic_cast<Sf2Instrument *>(engine_.instrument(index))) loaded=sf->soundFontIdentity();
            session.work=std::async(std::launch::async,
                [source=channel,base=base_,loaded=std::move(loaded),test=std::move(test),&progress=session.progress]() mutable {
                    if (progress.cancel.load()) throw pitchTest::Cancelled{};
                    // Use the exact playback factory, including all SF2 tone controls.
                    auto receiver=makeBuiltinInstrument(source,base,pitchTest::sampleRate,true);
                    if (loaded && dynamic_cast<Sf2Instrument &>(*receiver).soundFontIdentity()!=loaded)
                        throw std::runtime_error("The loaded SoundFont differs from the file. Reload it before testing.");
                    pitchTest::run(*receiver,test,progress);
                    return std::move(test);
                });
            return;
        }
        if (staged) {
            session.pluginSnapshot=channel;
        } else {
            Document snapshot;
            snapshot.channels={channel};
            engine_.captureExportStates(snapshot);
            if (editableAudition) auditionEngine_.captureExportStates(snapshot);
            session.pluginSnapshot=std::move(snapshot.channels.front());
        }
        const auto &source=*session.pluginSnapshot;
        if (source.pluginState.empty()) throw std::runtime_error("Unable to capture the current plugin sound.");
        const auto worker=offlinePluginWorkerExecutable();
        session.keyWorker=worker;
        auto wanted=pluginHostPitch(source.pluginState).value_or(HostPitchConfig{});
        wanted.mode=hostMode==2?HostPitchMode::KeepTime:HostPitchMode::Resample;
        wanted.voices=voices;
        session.requestedHost=hostMode!=0;
        if(session.requestedHost)session.total*=2;
        // On platforms without plugin workers the isolated test copy must
        // be created, serviced and destroyed on the UI thread, as for export.
        if (worker.empty()) {
            session.direct=makePlaybackPlugin(path,pitchTest::sampleRate,source.preset,source.pluginState,512);
            pitchTest::prepareMeasurementReceiver(*session.direct);
            if(session.requestedHost){
                session.hostCheck=makePlaybackPlugin(path,pitchTest::sampleRate,source.preset,
                    pluginStateWithHostPitch(source.pluginState,wanted),512);
                pitchTest::prepareMeasurementReceiver(*session.hostCheck);
            }
        }
        session.work=std::async(std::launch::async,
            [worker,path,root=storageDirectory(StorageLocation::PluginCache),index=source.preset,&state=source.pluginState,test=std::move(test),
             direct=session.direct.get(),host=session.hostCheck.get(),wanted,hostMode,
             &progress=session.progress,&calibration=session.calibration]() mutable {
                return pitchTest::calibrate(std::move(test),calibration,progress,worker,path,index,
                                            state,root,wanted,hostMode!=0,direct,host);
            });
    } catch (const std::exception &e) {
        session.hostCheck.reset();
        session.direct.reset();
        session.error=e.what();
    }
}
namespace {
std::string pitchTestNumber(double value, bool signedCents=false) {
    char text[48];
    if (std::abs(value)<.005) value=0;
    std::snprintf(text,sizeof(text),signedCents && value!=0 ? "%+.2f" : "%.2f",value);
    return text;
}
std::string pitchTestCoverage(const pitchTest::Summary &s) {
    return std::to_string(s.valid)+" / "+std::to_string(s.total);
}
} // namespace

void AppShell::pluginPitchTestPanel() {
    if (!pluginPitchSession_) return;
    auto &session=*pluginPitchSession_;
    bool rechecked=false,autoApply=false;
    if (session.work.valid() && session.work.wait_for(std::chrono::seconds(0))==std::future_status::ready) {
        try {
            auto measured=session.work.get();
            if(session.measuringKeys){
                if(session.progress.cancel.load())session.open=false;
                else if(measured.summary.valid)session.calibration.comparison=std::move(measured);
                else session.applyError=L("No reliable improvement. The original tuning was kept.");
            } else if (session.rechecking) {
                if (session.progress.cancel.load()) session.open=false;
                else {
                    rechecked=true;
                    session.calibration.comparison=std::move(measured);
                }
            } else {
                session.report=std::move(measured);
                // Independent copies change resource use and effect sharing.
                // Wait for the user to apply a verified audio-domain route.
                const auto &cal=session.calibration;
                autoApply=session.pluginSnapshot && !session.progress.cancel.load() &&
                    cal.comparison && cal.repair!=pitchTest::Repair::Host &&
                    pitchTest::verifiedChords(*cal.comparison);
            }
        } catch (const pitchTest::Cancelled &) {
            if (session.error.empty()) session.open=false;
        } catch (const std::exception &e) {
            session.error=e.what();
        }
        session.measuringKeys=false;
        if(session.report)session.total=session.report->readings.size();
        session.rechecking=false;
        session.direct.reset();
        session.hostCheck.reset();
    } else if (session.direct && !session.progress.cancel.load()) {
        try { session.direct->mainThreadTick();if(session.hostCheck)session.hostCheck->mainThreadTick(); }
        catch (const std::exception &e) {
            session.error=e.what();
            session.progress.cancel.store(true);
        }
    }
    if (!session.open) {
        if (session.work.valid()) {
            session.progress.cancel.store(true);
            g().requestRedraw(.1);
        } else pluginPitchSession_.reset();
        return;
    }
    auto &ui=g();
    const auto &theme=ui.theme();
    bool apply=false,reset=false,measureKeys=false,clearKeys=false;
    auto form=dialog("pitch-test",L("Pitch accuracy test"),session.open,668);
    if(form && guide_.open && guide_.lesson=="rack-test" && !guide_.observed &&
       session.soundFont && session.soundFont->id==guide_.laneId && g().isWindowFront("pitch-test")){
        guide_.avoid=g().windowContent();
        if(session.report)guide_.observed=true;
        else guide_.prompt=session.error.empty()?"Wait for the pitch test to finish. You can close the test to cancel.":
            "Close the test window, check the selected sound and try again.";
    }
    if (form) {
        const auto header=form->row(31);
        ui.icon(header.takeLeft(26).shrink(3),gui::Icon::Tuning,theme.accent);
        ui.label(header.cutLeft(32).cutRight(202),session.name,theme.textBright,16);
        ui.label(header.takeRight(200),"A4  "+pitchTestNumber(session.reference)+" Hz   ·   48 kHz",theme.text,12,gui::Align::Right);
        if (session.soundFont) {
            const auto &source=*session.soundFont;
            const auto file=pathToUtf8(pathFromUtf8(source.asset).filename());
            form->wrapped("SoundFont   "+session.preset+"   ·   "+file,theme.textBright);
            const auto &offset=source.sf2Tone.values;
            const auto value=[&](std::size_t i) {
                char text[32];
                std::snprintf(text,sizeof(text),"%+.1f",offset[i]);
                return std::string(text);
            };
            form->wrapped(std::string(L("Envelope offsets"))+"    A "+value(0)+" tc     D "+value(1)+
                          " tc     S "+value(2)+" dB     R "+value(3)+" tc",theme.textDim);
            const auto live=std::ranges::find(document_.channels,source.id,&Channel::id);
            if (live==document_.channels.end() || !sameInstrumentSource(source,*live))
                form->warning(L("SoundFont settings changed. These results use the settings shown above."));
        }
        if (manualPitchPending()) {
            form->wrapped(L("Preparing verified plugin tuning..."),theme.text);
            ui.requestRedraw(.08);
        } else if (session.work.valid()) {
        const auto done=session.progress.completed.load(std::memory_order_relaxed);
        const auto total=done>session.total ? session.total*2 : session.total;
            const bool cancelled=session.progress.cancel.load();
            const auto stage=cancelled ? "Stopping test..." : session.measuringKeys ?
                "Measuring and verifying individual keys..." : session.rechecking ?
                "Rechecking the current sound..." : done==session.total && session.pluginSnapshot ?
                "Checking bend response..." : done ? (session.pluginSnapshot ? "Measuring plugin output..." : "Measuring instrument output...") : "Preparing the current sound...";
            const auto row=form->row(22);
            ui.label(row.cutRight(100),L(stage),theme.text);
        ui.label(row.takeRight(96),std::to_string(done)+" / "+std::to_string(total),theme.accent,14,gui::Align::Right);
            const auto bar=form->row(6);
            ui.dl().fill(bar,theme.field);
        if (done) ui.dl().fill(bar.takeLeft(bar.w*std::min(1.f,float(done)/float(total))),theme.accent);
            form->spacing(6);
            form->wrapped(L(session.measuringKeys ? "C2 to C8 at 75% velocity. Only verified keys are corrected. Retest after changing the sound." : session.rechecking ?
                "The plugin returned new sound data. Verifying the correction on a fresh copy before applying it." :
            session.pluginSnapshot ? "Testing a copy of the sound. Plugin settings stay unchanged. Apply host pitch only after verification." :
                "Offline test of the current sound, without mixer effects. The test does not change the project."),theme.textDim);
            if (ui.button(L("Cancel"),form->row(25).takeRight(92),gui::ButtonStyle::Normal,!cancelled))
                session.progress.cancel.store(true);
        } else if (!session.error.empty()) {
            form->warning(L(session.error.c_str()));
        } else if (session.report) {
            const auto &report=session.applied ? *session.calibration.comparison : *session.report;
            const auto &stats=report.summary;
            const auto metric=[&](Rect tile,const char *label,std::string value,bool accent=false) {
                ui.dl().fill(tile,theme.panelInset);
                tile=tile.shrink(11,7);
                ui.label(tile.takeTop(16),L(label),theme.textDim,theme.smallFont);
                ui.label(tile.takeBottom(27),value,accent ? theme.accent : theme.textBright,accent ? 22 : 18);
            };
            const auto summary=form->row(60);
            const float w=(summary.w-18)/4;
            const auto value=[&](double cents,bool sign=true) {
                return stats.valid ? pitchTestNumber(cents,sign)+" ¢" : std::string("—");
            };
            metric(summary.takeLeft(w),"Overall RMS",value(stats.rms,false),true);
            metric(summary.cutLeft(w+6).takeLeft(w),"Lowest error",value(stats.minimum));
            metric(summary.cutLeft(2*w+12).takeLeft(w),"Highest error",value(stats.maximum));
            metric(summary.takeRight(w),"Resolved notes",pitchTestCoverage(stats));
            if (!stats.valid) form->warning(L("No stable pitch detected. Try a sustained sound without vibrato, unison or delay."));
            else if (stats.valid<stats.total) form->wrapped(L("Unresolved notes are excluded from all error statistics."),theme.yellow);
            form->spacing(4);
            const auto columns=[&](Rect row,std::span<const std::string> cells,bool heading=false) {
                const float width=row.w*.17f;
                for (std::size_t i=cells.size();i>1;--i) {
                    ui.label(row.takeRight(width).shrink(6,0),cells[i-1],heading?theme.textDim:theme.text,
                             heading ? theme.smallFont : theme.fontSize,gui::Align::Right);
                    row=row.cutRight(width);
                }
                ui.label(row.shrink(6,0),cells[0],heading ? theme.textDim : theme.textBright);
            };
            columns(form->row(20),std::array<std::string,5>{L("Tuning"),L("Resolved notes"),"RMS (¢)",L("Min (¢)"),L("Max (¢)")},true);
            std::vector<std::string> groups;
            for (const auto &group : report.groups) {
                const auto &s=group.summary;
                groups.push_back(group.name=="Just intonation" ? std::string(L("Just intonation"))+" · 5-limit" :
                                 group.name=="JI · I IV V I" ? std::string(L("Just intonation"))+" · C · I–IV–V–I" :
                                 group.name=="12 EDO · I IV V I" ? "12 EDO · C · I–IV–V–I" :
                                 group.name=="12 EDO · F#/Gb" ? "12 EDO · F#/Gb · I–IV–V–I" :
                                 group.name=="JI · F#" || group.name=="JI · Gb" ?
                                    std::string(L("Just intonation"))+" · "+(group.name=="JI · F#" ? "F#" : "Gb")+" · I–IV–V–I" : group.name);
                const auto line=form->row(22);
                if (groups.size()%2) ui.dl().fill(line,theme.panelInset);
                columns(line,std::array<std::string,5>{groups.back(),pitchTestCoverage(s),
                    s.valid?pitchTestNumber(s.rms):"—",s.valid?pitchTestNumber(s.minimum,true):"—",
                    s.valid?pitchTestNumber(s.maximum,true):"—"});
            }
            form->wrapped(L("5-limit JI uses a 12-note scale with a 2/1 period. The chord tests use direct ratios without octave folding. F# = 45/32 and Gb = 64/45 relative to C. Non-octave scales are tested separately."),theme.textDim);
            const auto &cal=session.calibration;
            const auto bendText=[](std::optional<double> cents) {
                return cents ? pitchTestNumber(*cents,true)+" ¢" : std::string("—");
            };
            if (session.pluginSnapshot) {
                using Kind=pitchTest::ResponseKind;
                using Repair=pitchTest::Repair;
                if(const auto delta=pitchTest::maximumCadenceResponseError(report)){
                    form->valueRow(L("JI shift error vs 12 EDO (maximum)"),pitchTestNumber(*delta)+" ¢");
                    if(*delta<=3 && !pitchTest::verifiedChords(report))
                        form->wrapped(L("The JI shifts follow the targets, but a sounding chord interval differs by over 3 cents. Check the patch tuning."),theme.yellow);
                }
                const auto responseText=[&](const pitchTest::BendResponse &response) {
                    return bendText(response.mean(0))+"   /   "+bendText(response.mean(1));
                };
                const auto row=form->row(25);
                ui.dl().fill(row,theme.panelInset);
                ui.label(row.shrink(6,0).takeLeft(row.w*.42f),std::string(L("Bend response"))+"    +50 / −50 ¢",theme.text);
                ui.label(row.shrink(6,0).takeRight(row.w*.58f),responseText(cal.current),
                         cal.current.matched()?theme.textBright:theme.yellow,theme.fontSize,gui::Align::Right);
                if (cal.comparison) {
                    if(cal.cacheVerified)ui.label(form->row(21),L("Cached calibration reverified for this sound"),theme.accent);
                const auto label=cal.repair==Repair::Host ? "Verified independent host pitch" :
                    cal.repair==Repair::BendOrder ? "Verified bend event order" :
                        cal.repair==Repair::NoteTuning ? "Verified VST3 note tuning route" :
                        cal.repair==Repair::PerKey ? "Verified per-key compensation" :
                        cal.repair==Repair::Mts ? "Verified MTS single-note tuning" :
                        cal.repair==Repair::Pitch79 ? "Verified MIDI 2.0 Pitch 7.9" :
                        cal.repair==Repair::None ? "Verified original route" :
                        cal.repair==Repair::Centre ? "Verified wheel centre compensation" :
                        cal.repair==Repair::Vst2Channels ? "Verified VST2 channel bends" :
                        cal.repair==Repair::MidiMpe ? "Verified CLAP input change" :
                        cal.repair==Repair::Midi2 ? "Verified MIDI 2.0 per-note pitch" :
                        cal.repair==Repair::MappedVst3 ? "Verified VST3 pitch wheel mapping" : "Verified bend scaling";
                    const auto result=form->row(23).shrink(6,0);
                    std::string verified=L(label);
                    if(cal.repair==Repair::PerKey)verified+="   "+std::to_string(std::ranges::count_if(
                        cal.proposed.keyCents,[](double c){return c!=0;}))+" / "+std::to_string(pitchTest::trimKeyCount);
                    if(cal.repair==Repair::Centre)verified+="   ±"+pitchTestNumber(cal.proposed.centreLossCents)+" ¢";
                    if(cal.repair==Repair::Scale)verified+="    ↑ ×"+pitchTestNumber(cal.proposed.up)+"   ↓ ×"+pitchTestNumber(cal.proposed.down);
                    ui.label(result.takeLeft(result.w*.53f),verified,theme.accent);
                    ui.label(result.takeRight(result.w*.47f),responseText(cal.verified),theme.textBright,theme.fontSize,gui::Align::Right);
                    const auto action=form->row(25);
                    const auto &after=cal.comparison->summary;
                    const auto comparison="RMS   "+pitchTestNumber(session.report->summary.rms)+" ¢  →  "+pitchTestNumber(after.rms)+" ¢";
                    ui.label(action.cutRight(218).shrink(6,0),comparison+"      "+L("Resolved notes")+"   "+
                             std::to_string(session.report->summary.valid)+" → "+pitchTestCoverage(after),theme.text);
                if(session.applied)ui.label(action.takeRight(216),L(cal.hostProposal ? "Host pitch active" : cal.repair==Repair::PerKey ?
                        "Per-key compensation active" : "Selected automatically"),theme.accent);
                    else apply=ui.button(L("Apply verified correction"),action.takeRight(216),gui::ButtonStyle::Accent);
                if(cal.hostProposal){
                    form->valueRow(L(cal.hostProposal->description()),std::to_string(cal.hostProposal->voices)+" "+
                        L("voices")+"   ·   "+pitchTestNumber(1000.*cal.latency/pitchTest::sampleRate)+" ms");
                    form->wrapped(L("Test latency includes the plugin and any bridge. Each note uses a separate copy, so shared effects and legato may sound different."),theme.textDim);
                }
                } else if (!cal.current.matched() && stats.valid) {
                    const auto note=cal.current.kind==Kind::Inconclusive ?
                        "No stable response to calibrate. Try a steady, single-oscillator sound." :
                        cal.current.kind==Kind::Unresponsive ?
                    "The sound did not follow pitch bends. Test host pitch in the channel settings." :
                        cal.current.kind==Kind::OnsetOnly ?
                        "New notes tune correctly, but sustained bends do not follow the target." :
                        cal.current.kind==Kind::Inconsistent ?
                        "Bend response varies by key or amount. Automatic scaling is unsafe." :
                        "No verified compensation is available for this patch.";
                    form->wrapped(L(note),theme.yellow);
                }
                if(cal.orderSensitive && !session.applied)
                    form->wrapped(L("Chord pitch was not verified in reverse attack order."),theme.yellow);
            if(cal.dynamicConflict && !session.applied)
                form->wrapped(L("Independent pitch changes on held notes could not be verified."),theme.yellow);
            if(cal.hostAttempted && !cal.hostProposal){
                form->wrapped(L("Host pitch was not verified. The current route is unchanged."),theme.yellow);
                if(!cal.hostError.empty())form->warning(cal.hostError);
            }
                if (cal.repair==Repair::Vst2Channels)
                    form->wrapped(L("Uses MIDI channels 2–16 for up to 15 notes. Check that all channels play the same patch."),theme.textDim);
                else if ((cal.shared || cal.collapsed) && !pitchTest::verifiedChords(cal.comparison ? *cal.comparison : report))
                    form->wrapped(L("Independent tuning failed on the JI chords. A single note can still bend correctly."),theme.yellow);
                else if (cal.shared && !session.applied) form->wrapped(L("Simultaneous notes share the same pitch bend."),theme.textDim);
                const auto &active=session.applied ? cal.proposed : cal.previous;
            if(!hasHostPitch(session.pluginSnapshot->pluginState) && !cal.hostProposal){
                if(active.hasKeyTrim()){
                    const auto action=form->row(25);
                    ui.label(action.cutRight(218),L("Per-key compensation active"),theme.accent);
                    clearKeys=ui.button(L("Remove per-key compensation"),action.takeRight(216));
                    form->wrapped(L("C2 to C8 at 75% velocity. Only verified keys are corrected. Retest after changing the sound."),theme.textDim);
                }else if(!session.keyWorker.empty() && (session.applied ||
                         (!cal.comparison && cal.current.matched() && !cal.shared))){
                    const auto action=form->row(25);
                    ui.label(action.cutRight(218),L("Per-key pitch compensation"),theme.textBright);
                    measureKeys=ui.button(L("Measure individual keys"),action.takeRight(216));
                    form->wrapped(L("C2 to C8 at 75% velocity. Only verified keys are corrected. Retest after changing the sound."),theme.textDim);
                }
                auto route=active;
                route.keyCents={};
                if(route!=PluginPitchAdjustment{}) {
                    const auto action=form->row(25);
                    ui.label(action.cutRight(218),L("Host pitch correction active"),theme.accent);
                    reset=ui.button(L("Reset host correction"),action.takeRight(216));
                }
            }
            if (!session.applyError.empty()) form->warning(session.applyError);
            }
            form->separator();
            form->wrapped(L("Negative means flat, positive means sharp. RMS gives larger deviations more weight."),theme.text);
            if (std::ranges::any_of(report.readings,&pitchTest::Reading::modulated))
                form->wrapped(L("* Estimated centre of a modulated sound. The instantaneous pitch varies."),theme.textDim);
            form->wrapped(L("Measured at 75% velocity before mixing. Retest after changing the sound."),theme.textDim);
            if (form->button(L(session.more ? "Hide details" : "More"))) session.more=!session.more;
            if (session.more) {
                form->spacing(5);
                if (stats.valid)
                    form->wrapped(std::string(L("All tunings"))+"    "+L("Closest to target")+"  "+value(stats.closest)+
                                  "    ·    "+L("Largest deviation")+"  "+value(stats.worst),theme.textBright);
                if (session.pluginSnapshot) {
                    form->wrapped(L("Tested on A4 and E4, relative to each key's measured pitch."),theme.textDim);
                    const auto &controls=session.applied ? cal.verifiedControls : cal.controls;
                    const auto db=[&](std::size_t i){
                        const auto &delta=controls.change[i];
                        return delta ? pitchTestNumber(*delta,true)+" dB" : std::string("—");
                    };
                    columns(form->row(21),std::array<std::string,5>{L("Level change"),L("Velocity"),"CC7","CC10 (R/L)","CC64"},true);
                    columns(form->row(21),std::array<std::string,5>{"A4 / E4",db(0),db(1),db(2),db(3)});
                    form->wrapped(L("Smaller response across two keys. CC64 measures release sound. A dash means inconclusive."),theme.textDim);
                    columns(form->row(21),std::array<std::string,5>{L("Bend response"),"+50 ¢","−50 ¢","+25 ¢","−25 ¢"},true);
                    for (std::size_t i=0;i<cal.current.probes.size();++i) {
                        const auto &v=cal.current.probes[i].cents;
                        const std::string key=i==0 ? "A4   " : "E4   ";
                        columns(form->row(21),std::array<std::string,5>{key+L("Sustained"),
                            bendText(v[0]),bendText(v[1]),bendText(v[2]),bendText(v[3])});
                        columns(form->row(21),std::array<std::string,5>{key+L("New attack"),"—","—",
                            bendText(v[4]),bendText(v[5])});
                    }
                    form->separator();
                }
                form->combo(L("Test group"),session.detailGroup,groups);
                const auto &group=report.groups.at(std::size_t(session.detailGroup));
                const auto &s=group.summary;
                if (s.valid) {
                    const auto row=form->row(55);
                    metric(row.takeLeft(w),"Mean shift",pitchTestNumber(s.bias,true)+" ¢");
                    metric(row.cutLeft(w+6).takeLeft(w),"Mean absolute error",pitchTestNumber(s.meanAbsolute)+" ¢");
                    metric(row.cutLeft(2*w+12).takeLeft(w),"95th percentile",pitchTestNumber(s.p95)+" ¢");
                    metric(row.takeRight(w),"Largest deviation",pitchTestNumber(s.worst,true)+" ¢");
                }
                columns(form->row(21),std::array<std::string,4>{L("Note"),L("Target (Hz)"),L("Measured (Hz)"),L("Error (¢)")},true);
                for (std::size_t i=0; i<group.count; ++i) {
                    const auto &reading=report.readings[group.first+i];
                    const auto line=form->row(21);
                    if (i%2==0) ui.dl().fill(line,theme.panelInset);
                    std::string state;
                    using Status=pitchTest::Reading::Status;
                    switch (reading.status) {
                    case Status::Rejected: state=L("Rejected note"); break;
                    case Status::Missing: state=L("Unresolved"); break;
                    case Status::Unstable: state=L("Unstable pitch"); break;
                    case Status::OutOfRange: state=L("Out of range"); break;
                    case Status::Measured: break;
                    }
                    const auto target=reading.status==Status::OutOfRange ? "—" : pitchTestNumber(reading.targetHz);
                    const auto label=reading.modulated ? reading.label+"  *" : reading.label;
                    columns(line,std::array<std::string,4>{label,target,state.empty()?pitchTestNumber(reading.measuredHz):"—",
                        state.empty()?pitchTestNumber(reading.cents(),true):state});
                }
                if (session.soundFont) {
                    form->heading(L("SoundFont tone controls"));
                    for (std::size_t i=0;i<sf2ToneControls.size();++i) {
                        const auto row=form->row(20);
                        if (i%2==0) ui.dl().fill(row,theme.panelInset);
                        ui.label(row.cutRight(105).shrink(6,0),L(sf2ToneControls[i].label),theme.text);
                        ui.label(row.takeRight(105).shrink(6,0),pitchTestNumber(session.soundFont->sf2Tone.values[i]),
                                 theme.textBright,theme.fontSize,gui::Align::Right);
                    }
                }
            }
        }
    }
    endDialog("pitch-test",form);
    if(session.open && measureKeys){
        try {
            const auto &source=session.pluginSnapshot.value();
            const auto found=std::ranges::find(document_.channels,source.id,&Channel::id);
            if(found==document_.channels.end())throw std::runtime_error("The test sound has changed. Try again.");
            const auto path=sf2Path(std::size_t(found-document_.channels.begin()));
            // A verified bend/transport repair can precede key calibration.
            // Use its measured output as the baseline and retain its routing.
            if(session.applied){
                auto &cal=session.calibration;
                session.report=std::move(*cal.comparison);
                cal.comparison.reset();
                cal.previous=cal.proposed;
                cal.current=cal.verified;
                cal.controls=cal.verifiedControls;
                cal.orderSensitive=false;
                cal.shared=false; // Rechecked on the isolated receiver below.
                cal.collapsed=false;
                cal.repair=pitchTest::Repair::None;
                cal.proposal.clear();
                session.applied=false;
            }
            session.applyError.clear();
            session.progress.completed.store(0);
            session.work=std::async(std::launch::async,
                [path,&source,&session,root=storageDirectory(StorageLocation::PluginCache)]{
                    return pitchTest::measureKeyTrim(session.calibration,*session.report,session.progress,
                                                     session.keyWorker,path,source.preset,source.pluginState,root);
                });
            session.total+=pitchTest::keyCalibrationCount;
            session.measuringKeys=true;
            ui.requestRedraw();
        }catch(const std::exception &e){session.applyError=L(e.what());}
    }
    if (session.open && (apply || autoApply || reset || clearKeys || rechecked)) {
        try {
            static constexpr auto stale="The sound has changed. Test it again before applying.";
            const auto &id=session.pluginSnapshot.value().id;
            const auto found=std::ranges::find(document_.channels,id,&Channel::id);
            const auto index=std::size_t(found-document_.channels.begin());
            if (!pitchTestReady(index)) throw std::runtime_error(stale);
            const auto action=clearKeys ? ManualPitch::ClearKeys : reset ? ManualPitch::Reset : ManualPitch::Apply;
            withPitchSnapshot(index,[this,index,owner=pluginPitchSession_,id,action,rechecked] {
                if (pluginPitchSession_!=owner || !owner->open || owner->progress.cancel.load()) return;
                auto &target=*owner;
                try {
                    const auto &source=target.pluginSnapshot.value();
                    if (!pitchTestReady(index) || source.id!=id || document_.channels[index].id!=id)
                        throw std::runtime_error(stale);
                    const auto &current=document_.channels[index];
                    const auto &calibration=target.calibration;
                    auto state=action==ManualPitch::Reset ? pluginStateWithoutPitchAdjustment(source.pluginState) : calibration.proposal;
                    if (action==ManualPitch::ClearKeys) {
                        auto route=pluginPitchAdjustment(source.pluginState);
                        route.keyCents={};
                        state=pluginStateWithPitchAdjustment(source.pluginState,route);
                    }
                    if (state.empty()) throw std::runtime_error("Missing plugin snapshot");
                    if (!sameInstrumentSource(current,source)) {
                        auto descriptor=source;
                        descriptor.pluginState=current.pluginState;
                        if (!sameInstrumentSource(current,descriptor)) throw std::runtime_error(stale);
                        auto fresh=pitchCandidateForPatch(source.pluginState,current.pluginState,state);
                        if (!fresh) throw std::runtime_error(stale);
                        state=std::move(*fresh);
                        // An opaque change can be an unreported wavetable edit. Check
                        // the actual sound again, keeping the editor closed during
                        // verification. Reset only removes the host's own correction.
                        if (action==ManualPitch::Apply && !rechecked) {
                            const auto worker=offlinePluginWorkerExecutable();
                            if (worker.empty()) throw std::runtime_error(stale);
                            engine_.instrument(index)->hideEditor();
                            target.progress.completed.store(0);
                            target.applyError.clear();
                            target.work=std::async(std::launch::async,
                                [worker,path=sf2Path(index),preset=current.preset,state=std::move(state),
                                 &progress=target.progress,&baseline=*target.report,&calibration]() {
                                    const auto open=[&]{
                                        if (progress.cancel.load()) throw pitchTest::Cancelled{};
                                        auto plugin=makeRemotePlugin(worker,path,pitchTest::sampleRate,preset,state);
                                        pitchTest::prepareMeasurementReceiver(*plugin);
                                        return plugin;
                                    };
                                    const bool perKey=calibration.repair==pitchTest::Repair::PerKey;
                                    if(perKey){
                                        auto check=open();
                                        if(check->usesSharedMidiPitchBend() || check->usesGlobalPitchBendOnly() ||
                                           pitchTest::verifiedTrims(*check,progress,calibration.proposed,0)!=calibration.proposed)
                                            throw std::runtime_error("The sound has changed. Test it again before applying.");
                                        check->stopProcessing();
                                    }
                                    auto plugin=open();
                                    const auto response=pitchTest::probeResponse(*plugin,progress);
                                    const bool host=calibration.repair==pitchTest::Repair::Host;
                                    if (host || perKey || pitchTest::centresPreserved(calibration.current,response))
                                        if (auto verified=pitchTest::verifyPitchRepair(*plugin,baseline,progress,
                                                                                     calibration.repair,response,true,
                                                                                     perKey ? pitchTest::keyVerificationCount : 0,
                                                                                     &calibration.controls))
                                            if(host || perKey || pitchTest::preferMeasuredRoute(baseline,*verified,
                                                                                              calibration.current.matched() && !calibration.orderSensitive))
                                                return std::move(*verified);
                                    throw std::runtime_error("The sound has changed. Test it again before applying.");
                                });
                            if(calibration.repair==pitchTest::Repair::PerKey)target.total+=pitchTest::keyVerificationCount;
                            target.rechecking=true;
                            if(g_)g().requestRedraw();
                            return;
                        }
                    }
                    requestManualPitchRoute(index,std::move(state),action);
                } catch (const std::exception &e) {
                    target.applyError=L(e.what());
                    status_=target.applyError;
                }
            });
        } catch (const std::exception &e) {
            session.applyError=L(e.what());
            status_=session.applyError;
        }
    }
    if (!session.open) session.progress.cancel.store(true);
    if (session.work.valid()) ui.requestRedraw(.08);
}

void AppShell::installPitchRoute(std::size_t index,const std::string &state,
        std::unique_ptr<IInstrument> replacement,const std::string *automaticOrigin,const std::string *manualOrigin){
    const double rate=device_?device_->sampleRate():pitchTest::sampleRate;
    const auto bridge=device_?device_->pluginBridgeFrames():512;
    const auto worker=pluginWorkerExecutable();
    // Prepare with the actual device and isolation settings before committing
    // history. The verified 48 kHz test copy is never used for playback.
    if(!replacement){
        const auto &ch=document_.channels.at(index);
        auto path=pathFromUtf8(ch.asset);
        if(path.is_relative())path=base_/path;
        replacement=worker.empty()?makePlaybackPlugin(path,rate,ch.preset,state,bridge):
            makeRemotePlugin(worker,path,rate,ch.preset,state,bridge);
    }
    if(activeHostPitch(*replacement)!=pluginHostPitch(state))
        throw std::runtime_error("The plugin did not restore the requested host pitch mode.");
    // Keep unrelated receivers (including their editor state) in the graph.
    // The engine revalidates each loan and rolls it back on failure.
    std::vector<InitialGraphPlugin> loans;
    PatternPluginSync watched;
    bool needCapture=false;
    const bool unchanged=panelCommits_.empty() && canRetainOnInsert(rate,bridge) &&
        AudioEngine::sameStoppedPlaybackGraph(*preparedDocument_,document_) &&
        std::ranges::none_of(document_.channels,[&](const auto &c){
            return isPluginKind(c.kind) && hasPluginInputHistory(c);
        });
    const auto retain=[&](const std::string &id,bool plugin){
        auto *sibling=unchanged && plugin ? engine_.retainedPitchSibling(document_,id,base_,worker) : nullptr;
        auto *other=sibling?sibling:engine_.retainedInsertSource(document_,id,base_,worker);
        if(!other){needCapture|=plugin;return;}
        loans.push_back({id,{}});
        loans.back().pitchSibling=sibling;
        if(pendingPatternSync_.contains(other))watched.insert(other);
    };
    for(std::size_t i=0;i<document_.channels.size();++i){
        const auto &other=document_.channels[i];
        if(i!=index && (isPluginKind(other.kind) || other.kind=="sf2"))
            retain(other.id,isPluginKind(other.kind));
    }
    for(const auto &bus:document_.mixer)for(const auto &effect:bus.effects)
        if(effect.enabled)retain(effect.id,true);
    if(needCapture){
        // capturePluginStates can update descriptors. Recheck eligibility
        // instead of submitting a stale exact token to prepare().
        capturePluginStates();
        for(auto &entry:loans)if(entry.pitchSibling &&
            engine_.retainedPitchSibling(document_,entry.id,base_,worker)!=entry.pitchSibling){
            watched.dirty.erase(entry.pitchSibling);
            entry.pitchSibling=nullptr;
        }
    }
    const auto &ch=document_.channels.at(index);
    auto before=document_;
    if(automaticOrigin)before.channels[index].pluginState=*automaticOrigin;
    else if(manualOrigin)before.channels[index].pluginState=*manualOrigin;
    const auto previous=preparedDocument_;
    if(auto *outgoing=engine_.instrument(index))outgoing->hideEditor();
    document_.channels[index].pluginState=state;
    document_.channels[index].autoPluginPitch=automaticOrigin!=nullptr;
    try{
        PluginWorkerAudioClient::GraphExitScope deferWorkerExits;
        RetiringPlugins retired;
        prepareMainAudio(rate,bridge,{ch.id,std::move(replacement),state},loans,nullptr,&retired);
        for(auto &old:retired)nativeSourceStaging_.retire(std::move(old));
        pendingPatternSync_=std::move(watched);
    }catch(...){
        document_.channels[index]=std::move(before.channels[index]);
        preparedDocument_=previous;
        throw;
    }
    if(!automaticOrigin)cancelAutoPitch(ch.id);
    changed(before);
    pluginStateUnsaved_=true;
}

bool AppShell::parameterSlider(const PluginParameterDisplay &display,IInstrument &plugin,
        const PluginParameter &parameter,Rect slider,bool live,bool processing,bool canAutomate,
        bool &automate,double &value,std::size_t track,std::size_t slot){
    const auto id=g().id("value");
    const bool instrument=slot==SIZE_MAX;
    const bool takeTarget=pluginTake_ && eqTakeBus_==SIZE_MAX &&
        (instrument ? pluginTakeBus_==SIZE_MAX && track==pluginTakeChannel_ :
                      pluginTakeBus_==track && pluginTakeSlot_==slot);
    const bool recording=takeTarget && processing && !pluginTakeOutput_;
    // A cold parameter page or native modal may span the entire release.
    // Keep an existing gesture alive without starting one from stale data.
    bool finishing=!display.fresh && !parameter.readOnly && !pluginLoopFinalizing_ &&
        (g().isActive(id) || g().focused()==id) && (!processing || plugin.supportsLiveParameter(parameter.id)) &&
        (!takeTarget || (recording && !pluginTake_->failed() && pluginTake_->armedParameter(parameter.id)));
    const auto same=[&](const auto &c){
        return c.track==track && c.slot==slot && c.parameter==parameter.id;
    };
    if(finishing){
        auto prior=std::ranges::find_if(panelCommits_,same);
        if(prior!=panelCommits_.end() && (prior->kind==PanelCommit::Manual || prior->kind==PanelCommit::Monitor) &&
           !prior->lifetime.expired())
            value=prior->value;
    }
#ifdef _WIN64
    // Even a newly delivered page can predate the previous live write.
    // Compare against the last drag sample so moving back to the displayed
    // starting value still writes and records the return movement.
    const bool dragging=g().isActive(id);
    if(dragging && panelDrag_){
        auto *owner=dynamic_cast<DirectPluginOwner *>(&plugin);
        if(!owner || !same(*panelDrag_) || owner->lifetime().lock()!=panelDrag_->lifetime.lock())
            live=finishing=false; // The replacement can reuse the same widget ID.
        else value=panelDrag_->value;
    }
    const double before=value;
#endif
    const bool edited=g().slider("value",slider,value,0,1,"%.3f",live || finishing,false,
        {pluginTake_ || !live ? std::nullopt : parameter.defaultValue,canAutomate?&automate:nullptr,false,{},!processing,processing});
#ifdef _WIN64
    if(dragging!=g().isActive(id))panelDrag_.reset();
    if(g().isActive(id) && (!dragging || edited) && (live || finishing))
        if(auto *owner=dynamic_cast<DirectPluginOwner *>(&plugin))
            panelDrag_=PanelCommit{owner->lifetime(),track,slot,parameter.id,edited?value:before};
    if(!edited || (!live && !finishing))return false;
    std::erase_if(panelCommits_,same);
    if(finishing){
        if(auto *owner=dynamic_cast<DirectPluginOwner *>(&plugin)){
            // Capture the event before this frame's End. Only monitoring may
            // be deferred. A past Touch must never be replayed over a curve.
            if(recording){
                if(instrument)capturePluginAutomation(track,PluginEditKind::Value,parameter.id,value);
                else if(!captureEffectAutomation(track,slot,PluginEditKind::Value,parameter.id,value))return false;
                if(pluginTake_->failed() || pluginTake_->readsParameter(parameter.id))return false;
            }
            panelCommits_.push_back({owner->lifetime(),track,slot,parameter.id,value,
                                     recording?PanelCommit::Monitor:PanelCommit::Manual});
        }
    }
#endif
    return edited && live;
}
bool AppShell::panelCommitPending(const IInstrument &plugin) const{
#ifdef _WIN64
    if(!panelCommits_.empty())if(auto *owner=dynamic_cast<const DirectPluginOwner *>(&plugin)){
        const auto life=owner->lifetime().lock();
        return std::ranges::any_of(panelCommits_,[&](const PanelCommit &c){return c.lifetime.lock()==life;});
    }
#endif
    return false;
}
bool AppShell::takeRestorePending() const noexcept {
    return std::ranges::any_of(panelCommits_,[](const auto &c){return c.kind==PanelCommit::FinalRestore;});
}
bool AppShell::pollPanelCommits([[maybe_unused]] std::optional<bool> finishingStopped){
    bool ok=true;
#ifdef _WIN64
    if(panelCommits_.empty())return true;
    // During Stop/Pause playing_ still describes the outgoing callback.
    // Only flush this take's restores here, never a different slider.
    const bool stopped=finishingStopped.value_or(!playing_ && !enginePreviewing_ && !inputRunning_);
    DirectEditorFrame frame;
    IInstrument *interrupted=nullptr;
    PluginEditEvent firstEdit;
    // One parameter page per receiver per frame. Don't let another
    // consumer reset a hidden-ID request before its response arrives.
    std::vector<DirectPluginOwner *> polled;
    std::erase_if(panelCommits_,[&](PanelCommit &c){
        const bool restoring=c.kind==PanelCommit::FinalRestore;
        if(interrupted || (finishingStopped && !restoring))return false;
        const bool instrument=c.slot==SIZE_MAX;
        // PAT may borrow or return this receiver between release and commit.
        const bool borrowed=instrument && usingProjectSource(c.track);
        auto *source=borrowed ? auditionEngine_.instrument(c.track) :
                     instrument ? engine_.instrument(c.track) : engine_.effect(c.track,c.slot);
        auto *owner=dynamic_cast<DirectPluginOwner *>(source);
        if(!owner || c.lifetime.expired() || c.lifetime.lock()!=owner->lifetime().lock())return true;
        const bool recording=c.kind==PanelCommit::Monitor || c.kind==PanelCommit::Restore;
        if(recording && !pluginTake_)return true;
        if(c.kind==PanelCommit::Monitor && (pluginTake_->failed() || pluginTake_->readsParameter(c.parameter)))return true;
        if(std::ranges::find(polled,owner)!=polled.end())return false;
        try{
            if(restoring){
                // Test for native input and write in the same dispatch. A
                // separate readiness check can race a new native modal loop.
                const bool canFlush=stopped && !borrowed && (!device_ || !device_->running());
                bool ready=false,accepted=false;
                frame.poll([&]{ready=owner->controlThread().pollEditor([&]{
                    if(source->popPluginEdit(firstEdit)){interrupted=source;return;}
                    accepted=applyTakeRestore(*source,c,stopped);
                    if(accepted || !canFlush)return;
                    // A stopped processor cannot drain the bounded edit queue.
                    // Skip VST2, whose default flush captures a whole preset.
                    const auto kind=instrument ? std::string_view(document_.channels.at(c.track).kind) :
                        pluginFileKind(pathFromUtf8(document_.mixer.at(c.track).effects.at(c.slot).asset));
                    if(kind!="clap" && kind!="vst3")return;
                    source->flushRestoredParameterEdits();
                    // A flush can publish a newer native edit of this control.
                    if(source->popPluginEdit(firstEdit)){interrupted=source;return;}
                    accepted=applyTakeRestore(*source,c,stopped);
                });});
                if(!ready){polled.push_back(owner);return false;}
                if(interrupted)return false;
                if(!accepted)throw std::runtime_error(instrument?"Plugin control queue full or parameter unavailable":
                                                                  "Cannot restore the manual effect parameter");
                return true;
            }
            polled.push_back(owner);
            if(c.kind==PanelCommit::Restore){
                return !pluginTake_->effectEditPending(c.parameter) ||
                       (!pluginTake_->failed() && !pluginTake_->readsParameter(c.parameter)) ||
                       releaseTakeEffect(c.parameter);
            }
            const bool processing=playing_ || enginePreviewing_ || borrowed;
            const PluginParameterDisplay display(*source,processing,[&](auto id){return id==c.parameter;});
            if(!display.fresh)return false;
            const auto it=std::ranges::find(display.values,c.parameter,&PluginParameter::id);
            if(it==display.values.end() || it->readOnly || (processing && !source->supportsLiveParameter(c.parameter)))
                throw std::runtime_error("Plugin control queue full or parameter unavailable");
            if(instrument){
                applyInstrumentParameter(c.track,source,*it,c.value,processing);
            }else{
                // Match the mixer when another insert owns the current take.
                const bool liveMixerEdit=playing_ && (recording || (!pluginTake_ && !pluginLoopPreview_));
                const auto idle=processing ? std::optional<double>{} : source->applyProjectParameter(c.parameter,c.value);
                const bool accepted=!processing ? idle.has_value() :
                    liveMixerEdit ? engine_.editLiveEffectParameter(c.track,c.slot,*it,c.value,recording) :
                                    source->setLiveParameter(c.parameter,c.value);
                if(!accepted)throw std::runtime_error("Plugin control queue full or parameter unavailable");
                if(!liveMixerEdit && !recording)
                    engine_.rememberEffectManualParameter(c.track,c.slot,c.parameter,idle.value_or(c.value));
                rememberEffectTweak(c.track,c.slot,c.parameter,idle.value_or(c.value));
                pendingPatternSync_.insert(source);
                pluginStateUnsaved_=true;
            }
        }catch(const std::exception &e){
            // Allow a transient queue refusal to recover. Never report a
            // successful snapshot if the same poll rejected the release.
            status_=e.what();
            ok=false;
            if(++c.failures<3)return false;
            if(restoring){
                pendingMonitor_=PendingMonitor::None;
                status_=std::string(L("Plugin parameters"))+" #"+std::to_string(c.parameter)+" — "+L(e.what());
            }
            if(recording)pluginTake_->invalidate();
            else pluginStateUnsaved_=true;
        }
        return true;
    });
    // The GUI consumes native edits, including controls that supersede
    // a restore. Do this after the vector traversal, as it can erase work.
    if(interrupted)pluginAutomationTick(false,interrupted,firstEdit);
#endif
    return ok && panelCommits_.empty();
}
void AppShell::applyInstrumentParameter(std::size_t index,IInstrument *plugin,
        const PluginParameter &parameter,double value,bool processing){
    const auto &channel=document_.channels.at(index);
    const bool busy=bool(pluginTake_) || bool(recorder_) || bool(midiTake_) || exportFuture_.valid();
    if(deferredOscillatorChoice(channel,parameter,value) && !playing_ && !auditioning_ &&
       !paused_ && !busy && !keyboardId_ && !midiMonitoring() && !inputSession_ && !latencyProbe_ &&
       !remoteEditorVisible(*plugin) && openingPluginEditors_.empty() &&
       !hasPluginInputHistory(channel) && !engine_.hasPreparedProgramSource(index)){
        const bool resume=device_ && device_->running();
        if(resume && !device_->stop())throw std::runtime_error("Audio stop failed; check device connection.");
        try{
            plugin->setParameter(parameter.id,value);
            if(!plugin->logicalVoices()){
                const auto state=plugin->saveState();
                if(!state.empty())plugin->loadState(state);
            }
        }catch(...){if(resume)device_->start();throw;}
        if(resume)device_->start();
    } else if(processing) {
        if(!plugin->setLiveParameter(parameter.id,value))
            throw std::runtime_error("Plugin control queue full or parameter unavailable");
    } else if(const auto accepted=plugin->applyProjectParameter(parameter.id,value))value=*accepted;
    else throw std::runtime_error("Plugin control queue full or parameter unavailable");
    pluginStateUnsaved_ = true;
    pendingPatternSync_.insert(plugin);
    pluginPitchEdited(index);
    if(!forwardPluginInputParameter(index,parameter.id,value)){
        status_="Plugin control queue full or parameter unavailable";
        if(pluginTake_)pluginTake_->invalidate();
    }
}
void AppShell::pluginPanel(Form &f) {
    const auto &channel = document_.channels[channelIndex_];
    auto &draft = channelSettingsState();
    if(!isPluginKind(channel.kind))return;
    const auto &t = g().theme();
    // Never expose the outgoing instance as the newly selected plugin.
    if((playbackCompileTicket_ || engine_.playbackUpdatePending() || !playbackCompileError_.empty()) && !engine_.sourceMatches(channelIndex_, channel)) {
        f.wrapped(L("Preparing replacement plugin; original sound continues."), t.textDim);
        return;
    }
    auto *plugin = usingProjectSource(channelIndex_)?auditionEngine_.instrument(channelIndex_):
        (playing_ || enginePreviewing_ || (isolatePlugins_ && preparedDocument_)) ? engine_.instrument(channelIndex_) : nullptr;
    if(playing_ && plugin && engine_.renderInstrument(channelIndex_)!=plugin)
        f.wrapped(L("Project preset editor. Stop and prepare playback again to hear source edits."),t.textDim);
    if (pluginEditorIssueChannel_ == channel.id && !pluginEditorIssue_.empty())
        f.warning(pluginEditorIssue_);
    const bool busy = bool(pluginTake_) || bool(recorder_) || bool(midiTake_) || exportFuture_.valid();
    if(draft.pluginPage==2){
        f.heading(L("Output routing"));
        if(channel.kind=="clap"){
            f.pushDisabled(busy || playing_ || paused_ || auditioning_ || bool(pendingProgramSelection_));
            if(!plugin){
                if(f.smallButton(L("Show plugin audio layouts"))){
                    try{ensurePluginPreview();}catch(const std::exception &error){status_=error.what();}
                    f.popDisabled();return;
                }
            }else if(const auto layouts=plugin->audioConfigurations();layouts.size()>1){
                const auto active=plugin->audioConfiguration();
                const auto current=std::find_if(layouts.begin(),layouts.end(),[&](const auto &layout){return active==layout.id;});
                std::optional<std::uint32_t> selection;
                if(f.beginCombo(L("Plugin audio layout"),current==layouts.end()?std::string(L("Plugin default")):current->name)){
                    for(const auto &layout:layouts){
                        gui::Gui::Scope scope(g(),std::uint64_t(layout.id));
                        if(f.option(layout.name,active==layout.id))selection=layout.id;
                    }
                    f.endCombo();
                }
                if(selection && active!=*selection){
                    f.popDisabled();
                    try{applyClapOutput(*selection);}catch(const std::exception &error){status_=error.what();}
                    return;
                }
            }
            f.popDisabled();
        }
        // ----- output routing
        f.pushDisabled(busy);
        bool separateOutputs = !channel.pluginOutputRoutes.empty();
        if(f.checkbox(L("Separate plugin outputs"), separateOutputs)) {
            try {
                auto before = document_;
                std::vector<int> routes;
                std::vector<std::uint32_t> outputIds;
                if(separateOutputs) {
                    if(!plugin) {ensurePluginPreview();plugin = engine_.instrument(channelIndex_);}
                    const auto *loaded=playing_?engine_.renderInstrument(channelIndex_):plugin;
                    if(!loaded || loaded->outputBusCount() < 1 || loaded->outputBusCount() > 32)throw std::runtime_error("Unsupported plugin output layout");
                    routes.assign(loaded->outputBusCount(), channel.mixer);
                    const auto ports = loaded->outputBusInfo();
                    if(channel.kind == "clap" && ports.size() == routes.size() && std::all_of(ports.begin(), ports.end(), [](const auto &port) {return port.stableId;}))
                        for(const auto &port : ports)outputIds.push_back(port.id);
                }
                if(!playing_)stop();
                document_.channels[channelIndex_].pluginOutputRoutes = std::move(routes);
                document_.channels[channelIndex_].pluginOutputIds = std::move(outputIds);
                document_.channels[channelIndex_].vst3OutputIdentities.clear();
                changed(before);
            } catch(const std::exception &e) {status_ = e.what();}
            f.popDisabled();
            return;
        }
        auto reconcile = [&](bool removeMissing) {
            try {
                auto before = document_;
                const auto *loaded=playing_?engine_.renderInstrument(channelIndex_):nullptr;
                if(!playing_){
                    stop();
                    preparedDocument_.reset();
                    ensurePluginPreview();
                    loaded=engine_.instrument(channelIndex_);
                }
                if(!loaded)throw std::runtime_error("Plugin output layout unavailable");
                const auto updated = reconcileOutputPorts(document_.channels[channelIndex_], loaded->outputBusInfo(), removeMissing);
                if(updated != document_.channels[channelIndex_]) {document_.channels[channelIndex_] = updated;changed(before);}
            } catch(const std::exception &e) {status_ = e.what();}
        };
        if(separateOutputs && !channel.pluginOutputIds.empty()) {
            if(f.smallButton(L("Refresh output ports"))) {reconcile(false);f.popDisabled();return;}
            f.sameLine();
            if(f.smallButton(L("Remove missing output routes"))) {reconcile(true);f.popDisabled();return;}
        }
        if(separateOutputs) {
            const auto *playback = playing_ ? engine_.renderInstrument(channelIndex_) : nullptr;
            const auto missingOutputs = playback ? playback->missingOutputBusMask() : 0u;
            const auto additions=playback && playback->unassignedOutputBusMask() ?
                playback->unassignedOutputBusInfo() : std::vector<PluginOutputBus>{};
            const auto portInfo = plugin ? plugin->outputBusInfo() : std::vector<PluginOutputBus>{};
            auto routeName = [&](int target) {
                return target < 0 ? std::string(L("Disabled")) : target == 0 ? std::string(L("Master")) : std::string(L("Insert")) + " " + std::to_string(target);
            };
            for(std::size_t output=0;output<additions.size();++output){
                const auto &port=additions[output];
                if(channel.kind!="vst3" || port.name.empty())continue;
                const auto identity=vst3OutputIdentity(port);
                if(std::find(channel.vst3OutputIdentities.begin(),channel.vst3OutputIdentities.end(),identity)!=channel.vst3OutputIdentities.end())
                    continue;
                gui::Gui::Scope scope(g(),std::uint64_t(32+output));
                if(!f.beginCombo(port.name+"##new-output",L("Unassigned")))continue;
                std::optional<int> chosen;
                for(int target=0;target<int(document_.mixer.size());++target){
                    gui::Gui::Scope targetScope(g(),std::uint64_t(target));
                    if(f.option(routeName(target),false))chosen=target;
                }
                f.endCombo();
                if(chosen){
                    try{
                        auto next=assignVst3OutputRoute(channel,playback->outputBusInfo(),additions,output,*chosen);
                        auto before=document_;
                        document_.channels[channelIndex_]=std::move(next);
                        changed(before);
                    }catch(const std::exception &e){status_=e.what();}
                    f.popDisabled();
                    return;
                }
            }
            for(std::size_t output = 0; output < channel.pluginOutputRoutes.size(); ++output) {
                gui::Gui::Scope scope(g(), std::uint64_t(output));
                const int route = channel.pluginOutputRoutes[output];
                std::string portName;
                if(!channel.pluginOutputIds.empty()) {
                    const auto id = channel.pluginOutputIds[output];
                    const auto found = std::find_if(portInfo.begin(), portInfo.end(), [&](const auto &port) {return port.stableId && port.id == id;});
                    portName = found == portInfo.end() ? "ID " + std::to_string(id) : found->name;
                } else if(!channel.vst3OutputIdentities.empty()){
                    portName=channel.vst3OutputIdentities[output].name;
                } else if(output < portInfo.size())portName = portInfo[output].name;
                bool missing=output < 32 && (missingOutputs & (std::uint32_t(1) << output));
                if(!channel.vst3OutputIdentities.empty() && playback){
                    const auto &identity=channel.vst3OutputIdentities[output];
                    const auto found=std::find_if(portInfo.begin(),portInfo.end(),[&](const auto &port){
                        return vst3OutputIdentity(port)==identity;
                    });
                    const auto ordinal=std::size_t(found-portInfo.begin());
                    missing=found==portInfo.end() || (ordinal<32 && (missingOutputs & (std::uint32_t(1)<<ordinal)));
                    if(std::any_of(additions.begin(),additions.end(),[&](const auto &port){return vst3OutputIdentity(port)==identity;})){
                        missing=false;

                    }
                }
                if(missing)portName += (portName.empty() ? "" : " / ") + std::string(L("Missing plugin output"));
                const auto label = std::string(L("Output")) + " " + std::to_string(output + 1) + (portName.empty() ? "" : " \xc2\xb7 " + portName) + "##route";
                bool modified = false;
                if(f.beginCombo(label, routeName(route))) {
                    for(int target = -1; target < int(document_.mixer.size()); ++target) {
                        gui::Gui::Scope targetScope(g(), std::uint64_t(target + 1));
                        if(f.option(routeName(target), route == target)) {
                            auto before = document_;
                            document_.channels[channelIndex_].pluginOutputRoutes[output] = target;
                            changed(before);
                            modified = true;
                        }
                    }
                    f.endCombo();
                }
                if(modified) {f.popDisabled();return;}
            }
        }
        f.popDisabled();
        return;
    }
    if(draft.pluginPage==1){
        f.heading(L("Pitch and MPE"));
        const auto *sounding=plugin ? plugin : engine_.sourceMatches(channelIndex_,channel)?engine_.instrument(channelIndex_):nullptr;
        std::optional<HostPitchConfig> activePitch;
        try{activePitch=sounding ? activeHostPitch(*sounding) : pluginHostPitch(channel.pluginState);}
        catch(const std::exception &e){f.warning(e.what());return;}
        const int currentMode=activePitch ? (activePitch->mode==HostPitchMode::KeepTime ? 2:1) : 0;
        const int currentVoices=activePitch?int(activePitch->voices):8;
        if(draft.lastPitchMode!=currentMode || draft.lastPitchVoices!=currentVoices){
            draft.pitchMode=draft.lastPitchMode=currentMode;
            draft.pitchVoices=draft.lastPitchVoices=currentVoices;
        }
        const bool ready=pitchTestReady(channelIndex_) && !busy;
        f.pushDisabled(!ready);
        f.combo(L("Per-note tuning"),draft.pitchMode,
            {L("Plugin native"),L("Host pitch · Low latency"),L("Host pitch · Preserve duration")});
        if(draft.pitchMode){
            f.integer(L("Realtime voices"),draft.pitchVoices,1,int(HostPitchConfig::maxRealtimeVoices));
            f.wrapped(L(draft.pitchMode==1?
                "Resampling also changes envelopes and echoes. Each voice needs a plugin copy." :
                "Keeps envelope and echo timing. Adds latency and uses more CPU."),t.textDim);
        }
        const bool switching=draft.pitchMode!=currentMode || (draft.pitchMode && draft.pitchVoices!=currentVoices);
        const bool select=switching && f.button(L(draft.pitchMode ? "Test selected tuning" : "Restore plugin tuning"),gui::ButtonStyle::Accent);
        f.popDisabled();
        if(select){
            if(draft.pitchMode)startPitchTest(channelIndex_,draft.pitchMode,unsigned(draft.pitchVoices));
            else try{
                const auto index=channelIndex_;
                withPitchSnapshot(index,[this,index,id=channel.id,kind=channel.kind,asset=channel.asset,preset=channel.preset] {
                    try {
                        const auto &current=document_.channels.at(index);
                        if(!pitchTestReady(index) || current.id!=id || current.kind!=kind ||
                           current.asset!=asset || current.preset!=preset)
                            throw std::runtime_error("The test sound has changed. Try again.");
                        requestManualPitchRoute(index,pluginStateWithHostPitch(current.pluginState,{}),ManualPitch::Restore);
                    }catch(const std::exception &e){status_=e.what();}
                });
            }catch(const std::exception &e){status_=e.what();}
            return;
        }
        if(playing_ || paused_)f.dim(L("Stop playback before changing the tuning mode."));
        if(activePitch || switching){
            std::string route=L(activePitch?activePitch->description():"Plugin native");
            if(sounding){
                route+="   ·   "+pitchTestNumber(sounding->latencyFrames()*1000./(device_?device_->sampleRate():48000))+" ms";
                const auto stats=hostPitchStats(*sounding);
                if(stats.stolen || stats.rejected || stats.faults)
                    f.warning(std::string(L("Stolen / rejected / errors"))+"  "+std::to_string(stats.stolen)+" / "+
                        std::to_string(stats.rejected)+" / "+std::to_string(stats.faults));
            }
            f.valueRow(L("Active route"),route);
            if(activePitch && (!autoPluginPitch_ || !channel.autoPluginPitch))
                f.dim(L("Retest after changing the preset or its tuning."));
        }
        if(autoPluginPitch_ && channel.autoPluginPitch)f.dim(L("Auto tuning follows this sound."));
        if(plugin){
            if(!activePitch && plugin->usesGlobalPitchBendOnly())
                f.wrapped(L("Ordinary MIDI notes available in 12-tone equal temperament. Pitch bend is disabled for this plugin build."),t.textDim);
            else if(!activePitch)
                f.wrapped(L(plugin->pitchSupport()),t.textDim);
            if(plugin->usesSharedMidiPitchBend())
                f.wrapped(L("A held note keeps its last playable pitch when its bend conflicts with another voice or exceeds the range."),t.textDim);
            if (const auto *receiver=dynamic_cast<const PluginPitchReceiver *>(plugin);
                !activePitch && (!autoPluginPitch_ || !channel.autoPluginPitch) && receiver && receiver->pitchAdjustment()!=PluginPitchAdjustment{})
                f.wrapped(L("Host correction active. Retest after changing presets or the bend range."),t.accent);
        }
        if(channel.kind=="clap" && !activePitch){
            try{
                if (draft.mpeState != channel.pluginState) {
                    draft.mpeSaved = pluginMpeOutputState(channel.pluginState).value_or(MpeOutputConfig{});
                    draft.mpeDraft = draft.mpeSaved;
                    draft.mpeState = channel.pluginState;
                }
                f.heading(L("MPE output"));
                f.wrapped(L("Each instrument uses one MPE zone. Automatic mode follows an explicit MPE preference on the selected port."),t.textDim);
                f.wrapped(L("MPE pitch bend is quantized; smaller bend ranges improve pitch resolution."),t.textDim);
                if(draft.mpeDraft.useMidiMpe || (plugin && plugin->supportsMpeMasterPitch()))
                    f.dim(L("Held notes keep their last playable pitch when the bend goes out of range."));
                f.pushDisabled(busy || playing_ || paused_ || auditioning_ || bool(pendingProgramSelection_));
                int zone=draft.mpeDraft.upper?1:0,members=int(draft.mpeDraft.members),bend=int(draft.mpeDraft.bendSemitones);
                f.combo(L("MPE zone"),zone,{L("Lower zone (manager 1)"),L("Upper zone (manager 16)")});
                f.integer(L("MPE member channels"),members,1,15);f.integer(L("Bend range (st)"),bend,1,96);
                bool useMidiMpe=draft.mpeDraft.useMidiMpe;
                f.checkbox(L("Use MIDI-MPE for notes"),useMidiMpe);
                if(useMidiMpe)f.dim(L("If the plugin has its own MPE switch, enable it and match its bend range."));
                draft.mpeDraft={zone==1,unsigned(members),unsigned(bend),useMidiMpe};
                f.pushDisabled(draft.mpeDraft==draft.mpeSaved);
                if(f.button(L("Apply MPE output"))){f.popDisabled();f.popDisabled();try{applyClapOutput(draft.mpeDraft);}catch(const std::exception &e){status_=e.what();}return;}
                f.popDisabled();f.popDisabled();
                if(playing_ || paused_ || auditioning_)f.dim(L("Stop playback before changing MPE output."));
            }catch(const std::exception &e){f.warning(e.what());}
        }
        if(!plugin) {
            f.dim(L("Play or open the plugin to show its parameters."));
            return;
        }
        const auto expressionStatus = [&](bool supported) {
            return L(supported ? "Declared available" : "Unavailable");
        };
        const auto expression = std::string(L("Per-note pressure")) + "  " +
            expressionStatus(plugin->supportsPressure()) + "   /   " +
            L("Per-note brightness") + "  " + expressionStatus(plugin->supportsBrightness()) + "   /   " +
            L("Per-note pan") + "  " + expressionStatus(plugin->supportsNotePan());
        f.wrapped(expression, t.textDim);
        return;
    }
    if(!plugin && draft.pluginPage==3 && preparedDocument_ && engine_.sourceMatches(channelIndex_,channel))
        plugin=engine_.instrument(channelIndex_);
    if(!plugin) {
        f.dim(L("Play or open the plugin to show its parameters."));
        return;
    }
    if(draft.pluginPage==0){
        f.heading(L("Plugin programs"));
        if(pendingProgramSelection_){
            f.wrapped(L("Preparing plugin program; original preset retained."),t.textDim);
            if(f.button(L("Cancel program preparation")))pendingProgramSelection_->job->cancel();
        }
        const auto programs=plugin->midiProgramCapabilities();
        f.integer(L("Program MIDI channel"),draft.programChannel,1,16);
        const auto count=programs.counts[std::clamp(draft.programChannel,1,16)-1];
        f.checkbox(L("Send Bank Select"),draft.selectBank);
        const auto controls=plugin->midiCCCapabilities();
        const auto sourceChannel=unsigned(std::clamp(draft.programChannel,1,16)-1);
        const bool bankSupported=controls.supports(sourceChannel,0) && controls.supports(sourceChannel,32);
        if(draft.selectBank){
            f.integer(L("Bank MSB (CC0)"),draft.bankMsb,0,127);
            f.integer(L("Bank LSB (CC32)"),draft.bankLsb,0,127);
            f.wrapped(L("Bank is prepared before Program; the destination list is checked before committing."),t.textDim);
            if(!bankSupported)f.wrapped(L("Plugin does not declare Bank Select on this MIDI channel."),t.textDim);
        }
        const int programLimit=draft.selectBank?128:std::max(1,int(count));
        draft.programNumber=std::clamp(draft.programNumber,1,programLimit);
        f.integer(L("Program (1-based)"),draft.programNumber,1,programLimit);
        const bool inLoop=canSelectPluginProgramDuringPlayback();
        f.pushDisabled(bool(pendingProgramSelection_) || (draft.selectBank?!bankSupported:!count) || busy || (playing_ && !inLoop) || auditioning_ || latencyProbe_ || playbackCompileTicket_ || engine_.playbackUpdatePending());
        if(f.button(L("Apply plugin program"))){
            try{applyPluginProgram(sourceChannel,unsigned(draft.programNumber-1),draft.selectBank?
                std::optional<std::array<unsigned,2>>{{unsigned(draft.bankMsb),unsigned(draft.bankLsb)}}:std::nullopt);}
            catch(const std::exception &e){status_=e.what();}
            f.popDisabled();return;
        }
        f.popDisabled();
        const char *programHelp=inLoop?(loop_ && engine_.hasPreparedProgramSource(channelIndex_)?"The selected program takes effect at a loop boundary.":
            "The selected program takes effect after preparation during playback."):
            "Select a program while stopped; its complete preset state is saved.";
        f.wrapped(L(count?programHelp:"This plugin has no program mapping on this MIDI channel."),t.textDim);
        if(channel.kind=="clap")f.wrapped(L("Program availability and numbering depend on the plugin."),t.textDim);
        return;
    }
    // ----- automation takes
    f.heading(L("Automation"));
    if(pluginLoopFinalizing_){f.wrapped(L("Playback update queued."),t.textDim);}
    else if(pluginTake_) {
        f.text(L(pluginTakeOutput_ ? "Recording plugin edit events" : "Recording host parameter controls"), t.red);
        if(f.button(L("Keep automation take"), gui::ButtonStyle::Accent)){if(pluginLoopPreview_)finishPluginAutomationTake(true);else pause();return;}
        f.sameLine();
        if(f.button(L("Discard automation take"))){finishPluginAutomationTake(false);return;}
    } else {
        f.combo(L("Automation write mode"), pluginWriteMode_, {L("Touch"), L("Write"), L("Latch")});
        f.checkbox(L("Use plugin edit events"), pluginRecordOutput_);
        f.pushDisabled(!playing_ || pluginLoopPreview_ || recorder_ || midiTake_ || exportFuture_.valid());
        if(f.button(L(pluginRecordOutput_ ? "Record plugin edit events" : "Record parameter controls"))) {
            try {startPluginAutomationTake();} catch(const std::exception &e) {status_ = e.what();}
        }
        f.popDisabled();
    }
    // ----- parameters
    f.heading(L("Plugin parameters"));
    const bool processing = playing_ || enginePreviewing_ || usingProjectSource(channelIndex_);
    if(!processing)g().requestRedraw(.25);
    const auto interactingWithParameter=[&]{
        const auto valueId=g().id("value"),automationId=g().id("automate");
        return g().isActive(valueId) || g().wasActive(valueId) || g().focused()==valueId ||
               g().isActive(automationId) || g().wasActive(automationId);
    };
    KeepHiddenPluginParameter keepHidden;
    if(g().anyActive() || g().hadActive() || g().focused())keepHidden=[&](std::uint32_t parameter){
        gui::Gui::Scope scope(g(), std::uint64_t(parameter) + 0x9e3779b9u);
        return interactingWithParameter();
    };
    const PluginParameterDisplay display(*plugin,processing,keepHidden,panelCommitPending(*plugin));
    const auto parameters=display.values;
    if(!display.fresh)g().requestRedraw(.05);
    const bool searchable=parameters.size()>12;
    const bool ownedByEditor=pluginTake_ && pluginTakeOutput_ && pluginTakeBus_==SIZE_MAX && pluginTakeChannel_==channelIndex_;
    if(searchable){
        const Rect search=f.row(23);
        g().textField("parameter-search",search.cutRight(26),draft.parameterSearch,L("Search parameters..."));
        if(g().iconButton("clear-parameter-search",gui::Icon::Close,search.takeRight(23),false,
                          L("Clear search"),!draft.parameterSearch.empty()))draft.parameterSearch.clear();
    }
    const auto fold=[](unsigned char c){return c>='A' && c<='Z'?c+('a'-'A'):int(c);};
    for(const auto &parameter : parameters) {
        gui::Gui::Scope scope(g(), std::uint64_t(parameter.id) + 0x9e3779b9u);
        if(searchable && !draft.parameterSearch.empty() &&
           std::ranges::search(parameter.name,draft.parameterSearch,{},fold,fold).empty() &&
           !interactingWithParameter())continue;
        const Rect r = f.row(22);
        // Preserve layout and gesture completion while avoiding SDK queries
        // and draw commands for thousands of offscreen parameter controls.
        if(!r.overlaps(g().clip()) && !interactingWithParameter())continue;
        const bool live = display.fresh && !parameter.readOnly && !ownedByEditor && !pluginLoopFinalizing_ && (!processing || plugin->supportsLiveParameter(parameter.id));
        const float labelW = std::min(150.f, r.w * .38f);
        g().label({r.x, r.y, labelW - 6, r.h}, parameter.name, live ? t.text : t.textDisabled);
        const Rect slider{r.x + labelW, r.y + 1, r.w - labelW - 30, r.h - 2};
        double value = parameter.value;
        bool automate = false;
        const bool canAutomate = display.fresh && !parameter.readOnly && !pluginTake_ && !pluginLoopPreview_ && plugin->supportsParameterAutomation(parameter.id);
        const bool edited = parameterSlider(display,*plugin,parameter,slider,live,processing,canAutomate,automate,value,channelIndex_);
        if(g().activated("value"))capturePluginAutomation(channelIndex_, PluginEditKind::Begin, parameter.id);
        if(edited && live) {
            capturePluginAutomation(channelIndex_, PluginEditKind::Value, parameter.id, value);
            try {
                applyInstrumentParameter(channelIndex_,plugin,parameter,value,processing);
            } catch(const std::exception &e) {
                status_ = e.what();
                if(pluginTake_)pluginTake_->invalidate();
            }
        }
        if(g().deactivated("value"))capturePluginAutomation(channelIndex_, PluginEditKind::End, parameter.id);
        if(display.fresh && !parameter.readOnly && !live && g().hoverable(slider))
            g().tooltip(L(ownedByEditor ? "Use the plugin editor while recording plugin events." : "Pause playback to edit this parameter."));
        if(g().iconButton("automate", gui::Icon::Automation, {r.right() - 24, r.y, 24, r.h}, false, L("Parameter automation"), canAutomate) ||
           automate) {
            try {
                ensureAutomation(channel.id, "plugin:" + std::to_string(parameter.id), parameter.value);
                automationPluginId_ = parameter.id;
                openAutomationEditor(3);
            } catch (const std::exception &error) { status_ = L(error.what()); }
        }
    }
}
} // namespace cw
