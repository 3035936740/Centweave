# Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
"""Rebuild Audio-Clips and Pitch-Links. See build_false_testament.py for the MIDI arrangement."""
from copy import deepcopy
from fractions import Fraction
import json
from pathlib import Path
import wave
import zipfile

root = Path(__file__).resolve().parents[1] / "example"
with zipfile.ZipFile(root / "example.cwv") as source:
    manifest = json.loads(source.read("manifest.json"))
    template = json.loads(source.read("document.json"))


def beat(value):
    return dict(n=str(value.numerator), d=str(value.denominator))


def project(bpm, beats):
    # Only inherit neutral mixer, grid and serialization settings.
    return dict(formatVersion=template["formatVersion"], mixer=template["mixer"],
                tuning=template["tuning"], edo=12, pitchSnap=True, timeSnap=True,
                bpm=bpm, channels=[], markers=[], tempo=[], automation=[], clips=[], patterns=[],
                referenceHz=440., masterGain=1., loopStart=beat(0), loopEnd=beat(beats), loopRange=False)


def write_project(filename, doc):
    meta = dict(manifest, formatVersion=doc["formatVersion"])
    with zipfile.ZipFile(root / filename, "w") as dest:
        for name, data in (("manifest.json", meta), ("document.json", doc)):
            dest.writestr(zipfile.ZipInfo(name), json.dumps(data), compress_type=zipfile.ZIP_DEFLATED)


def audio_lane(doc, ident, name, file, gain, starts, *, bars=None):
    asset = Path("resources/samples") / file
    with wave.open(str(root.parent / asset), "rb") as sound:
        duration = Fraction(sound.getnframes() * doc["bpm"], sound.getframerate() * 60)
    if bars is not None:
        # Snap only the placement of a whole loop to its musical length.
        assert abs(duration - 4 * bars) < .001
        duration = 4 * bars
    row = len(doc["channels"])
    channel = deepcopy(template["channels"][0])
    channel.update(id=ident, name=name, kind="sampler", preset=0, mixer=row + 1,
                   pan=0, gain=gain, asset=asset.as_posix())
    channel["sampler"].update(attack=0., decay=0., release=0., sustain=1., sourceBpm=doc["bpm"])
    doc["channels"].append(channel)
    pattern = dict(id=ident+"-clip", name=name, arrangementOnly=True,
                   audioClip=dict(group="", icon=0, cutSelf=False, channelId=ident),
                   notes=[dict(id=ident+"-trigger", channelId=ident, start=beat(0), duration=beat(duration),
                               pitch=dict(binding="absolute", value=440.), velocity=1.)])
    doc["patterns"].append(pattern)
    for i, start in enumerate(starts):
        doc["clips"].append(dict(id=f"{ident}-{i}", patternId=pattern["id"], channelId=ident,
                                 row=row, audioSource=True, channelScoped=True, repeat=False, muted=False,
                                 start=beat(start), sourceOffset=beat(0), loopLength=beat(duration),
                                 length=beat(duration)))


# One bar of exposed fingerpicking. The groove enters in bar two, leaving
# space after the final kick. All four lanes reference the original files.
audio = project(74, 16)
audio["patterns"].append(dict(id="pattern-1", name="Pattern 1", notes=[]))
audio_lane(audio, "guitar", "Guitar 74 BPM", "Melodic/Guitar_Db_Minor_74BPM.wav", .89, [0], bars=4)
audio_lane(audio, "kick", "Kick", "One-Shots/Kick1.wav", .46, [4, 6, 8, Fraction(21, 2), 12, 14])
audio_lane(audio, "clap", "Clap", "One-Shots/Clap1.wav", .23, [5, 7, 9, 11, 13])
audio_lane(audio, "hat", "Hi-hat", "One-Shots/Hihat2.wav", .18,
           [Fraction(i, 2) for i in range(9, 28, 2)])
write_project("Audio-Clips.cwv", audio)


c5 = 440. * 2 ** (3 / 12)
fifth = Fraction(3, 2)
fourth_down = Fraction(3, 4)


def piano_note(ident, start, ratio, duration=1, velocity=.75):
    return dict(id=ident, channelId="piano", start=beat(start), duration=beat(duration),
                pitch=dict(binding="absolute", value=c5 * ratio), noteColor=3, velocity=velocity)


def connect(previous, note, interval):
    down = interval < 1
    magnitude = 1 / interval if down else interval
    note["pitchLinks"] = [dict(source=previous["id"], target=note["id"], sourceTail=True, cents=0.,
                              down=False, factors=[dict(n=magnitude.numerator, d=magnitude.denominator, down=down)])]


# C5 G5 D5 A5 ... C6 G6. Descending a fourth keeps the next fifth in
# reach without adding a separate octave jump. C6 retains the comma.
pitches = [Fraction(1)]
for step in range(13):
    pitches.append(pitches[-1] * (fifth if step % 2 == 0 else fourth_down))
assert pitches[12] / 2 == Fraction(531441, 524288)
assert pitches[13] == pitches[12] * fifth


def phrase(prefix, events):
    notes = []
    start, previous = Fraction(0), None
    for index, length, velocity in events:
        note = piano_note(f"{prefix}{len(notes):02d}", start, pitches[index], length, velocity)
        if notes:
            connect(notes[-1], note, pitches[index] / pitches[previous])
        notes.append(note)
        previous = index
        start += length
    notes[1]["pitchLinkAnchor"] = True
    return notes


chain = phrase("f", [(i, 1, v) for i, v in enumerate((
    .74, .67, .70, .66, .77, .71, .72, .69, .78, .74, .76, .72, .82, .77))])
# Answer the rising chain in reverse. Eighth-note turns use only pitches
# already heard in the example. Keep them in a separate editable pattern.
e = Fraction(1, 2)
answer = phrase("a", [
    (13, 1, .70), (12, 1, .62), (11, 1, .68), (10, 1, .63),
    (9, e, .73), (8, e, .56), (9, e, .62), (8, e, .55),
    (7, e, .70), (6, e, .54), (7, e, .61), (6, e, .53),
    (5, 1, .70), (4, e, .57), (5, e, .61), (4, 1, .69), (3, e, .57), (2, e, .55),
    (1, 1, .68), (0, e, .51), (1, e, .55), (0, 2, .62),
])

# Keep tutorial edits off the two song phrases. The last pair starts unlinked.
practice = [piano_note(f"p{i}", i, pitches[i], Fraction(3, 4)) for i in range(4)]
practice[0]["pitchLinkAnchor"] = True
connect(practice[0], practice[1], fifth)
links = project(108, 32)
links["formatVersion"] = 92  # pitch-link endpoints
piano = deepcopy(template["channels"][0])
piano.update(id="piano", name="FM Electric Piano", kind="sf2", mixer=1, bank=0, preset=0, pan=0, gain=.85,
             asset="resources/soundfonts/FM-Electric-Piano.sf2")
links["channels"] = [piano]
links["patterns"] = [dict(id="pythagorean-fifths", name="Pythagorean Fifths", notes=chain),
                     dict(id="fifths-practice", name="Practice", notes=practice),
                     dict(id="fifths-answer", name="Answer", notes=answer)]
for start, part in ((0, links["patterns"][0]), (16, links["patterns"][2])):
    links["clips"].append(dict(id="clip-" + part["id"], patternId=part["id"], channelId="", row=0,
                               audioSource=False, repeat=False, muted=False, start=beat(start),
                               sourceOffset=beat(0), loopLength=beat(16), length=beat(16)))
write_project("Pitch-Links.cwv", links)
