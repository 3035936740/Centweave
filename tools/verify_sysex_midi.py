# Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
"""Independent Mido readback of the SysEx export integration fixtures.

Development-only verifier, not imported or bundled by the application.
"""
import json
import math
import sys
from pathlib import Path

try:
    import mido
except ImportError:
    print("SKIP independent parser: install the optional development tool mido")
    raise SystemExit(77)

root = Path(sys.argv[1])
files = json.loads((root / "latest.json").read_text(encoding="utf-8"))


def events(name):
    midi = mido.MidiFile(root / files.get(name, name))
    assert midi.type == 1 and midi.ticks_per_beat == 960
    for track in midi.tracks:
        tick, port = 0, None
        for message in track:
            tick += message.time
            if message.type == "midi_port":
                port = message.port
            yield tick, port, message


for filename in files["fractionalReleases"]:
    receipt_order = []
    for tick, port, message in events(filename):
        if message.type == "sysex":
            assert (tick, port, message.data[0]) == (1120, 0, 0x7D)
            receipt_order.append(message.data[1])
        elif message.type == "note_off":
            assert (tick, port, message.channel, message.note, message.velocity) == (1120, 0, 2, 69, 37)
            receipt_order.append(37)
        elif message.type == "program_change" and message.program == 5:
            assert (tick, port, message.channel) == (1120, 0, 2)
            receipt_order.append(5)
    assert receipt_order == [1, 37, 2, 5]

edges = [(tick, message.type) for tick, port, message in events("fractionalChase")
         if port == 0 and message.type in ("note_on", "note_off") and message.channel == 2]
assert edges == [(0, "note_on"), (0, "note_off")]

for case in files["subsampleReleases"]:
    release_order = {}
    for tick, port, message in events(case["file"]):
        if message.type == "sysex":
            assert message.data[0] == 0x7D
            token = message.data[1]
        elif message.type == "note_off":
            assert message.channel == 2 and message.note == 69
            token = 0
        else:
            continue
        assert tick == 960 + port * 1920
        release_order.setdefault(port, []).append(token)
    expected_order = [1, 0, 2, 3]
    assert release_order == ({0: [1, 0]} if case["cropped"] else {0: expected_order, 1: expected_order})

tokens = []
pitch = [0] * 16
ranges = [2] * 16
selectors = [(127, 127)] * 16
notes = []
for tick, port, msg in events("ordered"):
    if msg.type == "sysex":
        assert tick == 960 and port == 0 and tuple(msg.data) in ((0x7D, 1), (0x7D, 2))
        tokens.append("a" if msg.data[1] == 1 else "b")
    elif msg.type == "control_change":
        a, b = selectors[msg.channel]
        if msg.control == 101:
            a = msg.value
        if msg.control == 100:
            b = msg.value
        selectors[msg.channel] = (a, b)
        if msg.control == 6 and (a, b) == (0, 0):
            ranges[msg.channel] = msg.value
        if tick == 960 and msg.channel == 2 and (msg.control, msg.value) == (7, 91):
            tokens.append("cc")
    elif msg.type == "pitchwheel":
        pitch[msg.channel] = msg.pitch
    elif msg.type == "program_change" and tick == 960 and msg.channel == 11 and msg.program == 5:
        tokens.append("program")
    elif msg.type == "note_on" and msg.velocity:
        expected = {2: 431, 11: 567}[msg.channel]
        hz = 440 * 2 ** ((msg.note + pitch[msg.channel] * ranges[msg.channel] / 8192 - 69) / 12)
        assert tick == 960 and port == 0
        assert abs(1200 * math.log2(hz / expected)) < 0.02
        tokens.append("note" + str(msg.channel))
        notes.append(hz)
assert tokens == ["cc", "a", "note2", "b", "note11", "program"]
assert len(notes) == 2

repeats = {}
for tick, port, msg in events("repeated"):
    if msg.type == "sysex":
        assert tick == (3840 if port else 1920)
        repeats.setdefault(port, []).append(tuple(msg.data))
assert repeats == {0: [(125, 42), (125, 1), (125, 2)], 1: [(125, 42), (125, 1), (125, 2)]}
payloads = [tuple(msg.data) for _, _, msg in events("large") if msg.type == "sysex"]
assert len(payloads) == 2 and payloads[0] == (85,) * 16382 and payloads[1] == (125, 2)

