// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "ui/AppShell.h"
#include "gui/PresetMenu.h"
#include "core/BuiltinEffectAutomation.h"
#include "core/EffectAutomationTarget.h"
#include "core/EqAutomationTarget.h"
#include "core/Paths.h"
#include "core/PluginFormat.h"
#include "plugins/PluginHost.h"
#include "plugins/OutputRouting.h"
#include "plugins/RemoteInstrument.h"
#include "project/ProjectIO.h"
#include "project/BundledAssets.h"
#ifdef _WIN32
#include "platform/windows/WindowOwner.h"
#endif
#include <algorithm>
#include <nlohmann/json.hpp>

namespace cw {
namespace {
using gui::Icon;
using P = BuiltinEffectParameter;
constexpr std::array presetTabs{"eq", "compressor", "stereo-delay", "reverb", "limiter"};

bool usesPresetShortcut(const std::filesystem::path &folder, const std::filesystem::path &shortcut) {
    const auto selected = folder.lexically_normal().make_preferred();
    const auto configured = shortcut.lexically_normal().make_preferred();
#ifdef _WIN32
    return CompareStringOrdinal(selected.c_str(), -1, configured.c_str(), -1, TRUE) == CSTR_EQUAL;
#else
    return selected == configured;
#endif
}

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

constexpr auto invalidPreset = "Invalid Centweave preset file.";
constexpr auto mismatchedPreset = "This preset is for a different instrument or effect.";
constexpr auto missingPresetTarget = "The preset target is no longer available.";

Document readPreset(const std::filesystem::path &path, const std::filesystem::path &base, const std::string &category) {
    auto data = loadPresetData(path);
    if (data["target"] != category) throw std::runtime_error(mismatchedPreset);
    auto saved = parseProjectData(std::move(data["project"]));
    normalizeBundledAssets(saved, base, true);
    return saved;
}

void copyChannelTone(Channel &dest, const Channel &source) {
    dest.bank = source.bank;
    dest.preset = source.preset;
    dest.gain = source.gain;
    dest.pan = source.pan;
    dest.sampler = source.sampler;
    dest.sf2Tone = source.sf2Tone;
    dest.pluginState = source.pluginState;
}

// Read data without opening a module specified by the preset. Only the
// matching instrument or effect from the project is eligible for loading.
using PluginPatch = std::variant<Channel, PluginSlot>;
PluginPatch readPluginPatch(PluginPatch current, const std::filesystem::path &path,
                            const std::string &category, const std::filesystem::path &base) {
    const auto saved = readPreset(path, base, category);
    if (auto *channel = std::get_if<Channel>(&current)) {
        if (saved.channels.size() != 1) throw std::runtime_error(invalidPreset);
        const auto &source = saved.channels.front();
        if (channel->kind != source.kind || channel->preset != source.preset ||
            !samePresetPlugin(base, channel->asset, source.asset))
            throw std::runtime_error(mismatchedPreset);
        copyChannelTone(*channel, source);
    } else {
        auto &slot = std::get<PluginSlot>(current);
        if (saved.mixer.empty() || saved.mixer.front().effects.size() != 1)
            throw std::runtime_error(invalidPreset);
        const auto &source = saved.mixer.front().effects.front();
        if (slot.index != source.index || !samePresetPlugin(base, slot.asset, source.asset))
            throw std::runtime_error(mismatchedPreset);
        slot.state = source.state;
        slot.enabled = source.enabled;
    }
    return current;
}

void checkPresetPorts(PluginPatch &patch, IInstrument &candidate) {
    if (auto *channel = std::get_if<Channel>(&patch)) {
        const auto ports = candidate.outputBusInfo();
        if (channel->kind == "clap" && !channel->pluginOutputIds.empty()) {
            *channel = reconcileOutputPorts(*channel, ports);
        } else if (channel->kind == "vst3" && !channel->vst3OutputIdentities.empty()) {
            (void)resolveVst3OutputRoutes(*channel, ports);
        } else if (!channel->pluginOutputRoutes.empty() && channel->pluginOutputRoutes.size() != ports.size()) {
            throw std::runtime_error("Preset output layout is incompatible with this channel's routing.");
        }
    } else {
        const auto inputs = candidate.inputBusInfo();
        for (const auto &route : std::get<PluginSlot>(patch).inputRoutes) {
            const auto found = std::ranges::find_if(inputs, [&](const auto &port) {
                const auto index = std::size_t(&port - inputs.data());
                return index > 0 && !port.main && (route.stableId ?
                    port.stableId && port.id == route.input : index == route.input);
            });
            if (found == inputs.end()) throw std::runtime_error("Preset input layout is incompatible with this effect's routing.");
        }
    }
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
    try {
        if (!presetEditAllowed()) throw std::runtime_error(L("Finish the current operation before using presets."));
        const auto channel = std::ranges::find(document_.channels, target.id, &Channel::id);
        const auto effect = effectLocation(document_, target.id);
        if ((target.kind == Kind::Channel && channel == document_.channels.end()) ||
            (target.kind == Kind::PluginEffect && !effect) ||
            (target.kind == Kind::BuiltinEffect && target.bus >= document_.mixer.size()))
            throw std::runtime_error(L(missingPresetTarget));
        const auto category = target.kind == Kind::Channel ? "channel-" + channel->kind :
            target.kind == Kind::PluginEffect ? std::string("plugin-effect") : "effect-" + std::string(presetTabs.at(target.tab));
        // This is a shortcut, not necessarily the selected folder. Browsing,
        // cancelling or saving elsewhere must not touch an offline preset root.
        auto directory = storageDirectory(StorageLocation::Presets) / "presets" / category;
        if (action == PresetAction::Favorite || action == PresetAction::BrowseFavorites) directory /= "favorites";
        const bool saving = action == PresetAction::Save || action == PresetAction::Favorite;
        const bool plugin = target.kind == Kind::PluginEffect ||
            (target.kind == Kind::Channel && isPluginKind(channel->kind));
        if (saving) {
            saveCurrentPreset(target, action, category, directory, plugin);
            return;
        }
        requestFile(FileDialogKind::PresetOpen, [this, target, category, plugin, reopenEditor](const auto &path) {
            try {
                if (!presetEditAllowed()) throw std::runtime_error("Finish the current operation before using presets.");
                if (plugin) {
                    loadPluginPreset(target, category, path, reopenEditor);
                    return;
                }
                const auto saved = readPreset(path, base_, category);
                auto draft = document_;
                bool rebuild = false;
                if (target.kind == Kind::Channel) {
                    const auto it = std::ranges::find(draft.channels, target.id, &Channel::id);
                    if (it == draft.channels.end()) throw std::runtime_error(missingPresetTarget);
                    if (saved.channels.size() != 1) throw std::runtime_error(invalidPreset);
                    const auto &source = saved.channels.front();
                    if (it->kind != source.kind) throw std::runtime_error(mismatchedPreset);
                    if (!source.asset.empty()) {
                        if (source.asset.find('\0') != std::string::npos ||
                            !std::filesystem::is_regular_file(base_ / pathFromUtf8(source.asset)))
                            throw std::runtime_error("The preset's audio source could not be found.");
                        if (source.asset != it->asset && (it->recordedTakes ||
                            std::ranges::any_of(draft.audioComps, [&](const auto &comp) {return comp.channelId == it->id;})))
                            throw std::runtime_error("This preset would replace a recording or comp source.");
                        it->asset = source.asset;
                    }
                    copyChannelTone(*it, source);
                } else {
                    if (target.bus >= draft.mixer.size()) throw std::runtime_error(missingPresetTarget);
                    if (saved.mixer.empty()) throw std::runtime_error(invalidPreset);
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
                    if (rebuild) {
                        if (playing_ || paused_) seekBeat_ = playbackBeat();
                        stop();
                        engine_.releasePrepared();
                        preparedDocument_.reset();
                    }
                    auto before = std::exchange(document_, std::move(draft));
                    changed(std::move(before));
                }
                presetNames_[target] = pathToUtf8(path.stem());
                status_ = L("Preset loaded.");
            } catch (const std::exception &e) {status_ = L(e.what());}
        }, directory);
    } catch (const std::exception &e) {status_ = L(e.what());}
}

void AppShell::saveCurrentPreset(PresetTarget target, PresetAction action, const std::string &category,
                                 const std::filesystem::path &directory, bool plugin) {
    const auto capture = [this, target, category] {
        using Kind = PresetTarget::Kind;
        const auto channel = std::ranges::find(document_.channels, target.id, &Channel::id);
        const auto effect = effectLocation(document_, target.id);
        if ((target.kind == Kind::Channel && (channel == document_.channels.end() ||
             category != "channel-" + channel->kind)) ||
            (target.kind == Kind::PluginEffect && !effect) ||
            (target.kind == Kind::BuiltinEffect && target.bus >= document_.mixer.size()))
            throw std::runtime_error(L(missingPresetTarget));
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
        return snapshot;
    };
    const auto write = [base = base_, category, directory, action](Document saved, const std::filesystem::path &path) {
        auto destination = path;
        // The name field also accepts a path without visiting the shortcut.
        // Only create our own directory, never arbitrary missing parents.
        if (usesPresetShortcut(path.parent_path(), directory))
            std::filesystem::create_directories(directory);
        if (action == PresetAction::Favorite) {
            std::error_code ignored;
            if (!std::filesystem::equivalent(path.parent_path(), directory, ignored))
                throw std::runtime_error("Save favorites in the preset favorites folder.");
            destination = directory / path.filename();
        }
        normalizeBundledAssets(saved, base);
        nlohmann::json data = {{"format", "Centweave preset"}, {"version", 1}, {"target", category}};
        data["project"] = projectData(saved, false);
        savePresetData(data, destination);
    };
    const auto complete = [this, target, action](const auto &path) {
        presetNames_[target] = pathToUtf8(path.stem());
        status_ = L(action == PresetAction::Favorite ? "Preset added to favorites." : "Preset saved.");
    };
#ifdef _WIN64
    if (plugin) {
        // Choosing a file (or cancelling) must not interrupt playback. Capture
        // the live receiver only after the user accepts the destination.
        requestFile(FileDialogKind::PresetSave, [this, capture, write, complete](const auto &path) {
            const auto start = [this, path, capture, write, complete] {
                if (audioGraphEdit_->closeRequested) return;
                auto task = std::make_shared<std::future<void>>();
                audioGraphEdit_->writingPreset = true;
                audioGraphEdit_->pollValidation = [this, task, path, complete] {
                    if (task->wait_for(std::chrono::seconds(0)) != std::future_status::ready) return false;
                    task->get();
                    complete(path);
                    audioGraphEdit_->appliedStatus = status_;
                    return true;
                };
                *task = std::async(std::launch::async, write, capture(), path);
            };
            if (!presetEditAllowed() || !beginAudioGraphEdit(L("Save preset as..."), pathToUtf8(path.stem()), start))
                throw std::runtime_error("Plugin is in use");
        }, directory);
        return;
    }
#else
    if (plugin) capturePluginStates();
#endif
    requestFile(FileDialogKind::PresetSave, [saved = capture(), write, complete](const auto &path) {
        write(saved, path);
        complete(path);
    }, directory);
}

void AppShell::loadPluginPreset(PresetTarget target, const std::string &category, const std::filesystem::path &path,
                                bool reopenEditor) {
    const auto start = [this, target, category, path, reopenEditor] {
        const auto current = [&]() -> PluginPatch {
            if (target.kind == PresetTarget::Kind::Channel) {
                auto it = std::ranges::find(document_.channels, target.id, &Channel::id);
                if (it != document_.channels.end() && isPluginKind(it->kind) && category == "channel-" + it->kind)
                    return *it;
            } else if (auto at = effectLocation(document_, target.id)) {
                return document_.mixer[at->bus].effects[at->slot];
            }
            throw std::runtime_error(missingPresetTarget);
        };
        auto original = std::make_shared<const PluginPatch>(current());
        const auto worker = pluginWorkerExecutable();
        const auto rate = device_ ? device_->sampleRate() : 48000.;
        const auto bridge = device_ ? device_->pluginBridgeFrames() : 512u;
        const auto *instrument = std::get_if<Channel>(original.get());
        const bool handoff = device_ && !midiMonitoring() && (!instrument || !hasPluginInputHistory(*instrument));
        struct ReadyPreset {
            PluginPatch patch;
            PreparedProjectPlugin plugin;
            std::filesystem::path worker;
        };
        auto check = [original, path, category, base = base_, worker, rate, bridge, handoff,
                      host = pluginWorkerExecutable(true), editor = instrument ? playbackEditorOwner() : 0] {
            ReadyPreset result{readPluginPatch(*original, path, category, base), {}, worker};
            auto &plugin = result.plugin;
            const auto *channel = std::get_if<Channel>(&result.patch);
            if (channel) {
                plugin = {channel->id, base / pathFromUtf8(channel->asset), channel->pluginState, channel->preset};
            } else {
                const auto &slot = std::get<PluginSlot>(result.patch);
                plugin = {slot.id, base / pathFromUtf8(slot.asset), slot.state, slot.index};
            }
#ifdef _WIN64
            if (worker.empty() && pluginFileKind(plugin.path) == "vst2" &&
                pluginWorkerExecutableFor(host, plugin.path) != host) result.worker = host;
#endif
            if (result.worker.empty()) {
                plugin.loadNative(rate, bridge, handoff && channel);
                checkPresetPorts(result.patch, *plugin.native);
            } else {
                // A bridge's control owner must be the GUI thread. Load its
                // process here, then adopt it there before reading cached ports.
                const std::atomic<bool> cancel{false};
                plugin.load(result.worker, rate, cancel, handoff && channel, false, editor);
            }
            return result;
        };
        auto apply = [this, target, original, path, reopenEditor](PluginPatch patch) {
            auto draft = document_;
            if (auto *channel = std::get_if<Channel>(&patch)) {
                auto it = std::ranges::find(draft.channels, target.id, &Channel::id);
                if (it == draft.channels.end() || *it != std::get<Channel>(*original))
                    throw std::runtime_error(missingPresetTarget);
                *it = std::move(*channel);
            } else {
                const auto at = effectLocation(draft, target.id);
                if (!at || draft.mixer[at->bus].effects[at->slot] != std::get<PluginSlot>(*original))
                    throw std::runtime_error(missingPresetTarget);
                draft.mixer[at->bus].effects[at->slot] = std::move(std::get<PluginSlot>(patch));
            }
            validate(draft);
            if (draft != document_) {
#ifndef _WIN64
                if (playing_ || paused_) seekBeat_ = playbackBeat();
                stop();
                engine_.releasePrepared();
                preparedDocument_.reset();
#endif
                auto before = std::exchange(document_, std::move(draft));
                changed(std::move(before));
            }
            if (target.kind == PresetTarget::Kind::Channel) {
                const auto ch = std::ranges::find(document_.channels, target.id, &Channel::id);
                if (ch != document_.channels.end() && ch->autoPluginPitch)
                    trackPluginPitch(ch->id, &ch->pluginState);
            }
            if (reopenEditor) pendingPluginEditorId_ = target.id;
            presetNames_[target] = pathToUtf8(path.stem());
            status_ = L("Preset loaded.");
            if (audioGraphEdit_) audioGraphEdit_->appliedStatus = status_;
        };
        const auto finish = [this, apply = std::move(apply), handoff, rate, bridge](ReadyPreset result) {
            auto initial = result.plugin.takePlayback(result.worker, rate, bridge);
            try {
                if (!result.worker.empty()) checkPresetPorts(result.patch, *initial.source);
                if (!audioGraphEdit_ || !audioGraphEdit_->closeRequested) {
#ifdef _WIN64
                    const auto *slot = std::get_if<PluginSlot>(&result.patch);
                    const bool enabled = !slot || slot->enabled;
#endif
                    apply(std::move(result.patch));
#ifdef _WIN64
                    // Let the normal rebuild consume exactly the instance that
                    // accepted this patch. Never reuse a preview or MIDI seed.
                    if (handoff && enabled && audioGraphEdit_->modified && device_ && !midiMonitoring() &&
                        device_->sampleRate() == rate && device_->pluginBridgeFrames() == bridge)
                        audioGraphEdit_->validatedPreset = std::move(initial);
#endif
                }
            } catch (...) {
                nativeSourceStaging_.retire(std::move(initial.source));
                throw;
            }
            nativeSourceStaging_.retire(std::move(initial.source));
        };
#ifdef _WIN64
        auto task = std::make_shared<std::future<ReadyPreset>>();
        audioGraphEdit_->pollValidation = [task, finish] {
            if (task->wait_for(std::chrono::seconds(0)) != std::future_status::ready) return false;
            finish(task->get());
            return true;
        };
        if (worker.empty()) {
            const auto module = std::visit([&](const auto &item) {return base_ / pathFromUtf8(item.asset);}, *original);
            auto &owner = replacementThreads_.forLoad(module, target.kind == PresetTarget::Kind::PluginEffect ? &directPlugins_ : nullptr);
            *task = owner.submit(std::move(check));
        } else *task = std::async(std::launch::async, std::move(check));
#else
        finish(check());
#endif
    };
#ifdef _WIN64
    if (!beginAudioGraphEdit(L("Loading plugin..."), pathToUtf8(path.stem()), start))
        throw std::runtime_error("Plugin is in use");
#else
    capturePluginStates();
    start();
#endif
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
    if (!g_) return;
    // Borrowed and PAT-only receivers can miss the initial appearance
    // refresh too. They are outside the main graph while PAT owns them.
    if (rollPreview_ && (patternSourceMask_ || !patternPluginEditors_.empty())) {
        for (std::size_t i = 0; i < document_.channels.size(); ++i) {
            const auto &id = document_.channels[i].id;
            if (!usingProjectSource(i) && !patternPluginEditors_.contains(id)) continue;
            if (auto *editor = patternPluginEditor(id))
                editor->setEditorAppearance(nativeEditorAppearance({PresetTarget::Kind::Channel, id}));
        }
    }
    if (!preparedDocument_) return;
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
