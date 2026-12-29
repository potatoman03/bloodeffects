"""Boundary checks for the shipped multi-reference comparison command."""
from pathlib import Path
from runpy import run_path
from tempfile import TemporaryDirectory
from contextlib import redirect_stderr
from io import StringIO

gate=run_path(str(Path(__file__).resolve().parents[1]/'check-export'))
def judge(actual,maximum=(2,1,2),tags=True,audio=True):
    return gate['judge'](2,[0,5,0,8],actual,[3,2,3],list(maximum),tags,audio,[],[])
assert judge([0,5,0,8])['passed']
event=judge([0,1,1,3])
assert not event['passed'] and event['firstFrameOutside']==2 and event['changesWithZeroAllowance']==1
assert judge([1,9,0,17])['largestExcessFrame']==3
assert not judge([0,1,0,1],(2,3,2))['passed']
assert not judge([0,1,0,1],tags=False)['passed']
assert not judge([0,1,0,1],audio=False)['passed']
with TemporaryDirectory() as scratch:
    root=Path(scratch)
    files=[root/(name+'.mp4') for name in ['a','b','c','d']]
    for f in files:f.write_bytes(b'movie')
    try:gate['run']([files[0]],files[0])
    except ValueError:pass
    else:raise AssertionError('Duplicate input accepted')
    def fake(a,b):
        values={'ab':[0,3,4],'ac':[0,1,6],'bc':[0,5,2],'ad':[0,4,6],'bd':[0,1,4],'cd':[0,3,2]}[a.stem+b.stem]
        v=dict(exactFrames=1,matchingTags=True,meanSSIM=.999,minimumSSIM=.99,squaredError=sum(values),planes=[dict(maxDifference=2)]*3)
        return dict(exact=False,video=v,audio=dict(status='identical')),values
    def changed(a,b):
        data=fake(a,b);a.write_bytes(b'changed movie')
        return data
    with redirect_stderr(StringIO()):
        result=gate['run'](files[:3],files[3],fake)
        assert result['passed'] and len(result['pairs'])==6 and result['framesWithZeroAllowance']==1
        try:gate['run'](files[:3],files[3],changed)
        except ValueError:pass
        else:raise AssertionError('File modification missed')
print('Observed frame bounds, plane peaks, color, sound, duplicates and changed-file checks passed.')
