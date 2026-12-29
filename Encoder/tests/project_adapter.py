"""Controlled XML fragments for the Premiere reader. These fixtures are not Adobe projects."""
from pathlib import Path
import argparse
import gzip
import json
import subprocess
import tempfile
from xml.etree import ElementTree as ET

ROOT = Path(__file__).resolve().parents[1]
PROGRAM = ROOT/'bin/premiere-export'
STEP = 254016000000 // 30
DIMS = '0,0,3840,2160'

def field(parent, path, value=None, **attrs):
    keys = path.split('/')
    for key in keys[:-1]:
        node = parent.find(key)
        parent = node if node is not None else ET.SubElement(parent,key)
    node = ET.SubElement(parent,keys[-1],attrs)
    if value is not None: node.text = str(value)
    return node

def build(src, cuts=((0,240),)):
    doc = ET.Element('PremiereData')
    field(doc,'Sequence/Name','Fixture')
    doc.find('Sequence').set('ObjectUID','e8986a4b-dc86-4b36-a7f4-be7bddd5ba71')
    link = field(doc,'Media',ObjectUID='asset')
    field(link,'VideoStream',ObjectRef='1')
    field(link,'AudioStream',ObjectRef='2')
    field(link,'ActualMediaFilePath',src)
    media = field(doc,'VideoStream',ObjectID='1')
    field(media,'FrameRect',DIMS)
    field(media,'FrameRate',STEP)
    field(doc,'AudioStream',ObjectID='2')
    group = field(doc,'VideoTrackGroup')
    field(group,'TrackGroup/FrameRate',STEP)
    field(group,'FrameRect',DIMS)
    for k in ('Video','Audio'):
        refs = field(doc,k+'ClipTrack/ClipTrack/ClipItems/TrackItems')
        master = field(doc,k+'MediaSource',ObjectID=k+'source')
        field(master,'MediaSource/Media',ObjectURef='asset')
        cursor = 0
        for n,(a,b) in enumerate(cuts):
            i = k+str(n)
            field(refs,'TrackItem',ObjectRef=i)
            entry=field(doc,k+'ClipTrackItem',ObjectID=i)
            item=field(entry,'ClipTrackItem')
            field(item,'TrackItem/Start',cursor*STEP)
            cursor += b-a
            field(item,'TrackItem/End',cursor*STEP)
            field(item,'SubClip',ObjectRef='sub'+i)
            sub=field(doc,'SubClip',ObjectID='sub'+i)
            field(sub,'Clip',ObjectRef='clip'+i)
            clip=field(field(doc,k+'Clip',ObjectID='clip'+i),'Clip')
            field(clip,'Source',ObjectRef=k+'source')
            field(clip,'InPoint',a*STEP)
            field(clip,'OutPoint',b*STEP)
            if k=='Video':
                field(entry,'FrameRect',DIMS)
                field(item,'ComponentOwner/Components',ObjectRef='fx'+i)
                fx=field(doc,'VideoComponentChain',ObjectID='fx'+i)
                field(fx,'DefaultMotion','true')
                field(fx,'DefaultOpacity','true')
    return ET.tostring(doc)

def tracks(src):
    # Simulate complete track membership for an edit split over two video
    # tracks. Its sound is on A1. An empty video and audio track are legal.
    root=ET.fromstring(build(src,((96,240),(0,96))))
    for kind,count in [('Video',3),('Audio',2)]:
        group=root.find(kind+'TrackGroup')
        if group is None:group=field(root,kind+'TrackGroup')
        first=root.find(kind+'ClipTrack')
        initial=first.find('ClipTrack/ClipItems/TrackItems')
        for index in range(count):
            tr=first if index==0 else field(root,kind+'ClipTrack')
            uid=kind+'-track-'+str(index)
            tr.set('ObjectUID',uid)
            field(group,'TrackGroup/Tracks/Track',ObjectURef=uid,Index=str(index))
            if index>0:
                items=field(tr,'ClipTrack/ClipItems/TrackItems')
                if kind=='Video' and index==1:
                    ref=initial[0]
                    initial.remove(ref)
                    items.append(ref)
    return root

