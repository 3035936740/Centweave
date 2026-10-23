# Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
"""Validate the normalized-curves MIDI fixture using the independent mido parser."""
import argparse
import mido

parser = argparse.ArgumentParser()
parser.add_argument("path")
args = parser.parse_args()
midi = mido.MidiFile(args.path)
assert midi.ticks_per_beat == 960, "Unexpected fixture resolution"
events = []
for track in midi.tracks:
    tick = 0
    for message in track:
        tick += message.time
        events.append((tick, message))

def has(kind, channel, tick, value, control=None):
    return any(at == tick and message.type == kind and message.channel == channel
               and message.value == value and (control is None or message.control == control)
               for at, message in events)

assert has("aftertouch", 0, 0, 32), "Initial pressure missing"
assert has("aftertouch", 0, 960, 64), "Pressure endpoint missing"
assert has("control_change", 0, 0, 25, 74), "Initial CC74 missing"
assert has("control_change", 0, 960, 51, 74), "CC74 endpoint missing"
assert has("aftertouch", 1, 0, 95), "Independent second voice pressure missing"
assert has("control_change", 1, 0, 102, 74), "Independent second voice CC74 missing"
onsets = [(at, message) for at, message in events if message.type == "note_on" and message.velocity > 0]
offsets = [(at, message) for at, message in events if message.type == "note_off" or (message.type == "note_on" and message.velocity == 0)]
assert len(onsets) == 2 and all(at == 0 for at, _ in onsets), "Unexpected note starts"
assert len(offsets) == 2 and all(at == 1920 for at, _ in offsets), "Expression truncated note duration"
print(f"MIDI expression parser PASS: {len(events)} events, independent channels, exact control point ticks and note durations")
