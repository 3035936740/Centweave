# Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
"""Decode the actual exported SMF with optional mido; compare musical events."""
import json
import math
from pathlib import Path
import sys

try:
    import mido
except ImportError:
    print("SKIP: optional mido is not installed; independent MIDI parser not verified")
    raise SystemExit(77)

manifest = Path(sys.argv[1])
expected = json.loads(manifest.read_text(encoding="utf-8"))
midi = mido.MidiFile(manifest.parent / expected["midi"])
assert midi.type == 1 and midi.ticks_per_beat == 960
rack_midi = mido.MidiFile(manifest.parent / expected["rackMidi"])
assert rack_midi.type == 1 and len(rack_midi.tracks) == 4
assert [track.name for track in rack_midi.tracks[1:]] == ["Brass", "Strings", "Piano"]
for index, track in enumerate(rack_midi.tracks[1:]):
    notes = [message for message in track if message.type == "note_on" and message.velocity]
    assert [note.note for note in notes] == [60 + index]
pedal_file = mido.MidiFile(manifest.parent / expected["pedalMidi"])
pedal_events = set()
for track in pedal_file.tracks[1:]:
    tick = 0
    for message in track:
        tick += message.time
        if message.type == "control_change" and message.control in (64, 66, 67):
            pedal_events.add((tick, message.control, message.value))
assert {(480, 64, 127), (720, 66, 127), (2880, 66, 0), (3360, 64, 0)} <= pedal_events
assert any(cc == 67 and 0 < value < 127 for _, cc, value in pedal_events)
references = {}
for event in expected["events"]:
    references.setdefault(event["id"], []).append(event)
unmatched = set(references)
observed = {}
maximum_error = 0.0
devices = set()
ports = set()
address_owners = {}

def compare_frequency(actual, target):
    global maximum_error
    error = abs(1200 * math.log2(actual / target))
    maximum_error = max(maximum_error, error)
    assert error <= expected["maximumPitchErrorCents"] + 1e-8, (actual, target, error)

for track_index, track in enumerate(midi.tracks[1:]):
    port = None
    tick = 0
    active = {}
    state = [{"range": 2, "fine": 0, "bend": 0, "pressure": 0,
              "brightness": 64, "bank_msb": 0, "bank_lsb": 0,
              "program": 0, "rpn_msb": 127, "rpn_lsb": 127}
             for _ in range(16)]
    def frequency(channel, key):
        s = state[channel]
        return 440 * 2 ** ((key - 69 + s["bend"] * (s["range"] + s["fine"] / 100) / 8192) / 12)
    for message in track:
        tick += message.time
        if message.is_meta:
            if message.type == "midi_port":
                assert port is None
                port = message.port
                ports.add(port)
            if message.type == "device_name":
                devices.add(message.name)
            continue
        assert port is not None and message.channel != 9
        channel = message.channel
        assert address_owners.setdefault((port, channel), track_index) == track_index
        s = state[channel]
        if message.type == "control_change":
            cc, value = message.control, message.value
            names = {101: "rpn_msb", 100: "rpn_lsb", 0: "bank_msb", 32: "bank_lsb", 74: "brightness"}
            if cc in names:
                s[names[cc]] = value
            if cc in (6, 38) and (s["rpn_msb"], s["rpn_lsb"]) == (0, 0):
                assert channel not in active, "Bend range changed under a sounding note"
                s["range" if cc == 6 else "fine"] = value
            if cc == 74 and channel in active:
                observed[active[channel][0]].append(("brightness", tick, value))
        elif message.type == "program_change":
            assert channel not in active
            s["program"] = message.program
        elif message.type == "pitchwheel":
            s["bend"] = message.pitch
            if channel in active:
                note_id, key = active[channel]
                observed[note_id].append(("pitch", tick, frequency(channel, key)))
        elif message.type == "aftertouch":
            s["pressure"] = message.value
            if channel in active:
                observed[active[channel][0]].append(("pressure", tick, message.value))
        elif message.type == "note_on" and message.velocity:
            assert channel not in active, "Two simultaneous notes share one bend channel"
            hz = frequency(channel, message.note)
            candidates = [key for key in unmatched if references[key][0]["tick"] == tick]
            assert candidates
            note_id = min(candidates, key=lambda key: abs(math.log2(hz / references[key][0]["hz"])))
            reference = references[note_id][0]
            assert track.name == reference["rack"]
            compare_frequency(hz, reference["hz"])
            assert s["bank_msb"] * 128 + s["bank_lsb"] == reference["bank"]
            assert s["program"] == reference["preset"]
            assert s["pressure"] == 0 and s["brightness"] == 64, "Reused channel leaked another note's expression"
            unmatched.remove(note_id)
            active[channel] = note_id, message.note
            observed[note_id] = [("on", tick, hz)]
        elif message.type in ("note_off", "note_on"):
            assert channel in active
            note_id, key = active.pop(channel)
            assert key == message.note
            observed[note_id].append(("off", tick, 0))
        else:
            raise AssertionError(message)
    assert not active, "Missing Note Off"

