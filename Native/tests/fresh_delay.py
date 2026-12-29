"""Exercise normal B-frame delay, non-IDR starts, a real leading trim and strict packet reuse."""
from pathlib import Path
import json,sys,subprocess as sp,numpy as np,os
root=Path(sys.argv[1]).resolve()
native=Path(__file__).resolve().parents[1]
program=native/'build/pr-host'
module=native/'dist/Blood Render H.264.bundle/Contents/MacOS/Blood Render H.264'
from capture import tap,same
monitor,stream=tap(module,root)
ff=['ffmpeg','-v','error','-xerror','-nostdin','-n','-threads','2']
def pixels(movie):
    return sp.check_output(ff+['-i',movie,'-map','0:v','-pix_fmt','yuv420p','-f','rawvideo','-threads','1','-'])
def invoke(d,src,offset=0,rejected=False,copy=False,match=False):
    env={k:v for k,v in os.environ.items() if not k.startswith('BLOOD_HOST_')}
    env['BLOOD_HOST_SHORT']=str(offset)
    if rejected:env['BLOOD_HOST_REJECT']='1'
    if match:env['BLOOD_HOST_MATCH']='1'
    if copy:env['BLOOD_HOST_COPY']='1'
    sp.run([program,monitor if match else module,d,src],env=env,check=True)
    movie=d/'Fresh.mp4'
    assert movie.exists()!=rejected
    return movie

def verify(folder,movie,source,offset,match=False):
    info=json.loads(sp.check_output(['ffprobe','-v','error','-show_entries',
        'stream=nb_frames,sample_rate,codec_name,channels,has_b_frames,duration,width,height,r_frame_rate','-of','json',movie]))
    v,a=info['streams']
    assert v['nb_frames']=='120' and v['width']==640 and v['height']==360 and v['r_frame_rate']=='30/1'
    assert v['codec_name']=='h264' and bool(v['has_b_frames'])==match and float(v['duration'])==4
    assert a['codec_name']=='aac' and a['channels']==2 and a['sample_rate']=='48000' and abs(float(a['duration'])-4)<.001
    out=np.frombuffer(pixels(movie),np.uint8).reshape(120,540,640)
    scores=[]
    for n,pos in enumerate((np.arange(120)+60)%120+offset):
        current=out[n].astype(np.float32)
        mse=np.mean((current-source[pos])**2)
        scores.append(float(10*np.log10(65025/max(1e-9,mse))))
        assert scores[-1]>=30,(n,scores[-1])
        # The requested frame must be a closer match than either immediate neighbor.
        assert all(mse<np.mean((current-source[j])**2) for j in (pos-1,pos+1) if 0<=j<len(source))
    sound=np.frombuffer(sp.check_output(ff+['-i',movie,'-map','0:a','-f','f32le','-']),dtype='<f4').reshape(-1,2)
    assert abs(len(sound)-4*48000)<1024
    for i in range(4):
        for ch in (0,1):
            positions=np.flatnonzero(np.abs(sound[i*48000:(i+1)*48000-100,ch])>.025)
            assert len(positions)>2200 and abs(positions[0]-24000*ch)<32 and abs(positions[-1]-24000*ch-2400)<32
    print(f'{folder.name} cut +{offset}, 120 frames and 8 audio pulses, mean PSNR {np.mean(scores):.2f} dB')

