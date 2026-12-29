"""Verify every compressed picture and the timeline mix of a native 4K export or SDK replay."""
from pathlib import Path
from fractions import Fraction
import subprocess as sp, sys,json
import numpy as np

def inspect(path):
    d=json.loads(sp.check_output(['ffprobe','-v','error','-show_packets','-show_streams','-select_streams','v:0',
        '-show_data_hash','sha256','-show_entries',
        'stream=codec_name,profile,pix_fmt,width,height,bit_rate,color_range,color_transfer,color_space,color_primaries,extradata_hash,nb_frames,time_base:packet=pts,dts,duration,data_hash','-of','json',path]))
    v=d['streams'][0]
    assert v['width']==3840 and v['height']==2160 and v['codec_name']=='h264' and v['color_space']=='bt709'
    assert int(v['nb_frames'])==len(d['packets'])==18000
    unit=Fraction(v['time_base'])
    hashes=[]
    for i,x in enumerate(d['packets']):
        assert x['pts']==x['dts'] and x['pts']*unit==Fraction(i,30) and x['duration']*unit==Fraction(1,30),i
        hashes.append(x['data_hash'])
    return v,hashes
source,output=map(Path,sys.argv[1:3])
v,initial=inspect(source)
final,actual=inspect(output)
for k in ('codec_name','profile','width','height','pix_fmt','color_range','color_transfer','color_space','color_primaries','extradata_hash'):
    assert v[k]==final[k],k
order=[1,0,3,2,4]
for i,s in enumerate(order):
    assert actual[3600*i:3600*(i+1)]==initial[3600*s:3600*(s+1)],s
details=json.loads(sp.check_output(['ffprobe','-v','error','-show_streams','-select_streams','a','-of','json',output]))
mix=details['streams'][0]
assert len(details['streams'])==1 and int(mix['channels'])==2 and mix['codec_name']=='aac'
assert int(mix['sample_rate'])==48000 and abs(float(mix['duration'])-600)<1e-4
onset_error=[0,0]
with sp.Popen(['ffmpeg','-v','error','-nostdin','-xerror','-threads','1','-i',output,'-vn','-f','f32le','-'],stdout=sp.PIPE) as process:
    for i in range(600):
        data=np.frombuffer(process.stdout.read(48000*8),dtype='<f4').reshape(48000,2)
        for channel in (0,1):
            events=np.flatnonzero(abs(data[:,channel])>.018)
            start=channel*24000
            assert len(events)>2000 and len(events)<3000 and events[0]>=start-48 and events[-1]<start+3000,(i,channel,events[:3],events[-4:])
            onset_error[channel]=max(onset_error[channel],abs(int(events[0])-start))
    extra=len(process.stdout.read())//8
    assert not process.wait() and extra<1024 and max(onset_error)<=48
print(json.dumps(dict(scope='Compressed stream and decoded audio. See corresponding measurement for host and memory scope.',
    frames_per_second=30,seconds=600,prepared_source=True,verified_payloads=18000,verified_times=18000,
    shot_order=order,video=final,stereo_pulses=1200,max_onset_error_samples=onset_error,
    decoder_padding_samples=extra,file_bytes=output.stat().st_size),indent=2))