assert not unmatched and len(observed) == len(references) == 192
assert ports == set(range(expected["ports"])) and len(devices) == expected["ports"]
for note_id, reference in references.items():
    actual = observed[note_id]
    assert len(actual) == len(reference), (note_id, len(actual), len(reference))
    for (kind, tick, value), target in zip(actual, reference):
        assert kind == target["kind"] and tick == target["tick"], (kind, tick, target)
        if kind in ("on", "pitch"):
            compare_frequency(value, target["hz"])
        elif kind in ("pressure", "brightness"):
            assert value == math.floor(target["value"] * 127 + 0.5)
capacity = mido.MidiFile(manifest.parent / expected["capacityMidi"])
assert capacity.type == 1 and len(capacity.tracks) == 257
capacity_notes = 0
capacity_ports = set()
for track in capacity.tracks[1:]:
    selected_port = None
    active = set()
    for message in track:
        if message.type == "midi_port":
            selected_port = message.port
            assert selected_port not in capacity_ports
            capacity_ports.add(selected_port)
        elif message.type == "note_on" and message.velocity:
            assert selected_port is not None and message.channel != 9
            assert message.channel not in active
            active.add(message.channel)
            capacity_notes += 1
        elif message.type == "note_off":
            assert message.channel in active
            active.remove(message.channel)
    assert not active
assert capacity_ports == set(range(256)) and capacity_notes == 3840
# Independent controller receiver model. It keeps key-up voices alive under pedals;
# merely checking Note On/Off counts would miss channel reuse retuning held voices.
def controller_messages(filename):
    result = []
    for track_index, track in enumerate(mido.MidiFile(manifest.parent / filename).tracks[1:]):
        tick = 0
        port = None
        for order, msg in enumerate(track):
            tick += msg.time
            if msg.type == "midi_port":
                port = msg.port
            elif not msg.is_meta:
                assert port is not None
                result.append((tick, track_index, order, port, msg))
    return sorted(result, key=lambda e: e[:3])

raw_messages = controller_messages(expected["controllerMidi"])
raw_state = {}
raw_active = {}
raw_notes = []
controller_only_events = []

def state_for(key):
    return raw_state.setdefault(key, {"cc": {7: 100, 10: 64, 11: 127, 74: 64}, "sustain": False,
                                      "sostenuto": False, "rpn": [127, 127], "range": 2})

def release_if_needed(key, tick):
    if key not in raw_active:
        return
    note = raw_active[key]
    state = state_for(key)
    if not note["down"] and not state["sustain"] and not (state["sostenuto"] and note["latched"]):
        note["released"] = tick
        del raw_active[key]

for tick, _, _, port, msg in raw_messages:
    key = (port, msg.channel)
    state = state_for(key)
    if msg.type == "control_change":
        cc, value = msg.control, msg.value
        assert not (cc == 1 and value == 97), "Consumed controller was emitted again"
        if cc == 11 and value == 51:
            controller_only_events.append(tick)
        if cc == 101:
            state["rpn"][0] = value
        if cc == 100:
            state["rpn"][1] = value
        if cc in (6, 38) and state["rpn"] == [0, 0]:
            assert key not in raw_active, "Retuned a pedal-held voice through channel reuse"
        if cc == 64:
            state["sustain"] = value >= 64
        if cc == 66:
            if value >= 64 and not state["sostenuto"] and key in raw_active:
                raw_active[key]["latched"] = raw_active[key]["down"]
            state["sostenuto"] = value >= 64
            if value < 64 and key in raw_active:
                raw_active[key]["latched"] = False
        if cc == 121:
            state["sustain"] = state["sostenuto"] = False
            state["cc"][74] = 64
            if key in raw_active:
                raw_active[key]["latched"] = False
        if cc == 120 and key in raw_active:
            raw_active[key]["released"] = tick
            del raw_active[key]
        if cc == 123 and key in raw_active:
            raw_active[key]["down"] = False
        state["cc"][cc] = value
        release_if_needed(key, tick)
    elif msg.type == "note_on" and msg.velocity:
        assert key not in raw_active, "Private channel reused while a released note was pedal-held"
        assert state["cc"][7] == 80 and state["cc"][10] == 20, "Clipped CC prefix not chased"
        assert state["cc"][74] == (64 if msg.note == 66 else 30), "CC74 chase/reset differs"
        note = {"key": msg.note, "tick": tick, "down": True, "latched": False, "released": None}
        raw_active[key] = note
        raw_notes.append(note)
    elif msg.type in ("note_on", "note_off"):
        # Explicit Note Off following CC120/123 is harmless and keeps dumb receivers tidy.
        if key in raw_active:
            assert raw_active[key]["key"] == msg.note
            raw_active[key]["down"] = False
            release_if_needed(key, tick)
