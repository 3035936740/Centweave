"""Independently verify bank selection in MIDI produced by actual UI cases."""
# Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
from pathlib import Path
import argparse
import mido

def verify(path, program):
    midi = mido.MidiFile(path)
    assert midi.type == 1 and midi.ticks_per_beat == 960
    notes, active = [], {}
    for track in midi.tracks:
        port, tick = 0, 0
        pending = [[0, 0] for _ in range(16)]
        selected = [(0, 0) for _ in range(16)]
        for event in track:
            tick += event.time
            if event.type == 'midi_port':
                port = event.port
            elif event.type == 'control_change' and event.control in (0, 32):
                pending[event.channel][event.control == 32] = event.value
            elif event.type == 'program_change':
                msb, lsb = pending[event.channel]
                selected[event.channel] = (128 * msb + lsb, event.program)
            elif event.type == 'note_on' and event.velocity:
                key = (port, event.channel, event.note)
                assert key not in active, (path, 'duplicate key', key)
                active[key] = tick
                bank, selected_program = selected[event.channel]
                msb, lsb = pending[event.channel]
                notes.append((event.note, tick, bank, selected_program, 128 * msb + lsb))
            elif event.type == 'note_off' or (event.type == 'note_on' and not event.velocity):
                key = (port, event.channel, event.note)
                assert key in active and tick > active.pop(key), (path, 'invalid release', key)
    assert not active, (path, 'unterminated notes')
    assert sorted(notes) == [(69, 0, 0, 0, 0), (70, 4, 0, 0, 130), (72, 10, 130, program, 131)], (path, notes)
    print('PASS independent Bank/Program MIDI:', path)

if __name__ == '__main__':
    parser = argparse.ArgumentParser()
    parser.add_argument('root', type=Path)
    args = parser.parse_args()
    for kind, program in [('clap', 127), ('vst3', 7)]:
        for suffix in ['', '-isolated']:
            for language in ['en', 'zh']:
                verify(args.root / f'plugin-bank-{kind}{suffix}-{language}' / 'plugin-bank.mid', program)