audible = {}
audible_tempos = []
for tick, port, msg in events("audiblePreRoll"):
    if msg.type == "set_tempo":
        audible_tempos.append((tick, msg.tempo))
    if msg.type == "sysex":
        audible.setdefault(port, []).append((tick, "sysex", tuple(msg.data)))
    elif msg.type == "note_on" and msg.velocity:
        audible.setdefault(port, []).append((tick, "note", msg.channel))
    elif msg.type == "program_change" and msg.channel == 11 and msg.program == 5:
        audible.setdefault(port, []).append((tick, "program", msg.program))
assert set(audible) == {0, 1}
for port, messages in audible.items():
    start = (port + 1) * 960
    assert messages == [(start, "sysex", (125, 1)), (start, "note", 2),
                        (start, "sysex", (125, 2)), (start, "note", 11),
                        (start, "program", 5)]
assert audible_tempos == [(0, 625000), (960, 625000), (2880, 416667)]

for name, starts in (
    ("exactPreRollStart", {0: 963}),
    ("exactPreRollLead", {0: 960, 1: 1923}),
):
    actual = {}
    for tick, port, msg in events(name):
        if msg.type == "sysex":
            actual.setdefault(port, []).append((tick, "sysex", tuple(msg.data)))
        elif msg.type == "note_on" and msg.velocity:
            actual.setdefault(port, []).append((tick, "note", msg.channel))
    assert actual == {
        port: [(start, "sysex", (125, 1)), (start, "note", 2),
               (start, "sysex", (125, 2)), (start, "note", 11)]
        for port, start in starts.items()
    }

lead_meta = [(tick, msg) for tick, _, msg in events("exactPreRollLead")]
assert [(tick, msg.tempo) for tick, msg in lead_meta if msg.type == "set_tempo"] == [(0, 500000), (963, 500000)]
assert [(tick, msg.numerator, msg.denominator) for tick, msg in lead_meta if msg.type == "time_signature"] == [
    (0, 4, 4), (963, 7, 8)
]

for case in ("croppedEarlyProgram", "croppedAnchoredProgram"):
    cropped_program = []
    for tick, port, msg in events(case):
        if msg.type == "sysex":
            cropped_program.append((tick, port, msg.type, tuple(msg.data)))
        elif getattr(msg, "channel", None) == 11:
            if msg.type == "program_change" and msg.program == 5:
                cropped_program.append((tick, port, msg.type, msg.program))
            elif msg.type == "note_on" and msg.velocity or msg.type == "note_off":
                cropped_program.append((tick, port, msg.type, msg.note))
    assert cropped_program == [
        (1920, 0, "program_change", 5), (1920, 0, "note_on", 73),
        (2400, 0, "note_off", 73), (2400, 0, "sysex", (125, 1)),
        (2640, 0, "sysex", (125, 2)),
    ]

active, bend, changed = {}, 0, 0
selector, sensitivity = [127, 127], [None, None]
for tick, _, msg in events("glide"):
    if msg.type == "control_change" and msg.channel == 2:
        if msg.control in (101, 100):
            selector[101 - msg.control] = msg.value
        if msg.control in (6, 38) and selector == [0, 0]:
            sensitivity[int(msg.control == 38)] = msg.value
    if msg.type == "note_on" and msg.velocity:
        assert msg.channel == 2
        assert sensitivity == [2, 0], "A receiver ignoring RPN 0 would double a one-semitone wheel"
        active[msg.note] = msg.velocity
    if msg.type == "note_off":
        active.pop(msg.note, None)
    if msg.type == "pitchwheel" and active:
        assert msg.channel == 2
        bend = msg.pitch
        cents = (100 * sensitivity[0] + sensitivity[1]) * bend / 8192
        expected_cents = 50 * min(1, max(0, (tick - 960) / 960))
        assert abs(cents - expected_cents) < 0.08, (tick, cents, expected_cents)
        assert set(active) <= {69, 81}
        changed += 1
assert changed > 10 and not active

pressures = 0
for tick, _, msg in events("expression"):
    if msg.type == "aftertouch" and msg.channel == 2 and tick >= 960:
        expected = round(127 * (0.5 + 0.3 * min(1, max(0, (tick - 960) / 480))))
        assert abs(msg.value - expected) <= 1
        pressures += 1
