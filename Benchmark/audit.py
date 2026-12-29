"""Audit test pattern independently of container metadata. Requires numpy and FFmpeg."""
import argparse, subprocess as sp, numpy as np, json, pathlib
ap=argparse.ArgumentParser()
ap.add_argument('movie')
ap.add_argument('--ranges',default='3600:7200,0:3600,10800:14400,7200:10800,14400:18000')
ap.add_argument('--audio-only',action='store_true')
ap.add_argument('--report')
ap.add_argument('--mirror',help='Undo one horizontal flip before reading the frame ID, for example 3600:3720')
ap.add_argument('--strict-audio',action='store_true',help='Check every 1 Hz test pulse within one millisecond of its source and require exact sample count')
args=ap.parse_args()
src=pathlib.Path(args.movie)
probe=json.loads(sp.check_output(['ffprobe','-v','error','-show_entries','stream=codec_name,bit_rate,duration,nb_frames,width,height,profile,level,r_frame_rate,color_range,color_space,color_primaries,color_transfer,sample_rate,channels,start_time','-of','json',str(src)]))
order=np.concatenate([np.arange(int(a),int(b)) for a,b in (r.split(':') for r in args.ranges.split(','))])
fps=30
duration=len(order)/fps
report={'file':src.name,'bytes':src.stat().st_size,'streams':probe['streams']}
def samples(cmd):
    return sp.check_output(['ffmpeg','-v','error','-xerror','-nostdin']+cmd+['-'])
if not args.audio_only:
    # Each 96x96 cell represents one bit of a source-frame counter, LSB first.
    # Average the block luminance to reject compression noise.
    chain='crop=1536:96:0:0,scale=16:1:flags=area,format=gray'
    if args.mirror:
        a,b=map(int,args.mirror.split(':'))
        assert 0<=a<b<=len(order)
        chain=f"hflip=enable='between(n,{a},{b-1})',"+chain
        report['mirror']=[a,b]
    v=samples(['-threads','6','-i',str(src),'-an','-vf',chain,'-fps_mode','passthrough','-f','rawvideo'])
    cells=np.frombuffer(v,dtype='uint8').reshape(-1,16)
    ids=(cells>125).astype(np.int64) @ (1<<np.arange(16))
    assert len(ids)==len(order),(len(ids),len(order))
    diff=np.nonzero(ids!=order)[0]
    report.update(decoded=len(ids),incorrect_frames=len(diff),first_errors=[(int(i),int(ids[i]),int(order[i])) for i in diff[:10]],min_contrast=int(np.min(np.abs(cells.astype(int)-125))))
# Stereo channel 0 has a signal for 60 ms each second, channel 1 is offset by 0.5s.
p=sp.Popen(['ffmpeg','-v','error','-xerror','-nostdin','-i',str(src),'-vn','-ac','2','-ar','48000',
            '-c:a','pcm_f32le','-f','f32le','-'],stdout=sp.PIPE)
peak=np.zeros(2,dtype=np.float64)
counts=[0,0]
sums=np.zeros(2,dtype=np.float64)
bleed=np.zeros(2,dtype=np.float64)
marks=[]
onsets=[]
boundaries={0}
for pair in args.ranges.split(',')[:-1]:
    a,b=map(int,pair.split(':')[:2])
    boundaries.add(max(boundaries)+(b-a)/fps)
sample_count=sec=0
try:
    while True:
        block=p.stdout.read(48000*2*4)
        if not block:break
        x=np.frombuffer(block,dtype='<f4').reshape(-1,2)
        sample_count+=len(x)
        peak=np.maximum(peak,np.max(np.abs(x),axis=0))
        if len(x)==48000:
            profile=np.mean(x.reshape(1000,48,2)**2,axis=1)
            events=profile>0.0002
            for k,a in enumerate((0,500)):
                counts[k]+=int(np.any(events[a:a+60,k]))
                sums[k]+=float(np.mean(profile[a+10:a+50,k]))
                bleed[k]+=float(np.mean(profile[a+10:a+50,1-k]))
            onset=[int(np.argmax(events[:,k])) for k in range(2)]
            onsets.append(onset)
            if sec in boundaries:
                marks.append(onset)
            sec+=1
finally:
    p.stdout.close()
    if p.wait():raise RuntimeError("AAC decode failed")
report['decoded_audio_samples_per_channel']=sample_count
report['audio_duration_error_ms']=round((sample_count/48000-duration)*1000,3)
report['peak']=peak.round(6).tolist()
if duration==600:
    report.update(pulse_present_counts=counts, onset_ms_at_cuts=marks,
                  max_pulse_onset_error_ms=[max(abs(m[k]-t) for m in onsets) for k,t in enumerate([0,500])],
                  cut_times_s=sorted(boundaries),
                  cross_channel_leakage_rms=np.sqrt(bleed/max(1,sec)).tolist(),
                  pulse_rms=np.sqrt(sums/max(1,sec)).tolist())
res=json.dumps(report,indent=2)
if args.report:
    with pathlib.Path(args.report).open('x') as out:out.write(res+'\n')
print(res,flush=True)
if report.get("incorrect_frames",0) or (duration==600 and (counts != [600,600] or
    abs(report["audio_duration_error_ms"])>22)):
    raise SystemExit("Video order or stereo pulse check failed")


if args.strict_audio and (sample_count != round(duration*48000) or
    (duration==600 and max(report["max_pulse_onset_error_ms"])>1)):
    raise SystemExit("Audio onset or length differs from the reference")
