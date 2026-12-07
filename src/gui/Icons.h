// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include "gui/Canvas.h"
namespace cw::gui {
// Vector pictograms drawn on a 16x16 design grid and scaled to the target box.
enum class Icon : std::uint8_t {
    None, Play, Pause, Stop, Record, Loop, Metronome, CountIn, Playlist, PianoRoll, ChannelRack, Mixer, Browser,
    Plugin, Pencil, Brush, Eraser, Select, Zoom, Mute, Magnet, Undo, Redo, Save, Open, New, Export, Gear,
    Plus, Minus, Close, ChevronDown, ChevronRight, ChevronLeft, ChevronUp, Folder, FolderOpen, File, AudioFile,
    SoundFont, Synth, Spectrum, Microphone, Midi, Keyboard, Tempo, Tuning, Automation, Search, Info, Warning,
    Check, Headphones, Speaker, Trash, Duplicate, Quantize, Transpose, Velocity, TimeStretch, Expression, Cpu,
    Monitor, Wave, Frequency, Maximize, Restore, Menu, Home, Up, Note, Marker, Eq, Effects, Recovery, Link, Slice, Star, StarFilled,
    AutoScroll, ConvertTuning, MoreVertical
};
void drawIcon(DrawList &dl, Icon icon, Rect box, Rgba color);
} // namespace cw::gui
