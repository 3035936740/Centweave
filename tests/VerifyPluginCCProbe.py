# Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
import json,pathlib,subprocess,sys
probe,host,voice,constant,unsupported,out=sys.argv[1:]
out=pathlib.Path(out);out.mkdir(parents=True,exist_ok=True)
def run(name,plugin,isolated,extra=(),code=0):
 p=out/(name+'.json');args=[probe,host,plugin,str(p),*extra]+(['--isolated'] if isolated else [])
 p.unlink(missing_ok=True)
 result=subprocess.run(args,stdout=subprocess.PIPE,stderr=subprocess.STDOUT,timeout=45)
 (out/(name+'.log')).write_bytes(result.stdout)
 assert result.returncode==code,(name,result.returncode,result.stdout[-1000:])
 data=json.loads(p.read_text(encoding='utf-8'));assert data['ok']==(code==0),name
 return data
for isolated in [False,True]:
 suffix='isolated' if isolated else 'native'
 positive=run('responding-'+suffix,voice,isolated,['--channel','2'])
 assert positive['volumeResponseObserved'] and positive['audibleReference']
 assert positive['volumeChannel']==2 and positive['controllerLeadFrames']==256
 assert positive['invalidMessagesRejected'] and positive['restoredCapabilitiesMatch']
 assert len(positive['declaredControllers'])==16 and positive['volumeScenes'][0]['rms']>1e-8 and positive['volumeScenes'][1]['rms']==0
 negative=run('unchanged-'+suffix,constant,isolated,['--channel','0'])
 assert negative['declaredControllerCount']>0 and not negative['volumeResponseObserved']
 assert all(s['accepted'] for s in negative['volumeScenes'])
 assert negative['audibleReference'] and abs(negative['volumeScenes'][0]['rms']-negative['volumeScenes'][1]['rms'])<1e-12
 no_cc=run('unsupported-'+suffix,unsupported,isolated)
 assert no_cc['volumeChannel'] is None and not no_cc['volumeResponseObserved']
 assert 'volumeResponseNotTestedReason' in no_cc
 assert no_cc['unmappedMessageRejected']
 prepared_volume=run('prepared-volume-'+suffix,voice,isolated,['--channel','2','--prepared'])
 assert prepared_volume['prepared'] and prepared_volume['volumeResponseObserved']
 assert all(x['preparedControlFrames']==1 for x in prepared_volume['volumeScenes'])
 for prepared in [False,True]:
  mode='prepared-' if prepared else 'direct-'
  flags=['--channel','2','--sustain','--initial-cc','7','127']+(['--prepared'] if prepared else [])
  pedal=run(mode+'sustain-'+suffix,voice,isolated,flags)
  assert pedal['controller']==64 and pedal['sustainResponseObserved'] and not pedal['volumeResponseObserved']
  assert pedal['sustainScenes'][0]['rms']==0 and pedal['sustainScenes'][1]['rms']>1e-8 and pedal['sustainScenes'][1]['releasedRms']==0
  assert all(x['attackRms']>1e-8 for x in pedal['sustainScenes'])
  assert pedal['initialControllers']==[[7,127]]
  ignored=run(mode+'ignored-sustain-'+suffix,constant,isolated,flags)
  assert ignored['audibleReference'] and not ignored['sustainResponseObserved']
 timeline_flags=['--timeline','--channel','2','--initial-cc','7','127']
 timeline=run('timeline-'+suffix,voice,isolated,timeline_flags)
 assert timeline['controller']==64 and timeline['blockFrames']==[1,73,256,97]
 assert timeline['timeline']['sustainResponseObserved']
 assert len(timeline['timeline']['loopHeldRms'])==3
 assert all(x>1e-8 for x in timeline['timeline']['loopHeldRms'])
 assert timeline['timeline']['exportHeldRms']>1e-8 and timeline['timeline']['reopenedHeldRms']>1e-8
 ignored_timeline=run('ignored-timeline-'+suffix,constant,isolated,timeline_flags,1)
 assert 'error' in ignored_timeline
 volume=run('volume-timeline-'+suffix,voice,isolated,['--timeline-volume','--channel','2'])
 assert volume['controller']==7 and volume['timeline']['volumeResponseObserved']
 assert len(volume['timeline']['loop'])==3
 ignored_volume=run('ignored-volume-timeline-'+suffix,constant,isolated,['--timeline-volume','--channel','2'],1)
 assert 'error' in ignored_volume
 sound_off=run('sound-off-project-'+suffix,voice,isolated,['--timeline-sound-off'])
 assert sound_off['controller']==120 and sound_off['timeline']['soundOffResponseObserved'] and len(sound_off['timeline']['loop'])==3
 ignored_sound_off=run('ignored-sound-off-project-'+suffix,constant,isolated,['--timeline-sound-off'],1)
 assert 'lost channel isolation or retrigger' in ignored_sound_off['error']
 for name,module,expected in [('responding',voice,True),('ignored',constant,False)]:
  compared=run('compare-volume-'+name+'-'+suffix,module,isolated,['--compare-volume-receiver','--channel','2'])
  assert compared['diagnosticOnly'] and compared['timeline']['diagnosticOnly']
  assert compared['timeline']['directReceiver']['strictResponseObserved']==expected
  assert compared['timeline']['projectEngine']['strictResponseObserved']==expected
 short_lead=run('short-lead-'+suffix,voice,isolated,['--channel','2','--lead-frames','1'])
 assert short_lead['controllerLeadFrames']==1 and short_lead['volumeResponseObserved']
for name,extra in [('invalid-key',['--key','128']),('invalid-channel',['--channel','16']),('trailing-key',['--key','69oops']),('trailing-channel',['--channel','2x']),('negative-key',['--key','-1']),('unknown-option',['--unknown'])]:
 data=run(name,voice,False,extra,1);assert 'error' in data
print('PASS CC probe evidence: responding, accepted-but-unchanged and unsupported stay distinct in native/isolated paths; source channel, state capabilities, invalid input and controller-before-note verified.')
print('PASS prepared/sustain evidence: production retained receiver, audible attacks, Note Off with and without pedal, later release and negative control in both hosting modes.')
print('PASS project timeline: real engine seek/loop/save/reopen/WAV hold and release, responding and ignored-pedal calibration in both hosting modes.')
print('PASS volume project: audible reference, paired stable mute/unmute, seek/loop/reopen/export and ignored-controller rejection in both modes; one-sample receiver lead is independently tested.')
print('PASS raw/project comparison: independently authored same CC7/note sequence; responding/ignored controls keep execution and audible compatibility results distinct.')
print('PASS sound-off project: independent source reference, two kills and retrigger, seek/three loops/save/reopen/WAV; ignored SDK control fails the audio gate in both modes.')
