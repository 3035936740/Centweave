# Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
"""Build the RasterTone-only project from the author's FL Studio MIDI export.

Usage: python tools/build_overclocked_reason.py "Overclocked Reason.mid"
Requires mido. The MIDI is an input to this tool only, never a runtime asset.
"""
import argparse
from copy import deepcopy
from fractions import Fraction
import json
from pathlib import Path
import zipfile

import mido

EXAMPLES = Path(__file__).resolve().parents[1] / "example"
# MIDI track name, RasterTone program, native BARS, OUT, FL mixer insert.
PARTS = [
    ("Sqrt",            2,  2,    4.85,  1),
    ("Pluse Brass",    46,  2.5,  7.00,  2),
    ("Pluse Brass #2", 46,  2.5,  7.00,  3),
    ("Low-Reso Tri",   47,  2,    2.75,  5),
    ("125 Pulse",      39,  2,    7.00,  5),
    ("125 Pulse #2",   39,  2,    7.00,  6),
    ("VerSqrt",        10,  2,    2.00,  7),
    ("PianoARP",        4, 28,    4.50,  8),
    ("PluseARP",        0,  2,    7.00,  9),
    ("PluseARP #2",     0,  2,    7.00,  9),
    ("PluseLead2",      0,  2,    7.00,  9),
    ("StringLead2 #2",  8,  2,    6.00, 12),
    ("StringLead2",     8,  2,    6.00, 12),
    ("String",          8,  1.5,  5.00, 13),
    ("Piano",           4, 28,    5.00, 14),
    ("Pulse Low-S",     0,  2,    5.00, 15),
    ("125 Pulse Low-S",39,  2,    5.00, 16),
    ("Tri Low-S",       1,  2,    5.00, 17),
    ("Drum",            7, 28,    7.00, 18),
    ("String_LowS",     8,  1.5,  5.00, 19),
]
# Program -> oscillator, level, effect, envelope (RasterPresets.cpp).
VOICES = {
    0: (2, 4, 0, 0), 1: (0, 3, 0, 0), 2: (1, 4, 0, 0), 4: (2, 5, 3, 1),
    7: (3, 4, 3, 3), 8: (2, 4, 2, 0), 10: (1, 5, 2, 0),
    39: (7, 4, 0, 0), 46: (7, 4, 2, 0), 47: (8, 4, 0, 0),
}
PPQ = 96
BAR = PPQ * 4
BOUNDARIES = [0, 8, 16, 24, 32, 40, 44, 52, 60, 68, 76, 84, 92, 100, 108, 116]


def read_midi(source):
    midi = mido.MidiFile(source)
    tempos = {m.tempo for t in midi.tracks for m in t if m.type == "set_tempo"}
    if midi.ticks_per_beat != PPQ or tempos != {352941}:
        raise ValueError("Expected the original 96 PPQ, 170 BPM export")
    music = {}
    for track in midi.tracks:
        tick = 0
        active = {}
        notes = []
        for event in track:
            tick += event.time
            if event.type == "note_on" and event.velocity:
                if event.note in active:
                    raise ValueError(f"Overlapping notes on {track.name}")
                active[event.note] = tick, event.velocity
            elif event.type in ("note_off", "note_on"):
                start, velocity = active.pop(event.note)
                notes.append((start, tick - start, event.note, velocity))
            elif event.type == "pitchwheel" and event.pitch:
                raise ValueError(f"Unexpected pitch bend on {track.name}")
        if active or track.name in music:
            raise ValueError(f"Unfinished or duplicate track {track.name}")
        if notes:
            music[track.name] = sorted(notes)
    if music.keys() != {p[0] for p in PARTS} or sum(map(len, music.values())) != 13237:
        raise ValueError("Expected the 20 original parts and 13,237 notes")
    if max(a + d for ns in music.values() for a, d, *_ in ns) != BAR * BOUNDARIES[-1]:
        raise ValueError("Expected the last note to end at bar 117")
    return music


def beat(tick):
    r = Fraction(tick, PPQ)
    return {"n": str(r.numerator), "d": str(r.denominator)}


