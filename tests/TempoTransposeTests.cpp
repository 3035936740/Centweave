// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "engine/TempoWarp.h"
#include <array>
#include <cmath>
#include <iostream>
#include <numbers>
#include <stdexcept>
#include <vector>

namespace {
void require(bool value, const char *message) {
    if (!value) throw std::runtime_error(message);
}

double measuredHz(const std::vector<float> &audio, unsigned rate, double ratio) {
    double first = 0, last = 0;
    unsigned crossings = 0;
    for (unsigned i = unsigned(rate * .35 / ratio) + 1; i < unsigned(rate * .6 / ratio); ++i) {
        const auto a = audio[(i - 1) * 2], b = audio[i * 2];
        if (a <= 0 && b > 0) {
            const double at = i - 1 - double(a) / (b - a);
            if (!crossings) first = at;
            last = at;
            ++crossings;
        }
    }
    require(crossings > 10 && last > first, "Too few stable carrier cycles");
    return (crossings - 1) * rate / (last - first);
}
}

int main() {
    try {
        unsigned cases = 0, failures = 0;
        double maximum = 0;
        for (unsigned rate : {44100u, 48000u, 96000u}) {
            for (double sourceHz : {220., 431.25, 1760.}) {
                auto source = std::make_shared<cw::SampleAsset>();
                source->sampleRate = rate;
                source->stereo.resize(rate * 2);
                for (unsigned i = unsigned(rate * .09); i < rate; ++i) {
                    const auto value = float(.2 * std::sin(2 * std::numbers::pi * sourceHz * i / rate));
                    source->stereo[i * 2] = value;
                    source->stereo[i * 2 + 1] = -.6f * value;
                }
                for (double ratio : {.5, 1., 2.}) {
                    cw::Document doc;
                    doc.bpm = 120 * ratio;
                    for (double factor : {.5, .9438743126816935, 1., 1.122462048309373, 2.}) {
                        cw::TempoStretchVoice voice(source, cw::TempoWarpMap(doc, rate, 120), 256);
                        require(voice.setPitchFactor(factor) && voice.seek(0), "Transpose setup failed");
                        const auto frames = unsigned(rate * .7 / ratio);
                        std::vector<float> audio(frames * 2);
                        for (unsigned at = 0; at < frames;) {
                            const auto count = std::min(256u, frames - at);
                            require(voice.process(std::span<float>(audio.data() + at * 2, count * 2)), "Transpose process failed");
                            at += count;
                        }
                        for (float value : audio) require(std::isfinite(value), "Nonfinite transposed audio");
                        const auto actual = measuredHz(audio, rate, ratio);
                        const auto cents = 1200 * std::log2(actual / (sourceHz * factor));
                        maximum = std::max(maximum, std::abs(cents));
                        if (std::abs(cents) > .1) {
                            ++failures;
                            std::cout << "TRANSPOSE_FAILURE rate=" << rate << " sourceHz=" << sourceHz
                                      << " ratio=" << ratio << " factor=" << factor << " cents=" << cents << '\n';
                        }
                        ++cases;
                    }
                }
            }
        }
        require(cases == 135, "Incomplete transpose matrix");
        std::cout << "TEMPO_TRANSPOSE_MATRIX cases=" << cases << " failures=" << failures
                  << " maximumCents=" << maximum << '\n';
        return failures ? 1 : 0;
    } catch (const std::exception &error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
