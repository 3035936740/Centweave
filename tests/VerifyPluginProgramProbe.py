# Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
import json,pathlib,subprocess,sys
probe,host,positive,ignored,unsupported,directory=sys.argv[1:]
directory=pathlib.Path(directory);directory.mkdir(parents=True,exist_ok=True)
def run(name,module,extra=(),expected=0):
    path=directory/(name+'.json');path.unlink(missing_ok=True)
    result=subprocess.run([probe,host,module,str(path),*extra],stdout=subprocess.PIPE,stderr=subprocess.STDOUT,timeout=60)
    (directory/(name+'.log')).write_bytes(result.stdout)
    assert result.returncode==expected,(name,result.returncode,result.stdout[-1000:])
    data=json.loads(path.read_text(encoding='utf-8'));assert data['ok']==(expected==0),name
    return data
for isolated in (False,True):
    suffix='isolated' if isolated else 'native';flags=['--isolated'] if isolated else []
    good=run('responding-'+suffix,positive,[*flags,'--channel','2'])
    assert good['programResponseObserved'] and good['audibleReference'] and good['presetStateChanged']
    assert good['programA']==0 and good['programB']==7 and good['baselineRepeats']==3
    assert good['minimumDifferentProgramDistance']>good['observationThreshold']
    assert all(abs(value-.108)<3e-7 for value in good['baselineRms']) and abs(good['changedRms']-.111)<3e-7
    negative=run('ignored-'+suffix,ignored,flags)
    assert any(negative['declaredProgramCounts']) and negative['audibleReference'] and not negative['programResponseObserved']
    assert negative['classification']=='responseNotObserved'
    missing=run('unsupported-'+suffix,unsupported,flags)
    assert not any(missing['declaredProgramCounts']) and missing['classification']=='notTestable' and not missing['programResponseObserved']
    same=run('same-program-'+suffix,positive,[*flags,'--channel','2','--a','3','--b','3'])
    assert same['audibleReference'] and not same['programResponseObserved'] and same['minimumDifferentProgramDistance']==0
    direct=run('direct-responding-'+suffix,positive,[*flags,'--direct','--channel','2'])
    assert direct['programResponseObserved'] and direct['pathMode']=='sdk-direct' and not direct['metadataChangeObserved']
    assert all(abs(value-.108)<3e-7 for value in direct['baselineRms']) and abs(direct['changedRms']-.111)<3e-7
    assert len(direct['programDispatchDelayMs'])==4 and all(value>=0 for value in direct['programDispatchDelayMs'])
    direct_negative=run('direct-ignored-'+suffix,ignored,[*flags,'--direct'])
    assert direct_negative['audibleReference'] and not direct_negative['programResponseObserved']
bad=run('invalid-argument',positive,['--channel','16'],1)
assert 'error' in bad
out=run('out-of-list',positive,['--channel','2','--b','8'],1)
assert 'outside declared' in out['error']
delay=run('misplaced-settling',positive,['--settle-ms','1'],1)
assert 'requires --direct' in delay['error']
print('PASS Program probe: private/direct native/isolated response, declared-but-ignored, unsupported, same-program controls and invalid requests; 15 reports')
