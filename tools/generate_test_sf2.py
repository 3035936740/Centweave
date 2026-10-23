import struct,math,pathlib
p=pathlib.Path('tests/fixtures');p.mkdir(parents=True,exist_ok=True)
def chunk(name,data):return name.encode()+struct.pack('<I',len(data))+data+(b'\0' if len(data)%2 else b'')
def listing(kind,parts):return chunk('LIST',kind.encode()+b''.join(parts))
def text(name,s):return chunk(name,s.encode()+b'\0')
info=listing('INFO',[chunk('ifil',struct.pack('<HH',2,1)),text('isng','EMU8000'),text('INAM','Centweave calibrated sine'),text('ISFT','Centweave fixture generator')])
samples=b''.join(struct.pack('<h',int(16000*math.sin(2*math.pi*i/100))) for i in range(44000))+b'\0'*92
sdta=listing('sdta',[chunk('smpl',samples)])
name=lambda s:s.encode().ljust(20,b'\0')
phdr=struct.pack('<20sHHHIII',name('Sine'),0,0,0,0,0,0)+struct.pack('<20sHHHIII',name('EOP'),0,0,1,0,0,0)
inst=struct.pack('<20sH',name('Sine'),0)+struct.pack('<20sH',name('EOI'),1)
gens=[(43,0x7f00),(58,69),(54,1),(38,(-6000)&65535),(53,0)]
shdr=struct.pack('<20sIIIIIBbHH',name('Sine'),0,44000,100,43900,44000,69,0,0,1)+struct.pack('<20sIIIIIBbHH',name('EOS'),44000,44000,44000,44000,44000,0,0,0,1)
pdta=listing('pdta',[chunk('phdr',phdr),chunk('pbag',struct.pack('<HHHH',0,0,1,0)),chunk('pmod',b'\0'*10),chunk('pgen',struct.pack('<HH',41,0)),chunk('inst',inst),chunk('ibag',struct.pack('<HHHH',0,0,len(gens),0)),chunk('imod',b'\0'*10),chunk('igen',b''.join(struct.pack('<HH',*g) for g in gens)),chunk('shdr',shdr)])
body=b'sfbk'+info+sdta+pdta
(p/'calibrated-sine.sf2').write_bytes(b'RIFF'+struct.pack('<I',len(body))+body)
(p/'README.md').write_text('Generated mathematical sine, 440 Hz root, 44 kHz sample rate. No external samples. Generator Copyright (c) 2026 BingAlpha, MIT. This generated test sound data is dedicated under CC0-1.0. Not a default piano.\n')
