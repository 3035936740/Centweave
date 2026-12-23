from pathlib import Path
import hashlib,json,struct,zipfile
from license_inventory import validate_dependency_inventory
root=Path(__file__).resolve().parents[1]
manifest=json.loads((root/'resources/resource_manifest.json').read_text())
for resource in manifest['resources']:
 p=root/'resources'/resource['file'];data=p.read_bytes()
 assert hashlib.sha256(data).hexdigest()==resource['sha256'],str(p)+' hash mismatch'
 for evidence in resource['licenseEvidence']:assert (root/'resources'/evidence).is_file(),evidence
 if p.suffix.lower() in ('.sf2','.sf3'):
  assert data[:4]==b'RIFF' and data[8:12]==b'sfbk' and struct.unpack('<I',data[4:8])[0]+8==len(data)
  offset=12;sections=[]
  while offset<len(data):
   name=data[offset:offset+4];size=struct.unpack('<I',data[offset+4:offset+8])[0]
   assert offset+8+size<=len(data)
   if name==b'LIST':sections.append(data[offset+8:offset+12])
   offset+=8+size+(size%2)
  assert all(s in sections for s in [b'INFO',b'sdta',b'pdta'])
 print('PASS resource:',resource['name'])
assert 'Copyright (c) 2023 BioHazard' in (root/'LICENSES/MusicBoxDesigner-MIT.txt').read_text()
application_license=(root/'LICENSE').read_text(encoding='utf-8')
assert application_license.startswith('MIT License\n')
assert 'Copyright (c) 2026 BingAlpha' in application_license
assert 'THE SOFTWARE IS PROVIDED "AS IS"' in application_license
license_manifest=json.loads((root/'LICENSES/manifest.json').read_text(encoding='utf-8'))
assert license_manifest['applicationLicense']=='MIT'
locked=json.loads((root/'dependencies.lock.json').read_text(encoding='utf-8'))['dependencies']
try:
 validate_dependency_inventory(locked,license_manifest['dependencies'])
except ValueError as error:
 raise SystemExit(str(error)) from None
notice_names={n['file'] for n in license_manifest['notices']}
for group in ('dependencies','resources','designReferences','optionalDevelopmentTools'):
 for component in license_manifest[group]:
  assert component['notices'] and set(component['notices'])<=notice_names,component['name']
for notice in license_manifest['notices']:
 path=root/'LICENSES'/notice['file']
 assert path.resolve().is_relative_to((root/'LICENSES').resolve())
 assert hashlib.sha256(path.read_bytes()).hexdigest()==notice['sha256'],str(path)+' license changed'
 if notice.get('source'):
  source=root/notice['source']
  if source.is_file():
   assert hashlib.sha256(source.read_bytes()).hexdigest()==notice['sourceSha256'],str(source)+' upstream changed'
   if not notice.get('extracted'):assert path.read_bytes()==source.read_bytes()
assert not (root/'LICENSES/Centweave-Plugin-Exception.txt').exists()
print('PASS MIT application license, all pinned dependencies and complete notice inventory')
for dep in json.loads((root/'dependencies.lock.json').read_text())['dependencies']:
 assert len(dep['sha256'])==64 and dep['license']
print('PASS manifest licenses and upstream attribution')

for dep in json.loads((root/'dependencies.lock.json').read_text())['dependencies']:
 for patch in dep.get('localModifications', []):
  assert hashlib.sha256((root/patch['file']).read_bytes()).hexdigest()==patch['sha256'], 'Local patch hash mismatch'
  original=root/'third_party/sources'/dep['name']/patch['upstreamSource']
  assert hashlib.sha256(original.read_bytes()).hexdigest()==patch['upstreamSourceSha256'], 'Patched upstream source mismatch'
  assert patch['license']==dep['license'], 'Local patch must retain the component license'
print('PASS local dependency patch sources and license manifest')

assert "Copyright (c) 2003-2010 Mark Borgerding" in (root/"LICENSES/KISS-FFT-BSD3.txt").read_text()
assert hashlib.sha256((root/"downloads/kissfft-131.1.0.zip").read_bytes()).hexdigest()=="9c2e19cc34ed910dcb509fd8ab561a523b923b6578703ace8c8f37f5a286bb25"
print("PASS KISS FFT pinned archive and BSD attribution")

assert "Copyright (c) 2012-2016, Erik de Castro Lopo" in (root/"LICENSES/libsamplerate-BSD2.txt").read_text()
assert hashlib.sha256((root/"downloads/samplerate-0.2.2.zip").read_bytes()).hexdigest()=="7bd06fabd57027e9c0fa22e6bd873e4916ab96ea132d6cb1b76e7fdd2ade1d20"
print("PASS libsamplerate pinned archive and BSD attribution")

for name,sha in [("signalsmith-basics-369e906e03760ec219d07b06fa06dc4fd099f377","098f8b308d5a978705c173ad52d67ac206b5f58c9c0d8c8d6ffe41a0ac06c068"),("signalsmith-dsp-v1.7.1","fa9ebe820fb28e89cb52c7b5da10b4d7a41d4ba28ee45d96dfc8371cd70e7035")]:
 assert hashlib.sha256((root/"downloads"/(name+".zip")).read_bytes()).hexdigest()==sha
for name in ["signalsmith-basics","signalsmith-dsp"]:
 assert (root/"LICENSES"/(name+"-MIT.txt")).read_bytes()==(root/"third_party/sources"/name/"LICENSE.txt").read_bytes()
print("PASS Signalsmith pinned archives and complete MIT notices")

ebur=json.loads((root/'dependencies.lock.json').read_text())['dependencies']
ebur=next(dep for dep in ebur if dep['name']=='ebur128')
assert ebur['tag']=='67b33abe1558160ed76ada1322329b0e9e058b02'
assert hashlib.sha256((root/'downloads'/('ebur128-'+ebur['tag']+'.zip')).read_bytes()).hexdigest()==ebur['sha256']
for source,name in [('COPYING','libebur128-MIT.txt'),('doc/license/queue.txt','libebur128-queue-BSD3.txt'),('doc/license/R128Scan.txt','libebur128-R128Scan-MIT.txt')]:
 assert (root/'LICENSES'/name).read_bytes()==(root/'third_party/sources/ebur128'/source).read_bytes()
print('PASS libebur128 immutable archive, MIT and BSD queue notices')

pffft=next(dep for dep in json.loads((root/'dependencies.lock.json').read_text())['dependencies'] if dep['name']=='pffft')
archive=root/'downloads'/('pffft-'+pffft['tag']+'.zip')
assert hashlib.sha256(archive.read_bytes()).hexdigest()==pffft['sha256']
with zipfile.ZipFile(archive) as source_zip:
 prefix=source_zip.namelist()[0].split('/')[0]+'/'
 for entry in source_zip.infolist():
  relative=entry.filename[len(prefix):]
  if entry.is_dir() or not relative.startswith(('src/','include/')):continue
  assert (root/'third_party/sources/pffft'/relative).read_bytes()==source_zip.read(entry), 'PFFFT extracted source drift: '+relative
print('PASS PFFFT pinned archive, extracted synthesis sources and full BSD notices')
