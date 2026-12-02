# Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
import json,sys
from pathlib import Path
try:
    import mido
except ImportError:
    print('Mido unavailable');sys.exit(77)
def inspect(path):
    events=[];raw=[];starts=[]
    for track in mido.MidiFile(path).tracks:
        tick=0;programs={};bend={};rpn={};ranges={}
        for event in track:
            tick+=event.time
            if event.type=='program_change':
                programs[event.channel]=event.program;raw.append(('pc',event.program))
            if event.type=='pitchwheel':bend[event.channel]=event.pitch
            if event.type=='control_change':
                raw.append(('cc',event.control,event.value));channel=event.channel;selector=rpn.setdefault(channel,[127,127])
                if event.control==101:selector[0]=event.value
                if event.control==100:selector[1]=event.value
                if selector==[0,0]:
                    if event.control==6:ranges[channel]=float(event.value)
                    if event.control==38:ranges[channel]=int(ranges.get(channel,2))+event.value/100
            if event.type in ('note_on','note_off'):
                on=event.type=='note_on' and event.velocity>0
                pitch=event.note+bend.get(event.channel,0)/8192*ranges.get(event.channel,2) if on else 0
                events.append((tick,'on' if on else 'off',event.note,event.velocity if on else 0,pitch))
                if on:starts.append((tick,event.note,programs.get(event.channel,0)))
    return sorted(events),raw,sorted(starts)
cases=json.loads((Path(sys.argv[1])/'projection-cases.json').read_text(encoding='utf-8'))
assert len(cases)==4
for index,case in enumerate(cases):
    events,raw,starts=inspect(case['actual']);reference,_,_=inspect(case['reference'])
    assert events==reference,(index,events,reference)
    assert any(e[1]=='on' and abs(440*2**((e[4]-69)/12)-431)<.03 for e in events),(index,'431 Hz note lost')
    for expected in [('pc',7),('pc',3),('cc',96,0),('cc',7,90)]:assert expected in raw,(index,expected)
    if 'firstProgram' in case:assert starts[0][2]==case['firstProgram'],starts
    print('PASS initial MIDI projection',index,'note events',len(events),'timing/velocity unchanged; CC/Program retained')
