#!/bin/bash
set -euo pipefail
cd "$(dirname "$0")/.."
. ./Flags.sh
mkdir -p build
"${CXX[@]}" -isystem "${PRH:?Set PRH to the Premiere SDK Headers folder}" tests/PremiereHost.mm -framework Foundation -o build/pr-host
dest=$(mktemp -d "$PWD/build/premiere.XXXXXX")
trap 'rm -r "$dest"' EXIT
ulimit -c 0
ffmpeg -v error -nostdin -n -f lavfi -i 'testsrc2=size=640x360:rate=30:duration=4' -an -filter_threads 1 -vf 'format=nv12,setparams=range=limited:color_primaries=bt709:color_trc=bt709:colorspace=bt709' \
   -c:v h264_videotoolbox -b:v 4M -g 60 -bf 0 -profile:v main -colorspace bt709 -color_trc bt709 -color_primaries bt709 -color_range tv "$dest/Source.mp4"
ffmpeg -v error -nostdin -n -xerror -threads 2 -i "$dest/Source.mp4" -an -pix_fmt yuv420p -f rawvideo -threads 1 "$dest/Frames.yuv"
cp -c "$dest/Source.mp4" "$dest/Second source.mp4" || cp "$dest/Source.mp4" "$dest/Second source.mp4"
# Identical pixels and timing with missing or conflicting color fields.
ffmpeg -v error -nostdin -n -i "$dest/Source.mp4" -c copy -bsf:v h264_metadata=colour_primaries=2:transfer_characteristics=2 -color_primaries unknown -color_trc unknown -colorspace bt709 "$dest/Matrix only.mp4"
ffmpeg -v error -nostdin -n -i "$dest/Source.mp4" -c copy -bsf:v h264_metadata=colour_primaries=9:transfer_characteristics=16 -color_primaries bt2020 -color_trc smpte2084 -colorspace bt709 "$dest/Other color.mp4"
"${CXX[@]}" tests/AVCHeaders.mm "${MEDIA[@]}" -framework CoreGraphics -o build/header-test
build/header-test "$dest/Source.mp4"
build/pr-host "$PWD/dist/Blood Render H.264.bundle/Contents/MacOS/Blood Render H.264" "$dest"
PYTHONPATH=tests python3 -B - "$dest" <<'PY'
from verify import check,Fraction,root
print(check("Pr",640,360,60,30,48000,2,1))
print(check("Render RGB",640,360,60,30,48000,2,1))
print(check("Render single",640,360,1,30,0,0,1))
print(check("Render fractional",640,360,91,Fraction(30000,1001),48000,2,1))
print(check("Render planar",640,360,60,30,48000,2,1))
print(check("Render UHD",3840,2160,90,30,48000,2,1))
print(check("Render LUT and holds",640,360,62,30,48000,2,4))
print(check("Render push",640,360,91,Fraction(30000,1001),48000,2,11))
print(check("UHD",3840,2160,90,30,48000,2,1))
print(check("Pr fractional",640,360,91,Fraction(30000,1001),48000,2,1))
print(check("Planar",640,360,60,30,48000,2,1))
print(check("NV12",640,360,60,30,48000,2,1))
print(check("Fallback",640,360,60,30,48000,2,1))
print(check("RGB holds",640,360,61,Fraction(30000,1001),48000,2,3))
print(check("Planar holds",640,360,62,30,48000,2,4))
print(check("Managed retry",640,360,30,30,48000,2,1))
print(check("Host loop",640,360,91,Fraction(30000,1001),48000,2,11))
print(check("Host zero repeat",640,360,60,30,48000,2,1))
print(check("Auto LUT",640,360,60,30,48000,2,1))
print(check("LUT with push available",640,360,60,30,48000,2,1))
assert not list(root.glob('.blood-export.*'))
import json,subprocess,numpy as np,struct,os
def header(name):
    buf=(root/(name+'.mp4')).read_bytes();pos=0;tags=[]
    while pos<len(buf):
        size,tag=struct.unpack_from('>I4s',buf,pos)
        if size==1:size=struct.unpack_from('>Q',buf,pos+8)[0]
        assert 8<=size<=len(buf)-pos
        tags.append(tag);pos+=size
        if tag==b'free':assert size>=14406
    assert pos==len(buf)
    if os.getenv("BLOOD_NO_RESERVE"):assert tags==[b'ftyp',b'mdat',b'moov'],tags
    else:assert tags==[b'ftyp',b'moov',b'free',b'mdat'],tags
for name in ('Render RGB','Render single','Render UHD','Render fractional','Render planar','Match','Fresh','Reuse','Pr','UHD','Pr fractional','Host loop','NV12','Planar holds'):
    header(name)
