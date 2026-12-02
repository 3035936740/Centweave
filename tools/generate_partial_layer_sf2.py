# Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
# Mathematical samples generated here are CC0-1.0; no external recordings.
import math
import pathlib
import struct
import sys


def chunk(name, data):
    return name.encode('ascii') + struct.pack('<I', len(data)) + data + b'\0' * (len(data) % 2)


def listing(kind, parts):
    return chunk('LIST', kind.encode('ascii') + b''.join(parts))


def name(text):
    return text.encode('ascii').ljust(20, b'\0')


def text_chunk(kind, text):
    return chunk(kind, text + b'\0' * (len(text) % 2))


samples = bytearray()
headers = []
for index, (label, length, phase) in enumerate([
    ('ShortTransient', 256, 0), ('LongLeft', 8192, 0), ('LongRight', 8192, .7)
]):
    start = len(samples) // 2
    for i in range(length):
        amplitude = 9000 * (1 - i / length) if index == 0 else 6000
        samples += struct.pack('<h', int(amplitude * math.sin(2 * math.pi * i / 100 + phase)))
    samples += b'\0' * 92
    loop_start, loop_end = (start + 100, start + 8100) if index else (start, start + length)
    headers.append(struct.pack('<20sIIIIIBbHH', name(label), start, start + length - 1,
                               loop_start, loop_end, 44000, 69, 0, 0, 1))
end = len(samples) // 2
headers.append(struct.pack('<20sIIIIIBbHH', name('EOS'), end, end, end, end, 44000, 0, 0, 0, 1))
generators = []
bags = []
ended_mixture = '--ended-mixture' in sys.argv[2:]
for i, pan in enumerate([0, -500, 500]):
    bags.append(struct.pack('<HH', len(generators), 0))
    key_range = (0x4500 if i == 0 else 0x7f46) if ended_mixture else 0x7f00
    generators += [(43, key_range), (58, 69), (54, int(i != 0)), (17, pan & 65535),
                   (38, (-1200) & 65535), (53, i)]
bags.append(struct.pack('<HH', len(generators), 0))
pdta = listing('pdta', [
    chunk('phdr', struct.pack('<20sHHHIII', name('Partial layers'), 0, 0, 0, 0, 0, 0)
          + struct.pack('<20sHHHIII', name('EOP'), 0, 0, 1, 0, 0, 0)),
    chunk('pbag', struct.pack('<HHHH', 0, 0, 1, 0)),
    chunk('pmod', b'\0' * 10), chunk('pgen', struct.pack('<HH', 41, 0) + b'\0' * 4),
    chunk('inst', struct.pack('<20sH20sH', name('Three layers'), 0, name('EOI'), 3)),
    chunk('ibag', b''.join(bags)), chunk('imod', b'\0' * 10),
    chunk('igen', b''.join(struct.pack('<HH', *g) for g in generators) + b'\0' * 4),
    chunk('shdr', b''.join(headers))])
info = listing('INFO', [chunk('ifil', struct.pack('<HH', 2, 1)),
    text_chunk('isng', b'EMU8000\0'), text_chunk('INAM', b'Centweave partial-layer fixture\0'),
    text_chunk('ICOP', b'CC0-1.0 mathematical samples; BingAlpha 2026\0')])
body = b'sfbk' + info + listing('sdta', [chunk('smpl', samples)]) + pdta
output = pathlib.Path(sys.argv[1])
output.parent.mkdir(parents=True, exist_ok=True)
output.write_bytes(b'RIFF' + struct.pack('<I', len(body)) + body)