assert pressures > 10

held, sustain, wheel, starts = {}, False, 0, []
for tick, _, msg in events("sustain"):
    if getattr(msg, "channel", None) != 2:
        continue
    if msg.type == "control_change" and msg.control == 64:
        sustain = msg.value >= 64
        if not sustain:
            held = {key: down for key, down in held.items() if down}
    if msg.type == "note_off":
        if sustain:
            held[msg.note] = False
        else:
            held.pop(msg.note, None)
    if msg.type == "pitchwheel":
        wheel = msg.pitch
        if held:
            assert wheel == 0  # A4 cannot be retuned while the pedal holds it.
    if msg.type == "note_on" and msg.velocity:
        held[msg.note] = True
        starts.append(tick)
assert starts == [960, 2400] and not held
down, latched, raised, observed = set(), set(), False, False
for tick, _, msg in events("latch"):
    if getattr(msg, "channel", None) != 2:
        continue
    if msg.type == "control_change" and msg.control == 66:
        if msg.value >= 64 and not raised:
            latched = down.copy()
        if msg.value < 64:
            latched.clear()
        raised = msg.value >= 64
        if tick == 720 and not raised:
            assert down == {81}, down  # The later note keeps sounding independently.
            observed = True
    elif msg.type == "note_on" and msg.velocity:
        down.add(msg.note)
    elif msg.type == "note_off":
        down.discard(msg.note)
        if tick == 0 and msg.note == 69:
            assert raised and 69 in latched  # The old released key remains pedal-held.
assert observed and not down and not latched


def native_notes(filename):
    programs, banks, selected_banks, ranges, selectors, bends = {}, {}, {}, {}, {}, {}
    active, notes = {}, []
    for tick, port, msg in events(filename):
        if not hasattr(msg, "channel"):
            continue
        lane = (port, msg.channel)
        if msg.type == "control_change":
            a, b = selectors.get(lane, (127, 127))
            bank = banks.get(lane, 0)
            if msg.control == 0:
                banks[lane] = (bank & 127) | (msg.value << 7)
            if msg.control == 32:
                banks[lane] = (bank & 16256) | msg.value
            if msg.control == 101:
                a = msg.value
            if msg.control == 100:
                b = msg.value
            selectors[lane] = (a, b)
            if msg.control == 6 and (a, b) == (0, 0):
                ranges[lane] = msg.value
        elif msg.type == "program_change":
            programs[lane] = msg.program
            selected_banks[lane] = banks.get(lane, 0)
        elif msg.type == "pitchwheel":
            bends[lane] = msg.pitch
        elif msg.type == "note_on" and msg.velocity:
            hz = 440 * 2 ** ((msg.note + bends.get(lane, 0) * ranges.get(lane, 2) / 8192 - 69) / 12)
            row = dict(tick=tick, hz=hz, program=programs.get(lane, 0), bank=selected_banks.get(lane, 0), end=None)
            notes.append(row)
            key = (lane, msg.note)
            assert key not in active
            active[key] = row
        elif msg.type == "note_off":
            row = active.pop((lane, msg.note), None)
            if row is not None:
                row["end"] = tick
    assert not active
    # Independent source lanes may interleave differently. Preserve the program
    # observed at each Note On, then identify voices by onset and decoded pitch.
    return sorted(notes, key=lambda note: (note["tick"], note["hz"]))


for case in files["nativeCases"]:
    source = native_notes(case["source"])
    assert len(source) == 2 and all(n["program"] == n["bank"] == 0 for n in source)
    private = native_notes(case["private"])
    assert len(private) == 3 and [n["tick"] for n in private] == [960, 960, 1920]
    plugin = case["kind"] in ("clap", "vst3")
    assert [n["program"] for n in private] == [0, 0, 5 if plugin else 0], private
    assert all(n["bank"] == 0 for n in private)
    assert all(abs(1200 * math.log2(n["hz"] / target)) < .02 for n, target in zip(private, (431, 567, 567))), (case["kind"], private)
    if plugin:
        for key, expected_end in (("earlyStop", 1920), ("lateStop", 960)):
            stopped = native_notes(case[key])
            assert len(stopped) == 3 and stopped[1]["end"] == expected_end, stopped
            assert [n["program"] for n in stopped] == [0, 0, 5]
        for key in ("bankPending", "sourceBankPending"):
            bank_notes = native_notes(case[key])
            assert [n["program"] for n in bank_notes] == [0, 0, 5]
            assert [n["bank"] for n in bank_notes] == [0, 0, 128], bank_notes
