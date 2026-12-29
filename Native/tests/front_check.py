"""Check that the private MP4 reservation disappears without moving any samples in time."""
from pathlib import Path as P
import subprocess as sp,json,sys
base=P(sys.argv[1])
def shape(movie):
    cmd=['ffprobe','-v','error','-show_entries','stream=codec_type,codec_name,nb_frames,duration,extradata_hash:packet=stream_index,pts,dts,duration,data_hash,flags',
         '-show_packets','-show_data_hash','sha256','-of','json',movie]
    d=json.loads(sp.check_output(cmd))
    k=[s for s in d['streams'] if s['codec_type'] in ('video','audio')]
    packets=[{p:x[p] for p in ('stream_index','pts','dts','duration','data_hash','flags')}for x in d['packets'] if x['stream_index']<len(k)]
    return (k,packets,len(d['streams']))
for n in [0,2]:
    src=base/('fixture'+str(n)+'.mp4')
    sp.run([base/'generator',src,str(n)],check=True)
    first=shape(src)
    assert len(first[0])==n//2+1 and first[-1]==n//2+2
    data=src.read_bytes()
    i=data.index(bytes([0xbc])*1024)
    size=int.from_bytes(data[i-8:i-4],'big')
    assert 8192<=size<=8*1024**2
    md=data.index(b'mdtalocal.bloodencoder.reserve')
    st=data.index(b'stco')+12
    sc=data.index(b'stsc')+16
    sz=data.index(b'stsz')+12
    tmp=base/'fixed.mp4'
    for label,pos in [('valid',-1),('pattern',i+259),('name',md+3),('box',i-2),('offset',st),('count',sc),('size',sz)]:
        buf=bytearray(data)
        if pos>=0:buf[pos]^=0x80
        tmp.write_bytes(buf)
        status=sp.call([base/'check',tmp,str(size)])
        assert status==int(pos>=0),(n,label,status)
        if status:
            assert tmp.read_bytes()==buf,label
        else:
            fixed=shape(tmp)
            assert first[:2]==fixed[:2] and fixed[-1]==first[-1]-1
            assert b'mdtalocal.bloodencoder.reserve' not in tmp.read_bytes()
    print(n,'channels. Packet timing and payloads preserved. Six corruptions refused before any change to the file.')