def build(music, output):
    with zipfile.ZipFile(EXAMPLES / "example.cwv") as archive:
        template = json.loads(archive.read("document.json"))
    master = deepcopy(template["mixer"][0])
    master.update(limiterEnabled=True, limiterCeilingDb=-0.25, limiterReleaseMs=80.)
    neutral = deepcopy(master)
    neutral.update(limiterEnabled=False)
    song = dict(formatVersion=63, bpm=170., referenceHz=440., masterGain=0.25,
                tuning=template["tuning"], edo=12, timeSnap=True, pitchSnap=True,
                loopStart=beat(8*BAR), loopEnd=beat(116*BAR), loopRange=True, arrangementTracks=[],
                mixer=[master] + [deepcopy(neutral) for _ in range(19)],
                channels=[], patterns=[], clips=[], markers=[], tempo=[], automation=[])
    # FL mixer trims were matched to the reference recording, independent of RasterTone OUT.
    weights = [0.79,0.97,0.78,0.78,0.97,1.02,0.78,0.78,0.80,0.80,
               0.78,0.84,0.84,1.00,1.02,0.78,0.78,0.78,0.78,0.78]
    colors = [0x92C456,0x88BA4C,0x9FCC5C,0x58B9AD,0x79B851,0x99C55E,0x579CD9,
              0xA6C651,0x86B94B,0xA5C753,0x87BB4D,0x9FC151,0x82B554,0xCE6264,
              0xDC6B54,0xD18646,0xDF9B58,0xE8A853,0xCC824B,0xDB965F]
    for row, (name, program, bars, gain, insert) in enumerate(PARTS):
        song["arrangementTracks"].append(dict(row=row, name=name, rgb=colors[row]))
        tag = f"oc{row+1:02}"
        oscillator, level, effect, envelope = VOICES[program]
        state = dict(type="Centweave.RasterTone", version=3, namedPreset=program, sequence=None,
                     bars=bars, gain=gain, extension=0 if program in (4, 7) else 1,
                     internalRate=22050, bits=16, smoothing=True, followTempo=True,
                     volume=level, expression=12, pan=0, effect=effect, envelope=envelope)
        channel = deepcopy(template["channels"][0])
        channel["sampler"].update(attack=0., decay=0., sustain=1., release=0.)
        channel.update(id=tag, name=name, kind="raster", asset="", bank=0,
                       preset=oscillator, mixer=insert, pan=0., gain=weights[row],
                       pluginState=json.dumps(state, sort_keys=True, separators=(",", ":")))
        song["channels"].append(channel)
        # Skip a boundary when a note continues through it. No splits or extra note-ons.
        notes = music[name]
        boundaries = [bar * BAR for bar in BOUNDARIES
                      if not any(a < bar * BAR < a + d for a, d, *_ in notes)]
        for start, end in zip(boundaries, boundaries[1:]):
            group = []
            for i, (tick, length, key, velocity) in enumerate(notes):
                if start <= tick < end:
                    group.append(dict(id=f"{tag}-n{i}", channelId=tag, start=beat(tick-start),
                                      duration=beat(length), velocity=velocity/127.,
                                      pitch=dict(binding="relative",value=(key-69)/12.)))
                    # Only the seven sustained voices fade. The returning ostinato and drums stay at full level.
                    if tick < 108 * BAR < tick + length:
                        if name == "PluseARP #2":
                            fade = [(0, 1.), (.5, .79), (2.875, 0.), (4.5, 0.)]
                        else:
                            # The string doubles sit 6 dB lower when the backing returns.
                            scale = .51 if program == 8 else .955 if name == "125 Pulse #2" else 1.
                            fade = [(0, 1.), (2. - 1/PPQ, 1.), (2., scale),
                                    (9.875, .067 * scale), (10., 0.)]
                        group[-1]["volumeCurve"] = [dict(at=beat(round(t * PPQ)), value=v) for t, v in fade]
            if group:
                first = start//BAR + 1
                pid = f"{tag}-b{first}"
                song["patterns"].append(dict(id=pid, name=f"{name} {first:02}", notes=group))
                # Rearticulate the six held voices on bar 109, keeping the source
                # notes and their automation intact. The shorter arpeggio runs through.
                cuts = [start, end]
                if start < 108 * BAR < end and name != "PluseARP #2":
                    cuts.insert(1, 108 * BAR)
                for i, (a, b) in enumerate(zip(cuts, cuts[1:])):
                    song["clips"].append(dict(id=f"c-{pid}-{i}", row=row, patternId=pid, channelId="",
                                              start=beat(a), length=beat(b-a), sourceOffset=beat(a-start),
                                              loopLength=beat(end-start), repeat=False, muted=False, audioSource=False))
    manifest = dict(application="Centweave", formatVersion=song["formatVersion"], version="1.0.0h")
    with zipfile.ZipFile(output, "w") as archive:
        for name, data in (("manifest.json",manifest), ("document.json",song)):
            archive.writestr(zipfile.ZipInfo(name), json.dumps(data, separators=(",", ":")),
                             compress_type=zipfile.ZIP_DEFLATED, compresslevel=9)
    print(output, len(song["channels"]), len(song["clips"]), sum(len(p["notes"]) for p in song["patterns"]))


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("source", type=Path)
    parser.add_argument("--output", type=Path, default=EXAMPLES, help="Destination directory")
    args = parser.parse_args()
    target = args.output / "Overclocked-Reason.cwv"
    if args.source.resolve() == target.resolve():
        parser.error("Do not overwrite the source file")
    parts = read_midi(args.source)
    args.output.mkdir(parents=True, exist_ok=True)
    build(parts, target)
