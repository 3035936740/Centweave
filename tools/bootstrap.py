"""Fetch immutable dependency inputs. No global package installations."""
from pathlib import Path
import urllib.request,hashlib,json,zipfile,tarfile,time,shutil
ROOT=Path(__file__).resolve().parents[1]
def download(url,path,expected):
 path.parent.mkdir(parents=True,exist_ok=True)
 if path.exists() and hashlib.sha256(path.read_bytes()).hexdigest()==expected:return
 error=None
 for attempt in range(3):
  try:
   with urllib.request.urlopen(url,timeout=300) as response:data=response.read()
   if hashlib.sha256(data).hexdigest()!=expected:raise RuntimeError('SHA256 mismatch: '+url)
   temporary=path.with_suffix(path.suffix+'.part');temporary.write_bytes(data);temporary.replace(path);return
  except Exception as e:error=e;time.sleep(attempt+1)
 raise RuntimeError(f'Download failed: {url}: {error}')
def main():
 lock=json.loads((ROOT/'dependencies.lock.json').read_text())
 for dep in lock['dependencies']:
  target=ROOT/'third_party/sources'/dep['name']
  if dep['kind']=='header':
   download(dep['url'],target/dep['file'],dep['sha256'])
   if dep['name']=='miniaudio':
    notice=ROOT/'LICENSES/miniaudio-MIT0-and-PublicDomain.txt';(target/'LICENSE').write_bytes(notice.read_bytes())
  elif dep['kind']=='tar.gz':
   archive=ROOT/'downloads'/f"{dep['name']}-{dep['tag']}.tar.gz";download(dep['url'],archive,dep['sha256'])
   with tarfile.open(archive,'r:gz') as package:
    for entry in package:
     if not entry.isfile():continue
     relative=Path(*Path(entry.name).parts[1:])
     output=(target/relative).resolve()
     if not output.is_relative_to(target.resolve()):raise RuntimeError('Archive path traversal')
     output.parent.mkdir(parents=True,exist_ok=True)
     with package.extractfile(entry) as src,output.open('wb') as dest:shutil.copyfileobj(src,dest)
  else:
   archive=ROOT/'downloads'/f"{dep['name'].replace('/', '-')}-{dep['tag']}.zip";download(dep['url'],archive,dep['sha256'])
   with zipfile.ZipFile(archive) as z:
    prefix=z.namelist()[0].split('/')[0]+'/'
    for entry in z.infolist():
     relative=entry.filename[len(prefix):]
     if not relative or entry.is_dir():continue
     output=(target/relative).resolve()
     if not output.is_relative_to(target.resolve()):raise RuntimeError('Archive path traversal')
     output.parent.mkdir(parents=True,exist_ok=True);output.write_bytes(z.read(entry))
  print(dep['name'],dep['tag'],'verified',flush=True)
if __name__=='__main__':main()
