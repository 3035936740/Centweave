// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include "core/Model.h"
#include "core/Paths.h"
#include <filesystem>
#include <string_view>

namespace cw::general {
inline constexpr char asset[] = "resources/soundfonts/MuseScore_General.sf2";
inline bool matches(const Channel &channel, const std::filesystem::path &base) {
    if (channel.kind != "sf2") return false;
    if (channel.asset == asset) return true;
    if (!channel.asset.ends_with("MuseScore_General.sf2")) return false;
    // File replacement stores an absolute path. Never pick an unrelated
    // user SoundFont just because it happens to have the same filename.
    const auto path = pathFromUtf8(channel.asset);
    return (base / path).lexically_normal() == (base / asset).lexically_normal();
}

inline constexpr const char *families[] = {
    "All sounds", "Drum kits", "Pianos", "Mallets", "Organs", "Guitars", "Basses", "Strings",
    "Ensembles", "Brass", "Reeds", "Flutes", "Synth leads", "Synth pads", "Synth effects",
    "World instruments", "Percussion", "Sound effects"
};
constexpr int family(int bank, int program) {
    if (program < 0 || program > 127) return 0;
    return bank == 128 ? 1 : 2 + program / 8;
}

// Key zones in the bundled MuseScore General 0.2, bank 128. These are
// display defaults only. An empty key is deliberately left unlabelled.
constexpr const char *drum(int kit, int key) {
    if (kit == 56) {
        switch (key) {
        case 48: return "Snare crush";
        case 50: return "Snare";
        case 52: return "Rimshot";
        case 53: return "Rim tap";
        case 55: return "Stick click";
        case 57: return "Stick shot";
        case 59: return "Drum shell";
        case 60: return "Backstick";
        case 72: return "Ride 1";
        case 74: return "Half-open hi-hat";
        case 76: return "Closed hi-hat";
        default: return "";
        }
    }
    if (kit == 57 || kit == 59) {
        constexpr int legacy[]{1,2,24,26,48,50,69,71,96,98};
        constexpr int current[]{37,39,49,51,61,63,73,75,85,87,90};
        for (int i=0; i<(kit==57 ? 10 : 11); ++i)
            if ((kit==57 ? legacy[i] : current[i]) == key)
                return i%2 ? "Bass drum rim" : "Marching bass";
        return "";
    }
    if (kit == 58) {
        switch (key) {
        case 70: case 72: return "Crash";
        case 73: case 74: return "Half crash";
        case 75: case 76: return "Hi-hat";
        case 77: case 78: return "Sizzle";
        case 79: case 80: return "Choked crash";
        case 81: case 82: return "Cymbal tap";
        case 83: case 85: return "Choked tap";
        case 84: case 87: return "Bell tap";
        case 86: case 90: return "Choked bell";
        case 88: case 92: return "Muted tap";
        case 89: case 94: return "Smash";
        case 91: case 97: return "Zing";
        case 93: case 99: return "Cymbal roll";
        default: return "";
        }
    }
    if (kit == 95 || kit == 96) {
        if (key == (kit == 95 ? 123 : 43)) return "Mallet click";
        constexpr int legacy[]{24,48,72,96,120,125};
        constexpr int current[]{36,48,60,72,84,96};
        constexpr const char *hits[]{"Tenor 4","Tenor 3","Tenor 2","Tenor 1","Spock 2","Spock 1"};
        for (int i=0; i<6; ++i) {
            const int offset = key - (kit==95 ? legacy[i] : current[i]);
            if (offset == 0) return hits[i];
            if (offset == 1) return "Rim tap";
            if (offset == 2) return "Tenor roll";
            if (offset == 3 && i<4) return "Muted tenor";
            if (offset == 4 && i<2) return "Drum shell";
        }
        return "";
    }
    if (key < 27 || key > 87) return "";
    if (!((kit >= 0 && kit <= 19) || kit == 24 || kit == 25 || (kit >= 32 && kit <= 36)
          || (kit >= 40 && kit <= 42) || kit == 48)) return "";
    if (kit == 48) {
        constexpr const char *orchestra[]{
            "Closed hi-hat","Pedal hi-hat","Half-open hi-hat","Ride 1","Stick click","Click",
            "Metronome bell","Square click","Bass drum","Bass drum","Rim tap","Snare","Castanets","Snare"
        };
        if (key<=40) return orchestra[key-27];
        if (key<=53) return "Timpani";
        if (key==57 || key==59) return "Crash";
        if (key==71) return "Long whistle";
        if (key==72) return "Short whistle";
    }
    if (kit == 25) {
        if (key==58 || key==65 || key==66) return "";
        if (key==44 || key==46) return "Open hi-hat";
        if (key==62) return "High conga";
        if (key==63) return "Mid conga";
        if (key==64) return "Low conga";
    }
    if (kit>=40 && kit<=42 && key>=38 && key<=40)
        return key==40 ? "Brush swirl" : "Brush snare";
    constexpr const char *standard[]{
        "High Q","Slap","Scratch push","Scratch pull","Stick click","Square click","Click","Metronome bell",
        "Kick 1","Kick 2","Rim tap","Snare 1","Hand clap","Snare 2","Low floor tom","Closed hi-hat",
        "High floor tom","Pedal hi-hat","Low tom","Half-open hi-hat","Mid tom","High-mid tom","Crash 1",
        "High tom","Ride 1","China crash","Ride bell","Tambourine","Splash","Cowbell","Crash 2",
        "Vibraslap","Ride 2","Bongo rim","Low bongo","Closed slap","High conga","Low tumba","High timbale",
        "Low timbale","High agogo","Low agogo","Cabasa","Maracas","Short whistle","Long whistle",
        "Guiro down","Guiro up","Claves","High woodblock","Low woodblock","High cuica","Low cuica",
        "Muted triangle","Open triangle","Shaker","Sleigh bells","Bell tree","Castanets","Short taiko","Long taiko"
    };
    static_assert(std::size(standard)==87-27+1);
    return standard[key-27];
}
} // namespace cw::general
