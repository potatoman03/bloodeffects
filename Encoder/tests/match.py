#!/usr/bin/env python3
"""Presentation grid, short tails, reordered cuts, native differences and unsafe inputs."""
from fractions import Fraction
from pathlib import Path
import os,sys,json,tempfile,subprocess as sp
import numpy as np
base=Path(__file__).resolve().parents[1]
worker=Path(sys.argv[1]).resolve() if len(sys.argv)>1 else base/'bin/blood-encoder'
checker=Path(sys.argv[2]).resolve() if len(sys.argv)>2 else base.parent/'Verifier/build/blood-compare'
assert __debug__ and worker.exists() and checker.exists()
def run(*cmd,expect=0,feed=None):
    r=sp.run(cmd,input=feed,env=dict(os.environ,BLOOD_UNCACHED_IO='1'),capture_output=True,timeout=90)
    if r.returncode!=expect:raise AssertionError((cmd,r.returncode,r.stdout[:180],r.stderr[-620:]))
    return r.stdout
def generate(file,rate,tag='bt709',start=0,width=640):
    rows=356
    raw=[]
    for j in range(48):
        q=np.full((rows,width),44,dtype=np.uint8)
        for k in range(7):q[61:295,k*88:k*88+80]=205 if (j+start)&(1<<k) else 42
        u=np.full((rows//2,width//2),132+j%4,dtype=np.uint8)
        v=np.full_like(u,117+j%3)
        raw.extend([q.tobytes(),u.tobytes(),v.tobytes()])
    tags=['-color_range','tv','-colorspace',tag,'-color_primaries','bt709','-color_trc','bt709']
    run('ffmpeg','-nostdin','-v','error','-n','-f','rawvideo','-s',f'{width}x{rows}','-pix_fmt','yuv420p',
        '-framerate',rate,*tags,'-i','pipe:0','-c:v','libx264','-preset','veryfast','-threads','2',
        '-x264-params','bframes=3:b-adapt=0:keyint=12:scenecut=0','-qp','11',*tags,file,feed=b''.join(raw))
def validate(file,rate,order,width=640):
    details=json.loads(run('ffprobe','-v','error','-select_streams','v:0','-show_packets',
        '-show_entries','stream=width,height,codec_name,profile,color_range,color_space,color_primaries,color_transfer,nb_frames,time_base,start_pts,duration_ts:packet=pts,dts,duration','-of','json',file))
    s,=details['streams'];k=details['packets'];tick=Fraction(s['time_base']);n=len(order)
    assert int(s['nb_frames'])==len(k)==n and s['width']==width and s['height']==356
    assert (s['codec_name'],s['profile'],s['color_range'],s['color_space'],s['color_primaries'],s['color_transfer'])==('h264','Main','tv','bt709','bt709','bt709')
    dt=1/Fraction(rate)
    assert s['start_pts']==0 and s['duration_ts']*tick==n*dt,(rate,n,s)
    assert sorted(p['pts']*tick for p in k)==[dt*i for i in range(n)],(rate,n,k)
    assert all(p['dts']<=p['pts'] and (p['dts']-k[0]['dts'])*tick==dt*i for i,p in enumerate(k))
    for dec in [['-threads','2'],['-hwaccel','videotoolbox']]:
        raw=run('ffmpeg','-v','error','-nostdin','-xerror',*dec,'-i',file,'-fps_mode','passthrough','-pix_fmt','yuv420p','-f','rawvideo','-')
        pic=np.frombuffer(raw,np.uint8).reshape(n,-1)[:,:width*356].reshape(n,356,width)
        y=pic[:,150:206,30:610:88].mean(axis=1)
        got=((y>120)@(1<<np.arange(7))).tolist()
        assert got==order,(rate,file,dec,order,got)
    exact=json.loads(run(checker,'--exact',file,file))
    assert exact['exact'] and exact['video']['exactFrames']==n and exact['audio']['status']=='silent'
def test(d):
    for rate in ['24000/1001','24','25','30000/1001','30','50','60000/1001','60']:
        f=d/'clip.mp4';generate(f,rate)
        for tag in ['ae192','pr320']:
            g=d/(tag+'.mp4')
            for n in ([1,2,3,4,5,7,12,13,19] if rate in ['30000/1001','30'] else [9]):
                run(worker,'h264',f,g,'8',f'11:{11+n}',tag)
                validate(g,rate,list(range(11,11+n)));g.unlink()
            run(worker,'h264',f,g,'8','17:36,5:16,37:48,0:3',tag)
            validate(g,rate,[*range(17,36),*range(5,16),*range(37,48),0,1,2])
            run(worker,'h264',f,g,'8','all',tag,expect=1)
            g.unlink()
        print(rate,'verified both output clocks and every frame ID.',flush=True)
        f.unlink()
    a=d/'a.mp4';b=d/'b.mp4';g=d/'assembly.mp4'
    generate(a,'30',width=638);generate(b,'30',start=64,width=638)
    for tag in ['ae192','pr320']:
        run(worker,'assemble','h264+'+tag,g,'7',a,'8:20',b,'21:32',a,'40:48')
        validate(g,'30',[*range(8,20),*range(85,96),*range(40,48)],width=638)
        g.unlink()
    c=d/'other-matrix.mp4';generate(c,'30','smpte170m')
    for tag in ['ae192','pr320']:
        for mode,src in [('hevc',a),('h264',c)]:
            r=sp.run([worker,mode,src,g,'7','all',tag],capture_output=True,timeout=30)
            assert r.returncode>0 and not g.exists()
    print('Matched profiles reject wrong matrices and incompatible modes. Multi-source timing passed.')
if __name__=='__main__':
    with tempfile.TemporaryDirectory(prefix='match-') as td:test(Path(td))