for key in ("mixedSource", "mixedPrivate"):
    mixed = native_notes(files[key])
    assert len(mixed) == 2
    assert mixed[0]["bank"] == mixed[0]["program"] == 0
    assert mixed[1]["bank"] == 129 and mixed[1]["program"] == 48
    assert abs(mixed[0]["hz"] - 431) < .01 and abs(mixed[1]["hz"] - 567) < .01
for case in files["channelModes"]:
    notes = native_notes(case["file"])
    assert len(notes) == 3 and [n["tick"] for n in notes] == [0, 0, 1920], notes
    assert [n["end"] for n in notes] == [960, 2880, 2880], notes
    assert all(abs(1200 * math.log2(n["hz"] / target)) < .02 for n, target in zip(notes, (431, 567, 554))), notes
    mode = [(tick, port, msg) for tick, port, msg in events(case["file"])
            if msg.type == "control_change" and msg.control == case["controller"]]
    assert len(mode) == 1 and mode[0][0] == 960 and mode[0][1] == 0 and mode[0][2].channel == 2
    assert mode[0][2].value == (4 if case["controller"] == 126 else 0)
    if case["pedal"]:
        pedal = [(tick, msg.value) for tick, _, msg in events(case["file"])
                 if msg.type == "control_change" and msg.channel == 2 and msg.control == case["pedal"]]
        assert (480, 127) in pedal and (1440, 0) in pedal, pedal
    cropped = native_notes(case["crop"])
    assert len(cropped) == 1 and cropped[0]["tick"] == case["cropTick"] and abs(cropped[0]["hz"] - 554) < .01, cropped
print("PASS independent Mido SMF readback: SysEx/order/Hz/ports, glide/pressure/pedals, native factory-index separation, captured Program, CC123 and CC124-127 release/crop")

# New manager-expression fixtures: an independent MIDI parser checks the final
# receiver state at explicit musical ticks, physical release bytes and routing.
for case in files["managerCases"]:
    decoded = list(events(case["file"]))
    for snapshot in case["snapshots"]:
        pressure, brightness, other_pressure, other_brightness = 0, 64, 0, 64
        for tick, port, message in decoded:
            if port != snapshot["port"] or tick > snapshot["tick"]:
                continue
            if message.type == "aftertouch":
                if message.channel == 2:
                    pressure = message.value
                if message.channel == 11:
                    other_pressure = message.value
            if message.type == "control_change" and message.control == 74:
                if message.channel == 2:
                    brightness = message.value
                if message.channel == 11:
                    other_brightness = message.value
        assert (pressure, brightness) == (snapshot["pressure"], snapshot["brightness"]), (case, snapshot, pressure, brightness)
        assert (other_pressure, other_brightness) == (40, 112)
    for cycle in range(case["cycles"]):
        onsets, releases, sysex = [], [], []
        for tick, port, message in decoded:
            if port != cycle:
                continue
            if message.type == "sysex":
                sysex.append((tick, tuple(message.data)))
            if message.type == "note_on" and message.velocity:
                onsets.append((tick, message.channel))
            if message.type == "note_off" or (message.type == "note_on" and not message.velocity):
                releases.append((tick, message.channel, message.velocity))
        base = cycle * 3840
        assert sorted(onsets) == ([(base, 2), (base, 2), (base, 11)] if case["polyphony"] else [(base, 2), (base, 11)])
        expected_off = (960 if case["pedalTail"] else 2880) - case["offset"]
        assert any(tick == base + expected_off and channel == 2 and (not case["pedalTail"] or velocity == 37) for tick, channel, velocity in releases)
        assert sysex == [(base + 3000 - case["offset"], (0x7D, 77))]
print("PASS manager/member expressions with SysEx: eleven full/repeat/crop, sustain/sostenuto-tail and same-frame polyphony files, CC74/reset, lane isolation and physical release")
