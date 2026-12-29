"""Make and measure a private cold input for the generated one-source project.

The motion test has a single sequence at the project root. Only the two
absolute media references and relative references in a disposable copy of
that known project are changed. The source and project stay in place.
"""
from pathlib import Path
from xml.sax.saxutils import escape
import argparse, gzip, hashlib, json, re, subprocess, time
import xml.etree.ElementTree as ET

here=Path(__file__).resolve().parent
def require(ok,why):
    if not ok:raise ValueError(why)
def sha(path):
    with path.open('rb') as f:return hashlib.file_digest(f,'sha256').hexdigest()
def inspect(program,media):
    return json.loads(subprocess.check_output([program,media]))
def link(project,media,destination,new):
    with gzip.open(project,'rb') as f:text=f.read(16*1024*1024)
    require(len(text)<16*1024*1024 and b'<!' not in text,'Expected the small generated project.')
    xml=text.decode('utf8')
    require(media.name==new.name and media.name in ['texture.mp4','master76.mp4'],'Use a generated test movie.')
    require(media.is_absolute() and new.is_absolute(),'Use absolute media paths.')
    original=ET.fromstring(xml)
    require(len(original.findall('Sequence'))==1,'Use just one sequence.')
    for label in ('ActualMediaFilePath','FilePath'):
        tag=f'<{label}>'+escape(str(media))+f'</{label}>'
        require(xml.count(tag)==1,'The project must contain one direct reference to the specified movie.')
        xml=xml.replace(tag,f'<{label}>'+escape(str(new))+f'</{label}>')
    require(escape(str(media)) not in xml,'Unexpected additional link to the original movie.')
    def relative(m):
        name=m.group(1)
        if name in (new.name,'./'+new.name):return m.group(0)
        return '<RelativePath>'+new.name+'</RelativePath>'
    xml,n=re.subn(r'<RelativePath>([^<]*?'+re.escape(new.name)+r')</RelativePath>',relative,xml)
    require(n>0,'No relative media path in this project.')
    checked=ET.fromstring(xml)
    require(all((new.parent/p.text).resolve()==new for p in checked.iter('RelativePath')
                if p.text and p.text.endswith(media.name)),'Ambiguous media path.')
    with destination.open('xb') as out:out.write(gzip.compress(xml.encode('utf-8'),mtime=0))
def main():
    a=argparse.ArgumentParser(description=__doc__)
    a.add_argument('project',type=Path)
    a.add_argument('media',type=Path)
    a.add_argument('new_directory',type=Path)
    a.add_argument('--mode',choices=('auto','fast','reuse'),default='auto')
    a.add_argument('--prepare-only',action='store_true',help='Measure residency and verify the input without launching Adobe.')
    args=a.parse_args()
    media=args.media.resolve(strict=True);project=args.project.resolve(strict=True)
    folder=args.new_directory.resolve()
    require(project.suffix=='.prproj' and project.is_file(),'Use the saved, trusted test project.')
    require(args.prepare_only or media.stat().st_size>1_000_000_000,'A full-length test source is required.')
    require(args.mode!='reuse' or media.name=='master76.mp4','Reuse requires a fully specified Rec.709 source.')
    folder.mkdir(mode=0o700)
    program=folder/'Storage';source=folder/media.name;edit=folder/project.name
    stamp=sha(project)
    link(project,media,edit,source)
    subprocess.run(['clang','-O3',here/'Storage.c','-o',program],check=True)
    subprocess.run([program,media,source],check=True)
    require(not source.samefile(media) and source.stat().st_size==media.stat().st_size,'Independent media creation failed.')
    probe=inspect(program,source)
    require(probe['resident_pages']==0,'Input was already cached. Repeat in a fresh directory.')
    report={'initial':probe,'sourceProjectSHA256':stamp}
    if not args.prepare_only:
        tool=here.parent/'Encoder/dist/Blood Encoder.app/Contents/Resources/Tools/blood-premiere'
        require(tool.is_file(), 'Build the app with ./rebuild.sh before running the cold export.')
        argv=[tool,edit,folder/'Export.mp4','--mode',args.mode,'--audio','adobe','--mbps','76']
        start=time.monotonic()
        raw=subprocess.check_output(argv)
        report['wall_seconds']=time.monotonic()-start
        job=json.loads(raw);job.pop('output',None)
        require(job['frames']==18000 and job['seconds']==600,'Unexpected benchmark duration.')
        report['job']=job
    report['after']=inspect(program,source)
    report['inputSHA256']=sha(source)
    require(report['inputSHA256']==sha(media) and stamp==sha(project),'Input or project changed.')
    report['after_read']=inspect(program,source)
    with (folder/'Report.json').open('x') as f:json.dump(report,f,indent=2)
    print(json.dumps(report,indent=2))
if __name__=='__main__':main()