assert not raw_active
assert len(raw_notes) == 14
for cycle in range(2):
    for key, start, release in [(60, 0, 2), (61, 1.25, 2), (62, 2.25, 3), (63, 2.5, 2.75),
                                (64, 3, 3.25), (65, 3.5, 3.75), (66, 3.9, 3.95)]:
        matching = [n for n in raw_notes if n["key"] == key and n["tick"] == round((cycle * 4 + start) * 960)]
        assert len(matching) == 1 and matching[0]["released"] == round((cycle * 4 + release) * 960), matching
assert controller_only_events == [1440, 5280], controller_only_events
only_messages = controller_messages(expected["controllerOnlyMidi"])
assert not any(m.type in ("note_on", "note_off") for *_, m in only_messages)
assert [(t, m.value) for t, _, _, _, m in only_messages if m.type == "control_change" and m.control == 11 and m.value == 51] == [(1440, 51), (5280, 51)]

# Crop starts after one physical Note Off: reconstruct its original sostenuto latch,
# without capturing a second key that was pressed after the pedal went down.
crop_states, crop_active, crop_notes = {}, {}, []
for tick, _, _, port, msg in controller_messages(expected["controllerCropMidi"]):
    key = (port, msg.channel)
    state = crop_states.setdefault(key, {"sustain": False, "sostenuto": False})
    if msg.type == "note_on" and msg.velocity:
        assert key not in crop_active
        note = {"key": msg.note, "start": tick, "down": True, "latched": False, "released": None}
        crop_active[key] = note
        crop_notes.append(note)
    elif msg.type == "note_off" and key in crop_active:
        crop_active[key]["down"] = False
    elif msg.type == "control_change":
        if msg.control == 64:
            state["sustain"] = msg.value >= 64
        if msg.control == 66:
            if msg.value >= 64 and not state["sostenuto"] and key in crop_active:
                crop_active[key]["latched"] = crop_active[key]["down"]
            state["sostenuto"] = msg.value >= 64
            if msg.value < 64 and key in crop_active:
                crop_active[key]["latched"] = False
        if msg.control == 121:
            state["sustain"] = state["sostenuto"] = False
        if msg.control == 123 and key in crop_active:
            crop_active[key]["down"] = False
        if msg.control == 120 and key in crop_active:
            crop_active[key]["released"] = tick
            del crop_active[key]
    if key in crop_active:
        note = crop_active[key]
        if not note["down"] and not state["sustain"] and not (state["sostenuto"] and note["latched"]):
            note["released"] = tick
            del crop_active[key]
assert not crop_active and len(crop_notes) == 3
assert sorted((n["key"], n["start"], n["released"]) for n in crop_notes) == [(60, 0, 1440), (61, 0, 480), (62, 240, 1440)], crop_notes

# RPN fine/coarse tuning and NRPN history are retained, but raw bend-range updates
# cannot replace the host range representing the authoritative per-note frequency.
parameter_messages = controller_messages(expected["parameterMidi"])
parameter_state = {}
parameter_notes = {}
parameter_checks = []
last_tick = None

def check_parameters(at):
    for key, note in parameter_notes.items():
        state = parameter_state[key]
        raw_pitch = note - 69 + state["bend"] * (state["range"] + state["range_fine"] / 100) / 8192
        hz = 440 * 2 ** (raw_pitch / 12)
        assert abs(1200 * math.log2(hz / 564.707394928)) < .02
        assert state["coarse"] == 65 and state["nrpn_value"] == 11
        assert state["nrpn_data"] == ([11, 23] if at < 1200 else [11, 9]), (at, state)
        assert state["fine"] == ([70, 23] if at < 1920 else [71, 12]), (at, state)
        parameter_checks.append(at)

