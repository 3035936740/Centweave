"""Independently inspect actual repair-workflow project, SMF and float WAV exports."""
# Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
from pathlib import Path
import argparse
import copy
import json
import math
import struct
import zipfile
import mido

def project(path):
    with zipfile.ZipFile(path) as archive:
        return json.loads(archive.read('document.json'))

def verify(folder, invalid):
    failed = project(folder / 'plugin-midi-failed.cwv')
    repaired = project(folder / 'plugin-midi-repaired.cwv')
    expected = copy.deepcopy(failed)
    controls = expected['patterns'][-1]['midiControls']
    assert controls[1]['controller'] == invalid
    controls[1]['controller'] = 0
    assert repaired == expected, (folder, 'repair changed unrelated project data')
    assert not (folder / 'plugin-midi-failed.wav').exists()
    midi = mido.MidiFile(folder / 'plugin-midi-repaired.mid')
    assert midi.type == 1 and midi.ticks_per_beat == 960
    notes, active, programs = [], {}, []
    for track in midi.tracks:
        port, tick = 0, 0
        bend, coarse, fine = [0]*16, [2]*16, [0]*16
        selectors = [(127,127)]*16
        for event in track:
            tick += event.time
            if event.type == 'midi_port': port = event.port
            elif event.type == 'control_change':
                a,b = selectors[event.channel]
                if event.control == 101: a = event.value
                if event.control == 100: b = event.value
                selectors[event.channel] = a,b
                if (a,b) == (0,0):
                    if event.control == 6: coarse[event.channel] = event.value
                    if event.control == 38: fine[event.channel] = event.value
            elif event.type == 'pitchwheel': bend[event.channel] = event.pitch
            elif event.type == 'program_change': programs.append(event.program)
            elif event.type == 'note_on' and event.velocity:
                key = port,event.channel,event.note
                assert key not in active
                active[key] = tick
                semitones = coarse[event.channel] + fine[event.channel]/100
                hz = 440*2**((event.note+bend[event.channel]*semitones/8192-69)/12)
                notes.append(hz)
            elif event.type == 'note_off' or (event.type == 'note_on' and not event.velocity):
                key = port,event.channel,event.note
                assert key in active and tick > active.pop(key)
    expected_hz = sorted(n['pitch']['value'] for n in repaired['patterns'][-1]['notes'])
    assert not active and len(notes) == len(expected_hz) == (3 if folder.name == 'automatic' else 2)
    assert programs and all(p == 0 for p in programs), (folder, programs)
    for actual, expected in zip(sorted(notes), expected_hz):
        assert abs(1200*math.log2(actual/expected)) < .02, (folder, actual, expected)
    wav = (folder / 'plugin-midi-repaired.wav').read_bytes()
    assert wav[:4] == b'RIFF' and wav[8:12] == b'WAVE'
    chunks, at = {}, 12
    while at+8 <= len(wav):
        name,size = struct.unpack_from('<4sI',wav,at)
        assert at+8+size <= len(wav)
        chunks[name] = wav[at+8:at+8+size]
        at += 8+size+(size&1)
    fmt = struct.unpack_from('<HHIIHH',chunks[b'fmt '])
    assert fmt[0:3] == (3,2,48000) and fmt[-1] == 32
    peak = 0
    for (value,) in struct.iter_unpack('<f',chunks[b'data']):
        assert math.isfinite(value)
        peak = max(peak,abs(value))
    assert peak > .005
    print('PASS independent repair project/MIDI/WAV:',folder)

if __name__ == '__main__':
    parser = argparse.ArgumentParser()
    parser.add_argument('root',type=Path)
    args = parser.parse_args()
    for kind in ('clap','vst3'):
        for isolated in ('','-isolated'):
            for language in ('en','zh'):
                folder = args.root/f'plugin-midi-repair-{kind}{isolated}-{language}'
                verify(folder,126 if kind=='clap' else 127)
                verify(folder/'automatic',126 if kind=='clap' else 127)
