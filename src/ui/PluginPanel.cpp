// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
// Plugin section of the channel settings: native editor, output routing,
// automation takes and host-side parameter controls.
#include "plugins/OutputRouting.h"
#include "plugins/PluginProgramPreset.h"
#include "plugins/PluginHost.h"
#include "plugins/RemoteInstrument.h"
#include "core/Paths.h"
#include "ui/AppShell.h"
#include <algorithm>
namespace cw {
using gui::Rect;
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
    if(selected.kind!="vst3" && selected.kind!="clap")throw std::runtime_error("Plugin program selection requires an audio plugin");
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
void AppShell::pluginPanel(Form &f) {
    const auto channel = document_.channels[channelIndex_];
    if(channel.kind != "clap" && channel.kind != "vst3")return;
    const auto &t = g().theme();
    // Never expose the outgoing instance as the newly selected plugin.
    if((playbackCompileTicket_ || engine_.playbackUpdatePending() || !playbackCompileError_.empty()) && !engine_.sourceMatches(channelIndex_, channel)) {
        f.wrapped(L("Preparing replacement plugin; original sound continues."), t.textDim);
        return;
    }
    auto *plugin = (playing_ || enginePreviewing_ || (isolatePlugins_ && preparedDocument_)) ? engine_.instrument(channelIndex_) : nullptr;
    if(playing_ && plugin && engine_.renderInstrument(channelIndex_)!=plugin)
        f.wrapped(L("Project preset editor. Stop and prepare playback again to hear source edits."),t.textDim);
    if(f.button(L("Open plugin"), gui::ButtonStyle::Accent)) {
        try {
            if(!plugin) {
                ensurePluginPreview();
                plugin = engine_.instrument(channelIndex_);
            }
            if(plugin && !openPluginEditor(plugin))status_ = "Plugin has no supported native editor; use parameter controls.";
        } catch(const std::exception &e) {
            status_ = e.what();
        }
    }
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
    if(channel.kind=="clap"){
        try{
            if(mpeDraftChannel_!=channel.id || mpeDraftState_!=channel.pluginState){mpeSaved_=pluginMpeOutputState(channel.pluginState).value_or(MpeOutputConfig{});mpeDraft_=mpeSaved_;mpeDraftChannel_=channel.id;mpeDraftState_=channel.pluginState;}
            f.heading(L("MPE output"));
            f.wrapped(L("One zone per instrument. Automatic mode prefers native note expression."),t.textDim);
            f.wrapped(L("MPE pitch bend is quantized; smaller bend ranges improve pitch resolution."),t.textDim);
            if(mpeDraft_.useMidiMpe || (plugin && plugin->supportsMpeMasterPitch()))
                f.dim(L("Held notes keep their last playable pitch when the bend goes out of range."));
            f.pushDisabled(busy || playing_ || paused_ || auditioning_ || bool(pendingProgramSelection_));
            int zone=mpeDraft_.upper?1:0,members=int(mpeDraft_.members),bend=int(mpeDraft_.bendSemitones);
            f.combo(L("MPE zone"),zone,{L("Lower zone (manager 1)"),L("Upper zone (manager 16)")});
            f.integer(L("MPE member channels"),members,1,15);f.integer(L("Bend range (st)"),bend,1,96);
            bool useMidiMpe=mpeDraft_.useMidiMpe;
            f.checkbox(L("Use MIDI-MPE for notes"),useMidiMpe);
            if(useMidiMpe)f.dim(L("If the plugin has its own MPE switch, enable it and match its bend range."));
            mpeDraft_={zone==1,unsigned(members),unsigned(bend),useMidiMpe};
            f.pushDisabled(mpeDraft_==mpeSaved_);
            if(f.button(L("Apply MPE output"))){f.popDisabled();f.popDisabled();try{applyPluginMpeOutput(mpeDraft_);}catch(const std::exception &e){status_=e.what();}return;}
            f.popDisabled();f.popDisabled();
            f.dim(L("Stop playback before changing MPE output."));
        }catch(const std::exception &e){f.warning(e.what());}
    }
    if(!plugin) {
        f.dim(L("Play or open the plugin to show its parameters."));
        return;
    }
    f.wrapped(L(plugin->pitchSupport()), t.textDim);
    const auto expressionStatus = [&](bool supported) {
        return L(supported ? "Declared available" : "Unavailable");
    };
    const auto expression = std::string(L("Per-note pressure")) + "  " +
        expressionStatus(plugin->supportsPressure()) + "   /   " +
        L("Per-note brightness") + "  " + expressionStatus(plugin->supportsBrightness());
    f.wrapped(expression, t.textDim);
    f.heading(L("Plugin programs"));
    if(pendingProgramSelection_){
        f.wrapped(L("Preparing plugin program; original preset retained."),t.textDim);
        if(f.button(L("Cancel program preparation")))pendingProgramSelection_->job->cancel();
    }
    const auto programs=plugin->midiProgramCapabilities();
    f.integer(L("Program MIDI channel"),pluginProgramChannel_,1,16);
    const auto count=programs.counts[std::clamp(pluginProgramChannel_,1,16)-1];
    f.checkbox(L("Send Bank Select"),pluginSelectBank_);
    const auto controls=plugin->midiCCCapabilities();
    const auto sourceChannel=unsigned(std::clamp(pluginProgramChannel_,1,16)-1);
    const bool bankSupported=controls.supports(sourceChannel,0) && controls.supports(sourceChannel,32);
    if(pluginSelectBank_){
        f.integer(L("Bank MSB (CC0)"),pluginBankMsb_,0,127);
        f.integer(L("Bank LSB (CC32)"),pluginBankLsb_,0,127);
        f.wrapped(L("Bank is prepared before Program; the destination list is checked before committing."),t.textDim);
        if(!bankSupported)f.wrapped(L("Plugin does not declare Bank Select on this MIDI channel."),t.textDim);
    }
    const int programLimit=pluginSelectBank_?128:std::max(1,int(count));
    pluginProgramNumber_=std::clamp(pluginProgramNumber_,1,programLimit);
    f.integer(L("Program (1-based)"),pluginProgramNumber_,1,programLimit);
    const bool inLoop=canSelectPluginProgramDuringPlayback();
    f.pushDisabled(bool(pendingProgramSelection_) || (pluginSelectBank_?!bankSupported:!count) || busy || (playing_ && !inLoop) || auditioning_ || latencyProbe_ || playbackCompileTicket_ || engine_.playbackUpdatePending());
    if(f.button(L("Apply plugin program"))){
        try{applyPluginProgram(sourceChannel,unsigned(pluginProgramNumber_-1),pluginSelectBank_?
            std::optional<std::array<unsigned,2>>{{unsigned(pluginBankMsb_),unsigned(pluginBankLsb_)}}:std::nullopt);}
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
        if(f.button(L("Keep automation take"), gui::ButtonStyle::Accent)){if(pluginLoopPreview_)finishPluginAutomationTake(true);else pause();}
        f.sameLine();
        if(f.button(L("Discard automation take")))finishPluginAutomationTake(false);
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
    for(auto &parameter : (processing ? plugin->parameterSnapshot() : plugin->parameters())) {
        gui::Gui::Scope scope(g(), std::uint64_t(parameter.id) + 0x9e3779b9u);
        const auto valueId=g().id("value"),automationId=g().id("automate");
        const bool interacting=g().isActive(valueId) || g().wasActive(valueId) ||
                               g().isActive(automationId) || g().wasActive(automationId);
        if(parameter.hidden && !interacting)continue;
        const Rect r = f.row(22);
        // Preserve layout and gesture completion while avoiding SDK queries
        // and draw commands for thousands of offscreen parameter controls.
        if(!r.overlaps(g().clip()) && !interacting)continue;
        const bool live = !parameter.readOnly && !pluginLoopFinalizing_ && (!processing || plugin->supportsLiveParameter(parameter.id));
        const float labelW = std::min(150.f, r.w * .38f);
        g().label({r.x, r.y, labelW - 6, r.h}, parameter.name, live ? t.text : t.textDisabled);
        const Rect slider{r.x + labelW, r.y + 1, r.w - labelW - 30, r.h - 2};
        double value = parameter.value;
        const bool edited = g().slider("value", slider, value, 0, 1, "%.3f", live);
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
        const bool canAutomate = !pluginTake_ && !pluginLoopPreview_ && plugin->supportsParameterAutomation(parameter.id);
        if(g().iconButton("automate", gui::Icon::Automation, {r.right() - 24, r.y, 24, r.h}, false, L("Parameter automation"), canAutomate)) {
            auto before = document_;
            const auto target = "plugin:" + std::to_string(parameter.id);
            const auto lane = std::find_if(document_.automation.begin(), document_.automation.end(), [&](const auto &a) {return a.channelId == channel.id && a.parameter == target;});
            if(lane == document_.automation.end())
                document_.automation.push_back({newId(), channel.id, target, true, false, {{newId(), Beat{}, parameter.value}, {newId(), Beat(8), parameter.value}}});
            automationParameter_ = 3;
            automationPluginId_ = parameter.id;
            automationPoint_.clear();
            automationVisible_ = true;
            changed(before);
        }
    }
}
} // namespace cw
