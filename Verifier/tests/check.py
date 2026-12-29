"""Adversarial, synthetic comparison fixtures. Uses no user media."""
from pathlib import Path
from tempfile import TemporaryDirectory
import hashlib, json, math, re, subprocess as sp, sys
import numpy as np

root=Path(__file__).resolve().parents[1]
exe=Path(sys.argv[1]).resolve() if len(sys.argv)>1 else root/'build/blood-compare'
assert __debug__ and exe.is_file()
ff=['ffmpeg','-nostdin','-loglevel','error','-xerror','-n','-threads','2','-filter_threads','1']
def run(*argv,expected=0,data=None):
    p=sp.run(argv,input=data,stdout=sp.PIPE,stderr=sp.PIPE,timeout=30)
    assert p.returncode==expected,(p.returncode,argv,p.stdout[:160],p.stderr[-560:])
    return p.stdout

def report(a,b,exact,strict=True):
    raw=run(exe,*(['--exact'] if strict else []),a,b,expected=3 if strict and not exact else 0)
    q=json.loads(raw)
    assert q['schema']==1 and q['exact'] is exact
    return q
def incompatible(a,b):
    assert not run(exe,a,b,expected=1)

# Even, with tails in all three NEON rows.
w,h,n=162,98,30
plane=w*h
size=plane*3//2
tags=['-color_range','tv','-colorspace','bt709','-color_primaries','bt709','-color_trc','bt709']
def movie(name,raw,rate='30',dimensions=None):
    f=folder/(name+'.mp4')
    run(*ff,'-f','rawvideo','-s',dimensions or f'{w}x{h}','-r',rate,'-pix_fmt','yuv420p',*tags,
        '-i','pipe:0','-c:v','libx264','-preset','ultrafast','-qp','0','-threads','2',
        *tags,'-movie_timescale','240000',f,data=raw.tobytes())
    return f
def sound(name,wave,channels=2,rate=48000):
    f=folder/(name+'.mp4')
    run(*ff,'-i',a,'-f','f32le','-ar',str(rate),'-ac',str(channels),'-i','pipe:0',
        '-map','0:v','-map','1:a','-c:v','copy','-c:a','aac','-b:a','256k',
        '-movie_timescale',str(rate),f,data=np.ascontiguousarray(wave).astype('<f4').tobytes())
    return f
def remux(name,src,*args):
    f=folder/(name+'.mp4')
    run(*ff,'-i',src,'-c','copy',*args,f)
    return f