for b in (0,2,3):
    d=root/f'delay-b{b}'
    d.mkdir()
    src=d/'Source.mp4'
    sp.run(ff+['-f','lavfi','-i','testsrc2=size=640x360:rate=30:duration=6','-an','-filter_threads','1',
        '-vf','setparams=range=limited:color_primaries=bt709:color_trc=bt709:colorspace=bt709',
        '-pix_fmt','yuv420p','-c:v','libx264','-preset','veryfast','-threads','3','-b:v','4M','-g','60','-bf',
        str(b),'-profile:v','high','-x264-params',f'bframes={b}:b-adapt=0:scenecut=0:open-gop=0:keyint=60',
        '-colorspace','bt709','-color_trc','bt709','-color_primaries','bt709','-color_range','tv',src],check=True)
    frames=pixels(src)
    (d/'Frames.yuv').write_bytes(frames)
    reference=np.frombuffer(frames,np.uint8).reshape(180,540,640)
    for offset in (0,5):
        movie=invoke(d,src,offset)
        verify(d,movie,reference,offset)
        movie.rename(d/f'accepted-{offset}.mp4')
        matched=invoke(d,src,offset,match=True)
        verify(d,matched,reference,offset,True)
        same(stream,matched)
        # Run the sibling worker independently, bypassing both native
        # transport and the Apple file writer. Compare decoded Y, Cb and Cr.
        standalone=d/f'worker-{offset}.mp4'
        worker=native/'dist/Blood Render H.264.bundle/Contents/Resources/bin/blood-encoder'
        spans=f'{offset+60}:{offset+120},{offset}:{offset+60}'
        sp.run([worker,'h264',src,standalone,'4',spans,'pr320'],check=True,stdout=sp.PIPE,stderr=sp.PIPE)
        a=pixels(matched)
        c=pixels(standalone)
        # Compare repeated encodes separately from the transport. Both
        # must satisfy the source-frame, timing and quality checks.
        frame_shape=reference.shape[1:]
        bv=np.frombuffer(c,np.uint8).reshape(120,*frame_shape)
        scores=[]
        for i,x in enumerate(bv):
            f=(i+60)%120+offset
            image=x.astype(np.float32)
            mse=float(np.mean((image-reference[f])**2))
            scores.append(float(10*np.log10(65025/max(1e-9,mse))))
            assert all(mse<np.mean((image-reference[j])**2) for j in (f-1,f+1) if 0<=j<len(reference))
        assert min(scores)>=30
        if a==c:
            print(f'B{b}, offset {offset}, all 120 frames identical to the independent encode.')
        else:
            av=np.frombuffer(a,np.uint8).reshape(bv.shape)
            changed=np.flatnonzero(np.any(av!=bv,axis=(1,2)))
            print('Independent VT variation, frames:',len(changed),'first:',changed[0])
            if os.environ.get('BLOOD_STRICT_REPEATS'):raise AssertionError('Independent VideoToolbox encodes differed.')
        matched.rename(d/f'matched-{offset}.mp4')
    trimmed=d/'Leading trim.mp4'
    sp.run(ff+['-ss','0.033333333','-i',src,'-map','0:v','-c','copy','-movie_timescale','15360',trimmed],check=True)
    invoke(d,trimmed,rejected=True)
    invoke(d,trimmed,rejected=True,copy=True)
    invoke(d,src,5,rejected=True,copy=True)
    copied=invoke(d,src,copy=True)
    verify(d,copied,reference,0,bool(b))
    assert pixels(copied)==reference[60:120].tobytes()+reference[0:60].tobytes()
    def packets(path):
        args=['ffprobe','-v','error','-select_streams','v:0','-show_entries',
              'packet=pts_time,dts_time,duration_time,flags,data_hash','-show_data_hash','sha256','-of','json',path]
        return json.loads(sp.check_output(args))['packets']
    origin=packets(src);destination=packets(copied)
    assert len(origin)==180 and len(destination)==120
    for n,pair in enumerate(zip(origin[60:120]+origin[:60],destination)):
        x,y=pair
        assert x['data_hash']==y['data_hash'] and x['flags']==y['flags']
        for field in ['pts_time','dts_time']:
            assert abs(float(y[field])-float(x[field])-(-2 if n<60 else 2))<1e-6
        assert x['duration_time']==y['duration_time']
    print(f'B{b}: every displayed pixel, packet and timestamp preserved across two closed groups.')
    copied.rename(d/'Closed groups.mp4')
