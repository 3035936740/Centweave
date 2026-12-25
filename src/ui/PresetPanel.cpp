// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "ui/AppShell.h"
#include "gui/PresetMenu.h"
#include "core/BuiltinEffectAutomation.h"
#include "core/EffectAutomationTarget.h"
#include "core/EqAutomationTarget.h"
#include "core/Paths.h"
#include "plugins/PluginHost.h"
#include "plugins/OutputRouting.h"
#include "plugins/RemoteInstrument.h"
#include "project/ProjectIO.h"
#include "project/BundledAssets.h"
#include <algorithm>
#include <nlohmann/json.hpp>

namespace cw {
namespace {
using gui::Icon;
using P = BuiltinEffectParameter;
constexpr std::array presetTabs{"eq", "compressor", "stereo-delay", "reverb", "limiter"};

void copyEffectPreset(int tab, const MixerStrip &source, MixerStrip &target) {
    if (tab == 0) {
        target.eq = source.eq;
        target.eqBandCount = source.eqBandCount;
        target.eqEnabled = source.eqEnabled;
        return;
    }
    constexpr std::array first{P::CompressorEnabled, P::DelayEnabled, P::ReverbEnabled, P::LimiterEnabled};
    constexpr std::array last{P::DelayEnabled, P::Count, P::LimiterEnabled, P::CompressorEnabled};
    for (auto n = std::size_t(first.at(tab - 1)); n < std::size_t(last.at(tab - 1)); ++n) {
        const auto &control = builtinEffectControls[n];
        control.set(target, control.value(source));
    }
}

bool samePresetPlugin(const std::filesystem::path &base, const std::string &a, const std::string &b) {
    if (a == b) return true;
    std::error_code ignored;
    return std::filesystem::equivalent(base / pathFromUtf8(a), base / pathFromUtf8(b), ignored) && !ignored;
}
} // namespace

std::string AppShell::presetName(const PresetTarget &target) const {
    const auto it = presetNames_.find(target);
    return showPresetNames_ && it != presetNames_.end() ? it->second : std::string{};
}

bool AppShell::presetEditAllowed() const {
    return !projectAudioLoad_ && !recorder_ && !midiTake_ && !pluginTake_ && !recordingOpen_ &&
           !recordingFuture_.valid() && !exportFuture_.valid();
}

bool AppShell::presetMenu(const PresetTarget &target, gui::Rect anchor, bool clicked, bool enabled, bool titleBar) {
    constexpr auto key = "preset-menu";
    if (clicked) g().togglePopup(key);
    if (titleBar) {
        const auto content = g().windowContent();
        anchor = {content.x, content.y - 1, 1, 1};
    }
    if (!g().beginPopup(key, anchor, gui::presetMenuWidth)) return false;
    const auto current = presetName(target);
    if (!current.empty()) g().menuLabel(current);
    const bool editable = enabled && presetEditAllowed();
    auto action = PresetAction::None;
    for (const auto &entry : gui::presetMenuEntries) {
        const bool showName = entry.action == PresetAction::ShowName;
        if (g().menuItem(L(entry.label), {}, showName && showPresetNames_, editable || showName, entry.icon))
            action = entry.action;
    }
    g().endPopup();
    if (action == PresetAction::None) return false;
    runPresetAction(target, action);
    return true;
}

void AppShell::runPresetAction(PresetTarget target, PresetAction action, bool reopenEditor) {
    if (action == PresetAction::ShowName) {
        showPresetNames_ = !showPresetNames_;
        savePreferences();
        if (g_) g().requestRedraw();
        return;
    }
    using Kind = PresetTarget::Kind;
    const auto invalid = "Invalid Centweave preset file.";
    const auto mismatch = "This preset is for a different instrument or effect.";
    try {
        if (!presetEditAllowed()) throw std::runtime_error(L("Finish the current operation before using presets."));
        const auto channel = std::ranges::find(document_.channels, target.id, &Channel::id);
        const auto effect = effectLocation(document_, target.id);
        if ((target.kind == Kind::Channel && channel == document_.channels.end()) ||
            (target.kind == Kind::PluginEffect && !effect) ||
            (target.kind == Kind::BuiltinEffect && target.bus >= document_.mixer.size()))
            throw std::runtime_error(L("The preset target is no longer available."));
        const auto category = target.kind == Kind::Channel ? "channel-" + channel->kind :
            target.kind == Kind::PluginEffect ? std::string("plugin-effect") : "effect-" + std::string(presetTabs.at(target.tab));
        auto directory = storageDirectory(StorageLocation::Presets) / "presets" / category;
        if (action == PresetAction::Favorite || action == PresetAction::BrowseFavorites) directory /= "favorites";
        std::filesystem::create_directories(directory);
        const bool saving = action == PresetAction::Save || action == PresetAction::Favorite;
        if (saving) {
            if (target.kind == Kind::PluginEffect ||
                (target.kind == Kind::Channel && (isPluginKind(channel->kind))))
                capturePluginStates();
            Document snapshot;
            if (target.kind == Kind::Channel) {
                auto &saved = snapshot.channels.front();
                saved.name = channel->name;
                saved.kind = channel->kind;
                saved.asset = channel->asset;
                saved.bank = channel->bank;
                saved.preset = channel->preset;
                saved.gain = channel->gain;
                saved.pan = channel->pan;
                saved.sampler = channel->sampler;
                saved.sf2Tone = channel->sf2Tone;
                saved.pluginState = channel->pluginState;
            } else if (target.kind == Kind::PluginEffect) {
                auto saved = document_.mixer[effect->bus].effects[effect->slot];
                saved.id = newId();
                saved.inputRoutes.clear();
                snapshot.mixer.front().effects.push_back(std::move(saved));
            } else {
                copyEffectPreset(target.tab, document_.mixer[target.bus], snapshot.mixer.front());
            }
            normalizeBundledAssets(snapshot,base_);
            auto data = nlohmann::json{{"format", "Centweave preset"}, {"version", 1}, {"target", category},
                                      {"project", projectData(snapshot, false)}};
            requestFile(FileDialogKind::PresetSave, [this, target, action, directory, data = std::move(data)](const auto &path) {
                if (action == PresetAction::Favorite) {
                    const auto preferred = directory / path.filename();
                    std::error_code ignored;
                    if (!std::filesystem::equivalent(path.parent_path(), directory, ignored))
                        throw std::runtime_error(L("Save favorites in the preset favorites folder."));
                    savePresetData(data, preferred);
                } else savePresetData(data, path);
                presetNames_[target] = pathToUtf8(path.stem());
                status_ = L(action == PresetAction::Favorite ? "Preset added to favorites." : "Preset saved.");
            }, directory);
            return;
        }
        requestFile(FileDialogKind::PresetOpen, [this, target, category, invalid, mismatch, reopenEditor](const auto &path) {
            try {
                if (!presetEditAllowed()) throw std::runtime_error("Finish the current operation before using presets.");
                auto data = loadPresetData(path);
                if (data["target"] != category) throw std::runtime_error(mismatch);
                auto saved = parseProjectData(std::move(data["project"]));
                normalizeBundledAssets(saved,base_,true);
                if (target.kind == Kind::PluginEffect ||
                    (category.starts_with("channel-") && isPluginKind(std::string_view(category).substr(8))))
                    capturePluginStates();
                auto draft = document_;
                bool plugin = false, rebuild = false;
                const auto preparePlugin = [&](const std::string &asset, int index, const std::string &state) {
                    const auto module = base_ / pathFromUtf8(asset);
                    const auto rate = device_ ? device_->sampleRate() : 48000.;
                    const auto worker = pluginWorkerExecutable();
                    const auto bridge = device_ ? device_->pluginBridgeFrames() : 512;
                    return worker.empty() ? makePlaybackPlugin(module, rate, index, state, bridge) :
                        makeRemotePlugin(worker, module, rate, index, state, bridge);
                };
                if (target.kind == Kind::Channel) {
                    const auto it = std::ranges::find(draft.channels, target.id, &Channel::id);
                    if (it == draft.channels.end()) throw std::runtime_error("The preset target is no longer available.");
                    if (saved.channels.size() != 1) throw std::runtime_error(invalid);
                    const auto &source = saved.channels.front();
                    if (it->kind != source.kind) throw std::runtime_error(mismatch);
                    plugin = isPluginKind(source.kind);
                    if (plugin) {
                        if (it->preset != source.preset || !samePresetPlugin(base_, it->asset, source.asset))
                            throw std::runtime_error(mismatch);
                        auto candidate = preparePlugin(it->asset, it->preset, source.pluginState);
                        const auto ports = candidate->outputBusInfo();
                        if (it->kind == "clap" && !it->pluginOutputIds.empty()) {
                            *it = reconcileOutputPorts(*it, ports);
                        } else if (it->kind == "vst3" && !it->vst3OutputIdentities.empty()) {
                            (void)resolveVst3OutputRoutes(*it, ports);
                        } else if (!it->pluginOutputRoutes.empty() && it->pluginOutputRoutes.size() != ports.size()) {
                            throw std::runtime_error("Preset output layout is incompatible with this channel's routing.");
                        }
                    } else if (!source.asset.empty()) {
                        if (source.asset.find('\0') != std::string::npos ||
                            !std::filesystem::is_regular_file(base_ / pathFromUtf8(source.asset)))
                            throw std::runtime_error("The preset's audio source could not be found.");
                        if (source.asset != it->asset && (it->recordedTakes ||
                            std::ranges::any_of(draft.audioComps, [&](const auto &comp) {return comp.channelId == it->id;})))
                            throw std::runtime_error("This preset would replace a recording or comp source.");
                        it->asset = source.asset;
                    }
                    it->bank = source.bank;
                    it->preset = source.preset;
                    it->gain = source.gain;
                    it->pan = source.pan;
                    it->sampler = source.sampler;
                    it->sf2Tone = source.sf2Tone;
                    it->pluginState = source.pluginState;
                } else if (target.kind == Kind::PluginEffect) {
                    const auto location = effectLocation(draft, target.id);
                    if (!location) throw std::runtime_error("The preset target is no longer available.");
                    if (saved.mixer.empty() || saved.mixer.front().effects.size() != 1) throw std::runtime_error(invalid);
                    auto &slot = draft.mixer[location->bus].effects[location->slot];
                    const auto &source = saved.mixer.front().effects.front();
                    if (slot.index != source.index || !samePresetPlugin(base_, slot.asset, source.asset))
                        throw std::runtime_error(mismatch);
                    auto candidate = preparePlugin(slot.asset, slot.index, source.state);
                    const auto inputs = candidate->inputBusInfo();
                    for (const auto &route : slot.inputRoutes) {
                        const auto found = std::ranges::find_if(inputs, [&](const auto &port) {
                            const auto index = std::size_t(&port - inputs.data());
                            return index > 0 && !port.main && (route.stableId ?
                                port.stableId && port.id == route.input : index == route.input);
                        });
                        if (found == inputs.end()) throw std::runtime_error("Preset input layout is incompatible with this effect's routing.");
                    }
                    slot.state = source.state;
                    slot.enabled = source.enabled;
                    plugin = true;
                } else {
                    if (target.bus >= draft.mixer.size()) throw std::runtime_error("The preset target is no longer available.");
                    if (saved.mixer.empty()) throw std::runtime_error(invalid);
                    auto &strip = draft.mixer[target.bus];
                    const auto &current = document_.mixer[target.bus];
                    copyEffectPreset(target.tab, saved.mixer.front(), strip);
                    // Leave enough bands to keep existing automation addresses valid.
                    if (target.tab == 0) {
                        const auto savedBands = strip.eqBandCount;
                        for (const auto &lane : draft.automation)
                            if (const auto eq = eqAutomationTarget(lane.parameter); eq && eq->bus == target.bus &&
                                eq->band >= savedBands)
                                strip.eqBandCount = std::max(strip.eqBandCount, unsigned(eq->band + 1));
                        std::copy(current.eq.begin() + savedBands, current.eq.begin() + strip.eqBandCount,
                                  strip.eq.begin() + savedBands);
                    }
                    rebuild = (strip.reverbEnabled && !current.reverbEnabled && !engine_.hasPreparedReverb(target.bus)) ||
                        (strip.limiterEnabled && !current.limiterEnabled && !engine_.hasPreparedLimiter(target.bus)) ||
                        (strip.limiterLookaheadMs != current.limiterLookaheadMs && engine_.hasPreparedLimiter(target.bus) &&
                         !engine_.canUpdateLimiterLookahead(target.bus, strip.limiterLookaheadMs));
                }
                validate(draft);
                if (draft != document_) {
                    if (plugin || rebuild) {
                        if (playing_ || paused_) seekBeat_ = playbackBeat();
                        stop();
                        engine_.releasePrepared();
                        preparedDocument_.reset();
                    }
                    auto before = std::exchange(document_, std::move(draft));
                    changed(std::move(before));
                }
                if(plugin && target.kind==Kind::Channel){
                    const auto ch=std::ranges::find(document_.channels,target.id,&Channel::id);
                    if(ch!=document_.channels.end() && ch->autoPluginPitch)
                        trackPluginPitch(ch->id,&ch->pluginState);
                }
                if (plugin && reopenEditor) pendingPluginEditorId_ = target.id;
                presetNames_[target] = pathToUtf8(path.stem());
                status_ = L("Preset loaded.");
            } catch (const std::exception &e) {status_ = L(e.what());}
        }, directory);
    } catch (const std::exception &e) {status_ = L(e.what());}
}

PluginEditorAppearance AppShell::nativeEditorAppearance(const PresetTarget &target) const {
    const auto &theme = currentTheme_;
    PluginEditorAppearance appearance;
    appearance.top = theme.titleTop;
    appearance.bottom = theme.titleBottom;
    appearance.activeTop = theme.titleActiveTop;
    appearance.activeBottom = theme.titleActiveBottom;
    appearance.border = theme.border;
    appearance.borderLight = theme.borderLight;
    appearance.text = theme.titleText;
    appearance.textBright = theme.textBright;
    appearance.muted = theme.textDim;
    appearance.highlight = theme.panelLight;
    appearance.menu = theme.menu;
    appearance.menuHover = theme.menuHover;
    appearance.menuText = theme.menuText;
    appearance.menuOnAccent = theme.textOnAccent;
    appearance.menuDisabled = theme.textDisabled;
    appearance.accent = theme.accent;
    appearance.close = theme.red;
    appearance.presetsEnabled = presetEditAllowed();
    appearance.showPresetName = showPresetNames_;
    appearance.titleFont = theme.titleFont;
    appearance.menuFont = theme.fontSize;
    appearance.smallFont = theme.smallFont;
    appearance.fontGamma = theme.fontGamma;
    const auto copy = [](auto &destination, std::string_view text) {
        auto size = std::min(destination.size() - 1, text.size());
        while (size < text.size() && (static_cast<unsigned char>(text[size]) & 0xc0) == 0x80) --size;
        std::copy_n(text.begin(), size, destination.begin());
    };
    if (g_) {
        const auto &font = g_->font();
        copy(appearance.fontPath, font.sourcePath());
        copy(appearance.preferredPath, font.preferredPath());
        appearance.preferredFace = font.preferredFaceIndex();
    }
    copy(appearance.presetName, presetName(target));
    for (std::size_t i = 0; i < std::size(gui::presetMenuEntries); ++i)
        copy(appearance.actions[i], L(gui::presetMenuEntries[i].label));
    return appearance;
}

void AppShell::pollNativePresetMenu() {
#ifdef _WIN32
    if (!g_ || !preparedDocument_) return;
    const bool ready = !fileRequest_ && !g().modalOpen();
    const auto update = [&](IInstrument *plugin, PresetTarget target) {
        if (!plugin) return false;
        plugin->setEditorAppearance(nativeEditorAppearance(target));
        if (!ready) return false;
        if (const auto action = plugin->takePresetMenuRequest(); action != PresetAction::None) {
            runPresetAction(std::move(target), action, true);
            g().requestRedraw();
            return true;
        }
        return false;
    };
    const auto &live = *preparedDocument_;
    for (std::size_t i = 0; i < live.channels.size(); ++i) {
        const auto &channel = live.channels[i];
        if ((isPluginKind(channel.kind)) &&
            update(engine_.instrument(i), {PresetTarget::Kind::Channel, channel.id})) return;
    }
    for (std::size_t bus = 0; bus < live.mixer.size(); ++bus)
        for (std::size_t slot = 0; slot < live.mixer[bus].effects.size(); ++slot)
            if (update(engine_.effect(bus, slot),
                {PresetTarget::Kind::PluginEffect, live.mixer[bus].effects[slot].id})) return;
#endif
}
} // namespace cw
