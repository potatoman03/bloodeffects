"""Compare every MP4 compressed sample and timestamp against the edit list."""
import json, subprocess as sp, sys
from fractions import Fraction
from pathlib import Path

def probe(path):
    data=json.loads(sp.check_output(['ffprobe','-v','error','-show_packets','-show_streams','-show_data_hash','sha256','-show_entries','stream=index,codec_type,codec_name,profile,pix_fmt,color_space,color_primaries,color_transfer,sample_rate,channels,width,height,time_base,duration,nb_frames,r_frame_rate,extradata_hash:packet=stream_index,pts,dts,duration,data_hash','-of','json',str(path)]))
    tracks = {}
    for s in data['streams']:
        k=s['codec_type']
        assert k not in tracks
        samples=[p for p in data['packets'] if p['stream_index']==s['index'] and p['pts']>=0]
        tracks[k]=(s,samples)
    return tracks

source=probe(sys.argv[1])
out=probe(sys.argv[2])
assert set(source)==set(out)
rate=Fraction(source['video'][0]['r_frame_rate'])
cuts = [(int(s),int(e)) for s,e in (r.split(':') for r in sys.argv[3].split(','))]
summary={}
for k,(s,packets) in source.items():
    z,actual=out[k]
    for field in ('codec_name','profile','pix_fmt','color_space','color_primaries','color_transfer','sample_rate','channels','width','height','extradata_hash'):
        assert s.get(field)==z.get(field), (k,field,s.get(field),z.get(field))
    tb=Fraction(s['time_base'])
    otb=Fraction(z['time_base'])
    i=base=0
    for a,b in cuts:
        start,end,shift=Fraction(a,rate)/tb,Fraction(b,rate)/tb,Fraction(base-a,rate)/tb
        for pkt in packets:
            if start<=pkt['pts']<end:
                other=actual[i]
                assert pkt['data_hash']==other['data_hash'],(k,i,pkt,other)
                for field in ['pts','dts','duration']:
                    assert (pkt[field]+(shift if field!='duration' else 0))*tb == other[field]*otb,(k,i,field,pkt,other)
                i+=1
        base+=b-a
    assert i==len(actual)
    assert abs(float(z['duration'])-base/rate)<0.00001
    summary[k]=dict(compared=i, seconds=float(z['duration']),sample_data='identical',timing='exact',description=z)
print(json.dumps(summary,indent=2))