def check(src, temp):
    src = src.resolve(strict=True)
    proj = temp/"Saved user's project 音.prproj"
    movie = temp/"From project.mp4"
    def call(*args,good=True):
        res = subprocess.run([PROGRAM,proj,*args],capture_output=True,text=True)
        assert (res.returncode==0)==good, (res.returncode,res.stdout,res.stderr)
        assert 'Traceback' not in res.stderr, res.stderr
        if good: return json.loads(res.stdout)
    def write(data): proj.write_bytes(gzip.compress(data))
    write(build(temp/'missing.mp4'))
    assert call('--source-only')=={'source':str(temp/'missing.mp4')}
    call(good=False)
    xml=build(src)
    write(xml)
    assert call('--source-only')=={'source':str(src)}
    # Project inspection reads the same sample tables used by the worker.
    # An environment without ffprobe still supports this path.
    import os,sys
    result=subprocess.run([sys.executable,'-B',PROGRAM,proj,'--approved',src],capture_output=True,text=True,
                          env=dict(os.environ,PATH='/nonexistent'))
    assert not result.returncode and json.loads(result.stdout)['frames']==240,result.stderr
    meta=call('--approved',src)
    assert meta['ranges']=='0:240' and meta['frames']==240 and meta['audio']
    call(movie,'--approved',temp/'different.mp4',good=False)
    call(movie,'--cbr',good=False)
    assert not movie.exists()
    call(movie,'--approved',src)
    subprocess.run(['python3',ROOT/'bench/packets.py',src,movie,meta['ranges']],stdout=subprocess.DEVNULL,check=True)
    call(movie,good=False)
    tree=tracks(src)
    write(ET.tostring(tree))
    assert call('--approved',src)['ranges']=='96:240,0:96'
    multi=temp/'Across tracks.mp4'
    call(multi,'--approved',src,'--mode','smart')
    assert multi.is_file()
    for fault in ('orphan','duplicate','hidden','gap','overlap','solo','mix'):
        tree=tracks(src)
        refs=tree.findall('VideoClipTrack/ClipTrack/ClipItems/TrackItems/TrackItem')
        if fault=='orphan':tree.find('.//Tracks/Track').set('ObjectURef','unresolved')
        elif fault=='duplicate':refs[1].set('ObjectRef',refs[0].get('ObjectRef'))
        elif fault=='hidden':field(tree.find('VideoClipTrack'),'ClipTrack/Track/Enabled','false')
        elif fault=='solo':field(tree.find('Sequence'),'AMM.CurrentSolo','[1]')
        elif fault=='mix':
            a,b=tree.findall('AudioClipTrack/ClipTrack/ClipItems/TrackItems')
            ref=a[0];a.remove(ref);b.append(ref)
        else:
            shift=(1 if fault=='gap' else -1)*STEP
            item=tree.findall('VideoClipTrackItem/ClipTrackItem/TrackItem')[1]
            for key in ('Start','End'):
                node=item.find(key);node.text=str(int(node.text)+shift)
        write(ET.tostring(tree))
        call('--source-only',good=False)
    for extra in ('<Sequence/>','<Media/>','<AudioClipTrack/>','<VideoFilterComponent/>',
                  '<VideoTransitionTrackItem/>','<VideoClipTrackItem/>','<Speed>2</Speed>',
                  '<IsMuted>true</IsMuted>','<Keyframes/>','<LUTPath>test</LUTPath>'):
        write(xml.replace(b'</PremiereData>',extra.encode()+b'</PremiereData>'))
        call('--source-only',good=False)
    for source,target in ((b'DefaultOpacity>true',b'DefaultOpacity>false'),(b'<Start>0',b'<Start>1'),
                          (b'ObjectURef="asset"',b'ObjectURef="x"'),
                          (b'0,0,3840,2160',b'0,0,2560,1440')):
        altered=xml.replace(source,target,1)
        assert altered!=xml
        write(altered)
        call('--source-only',good=False)
    for case in (b'<!DOCTYPE PremiereData>'+xml,build('file:///tmp/x.mp4'),build('../x.mp4'),b'\x00',b'<PremiereData>'):
        write(case)
        call('--source-only',good=False)
    proj.write_bytes(b'garbage')
    call('--source-only',good=False)
    print('Premiere adapter fixture passed, including failure cases, path confirmation and both packet streams.')

if __name__=='__main__':
    parser=argparse.ArgumentParser()
    parser.add_argument('master',type=Path,help='8s 4K30 tests/master.sh output')
    parser.add_argument('--write-fixture',type=Path)
    a=parser.parse_args()
    if a.write_fixture:
        with a.write_fixture.open('xb') as f: f.write(gzip.compress(build(a.master.resolve(strict=True))))
    else:
        with tempfile.TemporaryDirectory() as d: check(a.master,Path(d))
