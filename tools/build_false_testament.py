"""Build False Testament and its practice MIDI from the author's FL Studio export.

Usage: python tools/build_false_testament.py "cut release piano.mid"
Requires mido. The companion 14-track CWV is a separately edited arrangement.
"""
import argparse
from collections import defaultdict, deque
from copy import deepcopy
from dataclasses import dataclass
from fractions import Fraction
import json
from pathlib import Path
import zipfile

import mido

EXAMPLES = Path(__file__).resolve().parents[1] / "example"
PPQ = 96
BEND = 907
BEND_RANGE = 12
PIANO = "resources/soundfonts/Release_Cut_VCSL.sf2"
DRUMS = "resources/soundfonts/MuseScore_General.sf2"
SECTIONS = ("A / C", "A / C", "B / C", "A / Eb", "A' / E", "C / D", "C / Eb", "A / C")
PHRASE = PPQ * 32  # Eight bars in 4/4.
PICKUP = 2 * PPQ
END = PICKUP + len(SECTIONS) * PHRASE


@dataclass(frozen=True)
class Part:
    name: str
    source: str
    count: int
    preset: int
    gain_db: float
    cc7: int
    eq: tuple = ()
    pad: int | None = None


# #2 is the lead. The first FL track plays the chords. Do not merge stacked
# unisons, quantize note ends or generate fills. All five drum lanes come from FPC.
KIT = "Dubstep multi out"
PARTS = (
    Part("Piano Lead", "Release_Cut_VCSL #2", 1615, 0, -12.95, 47,
         ((580, .35, .7), (2500, -.48, .75), (9900, .76, .85))),
    Part("Piano Chords", "Release_Cut_VCSL", 1885, 0, -17.1, 37,
         ((208, 1.9, .95), (690, .35, .85), (9900, 1.4, 1.))),
    Part("Piano Arp", "Release_Cut_VCSL #3", 898, 0, -16.4, 39,
         ((179, 1.8, .7), (1300, -.5, .8), (10050, 1.3, .7))),
    Part("Piano Answer", "Release_Cut_VCSL #4", 124, 0, -17.3, 37),
    Part("Kick", KIT, 274, 16, -11., 51, ((56, 3., 1.3), (85, -6.8, 2.6), (165, 0., .95)), 36),
    Part("Snare 1", KIT, 112, 16, -15.6, 40, ((125, -2., .87), (194, 3.4, 1.6), (7000, 2.1, .85)), 38),
    Part("Snare 2", KIT, 15, 17, -14., 43, pad=40),
    Part("Closed Hat", KIT, 252, 24, -8.5, 60, pad=42),
    Part("Pedal Hat", KIT, 506, 24, -16.45, 38, ((255, -7., 1.), (940, -3., .7), (7400, .9, .8)), 44),
)


def read_notes(track):
    notes = []
    active = defaultdict(deque)
    tick = 0
    for message in track:
        tick += message.time
        if message.type not in ("note_on", "note_off"):
            continue
        key = message.channel, message.note
        if message.type == "note_on" and message.velocity:
            active[key].append((tick, message.velocity))
        else:
            start, velocity = active[key].popleft()
            if not start < tick <= END - PICKUP or start // PHRASE != (tick - 1) // PHRASE:
                raise ValueError(f"Check phrase boundary in {track.name} at tick {start}")
            notes.append((start, message.note, tick - start, velocity))
    if any(active.values()):
        raise ValueError(f"Unclosed note in {track.name}")
    return sorted(notes)


