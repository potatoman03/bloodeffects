#!/usr/bin/env python3
"""Audio edit, real MP4 clock, cancellation and failure tests.

The default is offline. It supplies a local AAC encoder as a test double,
never opens Adobe and checks the actual Blood worker and its signed tools.
Use --live only when you choose to test Media Encoder 2027 separately.
"""
from fractions import Fraction
from importlib.machinery import SourceFileLoader
from importlib.util import module_from_spec,spec_from_loader
from pathlib import Path
from tempfile import TemporaryDirectory
import argparse,json,os,subprocess as sp,wave,sys,signal

parser=argparse.ArgumentParser(description=__doc__)
parser.add_argument("tools",nargs="?",type=Path,default=Path(__file__).resolve().parents[1]/'bin')
parser.add_argument('--live',action='store_true')
opts=parser.parse_args()
sys.dont_write_bytecode=True
tools=opts.tools.resolve()
loader=SourceFileLoader('companion',str(tools/'blood-sound'))
comp=module_from_spec(spec_from_loader(loader.name,loader))
loader.exec_module(comp)
assert __debug__ and comp.ENGINE.exists() and comp.ENGINE.parent==tools

def run(*args,data=None):
    p=sp.run(args,input=data,capture_output=True,timeout=120)
    assert p.returncode==0,(p.args,p.returncode,p.stderr[-450:])
    return p.stdout
ff=('ffmpeg','-v','error','-xerror','-nostdin','-n','-filter_threads','1','-threads','2')
def nearest(hz,n):
    t=n*48000/Fraction(hz)
    return (t.numerator*2+t.denominator)//(2*t.denominator)
def source(p,hz,n,audio=True):
    # A counter with distinct channels makes a wrong sample interval visible.
    snd=['-f','lavfi','-i','aevalsrc=0.25*sin(0.01*n)|0.15*cos(0.0131*n):s=48000',
         '-af','atrim=end_sample='+str(nearest(hz,n)),'-c:a','pcm_s32le'] if audio else ['-an']
    run(*ff,'-f','lavfi','-i',f'testsrc2=size=640x360:rate={hz},trim=end_frame={n}',*snd,
        '-c:v','libx264','-threads','2','-preset','veryfast','-g','12','-bf','2','-pix_fmt','yuv420p',
        '-color_range','tv','-colorspace','bt709','-color_primaries','bt709','-color_trc','bt709',
        '-movie_timescale','240000',p)
def pcm(p):
    return run(*ff,'-i',p,'-map','0:a:0','-c:a','pcm_s32le','-f','s32le','-')
def reject(fn,*args):
    try:fn(*args)
    except (ValueError,FileExistsError,sp.CalledProcessError):return
    raise AssertionError((fn,args))
def offline(job,path,rate,seconds):
    job.mkdir(mode=0o700)
    if not rate:
        data=pcm(path)
        dst=job/'audio.wav'
        with wave.open(str(dst),'wb') as wr:
            wr.setnchannels(2);wr.setsampwidth(4);wr.setframerate(48000)
            wr.writeframes(data)
        return dst
    assert rate in (192,320)
    with wave.open(str(path),'rb') as rd:
        joined=rd.readframes(rd.getnframes())
        assert joined==expected,(len(joined),len(expected))
    dst=job/'track.aac'
    run(*ff,'-i',path,'-c:a','aac','-b:a',str(rate)+'k','-f','adts',dst)
    backup[:]=dst.read_bytes()
    return dst

def validate(path,hz,n,audio=True):
    streams=json.loads(run('ffprobe','-v','error','-show_streams','-of','json',path))['streams']
    v=streams[0]
    assert v['codec_name']=='h264' and v['profile']=='Main' and int(v['start_pts'])==0
    assert int(v['nb_frames'])==n and int(v['duration_ts'])*Fraction(v['time_base'])==n/Fraction(hz)
    assert len(streams)==1+int(audio)
    if audio:
        s=streams[1];samples=nearest(hz,n)
        assert s['codec_name']=='aac' and s['channels']==2 and s['time_base']=='1/48000'
        assert int(s['start_pts'])==0 and int(s['nb_frames'])==(samples+1023)//1024+1
        assert abs(int(s['duration_ts'])-samples)<=1,(hz,n,s['duration_ts'],samples)
    run(*ff,'-i',path,'-f','null','-')
    x=json.loads(run(tools/'blood-compare','--exact',path,path))
    assert x['exact'] and x['video']['exactFrames']==n
    if audio:assert x['audio']['changedSamples']==0
