"""Recreate the README figure from the actual per-second process footprints."""
from pathlib import Path
import csv
import json

folder = Path(__file__).parent / 'results' / 'after-effects'
run = json.loads((folder / 'run.json').read_text())
with (folder / 'memory.csv').open() as data:
    rows = list(csv.DictReader(data))

left, right, top, bottom = 83, 1120, 187, 418
x = lambda t: left + (right-left)*t/run['controlSeconds']
y = lambda b: bottom - (bottom-top)*b/36e9
elements = ['''<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 1200 520" width="1200" height="520" role="img" aria-labelledby="title desc">
<title id="title">Peak memory during a ten-minute 4K export</title>
<desc id="desc">After Effects peaked at 34.0 GB over 433 seconds. Blood Match peaked at 2.8 GB over 262 seconds. One 4K30 cuts-only test on Apple M5 Pro.</desc>
<rect width="1200" height="520" rx="24" fill="#17151e"/>
<g font-family="Arial, Helvetica, sans-serif" fill="#faf8ff">
<text x="50" y="50" font-size="18" letter-spacing="2" font-weight="bold">PEAK PROCESS MEMORY</text>
<text x="1148" y="50" font-size="19" text-anchor="end" fill="#cbc5d7">10 min · 4K30 · straight cuts · Apple M5 Pro</text>''']
def label(xp, yp, text, size=18, fill='#c7c1d0', anchor='start', weight=400):
    elements.append(f'<text x="{xp:.1f}" y="{yp:.1f}" font-size="{size}" font-weight="{weight}" fill="{fill}" text-anchor="{anchor}">{text}</text>')

for value in [0, 8, 16, 24, 32]:
    yy = y(value*1e9)
    label(left-16, yy+6, str(value), anchor='end')
    elements.append(f'<path d="M{left} {yy:.1f}H{right}" stroke="#46404f"/>')
for t in (0, 120, 240, 360, 433):
    label(x(t), bottom+34, f'{t//60}:{t%60:02}', anchor='middle')
for series, prefix, name, color, start in [
    ('adobe', 'control', 'After Effects', '#e0dbef', 50),
    ('blood', 'export', 'Blood Match', '#ff5967', 622),
]:
    column = series + '_peak_bytes'
    values = [(int(r['elapsed_second']), int(r[column])) for r in rows if r[column]]
    peak = max(b for _, b in values)
    assert peak == run[prefix + 'FootprintBytes']
    seconds = round(run[prefix + 'Seconds'])
    label(start, 102, name, 27, color, weight=700)
    label(start, 153, f'{peak/1e9:.1f} GB', 48, color, weight=700)
    label(start+227, 151, f'{seconds//60}m {seconds%60:02}s', 30, color)
    pts = ' '.join(f'{x(t):.1f},{y(b):.1f}' for t,b in values)
    elements.append(f'<polyline points="{pts}" fill="none" stroke="{color}" stroke-width="3" stroke-linejoin="round"/>')
    tp = next(t for t,v in values if v==peak)
    elements.append(f'<circle cx="{x(tp):.1f}" cy="{y(peak):.1f}" r="5.5" fill="{color}"/>')
    if series == 'blood':
        end = x(run['exportSeconds'])
        elements.append(f'<path d="M{end:.1f} {bottom}v-45" stroke="{color}" stroke-dasharray="4 4"/>')
        label(end+12,bottom-40,'Blood finished',19,color)
label(50, 494, 'Highest sampled footprint per second in GB  ·  Adobe 27.0.1  /  Blood 0.9 Match  ·  15 Mbps H.264', 18)
label(1148,494,'Elapsed time',18,anchor='end')
elements.append('</g></svg>')
(folder / 'memory.svg').write_text('\n'.join(elements)+'\n')