def read_export(source):
    midi = mido.MidiFile(source)
    if midi.ticks_per_beat != PPQ or {m.tempo for t in midi.tracks for m in t if m.type == "set_tempo"} != {333333}:
        raise ValueError("Expected the 180 BPM, 96 PPQ FL Studio export")
    sources = {}
    for t in midi.tracks:
        notes = read_notes(t)
        if not notes:
            continue
        if t.name in sources:
            raise ValueError(f"Duplicate track {t.name}")
        if t.name != KIT:
            ranges = {m.value for m in t if m.type == "control_change" and m.control == 6}
            if ranges != {BEND_RANGE} or {m.pitch for m in t if m.type == "pitchwheel"} != {BEND}:
                raise ValueError(f"Unexpected piano pitch bend in {t.name}")
        sources[t.name] = notes
    if set(sources) != {part.source for part in PARTS}:
        raise ValueError("Expected four Release Cut VCSL parts and one FPC kit")
    parts = []
    for part in PARTS:
        notes = [n for n in sources[part.source] if part.pad is None or n[1] == part.pad]
        if len(notes) != part.count:
            raise ValueError(f"Unexpected note count for {part.name}: {len(notes)}")
        parts.append(notes)
    if sum(map(len, parts)) != sum(map(len, sources.values())):
        raise ValueError("Unmapped drum note")
    # The FL export starts on the downbeat. Restore the author's two-beat
    # pickup from the 14-track CWV, transposed with the lead (G5/E5 -> G4/E4).
    parts = [[(at + PICKUP, key, length, vel) for at, key, length, vel in ns] for ns in parts]
    parts[0].insert(0, (PPQ, 67, PPQ, 92))
    return parts


def beat(tick):
    value = Fraction(tick, PPQ)
    return dict(n=str(value.numerator), d=str(value.denominator))


