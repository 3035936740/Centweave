# Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
import json
import math
from pathlib import Path
import sys
try:
    import mido
except ImportError:
    print("SKIP: mido unavailable; independent program export not verified")
    raise SystemExit(77)
def verify(path):
    manifest=Path(path);expected=json.loads(manifest.read_text(encoding="utf-8"))
    midi=mido.MidiFile(manifest.parent/expected["midi"]);observed=[]
    for track in midi.tracks:
        at=0;state=[{"msb":0,"lsb":0,"selected":0,"program":0,"rpn0":127,"rpn1":127,"range":2,"fine":0,"bend":0} for _ in range(16)];active=set()
        for msg in track:
            at+=msg.time
            if msg.is_meta: continue
            s=state[msg.channel]
            if msg.type=="control_change":
                keys={0:"msb",32:"lsb",101:"rpn0",100:"rpn1"}
                if msg.control in keys:s[keys[msg.control]]=msg.value
                if (s["rpn0"],s["rpn1"])==(0,0):
                    if msg.control==6:s["range"]=msg.value
                    if msg.control==38:s["fine"]=msg.value
            elif msg.type=="program_change":
                assert len(msg.bytes())==2 and msg.channel not in active,"Program changed under held private voice"
                s["program"]=msg.program;s["selected"]=s["msb"]*128+s["lsb"]
            elif msg.type=="pitchwheel":s["bend"]=msg.pitch
            elif msg.type=="note_on" and msg.velocity:
                assert msg.channel not in active
                active.add(msg.channel)
                hz=440*2**((msg.note-69+s["bend"]*(s["range"]+s["fine"]/100)/8192)/12)
                observed.append({"tick":at,"bank":s["selected"],"program":s["program"],"hz":hz})
            elif msg.type in ("note_off","note_on"):active.discard(msg.channel)
        assert not active
    order=lambda e:(e["tick"],e.get("hz",0))
    observed.sort(key=order);references=sorted(expected["notes"],key=order)
    assert len(observed)==len(references),(len(observed),len(references))
    for actual,reference in zip(observed,references):
        assert all(actual[k]==reference[k] for k in ["tick","bank","program"]),(actual,reference)
        if "hz" in reference:assert abs(1200*math.log2(actual["hz"]/reference["hz"]))<=.1,(actual,reference)
    print("PASS independent mido:",manifest.name,len(observed),"notes, programs/banks, two-byte events, held presets, microtonal Hz")
for path in sys.argv[1:]:verify(path)
