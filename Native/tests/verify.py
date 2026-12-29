"""Decode the native writer probes. Check order, vertical orientation, colors, speed and stereo."""
from pathlib import Path
from fractions import Fraction
import json,subprocess,sys
import numpy as np
root=Path(sys.argv[1])
def check(name,w,h,n,fps,hz,c,rep,audio_frames=None):
    f=root/(name+'.mp4')
    meta=json.loads(subprocess.check_output(['ffprobe','-v','error','-show_streams','-of','json',str(f)]))['streams']
    v=meta[0]
    assert len(meta)==1+bool(c) and v['codec_name']=='h264' and v['width']==w and v['height']==h and int(v['nb_frames'])==n,meta
    assert v['profile']=='Main' and v['color_range']=='tv' and all(v[a]=='bt709' for a in ['color_primaries','color_space','color_transfer']),v
    assert Fraction(v['r_frame_rate'])==fps and abs(float(v['duration'])-n/float(fps))<1e-5,v
    cmd=['ffmpeg','-nostdin','-v','error','-xerror','-threads','2','-filter_threads','2','-i',str(f)]
    p=subprocess.Popen(cmd+['-vf','scale=320:180:flags=neighbor','-an','-pix_fmt','rgb24','-f','rawvideo','-'],stdout=subprocess.PIPE)
    try:
        for i in range(n):
            frame=np.frombuffer(p.stdout.read(320*180*3),dtype=np.uint8).reshape(180,320,3).astype(int)
            reference=[[245,28,15],[245,224,15],[15,28,245],[15,224,245]]
            colors=frame[[30,30,150,150],[55,270,55,270]]
            assert abs(colors-reference).max()<12,(name,colors)
            number=sum(int(frame[90,16+32*k,0]>125)<<k for k in range(10))
            assert number==i-i%rep,(name,number,i)
        assert not p.stdout.read(1) and not p.wait()
    finally:
        if p.poll() is None:p.kill(); p.wait()
    stats=dict(file=name,frames=n,decoded_markers=n,frame_rate=str(fps),duration=float(v['duration']),channels=c)
    if c:
        a=meta[1]
        assert a['codec_name']=='aac' and int(a['sample_rate'])==hz and int(a['channels'])==c,a
        raw=subprocess.check_output(cmd+['-vn','-f','f32le','-'])
        data=np.frombuffer(raw,dtype='<f4').reshape(-1,c)
        count=n if audio_frames is None else audio_frames
        expected=round(count/float(fps)*hz)
        assert abs(float(a['duration'])-count/float(fps))<0.001 and abs(len(data)-expected)<1024,(a,len(data),expected)
        stats.update(decoded_pcm_samples=len(data),duration_samples=int(a['duration_ts']),target_samples=expected)
        for sec in range(expected//hz):
            for ch in range(c):
                block=data[sec*hz:sec*hz+hz,ch]
                active=np.abs(block)>.025
                # Allow AAC pre-echo from the next second's pulse, but check
                # the entire interior and both edges of each 50 ms event.
                peak=np.flatnonzero(active[:hz-100])
                assert np.sum(active)<hz*0.055 and np.sum(active)>hz*0.045,(name,ch,sec,np.sum(active))
                assert len(peak)>50 and abs(peak[0]-ch*hz//2)<hz//100 and abs(peak[-1]-ch*hz//2-hz//20)<hz//100,(name,ch,sec,peak[:4],peak[-4:])
    return stats
def main():
    output=[]
    for case in [('AE',640,360,60,30,48000,2,1),('Pr',640,360,60,30,48000,2,1),('Frac',640,360,91,Fraction(30000,1001),44100,1,2),('Rate',640,360,48,24,48000,2,1),('NoSound',640,360,10,25,0,0,1),('UHD',3840,2160,90,30,48000,2,1)]:
        output.append(check(*case))
    assert (root/'Collision.mp4').read_bytes()==b'New destination'
    assert not list(root.glob('.blood-export.*'))
    print(json.dumps(dict(tests=output,no_incomplete_output=True,concurrent_destination_preserved=True),indent=2))
if __name__=='__main__':main()
