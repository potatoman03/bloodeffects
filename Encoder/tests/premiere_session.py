"""Project and publication checks without launching an editor or Media Encoder."""
from pathlib import Path as P
import argparse,gzip,json,os,runpy,subprocess as sp,sys,tempfile
from xml.sax.saxutils import escape

def exercise(folder,tools):
    program=tools/'blood-premiere'
    local=runpy.run_path(str(program))
    def run(*opts,ok=False):
        job=sp.run([program,*opts],stdin=sp.DEVNULL,stdout=sp.PIPE,stderr=sp.PIPE,timeout=10)
        assert (job.returncode==0)==ok,job
        if not ok:assert b'Traceback' not in job.stderr and not job.stdout,job
        return job
    src=folder/"Draft '音' 100%.prproj"
    seq=['0a5d19c1-98f9-4d73-ae53-e316a0ee7851','0a5d19c1-98f9-4d73-ae53-e316a0ee7852']
    def project(rows):
        xml='<PremiereData>'+''.join('<Sequence ObjectUID="'+uid+'"><Name>'+escape(name)+'</Name></Sequence>' for name,uid in rows)+'</PremiereData>'
        src.write_bytes(gzip.compress(xml.encode()))
    name="Test & café · 東京"
    project([(name,uid.upper()) for uid in seq])
    listed=json.loads(run(src,'--list',ok=True).stdout)
    assert listed==[dict(name=name,id=k) for k in seq]
    assert local['choose'](listed,seq[1])==listed[1]
    run(src,folder/'never.mp4')
    run(src,folder/'never.mp4','--sequence',name)
    run(src,folder/'never.mp4','--sequence','unknown')
    run(src,'--list','--mbps','251')
    run(src,'--list','--timeout','0')
    for bad in ([],[('',seq[0])],[(name,'x')],[(name,seq[0]),('other',seq[0])]):
        project(bad);run(src,'--list')
    for buf in [b'bad',gzip.compress(b'<wrong/>'),gzip.compress(b'<!DOCTYPE x><PremiereData/>')]:
        src.write_bytes(buf);run(src,'--list')
    project([(name,seq[0])])
    dest=folder/'never.mp4'
    dest.write_bytes(b'preserve')
    run(src,dest)
    assert dest.read_bytes()==b'preserve'
    ok='REPORT '+json.dumps(dict(error='',summary=['Completed']))
    for stereo in [False,True]:
        rows=['OPEN','START']+[ok]*(1+int(stereo))+['OK 1088']
        assert local['verdict'](rows,stereo)==1.088
        for bad in [rows+['STOP'],rows+['FAILED'],rows+['ERROR failed'],rows[:-1],rows[1:2],rows+['OK 1088']]:
            try:local['verdict'](bad,stereo)
            except ValueError:pass
            else:raise AssertionError(bad)
    problem='REPORT '+json.dumps(dict(error='Frame substitution recursion attempt aborting on file X. Inserting black for frame number 115',summary=['Failed']))
    for state in [['START','FAILED',problem,'STOP'],['START',problem,'OK 200']]:
        try:local['verdict'](state,False)
        except local['FrameReadFailure'] as e:assert 'source frame 115' in str(e)
        else:raise AssertionError(state)
    log=folder/'err.log'
    log.write_bytes(b'[Blood Render] problem=Choose Match cuts.\n')
    assert local['export_detail'](folder)=='Choose Match cuts.'
    for line in [b'diagnostic sent elsewhere',b'[Blood Render] problem=path /asset',b'[Blood Render] problem='+b'x'*390,b'[Blood Render] problem=\x00']:
        log.write_bytes(line+b'\n')
        assert local['export_detail'](folder) is None
    assert not list(folder.glob('.blood-render-*'))
    print('Checked Unicode, duplicate names, invalid projects, existing destinations and incomplete batches.')
if __name__=='__main__':
    tools=P(sys.argv[1]).resolve() if len(sys.argv)>1 else P(__file__).resolve().parents[1]/'bin'
    with tempfile.TemporaryDirectory() as d:exercise(P(d),tools)
