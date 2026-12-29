"""Sound and recovery tests. No project, application or external media is needed."""
from pathlib import Path
from types import SimpleNamespace
import runpy,sys,subprocess as sp,tempfile,time,shutil

def exercise(base,tools):
    module=runpy.run_path(str(tools/'blood-premiere'))
    ff=module['sound']['FFMPEG']
    signal=module['mix_has_signal']
    stereo=base/'sound.aac'
    empty=base/'silent.aac'
    # Only the right channel, close to the end. The peak must not be
    # inferred from the first few seconds or from an averaged downmix.
    for file,source in [(empty,'anullsrc=cl=stereo:r=48000'),(stereo,'aevalsrc=0|0.02*sin(440*2*PI*t)*gte(t\\,2.6):s=48000')]:
        sp.run([ff,'-hide_banner','-loglevel','error','-nostdin','-n','-f','lavfi','-i',source,
                '-t','3','-c:a','aac','-b:a','320k',file],check=True)
    assert not signal(empty,144000)
    assert signal(stereo,144000) and not signal(stereo,96000)
    truncated=base/'truncated.aac'
    truncated.write_bytes(stereo.read_bytes()[:400])
    link=base/'symlink.aac'
    link.symlink_to(stereo)
    for invalid in [truncated,link]:
        try:signal(invalid,144000)
        except (OSError,ValueError):pass
        else:raise AssertionError('Accepted an incomplete mix or symlink')
    project=base/'test.prproj';project.write_bytes(b'unchanged')
    stamp=module['snap'](project)
    calls=[]
    def setup(job,dst,args,src,selected,audio_only=False):
        assert audio_only and src==project and dst.name=='retry'
        calls.append('setup')
        return dict(sound=dst/'stereo.aac'),None
    def launch(job,cfg,script,timeout):
        assert timeout>0 and calls==['setup']
        calls.append('launch')
        shutil.copyfile(replacement,cfg['sound'])
        return dict(launchToCloseSeconds=3.0,adobeTreePeakBytes=200)
    verify=module['verified_mix']
    verify.__globals__.update(setup=setup,launch=launch)
    for label,source,replacement in [('good',stereo,empty),('recovered',empty,stereo),('silent',empty,empty),('changed',empty,stereo)]:
        calls.clear()
        stage=base/label;stage.mkdir()
        if label=='changed':project.write_bytes(b'project altered')
        meta=dict(adobeTreePeakBytes=100)
        try:file=verify(source,stage,SimpleNamespace(timeout=35),project,None,stamp,144000,meta,time.monotonic())
        except ValueError as e:
            assert (label=='silent' and 'silence twice' in str(e) and calls==['setup','launch']) or \
                   (label=='changed' and 'project changed' in str(e) and not calls),e
            continue
        assert label in ('good','recovered') and file.read_bytes()==stereo.read_bytes()
        if label=='good':assert not calls and meta['mixCheck']=='signal'
        else:assert meta['mixCheck']=='recovered' and meta['adobeTreePeakBytes']==200 and len(calls)==2
    print('Late sound, silence, incomplete tracks, one audio-only retry, repeated silence and project changes passed.')

if __name__=='__main__':
    tools=Path(sys.argv[1]).resolve() if len(sys.argv)>1 else Path(__file__).resolve().parents[1]/'bin'
    with tempfile.TemporaryDirectory() as folder:exercise(Path(folder),tools)
