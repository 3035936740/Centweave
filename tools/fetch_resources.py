"""Fetch the audited factory sounds and font."""
from pathlib import Path
import sys,json,shutil,hashlib,struct,subprocess
from bootstrap import ROOT,download
manifest=json.loads((ROOT/'resources/resource_manifest.json').read_text())
piano=next(item for item in manifest['resources'] if 'archiveUrl' in item)
font=next(item for item in manifest['resources'] if 'generator' in item)
archive=ROOT/'downloads/UprightPianoKW-small-SF2-20190703.7z'
if not (ROOT/'resources'/piano['file']).exists():
 download(piano['archiveUrl'],archive,piano['archiveSha256'])
 sys.path.insert(0,str(ROOT/'downloads/python'))
 try:import py7zr
 except ImportError:
  subprocess.run([sys.executable,'-m','pip','install','--disable-pip-version-check','--target',str(ROOT/'downloads/python'),'py7zr==1.1.3'],check=True)
  import py7zr
 dest=ROOT/'downloads/piano-extracted'
 with py7zr.SevenZipFile(archive) as z:
  prefix='UprightPianoKW-small-SF2-20190703/'
  z.extract(dest,targets=[prefix+'UprightPianoKW-small-20190703.sf2',prefix+'readme.txt',prefix+'cc0.txt'])
 src=dest/prefix
 if 'CC0' not in (src/'readme.txt').read_text(encoding='utf-8'):raise RuntimeError('Package license not confirmed')
 target=ROOT/'resources/soundfonts';target.mkdir(parents=True,exist_ok=True)
 for a,b in [('UprightPianoKW-small-20190703.sf2','UprightPianoKW-small.sf2'),('readme.txt','UprightPianoKW-readme.txt'),('cc0.txt','CC0-1.0.txt')]:shutil.copyfile(src/a,target/b)
if not (ROOT/'resources'/font['file']).exists():
 download(font['downloadUrl'],ROOT/'downloads/fonts/NotoSansSC-variable.ttf',font['sourceSha256'])
 subprocess.run([sys.executable,'-m','pip','install','--target',str(ROOT/'downloads/python'),'fontTools==4.53.1'],check=True)
 subprocess.run([sys.executable,str(ROOT/'tools/build_font.py')],cwd=ROOT,check=True)
for resource in manifest['resources']:
 path=ROOT/'resources'/resource['file']
 if not path.exists() and resource.get('generator')=='tools/build_accidentals.py':
  download(resource['downloadUrl'],ROOT/'downloads/fonts/Bravura.otf',resource['sourceSha256'])
  subprocess.run([sys.executable,str(ROOT/resource['generator'])],cwd=ROOT,check=True)
 if not path.exists() and resource.get('downloadUrl') and not resource.get('modified'):
  download(resource['downloadUrl'],path,resource['sha256'])
 if hashlib.sha256(path.read_bytes()).hexdigest()!=resource['sha256']:raise RuntimeError('Resource hash mismatch: '+resource['name'])
 print(resource['name'],'verified')
