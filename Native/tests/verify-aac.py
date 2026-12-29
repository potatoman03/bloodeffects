"""Optional end-to-end checks when both native modules and Media Encoder are available."""
from pathlib import Path
from fractions import Fraction
import sys,subprocess as sp,numpy as np,json
directory=Path(sys.argv[1])
def verify(name,n,fps):
    path=directory/(name+'.mp4')
    data=json.loads(sp.check_output(['ffprobe','-v','error','-show_streams','-of','json',path]))
    v,a=data['streams']
    assert int(v['nb_frames'])==n and Fraction(v['duration_ts'])*Fraction(v['time_base'])==Fraction(n,fps)
    assert a['codec_name']=='aac' and a['channels']==2 and a['sample_rate']=='48000' and a['start_pts']==0
    samples=round(48000*n/fps)
    assert abs(int(a['duration_ts'])-samples)<=1 and int(a['nb_frames'])==(samples+1023)//1024+1
    runs=sp.check_output(['ffmpeg','-v','error','-xerror','-nostdin','-i',path,'-vn','-f','f32le','-'])
    x=np.frombuffer(runs,'<f4').reshape(-1,2)
    assert len(x)>=samples-1 and len(x)<samples+1024
    for i in range(samples//48000):
        for channel in range(2):
            t=np.flatnonzero(np.abs(x[i*48000:(i+1)*48000,channel])>.025)
            assert len(t)>256
            center=1024+(0 if channel==0 else 24000)
            assert abs(t[0]-center)<200,(i,channel,t[0],center)
    print('Verified Adobe audio packet count, stereo timing and video duration',name,n)
if sys.argv[2]=='pr':
    verify('Pr Adobe AAC',60,Fraction(30))
elif sys.argv[2]=='ae':
    verify('AE Adobe AAC',60,Fraction(30))
    verify('AE Adobe Fractional',91,Fraction(30000,1001))
else:raise ValueError('Expected pr or ae')