print("Checked file layout and front metadata reservation on 14 movies.")
def data(name):
    d=json.loads(subprocess.check_output(['ffprobe','-v','error','-show_packets','-show_data_hash','sha256','-select_streams','v','-show_entries','packet=pts,dts,duration,data_hash:stream=nb_frames,time_base,extradata_hash','-of','json',str(root/(name+'.mp4'))]))
    v=d['streams'][0]
    assert int(v['nb_frames'])==120
    for i,z in enumerate(d['packets']):
        assert z['pts']==z['dts'] and Fraction(v['time_base'])*z['pts']==Fraction(i,30)
        assert Fraction(v['time_base'])*z['duration']==Fraction(1,30)
    return [x['data_hash'] for x in d['packets']],v['extradata_hash']
bitrate=int(subprocess.check_output(['ffprobe','-v','error','-select_streams','v:0','-show_entries','stream=bit_rate','-of','default=nw=1:nk=1',str(root/'UHD.mp4')]))
assert 50000000<bitrate<90000000,bitrate
print('4K CBR, 3-second sample average',bitrate,'bits/s.')
source,params=data('Source')
target,params2=data('Reuse')
assert params==params2 and target==source[60:]+source[:60]
assert data("Graph")==data("Reuse")
fresh,description=data('Fresh')
data('Fresh matrix')
data('Two fresh')
assert all(a!=b for a,b in zip(fresh,target))
def frames(name):
    return np.frombuffer(subprocess.check_output(['ffmpeg','-nostdin','-v','error','-xerror','-threads','2','-i',str(root/(name+'.mp4')),'-an','-pix_fmt','yuv420p','-f','rawvideo','-']),dtype=np.uint8).reshape(120,-1)
a=frames('Fresh')
b=frames('Reuse')
mse=np.array([np.mean((x.astype(np.float32)-y)**2) for x,y in zip(a,b)])
psnr=10*np.log10(255**2/np.maximum(mse,1e-8))
assert psnr.min()>28 and psnr.mean()>34,(psnr.min(),psnr.mean())
print('120 fresh compressed pictures checked, mean PSNR %.2f dB.'%psnr.mean())
def matched(name):
    path=root/(name+'.mp4')
    cmd=['ffprobe','-v','error','-show_packets','-select_streams','v','-show_entries','packet=pts,dts,duration:stream=nb_frames,time_base,color_range,color_space,color_transfer,color_primaries','-of','json',str(path)]
    p=json.loads(subprocess.check_output(cmd))
    s=p['streams'][0]
    assert int(s['nb_frames'])==120 and len(p['packets'])==120
    scale=Fraction(s['time_base'])
    assert sorted(scale*q['pts'] for q in p['packets'])==[Fraction(i,30) for i in range(120)]
    for i,q in enumerate(p['packets']):
        assert q['duration']*scale==Fraction(1,30) and q['dts']*scale==Fraction(i-2,30),(i,q,s)
    assert all(s[k]=='bt709' for k in ('color_space','color_transfer','color_primaries')) and s['color_range']=='tv'
matched("Match")
matched("Two matched")
matched("Auto two")
for which in ("Two fresh","Two matched"):
    delta=frames(which).astype(np.float32)-b
    assert np.max(np.mean(delta**2,axis=1))<160
print("Two input files with independent clip IDs passed all six witnesses in each source encoding mode.")
print('Matched AVC has all 120 PTS and DTS, 709 color tags and no timing overlap.')
for name in ('Reuse','Fresh','Match','Two matched','Two fresh'):
    cmd=['ffmpeg','-v','error','-nostdin','-xerror','-threads','2','-i',str(root/(name+'.mp4'))]

    subprocess.run(cmd+['-f','null','-'],check=True)
    sound=np.frombuffer(subprocess.check_output(cmd+['-vn','-f','f32le','-']),dtype='<f4').reshape(-1,2)
    assert abs(len(sound)-4*48000)<1024
    for i in range(4):
        chunk=sound[48000*i:48000*(i+1)]
        for ch in (0,1):
            pulse=np.flatnonzero(np.abs(chunk[:-100,ch])>.025)
            assert len(pulse)>2200 and abs(pulse[0]-24000*ch)<32 and abs(pulse[-1]-24000*ch-2400)<32
print('120 reordered H.264 samples and timestamps matched. Six source checks per export. All three modes produced all eight stereo pulses from the SDK mix.')

PY

python3 -B tests/fresh_delay.py "$dest"

if [[ -n "${BLOOD_TEST_MEDIA_ENCODER:-}" ]]; then
    python3 -B tests/verify-aac.py "$dest" pr
fi