for tick, _, _, port, msg in parameter_messages:
    if last_tick is not None and tick != last_tick:
        check_parameters(last_tick)
    last_tick = tick
    key = (port, msg.channel)
    state = parameter_state.setdefault(key, {"rpn": [127, 127], "nrpn": [127, 127], "kind": "rpn", "range": 2, "range_fine": 0,
                                            "fine": [64, 0], "coarse": 64, "nrpn_value": None, "nrpn_data": None, "data": [0, 0], "bend": 0})
    if msg.type == "control_change":
        cc, value = msg.control, msg.value
        if cc in (101, 100):
            state["kind"] = "rpn"
            state["rpn"][int(cc == 100)] = value
        if cc in (99, 98):
            state["kind"] = "nrpn"
            state["nrpn"][int(cc == 98)] = value
        if cc in (6, 38):
            state["data"][int(cc == 38)] = value
            if state["kind"] == "rpn":
                if state["rpn"] == [0, 0]:
                    state["range" if cc == 6 else "range_fine"] = value
                elif state["rpn"] == [0, 1]:
                    state["fine"] = state["data"].copy()
                elif state["rpn"] == [0, 2] and cc == 6:
                    state["coarse"] = value
            elif state["nrpn"] == [1, 8]:
                state["nrpn_value"] = state["data"][0]
                state["nrpn_data"] = state["data"].copy()
    elif msg.type == "pitchwheel":
        state["bend"] = msg.pitch
    elif msg.type == "note_on" and msg.velocity:
        parameter_notes[key] = msg.note
    elif msg.type == "note_off":
        parameter_notes.pop(key, None)
assert parameter_checks and not parameter_notes
# Read the exported member channel directly. Its pitch wheel must continue
# changing after the recorded physical Note Off and before pedal-up.
master_tracks = mido.MidiFile(manifest.parent / expected["masterTailMidi"]).tracks
master_tones = []
for track in master_tracks:
    tick = 0
    for msg in track:
        tick += msg.time
        if msg.type == "note_on" and msg.velocity:
            master_tones.append((track, msg.channel, msg.note, tick))
assert len(master_tones) == 1
track, channel, key, onset_tick = master_tones[0]
assert onset_tick == 0
tick = 0
coarse_range = 2
selection = [127, 127]
bend = 0
damper = False
released = False
observed_bends = []
pressure = brightness = None
observed_expression = []
for msg in track:
    tick += msg.time
    if getattr(msg, "channel", None) != channel:
        continue
    if msg.type == "control_change":
        if msg.control in (101, 100):
            selection[101 - msg.control] = msg.value
        elif msg.control == 6 and selection == [0, 0]:
            coarse_range = msg.value
        elif msg.control == 64:
            damper = msg.value >= 64
        elif msg.control == 74:
            brightness = msg.value
            if tick == 1920:
                assert released and damper
                observed_expression.append(("brightness", brightness))
    elif msg.type == "aftertouch":
        pressure = msg.value
        if tick == 1920:
            assert released and damper
            observed_expression.append(("pressure", pressure))
    elif msg.type == "pitchwheel":
        bend = msg.pitch
        if tick == 1920:
            assert released and damper
            observed_bends.append((key - 69 + bend * coarse_range / 8192) * 100)
    elif msg.type == "note_on" and msg.velocity:
        assert (pressure, brightness) == (72, 100)
        assert damper and abs((key - 69 + bend * coarse_range / 8192) * 100 - 100) < .05
    elif msg.type == "note_off":
        assert tick == 960 and msg.velocity == 37 and damper
        assert (pressure, brightness) == (72, 82)
        released = True
assert released and not damper and len(observed_bends) == 1
assert abs(observed_bends[0] + 50) < .05
assert observed_expression == [("pressure", 96), ("brightness", 15)]
mode_file = mido.MidiFile(manifest.parent / expected["channelModeMidi"])
assert len(mode_file.tracks) == 2 and mode_file.ticks_per_beat == 960
mode_events = []
mode_releases = []
tick = 0
for msg in mode_file.tracks[1]:
    tick += msg.time
    if msg.type == "control_change" and msg.control in (122, 124, 125, 126, 127):
        mode_events.append((tick, msg.channel, msg.control, msg.value))
    elif msg.type == "note_off":
        mode_releases.append((tick, msg.channel, msg.note))
    assert msg.type != "sysex"
assert mode_events == [(480, 3, 122, 0), (720, 3, 124, 0), (960, 3, 125, 0),
                       (1200, 3, 126, 2), (1440, 3, 127, 0), (1680, 3, 122, 127)], mode_events
assert mode_releases == [(720, 3, 60), (1920, 4, 61)], mode_releases
report = {"notes": len(observed), "ports": len(ports), "events": len(expected["events"]),
          "rawControllerNotes": len(raw_notes), "controllerOnlyEvents": len(controller_only_events),
          "maximumCapacityNotes": capacity_notes, "maximumCapacityPorts": len(capacity_ports),
          "maximumDecodedPitchErrorCents": maximum_error, "independentParser": "mido"}
(manifest.parent / "decoded-report.json").write_text(json.dumps(report, indent=2) + "\n", encoding="utf-8")
print("PASS independent MIDI decode:", json.dumps(report))
