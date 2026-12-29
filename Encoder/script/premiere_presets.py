"""Create local .epr files for direct Premiere Pro exports from the Blood commands."""
from pathlib import Path
import runpy,tempfile,xml.etree.ElementTree as ET,uuid
root=Path(__file__).resolve().parents[1]
preset=runpy.run_path(str(root/'bin/render-preset'))['preset']
def build():
    out=root/'adobe/Premiere/Presets'
    out.mkdir(exist_ok=True)
    for title,mode,audio in [('Automatic','auto','plugin'),('Render','render','plugin'),('Match Cuts','match','plugin'),('Fast Cuts','fast','plugin'),
                             ('Original Cuts','reuse','plugin'),('Fast Cuts Local','fast','local'),('Render Local','render','local')]:
        for rate in (15,76):
            label=f'Blood {title} {rate}'
            path=out/(label+'.epr')
            with tempfile.TemporaryDirectory(dir=out) as tmp:
                item=preset(Path(tmp)/path.name,mode,rate,audio)
                tree=ET.parse(item)
                tree.find('PresetName').text='Blood Original Cuts · source bitrate' if mode=='reuse' else label+' Mbps'
                tree.find('PresetID').text=str(uuid.uuid5(uuid.NAMESPACE_URL,'local.bloodencoder.render.0.10/'+label))
                tree.find('PresetComments').text=('Blood Render H.264. Progressive Rec.709. '+
                    ('Keeps the original video bitrate. Use with independent cuts only. Quit Media Encoder first.' if mode=='reuse' else 'Direct Premiere export with Adobe stereo AAC. Quit Media Encoder first.' if audio=='plugin'
                     else 'Apple AAC from the timeline.'))
                tree.write(item,encoding='UTF-8',xml_declaration=True)
                item.replace(path)
if __name__=='__main__':build()
