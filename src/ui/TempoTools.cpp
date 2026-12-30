// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "ui/AppShell.h"
#include "core/Paths.h"
#include "core/PatternEdit.h"
#include "instruments/sampler/SampleFileReader.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <numeric>
#include <stdexcept>
#include <utility>

namespace cw {
namespace {
constexpr std::array<std::pair<int, int>, 5> tempoRanges{{{50, 300}, {50, 100}, {75, 150}, {100, 200}, {150, 300}}};
constexpr std::array<const char *, 5> rangeLabels{"Automatic tempo range", "50–100 BPM", "75–150 BPM", "100–200 BPM", "150–300 BPM"};
constexpr std::array tapMeters{std::pair{2,4},std::pair{3,4},std::pair{4,4},std::pair{5,4},
                               std::pair{7,4},std::pair{6,8},std::pair{7,8},std::pair{9,8},std::pair{12,8}};
const std::vector<std::string> tapMeterLabels{"2/4","3/4","4/4","5/4","7/4","6/8","7/8","9/8","12/8"};
std::string bpmText(double bpm, const char *format = "%.2f BPM") {
    char label[48];
    std::snprintf(label, sizeof(label), format, bpm);
    return label;
}
float tapPadScale(double sinceTap, std::optional<double> heldFor) {
    const auto easeOut = [](float progress) {
        const auto remaining = 1.f - progress;
        return 1.f - remaining * remaining * remaining;
    };
    if (heldFor) return std::lerp(1.f, .91f, easeOut(float(std::clamp(*heldFor / .045, 0., 1.))));
    if (sinceTap < .065) return std::lerp(.91f, 1.10f, easeOut(float(sinceTap / .065)));
    const float settle = float(std::clamp((sinceTap - .065) / .17, 0., 1.));
    return std::lerp(1.10f, 1.f, settle * settle * (3.f - 2.f * settle));
}

std::vector<double> tempoOnsets(SampleFileReader &source, std::uint64_t frames, double hopSeconds) {
    const auto rate = source.info().sampleRate;
    const auto hop = std::max(1, int(std::lround(rate * hopSeconds)));
    const auto lowAlpha = 1 - std::exp(-2 * 3.141592653589793 * 180 / rate);
    const auto midAlpha = 1 - std::exp(-2 * 3.141592653589793 * 2000 / rate);
    std::vector<float> pcm(8192 * 2);
    std::vector<double> onsets;
    std::array<double, 3> energy{}, last{};
    std::array<double, 2> low{}, mid{};
    int count = 0;
    for (std::uint64_t done = 0; done < frames;) {
        const auto block = std::min<std::uint64_t>(8192, frames - done);
        source.read(std::span(pcm).first(std::size_t(block) * 2));
        for (std::size_t i = 0; i < std::size_t(block); ++i) {
            for (std::size_t channel = 0; channel < 2; ++channel) {
                const double sample = pcm[2*i + channel];
                low[channel] += lowAlpha * (sample - low[channel]);
                mid[channel] += midAlpha * (sample - mid[channel]);
                const double band = mid[channel] - low[channel], treble = sample - mid[channel];
                energy[0] += low[channel] * low[channel];
                energy[1] += band * band;
                energy[2] += treble * treble;
            }
            if (++count != hop) continue;
            double flux = 0;
            for (std::size_t band = 0; band < energy.size(); ++band) {
                const auto level = std::log1p(40 * std::sqrt(energy[band] / (2 * hop)));
                flux += std::max(0., level - last[band]) * (band == 0 ? 1.3 : 1.);
                last[band] = level;
            }
            onsets.push_back(flux);
            energy = {};
            count = 0;
        }
        done += block;
    }
    if (!onsets.empty()) onsets.front() = 0.;
    return onsets;
}

std::array<std::pair<double, double>, 5> tempoCandidates(const std::vector<double> &onsets, double hop) {
    std::array<std::pair<double, double>, 5> output{};
    if (onsets.size() < std::size_t(3 / hop)) return output;
    const double mean = std::accumulate(onsets.begin(), onsets.end(), 0.) / double(onsets.size());
    if (mean < 1e-6 || std::ranges::count_if(onsets, [&](double x) { return x > 3 * mean; }) < 3) return output;
    std::vector<double> normalized;
    normalized.reserve(onsets.size());
    for (double x : onsets) normalized.push_back(x - mean);
    const int first = int(60 / (300 * hop)) - 2, last = int(120 / (50 * hop)) + 3;
    std::vector<double> correlation(std::size_t(last + 1));
    for (int lag = first; lag <= last; ++lag) {
        double dot = 0, xx = 0, yy = 0;
        for (std::size_t i = std::size_t(lag); i < normalized.size(); ++i) {
            const double x = normalized[i], y = normalized[i - std::size_t(lag)];
            dot += x * y; xx += x * x; yy += y * y;
        }
        if (xx > 0 && yy > 0) correlation[std::size_t(lag)] = dot / std::sqrt(xx * yy);
    }
    for (std::size_t i = 0; i < tempoRanges.size(); ++i) {
        const auto [lo, hi] = tempoRanges[i];
        for (int lag = int(std::floor(60 / (hi * hop))); lag <= int(std::ceil(60 / (lo * hop))); ++lag) {
            const double a = correlation[std::size_t(lag - 1)], b = correlation[std::size_t(lag)], c = correlation[std::size_t(lag + 1)];
            if (b < .10 || b < a || b < c) continue;
            const double dx = a + c < 2*b ? std::clamp(.5 * (a-c) / (a-2*b+c), -.5, .5) : 0.;
            const double bpm = 60 / ((lag + dx) * hop);
            if (bpm < lo - .5 || bpm > hi + .5) continue;
            const double harmonic = std::max(0., correlation[std::size_t(2*lag)]);
            const double preference = i == 0 ? .07 * std::max(0., 1 - std::abs(std::log2(bpm / 120))) : 0.;
            const double score = b + .18 * harmonic + preference;
            if (score > output[i].second) output[i] = {std::clamp(bpm, double(lo), double(hi)), score};
        }
    }
    return output;
}
}

void AppShell::applyToolBpm(double bpm) {
    if (recordingOwnsTimeline() || pluginTake_ || exportFuture_.valid()) return;
    if (!std::isfinite(bpm) || bpm < Document::minBpm || bpm > Document::maxBpm) return;
    const auto before = document_;
    document_.bpm = std::round(bpm * 1000) / 1000;
    if (!document_.tempo.empty() && document_.tempo.front().at == Beat{})
        document_.tempo.front().bpm = document_.bpm;
    changed(before);
}

void AppShell::startAudioTempo(std::filesystem::path path, const Channel *channel, bool fit) {
    if (audioTempoJob_.valid()) {
        if (audioTempoDraft_) showPanel("detect-audio-tempo", audioTempoDraft_->open);
        return;
    }
    AudioTempoDraft draft;
    draft.path = std::move(path);
    draft.fit = fit;
    if (channel) {
        draft.channel = channel->id;
        draft.asset = channel->asset;
        draft.bpm = channel->sampler.sourceBpm;
    } else draft.bpm = document_.bpm;
    const double from = channel ? channel->sampler.startSeconds : 0;
    const double until = channel ? channel->sampler.endSeconds : 0;
    audioTempoJob_ = std::async(std::launch::async, [file = draft.path, from, until] {
        SampleFileReader reader(file);
        const auto &info = reader.info();
        const double rate = info.sampleRate;
        const double length = double(info.frames) / rate;
        const auto first = std::uint64_t(std::min(length, from) * rate);
        const auto last = until ? std::min(info.frames, std::uint64_t(std::min(length, until) * rate)) : info.frames;
        if (last <= first) throw std::runtime_error("No audio in the selected source.");
        const double hop = std::round(rate * .01) / rate;
        reader.seek(first);
        const auto found = tempoCandidates(tempoOnsets(reader, std::min(last-first, std::uint64_t(rate * 120)), hop), hop);
        AudioTempoResult output;
        output.seconds = double(last-first) / rate;
        for (std::size_t i = 0; i < found.size(); ++i) output.candidates[i] = {found[i].first, found[i].second};
        return output;
    });
    audioTempoDraft_ = std::move(draft);
    showPanel("detect-audio-tempo", audioTempoDraft_->open);
}

void AppShell::applyAudioTempo(const AudioTempoDraft &draft, double bpm, bool fit) {
    if (recordingOwnsTimeline() || pluginTake_ || exportFuture_.valid()) return;
    if (draft.channel.empty()) { applyToolBpm(bpm); return; }
    auto next = document_;
    const auto channel = std::ranges::find(next.channels, draft.channel, &Channel::id);
    if (channel == next.channels.end() || channel->asset != draft.asset || channel->kind != "sampler")
        throw std::runtime_error("The source audio changed. Detect its tempo again.");
    if (bpm && (!std::isfinite(bpm) || bpm < 20 || bpm > 999)) throw std::runtime_error("Enter a source BPM from 20 to 999.");
    auto &settings = channel->sampler;
    const auto old = settings;
    if (bpm) settings.sourceBpm = bpm;
    settings.tempoSync = bpm && (fit || old.tempoSync);
    if (old.tempoSync != settings.tempoSync || (settings.tempoSync && old.sourceBpm != settings.sourceBpm)) {
        const TempoMap tempo(next);
        for (auto &pattern : next.patterns) {
            if (audioClipChannelId(pattern) != channel->id || pattern.notes.size() != 1) continue;
            auto &note = pattern.notes.front();
            if (note.start != Beat{} || note.channelId != channel->id) continue;
            const auto previous = note.duration;
            const auto fullClip = [&](const Clip &clip) {
                return clip.patternId == pattern.id && !clip.repeat && clip.sourceOffset == Beat{} &&
                       clip.sliceGroup.empty() && clip.length == previous;
            };
            const auto first = std::ranges::find_if(next.clips, fullClip);
            if (first == next.clips.end()) continue;
            const double origin = first->start.value(), startSeconds = tempo.secondsAt(origin);
            const double sourceSeconds = old.tempoSync ? previous.value() * 60 / old.sourceBpm :
                tempo.secondsAt(origin + previous.value()) - startSeconds;
            const double beats = settings.tempoSync ? sourceSeconds * settings.sourceBpm / 60 :
                tempo.beatAt(startSeconds + sourceSeconds) - origin;
            note.duration = Beat::fromDouble(std::max(1. / 480., beats));
            for (auto &clip : next.clips) if (fullClip(clip)) clip.length = note.duration;
        }
    }
    validate(next);
    auto before = std::exchange(document_, std::move(next));
    changed(before);
}

void AppShell::tempoToolsPanels() {
    using gui::ButtonStyle;
    const bool locked = recordingOwnsTimeline() || pluginTake_ || exportFuture_.valid();
    if (tapTempoOpen_) {
        auto form = dialog("tap-tempo", L("Tap tempo"), tapTempoOpen_, 352);
        if (form) {
            auto &f = *form;
            auto &ui = g();
            auto &draw = ui.dl();
            const auto &theme = ui.theme();
            if(f.combo(L("Time signature"),tapTempoMeter_,tapMeterLabels,2)) {
                tempoTaps_.clear();
                tapTempoBeat_=0;
                tappedBpm_=0.;
            }
            const auto [numerator,denominator]=tapMeters[std::size_t(tapTempoMeter_)];
            const auto pad = f.row(124);
            if (ui.button("##tap-pad", pad, ButtonStyle::Flat, true, L("Tap on each beat"), 0.f)) {
                const auto now = g().time();
                if (tempoTaps_.empty() || now - tempoTaps_.back() > 3.) {
                    tempoTaps_.clear();
                    tapTempoBeat_=0;
                    tappedBpm_=0.;
                }
                if (tempoTaps_.empty() || now - tempoTaps_.back() >= .1) {
                    tempoTaps_.push_back(now);
                    tapTempoBeat_=tapTempoBeat_%unsigned(numerator)+1;
                    if(device_ && !latencyProbe_) {
                        try {device_->previewMetronomeClick(tapTempoBeat_==1);}
                        catch(const std::exception &e) {status_=L(e.what());}
                    }
                }
                if (tempoTaps_.size() > 9) tempoTaps_.erase(tempoTaps_.begin());
                if (tempoTaps_.size() >= 3) {
                    std::vector<double> intervals;
                    for (std::size_t i = 1; i < tempoTaps_.size(); ++i) intervals.push_back(tempoTaps_[i]-tempoTaps_[i-1]);
                    std::ranges::sort(intervals);
                    const auto middle = intervals.size()/2;
                    const double interval=intervals.size()%2 ? intervals[middle] : (intervals[middle-1]+intervals[middle])*.5;
                    tappedBpm_=60./interval*4./denominator;
                }
            }
            const bool hover = ui.hoverable(pad);
            const bool held = ui.isActive(ui.id("##tap-pad")) && ui.down(0);
            if (held && !tapPadHeldSince_) tapPadHeldSince_ = ui.time();
            if (!held) tapPadHeldSince_.reset();
            const auto heldFor = tapPadHeldSince_ ? std::optional{ui.time() - *tapPadHeldSince_} : std::nullopt;
            const double age = tempoTaps_.empty() ? 1. : std::max(0., ui.time() - tempoTaps_.back());
            const float pulse = float(std::clamp(1. - age / .30, 0., 1.));
            const float scale = tapPadScale(age, heldFor);
            if (pulse > 0 || (heldFor && *heldFor < .045)) ui.requestRedraw(1. / 60);

            const auto card = gui::mix(theme.panel, theme.field, .55f);
            const auto border = gui::mix(theme.border, theme.accent, hover ? .46f : .16f);
            // The flat button also paints on hover/press. Keep both layers
            // square and animate only the circular target, never the card.
            draw.gradient(pad, gui::mix(card, theme.buttonTop, hover ? .28f : .16f), card);
            draw.stroke(pad, theme.border);
            const auto readout = pad.cutLeft(16).cutRight(120);
            ui.label(readout.cutTop(10).takeTop(22), "BPM", theme.textDim, theme.smallFont);
            ui.label(readout.cutTop(30).takeTop(48), tappedBpm_ ? bpmText(tappedBpm_, "%.2f") : "—",
                     tappedBpm_ ? theme.textBright : theme.textDim, 38);

            const float marksY = readout.bottom() - 27;
            const float step=std::min(13.f,readout.w/numerator);
            for (int i=0;i<numerator;++i) {
                draw.fill({readout.x+i*step,marksY,step-3,3},
                          unsigned(i)<tapTempoBeat_ ? theme.accent : gui::mix(theme.border,card,.22f));
            }

            const gui::Vec2 target{pad.right() - 61, pad.cy()};
            const float radius = 38 * scale;
            draw.circle(target, radius, gui::mix(theme.buttonTop, theme.field, held ? .58f : hover ? .20f : .42f));
            draw.ring(target, radius, gui::mix(border, theme.accent, hover ? .65f : .3f), held ? 1.5f : 1.f);
            draw.ring(target, 33 * scale, gui::withAlpha(theme.accent, .18f + pulse * .38f));
            if (!held && pulse > 0) draw.ring(target, radius + (1 - pulse) * 9, gui::withAlpha(theme.accent, .58f * pulse), 2);
            const float labelHalfWidth = 31 * scale;
            const float labelHalfHeight = 13 * scale;
            ui.label({target.x - labelHalfWidth, target.y - labelHalfHeight, 2 * labelHalfWidth, 2 * labelHalfHeight},
                     L("Tap beat"), theme.textBright, int(std::lround(15 * scale)), gui::Align::Center);

            f.spacing(4);
            gui::Row controls(f.row(28), 6);
            const auto apply = controls.fromRight(143);
            const auto reset = controls.fromRight(54);
            const auto adjust = controls.rest().takeLeft(114);
            draw.fill(adjust, theme.field);
            if (ui.button("−##tap-fine-down", adjust.takeLeft(26), ButtonStyle::Flat, tappedBpm_ > 0, "− 0.1 BPM", 0.f))
                tappedBpm_ = std::max(1., tappedBpm_ - .1);
            if (ui.button("+##tap-fine-up", adjust.takeRight(26), ButtonStyle::Flat, tappedBpm_ > 0, "+ 0.1 BPM", 0.f))
                tappedBpm_ += .1;
            draw.stroke(adjust, theme.border);
            ui.label(adjust.shrink(26, 0), "0.1 BPM", theme.textDim, theme.smallFont, gui::Align::Center);
            if (ui.button(L("Reset"), reset, ButtonStyle::Flat, !tempoTaps_.empty())) {
                tempoTaps_.clear();
                tapTempoBeat_=0;
                tappedBpm_ = 0.;
            }
            const bool canApply = tappedBpm_ > 0 && !locked;
            if (ui.button(L("Apply project tempo"), apply, canApply ? ButtonStyle::Accent : ButtonStyle::Normal, canApply))
                applyToolBpm(tappedBpm_);
        }
        endDialog("tap-tempo", form);
    }
    if(!tapTempoOpen_) {
        tapPadHeldSince_.reset();
        // Tap tempo and the FJS/RTT interval monitor share a preview-only
        // output. Wait for both clients, including the monitor release ramp.
        if(device_ && !intervalAuditionUntil_)device_->stopPreviewOnly();
    }

    if (!audioTempoDraft_) return;
    auto &draft = *audioTempoDraft_;
    if (audioTempoJob_.valid()) {
        if (audioTempoJob_.wait_for(std::chrono::seconds(0)) == std::future_status::ready) {
            try { draft.result = audioTempoJob_.get(); }
            catch (const std::exception &e) { draft.error = L(e.what()); }
        } else g().requestRedraw(.05);
    }
    if (!draft.open) {
        if (!audioTempoJob_.valid()) audioTempoDraft_.reset();
        return;
    }
    auto form = dialog("detect-audio-tempo", L(draft.fit ? "Fit to tempo..." : "Detect tempo..."), draft.open, 472);
    if (form) {
        auto &f = *form;
        f.heading(pathToUtf8(draft.path.filename()));
        if (audioTempoJob_.valid()) f.dim(L("Analyzing audio tempo..."));
        else if (!draft.error.empty()) f.warning(draft.error);
        const std::vector<std::string> ranges{L(rangeLabels[0]), rangeLabels[1], rangeLabels[2], rangeLabels[3], rangeLabels[4]};
        f.combo(L("Tempo range"), draft.range, ranges);
        const auto estimate = draft.result.candidates[std::size_t(draft.range)];
        if (!audioTempoJob_.valid()) {
            if (estimate.bpm) f.valueRow(L("Estimated tempo"), bpmText(estimate.bpm));
            else if (draft.error.empty()) f.dim(L("No clear beat found in this range."));
        }
        f.combo(L("Use tempo from"), draft.input, {L("Estimated tempo"), L("Enter BPM"), L("Enter beat count"), L("Project tempo")});
        const bool source = !draft.channel.empty();
        const double low = source ? 20. : Document::minBpm, high = source ? 999. : Document::maxBpm;
        if (draft.input == 1) f.number(L("BPM"), draft.bpm, low, high, .1);
        if (draft.input == 2) f.number(L("Beat count"), draft.beats, .25, 100000, 1, "%.2f");
        double bpm = estimate.bpm;
        if (draft.input == 1) bpm = draft.bpm;
        else if (draft.input == 2) bpm = draft.result.seconds > 0 ? 60 * draft.beats / draft.result.seconds : 0.;
        else if (draft.input == 3) bpm = document_.bpm;
        if (draft.input == 2 && bpm) f.valueRow(L("Source BPM"), bpmText(bpm, "%.3f BPM"));
        f.pushDisabled(locked || bpm < low || bpm > high || (!source && draft.input == 3));
        if (f.button(L(source ? (draft.fit ? "Fit audio to project tempo" : "Set source tempo") : "Apply project tempo"), ButtonStyle::Accent)) {
            try { applyAudioTempo(draft, bpm, draft.fit); draft.open = false; }
            catch (const std::exception &e) { draft.error = L(e.what()); }
        }
        f.popDisabled();
        if (source) {
            f.sameLine();
            f.pushDisabled(locked);
            if (f.button(L("No tempo sync"))) {
                try { applyAudioTempo(draft, 0., false); draft.open = false; }
                catch (const std::exception &e) { draft.error = L(e.what()); }
            }
            f.popDisabled();
        }
    }
    endDialog("detect-audio-tempo", form);
}
} // namespace cw