def failures(tmp,inp,out,hz):
    good=['h264',str(inp),str(out),'5','3:12,20:28','ae-ame']
    for idx,value in [(0,'cut'),(2,str(inp)),(3,'0'),(3,'501'),(4,'9:1'),(4,'0:9999'),(4,'7:end'),(4,'0:1,'),(5,'other')]:
        cmd=good.copy();cmd[idx]=value
        reject(comp.plan,cmd)
    dangling=tmp/'link.mp4'
    dangling.symlink_to(tmp/'no-target')
    reject(comp.plan,good[:2]+[str(dangling)]+good[3:])
    assert not dangling.exists()
    destination=tmp/'keep.mp4'
    destination.write_bytes(b'keep')
    reject(comp.plan,good[:2]+[str(destination)]+good[3:])
    copy=tmp/'spare.mp4';copy.write_bytes(b'new')
    reject(comp.publish,copy,destination)
    assert destination.read_bytes()==b'keep' and copy.read_bytes()==b'new'
    reject(comp.set_presentation,copy,1)
    orig=comp.running
    comp.running=lambda:[(123,'occupied')]
    reject(comp.execute,good)
    comp.running=orig
    for contents in [b'',b'garbage!'*16,backup[:-3],backup+backup[:32]]:
        p=tmp/'bad.aac'
        p.write_bytes(contents)
        with p.open('rb') as handle:
            failed=sp.run([comp.ENGINE,*good[:-1],'ae-sound-fd'],stdin=handle,capture_output=True,timeout=40)
        assert failed.returncode>0 and not out.exists(),failed
        assert not list(tmp.glob('*.partial.*'))
    assert not list(tmp.glob('.blood-sound-*'))
    print('Rejected existing and linked paths, bad ranges, busy session and damaged AAC.',flush=True)
with TemporaryDirectory(prefix='Sound checks ') as folder:
    tmp=Path(folder)
    assert not opts.live or not comp.running()
    if not opts.live:
        comp.adobe=offline
        comp.running=lambda:[]
        comp.PROGRAM=comp.ENGINE
    backup=bytearray()
    for hz in (['24000/1001','30000/1001','30'] if opts.live else ['30','24000/1001','25','30000/1001','60000/1001','60']):
        base=tmp/hz.replace('/','_');base.mkdir()
        clip=base/"picture ' &, 音.mov";source(clip,hz,120)
        data=pcm(clip)
        assert len(data)==8*nearest(hz,120)
        out=base/'result.mp4'
        spec='3:12,20:28'
        expected=b''.join(data[8*nearest(hz,start):8*(nearest(hz,start)+nearest(hz,b+n)-nearest(hz,b))]
                          for start,b,n in [(3,0,9),(20,9,8)])
        cmd=['h264',str(clip),str(out),'5',spec,'ae-ame']
        comp.execute(cmd);validate(out,hz,17)
        out.unlink()
        if hz=='30' and not opts.live:failures(base,clip,out,hz)
        if hz in ('30','30000/1001'):
            second=base/'source2.mov';source(second,hz,96)
            expected=b''.join(data[8*nearest(hz,a):8*(nearest(hz,a)+nearest(hz,b+n)-nearest(hz,b))]
                              for a,b,n in [(4,0,13),(15,13,23),(2,36,11)])
            comp.execute(['assemble','h264+pr-ame',str(out),'5',str(clip),'4:17',str(second),'15:38',str(clip),'2:13'])
            validate(out,hz,47);out.unlink()
        if hz=='30':
            silent=base/'no audio.mov';source(silent,hz,24,False)
            hold=comp.adobe
            def forbidden(*a):raise AssertionError("No Media Encoder for a silent timeline")
            comp.adobe=forbidden
            comp.execute(['h264',str(silent),str(out),'5','all','pr-ame'])
            comp.adobe=hold
            validate(out,hz,24,False)
        assert not list(base.glob('.blood-sound-*'))
        print('Presentation, AAC and edit checks passed at',hz,flush=True)
print('Media Encoder integration passed.' if opts.live else 'Offline audio checks passed.')
