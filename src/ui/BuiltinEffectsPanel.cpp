// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "ui/AppShell.h"
#include "core/BuiltinEffectAutomation.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>

namespace cw {
namespace {
using P = BuiltinEffectParameter;
using gui::Rect;

void drawMixerWaveform(gui::Gui &g, Rect area, const AudioEngine &engine) {
    const auto &t = g.theme();
    auto &draw = g.dl();
    draw.roundFill(area, 4, t.panelInset);
    draw.roundStroke(area, 4, t.border);
    const auto plot = area.shrink(5);
    for (int i = 0; i <= 4; ++i)
        draw.hline(plot.x, plot.right(), plot.y + plot.h * i / 4, t.separator);
    MixerAudioTap::Stereo samples;
    if (!engine.mixerTapSamples(samples) || plot.w < 1) return;
    const auto columns = std::min(unsigned(plot.w), MixerAudioTap::frames);
    for (unsigned channel = 0; channel < 2; ++channel) {
        const auto color = gui::withAlpha(channel ? t.accent : t.green, .72f);
        float previous = plot.cy();
        for (unsigned x = 0; x < columns; ++x) {
            float low = 1.f, high = -1.f;
            for (unsigned i = x * MixerAudioTap::frames / columns; i < (x + 1) * MixerAudioTap::frames / columns; ++i) {
                const float sample = samples[i * 2 + channel];
                const float level = std::isfinite(sample) ? std::clamp(sample, -1.f, 1.f) : 0.f;
                low = std::min(low, level);
                high = std::max(high, level);
            }
            const float px = plot.x + plot.w * float(x) / columns;
            const float middle = plot.cy() - (low + high) * plot.h * .25f;
            if (high > low) draw.vline(px, plot.cy() - high * plot.h * .5f, plot.cy() - low * plot.h * .5f, color);
            if (x) draw.line({px - plot.w / columns, previous}, {px, middle}, color);
            previous = middle;
        }
    }
}

void decayDisplay(gui::Gui &g, Rect area, double preDelay, double decay) {
    const auto &t = g.theme();
    auto &dl = g.dl();
    dl.roundFill(area, 4, t.panelInset);
    dl.roundStroke(area, 4, t.border);
    const Rect plot = area.shrink(9, 6).cutLeft(42).cutBottom(16);
    const double span = std::max(1., std::ceil(preDelay + decay));
    for(int i = 0; i <= 3; ++i) {
        const float y = plot.y + plot.h * float(i) / 3.f;
        const std::string label = std::to_string(-20 * i) + " dB";
        g.label({area.x + 8, y - 7, 36, 14}, label, t.textDim, t.smallFont, gui::Align::Right);
        dl.hline(plot.x, plot.right(), y, t.separator);
    }
    for(int i = 0; i <= 4; ++i) {
        const float x = plot.x + plot.w * float(i) * .25f;
        dl.vline(x, plot.y, plot.bottom(), t.separator);
        char text[32];
        std::snprintf(text, sizeof(text), "%.3g s", span * i * .25);
        g.label({std::clamp(x - 22.f, plot.x, plot.right() - 44.f), plot.bottom() + 2, 44, 14},
                text, t.textDim, t.smallFont, i == 0 ? gui::Align::Left : i == 4 ? gui::Align::Right : gui::Align::Center);
    }
    const float start = plot.x + plot.w * float(preDelay / span);
    const float end = plot.x + plot.w * float((preDelay + decay) / span);
    dl.triangle({start, plot.bottom()}, {start, plot.y}, {end, plot.bottom()}, gui::withAlpha(t.accent, .18f));
    dl.vline(start, plot.y, plot.bottom(), gui::withAlpha(t.accent, .6f));
    dl.line({start, plot.y}, {end, plot.bottom()}, t.accent, 2.f);
    dl.circle({start, plot.y}, 2.5f, t.accent);
}

void reductionDisplay(gui::Gui &g, Rect area, double reduction, const char *title) {
    const auto &t = g.theme();
    auto &dl = g.dl();
    dl.roundFill(area, 4, t.panelInset);
    dl.roundStroke(area, 4, t.border);
    const auto inside = area.shrink(12, 7);
    g.label(inside.takeTop(20), title, t.textDim, t.smallFont);
    char value[48];
    std::snprintf(value, sizeof(value), "%.2f dB", -std::max(0., reduction));
    g.label(inside.takeTop(20), value, t.textBright, t.fontSize, gui::Align::Right);
    auto meter = inside.cutTop(26).takeTop(12);
    dl.roundFill(meter, 2, t.panelLight);
    const float width = meter.w * float(std::clamp(reduction / 24., 0., 1.));
    if(width >= 1)dl.roundFill(meter.takeLeft(width), 2, reduction >= 12 ? t.red : t.accent);
    for(int i = 0; i <= 4; ++i) {
        const float x = meter.x + meter.w * i * .25f;
        dl.vline(x, meter.bottom() + 2, meter.bottom() + 6, t.textDim);
        g.label({std::clamp(x - 18.f, meter.x, meter.right() - 36.f), meter.bottom() + 7, 36, 14},
                std::to_string(-6 * i), t.textDim, t.smallFont,
                i == 0 ? gui::Align::Left : i == 4 ? gui::Align::Right : gui::Align::Center);
    }
}
void compressorDisplay(gui::Gui &g, Rect area, const MixerStrip &strip, const char *inputLabel) {
    const auto &t = g.theme();
    auto &dl = g.dl();
    dl.roundFill(area, 4, t.panelInset);
    dl.roundStroke(area, 4, t.border);
    const auto plot = area.shrink(10, 8).cutLeft(35).cutBottom(16);
    const auto x = [&](double db) {return plot.x + float((db + 60) / 60) * plot.w;};
    const auto y = [&](double db) {return plot.bottom() - float((db + 60) / 60) * plot.h;};
    for(int db = -60; db <= 0; db += 15) {
        dl.vline(x(db), plot.y, plot.bottom(), t.separator);
        dl.hline(plot.x, plot.right(), y(db), t.separator);
        g.label({area.x + 4, y(db) - 6, 33, 12}, std::to_string(db), t.textDim, t.smallFont, gui::Align::Right);
    }
    const gui::Vec2 knee{x(strip.thresholdDb), y(strip.thresholdDb)};
    const double output = strip.thresholdDb - strip.thresholdDb / strip.ratio;
    dl.line({x(-60), y(-60)}, {x(0), y(0)}, t.borderLight);
    dl.line({x(-60), y(-60)}, knee, t.accent, 2);
    dl.line(knee, {x(0), y(output)}, t.accent, 2);
    dl.circle(knee, 3, t.accent);
    g.label(area.shrink(10, 0).takeBottom(18), inputLabel, t.textDim, t.smallFont, gui::Align::Right);
}

void delayDisplay(gui::Gui &g, Rect area, const MixerStrip &strip) {
    const auto &t = g.theme();
    auto &dl = g.dl();
    dl.roundFill(area, 4, t.panelInset);
    dl.roundStroke(area, 4, t.border);
    const auto plot = area.shrink(12, 10).cutBottom(18);
    dl.hline(plot.x, plot.right(), plot.bottom(), t.separator);
    for(int repeat = 0; repeat <= 6; ++repeat) {
        const float x = plot.x + (plot.w - 1) * float(repeat) / 6;
        const double level = repeat == 0 ? 1. - strip.delayMix :
            strip.delayMix * std::pow(strip.delayFeedback, repeat - 1);
        dl.vline(x, plot.y, plot.bottom(), t.separator);
        if(level > 0)dl.vline(x, plot.bottom() - plot.h * float(level), plot.bottom(), repeat ? t.accent : t.textDim, 3);
    }
    char end[32];
    std::snprintf(end, sizeof(end), "%.2f s", strip.delayMs * .006);
    const auto label = area.shrink(12, 0).takeBottom(21);
    g.label(label, "0 s", t.textDim, t.smallFont);
    g.label(label, end, t.textDim, t.smallFont, gui::Align::Right);
}
} // namespace

void AppShell::builtinEffectsPanel() {
    const PresetTarget shown{PresetTarget::Kind::BuiltinEffect, {}, std::size_t(std::max(0, mixerSelection_)), builtinEffectTab_};
    std::string title = L("Built-in effects");
    if (const auto name = presetName(shown); !name.empty()) title += " · " + name;
    gui::WindowTitleButton presetButton{gui::Icon::MoreVertical, L("Presets")};
    auto f = dialog("builtin-effects", title.c_str(), builtinEffectsOpen_, 620, 0, &presetButton);
    if (!f) engine_.selectMixerTap(33);
    if(f) {
        mixerSelection_ = std::clamp(mixerSelection_, 0, int(document_.mixer.size()) - 1);
        std::vector<std::string> targets{L("Master")};
        for(std::size_t i = 1; i < document_.mixer.size(); ++i)
            targets.push_back(std::string(L("Insert")) + " " + std::to_string(i));
        f->combo(L("Mixer track"), mixerSelection_, targets, 0);
        f->spacing(2);
        const std::array<std::string_view,5> tabs{L("EQ"), L("Compressor"), L("Stereo delay"), L("Reverb"), L("Limiter")};
        const auto tabBar=f->row(27);
        builtinEffectTab_ = g().segmented("effect-tab", tabBar, tabs, builtinEffectTab_);
        const bool practice=guide_.open && guide_.wanted=="fx-reverb" && !guide_.observed;
        if(practice){
            guide_.avoid=g().windowContent();
            if(builtinEffectTab_!=3){
                guideMark("fx-reverb",tabBar.cutLeft(tabBar.w*.6f).takeLeft(tabBar.w*.2f));
                if(guide_.layer)guide_.prompt="Click the Reverb tab. The track name above tells you which insert you are editing.";
            }
        }

        const auto bus = std::size_t(mixerSelection_);
        const PresetTarget preset{PresetTarget::Kind::BuiltinEffect, {}, bus, builtinEffectTab_};
        presetMenu(preset, presetButton.bounds, presetButton.clicked, true, true);
        if (builtinEffectTab_ < 4) {
            engine_.selectMixerTap(unsigned(bus), MixerTapPoint(builtinEffectTab_));
            if (device_) g().requestRedraw(1. / 30);
        } else engine_.selectMixerTap(33);
        auto draft = document_.mixer[bus];
        const MixerStrip defaults;
        const bool editable = !recorder_ && !midiTake_ && !pluginTake_ && !exportFuture_.valid();
        if(builtinEffectTab_ == 0) {
            builtinEqPanel(*f, bus, editable);
            endDialog("builtin-effects", f);
            return;
        }
        bool edited = false;
        std::optional<P> automation;
        constexpr std::array activationParameters{P::CompressorEnabled, P::DelayEnabled, P::ReverbEnabled, P::LimiterEnabled};
        const auto selectTab = activationParameters[std::size_t(builtinEffectTab_ - 1)];
        const auto &activation = builtinEffectControl(selectTab);
        const auto &t = g().theme();
        {
            gui::Gui::Scope scope(g(), activation.key);
            const auto header = f->row(25);
            const auto label = L(activation.label);
            const auto toggle = header.takeLeft(g().font().measure(label, t.fontSize) + 33);
            bool enabled = draft.*activation.toggle;
            bool automate = false;
            const bool switched=g().checkbox(label, toggle, enabled, editable);
            edited |= switched;
            if(practice && builtinEffectTab_==3){
                guideMark("fx-reverb",toggle);
                if(guide_.layer)guide_.prompt=guide_.armed?
                    "Press Space to listen if playback stopped. Click the same switch once more to restore the original sound.":
                    "Click the reverb switch once. Listen to the end of each note.";
                if(switched){
                    if(guide_.armed)guide_.observed=true;
                    else guide_.armed=true;
                }
            }
            if(g().controlResetMenu("activation", toggle, editable, editable ? &automate : nullptr)) {
                enabled = defaults.*activation.toggle;
                edited = true;
            }
            if(automate)automation = selectTab;
            draft.*activation.toggle = enabled;
            const auto status = L(enabled ? "Active" : "Bypassed");
            g().label(header.cutLeft(toggle.w), status, enabled ? t.green : t.textDim, t.smallFont, gui::Align::Right);
        }
        auto controls = [&](std::span<const P> parameters) {
            const std::size_t columns = std::min(parameters.size(), f->width() < 440.f ? std::size_t(3) : std::size_t(5));
            constexpr float cardHeight = 92.f, gap = 6.f;
            for(std::size_t first = 0; first < parameters.size(); first += columns) {
                const auto row = f->row(cardHeight);
                const float width = (row.w - gap * float(columns - 1)) / float(columns);
                for(std::size_t i = 0; i < columns && first + i < parameters.size(); ++i) {
                    const auto parameter = parameters[first + i];
                    const auto &control = builtinEffectControl(parameter);
                    gui::Gui::Scope scope(g(), control.key);
                    const Rect card{row.x + (width + gap) * float(i), row.y, width, row.h};
                    g().dl().roundFill(card, 4, t.panelAlt);
                    g().dl().roundStroke(card, 4, t.separator);
                    const auto inner = card.shrink(6, 5);
                    const auto label = L(control.label);
                    g().label(inner.takeTop(18), label, t.text, t.smallFont, gui::Align::Center);
                    double value = control.value(draft);
                    const double defaultValue = control.value(defaults);
                    bool automate = false;
                    bool *action = editable ? &automate : nullptr;
                    bool changed = g().knob("knob", inner.cutTop(19).takeTop(39).centered(36, 36),
                        value, control.minimum, control.maximum, defaultValue, label,
                        control.minimum < 0 && control.maximum > 0 ? gui::KnobStyle::Bipolar : gui::KnobStyle::Unipolar,
                        "", editable, action);
                    changed |= g().number("value", inner.takeBottom(20), value, control.minimum, control.maximum,
                        control.step, control.format, editable, control.unit, {defaultValue, action});
                    if(changed) {
                        control.set(draft, value);
                        edited = true;
                    }
                    if(automate)automation = parameter;
                }
            }
        };
        if (selectTab != P::LimiterEnabled) {
            f->heading(L("Output waveform"));
            drawMixerWaveform(g(), f->row(94), engine_);
        }
        if(selectTab == P::CompressorEnabled) {
            compressorDisplay(g(), f->row(106), draft, L("Input level (dB)"));
            reductionDisplay(g(), f->row(78), engine_.gainReduction(bus), L("Gain reduction"));
            const std::array compressor{P::Threshold, P::Ratio, P::CompressorAttack, P::CompressorRelease};
            controls(compressor);
            std::vector<std::string> sources{L("Self (no external input)")};
            for(std::size_t i = 1; i < document_.mixer.size(); ++i)sources.push_back(targets[i]);
            int source = std::max(0, draft.sidechain);
            f->pushDisabled(!editable);
            if(f->combo(L("Sidechain insert"), source, sources, 0)) {
                draft.sidechain = source ? source : -1;
                edited = true;
            }
            f->popDisabled();
        } else if(selectTab == P::DelayEnabled) {
            f->heading(L("Echo levels"));
            delayDisplay(g(), f->row(108), draft);
            const std::array delay{P::DelayTime, P::DelayFeedback, P::DelayMix};
            controls(delay);
            f->pushDisabled(!editable);
            const bool eighth = f->smallButton("1/8");
            f->sameLine();
            const bool quarter = f->smallButton("1/4");
            if(eighth || quarter) {
                const double bpm = TempoMap(document_).bpmAt(playbackBeat());
                draft.delayMs = std::clamp((eighth ? 30000 : 60000) / bpm, 1., 2000.);
                edited = true;
            }
            f->popDisabled();
        } else if(selectTab == P::LimiterEnabled) {
            reductionDisplay(g(), f->row(78), engine_.limiterReduction(bus), L("Gain reduction"));
            f->spacing(3);
            const std::array limiter{P::Drive, P::Ceiling, P::Lookahead, P::Release};
            controls(limiter);
            f->dim(L("Stereo-linked sample-peak limiter. True-peak oversampling is not enabled."));
        } else {
            f->heading(L("Decay envelope"));
            decayDisplay(g(), f->row(99), draft.reverbPreDelayMs * .001, draft.reverbRt60);
            f->spacing(3);
            const std::array space{P::WetMix, P::Decay, P::PreDelay, P::Room};
            controls(space);
            f->heading(L("Reverb tone and diffusion"));
            const std::array tone{P::LowCut, P::HighCut, P::Damping, P::Modulation, P::Reflections};
            controls(tone);
        }

        if(edited) {
            const auto &current = document_.mixer[bus];
            const bool rebuild = (draft.reverbEnabled && draft.reverbEnabled != current.reverbEnabled && !engine_.hasPreparedReverb(bus)) ||
                (draft.limiterEnabled && draft.limiterEnabled != current.limiterEnabled && !engine_.hasPreparedLimiter(bus)) ||
                (draft.limiterLookaheadMs != current.limiterLookaheadMs && engine_.hasPreparedLimiter(bus) &&
                 !engine_.canUpdateLimiterLookahead(bus, draft.limiterLookaheadMs));
            if(rebuild) {stop(); engine_.releasePrepared(); preparedDocument_.reset();}
            if(!mixBefore_)mixBefore_ = document_;
            document_.mixer[bus] = std::move(draft);
            mixEdited_ = true;
        }
        if(automation) {
            try {
                const auto key = builtinEffectKey({bus, *automation});
                auto lane = std::ranges::find(document_.automation, key, &AutomationLane::parameter);
                if(lane == document_.automation.end() || lane->points.empty()) {
                    stop();
                    ensureAutomation({}, key, builtinEffectControl(*automation).value(document_.mixer[bus]));
                    lane = std::ranges::find(document_.automation, key, &AutomationLane::parameter);
                }
                if(lane != document_.automation.end())openAutomationClip(&*lane);
            } catch(const std::exception &error) {status_ = L(error.what());}
        }
    }
    endDialog("builtin-effects", f);
}
} // namespace cw
