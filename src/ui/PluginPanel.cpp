// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
// Plugin section of the channel settings: native editor, output routing,
// automation takes and host-side parameter controls.
#include "plugins/OutputRouting.h"
#include "plugins/PluginProgramPreset.h"
#include "plugins/PluginHost.h"
#include "plugins/RemoteInstrument.h"
#include "core/Paths.h"
#include "core/InstrumentNames.h"
#include "core/EffectAutomationTarget.h"
#include "instruments/BuiltinFactory.h"
#include <utility>
#include "ui/AppShell.h"
#include <algorithm>
#include <cwctype>
#include <iterator>
namespace cw {
using gui::Rect;
namespace {
constexpr std::string_view factoryPluginPlatform=CW_FACTORY_PLUGIN_PLATFORM;
const auto factoryPluginDirectory=std::filesystem::path("resources/preset-plugins")/factoryPluginPlatform;
std::string editorOpenFailure(const IInstrument *plugin, Language language) {
    std::string message=localized("The plugin could not open a native editor. Parameter controls are available below.",language);
    if(plugin){
        const std::string detail(plugin->editorOpenError());
        if(!detail.empty()){message+=' ';message+=localized(detail.c_str(),language);}
    }
    return message;
}
} // namespace
void AppShell::applyPluginAudioConfiguration(std::uint32_t configuration){
    if(playing_ || paused_ || auditioning_ || pluginTake_ || recorder_ || midiTake_ ||
       exportFuture_.valid() || pendingProgramSelection_ || latencyProbe_ || playbackCompileTicket_ ||
       engine_.playbackUpdatePending())
        throw std::runtime_error(L("Stop playback before changing the plugin audio layout."));
    if(document_.channels.at(channelIndex_).kind!="clap")
        throw std::runtime_error("Audio layout selection requires a CLAP plugin");
    stop();
    capturePluginStates();
    auto target=document_.channels[channelIndex_];
    auto path=pathFromUtf8(target.asset);
    if(path.is_relative())path=base_/path;
    const auto worker=pluginWorkerExecutable();
    const auto rate=device_?device_->sampleRate():48000;
    const auto bridge=device_?device_->pluginBridgeFrames():512;
    const auto create=[&](const std::string &state){
        return worker.empty()?makePlugin(path,rate,target.preset,state):
                              makeRemotePlugin(worker,path,rate,target.preset,state,bridge);
    };
    std::vector<PluginOutputBus> initialPorts;
    {
        auto original=create(target.pluginState);
        if(original->audioConfiguration()==configuration)return;
        const auto choices=original->audioConfigurations();
        if(std::none_of(choices.begin(),choices.end(),[&](const auto &choice){return choice.id==configuration;}))
            throw std::runtime_error(L("The plugin audio layout is unavailable."));
        initialPorts=original->outputBusInfo();
        target.pluginState=pluginStateWithAudioConfiguration(capturePluginState(*original),configuration);
    }
    auto replacement=create(target.pluginState);
    if(replacement->audioConfiguration()!=configuration)
        throw std::runtime_error(L("The plugin audio layout is unavailable."));
    if(!target.pluginOutputRoutes.empty()){
        if(target.pluginOutputIds.empty()){
            if(initialPorts.size()!=target.pluginOutputRoutes.size() ||
               std::any_of(initialPorts.begin(),initialPorts.end(),[](const auto &port){return !port.stableId;}))
                throw std::runtime_error(L("Refresh plugin output routes before changing the audio layout."));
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
    if(auto *outgoing=engine_.instrument(channelIndex_))outgoing->hideEditor();
    const auto before=document_;
    document_.channels[channelIndex_]=std::move(target);
    changed(before);
    preparedDocument_.reset();
    pluginStateUnsaved_=true;
    status_=L("Plugin audio layout saved.");
}
void AppShell::applyPluginMpeOutput(MpeOutputConfig config){
    if(!config.valid())throw std::invalid_argument("Invalid MPE output configuration");
    if(playing_ || paused_ || auditioning_ || pluginTake_ || recorder_ || midiTake_ || exportFuture_.valid() || pendingProgramSelection_ || latencyProbe_ || playbackCompileTicket_ || engine_.playbackUpdatePending())throw std::runtime_error("Stop playback before changing MPE output.");
    if(document_.channels.at(channelIndex_).kind!="clap")throw std::runtime_error("MPE output configuration requires a CLAP instrument");
    stop();capturePluginStates();
    auto target=document_.channels[channelIndex_];auto path=pathFromUtf8(target.asset);if(path.is_relative())path=base_/path;
    const auto worker=pluginWorkerExecutable();const auto rate=device_?device_->sampleRate():48000;
    // Apply the requested binding after restoring the plugin's current ports.
    // The previous host binding may no longer be supported by this plugin.
    const auto state=pluginStateWithoutMpeOutput(target.pluginState);
    auto candidate=worker.empty()?makePlugin(path,rate,target.preset,state):makeRemotePlugin(worker,path,rate,target.preset,state,device_?device_->pluginBridgeFrames():512);
    if(!candidate->configureMpeOutput(config))throw std::runtime_error("Plugin rejected MPE output configuration");
    target.pluginState=capturePluginState(*candidate);
    const auto before=document_;document_.channels[channelIndex_]=std::move(target);changed(before);preparedDocument_.reset();pluginStateUnsaved_=true;
    status_="MPE output saved. Play to prepare the selected zone.";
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
    pluginStateUnsaved_=true;
    status_="Plugin program selected; complete preset state is stored in the project.";
    }catch(const std::exception &error){status_=error.what();if(pendingProgramSelection_){
        if(pendingProgramSelection_->job->status().phase==PluginPresetPreparationJob::Phase::Consumed)pendingProgramSelection_.reset();
        else{pendingProgramSelection_->job->cancel();pendingProgramSelection_->cancelling=true;}
    }}
}
void AppShell::factoryPluginMenu(bool enabled, std::optional<std::size_t> bus, std::string_view replacement) {
    if(factoryPluginPlatform.empty())return;
    struct Preset {
        const char *name, *file;
        bool effect;
    };
    static constexpr Preset presets[]{
        {"Chiptune Synth", "ChiptuneSynth.clap", false},
        {"PlainOldSynth", "PlainOldSynth.clap", false},
        {"Oiko Wow", "Oiko Wow.clap", true},
        {"Oiko Weft", "Oiko Weft.vst3", true}
    };
    std::vector<const Preset *> available;
    for(const auto &preset:presets) {
        if(preset.effect!=bus.has_value())continue;
        std::error_code error;
        if(std::filesystem::exists(base_/factoryPluginDirectory/preset.file,error))
            available.push_back(&preset);
    }
    if(available.empty() || (!bus && !g().beginMenu(L(replacement.empty()?"Preset plugins":"Replace with preset plugin"),enabled,235)))return;
    for(const auto *preset:available) {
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
    const auto parameterName=[&] {
        const auto &tweak=*lastEffectTweak_;
        const auto parameters=plugin->parameterSnapshot();
        const auto found=std::ranges::find(parameters,tweak.parameter,&PluginParameter::id);
        return found==parameters.end()?std::string{}:found->name;
    };
    try {
        if(direct) {
            if(g().menuItem(L("Automation from last tweaked parameter"),{},false,editable,gui::Icon::Automation)) {
                const auto tweak=*lastEffectTweak_;
                selectEffectAutomation(tweak.id,tweak.parameter,tweak.value,parameterName());
            }
        } else {
            const auto tweak=*lastEffectTweak_;
            const auto name=parameterName();
            const auto &slot=document_.mixer[effect->bus].effects[effect->slot];
            const auto title=pathToUtf8(pathFromUtf8(slot.asset).stem());
            g().menuLabel(name.empty()?title:title+" / "+name);
            if(g().menuItem(L("Create automation clip"),{},false,true,gui::Icon::Automation))
                selectEffectAutomation(tweak.id,tweak.parameter,tweak.value,name);
        }
    } catch(const std::exception &e) {status_=L(e.what());}
    if(!direct)g().endMenu();
}

void AppShell::queuePluginImport(PluginImport request) {
    if (recordingOwnsTimeline() || exportFuture_.valid())
        throw std::runtime_error(L("Finish recording or export before loading a plugin."));
    request.path = std::filesystem::absolute(request.path).lexically_normal();
    pluginImports_.push_back(std::move(request));
    status_ = L("Loading plugin...");
    if (g_) g().requestRedraw();
}

void AppShell::cancelPluginImports() {
    if (pluginImportTask_.valid()) {
        pluginImportCancel_->store(true);
        pluginImports_.erase(std::next(pluginImports_.begin()), pluginImports_.end());
    } else pluginImports_.clear();
}

std::string AppShell::insertScannedPlugin(const PluginImport &request) {
    const auto relative = request.path.lexically_relative(std::filesystem::absolute(base_).lexically_normal());
    const bool factoryAsset=!factoryPluginPlatform.empty() && relative.parent_path()==factoryPluginDirectory;
    const auto asset = pathToUtf8(factoryAsset ? relative : request.path);
    const std::string kind(pluginFileKind(request.path));
    if(kind.empty())throw std::invalid_argument("Unsupported plugin file format");
    const auto name = pathToUtf8(request.path.stem());
    if (request.destination == PluginDestination::Effect) {
        if (request.bus >= document_.mixer.size()) return {};
        if (document_.mixer[request.bus].effects.size() >= 8)
            throw std::runtime_error("Eight effect slots maximum");
        stop();
        auto before = document_;
        auto id = newId();
        document_.mixer[request.bus].effects.push_back({id, asset, {}, 0, true});
        changed(before);
        return id;
    }
    if (request.destination == PluginDestination::Instrument) {
        if (document_.channels.size() >= 32) throw std::runtime_error("32 instrument channel limit");
        Channel channel;
        channel.id = newId();
        channel.name = uniqueInstrumentName(document_.channels, name);
        channel.asset = asset;
        channel.kind = kind;
        channel.mixer = std::min(int(document_.channels.size() + 1), int(document_.mixer.size() - 1));
        stop();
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
    channel->name = name;
    changed(before);
    return request.channelId;
}

void AppShell::pollPluginImports() {
    if (pluginImports_.empty() || !g_ || g().modalOpen() || fileRequest_ ||
        pendingProjectAction_ != ProjectAction::None || closeApproved_) return;
    auto &request = pluginImports_.front();
    const double rate = device_ ? device_->sampleRate() : 48000.;
    // A live replacement uses the existing staged playback handoff.
    const bool preload = isolatePlugins_ && !(playing_ && request.destination == PluginDestination::Replacement);
    if (!pluginImportTask_.valid()) {
        if (recordingOwnsTimeline() || exportFuture_.valid()) return;
        try {
            pluginImportIsolated_ = isolatePlugins_;
            pluginImportRate_ = rate;
            pluginImportCancel_ = std::make_shared<std::atomic<bool>>(false);
            pluginImportTask_ = std::async(std::launch::async,
                [path=request.path, cache=storageDirectory(StorageLocation::PluginCache), worker=pluginWorkerExecutable(),
                 preload, rate, cancel=pluginImportCancel_] () -> std::unique_ptr<PluginWorkerAudioClient::Standby> {
                    if (!preload) { scanPluginIsolated(path, cache, cancel.get()); return {}; }
                    auto standby = std::make_unique<PluginWorkerAudioClient::Standby>(worker);
                    standby->loadForInsert(path, rate, *cancel);
                    return standby;
                });
        } catch (const std::exception &error) {
            pluginImports_.pop_front();
            status_ = error.what();
        }
        return;
    }
    if (pluginImportTask_.wait_for(std::chrono::seconds(0)) != std::future_status::ready) return;
    if (!pluginImportCancel_->load() && (recordingOwnsTimeline() || exportFuture_.valid())) return;
    try {
        auto standby = pluginImportTask_.get();
        if (!pluginImportCancel_->load()) {
            // Device or hosting preferences changed while the file was opening.
            if (pluginImportIsolated_ != isolatePlugins_ || (standby && rate != pluginImportRate_)) return;
            std::unique_ptr<IInstrument> source;
            if (standby && preload) {
                const auto bridge = device_ ? device_->pluginBridgeFrames() : 512u;
                source = makeRemotePlugin(pluginWorkerExecutable(), request.path, rate, 0, {}, bridge, standby.get());
            }
            auto id = insertScannedPlugin(request);
            if (!id.empty()) {
                pendingPluginEditorId_ = id;
                if (device_ && !playing_ && (addedAudioPending_ || request.destination == PluginDestination::Replacement)) {
                    addedAudioPending_ = true;
                    addedAudioPlugin_ = {std::move(id), std::move(source)};
                }
                else pollPluginEditor({std::move(id), std::move(source)});
            }
        }
    } catch (const std::exception &error) {
        if (!pluginImportCancel_->load()) status_ = pathToUtf8(request.path.filename()) + " — " + L(error.what());
    }
    pluginImports_.pop_front();
}

IInstrument *AppShell::patternPluginEditor(const std::string &id) {
    if(!rollPreview_ || !auditionGraph_ || !auditionGraph_->range ||
       auditionGraph_->generation!=auditionEngine_.playbackGeneration())return nullptr;
    const auto &channels=auditionGraph_->score->channels;
    const auto source=std::ranges::find(channels,id,&Channel::id);
    return source==channels.end()?nullptr:auditionEngine_.instrument(std::size_t(source-channels.begin()));
}

void AppShell::capturePatternPluginEditors() {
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
        auto state=captureSuspendedProjectPluginState(*editor);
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
    preparedRollPlugins_.reset();
    pluginStateUnsaved_=true;
}

void AppShell::pollOpeningPluginEditors() {
    for (auto it = openingPluginEditors_.begin(); it != openingPluginEditors_.end();) {
        const auto &id = it->first;
        const auto channel = std::ranges::find(document_.channels, id, &Channel::id);
        IInstrument *current = nullptr;
        if (channel != document_.channels.end()) current = engine_.instrument(std::size_t(channel - document_.channels.begin()));
        else if (const auto effect = effectLocation(document_, id)) current = engine_.effect(effect->bus, effect->slot);
        if(current!=it->second && patternPluginEditor(id)==it->second)current=it->second;
        // A track deletion or graph replacement may have retired the receiver while its editor was opening.
        if (current && current == it->second) {
            const auto reply = current->pollEditorOpen();
            if (reply == PluginEditorOpenResult::Pending) { ++it; continue; }
            if (reply == PluginEditorOpenResult::Failed) {
                status_ = editorOpenFailure(current, language_);
                if (channel != document_.channels.end() && pluginEditorIssueChannel_ == id) pluginEditorIssue_ = status_;
            }
        }
        it = openingPluginEditors_.erase(it);
        if (g_) g().requestRedraw();
    }
}

void AppShell::pollPluginEditor(InitialGraphPlugin initial) {
    if (pendingPluginEditorId_.empty() || addedAudioPending_ || projectAudioLoad_ ||
        !g_ || g().modalOpen() || fileRequest_) return;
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
        // Do not start idle audio before opening a legacy editor. During
        // playback, use the worker's independent GUI request instead.
        const bool quiesceEditor = legacyVst2 && !playing_ && !auditioning_ && !inputRunning_;
        auto *patternEditor=isInstrument && auditioning_?patternPluginEditor(id):nullptr;
        if(patternEditor){
            patternPluginEditors_[id]=patternEditor;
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
        if (plugin) plugin->setEditorAppearance(nativeEditorAppearance({isInstrument ? PresetTarget::Kind::Channel :
                                                                        PresetTarget::Kind::PluginEffect, id}));
        const auto reply = !plugin ? PluginEditorOpenResult::Failed : quiesceEditor ?
            PluginEditorOpenResult::Unsupported : plugin->requestEditorOpen();
        if (reply == PluginEditorOpenResult::Pending) openingPluginEditors_[id] = plugin;
        else if (reply == PluginEditorOpenResult::Failed ||
                 (reply == PluginEditorOpenResult::Unsupported &&
                  !(patternEditor?plugin->showEditor():openPluginEditor(plugin,quiesceEditor))))
            throw std::runtime_error(editorOpenFailure(plugin, language_));
    } catch (const std::exception &e) {
        status_ = L(e.what());
        if (isInstrument) pluginEditorIssue_ = status_;
    }
    g().requestRedraw();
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
    auto *plugin = (playing_ || enginePreviewing_ || (isolatePlugins_ && preparedDocument_)) ? engine_.instrument(channelIndex_) : nullptr;
    if(playing_ && plugin && engine_.renderInstrument(channelIndex_)!=plugin)
        f.wrapped(L("Project preset editor. Stop and prepare playback again to hear source edits."),t.textDim);
    if(f.button(L("Open plugin"), gui::ButtonStyle::Accent)) pendingPluginEditorId_ = channel.id;
    if (pluginEditorIssueChannel_ == channel.id && !pluginEditorIssue_.empty())
        f.warning(pluginEditorIssue_);
    const bool busy = bool(pluginTake_) || bool(recorder_) || bool(midiTake_) || exportFuture_.valid();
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
            if(selection){
                f.popDisabled();
                try{applyPluginAudioConfiguration(*selection);}catch(const std::exception &error){status_=error.what();}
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
    if(plugin){
        if(plugin->usesGlobalPitchBendOnly())
            f.wrapped(L("Ordinary MIDI notes available in 12-tone equal temperament. Pitch bend is disabled for this plugin build."),t.textDim);
        else
            f.wrapped(L(plugin->pitchSupport()),t.textDim);
        if(plugin->usesSharedMidiPitchBend())
            f.wrapped(L("A held note keeps its last playable pitch when its bend conflicts with another voice or exceeds the range."),t.textDim);
    }
    if(channel.kind=="clap"){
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
            if(f.button(L("Apply MPE output"))){f.popDisabled();f.popDisabled();try{applyPluginMpeOutput(draft.mpeDraft);}catch(const std::exception &e){status_=e.what();}return;}
            f.popDisabled();f.popDisabled();
            f.dim(L("Stop playback before changing MPE output."));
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
    // ----- automation takes
    f.heading(L("Automation"));
    if(pluginLoopFinalizing_){f.wrapped(L("Playback update queued."),t.textDim);}
    else if(pluginTake_) {
        f.text(L(pluginTakeOutput_ ? "Recording plugin edit events" : "Recording host parameter controls"), t.red);
        if(f.button(L("Keep automation take"), gui::ButtonStyle::Accent)){if(pluginLoopPreview_)finishPluginAutomationTake(true);else pause();return;}
        f.sameLine();
        if(f.button(L("Discard automation take"))){finishPluginAutomationTake(false);return;}
    } else {
        f.combo(L("Automation write mode"), pluginWriteMode_, {"Touch", "Write"});
        f.checkbox(L("Use plugin edit events"), pluginRecordOutput_);
        f.pushDisabled(!playing_ || pluginLoopPreview_ || recorder_ || midiTake_ || exportFuture_.valid());
        if(f.button(L(pluginRecordOutput_ ? "Record plugin edit events" : "Record parameter controls"))) {
            try {startPluginAutomationTake();} catch(const std::exception &e) {status_ = e.what();}
        }
        f.popDisabled();
    }
    // ----- parameters
    f.heading(L("Plugin parameters"));
    const bool processing = playing_ || enginePreviewing_;
    if(!processing)g().requestRedraw(.25);
    const auto interactingWithParameter=[&]{
        const auto valueId=g().id("value"),automationId=g().id("automate");
        return g().isActive(valueId) || g().wasActive(valueId) ||
               g().isActive(automationId) || g().wasActive(automationId);
    };
    KeepHiddenPluginParameter keepHidden;
    if(g().anyActive() || g().hadActive())keepHidden=[&](std::uint32_t parameter){
        gui::Gui::Scope scope(g(), std::uint64_t(parameter) + 0x9e3779b9u);
        return interactingWithParameter();
    };
    for(const auto &parameter : plugin->displayParameters(processing,keepHidden)) {
        gui::Gui::Scope scope(g(), std::uint64_t(parameter.id) + 0x9e3779b9u);
        const Rect r = f.row(22);
        // Preserve layout and gesture completion while avoiding SDK queries
        // and draw commands for thousands of offscreen parameter controls.
        if(!r.overlaps(g().clip()) && !interactingWithParameter())continue;
        const bool live = !parameter.readOnly && !pluginLoopFinalizing_ && (!processing || plugin->supportsLiveParameter(parameter.id));
        const float labelW = std::min(150.f, r.w * .38f);
        g().label({r.x, r.y, labelW - 6, r.h}, parameter.name, live ? t.text : t.textDisabled);
        const Rect slider{r.x + labelW, r.y + 1, r.w - labelW - 30, r.h - 2};
        double value = parameter.value;
        bool automate = false;
        const bool canAutomate = !pluginTake_ && !pluginLoopPreview_ && plugin->supportsParameterAutomation(parameter.id);
        const bool edited = g().slider("value", slider, value, 0, 1, "%.3f", live, false,
            {pluginTake_ ? std::nullopt : parameter.defaultValue, canAutomate ? &automate : nullptr});
        if(g().activated("value"))capturePluginAutomation(channelIndex_, PluginEditKind::Begin, parameter.id);
        if(edited) {
            capturePluginAutomation(channelIndex_, PluginEditKind::Value, parameter.id, value);
            try {
                if(processing) {
                    if(!plugin->setLiveParameter(parameter.id, value)) {
                        status_ = "Plugin control queue full or parameter unavailable";
                        if(pluginTake_)pluginTake_->invalidate();
                    }
                } else plugin->setParameter(parameter.id, value);
                if(!forwardPluginInputParameter(channelIndex_,parameter.id,value)){
                    status_="Plugin control queue full or parameter unavailable";
                    if(pluginTake_)pluginTake_->invalidate();
                }
            } catch(const std::exception &e) {
                status_ = e.what();
                if(pluginTake_)pluginTake_->invalidate();
            }
            pluginStateUnsaved_ = true;
        }
        if(g().deactivated("value"))capturePluginAutomation(channelIndex_, PluginEditKind::End, parameter.id);
        if(!parameter.readOnly && !live && g().hoverable(slider))g().tooltip(L("Pause playback to edit this parameter."));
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
