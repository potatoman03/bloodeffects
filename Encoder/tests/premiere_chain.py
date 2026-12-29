"""Exercise both native video pipes with distinct H.264 inputs and B frames."""
from pathlib import Path
import math, os, struct, subprocess as sp, sys, tempfile
import numpy as np

worker=Path(sys.argv[1]).resolve() if len(sys.argv)>1 else Path(__file__).resolve().parents[1]/'bin/blood-encoder'
def ff(*args,data=None):
    return sp.check_output(['ffmpeg','-hide_banner','-nostdin','-v','error','-xerror',*args],input=data,timeout=60)
def make(dest,col,size='640x360'):
    ff('-f','lavfi','-i',f'testsrc2=s={size}:r=30:d=3,drawbox=0:0:iw:ih/2:{col}:fill',
       '-an','-c:v','libx264','-preset','fast','-threads','2','-g','30','-bf','3',
       '-color_primaries','bt709','-color_trc','bt709','-colorspace','bt709','-color_range','tv',dest)
def decode(stream):
    cmd=['-f','h264','-i','pipe:0'] if isinstance(stream,bytes) else ['-i',stream]
    return np.frombuffer(ff('-threads','2',*cmd,'-an','-pix_fmt','yuv420p','-f','rawvideo','-',
                              data=stream if isinstance(stream,bytes) else None),dtype=np.uint8).reshape(-1,345600)
def unpack(stream,tag,n):
    magic,w,h,rate,scale,count,target,extra=struct.unpack_from('>4s7I',stream)
    assert (magic,w,h,rate,scale,count,target)==(tag,640,360,30,1,n,4)
    desc=stream[32:32+extra];i=32+extra
    assert desc[0]==1 and desc[4]&3==3 and desc[5]&31==1
    start=b'\0\0\0\1'
    bytestream=bytearray()
    k=6
    for nal in (7,8):
        if nal==8:
            assert desc[k]==1
            k+=1
        size=int.from_bytes(desc[k:k+2],'big');k+=2
        assert size and desc[k]&31==nal
        bytestream.extend(start+desc[k:k+size]);k+=size
    assert k==len(desc)
    order=[]
    for index in range(n):
        pts,key,size=struct.unpack_from('>3I',stream,i);i+=12
        assert key in (0,1) and size>4 and pts<n
        if tag==b'BAV1':assert pts==index
        order.append(pts)
        end=i+size
        while i<end:
            length=int.from_bytes(stream[i:i+4],'big');i+=4
            assert length>0 and i+length<=end
            bytestream.extend(start+stream[i:i+length]);i+=length
        assert i==end
    assert sorted(order)==list(range(n))
    assert stream[i:]==struct.pack('>3I',n,2,0)
    return bytes(bytestream)
def run(profile,groups,ok):
    job=sp.run([worker,'--premiere-chain',profile,'-','4',*groups],stdin=sp.DEVNULL,stdout=sp.PIPE,stderr=sp.PIPE,timeout=90)
    assert (job.returncode==0)==ok,job.stderr[-500:]
    if not ok:assert not job.stdout
    return job.stdout
with tempfile.TemporaryDirectory() as td:
    a,b,c=[Path(td)/name for name in ('clip A.mp4','映像, B.mp4','small.mp4')]
    make(a,'black');make(b,'white');make(c,'white','320x240')
    x,y=decode(a),decode(b)
    expected=np.concatenate([x[5:35],x[39:64],y[64:88],x[85:87],y[13:52]])
    for profile,tag in [('h264+pr320',b'BAV2'),('h264+parallel192',b'BAV1')]:
        # The second file starts at the previous file's end time. It still
        # requires a new seek and must never coalesce with the first file.
        buf=run(profile,[a,'5:35,39:64',b,'64:88',a,'85:87',b,'13:52'],True)
        frames=decode(unpack(buf,tag,len(expected)))
        assert len(frames)==len(expected)
        worst=max(float(np.mean((p.astype(np.float32)-q)**2)) for p,q in zip(expected,frames))
        assert worst<128,(tag,worst)
        for other,span in [(b,'0:91'),(b,'3:4:mirror'),(c,'0:8'),(b,'5:2'),(b,'-1:30')]:
            run(profile,[a,'20:30',other,span],False)
        print(tag.decode(),len(frames),'pictures in order, worst PSNR %.2f dB'%(10*math.log10(65025/max(worst,1e-9))))
    for profile in ['smart','h264','cut','hevc','h264+cpu192']:
        run(profile,[a,'0:5',b,'3:8'],False)