def write_project(music, path):
    with zipfile.ZipFile(EXAMPLES / "example.cwv") as archive:
        template = json.loads(archive.read("document.json"))
    master = deepcopy(template["mixer"][0])
    master.update(limiterEnabled=True, limiterCeilingDb=-2.85, limiterReleaseMs=72.)
    # The FL wheel is static. Keep the piano roll on the original keys while
    # sounding that bend. Anchor drum notes absolutely so they hit the same pads.
    ref = 440 * 2 ** (BEND * BEND_RANGE / (8192 * 12))
    song = dict(formatVersion=template["formatVersion"], bpm=180., referenceHz=ref, masterGain=1.11,
                tuning=template["tuning"], edo=12, pitchSnap=True, timeSnap=True,
                loopStart=beat(PICKUP + PHRASE), loopEnd=beat(END), loopRange=False,
                mixer=[master], channels=[], patterns=[], clips=[], markers=[], tempo=[], automation=[])

    def marker(tick, kind, title, numerator=4):
        song["markers"].append(dict(id=f"{kind}-{tick}", at=beat(tick), type=kind,
                                    label=title, numerator=numerator, denominator=4, grouping=[]))

    marker(0, "meter", "", 2)
    marker(PICKUP, "meter", "")
    for j, title in enumerate(SECTIONS):
        marker(PICKUP + j * PHRASE, "section", title)
    for row, (part, notes) in enumerate(zip(PARTS, music)):
        tag = f"fl-{row}"
        piano = part.pad is None
        channel = deepcopy(template["channels"][0])
        channel.update(id=tag, name=part.name, asset=PIANO if piano else DRUMS,
                       bank=0 if piano else 128, preset=part.preset, pan=0., gain=1., mixer=row + 1)
        song["channels"].append(channel)
        strip = deepcopy(template["mixer"][1])
        strip.update(eqEnabled=bool(part.eq), gain=10 ** (part.gain_db / 20), reverbEnabled=False)
        if part.eq:
            strip["eq"] = [dict(hz=hz, gainDb=db, q=q) for hz, db, q in part.eq]
        song["mixer"].append(strip)
        # Keep the pickup on Piano Lead 01. All other clips start on a downbeat.
        def clip_start(index):
            return 0 if row == 0 and index == 0 else PICKUP + index * PHRASE

        groups = defaultdict(list)
        for i, (start, key, duration, velocity) in enumerate(notes):
            j = max(0, (start - PICKUP) // PHRASE)
            local = start - clip_start(j)
            semitones = (key - 69) / 12
            pitch = (dict(binding="relative", value=semitones) if piano else
                     dict(binding="absolute", value=440 * 2 ** semitones))
            groups[j].append(dict(id=f"{tag}-n{i}", channelId=tag, start=beat(local),
                                  duration=beat(duration), pitch=pitch, velocity=velocity / 127))
        for j, group in groups.items():
            pid = f"{tag}-{j}"
            length = beat(clip_start(j + 1) - clip_start(j))
            song["patterns"].append(dict(id=pid, name=f"{part.name} {j * 8 + 1:02d}", notes=group))
            song["clips"].append(dict(id=f"clip-{pid}", patternId=pid, row=row, start=beat(clip_start(j)),
                                      length=length, repeat=False, channelId="", muted=False,
                                      audioSource=False, loopLength=length, sourceOffset=beat(0)))
    manifest = dict(application="Centweave", formatVersion=song["formatVersion"], version="1.0.0h")
    with zipfile.ZipFile(path, "w", compression=zipfile.ZIP_DEFLATED) as archive:
        for name, payload in (("manifest.json", manifest), ("document.json", song)):
            archive.writestr(zipfile.ZipInfo(name), json.dumps(payload, separators=(",", ":")),
                             compress_type=zipfile.ZIP_DEFLATED)


def write_practice(music, path):
    """Use independent ports for channel 10 so a kit change never retunes the other pads."""
    midi = mido.MidiFile(type=1, ticks_per_beat=PPQ)

    def add_track(name, events):
        track = midi.add_track(name)
        tick = 0
        for t, message in sorted(events, key=lambda item: item[0]):
            track.append(message.copy(time=t - tick))
            tick = t
        track.append(mido.MetaMessage("end_of_track", time=END - tick))

    conductor = [(0, mido.MetaMessage("set_tempo", tempo=333333)),
                 (0, mido.MetaMessage("time_signature", numerator=2, denominator=4)),
                 (PICKUP, mido.MetaMessage("time_signature", numerator=4, denominator=4))]
    conductor += [(PICKUP + j * PHRASE, mido.MetaMessage("marker", text=name)) for j, name in enumerate(SECTIONS)]
    add_track("False Testament", conductor)
    for i, (part, notes) in enumerate(zip(PARTS, music)):
        piano = part.pad is None
        ch = i if piano else 9
        instrument = "Release Cut VCSL" if piano else part.name
        events = [(0, mido.MetaMessage("midi_port", port=0 if piano else i - 4)),
                  (0, mido.MetaMessage("instrument_name", name=instrument)),
                  (0, mido.Message("program_change", channel=ch, program=part.preset))]

        def cc(number, value):
            events.append((0, mido.Message("control_change", channel=ch, control=number, value=value)))

        cc(7, part.cc7)
        cc(10, 64)
        if piano:
            # RPN 0,0 sets the wheel range before the first key. Deselect it afterwards.
            for number, value in [(101, 0), (100, 0), (6, BEND_RANGE), (38, 0), (101, 127), (100, 127)]:
                cc(number, value)
            events.append((0, mido.Message("pitchwheel", channel=ch, pitch=BEND)))
        for start, key, duration, velocity in notes:
            on = mido.Message("note_on", channel=ch, note=key, velocity=velocity)
            events.append((start, on))
            events.append((start + duration, mido.Message("note_off", channel=ch, note=key, velocity=0)))
        add_track(part.name, events)
    midi.save(path)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("source", type=Path)
    parser.add_argument("--output", type=Path, default=EXAMPLES)
    args = parser.parse_args()
    midi = args.output / "False-Testament.mid"
    if args.source.resolve() == midi.resolve():
        parser.error("Do not overwrite the source file")
    music = read_export(args.source)
    args.output.mkdir(parents=True, exist_ok=True)
    write_project(music, args.output / "False-Testament.cwv")
    write_practice(music, midi)
    print(f"{sum(map(len, music))} notes across {len(music)} parts in {args.output}")


if __name__ == "__main__":
    main()
