"""Create Premiere XML and an After Effects setup script for the synthetic timeline."""
import json, sys, pathlib
from xml.sax.saxutils import escape
src = pathlib.Path(sys.argv[1]).resolve(strict=True)
folder = pathlib.Path(sys.argv[2]).resolve(strict=True) if len(sys.argv)>2 else src.parent
frames = 18000
width, height = 3840, 2160
rate = '<rate><timebase>30</timebase><ntsc>FALSE</ntsc></rate>'
timecode = f'<timecode>{rate}<string>00:00:00:00</string><frame>0</frame><displayformat>NDF</displayformat></timecode>'
video = f'<samplecharacteristics>{rate}<width>{width}</width><height>{height}</height><anamorphic>FALSE</anamorphic><pixelaspectratio>square</pixelaspectratio><fielddominance>none</fielddominance></samplecharacteristics>'
audio = '<samplecharacteristics><depth>16</depth><samplerate>48000</samplerate></samplecharacteristics>'
file = f'<file id="file-1"><name>{escape(src.name)}</name><pathurl>{src.as_uri().replace("file:///", "file://localhost/")}</pathurl>{rate}<duration>{frames}</duration>{timecode}<media><video>{video}</video><audio>{audio}<channelcount>2</channelcount></audio></media></file>'
order = [1,0,3,2,4]
def track(t):
    media = 'audio' if t else 'video'
    content = '<track>' if not t else f'<track currentExplodedTrackIndex="{t-1}" totalExplodedTrackCount="2" premiereTrackType="Stereo"><outputchannelindex>{t}</outputchannelindex>'
    for i, block in enumerate(order):
        name = 'clipitem-%d' % (t*5+i+1)
        f = file if (t,i)==(0,0) else '<file id="file-1"/>'
        kind = ' premiereChannelType="stereo"' if t else ''
        content+=f'<clipitem{kind} id="{name}"><masterclipid>masterclip-1</masterclipid><name>{escape(src.name)}</name><enabled>TRUE</enabled><duration>{frames}</duration>{rate}<start>{3600*i}</start><end>{3600*(i+1)}</end><in>{3600*block}</in><out>{3600*(block+1)}</out>{f}'
        if t:content+=f'<sourcetrack><mediatype>audio</mediatype><trackindex>{t}</trackindex></sourcetrack>'
        for j in range(3):
            content+=f'<link><linkclipref>clipitem-{j*5+i+1}</linkclipref><mediatype>{"audio" if j else "video"}</mediatype><trackindex>{j or 1}</trackindex><clipindex>{i+1}</clipindex>'+('<groupindex>1</groupindex>' if j else '')+'</link>'
        content+='</clipitem>'
    return content+'<enabled>TRUE</enabled><locked>FALSE</locked></track>'
xml = f'''<?xml version="1.0" encoding="UTF-8"?>
<!DOCTYPE xmeml>
<xmeml version="4"><sequence id="sequence-1"><name>Blood UHD 10m</name><duration>{frames}</duration>{rate}{timecode}<media>
<video><format>{video}</format>{track(0)}</video>
<audio><numOutputChannels>2</numOutputChannels><format>{audio}</format>{track(1)}{track(2)}</audio>
</media></sequence></xmeml>'''
jsx = r"""(function(){
    var src = new File(%s), dest = new File(%s), output = new File(%s);
    var order = %s;
    if (!src.exists || dest.exists || output.exists) throw new Error("Choose a fresh test directory with the original media.");
    if (!app.project) app.newProject();
    if (app.project.file || app.project.numItems || app.project.bitsPerChannel !== 8)
        throw new Error("Use an empty unsaved 8 bpc test project.");
    var clip = app.project.importFile(new ImportOptions(src));
    if (clip.width !== 3840 || clip.height !== 2160 || Math.abs(clip.frameRate-30) > 0.0001 || Math.abs(clip.duration-600) > 0.001)
        throw new Error("Use the generated 600-second 4K30 test clip.");
    var comp = app.project.items.addComp("Blood UHD 10m",3840,2160,1,600,30);
    for (var i=0;i<order.length;i++) {
        var layer=comp.layers.add(clip);
        layer.startTime=(i-order[i])*120;
        layer.inPoint=i*120;
        layer.outPoint=(i+1)*120;
    }
    var item=app.project.renderQueue.items.add(comp);
    var om=item.outputModule(1);
    for (var j=0;j<om.templates.length;j++) {
        if (/H.264.*15 Mbps/i.test(om.templates[j])) {
            om.applyTemplate(om.templates[j]);
            break;
        }
    }
    item.outputModule(1).file=output;
    app.project.save(dest);
}());""" % (json.dumps(str(src)), json.dumps(str(folder/'BloodUHD.aep')),
           json.dumps(str(folder/'after.mp4')), json.dumps(order))
if any((folder/name).exists() for name in ('BloodUHD.jsx', 'BloodStereo.xml')):
    raise FileExistsError("Choose a fresh directory for both timeline files.")
with (folder/'BloodUHD.jsx').open('x',encoding='utf8') as f:
    f.write(jsx)
with (folder/'BloodStereo.xml').open('x',encoding='utf8') as f:
    f.write(xml)
