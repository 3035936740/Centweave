# Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
# Generated mathematical test sound data: CC0-1.0. No external samples.
import math
import pathlib
import struct
import sys

def chunk(name, data):
    return name.encode("ascii") + struct.pack("<I", len(data)) + data + (b"\0" if len(data) % 2 else b"")

def text_chunk(kind, data):
    return chunk(kind, data + (b"\0" if len(data) % 2 else b""))

def listing(kind, parts):
    return chunk("LIST", kind.encode("ascii") + b"".join(parts))

def name(text):
    return text.encode("ascii").ljust(20, b"\0")

presets = [(0, 0, 0), (0, 1, 120), (128, 1, 240), (2, 3, 360)]
info = listing("INFO", [chunk("ifil", struct.pack("<HH", 2, 1)), text_chunk("isng", b"EMU8000\0"), text_chunk("INAM", b"Centweave program-change fixture\0"), text_chunk("ICOP", b"CC0-1.0 mathematical samples; BingAlpha 2026\0")])
samples = b"".join(struct.pack("<h", int(16000 * math.sin(2 * math.pi * i / 100))) for i in range(44000)) + b"\0" * 92
phdr = b"".join(struct.pack("<20sHHHIII", name(f"Bank{bank}Program{program}"), program, bank, i, 0, 0, 0) for i, (bank, program, _) in enumerate(presets)) + struct.pack("<20sHHHIII", name("EOP"), 0, 0, len(presets), 0, 0, 0)
pbag = b"".join(struct.pack("<HH", i * 2, 0) for i in range(len(presets) + 1))
pgen = b"".join(struct.pack("<HHHH", 48, attenuation, 41, 0) for _, _, attenuation in presets) + b"\0" * 4
inst = struct.pack("<20sH20sH", name("Sine"), 0, name("EOI"), 1)
release_timecents = -1200 if "--long-release" in sys.argv[2:] else -6000
gens = [(43, 0x7f00), (58, 69), (54, 1), (38, release_timecents & 65535), (53, 0)]
shdr = struct.pack("<20sIIIIIBbHH", name("Sine"), 0, 44000, 100, 43900, 44000, 69, 0, 0, 1) + struct.pack("<20sIIIIIBbHH", name("EOS"), 44000, 44000, 44000, 44000, 44000, 0, 0, 0, 1)
pdta = listing("pdta", [chunk("phdr", phdr), chunk("pbag", pbag), chunk("pmod", b"\0" * 10), chunk("pgen", pgen), chunk("inst", inst), chunk("ibag", struct.pack("<HHHH", 0, 0, len(gens), 0)), chunk("imod", b"\0" * 10), chunk("igen", b"".join(struct.pack("<HH", *g) for g in gens) + b"\0" * 4), chunk("shdr", shdr)])
body = b"sfbk" + info + listing("sdta", [chunk("smpl", samples)]) + pdta
output = pathlib.Path(sys.argv[1])
output.parent.mkdir(parents=True, exist_ok=True)
output.write_bytes(b"RIFF" + struct.pack("<I", len(body)) + body)