with TemporaryDirectory(prefix="Blood verify 空 ' ") as d:
    folder=Path(d)
    rng=np.random.default_rng(7861)
    pixels=rng.integers(16,236,(n,size),np.uint8)
    a=movie("Reference",pixels)
    original=hashlib.sha256(a.read_bytes()).digest()
    b=remux("Metadata only",a,'-metadata','title=Rewrapped video','-movflags','+faststart')
    assert original!=hashlib.sha256(b.read_bytes()).digest()
    same=report(a,b,True)
    v=same['video']
    assert v['meanSSIM']==1 and v['minimumSSIM']==1 and v['exactFrames']==n and v['psnrDB'] is None
    assert v['matchingTags'] and v['firstChange']==v['lastChange']==v['largestErrorFrame']==v['peakFrame']==-1
    assert v['squaredError']==v['worstFrameSquaredError']==0
    assert same['audio']['status']=='silent'
    q=pixels.copy()
    q[8,-1]+=1
    tiny=movie("One difference",q)
    r=report(a,tiny,False)['video']
    assert r['exactFrames']==n-1 and r['firstChange']==r['lastChange']==r['peakFrame']==r['largestErrorFrame']==8
    assert [p['changed'] for p in r['planes']]==[0,0,1] and r['squaredError']==1
    assert abs(r['psnrDB']-10*math.log10(65025*n*size))<1e-7
    assert report(a,tiny,False,False)['video']==r
    q[5,plane-1]-=3
    q[17,plane+55:plane+116]+=4
    q[23,0:8]+=2
    q[23,plane+plane//4-1]-=9
    q[23,plane+plane//4:]+=1
    variant=movie("Many differences",q)
    v=report(a,variant,False)['video']
    assert v['exactFrames']==26 and v['firstChange']==5 and v['lastChange']==23
    assert v['peakFrame']==23 and v['largestErrorFrame']==23
    delta=np.abs(q.astype(np.int32)-pixels)
    assert v['squaredError']==(delta**2).sum() and v['worstFrameSquaredError']==(delta**2).sum(axis=1).max()
    for fields,part in zip(v['planes'],np.split(delta,[plane,plane+plane//4],1)):
        assert fields['changed']==np.count_nonzero(part) and fields['squaredError']==(part**2).sum()
        assert fields['maxDifference']==int(part.max())
    independent=run(*ff,'-i',a,'-i',variant,'-lavfi','ssim=stats_file=-','-f','null','-').decode()
    scores=[float(x) for x in re.findall(r'All:([0-9.\-]+)',independent)]
    assert len(scores)==n and abs(np.mean(scores)-v['meanSSIM'])<1e-10 and min(scores)==v['minimumSSIM']
    assert abs(v['psnrDB']-10*math.log10(65025/np.mean(delta**2)))<1e-7
    print('Every changed sample, PSNR, SSIM, extrema and strict status verified.')
    conflict=remux("Mixed color tags",a,'-bsf:v','h264_metadata=matrix_coefficients=6','-colorspace','bt709')
    incompatible(a,conflict)
    for label,filtering in [('Matrix','matrix_coefficients=6'),('Position','chroma_sample_loc_type=1')]:
        altered=remux(label,a,'-bsf:v','h264_metadata='+filtering,*(['-colorspace','smpte170m'] if label=='Matrix' else []))
        v=report(a,altered,False)['video']
        assert v['exactFrames']==n and not v['matchingTags'],v
    incompatible(a,movie("Rate",pixels,rate='30000/1001'))
    incompatible(a,movie("Length",pixels[:-1]))
    incompatible(a,movie("Geometry",pixels,dimensions=f'{h}x{w}'))
    incompatible(a,remux("Non square",a,'-aspect','4:3','-bsf:v','h264_metadata=sample_aspect_ratio=3/2'))
    rotated=folder/'Rotation.mp4'
    run(*ff,'-display_rotation:v:0','90','-i',a,'-c','copy',rotated)
    assert b'rotation' in run('ffprobe','-v','error','-show_streams',rotated)
    incompatible(a,rotated)
    incompatible(a,remux("Shifted video",a,'-output_ts_offset','0.1'))
    broken=folder/'Broken.mp4'
    broken.write_bytes(b.read_bytes()[:b.stat().st_size//2])
    incompatible(a,broken)
    incompatible(a,folder/'Missing.mp4')
    print('Color matrix, chroma position, frame timing, aspect, rotation and corruption checks verified.')
    # Aperiodic independently seeded pulses, no music. Use both delay signs
    # and verify that the shifted waveform never changes the strict verdict.
    wave=rng.normal(0,.05,(48000,2)).astype(np.float32)
    wave[::3]*=.2
    wave[:3400]=0
    wave[-4600:]=0
    ref=sound("AAC",wave)
    duplicate=remux("AAC copy",ref,'-movflags','+faststart')
    r=report(ref,duplicate,True)['audio']
    assert r['lengths']==[48000,48000] and r['channels']==2 and r['status']=='identical'
    assert r['changedSamples']==0 and r['correlation']==[1,1] and r['rmsDifference']==[0,0]
    assert r['offsetSamples']==r['presentationOffsetSamples']==0
    lagged=sound("Delayed AAC",np.roll(wave,1024,axis=0))
    for x,y,offset in [(ref,lagged,1024),(lagged,ref,-1024)]:
        r=report(x,y,False)['audio']
        assert r['offsetSamples']==r['presentationOffsetSamples']==offset,r
        assert r['status']=='different' and r['alignedComparedPerChannel']==48000-1024
        assert min(r['alignedCorrelation'])>.88 and max(r['correlation'])<.1
    swapped=sound("Swapped",wave[:,::-1])
    assert max(report(ref,swapped,False)['audio']['correlation'])<.1
    silent=sound("Silence",wave*0)
    assert report(silent,silent,True)['audio']['changedSamples']==0
    assert report(ref,silent,False)['audio']['offsetSamples'] is None
    assert report(ref,a,False)['audio']['status']=='missingTrack'
    assert report(ref,sound("Short",wave[:40000]),False)['audio']['status']=='timing'
    mono=sound("Mono",wave[:,0],channels=1)
    assert report(ref,mono,False)['audio']['status']=='unsupported'
    assert report(mono,mono,True)['audio']['channels']==1
    doubles=remux("Two audio tracks",ref,'-map','0:v','-map','0:a','-map','0:a')
    assert report(ref,doubles,False)['audio']['status']=='unsupported'
    assert not run(exe,expected=2)
    assert original==hashlib.sha256(a.read_bytes()).digest()
    print('AAC waveform, stereo order, ±1024 lag, mono, silence, absent, shortened and multiple tracks verified.')
