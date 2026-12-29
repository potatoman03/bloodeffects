"""Tap the worker's compressed output on a disposable copy of the plug-in.

Two independent VideoToolbox sessions can make different rate decisions.
For the transport test, compare the muxed movie to the actual input bytes
and timestamps. The real signed plug-in also runs without a tap.
"""
from pathlib import Path
import hashlib, json, struct, subprocess as sp
from fractions import Fraction

def tap(module,folder):
    bundle=module.parents[2]
    new=folder/bundle.name
    cmd=['cp','-cR',bundle,new]
    if sp.run(cmd).returncode:sp.run(['cp','-R',bundle,new],check=True)
    tools=new/'Contents/Resources/bin'
    worker=tools/'blood-encoder'
    worker.rename(tools/'under-test')
    worker.write_text('''#!/opt/homebrew/bin/python3 -I
import os, sys, subprocess as sp
from pathlib import Path
parent=Path(__file__).resolve().parent
with (parent/'stream.bin').open('xb') as f:
    worker=sp.Popen([parent/'under-test',*sys.argv[1:]],stdout=sp.PIPE)
    while part:=worker.stdout.read1(65536):
        f.write(part)
        sys.stdout.buffer.write(part)
        sys.stdout.buffer.flush()
    sys.exit(worker.wait())
''')
    worker.chmod(0o700)
    return new/module.relative_to(bundle),tools/'stream.bin'

def same(captured,movie):
    probe=json.loads(sp.check_output(['ffprobe','-v','error','-select_streams','v:0',
        '-show_entries','packet=pts,dts,duration,size,flags,data_hash:stream=width,height,time_base,nb_frames',
        '-show_packets','-show_data_hash','sha256','-of','json',movie]))
    v=probe['streams'][0];tick=Fraction(v['time_base'])
    with captured.open('rb') as h:
        kind,w,hgt,rate,scale,count,mbps,length=struct.unpack('>4s7I',h.read(32))
        assert kind==b'BAV2' and (w,hgt)==(v['width'],v['height']) and mbps==4 and 10<length<=131072
        assert len(h.read(length))==length
        assert len(probe['packets'])==count==int(v['nb_frames'])
        dt=Fraction(scale,rate)
        pts=set()
        for n,p in enumerate(probe['packets']):
            at,key,size=struct.unpack('>3I',h.read(12))
            raw=h.read(size)
            assert at<count and at not in pts and key in (0,1) and bool(key)==('K' in p['flags'])
            assert len(raw)==size==int(p['size']) and 'SHA256:'+hashlib.sha256(raw).hexdigest()==p['data_hash'],n
            assert p['pts']*tick==at*dt and p['dts']*tick==(n-2)*dt and p['duration']*tick==dt
            pts.add(at)
        assert struct.unpack('>3I',h.read(12))==(count,2,0) and not h.read(1)
    assert len(pts)==count
    captured.unlink()
    print(count,'packet hashes, key flags, presentation and decode times unchanged through native MP4 writing.')
