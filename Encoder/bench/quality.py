"""Sample full-resolution YUV PSNR and SSIM against the packet-verified reference."""
import csv, json, math, re, statistics, subprocess, sys
from pathlib import Path
reference, output, target=sys.argv[1:4]
# Both sides of each cut, start/end, and interior samples.
points=sorted(set(n for block in range(5) for n in
            [block*3600,block*3600+77,block*3600+1223,block*3600+2879,block*3600+3599]))
if '--mirror' in sys.argv[4:] or '--flip-reference' in sys.argv[4:]:
    points=sorted(set(points+[3598,3599,3600,3601,3602,3629,3659,3677,3690,3717,3718,3719,3720,3721]))
scores=[]
for frame in points:
    cmd=['ffmpeg','-nostdin','-v','info','-hide_banner']
    source_frame=frame
    if '--source-order' in sys.argv[4:]:
        source_frame=[1,0,3,2,4][frame//3600]*3600+frame%3600
    for video,idx in ((reference,source_frame),(output,frame)):
        cmd+=['-threads','3','-ss',str(idx/30),'-i',video]
    # Trim to exactly the first decoded picture on each input so framesync
    # and lookahead cannot accidentally average neighboring frames.
    undo='hflip,' if '--flip-all' in sys.argv[4:] or ('--flip-reference' in sys.argv[4:] and 3600<=frame<3720) else ''
    cmd+=['-filter_complex_threads','3','-filter_complex',
        f'[0:v]trim=end_frame=1,setpts=PTS-STARTPTS,format=yuv420p,{undo}split[a][b];'
        '[1:v]trim=end_frame=1,setpts=PTS-STARTPTS,format=yuv420p,split[c][d];'
        '[a][c]psnr[p];[b][d]ssim[s]','-map','[p]','-map','[s]','-f','null','-']
    p=subprocess.run(cmd,capture_output=True,text=True,check=True)
    psnr=re.search(r'average:([\d.]+|inf) ',p.stderr)
    ssim=re.search(r'All:([\d.]+) ',p.stderr)
    if not psnr or not ssim: raise RuntimeError(p.stderr[-1500:])
    scores.append(dict(frame=frame,psnr_db=psnr[1],ssim=float(ssim[1])))
    print(scores[-1],flush=True)
mse=statistics.mean(10**(-float(r['psnr_db'])/10) for r in scores)
data=dict(reference=Path(reference).name,file=Path(output).name,
          psnr_db=-10*math.log10(mse) if mse else 'inf',mean_ssim=statistics.mean(r['ssim'] for r in scores),
          min_ssim=min(r['ssim'] for r in scores),samples=scores)
if '--mirror' in sys.argv[4:] or '--flip-reference' in sys.argv[4:]:
    if '--flip-reference' in sys.argv[4:]:
        data.update(reference="Master with frames 3600 through 3719 mirrored", file="Blood revision")
    else:
        data.update(reference="AE Render Queue", file="AE + Blood")
    for name,modified in (('inside_flip',True),('unchanged',False)):
        rows=[s for s in scores if (3600 <= s['frame'] < 3720)==modified]
        mse=statistics.mean(10**(-float(s['psnr_db'])/10) for s in rows)
        data[name]=dict(count=len(rows),psnr_db=-10*math.log10(mse) if mse else 'inf',
                        mean_ssim=statistics.mean(s['ssim'] for s in rows),
                        min_ssim=min(s['ssim'] for s in rows))
if '--source-order' in sys.argv[4:]:data['reference_blocks']=[1,0,3,2,4]
if '--flip-all' in sys.argv[4:]:data['flip_all']=True
Path(target).write_text(json.dumps(data,indent=2)+'\n')
