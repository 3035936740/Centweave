// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "core/Paths.h"
#include "instruments/sf2/Sf2Instrument.h"
#include "core/Model.h"
#include <algorithm>
#include <cmath>
#include <fluidsynth.h>
#include <stdexcept>
namespace cw {
Sf2Instrument::Sf2Instrument(const std::filesystem::path &path, double sampleRate, int bank,
                             int preset)
    : sampleRate_(sampleRate) {
    if (!std::filesystem::is_regular_file(path))
        throw std::runtime_error("SoundFont missing: " + path.string() +
                                 ". Locate the file or repair resources.");
    settings_ = new_fluid_settings();
    if (!settings_)
        throw std::runtime_error("Cannot create FluidSynth settings");
    fluid_settings_setnum(settings_, "synth.sample-rate", sampleRate);
    fluid_settings_setint(settings_, "synth.midi-channels", 128);
    fluid_settings_setint(settings_, "synth.polyphony", 512);
    fluid_settings_setint(settings_, "synth.cpu-cores", 1);
    fluid_settings_setint(settings_, "synth.threadsafe-api", 0);
    fluid_settings_setint(settings_, "synth.dynamic-sample-loading", 0);
    fluid_settings_setint(settings_, "synth.reverb.active", 0);
    fluid_settings_setint(settings_, "synth.chorus.active", 0);
    fluid_settings_setint(settings_, "synth.min-note-length", 0);
    fluid_settings_setnum(settings_, "synth.gain", .5);
    synth_ = new_fluid_synth(settings_);
    if (!synth_) {
        delete_fluid_settings(settings_);
        settings_ = nullptr;
        throw std::runtime_error("Cannot create FluidSynth");
    }
    int sf = fluid_synth_sfload(synth_, pathToUtf8(path).c_str(), 0);
    if (sf < 0) {
        delete_fluid_synth(synth_);
        delete_fluid_settings(settings_);
        synth_ = nullptr;
        settings_ = nullptr;
        throw std::runtime_error("Invalid SoundFont: " + path.string());
    }
    for (int channel = 0; channel < 128; ++channel) {
        fluid_synth_set_channel_type(synth_, channel, CHANNEL_TYPE_MELODIC);
        if (fluid_synth_program_select(synth_, channel, sf, bank, preset) != FLUID_OK) {
            delete_fluid_synth(synth_);
            delete_fluid_settings(settings_);
            synth_ = nullptr;
            settings_ = nullptr;
            throw std::runtime_error("SoundFont bank/preset unavailable");
        }
    }
}
Sf2Instrument::~Sf2Instrument() {
    if (synth_)
        delete_fluid_synth(synth_);
    if (settings_)
        delete_fluid_settings(settings_);
}
void Sf2Instrument::refreshSlots() {
    std::array<fluid_voice_t *, 512> voices{};
    std::array<bool, 128> active{};
    fluid_synth_get_voicelist(synth_, voices.data(), int(voices.size()), -1);
    for (auto *v : voices)
        if (v && fluid_voice_is_playing(v)) {
            auto c = fluid_voice_get_channel(v);
            if (c >= 0 && c < 128)
                active[size_t(c)] = true;
        }
    for (size_t c = 0; c < 128; ++c)
        if (slots_[c].id && slots_[c].releasing && !active[c])
            slots_[c] = {};
}
bool Sf2Instrument::noteOn(std::uint64_t id, double hz, double velocity) {
    if (id == 0 || !std::isfinite(velocity) || velocity <= 0 || velocity > 1 ||
        !std::isfinite(hz) || hz <= 0 || hz >= sampleRate_ * .5) {
        ++rejected_;
        return false;
    }
    const double midi = 69 + 12 * std::log2(hz / 440.0);
    // Preserve key-region semantics; do not silently extrapolate beyond SF2's MIDI map.
    if (midi < 0 || midi > 127) {
        ++rejected_;
        return false;
    }
    refreshSlots();
    size_t channel = 128;
    for (size_t c = 0; c < 128; ++c)
        if (!slots_[c].id) {
            channel = c;
            break;
        }
    if (channel == 128) {
        channel = 0;
        for (size_t c = 1; c < 128; ++c)
            if ((slots_[c].releasing && !slots_[channel].releasing) ||
                (slots_[c].releasing == slots_[channel].releasing &&
                 slots_[c].age < slots_[channel].age))
                channel = c;
        fluid_synth_all_sounds_off(synth_, int(channel));
        ++stolen_;
    }
    const int key = int(std::round(midi));
    const double cents = 100 * (midi - key);
    const double coarse = std::round(cents / 100);
    fluid_synth_set_gen(synth_, int(channel), GEN_COARSETUNE, float(coarse));
    fluid_synth_set_gen(synth_, int(channel), GEN_FINETUNE, float(cents - 100 * coarse));
    const int vel = std::clamp(int(std::round(velocity * 127)), 1, 127);
    if (fluid_synth_noteon(synth_, int(channel), key, vel) != FLUID_OK) {
        slots_[channel] = {};
        ++rejected_;
        return false;
    }
    slots_[channel] = {id, ++clock_, key, false};
    return true;
}
void Sf2Instrument::setPitch(std::uint64_t id, double hz) {
    if (!std::isfinite(hz) || hz <= 0 || hz >= sampleRate_ / 2) return;
    for (std::size_t c = 0; c < slots_.size(); ++c) if (slots_[c].id == id && !slots_[c].releasing) {
        double cents = 1200 * std::log2(hz / standardHz(slots_[c].key));
        double coarse = std::clamp(std::round(cents / 100), -120., 120.);
        fluid_synth_set_gen(synth_, int(c), GEN_COARSETUNE, float(coarse));
        fluid_synth_set_gen(synth_, int(c), GEN_FINETUNE, float(cents - coarse * 100));
    }
}
void Sf2Instrument::noteOff(std::uint64_t id) {
    for (size_t c = 0; c < 128; ++c)
        if (slots_[c].id == id && !slots_[c].releasing) {
            fluid_synth_noteoff(synth_, int(c), slots_[c].key);
            slots_[c].releasing = true;
        }
}
void Sf2Instrument::releaseAllNotes(std::uint64_t throughId) {
    for (const auto &slot : slots_) if (slot.id && slot.id<=throughId && !slot.releasing) noteOff(slot.id);
}
void Sf2Instrument::silence() {
    for (int c = 0; c < 128; ++c)
        fluid_synth_all_sounds_off(synth_, c);
    slots_ = {};
}
void Sf2Instrument::render(float *output, int frames) {
    if (frames > 0)
        fluid_synth_write_float(synth_, frames, output, 0, 2, output, 1, 2);
}
std::size_t Sf2Instrument::logicalVoices() const {
    size_t n = 0;
    for (auto &s : slots_)
        if (s.id && !s.releasing)
            ++n;
    return n;
}
} // namespace cw

namespace cw {bool Sf2Instrument::isNoteHeld(std::uint64_t id) const {return id && std::any_of(slots_.begin(),slots_.end(),[&](const auto &v){return v.id==id && !v.releasing;});}}
